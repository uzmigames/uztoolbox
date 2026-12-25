// Mode::Render of a scene that is lit like a photograph (Model::photo): photo.hlsl says how its light is worked out. Here is what that needs on the card: which plants are in a picture, the maps of
// depth of the sun and of the sky, the grid of cells through which the light goes on, and in what order all of it is drawn. Everything is made with the first picture and given back when the mode is left.
#include "daylight.hpp"
#include "renderer_tools.hpp"

#include "shaders/CSFollow.hpp"
#include "shaders/CSMatter.hpp"
#include "shaders/CSShine.hpp"
#include "shaders/DSEarth.hpp"
#include "shaders/HSEarth.hpp"
#include "shaders/PSBeams.hpp"
#include "shaders/PSBloom.hpp"
#include "shaders/PSBloomWide.hpp"
#include "shaders/PSClouds.hpp"
#include "shaders/PSCount.hpp"
#include "shaders/PSCut.hpp"
#include "shaders/PSCutOne.hpp"
#include "shaders/PSEarth.hpp"
#include "shaders/PSFilm.hpp"
#include "shaders/PSGather.hpp"
#include "shaders/PSHard.hpp"
#include "shaders/PSLeaf.hpp"
#include "shaders/PSPanorama.hpp"
#include "shaders/PSSides.hpp"
#include "shaders/VSBehind.hpp"
#include "shaders/VSEarth.hpp"
#include "shaders/VSPlant.hpp"

#include <DirectXPackedVector.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <map>

using namespace DirectX;

namespace catalog {
namespace {

using namespace daylight;

constexpr int kNear = 4096, kWide = 8192, kSideNear = 1024, kSideFar = 1024, kFresh = 4096;   // the maps: of the sun before the eye; of the sun over the meadow and over the country; of one side of the sky
constexpr int kPictures = 64;        // of a view at rest, brought together
constexpr int kTableWide = 128, kTableHigh = 64, kRoundWide = 512, kRoundHigh = 128;
constexpr float kCell = .625f, kGrid = 120;   // the grid of the light, metres
constexpr int kSlabs = 16;           // parts of the grid in which the light is followed anew when the sun has moved: two with every picture
constexpr XMFLOAT3 kSkyOfCycles{15.4f, 16.9f, 19.0f};     // scattered() of a sun of power 1 times this is the sky of Blender's "multiple scattering" at a strength of .115 (four heights of the sun compared, within a tenth)
constexpr unsigned kEarthStones = 1024, kThrough = 2048;      // MAP_EARTH and MAP_THROUGH of photo.hlsl

constexpr gpu::Blend kThin{true, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::SrcAlpha, gpu::RHIBlendOp::Add, gpu::RHIBlendFactor::One, gpu::RHIBlendFactor::Zero, gpu::RHIBlendOp::Add};
constexpr gpu::Depth kSame{.depthWrite = false, .depthFunc = gpu::RHICompareFunc::Equal};

struct MapData { XMFLOAT4 u, v, d, span; };
struct SceneData {   // as cbuffer Scene
    XMFLOAT3 eye; float before;
    XMFLOAT3 sun_way; float resting;
    XMFLOAT3 sun_light; float sun_wide;
    XMFLOAT3 fill_way; float fill_light;
    XMFLOAT3 sky_tint; float shown;
    XMFLOAT3 sun_tint; float cloud_light;
    float cloud_edge, drift, exposure, corners;
    float air_thick, air_forward, air_top, saturation;
    XMFLOAT2 size, planes;
    XMFLOAT3 ahead; float sharper;
    XMFLOAT3 across; float glow;
    XMFLOAT3 upward; float nothing;
    MapData sun[3], near_side[32], far_side[32];
    XMFLOAT3 cells_at; float cell;
    XMFLOAT3 cells_many; float slab;
    MapData fresh_near, fresh_wide;
    XMFLOAT4 fresh_side, film;
};
static_assert(sizeof(SceneData) % 16 == 0);

MapData told(const Fit& f) { return {f.u, f.v, f.d, f.span}; }

// The side of the sky with this number: a row that goes on for ever, of which those that follow each other are spread evenly over the upper half.
XMVECTOR side_way(int n) {
    const float y = std::clamp(halton(n + 1, 2), .012f, .995f), turn = n * 2.3999632f, r = std::sqrt(1 - y * y);
    return XMVectorSet(r * std::cos(turn), y, r * std::sin(turn), 0);
}

enum Which : unsigned { Leaves = 1, Hard = 2, Earth = 4, Stones = 8, Standing = Leaves | Hard };   // Stones: earth whose form stands up
enum class Draws { Cast, First, Lit, Count };

}  // namespace

struct Renderer::Outdoors {
    struct Shape { const Draw* draw; unsigned indices; };   // of a leaf only one of its two sides, which lie one behind the other in the file
    struct Kind {   // what a plant has of one material, in all its levels of detail
        int material = 0;
        unsigned which = 0;
        std::vector<Shape> levels;                      // the finest first
        std::vector<std::uint32_t> bones;               // one for each place, whatever level the file has there
        std::vector<XMFLOAT4> balls;                    // round each of them: where, how large
    };
    std::vector<Kind> kinds;
    std::vector<std::vector<std::uint32_t>> chosen;     // for each level of each kind
    std::vector<std::uint32_t> all;
    gpu::Ref<gpu::Buffer> standing;
    gpu::Ref<gpu::View> standing_view;

    Depths sun[3], near_sides, far_sides, fresh;
    Fit sun_fit[3]{}, near_fit[kSides]{}, far_fit[kSides]{};
    XMFLOAT3 near_at{1e9f, 0, 0}, wide_at{1e9f, 0, 0}, side_at[kSides]{}, far_side_at[kSides]{}, sides_way[kSides]{};
    int side_next = 0;
    XMFLOAT4 sun_key{0, 0, 0, 0};
    bool sun_moved = true;           // it stands elsewhere now
    bool off_centre[3]{};            // the maps that were drawn from another point of its disc than the middle

    gpu::Ref<gpu::View> table;
    Target panorama, side_light;
    gpu::Ref<gpu::View> film;
    std::array<float, 10> sky_key{};

    gpu::Ref<gpu::Texture> cells[8];    // three of what was thrown, three of the whole, what stands there, what it throws
    gpu::Ref<gpu::View> cells_view[8];
    gpu::Ref<gpu::View> cells_way[8];
    XMFLOAT3 cells_at{0, 0, 0};
    XMINT3 cells_many{0, 0, 0};
    std::array<float, 12> light_key{};
    int slabs_left = -1;              // of the light that is followed anew; -1: nothing is there yet
};

struct Renderer::PhotoShaders {
    gpu::Ref<gpu::Shader> plant, earth, behind;
    gpu::Ref<gpu::Shader> hull;
    gpu::Ref<gpu::Shader> domain;
    gpu::Ref<gpu::Shader> cut, cut_one, leaf, hard, ground, clouds, panorama, sides, beams, count, gather, bloom, bloom_wide, film;
    gpu::Ref<gpu::Shader> matter, shine, follow;
    gpu::Ref<gpu::Buffer> constants;
};

bool Renderer::like_a_photograph(const View& view) const {
    return model_.photo && view.only < 0 && std::none_of(model_.draws.begin(), model_.draws.end(), [](const Draw& d) { return d.skin >= 0; });
}

void Renderer::enter_photo() {
    if (!photo_shaders_) {
        auto s = std::make_shared<PhotoShaders>();
#define SHADER(kind, member, name) s->member = device_->shader(shader_##name, uz::RHIShaderStages::kind, #name)
        SHADER(Vertex, plant, VSPlant); SHADER(Vertex, earth, VSEarth); SHADER(Vertex, behind, VSBehind); SHADER(Hull, hull, HSEarth); SHADER(Domain, domain, DSEarth);
        SHADER(Pixel, cut, PSCut); SHADER(Pixel, cut_one, PSCutOne); SHADER(Pixel, leaf, PSLeaf); SHADER(Pixel, hard, PSHard); SHADER(Pixel, ground, PSEarth); SHADER(Pixel, clouds, PSClouds);
        SHADER(Pixel, panorama, PSPanorama); SHADER(Pixel, sides, PSSides); SHADER(Pixel, beams, PSBeams); SHADER(Pixel, count, PSCount); SHADER(Pixel, gather, PSGather); SHADER(Pixel, bloom, PSBloom); SHADER(Pixel, bloom_wide, PSBloomWide);
        SHADER(Pixel, film, PSFilm); SHADER(Compute, matter, CSMatter); SHADER(Compute, shine, CSShine); SHADER(Compute, follow, CSFollow);
#undef SHADER
        s->constants = device_->constants(sizeof(SceneData));
        photo_shaders_ = std::move(s);
    }
    if (day_->outdoors) return;
    auto o = std::make_shared<Outdoors>();
    std::map<std::pair<std::string, int>, std::size_t> known;
    std::size_t places = 0;
    for (const auto& d : model_.draws) {
        const auto& m = model_.materials[d.material];
        const auto* index = &model_.indices[d.first_index];
        const auto* v = &model_.vertices[d.base_vertex];
        const unsigned which = m.earth >= 0 ? Earth | (m.earth > 0 ? Stones : 0u) : m.cutoff > 0 && m.leaf > 0 && m.base >= 0 ? static_cast<unsigned>(Leaves) : static_cast<unsigned>(Hard);
        Outdoors::Shape k{&d, d.index_count};
        if (const unsigned half = d.index_count / 2; which == Leaves && half % 3 == 0) {   // the same leaves turned over: the shader lights both sides of one
            bool twice = half > 0;
            const auto spot = [&](unsigned i) { return XMLoadFloat3(&v[index[i]].position); };
            for (unsigned i = 0; i < half && twice; i += 3)
                for (unsigned c = 0; c < 3 && twice; ++c) {
                    const XMVECTOR p = spot(i + c);
                    twice = XMVector3Equal(p, spot(half + i)) || XMVector3Equal(p, spot(half + i + 1)) || XMVector3Equal(p, spot(half + i + 2));
                }
            if (twice) k.indices = half;
        }
        const auto& name = model_.nodes[d.node].name;   // "Oak/2": the second level of the oak
        const auto cut = name.size() > 2 && name[name.size() - 2] == '/' && std::isdigit(static_cast<unsigned char>(name.back())) ? name.size() - 2 : 0;
        const auto key = cut ? std::pair{name.substr(0, cut), d.material} : std::pair{name + '#' + std::to_string(&d - model_.draws.data()), d.material};
        const auto [found, fresh] = known.try_emplace(key, o->kinds.size());
        if (fresh) o->kinds.push_back({d.material, which, {}, {}, {}});
        auto& kind = o->kinds[found->second];
        kind.levels.push_back(k);
        places += d.instances;
        XMVECTOR lo = XMVectorReplicate(1e30f), hi = -lo;
        for (unsigned i = 0; i < k.indices; ++i) {
            const auto p = XMLoadFloat3(&v[index[i]].position);
            lo = XMVectorMin(lo, p);
            hi = XMVectorMax(hi, p);
        }
        const XMVECTOR middle = (lo + hi) / 2;
        float wide = 0;
        for (unsigned i = 0; i < k.indices; ++i) wide = std::max(wide, XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&v[index[i]].position) - middle)));
        wide = std::sqrt(wide);
        for (std::uint32_t i = 0; i < d.instances; ++i) {
            const XMMATRIX to = XMLoadFloat3x4(&palette_[d.bone_base + i]);
            const float size = std::max({XMVectorGetX(XMVector3Length(to.r[0])), XMVectorGetX(XMVector3Length(to.r[1])), XMVectorGetX(XMVector3Length(to.r[2]))});
            kind.bones.push_back(d.bone_base + i);
            XMStoreFloat4(&kind.balls.emplace_back(), XMVectorSetW(XMVector3Transform(middle, to), wide * size + (which & Stones ? m.earth : 0)));
        }
    }
    for (auto& k : o->kinds) std::sort(k.levels.begin(), k.levels.end(), [](const auto& a, const auto& b) { return a.indices > b.indices; });
    o->standing = device_->written(places * 4, uz::RHIBufferUsage::StructuredBuffer, 4);
    o->standing_view = device_->view(o->standing);
    o->sun[0] = depths(kNear, 1);
    o->sun[1] = depths(kWide, 1);
    o->sun[2] = depths(kWide, 1);
    o->near_sides = depths(kSideNear, kSides);
    o->far_sides = depths(kSideFar, kSides);
    o->fresh = depths(kFresh, 2);

    auto p = picture_of(kRoundWide, kRoundHigh, gpu::Format::RGBA16Float, gpu::Usage::ShaderResource | gpu::Usage::RenderTarget, "the sky");
    p.mipLevels = levels_of(kRoundWide, kRoundHigh);
    o->panorama.texture = device_->texture(p);
    o->panorama.srv = device_->view(o->panorama.texture, gpu::Usage::ShaderResource);
    o->panorama.rtv = device_->view(o->panorama.texture, gpu::Usage::RenderTarget, {.mips = 1});

    if (const auto& f = model_.film; f.side > 0) {
        auto cube = picture_of(f.side, f.side, gpu::Format::RGBA16Unorm, gpu::Usage::ShaderResource, "the film");
        cube.depthOrArraySize = static_cast<std::uint16_t>(f.side);
        cube.is3D = true;
        const uz::RHISubresourceData cells{f.cells.data(), cube.width * 8, cube.width * cube.width * 8};
        o->film = device_->view(device_->texture(cube, {&cells, 1}), gpu::Usage::ShaderResource);
    }
    o->side_light = target(kSides, 1, gpu::Format::RGBA16Float);

    const auto& box = model_.box;
    const auto& at = model_.photo->from;
    const float half = std::min(kGrid / 2, std::max(box.hi.x - box.lo.x, box.hi.z - box.lo.z) / 2 + kCell);
    const int flat = std::max(1, static_cast<int>(std::ceil(2 * half / kCell / kSlabs))) * kSlabs, high = std::clamp(static_cast<int>(std::ceil((box.hi.y - box.lo.y) / kCell)) + 3, 4, 48);
    o->cells_many = {flat, high, flat};
    o->cells_at = {std::clamp(at[0], box.lo.x, box.hi.x) - flat * kCell / 2, box.lo.y - kCell * 1.5f, std::clamp(at[2], box.lo.z, box.hi.z) - flat * kCell / 2};
    for (int i = 0; i < 8; ++i) {
        auto d = picture_of(flat, high, gpu::Format::RGBA16Float, gpu::Usage::ShaderResource | gpu::Usage::UnorderedAccess, "the light");
        d.depthOrArraySize = static_cast<std::uint16_t>(flat);
        d.is3D = true;
        o->cells[i] = device_->texture(d);   // it begins dark
        o->cells_view[i] = device_->view(o->cells[i], gpu::Usage::ShaderResource);
        o->cells_way[i] = device_->view(o->cells[i], gpu::Usage::UnorderedAccess);
    }
    day_->outdoors = std::move(o);
}

// Draws what a map or the picture shows: only the places that touch it, and of each plant the coarsest level that has `fine` triangles for each square of a pixel its radius is long. least: pixels; what
// is smaller is left out.
void Renderer::draw_standing(int as, unsigned which, const XMFLOAT4X4& clip, float pixels, float fine, float least) {
    auto& o = *day_->outdoors;
    const auto& s = *photo_shaders_;
    const auto how = static_cast<Draws>(as);
    XMFLOAT4 planes[6];
    for (int i = 0; i < 6; ++i) {
        const int axis = i / 2;
        const auto side = [&](int row) { return i % 2 ? clip.m[row][3] - clip.m[row][axis] : axis == 2 ? clip.m[row][2] : clip.m[row][3] + clip.m[row][axis]; };
        XMStoreFloat4(&planes[i], XMPlaneNormalize(XMVectorSet(side(0), side(1), side(2), side(3))));
    }
    const float tall = std::sqrt(clip.m[0][1] * clip.m[0][1] + clip.m[1][1] * clip.m[1][1] + clip.m[2][1] * clip.m[2][1]) * pixels / 2;   // pixels of a metre that is one metre away; of a map, wherever it is
    o.all.clear();
    std::size_t list = 0;
    struct Batch { const Outdoors::Kind* kind; const Outdoors::Shape* shape; std::uint32_t first, count; };
    std::vector<Batch> batches;
    for (const auto& k : o.kinds) {
        if (!(k.which & which)) continue;
        const std::size_t levels = k.levels.size();
        if (o.chosen.size() < levels) o.chosen.resize(levels);
        for (list = 0; list < levels; ++list) o.chosen[list].clear();
        for (std::size_t p = 0; p < k.balls.size(); ++p) {
            const auto& b = k.balls[p];
            bool in = true;
            for (int side = 0; side < 6 && in; ++side) in = planes[side].x * b.x + planes[side].y * b.y + planes[side].z * b.z + planes[side].w > -b.w;
            if (!in) continue;
            const float away = clip.m[0][3] * b.x + clip.m[1][3] * b.y + clip.m[2][3] * b.z + clip.m[3][3], wide = b.w * tall / std::max(away, b.w * .5f);
            if (wide < least) continue;
            std::size_t level = levels - 1;
            while (level > 0 && k.levels[level].indices < 3 * fine * wide * wide) --level;
            o.chosen[level].push_back(k.bones[p]);
        }
        for (list = 0; list < levels; ++list) {
            if (o.chosen[list].empty()) continue;
            batches.push_back({&k, &k.levels[list], static_cast<std::uint32_t>(o.all.size()), static_cast<std::uint32_t>(o.chosen[list].size())});
            o.all.insert(o.all.end(), o.chosen[list].begin(), o.chosen[list].end());
        }
    }
    if (o.all.empty()) return;
    context_->write(o.standing, o.all.data(), o.all.size() * 4);
    FrameData f{};
    f.view_proj = clip;
    context_->write(frame_, &f, sizeof f);
    context_->layout(mesh_layout_);
    context_->vertices(vertices_, sizeof(Vertex));
    context_->indices(indices_);
    context_->resources(0, {bones_view_});
    context_->resources(23, {o.standing_view});
    for (const auto& batch : batches) {
        const auto& k = *batch.kind;
        const auto& m = model_.materials[k.material];
        const bool leaf = k.which == Leaves, stones = k.which & Stones && how != Draws::Count;
        ObjectData d;
        d.color = m.color;
        d.cutoff = m.cutoff;
        d.emissive = m.emissive;
        d.metallic = m.metallic;
        d.roughness = m.roughness;
        d.line = {m.through >= 0 ? m.through_by : m.leaf, static_cast<float>(batch.first), stones ? m.earth : 0, 0};
        gpu::View* maps[5] = {}, *through = nullptr;
        const auto bind = [&](int image, unsigned flag, gpu::View* & to) {
            if (image < 0) return;
            d.maps |= flag;
            to = maps_[image].view;
        };
        bind(m.base, MapColor, maps[0]);
        bind(m.normal, MapNormal, maps[1]);
        bind(m.orm, MapOrm, maps[2]);
        bind(m.glow, MapGlow, maps[4]);
        if (leaf) {
            d.maps |= kLeaf;
            bind(m.through, kThrough, through);
        }
        if (k.which & Earth) d.maps |= kEarthStones;
        context_->write(object_, &d, sizeof d);
        context_->resources(1, maps);
        context_->resources(22, {through});
        context_->vertex_shader(stones ? s.earth : s.plant);
        context_->hull_shader(stones ? s.hull : nullptr);
        context_->domain_shader(stones ? s.domain : nullptr);
        context_->topology(stones ? gpu::Topology::PatchList3 : gpu::Topology::TriangleList);
        const bool cut = m.cutoff > 0 && m.base >= 0;
        gpu::Shader* shader = nullptr;
        if (how == Draws::Cast && cut) shader = s.cut_one;
        if (how == Draws::First && cut) shader = s.cut;
        if (how == Draws::Count) shader = s.count;
        if (how == Draws::Lit) shader = leaf ? s.leaf : k.which & Earth ? s.ground : s.hard;
        context_->pixel_shader(shader);
        context_->raster(how == Draws::Cast || how == Draws::Count || leaf || m.two_sided ? cull_none_ : cull_back_);
        context_->draw_indexed(batch.shape->indices, batch.count, batch.shape->draw->first_index, static_cast<int>(batch.shape->draw->base_vertex));
    }
    context_->hull_shader(nullptr);
    context_->domain_shader(nullptr);
    context_->no_resources(23, 1);
}

gpu::View* Renderer::draw_photo(const View& view, int full_width, int full_height, float scale) {
    day_canvas(full_width, full_height);
    pose(view);
    enter_photo();
    auto& day = *day_;
    auto& o = *day.outdoors;
    const auto& s = *photo_shaders_;
    const bool reduced = scale < 1, measure = begin_clock();
    const int width = reduced ? std::max(16, static_cast<int>(std::lround(full_width * scale))) : full_width;
    const int height = reduced ? std::max(16, static_cast<int>(std::lround(full_height * scale))) : full_height;
    const bool same = view == day.view && width == day.view_width && height == day.view_height;
    day.left = 0;          // of the maps of the ordinary day: none are wanted here,
    day.box_only = -2;     // and it makes its own again when it comes back
    day.wanted = kPictures;
    if (same && day.rounds >= day.wanted) {   // it does not get better any more
        if (measure) end_clock();
        return day.shown;
    }
    if (!same) day.rounds = 0;
    day.view = view;
    day.view_width = width;
    day.view_height = height;
    const int round = day.rounds;

    // the light, from the numbers of the photograph
    Photo p = view.photo ? *view.photo : *model_.photo;
    const bool closed = view.weather == Weather::Overcast;
    if (view.weather == Weather::Evening) {
        p.sun_height = std::min(p.sun_height, 8.f);
        p.warm = std::max(p.warm, 1.6f);
        p.exposure *= 1.5f;
    }
    if (closed) {
        p.sunlight = 0;
        p.fill *= .5f;
        p.exposure *= 1.9f;
    }
    const float up_ = p.sun_height * XM_PI / 180, turn = view.sun * XM_PI / 180 + view.sun_from, low = std::exp(-.11f / std::max(.05f, std::sin(up_)) * p.warm);
    const XMVECTOR sun = XMVectorSet(std::sin(turn) * std::cos(up_), std::sin(up_), std::cos(turn) * std::cos(up_), 0);
    SceneData c{};
    XMStoreFloat3(&c.sun_way, sun);
    c.sun_tint = closed ? XMFLOAT3{1, 1, 1} : XMFLOAT3{1, .55f + .45f * low, .22f + .72f * low * low};
    XMStoreFloat3(&c.sun_light, XMLoadFloat3(&c.sun_tint) * (6.5f * p.sunlight));
    c.sun_wide = std::tan(.35f * XM_PI / 180);
    XMStoreFloat3(&c.fill_way, XMVector3Normalize(XMVectorSet(-.35f, .55f, .75f, 0)));
    c.fill_light = p.fill / (XM_PI * .25f);
    XMStoreFloat3(&c.sky_tint, XMLoadFloat3(&kSkyOfCycles) * p.sky);
    c.shown = p.shown;
    c.cloud_light = closed || p.clouds > 0 ? .115f * p.sky : 0;
    c.cloud_edge = closed ? .1f : .70f - .22f * p.clouds;
    c.drift = p.drift;
    c.exposure = p.exposure;
    c.corners = p.corners;
    c.air_thick = p.air;
    c.air_forward = .45f;
    c.air_top = 39;
    c.saturation = .94f;
    c.size = {static_cast<float>(width), static_cast<float>(height)};
    c.glow = 4;
    c.film = {model_.film.low, model_.film.span, static_cast<float>(model_.film.side), 0};
    c.before = static_cast<float>(round);
    c.sharper = round ? -2.f : -.7f;

    // the camera
    const float aspect = static_cast<float>(full_width) / full_height, away = view.camera.away(aspect), half = view.camera.extent(aspect) / away;
    const auto back = camera_direction(view.camera);
    const XMVECTOR toward = XMLoadFloat3(&back), right = to_world(view.camera, 1, 0, 0), up = to_world(view.camera, 0, 1, 0);
    XMVECTOR eye = XMLoadFloat3(&view.camera.target) + toward * away;
    XMFLOAT3 foot;
    XMStoreFloat3(&foot, eye);
    const float opening = std::min(p.lens, away * .01f), r = std::sqrt((round + .5f) / kPictures) * opening, lens_x = r * std::cos(round * 2.3999632f), lens_y = r * std::sin(round * 2.3999632f);   // each picture looks through another place of the lens
    eye += right * lens_x + up * lens_y;
    const float shift_x = lens_x / (away * half * aspect), shift_y = lens_y / (away * half), near_ = std::min(.08f, away * .05f), far_ = 1400;
    XMStoreFloat3(&c.eye, eye);
    XMStoreFloat3(&c.ahead, -toward - right * (half * aspect * shift_x) - up * (half * shift_y));
    XMStoreFloat3(&c.across, right * half * aspect);
    XMStoreFloat3(&c.upward, up * half);
    c.planes = day.planes = {near_, far_};
    XMFLOAT4X4 seen;
    XMStoreFloat4x4(&seen, XMMatrixLookToRH(eye, -toward, up) * XMMatrixPerspectiveRH(2 * half * aspect * near_, 2 * half * near_, near_, far_));
    const float x = (round ? halton(round, 2) - .5f : 0) * 2 / width + shift_x, y = (round ? halton(round, 3) - .5f : 0) * 2 / height + shift_y;   // and through another part of the pixel
    for (int i = 0; i < 4; ++i) {
        seen.m[i][0] += x * seen.m[i][3];
        seen.m[i][1] += y * seen.m[i][3];
    }

    // where the maps lie: those of what is near go with the eye, in steps
    const auto& box = model_.box;
    const float level = std::max(1e-3f, std::hypot(back.x, back.z)), flat_x = -back.x / level, flat_z = -back.z / level;
    const auto follow = [&](XMFLOAT3& at, float before_it, float slack) {
        const XMFLOAT3 to{foot.x + flat_x * before_it, foot.y, foot.z + flat_z * before_it};
        if (std::hypot(at.x - to.x, at.z - to.z) < slack && std::abs(at.y - to.y) < slack) return false;
        at = to;
        return true;
    };
    const auto about = [&](const XMFLOAT3& at, float wide, float below, float above) {
        const float floor_ = std::clamp(at.y - below, box.lo.y, std::max(box.lo.y, box.hi.y - 1));
        return Box{{at.x - wide, floor_, at.z - wide}, {at.x + wide, std::min(floor_ + below + above, box.hi.y + .5f), at.z + wide}};
    };
    const bool near_moved = follow(o.near_at, 5, 2.5f), wide_moved = follow(o.wide_at, 14, 7);
    const Box boxes[3] = {about(o.near_at, 8, 4, 2), about(o.wide_at, 26, 40, 17), box};
    const XMFLOAT4 sun_key{c.sun_way.x, c.sun_way.y, c.sun_way.z, p.sunlight > 0 ? 1.f : 0.f};
    if (std::memcmp(&sun_key, &o.sun_key, sizeof sun_key)) {
        o.sun_key = sun_key;
        o.sun_moved = true;
    }

    // the sky as a table, and once more with its clouds
    const std::array<float, 10> sky_key{p.sun_height, p.dust, turn, p.sky, p.clouds, p.drift, p.warm, static_cast<float>(view.weather), p.fill, 1};
    const bool new_sky = sky_key != o.sky_key;
    if (new_sky && (o.sky_key[0] != p.sun_height || o.sky_key[1] != p.dust || !o.table)) {
        std::vector<PackedVector::XMHALF4> sky(std::size_t(kTableWide) * kTableHigh);
        const Air air{p.sun_height, 0, 1, .2f + 2 * p.dust, 0, {0, 0, 0}, 1};
        const XMVECTOR to = XMVectorSet(0, std::sin(up_), std::cos(up_), 0);
        for (int j = 0; j < kTableHigh; ++j) for (int i = 0; i < kTableWide; ++i) {
            const float high = std::pow(j / (kTableHigh - 1.f), 2.f), flat = std::sqrt(1 - high * high), a = i * XM_PI / (kTableWide - 1);
            PackedVector::XMStoreHalf4(&sky[std::size_t(j) * kTableWide + i], scattered(air, to, XMVectorSet(std::sin(a) * flat, high, std::cos(a) * flat, 0)));
        }
        const uz::RHISubresourceData from{sky.data(), static_cast<std::uint32_t>(kTableWide * sizeof(sky[0]))};
        o.table = device_->view(device_->texture(picture_of(kTableWide, kTableHigh, gpu::Format::RGBA16Float, gpu::Usage::ShaderResource, "the sky"), {&from, 1}), gpu::Usage::ShaderResource);
    }
    o.sky_key = sky_key;

    // which maps are drawn anew
    const bool rests = round > 0, sun_shines = p.sunlight > 0;
    bool sun_new[3] = {o.sun_moved || near_moved, o.sun_moved || wide_moved, o.sun_moved};
    if (rests) sun_new[round % 2 ? 0 : round % 4 ? 1 : 2] = true;   // at rest each picture has one of them from a new point of the disc: the shadows of what is near are the sharpest and get the most
    else if (!o.sun_moved) for (int i = 0, left = 1; i < 3; ++i)     // and when it is left they come back to the middle one by one
        if (o.off_centre[i] && !sun_new[i] && left-- > 0) sun_new[i] = true;
    const auto from_sun = [&](int n) {   // the disc of the sun, point by point
        if (!rests) return sun;
        const XMVECTOR side = XMVector3Normalize(XMVector3Cross(XMVectorSet(0, 1, 0, 0), sun)), over = XMVector3Cross(sun, side);
        const float far_out = c.sun_wide * std::sqrt(std::fmod((n + .5f) * .7548777f, 1.f)), a = n * 2.3999632f;
        return XMVector3Normalize(sun + side * (far_out * std::cos(a)) + over * (far_out * std::sin(a)));
    };
    o.sun_moved = false;
    c.resting = rests;
    const int sizes[3] = {kNear, kWide, kWide};
    for (int i = 0; i < 3; ++i) {
        if (sun_new[i]) {
            o.sun_fit[i] = fit(from_sun(round / (i ? 4 : 2)), boxes[i], sizes[i]);
            o.off_centre[i] = rests;
        }
        c.sun[i] = told(o.sun_fit[i]);
    }
    bool far_new[kSides]{};   // the wide map of a side stays as it is while neither its way nor its place has changed
    std::vector<int> sides;   // of the sky: all at first; then those whose place the eye has left; at rest others, from ways between those before
    if (!o.side_next) {
        for (; o.side_next < kSides; ++o.side_next) {
            sides.push_back(o.side_next);
            XMStoreFloat3(&o.sides_way[o.side_next], side_way(o.side_next));
            far_new[o.side_next] = true;
        }
    } else {
        const std::size_t most = rests ? 5 : 3;
        for (int i = 0; i < kSides && sides.size() < most; ++i)
            if (std::memcmp(&o.side_at[i], &o.near_at, sizeof(XMFLOAT3))) sides.push_back(i);
        if (rests) {
            const int slot = o.side_next % kSides;
            XMStoreFloat3(&o.sides_way[slot], side_way(o.side_next++));
            far_new[slot] = true;
            c.fresh_side = {static_cast<float>(slot), 1, 0, 0};
            if (std::find(sides.begin(), sides.end(), slot) == sides.end()) sides.push_back(slot);
        }
    }
    const Box near_box = about(o.near_at, 8, 4, 2), far_box = about(o.wide_at, 52, 40, 30);
    for (const int i : sides) {
        o.near_fit[i] = fit(XMLoadFloat3(&o.sides_way[i]), near_box, kSideNear);
        if (std::memcmp(&o.far_side_at[i], &o.wide_at, sizeof(XMFLOAT3))) far_new[i] = true;
        if (far_new[i]) o.far_fit[i] = fit(XMLoadFloat3(&o.sides_way[i]), far_box, kSideFar);
        o.far_side_at[i] = o.wide_at;
        o.side_at[i] = o.near_at;
    }
    for (int i = 0; i < kSides; ++i) {
        c.near_side[i] = told(o.near_fit[i]);
        c.far_side[i] = told(o.far_fit[i]);
    }
    Fit fresh[2];
    if (c.fresh_side.y > 0) {
        const XMVECTOR way = XMLoadFloat3(&o.sides_way[static_cast<int>(c.fresh_side.x)]);
        c.fresh_near = told(fresh[0] = fit(way, near_box, kFresh));
        c.fresh_wide = told(fresh[1] = fit(way, boxes[1], kFresh));
    }
    c.cells_at = o.cells_at;
    c.cell = kCell;
    c.cells_many = {static_cast<float>(o.cells_many.x), static_cast<float>(o.cells_many.y), static_cast<float>(o.cells_many.z)};

    // ready to draw
    context_->write(s.constants, &c, sizeof c);
    context_->no_resources(8, 20);
    context_->constants(0, {frame_, object_, s.constants});
    context_->blend(opaque_);
    context_->depth(depth_on_);
    const auto window = [&](int w, int h) {
        context_->viewport(w, h);
    };
    const auto screen = [&](gpu::Shader* vertex, gpu::Shader* pixel) {
        context_->layout(nullptr);
        context_->topology(gpu::Topology::TriangleList);
        context_->raster(cull_none_);
        context_->vertex_shader(vertex);
        context_->pixel_shader(pixel);
        context_->draw(3);
    };
    if (new_sky) {
        context_->targets(o.panorama.rtv);
        context_->depth(depth_off_);
        context_->resources(13, {o.table});
        window(kRoundWide, kRoundHigh);
        screen(s.behind, s.panorama);
        context_->no_targets();
        context_->generate_mips(o.panorama.srv);
        context_->depth(depth_on_);
    }
    if (new_sky || !sides.empty()) {
        context_->targets(o.side_light.rtv);
        context_->depth(depth_off_);
        context_->resources(14, {o.panorama.srv});
        window(kSides, 1);
        screen(s.behind, s.sides);
        context_->no_targets();
        context_->no_resources(13, 2);
        context_->depth(depth_on_);
    }

    lap("sky");
    // the maps
    const auto cast = [&](const Fit& map, gpu::View* into, int size, unsigned which) {
        context_->targets(nullptr, into);
        context_->clear_depth(into);
        window(size, size);
        draw_standing(static_cast<int>(Draws::Cast), which, map.clip, static_cast<float>(size), .3f, .8f);
    };
    for (int i = 0; i < 3 && sun_shines; ++i)
        if (sun_new[i]) cast(o.sun_fit[i], o.sun[i].dsv[0], sizes[i], i ? static_cast<unsigned>(Standing) : Standing | Stones);
    for (const int i : sides) {
        cast(o.near_fit[i], o.near_sides.dsv[i], kSideNear, Standing);
        if (far_new[i]) cast(o.far_fit[i], o.far_sides.dsv[i], kSideFar, Standing);
    }
    if (c.fresh_side.y > 0) {
        cast(fresh[0], o.fresh.dsv[0], kFresh, Standing);
        cast(fresh[1], o.fresh.dsv[1], kFresh, Standing);
    }

    lap("maps");
    // the light that goes on from thing to thing
    gpu::View* maps[] = {o.sun[0].srv, o.sun[1].srv, o.sun[2].srv, o.near_sides.srv, o.far_sides.srv, o.table, o.panorama.srv};
    const std::array<float, 12> light_key{c.sun_way.x, c.sun_way.y, c.sun_way.z, p.sunlight, p.warm, p.fill, p.sky, p.clouds, p.drift, static_cast<float>(view.weather), p.dust, 1};
    const bool dark = o.slabs_left < 0;
    const XMINT3 many = o.cells_many;
    const auto work = [&](int deep) { context_->dispatch((many.x + 3) / 4, (many.y + 3) / 4, (deep + 3) / 4); };
    if (dark) {   // what stands where: the scene drawn once from three sides
        const auto count = device_->buffer(static_cast<std::size_t>(many.x) * many.y * many.z * 5 * 4, uz::RHIBufferUsage::StructuredBuffer | uz::RHIBufferUsage::UnorderedAccess, nullptr, 4, "the light");   // it begins with zeros
        const auto way = device_->view(count, gpu::Usage::UnorderedAccess), read = device_->view(count);
        context_->depth(depth_off_);
        const XMFLOAT3 lo = o.cells_at;
        const Box all{lo, {lo.x + many.x * kCell, lo.y + many.y * kCell, lo.z + many.z * kCell}};
        for (int side = 0; side < 3; ++side) {
            const Fit map = fit(XMVectorSet(side == 0, side == 1, side == 2, 0), all, 4 * many.x);
            context_->pixel_writes(1, way);
            window(4 * many.x, 4 * (side == 1 ? many.z : many.y));
            draw_standing(static_cast<int>(Draws::Count), Standing | Earth, map.clip, 4.f * many.x, 0, 0);
        }
        context_->no_targets();
        context_->depth(depth_on_);
        context_->compute_shader(s.matter);
        context_->compute_resources(28, {read});
        context_->compute_writes(0, {o.cells_way[6]});
        work(many.z);
        context_->no_compute_writes();
        context_->no_compute_resources(28, 1);
    }
    if (dark || light_key != o.light_key) o.slabs_left = 2 * kSlabs;
    o.light_key = light_key;
    if (o.slabs_left > 0) {
        const auto shine = [&] {
            gpu::View* sources[13] = {maps[0], maps[1], maps[2], maps[3], maps[4], maps[5], maps[6]};
            for (int i = 0; i < 6; ++i) sources[7 + i] = o.cells_view[i];
            context_->compute_resources(8, sources);
            context_->compute_resources(29, {o.cells_view[6]});
            context_->compute_writes(0, {o.cells_way[7]});
            context_->compute_shader(s.shine);
            work(many.z);
            context_->no_compute_writes();
        };
        const auto go_on = [&](int slab, int slabs) {
            gpu::View* to[6];
            for (int i = 0; i < 6; ++i) to[i] = o.cells_way[i];
            context_->no_compute_resources(15, 6);
            context_->compute_resources(30, {o.cells_view[7]});
            context_->compute_writes(0, to);
            context_->compute_shader(s.follow);
            c.slab = static_cast<float>(slab * (many.z / kSlabs));
            context_->write(s.constants, &c, sizeof c);
            work(slabs * (many.z / kSlabs));
            context_->no_compute_writes();
            context_->no_compute_resources(30, 1);
        };
        if (dark) for (int i = 0; i < 2; ++i) {   // the first picture has the light already
            shine();
            go_on(0, kSlabs);
        }
        if (o.slabs_left % kSlabs == 0) shine();
        go_on(kSlabs - 1 - (o.slabs_left - 1) % kSlabs, 1);
        --o.slabs_left;
        if (o.slabs_left % kSlabs) {
            go_on(kSlabs - 1 - (o.slabs_left - 1) % kSlabs, 1);
            --o.slabs_left;
        }
        context_->no_compute_resources(8, 24);
        context_->compute_shader(nullptr);
    }

    lap("cells");
    // the picture: its depth first, then the light of what is seen
    const float black[4] = {};
    window(width, height);
    context_->targets(day.light_rtv, day.depth_dsv);
    context_->clear(day.light_rtv, black);
    context_->clear_depth(day.depth_dsv);
    const float fine = round ? 1.f : .1f;   // a picture that moves has lighter plants
    draw_standing(static_cast<int>(Draws::First), Standing | Earth, seen, static_cast<float>(height), fine, .3f);
    lap("depth");
    gpu::View* light[6];
    for (int i = 0; i < 6; ++i) light[i] = o.cells_view[i];
    context_->resources(8, maps);
    context_->resources(15, light);
    context_->resources(31, {o.fresh.srv});
    context_->resources(21, {o.side_light.srv});
    context_->targets(day.light_rtv, day.depth_kept);
    context_->depth(kSame);
    draw_standing(static_cast<int>(Draws::Lit), Standing | Earth, seen, static_cast<float>(height), fine, .3f);
    lap("light");
    context_->depth(depth_read_);
    screen(s.behind, s.clouds);
    if (c.air_thick > 0) {
        context_->targets(day.light_rtv);
        context_->depth(depth_off_);
        context_->blend(kThin);
        context_->resources(25, {day.depth_srv});
        screen(s.behind, s.beams);
        context_->blend(opaque_);
    }
    context_->no_targets();
    context_->no_resources(8, 20);
    context_->no_resources(31, 1);

    lap("air");
    // from the light to the picture
    const auto pass = [&](gpu::Shader* shader, const Target& to, unsigned slot, gpu::View* from, int w, int h, const XMFLOAT4& what, float share = 1) {
        ObjectData d;
        d.line = what;
        context_->write(object_, &d, sizeof d);
        window(w, h);
        context_->targets(to.rtv);
        context_->blend(share < 1 ? mix_ : opaque_, share);
        context_->depth(depth_off_);
        context_->resources(slot, {from});
        screen(vs_screen_, shader);
        context_->no_targets();
        context_->no_resources(slot, 1);
    };
    context_->resources(25, {day.depth_srv});
    pass(s.gather, day.sum, 24, day.light_srv, width, height, {opening * height / (2 * half) / std::sqrt(static_cast<float>(kPictures)), 1 / away, 0, 0}, 1.f / (round + 1));
    context_->no_resources(25, 1);
    ++day.rounds;
    const int across = (width + 3) / 4, down = (height + 3) / 4;
    pass(s.bloom, day.halo, 26, day.sum.srv, across, down, {static_cast<float>(width), static_cast<float>(height), 0, 0});
    for (const float step : {1.f, 3.f}) {
        pass(s.bloom_wide, day.halo_temp, 27, day.halo.srv, across, down, {step, 0, across - 1.f, down - 1.f});
        pass(s.bloom_wide, day.halo, 27, day.halo_temp.srv, across, down, {0, step, across - 1.f, down - 1.f});
    }
    const auto& made = day_picture(reduced, width, height);
    const float all_x = static_cast<float>((full_width + 3) / 4 * 4), all_y = static_cast<float>((full_height + 3) / 4 * 4);
    context_->resources(27, {day.halo.srv});
    context_->resources(28, {o.film});
    pass(s.film, made, 26, day.sum.srv, width, height, {width / all_x, height / all_y, (across * 4 - 2) / all_x, (down * 4 - 2) / all_y});
    context_->no_resources(0, 24);
    context_->no_resources(24, 5);
    return show_day(reduced, width, height, full_width, full_height, measure);
}

}  // namespace catalog
