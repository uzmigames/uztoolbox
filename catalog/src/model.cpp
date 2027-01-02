#include "hues.hpp"
#include "model.hpp"

#pragma warning(push, 0)
#define CGLTF_IMPLEMENTATION
#include <cgltf.h>
#include <nlohmann/json.hpp>
#pragma warning(pop)

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>

using namespace DirectX;

namespace catalog {
namespace {

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error("Model: " + what); }

struct Bytes { std::unique_ptr<std::uint8_t[]> data; std::size_t size; };
Bytes read_file(const std::filesystem::path& file) {   // a big one by several threads: most of the time goes into taking the memory
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) fail("cannot open the file");
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size < 20 || size > (std::streamoff{1} << 31)) fail("unexpected file size");
    Bytes bytes{std::make_unique_for_overwrite<std::uint8_t[]>(static_cast<std::size_t>(size)), static_cast<std::size_t>(size)};
    constexpr std::streamoff kPart = 16 << 20;
    const auto part = [&](std::ifstream& from, std::streamoff at) {
        from.seekg(at);
        return static_cast<bool>(from.read(reinterpret_cast<char*>(bytes.data.get()) + at, std::min(kPart, size - at)));
    };
    std::atomic<std::streamoff> next = 0;
    std::atomic<bool> good = true;
    const auto read = [&](std::ifstream& from) { for (std::streamoff at; good && (at = next.fetch_add(kPart)) < size;) if (!part(from, at)) good = false; };
    std::vector<std::future<void>> others;
    for (int i = 1; i < std::min<std::streamoff>(4, (size + kPart - 1) / kPart); ++i)
        others.push_back(std::async(std::launch::async, [&] { std::ifstream own(file, std::ios::binary); read(own); }));
    read(in);
    for (auto& o : others) o.get();
    if (!good) fail("cannot read the file");
    return bytes;
}

const cgltf_accessor* attribute(const cgltf_primitive& p, cgltf_attribute_type type) {
    for (cgltf_size i = 0; i < p.attributes_count; ++i)
        if (p.attributes[i].type == type && p.attributes[i].index == 0) return p.attributes[i].data;
    return nullptr;
}

std::vector<float> floats(const cgltf_accessor* a) {
    std::vector<float> out(a->count * cgltf_num_components(a->type));
    if (cgltf_accessor_unpack_floats(a, out.data(), out.size()) != out.size()) fail("unreadable accessor");
    return out;
}

// Tangents for a mesh that brings none, the way the bake made them (MikkTSpace): the direction of U of every face, laid on
// the plane of the vertex normal and weighted by the angle of the corner.
void make_tangents(Vertex* v, std::size_t count, const std::uint32_t* index, std::size_t corners) {
    std::vector<XMFLOAT3> sums[2]{std::vector<XMFLOAT3>(count, XMFLOAT3{0, 0, 0}), std::vector<XMFLOAT3>(count, XMFLOAT3{0, 0, 0})};   // of plain and of mirrored faces
    for (std::size_t i = 0; i < corners; i += 3) {
        const Vertex* c[3] = {&v[index[i]], &v[index[i + 1]], &v[index[i + 2]]};
        const auto at = [&](int k) { return XMLoadFloat3(&c[k % 3]->position); };
        const float u1 = c[1]->uv.x - c[0]->uv.x, u2 = c[2]->uv.x - c[0]->uv.x, w1 = c[0]->uv.y - c[1]->uv.y, w2 = c[0]->uv.y - c[2]->uv.y;   // V upwards
        const float area = u1 * w2 - u2 * w1;
        if (area == 0) continue;
        const XMVECTOR along = ((at(1) - at(0)) * w2 - (at(2) - at(0)) * w1) * (area < 0 ? -1.f : 1.f);
        for (int k = 0; k < 3; ++k) {
            const XMVECTOR n = XMLoadFloat3(&c[k]->normal);
            const auto flat = [&](XMVECTOR d) { return XMVector3Normalize(d - n * XMVector3Dot(n, d)); };
            const float angle = XMVectorGetX(XMVector3AngleBetweenNormals(flat(at(k + 1) - at(k)), flat(at(k + 2) - at(k))));
            auto& sum = sums[area < 0][index[i + k]];
            XMStoreFloat3(&sum, XMLoadFloat3(&sum) + flat(along) * angle);
        }
    }
    for (std::size_t i = 0; i < count; ++i) {
        const auto length = [&](int side) { return XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&sums[side][i]))); };
        const int side = length(1) > length(0);
        if (!(length(side) > 0)) continue;   // no UV here: the default stays
        XMFLOAT3 t;
        XMStoreFloat3(&t, XMVector3Normalize(XMLoadFloat3(&sums[side][i])));
        v[i].tangent = {t.x, t.y, t.z, side ? -1.f : 1.f};
    }
}

void read_primitive(const cgltf_primitive& p, Model& model) {
    const auto* position = attribute(p, cgltf_attribute_type_position);
    if (!position) fail("a mesh without positions");
    const std::size_t base = model.vertices.size(), count = position->count;
    model.vertices.resize(base + count);
    Vertex* v = model.vertices.data() + base;
    const auto each = [&](cgltf_attribute_type type, std::size_t width, auto&& put) {
        const auto* a = attribute(p, type);
        if (!a) return false;
        if (a->count != count || cgltf_num_components(a->type) < width) fail("inconsistent vertex data");
        const auto values = floats(a);
        const auto stride = cgltf_num_components(a->type);
        for (std::size_t i = 0; i < count; ++i) put(v[i], values.data() + i * stride);
        return true;
    };
    each(cgltf_attribute_type_position, 3, [](Vertex& o, const float* f) { o.position = {f[0], f[1], f[2]}; });
    const bool normals = each(cgltf_attribute_type_normal, 3, [](Vertex& o, const float* f) { o.normal = {f[0], f[1], f[2]}; });
    const bool layout = each(cgltf_attribute_type_texcoord, 2, [](Vertex& o, const float* f) { o.uv = {f[0], f[1]}; });
    const bool tangents = each(cgltf_attribute_type_tangent, 4, [](Vertex& o, const float* f) { o.tangent = {f[0], f[1], f[2], f[3]}; });
    if (!tangents)
        for (std::size_t i = 0; i < count; ++i) v[i].tangent = {1, 0, 0, 1};
    const bool skinned = each(cgltf_attribute_type_weights, 4, [](Vertex& o, const float* f) {
        const float sum = f[0] + f[1] + f[2] + f[3];
        for (int k = 0; k < 4; ++k) o.weights[k] = static_cast<std::uint16_t>(std::lround((sum > 0 ? f[k] / sum : k == 0 ? 1.f : 0.f) * 65535));
    }) && each(cgltf_attribute_type_joints, 4, [](Vertex& o, const float* f) {
        for (int k = 0; k < 4; ++k) o.joints[k] = static_cast<std::uint16_t>(f[k]);
    });
    if (!skinned)
        for (std::size_t i = 0; i < count; ++i) { v[i].joints = {}; v[i].weights = {65535, 0, 0, 0}; }

    Draw draw;
    draw.base_vertex = static_cast<std::uint32_t>(base);
    draw.first_index = static_cast<std::uint32_t>(model.indices.size());
    draw.index_count = static_cast<std::uint32_t>(p.indices ? p.indices->count : count);
    if (draw.index_count % 3) fail("a mesh that is not made of triangles");
    model.indices.resize(model.indices.size() + draw.index_count);
    auto* index = model.indices.data() + draw.first_index;
    if (!p.indices || cgltf_accessor_unpack_indices(p.indices, index, sizeof *index, draw.index_count) != draw.index_count)
        for (std::uint32_t i = 0; i < draw.index_count; ++i) index[i] = static_cast<std::uint32_t>(p.indices ? cgltf_accessor_read_index(p.indices, i) : i);
    std::uint32_t last = 0;
    for (std::uint32_t i = 0; i < draw.index_count; ++i) last = std::max(last, index[i]);
    if (draw.index_count && last >= count) fail("an index outside the mesh");
    if (!normals)   // flat faces are better than none
        for (std::uint32_t i = 0; i < draw.index_count; i += 3) {
            const auto* t = &model.indices[draw.first_index + i];
            const auto a = XMLoadFloat3(&v[t[0]].position);
            XMFLOAT3 n;
            XMStoreFloat3(&n, XMVector3Normalize(XMVector3Cross(XMLoadFloat3(&v[t[1]].position) - a, XMLoadFloat3(&v[t[2]].position) - a)));
            for (int k = 0; k < 3; ++k) v[t[k]].normal = n;
        }
    if (layout && !tangents) make_tangents(v, count, &model.indices[draw.first_index], draw.index_count);
    model.draws.push_back(draw);
}

// What the maker of the file has written into the extras of a part of it.
nlohmann::json extras_of(const cgltf_extras& extras) { return extras.data ? nlohmann::json::parse(extras.data, nullptr, false) : nlohmann::json(); }
std::optional<float> told(const nlohmann::json& all, const char* name) {   // a number
    if (!all.is_object() || !all.contains(name) || !all[name].is_number()) return {};
    return all[name].get<float>();
}

Photo light_of(const nlohmann::json& j, Photo p) {   // the numbers of a photo laid over others
    const auto row = [&](const char* name, std::initializer_list<float*> to) {   // numbers in a row
        if (!j.contains(name)) return;
        const auto& from = j[name];
        if (!from.is_array() || from.size() != to.size() || !std::all_of(from.begin(), from.end(), [](const auto& v) { return v.is_number(); })) fail(std::string("asset.extras.photo: \"") + name + "\" is not complete");
        auto v = from.begin();
        for (float* t : to) *t = (v++)->template get<float>();
    };
    row("from", {&p.from[0], &p.from[1], &p.from[2], &p.from[3], &p.from[4], &p.from[5]});
    row("sun", {&p.sun_height, &p.sun_turn});
    for (const auto& [name, to] : {std::pair{"sunlight", &p.sunlight}, {"warm", &p.warm}, {"fill", &p.fill}, {"sky", &p.sky}, {"shown", &p.shown}, {"clouds", &p.clouds}, {"drift", &p.drift}, {"air", &p.air}, {"dust", &p.dust},
                                   {"exposure", &p.exposure}, {"lens", &p.lens}, {"corners", &p.corners}}) *to = told(j, name).value_or(*to);
    if (p.from[5] <= 0 || p.exposure <= 0) fail("asset.extras.photo: a distance or an exposure is not above zero");
    return p;
}

void read_photo(const cgltf_data& data, const nlohmann::json& all, Model& model) {
    if (!all.is_object() || !all.contains("photo") || !all["photo"].is_object()) return;
    const auto& j = all["photo"];
    const auto& p = model.photo.emplace(light_of(j, {}));
    model.room = std::max(1.f, told(j, "room").value_or(model.room));
    model.pictures = j.value("pictures", "");
    if (j.contains("film")) {   // {"view": a block of the file, "side", "low", "span"}
        const auto& f = j["film"];
        const auto number = [&](const char* name) { return told(f, name).value_or(-1); };
        const auto side = static_cast<int>(number("side"));
        const auto view = number("view");
        if (side < 2 || side > 128 || number("span") <= 0 || view < 0 || view >= static_cast<float>(data.buffer_views_count)) fail("asset.extras.photo: the film is not complete");
        const auto& block = data.buffer_views[static_cast<cgltf_size>(view)];
        const auto cells = std::size_t(side) * side * side * 4;
        if (block.size != cells * 2) fail("asset.extras.photo: the film has another size");
        model.film = {side, number("low"), number("span"), std::vector<std::uint16_t>(cells)};
        std::memcpy(model.film.cells.data(), static_cast<const char*>(block.buffer->data) + block.offset, block.size);
    }
    if (j.contains("views")) model.views = views_of(j["views"].dump(), p);
    if (model.views.empty()) model.views.push_back({"The scene", "", "sun", p});
}

void read_materials(const cgltf_data& data, Model& model) {
    model.images.resize(data.images_count);
    const auto map = [&](const cgltf_texture_view& view, Texel texel) {
        if (!view.texture || !view.texture->image) return -1;
        const auto at = static_cast<int>(view.texture->image - data.images);
        model.images[at].texel = texel;
        return at;
    };
    for (cgltf_size i = 0; i < data.materials_count; ++i) {
        const auto& m = data.materials[i];
        const auto& pbr = m.pbr_metallic_roughness;
        Material out;
        out.name = m.name ? m.name : "";
        out.color = XMFLOAT4(pbr.base_color_factor);
        out.metallic = pbr.metallic_factor;
        out.roughness = pbr.roughness_factor;
        const float strength = m.has_emissive_strength ? m.emissive_strength.emissive_strength : 1;
        out.emissive = {m.emissive_factor[0] * strength, m.emissive_factor[1] * strength, m.emissive_factor[2] * strength};
        out.cutoff = m.alpha_mode == cgltf_alpha_mode_mask ? m.alpha_cutoff : 0;
        out.blended = m.alpha_mode == cgltf_alpha_mode_blend;
        out.two_sided = m.double_sided != 0;
        const auto extras = extras_of(m.extras);
        out.skin = told(extras, "skin").value_or(0) > 0;
        out.fabric = told(extras, "fabric").value_or(0) > 0;
        out.all_skin = told(extras, "skin").value_or(0) >= 2;
        if (const auto fine = extras.is_object() ? extras.value("fine", nlohmann::json()) : nlohmann::json(); fine.is_object()) {
            const auto picture = [&](const char* name, Texel texel) {
                const float at = told(fine, name).value_or(-1);
                cgltf_texture_view view{};
                if (at >= 0 && at < static_cast<float>(data.textures_count)) view.texture = &data.textures[static_cast<cgltf_size>(at)];
                return map(view, texel);
            };
            out.fine = {picture("normal", Texel::Normal), told(fine, "repeats").value_or(0), told(fine, "strength").value_or(0), picture("parts", Texel::Data), std::clamp(told(fine, "cavity").value_or(0), 0.f, .99f)};
            if (out.fine.normal < 0 || out.fine.repeats <= 0 || out.fine.strength < 0) fail("the material " + out.name + " tells of a fine relief that is not complete");
        }
        out.hair = told(extras, "hair").value_or(0) > 0;
        out.strand = told(extras, "hair").value_or(0) >= 2;
        if (const auto look = extras.is_object() ? extras.value("hairLook", nlohmann::json()) : nlohmann::json(); !look.is_null()) {
            if (!look.is_array() || look.size() != 4 || !std::all_of(look.begin(), look.end(), [](const auto& n) { return n.is_number(); })) fail("the material " + out.name + " tells of a look of hair that is not four numbers");
            out.hair_look = look.get<std::array<float, 4>>();
        }
        out.eye = std::max(0.f, told(extras, "eye").value_or(0));
        out.leaf = std::clamp(told(extras, "leaf").value_or(0), 0.f, 1.f);
        out.earth = told(extras, "earth").value_or(-1);
        out.orm = map(pbr.metallic_roughness_texture, Texel::Data);
        out.ao = map(m.occlusion_texture, Texel::Data);
        out.normal = map(m.normal_texture, Texel::Normal);
        out.base = map(pbr.base_color_texture, Texel::Color);
        out.glow = map(m.emissive_texture, Texel::Color);
        if (extras.is_object() && extras.contains("relief")) {
            const auto& r = extras["relief"];
            auto& to = out.relief;
            const int at = static_cast<int>(told(r, "height").value_or(-1));
            to.depth = told(r, "depth").value_or(0);
            to.fewest = told(r, "minSteps").value_or(to.fewest);
            to.most = told(r, "maxSteps").value_or(to.most);
            to.shade = told(r, "selfShadow").value_or(to.shade);
            to.channel = static_cast<int>(told(r, "channel").value_or(0));
            to.cut = r.is_object() && r.value("cutAtUvBorder", nlohmann::json()) == nlohmann::json(true);
            if (at < 0 || at >= static_cast<int>(data.textures_count) || to.depth <= 0 || to.channel < 0 || to.channel > 3 || to.fewest < 1 || to.most < to.fewest || to.most > 256 || to.shade < 0 || to.shade > 1)
                fail("the material " + out.name + " tells of a relief without a picture, a depth above zero or steps from 1 to 256");
            cgltf_texture_view view{};
            view.texture = &data.textures[at];
            to.height = map(view, Texel::Height);
        }
        if (extras.is_object() && extras.contains("through")) {
            const auto& t = extras["through"];
            if (!t.is_array() || t.size() != 2 || !t[0].is_number_unsigned() || !t[1].is_number() || t[0].get<std::size_t>() >= data.textures_count) fail("extras.through of a material is not a texture and a number");
            cgltf_texture_view view{};
            view.texture = &data.textures[t[0].get<std::size_t>()];
            out.through = map(view, Texel::Color);
            out.through_by = t[1].get<float>();
        }
        if (const auto stone = extras.is_object() ? extras.value("tiling", nlohmann::json()) : nlohmann::json(); stone.is_object()) {
            const auto number = [&](const char* name) { return told(stone, name).value_or(-1); };
            const auto picture = [&](const char* name, Texel texel) {
                const float at = number(name);
                cgltf_texture_view view{};
                if (at >= 0 && at < static_cast<float>(data.textures_count)) view.texture = &data.textures[static_cast<cgltf_size>(at)];
                return map(view, texel);
            };
            out.tiling = {picture("colour", Texel::Color), picture("normal", Texel::Normal), picture("orm", Texel::Data), number("repeat"), number("fine"), number("normalStrength"), number("fineStrength")};
            const auto& t = out.tiling;
            if (t.colour < 0 || t.normal < 0 || t.orm < 0 || t.repeat <= 0 || t.fine <= 0 || t.normal_strength < 0 || t.fine_strength < 0) fail("the material " + out.name + " tells of a tiling stone that is not complete");
        }
        model.materials.push_back(out);
    }
    model.materials.push_back({});   // for a primitive without one
    model.materials.back().color = {.32f, .32f, .32f, 1};
    model.materials.back().metallic = 0;
}

// The places of a mesh that stands in many (EXT_mesh_gpu_instancing), each inside its node.
void read_places(const cgltf_node& n, Model& model, Draw& draw) {
    const auto& given = n.mesh_gpu_instancing;
    std::vector<float> t, r, s;
    std::size_t count = 0;
    for (cgltf_size i = 0; i < given.attributes_count; ++i) {
        const auto& a = given.attributes[i];
        const std::string name = a.name ? a.name : "";
        auto* to = name == "TRANSLATION" ? &t : name == "ROTATION" ? &r : name == "SCALE" ? &s : nullptr;
        if (!to) continue;
        if (cgltf_num_components(a.data->type) != (to == &r ? 4u : 3u)) fail("unreadable places of a mesh");
        *to = floats(a.data);
        count = a.data->count;
    }
    if (!count) fail("a mesh in many places without any");
    draw.placed = true;
    draw.first_place = static_cast<std::uint32_t>(model.places.size());
    draw.instances = static_cast<std::uint32_t>(count);
    for (std::size_t i = 0; i < count; ++i) {
        XMMATRIX m = XMMatrixIdentity();
        if (!s.empty()) m = XMMatrixScaling(s[i * 3], s[i * 3 + 1], s[i * 3 + 2]);
        if (!r.empty()) m = m * XMMatrixRotationQuaternion(XMQuaternionNormalize(XMVectorSet(r[i * 4], r[i * 4 + 1], r[i * 4 + 2], r[i * 4 + 3])));
        if (!t.empty()) m = m * XMMatrixTranslation(t[i * 3], t[i * 3 + 1], t[i * 3 + 2]);
        XMStoreFloat4x4(&model.places.emplace_back(), m);
    }
}

// The cloth that a material tells of, for every draw that wears it.
void read_sheets(const cgltf_data& data, Model& model) {
    for (std::size_t at = 0; at < model.draws.size(); ++at) {
        auto& d = model.draws[at];
        if (d.material >= static_cast<int>(data.materials_count) || d.skin < 0) continue;
        const auto extras = extras_of(data.materials[d.material].extras);
        if (!extras.is_object() || !extras.contains("cloth") || !extras["cloth"].is_object()) continue;
        const auto& j = extras["cloth"];
        const auto broken = [&](const std::string& what) { fail("the cloth of the material " + model.materials[d.material].name + ": " + what); };
        const auto part = [&](const char* name) { return j.contains(name) && j[name].is_object() ? j[name] : nlohmann::json::object(); };
        const auto sim = part("sim"), bind = part("bind"), material = part("material"), solver = part("solver"), forces = part("forces");
        const auto read = [&](const nlohmann::json& from, const char* name, std::size_t width, std::size_t count) {   // count 0: any
            const auto number = told(from, name).value_or(-1);
            if (number < 0 || number >= static_cast<float>(data.accessors_count)) broken(std::string(name) + " is missing");
            const auto& a = data.accessors[static_cast<cgltf_size>(number)];
            if (cgltf_num_components(a.type) != width || !a.count || (count && a.count != count)) broken(std::string(name) + " has another size");
            auto out = floats(&a);
            if (!std::all_of(out.begin(), out.end(), [](float v) { return std::isfinite(v); })) broken(std::string(name) + " holds what is not a number");
            return out;
        };
        const auto row = [&](const nlohmann::json& from, const char* name, XMFLOAT3 otherwise) {
            if (!from.contains(name)) return otherwise;
            const auto& v = from[name];
            if (!v.is_array() || v.size() != 3 || !std::all_of(v.begin(), v.end(), [](const auto& n) { return n.is_number(); })) broken(std::string(name) + " is not three numbers");
            return XMFLOAT3{v[0].template get<float>(), v[1].template get<float>(), v[2].template get<float>()};
        };
        const auto index = [&](float v, std::size_t end, const char* what) {
            if (v < 0 || v >= static_cast<float>(end)) broken(what);
            return static_cast<std::uint32_t>(v);
        };
        Sheet s;
        s.draw = static_cast<int>(at);
        const auto co = read(sim, "co", 3, 0);
        const std::size_t points = co.size() / 3, joints = model.skins[d.skin].joints.size();
        for (std::size_t i = 0; i < points; ++i) s.points.push_back({co[i * 3], co[i * 3 + 1], co[i * 3 + 2]});
        for (const float v : read(sim, "tri", 1, 0)) s.triangles.push_back(index(v, points, "a triangle outside the sheet"));
        if (s.triangles.size() % 3) broken("it is not made of triangles");
        const auto by = read(sim, "joints", 4, points), much = read(sim, "weights", 4, points);
        for (std::size_t i = 0; i < points; ++i) {
            const float *w = &much[i * 4], sum = w[0] + w[1] + w[2] + w[3];
            if (sum <= 0) broken("a point that no bone moves");
            auto& to = s.joints.emplace_back();
            for (int k = 0; k < 4; ++k) to[k] = static_cast<std::uint16_t>(index(by[i * 4 + k], joints, "a point bound to a missing bone"));
            s.weights.push_back({w[0] / sum, w[1] / sum, w[2] / sum, w[3] / sum});
        }
        s.max_distance = read(sim, "max_distance", 1, points);
        s.backstop_distance = read(sim, "backstop_distance", 1, points);
        s.backstop_radius = read(sim, "backstop_radius", 1, points);
        const std::size_t corners = (at + 1 < model.draws.size() ? model.draws[at + 1].base_vertex : model.vertices.size()) - d.base_vertex;
        const auto on = read(bind, "tri", 3, corners), share = read(bind, "w", 3, corners), off = read(bind, "off", 3, corners);
        for (std::size_t i = 0; i < corners; ++i) {
            auto& to = s.bind.emplace_back();
            for (int k = 0; k < 3; ++k) to[k] = index(on[i * 3 + k], points, "it hangs on a missing point");
            s.bind_weight.push_back({share[i * 3], share[i * 3 + 1], share[i * 3 + 2]});
            s.bind_off.push_back({off[i * 3], off[i * 3 + 1], off[i * 3 + 2]});
        }
        for (const auto& c : j.contains("colliders") && j["colliders"].is_array() ? j["colliders"] : nlohmann::json::array()) {
            Capsule out;
            out.joint = static_cast<int>(index(told(c, "joint").value_or(-1), joints, "a capsule without its bone"));
            out.radius = told(c, "radius").value_or(0);
            if (out.radius <= 0) broken("a capsule without a radius");
            out.from = row(c, "from", {});
            out.to = row(c, "to", out.from);
            s.capsules.push_back(out);
        }
        const auto number = [](const nlohmann::json& from, const char* name, float& to, float low, float high) { to = std::clamp(told(from, name).value_or(to), low, high); };
        const auto whole = [](const nlohmann::json& from, const char* name, int& to, int low, int high) { to = std::clamp(static_cast<int>(told(from, name).value_or(static_cast<float>(to))), low, high); };
        number(material, "mass", s.mass, .01f, 100);
        number(material, "stretch", s.stretch, 0, 1);
        number(material, "shear", s.shear, 0, 1);
        number(material, "bend", s.bend, 0, 1);
        number(material, "damping", s.damping, 0, 1);
        number(material, "friction", s.friction, 0, 2);
        number(material, "thickness", s.thickness, 0, .1f);
        whole(solver, "rate", s.rate, 30, 240);
        whole(solver, "substeps", s.substeps, 1, 32);
        whole(solver, "iterations", s.iterations, 1, 32);
        number(solver, "teleport", s.teleport, .01f, 1000);
        number(forces, "drag", s.drag, 0, 10);
        s.gravity = row(forces, "gravity", s.gravity);
        s.wind = row(forces, "wind", s.wind);
        d.sheet = static_cast<int>(model.sheets.size());
        model.sheets.push_back(std::move(s));
    }
}

void read_nodes(const cgltf_data& data, Model& model, std::vector<int>& place) {
    place.assign(data.nodes_count, -1);
    model.nodes.reserve(data.nodes_count);
    const std::function<void(const cgltf_node*, int, int)> visit = [&](const cgltf_node* n, int parent, int depth) {
        const auto index = static_cast<std::size_t>(n - data.nodes);
        if (place[index] >= 0 || depth > 512) fail("a broken node tree");
        Node out;
        out.name = n->name ? n->name : "";
        out.parent = parent;
        if (n->has_matrix) {
            XMFLOAT4X4 m(n->matrix);
            XMVECTOR s, r, t;
            if (!XMMatrixDecompose(&s, &r, &t, XMLoadFloat4x4(&m))) fail("a node matrix that cannot be split");
            XMStoreFloat3(&out.rest.s, s); XMStoreFloat4(&out.rest.r, r); XMStoreFloat3(&out.rest.t, t);
        } else {
            if (n->has_translation) out.rest.t = XMFLOAT3(n->translation);
            if (n->has_rotation) out.rest.r = XMFLOAT4(n->rotation);
            if (n->has_scale) out.rest.s = XMFLOAT3(n->scale);
        }
        const int at = place[index] = static_cast<int>(model.nodes.size());
        model.nodes.push_back(std::move(out));
        for (cgltf_size c = 0; c < n->children_count; ++c) visit(n->children[c], at, depth + 1);
    };
    for (cgltf_size i = 0; i < data.nodes_count; ++i)
        if (!data.nodes[i].parent) visit(&data.nodes[i], -1, 0);
}

void read_clips(const cgltf_data& data, const std::vector<int>& place, Model& model) {
    std::unordered_map<const cgltf_accessor*, std::uint32_t> pool;
    const auto keep = [&](const cgltf_accessor* a) {
        const auto [at, fresh] = pool.try_emplace(a, static_cast<std::uint32_t>(model.keys.size()));
        if (fresh) {
            const std::size_t start = model.keys.size(), n = a->count * cgltf_num_components(a->type);
            model.keys.resize(start + n);
            if (cgltf_accessor_unpack_floats(a, model.keys.data() + start, n) != n) fail("unreadable clip");
        }
        return at->second;
    };
    for (cgltf_size i = 0; i < data.animations_count; ++i) {
        const auto& a = data.animations[i];
        Clip clip;
        clip.name = a.name ? a.name : "clip " + std::to_string(i + 1);
        for (cgltf_size c = 0; c < a.channels_count; ++c) {
            const auto& from = a.channels[c];
            if (!from.target_node || !from.sampler || !from.sampler->input->count) continue;
            Channel to;
            std::size_t width = 3;
            if (from.target_path == cgltf_animation_path_type_translation) to.path = Path::Translation;
            else if (from.target_path == cgltf_animation_path_type_scale) to.path = Path::Scale;
            else if (from.target_path == cgltf_animation_path_type_rotation) { to.path = Path::Rotation; width = 4; }
            else continue;
            to.blend = from.sampler->interpolation == cgltf_interpolation_type_step ? Blend::Step
                     : from.sampler->interpolation == cgltf_interpolation_type_cubic_spline ? Blend::Cubic : Blend::Linear;
            to.node = place[from.target_node - data.nodes];
            to.count = static_cast<std::uint32_t>(from.sampler->input->count);
            if (cgltf_num_components(from.sampler->output->type) != width ||
                from.sampler->output->count != to.count * (to.blend == Blend::Cubic ? 3u : 1u)) fail("a clip with missing keys");
            to.times = keep(from.sampler->input);
            to.values = keep(from.sampler->output);
            clip.duration = std::max(clip.duration, model.keys[to.times + to.count - 1]);
            clip.channels.push_back(to);
        }
        if (!clip.channels.empty()) model.clips.push_back(std::move(clip));
    }
    std::sort(model.clips.begin(), model.clips.end(), [](const Clip& a, const Clip& b) { return a.name < b.name; });
}

void sample(const std::vector<float>& keys, const Channel& c, float time, float* out) {
    const float* t = keys.data() + c.times;
    const float* v = keys.data() + c.values;
    const int width = c.path == Path::Rotation ? 4 : 3;
    const int stride = c.blend == Blend::Cubic ? width * 3 : width, middle = c.blend == Blend::Cubic ? width : 0;
    const auto next = static_cast<std::uint32_t>(std::upper_bound(t, t + c.count, time) - t);
    if (next == 0 || next == c.count || c.blend == Blend::Step) {
        const float* k = v + std::size_t{next ? next - 1 : 0} * stride + middle;
        std::copy(k, k + width, out);
        return;
    }
    const float span = t[next] - t[next - 1], f = span > 0 ? (time - t[next - 1]) / span : 0;
    const float *a = v + std::size_t{next - 1} * stride, *b = v + std::size_t{next} * stride;
    if (c.blend == Blend::Cubic) {
        const float f2 = f * f, f3 = f2 * f;
        for (int i = 0; i < width; ++i)
            out[i] = (2 * f3 - 3 * f2 + 1) * a[width + i] + (f3 - 2 * f2 + f) * span * a[2 * width + i] +
                     (3 * f2 - 2 * f3) * b[width + i] + (f3 - f2) * span * b[i];   // pose_nodes normalizes the rotations
    } else if (c.path == Path::Rotation) {
        XMFLOAT4 q;
        XMStoreFloat4(&q, XMQuaternionSlerp(XMVectorSet(a[0], a[1], a[2], a[3]), XMVectorSet(b[0], b[1], b[2], b[3]), f));
        out[0] = q.x; out[1] = q.y; out[2] = q.z; out[3] = q.w;
    } else {
        for (int i = 0; i < width; ++i) out[i] = a[i] + (b[i] - a[i]) * f;
    }
}

}  // namespace

std::size_t Mesh::triangles() const {
    std::size_t n = 0;
    for (const auto& d : draws) if (worn(d)) n += std::size_t{d.index_count / 3} * d.instances;
    return n;
}

static std::string wanted_of(const Mesh& mesh, const std::string& choice, const Worn& worn) {
    const auto wanted = worn.find(choice);
    if (wanted != worn.end() && (wanted->second.empty() || std::any_of(mesh.objects.begin(), mesh.objects.end(), [&](const Object& o) { return o.choice == choice && o.label == wanted->second; }))) return wanted->second;
    const auto marked = std::find_if(mesh.objects.begin(), mesh.objects.end(), [&](const Object& o) { return o.choice == choice && o.by_default; });
    return marked == mesh.objects.end() ? std::string() : marked->label;
}

bool locked(const Mesh& mesh, const std::string& choice, const Worn& worn) {
    return std::any_of(mesh.objects.begin(), mesh.objects.end(), [&](const Object& o) {
        return o.choice != choice && std::find(o.locks.begin(), o.locks.end(), choice) != o.locks.end() && wanted_of(mesh, o.choice, worn) == o.label;
    });
}

std::string worn_of(const Mesh& mesh, const std::string& choice, const Worn& worn) { return locked(mesh, choice, worn) ? std::string() : wanted_of(mesh, choice, worn); }

std::vector<char> unworn_of(const Mesh& mesh, const Worn& worn) {
    if (std::all_of(mesh.objects.begin(), mesh.objects.end(), [](const Object& o) { return o.choice.empty(); })) return {};
    std::vector<char> out;
    for (const auto& d : mesh.draws) {
        const auto& o = mesh.objects[d.object];
        out.push_back(!o.choice.empty() && worn_of(mesh, o.choice, worn) != o.label);
    }
    return out;
}

std::size_t Mesh::points() const {
    std::vector<std::array<float, 3>> apart(vertices.size());
    std::transform(vertices.begin(), vertices.end(), apart.begin(), [](const Vertex& v) { return std::array{v.position.x, v.position.y, v.position.z}; });
    std::sort(apart.begin(), apart.end());
    return static_cast<std::size_t>(std::unique(apart.begin(), apart.end()) - apart.begin());
}

int Model::bones() const {
    std::set<int> all;   // the skins of worn pieces share the bones of the body
    for (const auto& s : skins)
        for (const auto j : s.joints) all.insert(static_cast<int>(j));
    return static_cast<int>(all.size());
}

int Model::start_clip() const {
    const auto idle = [](const Clip& c) {
        std::string head = c.name.substr(0, 4);
        std::transform(head.begin(), head.end(), head.begin(), [](unsigned char x) { return static_cast<char>(std::tolower(x)); });
        return head == "idle";
    };
    const auto at = std::find_if(clips.begin(), clips.end(), idle);
    return clips.empty() ? -1 : at == clips.end() ? 0 : static_cast<int>(at - clips.begin());
}

void pose_local(const Model& model, int clip, float time, std::vector<Pose>& local) {
    local.resize(model.nodes.size());
    for (std::size_t i = 0; i < local.size(); ++i) local[i] = model.nodes[i].rest;
    if (clip >= 0)
        for (const auto& c : model.clips[clip].channels) {
            auto& p = local[c.node];
            sample(model.keys, c, time, c.path == Path::Translation ? &p.t.x : c.path == Path::Rotation ? &p.r.x : &p.s.x);
        }
}

void pose_nodes(const Model& model, int clip, float time, std::vector<XMFLOAT4X4>& world) {
    std::vector<Pose> local;
    pose_local(model, clip, time, local);
    world.resize(local.size());
    for (std::size_t i = 0; i < local.size(); ++i) {   // glTF column-major storage is DirectXMath row-vector storage
        const auto& p = local[i];
        XMMATRIX m = XMMatrixScalingFromVector(XMLoadFloat3(&p.s)) * XMMatrixRotationQuaternion(XMQuaternionNormalize(XMLoadFloat4(&p.r))) *
                     XMMatrixTranslationFromVector(XMLoadFloat3(&p.t));
        if (const int parent = model.nodes[i].parent; parent >= 0) m = m * XMLoadFloat4x4(&world[parent]);
        XMStoreFloat4x4(&world[i], m);
    }
}

void palette(const Model& model, const std::vector<XMFLOAT4X4>& world, std::vector<XMFLOAT3X4>& bones) {
    bones.resize(model.palette_size);
    std::uint32_t filled = 0;   // a skeleton of several meshes is posed once
    for (const auto& d : model.draws) {
        if (d.bone_base < filled) continue;
        filled = d.bone_base + 1;
        if (d.placed) {
            const XMMATRIX node = XMLoadFloat4x4(&world[d.node]);
            for (std::uint32_t i = 0; i < d.instances; ++i) XMStoreFloat3x4(&bones[d.bone_base + i], XMLoadFloat4x4(&model.places[d.first_place + i]) * node);
            continue;
        }
        if (d.skin < 0) {
            XMStoreFloat3x4(&bones[d.bone_base], XMLoadFloat4x4(&world[d.node]));
            continue;
        }
        const auto& skin = model.skins[d.skin];
        for (std::size_t j = 0; j < skin.joints.size(); ++j)
            XMStoreFloat3x4(&bones[d.bone_base + j], XMLoadFloat4x4(&skin.inverse_bind[j]) * XMLoadFloat4x4(&world[skin.joints[j]]));
    }
}

static std::vector<XMFLOAT3> outline_of(const Model& model) {
    constexpr int kRings = 64, kRound = 32;
    constexpr std::size_t kMost = 600'000;   // corners looked at: more say nothing new
    std::vector<XMFLOAT4X4> world;
    std::vector<XMFLOAT3X4> bones;
    pose_nodes(model, -1, 0, world);
    palette(model, world, bones);
    const auto& [lo, hi] = model.box;
    const float x = (lo.x + hi.x) / 2, z = (lo.z + hi.z) / 2, high = std::max(hi.y - lo.y, 1e-6f);
    struct Far { float how = -1; XMFLOAT3 at{}; };
    std::vector<Far> far_out(kRings * kRound);
    const std::size_t step = 1 + model.indices.size() / kMost;
    for (const auto& d : model.draws) {
        if (!model.worn(d)) continue;
        for (std::uint32_t copy = 0; copy < (d.placed ? static_cast<std::uint32_t>(d.instances) : 1u); ++copy)
            for (std::size_t i = 0; i < d.index_count; i += step) {
                const auto& v = model.vertices[d.base_vertex + model.indices[d.first_index + i]];
                const auto p = XMLoadFloat3(&v.position);
                XMVECTOR sum = XMVectorZero();
                if (d.placed) sum = XMVector3Transform(p, XMLoadFloat3x4(&bones[d.bone_base + copy]));
                else for (int k = 0; k < 4; ++k)
                    if (v.weights[k]) sum += XMVector3Transform(p, XMLoadFloat3x4(&bones[d.bone_base + v.joints[k]])) * (v.weights[k] / 65535.f);
                XMFLOAT3 at;
                XMStoreFloat3(&at, sum);
                const float how = std::hypot(at.x - x, at.z - z);
                const int ring = std::clamp(static_cast<int>((at.y - lo.y) / high * kRings), 0, kRings - 1);
                const int side = std::clamp(static_cast<int>((std::atan2(at.z - z, at.x - x) / XM_2PI + .5f) * kRound), 0, kRound - 1);
                if (auto& f = far_out[ring * kRound + side]; how > f.how) f = {how, at};
            }
    }
    std::vector<XMFLOAT3> out;
    for (const auto& f : far_out) if (f.how >= 0) out.push_back(f.at);
    return out;
}

Box XM_CALLCONV pose_box(const Model& model, int clip, float time, FXMMATRIX turn, int only) {
    std::vector<XMFLOAT4X4> world;
    std::vector<XMFLOAT3X4> bones;
    pose_nodes(model, clip, time, world);
    palette(model, world, bones);
    XMVECTOR lo = XMVectorReplicate(1e30f), hi = XMVectorReplicate(-1e30f);
    for (const auto& d : model.draws) {
        if (only >= 0 ? d.object != only : !model.worn(d)) continue;
        std::vector<XMFLOAT4X4> ready(d.skin >= 0 ? model.skins[d.skin].joints.size() : d.instances);
        for (std::size_t i = 0; i < ready.size(); ++i) XMStoreFloat4x4(&ready[i], XMLoadFloat3x4(&bones[d.bone_base + i]) * turn);
        std::vector<char> used(model.vertices.size() - d.base_vertex);
        if (d.placed) {
            std::vector<XMFLOAT3> points;
            for (std::uint32_t i = 0; i < d.index_count; ++i)
                if (const auto at = model.indices[d.first_index + i]; !std::exchange(used[at], char{1})) points.push_back(model.vertices[d.base_vertex + at].position);
            for (const auto& to : ready) {
                const XMMATRIX m = XMLoadFloat4x4(&to);
                for (const auto& p : points) {
                    const XMVECTOR at = XMVector3Transform(XMLoadFloat3(&p), m);
                    lo = XMVectorMin(lo, at); hi = XMVectorMax(hi, at);
                }
            }
            continue;
        }
        for (std::uint32_t i = 0; i < d.index_count; ++i) {
            const auto at = model.indices[d.first_index + i];
            if (used[at]) continue;
            used[at] = 1;
            const auto& v = model.vertices[d.base_vertex + at];
            const auto p = XMLoadFloat3(&v.position);
            XMVECTOR sum = XMVectorZero();
            for (int k = 0; k < 4; ++k)
                if (v.weights[k]) sum += XMVector3Transform(p, XMLoadFloat4x4(&ready[v.joints[k]])) * (v.weights[k] / 65535.f);
            lo = XMVectorMin(lo, sum); hi = XMVectorMax(hi, sum);
        }
    }
    Box box;
    XMStoreFloat3(&box.lo, lo); XMStoreFloat3(&box.hi, hi);
    return box;
}

Stands stands_of(const Model& scene) {
    Stands out{scene.objects, std::vector<XMFLOAT4X4>(scene.objects.size()), scene.box, scene.ground};
    std::vector<XMFLOAT4X4> world;
    pose_nodes(scene, -1, 0, world);
    for (const auto& d : scene.draws) out.at[d.object] = world[d.node];
    return out;
}

void stand_in(Model& model, const Stands& scene, int object) {
    XMVECTOR s, r, t;
    if (!XMMatrixDecompose(&s, &r, &t, XMLoadFloat4x4(&scene.at[object]))) fail("an object that cannot be put in its place");
    Node place;
    place.name = scene.objects[object].name;
    XMStoreFloat3(&place.rest.s, s); XMStoreFloat4(&place.rest.r, r); XMStoreFloat3(&place.rest.t, t);
    for (auto& n : model.nodes) ++n.parent;   // -1, no parent, becomes 0: the place
    model.nodes.insert(model.nodes.begin(), std::move(place));
    for (auto& skin : model.skins) for (auto& joint : skin.joints) ++joint;
    for (auto& d : model.draws) { ++d.node; d.object = object; }
    model.clips.clear();
    const Object own{scene.objects[object].name, pose_box(model, -1, 0), model.triangles()};
    model.objects = scene.objects;
    model.objects[object] = own;
    model.box = scene.box;
    model.ground = scene.ground;
}

int XM_CALLCONV hit(const Model& model, FXMVECTOR from, FXMVECTOR direction, int only, float* away) {
    std::vector<XMFLOAT4X4> world;
    pose_nodes(model, -1, 0, world);
    int found = -1;
    float nearest = std::numeric_limits<float>::max();
    const auto meets = [&](const Box& box, FXMVECTOR o, FXMVECTOR r) {   // before what was found: a ray keeps its length in every place
        const XMVECTOR a = (XMLoadFloat3(&box.lo) - o) / r, b = (XMLoadFloat3(&box.hi) - o) / r;
        const XMVECTOR in = XMVectorMin(a, b), out = XMVectorMax(a, b);
        const float enters = std::max({XMVectorGetX(in), XMVectorGetY(in), XMVectorGetZ(in)}), leaves = std::min({XMVectorGetX(out), XMVectorGetY(out), XMVectorGetZ(out)});
        return enters <= leaves && leaves >= 0 && enters <= nearest;
    };
    std::vector<char> crossed(model.objects.size());
    for (std::size_t i = 0; i < crossed.size(); ++i) crossed[i] = (only < 0 || static_cast<int>(i) == only) && meets(model.objects[i].box, from, direction);
    for (const auto& d : model.draws) {
        if (d.skin >= 0 || !crossed[d.object]) continue;
        Box own{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        for (std::uint32_t k = 0; d.placed && k < d.index_count; ++k) {
            const XMVECTOR p = XMLoadFloat3(&model.vertices[d.base_vertex + model.indices[d.first_index + k]].position);
            XMStoreFloat3(&own.lo, XMVectorMin(XMLoadFloat3(&own.lo), p)); XMStoreFloat3(&own.hi, XMVectorMax(XMLoadFloat3(&own.hi), p));
        }
        for (std::uint32_t i = 0; i < d.instances; ++i) {
            const XMMATRIX node = XMLoadFloat4x4(&world[d.node]), back = XMMatrixInverse(nullptr, d.placed ? XMLoadFloat4x4(&model.places[d.first_place + i]) * node : node);
            const XMVECTOR o = XMVector3Transform(from, back), r = XMVector3TransformNormal(direction, back);
            if (d.placed && !meets(own, o, r)) continue;
            for (std::uint32_t k = 0; k < d.index_count; k += 3) {
                const auto corner = [&](int c) { return XMLoadFloat3(&model.vertices[d.base_vertex + model.indices[d.first_index + k + c]].position); };
                const XMVECTOR p = corner(0), e1 = corner(1) - p, e2 = corner(2) - p, q = XMVector3Cross(r, e2), s = o - p, t = XMVector3Cross(s, e1);
                const float area = XMVectorGetX(XMVector3Dot(e1, q));
                if (std::abs(area) < 1e-12f) continue;
                const float u = XMVectorGetX(XMVector3Dot(s, q)) / area, v = XMVectorGetX(XMVector3Dot(r, t)) / area, far = XMVectorGetX(XMVector3Dot(e2, t)) / area;
                if (u >= 0 && v >= 0 && u + v <= 1 && far > 0 && far < nearest) {
                    nearest = far;
                    found = d.object;
                }
            }
        }
    }
    if (away) *away = nearest;
    return found;
}

// Earth whose stones stand up keeps its height along the edge of its mesh, where the next piece of ground begins: such a corner has a 1 in its last joint, whose weight is nothing.
static void mark_edges(Model& model) {
    for (const auto& d : model.draws) {
        if (model.materials[d.material].earth <= 0 || d.skin >= 0) continue;
        using Spot = std::array<float, 3>;
        const auto spot = [&](std::uint32_t i) { const auto& p = model.vertices[d.base_vertex + model.indices[d.first_index + i]].position; return Spot{p.x, p.y, p.z}; };
        std::map<std::pair<Spot, Spot>, int> sides;
        const auto side = [&](std::uint32_t i, std::uint32_t k) { const Spot a = spot(i + k), b = spot(i + (k + 1) % 3); return a < b ? std::pair{a, b} : std::pair{b, a}; };
        for (std::uint32_t i = 0; i < d.index_count; i += 3) for (std::uint32_t k = 0; k < 3; ++k) ++sides[side(i, k)];
        std::set<Spot> edge;
        for (const auto& [at, times] : sides) if (times == 1) edge.insert({at.first, at.second});
        for (std::uint32_t i = 0; i < d.index_count; ++i) if (edge.contains(spot(i))) model.vertices[d.base_vertex + model.indices[d.first_index + i]].joints[3] = 1;
    }
}

std::vector<Seen> views_of(const std::string& list, const Photo& scene) {
    const auto rows = nlohmann::json::parse(list, nullptr, false);
    if (!rows.is_array()) fail("the views of a scene are not a list");
    std::vector<Seen> out;
    for (const auto& v : rows) {
        const auto text = [&](const char* name, const char* otherwise) { return v.contains(name) && v[name].is_string() ? v[name].template get<std::string>() : std::string(otherwise); };
        if (!v.is_object() || text("name", "").empty() || !v.contains("from")) fail("a view without a name or a place");
        Seen s{text("name", ""), text("picture", ""), text("weather", "sun"), light_of(v, scene)};
        s.mm = told(v, "mm").value_or(s.mm);
        s.stop = told(v, "stop").value_or(s.stop);
        if (s.mm < 8 || s.mm > 400 || s.stop < 1 || s.stop > 64) fail("the view \"" + s.name + "\" has a lens that does not exist");
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<XMFLOAT3> walked_on(const Model& scene) {
    std::vector<XMFLOAT4X4> world;
    pose_nodes(scene, -1, 0, world);
    std::vector<XMFLOAT3> out;
    for (const auto& d : scene.draws) {
        const auto& b = scene.objects[d.object].box;
        const float across = std::max(b.hi.x - b.lo.x, b.hi.z - b.lo.z);
        if (d.skin >= 0 || d.instances > 1 || across < 6 || b.hi.y - b.lo.y > across * .35f) continue;   // a plant, a wall, a house
        const XMMATRIX node = XMLoadFloat4x4(&world[d.node]), to = d.placed ? XMLoadFloat4x4(&scene.places[d.first_place]) * node : node;
        for (std::uint32_t k = 0; k < d.index_count; ++k)
            XMStoreFloat3(&out.emplace_back(), XMVector3Transform(XMLoadFloat3(&scene.vertices[d.base_vertex + scene.indices[d.first_index + k]].position), to));
    }
    return out;
}

std::optional<float> height_at(const std::vector<XMFLOAT3>& corners, float x, float z) {
    std::optional<float> found;
    for (std::size_t i = 0; i + 2 < corners.size(); i += 3) {
        const auto &a = corners[i], &b = corners[i + 1], &c = corners[i + 2];
        if ((a.x < x && b.x < x && c.x < x) || (a.x > x && b.x > x && c.x > x) || (a.z < z && b.z < z && c.z < z) || (a.z > z && b.z > z && c.z > z)) continue;
        const float area = (b.x - a.x) * (c.z - a.z) - (c.x - a.x) * (b.z - a.z);
        if (std::abs(area) < 1e-9f) continue;
        const float u = ((x - a.x) * (c.z - a.z) - (c.x - a.x) * (z - a.z)) / area, v = ((b.x - a.x) * (z - a.z) - (x - a.x) * (b.z - a.z)) / area;
        if (u < -1e-4f || v < -1e-4f || u + v > 1.0001f) continue;
        const float y = a.y + u * (b.y - a.y) + v * (c.y - a.y);
        if (!found || y > *found) found = y;
    }
    return found;
}

// The points of each object, as the artist counts them.
static void count_points(Model& model) {
    std::vector<std::vector<std::array<float, 3>>> of(model.objects.size());
    for (const auto& d : model.draws) {
        std::vector<char> used(model.vertices.size() - d.base_vertex);
        for (std::uint32_t i = 0; i < d.index_count; ++i)
            if (const auto at = model.indices[d.first_index + i]; !std::exchange(used[at], char{1})) {
                const auto& p = model.vertices[d.base_vertex + at].position;
                of[d.object].push_back({p.x, p.y, p.z});
            }
    }
    for (std::size_t i = 0; i < of.size(); ++i) {
        std::sort(of[i].begin(), of[i].end());
        model.objects[i].points = static_cast<std::size_t>(std::unique(of[i].begin(), of[i].end()) - of[i].begin());
    }
}

Mesh fit_level(Model&& level, const Model& model) {
    const auto bone = [&](int node) {
        const auto& name = level.nodes[node].name;
        const auto at = std::find_if(model.nodes.begin(), model.nodes.end(), [&](const Node& n) { return n.name == name; });
        if (at == model.nodes.end()) fail("the bone " + name + " of this level is not in the model");
        return static_cast<int>(at - model.nodes.begin());
    };
    for (auto& skin : level.skins) for (auto& joint : skin.joints) joint = bone(joint);
    for (auto& d : level.draws) {
        if (d.skin < 0) d.node = bone(d.node);
        const auto& name = level.materials[d.material].name;   // the preview calls it preview_<set>
        const auto at = std::find_if(model.materials.begin(), model.materials.end(), [&](const Material& m) { return !name.empty() && m.name.find(name) != std::string::npos; });
        d.material = at == model.materials.end() ? 0 : static_cast<int>(at - model.materials.begin());
    }
    return std::move(level);
}

static void find_middles(Model& model) {   // of the paint where the mesh lies on it: the gutters of a sheet do not count
    std::vector<std::vector<float>> light(model.materials.size());
    for (const auto& d : model.draws) {
        const auto& m = model.materials[d.material];
        if (m.eye > 0 || m.blended || d.index_count == 0) continue;
        const int image = m.tiling.repeat > 0 ? m.tiling.colour : m.base;
        const Picture* picture = image >= 0 ? &model.images[image].picture : nullptr;
        if (picture && picture->rgba.empty()) continue;
        for (std::uint32_t i = 0, step = std::max(1u, d.index_count / 6000); i < d.index_count; i += step) {
            float seen[3] = {1, 1, 1};
            if (picture) {
                const auto uv = model.vertices[d.base_vertex + model.indices[d.first_index + i]].uv;
                const int x = std::clamp(static_cast<int>((uv.x - std::floor(uv.x)) * picture->width), 0, picture->width - 1), y = std::clamp(static_cast<int>((uv.y - std::floor(uv.y)) * picture->height), 0, picture->height - 1);
                const auto* at = &picture->rgba[(std::size_t(y) * picture->width + x) * 4];
                if (at[3] / 255.f * m.color.w < m.cutoff) continue;
                for (int k = 0; k < 3; ++k) seen[k] = linear_colour(at[k]);
            }
            light[d.material].push_back(.2126f * seen[0] * m.color.x + .7152f * seen[1] * m.color.y + .0722f * seen[2] * m.color.z);
        }
    }
    for (std::size_t i = 0; i < light.size(); ++i) model.materials[i].middle = middle_light(std::move(light[i]));
}

void measure(Model& model) {
    model.unworn = unworn_of(model);
    if (!model.unworn.empty()) count_points(model);
    model.box = pose_box(model, -1, 0);
    model.outline = outline_of(model);
    for (std::size_t i = 0; i < model.objects.size(); ++i) model.objects[i].box = model.objects.size() == 1 ? model.box : pose_box(model, -1, 0, XMMatrixIdentity(), static_cast<int>(i));
}

void put_on(Model& body, Model&& piece, const std::string& name) {
    std::unordered_map<std::string, int> bones;
    for (const auto& s : body.skins) for (const int joint : s.joints) bones.try_emplace(body.nodes[joint].name, joint);
    if (bones.empty()) throw std::runtime_error("the body has no bones");
    for (auto& s : piece.skins)
        for (auto& joint : s.joints) {
            const auto at = bones.find(piece.nodes[joint].name);
            if (at == bones.end()) throw std::runtime_error("its bone " + piece.nodes[joint].name + " is not in the body");
            joint = at->second;
        }
    std::vector<Node> more;                                  // the nodes between a bone and what hangs on it
    std::vector<int> carried(piece.nodes.size(), -1);        // of each node of the piece: that of the body
    const std::function<int(int)> carry = [&](int node) {
        if (carried[node] >= 0) return carried[node];
        const auto& n = piece.nodes[node];
        if (const auto at = bones.find(n.name); at != bones.end()) return carried[node] = at->second;
        if (n.parent < 0) throw std::runtime_error("it hangs on no bone of the body");
        const int parent = carry(n.parent);
        more.push_back({n.name, parent, n.rest});
        return carried[node] = static_cast<int>(body.nodes.size() + more.size()) - 1;
    };
    for (auto& d : piece.draws) d.node = d.skin >= 0 ? piece.skins[d.skin].joints.front() : carry(d.node);

    const auto shift = [](int& index, std::size_t by) { if (index >= 0) index += static_cast<int>(by); };
    for (auto& m : piece.materials)
        for (int* i : {&m.base, &m.normal, &m.orm, &m.ao, &m.glow, &m.through, &m.tiling.colour, &m.tiling.normal, &m.tiling.orm, &m.fine.normal, &m.fine.parts}) shift(*i, body.images.size());
    for (auto& d : piece.draws) {
        d.first_index += static_cast<std::uint32_t>(body.indices.size());
        d.base_vertex += static_cast<std::uint32_t>(body.vertices.size());
        d.first_place += static_cast<std::uint32_t>(body.places.size());
        d.bone_base += body.palette_size;
        shift(d.material, body.materials.size());
        shift(d.skin, body.skins.size());
        shift(d.object, body.objects.size());
        shift(d.sheet, body.sheets.size());
    }
    for (auto& s : piece.sheets) shift(s.draw, body.draws.size());
    if (piece.objects.size() == 1) piece.objects.front().name = piece.objects.front().label = name;
    const auto append = [](auto& to, auto& from) { to.insert(to.end(), std::make_move_iterator(from.begin()), std::make_move_iterator(from.end())); };
    append(body.vertices, piece.vertices);
    append(body.indices, piece.indices);
    append(body.materials, piece.materials);
    append(body.images, piece.images);
    append(body.skins, piece.skins);
    append(body.draws, piece.draws);
    append(body.objects, piece.objects);
    append(body.places, piece.places);
    append(body.sheets, piece.sheets);
    append(body.nodes, more);
    body.palette_size += piece.palette_size;
}

Model load_glb(const std::filesystem::path& file, const std::function<bool()>& stop, bool with_pictures) {
    const auto stopped = [&] { return stop && stop(); };
    const auto bytes = read_file(file);
    cgltf_options options{};
    cgltf_data* raw = nullptr;
    if (stopped()) return {};
    if (cgltf_parse(&options, bytes.data.get(), bytes.size, &raw) != cgltf_result_success) fail("not a readable GLB");
    const std::unique_ptr<cgltf_data, void (*)(cgltf_data*)> data(raw, cgltf_free);
    if (data->file_type != cgltf_file_type_glb) fail("not a GLB");
    if (cgltf_load_buffers(&options, raw, nullptr) != cgltf_result_success) fail("external data is not supported");
    if (cgltf_validate(raw) != cgltf_result_success) fail("damaged GLB");
    if (stopped()) return {};

    Model model;
    model.ground = told(extras_of(data->asset.extras), "ground");
    model.meadow = told(extras_of(data->asset.extras), "meadow").value_or(0) > 0;
    read_photo(*data, extras_of(data->asset.extras), model);
    read_materials(*data, model);
    std::vector<char> used(data->images_count);
    for (const auto& m : model.materials)
        for (const int at : {m.base, m.normal, m.orm, m.ao, m.glow, m.through, m.tiling.colour, m.tiling.normal, m.tiling.orm, m.fine.normal, m.fine.parts, m.relief.height})
            if (at >= 0 && with_pictures) used[at] = 1;
    std::vector<std::future<Picture>> pictures(data->images_count);   // decoding is most of the time: one thread each
    for (cgltf_size i = 0; i < data->images_count; ++i) {
        const auto* view = data->images[i].buffer_view;
        if (!used[i]) continue;
        if (!view) fail("external pictures are not supported");
        int channel = -1;
        bool worn = false;
        for (const auto& m : model.materials) for (const int at : {m.base, m.normal, m.orm, m.ao, m.glow, m.through}) worn |= at == static_cast<int>(i);
        for (const auto& m : model.materials) if (m.relief.height == static_cast<int>(i)) channel = m.relief.channel;
        if (channel >= 0 && (worn || model.images[i].texel != Texel::Height)) fail("the height of a relief needs a picture of its own");
        pictures[i] = std::async(std::launch::async, [view, channel] { return channel < 0 ? read_picture(cgltf_buffer_view_data(view), view->size) : read_height(cgltf_buffer_view_data(view), view->size, channel); });
    }
    std::vector<int> place;
    read_nodes(*data, model, place);
    for (cgltf_size i = 0; i < data->skins_count; ++i) {
        const auto& s = data->skins[i];
        Skin skin;
        skin.inverse_bind.resize(s.joints_count);
        for (cgltf_size j = 0; j < s.joints_count; ++j) {
            skin.joints.push_back(place[s.joints[j] - data->nodes]);
            XMStoreFloat4x4(&skin.inverse_bind[j], XMMatrixIdentity());
            if (s.inverse_bind_matrices && !cgltf_accessor_read_float(s.inverse_bind_matrices, j, &skin.inverse_bind[j].m[0][0], 16))
                fail("a skin without its bind pose");
        }
        model.skins.push_back(std::move(skin));
    }
    std::unordered_map<int, int> objects;   // of the node that names them
    std::vector<int> unnamed;                // without a label
    std::vector<int> bases(model.skins.size(), -1);   // meshes on the same skeleton read the same bones: a file with several saddles would not fit otherwise
    for (cgltf_size i = 0; i < data->nodes_count; ++i) {
        const auto& n = data->nodes[i];
        if (!n.mesh) continue;
        const int named = place[n.has_mesh_gpu_instancing && n.parent ? n.parent - data->nodes : static_cast<std::ptrdiff_t>(i)];
        const auto [object, fresh] = objects.try_emplace(named, static_cast<int>(model.objects.size()));
        if (fresh) {
            auto& o = model.objects.emplace_back(Object{.name = model.nodes[named].name});
            if (const auto told = extras_of(n.extras); told.is_object()) {
                for (const auto& [key, to] : {std::pair{"state", &o.state}, {"note", &o.note}, {"time", &o.time}, {"choice", &o.choice}, {"label", &o.label}, {"picture", &o.picture}})
                    if (told.contains(key) && told[key].is_string()) *to = told[key].get<std::string>();
                o.by_default = told.contains("default") && told["default"] == true;
                if (const auto locks = told.find("locks"); locks != told.end() && locks->is_array())
                    for (const auto& one : *locks) if (one.is_string()) o.locks.push_back(one.get<std::string>());
            }
            if (o.label.empty()) unnamed.push_back(object->second);
        }
        for (cgltf_size p = 0; p < n.mesh->primitives_count; ++p) {
            if (n.mesh->primitives[p].type != cgltf_primitive_type_triangles) continue;
            read_primitive(n.mesh->primitives[p], model);
            auto& d = model.draws.back();
            const auto* m = n.mesh->primitives[p].material;
            d.material = static_cast<int>(m ? m - data->materials : static_cast<std::ptrdiff_t>(data->materials_count));
            d.node = place[i];
            d.skin = n.skin ? static_cast<int>(n.skin - data->skins) : -1;
            d.object = object->second;
            if (n.has_mesh_gpu_instancing) {
                if (n.skin) fail("a mesh with bones in many places");
                read_places(n, model, d);
            }
            model.objects[d.object].triangles += std::size_t{d.index_count / 3} * d.instances;
            const auto joints = d.skin >= 0 ? static_cast<std::uint32_t>(model.skins[d.skin].joints.size()) : 1u;
            d.bone_base = d.skin >= 0 && bases[d.skin] >= 0 ? static_cast<std::uint32_t>(bases[d.skin]) : model.palette_size;
            if (d.bone_base == model.palette_size) model.palette_size += d.placed ? d.instances : joints;
            if (d.skin >= 0) bases[d.skin] = static_cast<int>(d.bone_base);
            for (std::size_t v = d.base_vertex; v < model.vertices.size(); ++v)
                for (auto& joint : model.vertices[v].joints) {
                    if (d.skin < 0) joint = 0;
                    if (joint >= joints) fail("a vertex bound to a missing bone");
                }
        }
    }
    std::vector<std::string> offered;   // the choices that have pieces with a label
    for (std::size_t i = 0; i < model.objects.size(); ++i)
        if (std::ranges::find(unnamed, static_cast<int>(i)) == unnamed.end()) offered.push_back(model.objects[i].choice);
    for (const int i : unnamed) {   // it is called as its node; beside pieces with a label it stays without one, and is there while none of them is worn: the whole coat in place of the one pressed down by a saddle
        auto& o = model.objects[i];
        if (o.choice.empty() || std::ranges::find(offered, o.choice) == offered.end()) o.label = o.name;
    }
    if (model.draws.empty()) fail("no mesh in the file");
    mark_edges(model);
    read_sheets(*data, model);
    if (stopped()) return {};
    read_clips(*data, place, model);
    measure(model);
    for (std::size_t i = 0; i < pictures.size(); ++i)
        if (pictures[i].valid()) model.images[i].picture = pictures[i].get();
    find_middles(model);
    return model;
}

}  // namespace catalog
