// windows.h first: the other Windows headers depend on it.
// clang-format off
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
// clang-format on

#include "TraceLayerWin.h"

#include "D3D11TraceRenderer.h"
#include "WinModule.h"
#include "editor/WakeGrid.h"
#include "protocol/Protocol.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <d3d11.h>
#include <dcomp.h>
#include <dxgi1_3.h>
#include <mutex>
#include <thread>
#include <utility>
#include <wrl/client.h>

namespace orizon::editor {

namespace {

// A length in one unit as the page's browser converts it to another for a view's size: in single
// precision, rounded up (Chromium's ScreenWin::ScreenToDIPSize and DIPToScreenSize: "Always ceil
// sizes. Otherwise we may be leaving off part of the bounds", with the scale's reciprocal as a
// float). So a length that is a whole number of CSS pixels can come out one more: 875 device
// pixels at 175 % are 501 CSS pixels, not 500.
int scaledUp(int length, float factor)
{
    return static_cast<int>(std::ceil(static_cast<float>(length) * factor));
}

// Half a device pixel goes to the later pixel, as Chromium snaps an edge.
double snapped(double edge)
{
    return std::floor(edge + 0.5);
}

} // namespace

LayerBox layerBox(int width, int pixelsWide, int pixelsHigh, double scale)
{
    // Device pixels for each CSS pixel. A display's scale is a whole number of 96ths, which the
    // two widths give to within their rounding.
    const double ratio = std::round(96.0 * pixelsWide * scale / width) / 96.0;
    // The container's units for each device pixel.
    const double units = scale / ratio;
    // The page's viewport is a whole number of CSS pixels, rounded up from the web view's device
    // pixels, and is laid out in the device pixels those come to, rounded up again: up to two
    // more than the web view has, which the page's last rows and columns are cut by.
    const auto ratioAsChromium = static_cast<float>(ratio);
    const auto viewport = [&](int pixels) {
        return scaledUp(scaledUp(pixels, 1.0F / ratioAsChromium), ratioAsChromium);
    };
    const double viewWide = viewport(pixelsWide);
    const double viewHigh = viewport(pixelsHigh);
    // The screen's border is a whole number of device pixels, rounded down, and never none.
    const double border = std::max(1.0, std::floor(protocol::kScreenBorder * ratio + 1e-9));
    // The page's screen inside its border, in device pixels from the container's top left: the
    // toolbar above it, the status bar below, the margin at each side, and the page no narrower
    // than its minimum width (ScreenRect, in the device pixels Chromium lays them out on).
    const double left = snapped(protocol::kScreenMargin * ratio) + border;
    const double top = snapped(protocol::kToolbarHeight * ratio) + border;
    const double right = snapped(std::max(viewWide, protocol::kMinimumEditorWidth * ratio) -
                                 protocol::kScreenMargin * ratio) -
                         border;
    const double bottom = snapped(viewHigh - protocol::kStatusBarHeight * ratio) - border;
    LayerBox box;
    box.x = static_cast<int>(std::floor(left * units + 1e-6));
    box.y = static_cast<int>(std::floor(top * units + 1e-6));
    box.width = std::max(1, static_cast<int>(std::ceil(right * units - 1e-6)) - box.x);
    box.height = std::max(1, static_cast<int>(std::ceil(bottom * units - 1e-6)) - box.y);
    box.pixelsWide = std::max(1, static_cast<int>(right - left));
    box.pixelsHigh = std::max(1, static_cast<int>(bottom - top));
    box.offsetX = static_cast<float>(left - box.x / units);
    box.offsetY = static_cast<float>(top - box.y / units);
    box.unitsPerPixel = units;
    box.cornerRadius = static_cast<float>(protocol::kScreenRadius * ratio - border);
    box.pixelRatio = ratio;
    box.visible = bottom - top >= 1.0;
    return box;
}

namespace {

using Microsoft::WRL::ComPtr;

constexpr const wchar_t* kLayerClass = L"OrizonSinelessTraceLayer";
// Posted to the layer's window, so handled on the UI thread: native drawing is lost; the editor
// is on another monitor.
constexpr UINT kLostMessage = WM_APP + 1;
constexpr UINT kMonitorMessage = WM_APP + 2;
// How long destroying the layer waits for its threads; past that they finish on their own,
// holding what they use, and call nothing of the editor's.
constexpr DWORD kStopWaitMilliseconds = 2000;
// How often the wait for the vertical blank looks at which monitor the editor is on, in wakes:
// twice a second at 60 Hz.
constexpr int kWakesBetweenMonitorLooks = 30;
// A wait for the vertical blank that returns sooner than this found no display to wait on (one
// asleep or gone returns at once): the thread sleeps for a refresh instead of spinning.
constexpr double kShortestRealWaitSeconds = 0.001;

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

double seconds()
{
    LARGE_INTEGER count{};
    LARGE_INTEGER frequency{};
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return static_cast<double>(count.QuadPart) / static_cast<double>(frequency.QuadPart);
}

// A timer that fires to the tenth of a millisecond where Windows has one (10 1803 and later), an
// ordinary one otherwise: its lateness is reported as any lateness is.
HANDLE makeTimer()
{
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_ALL_ACCESS);
    return timer != nullptr ? timer : CreateWaitableTimerW(nullptr, FALSE, nullptr);
}

void setTimer(HANDLE timer, double secondsFromNow)
{
    LARGE_INTEGER due{};
    due.QuadPart = -std::max<LONGLONG>(1, std::llround(secondsFromNow * 1e7));
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
}

// What the UI thread, the two threads and the surface share. The threads keep it alive while they
// run.
struct State final : TraceLayerCore::Surface
{
    State(engine::FramePacing& pacing, TraceLayerWin::Hooks hooks)
        : core(pacing, std::move(hooks), *this,
               {.failureSecondsBeforeLost = TraceLayerWin::kFailureSecondsBeforeLost})
    {}
    ~State()
    {
        for (const HANDLE handle : {stopEvent, vblankEvent, commandEvent, resumeEvent, requestTimer,
                                    limitTimer, neverFree}) {
            if (handle != nullptr) {
                CloseHandle(handle);
            }
        }
    }
    State(const State&) = delete;
    State& operator=(const State&) = delete;

    Drawn draw(const Drawing& drawing) override;
    void lost() override;

    bool makeDevice();
    void dropDevice();
    bool takeSlot();
    void runVblank();
    void run();
    void post(UINT message);

    TraceLayerCore core;

    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE vblankEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE commandEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE resumeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE requestTimer = makeTimer();
    HANDLE limitTimer = makeTimer();
    std::atomic<bool> stopping{false};

    // The layer's window, for messages to the UI thread; null once it is being destroyed.
    std::mutex windowMutex;
    HWND window = nullptr;

    // The composition tree, made on the UI thread; the render thread sets the picture's content.
    std::mutex compositionMutex;
    ComPtr<IDCompositionDesktopDevice> composition;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual2> root;
    ComPtr<IDCompositionVisual2> picture;
    ComPtr<IDCompositionRectangleClip> clip;

    // The picture's size in device pixels and the device pixels a CSS pixel, as last laid out.
    std::mutex sizeMutex;
    int wantedWidth = 0;
    int wantedHeight = 0;
    double pixelRatio = 1.0;

    // From the UI thread to the render thread: whether to be called at each refresh.
    std::atomic<int> pendingRun{-1};
    // From the vertical-blank thread: each wake's time, how many there have been, the monitor's
    // rate and how many times the monitor or the wait's working has changed.
    std::atomic<double> vblankSeconds{0.0};
    std::atomic<std::uint64_t> vblankCount{0};
    std::atomic<double> displayHertz{60.0};
    std::atomic<std::uint64_t> displayChanges{0};
    std::atomic<bool> waitWorks{true};
    std::atomic<bool> vblankWanted{false};

    // Test seams.
    std::atomic<bool> removeDevice{false};
    std::atomic<bool> refuseMemory{false};
    std::atomic<bool> reportRemoved{false};
    std::atomic<int> rendererFailures{0};
    // A slot held by a test: waited for as the swap chain's is, and never given.
    HANDLE neverFree = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    // The rate of the display a test says the editor is on now; 0: the one its window is on.
    std::atomic<double> toldDisplayHertz{0.0};
    std::atomic<bool> failDeviceCreation{false};
    std::atomic<bool> softwareOnly{false};
    std::atomic<int> holdSlot{0};
    // 0: as the display gives it; 1: returns at once; 2: fails.
    std::atomic<int> waitFault{0};

    // Render thread only.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain2> chain;
    ComPtr<ID3D11RenderTargetView> targetView;
    std::unique_ptr<D3D11TraceRenderer> renderer;
    // How the renderers before this one (each lost with its device) drew the traces.
    TraceLayerCore::TraceWork workBefore{};
    HANDLE latency = nullptr;
    bool haveSlot = false;
    int bufferWidth = 0;
    int bufferHeight = 0;
};

void State::post(UINT message)
{
    const std::scoped_lock lock(windowMutex);
    if (window != nullptr) {
        PostMessageW(window, message, 0, 0);
    }
}

// Native drawing stopped for good: reported once, on the UI thread, unless the layer is gone.
void State::lost()
{
    post(kLostMessage);
}

// The device, on the default adapter (hardware, or the software one where there is none), its
// swap chain for composition and the renderer; the swap chain becomes the picture's content.
bool State::makeDevice()
{
    if (failDeviceCreation.load()) {
        return false;
    }
    const std::array levels{D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    ComPtr<ID3D11Device> made;
    ComPtr<ID3D11DeviceContext> immediate;
    HRESULT result = E_FAIL;
    for (const D3D_DRIVER_TYPE driver : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP}) {
        if (driver == D3D_DRIVER_TYPE_HARDWARE && softwareOnly.load()) {
            continue;
        }
        result = D3D11CreateDevice(nullptr, driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                   levels.data(), static_cast<UINT>(levels.size()),
                                   D3D11_SDK_VERSION, &made, nullptr, &immediate);
        if (SUCCEEDED(result)) {
            break;
        }
    }
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(result) || FAILED(made.As(&dxgiDevice)) ||
        FAILED(dxgiDevice->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        return false;
    }
    int width = 0;
    int height = 0;
    {
        const std::scoped_lock lock(sizeMutex);
        width = wantedWidth;
        height = wantedHeight;
    }
    DXGI_SWAP_CHAIN_DESC1 description{};
    description.Width = static_cast<UINT>(std::max(1, width));
    description.Height = static_cast<UINT>(std::max(1, height));
    description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.BufferCount = 2;
    description.Scaling = DXGI_SCALING_STRETCH;
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    description.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    // One picture in flight at most, and an object to wait on for its slot.
    description.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> created;
    ComPtr<IDXGISwapChain2> waitable;
    if (FAILED(
            factory->CreateSwapChainForComposition(made.Get(), &description, nullptr, &created)) ||
        FAILED(created.As(&waitable)) || FAILED(waitable->SetMaximumFrameLatency(1))) {
        return false;
    }
    auto drawer = D3D11TraceRenderer::create(made.Get());
    if (!drawer) {
        return false;
    }
    {
        const std::scoped_lock lock(compositionMutex);
        if (!picture || FAILED(picture->SetContent(waitable.Get())) ||
            FAILED(composition->Commit())) {
            return false;
        }
    }
    device = std::move(made);
    context = std::move(immediate);
    chain = std::move(waitable);
    renderer = std::move(drawer);
    latency = chain->GetFrameLatencyWaitableObject();
    haveSlot = false;
    targetView.Reset();
    bufferWidth = static_cast<int>(description.Width);
    bufferHeight = static_cast<int>(description.Height);
    return latency != nullptr;
}

// The device is gone or was reset: everything made from it goes, to be made again at the next
// draw. The slot remembered was the old swap chain's.
void State::dropDevice()
{
    targetView.Reset();
    if (renderer) {
        // The next renderer counts from nothing: what this one drew stays in the layer's counts.
        const D3D11TraceRenderer::Work work = renderer->work();
        workBefore.whole += work.whole;
        workBefore.parts += work.parts;
        workBefore.partColumns += work.partColumns;
    }
    renderer.reset();
    if (latency != nullptr) {
        CloseHandle(latency);
        latency = nullptr;
    }
    haveSlot = false;
    chain.Reset();
    context.Reset();
    device.Reset();
}

// The swap chain's slot for the next picture. It comes free a little after the vertical blank
// (the compositor takes the picture before), so a picture waits for it, kSlotWaitSeconds at
// most. A wait takes the signal: a slot taken is remembered until a picture is presented.
bool State::takeSlot()
{
    if (haveSlot) {
        return true;
    }
    const bool held = holdSlot.load() > 0;
    if (held) {
        holdSlot.fetch_sub(1);
    }
    setTimer(limitTimer, TraceLayerWin::kSlotWaitSeconds);
    const std::array<HANDLE, 3> either{stopEvent, held ? neverFree : latency, limitTimer};
    const DWORD which = WaitForMultipleObjects(3, either.data(), FALSE, INFINITE);
    CancelWaitableTimer(limitTimer);
    haveSlot = which == WAIT_OBJECT_0 + 1;
    return haveSlot;
}

// A picture, drawn into the swap chain's buffer and presented (render thread, inside the core's
// refresh).
TraceLayerCore::Surface::Drawn State::draw(const Drawing& drawing)
{
    if (!device && !makeDevice()) {
        dropDevice();
        return {.result = Result::kFailed};
    }
    if (!takeSlot()) {
        return {.result = Result::kNoneFree};
    }
    int width = 0;
    int height = 0;
    double ratio = 1.0;
    {
        const std::scoped_lock lock(sizeMutex);
        width = std::max(1, wantedWidth);
        height = std::max(1, wantedHeight);
        ratio = pixelRatio;
    }
    if (width != bufferWidth || height != bufferHeight || !targetView) {
        // The buffers follow the layout here, with the slot held, before the picture is drawn.
        targetView.Reset();
        context->ClearState();
        ComPtr<ID3D11Texture2D> buffer;
        if ((width != bufferWidth || height != bufferHeight) &&
            FAILED(chain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                        DXGI_FORMAT_UNKNOWN,
                                        DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT))) {
            dropDevice();
            return {.result = Result::kFailed};
        }
        if (FAILED(chain->GetBuffer(0, IID_PPV_ARGS(&buffer))) ||
            FAILED(device->CreateRenderTargetView(buffer.Get(), nullptr, &targetView))) {
            dropDevice();
            return {.result = Result::kFailed};
        }
        bufferWidth = width;
        bufferHeight = height;
    }
    const bool refuse = refuseMemory.load();
    renderer->refuseCoverageTargetsForTesting(refuse);
    renderer->refuseFrameBuffersForTesting(refuse);
    const auto drawn =
        renderer->draw(context.Get(), targetView.Get(), static_cast<std::uint32_t>(width),
                       static_cast<std::uint32_t>(height), drawing.frame, *drawing.view, ratio,
                       true, drawing.barcode);
    if (drawn != D3D11TraceRenderer::Result::kDrawn) {
        rendererFailures.fetch_add(1);
        // A removed or reset device refuses the renderer's buffers and textures as a device
        // short of memory does: the device says which. Removed, it is made again; only memory
        // refused to a working device stops native drawing.
        const HRESULT removed =
            reportRemoved.load() ? DXGI_ERROR_DEVICE_REMOVED : device->GetDeviceRemovedReason();
        if (removed != S_OK) {
            dropDevice();
            return {.result = Result::kFailed};
        }
        return {.result = Result::kFailedForGood};
    }
    // At the next vertical blank the compositor takes it; it is on screen the one after.
    const HRESULT presented =
        removeDevice.exchange(false) ? DXGI_ERROR_DEVICE_REMOVED : chain->Present(1, 0);
    if (FAILED(presented)) {
        // A removed or reset device, or any other failure: made again before the next picture.
        dropDevice();
        return {.result = Result::kFailed};
    }
    haveSlot = false;
    core.completed(TraceLayerCore::Outcome::kDone);
    const D3D11TraceRenderer::Work work = renderer->work();
    return {.result = Result::kSubmitted,
            .width = static_cast<std::size_t>(width),
            .height = static_cast<std::size_t>(height),
            .traces = {.whole = workBefore.whole + work.whole,
                       .parts = workBefore.parts + work.parts,
                       .partColumns = workBefore.partColumns + work.partColumns}};
}

// The output of the monitor a window is on, and its mode's refresh rate.
ComPtr<IDXGIOutput> outputOf(HMONITOR monitor, double& hertz)
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return nullptr;
    }
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT adapterIndex = 0; factory->EnumAdapters1(adapterIndex, &adapter) == S_OK;
         ++adapterIndex) {
        ComPtr<IDXGIOutput> output;
        for (UINT index = 0; adapter->EnumOutputs(index, &output) == S_OK; ++index) {
            DXGI_OUTPUT_DESC about{};
            if (SUCCEEDED(output->GetDesc(&about)) && about.Monitor == monitor) {
                DEVMODEW mode{};
                mode.dmSize = sizeof(mode);
                if (EnumDisplaySettingsW(about.DeviceName, ENUM_CURRENT_SETTINGS, &mode) != 0 &&
                    mode.dmDisplayFrequency > 1) {
                    hertz = static_cast<double>(mode.dmDisplayFrequency);
                }
                return output;
            }
            output.Reset();
        }
        adapter.Reset();
    }
    return nullptr;
}

// Waits for each vertical blank of the monitor the editor is on, stamps the wake and tells the
// render thread. Parked while the layer is not called at each refresh.
void State::runVblank()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    ComPtr<IDXGIOutput> output;
    HMONITOR waitedMonitor = nullptr;
    double waitedTold = 0.0;
    int sinceLooked = kWakesBetweenMonitorLooks;
    while (!stopping.load()) {
        if (!vblankWanted.load()) {
            const std::array<HANDLE, 2> either{stopEvent, resumeEvent};
            WaitForMultipleObjects(2, either.data(), FALSE, INFINITE);
            sinceLooked = kWakesBetweenMonitorLooks;
            continue;
        }
        // The wait follows the editor to another monitor.
        if (++sinceLooked >= kWakesBetweenMonitorLooks) {
            sinceLooked = 0;
            HMONITOR monitor = nullptr;
            {
                const std::scoped_lock lock(windowMutex);
                if (window != nullptr) {
                    monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
                }
            }
            const double told = toldDisplayHertz.load();
            const bool another = monitor != waitedMonitor || told != waitedTold;
            if (monitor != nullptr && (another || !output)) {
                double hertz = displayHertz.load();
                output = outputOf(monitor, hertz);
                if (told > 0.0) {
                    hertz = told;
                }
                const bool moved = waitedMonitor != nullptr && another;
                waitedMonitor = monitor;
                waitedTold = told;
                displayHertz.store(hertz);
                displayChanges.fetch_add(1);
                if (moved) {
                    post(kMonitorMessage); // Its scale may differ: the picture is laid out again.
                }
            }
        }
        const double before = seconds();
        const int fault = waitFault.load();
        const bool waited =
            fault == 1 || (fault == 0 && output && SUCCEEDED(output->WaitForVBlank()));
        const bool real = waited && seconds() - before >= kShortestRealWaitSeconds;
        if (!real) {
            // A display asleep or gone: about a refresh, so the clock and the page's copies go on.
            if (!waited) {
                output.Reset(); // Looked for again.
                sinceLooked = kWakesBetweenMonitorLooks;
            }
            const std::array<HANDLE, 1> only{stopEvent};
            WaitForMultipleObjects(
                1, only.data(), FALSE,
                static_cast<DWORD>(std::max(1.0, std::round(1000.0 / displayHertz.load()))));
        }
        if (waitWorks.exchange(real) != real && real) {
            displayChanges.fetch_add(1); // The grid starts again on real wakes.
        }
        vblankSeconds.store(seconds());
        vblankCount.fetch_add(1);
        SetEvent(vblankEvent);
    }
}

// The render thread: a refresh at each vertical blank while the layer is called, the request for
// the next frame when its time comes.
void State::run()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    WakeGrid grid(displayHertz.load());
    std::uint64_t seenDisplay = displayChanges.load();
    bool called = false;
    double requestDue = 0.0;
    const std::array<HANDLE, 4> handles{stopEvent, requestTimer, vblankEvent, commandEvent};
    while (true) {
        const DWORD which = WaitForMultipleObjects(4, handles.data(), FALSE, INFINITE);
        if (which == WAIT_OBJECT_0 || which == WAIT_FAILED) {
            break;
        }
        if (which == WAIT_OBJECT_0 + 1) {
            core.request(seconds() - requestDue);
            continue;
        }
        if (const int asked = pendingRun.exchange(-1); asked >= 0) {
            const bool wanted = asked == 1;
            if (core.running(wanted)) {
                called = wanted;
                vblankWanted.store(wanted);
                if (wanted) {
                    grid.restart(displayHertz.load());
                    SetEvent(resumeEvent);
                } else {
                    CancelWaitableTimer(requestTimer);
                }
            }
        }
        if (which != WAIT_OBJECT_0 + 2 || !called) {
            continue;
        }
        if (const std::uint64_t display = displayChanges.load(); display != seenDisplay) {
            // Another monitor, another mode, or the wait working again: its rate, and the grid
            // and the clock's lead start again.
            seenDisplay = display;
            grid.restart(displayHertz.load());
            core.displayChanged(displayHertz.load());
        }
        const double wake = vblankSeconds.load();
        WakeGrid::Refresh refresh;
        if (waitWorks.load()) {
            const auto onGrid = grid.wake(wake);
            if (!onGrid) {
                continue;
            }
            refresh = *onGrid;
        } else {
            // No vertical blanks to fit: the sleeps' own times.
            refresh = {.blank = wake, .next = wake + 1.0 / displayHertz.load()};
        }
        // The clock is called with the grid's times, not the time this thread ran: a wake that
        // came sooner than the first ones would be placed by itself. And with the engine's time
        // of the same vertical blank, since the clock places a frame by the two together: the
        // engine's clock and seconds() are one counter, so it is the blank's time in nanoseconds.
        // Given the time this thread ran instead, every frame would carry its wake's lateness.
        const TraceLayerCore::Refreshed refreshed =
            core.refresh(refresh.next, refresh.blank,
                         static_cast<std::uint64_t>(std::llround(refresh.blank * 1e9)));
        if (refreshed.stop) {
            called = false;
            vblankWanted.store(false);
            CancelWaitableTimer(requestTimer);
            continue;
        }
        if (refreshed.requestAfterSeconds) {
            requestDue = refresh.blank + *refreshed.requestAfterSeconds;
            setTimer(requestTimer, requestDue - seconds());
        }
    }
    CancelWaitableTimer(requestTimer);
    dropDevice();
}

class LayerWin final : public TraceLayerWin
{
public:
    LayerWin(HWND container, engine::FramePacing& pacing, Hooks hooks);
    ~LayerWin() override;
    LayerWin(const LayerWin&) = delete;
    LayerWin& operator=(const LayerWin&) = delete;

    void setTraceView(const TraceView& view) override { apply(state->core.setTraceView(view)); }
    void layout(int width, int height, double scale) override;
    void setPageShown(bool shown) override
    {
        if (shown && startFailed && !startReported) {
            // The editor is told once its page is up, which shows the message.
            startReported = true;
            state->core.reportLost();
        }
        apply(state->core.setPageShown(shown));
    }
    void setOnScreen(bool nowOnScreen) override
    {
        onScreen = nowOnScreen;
        apply(state->core.setPlaced(box.visible, onScreen));
    }
    [[nodiscard]] bool lost() const override { return state->core.lost(); }

    [[nodiscard]] HWND window() const override { return layerWindow; }
    [[nodiscard]] Stats statsForTesting() const override { return state->core.stats(); }
    [[nodiscard]] LayerBox boxForTesting() const override { return box; }
    [[nodiscard]] double displayHertzForTesting() const override
    {
        return state->displayHertz.load();
    }
    void removeDeviceForTesting() override { state->removeDevice.store(true); }
    void refuseGraphicsMemoryForTesting(bool refuse) override { state->refuseMemory.store(refuse); }
    void reportDeviceRemovedForTesting(bool removed) override
    {
        state->reportRemoved.store(removed);
    }
    [[nodiscard]] int rendererFailuresForTesting() const override
    {
        return state->rendererFailures.load();
    }
    void moveToDisplayForTesting(double hertz) override { state->toldDisplayHertz.store(hertz); }
    [[nodiscard]] std::uint64_t wakesForTesting() const override
    {
        return state->vblankCount.load();
    }
    [[nodiscard]] bool followsVerticalBlanksForTesting() const override
    {
        return state->waitWorks.load();
    }
    void failDeviceCreationForTesting(bool fail) override { state->failDeviceCreation.store(fail); }
    void holdSlotForTesting(int draws) override { state->holdSlot.store(draws); }
    void faultVerticalBlankWaitForTesting(std::optional<bool> returnsAtOnce) override
    {
        state->waitFault.store(!returnsAtOnce ? 0 : *returnsAtOnce ? 1 : 2);
    }

private:
    void apply(const TraceLayerCore::Shown& shown);
    bool makeTree();
    static LRESULT CALLBACK procedure(HWND handle, UINT message, WPARAM wide, LPARAM wider);

    HWND container;
    HWND layerWindow = nullptr;
    std::shared_ptr<State> state;
    std::thread vblankThread;
    std::thread renderThread;
    // As last laid out.
    int laidWidth = 0;
    int laidHeight = 0;
    double laidScale = 1.0;
    LayerBox box;
    bool onScreen = false;
    // The window or its composition tree could not be made.
    bool startFailed = false;
    bool startReported = false;
};

std::atomic<bool>& failStartForTests()
{
    static std::atomic<bool> fail{false};
    return fail;
}

std::atomic<bool>& softwareDevicesForTests()
{
    static std::atomic<bool> software{false};
    return software;
}

LRESULT CALLBACK LayerWin::procedure(HWND handle, UINT message, WPARAM wide, LPARAM wider)
{
    auto* self = reinterpret_cast<LayerWin*>(GetWindowLongPtrW(handle, GWLP_USERDATA));
    if (self != nullptr && message == kLostMessage) {
        self->state->core.reportLost();
        return 0;
    }
    if (self != nullptr && message == kMonitorMessage) {
        if (self->laidWidth > 0) {
            self->layout(self->laidWidth, self->laidHeight, self->laidScale);
        }
        return 0;
    }
    return DefWindowProcW(handle, message, wide, wider);
}

// The composition tree on the layer's window: a root that undoes the compositor's magnification
// of a DPI-unaware host's window, and under it the picture, clipped to the screen's corners.
bool LayerWin::makeTree()
{
    const std::scoped_lock lock(state->compositionMutex);
    return SUCCEEDED(DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&state->composition))) &&
           SUCCEEDED(state->composition->CreateTargetForHwnd(layerWindow, TRUE, &state->target)) &&
           SUCCEEDED(state->composition->CreateVisual(&state->root)) &&
           SUCCEEDED(state->composition->CreateVisual(&state->picture)) &&
           SUCCEEDED(state->composition->CreateRectangleClip(&state->clip)) &&
           SUCCEEDED(state->picture->SetClip(state->clip.Get())) &&
           SUCCEEDED(state->root->AddVisual(state->picture.Get(), FALSE, nullptr)) &&
           SUCCEEDED(state->target->SetRoot(state->root.Get())) &&
           SUCCEEDED(state->composition->Commit());
}

LayerWin::LayerWin(HWND containerWindow, engine::FramePacing& pacing, Hooks hooks)
    : container(containerWindow), state(std::make_shared<State>(pacing, std::move(hooks)))
{
    state->softwareOnly.store(softwareDevicesForTests().load());
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = &LayerWin::procedure;
    windowClass.hInstance = thisModule(); // Each loaded copy of the plugin has its own class.
    windowClass.lpszClassName = kLayerClass;
    RegisterClassExW(&windowClass); // Fails harmlessly once the class exists.
    // Disabled: the page above takes every event. No redirection surface: the window shows only
    // what its composition tree does. Hidden until the page has sent its first trace view.
    layerWindow = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOPARENTNOTIFY, kLayerClass,
                                  L"", WS_CHILD | WS_DISABLED, 0, 0, 1, 1, container, nullptr,
                                  windowClass.hInstance, nullptr);
    if (layerWindow == nullptr || failStartForTests().load() || !makeTree()) {
        // No window or no composition: native drawing never starts. The editor is told when its
        // page is up (setPageShown), not through the window's messages.
        startFailed = true;
        state->core.failedToStart();
        return;
    }
    SetWindowLongPtrW(layerWindow, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    state->window = layerWindow;
    const std::shared_ptr<State> shared = state;
    renderThread = std::thread([shared] { shared->run(); });
    vblankThread = std::thread([shared] { shared->runVblank(); });
}

LayerWin::~LayerWin()
{
    state->core.stop();
    state->stopping.store(true);
    SetEvent(state->stopEvent);
    for (std::thread* thread : {&renderThread, &vblankThread}) {
        if (!thread->joinable()) {
            continue;
        }
        if (WaitForSingleObject(thread->native_handle(), kStopWaitMilliseconds) == WAIT_OBJECT_0) {
            thread->join();
        } else {
            thread->detach(); // It finishes on its own, holding what it uses.
        }
    }
    {
        const std::scoped_lock lock(state->windowMutex);
        state->window = nullptr;
    }
    {
        const std::scoped_lock lock(state->compositionMutex);
        state->picture.Reset();
        state->clip.Reset();
        state->root.Reset();
        state->target.Reset();
        state->composition.Reset();
    }
    if (layerWindow != nullptr) {
        SetWindowLongPtrW(layerWindow, GWLP_USERDATA, 0);
        DestroyWindow(layerWindow);
    }
}

void LayerWin::layout(int width, int height, double scale)
{
    if (layerWindow == nullptr || startFailed || width <= 0 || height <= 0 || scale <= 0.0) {
        return;
    }
    laidWidth = width;
    laidHeight = height;
    laidScale = scale;
    // The container's size in device pixels, as a per-monitor-aware thread reads it: under a
    // DPI-unaware host they differ from the container's own units.
    RECT client{};
    {
        const DPI_AWARENESS_CONTEXT previous =
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        GetClientRect(container, &client);
        if (previous != nullptr) {
            SetThreadDpiAwarenessContext(previous);
        }
    }
    box = layerBox(width, client.right > 0 ? client.right : width,
                   client.bottom > 0 ? client.bottom : height, scale);
    SetWindowPos(layerWindow, HWND_BOTTOM, box.x, box.y, box.width, box.height, SWP_NOACTIVATE);
    {
        const std::scoped_lock lock(state->compositionMutex);
        const auto units = static_cast<float>(box.unitsPerPixel);
        D2D_MATRIX_3X2_F matrix{}; // A scale: the rest zero.
        matrix.m11 = units;
        matrix.m22 = units;
        state->root->SetTransform(matrix);
        state->picture->SetOffsetX(box.offsetX);
        state->picture->SetOffsetY(box.offsetY);
        state->clip->SetLeft(0.0F);
        state->clip->SetTop(0.0F);
        state->clip->SetRight(static_cast<float>(box.pixelsWide));
        state->clip->SetBottom(static_cast<float>(box.pixelsHigh));
        state->clip->SetTopLeftRadiusX(box.cornerRadius);
        state->clip->SetTopLeftRadiusY(box.cornerRadius);
        state->clip->SetTopRightRadiusX(box.cornerRadius);
        state->clip->SetTopRightRadiusY(box.cornerRadius);
        state->clip->SetBottomLeftRadiusX(box.cornerRadius);
        state->clip->SetBottomLeftRadiusY(box.cornerRadius);
        state->clip->SetBottomRightRadiusX(box.cornerRadius);
        state->clip->SetBottomRightRadiusY(box.cornerRadius);
        state->composition->Commit();
    }
    {
        const std::scoped_lock lock(state->sizeMutex);
        state->wantedWidth = box.pixelsWide;
        state->wantedHeight = box.pixelsHigh;
        state->pixelRatio = box.pixelRatio;
    }
    // A frozen or unchanging picture is drawn again at the new size.
    state->core.redraw();
    apply(state->core.setPlaced(box.visible, onScreen));
}

void LayerWin::apply(const TraceLayerCore::Shown& shown)
{
    if (layerWindow == nullptr || startFailed) {
        return;
    }
    ShowWindow(layerWindow, shown.visible ? SW_SHOWNA : SW_HIDE);
    if (shown.visible) {
        // Below the page, whatever was added to the container since.
        SetWindowPos(layerWindow, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (shown.run) {
        state->pendingRun.store(*shown.run ? 1 : 0);
        SetEvent(state->commandEvent);
    }
}

} // namespace

void TraceLayerWin::failStartForTesting(bool fail)
{
    failStartForTests().store(fail);
}

void TraceLayerWin::useSoftwareDevicesForTesting(bool software)
{
    softwareDevicesForTests().store(software);
}

std::unique_ptr<TraceLayerWin> TraceLayerWin::create(HWND container, engine::FramePacing& pacing,
                                                     Hooks hooks)
{
    return std::make_unique<LayerWin>(container, pacing, std::move(hooks));
}

} // namespace orizon::editor
