// The trace pass's pixel stage (trace-renderer.ts's fragment shader, as mac/MetalTraceRenderer.mm's
// traceFragment): how much of the pixel the piece covers, from the pixel's distance to it. The
// pass keeps the larger in the trace's channel of its coverage target.

#include "Trace.hlsli"

float segment(float2 p, float2 a, float2 b)
{
    float2 ab = b - a;
    float dd = dot(ab, ab);
    float t = dd > 0.0 ? clamp(dot(p - a, ab) / dd, 0.0, 1.0) : 0.0;
    return length(p - a - t * ab);
}

float4 main(TracePiece piece) : SV_Target
{
    float2 p = float2(piece.position.x, u.canvasY - piece.position.y);
    float d = 0.0;
    if (piece.part == 0) {
        float f = (p.x - piece.span.x) / (piece.span.y - piece.span.x);
        if (!(f >= 0.0 && f <= 1.0)) {
            discard;
        }
        float bottom = lerp(piece.here.x, piece.next.x, f);
        float top = lerp(piece.here.y, piece.next.y, f);
        if (u.fill != 0) {
            float zero = pixelY(0.0);
            d = max(0.0, max(p.y - max(top, zero), min(bottom, zero) - p.y));
        } else {
            if (!(p.y >= bottom && p.y <= top)) {
                discard;
            }
            d = 0.0;
        }
    } else if (piece.part == 3) {
        d = length(float2(p.x - piece.span.x, p.y - clamp(p.y, piece.here.x, piece.here.y)));
    } else if (piece.part == 4) {
        d = max(0.0, length(p - piece.span.xy) - u.dotRadius);
    } else {
        d = segment(p, piece.span.xy, piece.span.zw);
    }
    float covered = clamp(u.lineHalf + 0.5 - d, 0.0, 1.0);
    if (u.thin != 0) {
        float along = 0.0;
        if (piece.part == 0) {
            along = clamp((p.x - piece.span.x) / (piece.span.y - piece.span.x), 0.0, 1.0);
        } else if (piece.part == 1 || piece.part == 2) {
            float run = piece.span.z - piece.span.x;
            along = run != 0.0 ? clamp((p.x - piece.span.x) / run, 0.0, 1.0) : 0.0;
        }
        float tall = piece.part == 3 ? piece.here.y - piece.here.x
                                     : lerp(piece.here.y - piece.here.x,
                                            piece.next.y - piece.next.x, along);
        covered *= clamp(tall, 0.0, 1.0);
    }
    float2 rows = laneRows();
    covered *= clamp(min(p.y + 0.5, rows.y) - max(p.y - 0.5, rows.x), 0.0, 1.0);
    if (covered <= 0.0) {
        discard;
    }
    return float4(covered, covered, covered, covered);
}
