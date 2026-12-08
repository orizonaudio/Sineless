#include "PageRules.h"

namespace orizon::editor {

bool ReloadBudget::spend(std::chrono::steady_clock::time_point now)
{
    while (!reloads.empty() && now - reloads.front() > std::chrono::minutes(1)) {
        reloads.pop_front();
    }
    if (reloads.size() >= kMaxReloadsPerMinute) {
        return false;
    }
    reloads.push_back(now);
    return true;
}

PageRequest routePageRequest(std::string_view url)
{
    constexpr std::string_view kOrigin = "orizon://ui";
    if (!url.starts_with(kOrigin)) {
        return {};
    }
    std::string_view rest = url.substr(kOrigin.size());
    if (!rest.empty() && rest.front() != '/' && rest.front() != '?' && rest.front() != '#') {
        return {}; // Another host: orizon://uix, orizon://ui.other.
    }
    if (rest.starts_with('/')) {
        rest.remove_prefix(1);
    }
    const std::string_view path = rest.substr(0, rest.find_first_of("?#"));
    if (path == "frame") {
        return {.kind = PageRequestKind::kFrame};
    }
    const EmbeddedAsset* asset = findEmbeddedAsset(path.empty() ? "index.html" : path);
    if (asset == nullptr) {
        return {};
    }
    return {.kind = PageRequestKind::kAsset, .asset = asset};
}

} // namespace orizon::editor
