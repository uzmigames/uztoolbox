#pragma once
#include "agent/pictures.h"
#include "agent/text_page.h"
#include "agent/timeline.h"
#include <string>
#include <vector>

namespace uz::editor {

class App;

/// What the person did with an entry.
struct EntryAction {
    enum class Kind { None, OpenLink, Fork, Rewind, RewindFiles, RewindBoth, StopTask };
    Kind kind = Kind::None;
    /// The link, or the task.
    std::string text;
    size_t index = 0;
};

/// The messages of a conversation: a line at the left with a dot for each step, as in the extension of VS Code.
class EntryView {
public:
    EntryView(App& app, TextPage& page, PictureShelf& pictures) : m_app(app), m_page(page), m_pictures(pictures) {}

    /// False for the conversation of an agent, which nobody can fork or take back.
    bool canGoBack = true;

    /// Draws those in sight. Heights of the others are what they were when they were last drawn.
    EntryAction Draw(std::vector<ChatEntry>& entries, float width, bool isWorking);
    /// Where an entry begins, from the start of the first one.
    static float TopOf(const std::vector<ChatEntry>& entries, size_t index);
    static float HeightOf(const ChatEntry& entry);

private:
    /// The person sees only messages and answers.
    static bool IsHidden(const ChatEntry& entry);
    /// `isEnd` is that of a message, or of the whole answer to one.
    void DrawOne(ChatEntry& entry, float width, size_t index, bool isEnd);
    void DrawPerson(ChatEntry& entry, float width, size_t index);
    void DrawThinking(ChatEntry& entry, float width);
    void DrawRelayed(ChatEntry& entry, float width);
    void DrawTool(ChatEntry& entry, float width);
    void DrawToolTitle(ChatEntry& entry, float width, bool hasBody, bool isOpen);
    void DrawToolBody(ChatEntry& entry, float width);
    void DrawPictures(const std::vector<std::string>& pictures, float width);
    void DrawInOut(ChatEntry& entry, float width, bool isAll);
    void DrawSteps(ChatEntry& entry, float width);
    void DrawAnswers(const ChatEntry& entry, float width);
    /// "12 more lines" under something that is cut, which opens it.
    void DrawMore(ChatEntry& entry, size_t hidden);
    void DrawDot(const ChatEntry& entry, float top) const;
    /// Buttons of a message, while the mouse is over it.
    void DrawPersonTools(const ChatEntry& entry, ImVec2 from, ImVec2 to, size_t index);
    void Prepare(ChatEntry& entry) const;
    void Link(std::string link);

    App& m_app;
    TextPage& m_page;
    PictureShelf& m_pictures;
    EntryAction m_action;
};

/// Files and pictures that go with a message. Returns the one whose X was pressed, or -1.
int DrawAttachments(App& app, PictureShelf& pictures, const std::vector<Attachment>& attachments, float width, bool canRemove);

} // namespace uz::editor
