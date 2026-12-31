#include "platform/json_text.h"
#include <algorithm>
#include <format>

namespace uz::editor {
namespace {

constexpr size_t kWidestList = 100;

void Print(const Json& json, std::string& text, size_t depth) {
    const std::string inside((depth + 1) * 2, ' '), outside(depth * 2, ' ');
    if (json.is_object() && !json.empty()) {
        text += "{\n";
        size_t left = json.size();
        for (const auto& [key, value] : json.items()) {
            text += inside + Json(key).dump() + ": ";
            Print(value, text, depth + 1);
            text += --left ? ",\n" : "\n";
        }
        text += outside + "}";
        return;
    }
    const bool isPlain = std::ranges::none_of(json, [](const Json& each) { return each.is_structured(); });
    if (!json.is_array() || json.empty()) {
        text += json.dump();
    } else if (const std::string line = json.dump(); isPlain && line.size() < kWidestList) {
        text += "[";
        for (size_t i = 0; i < json.size(); ++i) text += (i ? ", " : "") + json[i].dump();
        text += "]";
    } else {
        text += "[\n";
        for (size_t i = 0; i < json.size(); ++i) {
            text += inside;
            Print(json[i], text, depth + 1);
            text += i + 1 < json.size() ? ",\n" : "\n";
        }
        text += outside + "]";
    }
}

} // namespace

std::string JsonText(const Json& json) {
    std::string text;
    Print(json, text, 0);
    return text + "\n";
}

Json ShortNumber(float number) { return Json::parse(std::format("{}", number)); }

} // namespace uz::editor
