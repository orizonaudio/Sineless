// How what is drawn from the audio (the traces and the shading) is dimmed, as
// mac/MetalTraceRenderer.mm's Fade: its colour moved a share of the way from `screen`'s, `whole`
// over the whole screen (Waiting) times `keep` between `from` and `to` (the previous cycle right
// of a Beats playhead), in device pixels from the left. Laid out as D3D11TraceRenderer.cpp's Fade.
struct Fade
{
    float4 screen;
    float from;
    float to;
    float keep;
    float whole;
};

// A colour in pixel column `pixel` under the fade, moved toward the screen's: all over, and by the
// share of the pixel [pixel, pixel + 1) the faded span covers, as the page's dimming covers whole
// columns.
float3 dimmed(float3 colour, float pixel, Fade fade)
{
    float covered = clamp(min(pixel + 1.0, fade.to) - max(pixel, fade.from), 0.0, 1.0);
    float keep = fade.whole * (1.0 - (1.0 - fade.keep) * covered);
    return fade.screen.rgb + keep * (colour - fade.screen.rgb);
}
