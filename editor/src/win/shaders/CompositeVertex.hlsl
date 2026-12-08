// The composite pass's vertex stage (as mac/MetalTraceRenderer.mm's compositeVertex): one triangle
// that covers the whole screen, from three corners with no vertex data.

float4 main(uint vertexId : SV_VertexID) : SV_Position
{
    return float4(vertexId == 1u ? 3.0 : -1.0, vertexId == 2u ? 3.0 : -1.0, 0.0, 1.0);
}
