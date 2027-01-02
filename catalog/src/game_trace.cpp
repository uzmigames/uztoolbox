#include "game_trace.hpp"

#include <stdexcept>

namespace catalog {
namespace {
constexpr const char* kJoints[] = {"pelvis", "spine_05", "head", "upperarm_l", "lowerarm_l", "hand_l", "upperarm_r", "lowerarm_r", "hand_r", "thigh_l", "calf_l", "foot_l", "ball_l", "thigh_r", "calf_r", "foot_r", "ball_r"};
constexpr const char* kTurned[] = {"pelvis", "spine_05", "head", "hand_l", "hand_r"};
}

GameTrace::GameTrace(const std::filesystem::path& file, const Library3& library, std::string body, std::vector<const Arm*> pieces) : out_(file), library_(&library), body_(std::move(body)), pieces_(std::move(pieces)) {
    if (!out_) throw std::runtime_error("cannot write " + file.string());
    out_ << "t,frame,take,clip_speed,root_x,root_y,root_z,look,carries_l,carries_r,held_l,held_r";
    for (const char* j : kJoints) for (const char* a : {"_x", "_y", "_z"}) out_ << ',' << j << a;
    for (const char* j : kTurned) for (const char* a : {"_qx", "_qy", "_qz", "_qw"}) out_ << ',' << j << a;
    for (const char* side : {"_l", "_r"}) for (const char* p : {"heel", "sole", "tip"}) for (const char* a : {"_x", "_y", "_z", "_ground"}) out_ << ',' << p << side << a;
    for (std::size_t i = 0; i < pieces_.size(); ++i) for (const char* p : {"low", "grip", "high"}) for (const char* a : {"_x", "_y", "_z"}) out_ << ",piece" << i << '_' << p << a;
    for (std::size_t i = 0; i < pieces_.size(); ++i) for (const char* a : {"_qx", "_qy", "_qz", "_qw"}) out_ << ",piece" << i << a;
    out_ << '\n';
}

void GameTrace::tick(const Game& game, float time) {
    const auto& s = library_->skeleton;
    const auto& moves = library_->moves;
    const auto& places = game.places();
    const auto& turns = game.turns();
    const auto& a = game.animator();
    const auto put = [&](const Vec3& v) { out_ << ',' << v.x << ',' << v.y << ',' << v.z; };
    const auto turn = [&](const Quat& q) { out_ << ',' << q.x << ',' << q.y << ',' << q.z << ',' << q.w; };
    const int frame = a.frame(), span = moves.span_of(frame);
    out_ << time << ',' << frame << ',' << (span < 0 ? std::string() : moves.spans[span].take) << ',' << a.speed();
    put(game.at());
    out_ << ',' << game.look() * 57.29578f << ',' << a.carries(0) << ',' << a.carries(1) << ',' << game.feet().holds(0) << ',' << game.feet().holds(1);
    for (const char* j : kJoints) put(places[s.bone(j)]);
    for (const char* j : kTurned) turn(turns[s.bone(j)] * back(s.rest_turn[s.bone(j)]));
    for (int k = 0; k < 2; ++k) for (const Vec3& p : sole_of(s, k, places, turns)) {
        put(p);
        out_ << ',' << game.world().ground(p.x, p.z, game.at().y + .55f, nullptr);
    }
    std::vector<Quat> lies;
    for (const auto* piece : pieces_) {
        const auto at = arm_at(s, *piece, body_, places, turns);
        for (const float y : {piece->low, 0.f, piece->high}) put(at.p + at.q * Vec3{0, y, 0});
        lies.push_back(at.q);
    }
    for (const auto& q : lies) turn(q);
    out_ << '\n';
}

}  // namespace catalog
