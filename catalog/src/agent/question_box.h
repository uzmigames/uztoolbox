#pragma once
#include "agent/conversation.h"
#include "agent/text_page.h"
#include <string>
#include <vector>

namespace uz::editor {

class App;

/// The question of Claude Code in the place of the box where messages are written: may it do this, is the plan good, or
/// something that it wants to know.
class QuestionBox {
public:
    /// Draws the first question that waits. Nothing is drawn when there is none.
    void Draw(App& app, Conversation& tab, float width, bool isWriting);
    /// The choices of now, for the checks.
    std::string State() const;

private:
    struct Choice {
        enum class Kind { Yes, No, Tell };
        Kind kind = Kind::Yes;
        std::string text;
        /// What is allowed from now on with this answer.
        Json rules;
    };
    /// Reads the question again when it is another one.
    void Prepare(const App& app, const Question& question);
    void DrawTitle(App& app, const Conversation& tab, float width);
    void DrawFold(ImVec2 corner);
    void DrawDetail(float width);
    /// Rows with a number, chosen by mouse, number or arrows. Returns the one that was pressed, or -1.
    int DrawChoices(Question& question, float width);
    bool DrawTell(Question& question, int number, float width);
    void DrawPermission(App& app, Conversation& tab, float width);

    /// The question with options, which can have more than one part.
    void DrawAsked(Conversation& tab, float width);
    void DrawParts(Question& question, const Json& parts);
    /// Returns if the part is answered now.
    bool DrawOptions(Question& question, const Json& part, float width);
    static bool IsAnswered(const Question& question, size_t part);
    static Json AnswerOf(const Question& question, const Json& parts);

    std::string m_shown;
    double m_since = 0;
    bool m_isOnField = false;
    /// The person writes the next message, in the field under the question, and the keys are for it.
    bool m_isWriting = false;
    /// Only its title, so that the messages behind it can be read.
    bool m_isFolded = false;

    std::string m_title;
    std::string m_link;
    std::string m_folder;
    std::string m_detail;
    std::string m_warning;
    std::vector<DiffLine> m_diff;
    std::vector<std::string> m_lines;
    std::vector<std::vector<Token>> m_tokens;
    std::vector<Choice> m_choices;
    TextPage m_page;
    /// Height of what it is about, which is known after the first frame.
    float m_detailHeight = 0;
};

} // namespace uz::editor
