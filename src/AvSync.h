// VeyAmoox for Linux: measures how far the sound is from the picture, with an A/V sync test clip played on the source
// (a white flash with a beep, about once a second; any "AV sync test" video). It sees the pictures as they are put on
// screen and the sound as it is heard (the times recordings use), finds each flash and each beep, pairs them and takes
// the median gap. A positive offset: the sound comes after the picture.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <vector>

namespace veyamoox {

class AvSync {
public:
    using Clock = std::chrono::steady_clock;
    void start();
    bool running() const { return running_; }
    // Y plane (8 bit) of a picture shown at t (any thread)
    void pushVideo(const uint8_t* y, int w, int h, int stride, Clock::time_point t);
    // 48 kHz interleaved stereo s16, the first sample heard at t (any thread)
    void pushAudio(const int16_t* pcm, int frames, Clock::time_point t);
    struct Result {
        bool ok = false;
        int flashes = 0, beeps = 0, pairs = 0;
        double offsetMs = 0;   // median (sound - picture)
        double spreadMs = 0;   // the middle half of the gaps (how steady)
    };
    Result finish();       // stops and evaluates

private:
    std::mutex m_;
    std::atomic<bool> running_{false};
    Clock::time_point t0_{};
    std::vector<std::pair<double, float>> luma_;   // (ms since start, mean 0..255)
    std::vector<std::pair<double, float>> env_;    // (ms, peak 0..32767 of a 5 ms block)
    std::vector<int16_t> pend_;                    // mono samples not yet a whole block
    double pendMs_ = 0;
};

} // namespace veyamoox
