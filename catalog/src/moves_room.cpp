#include "moves_room.hpp"
#include "carry.hpp"
#include "fall.hpp"
#include "game_trace.hpp"
#include "icons.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"

#include <imgui_internal.h>
#ifdef _WIN32
#include <xinput.h>
#endif

#include <algorithm>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <sstream>
#include <stdexcept>

using ImGui::GetWindowDrawList;

namespace catalog {
namespace {

constexpr float kRound = 6.2831853f;
constexpr ImU32 kLeft = IM_COL32(0x6f, 0xb4, 0xe8, 255), kRight = IM_COL32(0xe8, 0x9a, 0x6f, 255);

std::string text_of(const char* format, double value) {
    char s[48];
    std::snprintf(s, sizeof s, format, value);
    return s;
}

#ifdef _WIN32
const std::pair<const char*, int> kKeys[] = {{"shift", VK_SHIFT}, {"ctrl", VK_CONTROL}, {"alt", VK_MENU}, {"space", VK_SPACE}, {"tab", VK_TAB}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT},
                                             {"right", VK_RIGHT}, {"mouse left", VK_LBUTTON}, {"mouse right", VK_RBUTTON}, {"mouse middle", VK_MBUTTON}};
const std::pair<const char*, WORD> kPad[] = {{"pad a", XINPUT_GAMEPAD_A}, {"pad b", XINPUT_GAMEPAD_B}, {"pad x", XINPUT_GAMEPAD_X}, {"pad y", XINPUT_GAMEPAD_Y}, {"pad lb", XINPUT_GAMEPAD_LEFT_SHOULDER},
                                             {"pad rb", XINPUT_GAMEPAD_RIGHT_SHOULDER}, {"pad ls", XINPUT_GAMEPAD_LEFT_THUMB}, {"pad rs", XINPUT_GAMEPAD_RIGHT_THUMB}, {"pad start", XINPUT_GAMEPAD_START},
                                             {"pad back", XINPUT_GAMEPAD_BACK}, {"pad up", XINPUT_GAMEPAD_DPAD_UP}, {"pad down", XINPUT_GAMEPAD_DPAD_DOWN}, {"pad left", XINPUT_GAMEPAD_DPAD_LEFT}, {"pad right", XINPUT_GAMEPAD_DPAD_RIGHT}};
#endif

}  // namespace

struct MovesRoom::Loaded { std::unique_ptr<Library3> library; std::map<std::string, Picture> maps; bool body = true; std::vector<Stamp> stamps; std::string who = "Male", file = "body.bin"; };
struct MovesRoom::Armory { std::vector<Arm> arms; std::map<std::string, FigureMesh> meshes; std::map<std::string, std::string> tiles; std::string wrong; bool table = false; };   // tiles: files by id; table: it could be read

MovesRoom::MovesRoom(Renderer& renderer, std::filesystem::path folder, HWND window) : renderer_(&renderer), folder_(std::move(folder)), window_(window) {
    for (int i = -2; i <= 2; ++i) {   // a wall behind the stage, in five pieces: something to see the height against
        const float a = i * .42f + 3.1415927f;
        stage_.blocks.push_back({Block::Kind::Box, {std::sin(a) * 6.6f, 0, std::cos(a) * 6.6f}, {2.5f, 2.6f + (i % 2 ? -.6f : 0), .25f}, a, {.21f, .205f, .20f}});
    }
    stage_.edge = 200;
}

MovesRoom::~MovesRoom() { hold_mouse(false); }

void MovesRoom::load(Worker& worker) {
    if (worker_) return;
    worker_ = &worker;
    status_ = "The animations are being read.";
    seen_ = stamps(hands_.body);
    read();
}

std::vector<MovesRoom::Stamp> MovesRoom::stamps(const std::string& body) const {
    std::vector<std::filesystem::path> files = move_files(folder_);
    files.push_back(folder_ / "Pack" / body_file(body));
    for (const auto& map : maps_) files.push_back(folder_ / map);
    return stamps_of(std::move(files));
}

std::vector<MovesRoom::Stamp> MovesRoom::stamps_of(std::vector<std::filesystem::path> files) {
    std::vector<Stamp> out;
    for (auto& file : files) {
        std::error_code no_time, no_size;
        const auto time = std::filesystem::last_write_time(file, no_time);
        const auto size = std::filesystem::file_size(file, no_size);
        out.push_back({std::move(file), no_time ? std::filesystem::file_time_type{} : time, no_size ? 0 : size});
    }
    return out;
}

namespace {
template <class Stamp> std::vector<Stamp> stamps_of_figure(const std::filesystem::path& folder, const std::string& name) {
    std::vector<Stamp> out;
    for (const char* end : {".glb", ".json"}) {
        std::error_code no_time, no_size;
        auto file = folder / "Play" / (name + end);
        const auto time = std::filesystem::last_write_time(file, no_time);
        const auto size = std::filesystem::file_size(file, no_size);
        if (no_time || no_size) return {};
        out.push_back({std::move(file), time, size});
    }
    return out;
}
}  // namespace

constexpr const char* kRiding = "world_riding";   // the ground with the horse, Play/world_riding.lua
constexpr const char* kMount = "horse";           // the figure that its scripts ask for: the chosen mount stands in for it
constexpr float kOverSaddle = .3f;               // so near to its middle he sits, or comes down on it

const Mount* MovesRoom::mount() const {
    const auto it = std::ranges::find(mounts_, ride_.mount, &Mount::name);
    return it != mounts_.end() ? &*it : mounts_.empty() ? nullptr : &mounts_.front();
}

const Mount::Coat* MovesRoom::coat() const {
    const auto* m = mount();
    if (!m || m->coats.empty()) return nullptr;
    const auto it = std::ranges::find(m->coats, ride_.coat, &Mount::Coat::name);
    return it != m->coats.end() ? &*it : &m->coats.front();
}

std::string MovesRoom::file_of(const std::string& figure) const { return figure == kMount && mount() ? mount()->figure : figure; }

std::map<std::string, std::string> MovesRoom::worn() const {
    auto out = ride_.worn;
    if (const auto* c = coat(); c && !c->saddle.empty()) out["saddle"] = c->saddle;
    if (mounted_) for (const auto all = out; const auto& g : gear_) out[g.name] = worn_of(mounted_->model, g.name, all);
    return out;
}

void MovesRoom::dress() {   // in the picture, and for the scripts
    const auto on = worn();
    arena_->wear(kMount, on);
    game_->figures().at(kMount).worn = on;
    if (dressed) dressed();
}

const std::vector<FigureMesh::Part>* MovesRoom::mount_parts() const { return mounted_ && arena_ ? arena_->parts(kMount) : nullptr; }
std::pair<std::string, std::string> MovesRoom::mount_name() const {
    const auto* c = coat();
    return {mount() ? mount()->name : kMount, c && c != &mount()->coats.front() ? c->name : std::string()};
}
void MovesRoom::dye(const std::vector<Dyeing>& parts) { if (mounted_ && arena_) arena_->dye(kMount, parts); }

void MovesRoom::know_mount() {
    mount_tiles_.clear(), coat_tiles_.clear(), only_.clear();
    for (const auto& m : mounts_) mount_tiles_.push_back({m.name, m.picture});
    if (const auto* c = coat()) {
        for (const auto& one : mount()->coats) coat_tiles_.push_back({one.name, one.picture});
        for (const auto& g : gear_)
            for (const auto& o : g.options)
                if (g.name == "saddle" && o.label == c->saddle) only_ = {o};
    }
    if (game_) game_->read_instead("Riding/riding.json", mount() ? mount()->riding : std::string());
}

std::vector<TileRow> MovesRoom::rows() const {
    std::vector<TileRow> out;
    if (!ready() || mode_ != Mode::Game || held_ || mounts_.empty() || game_->ground() != kRiding) return out;
    out.push_back({"Mount", &mount_tiles_, mount()->name, false});
    if (coat()) out.push_back({"Colour", &coat_tiles_, coat()->name, false});
    const auto on = worn();
    for (const auto& g : gear_) {
        const bool marked = std::ranges::any_of(mounted_->model.objects, [&](const Object& o) { return o.choice == g.name && o.by_default; });
        auto name = g.name;
        name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
        out.push_back({name, g.name == "saddle" && !only_.empty() ? &only_ : &g.options, on.at(g.name), !marked || (g.name == "saddle" && mount()->bare && only_.empty()), locked(mounted_->model, g.name, ride_.worn)});
    }
    return out;
}

static std::vector<Option> tiles_of(const std::vector<OutfitRow>& rows, const std::string& body, const std::filesystem::path& folder) {
    std::vector<Option> out;
    for (const auto& r : rows) if (r.body == body) {
        const auto picture = (folder / "Outfits" / std::filesystem::path(std::u8string(r.picture.begin(), r.picture.end()))).u8string();
        out.push_back({r.name, r.picture.empty() ? "" : std::string(picture.begin(), picture.end())});
    }
    return out;
}

std::vector<TileRow> MovesRoom::hand_rows() const {
    std::vector<TileRow> out;
    if (!ready() || (mode_ == Mode::Game && held_)) return out;
    if (body_tiles_.size() > 1) out.push_back({"Body", &body_tiles_, hands_.body, false});
    const auto* weapon = arm(false);
    const auto* other = arm(true);
    if (!outfit_tiles_.empty()) {
        const auto it = std::ranges::find(outfits_, hands_.outfit, &OutfitRow::id);
        out.push_back({"Armour", &outfit_tiles_, it == outfits_.end() ? "" : it->name});
    }
    if (!weapon_tiles_.empty()) out.push_back({"Weapon", &weapon_tiles_, weapon ? weapon->name : ""});
    if (!offhand_tiles_.empty() && !(weapon && weapon->hands > 1)) out.push_back({"Off hand", &offhand_tiles_, other ? other->name : ""});
    if (mode_ == Mode::Clip && !out.empty() && !legs_tiles_.empty()) {
        const auto it = std::ranges::find(legs_ids_, legs_);
        out.push_back({"Legs", &legs_tiles_, it == legs_ids_.end() ? "" : legs_tiles_[it - legs_ids_.begin()].label});
    }
    return out;
}

void MovesRoom::pick(const std::string& row, const std::string& label) {
    if (row == "Legs") {
        const auto it = std::ranges::find(legs_tiles_, label, &Option::label);
        return set_legs(it == legs_tiles_.end() ? "" : legs_ids_[it - legs_tiles_.begin()]);
    }
    if (row == "Armour") {
        auto next = hands_;
        const auto found = std::ranges::find(outfits_, label, &OutfitRow::name);
        next.outfit = found == outfits_.end() ? "" : found->id;
        return arm_with(std::move(next));
    }
    if (row == "Body" || row == "Weapon" || row == "Off hand") {
        auto next = hands_;
        const auto found = std::ranges::find_if(arms_, [&](const Arm& a) { return a.name == label && a.offhand == (row == "Off hand"); });
        (row == "Body" ? next.body : row == "Weapon" ? next.weapon : next.offhand) = row == "Body" ? label : found == arms_.end() ? "" : found->id;
        return arm_with(std::move(next));
    }
    auto next = ride_;
    if (row == "Mount") next.mount = label;
    else if (row == "Colour") next.coat = label;
    else for (const auto& g : gear_) if (same_piece(g.name, row)) next.worn[g.name] = label;
    ride_with(std::move(next));
}

void MovesRoom::ride_with(Ride next) {
    const auto file = file_of(kMount);
    const bool other = next.mount != ride_.mount || next.coat != ride_.coat;
    ride_ = std::move(next);
    know_mount();
    if (!ready() || !game_->figures().contains(kMount)) return;   // it is read with this choice
    if (file_of(kMount) != file) return change_mount();
    dress();
    if (other) lay_coat();
}

void MovesRoom::change_mount() {
    auto& f = figures_[kMount];
    f = {};
    if (reading_ || !worker_) return;   // the next look finds it
    f.seen = f.tried = stamps_of_figure<Stamp>(folder_, file_of(kMount));
    if (!f.seen.empty()) read_figure(kMount);
}

bool MovesRoom::watch_mounts() {
    std::vector<Stamp> seen;
    std::error_code no_time, no_size;
    auto file = folder_ / "Play/mounts.json";
    const auto time = std::filesystem::last_write_time(file, no_time);
    const auto size = std::filesystem::file_size(file, no_size);
    if (!no_time && !no_size) seen.push_back({file, time, size});
    if (mounts_known_ && seen == mounts_read_) return false;
    if (mounts_known_ && seen != mounts_seen_) { mounts_seen_ = std::move(seen); return false; }   // it may still be written: the next look tells
    mounts_known_ = true;
    mounts_seen_ = mounts_read_ = seen;
    const auto before = file_of(kMount);
    try {
        mounts_ = seen.empty() ? std::vector<Mount>() : read_mounts(file);
        mounts_wrong_.clear();
    } catch (const std::exception& e) { mounts_wrong_ = e.what(); return true; }   // the last good one goes on
    know_mount();
    if (!game_->figures().contains(kMount)) return true;
    if (file_of(kMount) != before) change_mount();
    else dress(), lay_coat();
    return true;
}

// ---- the body and what lies in its hands

std::string MovesRoom::body_file(const std::string& body) const {
    std::error_code gone;
    return body == "Female" && std::filesystem::exists(folder_ / "Pack/body_female.bin", gone) ? "body_female.bin" : "body.bin";
}

const Arm* MovesRoom::arm(bool offhand) const {
    const auto of = [&](const std::string& id, bool other) -> const Arm* {
        const auto found = std::ranges::find_if(arms_, [&](const Arm& a) { return a.id == id && a.offhand == other; });
        return id.empty() || found == arms_.end() ? nullptr : &*found;
    };
    const auto* weapon = of(hands_.weapon, false);
    return !offhand ? weapon : weapon && weapon->hands > 1 ? nullptr : of(hands_.offhand, true);
}

void MovesRoom::arm_with(Hands next, bool at_once) {
    if (next.body != "Female") next.body = "Male";
    if (at_once) {
        auto got = read_armory(folder_, tile_folder);
        if (!got.wrong.empty()) throw std::runtime_error(got.wrong);
        take_armory(got);
        for (auto [id, other] : {std::pair{&next.weapon, false}, std::pair{&next.offhand, true}}) {   // by id or by name
            if (id->empty()) continue;
            const auto found = std::ranges::find_if(arms_, [&](const Arm& a) { return a.offhand == other && (same_piece(a.id, *id) || same_piece(a.name, *id)); });
            if (found == arms_.end()) throw std::runtime_error((other ? "nothing for the off hand is called " : "no weapon is called ") + *id);
            *id = found->id;
        }
        if (next.body == "Female" && body_file(next.body) == "body.bin") throw std::runtime_error("there is no body of the woman: Pack/body_female.bin");
    }
    if (at_once) {
        auto got = read_wardrobe(next.outfit);
        if (!got.wrong.empty()) throw std::runtime_error(got.wrong);
        next.outfit = got.id;
        take_wardrobe(got);
    }
    if (const auto it = std::ranges::find(outfits_, next.outfit, &OutfitRow::id); it != outfits_.end() && it->body != next.body) next.outfit.clear();   // it does not fit the other body
    outfit_tiles_ = tiles_of(outfits_, next.body, folder_);
    const bool other = next.body != body_shown_;
    hands_ = chosen = std::move(next);
    if (at_once) play_effects(0, true);
    to_the_hold();
    if (!other || !ready()) return;
    if (at_once) {
        Loaded got{.stamps = stamps(hands_.body), .who = hands_.body, .file = body_file(hands_.body)};
        load_all(folder_, got);
        seen_ = got.stamps;
        take_over(got);
    } else if (worker_ && !reading_) seen_ = stamps(hands_.body), read();   // else the next look finds it
}

MovesRoom::Armory MovesRoom::read_armory(const std::filesystem::path& folder, const std::filesystem::path& tiles) {
    Armory got;
    const auto table = folder / "Weapons/weapons.json";
    std::error_code gone;
    if (!std::filesystem::exists(table, gone)) { got.table = true; return got; }
    try { got.arms = read_arms(table); got.table = true; } catch (const std::exception& e) { got.wrong = e.what(); return got; }
    for (auto& a : got.arms) try {
        const auto glb = folder / "Weapons" / std::filesystem::path(std::u8string(a.file.begin(), a.file.end()));
        auto mesh = load_arm(glb);
        if (!tiles.empty()) try {
            const auto tile = tiles / ("arm-" + glb.stem().string() + ".png");
            const auto made = std::filesystem::last_write_time(glb);
            if (std::filesystem::last_write_time(tile, gone) != made || gone) {   // it has the time of the file that it shows
                auto half = tile;
                half += ".new";
                std::filesystem::create_directories(tiles);
                write_png(half, arm_tile(mesh, 192));
                std::filesystem::last_write_time(half, made);
                std::filesystem::rename(half, tile);
            }
            const auto name = tile.u8string();
            got.tiles[a.id] = std::string(name.begin(), name.end());
        } catch (const std::exception&) {}   // then its name stands there
        for (const auto& v : mesh.vertices) a.low = std::min(a.low, v.place[1]), a.high = std::max(a.high, v.place[1]);
        got.meshes[a.id] = std::move(mesh);
    } catch (const std::exception& e) { if (got.wrong.empty()) got.wrong = "weapons: " + a.file + ": " + e.what(); }
    return got;
}

void MovesRoom::take_armory(Armory& got) {
    if (got.table) try {
        check_bones(library_->skeleton, got.arms);
        for (auto& [id, mesh] : got.meshes) arena_->set_figure("arm:" + id, mesh, 1);
        std::erase_if(got.arms, [&](const Arm& a) { return !got.meshes.contains(a.id) && std::ranges::none_of(arms_, [&](const Arm& old) { return old.id == a.id; }); });   // of a broken file the last good one stays
        arms_ = std::move(got.arms);
        weapon_tiles_.clear();
        offhand_tiles_.clear();
        for (const auto& a : arms_) (a.offhand ? offhand_tiles_ : weapon_tiles_).push_back({a.name, got.tiles[a.id]});
    } catch (const std::exception& e) { got.wrong = e.what(); }
    arms_wrong_ = got.wrong;
    body_tiles_.clear();
    for (const char* body : {"Male", "Female"}) if (*body == 'M' || body_file(body) != "body.bin") body_tiles_.push_back({body, ""});
}

void MovesRoom::watch_arms() {
    if (arming_) return;
    std::vector<std::filesystem::path> files{folder_ / "Weapons/weapons.json", folder_ / "Pack/body_female.bin"};
    std::error_code gone;
    for (const auto& one : std::filesystem::directory_iterator(folder_ / "Weapons", gone)) if (one.path().extension() == ".glb") files.push_back(one.path());
    std::sort(files.begin() + 2, files.end());
    auto seen = stamps_of(std::move(files));
    if (arms_known_ && seen == arms_read_ && (arms_wrong_.empty() || arms_tries_ >= 3)) return;
    if (arms_known_ && seen != arms_seen_) { arms_seen_ = std::move(seen); arms_tries_ = 0; return; }   // it may still be written: the next look tells
    arms_known_ = arming_ = true;
    ++arms_tries_;
    arms_seen_ = arms_read_ = std::move(seen);
    worker_->post([this, folder = folder_, tiles = tile_folder]() -> Worker::Apply {
        auto got = std::make_shared<Armory>(read_armory(folder, tiles));
        return [this, got] { arming_ = false; take_armory(*got); };
    });
}


MovesRoom::Wardrobe MovesRoom::read_wardrobe(const std::string& id) const {
    Wardrobe got;
    try {
        got.rows = read_outfits(folder_ / "Outfits/outfits.json");
        if (id.empty()) return got;
        const auto it = std::ranges::find_if(got.rows, [&](const OutfitRow& r) { return same_piece(r.id, id) || same_piece(r.name, id); });
        if (it == got.rows.end()) throw std::runtime_error("no set of armour is called " + id);
        got.id = it->id;
        got.outfit = load_armour_set(folder_ / "Outfits" / std::filesystem::path(std::u8string(it->file.begin(), it->file.end())));
    } catch (const std::exception& e) { got.wrong = e.what(); }
    return got;
}

void MovesRoom::take_wardrobe(Wardrobe& got) {
    outfits_wrong_ = got.wrong;
    if (!got.rows.empty() || got.wrong.empty()) outfits_ = std::move(got.rows);
    outfit_tiles_ = tiles_of(outfits_, hands_.body, folder_);
    if (!got.outfit) return;                   // of a broken file the last good one stays
    try {
        auto fresh = std::make_unique<Dressed>(got.outfit, library_->skeleton);
        arena_->set_figure("outfit", got.outfit->mesh, got.outfit->drawn.size());
        got.outfit->mesh = {};
        outfit_ = std::move(got.outfit), outfit_id_ = got.id, dressed_ = std::move(fresh), cut_ = false, dressed_clip_ = -1;
        cloth_motion_.open(*outfit_);
        if (!body_triangles_.empty()) arena_->show_body(body_triangles_);
    } catch (const std::exception& e) { outfits_wrong_ = e.what(); }
}

void MovesRoom::watch_outfits() {
    if (dressing_ || !ready()) return;
    std::vector<std::filesystem::path> files;
    std::error_code gone;
    for (const auto& one : std::filesystem::directory_iterator(folder_ / "Outfits", gone)) if (const auto end = one.path().extension(); end == ".glb" || end == ".json") files.push_back(one.path());
    std::sort(files.begin(), files.end());
    auto seen = stamps_of(std::move(files));
    if (outfits_known_ && seen == outfits_read_ && (hands_.outfit == outfit_asked_ || hands_.outfit.empty())) return;
    if (outfits_known_ && seen != outfits_read_ && seen != outfits_seen_) { outfits_seen_ = std::move(seen); return; }   // it may still be written: the next look tells
    outfits_known_ = dressing_ = true;
    outfits_seen_ = outfits_read_ = std::move(seen);
    outfit_asked_ = hands_.outfit;
    worker_->post([this, id = hands_.outfit]() -> Worker::Apply {
        auto got = std::make_shared<Wardrobe>(read_wardrobe(id));
        return [this, got] { dressing_ = false; take_wardrobe(*got); };
    });
}

bool MovesRoom::armoured() {
    const bool on = dressed_ && !hands_.outfit.empty() && hands_.outfit == outfit_id_ && hands_.body == body_shown_;
    if (on != cut_ && !body_triangles_.empty()) {
        cut_ = on;
        if (!on) arena_->show_body(body_triangles_);
        else try { arena_->show_body(skin_left(*outfit_, body_triangles_)); } catch (const std::exception& e) { outfits_wrong_ = e.what(); }
        if (on) dressed_->start_again(), dressed_clip_ = -1;
    }
    return on;
}

std::string MovesRoom::cloth_motion(const std::string& lines) {
    std::string said;
    for (std::size_t from = 0; from <= lines.size();) {
        const std::size_t to = std::min(lines.find(';', from), lines.size());
        if (const auto one = lines.substr(from, to - from); one.find_first_not_of(' ') != std::string::npos) said = cloth_motion_.command(one);
        from = to + 1;
    }
    return said;
}

void MovesRoom::wear(const Vec3& wind) {
    std::vector<Dressed::Place> under;
    Vec3 tail{};
    if (mode_ == Mode::Game) if (const auto it = game_->figures().find(kMount); it != game_->figures().end() && it->second.placed() && game_->asked().contains(kMount)) {
        tail = it->second.look() * Vec3{0, 0, -1};
        for (const auto& r : outfit_->mount_rounds) {
            Dressed::Place at{{0, -1e3f, 0}, {0, 0, 0, 1}};   // an animal without this bone
            if (const int node = it->second.model().node(r.bone); node >= 0) it->second.bone(node, at.at, at.turn);
            under.push_back(at);
        }
    }
    const Vec3* saddle = mode_ == Mode::Game ? game_->saddle() : nullptr;
    cloth_motion_.follow(*dressed_);
    dressed_->seat(saddle && std::hypot(places_[1].x - saddle->x, places_[1].z - saddle->z) < kOverSaddle, tail);   // or the cape hangs between his back and the saddle
    dressed_->pose(places_, turns_, under, std::exchange(since_, 0.f), wind, places_[0].y);
}

Vec3 MovesRoom::wind_of_clip() const {
    if (on_its_way_) return {};
    const auto* led = legs();
    const auto& clip = led ? *led : library_->moves.clips[clip_];
    const float at = led ? legs_at_ : at_;
    const float to = clip.loop ? at + 1 : std::min(at + 1, clip.frames - 1.f);
    const Root a = library_->moves.way(clip, at), b = library_->moves.way(clip, to);
    return back(looking(a.look)) * Vec3{b.x - a.x, 0, b.z - a.z} * (-kMotionRate * outfit_->along);
}

void MovesRoom::run_up() {
    const float at = at_, legs_at = legs_at_;
    const auto& clip = library_->moves.clips[clip_];
    const auto* led = legs();
    const auto before = [&](const ClipInfo& c, float now, int frames) {
        const float then = now - frames;
        return then >= 0 ? then : !c.loop || on_its_way_ ? 0 : c.frames - 1 - std::fmod(-then - 1, static_cast<float>(c.frames));
    };
    dressed_->start_again();
    for (int frames = 90; frames > 0; --frames) {
        at_ = before(clip, at, frames);
        if (led) legs_at_ = before(*led, legs_at, frames);
        const Root way = on_its_way_ ? library_->moves.way(led ? *led : clip, led ? legs_at_ : at_) : Root{};
        stand_body(library_->skeleton, {way.x, 0, way.z}, looking(way.look), pose_now(), places_, turns_);
        since_ = 1 / kMotionRate;
        std::vector<Arena::Shown> held;
        hold_arms(held);
        wear(wind_of_clip());
    }
    at_ = at, legs_at_ = legs_at, since_ = 1 / kMotionRate;
}

void MovesRoom::play_effects(float seconds, bool at_once) {
    for (int i = 0; i < 2; ++i) {
        auto& plays = plays_[i];
        const auto* held = effects_on ? arm(i == 1) : nullptr;
        const auto wanted = held && !held->effects.empty() ? held->effects.front() : Playing{};
        if (plays.of == wanted) {
            if (plays.live) plays.live->advance(seconds);
            continue;
        }
        plays = {wanted};
        plays_wrong_.clear();
        if (wanted.file.empty()) continue;
        const auto read = [file = root / std::filesystem::path(std::u8string(wanted.file.begin(), wanted.file.end())), root = root, card = renderer_->device()->rhi().GetAdapterLuid()] { return read_effect(root, file, card); };
        if (at_once) {
            plays.live = std::make_shared<LiveEffect>(*renderer_->device(), read());
            plays.live->seek(std::min(3., plays.live->seconds()));   // it has been playing for a while
            continue;
        }
        worker_->post([this, i, wanted, read]() -> Worker::Apply {
            try {
                return [this, i, wanted, opened = read()] {
                    if (plays_[i].of == wanted && !plays_[i].live) plays_[i].live = std::make_shared<LiveEffect>(*renderer_->device(), opened);
                };
            } catch (const std::exception& e) {
                fall::note("%s", e.what());
                return [this, i, wanted, why = std::string(e.what())] { if (plays_[i].of == wanted) plays_wrong_ = "The effect of this weapon does not play: " + why; };
            }
        });
    }
}

std::vector<LiveEffect*> MovesRoom::effects_seen() const {
    std::vector<LiveEffect*> out;
    for (const auto& p : plays_) if (p.live && p.seen) out.push_back(p.live.get());
    return out;
}

void MovesRoom::hold_arms(std::vector<Arena::Shown>& shown) {
    for (auto& p : plays_) p.seen = false;
    const Arm* held[] = {arm(false), arm(true)};
    const auto& s = library_->skeleton;
    const Rigid root{turns_[0], places_[0]};
    const bool worn = armoured();
    std::vector<std::string> taken;
    for (int i = 0; i < 2; ++i) {
        if (!held[i]) continue;
        const auto at = arm_at(s, *held[i], body_shown_, places_, turns_);
        const Rigid in_hand{at.q, at.p};
        const auto now = carries(i);
        if (worn) dressed_->lean(held[i]->id, leaning(now));
        const auto led = lead(now, in_hand, worn ? dressed_->place(held[i]->id, places_, turns_) : nullptr, root);
        if (led.hand > 0 && held[i]->bone.starts_with("hand")) {   // the hand goes with the piece
            const int hand = s.bone(held[i]->bone);
            const Rigid to = led.at * in_hand.back() * Rigid{turns_[hand], places_[hand]};
            reach_arm(s, held[i]->bone == "hand_r", mix(places_[hand], to.at, led.hand), mix(turns_[hand], to.turn, led.hand), places_, turns_);
        }
        if (const auto f = held[i]->fingers.find(body_shown_); f != held[i]->fingers.end()) lay_fingers(s, f->second, places_, turns_, led.closed);
        if (!led.shown || led.worn) continue;
        taken.push_back(held[i]->id);
        held_at_[i] = {catalog::rows(led.at)};
        if (auto& p = plays_[i]; p.live) {
            const Vec3 place = led.at * Vec3{p.of.at[0], p.of.at[1], p.of.at[2]};
            p.live->at = {place.x, place.y, place.z};
            const Vec3 front = led.at.turn * Vec3{0, 0, 1};
            p.live->turn = std::atan2(front.x, front.z);   // smoke goes upward however the staff leans
            p.seen = true;
        }
        shown.push_back({"arm:" + held[i]->id, &held_at_[i], true});
    }
    if (worn) dressed_->take(taken);
}

// The maps of a coat: first their files, then their pictures.
struct MovesRoom::Coat {
    struct File { std::filesystem::path path; Texel texel; };
    std::vector<File> files;
    std::map<std::string, std::array<int, 3>> maps;
    std::vector<Picture> pictures;
    void read() {
        for (const auto& f : files) pictures.push_back(picture_of(f.path));
    }
    static Picture picture_of(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), {});
        if (bytes.empty()) throw std::runtime_error("the map " + path.filename().string() + " is not there");
        return read_picture(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size());
    }
};

MovesRoom::Coat MovesRoom::maps_of(const std::filesystem::path& folder, const Mount::Coat* coat) {
    Coat out;
    if (coat) for (const auto& [material, maps] : coat->maps) {
        auto& at = out.maps[material] = {-1, -1, -1};
        constexpr Texel kinds[] = {Texel::Color, Texel::Normal, Texel::Data};
        for (int k = 0; k < 3; ++k)
            if (!maps[k].empty()) at[k] = static_cast<int>(out.files.size()), out.files.push_back({folder / "Play" / std::filesystem::path(maps[k]), kinds[k]});
    }
    return out;
}

// One picture after the other beside the running game, and all of them at once on the mount; until then it keeps the coat before.
void MovesRoom::lay_coat(bool at_once) {
    const unsigned mine = ++*coats_;
    mounts_wrong_.clear();
    laying_ = false;
    auto next = std::make_shared<Coat>(maps_of(folder_, coat()));
    if (at_once) next->read();
    auto up = std::make_shared<std::vector<Texture>>();
    if (at_once || next->files.empty()) {
        for (std::size_t i = 0; i < next->files.size(); ++i) up->push_back(renderer_->upload(next->pictures[i], next->files[i].texel, true));
        arena_->paint(kMount, next->maps, std::move(*up));
        return;
    }
    laying_ = true;
    for (std::size_t i = 0; i < next->files.size(); ++i)
        worker_->post([this, mine, count = coats_, next, up, i]() -> Worker::Apply {
            if (*count != mine) return [] {};
            auto picture = std::make_shared<Picture>();
            std::string failed;
            try { *picture = Coat::picture_of(next->files[i].path); } catch (const std::exception& e) { failed = e.what(); }
            return [this, mine, next, up, i, picture, failed] {
                if (*coats_ != mine) return;
                if (!failed.empty()) { ++*coats_; laying_ = false; mounts_wrong_ = "The coat was refused: " + failed; return; }
                up->push_back(renderer_->upload(*picture, next->files[i].texel, true));
                if (up->size() < next->files.size()) return;
                laying_ = false;
                arena_->paint(kMount, next->maps, std::move(*up));
            };
        });
}

bool MovesRoom::watch_figures() {
    for (const auto& name : game_->asked()) {
        auto& f = figures_[name];
        auto seen = stamps_of_figure<Stamp>(folder_, file_of(name));
        if (seen != f.seen) { f.seen = std::move(seen); continue; }   // it may still be written: the next look tells
        if (seen.empty() || seen == f.tried) continue;
        f.tried = std::move(seen);
        read_figure(name);
        return true;
    }
    return false;
}

void MovesRoom::read_figure(const std::string& name) {
    reading_ = true;
    const bool rides = name == kMount && mount();
    const auto as = file_of(name), coat_name = rides && coat() ? coat()->name : std::string();
    auto laid = std::make_shared<Coat>(rides ? maps_of(folder_, coat()) : Coat());   // with its coat: it does not show in another one first
    worker_->post([this, file = folder_ / "Play" / (as + ".glb"), name, rides, as, coat_name, laid]() -> Worker::Apply {
        auto got = std::make_shared<FigureFile>();
        std::string failed, unlaid;
        try { *got = load_figure(file); got->model->name = name; } catch (const std::exception& e) { failed = e.what(); }
        try { laid->read(); } catch (const std::exception& e) { unlaid = e.what(); laid->maps.clear(), laid->files.clear(); }
        return [this, got, failed, unlaid, name, rides, as, coat_name, laid] {
            reading_ = false;
            std::string why = failed;
            if (why.empty()) try {
                if (rides && file_of(name) != as) { figures_[name] = {}; return; }   // another one was chosen meanwhile
                take_figure(*got);
                if (rides) {
                    std::vector<Texture> up;
                    for (std::size_t i = 0; i < laid->files.size(); ++i) up.push_back(renderer_->upload(laid->pictures[i], laid->files[i].texel, true));
                    arena_->paint(name, laid->maps, std::move(up));
                    if (!unlaid.empty()) mounts_wrong_ = "The coat was refused: " + unlaid;
                    if (coat() && coat()->name != coat_name) lay_coat();
                }
            } catch (const std::exception& e) { why = e.what(); }
            if (!why.empty()) refused_ = name + " was refused: " + why;
        };
    });
}

void MovesRoom::take_figure(FigureFile& got) {
    arena_->set_figure(got.model->name, got.mesh, got.model->bones.size());
    game_->set_figure(got.model);
    if (got.model->name != kMount) return;
    mounted_ = got.model;
    gear_ = choices_of(mounted_->model);
    know_mount();
    dress();
}

bool MovesRoom::watch() {
    const auto now = GetTickCount64();
    if (!worker_ || reading_ || now < next_look_) return false;
    next_look_ = now + 500;
    if (ready()) watch_arms(), watch_outfits();
    const bool news = ready() && watch_mounts();
    if (reading_ || (ready() && watch_figures())) return news;
    auto seen = stamps(hands_.body);
    if (seen != seen_) { seen_ = std::move(seen); return news; }   // it may still be written: the next look tells
    if (ready() && seen == read_) return !std::exchange(refused_, {}).empty() || news;
    if (seen == not_taken_ && tries_ >= 3) return false;
    read();
    return false;
}

void MovesRoom::read() {
    reading_ = true;
    const auto same = [&](const Stamp& s) { return std::find(read_.begin(), read_.end(), s) != read_.end(); };
    const auto clips = move_files(folder_).size();
    const bool body = !ready() || !std::all_of(seen_.begin() + std::min(clips, seen_.size()), seen_.end(), same);
    worker_->post([this, folder = folder_, stamps = seen_, body, who = hands_.body, file = body_file(hands_.body)]() -> Worker::Apply {
        auto got = std::make_shared<Loaded>();
        got->body = body;
        got->stamps = stamps;
        got->who = who;
        got->file = file;
        std::string failed;
        try { load_all(folder, *got); } catch (const std::exception& e) { failed = e.what(); }
        return [this, got, failed] {
            reading_ = false;
            std::string why = failed;
            if (why.empty()) try { take_over(*got); } catch (const std::exception& e) { why = e.what(); }
            if (why.empty()) { refused_.clear(); status_.clear(); not_taken_.clear(); tries_ = 0; return; }
            tries_ = got->stamps == not_taken_ ? tries_ + 1 : 1;
            not_taken_ = got->stamps;
            next_look_ = GetTickCount64() + 1500;   // somebody else may have had it open
            if (ready()) refused_ = "The new animations were refused: " + why + ". The last good ones play on.";
            else status_ = why;
        };
    });
}

void MovesRoom::load_all(const std::filesystem::path& folder, Loaded& got) {
    got.library = std::make_unique<Library3>(load_moves(folder, got.file));
    if (got.body) for (const auto& [kind, file] : got.library->body.maps) got.maps[kind] = read_picture(folder / file);
}

void MovesRoom::take_over(Loaded& got) {
    auto& next = *got.library;
    std::vector<std::string> maps;
    for (const auto& [kind, file] : next.body.maps) maps.push_back(file);
    std::unique_ptr<Arena> arena;
    if (got.body) {
        arena = std::make_unique<Arena>(*renderer_);
        arena->set_body(next.skeleton, next.body, got.maps);
        if (arena_) arena->take_figures(*arena_);
    }
    body_triangles_ = std::move(next.body.indices);
    cut_ = false;
    next.body = {};   // it is on the card now
    if (!ready()) {
        game_ = std::make_unique<Game>(next.skeleton, next.moves, folder_ / "Play", folder_ / "Play/tuning.json");
    } else {
        std::set<std::string> added;
        for (const auto& c : next.moves.clips) if (!library_->moves.clip(c.id)) added.insert(c.id);
        if (!added.empty()) fresh_ = std::move(added);
        const std::string shown = library_->moves.clips[clip_].id;
        game_->adopt(next.skeleton, next.moves);
        const auto* clip = next.moves.clip(shown);
        clip_ = clip ? static_cast<int>(clip - next.moves.clips.data()) : 0;
        if (!clip) at_ = rest_ = 0;
        else if (!clip->loop) at_ = std::min(at_, clip->frames - 1.f);
    }
    if (arena) { arena_ = std::move(arena); world_shown_ = -1; picture_ = nullptr; }
    library_ = std::move(got.library);
    if (got.body) body_shown_ = got.who;
    if (maps != maps_) { maps_ = maps; got.stamps = seen_ = stamps(got.who); }   // the maps are looked at from now on
    read_ = got.stamps;
    legs_tiles_.clear();
    legs_ids_.clear();
    for (const auto& [label, ids] : {std::pair<const char*, std::vector<const char*>>{"idle", {"idle"}}, {"walk", {"walk_f", "walk"}}, {"run", {"run_f"}}, {"left", {"walk_l"}}, {"right", {"walk_r"}}, {"back", {"walk_b"}}})
        for (const char* id : ids) if (library_->moves.clip(id)) { legs_tiles_.push_back({label, {}}); legs_ids_.push_back(id); break; }
    if (const auto* clip = library_->moves.clip(wanted_)) { choose(*clip); wanted_.clear(); }
    if (look_) put_on(*std::exchange(look_, {}));
}

// ---- time

namespace {
constexpr float kFade = .2f;                   // seconds
float smooth(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3 - 2 * x); }
bool goes(const ClipInfo& c) { return c.weapons.empty() && (c.loop || c.way > .5f); }   // a movement, legs and all; the rest can lie over another's legs
}  // namespace

bool MovesRoom::listed(const ClipInfo& c) const {
    if (everything || arms_.empty()) return true;
    if (!c.weapons.empty()) return fits(c.weapons, hands_, arms_);
    return !(arm(false) || arm(true)) || !c.path[0].starts_with("Riding");
}

std::vector<std::string> MovesRoom::list_now() const {
    std::vector<std::string> out;
    for (const bool own : {true, false}) for (const auto& c : library_->moves.clips) if (listed(c) && own == !c.weapons.empty()) out.push_back(c.id);
    return out;
}

const ClipInfo* MovesRoom::legs() const {
    return legs_.empty() || mode_ != Mode::Clip || goes(library_->moves.clips[clip_]) ? nullptr : library_->moves.clip(legs_);
}

Held MovesRoom::held() const {
    Held h;
    if (const auto* a = arm(false)) h.weapon = a->id, h.hold = a->hold, h.hands = a->hands, h.free_hand = a->free_hand;
    if (const auto* a = arm(true)) h.offhand = a->id, h.offhand_hold = a->hold;
    for (const auto& c : library_->moves.clips) {
        if (c.loop || c.weapons.empty() || !fits(c.weapons, hands_, arms_)) continue;
        if (c.arms.empty()) h.clips.push_back(c.id);
        else if (const auto& a = c.arms.back(); a.to != HandOver::To::Free && a.piece == c.arms.front().piece)
            if (auto& over = h.over[a.piece][a.to == HandOver::To::Worn]; over.empty()) over = c.id;
    }
    for (int k = 0; k < 2; ++k)
        if (const auto* a = arm(k == 1); a && !a->at.empty()) {
            const auto own = a->at.find(body_shown_);
            h.piece[k] = {a->share, own != a->at.end() ? own->second : a->at.begin()->second, a->low, a->high, a->bone.ends_with("_l") ? 0 : 1};
        }
    return h;
}

Carried MovesRoom::carries(int piece) const {
    if (mode_ == Mode::Game) return game_->carries()[piece];
    return carried(&library_->moves.clips[clip_], piece, at_ / kMotionRate, HandOver::To::Hand);
}

// Hips and legs of the movement, the arms as they carry what lies in the hands, over it from the waist up the clip of the trunk: it comes and goes softly.
BodyPose MovesRoom::pose_now() {
    const auto& m = library_->moves;
    const auto& s = library_->skeleton;
    const auto& clip = m.clips[clip_];
    const auto* led = legs();
    const auto& under = led ? *led : clip;
    auto pose = m.pose(under, led ? legs_at_ : at_);
    const auto holds = held();
    Carry carry;
    const std::array<HandOver::To, 2> places{carries(0).place, carries(1).place};
    const auto in_hand = [&](int k) { return places[k] == HandOver::To::Hand ? 1.f : 0.f; };
    if (under.weapons.empty() && !under.path[0].starts_with("Riding")) {
        constexpr float kStep = 1.f / 30;
        const float at = led ? legs_at_ : at_;
        for (int i = 30; i >= 0; --i) {   // the second before it, so that a place in the clip always looks the same
            const float then = at - i * kStep * kMotionRate;
            const Root way = m.way(under, then);
            carry.step(s, m.pose(under, then), {way.x, 0, way.z}, looking(way.look), holds, kStep);
        }
        carry.lay(s, m, holds, {in_hand(0), in_hand(1)}, pose);
    }
    const float much = led && !clip.loop ? smooth(at_ / 8) * smooth((clip.frames - 1 - at_) / 15) : 1;
    if (led && clip.id != holds.hold && clip.id != holds.offhand_hold) lay_over(s, s.bone("spine_01"), m.pose(clip, at_), much, pose);
    lay_other(s, m, holds, clip, places, much, carry, pose);
    if (fade_ > 0) {
        const float old = smooth(fade_ / kFade);
        if (!fade_all_) lay_over(s, s.bone("spine_01"), before_, old, pose);
        else {
            for (int k = 0; k < kMoving; ++k) pose.turn[k] = mix(pose.turn[k], before_.turn[k], old);
            for (int k = 0; k < 2; ++k) pose.curl[k] += (before_.curl[k] - pose.curl[k]) * old;
            pose.hip = pose.hip + (before_.hip - pose.hip) * old;
        }
    }
    shown_ = pose;
    has_shown_ = true;
    return pose;
}

void MovesRoom::fade_from(bool whole) {
    if (!has_shown_ || mode_ != Mode::Clip) return;
    before_ = shown_;
    fade_all_ = whole || (fade_ > 0 && fade_all_);
    fade_ = kFade;
}

void MovesRoom::set_legs(const std::string& id) {
    if (!ready()) return;
    const bool still = !playing_;
    const float at = at_;
    fade_from(true);
    const auto* clip = library_->moves.clip(id);
    legs_ = clip ? id : "";
    legs_at_ = 0;
    if (clip && goes(library_->moves.clips[clip_])) choose(*clip);   // nothing lies over them yet
    if (still) at_ = legs_at_ = at, fade_ = 0, playing_ = false;
}

void MovesRoom::to_the_hold() {
    if (!ready() || mode_ != Mode::Clip || listed(library_->moves.clips[clip_])) return;
    reveal_ = true;
    for (const bool other : {false, true})
        if (const auto* a = arm(other)) if (const auto* c = library_->moves.clip(a->hold)) return choose(*c);
    for (const auto& c : library_->moves.clips) if (goes(c) && listed(c)) return choose(c);
}

void MovesRoom::choose(const ClipInfo& clip) {
    if (!clip.weapons.empty() && !arms_.empty()) hands_ = chosen = hands_for(clip.weapons, hands_, arms_);
    const float was_at = std::exchange(at_, 0.f);
    if (!legs_.empty()) {
        const auto& was = library_->moves.clips[clip_];
        fade_from(goes(clip));
        if (goes(clip)) {
            if (clip.id == legs_) at_ = goes(was) ? 0 : legs_at_;
            else legs_ = std::ranges::find(legs_ids_, clip.id) == legs_ids_.end() ? "" : clip.id;
        } else if (goes(was)) legs_at_ = was.id == legs_ ? was_at : 0;
    }
    clip_ = static_cast<int>(&clip - library_->moves.clips.data());
    rest_ = 0;
    playing_ = true;
    mode_ = Mode::Clip;
    hold_mouse(false);
}

void MovesRoom::show_clip(const std::string& id, float seconds, bool on_its_way) {
    if (!ready()) throw std::runtime_error(status_);
    const auto* clip = library_->moves.clip(id);
    if (!clip) throw std::runtime_error("no animation called " + id);
    choose(*clip);
    on_its_way_ = on_its_way;
    at_ = seconds * kMotionRate;
    playing_ = false;
}

void MovesRoom::show_game() { mode_ = Mode::Game; }

void MovesRoom::set_ground(const std::string& name) {
    if (!ready()) throw std::runtime_error(status_);
    game_->set_ground(name);
    if (game_->ground() != name) throw std::runtime_error(game_->error());
}

MovesRoom::Look MovesRoom::look() const {
    if (look_) return *look_;
    return {ready() && clip_ >= 0 && clip_ < static_cast<int>(library_->moves.clips.size()) ? library_->moves.clips[clip_].id : wanted_, legs_, mode_, hands_, at_, speed_, yaw_, pitch_, away_, playing_, follow_, bones_, feet_, way_, closed_};
}

void MovesRoom::put_on(Look look) {
    if (!ready()) { look_ = std::move(look); return; }
    if (const auto* clip = library_->moves.clip(look.clip)) {
        choose(*clip);
        at_ = look.at;
    }
    legs_ = look.legs;
    mode_ = look.mode;
    hands_ = chosen = look.hands;
    speed_ = look.speed;
    yaw_ = look.yaw, pitch_ = look.pitch, away_ = look.away;
    playing_ = look.playing, follow_ = look.follow, bones_ = look.bones, feet_ = look.feet, way_ = look.way;
    closed_ = std::move(look.closed);
}

void MovesRoom::start_with(const std::string& id) {
    if (id == "game") show_game();
    else if (!ready()) wanted_ = id;
    else if (const auto* clip = library_->moves.clip(id)) choose(*clip);
}

void MovesRoom::set_value(const std::string& name, double value) {
    if (!ready()) throw std::runtime_error(status_);
    for (auto& t : game_->tunables()) if (t.name == name) { t.value = value; return; }
    throw std::runtime_error("the script has no value called " + name);
}

bool MovesRoom::running() const { return ready() && (mode_ == Mode::Game || playing_ || plays_[0].live || plays_[1].live); }

void MovesRoom::leave() { hold_mouse(false); }

void MovesRoom::advance(float seconds) {
    if (!ready()) return;
    play_effects(seconds);
    if (mode_ == Mode::Game) {
        if (const auto now = GetTickCount64(); now - looked_ > 300) { looked_ = now; game_->refresh(); }
        game_->set_held(held());
        game_->tick(keys_now(), seconds);
        since_ += seconds;
        return;
    }
    const auto& clip = library_->moves.clips[clip_];
    fade_ = std::max(0.f, fade_ - seconds);
    if (!playing_) return;
    const auto round = [&](const ClipInfo& c, float& at) {
        const float rounds = on_its_way_ && c.way > .1f ? std::ceil(12 / c.way) : 1;   // on its way it goes a dozen metres, then from the start again
        if (at >= rounds * c.frames) at = std::fmod(at, rounds * c.frames);
    };
    at_ += seconds * speed_ * kMotionRate;
    since_ += seconds * speed_;
    if (const auto* led = legs()) { legs_at_ += seconds * speed_ * kMotionRate; round(*led, legs_at_); }
    if (clip.loop) round(clip, at_);
    else if (at_ > clip.frames - 1) {
        at_ = clip.frames - 1.f;
        rest_ += seconds;
        if (rest_ > .7f) at_ = rest_ = 0;
    }
}

#ifdef _WIN32   // else: window_linux.cpp
Input MovesRoom::keys_now() {
    Input in;
    if (!window_ || GetForegroundWindow() != window_) { hold_mouse(false); return in; }
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) hold_mouse(false);
    if (held_) {
        const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        for (char c = 'A'; c <= 'Z'; ++c) if (down(c)) in.down.insert(std::string(1, static_cast<char>(c - 'A' + 'a')));
        for (char c = '0'; c <= '9'; ++c) if (down(c)) in.down.insert(std::string(1, c));
        for (const auto& [name, key] : kKeys) if (down(key)) in.down.insert(name);
        if (!down(VK_LBUTTON)) let_go_ = true;
        else if (!let_go_) in.down.erase("mouse left");
        POINT at;
        RECT inside;
        GetClientRect(window_, &inside);
        POINT middle{(inside.right - inside.left) / 2, (inside.bottom - inside.top) / 2};
        ClientToScreen(window_, &middle);
        if (GetCursorPos(&at)) { in.turn_x = static_cast<float>(at.x - middle.x); in.turn_y = static_cast<float>(at.y - middle.y); SetCursorPos(middle.x, middle.y); }
        in.wheel = wheel_;
    }
    wheel_ = 0;
    if (const auto now = GetTickCount64(); now >= pad_asked_) {
        XINPUT_STATE pad{};
        if (XInputGetState(0, &pad) != ERROR_SUCCESS) pad_asked_ = now + 2000;   // asking for one that is not there takes time
        else {
            const auto axis = [](SHORT v) { const float x = std::clamp(v / 32767.f, -1.f, 1.f), a = std::abs(x); return a < .2f ? 0.f : std::copysign((a - .2f) / .8f, x); };
            in.stick[0] = axis(pad.Gamepad.sThumbLX); in.stick[1] = axis(pad.Gamepad.sThumbLY);
            in.stick[2] = axis(pad.Gamepad.sThumbRX); in.stick[3] = axis(pad.Gamepad.sThumbRY);
            in.triggers[0] = pad.Gamepad.bLeftTrigger / 255.f; in.triggers[1] = pad.Gamepad.bRightTrigger / 255.f;
            for (const auto& [name, bit] : kPad) if (pad.Gamepad.wButtons & bit) in.down.insert(name);
        }
    }
    return in;
}

void MovesRoom::hold_mouse(bool on) {
    if (on == held_ || !window_) return;
    held_ = on;
    let_go_ = false;
    if (on) {
        GetCursorPos(&back_to_);
        RECT inside;
        GetClientRect(window_, &inside);
        POINT middle{(inside.right - inside.left) / 2, (inside.bottom - inside.top) / 2};
        ClientToScreen(window_, &middle);
        SetCursorPos(middle.x, middle.y);
    } else SetCursorPos(back_to_.x, back_to_.y);
}
#endif

// ---- the list

void MovesRoom::list(float width) {
    if (!ready()) { ImGui::TextWrapped("%s", status_.c_str()); return; }
    const auto& clips = library_->moves.clips;
    const float little = ImGui::GetStyle().FontSizeBase * .82f;
    if (!arms_.empty()) {
        static const char* which[] = {"for these hands", "all"};
        if (const int to = segments("which", which, 2, everything); to >= 0) { everything = to == 1; reveal_ = true; to_the_hold(); }
        ImGui::Spacing();
    }
    const auto own = [&](const ClipInfo& c) { return !everything && !arms_.empty() && !c.weapons.empty() && listed(c); };
    const auto news = std::ranges::count_if(clips, [&](const ClipInfo& c) { return fresh_.contains(c.id) && listed(c); });
    ImGui::BeginChild("clips");
    auto* draw = GetWindowDrawList();   // of the list itself: cut off at its edges
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {0, px(1)});
    const auto title = [&](const std::string& key, const std::string& name, int count, std::ptrdiff_t fresh, float indent, bool strong) {   // false: closed
        const auto at = ImGui::GetCursorScreenPos();
        const float high = ImGui::GetTextLineHeight() + px(strong ? 12.f : 8.f), wide = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(key.c_str());
        if (ImGui::InvisibleButton("title", {wide, high}) && !closed_.erase(key)) closed_.insert(key);
        const bool over = ImGui::IsItemHovered(), open = !closed_.contains(key);
        ImGui::PopID();
        const float y = at.y + (high - ImGui::GetTextLineHeight()) / 2, x = at.x + indent;
        ImGui::RenderArrow(draw, {x, y + px(2)}, kDim, open ? ImGuiDir_Down : ImGuiDir_Right, .7f);
        ImGui::PushFont(strong ? bold() : nullptr, 0);
        draw->AddText({x + px(18), y}, strong ? kAccent : over ? kText : kDim, name.c_str());
        ImGui::PopFont();
        ImGui::PushFont(nullptr, little);
        const auto number = (fresh > 0 ? "new  " : "") + std::to_string(count);
        draw->AddText({at.x + wide - ImGui::CalcTextSize(number.c_str()).x - px(8), y + px(2)}, fresh > 0 ? kAccent : kDim, number.c_str());
        ImGui::PopFont();
        return open;
    };
    const auto row = [&](const ClipInfo& c, bool place) {   // place: the list may be moved to it
        const auto at = ImGui::GetCursorScreenPos();
        const float high = ImGui::GetTextLineHeight() + px(7), wide = ImGui::GetContentRegionAvail().x;
        ImGui::PushID(c.id.c_str());
        const bool on = mode_ == Mode::Clip && &c == &clips[clip_];
        if (ImGui::InvisibleButton("clip", {wide, high})) choose(c);
        const bool over = ImGui::IsItemHovered();
        if (on && place && reveal_) { ImGui::SetScrollHereY(); reveal_ = false; }
        ImGui::PopID();
        if (on || over) draw->AddRectFilled(at, {at.x + wide, at.y + high}, on ? kSelected : kRaised, px(4));
        const float y = at.y + (high - ImGui::GetTextLineHeight()) / 2;
        const bool fresh_one = fresh_.contains(c.id);
        const auto tail = (fresh_one ? "new  " : "") + (c.speed > .1f ? text_of("%.1f m/s", c.speed) : text_of("%.1f s", c.seconds()));
        ImGui::PushFont(nullptr, little);
        const float tail_wide = ImGui::CalcTextSize(tail.c_str()).x;
        draw->AddText({at.x + wide - tail_wide - px(8), y + px(2)}, fresh_one ? kAccent : kDim, tail.c_str());
        ImGui::PopFont();
        draw->AddText({at.x + px(30), y}, on ? kAccent : kText, clipped(c.title, wide - px(46) - tail_wide).c_str());
    };
    if (news && title("/new", "New", static_cast<int>(news), 0, 0, true)) {   // what the last change of the files brought, on top of all
        ImGui::PushID("new");
        for (const auto& c : clips) if (fresh_.contains(c.id) && listed(c)) row(c, false);
        ImGui::PopID();
    }
    if (const auto mine = std::ranges::count_if(clips, own); mine > 0) {   // what these hands are for, before the movements
        const auto* a = arm(false) ? arm(false) : arm(true);
        if (title("/own", a ? a->name : "Bare hands", static_cast<int>(mine), 0, 0, true)) {
            ImGui::PushID("own");
            for (const auto& c : clips) if (own(c)) row(c, true);
            ImGui::PopID();
        }
    }
    std::vector<std::string> tops;
    for (const auto& c : clips) if (listed(c) && !own(c) && std::find(tops.begin(), tops.end(), c.path[0]) == tops.end()) tops.push_back(c.path[0]);
    for (const auto& top : tops) {
        const auto within = [&](const ClipInfo& c, const std::string& sub) { return listed(c) && !own(c) && c.path[0] == top && (sub.empty() || (c.path.size() > 1 && c.path[1] == sub)); };
        const auto fresh = [&](const std::string& sub) { return std::count_if(clips.begin(), clips.end(), [&](const ClipInfo& c) { return within(c, sub) && fresh_.contains(c.id); }); };
        if (!title(top, top, static_cast<int>(std::count_if(clips.begin(), clips.end(), [&](const ClipInfo& c) { return within(c, ""); })), fresh(""), 0, true)) continue;
        std::vector<std::string> subs;
        for (const auto& c : clips) if (within(c, "") && c.path.size() > 1 && std::find(subs.begin(), subs.end(), c.path[1]) == subs.end()) subs.push_back(c.path[1]);
        for (const auto& sub : subs) {
            if (!title(top + '/' + sub, sub, static_cast<int>(std::count_if(clips.begin(), clips.end(), [&](const ClipInfo& c) { return within(c, sub); })), fresh(sub), px(12), false)) continue;
            for (const auto& c : clips) {
                if (!within(c, sub)) continue;
                row(c, true);
            }
        }
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    (void)width;
}

// ---- the picture

float MovesRoom::seconds() const { return library_ && clip_ >= 0 ? library_->moves.clips[clip_].seconds() : 0; }

Picture MovesRoom::still(float at, int width, int height) {
    const float kept = std::exchange(at_, at);
    clip_scene(width, height);
    at_ = kept;
    return renderer_->read_back(arena_->drawn());
}

void MovesRoom::clip_scene(int width, int height) {
    if (world_shown_ != 0) { arena_->set_world(stage_); world_shown_ = 0; }
    const auto& m = library_->moves;
    const auto& clip = m.clips[clip_];
    const auto* led = legs();
    const Root way = on_its_way_ ? m.way(led ? *led : clip, led ? legs_at_ : at_) : Root{};
    root_ = {way.x, 0, way.z};
    const bool worn = armoured();
    if (worn && since_ <= 0 && (dressed_clip_ != clip_ || dressed_at_ != at_)) run_up();
    dressed_clip_ = clip_, dressed_at_ = at_;
    stand_body(library_->skeleton, root_, looking(way.look), pose_now(), places_, turns_);
    const Vec3 to = (on_its_way_ && follow_ ? root_ : Vec3{}) + Vec3{0, .92f, 0};
    eye_ = {to + Vec3{std::sin(yaw_) * std::cos(pitch_), std::sin(pitch_), std::cos(yaw_) * std::cos(pitch_)} * away_, to, 32};
    eye_.at.y = std::max(eye_.at.y, .06f);
    std::vector<Arena::Shown> held;
    hold_arms(held);
    if (worn) wear(wind_of_clip()), held.push_back({"outfit", &dressed_->matrices(), true});
    skin(library_->skeleton, places_, turns_, skin_);
    picture_ = arena_->draw({eye_, root_, true, true, std::move(held), effects_seen()}, skin_, width, height);
}

void MovesRoom::game_scene(int width, int height, const std::array<float, 3>* eye) {
    if (world_shown_ != game_->world_version()) { arena_->set_world(game_->world()); world_shown_ = game_->world_version(); }
    eye_ = game_->eye();
    places_ = game_->places();
    turns_ = game_->turns();
    root_ = game_->at();
    if (eye) {
        const auto [yaw, pitch, away] = *eye;
        const Vec3 to = root_ + Vec3{0, .95f, 0};
        eye_ = {to + Vec3{std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)} * away, to, 32};
    }
    std::vector<Arena::Shown> figures;
    hold_arms(figures);
    if (armoured()) wear({}), figures.push_back({"outfit", &dressed_->matrices(), true});
    skin(library_->skeleton, places_, turns_, skin_);
    for (auto& [name, figure] : game_->figures()) if (figure.placed() && game_->asked().contains(name)) figures.push_back({name, &figure.matrices()});
    picture_ = arena_->draw({eye_, root_, false, true, std::move(figures), effects_seen()}, skin_, width, height);
}

void MovesRoom::overlay(const Eye& eye, ImVec2 lo, ImVec2 hi) {
    auto* draw = GetWindowDrawList();
    if (dressed_ && armoured()) cloth_motion_.overlay(eye, lo, hi, *dressed_);
    const float w = hi.x - lo.x, h = hi.y - lo.y;
    const auto line_to = [&](const Vec3& a, const Vec3& b, ImU32 colour, float thick) {
        float ax, ay, bx, by;
        if (seen_at(eye, a, w, h, ax, ay) && seen_at(eye, b, w, h, bx, by)) draw->AddLine({lo.x + ax, lo.y + ay}, {lo.x + bx, lo.y + by}, colour, thick);
    };
    const auto dot_at = [&](const Vec3& a, ImU32 colour, float size) { float x, y; if (seen_at(eye, a, w, h, x, y)) draw->AddCircleFilled({lo.x + x, lo.y + y}, size, colour); };
    const auto& s = library_->skeleton;
    if (bones_) {
        for (const int i : s.moving) {
            const int p = s.parent[i];
            if (p > 0) line_to(places_[p], places_[i], IM_COL32(255, 225, 150, 230), px(1.6f));
            dot_at(places_[i], IM_COL32(255, 240, 200, 255), px(2.4f));
        }
    }
    if (mode_ == Mode::Clip) {
        const auto& m = library_->moves;
        const auto* led = legs();              // the ground is that of the legs
        const auto& clip = led ? *led : m.clips[clip_];
        const float at = led ? legs_at_ : at_;
        if (way_ && on_its_way_) {
            const float end = clip.loop ? std::ceil(12 / std::max(clip.way, .1f)) * clip.frames : clip.frames - 1.f;
            Root before = m.way(clip, 0);
            for (float f = 4; f <= std::min(end, 1500.f); f += 4) {
                const Root r = m.way(clip, f);
                line_to({before.x, .01f, before.z}, {r.x, .01f, r.z}, f <= at ? kAccent : IM_COL32(0xd6, 0xc9, 0xa6, 110), px(2));
                before = r;
            }
            const Root r = m.way(clip, at);
            line_to({r.x, .01f, r.z}, Vec3{r.x, .01f, r.z} + ahead(r.look) * .5f, kAccent, px(3));
        }
        if (feet_) {
            const int frame = clip.first + (clip.loop ? static_cast<int>(at) % clip.frames : std::min(static_cast<int>(at), clip.frames - 1));
            for (int k = 0; k < 2; ++k) if (m.carries(frame, k)) dot_at({places_[s.bone(k ? "ball_r" : "ball_l")].x, .01f, places_[s.bone(k ? "ball_r" : "ball_l")].z}, k ? kRight : kLeft, px(5));
        }
        return;
    }
    for (const auto& d : game_->drawn()) {
        const ImU32 colour = ImGui::ColorConvertFloat4ToU32({d.colour.x, d.colour.y, d.colour.z, .9f});
        if (d.kind == Drawn::Kind::Dot) { dot_at(d.a, colour, px(d.size)); continue; }
        line_to(d.a, d.b, colour, px(d.size));
        if (d.kind == Drawn::Kind::Arrow) {
            const Vec3 way = d.b - d.a, side = cross(unit(way), {0, 1, 0}) * (length(way) * .28f), neck = d.a + way * .62f;
            line_to(d.b, neck + side, colour, px(d.size));
            line_to(d.b, neck - side, colour, px(d.size));
        }
    }
    if (feet_) for (int k = 0; k < 2; ++k) if (game_->feet().holds(k)) dot_at(places_[s.bone(k ? "ball_r" : "ball_l")], k ? kRight : kLeft, px(4));
}

void MovesRoom::middle(ImVec2 at, ImVec2 size, float bar) {
    toolbar(at, size.x, bar);
    const bool strip = mode_ == Mode::Clip && ready();
    const ImVec2 lo{at.x, at.y + bar}, hi{at.x + size.x, at.y + size.y - (strip ? bar : 0)};
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {0, 0});
    column("moves", lo, {hi.x - lo.x, hi.y - lo.y}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar();
    if (!ready()) {
        const auto wide = ImGui::CalcTextSize(status_.c_str());
        GetWindowDrawList()->AddText({(lo.x + hi.x - wide.x) / 2, (lo.y + hi.y) / 2}, kDim, status_.c_str());
        ImGui::End();
        return;
    }
    const int w = std::max(16, static_cast<int>(hi.x - lo.x)), h = std::max(16, static_cast<int>(hi.y - lo.y));
    ImGui::SetCursorScreenPos(lo);
    ImGui::InvisibleButton("view", {hi.x - lo.x, hi.y - lo.y}, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    const auto& io = ImGui::GetIO();
    if (mode_ == Mode::Clip) {
        if (ImGui::IsItemActive() && !(cloth_motion_.shown() && ImGui::IsMouseDown(ImGuiMouseButton_Left))) { yaw_ -= io.MouseDelta.x * .008f; pitch_ = std::clamp(pitch_ + io.MouseDelta.y * .008f, -.12f, 1.5f); }
        if (ImGui::IsItemHovered() && io.MouseWheel != 0) away_ = std::clamp(away_ * std::pow(.88f, io.MouseWheel), 1.2f, 16.f);
        clip_scene(w, h);
    } else {
        if (ImGui::IsItemClicked() && !cloth_motion_.shown()) hold_mouse(true);   // while the cloth is painted the mouse stays free
        if (held_) { wheel_ += io.MouseWheel; ImGui::SetMouseCursor(ImGuiMouseCursor_None); }
        game_scene(w, h);
    }
    auto* draw = GetWindowDrawList();
    draw->AddImage(texture_of_frame(picture_), lo, hi);
    draw->PushClipRect(lo, hi, true);
    overlay(eye_, lo, hi);
    const auto say = [&](const std::string& text, float y, ImU32 colour) {
        const float wrap = (hi.x - lo.x) * .8f;
        const auto wide = ImGui::CalcTextSize(text.c_str(), nullptr, false, wrap);
        const ImVec2 to{(lo.x + hi.x - wide.x) / 2, y};
        draw->AddRectFilled({to.x - px(12), to.y - px(8)}, {to.x + wide.x + px(12), to.y + wide.y + px(8)}, IM_COL32(20, 20, 22, 215), px(5));
        draw->AddText(nullptr, 0, to, colour, text.c_str(), nullptr, wrap);
    };
    if (!refused_.empty()) say(refused_, lo.y + px(20), kWarn);
    else if (!mounts_wrong_.empty() && mode_ == Mode::Game && game_->ground() == kRiding) say(mounts_wrong_, lo.y + px(56), kWarn);
    else if (!arms_wrong_.empty()) say(arms_wrong_, lo.y + px(56), kWarn);
    else if (!plays_wrong_.empty()) say(plays_wrong_, lo.y + px(56), kWarn);
    else if (!outfits_wrong_.empty()) say(outfits_wrong_, lo.y + px(56), kWarn);
    if (mode_ == Mode::Game) {
        if (refused_.empty() && !game_->error().empty()) say(game_->error(), lo.y + px(20), kWarn);
        if (const auto keys = game_->help(); game_->ground() == kRiding && !keys.empty()) {   // a ride has more keys than one guesses: they stay on the picture
            const auto wide = ImGui::CalcTextSize(keys.c_str());
            draw->AddRectFilled({lo.x + px(12), lo.y + px(12)}, {lo.x + px(32) + wide.x, lo.y + px(28) + wide.y}, IM_COL32(20, 20, 22, 190), px(5));
            draw->AddText({lo.x + px(22), lo.y + px(20)}, kText, keys.c_str());
        }
        if (!held_ && window_) say("Click to play.  Esc gives the mouse back.", hi.y - px(52), kText);
    }
    draw->PopClipRect();
    if (tiles) tiles(lo, {hi.x - lo.x, hi.y - lo.y});
    ImGui::End();
    if (strip) bottom({at.x, hi.y}, size.x, bar);
}

void MovesRoom::toolbar(ImVec2 at, float width, float height) {
    const BarStyle style;
    column("moves toolbar", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::SetCursorPosY(std::floor((height - ImGui::GetFrameHeight()) / 2));
    GetWindowDrawList()->AddLine({at.x, at.y + height - 1}, {at.x + width, at.y + height - 1}, kLine);
    static const char* const modes[] = {"clip", "game", "riding"};
    const int mode = mode_ == Mode::Game && ready() && game_->ground() == kRiding ? 2 : static_cast<int>(mode_);
    const auto grounds = ready() ? game_->grounds() : std::vector<std::string>{};
    const bool rides = std::ranges::count(grounds, kRiding) > 0;
    if (const int to = segments("mode", modes, rides ? 3 : 2, mode); to >= 0) {
        mode_ = to ? Mode::Game : Mode::Clip;
        if (mode_ == Mode::Clip) hold_mouse(false);
        else if (ready() && to != mode && (to == 2) != (game_->ground() == kRiding)) {
            if (to == 2) game_ground_ = game_->ground();
            game_->set_ground(to == 2 ? kRiding : std::ranges::count(grounds, game_ground_) ? game_ground_ : "world");
        }
    }
    ImGui::SameLine(0, px(18));
    if (mode_ == Mode::Clip) {
        static const char* const ways[] = {"in place", "root motion"};
        if (const int to = segments("ways", ways, 2, on_its_way_); to >= 0) { on_its_way_ = to == 1; at_ = legs_at_ = 0; }
        ImGui::SameLine(0, px(18));
        static constexpr Choice sides[] = {{Icon::Front, "front"}, {Icon::Quarter, "three quarters"}, {Icon::Side, "side"}, {Icon::Back, "back"}, {Icon::Above, "above"}};
        if (const int side = icon_segments("side", sides, 5, -1); side >= 0) {
            yaw_ = std::array{0.f, .7f, kRound / 4, kRound / 2, 0.f}[side];
            pitch_ = side == 4 ? 1.45f : .12f;
        }
        ImGui::SameLine(0, px(18));
        if (on_its_way_) { if (icon_switch({Icon::Follow, "follow", "The camera goes with the body."}, follow_)) follow_ = !follow_; ImGui::SameLine(0, px(3)); if (icon_switch({Icon::Way, "way", "Draws the line on the ground that the body walks along."}, way_)) way_ = !way_; ImGui::SameLine(0, px(3)); }
    }
    if (icon_switch({Icon::Feet, "feet", "Marks each foot while it carries the body."}, feet_)) feet_ = !feet_;
    ImGui::SameLine(0, px(3));
    if (icon_switch({Icon::Skeleton, "skeleton"}, bones_)) bones_ = !bones_;
    ImGui::End();
}

void MovesRoom::bottom(ImVec2 at, float width, float height) {
    const BarStyle style;
    column("moves bottom", at, {width, height}, ImGuiWindowFlags_NoScrollWithMouse);
    GetWindowDrawList()->AddLine(at, {at.x + width, at.y}, kLine);
    ImGui::SetCursorPosY(std::ceil((height - ImGui::GetFrameHeight()) / 2));
    const auto& clip = library_->moves.clips[clip_];
    if (icon_button(playing_ ? Choice{Icon::Pause, "pause", "The space bar."} : Choice{Icon::Play, "play", "The space bar."}) || (ImGui::IsKeyPressed(ImGuiKey_Space, false) && !ImGui::GetIO().WantTextInput)) playing_ = !playing_;
    ImGui::SameLine();
    static const char* const speeds[] = {"25%", "50%", "100%"};
    static constexpr float values[] = {.25f, .5f, 1};
    if (const int s = segments("speed", speeds, 3, speed_ == .25f ? 0 : speed_ == .5f ? 1 : 2); s >= 0) speed_ = values[s];
    ImGui::SameLine();
    float seconds = (clip.loop ? std::fmod(at_, static_cast<float>(clip.frames)) : at_) / kMotionRate;
    char shown[48];
    std::snprintf(shown, sizeof shown, "%.2f / %.2f s", seconds, clip.seconds());
    ImGui::SetNextItemWidth(-px(4));
    if (ImGui::SliderFloat("##time", &seconds, 0, clip.seconds(), shown)) { at_ = std::min(seconds * kMotionRate, clip.frames - 1.f); playing_ = false; }
    ImGui::End();
}

// ---- the right column

void MovesRoom::line(const char* name, const std::string& value) {
    ImGui::TextDisabled("%s", name);
    ImGui::SameLine(px(130));
    ImGui::TextWrapped("%s", value.c_str());
}

void MovesRoom::track(const ClipInfo& clip, ImVec2 size) {   // the feet that carry and the speed of the root, over the clip
    const auto lo = ImGui::GetCursorScreenPos();
    auto* draw = GetWindowDrawList();
    const auto& m = library_->moves;
    const float row = px(11);
    for (int k = 0; k < 2; ++k) {
        const float y = lo.y + k * (row + px(4));
        draw->AddRectFilled({lo.x, y}, {lo.x + size.x, y + row}, kRaised, px(2));
        for (int f = 0, from = -1; f <= clip.frames; ++f) {
            const bool on = f < clip.frames && m.carries(clip.first + f, k);
            if (on && from < 0) from = f;
            if (!on && from >= 0) { draw->AddRectFilled({lo.x + size.x * from / clip.frames, y}, {lo.x + size.x * f / clip.frames, y + row}, k ? kRight : kLeft, px(2)); from = -1; }
        }
    }
    const float top = lo.y + 2 * (row + px(4)) + px(4), tall = size.y - (top - lo.y);
    draw->AddRectFilled({lo.x, top}, {lo.x + size.x, top + tall}, kRaised, px(2));
    std::vector<float> speed;
    float most = 1;
    for (int f = 0; f + 1 < clip.frames; f += 2) {
        const Root a = m.root(clip.first + std::max(0, f - 2)), b = m.root(clip.first + std::min(clip.frames - 1, f + 2));
        speed.push_back(std::hypot(b.x - a.x, b.z - a.z) * kMotionRate / (std::min(clip.frames - 1, f + 2) - std::max(0, f - 2)));
        most = std::max(most, speed.back() * 1.15f);
    }
    std::vector<ImVec2> points;
    for (std::size_t i = 0; i < speed.size(); ++i) points.push_back({lo.x + size.x * i / std::max<std::size_t>(1, speed.size() - 1), top + tall * (1 - speed[i] / most)});
    draw->AddPolyline(points.data(), static_cast<int>(points.size()), kAccent, px(1.5f));
    const float now = lo.x + size.x * (clip.loop ? std::fmod(at_, static_cast<float>(clip.frames)) : at_) / clip.frames;
    draw->AddLine({now, lo.y - px(2)}, {now, lo.y + size.y}, kText, px(1));
    ImGui::Dummy(size);
}

void MovesRoom::clip_data() {
    const auto& c = library_->moves.clips[clip_];
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextWrapped("%s", c.title.c_str());
    ImGui::PopFont();
    std::string path;
    for (const auto& p : c.path) path += (path.empty() ? "" : " / ") + p;
    ImGui::TextDisabled("%s", path.c_str());
    ImGui::Spacing();
    line("Name", c.id);
    line("Length", text_of("%.2f s", c.seconds()) + text_of(", %.0f frames at 60", c.frames));
    line("Kind", c.loop ? "loop" : "once");
    if (c.way > .05f) { line("Speed", text_of("%.2f m/s", c.speed)); line("Way", text_of(c.loop ? "%.2f m a round" : "%.2f m", c.way)); }
    if (std::abs(c.turn) >= 1) line("Turn", text_of("%.0f degrees", std::abs(c.turn)) + (c.turn > 0 ? " to the left" : " to the right"));
    line("Feet slide", text_of("%.1f cm/s while they carry", c.slip));
    if (!c.weapons.empty()) {
        std::string made;
        for (const auto& w : c.weapons) made += (made.empty() ? "" : ", ") + (w == "none" ? std::string("bare hands") : w);
        line("Made for", made);
    }
    if (const auto* led = legs()) line("Legs", led->title);
    for (const bool other : {false, true})
        if (const auto* a = arm(other)) line(other ? "Off hand" : "Weapon", a->name + text_of(", %.2f m", a->length) + text_of(", %.1f kg", a->weight) + (a->pace.empty() ? "" : ", " + a->pace));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextColored(ImColor(kLeft), "left foot");
    ImGui::SameLine();
    ImGui::TextColored(ImColor(kRight), "right foot");
    ImGui::SameLine();
    ImGui::TextColored(ImColor(kAccent), "speed");
    track(c, {ImGui::GetContentRegionAvail().x, px(96)});
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    line("Skeleton", "Unreal Mannequin, names and axes; 87 bones");
    line("Taken from", c.take);
    if (const auto credit = library_->moves.credit.find(c.source); credit != library_->moves.credit.end()) line("Source", credit->second);
}

void MovesRoom::game_data() {
    auto& g = *game_;
    ImGui::PushFont(bold(), ImGui::GetStyle().FontSizeBase * 1.2f);
    ImGui::TextUnformatted("Controller");
    ImGui::PopFont();
    ImGui::TextDisabled("Races/Animations/Play/player.lua");
    if (ImGui::Button("open the script")) open_text(folder_ / "Play/player.lua");
    ImGui::SameLine();
    if (ImGui::Button("start again")) g.restart();
    if (const auto grounds = g.grounds(); grounds.size() > 1) {
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##ground", ("ground: " + g.ground()).c_str())) {
            for (const auto& name : grounds) if (ImGui::Selectable(name.c_str(), name == g.ground())) g.set_ground(name);
            ImGui::EndCombo();
        }
    }
    ImGui::Spacing();
    const bool changed = g.changed();
    ImGui::BeginDisabled(!changed);
    if (ImGui::Button("keep these values")) g.keep();
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("as in the script")) g.back_to_usual();
    ImGui::Spacing();
    std::string group;
    bool open = false;
    for (auto& t : g.tunables()) {
        if (t.group != group) {
            group = t.group;
            ImGui::PushFont(bold(), 0);
            open = ImGui::CollapsingHeader(group.c_str(), group == "Movement" || group == "Speed" || group == "Answer" ? ImGuiTreeNodeFlags_DefaultOpen : 0);
            ImGui::PopFont();
        }
        if (!open) continue;
        ImGui::PushID(t.name.c_str());
        const bool other = t.value != t.usual;
        if (t.kind == Tunable::Kind::Switch) {
            bool on = t.value != 0;
            if (ImGui::Checkbox(t.title.c_str(), &on)) t.value = on;
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, other ? kAccent : kDim);
            ImGui::TextUnformatted(t.title.c_str());
            ImGui::PopStyleColor();
            ImGui::SetNextItemWidth(-1);
            if (t.kind == Tunable::Kind::Choice) {
                if (ImGui::BeginCombo("##value", t.choices[static_cast<std::size_t>(t.value)].c_str())) {
                    for (std::size_t i = 0; i < t.choices.size(); ++i) if (ImGui::Selectable(t.choices[i].c_str(), i == static_cast<std::size_t>(t.value))) t.value = static_cast<double>(i);
                    ImGui::EndCombo();
                }
            } else {
                float v = static_cast<float>(t.value);
                if (ImGui::SliderFloat("##value", &v, static_cast<float>(t.least), static_cast<float>(t.most), "%.2f")) t.value = v;
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) t.value = t.usual;
            }
        }
        ImGui::PopID();
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    for (const auto& [name, value] : g.facts()) line(name.c_str(), value);
    line("script", text_of("%.2f ms a picture", g.lua_ms()));
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    ImGui::TextDisabled("%s", g.help().c_str());
}

void MovesRoom::data(ImVec2 at, ImVec2 size, const std::function<void()>& hues) {
    column("moves data", at, size);
    GetWindowDrawList()->AddLine(at, {at.x, at.y + size.y}, kLine);
    if (ready() && hand_tiles) hand_tiles();
    if (ready() && mode_ == Mode::Game && hues && game_->figures().contains(kMount)) hues();
    if (ready()) mode_ == Mode::Clip ? clip_data() : game_data();
    if (ready() && dressed_) cloth_motion_.panel();
    ImGui::End();
}

// ---- without a window

Picture MovesRoom::film(const std::string& keys, int count, int width, int height, std::string& report, const FilmWish& wish) {
    if (!ready()) throw std::runtime_error(status_);
    show_game();
    game_->set_held(held());
    watch_mounts();
    for (const auto& name : std::set<std::string>(game_->asked()))
        if (!game_->figures().contains(name) && std::filesystem::exists(folder_ / "Play" / (file_of(name) + ".glb"))) {
            auto got = load_figure(folder_ / "Play" / (file_of(name) + ".glb"));
            got.model->name = name;
            take_figure(got);
            if (name == kMount && mount()) lay_coat(true);
        }
    if (!game_->error().empty()) throw std::runtime_error(game_->error());
    struct Part { Input input; float seconds, mouse; };
    std::vector<Part> parts;
    float all = 0;
    std::istringstream in(keys);
    for (std::string text; std::getline(in, text, ',');) {
        std::istringstream one(text);
        Part p{};
        std::string names;
        if (!(one >> names >> p.seconds) || p.seconds <= 0) throw std::runtime_error("--keys: \"w 1.5, w+d 1, - 2\" with a third number for the mouse, in degrees a second");
        one >> p.mouse;
        std::istringstream each(names);
        for (std::string k; std::getline(each, k, '+');) if (k != "-") std::ranges::replace(k, '_', ' '), p.input.down.insert(k);   // mouse_left
        all += p.seconds;
        parts.push_back(std::move(p));
    }
    const int total = std::max(1, static_cast<int>(all * kMotionRate)), after = std::clamp(static_cast<int>(wish.after * kMotionRate), 0, total - 1);
    std::optional<GameTrace> trace;
    if (!wish.trace.empty()) {
        std::vector<const Arm*> pieces;
        for (const bool other : {false, true}) if (const auto* a = arm(other)) pieces.push_back(a);
        trace.emplace(wish.trace, *library_, body_shown_, std::move(pieces));
    }
    Picture sheet;
    sheet.width = width * count;
    sheet.height = height;
    sheet.rgba.resize(std::size_t(sheet.width) * height * 4);
    const auto& s = library_->skeleton;
    std::vector<Vec3> before, speed;
    double slide = 0, worst_slide = 0, jerk = 0, apart = 0, slow = 0, whole = 0;
    int carried = 0, hard = 0, skims = 0, changes = 0, tick = 0, taken = 0, last = -1;
    std::string worst_at, slid_at, list, cloth;
    std::vector<Quat> hung, hung_before;                    // the bones of the cloth against what carries it
    std::vector<float> swung;                               // and how fast each turned in the last tick, degrees a second
    for (const auto& p : parts) {
        Input input = p.input;
        double turned = 0, most_turned = 0, flutter = 0, most_flutter = 0, deep = 0;
        int turns_counted = 0, flutters = 0, deep_ticks = 0;
        float turned_at = 0, deep_at = 0;
        int most_bone = 0, leaps = 0;
        std::vector<int> leaps_in;
        std::string deep_in;
        for (int i = 0; i < static_cast<int>(p.seconds * kMotionRate); ++i, ++tick) {
            input.turn_x = p.mouse / 57.29578f / kMotionRate / .0022f;
            game_->tick(input, 1 / kMotionRate);
            since_ += 1 / kMotionRate;
            play_effects(1 / kMotionRate);
            if (!game_->error().empty()) throw std::runtime_error(game_->error());
            if (trace) trace->tick(*game_, tick / kMotionRate);
            if (armoured()) places_ = game_->places(), turns_ = game_->turns(), wear({});   // cloth goes all of the way, not only from picture to picture
            if (armoured()) {   // the cloth that is worn: how fast its bones turn against what carries them, how that changes from tick to tick, how deep an arm stands in it
                const auto& o = dressed_->outfit();
                hung.clear();
                std::vector<std::size_t> sheet_of;
                leaps_in.resize(o.flaps.size());
                for (const auto& flap : o.flaps) for (const auto& c : flap.columns) for (const int b : c.bones) sheet_of.push_back(static_cast<std::size_t>(&flap - o.flaps.data())), hung.push_back(back(dressed_->worn(flap.parent).turn) * dressed_->worn(b).turn);
                if (hung_before.size() == hung.size()) {
                    std::vector<float> now_swung(hung.size());
                    for (std::size_t b = 0; b < hung.size(); ++b) {
                        const auto& q = hung[b];
                        const auto& r = hung_before[b];
                        const float v = 2 * std::acos(std::min(1.f, std::abs(q.x * r.x + q.y * r.y + q.z * r.z + q.w * r.w))) * 57.29578f * kMotionRate;
                        now_swung[b] = v, turned += v, ++turns_counted;
                        if (v > most_turned) most_turned = v, turned_at = tick / kMotionRate, most_bone = static_cast<int>(b);
                        if (v > 30 * kMotionRate) ++leaps, ++leaps_in[sheet_of[b]];
                        if (swung.size() == hung.size()) { const double d = std::abs(v - swung[b]); flutter += d, ++flutters, most_flutter = std::max(most_flutter, d); }
                    }
                    swung = std::move(now_swung);
                }
                hung_before = hung;
                const auto& j = game_->places();
                double in = 0;
                for (const char* side : {"_l", "_r"}) {
                    const Vec3 limb[3] = {j[s.bone(std::string("upperarm") + side)], j[s.bone(std::string("lowerarm") + side)], j[s.bone(std::string("hand") + side)]};
                    for (std::size_t f = 0; f < o.flaps.size(); ++f) for (const auto& at : dressed_->cloth(f)) for (int k = 0; k < 2; ++k) {
                        const Vec3 d = limb[k + 1] - limb[k];
                        const float along = std::clamp(dot(at - limb[k], d) / std::max(1e-6f, dot(d, d)), k ? 0.f : .35f, k ? 1.15f : 1.f);   // a little past the wrist: the hand; not the shoulder, where the cloth is sewn on
                        const double within = (k ? .045 : .05) - length(at - limb[k] - d * along);
                        if (within > in) in = within;
                        if (within > deep) deep = within, deep_at = tick / kMotionRate, deep_in = std::string(k ? "forearm" : "upper arm") + side;
                    }
                }
                deep_ticks += in > .005;
            }
            slow = std::max(slow, game_->lua_ms());
            whole += game_->lua_ms();
            const auto& now = game_->places();
            const int frame = game_->animator().frame();
            const bool jumped = last >= 0 && (frame < last || frame > last + 4);
            changes += jumped;
            last = frame;
            if (!before.empty()) {
                for (int k = 0; k < 2; ++k) {
                    const int ball = s.bone(k ? "ball_r" : "ball_l");
                    if (now[ball].y - game_->at().y > s.rest_place[ball].y + .015f) continue;   // what is seen on the ground, whatever the clip says
                    const double v = std::hypot(now[ball].x - before[ball].x, now[ball].z - before[ball].z) * kMotionRate * 100;
                    if (v > 250) { ++skims; continue; }   // it swings through, close to the ground
                    slide += v; ++carried;
                    if (v > worst_slide) { worst_slide = v; slid_at = text_of(k ? "right at %.2f s" : "left at %.2f s", tick / kMotionRate) + (game_->animator().carries(k) ? ", carries" : ", free") + (game_->feet().holds(k) ? ", held" : ""); }
                }
                std::vector<Vec3> v(now.size());
                for (std::size_t b = 0; b < now.size(); ++b) v[b] = (now[b] - before[b]) * kMotionRate;
                if (!speed.empty()) {
                    double most = 0;
                    for (const int b : s.moving) {
                        const double a = length(v[b] - speed[b]) * kMotionRate;
                        most = std::max(most, a);
                        if (a > jerk) { jerk = a; worst_at = s.names[b] + text_of(" at %.2f s", tick / kMotionRate); }
                    }
                    hard += most > 300;
                }
                speed = std::move(v);
            }
            before = now;
            for (const auto& [name, value] : game_->facts()) if (name.starts_with("body from")) apart = std::max(apart, std::stod(value));
            if (jumped) list += text_of("%.2f s ", tick / kMotionRate) + library_->moves.spans[std::max(0, library_->moves.span_of(frame))].take + "; ";
            if (taken < count && tick >= after + (taken + 1) * (total - after) / count - 1) {
                game_scene(width, height, wish.eye ? &*wish.eye : nullptr);
                const auto one = renderer_->read_back(arena_->drawn());
                for (int y = 0; y < height; ++y) std::copy_n(one.rgba.begin() + std::ptrdiff_t(y) * width * 4, width * 4, sheet.rgba.begin() + (std::ptrdiff_t(y) * sheet.width + std::ptrdiff_t(taken) * width) * 4);
                ++taken;
            }
        }
        if (turns_counted) {
            char line[480];
            std::snprintf(line, sizeof line, "\ncloth, %.1f s: its bones turn %.1f degrees a second, at most %.0f at %.2f s; that changes by %.2f a tick, at most %.0f; an arm stands in it %.0f mm at most (%s at %.2f s), %d ticks over 5 mm; bone %d of the cloth turned most, %d times a bone leapt over 30 degrees in a tick",
                          p.seconds, turned / turns_counted, most_turned, turned_at, flutters ? flutter / flutters : 0., most_flutter, deep * 1000, deep_in.c_str(), deep_at, deep_ticks, most_bone, leaps);
            cloth += line;
            cloth += ", sheet by sheet";
            for (const int n : leaps_in) cloth += " " + std::to_string(n);
        }
    }
    char text[640];
    std::snprintf(text, sizeof text, "%.1f s, %d changes of clip; feet on the ground slide %.1f cm/s, at most %.0f, %s; %d ticks a foot skims; %d jolts over 300 m/s2, hardest %.0f, %s; body from controller at most %.0f cm; a tick %.2f ms, at most %.2f; ends at %.2f %.2f %.2f\n",
                  tick / kMotionRate, changes, carried ? slide / carried : 0., worst_slide, slid_at.c_str(), skims, hard, jerk, worst_at.c_str(), apart, whole / std::max(1, tick), slow, game_->at().x, game_->at().y, game_->at().z);
    report = text + list + cloth;
    return sheet;
}

}  // namespace catalog
