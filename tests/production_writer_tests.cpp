// Tests of the native production writer (lock, hash-chain append, one-writer migration, backup, rollback) on
// temporary copies of the synthetic RunCase fixtures in Toolbox/tests/production (never a creature history).
// The byte and acceptance parity against run.py itself is proven by tests/production/writer_parity.py, which drives
// this executable's --cli mode on temporary RunCase folders.
// Usage: production_writer_tests <Toolbox/tests/production>
//        production_writer_tests --cli <command> ROOT LOG [--option value]...   (production_cli: the product's own
//        runner command line, so the parity harness exercises exactly the code the CLI runs)
#include "uzasset/assembly.hpp"
#include "uzasset/production_inspect.hpp"
#include "uzasset/production_writer.hpp"

#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace uzasset::production;
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Ordered = nlohmann::ordered_json;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
    if (!ok) {
        ++failures;
        std::cerr << "FAIL: " << what << '\n';
    }
}

std::string read(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void write(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

const char* kLog = "Creatures/Undead/Ghoul/Project/production.json";
const char* kUtc = "2026-10-22T09:30:00+00:00";
const LockOptions kFast{3, 1, 600};

struct Scratch {
    fs::path dir;
    explicit Scratch(const fs::path& fixture) {
        std::random_device rd;
        dir = fs::temp_directory_path() / ("uzasset-writer-" + std::to_string(rd()) + std::to_string(rd()));
        fs::create_directories(dir);
        fs::copy(fixture, dir, fs::copy_options::recursive);
        fs::remove(dir / "expected.json");
    }
    ~Scratch() {
        std::error_code ec;
        fs::remove_all(dir, ec);
    }
    fs::path log() const { return dir / kLog; }
};

template <class Error, class F>
bool throws(F&& f, const std::string& needle = {}) {
    try {
        f();
    } catch (const Error& e) {
        return needle.empty() || std::string(e.what()).find(needle) != std::string::npos;
    } catch (const std::exception& e) {
        std::cerr << "  unexpected " << e.what() << '\n';
        return false;
    }
    return false;
}

// What run.py's append would write after `event` (a legacy writer appending behind the native writer's back).
void legacy_append(const fs::path& log, const std::string& action) {
    Ordered data = Ordered::parse(read(log));
    Ordered& events = data["events"];
    Ordered e = {{"seq", events.size()}, {"utc", "2026-10-22T09:00:00+00:00"}, {"action", action},
                 {"piece", nullptr}, {"stage", nullptr}, {"data", Ordered::object()}, {"prev", events.back()["hash"]}};
    e["hash"] = event_hash(Json::parse(e.dump()));
    events.push_back(e);
    write(log, production_file_text(data));
}

PendingEvent note(const char* text) {
    return {"astra", nullptr, nullptr, Ordered{{"note", text}, {"z", 1}, {"a", 0.1}}};
}

void test_file_text_round_trip(const fs::path& fixtures) {
    int compared = 0;
    for (const auto& entry : fs::directory_iterator(fixtures)) {
        if (!entry.is_directory() || !fs::exists(entry.path() / "expected.json") || entry.path().filename() == "hand_edit")
            continue;
        std::string bytes = read(entry.path() / kLog);
#ifndef _WIN32
        std::erase(bytes, '\r');   // the fixtures were written on Windows; Python writes "\n" here
#endif
        check(production_file_text(Ordered::parse(bytes)) == bytes,
              entry.path().filename().string() + ": native file text equals run.py's bytes");
        ++compared;
    }
    check(compared >= 9, "round trip covered every run.py-written fixture log");
}

void test_one_writer_and_append(const fs::path& fixtures) {
    Scratch s(fixtures / "exact_acceptance");
    const std::string before = read(s.log());
    check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "not migrated"),
          "an unmigrated log refuses native appends (run.py is its only writer)");
    check(read(s.log()) == before, "a refused append writes nothing");

    const Json manifest = backup(s.dir, kLog, "Backups/b1", kFast);
    check(read(s.dir / "Backups/b1/production.json") == before, "backup copies the exact bytes");
    check(throws<WriterBlocked>([&] { backup(s.dir, kLog, "Backups/b1", kFast); }, "never overwritten"),
          "an existing backup folder is refused");
    const Json record = migrate(s.dir, kLog, "Backups/b1", kFast);
    check(record["head"] == manifest["head"] && record["writer"] == "uzasset-native", "migration records the head");
    check(throws<WriterBlocked>([&] { migrate(s.dir, kLog, "Backups/b1", kFast); }, "already migrated"),
          "a second migration is refused");

    const Json appended = detail::append_events(s.dir, kLog, {note("first"), note("second")}, "2026-10-22T09:30:00.987654+00:00", kFast);
    check(appended.size() == 2 && appended[0]["utc"] == "2026-10-22T09:30:00+00:00",
          "events carry isoformat(timespec='seconds')");
    const Ordered data = Ordered::parse(read(s.log()));
    const Ordered& last = data["events"].back();
    std::vector<std::string> keys;
    for (const auto& [key, value] : last.items()) keys.push_back(key);
    check(keys == std::vector<std::string>{"seq", "utc", "action", "piece", "stage", "data", "prev", "hash"},
          "event keys in run.py's order");
    check(read(s.log()) == production_file_text(data), "the written log is the run.py file text of its data");
    check(!fs::exists(s.log().replace_extension(".lock")) && !fs::exists(s.log().replace_extension(".tmp")),
          "lock and temporary removed after the write");
    const Json report = inspect(s.dir, kLog, kUtc);
    check(report["integrity_errors"].empty(), "the native-appended chain replays without integrity errors");

    // A legacy write behind the native writer is detected: dual writers are refused.
    legacy_append(s.log(), "astra");
    check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "dual writers"),
          "an append after another writer moved the head is refused");
    check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/other", kFast); }, "another backup"),
          "rollback with a backup the record does not name is refused");
    const Json rolled = rollback(s.dir, kLog, "Backups/b1", kFast);
    check(rolled["events_since_backup"] == 3 && rolled["legacy_appended_after_native"] == true,
          "rollback keeps every event (no attempt or time is returned) and reports the legacy write");
    check(!fs::exists(writer_record_path(s.dir, kLog)), "rollback removes the writer record");
    check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "not migrated"),
          "after rollback the native writer refuses again");
    check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/b1", kFast); }, "not migrated"),
          "a second rollback is refused");
}

// A handle on the ownership lease as the other writer (run.py, root side) opens it: shared or exclusive.
struct HeldLease {
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    HeldLease(const fs::path& path, bool exclusive) {
        handle = CreateFileW(path.c_str(), exclusive ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ, exclusive ? 0 : FILE_SHARE_READ,
                             nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    HeldLease(const HeldLease&) = delete;
    HeldLease& operator=(const HeldLease&) = delete;
    ~HeldLease() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    bool held() const { return handle != INVALID_HANDLE_VALUE; }
#else
    int fd = -1;
    HeldLease(const fs::path& path, bool exclusive) {
        fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0 && ::flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0) {
            ::close(fd);
            fd = -1;
        }
    }
    HeldLease(const HeldLease&) = delete;
    HeldLease& operator=(const HeldLease&) = delete;
    ~HeldLease() {
        if (fd >= 0) ::close(fd);
    }
    bool held() const { return fd >= 0; }
#endif
};

void test_lock(const fs::path& fixtures) {
    Scratch s(fixtures / "sequence_review_checkpoint");
    backup(s.dir, kLog, "Backups/b", kFast);
    migrate(s.dir, kLog, "Backups/b", kFast);
    const fs::path lock = fs::path(s.log()).replace_extension(".lock");
    write(lock, "");
    const std::string before = read(s.log());
    check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "locked"),
          "a held lock (concurrent writer) refuses the append");
    check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/b", kFast); }, "locked"),
          "a held lock refuses the rollback");
    check(read(s.log()) == before && fs::exists(lock), "the held lock and the log are untouched");
    fs::last_write_time(lock, fs::file_time_type::clock::now() - std::chrono::seconds(700));
    detail::append_events(s.dir, kLog, {note("after stale lock")}, kUtc, kFast);
    check(!fs::exists(lock) && read(s.log()) != before, "a lock older than 600 s is removed as run.py removes it");
#ifndef _WIN32
    {   // Windows refuses to remove an open file by itself
        write(lock, "");
        HeldLease paused(lock, true);   // another native runner, stopped while it holds its lock
        fs::last_write_time(lock, fs::file_time_type::clock::now() - std::chrono::seconds(700));
        const std::string held = read(s.log());
        check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "locked"),
              "an old lock that a running command still holds refuses the append");
        check(fs::exists(lock) && read(s.log()) == held, "the old held lock and the log are untouched");
    }
    fs::remove(lock);
#endif
}

void test_refusals(const fs::path& fixtures) {
    {   // stale backup: the log moved on between backup and migration
        Scratch s(fixtures / "late_result");
        backup(s.dir, kLog, "Backups/b", kFast);
        legacy_append(s.log(), "astra");
        check(throws<WriterBlocked>([&] { migrate(s.dir, kLog, "Backups/b", kFast); }, "stale backup"),
              "a stale backup refuses the migration");
        check(!fs::exists(writer_record_path(s.dir, kLog)), "a refused migration writes no record");
    }
    {   // tampered backup
        Scratch s(fixtures / "late_result");
        backup(s.dir, kLog, "Backups/b", kFast);
        write(s.dir / "Backups/b/production.json", read(s.dir / "Backups/b/production.json") + " ");
        check(throws<WriterBlocked>([&] { migrate(s.dir, kLog, "Backups/b", kFast); }, "tampered"),
              "a backup that no longer matches its manifest is refused");
    }
    {   // hand edit: the run.py hand-edit fixture and a one-byte change of a valid log
        Scratch s(fixtures / "hand_edit");
        check(throws<WriterInvalid>([&] { backup(s.dir, kLog, "Backups/b", kFast); }, "edited by hand"),
              "the hand-edited fixture is refused for backup");
        Scratch t(fixtures / "nonrestart_grants");
        backup(t.dir, kLog, "Backups/b", kFast);
        migrate(t.dir, kLog, "Backups/b", kFast);
        std::string text = read(t.log());
        const std::size_t at = text.find("\"utc\": \"2026");
        text[at + 9] = text[at + 9] == '1' ? '2' : '1';
        write(t.log(), text);
        check(throws<WriterInvalid>([&] { detail::append_events(t.dir, kLog, {note("x")}, kUtc, kFast); }, "edited by hand"),
              "a hand-edited migrated log refuses the append");
        check(throws<WriterInvalid>([&] { rollback(t.dir, kLog, "Backups/b", kFast); }, "edited by hand"),
              "a hand-edited migrated log refuses the rollback");
        check(throws<WriterInvalid>([&] { native_verify(t.dir, kLog, kUtc, kFast); }, "edited by hand"),
              "a hand-edited migrated log refuses verify");
    }
    {   // rollback against a backup that is not a prefix of the log
        Scratch s(fixtures / "late_result");
        Scratch other(fixtures / "stale_artifact");
        backup(s.dir, kLog, "Backups/b", kFast);
        migrate(s.dir, kLog, "Backups/b", kFast);
        // the foreign log with a manifest consistent with its bytes: the refusal must come from the prefix check
        const std::string foreign = read(other.log());
        write(s.dir / "Backups/b/production.json", foreign);
        Ordered manifest = Ordered::parse(read(s.dir / "Backups/b/backup.json"));
        manifest["sha256"] = uzasset::assembly::sha256_hex(foreign);
        write(s.dir / "Backups/b/backup.json", manifest.dump());
        check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/b", kFast); }, "not a prefix"),
              "a backup whose events are not a prefix of the log refuses the rollback");
        check(fs::exists(writer_record_path(s.dir, kLog)), "a refused rollback keeps the writer record");
    }
    {   // policy the replay does not reproduce refuses the native write; so does a missing reference package
        Scratch s(fixtures / "recipe_adoption");
        backup(s.dir, kLog, "Backups/b", kFast);
        migrate(s.dir, kLog, "Backups/b", kFast);
        const Json pinned = inspect(s.dir, kLog, kUtc)["recipe"];
        const fs::path recipe = s.dir / fs::path(pinned["path"].get<std::string>());
        write(recipe, read(recipe) + " ");   // a recipe changed since its pin: run.py guard_recipe blocks every command
        check(throws<WriterBlocked>([&] { native_verify(s.dir, kLog, kUtc, kFast); }, "changed since it was adopted"),
              "a recipe changed since its pin refuses native verify with run.py's guard_recipe refusal");
        Scratch t(fixtures / "exact_acceptance");
        backup(t.dir, kLog, "Backups/b", kFast);
        migrate(t.dir, kLog, "Backups/b", kFast);
        const std::string before = read(t.log());
        check(throws<WriterBlocked>([&] { native_verify(t.dir, kLog, kUtc, kFast); }, "references prerequisite"),
              "a fixture without its Concept package refuses verify on the references prerequisite");
        check(read(t.log()) == before, "a refused verify writes nothing");
    }
}

// A natively initialised log is born owned by the native writer and handed to run.py by a rollback without backup.
void test_init_ownership(const fs::path& fixtures) {
    Scratch s(fixtures / "exact_acceptance");
    fs::remove(s.log());
    fs::create_directories(s.dir / "Creatures/Undead/Ghoul/Concept");
    write(s.dir / "Creatures/Undead/Ghoul/Concept/front.png", "synthetic reference");
    const std::vector<std::string> pieces{"Eyes:separate_part:E", "00-Body:body:B"}, refs{"canonical=Concept/front.png"};
    const Json init = native_init(s.dir, "Creatures/Undead/Ghoul", "recipes", "humanoid", pieces, refs, {}, kUtc);
    check(init["data"]["pieces"][0]["id"] == "00-Body" && init["seq"] == 0, "init orders the pieces by the recipe");
    check(throws<WriterBlocked>([&] { native_init(s.dir, "Creatures/Undead/Ghoul", "recipes", "humanoid", pieces, refs, {}, kUtc); },
                                "initialised once"),
          "a second init is refused");
    check(inspect(s.dir, kLog, kUtc)["integrity_errors"].empty(), "the native init replays");
    detail::append_events(s.dir, kLog, {note("owned from birth")}, kUtc, kFast);
    check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/x", kFast); }, "names no backup"),
          "a born-native log has no backup to name");
    check(rollback(s.dir, kLog, "", kFast)["events_kept"] == 2 && !fs::exists(writer_record_path(s.dir, kLog)),
          "rollback hands the born-native log to run.py with every event");
}

// run.py owner_said cases: owner lines and form answers count; model text, question text, short quotes and system
// notices do not; whitespace collapses and ASCII/Latin-1 case folds.
void test_owner_said() {
    std::random_device rd;
    const fs::path dir = fs::temp_directory_path() / ("uzasset-owner-" + std::to_string(rd()));
    fs::create_directories(dir);
    write(dir / "s.jsonl",
          R"j({"type": "user", "message": {"content": "ficou   bom PODE seguir, AÇÃO"}})j" "\n"
          R"j({"type": "assistant", "message": {"content": "texto do modelo nunca conta"}})j" "\n"
          R"j({"type": "user", "message": {"content": [{"type": "text", "text": "<system-reminder> lembrete interno"}]}})j" "\n"
          R"j({"type": "user", "toolUseResult": {"questions": [{"question": "Qual padrao usar?"}], "answers": {"Qual padrao usar?": "Aceitar automatico (Recomendado)"}}, "message": {"content": [{"type": "tool_result", "content": "x"}]}})j" "\n");
    // what an agent reports and what the program notes is written down as a user entry; it is not the owner
    write(dir / "agents.jsonl",
          R"j({"type": "user", "isMeta": true, "message": {"content": "a note of the program itself"}})j" "\n"
          R"j({"type": "user", "origin": {"kind": "agent"}, "message": {"content": "the report of an agent"}})j" "\n"
          R"j({"type": "attachment", "attachment": {"type": "queued_command", "prompt": "a queued report of an agent", "origin": {"kind": "task"}}})j" "\n"
          R"j({"type": "attachment", "attachment": {"type": "queued_command", "prompt": "a queued line of the owner", "origin": {"kind": "human"}}})j" "\n"
          R"j({"type": "user", "message": {"content": "<agent-message from=x> approved by the agent"}})j" "\n"
          R"j({"type": "user", "message": {"content": "<teammate-message> approved by a teammate"}})j" "\n"
          R"j({"type": "user", "message": {"content": "Another Claude session says: approved over there"}})j" "\n");
    for (const char* words : {"a note of the program itself", "the report of an agent", "a queued report of an agent", "approved by the agent",
                              "approved by a teammate", "approved over there"})
        check(!owner_said(words, dir), std::string("not the owner's: ") + words);
    check(owner_said("a queued line of the owner", dir), "a queued line whose origin is human is the owner's");
    write(dir / "ignored.txt", R"j({"type": "user", "message": {"content": "fora de um jsonl"}})j");
    check(owner_said("\"ficou bom pode seguir\"", dir), "an owner line matches after collapsing and lowercasing");
    check(owner_said("pode seguir, ação", dir), "Latin-1 uppercase folds as str.lower()");
    check(owner_said("Aceitar automatico (Recomendado)", dir), "a form answer is the owner's choice");
    check(!owner_said("Qual padrao usar?", dir), "the question text is not the owner's");
    check(!owner_said("texto do modelo nunca conta", dir), "model output is not the owner's");
    check(!owner_said("lembrete interno", dir), "a system reminder is not the owner's");
    check(!owner_said("fora de um jsonl", dir), "only *.jsonl transcripts are read");
    check(!owner_said("bom", dir), "a quote under 8 characters never matches");
    // E6: the transcript's code points above U+00FF lower into Latin-1 as str.lower() does; a quote beyond Latin-1 is
    // refused on the quote as given; the consumed-quote key is str.casefold() on Latin-1
    write(dir / "e6.jsonl", R"j({"type": "user", "message": {"content": "grant the Kelvin-scale attempt now, İ"}})j" "\n");
    check(owner_said("grant the kelvin-scale attempt now, i", dir), "the Kelvin sign and U+0130 lower into Latin-1");
    const auto refused_e6 = [&](const std::function<void()>& call) {
        try {
            call();
        } catch (const WriterBlocked& e) {
            return std::string(e.what()).find("(E6)") != std::string::npos;
        }
        return false;
    };
    check(refused_e6([&] { owner_said("grant the \xce\xa9mega extra attempt", dir); }), "owner_said refuses a quote beyond Latin-1 (E6)");
    check(refused_e6([&] { owner_quote_key("grant\xe2\x80\x83the extra attempt"); }), "an em space is a code point beyond Latin-1 (E6)");
    check(owner_quote_key("Grant  STRA\xc3\x9f" "E\textra attempt ") == "grant strasse extra attempt", "U+00DF folds to ss");
    check(owner_quote_key("\xc2\xb5-scale") == "\xce\xbc-scale", "U+00B5 folds to U+03BC: a Latin-1 quote keyed outside Latin-1");
    check(owner_quote_key("\xc3\x80\xc3\x9e\xc3\x97\xc3\xbf") == "\xc3\xa0\xc3\xbe\xc3\x97\xc3\xbf", "Latin-1 case pairs fold, U+00D7/U+00FF stay");
    std::error_code ec;
    fs::remove_all(dir, ec);
}

std::string utf8(const fs::path& path) {
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

std::pair<int, std::string> cli_run(const std::vector<std::string>& args) {
    std::ostringstream out;
    const int code = production_cli(args, out);
    return {code, out.str()};
}

// The product command line refuses every argument a command does not take (exit 2) before anything is read or
// written: unknown options, repeated single options and flags, a flag given a value, an option without its value,
// extra positionals, missing required options, options the chosen form does not read and run.py options the native
// runner does not reproduce. Neither a ledger, a backup nor a writer record is created or changed by a refusal.
void test_cli_refusals(const fs::path& fixtures) {
    Scratch s(fixtures / "exact_acceptance");
    const std::string root = utf8(s.dir), log = kLog, transcripts = utf8(s.dir / "transcripts");
    struct Case {
        std::vector<std::string> args;
        const char* why;
    };
    const std::vector<Case> before_migration{
        {{"backup", root, log, "--backup", "Backups/b", "--dry-run", "true"}, "unknown option"},
        {{"backup", root, log, "--backup", "Backups/b", "--backup", "Backups/c"}, "repeated single option"},
        {{"backup", root, log, "--backup"}, "option without its value"},
        {{"backup", root, log, "extra", "--backup", "Backups/b"}, "extra positional"},
        {{"migrate", root, log, "--backup", "Backups/b", "--panel"}, "a flag migrate does not take"},
    };
    for (const Case& c : before_migration) {
        const auto [code, out] = cli_run(c.args);
        check(code == 2, std::string("the command line refuses ") + c.why + ": " + out);
    }
    check(!fs::exists(s.dir / "Backups"), "refused backups created nothing");
    check(!fs::exists(writer_record_path(s.dir, log)), "refused migrations wrote no record");
    check(cli_run({"backup", root, log, "--backup", "Backups/b"}).first == 0, "a well-formed backup runs");
    check(cli_run({"migrate", root, log, "--backup", "Backups/b"}).first == 0, "a well-formed migration runs");
    const std::string log_before = read(s.log()), record_before = read(writer_record_path(s.dir, log));
    const std::vector<Case> after_migration{
        {{"next", root, log, "--utc", kUtc, "--dry-run", "true"}, "an unknown option on a writing transition"},
        {{"next", root, log, "--utc", kUtc, "--panel"}, "a flag next does not take"},
        {{"next", root, log, "--utc", kUtc, "--piece", "00-Body", "--piece", "Eyes"}, "a repeated --piece"},
        {{"next", root, log}, "a missing --utc"},
        {{"verify", root, log, "--utc", kUtc, "--utc", kUtc}, "a repeated --utc"},
        {{"decide", root, log, "--utc", kUtc, "--quote", "tenta mais uma vez", "--transcripts", transcripts, "--attempts", "1",
          "--python", "py"}, "--python with an owner decision"},
        {{"decide", root, log, "--utc", kUtc, "--panel", "--quote", "tenta mais uma vez", "--attempts", "1", "--python", "py",
          "--panel-script", "panel.py"}, "--quote with --panel"},
        {{"decide", root, log, "--utc", kUtc, "--panel", "--pilot-evidence", "m.json", "--python", "py", "--panel-script", "panel.py"},
         "pilot evidence without --adopt-recipe"},
        {{"decide", root, log, "--utc", kUtc, "--quote", "tenta mais uma vez", "--transcripts", transcripts, "--recipe", "r.json"},
         "--recipe without --adopt-recipe"},
        {{"accept", root, log, "--utc", kUtc, "--panel", "true", "--python", "py", "--panel-script", "panel.py"}, "a flag given a value"},
        {{"accept", root, log, "--utc", kUtc, "--panel", "--python", "py", "--panel-script", "panel.py", "--pipeline", "p"},
         "the pipeline with the checkpoint panel without context evidence"},
        {{"accept", root, log, "--utc", kUtc, "--quote", "words", "--transcripts", transcripts, "--context-evidence", "c.json"},
         "context evidence with the owner's acceptance"},
        {{"review", root, log, "--utc", kUtc, "--python", "py"}, "a review without the panel script"},
        {{"review", root, log, "--utc", kUtc, "--python", "py", "--panel-script", "panel.py", "--quote", "words"},
         "the review format window without the owner transcripts"},
        {{"review", root, log, "--utc", kUtc, "--python", "py", "--panel-script", "panel.py", "--transcripts", transcripts},
         "the owner transcripts without a format window"},
        {{"references", root, log, "--utc", kUtc, "--manifest", "Concept/reference-package.json"},
         "the references panel without the panel programs"},
        {{"references", root, log, "--utc", kUtc, "--manifest", "Concept/reference-package.json", "--quote", "words", "--transcripts",
          transcripts, "--panel-script", "panel.py"},
         "--panel-script with the owner's references authorization"},
        {{"resume-block", root, log, "--utc", kUtc, "--quote", "words", "--panel", "--started", kUtc, "--deadline", kUtc, "--stage",
          "00-Body/paint", "--transcripts", transcripts, "--python", "py", "--panel-script", "panel.py"},
         "both resume-block authorities"},
        {{"reopen", root, log, "--utc", kUtc, "--piece", "00-Body", "--stage", "high", "--panel"}, "a panel reopen without the panel programs"},
        {{"reopen", root, log, "--utc", kUtc, "--piece", "00-Body", "--stage", "high", "--panel", "--quote", "words", "--python", "py",
          "--panel-script", "panel.py"},
         "a quote with the panel reopen"},
        {{"rollback", root, log, "--backup", "Backups/b", "--force", "yes"}, "an unknown option on rollback"},
        {{"teleport", root, log}, "an unknown command"},
    };
    for (const Case& c : after_migration) {
        const auto [code, out] = cli_run(c.args);
        check(code == 2, std::string("the command line refuses ") + c.why + ": " + out);
    }
    const auto preserved = cli_run({"accept", root, log, "--utc", kUtc, "--quote", "ficou bom pode seguir", "--transcripts", transcripts,
                                    "--preserved-artifact", "high=x.blend"});
    check(preserved.first == 1, "--preserved-artifact without continuation is run.py's Blocked: " + preserved.second);
    check(read(s.log()) == log_before && read(writer_record_path(s.dir, log)) == record_before,
          "no refused command changed the log or the writer record");
    check(cli_run({"inspect", root, log, "--utc", kUtc}).first == 0, "a well-formed read-only inspect runs");

    Scratch t(fixtures / "exact_acceptance");   // a refused init creates no ledger
    fs::remove(t.log());
    fs::create_directories(t.dir / "Creatures/Undead/Ghoul/Concept");
    write(t.dir / "Creatures/Undead/Ghoul/Concept/front.png", "synthetic reference");
    const std::vector<std::string> init{"init", utf8(t.dir), "--creature", "Creatures/Undead/Ghoul", "--recipes", "recipes", "--recipe",
                                        "humanoid", "--utc", kUtc, "--piece", "Eyes:separate_part:E", "--piece", "00-Body:body:B",
                                        "--ref", "canonical=Concept/front.png"};
    const auto with = [&](std::vector<std::string> extra) {
        std::vector<std::string> args = init;
        args.insert(args.end(), extra.begin(), extra.end());
        return args;
    };
    check(cli_run(with({"--force", "yes"})).first == 2 && !fs::exists(t.log()), "init with an unknown option creates no ledger");
    check(cli_run(with({"--recipe", "humanoid"})).first == 2 && !fs::exists(t.log()), "init with a repeated --recipe creates no ledger");
    check(cli_run(init).first == 0 && fs::exists(t.log()), "the same init without the bad option creates the ledger");
}

void set_barrier(const fs::path& folder) {   // empty: no barrier
#ifdef _WIN32
    SetEnvironmentVariableW(L"UZ_PRODUCTION_TEST_BARRIER", folder.empty() ? nullptr : folder.c_str());
#else
    if (folder.empty()) ::unsetenv("UZ_PRODUCTION_TEST_BARRIER");
    else ::setenv("UZ_PRODUCTION_TEST_BARRIER", folder.c_str(), 1);
#endif
}

// The ownership lease (root's interop protocol): ownership changes wait for every command in flight, no command starts
// during an ownership change, ordinary commands run beside each other, a migration cannot slip between a command's
// entry and its first side effect, and a surviving writer record without its log refuses init.
void test_lease(const fs::path& fixtures) {
    Scratch s(fixtures / "exact_acceptance");
    const fs::path lease = ownership_lease_path(s.dir, kLog);
    check(lease == s.dir / "Creatures/Undead/Ghoul/.production-ownership.lock", "the lease lives beside Project, outside the movable folder");
    backup(s.dir, kLog, "Backups/b", kFast);
    {
        HeldLease legacy(lease, false);   // a run.py command in flight
        check(legacy.held(), "a shared lease opens");
        check(throws<WriterBlocked>([&] { migrate(s.dir, kLog, "Backups/b", kFast); }, "shared lease held"),
              "a migration waits for every command in flight (refused within its tries)");
        check(!fs::exists(writer_record_path(s.dir, kLog)), "the refused migration wrote no record");
    }
    migrate(s.dir, kLog, "Backups/b", kFast);
    check(fs::exists(lease), "the lease file persists; it is never removed");
    {
        HeldLease other(lease, false);   // another ordinary lane in flight
        const std::string before = read(s.log());
        detail::append_events(s.dir, kLog, {note("beside another lane")}, kUtc, kFast);
        check(read(s.log()) != before, "ordinary commands still run beside each other (shared with shared)");
    }
    {
        HeldLease change(lease, true);   // an ownership change in progress
        check(change.held(), "an exclusive lease opens when nothing is in flight");
        const std::string before = read(s.log());
        check(throws<WriterBlocked>([&] { detail::append_events(s.dir, kLog, {note("x")}, kUtc, kFast); }, "ownership is changing"),
              "no command starts during an ownership change");
        check(read(s.log()) == before, "the refused command wrote nothing");
    }
    // A command paused between its entry (its shared lease) and its first side effect: a rollback attempted then is refused.
    const fs::path barrier = s.dir / "barrier";
    fs::create_directories(barrier);
    const std::string record_before = read(writer_record_path(s.dir, kLog));
    set_barrier(barrier);
    bool appended = false;
    std::thread command([&] {
        try {
            detail::append_events(s.dir, kLog, {note("after the barrier")}, kUtc, kFast);
            appended = true;
        } catch (const std::exception& e) {
            std::cerr << "  barrier command threw " << e.what() << '\n';
        }
    });
    for (int i = 0; i < 500 && !fs::exists(barrier / "entered"); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    set_barrier({});
    check(fs::exists(barrier / "entered"), "the command reached its barrier holding its lease");
    check(throws<WriterBlocked>([&] { rollback(s.dir, kLog, "Backups/b", kFast); }, "shared lease held"),
          "a rollback cannot slip between a command's entry and its first side effect");
    check(read(writer_record_path(s.dir, kLog)) == record_before, "the refused rollback left the writer record");
    write(barrier / "release", "");
    command.join();
    check(appended, "the paused command completed its append under the ownership it entered with");
    rollback(s.dir, kLog, "Backups/b", kFast);
    check(!fs::exists(writer_record_path(s.dir, kLog)), "with nothing in flight the rollback runs");

    {   // the alias policy both runtimes apply: a hard-linked lease, and a junction between the root and the creature
        Scratch a(fixtures / "exact_acceptance");
        backup(a.dir, kLog, "Backups/b", kFast);
        migrate(a.dir, kLog, "Backups/b", kFast);
        const fs::path real = ownership_lease_path(a.dir, kLog);
        std::error_code linked;
        fs::create_hard_link(real, a.dir / "lease-alias", linked);
        check(!linked, "a hard link to the lease is created");
        const std::string before = read(a.log());
        check(throws<WriterBlocked>([&] { detail::append_events(a.dir, kLog, {note("x")}, kUtc, kFast); }, "cannot be an alias"),
              "a hard-linked lease (an alias) refuses the command");
        fs::remove(a.dir / "lease-alias");
        detail::append_events(a.dir, kLog, {note("lease is plain again")}, kUtc, kFast);
        check(read(a.log()) != before, "with the alias removed the command runs");
        const fs::path family = a.dir / "Creatures/Undead";
        fs::rename(family / "Ghoul", family / "GhoulReal");
#ifdef _WIN32
        const std::string cmd = "mklink /J \"" + (family / "Ghoul").string() + "\" \"" + (family / "GhoulReal").string() + "\" >NUL";
        check(std::system(cmd.c_str()) == 0, "a creature junction is created");
#else
        fs::create_directory_symlink(family / "GhoulReal", family / "Ghoul", linked);
        check(!linked, "a creature link is created");
#endif
        const std::string through = read(a.log());
        check(throws<WriterBlocked>([&] { detail::append_events(a.dir, kLog, {note("x")}, kUtc, kFast); }, "link or junction"),
              "a creature reached through a junction refuses the command");
        check(read(a.log()) == through, "the refused command wrote nothing");
        fs::remove(family / "Ghoul");
    }

    Scratch t(fixtures / "exact_acceptance");   // a surviving marker without its ledger refuses init
    fs::remove(t.log());
    fs::create_directories(t.dir / "Creatures/Undead/Ghoul/Concept");
    write(t.dir / "Creatures/Undead/Ghoul/Concept/front.png", "synthetic reference");
    write(writer_record_path(t.dir, kLog), "{}");
    check(throws<WriterBlocked>([&] {
              native_init(t.dir, "Creatures/Undead/Ghoul", "recipes", "humanoid", {"Eyes:separate_part:E", "00-Body:body:B"},
                          {"canonical=Concept/front.png"}, {}, kUtc);
          }, "survives without its log"),
          "init refuses a surviving writer record without its log");
    check(!fs::exists(t.log()), "the refused init created no ledger");
}

fs::path utf8_path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }

// --cli <command> ROOT LOG [--option value]...: the product's runner command line (production_cli), given the
// arguments as UTF-8 exactly as the product's wmain gives them.
int cli(const std::vector<std::string>& args) {
    return production_cli(std::vector<std::string>(args.begin() + 2, args.end()), std::cout);
}

// --quote-keys FILE: the native owner-quote key (owner_quote_key) of every quote of FILE's "keys" list and owner_said of
// every quote of its "said" list against its "transcripts" folder, as one JSON line; a refusal is {"refused": message}.
// The parity harness compares them with resume_block.quote_key and run.py owner_said over the whole Latin-1 range.
int quote_keys(const std::string& path) {
    std::ifstream in(utf8_path(path), std::ios::binary);
    const Json request = Json::parse(in);
    Json out = {{"keys", Json::array()}, {"said", Json::array()}};
    for (const Json& q : request.value("keys", Json::array())) {
        try {
            out["keys"].push_back(owner_quote_key(q.get<std::string>()));
        } catch (const std::exception& e) {
            out["keys"].push_back({{"refused", e.what()}});
        }
    }
    const fs::path transcripts = utf8_path(request.value("transcripts", std::string()));
    for (const Json& q : request.value("said", Json::array())) {
        try {
            out["said"].push_back(owner_said(q.get<std::string>(), transcripts));
        } catch (const std::exception& e) {
            out["said"].push_back({{"refused", e.what()}});
        }
    }
    std::cout << out.dump() << '\n';
    return 0;
}

// --count BLEND OUT: what the stand-in for Pipeline/qa/construction_counts.py starts in the parity harness, where the count
// of run.py and the native one launch the same script. The counts derive from the blend's bytes; a blend whose text holds
// FAIL exits 2 with a line on each stream and writes nothing.
int fake_count(const std::string& blend, const std::string& out) {
    std::ifstream in(utf8_path(blend), std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::cout << "stand-in reading " << blend << "\n";
    if (bytes.find("FAIL") != std::string::npos) {
        std::cout << "construction counts: the source does not load\n";
        std::cerr << "Error: synthetic count failure\n";
        return 2;
    }
    std::ofstream o(utf8_path(out), std::ios::binary);
    o << "{\"connected_parts\": " << bytes.size() % 7 + 1 << ", \"slices\": [{\"fraction\": 0.3, \"sections\": " << bytes.size() % 5 + 2
      << "}, {\"fraction\": 0.6, \"sections\": " << bytes.size() % 3 + 1 << "}]}";
    std::cout << "CONSTRUCTION_COUNTS\n";
    return o ? 0 : 1;
}

int run_driver(const std::vector<std::string>& args) {
    if (args.size() >= 2 && args[1] == "--cli") return cli(args);
    if (args.size() == 4 && args[1] == "--count") return fake_count(args[2], args[3]);
    if (args.size() == 3 && args[1] == "--quote-keys") return quote_keys(args[2]);
    if (args.size() != 2) {
        std::cerr << "usage: production_writer_tests <Toolbox/tests/production>\n";
        return 2;
    }
    const fs::path fixtures = utf8_path(args[1]);
    test_file_text_round_trip(fixtures);
    test_one_writer_and_append(fixtures);
    test_lock(fixtures);
    test_refusals(fixtures);
    test_owner_said();
    test_init_ownership(fixtures);
    test_cli_refusals(fixtures);
    test_lease(fixtures);
    if (failures) {
        std::cerr << failures << " failure(s)\n";
        return 1;
    }
    std::cout << "production_writer_tests passed\n";
    return 0;
}

} // namespace

#ifdef _WIN32
// The product's wmain hands production_cli its arguments as UTF-8; so does this driver, so a non-ASCII owner quote
// reaches the command line as on the product (main's ANSI argv would replace it).
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) {
        const int length = static_cast<int>(wcslen(argv[i]));
        std::string text(static_cast<std::size_t>(
                             length ? WideCharToMultiByte(CP_UTF8, 0, argv[i], length, nullptr, 0, nullptr, nullptr) : 0),
                         '\0');
        if (length) WideCharToMultiByte(CP_UTF8, 0, argv[i], length, text.data(), static_cast<int>(text.size()), nullptr, nullptr);
        args.push_back(text);
    }
    return run_driver(args);
}
#else
int main(int argc, char** argv) { return run_driver(std::vector<std::string>(argv, argv + argc)); }
#endif
