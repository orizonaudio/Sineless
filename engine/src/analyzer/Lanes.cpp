#include "analyzer/Lanes.h"

#include "engine/ChannelViews.h"
#include "engine/Sweep.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <utility>

namespace orizon::engine::analysis {

using protocol::ChannelView;
using protocol::SettingId;

namespace {

bool contains(const std::vector<std::uint64_t>& ids, std::uint64_t id)
{
    return std::ranges::find(ids, id) != ids.end();
}

// The channels a lane's image holds. This track's holds its captured channels, which the Meter
// reads Left and Right from: both of a stereo track, whether or not the Meter shows, so that
// switching it on reads the sweep as drawn (an image built for it then would hold only what the
// capture still has); a mono track's one, as its held audio has no other. Another track's holds
// its lane channel alone.
int imageChannelsOf(const Engine& engine, bool own)
{
    return own && engine.inputChannels() > 1 ? CaptureRing::kMaxChannels : 1;
}

} // namespace

Lanes::Lanes(Engine& engine, const InstanceRegistry& registry, const Freeze& freeze, Pacing& pacing,
             SweepPlacer& placer, protocol::BeatSpan& placedSpan)
    : engine(engine), registry(registry), freeze(freeze), pacing(pacing), placer(placer),
      placedSpan(placedSpan)
{}

LaneSet Lanes::laneSet() const
{
    const std::scoped_lock lock(laneMutex);
    return published;
}

TrackList Lanes::trackList() const
{
    const std::scoped_lock lock(laneMutex);
    return publishedTracks;
}

void Lanes::publishLanes(std::vector<LaneLabel> labels, std::vector<TrackEntry> tracks)
{
    const std::scoped_lock lock(laneMutex);
    if (published.id == 0 || published.lanes != labels) {
        published = {.id = published.id + 1, .lanes = std::move(labels)};
    }
    setId = published.id;
    if (publishedTracks.id == 0 || publishedTracks.tracks != tracks) {
        publishedTracks = {.id = publishedTracks.id + 1, .tracks = std::move(tracks)};
    }
}

// The selection is kept with the instance, so that it outlives this analyzer (the editor closed
// and opened again); it is not saved. This track is always shown, whether or not it is asked
// for: selectLanes shows it first and counts the others only.
void Lanes::setShown(const std::vector<std::uint64_t>& ids)
{
    std::vector<std::uint64_t> next;
    for (const std::uint64_t id : ids) {
        if (!contains(next, id)) {
            next.push_back(id);
        }
    }
    engine.setShown(std::move(next));
}

// The tracks of the multi-track view: this instance's own and the others it shows, in the host's
// order, at most kMaxShownTracks (the Compare view adds one lane, their sum). Publishes their
// labels and the list of every instance, keeps each lane's state across frames, and holds each
// lane's audio while frozen.
// Returns the own lane's serial.
std::uint64_t Lanes::select(const Settings& settings)
{
    // The counts are read before what they count, so that a change landing between the two is
    // seen at the next step (Engine::trackInfoVersion).
    const ChosenFrom from{.instances = registry.stamp(),
                          .ownTrack = engine.trackInfoVersion(),
                          .shown = engine.shownVersion()};
    if (chosenFrom != from) {
        choose(from);
    }
    keepUp(settings);
    return ownLane;
}

void Lanes::choose(ChosenFrom from)
{
    std::vector<Member> members = registry.members();
    auto own = std::ranges::find_if(
        members, [&](const Member& member) { return member.engine.get() == &engine; });
    if (own == members.end()) {
        // Not registered (a host without the registry entry): show this track alone. The
        // analyzer never outlives its engine, so the reference needs no ownership.
        members.insert(members.begin(),
                       {.engine = std::shared_ptr<Engine>(std::shared_ptr<Engine>(), &engine),
                        .track = engine.trackInfo(),
                        .serial = 0});
        own = members.begin();
    }
    const std::uint64_t ownSerial = own->serial;

    // The tracks shown: this one, and the others asked for, in the host's order. An instance
    // that went away leaves the selection, so that one the host brings back (a new instance, with
    // a new id) is not shown unasked. At most kMaxShownTracks: the editor asks for no more, and a
    // selection that has more (asked by an older page) is cut to the first ones.
    std::vector<std::uint64_t> live;
    live.reserve(members.size());
    for (const Member& member : members) {
        live.push_back(member.serial);
    }
    engine.keepShown(live);
    // What keepShown forgot is this choice's own doing, not a reason to choose again.
    from.shown = engine.shownVersion();
    const std::vector<std::uint64_t> asked = engine.shown();
    std::vector<TrackEntry> tracks;
    tracks.reserve(members.size());
    std::size_t others = 0;
    for (const Member& member : members) {
        const bool isOwn = member.serial == ownSerial;
        const bool shown =
            isOwn || (contains(asked, member.serial) && others < kMaxShownTracks - 1);
        if (shown && !isOwn) {
            ++others;
        }
        tracks.push_back({.label = {.id = member.serial,
                                    .name = member.track.name,
                                    .colour = member.track.colour,
                                    .own = isOwn,
                                    .instance = member.instance},
                          .shown = shown});
    }
    std::vector<LaneLabel> labels;
    labels.reserve(others + 1);
    for (const TrackEntry& track : tracks) {
        if (track.shown) {
            labels.push_back(track.label);
        }
    }
    publishLanes(std::move(labels), tracks);

    // Lanes there were before this call (none outside the multi-track view, which frees them):
    // only then is a new lane a track shown while this view was frozen.
    const bool hadLanes = !lanes.empty();
    std::map<std::uint64_t, std::unique_ptr<Lane>> next;
    laneOrder.clear();
    for (std::size_t index = 0; index < members.size(); ++index) {
        Member& member = members[index];
        if (!tracks[index].shown) {
            continue;
        }
        const auto found = lanes.find(member.serial);
        const bool isNew = found == lanes.end();
        auto lane = isNew ? std::make_unique<Lane>(
                                imageChannelsOf(*member.engine, member.serial == ownSerial))
                          : std::move(found->second);
        lane->engine = std::move(member.engine);
        if (freeze.frozen() && isNew && hadLanes && member.serial != ownSerial) {
            // Shown while frozen: its audio was not held at the freeze, and what it has now is
            // from later, so its lane stays empty until the display resumes (FR-6).
            lane->heldNothing = true;
        }
        laneOrder.push_back(member.serial);
        next.insert_or_assign(member.serial, std::move(lane));
    }
    lanes = std::move(next);
    ownLane = ownSerial;
    chosenFrom = from;
}

void Lanes::keepUp(const Settings& settings)
{
    const bool synced =
        settings.enumValue<protocol::TimeBase>(SettingId::kTimeBase) == protocol::TimeBase::kBeats;
    for (const std::uint64_t serial : laneOrder) {
        std::unique_ptr<Lane>& lane = lanes.at(serial);
        const bool isOwn = serial == ownLane;
        // A lane whose image holds another channel count (the track's channels changed) starts
        // over, once live: frozen, it keeps showing the audio held.
        if (const int channels = imageChannelsOf(*lane->engine, isOwn);
            !freeze.frozen() && lane->image.channels() != channels) {
            auto fresh = std::make_unique<Lane>(channels);
            fresh->engine = std::move(lane->engine);
            lane = std::move(fresh);
        }
        const CaptureRing& ring = lane->engine->captureRing();
        if (!freeze.frozen()) {
            lane->heldNothing = false;
        }
        if (freeze.frozen() && !lane->hold.held() && !lane->heldNothing) {
            // This track's holds every channel, so that a channel chosen while frozen is drawn
            // from it, and its lane's image, which holds both channels of a stereo track, can be
            // built from it: in Beats, and in Trigger and Free too (where its lane reads the
            // HoldBuffer), for Beats chosen while frozen. Another track's holds its lane channel
            // alone.
            const bool allChannels = isOwn;
            // A live Beats lane is held where it was placed at the paced playhead (each step
            // places it), as Single's sweep is (freeze); not paced, to its newest audio.
            const std::optional<std::uint64_t> placed =
                synced && lane->window && pacing.paced() ? std::optional(lane->end) : std::nullopt;
            if (lane->hold.capture(*lane->engine, laneView(*lane, laneChannel(settings)),
                                   frozenLength(ring, lane->engine->sampleRate(), synced, true),
                                   scratch, allChannels, placed) &&
                synced) {
                lane->hold.placeBy(placer.clockAt(lane->engine->timeline(), lane->hold.endIndex(),
                                                  lane->hold.clock()));
                catchUpToHold(*lane, settings);
            }
        } else if (!freeze.frozen() && lane->hold.held()) {
            lane->hold.release();
        }
    }
}

ChannelView Lanes::laneChannel(const Settings& settings)
{
    return settings.enumValue<ChannelView>(SettingId::kLaneChannel);
}

ChannelView Lanes::ownLaneView(const Settings& settings) const
{
    return engine.inputChannels() < 2 ? ChannelView::kLeft : laneChannel(settings);
}

ChannelView Lanes::laneView(const Lane& lane, ChannelView channel)
{
    return lane.engine->inputChannels() < 2 ? ChannelView::kLeft : channel;
}

bool Lanes::place(const Settings& settings, protocol::BeatSpan span, bool settingsChanged)
{
    placedSpan = span;
    bool fresh = false;
    const ChannelView channel = laneChannel(settings);
    // The own lane first: the others take its length.
    std::vector<std::uint64_t> order{ownLane};
    std::ranges::copy_if(laneOrder, std::back_inserter(order),
                         [&](std::uint64_t serial) { return serial != ownLane; });
    for (const std::uint64_t serial : order) {
        Lane& lane = *lanes.at(serial);
        const CaptureRing& ring = lane.engine->captureRing();
        const std::uint64_t end =
            serial == ownLane ? pacing.sweepEdge(span) : laneSweepEdge(lane, *lanes.at(ownLane));
        if (end != lane.end || !lane.window || settingsChanged) {
            const double rate = lane.engine->sampleRate();
            const auto placeIn = [&](const SweepWindow& placed) {
                return lane.image.update(ring, placed, false, lane.engine->inputChannels(),
                                         sharedLength(serial, placed), laneView(lane, channel));
            };
            const auto sweep =
                placer.windowTo(lane.image, ring, lane.engine->timeline(), end,
                                lane.engine->timeline().latest(), rate, span, true, placeIn);
            const std::uint64_t length = sweep ? sharedLength(serial, *sweep) : 0;
            // Rebuilt only to take the shared length; otherwise the image keeps its own through
            // small changes.
            const bool adopt =
                sweep && length != sweep->sampleCount && lane.image.length() != length;
            if (sweep && lane.image.update(ring, *sweep, adopt, lane.engine->inputChannels(),
                                           length, laneView(lane, channel))) {
                lane.window = sweep;
                fresh = true;
            }
            lane.end = end;
        }
    }
    return fresh;
}

// Where another track's lane is placed to: where this track's playhead stands, in the lane's
// capture, so the lanes' playheads move together though each track's blocks arrive at their own
// moments; never past the lane's audio, nor back. The two captures started at different moments,
// so the same audio has indices a constant apart, measured from the tracks' musical stamps
// (AD-15). A measurement more than a millisecond off means one track has seen a transport jump
// the other has not yet: it is taken only when it lasts (the offset itself changed, as when a
// track's processing restarted). Any rates: this track's indices are scaled to the lane's. The
// lane's newest sample while this track's blocks have stopped, or until both have played with a
// position.
std::uint64_t Lanes::laneSweepEdge(Lane& lane, const Lane& own)
{
    const std::uint64_t newest = lane.engine->captureRing().endIndex();
    const double rate = lane.engine->sampleRate();
    const MusicalStamp ownLatest = own.engine->timeline().latest();
    const MusicalStamp laneLatest = lane.engine->timeline().latest();
    // Each lane follows its own newest audio while this track's blocks have stopped (its playhead
    // then stands still: nothing to map from; before its clock locks, or while a short sweep is
    // unpaced, its playhead is its newest audio, which maps as well), and until both have played
    // with a host position: before that, each timeline runs on from where it started, so
    // positions do not say which audio was played together. After it, also while stopped, every
    // clock runs on from the same last position (AD-15).
    if (pacing.stalled() || !LaneMapping::known(ownLatest, laneLatest)) {
        lane.mapping.forget();
        return newest;
    }
    // At any rates (a track in an oversampled FX chain runs at a multiple of the others'): this
    // track's indices count at its rate, so they are scaled to the lane's before the offset,
    // which is in the lane's samples, is added.
    const double ownRate = own.engine->sampleRate();
    const double scale = rate / ownRate;
    const std::int64_t mapped =
        lane.mapping.sweepIndex(ownLatest, laneLatest, ownRate, rate, own.end);
    // A lane whose audio has not arrived as far as this track's playhead (its blocks come later)
    // stops at its newest sample; the delay rises to cover it, and stays where the lane needs it,
    // so the lanes stay together. Not for a track whose blocks stopped (suspended or bypassed): it
    // would hold every lane back by the largest delay.
    const auto laneBlock = lane.engine->blockStamp().latest();
    if (laneBlock && !pacing.stopped(laneBlock->nanos)) {
        // The shortfall in this track's samples, which the delay counts (negative: to spare).
        pacing.coverShortfall(static_cast<double>(mapped - static_cast<std::int64_t>(newest)) /
                              scale);
    }
    const auto edge = static_cast<std::uint64_t>(std::max<std::int64_t>(mapped, 0));
    return std::clamp(edge, std::min(lane.end, newest), newest);
}

// Lanes are drawn on the own lane's grid, so their sweeps must hold as many samples. A tempo
// change reaches each track's clock at a slightly different moment, and each image keeps its
// length through small changes (see sweepLengthsSimilar), so on their own the lengths would part
// and stay apart. A lane's image takes the own image's length when its sweep is within that
// tolerance of it, and the sweep's own length otherwise.
std::uint64_t Lanes::sharedLength(std::uint64_t serial, const SweepWindow& sweep) const
{
    const auto found = lanes.find(ownLane);
    if (serial == ownLane || found == lanes.end()) {
        return sweep.sampleCount;
    }
    // Within a sample too: a short sweep's image keeps no drift of its own, but its lane would
    // stay blank for being one sample off this track's.
    const std::uint64_t ownLength = found->second->image.length();
    const std::uint64_t apart =
        std::max(sweep.sampleCount, ownLength) - std::min(sweep.sampleCount, ownLength);
    return ownLength != 0 && (apart <= 1 || sweepLengthsSimilar(sweep.sampleCount, ownLength))
               ? ownLength
               : sweep.sampleCount;
}

// The lanes were last placed a frame before the freeze, which holds the audio up to its moment:
// what the hold has since is placed too, so that a frozen sweep ends, and its playhead stands,
// where the hold does. On the span the lanes were drawn with, also when another is chosen at the
// same moment: it is then cropped or rebuilt from them as drawn.
void Lanes::catchUpToHold(Lane& lane, const Settings& settings)
{
    const std::uint64_t length = lane.image.length();
    if (length == 0 || !lane.window) {
        return;
    }
    // Through the positions not yet reached, as live: audio is placed where it was played.
    const double rate = lane.hold.sampleRate();
    const auto placeIn = [&](const SweepWindow& placed) {
        return lane.image.update(lane.hold, placed, false, lane.hold.channels(), length,
                                 laneView(lane, laneChannel(settings)));
    };
    const auto held =
        placer.windowTo(lane.image, lane.hold, lane.engine->timeline(), lane.hold.endIndex(),
                        lane.hold.clock(), rate, placedSpan, false, placeIn);
    if (!held) {
        return;
    }
    if (placeIn(*held)) {
        lane.window = held;
    }
}

// Frozen, a span cropped from the lanes, over [start, end) of the own lane's image: each lane
// still filling in shows that span rebuilt from its held audio (see showHeldPart); a whole lane
// keeps the crop, with all it drew. True if any lane's part changed.
bool Lanes::showFrozenParts(protocol::BeatSpan span, double start, double end,
                            const Settings& settings)
{
    const auto count = static_cast<double>(lanes.at(ownLane)->image.length());
    const auto first = static_cast<std::uint64_t>(std::llround(start * count));
    const auto last = static_cast<std::uint64_t>(std::llround(end * count));
    bool changed = false;
    for (const auto& [serial, lane] : lanes) {
        if (!lane->hold.held() || static_cast<double>(lane->image.length()) != count) {
            changed = changed || lane->image.hasPart();
            lane->image.clearPart();
            continue;
        }
        changed = showHeldPart(lane->image, lane->hold, lane->hold.clock(), lane->hold.endIndex(),
                               lane->hold.sampleRate(), span, lane->hold.channels(),
                               laneView(*lane, laneChannel(settings)), first, last) ||
                  changed;
    }
    return changed;
}

} // namespace orizon::engine::analysis
