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

// A zoomed-in view marks each sample with a dot wider than the line. A user sees the dot of a
// sample that changed drawn whole, and the dot it had before gone: the stretch drawn again reaches
// as far as the dot does, with its points packed closer than the dot is wide (a thick line, as on
// a display at twice the scale).
TEST(PictureChangeTest, HoldsAChangedSamplesDot)
{
    std::size_t tried = 0;
    for (Scene scene : scenesWithTraces()) {
        scene.view.lineWidth = 3.0;
        const FrameView frame = scene.frame();
        const TraceLine line =
            traceLine(frame, tracePlacement(frame, scene.view.view), scene.view.traceShape,
                      scene.view.lineWidth, static_cast<double>(scene.width));
        if (line.dotEvery <= 0 || scene.view.traceShape == protocol::TraceShape::kFilled) {
            continue;
        }
        SCOPED_TRACE(scene.name);
        const auto every = static_cast<std::size_t>(line.dotEvery);
        const std::size_t sample = frame.pointCount / 2 / every * every;
        const PictureChange change =
            changeFrom(scene, pointsAltered(scene.bytes, sample, sample + 1));
        ASSERT_FALSE(change.whole);
        ASSERT_EQ(change.partCount, 1U);
        // The dot's radius, half the line around it, and the half pixel its edge fades over.
        const double reach =
            protocol::kSampleDotRadius * scene.view.lineWidth + scene.view.lineWidth / 2.0 + 0.5;
        const double centre = pixelOf(scene, frame, static_cast<double>(sample));
        EXPECT_LE(static_cast<double>(change.parts[0].left), std::floor(centre - reach));
        EXPECT_GE(static_cast<double>(change.parts[0].right), std::ceil(centre + reach));
        ++tried;
    }
    EXPECT_GT(tried, 0U);
}

// A scene's columns silent over their first half and sounding over the second, in every trace: a
// track that starts playing part of the way across a sweep.
std::vector<std::byte> soundingAfterSilence(const Scene& scene)
{
    std::vector<std::byte> bytes = scene.bytes;
    const FrameView frame = scene.frame();
    const std::size_t count = frame.pointCount;
    for (std::size_t block = 0; block < blockCount(frame); ++block) {
        for (std::size_t point = 0; point < count; ++point) {
            setValue(bytes, frame, block, point, 0, point < count / 2 ? 0.0f : -0.25f);
            setValue(bytes, frame, block, point, 1, point < count / 2 ? 0.0f : 0.25f);
        }
    }
    return bytes;
}

// The same with silence over the points [first, end) too.
std::vector<std::byte> silentOver(const std::vector<std::byte>& from, std::size_t first,
                                  std::size_t end)
{
    std::vector<std::byte> bytes = from;
    const FrameView frame = FrameView::read(from).value_or(FrameView{});
    for (std::size_t block = 0; block < blockCount(frame); ++block) {
        for (std::size_t point = first; point < end; ++point) {
            setValue(bytes, frame, block, point, 0, 0.0f);
            setValue(bytes, frame, block, point, 1, 0.0f);
        }
    }
    return bytes;
}

// Silence is the same bits wherever it is. A track that sounded and falls silent has changed there
// all the same, however much silence the frame before held elsewhere: a user sees the old trace
// go, from where the silence starts to where it ends. Over columns (a low and a high each), at
// the start of what sounded and at its end.
TEST(PictureChangeTest, FindsWhereATraceFellSilentBesideSilence)
{
    std::size_t tried = 0;
    for (Scene scene : scenesWithTraces()) {
        const FrameView frame = scene.frame();
        const std::size_t count = frame.pointCount;
        if (frame.mode != protocol::FrameMode::kMinMax || count < 240) {
            continue;
        }
        SCOPED_TRACE(scene.name);
        scene.bytes = soundingAfterSilence(scene);
        const std::size_t third = count / 3;
        {
            SCOPED_TRACE("silent from where it began to sound");
            const PictureChange change =
                changeFrom(scene, silentOver(scene.bytes, count / 2, count / 2 + third));
            EXPECT_TRUE(change.whole || change.partCount == 1);
            expectHolds(scene, change, count / 2, count / 2 + third);
        }
        {
            SCOPED_TRACE("silent to the end");
            const PictureChange change =
                changeFrom(scene, silentOver(scene.bytes, count - third, count));
            EXPECT_TRUE(change.whole || change.partCount == 1);
            expectHolds(scene, change, count - third, count);
        }
        ++tried;
    }
    EXPECT_GT(tried, 0U);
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
    const bool rolledBy = field.name == kFieldTheTracesRollBy;
    ASSERT_EQ(static_cast<int>(drawnFrom) + static_cast<int>(ignored) + static_cast<int>(rolledBy),
              1)
        << field.name
        << " is in none of this test's lists, or in two: say whether the traces "
           "are drawn from it";
    std::size_t tried = 0;
    for (const Scene& scene : scenesWithTraces()) {
        if (rolledBy) {
            // On the grid, then three columns on with the same values in the same places: a roll
            // that finds every point changed, or (a flat trace) a roll that is right.
            Scene rolling = scene;
            rolling.bytes = onGrid(scene.bytes, 1000.0);
            ++tried;
            const PictureChange change = changeFrom(rolling, onGrid(scene.bytes, 1003.0));
            EXPECT_TRUE(change.whole || change.rolled > 0) << scene.name;
            continue;
        }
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

// The scenes a roll can be drawn in: columns, one a pixel, the frame's range the trace view's.
std::vector<Scene> scenesThatRoll()
{
    std::vector<Scene> out;
    for (Scene& scene : scenesWithTraces()) {
        const FrameView frame = scene.frame();
        if (frame.mode == protocol::FrameMode::kMinMax && frame.pointCount == scene.width &&
            frame.pointCount >= 64 && frame.viewStart == scene.view.view.start &&
            frame.viewEnd == scene.view.view.end) {
            scene.bytes = onGrid(scene.bytes, 5000.0);
            out.push_back(std::move(scene));
        }
    }
    return out;
}

class PictureChangeOfARoll : public ::testing::TestWithParam<Scene>
{
};

// In Free the traces move left as audio arrives: a user sees the kept traces move by exactly the
// columns that came in, the new columns drawn at the right, and no seam at the left edge, whose
// first column has lost the neighbour it was joined to.
TEST_P(PictureChangeOfARoll, MovesTheKeptTracesAndDrawsBothEdgesAgain)
{
    const Scene& scene = GetParam();
    const std::size_t count = scene.frame().pointCount;
    for (const std::size_t shift : {std::size_t{1}, std::size_t{12}, count / 8}) {
        SCOPED_TRACE("a roll by " + std::to_string(shift));
        const PictureChange change = changeFrom(scene, rolledOn(scene.bytes, shift));
        ASSERT_FALSE(change.whole);
        EXPECT_EQ(change.rolled, shift);
        ASSERT_EQ(change.partCount, 2U);
        const PictureChange::Part& left = change.parts[0];
        const PictureChange::Part& right = change.parts[1];
        EXPECT_EQ(left.left, 0U);
        EXPECT_GE(left.right, 1U);
        EXPECT_LT(left.right, scene.width / 4);
        EXPECT_EQ(left.first, 0U);
        // The new columns, and the last kept one, which is now joined to the first of them.
        EXPECT_EQ(right.right, scene.width);
        EXPECT_LT(right.left, scene.width - shift);
        EXPECT_GT(right.left, scene.width / 2);
        EXPECT_LE(right.first, count - shift - 1);
        EXPECT_EQ(right.first + right.count, count);
    }
}

// A window wider than the most columns a frame has draws each column over more than one pixel: the
// kept traces move by the columns' width in pixels, not by their number.
TEST_P(PictureChangeOfARoll, MovesTheKeptTracesByTheColumnsWidthInPixels)
{
    Scene wide = GetParam();
    wide.width *= 2;
    for (const std::size_t shift : {std::size_t{1}, std::size_t{12}}) {
        SCOPED_TRACE("a roll by " + std::to_string(shift));
        const PictureChange change = changeFrom(wide, rolledOn(wide.bytes, shift));
        ASSERT_FALSE(change.whole);
        EXPECT_EQ(change.rolled, 2 * shift);
        ASSERT_EQ(change.partCount, 2U);
        EXPECT_EQ(change.parts[0].left, 0U);
        EXPECT_EQ(change.parts[1].right, wide.width);
        EXPECT_LT(change.parts[1].left, wide.width - 2 * shift);
    }
}

// A lane that changed elsewhere while the picture rolled (Compare's sum joining a track over a
// few frames): the part drawn again reaches back to it.
TEST_P(PictureChangeOfARoll, DrawsAgainWhatElseChangedWhileItRolled)
{
    const Scene& scene = GetParam();
    const std::size_t count = scene.frame().pointCount;
    const std::size_t shift = 5;
    const std::size_t altered = count / 2;
    const PictureChange change =
        changeFrom(scene, pointsAltered(rolledOn(scene.bytes, shift), altered, altered + 1));
    ASSERT_FALSE(change.whole);
    EXPECT_EQ(change.rolled, shift);
    ASSERT_EQ(change.partCount, 2U);
    EXPECT_LE(change.parts[1].left, altered);
    EXPECT_LE(change.parts[1].first, altered - 1);
    EXPECT_EQ(change.parts[1].right, scene.width);
}

// What is no roll is drawn afresh: the kept traces cannot be moved to where these are.
TEST_P(PictureChangeOfARoll, DrawsEverythingWhereTheKeptTracesCannotBeMoved)
{
    const Scene& scene = GetParam();
    const std::size_t count = scene.frame().pointCount;
    const double column = gridColumnOf(scene.bytes);
    const double none = std::numeric_limits<double>::quiet_NaN();
    // So far that the two edges' parts meet, and as far as the picture is wide or further.
    EXPECT_TRUE(changeFrom(scene, rolledOn(scene.bytes, count - 1)).whole);
    EXPECT_TRUE(changeFrom(scene, onGrid(scene.bytes, column + static_cast<double>(count))).whole);
    EXPECT_TRUE(
        changeFrom(scene, onGrid(scene.bytes, column + static_cast<double>(count) * 3.0)).whole);
    // Backwards, and by a part of a column.
    EXPECT_TRUE(changeFrom(scene, onGrid(scene.bytes, column - 4.0)).whole);
    EXPECT_TRUE(changeFrom(scene, onGrid(rolledOn(scene.bytes, 4), column + 4.5)).whole);
    // By columns that are not a whole number of pixels together: a picture a pixel wider than the
    // frame has columns (a frame made for the size the window had a moment ago).
    Scene wider = scene;
    wider.width += 1;
    EXPECT_TRUE(changeFrom(wider, rolledOn(scene.bytes, 7)).whole);
    // Onto the grid, and off it.
    EXPECT_TRUE(changeFrom(scene, onGrid(scene.bytes, none)).whole);
    Scene off = scene;
    off.bytes = onGrid(scene.bytes, none);
    EXPECT_TRUE(changeFrom(off, scene.bytes).whole);
    // With the frame's range not the trace view's window, as for a refresh while a zoom settles:
    // a column is then not a pixel.
    Scene zoomed = scene;
    zoomed.view.view.end = scene.view.view.end - (scene.view.view.end - scene.view.view.start) / 4;
    EXPECT_TRUE(changeFrom(zoomed, rolledOn(scene.bytes, 4)).whole);
}

// A free-running frame made before a column's worth of audio has come in is on the same column of
// its grid: nothing rolls, and what changed is found where it is.
TEST_P(PictureChangeOfARoll, ComparesInPlaceAFrameOnTheSameColumn)
{
    const Scene& scene = GetParam();
    const std::size_t count = scene.frame().pointCount;
    const PictureChange same = changeFrom(scene, scene.bytes);
    EXPECT_FALSE(same.whole);
    EXPECT_EQ(same.rolled, 0U);
    EXPECT_EQ(same.partCount, 0U);
    const PictureChange change =
        changeFrom(scene, pointsAltered(scene.bytes, count / 2, count / 2 + 1));
    EXPECT_FALSE(change.whole);
    EXPECT_EQ(change.rolled, 0U);
    EXPECT_EQ(change.partCount, 1U);
}

INSTANTIATE_TEST_SUITE_P(Scenes, PictureChangeOfARoll, ::testing::ValuesIn(scenesThatRoll()),
                         sceneName);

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
