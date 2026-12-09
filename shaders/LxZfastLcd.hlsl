// VeyAmoox for Linux: Retro TV look "LCD" (handhelds): zfast_lcd.slang (libretro/slang-shaders 04d615b, preset
// handheld/zfast-lcd.slangp) with its default parameters, as a compute shader. Original header:
//
//     zfast_lcd_standard - A very simple LCD shader meant to be used at 1080p
//         on the raspberry pi 3.
//
//     Copyright (C) 2017 Greg Hogan (SoltanGris42)
//     This program is free software; you can redistribute it and/or modify it
//     under the terms of the GNU General Public License as published by the Free
//     Software Foundation; either version 2 of the License, or (at your option)
//     any later version.
//
// VeyAmoox changes: see LxRetroCommon.hlsli. The "GBA gamma hack" (on by default) is kept.
#include "LxRetroCommon.hlsli"

static const float BORDERMULT = 14.0, GBAGAMMA = 1.0;

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    if (id.x >= dstW || id.y >= dstH) return;
    RetroSetup();
    const float2 vTexCoord = (float2(id.xy) + 0.5) / float2(dstW, dstH);
    const float2 texcoordInPixels = vTexCoord * simSize;
    const float2 centerCoord = floor(texcoordInPixels) + 0.5;
    const float2 distFromCenter = abs(centerCoord - texcoordInPixels);
    float Y = max(distFromCenter.x, distFromCenter.y);
    Y = Y * Y;
    const float YY = Y * Y, YYY = YY * Y;
    const float LineWeight = 1.0 - BORDERMULT * (YY - 2.7 * YYY);
    float3 colour = SrcGamma(centerCoord * simInv) * LineWeight;
    if (GBAGAMMA > 0.5) colour *= 0.6 + 0.4 * colour;
    RetroWrite(id.xy, colour);
}
