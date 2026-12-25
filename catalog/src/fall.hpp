// When the program falls, it leaves a log (Pipeline/panel/cache/crash): what it fell on, where, what was open and what it did last. No fall is silent.
// What has fallen writes only what it can without asking for memory, by a thread that has waited for it since the start. A second process of the same program then keeps a small dump, reads the names
// of the functions from the symbols (UzCatalog.pdb), and opens the window again. What neither of them could write is told at the next start.
#pragma once
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace uz { class IRHIDevice; }

namespace catalog::fall {

// ---- in the program that may fall. Before watch() all of it does nothing, or is only kept in memory
void watch(const std::filesystem::path& root, const char* run, bool window);   // once. run: how it was started, part of the name of the log. window: somebody looks at it, it is opened again
void over();                                             // the program ends as it should
void here(const char* name);                             // the name of this thread, and room to write when its stack is full; name: it stays
void note(_Printf_format_string_ const char* format, ...);   // what the program does now: the last ones are in the log
void now_open(const std::string& model, const char* tab, const char* more);   // to go on there after a fall
void card_of(uz::IRHIDevice* device);                    // null: it is gone
void card_used(std::uint64_t bytes);                     // of the video card, by this program
void card(HRESULT hr, const char* doing);                // a call to the card has failed: a lost or a full card gets a log of its own, at most once a minute, and the program goes on
bool caught(const char* why);                            // an exception has ended the program: true, when it is in a log and will be told

[[noreturn]] void test(const std::string& kind);         // falls: memory, terminate, throw, purecall, parameter, stack, heap; "card" is logged and ends well

// ---- in the one that reads
std::optional<std::filesystem::path> reader();           // this process was started for that: the log, finished; what fell is gone
void finish(const std::filesystem::path& log, DWORD process = 0, DWORD thread = 0, std::uint64_t pointers = 0);
bool opens_again(const std::filesystem::path& log);      // the last fall is more than a minute away
void tell(const std::filesystem::path& log);             // a small message, for when no window says it

struct Told { std::string when, what, where; std::filesystem::path log; };
Told told(const std::filesystem::path& log);
std::optional<Told> untold(const std::filesystem::path& folder);   // the last fall of the window, until it was seen()
void seen(const std::filesystem::path& log);
void after_a_hard_end(const std::filesystem::path& folder);        // watch() calls it: the last window ended without a word, and Windows has a dump of it

}  // namespace catalog::fall
