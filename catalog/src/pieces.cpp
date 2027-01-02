#include "pieces.hpp"

#include "fall.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>

namespace catalog {
namespace {

std::string plain(const std::string& name) {   // letters and digits alone, small
    std::string out;
    for (const unsigned char c : name) if (std::isalnum(c) || c >= 0x80) out += static_cast<char>(std::tolower(c));
    return out;
}

bool cut_front(std::string& s, const char* what) { if (!s.starts_with(what)) return false; s.erase(0, std::char_traits<char>::length(what)); return true; }
bool cut_end(std::string& s, const char* what) { if (!s.ends_with(what)) return false; s.resize(s.size() - std::char_traits<char>::length(what)); return true; }

std::string bare(std::string name) {   // without what a tool has put before or behind it
    while (cut_front(name, "preview_") || cut_front(name, "SM_") || cut_front(name, "SK_")) {}
    if (name.size() > 4 && name[name.size() - 4] == '.' && std::all_of(name.end() - 3, name.end(), [](unsigned char c) { return std::isdigit(c); })) name.resize(name.size() - 4);   // Blender's second of a name
    if (name.size() > 5 && std::isdigit(static_cast<unsigned char>(name.back())) && name.compare(name.size() - 5, 4, "_LOD") == 0) name.resize(name.size() - 5);
    cut_end(name, "_Low");
    return name;
}

bool is_garment(const std::string& name) {   // what a human figure wears under everything
    static const std::set<std::string> known{"linen", "linens", "underwear", "undergarment", "undergarments", "underclothes", "smallclothes", "basegarment", "briefs", "bra", "loincloth"};
    return known.contains(plain(name));
}

}  // namespace

bool same_piece(const std::string& a, const std::string& b) { return plain(a) == plain(b); }

std::string piece_name(const std::string& node) {
    std::string name = bare(node);
    const bool side = cut_end(name, "_L") || cut_end(name, "_R") || cut_end(name, ".L") || cut_end(name, ".R");
    std::string out;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = static_cast<unsigned char>(name[i]);
        const bool starts = i > 0 && std::isupper(c) && std::islower(static_cast<unsigned char>(name[i - 1]));
        if (c == '_' || c == ' ' || c == '-') { if (!out.empty() && out.back() != ' ') out += ' '; continue; }
        if (starts) out += ' ';
        out += static_cast<char>(out.empty() ? std::toupper(c) : std::tolower(c));
    }
    while (out.ends_with(' ')) out.pop_back();
    if (out.empty()) return "Unnamed";
    return side && !out.ends_with('s') ? out + 's' : out;
}

std::vector<Piece> pieces_of(const Model& model, const PieceTable& table) {
    std::set<int> bodies;   // the objects that wear the paint of a body: they are called after the creature
    for (const auto& d : model.draws) {
        const auto paint = bare(model.materials[d.material].name);
        if (paint == "Body" || paint.starts_with("Skin")) bodies.insert(d.object);
    }
    std::vector<Piece> out;
    for (std::size_t i = 0; i < model.draws.size() && i < Hidden().size(); ++i) {
        const auto& d = model.draws[i];
        if (!model.objects[d.object].choice.empty()) continue;
        const auto& node = model.objects[d.object].name;
        const auto& paint = model.materials[d.material].name;
        std::string name = bodies.contains(d.object) ? "Body" : piece_name(node);
        for (const auto& [group, members] : table.pieces)
            if (std::any_of(members.begin(), members.end(), [&](const std::string& m) { return same_piece(m, node) || same_piece(m, paint) || same_piece(bare(m), bare(paint)) || same_piece(m, name); })) { name = group; break; }
        auto at = std::find_if(out.begin(), out.end(), [&](const Piece& p) { return same_piece(p.name, name); });
        if (at == out.end()) at = out.insert(out.end(), Piece{.name = name});
        at->draws.push_back(i);
        at->triangles += std::size_t{d.index_count / 3} * d.instances;
        at->always = at->always || is_garment(name) || is_garment(bare(node)) || is_garment(bare(paint)) || std::any_of(table.always.begin(), table.always.end(), [&](const std::string& a) { return same_piece(a, name) || same_piece(a, node); });
    }
    return out;
}

std::vector<WornOne> choices_of(const Mesh& mesh) {
    std::vector<WornOne> out;
    for (const auto& o : mesh.objects) {
        if (o.choice.empty() || o.label.empty()) continue;   // without a label it is no piece to put on: it is there while none of them is worn (the coat under a saddle)
        auto to = std::find_if(out.begin(), out.end(), [&](const WornOne& c) { return c.name == o.choice; });
        if (to == out.end()) to = out.insert(out.end(), WornOne{.name = o.choice});
        auto at = std::find_if(to->options.begin(), to->options.end(), [&](const Option& p) { return p.label == o.label; });
        if (at == to->options.end()) at = to->options.insert(to->options.end(), Option{.label = o.label});
        if (at->picture.empty()) at->picture = o.picture;
        at->triangles += o.triangles;
    }
    return out;
}

PieceTable read_pieces(const std::filesystem::path& file) {
    PieceTable out;
    std::ifstream in(file, std::ios::binary);
    if (!in) return out;
    try {
        const auto j = nlohmann::json::parse(in);
        out.pieces = j.value("pieces", out.pieces);
        out.always = j.value("always", out.always);
    } catch (const nlohmann::json::exception& e) {
        fall::note("pieces.json: %s", e.what());
        out = {};
    }
    return out;
}

bool PieceChoice::shows(const Piece& piece, const std::vector<Piece>& all) const {
    if (piece.always) return true;
    if (!only.empty() && std::any_of(all.begin(), all.end(), [&](const Piece& p) { return same_piece(p.name, only); })) return same_piece(piece.name, only);
    return std::none_of(hidden.begin(), hidden.end(), [&](const std::string& h) { return same_piece(h, piece.name); });
}

}  // namespace catalog
