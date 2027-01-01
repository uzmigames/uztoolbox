#pragma once
#include "agent/claude_link.h"
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace uz::editor {

/// Part of what an account may use, as Claude Code tells it.
struct AccountLimit {
    /// Name of Claude Code, such as "five_hour".
    std::string kind;
    /// From 0 to 1.
    double used = 0;
    /// Seconds since 1970 when it starts again, 0 when nobody said.
    int64_t returns = 0;
};

/// A login of Claude Code: a folder that belongs to that program, and what the program says about it. The editor never
/// reads what is inside, except the conversations.
struct Account {
    enum class State { Unknown, In, Out, Failed };

    /// Folder for CLAUDE_CONFIG_DIR. Empty is the one that Claude Code uses by itself.
    std::filesystem::path folder;
    std::string name;
    /// Offered when a limit ends.
    bool isOn = true;

    State state = State::Unknown;
    /// Who it is and with which plan, or what went wrong.
    std::string detail;
    std::vector<AccountLimit> limits;
    /// When the limits were read, in seconds since 1970. 0 is never.
    int64_t limitsRead = 0;
    /// Claude Code refused a message for a limit, and that limit did not return yet.
    bool isSpent = false;
    /// When it returns, 0 while nobody said.
    int64_t spentUntil = 0;

    ChildProcess status;
    ChildProcess login;
    ClaudeLink usage;
    bool isAskingStatus = false;
    bool isAskingUsage = false;
    bool isLoggingIn = false;

    /// Name of it in the file of the editor.
    std::string Id() const;
    bool IsBusy() const { return isAskingStatus || isAskingUsage; }
    /// The fullest limit that did not return yet, null when none was told.
    const AccountLimit* Fullest(int64_t now) const;
    /// When it can be used again, 0 when it can now.
    int64_t FullUntil(int64_t now) const;
};

/// The accounts of the person, in the order that they chose. One is in use for all the conversations. The person changes it,
/// or lets the editor do that when a limit ends.
class Accounts {
public:
    /// `home` is the folder of the person, where the accounts are looked for. In a check it is another one, or none.
    void Open(const std::filesystem::path& home, bool isOwnHome, const Json& saved);
    Json Saved() const;
    /// Reads what the processes said. `program` is Claude Code.
    void Update(const std::filesystem::path& program);
    bool IsBusy() const;

    const std::vector<std::unique_ptr<Account>>& All() const { return m_all; }
    Account& InUse() { return *m_all[m_inUse]; }
    const Account& InUse() const { return *m_all[m_inUse]; }
    Account* Find(const std::string& id) const;
    /// Changes each time that the person uses another one.
    void Use(const Account& account);
    /// Folder with what Claude Code keeps of this account, empty in a check without one.
    std::filesystem::path FolderOf(const Account& account) const;

    /// What Claude Code answered to "initialize" for the account in use, null until it was asked.
    Json abilities;

    /// Folders that look like accounts and are not in the list.
    std::vector<std::filesystem::path> Offers() const;
    void Add(const std::filesystem::path& folder, std::string name);
    /// Makes the folder of another account. Returns what went wrong.
    std::string AddNew(const std::string& name);
    /// Takes it out of the list. Its folder stays as it is.
    void Forget(const Account& account);
    void Move(size_t from, size_t to);

    void AskStatus(Account& account);
    void AskUsage(Account& account);
    void Login(Account& account, bool isLogin);
    /// What an answer told about the limits of its account.
    void TakeLimit(Account& account, const Json& info);
    /// The same for the answer to get_usage.
    static void TakeUsage(Account& account, const Json& usage);

    /// Claude Code did not answer a message because a limit of this account ended.
    void TakeRefusal(Account& account);
    /// How many times that happened since the editor started.
    int Refusals() const { return m_refusals; }

    /// The others that are on and are not full, in order.
    std::vector<Account*> WithRoom(const Account& other) const;
    /// The one with the most room of the others that are on, logged in and not spent, null when there is none. Those that
    /// did not tell their limits come last.
    const Account* Roomiest() const;
    /// When the first of all can be used again, 0 when one can now.
    int64_t FirstReturn() const;

    /// The person wants the conversations to go on with another account by themselves when a limit ends.
    bool isAutomatic = false;

private:
    void ReadStatus(Account& account);

    std::filesystem::path m_home;
    bool m_isOwnHome = false;
    std::filesystem::path m_program;
    std::vector<std::unique_ptr<Account>> m_all;
    size_t m_inUse = 0;
    int m_refusals = 0;
};

/// Seconds since 1970.
int64_t Now();
/// "15:45", or "Fri 15:45" when it is not today.
std::string ClockText(int64_t time);
/// "2026-12-26T22:33:13.079Z" as seconds since 1970, 0 when it is something else.
int64_t TimeOf(const std::string& text);
/// "now", "12m", "3h", "5d" since then.
std::string AgoText(int64_t time);
/// Name of a limit for people, such as "Session" or "Week".
std::string LimitName(const std::string& kind);

} // namespace uz::editor
