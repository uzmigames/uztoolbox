#include "agent/accounts.h"
#include "platform/files.h"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <format>

namespace uz::editor {
namespace {

namespace fs = std::filesystem;

constexpr const char* kOwnFolder = ".claude";
constexpr const char* kOtherFolders = ".claude-accounts";

bool IsFolder(const fs::path& folder) {
    std::error_code problem;
    return !folder.empty() && fs::is_directory(folder, problem);
}

bool IsSame(const fs::path& a, const fs::path& b) {
    std::error_code problem;
    return a == b || (!a.empty() && !b.empty() && fs::equivalent(a, b, problem));
}

/// The folder that the program that opened the editor uses.
fs::path GivenFolder() {
    const wchar_t* given = _wgetenv(L"CLAUDE_CONFIG_DIR");
    return given ? fs::path(given) : fs::path();
}

/// Letters that a folder can have.
std::string FolderName(const std::string& name) {
    std::string folder;
    for (const char letter : name)
        if (static_cast<unsigned char>(letter) >= ' ' && !std::string_view("<>:\"/\\|?*").contains(letter)) folder += letter;
    while (folder.ends_with('.') || folder.ends_with(' ')) folder.pop_back();
    return folder;
}

std::string Joined(std::initializer_list<std::string> parts) {
    std::string text;
    for (const std::string& part : parts)
        if (!part.empty()) text += (text.empty() ? "" : ", ") + part;
    return text;
}

tm LocalTime(int64_t time) {
    tm local{};
    const time_t value = time;
    localtime_s(&local, &value);
    return local;
}

} // namespace

// ─── Time ───────────────────────────────────────────────────────────────────

int64_t Now() { return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

std::string ClockText(int64_t time) {
    constexpr const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    const tm then = LocalTime(time), now = LocalTime(Now());
    const std::string clock = std::format("{:02}:{:02}", then.tm_hour, then.tm_min);
    if (then.tm_yday == now.tm_yday && then.tm_year == now.tm_year) return clock;
    if (std::abs(time - Now()) < 6 * 24 * 3600) return std::format("{} {}", kDays[then.tm_wday], clock);
    return std::format("{:04}-{:02}-{:02} {}", then.tm_year + 1900, then.tm_mon + 1, then.tm_mday, clock);
}

int64_t TimeOf(const std::string& text) {
    int year = 0, hour = 0, minute = 0, second = 0;
    unsigned month = 0, day = 0;
    if (std::sscanf(text.c_str(), "%d-%u-%uT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6) return 0;
    const std::chrono::year_month_day date{std::chrono::year(year), std::chrono::month(month), std::chrono::day(day)};
    if (!date.ok()) return 0;
    int64_t time = std::chrono::sys_days(date).time_since_epoch().count() * int64_t{86400} + hour * 3600 + minute * 60 + second;
    int zoneHours = 0, zoneMinutes = 0;
    if (const size_t zone = text.find_first_of("+-", 19); zone != std::string::npos && std::sscanf(text.c_str() + zone + 1, "%d:%d", &zoneHours, &zoneMinutes) == 2)
        time += (text[zone] == '-' ? 1 : -1) * (zoneHours * 3600 + zoneMinutes * 60);
    return time;
}

std::string AgoText(int64_t time) {
    const int64_t seconds = Now() - time;
    if (seconds < 60) return "now";
    if (seconds < 3600) return std::format("{}m", seconds / 60);
    if (seconds < 86400) return std::format("{}h", seconds / 3600);
    return std::format("{}d", seconds / 86400);
}

std::string LimitName(const std::string& kind) {
    constexpr std::pair<std::string_view, const char*> kNames[] = {{"five_hour", "Session, 5 hours"}, {"seven_day", "Week"}, {"seven_day_opus", "Week, Opus"}, {"seven_day_sonnet", "Week, Sonnet"}, {"overage", "Extra usage"}};
    const auto known = std::ranges::find(kNames, std::string_view(kind), &std::pair<std::string_view, const char*>::first);
    return known == std::end(kNames) ? kind : known->second;
}

// ─── One account ────────────────────────────────────────────────────────────

std::string Account::Id() const { return PathText(folder); }

const AccountLimit* Account::Fullest(int64_t now) const {
    const AccountLimit* fullest = nullptr;
    for (const AccountLimit& limit : limits)
        if ((!limit.returns || limit.returns > now) && (!fullest || limit.used > fullest->used)) fullest = &limit;
    return fullest;
}

int64_t Account::FullUntil(int64_t now) const {
    int64_t until = 0;
    for (const AccountLimit& limit : limits)
        if (limit.used >= 1 && limit.returns > now) until = std::max(until, limit.returns);
    return until;
}

// ─── The list ───────────────────────────────────────────────────────────────

void Accounts::Open(const fs::path& home, bool isOwnHome, const Json& saved) {
    m_home = home, m_isOwnHome = isOwnHome;
    m_all.clear(), m_inUse = 0;
    for (const Json& each : PartOf(saved, "accounts")) {
        Add(PathFrom(TextOf(each, "folder")), TextOf(each, "name"));
        m_all.back()->isOn = PartOf(each, "on").is_null() || FlagOf(each, "on");
    }
    if (m_all.empty()) {
        const fs::path given = isOwnHome ? GivenFolder() : fs::path();
        const bool isOwn = given.empty() || IsSame(given, home / kOwnFolder);
        Add(isOwn ? (isOwnHome || home.empty() ? fs::path() : home / kOwnFolder) : given, isOwn ? "Claude Code" : PathText(given.filename()));
    }
    if (const Account* used = Find(TextOf(saved, "account"))) Use(*used);
    isAutomatic = FlagOf(saved, "automatic");
}

Json Accounts::Saved() const {
    Json list = Json::array();
    for (const auto& account : m_all) list.push_back({{"name", account->name}, {"folder", account->Id()}, {"on", account->isOn}});
    return {{"accounts", std::move(list)}, {"account", InUse().Id()}, {"automatic", isAutomatic}};
}

Account* Accounts::Find(const std::string& id) const {
    const auto found = std::ranges::find_if(m_all, [&](const auto& account) { return account->Id() == id; });
    return found == m_all.end() ? nullptr : found->get();
}

void Accounts::Use(const Account& account) {
    const auto found = std::ranges::find_if(m_all, [&](const auto& each) { return each.get() == &account; });
    if (found != m_all.end()) m_inUse = static_cast<size_t>(found - m_all.begin());
}

fs::path Accounts::FolderOf(const Account& account) const {
    return !account.folder.empty() ? account.folder : m_home.empty() ? fs::path() : m_home / kOwnFolder;
}

std::vector<fs::path> Accounts::Offers() const {
    if (m_home.empty()) return {};
    std::vector<fs::path> folders = {m_home / kOwnFolder};
    if (m_isOwnHome) folders.push_back(GivenFolder());
    std::error_code problem;
    for (const fs::directory_entry& entry : fs::directory_iterator(m_home / kOtherFolders, problem)) folders.push_back(entry.path());
    std::vector<fs::path> offers;
    for (const fs::path& folder : folders) {
        const bool isKnown = std::ranges::any_of(m_all, [&](const auto& account) { return IsSame(FolderOf(*account), folder); }) || std::ranges::any_of(offers, [&](const fs::path& other) { return IsSame(other, folder); });
        if (!isKnown && IsFolder(folder)) offers.push_back(folder);
    }
    return offers;
}

void Accounts::Add(const fs::path& folder, std::string name) {
    auto account = std::make_unique<Account>();
    const bool isOwn = m_isOwnHome && IsSame(folder, m_home / kOwnFolder);
    account->folder = isOwn ? fs::path() : folder;
    account->name = !name.empty() ? std::move(name) : folder.empty() || isOwn ? "Claude Code" : PathText(folder.filename());
    m_all.push_back(std::move(account));
}

std::string Accounts::AddNew(const std::string& name) {
    const std::string folder = FolderName(name);
    if (folder.empty()) return "The account needs a name";
    if (m_home.empty()) return "The catalogue has no folder for the accounts";
    const fs::path path = m_home / kOtherFolders / PathFrom(folder);
    if (std::ranges::any_of(m_all, [&](const auto& account) { return IsSame(account->folder, path); })) return folder + " is in the list already";
    std::error_code problem;
    fs::create_directories(path, problem);
    if (problem) return "The folder of the account was not made: " + problem.message();
    Add(path, name);
    return "";
}

void Accounts::Forget(const Account& account) {
    if (m_all.size() < 2) return;
    const std::string used = &account == &InUse() ? "" : InUse().Id();
    const bool wasUsed = &account == &InUse();
    std::erase_if(m_all, [&](const auto& each) { return each.get() == &account; });
    m_inUse = 0;
    if (const Account* same = wasUsed ? nullptr : Find(used)) Use(*same);
}

void Accounts::Move(size_t from, size_t to) {
    if (from >= m_all.size() || to >= m_all.size()) return;
    const Account& used = InUse();
    std::swap(m_all[from], m_all[to]);
    Use(used);
}

// ─── What Claude Code says about them ───────────────────────────────────────

void Accounts::AskStatus(Account& account) {
    if (m_program.empty() || account.isAskingStatus) return;
    account.isAskingStatus = uz::editor::AskStatus(account.status, m_program, account.folder);
    if (!account.isAskingStatus) account.state = Account::State::Failed, account.detail = "Claude Code could not be started";
}

void Accounts::ReadStatus(Account& account) {
    std::string text;
    // It ended, so everything that it said is there already, in as many reads as it takes.
    for (std::vector<std::string> lines = account.status.ReadLines(); !lines.empty(); lines = account.status.ReadLines())
        for (const std::string& line : lines) text += line + "\n";
    account.status.Kill();
    account.isAskingStatus = false;
    const Json said = Json::parse(text, nullptr, false);
    if (!said.is_object()) return account.state = Account::State::Failed, void(account.detail = "Claude Code did not tell who this is");
    account.state = FlagOf(said, "loggedIn") ? Account::State::In : Account::State::Out;
    account.detail = account.state == Account::State::Out ? "" : Joined({TextOf(said, "email"), TextOf(said, "orgName"), TextOf(said, "subscriptionType")});
}

void Accounts::AskUsage(Account& account) {
    if (m_program.empty() || account.isAskingUsage) return;
    ClaudeStart start;
    start.program = m_program, start.account = account.folder, start.folder = FolderOf(account), start.asksOnly = true;
    if (!IsFolder(start.folder) || !account.usage.Start(start).empty()) return;
    account.isAskingUsage = true;
    account.usage.Ask({{"subtype", "initialize"}, {"hooks", nullptr}}, [this, &account](const Json& answer, const std::string&) {
        if (&account == &InUse()) abilities = answer;
        const Json& who = PartOf(answer, "account");
        if (const std::string text = Joined({TextOf(who, "email"), TextOf(who, "organization"), TextOf(who, "subscriptionType")}); !text.empty()) account.detail = text;
    });
    account.usage.Ask({{"subtype", "get_usage"}}, [&account](const Json& answer, const std::string&) {
        TakeUsage(account, answer);
        account.isAskingUsage = false;
    });
}

void Accounts::TakeUsage(Account& account, const Json& usage) {
    const Json& all = PartOf(usage, "rate_limits");
    if (!all.is_object()) return;
    account.limits.clear();
    for (const auto& [kind, limit] : all.items())
        if (PartOf(limit, "utilization").is_number()) account.limits.push_back({kind, NumberOf(limit, "utilization") / 100, TimeOf(TextOf(limit, "resets_at"))});
    for (const Json& limit : PartOf(all, "model_scoped"))
        if (PartOf(limit, "utilization").is_number()) account.limits.push_back({"Week, " + TextOf(limit, "display_name"), NumberOf(limit, "utilization") / 100, TimeOf(TextOf(limit, "resets_at"))});
    account.limitsRead = Now();
}

void Accounts::TakeLimit(Account& account, const Json& info) {
    const std::string kind = TextOf(info, "rateLimitType"), status = TextOf(info, "status");
    if (kind.empty()) return;
    auto limit = std::ranges::find(account.limits, kind, &AccountLimit::kind);
    if (limit == account.limits.end()) limit = account.limits.insert(limit, {kind, 0, 0});
    limit->returns = static_cast<int64_t>(NumberOf(info, "resetsAt", static_cast<double>(limit->returns)));
    limit->used = status == "rejected" ? 1 : std::min(NumberOf(info, "utilization", std::min(limit->used, 0.99)), 0.99);
    account.limitsRead = Now();
}

void Accounts::TakeRefusal(Account& account) {
    account.isSpent = true;
    account.spentUntil = account.FullUntil(Now());
    ++m_refusals;
}

void Accounts::Login(Account& account, bool isLogin) {
    if (m_program.empty() || account.isLoggingIn) return;
    account.isLoggingIn = OpenLogin(account.login, m_program, account.folder, isLogin);
    if (!account.isLoggingIn) account.state = Account::State::Failed, account.detail = "The login of Claude Code could not be opened";
}

void Accounts::Update(const fs::path& program) {
    m_program = program;
    for (const auto& account : m_all) {
        if (account->isAskingStatus && !account->status.IsRunning()) ReadStatus(*account);
        if (account->isAskingUsage) {
            const bool isAlive = account->usage.IsRunning();
            account->usage.Read();
            if (!isAlive) account->isAskingUsage = false;
        }
        if (!account->isAskingUsage && account->usage.IsRunning()) account->usage.End();
        if (account->isLoggingIn && !account->login.IsRunning()) {
            account->isLoggingIn = false;
            account->limits.clear(), account->limitsRead = 0;
            account->isSpent = false;
            AskStatus(*account);
        }
        if (!account->isSpent) continue;
        if (!account->spentUntil) account->spentUntil = account->FullUntil(Now()); // told only after the refusal
        else if (account->spentUntil <= Now()) account->isSpent = false;
    }
}

bool Accounts::IsBusy() const {
    return std::ranges::any_of(m_all, [](const auto& account) { return account->IsBusy() || account->isLoggingIn; });
}

std::vector<Account*> Accounts::WithRoom(const Account& other) const {
    std::vector<Account*> rested;
    for (const auto& account : m_all)
        if (account.get() != &other && account->isOn && account->state != Account::State::Out && !account->FullUntil(Now())) rested.push_back(account.get());
    return rested;
}

const Account* Accounts::Roomiest() const {
    const auto used = [](const Account& account) {
        const AccountLimit* fullest = account.Fullest(Now());
        return fullest ? fullest->used : account.limitsRead ? 0.0 : 2.0; // over any that told
    };
    const Account* roomiest = nullptr;
    for (const Account* account : WithRoom(InUse()))
        if (account->state == Account::State::In && !account->isAskingStatus && !account->isSpent && (!roomiest || used(*account) < used(*roomiest))) roomiest = account;
    return roomiest;
}

int64_t Accounts::FirstReturn() const {
    int64_t first = 0;
    for (const auto& account : m_all) {
        if ((!account->isOn && account.get() != &InUse()) || account->state == Account::State::Out) continue;
        const int64_t until = account->FullUntil(Now());
        if (!until) return 0;
        first = first ? std::min(first, until) : until;
    }
    return first;
}

} // namespace uz::editor
