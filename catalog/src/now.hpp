// What is being made at this moment (owner 2026-12-24: without a sign of it he is lost): the notes of Pipeline/panel/now.py, one small file for each job in cache/now.
#pragma once
#include "library.hpp"

namespace catalog {

struct Job {
    std::string item, step, what;        // the folder of its creature or map (empty: of another project); the key of the step; in a few words
    std::vector<std::string> pieces;
    double about = 0, since = 0;         // its usual seconds, 0: nobody knows; when it began
    bool waiting = false;                // it stands in a queue
    std::string model;                   // a preview this window is building: of which model of the item
    bool operator==(const Job&) const = default;
};
std::vector<Job> read_jobs(const std::filesystem::path& folder, double now);   // those that still count: the program runs, the time is not over; what waits comes last, else the oldest first
void settle_queue(std::vector<Job>& jobs);         // in that order; a piece that is worked on, or that waits by itself, is not in the great queue as well
std::vector<Job> paints_of(const Library& library, double now);                // the paints uz_paint.py tells about in the list
float share_of(const Job& job, double now);        // elapsed of the usual time, at most .95 until it has ended; 0: nobody knows
std::string elapsed(double seconds);               // 1:12, 2:05:10
std::string step_title(const std::string& key);    // high: High
int step_of(const Listed& model, const std::string& key);                      // its place among the steps; -1: none
bool makes(const Job& job, const std::string& piece);                          // BeamA is the Beam A
std::string pieces_of(const Job& job);             // BeamA, BeamB +3
std::string line_of(const Job& job, double now);   // High: BeamA, 1:12
std::string count_of(const std::vector<Job>& jobs);   // 3 at work, 47 in the queue

struct Change { std::string item, piece, text; double time = 0; };              // "high ready"; piece empty: of the whole creature or map
std::vector<Change> changes_between(const Library& before, const Library& after, double now);

}  // namespace catalog
