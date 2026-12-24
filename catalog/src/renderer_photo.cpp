// Mode::Render of a scene that is lit like a photograph (Model::photo): photo.hlsl says how its light is worked out. Here is what that needs on the card: which plants are in a picture, the maps of
// depth of the sun and of the sky, the grid of cells through which the light goes on, and in what order all of it is drawn. Everything is made with the first picture and given back when the mode is left.
#include "daylight.hpp"
#include "renderer_tools.hpp"

#include "shaders/CSFollow.h"
#include "shaders/CSMatter.h"
#include "shaders/CSShine.h"
#include "shaders/DSEarth.h"
#include "shaders/HSEarth.h"
#include "shaders/PSBeams.h"
#include "shaders/PSBloom.h"
#include "shaders/PSBloomWide.h"
#include "shaders/PSClouds.h"
#include "shaders/PSCount.h"
#include "shaders/PSCut.h"
#include "shaders/PSCutOne.h"
#include "shaders/PSEarth.h"
#include "shaders/PSFilm.h"
#include "shaders/PSGather.h"
#include "shaders/PSHard.h"
#include "shaders/PSLeaf.h"
#include "shaders/PSPanorama.h"
#include "shaders/PSSides.h"
#include "shaders/VSBehind.h"
#include "shaders/VSEarth.h"
#include "shaders/VSPlant.h"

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
constexpr UINT kEarthStones = 1024, kThrough = 2048;      // MAP_EARTH and MAP_THROUGH of photo.hlsl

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
    struct Shape { const Draw* draw; UINT indices; };   // of a leaf only one of its two sides, which lie one behind the other in the file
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
    Com<ID3D11Buffer> standing;
    Com<ID3D11ShaderResourceView> standing_view;

    Depths sun[3], near_sides, far_sides, fresh;
    Fit sun_fit[3]{}, near_fit[kSides]{}, far_fit[kSides]{};
    XMFLOAT3 near_at{1e9f, 0, 0}, wide_at{1e9f, 0, 0}, side_at[kSides]{}, sides_way[kSides]{};
    int side_next = 0;
    XMFLOAT4 sun_key{0, 0, 0, 0};
    bool sun_moved = true;           // it stands elsewhere now
    bool off_centre[3]{};            // the maps that were drawn from another point of its disc than the middle

    Com<ID3D11ShaderResourceView> table;
    Target panorama, side_light;
    Com<ID3D11ShaderResourceView> film;
    std::array<float, 10> sky_key{};

    Com<ID3D11Texture3D> cells[8];    // three of what was thrown, three of the whole, what stands there, what it throws
    Com<ID3D11ShaderResourceView> cells_view[8];
    Com<ID3D11UnorderedAccessView> cells_way[8];
    XMFLOAT3 cells_at{0, 0, 0};
    XMINT3 cells_many{0, 0, 0};
    std::array<float, 12> light_key{};
    int slabs_left = -1;              // of the light that is followed anew; -1: nothing is there yet
};

struct Renderer::PhotoShaders {
    Com<ID3D11VertexShader> plant, earth, behind;
    Com<ID3D11HullShader> hull;
    Com<ID3D11DomainShader> domain;
    Com<ID3D11PixelShader> cut, cut_one, leaf, hard, ground, clouds, panorama, sides, beams, count, gather, bloom, bloom_wide, film;
    Com<ID3D11ComputeShader> matter, shine, follow;
    Com<ID3D11Buffer> constants;
    Com<ID3D11SamplerState> outside, nearer, wrap;
    Com<ID3D11BlendState> mix, thin;
    Com<ID3D11DepthStencilState> same;
};

bool Renderer::like_a_photograph(const View& view) const {
    return model_.photo && view.only < 0 && std::none_of(model_.draws.begin(), model_.draws.end(), [](const Draw& d) { return d.skin >= 0; });
}

void Renderer::enter_photo() {
    if (!photo_shaders_) {
        auto s = std::make_shared<PhotoShaders>();
#define SHADER(kind, member, name) check(device_->Create##kind##Shader(g_##name, sizeof(g_##name), nullptr, &s->member), "shader " #name)
        SHADER(Vertex, plant, VSPlant); SHADER(Vertex, earth, VSEarth); SHADER(Vertex, behind, VSBehind); SHADER(Hull, hull, HSEarth); SHADER(Domain, domain, DSEarth);
        SHADER(Pixel, cut, PSCut); SHADER(Pixel, cut_one, PSCutOne); SHADER(Pixel, leaf, PSLeaf); SHADER(Pixel, hard, PSHard); SHADER(Pixel, ground, PSEarth); SHADER(Pixel, clouds, PSClouds);
        SHADER(Pixel, panorama, PSPanorama); SHADER(Pixel, sides, PSSides); SHADER(Pixel, beams, PSBeams); SHADER(Pixel, count, PSCount); SHADER(Pixel, gather, PSGather); SHADER(Pixel, bloom, PSBloom); SHADER(Pixel, bloom_wide, PSBloomWide);
        SHADER(Pixel, film, PSFilm); SHADER(Compute, matter, CSMatter); SHADER(Compute, shine, CSShine); SHADER(Compute, follow, CSFollow);
#undef SHADER
        s->constants = buffer(device_.Get(), sizeof(SceneData), D3D11_BIND_CONSTANT_BUFFER, nullptr);
        D3D11_SAMPLER_DESC d{D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_LESS_EQUAL, {1, 1, 1, 1}, 0, D3D11_FLOAT32_MAX};
        check(device_->CreateSamplerState(&d, &s->outside), "sampler");
        d.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
        check(device_->CreateSamplerState(&d, &s->nearer), "sampler");
        d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        d.AddressU = d.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
        check(device_->CreateSamplerState(&d, &s->wrap), "sampler");
        D3D11_BLEND_DESC b{};
        b.RenderTarget[0] = {TRUE, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR, D3D11_BLEND_OP_ADD, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
        check(device_->CreateBlendState(&b, &s->mix), "blend");
        b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        b.RenderTarget[0].DestBlend = D3D11_BLEND_SRC_ALPHA;
        check(device_->CreateBlendState(&b, &s->thin), "blend");
        D3D11_DEPTH_STENCIL_DESC z{};
        z.DepthEnable = TRUE;
        z.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        z.DepthFunc = D3D11_COMPARISON_EQUAL;
        check(device_->CreateDepthStencilState(&z, &s->same), "depth");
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
        if (const UINT half = d.index_count / 2; which == Leaves && half % 3 == 0) {   // the same leaves turned over: the shader lights both sides of one
            bool twice = half > 0;
            const auto spot = [&](UINT i) { return XMLoadFloat3(&v[index[i]].position); };
            for (UINT i = 0; i < half && twice; i += 3)
                for (UINT c = 0; c < 3 && twice; ++c) {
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
        for (UINT i = 0; i < k.indices; ++i) {
            const auto p = XMLoadFloat3(&v[index[i]].position);
            lo = XMVectorMin(lo, p);
            hi = XMVectorMax(hi, p);
        }
        const XMVECTOR middle = (lo + hi) / 2;
        float wide = 0;
        for (UINT i = 0; i < k.indices; ++i) wide = std::max(wide, XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&v[index[i]].position) - middle)));
        wide = std::sqrt(wide);
        for (std::uint32_t i = 0; i < d.instances; ++i) {
            const XMMATRIX to = XMLoadFloat3x4(&palette_[d.bone_base + i]);
            const float size = std::max({XMVectorGetX(XMVector3Length(to.r[0])), XMVectorGetX(XMVector3Length(to.r[1])), XMVectorGetX(XMVector3Length(to.r[2]))});
            kind.bones.push_back(d.bone_base + i);
            XMStoreFloat4(&kind.balls.emplace_back(), XMVectorSetW(XMVector3Transform(middle, to), wide * size + (which & Stones ? m.earth : 0)));
        }
    }
    for (auto& k : o->kinds) std::sort(k.levels.begin(), k.levels.end(), [](const auto& a, const auto& b) { return a.indices > b.indices; });
    o->standing = buffer(device_.Get(), places * 4, D3D11_BIND_SHADER_RESOURCE, nullptr, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
    check(device_->CreateShaderResourceView(o->standing.Get(), nullptr, &o->standing_view), "places");
    o->sun[0] = depths(kNear, 1);
    o->sun[1] = depths(kWide, 1);
    o->sun[2] = depths(kWide, 1);
    o->near_sides = depths(kSideNear, kSides);
    o->far_sides = depths(kSideFar, kSides);
    o->fresh = depths(kFresh, 2);

    const CD3D11_TEXTURE2D_DESC p(DXGI_FORMAT_R16G16B16A16_FLOAT, kRoundWide, kRoundHigh, 1, 0, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, D3D11_USAGE_DEFAULT, 0, 1, 0, D3D11_RESOURCE_MISC_GENERATE_MIPS);
    check(device_->CreateTexture2D(&p, nullptr, &o->panorama.texture), "no memory for the sky");
    check(device_->CreateShaderResourceView(o->panorama.texture.Get(), nullptr, &o->panorama.srv), "sky");
    const CD3D11_RENDER_TARGET_VIEW_DESC first(D3D11_RTV_DIMENSION_TEXTURE2D, p.Format, 0);
    check(device_->CreateRenderTargetView(o->panorama.texture.Get(), &first, &o->panorama.rtv), "sky");

    if (const auto& f = model_.film; f.side > 0) {
        const auto side = static_cast<UINT>(f.side);
        const CD3D11_TEXTURE3D_DESC cube(DXGI_FORMAT_R16G16B16A16_UNORM, side, side, side, 1);
        const D3D11_SUBRESOURCE_DATA cells{f.cells.data(), side * 8, side * side * 8};
        Com<ID3D11Texture3D> texture;
        check(device_->CreateTexture3D(&cube, &cells, &texture), "no memory for the film");
        check(device_->CreateShaderResourceView(texture.Get(), nullptr, &o->film), "film");
    }
    const CD3D11_TEXTURE2D_DESC row(DXGI_FORMAT_R16G16B16A16_FLOAT, kSides, 1, 1, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
    check(device_->CreateTexture2D(&row, nullptr, &o->side_light.texture), "no memory for the sky");
    check(device_->CreateShaderResourceView(o->side_light.texture.Get(), nullptr, &o->side_light.srv), "sky");
    check(device_->CreateRenderTargetView(o->side_light.texture.Get(), nullptr, &o->side_light.rtv), "sky");

    const auto& box = model_.box;
    const auto& at = model_.photo->from;
    const float half = std::min(kGrid / 2, std::max(box.hi.x - box.lo.x, box.hi.z - box.lo.z) / 2 + kCell);
    const int flat = std::max(1, static_cast<int>(std::ceil(2 * half / kCell / kSlabs))) * kSlabs, high = std::clamp(static_cast<int>(std::ceil((box.hi.y - box.lo.y) / kCell)) + 3, 4, 48);
    o->cells_many = {flat, high, flat};
    o->cells_at = {std::clamp(at[0], box.lo.x, box.hi.x) - flat * kCell / 2, box.lo.y - kCell * 1.5f, std::clamp(at[2], box.lo.z, box.hi.z) - flat * kCell / 2};
    for (int i = 0; i < 8; ++i) {
        const CD3D11_TEXTURE3D_DESC d(DXGI_FORMAT_R16G16B16A16_FLOAT, flat, high, flat, 1, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS);
        check(device_->CreateTexture3D(&d, nullptr, &o->cells[i]), "no memory for the light");
        check(device_->CreateShaderResourceView(o->cells[i].Get(), nullptr, &o->cells_view[i]), "light");
        check(device_->CreateUnorderedAccessView(o->cells[i].Get(), nullptr, &o->cells_way[i]), "light");
        const float dark[4] = {};
        context_->ClearUnorderedAccessViewFloat(o->cells_way[i].Get(), dark);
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
    put(context_.Get(), o.standing.Get(), o.all.data(), o.all.size());
    FrameData f{};
    f.view_proj = clip;
    put(context_.Get(), frame_.Get(), &f, 1);
    const UINT stride = sizeof(Vertex), offset = 0;
    context_->IASetInputLayout(mesh_layout_.Get());
    context_->IASetVertexBuffers(0, 1, vertices_.GetAddressOf(), &stride, &offset);
    context_->IASetIndexBuffer(indices_.Get(), DXGI_FORMAT_R32_UINT, 0);
    context_->VSSetShaderResources(0, 1, bones_view_.GetAddressOf());
    context_->VSSetShaderResources(23, 1, o.standing_view.GetAddressOf());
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
        ID3D11ShaderResourceView *maps[5] = {}, *through = nullptr;
        const auto bind = [&](int image, unsigned flag, ID3D11ShaderResourceView*& to) {
            if (image < 0) return;
            d.maps |= flag;
            to = maps_[image].view.Get();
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
        put(context_.Get(), object_.Get(), &d, 1);
        context_->PSSetShaderResources(1, 5, maps);
        context_->PSSetShaderResources(22, 1, &through);
        context_->VSSetShader(stones ? s.earth.Get() : s.plant.Get(), nullptr, 0);
        context_->HSSetShader(stones ? s.hull.Get() : nullptr, nullptr, 0);
        context_->DSSetShader(stones ? s.domain.Get() : nullptr, nullptr, 0);
        if (stones) context_->DSSetShaderResources(1, 5, maps);
        context_->IASetPrimitiveTopology(stones ? D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const bool cut = m.cutoff > 0 && m.base >= 0;
        ID3D11PixelShader* shader = nullptr;
        if (how == Draws::Cast && cut) shader = s.cut_one.Get();
        if (how == Draws::First && cut) shader = s.cut.Get();
        if (how == Draws::Count) shader = s.count.Get();
        if (how == Draws::Lit) shader = leaf ? s.leaf.Get() : k.which & Earth ? s.ground.Get() : s.hard.Get();
        context_->PSSetShader(shader, nullptr, 0);
        context_->RSSetState(how == Draws::Cast || how == Draws::Count || leaf || m.two_sided ? cull_none_.Get() : cull_back_.Get());
        context_->DrawIndexedInstanced(batch.shape->indices, batch.count, batch.shape->draw->first_index, static_cast<INT>(batch.shape->draw->base_vertex), 0);
    }
    ID3D11ShaderResourceView* none[5] = {};
    context_->HSSetShader(nullptr, nullptr, 0);
    context_->DSSetShader(nullptr, nullptr, 0);
    context_->DSSetShaderResources(1, 5, none);
    context_->VSSetShaderResources(23, 1, none);
}

ID3D11ShaderResourceView* Renderer::draw_photo(const View& view, int full_width, int full_height, float scale) {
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
        return day.shown.Get();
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
        const CD3D11_TEXTURE2D_DESC d(DXGI_FORMAT_R16G16B16A16_FLOAT, kTableWide, kTableHigh, 1, 1);
        const D3D11_SUBRESOURCE_DATA from{sky.data(), kTableWide * sizeof(sky[0]), 0};
        Com<ID3D11Texture2D> texture;
        check(device_->CreateTexture2D(&d, &from, &texture), "no memory for the sky");
        o.table.Reset();
        check(device_->CreateShaderResourceView(texture.Get(), nullptr, &o.table), "sky");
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
    std::vector<int> sides;   // of the sky: all at first; then those whose place the eye has left; at rest others, from ways between those before
    if (!o.side_next) {
        for (; o.side_next < kSides; ++o.side_next) {
            sides.push_back(o.side_next);
            XMStoreFloat3(&o.sides_way[o.side_next], side_way(o.side_next));
        }
    } else {
        const std::size_t most = rests ? 5 : 3;
        for (int i = 0; i < kSides && sides.size() < most; ++i)
            if (std::memcmp(&o.side_at[i], &o.near_at, sizeof(XMFLOAT3))) sides.push_back(i);
        if (rests) {
            const int slot = o.side_next % kSides;
            XMStoreFloat3(&o.sides_way[slot], side_way(o.side_next++));
            c.fresh_side = {static_cast<float>(slot), 1, 0, 0};
            if (std::find(sides.begin(), sides.end(), slot) == sides.end()) sides.push_back(slot);
        }
    }
    const Box near_box = about(o.near_at, 8, 4, 2), far_box = about(o.wide_at, 52, 40, 30);
    for (const int i : sides) {
        o.near_fit[i] = fit(XMLoadFloat3(&o.sides_way[i]), near_box, kSideNear);
        o.far_fit[i] = fit(XMLoadFloat3(&o.sides_way[i]), far_box, kSideFar);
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
    ID3D11ShaderResourceView* nothing[24] = {};
    ID3D11Buffer* constants[] = {frame_.Get(), object_.Get(), s.constants.Get()};
    ID3D11SamplerState* samplers[] = {aniso_.Get(), bilinear_.Get(), s.outside.Get(), s.nearer.Get(), s.wrap.Get()};
    put(context_.Get(), s.constants.Get(), &c, 1);
    context_->PSSetShaderResources(8, 20, nothing);
    context_->VSSetConstantBuffers(0, 3, constants);
    context_->HSSetConstantBuffers(0, 3, constants);
    context_->DSSetConstantBuffers(0, 3, constants);
    context_->PSSetConstantBuffers(0, 3, constants);
    context_->CSSetConstantBuffers(0, 3, constants);
    context_->VSSetSamplers(0, 5, samplers);
    context_->DSSetSamplers(0, 5, samplers);
    context_->PSSetSamplers(0, 5, samplers);
    context_->CSSetSamplers(0, 5, samplers);
    context_->GSSetShader(nullptr, nullptr, 0);
    context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
    context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    const auto window = [&](int w, int h) {
        const D3D11_VIEWPORT port{0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
        context_->RSSetViewports(1, &port);
    };
    const auto screen = [&](ID3D11VertexShader* vertex, ID3D11PixelShader* pixel) {
        context_->IASetInputLayout(nullptr);
        context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context_->RSSetState(cull_none_.Get());
        context_->VSSetShader(vertex, nullptr, 0);
        context_->PSSetShader(pixel, nullptr, 0);
        context_->Draw(3, 0);
    };
    if (new_sky) {
        context_->OMSetRenderTargets(1, o.panorama.rtv.GetAddressOf(), nullptr);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->PSSetShaderResources(13, 1, o.table.GetAddressOf());
        window(kRoundWide, kRoundHigh);
        screen(s.behind.Get(), s.panorama.Get());
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->GenerateMips(o.panorama.srv.Get());
        context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    }
    if (new_sky || !sides.empty()) {
        context_->OMSetRenderTargets(1, o.side_light.rtv.GetAddressOf(), nullptr);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->PSSetShaderResources(14, 1, o.panorama.srv.GetAddressOf());
        window(kSides, 1);
        screen(s.behind.Get(), s.sides.Get());
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->PSSetShaderResources(13, 2, nothing);
        context_->OMSetDepthStencilState(depth_on_.Get(), 0);
    }

    // the maps
    const auto cast = [&](const Fit& map, ID3D11DepthStencilView* into, int size, unsigned which) {
        context_->OMSetRenderTargets(0, nullptr, into);
        context_->ClearDepthStencilView(into, D3D11_CLEAR_DEPTH, 1, 0);
        window(size, size);
        draw_standing(static_cast<int>(Draws::Cast), which, map.clip, static_cast<float>(size), .3f, .8f);
    };
    for (int i = 0; i < 3 && sun_shines; ++i)
        if (sun_new[i]) cast(o.sun_fit[i], o.sun[i].dsv[0].Get(), sizes[i], i ? static_cast<unsigned>(Standing) : Standing | Stones);
    for (const int i : sides) {
        cast(o.near_fit[i], o.near_sides.dsv[i].Get(), kSideNear, Standing);
        cast(o.far_fit[i], o.far_sides.dsv[i].Get(), kSideFar, Standing);
    }
    if (c.fresh_side.y > 0) {
        cast(fresh[0], o.fresh.dsv[0].Get(), kFresh, Standing);
        cast(fresh[1], o.fresh.dsv[1].Get(), kFresh, Standing);
    }

    // the light that goes on from thing to thing
    ID3D11ShaderResourceView* maps[] = {o.sun[0].srv.Get(), o.sun[1].srv.Get(), o.sun[2].srv.Get(), o.near_sides.srv.Get(), o.far_sides.srv.Get(), o.table.Get(), o.panorama.srv.Get()};
    const std::array<float, 12> light_key{c.sun_way.x, c.sun_way.y, c.sun_way.z, p.sunlight, p.warm, p.fill, p.sky, p.clouds, p.drift, static_cast<float>(view.weather), p.dust, 1};
    const bool dark = o.slabs_left < 0;
    const XMINT3 many = o.cells_many;
    const auto work = [&](int deep) { context_->Dispatch((many.x + 3) / 4, (many.y + 3) / 4, (deep + 3) / 4); };
    if (dark) {   // what stands where: the scene drawn once from three sides
        const CD3D11_BUFFER_DESC d(static_cast<UINT>(many.x * many.y * many.z) * 5 * 4, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, D3D11_USAGE_DEFAULT, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4);
        Com<ID3D11Buffer> count;
        Com<ID3D11UnorderedAccessView> way;
        Com<ID3D11ShaderResourceView> read;
        check(device_->CreateBuffer(&d, nullptr, &count), "no memory for the light");
        check(device_->CreateUnorderedAccessView(count.Get(), nullptr, &way), "light");
        check(device_->CreateShaderResourceView(count.Get(), nullptr, &read), "light");
        const UINT zero[4] = {}, keep = 0;
        context_->ClearUnorderedAccessViewUint(way.Get(), zero);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        const XMFLOAT3 lo = o.cells_at;
        const Box all{lo, {lo.x + many.x * kCell, lo.y + many.y * kCell, lo.z + many.z * kCell}};
        for (int side = 0; side < 3; ++side) {
            const Fit map = fit(XMVectorSet(side == 0, side == 1, side == 2, 0), all, 4 * many.x);
            context_->OMSetRenderTargetsAndUnorderedAccessViews(0, nullptr, nullptr, 1, 1, way.GetAddressOf(), &keep);
            window(4 * many.x, 4 * (side == 1 ? many.z : many.y));
            draw_standing(static_cast<int>(Draws::Count), Standing | Earth, map.clip, 4.f * many.x, 0, 0);
        }
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->OMSetDepthStencilState(depth_on_.Get(), 0);
        ID3D11UnorderedAccessView* no = nullptr;
        context_->CSSetShader(s.matter.Get(), nullptr, 0);
        context_->CSSetShaderResources(28, 1, read.GetAddressOf());
        context_->CSSetUnorderedAccessViews(0, 1, o.cells_way[6].GetAddressOf(), nullptr);
        work(many.z);
        context_->CSSetUnorderedAccessViews(0, 1, &no, nullptr);
        context_->CSSetShaderResources(28, 1, nothing);
    }
    if (dark || light_key != o.light_key) o.slabs_left = 2 * kSlabs;
    o.light_key = light_key;
    if (o.slabs_left > 0) {
        ID3D11UnorderedAccessView* no[6] = {};
        const auto shine = [&] {
            ID3D11ShaderResourceView* sources[13] = {maps[0], maps[1], maps[2], maps[3], maps[4], maps[5], maps[6]};
            for (int i = 0; i < 6; ++i) sources[7 + i] = o.cells_view[i].Get();
            context_->CSSetShaderResources(8, 13, sources);
            context_->CSSetShaderResources(29, 1, o.cells_view[6].GetAddressOf());
            context_->CSSetUnorderedAccessViews(0, 1, o.cells_way[7].GetAddressOf(), nullptr);
            context_->CSSetShader(s.shine.Get(), nullptr, 0);
            work(many.z);
            context_->CSSetUnorderedAccessViews(0, 1, no, nullptr);
        };
        const auto go_on = [&](int slab, int slabs) {
            ID3D11UnorderedAccessView* to[6];
            for (int i = 0; i < 6; ++i) to[i] = o.cells_way[i].Get();
            context_->CSSetShaderResources(15, 6, nothing);
            context_->CSSetShaderResources(30, 1, o.cells_view[7].GetAddressOf());
            context_->CSSetUnorderedAccessViews(0, 6, to, nullptr);
            context_->CSSetShader(s.follow.Get(), nullptr, 0);
            c.slab = static_cast<float>(slab * (many.z / kSlabs));
            put(context_.Get(), s.constants.Get(), &c, 1);
            work(slabs * (many.z / kSlabs));
            context_->CSSetUnorderedAccessViews(0, 6, no, nullptr);
            context_->CSSetShaderResources(30, 1, nothing);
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
        context_->CSSetShaderResources(8, 24, nothing);
        context_->CSSetShader(nullptr, nullptr, 0);
    }

    // the picture: its depth first, then the light of what is seen
    const float black[4] = {};
    window(width, height);
    context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), day.depth_dsv.Get());
    context_->ClearRenderTargetView(day.light_rtv.Get(), black);
    context_->ClearDepthStencilView(day.depth_dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
    const float fine = round ? 1.f : .1f;   // a picture that moves has lighter plants
    draw_standing(static_cast<int>(Draws::First), Standing | Earth, seen, static_cast<float>(height), fine, .3f);
    ID3D11ShaderResourceView* light[6];
    for (int i = 0; i < 6; ++i) light[i] = o.cells_view[i].Get();
    context_->PSSetShaderResources(8, 7, maps);
    context_->PSSetShaderResources(15, 6, light);
    context_->PSSetShaderResources(31, 1, o.fresh.srv.GetAddressOf());
    context_->PSSetShaderResources(21, 1, o.side_light.srv.GetAddressOf());
    context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), day.depth_kept.Get());
    context_->OMSetDepthStencilState(s.same.Get(), 0);
    draw_standing(static_cast<int>(Draws::Lit), Standing | Earth, seen, static_cast<float>(height), fine, .3f);
    context_->OMSetDepthStencilState(depth_read_.Get(), 0);
    screen(s.behind.Get(), s.clouds.Get());
    if (c.air_thick > 0) {
        context_->OMSetRenderTargets(1, day.light_rtv.GetAddressOf(), nullptr);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->OMSetBlendState(s.thin.Get(), nullptr, ~0u);
        context_->PSSetShaderResources(25, 1, day.depth_srv.GetAddressOf());
        screen(s.behind.Get(), s.beams.Get());
        context_->OMSetBlendState(opaque_.Get(), nullptr, ~0u);
    }
    context_->OMSetRenderTargets(0, nullptr, nullptr);
    context_->PSSetShaderResources(8, 20, nothing);
    context_->PSSetShaderResources(31, 1, nothing);

    // from the light to the picture
    const auto pass = [&](ID3D11PixelShader* shader, const Target& to, UINT slot, ID3D11ShaderResourceView* from, int w, int h, const XMFLOAT4& what, float share = 1) {
        ObjectData d;
        d.line = what;
        put(context_.Get(), object_.Get(), &d, 1);
        const float factor[4] = {share, share, share, share};
        window(w, h);
        context_->OMSetRenderTargets(1, to.rtv.GetAddressOf(), nullptr);
        context_->OMSetBlendState(share < 1 ? s.mix.Get() : opaque_.Get(), factor, ~0u);
        context_->OMSetDepthStencilState(depth_off_.Get(), 0);
        context_->PSSetShaderResources(slot, 1, &from);
        screen(vs_screen_.Get(), shader);
        context_->OMSetRenderTargets(0, nullptr, nullptr);
        context_->PSSetShaderResources(slot, 1, nothing);
    };
    context_->PSSetShaderResources(25, 1, day.depth_srv.GetAddressOf());
    pass(s.gather.Get(), day.sum, 24, day.light_srv.Get(), width, height, {opening * height / (2 * half) / std::sqrt(static_cast<float>(kPictures)), 1 / away, 0, 0}, 1.f / (round + 1));
    context_->PSSetShaderResources(25, 1, nothing);
    ++day.rounds;
    const int across = (width + 3) / 4, down = (height + 3) / 4;
    pass(s.bloom.Get(), day.halo, 26, day.sum.srv.Get(), across, down, {static_cast<float>(width), static_cast<float>(height), 0, 0});
    for (const float step : {1.f, 3.f}) {
        pass(s.bloom_wide.Get(), day.halo_temp, 27, day.halo.srv.Get(), across, down, {step, 0, across - 1.f, down - 1.f});
        pass(s.bloom_wide.Get(), day.halo, 27, day.halo_temp.srv.Get(), across, down, {0, step, across - 1.f, down - 1.f});
    }
    const auto& made = day_picture(reduced, width, height);
    const float all_x = static_cast<float>((full_width + 3) / 4 * 4), all_y = static_cast<float>((full_height + 3) / 4 * 4);
    context_->PSSetShaderResources(27, 1, day.halo.srv.GetAddressOf());
    context_->PSSetShaderResources(28, 1, o.film.GetAddressOf());
    pass(s.film.Get(), made, 26, day.sum.srv.Get(), width, height, {width / all_x, height / all_y, (across * 4 - 2) / all_x, (down * 4 - 2) / all_y});
    context_->PSSetShaderResources(0, 24, nothing);
    context_->PSSetShaderResources(24, 5, nothing);
    return show_day(reduced, width, height, full_width, full_height, measure);
}

}  // namespace catalog
