#include "EmbeddedAssets.h"
#include "PageRules.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The rules both platforms' web views follow, written once (PageRules.h): the reload budget, the
// page's addresses, the notices' colours.

namespace orizon::editor {
namespace {

using std::chrono::minutes;
using std::chrono::seconds;
using Time = std::chrono::steady_clock::time_point;

constexpr Time kStart{};
constexpr int kAllowed = static_cast<int>(kMaxReloadsPerMinute);

// A page that keeps dying is reloaded at most kMaxReloadsPerMinute times a minute; then the editor
// says to reopen it instead of reloading forever.
TEST(ReloadBudget, AllowsSoManyReloadsAMinuteAndRefusesTheNext)
{
    ReloadBudget budget;
    for (int reload = 0; reload < kAllowed; ++reload) {
        EXPECT_TRUE(budget.spend(kStart + seconds(reload))) << "reload " << reload;
    }
    EXPECT_FALSE(budget.spend(kStart + seconds(30)));
}

// A crash now and then is always recovered from: the budget is a minute's, not the session's.
TEST(ReloadBudget, AllowsAnotherOnceTheOldestIsOverAMinuteOld)
{
    ReloadBudget budget;
    for (int reload = 0; reload < kAllowed; ++reload) {
        ASSERT_TRUE(budget.spend(kStart + seconds(reload)));
    }
    EXPECT_FALSE(budget.spend(kStart + minutes(1))) << "the oldest is exactly a minute old";
    EXPECT_TRUE(budget.spend(kStart + minutes(1) + seconds(1)));
    EXPECT_FALSE(budget.spend(kStart + minutes(1) + seconds(1))) << "only the oldest has expired";
}

// A refused reload is not a reload: refusals do not keep the editor from recovering later.
TEST(ReloadBudget, CountsOnlyTheReloadsItAllows)
{
    ReloadBudget budget;
    for (int reload = 0; reload < kAllowed; ++reload) {
        ASSERT_TRUE(budget.spend(kStart));
    }
    for (int refused = 1; refused <= 50; ++refused) {
        ASSERT_FALSE(budget.spend(kStart + seconds(refused)));
    }
    EXPECT_TRUE(budget.spend(kStart + minutes(1) + seconds(1)))
        << "the refusals within the minute were counted";
}

constexpr std::string_view kOrigin = "orizon://ui/";

std::string addressOf(std::string_view path)
{
    return std::string(kOrigin) + std::string(path);
}

// Every file of the page is served from its own address, whatever query or fragment the page adds.
class EmbeddedAssetRoute : public ::testing::TestWithParam<const EmbeddedAsset*>
{
};

TEST_P(EmbeddedAssetRoute, IsServedFromItsAddress)
{
    const EmbeddedAsset& asset = *GetParam();
    for (const std::string& address :
         {addressOf(asset.path), addressOf(asset.path) + "?v=1", addressOf(asset.path) + "#top"}) {
        const PageRequest request = routePageRequest(address);
        EXPECT_EQ(request.kind, PageRequestKind::kAsset) << address;
        EXPECT_EQ(request.asset, &asset) << address;
    }
}

std::vector<const EmbeddedAsset*> allAssets()
{
    std::vector<const EmbeddedAsset*> assets;
    for (const EmbeddedAsset& asset : embeddedAssets()) {
        assets.push_back(&asset);
    }
    return assets;
}

// Named by position and kind: the files' names carry a hash of their contents, new with each build.
INSTANTIATE_TEST_SUITE_P(PageRules, EmbeddedAssetRoute, ::testing::ValuesIn(allAssets()),
                         [](const ::testing::TestParamInfo<const EmbeddedAsset*>& info) {
                             const std::string_view path = info.param->path;
                             const std::size_t dot = path.rfind('.');
                             const std::string kind(
                                 dot == std::string_view::npos ? "file" : path.substr(dot + 1));
                             return "File" + std::to_string(info.index) + "_" + kind;
                         });

// The editor's own origin, with or without a path, opens the page.
TEST(PageRoute, ServesThePageAtTheOrigin)
{
    const EmbeddedAsset* index = findEmbeddedAsset("index.html");
    ASSERT_NE(index, nullptr);
    for (const std::string_view address : {"orizon://ui", "orizon://ui/", "orizon://ui/?v=1",
                                           "orizon://ui?v=1", "orizon://ui#top"}) {
        const PageRequest request = routePageRequest(address);
        EXPECT_EQ(request.kind, PageRequestKind::kAsset) << address;
        EXPECT_EQ(request.asset, index) << address;
    }
}

// The page's fetch of the next frame is held for a frame; nothing else is.
TEST(PageRoute, TakesOnlyTheFrameAddressForAFrameRequest)
{
    for (const std::string_view address : {"orizon://ui/frame", "orizon://ui/frame?n=2"}) {
        EXPECT_EQ(routePageRequest(address).kind, PageRequestKind::kFrame) << address;
    }
    for (const std::string_view address : {"orizon://ui/frames", "orizon://ui/frames.js",
                                           "orizon://ui/frame/x", "orizon://ui/framex"}) {
        EXPECT_NE(routePageRequest(address).kind, PageRequestKind::kFrame) << address;
    }
}

// The editor answers for its own origin only: another host or scheme gets nothing of the page.
TEST(PageRoute, ServesNothingOutsideTheEditorsOrigin)
{
    for (const std::string_view address :
         {"orizon://other/frame", "orizon://other/index.html", "orizon://other/",
          "orizon://uix/index.html", "orizon://ui.other/frame", "https://ui/index.html",
          "orizon:ui/index.html", "", "orizon://ui/missing.html"}) {
        const PageRequest request = routePageRequest(address);
        EXPECT_EQ(request.kind, PageRequestKind::kNotFound) << address;
        EXPECT_EQ(request.asset, nullptr) << address;
    }
}

// The start address is the page itself.
TEST(PageRoute, StartsAtThePage)
{
    const PageRequest request = routePageRequest(kStartUrl);
    EXPECT_EQ(request.kind, PageRequestKind::kAsset);
    EXPECT_EQ(request.asset, findEmbeddedAsset("index.html"));
}

// The colour the editor paints behind and around the page, and the notices' ink, are the page's own
// (ui/src/tokens.css), so nothing flashes another colour and a notice reads like the page's text.
PageColour tokenColour(const std::string& tokens, const std::string& name)
{
    const std::string key = name + ": #";
    const std::size_t at = tokens.find(key);
    EXPECT_NE(at, std::string::npos) << name;
    if (at == std::string::npos) {
        return {};
    }
    const std::string hex = tokens.substr(at + key.size(), 6);
    const auto channel = [&](std::size_t index) {
        return static_cast<std::uint8_t>(std::stoi(hex.substr(index * 2, 2), nullptr, 16));
    };
    return {.red = channel(0), .green = channel(1), .blue = channel(2)};
}

TEST(PageColours, AreThePagesOwn)
{
    std::ifstream file(ORIZON_TEST_UI_TOKENS);
    const std::string tokens{std::istreambuf_iterator<char>(file), {}};
    ASSERT_FALSE(tokens.empty()) << ORIZON_TEST_UI_TOKENS;
    for (const auto& [name, colour] : {std::pair{std::string("--sl-case"), kPanelColour},
                                       std::pair{std::string("--sl-ink"), kNoticeInk}}) {
        const PageColour page = tokenColour(tokens, name);
        EXPECT_EQ(colour.red, page.red) << name;
        EXPECT_EQ(colour.green, page.green) << name;
        EXPECT_EQ(colour.blue, page.blue) << name;
    }
}

} // namespace
} // namespace orizon::editor
