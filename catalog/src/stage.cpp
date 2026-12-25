#include "stage_data.hpp"

#include "library.hpp"
#include "shaders/PSBright.hpp"
#include "shaders/PSDouble.hpp"
#include "shaders/PSFinish.hpp"
#include "shaders/PSHalve.hpp"
#include "shaders/PSLens.hpp"
#include "shaders/PSSet.hpp"
#include "shaders/VSSet.hpp"
#include "shaders/VSWhole.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>

using namespace DirectX;

namespace catalog {
namespace {

XMFLOAT3 triple(const nlohmann::json& j) { return {j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()}; }

}  // namespace

// ---- the camera

float Lens::distance() const { return XMVectorGetX(XMVector3Length(XMLoadFloat3(&at) - XMLoadFloat3(&target))); }

void Lens::hold() {
    const float round = std::hypot(at.x, at.y);
    if (round > room) { at.x *= room / round; at.y *= room / round; }
    at.z = std::clamp(at.z, low, std::max(low, room));
}

void Lens::turn(float yaw, float pitch) {
    const float x = at.x - target.x, y = at.y - target.y, z = at.z - target.z, reach = distance();
    const float a = std::atan2(y, x) + yaw, e = std::clamp(std::asin(std::clamp(z / reach, -1.f, 1.f)) + pitch, -1.5f, 1.5f);
    at = {target.x + reach * std::cos(a) * std::cos(e), target.y + reach * std::sin(a) * std::cos(e), target.z + reach * std::sin(e)};
    hold();
}

void Lens::move(float right, float up) {
    const XMVECTOR eye = XMLoadFloat3(&at), to = XMLoadFloat3(&target), ahead = XMVector3Normalize(to - eye);
    const XMVECTOR side = XMVector3Normalize(XMVector3Cross(ahead, XMVectorSet(0, 0, 1, 0)));
    const float tall = distance() * kFrame * 9 / 16 / mm;
    const XMVECTOR by = side * (right * tall) + XMVector3Cross(side, ahead) * (up * tall);
    XMFLOAT3 new_target;
    XMStoreFloat3(&new_target, to + by);
    if (std::hypot(new_target.x, new_target.y) > room || new_target.z < low - .25f || new_target.z > room) return;
    target = new_target;
    XMStoreFloat3(&at, eye + by);
    hold();
}

void Lens::closer(float factor) {
    const float was = distance(), now = std::clamp(was * factor, kClosest, 2 * room), k = now / was;
    at = {target.x + (at.x - target.x) * k, target.y + (at.y - target.y) * k, target.z + (at.z - target.z) * k};
    focus = std::max(.1f, focus + now - was);   // what was sharp stays sharp
    hold();
}

void Lens::look(float yaw, float pitch) {
    const float x = target.x - at.x, y = target.y - at.y, z = target.z - at.z, reach = distance();
    const float a = std::atan2(y, x) + yaw, e = std::clamp(std::asin(std::clamp(z / reach, -1.f, 1.f)) + pitch, -1.5f, 1.5f);
    target = {at.x + reach * std::cos(a) * std::cos(e), at.y + reach * std::sin(a) * std::cos(e), at.z + reach * std::sin(e)};
}

void Lens::walk(float ahead, float side, float up) {
    const float a = std::atan2(target.y - at.y, target.x - at.x), x = std::cos(a) * ahead + std::sin(a) * side, y = std::sin(a) * ahead - std::cos(a) * side;
    if (std::hypot(at.x + x, at.y + y) <= std::max(room, std::hypot(at.x, at.y))) { at.x += x; at.y += y; target.x += x; target.y += y; }
    up = std::clamp(at.z + up, low, std::max(low, room)) - at.z;
    at.z += up;
    target.z += up;
}

bool Lens::operator==(const Lens& o) const { return !std::memcmp(this, &o, sizeof o); }

Lens between(const Lens& a, const Lens& b, float t) {
    t = std::clamp(t, 0.f, 1.f);
    t = t * t * (3 - 2 * t);
    const auto mix = [t](float x, float y) { return x + (y - x) * t; };
    const auto polar = [](const Lens& l) {
        const float x = l.at.x - l.target.x, y = l.at.y - l.target.y, z = l.at.z - l.target.z, reach = std::max(l.distance(), 1e-4f);
        return XMFLOAT3{std::atan2(y, x), std::asin(std::clamp(z / reach, -1.f, 1.f)), reach};
    };
    const auto p = polar(a), q = polar(b);
    const float turn = std::remainder(q.x - p.x, XM_2PI), yaw = p.x + turn * t, pitch = mix(p.y, q.y), reach = mix(p.z, q.z);
    Lens out;
    out.target = {mix(a.target.x, b.target.x), mix(a.target.y, b.target.y), mix(a.target.z, b.target.z)};
    out.at = {out.target.x + reach * std::cos(yaw) * std::cos(pitch), out.target.y + reach * std::sin(yaw) * std::cos(pitch), out.target.z + reach * std::sin(pitch)};
    out.mm = mix(a.mm, b.mm);
    out.stop = mix(a.stop, b.stop);
    out.focus = mix(a.focus, b.focus);
    out.light = mix(a.light, b.light);
    out.room = b.room;
    out.low = b.low;
    return t >= 1 ? b : out;
}

// ---- the file

Set read_set(const std::filesystem::path& file, const std::filesystem::path& root, const std::filesystem::path& glb) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    const auto size = in ? static_cast<std::size_t>(in.tellg()) : 0;
    char magic[8]{};
    std::uint32_t head = 0;
    in.seekg(0);
    if (size < 12 || !in.read(magic, 8) || (std::memcmp(magic, "UZSET002", 8) && std::memcmp(magic, "UZSET003", 8)) || !in.read(reinterpret_cast<char*>(&head), 4) || size < 12 + std::size_t{head})
        throw std::runtime_error("this set cannot be read: " + file.filename().string());
    std::string text(head, 0);
    in.read(text.data(), head);
    Set s;
    s.bytes.resize(size - 12 - head);
    in.read(reinterpret_cast<char*>(s.bytes.data()), static_cast<std::streamsize>(s.bytes.size()));
    try {
        const auto j = nlohmann::json::parse(text);
        s.name = j.at("name");
        s.title = j.at("title");
        const auto& c = j.at("camera");
        s.lens.at = triple(c.at("at"));
        s.lens.target = triple(c.at("target"));
        s.lens.mm = c.value("lens", 50.f);
        s.lens.stop = c.value("stop", 8.f);
        const auto sharp = c.contains("focus") ? triple(c.at("focus")) : s.lens.target;
        s.lens.room = j.value("room", s.lens.room);
        s.lens.focus = std::hypot(sharp.x - s.lens.at.x, sharp.y - s.lens.at.y, sharp.z - s.lens.at.z);
        const auto& f = j.at("finish");
        s.exposure = f.at("exposure"); s.saturation = f.at("saturation"); s.vignette = f.at("vignette"); s.bloom = f.at("bloom"); s.fog = f.at("fog");
        const auto& steep = j.at("steep");
        const auto& melt = j.at("melt");
        s.steep = {steep.at("stone"), steep.at("crust"), steep.at("grain"), melt.at("glow")};
        s.cube_side = j.at("cube").at("side"); s.cube_low = j.at("cube").at("low"); s.cube_span = j.at("cube").at("span");
        s.grain = j.at("grain");
        for (const auto& t : j.at("textures")) {
            const std::string kind = t.at("kind");
            s.textures.push_back({t.at("file"), kind == "color" ? Texel::Color : kind == "normal" ? Texel::Normal : Texel::Data});
        }
        const auto block = [&](const char* name, std::size_t& at, std::size_t wanted) {
            const auto& b = j.at("blocks").at(name);
            at = b.at(0);
            const std::size_t long_ = b.at(1);
            if (at + long_ > s.bytes.size() || (wanted && long_ < wanted)) throw std::runtime_error("this set is cut off: " + file.filename().string());
            return long_;
        };
        block("cube", s.cube, std::size_t(s.cube_side) * s.cube_side * s.cube_side * 8);
        if (magic[7] == '3') {   // its light and its reflections are made here
            s.live = Live::read(j, s.bytes, root, glb);
            for (int w = 1024; w >= 16; w /= 2) s.round.push_back({w, w / 2});
            return s;
        }
        s.fog_colour = triple(f.at("fog_colour"));
        for (int i = 0; i < 9; ++i) { const auto v = triple(j.at("matt").at(i)); s.matt[i] = {v.x, v.y, v.z, 0}; }
        for (const auto& r : j.at("round")) s.round.push_back({r.at(0).get<int>(), r.at(1).get<int>()});
        s.vertices_size = block("vertices", s.vertices, kVertex);
        s.indices_size = block("indices", s.indices, 12);
        s.parts_size = block("parts", s.parts, kPart);
        std::size_t texels = 0;
        for (const auto& r : s.round) texels += std::size_t(r[0]) * r[1];
        block("round", s.view, texels * 8);
        for (const auto& d : j.at("draws")) {
            Set::Drawn o;
            const std::string kind = d.at("kind");
            o.kind = static_cast<unsigned>(std::find(std::begin(kKinds), std::end(kKinds), kind) - std::begin(kKinds));
            o.first = d.at("first");
            o.count = d.at("count");
            int k = 0;
            for (const auto& m : d.at("maps")) if (k < 4) o.maps[k++] = m;
            if (kind == "melt") { o.maps[0] = melt.at("near"); o.maps[1] = melt.at("far"); }
            if ((std::size_t{o.first} + o.count) * 4 > s.indices_size) throw std::runtime_error("this set is cut off: " + file.filename().string());
            s.draws.push_back(o);
        }
        // the sheet of melt is one square, always there: four corners of its own at the end
        Set::Drawn sheet;
        sheet.kind = 5;
        sheet.maps[0] = melt.at("near");
        sheet.maps[1] = melt.at("far");
        s.melt_edge.z = melt.at("level");
        s.draws.push_back(sheet);
    } catch (const nlohmann::json::exception&) {
        throw std::runtime_error("this set is of another version: " + file.filename().string());
    }
    return s;
}

// ---- drawing

Stage::Stage(Renderer& renderer) : renderer_(renderer), device_(renderer.device()), context_(renderer.context()) {
#define SHADER(kind, member, name) member = device_->shader(shader_##name, uz::RHIShaderStages::kind, #name)
    SHADER(Vertex, vs_set_, VSSet); SHADER(Vertex, vs_whole_, VSWhole);
    SHADER(Pixel, ps_set_, PSSet); SHADER(Pixel, ps_lens_, PSLens); SHADER(Pixel, ps_bright_, PSBright);
    SHADER(Pixel, ps_halve_, PSHalve); SHADER(Pixel, ps_double_, PSDouble); SHADER(Pixel, ps_finish_, PSFinish);
#undef SHADER
    layout_ = device_->layout({{"POSITION", 0, gpu::Format::RGB32Float, 0}, {"NORMAL", 0, gpu::Format::RGBA16Snorm, 12}, {"TEXCOORD", 0, gpu::Format::RG16Unorm, 20},
                              {"COLOR", 0, gpu::Format::RGBA16Float, 24}, {"COLOR", 1, gpu::Format::RGBA8Unorm, 32}, {"COLOR", 2, gpu::Format::RGBA8Unorm, 36}});
    frame_ = device_->constants(sizeof(FrameData));
    draw_ = device_->constants(sizeof(DrawData));
    prepare_light();
}

Stage::Target Stage::target(int width, int height, gpu::Format format, int samples) {
    auto d = picture_of(width, height, format, samples > 1 ? gpu::Usage::RenderTarget : gpu::Usage::RenderTarget | gpu::Usage::ShaderResource, "a picture");
    d.sampleCount = static_cast<std::uint8_t>(samples);
    Target out;
    out.width = width;
    out.height = height;
    out.texture = device_->texture(d);
    out.rtv = device_->view(out.texture, gpu::Usage::RenderTarget);
    if (samples == 1) out.srv = device_->view(out.texture, gpu::Usage::ShaderResource);
    return out;
}

void Stage::resize(int width, int height) {
    if (width == shown_.width && height == shown_.height) return;
    samples_ = folded_ = open_ = shown_ = air_ = {};
    glow_.clear();
    samples_ = target(width, height, gpu::Format::RGBA16Float, kSamples);
    auto d = picture_of(width, height, gpu::Format::D32Float, gpu::Usage::DepthStencil, "the depth");
    d.sampleCount = kSamples;
    depth_ = device_->texture(d);
    dsv_ = device_->view(depth_, gpu::Usage::DepthStencil);
    folded_ = target(width, height, gpu::Format::RGBA16Float);
    open_ = target(width, height, gpu::Format::RGBA16Float);
    air_ = target((width + 1) / 2, (height + 1) / 2, gpu::Format::RGBA16Float);
    shown_ = target(width, height, gpu::Format::RGBA8Unorm);
    for (int w = width / 2, h = height / 2; w > 12 && h > 12 && glow_.size() < 7; w /= 2, h /= 2) glow_.push_back(target(w, h, gpu::Format::RG11B10Float));
}

std::set<std::string> Stage::loaded() const {
    std::set<std::string> out;
    for (const auto& t : textures_) out.insert(t.first);
    return out;
}

void Stage::close() {
    set_ = {};
    vertices_.reset(); indices_.reset(); parts_.reset(); parts_view_.reset(); round_.reset(); cube_.reset();
    textures_.clear();
    forget_light();
    samples_ = folded_ = open_ = shown_ = air_ = {};
    glow_.clear();
    depth_.reset();
    dsv_.reset();
    context_->reset();
    context_->finish();
}

void Stage::open(Set&& set, std::map<std::string, Picture>&& pictures) {
    vertices_.reset(); indices_.reset(); parts_.reset(); parts_view_.reset();
    forget_light();
    set_ = std::move(set);
    std::erase_if(textures_, [&](const auto& t) { return std::none_of(set_.textures.begin(), set_.textures.end(), [&](const auto& w) { return w.file == t.first; }); });
    for (const auto& t : set_.textures)
        if (const auto p = pictures.find(t.file); p != pictures.end() && !p->second.rgba.empty()) textures_[t.file] = renderer_.upload(p->second, t.texel, true);
    if (set_.live) open_live();
    else open_measured();
    auto cube = picture_of(set_.cube_side, set_.cube_side, gpu::Format::RGBA16Unorm, gpu::Usage::ShaderResource, "the colours");
    cube.depthOrArraySize = static_cast<std::uint16_t>(set_.cube_side);
    cube.is3D = true;
    const uz::RHISubresourceData cells{set_.bytes.data() + set_.cube, cube.width * 8, cube.width * cube.width * 8};
    cube_ = device_->view(device_->texture(cube, {&cells, 1}), gpu::Usage::ShaderResource);
    set_.bytes.clear();
    set_.bytes.shrink_to_fit();
}

void Stage::open_measured() {
    // the square of melt goes behind the last vertices, with a part of its own that leaves it where it is
    const auto* bytes = set_.bytes.data();
    const auto count = static_cast<std::uint32_t>(set_.vertices_size / kVertex), parts = static_cast<std::uint32_t>(set_.parts_size / kPart);
    std::vector<std::uint8_t> v(set_.vertices_size + std::size_t{4} * kVertex), i(set_.indices_size + 24), p(set_.parts_size + kPart);
    std::memcpy(v.data(), bytes + set_.vertices, set_.vertices_size);
    std::memcpy(i.data(), bytes + set_.indices, set_.indices_size);
    std::memcpy(p.data(), bytes + set_.parts, set_.parts_size);
    const float still[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 1, 0, 0};
    std::memcpy(p.data() + set_.parts_size, still, kPart);
    const float half = set_.melt_edge.y;
    for (int k = 0; k < 4; ++k) {
        auto* at = v.data() + set_.vertices_size + std::size_t(k) * kVertex;
        const float corner[3] = {k == 1 || k == 2 ? half : -half, k >= 2 ? half : -half, set_.melt_edge.z};
        std::memcpy(at, corner, 12);
        const std::int16_t up[4] = {0, 0, 32767, 0};
        std::memcpy(at + 12, up, 8);
        const auto own = PackedVector::XMConvertFloatToHalf(static_cast<float>(parts));
        std::memcpy(at + 30, &own, 2);
    }
    const std::uint32_t sheet[6] = {count, count + 1, count + 2, count, count + 2, count + 3};
    std::memcpy(i.data() + set_.indices_size, sheet, sizeof sheet);
    set_.draws.back().first = static_cast<std::uint32_t>(set_.indices_size / 4);
    set_.draws.back().count = 6;
    vertices_ = device_->buffer(v.size(), uz::RHIBufferUsage::VertexBuffer, v.data(), 0, "the set");
    indices_ = device_->buffer(i.size(), uz::RHIBufferUsage::IndexBuffer, i.data(), 0, "the set");
    parts_ = device_->buffer(p.size(), uz::RHIBufferUsage::StructuredBuffer, p.data(), kPart, "the set");
    parts_view_ = device_->view(parts_);

    std::vector<uz::RHISubresourceData> levels;
    const auto* texel = bytes + set_.view;
    for (const auto& r : set_.round) {
        levels.push_back({texel, static_cast<unsigned>(r[0] * 8), 0, static_cast<std::uint16_t>(levels.size())});
        texel += std::size_t(r[0]) * r[1] * 8;
    }
    auto view = picture_of(set_.round[0][0], set_.round[0][1], gpu::Format::RGBA16Float, gpu::Usage::ShaderResource, "the reflections");
    view.mipLevels = static_cast<std::uint16_t>(levels.size());
    round_ = device_->view(device_->texture(view, levels), gpu::Usage::ShaderResource);
}

void Stage::pass(gpu::Shader* shader, const Target& to, const Target& from, const Target* glow) {
    gpu::View* in[2] = {};
    context_->resources(7, in);
    context_->targets(to.rtv);
    context_->viewport(to.width, to.height);
    DrawData d;
    d.size = {static_cast<float>(from.width), static_cast<float>(from.height), 1.f / from.width, 1.f / from.height};
    context_->write(draw_, &d, sizeof d);
    in[0] = from.srv;
    in[1] = glow ? glow->srv : nullptr;
    context_->resources(7, in);
    context_->pixel_shader(shader);
    context_->draw(3);
}

void Stage::draw_pieces(const FrameData& f, bool with_model, int chosen) {   // into the target and with the pixel shader that are bound
    context_->write(frame_, &f, sizeof f);
    context_->constants(0, {frame_, draw_});
    context_->resources(0, {parts_view_});
    const auto map = [&](int i) { const auto t = i < 0 ? textures_.end() : textures_.find(set_.textures[i].file); return t == textures_.end() ? nullptr : t->second.view.get(); };
    gpu::View* grain = map(set_.grain);
    context_->resources(5, {grain});
    context_->raster(both_sides_);
    context_->blend(opaque_);
    context_->depth(depth_on_);
    context_->layout(layout_);
    context_->vertices(vertices_, kVertex);
    context_->indices(indices_);
    context_->topology(gpu::Topology::TriangleList);
    context_->vertex_shader(vs_set_);
    DrawData o;
    const auto next = [&](unsigned kind, const int (&of)[4]) {
        gpu::View* maps[4];
        for (int k = 0; k < 4; ++k) maps[k] = map(of[k]);
        context_->resources(1, maps);
        o.kind = kind;
        context_->write(draw_, &o, sizeof o);
    };
    if (set_.live) {
        gpu::View* in[] = {places_view_, gathered_view_};
        context_->resources(10, in);
        o.live = 1;
        o.share = 1.f / std::max(rounds_, 1);
        o.chosen = chosen;
        for (const auto& b : set_.live->batches) {
            if (!with_model && !b.kind) continue;
            o.first = b.first;
            next(b.kind, b.maps);
            context_->draw_indexed(b.range.count, b.count, b.range.first, static_cast<int>(b.range.base));
        }
    }
    for (const auto& d : set_.draws) {
        next(d.kind, d.maps);
        context_->draw_indexed(d.count, 1, d.first, 0);
    }
}

XMFLOAT4X4 Stage::seen_through(const Lens& lens, int width, int height) {
    const float near_ = .02f, across = near_ * kFrame / lens.mm;
    XMFLOAT4X4 out;
    XMStoreFloat4x4(&out, XMMatrixLookAtRH(XMLoadFloat3(&lens.at), XMLoadFloat3(&lens.target), XMVectorSet(0, 0, 1, 0)) * XMMatrixPerspectiveRH(across, across * height / width, near_, 60));
    return out;
}

gpu::View* Stage::draw(const Lens& lens, int width, int height, bool marked) {
    if (!is_open()) return nullptr;
    if (set_.live && !rounds_) refine(1);
    width = std::clamp(width, 32, 8192);
    height = std::clamp(height, 32, 8192);
    resize(width, height);
    FrameData f{};
    f.view_proj = seen_through(lens, width, height);
    f.eye = lens.at;
    f.fog = set_.fog;
    f.fog_colour = set_.fog_colour;
    f.round_mips = static_cast<float>(set_.round.size());
    std::copy(std::begin(set_.matt), std::end(set_.matt), f.matt);
    f.steep = set_.steep;
    const float far_blur = lens.mm * lens.mm / (lens.stop * std::max(lens.focus * 1000 - lens.mm, 1.f)) / kFrame * width / 2, most = std::min(width * .025f, far_blur * 2);
    f.lens = {lens.focus, far_blur, most, std::max(.5f, most * most / 700)};
    f.finish = {set_.exposure + lens.light, set_.saturation, set_.vignette, set_.bloom};
    f.cube = {set_.cube_low, set_.cube_span, static_cast<float>(set_.cube_side), 1 / 255.f};
    f.melt_edge = set_.melt_edge;

    context_->viewport(width, height);
    context_->resources(6, {round_});
    context_->pixel_shader(ps_set_);
    context_->targets(samples_.rtv, dsv_);
    const float haze = 1 - std::exp(-set_.fog * 25);   // a gap in the backdrop shows the air of the room, not a black hole
    const float empty[4] = {set_.fog_colour.x * haze, set_.fog_colour.y * haze, set_.fog_colour.z * haze, 60};
    context_->clear(samples_.rtv, empty);
    context_->clear_depth(dsv_);
    draw_pieces(f, true, marked ? chosen_ : 0);
    renderer_.lap("pieces");
    context_->no_targets();
    context_->resolve(folded_.texture, samples_.texture);

    context_->layout(nullptr);
    context_->vertex_shader(vs_whole_);
    context_->depth(depth_off_);
    if (set_.live) draw_air(lens);
    renderer_.lap("air");
    pass(ps_lens_, open_, folded_, set_.live ? &air_ : nullptr);
    renderer_.lap("lens");
    if (!glow_.empty()) {
        pass(ps_bright_, glow_[0], open_);
        for (std::size_t i = 1; i < glow_.size(); ++i) pass(ps_halve_, glow_[i], glow_[i - 1]);
        context_->blend(added_);
        for (std::size_t i = glow_.size() - 1; i > 0; --i) pass(ps_double_, glow_[i - 1], glow_[i]);
        context_->blend(opaque_);
    }
    context_->resources(9, {cube_});
    pass(ps_finish_, shown_, open_, glow_.empty() ? nullptr : &glow_[0]);
    renderer_.lap("glow, finish");
    context_->no_resources(0, 10);
    context_->no_resources(10, 2);
    context_->no_targets();
    return shown_.srv;
}

std::optional<float> Stage::distance_at(float x, float y) {
    if (!folded_.texture || x < 0 || y < 0 || x >= 1 || y >= 1) return {};
    PackedVector::HALF texel[4];
    std::memcpy(texel, context_->read(folded_.texture, static_cast<int>(x * folded_.width), static_cast<int>(y * folded_.height), 1, 1).data(), sizeof texel);
    const float far_ = PackedVector::XMConvertHalfToFloat(texel[3]);
    return far_ > 0 && far_ < 40 ? std::optional(far_) : std::nullopt;
}

}  // namespace catalog
