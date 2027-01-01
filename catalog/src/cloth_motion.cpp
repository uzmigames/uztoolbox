#include "cloth_motion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace catalog {
namespace {

constexpr int kSide = 512;             // of a map that is not there yet
constexpr int kNear = 4;               // vertices of the piece that a point of the cloth reads
constexpr std::size_t kUndo = 24;
constexpr const char* kChannel[4] = {"r", "g", "b", "a"};
constexpr const char* kMeans[4] = {"reach", "inward", "pull back", "damping"};

unsigned long long now_ms() {
    return static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

ImU32 heat(float v, int alpha) {   // 0 blue, over cyan, green and yellow to red at 1
    v = std::clamp(v, 0.f, 1.f) * 4;
    const auto part = [&](float from) { return std::clamp(v - from, 0.f, 1.f); };
    const float r = part(2), g = part(0) - part(3), b = 1 - part(1);
    return IM_COL32(static_cast<int>(r * 255), static_cast<int>(g * 255), static_cast<int>(b * 255), alpha);
}

}  // namespace

const std::vector<ClothMotion::Command>& ClothMotion::commands() {
    static const std::vector<Command> all{
        {"view", "r|g|b|a|off", "lays one channel of the map over the cloth in colours, blue 0 to red 255: r reach, g inward, b pull back, a damping"},
        {"brush", "add|smooth|set", "what the brush does to the channel that is shown"},
        {"size", "centimetres", "the radius of the brush"},
        {"strength", "-1 to 1", "how much one touch changes; below 0 the brush Add takes away"},
        {"value", "0 to 1", "what the brush Set writes, and fill"},
        {"dab", "x y z", "one touch of the brush at this place of the piece, metres, in the pose the set is bound in"},
        {"fill", "", "the whole channel to the value"},
        {"start", "", "all four channels to what a soft cloak begins with"},
        {"undo", "", "takes the last touch back"},
        {"save", "", "writes the map; the cloth of the game files is made from it"},
        {"reload", "", "reads the file again and drops what is not saved"},
        {"status", "", "what is shown, the brush, and whether something is not saved"},
    };
    return all;
}

bool ClothMotion::open(const ArmourSet& outfit) {
    ClothMotion before = std::exchange(*this, {});
    if (outfit.motion.empty()) return false;
    const auto& piece = outfit.motion.front();
    file_ = piece.map;
    if (before.file_ == file_) {   // the files of the set were read again: what is shown and the brush stay, and what was painted and not saved
        view_ = before.view_, brush_ = before.brush_, size_ = before.size_, strength_ = before.strength_, value_ = before.value_;
        if (before.unsaved_) map_ = std::move(before.map_), before_ = std::move(before.before_), seen_ = before.seen_, unsaved_ = true;
    }
    auto told = file_;
    if (std::ifstream in(told.replace_extension(".json"), std::ios::binary); in) {
        try {
            const auto j = nlohmann::json::parse(in).at("channels");
            scale_.reach = j.at("r").value("cm_at_255", scale_.reach * 100) / 100;
            scale_.inward = j.at("g").value("cm_at_254", scale_.inward * 100) / 100;
            scale_.ball = j.at("g").value("ball_cm", scale_.ball * 100) / 100;
            scale_.drive = j.at("b").value("share_in_a_60th_at_255", scale_.drive);
            scale_.damping = j.at("a").value("per_second_at_255", scale_.damping);
        } catch (const std::exception& e) { said_ = std::string("the scale beside the map cannot be read: ") + e.what(); }
    }
    if (!unsaved_) read();
    bind(outfit);
    dirty_ = true;
    return true;
}

void ClothMotion::read() {
    std::error_code gone;
    if (std::filesystem::exists(file_, gone)) {
        Picture got = read_picture(file_);
        if (got.width < 2 || got.height < 2) throw std::runtime_error("the map is empty");
        if (!map_.rgba.empty() && (got.width != map_.width || got.height != map_.height)) throw std::runtime_error("the map has another size than before: choose the set again");
        map_ = std::move(got);
        seen_ = std::filesystem::last_write_time(file_, gone);
    } else if (map_.rgba.empty()) {   // none yet: nothing held, nothing pulled, the damping of a cloak
        map_.width = map_.height = kSide;
        map_.rgba.resize(std::size_t{kSide} * kSide * 4);
        for (std::size_t i = 0; i < map_.rgba.size(); i += 4) map_.rgba[i] = 255, map_.rgba[i + 1] = 255, map_.rgba[i + 2] = 0, map_.rgba[i + 3] = 85;
        unsaved_ = true;
    }
}

void ClothMotion::bind(const ArmourSet& outfit) {
    const auto& piece = outfit.motion.front();
    const int w = map_.width, h = map_.height;
    texel_at_.assign(std::size_t(w) * h, {});
    texel_on_.assign(std::size_t(w) * h, 0);
    const auto uv = [&](std::uint32_t v, float& x, float& y) { x = piece.uv[v * 2] * w - .5f, y = piece.uv[v * 2 + 1] * h - .5f; };
    for (std::size_t t = 0; t + 2 < piece.triangles.size(); t += 3) {   // where each texel lies on the piece
        const std::uint32_t a = piece.triangles[t], b = piece.triangles[t + 1], c = piece.triangles[t + 2];
        float ax, ay, bx, by, cx, cy;
        uv(a, ax, ay), uv(b, bx, by), uv(c, cx, cy);
        const float area = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
        if (std::abs(area) < 1e-9f) continue;
        const int x0 = std::max(0, static_cast<int>(std::floor(std::min({ax, bx, cx})))), x1 = std::min(w - 1, static_cast<int>(std::ceil(std::max({ax, bx, cx}))));
        const int y0 = std::max(0, static_cast<int>(std::floor(std::min({ay, by, cy})))), y1 = std::min(h - 1, static_cast<int>(std::ceil(std::max({ay, by, cy}))));
        for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
            const float wb = ((x - ax) * (cy - ay) - (cx - ax) * (y - ay)) / area, wc = ((bx - ax) * (y - ay) - (x - ax) * (by - ay)) / area, wa = 1 - wb - wc;
            if (wa < -.02f || wb < -.02f || wc < -.02f) continue;
            const std::size_t i = std::size_t(y) * w + x;
            texel_at_[i] = piece.at[a] * wa + piece.at[b] * wb + piece.at[c] * wc;
            texel_on_[i] = 1;
        }
    }
    of_point_.clear(), rest_.clear();
    for (const auto& flap : outfit.flaps) {   // the fine net between the chains, as the one who wears it makes it
        constexpr int fine = 2;
        const std::size_t wide = (flap.columns.size() - 1) * fine + 1, high = (flap.columns[0].points.size() - 1) * fine + 1;
        std::vector<Vec3> rest;
        for (std::size_t y = 0; y < high; ++y) for (std::size_t x = 0; x < wide; ++x) {
            const auto along = [&](std::size_t c) { const auto& p = flap.columns[c].points; const std::size_t r = std::min(y / fine, p.size() - 2); return mix(p[r], p[r + 1], static_cast<float>(y - r * fine) / fine); };
            const std::size_t c = std::min(x / fine, flap.columns.size() - 2);
            rest.push_back(mix(along(c), along(c + 1), static_cast<float>(x - c * fine) / fine));
        }
        std::vector<std::vector<std::uint32_t>> reads;
        for (const auto& p : rest) {
            std::array<std::pair<float, std::uint32_t>, kNear> best;
            best.fill({1e30f, 0});
            for (std::uint32_t v = 0; v < piece.at.size(); ++v) {
                const Vec3 d = piece.at[v] - p;
                const float far = dot(d, d);
                if (far >= best.back().first) continue;
                best.back() = {far, v};
                for (int k = kNear - 1; k > 0 && best[k].first < best[k - 1].first; --k) std::swap(best[k], best[k - 1]);
            }
            std::vector<std::uint32_t> texels;
            for (const auto& [far, v] : best) if (far < 1e29f) {
                const int x = std::clamp(static_cast<int>(piece.uv[v * 2] * w), 0, w - 1), y = std::clamp(static_cast<int>(piece.uv[v * 2 + 1] * h), 0, h - 1);
                texels.push_back(static_cast<std::uint32_t>(y * w + x));
            }
            reads.push_back(std::move(texels));
        }
        of_point_.push_back(std::move(reads));
        rest_.push_back(std::move(rest));
    }
}

std::array<float, 4> ClothMotion::at_point(std::size_t flap, std::size_t point) const {
    std::array<float, 4> out{1, 1, 0, 1 / 3.f};
    if (flap >= of_point_.size() || point >= of_point_[flap].size() || of_point_[flap][point].empty()) return out;
    const auto& reads = of_point_[flap][point];
    for (int k = 0; k < 4; ++k) {
        float sum = 0;
        for (const auto t : reads) sum += map_.rgba[std::size_t{t} * 4 + k];
        out[k] = sum / (255 * static_cast<float>(reads.size()));
    }
    return out;
}

void ClothMotion::lay(Dressed& dressed) const {
    for (std::size_t f = 0; f < of_point_.size(); ++f) {
        const std::size_t count = std::min(of_point_[f].size(), dressed.rest(f).size());
        std::vector<float> reach(count), inward(count), drive(count), damping(count);
        for (std::size_t i = 0; i < count; ++i) {
            const auto v = at_point(f, i);
            reach[i] = v[0] * scale_.reach;
            inward[i] = v[1] > 254.5f / 255 ? -1 : v[1] * 255 / 254 * scale_.inward;
            drive[i] = v[2] * scale_.drive;
            damping[i] = v[3] * scale_.damping;
        }
        dressed.motion(f, std::move(reach), inward, scale_.ball, drive, damping);
    }
}

void ClothMotion::follow(Dressed& dressed) {
    if (!there()) return;
    if (const auto now = now_ms(); !stroke_ && now - looked_ > 250) {
        looked_ = now;
        std::error_code gone;
        if (const auto stamp = std::filesystem::last_write_time(file_, gone); !gone && stamp != seen_) {
            try {
                read();   // a file that is still being written is read at the next look
                dirty_ = true, unsaved_ = false, said_ = "the map was saved anew outside: taken over";
            } catch (const std::exception&) {}
        }
    }
    if (!std::exchange(dirty_, false)) return;
    lay(dressed);
}

void ClothMotion::keep() {
    before_.push_back(map_);
    if (before_.size() > kUndo) before_.erase(before_.begin());
}

void ClothMotion::dab(const Vec3& at, float much) {
    if (view_ < 0) throw std::runtime_error("choose first what the brush paints: view r, g, b or a");
    const float reach = std::max(size_, .005f);
    std::vector<std::pair<std::size_t, float>> under;
    float sum = 0, weight = 0;
    for (std::size_t i = 0; i < texel_at_.size(); ++i) {
        if (!texel_on_[i]) continue;
        const Vec3 d = texel_at_[i] - at;
        const float far = dot(d, d) / (reach * reach);
        if (far >= 1) continue;
        const float soft = (1 - far) * (1 - far);
        under.emplace_back(i, soft);
        sum += map_.rgba[i * 4 + view_] * soft, weight += soft;
    }
    if (under.empty()) return;
    const float mean = sum / weight;
    for (const auto& [i, soft] : under) {
        auto& texel = map_.rgba[i * 4 + view_];
        const float was = texel, by = soft * much;
        float next = was;
        if (brush_ == Brush::Add) next = was + 255 * by * strength_;
        else if (brush_ == Brush::Set) next = was + (value_ * 255 - was) * std::min(1.f, by * std::abs(strength_));
        else next = was + (mean - was) * std::min(1.f, by * std::abs(strength_));
        texel = static_cast<std::uint8_t>(std::clamp(next + .5f, 0.f, 255.f));
    }
    dirty_ = unsaved_ = true;
}

void ClothMotion::start() {
    float top = -1e9f, bottom = 1e9f, side = 1e-6f, middle = 0, count = 0;
    for (std::size_t i = 0; i < texel_at_.size(); ++i) if (texel_on_[i]) middle += texel_at_[i].x, ++count;
    if (count == 0) throw std::runtime_error("the piece has no place in its map");
    middle /= count;
    for (std::size_t i = 0; i < texel_at_.size(); ++i) if (texel_on_[i]) top = std::max(top, texel_at_[i].y), bottom = std::min(bottom, texel_at_[i].y), side = std::max(side, std::abs(texel_at_[i].x - middle));
    const float tall = std::max(top - bottom, 1e-3f);
    const auto byte = [](float v) { return static_cast<std::uint8_t>(std::clamp(v * 255 + .5f, 0.f, 255.f)); };
    for (std::size_t i = 0; i < texel_at_.size(); ++i) {
        if (!texel_on_[i]) continue;
        const float down = (top - texel_at_[i].y) / tall, out = std::abs(texel_at_[i].x - middle) / side, edge = out * out;
        const float reach = down < .04f ? 0 : .9f * tall * std::pow(down, 1.2f) * (1 - .35f * edge);                  // held at the collar, then about as far as it is long
        const float inward = down < .6f ? .02f + (scale_.inward - .02f) * (down / .6f) * (down / .6f) : -1;          // the back does not let it in; below the hips nothing is behind it
        const float drive = .012f + .05f * (1 - down) + .04f * edge * (1 - down * .5f);                                // the shoulders carry it; the hem is left to its weight
        const float damping = 9 - 3 * down + 2 * edge;
        auto* t = &map_.rgba[i * 4];
        t[0] = byte(reach / scale_.reach);
        t[1] = inward < 0 ? 255 : std::min<std::uint8_t>(254, byte(inward / scale_.inward * 254 / 255));
        t[2] = byte(drive / scale_.drive);
        t[3] = byte(damping / scale_.damping);
    }
    // round each island its own values go on for some texels, so that a reading at its edge finds them
    for (int round = 0; round < 8; ++round) {
        const auto on = texel_on_;
        for (int y = 0; y < map_.height; ++y) for (int x = 0; x < map_.width; ++x) {
            const std::size_t i = std::size_t(y) * map_.width + x;
            if (on[i]) continue;
            for (const auto [dx, dy] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                const int nx = x + dx, ny = y + dy;
                if (nx < 0 || ny < 0 || nx >= map_.width || ny >= map_.height || !on[std::size_t(ny) * map_.width + nx]) continue;
                std::copy_n(&map_.rgba[(std::size_t(ny) * map_.width + nx) * 4], 4, &map_.rgba[i * 4]);
                texel_on_[i] = 2;
                break;
            }
        }
    }
    for (auto& t : texel_on_) if (t == 2) t = 0;
    dirty_ = unsaved_ = true;
}

std::string ClothMotion::status() const {
    if (!there()) return "cloth motion: this set has no map";
    char line[512];
    std::snprintf(line, sizeof line, "cloth motion: %s %dx%d, view %s, brush %s, size %.0f cm, strength %.2f, value %.2f, %s", file_.filename().string().c_str(), map_.width, map_.height,
                  view_ < 0 ? "off" : kChannel[view_], brush_ == Brush::Add ? "add" : brush_ == Brush::Smooth ? "smooth" : "set", size_ * 100, strength_, value_, unsaved_ ? "not saved" : "saved");
    return line;
}

std::string ClothMotion::command(const std::string& line) {
    std::istringstream in(line);
    std::string what, word;
    in >> what;
    if (what.empty() || what == "status") return status();
    if (!there()) throw std::runtime_error("the set that is worn has no map of its cloth");
    const auto number = [&](float least, float most) {
        float v = 0;
        if (!(in >> v)) throw std::runtime_error(what + " takes a number");
        return std::clamp(v, least, most);
    };
    if (what == "view") {
        in >> word;
        view_ = word == "r" ? 0 : word == "g" ? 1 : word == "b" ? 2 : word == "a" ? 3 : word == "off" ? -1 : -2;
        if (view_ == -2) { view_ = -1; throw std::runtime_error("view takes r, g, b, a or off"); }
    } else if (what == "brush") {
        in >> word;
        if (word == "add") brush_ = Brush::Add; else if (word == "smooth") brush_ = Brush::Smooth; else if (word == "set") brush_ = Brush::Set;
        else throw std::runtime_error("brush takes add, smooth or set");
    } else if (what == "size") size_ = number(.5f, 100) / 100;
    else if (what == "strength") strength_ = number(-1, 1);
    else if (what == "value") value_ = number(0, 1);
    else if (what == "dab") {
        Vec3 at;
        at.x = number(-100, 100), at.y = number(-100, 100), at.z = number(-100, 100);
        keep();
        dab(at, 1);
    } else if (what == "fill") {
        if (view_ < 0) throw std::runtime_error("choose first which channel: view r, g, b or a");
        keep();
        for (std::size_t i = 0; i < map_.rgba.size(); i += 4) map_.rgba[i + view_] = static_cast<std::uint8_t>(value_ * 255 + .5f);
        dirty_ = unsaved_ = true;
    } else if (what == "start") {
        keep();
        start();
    } else if (what == "undo") {
        if (before_.empty()) throw std::runtime_error("nothing to take back");
        map_ = std::move(before_.back());
        before_.pop_back();
        dirty_ = unsaved_ = true;
    } else if (what == "save") {
        std::error_code gone;
        std::filesystem::create_directories(file_.parent_path(), gone);
        write_png(file_, map_, true);
        seen_ = std::filesystem::last_write_time(file_, gone);
        unsaved_ = false;
    } else if (what == "reload") {
        map_ = {};
        read();
        before_.clear();
        dirty_ = true, unsaved_ = false;
    } else throw std::runtime_error("cloth motion does not know \"" + what + "\"");
    return said_ = status();
}

void ClothMotion::panel() {
    if (!there()) return;
    ImGui::SeparatorText("Cloth motion");
    const auto run = [&](const std::string& line) { try { command(line); } catch (const std::exception& e) { said_ = e.what(); } };
    if (ImGui::RadioButton("off##cm", view_ < 0)) run("view off");
    for (int k = 0; k < 4; ++k) {
        ImGui::SameLine();
        if (ImGui::RadioButton((std::string(kMeans[k]) + "##cm").c_str(), view_ == k)) run(std::string("view ") + kChannel[k]);
    }
    if (view_ < 0) { ImGui::TextDisabled("%s", "Choose a channel to see it on the cloth and paint it."); return; }
    static const char* const brushes[] = {"add", "smooth", "set"};
    for (int k = 0; k < 3; ++k) {
        if (k) ImGui::SameLine();
        if (ImGui::RadioButton((std::string(brushes[k]) + "##cmb").c_str(), static_cast<int>(brush_) == k)) brush_ = static_cast<Brush>(k);
    }
    float cm = size_ * 100;
    if (ImGui::SliderFloat("size, cm##cm", &cm, 1, 60, "%.0f")) size_ = cm / 100;
    ImGui::SliderFloat("strength##cm", &strength_, -1, 1, "%.2f");
    const float most[4] = {scale_.reach * 100, scale_.inward * 100, scale_.drive * 100, scale_.damping};
    const char* unit[4] = {"cm from its place", "cm inward (1: any way)", "% back in 1/60 s", "per second"};
    ImGui::SliderFloat("value##cm", &value_, 0, 1, "%.2f");
    ImGui::TextDisabled("%.1f %s", value_ * most[view_], unit[view_]);
    if (ImGui::Button("Undo##cm")) run("undo");
    ImGui::SameLine();
    if (ImGui::Button("Save##cm")) run("save");
    ImGui::SameLine();
    if (ImGui::Button("Reload##cm")) run("reload");
    ImGui::SameLine();
    if (ImGui::Button("Start values##cm")) run("start");
    ImGui::TextDisabled("%s", "Left mouse paints, right turns the view. Blue 0, red 255.");
    if (unsaved_) ImGui::TextColored({1, .75f, .3f, 1}, "%s", "not saved");
    if (!said_.empty()) ImGui::TextWrapped("%s", said_.c_str());
}

void ClothMotion::overlay(const Eye& eye, ImVec2 lo, ImVec2 hi, Dressed& dressed) {
    if (!shown()) { stroke_ = false; return; }
    auto* draw = ImGui::GetWindowDrawList();
    const auto flags = std::exchange(draw->Flags, draw->Flags & ~ImDrawFlags_AAFill);   // soft edges would draw the net of the quads
    const float w = hi.x - lo.x, h = hi.y - lo.y;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool inside = mouse.x >= lo.x && mouse.y >= lo.y && mouse.x < hi.x && mouse.y < hi.y && ImGui::IsWindowHovered();
    constexpr int parts = 3;
    float nearest = 1e30f, per_metre = 0;
    Vec3 under;
    for (std::size_t f = 0; f < rest_.size() && f < of_point_.size(); ++f) {
        const auto points = dressed.cloth(f);
        const auto& rest = rest_[f];
        const std::size_t wide = dressed.wide(f);
        if (points.size() < rest.size() || wide < 2) continue;
        std::vector<float> value(rest.size());
        for (std::size_t i = 0; i < rest.size(); ++i) value[i] = at_point(f, i)[view_];
        for (std::size_t i = wide; i < rest.size(); ++i) {
            if (i % wide == 0) continue;
            const std::size_t corner[4] = {i - wide - 1, i - wide, i, i - 1};
            const auto at = [&](float u, float v, Vec3& place, Vec3& home, float& much) {
                const float share[4] = {(1 - u) * (1 - v), u * (1 - v), u * v, (1 - u) * v};
                place = home = {}, much = 0;
                for (int k = 0; k < 4; ++k) place = place + points[corner[k]] * share[k], home = home + rest[corner[k]] * share[k], much += value[corner[k]] * share[k];
            };
            for (int y = 0; y < parts; ++y) for (int x = 0; x < parts; ++x) {
                ImVec2 seen[4];
                bool all = true;
                float sum = 0;
                for (int k = 0; k < 4; ++k) {
                    Vec3 place, home;
                    float much, px, py;
                    at((x + (k == 1 || k == 2)) / float(parts), (y + (k >= 2)) / float(parts), place, home, much);
                    all = seen_at(eye, place, w, h, px, py) && all;
                    seen[k] = {lo.x + px, lo.y + py};
                    sum += much;
                    if (const float far = (seen[k].x - mouse.x) * (seen[k].x - mouse.x) + (seen[k].y - mouse.y) * (seen[k].y - mouse.y); inside && all && far < nearest) nearest = far, under = home;
                }
                if (all) draw->AddQuadFilled(seen[0], seen[1], seen[2], seen[3], heat(sum / 4, 170));
            }
            if (per_metre == 0) {   // how large a metre of the cloth is in the picture, for the ring of the brush
                float ax, ay, bx, by;
                if (seen_at(eye, points[corner[0]], w, h, ax, ay) && seen_at(eye, points[corner[2]], w, h, bx, by)) per_metre = std::hypot(bx - ax, by - ay) / std::max(length(points[corner[2]] - points[corner[0]]), 1e-4f);
            }
        }
    }
    draw->Flags = flags;
    const float ring = std::max(4.f, size_ * per_metre);
    const bool on = inside && nearest < (ring + 24) * (ring + 24);
    if (inside) draw->AddCircle(mouse, ring, on ? IM_COL32(255, 255, 255, 230) : IM_COL32(255, 255, 255, 90), 40, 1.5f);
    if (on && ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!stroke_) keep(), stroke_ = true;
        try { dab(under, std::min(ImGui::GetIO().DeltaTime, .05f) * 4); } catch (const std::exception& e) { said_ = e.what(); }
    } else if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) stroke_ = false;
}

}  // namespace catalog
