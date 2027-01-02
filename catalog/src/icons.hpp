// The pictures on the buttons round the model: one family, drawn as lines on a grid of 20 units, so that they are sharp at every scaling of the screen.
#pragma once
#include <imgui.h>

namespace catalog {

enum class Icon {
    Textured, Clay, Wire, Uv, Render, Cinematic,    // how the model is seen
    Front, Quarter, Side, Back, Above,              // from where: a cube with the face that is seen filled
    Sun, Evening, Overcast,
    Skeleton, Grid, Person, Cloth, Follow, Feet, Way,       // what is shown with it
    Play, Pause, Speed, Sound, Muted,
    Return, Controls, FullScreen, Photograph, Edit, Done,
    Pieces, Shown, Hidden,                          // what the model is made of; the eye of one of them, open and closed
    Record, Halt, Folder,                           // a film of what is seen
    Creatures, Players, Maps, Effects, Items, Work, ToSee,        // the bar of activities
    SideBar, Below, Details,                        // the blocks of the window, the one that is meant filled
    Assistant,
    Count
};
const char* name_of(Icon icon);

void draw_icon(ImDrawList* draw, Icon icon, ImVec2 at, float scale, ImU32 ink);   // `at`: its upper left corner; it is 20 * scale wide and high

struct Choice {
    Icon icon;
    const char* name;            // the first line of its tip
    const char* more = nullptr;  // the second
};
int icon_segments(const char* id, const Choice* choices, int count, int chosen);   // joined buttons of which one is chosen; returns the one pressed, or -1
bool icon_switch(const Choice& what, bool on);                                     // true: pressed
bool icon_button(const Choice& what, bool first = false);                          // first: what one comes here to do, in the accent colour
void icon_mark(const Choice& what);                                                // no button: it says what the slider beside it is for

class BarStyle {   // a bar over or under the model: everything in it is 28 units high, enough to be hit
public:
    BarStyle();
    ~BarStyle();
    BarStyle(const BarStyle&) = delete;
    BarStyle& operator=(const BarStyle&) = delete;
};

}  // namespace catalog
