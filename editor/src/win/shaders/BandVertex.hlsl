// The band pass's vertex stage (as mac/MetalTraceRenderer.mm's bandVertex). Six corners per band:
// two triangles (0, 1, 2) and (2, 1, 3), reaching a pixel past a soft edge.

#include "Band.hlsli"

BandPixel main(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint index = u.first + instanceId;
    Band band = bands[index];
    int corner = int(vertexId % 6u);
    bool farSide = corner == 2 || corner == 3 || corner == 5;
    bool upper = corner == 1 || corner == 4 || corner == 5;
    float reachX = band.softX != 0 ? 1.0 + band.softness : 0.0;
    float reachY = band.softY != 0 ? 1.0 : 0.0;
    float2 c = float2(farSide ? band.right + reachX : band.left - reachX,
                      upper ? band.top + reachY : band.bottom - reachY);
    BandPixel corners;
    corners.position = float4(c / u.canvas * 2.0 - 1.0, 0.0, 1.0);
    corners.band = index;
    return corners;
}
