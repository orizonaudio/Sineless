// The traces' layer over the screen (as mac/MetalTraceRenderer.mm's layerFragment): its colour,
// kept premultiplied, moved toward the screen's by the fade, as `dimmed` moves a colour that is not
// premultiplied; its coverage kept.

#include "Fade.hlsli"

// Laid out as D3D11TraceRenderer.cpp's Fade.
cbuffer LayerConstants : register(b0)
{
    Fade fade;
};

Texture2D<float4> layer : register(t0);

float4 main(float4 position : SV_Position) : SV_Target
{
    float4 kept = layer.Load(int3(int2(position.xy), 0));
    if (kept.a <= 0.0) {
        discard;
    }
    float pixel = floor(position.x);
    float covered = clamp(min(pixel + 1.0, fade.to) - max(pixel, fade.from), 0.0, 1.0);
    float keep = fade.whole * (1.0 - (1.0 - fade.keep) * covered);
    return float4(keep * kept.rgb + (1.0 - keep) * fade.screen.rgb * kept.a, kept.a);
}
