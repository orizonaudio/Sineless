// Nothing, written over a part of a target before the part is drawn again (as
// mac/MetalTraceRenderer.mm's clearFragment).

float4 main(float4 position : SV_Position) : SV_Target
{
    return float4(0.0, 0.0, 0.0, 0.0);
}
