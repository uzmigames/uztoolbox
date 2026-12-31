#pragma once
// Native LOCKED hash-chain writer for a production-v1 log (Project/production.json), the run.py transitions it
// reproduces (init, verify, the owner's decide --quote grant, the owner's checkpoint accept, can) and the explicit
// one-writer migration that must precede any native write to an existing log.
//
// Authority: Pipeline/production/run.py stays the only production writer. This module refuses every write unless the
// log was explicitly migrated to it (a writer record beside the log, created from a verified backup) or born from its
// own init, so the two writers never own the same log; it is exercised only on temporary copies of synthetic RunCase
// logs. Transitions that run stage tools, gates or the reviewer panel (references, next, submit, review, panel
// decisions and acceptances, adoption) are not reproduced.
//
// Byte compatibility with run.py:
//   event       {"seq", "utc", "action", "piece", "stage", "data", "prev", "hash"} in that key order, utc as
//               datetime.isoformat(timespec='seconds'), hash = event_hash (production_inspect.hpp);
//   file        json.dumps(data, indent=1, ensure_ascii=False) + "\n", existing key order kept, written through
//               production.tmp and an atomic replace, with Python text-mode newlines (CRLF on Windows);
//   lock        production.lock created exclusively, retried every 100 ms up to 100 times, removed when older than
//               600 s, closed then deleted after the write.
// Differences (stricter, recorded in the phase27 design): one lock covers the whole transaction (read, policy,
// append), a stale lock that cannot be removed is waited on instead of raising, and any policy the read-only replay
// reports as unsupported refuses the write.
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace uzasset::production {

// run.py Blocked: a valid request the state does not allow (exit 1).
struct WriterBlocked : std::runtime_error {
    using std::runtime_error::runtime_error;
};
// run.py Invalid: malformed input or a log that is not the runner's (exit 2).
struct WriterInvalid : std::invalid_argument {
    using std::invalid_argument::invalid_argument;
};

// json.dumps(value, indent=1, ensure_ascii=False): insertion order kept, Python float repr, ", "-free item
// separators ("," + newline) and ": " key separators.
std::string python_dumps_indent1(const nlohmann::ordered_json& value);

// The production log file text run.py writes: python_dumps_indent1(data) + "\n", newlines as Python text mode
// writes them on this platform.
std::string production_file_text(const nlohmann::ordered_json& data);

struct LockOptions {
    int tries = 100;                 // run.py: range(100)
    int wait_ms = 100;               // run.py: time.sleep(0.1)
    std::int64_t stale_seconds = 600;
};

// The writer record beside a migrated log: <Project>/production.writer.json.
std::filesystem::path writer_record_path(const std::filesystem::path& root, const std::string& log);

// The ownership lease of the log's creature (panel decision 2026-11-02, route A, contract shared with run.py):
// <creature>/.production-ownership.lock, outside the movable Project folder; created or opened in one call, never
// unlinked, replaced or expired, never opened with delete sharing, and refused unless the opened file resolves inside
// the root. Every ordinary mutating command of either writer holds it SHARED from entry to completion, before
// reading ownership or creating files, and checks the writer record under it (the native writer: the record must
// name it at the head; run.py: the record must be absent); init, restart, migrate and rollback hold it EXCLUSIVE from
// entry, with no shared-to-exclusive upgrade. Windows: shared = CreateFileW(GENERIC_READ, FILE_SHARE_READ,
// OPEN_ALWAYS), exclusive = (GENERIC_READ|GENERIC_WRITE, no sharing, OPEN_ALWAYS); POSIX: flock LOCK_SH / LOCK_EX with
// LOCK_NB. Contention within the LockOptions tries refuses the command (WriterBlocked) before any write; a crash
// releases the handle (no stale rule). Always taken before the short production.lock. The handle is not inherited;
// stage tools and the panel run in a per-launch kill-on-close job (created suspended, assigned before resume; a child
// that cannot be assigned never starts), so no mutating child outlives a killed launcher. Test hook:
// UZ_PRODUCTION_TEST_BARRIER=<folder> pauses a command right after it took its shared lease (<folder>/entered,
// released by <folder>/release).
std::filesystem::path ownership_lease_path(const std::filesystem::path& root, const std::string& log);

// Copies the log bytes, under the lock and after a full chain check, to <root>/<backup>/production.json and writes
// <root>/<backup>/backup.json {log, sha256, events, head}. Refuses an existing backup folder, a hand-edited log
// (WriterInvalid) and a held lock (WriterBlocked).
nlohmann::json backup(const std::filesystem::path& root, const std::string& log, const std::string& backup,
                      const LockOptions& lock = {});

// Declares the native writer the only writer of the log. Refuses (WriterBlocked) a held lock, an existing writer
// record, a backup whose bytes no longer match its manifest, and a stale backup (the log moved on since it was
// taken); a hand-edited log is WriterInvalid.
nlohmann::json migrate(const std::filesystem::path& root, const std::string& log, const std::string& backup,
                       const LockOptions& lock = {});

// Returns the log to the legacy writer by removing the writer record. No event is dropped: spent attempts and time
// stay recorded. Refuses a held lock, a missing record, a tampered backup, a hand-edited log, and a backup whose
// events are not an exact prefix of the current log.
nlohmann::json rollback(const std::filesystem::path& root, const std::string& log, const std::string& backup,
                        const LockOptions& lock = {});

// One event to append; seq, utc, prev and hash are the writer's.
struct PendingEvent {
    std::string action;
    nlohmann::ordered_json piece;   // string or null
    nlohmann::ordered_json stage;   // string or null
    nlohmann::ordered_json data;    // object, written in its insertion order
};

namespace detail {
// The writer primitive the policy functions use (exposed for the writer's own tests, never as an operation):
// under the lock, re-reads and chain-checks the log, refuses unless the writer record names this writer at the
// current head (another writer appended since: dual writer), then appends `events` at `utc` and moves the record
// head. Returns the appended events.
nlohmann::json append_events(const std::filesystem::path& root, const std::string& log,
                             const std::vector<PendingEvent>& events, std::string_view utc,
                             const LockOptions& lock = {});
} // namespace detail

// run.py verify at `utc` (an aware isoformat; the event utc is its seconds isoformat): references prerequisite,
// changed registered artifacts, and one "invalidated" event, reason = every changed path in runner order, for each
// stage from the first changed one onward that has history. Requires a migrated log. Refuses (WriterBlocked) an
// unready reference package and any policy the replay reports unsupported; a log that is not the runner's is
// WriterInvalid. Returns {"verdict": "verified"|"changed", "changed": [...], "appended": [...]}.
nlohmann::json native_verify(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                             const LockOptions& lock = {});

// run.py owner_said over an explicit transcript folder (run.py's UZ_OWNER_TRANSCRIPTS; the native side never scans the
// account's history): the quote, whitespace-collapsed, lowercased and stripped of quote marks, at least 8 characters,
// inside an owner message of a *.jsonl transcript modified in the last 30 days. Exact for every quote within Latin-1
// (the transcript side lowercases ASCII, Latin-1 and the five code points above U+00FF that str.lower() maps into
// Latin-1); a quote holding a code point above U+00FF is refused (WriterBlocked) by the scoped contract amendment of
// 2026-11-03 (E6), as is every owner-quote command given such a quote, before anything is read or written.
bool owner_said(const std::string& quote, const std::filesystem::path& transcripts);

// What the caller says the owner answered with the quote ("yes" or "no") and the question about this version that the
// quote answers. A gate opens (references, accept, decide) only as in run.py owner_yes: a verified quote that is no
// question, answer "yes" and a question of at least three words; the event keeps both.
struct OwnerAnswer {
    std::optional<std::string> answer, question;
};

// resume_block.quote_key (' '.join(quote.split()).casefold()) as UTF-8: the key that makes an owner quote spent and
// names a default resume block. Exact for a quote within Latin-1 (casefold differs from lower only at U+00B5, folded
// to U+03BC, and U+00DF, folded to "ss"); a quote holding a code point above U+00FF is refused (WriterBlocked, E6). A
// ledger quote beyond Latin-1 compared with a different key is refused the same way, before any write.
std::string owner_quote_key(const std::string& quote);

// run.py decide CREATURE --quote Q (--attempts N | --hours H) [--piece P] at `utc`: the owner's budget grant on the
// current lane, without --panel or --adopt-recipe (those are refused). `attempts` and `hours` are the values as
// argparse gives them (int, and int 0 or a float when given). Requires a migrated log; references prerequisite, quote
// verification, bounds (at most 2 attempts and 8 hours), lane, owner resume deadlines, then preflight (changed
// artifacts invalidate their stages and refuse the decision; assembled-input invalidations are appended before it).
nlohmann::json native_decide_owner(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& quote, const OwnerAnswer& answer, const nlohmann::json& attempts,
                                   const nlohmann::json& hours,
                                   const std::string& lane, const std::filesystem::path& transcripts,
                                   const LockOptions& lock = {});

// run.py accept CREATURE --quote Q [--piece P] at `utc`: the owner's acceptance of the slice checkpoint (no --panel,
// no --continue-with-deviations). Requires a migrated log; preflight first (changed artifacts invalidate and refuse;
// assembled-input invalidations are appended and the lanes recomputed), then the lane (the first, or the piece's) must
// be awaiting_owner, the quote verified and the references ready; the accept event binds exactly the stage's current
// artifacts.
nlohmann::json native_accept_owner(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& quote, const OwnerAnswer& answer,
                                   const std::filesystem::path& transcripts, const std::string& lane, const LockOptions& lock = {});

// run.py can CREATURE --piece P --stage S [token] at `utc`: preflight (as accept), require_assembled, then the stage
// must be an open lane and the token, when given, the open attempt's. Returns {"allowed", "attempt", "appended"}
// (preflight's invalidations); refusals are WriterBlocked or WriterInvalid as run.py's exit 1 or 2.
nlohmann::json native_can(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                          const std::string& piece, const std::string& stage, const std::optional<std::string>& token,
                          const LockOptions& lock = {});

// run.py init at `utc`: <creature>/Project/production.json from <recipes>/<recipe_name>.json, the pieces
// (ID:KIND[:SET,...]), refs (NAME=Concept/...) and not-applicable reasons (NAME=reason), with run.py's validation and
// piece order. The new log is born owned by the native writer (a writer record without backup; rollback with an empty
// backup name hands it to run.py).
nlohmann::json native_init(const std::filesystem::path& root, const std::string& creature, const std::string& recipes,
                           const std::string& recipe_name, const std::vector<std::string>& pieces,
                           const std::vector<std::string>& refs, const std::vector<std::string>& not_applicable,
                           std::string_view utc);

// ---- stage transitions (run.py next, submit, review, prune, accept, decide, references) ---------------------------
//
// The external programs the runner drives are configuration, never discovered: the Python interpreter run.py's
// `{python}` placeholder names (sys.executable) and that runs the reviewer panel script, the Blender executable of
// `{blender}`, the panel script (Pipeline/generation/model_panel.py: `prompt.md out_dir model... --img image...`,
// answers in <out>/<model slug>.md and <out>/_status.json), and the owner transcripts folder owner_said reads.
struct RunnerConfig {
    std::string python;                 // {python} and the panel interpreter; required by next/submit/review/panel
    std::string blender;                // {blender}; required only by a recipe that names it
    std::string panel_script;           // the panel script path; required by every panel transition
    std::filesystem::path transcripts;  // owner transcripts (owner_said); required by every --quote transition
    // The Python runner's modules (run.py, reference_gate.py, decision_evidence.py, directives.py) whose image code the
    // image helper runs in `python` and whose directives.py locates the panel directives; empty: <root>/Pipeline/production.
    std::filesystem::path pipeline;
};

// The image helper (panel decision 2026-11-02, unanimous): the JPEG review proxies (stage review, decision and
// continuation transport beyond 2.5 MB raw; the reference panel's labelled, batched proxies) and the decode check of
// JPEG context images are made by run.py's own functions (run.stage_review_transport, reference_gate.review_proxies,
// decision_evidence.load_context_images) in the configured Python through a helper compiled into this program, so the
// proxies are byte-identical with run.py's on the same runtime. The native runner keeps every decision: it computes
// the budgets and batches itself, verifies every file the helper wrote, and refuses before any ledger write when the
// runtime is missing or unsupported (Python 3.11+, Pillow with its JPEG codec), a bound is exceeded or the helper's
// record disagrees. What ran is reported in the command result under "image_helper", never in the ledger.
std::string image_helper_source();

// run.py next CREATURE [--piece P] at `utc`: preflight, the current lane, then the stage opens (one attempt folder,
// copied inputs, the open event with a fresh token); an automatic stage runs its tool under the time box and the
// recipe timeout_min (the process tree is killed on timeout) and records its result (outputs, gates, pruning of
// the other attempts' binaries when done without review); an interactive stage returns its instructions. The lock
// is held only around the ledger transactions, as run.py holds it: another lane may append events of other pieces
// while the tool runs (adopt_parallel), a change of this piece or a global event refuses the result. A stage whose
// definition reads {shared:NAME.output} (instructions, argv, gates) is refused (WriterBlocked, the scoped contract
// amendment of 2026-11-03, E2) before its attempt folder, copies, open event or result exist; so is its submit; and a
// recipe that reads {shared:} anywhere refuses next and submit before preflight would record any invalidation.
// Returns {"message", "appended"}; the message is run.py's text (OPEN/PASSED/FAILED/COMPLETE).
nlohmann::json native_next(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                           const std::string& lane, const RunnerConfig& config, const LockOptions& lock = {});

// run.py submit CREATURE [--piece P]: the open attempt's result from its own outputs (an interactive stage, or an
// automatic stage whose tool finished without a recorded result: `resumed`).
nlohmann::json native_submit(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                             const std::string& lane, const RunnerConfig& config, const LockOptions& lock = {});

// run.py review CREATURE [--piece P] [--quote Q --started UTC --deadline UTC]: the stage's reviewer panel on the
// registered images and reports (review_started, the panel, review, pruning on a pass; one format completion of a
// structurally incomplete PASS). Review images beyond the 2.5 MB raw transport budget go as run.py's 1024 px JPEG
// proxies made by the image helper (their record in review_started); proxies still over the budget are refused. The
// owner's format window (quote, start and deadline at most ten minutes apart, active now) records
// review_format_authorized for an unchanged technically passing candidate whose review was only structurally
// incomplete, then runs that one completion even after the stage's box expired.
nlohmann::json native_review(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                             const std::string& lane, const RunnerConfig& config, const LockOptions& lock = {},
                             const std::optional<std::string>& quote = std::nullopt,
                             const std::optional<std::string>& started = std::nullopt,
                             const std::optional<std::string>& deadline = std::nullopt);

// run.py accept CREATURE --panel [--piece P] [--context-evidence FILE]: the reviewer panel decides the slice checkpoint; the
// context record and its images go to the reviewers after the registered ones and its identity goes into the accept event.
nlohmann::json native_accept_panel(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& lane, const std::optional<std::string>& context_evidence,
                                   const RunnerConfig& config, const LockOptions& lock = {});

// run.py accept CREATURE --continue-with-deviations (--quote Q | --panel) [--preserved-artifact GROUP=PATH]...
// [--piece P] [--context-evidence JSON]: continuation of a technically passed, artistically failed attempt with its
// deviations recorded (owner_continue), by the owner's verified words or the panel's decision.
nlohmann::json native_continue(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                               const std::string& lane, const std::optional<std::string>& quote, const OwnerAnswer& answer,
                               bool panel, const std::vector<std::string>& preserved_artifacts,
                               const std::optional<std::string>& context_evidence, const RunnerConfig& config,
                               const LockOptions& lock = {});

// run.py decide CREATURE --panel (--attempts N | --hours H) [--piece P] [--context-evidence JSON]: the panel's
// budget decision (one round, a cross-reading round on a split, then the majority).
nlohmann::json native_decide_panel(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const nlohmann::json& attempts, const nlohmann::json& hours, const std::string& lane,
                                   const std::optional<std::string>& context_evidence, const RunnerConfig& config,
                                   const LockOptions& lock = {});

// run.py decide CREATURE --adopt-recipe (--quote Q | --panel) [--recipe R] [--piece P] [--context-evidence JSON]
// [--pilot-evidence MANIFEST]: adoption of the changed (or an alternate) recipe with run.py's validation, the decision
// event pinning the file and its snapshot, and the invalidation of every stage the change reaches. The panel's pilot
// images (an explicit Docs/analysis pilots manifest) are verified by run.py's own load_pilot_evidence in the image
// helper, shown to the panel and rechecked unchanged before the adoption is recorded.
// `attempts` and `hours` are granted with the adoption as run.py records them in the same decision event.
nlohmann::json native_adopt(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                            const std::optional<std::string>& quote, const OwnerAnswer& answer, bool panel,
                            const nlohmann::json& attempts,
                            const nlohmann::json& hours, const std::optional<std::string>& recipe,
                            const std::string& lane, const std::optional<std::string>& context_evidence,
                            const RunnerConfig& config, const LockOptions& lock = {},
                            const std::optional<std::string>& pilot_evidence = std::nullopt);

// run.py references CREATURE --manifest M --quote Q: the owner's modeling authorization of the reference package
// (reference_gate.validate reproduced for PNG packages: structure, containment, contract, duplicate image content;
// a JPEG or 16-bit image is refused as not reproduced), the earlier stages invalidated when the package changed,
// and the references event.
nlohmann::json native_references_owner(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const std::string& manifest, const std::string& quote, const OwnerAnswer& answer,
                                       const RunnerConfig& config, const LockOptions& lock = {});

// run.py references CREATURE --manifest M --answer no --quote Q: the owner's no to the registered pictures opens the
// references gate again, whoever had passed it.
nlohmann::json native_references_refused(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                         const std::optional<std::string>& quote, const std::optional<std::string>& question,
                                         const RunnerConfig& config, const LockOptions& lock = {});

// run.py references CREATURE --manifest M: the fixed reference panel. The package is validated as above, the
// question carries the recipe's (or reference_gate's) checklist, the image order and the package and contract; the
// raw image budget follows from the size of the directives and question; the image helper makes run.py's labelled
// 1024 px JPEG proxies and the native runner checks them and their canonical-anchored batches; each batch goes to the
// recipe's reference reviewers with its REFERENCE_CHECKS, every vote needs the per-pair evidence; a pass invalidates
// what a changed package reaches; the references event records the verdicts and the proxy record.
nlohmann::json native_references_panel(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const std::string& manifest, const RunnerConfig& config, const LockOptions& lock = {});

// run.py texture-sets CREATURE --piece P --sets A,B --quote Q.
nlohmann::json native_texture_sets(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& piece, const std::vector<std::string>& sets, const std::string& quote,
                                   const RunnerConfig& config, const LockOptions& lock = {});

// run.py reopen CREATURE --piece P --stage S --quote Q: the owner's redo of one done stage (its later stages and the
// dependent assembled-high checkpoint reopen; budgets untouched).
nlohmann::json native_reopen_owner(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& piece, const std::string& stage, const std::string& quote,
                                   const RunnerConfig& config, const LockOptions& lock = {});

// run.py reopen CREATURE --piece P --stage S --panel --context-evidence JSON: the same redo decided by the panel on the
// coordinator's context record and its images (one round, a cross-reading round on a split, the majority); the
// invalidated events carry the verdicts and the record's identity. REOPEN REFUSED leaves everything unchanged.
nlohmann::json native_reopen_panel(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                   const std::string& piece, const std::string& stage,
                                   const std::optional<std::string>& context_evidence, const RunnerConfig& config,
                                   const LockOptions& lock = {});

// run.py count CREATURE --piece P --stage S: the construction counts (connected parts, sections per slice) of every
// high/fit/low .blend of the stage's latest attempt, measured by the guarded adapter run.py uses (the configured
// Python with Pipeline/qa/construction_counts.py of the project, 30 minutes per file) into
// <creature>/Docs/counts/<piece>-<stage>-a<N>-<name>.json with the blend's sha256 and path. No ledger event.
nlohmann::json native_count(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                            const std::string& piece, const std::string& stage, const RunnerConfig& config,
                            const LockOptions& lock = {});

// run.py restore-assembly CREATURE: undo the assembled-high invalidation of the latest recipe adoption that changed only
// stages after the checkpoint prerequisites (or of an old-rule reopen of such a stage), when the assembled inputs
// equal those its last open recorded: one restored event, the history before the invalidation kept.
nlohmann::json native_restore_assembly(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const RunnerConfig& config, const LockOptions& lock = {});

// run.py restore-adoption CREATURE: undo the invalidations the latest adoption made on part stages it changed neither
// themselves nor before, then the assembly by restore-assembly's own rules (its refusal becomes part of the message).
nlohmann::json native_restore_adoption(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const RunnerConfig& config, const LockOptions& lock = {});

// run.py extend-equipment CREATURE --recipe R --piece ID:garment|hard_part:SET1,SET2... [--ref NAME=Concept/path]...
// --quote Q (equipment_scope.extend): the owner's append-only equipment extension. The candidate recipe (JSON inside
// the recipes folder) may only add kinds, pieces, references, lanes and the assembled-high checkpoint; the existing
// policy, kinds, stages, lanes, pre-slice authorizations and required pieces stay. The decision event records the
// extended pieces and references (with their sha256), the added ids, whether the checkpoint it introduces is scoped to
// the added equipment, and the references the extension saw; expanded references must then pass before generation.
nlohmann::json native_extend_equipment(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const std::string& recipe, const std::string& recipes, const std::vector<std::string>& pieces,
                                       const std::vector<std::string>& refs, const std::string& quote, const RunnerConfig& config,
                                       const LockOptions& lock = {});

// run.py restart CREATURE --quote Q: the owner's restart of a whole character; under the exclusive ownership lease the
// verified chain and every attempt folder (with this writer's record) move unchanged to
// <creature>/Archive/Project-restart-<utc>/ with restart.json, so init can run again. Nothing is deleted.
nlohmann::json native_restart(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                              const std::string& quote, const RunnerConfig& config, const LockOptions& lock = {});

// run.py set-aside-orphan CREATURE [--piece P].
nlohmann::json native_set_aside_orphan(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                       const std::string& lane, const LockOptions& lock = {});

// run.py resume-block CREATURE --quote Q --started UTC --deadline UTC --stage PIECE/STAGE... [--id ID]: one owner
// grant across named stages (owner_resume_block).
nlohmann::json native_resume_block_owner(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                         const std::string& quote, const std::string& started, const std::string& deadline,
                                         const std::vector<std::string>& stages, const std::string& block_id,
                                         const RunnerConfig& config, const LockOptions& lock = {});

// run.py resume-block CREATURE --panel --context-evidence JSON --started UTC --deadline UTC --stage PIECE/STAGE... --id ID
// (reconstruction.resume): one bounded resumption of the SAME diagnosed blocker (blocker record in the context
// evidence, with its images; a repeat needs a newly diagnosed changed input), decided by the panel as a time grant:
// unanimous available votes, at least two reviewers, only provider quota refusals excused (owner: time extensions need
// unanimity). The panel_resume_block event keeps the spent budgets; nothing is accepted or invalidated.
nlohmann::json native_resume_block_panel(const std::filesystem::path& root, const std::string& log, std::string_view utc,
                                         const std::string& started, const std::string& deadline,
                                         const std::vector<std::string>& stages, const std::string& block_id,
                                         const std::optional<std::string>& context_evidence, const RunnerConfig& config,
                                         const LockOptions& lock = {});

// The runner command line (one function, so the test driver and the product CLI run the same code):
//   production <command> ROOT LOG [--option value]...   (init: production init ROOT --creature C --recipes R ...)
// Every command accepts only its own options: an unknown argument, a single option or flag given twice, a flag given a
// value, an option without its value, a wrong positional count, a missing required option, an option the chosen form
// does not read (e.g. --quote with --panel, --context-evidence with an owner decision) and the run.py options not
// reproduced natively (decide --pilot-evidence, references --reconstruct-piece) are refused with exit 2 before any file
// is read or written. Prints
// JSON with run.py's message text on success and "BLOCKED: ..." / "INVALID: ..." on refusal; returns run.py's exit code
// (0 done or allowed, 1 blocked or failed, 2 invalid). Writes exactly what the named transition writes.
int production_cli(const std::vector<std::string>& args, std::ostream& out);

} // namespace uzasset::production
