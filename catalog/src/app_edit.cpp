// Changing the set of a photograph in the tab of the screenshots: pieces, creatures and lamps, live. What was changed goes into
// Screenshots/scene.json by Pipeline/screenshots/compose.py, which then lays the set out again.
#include "app.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>

using namespace DirectX;
using nlohmann::json;

namespace catalog {
namespace {

constexpr ImU32 kAccent = IM_COL32(0xd6, 0xc9, 0xa6, 255), kDim = IM_COL32(0x99, 0x9a, 0x9d, 255);
constexpr float kFrames = 30;   // a second, as the clips are made

json list(const XMFLOAT3& v) { return {v.x, v.y, v.z}; }
bool same(const XMFLOAT3& a, const XMFLOAT3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
bool same(const Actor& a, const Actor& b) { return a.clip == b.clip && a.frame == b.frame && a.x == b.x && a.y == b.y && a.turn == b.turn && a.scale == b.scale && a.glow == b.glow; }
bool same(const Rig& a, const Rig& b) { return a.turn == b.turn && a.up == b.up && a.far_ == b.far_ && a.size == b.size && a.power == b.power && a.spread == b.spread && same(a.colour, b.colour); }
bool same(const Footlight& a, const Footlight& b) { return a.turn == b.turn && a.far_ == b.far_ && a.size == b.size && a.power == b.power && same(a.colour, b.colour); }
float degrees(float x, float y) { return XMConvertToDegrees(std::atan2(y, x)); }
float half_turn(float a) { return std::remainder(a, 360.f); }   // -180 to 180

struct Rays {   // between the picture, 0 to 1 from the left and the top, and the set
    XMVECTOR eye, ahead, right, up;
    float wide_, tall;
    Rays(const Lens& l, float w, float h) : eye(XMLoadFloat3(&l.at)), ahead(XMVector3Normalize(XMLoadFloat3(&l.target) - eye)), right(XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0)))), up(XMVector3Cross(right, ahead)), wide_(l.mm / 36), tall(l.mm / 36 * w / h) {}
    std::optional<XMFLOAT2> seen(float x, float y) const {   // a point of the ground
        const XMVECTOR p = XMVectorSet(x, y, 0, 0) - eye;
        const float far_ = XMVectorGetX(XMVector3Dot(p, ahead));
        if (far_ < .05f) return {};
        return XMFLOAT2{.5f + XMVectorGetX(XMVector3Dot(p, right)) / far_ * wide_, .5f - XMVectorGetX(XMVector3Dot(p, up)) / far_ * tall};
    }
    std::optional<XMFLOAT2> ground(float x, float y) const {   // what of it is seen there
        const XMVECTOR way = ahead + right * ((x - .5f) / wide_) + up * ((.5f - y) / tall);
        const float down = XMVectorGetZ(way), t = -XMVectorGetZ(eye) / down;
        if (down > -1e-3f || t <= 0) return {};
        XMFLOAT2 at;
        XMStoreFloat2(&at, eye + way * t);
        return at;
    }
};

}  // namespace

// ---- what was changed

App::Scene App::scene_of(const Live& l) { return {l.pieces, l.actors, l.rig, l.footlights, l.fixed, l.camera, l.target, {}}; }

void App::put_back(const Scene& s) {
    auto& l = *stage_->live();
    l.rig = s.rig;
    l.footlights = s.footlights;
    l.fixed = s.fixed;
    l.camera = s.camera;
    l.target = s.target;
    taken_ = s.taken;
    for (std::size_t i = 0; i < l.pieces.size(); ++i) {
        const auto from = std::find_if(s.pieces.begin(), s.pieces.end(), [&](const SetPiece& p) { return p.name == l.pieces[i].name; });
        if (from == s.pieces.end()) continue;
        auto& to = l.pieces[i];
        std::tie(to.x, to.y, to.turn, to.scale, to.up, to.candles, to.gone) = std::tuple(from->x, from->y, from->turn, from->scale, from->up, from->candles, from->gone);
        l.place_piece(static_cast<int>(i));
    }
    for (std::size_t a = 0; a < std::min(l.actors.size(), s.actors.size()); ++a) {
        l.actors[a] = s.actors[a];
        l.place_actor(static_cast<int>(a));
    }
    scene_changed();
}

void App::scene_changed() {
    stage_->changed();
    set_changed_ = true;
    wake();
}

void App::begin_scene() {   // a set was opened
    chosen_ = -1;
    as_read_ = {};
    taken_.reset();
    auto* l = stage_->live();
    if (l) {
        as_read_ = scene_of(*l);
        if (const auto kept = unsaved_.find(opened_); kept != unsaved_.end()) {
            put_back(kept->second);
            unsaved_.erase(kept);
        }
        for (std::size_t i = 0; i < l->pieces.size(); ++i) if (l->pieces[i].name == choose_next_) chosen_ = static_cast<int>(i);
    }
    choose_next_.clear();
    stage_->choose(chosen_);
}

void App::end_scene() {   // another set comes, or none: what was not kept yet is there again when this one is opened
    if (!stage_ || !stage_->live() || opened_.empty() || scene_change().empty()) return;
    unsaved_[opened_] = scene_of(*stage_->live());
    unsaved_[opened_].taken = taken_;
}

json App::scene_change() const {
    json out = json::object();
    const auto* l = stage_ ? stage_->live() : nullptr;
    if (!l) return out;
    for (const auto& p : l->pieces) {
        if (!p.changed()) continue;
        auto& to = out["pieces"][p.name];
        if (p.gone) { to = nullptr; continue; }
        to = {{"at", {p.x, p.y}}, {"turn", p.turn}, {"scale", p.scale}, {"up", p.up}};
        if (p.candles0 > 0) to["candles"] = p.candles;
    }
    const auto& was = as_read_;
    const auto all = [](const auto& a, const auto& b) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) { return same(x, y); }); };
    if (!all(l->actors, was.actors))
        for (std::size_t a = 0; a < l->actors.size(); ++a) {
            const auto& c = l->actors[a];
            out["creatures"].push_back({{"from", a}, {"clip", c.clip}, {"frame", c.frame}, {"at", {c.x, c.y}}, {"turn", c.turn}, {"scale", c.scale}, {"glow", c.glow}});
        }
    const auto tint = [](const XMFLOAT3& now, const XMFLOAT3& before) { return same(now, before) ? json() : list(now); };
    for (std::size_t i = 0; i < l->rig.size(); ++i)
        if (const auto& r = l->rig[i]; !same(r, was.rig[i])) out["lights"][r.name] = {r.turn, r.up, r.far_, r.size, r.power, tint(r.colour, was.rig[i].colour), r.spread};
    if (!all(l->footlights, was.footlights)) {
        out["footlights"] = json::array();
        for (const auto& f : l->footlights) out["footlights"].push_back({f.from, f.turn, f.far_, f.size, f.power, f.from < 0 ? list(f.colour) : tint(f.colour, was.footlights[f.from].colour)});
    }
    for (std::size_t i = 0; i < l->fixed.size(); ++i) {
        const auto &f = l->fixed[i], &b = was.fixed[i];
        json c = json::object();
        if (f.power != b.power) c["power"] = f.power;
        if (!same(f.colour, b.colour)) c["colour"] = list(f.colour);
        if (!same(f.at, b.at)) c["at"] = list(f.at);
        if (!same(f.to, b.to)) c["to"] = list(f.to);
        if (f.size != b.size) c["size"] = f.size;
        if (f.spread != b.spread) c["spread"] = f.spread;
        if (!c.empty() && f.kind != "candles") out[f.kind][f.name] = c;
    }
    if (taken_) {
        const float k = taken_->focus / std::max(taken_->distance(), 1e-3f);
        XMFLOAT3 sharp;
        XMStoreFloat3(&sharp, XMVectorLerp(XMLoadFloat3(&taken_->at), XMLoadFloat3(&taken_->target), k));
        out["camera"] = {{"at", list(taken_->at)}, {"target", list(taken_->target)}, {"lens", taken_->mm}, {"stop", taken_->stop}, {"focus", list(sharp)}};
        if (taken_->light) out["light"] = taken_->light;
    }
    return out;
}

void App::keep_scene(const json& more) {
    if (!stage_ || !stage_->live() || !composing_.empty()) return;
    auto change = scene_change();
    if (more.is_object()) change.update(more);
    if (change.empty()) return;
    change["format"] = "uz.scene-change/1";
    change["picture"] = stage_->set().name;
    const auto note = (root_ / wide(opened_)).replace_extension(".change.json");
    std::ofstream(note) << change.dump(1) << '\n';
    composing_ = opened_;
    status_.clear();
    wake();
    if (helpers_ && !compose(L" --sets --change \"" + note.wstring() + L"\"")) scene_kept(1);
}

bool App::compose(const std::wstring& how) {
    const auto model = std::filesystem::path(wide(entry_id_)).lexically_relative("Creatures").generic_wstring();
    return composer_.start(L"\"" + (root_ / "Tools/mesh-venv/Scripts/python.exe").wstring() + L"\" \"" + (root_ / "Pipeline/screenshots/compose.py").wstring() + L"\" \"" + model + L"\" \"" +
                           wide(composing_).stem().wstring() + L"\"" + how, root_, cache_ / "scene.log");
}

void App::scene_kept(unsigned long code) {
    const auto done = composing_;
    if (previewing_) {   // the pictures of the list are the new ones
        previewing_ = false;
        composing_.clear();
        refresh_at_ = 1;
    } else if (code) {
        composing_.clear();
        status_ = "The scene could not be kept (Pipeline/panel/cache/scene.log). Nothing is lost while this window is open.";
    } else {
        unsaved_.erase(done);
        if (done == opened_ && stage_ && stage_->is_open()) {   // laid out again, seen from where the camera is
            opened_.clear();
            const float light = taken_ ? taken_->light : 0;    // it is in the picture now
            open_set(done, [this, light](const Set&) { Lens l = lens_; l.light -= light; return l; });
        }
        previewing_ = compose(L" --previews");
        if (!previewing_) composing_.clear();
    }
    wake();
}

// ---- the picture

void App::choose_piece(int piece) {
    chosen_ = piece;
    if (stage_) stage_->choose(piece);
    set_changed_ = reveal_piece_ = true;
    wake();
}

int App::find_piece(const std::string& name) const {
    const auto* l = stage_ ? stage_->live() : nullptr;
    if (!l) return -1;
    for (std::size_t i = 0; i < l->pieces.size(); ++i) if (l->pieces[i].name == name) return static_cast<int>(i);
    if (name.starts_with("creature ")) if (const int a = std::atoi(name.c_str() + 9); a > 0 && a <= static_cast<int>(l->actors.size())) return -1 - a;
    return -1;
}

void App::move_chosen(float x, float y) {
    auto& l = *stage_->live();
    const float room = lens_.room + 2, far_ = std::hypot(x, y), k = far_ > room ? room / far_ : 1;
    if (chosen_ >= 0) {
        l.pieces[chosen_].x = x * k;
        l.pieces[chosen_].y = y * k;
        l.place_piece(chosen_);
    } else if (chosen_ < -1) {   // it goes on looking the way it did
        auto& a = l.actors[-2 - chosen_];
        const float before = degrees(l.camera.x - a.x, l.camera.y - a.y);
        a.x = x * k;
        a.y = y * k;
        a.turn = half_turn(a.turn + before - degrees(l.camera.x - a.x, l.camera.y - a.y));
        l.place_actor(-2 - chosen_);
    } else return;
    scene_changed();
}

void App::turn_chosen(float by) {
    auto& l = *stage_->live();
    if (chosen_ >= 0) { auto& p = l.pieces[chosen_]; p.turn = half_turn(p.turn + by); l.place_piece(chosen_); }
    else if (chosen_ < -1) { auto& a = l.actors[-2 - chosen_]; a.turn = half_turn(a.turn + by); l.place_actor(-2 - chosen_); }
    else return;
    scene_changed();
}

bool App::edit_mouse(ImVec2 lo, int w, int h) {   // true: the mouse holds what was chosen, and the camera stays
    const auto& io = ImGui::GetIO();
    auto* l = stage_->live();
    if (!editing_ || !l || !composing_.empty()) return false;
    const float x = (io.MousePos.x - lo.x) / w, y = (io.MousePos.y - lo.y) / h;
    if (ImGui::IsItemActivated() && ImGui::IsMouseDown(0)) {
        pressed_ = stage_->piece_at(lens_, std::clamp(x, 0.f, .9999f), std::clamp(y, 0.f, .9999f), w, h);
        holding_ = pressed_ != -1 && pressed_ == chosen_;
        if (holding_) {
            const auto at = chosen_ >= 0 ? XMFLOAT2{l->pieces[chosen_].x, l->pieces[chosen_].y} : XMFLOAT2{l->actors[-2 - chosen_].x, l->actors[-2 - chosen_].y};
            const auto seen = Rays(lens_, static_cast<float>(w), static_cast<float>(h)).seen(at.x, at.y);
            holding_ = seen.has_value();
            if (seen) grip_ = {seen->x - x, seen->y - y};
        }
    }
    const bool still = io.MouseDragMaxDistanceSqr[0] < px(4) * px(4);
    if (ImGui::IsItemDeactivated() && still && ImGui::IsMouseReleased(0) && pressed_ != chosen_) choose_piece(pressed_);
    if (ImGui::IsItemActive() && holding_ && ImGui::IsMouseDown(0)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        if (!still && (io.MouseDelta.x != 0 || io.MouseDelta.y != 0))
            if (const auto to = Rays(lens_, static_cast<float>(w), static_cast<float>(h)).ground(x + grip_.x, y + grip_.y)) move_chosen(to->x, to->y);
        return true;
    }
    if (!ImGui::IsItemHovered()) return false;
    if (io.KeyShift && (io.MouseWheel != 0 || io.MouseWheelH != 0) && chosen_ != -1) {
        turn_chosen((io.MouseWheel + io.MouseWheelH) * 5);
        return true;
    }
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Escape)) choose_piece(-1);
    if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Delete) && chosen_ >= 0) {
        l->pieces[chosen_].gone = true;
        l->place_piece(chosen_);
        scene_changed();
    }
    return false;
}

// ---- the right column

void App::edit_column() {
    auto& l = *stage_->live();
    const auto& style = ImGui::GetStyle();
    const auto title = [&](const char* text) {
        const auto& fonts = ImGui::GetIO().Fonts->Fonts;
        ImGui::Dummy({1, style.FramePadding.y});
        ImGui::PushFont(fonts.Size > 1 ? fonts[1] : nullptr, 0);
        ImGui::TextColored(ImColor(kAccent), "%s", text);
        ImGui::PopFont();
    };
    const auto note = [](const char* text) {
        ImGui::PushTextWrapPos(0);
        ImGui::TextDisabled("%s", text);
        ImGui::PopTextWrapPos();
    };
    const auto row = [&](const char* id, const std::string& name, float& value, float lo, float hi, const char* format, bool even, float after) {   // name, number, handle
        const float from = ImGui::GetCursorPosX(), wide_ = ImGui::GetContentRegionAvail().x - after, names = wide_ * .34f, numbers = px(58);
        char number[32];
        std::snprintf(number, sizeof number, format, value);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", name.c_str());
        ImGui::SameLine(from + names + numbers - ImGui::CalcTextSize(number).x);
        ImGui::TextUnformatted(number);
        ImGui::SameLine(from + names + numbers + px(8));
        ImGui::SetNextItemWidth(wide_ - names - numbers - px(8));
        return ImGui::SliderFloat(id, &value, lo, hi, "", ImGuiSliderFlags_NoInput | (even ? 0 : ImGuiSliderFlags_Logarithmic));
    };
    const auto slider = [&](const char* id, float& value, float lo, float hi, const char* name, const char* format, bool even = true) { return row(id, name, value, lo, hi, format, even, 0); };
    json more = json::object();   // what only a new layout can do
    const auto unused = [&](std::string name) {   // "table" -> "table 2"
        while (!name.empty() && (std::isdigit(static_cast<unsigned char>(name.back())) || name.back() == ' ')) name.pop_back();
        const auto taken = [&](const std::string& n) {
            const auto is = [&](const SetPiece& p) { return p.name == n; };
            return std::any_of(l.pieces.begin(), l.pieces.end(), is) || std::any_of(l.left_out.begin(), l.left_out.end(), is);
        };
        for (int k = 2;; ++k) if (const auto n = name + ' ' + std::to_string(k); !taken(n)) return n;
    };

    title(("Scene: " + stage_->set().title).c_str());
    const bool busy = !composing_.empty(), changed = !scene_change().empty();
    if (busy) note(previewing_ ? "Kept. Its picture for the list is being taken\xe2\x80\xa6" : "The scene is being kept\xe2\x80\xa6");
    else if (changed) {
        ImGui::PushStyleColor(ImGuiCol_Button, kAccent);
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(0x26, 0x24, 0x1e, 255));
        if (ImGui::Button("keep the changes")) keep_scene();
        ImGui::PopStyleColor(2);
        ImGui::SetItemTooltip("Into scene.json, for this picture alone; the picture of the list is taken again.");
        ImGui::SameLine();
        if (ImGui::Button("as it was")) put_back(as_read_);
    } else note("Click a piece, the creature or a name below. Drag what is chosen; shift and wheel turn it.");
    ImGui::BeginDisabled(busy);

    // ---- what is chosen
    if (chosen_ >= 0 && chosen_ < static_cast<int>(l.pieces.size())) {
        auto& p = l.pieces[chosen_];
        title(p.name.c_str());
        bool moved = slider("##turn", p.turn, -180, 180, "turn", "%.0f\xc2\xb0");
        moved |= slider("##size", p.scale, .1f, 4, "size", "%.2f", false);
        moved |= slider("##up", p.up, -2, 3, "height", "%+.2f m");
        if (p.candles0 > 0) moved |= slider("##candles", p.candles, 0, 120, "candles", "%.0f W");
        if (ImGui::Button(p.gone ? "bring back" : "take away")) { p.gone = !p.gone; moved = true; }
        ImGui::SameLine();
        if (ImGui::Button("one more")) {
            const auto name = unused(p.name);
            more["add"][name] = {{"like", p.name}, {"at", {p.x + .8f, p.y - .4f}}, {"turn", p.turn}, {"scale", p.scale}};
            choose_next_ = name;
        }
        ImGui::SetItemTooltip("A second one beside it. The changes are kept with it.");
        if (moved) { l.place_piece(chosen_); scene_changed(); }
    } else if (chosen_ < -1 && -2 - chosen_ < static_cast<int>(l.actors.size())) {
        const int which = -2 - chosen_;
        auto& a = l.actors[which];
        title(l.actors.size() > 1 ? ("Creature " + std::to_string(which + 1)).c_str() : "Creature");
        bool moved = false;
        const auto& clips = l.model(a.model).clips;
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##clip", a.clip.c_str(), ImGuiComboFlags_HeightLarge)) {
            for (const auto& c : clips)
                if (ImGui::Selectable(c.name.c_str(), c.name == a.clip)) { a.clip = c.name; a.frame = 0; moved = true; }
            ImGui::EndCombo();
        }
        const auto clip = std::find_if(clips.begin(), clips.end(), [&](const Clip& c) { return c.name == a.clip; });
        const float last = clip == clips.end() ? 0 : std::floor(clip->duration * kFrames + .5f);
        moved |= slider("##frame", a.frame, 0, std::max(last, 1.f), "frame", "%.0f");
        moved |= slider("##turn", a.turn, -180, 180, "turn", "%.0f\xc2\xb0");
        moved |= slider("##size", a.scale, .5f, 1.5f, "size", "%.2f");
        moved |= slider("##glow", a.glow, 0, 3, "glow", "%.2f");
        const auto everyone = [&](int without) {
            json all = json::array();
            for (int k = 0; k < static_cast<int>(l.actors.size()); ++k)
                if (const auto& c = l.actors[k]; k != without) all.push_back({{"from", k}, {"clip", c.clip}, {"frame", c.frame}, {"at", {c.x, c.y}}, {"turn", c.turn}, {"scale", c.scale}, {"glow", c.glow}});
            return all;
        };
        if (ImGui::Button("one more")) {
            auto all = everyone(-1);
            auto twin = all[which];
            twin["at"] = {a.x + 2.5f, a.y + 1.2f};
            all.push_back(twin);
            more["creatures"] = all;
        }
        ImGui::SetItemTooltip("A second one beside it. The changes are kept with it.");
        if (l.actors.size() > 1) {
            ImGui::SameLine();
            if (ImGui::Button("take away")) more["creatures"] = everyone(which);
        }
        if (moved) { l.place_actor(which); scene_changed(); }
    }

    // ---- the lamps
    ImGui::BeginChild("all", {0, 0});
    bool lit = false;
    const auto lamp = [&](const std::string& id, const std::string& name, float& power, float most, XMFLOAT3& colour) {   // true: its other numbers are open
        ImGui::PushID(id.c_str());
        lit |= ImGui::ColorEdit3("##colour", &colour.x, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel | ImGuiColorEditFlags_Float);
        ImGui::SameLine(0, style.ItemInnerSpacing.x);
        const float side = ImGui::GetFrameHeight();
        const float least = most / 5000;   // all the way to the left it is off
        if (row("##power", name, power, least, most, "%.0f W", false, side + style.ItemInnerSpacing.x)) { lit = true; if (power <= least) power = 0; }
        ImGui::SameLine(0, style.ItemInnerSpacing.x);
        const bool open = open_lamp_ == id;
        if (ImGui::ArrowButton("##more", open ? ImGuiDir_Down : ImGuiDir_Right)) open_lamp_ = open ? "" : id;
        if (open) ImGui::Indent(side);
        return open;
    };
    const auto done = [&](bool open) {
        if (open) ImGui::Unindent(ImGui::GetFrameHeight());
        ImGui::PopID();
    };
    title("Lamps round the creature");
    for (auto& r : l.rig) {
        const bool open = lamp("rig " + r.name, r.name, r.power, 5000, r.colour);
        if (open) {
            lit |= slider("##turn", r.turn, -180, 180, "round it", "%.0f\xc2\xb0");
            lit |= slider("##up", r.up, -10, 89, "height", "%.0f\xc2\xb0");
            lit |= slider("##far", r.far_, 1, 15, "distance", "%.1f m");
            lit |= slider("##size", r.size, .1f, 6, "softness", "%.1f m", false);
            lit |= slider("##beam", r.spread, 10, 180, "beam", "%.0f\xc2\xb0");
        }
        done(open);
    }
    title("Footlights");
    int put_out = -1;
    for (std::size_t i = 0; i < l.footlights.size(); ++i) {
        auto& f = l.footlights[i];
        const bool open = lamp("foot " + std::to_string(i), std::to_string(i + 1), f.power, 300, f.colour);
        if (open) {
            lit |= slider("##turn", f.turn, -180, 180, "round it", "%.0f\xc2\xb0");
            lit |= slider("##far", f.far_, .5f, 10, "distance", "%.1f m");
            lit |= slider("##size", f.size, .05f, 2, "softness", "%.2f m", false);
            if (ImGui::Button("take away")) put_out = static_cast<int>(i);
        }
        done(open);
    }
    if (put_out >= 0) { l.footlights.erase(l.footlights.begin() + put_out); open_lamp_.clear(); lit = true; }
    if (l.footlights.size() < 6 && ImGui::Button("one more##foot")) {
        Footlight f = l.footlights.empty() ? Footlight{} : l.footlights.back();
        f.turn = half_turn(f.turn + 40);
        f.from = -1;
        l.footlights.push_back(f);
        lit = true;
    }
    if (std::any_of(l.fixed.begin(), l.fixed.end(), [](const Lamp& f) { return f.kind != "candles"; })) title("Lamps of the place");
    for (std::size_t i = 0; i < l.fixed.size(); ++i) {
        auto& f = l.fixed[i];
        if (f.kind == "candles" || (f.piece >= 0 && l.pieces[f.piece].gone)) continue;
        const bool open = lamp("fixed " + std::to_string(i), f.name, f.power, f.round() ? 1000.f : 5000.f, f.colour);
        if (open) {
            ImGui::SetNextItemWidth(-1);
            if (f.piece < 0) lit |= ImGui::DragFloat3("##at", &f.at.x, .03f, -20, 20, "%.2f");
            else note(("It goes with " + l.pieces[f.piece].name + '.').c_str());
            if (f.piece < 0) ImGui::SetItemTooltip("Where it is: right, back, up, in metres.");
            if (!f.round()) {
                ImGui::SetNextItemWidth(-1);
                lit |= ImGui::DragFloat3("##to", &f.to.x, .03f, -20, 20, "%.2f");
                ImGui::SetItemTooltip("Where it shines to.");
                lit |= slider("##beam", f.spread, 5, 180, "beam", "%.0f\xc2\xb0");
            }
        }
        done(open);
    }
    if (lit) scene_changed();

    // ---- everything that stands there
    title("Pieces");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##add", "add a piece\xe2\x80\xa6", ImGuiComboFlags_HeightLarge)) {
        for (const auto& what : l.props)
            if (ImGui::Selectable(what.c_str())) {
                std::string name = what;
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                name = unused(name + " 1");
                const float a = std::atan2(l.camera.y - l.target.y, l.camera.x - l.target.x) + .9f;   // in front of the creature, to the right
                more["add"][name] = {{"what", what}, {"at", {l.target.x + std::cos(a) * 2.2f, l.target.y + std::sin(a) * 2.2f}}, {"turn", 0}, {"scale", 1}};
                choose_next_ = name;
            }
        ImGui::EndCombo();
    }
    for (int a = 0; a < static_cast<int>(l.actors.size()); ++a) {
        const auto name = "creature " + std::to_string(a + 1) + "   " + l.actors[a].clip;
        if (ImGui::Selectable(name.c_str(), chosen_ == -2 - a)) choose_piece(-2 - a);
    }
    std::string group;
    for (int i = 0; i < static_cast<int>(l.pieces.size()); ++i) {
        const auto& p = l.pieces[i];
        if (p.group != group) { group = p.group; ImGui::TextDisabled("%s", group.c_str()); }
        ImGui::PushID(i);
        if (p.gone) ImGui::PushStyleColor(ImGuiCol_Text, kDim);
        if (ImGui::Selectable((p.name + (p.gone ? "   (away)" : p.changed() ? "   *" : "")).c_str(), chosen_ == i)) { choose_piece(i); reveal_piece_ = false; }
        if (p.gone) ImGui::PopStyleColor();
        if (chosen_ == i && reveal_piece_ && !ImGui::IsItemVisible()) ImGui::SetScrollHereY();
        ImGui::PopID();
    }
    reveal_piece_ = false;
    if (!l.left_out.empty()) ImGui::TextDisabled("Not in this picture");
    for (const auto& p : l.left_out)
        if (ImGui::Selectable((p.name + "   (bring back)").c_str())) { more["back"] = json::array({p.name}); choose_next_ = p.name; }

    title("Camera");
    if (ImGui::Button("the picture is taken from here")) {
        const float base = degrees(l.camera.x - l.target.x, l.camera.y - l.target.y), now = degrees(lens_.at.x - lens_.target.x, lens_.at.y - lens_.target.y);
        for (auto& r : l.rig) r.turn = half_turn(r.turn + base - now);   // the light and the creature stay as they are seen now
        for (auto& f : l.footlights) f.turn = half_turn(f.turn + base - now);
        for (auto& a : l.actors) a.turn = half_turn(a.turn + degrees(l.camera.x - a.x, l.camera.y - a.y) - degrees(lens_.at.x - a.x, lens_.at.y - a.y));
        l.camera = lens_.at;
        l.target = lens_.target;
        taken_ = lens_;
        scene_changed();
    }
    ImGui::SetItemTooltip("Its lens, its focus and its light too.");
    ImGui::Dummy({1, px(8)});
    ImGui::EndChild();
    ImGui::EndDisabled();
    if (!more.empty()) keep_scene(more);
}

}  // namespace catalog
