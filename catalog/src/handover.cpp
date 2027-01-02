#include "handover.hpp"
#include "carry.hpp"

#include "arms.hpp"

#include <algorithm>

namespace catalog {
using To = HandOver::To;

namespace {
constexpr float kFingers = .12f, kOnTheRail = .1f, kHangs = .35f;   // seconds: for the hand to close or to open; until the piece has the way along the sheath that the hand asks for; for the sheath to hang again

float smooth(float x) { x = std::clamp(x, 0.f, 1.f); return x * x * (3 - 2 * x); }
Rigid between_places(const Rigid& a, const Rigid& b, float t) { return {mix(a.turn, b.turn, t), mix(a.at, b.at, t)}; }
float begins(const HandOver& h) { return h.to == To::Hand ? h.at - h.reach : h.to == To::Worn ? h.at - h.rail - h.lead : h.at; }

Rigid on_track(const HandOver& h, float frame) {
    frame = std::clamp(frame, 0.f, static_cast<float>(h.track.size() - 1));
    const auto i = static_cast<std::size_t>(frame);
    const auto& a = h.track[i];
    const auto& b = h.track[std::min(i + 1, h.track.size() - 1)];
    return between_places({a.second, a.first}, {b.second, b.first}, frame - static_cast<float>(i));
}

// Between its place and the lead: on its track, or out of the sheath along its own length, no further in than it is worn and nowhere to the side. inside: seconds from the place.
Rigid on_the_way(const HandOver& h, const Rigid& place, const Rigid& hand, float inside) {
    if (!h.track.empty()) return place * on_track(h, h.to == To::Hand ? inside * kMotionRate : static_cast<float>(h.track.size() - 1) - inside * kMotionRate);
    if (h.rail <= 0) return place;
    return place * Rigid{{0, 0, 0, 1}, {0, std::min((place.back() * hand.at).y, 0.f) * smooth(inside / kOnTheRail), 0}};
}
}  // namespace

Carried carried(const ClipInfo* clip, int piece, float seconds, To was) {
    Carried out{was};
    if (!clip) return out;
    bool first = true;
    for (const auto& h : clip->arms) {
        if (h.piece != piece) continue;
        if (first) out.place = h.to == To::Hand ? To::Worn : To::Hand;
        first = false;
        if (seconds < begins(h)) break;
        out.over = &h;
        out.seconds = seconds - h.at;
        if (seconds >= h.at) out.place = h.to;
    }
    return out;
}

Led lead(const Carried& now, const Rigid& hand, const Rigid* place, const Rigid& root) {
    Led out{hand};
    const auto put = [&] { out.worn = out.shown = place != nullptr; out.closed = 0; if (place) out.at = *place; };
    if (!now.over) {
        if (now.place == To::Worn) put();
        return out;
    }
    const auto& h = *now.over;
    const float t = now.seconds;
    if (h.to == To::Hand) {
        if (t < 0) {
            put();
            out.closed = smooth(1 + t / kFingers);
            out.hand = place ? smooth(1 + t / std::max(h.reach, 1e-3f)) : 0;
        } else if (place && t < h.rail + h.lead) {
            out.at = between_places(on_the_way(h, *place, hand, t), hand, h.lead > 0 ? smooth((t - h.rail) / h.lead) : 0);
            out.hand = 1;
        }
    } else if (h.to == To::Worn) {
        if (t >= 0) {
            put();
            out.closed = 1 - smooth(t / kFingers);
            out.hand = place ? 1 - smooth(t / std::max(h.reach, 1e-3f)) : 0;
        } else if (place) {
            out.at = between_places(hand, on_the_way(h, *place, hand, -t), h.lead > 0 ? smooth(1 + (t + h.rail) / h.lead) : 1);
            out.hand = 1;
        }
    } else {
        out.at = between_places(hand, root * on_track(h, t * kMotionRate), h.lead > 0 ? smooth(t / h.lead) : 1);
        out.closed = 1 - smooth(t / kFingers);
    }
    out.hand *= now.weight;
    return out;
}

std::array<float, 4> leaning(const Carried& now) {
    if (!now.over || now.over->to == To::Free) return {};
    const auto& h = *now.over;
    const float in = h.to == To::Hand ? smooth(1 + now.seconds / std::max(h.reach, 1e-3f)) : smooth(1 + (now.seconds + h.rail) / std::max(h.lead, 1e-3f));
    const float much = in * (1 - smooth((now.seconds - (h.to == To::Hand ? h.rail : 0)) / kHangs)) * now.weight;
    const float out = h.rail > 0 ? smooth((h.to == To::Hand ? now.seconds : -now.seconds) / h.rail) : 0;
    std::array<float, 4> lean;
    for (std::size_t k = 0; k < 4; ++k) lean[k] = much * (h.home[k] + (h.leave[k] - h.home[k]) * out);
    return lean;
}

void lay_other(const Skeleton& s, const Moves& moves, const Held& held, const ClipInfo& clip, const std::array<To, 2>& places, float weight, const Carry& carry, BodyPose& pose) {
    if (clip.arms.empty()) return;
    std::array<float, 2> much{};
    for (int k = 0; k < 2; ++k) if (places[k] == To::Hand && std::ranges::find(clip.arms, k, &HandOver::piece) == clip.arms.end()) much[k] = weight;
    carry.lay(s, moves, held, much, pose);
}

}  // namespace catalog
