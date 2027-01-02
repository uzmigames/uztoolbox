#include "agent/assistant.h"
#include "agent/composer.h"
#include "agent/assistant_view.h"
#include "agent/elsewhere.h"
#include "app/app.h"
#include "platform/files.h"
#include "platform/host.h"
#include "settings/settings.h"
#include "ui/widgets.h"
#include <algorithm>
#include <cctype>
#include <format>
#include <stdexcept>
#include <imgui.h>

namespace uz::editor {
namespace {

namespace fs = std::filesystem;

constexpr const char* kStoreFile = "assistant.json";
constexpr double kSaveEvery = 1;
constexpr size_t kMostClosed = 10;
/// Files of a project with which Claude Code runs programs by itself.
constexpr const char* kTrusted[] = {".claude/settings.json", ".claude/settings.local.json", ".mcp.json"};

std::string KeyOf(const fs::path& folder) {
    std::string key = PathText(folder.lexically_normal());
    while (key.size() > 3 && key.ends_with('/')) key.pop_back();
    return key;
}

bool IsSameFolder(const fs::path& a, const fs::path& b) { return KeyOf(a) == KeyOf(b); }

} // namespace

Assistant::Assistant() : m_view(std::make_unique<AssistantView>()) {}

Assistant::~Assistant() {
    if (m_isOpen) Save();
}

void Assistant::Open(const App& app, const AssistantPlaces& places) {
    m_places = places;
    m_project = app.info->folder;
    FindProgram();
    shared.server = m_places.server;
    ReadStore(app);
    m_isOpen = true;
}

void Assistant::FindProgram() {
    shared.program = m_places.hasNone ? fs::path() : m_places.program.empty() ? ClaudeLink::Find() : m_places.program;
    shared.accounts.Update(shared.program);
}

// ─── What the editor remembers ──────────────────────────────────────────────

void Assistant::ReadStore(const App&) {
    if (!m_places.store.empty())
        if (Json read = Json::parse(ReadFile(m_places.store / kStoreFile), nullptr, false); read.is_object()) m_store = std::move(read);
    GetSettings().Read(PartOf(m_store, "settings"));
    shared.accounts.Open(m_places.home, m_places.isOwnHome, m_store);
    m_accounts = shared.accounts.Saved();
    for (const Json& folder : PartOf(m_store, "trusted"))
        if (folder.is_string()) m_trusted.insert(folder.get<std::string>());
    TakeModels(m_store); // Claude Code takes seconds to tell them again
    if (const Json& notes = PartOf(m_store, "conversations"); notes.is_object())
        for (const auto& [session, note] : notes.items()) m_notes[session] = {TextOf(note, "name"), FlagOf(note, "archived"), FlagOf(note, "replaced")};
    const Json& open = PartOf(PartOf(m_store, "projects"), KeyOf(m_project).c_str());
    for (const Json& saved : PartOf(open, "open")) {
        const fs::path folder = PathFrom(TextOf(saved, "folder"));
        Conversation& restored = New(folder.empty() ? NewFolder() : folder);
        restored.Restore(saved);
        restored.GoOnAfterCut();
        if (Active().IsNew() && Active().draft.IsEmpty()) m_tabs.pop_back(); // its file is gone
        m_active = m_tabs.empty() ? 0 : m_tabs.size() - 1;
    }
    if (m_tabs.empty()) New();
    m_active = std::min(static_cast<size_t>(NumberOf(open, "active")), m_tabs.size() - 1);
}

void Assistant::TakeModels(const Json& answer) {
    std::vector<ModelChoice> models = ModelsFrom(answer);
    if (models.empty()) return;
    shared.models = std::move(models), m_models = PartOf(answer, "models");
}

void Assistant::Save() {
    if (m_places.store.empty()) return;
    const fs::path file = m_places.store / kStoreFile;
    // Another window of the editor writes the same file, so only what changed here goes over what is there.
    const std::string there = ReadFile(file);
    if (std::error_code none; there.empty() && fs::exists(file, none) && fs::file_size(file, none) > 0) return; // it could not be read, and what others keep is in it
    Json store = Json::parse(there, nullptr, false);
    if (!store.is_object()) store = Json::object();
    Json accounts = shared.accounts.Saved();
    if (accounts != m_accounts || !store.contains("accounts")) store["accounts"] = accounts["accounts"], store["account"] = accounts["account"], store["automatic"] = accounts["automatic"];
    m_accounts = std::move(accounts);
    for (const Json& folder : PartOf(store, "trusted"))
        if (folder.is_string()) m_trusted.insert(folder.get<std::string>());
    store["trusted"] = m_trusted;
    store["settings"] = GetSettings().Kept();
    if (!m_models.is_null()) store["models"] = m_models;
    for (const std::string& session : std::exchange(m_noted, {})) {
        const Note& note = m_notes[session];
        store["conversations"][session] = {{"name", note.name}, {"archived", note.isArchived}, {"replaced", note.isReplaced}};
    }
    Json open = Json::array();
    for (const auto& tab : m_tabs) {
        if (tab->IsNew() && tab->draft.IsEmpty()) continue;
        Json saved = tab->Saved();
        saved["folder"] = PathText(tab->Folder());
        open.push_back(std::move(saved));
    }
    store["projects"][KeyOf(m_project)] = {{"active", m_active}, {"open", std::move(open)}};
    // Not what this window wrote before: another one can have written over it since then.
    if (const std::string text = JsonText(store); text != there) WriteWhole(file, text);
}

Assistant::Note& Assistant::NoteOf(const std::string& session) {
    m_noted.insert(session);
    shared.hasChanged = true;
    return m_notes[session];
}

// ─── A frame ────────────────────────────────────────────────────────────────

void Assistant::Update(App& app) {
    if (!m_isOpen) return;
    shared.accounts.Update(shared.program);
    if (shared.accounts.IsBusy()) app.host.Wake();
    if (!shared.accounts.abilities.is_null()) TakeModels(std::exchange(shared.accounts.abilities, nullptr));
    for (const auto& tab : m_tabs) tab->Update(app);
    m_change.Update(app, *this);
    FollowNews(app);
    if (std::optional<std::vector<Past>> found = m_looking.Take()) {
        m_history = std::move(*found);
        std::erase_if(m_history, [&](const Past& past) { return m_notes.contains(past.conversation.session) && m_notes[past.conversation.session].isReplaced; });
        for (Past& past : m_history) {
            const auto note = m_notes.find(past.conversation.session);
            if (note == m_notes.end()) continue;
            past.isArchived = note->second.isArchived;
            if (!note->second.name.empty()) past.conversation.title = note->second.name;
        }
    }
    const double now = ImGui::GetTime();
    if (now < m_nextSave) return;
    m_nextSave = now + kSaveEvery;
    Save(); // it writes only when something is different, also a letter in a draft
}

void Assistant::FollowNews(App& app) {
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        Conversation& tab = *m_tabs[i];
        for (const std::string& session : tab.Earlier())
            if (!m_notes[session].isReplaced) NoteOf(session).isReplaced = true;
        Watched& watched = m_watched[&tab];
        const bool isAsking = !tab.Questions().empty(), isSeen = IsSeen() && i == m_active;
        const bool isWorking = tab.IsWorking() || (tab.IsBlocked() && m_change.IsLooking()); // it may go on by itself
        const std::string name = tab.Title().empty() ? "The conversation" : "\"" + tab.Title() + "\"";
        const bool asks = isAsking && !watched.wasAsking, ends = watched.wasWorking && !isWorking;
        if ((asks || ends) && GetSettings().On("agent.call")) app.host.CallPerson();
        if (!isSeen && asks) app.Notify(LogLevel::Warning, "Agent", name + " needs an answer from you");
        if (!isSeen && ends) app.Notify(tab.CanContinue() ? LogLevel::Warning : LogLevel::Info, "Agent", name + (tab.CanContinue() ? " stopped with a problem" : " is done"));
        if (isSeen) tab.hasNews = false;
        watched = {isWorking, isAsking};
    }
}

void Assistant::Draw(App& app) {
    // Nothing starts for a person who never opens the panel.
    if (!std::exchange(m_hasAsked, true)) shared.accounts.AskStatus(shared.accounts.InUse());
    // The names of the models are there before the first message, which costs nothing of the account.
    if (shared.accounts.InUse().state == Account::State::In && !std::exchange(m_hasAskedModels, true)) shared.accounts.AskUsage(shared.accounts.InUse());
    m_drawnFrame = ImGui::GetFrameCount();
    m_view->Draw(app, *this);
}

// ─── Where it is seen ───────────────────────────────────────────────────────

bool Assistant::IsSeen() const { return ImGui::GetFrameCount() - m_drawnFrame <= 1; }

void Assistant::Toggle(App& app) {
    if (app.panels.agent && !IsSeen()) return Focus(app);
    app.panels.agent = !app.panels.agent;
    wantsFocus = app.panels.agent;
}

void Assistant::Focus(App& app) {
    app.panels.agent = true;
    wantsFocus = true;
}

void Assistant::Propose(App& app, const std::string& text) {
    std::string& draft = Active().draft.text;
    draft += (draft.empty() || draft.ends_with('\n') ? "" : "\n") + text;
    Focus(app);
}

bool Assistant::TakeDropped(App& app, const std::vector<fs::path>& files) {
    if (!m_isOpen || !m_view->IsOver(ImGui::GetMousePos())) return false;
    m_view->Attach(app, *this, files);
    return true;
}

// ─── Conversations ──────────────────────────────────────────────────────────

fs::path Assistant::NewFolder() const { return m_project; }

std::vector<fs::path> Assistant::Folders() const { return {m_project}; }

void Assistant::Show(size_t index) {
    if (index < m_tabs.size()) m_active = index;
}

Conversation& Assistant::New(const fs::path& folder) {
    const Settings& settings = GetSettings();
    auto tab = std::make_unique<Conversation>(shared, folder);
    const auto mode = std::min(static_cast<size_t>(settings.Choice("agent.permission")), AgentModes().size() - 1);
    tab->SetMode(AgentModes()[mode].id);
    tab->SetModel(settings.Text("agent.model"));
    if (const int effort = settings.Choice("agent.effort"); effort > 0) tab->SetEffort(settings.Text("agent.effort"));
    m_tabs.push_back(std::move(tab));
    m_active = m_tabs.size() - 1;
    return Active();
}

void Assistant::Close(size_t index) {
    if (index >= m_tabs.size()) return;
    if (!m_tabs[index]->IsNew()) {
        Json saved = m_tabs[index]->Saved();
        saved["folder"] = PathText(m_tabs[index]->Folder());
        m_closed.push_back(std::move(saved));
        if (m_closed.size() > kMostClosed) m_closed.erase(m_closed.begin());
    }
    m_watched.erase(m_tabs[index].get());
    m_view->Forget(*m_tabs[index]);
    m_tabs.erase(m_tabs.begin() + static_cast<std::ptrdiff_t>(index));
    if (m_active > index || (m_active == index && m_active == m_tabs.size())) m_active = m_active ? m_active - 1 : 0;
    if (m_tabs.empty()) New();
    shared.hasChanged = true;
}

void Assistant::Reopen() {
    if (m_closed.empty()) return;
    const Json saved = std::move(m_closed.back());
    m_closed.pop_back();
    New(PathFrom(TextOf(saved, "folder"))).Restore(saved);
}

bool Assistant::Open(const PastConversation& past, const fs::path& folder) {
    const auto open = std::ranges::find_if(m_tabs, [&](const auto& tab) { return tab->Session() == past.session; });
    if (open != m_tabs.end()) return Show(static_cast<size_t>(open - m_tabs.begin())), true;
    if (IsOpenElsewhere(past.session)) return false;
    if (Active().IsNew() && Active().draft.IsEmpty()) Close(m_active); // an empty tab gives its place
    if (!(m_tabs.size() == 1 && Active().IsNew() && Active().draft.IsEmpty() && IsSameFolder(Active().Folder(), folder))) New(folder);
    Active().Open(past);
    return true;
}

bool Assistant::IsOpenElsewhere(const std::string& session) const { return shared.elsewhere.Has(AllFolders(), session); }

void Assistant::Fork(size_t entry) {
    m_tabs.insert(m_tabs.begin() + static_cast<std::ptrdiff_t>(m_active) + 1, Active().ForkAt(entry));
    ++m_active;
    wantsFocus = true;
}

// ─── The ones of before ─────────────────────────────────────────────────────

AccountFolders Assistant::AllFolders() const {
    AccountFolders folders;
    for (const auto& account : shared.accounts.All())
        if (fs::path folder = shared.accounts.FolderOf(*account); !folder.empty()) folders.emplace_back(account->Id(), std::move(folder));
    return folders;
}

void Assistant::LookAtHistory() {
    if (m_looking.IsWorking()) return;
    m_looking.Start([accounts = AllFolders(), folders = Folders()] {
        std::vector<Past> all;
        for (const fs::path& folder : folders)
            for (PastConversation& each : ListConversations(accounts, folder)) all.push_back({std::move(each), folder, false});
        std::ranges::stable_sort(all, std::greater(), [](const Past& past) { return past.conversation.time; });
        return all;
    });
}

void Assistant::Archive(const std::string& session, bool isArchived) {
    NoteOf(session).isArchived = isArchived;
    for (Past& past : m_history)
        if (past.conversation.session == session) past.isArchived = isArchived;
}

void Assistant::Rename(const std::string& session, const std::string& title) {
    NoteOf(session).name = title;
    for (Past& past : m_history)
        if (past.conversation.session == session) past.conversation.title = title;
    for (const auto& tab : m_tabs)
        if (tab->Session() == session) tab->Rename(title);
}

// ─── What the person asks ───────────────────────────────────────────────────

std::string Assistant::Seen(App& app) const { return GetSettings().On("agent.attach") && app.seen ? app.seen() : std::string(); }

void Assistant::Send(App& app) {
    Conversation& tab = Active();
    if (tab.draft.IsEmpty() || !HasProgram()) return;
    if (MustAskTrust(tab)) return; // the panel shows the question
    Draft draft = std::exchange(tab.draft, {});
    draft.seen = Seen(app);
    showsEnd = true;
    tab.Say(app, std::move(draft));
}

bool Assistant::MustAskTrust(const Conversation& conversation) const {
    // The project of this catalogue is the one of the person, and its rules and hooks run in every session of it.
    if (IsSameFolder(conversation.Folder(), m_project) || m_trusted.contains(KeyOf(conversation.Folder()))) return false;
    std::error_code problem;
    return std::ranges::any_of(kTrusted, [&](const char* file) { return fs::exists(conversation.Folder() / file, problem); });
}

void Assistant::Trust(const fs::path& folder) {
    m_trusted.insert(KeyOf(folder));
    shared.hasChanged = true;
}

// ─── Accounts ───────────────────────────────────────────────────────────────

void Assistant::UseAccount(App& app, const Account& account, bool now, const std::string& why) {
    shared.accounts.Use(account);
    shared.hasChanged = true;
    shared.accountNews = why.empty() ? "The account is " + account.name + " now" : why;
    app.Log(LogLevel::Info, "Agent", why.empty() ? "The person chose the account " + account.name : why);
    for (const auto& tab : m_tabs) tab->FollowAccount(app, now);
}

std::string Assistant::State() const {
    if (!m_isOpen) return "\"agentTabs\":0";
    using Kind = ChatEntry::Kind;
    const Conversation& tab = Active();
    const auto list = [](const auto& items, auto name) {
        std::string text;
        for (const auto& item : items)
            if (const std::string each = name(item); !each.empty()) text += (text.empty() ? "" : ",") + each;
        return "[" + text + "]";
    };
    const std::vector<ChatEntry>& entries = tab.Lines().Entries();
    const auto last = std::ranges::find_if(entries.rbegin(), entries.rend(), [](const ChatEntry& entry) { return entry.kind != Kind::Tool && entry.kind != Kind::Thinking; });
    constexpr const char* kTools[] = {"writing", "working", "asking", "done", "failed", "refused"};
    constexpr const char* kAccounts[] = {"unknown", "in", "out", "failed"};
    constexpr const char* kKinds[] = {"person", "text", "thinking", "tool", "local", "notice", "problem", "relayed"};
    std::string text = std::format("\"agentTabs\":{},\"agentActive\":{},\"agentMessages\":{},\"agentWaiting\":{},\"agentAnswering\":{},\"agentLast\":{},\"agentTitle\":{},\"agentSession\":{}", m_tabs.size(), m_active,
                                   entries.size(), tab.Questions().size(), tab.IsWorking(), Quoted(last == entries.rend() ? "" : last->text), Quoted(tab.Title()), Quoted(tab.Session()));
    text += std::format(",\"agentMode\":{},\"agentModel\":{},\"agentEffort\":{},\"agentBlocked\":{},\"agentLeaving\":{},\"agentDraft\":{},\"agentQueue\":{},\"agentContext\":{:.0f},\"agentTodos\":{}", Quoted(tab.Mode()),
                        Quoted(tab.Model()), Quoted(tab.Effort()), tab.IsBlocked(), tab.WillLeave(), Quoted(tab.draft.text), tab.Queue().size(), tab.Context().Share() * 100, tab.Lines().Todos().size());
    text += ",\"agentModels\":" + list(shared.models, [](const ModelChoice& model) { return Quoted(model.name); }) + ",\"agentModelShown\":" + Quoted(Composer::ModelName(*this)) + ",\"agentProgram\":" + Quoted(PathText(shared.program));
    text += ",\"agentRunning\":" + list(tab.Lines().Agents(), [&](const RunningAgent& agent) { return Quoted(agent.name + ": " + agent.doing); });
    text += ",\"agentSteps\":" + list(entries, [&](const ChatEntry& entry) { return entry.kind == Kind::Tool ? Quoted(entry.tool.name + " " + kTools[static_cast<int>(entry.tool.state)]) : std::string(); });
    text += ",\"agentLines\":" + list(entries, [&](const ChatEntry& entry) { return entry.kind == Kind::Tool ? std::string() : Quoted(std::string(kKinds[static_cast<int>(entry.kind)]) + ": " + entry.text); });
    text += ",\"agentAccount\":" + Quoted(shared.accounts.InUse().name) + ",\"agentAutomatic\":" + (shared.accounts.isAutomatic ? "true" : "false");
    text += ",\"agentAccounts\":" + list(shared.accounts.All(), [&](const auto& account) { return Quoted(account->name + " " + kAccounts[static_cast<int>(account->state)] + (account->FullUntil(Now()) ? " full" : "") + (account->isOn ? "" : " off")); });
    text += ",\"agentLimits\":" + std::to_string(std::ranges::count_if(shared.accounts.All(), [](const auto& account) { return account->limitsRead != 0; }));
    text += ",\"agentHistory\":" + list(m_history, [](const Past& past) { return past.isArchived ? std::string() : Quoted(past.conversation.title); });
    text += ",\"agentWorkingTabs\":" + std::to_string(std::ranges::count_if(m_tabs, [](const auto& each) { return each->IsWorking(); }));
    text += std::format(",\"agentSeen\":{},\"agentUnread\":{}", IsSeen(), std::ranges::count_if(m_tabs, [](const auto& each) { return each->hasNews; }));
    return text + "," + m_view->State();
}

} // namespace uz::editor
