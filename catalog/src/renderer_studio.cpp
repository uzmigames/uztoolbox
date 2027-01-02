// A portrait as a photographer lights it: large soft panels, strips behind the shoulders and a dim surround. Each is taken apart into many small lamps; every one of them has a shadow of its own, and what
// they give is added up in linear light, round by round: a round has some lamps of every panel and is as bright as all of them together, so a picture that moves can do with one round and gets softer, not
// brighter, when it stands still. So shadows are soft, softer the farther away what throws them, corners are dark by themselves, and what shines mirrors the whole panel. The tone curve and the
// background come last. A way of its own: Renderer::draw() without a studio does not know of it.
#include "fall.hpp"
#include "renderer_tools.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

using namespace DirectX;

namespace catalog {
namespace {

constexpr int kShadowSize = 2048;
constexpr int kSoftEnough = 12;   // rounds over which a picture at rest comes in over that of the motion before it, about a third of a second: at first its shadows are hard
constexpr gpu::Blend more_{true, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::One, gpu::RHIBlendOp::Add};

XMFLOAT3 three(const nlohmann::json& j) { return {j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()}; }
// Even over a square however many there are (the R2 sequence of Roberts), and never on a grid.
XMFLOAT2 even(int i) {
    double whole;
    return {static_cast<float>(std::modf(.5 + .7548776662466927 * (i + 1), &whole)), static_cast<float>(std::modf(.5 + .5698402909980532 * (i + 1), &whole))};
}

// Every model without a light of its own stands in this one.
constexpr const char* kStandard = R"({"rounds": 40, "exposure": 0.66, "hue": 0.5, "around": 0.012, "sheen": 4.0, "blunt": 0.05, "flesh": 1.6, "round": 0.9, "window": 0.3, "bands": [0.8, 2.5, 2.0], "dye": 0.7,
 "middle": [0.215, 0.235, 0.27], "edge": [0.055, 0.065, 0.085],
 "lamps": [
  {"at": [0.76, 0.52, 0.66], "half": [24, 28], "power": 4.6, "count": 4, "colour": [1.0, 0.93, 0.84], "shine": 1.2, "hair": 1.4},
  {"at": [-0.80, 0.12, 0.62], "half": [32, 36], "power": 1.5, "count": 2, "colour": [1.0, 0.92, 0.86], "shine": 0.8, "hair": 1.6},
  {"at": [0.05, -0.80, 0.60], "half": [30, 18], "power": 0.5, "count": 1, "colour": [1.0, 0.84, 0.70], "shine": 0.3},
  {"at": [0.25, 0.62, 0.74], "half": [26, 2.5], "power": 3.0, "count": 1, "colour": [1.0, 0.95, 0.90], "rest": 0},
  {"all": true, "low": -0.25, "power": 1.4, "count": 3, "colour": [0.90, 0.96, 1.08], "shine": 0.3},
  {"at": [-0.55, 0.40, -0.90], "half": [3, 26], "power": 3.6, "count": 1, "colour": [0.86, 0.94, 1.06], "shine": 0.6, "hair": 1.6},
  {"at": [0.60, 0.40, -0.90], "half": [3, 26], "power": 3.0, "count": 1, "colour": [1.0, 0.94, 0.88], "shine": 0.6, "hair": 1.6}]})";

Studio studio_of(const nlohmann::json& told) {
    Studio s;
    s.exposure = told.value("exposure", s.exposure);
    s.hue = told.value("hue", s.hue);
    s.flesh = std::clamp(told.value("flesh", s.flesh), .1f, 4.f);
    s.round = told.value("round", s.round);
    s.window = told.value("window", s.window);
    if (told.contains("bands")) s.bands = three(told["bands"]);
    s.dye = std::clamp(told.value("dye", s.dye), 0.f, 2.f);
    s.around = told.value("around", s.around);
    s.sheen = told.value("sheen", s.sheen);
    s.blunt = told.value("blunt", s.blunt);
    s.rounds = std::clamp(told.value("rounds", s.rounds), 1, 256);
    if (told.contains("middle")) s.middle = three(told["middle"]);
    if (told.contains("edge")) s.edge = three(told["edge"]);
    if (told.contains("thin")) for (const auto& [name, much] : told["thin"].items()) s.thin.emplace_back(name, much.get<float>());
    for (const auto& l : told.at("lamps")) {
        Studio::Lamp lamp;
        lamp.whole = l.value("all", false);
        if (!lamp.whole) {
            lamp.at = three(l.at("at"));
            lamp.half = {l.at("half").at(0).get<float>(), l.at("half").at(1).get<float>()};
        }
        lamp.power = l.at("power").get<float>();
        lamp.count = l.at("count").get<int>();
        lamp.moving = std::clamp(l.value("moving", 0), 0, 6);
        if (l.contains("colour")) lamp.colour = three(l["colour"]);
        lamp.shine = l.value("shine", lamp.shine);
        lamp.hair = l.value("hair", lamp.hair);
        lamp.rest = l.value("rest", lamp.rest);
        lamp.low = std::clamp(l.value("low", lamp.low), -1.f, .9f);
        lamp.blunt = l.value("blunt", lamp.whole ? .2f : 0.f);
        if (lamp.count < 1 || lamp.count > 64 || lamp.power < 0) throw std::runtime_error("a lamp of the studio that cannot be");
        s.lamps.push_back(lamp);
    }
    if (s.lamps.empty()) throw std::runtime_error("a studio without a lamp");
    return s;
}

}  // namespace

Studio read_studio(const std::filesystem::path& file) {
    std::ifstream in(file);
    if (!in) throw std::runtime_error("no such studio: " + file.string());
    return studio_of(nlohmann::json::parse(in));
}

Studio studio_for(const std::filesystem::path& folder) {
    std::error_code none;
    if (const auto own = folder / "portrait.json"; !folder.empty() && std::filesystem::exists(own, none)) {
        try {
            return read_studio(own);
        } catch (const std::exception& e) { fall::note("portrait.json: %s", e.what()); }   // half written, or wrong
    }
    static const Studio standard = studio_of(nlohmann::json::parse(kStandard));
    return standard;
}

// What a portrait shows of itself while something moves: a few lamps for each panel, all in one picture, their size worked out (many.hlsl).
struct ManyData {
    static constexpr int kMost = 12, kRow = 4, kTile = 1024;
    XMFLOAT4 many, around;
    struct Panel {
        XMFLOAT4X4 to;
        XMFLOAT4 way_power, colour_shine, strengths, tile_wide, skin_across;
    } panels[kMost];
};

constexpr float kHairWindow = .75f;   // pixels of the small picture: how wide the outline of something with hair is looked at while it moves

gpu::View* Renderer::draw_swift(const View& view, int full_width, int full_height, float scale) {
    if (!portrait_) portrait_ = std::make_unique<Portrait>();
    if (!swift_) {
        swift_ = std::make_unique<Swift>();
        constexpr int side = ManyData::kRow * ManyData::kTile;
        swift_->maps = device_->texture(picture_of(side, side, gpu::Format::D32Float, gpu::Usage::DepthStencil | gpu::Usage::ShaderResource, "the shadows of all panels"));
        swift_->dsv = device_->view(swift_->maps, gpu::Usage::DepthStencil);
        swift_->srv = device_->view(swift_->maps, gpu::Usage::ShaderResource);
        swift_->panels = device_->constants(sizeof(ManyData));
    }
    auto& p = *portrait_;
    p.swift = true;
    p.rounds = 0;
    p.before_width = full_width;
    p.before_height = full_height;
    const bool reduced = scale < 1 && !effect;
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width, height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    auto& canvas = swift_->small;
    if (canvas.width != width || canvas.height != height || (effect && !canvas.depth_srv)) {
        canvas = {};
        canvas.color = target(width, height, gpu::Format::RGBA16Float, kSamples, true);
        auto d = picture_of(width, height, gpu::Format::D32Float, effect ? gpu::Usage::DepthStencil | gpu::Usage::ShaderResource : gpu::Usage::DepthStencil, "the depth of the moving portrait");
        d.sampleCount = kSamples;
        canvas.depth = device_->texture(d);
        canvas.dsv = device_->view(canvas.depth, gpu::Usage::DepthStencil);
        if (effect) canvas.depth_srv = device_->view(canvas.depth, gpu::Usage::ShaderResource);
        canvas.width = width;
        canvas.height = height;
    }
    if (const auto d = swift_->film.texture ? swift_->film.texture->desc() : uz::RHITextureDesc{}; static_cast<int>(d.width) != width || static_cast<int>(d.height) != height) swift_->film = target(width, height, gpu::Format::RGBA8Unorm);
    const bool measure = begin_clock();
    context_->constants(0, {frame_, object_, swift_->panels});
    pose(view);
    find_dotted(view);
    const struct Guard { std::vector<char>& of; ~Guard() { of.clear(); } } guard{dotted_};   // only this picture is drawn so
    shadow_key_.w = -1;

    const auto& box = shown_box(view);
    const float radius = std::max({box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z, 1e-3f}) / 2;
    const XMVECTOR centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2, seen = XMLoadFloat3(&view.camera.target);
    const float reach = radius * 6 + XMVectorGetX(XMVector3Length(seen - centre)), aspect = static_cast<float>(full_width) / full_height, half = view.camera.extent(aspect);
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back);
    const float across = std::min(radius * 2.6f, 2 * (half * std::hypot(aspect, 1.f) + .4f * radius));
    const XMVECTOR middle = across < radius * 2.6f ? seen : centre;
    const bool under = spreads(view);
    const auto* level = dots_level(across);

    ManyData m{};
    int panels = 0, tiles = 0;
    context_->no_targets();
    context_->no_resources(6, 1);
    context_->no_resources(24, 1);
    context_->depth(depth_on_);
    context_->blend(opaque_);
    context_->targets(nullptr, swift_->dsv);
    context_->clear_depth(swift_->dsv);
    const auto tile = [&](unsigned pass, const XMFLOAT4X4& light) {
        const int x = tiles % ManyData::kRow, y = tiles / ManyData::kRow;
        ++tiles;
        FrameData f{};
        f.view_proj = light;
        context_->write(frame_, &f, sizeof f);
        context_->viewport(static_cast<float>(x * ManyData::kTile), static_cast<float>(y * ManyData::kTile), static_cast<float>(ManyData::kTile), static_cast<float>(ManyData::kTile));
        if (pass == PassThin) context_->pixel_shader(nullptr);
        draw_model(pass, view);
        if (pass == PassShadow) cast_dotted(level);
        return XMFLOAT2{static_cast<float>(x), static_cast<float>(y)};
    };
    for (const auto& l : studio->lamps) {
        const XMVECTOR to = XMVector3Normalize(XMLoadFloat3(&l.at)), right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), to)), high = XMVector3Cross(to, right);
        const float tan_x = std::tan(l.half.x * XM_PI / 180), tan_y = std::tan(l.half.y * XM_PI / 180);
        const bool broad = tan_x >= tan_y;   // it is parted along its longer side
        const int first = panels;
        const int parts = l.moving > 0 ? l.moving : l.whole ? 3 : &l == &studio->lamps.front() ? 2 : 1;
        for (int i = 0; i < parts && panels < ManyData::kMost && tiles < ManyData::kRow * ManyData::kRow - 1; ++i) {
            XMFLOAT3 d;
            XMFLOAT2 wide;
            if (l.whole) {   // from above to where it ends, a third of the way round from one to the next
                const float y = 1 - (1 - l.low) * (i + .5f) / parts, r = std::sqrt(std::max(0.f, 1 - y * y)), a = 2.4f * i + .9f;
                d = {r * std::cos(a), y, r * std::sin(a)};
                wide = {.8f, .8f};
            } else {
                const float at = (2 * (i + .5f) / parts - 1);
                XMStoreFloat3(&d, XMVector3Normalize(to + right * (broad ? at * tan_x : 0.f) + high * (broad ? 0.f : at * tan_y)));
                wide = {broad ? tan_x / parts : tan_x, broad ? tan_y : tan_y / parts};
            }
            const XMVECTOR way = XMVector3Normalize(to_world(view.camera, d.x, d.y, d.z));
            // the parts of a panel throw the shadow of the whole panel, and one that lights hair alone that of the first: a map less for each
            const int whose = l.whole ? -1 : i > 0 ? first : l.rest <= 0 && panels > 0 ? 0 : -1;
            auto& o = m.panels[panels++];
            const XMVECTOR stands = l.whole ? way : XMVector3Normalize(to_world(view.camera, XMVectorGetX(to), XMVectorGetY(to), XMVectorGetZ(to)));
            const XMVECTOR up = std::abs(XMVectorGetX(XMVector3Dot(stands, to_world(view.camera, 0, 1, 0)))) > .95f ? to_world(view.camera, 1, 0, 0) : to_world(view.camera, 0, 1, 0);
            if (whose >= 0) o.to = m.panels[whose].to;
            else XMStoreFloat4x4(&o.to, XMMatrixLookToRH(middle + stands * radius * 4, -stands, up) * XMMatrixOrthographicRH(across, across, radius * .1f, radius * 8));
            XMStoreFloat4(&o.way_power, XMVectorSetW(way, l.power / parts));
            o.colour_shine = {l.colour.x, l.colour.y, l.colour.z, l.shine};
            const float blunt = std::max({studio->blunt, l.blunt, .3f * (wide.x + wide.y) / 2});
            o.strengths = {l.hair, l.rest, &l == &studio->lamps.front() ? studio->window : 0, blunt * blunt};
            if (whose >= 0) {
                o.tile_wide = m.panels[whose].tile_wide;
                o.skin_across = m.panels[whose].skin_across;
                continue;
            }
            const auto shade = tile(PassShadow, o.to);
            o.tile_wide = {shade.x, shade.y, l.whole ? wide.x : tan_x, l.whole ? wide.y : tan_y};
            const bool behind = under && !l.whole && l.at.z < 0;   // its light may come through an ear
            const auto skin = behind ? tile(PassThin, o.to) : XMFLOAT2{};
            o.skin_across = {skin.x, skin.y, behind ? 1.f : 0.f, across};
        }
    }
    m.many = {static_cast<float>(panels), ManyData::kRow, ManyData::kTile, 1 / (radius * 7.9f)};
    m.around = {studio->around * .7f, studio->around, 0, 0};
    context_->write(swift_->panels, &m, sizeof m);
    lap("panels");

    FrameData f{};
    XMStoreFloat4x4(&f.view_proj, XMMatrixLookToRH(seen + toward * reach, -toward, to_world(view.camera, 0, 1, 0)) * XMMatrixOrthographicRH(half * 2 * aspect, half * 2, 0, reach * 2));
    f.view_dir = back;
    f.normal_bias = across / ManyData::kTile * 1.2f;
    f.shadow_bias = -std::max(.0012f, level && !dotted_.empty() ? level->mesh.away : 0) / (radius * 7.9f);
    f.gather = {1, studio->sheen, studio->blunt * studio->blunt, 1};
    f.bands = {studio->bands.x, studio->bands.y, studio->bands.z, studio->dye};
    f.lamp = {1, 0, 1, studio->round};
    if (under) f.skin_spread = {half * 2 / height, XMVectorGetX(XMVector3Dot(seen, toward)), studio->flesh, 0};
    context_->write(frame_, &f, sizeof f);
    draw_backs(view, width, height);
    if (under) draw_under(view, canvas, width, height, swift_->srv, ps_many_under_);
    lap("skin");
    const float nothing[4] = {};
    context_->viewport(width, height);
    context_->targets(canvas.color.rtv, canvas.dsv);
    context_->clear(canvas.color.rtv, nothing);
    context_->clear_depth(canvas.dsv);
    context_->blend(opaque_);
    context_->depth(depth_on_);
    draw_model(PassOpen, view);   // the nearest first: a lock has many hairs behind each other, and only what is seen is worth all lamps
    lap("depth");
    if (!dotted_.empty()) {
        draw_dots(view, canvas.dsv, f.view_proj, width, height);
        lap("dots");
        context_->resources(6, {swift_->srv});
        fill(ps_dots_moving_, canvas.color, dots_->srv, width, height);
        context_->targets(canvas.color.rtv, canvas.dsv);
    }
    if (under) context_->resources(23, {canvas.under.srv});
    context_->depth(depth_read_);
    context_->pixel_shader(ps_many_);
    context_->resources(6, {swift_->srv});
    draw_model(PassLit, view);
    draw_blended(view);
    context_->no_resources(0, 8);
    context_->no_targets();
    lap("model");

    ObjectData o;   // as PSPortraitShares reads it
    o.color = {studio->middle.x, studio->middle.y, studio->middle.z, studio->exposure};
    o.emissive = studio->edge;
    const bool hairy = std::any_of(model_.materials.begin(), model_.materials.end(), [](const auto& m) { return m.hair || m.strand; });
    o.line = {static_cast<float>(width), static_cast<float>(height), studio->hue, hairy ? kHairWindow : 0};
    context_->write(object_, &o, sizeof o);
    fill(ps_portrait_shares_, swift_->film, canvas.color.srv, width, height);
    context_->no_targets();
    lap("film");
    if (!reduced) {
        if (measure) end_clock();
        shown_ = swift_->film.texture;
        return p.before = swift_->film.srv.get();
    }
    Canvas small;
    small.width = width;
    small.height = height;
    small.shown = swift_->film;
    enlarge(small, full_width, full_height);
    lap("enlarged");
    if (measure) end_clock();
    shown_ = large_.texture;
    return p.before = large_.srv.get();
}

const Renderer::Canvas& Renderer::portrait_canvas() const { return portrait_->swift ? swift_->small : portrait_->canvas; }

gpu::View* Renderer::draw_studio(const View& view, int width, int height) {
    if (!portrait_) portrait_ = std::make_unique<Portrait>();
    auto& p = *portrait_;
    auto& canvas = p.canvas;
    p.swift = false;
    if (canvas.width != width || canvas.height != height || (effect && !canvas.depth_srv)) {
        canvas = {};
        p.rounds = 0;
        canvas.color = target(width, height, gpu::Format::RGBA16Float, kSamples);
        auto d = picture_of(width, height, gpu::Format::D32Float, effect ? gpu::Usage::DepthStencil | gpu::Usage::ShaderResource : gpu::Usage::DepthStencil, "the depth of the portrait");
        d.sampleCount = kSamples;
        canvas.depth = device_->texture(d);
        canvas.dsv = device_->view(canvas.depth, gpu::Usage::DepthStencil);
        if (effect) canvas.depth_srv = device_->view(canvas.depth, gpu::Usage::ShaderResource);
        canvas.shown = target(width, height, gpu::Format::RGBA16Float);
        canvas.width = width;
        canvas.height = height;
        p.sum = target(width, height, gpu::Format::RGBA16Float);
    }
    if (const auto d = p.shown.texture ? p.shown.texture->desc() : uz::RHITextureDesc{}; static_cast<int>(d.width) != width || static_cast<int>(d.height) != height) p.shown = target(width, height, gpu::Format::RGBA8Unorm);
    context_->constants(0, {frame_, object_});
    pose(view);
    shadow_key_.w = -1;   // the shadow of the every-day studio is gone after this
    find_dotted(view);
    const struct Guard { std::vector<char>& of; ~Guard() { of.clear(); } } guard{dotted_};
    const bool dotted = !dotted_.empty();

    const auto& box = shown_box(view);
    const float radius = std::max({box.hi.x - box.lo.x, box.hi.y - box.lo.y, box.hi.z - box.lo.z, 1e-3f}) / 2;
    const XMVECTOR centre = (XMLoadFloat3(&box.lo) + XMLoadFloat3(&box.hi)) / 2, seen = XMLoadFloat3(&view.camera.target);
    const float reach = radius * 6 + XMVectorGetX(XMVector3Length(seen - centre)), aspect = static_cast<float>(width) / height, half = view.camera.extent(aspect);
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back);
    const XMMATRIX camera = XMMatrixLookToRH(seen + toward * reach, -toward, to_world(view.camera, 0, 1, 0)) * XMMatrixOrthographicRH(half * 2 * aspect, half * 2, 0, reach * 2);
    // the shadow map lies round what the picture shows: the closer it looks, the finer the shadows are
    const float across = std::min(radius * 2.6f, 2 * (half * std::hypot(aspect, 1.f) + .4f * radius));
    const XMVECTOR middle = across < radius * 2.6f ? seen : centre;
    const bool under = spreads(view);
    const float nothing[4] = {};
    context_->no_targets();
    if (!p.seen || !(*p.seen == view) || p.changed != studio_changed) {   // something moved: from the beginning
        if (p.rounds > 0) p.before = nullptr;
        p.rounds = 0;
    }
    if (p.rounds == 0) context_->clear(p.sum.rtv, nothing);
    p.seen = view;
    p.changed = studio_changed;
    int all = 0;
    for (const auto& l : studio->lamps) all += l.count;
    const auto moved = [&](const XMFLOAT2& jitter) { return camera * XMMatrixTranslation((jitter.x - .5f) * 2 / width, (jitter.y - .5f) * 2 / height, 0); };
    const auto put_dots = [&] {   // once for all lamps of a round, with what stands beside them for its depth
        FrameData f{};
        XMStoreFloat4x4(&f.view_proj, moved(even(p.rounds)));
        f.view_dir = back;
        context_->write(frame_, &f, sizeof f);
        context_->no_resources(6, 1);
        if (beside_dots_) draw_backs(view, width, height);
        context_->viewport(width, height);
        context_->targets(canvas.color.rtv, canvas.dsv);
        context_->clear(canvas.color.rtv, nothing);
        context_->clear_depth(canvas.dsv);
        context_->blend(opaque_);
        context_->depth(depth_on_);
        if (beside_dots_) draw_model(PassOpen, view);
        draw_dots(view, canvas.dsv, f.view_proj, width, height);
    };
    int at = 0;   // of the lamps of this round
    const auto one = [&](const XMVECTOR& way, float strength, const XMFLOAT3& colour, float share, float round, float shine, float blunt, float hair, float rest, float window) {   // one small lamp, or the light that comes from everywhere (strength 0)
        FrameData f{};
        XMFLOAT4X4 light;
        const XMVECTOR up = std::abs(XMVectorGetX(XMVector3Dot(way, to_world(view.camera, 0, 1, 0)))) > .95f ? to_world(view.camera, 1, 0, 0) : to_world(view.camera, 0, 1, 0);
        XMStoreFloat4x4(&light, XMMatrixLookToRH(middle + way * radius * 4, -way, up) * XMMatrixOrthographicRH(across, across, radius * .1f, radius * 8));
        context_->no_resources(6, 1);
        context_->no_resources(24, 1);
        context_->depth(depth_on_);
        context_->blend(opaque_);
        f.view_proj = light;
        f.shadow_texel = 1.f / kShadowSize;
        context_->write(frame_, &f, sizeof f);
        context_->targets(nullptr, shadow_dsv_);
        context_->clear_depth(shadow_dsv_);
        context_->viewport(kShadowSize, kShadowSize);
        draw_model(PassShadow, view);
        if (strength * rest > 0) cast_dotted(nullptr);
        if (under) {
            thin_map();
            context_->targets(nullptr, thin_dsv_);
            context_->clear_depth(thin_dsv_);
            context_->pixel_shader(nullptr);
            draw_model(PassThin, view);
        }
        XMStoreFloat4x4(&f.view_proj, moved(even(dotted ? p.rounds : p.rounds * (all + 1) + at)));
        f.light = light;
        XMStoreFloat3(&f.key_dir, way);
        f.key = strength * rest;
        f.view_dir = back;
        f.sky = round;
        f.floor_fill = round * .7f;
        f.normal_bias = across / kShadowSize * 1.2f;
        f.shadow_bias = -.0012f / (radius * 7.9f);   // 1.2 mm
        f.gather = {1, studio->sheen * shine, blunt * blunt, shine};
        f.lamp = {round > 0 ? 1.f : 0.f, window, strength * hair, studio->round};
        f.bands = {studio->bands.x, studio->bands.y, studio->bands.z, studio->dye};
        if (under) f.skin_spread = {half * 2 / height, XMVectorGetX(XMVector3Dot(seen, toward)), studio->flesh, 0};
        context_->write(frame_, &f, sizeof f);
        ObjectData o;
        o.line = {colour.x, colour.y, colour.z, share};
        if (dotted) {
            context_->no_targets();
            context_->write(object_, &o, sizeof o);
            context_->resources(6, {shadow_srv_});
            fill(ps_dots_still_, p.sum, dots_->srv, width, height, more_);
            if (!beside_dots_) {
                context_->no_resources(0, 8);
                context_->no_targets();
                context_->flush();
                ++at;
                return;
            }
        }
        draw_backs(view, width, height);
        if (under) draw_under(view, canvas, width, height, shadow_srv_);
        context_->viewport(width, height);
        context_->targets(canvas.color.rtv, canvas.dsv);
        context_->clear(canvas.color.rtv, nothing);
        if (!dotted) context_->clear_depth(canvas.dsv);
        if (under) context_->resources(23, {canvas.under.srv});
        context_->blend(opaque_);
        context_->depth(dotted ? depth_read_ : depth_on_);
        context_->pixel_shader(ps_lit_);
        context_->resources(6, {shadow_srv_});
        draw_model(PassLit, view);
        draw_blended(view);
        context_->no_resources(0, 8);
        context_->no_targets();
        context_->resolve(canvas.shown.texture, canvas.color.texture);
        context_->write(object_, &o, sizeof o);
        fill(ps_gather_, p.sum, canvas.shown.srv, width, height, more_);
        context_->flush();
        ++at;
    };
    const float share = 1.f / (all + 1);
    for (int left = studio_step > 0 ? studio_step : studio->rounds; left > 0 && p.rounds < studio->rounds; --left, ++p.rounds) {
        at = 0;
        if (dotted) put_dots();
        for (const auto& l : studio->lamps) {
            const XMVECTOR to = XMVector3Normalize(XMLoadFloat3(&l.at)), right = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), to)), high = XMVector3Cross(to, right);
            for (int i = 0; i < l.count; ++i) {
                const auto u = even(p.rounds * l.count + i);
                XMFLOAT3 d;
                if (l.whole) {   // from everywhere alike
                    const float y = 1 - (1 - l.low) * u.x, r = std::sqrt(std::max(0.f, 1 - y * y)), a = 2 * XM_PI * u.y;
                    d = {r * std::cos(a), y, r * std::sin(a)};
                } else {
                    XMStoreFloat3(&d, XMVector3Normalize(to + right * std::tan((u.x * 2 - 1) * l.half.x * XM_PI / 180) + high * std::tan((u.y * 2 - 1) * l.half.y * XM_PI / 180)));
                }
                one(XMVector3Normalize(to_world(view.camera, d.x, d.y, d.z)), l.power / l.count, l.colour, share, 0, l.shine, std::max(l.blunt, studio->blunt), l.hair, l.rest, &l == &studio->lamps.front() ? studio->window : 0);
            }
        }
        one(XMVector3Normalize(to_world(view.camera, 0, 1, .2f)), 0, {1, 1, 1}, share, std::max(studio->around, 1e-6f), 0, studio->blunt, 1, 1, 0);
    }

    ObjectData o;   // as PSPortrait reads it
    o.color = {studio->middle.x, studio->middle.y, studio->middle.z, studio->exposure};
    o.emissive = studio->edge;
    o.line = {static_cast<float>(width), static_cast<float>(height), studio->hue, 1.f / static_cast<float>(p.rounds)};
    context_->write(object_, &o, sizeof o);
    fill(ps_portrait_, p.shown, p.sum.srv, width, height);
    if (p.before_width != width || p.before_height != height || p.rounds >= std::min(kSoftEnough, studio->rounds)) p.before = nullptr;
    if (p.before) {
        const float come = static_cast<float>(p.rounds) / kSoftEnough;
        o.line = {1 - come * come * (3 - 2 * come), 0, 0, 0};
        context_->write(object_, &o, sizeof o);
        fill(ps_fade_, p.shown, p.before, width, height, glazed_);
    }
    context_->no_targets();
    shown_ = p.shown.texture;
    return p.shown.srv;
}

}  // namespace catalog
