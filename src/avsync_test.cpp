// VeyAmoox for Linux: checks AvSync with a made-up sync clip (60 fps flashes once a second, a 1 kHz beep 45 ms later,
// noise on both). Exit 0 when the measured offset is within one frame.
#include "AvSync.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <thread>
#include <vector>

int main() {
    using namespace veyamoox;
    for (double want : {45.0, -30.0, 0.0}) {
        AvSync s;
        s.start();
        const auto t0 = AvSync::Clock::now();
        std::mt19937 rng(7);
        std::normal_distribution<float> n(0, 1);
        const int W = 320, H = 180;
        std::vector<uint8_t> y(size_t(W) * H);
        const double total = 8000;
        for (double t = 0; t < total; t += 1000.0 / 60) {   // pictures
            const double ph = std::fmod(t, 1000.0);
            const bool flash = ph >= 500 && ph < 500 + 2 * 1000.0 / 60;
            for (auto& p : y) p = uint8_t(std::clamp(int((flash ? 230 : 20) + n(rng) * 6), 0, 255));
            s.pushVideo(y.data(), W, H, W, t0 + std::chrono::microseconds(int64_t(t * 1000)));
        }
        std::vector<int16_t> pcm(480 * 2);
        for (int blk = 0; blk * 10.0 < total; ++blk) {   // sound, 10 ms blocks
            for (int i = 0; i < 480; ++i) {
                const double t = blk * 10.0 + i / 48.0;
                const double ph = std::fmod(t - want + 10000, 1000.0);
                double v = n(rng) * 200;
                if (ph >= 500 && ph < 560) v += 12000 * std::sin(2 * M_PI * 1000 * t / 1000);
                pcm[2 * i] = pcm[2 * i + 1] = int16_t(std::clamp(v, -32768.0, 32767.0));
            }
            s.pushAudio(pcm.data(), 480, t0 + std::chrono::microseconds(int64_t(blk * 10000)));
        }
        const auto r = s.finish();
        std::printf("want %+.0f ms: ok %d flashes %d beeps %d pairs %d offset %+.1f spread %.1f\n", want, r.ok, r.flashes,
                    r.beeps, r.pairs, r.offsetMs, r.spreadMs);
        if (!r.ok || std::abs(r.offsetMs - want) > 1000.0 / 60) return 1;
    }
    std::puts("avsync ok");
    return 0;
}
