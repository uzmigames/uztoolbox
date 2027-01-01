#pragma once
#include <cstddef>
#include <string>

namespace uz::editor {

class App;
class Assistant;

/// The conversations of before, in a list that opens over the panel: search, open, rename and archive.
class HistoryList {
public:
    /// Opens it in the next frame, and reads the list again.
    void Open(Assistant& assistant);
    /// Draws it when it is open, with its top right corner here.
    void Draw(App& app, Assistant& assistant, float right, float top, float width);

private:
    /// Returns if the row was pressed.
    bool DrawRow(Assistant& assistant, size_t index, bool isMarked, float width);
    void DrawRename(Assistant& assistant, size_t index, float width);

    bool m_opens = false;
    std::string m_query;
    size_t m_marked = 0;
    bool m_showsArchived = false;
    std::string m_renamed;
    std::string m_name;
    bool m_wantsName = false;
};

} // namespace uz::editor
