#include "app.hpp"
#include "command_pipe.hpp"
#include "agent/panel.h"
#include "recorder.hpp"
#include "vfx.hpp"
#include "fall.hpp"
#include "hidden_run.hpp"
#include "follow.hpp"
#include "ui_draw.hpp"
#include "ui_parts.hpp"

#include <imgui_internal.h>
#ifdef _WIN32
#include <imgui_impl_win32.h>
#include <dwmapi.h>
#include <shellapi.h>
#endif

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>
#include <stdexcept>

#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
#endif

namespace catalog {

constexpr double kFresh = 8;         // seconds a step that was just passed is pointed out
constexpr double kRoom = 4;          // milliseconds: what small pictures that were read may take of one picture of the interface
namespace {

std::filesystem::file_time_type stamp(const std::filesystem::path& file) {
    std::error_code none;
    const auto time = std::filesystem::last_write_time(file, none);
    return none ? std::filesystem::file_time_type{} : time;
}

constexpr const char *kTabs[] = {"model", "process", "screenshots", "render"};

}  // namespace

App::App(std::filesystem::path root, HWND window, float scale)
    : root_(std::move(root)), cache_(root_ / "Pipeline/panel/cache"), window_(window), scale_(scale),
      wake_event_(CreateEventW(nullptr, FALSE, FALSE, nullptr)) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.ConfigInputTextCursorBlink = false;   // a blinking caret would keep the program drawing
    if (const auto fonts = system_fonts(); !fonts.plain.empty()) {
        io.Fonts->AddFontFromFileTTF(fonts.plain.string().c_str());
        if (!fonts.strong.empty()) io.Fonts->AddFontFromFileTTF(fonts.strong.string().c_str());
    }
    set_scale(scale);
    if (window_) open_window();
    ui_draw_ = std::make_unique<UiDraw>(*renderer_.device());
    loads_ = std::make_unique<Worker>(wake_event_, "loads");
    pictures_ = std::make_unique<Worker>(wake_event_, "pictures");
    notes_ = std::make_unique<Worker>(wake_event_, "notes");
    packages_ = std::make_unique<PackageDesk>(root_, wake_event_);
    if (!window_) sounds_.without_device();
}

App::~App() {
    agent_.reset();
    packages_.reset();
    ++load_;
    ++source_load_;
    ++level_load_;
    ++own_load_;
    ++shots_load_;
    ++set_load_;
    loads_.reset();
    pictures_.reset();
    notes_.reset();
    ui_draw_.reset();
    if (window_) close_window();
    ImGui::DestroyContext();
    CloseHandle(wake_event_);
}

void App::set_scale(float scale) {
    scale_ = scale;
    auto& style = ImGui::GetStyle();
    style = ImGuiStyle();
    const auto color = [&](ImGuiCol at, unsigned rgb, float alpha = 1) {
        style.Colors[at] = ImVec4((rgb >> 16 & 255) / 255.f, (rgb >> 8 & 255) / 255.f, (rgb & 255) / 255.f, alpha);
    };
    // colours and roundings of the editor of UzEngine (editor/src/ui/theme.cpp); the size of the text and the space round it are the catalogue's own
    color(ImGuiCol_Text, 0xe5e5e5); color(ImGuiCol_TextDisabled, 0x999999);
    color(ImGuiCol_WindowBg, 0x191a1b); color(ImGuiCol_ChildBg, 0, 0); color(ImGuiCol_PopupBg, 0x202122);
    color(ImGuiCol_Border, 0x323334); color(ImGuiCol_Separator, 0x323334);
    color(ImGuiCol_FrameBg, 0x121314); color(ImGuiCol_FrameBgHovered, 0x1c1c1c); color(ImGuiCol_FrameBgActive, 0x121212);
    color(ImGuiCol_Button, 0x252627); color(ImGuiCol_ButtonHovered, 0x343537); color(ImGuiCol_ButtonActive, 0x464646);
    color(ImGuiCol_Header, 0x343537); color(ImGuiCol_HeaderHovered, 0x2b2c2e); color(ImGuiCol_HeaderActive, 0x343537);
    color(ImGuiCol_CheckMark, 0xeeeeee); color(ImGuiCol_CheckboxSelectedBg, 0x4a4a4a); color(ImGuiCol_SliderGrab, 0xc8c8c8); color(ImGuiCol_SliderGrabActive, 0xeeeeee);
    color(ImGuiCol_TextSelectedBg, 0x89b9ef, .35f); color(ImGuiCol_NavCursor, 0x89b9ef);
    color(ImGuiCol_ScrollbarBg, 0, 0); color(ImGuiCol_ScrollbarGrab, 0x4a4a4a); color(ImGuiCol_ScrollbarGrabHovered, 0x626262); color(ImGuiCol_ScrollbarGrabActive, 0x767676);
    style.WindowPadding = {8, 8}; style.FramePadding = {7, 4}; style.ItemSpacing = {6, 5};
    style.FrameRounding = 5; style.PopupRounding = 8; style.ScrollbarSize = 8; style.ScrollbarRounding = 5; style.GrabRounding = 4; style.GrabMinSize = 10;
    style.WindowBorderSize = 0; style.FrameBorderSize = 0; style.ChildBorderSize = 0; style.PopupBorderSize = 1;
    style.FontSizeBase = 17;
    style.ScaleAllSizes(scale);
    style.FontScaleDpi = scale;
    wake();
}

// ---- what is open

void App::hand_over(bool beside, std::function<Worker::Apply()> job) {
    if (beside) notes_->post(std::move(job));
    else if (const auto apply = job()) apply();
}

// The list has a megabyte, and each picture on the card has a file that may be another one now: read on the drawing thread, that held up the signs.
void App::read_index(bool beside) {
    std::vector<std::pair<std::string, std::filesystem::file_time_type>> drawn;
    for (const auto* pictures : {&tiles_, &shots_})
        for (const auto& [file, t] : *pictures) if (!t.loading) drawn.emplace_back(file, t.time);
    ++reading_;
    hand_over(beside, [this, beside, drawn = std::move(drawn)]() -> Worker::Apply {
        std::shared_ptr<const Library> read;
        std::vector<Change> changes;
        std::vector<std::string> old;
        std::string why;
        bool same = false;   // it was written again and says what it said: a job that writes files for hours brings that about three times a minute
        try {
            const std::lock_guard hold(last_read_lock_);
            auto said = list_text(index_file.empty() ? cache_ / "catalog.json" : root_ / index_file);
            same = said == last_said_;
            if (!same) {
                read = std::make_shared<Library>(library_of(said));
                changes = changes_between(*last_read_, *read, static_cast<double>(std::time(nullptr)));
                last_read_ = read;
                last_said_ = std::move(said);
            }
        } catch (const std::exception& e) { why = e.what(); }
        for (const auto& [file, time] : drawn) if (stamp(file) != time) old.push_back(file);
        return [this, beside, same, read, changes = std::move(changes), old = std::move(old), why] {
            const Tempo::In part(tempo_, Tempo::List);
            --reading_;
            fall::note(same ? "the list was read again: the same" : read ? "a new list: %zu entries" : "the list could not be read", read ? read->entries.size() : 0);
            if (same) {   // but a file that it names may be another one
                for (const auto& file : old) read_again(file);
                bring();
                renew_set();
                if (!aside_.on && entry_id_ == kTryOn && try_state() != try_state_) dress(true);
                build_after_ = 0;
                if (!old.empty()) wake();
                return;
            }
            if (read) {
                library_ = read;
                look_for_work(beside);
                take_list(changes, old);
                build_after_ = 0;   // it says what waits for its turn
                pictures_due_ = true;
                if (beside && entry_id_.empty()) open("");
            } else if (library_->entries.empty()) status_ = why;
            wake();
        };
    });
}

void App::read_again(const std::string& file) {
    for (auto* pictures : {&tiles_, &shots_}) if (const auto at = pictures->find(file); at != pictures->end()) at->second.old = true;
}

// Of the previews, whose names are those of their contents; else the model is a file of somebody's folder that may change.
static bool made_here(const Listed& model) { return model.glb.starts_with("Pipeline/panel/cache/"); }

void App::take_list(const std::vector<Change>& changes, const std::vector<std::string>& old) {
    for (const auto& c : changes) changes_.push_front(c);
    if (changes_.size() > 12) changes_.resize(12);
    for (const auto& file : old) read_again(file);
    if (entry_id_.empty()) return;
    if (entry_id_ == kAdjust) return;   // look_at_fit() sees to it
    if (entry_id_ == kTryOn) {
        if (!aside_.on && try_state() != try_state_) dress(true);
        return;
    }
    const auto now = find(*library_, piece_.empty() ? entry_id_ : entry_id_ + '/' + piece_);
    if (!now.model) return;
    const auto& file = now.model->glb.empty() ? now.model->picture : now.model->glb;
    const bool picture = now.model->glb.empty();
    if (aside_.on) {   // read when the card is there again
        follow(*now.entry, *now.model);
    } else if (own_piece_ >= 0 && !opening_ && !picture) {   // a piece alone stays: the newer scene is read when it is left
        follow(*now.entry, *now.model);
        shown_file_ = file;
        shown_time_ = now.model->time;
    } else if (file != shown_file_ || ((picture || !made_here(*now.model)) && now.model->time != shown_time_)) {   // a file of somebody's folder is written again under the same name
        show(*now.entry, *now.model, true);
    } else {
        follow(*now.entry, *now.model);
    }
    if (!opening_ && !aside_.on) carry();   // it may have got an effect, or another one
    bring();
    renew_set();
}

const std::vector<const Entry*>& App::arranged(const std::string& area) {
    if (arranged_of_ != library_ || arranged_filter_ != filter_ || arranged_slot_ != slot_ || arranged_order_ != order_) {
        arranged_.clear();
        arranged_of_ = library_;
        arranged_filter_ = filter_;
        arranged_slot_ = slot_;
        arranged_order_ = order_;
    }
    const auto [at, fresh] = arranged_.try_emplace(area);
    if (fresh) at->second = arrange(*library_, filter_, order_, area, area == kAreas[4] ? slot_ : std::string());
    return at->second;
}

void App::open(const std::string& wanted) {
    if (wanted.ends_with(".glb")) {   // any GLB, for the checks: older previews are not in the list
        Entry entry;
        entry.id = "file";
        entry.name = wide(wanted).stem().string();
        entry.area = area_;
        Listed model;
        model.glb = wanted;
        model.painted = true;
        show(entry, model, false);
        return;
    }
    if (wanted.starts_with(kTryOn)) {
        if (wanted.size() > std::string(kTryOn).size()) outfit_.body = wanted.ends_with("Female") ? "Female" : "Male";
        show_try(true);
        return;
    }
    const auto found = find(*library_, wanted);
    if (found.model) area_ = found.entry->area;
    if (found.model && area_ == kAreas[4]) try_on_ = adjust_ = false;
    if (found.model && !wanted.empty()) fold(area_ + '/' + found.entry->group, false);   // what was asked for can be seen in the list
    if (found.model && own_piece_ >= 0 && !opening_ && found.entry->id == entry_id_ && found.model->piece == piece_) return;   // it is open, one of its pieces alone
    // a variant is the same body in other colours: the camera, the clip and the moment stay, to compare them
    if (found.model) show(*found.entry, *found.model, found.entry->id == entry_id_ && same_mesh(found.model->piece, piece_));
    else if (!wanted.empty()) throw std::runtime_error("no model called " + wanted + " in the list");
}

void App::show_area(const std::string& area) {
    if (area == area_) return;
    fall::note("goes to %s", area.c_str());
    area_ = area;
    if (moves_) moves_->leave();
    wake();
    if (in_area() && !entry_id_.empty()) return;   // back from a tab that is empty
    if (in_try()) {
        dress(false);
        return;
    }
    if (in_adjust()) return show_fitted(false);
    auto found = last_.contains(area) ? find(*library_, last_[area]) : Found{};
    for (const auto& words : {filter_, std::string()}) {
        if (found.model) break;
        if (const auto all = arrange(*library_, words, order_, area); !all.empty()) found = {all.front(), &all.front()->models.front()};
    }
    if (found.model) show(*found.entry, *found.model, false);
}

MovesRoom& App::moves() {
    if (!moves_) moves_ = std::make_unique<MovesRoom>(renderer_, MovesRoom::instead.empty() ? root_ / "Races/Animations" : MovesRoom::instead, window_), moves_->root = root_, moves_->tile_folder = cache_ / "tiles", moves_->ride_with(ride_), moves_->dressed = [this] { hue_mount(); }, moves_->tiles = [this](ImVec2 at, ImVec2 size) { ride_tiles(at, size); }, moves_->hand_tiles = [this] { hand_tiles(); };
    moves_->set_scale(scale_);
    moves_->effects_on = carried_.on;
    moves_->load(*loads_);
    return *moves_;
}

void App::show_moves(bool on) {
    fall::note(on ? "the animations of the players" : "the players");
    moves_on_ = on;
    if (aside_.on) use_now();
    if (on) moves();
    else if (moves_) moves_->leave();
    wake();
}

void App::fold(const std::string& group, bool closed) {
    if (closed ? !folded_.insert(group).second : !folded_.erase(group)) return;
    keep();
    wake();
}

void App::show_sides(bool list, bool panel) {
    if (list == sides_.list && panel == sides_.panel) return;
    sides_.list = list;
    sides_.panel = panel;
    listed_ = -1;   // nothing is pointed at in a list that is not there
    keep();
    wake();
}

void App::keep() const {
    if (kept_.empty()) return;
    const auto& ride = moves_ ? moves_->ride() : ride_;
    nlohmann::json all{{"folded", folded_}, {"list", sides_.list}, {"panel", sides_.panel}, {"below", sides_.below}, {"list wide", sides_.list_wide}, {"panel wide", sides_.panel_wide}, {"below high", sides_.below_high}, {"work", side_ == Beside::Work}, {"to see", side_ == Beside::ToSee}, {"worn", worn_}, {"ride", {{"mount", ride.mount}, {"coat", ride.coat}, {"worn", ride.worn}}}, {"upscale", kUpscales[upscale_].name}, {"volume", sounds_.volume()}, {"follow", work_.on}, {"mode", kModes[static_cast<int>(view_.mode == Mode::Cinematic ? Mode::Cinematic : Mode::Textured)]}};   // the others are for a look in between
    all["hues"] = hues_;
    all["assistant"] = {{"open", agent_open_}, {"wide", agent_wide_}};
    all["hands"] = {{"body", MovesRoom::chosen.body}, {"weapon", MovesRoom::chosen.weapon}, {"offhand", MovesRoom::chosen.offhand}, {"outfit", MovesRoom::chosen.outfit}, {"all", MovesRoom::everything}};
    all["last hues"] = last_hues_;
    all["step aside"] = steps_aside_;
    all["person"] = person_.on;
    all["effects"] = carried_.on;
    all["try"] = {{"on", try_on_}, {"body", outfit_.body}, {"worn", outfit_.worn}};
    if (IsWindowVisible(window_)) {
        const auto [frame, maximised] = stand();
        all["window"] = {{"frame", {frame.left, frame.top, frame.right, frame.bottom}}, {"maximised", maximised}};
        all["open"] = open_id();
    } else {   // it is not on the desk yet: what was kept stays
        std::ifstream in(kept_);
        const auto before = nlohmann::json::parse(in, nullptr, false);
        for (const char* name : {"window", "open"}) if (before.is_object() && before.contains(name)) all[name] = before[name];
    }
    std::ofstream(kept_) << all.dump(1);
}

#ifdef _WIN32   // else: window_linux.cpp
Stand App::stand() const { return stand_of(window_, covers_ ? &framed_ : nullptr); }
#endif

// ---- the live assembly: the part that is being worked on

bool App::live_work() const { return shown_.sketch && renderer_.model() && work::live(*renderer_.model()); }

void App::follow_work(bool on) {
    work_.on = on;
    work_.resume = work_.turn = 0;
    work_.aimed = false;
    work_.way = 1;
    keep();
    aim_work(false);
    wake();
}

static double wall() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

bool App::in_control() const { return control_.on(wall()); }

void App::feel_hand() {
    const auto& io = ImGui::GetIO();
    if (!in_control() || (io.MouseWheel == 0 && std::none_of(std::begin(io.MouseClicked), std::end(io.MouseClicked), [](bool b) { return b; }))) return;
    if (aiming_ || work_.way < 1) touch_work();   // it was still on its way: it does not arrive after the click
    control_.hand();
}

void App::touch_work() {   // the owner's hand wins
    control_.hand();
    if (aimed_) {
        aimed_.reset();
        aiming_ = false;
        work_.way = 1;
    }
    if (!work_.on || !live_work()) return;
    work_.way = 1;
    work_.aimed = false;
    work_.turn = 0;
    work_.resume = GetTickCount64() + work_rest;
}

void App::aim_work(bool fresh, bool next) {   // next: the time of this part is over
    if (fresh || !live_work()) work_ = {.on = work_.on};
    if (!live_work()) return;
    const auto& m = *renderer_.model();
    const auto stops = work::stops(m);
    std::map<std::string, Work::Seen> seen;
    for (const auto& s : stops) {
        const auto before = work_.seen.find(s.name);
        auto now = before == work_.seen.end() ? Work::Seen{.news = !fresh} : before->second;
        if (before != work_.seen.end() && now.mesh != s.mesh) now.news = true;
        now.mesh = s.mesh;
        seen[s.name] = now;
    }
    work_.seen = std::move(seen);
    auto stop = std::find_if(stops.begin(), stops.end(), [&](const work::Stop& s) { return s.name == work_.at; });
    const bool stays = stop != stops.end() && !next;
    if (!stays)   // what is new first, then what was visited longest ago, then what was changed last
        stop = std::min_element(stops.begin(), stops.end(), [&](const work::Stop& a, const work::Stop& b) {
            const auto &x = work_.seen[a.name], &y = work_.seen[b.name];
            return x.news != y.news ? x.news : x.visit != y.visit ? x.visit < y.visit : m.objects[a.parts[0]].time > m.objects[b.parts[0]].time;
        });
    const auto parts = stop == stops.end() ? std::vector<int>{} : stop->parts;
    const std::string name = parts.empty() ? "" : stop->name;
    const bool same = work_.aimed && name == work_.at;
    work_.at = name;
    work_.note = parts.empty() ? "" : m.objects[parts[0]].note;
    work_.number = static_cast<int>(stop - stops.begin()) + 1;
    work_.of = static_cast<int>(stops.size());
    if (!parts.empty() && !stays) work_.seen[name] = {stop->mesh, ++work_.visits, false};
    if (!follows_work()) return;
    if (stops.size() < 2) work_.turn = 0;
    else if (!stays || !work_.turn) work_.turn = GetTickCount64() + work_turn;
    Camera to = view_.camera;
    if (same) to.yaw = work_.to.yaw;
    if (parts.empty()) to.frame(m.box, side_of(m));
    else to = work::framed(m, parts, to, same);
    if (work_.aimed && work::close_to(work_.to, to)) return;   // a new version of the same: the picture stands still
    work_.from = view_.camera;
    work_.to = to;
    work_.aimed = true;
    work_.way = fresh ? 1.f : 0.f;
    if (fresh) view_.camera = to;
    wake();
}

void App::set_volume(float volume) {
    if (volume > 0) louder_ = volume;
    sounds_.set_volume(volume);
    wake();
}

void App::set_upscale(int choice) {
    if (choice == upscale_) return;
    upscale_ = choice;
    keep();
    wake();
}

void App::remember(const std::filesystem::path& file, bool keep) {
    if (keep) kept_ = file;
    std::ifstream in(file);
    try {
        const auto kept = nlohmann::json::parse(in);
        folded_ = kept.value("folded", folded_);
        if (const auto told = kept.value("assistant", nlohmann::json::object()); told.is_object()) {
            agent_wide_ = std::clamp(told.value("wide", agent_wide_), 320.f, 900.f);
            agent_open_ = window_ && !agent_start.hidden && told.value("open", false);
        }
        sides_ = {kept.value("list", sides_.list), kept.value("below", sides_.below), kept.value("panel", sides_.panel), std::clamp(kept.value("list wide", sides_.list_wide), kNarrowest, kWidest),
                  std::clamp(kept.value("panel wide", sides_.panel_wide), kNarrowest, kWidest), std::clamp(kept.value("below high", sides_.below_high), 0.f, kHighest)};
        side_ = kept.value("to see", false) ? Beside::ToSee : kept.value("work", false) ? Beside::Work : Beside::Area;
        worn_ = kept.value("worn", worn_);
        hues_ = kept.value("hues", hues_);
        last_hues_ = kept.value("last hues", last_hues_);
        if (const auto tried = kept.value("try", nlohmann::json::object()); tried.is_object()) {
            try_on_ = tried.value("on", false);
            outfit_ = {tried.value("body", "Male") == "Female" ? "Female" : "Male", tried.value("worn", outfit_.worn)};
        }
        if (const auto ride = kept.value("ride", nlohmann::json::object()); ride.is_object()) ride_ = {ride.value("mount", ""), ride.value("coat", ""), ride.value("worn", ride_.worn)};
        if (const auto held = kept.value("hands", nlohmann::json::object()); held.is_object()) MovesRoom::chosen = {held.value("body", "Male"), held.value("weapon", ""), held.value("offhand", ""), held.value("outfit", "")}, MovesRoom::everything = held.value("all", false);
        set_volume(kept.value("volume", sounds_.volume()));
        work_.on = kept.value("follow", work_.on);
        if (kept.value("mode", kept.value("portrait", false) ? "cinematic" : "") == std::string("cinematic")) view_.mode = Mode::Cinematic;   // "portrait": the switch it was until 2026-12-26
        steps_aside_ = kept.value("step aside", true);
        person_.on = kept.value("person", false);
        carried_.on = kept.value("effects", true);
        const auto name = kept.value("upscale", std::string());
        for (int i = 0; i < static_cast<int>(std::size(kUpscales)); ++i) if (name == kUpscales[i].name) upscale_ = i;
    } catch (const nlohmann::json::exception&) {}   // no file yet: all open
    wake();
}

void App::follow(const Entry& entry, const Listed& model) {
    const bool same = entry_id_ == entry.id && piece_ == model.piece, painted = shown_.painted && !being_painted(shown_), on_current = step_ == current_step(shown_);
    const std::string looking_at = same && step_ >= 0 ? shown_.steps[step_].id : "";
    const bool brother = entry_id_ == entry.id;
    entry_id_ = entry.id;
    finished_ = finished(entry);
    piece_ = model.piece;
    open_area_ = entry.area;
    if (entry.id != kTryOn && entry.id != kAdjust) last_[entry.area] = open_id();
    shown_ = model;
    if (entry.scenery && shown_.steps.empty()) shown_.steps = entry.models.front().steps;   // those of the whole map, from each of its scenes
    ready_ = shown_.steps.empty() ? finished_ : finished(shown_.steps);
    if (!brother && !atelier_.trial) {
        atelier_ = {};
        look_at_ = 0;   // what is made of it is read at once
    } else if (!same) {
        atelier_.asked = false;
        atelier_.on = atelier_.now && without_model();
    }
    const bool finished_paint = model.painted && !being_painted(model);
    if (!same) {
        if (!(tab_ == Tab::Render && brother)) tab_ = usual_tab(model);   // from one scene of a map to the next: begin_photo() sees whether it is lit like a photograph too
    }
    else if (finished_paint && !painted) tab_ = Tab::Model;   // once it is painted, the model says more than its steps
    int step = current_step(shown_);
    if (same && !on_current)   // an older step the owner went back to stays
        for (int i = 0; i < static_cast<int>(shown_.steps.size()); ++i) if (shown_.steps[i].id == looking_at) step = i;
    if (!same || step < 0 || shown_.steps[step].id != looking_at) show_step(step);
    step_ = step;
}

void App::show_tab(Tab tab) {
    fall::note("tab %s", kTabs[static_cast<int>(tab)]);
    tab_ = tab;
    call_hologram(false);
    pictures_due_ = true;   // the views of a scene have small pictures of their own
    if (photographed()) {
        scene_tab_ = tab;
        if (tab == Tab::Render && alone_ >= 0) show_object(-1);   // it is the whole scene that was photographed
    }
    wake();
}

void App::show_step(int step) {
    step_ = std::min(step, static_cast<int>(shown_.steps.size()) - 1);
    ++shots_load_;
    shots_.clear();
    if (step_ >= 0) fall::note("step %s", shown_.steps[step_].id.c_str());
    wake();
}

void App::show(const Entry& entry, const Listed& model, bool keep) {
    if (aside_.on) use_now();   // somebody clicked
    if (stage_) leave_set();
    follow(entry, model);
    fall::note("%s %s: %s", keep ? "a newer" : "opens", open_id().c_str(), (model.glb.empty() ? model.picture : model.glb).c_str());
    ++level_load_;
    ++own_load_;
    coming_.clear();
    another_ = !keep || (opening_ && another_);   // a newer version of one that is not there yet
    if (!keep) {
        asked_ = GetTickCount64();
        drop_carried();
    }
    opening_ = true;
    level_ = 0;
    shown_name_ = entry.name;
    shown_family_ = entry.family;
    several_ = entry.models.size() > 1;
    shown_file_ = model.glb.empty() ? model.picture : model.glb;
    shown_time_ = model.time;
    const int request = ++load_;
    status_ = shown_file_.empty() ? "The first preview of this model is being prepared." : keep ? "" : "loading...";
    if (window_) SetWindowTextW(window_, (L"UzCatalog - " + wide(entry.name).wstring()).c_str());
    wake();
    if (model.glb.empty() && !model.steps.empty()) status_.clear();   // its steps are shown, not one picture
    if (shown_file_.empty() || (model.glb.empty() && !model.steps.empty())) {
        clear_card();
        open_effect(model.effect, keep);
        return;
    }
    close_effect();
    const auto file = root_ / wide(shown_file_);
    const auto failed = [this, request](const std::string& why) -> Worker::Apply {
        return [this, request, why] {
            if (load_ != request) return;
            fall::note("could not be opened: %s", why.c_str());
            if (live_work() && why.find("cannot open the file") != std::string::npos) {   // several agents publish at once: a newer one has taken its place already. The old picture stays
                opening_ = false;
                const bool again = missing_ == shown_file_;
                missing_ = std::exchange(shown_file_, {});   // whatever the list names next is read
                if (helpers_ && !again) refresh_at_ = GetTickCount64() + 300;
                return;
            }
            clear_card();
            status_ = "This model could not be opened. " + why;
        };
    };
    if (model.glb.empty()) {
        loads_->post([this, request, file, keep, failed]() -> Worker::Apply {
            if (load_ != request) return {};
            try {
                auto read = std::make_shared<Picture>(read_picture(file));
                return [this, request, read, keep] {
                    if (load_ != request) return;
                    clear_card();
                    whole_ = renderer_.upload(*read, Texel::Color, true);
                    if (!keep) whole_pan_ = {};
                    status_.clear();
                };
            } catch (const std::exception& e) {
                return failed(e.what());
            }
        });
        return;
    }
    loads_->post([this, request, file, keep, painted = model.painted || model.sketch, failed,
                  worn = entry.id == kTryOn ? dressing(outfit_, *library_).files : std::vector<WornFile>()]() -> Worker::Apply {
        const auto stop = [this, request] { return load_ != request; };
        if (stop()) return {};
        fall::note("reads %s", file.filename().string().c_str());
        try {
            auto loaded = std::make_shared<Model>(load_glb(file, stop));
            std::vector<std::string> notes;
            for (const auto& w : worn) {   // one that is broken does not take the others away
                if (stop()) return {};
                try {
                    put_on(*loaded, load_glb(root_ / wide(w.path), stop), w.name);
                } catch (const std::exception& e) {
                    if (!stop()) notes.push_back(w.name + " could not be put on: " + e.what());
                }
            }
            if (stop()) return {};
            if (!worn.empty()) measure(*loaded);
            return to_card(loaded, stop, [this, request, loaded, keep, painted, notes](std::optional<Renderer::Brought> brought) {
                if (load_ != request) return;
                try_notes_.insert(try_notes_.end(), notes.begin(), notes.end());
                apply(std::move(*loaded), painted, keep, std::move(brought));
            });
        } catch (const std::exception& e) {
            return failed(e.what());
        }
    });
}

// A scene of the farm has a gigabyte of pictures: put on the card by the drawing thread, they held the window for a second. Two such models are never there at once, a generator may be at work beside
// them: before a heavy one the open one leaves, and its last picture stays until the new one is drawn.
Worker::Apply App::to_card(std::shared_ptr<Model> loaded, std::function<bool()> unwanted, std::function<void(std::optional<Renderer::Brought>)> then) {
    const auto bring = [this, loaded, then = std::move(then)]() -> Worker::Apply {
        return [then, brought = std::make_shared<std::optional<Renderer::Brought>>(renderer_.bring(*loaded))] { then(std::move(*brought)); };
    };
    if (Renderer::weight(*loaded) < light_model) return bring();
    return [this, bring, unwanted] {
        if (unwanted()) return;
        fall::note("a heavy one comes: the open one leaves the card");
        renderer_.give_way();
        own_.clear();   // whatever is wanted next has to be read, also what was open until now
        loads_->post([bring, unwanted]() -> Worker::Apply { return unwanted() ? Worker::Apply{} : bring(); });
    };
}

void App::clear_card() {
    fall::note("the card is cleared");
    renderer_.close();
    drop_carried();
    whole_ = {};
    own_.clear();
    own_piece_ = alone_ = -1;
    views_.clear();
    ground_.clear();
    if (tab_ == Tab::Render) tab_ = usual_tab(shown_);
    opening_ = false;
    model_changed_ = true;
}

static bool has_meadow(const std::filesystem::path& biomes, const Entry* entry) {   // what grows in the country it belongs to, for the mode Render: "ground": "grass" in the list of biomes
    if (!entry) return false;
    try {
        std::ifstream in(biomes);
        const auto list = nlohmann::json::parse(in);
        for (const auto& b : list.at("biomes")) if (b.value("name", "") == entry->group) return b.value("ground", "") == "grass";
    } catch (const nlohmann::json::exception&) {}
    return false;
}

Side App::side_of(const Model& m) {   // a long body says little from the front
    const bool wide_enough = m.box.hi.z - m.box.lo.z <= (m.box.hi.x - m.box.lo.x) * 1.3f;
    return m.clips.empty() && wide_enough ? Side::Front : Side::Quarter;
}

bool App::another_form(const Box& was, const Box& is) {
    const float a[3][4] = {{was.lo.x, was.hi.x, is.lo.x, is.hi.x}, {was.lo.y, was.hi.y, is.lo.y, is.hi.y}, {was.lo.z, was.hi.z, is.lo.z, is.hi.z}};
    const float largest = std::max({a[0][1] - a[0][0], a[1][1] - a[1][0], a[2][1] - a[2][0]});
    for (const auto& [lo, hi, to_lo, to_hi] : a) {
        const float quarter = .25f * std::max(hi - lo, .1f * largest);   // what is thin may double without being another form
        if (std::abs((to_hi - to_lo) - (hi - lo)) > quarter || std::abs((to_lo + to_hi) - (lo + hi)) / 2 > quarter) return true;
    }
    return false;
}

void App::apply(Model&& model, bool painted, bool keep, std::optional<Renderer::Brought> brought) {
    keep = keep && renderer_.model();
    const Box was = keep ? renderer_.model()->box : Box{};
    std::string clip, object, piece;   // what the owner is looking at, carried over to a newer version of the same model
    if (keep && view_.only >= 0) object = object_name(view_.only);
    if (keep && alone_ >= 0) piece = object_name(alone_);
    if (keep && view_.clip >= 0) clip = renderer_.model()->clips[view_.clip].name;
    whole_ = {};
    own_.clear();
    own_piece_ = -1;
    opening_ = false;
    renderer_.open(std::move(model), painted, std::move(brought));
    paint_.on = false;
    if (paint_.folders == shown_.paints) show_paint();   // a newer preview of the same model: the paint does not blink
    renderer_.set_ground(root_ / "Environments/Farm/Concept/Swatches", renderer_.model()->meadow || has_meadow(root_ / "Environments/biomes.json", find(*library_, open_id()).entry));
    stands_ = in_scene() ? stands_of(*renderer_.model()) : Stands{};
    sounds_.open(root_ / wide(entry_id_));
    renderer_.studio = studio_for(entry_id_.empty() ? std::filesystem::path() : root_ / wide(entry_id_));   // for Mode::Cinematic
    ++renderer_.studio_changed;
    const auto& m = *renderer_.model();
    fall::note("on the card: %zu triangles, %zu draws, %zu materials, %zu clips", static_cast<std::size_t>(m.triangles()), m.draws.size(), m.materials.size(), m.clips.size());
    model_changed_ = true;
    status_.clear();
    view_.only = pointed_ = listed_ = object.empty() ? -1 : find_object(object);
    alone_ = piece.empty() ? -1 : find_object(piece);
    if (!object.empty() && view_.only < 0) view_.camera = scene_camera_;   // it is not in the scene any more
    if (alone_ != view_.only) look_at(alone_);
    const auto same = std::find_if(m.clips.begin(), m.clips.end(), [&](const Clip& c) { return c.name == clip; });
    if (keep && !clip.empty() && same != m.clips.end()) {
        view_.clip = static_cast<int>(same - m.clips.begin());
        view_.time = std::min(view_.time, same->duration);
    } else {
        view_.clip = m.start_clip();
        view_.time = 0;
        playing = window_ != nullptr;
    }
    if (!keep) {
        show_side(side_of(m));
        view_.sun_from = view_.camera.yaw;
        view_.uv_zoom = 1;
        view_.uv_centre = {.5f, .5f};
    }
    if (in_scene()) {   // its layout is only that of the preview
        if (view_.mode == Mode::Uv) view_.mode = Mode::Textured;
        if (!keep) look_at(-1);
    }
    if (keep && view_.only < 0 && entry_id_ != kTryOn && entry_id_ != kAdjust && !entry_id_.starts_with("Environments/") && !(live_work() && follows_work()) && another_form(was, m.box)) {
        view_.camera.fit(m, view_.clip, view_.time);   // from the side that was chosen
        view_.uv_zoom = 1;
        view_.uv_centre = {.5f, .5f};
    }
    begin_photo(keep);
    aim_work(!keep);
    carry();
    bring();
    wake();
}

int App::find_object(const std::string& name) const {
    if (in_scene())
        for (int i = 0; i < static_cast<int>(renderer_.model()->objects.size()); ++i) if (object_name(i) == name) return i;
    return -1;
}

Counted App::object_counts(int object) const {
    for (const auto& o : shown_.scene) if (o.name == object_name(object)) return o;
    const auto triangles = static_cast<std::int64_t>(renderer_.model()->objects[object].triangles);
    return {object_name(object), triangles, triangles * 3, {}, {}, 0, {}, {}, {}, {}};
}

void App::show_object(int object) {
    if (!in_scene() || object >= static_cast<int>(renderer_.model()->objects.size()) || (opening_ && own_piece_ >= 0)) return;
    if (object != alone_) {
        fall::note("piece %s", object < 0 ? "none: all of them" : object_name(object).c_str());
        look_.clear();
        status_.clear();
    }
    alone_ = object;
    // With one piece on the card no other can be drawn yet: it stays until that one is there. Back to all of them it stands in its place at once, and the others come.
    if (own_piece_ < 0 || object < 0 || object == own_piece_) look_at(object);
    bring();
    wake();
}

void App::look_at(int object) {
    auto& c = view_.camera;
    const bool back = object < 0 && view_.only >= 0;
    if (object >= 0 && view_.only < 0) scene_camera_ = c;
    view_.only = object;
    pointed_ = -1;
    reveal_ = object >= 0;
    view_.sun_from = shown_.seen_from ? shown_.yaw : object < 0 ? 0 : DirectX::XM_PI / 6;
    if (back) c = scene_camera_;
    else {
        c.yaw = view_.sun_from;
        c.pitch = shown_.seen_from ? shown_.pitch : object < 0 ? .6f : .2f;   // a scene from above: no row hides the one behind it
        c.fit(*renderer_.model(), -1, 0, object);
        if (object < 0) c.zoom = .93f;   // room for the names
    }
}

// ---- one piece of a map alone, from a file of its own (owner 2026-12-24: "melhora o preview pq eu sei que o high ta muito melhor q isso" - improve the preview, because I know that the high is
// much better than this). One model is on the card at a time, and the one before it stays there until the next can take its place.

namespace { const std::string kScene = "scene", kPainted = "Painted"; }

const Look* App::look() const {
    if (alone_ < 0 || !in_scene() || alone_ >= static_cast<int>(renderer_.model()->objects.size())) return nullptr;
    const auto of = std::find_if(shown_.scene.begin(), shown_.scene.end(), [&](const Counted& o) { return o.name == object_name(alone_); });
    if (of == shown_.scene.end() || of->looks.empty()) return nullptr;
    const Look *found = nullptr, *painted = nullptr;
    for (const auto& l : of->looks) {
        if (l.name == look_ || (!found && l.name == of->look)) found = &l;
        if (l.name == kPainted) painted = &l;
    }
    return (view_.mode == Mode::Render || view_.mode == Mode::Cinematic) && painted ? painted : found;
}

void App::show_look(const std::string& name) {
    if (alone_ < 0) return;
    if (name == "Render") return show_mode(Mode::Render);
    if (name == "Cinematic") return show_mode(Mode::Cinematic);
    look_ = name == object_counts(alone_).look ? "" : name;
    show_mode(view_.mode == Mode::Render || view_.mode == Mode::Cinematic ? Mode::Textured : view_.mode);
}

void App::show_mode(Mode mode) {
    if (mode == Mode::Render && photographed()) return show_tab(Tab::Render);   // it has its own place for that
    if (view_.mode != mode) fall::note("mode %s", kModes[static_cast<int>(mode)]);
    const bool kept = (view_.mode == Mode::Cinematic) != (mode == Mode::Cinematic);
    view_.mode = mode;
    if (kept) keep();
    bring();   // of a piece alone Mode::Render and Mode::Cinematic show the painted look
    wake();
}

bool App::can_render() const {
    if (!renderer_.model() || photographed()) return false;   // the tab Render does it
    if (alone_ >= 0 && in_scene())
        if (const auto of = object_counts(alone_); !of.looks.empty()) return std::any_of(of.looks.begin(), of.looks.end(), [](const Look& l) { return l.name == kPainted; });
    return renderer_.maps() != 0;
}

bool App::bringing() const {
    if (!coming_.empty()) return true;
    const auto* wanted = helpers_ ? look() : nullptr;
    return wanted && wanted->key() != own_ && !failed_.contains(wanted->key());
}

void App::make_look(const Look& look) {
    if (!helpers_ || maker_.running()) return;   // when it has done with the one before it, bring() asks again
    making_ = look.key();
    making_file_ = look.glb;
    if (!maker_.start(kPython + std::wstring(L" \"") + (root_ / "Pipeline/panel/piece_look.py").wstring() + L"\" \"" + wide(object_counts(alone_).folder).wstring() + L"\" " + wide(look.name).wstring(), root_,
                      cache_ / "piece.log")) failed_.insert(making_);
}

void App::bring() {
    if (opening_ || aside_.on || !in_scene()) return;   // apply() asks again
    std::error_code none;
    const auto* wanted = look();
    const bool there = wanted && std::filesystem::exists(root_ / wide(wanted->glb), none);
    if (wanted && !there && wanted->key() != own_ && !failed_.contains(wanted->key())) make_look(*wanted);
    if (wanted && failed_.contains(wanted->key())) wanted = nullptr;   // then the copy in the scene has to do
    std::string next;
    if (wanted ? wanted->key() == own_ : own_piece_ < 0 && !renderer_.away()) next.clear();   // away: it left the card for one that is not wanted any more
    else if (wanted && there) next = wanted->key();
    else if (renderer_.away() || (own_piece_ >= 0 && (!wanted || own_piece_ != alone_))) next = kScene;   // while its file is made, a piece is seen in the scene, or in the look it had
    if (next == coming_) return;
    const int request = ++own_load_;
    coming_ = next;
    if (next.empty()) return;
    const auto file = root_ / wide(next == kScene ? shown_.glb : wanted->glb);
    const auto what = next == kScene ? std::string("The scene") : "The look " + wanted->name + " of " + object_name(alone_);
    const auto failed = [this, request, next, what](const std::string& why) {
        if (own_load_ != request) return;
        coming_.clear();
        fall::note("%s could not be opened: %s", what.c_str(), why.c_str());
        status_ = what + " could not be opened. " + why;
        if (next == kScene) return;   // the piece stays: the next click tries again
        failed_.insert(next);
        bring();
    };
    fall::note("%s comes: %s", what.c_str(), next.c_str());
    loads_->post([this, request, next, file, failed, piece = alone_, stands = stands_]() -> Worker::Apply {
        const auto stop = [this, request] { return own_load_ != request; };
        if (stop()) return {};
        try {
            auto loaded = std::make_shared<Model>(load_glb(file, stop));
            if (stop()) return {};
            if (next != kScene) stand_in(*loaded, stands, piece);
            return to_card(loaded, stop, [this, request, next, piece, failed, loaded, points = next == kScene ? 0 : loaded->points()](std::optional<Renderer::Brought> brought) {
                if (own_load_ != request) return;
                coming_.clear();
                if (next == kScene) {
                    const auto said = status_;   // why the look is not shown
                    apply(std::move(*loaded), true, true, std::move(brought));
                    status_ = said;
                    return;
                }
                try {
                    renderer_.open(std::move(*loaded), true, std::move(brought));
                } catch (const std::exception& e) {   // no room on the card: the scene again, from the start
                    failed_.insert(next);
                    clear_card();
                    if (const auto now = find(*library_, open_id()); now.model) show(*now.entry, *now.model, false);
                    status_ = e.what();
                    return;
                }
                own_ = next;
                own_piece_ = piece;
                own_points_ = points;
                model_changed_ = true;
                status_.clear();
                if (view_.only != alone_) look_at(alone_);
            });
        } catch (const std::exception& e) {
            return [failed, why = std::string(e.what())] { failed(why); };
        }
    });
}

void App::show_level(int level) {
    if (aside_.on || !renderer_.model() || level == level_ || level < 0 || level > static_cast<int>(shown_.lods.size())) return;
    fall::note("level of detail %d", level);
    level_ = level;
    const int request = ++level_load_;
    wake();
    if (level == 0) {
        renderer_.show_whole();
        model_changed_ = true;
        status_.clear();
        return;
    }
    const auto failed = [this, request](const std::string& why) {
        if (level_load_ != request) return;
        renderer_.show_whole();
        model_changed_ = true;
        level_ = 0;
        status_ = "This level of detail could not be opened. " + why;
    };
    loads_->post([this, request, failed, file = root_ / wide(shown_.lods[level - 1])]() -> Worker::Apply {
        const auto stop = [this, request] { return level_load_ != request; };
        if (stop()) return {};
        try {
            auto loaded = std::make_shared<Model>(load_glb(file, stop, false));
            const auto points = loaded->points();
            return [this, request, failed, loaded, points] {
                if (level_load_ != request) return;
                try {
                    renderer_.show_level(std::move(*loaded));
                    level_points_ = points;
                    model_changed_ = true;
                    status_.clear();
                } catch (const std::exception& e) {
                    failed(e.what());
                }
            };
        } catch (const std::exception& e) {
            return [failed, why = std::string(e.what())] { failed(why); };
        }
    });
}

void App::show_side(Side side) {
    if (const auto* m = renderer_.model()) {   // what the clip shows, not the rest pose: folded wings fill the view too
        Box box = view_.only >= 0 ? m->objects[view_.only].box : m->box;
        if (view_.clip >= 0) {
            box = pose_box(*m, view_.clip, 0);
            for (int i = 1; i < 4; ++i) {
                const Box b = pose_box(*m, view_.clip, m->clips[view_.clip].duration * i / 4);
                box.lo = {std::min(box.lo.x, b.lo.x), std::min(box.lo.y, b.lo.y), std::min(box.lo.z, b.lo.z)};
                box.hi = {std::max(box.hi.x, b.hi.x), std::max(box.hi.y, b.hi.y), std::max(box.hi.z, b.hi.z)};
            }
        }
        view_.camera.frame(box, side);
        person_.back = 1;
        person_.due = true;
    }
    wake();
}

void App::open_texture(const std::string& kind, int channel, const std::string& of) {
    for (const auto& set : shown_.textures)
        for (const auto& map : set.maps) {
            if (map.kind != kind || (!of.empty() && set.name != of)) continue;
            open_source(map, set.name, map_title(kind), channel);
            return;
        }
}

void App::open_shot(const Shot& shot) {
    open_source({"", shot.path, std::to_string(shot.width) + " \xc3\x97 " + std::to_string(shot.height)}, "", shot.name, 0);
}

void App::open_source(const MapFile& map, const std::string& set, const std::string& title, int channel) {
    source_file_ = map;
    source_set_ = set;
    source_title_ = title;
    channel_ = channel;
    source_pan_ = {};
    source_ = {};
    source_ready_ = false;
    window_open_ = true;
    const int request = ++source_load_;
    loads_->post([this, request, file = root_ / wide(map.path)]() -> Worker::Apply {
        if (source_load_ != request) return {};
        std::shared_ptr<Picture> read;
        try {
            read = std::make_shared<Picture>(read_picture(file));
        } catch (const std::exception&) {}   // the smaller copy stays in the window
        return [this, request, read] {
            if (source_load_ != request || !window_open_ || !read) return;
            source_ = renderer_.upload(*read, Texel::Data, true);
            source_ready_ = true;
        };
    });
    wake();
}

// ---- what is being made now

void App::look_for_work(bool beside) {
    look_at_ = GetTickCount64() + 1000;
    if (beside && looking_) return;
    looking_ = true;
    hand_over(beside, [this, id = entry_id_, known = atelier_.id == entry_id_ ? atelier_.time : std::filesystem::file_time_type{}]() -> Worker::Apply {
        const auto now = static_cast<double>(std::time(nullptr));
        std::error_code none;
        const auto file = making_file(cache_, id);
        const auto written = std::filesystem::last_write_time(file, none);
        const bool other = !id.empty() && (none || written != known);
        return [this, id, other, written = none ? std::filesystem::file_time_type{} : written, made = other && !none ? read_making(file) : std::nullopt, found = read_jobs(cache_ / "now", now), pointed = read_pointed(cache_ / "show.json", now), hold = read_hold(cache_ / "hold.json", wall()), waits = read_to_see(cache_ / "to_see")]() mutable {
            const Tempo::In part(tempo_, Tempo::Work);
            looking_ = false;
            if (other) take_making(id, written, std::move(made));
            take_jobs(std::move(found));
            take_to_see(std::move(waits));
            if (window_ && !kept_.empty() && !film_ && !aside_.on) {   // a run that is not seen shows what it was asked for; a film is not cut off
                take_pointed(std::move(pointed));
                take_hold(hold);
            }
        };
    });
}

void App::show_item(const ToSee& item) {
    try {
        open(item.model);
    } catch (const std::exception& e) {
        status_ = e.what();
        return;
    }
    for (int i = 0; i < static_cast<int>(std::size(kTabs)); ++i) if (item.tab == kTabs[i]) show_tab(static_cast<Tab>(i));
}

void App::take_pointed(std::optional<Pointed> pointed) {
    if (!pointed) {
        if (aimed_) wake();
        aimed_.reset();
        aiming_ = false;
        control_.end();
        return;
    }
    if (pointed->id != last_aimed_) {
        try { open(pointed->model); } catch (const std::exception&) { return; }   // not in the list yet: asked again in a second
        last_aimed_ = pointed->id;
        aimed_ = std::move(pointed);
        aiming_ = true;
        control_.moved(wall());
        if (!opening_ && level_) show_level(0);
        show_tab(Tab::Model);
        show_mode(aimed_->mode == "clay" ? Mode::Clay : aimed_->mode == "cinematic" ? Mode::Cinematic : Mode::Textured);
    }
    if (aiming_ && (opening_ || bringing())) control_.moved(wall());
    if (!aiming_ || opening_ || bringing() || !renderer_.model() || ImGui::IsAnyMouseDown()) return;
    aiming_ = false;
    control_.moved(wall());
    const auto& m = *renderer_.model();
    if (const auto clip = std::find_if(m.clips.begin(), m.clips.end(), [&](const Clip& c) { return c.name == aimed_->clip; }); clip != m.clips.end()) {
        view_.clip = static_cast<int>(clip - m.clips.begin());
        view_.time = std::max(0.f, aimed_->time);
        playing = aimed_->time < 0;
        if (!playing) renderer_.settle_cloth(view_);
    }
    if (const auto& eye = aimed_->eye; !eye.empty()) {
        Camera to = view_.camera;
        to.frame(m.box, side_of(m));
        to.yaw = eye[0] * DirectX::XM_PI / 180;
        to.pitch = eye[1] * DirectX::XM_PI / 180;
        to.zoom = eye[2];
        if (eye.size() == 6) to.target = {to.target.x + eye[3], to.target.y + eye[4], to.target.z + eye[5]};
        work_.from = view_.camera;
        work_.to = to;
        work_.way = 0;
    }
    if (!aimed_->hide.empty() || !aimed_->only.empty()) status_ = hide_pieces(aimed_->hide, aimed_->only);
    if (window_) FlashWindow(window_, TRUE);   // it does not come to the front by itself
    wake();
}

void App::take_jobs(std::vector<Job> found) {
    const auto now = static_cast<double>(std::time(nullptr));
    for (auto& job : paints_of(*library_, now))
        if (std::none_of(found.begin(), found.end(), [&](const Job& j) { return j.item == job.item && j.step == job.step; })) found.push_back(std::move(job));
    if (builder_.running()) found.push_back(own_build_);
    if (photographer_.running()) found.push_back(own_photo_);
    if (pretended_) found = *pretended_;
    settle_queue(found);
    const bool fresh = !changes_.empty() && now - changes_.front().time <= kFresh + 1;
    if (found != jobs_ || !found.empty() || fresh) wake(1);   // its time goes on
    jobs_ = std::move(found);
    tend_aside();
}

std::vector<const Job*> App::jobs_of(const Entry& entry) const {
    std::vector<const Job*> out;
    for (const auto& j : jobs_) if (j.item == entry.id) out.push_back(&j);
    return out;
}

const Job* App::job_on(const std::string& piece) const {
    for (const auto& j : jobs_) if (j.item == entry_id_ && makes(j, piece)) return &j;
    return nullptr;
}

const Change* App::fresh_change(const std::string& piece) const {
    const auto now = static_cast<double>(std::time(nullptr));
    for (const auto& c : changes_) if (now - c.time <= kFresh && c.item == entry_id_ && c.piece == piece) return &c;
    return nullptr;
}

void App::go_to_job(Job job) {
    const auto entry = std::find_if(library_->entries.begin(), library_->entries.end(), [&](const Entry& e) { return e.id == job.item; });
    if (entry == library_->entries.end()) return;
    const auto open_model = [&](const Listed& m) {
        const auto id = m.piece.empty() ? entry->id : entry->id + '/' + m.piece;
        if (id != open_id() || area_ != entry->area) open(id);
    };
    for (const auto& m : entry->models)
        if ((!job.model.empty() && m.piece == job.model) || makes(job, m.piece) || std::any_of(m.scene.begin(), m.scene.end(), [&](const Counted& o) { return !o.state.empty() && makes(job, o.name); })) {
            open_model(m);
            show_tab(Tab::Model);
            return;
        }
    open_model(entry->models.front());
    if (const int step = step_of(shown_, job.step); step >= 0) {
        show_tab(Tab::Process);
        show_step(step);
    }
}

bool App::settled() const { return !loads_->busy() && !pictures_->busy() && !notes_->busy() && !packages_->busy(); }
bool App::animating() const { if (aside_.on) return false; if (in_hologram()) return !window_open_; if (in_moves()) return moves_ && moves_->running(); if (in_effect()) return playing && !window_open_; return playing && view_.clip >= 0 && view_.mode != Mode::Uv && renderer_.model() && !window_open_ && !in_process() && !in_screenshots() && in_area(); }

// ---- work beside the drawing

std::vector<HANDLE> App::handles() const {
    std::vector<HANDLE> all{wake_event_};
    for (const auto* child : {&lister_, &builder_, &photographer_, &composer_, &tailor_, &maker_, &teller_}) if (child->running()) all.push_back(child->handle());
    if (packages_->waits()) all.push_back(packages_->handle());
    for (const auto& [folder, w] : watches_) all.push_back(w->handle());
    return all;
}

DWORD App::next_deadline() const {
    ULONGLONG at = look_at_;
    if (refresh_at_ && !lister_.running()) at = at ? std::min(at, refresh_at_) : refresh_at_;
    if (build_after_ && !builder_.running()) at = at ? std::min(at, build_after_) : build_after_;
    for (const auto due : {work_.resume, work_.turn, in_moves() && moves_ ? moves_->next_look() : 0, reel_due(), agent_due(), paint_due()}) if (due && !aside_.on) at = at ? std::min(at, due) : due;
    if (!at) return INFINITE;
    const auto now = GetTickCount64();
    return at > now ? static_cast<DWORD>(at - now) : 0;
}

void App::poll() {
    const Tempo::In part(tempo_, Tempo::Helpers);
    fit_screen();
    ResetEvent(wake_event_);   // before what it told of is looked at
    {
        const Tempo::In loads(tempo_, Tempo::Loads);
        if (loads_->run_finished() | pictures_->run_finished(kRoom)) wake();
        if (!aside_.on && in_moves() && moves_ && moves_->watch()) wake();
        tend_package();
        notes_->run_finished();   // what comes of it wakes the drawing where there is something new
    }
    if (GetTickCount64() >= look_at_) look_for_work(true);
    tend_making();
    tend_paint();
    if (const auto due = reel_due(); due && !aside_.on && GetTickCount64() >= due) wake();
    if (work_.resume && !aside_.on && GetTickCount64() >= work_.resume) {
        work_.resume = 0;
        aim_work(false);
    }
    if (work_.turn && !aside_.on && GetTickCount64() >= work_.turn) {
        if (in_screenshots() || (in_process() && !on_model())) work_.turn = GetTickCount64() + work_turn;   // nobody sees it now
        else aim_work(false, true), wake();
    }
    if (const auto code = tailor_.finished()) fit_done(*code);
    look_at_fit();
    poll_agent();
    serve_door();
    if (!helpers_) return;
    watch_folders();
    if (folder_changed()) {
        const auto now = GetTickCount64(), due = open_file_changed() ? now + 100 : std::max(now + 2000, refreshed_ + 20000);   // let the writer finish; at most three times a minute
        refresh_at_ = refresh_at_ ? std::min(refresh_at_, due) : due;
    }
    run_helpers();
}

void App::watch_folders() {
    if (watched_ == library_) return;
    watched_ = library_;
    std::error_code none;
    for (const auto& folder : folders_of(*library_))   // one that is not there yet is asked for again with the next list
        if (!watches_.contains(folder) && std::filesystem::is_directory(root_ / wide(folder), none)) watches_.emplace(folder, std::make_unique<FolderWatch>(root_ / wide(folder)));
}

bool App::folder_changed() {
    bool found = false;
    for (auto& [folder, w] : watches_) if (WaitForSingleObject(w->handle(), 0) == WAIT_OBJECT_0) found |= w->changed();
    return found;
}

// The model on the screen is a file that its maker writes in one step, and it is another one now: a high that is put together out of parts is seen moving, not three times a minute.
bool App::open_file_changed() const {
    if (shown_.glb.empty() || made_here(shown_)) return false;
    const auto written = stamp(root_ / wide(shown_.glb));
    if (written == std::filesystem::file_time_type{}) return shown_.sketch;   // taken away: the list names a newer one
    return std::abs(std::chrono::duration<double>(std::chrono::clock_cast<std::chrono::system_clock>(written).time_since_epoch()).count() - shown_.time) > .01;
}

std::filesystem::path App::tile_file(const Listed& model) const {
    if (!model.picture.empty()) return root_ / wide(model.picture);
    if (model.glb.empty()) return {};
    if (made_here(model)) return cache_ / "tiles" / wide(model.glb).stem().concat(".png");
    std::string name = model.glb.substr(0, model.glb.rfind('.'));   // every creature may have a sketch.glb: such a file is told from the others by its folders
    std::replace(name.begin(), name.end(), '/', '-');
    return cache_ / "tiles" / wide(name + ".png");
}

// A model without a picture gets one drawn by this same program, out of sight. So does a view of a scene that was never photographed, and again after a change of the scene or of this program.
void App::look_for_pictures() {
    struct Missing { std::string name; std::filesystem::path file; std::vector<std::filesystem::path> made_from; std::wstring what; };
    pictures_due_ = false;
    std::vector<Missing> all;
    for (int i = 0; in_render() && i < static_cast<int>(views_.size()); ++i) {
        const auto file = root_ / wide(shot_of(i).path);
        if (!views_[i].picture.empty() || failed_.contains(file.string())) continue;
        all.push_back({file.string(), file, {own_path(), root_ / wide(shown_.glb)}, L"\"" + wide(open_id()).wstring() + L"\" --tab render --size 512x288 --shot \"" + wide(views_[i].name).wstring() + L"\""});
    }
    for (const auto& e : library_->entries)
        for (const auto& m : e.models) {
            if (m.glb.empty() || !m.picture.empty() || failed_.contains(m.glb)) continue;
            all.push_back({m.glb, tile_file(m), {}, L"\"" + wide(m.piece.empty() ? e.id : e.id + '/' + m.piece).wstring() + L"\" --size 256x256 --backdrop"});
            if (!made_here(m)) all.back().made_from.push_back(root_ / wide(m.glb));
        }
    hand_over(true, [this, all = std::move(all)]() -> Worker::Apply {
        const auto next = std::find_if(all.begin(), all.end(), [](const Missing& one) {
            const auto there = stamp(one.file);
            return there == std::filesystem::file_time_type{} || std::any_of(one.made_from.begin(), one.made_from.end(), [&](const auto& from) { return there < stamp(from); });
        });
        if (next == all.end()) return {};
        std::error_code none;
        std::filesystem::create_directories(next->file.parent_path(), none);
        return [this, one = *next] {
            pictures_due_ = true;
            if (lister_.running() || (refresh_at_ && GetTickCount64() >= refresh_at_)) return;   // later
            tile_glb_ = one.name;
            tile_path_ = one.file.string();
            listing_ = false;
            if (!lister_.start(L"\"" + own_path().wstring() + L"\" --root \"" + root_.wstring() + L"\" --screenshot \"" + one.file.wstring() + (index_file.empty() ? L"" : L"\" --list \"" + index_file.wstring()) + L"\" --model " + one.what, root_, cache_ / "tile.log")) failed_.insert(one.name);
        };
    });
}

void App::run_helpers() {
    const auto now = GetTickCount64();
    if (const auto code = lister_.finished()) {
        if (listing_) {
            refreshed_ = now;
            if (*code) status_ = "The list could not be refreshed (Pipeline/panel/cache/catalog.log).";
            else read_index(true);
        } else {
            if (*code) failed_.insert(tile_glb_);
            read_again(tile_path_);
            pictures_due_ = true;
        }
        wake();
    }
    if (const auto code = builder_.finished()) {
        if (*code == 1 || *code > 2) {
            failed_.insert(building_key_);
            status_ = "A preview could not be built (Pipeline/panel/cache/glb/" + building_key_ + ".log).";
        }
        build_after_ = *code == 2 ? now + 10000 : 0;   // another program is building
        look_at_ = 0;
        if (*code != 2) refresh_at_ = 1;
        wake();
    }
    if (!lister_.running()) {
        if (refresh_at_ && now >= refresh_at_) {
            refresh_at_ = 0;
            if (std::error_code none; !std::filesystem::exists(root_ / "Pipeline/panel/portal.py", none)) listing_ = false;   // creatures that came in packages alone: their entries came with them
            else if (listing_ = lister_.start(kPython + std::wstring(L" \"") + (root_ / "Pipeline/panel/portal.py").wstring() + L"\" --index", root_, cache_ / "catalog.log"); !listing_) status_ = "Python was not found: the list is the one of the last run.";
        } else if (pictures_due_) look_for_pictures();   // also while files are written for hours and a new list is always due
    }
    if (const auto code = composer_.finished()) scene_kept(*code);
    if (teller_.finished()) tell_at_ = now + 60000;   // it stopped: not at once again
    if (std::error_code none; !teller_.running() && now >= tell_at_) {
        tell_at_ = now + 60000;
        const auto script = root_ / "Pipeline/panel/making.py";
        if (std::filesystem::exists(script, none)) teller_.start(kPython + std::wstring(L" \"") + script.wstring() + L"\" --watch", root_, cache_ / "making.log");
    }
    if (const auto code = maker_.finished()) {
        std::error_code none;
        if (*code) status_ = "This look of the piece could not be made (Pipeline/panel/cache/piece.log).";
        if (!std::filesystem::exists(root_ / wide(making_file_), none)) {   // or what it is made of is newer than the list
            failed_.insert(making_);
            refresh_at_ = 1;
        }
        bring();
        wake();
    }
    if (const auto code = photographer_.finished()) {
        if (*code) failed_.insert(photographing_);
        photographing_.clear();
        refresh_at_ = 1;
        look_at_ = 0;
        wake();
    }
    if (!photographer_.running() && composing_.empty() && !refresh_at_ && !reading_ && !(lister_.running() && listing_))   // what was taken here waits for its final picture
        for (const auto& e : library_->entries)
            for (const auto& m : e.models)
                for (const auto& p : m.photographs) {
                    if (photographer_.running() || !p.own || p.state != "waiting" || failed_.contains(p.path)) continue;
                    photographing_ = p.path;
                    own_photo_ = {e.id, "", "the final picture of " + p.name, {}, 0, static_cast<double>(std::time(nullptr)), false, {}};
                    look_at_ = 0;
                    if (!photographer_.start(kPython + std::wstring(L" \"") + (root_ / "Pipeline/panel/portal.py").wstring() + L"\" --photograph \"" + wide(e.id).wstring() + L"\" \"" + wide(p.path).stem().wstring() + L"\"",
                                             root_, cache_ / "photograph.log")) { failed_.insert(p.path); photographing_.clear(); }
                    wake();
                }
    if (!builder_.running() && now >= build_after_) {
        build_after_ = 0;
        const bool reading = reading_ || (lister_.running() && listing_) || (refresh_at_ && now >= refresh_at_);   // the list still says what was just built
        const Entry* entry = nullptr;   // the open model first, then whatever has no preview at all, then the outdated ones
        const Listed* model = nullptr;
        const double clock = static_cast<double>(std::time(nullptr));
        for (const auto& e : library_->entries)
            for (const auto& m : e.models) {
                if (reading || !m.stale || failed_.contains(m.key)) continue;
                if (m.after > clock) {   // its turn comes: look again then
                    const auto then = now + static_cast<ULONGLONG>((m.after - clock) * 1000) + 500;
                    build_after_ = build_after_ ? std::min(build_after_, then) : then;
                    continue;
                }
                const bool open = e.id == entry_id_ && m.piece == piece_;
                if (open || !model || (m.glb.empty() && !model->glb.empty())) { entry = &e; model = &m; }
                if (open) goto chosen;
            }
    chosen:
        if (model) {
            build_after_ = 0;
            building_key_ = model->key;
            own_build_ = {entry->id, "", entry->scenery ? "the scene " + model->name + " is being rebuilt" : "the preview of " + model->name + " is being built", {}, 0, clock, false, model->piece};
            look_at_ = 0;
            if (!builder_.start(kPython + std::wstring(L" \"") + (root_ / "Pipeline/panel/portal.py").wstring() + L"\" --build \"" + wide(entry->id + '/' + model->piece).wstring() + L"\"",
                                root_, cache_ / "build.log")) failed_.insert(model->key);
            wake();
        }
    }
}

// ---- drawing

void App::say_what_is_open() {   // for the log of a fall: so that it can be seen again
    char more[700];
    const auto* m = renderer_.model();
    int n = std::snprintf(more, sizeof more, "%s%s, mode %s, step %d, level %d", area_.c_str(), in_moves() ? ", the animations" : "", kModes[static_cast<int>(view_.mode)], step_, level_);
    const auto add = [&](const char* format, auto... what) { if (n < static_cast<int>(sizeof more) - 1) n += std::snprintf(more + n, sizeof more - n, format, what...); };
    if (m && view_.clip >= 0 && view_.clip < static_cast<int>(m->clips.size())) add(", clip %s at %.2f s%s", m->clips[view_.clip].name.c_str(), view_.time, animating() ? ", playing" : "");
    if (m && alone_ >= 0 && alone_ < static_cast<int>(m->objects.size())) add(", piece %s", object_name(alone_).c_str());
    if (in_render() && seen_ >= 0 && seen_ < static_cast<int>(views_.size())) add(", photograph %s", views_[seen_].name.c_str());
    if (stage_) add(", set %s", set_file_.c_str());
    if (!renderer_.model() || renderer_.away()) add(", nothing on the card");
    if (opening_) add(", another one is being opened");
    if (!status_.empty()) add(", it says: %s", status_.c_str());
    fall::now_open(open_id(), kTabs[static_cast<int>(in_screenshots() ? Tab::Screenshots : in_render() ? Tab::Render : in_process() ? Tab::Process : Tab::Model)], more);
    if (GetTickCount64() >= card_asked_) {
        fall::card_used(renderer_.video_memory());
        card_asked_ = GetTickCount64() + 1000;
    }
}

void App::crash_test(const std::string& kind) {
    if (kind != "worker") fall::test(kind);
    loads_->post([]() -> Worker::Apply { throw std::runtime_error("a test of the crash log"); });
    settle(*this);
}

void App::draw_frame(gpu::View* target, int width, int height, float seconds) {
    const Tempo::In part(tempo_, Tempo::Interface);
    if (const auto item = std::exchange(to_open_, {})) show_item(*item);   // before anything is drawn: opening lets go of the pictures that the frame of the click still holds
    come_back();
    say_what_is_open();
    tend_agent();
    const auto now = std::chrono::steady_clock::now();
    const std::chrono::duration<float> counted = now - pace_from_;
    if (now - frame_at_ > std::chrono::milliseconds(250)) {   // it stood still: a new count
        pace_from_ = now;
        pace_frames_ = 0;
        pace_ = 0;
    } else if (++pace_frames_; counted.count() >= .5f) {
        pace_ = pace_frames_ / counted.count();
        pace_from_ = now;
        pace_frames_ = 0;
    }
    frame_at_ = now;
    passed_ = seconds;
    ordered_seen_ = false;
    if (film_clock_) *film_clock_ += seconds * 1000.;
    if (work_.way < 1 && !aside_.on) {   // about a second; a frame that took long does not make it jump
        work_.way = std::min(1.f, work_.way + std::min(seconds, .05f));
        view_.camera = work::between(work_.from, work_.to, work_.way);
        wake();
    }
    if (in_hologram() || aside_.on) {
        sounds_.hush();
    } else if (in_moves()) {
        sounds_.hush();
        moves().advance(seconds);
    } else if (in_effect()) {
        sounds_.hush();
        if (animating()) move_effect(seconds);
    } else if (animating()) {
        const auto& clip = renderer_.model()->clips[view_.clip];
        const float from = view_.time, to = from + seconds * speed;
        view_.time = clip.duration > 0 ? std::fmod(to, clip.duration) : 0;
        sounds_.play(clip.name, from, view_.time, to >= clip.duration, speed);
    } else {
        sounds_.hush();
    }
    if (carries() && !window_open_) carried_.live->advance(seconds);
    auto& io = ImGui::GetIO();
    if (window_) window_frame();
    else { io.DisplaySize = {static_cast<float>(width), static_cast<float>(height)}; io.DeltaTime = 1 / 60.f; }
    ImGui::NewFrame();
    feel_hand();
    after_aside();
    ui();
    control_sign(seconds);
    ImGui::Render();
    auto* context = renderer_.context();
    const float black[4] = {0, 0, 0, 1};
    context->clear(target, black);
    context->targets(target);
    ui_draw_->draw(ImGui::GetDrawData());
    context->no_targets();
    --frames_;
    if (ImGui::GetCurrentContext()->InputEventsQueue.Size > 0) wake(1);
}

// ---- without a window

void settle(App& app) {
    while (!app.settled()) { Sleep(1); app.poll(); }
    app.poll();
}

Picture picture_of(App& app, int width, int height, int soon) {
    auto& r = app.renderer();
    const auto screen = r.device()->texture({.width = static_cast<std::uint32_t>(width), .height = static_cast<std::uint32_t>(height), .usage = gpu::Usage::RenderTarget});
    const auto target = r.device()->view(screen, gpu::Usage::RenderTarget);
    for (int i = 0; i < soon; ++i) {
        app.draw_frame(target, width, height, 0);
        Sleep(20);
        app.poll();
    }
    for (int i = 0, asked = 0; !soon && (i < 6 || (i < 300 && (r.unfinished() || i < asked + 3))); ++i) {   // a frame finds out what it needs; the last three found everything there
        app.draw_frame(target, width, height, 0);
        if (!app.settled()) asked = i;
        settle(app);
        app.light_set();
    }
    return r.read_back(screen);
}

Pace pace_of(int hertz) {
    const int screens = std::max(1, (hertz + kFps - 1) / kFps);
    if (screens > 4 || hertz * 10 < screens * kFps * 9) return {};   // Present holds a picture for four refreshes at most
    return {screens, static_cast<double>(screens) / hertz, true};
}

std::optional<Stand> kept_stand(const std::filesystem::path& file) {
    try {
        std::ifstream in(file);
        const auto kept = nlohmann::json::parse(in).at("window");
        const auto at = kept.at("frame").get<std::array<LONG, 4>>();
        const Stand out{{at[0], at[1], at[2], at[3]}, kept.value("maximised", false)};
        const RECT title{at[0], at[1], at[2], std::min(at[1] + 32, at[3])};   // what it is dragged by has to be on a screen
        if (title.right <= title.left || title.bottom <= title.top || !on_a_screen(title)) return {};
        return out;
    } catch (const nlohmann::json::exception&) { return {}; }
}

void stand_at(Camera& c, const std::vector<float>& eye) {
    c.yaw = eye.at(0) * 3.14159265f / 180;
    c.pitch = eye.at(1) * 3.14159265f / 180;
    c.zoom = eye.at(2);
    if (eye.size() == 6) c.target = {c.target.x + eye[3], c.target.y + eye[4], c.target.z + eye[5]};
}

#ifdef _WIN32   // else: window_linux.cpp
// ---- the window

void App::open_window() { ImGui_ImplWin32_Init(window_); }
void App::close_window() { ImGui_ImplWin32_Shutdown(); }
void App::window_frame() { ImGui_ImplWin32_NewFrame(); }

namespace {

struct Shell {
    HWND window = nullptr;
    std::unique_ptr<App> app;
    std::unique_ptr<gpu::Window> screen;   // goes before the card
    int width = 0, height = 0;
    LONGLONG last = 0, frequency = 1;
    std::uint64_t frames = 0;
    int screens = 1;   // refreshes of the screen each picture stays

    void size(int w, int h) {
        if (!screen || w <= 0 || h <= 0 || (w == width && h == height)) return;
        width = w;
        height = h;
        screen->resize(w, h);
        app->wake();
    }
    void frame() {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        const float seconds = std::min(.1f, static_cast<float>(now.QuadPart - last) / frequency);
        last = now.QuadPart;
        app->draw_frame(screen->picture(), width, height, seconds);
        const Tempo::In part(app->tempo(), Tempo::Present);
        const HRESULT hr = screen->present(screens);
        if (FAILED(hr)) fall::card(hr, "Present");
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) throw std::runtime_error("The video driver was restarted. Open the catalogue again.");
        ++frames;
    }
};

// True when no pixel of the window can be seen: minimised, on another desktop, or fully behind other windows.
bool out_of_sight(HWND window) {
    if (IsIconic(window)) return true;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) return true;
    RECT mine;
    GetWindowRect(window, &mine);
    const HRGN left = CreateRectRgnIndirect(&mine);
    bool hidden = false;
    for (HWND w = GetWindow(window, GW_HWNDPREV); w && !hidden; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w) || IsIconic(w) || GetWindowLongW(w, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) continue;
        if (SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &cloaked, sizeof cloaked)) && cloaked) continue;
        RECT other;
        if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &other, sizeof other))) continue;
        const HRGN region = CreateRectRgnIndirect(&other);
        hidden = CombineRgn(left, left, region, RGN_DIFF) == NULLREGION;
        DeleteObject(region);
    }
    DeleteObject(left);
    return hidden;
}

LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto* shell = reinterpret_cast<Shell*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (shell && shell->app) {
        if (message != WM_NCHITTEST && message != WM_GETICON) shell->app->wake();
        if (ImGui_ImplWin32_WndProcHandler(window, message, w, l)) return 1;
    }
    switch (message) {
    case WM_DROPFILES: {
        const auto drop = reinterpret_cast<HDROP>(w);
        std::vector<std::filesystem::path> files(DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0));
        for (UINT i = 0; i < files.size(); ++i) {
            std::wstring name(DragQueryFileW(drop, i, nullptr, 0), L'\0');
            DragQueryFileW(drop, i, name.data(), static_cast<UINT>(name.size()) + 1);
            files[i] = name;
        }
        DragFinish(drop);
        if (shell && shell->app && !files.empty()) shell->app->agent_dropped(files);
        return 0;
    }
    case WM_SIZE:
        if (shell && shell->screen && w != SIZE_MINIMIZED) {
            shell->size(LOWORD(l), HIWORD(l));
            shell->frame();   // the system runs its own loop while a border is dragged
        }
        return 0;
    case WM_DPICHANGED: {
        const auto* r = reinterpret_cast<const RECT*>(l);
        if (shell && shell->app) shell->app->set_scale(HIWORD(w) / 96.f);
        SetWindowPos(window, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_GETMINMAXINFO:
        reinterpret_cast<MINMAXINFO*>(l)->ptMinTrackSize = {960, 560};
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: ValidateRect(window, nullptr); return 0;
    case WM_SYSCOMMAND: if ((w & 0xfff0) == SC_KEYMENU) return 0; break;   // Alt must not freeze the window
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

}  // namespace

void show_error(const char* title, const char* text) { MessageBoxW(nullptr, wide(text).c_str(), wide(title).c_str(), MB_ICONERROR); }

namespace {

RECT middle_of(HMONITOR screen) {   // of a first start
    MONITORINFO monitor{sizeof monitor};
    GetMonitorInfoW(screen, &monitor);
    const auto& area = monitor.rcWork;
    const LONG w = (area.right - area.left) * 85 / 100, h = (area.bottom - area.top) * 88 / 100;
    const LONG x = area.left + (area.right - area.left - w) / 2, y = area.top + (area.bottom - area.top - h) / 2;
    return {x, y, x + w, y + h};
}

}  // namespace

Stand stand_of(HWND window, const WINDOWPLACEMENT* framed) {
    WINDOWPLACEMENT placed{sizeof placed};
    if (framed) placed = *framed;
    else GetWindowPlacement(window, &placed);
    const bool iconic = placed.showCmd == SW_SHOWMINIMIZED;
    Stand out{placed.rcNormalPosition, placed.showCmd == SW_SHOWMAXIMIZED || (iconic && placed.flags & WPF_RESTORETOMAXIMIZED)};
    if (!framed && !iconic && !out.maximised) {
        GetWindowRect(window, &out.frame);   // also when it is snapped to one half: the placement does not tell that
        return out;
    }
    MONITORINFO monitor{sizeof monitor};   // a placement is counted from the free area of the screen, not from its corner
    GetMonitorInfoW(MonitorFromRect(&out.frame, MONITOR_DEFAULTTONEAREST), &monitor);
    OffsetRect(&out.frame, monitor.rcWork.left - monitor.rcMonitor.left, monitor.rcWork.top - monitor.rcMonitor.top);
    if (const auto on = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST); out.maximised && !iconic && on != MonitorFromRect(&out.frame, MONITOR_DEFAULTTONEAREST))
        out.frame = middle_of(on);   // it fills another screen than the one it would go back to
    return out;
}

bool on_a_screen(const RECT& at) { return MonitorFromRect(&at, MONITOR_DEFAULTTONULL) != nullptr; }

int run_window(const std::filesystem::path& root, const std::string& wanted, double hidden_seconds, const std::filesystem::path& report, std::optional<Tab> tab, const std::string& moves, bool tour, const std::string& crash_test, std::optional<Mode> looks, std::pair<int, int> wanted_size, const std::string& wanted_clip, const std::vector<float>& eye, const Filming& film, bool controlled) {
    const bool hidden = hidden_seconds > 0;   // the same program with a window that is never shown, to measure it
    ImGui_ImplWin32_EnableDpiAwareness();
    const auto instance = GetModuleHandleW(nullptr);
    const wchar_t* name = L"UzCatalogWindow";
    if (!hidden)
        if (const HWND open = FindWindowW(name, nullptr); open && IsWindowVisible(open)) {   // one catalogue is enough
            if (IsIconic(open)) ShowWindow(open, SW_RESTORE);
            SetForegroundWindow(open);
            return 0;
        }
    WNDCLASSEXW type{sizeof type};
    type.lpfnWndProc = procedure;
    type.hInstance = instance;
    type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    type.lpszClassName = name;
    RegisterClassExW(&type);
    const auto choices = root / "Pipeline/panel/cache/view.json";
    const auto stood = hidden ? std::nullopt : kept_stand(choices);
    POINT cursor{};
    GetCursorPos(&cursor);
    const HMONITOR screen = stood ? MonitorFromRect(&stood->frame, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    RECT at = stood ? stood->frame : middle_of(screen);
    if (hidden && wanted_size.first > 0) {   // as large inside as it is asked for
        at.right = at.left + wanted_size.first;
        at.bottom = at.top + wanted_size.second;
        AdjustWindowRectExForDpi(&at, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem());
    }
    Shell shell;
    shell.window = CreateWindowExW(0, name, L"UzCatalog", WS_OVERLAPPEDWINDOW, at.left, at.top, at.right - at.left, at.bottom - at.top, nullptr, nullptr, instance, nullptr);
    if (!shell.window) throw std::runtime_error("the window could not be made");
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(shell.window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    const COLORREF behind = kBehind & 0xffffff;   // the title is of one piece with what is behind the blocks; Windows 10 does not know it
    DwmSetWindowAttribute(shell.window, DWMWA_CAPTION_COLOR, &behind, sizeof behind);
    shell.app = std::make_unique<App>(root, shell.window, GetDpiForWindow(shell.window) / 96.f);

    auto& app = *shell.app;
    RECT inside;
    GetClientRect(shell.window, &inside);
    shell.width = std::max(1L, inside.right);
    shell.height = std::max(1L, inside.bottom);
    const auto& rhi = app.renderer().device()->rhi();
    const std::string card_name = rhi.GetAdapterName(), card_api = rhi.GetFeatureLevel();
    shell.screen = std::make_unique<gpu::Window>(*app.renderer().device(), shell.window, shell.width, shell.height);
    LARGE_INTEGER t;
    QueryPerformanceFrequency(&t);
    shell.frequency = t.QuadPart;
    QueryPerformanceCounter(&t);
    shell.last = t.QuadPart;
    SetWindowLongPtrW(shell.window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&shell));

    std::string last;   // what was open when it was closed
    if (!hidden && wanted.empty()) {
        std::ifstream in(choices);
        const auto kept = nlohmann::json::parse(in, nullptr, false);
        if (kept.is_object() && kept.contains("open") && kept["open"].is_string()) last = kept["open"];
    }
    app.remember(choices, !hidden);
    if (hidden) app.sounds().without_device();
    app.read_index();   // the list of the last run shows at once; the helpers bring it up to date
    const auto then = hidden ? wanted.find('>') : std::string::npos;   // FIRST>SECOND: what the first one leaves behind is measured on the second
    try { app.open(wanted.empty() ? last : wanted.substr(0, then)); } catch (const std::exception&) { app.open(""); }
    if (tab) app.show_tab(*tab);
    else if (!film.file.empty()) app.show_tab(Tab::Model);   // a creature in work opens on its steps
    if (looks) app.show_mode(*looks);
    if (hidden && controlled) app.pretend_control(true);
    if (!hidden || App::agent_start.door) app.open_door();
    if (!moves.empty()) {
        app.show_area("Players");
        app.show_moves(true);
        app.moves().start_with(moves);
    }
    if (!hidden) app.tell_fall(fall::untold(root / "Pipeline/panel/cache/crash"));
    app.start_helpers();
    DragAcceptFiles(shell.window, TRUE);
    shell.frame();
    if (then != std::string::npos) {
        for (int i = 0; i < 60 || !app.settled(); ++i) {
            app.poll();
            shell.frame();
        }
        app.open(wanted.substr(then + 1));
    }
    if (!crash_test.empty()) app.crash_test(crash_test);
    if (!hidden) ShowWindow(shell.window, stood && stood->maximised ? SW_SHOWMAXIMIZED : SW_SHOW);
    if (stood && !stood->maximised && IsZoomed(shell.window)) ShowWindow(shell.window, SW_RESTORE);   // the program that started it may ask for a big window
    std::pair<Stand, std::string> kept_as;

    HMONITOR paced = nullptr;   // the screen the pace was made for: the window can be dragged to another one
    int hertz = 0;
    Pace pace;
    LONGLONG due = 0;           // when the next picture may be drawn
    const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);   // ordinary waits are 16 ms coarse
    const auto since = [&](LONGLONG from) { QueryPerformanceCounter(&t); return static_cast<double>(t.QuadPart - from) / shell.frequency; };

    std::optional<HiddenRun> run;
    if (hidden) run.emplace(app, hidden_seconds, tour, wanted_clip, eye, film);
    bool unseen = false;
    ULONGLONG seen_checked = 0;
    for (;;) {
        if (const auto on = MonitorFromWindow(shell.window, MONITOR_DEFAULTTONEAREST); on != paced) {
            paced = on;
            MONITORINFOEXW which;
            which.cbSize = sizeof which;
            DEVMODEW mode{};
            mode.dmSize = sizeof mode;
            if (GetMonitorInfoW(on, &which)) EnumDisplaySettingsW(which.szDevice, ENUM_CURRENT_SETTINGS, &mode);
            hertz = static_cast<int>(mode.dmDisplayFrequency);
            pace = pace_of(hertz);
            shell.screens = pace.screens;
        }
        if (hidden) {
            if (!run->turn(shell.frames)) break;
            unseen = run->unseen();
        } else if ((app.moving() || app.turning() || app.signs()) && GetTickCount64() - seen_checked > 250) {
            unseen = out_of_sight(shell.window);
            seen_checked = GetTickCount64();
        } else if (!app.moving() && !app.turning() && !app.signs()) {
            unseen = IsIconic(shell.window);
        }
        const bool draw = !unseen && (app.wants_frame() || app.moving() || app.signs());
        if (unseen) app.sounds().hush();   // nothing is heard of what nobody sees
        DWORD wait = app.next_deadline();
        if (unseen && (app.moving() || app.signs()) && !hidden) wait = std::min<DWORD>(wait, 500);
        if (hidden) wait = std::min<DWORD>(wait, 1000);
        auto handles = app.handles();
        if (draw) {   // Present waits for the screen; the timer holds the pace when it does not
            LARGE_INTEGER left;
            left.QuadPart = -std::max(1LL, static_cast<LONGLONG>(-since(due) * 1e7));
            SetWaitableTimer(timer, &left, 0, nullptr, nullptr, FALSE);
            handles.push_back(timer);
        }
        MsgWaitForMultipleObjectsEx(static_cast<DWORD>(handles.size()), handles.data(), wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
            if (m.message == WM_QUIT) { CloseHandle(timer); return 0; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        app.poll();
        if (!hidden)   // at once, not when it closes: a program that is ended from outside does not get to that
            if (std::pair now{app.stand(), app.open_id()}; now != kept_as) {
                kept_as = std::move(now);
                app.keep_stand();
            }
        const bool drew = draw && since(due) >= -.0003;
        if (drew) {
            shell.frame();
            const double step = pace.seconds * shell.frequency;   // a late picture does not make the next ones late too
            due = pace.even ? shell.last + static_cast<LONGLONG>(step * .9) : std::max(due + static_cast<LONGLONG>(step), shell.last + static_cast<LONGLONG>(step * .75));
        }
        app.tempo().turned(drew, !unseen && (app.moving() || app.signs()));
    }
    CloseHandle(timer);
    run->end_film([&] { shell.frame(); });
    std::ofstream(report) << nlohmann::json{{"screen_hz", hertz}, {"window", {shell.width, shell.height}}, {"card", card_name}, {"api", card_api}, {"process", GetCurrentProcessId()},
                                           {"model_on_screen_s", run->model_ready}, {"phases_from_s", run->measured_from}, {"phases", run->phases}}.dump(1);
    return 0;
}

#endif

}  // namespace catalog
