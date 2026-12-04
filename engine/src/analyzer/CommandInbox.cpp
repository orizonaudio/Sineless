#include "analyzer/CommandInbox.h"

#include <algorithm>
#include <cmath>

namespace orizon::engine::analysis {

namespace {

// The narrowest view accepted. The UI zooms to `kMinimumViewSamples` of the span it was shown;
// this only keeps a view's width well above rounding at the longest spans and highest rates.
constexpr double kMinimumViewWidth = 1e-12;

} // namespace

void CommandInbox::setColumns(std::size_t columns)
{
    const std::scoped_lock lock(mutex);
    commands.columns = columns;
}

void CommandInbox::setFrozen(bool frozen)
{
    const std::scoped_lock lock(mutex);
    commands.frozen = frozen;
    if (!frozen) {
        commands.panSeconds = 0.0;
    }
}

void CommandInbox::setPan(double seconds)
{
    const std::scoped_lock lock(mutex);
    commands.panSeconds = std::max(seconds, 0.0);
}

void CommandInbox::setView(double start, double end)
{
    if (!std::isfinite(start) || !std::isfinite(end) || start < 0.0 || end > 1.0 ||
        end - start < kMinimumViewWidth) {
        return;
    }
    const std::scoped_lock lock(mutex);
    commands.viewStart = start;
    commands.viewEnd = end;
}

void CommandInbox::setPreviewFix(bool on)
{
    const std::scoped_lock lock(mutex);
    commands.previewFix = on;
}

void CommandInbox::redraw()
{
    const std::scoped_lock lock(mutex);
    ++commands.redraws;
}

void CommandInbox::arm()
{
    const std::scoped_lock lock(mutex);
    commands.armRequested = true;
}

Commands CommandInbox::take()
{
    const std::scoped_lock lock(mutex);
    Commands taken = commands;
    commands.armRequested = false;
    return taken;
}

} // namespace orizon::engine::analysis
