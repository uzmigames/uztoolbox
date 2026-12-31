#pragma once
#include <json.hpp>
#include <string>

namespace uz::editor {

/// Keeps the order of the file, so that saving changes only what the person changed.
using Json = nlohmann::ordered_json;

/// Text for a file that people read and compare: one line for each value, and short lists such as a color in one line.
std::string JsonText(const Json& json);
/// The shortest text that gives the same number, so that 0.1 does not become 0.10000000149.
Json ShortNumber(float number);

} // namespace uz::editor
