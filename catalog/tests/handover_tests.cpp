// A piece between its place on the body, the hand and the ground: nothing of it may jump, whatever the hand does meanwhile.
#include "handover.hpp"

#include <cstdio>

using namespace catalog;
using To = HandOver::To;

namespace {
int failed = 0;
void check(bool good, const char* what) { if (!good) std::printf("FAILED: %s\n", what), ++failed; }

const Rigid kSheath{unit(Quat{0, 0, .6f, .8f}), {.2f, 1, -.1f}}, kRoot{about({0, 1, 0}, 1), {5, 0, 2}};

Rigid hand_at(float t) { return {about(unit(Vec3{.3f, 1, .2f}), 2 * t), {.2f - .5f * t, 1 + .4f * t, -.1f + .6f * t}}; }   // it moves on its own way, 2 rad/s

// The greatest step of the piece from one look to the next, in metres and in radians.
void walk(const ClipInfo& clip, const Rigid* place, float& far_off, float& turned) {
    far_off = turned = 0;
    Rigid was;
    for (int f = 0; f <= 1920; ++f) {   // sixteen times as fine as the pictures: a fast way shrinks with the step, a jump does not
        const auto led = lead(carried(&clip, 0, f / 960.f, To::Hand), hand_at(f / 960.f), place, kRoot);
        if (f) far_off = std::max(far_off, length(led.at.at - was.at)), turned = std::max(turned, length(as_vector(back(was.turn) * led.at.turn)));
        was = led.at;
    }
}

ClipInfo clip_of(HandOver h) { ClipInfo c; c.frames = 121; c.arms.push_back(std::move(h)); return c; }
}  // namespace

int main() {
    float far_off = 0, turned = 0;

    const auto draw = clip_of({0, To::Hand, .5f, .3f, .2f, .2f, {}});
    check(carried(&draw, 0, .1f, To::Hand).place == To::Worn, "before it is drawn it is worn");
    check(carried(&draw, 0, .6f, To::Worn).place == To::Hand, "drawn it is in the hand");
    check(carried(&draw, 1, .6f, To::Worn).place == To::Worn && carried(nullptr, 0, 0, To::Worn).place == To::Worn, "of what the clip says nothing nothing changes");
    check(lead(carried(&draw, 0, .1f, To::Hand), hand_at(.1f), &kSheath, kRoot).worn, "the set shows it while it is worn");
    check(lead(carried(&draw, 0, .5f, To::Hand), hand_at(.5f), &kSheath, kRoot).hand == 1, "the hand is at the grip when it takes it");
    walk(draw, &kSheath, far_off, turned);
    check(far_off < .009f && turned < .03f, "drawn without a jump");
    std::printf("draw: %.1f mm and %.1f degrees in a thousandth of a second at the most\n", far_off * 1000, turned * 57.3f);
    for (float t = .5f; t < .8f; t += .05f) {
        const auto at = kSheath.back() * lead(carried(&draw, 0, t, To::Hand), hand_at(t), &kSheath, kRoot).at;
        check(std::abs(at.at.x) < 1e-4f && std::abs(at.at.z) < 1e-4f && at.at.y < 1e-4f && std::abs(at.turn.w) > .9999f, "out of the sheath along the sheath alone");
    }

    const auto away = clip_of({0, To::Worn, 1.5f, .3f, .2f, .2f, {}});
    walk(away, &kSheath, far_off, turned);
    check(far_off < .009f && turned < .03f, "put away without a jump");
    check(lead(carried(&away, 0, 1.6f, To::Hand), hand_at(1.6f), &kSheath, kRoot).worn, "put away the set shows it");
    std::printf("away: %.1f mm and %.1f degrees\n", far_off * 1000, turned * 57.3f);

    check(!lead(carried(&draw, 0, .1f, To::Hand), hand_at(.1f), nullptr, kRoot).shown, "without a place on the body it is not there before");
    const auto there = lead(carried(&draw, 0, .5f, To::Hand), hand_at(.5f), nullptr, kRoot);
    check(there.shown && !there.worn && there.hand == 0 && length(there.at.at - hand_at(.5f).at) < 1e-5f, "and then it is in the hand");

    HandOver falls{0, To::Free, .5f, 0, 0, .2f, {}};   // made up: it begins where the hand is and lies still six metres away half a second later
    const Rigid from = kRoot.back() * hand_at(.5f);
    for (int f = 0; f <= 30; ++f) falls.track.emplace_back(mix(from.at, Vec3{1, .02f, 1}, f / 30.f), mix(from.turn, Quat{.7071f, 0, 0, .7071f}, f / 30.f));
    const auto drop = clip_of(falls);
    walk(drop, &kSheath, far_off, turned);
    std::printf("let go: %.1f mm and %.1f degrees\n", far_off * 1000, turned * 57.3f);
    check(far_off < .016f && turned < .03f, "let go without a jump");
    const auto lies = lead(carried(&drop, 0, 2, To::Hand), hand_at(2), &kSheath, kRoot);
    check(length(lies.at.at - kRoot * Vec3{1, .02f, 1}) < 1e-4f && lies.closed == 0 && lies.hand == 0 && !lies.worn, "it stays where the track ends, the hand is open");
    check(carried(nullptr, 0, 0, To::Hand).place == To::Hand, "with the next clip it is back");

    HandOver round{1, To::Hand, .5f, 0, .2f, .2f, {}};   // round the body, seen from where it is worn
    for (int f = 0; f <= 24; ++f) round.track.emplace_back(Vec3{.01f * f, 0, -.01f * f}, Quat{});
    round.rail = .4f;
    const auto now = lead({To::Hand, &round, .2f}, hand_at(.7f), &kSheath, kRoot);
    check(length((kSheath.back() * now.at).at - Vec3{.12f, 0, -.12f}) < 1e-4f, "a track of its own round the body");

    if (!failed) std::puts("all well");
    return failed;
}
