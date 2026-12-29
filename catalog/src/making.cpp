#include "making.hpp"
#include "system.hpp"

#include <nlohmann/json.hpp>

#include <fstream>

namespace catalog {

std::filesystem::path making_file(const std::filesystem::path& cache, const std::string& id) {
    std::string name;
    for (const char c : id) name += c == '/' ? "__" : std::string(1, c);
    return cache / "making" / wide(name + ".json");
}

std::optional<Making> read_making(const std::filesystem::path& file) {
    try {
        std::ifstream in(file, std::ios::binary);
        if (!in) return {};
        const auto j = nlohmann::json::parse(in);
        Making m;
        m.step = j.value("step", ""), m.line = j.value("line", "");
        m.line_at = j.value("line_at", 0.), m.sure = j.value("sure", false);
        for (const auto& p : j.value("pictures", nlohmann::json::array())) {
            Making::Pic pic;
            pic.path = p.value("path", ""), pic.name = p.value("name", ""), pic.step = p.value("step", "");
            pic.width = p.value("w", 0), pic.height = p.value("h", 0), pic.time = p.value("t", 0.);
            if (!pic.path.empty() && pic.width > 0 && pic.height > 0) m.pictures.push_back(std::move(pic));
        }
        if (const auto holo = j.find("holo"); holo != j.end() && holo->is_object()) {
            m.holo = holo->value("glb", ""), m.holo_key = holo->value("key", ""), m.holo_step = holo->value("step", "");
            if (m.holo.empty() || m.holo_key.empty()) m.holo.clear(), m.holo_key.clear();
        }
        return m;
    } catch (const std::exception&) {
        return {};
    }
}

}
