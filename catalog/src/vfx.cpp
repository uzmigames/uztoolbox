#include "renderer.hpp"
#include "renderer_tools.hpp"
#include "vfx.hpp"

#include "../third_party/uzvfx/uzvfx_live.h"
#include "shaders/PSVfxDepth.hpp"
#include "shaders/PSVfxFar.hpp"
#include "shaders/PSVfxFilm.hpp"
#include "shaders/PSVfxLight.hpp"
#include "shaders/PSVfxPicture.hpp"
#include "shaders/PSVfxRoom.hpp"
#include "shaders/PSVfxStudio.hpp"
#include "shaders/VSVfx.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <string>

using DirectX::XMFLOAT3;
using DirectX::XMFLOAT4;
using namespace DirectX;

namespace catalog {
namespace fs = std::filesystem;
namespace {

struct Library {   // loaded once and kept: a second effect opens at once
#define UZVFX_CALLS(X) X(version) X(problem) X(open) X(close) X(about) X(advance) X(seek) X(time) X(lamps) X(draw) X(show) X(first_view) X(forget) X(cost)
#define X(name) decltype(&uzvfx_live_##name) name = nullptr;
    UZVFX_CALLS(X)
#undef X
    explicit Library(const fs::path& folder) {
#ifdef _WIN32
        const auto file = folder / "uzvfx-live.dll";
        const HMODULE at = LoadLibraryExW(file.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!at) throw std::runtime_error("effects cannot be shown: " + file.string() + " cannot be loaded");
#define X(call) call = reinterpret_cast<decltype(call)>(reinterpret_cast<void*>(GetProcAddress(at, "uzvfx_live_" #call)));   \
        if (!call) throw std::runtime_error("effects cannot be shown: uzvfx-live.dll has no " #call);
        UZVFX_CALLS(X)
#undef X
#endif
        if (version() != UZVFX_LIVE_VERSION) throw std::runtime_error("effects cannot be shown: uzvfx-live.dll is of another version");
    }
};

const Library& library(const fs::path& root) {
    static const Library made(effect_library(root));
    return made;
}

struct Lamp { XMFLOAT3 position; float radius; XMFLOAT3 colour; float unused; };
struct Sight {   // of vfx.hlsl
    XMFLOAT3 eye; float reach;
    XMFLOAT3 right; float half_width;
    XMFLOAT3 up; float half_height;
    XMFLOAT3 forward; float model;
    float width, height, lamps, floored;
    XMFLOAT3 middle; float ground;
    XMFLOAT3 edge; float hue;
    float perspective, planes[2], unused;
    Lamp lamp[8];
};
static_assert(sizeof(Lamp) == sizeof(uzvfx_live_lamp));

struct Shared {
    gpu::Ref<gpu::Texture> texture;
    gpu::Ref<gpu::View> rtv, srv;
    void* handle = nullptr;
};

void copy(float (&to)[3], const XMFLOAT3& from) { to[0] = from.x; to[1] = from.y; to[2] = from.z; }

}  // namespace

#ifdef _WIN32
fs::path effect_library(const fs::path& root) {
    std::wstring self(32768, L'\0');
    self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
    for (const auto& folder : {fs::path(self).parent_path() / "vfx", root.parent_path() / "UzVFX/zig-out/bin"}) {
        std::error_code none;
        if (fs::exists(folder / "uzvfx-live.dll", none)) return folder;
    }
    return {};
}
#else   // UzVFX makes this library for Direct3D only: here no effect is opened
fs::path effect_library(const fs::path&) { return {}; }
#endif

// The library works for one thread at a time. Nobody waits long for the other: the open effect is closed before the next one is read.
std::recursive_mutex library_lock;
using Hold = std::lock_guard<std::recursive_mutex>;

struct OpenedEffect {
    const Library& calls;
    uzvfx_live* effect = nullptr;
    uzvfx_live_info info{};
    explicit OpenedEffect(const Library& l) : calls(l) {}
    OpenedEffect(const OpenedEffect&) = delete;
    OpenedEffect& operator=(const OpenedEffect&) = delete;
    ~OpenedEffect() {
        const Hold hold(library_lock);
        if (effect) calls.close(effect);
    }
};

std::shared_ptr<OpenedEffect> read_effect(const fs::path& root, const fs::path& file, std::uint64_t card) {
    const Hold hold(library_lock);
    if (effect_library(root).empty()) throw std::runtime_error("effects cannot be shown: there is no uzvfx-live.dll");
    const auto made = std::make_shared<OpenedEffect>(library(root));
    const auto name = file.u8string();
    made->effect = made->calls.open(reinterpret_cast<const char*>(name.c_str()), card);
    if (!made->effect) throw std::runtime_error(std::string("the effect cannot be shown: ") + made->calls.problem());
    made->calls.about(made->effect, &made->info);
    return made;
}

struct LiveEffect::Inside {
    gpu::Device& device;
    std::shared_ptr<OpenedEffect> opened;
    const Library& calls;
    uzvfx_live* effect;
    const uzvfx_live_info& info;
    std::uint64_t pictures = 0;
    Shared color, depth, result;
    Shared stage, film;     // only ours: the empty studio, and what its film saw
    const Shared* last = &result;
    int width = 0, height = 0;
    bool linear = false;
    gpu::Ref<gpu::Shader> vs, ps_depth, ps_picture, ps_far, ps_studio, ps_light, ps_room, ps_film;
    gpu::Ref<gpu::Buffer> seen;
    double card = 0, wait = 0;

    Inside(gpu::Device& d, std::shared_ptr<OpenedEffect> o) : device(d), opened(std::move(o)), calls(opened->calls), effect(opened->effect), info(opened->info) {}
    ~Inside() { let_go(); }
    void let_go() {
        const Hold hold(library_lock);
        calls.forget();
        for (auto* s : {&color, &depth, &result, &stage, &film}) {
#ifdef _WIN32
            if (s->handle) CloseHandle(s->handle);
#endif
            *s = {};
        }
        width = height = 0;
    }
    void ready(int w, int h) {
        auto& context = device.context();
        context.no_targets();
        context.no_resources(0, 3);
        context.layout(nullptr);
        context.topology(gpu::Topology::TriangleStrip);
        context.vertex_shader(vs);
        context.constants(0, {seen});
        context.raster({.cullMode = gpu::RHICullMode::None});
        gpu::Depth off;
        off.depthEnable = off.depthWrite = false;
        context.depth(off);
        context.blend({});
        context.viewport(w, h);
    }
    void pass(gpu::Shader* ps, const Shared& to, std::initializer_list<gpu::View*> from) {
        auto& context = device.context();
        context.no_targets();
        context.no_resources(0, 3);
        context.targets(to.rtv);
        context.resources(0, from);
        context.pixel_shader(ps);
        context.draw(4);
    }
    void resize(int w, int h, bool light = false) {   // light: as it is before the film
        last = light ? &film : &result;
        if (w == width && h == height && light == linear) return;
        let_go();
        const auto make = [&](Shared& s, gpu::Format format, const char* name, bool both = true) {
            uz::RHITextureDesc d;
            d.width = static_cast<std::uint32_t>(w);
            d.height = static_cast<std::uint32_t>(h);
            d.format = format;
            d.usage = gpu::Usage::RenderTarget | gpu::Usage::ShaderResource;
            d.shared = both;
            d.debugName = name;
            s.texture = device.texture(d);
            s.rtv = device.view(s.texture, gpu::Usage::RenderTarget);
            s.srv = device.view(s.texture, gpu::Usage::ShaderResource);
            if (both) s.handle = device.share(s.texture);
        };
        const auto colours = light ? gpu::Format::RGBA16Float : gpu::Format::RGBA8Unorm;
        make(color, colours, "a picture for an effect");
        make(depth, gpu::Format::R32Float, "the distances for an effect");
        make(result, colours, "a picture with an effect");
        if (light) {
            make(stage, gpu::Format::RGBA8Unorm, "a studio for an effect", false);
            make(film, gpu::Format::RGBA8Unorm, "an effect on film", false);
        }
        linear = light;
        width = w;
        height = h;
    }
};

LiveEffect::LiveEffect(gpu::Device& device, std::shared_ptr<OpenedEffect> opened) {
    in_ = std::make_unique<Inside>(device, std::move(opened));
    in_->vs = device.shader(shader_VSVfx, uz::RHIShaderStages::Vertex, "VSVfx");
    in_->ps_depth = device.shader(shader_PSVfxDepth, uz::RHIShaderStages::Pixel, "PSVfxDepth");
    in_->ps_picture = device.shader(shader_PSVfxPicture, uz::RHIShaderStages::Pixel, "PSVfxPicture");
    in_->ps_far = device.shader(shader_PSVfxFar, uz::RHIShaderStages::Pixel, "PSVfxFar");
    in_->ps_studio = device.shader(shader_PSVfxStudio, uz::RHIShaderStages::Pixel, "PSVfxStudio");
    in_->ps_light = device.shader(shader_PSVfxLight, uz::RHIShaderStages::Pixel, "PSVfxLight");
    in_->ps_room = device.shader(shader_PSVfxRoom, uz::RHIShaderStages::Pixel, "PSVfxRoom");
    in_->ps_film = device.shader(shader_PSVfxFilm, uz::RHIShaderStages::Pixel, "PSVfxFilm");
    in_->seen = device.constants(sizeof(Sight));
}

LiveEffect::~LiveEffect() = default;

double LiveEffect::seconds() const { return in_->info.seconds; }
double LiveEffect::loop() const { return in_->info.loop_seconds; }
double LiveEffect::time() const { const Hold hold(library_lock); return in_->calls.time(in_->effect); }
void LiveEffect::seek(double to) { const Hold hold(library_lock); in_->calls.seek(in_->effect, to); }
void LiveEffect::advance(double by) {
    if (!playing) return;
    const Hold hold(library_lock);
    in_->calls.advance(in_->effect, by * speed, again);
    if (!again && !loop() && time() >= seconds()) playing = false;
}
XMFLOAT3 LiveEffect::low() const { return {at.x + in_->info.low[0], at.y + in_->info.low[1], at.z + in_->info.low[2]}; }
XMFLOAT3 LiveEffect::high() const { return {at.x + in_->info.high[0], at.y + in_->info.high[1], at.z + in_->info.high[2]}; }
const gpu::Ref<gpu::Texture>& LiveEffect::drawn() const { return in_->last->texture; }
double LiveEffect::card_ms() const { return in_->card; }
std::uint64_t LiveEffect::pictures() const { return in_->pictures; }
double LiveEffect::wait_ms() const { return in_->wait; }
std::pair<double, double> LiveEffect::usual_ms() const {
    if (counted_.empty()) return {};
    std::vector<double> card, wait;
    for (const auto& [c, w] : counted_) { card.push_back(c); wait.push_back(w); }
    const auto middle = [](std::vector<double>& v) { std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end()); return v[v.size() / 2]; };
    return {middle(card), middle(wait)};
}
void LiveEffect::look_from(Camera& camera) const {
    constexpr float kAspect = 1.6f;   // about that of the middle of our window; in a narrower one all of it is still seen
    uzvfx_live_picture p{};
    float target[3];
    { const Hold hold(library_lock); in_->calls.first_view(in_->effect, kAspect, &p, target); }
    camera = {};
    camera.target = {at.x + target[0], at.y + target[1], at.z + target[2]};
    camera.yaw = std::atan2(-p.forward[0], -p.forward[2]);
    camera.pitch = std::asin(std::clamp(-p.forward[1], -1.f, 1.f));
    camera.perspective = true;
    camera.field = p.half_height;
    const float to[3] = {target[0] - p.eye[0], target[1] - p.eye[1], target[2] - p.eye[2]};
    camera.half_height = std::max(1e-3f, std::hypot(to[0], to[1], to[2]) * p.half_height / 1.2f);   // Camera::extent shows 1.2 times as much with a perspective
    camera.half_width = camera.half_height * kAspect;
}

gpu::View* LiveEffect::finish(bool done, double since) {
    auto& in = *in_;
    if (!done) throw std::runtime_error(std::string("the effect cannot be drawn: ") + in.calls.problem());
    in.wait = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count() - since;
    in.card = in.calls.cost();
    ++in.pictures;
    return in.result.srv;
}

gpu::View* LiveEffect::alone(const EffectView& view) {
    const Hold hold(library_lock);
    auto& in = *in_;
    in.resize(view.width, view.height);
    uzvfx_live_picture p{};
    p.width = static_cast<std::uint32_t>(view.width);
    p.height = static_cast<std::uint32_t>(view.height);
    copy(p.eye, {view.eye.x - at.x, view.eye.y - at.y, view.eye.z - at.z}); copy(p.right, view.right); copy(p.up, view.up); copy(p.forward, view.forward);
    p.half_width = view.half_width;
    p.half_height = view.half_height;
    p.perspective = 1;
    p.glow = glow;
    const double start = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    in.device.context().hand_over({in.result.texture});
    return finish(in.calls.show(in.effect, &p, 0, in.result.handle) != 0, start);
}

gpu::View* LiveEffect::over(gpu::View* picture, gpu::View* depth, const EffectView& view) {
    const Hold hold(library_lock);
    auto& in = *in_;
    auto& context = in.device.context();
    in.resize(view.width, view.height);

    Sight s{};
    s.eye = view.eye; s.reach = view.reach;
    s.right = view.right; s.half_width = view.half_width;
    s.up = view.up; s.half_height = view.half_height;
    s.forward = view.forward;
    s.width = static_cast<float>(view.width); s.height = static_cast<float>(view.height);
    s.lamps = lamps ? static_cast<float>(in.calls.lamps(in.effect, reinterpret_cast<uzvfx_live_lamp*>(s.lamp), static_cast<std::uint32_t>(std::size(s.lamp)))) : 0;
    for (auto& l : s.lamp) l.position = {l.position.x + at.x, l.position.y + at.y, l.position.z + at.z};
    context.write(in.seen, &s, sizeof s);

    const auto pass = [&](gpu::Shader* ps, const Shared& to, std::initializer_list<gpu::View*> from) {
        context.targets(to.rtv);
        context.resources(0, from);
        context.pixel_shader(ps);
        context.draw(4);
    };
    context.no_targets();
    context.no_resources(0, 3);
    context.layout(nullptr);
    context.topology(gpu::Topology::TriangleStrip);
    context.vertex_shader(in.vs);
    context.constants(0, {in.seen});
    context.raster({.cullMode = gpu::RHICullMode::None});
    gpu::Depth off;
    off.depthEnable = off.depthWrite = false;
    context.depth(off);
    context.blend({});
    context.viewport(view.width, view.height);
    pass(in.ps_depth, in.depth, {picture, depth, nullptr});
    pass(in.ps_picture, in.color, {picture, depth, in.depth.srv});
    context.no_targets();
    context.no_resources(0, 3);

    uzvfx_live_picture p{};
    p.width = static_cast<std::uint32_t>(view.width);
    p.height = static_cast<std::uint32_t>(view.height);
    copy(p.eye, {view.eye.x - at.x, view.eye.y - at.y, view.eye.z - at.z}); copy(p.right, view.right); copy(p.up, view.up); copy(p.forward, view.forward);
    p.half_width = view.half_width;
    p.half_height = view.half_height;
    copy(p.sky, {.45f, .45f, .47f});   // about as bright as what stands beside it
    copy(p.ground, {.20f, .20f, .20f});
    copy(p.key, {.75f, .74f, .72f});
    copy(p.to_key, {.707f * view.up.x - .703f * view.forward.x, .707f * view.up.y - .703f * view.forward.y, .707f * view.up.z - .703f * view.forward.z});   // the key of the studio stands over the viewer
    p.glow = glow;

    const double start = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    context.hand_over({in.color.texture, in.depth.texture, in.result.texture});
    return finish(in.calls.draw(in.effect, &p, in.color.handle, in.depth.handle, in.result.handle) != 0, start);
}

// What of the lamps of a studio falls on smoke and stones, in the words of the library: one that comes from somewhere, and what comes from above and from below. A lamp of power 1 gives a white surface 1 / pi.
static void light_by(const Studio& studio, const EffectView& view, uzvfx_live_picture& p) {
    const Studio::Lamp* key = nullptr;
    for (const auto& l : studio.lamps) if (!l.whole && (!key || l.power > key->power)) key = &l;
    const auto add = [&](float (&to)[3], const XMFLOAT3& colour, float much) {
        to[0] += colour.x * much; to[1] += colour.y * much; to[2] += colour.z * much;
    };
    const float unit = studio.exposure / XM_PI;
    for (const auto& l : studio.lamps) {
        if (&l == key) continue;
        add(p.sky, l.colour, l.power * unit * (l.whole ? 1.f : .25f));   // one that stands somewhere gives a quarter of itself, over all sides
        add(p.ground, l.colour, l.power * unit * (l.whole ? std::clamp(.5f - .5f * l.low, .1f, 1.f) * .5f : .1f));
    }
    for (auto* to : {&p.sky, &p.ground}) add(*to, {1, 1, 1}, studio.around * studio.exposure);
    if (!key) return;
    add(p.key, key->colour, key->power * unit);
    const auto to = XMVector3Normalize(XMLoadFloat3(&key->at));
    const float x = XMVectorGetX(to), y = XMVectorGetY(to), z = -XMVectorGetZ(to);   // seen from the camera, and `forward` goes away from it
    copy(p.to_key, {x * view.right.x + y * view.up.x + z * view.forward.x, x * view.right.y + y * view.up.y + z * view.forward.y, x * view.right.z + y * view.up.z + z * view.forward.z});
}

gpu::View* LiveEffect::within(gpu::View* light, gpu::View* depth, const EffectView& view, const EffectLight& by) {
    const Hold hold(library_lock);
    auto& in = *in_;
    auto& context = in.device.context();
    in.resize(view.width, view.height, true);
    in.last = &in.result;

    Sight s{};
    s.eye = view.eye; s.reach = view.reach;
    s.right = view.right; s.half_width = view.half_width;
    s.up = view.up; s.half_height = view.half_height;
    s.forward = view.forward; s.model = 1;
    s.width = static_cast<float>(view.width); s.height = static_cast<float>(view.height);
    s.perspective = view.perspective ? 1.f : 0.f;
    s.planes[0] = view.near_plane; s.planes[1] = view.far_plane;
    s.lamps = lamps ? static_cast<float>(in.calls.lamps(in.effect, reinterpret_cast<uzvfx_live_lamp*>(s.lamp), static_cast<std::uint32_t>(std::size(s.lamp)))) : 0;
    // The library knows a place and no turn: it is shown the camera and the light as the effect sees them, turned back.
    const auto turned = [](const XMFLOAT3& v, float by) { return XMFLOAT3{v.x * std::cos(by) + v.z * std::sin(by), v.y, v.z * std::cos(by) - v.x * std::sin(by)}; };
    for (auto& l : s.lamp) {
        const auto p = turned(l.position, turn);
        l.position = {p.x + at.x, p.y + at.y, p.z + at.z};
    }
    context.write(in.seen, &s, sizeof s);
    in.ready(view.width, view.height);
    in.pass(in.ps_far, in.depth, {light, depth});
    in.pass(in.ps_room, in.color, {light, nullptr, in.depth.srv});
    context.no_targets();
    context.no_resources(0, 3);

    uzvfx_live_picture p{};
    p.width = static_cast<std::uint32_t>(view.width);
    p.height = static_cast<std::uint32_t>(view.height);
    copy(p.eye, turned({view.eye.x - at.x, view.eye.y - at.y, view.eye.z - at.z}, -turn));
    copy(p.right, turned(view.right, -turn)); copy(p.up, turned(view.up, -turn)); copy(p.forward, turned(view.forward, -turn));
    p.half_width = view.half_width;
    p.half_height = view.half_height;
    p.perspective = view.perspective ? 1 : 0;
    p.glow = glow;
    p.linear = 1;
    copy(p.key, by.key); copy(p.to_key, turned(by.to_key, -turn)); copy(p.sky, by.sky); copy(p.ground, by.ground);

    const double start = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    context.hand_over({in.color.texture, in.depth.texture, in.result.texture});
    return finish(in.calls.draw(in.effect, &p, in.color.handle, in.depth.handle, in.result.handle) != 0, start);
}

gpu::View* LiveEffect::filmed(gpu::View* picture, gpu::View* depth, const EffectView& view, const Studio& studio) {
    const Hold hold(library_lock);
    auto& in = *in_;
    auto& context = in.device.context();
    in.resize(view.width, view.height, true);

    Sight s{};
    s.eye = view.eye; s.reach = view.reach;
    s.right = view.right; s.half_width = view.half_width;
    s.up = view.up; s.half_height = view.half_height;
    s.forward = view.forward; s.model = picture ? 1.f : 0.f;
    s.width = static_cast<float>(view.width); s.height = static_cast<float>(view.height);
    s.floored = 1; s.ground = view.floor;
    s.middle = studio.middle; s.edge = studio.edge; s.hue = studio.hue;
    s.perspective = view.perspective ? 1.f : 0.f;
    s.lamps = lamps ? static_cast<float>(in.calls.lamps(in.effect, reinterpret_cast<uzvfx_live_lamp*>(s.lamp), static_cast<std::uint32_t>(std::size(s.lamp)))) : 0;
    for (auto& l : s.lamp) l.position = {l.position.x + at.x, l.position.y + at.y, l.position.z + at.z};
    context.write(in.seen, &s, sizeof s);

    const auto ready = [&] { in.ready(view.width, view.height); };
    const auto pass = [&](gpu::Shader* ps, const Shared& to, std::initializer_list<gpu::View*> from) { in.pass(ps, to, from); };
    ready();
    if (!picture) {
        pass(in.ps_studio, in.stage, {});
        picture = in.stage.srv;
    }
    pass(in.ps_far, in.depth, {picture, depth});
    pass(in.ps_light, in.color, {picture, nullptr, in.depth.srv});
    context.no_targets();
    context.no_resources(0, 3);

    uzvfx_live_picture p{};
    p.width = static_cast<std::uint32_t>(view.width);
    p.height = static_cast<std::uint32_t>(view.height);
    copy(p.eye, {view.eye.x - at.x, view.eye.y - at.y, view.eye.z - at.z}); copy(p.right, view.right); copy(p.up, view.up); copy(p.forward, view.forward);
    p.half_width = view.half_width;
    p.half_height = view.half_height;
    p.perspective = view.perspective ? 1 : 0;
    p.glow = glow;
    p.linear = 1;
    light_by(studio, view, p);

    const double start = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    context.hand_over({in.color.texture, in.depth.texture, in.result.texture});
    finish(in.calls.draw(in.effect, &p, in.color.handle, in.depth.handle, in.result.handle) != 0, start);

    ready();
    pass(in.ps_film, in.film, {picture, in.color.srv, in.result.srv});
    context.no_targets();
    context.no_resources(0, 3);
    return in.film.srv;
}

// The end of a picture in the studio: the camera of draw() in the words of the effect.
gpu::View* Renderer::with_effect(const View& view, const Canvas& canvas, gpu::View* shown, int full_width, int full_height) {
    if (view.mode == Mode::Uv) return shown;
    const float aspect = static_cast<float>(full_width) / full_height;
    if (!loaded_) {   // alone it stands on the stage of UzVFX, seen with a perspective; in the cinematic studio with the same camera
        const auto back = camera_direction(view.camera);
        EffectView e;
        e.width = full_width;
        e.height = full_height;
        XMStoreFloat3(&e.eye, XMLoadFloat3(&view.camera.target) + XMLoadFloat3(&back) * view.camera.away(aspect));
        XMStoreFloat3(&e.right, to_world(view.camera, 1, 0, 0));
        XMStoreFloat3(&e.up, to_world(view.camera, 0, 1, 0));
        e.forward = {-back.x, -back.y, -back.z};
        e.half_height = view.camera.field;
        e.half_width = e.half_height * aspect;
        const bool film = view.mode == Mode::Cinematic;
        e.perspective = true;
        e.floor = effect->at.y;
        auto* stage = film ? effect->filmed(nullptr, nullptr, e, studio ? *studio : studio_for({})) : effect->alone(e);
        shown_ = effect->drawn();
        return stage;
    }
    const Box box = shown_box(view);
    const float radius = std::max({box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z, 1e-3f}) / 2;
    const auto target = XMLoadFloat3(&view.camera.target), centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2;
    const float reach = radius * 6 + XMVectorGetX(XMVector3Length(target - centre));
    const auto back = camera_direction(view.camera);
    EffectView e;
    e.width = full_width;
    e.height = full_height;
    XMStoreFloat3(&e.eye, target + XMLoadFloat3(&back) * reach);
    XMStoreFloat3(&e.right, to_world(view.camera, 1, 0, 0));
    XMStoreFloat3(&e.up, to_world(view.camera, 0, 1, 0));
    e.forward = {-back.x, -back.y, -back.z};
    e.half_height = view.camera.extent(aspect);
    e.half_width = e.half_height * aspect;
    e.reach = reach * 2;
    e.floor = box.lo.y;
    auto* with = in_portrait_ ? effect->filmed(shown, canvas.depth_srv, e, *studio) : effect->over(shown, canvas.depth_srv, e);
    shown_ = effect->drawn();
    return with;
}

}  // namespace catalog
