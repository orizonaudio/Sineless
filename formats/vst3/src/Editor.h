#pragma once

#include "editor/EditorCore.h"
#include "engine/Engine.h"
#include "public.sdk/source/common/pluginview.h"

#include <memory>
#include <utility>

namespace orizon::vst3 {

using editor::EditorCore;

// The VST3 editor view: the host's editor window around an EditorCore, which holds everything
// that is not VST3. Sizes below are in CSS pixels; the editor's rect is in the host's window
// units, scaled by displayScale.
class Editor : public Steinberg::CPluginView
{
public:
    // `engine` is null when the controller could not reach the processor's engine.
    explicit Editor(std::shared_ptr<engine::Engine> engine,
                    EditorCore::MessageObserver observer = {});

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override;
    Steinberg::tresult PLUGIN_API removed() override;
    Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) override;
    Steinberg::tresult PLUGIN_API canResize() override;
    Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* size) override;

    // The editor the view holds. For tests, as editorCoreOf is for the Audio Unit's view.
    [[nodiscard]] EditorCore& core() { return editorCore; }

private:
    // Asks the host for `wanted` (host units). By the VST3 contract the host answers with onSize
    // in the same call, or declines; some (Live and Bitwig on Windows, REAPER and WaveLab on
    // macOS, as JUCE lists them) resize their window and accept without calling onSize, and the
    // size is then applied here.
    void requestSize(Steinberg::ViewRect wanted);
    // The core's size at the current origin.
    [[nodiscard]] Steinberg::ViewRect hostRect() const;

    EditorCore editorCore;
    bool sizedByHost = false; // Set by onSize, for requestSize.
};

} // namespace orizon::vst3
