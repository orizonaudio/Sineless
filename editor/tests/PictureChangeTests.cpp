#include "PictureSequences.h"
#include "TracePictures.h"
#include "editor/PictureChange.h"
#include "editor/TraceGeometry.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace orizon::editor {
namespace {

using protocol::FrameHeader;

// A scene of the page's pictures (ui/tests/app/trace-pictures.test.ts): a frame, the trace view it
// was drawn with and the picture's size. Every mode, layout, shape and Compare lane is among them.
struct Scene
{
    std::string name;
    std::size_t width = 0;
    std::size_t height = 0;
    double ratio = 1.0;
    std::vector<std::byte> bytes;
    TraceView view;

    [[nodiscard]] FrameView frame() const { return FrameView::read(bytes).value_or(FrameView{}); }
};

std::vector<Scene> scenes()
{
    std::vector<Scene> out;
    for (const nlohmann::json& entry : tracePictures().at("scenes")) {
        Scene scene;
        scene.name = entry.at("name").get<std::string>();
        scene.width = entry.at("width").get<std::size_t>();
        scene.height = entry.at("height").get<std::size_t>();
        scene.ratio = entry.at("ratio").get<double>();
        for (const std::uint8_t byte : unbase64(entry.at("frame").get<std::string>())) {
            scene.bytes.push_back(static_cast<std::byte>(byte));
        }
        scene.view = TraceView::parse(entry.at("traceView")).value_or(TraceView{});
        if (FrameView::read(scene.bytes)) {
            out.push_back(std::move(scene));
        }
    }
    return out;
}

// The scenes that draw traces.
std::vector<Scene> scenesWithTraces()
{
    std::vector<Scene> out;
    for (Scene& scene : scenes()) {
        const FrameView frame = scene.frame();
        if (frame.pointCount > 0 && (!frame.views.empty() || !frame.lanes.empty())) {
            out.push_back(std::move(scene));
        }
    }
    return out;
}

std::string sceneName(const ::testing::TestParamInfo<Scene>& info)
{
    std::string name;
    for (const char c : info.param.name) {
        name.push_back(std::isalnum(static_cast<unsigned char>(c)) != 0 ? c : '_');
    }
    return name + "_" + std::to_string(info.index);
}

// The scene's frame with the points [first, end) of every view or lane holding other values.
std::vector<std::byte> withPointsAltered(const Scene& scene, std::size_t first, std::size_t end)
{
    return pointsAltered(scene.bytes, first, end);
}

PictureChange changeFrom(const Scene& scene, const std::vector<std::byte>& next)
{
    DrawnFrame drawn;
    drawn.keep(scene.frame(), scene.view, scene.width, scene.height, scene.ratio);
    const auto frame = FrameView::read(next);
    EXPECT_TRUE(frame);
    return PictureChange::between(drawn, frame.value_or(FrameView{}), scene.view, scene.width,
                                  scene.height, scene.ratio);
}

// Where the page puts point `point` across the picture, in device pixels from the left: a column's
// middle, or a raw point (trace-geometry.ts), by the functions the grid and the shading use.
double pixelOf(const Scene& scene, const FrameView& frame, double point)
{
    const double position = frame.mode == protocol::FrameMode::kMinMax
                                ? columnPosition(frame, point + 0.5)
                                : pointPosition(frame, point);
    return (screenX(position, scene.view.view) + 1.0) / 2.0 * static_cast<double>(scene.width);
}

class PictureChangeOfAScene : public ::testing::TestWithParam<Scene>
{
};

// The change holds what altering the points [first, end) can change on screen: a changed point
// changes the pieces that join it to its neighbours (a difference's lane tapers a point further),
// out to half the line, or half a filled trace's soft edge.
void expectHolds(const Scene& scene, const PictureChange& change, std::size_t first,
                 std::size_t end)
{
    if (change.whole) {
        return; // Everything is drawn again: nothing can be left out.
    }
    const FrameView frame = scene.frame();
    const std::size_t count = frame.pointCount;
    const bool difference =
        frame.compared() && frame.compareLane == protocol::CompareLane::kDifference;
    const std::size_t reach = difference ? 2 : 1;
    const std::size_t firstPoint = first >= reach ? first - reach : 0;
    const std::size_t lastPoint = std::min(count - 1, end - 1 + reach);
    const double half = scene.view.traceShape == protocol::TraceShape::kFilled
                            ? protocol::kFilledAreaLineHalf
                            : scene.view.lineWidth / 2.0;
    const auto width = static_cast<double>(scene.width);
    const double reachesFrom = pixelOf(scene, frame, static_cast<double>(firstPoint)) - half;
    const double reachesTo = pixelOf(scene, frame, static_cast<double>(lastPoint)) + half;
    if (change.partCount == 0) {
        // Nothing to draw again only when what changed is off the picture (a view zoomed into a
        // part of its frame).
        EXPECT_TRUE(reachesTo <= 0.0 || reachesFrom >= width) << reachesFrom << " to " << reachesTo;
        return;
    }
    ASSERT_EQ(change.partCount, 1U);
    const PictureChange::Part& part = change.parts[0];
    const double left = std::clamp(reachesFrom, 0.0, width);
    const double right = std::clamp(reachesTo, 0.0, width);
    EXPECT_LE(static_cast<double>(part.left), std::floor(left));
    EXPECT_GE(static_cast<double>(part.right), std::ceil(right));
    EXPECT_LE(part.first, firstPoint);
    EXPECT_GE(part.first + part.count, lastPoint + 1);
    EXPECT_LE(part.first + part.count, count);
    EXPECT_LE(part.right, scene.width);
}

// A user sees a trace's newest stretch drawn over the kept picture: every pixel the altered points
// can change has to be among those drawn again, or a strip of the old trace stays on screen.
TEST_P(PictureChangeOfAScene, HoldsEveryPixelTheAlteredPointsPiecesReach)
{
    const Scene& scene = GetParam();
    const std::size_t count = scene.frame().pointCount;
    struct Range
    {
        std::size_t first;
        std::size_t end;
    };
    const std::vector<Range> ranges{
        {.first = 0, .end = 1},
        {.first = count - 1, .end = count},
        {.first = count / 2, .end = count / 2 + 1},
        {.first = count / 3,
         .end = std::min(count, count / 3 + std::max<std::size_t>(1, count / 10))}};
    for (const Range& range : ranges) {
        SCOPED_TRACE("points " + std::to_string(range.first) + " to " + std::to_string(range.end));
        expectHolds(scene, changeFrom(scene, withPointsAltered(scene, range.first, range.end)),
                    range.first, range.end);
    }
}

// The scenes with two traces or more, and points enough for two of them to change apart.
std::vector<Scene> scenesWithSeveralTraces()
{
    std::vector<Scene> out;
    for (Scene& scene : scenesWithTraces()) {
        const FrameView frame = scene.frame();
        if (blockCount(frame) > 1 && frame.pointCount >= 8) {
            out.push_back(std::move(scene));
        }
    }
    return out;
}

class PictureChangeOfSeveralTraces : public ::testing::TestWithParam<Scene>
{
};

// In Multi the tracks' newest audio is not at the same columns (each track's audio arrives in its
// own time, and a lane that stays silent there does not change), and Compare's sum changes only
// where the tracks compared did. A user sees every lane's new stretch drawn, not only one lane's:
// the stretch drawn again reaches from the first point that changed in any trace to the last.
TEST_P(PictureChangeOfSeveralTraces, HoldsThePointsThatChangedInEachTrace)
{
    const Scene& scene = GetParam();
    const FrameView frame = scene.frame();
    const std::size_t count = frame.pointCount;
    const std::size_t last = blockCount(frame) - 1;
    const std::size_t early = count / 4;
    const std::size_t late = 3 * count / 4;
    // Whichever trace comes first in the frame holds the earlier points.
    for (const bool firstTraceEarly : {true, false}) {
        SCOPED_TRACE(firstTraceEarly ? "the first trace's points before the last's"
                                     : "the last trace's points before the first's");
        const std::vector<std::byte> next = pointsAlteredIn(
            pointsAlteredIn(scene.bytes, firstTraceEarly ? 0 : last, early, early + 1),
            firstTraceEarly ? last : 0, late, late + 1);
        expectHolds(scene, changeFrom(scene, next), early, late + 1);
    }
}

// The saving: a point or two changed is a part of the picture, not all of it.
TEST_P(PictureChangeOfAScene, DrawsAPartForAPointAlteredMidPicture)
{
    const Scene& scene = GetParam();
    const FrameView frame = scene.frame();
    const std::size_t count = frame.pointCount;
    if (count < 32) {
        GTEST_SKIP() << "too few points for one to be a part of the picture";
    }
    const PictureChange change =
        changeFrom(scene, withPointsAltered(scene, count / 2, count / 2 + 1));
    EXPECT_FALSE(change.whole);
    ASSERT_EQ(change.partCount, 1U);
    EXPECT_LT(change.parts[0].right - change.parts[0].left, scene.width / 2);
}

// Whole, or, where the frame's points do not span the picture (a raw frame short of the screen's
// edges, a view zoomed into its frame), one part that draws every point that is on it.
TEST_P(PictureChangeOfAScene, DrawsEveryPointWhenEveryPointDiffers)
{
    const Scene& scene = GetParam();
    const FrameView frame = scene.frame();
    const std::size_t count = frame.pointCount;
    const PictureChange change = changeFrom(scene, withPointsAltered(scene, 0, count));
    if (change.whole) {
        return;
    }
    ASSERT_EQ(change.partCount, 1U);
    const PictureChange::Part& part = change.parts[0];
    for (std::size_t point = 0; point < count; ++point) {
        const double at = pixelOf(scene, frame, static_cast<double>(point));
        if (at >= 0.0 && at <= static_cast<double>(scene.width)) {
            EXPECT_LE(part.first, point);
            EXPECT_GT(part.first + part.count, point);
            EXPECT_LE(static_cast<double>(part.left), at);
            EXPECT_GE(static_cast<double>(part.right), at);
        }
    }
}

TEST_P(PictureChangeOfAScene, DrawsNoTraceAgainForTheSameFrame)
{
    const Scene& scene = GetParam();
    const PictureChange change = changeFrom(scene, scene.bytes);
    EXPECT_FALSE(change.whole);
    EXPECT_EQ(change.partCount, 0U);
}

// Nothing kept depends on the playhead: the dimming and the line are drawn every frame.
TEST_P(PictureChangeOfAScene, DrawsNoTraceAgainWhenOnlyThePlayheadMoved)
{
    const Scene& scene = GetParam();
    for (const double cursor : {0.0, 0.25, 0.999, 1.0, -1.0}) {
        std::vector<std::byte> bytes = scene.bytes;
        std::memcpy(bytes.data() + FrameHeader::kCursorOffset, &cursor, sizeof(double));
        const PictureChange change = changeFrom(scene, bytes);
        EXPECT_FALSE(change.whole) << cursor;
        EXPECT_EQ(change.partCount, 0U) << cursor;
    }
}

TEST_P(PictureChangeOfAScene, DrawsEverythingAtAnotherSizeOrPixelRatio)
{
    const Scene& scene = GetParam();
    DrawnFrame drawn;
    drawn.keep(scene.frame(), scene.view, scene.width, scene.height, scene.ratio);
    const FrameView frame = scene.frame();
    EXPECT_TRUE(
        PictureChange::between(drawn, frame, scene.view, scene.width + 1, scene.height, scene.ratio)
            .whole);
    EXPECT_TRUE(
        PictureChange::between(drawn, frame, scene.view, scene.width, scene.height + 1, scene.ratio)
            .whole);
    EXPECT_TRUE(PictureChange::between(drawn, frame, scene.view, scene.width, scene.height,
                                       scene.ratio * 1.25)
                    .whole);
}

TEST_P(PictureChangeOfAScene, DrawsEverythingWithNoFrameDrawnBefore)
{
    const Scene& scene = GetParam();
    DrawnFrame drawn;
    EXPECT_TRUE(PictureChange::between(drawn, scene.frame(), scene.view, scene.width, scene.height,
                                       scene.ratio)
                    .whole);
    drawn.keep(scene.frame(), scene.view, scene.width, scene.height, scene.ratio);
    drawn.drop();
    EXPECT_TRUE(PictureChange::between(drawn, scene.frame(), scene.view, scene.width, scene.height,
                                       scene.ratio)
                    .whole);
}

INSTANTIATE_TEST_SUITE_P(Scenes, PictureChangeOfAScene, ::testing::ValuesIn(scenesWithTraces()),
                         sceneName);
INSTANTIATE_TEST_SUITE_P(Scenes, PictureChangeOfSeveralTraces,
                         ::testing::ValuesIn(scenesWithSeveralTraces()), sceneName);

class PictureChangeOfATraceView : public ::testing::TestWithParam<ViewChange>
{
};

// The trace view's members the traces are drawn from.
std::vector<ViewChange> viewChangesOfTheTraces()
{
    std::vector<ViewChange> out;
    for (ViewChange& change : viewChanges()) {
        if (change.traces) {
            out.push_back(std::move(change));
        }
    }
    return out;
}

// A setting, a colour or the highlight the traces are drawn from changed under traces that did
// not: the kept traces were drawn the old way, so all are drawn again.
TEST_P(PictureChangeOfATraceView, DrawsEverythingWhenTheTraceViewDiffers)
{
    for (const Scene& scene : scenesWithTraces()) {
        DrawnFrame drawn;
        drawn.keep(scene.frame(), scene.view, scene.width, scene.height, scene.ratio);
        TraceView view = scene.view;
        GetParam().alter(view);
        EXPECT_TRUE(PictureChange::between(drawn, scene.frame(), view, scene.width, scene.height,
                                           scene.ratio)
                        .whole)
            << scene.name;
    }
}

INSTANTIATE_TEST_SUITE_P(Members, PictureChangeOfATraceView,
                         ::testing::ValuesIn(viewChangesOfTheTraces()),
                         [](const ::testing::TestParamInfo<ViewChange>& info) {
                             return info.param.name;
                         });

std::string fieldName(const ::testing::TestParamInfo<FrameHeader::Field>& info)
{
    return std::string(info.param.name);
}

std::optional<std::vector<std::byte>> withFieldAltered(const Scene& scene,
                                                       const FrameHeader::Field& field)
{
    return fieldAltered(scene.bytes, field);
}

class PictureChangeOfAHeaderField : public ::testing::TestWithParam<FrameHeader::Field>
{
};

TEST_P(PictureChangeOfAHeaderField, DrawsEverythingOrNothingAgainByTheFieldsKind)
{
    const FrameHeader::Field& field = GetParam();
    const bool drawnFrom = named(kFieldsTheTracesAreDrawnFrom, field.name);
    const bool ignored = named(kFieldsTheTracesIgnore, field.name);
    ASSERT_NE(drawnFrom, ignored)
        << field.name
        << " is in neither list of this test, or in both: say whether the traces "
           "are drawn from it";
    std::size_t tried = 0;
    for (const Scene& scene : scenesWithTraces()) {
        const auto bytes = withFieldAltered(scene, field);
        if (!bytes) {
            continue;
        }
        const FrameView next = FrameView::read(*bytes).value_or(FrameView{});
        if (drawnFrom && next.pointCount == 0) {
            continue; // No traces left to draw.
        }
        ++tried;
        const PictureChange change = changeFrom(scene, *bytes);
        if (drawnFrom) {
            EXPECT_TRUE(change.whole) << scene.name;
        } else {
            EXPECT_FALSE(change.whole) << scene.name;
            EXPECT_EQ(change.partCount, 0U) << scene.name;
        }
    }
    EXPECT_GT(tried, 0U) << "no scene's frame reads with " << field.name << " altered";
}

INSTANTIATE_TEST_SUITE_P(Fields, PictureChangeOfAHeaderField,
                         ::testing::ValuesIn(FrameHeader::kFields), fieldName);

// A stereo track whose channels are equal, one view shown, and the view switched for another: the
// values are the same and the colour is not.
TEST(PictureChangeTest, DrawsEverythingWhenAViewIsSwitchedForAnotherWithTheSameValues)
{
    std::size_t tried = 0;
    for (const Scene& scene : scenesWithTraces()) {
        const FrameView frame = scene.frame();
        if (frame.views.empty()) {
            continue;
        }
        const auto mask = static_cast<unsigned>(scene.bytes[FrameHeader::kViewsOffset]);
        // Another choice of as many views.
        std::optional<unsigned> other;
        for (unsigned candidate = 1; candidate < (1U << protocol::kChannelViewCount); ++candidate) {
            if (candidate != mask && std::popcount(candidate) == std::popcount(mask)) {
                other = candidate;
                break;
            }
        }
        if (!other) {
            continue;
        }
        std::vector<std::byte> bytes = scene.bytes;
        bytes[FrameHeader::kViewsOffset] = static_cast<std::byte>(*other);
        ++tried;
        EXPECT_TRUE(changeFrom(scene, bytes).whole) << scene.name;
    }
    EXPECT_GT(tried, 0U);
}

// "No value" is NaN, which equals nothing, itself included: a silent lane must not make every
// frame draw everything again.
TEST(PictureChangeTest, TakesAValueThatStaysNoValueForNoChange)
{
    std::size_t tried = 0;
    for (const Scene& scene : scenesWithTraces()) {
        const FrameView frame = scene.frame();
        if (frame.pointCount < 32) {
            continue;
        }
        ++tried;
        Scene silent = scene;
        const float none = std::numeric_limits<float>::quiet_NaN();
        for (std::size_t point = 0; point < frame.pointCount; ++point) {
            for (std::size_t within = 0; within < valuesPerPoint(frame); ++within) {
                setValue(silent.bytes, frame, 0, point, within, none);
            }
        }
        const PictureChange same = changeFrom(silent, silent.bytes);
        EXPECT_FALSE(same.whole) << scene.name;
        EXPECT_EQ(same.partCount, 0U) << scene.name;
        // And a value that becomes a number is a change.
        std::vector<std::byte> sounding = silent.bytes;
        setValue(sounding, frame, 0, frame.pointCount / 2, 0, 0.25f);
        const PictureChange change = changeFrom(silent, sounding);
        EXPECT_FALSE(change.whole) << scene.name;
        EXPECT_EQ(change.partCount, 1U) << scene.name;
    }
    EXPECT_GT(tried, 0U);
}

// A frame with fewer or more views or lanes than the one drawn, or of another length, is another
// picture altogether.
TEST(PictureChangeTest, DrawsEverythingWhenTheFramesHoldDifferentTraces)
{
    const std::vector<Scene> all = scenesWithTraces();
    std::size_t tried = 0;
    for (const Scene& scene : all) {
        for (const Scene& other : all) {
            const FrameView a = scene.frame();
            const FrameView b = other.frame();
            if (blockCount(a) == blockCount(b) && a.pointCount == b.pointCount &&
                a.mode == b.mode) {
                continue;
            }
            if (scene.width != other.width || scene.height != other.height) {
                continue;
            }
            ++tried;
            DrawnFrame drawn;
            drawn.keep(a, scene.view, scene.width, scene.height, scene.ratio);
            EXPECT_TRUE(
                PictureChange::between(drawn, b, scene.view, scene.width, scene.height, scene.ratio)
                    .whole)
                << scene.name << " then " << other.name;
        }
    }
    EXPECT_GT(tried, 0U);
}

} // namespace
} // namespace orizon::editor
