#include "mounts.hpp"

#include <nlohmann/json.hpp>

#include <fstream>
#include <stdexcept>

namespace catalog {

namespace {
// A file of the table: a relative path that stays below its folder.
std::string below(const nlohmann::json& from, const char* key) {
    const auto text = from.value(key, "");
    const std::filesystem::path path(std::u8string(text.begin(), text.end()));
    if (path.has_root_path() || text.find(':') != std::string::npos || path.lexically_normal().string().starts_with("..")) throw std::runtime_error("mounts: \"" + text + "\" is not below its folder");
    return text;
}
}  // namespace

std::vector<Mount> read_mounts(const std::filesystem::path& file) try {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("mounts: cannot be opened");
    const auto all = nlohmann::json::parse(in);
    if (all.value("format", "") != "uz.mounts/1") throw std::runtime_error("mounts: not a table of the format uz.mounts/1");
    std::vector<Mount> out;
    for (const auto& one : all.at("mounts")) {
        Mount m{.name = one.at("name"), .picture = one.value("picture", ""), .figure = one.at("figure"), .riding = below(one, "riding"), .bare = one.value("bare", false)};
        if (m.name.empty() || m.figure.empty() || m.figure.find_first_of("/\\:.") != std::string::npos) throw std::runtime_error("mounts: an entry without its name or the name of its figure");
        for (const auto& c : one.value("coats", nlohmann::json::array())) {
            Mount::Coat coat{.name = c.at("name"), .picture = c.value("picture", ""), .saddle = c.value("saddle", "")};
            const auto materials = c.value("maps", nlohmann::json::object());
            for (const auto& [material, maps] : materials.items()) coat.maps[material] = {below(maps, "colour"), below(maps, "normal"), below(maps, "orm")};
            m.coats.push_back(std::move(coat));
        }
        if (m.picture.empty() && !m.coats.empty()) m.picture = m.coats.front().picture;
        out.push_back(std::move(m));
    }
    return out;
} catch (const nlohmann::json::exception& e) { throw std::runtime_error(std::string("mounts: ") + e.what()); }

}  // namespace catalog
