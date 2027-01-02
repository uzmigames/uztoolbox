#include "wardrobe.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <functional>
#include <numbers>
#include <stdexcept>

using namespace DirectX;

namespace catalog {
namespace {

using Json = nlohmann::json;
constexpr float kDegree = XM_PI / 180, kStep = 1 / 60.f;
constexpr int kFine = 2, kAtOnce = 6, kSettle = 90;   // points of the cloth for each of a chain; steps in one picture at most; and until it hangs
constexpr float kFree = 1e3f;   // metres: nothing holds the cloth
constexpr float kHeld = .05f;   // metres: a point that may go less far than this from its place is held there
constexpr float kInSaddle = .1f;   // of the reach of a skirt: it lies over the thighs and falls where the legs go
constexpr float kThrownBack = 6.5f, kThrownUp = 3, kThrown = 1.6f, kOnAnimal = .9f;   // the air under a cape that is thrown back, metres a second; and for how long
constexpr float kRides = 3, kHalts = 2;   // metres a second: faster than this he rides; slower than that again he has come to a halt, or to a walk

Json parsed(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error(file.filename().string() + " cannot be read");
    return Json::parse(in);
}

Vec3 vec(const Json& j) { return {j.at(0).get<float>(), j.at(1).get<float>(), j.at(2).get<float>()}; }
void three(const Json& j, float (&to)[3], float by) { for (int k = 0; k < 3; ++k) to[k] = j.at(k).get<float>() * by; }

Rigid rigid(const XMFLOAT4X4& m) {
    XMFLOAT4 q;
    XMStoreFloat4(&q, XMQuaternionNormalize(XMQuaternionRotationMatrix(XMLoadFloat4x4(&m))));
    return {{q.x, q.y, q.z, q.w}, {m._41, m._42, m._43}};
}

XMMATRIX matrix(const Rigid& r) {
    return XMMatrixRotationQuaternion(XMVectorSet(r.turn.x, r.turn.y, r.turn.z, r.turn.w)) * XMMatrixTranslation(r.at.x, r.at.y, r.at.z);
}

}  // namespace

Matrix34 rows(const Rigid& r) {
    const Vec3 x = r.turn * Vec3{1, 0, 0}, y = r.turn * Vec3{0, 1, 0}, z = r.turn * Vec3{0, 0, 1};
    return {{{x.x, y.x, z.x, r.at.x}, {x.y, y.y, z.y, r.at.y}, {x.z, y.z, z.z, r.at.z}}};
}

namespace {
// From two directions to two others: the first is met, the second as near as it can be.
Quat turned(const Vec3& down, const Vec3& side, const Vec3& to_down, const Vec3& to_side) {
    const Vec3 d = unit(to_down);
    const Quat first = between(unit(down), d);
    const auto flat = [&](const Vec3& v) { return unit(v - d * dot(v, d)); };
    return between(flat(first * side), flat(to_side)) * first;
}

Mass mass_of(const Vec3& v) { return {v.x, v.y, v.z, 0}; }
XMFLOAT3 float3(const Vec3& v) { return {v.x, v.y, v.z}; }

}  // namespace

std::vector<OutfitRow> read_outfits(const std::filesystem::path& table) {
    std::vector<OutfitRow> out;
    std::error_code gone;
    if (!std::filesystem::exists(table, gone)) return out;
    try {
        const auto told = parsed(table);
        if (told.value("schema", "") != "uz.outfits/1") throw std::runtime_error("it is of another kind than uz.outfits/1");
        for (const auto& r : told.at("outfits")) {
            OutfitRow row{r.at("id"), r.at("name"), r.value("body", "Male"), r.at("file"), r.value("picture", "")};
            if (row.id.empty() || row.name.empty() || row.file.empty()) throw std::runtime_error("a row without id, name or file");
            if (std::ranges::any_of(out, [&](const OutfitRow& o) { return o.id == row.id || o.name == row.name; })) throw std::runtime_error(row.name + " is there twice");
            out.push_back(std::move(row));
        }
    } catch (const std::exception& e) { throw std::runtime_error(std::string("outfits: ") + e.what()); }
    return out;
}

// Project/garment.py: a cloth that is simulated as a sheet. The vertices that it carries go over from their bones to three points of the net.
static void read_net(const Json& j, const Model& m, ArmourSet& o, const std::function<int(const std::string&)>& bone) {
    auto net = std::make_shared<GarmentNet>();
    auto& n = *net;
    const auto floats = [&](const Json& from) { return from.get<std::vector<float>>(); };
    const auto numbers = [&](const Json& from) { return from.get<std::vector<int>>(); };
    const auto p = floats(j.at("points"));
    for (std::size_t i = 0; i + 2 < p.size(); i += 3) n.points.push_back({p[i], p[i + 1], p[i + 2]});
    n.triangles = j.at("triangles").get<std::vector<std::uint32_t>>();
    for (const auto& [key, to] : {std::pair{"stretch", &n.stretch}, std::pair{"shear", &n.shear}, std::pair{"bend", &n.bend}}) {
        const auto l = numbers(j.at("links").at(key));
        for (std::size_t i = 0; i + 1 < l.size(); i += 2) to->emplace_back(l[i], l[i + 1]);
    }
    n.hangs = numbers(j.at("hangs")), n.hangs_by = floats(j.at("hangs_by")), n.reach = floats(j.at("reach")), n.margin = floats(j.at("margin"));
    for (const auto& over : j.at("over")) n.over.push_back({over.at(0), over.at(1), over.at(2)});
    for (const auto& c : j.at("capsules")) n.cones.push_back({c.at("bone"), vec(c.at("from")), vec(c.at("to")), c.at("radius"), c.at("radius_to")});
    const auto& c = j.at("cloth");
    for (const auto& [key, to] : {std::pair{"stretch", &n.stretch_share}, std::pair{"shear", &n.shear_share}, std::pair{"bend", &n.bend_share}, std::pair{"mass", &n.mass}, std::pair{"air", &n.air}, std::pair{"friction", &n.friction},
             std::pair{"damping", &n.damping}, std::pair{"along", &n.along}, std::pair{"turns_along", &n.turns_along}, std::pair{"steps_a_second", &n.steps}}) *to = c.value(key, *to);
    n.check();
    std::vector<int> named;
    for (const auto& called : j.at("bones")) named.push_back(bone(called));
    const auto lead = numbers(j.at("pose_bones"));
    const auto share = floats(j.at("pose_shares"));
    if (lead.size() != n.points.size() * 4 || share.size() != lead.size()) throw std::runtime_error("each point of a net goes with four bones");
    for (std::size_t i = 0; i < lead.size(); i += 4) {
        o.net.bones.push_back({named.at(lead[i]), named.at(lead[i + 1]), named.at(lead[i + 2]), named.at(lead[i + 3])});
        o.net.shares.push_back({share[i], share[i + 1], share[i + 2], share[i + 3]});
    }
    o.net.parent = bone(j.at("parent"));
    o.net.first = o.drawn.size();
    if (o.net.first + n.points.size() > 65536) throw std::runtime_error("it has more than 65536 bones");
    o.drawn.insert(o.drawn.end(), n.points.size(), o.net.parent);
    for (const auto& b : j.at("bind")) {
        const auto slot = b.at("slot").get<std::string>();
        const auto of = numbers(b.at("of"));
        std::size_t part = 0, first = 0, count = 0;
        for (const auto& d : m.draws) {   // mesh_of: a part for each draw, its vertices in the order in which the triangles name them
            if (d.placed) continue;
            std::uint32_t last = 0;
            const auto& at = o.mesh.parts[part++];
            for (unsigned i = at.first; i < at.first + at.count; ++i) last = std::max(last, o.mesh.indices[i]);
            if (d.object >= 0 && m.objects[d.object].name == "Slot_" + slot) { count = last + 1 - first; break; }
            first = last + std::size_t{1};
        }
        if (count != b.at("vertices").get<std::size_t>() || of.size() % 6) throw std::runtime_error("the net was made for another " + slot + ": run Project/garment.py again");
        for (std::size_t i = 0; i < of.size(); i += 6) {
            auto& v = o.mesh.vertices.at(first + of[i]);
            const int w[] = {of[i + 4], of[i + 5], 255 - of[i + 4] - of[i + 5], 0};
            for (int k = 0; k < 4; ++k) {
                v.bones[k] = static_cast<std::uint16_t>(k < 3 ? o.net.first + of[i + 1 + k] : 0);
                v.weights[k] = static_cast<std::uint8_t>(std::clamp(w[k], 0, 255));
            }
        }
    }
    o.net.cloth = std::move(net);
}

std::shared_ptr<ArmourSet> load_armour_set(const std::filesystem::path& glb) {
    auto out = std::make_shared<ArmourSet>();
    auto& o = *out;
    const auto name = glb.stem().string();
    try {
        auto file = glb;
        const auto told = parsed(file.replace_extension(".json"));
        if (told.value("schema", "") != "uz.outfit/1") throw std::runtime_error("it is of another kind than uz.outfit/1");
        const auto bone = [&](const std::string& called) {
            for (std::size_t i = 0; i < o.bones.size(); ++i) if (o.bones[i].name == called) return static_cast<int>(i);
            throw std::runtime_error("no bone " + called);
        };
        for (const auto& b : told.at("bones")) {
            const auto m = b.at("inverse_bind").get<std::vector<float>>();
            if (m.size() != 16) throw std::runtime_error("a matrix has sixteen numbers");
            o.bones.push_back({b.at("name"), rigid(XMFLOAT4X4(m.data()))});
        }
        const auto stands = [&](int b) { return o.bones[b].from_rest.back().at; };
        const Json none = Json::array();
        const auto list = [&](const char* key) -> const Json& { const auto at = told.find(key); return at == told.end() ? none : *at; };
        for (const auto& h : list("helpers")) {
            ArmourSet::Helper to{bone(h.at("bone")), bone(h.at("parent")), bone(h.at("of")), vec(h.at("at")), {}, h.value("roll", true)};
            if (!to.roll) to.along = unit(stands(bone(h.at("end"))) - stands(to.of));
            three(h.at("share"), to.share, 1);
            three(h.at("least"), to.least, kDegree);
            three(h.at("most"), to.most, kDegree);
            o.helpers.push_back(to);
        }
        for (const auto& h : list("hangs")) o.hangs.push_back({bone(h.at("bone")), bone(h.at("parent")), vec(h.at("at")), h.at("share"), h.at("most").get<float>() * kDegree});
        for (const auto& s : list("sheets")) {
            ArmourSet::Flap flap{bone(s.at("parent")), {}, s.value("lies_on", std::vector<std::string>{}), s.value("drive", 0.f), s.value("damping", -1.f), s.contains("with") ? bone(s.at("with")) : -1};
            for (const auto& c : s.at("columns")) {
                ArmourSet::Column column;
                for (const auto& b : c.at("bones")) column.bones.push_back(bone(b));
                for (const auto& p : c.at("points")) column.points.push_back(vec(p));
                column.free = c.value("free", column.free), column.leans = c.value("leans", column.leans);
                if (column.leans.size() != (flap.with < 0 ? 0 : column.points.size())) throw std::runtime_error("a sheet that leans says by how much at every point of its chains");
                if (!column.free.empty() && column.free.size() != column.points.size()) throw std::runtime_error("a chain has a limit for every point");
                if (column.bones.empty() || column.points.size() != column.bones.size() + 1) throw std::runtime_error("a chain has one point more than bones");
                if (!flap.columns.empty() && flap.columns[0].points.size() != column.points.size()) throw std::runtime_error("the chains of a sheet are of one length");
                flap.columns.push_back(std::move(column));
            }
            if (flap.columns.size() < 2) throw std::runtime_error("a sheet has two chains or more");
            o.flaps.push_back(std::move(flap));
        }
        for (auto [key, to] : {std::pair{"capsules", &o.rounds}, std::pair{"mount_capsules", &o.mount_rounds}})
            for (const auto& c : list(key)) to->push_back({c.at("bone"), vec(c.at("from")), vec(c.at("to")), c.at("radius"), c.value("named_only", false)});
        std::vector<std::tuple<std::string, std::size_t, std::size_t>> over;   // of each: its first round, and how many
        for (const auto& c : list("carried")) {   // what is worn over the cloth: it lies on it, and the part under it stays where it is held
            o.carries = true;
            over.emplace_back(c.at("name").get<std::string>(), o.rounds.size(), c.at("capsules").size());
            for (const auto& r : c.at("capsules")) o.rounds.push_back({c.at("bone"), vec(r.at("from")), vec(r.at("to")), r.at("radius")});
            const auto free = c.at("free").get<std::vector<std::vector<std::vector<float>>>>();
            if (free.size() != o.flaps.size()) throw std::runtime_error("what is carried tells of every sheet");
            for (std::size_t f = 0; f < free.size(); ++f) {
                auto& columns = o.flaps[f].columns;
                if (free[f].size() != columns.size()) throw std::runtime_error("what is carried tells of every chain");
                for (std::size_t i = 0; i < columns.size(); ++i) {
                    columns[i].free.resize(columns[i].points.size(), kFree);
                    if (free[f][i].size() != columns[i].free.size()) throw std::runtime_error("what is carried tells of every point");
                    std::ranges::transform(free[f][i], columns[i].free, columns[i].free.begin(), [](float a, float b) { return std::min(a, b); });
                }
            }
        }
        if (const auto c = told.find("cloth"); c != told.end()) {
            o.mass = c->value("mass", o.mass);
            o.friction = c->value("friction", o.friction);
            o.thickness = c->value("thickness", o.thickness);
            if (c->contains("damping_per_second")) o.damping = 1 - std::exp(-c->at("damping_per_second").get<float>());
            o.along = c->value("share_of_the_body_movement_that_carries_the_cloth", o.along);
            o.substeps = c->value("substeps_at_60", o.substeps);
            o.laid = c->value("laid_out_behind_when_he_sits_degrees", o.laid);
            o.overlap = c->value("halves_may_overlap", o.overlap);
        }
        o.skin_of = told.value("skin_of", 0u);
        for (const auto& s : list("skin")) o.skin.emplace_back(s.at(0).get<unsigned>(), s.at(1).get<unsigned>());

        auto m = load_glb(glb);
        std::vector<FigureModel::Bone> drawn;
        o.mesh = mesh_of(m, drawn, name);
        o.mesh.images = std::move(m.images);
        for (const auto& b : drawn) o.drawn.push_back(bone(m.nodes[b.node].name));
        if (const auto& told_net = list("nets"); told_net.is_object()) read_net(told_net, m, o, bone);
        for (const auto& a : list("arms")) {
            ArmourSet::Arm arm{a.at("arm"), bone(a.at("bone"))};
            const auto& q = a.at("q");
            arm.at = {unit(Quat{q.at(0), q.at(1), q.at(2), q.at(3)}), vec(a.at("p"))};
            const auto slot = a.at("slot").get<std::string>();
            const auto shows = std::ranges::find_if(m.draws, [&](const Draw& d) { return d.skin >= 0 && d.object >= 0 && m.objects[d.object].name == slot; });
            if (shows == m.draws.end()) throw std::runtime_error("the set has no " + slot);
            for (int s = 0; s < shows->skin; ++s) arm.first += m.skins[s].joints.size();   // mesh_of: the bones of all skins in one row
            arm.count = m.skins[shows->skin].joints.size();
            for (const auto& [called, first, count] : over) if (slot == "Slot_" + called) arm.round = first, arm.rounds = count;
            o.arms.push_back(std::move(arm));
        }
        for (const auto& t : list("motion")) {   // the map lies in the project, named from its root: the first folder above this file that has the first part of the name
            ArmourSet::Motion piece{t.at("material").get<std::string>()};
            const std::filesystem::path map = std::filesystem::u8path(t.at("map").get<std::string>());
            std::error_code gone;
            for (auto up = std::filesystem::absolute(glb, gone).parent_path(); !map.empty() && up.has_relative_path(); up = up.parent_path())
                if (std::filesystem::exists(up / *map.begin(), gone)) { piece.map = up / map; break; }
            std::vector<std::uint32_t> own(o.mesh.vertices.size(), ~0u);
            for (const auto& part : o.mesh.parts) if (part.material == piece.material) for (unsigned i = part.first; i < part.first + part.count; ++i) {
                const auto v = o.mesh.indices[i];
                if (own[v] == ~0u) {
                    const auto& from = o.mesh.vertices[v];
                    own[v] = static_cast<std::uint32_t>(piece.at.size());
                    piece.at.push_back({from.place[0], from.place[1], from.place[2]});
                    piece.uv.push_back(from.uv[0]), piece.uv.push_back(from.uv[1]);
                }
                piece.triangles.push_back(own[v]);
            }
            if (!piece.map.empty() && !piece.triangles.empty()) o.motion.push_back(std::move(piece));
        }
    } catch (const std::exception& e) { throw std::runtime_error("outfits: " + name + ": " + e.what()); }
    return out;
}

std::vector<std::uint32_t> skin_left(const ArmourSet& outfit, const std::vector<std::uint32_t>& body) {
    if (outfit.skin_of * std::size_t{3} != body.size()) throw std::runtime_error("the armour was made for another body: make it again with Project/outfit.py");
    std::vector<std::uint32_t> out;
    for (const auto& [first, count] : outfit.skin) {
        if (first > outfit.skin_of || count > outfit.skin_of - first) throw std::runtime_error("the armour leaves skin that the body does not have");
        out.insert(out.end(), body.begin() + first * std::size_t{3}, body.begin() + (first + std::size_t{count}) * 3);
    }
    return out;
}

Dressed::Dressed(std::shared_ptr<const ArmourSet> outfit, const Skeleton& skeleton) : outfit_(std::move(outfit)) {
    const auto& o = *outfit_;
    const auto of = [&](const std::string& name) {
        const auto at = std::ranges::find(skeleton.names, name);
        return at == skeleton.names.end() ? -1 : static_cast<int>(at - skeleton.names.begin());
    };
    std::vector<char> made(o.bones.size());
    for (const auto& h : o.helpers) made[h.bone] = 1;
    for (const auto& h : o.hangs) made[h.bone] = 1;
    for (const auto& f : o.flaps) for (const auto& c : f.columns) for (const int b : c.bones) made[b] = 1;
    for (std::size_t i = 0; i < o.bones.size(); ++i) of_body_.push_back(made[i] ? -1 : of(o.bones[i].name));
    for (const int b : o.drawn) if (of_body_[b] < 0 && !made[b]) throw std::runtime_error("outfits: nothing moves the bone " + o.bones[b].name);
    for (const auto& r : o.rounds) {   // on a bone of the body, or on one that is worked out here: a plate that stands off the limb
        const auto own = std::ranges::find(o.bones, r.bone, &ArmourSet::Bone::name);
        round_of_.push_back(of(r.bone));
        round_own_.push_back(round_of_.back() < 0 && own != o.bones.end() ? static_cast<int>(own - o.bones.begin()) : -1);
        if (round_of_.back() < 0 && round_own_.back() < 0) throw std::runtime_error("outfits: neither the body nor the set has the bone " + r.bone);
    }
    worn_.resize(o.bones.size());
    taken_.resize(o.arms.size());
    lean_.resize(o.arms.size());
    matrices_.resize(o.drawn.size());
    if (o.net.cloth) {
        garment_ = std::make_shared<Garment>(o.net.cloth);
        for (const auto& c : o.net.cloth->cones) if (cone_of_.push_back(of(c.bone)); cone_of_.back() < 0) throw std::runtime_error("outfits: the body has no bone " + c.bone);
    }
    for (const auto& flap : o.flaps) {
        const std::size_t wide = (flap.columns.size() - 1) * kFine + 1, high = (flap.columns[0].points.size() - 1) * kFine + 1;
        const auto at = [&](std::size_t x, std::size_t y) {
            const auto along = [&](std::size_t c) { const auto& p = flap.columns[c].points; const std::size_t r = std::min(y / kFine, p.size() - 2); return mix(p[r], p[r + 1], static_cast<float>(y - r * kFine) / kFine); };
            const std::size_t c = std::min(x / kFine, flap.columns.size() - 2);
            return mix(along(c), along(c + 1), static_cast<float>(x - c * kFine) / kFine);
        };
        const auto share = [&](auto of, float none, std::size_t x, std::size_t y) {
            const auto along = [&](std::size_t c) { const auto& p = flap.columns[c].*of; if (p.empty()) return none; const std::size_t r = std::min(y / kFine, p.size() - 2); return std::lerp(p[r], p[r + 1], static_cast<float>(y - r * kFine) / kFine); };
            const std::size_t c = std::min(x / kFine, flap.columns.size() - 2);
            return std::lerp(along(c), along(c + 1), static_cast<float>(x - c * kFine) / kFine);
        };
        Sheet s;
        std::vector<Vec3> rest;
        std::vector<float> leans;
        for (std::size_t y = 0; y < high; ++y) for (std::size_t x = 0; x < wide; ++x) {
            rest.push_back(at(x, y));
            s.points.push_back(float3(rest.back()));
            s.max_distance.push_back(y ? share(&ArmourSet::Column::free, kFree, x, y) : 0);
            if (flap.with >= 0) leans.push_back(share(&ArmourSet::Column::leans, 0.f, x, y));
            if (!x || !y) continue;
            const auto i = static_cast<std::uint32_t>(y * wide + x), up = i - static_cast<std::uint32_t>(wide);
            for (const auto corner : {up - 1, i - 1, i, up - 1, i, up}) s.triangles.push_back(corner);
        }
        s.joints.resize(rest.size());
        s.weights.resize(rest.size(), {1, 0, 0, 0});
        s.backstop_distance.resize(rest.size());
        s.backstop_radius.resize(rest.size());
        for (const auto* list : {&o.rounds, &o.mount_rounds}) for (const auto& r : *list) s.capsules.push_back({0, float3(r.from), float3(r.to), r.radius});
        s.mass = o.mass, s.friction = o.friction, s.thickness = o.thickness, s.damping = o.damping, s.substeps = o.substeps;
        cloths_.emplace_back(s);
        reach_.push_back(s.max_distance);
        leans_.push_back(std::move(leans));
        if (!flap.lies_on.empty()) cloths_.back().motion({}, {}, 0, 1, std::vector<float>(rest.size(), flap.drive), std::vector<float>(rest.size(), flap.damping));
        Cloth::Pose hangs;
        for (const auto& p : rest) hangs.at.push_back(mass_of(p));
        cloths_.back().posed(hangs);
        float back = 0;                                        // behind him is where the world is
        for (std::size_t i = 0; i < rest.size(); ++i) back -= hangs.normal[i].z;
        outward_.push_back(back < 0 ? -1.f : 1.f);
        rest_.push_back(std::move(rest));
    }
    aimed_.resize(cloths_.size());
    free_ = reach_;
    for (std::size_t a = 0; a < o.flaps.size(); ++a) for (std::size_t b = a + 1; b < o.flaps.size(); ++b) {   // two on the same bone whose edges lie about a column apart are the halves of one cloth
        const auto &of_a = o.flaps[a].columns, &of_b = o.flaps[b].columns;
        if (o.flaps[a].parent != o.flaps[b].parent || of_a[0].points.size() != of_b[0].points.size()) continue;
        Slit s{a, b};
        float least = 2 * length(of_a[1].points[0] - of_a[0].points[0]);
        bool found = false;
        for (const bool last_a : {false, true}) for (const bool last_b : {false, true})
            if (const float far = length((last_a ? of_a.back() : of_a.front()).points[0] - (last_b ? of_b.back() : of_b.front()).points[0]); far < least) least = far, s.a_last = last_a, s.b_last = last_b, found = true;
        if (!found) continue;
        const auto middle = [](const std::vector<Vec3>& all) { Vec3 sum{}; for (const auto& p : all) sum = sum + p; return sum * (1 / static_cast<float>(all.size())); };
        const Vec3 down = unit(of_a[0].points.back() - of_a[0].points.front()), way = middle(rest_[a]) - middle(rest_[b]);
        s.across = unit(way - down * dot(way, down));
        slits_.push_back(s);
    }
}

std::size_t Dressed::wide(std::size_t flap) const { return (outfit_->flaps[flap].columns.size() - 1) * kFine + 1; }

void Dressed::motion(std::size_t flap, std::vector<float> reach, const std::vector<float>& inward, float ball, const std::vector<float>& drive, const std::vector<float>& damping) {
    if (!outfit_->flaps[flap].lies_on.empty()) return;
    const auto& free = free_[flap];
    reach.resize(free.size(), kFree);
    for (std::size_t i = 0; i < free.size(); ++i) reach[i] = std::min(free[i], std::max(0.f, reach[i]));
    cloths_[flap].motion(reach, inward, ball, outward_[flap], drive, damping);
    reach_[flap] = std::move(reach);
}

void Dressed::aim(const State& state, std::size_t flap, Cloth::Pose& pose) const {
    const auto& o = *outfit_;
    pose.at.clear(), pose.from.clear(), pose.to.clear();
    const auto& only = o.flaps[flap].lies_on;
    for (std::size_t i = 0; i < rest_[flap].size(); ++i) {
        const auto& p = rest_[flap][i];
        // The place a point is held to gives way to the animal and lies on top of it. Held inside it, as under a shield on his back that reaches down to the saddle,
        // the cloth could not be pushed out, because what holds it has the last word, and what hung from it stayed there in a heap.
        Vec3 at = state.parents[flap] * p;
        if (!leans_[flap].empty()) at = mix(at, state.with[flap] * p, leans_[flap][i]);
        for (int again = 0; again < 2 && only.empty(); ++again) for (std::size_t r = 0; r < o.mount_rounds.size(); ++r) {
            const auto& [from, to] = state.rounds[o.rounds.size() + r];
            const Vec3 axis = to - from, on = from + axis * std::clamp(dot(at - from, axis) / std::max(dot(axis, axis), 1e-12f), 0.f, 1.f);
            const float out = o.mount_rounds[r].radius + o.thickness, beside = std::hypot(at.x - on.x, at.z - on.z);
            if (length(at - on) < out) at.y = on.y + std::sqrt(out * out - beside * beside);
        }
        pose.at.push_back(mass_of(at));
    }
    for (std::size_t r = 0; r < state.rounds.size(); ++r) {
        const bool meets = only.empty() ? r >= o.rounds.size() || !o.rounds[r].named_only : r < o.rounds.size() && std::ranges::find(only, o.rounds[r].bone) != only.end();
        pose.from.push_back(meets ? float3(state.rounds[r].first) : DirectX::XMFLOAT3{0, -1e3f, 0}), pose.to.push_back(meets ? float3(state.rounds[r].second) : DirectX::XMFLOAT3{0, -1e3f, 0});   // the others: far away
    }
    cloths_[flap].posed(pose);
}

void Dressed::step(const State& to, const Vec3& wind) {
    clock_ += kStep;
    Vec3 air = wind;
    if (seated_) {
        const Vec3 way = to.parents[0].at + held_.parents[0].at * -1.f;
        speed_ += (std::hypot(way.x, way.z) / kStep - speed_) * .15f;
        if (speed_ > kRides) rides_ = true;
        else if (rides_ && speed_ < kHalts) rides_ = false, thrown_ = 1, lay_ = true;   // at the halt it falls behind him as when he sat down: left to its own speed it goes on over his back and stays on the saddle
    }
    if (thrown_ > 0) {
        const Vec3 behind = this->behind(to.parents[0]);
        const float much = std::min(1.f, thrown_ * 3);
        air = air + Vec3{behind.x, 0, behind.z} * (kThrownBack * much) + Vec3{0, outfit_->carries ? 0 : kThrownUp * much, 0};   // what lies on the cape keeps it down
        thrown_ -= kStep / kThrown;
    }
    Cloth::Pose next;
    for (std::size_t f = 0; f < cloths_.size(); ++f) {
        const Rigid by = to.parents[f] * held_.parents[f].back();
        const Rigid with = to.with[f] * held_.with[f].back();
        auto& points = cloths_[f].points();
        for (std::size_t i = 0; i < cloths_[f].count(); ++i) {
            auto& p = points[i];
            if (p.w <= 0) continue;
            const Vec3 at{p.x, p.y, p.z};
            Vec3 moved = mix(at, by * at, seated_ ? 0 : outfit_->along);   // on an animal it flies as the air takes it
            if (!leans_[f].empty()) {   // a plate that swings up takes along what lies on it, instead of passing through
                // Given in the parts of the step: the whole way at its start set the point ahead of its place and of the plate, and it was pushed out on the wrong side of it.
                const Vec3 way = mix(moved, with * at, leans_[f][i]) - at;
                auto& along = cloths_[f].along();
                along.resize(cloths_[f].count());
                along[i] = {way.x, way.y, way.z, 0};
                continue;
            }
            p.x = moved.x, p.y = moved.y, p.z = moved.z;
        }
        aim(to, f, next);
        cloths_[f].backstop = cloths_[f].driven = !seated_ || !outfit_->flaps[f].lies_on.empty();   // on an animal the cloth lies behind him, not where the clip has it
        if (lay_ && seated_ && outfit_->laid > 0 && outfit_->flaps[f].lies_on.empty()) lay(f, next, to.parents[f]);
        cloths_[f].step(aimed_[f], next, float3(air), 0, clock_, 0);
        std::swap(aimed_[f], next);
    }
    lay_ = false;
    held_ = to;
    keep_sides();
}

void Dressed::lay(std::size_t flap, const Cloth::Pose& pose, const Rigid& parent) {
    // As one who sits down throws his cape out behind him: each column straight out from its last point that is held, and from there it falls on what is behind him.
    // Left where it hung when he got on, it is inside the animal and is pushed out of it to whichever side is nearer: both halves on one flank.
    const auto& o = *outfit_;
    const std::size_t wide = (o.flaps[flap].columns.size() - 1) * kFine + 1, high = rest_[flap].size() / wide;
    const Vec3 behind = this->behind(parent);
    const Vec3 out = Vec3{0, -std::cos(o.laid * kDegree), 0} + unit(Vec3{behind.x, 0, behind.z}) * std::sin(o.laid * kDegree);
    const auto& reach = reach_[flap];
    const auto& rest = rest_[flap];
    auto& points = cloths_[flap].points();
    for (std::size_t x = 0; x < wide; ++x) {
        std::size_t hinge = 0;
        while (hinge + 2 < high && reach[(hinge + 1) * wide + x] < kHeld) ++hinge;
        const auto goal = [&](std::size_t y) { const auto& g = pose.at[y * wide + x]; return Vec3{g.x, g.y, g.z}; };
        float far = 0;
        for (std::size_t y = hinge + 1; y < high; ++y) {
            far += length(rest[y * wide + x] - rest[(y - 1) * wide + x]);
            Vec3 by = goal(hinge) + out * far - goal(y);
            if (const float much = length(by), most = reach[y * wide + x] * .9f; much > most) by = by * (most / much);   // not further than it may go
            const Vec3 at = goal(y) + by;
            auto& p = points[y * wide + x];
            p.x = at.x, p.y = at.y, p.z = at.z;
        }
    }
}

void Dressed::keep_sides() {
    // No cloth is in the way of another here, so a leg pushed the edge of one half across the other and they changed places. At each height the two edges that face
    // each other may lie over one another by a little, and no point of a half is further on the other's side than that. Both edges give way alike: the two may swing to one side together.
    const float may = outfit_->overlap;
    if (may < 0) return;
    for (const auto& s : slits_) {
        const Vec3 n = held_.parents[s.a].turn * s.across;
        auto &a = cloths_[s.a].points(), &b = cloths_[s.b].points();
        const std::size_t wide_a = (outfit_->flaps[s.a].columns.size() - 1) * kFine + 1, wide_b = (outfit_->flaps[s.b].columns.size() - 1) * kFine + 1, high = rest_[s.a].size() / wide_a;
        const auto along = [&](const auto& p) { return p.x * n.x + p.y * n.y + p.z * n.z; };
        const auto move = [&](auto& p, float by) { if (p.w > 0) p.x += n.x * by, p.y += n.y * by, p.z += n.z * by; };
        for (std::size_t y = 1; y < high; ++y) {
            auto &edge_a = a[y * wide_a + (s.a_last ? wide_a - 1 : 0)], &edge_b = b[y * wide_b + (s.b_last ? wide_b - 1 : 0)];
            if (const float crossed = along(edge_b) - along(edge_a) - may; crossed > 0) move(edge_a, crossed / 2), move(edge_b, -crossed / 2);
            const float divide = (along(edge_a) + along(edge_b)) / 2;
            for (std::size_t x = 0; x < wide_a; ++x) if (auto& p = a[y * wide_a + x]; along(p) < divide - may / 2) move(p, divide - may / 2 - along(p));
            for (std::size_t x = 0; x < wide_b; ++x) if (auto& p = b[y * wide_b + x]; along(p) > divide + may / 2) move(p, divide + may / 2 - along(p));
        }
    }
}

void Dressed::carry(const State& to) {
    for (std::size_t f = 0; f < cloths_.size(); ++f) {
        cloths_[f].carry(matrix(to.parents[f] * held_.parents[f].back()), aimed_[f]);
        aim(to, f, aimed_[f]);
    }
    last_ = held_ = to;
}

void Dressed::fall(const State& now, float seconds, const Vec3& wind) {
    if (fresh_) {
        last_ = held_ = now;
        for (std::size_t f = 0; f < cloths_.size(); ++f) aim(now, f, aimed_[f]), cloths_[f].reset(aimed_[f]);
        for (int i = 0; i < kSettle; ++i) step(now, wind);
        fresh_ = false, left_ = 0;
    } else if (!cloths_.empty()) {
        const Rigid jump = now.parents[0] * last_.parents[0].back();
        const Vec3 top = last_.parents[0] * rest_[0][0];
        if (length(jump * top - top) > std::max(.4f, 25 * seconds) || length(as_vector(jump.turn)) > 1.2f) carry(now);   // set down in another place: everything goes with it
    }
    const auto on_the_way = [&](float t) {
        State to = now;
        for (std::size_t i = 0; i < to.parents.size(); ++i) for (auto part : {&State::parents, &State::with}) (to.*part)[i] = {mix((last_.*part)[i].turn, (now.*part)[i].turn, t), mix((last_.*part)[i].at, (now.*part)[i].at, t)};
        for (std::size_t i = 0; i < to.rounds.size(); ++i) to.rounds[i] = {mix(last_.rounds[i].first, now.rounds[i].first, t), mix(last_.rounds[i].second, now.rounds[i].second, t)};
        return to;
    };
    left_ += seconds;
    int steps = static_cast<int>(left_ / kStep + 1e-3f);
    if (steps > kAtOnce) {   // a long halt: it is taken along for what there is no time to work out. The whole way in a few steps would fling it about
        steps = kAtOnce, left_ = kAtOnce * kStep;
        if (left_ < seconds) carry(on_the_way(1 - left_ / seconds)), seconds = left_;
    }
    for (int k = 0; k < steps; ++k) {
        left_ = std::max(0.f, left_ - kStep);
        step(on_the_way(seconds > 0 ? std::clamp(1 - left_ / seconds, 0.f, 1.f) : 1), wind);
    }
    last_ = now;
}

const Rigid* Dressed::place(const std::string& arm, const Joints& places, const Turned& turns) {
    const auto a = std::ranges::find(outfit_->arms, arm, &ArmourSet::Arm::arm);
    if (a == outfit_->arms.end()) return nullptr;
    bodily(places, turns);
    return &(place_ = worn_[a->bone] * a->at);
}

void Dressed::take(const std::vector<std::string>& arms) {
    for (std::size_t i = 0; i < taken_.size(); ++i) {
        const char taken = std::ranges::find(arms, outfit_->arms[i].arm) != arms.end();
        changed_ |= taken != taken_[i];
        taken_[i] = taken;
    }
}

void Dressed::lean(const std::string& arm, const std::array<float, 4>& by) {
    if (const auto a = std::ranges::find(outfit_->arms, arm, &ArmourSet::Arm::arm); a != outfit_->arms.end()) lean_[static_cast<std::size_t>(a - outfit_->arms.begin())] = by;
}

void Dressed::bodily(const Joints& places, const Turned& turns) {
    const auto& o = *outfit_;
    for (std::size_t i = 0; i < worn_.size(); ++i) if (const int b = of_body_[i]; b >= 0) worn_[i] = Rigid{turns[b], places[b]} * o.bones[i].from_rest;
    for (const auto& h : o.helpers) {
        const Rigid& parent = worn_[h.parent];
        const Quat turn = back(parent.turn) * worn_[h.of].turn;
        Vec3 v = as_vector(h.roll ? turn : between(h.along, unit(turn * h.along)));
        float* part[] = {&v.x, &v.y, &v.z};
        for (int k = 0; k < 3; ++k) *part[k] = std::clamp(*part[k] * h.share[k], h.least[k], h.most[k]);
        const Quat own = from_vector(v);
        worn_[h.bone] = parent * Rigid{own, h.at - own * h.at};
        for (std::size_t i = 0; i < lean_.size(); ++i) {
            if (o.arms[i].bone != h.bone || lean_[i] == std::array<float, 4>{}) continue;
            constexpr float kDegree = std::numbers::pi_v<float> / 180;
            const auto& [ahead, inward, round, forward] = lean_[i];
            const float side = h.at.x > 0 ? 1.f : -1.f;
            const Quat by = about({1, 0, 0}, ahead * kDegree) * about({0, 0, side}, inward * kDegree) * about({0, side, 0}, round * kDegree);
            worn_[h.bone] = worn_[h.bone] * Rigid{by, h.at + Vec3{0, 0, forward} - by * h.at};
        }
    }
}

void Dressed::sway(const Joints& places, const Turned& turns, const std::vector<Place>& mount, float seconds, const Vec3& wind, float floor) {
    const auto& o = *outfit_;
    const auto& net = *o.net.cloth;
    const Rigid& parent = worn_[o.net.parent];
    hung_.hip = parent.at, hung_.turn = parent.turn;
    hung_.pose.resize(net.points.size());
    for (std::size_t i = 0; i < net.points.size(); ++i) {
        Vec3 to;
        for (int k = 0; k < 4; ++k) if (const float s = o.net.shares[i][k]; s > 0) to = to + worn_[o.net.bones[i][k]] * net.points[i] * s;
        hung_.pose[i] = to;
    }
    hung_.rounds.clear();
    for (std::size_t i = 0; i < net.cones.size(); ++i) {
        const Rigid at{turns[cone_of_[i]], places[cone_of_[i]]};
        hung_.rounds.push_back({at * net.cones[i].from, at * net.cones[i].to, net.cones[i].radius, net.cones[i].radius_to});
    }
    const bool mounted = !mount.empty() && mount.size() == o.mount_rounds.size();
    for (std::size_t i = 0; mounted && i < o.mount_rounds.size(); ++i) {
        const Rigid at{mount[i].turn, mount[i].at};
        hung_.rounds.push_back({at * o.mount_rounds[i].from, at * o.mount_rounds[i].to, o.mount_rounds[i].radius, o.mount_rounds[i].radius});
    }
    if (mounted != over_mount_) garment_->jump(), over_mount_ = mounted;
    garment_->leash = mounted ? kInSaddle : 1;   // it lies as the legs go
    garment_->friction = mounted ? std::max(net.friction, kOnAnimal) : net.friction;
    garment_->fall(hung_, seconds, wind, floor);
    garment_->matrices(matrices_.data() + o.net.first);
}

void Dressed::pose(const Joints& places, const Turned& turns, const std::vector<Place>& mount, float seconds, const Vec3& wind, float floor) {
    const auto& o = *outfit_;
    bodily(places, turns);
    for (const auto& h : o.hangs) {
        const Rigid& parent = worn_[h.parent];
        Vec3 v = as_vector(between(parent.turn * Vec3{0, -1, 0}, {0, -1, 0})) * h.share;
        if (const float far = length(v); far > h.most) v = v * (h.most / far);
        const Quat own = from_vector(v);
        const Vec3 at = parent * h.at;
        worn_[h.bone] = Rigid{own, at - own * at} * parent;
    }
    if (!cloths_.empty()) {
        State now;
        for (const auto& f : o.flaps) now.parents.push_back(worn_[f.parent]), now.with.push_back(worn_[f.with < 0 ? f.parent : f.with]);
        for (std::size_t i = 0; i < o.rounds.size(); ++i) {
            const Rigid at = round_of_[i] >= 0 ? Rigid{turns[round_of_[i]], places[round_of_[i]]} : worn_[round_own_[i]] * o.bones[round_own_[i]].from_rest.back();
            now.rounds.emplace_back(at * o.rounds[i].from, at * o.rounds[i].to);
        }
        for (std::size_t i = 0; i < taken_.size(); ++i) if (taken_[i]) for (std::size_t r = 0; r < o.arms[i].rounds; ++r) now.rounds[o.arms[i].round + r] = {{0, -1e3f, 0}, {0, -1e3f, 0}};   // far away
        const bool mounted = !mount.empty() && mount.size() == o.mount_rounds.size();
        for (std::size_t i = 0; i < o.mount_rounds.size(); ++i) {
            const Rigid at = mounted ? Rigid{mount[i].turn, mount[i].at} : Rigid{{0, 0, 0, 1}, {0, -1e3f, 0}};   // nothing under it: far away
            now.rounds.emplace_back(at * o.mount_rounds[i].from, at * o.mount_rounds[i].to);
        }
        if ((mounted != mounted_ || changed_) && !fresh_) {   // it is there at once, and does not fly in from afar
            last_.rounds = held_.rounds = now.rounds;
            for (std::size_t f = 0; f < cloths_.size(); ++f) aim(held_, f, aimed_[f]);
        }
        mounted_ = mounted;
        changed_ = false;
        for (auto& c : cloths_) c.floor = floor, c.friction = seated_ ? std::max(o.friction, kOnAnimal) : o.friction;
        fall(now, seconds, wind);
        for (std::size_t f = 0; f < cloths_.size(); ++f) {
            const auto& flap = o.flaps[f];
            const auto& points = cloths_[f].points();
            const std::size_t wide = (flap.columns.size() - 1) * kFine + 1;
            const Rigid along = now.parents[f] * held_.parents[f].back();   // the last step is a little older than the body that is shown
            for (std::size_t c = 0; c < flap.columns.size(); ++c) for (std::size_t j = 0; j < flap.columns[c].bones.size(); ++j) {
                const std::size_t i = j * kFine * wide + c * kFine, below = i + kFine * wide, left = c ? i - kFine : i, right = c + 1 < flap.columns.size() ? i + kFine : i;
                const auto p = [&](std::size_t k) { return Vec3{points[k].x, points[k].y, points[k].z}; };
                const auto& r = rest_[f];
                const Quat turn = turned(r[below] - r[i], r[right] - r[left], p(below) - p(i), p(right) - p(left));
                worn_[flap.columns[c].bones[j]] = along * Rigid{turn, p(i) - turn * r[i]};
            }
        }
    }
    for (std::size_t i = 0; i < matrices_.size(); ++i) matrices_[i] = rows(worn_[o.drawn[i]]);
    if (garment_) sway(places, turns, mount, seconds, wind, floor);
    for (std::size_t i = 0; i < taken_.size(); ++i) if (taken_[i]) std::fill_n(matrices_.begin() + static_cast<std::ptrdiff_t>(o.arms[i].first), o.arms[i].count, Matrix34{});
}

}  // namespace catalog
