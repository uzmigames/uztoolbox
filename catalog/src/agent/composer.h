#pragma once
#include "agent/mentions.h"
#include "agent/pictures.h"
#include <imgui.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ImGuiInputTextCallbackData;

namespace uz::editor {

class App;
class Assistant;
class Conversation;

/// What the panel does by itself. The other commands go to Claude Code as they were written.
enum class ChatCommand {
    None,
    AttachFile,
    AttachFolder,
    Mention,
    Clear,
    History,
    Rewind,
    Fork,
    Rename,
    Copy,
    Export,
    Aside,
    Model,
    Effort,
    Mode,
    Accounts,
    Servers,
    Context,
    FocusView,
    Trust,
    Center,
    Settings,
};

/// The box where a message is written: files and pictures, "/" and "@", the model, the mode and the queue.
class Composer {
public:
    struct Asked {
        ChatCommand command = ChatCommand::None;
        std::string text;
    };
    /// Draws it at the cursor. Returns what the person asked besides sending a message.
    /// While `hasQuestion`, the keyboard belongs to the question over it, until the person goes to the field.
    Asked Draw(App& app, Assistant& assistant, PictureShelf& pictures, float width, bool hasQuestion);
    /// Files that were dropped on the panel.
    void Attach(App& app, Assistant& assistant, const std::vector<std::filesystem::path>& files);
    /// Puts "/" or "@" in the message, which opens its list.
    void OpenList(Assistant& assistant, const char* start);
    /// Puts the keyboard in the field at the next frame.
    void Focus() { m_wantsFocus = true; }
    bool HasList() const { return m_hasList; }
    /// The person is writing in the field.
    bool IsActive() const { return m_isActive; }
    /// Opens the menu of the model or of the mode in the next frame.
    void OpenModel() { m_opensModel = true; }
    void OpenMode() { m_opensMode = true; }
    /// The model that answers, also when it is the one that Claude Code chooses.
    static std::string ModelName(const Assistant& assistant);
    /// Names in the list, for the checks.
    std::string State() const;

private:
    struct Item {
        const char* icon = "";
        std::string name;
        std::string detail;
        /// Title over the first one of a group.
        std::string group;
        ChatCommand command = ChatCommand::None;
        /// Words that take the place of what was written.
        std::string text;
        std::optional<Attachment> attachment;
    };
    struct Edit {
        int from = 0;
        int to = 0;
        std::string text;
    };
    static int Callback(ImGuiInputTextCallbackData* data);

    Asked Send(App& app, Assistant& assistant);
    /// The word under the cursor when it begins with "/" or "@".
    std::string_view WordAtCursor(const std::string& text) const;
    void FillList(App& app, Assistant& assistant);
    std::vector<Item> SlashItems(const Assistant& assistant, std::string_view query) const;
    Asked Choose(Assistant& assistant, const Item& item);
    Asked DrawList(Assistant& assistant, float left, float bottom, float width);
    Asked DrawField(App& app, Assistant& assistant, float width, bool hasQuestion);
    Asked DrawFooter(App& app, Assistant& assistant, ImVec2 corner, float width);
    void DrawQueue(Assistant& assistant, float width);
    /// `corner` is the left end of the top of the box.
    void DrawModelMenu(Assistant& assistant, ImVec2 corner, float width);
    /// `corner` is where its right end at the bottom is.
    void DrawModeMenu(Assistant& assistant, ImVec2 corner);
    void DrawEffort(Assistant& assistant, const char* image, float textSize);
    static std::string EffortName(const Conversation& tab);
    static const char* ModeIcon(const std::string& mode);
    void DrawContext(Assistant& assistant, Asked& asked);
    void HandlePaste(App& app, Assistant& assistant);
    void Change(std::string& text, Edit edit);

    MentionFiles m_files;
    std::vector<Item> m_items;
    /// The search that the list answers, to make it again only when it changes.
    std::string m_query;
    size_t m_known = 0;
    size_t m_marked = 0;
    bool m_hasList = false;
    bool m_isRefused = false;
    bool m_scrolls = false;
    bool m_opensModel = false;
    bool m_opensMode = false;
    int m_cursor = 0;
    std::optional<Edit> m_edit;
    bool m_isActive = false;
    /// The field, and the text that it had, to see when somebody else changed it.
    unsigned m_field = 0;
    std::string m_text;
    /// Something else wrote in the message while the person was not there, and they go on after it.
    bool m_goesToEnd = false;
    bool m_wantsFocus = false;
    bool m_hadQuestion = false;
    bool m_dropsTab = false;
    Later<std::vector<std::filesystem::path>> m_picked;
    Later<std::filesystem::path> m_pickedFolder;
};

} // namespace uz::editor
