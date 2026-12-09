#include "MediaEngine.h"
#include <pthread.h>
#include "FramePacingRepair.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}
#include <pulse/error.h>
#include <pulse/simple.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace veyamoox {
namespace {
// thread names show up in top and perf (15 characters at most)
void threadName(const char* n) { pthread_setname_np(pthread_self(), n); }
}
namespace {
using steady = std::chrono::steady_clock;
double secs(steady::duration d) { return std::chrono::duration<double>(d).count(); }
} // namespace

MediaEngine::MediaEngine(std::string shaderDir) : shaderDir_(std::move(shaderDir)) {
    av_log_set_level(AV_LOG_ERROR);
}

MediaEngine::~MediaEngine() {
    close();
    if (gpuThread_.joinable()) gpuThread_.join();
    chain_.reset();
    vk_.reset();
}

// ------------------------------------------------------------------ open / close

void MediaEngine::joinAll() {
    quit_ = true;
    { std::lock_guard l(gate_m_); gate_cv_.notify_all(); }
    { std::lock_guard l(fq_m_); fq_cv_.notify_all(); }
    { std::lock_guard l(pace_m_); pace_cv_.notify_all(); }
    for (std::thread* t : {&render_, &capThread_, &capAudioThread_, &pacer_})
        if (t->joinable()) t->join();
}

void MediaEngine::close() {
    if (!live_) return;
    joinAll();
    // The pacer can stop before the capture thread hands it its last picture: that picture (and its driver buffer)
    // would stay in paced_, and the buffer's mapping keeps the device file open, so the next open of the card fails
    // as "in use" (seen when the signal test switches modes). Everything the pacer had is let go here.
    {
        std::lock_guard l(pace_m_);
        for (auto& p : paced_) { p.frame.hold.reset(); p.frame.ext = nullptr; }
        paced_.clear();
        for (auto& f : paceSpare_) { f.hold.reset(); f.ext = nullptr; }
    }
    { std::lock_guard l(capM_); cap_.reset(); }
    live_ = false;
    rawLive_ = false;
    { std::lock_guard l(fq_m_); frames_.clear(); }
    playing_ = false;
}

bool MediaEngine::openCapture(const std::string& devicePath, const CaptureMode& mode, const std::string& audioSource,
                              std::string& error, bool rawToGpu) {
    close();
    auto cap = std::make_unique<CaptureSource>();
    cap->setMjpegDecode(mjpegDecode_.load());
    if (!cap->open(devicePath, mode, error)) return false;
    { std::lock_guard l(capM_); cap_ = std::move(cap); }
    info_ = {};
    info_.title = "Capture: " + (cap_->cardName().empty() ? devicePath : cap_->cardName());
    info_.hasVideo = true;
    info_.hasAudio = !audioSource.empty();
    info_.width = cap_->width();
    info_.height = cap_->height();
    info_.fps = cap_->fps();
    info_.videoCodec = CaptureSource::isScreenCast(devicePath) ? "PipeWire" : fourccName(mode.fourcc);
    info_.audioCodec = audioSource.empty() ? "" : "live";
    capAudioSource_ = audioSource;
    capPath_ = devicePath;
    capMode_ = mode;
    quit_ = false;
    serial_ = 1;
    { std::lock_guard l(fq_m_); frames_.clear(); }
    liveStart_ = steady::now();
    live_ = true;
    rawLive_ = rawToGpu;
    playing_ = true;
    capThread_ = std::thread([this] { threadName("vx-capture"); captureLoop(); });
    if (rawToGpu) pacer_ = std::thread([this] { threadName("vx-pacer"); pacerLoop(); });
    if (!rawToGpu) render_ = std::thread([this] { threadName("vx-render"); renderLoop(); });
    if (!audioSource.empty()) capAudioThread_ = std::thread([this] { threadName("vx-capaudio"); captureAudioLoop(); });
    return true;
}

MediaEngine::CaptureStats MediaEngine::captureStats() const {
    std::lock_guard l(capM_);
    CaptureStats st;
    if (!cap_ || !live_.load()) return st;
    st.delivered = cap_->deliveredFrames();
    st.corrupt = cap_->corruptFrames();
    st.decodePath = cap_->mjpegDecodePath();
    st.decodeMs = cap_->mjpegDecodeMs();
    st.copyMs = cap_->mjpegCopyMs();
    return st;
}

std::vector<double> MediaEngine::takeCaptureArrivals() {
    std::lock_guard l(capM_);
    return cap_ && live_.load() ? cap_->takeArrivals() : std::vector<double>{};
}

void MediaEngine::captureLoop() {
    FramePacingRepair repair;
    auto lastPaced = std::chrono::steady_clock::time_point{};
    // How long a repaired picture is held after its even-grid time: just enough that the latest one of recent frames
    // (decoding an MJPEG picture takes a while) is still ready in time. A fixed amount would show the late ones late
    // (uneven again) or hold every picture longer than needed.
    double holdMs = 0.0;
    std::deque<double> lateness;   // ms from the grid time to the moment the picture was ready, recent frames
    std::vector<uint8_t> rgba;
    RawFrame raw;
    int idle = 0;
    bool noSignal = false;
    // VRR pacing: the card samples the game at its fixed signal rate, so a 45 fps game arrives as pictures 1, 1 and 2
    // signal frames apart (16.7 / 16.7 / 33.3 ms at 60 Hz). Shown on arrival that judders even on a VRR display;
    // instead each picture is held until one content interval after the previous one (at most ~3/4 of an interval),
    // which spaces them evenly at the game's own rate.
    using clk = std::chrono::steady_clock;
    clk::time_point lastShown{};
    double paceMs = 0;
    // Reopens the device with the same mode: when the card is unplugged, or when it stops delivering after the
    // console changes resolution/refresh rate/HDR (many UVC cards stall until the stream is restarted).
    auto reopen = [&]() -> bool {
        // Every capture buffer must be given back first: a mapping still held keeps the old device file open, and the
        // card then refuses the new stream as busy.
        raw.hold.reset(); raw.ext = nullptr;
        {
            std::lock_guard l(pace_m_);
            for (auto& p : paced_) { p.frame.hold.reset(); p.frame.ext = nullptr; }
            paced_.clear();
        }
        if (cb_.onReleaseLive) cb_.onReleaseLive();
        cap_->close();
        std::string e;
        return cap_->open(capPath_, capMode_, e);
    };
    clk::time_point lastReopen{};
    // A shared window/screen only sends a picture when something changes, and cannot be reopened once it is gone.
    const bool screenCast = CaptureSource::isScreenCast(capPath_);
    while (!quit_) {
        std::string err;
        const bool toGpu = rawLive_.load();
        const auto r = toGpu ? cap_->readLatest(raw, 100, err) : cap_->read(rgba, 100, err);
        if (r == CaptureSource::Result::Error && screenCast) {
            if (cb_.onError) cb_.onError(err.empty() ? "The shared window was closed" : err);
            break;
        }
        if (r == CaptureSource::Result::Timeout && screenCast) continue;
        if (r == CaptureSource::Result::Error) {
            if (cb_.onError) cb_.onError("Capture card lost, reconnecting...");
            noSignal = true;
            while (!quit_ && !reopen()) std::this_thread::sleep_for(std::chrono::seconds(1));
            lastReopen = clk::now();
            idle = 0;
            continue;
        }
        if (r == CaptureSource::Result::Timeout) {
            if (++idle >= 10 && !noSignal) { noSignal = true; if (cb_.onError) cb_.onError("No signal from the capture card"); }
            // no picture for 3 s: restart the stream once every 3 s (recovers cards that stall on a signal change)
            if (idle >= 30 && clk::now() - lastReopen > std::chrono::seconds(3)) {
                lastReopen = clk::now();
                reopen();
                idle = 10;
            }
            continue;
        }
        idle = 0;
        if (noSignal) { noSignal = false; if (cb_.onError) cb_.onError(""); }
        if (!playing_.load()) continue;                 // paused: keep the device draining, show nothing new
        // A game slower than the signal (30 fps in 60 Hz) repeats every picture. With frame generation on, repeats are
        // dropped here so it interpolates between distinct pictures (30 -> 60) instead of between two copies.
        if (skipRepeats_.load() && (toGpu ? raw.repeat : cap_->lastWasRepeat())) continue;
        if (vrrPacing_.load()) {
            const auto now = clk::now();
            const double since = lastShown.time_since_epoch().count() ? std::chrono::duration<double, std::milli>(now - lastShown).count() : 1e9;
            const auto c = cap_->content();
            // content interval: the measured game frame rate, else a running average of the gaps between pictures
            if (c.contentFps > 1.0 && !c.staticPicture) paceMs = 1000.0 / c.contentFps;
            else if (since < 200.0) paceMs = paceMs > 0 ? 0.9 * paceMs + 0.1 * since : since;
            const double minGap = std::clamp(paceMs, 4.0, 100.0) * 0.97;
            if (paceMs > 0 && since < minGap) {
                const double wait = std::min(minGap - since, 0.75 * paceMs);
                std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(wait));
            }
            lastShown = clk::now();
        }
        if (toGpu) {
            // A picture that hardly moves (a console's menu or dashboard, a pause screen: a few new pictures a second (under 12) or
            // none) has no rhythm to even out; held for one, each new picture would only come later. Straight through.
            const auto ct = cap_->content();
            const bool lowMotion = ct.staticPicture || (ct.contentFps > 0.5 && ct.contentFps < 12.0);
            if (pacingRepair_.load() && skipRepeats_.load() && cb_.onLiveFrame && !lowMotion) {
                // even out a locked game's uneven showing: hand the picture to the pacer thread with its due time
                if (pacingReset_.exchange(false)) { repair.reset(); lateness.clear(); holdMs = 0.0; }
                const double fps = cap_->fps() > 1.0 ? cap_->fps() : 60.0;
                const int64_t transport = int64_t(1e7 / fps);   // one capture refresh, 100 ns
                const auto captured = raw.captured.time_since_epoch().count() ? raw.captured : clk::now();
                const int64_t sample = std::chrono::duration_cast<std::chrono::nanoseconds>(captured.time_since_epoch()).count() / 100;
                const bool boundary = clk::now() - lastPaced > std::chrono::milliseconds(500);   // a stall or a pause
                const auto res = repair.apply(sample, sample, transport, boundary);
                lastPaced = clk::now();
                ++pacedTotal_;
                if (res.repaired) ++pacedRepaired_;
                // the picture's time on the even grid (its own arrival when there is nothing to even out), then held
                // by holdMs so that every recent picture was ready by then: an even rhythm, and no more delay than needed
                const auto grid = captured + std::chrono::nanoseconds(res.shift * 100);
                lateness.push_back(std::chrono::duration<double, std::milli>(clk::now() - grid).count());
                while (lateness.size() > 90) lateness.pop_front();   // ~1.5-3 s
                const double need = *std::max_element(lateness.begin(), lateness.end()) + 1.0;   // + 1 ms margin
                // up at once (a late picture would break the rhythm), down slowly (no visible step)
                holdMs = need > holdMs ? need : std::max(need, holdMs - 0.25);
                holdMs = std::clamp(holdMs, 0.0, 2.0 * double(transport) / 1e4);
                pacingHold_ = holdMs;
                const auto due = grid + std::chrono::microseconds(int64_t(holdMs * 1000.0));
                std::lock_guard l(pace_m_);
                while (paced_.size() >= 2) paced_.pop_front();   // never pile up: latency first
                raw.due = due;
                paced_.push_back({due, std::move(raw)});
                raw = RawFrame{};
                if (!paceSpare_.empty()) { raw = std::move(paceSpare_.back()); paceSpare_.pop_back(); }
                pace_cv_.notify_all();
                continue;
            }
            pacingReset_ = true;
            raw.due = {};
            if (cb_.onLiveFrame) cb_.onLiveFrame(raw);   // raw now holds a used buffer to fill next time
            else raw = RawFrame{};
            continue;
        }
        auto fr = std::make_shared<Frame>();
        fr->rgba = std::move(rgba);
        fr->pool = pool_;
        rgba = pool_->take(0);   // a used buffer (keeps its capacity) for the next picture
        fr->w = cap_->width(); fr->h = cap_->height();
        fr->aspect = double(fr->w) / fr->h;
        fr->serial = serial_.load();
        std::lock_guard l(fq_m_);
        while (frames_.size() >= 2) frames_.pop_front();   // never block: latency beats completeness
        frames_.push_back(std::move(fr));
        fq_cv_.notify_all();
    }
}

// Loudness levelling: the short-term level (RMS over ~0.4 s) is pulled toward -20 dBFS with a slow gain (attack
// ~0.3 s, release ~3 s, at most +12 dB / -12 dB), then a fast peak limiter keeps it under -1 dBFS.
struct Leveler {
    float level = 0.0f, gain = 1.0f, lim = 1.0f;
    void process(int16_t* s, int frames, int rate) {
        if (frames <= 0) return;
        double sum = 0;
        for (int i = 0; i < frames * 2; ++i) sum += double(s[i]) * s[i];
        const float rms = float(std::sqrt(sum / (frames * 2)) / 32768.0);
        const float dt = float(frames) / float(rate);
        level += (rms - level) * std::min(1.0f, dt / 0.4f);
        if (level > 0.0005f) {   // not in silence: aim for -20 dBFS
            const float want = std::clamp(0.1f / level, 0.25f, 4.0f);
            const float tau = want < gain ? 0.3f : 3.0f;
            gain += (want - gain) * std::min(1.0f, dt / tau);
        }
        constexpr float ceil = 0.89f * 32767.0f;   // -1 dBFS
        for (int i = 0; i < frames * 2; ++i) {
            float v = s[i] * gain * lim;
            if (std::fabs(v) > ceil) { lim *= ceil / std::fabs(v); v = s[i] * gain * lim; }
            s[i] = int16_t(std::clamp(int(std::lround(v)), -32768, 32767));
            lim += (1.0f - lim) * 0.00005f;   // limiter release (~0.4 s at 48 kHz stereo)
        }
    }
};

static int qEnvIntOr(const char* name, int fallback) {
    const char* v = std::getenv(name);
    return v && *v ? std::atoi(v) : fallback;
}

void MediaEngine::captureAudioLoop() {
    constexpr int kRate = 48000;
    // Low-latency pass-through: 5 ms blocks in, ~20 ms queued out (was 20 / 50 ms). PipeWire (pipewire-pulse) lowers
    // its graph quantum to match. VEYAMOOX_AUDIO_MS=<block ms> trades latency for robustness on busy systems.
    const int blockMs = std::clamp(qEnvIntOr("VEYAMOOX_AUDIO_MS", 5), 2, 40);
    const int queueMs = std::max(20, blockMs * 4);
    pa_sample_spec ss{PA_SAMPLE_S16LE, kRate, 2};
    pa_buffer_attr rattr;
    rattr.maxlength = rattr.tlength = rattr.prebuf = rattr.minreq = uint32_t(-1);
    rattr.fragsize = uint32_t(pa_usec_to_bytes(pa_usec_t(blockMs) * 1000, &ss));
    pa_buffer_attr pattr;
    pattr.maxlength = pattr.fragsize = uint32_t(-1);
    pattr.tlength = uint32_t(pa_usec_to_bytes(pa_usec_t(queueMs) * 1000, &ss));
    pattr.prebuf = uint32_t(pa_usec_to_bytes(pa_usec_t(blockMs) * 2000, &ss));   // start playing after two blocks
    pattr.minreq = uint32_t(pa_usec_to_bytes(pa_usec_t(blockMs) * 1000, &ss));
    int err = 0;
    const char* dev = capAudioSource_ == "@default" ? nullptr : capAudioSource_.c_str();
    pa_simple* rec = pa_simple_new(nullptr, "VeyAmoox", PA_STREAM_RECORD, dev, "capture", &ss, nullptr, &rattr, &err);
    if (!rec) { if (cb_.onGpuMessage) cb_.onGpuMessage(std::string("Capture audio unavailable: ") + pa_strerror(err)); return; }
    int sinkGen = sinkGen_.load();
    std::string sink = sinkName();
    pa_simple* out = pa_simple_new(nullptr, "VeyAmoox", PA_STREAM_PLAYBACK, sink.empty() ? nullptr : sink.c_str(), "capture playback", &ss, nullptr, &pattr, &err);
    if (!out && !sink.empty())   // the chosen device is gone: system default
        out = pa_simple_new(nullptr, "VeyAmoox", PA_STREAM_PLAYBACK, nullptr, "capture playback", &ss, nullptr, &pattr, &err);
    Leveler leveler;
    if (!out) {
        if (cb_.onGpuMessage) cb_.onGpuMessage(std::string("Audio output unavailable: ") + pa_strerror(err));
        if (rec) pa_simple_free(rec);
        return;
    }
    std::vector<int16_t> buf(size_t(kRate / 1000 * blockMs) * 2);   // one block
    // Delay line for the audio offset (sound held back to match a picture that is delayed by processing)
    std::vector<int16_t> line;
    size_t lineHead = 0, lineFill = 0;
    int tick = 0;
    while (!quit_) {
        if (pa_simple_read(rec, buf.data(), buf.size() * 2, &err) < 0) break;
        if (!playing_.load()) continue;
        if (cb_.onAudio)   // the block started one block ago and is heard after the audio delay
            cb_.onAudio(buf.data(), int(buf.size() / 2),
                        std::chrono::steady_clock::now() - std::chrono::milliseconds(blockMs - std::max(0, audioDelayMs_.load())));
        if (normalize_.load()) leveler.process(buf.data(), int(buf.size() / 2), kRate);
        const float vol = muted_.load() ? 0.0f : volume_.load();
        if (vol != 1.0f)
            for (auto& s : buf) s = int16_t(std::clamp(int(std::lround(s * vol)), -32768, 32767));
        if (sinkGen != sinkGen_.load()) {   // output device changed
            sinkGen = sinkGen_.load();
            sink = sinkName();
            pa_simple* n = pa_simple_new(nullptr, "VeyAmoox", PA_STREAM_PLAYBACK, sink.empty() ? nullptr : sink.c_str(), "capture playback", &ss, nullptr, &pattr, &err);
            if (n) { pa_simple_free(out); out = n; }
        }
        const size_t want = size_t(std::max(0, audioDelayMs_.load())) * (kRate / 1000) * 2;   // samples (both channels)
        if (want > 0) {
            if (line.size() != want + buf.size()) { line.assign(want + buf.size(), 0); lineHead = 0; lineFill = want; }
            // write the new block behind the delayed audio, then send the oldest block
            for (size_t i = 0; i < buf.size(); ++i) line[(lineHead + lineFill + i) % line.size()] = buf[i];
            for (size_t i = 0; i < buf.size(); ++i) buf[i] = line[(lineHead + i) % line.size()];
            lineHead = (lineHead + buf.size()) % line.size();
        } else if (!line.empty()) {
            line.clear();
        }
        if (pa_simple_write(out, buf.data(), buf.size() * 2, &err) < 0) break;
        // Capture and output clocks drift apart; keep the playback queue short so audio never lags the picture.
        // checked every ~0.5 s; more than three queue lengths behind: drop the backlog
        if (++tick % std::max(1, 500 / blockMs) == 0 && pa_simple_get_latency(out, &err) > pa_usec_t(queueMs) * 3000) pa_simple_flush(out, &err);
    }
    pa_simple_free(out);
    if (rec) pa_simple_free(rec);
}

// ------------------------------------------------------------------ control

void MediaEngine::play() {
    if (!isOpen()) return;
    playing_ = true;
    std::lock_guard l(gate_m_);
    gate_cv_.notify_all();
}

void MediaEngine::pause() {
    playing_ = false;
    std::lock_guard l(gate_m_);
    gate_cv_.notify_all();
}

double MediaEngine::position() const {
    return live_ ? secs(steady::now() - liveStart_) : 0.0;
}

void MediaEngine::setEnhance(const EnhanceSettings& s) {
    { std::lock_guard l(set_m_); settings_ = s; }
    // Repeats are dropped for frame generation (interpolate between distinct pictures) and for VRR pacing (show the
    // game's own pictures, evenly spaced, and let a VRR display follow them).
    skipRepeats_ = s.frameGen != FrameGenMode::Off || s.vrr;
    vrrPacing_ = s.vrr && s.frameGen == FrameGenMode::Off;
    const bool rep = s.pacingRepair && s.frameGen != FrameGenMode::Off;
    if (rep != pacingRepair_.exchange(rep)) pacingReset_ = true;
    redraw_ = true;   // repaint the current frame with the new settings while paused
    std::lock_guard l(gate_m_);
    gate_cv_.notify_all();
}

EngineStats MediaEngine::stats() const {
    std::lock_guard l(stat_m_);
    return stats_;
}
std::string MediaEngine::gpuName() const { return gpuName_; }

// ------------------------------------------------------------------ render (Vulkan chain)

void MediaEngine::startGpu() {
    if (gpuStarted_.exchange(true)) return;
    gpuThread_ = std::thread([this] { threadName("vx-gpuinit"); ensureGpu(); });
}

void MediaEngine::setFsr4Dir(const std::string& dir) {
    std::lock_guard l(fsr4M_);
    fsr4Dir_ = dir;
    if (gpuReady_.load() && chain_) chain_->setFsr4Dir(dir);   // EnhanceChain::setFsr4Dir has its own lock
}

void MediaEngine::ensureGpu() {
    if (const char* n = std::getenv("VEYAMOOX_NO_GPU"); n && std::string(n) == "1") {
        if (cb_.onGpuMessage) cb_.onGpuMessage("GPU enhancement disabled (VEYAMOOX_NO_GPU=1)");
        return;
    }
    std::string err;
    auto vk = std::make_unique<VkContext>();
    if (!vk->init(err)) {
        if (cb_.onGpuMessage) cb_.onGpuMessage("Vulkan unavailable: " + err);
        return;
    }
    auto chain = std::make_unique<EnhanceChain>(*vk, shaderDir_);
    if (!chain->init(err)) {
        if (cb_.onGpuMessage) cb_.onGpuMessage("Could not set up the enhancement chain: " + err);
        return;
    }
    gpuName_ = vk->deviceName() + (vk->isSoftware() ? " (software)" : "");
    { std::lock_guard l(fsr4M_); chain->setFsr4Dir(fsr4Dir_); }
    vk_ = std::move(vk);
    chain_ = std::move(chain);
    gpuReady_ = true;
    if (cb_.onGpuMessage) cb_.onGpuMessage("GPU: " + gpuName_);
}

void MediaEngine::renderLoop() {
    if (!rawLive_.load()) startGpu();   // straight to the GPU: the window's Vulkan device does the work
    std::vector<uint8_t> out;
    auto lastArrival = steady::now();

    auto napGate = [&](double seconds) {
        std::unique_lock l(gate_m_);
        gate_cv_.wait_for(l, std::chrono::duration<double>(std::min(std::max(seconds, 0.0005), 0.02)));
    };
    auto deliver = [&](const uint8_t* px, int w, int h, double aspect) {
        if (cb_.onFrame) cb_.onFrame(px, w, h, aspect);
    };
    auto gpuFailed = [&](const std::string& err) {
        if (cb_.onGpuMessage) cb_.onGpuMessage("GPU error, falling back to passthrough: " + err);
        gpuReady_ = false;
        gpuName_.clear();
    };
    auto setStats = [&](steady::time_point t0, int ow, int oh, bool gpu) {
        std::lock_guard l(stat_m_);
        stats_.processMs = secs(steady::now() - t0) * 1000.0;
        ++stats_.rendered;
        stats_.outW = ow; stats_.outH = oh;
        stats_.gpuActive = gpu;
        stats_.upError = chain_ ? chain_->upError() : std::string();
        stats_.gpuMs = gpu && chain_ ? chain_->gpuMs() : -1.0f;
        if (gpu && chain_) stats_.gpuStages = chain_->gpuStageMs();
    };
    // Single frame (no generation). Returns true when the GPU chain produced the picture.
    auto present = [&](const std::shared_ptr<Frame>& f, float frameMs = 1000.0f / 30.0f) -> bool {
        EnhanceSettings s;
        { std::lock_guard l(set_m_); s = settings_; }
        const auto t0 = steady::now();
        bool done = false;
        int ow = f->w, oh = f->h;
        if (rawLive_.load()) {   // the window's Vulkan frame does the work (LiveVulkan), as for a capture card
            if (cb_.onLiveFrame) {
                RawFrame r;
                r.fmt = RawFrame::Fmt(f->fmt);
                r.w = f->w; r.h = f->h; r.stride = f->stride;
                r.captured = steady::now();
                r.reset = std::exchange(rawReset_, false);
                r.data = std::move(f->rgba);
                cb_.onLiveFrame(r);
                f->rgba = std::move(r.data);   // a used buffer: back to the pool with the frame
            }
            setStats(t0, ow, oh, true);
            return true;
        }
        // HDR frames always go through the GPU: they need tone mapping even with every enhancement off
        if (gpuReady_.load() && chain_ && (!s.isIdentity() || f->hdr)) {
            std::string err;
            if (chain_->process(f->rgba.data(), f->w, f->h, f->w * (f->hdr ? 8 : 4), s, out, ow, oh, err, frameMs, f->hdr)) {
                deliver(out.data(), ow, oh, f->aspect);
                done = true;
            } else gpuFailed(err);
        }
        if (!done) {
            ow = f->w; oh = f->h;
            if (f->hdr) {   // no GPU: show the high bytes (not tone-mapped - washed out, but visible)
                std::vector<uint8_t> b(size_t(f->w) * f->h * 4);
                for (size_t i = 0; i < b.size(); ++i) b[i] = f->rgba[2 * i + 1];
                deliver(b.data(), f->w, f->h, f->aspect);
            } else {
                deliver(f->rgba.data(), f->w, f->h, f->aspect);
            }
        }
        setStats(t0, ow, oh, done);
        return done;
    };
    while (!quit_) {
        if (!playing_.load()) {
            // (straight to the GPU: LiveVulkan redraws the paused picture itself when the settings change)
            if (redraw_.exchange(false) && lastFrame_ && !rawLive_.load()) {
                if (chain_) chain_->resetHistory();
                present(lastFrame_);
            }
            napGate(0.02);
            continue;
        }

        // ------------------------------------------------------------ live capture: newest frame, no clock
        if (live_.load()) {
            std::shared_ptr<Frame> latest;
            {
                std::unique_lock l(fq_m_);
                fq_cv_.wait_for(l, std::chrono::milliseconds(20), [&] { return quit_ || !frames_.empty(); });
                if (frames_.empty()) continue;
                latest = frames_.back();
                frames_.clear();
            }
            const auto now = steady::now();
            const double dt = secs(now - lastArrival);
            lastArrival = now;
            lastFrame_ = latest;
            redraw_ = false;
            present(latest, float(dt * 1000.0));
            continue;
        }

    }
    lastFrame_.reset();
}

// Hands paced pictures (see pacingRepair_) to the GPU path at their due time.
void MediaEngine::pacerLoop() {
    std::unique_lock l(pace_m_);
    while (!quit_) {
        if (paced_.empty()) { pace_cv_.wait_for(l, std::chrono::milliseconds(100)); continue; }
        const auto due = paced_.front().due;
        if (std::chrono::steady_clock::now() < due) {
            pace_cv_.wait_until(l, std::min(due, std::chrono::steady_clock::now() + std::chrono::milliseconds(100)));
            continue;
        }
        RawFrame f = std::move(paced_.front().frame);
        paced_.pop_front();
        l.unlock();
        if (cb_.onLiveFrame) cb_.onLiveFrame(f);   // f now holds a used buffer
        f.hold.reset(); f.ext = nullptr;           // a driver buffer goes back to the card
        l.lock();
        if (paceSpare_.size() < 3) paceSpare_.push_back(std::move(f));
    }
    paced_.clear();
}

double MediaEngine::pacingRepairShare() {
    if (!pacingRepair_.load()) return -1.0;
    const uint64_t t = pacedTotal_.exchange(0), r = pacedRepaired_.exchange(0);
    return t ? double(r) / double(t) : 0.0;
}

} // namespace veyamoox
