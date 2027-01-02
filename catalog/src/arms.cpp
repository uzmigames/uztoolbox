#include "arms.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_map>

namespace catalog {

namespace {

float number(const nlohmann::json& j) {
    const float v = j.get<float>();
    if (!std::isfinite(v)) throw std::runtime_error("weapons: a number that is none");
    return v;
}

Quat turn_of(const nlohmann::json& j) {
    if (j.size() != 4) throw std::runtime_error("weapons: a turn has four numbers");
    const Quat q{number(j[0]), number(j[1]), number(j[2]), number(j[3])};
    if (q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w < .25f) throw std::runtime_error("weapons: a turn without a length");
    return unit(q);
}

float linear(float v) { return v <= .04045f ? v / 12.92f : std::pow((v + .055f) / 1.055f, 2.4f); }
float shown(float v) { v = std::clamp(v, 0.f, 1.f); return v <= .0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - .055f; }
float along(const Vec3& v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

}  // namespace

std::vector<Arm> read_arms(const std::filesystem::path& file) try {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("weapons: cannot be opened");
    const auto all = nlohmann::json::parse(in);
    if (all.value("schema", "") != "uz.weapons/1") throw std::runtime_error("weapons: not a table of the format uz.weapons/1");
    std::vector<Arm> out;
    std::set<std::string> taken;
    for (const auto& one : all.at("weapons")) {
        Arm a{.id = one.at("id"), .name = one.at("name"), .file = one.at("file"), .pace = one.value("pace", ""), .bone = one.at("at").at("bone")};
        if (a.id.empty() || a.name.empty() || !taken.insert(a.id).second) throw std::runtime_error("weapons: \"" + a.id + "\" without a name, or there twice");
        if (a.file.empty() || a.file.find_first_of("/\\:") != std::string::npos) throw std::runtime_error("weapons: \"" + a.file + "\" is not a file beside the table");
        const std::string place = one.at("place");
        if (place != "weapon" && place != "offhand") throw std::runtime_error("weapons: " + a.id + " lies in \"" + place + "\"; weapon or offhand");
        a.offhand = place == "offhand";
        a.hands = one.value("hands", 1);
        a.length = number(one.value("length", nlohmann::json(0)));
        a.weight = number(one.value("weight", nlohmann::json(0)));
        a.hold = one.value("hold", "");
        if (const auto carry = one.find("carry"); carry != one.end()) {
            for (const auto& [key, to] : {std::pair{"swing", &a.share.swing}, std::pair{"lag", &a.share.lag}, std::pair{"steady", &a.share.steady}}) if (carry->contains(key)) *to = number(carry->at(key));
            a.free_hand = a.hands > 1 && carry->value("free_hand", false);
            if (a.share.swing < 0 || a.share.swing > 1 || a.share.lag < 0 || a.share.lag > .5f || a.share.steady < 0 || a.share.steady > 1) throw std::runtime_error("weapons: " + a.id + " is carried with a share from 0 to 1 and a delay up to half a second");
        }
        if (const auto kinds = one.find("kinds"); kinds != one.end()) a.kinds = kinds->get<std::vector<std::string>>();
        a.kinds.push_back(a.offhand ? "off-hand" : a.hands > 1 ? "two-handed" : "one-handed");
        for (const auto& [body, at] : one.at("at").items()) {
            if (body == "bone") continue;
            const auto& p = at.at("p");
            if (p.size() != 3) throw std::runtime_error("weapons: a place has three numbers");
            a.at[body] = {{number(p[0]), number(p[1]), number(p[2])}, turn_of(at.at("q"))};
        }
        if (a.at.empty()) throw std::runtime_error("weapons: " + a.id + " has no place in the hand");
        for (const auto& [body, key] : {std::pair{"Male", "fingers"}, std::pair{"Female", "fingers_Female"}})
            if (const auto hands = one.find(one.contains(key) ? key : "fingers"); hands != one.end())
                for (const auto& [hand, bones] : hands->items())
                    if (hand.ends_with(a.bone.ends_with("_l") ? "_l" : "_r")) for (const auto& [bone, q] : bones.items()) a.fingers[body][bone] = turn_of(q);
        if (const auto effects = one.find("effects"); effects != one.end())
            for (const auto& e : *effects) {
                const auto& p = e.at("at");
                if (p.size() != 3) throw std::runtime_error("weapons: a place has three numbers");
                a.effects.push_back({e.at("file"), e.value("name", ""), {number(p[0]), number(p[1]), number(p[2])}});
            }
        out.push_back(std::move(a));
    }
    return out;
} catch (const nlohmann::json::exception& e) {
    throw std::runtime_error(std::string("weapons: ") + e.what());
}

FigureMesh load_arm(const std::filesystem::path& glb) {
    using namespace DirectX;
    auto m = load_glb(glb);
    std::vector<XMFLOAT4X4> stands(m.nodes.size());   // at rest, in the file
    for (std::size_t i = 0; i < m.nodes.size(); ++i) {
        const auto& n = m.nodes[i];
        auto own = XMMatrixAffineTransformation(XMLoadFloat3(&n.rest.s), XMVectorZero(), XMLoadFloat4(&n.rest.r), XMLoadFloat3(&n.rest.t));
        if (n.parent >= 0) own = own * XMLoadFloat4x4(&stands[n.parent]);
        XMStoreFloat4x4(&stands[i], own);
    }
    FigureMesh mesh;
    mesh.images = std::move(m.images);
    int white = -1;
    for (const auto& d : m.draws) {
        if (d.placed) continue;
        auto part = part_of(m.materials[d.material]);
        if (const auto& look = m.materials[d.material]; look.glow >= 0) part.glow = look.glow, part.emissive[0] = look.emissive.x, part.emissive[1] = look.emissive.y, part.emissive[2] = look.emissive.z;
        if (part.colour < 0) {   // without a map of its own it would wear that of the body
            if (white < 0) white = static_cast<int>(mesh.images.size()), mesh.images.push_back({Texel::Color, {1, 1, {255, 255, 255, 255}}});
            part.colour = white;
        }
        part.first = static_cast<unsigned>(mesh.indices.size());
        part.count = d.index_count;
        const auto world = d.skin < 0 ? XMLoadFloat4x4(&stands[d.node]) : XMMatrixIdentity();
        const auto turned = XMMatrixTranspose(XMMatrixInverse(nullptr, world));
        std::unordered_map<std::uint32_t, std::uint32_t> taken;
        for (std::uint32_t i = 0; i < d.index_count; ++i) {
            const auto from = d.base_vertex + m.indices[d.first_index + i];
            const auto [it, fresh] = taken.try_emplace(from, static_cast<std::uint32_t>(mesh.vertices.size()));
            mesh.indices.push_back(it->second);
            if (!fresh) continue;
            const auto& v = m.vertices[from];
            XMFLOAT3 p, n;
            XMStoreFloat3(&p, XMVector3Transform(XMLoadFloat3(&v.position), world));
            XMStoreFloat3(&n, XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&v.normal), turned)));
            BodyMesh::Vertex to{{p.x, p.y, p.z}, {}, {v.uv.x, v.uv.y}, {}, {255, 0, 0, 0}};
            const float way[] = {n.x, n.y, n.z};
            for (int k = 0; k < 3; ++k) to.normal[k] = static_cast<std::int16_t>(std::lround(std::clamp(way[k], -1.f, 1.f) * 32767));
            mesh.vertices.push_back(to);
        }
        mesh.parts.push_back(std::move(part));
    }
    if (mesh.indices.empty()) throw std::runtime_error("nothing in it can be drawn");
    return mesh;
}

Picture arm_tile(const FigureMesh& mesh, int side) {
    constexpr int kFiner = 2;
    const int n = side * kFiner;
    Vec3 lo{1e9f, 1e9f, 1e9f}, hi{-1e9f, -1e9f, -1e9f};
    for (const auto& v : mesh.vertices) {
        lo = {std::min(lo.x, v.place[0]), std::min(lo.y, v.place[1]), std::min(lo.z, v.place[2])};
        hi = {std::max(hi.x, v.place[0]), std::max(hi.y, v.place[1]), std::max(hi.z, v.place[2])};
    }
    const Vec3 size = hi - lo, middle = (lo + hi) * .5f;
    std::array<int, 3> by{0, 1, 2};   // the longest first, the flattest last
    std::ranges::stable_sort(by, [&](int a, int b) { return along(size, a) > along(size, b) * 1.02f; });
    const Vec3 axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    const bool slender = along(size, by[0]) > 1.7f * along(size, by[1]);
    // the longest upright, or from corner to corner when it is slender; the flat side to the eye, a little turned
    const Vec3 up = axes[by[0]], to_eye = axes[by[2]], right = cross(up, to_eye);
    const Quat lean = about({0, 0, 1}, slender ? -.785f : 0) * about({0, 1, 0}, .5f);
    const auto seen = [&](const Vec3& v) { return lean * Vec3{dot(v, right), dot(v, up), dot(v, to_eye)}; };
    std::vector<Vec3> at(mesh.vertices.size());
    float left = 1e9f, most = -1e9f, low = 1e9f, high = -1e9f;
    for (std::size_t i = 0; i < at.size(); ++i) {
        const auto& p = mesh.vertices[i].place;
        at[i] = seen(Vec3{p[0], p[1], p[2]} - middle);
        left = std::min(left, at[i].x); most = std::max(most, at[i].x); low = std::min(low, at[i].y); high = std::max(high, at[i].y);
    }
    const float scale = n * .9f / std::max({most - left, high - low, 1e-6f});
    for (auto& p : at) p = {(p.x - (left + most) / 2) * scale + n * .5f, n * .5f - (p.y - (low + high) / 2) * scale, p.z};
    std::vector<float> depth(static_cast<std::size_t>(n) * n, -std::numeric_limits<float>::max());
    std::vector<std::array<float, 4>> fine(depth.size());
    const Vec3 light = unit(Vec3{-.5f, .75f, .9f});
    for (const auto& part : mesh.parts) {
        const Picture* map = part.colour >= 0 && static_cast<std::size_t>(part.colour) < mesh.images.size() ? &mesh.images[part.colour].picture : nullptr;
        for (unsigned i = part.first; i + 2 < part.first + part.count; i += 3) {
            const unsigned c[] = {mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]};
            const Vec3 &p = at[c[0]], &q = at[c[1]], &r = at[c[2]];
            const float area = (q.x - p.x) * (r.y - p.y) - (q.y - p.y) * (r.x - p.x);
            if (std::abs(area) < 1e-6f) continue;
            const int x0 = std::max(0, static_cast<int>(std::min({p.x, q.x, r.x}))), x1 = std::min(n - 1, static_cast<int>(std::max({p.x, q.x, r.x})) + 1);
            const int y0 = std::max(0, static_cast<int>(std::min({p.y, q.y, r.y}))), y1 = std::min(n - 1, static_cast<int>(std::max({p.y, q.y, r.y})) + 1);
            for (int y = y0; y <= y1; ++y) for (int x = x0; x <= x1; ++x) {
                const float px = x + .5f, py = y + .5f;
                const float b = ((px - p.x) * (r.y - p.y) - (py - p.y) * (r.x - p.x)) / area, g = ((q.x - p.x) * (py - p.y) - (q.y - p.y) * (px - p.x)) / area, a = 1 - b - g;
                if (a < 0 || b < 0 || g < 0) continue;
                const float z = p.z * a + q.z * b + r.z * g;
                const auto cell = static_cast<std::size_t>(y) * n + x;
                if (z <= depth[cell]) continue;
                Vec3 way{};
                float u = 0, v = 0;
                const float share[] = {a, b, g};
                for (int k = 0; k < 3; ++k) {
                    const auto& w = mesh.vertices[c[k]];
                    way += Vec3{w.normal[0] / 32767.f, w.normal[1] / 32767.f, w.normal[2] / 32767.f} * share[k];
                    u += w.uv[0] * share[k]; v += w.uv[1] * share[k];
                }
                std::array<float, 4> colour{part.tint[0], part.tint[1], part.tint[2], 1};
                if (map && map->width > 0 && map->height > 0) {
                    const int tx = std::clamp(static_cast<int>((u - std::floor(u)) * map->width), 0, map->width - 1), ty = std::clamp(static_cast<int>((v - std::floor(v)) * map->height), 0, map->height - 1);
                    const auto* t = &map->rgba[(static_cast<std::size_t>(ty) * map->width + tx) * 4];
                    if (part.cutoff > 0 && t[3] / 255.f < part.cutoff) continue;
                    for (int k = 0; k < 3; ++k) colour[k] *= linear(t[k] / 255.f);
                }
                depth[cell] = z;
                way = unit(seen(way));
                if (way.z < 0) way = way * -1;
                const float lit = .3f + 1.1f * std::max(0.f, dot(way, light)) + .5f * std::pow(std::max(0.f, dot(way, unit(light + Vec3{0, 0, 1}))), 24.f);
                for (int k = 0; k < 3; ++k) colour[k] *= lit;
                fine[cell] = colour;
            }
        }
    }
    // dark wood and black iron on the dark tile were not seen (owner, 2027-01-02): the brighter part of every weapon is brought to the same light, its colours stay
    std::vector<float> light_of;
    for (const auto& one : fine) if (one[3] > 0) light_of.push_back(.2126f * one[0] + .7152f * one[1] + .0722f * one[2]);
    if (!light_of.empty()) {
        const auto at_four_fifths = light_of.begin() + static_cast<std::ptrdiff_t>(light_of.size() * 4 / 5);
        std::ranges::nth_element(light_of, at_four_fifths);
        const float gain = std::clamp(.34f / std::max(*at_four_fifths, 1e-4f), 1.f, 16.f);
        for (auto& one : fine) for (int k = 0; k < 3; ++k) one[k] = std::min(one[k] * gain, 1.f);
    }
    Picture out{side, side, std::vector<std::uint8_t>(static_cast<std::size_t>(side) * side * 4)};
    for (int y = 0; y < side; ++y) for (int x = 0; x < side; ++x) {
        std::array<float, 4> sum{};
        for (int k = 0; k < kFiner * kFiner; ++k) {
            const auto& one = fine[static_cast<std::size_t>(y * kFiner + k / kFiner) * n + x * kFiner + k % kFiner];
            for (int c = 0; c < 4; ++c) sum[c] += one[c];
        }
        auto* to = &out.rgba[(static_cast<std::size_t>(y) * side + x) * 4];
        for (int c = 0; c < 3; ++c) to[c] = static_cast<std::uint8_t>(shown(sum[3] > 0 ? sum[c] / sum[3] : 0) * 255 + .5f);
        to[3] = static_cast<std::uint8_t>(sum[3] / (kFiner * kFiner) * 255 + .5f);
    }
    return out;
}

bool Arm::is(const std::string& word) const { return word == id || std::ranges::find(kinds, word) != kinds.end(); }

namespace {
const Arm* called(const std::string& id, bool offhand, const std::vector<Arm>& arms) {
    const auto it = std::ranges::find_if(arms, [&](const Arm& a) { return a.id == id && a.offhand == offhand; });
    return it == arms.end() ? nullptr : &*it;
}
const Arm* first_of(const std::vector<std::string>& words, bool offhand, const std::vector<Arm>& arms) {
    for (const auto& word : words) for (const auto& a : arms) if (a.offhand == offhand && a.is(word)) return &a;
    return nullptr;
}
bool any_of(const Arm* arm, const std::vector<std::string>& words) { return arm && std::ranges::any_of(words, [&](const std::string& w) { return arm->is(w); }); }
}  // namespace

bool fits(const std::vector<std::string>& made_for, const Hands& hands, const std::vector<Arm>& arms) {
    if (made_for.empty()) return true;
    const auto* weapon = called(hands.weapon, false, arms);
    const auto* other = weapon && weapon->hands > 1 ? nullptr : called(hands.offhand, true, arms);
    if (!weapon && !other) return std::ranges::find(made_for, "none") != made_for.end();
    const bool one = first_of(made_for, false, arms), two = first_of(made_for, true, arms);
    return (one || two) && (!one || any_of(weapon, made_for)) && (!two || any_of(other, made_for));
}

Hands hands_for(const std::vector<std::string>& made_for, Hands hands, const std::vector<Arm>& arms) {
    if (fits(made_for, hands, arms)) return hands;
    const auto* weapon = first_of(made_for, false, arms);
    const auto* other = first_of(made_for, true, arms);
    if (!weapon && !other) {
        if (std::ranges::find(made_for, "none") != made_for.end()) hands.weapon = hands.offhand = "";
        return hands;
    }
    if (weapon && !any_of(called(hands.weapon, false, arms), made_for)) hands.weapon = weapon->id;
    if (other && !any_of(called(hands.offhand, true, arms), made_for)) hands.offhand = other->id;
    const auto* now = called(hands.weapon, false, arms);
    if (now && now->hands > 1 && !weapon) hands.weapon = "";   // a two-handed one hides the off hand, it comes back with the next
    return hands;
}

void lay_holds(const Skeleton& s, const Moves& moves, const Held& held, const std::array<float, 2>& weight, BodyPose& pose) {
    const auto lay = [&](const std::string& hold, const char* from, float much) {
        if (const auto* clip = hold.empty() || much <= 0 ? nullptr : moves.clip(hold)) lay_over(s, s.bone(from), moves.pose(*clip, 0), much, pose);
    };
    const bool left = held.free_hand && !held.piece[0].side;   // a bow hangs in the left hand, and the right one is free
    if (!left) lay(held.hold, "clavicle_r", weight[0]);
    if (left || held.both()) lay(held.hold, "clavicle_l", weight[0]);
    else if (!held.free_hand) lay(held.offhand_hold, "clavicle_l", weight[1]);
}

void check_bones(const Skeleton& s, const std::vector<Arm>& arms) {
    const auto known = [&](const std::string& bone) { return std::ranges::find(s.names, bone) != s.names.end(); };
    for (const auto& a : arms) {
        if (!known(a.bone)) throw std::runtime_error("weapons: " + a.id + " hangs on \"" + a.bone + "\", which is no bone");
        for (const auto& [body, fingers] : a.fingers) for (const auto& [bone, q] : fingers) if (!known(bone)) throw std::runtime_error("weapons: " + a.id + " closes \"" + bone + "\", which is no bone");
    }
}

void lay_fingers(const Skeleton& s, const std::map<std::string, Quat>& fingers, Joints& places, Turned& turns, float much) {
    if (fingers.empty() || much <= 0) return;
    std::vector<const Quat*> given(s.names.size());
    for (const auto& [bone, q] : fingers) given[s.bone(bone)] = &q;
    std::vector<char> moved(s.names.size());
    const Turned before = turns;
    for (std::size_t i = 1; i < s.names.size(); ++i) {   // parents come first
        const int p = s.parent[i];
        if (p < 0 || (!given[i] && !moved[p])) continue;
        moved[i] = 1;
        places[i] = places[p] + turns[p] * s.place[i];
        const Quat own = back(before[p]) * before[i];
        turns[i] = turns[p] * (!given[i] ? own : much < 1 ? mix(own, *given[i], much) : *given[i]);
    }
    for (const auto& [bone, of] : s.follow) { places[bone] = places[of]; turns[bone] = turns[of]; }
}

Arm::At arm_at(const Skeleton& s, const Arm& arm, const std::string& body, const Joints& places, const Turned& turns) {
    const int bone = s.bone(arm.bone);
    const auto own = arm.at.find(body);
    const auto& at = own != arm.at.end() ? own->second : arm.at.begin()->second;
    return {places[bone] + turns[bone] * at.p, turns[bone] * at.q};
}

}  // namespace catalog
