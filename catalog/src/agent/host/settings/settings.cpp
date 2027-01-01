#include "settings/settings.h"

namespace uz::editor {
namespace {

using Value = std::variant<bool, double, std::string>;

const std::map<std::string, Value, std::less<>>& Defaults() {
    static const std::map<std::string, Value, std::less<>> values = {
        {"agent.attach", true},
        // The mode of a new conversation, as its place in AgentModes(): bypassPermissions. The owner's order of 31.12.2026 is that
        // the panel of the catalogue asks for no approval. The rules, the hooks and the deny list of the project load all the same.
        {"agent.permission", 4.0},
        {"agent.bypass", true},
        {"agent.model", std::string()},
        {"agent.effort", 0.0},
        {"agent.send-with-ctrl", false},
        {"agent.suggestions", false}, // each one uses a little of the limit of the account
        {"agent.timestamps", false},
        {"agent.pin-message", true},
        {"agent.escape-stops", true},
        {"agent.call", true},
        {"agent.focus-view", false},
        {"agent.context-warning", 50.0},
        {"agent.width", 420.0},
    };
    return values;
}

template <typename T>
T Look(const Settings& settings, std::string_view name, T otherwise) {
    for (const auto* from : {&settings.layers.editor, &Defaults()})
        if (const auto found = from->find(name); found != from->end())
            if (const T* value = std::get_if<T>(&found->second)) return *value;
    return otherwise;
}

} // namespace

bool Settings::On(std::string_view name) const { return Look(*this, name, false); }
float Settings::Number(std::string_view name) const { return static_cast<float>(Look(*this, name, 0.0)); }
std::string Settings::Text(std::string_view name) const { return Look(*this, name, std::string()); }

Json Settings::Kept() const {
    Json kept = Json::object();
    for (const auto& [name, value] : layers.editor) std::visit([&](const auto& each) { kept[name] = each; }, value);
    return kept;
}

void Settings::Read(const Json& kept) {
    if (!kept.is_object()) return;
    for (const auto& [name, value] : kept.items()) {
        if (!Defaults().contains(name)) continue;
        if (value.is_boolean()) layers.editor[name] = value.get<bool>();
        else if (value.is_number()) layers.editor[name] = value.get<double>();
        else if (value.is_string()) layers.editor[name] = value.get<std::string>();
    }
}

Settings& GetSettings() {
    static Settings settings;
    return settings;
}

} // namespace uz::editor
