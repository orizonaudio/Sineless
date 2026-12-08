// The band pass's pixel stage (as mac/MetalTraceRenderer.mm's bandFragment): the band's colour,
// with the share of the pixel a soft edge covers.

#include "Band.hlsli"

// sRGB's encoding of a linear value (IEC 61966-2-1). The value is a coverage, never negative: its
// absolute value says so to the compiler, which otherwise warns that pow has no answer for one.
float srgbEncoded(float value)
{
    return value <= 0.0031308 ? 12.92 * value : 1.055 * pow(abs(value), 1.0 / 2.4) - 0.055;
}

// How much of the pixel [pixel, pixel + 1) lies between low and high (TraceGeometry's
// bandCoverage).
float covers(float pixel, float low, float high)
{
    return clamp(min(pixel + 1.0, high) - max(pixel, low), 0.0, 1.0);
}

float4 main(BandPixel corners) : SV_Target
{
    Band band = bands[corners.band];
    float2 pixel = floor(float2(corners.position.x, u.canvas.y - corners.position.y));
    float coverage = 1.0;
    if (band.softX != 0) {
        if (band.softness > 0.0) {
            // The box blurred by a box `softness` wide: the overlap averaged over shifts across it
            // (exact enough at 16, the overlap being linear between its corners).
            float sum = 0.0;
            for (int shiftIndex = 0; shiftIndex < 16; ++shiftIndex) {
                float shift = band.softness * ((float(shiftIndex) + 0.5) / 16.0 - 0.5);
                sum += covers(pixel.x, band.left + shift, band.right + shift);
            }
            coverage *= sum / 16.0;
        } else {
            coverage *= covers(pixel.x, band.left, band.right);
        }
    }
    if (band.softY != 0) {
        coverage *= covers(pixel.y, band.bottom, band.top);
    }
    // Blending mixes sRGB values: a pixel half covered would give off about a fifth of the light,
    // so a line between two pixels would dim and one moving by fractions of a pixel would flash.
    // Over the dark screen, coverage encoded as sRGB gives off the light it covers.
    coverage = band.colour.a * (band.linearCoverage != 0 ? srgbEncoded(coverage) : coverage);
    if (coverage <= 0.0) {
        discard;
    }
    return float4(dimmed(band.colour.rgb, pixel.x, u.fade), coverage);
}
