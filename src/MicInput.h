// VeyAmoox for Linux: the microphone for recordings, the replay and the live stream (a commentary track).
//
// Read with PulseAudio's simple API (PipeWire's pulse server too) as 48 kHz mono float in 10 ms blocks, the size
// RNNoise works in. Noise suppression is RNNoise (Xiph, BSD-3, third_party/rnnoise): it keeps the voice and takes away
// fans, keyboards and hum. The blocks go to the recorder, which mixes them into the game's sound; they never reach the
// speakers.
#pragma once
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace veyamoox {

class MicInput {
public:
    using Clock = std::chrono::steady_clock;
    using Sink = std::function<void(const float* mono, int frames, Clock::time_point t)>;   // 48 kHz, -1..1

    ~MicInput() { stop(); }
    // device: a PulseAudio source name ("" = the system's default input)
    void start(const std::string& device, Sink sink);
    void stop();
    bool running() const { return run_.load(); }
    void setDenoise(bool on) { denoise_ = on; }
    void setGain(float g) { gain_ = g; }
    float level() const { return level_.load(); }   // the last block's peak after gain (0..1), for a meter
    std::string error() const { std::lock_guard l(m_); return error_; }
    void clearError() { std::lock_guard l(m_); error_.clear(); }   // (another device or a new try)
    std::string device() const { std::lock_guard l(m_); return device_; }

private:
    void loop(std::string device, Sink sink);
    std::thread t_;
    std::atomic<bool> run_{false}, denoise_{true};
    std::atomic<float> gain_{1.0f}, level_{0.0f};
    mutable std::mutex m_;
    std::string error_, device_;
};

} // namespace veyamoox
