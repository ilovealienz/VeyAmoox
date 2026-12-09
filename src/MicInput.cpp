#include "MicInput.h"

#include <pthread.h>
#include <pulse/error.h>
#include <pulse/simple.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

extern "C" {
#include "rnnoise.h"
}

namespace veyamoox {

void MicInput::start(const std::string& device, Sink sink) {
    stop();
    { std::lock_guard l(m_); error_.clear(); device_ = device; }
    run_ = true;
    t_ = std::thread([this, device, sink = std::move(sink)] { loop(device, sink); });
}

void MicInput::stop() {
    run_ = false;
    if (t_.joinable()) t_.join();
    level_ = 0.0f;
}

void MicInput::loop(std::string device, Sink sink) {
    pthread_setname_np(pthread_self(), "vx-mic");
    constexpr int kBlock = 480;   // 10 ms at 48 kHz: RNNoise's frame
    const pa_sample_spec ss{PA_SAMPLE_FLOAT32LE, 48000, 1};
    pa_buffer_attr attr{};
    attr.maxlength = uint32_t(-1);
    attr.fragsize = kBlock * sizeof(float) * 2;   // ~20 ms: little delay, few wake-ups
    int err = 0;
    pa_simple* s = pa_simple_new(nullptr, "VeyAmoox", PA_STREAM_RECORD, device.empty() ? nullptr : device.c_str(), "Microphone",
                                 &ss, nullptr, &attr, &err);
    if (!s) {
        std::lock_guard l(m_);
        error_ = pa_strerror(err);
        std::fprintf(stderr, "Microphone: %s\n", error_.c_str());
        run_ = false;
        return;
    }
    std::fprintf(stderr, "Microphone: on (%s)\n", device.empty() ? "default input" : device.c_str());
    DenoiseState* dn = rnnoise_create(nullptr);
    std::vector<float> in(kBlock), out(kBlock);
    while (run_.load()) {
        if (pa_simple_read(s, in.data(), in.size() * sizeof(float), &err) < 0) {
            std::lock_guard l(m_);
            error_ = pa_strerror(err);
            break;
        }
        // (the block's first sample was captured about its own length plus the server's latency ago)
        const pa_usec_t lat = pa_simple_get_latency(s, &err);
        const auto t = Clock::now() - std::chrono::microseconds(int64_t(lat) + 10000);
        if (denoise_.load() && dn) {   // RNNoise works on 16-bit-scaled samples
            for (int i = 0; i < kBlock; ++i) in[i] *= 32768.0f;
            rnnoise_process_frame(dn, out.data(), in.data());
            for (int i = 0; i < kBlock; ++i) out[i] /= 32768.0f;
        } else {
            out = in;
        }
        const float g = gain_.load();
        float peak = 0.0f;
        for (float& v : out) { v = std::clamp(v * g, -1.0f, 1.0f); peak = std::max(peak, std::fabs(v)); }
        level_ = peak;
        if (sink) sink(out.data(), kBlock, t);
    }
    if (dn) rnnoise_destroy(dn);
    pa_simple_free(s);
    level_ = 0.0f;
    run_ = false;   // (also after a read error: running() then says so)
    std::fprintf(stderr, "Microphone: off\n");
}

} // namespace veyamoox
