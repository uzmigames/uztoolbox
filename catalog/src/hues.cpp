#include "hues.hpp"
#include "picture.hpp"
#include "renderer_tools.hpp"

#include <nlohmann/json.hpp>

#include <DirectXPackedVector.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <stdexcept>

namespace catalog {
namespace {



nlohmann::json parsed(const std::filesystem::path& file, const char* schema) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error(file.filename().string() + " is not there");
    auto j = nlohmann::json::parse(in);
    if (j.at("schema") != schema) throw std::runtime_error(file.filename().string() + " has an unknown format");
    return j;
}

std::array<std::uint8_t, 3> rgb(const std::string& hex) {
    if (hex.size() != 7 || hex[0] != '#') throw std::runtime_error("a colour that is not #rrggbb: " + hex);
    const auto v = std::stoul(hex.substr(1), nullptr, 16);
    return {static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)};
}

DyeSheet::Materials materials_of(const nlohmann::json& j, const std::filesystem::path& folder) {
    DyeSheet::Materials out;
    for (const auto& [name, m] : j.items()) {
        DyeMaterial one;
        const auto mask = m.at("mask").get<std::string>();
        one.mask = folder / std::filesystem::path(std::u8string(mask.begin(), mask.end()));
        for (const auto& a : m.at("areas")) {
            one.areas.push_back({a.at("name"), a.at("middle")});
            if (!(one.areas.back().middle > 0)) throw std::runtime_error("no middle for " + one.areas.back().name + " of " + name);
        }
        if (one.areas.size() > 4) throw std::runtime_error("more than four areas in " + name);
        out[name] = std::move(one);
    }
    return out;
}

const DyeMaterial* in(const DyeSheet::Materials& all, const std::string& name) {
    if (const auto at = all.find(name); at != all.end()) return &at->second;
    const std::string trial = "preview_";
    if (name.starts_with(trial)) if (const auto at = all.find(name.substr(trial.size())); at != all.end()) return &at->second;
    return nullptr;
}

}  // namespace

float linear_colour(std::uint8_t v) { const float c = v / 255.f; return c <= .04045f ? c / 12.92f : std::pow((c + .055f) / 1.055f, 2.4f); }

HueTable read_hues(const std::filesystem::path& folder) try {
    HueTable out;
    const auto j = parsed(folder / "hues.json", "uz.hues/1");
    if (j.at("steps") != kHueSteps) throw std::runtime_error("hues.json has not 64 steps");
    for (const auto& f : j.at("families")) out.families.push_back({f.at("id"), f.at("name")});
    for (const auto& h : j.at("hues")) {
        out.hues.push_back({h.at("number"), h.at("name"), h.at("family"), h.at("kind"), rgb(h.at("swatch")), {}, {}});
        if (out.hues.back().number != static_cast<int>(out.hues.size())) throw std::runtime_error("hues.json does not count from 1 without a gap");
    }
    const auto picture = read_picture(folder / "hues.png", 0, Cut::Whole);
    if (picture.width != kHueSteps || picture.height > kHueRows || out.hues.size() * 2 > std::size_t(picture.height)) throw std::runtime_error("hues.png is not 64 wide with two rows a hue, 4096 at most");
    out.strips.resize(std::size_t{kHueSteps} * kHueRows * 4);
    using DirectX::PackedVector::XMConvertFloatToHalf;
    for (int y = 0; y < picture.height; ++y) for (int x = 0; x < kHueSteps; ++x) {
        const auto* from = &picture.rgba[(std::size_t(y) * kHueSteps + x) * 4];
        auto* to = &out.strips[(std::size_t(y) * kHueSteps + x) * 4];
        const auto shift = [](std::uint8_t v) { return v == 127 || v == 128 ? 0.f : (v / 255.f - .5f) * 2; };   // half of 255 is no whole number: both next to it are nothing
        const float seen[] = {linear_colour(from[0]), linear_colour(from[1]), linear_colour(from[2]), from[3] / 255.f}, more[] = {shift(from[0]), shift(from[1]), 0, 1};
        for (int k = 0; k < 4; ++k) to[k] = XMConvertFloatToHalf((y & 1 ? more : seen)[k]);
    }
    for (auto& h : out.hues) {
        const auto seen = [&](int step) { const auto* p = &picture.rgba[(std::size_t(h.number - 1) * 2 * kHueSteps + step) * 4]; return std::array<std::uint8_t, 3>{p[0], p[1], p[2]}; };
        h.light = seen(43), h.dark = seen(20);
    }
    return out;
} catch (const std::exception& e) { throw std::runtime_error(std::string("the hues cannot be read: ") + e.what()); }

const DyeMaterial* DyeSheet::find(const std::string& material, const std::string& variant) const {
    for (const auto& [name, all] : variants) if (same_hue_word(name, variant)) if (const auto* m = in(all, material)) return m;
    return in(materials, material);
}

DyeSheet read_dye(const std::filesystem::path& file) try {
    DyeSheet out;
    const auto j = parsed(file, "uz.dye/1");
    out.materials = materials_of(j.at("materials"), file.parent_path());
    if (const auto v = j.find("variants"); v != j.end())
        for (const auto& [name, all] : v->items()) out.variants[name] = materials_of(all.contains("materials") && all["materials"].is_object() && !all["materials"].contains("mask") ? all["materials"] : all, file.parent_path());
    return out;
} catch (const std::exception& e) { throw std::runtime_error(std::string("the areas of the hues cannot be read: ") + e.what()); }

static std::string hue_word(const std::string& text) {
    std::string out;
    for (const auto c : text) if (std::isalnum(static_cast<unsigned char>(c)) || c & 0x80) out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}
bool same_hue_word(const std::string& a, const std::string& b) { return hue_word(a) == hue_word(b); }

bool may_dye(const std::string& material) {
    std::string low;
    for (const auto c : material) low += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* word : {"eye", "teeth", "tooth", "fang", "claw", "mouth", "tongue", "gum", "glass", "cornea", "nail", "lash", "tear"})
        if (const auto at = low.find(word); at != std::string::npos && (at == 0 || !std::isalpha(static_cast<unsigned char>(low[at - 1])))) return false;
    return true;
}

std::vector<DyeRow> dye_rows(const std::vector<DyePart>& parts, const DyeSheet& sheet, const std::string& variant) {
    std::vector<DyeRow> rows;
    const auto add = [&](const DyePart& part, const std::string& name, DyeRow::Place place) {
        auto group = part.choice;
        if (!group.empty()) group[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(group[0])));
        auto at = std::find_if(rows.begin(), rows.end(), [&](const DyeRow& r) { return r.group == group && same_hue_word(r.name, name); });
        if (at == rows.end()) at = rows.insert(rows.end(), DyeRow{group, name, part.label, {}});
        at->places.push_back(std::move(place));
    };
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        if (!(p.middle > 0)) continue;
        const int material = static_cast<int>(i);
        if (const auto* m = sheet.find(p.material, variant)) {
            for (std::size_t k = 0; k < m->areas.size(); ++k) add(p, m->areas[k].name, {material, static_cast<int>(k), m->areas[k].middle * p.light, m->mask});
        } else if (may_dye(p.material)) {
            auto name = p.material.starts_with("preview_") ? p.material.substr(8) : p.material;
            std::replace(name.begin(), name.end(), '_', ' ');
            add(p, name.empty() ? "All of it" : name, {material, 0, p.middle, {}});
        }
    }
    std::stable_sort(rows.begin(), rows.end(), [](const DyeRow& a, const DyeRow& b) { return a.group < b.group; });   // the creature first, then each piece of tack
    return rows;
}

std::vector<Dyeing> dyeings(std::size_t materials, const std::vector<DyeRow>& rows, const std::map<std::string, int>& hues) {
    std::vector<Dyeing> out;
    for (const auto& row : rows) {
        const auto at = hues.find(row.kept());
        if (at == hues.end() || at->second <= 0) continue;
        out.resize(materials);
        for (const auto& p : row.places) {
            auto& d = out[p.material];
            d.mask = p.mask;
            d.hues[p.channel] = static_cast<unsigned>(at->second);
            d.middles[p.channel] = p.middle;
        }
    }
    return out;
}

float middle_light(std::vector<float> light) {
    if (light.empty()) return 0;
    const auto half = light.begin() + static_cast<std::ptrdiff_t>(light.size() / 2);
    std::nth_element(light.begin(), half, light.end());
    return std::max(*half, 1e-4f);
}

void HueCard::take(Renderer& renderer, const HueTable& table) {
    strips_ = {};
    if (table.strips.empty()) return;
    const auto d = picture_of(kHueSteps, kHueRows, gpu::Format::RGBA16Float, gpu::Usage::ShaderResource, "the strips of the hues");
    const uz::RHISubresourceData first{table.strips.data(), kHueSteps * 8};
    strips_.texture = renderer.device()->texture(d, {&first, 1});
    strips_.view = renderer.device()->view(strips_.texture, gpu::Usage::ShaderResource);
}

std::vector<Dyed> HueCard::lay(Renderer& renderer, const std::vector<Dyeing>& dyes) {
    std::vector<Dyed> out;
    if (!strips_.view) return out;
    if (masks_.size() > 24) std::erase_if(masks_, [&](const auto& m) { return std::none_of(dyes.begin(), dyes.end(), [&](const Dyeing& d) { return d.mask == m.first; }); });
    for (const auto& d : dyes) {
        auto& to = out.emplace_back();
        if (d.hues == std::array<unsigned, 4>{}) continue;
        if (d.mask.empty()) {
            if (!whole_.view) whole_ = renderer.upload(Picture{1, 1, {255, 0, 0, 0}}, Texel::Data, false);
            to.mask = whole_.view;
        } else {
            auto& mask = masks_[d.mask];
            if (!mask.view) mask = renderer.upload(read_picture(d.mask, 0, Cut::Whole), Texel::Data, true);
            to.mask = mask.view;
        }
        to.hues = d.hues;
        to.middles = d.middles;
    }
    return out;
}

}  // namespace catalog
