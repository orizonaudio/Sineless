#pragma once

#include "engine/Engine.h"
#include "protocol/Protocol.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace orizon::engine {

// One instance in the process, as the multi-track view sees it.
struct Member
{
    std::shared_ptr<Engine> engine; // Kept alive while the member is held.
    TrackInfo track;
    std::uint64_t serial = 0; // Creation order within the process, from 1.
    // Its number among the instances on its track (sameTrack), from 1 in creation order; 0 for a
    // track's only instance, which needs none.
    std::uint32_t instance = 0;
};

// Whether two instances are on one host track, as far as the host tells: the same track position
// where it gives both one (a track renamed between two reports is still that track); the same
// name, not empty, where it gives neither a position (an Audio Unit host gives only the name, so
// two tracks named alike count as one there). Hosts do not say where in a track's chain an
// instance sits.
[[nodiscard]] bool sameTrack(const TrackInfo& first, const TrackInfo& second);

// The Sineless instances of this process, so that one instance's editor can show the others.
// It holds weak references: an instance that ends disappears even if it was not removed, and a
// member already handed out stays valid until its holder lets go. Each build of the plugin has
// its own registry, so instances of different versions never see each other.
//
// Non-audio threads only.
class InstanceRegistry
{
public:
    // The registry of this plugin module.
    static InstanceRegistry& shared();

    void add(const std::shared_ptr<Engine>& engine);
    void remove(const Engine& engine);

    // The live instances: tracks with a host position first, in that order, then the others in
    // creation order; each with its number among the instances on its track.
    [[nodiscard]] std::vector<Member> members() const;

    // What members() answers from, as counts: equal to an earlier one, members() would answer as
    // it did then. For a reader that keeps what it made of the members (the multi-track view's
    // lanes) to know when to ask again, at the cost of a lock and a count an instance, with no
    // name copied and nothing allocated. Read before members(): a change that lands between the
    // two is then seen at the next read.
    struct Stamp
    {
        std::uint64_t changes = 0;       // Instances added and removed, ever.
        std::size_t alive = 0;           // Those that have not ended (one may end unremoved).
        std::uint64_t trackVersions = 0; // The sum of their track infos' versions.

        bool operator==(const Stamp&) const = default;
    };
    [[nodiscard]] Stamp stamp() const;

private:
    struct Entry
    {
        std::weak_ptr<Engine> engine;
        std::uint64_t serial = 0;
    };

    mutable std::mutex mutex;
    std::vector<Entry> entries;
    std::uint64_t nextSerial = 1;
    std::uint64_t changes = 0;
};

} // namespace orizon::engine
