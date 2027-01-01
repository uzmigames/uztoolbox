// A door of this window for programs of the same user on this computer: one line of JSON asked, one line answered.
#pragma once
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace catalog {

class Command {   // one line that waits for its answer
public:
    explicit Command(std::string line) : line(std::move(line)) {}
    const std::string line;
    void answer(std::string text);
    std::optional<std::string> wait(double seconds);
    unsigned long long since = 0;        // when the window first looked at it
    int settled = 0;                     // rounds without anything loading
private:
    std::mutex mutex_;
    std::condition_variable arrived_;
    std::optional<std::string> answer_;
};

// "UzCatalog-<process>". Only this user may open it, and not over the network. Each program has a thread of its own; what it asks
// waits until the thread that draws takes it. On Linux it is never open.
class CommandPipe {
public:
    ~CommandPipe();
    bool open(std::function<void()> arrived);   // called on another thread
    std::vector<std::shared_ptr<Command>> take();
    static inline double patience = 120;        // seconds for an answer
private:
    struct Inside;
    std::shared_ptr<Inside> in_;
};

}  // namespace catalog
