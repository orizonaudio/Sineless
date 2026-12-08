#pragma once

#include "editor/EditorCore.h"

#include <memory>
#include <utility>

namespace orizon::editor {

// An EditorCore in a window with no plugin format around it, for the tests, the benchmark and the
// showcase: it gives the core the calls a format's view makes, in the same order, as for a host
// that never answers a size request (the VST3 view with no host frame).
class BareView
{
public:
    explicit BareView(std::shared_ptr<engine::Engine> engine,
                      EditorCore::MessageObserver observer = {})
        : core(std::move(engine), std::move(observer))
    {
        // A request nobody grants: the core still notes that it asked (EditorCore::request).
        core.setSizeRequest([](int, int) {});
    }

    // Opens the editor in `parent`, the host's window (an NSView or an HWND).
    void open(void* parent)
    {
        core.takeScaleOf(parent);
        core.attach(parent);
    }
    void close() { core.detach(); }
    // The host gave the editor this size, in window units.
    void resize(int width, int height) { core.setSize(width, height); }

    EditorCore core;
};

} // namespace orizon::editor
