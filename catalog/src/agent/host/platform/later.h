#pragma once
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace uz::editor {

/// A result that another thread prepares, so that the window never waits for the network or for a dialog.
/// The work must not use anything that belongs to the window. Closing the editor does not wait for it.
template <typename T>
class Later {
public:
    template <typename Work>
    void Start(Work work) {
        m_slot = std::make_shared<Slot>();
        std::thread([slot = m_slot, work = std::move(work)] {
            T value = work();
            const std::scoped_lock lock(slot->mutex);
            slot->value = std::move(value);
        }).detach();
    }

    bool IsWorking() const { return m_slot != nullptr; }
    /// Forgets the work. Its result goes nowhere.
    void Drop() { m_slot.reset(); }

    /// The result, once, when it is ready.
    std::optional<T> Take() {
        if (!m_slot) return {};
        std::unique_lock lock(m_slot->mutex);
        if (!m_slot->value) return {};
        std::optional<T> value = std::move(m_slot->value);
        lock.unlock();
        m_slot.reset();
        return value;
    }

private:
    struct Slot {
        std::mutex mutex;
        std::optional<T> value;
    };
    std::shared_ptr<Slot> m_slot;
};

} // namespace uz::editor
