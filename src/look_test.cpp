// Retro TV looks: veyamoox-look-test <shaderDir> <out dir>
// Draws a made-up 320x240 pixel-art picture, shown as a capture card would send it (scaled up to 1280x960), through
// Retro TV's five looks at 240 lines to 1920x1440, writes each as <out dir>/look-<n>.ppm, and checks that every look
// draws a picture with its scanlines / grid (rows that differ) and about the source's brightness.
#include "EnhanceChain.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>
using namespace veyamoox;

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: %s <shaderDir> <out dir>\n", argv[0]); return 2; }
    VkContext ctx; std::string err;
    if (!ctx.init(err)) { std::fprintf(stderr, "vk: %s\n", err.c_str()); return 1; }
    EnhanceChain chain(ctx, argv[1]);
    if (!chain.init(err)) { std::fprintf(stderr, "init: %s\n", err.c_str()); return 1; }
    const int W = 1280, H = 960;   // 320x240 game pixels, 4x
    std::vector<uint8_t> rgba(size_t(W) * H * 4);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const int gx = x / 4, gy = y / 4;
            uint8_t* p = &rgba[(size_t(y) * W + x) * 4];
            const bool sky = gy < 150, block = (gx / 16 + gy / 16) % 2 == 0;
            p[0] = sky ? 90 : (block ? 200 : 120); p[1] = sky ? 140 : (block ? 90 : 60); p[2] = sky ? 230 : 40; p[3] = 255;
            if (gx > 140 && gx < 180 && gy > 90 && gy < 130) { p[0] = 250; p[1] = 220; p[2] = 40; }   // a coin
        }
    EnhanceSettings s;
    s.enabled = true; s.retroTv = true; s.retroLines = 240; s.scale = 1.5f;
    int failures = 0;
    const char* names[] = {"CRT-Geom", "CRT-Lottes", "CRT-Easymode", "zfast-CRT", "LCD"};
    for (int look = 0; look < 5; ++look) {
        s.retroLook = look;
        EnhanceChain::StreamFrame f;
        for (int k = 0; k < 3 && !f.rgba.size(); ++k) {
            LiveInput in;
            in.fmt = LiveInput::RGBA; in.data = rgba.data(); in.size = rgba.size(); in.w = W; in.h = H; in.stride = W * 4;
            s.fitW = 1920; s.fitH = 1440;
            chain.requestScreenshot();
            ctx.beginFrame();
            std::string e;
            if (!chain.recordLive(ctx.cmd(), 0, in, s, e, 16.7f)) { std::fprintf(stderr, "%s: %s\n", names[look], e.c_str()); }
            if (!ctx.submitAndWait(e)) { std::fprintf(stderr, "submit: %s\n", e.c_str()); return 1; }
            chain.pollScreenshot(f);
        }
        if (f.rgba.empty()) { std::printf("  FAIL %s: no picture\n", names[look]); ++failures; continue; }
        const std::string path = std::string(argv[2]) + "/look-" + std::to_string(look) + ".ppm";
        if (FILE* o = std::fopen(path.c_str(), "wb")) {
            std::fprintf(o, "P6 %d %d 255\n", f.w, f.h);
            for (size_t i = 0; i < size_t(f.w) * f.h; ++i) std::fwrite(&f.rgba[i * 4], 1, 3, o);
            std::fclose(o);
        }
        // brightness, and how much neighbouring rows differ inside the sky (scanlines / grid lines)
        double mean = 0, rowDiff = 0; int n = 0;
        for (int y = f.h / 8; y < f.h / 3; ++y)
            for (int x = f.w / 4; x < f.w * 3 / 4; x += 4) {
                const uint8_t* a = &f.rgba[(size_t(y) * f.w + x) * 4];
                const uint8_t* b = &f.rgba[(size_t(y + 1) * f.w + x) * 4];
                mean += a[2]; rowDiff += std::abs(int(a[2]) - int(b[2])); ++n;
            }
        mean /= n; rowDiff /= n;
        const bool ok = mean > 60 && mean < 255 && rowDiff > 2;
        std::printf("  %s %-12s %dx%d, sky blue %.0f (source 230), rows differ by %.1f\n", ok ? "ok  " : "FAIL", names[look], f.w, f.h, mean, rowDiff);
        if (!ok) ++failures;
    }
    std::printf("%s\n", failures ? "FAILED" : "all ok");
    return failures ? 1 : 0;
}
