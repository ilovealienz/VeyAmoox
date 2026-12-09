// VeyAmoox for Linux: Retro TV look "CRT-Lottes": crt-lottes.slang (libretro/slang-shaders 04d615b, preset
// crt/crt-lottes.slangp) with its default parameters, as a compute shader. Original header:
//
//     PUBLIC DOMAIN CRT STYLED SCAN-LINE SHADER
//       by Timothy Lottes
//
// VeyAmoox changes: see LxRetroCommon.hlsli (compute shader, simulated lines, linear light in and out).
#include "LxRetroCommon.hlsli"

static const float hardScan = -8.0, hardPix = -3.0, warpX = 0.031, warpY = 0.041, maskDark = 0.5, maskLight = 1.5;
static const float shadowMask = 3.0, brightBoost = 1.0, hardBloomPix = -1.5, hardBloomScan = -2.0, bloomAmount = 0.15;
static const float shape = 2.0;

float ToLinear1(float c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
float3 ToLinear(float3 c) { return float3(ToLinear1(c.r), ToLinear1(c.g), ToLinear1(c.b)); }
float ToSrgb1(float c) { return c < 0.0031308 ? c * 12.92 : 1.055 * pow(c, 0.41666) - 0.055; }
float3 ToSrgb(float3 c) { return float3(ToSrgb1(c.r), ToSrgb1(c.g), ToSrgb1(c.b)); }

float3 Fetch(float2 pos, float2 off) {
    pos = (floor(pos * simSize + off) + 0.5) / simSize;
    return ToLinear(brightBoost * SrcGamma(pos));
}
float2 Dist(float2 pos) { pos = pos * simSize; return -((pos - floor(pos)) - 0.5); }
float Gaus(float pos, float scale) { return exp2(scale * pow(abs(pos), shape)); }
float3 Horz3(float2 pos, float off) {
    float3 b = Fetch(pos, float2(-1, off)), c = Fetch(pos, float2(0, off)), d = Fetch(pos, float2(1, off));
    float dst_ = Dist(pos).x;
    float wb = Gaus(dst_ - 1.0, hardPix), wc = Gaus(dst_, hardPix), wd = Gaus(dst_ + 1.0, hardPix);
    return (b * wb + c * wc + d * wd) / (wb + wc + wd);
}
float3 Horz5(float2 pos, float off) {
    float3 a = Fetch(pos, float2(-2, off)), b = Fetch(pos, float2(-1, off)), c = Fetch(pos, float2(0, off));
    float3 d = Fetch(pos, float2(1, off)), e = Fetch(pos, float2(2, off));
    float dst_ = Dist(pos).x;
    float wa = Gaus(dst_ - 2.0, hardPix), wb = Gaus(dst_ - 1.0, hardPix), wc = Gaus(dst_, hardPix);
    float wd = Gaus(dst_ + 1.0, hardPix), we = Gaus(dst_ + 2.0, hardPix);
    return (a * wa + b * wb + c * wc + d * wd + e * we) / (wa + wb + wc + wd + we);
}
float3 Horz7(float2 pos, float off) {
    float3 a = Fetch(pos, float2(-3, off)), b = Fetch(pos, float2(-2, off)), c = Fetch(pos, float2(-1, off));
    float3 d = Fetch(pos, float2(0, off)), e = Fetch(pos, float2(1, off)), f = Fetch(pos, float2(2, off)), g = Fetch(pos, float2(3, off));
    float dst_ = Dist(pos).x;
    float s = hardBloomPix;
    float wa = Gaus(dst_ - 3.0, s), wb = Gaus(dst_ - 2.0, s), wc = Gaus(dst_ - 1.0, s), wd = Gaus(dst_, s);
    float we = Gaus(dst_ + 1.0, s), wf = Gaus(dst_ + 2.0, s), wg = Gaus(dst_ + 3.0, s);
    return (a * wa + b * wb + c * wc + d * wd + e * we + f * wf + g * wg) / (wa + wb + wc + wd + we + wf + wg);
}
float Scan(float2 pos, float off) { return Gaus(Dist(pos).y + off, hardScan); }
float BloomScan(float2 pos, float off) { return Gaus(Dist(pos).y + off, hardBloomScan); }
float3 Tri(float2 pos) {
    return Horz3(pos, -1.0) * Scan(pos, -1.0) + Horz5(pos, 0.0) * Scan(pos, 0.0) + Horz3(pos, 1.0) * Scan(pos, 1.0);
}
float3 Bloom(float2 pos) {
    return Horz5(pos, -2.0) * BloomScan(pos, -2.0) + Horz7(pos, -1.0) * BloomScan(pos, -1.0) + Horz7(pos, 0.0) * BloomScan(pos, 0.0) +
           Horz7(pos, 1.0) * BloomScan(pos, 1.0) + Horz5(pos, 2.0) * BloomScan(pos, 2.0);
}
float2 Warp(float2 pos) {
    pos = pos * 2.0 - 1.0;
    pos *= float2(1.0 + (pos.y * pos.y) * warpX, 1.0 + (pos.x * pos.x) * warpY);
    return pos * 0.5 + 0.5;
}
float3 Mask(float2 pos) {   // shadowMask 3: stretched VGA style shadow mask
    float3 mask = maskDark;
    pos.x += pos.y * 3.0;
    pos.x = frac(pos.x * 0.166666666);
    if (pos.x < 0.333) mask.r = maskLight;
    else if (pos.x < 0.666) mask.g = maskLight;
    else mask.b = maskLight;
    return mask;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dstW || id.y >= dstH) return;
    RetroSetup();
    const float2 vTexCoord = (float2(id.xy) + 0.5) / float2(dstW, dstH);
    const float2 pos = Warp(vTexCoord);
    float3 c = Tri(pos) + Bloom(pos) * bloomAmount;
    c *= Mask(float2(id.xy) + 0.5);
    if (any(pos < 0.0001) || any(pos > 0.9999)) c = 0;   // (outside the curved screen)
    RetroWrite(id.xy, ToSrgb(max(c, 0.0)));
}
