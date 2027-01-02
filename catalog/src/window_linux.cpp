// The window on Linux: SDL tells of the keys, the mouse, the screens and the pads, on Wayland and on X11.
#include "app.hpp"
#include "door_linux.hpp"
#include "fall.hpp"
#include "hidden_run.hpp"

#include <SDL3/SDL.h>
#include <imgui_impl_sdl3.h>

#include <nlohmann/json.hpp>

#include "icon.h"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>

void SetWindowTextW(HWND window, const wchar_t* text) {
    const auto s = std::filesystem::path(text).u8string();
    SDL_SetWindowTitle(window, reinterpret_cast<const char*>(s.c_str()));
}
BOOL IsWindowVisible(HWND window) { return !(SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN); }
void FlashWindow(HWND window, BOOL) { SDL_FlashWindow(window, SDL_FLASH_BRIEFLY); }

namespace catalog {
namespace {

double seconds_now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

[[noreturn]] void refuse(const char* what) { throw std::runtime_error(std::string(what) + ": " + SDL_GetError()); }

// ---- the pad

const std::pair<const char*, SDL_GamepadButton> kPad[] = {
    {"pad a", SDL_GAMEPAD_BUTTON_SOUTH}, {"pad b", SDL_GAMEPAD_BUTTON_EAST}, {"pad x", SDL_GAMEPAD_BUTTON_WEST}, {"pad y", SDL_GAMEPAD_BUTTON_NORTH}, {"pad lb", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
    {"pad rb", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {"pad ls", SDL_GAMEPAD_BUTTON_LEFT_STICK}, {"pad rs", SDL_GAMEPAD_BUTTON_RIGHT_STICK}, {"pad start", SDL_GAMEPAD_BUTTON_START},
    {"pad back", SDL_GAMEPAD_BUTTON_BACK}, {"pad up", SDL_GAMEPAD_BUTTON_DPAD_UP}, {"pad down", SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {"pad left", SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {"pad right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT}};

struct Pads {   // SDL looks after them only while the game reads one: it wakes the program for every movement of theirs
    bool on = false;
    SDL_Gamepad* pad = nullptr;
    ULONGLONG read_at = 0;

    SDL_Gamepad* first() {
        read_at = GetTickCount64();
        if (!on) on = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        if (pad && !SDL_GamepadConnected(pad)) SDL_CloseGamepad(std::exchange(pad, nullptr));
        if (!pad) {
            int count = 0;
            if (SDL_JoystickID* all = SDL_GetGamepads(&count)) {
                if (count) pad = SDL_OpenGamepad(all[0]);
                SDL_free(all);
            }
        }
        return pad;
    }
    void rest() {
        if (!on || GetTickCount64() - read_at < 2000) return;
        if (pad) SDL_CloseGamepad(std::exchange(pad, nullptr));
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        on = false;
    }
} pads;

}  // namespace

// ---- the interface and its window

void App::open_window() {
    ImGui_ImplSDL3_InitForOther(window_);
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_Manual, nullptr, 0);   // they are for the game
}
void App::close_window() { ImGui_ImplSDL3_Shutdown(); }
void App::window_frame() {
    ImGui_ImplSDL3_NewFrame();
    auto& io = ImGui::GetIO();   // everything here is counted in pixels, also where the system counts in larger points
    int w = 0, h = 0;
    SDL_GetWindowSizeInPixels(window_, &w, &h);
    io.DisplaySize = {static_cast<float>(w), static_cast<float>(h)};
    io.DisplayFramebufferScale = {1, 1};
}

void App::fit_screen() {
    if (!window_ || full_ == covers_) return;
    covers_ = full_;
    SDL_SetWindowFullscreen(window_, full_);
}

Stand stand_of(HWND window, const Stand& before) {   // on Wayland no program knows where its window is: there it is its size that is kept
    const auto flags = SDL_GetWindowFlags(window);
    if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED)) return before;
    if (flags & SDL_WINDOW_MAXIMIZED) return {before.frame, true};
    int x = 0, y = 0, w = 0, h = 0;
    SDL_GetWindowPosition(window, &x, &y);
    SDL_GetWindowSize(window, &w, &h);
    return {{x, y, x + w, y + h}, false};
}

Stand App::stand() const { return framed_ = stand_of(window_, framed_); }

bool on_a_screen(const RECT& at) {
    const SDL_Rect wanted{at.left, at.top, at.right - at.left, at.bottom - at.top};
    int count = 0;
    bool found = false;
    SDL_DisplayID* all = SDL_GetDisplays(&count);
    for (int i = 0; i < count; ++i) {
        SDL_Rect screen;
        found = found || (SDL_GetDisplayBounds(all[i], &screen) && SDL_HasRectIntersection(&wanted, &screen));
    }
    SDL_free(all);
    return found;
}

// ---- playing

Input MovesRoom::keys_now() {
    static const std::pair<const char*, SDL_Scancode> kKeys[] = {
        {"shift", SDL_SCANCODE_LSHIFT}, {"shift", SDL_SCANCODE_RSHIFT}, {"ctrl", SDL_SCANCODE_LCTRL}, {"ctrl", SDL_SCANCODE_RCTRL}, {"alt", SDL_SCANCODE_LALT}, {"alt", SDL_SCANCODE_RALT},
        {"space", SDL_SCANCODE_SPACE}, {"tab", SDL_SCANCODE_TAB}, {"up", SDL_SCANCODE_UP}, {"down", SDL_SCANCODE_DOWN}, {"left", SDL_SCANCODE_LEFT}, {"right", SDL_SCANCODE_RIGHT}};
    static const std::pair<const char*, SDL_MouseButtonFlags> kMouse[] = {{"mouse left", SDL_BUTTON_LMASK}, {"mouse right", SDL_BUTTON_RMASK}, {"mouse middle", SDL_BUTTON_MMASK}};
    Input in;
    if (!window_ || !(SDL_GetWindowFlags(window_) & SDL_WINDOW_INPUT_FOCUS)) { hold_mouse(false); return in; }
    const bool* down = SDL_GetKeyboardState(nullptr);
    if (down[SDL_SCANCODE_ESCAPE]) hold_mouse(false);
    if (held_) {
        for (const char* c = "abcdefghijklmnopqrstuvwxyz0123456789"; *c; ++c)   // the key that writes the letter, whatever keyboard this is
            if (down[SDL_GetScancodeFromKey(static_cast<SDL_Keycode>(*c), nullptr)]) in.down.insert(std::string(1, *c));
        for (const auto& [name, key] : kKeys) if (down[key]) in.down.insert(name);
        const auto buttons = SDL_GetRelativeMouseState(&in.turn_x, &in.turn_y);
        for (const auto& [name, bit] : kMouse) if (buttons & bit) in.down.insert(name);
        const float pixels = SDL_GetWindowPixelDensity(window_);
        in.turn_x *= pixels;
        in.turn_y *= pixels;
        in.wheel = wheel_;
    }
    wheel_ = 0;
    if (auto* pad = pads.first()) {
        const auto value = [&](SDL_GamepadAxis which) { return SDL_GetGamepadAxis(pad, which) / 32767.f; };
        const auto axis = [&](SDL_GamepadAxis which) { const float x = std::clamp(value(which), -1.f, 1.f), a = std::abs(x); return a < .2f ? 0.f : std::copysign((a - .2f) / .8f, x); };
        in.stick[0] = axis(SDL_GAMEPAD_AXIS_LEFTX); in.stick[1] = -axis(SDL_GAMEPAD_AXIS_LEFTY);   // up is positive, as in the scripts
        in.stick[2] = axis(SDL_GAMEPAD_AXIS_RIGHTX); in.stick[3] = -axis(SDL_GAMEPAD_AXIS_RIGHTY);
        in.triggers[0] = value(SDL_GAMEPAD_AXIS_LEFT_TRIGGER); in.triggers[1] = value(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        for (const auto& [name, button] : kPad) if (SDL_GetGamepadButton(pad, button)) in.down.insert(name);
    }
    return in;
}

void MovesRoom::hold_mouse(bool on) {
    if (on == held_ || !window_) return;
    held_ = on;
    SDL_SetWindowRelativeMouseMode(window_, on);   // it puts the pointer back where it was
    SDL_GetRelativeMouseState(nullptr, nullptr);
}

// ---- the window

namespace {

struct Shell {
    SDL_Window* window = nullptr;
    std::unique_ptr<App> app;
    std::unique_ptr<gpu::Window> screen;
    int width = 0, height = 0;
    double last = 0;
    std::uint64_t frames = 0;

    ~Shell() {   // the pictures let go of the window, and the interface too, before it goes
        screen.reset();
        app.reset();
        if (window) SDL_DestroyWindow(window);
        SDL_Quit();
    }
    void size() {   // as large as the window is by now
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        if (!screen || w <= 0 || h <= 0 || (w == width && h == height)) return;
        width = w;
        height = h;
        screen->resize(w, h);
        app->wake();
    }
    void frame() {
        const double now = seconds_now();
        const float seconds = std::min(.1f, static_cast<float>(now - last));
        last = now;
        app->draw_frame(screen->picture(), width, height, seconds);
        const Tempo::In part(app->tempo(), Tempo::Present);
        screen->present(1);
        ++frames;
    }
};

// SDL waits for the window system only. This thread waits for everything else the program listens to, and for the moment the next
// picture is due, which SDL counts in whole milliseconds; an event in SDL's queue then says that there was something.
class Ear {
public:
    Ear() : event_(SDL_RegisterEvents(1)), again_(CreateEventW(nullptr, FALSE, FALSE, nullptr)), thread_([this] { listen(); }) {}
    ~Ear() {
        {
            const std::lock_guard lock(lock_);
            end_ = true;
            SetEvent(again_);
        }
        thread_.join();
        CloseHandle(again_);
    }
    Uint32 event() const { return event_; }
    void listen_for(const std::vector<HANDLE>& handles, double until) {   // the first of them ends it; until 0: no moment
        const std::lock_guard lock(lock_);
        handles_ = handles;
        until_ = until;
        ++asked_;
        SetEvent(again_);
    }

private:
    void listen() {
        std::uint64_t mine = 0;
        for (;;) {
            std::vector<pollfd> all;
            double until = 0;
            {
                const std::lock_guard lock(lock_);
                if (end_) return;
                ResetEvent(again_);
                all.push_back({again_, POLLIN, 0});
                if (mine != asked_) {
                    mine = asked_;
                    for (const auto h : handles_) all.push_back({h, POLLIN, 0});
                    until = until_;
                }
            }
            timespec left{};
            if (until > 0) {
                const auto n = static_cast<long long>(std::max(0., until - seconds_now()) * 1e9);
                left = {static_cast<time_t>(n / 1'000'000'000), static_cast<long>(n % 1'000'000'000)};
            }
            ppoll(all.data(), all.size(), until > 0 ? &left : nullptr, nullptr);
            if (all[0].revents) continue;   // there is something new to listen for
            SDL_Event e{};
            e.type = event_;
            SDL_PushEvent(&e);
        }
    }
    const Uint32 event_;
    const HANDLE again_;
    std::mutex lock_;
    std::vector<HANDLE> handles_;
    double until_ = 0;
    std::uint64_t asked_ = 0;
    bool end_ = false;
    std::thread thread_;
};

void set_icon(SDL_Window* window) {   // the largest picture in the file, which holds PNGs
    const auto number = [](std::size_t at, int bytes) { std::uint32_t n = 0; std::memcpy(&n, kIcon + at, bytes); return n; };
    std::size_t best = 0;
    for (std::size_t i = 0; i < number(4, 2); ++i) if (const std::size_t at = 6 + 16 * i; !best || number(at + 8, 4) > number(best + 8, 4)) best = at;
    auto icon = read_picture(kIcon + number(best + 12, 4), number(best + 8, 4));
    if (SDL_Surface* s = SDL_CreateSurfaceFrom(icon.width, icon.height, SDL_PIXELFORMAT_RGBA32, icon.rgba.data(), icon.width * 4)) {
        SDL_SetWindowIcon(window, s);
        SDL_DestroySurface(s);
    }
}

// Wayland tells no program that its window is minimised, and has no word to bring it back: a window that is shown anew comes back, and to the front.
void come_forward(SDL_Window* window, const std::string& leave) {
    if (const char* system = SDL_GetCurrentVideoDriver(); system && !std::strcmp(system, "wayland")) {
        if (!leave.empty()) SDL_setenv_unsafe("XDG_ACTIVATION_TOKEN", leave.c_str(), 1);   // SDL shows the window with it, and forgets it
        SDL_HideWindow(window);
        SDL_ShowWindow(window);
    } else {
        if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window);   // and not one that fills the screen
        SDL_RaiseWindow(window);
    }
}

}  // namespace

void show_error(const char* title, const char* text) {
    std::fprintf(stderr, "UzCatalog: %s\n", text);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, text, nullptr);
}

int run_window(const std::filesystem::path& root, const std::string& wanted, double hidden_seconds, const std::filesystem::path& report, std::optional<Tab> tab, const std::string& moves, bool tour, const std::string& crash_test, std::optional<Mode> looks, std::pair<int, int> wanted_size, const std::string& wanted_clip, const std::vector<float>& eye, const Filming& film, bool controlled) {
    const bool hidden = hidden_seconds > 0;   // the same program with a window that is never shown, to measure it
    Door door;
    if (!hidden && !door.open(wanted.ends_with(".glb") ? std::filesystem::absolute(wide(wanted)).string() : wanted)) return 0;
    SDL_SetAppMetadata("UzCatalog", nullptr, "uzcatalog");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    SDL_SetHint(SDL_HINT_MOUSE_RELATIVE_SYSTEM_SCALE, "1");   // in the game the mouse is as fast as everywhere
    if (!SDL_Init(SDL_INIT_VIDEO)) refuse("there is no screen to open a window on");
    Shell shell;
    const auto choices = root / "Pipeline/panel/cache/view.json";
    const auto stood = hidden ? std::nullopt : kept_stand(choices);
    float x = 0, y = 0;
    SDL_GetGlobalMouseState(&x, &y);
    const SDL_Point cursor{static_cast<int>(x), static_cast<int>(y)};
    SDL_DisplayID screen = SDL_GetDisplayForPoint(&cursor);
    if (!screen) screen = SDL_GetPrimaryDisplay();
    SDL_Rect area{0, 0, 1280, 800};
    SDL_GetDisplayUsableBounds(screen, &area);
    const int middle = static_cast<int>(SDL_WINDOWPOS_CENTERED_DISPLAY(screen));
    SDL_Rect at{middle, middle, area.w * 85 / 100, area.h * 88 / 100};
    if (stood) {
        const RECT& f = stood->frame;
        at = {f.left, f.top, f.right - f.left, f.bottom - f.top};
    }
    if (hidden && wanted_size.first > 0) at.w = wanted_size.first, at.h = wanted_size.second;
    shell.window = SDL_CreateWindow("UzCatalog", at.w, at.h, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (!shell.window) refuse("the window could not be made");
    SDL_SetWindowPosition(shell.window, at.x, at.y);
    if (!hidden) SDL_SetWindowMinimumSize(shell.window, std::min(960, area.w), std::min(560, area.h));
    set_icon(shell.window);
    shell.app = std::make_unique<App>(root, shell.window, SDL_GetWindowDisplayScale(shell.window));

    auto& app = *shell.app;
    const auto& rhi = app.renderer().device()->rhi();
    const std::string card_name = rhi.GetAdapterName(), card_api = rhi.GetFeatureLevel();
    SDL_GetWindowSizeInPixels(shell.window, &shell.width, &shell.height);
    shell.screen = std::make_unique<gpu::Window>(*app.renderer().device(), shell.window, shell.width, shell.height);
    shell.last = seconds_now();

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
    if (!moves.empty()) {
        app.show_area("Players");
        app.show_moves(true);
        app.moves().start_with(moves);
    }
    if (!hidden) app.tell_fall(fall::untold(root / "Pipeline/panel/cache/crash"));
    app.start_helpers();
    shell.frame();
    if (then != std::string::npos) {
        for (int i = 0; i < 60 || !app.settled(); ++i) {
            app.poll();
            shell.frame();
        }
        app.open(wanted.substr(then + 1));
    }
    if (!crash_test.empty()) app.crash_test(crash_test);
    if (!hidden) {
        app.stand();   // its frame, before it fills the screen
        if (stood && stood->maximised) SDL_MaximizeWindow(shell.window);
        SDL_ShowWindow(shell.window);
        shell.frame();
    }
    std::pair<Stand, std::string> kept_as;

    Ear ear;
    SDL_DisplayID paced = 0;    // the screen the pace was made for: the window can be dragged to another one
    int hertz = 0;
    Pace pace;
    double due = 0;             // when the next picture may be drawn

    std::optional<HiddenRun> run;
    if (hidden) run.emplace(app, hidden_seconds, tour, wanted_clip, eye, film);
    for (;;) {
        if (const auto on = SDL_GetDisplayForWindow(shell.window); on && on != paced) {
            paced = on;
            const auto* mode = SDL_GetCurrentDisplayMode(on);
            hertz = mode ? static_cast<int>(std::lround(mode->refresh_rate)) : 0;
            pace = pace_of(hertz ? hertz : kFps);
        }
        if (hidden && !run->turn(shell.frames)) break;
        const bool unseen = hidden ? run->unseen() : (SDL_GetWindowFlags(shell.window) & (SDL_WINDOW_MINIMIZED | SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED)) != 0;
        const bool draw = !unseen && (app.wants_frame() || app.moving() || app.signs());
        if (unseen) app.sounds().hush();   // nothing is heard of what nobody sees
        DWORD wait = app.next_deadline();
        if (unseen && (app.moving() || app.signs()) && !hidden) wait = std::min<DWORD>(wait, 500);
        if (hidden) wait = std::min<DWORD>(wait, 1000);
        if (!draw || seconds_now() < due) {   // Present waits for the screen; the ear holds the pace when it does not
            auto handles = app.handles();
            if (!hidden) handles.push_back(door.handle());
            ear.listen_for(handles, draw ? due : 0);
            SDL_WaitEventTimeout(nullptr, wait == INFINITE ? -1 : static_cast<Sint32>(std::min<DWORD>(wait, 1u << 30)));
        }
        const float pixels = SDL_GetWindowPixelDensity(shell.window);
        for (SDL_Event e; SDL_PollEvent(&e);) {
            if (e.type == SDL_EVENT_QUIT) return 0;
            if (e.type == ear.event()) continue;
            app.wake();
            if (e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) app.set_scale(SDL_GetWindowDisplayScale(shell.window));
            if (e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN && app.in_full()) app.full_screen(false);   // by the system's own keys
            if (e.type == SDL_EVENT_MOUSE_MOTION) {
                if (SDL_GetWindowRelativeMouseMode(shell.window)) continue;   // it turns the camera, and points at nothing
                e.motion.x *= pixels;
                e.motion.y *= pixels;
            }
            if (e.type == SDL_EVENT_DROP_FILE && std::string_view(e.drop.data).ends_with(".glb")) app.open(e.drop.data);   // a file from the file manager
            ImGui_ImplSDL3_ProcessEvent(&e);
        }
        pads.rest();
        if (const auto knock = door.knocked()) {
            come_forward(shell.window, knock->leave);
            if (!knock->model.empty()) try { app.open(knock->model); } catch (const std::exception&) {}   // not in the list: what is open stays
        }
        shell.size();
        app.poll();
        if (!hidden)   // at once, not when it closes: a program that is ended from outside does not get to that
            if (std::pair now{app.stand(), app.open_id()}; now != kept_as) {
                kept_as = std::move(now);
                app.keep_stand();
            }
        const bool drew = draw && seconds_now() >= due - .0003;
        if (drew) {
            shell.frame();
            due = std::max(due + pace.seconds * (pace.even ? .99 : 1), shell.last + pace.seconds * (pace.even ? .9 : .75));   // a late picture does not make the next ones late too; .99: Present holds the pace, or on a screen where it does not, the clock
        }
        app.tempo().turned(drew, !unseen && (app.moving() || app.signs()));
    }
    run->end_film([&] { shell.frame(); });
    std::ofstream(report) << nlohmann::json{{"screen_hz", hertz}, {"window", {shell.width, shell.height}}, {"card", card_name}, {"api", card_api}, {"process", GetCurrentProcessId()},
                                           {"model_on_screen_s", run->model_ready}, {"phases_from_s", run->measured_from}, {"phases", run->phases}}.dump(1);
    return 0;
}

}  // namespace catalog
