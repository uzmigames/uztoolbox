#include "app.hpp"
#include "agent/panel.h"
#include "command_pipe.hpp"
#include "moves_room.hpp"
#include "stage.hpp"
#include "ui_draw.hpp"
#include <algorithm>
#include <cmath>
#include <format>

// The assistant beside the model: what it is told of the view, and when it is asked for news. The column itself is in app_frame.cpp.

namespace catalog {

namespace {

constexpr int kStripWide = 3, kStripHigh = 2;
constexpr int kTileWide = 640, kTileHigh = 480;
constexpr float kStripStep = .08f;   // seconds between two pictures
constexpr float kRate = 30;          // frames of a second in the room of the players
constexpr const char* kModeNames[] = {"textured", "clay", "wireframe", "UV", "render", "cinematic"};

int degrees(float radians) { return static_cast<int>(std::lround(radians * 57.29578f)); }

const std::string& or_none(const std::string& name) {
    static const std::string none = "none";
    return name.empty() ? none : name;
}

void put(Picture& sheet, const Picture& tile, int x, int y) {
    for (int row = 0; row < std::min(tile.height, sheet.height - y); ++row)
        std::copy_n(tile.rgba.begin() + static_cast<std::ptrdiff_t>(row) * tile.width * 4, static_cast<std::size_t>(std::min(tile.width, sheet.width - x)) * 4,
                    sheet.rgba.begin() + (static_cast<std::ptrdiff_t>(y + row) * sheet.width + x) * 4);
}

}  // namespace

AgentPanel& App::agent() {
    if (agent_) return *agent_;
    if (!door_) open_door();
    AgentHooks hooks;
    hooks.window = window_;
    hooks.hidden = agent_start.hidden || !window_;
    hooks.root = root_;
    hooks.program = agent_start.program;
    hooks.store = hooks.hidden ? agent_start.store : cache_ / "assistant.json";
    if (const auto server = root_ / "Toolbox/catalog/uzcatalog_mcp.py"; door_ && std::filesystem::exists(server)) hooks.server = server;
    hooks.seen = [this] { return agent_sees(false); };
    hooks.brief = [this] { return agent_sees(true); };
    hooks.has_clip = [this] { return has_moment(); };
    hooks.ask = [this](bool strip) { ask_picture(strip); };
    hooks.picture = [this](const unsigned char* rgba, std::uint32_t width, std::uint32_t height) -> std::function<ImTextureID()> {
        Picture picture{static_cast<int>(width), static_cast<int>(height), {rgba, rgba + static_cast<std::size_t>(width) * height * 4}};
        auto kept = std::make_shared<Texture>(renderer_.upload(picture, Texel::Color, false));
        return [kept] { return texture_of_frame(kept->picture.get()); };
    };
    agent_ = std::make_unique<AgentPanel>(std::move(hooks));
    return *agent_;
}

void App::show_agent(bool open) {
    if (open || agent_) agent().show(open);
    agent_open_ = open;
    agent_settle_ = 2;
    keep();
    wake();
}

bool App::has_moment() const {
    if (in_moves()) {
        if (!moves_) return false;
        const auto look = moves_->look();
        return look.mode == MovesRoom::Mode::Clip && !look.clip.empty();
    }
    return in_area() && !in_screenshots() && !in_process() && renderer_.model() && view_.clip >= 0 && view_.clip < static_cast<int>(renderer_.model()->clips.size());
}

// What is open, in the words of the catalogue: the message that is sent says it, so that "this clip" and "here" have a meaning.
std::string App::agent_sees(bool brief) const {
    if (in_moves()) {
        const auto look = moves_ ? moves_->look() : MovesRoom::Look{};
        if (brief) return look.clip.empty() ? "animations" : std::format("{} {:.2f} s", look.clip, look.at / kRate);
        std::string text = std::format("Seen in UzCatalog now: the room of the players' animations (sources in Races/Animations), {}.", look.mode == MovesRoom::Mode::Game ? "the game is played there" : "one clip is shown");
        if (!look.clip.empty())
            text += std::format(" Clip {}{} at {:.2f} s (frame {:.0f} of 30 a second), speed {:.2f}, {}.", look.clip, look.legs.empty() ? "" : " with the legs of " + look.legs, look.at / kRate, look.at, look.speed, look.playing ? "playing" : "paused");
        text += std::format(" Body {}, weapon {}, other hand {}, outfit {}.", or_none(look.hands.body), or_none(look.hands.weapon), or_none(look.hands.offhand), or_none(look.hands.outfit));
        return text + std::format(" Camera: yaw {} degrees, pitch {} degrees, {:.2f} m away.", degrees(look.yaw), degrees(look.pitch), look.away);
    }
    const auto* m = renderer_.model();
    const bool clip = has_moment();
    if (brief) return !in_area() ? area_ : clip ? std::format("{} {:.2f} s", m->clips[view_.clip].name, view_.time) : shown_.name.empty() ? area_ : shown_.name;
    if (!in_area()) return "Seen in UzCatalog now: the tab " + area_ + ", nothing is open.";
    const char* tab = in_screenshots() ? "screenshots" : in_render() ? "render" : in_process() ? "process" : "model";
    std::string text = std::format("Seen in UzCatalog now: {} ({}), tab {}, view {}, level of detail {}", shown_.name.empty() || shown_.name == shown_name_ ? shown_name_ : shown_name_ + ", " + shown_.name, open_id(), tab, kModeNames[std::clamp(static_cast<int>(view_.mode), 0, 5)], level_);
    if (in_process()) text += std::format(", step {}", step_);
    if (!shown_.glb.empty()) text += ", file " + shown_.glb;
    text += ".";
    if (m && alone_ >= 0 && alone_ < static_cast<int>(m->objects.size())) text += " Piece chosen: " + object_name(alone_) + ".";
    if (clip) text += std::format(" Clip {} at {:.2f} s of {:.2f} s, speed {:.2f}, {}.", m->clips[view_.clip].name, view_.time, m->clips[view_.clip].duration, speed, animating() ? "playing" : "paused");
    const auto& c = view_.camera;
    return text + std::format(" Camera: yaw {} degrees, pitch {} degrees, zoom {:.2f}, turning round {:.2f}, {:.2f}, {:.2f}.", degrees(c.yaw), degrees(c.pitch), c.zoom, c.target.x, c.target.y, c.target.z);
}

void App::ask_picture(bool strip) {
    agent_wants_ = strip && has_moment() ? 2 : 1;
    wake();
}

// Before the interface is begun: the pictures of a strip are drawn in the place of the one that the view shows.
void App::tend_agent() {
    if (const int wanted = std::exchange(agent_wants_, 0); wanted == 2 && has_moment()) give_strip();
    else if (wanted) give_view();
    if (agent_open_ && !agent_) agent().show(true);   // open since the last time
    if (!agent_) return;
    agent_->update();
    if (agent_open_ != agent_->open()) { agent_open_ = agent_->open(); keep(); }   // its own cross closes it too
    agent_settle_ = 2;
}

void App::give_view() {
    auto* last = in_moves() ? moves_ ? moves_->drawn() : nullptr : in_screenshots() && stage_ ? stage_->drawn() : in_area() ? renderer_.drawn() : nullptr;
    if (!last) { status_ = "there is no picture of the view here"; return; }
    const auto picture = renderer_.read_back(last);
    show_agent(true);
    agent().give(picture.rgba, picture.width, picture.height, "View.png");
}

void App::give_strip() {
    std::string about;
    const auto sheet = strip_of_clip(about);
    show_agent(true);
    agent().give(sheet.rgba, sheet.width, sheet.height, "Strip.png", about);
}

Picture App::strip_of_clip(std::string& about, std::optional<float> from, std::optional<float> apart) {
    Picture sheet;
    sheet.width = kTileWide * kStripWide, sheet.height = kTileHigh * kStripHigh;
    sheet.rgba.assign(static_cast<std::size_t>(sheet.width) * sheet.height * 4, 255);
    const bool room = in_moves();
    const std::string name = room ? moves_->look().clip : renderer_.model()->clips[view_.clip].name;
    const float here = room ? moves_->look().at / kRate : view_.time, length = room ? moves_->seconds() : renderer_.model()->clips[view_.clip].duration;
    constexpr int kCount = kStripWide * kStripHigh;
    const float step = std::clamp(apart.value_or(kStripStep), .005f, std::max(.005f, length / kCount)), first = std::clamp(from.value_or(here - step * 2), 0.f, std::max(0.f, length - step * (kCount - 1)));
    about = std::format("Clip {} of {}, {} pictures in order, left to right and then the row below, at", name, room ? "the players" : shown_.name, kCount);
    for (int i = 0; i < kCount; ++i) {
        const float at = first + step * static_cast<float>(i);
        Picture tile;
        if (room) {
            tile = moves_->still(at * kRate, kTileWide, kTileHigh);
        } else {
            auto view = view_;
            view.time = at;
            do renderer_.draw(view, kTileWide, kTileHigh); while (renderer_.unfinished());
            tile = renderer_.read_back(renderer_.drawn());
        }
        put(sheet, tile, i % kStripWide * kTileWide, i / kStripWide * kTileHigh);
        about += std::format("{} {:.2f} s", i ? "," : "", at);
    }
    about += std::format(". The person is at {:.2f} s.", here);
    model_changed_ = true;
    return sheet;
}

// In every turn of the loop, also of a window that nobody sees: an answer goes on there.
void App::poll_agent() {
    if (!agent_ || GetTickCount64() < agent_due_) return;
    if (agent_->update() || agent_->busy()) wake(1);
    if (agent_settle_ > 0) --agent_settle_;
    agent_due_ = GetTickCount64() + (agent_->busy() ? 50 : 1100);
}

ULONGLONG App::agent_due() const { return agent_ && (agent_->busy() || agent_->alive() || agent_settle_ > 0) ? std::max<ULONGLONG>(agent_due_, 1) : 0; }

void App::agent_dropped(const std::vector<std::filesystem::path>& files) {
    show_agent(true);
    agent().dropped(files);
}

std::string App::agent_state() const { return agent_ ? "{" + agent_->state() + "}" : "{}"; }

// For the runs that nobody sees: the words are written and sent, and the picture waits for the answer.
void App::agent_say(const std::string& words, double seconds) {
    show_agent(true);
    const auto wait = [&](double least, double most) {
        const auto from = GetTickCount64();
        const auto passed = [&] { return static_cast<double>(GetTickCount64() - from) / 1000; };
        while (passed() < least || (passed() < most && agent().busy())) {
            Sleep(20);
            agent().update();
            serve_door();
        }
    };
    wait(.5, 8);
    if (words.empty()) return;
    agent().type(words);
    if (seconds <= 0) return;
    agent().send();
    wait(1, seconds);
}

}  // namespace catalog
