// VeyAmoox for Linux: Retro TV look "CRT-Easymode": crt-easymode.slang (libretro/slang-shaders 04d615b, preset
// crt/crt-easymode.slangp) with its default parameters, as a compute shader. Original header:
//
//     CRT Shader by EasyMode
//     License: GPL
//
//     A flat CRT shader ideally for 1080p or higher displays.
//
// VeyAmoox changes: see LxRetroCommon.hlsli (compute shader, simulated lines, linear light in and out).
#include "LxRetroCommon.hlsli"

static const float SHARPNESS_H = 0.5, SHARPNESS_V = 1.0, MASK_STRENGTH = 0.3, MASK_DOT_WIDTH = 1.0, MASK_DOT_HEIGHT = 1.0;
static const float MASK_STAGGER = 0.0, MASK_SIZE = 1.0, SCANLINE_STRENGTH = 1.0, SCANLINE_BEAM_WIDTH_MIN = 1.5;
static const float SCANLINE_BEAM_WIDTH_MAX = 1.5, SCANLINE_BRIGHT_MIN = 0.35, SCANLINE_BRIGHT_MAX = 0.65, SCANLINE_CUTOFF = 400.0;
static const float GAMMA_INPUT = 2.0, GAMMA_OUTPUT = 1.8, BRIGHT_BOOST = 1.2, DILATION = 1.0;
#define PI 3.141592653589

float4 TEX2D(float2 c) { float4 col = float4(SrcGamma(c), 1.0); return col * lerp(1.0, col, DILATION); }   // dilate
float curve_distance(float x, float sharp) {
    const float x_step = step(0.5, x);
    const float curve = 0.5 - sqrt(0.25 - (x - x_step) * (x - x_step)) * sign(0.5 - x);
    return lerp(x, curve, sharp);
}
float3 filter_lanczos(float4 coeffs, float4 c0, float4 c1, float4 c2, float4 c3) {
    float4 col = c0 * coeffs.x + c1 * coeffs.y + c2 * coeffs.z + c3 * coeffs.w;
    return clamp(col, min(c1, c2), max(c1, c2)).rgb;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dstW || id.y >= dstH) return;
    RetroSetup();
    const float2 OutputSize = float2(dstW, dstH);
    const float2 vTexCoord = (float2(id.xy) + 0.5) / OutputSize;
    const float2 dx = float2(simInv.x, 0.0), dy = float2(0.0, simInv.y);
    const float2 pix_co = vTexCoord * simSize - 0.5;
    const float2 tex_co = (floor(pix_co) + 0.5) * simInv;
    const float2 dist = frac(pix_co);
    const float curve_x = curve_distance(dist.x, SHARPNESS_H * SHARPNESS_H);
    float4 coeffs = PI * float4(1.0 + curve_x, curve_x, 1.0 - curve_x, 2.0 - curve_x);
    coeffs = max(abs(coeffs), 1e-5);
    coeffs = 2.0 * sin(coeffs) * sin(coeffs * 0.5) / (coeffs * coeffs);
    coeffs /= dot(coeffs, 1.0);
    float3 col = filter_lanczos(coeffs, TEX2D(tex_co - dx), TEX2D(tex_co), TEX2D(tex_co + dx), TEX2D(tex_co + 2.0 * dx));
    float3 col2 = filter_lanczos(coeffs, TEX2D(tex_co + dy - dx), TEX2D(tex_co + dy), TEX2D(tex_co + dy + dx), TEX2D(tex_co + dy + 2.0 * dx));
    col = lerp(col, col2, curve_distance(dist.y, SHARPNESS_V));
    col = pow(max(col, 0.0), GAMMA_INPUT / (DILATION + 1.0));
    const float luma = dot(float3(0.2126, 0.7152, 0.0722), col);
    const float bright = (max(col.r, max(col.g, col.b)) + luma) * 0.5;
    const float scan_bright = clamp(bright, SCANLINE_BRIGHT_MIN, SCANLINE_BRIGHT_MAX);
    const float scan_beam = clamp(bright * SCANLINE_BEAM_WIDTH_MAX, SCANLINE_BEAM_WIDTH_MIN, SCANLINE_BEAM_WIDTH_MAX);
    float scan_weight = 1.0 - pow(cos(vTexCoord.y * 2.0 * PI * simSize.y) * 0.5 + 0.5, scan_beam) * SCANLINE_STRENGTH;
    const float mask = 1.0 - MASK_STRENGTH;
    const float2 mod_fac = floor(vTexCoord * OutputSize / float2(MASK_SIZE, MASK_DOT_HEIGHT * MASK_SIZE));
    const int dot_no = int(fmod((mod_fac.x + fmod(mod_fac.y, 2.0) * MASK_STAGGER) / MASK_DOT_WIDTH, 3.0));
    const float3 mask_weight = dot_no == 0 ? float3(1.0, mask, mask) : dot_no == 1 ? float3(mask, 1.0, mask) : float3(mask, mask, 1.0);
    if (simSize.y >= SCANLINE_CUTOFF) scan_weight = 1.0;
    col2 = col;
    col *= scan_weight;
    col = lerp(col, col2, scan_bright);
    col *= mask_weight;
    col = pow(max(col, 0.0), 1.0 / GAMMA_OUTPUT);
    RetroWrite(id.xy, col * BRIGHT_BOOST);
}
