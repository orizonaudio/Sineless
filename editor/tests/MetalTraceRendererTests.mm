#include "editor/TraceGeometry.h"
#include "mac/MetalTraceRenderer.h"

#import <Metal/Metal.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <vector>
#include <zlib.h>

namespace orizon::editor {
namespace {

// The page's pictures (ui/tests/app/trace-pictures.test.ts): scenes drawn by its WebGL renderer in
// WebKit, with their frames and trace views.
const nlohmann::json& pictures()
{
    static const nlohmann::json kLoaded = [] {
        std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/trace-pictures.json");
        return nlohmann::json::parse(file);
    }();
    return kLoaded;
}

std::vector<std::byte> unbase64(const std::string& text)
{
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        return c == '+' ? 62 : c == '/' ? 63 : -1;
    };
    std::vector<std::byte> out;
    unsigned bits = 0;
    int count = 0;
    for (const char c : text) {
        const int v = value(c);
        if (v < 0) {
            continue;
        }
        bits = (bits << 6U) | static_cast<unsigned>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(static_cast<std::byte>((bits >> static_cast<unsigned>(count)) & 0xFFU));
        }
    }
    return out;
}

std::vector<std::uint8_t> gunzip(const std::vector<std::byte>& bytes, std::size_t size)
{
    std::vector<std::uint8_t> out(size);
    z_stream stream{};
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<std::byte*>(bytes.data()));
    stream.avail_in = static_cast<uInt>(bytes.size());
    stream.next_out = out.data();
    stream.avail_out = static_cast<uInt>(out.size());
    EXPECT_EQ(inflateInit2(&stream, 16 + MAX_WBITS), Z_OK);
    EXPECT_EQ(inflate(&stream, Z_FINISH), Z_STREAM_END);
    EXPECT_EQ(stream.total_out, size);
    inflateEnd(&stream);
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

    [[nodiscard]] FrameView frame() const { return *FrameView::read(bytes); }
};

std::vector<Scene> scenes()
{
    std::vector<Scene> out;
    for (const nlohmann::json& entry : pictures().at("scenes")) {
        Scene scene;
        scene.name = entry.at("name").get<std::string>();
        scene.width = entry.at("width").get<std::size_t>();
        scene.height = entry.at("height").get<std::size_t>();
        scene.ratio = entry.at("ratio").get<double>();
        scene.bytes = unbase64(entry.at("frame").get<std::string>());
        const auto view = TraceView::parse(entry.at("traceView"));
        EXPECT_TRUE(view) << scene.name;
        scene.view = view.value_or(TraceView{});
        scene.pixels =
            gunzip(unbase64(entry.at("pixels").get<std::string>()), scene.width * scene.height * 4);
        EXPECT_TRUE(FrameView::read(scene.bytes)) << scene.name;
        if (entry.contains("barcode")) {
            scene.barcode =
                BarcodeValues{.picture = entry.at("barcode").at("picture").get<std::uint64_t>(),
                              .drawnFor = entry.at("barcode").at("drawnFor").get<std::uint64_t>()};
        }
        out.push_back(std::move(scene));
    }
    return out;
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

class MetalTraceRendererTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        device = MTLCreateSystemDefaultDevice();
        if (device == nil) {
            GTEST_SKIP() << "No Metal device: the picture parity tests need one.";
        }
        queue = [device newCommandQueue];
        renderer = MetalTraceRenderer::create(device);
        ASSERT_NE(renderer, nullptr);
    }

    // Draws into a drawable-like texture of the given size and reads it back.
    std::optional<Picture> draw(std::size_t width, std::size_t height, const FrameView* frame,
                                const TraceView& view, double ratio, bool grid = false,
                                const BarcodeValues* barcode = nullptr)
    {
        MTLTextureDescriptor* descriptor =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                               width:width
                                                              height:height
                                                           mipmapped:NO];
        descriptor.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        descriptor.storageMode = MTLStorageModePrivate;
        id<MTLTexture> target = [device newTextureWithDescriptor:descriptor];
        id<MTLBuffer> readback = [device newBufferWithLength:width * height * 4
                                                     options:MTLResourceStorageModeShared];
        id<MTLCommandBuffer> buffer = [queue commandBuffer];
        const auto result = renderer->encode(buffer, target, frame, view, ratio, grid, barcode);
        if (result != MetalTraceRenderer::Result::kDrawn) {
            [buffer commit];
            return std::nullopt;
        }
        id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
        [blit copyFromTexture:target
                         sourceSlice:0
                         sourceLevel:0
                        sourceOrigin:MTLOriginMake(0, 0, 0)
                          sourceSize:MTLSizeMake(width, height, 1)
                            toBuffer:readback
                   destinationOffset:0
              destinationBytesPerRow:width * 4
            destinationBytesPerImage:width * height * 4];
        [blit endEncoding];
        [buffer commit];
        [buffer waitUntilCompleted];
        EXPECT_EQ(buffer.status, MTLCommandBufferStatusCompleted) << buffer.error;
        Picture picture{.width = width, .height = height, .pixels = {}};
        picture.pixels.resize(width * height * 4);
        const auto* bgra = static_cast<const std::uint8_t*>(readback.contents);
        for (std::size_t y = 0; y < height; ++y) {
            // Metal's rows count from the top.
            const std::uint8_t* row = bgra + (height - 1 - y) * width * 4;
            for (std::size_t x = 0; x < width; ++x) {
                std::uint8_t* out = &picture.pixels[(y * width + x) * 4];
                out[0] = row[x * 4 + 2];
                out[1] = row[x * 4 + 1];
                out[2] = row[x * 4 + 0];
                out[3] = row[x * 4 + 3];
            }
        }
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
        std::unique_ptr<MetalTraceRenderer> kept = MetalTraceRenderer::create(device);
        std::swap(renderer, kept);
        auto drawn = draw(width, height, &frame, view, 1.0);
        std::swap(renderer, kept);
        return drawn;
    }

    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    std::unique_ptr<MetalTraceRenderer> renderer;
};

// The pixel columns where the editor deliberately differs from the page: the moving edges it draws
// at their exact positions with coverage, which the page snaps to whole pixels (AD-30). The
// playhead's are checked by their coverage below.
std::vector<bool> movingEdgeColumns(const Scene& scene)
{
    std::vector<bool> out(scene.width, false);
    const auto mark = [&](double from, double to) {
        for (auto column = static_cast<long>(std::floor(from));
             column < static_cast<long>(std::ceil(to)); ++column) {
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

void expectSamePicture(const Scene& scene, const Picture& drawn)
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
            // A level per channel: the two GPUs' float arithmetic rounds differently.
            if (difference > 1) {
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
TEST_F(MetalTraceRendererTest, DrawsThePagesPictureOfEveryScene)
{
    for (const Scene& scene : scenes()) {
        const auto drawn = draw(scene);
        ASSERT_TRUE(drawn) << scene.name;
        expectSamePicture(scene, *drawn);
    }
}

// One renderer handed drawables of changing sizes (larger, smaller, the same, back and forth) and
// frames whose lanes come and go sizes its targets to each and draws each scene's own lanes.
TEST_F(MetalTraceRendererTest, FollowsEachDrawablesSizeAndEachFramesLanes)
{
    std::vector<Scene> all = scenes();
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
        expectSamePicture(*scene, *drawn);
    }
}

// Drawn natively, the playhead moves by fractions of a pixel: at every position the light it gives
// off across a row adds up to its width and centres on its position, so it neither flashes as it
// crosses pixels (a line split over two pixels as bright as one on a pixel) nor steps.
TEST_F(MetalTraceRendererTest, DrawsThePlayheadAtItsExactPosition)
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
            const std::size_t width = ratio == 1.0 ? 200 : 400;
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

// Drawn hard one pixel wide (a 1x display), the playhead's brightest pixel would give off twice the
// light on a pixel as between two, flashing as it moves. At every display scale its brightest pixel
// stays near as bright wherever it sits.
TEST_F(MetalTraceRendererTest, KeepsThePlayheadEquallyBrightWhereverItSits)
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
TEST_F(MetalTraceRendererTest, DrawsTheGridWhereThePageDoes)
{
    TraceView view = scenes().front().view;
    view.screen = {0.0f, 0.0f, 0.0f, 1.0f};
    view.grid = {0.0f, 1.0f, 0.0f, 1.0f};
    view.axis = {0.0f, 0.0f, 1.0f, 1.0f};
    view.layout = protocol::ViewLayout::kStacked;
    using protocol::BeatDivision;
    using protocol::GridDensity;
    using protocol::GridType;
    for (const auto& [type, time, level, division] :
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
        view.gridTime = time;
        view.gridLevel = level;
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
                std::vector<VerticalLine> musical =
                    musicalGridLines(4.0, 8.0, 4.0, view.view,
                                     {.time = time,
                                      .division = division,
                                      .widthCss = static_cast<double>(width) / ratio});
                const GridLines lines =
                    gridLines(static_cast<double>(width), static_cast<double>(height), 2, ratio,
                              {.type = type,
                               .level = level,
                               .columns = gridColumns(time),
                               .vertical = beats && !noTempo ? &musical : nullptr});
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
                              {.columns = gridColumns(time),
                               .vertical = beats && !noTempo ? &musical : nullptr});
                for (const GridLines::Vertical& line : full.vertical) {
                    if (std::ranges::any_of(lines.vertical, [&](const GridLines::Vertical& kept) {
                            return std::abs(kept.x - line.x) < 2.0 * ratio;
                        })) {
                        continue;
                    }
                    const std::uint8_t* pixel =
                        drawn->at(static_cast<std::size_t>(std::floor(line.x)), row);
                    EXPECT_EQ(pixel[1], 0) << "no line at " << line.x << " at " << ratio;
                    EXPECT_EQ(pixel[2], 0) << "no line at " << line.x << " at " << ratio;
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
TEST_F(MetalTraceRendererTest, DimsThePreviousCyclesTracesNotTheGrid)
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
    const auto frameAt = [&](float cursor) {
        FrameView frame;
        frame.mode = protocol::FrameMode::kMinMax;
        frame.pointCount = kPoints;
        frame.views = {{.channelView = 0, .values = values}, {.channelView = 1, .values = values}};
        frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kSynced);
        frame.cycleStart = 4.0f;
        frame.spanQuarterNotes = 8.0f;
        frame.barQuarterNotes = 4.0f;
        frame.cursor = cursor;
        return frame;
    };
    for (const protocol::GridType type :
         {protocol::GridType::kNone, protocol::GridType::kTicks, protocol::GridType::kGrid}) {
        view.gridType = type;
        for (const double ratio : {1.0, 1.25, 2.0}) {
            const auto width = static_cast<std::size_t>(300 * ratio);
            const auto height = static_cast<std::size_t>(200 * ratio);
            view.viewColours = {trace, trace, trace, trace};
            const auto drawAt = [&](float cursor, bool withGrid) {
                const FrameView frame = frameAt(cursor);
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
TEST_F(MetalTraceRendererTest, DimsWaitingTracesWithoutMakingThemSeeThrough)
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
// wide, and look faint (a Retina display at scale 2).
TEST_F(MetalTraceRendererTest, DrawsEachGridLineCrispAtEveryScale)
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
                    full += shade == 255 ? 1 : 0;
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
TEST_F(MetalTraceRendererTest, GuardsBeatsFineStepInCssPixels)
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
TEST_F(MetalTraceRendererTest, LaysTheGridOutInThePagesLanes)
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
            frame.views.push_back(
                {.channelView = static_cast<std::uint8_t>(index), .values = values});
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

// Metal refusing the memory for the coverage targets is reported, so the editor can say so
// (nativeGraphicsLost), and nothing is drawn; once it grants it again, drawing resumes.
TEST_F(MetalTraceRendererTest, ReportsRefusedCoverageTargets)
{
    const std::vector<Scene> all = scenes();
    renderer->refuseCoverageTargetsForTesting(true);
    EXPECT_FALSE(draw(all.front()));
    renderer->refuseCoverageTargetsForTesting(false);
    const auto drawn = draw(all.front());
    ASSERT_TRUE(drawn);
    expectSamePicture(all.front(), *drawn);
}

// A difference's filled lane is drawn to a target of its own, made when one is first shown. Metal
// refusing the memory for it then, with the traces' targets already there, is reported like
// theirs, and nothing is drawn; once it grants it, the difference is drawn as the page draws it.
TEST_F(MetalTraceRendererTest, ReportsARefusedTargetForADifferencesFilledLane)
{
    const std::vector<Scene> all = scenes();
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
    expectSamePicture(*difference, *drawn);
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

class MetalTraceRendererGrowth : public MetalTraceRendererTest,
                                 public ::testing::WithParamInterface<Growth>
{
protected:
    static constexpr std::size_t kWidth = 240;
    static constexpr std::size_t kHeight = 120;
};

// A window holds the coverage targets its traces have needed, not all four: Metal is asked for
// another only when a frame has more traces than the targets made so far hold (Single's views and
// up to four lanes fit the first). So with the memory refused from the second frame on, that frame
// is drawn exactly when it needs no more targets than the first did. And a frame drawn after one
// with fewer or more traces is the picture a renderer made for it draws.
TEST_P(MetalTraceRendererGrowth, AsksForACoverageTargetOnlyWhenAFramesTracesNeedIt)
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
    renderer = MetalTraceRenderer::create(device);
    ASSERT_TRUE(draw(kWidth, kHeight, &first.frame, view, 1.0));
    const auto drawn = draw(kWidth, kHeight, &then.frame, view, 1.0);
    ASSERT_TRUE(drawn);
    const auto expected = drawWithNewRenderer(kWidth, kHeight, then.frame, view);
    ASSERT_TRUE(expected);
    EXPECT_EQ(drawn->pixels, expected->pixels);
}

INSTANTIATE_TEST_SUITE_P(Traces, MetalTraceRendererGrowth, ::testing::ValuesIn(growths()),
                         growthName);

// A window resized keeps only the targets the frame it then shows needs: after every lane at one
// size and a single lane at another, Metal refusing more memory refuses every lane at the new
// size. Granted, the lanes are drawn there as a renderer made at that size draws them.
TEST_F(MetalTraceRendererTest, KeepsOnlyTheCoverageTargetsAFrameNeedsWhenTheSizeChanges)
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

    renderer = MetalTraceRenderer::create(device);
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
TEST_F(MetalTraceRendererTest, DrawsTheFrameBarcodeOnEveryPicture)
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
    const std::vector<Scene> all = scenes();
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

// Metal refusing the memory for a frame's buffers is reported as well, and costs the renderer
// nothing: each refused frame gives back the buffer slot it waited for, so after more refusals
// than there are slots the next frame is still drawn rather than waiting forever for one.
TEST_F(MetalTraceRendererTest, ReportsRefusedFrameBuffers)
{
    const std::vector<Scene> all = scenes();
    ASSERT_TRUE(draw(all.front()));
    const std::size_t free = renderer->freeSlotsForTesting();
    renderer->refuseFrameBuffersForTesting(true);
    // The next slot was never allocated: the refusal lands there.
    EXPECT_FALSE(draw(all.front()));
    ASSERT_EQ(renderer->freeSlotsForTesting(), free) << "the refused frame gave its slot back";
    for (int attempt = 0; attempt < 8; ++attempt) {
        EXPECT_FALSE(draw(all.front())) << "attempt " << attempt;
    }
    renderer->refuseFrameBuffersForTesting(false);
    const auto drawn = draw(all.front());
    ASSERT_TRUE(drawn);
    expectSamePicture(all.front(), *drawn);
}

} // namespace
} // namespace orizon::editor
