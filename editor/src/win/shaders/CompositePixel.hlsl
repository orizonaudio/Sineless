// The composite pass's pixel stage (trace-renderer.ts's composite shader, as
// mac/MetalTraceRenderer.mm's compositeFragment): the traces layered over the screen once, each
// from its channel of the coverage targets, in its colour.

#include "Fade.hlsli"

// Laid out as D3D11TraceRenderer.cpp's CompositeUniforms: the counts fill half a 16-byte row, and
// the fade, a struct, starts the next (at 272).
struct CompositeUniforms
{
    float4 colours[16];
    int traces;
    int attachments;
    Fade fade;
};

cbuffer CompositeConstants : register(b0)
{
    CompositeUniforms u;
};

Texture2D<float4> target0 : register(t0);
Texture2D<float4> target1 : register(t1);
Texture2D<float4> target2 : register(t2);
Texture2D<float4> target3 : register(t3);

// One trace over those before it. Each step with its own fixed indices: an array indexed at run
// time is kept in slow memory (trace-renderer.ts, compositeLayering).
#define LAYER(k, coverage, channel)                                                                \
    if (k < u.traces) {                                                                            \
        float a = u.colours[k].a * coverage.channel;                                               \
        rgb = rgb * (1.0 - a) + u.colours[k].rgb * a;                                              \
        alpha = alpha * (1.0 - a) + a;                                                             \
    }

float4 main(float4 position : SV_Position) : SV_Target
{
    int3 at = int3(int2(position.xy), 0);
    float4 none = float4(0.0, 0.0, 0.0, 0.0);
    float4 coverage0 = target0.Load(at);
    float4 coverage1 = u.attachments > 1 ? target1.Load(at) : none;
    float4 coverage2 = u.attachments > 2 ? target2.Load(at) : none;
    float4 coverage3 = u.attachments > 3 ? target3.Load(at) : none;
    float3 rgb = float3(0.0, 0.0, 0.0);
    float alpha = 0.0;
    LAYER(0, coverage0, r)
    LAYER(1, coverage0, g)
    LAYER(2, coverage0, b)
    LAYER(3, coverage0, a)
    LAYER(4, coverage1, r)
    LAYER(5, coverage1, g)
    LAYER(6, coverage1, b)
    LAYER(7, coverage1, a)
    LAYER(8, coverage2, r)
    LAYER(9, coverage2, g)
    LAYER(10, coverage2, b)
    LAYER(11, coverage2, a)
    LAYER(12, coverage3, r)
    LAYER(13, coverage3, g)
    LAYER(14, coverage3, b)
    LAYER(15, coverage3, a)
    if (alpha <= 0.0) {
        discard;
    }
    // The traces dim as one group, as a layer with an opacity is composited.
    return float4(dimmed(rgb / alpha, floor(position.x), u.fade), alpha);
}
