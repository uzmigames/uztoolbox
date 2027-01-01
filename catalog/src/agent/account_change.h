#pragma once

namespace uz::editor {

class App;
class Assistant;

/// Goes on with another account when Claude Code refuses a message for the limit of the one in use. Only for a person who
/// turned it on, only with the accounts of their list, and once for each refusal, so it never goes around in circles.
class AccountChange {
public:
    void Update(App& app, Assistant& assistant);
    /// The other accounts are being asked how much room they have.
    bool IsLooking() const { return m_lookUntil > 0; }

private:
    /// The refusals that were dealt with, by a change or because no account had room.
    int m_answered = 0;
    double m_lookUntil = 0;
};

} // namespace uz::editor
