#include "figure.hpp"
#include "hang.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <unordered_map>

using namespace DirectX;

namespace catalog {
namespace {

constexpr float kTurnRate = 57.29578f;
Vec3 of(const XMFLOAT3& v) { return {v.x, v.y, v.z}; }
Quat of(const XMFLOAT4& q) { return unit(Quat{q.x, q.y, q.z, q.w}); }

}  // namespace

int FigureModel::clip(const std::string& name) const {
    for (std::size_t i = 0; i < model.clips.size(); ++i) if (model.clips[i].name == name) return static_cast<int>(i);
    return -1;
}
int FigureModel::node(const std::string& name) const {
    for (std::size_t i = 0; i < model.nodes.size(); ++i) if (model.nodes[i].name == name) return static_cast<int>(i);
    return -1;
}

FigureMesh::Part part_of(const Material& look) {
    FigureMesh::Part part;
    part.material = look.name;
    part.middle = look.middle;
    part.colour = look.base; part.normal = look.normal; part.orm = look.orm;
    const float tint[] = {look.color.x, look.color.y, look.color.z, look.color.w};
    std::copy(std::begin(tint), std::end(tint), part.tint);
    part.cutoff = look.cutoff; part.strands = look.hair || look.strand ? 1.f : 0.f;
    part.metal = look.metallic; part.rough = look.roughness;
    part.two_sided = look.two_sided || look.cutoff > 0;
    return part;
}

FigureMesh mesh_of(const Model& m, std::vector<FigureModel::Bone>& bones, const std::string& name) {
    // the bones of all skins in one row, and the vertices counted from there
    std::vector<unsigned> base(m.skins.size());
    for (std::size_t s = 0; s < m.skins.size(); ++s) {
        base[s] = static_cast<unsigned>(bones.size());
        for (std::size_t j = 0; j < m.skins[s].joints.size(); ++j) bones.push_back({m.skins[s].joints[j], m.skins[s].inverse_bind[j]});
    }
    FigureMesh mesh;
    const auto unworn = unworn_of(m);
    for (std::size_t k = 0; k < m.draws.size(); ++k) {
        const auto& d = m.draws[k];
        if (d.placed) continue;
        unsigned first = 0;
        if (d.skin >= 0) first = base[d.skin];
        else {
            first = static_cast<unsigned>(bones.size());
            bones.push_back({d.node, {}});
            XMStoreFloat4x4(&bones.back().inverse_bind, XMMatrixIdentity());
        }
        const auto& look = m.materials[d.material];
        auto part = part_of(look);
        if (d.object >= 0 && static_cast<std::size_t>(d.object) < m.objects.size()) part.choice = m.objects[d.object].choice, part.label = m.objects[d.object].label;
        part.by_default = k >= unworn.size() || !unworn[k];
        part.first = static_cast<unsigned>(mesh.indices.size());
        part.count = d.index_count;
        std::unordered_map<std::uint32_t, std::uint32_t> taken;
        for (std::uint32_t i = 0; i < d.index_count; ++i) {
            const auto from = d.base_vertex + m.indices[d.first_index + i];
            const auto [it, fresh] = taken.try_emplace(from, static_cast<std::uint32_t>(mesh.vertices.size()));
            mesh.indices.push_back(it->second);
            if (!fresh) continue;
            const auto& v = m.vertices[from];
            BodyMesh::Vertex to{{v.position.x, v.position.y, v.position.z}, {}, {v.uv.x, v.uv.y}, {}, {}};
            const float n[] = {v.normal.x, v.normal.y, v.normal.z};
            for (int k = 0; k < 3; ++k) to.normal[k] = static_cast<std::int16_t>(std::lround(std::clamp(n[k], -1.f, 1.f) * 32767));
            int left = 255, most = 0;
            for (int k = 0; k < 4; ++k) {
                const int weight = d.skin < 0 ? (k ? 0 : 255) : (v.weights[k] + 128) / 257;
                const unsigned bone = first + (d.skin < 0 ? 0 : v.joints[k]);
                if (weight && bone > 65535) throw std::runtime_error(name + " has more than 65536 bones");   // mounts_pack.py reads this number in the program
                to.bones[k] = static_cast<std::uint16_t>(weight ? bone : 0);
                to.weights[k] = static_cast<std::uint8_t>(weight);
                left -= weight;
                if (to.weights[k] > to.weights[most]) most = k;
            }
            to.weights[most] = static_cast<std::uint8_t>(to.weights[most] + left);
            mesh.vertices.push_back(to);
        }
        mesh.parts.push_back(part);
    }
    return mesh;
}

FigureFile load_figure(const std::filesystem::path& glb) {
    FigureFile out;
    out.model = std::make_shared<FigureModel>();
    auto& f = *out.model;
    f.name = glb.stem().string();
    f.model = load_glb(glb);
    auto& m = f.model;
    if (m.clips.empty()) throw std::runtime_error(f.name + " has no clips");

    out.mesh = mesh_of(m, f.bones, f.name);
    auto& mesh = out.mesh;
    f.rein = rein_of(f, mesh);
    f.hang = hang_of(f, mesh);
    mesh.images = std::move(m.images);
    m.images.clear(); m.vertices = {}; m.indices = {};

    auto file = glb;
    std::ifstream in(file.replace_extension(".json"), std::ios::binary);
    if (!in) throw std::runtime_error(f.name + ".json cannot be read");
    try {
        const auto told = nlohmann::json::parse(in).at("clips");
        for (const auto& c : m.clips) {
            FigureModel::Note n;
            n.seconds = c.duration;
            if (const auto it = told.find(c.name); it != told.end()) {
                n.loop = it->value("loop", false);
                n.seconds = std::max(it->value("seconds", c.duration), .01f);
                n.speed = it->value("speed", 0.f);
                n.turn_rate = it->value("turn_rate", 0.f) / kTurnRate;
                if (const auto way = it->find("travel"); way != it->end() && way->is_array()) n.travel = way->get<std::vector<float>>();
                if (const auto marks = it->find("marks"); marks != it->end() && marks->is_object())
                    for (const auto& [mark, at] : marks->items()) if (at.is_number()) n.marks[mark] = at.get<float>();
                n.all = it->dump();
            }
            f.notes.push_back(std::move(n));
        }
    } catch (const nlohmann::json::exception& e) { throw std::runtime_error(f.name + ".json: " + e.what()); }
    return out;
}

void Figure::turn_to(std::shared_ptr<const FigureModel> model) {
    const std::string was = model_ ? model_->model.clips[clip_].name : "";
    model_ = std::move(model);
    clip_ = std::max(0, model_->clip(was));
    mixed_ = -1;
    weight_ = 0;
    time_ = std::min(time_, seconds());
    off_.assign(model_->model.nodes.size(), {});
    read();
}

void Figure::sample(float at, std::vector<Pose>& out) const {
    pose_local(model_->model, clip_, at, out);
    if (mixed_ < 0 || weight_ <= 0) return;
    std::vector<Pose> other;
    pose_local(model_->model, mixed_, at / seconds() * model_->notes[mixed_].seconds, other);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const Vec3 t = catalog::mix(of(out[i].t), of(other[i].t), weight_);
        const Quat r = catalog::mix(of(out[i].r), of(other[i].r), weight_);
        out[i].t = {t.x, t.y, t.z};
        out[i].r = {r.x, r.y, r.z, r.w};
    }
}

void Figure::read() {
    sample(time_, source_);
    float earlier = time_ - 1 / kMotionRate;
    if (earlier < 0) earlier = model_->notes[clip_].loop ? earlier + seconds() : 0;
    sample(earlier, before_);
    stale_ = true;
}

template <class Change> void Figure::lead_on(Change&& change) {
    const auto old = std::move(source_), old_before = std::move(before_);
    change();
    read();
    if (!std::exchange(shown_, true)) return;
    for (std::size_t i = 0; i < off_.size(); ++i) {   // what was shown minus what comes, in place and in speed
        auto& o = off_[i];
        o.place = o.place + of(old[i].t) - of(source_[i].t);
        o.place_speed = o.place_speed + ((of(old[i].t) - of(old_before[i].t)) - (of(source_[i].t) - of(before_[i].t))) * kMotionRate;
        const Quat was = of(old[i].r), was_before = of(old_before[i].r), is = of(source_[i].r), is_before = of(before_[i].r);
        o.turn = near_side(unit(o.turn * was * back(is)));
        o.turn_speed = o.turn_speed + (as_vector(was * back(was_before)) - as_vector(is * back(is_before))) * kMotionRate;
    }
}

void Figure::play(int clip, float at, float blend) {
    lead_on([&] {
        clip_ = clip;
        mixed_ = -1;
        weight_ = 0;
        time_ = model_->notes[clip].loop ? std::fmod(std::max(at, 0.f), seconds()) : std::clamp(at, 0.f, seconds());
        from_ = to_ = time_;
        blend_ = std::max(blend, .001f);
    });
}

void Figure::mix(int clip, float weight) {
    weight = clip < 0 ? 0 : std::clamp(weight, 0.f, 1.f);
    if (clip != mixed_ && weight_ > 0) lead_on([&] { mixed_ = clip; weight_ = weight; });
    else { mixed_ = clip; weight_ = weight; }
}

Figure::Step Figure::step(float dt, float rate) {
    const auto& n = model_->notes[clip_];
    const float to = time_ + dt * rate, end = n.loop ? to : std::min(to, n.seconds);
    const auto way = [](const FigureModel::Note& of, float at) {   // metres since the start
        if (of.travel.size() < 2) return of.speed * at;
        const float round = of.travel.back() , whole = of.loop ? std::floor(at / of.seconds) : 0;
        const float k = std::clamp((at - whole * of.seconds) * 30, 0.f, of.travel.size() - 1.f);
        const auto i = std::min(static_cast<std::size_t>(k), of.travel.size() - 2);
        return whole * round + of.travel[i] + (of.travel[i + 1] - of.travel[i]) * (k - i);
    };
    Step s{way(n, end) - way(n, time_), n.turn_rate * (end - time_)};
    if (mixed_ >= 0 && weight_ > 0) {
        const auto& m = model_->notes[mixed_];
        const float k = m.seconds / n.seconds;
        s.way += (way(m, end * k) - way(m, time_ * k) - s.way) * weight_;
        s.turn += (m.turn_rate * (end - time_) * k - s.turn) * weight_;
    }
    from_ = !n.loop && time_ >= n.seconds ? n.seconds + 1 : time_;
    to_ = !n.loop && end >= n.seconds ? n.seconds + 1 : end;   // the end counts as gone over, once
    time_ = n.loop ? std::fmod(std::max(end, 0.f), n.seconds) : std::max(end, 0.f);
    for (auto& o : off_) {
        fade(o.place, o.place_speed, blend_, dt);
        Vec3 x = as_vector(o.turn);
        fade(x, o.turn_speed, blend_, dt);
        o.turn = from_vector(x);
    }
    read();
    return s;
}

bool Figure::passed(const std::string& mark) const {
    const auto& n = model_->notes[clip_];
    const auto it = n.marks.find(mark);
    if (it == n.marks.end()) return false;
    return (it->second >= from_ && it->second < to_) || (n.loop && to_ > n.seconds && it->second < to_ - n.seconds);
}

void Figure::place(const Vec3& at, const Quat& look) { at_ = at; look_ = look; placed_ = stale_ = true; }

void Figure::compose() {
    if (!std::exchange(stale_, false)) return;
    const auto& nodes = model_->model.nodes;
    world_.resize(nodes.size());
    turns_.resize(nodes.size());
    const XMMATRIX root = XMMatrixRotationQuaternion(XMVectorSet(look_.x, look_.y, look_.z, look_.w)) * XMMatrixTranslation(at_.x, at_.y, at_.z);
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const Vec3 t = of(source_[i].t) + off_[i].place;
        const Quat r = unit(off_[i].turn * of(source_[i].r));
        const int parent = nodes[i].parent;
        const XMMATRIX m = XMMatrixScalingFromVector(XMLoadFloat3(&source_[i].s)) * XMMatrixRotationQuaternion(XMVectorSet(r.x, r.y, r.z, r.w)) * XMMatrixTranslation(t.x, t.y, t.z);
        XMStoreFloat4x4(&world_[i], m * (parent >= 0 ? XMLoadFloat4x4(&world_[parent]) : root));
        turns_[i] = (parent >= 0 ? turns_[parent] : look_) * r;
    }
    matrices_.resize(model_->bones.size());
    for (std::size_t i = 0; i < matrices_.size(); ++i) pose_skin(i);
}

void Figure::pose_skin(std::size_t i) {
    const auto& b = model_->bones[i];
    XMFLOAT3X4 rows;
    XMStoreFloat3x4(&rows, XMLoadFloat4x4(&b.inverse_bind) * XMLoadFloat4x4(&world_[b.node]));
    static_assert(sizeof rows == sizeof(Matrix34));
    std::copy_n(&rows.m[0][0], 12, &matrices_[i].m[0][0]);
}

void Figure::lay(int node, const Vec3& place, const Quat& turn) {
    compose();
    XMStoreFloat4x4(&world_[node], XMMatrixRotationQuaternion(XMVectorSet(turn.x, turn.y, turn.z, turn.w)) * XMMatrixTranslation(place.x, place.y, place.z));
    turns_[node] = turn;
    for (std::size_t i = 0; i < matrices_.size(); ++i) if (model_->bones[i].node == node) pose_skin(i);
}

void Figure::bone(int node, Vec3& place, Quat& turn) {
    compose();
    place = {world_[node]._41, world_[node]._42, world_[node]._43};
    turn = turns_[node];
}

void Figure::bone_of(int clip, float at, int node, Vec3& place, Quat& turn) const {
    std::vector<Pose> local;
    const auto& n = model_->notes[clip];
    pose_local(model_->model, clip, n.loop ? std::fmod(std::max(at, 0.f), n.seconds) : std::clamp(at, 0.f, n.seconds), local);
    place = {};
    turn = {};
    for (int i = node; i >= 0; i = model_->model.nodes[i].parent) {   // from the bone up to the root; what is above it turns and moves it
        const Quat r = of(local[i].r);
        const Vec3 scaled{place.x * local[i].s.x, place.y * local[i].s.y, place.z * local[i].s.z};
        place = r * scaled + of(local[i].t);
        turn = r * turn;
    }
}

}  // namespace catalog
