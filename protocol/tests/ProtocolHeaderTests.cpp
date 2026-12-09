#include "protocol/Protocol.h"

#include <cstddef>
#include <gtest/gtest.h>
#include <set>
#include <string_view>

namespace orizon::protocol {
namespace {

TEST(ProtocolHeader, DescribesEverySettingInIdOrder)
{
    for (std::size_t index = 0; index < kSettings.size(); ++index) {
        EXPECT_EQ(static_cast<std::size_t>(kSettings[index].id), index);
        EXPECT_LE(kSettings[index].minimum, kSettings[index].defaultValue);
        EXPECT_LE(kSettings[index].defaultValue, kSettings[index].maximum);
    }
}

TEST(ProtocolHeader, MatchesTheApprovedSettingsTable)
{
    const auto& triggerSpan = kSettings[static_cast<std::size_t>(SettingId::kTriggerSpan)];
    EXPECT_EQ(triggerSpan.name, "triggerSpan");
    EXPECT_EQ(triggerSpan.defaultValue, 1.0);
    EXPECT_TRUE(triggerSpan.logarithmic);

    const auto& source = kSettings[static_cast<std::size_t>(SettingId::kTriggerSource)];
    EXPECT_EQ(source.kind, SettingKind::kEnum);
    EXPECT_EQ(source.defaultValue, static_cast<double>(ChannelView::kMid));
}

// The table of the header's fields covers the header: in order, each field aligned to its own
// size and after the one before, none past the end, so comparing two headers field by field
// compares every byte a field owns.
TEST(ProtocolHeader, ListsEveryFieldOfTheFrameHeaderInOrder)
{
    std::size_t end = 0;
    std::set<std::string_view> names;
    for (const FrameHeader::Field& field : FrameHeader::kFields) {
        EXPECT_GE(field.offset, end) << field.name;
        EXPECT_LT(field.offset - end, field.size) << field.name << ": only alignment between";
        EXPECT_EQ(field.offset % field.size, 0U) << field.name;
        EXPECT_TRUE(field.size == 1 || field.size == 2 || field.size == 4 || field.size == 8)
            << field.name;
        EXPECT_TRUE(names.insert(field.name).second) << field.name;
        end = field.offset + field.size;
    }
    EXPECT_EQ(end, FrameHeader::kSize);
    EXPECT_EQ(FrameHeader::kFields.front().offset, FrameHeader::kModeOffset);
    EXPECT_EQ(FrameHeader::kFields.back().offset, FrameHeader::kCorrelationOffset);
}

TEST(ProtocolHeader, LaysOutTheFrameHeaderWithNaturalAlignment)
{
    EXPECT_EQ(FrameHeader::kModeOffset, 0u);
    EXPECT_EQ(FrameHeader::kPointCountOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kViewStartOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kViewEndOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kCycleStartOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kCycleSecondsOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kCursorOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kGridColumnOffset % 8, 0u);
    EXPECT_EQ(FrameHeader::kLaneSetOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kFixedGainOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kPanReachOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kInvalidSamplesOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kInvalidLanesOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kSampleRateOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kSpanSecondsOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kReadoutViewOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kTriggerViewOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kTriggerPositionOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kPointsPerSampleOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kCompareLaneOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kNullDepthOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kTruePeakOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kDcOffsetOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kLoudnessOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kCorrelationOffset % 4, 0u);
    EXPECT_EQ(FrameHeader::kSize, 152u);
    EXPECT_EQ(kMatchValues, 3u);
}

TEST(ProtocolHeader, NamesMessageTypesInEnumOrder)
{
    EXPECT_EQ(kMessageTypeNames[static_cast<std::size_t>(MessageType::kSetSetting)], "setSetting");
}

} // namespace
} // namespace orizon::protocol
