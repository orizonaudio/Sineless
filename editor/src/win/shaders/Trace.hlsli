// What the trace pass's two stages share: the page's trace shaders (ui/src/render/trace-renderer.ts)
// in HLSL, line for line as the macOS editor has them in Metal Shading Language
// (mac/MetalTraceRenderer.mm), with the names HLSL reserves changed (line, point, in, out).
// Direct3D's pixel positions count down from the top, as Metal's: the shaders turn them into the
// page's, from the bottom left, so the arithmetic is the page's.

// Laid out as D3D11TraceRenderer.cpp's TraceUniforms: scalars only, so both sides agree without
// packing rules.
struct TraceUniforms
{
    int count;
    int stride;
    float offset;
    float positions;
    float frameLeft;
    float frameScale;
    float center;
    float halfHeight;
    float scale;
    float lineHalf;
    float canvasX;
    float canvasY;
    uint first;
    int dotEvery;
    float dotRadius;
    int thin;
    int fill;
    float piecePad;
    int firstPoint;
};

cbuffer TraceConstants : register(b0)
{
    TraceUniforms u;
};

float pixelX(float index)
{
    return (u.frameLeft + index / u.positions * u.frameScale) * u.canvasX;
}

float pixelY(float value)
{
    float halfPixels = u.halfHeight * 0.5 * u.canvasY;
    float limit = u.scale * 1e15 / halfPixels;
    return (u.center + 1.0) * 0.5 * u.canvasY + clamp(value, -limit, limit) / u.scale * halfPixels;
}

float2 laneRows()
{
    float margin = u.lineHalf + 1.0 + (u.dotEvery > 0 ? u.dotRadius : 0.0);
    return float2((u.center - u.halfHeight + 1.0) * 0.5 * u.canvasY - margin,
                  (u.center + u.halfHeight + 1.0) * 0.5 * u.canvasY + margin);
}

// One piece of a point: its part (0, what lies between it and the next point; 1 and 2, the upper
// and lower lines to the next point; 3, the point alone where it has no neighbour; 4, a sample's
// dot) and what the part is measured from, the same at each of its corners.
struct TracePiece
{
    float4 position : SV_Position;
    nointerpolation float2 here : HERE;
    nointerpolation float2 next : NEXT;
    nointerpolation int part : PART;
    nointerpolation float4 span : SPAN;
};
