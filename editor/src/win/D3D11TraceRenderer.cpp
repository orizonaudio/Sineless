#include "D3D11TraceRenderer.h"

#include "editor/PictureChange.h"
#include "editor/TraceGeometry.h"

// windows.h first: the other Windows headers depend on it, and the shaders' headers on its BYTE.
// clang-format off
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// clang-format on
// The shaders (win/shaders), compiled when the editor is built (editor/CMakeLists.txt): each
// header holds one stage's bytecode.
#include "shaders/BandPixel.h"
#include "shaders/BandVertex.h"
#include "shaders/ClearPixel.h"
#include "shaders/CompositePixel.h"
#include "shaders/CompositeVertex.h"
#include "shaders/LayerPixel.h"
#include "shaders/TracePixel.h"
#include "shaders/TraceVertex.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <d3d11.h>
#include <optional>
#include <span>
#include <utility>
#include <vector>
#include <wrl/client.h>

namespace orizon::editor {

namespace {

using Microsoft::WRL::ComPtr;

// Each trace's coverage goes to one channel of an offscreen target: four channels a target, and
// four targets, so a frame's traces (at most kMaxLanes) are layered in one pass
// (trace-geometry.ts, coverageAttachments and tracesPerPass).
constexpr std::size_t kCoverageTargets = 4;
constexpr std::size_t kTracesPerPass = kCoverageTargets * 4;
static_assert(protocol::kMaxLanes <= kTracesPerPass);
// The playhead's edges fade over this many device pixels: a hard line one pixel wide (a display at
// 100 %) alternates between one bright pixel and two dim ones as it crosses pixels, which flashes
// as it moves; a soft one looks much the same wherever it sits. At 200 %, where the line is two
// pixels wide, the fade softens it by less than a CSS pixel.
constexpr float kPlayheadSoftness = 1.5f;
constexpr auto kWaitingAlpha = static_cast<float>(protocol::kWaitingAlpha);
constexpr auto kPreviousCycleAlpha = static_cast<float>(protocol::kPreviousCycleAlpha);
constexpr auto kOverlaidTraceAlpha = static_cast<float>(protocol::kOverlaidTraceAlpha);
// The slots the shaders read the frame's values from (the trace pass's vertex stage,
// TraceVertex.hlsl) and its bands (both stages of the band pass, Band.hlsli); the coverage
// targets take the pixel stage's first slots (CompositePixel.hlsl).
constexpr UINT kValuesSlot = 0;
constexpr UINT kBandsSlot = 4;
// Every sample of a pixel is written: the targets have one.
constexpr UINT kEverySample = 0xffffffffU;

// The trace pass's uniforms, laid out as the shaders' TraceUniforms: scalars only, so both sides
// agree without packing rules.
struct TraceUniforms
{
    std::int32_t count = 0;
    std::int32_t stride = 1;
    float offset = 0.0f;
    float positions = 1.0f;
    float frameLeft = 0.0f;
    float frameScale = 1.0f;
    float center = 0.0f;
    float halfHeight = 1.0f;
    float scale = 1.0f;
    float lineHalf = 0.5f;
    float canvasX = 1.0f;
    float canvasY = 1.0f;
    std::uint32_t first = 0;
    // A raw frame's samples are marked with a dot of this radius (device pixels) every
    // `dotEvery` points from point 0; 0 marks none.
    std::int32_t dotEvery = 0;
    float dotRadius = 0.0f;
    // 1 for a block that is an area, not a wave: thinner than a pixel, it covers that share of
    // the pixel (trace-renderer.ts, `thin`).
    std::int32_t thin = 0;
    // 1 for a trace drawn filled: the area between its wave and zero (trace-renderer.ts, `fill`).
    std::int32_t fill = 0;
    // How far past the line a piece's quad reaches (device pixels): shared with what works out the
    // pixels to draw again (PictureChange).
    float piecePad = static_cast<float>(kPiecePadPixels);
    // The point a draw's first instance is: Direct3D counts a draw's instances from zero, so a
    // part of the picture says here where its points start.
    std::int32_t firstPoint = 0;
    // Direct3D takes a constant buffer in whole 16-byte rows.
    std::int32_t unused = 0;
};
static_assert(sizeof(TraceUniforms) == 80, "the shaders' TraceUniforms, in whole 16-byte rows");

// What is drawn from the audio (the traces and the shading), dimmed, laid out as the shaders' Fade:
// its colour moved a share of the way from `screen`'s, `whole` over the whole screen (Waiting)
// times `keep` between `from` and `to` (the previous cycle right of a Beats playhead), in device
// pixels from the left, a pixel partly inside in proportion. It keeps its coverage, so it covers
// the grid as live traces do. 1 dims nothing.
struct Fade
{
    std::array<float, 4> screen{};
    float from = 0.0f;
    float to = 0.0f;
    float keep = 1.0f;
    float whole = 1.0f;
};
static_assert(sizeof(Fade) == 32, "laid out as the shaders' Fade");

// The composite pass's uniforms, laid out as the shaders' CompositeUniforms. HLSL starts a struct
// on a 16-byte row, which puts the fade at 272; Direct3D refuses to draw with a constant buffer
// shorter than the shader's.
struct CompositeUniforms
{
    std::array<std::array<float, 4>, kTracesPerPass> colours{};
    std::int32_t traces = 0;
    std::int32_t attachments = 0;
    std::array<std::int32_t, 2> unused{};
    Fade fade;
};
static_assert(sizeof(CompositeUniforms) == 304, "the shaders' CompositeUniforms, in whole rows");
static_assert(offsetof(CompositeUniforms, fade) == 272, "the fade where the shaders read it");

// A rectangle in device pixels from the bottom left, in one colour (not premultiplied). A soft
// axis has its edges at their exact positions with coverage; a hard one is left to the
// rasterizer, as the page's triangles are.
struct BandInstance
{
    float left = 0.0f;
    float right = 0.0f;
    float bottom = 0.0f;
    float top = 0.0f;
    std::array<float, 4> colour{};
    std::int32_t softX = 0;
    std::int32_t softY = 0;
    // Partly covered pixels give off the share of light they cover, not of sRGB value
    // (BandPixel.hlsl).
    std::int32_t linearCoverage = 0;
    // Device pixels the soft x edges fade over (0: a box, each pixel covered by its overlap).
    float softness = 0.0f;
};
static_assert(sizeof(BandInstance) == 48, "laid out as the shaders' Band");

// The band pass's uniforms, laid out as the shaders' BandUniforms: the target's size in device
// pixels, the band a draw's first instance is (Direct3D numbers a draw's instances from 0,
// wherever in the buffer they start), and the fade on a 16-byte row of its own.
struct BandUniforms
{
    std::array<float, 2> canvas{};
    std::uint32_t first = 0;
    std::uint32_t unused = 0;
    Fade fade;
};
static_assert(sizeof(BandUniforms) == 48, "the shaders' BandUniforms, in whole 16-byte rows");
static_assert(offsetof(BandUniforms, fade) == 16, "the fade where the shaders read it");

// Not premultiplied colours blended as the page's canvas is: alpha accumulates as coverage.
D3D11_RENDER_TARGET_BLEND_DESC blendOver()
{
    D3D11_RENDER_TARGET_BLEND_DESC blend{};
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D11_BLEND_SRC_ALPHA;
    blend.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = D3D11_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    blend.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = static_cast<UINT8>(D3D11_COLOR_WRITE_ENABLE_ALL);
    return blend;
}

// A premultiplied colour over what is there: the traces' layer over the screen.
D3D11_RENDER_TARGET_BLEND_DESC blendPremultiplied()
{
    D3D11_RENDER_TARGET_BLEND_DESC blend = blendOver();
    blend.SrcBlend = D3D11_BLEND_ONE;
    return blend;
}

// Written as it is, not blended: nothing, over a part of a target that is drawn again.
D3D11_RENDER_TARGET_BLEND_DESC unblended()
{
    D3D11_RENDER_TARGET_BLEND_DESC blend{};
    blend.BlendEnable = FALSE;
    blend.SrcBlend = D3D11_BLEND_ONE;
    blend.DestBlend = D3D11_BLEND_ZERO;
    blend.BlendOp = D3D11_BLEND_OP_ADD;
    blend.SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.DestBlendAlpha = D3D11_BLEND_ZERO;
    blend.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    blend.RenderTargetWriteMask = static_cast<UINT8>(D3D11_COLOR_WRITE_ENABLE_ALL);
    return blend;
}

// The larger kept, in one trace's channel only.
D3D11_RENDER_TARGET_BLEND_DESC keepLarger(D3D11_COLOR_WRITE_ENABLE channel)
{
    D3D11_RENDER_TARGET_BLEND_DESC blend{};
    blend.BlendEnable = TRUE;
    blend.SrcBlend = D3D11_BLEND_ONE;
    blend.DestBlend = D3D11_BLEND_ONE;
    blend.BlendOp = D3D11_BLEND_OP_MAX;
    blend.SrcBlendAlpha = D3D11_BLEND_ONE;
    blend.DestBlendAlpha = D3D11_BLEND_ONE;
    blend.BlendOpAlpha = D3D11_BLEND_OP_MAX;
    blend.RenderTargetWriteMask = static_cast<UINT8>(channel);
    return blend;
}

// Empty when Direct3D does not make the state, as each of the makers below.
ComPtr<ID3D11BlendState> makeBlendState(ID3D11Device* device,
                                        const D3D11_RENDER_TARGET_BLEND_DESC& blend)
{
    D3D11_BLEND_DESC description{};
    description.AlphaToCoverageEnable = FALSE;
    description.IndependentBlendEnable = FALSE;
    for (D3D11_RENDER_TARGET_BLEND_DESC& each : description.RenderTarget) {
        each = blend;
    }
    ComPtr<ID3D11BlendState> state;
    if (FAILED(device->CreateBlendState(&description, state.GetAddressOf()))) {
        return {};
    }
    return state;
}

// Both sides of every triangle drawn, as Metal draws them unless told otherwise: the passes' quads
// are wound either way. `clipped`: to the scissor rectangle, which Direct3D applies only where the
// state says so, for the parts of a picture drawn again.
ComPtr<ID3D11RasterizerState> makeRasterizerState(ID3D11Device* device, bool clipped)
{
    D3D11_RASTERIZER_DESC description{};
    description.FillMode = D3D11_FILL_SOLID;
    description.CullMode = D3D11_CULL_NONE;
    description.FrontCounterClockwise = FALSE;
    description.DepthClipEnable = TRUE;
    description.ScissorEnable = clipped ? TRUE : FALSE;
    description.MultisampleEnable = FALSE;
    description.AntialiasedLineEnable = FALSE;
    ComPtr<ID3D11RasterizerState> state;
    if (FAILED(device->CreateRasterizerState(&description, state.GetAddressOf()))) {
        return {};
    }
    return state;
}

// No depth and no stencil: the passes draw in order, each over what is there.
ComPtr<ID3D11DepthStencilState> makeDepthStencilState(ID3D11Device* device)
{
    D3D11_DEPTH_STENCIL_DESC description{};
    description.DepthEnable = FALSE;
    description.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    description.DepthFunc = D3D11_COMPARISON_ALWAYS;
    description.StencilEnable = FALSE;
    description.StencilReadMask = D3D11_DEFAULT_STENCIL_READ_MASK;
    description.StencilWriteMask = D3D11_DEFAULT_STENCIL_WRITE_MASK;
    for (D3D11_DEPTH_STENCILOP_DESC* face : {&description.FrontFace, &description.BackFace}) {
        face->StencilFailOp = D3D11_STENCIL_OP_KEEP;
        face->StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
        face->StencilPassOp = D3D11_STENCIL_OP_KEEP;
        face->StencilFunc = D3D11_COMPARISON_ALWAYS;
    }
    ComPtr<ID3D11DepthStencilState> state;
    if (FAILED(device->CreateDepthStencilState(&description, state.GetAddressOf()))) {
        return {};
    }
    return state;
}

ComPtr<ID3D11VertexShader> makeVertexShader(ID3D11Device* device, std::span<const BYTE> code)
{
    ComPtr<ID3D11VertexShader> shader;
    if (FAILED(
            device->CreateVertexShader(code.data(), code.size(), nullptr, shader.GetAddressOf()))) {
        return {};
    }
    return shader;
}

ComPtr<ID3D11PixelShader> makePixelShader(ID3D11Device* device, std::span<const BYTE> code)
{
    ComPtr<ID3D11PixelShader> shader;
    if (FAILED(
            device->CreatePixelShader(code.data(), code.size(), nullptr, shader.GetAddressOf()))) {
        return {};
    }
    return shader;
}

// A pass's uniforms, `bytes` long, written again before each of its draws (as Metal's
// setVertexBytes and setFragmentBytes): Direct3D keeps what a draw already issued reads.
ComPtr<ID3D11Buffer> makeConstantBuffer(ID3D11Device* device, std::size_t bytes)
{
    D3D11_BUFFER_DESC description{};
    description.ByteWidth = static_cast<UINT>(bytes);
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> buffer;
    if (FAILED(device->CreateBuffer(&description, nullptr, buffer.GetAddressOf()))) {
        return {};
    }
    return buffer;
}

// An offscreen target: a texture one pass draws into and a later one reads. The coverage targets
// (the trace pass draws, the composite reads) and the traces' layers (the composite draws, the
// screen's pass reads, a roll copies from one to the other).
struct CoverageTarget
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11ShaderResourceView> view;
};

// A target `width` by `height` of a byte a channel; empty when Direct3D refuses it. A coverage
// target holds a trace a channel (RGBA); a traces' layer is the picture's format (BGRA).
CoverageTarget makeTarget(ID3D11Device* device, UINT width, UINT height, DXGI_FORMAT format)
{
    D3D11_TEXTURE2D_DESC description{};
    description.Width = width;
    description.Height = height;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = format;
    description.SampleDesc.Count = 1;
    description.SampleDesc.Quality = 0;
    description.Usage = D3D11_USAGE_DEFAULT;
    description.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    CoverageTarget made;
    if (FAILED(device->CreateTexture2D(&description, nullptr, made.texture.GetAddressOf())) ||
        FAILED(device->CreateRenderTargetView(made.texture.Get(), nullptr,
                                              made.target.GetAddressOf())) ||
        FAILED(device->CreateShaderResourceView(made.texture.Get(), nullptr,
                                                made.view.GetAddressOf()))) {
        return {};
    }
    return made;
}

CoverageTarget makeCoverageTarget(ID3D11Device* device, UINT width, UINT height)
{
    return makeTarget(device, width, height, DXGI_FORMAT_R8G8B8A8_UNORM);
}

// One of the two buffers each frame's values and bands are written into, with the view the
// shaders read it through, grown when a frame needs more. Metal's renderer keeps three of each,
// for the frames the GPU may still be reading while the next are written; Direct3D keeps them
// itself: each frame's writing discards the buffer's last contents (D3D11_MAP_WRITE_DISCARD),
// which gives the frame memory of its own and leaves the last frame's to the draws that still
// read it.
struct FrameBuffer
{
    ComPtr<ID3D11Buffer> buffer;
    ComPtr<ID3D11ShaderResourceView> view;
    std::size_t bytes = 0;

    // Room for `wantedBytes`, in elements `element` bytes long that the shaders read whole
    // (`structured`: the bands) or as the 32 bits of a value. False when Direct3D refuses the
    // memory, which leaves no buffer.
    bool reserve(ID3D11Device* device, std::size_t wantedBytes, std::size_t element,
                 bool structured, bool refuse)
    {
        // At least something to bind, and room to spare so a frame a little larger does not
        // reallocate.
        const std::size_t wanted = std::max<std::size_t>(wantedBytes, 256);
        if (buffer.Get() != nullptr && bytes >= wanted) {
            return true;
        }
        buffer.Reset();
        view.Reset();
        bytes = 0;
        if (refuse) {
            return false;
        }
        const std::size_t elements = (wanted + wanted / 2 + element - 1) / element;
        D3D11_BUFFER_DESC description{};
        description.ByteWidth = static_cast<UINT>(elements * element);
        description.Usage = D3D11_USAGE_DYNAMIC;
        description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        description.MiscFlags =
            structured ? static_cast<UINT>(D3D11_RESOURCE_MISC_BUFFER_STRUCTURED) : 0U;
        description.StructureByteStride = structured ? static_cast<UINT>(element) : 0U;
        D3D11_SHADER_RESOURCE_VIEW_DESC viewDescription{};
        viewDescription.Format = structured ? DXGI_FORMAT_UNKNOWN : DXGI_FORMAT_R32_UINT;
        viewDescription.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        viewDescription.Buffer.FirstElement = 0;
        viewDescription.Buffer.NumElements = static_cast<UINT>(elements);
        if (FAILED(device->CreateBuffer(&description, nullptr, buffer.GetAddressOf())) ||
            FAILED(device->CreateShaderResourceView(buffer.Get(), &viewDescription,
                                                    view.GetAddressOf()))) {
            buffer.Reset();
            view.Reset();
            return false;
        }
        bytes = elements * element;
        return true;
    }

    // This frame's contents, `pieces` one after another from the buffer's start. False when
    // Direct3D does not give the memory to write them into.
    bool fill(ID3D11DeviceContext* context,
              const std::vector<std::span<const std::byte>>& pieces) const
    {
        if (pieces.empty()) {
            return true;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            return false;
        }
        auto* to = static_cast<std::byte*>(mapped.pData);
        for (const std::span<const std::byte> piece : pieces) {
            if (!piece.empty()) {
                std::memcpy(to, piece.data(), piece.size());
                to += piece.size();
            }
        }
        context->Unmap(buffer.Get(), 0);
        return true;
    }
};

class Renderer final : public D3D11TraceRenderer
{
public:
    // The shaders, states and uniform buffers every picture uses; false when Direct3D does not
    // make one of them.
    bool prepare(ID3D11Device* from)
    {
        device = from;
        traceVertexShader = makeVertexShader(from, kTraceVertexShader);
        tracePixelShader = makePixelShader(from, kTracePixelShader);
        compositeVertexShader = makeVertexShader(from, kCompositeVertexShader);
        compositePixelShader = makePixelShader(from, kCompositePixelShader);
        bandVertexShader = makeVertexShader(from, kBandVertexShader);
        bandPixelShader = makePixelShader(from, kBandPixelShader);
        clearPixelShader = makePixelShader(from, kClearPixelShader);
        layerPixelShader = makePixelShader(from, kLayerPixelShader);
        overBlend = makeBlendState(from, blendOver());
        layerBlend = makeBlendState(from, blendPremultiplied());
        clearBlend = makeBlendState(from, unblended());
        const std::array channels{D3D11_COLOR_WRITE_ENABLE_RED, D3D11_COLOR_WRITE_ENABLE_GREEN,
                                  D3D11_COLOR_WRITE_ENABLE_BLUE, D3D11_COLOR_WRITE_ENABLE_ALPHA};
        bool blends = true;
        for (std::size_t channel = 0; channel < channels.size(); ++channel) {
            traceBlends[channel] = makeBlendState(from, keepLarger(channels[channel]));
            blends = blends && traceBlends[channel].Get() != nullptr;
        }
        rasterizer = makeRasterizerState(from, false);
        clippedRasterizer = makeRasterizerState(from, true);
        depthStencil = makeDepthStencilState(from);
        traceConstants = makeConstantBuffer(from, sizeof(TraceUniforms));
        compositeConstants = makeConstantBuffer(from, sizeof(CompositeUniforms));
        bandConstants = makeConstantBuffer(from, sizeof(BandUniforms));
        layerConstants = makeConstantBuffer(from, sizeof(Fade));
        return blends && traceVertexShader.Get() != nullptr && tracePixelShader.Get() != nullptr &&
               compositeVertexShader.Get() != nullptr && compositePixelShader.Get() != nullptr &&
               bandVertexShader.Get() != nullptr && bandPixelShader.Get() != nullptr &&
               clearPixelShader.Get() != nullptr && layerPixelShader.Get() != nullptr &&
               overBlend.Get() != nullptr && layerBlend.Get() != nullptr &&
               clearBlend.Get() != nullptr && rasterizer.Get() != nullptr &&
               clippedRasterizer.Get() != nullptr && depthStencil.Get() != nullptr &&
               traceConstants.Get() != nullptr && compositeConstants.Get() != nullptr &&
               bandConstants.Get() != nullptr && layerConstants.Get() != nullptr;
    }

    void refuseCoverageTargetsForTesting(bool refuse) override { refuseTargets = refuse; }
    void refuseLayerForTesting(bool refuse) override { refuseLayer = refuse; }
    [[nodiscard]] Work work() const override { return done; }
    void refuseFrameBuffersForTesting(bool refuse) override { refuseBuffers = refuse; }

    Result draw(ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                std::uint32_t targetWidth, std::uint32_t targetHeight, const FrameView* frame,
                const TraceView& view, double pixelRatio, bool grid,
                const BarcodeValues* barcode) override
    {
        const auto width = static_cast<double>(targetWidth);
        const auto height = static_cast<double>(targetHeight);

        // The traces: views in ChannelView order, or lanes, each in its own lane of the screen.
        std::vector<std::span<const float>> blocks;
        std::vector<Rgba> colours;
        if (frame != nullptr && !frame->lanes.empty()) {
            colours = view.laneColours(*frame);
            blocks = frame->lanes;
        } else if (frame != nullptr) {
            for (const FrameView::View& each : frame->views) {
                blocks.push_back(each.values);
                colours.push_back(view.viewColours.at(static_cast<std::size_t>(each.channelView)));
            }
        }
        if (blocks.size() > kTracesPerPass) {
            blocks.resize(kTracesPerPass);
        }
        // The coverage targets the frame's traces need, and always the first: Direct3D refusing
        // the memory is then found as the window opens or its size changes, traces or none, and
        // the composite has a target for the slots it does not read.
        const bool traces = !blocks.empty() && frame->pointCount > 0;
        if (!fitCoverage(targetWidth, targetHeight,
                         std::max<std::size_t>(1, coverageTargets(traces ? blocks.size() : 0)))) {
            return Result::kOutOfMemory;
        }
        // A difference's lane is filled, not traced (differenceAreas): its parts are drawn as
        // traces are, in a pass and a target of their own, under the lanes; its own wave is not
        // drawn.
        std::vector<float> areas;
        if (frame != nullptr && !frame->lanes.empty()) {
            areas = differenceAreas(*frame, view.ownLane(*frame));
        }
        if (!areas.empty() && !fitAreaCoverage(targetWidth, targetHeight)) {
            return Result::kOutOfMemory;
        }
        if (traces && !fitLayer(targetWidth, targetHeight)) {
            return Result::kOutOfMemory;
        }
        // What of the traces differs from those the layer holds: all of them, or parts.
        if (!traces) {
            drawn.drop();
        }
        const PictureChange change =
            traces
                ? PictureChange::between(drawn, *frame, view, targetWidth, targetHeight, pixelRatio)
                : PictureChange{};
        // A roll needs the second layer: refused, nothing kept has been touched yet.
        if (!change.whole && change.rolled > 0 && !fitSpare()) {
            return Result::kOutOfMemory;
        }

        // A tempo-synced sweep's playhead, as a fraction of the screen from the left, and the
        // previous cycle to its right, which starts under the line: its traces and shading dim, the
        // grid does not.
        std::optional<double> position;
        if (frame != nullptr && frame->has(protocol::FrameFlag::kSynced) && frame->cursor >= 0.0f) {
            position = (frame->cursor - view.view.start) / (view.view.end - view.view.start);
        }
        const std::optional<PixelBand> line =
            position ? std::optional(playheadBand(*position, width, pixelRatio)) : std::nullopt;
        const Fade undimmed{
            .screen = view.screen, .from = 0.0f, .to = static_cast<float>(width), .keep = 1.0f};
        // The traces and shading dim: all over while waiting for a trigger, and right of the
        // playhead.
        Fade fade = undimmed;
        fade.whole = view.dim ? kWaitingAlpha : 1.0f;
        if (line && *position < 1.0) {
            fade.from = static_cast<float>(line->left);
            fade.keep = kPreviousCycleAlpha;
        }

        // What the page draws as triangles and on its grid canvas, in the order it draws it.
        std::vector<BandInstance> under;
        if (grid) {
            addGrid(under, frame, view, blocks.size(), width, height, pixelRatio);
        }
        const std::size_t gridBands = under.size();
        if (frame != nullptr) {
            const Rgba& colour = view.cancellation;
            for (const Band& band : cancellationBands(*frame, view.layout, view.view)) {
                under.push_back({.left = clipToPixels(band.left, width),
                                 .right = clipToPixels(band.right, width),
                                 .bottom = clipToPixels(band.bottom, height),
                                 .top = clipToPixels(band.top, height),
                                 .colour = colour,
                                 .softX = 1});
            }
        }
        std::vector<BandInstance> over;
        if (line && *position >= 0.0 && *position <= 1.0) {
            over.push_back({.left = static_cast<float>(line->left),
                            .right = static_cast<float>(line->right),
                            .bottom = 0.0f,
                            .top = static_cast<float>(height),
                            .colour = view.cursor,
                            .softX = 1,
                            .linearCoverage = 1,
                            .softness = kPlayheadSoftness});
        }
        // The frame barcode over everything, on every picture, as the page draws it.
        if (barcode != nullptr) {
            addBarcode(over, *barcode, width, height, pixelRatio);
        }

        // The frame's values, every trace's one after another and then a difference's filled
        // parts, and its bands, those under the traces and then those over them.
        std::vector<std::uint32_t> firsts;
        std::vector<std::span<const std::byte>> valuePieces;
        std::size_t valueCount = 0;
        if (traces) {
            for (const auto& block : blocks) {
                firsts.push_back(static_cast<std::uint32_t>(valueCount));
                valuePieces.push_back(std::as_bytes(block));
                valueCount += block.size();
            }
        }
        const auto areasFirst = static_cast<std::uint32_t>(valueCount);
        const bool filled = traces && !areas.empty();
        if (filled) {
            valuePieces.push_back(std::as_bytes(std::span<const float>(areas)));
            valueCount += areas.size();
        }
        std::vector<std::span<const std::byte>> bandPieces;
        if (!under.empty()) {
            bandPieces.push_back(std::as_bytes(std::span<const BandInstance>(under)));
        }
        if (!over.empty()) {
            bandPieces.push_back(std::as_bytes(std::span<const BandInstance>(over)));
        }
        if (!valueBuffer.reserve(device.Get(), valueCount * sizeof(float), sizeof(float), false,
                                 refuseBuffers) ||
            !bandBuffer.reserve(device.Get(), (under.size() + over.size()) * sizeof(BandInstance),
                                sizeof(BandInstance), true, refuseBuffers) ||
            !valueBuffer.fill(context, valuePieces) || !bandBuffer.fill(context, bandPieces)) {
            return Result::kOutOfMemory;
        }

        // What every pass shares: three or six corners with no vertex data, the whole target, no
        // depth.
        context->IASetInputLayout(nullptr);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->HSSetShader(nullptr, nullptr, 0);
        context->DSSetShader(nullptr, nullptr, 0);
        context->GSSetShader(nullptr, nullptr, 0);
        context->RSSetState(rasterizer.Get());
        D3D11_VIEWPORT viewport{};
        viewport.Width = static_cast<float>(targetWidth);
        viewport.Height = static_cast<float>(targetHeight);
        viewport.MinDepth = 0.0f;
        viewport.MaxDepth = 1.0f;
        context->RSSetViewports(1, &viewport);
        context->OMSetDepthStencilState(depthStencil.Get(), 0);

        CompositeUniforms composite;
        CompositeUniforms areaComposite;
        if (traces) {
            composite = drawCoverage(context, *frame, view, blocks, colours, firsts, width, height,
                                     filled, change);
        }
        if (filled) {
            // What both cover in this track's colour moved toward the screen's, opaque, so that
            // the grid does not show through it; then what only one covers.
            Rgba shared = colours.at(view.ownLane(*frame));
            for (std::size_t channel = 0; channel < 3; ++channel) {
                shared[channel] =
                    view.screen[channel] + static_cast<float>(protocol::kDifferenceSharedStrength) *
                                               (shared[channel] - view.screen[channel]);
            }
            areaComposite =
                drawAreaCoverage(context, *frame, view, areasFirst,
                                 traceLanes(blocks.size(), view.layout, frame->compared()).back(),
                                 {shared, view.lost, view.gained}, width, height, change);
        }
        // The traces' layer: the difference's parts, then the traces, undimmed, over nothing. For
        // a change in parts, only the parts, cleared first; for no change, the layer as it is.
        composite.fade = undimmed;
        areaComposite.fade = undimmed;
        if (!change.whole && change.rolled > 0) {
            // A roll: the kept traces from `rolled` pixel columns on, copied to the left of the
            // other layer, which takes the first one's place (Direct3D copies no texture onto
            // itself). What its right edge then holds is older, and inside the part drawn again.
            const D3D11_BOX stays{.left = static_cast<UINT>(change.rolled),
                                  .top = 0,
                                  .front = 0,
                                  .right = targetWidth,
                                  .bottom = targetHeight,
                                  .back = 1};
            context->CopySubresourceRegion(spare.texture.Get(), 0, 0, 0, 0, kept.texture.Get(), 0,
                                           &stays);
            std::swap(kept, spare);
            ++done.rolls;
        }
        if (traces && (change.whole || change.partCount > 0)) {
            ID3D11RenderTargetView* const onto = kept.target.Get();
            context->OMSetRenderTargets(1, &onto, nullptr);
            if (change.whole) {
                const std::array<float, 4> nothing{};
                context->ClearRenderTargetView(onto, nothing.data());
            }
            forEachPart(context, change, frame->pointCount, targetHeight,
                        [&](const PictureChange::Part& part) {
                            done.partColumns += part.right - part.left;
                            context->OMSetBlendState(overBlend.Get(), nullptr, kEverySample);
                            if (filled) {
                                // A difference's filled parts, from their own target (the
                                // composite reads only as many targets as its uniforms name).
                                std::array<ID3D11ShaderResourceView*, kCoverageTargets> views{};
                                views.fill(areaCoverage.view.Get());
                                layTraces(context, areaComposite, views);
                            }
                            // Then the traces layered over them, once. A slot the composite does
                            // not read holds the first target.
                            std::array<ID3D11ShaderResourceView*, kCoverageTargets> views{};
                            for (std::size_t index = 0; index < kCoverageTargets; ++index) {
                                views[index] = coverage[index].view.Get() != nullptr
                                                   ? coverage[index].view.Get()
                                                   : coverage[0].view.Get();
                            }
                            layTraces(context, composite, views);
                        });
        }
        if (traces) {
            drawn.keep(*frame, view, targetWidth, targetHeight, pixelRatio);
            ++(change.whole ? done.whole : done.parts);
        }

        // The picture itself: the screen's colour, then each pass over what is there.
        context->OMSetRenderTargets(1, &target, nullptr);
        const Rgba& screen = view.screen;
        const std::array<float, 4> cleared{screen[0] * screen[3], screen[1] * screen[3],
                                           screen[2] * screen[3], screen[3]};
        context->ClearRenderTargetView(target, cleared.data());
        context->OMSetBlendState(overBlend.Get(), nullptr, kEverySample);
        const std::array<float, 2> canvas{static_cast<float>(width), static_cast<float>(height)};
        const auto drawBands = [&](std::size_t firstBand, std::size_t bandCount,
                                   const Fade& bandFade) {
            if (bandCount == 0) {
                return;
            }
            const BandUniforms uniforms{
                .canvas = canvas, .first = static_cast<std::uint32_t>(firstBand), .fade = bandFade};
            context->UpdateSubresource(bandConstants.Get(), 0, nullptr, &uniforms, 0, 0);
            context->VSSetShader(bandVertexShader.Get(), nullptr, 0);
            context->PSSetShader(bandPixelShader.Get(), nullptr, 0);
            ID3D11Buffer* const constants = bandConstants.Get();
            context->VSSetConstantBuffers(0, 1, &constants);
            context->PSSetConstantBuffers(0, 1, &constants);
            ID3D11ShaderResourceView* const bands = bandBuffer.view.Get();
            context->VSSetShaderResources(kBandsSlot, 1, &bands);
            context->PSSetShaderResources(kBandsSlot, 1, &bands);
            // Six corners a band, one instance a band.
            context->DrawInstanced(6, static_cast<UINT>(bandCount), 0, 0);
        };
        drawBands(0, gridBands, undimmed);
        drawBands(gridBands, under.size() - gridBands, fade);
        if (traces) {
            // The layer over the grid and the shading, dimmed here. The coverage targets leave
            // the slots the composite read them from: the layer takes the first.
            const std::array<ID3D11ShaderResourceView*, kCoverageTargets> views{kept.view.Get()};
            context->OMSetBlendState(layerBlend.Get(), nullptr, kEverySample);
            context->UpdateSubresource(layerConstants.Get(), 0, nullptr, &fade, 0, 0);
            context->VSSetShader(compositeVertexShader.Get(), nullptr, 0);
            context->PSSetShader(layerPixelShader.Get(), nullptr, 0);
            ID3D11Buffer* const constants = layerConstants.Get();
            context->PSSetConstantBuffers(0, 1, &constants);
            context->PSSetShaderResources(0, static_cast<UINT>(views.size()), views.data());
            context->Draw(3, 0);
            context->OMSetBlendState(overBlend.Get(), nullptr, kEverySample);
        }
        drawBands(under.size(), over.size(), undimmed);

        // Nothing of the picture left bound: the caller's target is free to be presented or
        // resized, and the coverage targets and the layer to be drawn into for the next picture.
        context->OMSetRenderTargets(0, nullptr, nullptr);
        const std::array<ID3D11ShaderResourceView*, kCoverageTargets> none{};
        context->PSSetShaderResources(0, static_cast<UINT>(none.size()), none.data());
        return Result::kDrawn;
    }

private:
    static float clipToPixels(double clip, double size)
    {
        return static_cast<float>((clip + 1.0) / 2.0 * size);
    }

    // The first `targets` coverage targets at the target's size, as the page makes them
    // (trace-renderer.ts, fitCoverage): those of another size are released, and each is made when a
    // frame's traces first need it, so a window holds the targets of the most traces it has shown
    // at its size, not all four (each is 4 bytes a pixel, used or not).
    bool fitCoverage(UINT width, UINT height, std::size_t targets)
    {
        if (coverage[0].target.Get() != nullptr &&
            (coverageWidth != width || coverageHeight != height)) {
            coverage = {};
        }
        for (std::size_t index = 0; index < targets; ++index) {
            if (coverage[index].target.Get() != nullptr) {
                continue;
            }
            coverage[index] =
                refuseTargets ? CoverageTarget{} : makeCoverageTarget(device.Get(), width, height);
            if (coverage[index].target.Get() == nullptr) {
                coverage = {};
                return false;
            }
        }
        coverageWidth = width;
        coverageHeight = height;
        return true;
    }

    // The target a difference's filled parts are drawn to, made when one is first shown.
    bool fitAreaCoverage(UINT width, UINT height)
    {
        if (areaCoverage.target.Get() != nullptr && areaWidth == width && areaHeight == height) {
            return true;
        }
        areaCoverage =
            refuseTargets ? CoverageTarget{} : makeCoverageTarget(device.Get(), width, height);
        areaWidth = width;
        areaHeight = height;
        return areaCoverage.target.Get() != nullptr;
    }

    // A texture for the traces' layer, of the target's size; empty when Direct3D refuses it.
    [[nodiscard]] CoverageTarget makeLayer(UINT width, UINT height) const
    {
        return refuseTargets || refuseLayer
                   ? CoverageTarget{}
                   : makeTarget(device.Get(), width, height, DXGI_FORMAT_B8G8R8A8_UNORM);
    }

    // The traces' layer, at the target's size: kept while the size holds, released and made anew
    // when it changes, its spare with it. A layer made anew shows nothing, so the frame drawn is
    // forgotten with it.
    bool fitLayer(UINT width, UINT height)
    {
        if (kept.target.Get() != nullptr && keptWidth == width && keptHeight == height) {
            return true;
        }
        drawn.drop();
        spare = {};
        kept = makeLayer(width, height);
        keptWidth = width;
        keptHeight = height;
        return kept.target.Get() != nullptr;
    }

    // The layer a roll copies the kept traces into, made when the first roll needs it.
    bool fitSpare()
    {
        if (spare.target.Get() == nullptr) {
            spare = makeLayer(keptWidth, keptHeight);
        }
        return spare.target.Get() != nullptr;
    }

    // What every trace of a frame shares: where its points sit across the screen, the scale and
    // the line.
    static TraceUniforms traceUniforms(const FrameView& frame, const TraceView& view, double width,
                                       double height)
    {
        const bool minMax = frame.mode == protocol::FrameMode::kMinMax;
        TraceUniforms uniforms;
        uniforms.count = static_cast<std::int32_t>(frame.pointCount);
        uniforms.stride = minMax ? 2 : 1;
        // Where the points sit and how wide the line is: shared with what works out the pixels
        // to draw again (PictureChange), so the two agree.
        const TracePlacement placement = tracePlacement(frame, view.view);
        uniforms.offset = placement.offset;
        uniforms.positions = placement.positions;
        uniforms.frameLeft = placement.frameLeft;
        uniforms.frameScale = placement.frameScale;
        uniforms.scale = static_cast<float>(std::pow(10.0, view.verticalScaleDb / 20.0));
        const TraceLine line = traceLine(frame, placement, view.traceShape, view.lineWidth, width);
        uniforms.fill = view.traceShape == protocol::TraceShape::kFilled ? 1 : 0;
        uniforms.lineHalf = line.lineHalf;
        uniforms.canvasX = static_cast<float>(width);
        uniforms.canvasY = static_cast<float>(height);
        uniforms.dotEvery = line.dotEvery;
        uniforms.dotRadius = line.dotRadius;
        return uniforms;
    }

    // The trace pass's shaders and the frame's values, for the draws into the coverage targets.
    void startTracePass(ID3D11DeviceContext* context) const
    {
        context->VSSetShader(traceVertexShader.Get(), nullptr, 0);
        context->PSSetShader(tracePixelShader.Get(), nullptr, 0);
        ID3D11Buffer* const constants = traceConstants.Get();
        context->VSSetConstantBuffers(0, 1, &constants);
        context->PSSetConstantBuffers(0, 1, &constants);
        ID3D11ShaderResourceView* const values = valueBuffer.view.Get();
        context->VSSetShaderResources(kValuesSlot, 1, &values);
    }

    // The draws that follow go into `into`: cleared, nothing covered, for a whole picture; as it
    // is for a change in parts, each of which is cleared as it is drawn (forEachPart).
    static void startCoverage(ID3D11DeviceContext* context, const CoverageTarget& into, bool whole)
    {
        ID3D11RenderTargetView* const views = into.target.Get();
        context->OMSetRenderTargets(1, &views, nullptr);
        if (whole) {
            const std::array<float, 4> nothing{};
            context->ClearRenderTargetView(into.target.Get(), nothing.data());
        }
    }

    // What a pass draws: the whole target, or each of a change's parts, clipped to it and cleared
    // first (a part's pixels are drawn afresh; outside the parts nothing is touched). Direct3D
    // clears a whole view whatever the scissor, so a part is cleared by drawing nothing over it.
    template <typename Draw>
    void forEachPart(ID3D11DeviceContext* context, const PictureChange& change,
                     std::uint32_t points, std::uint32_t height, Draw draw) const
    {
        if (change.whole) {
            draw(PictureChange::Part{.left = 0, .right = 0, .first = 0, .count = points});
            return;
        }
        context->RSSetState(clippedRasterizer.Get());
        for (std::size_t index = 0; index < change.partCount; ++index) {
            const PictureChange::Part& part = change.parts[index];
            const D3D11_RECT clip{.left = static_cast<LONG>(part.left),
                                  .top = 0,
                                  .right = static_cast<LONG>(part.right),
                                  .bottom = static_cast<LONG>(height)};
            context->RSSetScissorRects(1, &clip);
            context->OMSetBlendState(clearBlend.Get(), nullptr, kEverySample);
            context->VSSetShader(compositeVertexShader.Get(), nullptr, 0);
            context->PSSetShader(clearPixelShader.Get(), nullptr, 0);
            context->Draw(3, 0);
            draw(part);
        }
        context->RSSetState(rasterizer.Get());
    }

    // The pieces of one block of values: five parts of six corners each, one instance per point,
    // the larger kept in `channel` of the target.
    void drawPieces(ID3D11DeviceContext* context, std::size_t channel,
                    const TraceUniforms& uniforms, std::uint32_t points) const
    {
        context->OMSetBlendState(traceBlends[channel].Get(), nullptr, kEverySample);
        context->UpdateSubresource(traceConstants.Get(), 0, nullptr, &uniforms, 0, 0);
        context->DrawInstanced(30, points, 0, 0);
    }

    // Each trace's coverage into its channel of its target, the larger kept where its pieces
    // overlap; returns the composite's colours and counts. With `filled`, the last lane (a
    // difference's) is left out: its filled parts are drawn in its place. The targets are scratch:
    // for a change in parts, only the parts are cleared and drawn, from the points whose pieces
    // reach them, and the rest of a target holds nothing that is read.
    CompositeUniforms drawCoverage(ID3D11DeviceContext* context, const FrameView& frame,
                                   const TraceView& view,
                                   const std::vector<std::span<const float>>& blocks,
                                   const std::vector<Rgba>& colours,
                                   const std::vector<std::uint32_t>& firsts, double width,
                                   double height, bool filled, const PictureChange& change)
    {
        TraceUniforms uniforms = traceUniforms(frame, view, width, height);
        const std::vector<Lane> laneList = traceLanes(blocks.size(), view.layout, frame.compared());
        // One overlaid trace may be highlighted (trace-renderer.ts): layered last, in front, and
        // the others of its lane in a colour moved toward the screen's, keeping their coverage.
        const TraceLayering highlighted = traceLayering(
            blocks.size(), view.layout, frame.compared(), view.highlightedTrace(frame));
        CompositeUniforms composite;
        composite.traces = static_cast<std::int32_t>(blocks.size());
        composite.attachments = static_cast<std::int32_t>(coverageTargets(blocks.size()));
        for (std::size_t place = 0; place < blocks.size(); ++place) {
            const std::size_t index = highlighted.order[place];
            const Rgba white{1.0f, 1.0f, 1.0f, 1.0f};
            Rgba& colour = composite.colours[place];
            colour = index < colours.size() ? colours[index] : white;
            if (highlighted.dimmed[index]) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    colour[channel] =
                        view.screen[channel] + static_cast<float>(protocol::kHighlightOthersAlpha) *
                                                   (colour[channel] - view.screen[channel]);
                }
            }
            // A trace sharing its lane is translucent as a whole (trace-renderer.ts).
            if (highlighted.translucent[index]) {
                colour[3] *= kOverlaidTraceAlpha;
            }
        }
        if (!change.whole && change.partCount == 0) {
            return composite; // The same traces: nothing is drawn again.
        }
        for (std::size_t attachment = 0; attachment < coverageTargets(blocks.size());
             ++attachment) {
            startCoverage(context, coverage[attachment], change.whole);
            forEachPart(context, change, frame.pointCount, static_cast<std::uint32_t>(height),
                        [&](const PictureChange::Part& part) {
                            startTracePass(context);
                            const std::size_t end = std::min(blocks.size(), attachment * 4 + 4);
                            for (std::size_t place = attachment * 4; place < end; ++place) {
                                const std::size_t index = highlighted.order[place];
                                if (filled && index + 1 == blocks.size()) {
                                    continue; // Nothing of it is drawn.
                                }
                                uniforms.center = static_cast<float>(laneList[index].center);
                                uniforms.halfHeight =
                                    static_cast<float>(laneList[index].halfHeight);
                                uniforms.first = firsts[index];
                                uniforms.firstPoint = static_cast<std::int32_t>(part.first);
                                drawPieces(context, place % 4, uniforms,
                                           static_cast<std::uint32_t>(part.count));
                            }
                        });
        }
        return composite;
    }

    // A difference's filled parts (differenceAreas, from `first` in the frame's values) into the
    // channels of their own target: what is shared, what is lost, what is gained, in `colours`.
    // Each part is a low and a high per point, whatever the frame's own mode, drawn with soft
    // edges and no line's width (limits.ts, filledAreaLineHalf).
    CompositeUniforms drawAreaCoverage(ID3D11DeviceContext* context, const FrameView& frame,
                                       const TraceView& view, std::uint32_t first, const Lane& lane,
                                       const std::array<Rgba, 3>& colours, double width,
                                       double height, const PictureChange& change)
    {
        TraceUniforms uniforms = traceUniforms(frame, view, width, height);
        uniforms.stride = 2;
        uniforms.lineHalf = static_cast<float>(protocol::kFilledAreaLineHalf);
        uniforms.dotEvery = 0;
        // The difference's parts are areas of their own, not traces filled to zero.
        uniforms.fill = 0;
        uniforms.center = static_cast<float>(lane.center);
        uniforms.halfHeight = static_cast<float>(lane.halfHeight);
        CompositeUniforms composite;
        composite.traces = static_cast<std::int32_t>(colours.size());
        composite.attachments = 1;
        // What is shared, then what is lost, then what is gained: the composite's first three
        // traces.
        std::ranges::copy(colours, composite.colours.begin());
        if (!change.whole && change.partCount == 0) {
            return composite;
        }
        startCoverage(context, areaCoverage, change.whole);
        // Shared, lost above and below, gained above and below: the channel of each.
        const std::array<std::size_t, kDifferenceParts> channels{0, 1, 1, 2, 2};
        forEachPart(context, change, frame.pointCount, static_cast<std::uint32_t>(height),
                    [&](const PictureChange::Part& again) {
                        startTracePass(context);
                        for (std::size_t part = 0; part < kDifferenceParts; ++part) {
                            uniforms.first =
                                first + static_cast<std::uint32_t>(part * frame.pointCount * 2);
                            uniforms.firstPoint = static_cast<std::int32_t>(again.first);
                            // What is shared keeps a line along zero where it has no height; what
                            // is gained or lost fades out where it is thinner than a pixel.
                            uniforms.thin = part == 0 ? 0 : 1;
                            drawPieces(context, channels[part], uniforms,
                                       static_cast<std::uint32_t>(again.count));
                        }
                    });
        return composite;
    }

    // The traces of `from`'s channels layered over what the target holds, in the uniforms'
    // colours: one triangle over the whole target.
    void layTraces(ID3D11DeviceContext* context, const CompositeUniforms& uniforms,
                   const std::array<ID3D11ShaderResourceView*, kCoverageTargets>& from) const
    {
        context->UpdateSubresource(compositeConstants.Get(), 0, nullptr, &uniforms, 0, 0);
        context->VSSetShader(compositeVertexShader.Get(), nullptr, 0);
        context->PSSetShader(compositePixelShader.Get(), nullptr, 0);
        ID3D11Buffer* const constants = compositeConstants.Get();
        context->PSSetConstantBuffers(0, 1, &constants);
        context->PSSetShaderResources(0, static_cast<UINT>(from.size()), from.data());
        context->Draw(3, 0);
    }

    // The strip's cells as opaque boxes, white or black (frame-barcode.ts).
    static void addBarcode(std::vector<BandInstance>& out, const BarcodeValues& values,
                           double width, double height, double pixelRatio)
    {
        const BarcodeStrip strip = barcodeStrip(width, height, pixelRatio);
        const std::array rows{barcodeRow(values.picture), barcodeRow(values.drawnFor)};
        for (std::size_t row = 0; row < rows.size(); ++row) {
            // From the top on the page; from the bottom here.
            const double top = height - (strip.top + static_cast<double>(row) * strip.cell);
            for (std::size_t cell = 0; cell < kBarcodeRowCells; ++cell) {
                const double left = strip.left + static_cast<double>(cell) * strip.cell;
                const float shade = rows[row][cell] ? 1.0f : 0.0f;
                out.push_back({.left = static_cast<float>(left),
                               .right = static_cast<float>(left + strip.cell),
                               .bottom = static_cast<float>(top - strip.cell),
                               .top = static_cast<float>(top),
                               .colour = {shade, shade, shade, 1.0f}});
            }
        }
    }

    // The page's grid (grid.ts), by the type and steps its trace view names: the Density's
    // equal divisions, or a tempo-synced sweep's beats and bars in Beats mode (the frame's cycle
    // fields), and each lane's level and zero lines (the zero lines alone with None), as lines of
    // the page's width centred where it strokes them.
    static void addGrid(std::vector<BandInstance>& out, const FrameView* frame,
                        const TraceView& view, std::size_t blocks, double width, double height,
                        double pixelRatio)
    {
        // The screen's lanes (screenLanes), as the page lays them out; a frame with neither views
        // nor lanes (No tempo) takes the lanes the page gives it.
        const bool compared = frame != nullptr && frame->compared();
        const std::size_t laneCount = blocks > 0 ? screenLanes(blocks, view.layout, compared).size()
                                      : view.layout == protocol::ViewLayout::kStacked
                                          ? view.emptyFrameLanes
                                          : 1;
        std::vector<VerticalLine> musical;
        const bool synced = frame != nullptr && frame->has(protocol::FrameFlag::kSynced) &&
                            !frame->has(protocol::FrameFlag::kNoTempo);
        if (synced) {
            // Fine's guard is in CSS pixels, as the page measures its screen.
            musical = musicalGridLines(frame->cycleStart, frame->spanQuarterNotes,
                                       frame->barQuarterNotes, view.view,
                                       {.time = view.gridTime,
                                        .division = view.beatDivision,
                                        .widthCss = width / std::max(1.0, pixelRatio)});
        }
        const GridLines lines = gridLines(width, height, laneCount, pixelRatio,
                                          {.type = view.gridType,
                                           .level = view.gridLevel,
                                           .columns = gridColumns(view.gridTime),
                                           .vertical = synced ? &musical : nullptr});
        const double half = lines.lineWidth / 2.0;
        for (const GridLines::Vertical& line : lines.vertical) {
            out.push_back({.left = static_cast<float>(line.x - half),
                           .right = static_cast<float>(line.x + half),
                           .bottom = 0.0f,
                           .top = static_cast<float>(height),
                           .colour = line.strong ? view.axis : view.grid,
                           .softX = 1});
        }
        for (const GridLines::Horizontal& line : lines.horizontal) {
            // From the top on the page's canvas; from the bottom here.
            const double y = height - line.y;
            out.push_back({.left = 0.0f,
                           .right = static_cast<float>(width),
                           .bottom = static_cast<float>(y - half),
                           .top = static_cast<float>(y + half),
                           .colour = line.axis ? view.axis : view.grid,
                           .softY = 1});
        }
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11VertexShader> traceVertexShader;
    ComPtr<ID3D11PixelShader> tracePixelShader;
    ComPtr<ID3D11VertexShader> compositeVertexShader;
    ComPtr<ID3D11PixelShader> compositePixelShader;
    ComPtr<ID3D11VertexShader> bandVertexShader;
    ComPtr<ID3D11PixelShader> bandPixelShader;
    ComPtr<ID3D11PixelShader> clearPixelShader;
    ComPtr<ID3D11PixelShader> layerPixelShader;
    ComPtr<ID3D11BlendState> overBlend;
    ComPtr<ID3D11BlendState> layerBlend;
    ComPtr<ID3D11BlendState> clearBlend;
    // The larger kept in the red, the green, the blue and the alpha channel.
    std::array<ComPtr<ID3D11BlendState>, 4> traceBlends;
    ComPtr<ID3D11RasterizerState> rasterizer;
    ComPtr<ID3D11RasterizerState> clippedRasterizer;
    ComPtr<ID3D11DepthStencilState> depthStencil;
    ComPtr<ID3D11Buffer> traceConstants;
    ComPtr<ID3D11Buffer> compositeConstants;
    ComPtr<ID3D11Buffer> bandConstants;
    ComPtr<ID3D11Buffer> layerConstants;
    FrameBuffer valueBuffer;
    FrameBuffer bandBuffer;
    std::array<CoverageTarget, kCoverageTargets> coverage;
    UINT coverageWidth = 0;
    UINT coverageHeight = 0;
    CoverageTarget areaCoverage;
    UINT areaWidth = 0;
    UINT areaHeight = 0;
    // The traces' layer, kept from frame to frame, and the frame it shows: none when it shows no
    // whole frame (not drawn yet, or made anew). From the first roll, a second layer the kept
    // traces are copied into, moved; the two then change places.
    CoverageTarget kept;
    CoverageTarget spare;
    UINT keptWidth = 0;
    UINT keptHeight = 0;
    DrawnFrame drawn;
    Work done;
    bool refuseTargets = false;
    bool refuseLayer = false;
    bool refuseBuffers = false;
};

} // namespace

std::unique_ptr<D3D11TraceRenderer> D3D11TraceRenderer::create(ID3D11Device* device)
{
    if (device == nullptr) {
        return nullptr;
    }
    auto renderer = std::make_unique<Renderer>();
    if (!renderer->prepare(device)) {
        return nullptr;
    }
    return renderer;
}

} // namespace orizon::editor
