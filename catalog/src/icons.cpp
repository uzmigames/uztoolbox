#include "icons.hpp"

#include "ui_parts.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <numbers>

namespace catalog {

namespace {

constexpr float kPi = std::numbers::pi_v<float>, kGridSize = 20, kLineWidth = 1.5f;
constexpr ImU32 kInk = IM_COL32(0xc6, 0xc6, 0xc3, 255), kInkOnAccent = IM_COL32(0x26, 0x24, 0x1e, 255);

struct Pen {   // a whole number is the middle of a pixel at 100%
    ImDrawList* draw;
    ImVec2 from;
    float scale;
    ImU32 ink;

    float wide(float w = kLineWidth) const { return std::max(1.f, w * scale); }
    ImVec2 at(float x, float y) const { return {from.x + (x + .5f) * scale, from.y + (y + .5f) * scale}; }
    ImVec2 sharp(float x, float y) const {   // for what stands upright or lies flat
        return {from.x + std::floor((x + .5f) * scale) + .5f, from.y + std::floor((y + .5f) * scale) + .5f};
    }
    ImU32 faint(float part) const { return (ink & ~IM_COL32_A_MASK) | static_cast<ImU32>((ink >> IM_COL32_A_SHIFT) * part) << IM_COL32_A_SHIFT; }

    void line(float x0, float y0, float x1, float y1, float w = kLineWidth) const {   // upright or flat
        draw->PathLineTo(sharp(x0, y0));
        draw->PathLineTo(sharp(x1, y1));
        draw->PathStroke(ink, wide(w));
    }
    void lines(std::initializer_list<ImVec2> points, bool closed, float w = kLineWidth) const {
        for (const auto& p : points) draw->PathLineTo(at(p.x, p.y));
        draw->PathStroke(ink, wide(w), closed ? ImDrawFlags_Closed : 0);
    }
    void shape(std::initializer_list<ImVec2> points) const {
        for (const auto& p : points) draw->PathLineTo(at(p.x, p.y));
        draw->PathFillConcave(ink);
    }
    void box(float x0, float y0, float x1, float y1, float w = kLineWidth) const {
        for (const auto& p : {ImVec2{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}}) draw->PathLineTo(sharp(p.x, p.y));
        draw->PathStroke(ink, wide(w), ImDrawFlags_Closed);
    }
    void ring(float x, float y, float r, float w = kLineWidth) const { draw->AddCircle(at(x, y), r * scale, ink, 0, wide(w)); }
    void dot(float x, float y, float r) const { draw->AddCircleFilled(at(x, y), r * scale, ink); }
    void arc(float x, float y, float r, float a, float b, float w = kLineWidth) const {   // degrees, clockwise from the right
        draw->PathArcTo(at(x, y), r * scale, a * kPi / 180, b * kPi / 180);
        draw->PathStroke(ink, wide(w));
    }
    void pie(float x, float y, float r, float a, float b) const {
        draw->PathLineTo(at(x, y));
        draw->PathArcTo(at(x, y), r * scale, a * kPi / 180, b * kPi / 180);
        draw->PathFillConvex(ink);
    }
};

void cube(const Pen& p, float x, float y, float r, bool front, bool side, bool above) {   // seen from a corner, the faces that are meant filled
    const float w = r * std::sqrt(3.f) / 2, h = r / 2, seam = front && side ? .9f : 0;   // two filled faces stay two
    if (front) p.shape({{x - w, y - h}, {x - seam, y - seam / 2}, {x - seam, y + r - seam / 2}, {x - w, y + h}});
    if (side) p.shape({{x + seam, y - seam / 2}, {x + w, y - h}, {x + w, y + h}, {x + seam, y + r - seam / 2}});
    if (above) p.shape({{x, y - r}, {x + w, y - h}, {x, y}, {x - w, y - h}});
    p.lines({{x, y - r}, {x + w, y - h}, {x + w, y + h}, {x, y + r}, {x - w, y + h}, {x - w, y - h}}, true, 1.3f);
    p.lines({{x - w, y - h}, {x, y}, {x + w, y - h}}, false, 1.3f);
    if (!seam) p.lines({{x, y}, {x, y + r}}, false, 1.3f);
}

void paint(const Pen& p, Icon icon) {
    switch (icon) {
    case Icon::Textured:   // the ball of every material library
        p.ring(9.5f, 9.5f, 7.5f);
        p.pie(9.5f, 9.5f, 7.5f, 180, 270);
        p.pie(9.5f, 9.5f, 7.5f, 0, 90);
        break;
    case Icon::Clay:
        p.draw->AddCircleFilled(p.at(9.5f, 9.5f), 7.5f * p.scale, p.faint(.28f));
        p.ring(9.5f, 9.5f, 7.5f);
        p.arc(9.5f, 9.5f, 4.4f, 190, 260);
        break;
    case Icon::Wire: {   // a ball of triangles
        ImVec2 out[6], in[3];
        for (int i = 0; i < 6; ++i) out[i] = {9.5f + 8 * std::sin(i * kPi / 3), 9.5f - 8 * std::cos(i * kPi / 3)};
        for (int i = 0; i < 3; ++i) in[i] = {9.5f + 4 * std::sin(i * kPi * 2 / 3), 9.5f - 4 * std::cos(i * kPi * 2 / 3)};
        p.lines({out[0], out[1], out[2], out[3], out[4], out[5]}, true, 1.3f);
        p.lines({in[0], in[1], in[2]}, true, 1.1f);
        for (int i = 0; i < 3; ++i) p.lines({in[i], out[i * 2]}, false, 1.1f);
        p.lines({out[1], in[0], out[5]}, false, 1.1f);
        p.lines({out[1], in[1], out[3]}, false, 1.1f);
        p.lines({out[3], in[2], out[5]}, false, 1.1f);
        break;
    }
    case Icon::Uv:   // a box, unfolded
        p.box(1, 7, 17, 11, 1.3f);
        p.box(5, 3, 9, 15, 1.3f);
        p.line(13, 7, 13, 11, 1.3f);
        break;
    case Icon::Render:   // out of doors
        p.ring(14, 5, 2.2f);
        p.lines({{2, 15.4f}, {7, 7.6f}, {11.2f, 13.6f}, {13.4f, 10.6f}, {17, 15.4f}}, false);
        p.line(1, 16, 18, 16);
        break;
    case Icon::Cinematic:   // the clapper of a film
        p.box(2, 9, 17, 17);
        p.lines({{2, 8.6f}, {1.3f, 5.6f}, {15.9f, 2}, {16.7f, 5}}, true);
        p.lines({{5.8f, 4.5f}, {8, 7.2f}}, false);
        p.lines({{10.6f, 3.3f}, {12.8f, 6}}, false);
        break;
    case Icon::Front: cube(p, 9.5f, 9.5f, 8, true, false, false); break;
    case Icon::Side: cube(p, 9.5f, 9.5f, 8, false, true, false); break;
    case Icon::Quarter: cube(p, 9.5f, 9.5f, 8, true, true, false); break;
    case Icon::Above: cube(p, 9.5f, 9.5f, 8, false, false, true); break;
    case Icon::Back:   // the front, and an arrow that goes round to the other side
        cube(p, 9.5f, 6.8f, 6, true, false, false);
        p.draw->PathEllipticalArcTo(p.at(9.5f, 11.5f), {8.2f * p.scale, 5.6f * p.scale}, 0, kPi * .97f, kPi * .1f);
        p.draw->PathStroke(p.ink, p.wide());
        p.lines({{13.6f, 13.4f}, {17.3f, 12.4f}, {18.6f, 16}}, false);
        break;
    case Icon::Sun:
        p.ring(9.5f, 9.5f, 3.4f);
        for (int i = 0; i < 8; ++i) {
            const float x = std::cos(i * kPi / 4), y = std::sin(i * kPi / 4);
            p.lines({{9.5f + x * 6, 9.5f + y * 6}, {9.5f + x * 8.4f, 9.5f + y * 8.4f}}, false);
        }
        break;
    case Icon::Evening:   // half of it is gone
        p.line(1, 14, 18, 14);
        p.line(5, 17, 14, 17);
        p.arc(9.5f, 14, 4.4f, 180, 360);
        for (int i = 1; i < 4; ++i) {
            const float x = std::cos(i * kPi / 4), y = -std::sin(i * kPi / 4);
            p.lines({{9.5f + x * 7, 14 + y * 7}, {9.5f + x * 9.6f, 14 + y * 9.6f}}, false);
        }
        break;
    case Icon::Overcast:
        p.draw->PathArcTo(p.at(5.2f, 11.8f), 3.7f * p.scale, kPi / 2, kPi * 1.42f);
        p.draw->PathArcTo(p.at(9.4f, 8.2f), 4.6f * p.scale, kPi * 1.08f, kPi * 1.86f);
        p.draw->PathArcTo(p.at(14.6f, 11.9f), 3.6f * p.scale, kPi * 1.45f, kPi * 2.5f);
        p.draw->PathStroke(p.ink, p.wide(), ImDrawFlags_Closed);
        break;
    case Icon::Skeleton:   // a bone
        p.lines({{5.8f, 13.2f}, {13.2f, 5.8f}}, false, 3.6f);
        for (const auto& k : {ImVec2{3.8f, 12.8f}, {6.2f, 15.2f}, {12.8f, 3.8f}, {15.2f, 6.2f}}) p.dot(k.x, k.y, 2.4f);
        break;
    case Icon::Grid:   // a floor
        p.line(6, 5, 13, 5);
        p.line(4, 9, 15, 9, 1.3f);
        p.line(1, 15, 18, 15);
        p.lines({{6, 5}, {1, 15}}, false);
        p.lines({{13, 5}, {18, 15}}, false);
        p.lines({{8.35f, 5}, {6.7f, 15}}, false, 1.3f);
        p.lines({{10.65f, 5}, {12.3f, 15}}, false, 1.3f);
        break;
    case Icon::Person:   // somebody who stands, and how tall: a measure beside him
        p.dot(6.6f, 3.4f, 2.1f);
        p.lines({{3.3f, 11}, {3.9f, 7.4f}, {9.3f, 7.4f}, {9.9f, 11}}, false);
        p.lines({{5, 7.4f}, {5, 17}}, false);
        p.lines({{8.2f, 7.4f}, {8.2f, 17}}, false);
        p.line(15, 2, 15, 17, 1.3f);
        p.line(13, 2, 17, 2, 1.3f);
        p.line(13, 17, 17, 17, 1.3f);
        break;
    case Icon::Cloth:   // it hangs, and its hem waves
        p.line(2, 3, 17, 3);
        p.draw->PathLineTo(p.at(4, 3));
        p.draw->PathBezierQuadraticCurveTo(p.at(4, 10), p.at(2.2f, 15));
        p.draw->PathBezierCubicCurveTo(p.at(5, 18.5f), p.at(6.6f, 14), p.at(9.5f, 15.6f));
        p.draw->PathBezierCubicCurveTo(p.at(12.4f, 17.6f), p.at(14, 13.6f), p.at(16.8f, 15.4f));
        p.draw->PathBezierQuadraticCurveTo(p.at(15, 10), p.at(15, 3));
        p.draw->PathStroke(p.ink, p.wide());
        p.lines({{8, 6.5f}, {7, 12.6f}}, false, 1.3f);
        p.lines({{11.5f, 6.5f}, {12, 12.6f}}, false, 1.3f);
        break;
    case Icon::Follow:   // it is kept in the middle
        p.ring(9.5f, 9.5f, 5.6f);
        p.dot(9.5f, 9.5f, 2);
        for (int i = 0; i < 4; ++i) {
            const float x = static_cast<float>(i == 0) - static_cast<float>(i == 2), y = static_cast<float>(i == 1) - static_cast<float>(i == 3);
            p.lines({{9.5f + x * 5.6f, 9.5f + y * 5.6f}, {9.5f + x * 8.8f, 9.5f + y * 8.8f}}, false);
        }
        break;
    case Icon::Feet:   // the print of one
        p.dot(9.2f, 15.2f, 2.7f);
        p.lines({{9.2f, 15}, {9.4f, 9.6f}}, false, 4.2f);
        p.draw->AddEllipseFilled(p.at(9.6f, 9.4f), {4 * p.scale, 2.9f * p.scale}, p.ink, .3f);
        p.dot(5.6f, 4.6f, 1.75f);
        p.dot(9.2f, 3.7f, 1.3f);
        p.dot(12.1f, 4.4f, 1.15f);
        p.dot(14.4f, 6.2f, 1);
        break;
    case Icon::Way:   // the way that was gone, and where it is now
        p.dot(2.8f, 16, 1.2f);
        p.dot(6.6f, 15.4f, 1.2f);
        p.dot(9, 12.4f, 1.2f);
        p.dot(9.8f, 8.7f, 1.2f);
        p.ring(14, 5, 2.9f);
        break;
    case Icon::Play: p.shape({{5.5f, 3}, {16, 9.5f}, {5.5f, 16}}); break;
    case Icon::Pause:
        for (const float x : {5.f, 11.f}) p.draw->AddRectFilled(p.sharp(x, 3), p.sharp(x + 3, 16), p.ink);
        break;
    case Icon::Speed:
        p.arc(9.5f, 11.5f, 7.5f, 160, 380);
        p.lines({{9.5f, 11.5f}, {13.2f, 7.2f}}, false);
        p.dot(9.5f, 11.5f, 1.7f);
        break;
    case Icon::Sound: case Icon::Muted:
        p.shape({{1.5f, 7}, {4.8f, 7}, {9, 3.4f}, {9, 15.6f}, {4.8f, 12}, {1.5f, 12}});
        if (icon == Icon::Sound) {
            p.arc(9, 9.5f, 3.6f, -45, 45);
            p.arc(9, 9.5f, 7.4f, -48, 48);
        } else {
            p.lines({{12, 7}, {17, 12}}, false);
            p.lines({{17, 7}, {12, 12}}, false);
        }
        break;
    case Icon::Return:
        p.draw->PathLineTo(p.at(3, 7));
        p.draw->PathArcTo(p.at(12, 11.5f), 4.5f * p.scale, -kPi / 2, kPi / 2);
        p.draw->PathLineTo(p.at(6, 16));
        p.draw->PathStroke(p.ink, p.wide());
        p.lines({{6.6f, 3.2f}, {2.8f, 7}, {6.6f, 10.8f}}, false);
        break;
    case Icon::Controls:
        for (int i = 0; i < 3; ++i) {
            const float y = 4.f + i * 5.5f, knob = i == 1 ? 6.f : 12.f;
            p.lines({{2, y}, {knob - 2.2f, y}}, false);
            p.lines({{knob + 2.2f, y}, {17, y}}, false);
            p.ring(knob, y, 2);
        }
        break;
    case Icon::FullScreen:
        for (const float x : {2.f, 17.f})
            for (const float y : {3.f, 16.f}) {
                p.draw->PathLineTo(p.sharp(x < 9 ? x + 5 : x - 5, y));
                p.draw->PathLineTo(p.sharp(x, y));
                p.draw->PathLineTo(p.sharp(x, y < 9 ? y + 4 : y - 4));
                p.draw->PathStroke(p.ink, p.wide());
            }
        break;
    case Icon::Photograph:
        p.lines({{1.6f, 6}, {5.4f, 6}, {7, 3.4f}, {12, 3.4f}, {13.6f, 6}, {17.4f, 6}, {17.4f, 16}, {1.6f, 16}}, true);
        p.ring(9.5f, 10.7f, 3.1f);
        break;
    case Icon::Edit:   // a pencil
        p.lines({{2.6f, 16.4f}, {3.6f, 12.2f}, {13, 2.8f}, {16.2f, 6}, {6.8f, 15.4f}}, true);
        p.lines({{10.7f, 5.1f}, {13.9f, 8.3f}}, false);
        break;
    case Icon::Done: p.lines({{3, 10}, {7.6f, 14.6f}, {16.5f, 4.8f}}, false, 2); break;
    case Icon::Pieces:   // three plates that lie over each other
        p.shape({{9.5f, 1.6f}, {17.5f, 5.8f}, {9.5f, 10}, {1.5f, 5.8f}});
        p.lines({{1.5f, 9.8f}, {9.5f, 14}, {17.5f, 9.8f}}, false);
        p.lines({{1.5f, 13.4f}, {9.5f, 17.6f}, {17.5f, 13.4f}}, false);
        break;
    case Icon::Shown:
        p.arc(9.5f, 15.6f, 10.2f, 217, 323);
        p.arc(9.5f, 3.4f, 10.2f, 37, 143);
        p.dot(9.5f, 9.5f, 2.9f);
        break;
    case Icon::Hidden:   // the lid is down
        p.arc(9.5f, 1.8f, 10.2f, 33, 147);
        for (const auto& [x, y, to_x, to_y] : {std::array{4.6f, 10.6f, 2.9f, 13.6f}, {9.5f, 12, 9.5f, 15.6f}, {14.4f, 10.6f, 16.1f, 13.6f}}) p.lines({{x, y}, {to_x, to_y}}, false);
        break;
    case Icon::Record:   // the red dot of every camera, in the corners of its finder
        for (const float x : {1.6f, 17.4f}) for (const float y : {3.2f, 15.8f}) p.lines({{x + (x < 9 ? 4.2f : -4.2f), y}, {x, y}, {x, y + (y < 9 ? 3.6f : -3.6f)}}, false);
        p.draw->AddCircleFilled(p.at(9.5f, 9.5f), 4.2f * p.scale, IM_COL32(0xe0, 0x3c, 0x31, p.ink >> IM_COL32_A_SHIFT));
        break;
    case Icon::Halt:
        p.ring(9.5f, 9.5f, 7.6f);
        p.draw->AddRectFilled(p.at(6.2f, 6.2f), p.at(12.8f, 12.8f), p.ink, p.scale);
        break;
    case Icon::Folder: p.lines({{2, 16}, {2, 3.5f}, {7.4f, 3.5f}, {9.4f, 6}, {17, 6}, {17, 16}}, true); break;
    case Icon::Creatures:   // a head with horns
        p.lines({{5.4f, 8.2f}, {2.8f, 6.8f}, {2.3f, 2.5f}, {4.8f, 4.6f}, {7.4f, 5.2f}, {11.6f, 5.2f}, {14.2f, 4.6f}, {16.7f, 2.5f}, {16.2f, 6.8f}, {13.6f, 8.2f}}, false);
        p.lines({{5.4f, 8.2f}, {5.8f, 12.6f}, {9.5f, 17.6f}, {13.2f, 12.6f}, {13.6f, 8.2f}}, false);
        p.lines({{7.4f, 9.8f}, {8.6f, 10.8f}}, false);
        p.lines({{11.6f, 9.8f}, {10.4f, 10.8f}}, false);
        break;
    case Icon::Players:
        p.ring(9.5f, 5.6f, 3.4f);
        p.draw->PathLineTo(p.at(2.8f, 17));
        p.draw->PathBezierCubicCurveTo(p.at(2.8f, 9.8f), p.at(16.2f, 9.8f), p.at(16.2f, 17));
        p.draw->PathStroke(p.ink, p.wide());
        break;
    case Icon::Maps:   // folded in three
        p.lines({{1.6f, 4.8f}, {6.8f, 2.6f}, {12.2f, 4.8f}, {17.4f, 2.6f}, {17.4f, 14.2f}, {12.2f, 16.4f}, {6.8f, 14.2f}, {1.6f, 16.4f}}, true);
        p.lines({{6.8f, 2.6f}, {6.8f, 14.2f}}, false, 1.3f);
        p.lines({{12.2f, 4.8f}, {12.2f, 16.4f}}, false, 1.3f);
        break;
    case Icon::Effects:   // sparks
        p.lines({{8, 4.2f}, {9.6f, 8.4f}, {14, 10}, {9.6f, 11.6f}, {8, 15.8f}, {6.4f, 11.6f}, {2.8f, 10}, {6.4f, 8.4f}}, true);
        p.lines({{15.4f, 1.6f}, {15.4f, 6}}, false, 1.3f);
        p.lines({{13.2f, 3.8f}, {17.6f, 3.8f}}, false, 1.3f);
        p.dot(15.6f, 15.6f, 1.2f);
        break;
    case Icon::Items:   // a shield with its cross
        p.lines({{9.5f, 1.8f}, {16.4f, 4.2f}, {16.4f, 9.4f}, {14.2f, 14}, {9.5f, 17.6f}, {4.8f, 14}, {2.6f, 9.4f}, {2.6f, 4.2f}}, true);
        p.lines({{9.5f, 1.8f}, {9.5f, 17.6f}}, false, 1.3f);
        p.lines({{2.6f, 8.4f}, {16.4f, 8.4f}}, false, 1.3f);
        break;
    case Icon::ToSee:   // a sheet of rows: the first is ticked, the others wait
        p.lines({{1.6f, 5}, {3.6f, 7}, {7, 2.8f}}, false);
        p.lines({{10, 5}, {18, 5}}, false);
        p.lines({{2, 11}, {6, 11}}, false);
        p.lines({{10, 11}, {18, 11}}, false);
        p.lines({{2, 16.6f}, {6, 16.6f}}, false);
        p.lines({{10, 16.6f}, {18, 16.6f}}, false);
        break;
    case Icon::Work:   // the beat of what is alive, as in every activity monitor
        p.lines({{1, 10}, {4.8f, 10}, {7.4f, 2.8f}, {11.6f, 16.6f}, {14.2f, 10}, {18, 10}}, false);
        break;
    case Icon::SideBar: case Icon::Below: case Icon::Details:
        p.box(2, 3, 17, 16);
        if (icon == Icon::SideBar) p.draw->AddRectFilled(p.sharp(2, 3), p.sharp(7, 16), p.ink);
        else if (icon == Icon::Below) p.draw->AddRectFilled(p.sharp(2, 11), p.sharp(17, 16), p.ink);
        else p.draw->AddRectFilled(p.sharp(12, 3), p.sharp(17, 16), p.ink);
        break;
    case Icon::Assistant:   // what is said, and a light in it
        p.lines({{2, 3}, {18, 3}, {18, 14}, {10, 14}, {6, 16.5f}, {6, 14}, {2, 14}}, true);
        p.lines({{10, 5}, {11, 7.5f}, {13.5f, 8.5f}, {11, 9.5f}, {10, 12}, {9, 9.5f}, {6.5f, 8.5f}, {9, 7.5f}}, true);
        break;
    case Icon::Count: break;
    }
}

float scale_now() { return ImGui::GetStyle().FontScaleDpi; }

void tip(const Choice& what) {
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled) || !ImGui::BeginTooltip()) return;
    ImGui::TextUnformatted(what.name);
    if (what.more) ImGui::TextDisabled("%s", what.more);
    ImGui::EndTooltip();
}

void over_item(Icon icon, ImU32 ink) {   // in the middle of the item before
    const float scale = scale_now();
    const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    draw_icon(ImGui::GetWindowDrawList(), icon, {std::floor((lo.x + hi.x - kGridSize * scale) / 2), std::floor((lo.y + hi.y - kGridSize * scale) / 2)}, scale, ImGui::GetColorU32(ink));
}

bool pressed(const Choice& what, ImU32 ground, ImU32 ink, bool filled) {
    ImGui::PushID(name_of(what.icon));
    ImGui::PushStyleColor(ImGuiCol_Button, ground);
    if (filled) { ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ground); ImGui::PushStyleColor(ImGuiCol_ButtonActive, ground); }
    const bool now = ImGui::Button("##icon", {std::round(32 * scale_now()), ImGui::GetFrameHeight()});
    ImGui::PopStyleColor(filled ? 3 : 1);
    over_item(what.icon, ink);
    tip(what);
    ImGui::PopID();
    return now;
}

}  // namespace

const char* name_of(Icon icon) {
    static const char* const names[] = {"textured", "clay", "wire", "UV", "render", "cinematic", "front", "three quarters", "side", "back", "above", "sun", "evening", "overcast",
                                        "skeleton", "grid", "person", "cloth", "follow", "feet", "way", "play", "pause", "speed", "sound", "muted",
                                        "back to the view", "controls", "full screen", "take a picture", "change the scene", "done", "pieces", "shown", "hidden", "record", "stop", "open the folder",
                                        "creatures", "players", "maps", "effects", "items", "at work", "to see", "side bar", "below", "details", "assistant"};
    static_assert(std::size(names) == static_cast<std::size_t>(Icon::Count));
    return names[static_cast<int>(icon)];
}

void draw_icon(ImDrawList* draw, Icon icon, ImVec2 at, float scale, ImU32 ink) { paint({draw, at, scale, ink}, icon); }

int icon_segments(const char* id, const Choice* choices, int count, int chosen) {
    int now = -1;
    ImGui::PushID(id);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {1, 0});
    for (int i = 0; i < count; ++i) {
        if (i) ImGui::SameLine();
        const bool on = i == chosen;
        if (pressed(choices[i], on ? kSelected : kPanel, on ? kAccent : kDim, false)) now = i;
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
    return now;
}

bool icon_switch(const Choice& what, bool on) {
    const bool now = pressed(what, on ? kSelected : kPanel, on ? kAccent : kDim, false);
    if (on) {   // as a lamp that is lit: the colour alone is not seen at a glance
        const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        const float s = scale_now(), side = std::round(5 * s);
        ImGui::GetWindowDrawList()->AddRectFilled({lo.x + side, hi.y - std::round(2 * s) - 1}, {hi.x - side, hi.y - 1}, ImGui::GetColorU32(kAccent));
    }
    return now;
}

bool icon_button(const Choice& what, bool first) { return pressed(what, first ? kAccent : kRaised, first ? kInkOnAccent : kInk, first); }

void icon_mark(const Choice& what) {
    ImGui::Dummy({std::round(kGridSize * scale_now()), ImGui::GetFrameHeight()});
    over_item(what.icon, kDim);
    tip(what);
}

BarStyle::BarStyle() { ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {7 * scale_now(), (28 * scale_now() - ImGui::GetFontSize()) / 2}); }
BarStyle::~BarStyle() { ImGui::PopStyleVar(); }

}  // namespace catalog
