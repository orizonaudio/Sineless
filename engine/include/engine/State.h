#pragma once

#include "engine/Settings.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace orizon::engine {

class Engine;

// Saved plugin state: {"version": n, "settings": {...}, "editor": {"width", "height"}}.
inline constexpr int kStateVersion = 7;

// The editor's size as the user chose it, in CSS pixels. Saved as read; the editor checks it
// against its minimum and largest sizes when it opens.
struct EditorSize
{
    double width = 0.0;
    double height = 0.0;

    bool operator==(const EditorSize&) const = default;
};

struct SavedState
{
    Settings settings;
    std::optional<EditorSize> editorSize; // None: the editor opens at its default.
};

// `editorSize` is written beside the settings when there is one.
[[nodiscard]] std::string serializeState(const Settings& settings,
                                         std::optional<EditorSize> editorSize = std::nullopt);

// Tolerant load: migrates older versions, keeps the default for any missing or invalid field,
// ignores unknown fields, and returns all defaults for unreadable input. An editor size whose
// width and height are not both numbers is none. Never throws.
[[nodiscard]] SavedState deserializeState(std::string_view text) noexcept;

// Saved states are a few hundred bytes; anything far larger is not ours. Each format bounds what
// it reads from the host by this.
inline constexpr std::size_t kMaxStateBytes = std::size_t{1} << 20U;

// What an instance saves with the host's project, whatever the plugin format: its settings and
// the editor's size. Each format puts the text in the host's container.
[[nodiscard]] std::string saveState(const Engine& engine);
// Loads what saveState wrote, or an older version of it (deserializeState): the settings are
// replaced, and the editor's size is set or cleared. An open editor keeps its size: the loaded
// one applies when it opens next.
void loadState(Engine& engine, std::string_view text);

} // namespace orizon::engine
