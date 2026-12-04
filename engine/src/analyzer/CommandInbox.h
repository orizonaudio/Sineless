#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>

namespace orizon::engine::analysis {

// What the page has asked for, as the analysis takes it at each frame.
struct Commands
{
    std::size_t columns = 0;
    bool frozen = false;
    double panSeconds = 0.0;
    bool armRequested = false;
    double viewStart = 0.0;
    double viewEnd = 1.0;
    bool previewFix = false;
    std::uint64_t redraws = 0;
};

// The page's commands, written from any non-audio thread and taken by the analysis worker
// (Analyzer's setters say what each one means).
class CommandInbox
{
public:
    void setColumns(std::size_t columns);
    // Unfreezing also ends any pan.
    void setFrozen(bool frozen);
    void setPan(double seconds);
    void arm();
    // Out-of-range or reversed values are ignored.
    void setView(double start, double end);
    void setPreviewFix(bool on);
    void redraw();

    // The commands as they stand. A request to arm is taken once.
    Commands take();

private:
    std::mutex mutex;
    Commands commands;
};

} // namespace orizon::engine::analysis
