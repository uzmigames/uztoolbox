#include "paint_live.hpp"
#include "renderer.hpp"
#include "renderer_tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <future>
#include <map>
#include <stdexcept>
#include <thread>

namespace catalog {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr int kBare = 153, kAnother = 10, kFreshSide = 1024;   // sRGB of what is not painted yet (UNPAINTED of uz_paint.py); so far a colour has to be off; pixels
constexpr double kBuilt = 60;                                  // seconds: a preview that is so much newer than the finished maps was made from them, and not from some before
constexpr double kQuiet = 900;                                 // seconds: an older note was left by a paint that was stopped (NOW_SECONDS in portal.py)

double seconds_of(const fs::path& file) {
    std::error_code none;
    const auto time = fs::last_write_time(file, none);
    return none ? 0 : std::chrono::duration<double>(std::chrono::clock_cast<std::chrono::system_clock>(time).time_since_epoch()).count();
}

json read_json(const fs::path& file) {   // null when it is not there, or only half written
    std::ifstream in(file, std::ios::binary);
    return in ? json::parse(in, nullptr, false) : json();
}

template <class T> T value(const json& j, const char* key, T other) {
    if (!j.is_object()) return other;
    const auto at = j.find(key);
    try { return at == j.end() ? other : at->get<T>(); } catch (const json::exception&) { return other; }
}

fs::path map_of(const fs::path& folder, const std::string& set, const char* kind) { return folder / fs::path(std::u8string(set.begin(), set.end()) += u8"_").concat(kind).concat(".png"); }

Picture halved(const Picture& from, int side) {   // by whole steps, each the middle of its pixels
    const int step = std::max(1, std::max(from.width, from.height) / side);
    if (step == 1) return from;
    Picture to{from.width / step, from.height / step, {}};
    to.rgba.resize(std::size_t(to.width) * to.height * 4);
    for (int y = 0; y < to.height; ++y)
        for (int x = 0; x < to.width; ++x)
            for (int c = 0; c < 4; ++c) {
                int sum = 0;
                for (int j = 0; j < step; ++j)
                    for (int i = 0; i < step; ++i) sum += from.rgba[(std::size_t(y * step + j) * from.width + x * step + i) * 4 + c];
                to.rgba[(std::size_t(y) * to.width + x) * 4 + c] = static_cast<std::uint8_t>(sum / (step * step));
            }
    return to;
}

// White where the two are not the same, with a soft edge; `before` without pixels: where it is not the grey of what waits.
Picture fresh_of(const Picture& now, const Picture& before, float& share) {
    const int w = now.width, h = now.height;
    std::vector<std::uint8_t> on(std::size_t(w) * h);
    std::size_t count = 0;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const auto* a = &now.rgba[(std::size_t(y) * w + x) * 4];
            const auto* b = before.rgba.empty() ? nullptr : &before.rgba[(std::size_t(y * before.height / h) * before.width + x * before.width / w) * 4];
            int off = 0;
            for (int c = 0; c < 3; ++c) off = std::max(off, std::abs(a[c] - (b ? b[c] : kBare)));
            if (off > kAnother) on[std::size_t(y) * w + x] = 255, ++count;
        }
    share = static_cast<float>(count) / static_cast<float>(on.size());
    Picture out{w, h, std::vector<std::uint8_t>(on.size() * 4, 255)};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            int sum = 0;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i) sum += on[std::size_t(std::clamp(y + j, 0, h - 1)) * w + std::clamp(x + i, 0, w - 1)];
            std::fill_n(&out.rgba[(std::size_t(y) * w + x) * 4], 3, static_cast<std::uint8_t>(sum / 9));
        }
    return out;
}

}  // namespace

PaintState read_paint(const fs::path& folder, const std::string& set) {
    PaintState s;
    s.set = set;
    for (const auto& r : value(read_json(folder / "stack.json"), "regions", json::array())) s.materials.push_back(value(r, "name", std::string()));
    std::map<int, PaintVersion> found;
    const auto look = [&](const fs::path& in, fs::path PaintVersion::*as) {
        std::error_code none;
        for (fs::directory_iterator it(in, none), end; !none && it != end; it.increment(none)) {
            const auto name = it->path().filename().string();
            if (name.empty() || name.size() > 8 || !std::all_of(name.begin(), name.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) continue;
            const double time = seconds_of(map_of(it->path(), set, "BaseColor"));
            const auto said = time > 0 ? read_json(it->path() / "progress.json") : json();
            if (!said.is_object()) continue;
            auto& v = found[std::stoi(name)];
            v.number = std::stoi(name);
            v.*as = it->path();
            v.time = v.time > 0 ? std::min(v.time, time) : time;
            v.done = value(said, "done", std::vector<std::string>{});
            v.total = value(said, "total", 0);
            v.whole = v.whole || value(said, "export", false);
        }
    };
    look(folder / "progress", &PaintVersion::folder);
    look(folder / "progress/steps", &PaintVersion::kept);
    for (auto& [number, v] : found) s.versions.push_back(std::move(v));
    std::stable_sort(s.versions.begin(), s.versions.end(), [](const auto& x, const auto& y) { return x.time < y.time; });   // a paint begun again counts from 1 over what an earlier one left
    const auto note = folder / "progress/now.json";
    auto said = read_json(note);
    for (int again = 0; said.is_discarded() && again < 4; ++again) {   // it is being written
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        said = read_json(note);
    }
    if (said.is_object()) {
        s.now = value(said, "now", std::string());
        s.waiting = value(said, "painted", std::vector<std::string>{});
        s.exporting = value(said, "export", false);
        s.told = seconds_of(note);
    }
    return s;
}

std::string paint_doing(const PaintState& paint, double now) {
    const auto* last = paint.versions.empty() ? nullptr : &paint.versions.back();
    const double word = std::max(paint.told, last ? last->time : 0);
    if (now - word > kQuiet) return {};
    std::string what, names;
    for (const auto& name : paint.waiting) names += (names.empty() ? "" : ", ") + name;
    double since = paint.told;
    if (!paint.now.empty()) what = paint.now;
    else if (paint.exporting) what = names.empty() ? "the finished maps are written" : names + " comes onto the model";
    else if (!names.empty()) what = names + " is painted, its look comes";
    else if (last && !last->finished()) what = "the next material is made ready", since = word;
    else return {};
    const int seconds = static_cast<int>(std::max(0., now - since));
    return what + ", " + std::to_string(seconds / 60) + (seconds % 60 < 10 ? ":0" : ":") + std::to_string(seconds % 60);
}

bool paint_gives_way(const PaintState& paint, double preview_time, bool preview_painted, double now) {
    if (paint.versions.empty()) return true;
    const auto& last = paint.versions.back();
    if (!preview_painted || preview_time <= last.time) return false;
    return (last.whole && preview_time > last.time + kBuilt) || now - std::max(last.time, paint.told) > kQuiet;
}

std::vector<PaintMoment> paint_moments(const std::vector<PaintState>& sets) {
    std::vector<PaintMoment> all;
    for (int s = 0; s < static_cast<int>(sets.size()); ++s)
        for (int v = 0; v < static_cast<int>(sets[s].versions.size()); ++v) all.push_back({s, v, sets[s].versions[v].time});
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.time < b.time; });
    return all;
}

std::vector<int> paint_at(const std::vector<PaintMoment>& moments, int at, std::size_t sets) {
    std::vector<int> seen(sets, -1);
    for (int i = 0; i <= at && i < static_cast<int>(moments.size()); ++i) seen[moments[i].set] = std::max(seen[moments[i].set], moments[i].version);
    return seen;
}

PaintPictures load_paint(const PaintVersion& version, const std::string& set, const PaintVersion* before) {
    const auto& folder = version.folder.empty() ? version.kept : version.folder;
    const auto read = [&](const char* kind) {
        return std::async(std::launch::async, [file = map_of(folder, set, kind)] {
            std::error_code none;
            return fs::exists(file, none) ? read_picture(file, 0, Cut::Whole) : Picture{};
        });
    };
    auto base = read("BaseColor"), normal = read("Normal"), orm = read("ORM"), ao = read("AO"), glow = read("Emissive");
    Picture old;
    if (before) try {   // the one before may be taken away at this moment: then the whole version is new
        old = halved(read_picture(map_of(before->folder.empty() ? before->kept : before->folder, set, "BaseColor"), 0, Cut::Whole), kFreshSide);
    } catch (const std::exception&) {}
    PaintPictures out{base.get(), normal.get(), orm.get(), glow.get(), {}, 0};
    const auto shade = ao.get();
    if (out.base.rgba.empty()) throw std::runtime_error("This version of the paint is gone.");
    if (!shade.rgba.empty() && shade.rgba.size() == out.orm.rgba.size())
        for (std::size_t i = 0; i < shade.rgba.size(); i += 4) out.orm.rgba[i] = shade.rgba[i];   // as the preview has it (Pipeline/creature/glb_preview.py)
    if (std::none_of(out.glow.rgba.begin(), out.glow.rgba.end(), [n = 0](std::uint8_t v) mutable { return n++ % 4 != 3 && v > 2; })) out.glow = {};
    out.fresh = fresh_of(halved(out.base, kFreshSide), old, out.share);
    return out;
}

void Timeline::grow(int count) {
    count_ = std::max(0, count);
    if (follows_ || at_ >= count_) at_ = count_ - 1;
    if (at_ < 0 && count_ > 0) at_ = 0;
    if (!count_) live();
}

void Timeline::go(int at) {
    playing_ = follows_ = false;
    at_ = std::clamp(at, count_ ? 0 : -1, count_ - 1);
}

void Timeline::live() {
    playing_ = false;
    follows_ = true;
    at_ = count_ - 1;
}

void Timeline::play() {
    if (count_ < 2) return live();
    if (at_ >= count_ - 1) at_ = 0;
    follows_ = false;
    playing_ = true;
    left_ = pace;
}

void Timeline::pause() { playing_ = follows_ = false; }

bool Timeline::tick(double seconds) {
    if (!playing_ || (left_ -= seconds) > 0) return false;
    left_ = pace;   // a late picture does not make the next one hurry
    if (at_ < count_ - 1) ++at_;
    if (at_ >= count_ - 1) live();
    return true;
}

float fresh_light(double seconds) {
    if (seconds < 0 || seconds >= fresh_seconds) return 0;
    const double rise = .12, hold = .55;
    const double by = seconds < rise ? seconds / rise : seconds < hold ? 1 : 1 - (seconds - hold) / (fresh_seconds - hold);
    return static_cast<float>(by * by * (3 - 2 * by));
}

// ---- on the card

void Renderer::paint(const std::vector<PaintMaps>& sets) {
    if (!loaded_ || (sets.empty() && !own_look_)) return;
    if (!own_look_) own_look_ = OwnLook{model_.materials, painted_, available_, maps_.size()};
    model_.materials = own_look_->materials;
    painted_ = own_look_->painted;
    available_ = own_look_->available;
    maps_.resize(own_look_->maps);
    fresh_.clear();
    const auto lay = [&](const Texture& map) { return map.view ? (maps_.push_back(map), static_cast<int>(maps_.size()) - 1) : -1; };
    std::vector<char> laid(model_.materials.size(), 0);
    for (const auto& s : sets) {
        int base = -2, normal = -1, orm = -1, glow = -1, fresh = -1;
        for (std::size_t i = 0; i < model_.materials.size(); ++i) {
            auto& m = model_.materials[i];
            if (m.name != s.set && m.name != "preview_" + s.set && !(sets.size() == 1 && model_.materials.size() == 2 && i == 0)) continue;   // the last one is for what has none
            if (base == -2) base = lay(s.base), normal = lay(s.normal), orm = lay(s.orm), glow = lay(s.glow), fresh = lay(s.fresh);
            m.color = {1, 1, 1, m.color.w};
            m.metallic = orm >= 0 ? 1.f : 0.f;
            m.roughness = orm >= 0 ? 1.f : .6f;
            m.base = base;
            if (normal >= 0) m.normal = normal;
            m.orm = m.ao = orm;
            m.glow = glow;
            m.emissive = glow >= 0 ? DirectX::XMFLOAT3(1, 1, 1) : DirectX::XMFLOAT3(0, 0, 0);
            m.tiling.repeat = 0;
            laid[i] = 1;
            fresh_.push_back({static_cast<int>(i), fresh, m.glow, m.emissive});
        }
    }
    if (!painted_ && !fresh_.empty()) {   // the rest of it stays as it was: its occlusion on grey
        for (std::size_t i = 0; i < laid.size(); ++i) if (auto& m = model_.materials[i]; !laid[i]) {
            m.color = {kUnpainted, kUnpainted, kUnpainted, m.color.w};
            m.tiling.repeat = 0;
            m.fabric = false;
        }
        painted_ = true;
    }
    for (const auto& m : model_.materials)
        available_ |= (m.base >= 0 ? MapColor : 0) | (m.normal >= 0 ? MapNormal : 0) | (m.orm >= 0 ? MapOrm : 0) | (m.ao >= 0 ? MapAo : 0) | (m.glow >= 0 ? MapGlow : 0) | (m.relief.height >= 0 ? MapHeight : 0);
    if (sets.empty()) own_look_.reset();
    forget_mesh();
    ++studio_changed;
}

void Renderer::paint_light(const std::string& set, float strength) {
    for (const auto& f : fresh_) {
        auto& m = model_.materials[f.material];
        if (f.fresh < 0 || (m.name != set && m.name != "preview_" + set && fresh_.size() > 1)) continue;
        m.glow = strength > 0 ? f.fresh : f.glow;
        m.emissive = strength > 0 ? DirectX::XMFLOAT3(1.f * strength, .34f * strength, .03f * strength) : f.emissive;
    }
    forget_mesh();
    ++studio_changed;
}

Renderer::PaintMaps Renderer::bring_paint(const std::string& set, const PaintPictures& p) {   // by the thread that loads
    PaintMaps out{set, {}, {}, {}, {}, {}};
    const auto up = [&](const Picture& picture, Texel texel) { return picture.rgba.empty() ? Texture{} : upload(picture, texel, true, true); };
    out.base = up(p.base, Texel::Color);
    out.normal = up(p.normal, Texel::Normal);
    out.orm = up(p.orm, Texel::Data);
    out.glow = up(p.glow, Texel::Color);
    out.fresh = up(p.fresh, Texel::Color);
    device_->rhi().WaitForCopies();
    return out;
}

void Renderer::finish_paint(const PaintMaps& maps) {   // by the thread that draws
    for (const auto* map : {&maps.base, &maps.normal, &maps.orm, &maps.glow, &maps.fresh}) if (map->view) context_->generate_mips(map->view);
}

}  // namespace catalog
