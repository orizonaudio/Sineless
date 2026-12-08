#pragma once

#include <cstdint>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace orizon::editor {

// The page's pictures (ui/tests/app/trace-pictures.test.ts): scenes drawn by its WebGL renderer in
// WebKit, with their frames and trace views.
inline const nlohmann::json& tracePictures()
{
    static const nlohmann::json kLoaded = [] {
        std::ifstream file(std::string(ORIZON_PROTOCOL_TEST_DATA_DIR) + "/trace-pictures.json");
        return nlohmann::json::parse(file);
    }();
    return kLoaded;
}

inline std::vector<std::uint8_t> unbase64(const std::string& text)
{
    const auto value = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') {
            return c - 'A';
        }
        if (c >= 'a' && c <= 'z') {
            return c - 'a' + 26;
        }
        if (c >= '0' && c <= '9') {
            return c - '0' + 52;
        }
        return c == '+' ? 62 : c == '/' ? 63 : -1;
    };
    std::vector<std::uint8_t> out;
    unsigned bits = 0;
    int count = 0;
    for (const char c : text) {
        const int v = value(c);
        if (v < 0) {
            continue;
        }
        bits = (bits << 6U) | static_cast<unsigned>(v);
        count += 6;
        if (count >= 8) {
            count -= 8;
            out.push_back(
                static_cast<std::uint8_t>((bits >> static_cast<unsigned>(count)) & 0xFFU));
        }
    }
    return out;
}

} // namespace orizon::editor
