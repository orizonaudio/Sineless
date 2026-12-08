#pragma once

#include <array>
#include <cstddef>
#include <optional>

namespace orizon::editor {

// The times of a display's vertical blanks, from the moments a thread woke for them (AD-30 on
// Windows). There the wait for a vertical blank gives a wake and no time: the wake is stamped a
// varying while after its blank (a fifth of a millisecond at the median, several at the worst,
// measured), and a frame placed by that stamp moves unevenly. The compositor's own vertical blank
// times are steady, but they follow the primary display, or the fastest one, whichever display the
// window is on. So the grid is fitted to the wakes of the window's own display: a period and one
// point, kept from wake to wake. Each wake is given the grid's time of its own vertical blank and
// of the one after it, which the display clock takes as the time it was called and its target
// (engine::FramePacing): given the wake's own time, the clock would place by it every frame whose
// wake came sooner than its first ones did.
//
// Times are seconds on any one steady clock. One thread.
class WakeGrid
{
public:
    // The wakes whose places against the grid say where it should be, by their median: half a
    // second of them at 60 Hz. Wakes a millisecond or more late were fewer than one in a hundred,
    // so the median is a wake that came promptly. An odd number: the median is one wake's own.
    static constexpr std::size_t kWakesKept = 31;
    // How far the grid moves toward where the wakes put it at each wake: fast enough to follow a
    // period a little off, slow enough that successive targets stay a period apart to within a
    // few hundredths of a millisecond on the wakes recorded.
    static constexpr double kGridPull = 1.0 / 16.0;
    // How far the period moves at each wake, by the same distance: where the wakes keep putting
    // the grid later, the period is too short. Nothing else measures the period, so wakes whose
    // lateness has a pattern cannot bias it, as they bias the steps between them. A quarter of
    // the grid's pull squared: the two then settle together without overshooting.
    static constexpr double kPeriodPull = kGridPull * kGridPull / 4.0;
    // The wakes that only place the grid after a start, before any target is given, so that the
    // first targets are as steady as later ones: the display clock measures its lead from them
    // once and keeps it. A quarter of a second at 60 Hz, before the page has sent its first view.
    static constexpr std::size_t kSeedWakes = 16;
    // How long before a grid point a wake may come and still be that point's: the grid sits where
    // the prompt wakes are, so about half of them come a little before it. A quarter of a period
    // is a millisecond at 240 Hz, five times the spread measured.
    static constexpr double kEarlyShare = 0.25;
    // With no wake for longer than this the grid is placed again, keeping its period: over so many
    // refreshes a period a little off moves the grid further than its pull takes back at once.
    static constexpr double kRestartGapSeconds = 1.0;

    // `nominalHertz`: the display mode's refresh rate.
    explicit WakeGrid(double nominalHertz);

    struct Refresh
    {
        // The grid's time of the wake's own vertical blank.
        double blank = 0.0;
        // And of the one after it.
        double next = 0.0;
    };

    // One wake. Nothing while the grid is being placed after a start, and nothing for a wake that
    // belongs to the vertical blank already given (one that came early). A wake belongs to the
    // latest grid point no later than kEarlyShare of a period after it. So a wake later than the
    // rest of a period is taken for the next vertical blank's, and its own gets no refresh, as
    // when a wake is missed.
    [[nodiscard]] std::optional<Refresh> wake(double seconds);

    // The window is on another display, or its mode changed, or the wait works again after
    // failing: everything starts again from this rate.
    void restart(double nominalHertz);

    // The refresh period in use, in seconds.
    [[nodiscard]] double periodSeconds() const { return period; }

private:
    void startAgain();
    // The median of the kept wakes' distances from `against`, each less the nearest whole number
    // of periods.
    [[nodiscard]] double placeAgainst(double against) const;

    double period;
    std::array<double, kWakesKept> wakes{};
    std::size_t wakeCount = 0;
    std::size_t nextWake = 0;
    // Wakes since the start, up to kSeedWakes.
    std::size_t seeded = 0;
    std::optional<double> lastWake;
    // The grid point of the last vertical blank given a refresh; from the seed until the first.
    // Placed once the seed wakes are in (`seeded` at kSeedWakes).
    double point = 0.0;
};

} // namespace orizon::editor
