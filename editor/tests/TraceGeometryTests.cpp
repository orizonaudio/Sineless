#include "editor/TraceGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace orizon::editor {
namespace {

// The page's geometry, computed by its helpers (ui/tests/trace-geometry-vectors.test.ts): the
// native picture must place the same lanes, grid lines and shading.
const nlohmann::json& vectors()
{
    static const nlohmann::json kLoaded = [] {
        std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/trace-geometry.json");
        return nlohmann::json::parse(file);
    }();
    return kLoaded;
}

protocol::ViewLayout layoutNamed(const std::string& name)
{
    return name == "stacked" ? protocol::ViewLayout::kStacked : protocol::ViewLayout::kOverlaid;
}

// The screen's lanes and each trace's, in every layout, with and without a Compare frame (whose
// lane has a place of its own when the tracks are overlaid).
TEST(TraceGeometry, PlacesLanesAsThePageDoes)
{
    const auto expectLanes = [](const std::vector<Lane>& placed, const nlohmann::json& expected,
                                const nlohmann::json& entry) {
        ASSERT_EQ(placed.size(), expected.size()) << entry.dump();
        for (std::size_t index = 0; index < placed.size(); ++index) {
            EXPECT_NEAR(placed[index].center, expected[index].at("center").get<double>(), 1e-9)
                << entry.dump();
            EXPECT_NEAR(placed[index].halfHeight, expected[index].at("halfHeight").get<double>(),
                        1e-9)
                << entry.dump();
        }
    };
    for (const nlohmann::json& entry : vectors().at("lanes")) {
        const auto count = entry.at("count").get<std::size_t>();
        const protocol::ViewLayout layout = layoutNamed(entry.at("layout"));
        const bool compared = entry.at("compared").get<bool>();
        expectLanes(screenLanes(count, layout, compared), entry.at("screen"), entry);
        expectLanes(traceLanes(count, layout, compared), entry.at("lanes"), entry);
    }
}

// Which overlaid trace is drawn in front and which are dimmed while one is highlighted, so the
// native picture highlights the trace the page would.
TEST(TraceGeometry, HighlightsTheTraceThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("layering")) {
        const auto count = entry.at("count").get<std::size_t>();
        const auto trace = entry.at("trace").get<std::int64_t>();
        const TraceLayering result = traceLayering(
            count, layoutNamed(entry.at("layout")), entry.at("compared").get<bool>(),
            trace < 0 ? std::nullopt : std::optional<std::size_t>(static_cast<std::size_t>(trace)));
        EXPECT_EQ(result.order, entry.at("order").get<std::vector<std::size_t>>()) << entry.dump();
        EXPECT_EQ(result.dimmed, entry.at("dimmed").get<std::vector<bool>>()) << entry.dump();
        EXPECT_EQ(result.translucent, entry.at("translucent").get<std::vector<bool>>())
            << entry.dump();
    }
}

TEST(TraceGeometry, FitsLevelLinesAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("levelSteps")) {
        EXPECT_EQ(levelSteps(entry.at("halfLane").get<double>(), protocol::kGridMediumLineGap),
                  entry.at("steps").get<std::vector<int>>())
            << entry.dump();
    }
}

protocol::GridDensity densityNamed(const std::string& name)
{
    const auto found = std::ranges::find(protocol::kGridDensityNames, name);
    EXPECT_NE(found, protocol::kGridDensityNames.end()) << name;
    return static_cast<protocol::GridDensity>(found - protocol::kGridDensityNames.begin());
}

protocol::GridType typeNamed(const std::string& name)
{
    const auto found = std::ranges::find(protocol::kGridTypeNames, name);
    EXPECT_NE(found, protocol::kGridTypeNames.end()) << name;
    return static_cast<protocol::GridType>(found - protocol::kGridTypeNames.begin());
}

TEST(TraceGeometry, DrawsLevelLinesAtEachLevelStepAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("levelLines")) {
        const auto lines =
            levelLines(entry.at("halfLane").get<double>(), densityNamed(entry.at("density")));
        const nlohmann::json& expected = entry.at("lines");
        ASSERT_EQ(lines.size(), expected.size()) << entry.dump();
        for (std::size_t index = 0; index < lines.size(); ++index) {
            EXPECT_NEAR(lines[index].step, expected[index].at("step").get<double>(), 1e-9);
            EXPECT_EQ(lines[index].strong, expected[index].at("strong").get<bool>());
        }
    }
}

TEST(TraceGeometry, PlacesMusicalLinesAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("musical")) {
        const auto division = std::ranges::find(protocol::kBeatDivisionNames,
                                                entry.at("division").get<std::string>());
        ASSERT_NE(division, protocol::kBeatDivisionNames.end()) << entry.dump();
        const auto lines =
            musicalGridLines(entry.at("cycleStart").get<double>(), entry.at("span").get<double>(),
                             entry.at("bar").get<double>(),
                             {.start = entry.at("viewStart").get<double>(),
                              .end = entry.at("viewEnd").get<double>()},
                             {.time = densityNamed(entry.at("time")),
                              .division = static_cast<protocol::BeatDivision>(
                                  division - protocol::kBeatDivisionNames.begin()),
                              .widthCss = entry.at("widthCss").get<double>()});
        const nlohmann::json& expected = entry.at("lines");
        ASSERT_EQ(lines.size(), expected.size()) << entry.dump();
        for (std::size_t index = 0; index < lines.size(); ++index) {
            EXPECT_NEAR(lines[index].position, expected[index].at("position").get<double>(), 1e-9);
            EXPECT_EQ(lines[index].strong, expected[index].at("strong").get<bool>());
        }
    }
}

TEST(TraceGeometry, DrawsTheGridAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("grid")) {
        std::vector<VerticalLine> vertical;
        if (entry.contains("vertical")) {
            for (const nlohmann::json& line : entry.at("vertical")) {
                vertical.push_back(
                    {.position = line.at("position").get<double>(), .strong = line.at("strong")});
            }
        }
        const GridLines lines =
            gridLines(entry.at("width").get<double>(), entry.at("height").get<double>(),
                      entry.at("laneCount").get<std::size_t>(), entry.at("ratio").get<double>(),
                      {.type = typeNamed(entry.at("type")),
                       .level = densityNamed(entry.at("level")),
                       .columns = gridColumns(densityNamed(entry.at("time"))),
                       .vertical = entry.contains("vertical") ? &vertical : nullptr});
        const nlohmann::json& expected = entry.at("lines");
        EXPECT_EQ(lines.lineWidth, expected.at("lineWidth").get<double>()) << entry.dump();
        ASSERT_EQ(lines.vertical.size(), expected.at("vertical").size()) << entry.dump();
        for (std::size_t index = 0; index < lines.vertical.size(); ++index) {
            EXPECT_EQ(lines.vertical[index].x,
                      expected.at("vertical")[index].at("x").get<double>());
            EXPECT_EQ(lines.vertical[index].strong,
                      expected.at("vertical")[index].at("strong").get<bool>());
        }
        ASSERT_EQ(lines.horizontal.size(), expected.at("horizontal").size()) << entry.dump();
        for (std::size_t index = 0; index < lines.horizontal.size(); ++index) {
            EXPECT_EQ(lines.horizontal[index].y,
                      expected.at("horizontal")[index].at("y").get<double>());
            EXPECT_EQ(lines.horizontal[index].axis,
                      expected.at("horizontal")[index].at("axis").get<bool>());
        }
    }
}

// A lane's values as the vectors hold them: JSON has no NaN, so a missing point is null.
std::vector<float> laneValues(const nlohmann::json& lane)
{
    std::vector<float> values;
    values.reserve(lane.size());
    for (const nlohmann::json& value : lane) {
        values.push_back(value.is_null() ? std::numeric_limits<float>::quiet_NaN()
                                         : value.get<float>());
    }
    return values;
}

TEST(TraceGeometry, ShadesCancellationAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("cancellation")) {
        std::vector<std::vector<float>> data;
        for (const nlohmann::json& lane : entry.at("lanes")) {
            data.push_back(laneValues(lane));
        }
        FrameView frame;
        frame.mode =
            entry.at("mode") == "minMax" ? protocol::FrameMode::kMinMax : protocol::FrameMode::kRaw;
        frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kCompared);
        frame.pointCount = entry.at("pointCount").get<std::uint32_t>();
        frame.startFraction = entry.at("startFraction").get<float>();
        frame.viewStart = entry.at("frameViewStart").get<double>();
        frame.viewEnd = entry.at("frameViewEnd").get<double>();
        frame.sampleRate = entry.at("sampleRate").get<float>();
        frame.visibleSamples = entry.at("visibleSamples").get<float>();
        frame.pointsPerSample = entry.at("pointsPerSample").get<std::uint32_t>();
        for (const auto& lane : data) {
            frame.lanes.emplace_back(lane);
        }
        const auto bands = cancellationBands(frame, layoutNamed(entry.at("layout")),
                                             {.start = entry.at("viewStart").get<double>(),
                                              .end = entry.at("viewEnd").get<double>()});
        const auto expected = entry.at("bands").get<std::vector<double>>();
        // The page's quads: two triangles, 12 values each, (x0, bottom, x1, bottom, x0, top, ...).
        ASSERT_EQ(bands.size() * 12, expected.size()) << entry.dump();
        for (std::size_t index = 0; index < bands.size(); ++index) {
            const double* quad = &expected[index * 12];
            // The page's values are float32: compare at that precision.
            EXPECT_NEAR(bands[index].left, quad[0], 1e-5);
            EXPECT_NEAR(bands[index].bottom, quad[1], 1e-5);
            EXPECT_NEAR(bands[index].right, quad[2], 1e-5);
            EXPECT_NEAR(bands[index].top, quad[5], 1e-5);
        }
    }
}

// A difference's lane is filled with the same parts on the page and here: what this track and the
// others share, what only this one covers and what only the others cover, point for point.
TEST(TraceGeometry, FillsADifferencesLaneAsThePageDoes)
{
    for (const nlohmann::json& entry : vectors().at("difference")) {
        std::vector<std::vector<float>> data;
        for (const nlohmann::json& lane : entry.at("lanes")) {
            data.push_back(laneValues(lane));
        }
        FrameView frame;
        frame.mode =
            entry.at("mode") == "minMax" ? protocol::FrameMode::kMinMax : protocol::FrameMode::kRaw;
        frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kCompared);
        frame.compareLane = protocol::CompareLane::kDifference;
        frame.pointCount = entry.at("pointCount").get<std::uint32_t>();
        for (const auto& lane : data) {
            frame.lanes.emplace_back(lane);
        }
        const std::vector<float> areas = differenceAreas(frame, entry.at("own").get<std::size_t>());
        const std::vector<float> expected = laneValues(entry.at("areas"));
        ASSERT_EQ(areas.size(), kDifferenceParts * frame.pointCount * 2) << entry.dump();
        ASSERT_EQ(areas.size(), expected.size());
        for (std::size_t index = 0; index < areas.size(); ++index) {
            if (std::isnan(expected[index])) {
                EXPECT_TRUE(std::isnan(areas[index])) << "value " << index;
            } else {
                EXPECT_EQ(areas[index], expected[index]) << "value " << index;
            }
        }
        // The same frame showing the sum has no such lane.
        frame.compareLane = protocol::CompareLane::kSum;
        EXPECT_TRUE(differenceAreas(frame, entry.at("own").get<std::size_t>()).empty());
    }
}

// The difference of the compared tracks is not shaded, as on the page: where it is small the
// tracks agree. The same frame, as a sum, is.
TEST(TraceGeometry, ShadesNothingInTheDifference)
{
    const nlohmann::json& entry = vectors().at("cancellation").at(0);
    std::vector<std::vector<float>> data;
    for (const nlohmann::json& lane : entry.at("lanes")) {
        data.push_back(laneValues(lane));
    }
    FrameView frame;
    frame.mode = protocol::FrameMode::kMinMax;
    frame.flags = static_cast<std::uint8_t>(protocol::FrameFlag::kCompared);
    frame.pointCount = entry.at("pointCount").get<std::uint32_t>();
    frame.sampleRate = entry.at("sampleRate").get<float>();
    frame.visibleSamples = entry.at("visibleSamples").get<float>();
    for (const auto& lane : data) {
        frame.lanes.emplace_back(lane);
    }
    ASSERT_FALSE(cancellationBands(frame, protocol::ViewLayout::kStacked, {}).empty());
    frame.compareLane = protocol::CompareLane::kDifference;
    EXPECT_TRUE(cancellationBands(frame, protocol::ViewLayout::kStacked, {}).empty());
}

// Drawn natively, the playhead moves by fractions of a pixel: at any position its coverage over
// the pixels it touches adds up to its width, and it sits centred where it should, so neither its
// brightness nor its place steps with the pixel grid.
TEST(TraceGeometry, DrawsThePlayheadAtItsExactPositionWithCoverage)
{
    for (const double ratio : {1.0, 2.0, 1.5}) {
        // Positions across a few pixels, at fractions of a pixel.
        for (int step = 0; step < 28; ++step) {
            const double position = 0.30 + step * 0.00037;
            const PixelBand band = playheadBand(position, 2000.0, ratio);
            const double width = std::max(1.0, std::floor(ratio));
            EXPECT_NEAR(band.right - band.left, width, 1e-9);
            EXPECT_NEAR((band.left + band.right) / 2.0, position * 2000.0, 1e-9);
            double covered = 0.0;
            double weighted = 0.0;
            const auto first = static_cast<int>(std::floor(band.left)) - 1;
            const auto last = static_cast<int>(std::ceil(band.right)) + 1;
            for (int column = first; column <= last; ++column) {
                const auto pixel = static_cast<double>(column);
                const double coverage = bandCoverage(pixel, band);
                covered += coverage;
                weighted += coverage * (pixel + 0.5);
            }
            EXPECT_NEAR(covered, width, 1e-9);
            EXPECT_NEAR(weighted / covered, position * 2000.0, 1e-9);
        }
    }
}

// The levels Compare's shading compares, as the rule reads: at each point the smallest, over the
// points within the reach, of the largest finite peak within the reach of each of those; NaN where
// the point's own peak is not finite. The reach is half the window, in whole points.
std::size_t reachOf(const FrameView& frame)
{
    const auto count = static_cast<double>(frame.pointCount);
    const auto rate = static_cast<double>(frame.sampleRate);
    const double pointsPerSecond = frame.mode == protocol::FrameMode::kMinMax
                                       ? rate * count / static_cast<double>(frame.visibleSamples)
                                       : rate * static_cast<double>(frame.pointsPerSample);
    return static_cast<std::size_t>(
        std::min(count, std::floor(protocol::kCancellationWindowSeconds / 2.0 * pointsPerSecond)));
}

std::vector<double> levelsByLoop(const FrameView& frame, std::span<const float> values)
{
    const std::size_t count = frame.pointCount;
    const bool minMax = frame.mode == protocol::FrameMode::kMinMax;
    std::vector<double> own(count);
    for (std::size_t point = 0; point < count; ++point) {
        own[point] = minMax ? std::max(std::abs(static_cast<double>(values[point * 2])),
                                       std::abs(static_cast<double>(values[point * 2 + 1])))
                            : std::abs(static_cast<double>(values[point]));
    }
    const std::size_t reach = reachOf(frame);
    const auto first = [&](std::size_t point) { return point >= reach ? point - reach : 0; };
    const auto last = [&](std::size_t point) { return std::min(count - 1, point + reach); };
    std::vector<double> largest(count);
    for (std::size_t point = 0; point < count; ++point) {
        double peak = 0.0;
        for (std::size_t near = first(point); near <= last(point); ++near) {
            if (std::isfinite(own[near])) {
                peak = std::max(peak, own[near]);
            }
        }
        largest[point] = peak;
    }
    std::vector<double> out(count);
    for (std::size_t point = 0; point < count; ++point) {
        double level = std::numeric_limits<double>::infinity();
        for (std::size_t near = first(point); near <= last(point); ++near) {
            level = std::min(level, largest[near]);
        }
        out[point] = std::isfinite(own[point]) ? level : std::numeric_limits<double>::quiet_NaN();
    }
    return out;
}

// Compare's shading takes each point's level in passes whose cost follows the points (a raw frame
// at about a sample a column has four times more of them), the same as the loop over each point's
// windows: where the reach is none, one point, a few, about half the frame and more than the
// frame, for raw points and for min/max columns, a trace not finite throughout, runs of equal
// levels, a level not finite leaving the window, rising and falling levels, and random levels with
// NaN and infinities.
TEST(TraceGeometry, TakesCancellationLevelsInPassesAsTheLoopDoes)
{
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    constexpr double kHalf = protocol::kCancellationWindowSeconds / 2.0;
    constexpr std::uint32_t kPointsPerSample = 4;
    std::uint32_t state = 12345;
    const auto random = [&] {
        state = state * 1664525U + 1013904223U;
        return static_cast<float>(state >> 8U) / static_cast<float>(1U << 24U);
    };
    const auto tracesOf = [&](std::size_t count) {
        std::vector<std::pair<std::string, std::vector<float>>> traces;
        std::vector<float> values(count);
        for (float& value : values) {
            const float draw = random();
            value = draw < 0.05f ? kNaN : draw < 0.07f ? kInfinity : 2.0f * random() - 1.0f;
        }
        traces.emplace_back("random", values);
        std::vector<float> rising(count);
        std::vector<float> falling(count);
        std::vector<float> runs(count);
        // The largest level not finite, at the front of each window as it leaves.
        std::vector<float> leaving(count, 0.5f);
        for (std::size_t point = 0; point < count; ++point) {
            rising[point] = static_cast<float>(point);
            falling[point] = -static_cast<float>(count - point);
            runs[point] = static_cast<float>((point / 7) % 3);
            if (point % 5 == 0) {
                leaving[point] = point % 2 == 0 ? kInfinity : kNaN;
            }
        }
        traces.emplace_back("rising", rising);
        traces.emplace_back("falling", falling);
        traces.emplace_back("runs", runs);
        traces.emplace_back("all NaN", std::vector<float>(count, kNaN));
        traces.emplace_back("not finite leaving", leaving);
        return traces;
    };
    const auto expectSame = [](const std::vector<double>& got,
                               const std::vector<double>& expected) {
        ASSERT_EQ(got.size(), expected.size());
        for (std::size_t point = 0; point < got.size(); ++point) {
            if (std::isnan(expected[point])) {
                EXPECT_TRUE(std::isnan(got[point])) << point;
            } else {
                EXPECT_EQ(got[point], expected[point]) << point;
            }
        }
    };
    struct Case
    {
        std::size_t count;
        std::vector<std::size_t> reaches;
    };
    for (const Case& sizes :
         {Case{.count = 1, .reaches = {0, 1, 6}}, Case{.count = 2, .reaches = {0, 1, 7}},
          Case{.count = 7, .reaches = {0, 1, 3, 12}},
          Case{.count = 64, .reaches = {0, 1, 3, 32, 69}},
          Case{.count = 300, .reaches = {0, 1, 3, 150, 305}},
          Case{.count = 12000, .reaches = {3, 200}}}) {
        for (const std::size_t reach : sizes.reaches) {
            for (const auto& [name, values] : tracesOf(sizes.count)) {
                SCOPED_TRACE(name + ", " + std::to_string(sizes.count) + " values, a reach of " +
                             std::to_string(reach));
                // A time scale that gives the reach: the sample rate of a raw frame, the samples a
                // min/max column holds.
                FrameView raw;
                raw.mode = protocol::FrameMode::kRaw;
                raw.pointCount = static_cast<std::uint32_t>(values.size());
                raw.pointsPerSample = kPointsPerSample;
                raw.sampleRate = static_cast<float>((static_cast<double>(reach) + 0.5) /
                                                    (kHalf * kPointsPerSample));
                EXPECT_EQ(reachOf(raw), std::min(sizes.count, reach));
                expectSame(cancellationLevels(raw, values), levelsByLoop(raw, values));
                if (values.size() % 2 == 0) { // The same values as min/max pairs.
                    FrameView columns;
                    columns.mode = protocol::FrameMode::kMinMax;
                    columns.pointCount = static_cast<std::uint32_t>(values.size() / 2);
                    columns.sampleRate = 48000.0f;
                    columns.visibleSamples =
                        static_cast<float>(static_cast<double>(columns.pointCount) * kHalf *
                                           48000.0 / (static_cast<double>(reach) + 0.5));
                    EXPECT_EQ(reachOf(columns), std::min<std::size_t>(columns.pointCount, reach));
                    expectSame(cancellationLevels(columns, values), levelsByLoop(columns, values));
                }
            }
        }
    }
}

} // namespace
} // namespace orizon::editor
