#include "PictureSequences.h"
#include "TracePictures.h"
#include "editor/TraceGeometry.h"
#include "win/D3D11TraceRenderer.h"

// windows.h first: the other Windows headers depend on it.
// clang-format off
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// clang-format on
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <d3d11.h>
#include <d3d11sdklayers.h>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <wrl/client.h>

// The Windows counterpart of MetalTraceRendererTests.mm: the Direct3D renderer draws the page's
// pictures, and what the editor draws differently from the page (the playhead at its exact
// position, the grid, the dimming), as the Metal renderer does.

namespace orizon::editor {
namespace {

using Microsoft::WRL::ComPtr;

// The pictures are gzipped, and the Windows build has no zlib to link as the macOS tests do: what
// follows inflates them (RFC 1951, as zlib's puff does, a bit at a time), and the checksum in
// gzip's trailer says that it did.

// A deflate stream's bits, the least significant of each byte first. Past the end it gives zeros
// and says so.
class BitReader
{
public:
    explicit BitReader(std::span<const std::uint8_t> source) : bytes(source) {}

    std::size_t take(std::size_t count)
    {
        std::size_t value = 0;
        for (std::size_t bit = 0; bit < count; ++bit) {
            if (position / 8 >= bytes.size()) {
                ended = true;
                return 0;
            }
            const std::size_t one =
                (static_cast<std::size_t>(bytes[position / 8]) >> (position % 8)) & 1U;
            value |= one << bit;
            ++position;
        }
        return value;
    }
    // On to the next whole byte, where a stored block's bytes and the stream's trailer start.
    void alignToByte() { position = (position + 7) / 8 * 8; }
    [[nodiscard]] std::size_t byteOffset() const { return position / 8; }
    [[nodiscard]] bool pastEnd() const { return ended; }

private:
    std::span<const std::uint8_t> bytes;
    std::size_t position = 0;
    bool ended = false;
};

// A canonical Huffman code made from its symbols' code lengths (RFC 1951, 3.2.2): how many codes
// there are of each length, and the symbols in the order of their codes.
class HuffmanCode
{
public:
    explicit HuffmanCode(std::span<const std::uint8_t> lengths)
    {
        for (const std::uint8_t length : lengths) {
            ++counts[length];
        }
        counts[0] = 0;
        std::array<std::size_t, kMaxBits + 2> offsets{};
        for (std::size_t length = 1; length <= kMaxBits; ++length) {
            offsets[length + 1] = offsets[length] + counts[length];
        }
        symbols.resize(lengths.size());
        for (std::size_t symbol = 0; symbol < lengths.size(); ++symbol) {
            if (lengths[symbol] != 0) {
                symbols[offsets[lengths[symbol]]++] = symbol;
            }
        }
    }

    // The next symbol; nullopt when the bits are no code.
    [[nodiscard]] std::optional<std::size_t> next(BitReader& bits) const
    {
        std::size_t code = 0;
        std::size_t first = 0;
        std::size_t index = 0;
        for (std::size_t length = 1; length <= kMaxBits; ++length) {
            code |= bits.take(1);
            const std::size_t count = counts[length];
            if (code < first + count) {
                return symbols[index + (code - first)];
            }
            index += count;
            first = (first + count) << 1U;
            code <<= 1U;
        }
        return std::nullopt;
    }

private:
    static constexpr std::size_t kMaxBits = 15;
    std::array<std::size_t, kMaxBits + 1> counts{};
    std::vector<std::size_t> symbols;
};

// A deflate stream inflated onto `out`; false when it is not one.
bool inflateInto(BitReader& bits, std::vector<std::uint8_t>& out)
{
    // RFC 1951, 3.2.5 and 3.2.7: what the length and distance symbols stand for, and the order
    // the code lengths' own code lengths come in.
    static constexpr std::array<std::size_t, 29> kLengthBase{
        3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array<std::size_t, 29> kLengthExtra{
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::array<std::size_t, 30> kDistanceBase{
        1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::array<std::size_t, 30> kDistanceExtra{
        0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    static constexpr std::array<std::size_t, 19> kLengthOrder{16, 17, 18, 0, 8,  7, 9,  6, 10, 5,
                                                              11, 4,  12, 3, 13, 2, 14, 1, 15};
    constexpr std::size_t kFixedLiterals = 288;
    constexpr std::size_t kFixedDistances = 30;
    for (bool last = false; !last;) {
        last = bits.take(1) == 1;
        const std::size_t type = bits.take(2);
        if (bits.pastEnd() || type == 3) {
            return false;
        }
        if (type == 0) {
            // Stored: its length, the length's complement, and its bytes as they are.
            bits.alignToByte();
            const std::size_t length = bits.take(16);
            const std::size_t complement = bits.take(16);
            if (bits.pastEnd() || (length ^ complement) != 0xFFFFU) {
                return false;
            }
            for (std::size_t index = 0; index < length; ++index) {
                out.push_back(static_cast<std::uint8_t>(bits.take(8)));
            }
            if (bits.pastEnd()) {
                return false;
            }
            continue;
        }
        // The code lengths of the literals and lengths, then of the distances.
        std::vector<std::uint8_t> lengths;
        std::size_t literalCount = kFixedLiterals;
        if (type == 1) {
            // The fixed codes (3.2.6).
            lengths.assign(kFixedLiterals + kFixedDistances, std::uint8_t{8});
            for (std::size_t symbol = 144; symbol < 256; ++symbol) {
                lengths[symbol] = 9;
            }
            for (std::size_t symbol = 256; symbol < 280; ++symbol) {
                lengths[symbol] = 7;
            }
            for (std::size_t symbol = kFixedLiterals; symbol < lengths.size(); ++symbol) {
                lengths[symbol] = 5;
            }
        } else {
            // The block's own codes (3.2.7), their lengths coded in turn.
            literalCount = bits.take(5) + 257;
            const std::size_t distanceCount = bits.take(5) + 1;
            const std::size_t orderCount = bits.take(4) + 4;
            std::array<std::uint8_t, 19> orderLengths{};
            for (std::size_t index = 0; index < orderCount; ++index) {
                orderLengths[kLengthOrder[index]] = static_cast<std::uint8_t>(bits.take(3));
            }
            const HuffmanCode orderCode(orderLengths);
            while (lengths.size() < literalCount + distanceCount) {
                const std::optional<std::size_t> symbol = orderCode.next(bits);
                if (!symbol || bits.pastEnd()) {
                    return false;
                }
                if (*symbol < 16) {
                    lengths.push_back(static_cast<std::uint8_t>(*symbol));
                    continue;
                }
                // 16 repeats the last length; 17 and 18 are runs of zeros.
                std::uint8_t repeated = 0;
                std::size_t times = 0;
                if (*symbol == 16) {
                    if (lengths.empty()) {
                        return false;
                    }
                    repeated = lengths.back();
                    times = 3 + bits.take(2);
                } else if (*symbol == 17) {
                    times = 3 + bits.take(3);
                } else {
                    times = 11 + bits.take(7);
                }
                lengths.insert(lengths.end(), times, repeated);
            }
            if (lengths.size() != literalCount + distanceCount) {
                return false;
            }
        }
        const std::span<const std::uint8_t> every(lengths);
        const HuffmanCode literalCode(every.first(literalCount));
        const HuffmanCode distanceCode(every.subspan(literalCount));
        for (;;) {
            const std::optional<std::size_t> symbol = literalCode.next(bits);
            if (!symbol || bits.pastEnd()) {
                return false;
            }
            if (*symbol == 256) {
                break; // The block's end.
            }
            if (*symbol < 256) {
                out.push_back(static_cast<std::uint8_t>(*symbol));
                continue;
            }
            // A run copied from what is already out: its length, then how far back it starts.
            const std::size_t lengthSymbol = *symbol - 257;
            if (lengthSymbol >= kLengthBase.size()) {
                return false;
            }
            const std::size_t length =
                kLengthBase[lengthSymbol] + bits.take(kLengthExtra[lengthSymbol]);
            const std::optional<std::size_t> distanceSymbol = distanceCode.next(bits);
            if (!distanceSymbol || *distanceSymbol >= kDistanceBase.size()) {
                return false;
            }
            const std::size_t back =
                kDistanceBase[*distanceSymbol] + bits.take(kDistanceExtra[*distanceSymbol]);
            if (bits.pastEnd() || back > out.size()) {
                return false;
            }
            for (std::size_t index = 0; index < length; ++index) {
                const std::uint8_t copied = out[out.size() - back];
                out.push_back(copied);
            }
        }
    }
    return true;
}

// The CRC-32 gzip's trailer carries (RFC 1952).
std::uint32_t checksum(std::span<const std::uint8_t> bytes)
{
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const std::uint8_t each : bytes) {
        crc ^= each;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ ((crc & 1U) != 0 ? 0xEDB88320U : 0U);
        }
    }
    return ~crc;
}

// A gzip file (RFC 1952) inflated onto `out`; false when it is not one or its trailer's checksum
// and length are not those of what came out.
bool gunzipInto(std::span<const std::uint8_t> packed, std::vector<std::uint8_t>& out)
{
    constexpr std::size_t kHeader = 10;
    constexpr std::size_t kTrailer = 8;
    if (packed.size() < kHeader + kTrailer || packed[0] != 0x1F || packed[1] != 0x8B ||
        packed[2] != 8) {
        return false;
    }
    // After the fixed header, the fields its flags announce: an extra field by its length, a name
    // and a comment each up to its zero, a header checksum.
    const unsigned flags = packed[3];
    std::size_t at = kHeader;
    if ((flags & 0x04U) != 0) {
        at += 2 + (static_cast<std::size_t>(packed[at]) |
                   (static_cast<std::size_t>(packed[at + 1]) << 8U));
    }
    for (const unsigned text : {0x08U, 0x10U}) {
        if ((flags & text) != 0) {
            while (at < packed.size() && packed[at] != 0) {
                ++at;
            }
            ++at;
        }
    }
    if ((flags & 0x02U) != 0) {
        at += 2;
    }
    if (at + kTrailer > packed.size()) {
        return false;
    }
    BitReader bits(packed.subspan(at));
    if (!inflateInto(bits, out)) {
        return false;
    }
    bits.alignToByte();
    const std::size_t trailer = at + bits.byteOffset();
    if (trailer + kTrailer > packed.size()) {
        return false;
    }
    const auto word = [&](std::size_t from) {
        return static_cast<std::uint32_t>(packed[from]) |
               (static_cast<std::uint32_t>(packed[from + 1]) << 8U) |
               (static_cast<std::uint32_t>(packed[from + 2]) << 16U) |
               (static_cast<std::uint32_t>(packed[from + 3]) << 24U);
    };
    return word(trailer) == checksum(out) &&
           word(trailer + 4) == static_cast<std::uint32_t>(out.size());
}

// `size` bytes from a gzipped picture; a picture that does not inflate to them fails the test and
// comes back blank.
std::vector<std::uint8_t> gunzip(const std::vector<std::uint8_t>& packed, std::size_t size)
{
    std::vector<std::uint8_t> out;
    out.reserve(size);
    EXPECT_TRUE(gunzipInto(packed, out)) << "the picture is not the gzip file its trailer checks";
    EXPECT_EQ(out.size(), size);
    if (out.size() != size) {
        out.assign(size, 0);
    }
    return out;
}

struct Scene
{
    std::string name;
    std::size_t width = 0;
    std::size_t height = 0;
    double ratio = 1.0;
    std::vector<std::byte> bytes;
    TraceView view;
    // Premultiplied RGBA rows from the bottom, as WebGL reads them.
    std::vector<std::uint8_t> pixels;
    // The frame barcode's values, where the scene has the diagnostic switch on.
    std::optional<BarcodeValues> barcode;

    [[nodiscard]] FrameView frame() const
    {
        const std::optional<FrameView> read = FrameView::read(bytes);
        if (!read) {
            throw std::runtime_error("a scene's frame does not read");
        }
        return *read;
    }
};

// Every scene of the pictures, read once.
const std::vector<Scene>& scenes()
{
    static const std::vector<Scene> kLoaded = [] {
        std::vector<Scene> out;
        for (const nlohmann::json& entry : tracePictures().at("scenes")) {
            Scene scene;
            scene.name = entry.at("name").get<std::string>();
            scene.width = entry.at("width").get<std::size_t>();
            scene.height = entry.at("height").get<std::size_t>();
            scene.ratio = entry.at("ratio").get<double>();
            for (const std::uint8_t each : unbase64(entry.at("frame").get<std::string>())) {
                scene.bytes.push_back(static_cast<std::byte>(each));
            }
            const auto view = TraceView::parse(entry.at("traceView"));
            EXPECT_TRUE(view) << scene.name;
            scene.view = view.value_or(TraceView{});
            scene.pixels = gunzip(unbase64(entry.at("pixels").get<std::string>()),
                                  scene.width * scene.height * 4);
            EXPECT_TRUE(FrameView::read(scene.bytes)) << scene.name;
            if (entry.contains("barcode")) {
                scene.barcode = BarcodeValues{
                    .picture = entry.at("barcode").at("picture").get<std::uint64_t>(),
                    .drawnFor = entry.at("barcode").at("drawnFor").get<std::uint64_t>()};
            }
            out.push_back(std::move(scene));
        }
        return out;
    }();
    return kLoaded;
}

// A picture read back from the GPU: premultiplied RGBA rows from the bottom, as the page's.
struct Picture
{
    std::size_t width = 0;
    std::size_t height = 0;
    std::vector<std::uint8_t> pixels;

    [[nodiscard]] const std::uint8_t* at(std::size_t x, std::size_t y) const
    {
        return &pixels[(y * width + x) * 4];
    }
};

// A device the tests draw with: the machine's graphics hardware, or Windows' software renderer
// (WARP), which a machine or a session with no graphics hardware still has and which does the
// arithmetic the same on every machine. With Direct3D's debug layer where Windows has it installed
// (its Graphics Tools feature), whose messages say when the renderer calls Direct3D wrongly, as
// Metal's API validation does for the macOS tests.
struct Graphics
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11InfoQueue> messages;
};

Graphics makeGraphics(D3D_DRIVER_TYPE driver)
{
    Graphics made;
    const std::array levels{D3D_FEATURE_LEVEL_11_0};
    for (const UINT layers : {static_cast<UINT>(D3D11_CREATE_DEVICE_DEBUG), 0U}) {
        if (made.device.Get() != nullptr) {
            continue;
        }
        if (FAILED(D3D11CreateDevice(
                nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT | layers, levels.data(),
                static_cast<UINT>(levels.size()), D3D11_SDK_VERSION, made.device.GetAddressOf(),
                nullptr, made.context.GetAddressOf()))) {
            made.device.Reset();
            made.context.Reset();
        }
    }
    // The debug layer's messages: none to read without the layer.
    if (made.device.Get() == nullptr || FAILED(made.device.As(&made.messages))) {
        made.messages.Reset();
    }
    return made;
}

const Graphics& hardware()
{
    static const Graphics kMade = makeGraphics(D3D_DRIVER_TYPE_HARDWARE);
    return kMade;
}

const Graphics& software()
{
    static const Graphics kMade = makeGraphics(D3D_DRIVER_TYPE_WARP);
    return kMade;
}

class D3D11TraceRendererTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        // The graphics hardware where there is some, as the editor draws; else the software
        // renderer.
        use(hardware().device.Get() != nullptr ? hardware() : software());
        if (device.Get() == nullptr) {
            GTEST_SKIP() << "No Direct3D 11 device, neither the hardware's nor WARP: the picture "
                            "parity tests need one.";
        }
        ASSERT_NE(renderer, nullptr);
    }

    void use(const Graphics& graphics)
    {
        device = graphics.device;
        context = graphics.context;
        messages = graphics.messages;
        onSoftware = &graphics == &software();
        renderer = device.Get() != nullptr ? D3D11TraceRenderer::create(device.Get()) : nullptr;
    }

    // How far a channel may be from the page's and still be its picture. One level: the page's
    // GPU and this renderer round their arithmetic differently. Two on graphics hardware, whose
    // own arithmetic differs again from the software renderer's (an Intel one put a few pixels
    // of a scene's partly covered edges a level further off).
    [[nodiscard]] int levels() const { return onSoftware ? 1 : 2; }

    // What the debug layer, where there is one, said of the test's calls: an error is a call the
    // renderer got wrong (a binding that is not what the shader reads, a draw Direct3D left out),
    // which nothing checks in a release build.
    void TearDown() override
    {
        ID3D11InfoQueue* const queue = messages.Get();
        if (queue == nullptr) {
            return;
        }
        const UINT64 stored = queue->GetNumStoredMessages();
        for (UINT64 index = 0; index < stored; ++index) {
            SIZE_T length = 0;
            if (FAILED(queue->GetMessage(index, nullptr, &length)) || length == 0) {
                continue;
            }
            // Eight-byte units: the message's own alignment.
            std::vector<std::uint64_t> storage((length + 7) / 8);
            auto* const message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
            if (SUCCEEDED(queue->GetMessage(index, message, &length)) &&
                (message->Severity == D3D11_MESSAGE_SEVERITY_ERROR ||
                 message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION)) {
                ADD_FAILURE() << "Direct3D: " << message->pDescription;
            }
        }
        queue->ClearStoredMessages();
    }

    // Draws into a texture like the window's (BGRA8, of the given size) and reads it back.
    std::optional<Picture> draw(std::size_t width, std::size_t height, const FrameView* frame,
                                const TraceView& view, double ratio, bool grid = false,
                                const BarcodeValues* barcode = nullptr)
    {
        D3D11_TEXTURE2D_DESC description{};
        description.Width = static_cast<UINT>(width);
        description.Height = static_cast<UINT>(height);
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        description.BindFlags = D3D11_BIND_RENDER_TARGET;
        // The copy the CPU reads the picture from.
        D3D11_TEXTURE2D_DESC readable = description;
        readable.Usage = D3D11_USAGE_STAGING;
        readable.BindFlags = 0;
        readable.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11RenderTargetView> target;
        ComPtr<ID3D11Texture2D> readback;
        if (FAILED(device->CreateTexture2D(&description, nullptr, texture.GetAddressOf())) ||
            FAILED(device->CreateRenderTargetView(texture.Get(), nullptr, target.GetAddressOf())) ||
            FAILED(device->CreateTexture2D(&readable, nullptr, readback.GetAddressOf()))) {
            ADD_FAILURE() << "Direct3D made no target of " << width << " by " << height;
            return std::nullopt;
        }
        const auto result =
            renderer->draw(context.Get(), target.Get(), static_cast<std::uint32_t>(width),
                           static_cast<std::uint32_t>(height), frame, view, ratio, grid, barcode);
        if (result != D3D11TraceRenderer::Result::kDrawn) {
            return std::nullopt;
        }
        context->CopyResource(readback.Get(), texture.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            ADD_FAILURE() << "Direct3D gave no picture back";
            return std::nullopt;
        }
        Picture picture{.width = width, .height = height, .pixels = {}};
        picture.pixels.resize(width * height * 4);
        const auto* bgra = static_cast<const std::uint8_t*>(mapped.pData);
        for (std::size_t y = 0; y < height; ++y) {
            // Direct3D's rows count from the top, each RowPitch bytes after the last.
            const std::uint8_t* row = bgra + (height - 1 - y) * mapped.RowPitch;
            for (std::size_t x = 0; x < width; ++x) {
                std::uint8_t* out = &picture.pixels[(y * width + x) * 4];
                out[0] = row[x * 4 + 2];
                out[1] = row[x * 4 + 1];
                out[2] = row[x * 4 + 0];
                out[3] = row[x * 4 + 3];
            }
        }
        context->Unmap(readback.Get(), 0);
        return picture;
    }

    std::optional<Picture> draw(const Scene& scene)
    {
        const FrameView frame = scene.frame();
        return draw(scene.width, scene.height, &frame, scene.view, scene.ratio, false,
                    scene.barcode ? &*scene.barcode : nullptr);
    }

    // The picture a renderer made now draws of the frame: none of its targets existed before.
    std::optional<Picture> drawWithNewRenderer(std::size_t width, std::size_t height,
                                               const FrameView& frame, const TraceView& view)
    {
        std::unique_ptr<D3D11TraceRenderer> kept = D3D11TraceRenderer::create(device.Get());
        std::swap(renderer, kept);
        auto drawn = draw(width, height, &frame, view, 1.0);
        std::swap(renderer, kept);
        return drawn;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11InfoQueue> messages;
    bool onSoftware = false;
    std::unique_ptr<D3D11TraceRenderer> renderer;
};

// The pixel columns where the editor deliberately differs from the page: the moving edges it draws
// at their exact positions with coverage, which the page snaps to whole pixels (AD-30). The
// playhead's are checked by their coverage below.
std::vector<bool> movingEdgeColumns(const Scene& scene)
{
    std::vector<bool> out(scene.width, false);
    const auto mark = [&](double from, double to) {
        for (auto column = static_cast<long long>(std::floor(from));
             column < static_cast<long long>(std::ceil(to)); ++column) {
            if (column >= 0 && std::cmp_less(column, scene.width)) {
                out[static_cast<std::size_t>(column)] = true;
            }
        }
    };
    const FrameView frame = scene.frame();
    const auto width = static_cast<double>(scene.width);
    for (const Band& band : cancellationBands(frame, scene.view.layout, scene.view.view)) {
        for (const double edge : {band.left, band.right}) {
            const double pixels = (edge + 1.0) / 2.0 * width;
            mark(pixels, pixels + 1.0);
        }
    }
    if (frame.has(protocol::FrameFlag::kSynced) && frame.cursor >= 0.0f) {
        const double position =
            (frame.cursor - scene.view.view.start) / (scene.view.view.end - scene.view.view.start);
        const PixelBand line = playheadBand(position, width, scene.ratio);
        // The page's snapped line may sit a pixel either side.
        mark(line.left - 1.0, line.right + 1.0);
    }
    return out;
}

void expectSamePicture(const Scene& scene, const Picture& drawn, int levels)
{
    ASSERT_EQ(drawn.pixels.size(), scene.pixels.size()) << scene.name;
    const std::vector<bool> skipped = movingEdgeColumns(scene);
    int worst = 0;
    std::size_t different = 0;
    std::string first;
    for (std::size_t y = 0; y < scene.height; ++y) {
        for (std::size_t x = 0; x < scene.width; ++x) {
            if (skipped[x]) {
                continue;
            }
            const std::uint8_t* expected = &scene.pixels[(y * scene.width + x) * 4];
            const std::uint8_t* actual = drawn.at(x, y);
            int difference = 0;
            for (int channel = 0; channel < 4; ++channel) {
                difference = std::max(difference, std::abs(expected[channel] - actual[channel]));
            }
            if (difference > levels) {
                if (different == 0) {
                    first = "(" + std::to_string(x) + ", " + std::to_string(y) + ") page " +
                            std::to_string(expected[0]) + "," + std::to_string(expected[1]) + "," +
                            std::to_string(expected[2]) + "," + std::to_string(expected[3]) +
                            " editor " + std::to_string(actual[0]) + "," +
                            std::to_string(actual[1]) + "," + std::to_string(actual[2]) + "," +
                            std::to_string(actual[3]);
                }
                ++different;
            }
            worst = std::max(worst, difference);
        }
    }
    EXPECT_EQ(different, 0U) << scene.name << ": worst " << worst << ", first at " << first;
}

// Every mode, time base and channel layout, Compare's shading, dim and a zoom's stretch: the
// editor draws the page's picture.
TEST_F(D3D11TraceRendererTest, DrawsThePagesPictureOfEveryScene)
{
    for (const Scene& scene : scenes()) {
        const auto drawn = draw(scene);
        ASSERT_TRUE(drawn) << scene.name;
        expectSamePicture(scene, *drawn, levels());
    }
}

// The same on Windows' software renderer, to a level: there the arithmetic is the same on every
// machine, so this holds whatever graphics hardware the tests run on.
TEST_F(D3D11TraceRendererTest, DrawsThePagesPictureOfEverySceneToALevelInSoftware)
{
    use(software());
    if (renderer == nullptr) {
        GTEST_SKIP() << "No software Direct3D 11 device.";
    }
    for (const Scene& scene : scenes()) {
        const auto drawn = draw(scene);
        ASSERT_TRUE(drawn) << scene.name;
        expectSamePicture(scene, *drawn, levels());
    }
}

// One renderer handed targets of changing sizes (larger, smaller, the same, back and forth) and
// frames whose lanes come and go sizes its coverage targets to each and draws each scene's own
// lanes.
TEST_F(D3D11TraceRendererTest, FollowsEachTargetsSizeAndEachFramesLanes)
{
    const std::vector<Scene>& all = scenes();
    std::vector<const Scene*> order;
    for (const Scene& scene : all) {
        order.push_back(&scene);
        order.push_back(&scene);
    }
    for (const Scene& scene : std::views::reverse(all)) {
        order.push_back(&scene);
    }
    for (const Scene* scene : order) {
        const auto drawn = draw(*scene);
        ASSERT_TRUE(drawn) << scene->name;
        expectSamePicture(*scene, *drawn, levels());
    }
}

// Drawn natively, the playhead moves by fractions of a pixel: at every position the light it gives
// off across a row adds up to its width and centres on its position, so it neither flashes as it
// crosses pixels (a line split over two pixels as bright as one on a pixel) nor steps.
TEST_F(D3D11TraceRendererTest, DrawsThePlayheadAtItsExactPosition)
{
    TraceView view = scenes().front().view;
    view.cursor = {1.0f, 1.0f, 1.0f, 1.0f};
    // The light a value gives off: sRGB decoded (IEC 61966-2-1).
    const auto light = [](double value) {
        return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
    };
    // Over nothing, as the parity scenes draw, and over the editor's own dark screen.
    for (const Rgba& screen :
         {Rgba{0.0f, 0.0f, 0.0f, 0.0f}, Rgba{3 / 255.0f, 3 / 255.0f, 4 / 255.0f, 1.0f}}) {
        view.screen = screen;
        const double background = light(screen[0]) * screen[3];
        for (const double ratio : {1.0, 2.0}) {
            const std::size_t width = ratio == 1.0 ? std::size_t{200} : std::size_t{400};
            for (const double position : {0.25, 0.2513, 0.2537, 0.2561, 0.2589}) {
                FrameView frame;
                frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
                frame.cursor = static_cast<float>(position);
                const auto drawn = draw(width, 20, &frame, view, ratio);
                ASSERT_TRUE(drawn);
                double covered = 0.0;
                double weighted = 0.0;
                for (std::size_t x = 0; x < width; ++x) {
                    // The line's light: what the pixel gives off beyond the screen's.
                    const double alpha = light(drawn->at(x, 10)[0] / 255.0) - background;
                    covered += alpha;
                    weighted += alpha * (static_cast<double>(x) + 0.5);
                }
                const double lineWidth = std::max(1.0, std::floor(ratio));
                // Within the rounding of the few 8-bit pixels it touches.
                EXPECT_NEAR(covered, lineWidth, 0.02)
                    << position << " at " << ratio << " over " << screen[3];
                EXPECT_NEAR(weighted / covered, position * static_cast<double>(width), 0.02)
                    << position << " at " << ratio << " over " << screen[3];
            }
        }
    }
}

// Drawn hard one pixel wide (a display at 100 %), the playhead's brightest pixel would give off
// twice the light on a pixel as between two, flashing as it moves. At every display scale its
// brightest pixel stays near as bright wherever it sits.
TEST_F(D3D11TraceRendererTest, KeepsThePlayheadEquallyBrightWhereverItSits)
{
    TraceView view = scenes().front().view;
    view.cursor = {1.0f, 1.0f, 1.0f, 1.0f};
    for (const double ratio : {1.0, 2.0}) {
        const auto width = static_cast<std::size_t>(200 * ratio);
        double brightest = 0.0;
        double dimmest = 1.0;
        for (int step = 0; step <= 20; ++step) {
            FrameView frame;
            frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
            // Across one whole device pixel, in twentieths.
            frame.cursor = static_cast<float>((50.0 + step / 20.0) / static_cast<double>(width));
            const auto drawn = draw(width, 20, &frame, view, ratio);
            ASSERT_TRUE(drawn);
            double peak = 0.0;
            for (std::size_t x = 0; x < width; ++x) {
                const double value = drawn->at(x, 10)[0] / 255.0;
                peak = std::max(peak, value <= 0.04045 ? value / 12.92
                                                       : std::pow((value + 0.055) / 1.055, 2.4));
            }
            brightest = std::max(brightest, peak);
            dimmest = std::min(dimmest, peak);
        }
        // A hard one-pixel line's peak halves between two pixels; well under that.
        EXPECT_LT(brightest / dimmest, 1.5) << "at " << ratio;
    }
}

// The grid under the traces, where the page strokes it: the Time step's divisions, or a Beats
// sweep's beats and bars, and each lane's level and zero lines at the Density's level step, over
// the screen's colour, for the type and steps the page's trace view names; None its zero lines
// alone. A Beats sweep with no tempo yet (the host not yet played: FR-9.1) has no beats to show,
// and shows the divisions as the page does.
TEST_F(D3D11TraceRendererTest, DrawsTheGridWhereThePageDoes)
{
    TraceView view = scenes().front().view;
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    view.layout = protocol::ViewLayout::kStacked;
    using protocol::BeatDivision;
    using protocol::GridDensity;
    using protocol::GridType;
    for (const auto& [type, timeStep, levelStep, division] :
         std::vector<std::tuple<GridType, GridDensity, GridDensity, BeatDivision>>{
             {GridType::kGrid, GridDensity::kMedium, GridDensity::kMedium, BeatDivision::kRegular},
             {GridType::kGrid, GridDensity::kCoarse, GridDensity::kFine, BeatDivision::kRegular},
             {GridType::kGrid, GridDensity::kFine, GridDensity::kCoarse, BeatDivision::kRegular},
             // Two bars at Fine in Triplets: thirds of the beat, where Regular draws sixteenths.
             {GridType::kGrid, GridDensity::kFine, GridDensity::kMedium, BeatDivision::kTriplets},
             {GridType::kTicks, GridDensity::kMedium, GridDensity::kMedium, BeatDivision::kRegular},
             {GridType::kNone, GridDensity::kMedium, GridDensity::kMedium,
              BeatDivision::kRegular}}) {
        view.gridType = type;
        view.gridTime = timeStep;
        view.gridLevel = levelStep;
        view.beatDivision = division;
        for (const double ratio : {1.0, 2.0}) {
            for (const auto& [beats, noTempo] :
                 std::vector<std::pair<bool, bool>>{{false, false}, {true, false}, {true, true}}) {
                FrameView frame;
                std::vector<float> values(std::size_t{2} * 10, 0.0f);
                frame.mode = protocol::FrameMode::kMinMax;
                frame.pointCount = 10;
                frame.views = {{.channelView = 0, .values = values},
                               {.channelView = 1, .values = values}};
                if (noTempo) {
                    // As the engine sends it: no cycle fields.
                    frame.flags = static_cast<std::uint8_t>(
                        static_cast<unsigned>(protocol::FrameFlag::kSynced) |
                        static_cast<unsigned>(protocol::FrameFlag::kNoTempo));
                } else if (beats) {
                    frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
                    frame.cycleStart = 4.0f;
                    frame.spanQuarterNotes = 8.0f;
                    frame.barQuarterNotes = 4.0f;
                }
                view.viewColours = {};
                const auto width = static_cast<std::size_t>(300 * ratio);
                const auto height = static_cast<std::size_t>(200 * ratio);
                const auto drawn = draw(width, height, &frame, view, ratio, true);
                ASSERT_TRUE(drawn);
                const bool musicalLines = beats && !noTempo;
                std::vector<VerticalLine> musical =
                    musicalGridLines(4.0, 8.0, 4.0, view.view,
                                     {.time = timeStep,
                                      .division = division,
                                      .widthCss = static_cast<double>(width) / ratio});
                const GridLines lines =
                    gridLines(static_cast<double>(width), static_cast<double>(height), 2, ratio,
                              {.type = type,
                               .level = levelStep,
                               .columns = gridColumns(timeStep),
                               .vertical = musicalLines ? &musical : nullptr});
                ASSERT_EQ(lines.vertical.empty(), type != GridType::kGrid);
                // A line's middle column or row is wholly covered: the line's colour there.
                const std::size_t row = height / 2 + 3;
                for (const GridLines::Vertical& line : lines.vertical) {
                    const auto x = static_cast<std::size_t>(std::floor(line.x));
                    const std::uint8_t* pixel = drawn->at(x, row);
                    EXPECT_EQ(pixel[1], line.strong ? 0 : 255) << line.x << " at " << ratio;
                    EXPECT_EQ(pixel[2], line.strong ? 255 : 0) << line.x << " at " << ratio;
                }
                const std::size_t column = 7;
                for (const GridLines::Horizontal& line : lines.horizontal) {
                    // The bottom lane's lowest level line falls just below the screen, as on the
                    // page.
                    if (line.y >= static_cast<double>(height)) {
                        continue;
                    }
                    // From the top on the page; the picture's rows count from the bottom.
                    const auto y = height - 1 - static_cast<std::size_t>(std::floor(line.y));
                    const std::uint8_t* pixel = drawn->at(column, y);
                    EXPECT_EQ(pixel[1], line.axis ? 0 : 255) << line.y << " at " << ratio;
                    EXPECT_EQ(pixel[2], line.axis ? 255 : 0) << line.y << " at " << ratio;
                }
                // Grid's divisions that None leaves out: the screen there.
                const GridLines full =
                    gridLines(static_cast<double>(width), static_cast<double>(height), 2, ratio,
                              {.columns = gridColumns(timeStep),
                               .vertical = musicalLines ? &musical : nullptr});
                for (const GridLines::Vertical& line : full.vertical) {
                    const double x = line.x;
                    if (std::ranges::any_of(lines.vertical, [&](const GridLines::Vertical& kept) {
                            return std::abs(kept.x - x) < 2.0 * ratio;
                        })) {
                        continue;
                    }
                    const std::uint8_t* pixel =
                        drawn->at(static_cast<std::size_t>(std::floor(x)), row);
                    EXPECT_EQ(pixel[1], 0) << "no line at " << x << " at " << ratio;
                    EXPECT_EQ(pixel[2], 0) << "no line at " << x << " at " << ratio;
                }
                // Between lines, the screen.
                const std::uint8_t* clear = drawn->at(3, height / 2 + 3);
                EXPECT_EQ(clear[1], 0);
                EXPECT_EQ(clear[2], 0);
                EXPECT_EQ(clear[3], 255);
            }
        }
    }
}

// In Beats, right of the playhead, the previous cycle's traces are dimmed and the grid is not: the
// traces keep their coverage, their colour moved kPreviousCycleAlpha of the way from the screen's,
// so they cover the grid and each lane's zero line as live traces do, and where nothing is drawn
// the grid is as bright as left of the playhead, in every grid type. The dimming starts at the
// playhead's exact left edge, the column it starts in dimmed by the share of it the previous cycle
// covers (FR-9.2).
TEST_F(D3D11TraceRendererTest, DimsThePreviousCyclesTracesNotTheGrid)
{
    TraceView view = scenes().front().view;
    // A screen colour of its own, so the traces' move toward it shows.
    const Rgba screen{0.2f, 0.1f, 0.05f, 1.0f};
    view.screen = screen;
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    // The line itself out of the way: what is under it is checked too.
    view.cursor = {0.0f, 0.0f, 0.0f, 0.0f};
    view.layout = protocol::ViewLayout::kStacked;
    view.view = {.start = 0.0, .end = 1.0};
    const Rgba trace{1.0f, 0.5f, 0.25f, 0.8f};
    // A flat trace in each lane, off its zero and level lines; Grid's vertical lines cross it.
    constexpr std::size_t kPoints = 30;
    std::vector<float> values(std::size_t{2} * kPoints, 0.3f);
    const auto frameAt = [&](float playhead) {
        FrameView frame;
        frame.mode = protocol::FrameMode::kMinMax;
        frame.pointCount = kPoints;
        frame.views = {{.channelView = 0, .values = values}, {.channelView = 1, .values = values}};
        frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
        frame.cycleStart = 4.0f;
        frame.spanQuarterNotes = 8.0f;
        frame.barQuarterNotes = 4.0f;
        frame.cursor = playhead;
        return frame;
    };
    for (const protocol::GridType type :
         {protocol::GridType::kNone, protocol::GridType::kTicks, protocol::GridType::kGrid}) {
        view.gridType = type;
        for (const double ratio : {1.0, 1.25, 2.0}) {
            const auto width = static_cast<std::size_t>(300 * ratio);
            const auto height = static_cast<std::size_t>(200 * ratio);
            view.viewColours = {trace, trace, trace, trace};
            const auto drawAt = [&](float playhead, bool withGrid) {
                const FrameView frame = frameAt(playhead);
                return draw(width, height, &frame, view, ratio, withGrid);
            };
            // The traces live (the playhead past the right edge) over the grid, and over the bare
            // screen.
            const auto traced = drawAt(2.0f, true);
            const auto bare = drawAt(2.0f, false);
            ASSERT_TRUE(traced && bare);
            for (const double position : {0.0, 0.5, 0.4137, 1.0}) {
                const auto drawn = drawAt(static_cast<float>(position), true);
                ASSERT_TRUE(drawn);
                const double left = playheadBand(position, static_cast<double>(width), ratio).left;
                std::size_t wrong = 0;
                std::string first;
                for (std::size_t x = 0; x < width; ++x) {
                    // Traces of coverage a and colour c add a·(c − S) over the bare screen; moved
                    // keep of the way from S, they add keep of that, over the grid as over the
                    // screen, so the grid shows only where the traces leave it uncovered.
                    const double covered =
                        position < 1.0
                            ? bandCoverage(static_cast<double>(x),
                                           {.left = left, .right = static_cast<double>(width)})
                            : 0.0;
                    const double keep = 1.0 - (1.0 - protocol::kPreviousCycleAlpha) * covered;
                    for (std::size_t y = 0; y < height; ++y) {
                        for (std::size_t channel = 0; channel < 3; ++channel) {
                            const double added = bare->at(x, y)[channel] - screen[channel] * 255.0;
                            const double expected =
                                traced->at(x, y)[channel] - (1.0 - keep) * added;
                            if (std::abs(expected - drawn->at(x, y)[channel]) > 2.0) {
                                if (wrong++ == 0) {
                                    first = "(" + std::to_string(x) + ", " + std::to_string(y) +
                                            ") expected " + std::to_string(expected) + " drew " +
                                            std::to_string(drawn->at(x, y)[channel]);
                                }
                            }
                        }
                    }
                }
                EXPECT_EQ(wrong, 0U) << "type " << static_cast<int>(type) << " at ratio " << ratio
                                     << ", playhead at " << position << ": first " << first;
            }
        }
    }
}

// While Normal mode waits for a trigger, the last traces are dimmed the same way: their colour
// moved kWaitingAlpha of the way from the screen's, their coverage kept, so they cover the grid
// and each lane's zero line as live traces do rather than letting them show through (#405).
TEST_F(D3D11TraceRendererTest, DimsWaitingTracesWithoutMakingThemSeeThrough)
{
    TraceView view = scenes().front().view;
    const Rgba screen{0.2f, 0.1f, 0.05f, 1.0f};
    view.screen = screen;
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    view.layout = protocol::ViewLayout::kStacked;
    view.gridType = protocol::GridType::kGrid;
    const Rgba trace{1.0f, 0.5f, 0.25f, 0.8f};
    view.viewColours = {trace, trace, trace, trace};
    // A flat trace in each lane, off its zero and level lines; Grid's vertical lines cross it.
    constexpr std::size_t kPoints = 30;
    std::vector<float> values(std::size_t{2} * kPoints, 0.3f);
    FrameView frame;
    frame.mode = protocol::FrameMode::kMinMax;
    frame.pointCount = kPoints;
    frame.views = {{.channelView = 0, .values = values}, {.channelView = 1, .values = values}};
    for (const double ratio : {1.0, 2.0}) {
        const auto width = static_cast<std::size_t>(300 * ratio);
        const auto height = static_cast<std::size_t>(200 * ratio);
        view.dim = false;
        const auto traced = draw(width, height, &frame, view, ratio, true);
        const auto bare = draw(width, height, &frame, view, ratio, false);
        view.dim = true;
        const auto waiting = draw(width, height, &frame, view, ratio, true);
        ASSERT_TRUE(traced && bare && waiting);
        std::size_t wrong = 0;
        std::string first;
        for (std::size_t x = 0; x < width; ++x) {
            for (std::size_t y = 0; y < height; ++y) {
                for (std::size_t channel = 0; channel < 3; ++channel) {
                    // What the live traces add over the bare screen, kWaitingAlpha of it.
                    const double added = bare->at(x, y)[channel] - screen[channel] * 255.0;
                    const double expected =
                        traced->at(x, y)[channel] - (1.0 - protocol::kWaitingAlpha) * added;
                    if (std::abs(expected - waiting->at(x, y)[channel]) > 2.0 && wrong++ == 0) {
                        first = "(" + std::to_string(x) + ", " + std::to_string(y) + ") expected " +
                                std::to_string(expected) + " drew " +
                                std::to_string(waiting->at(x, y)[channel]);
                    }
                }
            }
        }
        EXPECT_EQ(wrong, 0U) << "at ratio " << ratio << ": first " << first;
    }
}

// At every display scale each grid line is crisp, as the page draws it: whole device pixels of its
// colour, as many as its band has inside the screen, and nothing partly covered beside it. A line
// of even width centred mid-pixel would be spread over three pixels, its full colour one pixel
// wide, and look faint (a display at 200 %).
TEST_F(D3D11TraceRendererTest, DrawsEachGridLineCrispAtEveryScale)
{
    TraceView view = scenes().front().view;
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    view.layout = protocol::ViewLayout::kStacked;
    view.emptyFrameLanes = 2;
    for (const protocol::GridType type :
         {protocol::GridType::kNone, protocol::GridType::kTicks, protocol::GridType::kGrid}) {
        view.gridType = type;
        for (const double ratio : {1.0, 1.25, 1.5, 2.0, 2.5}) {
            const auto width = static_cast<std::size_t>(300 * ratio);
            const auto height = static_cast<std::size_t>(200 * ratio);
            const auto drawn = draw(width, height, nullptr, view, ratio, true);
            ASSERT_TRUE(drawn);
            const GridLines lines = gridLines(
                static_cast<double>(width), static_cast<double>(height), 2, ratio,
                {.type = type, .level = view.gridLevel, .columns = gridColumns(view.gridTime)});
            const double lineWidth = lines.lineWidth;
            // The pixels across a line centred at `centre` (from the left or the top), `size`
            // long: none partly covered, and as many of its colour as its band has inside.
            const auto across = [&](double centre, std::size_t size,
                                    const std::function<const std::uint8_t*(std::size_t)>& at,
                                    const std::string& name) {
                const auto from = static_cast<std::size_t>(
                    std::max(0.0, std::floor(centre - lineWidth / 2.0) - 1.0));
                const auto to = static_cast<std::size_t>(
                    std::min(static_cast<double>(size), std::ceil(centre + lineWidth / 2.0) + 1.0));
                std::size_t full = 0;
                for (std::size_t offset = from; offset < to; ++offset) {
                    const std::uint8_t* pixel = at(offset);
                    const int shade = std::max(pixel[1], pixel[2]);
                    EXPECT_TRUE(shade == 0 || shade == 255)
                        << name << " at " << offset << ": " << shade << ", scale " << ratio;
                    full += shade == 255 ? std::size_t{1} : std::size_t{0};
                }
                const double inside =
                    std::max(0.0, std::min(static_cast<double>(size), centre + lineWidth / 2.0) -
                                      std::max(0.0, centre - lineWidth / 2.0));
                EXPECT_EQ(full, static_cast<std::size_t>(std::lround(inside)))
                    << name << ", scale " << ratio;
            };
            const std::size_t row = height / 2 + 3;
            for (const GridLines::Vertical& line : lines.vertical) {
                across(
                    line.x, width, [&](std::size_t x) { return drawn->at(x, row); },
                    "column at " + std::to_string(line.x));
            }
            for (const GridLines::Horizontal& line : lines.horizontal) {
                // From the top on the page; the picture's rows count from the bottom.
                across(
                    line.y, height, [&](std::size_t y) { return drawn->at(3, height - 1 - y); },
                    "row at " + std::to_string(line.y));
            }
        }
    }
}

// Beats' Fine step guards its finer lines in CSS pixels, as the page measures its screen: at
// ratio 2, two bars on a screen 200 CSS pixels wide put sixteenths 6.25 CSS pixels apart (12.5
// device pixels), closer than the guard, so the editor draws Medium's beats with strong bars, as
// the page does there; guarding on device pixels would draw the sixteenths.
TEST_F(D3D11TraceRendererTest, GuardsBeatsFineStepInCssPixels)
{
    TraceView view = scenes().front().view;
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    view.layout = protocol::ViewLayout::kStacked;
    view.gridTime = protocol::GridDensity::kFine;
    view.viewColours = {};
    constexpr double kRatio = 2.0;
    constexpr double kWidthCss = 200.0;
    const auto width = static_cast<std::size_t>(kWidthCss * kRatio);
    const auto height = static_cast<std::size_t>(150 * kRatio);
    const double sixteenthCss = 0.25 / 8.0 * kWidthCss;
    ASSERT_LT(sixteenthCss, protocol::kGridFineBeatLineGap);
    ASSERT_GE(sixteenthCss * kRatio, protocol::kGridFineBeatLineGap);

    FrameView frame;
    std::vector<float> values(std::size_t{2} * 10, 0.0f);
    frame.mode = protocol::FrameMode::kMinMax;
    frame.pointCount = 10;
    frame.views = {{.channelView = 0, .values = values}, {.channelView = 1, .values = values}};
    frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
    frame.cycleStart = 4.0f;
    frame.spanQuarterNotes = 8.0f;
    frame.barQuarterNotes = 4.0f;
    const auto drawn = draw(width, height, &frame, view, kRatio, true);
    ASSERT_TRUE(drawn);
    const std::vector<VerticalLine> musical =
        musicalGridLines(4.0, 8.0, 4.0, view.view, {.time = view.gridTime, .widthCss = kWidthCss});
    // Medium's beats: seven inside two bars, the bar line between them strong.
    ASSERT_EQ(musical.size(), 7U);
    const GridLines lines = gridLines(static_cast<double>(width), static_cast<double>(height), 2,
                                      kRatio, {.vertical = &musical});
    const std::size_t row = height / 2 + 3;
    for (const GridLines::Vertical& line : lines.vertical) {
        const std::uint8_t* pixel = drawn->at(static_cast<std::size_t>(std::floor(line.x)), row);
        EXPECT_EQ(pixel[1], line.strong ? 0 : 255) << line.x;
        EXPECT_EQ(pixel[2], line.strong ? 255 : 0) << line.x;
    }
    // Where a sixteenth would be, between two beats, the screen.
    const auto sixteenth = static_cast<std::size_t>(std::floor(static_cast<double>(width) / 32.0));
    EXPECT_EQ(drawn->at(sixteenth, row)[1], 0);
    EXPECT_EQ(drawn->at(sixteenth, row)[2], 0);
}

// The grid's lanes are the page's: the frame's lanes, else its views (a mono track's one view,
// whatever was asked for), and for a frame with neither (No tempo, which lasts until the host
// plays) or before any frame, the lanes the page lays out from the views shown. Each case's page
// count differs from the frame's own, so taking the wrong one draws level lines the page's labels
// do not match. A Compare frame's lane is never overlaid on the tracks: overlaid, the screen has
// two lanes.
TEST_F(D3D11TraceRendererTest, LaysTheGridOutInThePagesLanes)
{
    struct Case
    {
        const char* name;
        std::size_t views;
        std::size_t lanes;
        bool noFrame;
        bool compared;
        protocol::ViewLayout layout;
        std::size_t emptyFrameLanes;
        std::size_t expected;
    };
    constexpr auto kStacked = protocol::ViewLayout::kStacked;
    const std::vector<Case> cases = {
        {.name = "No tempo, stacked",
         .views = 0,
         .lanes = 0,
         .noFrame = false,
         .compared = false,
         .layout = kStacked,
         .emptyFrameLanes = 3,
         .expected = 3},
        {.name = "before any frame, stacked",
         .views = 0,
         .lanes = 0,
         .noFrame = true,
         .compared = false,
         .layout = kStacked,
         .emptyFrameLanes = 2,
         .expected = 2},
        {.name = "No tempo, overlaid",
         .views = 0,
         .lanes = 0,
         .noFrame = false,
         .compared = false,
         .layout = protocol::ViewLayout::kOverlaid,
         .emptyFrameLanes = 1,
         .expected = 1},
        {.name = "three lanes, overlaid",
         .views = 0,
         .lanes = 3,
         .noFrame = false,
         .compared = false,
         .layout = protocol::ViewLayout::kOverlaid,
         .emptyFrameLanes = 3,
         .expected = 1},
        {.name = "a mono track's one view",
         .views = 1,
         .lanes = 0,
         .noFrame = false,
         .compared = false,
         .layout = kStacked,
         .emptyFrameLanes = 2,
         .expected = 1},
        {.name = "two views",
         .views = 2,
         .lanes = 0,
         .noFrame = false,
         .compared = false,
         .layout = kStacked,
         .emptyFrameLanes = 4,
         .expected = 2},
        {.name = "three lanes",
         .views = 0,
         .lanes = 3,
         .noFrame = false,
         .compared = false,
         .layout = kStacked,
         .emptyFrameLanes = 1,
         .expected = 3},
        // A Compare frame: overlaid, the tracks share the upper half and Compare's lane has the
        // lower half (FR-15.1); stacked, a lane each, as any frame's lanes.
        {.name = "a Compare frame, overlaid",
         .views = 0,
         .lanes = 4,
         .noFrame = false,
         .compared = true,
         .layout = protocol::ViewLayout::kOverlaid,
         .emptyFrameLanes = 1,
         .expected = 2},
        {.name = "a Compare frame, stacked",
         .views = 0,
         .lanes = 4,
         .noFrame = false,
         .compared = true,
         .layout = kStacked,
         .emptyFrameLanes = 1,
         .expected = 4},
    };
    TraceView view = scenes().front().view;
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    // The traces themselves invisible: the grid alone.
    view.viewColours = {};
    view.laneSets = {};
    view.fallbackColours = {{0.0f, 0.0f, 0.0f, 0.0f}};
    const std::vector<float> values(std::size_t{2} * 10, 0.0f);
    for (const Case& each : cases) {
        FrameView frame;
        frame.mode = protocol::FrameMode::kMinMax;
        frame.pointCount = 10;
        if (each.views == 0 && each.lanes == 0) {
            frame.flags =
                static_cast<std::uint8_t>(static_cast<unsigned>(protocol::FrameFlag::kSynced) |
                                          static_cast<unsigned>(protocol::FrameFlag::kNoTempo));
        }
        for (std::size_t index = 0; index < each.views; ++index) {
            frame.views.push_back({.channelView = static_cast<int>(index), .values = values});
        }
        for (std::size_t index = 0; index < each.lanes; ++index) {
            frame.lanes.emplace_back(values);
        }
        if (each.compared) {
            frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kCompared);
        }
        view.layout = each.layout;
        view.emptyFrameLanes = each.emptyFrameLanes;
        constexpr std::size_t kWidth = 300;
        constexpr std::size_t kHeight = 240;
        const auto drawn = draw(kWidth, kHeight, each.noFrame ? nullptr : &frame, view, 1.0, true);
        ASSERT_TRUE(drawn) << each.name;
        const GridLines lines = gridLines(static_cast<double>(kWidth), static_cast<double>(kHeight),
                                          each.expected, 1.0, {});
        const std::size_t column = 7;
        for (const GridLines::Horizontal& line : lines.horizontal) {
            if (line.y >= static_cast<double>(kHeight)) {
                continue;
            }
            const auto y = kHeight - 1 - static_cast<std::size_t>(std::floor(line.y));
            const std::uint8_t* pixel = drawn->at(column, y);
            EXPECT_EQ(pixel[1], line.axis ? 0 : 255) << each.name << ", line at " << line.y;
            EXPECT_EQ(pixel[2], line.axis ? 255 : 0) << each.name << ", line at " << line.y;
        }
    }
}

// Direct3D refusing the memory for the coverage targets is reported, so the editor can say so
// (nativeGraphicsLost), and nothing is drawn; once it grants it again, drawing resumes.
TEST_F(D3D11TraceRendererTest, ReportsRefusedCoverageTargets)
{
    const std::vector<Scene>& all = scenes();
    renderer->refuseCoverageTargetsForTesting(true);
    EXPECT_FALSE(draw(all.front()));
    renderer->refuseCoverageTargetsForTesting(false);
    const auto drawn = draw(all.front());
    ASSERT_TRUE(drawn);
    expectSamePicture(all.front(), *drawn, levels());
}

// A difference's filled lane is drawn to a target of its own, made when one is first shown.
// Direct3D refusing the memory for it then, with the traces' targets already there, is reported
// like theirs, and nothing is drawn; once it grants it, the difference is drawn as the page draws
// it.
TEST_F(D3D11TraceRendererTest, ReportsARefusedTargetForADifferencesFilledLane)
{
    const std::vector<Scene>& all = scenes();
    const auto shows = [](protocol::CompareLane lane) {
        return [lane](const Scene& scene) {
            const FrameView frame = scene.frame();
            return frame.compared() && frame.compareLane == lane && !scene.barcode;
        };
    };
    const auto difference = std::ranges::find_if(all, shows(protocol::CompareLane::kDifference));
    ASSERT_NE(difference, all.end()) << "no scene shows a difference";
    // A sum at the same size first: the traces' own targets are made, and stay.
    const auto sum = std::ranges::find_if(all, [&](const Scene& scene) {
        return shows(protocol::CompareLane::kSum)(scene) && scene.width == difference->width &&
               scene.height == difference->height;
    });
    ASSERT_NE(sum, all.end()) << "no sum scene of the difference's size";
    ASSERT_TRUE(draw(*sum));
    renderer->refuseCoverageTargetsForTesting(true);
    EXPECT_TRUE(draw(*sum)) << "the traces' targets were made again";
    EXPECT_FALSE(draw(*difference));
    renderer->refuseCoverageTargetsForTesting(false);
    const auto drawn = draw(*difference);
    ASSERT_TRUE(drawn);
    expectSamePicture(*difference, *drawn, levels());
}

// A frame of `count` traces, as Multi's lanes or Single's views, each a ramp across the screen at a
// height of its own, so every coverage target the frame uses holds some of its picture. It owns the
// values the frame's spans point into.
struct TracesFrame
{
    std::vector<std::vector<float>> values;
    FrameView frame;
};

TracesFrame tracesFrame(std::size_t count, bool views = false)
{
    constexpr std::uint32_t kPoints = 40;
    TracesFrame out;
    out.frame.mode = protocol::FrameMode::kMinMax;
    out.frame.pointCount = kPoints;
    out.values.reserve(count);
    for (std::size_t trace = 0; trace < count; ++trace) {
        std::vector<float>& values = out.values.emplace_back();
        for (std::uint32_t point = 0; point < kPoints; ++point) {
            const float value = -0.9f +
                                1.6f * static_cast<float>(point) / static_cast<float>(kPoints - 1) +
                                0.012f * static_cast<float>(trace);
            values.insert(values.end(), {value, value});
        }
        if (views) {
            out.frame.views.push_back({.channelView = static_cast<int>(trace), .values = values});
        } else {
            out.frame.lanes.emplace_back(values);
        }
    }
    return out;
}

// A trace view that draws every view and lane in a colour that shows on its screen.
TraceView visibleTraces()
{
    TraceView view;
    view.viewColours.fill({1.0f, 1.0f, 1.0f, 1.0f});
    view.fallbackColours = {
        {1.0f, 0.4f, 0.2f, 1.0f}, {0.2f, 0.8f, 1.0f, 1.0f}, {0.6f, 1.0f, 0.3f, 1.0f}};
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    return view;
}

// The traces a window shows first and the traces it shows next, at one size.
struct Growth
{
    std::size_t first = 0;
    bool firstAsViews = false;
    std::size_t then = 0;
};

// Every pair of the lane counts either side of each step in the targets needed (the first and the
// last trace of each target), and Single's views before each of them.
std::vector<Growth> growths()
{
    std::vector<std::size_t> counts;
    for (std::size_t count = 1; count <= protocol::kMaxLanes; ++count) {
        if (count == 1 || count == protocol::kMaxLanes ||
            coverageTargets(count) != coverageTargets(count - 1) ||
            coverageTargets(count) != coverageTargets(count + 1)) {
            counts.push_back(count);
        }
    }
    std::vector<Growth> out;
    for (const std::size_t then : counts) {
        out.push_back({.first = protocol::kChannelViewCount, .firstAsViews = true, .then = then});
        for (const std::size_t first : counts) {
            out.push_back({.first = first, .firstAsViews = false, .then = then});
        }
    }
    return out;
}

std::string growthName(const ::testing::TestParamInfo<Growth>& info)
{
    return std::to_string(info.param.first) + (info.param.firstAsViews ? "Views" : "Lanes") +
           "Then" + std::to_string(info.param.then) + "Lanes";
}

class D3D11TraceRendererGrowth : public D3D11TraceRendererTest,
                                 public ::testing::WithParamInterface<Growth>
{
protected:
    static constexpr std::size_t kWidth = 240;
    static constexpr std::size_t kHeight = 120;
};

// A window holds the coverage targets its traces have needed, not all four: Direct3D is asked for
// another only when a frame has more traces than the targets made so far hold (Single's views and
// up to four lanes fit the first). So with the memory refused from the second frame on, that frame
// is drawn exactly when it needs no more targets than the first did. And a frame drawn after one
// with fewer or more traces is the picture a renderer made for it draws.
TEST_P(D3D11TraceRendererGrowth, AsksForACoverageTargetOnlyWhenAFramesTracesNeedIt)
{
    const Growth& growth = GetParam();
    const TracesFrame first = tracesFrame(growth.first, growth.firstAsViews);
    const TracesFrame then = tracesFrame(growth.then);
    const TraceView view = visibleTraces();
    ASSERT_TRUE(draw(kWidth, kHeight, &first.frame, view, 1.0));
    renderer->refuseCoverageTargetsForTesting(true);
    const bool grows = coverageTargets(growth.then) > coverageTargets(growth.first);
    EXPECT_EQ(draw(kWidth, kHeight, &then.frame, view, 1.0).has_value(), !grows);
    renderer->refuseCoverageTargetsForTesting(false);

    // Granted: the targets a renderer has after the first frame, grown for the next or more than
    // it reads.
    renderer = D3D11TraceRenderer::create(device.Get());
    ASSERT_NE(renderer, nullptr);
    ASSERT_TRUE(draw(kWidth, kHeight, &first.frame, view, 1.0));
    const auto drawn = draw(kWidth, kHeight, &then.frame, view, 1.0);
    ASSERT_TRUE(drawn);
    const auto expected = drawWithNewRenderer(kWidth, kHeight, then.frame, view);
    ASSERT_TRUE(expected);
    EXPECT_EQ(drawn->pixels, expected->pixels);
}

INSTANTIATE_TEST_SUITE_P(Traces, D3D11TraceRendererGrowth, ::testing::ValuesIn(growths()),
                         growthName);

// A window resized keeps only the targets the frame it then shows needs: after every lane at one
// size and a single lane at another, Direct3D refusing more memory refuses every lane at the new
// size. Granted, the lanes are drawn there as a renderer made at that size draws them.
TEST_F(D3D11TraceRendererTest, KeepsOnlyTheCoverageTargetsAFrameNeedsWhenTheSizeChanges)
{
    const TracesFrame every = tracesFrame(protocol::kMaxLanes);
    const TracesFrame one = tracesFrame(1);
    const TraceView view = visibleTraces();
    constexpr std::size_t kWidth = 300;
    constexpr std::size_t kHeight = 160;
    ASSERT_TRUE(draw(240, 120, &every.frame, view, 1.0));
    ASSERT_TRUE(draw(kWidth, kHeight, &one.frame, view, 1.0));
    renderer->refuseCoverageTargetsForTesting(true);
    EXPECT_FALSE(draw(kWidth, kHeight, &every.frame, view, 1.0));
    renderer->refuseCoverageTargetsForTesting(false);

    renderer = D3D11TraceRenderer::create(device.Get());
    ASSERT_NE(renderer, nullptr);
    ASSERT_TRUE(draw(240, 120, &every.frame, view, 1.0));
    ASSERT_TRUE(draw(kWidth, kHeight, &one.frame, view, 1.0));
    const auto drawn = draw(kWidth, kHeight, &every.frame, view, 1.0);
    ASSERT_TRUE(drawn);
    const auto expected = drawWithNewRenderer(kWidth, kHeight, every.frame, view);
    ASSERT_TRUE(expected);
    EXPECT_EQ(drawn->pixels, expected->pixels);
}

// The frame barcode is drawn on every picture the switch is on for, whatever the renderer takes
// from the frame: before any frame, the grid alone, and each fixture scene's frame (playhead or
// none, lanes or views, Compare, nothing to draw). Each strip reads back as the values drawn.
TEST_F(D3D11TraceRendererTest, DrawsTheFrameBarcodeOnEveryPicture)
{
    const auto expectStrip = [](const Picture& picture, double ratio, const BarcodeValues& values,
                                const std::string& name) {
        const BarcodeStrip strip = barcodeStrip(static_cast<double>(picture.width),
                                                static_cast<double>(picture.height), ratio);
        const std::array rows{barcodeRow(values.picture), barcodeRow(values.drawnFor)};
        for (std::size_t row = 0; row < rows.size(); ++row) {
            for (std::size_t cell = 0; cell < kBarcodeRowCells; ++cell) {
                const auto x = static_cast<std::size_t>(
                    strip.left + (static_cast<double>(cell) + 0.5) * strip.cell);
                const auto fromTop = static_cast<std::size_t>(
                    strip.top + (static_cast<double>(row) + 0.5) * strip.cell);
                const std::uint8_t* pixel = picture.at(x, picture.height - 1 - fromTop);
                EXPECT_EQ(pixel[0], rows[row][cell] ? 255 : 0)
                    << name << ", row " << row << ", cell " << cell;
                EXPECT_EQ(pixel[3], 255) << name;
            }
        }
    };
    const std::vector<Scene>& all = scenes();
    BarcodeValues values{.picture = 41, .drawnFor = 60123};
    for (const double ratio : {1.0, 2.0}) {
        const auto width = static_cast<std::size_t>(400 * ratio);
        const auto height = static_cast<std::size_t>(200 * ratio);
        const auto bare = draw(width, height, nullptr, all.front().view, ratio, true, &values);
        ASSERT_TRUE(bare);
        expectStrip(*bare, ratio, values, "no frame");
    }
    for (const Scene& scene : all) {
        ++values.picture;
        const FrameView frame = scene.frame();
        const auto drawn =
            draw(scene.width, scene.height, &frame, scene.view, scene.ratio, false, &values);
        ASSERT_TRUE(drawn) << scene.name;
        expectStrip(*drawn, scene.ratio, values, scene.name);
    }
}

// Direct3D refusing the memory for a frame's buffers is reported as well, and costs the renderer
// nothing: refused as often as it may be, the next frame it is granted for is drawn. The buffers
// are made for a window's first frame and again for a frame that needs larger ones, so while the
// memory is refused a frame that fits the buffers there is still drawn, and one with more traces
// than they hold is not.
TEST_F(D3D11TraceRendererTest, ReportsRefusedFrameBuffers)
{
    const std::vector<Scene>& all = scenes();
    // Nothing drawn yet: the refusal lands on the first frame's buffers, every time.
    renderer->refuseFrameBuffersForTesting(true);
    for (int attempt = 0; attempt < 8; ++attempt) {
        EXPECT_FALSE(draw(all.front())) << "attempt " << attempt;
    }
    renderer->refuseFrameBuffersForTesting(false);
    const auto drawn = draw(all.front());
    ASSERT_TRUE(drawn);
    expectSamePicture(all.front(), *drawn, levels());

    const TracesFrame one = tracesFrame(1);
    const TracesFrame every = tracesFrame(protocol::kMaxLanes);
    const TraceView view = visibleTraces();
    constexpr std::size_t kWidth = 240;
    constexpr std::size_t kHeight = 120;
    renderer = D3D11TraceRenderer::create(device.Get());
    ASSERT_NE(renderer, nullptr);
    ASSERT_TRUE(draw(kWidth, kHeight, &one.frame, view, 1.0));
    renderer->refuseFrameBuffersForTesting(true);
    EXPECT_TRUE(draw(kWidth, kHeight, &one.frame, view, 1.0)) << "the buffers were made again";
    EXPECT_FALSE(draw(kWidth, kHeight, &every.frame, view, 1.0));
    renderer->refuseFrameBuffersForTesting(false);
    const auto grown = draw(kWidth, kHeight, &every.frame, view, 1.0);
    ASSERT_TRUE(grown);
    const auto expected = drawWithNewRenderer(kWidth, kHeight, every.frame, view);
    ASSERT_TRUE(expected);
    EXPECT_EQ(grown->pixels, expected->pixels);
}

// The renderer keeps the traces between frames and draws again only what changed (AD-30), as the
// Metal renderer does: what follows is MetalTraceRendererTests.mm's sequences, drawn by Direct3D.
class D3D11TraceRendererSequence : public D3D11TraceRendererTest
{
protected:
    // A renderer that has kept nothing: one made now.
    void forget()
    {
        renderer = D3D11TraceRenderer::create(device.Get());
        ASSERT_NE(renderer, nullptr);
    }

    // The picture drawn from scratch: by a renderer made for it, which has kept nothing.
    std::optional<Picture> drawFromScratch(std::size_t width, std::size_t height,
                                           const FrameView& frame, const TraceView& view,
                                           double ratio, const BarcodeValues* barcode = nullptr,
                                           bool grid = false)
    {
        std::unique_ptr<D3D11TraceRenderer> kept = D3D11TraceRenderer::create(device.Get());
        std::swap(renderer, kept);
        auto drawn = draw(width, height, &frame, view, ratio, grid, barcode);
        std::swap(renderer, kept);
        return drawn;
    }

    enum class Drawn : std::uint8_t
    {
        kWhole,
        kInParts,
        kEither
    };

    // Draws the frame with the renderer that drew the frames before it and from scratch, and
    // expects one picture, and the traces drawn as `how` says.
    void step(const Scene& scene, const std::vector<std::byte>& bytes, const TraceView& view,
              Drawn how, const std::string& what, std::size_t width = 0, std::size_t height = 0,
              const BarcodeValues* barcode = nullptr, bool grid = false)
    {
        SCOPED_TRACE(scene.name + ": " + what);
        width = width == 0 ? scene.width : width;
        height = height == 0 ? scene.height : height;
        const auto frame = FrameView::read(bytes);
        ASSERT_TRUE(frame);
        const D3D11TraceRenderer::Work before = renderer->work();
        const auto kept = draw(width, height, &*frame, view, scene.ratio, grid, barcode);
        const D3D11TraceRenderer::Work after = renderer->work();
        const auto fresh = drawFromScratch(width, height, *frame, view, scene.ratio, barcode, grid);
        ASSERT_TRUE(kept);
        ASSERT_TRUE(fresh);
        expectEqual(*kept, *fresh, apart);
        if (how == Drawn::kWhole) {
            EXPECT_EQ(after.whole, before.whole + 1) << "drawn in parts";
        } else if (how == Drawn::kInParts) {
            EXPECT_EQ(after.parts, before.parts + 1) << "drawn whole";
        }
    }

    // The two pictures are one, to within `allowed` levels a channel.
    static void expectEqual(const Picture& kept, const Picture& fresh, int allowed = 0)
    {
        ASSERT_EQ(kept.pixels.size(), fresh.pixels.size());
        std::size_t different = 0;
        int furthest = 0;
        std::string first;
        for (std::size_t y = 0; y < kept.height; ++y) {
            for (std::size_t x = 0; x < kept.width; ++x) {
                int most = 0;
                for (std::size_t channel = 0; channel < 4; ++channel) {
                    most = std::max(most, std::abs(static_cast<int>(kept.at(x, y)[channel]) -
                                                   static_cast<int>(fresh.at(x, y)[channel])));
                }
                if (most > allowed) {
                    if (different == 0) {
                        first = "(" + std::to_string(x) + ", " + std::to_string(y) + ")";
                    }
                    ++different;
                    furthest = std::max(furthest, most);
                }
            }
        }
        EXPECT_EQ(different, 0U) << "pixels differ from the picture drawn from scratch, by up to "
                                 << furthest << " levels, the first at " << first;
    }

    // Whether the frame's traces have points enough for a few of them to be a part of the picture.
    static bool hasTraces(const FrameView& frame)
    {
        return frame.pointCount > 0 && (!frame.views.empty() || !frame.lanes.empty());
    }

    // How far a channel of a step's picture may be from the one drawn from scratch: none, but for
    // traces that were moved (see the roll's test).
    int apart = 0;
};

// A sweep: the newest audio alters a few columns behind a playhead that moves on, frame after
// frame. A user sees the new stretch join the kept traces with no seam and no old trace left
// under it, in every mode, layout and shape.
TEST_F(D3D11TraceRendererSequence, DrawsASweepsNewColumnsOverTheTracesItKept)
{
    for (const Scene& scene : scenes()) {
        const FrameView first = scene.frame();
        if (!hasTraces(first)) {
            continue;
        }
        const std::size_t count = first.pointCount;
        const bool playhead = first.has(protocol::FrameFlag::kSynced) && first.cursor >= 0.0;
        std::vector<std::byte> bytes = scene.bytes;
        forget(); // Nothing kept from the scene before.
        step(scene, bytes, scene.view, Drawn::kWhole, "the first frame");
        const std::size_t stride = std::max<std::size_t>(1, count / 9);
        const std::size_t length = std::max<std::size_t>(1, count / 16);
        for (std::size_t frame = 0; frame < 6; ++frame) {
            const std::size_t from = std::min(count - 1, frame * stride);
            const std::size_t to = std::min(count, from + length);
            bytes = pointsAltered(bytes, from, to);
            if (playhead) {
                bytes = playheadAt(bytes, static_cast<double>(to) / static_cast<double>(count));
            }
            step(scene, bytes, scene.view, count >= 64 ? Drawn::kInParts : Drawn::kEither,
                 "points " + std::to_string(from) + " to " + std::to_string(to));
        }
        // Traces whose newest audio is at different columns: the first's early, the last's late,
        // and the other way round.
        const std::size_t last = blockCount(first) - 1;
        for (const std::size_t early : {std::size_t{0}, last}) {
            bytes = pointsAlteredIn(pointsAlteredIn(bytes, early, count / 4, count / 4 + 1),
                                    last - early, 3 * count / 4, 3 * count / 4 + 1);
            step(scene, bytes, scene.view, Drawn::kEither,
                 "points apart in the first and the last trace");
        }
        // The last points, and a point where there was none before.
        bytes = pointsAltered(bytes, count - 1, count);
        step(scene, bytes, scene.view, Drawn::kEither, "the last point");
        // The playhead alone, and gone.
        if (playhead) {
            step(scene, playheadAt(bytes, 0.37), scene.view, Drawn::kInParts,
                 "the playhead moved back");
            step(scene, playheadAt(bytes, -1.0), scene.view, Drawn::kInParts, "the playhead gone");
        }
        // A new cycle: every point new.
        step(scene, pointsAltered(bytes, 0, count), scene.view, Drawn::kEither, "every point");
    }
}

// A missing point beside the stretch drawn again: its neighbours draw their own ends, which the
// part has to hold.
TEST_F(D3D11TraceRendererSequence, DrawsAPointThatGoesMissingAndComesBack)
{
    for (const Scene& scene : scenes()) {
        const FrameView first = scene.frame();
        if (!hasTraces(first) || first.pointCount < 64) {
            continue;
        }
        const std::size_t count = first.pointCount;
        std::vector<std::byte> bytes = scene.bytes;
        forget(); // Nothing kept from the scene before.
        step(scene, bytes, scene.view, Drawn::kWhole, "the first frame");
        const float none = std::numeric_limits<float>::quiet_NaN();
        for (const std::size_t point : {count / 2, count / 2 + 1, count / 4}) {
            const std::vector<std::byte> before = bytes;
            for (std::size_t block = 0; block < blockCount(first); ++block) {
                for (std::size_t within = 0; within < valuesPerPoint(first); ++within) {
                    setValue(bytes, first, block, point, within, none);
                }
            }
            step(scene, bytes, scene.view, Drawn::kInParts,
                 "point " + std::to_string(point) + " missing");
            if (point == count / 4) {
                bytes = before;
                step(scene, bytes, scene.view, Drawn::kInParts, "the point back");
            }
        }
    }
}

// A setting, a colour, the highlight or the size changed between two frames: where the kept traces
// were drawn the old way none of them may stay, and whatever changed the picture is the one drawn
// from scratch.
TEST_F(D3D11TraceRendererSequence, DrawsEveryTraceAfreshWhenHowTheyAreDrawnChanges)
{
    const std::vector<ViewChange> changes = viewChanges();
    std::size_t next = 0;
    for (const Scene& scene : scenes()) {
        const FrameView first = scene.frame();
        if (!hasTraces(first)) {
            continue;
        }
        forget(); // Nothing kept from the scene before.
        step(scene, scene.bytes, scene.view, Drawn::kWhole, "the first frame");
        // Three of the changes for each scene, each change in turn over the scenes.
        TraceView view = scene.view;
        for (std::size_t each = 0; each < 3; ++each) {
            const ViewChange& change = changes[next++ % changes.size()];
            change.alter(view);
            step(scene, scene.bytes, view, Drawn::kEither, "the trace view's " + change.name);
        }
        step(scene, scene.bytes, scene.view, Drawn::kEither, "the trace view as it was");
        step(scene, scene.bytes, scene.view, Drawn::kInParts, "the same frame again");
        step(scene, scene.bytes, scene.view, Drawn::kWhole, "a wider picture", scene.width + 8,
             scene.height);
        step(scene, scene.bytes, scene.view, Drawn::kWhole, "the size as it was");
        const BarcodeValues barcode{.picture = 5, .drawnFor = 9};
        step(scene, scene.bytes, scene.view, Drawn::kInParts, "the frame barcode on", 0, 0,
             &barcode);
    }
}

// One renderer, scene after scene: other lanes, other views, a difference's lane coming and
// going, each over what the scene before left in the layer.
TEST_F(D3D11TraceRendererSequence, DrawsEachSceneOverTheOneBefore)
{
    for (std::size_t pass = 0; pass < 2; ++pass) {
        for (const Scene& scene : scenes()) {
            if (!hasTraces(scene.frame())) {
                continue;
            }
            step(scene, scene.bytes, scene.view, Drawn::kEither, "after another scene");
        }
    }
}

// Every field of the frame's header altered in turn (PictureSequences.h names each as one the
// traces are drawn from or not): the picture is the one drawn from scratch either way, so a field
// wrongly taken for one the traces ignore shows here as traces left as they were.
TEST_F(D3D11TraceRendererSequence, DrawsTheSamePictureWhicheverHeaderFieldChanged)
{
    // A third of the scenes for each field, in turn, so that every scene meets fields of both
    // kinds (PictureChangeTests asks every field of every scene what is drawn again).
    const std::vector<Scene>& all = scenes();
    std::size_t fieldIndex = 0;
    for (const protocol::FrameHeader::Field& field : protocol::FrameHeader::kFields) {
        ++fieldIndex;
        for (std::size_t index = fieldIndex % 3; index < all.size(); index += 3) {
            const Scene& scene = all[index];
            if (!hasTraces(scene.frame())) {
                continue;
            }
            // The playhead moved far enough to be seen moved.
            const auto bytes = field.name == "cursor" ? std::optional(playheadAt(scene.bytes, 0.61))
                                                      : fieldAltered(scene.bytes, field);
            if (!bytes) {
                continue;
            }
            step(scene, scene.bytes, scene.view, Drawn::kEither,
                 "before " + std::string(field.name));
            step(scene, *bytes, scene.view, Drawn::kEither, std::string(field.name) + " altered");
        }
    }
}

// The scenes a roll can be drawn in: columns, one a pixel, the frame's range the trace view's; each
// as a free-running frame on its grid of columns.
std::vector<Scene> scenesThatRoll()
{
    std::vector<Scene> out;
    for (Scene scene : scenes()) {
        const FrameView frame = scene.frame();
        if (frame.mode == protocol::FrameMode::kMinMax && frame.pointCount == scene.width &&
            frame.pointCount >= 64 && (!frame.views.empty() || !frame.lanes.empty()) &&
            frame.viewStart == scene.view.view.start && frame.viewEnd == scene.view.view.end) {
            scene.bytes = onGrid(scene.bytes, 5000.0);
            out.push_back(std::move(scene));
        }
    }
    return out;
}

// In Free the traces move left as audio arrives. A user sees the traces the renderer kept move by
// the columns that came in and the new columns join them at the right, with the grid standing
// still under them, Compare's shading following the audio, and no seam at either edge.
TEST_F(D3D11TraceRendererSequence, RollsTheTracesItKeptAndDrawsTheNewColumns)
{
    const std::vector<Scene> rolling = scenesThatRoll();
    ASSERT_FALSE(rolling.empty());
    // Traces that were moved are within a level of the same traces drawn where they now are: the
    // shaders place a point in 32-bit floats, so the same audio drawn as point 12 and then as
    // point 0 lands a few ten-thousandths of a pixel apart, which can take an edge pixel's
    // coverage across a rounding step (AD-30). Two levels on graphics hardware, as for the page's
    // pictures (an Intel one put one pixel of one scene's rolls two levels off).
    apart = levels();
    for (const Scene& scene : rolling) {
        const std::size_t count = scene.frame().pointCount;
        for (const bool grid : {false, true}) {
            const std::string with = grid ? ", the grid drawn" : "";
            std::vector<std::byte> bytes = scene.bytes;
            forget(); // Nothing kept from the scene before.
            step(scene, bytes, scene.view, Drawn::kWhole, "the first frame" + with, 0, 0, nullptr,
                 grid);
            for (const std::size_t shift :
                 {std::size_t{1}, std::size_t{12}, std::size_t{3}, std::size_t{12}, count / 6}) {
                bytes = rolledOn(bytes, shift);
                const std::uint64_t rolls = renderer->work().rolls;
                step(scene, bytes, scene.view, Drawn::kInParts,
                     "a roll by " + std::to_string(shift) + with, 0, 0, nullptr, grid);
                EXPECT_EQ(renderer->work().rolls, rolls + 1) << scene.name;
            }
            // A lane changing in the middle while the picture rolls.
            bytes = pointsAltered(rolledOn(bytes, 7), count / 2, count / 2 + 2);
            step(scene, bytes, scene.view, Drawn::kInParts, "a roll and a change" + with, 0, 0,
                 nullptr, grid);
            // No new column yet: nothing moves.
            const std::uint64_t rolls = renderer->work().rolls;
            step(scene, bytes, scene.view, Drawn::kInParts, "the same column" + with, 0, 0, nullptr,
                 grid);
            EXPECT_EQ(renderer->work().rolls, rolls) << scene.name;
            // Off the grid (a view frozen, or another time base) and back on it: drawn afresh.
            step(scene, onGrid(bytes, std::numeric_limits<double>::quiet_NaN()), scene.view,
                 Drawn::kWhole, "off the grid" + with, 0, 0, nullptr, grid);
            step(scene, bytes, scene.view, Drawn::kWhole, "back on the grid" + with, 0, 0, nullptr,
                 grid);
            // Twice as wide, each column two pixels: the traces move by the columns' width.
            step(scene, bytes, scene.view, Drawn::kWhole, "twice as wide" + with, scene.width * 2,
                 scene.height, nullptr, grid);
            bytes = rolledOn(bytes, 5);
            const std::uint64_t wideRolls = renderer->work().rolls;
            step(scene, bytes, scene.view, Drawn::kInParts, "a roll at twice the width" + with,
                 scene.width * 2, scene.height, nullptr, grid);
            EXPECT_EQ(renderer->work().rolls, wideRolls + 1) << scene.name;
        }
    }
}

// A roll's first frame needs a second layer. Direct3D refusing its memory then is reported like
// any refused target, and nothing kept is lost: once granted, the next frame rolls.
TEST_F(D3D11TraceRendererSequence, ReportsARefusedSecondLayerAtTheFirstRoll)
{
    const std::vector<Scene> rolling = scenesThatRoll();
    ASSERT_FALSE(rolling.empty());
    const Scene& scene = rolling.front();
    apart = levels(); // Moved traces: see RollsTheTracesItKeptAndDrawsTheNewColumns.
    step(scene, scene.bytes, scene.view, Drawn::kWhole, "the first frame");
    const std::vector<std::byte> next = rolledOn(scene.bytes, 9);
    const auto frame = FrameView::read(next);
    ASSERT_TRUE(frame);
    renderer->refuseLayerForTesting(true);
    EXPECT_FALSE(draw(scene.width, scene.height, &*frame, scene.view, scene.ratio));
    renderer->refuseLayerForTesting(false);
    const std::uint64_t rolls = renderer->work().rolls;
    step(scene, next, scene.view, Drawn::kInParts, "the roll, the layer granted");
    EXPECT_EQ(renderer->work().rolls, rolls + 1);
}

// What the change is for: over a sweep's frames the traces are drawn whole once, and after that
// only where they changed, which is less than a picture's width in all.
TEST_F(D3D11TraceRendererSequence, DrawsOnlyPartsOfASweepsFrames)
{
    std::size_t tried = 0;
    for (const Scene& scene : scenes()) {
        const FrameView first = scene.frame();
        if (!hasTraces(first) || first.pointCount < 64) {
            continue;
        }
        ++tried;
        const std::size_t count = first.pointCount;
        std::vector<std::byte> bytes = scene.bytes;
        forget(); // Nothing kept from the scene before.
        ASSERT_TRUE(draw(scene));
        const std::size_t frames = 8;
        for (std::size_t frame = 0; frame < frames; ++frame) {
            const std::size_t from = count / 4 + frame * (count / 32);
            bytes = pointsAltered(bytes, from, from + count / 32);
            const auto next = FrameView::read(bytes);
            ASSERT_TRUE(next);
            ASSERT_TRUE(draw(scene.width, scene.height, &*next, scene.view, scene.ratio));
        }
        const D3D11TraceRenderer::Work work = renderer->work();
        EXPECT_EQ(work.whole, 1U) << scene.name;
        EXPECT_EQ(work.parts, frames) << scene.name;
        EXPECT_LT(work.partColumns, scene.width) << scene.name;
    }
    EXPECT_GT(tried, 0U);
}

// Direct3D refusing the memory for the traces' layer is reported like a refused coverage target,
// and nothing is drawn; once it grants it, the picture is the page's. At a first frame, and at a
// new size with the layer of the size before still held.
TEST_F(D3D11TraceRendererSequence, ReportsARefusedLayerAndDrawsAgainOnceItIsGiven)
{
    const std::vector<Scene>& all = scenes();
    const Scene& scene =
        *std::ranges::find_if(all, [](const Scene& each) { return hasTraces(each.frame()); });
    renderer->refuseLayerForTesting(true);
    EXPECT_FALSE(draw(scene));
    renderer->refuseLayerForTesting(false);
    auto drawn = draw(scene);
    ASSERT_TRUE(drawn);
    expectSamePicture(scene, *drawn, levels());

    const FrameView frame = scene.frame();
    renderer->refuseLayerForTesting(true);
    EXPECT_FALSE(draw(scene.width + 16, scene.height, &frame, scene.view, scene.ratio));
    renderer->refuseLayerForTesting(false);
    // Back at the first size, where a frame was drawn before the refusal: the layer is made anew
    // and holds nothing, so every trace is drawn.
    step(scene, scene.bytes, scene.view, Drawn::kWhole, "the first size again");
    step(scene, scene.bytes, scene.view, Drawn::kWhole, "the size refused before", scene.width + 16,
         scene.height);
}

} // namespace
} // namespace orizon::editor
