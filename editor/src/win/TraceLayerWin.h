#pragma once

#include "editor/TraceLayerCore.h"
#include "editor/TraceView.h"
#include "engine/FramePacing.h"

#include <memory>
#include <optional>

// A window's handle, as <windows.h> declares it: the header takes none of that file's settings from
// whoever includes it.
// NOLINTNEXTLINE(bugprone-reserved-identifier,readability-identifier-naming): the SDK's name.
struct HWND__;
using HWND = HWND__*;

namespace orizon::editor {

// Where the layer's window and picture go for a container of a given size. The picture is the
// page's screen inside its border, on the device pixels the page's browser puts it at, which are
// not the CSS rectangle (ScreenRect) times the scale where the scale is not a whole number: the
// browser makes the border a whole number of device pixels, lays the page out in a viewport of a
// whole number of CSS pixels, and snaps each edge on its own. The window is the smallest box of
// whole container units around the picture, which sits inside it at an offset in device pixels.
// Under a DPI-unaware host the container's units are not device pixels: the compositor magnifies
// what is drawn in the window, so the layer's root visual is scaled by the units a device pixel
// to undo it.
struct LayerBox
{
    // The window, in the container's units.
    int x = 0;
    int y = 0;
    int width = 1;
    int height = 1;
    // The picture, in device pixels, and where it starts inside the window.
    int pixelsWide = 1;
    int pixelsHigh = 1;
    float offsetX = 0.0F;
    float offsetY = 0.0F;
    // The container's units for each device pixel: the root visual's scale.
    double unitsPerPixel = 1.0;
    // The radius of the screen's corners inside its border, in device pixels.
    float cornerRadius = 0.0F;
    // Device pixels for each CSS pixel of the page.
    double pixelRatio = 1.0;
    // Whether the screen is taller than the page's toolbar and status bar leave room for.
    bool visible = false;
};
// `width`: the container's width in its own units; `pixelsWide`, `pixelsHigh`: its size in device
// pixels; `scale`: the container's units for each CSS pixel.
[[nodiscard]] LayerBox layerBox(int width, int pixelsWide, int pixelsHigh, double scale);

// The traces drawn natively on Windows (AD-30): a Direct3D picture in a child window of the
// editor's container, below the transparent page, at the page's screen rectangle. A thread waits
// for the display's vertical blanks; the render thread gives each wake to the grid of vertical
// blanks (WakeGrid), runs the sequence every native layer runs (TraceLayerCore) and presents the
// picture through a composition swap chain. No step passes through the host's main thread or
// through WebView2.
//
// Hidden, and not called, until the page has sent a trace view, while the page is hidden, while
// the editor is not on screen and while the screen is shorter than the chrome. A removed or reset
// graphics device is made again and the layer goes on; native drawing is lost only when making
// it has failed for kFailureSecondsBeforeLost, when graphics memory is refused, or when the layer's
// window or composition cannot be made at all: it then reports once.
class TraceLayerWin
{
public:
    using Hooks = TraceLayerCore::Hooks;
    using Stats = TraceLayerCore::Stats;

    // How long a picture waits for the swap chain's slot after its vertical blank. The slot comes
    // free a fifth of a millisecond after the wake at the median, 0.8 ms at the 99th percentile
    // and 3.7 ms at the most measured; with 2 ms a picture found none once in two minutes.
    static constexpr double kSlotWaitSeconds = 0.002;
    // Draws failing for this long stop native drawing: time for the device to be made again
    // after a reset. After a forced reset of an integrated graphics device the pictures stopped
    // for 6.6 s with no draw failing (no slot came), then came and went for 2.4 s more, the
    // longest of those stops 0.6 s (one run, 2026-12-08): twice that whole unsettled stretch.
    static constexpr double kFailureSecondsBeforeLost = 5.0;

    virtual ~TraceLayerWin() = default;
    TraceLayerWin(const TraceLayerWin&) = delete;
    TraceLayerWin& operator=(const TraceLayerWin&) = delete;

    // UI thread. In `container`, at the bottom of its children, so below the page. `pacing` and
    // the hooks' targets must outlive it: destroying it stops every call before it returns.
    static std::unique_ptr<TraceLayerWin> create(HWND container, engine::FramePacing& pacing,
                                                 Hooks hooks);

    // UI thread. The page's newest trace view (the first since the page was shown shows the
    // layer).
    virtual void setTraceView(const TraceView& view) = 0;
    // UI thread. The container's size in its own units, and those units for each CSS pixel.
    virtual void layout(int width, int height, double scale) = 0;
    // UI thread. The page was shown or hidden (loaded, or gone after its process ended).
    virtual void setPageShown(bool shown) = 0;
    // UI thread. Whether the editor's window is on screen.
    virtual void setOnScreen(bool onScreen) = 0;
    // Native drawing stopped for good. Any thread.
    [[nodiscard]] virtual bool lost() const = 0;

    // For tests.
    [[nodiscard]] virtual HWND window() const = 0;
    [[nodiscard]] virtual Stats statsForTesting() const = 0;
    [[nodiscard]] virtual LayerBox boxForTesting() const = 0;
    // The display the layer waits on, as a count of the times it has changed, and its rate.
    [[nodiscard]] virtual double displayHertzForTesting() const = 0;
    // The next present fails as a removed device does.
    virtual void removeDeviceForTesting() = 0;
    // While set, the renderer is refused the memory it makes its buffers and coverage targets
    // from, as Direct3D refuses it to a device short of memory, and to a removed one.
    virtual void refuseGraphicsMemoryForTesting(bool refuse) = 0;
    // While set, the device says it was removed when asked, as after a driver update or a reset.
    virtual void reportDeviceRemovedForTesting(bool removed) = 0;
    // The pictures the renderer could not draw.
    [[nodiscard]] virtual int rendererFailuresForTesting() const = 0;
    // The editor is on another display from now on, one of this rate: as when its window is
    // dragged to another monitor.
    virtual void moveToDisplayForTesting(double hertz) = 0;
    // The times the thread that waits for the vertical blanks has come round.
    [[nodiscard]] virtual std::uint64_t wakesForTesting() const = 0;
    // Whether the display gives vertical blanks to wait for, so that refreshes are on their grid.
    [[nodiscard]] virtual bool followsVerticalBlanksForTesting() const = 0;
    // While set, the device cannot be made (again).
    virtual void failDeviceCreationForTesting(bool fail) = 0;
    // The next `draws` pictures find the swap chain's slot not free in time.
    virtual void holdSlotForTesting(int draws) = 0;
    // The wait for the vertical blank from now on: as the display gives it (none), returning at
    // once (true: a display asleep or gone), or failing (false).
    virtual void faultVerticalBlankWaitForTesting(std::optional<bool> returnsAtOnce) = 0;
    // Layers made from now on cannot make their window's composition tree, as a system that
    // refuses it: native drawing never starts.
    static void failStartForTesting(bool fail);
    // Layers made from now on draw on the software device, whatever the machine has.
    static void useSoftwareDevicesForTesting(bool software);

protected:
    TraceLayerWin() = default;
};

} // namespace orizon::editor
