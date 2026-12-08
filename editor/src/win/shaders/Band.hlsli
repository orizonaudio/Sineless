// What the band pass's two stages share (as mac/MetalTraceRenderer.mm's band shaders): what the
// page draws as triangles or on its grid canvas (the grid's lines, Compare's shading, the playhead,
// the frame barcode's cells), each a rectangle in one colour.

#include "Fade.hlsli"

// A rectangle in device pixels from the bottom left, in one colour (not premultiplied). A soft axis
// has its edges at their exact positions with coverage; a hard one is left to the rasterizer, as
// the page's triangles are. Laid out as D3D11TraceRenderer.cpp's BandInstance.
struct Band
{
    float left;
    float right;
    float bottom;
    float top;
    float4 colour;
    int softX;
    int softY;
    // Partly covered pixels give off the share of light they cover, not of sRGB value.
    int linearCoverage;
    // Device pixels the soft x edges fade over (0: a box, each pixel covered by its overlap).
    float softness;
};

// The frame's bands, both stages reading them from the same slot.
StructuredBuffer<Band> bands : register(t4);

// Laid out as D3D11TraceRenderer.cpp's BandUniforms: the screen's size in device pixels, the band
// the draw's first instance is (an instance's number counts from 0 in every draw), and the fade,
// a struct, on a 16-byte row of its own.
struct BandUniforms
{
    float2 canvas;
    uint first;
    uint unused;
    Fade fade;
};

cbuffer BandConstants : register(b0)
{
    BandUniforms u;
};

struct BandPixel
{
    float4 position : SV_Position;
    nointerpolation uint band : BAND;
};
