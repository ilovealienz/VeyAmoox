// VeyAmoox for Linux: Retro TV look "zfast-CRT": zfast_crt_finemask.slang / zfast_crt_impl.inc (libretro/slang-shaders
// 04d615b, preset crt/zfast-crt.slangp: filter_linear = true) with its default parameters, as a compute shader.
// Original header:
//
//     zfast_crt_standard - A simple, fast CRT shader.
//
//     Copyright (C) 2017 Greg Hogan (SoltanGris42)
//
//     This program is free software; you can redistribute it and/or modify it
//     under the terms of the GNU General Public License as published by the Free
//     Software Foundation; either version 2 of the License, or (at your option)
//     any later version.
//
// VeyAmoox changes: see LxRetroCommon.hlsli; the linear filter of the source is done by hand between the simulated
// pixels (their colours are SrcGamma's averages).
#include "LxRetroCommon.hlsli"

static const float BLURSCALEX = 0.30, LOWLUMSCAN = 6.0, HILUMSCAN = 8.0, BRIGHTBOOST = 1.25, MASK_DARK = 0.25, MASK_FADE = 0.8;

float3 Bilinear(float2 p) {   // p: 0..1 of the simulated picture
    const float2 q = p * simSize - 0.5, f = frac(q), b = (floor(q) + 0.5) * simInv;
    return lerp(lerp(SrcGamma(b), SrcGamma(b + float2(simInv.x, 0)), f.x),
                lerp(SrcGamma(b + float2(0, simInv.y)), SrcGamma(b + simInv), f.x), f.y);
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dstW || id.y >= dstH) return;
    RetroSetup();
    const float2 vTexCoord = (float2(id.xy) + 0.5) / float2(dstW, dstH);
    const float maskFade = 0.3333 * MASK_FADE;
    float2 p = vTexCoord * simSize;
    const float2 i = floor(p) + 0.50;
    const float2 f = p - i;
    p = (i + 4.0 * f * f * f) * simInv;
    p.x = lerp(p.x, vTexCoord.x, BLURSCALEX);
    const float Y = f.y * f.y, YY = Y * Y;
    const float whichmask = frac(floor(vTexCoord.x * float(dstW)) * -0.4999);   // FINEMASK
    const float mask = 1.0 + float(whichmask < 0.5) * -MASK_DARK;
    const float3 colour = Bilinear(p);
    const float scanLineWeight = (BRIGHTBOOST - LOWLUMSCAN * (Y - 2.05 * YY));
    const float scanLineWeightB = 1.0 - HILUMSCAN * (YY - 2.8 * YY * Y);
    RetroWrite(id.xy, colour * lerp(scanLineWeight * mask, scanLineWeightB, dot(colour, maskFade)));
}
