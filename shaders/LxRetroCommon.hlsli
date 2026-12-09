// VeyAmoox for Linux: what the Retro TV looks other than CRT-Geom share (LxCrtLottes, LxCrtEasymode, LxZfastCrt,
// LxZfastLcd). Each is a port of a libretro slang shader (libretro/slang-shaders commit 04d615b) to a compute shader:
// one thread per output pixel, the vertex stage worked out per pixel, the same parameters as the libretro preset.
//
// The game's own pixel grid (libretro's SourceSize) is "simSize": the source, or the lines VeyAmoox simulates (240 /
// 480) on a capture card's scaled-up picture, where each simulated pixel averages the source rows it covers. VeyAmoox
// works in linear light: the shaders get the source gamma-encoded (2.2) as libretro hands it to them, and their result
// (meant for a 2.2 display) goes back to linear light.
cbuffer RetroParams : register(b0) {
    uint srcW; uint srcH;          // the source picture
    uint dstW; uint dstH;          // the output
    uint frame;                    // FrameCount
    float simW; float simH;        // the simulated game pixels (0 = the source size)
    uint pad0;
};
Texture2D<float4> src : register(t0);
RWTexture2D<float4> dst : register(u0);
SamplerState pointClamp : register(s0);

static float2 simSize, simInv;
static uint taps;

void RetroSetup() {
    simSize = float2(simW > 0.5 ? simW : float(srcW), simH > 0.5 ? simH : float(srcH));
    simInv = 1.0 / simSize;
    taps = clamp(uint(round(float(srcH) / simSize.y)), 1u, 8u);
}

// the source at c (0..1, a point filter as the presets use), gamma-encoded, rows of a simulated line averaged
float3 SrcGamma(float2 c) {
    float3 s = 0;
    const float step = simInv.y / float(taps);
    for (uint k = 0; k < taps; ++k)
        s += src.SampleLevel(pointClamp, float2(c.x, c.y + (float(k) + 0.5) * step - 0.5 * simInv.y), 0).rgb;
    return pow(saturate(s / float(taps)), 1.0 / 2.2);
}

// a result for a 2.2 display back to linear light
void RetroWrite(uint2 p, float3 c) { dst[p] = float4(pow(max(c, 0.0), 2.2), 1.0); }
