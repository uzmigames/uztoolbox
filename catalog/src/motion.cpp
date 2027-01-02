#include "motion.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <xmmintrin.h>

namespace catalog {
namespace {

using Json = nlohmann::json;
constexpr int kTail = 20;   // the last frames of a span are played, not looked for: too little comes after them

std::vector<char> bytes_of(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error("cannot read " + file.filename().string() + " (python Races/Animations/Project/clips.py and pack_body.py make it)");
    std::vector<char> out(static_cast<std::size_t>(in.tellg()));
    in.seekg(0);
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    return out;
}

template <class T> T number(const std::vector<char>& from, std::size_t at) {
    if (at + sizeof(T) > from.size()) throw std::runtime_error("a file of the animations ends too early");
    T out;
    std::memcpy(&out, from.data() + at, sizeof out);
    return out;
}

template <class T> std::size_t take_all(const std::vector<char>& from, std::size_t at, std::vector<T>& out, std::size_t count) {
    if (count > (from.size() - std::min(at, from.size())) / sizeof(T)) throw std::runtime_error("a file of the animations ends too early");
    out.resize(count);
    std::memcpy(out.data(), from.data() + at, count * sizeof(T));
    return at + count * sizeof(T);
}

Vec3 vec(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
Quat quat(const Json& j) { return unit(Quat{j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>()}); }

void read_body(const std::filesystem::path& file, Skeleton& s, BodyMesh& mesh) {
    const auto b = bytes_of(file);
    if (b.size() < 32 || std::memcmp(b.data(), "UZBD", 4) || number<std::uint32_t>(b, 4) != 2) throw std::runtime_error("body.bin is not a body of version 2");
    const auto text = number<std::uint32_t>(b, 8), points = number<std::uint32_t>(b, 12), corners = number<std::uint32_t>(b, 16);
    if (text > b.size() - 32) throw std::runtime_error("body.bin ends too early");
    const auto j = Json::parse(b.begin() + 32, b.begin() + 32 + text);
    s.names = j.at("bones").get<std::vector<std::string>>();
    s.parent = j.at("parent").get<std::vector<int>>();
    const int n = static_cast<int>(s.names.size());
    s.moving_at.assign(n, -1);
    for (int i = 0; i < n; ++i) {
        s.place.push_back(vec(j.at("place")[i]));
        s.turn.push_back(quat(j.at("turn")[i]));
        const int p = s.parent.at(i);
        if (p >= i) throw std::runtime_error("body.bin: a bone comes before its parent");
        s.rest_place.push_back(p < 0 ? s.place[i] : s.rest_place[p] + s.rest_turn[p] * s.place[i]);
        s.rest_turn.push_back(p < 0 ? s.turn[i] : s.rest_turn[p] * s.turn[i]);
    }
    const auto moving = j.at("animated").get<std::vector<int>>();
    if (moving.size() != kMoving) throw std::runtime_error("body.bin: another set of bones with keys");
    for (int k = 0; k < kMoving; ++k) { s.moving[k] = moving[k]; s.moving_at.at(moving[k]) = k; }
    for (const auto& t : j.at("twist")) {
        const int limb = t.at("limb"), end = t.at("end");
        s.twist.push_back({t.at("bone"), limb, end, t.at("share"), unit(s.place.at(end)), s.names.at(limb).starts_with("lowerarm") || s.names.at(limb).starts_with("calf")});
    }
    for (const auto& f : j.at("follow")) s.follow.emplace_back(f[0].get<int>(), f[1].get<int>());
    for (const auto& f : j.at("fingers")) {
        s.fingers.push_back({f.at("bone"), f.at("hand"), quat(f.at("hangs")), quat(f.at("closed"))});
        if (const auto& one = s.fingers.back(); one.bone < 1 || one.bone >= n || one.hand < 0 || one.hand > 1) throw std::runtime_error("body.bin: a finger without its bone");
    }
    s.hip = j.value("hip", 1.f);
    if (!(s.hip > .3f && s.hip < 3)) throw std::runtime_error("legs of no size");
    mesh.maps = j.at("maps").get<std::map<std::string, std::string>>();
    struct Packed { float place[3]; std::int16_t normal[4]; float uv[2]; std::uint8_t bones[4], weights[4]; };   // as the file has it: fewer than 256 bones
    static_assert(sizeof(Packed) == 36);
    std::vector<Packed> packed;
    take_all(b, take_all(b, 32 + text, packed, points), mesh.indices, corners);
    mesh.vertices.reserve(packed.size());
    for (const auto& from : packed) {
        auto& to = mesh.vertices.emplace_back();
        std::copy(std::begin(from.place), std::end(from.place), to.place);
        std::copy(std::begin(from.normal), std::end(from.normal), to.normal);
        std::copy(std::begin(from.uv), std::end(from.uv), to.uv);
        std::copy(std::begin(from.bones), std::end(from.bones), to.bones);
        std::copy(std::begin(from.weights), std::end(from.weights), to.weights);
    }
    for (const auto i : mesh.indices) if (i >= points) throw std::runtime_error("body.bin: a triangle without its vertex");
    for (const auto& v : mesh.vertices) for (const auto bone : v.bones) if (bone >= n) throw std::runtime_error("body.bin: a vertex without its bone");
}

}  // namespace

void read_moves(const std::filesystem::path& file, Moves& m) {
    const auto name = file.filename().string();
    const auto wrong = [&](const std::string& why) { return std::runtime_error(name + ' ' + why); };
    const auto b = bytes_of(file);
    if (b.size() < 16 || std::memcmp(b.data(), "UZMV", 4) || number<std::uint32_t>(b, 4) != 2) throw wrong("is not a set of animations of version 2");
    const auto text = number<std::uint32_t>(b, 8), frames = number<std::uint32_t>(b, 12);
    if (text > b.size() - 16) throw wrong("ends too early");
    const int before = m.frames;
    std::vector<Moves::Head> heads;
    std::vector<Moves::Turns> turns;
    if ((b.size() - 16 - text) / (sizeof(Moves::Head) + sizeof(Moves::Turns)) < frames) throw wrong("ends too early");
    take_all(b, take_all(b, 16 + text, heads, frames), turns, frames);
    m.head_.insert(m.head_.end(), heads.begin(), heads.end());
    m.turns_.insert(m.turns_.end(), turns.begin(), turns.end());
    m.frames += static_cast<int>(frames);
    const auto words = [](const Json& at) { return at.is_string() ? std::vector<std::string>{at.get<std::string>()} : at.get<std::vector<std::string>>(); };
    const auto inside = [&](int first, int count) { if (first < before || count < 2 || first > m.frames - count) throw wrong("has a clip without its frames"); };
    try {
        const auto j = Json::parse(b.begin() + 16, b.begin() + 16 + text);
        for (const auto& c : j.at("clips")) {
            ClipInfo i;
            i.id = c.at("id"); i.title = c.at("title"); i.take = c.at("take"); i.source = c.at("source"); i.path = words(c.at("path"));
            i.loop = c.at("loop"); i.first = before + c.at("first").get<int>(); i.frames = c.at("frames");
            i.speed = c.at("speed"); i.way = c.at("way"); i.turn = c.at("turn"); i.slip = c.at("slip_cm_s");
            inside(i.first, i.frames);
            if (i.id.empty() || i.path.empty()) throw wrong("has a clip without a name or a category");
            if (m.clip(i.id)) throw wrong("has a second clip called " + i.id);
            if (i.path.size() == 1) i.path.push_back(i.path[0]);
            if (const auto marks = c.find("marks"); marks != c.end()) for (const auto& [mark, at] : marks->items()) if (at.is_number()) i.marks.emplace_back(mark, at.get<float>());
            if (const auto arms = c.find("arms"); arms != c.end()) for (const auto& a : *arms) {
                HandOver h;
                const auto piece = a.at("piece").get<std::string>(), to = a.at("to").get<std::string>();
                if (piece != "weapon" && piece != "offhand") throw std::runtime_error(i.id + " hands over \"" + piece + "\", which is neither weapon nor offhand");
                if (to != "hand" && to != "worn" && to != "free") throw std::runtime_error(i.id + " hands a piece over to \"" + to + "\", which is neither hand nor worn nor free");
                h.piece = piece == "offhand";
                h.to = to == "hand" ? HandOver::To::Hand : to == "worn" ? HandOver::To::Worn : HandOver::To::Free;
                h.at = a.at("at");
                h.lead = a.value("lead", h.to == HandOver::To::Free ? 0.f : h.lead), h.reach = a.value("reach", h.reach);
                if (const auto track = a.find("track"); track != a.end()) for (const auto& k : *track) h.track.emplace_back(Vec3{k.at(0), k.at(1), k.at(2)}, unit(Quat{k.at(3), k.at(4), k.at(5), k.at(6)}));
                h.rail = h.track.empty() ? a.value("rail", h.rail) : static_cast<float>(h.track.size() - 1) / kMotionRate;
                if (h.to == HandOver::To::Free && h.track.empty()) throw std::runtime_error(i.id + " lets a piece go without saying where it goes");
                if (const auto lean = a.find("lean"); lean != a.end()) for (std::size_t k = 0; k < 4 && k < lean->size(); ++k) h.home[k] = h.leave[k] = lean->at(k);
                if (const auto leave = a.find("leave"); leave != a.end()) for (std::size_t k = 0; k < 4 && k < leave->size(); ++k) h.leave[k] = leave->at(k);
                i.arms.push_back(std::move(h));
            }
            std::ranges::stable_sort(i.arms, {}, &HandOver::at);
            if (const auto w = c.find("weapons"); w != c.end()) i.weapons = words(*w);
            i.all = c.dump();
            m.clips.push_back(std::move(i));
        }
        for (const auto& s : j.value("matching", Json::array())) {
            m.spans.push_back({s.at("group"), s.at("take"), before + s.at("first").get<int>(), s.at("frames")});
            inside(m.spans.back().first, m.spans.back().frames);
        }
        if (const auto credit = j.find("credit"); credit != j.end() && credit->is_string()) { for (const auto& c : j.at("clips")) m.credit.emplace(c.at("source").get<std::string>(), credit->get<std::string>()); }
        else m.credit.merge(j.value("credit", std::map<std::string, std::string>{}));
    } catch (const Json::exception& e) { throw wrong(std::string("cannot be read: ") + e.what()); }
}

namespace {
struct Leg { int thigh, calf, foot, ball; };
constexpr float kReach = .9995f, kSoft = .012f;   // of the length of a leg: as far as it goes, and where it begins to brake

constexpr float kHeelBack = .06f, kToeFront = .08f;   // metres, from the ankle and from the ball: the names and the measures of the feet of a control rig in UzEngine

Leg leg_of(const Skeleton& s, int side) {
    const std::string end = side ? "_r" : "_l";
    return {s.bone("thigh" + end), s.bone("calf" + end), s.bone("foot" + end), s.bone("ball" + end)};
}

Trait trait_of(int feature) { return feature < 6 ? Trait::Way : feature < 12 ? Trait::Look : feature < 18 ? Trait::FootPlace : feature < 24 ? Trait::FootSpeed : Trait::HipSpeed; }

}  // namespace

int Skeleton::bone(const std::string& name) const {
    for (std::size_t i = 0; i < names.size(); ++i) if (names[i] == name) return static_cast<int>(i);
    throw std::runtime_error("no bone called " + name);
}

// Other data may lie beside the clips (the irons of the horse): only a file that says it is a set of animations is read as one.
static bool holds_moves(const std::filesystem::path& file) {
    char mark[4]{};
    std::ifstream in(file, std::ios::binary);
    return in.read(mark, 4) && !std::memcmp(mark, "UZMV", 4);
}

std::vector<std::filesystem::path> move_files(const std::filesystem::path& folder) {
    const auto main = folder / "Pack/moves.bin";
    std::vector<std::filesystem::path> out;
    std::error_code none;
    for (std::filesystem::directory_iterator it(folder, none), end; !none && it != end; it.increment(none)) {
        std::error_code inner;
        if (!it->is_directory(inner) || it->path().filename() == "Project" || it->path().filename() == "Temp" || it->path().filename() == "Sources") continue;
        for (std::filesystem::directory_iterator file(it->path(), inner), last; !inner && file != last; file.increment(inner))
            if (file->path().extension() == ".bin" && file->path().filename() != "body.bin" && file->path() != main && holds_moves(file->path())) out.push_back(file->path());
    }
    std::sort(out.begin(), out.end());
    out.insert(out.begin(), main);
    return out;
}

Library3 load_moves(const std::filesystem::path& folder, const std::string& body) {
    Library3 out;
    try { read_body(folder / "Pack" / body, out.skeleton, out.body); }
    catch (const Json::exception& e) { throw std::runtime_error(std::string("body.bin cannot be read: ") + e.what()); }
    for (const char* kind : {"colour", "normal", "orm"}) if (!out.body.maps.contains(kind)) throw std::runtime_error(std::string("body.bin names no map ") + kind);
    for (const auto& file : move_files(folder)) read_moves(file, out.moves);
    if (out.moves.clips.empty()) throw std::runtime_error("moves.bin has no clip");
    out.moves.prepare(out.skeleton);
    return out;
}

// ---- what is stored

BodyPose Moves::pose(int frame) const {
    BodyPose p;
    p.hip = {head_[frame].hip[0], head_[frame].hip[1], head_[frame].hip[2]};
    for (int k = 0; k < kMoving; ++k) {
        const auto* q = turns_[frame].q[k];
        p.turn[k] = unit(Quat{q[0] / 32767.f, q[1] / 32767.f, q[2] / 32767.f, q[3] / 32767.f});
    }
    p.curl = {head_[frame].curl[0], head_[frame].curl[1]};
    return p;
}

namespace {
BodyPose blended(const BodyPose& a, const BodyPose& b, float t) {
    BodyPose out;
    out.hip = mix(a.hip, b.hip, t);
    for (int k = 0; k < kMoving; ++k) out.turn[k] = mix(a.turn[k], b.turn[k], t);
    for (int k = 0; k < 2; ++k) out.curl[k] = a.curl[k] + (b.curl[k] - a.curl[k]) * t;
    return out;
}
}  // namespace

BodyPose Moves::pose(const ClipInfo& clip, float at) const {
    if (clip.loop) at = at - std::floor(at / clip.frames) * clip.frames;
    else at = std::clamp(at, 0.f, clip.frames - 1.f);
    const int i = std::min(static_cast<int>(at), clip.frames - 1), j = i + 1 < clip.frames ? i + 1 : clip.loop ? 0 : i;
    return blended(pose(clip.first + i), pose(clip.first + j), at - i);
}

Root Moves::way(const ClipInfo& clip, float at) const {
    const auto within = [&](int i) {   // of a loop: the frame after its last one is a step further
        if (i < clip.frames) return root(clip.first + i);
        const auto a = root(clip.first), b = root(clip.first + 1), end = root(clip.first + clip.frames - 1);
        return Root{end.x + b.x - a.x, end.z + b.z - a.z, end.look};
    };
    float rounds = 0;
    if (clip.loop) { rounds = std::floor(at / clip.frames); at -= rounds * clip.frames; }
    else at = std::clamp(at, 0.f, clip.frames - 1.f);
    const int i = std::min(static_cast<int>(at), clip.frames - 1);
    const Root a = within(i), b = clip.loop || i + 1 < clip.frames ? within(i + 1) : a, whole = clip.loop ? within(clip.frames) : Root{};
    const float t = at - i;
    return {a.x + (b.x - a.x) * t + whole.x * rounds, a.z + (b.z - a.z) * t + whole.z * rounds, a.look + (b.look - a.look) * t};
}

const ClipInfo* Moves::clip(const std::string& id) const {
    for (const auto& c : clips) if (c.id == id) return &c;
    return nullptr;
}

int Moves::span_of(int frame) const {
    for (std::size_t i = 0; i < spans.size(); ++i) if (frame >= spans[i].first && frame < spans[i].first + spans[i].frames) return static_cast<int>(i);
    return -1;
}

// ---- looking for the next pose

void Moves::prepare(const Skeleton& s) {
    features_.assign(static_cast<std::size_t>(frames) * kFeatures, 0.f);
    std::array<double, kFeatures> sum{}, squares{};
    std::size_t count = 0;
    std::vector<Vec3> ball[2], hip;
    std::vector<Span> all = spans;   // the clips too: from one that was played the search goes on
    for (const auto& c : clips) all.push_back({"", c.id, c.first, c.frames});
    for (std::size_t which = 0; which < all.size(); ++which) {
        const auto& span = all[which];
        for (auto& b : ball) b.resize(span.frames);
        hip.resize(span.frames);
        for (int f = 0; f < span.frames; ++f) {   // seen from the root, then in the world
            const BodyPose p = pose(span.first + f);
            const Root r = root(span.first + f);
            const Quat look = looking(r.look);
            for (int k = 0; k < 2; ++k) {
                const auto leg = leg_of(s, k);
                Vec3 at = p.hip * s.hip;
                Quat turn = p.turn[0];
                for (const int bone : {leg.thigh, leg.calf, leg.foot, leg.ball}) { at += turn * s.place[bone]; turn = turn * p.turn[s.moving_at[bone]]; }
                ball[k][f] = look * at + Vec3{r.x, 0, r.z};
            }
            hip[f] = look * p.hip * s.hip + Vec3{r.x, 0, r.z};
        }
        const auto root_at = [&](int f) {   // after the end he goes on as he went
            const int last = span.frames - 1;
            if (f <= last) return root(span.first + f);
            const Root end = root(span.first + last), before = root(span.first + last - 1);
            const Vec3 step = back(looking(before.look)) * Vec3{end.x - before.x, 0, end.z - before.z};
            Root r = end;
            for (int i = last; i < f; ++i) r = moved(r, {step.x, step.z, wrapped(end.look - before.look)});
            return r;
        };
        for (int f = 0; f < span.frames; ++f) {
            float* out = &features_[static_cast<std::size_t>(span.first + f) * kFeatures];
            const Root r = root(span.first + f);
            const Quat home = back(looking(r.look));
            for (int k = 0; k < 3; ++k) {
                const Root then = root_at(f + kAhead[k]);
                const Vec3 to = home * Vec3{then.x - r.x, 0, then.z - r.z}, look = ahead(then.look - r.look);
                out[k * 2] = to.x; out[k * 2 + 1] = to.z;
                out[6 + k * 2] = look.x; out[7 + k * 2] = look.z;
            }
            const int a = std::max(0, f - 1), b = std::min(span.frames - 1, f + 1);
            const auto speed = [&](const std::vector<Vec3>& p) { return home * ((p[b] - p[a]) * (kMotionRate / (b - a))); };
            for (int k = 0; k < 2; ++k) {
                const Vec3 at = home * (ball[k][f] - Vec3{r.x, 0, r.z}), v = speed(ball[k]);
                std::memcpy(out + 12 + k * 3, &at, sizeof at);
                std::memcpy(out + 18 + k * 3, &v, sizeof v);
            }
            const Vec3 v = speed(hip);
            std::memcpy(out + 24, &v, sizeof v);
            if (which >= spans.size()) continue;
            for (int i = 0; i < kFeatures; ++i) { sum[i] += out[i]; squares[i] += double(out[i]) * out[i]; }
            ++count;
        }
    }
    if (!count) return;
    std::array<double, kTraits> wide{};
    std::array<int, kTraits> of{};
    for (int i = 0; i < kFeatures - 1; ++i) {
        middle_[i] = static_cast<float>(sum[i] / count);
        const auto t = static_cast<int>(trait_of(i));
        wide[t] += std::sqrt(std::max(0., squares[i] / count - sum[i] / count * sum[i] / count));
        ++of[t];
    }
    for (int i = 0; i < kFeatures - 1; ++i) spread_[i] = static_cast<float>(std::max(1e-3, wide[static_cast<int>(trait_of(i))] / of[static_cast<int>(trait_of(i))]));
    spread_[kFeatures - 1] = 1;
    for (int f = 0; f < frames; ++f)
        for (int i = 0; i < kFeatures; ++i) { auto& x = features_[static_cast<std::size_t>(f) * kFeatures + i]; x = (x - middle_[i]) / spread_[i]; }
}

void Moves::traits(int frame, std::array<float, kFeatures>& out) const { std::memcpy(out.data(), &features_[static_cast<std::size_t>(frame) * kFeatures], sizeof out); }
void Moves::scale(std::array<float, kFeatures>& x) const { for (int i = 0; i < kFeatures; ++i) x[i] = (x[i] - middle_[i]) / spread_[i]; }

Moves::Found Moves::search(const Wanted& wanted, int current, float stay) const {
    alignas(16) float want[kFeatures], weight[kFeatures];
    for (int i = 0; i < kFeatures; ++i) {
        want[i] = wanted.features[i];
        const float w = i == kFeatures - 1 ? 0 : wanted.weight[static_cast<int>(trait_of(i))];
        weight[i] = w * w;
    }
    const auto cost_of = [&](int frame, float best) {
        const float* x = &features_[static_cast<std::size_t>(frame) * kFeatures];
        __m128 sum = _mm_setzero_ps();
        float cost = 0;
        for (int i = 0; i < kFeatures; i += 4) {
            const __m128 d = _mm_sub_ps(_mm_loadu_ps(x + i), _mm_load_ps(want + i));
            sum = _mm_add_ps(sum, _mm_mul_ps(_mm_mul_ps(d, d), _mm_load_ps(weight + i)));
            if (i == 8 || i + 4 == kFeatures) {   // most frames go somewhere else: seen after the way and the look
                alignas(16) float four[4];
                _mm_store_ps(four, sum);
                cost = four[0] + four[1] + four[2] + four[3];
                if (cost >= best) return cost;
            }
        }
        return cost;
    };
    Found best;
    for (std::size_t i = 0; i < spans.size(); ++i) {   // the one that plays first: what is better has to beat it
        const auto& s = spans[i];
        if (current < s.first || current >= s.first + s.frames - kTail) continue;
        const auto group = wanted.group.find(s.group);
        if (group != wanted.group.end()) best = {current, static_cast<int>(i), cost_of(current, 1e9f) + group->second - stay};
        break;
    }
    for (std::size_t i = 0; i < spans.size(); ++i) {
        const auto& s = spans[i];
        const auto group = wanted.group.find(s.group);
        if (group == wanted.group.end()) continue;
        for (int f = s.first; f < s.first + s.frames - kTail; ++f) {
            if (std::abs(f - current) < 8) continue;
            const float cost = cost_of(f, best.cost - group->second) + group->second;
            if (cost < best.cost) best = {f, static_cast<int>(i), cost};
        }
    }
    return best;
}

// ---- the body in the world

namespace {
constexpr float kHalf = 3.14159265f;

float heading(const Quat& q) {   // how far it turns about the upright, -half to half a round
    const float a = 2 * std::atan2(q.y, q.w);
    return a > kHalf ? a - 2 * kHalf : a < -kHalf ? a + 2 * kHalf : a;
}

// How far a chest goes round over its own hips when it is asked for `a`: as asked up to 29 degrees, 48 at the most, and back to nothing at half a round, so that a blow that spins does not jump from side to side.
float waist(float a) {
    constexpr float free = .5f, rest = kHalf - free;
    const float x = std::abs(a), t = (x - free) / rest;
    if (t <= 0) return a;
    const float t2 = t * t, t3 = t2 * t;
    return std::copysign(free * (2 * t3 - 3 * t2 + 1) + rest * (t3 - 2 * t2 + t) - (t3 - t2), a);
}
}  // namespace

void lay_over(const Skeleton& s, int from, const BodyPose& over, float weight, BodyPose& pose) {
    const std::size_t n = s.names.size();
    std::vector<char> below(n, 0);
    const auto borne = [&](const BodyPose& p) {   // the turn of what the first bone hangs on, seen from the root
        Quat all{0, 0, 0, 1};
        for (int b = s.parent[from]; b > 0; b = s.parent[b]) all = (s.moving_at[b] >= 0 ? p.turn[s.moving_at[b]] : s.turn[b]) * all;
        return all;
    };
    const bool of_hips = s.parent[from] >= 0 && s.moving_at[s.parent[from]] == 0;
    std::array<int, 5> spine{-1, -1, -1, -1, -1};   // over the hips the weight rises along these, as seen from the root: the whole spine shares the turn, two or three bones alone tear the waist
    int steps = 0;
    if (of_hips) for (int b = from; b >= 0 && steps < static_cast<int>(spine.size());) {
        spine[steps++] = b;
        int next = -1;
        for (std::size_t i = static_cast<std::size_t>(b) + 1; i < n && next < 0; ++i)
            if (s.parent[i] == b && s.moving_at[i] >= 0 && s.names[i].starts_with("spine")) next = static_cast<int>(i);
        b = next;
    }
    std::array<Quat, 5> bent;
    if (steps) {
        Quat under = borne(pose), upon = borne(over), now = under;
        // The hips of the legs may look elsewhere than the hips that the trunk was made on. What the waist cannot turn, the whole trunk goes without.
        const auto rise = [&](const BodyPose& p, Quat q) { for (int i = 0; i < steps; ++i) q = q * p.turn[s.moving_at[spine[i]]]; return q; };
        const auto turned = [&](const Quat& q, int bone) { return q * back(s.rest_turn[bone]); };   // out of the rest pose
        const int chest = spine[steps - 1], hips = s.parent[from];
        const float asked = heading(turned(rise(over, upon), chest) * back(turned(under, hips))), apart = std::min(1.f, std::abs(heading(upon * back(under))) / .35f);
        const float much = apart * apart * (3 - 2 * apart);
        const Quat eased = looking((waist(asked) - asked) * much);
        // The hips go a third of the way with the trunk; the thighs stay as they were, so the feet do.
        const Quat to_hips = looking(.35f * waist(asked) * much * weight), had = under, bears = under * back(pose.turn[s.moving_at[hips]]);
        now = under = to_hips * under;
        pose.turn[s.moving_at[hips]] = unit(back(bears) * under);
        for (std::size_t i = 0; i < n; ++i)
            if (const int k = s.moving_at[i]; s.parent[i] == hips && static_cast<int>(i) != from && k >= 0) pose.turn[k] = unit(back(under) * had * pose.turn[k]);
        for (int i = 0; i < steps; ++i) {
            const int k = s.moving_at[spine[i]];
            under = under * pose.turn[k];
            upon = upon * over.turn[k];
            const Quat to = mix(under, eased * upon, weight * (i + 1) / steps);
            bent[i] = unit(back(now) * to);
            now = to;
        }
    }
    for (std::size_t i = static_cast<std::size_t>(from); i < n; ++i) {
        below[i] = static_cast<int>(i) == from || (s.parent[i] >= 0 && below[s.parent[i]]);
        const int k = s.moving_at[i];
        if (!below[i] || k < 0) continue;
        const auto step = std::find(spine.begin(), spine.end(), static_cast<int>(i));
        pose.turn[k] = step != spine.end() ? bent[step - spine.begin()] : mix(pose.turn[k], over.turn[k], weight);
    }
    for (int k = 0; k < 2; ++k)
        if (below[s.bone(k ? "hand_r" : "hand_l")]) pose.curl[k] += (over.curl[k] - pose.curl[k]) * weight;
}

void stand_body(const Skeleton& s, const Vec3& at, const Quat& look, const BodyPose& pose, Joints& places, Turned& turns) {
    const std::size_t n = s.names.size();
    places.resize(n);
    turns.resize(n);
    places[0] = at;
    turns[0] = look;
    for (std::size_t i = 1; i < n; ++i) {
        const int p = s.parent[i], k = s.moving_at[i];
        places[i] = places[p] + turns[p] * (k == 0 ? pose.hip * s.hip : s.place[i]);
        turns[i] = turns[p] * (k >= 0 ? pose.turn[k] : s.turn[i]);
    }
    for (const auto& f : s.fingers) {   // each one after the one it hangs on
        const int p = s.parent[f.bone];
        places[f.bone] = places[p] + turns[p] * s.place[f.bone];
        turns[f.bone] = turns[p] * mix(f.hangs, f.closed, std::clamp(pose.curl[f.hand], 0.f, 1.f));
    }
    dress(s, places, turns);
}

void dress(const Skeleton& s, Joints& places, Turned& turns) {
    for (const auto& t : s.twist) {
        const Quat& limb = turns[t.limb];
        const float angle = t.far_end ? t.share * roll_about(back(limb) * turns[t.end] * back(s.turn[t.end]), t.axis)
                                      : -(1 - t.share) * roll_about(back(s.turn[t.limb]) * back(turns[s.parent[t.limb]]) * limb, t.axis);
        turns[t.bone] = limb * about(t.axis, angle) * s.turn[t.bone];
        places[t.bone] = places[t.limb] + limb * s.place[t.bone];
    }
    for (const auto& [bone, of] : s.follow) { places[bone] = places[of]; turns[bone] = turns[of]; }
}

void bend_leg(const Skeleton& s, int side, const Vec3& ankle, const Quat& foot, Joints& places, Turned& turns) {
    const auto [h, k, a, b] = leg_of(s, side);
    const Vec3 hip = places[h], to = ankle - hip;
    const float upper = length(s.place[k]), lower = length(s.place[a]), far_off = std::max(length(to), 1e-4f);
    const float whole = upper + lower, firm = whole * (kReach - kSoft);
    float d = std::max(far_off, std::abs(upper - lower) + .01f);
    if (d > firm) d = firm + whole * kSoft * (1 - std::exp((firm - d) / (whole * kSoft)));   // the last bit slower and slower: a knee that snaps straight jumps
    const Vec3 way = to * (1 / far_off);
    const Vec3 was = unit(places[a] - hip);
    Vec3 pole = places[k] - hip;   // the knee keeps its side while the whole leg turns; of a straight leg the thigh says where the front is
    pole = pole - was * dot(pole, was);
    const float bent = length(pole) / .05f;
    pole = pole + turns[h] * back(s.rest_turn[h]) * Vec3{0, 0, .06f * std::exp(-bent * bent)};
    pole = between(was, way) * pole;
    pole = unit(pole - way * dot(pole, way));
    const float c = std::clamp((upper * upper + d * d - lower * lower) / (2 * upper * d), -1.f, 1.f);
    const Vec3 knee = hip + way * (upper * c) + pole * (upper * std::sqrt(1 - c * c)), end = hip + way * d;
    const Quat toes = back(turns[a]) * turns[b];
    turns[h] = between(places[k] - places[h], knee - hip) * turns[h];
    turns[k] = between(places[a] - places[k], end - knee) * turns[k];
    places[k] = knee;
    places[a] = end;
    turns[a] = foot;
    places[b] = end + foot * s.place[b];
    turns[b] = foot * toes;
}

void reach_arm(const Skeleton& s, int side, const Vec3& wrist, const Quat& hand, Joints& places, Turned& turns) {
    const std::string end = side ? "_r" : "_l";
    const int h = s.bone("upperarm" + end), k = s.bone("lowerarm" + end), a = s.bone("hand" + end);
    const float upper = length(s.place[k]), lower = length(s.place[a]);
    const Vec3 to = wrist - places[h], was = unit(places[a] - places[h]);
    const float far_off = std::max(length(to), 1e-4f), d = std::clamp(far_off, std::abs(upper - lower) + .01f, (upper + lower) * kReach);
    const Vec3 way = to * (1 / far_off);
    Vec3 pole = between(was, way) * (places[k] - places[h]);   // the elbow keeps its side
    pole = unit(pole - way * dot(pole, way));
    const float c = std::clamp((upper * upper + d * d - lower * lower) / (2 * upper * d), -1.f, 1.f);
    const Vec3 elbow = places[h] + way * (upper * c) + pole * (upper * std::sqrt(1 - c * c)), ends = places[h] + way * d;
    const Turned before = turns;
    turns[h] = between(places[k] - places[h], elbow - places[h]) * turns[h];
    turns[k] = between(places[a] - places[k], ends - elbow) * turns[k];
    turns[a] = hand;
    std::vector<char> moved(s.names.size());
    moved[h] = 1;
    for (std::size_t i = h + 1; i < s.names.size(); ++i) {   // parents come first
        const int p = s.parent[i];
        if (p < 0 || !moved[p]) continue;
        moved[i] = 1;
        places[i] = places[p] + turns[p] * s.place[i];
        if (static_cast<int>(i) != k && static_cast<int>(i) != a) turns[i] = turns[p] * (back(before[p]) * before[i]);
    }
    dress(s, places, turns);
}

void skin(const Skeleton& s, const Joints& places, const Turned& turns, std::vector<Matrix34>& out) {
    out.resize(places.size());
    for (std::size_t i = 0; i < places.size(); ++i) {
        const Quat q = turns[i] * back(s.rest_turn[i]);
        const Vec3 x = q * Vec3{1, 0, 0}, y = q * Vec3{0, 1, 0}, z = q * Vec3{0, 0, 1}, t = places[i] - q * s.rest_place[i];
        out[i] = {{{x.x, y.x, z.x, t.x}, {x.y, y.y, z.y, t.y}, {x.z, y.z, z.z, t.z}}};
    }
}

// ---- one clip after the other

void Animator::sample(float at, BodyPose& pose, BodyPose& before) const {
    ClipInfo clip;
    clip.first = first_; clip.frames = frames_; clip.loop = loop_;
    pose = moves_->pose(clip, at);
    before = moves_->pose(clip, loop_ ? at - 1 + frames_ : std::max(0.f, at - 1));
}

Root Animator::travelled(float from, float to) const {
    ClipInfo clip;
    clip.first = first_; clip.frames = frames_; clip.loop = loop_;
    const Root a = moves_->way(clip, from), b = moves_->way(clip, to);
    const Vec3 d = back(looking(a.look)) * Vec3{b.x - a.x, 0, b.z - a.z};
    return {d.x, d.z, wrapped(b.look - a.look)};
}

int Animator::frame() const { return frames_ ? first_ + (loop_ ? static_cast<int>(at_ + .5f) % frames_ : std::min(static_cast<int>(at_ + .5f), frames_ - 1)) : -1; }

void Animator::play(int first, int frames, bool loop, float at, float blend) {
    const bool first_time = !std::exchange(shown_, true);
    const BodyPose old = source_, old_before = before_;
    first_ = first; frames_ = frames; loop_ = loop;
    at_ = loop ? std::fmod(std::max(at, 0.f), static_cast<float>(frames)) : std::clamp(at, 0.f, frames - 1.f);
    from_ = to_ = at_;
    blend_ = blend;
    sample(at_, source_, before_);
    leads_on_ = !first_time && !std::exchange(moved_, false);
    if (!leads_on_) off_way_ = {};
    if (!first_time) {   // what was shown minus what comes, in place and in speed
        off_hip_ = off_hip_ + old.hip - source_.hip;
        off_hip_speed_ = off_hip_speed_ + ((old.hip - old_before.hip) - (source_.hip - before_.hip)) * kMotionRate;
        for (int k = 0; k < kMoving; ++k) {
            off_[k] = near_side(unit(off_[k] * old.turn[k] * back(source_.turn[k])));
            off_speed_[k] = off_speed_[k] + (as_vector(old.turn[k] * back(old_before.turn[k])) - as_vector(source_.turn[k] * back(before_.turn[k]))) * kMotionRate;
        }
        for (int k = 0; k < 2; ++k) {
            off_curl_[k] += old.curl[k] - source_.curl[k];
            off_curl_speed_[k] += ((old.curl[k] - old_before.curl[k]) - (source_.curl[k] - before_.curl[k])) * kMotionRate;
        }
    }
    show();
}

void Animator::rebase(const Vec3& move, const Quat& turn) {
    for (auto* p : {&source_, &before_}) { p->hip = turn * p->hip + move; p->turn[0] = turn * p->turn[0]; }
    off_hip_ = turn * off_hip_;
    off_hip_speed_ = turn * off_hip_speed_;
    hip_speed_ = turn * hip_speed_;
    off_[0] = turn * off_[0] * back(turn);
    off_speed_[0] = turn * off_speed_[0];
    moved_ = true;
    show();
}

void Animator::show() {
    pose_.hip = source_.hip + off_hip_;
    for (int k = 0; k < kMoving; ++k) pose_.turn[k] = unit(off_[k] * source_.turn[k]);
    for (int k = 0; k < 2; ++k) pose_.curl[k] = source_.curl[k] + off_curl_[k];
}

Root Animator::step(float dt, float rate) {
    if (!playing()) return {};
    const float to = at_ + dt * rate * kMotionRate, end = loop_ ? to : std::min(to, frames_ - 1.f);
    Root way = travelled(at_, end);
    from_ = at_;
    to_ = !loop_ && end >= frames_ - 1.f ? frames_ + 1.f : end;   // the last frame of what ends counts as gone over
    if (!loop_ && at_ >= frames_ - 1.f) from_ = to_;               // once
    at_ = loop_ ? std::fmod(end, static_cast<float>(frames_)) : end;
    speed_ = dt > 0 ? std::hypot(way.x, way.z) / dt : 0;
    if (dt > 0) {
        const Vec3 own{way.x / dt, way.look / dt, way.z / dt};
        if (std::exchange(leads_on_, false)) off_way_ = way_ - own;
        way_ = own + off_way_;
        way = {way_.x * dt, way_.z * dt, way_.y * dt};
        off_way_ = off_way_ * std::exp2(-dt / std::max(blend_ * .5f, .02f));
    }
    const Vec3 hip = pose_.hip;
    sample(at_, source_, before_);
    fade(off_hip_, off_hip_speed_, blend_, dt);
    for (int k = 0; k < kMoving; ++k) {
        Vec3 x = as_vector(off_[k]);
        fade(x, off_speed_[k], blend_, dt);
        off_[k] = from_vector(x);
    }
    for (int k = 0; k < 2; ++k) fade(off_curl_[k], off_curl_speed_[k], blend_, dt);
    show();
    if (dt > 0) hip_speed_ = (pose_.hip - hip) * (1 / dt) + Vec3{way.x, 0, way.z} * (1 / dt);
    return way;
}

// ---- feet

std::array<Vec3, 3> sole_of(const Skeleton& s, int side, const Joints& places, const Turned& turns) {
    const auto leg = leg_of(s, side);
    const Vec3 ankle = s.rest_place[leg.foot], ball = s.rest_place[leg.ball];
    const Vec3 ahead = unit(Vec3{ball.x - ankle.x, 0, ball.z - ankle.z});
    const auto with = [&](int bone, const Vec3& at) { return places[bone] + turns[bone] * (back(s.rest_turn[bone]) * (Vec3{at.x, 0, at.z} - s.rest_place[bone])); };
    return {with(leg.foot, ankle - ahead * kHeelBack), with(leg.ball, ball), with(leg.ball, ball + ahead * kToeFront)};
}

void Feet::set(const Skeleton& s, const Look& ground, float root_height, const bool carries[2], float dt, Joints& places, Turned& turns) {
    Vec3 ankle[2], target[2];
    Quat sole[2];
    float low = 0;
    for (int k = 0; k < 2; ++k) {
        auto& f = feet_[k];
        const auto leg = leg_of(s, k);
        const Vec3 at = places[leg.ball];
        const float above = at.y - root_height;
        const Vec3 speed = fresh_ || dt <= 0 ? Vec3{} : (at - f.last) * (1 / dt);
        const bool carry = lock && carries[k];
        if (fresh_) { f.off = f.off_speed = {}; f.held = f.let_go = false; }
        const Vec3 seen_speed{speed.x + f.off_speed.x, 0, speed.z + f.off_speed.z};
        constexpr float kStop = .035f, kSlow = 1.2f, kHome = .03f;   // s, m/s, m
        if (f.held && (!carry || std::hypot(f.point.x - at.x, f.point.z - at.z) > radius)) {
            f.off = f.point + f.off - at;
            f.off_speed = f.off_speed - speed;
            f.held = false;
            f.let_go = carry;
        } else if (!f.held && carry && length(seen_speed) < kSlow && (!f.let_go || std::hypot(f.off.x, f.off.z) < kHome)) {
            const Vec3 glide = seen_speed * (1 / damping(kStop));   // as far as it takes to stop without coming back
            f.point = at + f.off + glide;
            f.off = glide * -1;
            f.off_speed = seen_speed;
            f.held = true;
        }
        if (!carry) f.let_go = false;
        f.off_speed.y = 0;
        f.off.y = 0;
        fade(f.off, f.off_speed, f.held ? kStop : halflife, dt);
        f.last = at;
        target[k] = (f.held ? f.point : at) + f.off;
        // The ground under heel, ball and toes: none of them is ever in it. What is higher than he can step is a wall, and the toes stay out of that.
        const auto points = sole_of(s, k, places, turns);
        const auto height = [&](const Vec3& from) { return ground(from.x, from.z, root_height + .55f).height; };
        const auto walled = [&](const Vec3& p) { return height(p) > root_height + kMaxUp; };
        const Vec3 front{points[2].x - at.x, 0, points[2].z - at.z};
        if (walled(target[k] + front) && !walled(target[k])) {
            float clear = 0, in = 1;
            for (int i = 0; i < 5; ++i) (walled(target[k] + front * ((clear + in) / 2)) ? in : clear) = (clear + in) / 2;
            target[k] = target[k] - front * (1 - clear);
        }
        const Ground under = ground(target[k].x, target[k].z, root_height + .55f);
        if (fresh_) f.normal = under.normal;
        f.normal = unit(mix(f.normal, under.normal, 1 - std::exp(-dt * 18)));
        const Vec3 leans = as_vector(between({0, 1, 0}, f.normal));
        const float most = length(leans), stands = std::clamp(1.25f - above / .2f, 0.f, 1.f);
        const Quat tilt = from_vector(leans * (stands * (most > kTiltLimit ? kTiltLimit / most : 1)));
        float need = under.height;
        for (const auto& p : points) {
            const Vec3 from{p.x - at.x, 0, p.z - at.z};
            const float there = height(target[k] + from);
            if (there <= root_height + kMaxUp) need = std::max(need, there - above - (tilt * (p - at)).y);
        }
        const float lowest = std::min({points[0].y, points[1].y, points[2].y}) - root_height;   // over the floor of the clip
        const Vec3 travel = f.held ? Vec3{} : Vec3{speed.x + f.off_speed.x, 0, speed.z + f.off_speed.z} * kAhead;
        if (length(travel) > .02f) {   // a foot on its way is over what comes before it is there
            const Vec3& lead = dot(travel, front) >= 0 ? points[2] : points[0];
            const Vec3 from = target[k] + Vec3{lead.x - at.x, 0, lead.z - at.z};
            for (int i = 1; i <= 6; ++i)
                if (const float there = height(from + travel * (i / 6.f)); there <= root_height + kMaxUp) need = std::max(need, there - std::max(lowest, 0.f));
        }
        if (fresh_) f.height = need;
        else if (!f.held) f.height += root_height - root_;   // seen from the body, so that a slope leaves nothing behind
        const float soft = need + (f.height - need) * std::exp2(-dt / (need > f.height && length(travel) > .02f ? kSmooth / 3 : kSmooth * std::clamp(lowest / kLockHeight, .25f, 1.f)));   // the lower the foot, the sooner it is down: none hangs over a way down
        f.height = lowest < kLockHeight ? std::max(soft, need) : soft;
        sole[k] = tilt * turns[leg.foot];
        target[k].y = f.height + above;
        ankle[k] = target[k] - sole[k] * s.place[leg.ball];
        low = std::min(low, f.height - root_height);
    }
    follow(drop_, drop_speed_, std::max(low, -.5f), kSmooth, dt);
    if (fresh_) { drop_ = low; drop_speed_ = 0; }
    float more = 0;   // a foot that is held may lie a little too far: then the hips come down
    for (int k = 0; k < 2; ++k) {
        const auto leg = leg_of(s, k);
        const float reach = (length(s.place[leg.calf]) + length(s.place[leg.foot])) * (kReach - kSoft);
        const Vec3 hip = places[leg.thigh] + Vec3{0, drop_, 0};
        const float flat = std::hypot(ankle[k].x - hip.x, ankle[k].z - hip.z), high = hip.y - ankle[k].y;
        if (feet_[k].held && flat < reach) more = std::max(more, high - std::sqrt(reach * reach - flat * flat));
    }
    follow(sink_, sink_speed_, std::min(more, .06f), .04f, dt);
    if (fresh_) { sink_ = std::min(more, .06f); sink_speed_ = 0; }
    const float shift = drop_ - std::max(sink_, 0.f);
    for (std::size_t i = 1; i < places.size(); ++i) places[i].y += shift;
    for (int k = 0; k < 2; ++k) bend_leg(s, k, ankle[k], sole[k], places, turns);
    dress(s, places, turns);
    root_ = root_height;
    fresh_ = false;
}

}  // namespace catalog
