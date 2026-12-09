// VeyAmoox for Linux: instant replay and recording (see Recorder.h).
#include <pthread.h>
#include "Recorder.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cerrno>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
}

namespace veyamoox {

namespace {
constexpr AVRational kVideoTb{1, 90000};
constexpr AVRational kAudioTb{1, 48000};
std::string averr(int e) { char b[AV_ERROR_MAX_STRING_SIZE]{}; av_strerror(e, b, sizeof b); return b; }
}

struct Recorder::Params {
    AVCodecParameters* v = avcodec_parameters_alloc();
    AVCodecParameters* a = nullptr;
    ~Params() { avcodec_parameters_free(&v); if (a) avcodec_parameters_free(&a); }
};

// One MP4 file being written. The file starts at the first video key frame; everything is shifted so that this
// frame has time 0, and audio from before it is dropped.
struct Recorder::Mux {
    AVFormatContext* oc = nullptr;
    int vi = -1, ai = -1;
    int64_t offV = -1;   // in kVideoTb
    bool ok = false;
    std::string failure;   // the first write error (a full disk); empty while all is well

    bool open(const std::string& path, const Params& par, bool fragmented, std::string& err, const char* format = "mp4") {
        const bool mp4 = std::strcmp(format, "mp4") == 0;
        int e = avformat_alloc_output_context2(&oc, nullptr, format, path.c_str());
        if (e < 0 || !oc) { err = averr(e); return false; }
        // a recording's fragments reach the disk as they are made (about every second), so a crash or a full disk
        // loses only the last one: the interleaving otherwise held them back for up to 10 s, and the file stayed empty
        if (fragmented) { oc->max_interleave_delta = 500000; oc->flags |= AVFMT_FLAG_FLUSH_PACKETS; }
        AVStream* vs = avformat_new_stream(oc, nullptr);
        avcodec_parameters_copy(vs->codecpar, par.v);
        if (vs->codecpar->codec_id == AV_CODEC_ID_HEVC && mp4) vs->codecpar->codec_tag = MKTAG('h', 'v', 'c', '1');
        else vs->codecpar->codec_tag = 0;
        vs->time_base = kVideoTb;
        vi = vs->index;
        if (par.a) {
            AVStream* as = avformat_new_stream(oc, nullptr);
            avcodec_parameters_copy(as->codecpar, par.a);
            as->codecpar->codec_tag = 0;
            as->time_base = kAudioTb;
            ai = as->index;
        }
        e = avio_open2(&oc->pb, path.c_str(), AVIO_FLAG_WRITE, nullptr, nullptr);
        if (e < 0) { err = averr(e); close(); return false; }
        AVDictionary* o = nullptr;
        if (mp4) av_dict_set(&o, "movflags", fragmented ? "+frag_keyframe+empty_moov+default_base_moof" : "+faststart", 0);
        e = avformat_write_header(oc, &o);
        av_dict_free(&o);
        if (e < 0) { err = averr(e); close(); return false; }
        ok = true;
        return true;
    }
    // Takes a reference of p (p itself is left untouched). False when writing failed.
    bool write(const AVPacket* p, bool video, bool key) {
        if (!ok) return false;
        if (offV < 0) {
            if (!video || !key) return true;
            offV = p->pts;
        }
        if (!video && ai < 0) return true;
        const AVRational tb = video ? kVideoTb : kAudioTb;
        const int64_t off = video ? offV : av_rescale_q(offV, kVideoTb, kAudioTb);
        if (p->pts < off) return true;
        AVPacket* q = av_packet_clone(p);
        if (!q) return true;
        q->pts -= off;
        q->dts = (q->dts == AV_NOPTS_VALUE ? q->pts : q->dts - off);
        q->stream_index = video ? vi : ai;
        av_packet_rescale_ts(q, tb, oc->streams[q->stream_index]->time_base);
        const int e = av_interleaved_write_frame(oc, q);
        av_packet_free(&q);
        if (e < 0 && failure.empty()) failure = averr(e);
        return e >= 0;
    }
    // False (with the reason in `failure`) when the file could not be finished: then it is not a good recording.
    bool close() {
        if (!oc) return failure.empty();
        if (ok) {
            const int e = av_write_trailer(oc);
            if (e < 0 && failure.empty()) failure = averr(e);
        }
        if (oc->pb) {
            if (oc->pb->error < 0 && failure.empty()) failure = averr(oc->pb->error);
            const int e = avio_closep(&oc->pb);
            if (e < 0 && failure.empty()) failure = averr(e);
        }
        avformat_free_context(oc);
        oc = nullptr;
        ok = false;
        return failure.empty();
    }
    ~Mux() { close(); }
};

Recorder::Recorder() { thread_ = std::thread([this] { pthread_setname_np(pthread_self(), "vx-encode"); worker(); }); }

void Recorder::closeVideoEncoder() {
    if (!venc_) return;
    avcodec_send_frame(venc_, nullptr);
    drainVideo();
    avcodec_free_context(&venc_);
    av_buffer_unref(&hwFrames_);
    av_frame_free(&swFrame_);
}

Recorder::~Recorder() {
    { std::lock_guard l(qm_); quit_ = true; recStopPending_ = true; }
    qcv_.notify_all();
    if (thread_.joinable()) thread_.join();
    { std::lock_guard l(saverM_); for (auto& s : savers_) if (s.t.joinable()) s.t.join(); }
    std::lock_guard l(ringM_);
    for (auto& p : ring_) av_packet_free(&p.p);
    ring_.clear();
}

void Recorder::setReplay(bool on, int seconds) {
    replaySeconds_ = std::clamp(seconds, 5, 600);
    replayOn_ = on;
    if (!on) {
        std::lock_guard l(ringM_);
        for (auto& p : ring_) av_packet_free(&p.p);
        ring_.clear();
    }
    qcv_.notify_all();
}

void Recorder::startRecording(const std::string& path) {
    { std::lock_guard l(qm_); recPath_ = path; recStartPending_ = true; recStopPending_ = false; }
    recording_ = true;
    qcv_.notify_all();
}

void Recorder::stopRecording() {
    { std::lock_guard l(qm_); recStopPending_ = true; recStartPending_ = false; }
    recording_ = false;
    qcv_.notify_all();
}

std::string Recorder::encoderName() const { std::lock_guard l(ringM_); return encName_; }
double Recorder::recordingSeconds() const { return recSec_.load(); }

void Recorder::pushVideo(std::vector<uint8_t>&& nv12, int w, int h, Clock::time_point t) {
    if (!active() || w < 2 || h < 2) return;
    std::lock_guard l(qm_);
    int pendingVideo = 0;
    for (auto& j : queue_) pendingVideo += j.audio ? 0 : 1;
    if (pendingVideo >= 8) return;   // the encoder is behind: drop this frame from the recording
    Job j;
    j.nv12 = std::move(nv12); j.w = w; j.h = h; j.t = t;
    queue_.push_back(std::move(j));
    qcv_.notify_one();
}

void Recorder::pushVideoDirect(const uint8_t* map, int pitch, int fd, size_t size, int w, int h, Clock::time_point t,
                               std::shared_ptr<void> hold) {
    if (!active() || w < 2 || h < 2 || !map) return;
    std::lock_guard l(qm_);
    int pendingVideo = 0;
    for (auto& j : queue_) pendingVideo += j.audio ? 0 : 1;
    if (pendingVideo >= 8) return;
    Job j;
    j.map = map; j.pitch = pitch; j.fd = fd; j.size = size; j.hold = std::move(hold); j.w = w; j.h = h; j.t = t;
    queue_.push_back(std::move(j));
    qcv_.notify_one();
}

// the GPU's NV12 copy as a VA-API surface (no copy): a DRM PRIME frame mapped onto the encoder's frames context
bool Recorder::mapDirect(Job& j, AVFrame*& hw) {
    struct Box { AVDRMFrameDescriptor d; std::shared_ptr<void> hold; };
    auto* box = new Box{};
    box->hold = j.hold;
    AVDRMFrameDescriptor& d = box->d;
    d.nb_objects = 1;
    d.objects[0].fd = j.fd;
    d.objects[0].size = j.size;
    d.objects[0].format_modifier = 0;   // DRM_FORMAT_MOD_LINEAR
    d.nb_layers = 1;
    d.layers[0].format = ('N') | ('V' << 8) | ('1' << 16) | (uint32_t('2') << 24);   // DRM_FORMAT_NV12
    d.layers[0].nb_planes = 2;
    d.layers[0].planes[0] = {0, 0, ptrdiff_t(j.pitch)};
    d.layers[0].planes[1] = {0, ptrdiff_t(j.pitch) * j.h, ptrdiff_t(j.pitch)};
    AVFrame* drm = av_frame_alloc();
    drm->format = AV_PIX_FMT_DRM_PRIME;
    drm->width = j.w; drm->height = j.h;
    drm->data[0] = reinterpret_cast<uint8_t*>(&box->d);
    drm->buf[0] = av_buffer_create(reinterpret_cast<uint8_t*>(box), sizeof(Box), [](void*, uint8_t* p) { delete reinterpret_cast<Box*>(p); },
                                   nullptr, AV_BUFFER_FLAG_READONLY);
    if (!drm->buf[0]) { delete box; av_frame_free(&drm); return false; }
    hw = av_frame_alloc();
    hw->format = AV_PIX_FMT_VAAPI;
    hw->hw_frames_ctx = av_buffer_ref(hwFrames_);
    const int r = av_hwframe_map(hw, drm, AV_HWFRAME_MAP_READ);
    av_frame_free(&drm);   // (the mapping keeps its own reference while the encoder needs it)
    if (r < 0) {
        av_frame_free(&hw);
        char e[128]; av_strerror(r, e, sizeof e);
        message(std::string("GPU-direct recording not possible here (") + e + "); copying instead", false);
        return false;
    }
    return true;
}

void Recorder::pushRgba(const uint8_t* rgba, int w, int h, int stride, int maxHeight, Clock::time_point t) {
    if (!active() || w < 2 || h < 2) return;
    std::lock_guard l(qm_);
    int pendingVideo = 0;
    for (auto& j : queue_) pendingVideo += j.audio ? 0 : 1;
    if (pendingVideo >= 4) return;
    Job j;
    j.rgba = true; j.w = w; j.h = h; j.maxH = maxHeight; j.t = t;
    j.nv12.resize(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y) std::memcpy(j.nv12.data() + size_t(y) * w * 4, rgba + size_t(y) * stride, size_t(w) * 4);
    queue_.push_back(std::move(j));
    qcv_.notify_one();
}

void Recorder::pushAudio(const int16_t* samples, int frames, Clock::time_point t) {
    if (!active() || frames <= 0) return;
    gameAudioAt_ = Clock::now().time_since_epoch().count();
    Job j;
    j.audio = true; j.t = t;
    j.pcm.assign(samples, samples + size_t(frames) * 2);
    {   // the microphone, sample for sample on both channels
        std::lock_guard m(micM_);
        const int n = std::min(frames, int(mic_.size()));
        for (int i = 0; i < n; ++i) {
            const int v = int(std::lround(mic_[size_t(i)] * 32767.0f));
            for (int c = 0; c < 2; ++c) {
                int16_t& s = j.pcm[size_t(i) * 2 + c];
                s = int16_t(std::clamp(int(s) + v, -32768, 32767));
            }
        }
        mic_.erase(mic_.begin(), mic_.begin() + n);
    }
    std::lock_guard l(qm_);
    if (queue_.size() > 400) return;
    queue_.push_back(std::move(j));
    qcv_.notify_one();
}

void Recorder::pushMic(const float* mono, int frames, Clock::time_point t) {
    if (frames <= 0) return;
    if (!active()) { std::lock_guard m(micM_); mic_.clear(); return; }
    const auto quiet = Clock::now().time_since_epoch().count() - gameAudioAt_.load();
    if (quiet > std::chrono::nanoseconds(std::chrono::milliseconds(250)).count()) {   // no game sound: the mic alone
        { std::lock_guard m(micM_); mic_.clear(); }
        Job j;
        j.audio = true; j.t = t;
        j.pcm.resize(size_t(frames) * 2);
        for (int i = 0; i < frames; ++i) j.pcm[size_t(i) * 2] = j.pcm[size_t(i) * 2 + 1] = int16_t(std::lround(std::clamp(mono[i], -1.0f, 1.0f) * 32767.0f));
        std::lock_guard l(qm_);
        if (queue_.size() > 400) return;
        queue_.push_back(std::move(j));
        qcv_.notify_one();
        return;
    }
    std::lock_guard m(micM_);
    mic_.insert(mic_.end(), mono, mono + frames);
    constexpr size_t kMax = 48000 / 10;   // at most 100 ms ahead of the game's sound (older samples go)
    if (mic_.size() > kMax) mic_.erase(mic_.begin(), mic_.end() - kMax);
}

// ------------------------------------------------------------------ worker

void Recorder::worker() {
    for (;;) {
        Job j;
        bool have = false, start = false, stop = false;
        std::string path;
        {
            std::unique_lock l(qm_);
            qcv_.wait_for(l, std::chrono::milliseconds(200), [this] { return quit_ || !queue_.empty() || recStartPending_ || recStopPending_; });
            if (recStopPending_) { stop = true; recStopPending_ = false; }
            if (recStartPending_ && venc_) { start = true; recStartPending_ = false; path = recPath_; }
            if (!queue_.empty()) { j = std::move(queue_.front()); queue_.pop_front(); have = true; }
            if (quit_ && queue_.empty() && !have) stop = true;
        }
        if (stop && rec_) finishRecording();
        if (start) {
            std::shared_ptr<Params> par;
            { std::lock_guard l(ringM_); par = params_; }
            auto m = std::make_unique<Mux>();
            std::string err;
            if (par && m->open(path, *par, true, err)) {
                rec_ = std::move(m);
                recFile_ = path;
                recStart_ = Clock::now();
                recSec_ = 0;
                forceKey_ = true;
                message("recording-started", false);
            } else {
                recording_ = false;
                message("Could not open the file: " + err, true);
            }
        }
        if (have) {
            if (j.audio) encodeAudio(j);
            else if (!j.rgba || toNv12(j)) encodeVideo(j);
        }
        if (rec_) recSec_ = std::chrono::duration<double>(Clock::now() - recStart_).count();
        {
            std::lock_guard l(qm_);
            if (quit_ && queue_.empty()) break;
        }
        // Idle: nothing wants the encoder any more -> release it (and the VA-API device)
        if (!active() && venc_ && !rec_) {
            std::lock_guard l(qm_);
            if (queue_.empty()) closeEncoders();
        }
    }
    if (rec_) { rec_->close(); rec_.reset(); }   // shutting down: nobody to tell
    closeEncoders();
    if (sws_) sws_freeContext(sws_);
}

bool Recorder::toNv12(Job& j) {
    int dw = j.w, dh = j.h;
    if (j.maxH > 0 && dh > j.maxH) { dw = int(std::lround(double(dw) * j.maxH / dh)); dh = j.maxH; }
    dw = std::max(2, dw & ~1); dh = std::max(2, dh & ~1);
    if (!sws_ || swsW_ != j.w || swsH_ != j.h || swsDW_ != dw || swsDH_ != dh) {
        if (sws_) sws_freeContext(sws_);
        sws_ = sws_getContext(j.w, j.h, AV_PIX_FMT_RGBA, dw, dh, AV_PIX_FMT_NV12, SWS_BILINEAR, nullptr, nullptr, nullptr);
        swsW_ = j.w; swsH_ = j.h; swsDW_ = dw; swsDH_ = dh;
        if (!sws_) return false;
        const int* coef = sws_getCoefficients(SWS_CS_ITU709);
        sws_setColorspaceDetails(sws_, coef, 1, coef, 0, 0, 1 << 16, 1 << 16);   // full-range RGB -> limited BT.709
    }
    std::vector<uint8_t> out(size_t(dw) * dh * 3 / 2);
    const uint8_t* src[1] = {j.nv12.data()};
    const int sstr[1] = {j.w * 4};
    uint8_t* dst[2] = {out.data(), out.data() + size_t(dw) * dh};
    const int dstr[2] = {dw, dw};
    sws_scale(sws_, src, sstr, 0, j.h, dst, dstr);
    j.nv12 = std::move(out);
    j.w = dw; j.h = dh; j.rgba = false;
    return true;
}

bool Recorder::openVideo(int w, int h, std::string& err) {
    if (!t0_.time_since_epoch().count()) t0_ = Clock::now() - std::chrono::seconds(2);
    const bool forceSw = std::getenv("VEYAMOOX_REC_SOFTWARE") != nullptr;
    const double mpix = double(w) * h / 1e6;
    // VA-API (AMD, Intel), then NVENC (NVIDIA: it takes NV12 from memory, no VA-API device), then the CPU
    struct Try { const char* name; bool hw; bool nvenc; };
    const Try tries[] = {{"av1_vaapi", true, false}, {"av1_nvenc", false, true}, {"hevc_vaapi", true, false}, {"h264_vaapi", true, false}, {"hevc_nvenc", false, true}, {"h264_nvenc", false, true},
                         {"libx264", false, false}};
    for (const Try& t : tries) {
        if ((t.hw || t.nvenc) && forceSw) continue;
        if (codecPref_.load() != 2 && std::strstr(t.name, "av1")) continue;   // AV1 only when chosen
        if (codecPref_.load() == 1 && std::strstr(t.name, "hevc")) continue;
        if (!t.hw && !t.nvenc && h > 1440 && !std::getenv("VEYAMOOX_REC_SOFTWARE")) continue;   // too slow on the CPU above 1440p
        const AVCodec* codec = avcodec_find_encoder_by_name(t.name);
        if (!codec) continue;
        if (t.hw && !hwDevice_) {
            const char* dev = std::getenv("VEYAMOOX_VAAPI_DEVICE");
            if (av_hwdevice_ctx_create(&hwDevice_, AV_HWDEVICE_TYPE_VAAPI, dev, nullptr, 0) < 0) { hwDevice_ = nullptr; continue; }
        }
        AVCodecContext* c = avcodec_alloc_context3(codec);
        c->width = w; c->height = h;
        c->time_base = kVideoTb;
        c->framerate = AVRational{60, 1};
        c->sample_aspect_ratio = AVRational{1, 1};
        c->gop_size = 60;
        c->max_b_frames = 0;
        c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        c->color_range = AVCOL_RANGE_MPEG;
        c->color_primaries = AVCOL_PRI_BT709;
        c->color_trc = AVCOL_TRC_BT709;
        c->colorspace = AVCOL_SPC_BT709;
        const bool hevc = std::strstr(t.name, "hevc") != nullptr || std::strstr(t.name, "av1") != nullptr;
        const double q = qualityPref_.load() == 0 ? 0.6 : qualityPref_.load() == 2 ? 1.6 : 1.0;
        c->bit_rate = int64_t(std::clamp(mpix * (hevc ? 10.0 : 14.0), 4.0, 80.0) * q * 1e6);   // ~20 Mbit/s HEVC at 1080p60 (medium)
        c->rc_max_rate = c->bit_rate * 3 / 2;
        c->rc_buffer_size = int(c->bit_rate);
        AVBufferRef* frames = nullptr;
        if (t.hw) {
            frames = av_hwframe_ctx_alloc(hwDevice_);
            auto* fc = reinterpret_cast<AVHWFramesContext*>(frames->data);
            fc->format = AV_PIX_FMT_VAAPI;
            fc->sw_format = AV_PIX_FMT_NV12;
            fc->width = w; fc->height = h;
            fc->initial_pool_size = 16;
            if (av_hwframe_ctx_init(frames) < 0) { av_buffer_unref(&frames); avcodec_free_context(&c); continue; }
            c->pix_fmt = AV_PIX_FMT_VAAPI;
            c->hw_frames_ctx = av_buffer_ref(frames);
        } else if (t.nvenc) {   // (needs NVIDIA's driver; elsewhere opening fails and the next is tried)
            c->pix_fmt = AV_PIX_FMT_NV12;
            av_opt_set(c->priv_data, "preset", "p4", 0);
            av_opt_set(c->priv_data, "tune", "ll", 0);
            av_opt_set(c->priv_data, "rc", "vbr", 0);
            av_opt_set_int(c->priv_data, "delay", 0, 0);
        } else {
            c->pix_fmt = AV_PIX_FMT_NV12;
            av_opt_set(c->priv_data, "preset", "veryfast", 0);
            av_opt_set(c->priv_data, "tune", "zerolatency", 0);
        }
        const int e = avcodec_open2(c, codec, nullptr);
        if (e < 0) {
            err = std::string(t.name) + ": " + averr(e);
            av_buffer_unref(&frames);
            avcodec_free_context(&c);
            continue;
        }
        venc_ = c;
        hwFrames_ = frames;
        vw_ = w; vh_ = h;
        ++gen_;
        lastVPts_ = -1;
        swFrame_ = av_frame_alloc();
        swFrame_->format = AV_PIX_FMT_NV12;
        swFrame_->width = w; swFrame_->height = h;
        av_frame_get_buffer(swFrame_, 0);
        { std::lock_guard l(ringM_); encName_ = t.name; }
        if (!aenc_) { std::string ae; if (!openAudio(ae)) message("Audio encoder: " + ae, true); }
        updateParams();
        return true;
    }
    if (err.empty()) err = "no usable video encoder (VA-API, NVENC or libx264)";
    return false;
}

bool Recorder::openAudio(std::string& err) {
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!codec) { err = "no AAC encoder"; return false; }
    AVCodecContext* c = avcodec_alloc_context3(codec);
    c->sample_rate = 48000;
    c->sample_fmt = AV_SAMPLE_FMT_FLTP;
    AVChannelLayout st = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_copy(&c->ch_layout, &st);
    c->bit_rate = 192000;
    c->time_base = kAudioTb;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    const int e = avcodec_open2(c, codec, nullptr);
    if (e < 0) { err = averr(e); avcodec_free_context(&c); return false; }
    aenc_ = c;
    afr_ = av_frame_alloc();
    afr_->format = AV_SAMPLE_FMT_FLTP;
    av_channel_layout_copy(&afr_->ch_layout, &st);
    afr_->sample_rate = 48000;
    afr_->nb_samples = c->frame_size > 0 ? c->frame_size : 1024;
    av_frame_get_buffer(afr_, 0);
    aSamples_ = -1;
    aPend_[0].clear(); aPend_[1].clear();
    return true;
}

void Recorder::updateParams() {
    auto p = std::make_shared<Params>();
    avcodec_parameters_from_context(p->v, venc_);
    if (aenc_) { p->a = avcodec_parameters_alloc(); avcodec_parameters_from_context(p->a, aenc_); }
    std::lock_guard l(ringM_);
    params_ = std::move(p);
}

void Recorder::closeEncoders() {
    if (venc_) { avcodec_send_frame(venc_, nullptr); drainVideo(); }
    if (rec_) finishRecording();
    avcodec_free_context(&venc_);
    avcodec_free_context(&aenc_);
    av_buffer_unref(&hwFrames_);
    av_buffer_unref(&hwDevice_);
    av_frame_free(&swFrame_);
    av_frame_free(&afr_);
    vw_ = vh_ = 0;
    t0_ = {};
    aSamples_ = -1;
}

// Ends the recording file; "saved" only when every write and the file's ending went through.
void Recorder::finishRecording() {
    if (!rec_) return;
    const bool ok = rec_->close();
    const std::string why = rec_->failure;
    rec_.reset();
    recording_ = false;
    if (!ok) { message("The recording could not be saved completely: " + why, true); return; }
    // the index to the front (a copy of the packets, in the background); the fragmented file stays if that fails
    const std::string file = recFile_;
    std::lock_guard l(saverM_);
    runSaver([this, file] {
        std::string e;
        if (!remuxToIndexed(file, e, mkvPref_.load())) std::fprintf(stderr, "Recorder: %s kept as fragmented MP4 (%s)\n", file.c_str(), e.c_str());
        message("recording-saved", false);
    });
}

void Recorder::finishFile(const std::string& path) {
    std::lock_guard l(saverM_);
    runSaver([this, path] {
        std::string e;
        if (remuxToIndexed(path, e)) message("recording-repaired:" + path, false);
        else message("An interrupted recording could not be repaired (" + e + "): " + path, true);
    });
}

// Copies every packet that can be read (a cut-off file ends at its last whole fragment) into <path>.part, an MP4 with
// its index at the front (+faststart), then puts it in place of path.
void Recorder::runSaver(std::function<void()> work) {
    for (auto it = savers_.begin(); it != savers_.end();) {
        if (it->done->load()) { it->t.join(); it = savers_.erase(it); } else ++it;
    }
    auto done = std::make_shared<std::atomic<bool>>(false);
    savers_.push_back({std::thread([work = std::move(work), done] { work(); done->store(true); }), done});
}

bool Recorder::remuxToIndexed(const std::string& path, std::string& err, bool mkv) {
    AVFormatContext* in = nullptr;
    int e = avformat_open_input(&in, path.c_str(), nullptr, nullptr);
    if (e < 0) { err = averr(e); return false; }
    if ((e = avformat_find_stream_info(in, nullptr)) < 0) { err = averr(e); avformat_close_input(&in); return false; }
    const std::string tmp = path + ".part";
    // MKV: the same packets into <name>.mkv, and the fragmented MP4 is removed
    const std::string dest = mkv && path.size() > 4 && path.compare(path.size() - 4, 4, ".mp4") == 0 ? path.substr(0, path.size() - 4) + ".mkv" : path;
    AVFormatContext* out = nullptr;
    avformat_alloc_output_context2(&out, nullptr, mkv ? "matroska" : "mp4", tmp.c_str());
    if (!out) { err = "no output muxer"; avformat_close_input(&in); return false; }
    std::vector<int> map(in->nb_streams, -1);
    for (unsigned i = 0; i < in->nb_streams; ++i) {
        const AVCodecParameters* cp = in->streams[i]->codecpar;
        if (cp->codec_type != AVMEDIA_TYPE_VIDEO && cp->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        AVStream* s = avformat_new_stream(out, nullptr);
        avcodec_parameters_copy(s->codecpar, cp);
        s->codecpar->codec_tag = 0;
        s->time_base = in->streams[i]->time_base;
        map[i] = s->index;
    }
    bool ok = out->nb_streams > 0;
    int64_t packets = 0;
    if (ok && (e = avio_open(&out->pb, tmp.c_str(), AVIO_FLAG_WRITE)) < 0) { err = averr(e); ok = false; }
    AVDictionary* o = nullptr;
    if (!mkv) av_dict_set(&o, "movflags", "+faststart", 0);
    if (ok && (e = avformat_write_header(out, &o)) < 0) { err = averr(e); ok = false; }
    av_dict_free(&o);
    AVPacket* p = av_packet_alloc();
    while (ok && av_read_frame(in, p) >= 0) {   // (an error at the end of a cut-off file just ends the copy)
        if (p->stream_index >= 0 && p->stream_index < int(map.size()) && map[p->stream_index] >= 0) {
            AVStream* is = in->streams[p->stream_index];
            p->stream_index = map[p->stream_index];
            av_packet_rescale_ts(p, is->time_base, out->streams[p->stream_index]->time_base);
            p->pos = -1;
            if ((e = av_interleaved_write_frame(out, p)) < 0) { err = averr(e); ok = false; }
            else ++packets;
        }
        av_packet_unref(p);
    }
    av_packet_free(&p);
    if (ok && packets == 0) { err = "nothing to copy"; ok = false; }
    if (ok && (e = av_write_trailer(out)) < 0) { err = averr(e); ok = false; }
    if (out->pb) avio_closep(&out->pb);
    avformat_free_context(out);
    avformat_close_input(&in);
    if (!ok) { std::remove(tmp.c_str()); return false; }
    if (std::rename(tmp.c_str(), dest.c_str()) != 0) { err = std::strerror(errno); std::remove(tmp.c_str()); return false; }
    if (dest != path) std::remove(path.c_str());
    return true;
}

void Recorder::encodeVideo(Job& j) {
    if (venc_ && (j.w != vw_ || j.h != vh_)) {
        // The picture size changed: a recording cannot continue in the same file, the replay restarts.
        if (rec_) finishRecording();
        closeVideoEncoder();
    }
    if (!venc_) {
        std::string err;
        if (!openVideo(j.w, j.h, err)) {
            message("Video encoder: " + err, true);
            recording_ = false;
            replayOn_ = false;
            return;
        }
        if (recording_.load() && !rec_) { std::lock_guard l(qm_); if (!recStartPending_) recStartPending_ = true; }
    }
    const int64_t pts = av_rescale_q(std::chrono::duration_cast<std::chrono::microseconds>(j.t - t0_).count(), AVRational{1, 1000000}, kVideoTb);
    if (pts <= lastVPts_) return;   // same picture again (redraw) or out of order
    lastVPts_ = pts;
    if (j.map && hwFrames_ && !directFailed_) {   // GPU-direct
        AVFrame* hw = nullptr;
        if (mapDirect(j, hw)) {
            directUsed_ = true;
            hw->width = j.w; hw->height = j.h;
            hw->pts = pts;
            hw->color_range = AVCOL_RANGE_MPEG;
            hw->colorspace = AVCOL_SPC_BT709;
            hw->pict_type = forceKey_ ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
            forceKey_ = false;
            if (avcodec_send_frame(venc_, hw) >= 0) drainVideo();
            av_frame_free(&hw);
            return;
        }
        directFailed_ = true;
        directUsed_ = false;
    }
    if (av_frame_make_writable(swFrame_) < 0) return;
    const uint8_t* src = j.map ? j.map : j.nv12.data();
    const size_t pitch = j.map ? size_t(j.pitch) : size_t(j.w);
    for (int y = 0; y < j.h; ++y) std::memcpy(swFrame_->data[0] + size_t(y) * swFrame_->linesize[0], src + size_t(y) * pitch, size_t(j.w));
    const uint8_t* uv = src + pitch * j.h;
    for (int y = 0; y < j.h / 2; ++y) std::memcpy(swFrame_->data[1] + size_t(y) * swFrame_->linesize[1], uv + size_t(y) * pitch, size_t(j.w));
    swFrame_->pts = pts;
    swFrame_->color_range = AVCOL_RANGE_MPEG;
    swFrame_->colorspace = AVCOL_SPC_BT709;
    swFrame_->pict_type = forceKey_ ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    forceKey_ = false;
    AVFrame* send = swFrame_;
    AVFrame* hw = nullptr;
    if (hwFrames_) {
        hw = av_frame_alloc();
        if (av_hwframe_get_buffer(hwFrames_, hw, 0) < 0 || av_hwframe_transfer_data(hw, swFrame_, 0) < 0) { av_frame_free(&hw); return; }
        av_frame_copy_props(hw, swFrame_);
        send = hw;
    }
    if (avcodec_send_frame(venc_, send) >= 0) drainVideo();
    av_frame_free(&hw);
}

void Recorder::drainVideo() {
    for (;;) {
        AVPacket* p = av_packet_alloc();
        if (avcodec_receive_packet(venc_, p) < 0) { av_packet_free(&p); return; }
        deliver(p, true);
    }
}

void Recorder::encodeAudio(Job& j) {
    if (!venc_ || !aenc_) return;   // audio follows the video session
    const int frames = int(j.pcm.size() / 2);
    const int64_t wall = av_rescale_q(std::chrono::duration_cast<std::chrono::microseconds>(j.t - t0_).count(), AVRational{1, 1000000}, kAudioTb);
    const int64_t pendingNow = aSamples_ + int64_t(aPend_[0].size());
    if (aSamples_ < 0 || std::llabs(pendingNow - wall) > 4800) {   // start, or drifted > 100 ms: resync
        aPend_[0].clear(); aPend_[1].clear();
        aSamples_ = std::max<int64_t>(0, wall);
    }
    for (int i = 0; i < frames; ++i) {
        aPend_[0].push_back(j.pcm[size_t(i) * 2] / 32768.0f);
        aPend_[1].push_back(j.pcm[size_t(i) * 2 + 1] / 32768.0f);
    }
    const int n = afr_->nb_samples;
    while (int(aPend_[0].size()) >= n) {
        if (av_frame_make_writable(afr_) < 0) return;
        for (int ch = 0; ch < 2; ++ch) {
            std::memcpy(afr_->data[ch], aPend_[ch].data(), size_t(n) * sizeof(float));
            aPend_[ch].erase(aPend_[ch].begin(), aPend_[ch].begin() + n);
        }
        afr_->pts = aSamples_;
        aSamples_ += n;
        if (avcodec_send_frame(aenc_, afr_) >= 0) drainAudio();
    }
}

void Recorder::drainAudio() {
    for (;;) {
        AVPacket* p = av_packet_alloc();
        if (avcodec_receive_packet(aenc_, p) < 0) { av_packet_free(&p); return; }
        deliver(p, false);
    }
}

// The file header from the encoder's own VPS/SPS/PPS: on AMD they differ from FFmpeg's extradata. True when it changed.
bool Recorder::takeHevcHeaders(const AVPacket* p) {
    std::string ps;
    const uint8_t* d = p->data;
    const int n = p->size;
    for (int i = 0; i + 3 < n;) {
        if (!(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)) { ++i; continue; }
        const int start = i + 3;
        if (start >= n) break;
        const int type = (d[start] >> 1) & 0x3f;
        if (type < 32) break;   // slice data follows the parameter sets
        int end = start;
        while (end + 2 < n && !(d[end] == 0 && d[end + 1] == 0 && (d[end + 2] == 1 || (d[end + 2] == 0 && end + 3 < n && d[end + 3] == 1)))) ++end;
        if (end + 2 >= n) end = n;
        if (type >= 32 && type <= 34) { ps.append("\0\0\0\1", 4); ps.append(reinterpret_cast<const char*>(d + start), size_t(end - start)); }
        i = end;
    }
    if (ps.empty()) return false;
    std::lock_guard l(ringM_);
    if (!params_) return false;
    const AVCodecParameters* cur = params_->v;
    if (cur->extradata_size == int(ps.size()) && std::memcmp(cur->extradata, ps.data(), ps.size()) == 0) return false;
    auto np = std::make_shared<Params>();
    avcodec_parameters_copy(np->v, cur);
    if (params_->a) { np->a = avcodec_parameters_alloc(); avcodec_parameters_copy(np->a, params_->a); }
    av_freep(&np->v->extradata);
    np->v->extradata = static_cast<uint8_t*>(av_mallocz(ps.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    std::memcpy(np->v->extradata, ps.data(), ps.size());
    np->v->extradata_size = int(ps.size());
    params_ = std::move(np);
    return true;
}

void Recorder::deliver(AVPacket* p, bool video) {
    const bool key = (p->flags & AV_PKT_FLAG_KEY) != 0;
    if (video && key && venc_->codec_id == AV_CODEC_ID_HEVC && takeHevcHeaders(p) && rec_ && rec_->offV < 0) {
        std::shared_ptr<Params> par;
        { std::lock_guard l(ringM_); par = params_; }
        rec_->close();
        auto m = std::make_unique<Mux>();
        std::string err;
        if (m->open(recFile_, *par, true, err)) rec_ = std::move(m);
        else { rec_.reset(); recording_ = false; message("Could not open the file: " + err, true); }
    }
    if (rec_ && !rec_->write(p, video, key)) finishRecording();   // the disk is full or gone: stop and say so
    if (replayOn_.load()) {
        Pkt k;
        k.p = p; k.video = video; k.key = key; k.gen = video ? gen_ : 0;
        k.sec = double(p->pts) * (video ? av_q2d(kVideoTb) : av_q2d(kAudioTb));
        std::lock_guard l(ringM_);
        ring_.push_back(k);
        trimRing();
    } else {
        av_packet_free(&p);
    }
}

// Keeps replaySeconds + a little more, always starting at a video key frame.
void Recorder::trimRing() {
    if (ring_.empty()) return;
    const double newest = ring_.back().sec;
    const double keep = replaySeconds_.load() + 2.0;
    while (!ring_.empty() && newest - ring_.front().sec > keep) {
        // find the next video key frame after the front; only drop up to it
        size_t next = 1;
        while (next < ring_.size() && !(ring_[next].video && ring_[next].key)) ++next;
        if (next >= ring_.size() || newest - ring_[next].sec < replaySeconds_.load()) break;
        for (size_t i = 0; i < next; ++i) av_packet_free(&ring_[i].p);
        ring_.erase(ring_.begin(), ring_.begin() + long(next));
    }
}

bool Recorder::saveReplay(const std::string& path) {
    std::vector<Pkt> copy;
    std::shared_ptr<Params> par;
    {
        std::lock_guard l(ringM_);
        if (ring_.empty() || !params_) return false;
        par = params_;
        uint64_t gen = 0;
        for (auto it = ring_.rbegin(); it != ring_.rend(); ++it) if (it->video) { gen = it->gen; break; }
        const double newest = ring_.back().sec, from = newest - replaySeconds_.load();
        // start at the last key frame at or before 'from' (or the first one)
        size_t start = ring_.size();
        for (size_t i = 0; i < ring_.size(); ++i) {
            if (!(ring_[i].video && ring_[i].key && ring_[i].gen == gen)) continue;
            if (start == ring_.size() || ring_[i].sec <= from) start = i;
            if (ring_[i].sec > from) break;
        }
        if (start == ring_.size()) return false;
        for (size_t i = start; i < ring_.size(); ++i) {
            if (ring_[i].video && ring_[i].gen != gen) continue;
            Pkt k = ring_[i];
            k.p = av_packet_clone(ring_[i].p);
            if (k.p) copy.push_back(k);
        }
    }
    if (copy.empty()) return false;
    std::lock_guard l(saverM_);
    runSaver([this, path, par, copy = std::move(copy)]() mutable {
        Mux m;
        std::string err;
        const bool mkv = path.size() > 4 && path.compare(path.size() - 4, 4, ".mkv") == 0;
        bool ok = m.open(path, *par, false, err, mkv ? "matroska" : "mp4");
        for (auto& k : copy) {
            if (ok && !m.write(k.p, k.video, k.key)) ok = false;
            av_packet_free(&k.p);
        }
        if (!m.close() && err.empty()) err = m.failure;
        if (!m.failure.empty()) { ok = false; if (err.empty()) err = m.failure; }
        message(ok ? "replay-saved:" + path : "Could not save the replay: " + err, !ok);
    });
    return true;
}

} // namespace veyamoox
