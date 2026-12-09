// The trace pass's vertex stage (trace-renderer.ts's vertex shader, as mac/MetalTraceRenderer.mm's
// traceVertex): five parts of six corners for each point, one instance a point.

#include "Trace.hlsli"

// The frame's values as the bits of its floats, every trace's one after another: a value that is
// not finite (a point not measured) is told by its bits, whatever the compiler makes of a test
// for NaN.
Buffer<uint> values : register(t0);

float inLane(float y)
{
    float2 rows = laneRows();
    return clamp(y, max(rows.x - 0.5, 0.0), min(rows.y + 0.5, u.canvasY));
}

float2 clipped(float2 a, float2 b, float bottom, float top)
{
    float2 result = a;
    if (a.y > top) {
        result = float2(a.x + (top - a.y) / (b.y - a.y) * (b.x - a.x), top);
    } else if (a.y < bottom) {
        result = float2(a.x + (bottom - a.y) / (b.y - a.y) * (b.x - a.x), bottom);
    }
    return result;
}

// Point `index`'s low and high in pixels; false, and zeros, where the frame has no such point or
// its value is not finite.
bool pointAt(int index, out float lo, out float hi)
{
    lo = 0.0;
    hi = 0.0;
    bool present = false;
    if (index >= 0 && index < u.count) {
        uint at = u.first + uint(index * u.stride);
        uint low = values.Load(int(at));
        // Both sides of a choice are worked out in HLSL: a read past the end gives 0 and is not
        // taken.
        uint high = u.stride == 2 ? values.Load(int(at + 1u)) : low;
        if ((low & 0x7f800000u) != 0x7f800000u && (high & 0x7f800000u) != 0x7f800000u) {
            lo = pixelY(asfloat(low));
            hi = pixelY(asfloat(high));
            present = true;
        }
    }
    return present;
}

TracePiece main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    TracePiece piece;
    piece.part = int(vertexId / 6u);
    int corner = int(vertexId % 6u);
    bool farSide = corner == 2 || corner == 3 || corner == 5;
    bool upper = corner == 1 || corner == 4 || corner == 5;
    // Direct3D counts a draw's instances from zero whatever its first instance: the point a part
    // of the picture starts at comes in the uniforms.
    int i = int(instanceId) + u.firstPoint;
    float pad = u.lineHalf + u.piecePad;
    float lo;
    float hi;
    bool present = pointAt(i, lo, hi);
    float lo2;
    float hi2;
    bool joined = pointAt(i + 1, lo2, hi2);
    float loBefore;
    float hiBefore;
    bool before = pointAt(i - 1, loBefore, hiBefore);
    piece.here = float2(lo, hi);
    piece.next = float2(lo2, hi2);
    piece.span = float4(0.0, 0.0, 0.0, 0.0);
    float xa = pixelX(float(i) + u.offset);
    float xb = joined ? pixelX(float(i + 1) + u.offset) : xa;
    float2 c = float2(0.0, 0.0);
    // HLSL works out both sides of && and ||: the divisor below is kept from zero where the test
    // before it already fails.
    uint dotEvery = uint(max(u.dotEvery, 1));
    if (piece.part == 0 && present && joined) {
        float zero = pixelY(0.0);
        float low = inLane(u.fill != 0 ? min(min(lo, lo2), zero) - pad : min(lo, lo2));
        float high = inLane(u.fill != 0 ? max(max(hi, hi2), zero) + pad : max(hi, hi2));
        c = float2(farSide ? xb + 0.5 : xa - 0.5, upper ? high : low);
        piece.span = float4(xa, xb, 0.0, 0.0);
    } else if ((piece.part == 1 || piece.part == 2) && present && joined) {
        float bottom = -4.0 * u.canvasY;
        float top = 5.0 * u.canvasY;
        float2 a = float2(xa, piece.part == 1 ? hi : lo);
        float2 b = float2(xb, piece.part == 1 ? hi2 : lo2);
        if (!((a.y > top && b.y > top) || (a.y < bottom && b.y < bottom))) {
            float2 a2 = clipped(a, b, bottom, top);
            float2 b2 = clipped(b, a, bottom, top);
            float2 along = b2 - a2;
            float run = length(along);
            float2 direction = run > 0.0 ? along / run : float2(1.0, 0.0);
            float2 across = float2(-direction.y, direction.x);
            c = (farSide ? b2 + direction * pad : a2 - direction * pad) +
                (upper ? across : -across) * pad;
            piece.span = float4(a2.x, a2.y, b2.x, b2.y);
        }
    } else if (piece.part == 3 && present && !(before && joined)) {
        if (u.fill != 0) {
            piece.here = float2(min(lo, pixelY(0.0)), max(hi, pixelY(0.0)));
        }
        float low = inLane(piece.here.x - pad);
        float high = inLane(piece.here.y + pad);
        c = float2(farSide ? xa + pad : xa - pad, upper ? high : low);
        piece.span = float4(xa, 0.0, 0.0, 0.0);
    } else if (piece.part == 4 && present && u.dotEvery > 0 && uint(i) % dotEvery == 0u) {
        float reach = u.dotRadius + pad;
        c = float2(farSide ? xa + reach : xa - reach, upper ? lo + reach : lo - reach);
        piece.span = float4(xa, lo, 0.0, 0.0);
    }
    piece.position = float4(c.x / u.canvasX * 2.0 - 1.0, c.y / u.canvasY * 2.0 - 1.0, 0.0, 1.0);
    return piece;
}
