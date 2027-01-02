#pragma once
#include "picture.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace catalog {

// A paint while it is being made, read from its work folder (Pipeline/creature/uz_paint.py, publish): progress/<n>/ has the maps of a version and progress.json what of it is done; its colour map is
// written last, so a version with one is complete. The older ones are kept small in progress/steps/<n>/.
struct PaintFolder {   // Listed::paints
    std::string folder, set;   // from the root of the project; the texture set, which is the name of its material
    bool operator==(const PaintFolder&) const = default;
};

struct PaintVersion {
    int number = 0;
    std::filesystem::path folder, kept;   // as it was written, and as it is kept; one of them may be empty
    double time = 0;                        // seconds, of its colour map
    std::vector<std::string> done;          // the materials that are painted
    int total = 0;
    bool whole = false;                     // it came from the export, not from a look at the paint in between
    bool operator==(const PaintVersion&) const = default;
    bool finished() const { return whole || (total > 0 && static_cast<int>(done.size()) >= total); }
};

struct PaintState {
    std::string set;
    std::vector<PaintVersion> versions;     // oldest first
    std::vector<std::string> materials;     // all of them, in the order they are painted
    std::string now;                        // being painted; empty: none
    std::vector<std::string> waiting;       // painted, and not in a version yet
    bool exporting = false;                 // those are laid on the model; without any: the finished maps are written
    double told = 0;                        // when that was written
    bool operator==(const PaintState&) const = default;
};

PaintState read_paint(const std::filesystem::path& folder, const std::string& set);
std::string paint_doing(const PaintState& paint, double now);   // "Belly, 0:45": what is done at it in this minute, and for how long; empty: nobody is at it

// The preview that is open has its own maps and is newer than the paint: it takes over when its finished maps are written and it was made after them, or when nobody has been at it for a while.
bool paint_gives_way(const PaintState& paint, double preview_time, bool preview_painted, double now);

struct PaintMoment { int set = 0, version = 0; double time = 0; bool operator==(const PaintMoment&) const = default; };   // into the states and their versions
std::vector<PaintMoment> paint_moments(const std::vector<PaintState>& sets);                  // of all sets, by time
std::vector<int> paint_at(const std::vector<PaintMoment>& moments, int at, std::size_t sets); // which version of each set is the newest one then; -1: none yet

struct PaintPictures {
    Picture base, normal, orm, glow, fresh;   // without pixels: there is none. fresh: white where the colour is another one than in the version before
    float share = 0;                          // of the sheet that is fresh
};
PaintPictures load_paint(const PaintVersion& version, const std::string& set, const PaintVersion* before);   // throws std::runtime_error

// The steps of something that is being made, and which of them is seen: the newest one as it comes, or one of before. Of a paint, and of a sculpture.
class Timeline {
public:
    void grow(int count);           // so many steps there are now; what follows the newest goes on to it
    void go(int at);                // to that one, and stays there
    void live();                    // to the newest, and follows
    void play();                    // on from here, from the start when it is the last; at the end it follows
    void pause();
    bool tick(double seconds);      // true: another step is seen
    int count() const { return count_; }
    int at() const { return at_; }              // -1: there is none
    bool following() const { return follows_; }
    bool playing() const { return playing_; }
    double wait() const { return left_; }       // seconds until the next step while it plays
    double pace = 1.1;                          // seconds for each step

private:
    int count_ = 0, at_ = -1;
    bool follows_ = true, playing_ = false;
    double left_ = 0;
};

float fresh_light(double seconds);   // how bright what is new stands out so long after it came, 0 to 1; 0 from fresh_seconds on
inline constexpr double fresh_seconds = 1.2;

}  // namespace catalog
