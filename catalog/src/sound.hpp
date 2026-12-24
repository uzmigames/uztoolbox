// The sounds of a creature's clips, played in time with them. Which sound starts when is written beside the sounds, in
// Audios/sounds.json of the creature's folder (Pipeline/audio/level.py):
//   {"clips": {"attack_bite": [{"sound": "bite", "takes": [{"file": "bite-1.wav", "start": 0.6}, {"file": "bite-2.wav", "start": 0.7}]}],
//              "idle": [{"sound": "breath", "loop": true, "takes": [{"file": "breath-1.wav", "start": 0}]}]}}
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace catalog {

struct Take { std::string file; float start = 0; };   // start: second of the clip
struct Cue {                                          // one moment of a clip, and the files that take turns at it
    std::string sound;
    bool loop = false;                                // it goes on as long as the clip is open, over its end
    std::vector<Take> takes;
};
using Cues = std::map<std::string, std::vector<Cue>>;   // by clip
Cues read_cues(const std::filesystem::path& file);      // throws std::runtime_error

struct Wave { int rate = 0, channels = 0; std::vector<std::int16_t> samples; };
Wave read_wave(const std::filesystem::path& file);      // 16-bit PCM; throws std::runtime_error

class Sounds {
public:
    Sounds();
    ~Sounds();                                     // silent before the files go
    void open(const std::filesystem::path& folder);   // of the creature; one without sounds is empty
    void refresh();                                   // sounds.json or a file was made again
    bool empty() const { return cues_.empty(); }
    const std::vector<Cue>& of(const std::string& clip) const;
    // The clip went on from one second to another (past its end: from its start again): what lies between starts now.
    void play(const std::string& clip, float from, float to, bool past_the_end, float speed);
    void hush();                                      // at rest: nothing sounds, and the sound card is let go
    void set_volume(float volume);                    // 0 to 1; 0 is off
    float volume() const { return volume_; }
    void without_device() { device_ = false; }        // everything but the sound itself, for windowless runs
    const std::vector<std::string>& started() const { return started_; }   // files, since the clip was opened
    std::uint64_t heard() const;                      // samples the card has taken from what plays now
    const std::string& problem() const { return problem_; }

private:
    struct Card;
    void start(const Cue& cue, std::size_t at, float speed);
    const Wave* wave(const std::string& file);
    std::filesystem::path folder_;
    std::filesystem::file_time_type read_{};
    Cues cues_;
    std::map<std::string, std::unique_ptr<Wave>> waves_;   // read when a clip needs them
    std::size_t round_ = 0;                                // how often a clip began: which take is next
    std::unique_ptr<Card> card_;
    bool device_ = true;
    float volume_ = .8f;
    std::string clip_, problem_;
    std::vector<std::string> started_;
};

}  // namespace catalog
