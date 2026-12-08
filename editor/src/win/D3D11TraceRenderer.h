#pragma once

#include "editor/FrameBarcode.h"
#include "editor/FrameView.h"
#include "editor/TraceView.h"

#include <cstdint>
#include <memory>

// Direct3D's interfaces, declared as <d3d11.h> declares them, so that what includes this header
// chooses how <windows.h> comes in.
struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11RenderTargetView;

namespace orizon::editor {

// The page's trace renderer (ui/src/render/trace-renderer.ts, AD-22) ported to Direct3D 11 for the
// Windows editor's native drawing (AD-30), pass for pass as the macOS editor's MetalTraceRenderer
// draws it, so the three draw the same picture: the screen's colour and grid, Compare's
// cancellation shading, the traces (each point's piece as quads whose coverage comes from the
// pixel's distance, one channel per trace in four-channel targets, the larger kept, then layered
// over the screen once), the previous cycle's dimming and the playhead, the moving edges at their
// exact positions with coverage. Its shaders (win/shaders) are compiled when the editor is built.
//
// One thread at a time; it owns its coverage targets, sizes them to each target it draws into and
// makes each when a frame's traces first need it.
class D3D11TraceRenderer
{
public:
    virtual ~D3D11TraceRenderer() = default;
    D3D11TraceRenderer(const D3D11TraceRenderer&) = delete;
    D3D11TraceRenderer& operator=(const D3D11TraceRenderer&) = delete;

    enum class Result : std::uint8_t
    {
        kDrawn,
        // Direct3D refused the memory for a coverage target (at a new size, or when a frame has
        // more traces than the targets made at this size hold) or for the buffers a frame's
        // values and bands are written into.
        kOutOfMemory,
    };

    // Nullptr when a shader, state or buffer cannot be made (a device below feature level 11_0
    // takes none of the shaders).
    static std::unique_ptr<D3D11TraceRenderer> create(ID3D11Device* device);

    // Draws the whole picture into `target` (BGRA8 UNORM, not sRGB: colours blend as sRGB values,
    // as the page's do; `width` by `height` device pixels) on `context`, an immediate context of
    // the renderer's device. `frame` may be null (nothing drawn yet: the screen and grid only).
    // `grid` false leaves the grid out (the picture-parity tests compare with the page's trace
    // canvas alone). `barcode`: the frame barcode's values while the diagnostic switch is on, else
    // null. It leaves its own shaders and states on the context, and neither the target nor any of
    // its own textures bound.
    virtual Result draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                        std::uint32_t width, std::uint32_t height, const FrameView* frame,
                        const TraceView& view, double pixelRatio, bool grid = true,
                        const BarcodeValues* barcode = nullptr) = 0;

    // Tests: makes every later allocation of the coverage targets fail, as Direct3D refusing the
    // memory would.
    virtual void refuseCoverageTargetsForTesting(bool refuse) = 0;
    // Tests: the same for the buffers each frame's values and bands are written into, which are
    // made for the first frame and again for a frame that needs larger ones.
    virtual void refuseFrameBuffersForTesting(bool refuse) = 0;

protected:
    D3D11TraceRenderer() = default;
};

} // namespace orizon::editor
