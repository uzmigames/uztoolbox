#include "wardrobe.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>

using namespace DirectX;

namespace catalog {
namespace {

using Json = nlohmann::json;
constexpr float kDegree = XM_PI / 180, kStep = 1 / 60.f;
constexpr int kFine = 2, kAtOnce = 6, kSettle = 90;   // points of the cloth for each of a chain; steps in one picture at most; and until it hangs
constexpr float kFree = 1e3f;   // metres: nothing holds the cloth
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

Matrix34 rows(const Rigid& r) {
    const Vec3 x = r.turn * Vec3{1, 0, 0}, y = r.turn * Vec3{0, 1, 0}, z = r.turn * Vec3{0, 0, 1};
    return {{{x.x, y.x, z.x, r.at.x}, {x.y, y.y, z.y, r.at.y}, {x.z, y.z, z.z, r.at.z}}};
}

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
            ArmourSet::Flap flap{bone(s.at("parent"))};
            for (const auto& c : s.at("columns")) {
                ArmourSet::Column column;
                for (const auto& b : c.at("bones")) column.bones.push_back(bone(b));
                for (const auto& p : c.at("points")) column.points.push_back(vec(p));
                if (column.bones.empty() || column.points.size() != column.bones.size() + 1) throw std::runtime_error("a chain has one point more than bones");
                if (!flap.columns.empty() && flap.columns[0].points.size() != column.points.size()) throw std::runtime_error("the chains of a sheet are of one length");
                flap.columns.push_back(std::move(column));
            }
            if (flap.columns.size() < 2) throw std::runtime_error("a sheet has two chains or more");
            o.flaps.push_back(std::move(flap));
        }
        for (auto [key, to] : {std::pair{"capsules", &o.rounds}, std::pair{"mount_capsules", &o.mount_rounds}})
            for (const auto& c : list(key)) to->push_back({c.at("bone"), vec(c.at("from")), vec(c.at("to")), c.at("radius")});
        for (const auto& c : list("carried")) {   // what is worn over the cloth: it lies on it, and the part under it stays where it is held
            o.carries = true;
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
        }
        o.skin_of = told.value("skin_of", 0u);
        for (const auto& s : list("skin")) o.skin.emplace_back(s.at(0).get<unsigned>(), s.at(1).get<unsigned>());

        auto m = load_glb(glb);
        std::vector<FigureModel::Bone> drawn;
        o.mesh = mesh_of(m, drawn, name);
        o.mesh.images = std::move(m.images);
        for (const auto& b : drawn) o.drawn.push_back(bone(m.nodes[b.node].name));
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
    for (const auto& r : o.rounds) if (round_of_.push_back(of(r.bone)), round_of_.back() < 0) throw std::runtime_error("outfits: the body has no bone " + r.bone);
    worn_.resize(o.bones.size());
    matrices_.resize(o.drawn.size());
    for (const auto& flap : o.flaps) {
        const std::size_t wide = (flap.columns.size() - 1) * kFine + 1, high = (flap.columns[0].points.size() - 1) * kFine + 1;
        const auto at = [&](std::size_t x, std::size_t y) {
            const auto along = [&](std::size_t c) { const auto& p = flap.columns[c].points; const std::size_t r = std::min(y / kFine, p.size() - 2); return mix(p[r], p[r + 1], static_cast<float>(y - r * kFine) / kFine); };
            const std::size_t c = std::min(x / kFine, flap.columns.size() - 2);
            return mix(along(c), along(c + 1), static_cast<float>(x - c * kFine) / kFine);
        };
        const auto free = [&](std::size_t x, std::size_t y) {
            const auto along = [&](std::size_t c) { const auto& p = flap.columns[c].free; if (p.empty()) return kFree; const std::size_t r = std::min(y / kFine, p.size() - 2); return std::lerp(p[r], p[r + 1], static_cast<float>(y - r * kFine) / kFine); };
            const std::size_t c = std::min(x / kFine, flap.columns.size() - 2);
            return std::lerp(along(c), along(c + 1), static_cast<float>(x - c * kFine) / kFine);
        };
        Sheet s;
        std::vector<Vec3> rest;
        for (std::size_t y = 0; y < high; ++y) for (std::size_t x = 0; x < wide; ++x) {
            rest.push_back(at(x, y));
            s.points.push_back(float3(rest.back()));
            s.max_distance.push_back(y ? free(x, y) : 0);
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
        rest_.push_back(std::move(rest));
    }
    aimed_.resize(cloths_.size());
}

void Dressed::aim(const State& state, std::size_t flap, Cloth::Pose& pose) const {
    pose.at.clear(), pose.from.clear(), pose.to.clear();
    for (const auto& p : rest_[flap]) pose.at.push_back(mass_of(state.parents[flap] * p));
    for (const auto& [from, to] : state.rounds) pose.from.push_back(float3(from)), pose.to.push_back(float3(to));
    cloths_[flap].posed(pose);
}

void Dressed::step(const State& to, const Vec3& wind) {
    clock_ += kStep;
    Vec3 air = wind;
    if (seated_) {
        const Vec3 way = to.parents[0].at + held_.parents[0].at * -1.f;
        speed_ += (std::hypot(way.x, way.z) / kStep - speed_) * .15f;
        if (speed_ > kRides) rides_ = true;
        else if (rides_ && speed_ < kHalts) rides_ = false, thrown_ = 1;   // the halt swings it down between his back and the saddle
    }
    if (thrown_ > 0) {
        const Vec3 behind = to.parents[0].turn * Vec3{0, 0, -1};
        const float much = std::min(1.f, thrown_ * 3);
        air = air + Vec3{behind.x, 0, behind.z} * (kThrownBack * much) + Vec3{0, outfit_->carries ? 0 : kThrownUp * much, 0};   // what lies on the cape keeps it down
        thrown_ -= kStep / kThrown;
    }
    Cloth::Pose next;
    for (std::size_t f = 0; f < cloths_.size(); ++f) {
        const Rigid by = to.parents[f] * held_.parents[f].back();
        auto& points = cloths_[f].points();
        for (std::size_t i = 0; i < cloths_[f].count(); ++i) {
            auto& p = points[i];
            if (p.w <= 0) continue;
            const Vec3 at{p.x, p.y, p.z}, moved = mix(at, by * at, seated_ ? 0 : outfit_->along);   // on an animal it flies as the air takes it
            p.x = moved.x, p.y = moved.y, p.z = moved.z;
        }
        aim(to, f, next);
        cloths_[f].step(aimed_[f], next, float3(air), 0, clock_, 0);
        std::swap(aimed_[f], next);
    }
    held_ = to;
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
        for (std::size_t i = 0; i < to.parents.size(); ++i) to.parents[i] = {mix(last_.parents[i].turn, now.parents[i].turn, t), mix(last_.parents[i].at, now.parents[i].at, t)};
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

void Dressed::pose(const Joints& places, const Turned& turns, const std::vector<Place>& mount, float seconds, const Vec3& wind, float floor) {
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
    }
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
        for (const auto& f : o.flaps) now.parents.push_back(worn_[f.parent]);
        for (std::size_t i = 0; i < o.rounds.size(); ++i) {
            const Rigid at{turns[round_of_[i]], places[round_of_[i]]};
            now.rounds.emplace_back(at * o.rounds[i].from, at * o.rounds[i].to);
        }
        const bool mounted = !mount.empty() && mount.size() == o.mount_rounds.size();
        for (std::size_t i = 0; i < o.mount_rounds.size(); ++i) {
            const Rigid at = mounted ? Rigid{mount[i].turn, mount[i].at} : Rigid{{0, 0, 0, 1}, {0, -1e3f, 0}};   // nothing under it: far away
            now.rounds.emplace_back(at * o.mount_rounds[i].from, at * o.mount_rounds[i].to);
        }
        if (mounted != mounted_ && !fresh_) {   // it is there at once, and does not fly in from afar
            last_.rounds = held_.rounds = now.rounds;
            for (std::size_t f = 0; f < cloths_.size(); ++f) aim(held_, f, aimed_[f]);
        }
        mounted_ = mounted;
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
}

}  // namespace catalog
