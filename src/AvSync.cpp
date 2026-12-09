// VeyAmoox for Linux: A/V sync measurement (see AvSync.h).
#include "AvSync.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace veyamoox {

static constexpr int kRate = 48000, kBlock = 240;   // 5 ms

void AvSync::start() {
    std::lock_guard l(m_);
    luma_.clear(); env_.clear(); pend_.clear();
    t0_ = Clock::now();
    pendMs_ = 0;
    running_ = true;
}

void AvSync::pushVideo(const uint8_t* y, int w, int h, int stride, Clock::time_point t) {
    if (!running_ || !y || w <= 0 || h <= 0) return;
    // the middle of the picture (a sync clip's flash may be a box; borders and overlays stay out)
    uint64_t sum = 0, n = 0;
    const int sx = std::max(1, w / 64), sy = std::max(1, h / 36);
    for (int yy = h / 4; yy < h * 3 / 4; yy += sy)
        for (int xx = w / 4; xx < w * 3 / 4; xx += sx) { sum += y[size_t(yy) * size_t(stride) + size_t(xx)]; ++n; }
    std::lock_guard l(m_);
    luma_.push_back({std::chrono::duration<double, std::milli>(t - t0_).count(), n ? float(sum) / float(n) : 0.0f});
}

void AvSync::pushAudio(const int16_t* pcm, int frames, Clock::time_point t) {
    if (!running_ || !pcm) return;
    std::lock_guard l(m_);
    const double tms = std::chrono::duration<double, std::milli>(t - t0_).count();
    if (pend_.empty()) pendMs_ = tms;
    for (int i = 0; i < frames; ++i) {
        pend_.push_back(int16_t((int(pcm[2 * i]) + int(pcm[2 * i + 1])) / 2));
        if (int(pend_.size()) == kBlock) {
            int peak = 0;
            for (int16_t s : pend_) peak = std::max(peak, std::abs(int(s)));
            env_.push_back({pendMs_, float(peak)});
            pend_.clear();
            pendMs_ = tms + double(i + 1) * 1000.0 / kRate;
        }
    }
}

// rising edges: the value crosses the middle between its quiet level and its peak, after staying under it for 'holdMs'
// (a picture is on screen from its time on, so its edge is not interpolated; the sound's 5 ms blocks are)
static std::vector<double> onsets(const std::vector<std::pair<double, float>>& v, float minSwing, double holdMs, bool interp) {
    std::vector<double> out;
    if (v.size() < 4) return out;
    std::vector<float> s;
    for (auto& p : v) s.push_back(p.second);
    std::vector<float> sorted = s;
    std::sort(sorted.begin(), sorted.end());
    const float lo = sorted[sorted.size() / 5], hi = sorted[sorted.size() - 1 - sorted.size() / 200];
    if (hi - lo < minSwing) return out;
    const float th = lo + (hi - lo) * 0.5f;
    double lastLow = -1e9;
    bool above = s[0] > th;
    for (size_t i = 0; i < v.size(); ++i) {
        if (s[i] > th) {
            if (!above && v[i].first - lastLow >= 0 && (out.empty() || v[i].first - out.back() > holdMs)) {
                // between the last sample under and this one, where the crossing was
                double t = v[i].first;
                if (interp && i > 0 && s[i] != s[i - 1]) {
                    const double f = double(th - s[i - 1]) / double(s[i] - s[i - 1]);
                    t = v[i - 1].first + f * (v[i].first - v[i - 1].first);
                }
                out.push_back(t);
            }
            above = true;
        } else {
            above = false;
            lastLow = v[i].first;
        }
    }
    return out;
}

AvSync::Result AvSync::finish() {
    std::lock_guard l(m_);
    running_ = false;
    Result r;
    const auto fl = onsets(luma_, 40.0f, 300.0, false);
    const auto bp = onsets(env_, 1500.0f, 300.0, true);
    r.flashes = int(fl.size());
    r.beeps = int(bp.size());
    std::vector<double> gaps;
    for (double f : fl) {
        double best = 1e9;
        for (double b : bp) if (std::abs(b - f) < std::abs(best)) best = b - f;
        if (std::abs(best) <= 450.0) gaps.push_back(best);
    }
    r.pairs = int(gaps.size());
    if (gaps.size() >= 3) {
        std::sort(gaps.begin(), gaps.end());
        r.offsetMs = gaps[gaps.size() / 2];
        r.spreadMs = gaps[gaps.size() * 3 / 4] - gaps[gaps.size() / 4];
        r.ok = r.spreadMs <= 60.0;
    }
    luma_.clear(); env_.clear(); pend_.clear();
    return r;
}

} // namespace veyamoox
