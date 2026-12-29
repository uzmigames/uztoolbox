// What a creature that is being made has to show: its newest pictures, the shape of its hologram, and what is done to it now. Pipeline/panel/making.py of Assets3D writes a file for each,
// cache/making/<id>.json; the contract is Docs/analysis/atelier/01-data.md there.
#pragma once
#include "library.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace catalog {

struct Making {
    struct Pic : Shot { double time = 0; std::string step; };   // path: under the project folder
    std::string step, line;    // the key of the step; what is made, in a few words
    double line_at = 0;
    bool sure = false;         // it runs: a note or a job says so. Otherwise it is only the newest thing that was written
    std::vector<Pic> pictures; // the newest first
    std::string holo, holo_key, holo_step;   // the GLB, under the project folder; its key is another one when its content is
};

std::filesystem::path making_file(const std::filesystem::path& cache, const std::string& id);
std::optional<Making> read_making(const std::filesystem::path& file);   // none: there is no such file, or it cannot be read

}
