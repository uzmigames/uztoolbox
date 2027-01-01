#pragma once
#include "platform/json_text.h"
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <variant>

namespace uz::editor {

/// The settings of the panel of the assistant. What the person changed is kept with the conversations, in assistant.json.
class Settings {
public:
    struct {
        std::map<std::string, std::variant<bool, double, std::string>, std::less<>> editor;
    } layers;

    bool On(std::string_view name) const;
    float Number(std::string_view name) const;
    int Choice(std::string_view name) const { return static_cast<int>(Number(name)); }
    std::string Text(std::string_view name) const;

    Json Kept() const;
    void Read(const Json& kept);
};

Settings& GetSettings();

} // namespace uz::editor
