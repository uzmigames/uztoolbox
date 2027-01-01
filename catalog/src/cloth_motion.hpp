// The painted map of how a worn cloth moves (owner 2026-12-31: "para pecas de cloth no unreal tem um padrao de mapas de intencidade de movimento que podemos fazer similar
// pro catalog e pra uzengine, assim e possivel editar esse movimento mais facil"). One picture a piece in its own UV, <Piece>_ClothMotion.png, and a .json of the same name
// with what 255 means in each channel (Pipeline/cloth/MOTION.md): R how far a point may go from its place, G how far inward, B how strongly it is pulled back, A how fast a swing dies.
// Here it is read, laid on the cloth of the one who wears it, shown in colours and painted while he moves. Every button is a command too.
#pragma once
#include "arena.hpp"
#include "picture.hpp"
#include "wardrobe.hpp"

#include <imgui.h>

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace catalog {

class ClothMotion {
public:
    struct Scale { float reach = 2.5f, inward = .25f, drive = .25f, damping = 12, ball = .4f; };   // of 255: metres, metres (255 itself: nothing holds it), share in 1/60 s, per second; and the ball behind it, metres
    enum class Brush { Add, Smooth, Set };
    struct Command { const char *name, *takes, *does; };
    static const std::vector<Command>& commands();

    // The set that is worn now. False: it has no map, and nothing is shown.
    bool open(const ArmourSet& outfit);
    bool there() const { return !file_.empty(); }
    // Once a picture: takes the file over when it was saved anew, and lays what changed on the cloth.
    void follow(Dressed& dressed);
    // One line: "view r|g|b|a|off", "brush add|smooth|set", "size CM", "strength 0..1", "value 0..1", "dab X Y Z" (metres, in the pose the set is bound in), "dab U V",
    // "fill", "start", "undo", "save", "reload", "status". Answers what is so now; throws std::runtime_error with a plain sentence.
    std::string command(const std::string& line);
    std::string status() const;

    void panel();                                                                  // the buttons, in the column of the room
    void overlay(const Eye& eye, ImVec2 lo, ImVec2 hi, Dressed& dressed);          // the colours on the cloth as it lies now, and the brush under the mouse
    bool holds_mouse() const { return stroke_; }                                   // the left button paints: the camera stays
    bool shown() const { return view_ >= 0 && there(); }

    const Picture& picture() const { return map_; }
    std::array<float, 4> at_point(std::size_t flap, std::size_t point) const;      // the four values of a point of the cloth, 0 to 1

private:
    void read();
    void bind(const ArmourSet& outfit);
    void lay(Dressed& dressed) const;
    void dab(const Vec3& at, float much);
    void start();                                                                  // the values a soft cloak begins with: held at the top, freer to the hem, calmer at the sides
    void keep();                                                                   // for undo

    std::filesystem::path file_;
    std::filesystem::file_time_type seen_{};
    unsigned long long looked_ = 0;
    Scale scale_;
    Picture map_;
    std::vector<Picture> before_;
    std::vector<Vec3> texel_at_;                                                   // where each texel of the piece lies, in the pose it is bound in
    std::vector<std::uint8_t> texel_on_;
    std::vector<std::vector<std::vector<std::uint32_t>>> of_point_;                // of each cloth, of each point: the texels it reads
    std::vector<std::vector<Vec3>> rest_;
    bool dirty_ = false, unsaved_ = false, stroke_ = false;
    int view_ = -1;                                                                // channel shown, -1: none
    Brush brush_ = Brush::Add;
    float size_ = .12f, strength_ = .5f, value_ = 1;
    std::string said_;
};

}  // namespace catalog
