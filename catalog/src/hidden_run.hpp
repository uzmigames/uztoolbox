// The window loop measured without a window (--hidden-run): what it does phase after phase, and what each of them costs. The loops of both systems ask it before each picture.
#pragma once
#include "app.hpp"

#include <chrono>

namespace catalog {

class HiddenRun {
public:
    HiddenRun(App& app, double seconds, bool tour, std::string clip, std::vector<float> eye, Filming film);
    bool turn(std::uint64_t pictures);   // so many were drawn; false: it is over
    bool unseen() const { return unseen_; }                 // as if the window was minimised
    void end_film(const std::function<void()>& frame);      // waits until it is kept

    static inline bool aside = false;                       // the phases are: playing, stepped aside, playing again

    double model_ready = 0, measured_from = 0;              // seconds since the program was started
    nlohmann::json phases = nlohmann::json::array();

private:
    double since_born() const { return std::chrono::duration<double>(std::chrono::steady_clock::now() - *born_).count(); }
    void begin_phase(const std::string& kind);
    void go_on(double now);

    App& app_;
    double seconds_;
    bool tour_;
    std::string clip_;
    std::vector<float> eye_;
    Filming film_;
    bool films_;
    int phase_ = 0;
    bool unseen_ = false;
    std::vector<const char*> names_{"playing", "idle", "minimised"};   // as long with the clip playing, idle and minimised
    float yaw_ = 0;                                         // where the camera of a film begins
    std::vector<std::pair<std::string, int>> stops_;        // of the last two: what is opened, and the step
    std::size_t stop_ = 0;
    double stop_at_ = 0;
    double cpu_ = 0, phase_start_ = 0;
    std::optional<std::chrono::steady_clock::time_point> born_;   // the phases start when the model is on screen and the helper programs are done
    std::uint64_t phase_pictures_ = 0;
};

}  // namespace catalog
