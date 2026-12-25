#include "fall.hpp"

#include "rhi/rhi.hpp"
#include "version.h"

#include <dbghelp.h>
#include <dxgi.h>
#include <psapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace catalog::fall {
namespace {

namespace fs = std::filesystem;

constexpr int kNotes = 50, kFrames = 60, kKept = 10, kThreads = 32;
constexpr DWORD kThrown = 0xE06D7363;   // the exception that a C++ throw is
constexpr DWORD kPatience = 20000;      // milliseconds: then what fell ends without the rest of its log
constexpr const char *kUnread = "  not read yet", *kLast = "\nLast exception that was thrown in this thread, ";

struct Note { ULONGLONG at; DWORD thread; char text[200]; };

// What the log says of the time before the fall. That of a window lies in a file (crash/window.run), so that it outlives a fall in which nothing could be written any more.
struct Black {
    DWORD process;
    ULONGLONG started;
    std::atomic<unsigned> notes;
    Note note[kNotes];
    char model[300], tab[32], more[700];
    std::atomic<std::uint64_t> card_used;
};
Black in_memory;
Black* black = &in_memory;

struct Thrown { int count; void* frame[kFrames]; char words[400]; ULONGLONG at; };   // the last throw of a thread: caught or not, only here one knows where it came from
thread_local Thrown thrown;

struct Asked {
    const char* what = "";
    char words[600] = {};
    EXCEPTION_POINTERS* pointers = nullptr;
    const Thrown* thrown = nullptr;
    bool from_throw = false;   // the stack is that of the throw
    DWORD thread = 0;
    bool goes_on = false;
    const char* kind = "";     // of what goes on: part of the name of the log
};
Asked asked;
std::atomic<bool> busy{false}, falling{false};
HANDLE ask = nullptr, ready = nullptr, dumped = nullptr;
DWORD witness = 0;
wchar_t folder[MAX_PATH * 2], self[MAX_PATH * 2], root_of[MAX_PATH * 2];
char run_name[32];
bool is_window = false;
const wchar_t* through = nullptr;                    // the backend it draws with, for the window that is opened again
std::atomic<uz::IRHIDevice*> device{nullptr};

struct Named { std::atomic<DWORD> id; const char* name; };
Named threads[kThreads];
std::atomic<int> thread_count{0};

ULONGLONG now() {
    FILETIME t;
    GetSystemTimePreciseAsFileTime(&t);
    return ULONGLONG{t.dwHighDateTime} << 32 | t.dwLowDateTime;
}

const char* name_of(DWORD thread) {
    for (int i = std::min<int>(thread_count, kThreads) - 1; i >= 0; --i) if (threads[i].id == thread) return threads[i].name;
    return "of a library";
}

// ---- writing without memory of its own

struct Out {
    HANDLE file;
    void operator()(_Printf_format_string_ const char* format, ...) const {
        char line[1600];
        va_list v;
        va_start(v, format);
        const int n = std::vsnprintf(line, sizeof line, format, v);
        va_end(v);
        DWORD done = 0;
        if (n > 0) WriteFile(file, line, std::min<DWORD>(n, sizeof line - 1), &done, nullptr);
    }
};

int walk(CONTEXT c, DWORD64* out) {   // of a thread that waits
    int n = 0;
    __try {
        while (n < kFrames && c.Rip) {
            out[n++] = c.Rip;
            DWORD64 base = 0, frame = 0;
            void* data = nullptr;
            if (const auto entry = RtlLookupFunctionEntry(c.Rip, &base, nullptr)) RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, entry, &c, &data, &frame, nullptr);
            else {   // it keeps nothing, or it was a jump to where no function is
                c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
                c.Rsp += 8;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}

const IMAGE_NT_HEADERS* header(HMODULE module) {
    const auto base = reinterpret_cast<const std::uint8_t*>(module);
    return reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
}

GUID symbols_of_this() {   // the mark the linker gave this program and its .pdb
    const auto base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto& at = header(GetModuleHandleW(nullptr))->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    const auto* d = reinterpret_cast<const IMAGE_DEBUG_DIRECTORY*>(base + at.VirtualAddress);
    for (DWORD i = 0; at.VirtualAddress && i < at.Size / sizeof *d; ++i)
        if (d[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW && !std::memcmp(base + d[i].AddressOfRawData, "RSDS", 4)) {
            GUID g;
            std::memcpy(&g, base + d[i].AddressOfRawData + 4, sizeof g);
            return g;
        }
    return {};
}

void put_guid(const Out& out, const GUID& g) {
    out("%08lx-%04x-%04x-", g.Data1, g.Data2, g.Data3);
    for (const auto b : g.Data4) out("%02x", b);
}

SYSTEMTIME local(ULONGLONG at) {
    const FILETIME f{static_cast<DWORD>(at), static_cast<DWORD>(at >> 32)};
    SYSTEMTIME utc{}, here_{};
    FileTimeToSystemTime(&f, &utc);
    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &here_);
    return here_;
}

const char* meaning(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "memory that is not there (access violation)";
    case EXCEPTION_STACK_OVERFLOW: return "the stack is full";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "an instruction that does not exist";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a division by zero";
    case EXCEPTION_IN_PAGE_ERROR: return "a page that could not be read from the disk";
    case EXCEPTION_BREAKPOINT: return "a breakpoint";
    case kThrown: return "an exception that nobody caught";
    default: return "a fault of the processor or of Windows";
    }
}

void write_before(const Out& out, const Black& b, ULONGLONG until) {
    out("\nWhat it did last, the newest at the end\n");
    const unsigned count = b.notes, first = count > kNotes ? count - kNotes : 0;
    for (unsigned i = first; i < count; ++i) {
        const auto& n = b.note[i % kNotes];
        if (!n.at) continue;
        const auto t = local(n.at);
        out("  %02u:%02u:%02u.%03u  %6.1f s before  %s\n", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, until > n.at ? (until - n.at) / 1e7 : 0., n.text);
    }
}

void head(const Out& out, const char* how, ULONGLONG at) {
    const auto t = local(at);
    SYSTEMTIME utc{};
    const FILETIME f{static_cast<DWORD>(at), static_cast<DWORD>(at >> 32)};
    FileTimeToSystemTime(&f, &utc);
    out("UzCatalog %s on %04u-%02u-%02u at %02u:%02u:%02u (%02u:%02u:%02u UTC)\n\n", how, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, utc.wHour, utc.wMinute, utc.wSecond);
}

void write_open(const Out& out, const Black& b) {
    out("Open:     %s, tab %s%s%s\n", b.model[0] ? b.model : "nothing", b.tab[0] ? b.tab : "none", b.more[0] ? "; " : "", b.more);
}

void write_log(HANDLE file, ULONGLONG at) {
    const Out out{file};
    const auto& a = asked;
    head(out, a.goes_on ? "went on after a fault" : "fell", at);
    out("What:     %s", a.what);
    if (a.pointers && !a.from_throw) {
        const auto& r = *a.pointers->ExceptionRecord;
        if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION || r.ExceptionCode == EXCEPTION_IN_PAGE_ERROR)
            out(", %s at %016llx", r.ExceptionInformation[0] == 0 ? "it was read" : r.ExceptionInformation[0] == 1 ? "it was written" : "it was to be run", static_cast<unsigned long long>(r.ExceptionInformation[1]));
        if (r.ExceptionCode) out(", code %08lx", r.ExceptionCode);
    }
    out("\n");
    if (a.words[0]) out("Words:    %s\n", a.words);
    out("Where:    %s\n", kUnread + 2);
    out("Thread:   %lu, %s\n", a.thread, name_of(a.thread));
    const auto built = local((ULONGLONG{header(GetModuleHandleW(nullptr))->FileHeader.TimeDateStamp} + 11644473600ull) * 10000000ull);
    out("Version:  Toolbox %s, built %04u-%02u-%02u %02u:%02u\n", CATALOG_VERSION, built.wYear, built.wMonth, built.wDay, built.wHour, built.wMinute);
    const auto ran = (at - black->started) / 10000000;
    out("Running:  %llu h %02llu min %02llu s, as %s\n", ran / 3600, ran / 60 % 60, ran % 60, run_name);
    write_open(out, *black);
    MEMORYSTATUSEX m{sizeof m};
    GlobalMemoryStatusEx(&m);
    PROCESS_MEMORY_COUNTERS_EX p{sizeof p};
    K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&p), sizeof p);
    const double gb = 1024. * 1024 * 1024;
    out("Program:  %.2f GB of memory, %.2f GB of the video card\n", p.PrivateUsage / gb, black->card_used / gb);
    out("Machine:  %.1f of %.1f GB of memory free; Windows can promise %.1f GB more\n", m.ullAvailPhys / gb, m.ullTotalPhys / gb, m.ullAvailPageFile / gb);
    out("Symbols:  ");
    put_guid(out, symbols_of_this());
    out("\n\nCall stack\n%s\n", kUnread);
    if (a.thrown && a.thrown->at && !a.from_throw) out("%s%.1f s before: %s\n", kLast, (at - a.thrown->at) / 1e7, a.thrown->words);
    write_before(out, *black, at);

    out("\nAddresses\n");
    static DWORD64 frame[kFrames];
    int count = 0;
    if (a.from_throw) for (int i = 0; i < a.thrown->count; ++i) frame[count++] = reinterpret_cast<DWORD64>(a.thrown->frame[i]);
    else if (a.pointers) count = walk(*a.pointers->ContextRecord, frame);
    static wchar_t file_name[MAX_PATH * 2];
    static char narrow[MAX_PATH * 4];
    for (int i = 0; i < count; ++i) {
        void* base = nullptr;
        RtlPcToFileHeader(reinterpret_cast<void*>(frame[i]), &base);
        narrow[0] = 0;
        if (base) {
            GetModuleFileNameW(static_cast<HMODULE>(base), file_name, static_cast<DWORD>(std::size(file_name)));
            WideCharToMultiByte(CP_UTF8, 0, file_name, -1, narrow, sizeof narrow, nullptr, nullptr);
        }
        out("  %016llx +%llx %s\n", static_cast<unsigned long long>(frame[i]), static_cast<unsigned long long>(base ? frame[i] - reinterpret_cast<DWORD64>(base) : 0), narrow);
    }
    FlushFileBuffers(file);
}

void serve() {   // the witness: a fall or a fault was told
    static wchar_t path[MAX_PATH * 3], line[MAX_PATH * 12], model[600], tab[64];
    const auto at = now();
    const auto t = local(at);
    CreateDirectoryW(folder, nullptr);
    swprintf_s(path, L"%s\\%04u-%02u-%02u-%02u%02u%02u-%hs-%lu.txt", folder, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, asked.goes_on ? asked.kind : run_name, GetCurrentProcessId());
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    write_log(file, at);
    CloseHandle(file);
    if (!asked.goes_on) black->process = 0;   // it is told: nothing is left for after_a_hard_end()
    MultiByteToWideChar(CP_UTF8, 0, black->model, -1, model, static_cast<int>(std::size(model)));
    MultiByteToWideChar(CP_UTF8, 0, black->tab, -1, tab, static_cast<int>(std::size(tab)));
    int n = swprintf_s(line, L"\"%s\" --root \"%s\" --fell \"%s\"", self, root_of, path);
    if (!asked.goes_on) n += swprintf_s(line + n, std::size(line) - n, L" --process %lu --thread %lu --pointers %llu", GetCurrentProcessId(), asked.thread, static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(asked.pointers)));
    if (!asked.goes_on && is_window) n += swprintf_s(line + n, std::size(line) - n, L" --again");
    if (!asked.goes_on && is_window && model[0]) n += swprintf_s(line + n, std::size(line) - n, L" --model \"%s\"", model);
    if (!asked.goes_on && is_window && tab[0]) n += swprintf_s(line + n, std::size(line) - n, L" --tab %s", tab);
    if (!asked.goes_on && is_window && through) n += swprintf_s(line + n, std::size(line) - n, L" --backend %s", through);
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION made{};
    if (!CreateProcessW(self, line, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, root_of, &startup, &made)) return;
    if (!asked.goes_on) {
        AllowSetForegroundWindow(made.dwProcessId);
        const HANDLE either[] = {dumped, made.hProcess};
        WaitForMultipleObjects(2, either, FALSE, kPatience - 5000);
    }
    CloseHandle(made.hThread);
    CloseHandle(made.hProcess);
}

bool give(const Asked& a) {   // to the witness, and waits until it has done with it
    if (!witness || GetCurrentThreadId() == witness) return false;
    if (!a.goes_on && falling.exchange(true)) {   // another thread fell first
        WaitForSingleObject(GetCurrentProcess(), kPatience);
        return false;
    }
    for (int i = 0; busy.exchange(true); ++i) {
        if (a.goes_on || i > 500) return false;
        Sleep(10);
    }
    asked = a;
    ResetEvent(ready);
    SetEvent(ask);
    const bool done = WaitForSingleObject(ready, kPatience) == WAIT_OBJECT_0;
    if (done && a.goes_on) busy = false;
    return done;
}

void end(DWORD code) { TerminateProcess(GetCurrentProcess(), code); }   // without Windows' own report: ours is written

LONG WINAPI unhandled(EXCEPTION_POINTERS* p) {
    static Asked a;   // the stack may be full
    if (!falling) {
        a.what = meaning(p->ExceptionRecord->ExceptionCode);
        a.words[0] = 0;
        if (p->ExceptionRecord->ExceptionCode == kThrown) strncpy_s(a.words, thrown.words, _TRUNCATE);
        a.pointers = p;
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    if (!give(a)) return EXCEPTION_CONTINUE_SEARCH;   // then Windows keeps its dump
    end(p->ExceptionRecord->ExceptionCode);
    return EXCEPTION_CONTINUE_SEARCH;
}

__declspec(noinline) void from_here(const char* what, const char* words, DWORD code) {
    static EXCEPTION_RECORD record;
    static CONTEXT context;
    static EXCEPTION_POINTERS pointers{&record, &context};
    static Asked a;
    if (!falling) {
        RtlCaptureContext(&context);
        record.ExceptionAddress = reinterpret_cast<void*>(context.Rip);
        a.what = what;
        strncpy_s(a.words, words, _TRUNCATE);
        a.pointers = &pointers;
        a.thrown = &thrown;
        a.thread = GetCurrentThreadId();
    }
    give(a);
    end(code);
}

void aborted(int) { from_here("std::terminate or abort", "", 3); }
void pure_call() { from_here("a virtual function that has no body", "", 3); }
void wrong_parameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned, std::uintptr_t) { from_here("a wrong parameter for a function of the C library", "", 3); }

// The words of what was thrown, if it is a std::exception: found as catch would do it.
void words_of(const EXCEPTION_RECORD& r, char* out, std::size_t size) {
    struct Kind { int properties, type, member, base, base_of; };
    __try {
        const auto image = r.ExceptionInformation[3];
        const auto* info = reinterpret_cast<const int*>(r.ExceptionInformation[2]);
        if (!image || !info) return;
        const auto* kinds = reinterpret_cast<const int*>(image + info[3]);
        for (int i = 0; i < kinds[0]; ++i) {
            const auto* k = reinterpret_cast<const Kind*>(image + kinds[1 + i]);
            const auto* name = reinterpret_cast<const char*>(image + k->type + 16);
            if (i == 0) strncpy_s(out, size, name, _TRUNCATE);
            if (std::strcmp(name, ".?AVexception@std@@") || k->base != -1) continue;
            strncpy_s(out, size, reinterpret_cast<const std::exception*>(r.ExceptionInformation[1] + k->member)->what(), _TRUNCATE);
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

LONG CALLBACK first_look(EXCEPTION_POINTERS* p) {
    if (p->ExceptionRecord->ExceptionCode != kThrown || p->ExceptionRecord->NumberParameters < 4) return EXCEPTION_CONTINUE_SEARCH;
    thrown.count = RtlCaptureStackBackTrace(0, kFrames, thrown.frame, nullptr);
    thrown.at = now();
    thrown.words[0] = 0;
    words_of(*p->ExceptionRecord, thrown.words, sizeof thrown.words);
    return EXCEPTION_CONTINUE_SEARCH;
}

std::wstring own_path() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

std::string bytes_of(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string utf8(const fs::path& p) {
    const auto s = p.u8string();
    return {s.begin(), s.end()};
}
fs::path from_utf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string after(const std::string& text, const std::string& name) {   // the rest of the line that begins with it
    const auto at = text.find("\n" + name);
    if (at == text.npos) return {};
    const auto from = text.find_first_not_of(' ', at + 1 + name.size());
    return text.substr(from, text.find('\n', from) - from);
}

}  // namespace

// ---- in the program that may fall

void watch(const fs::path& root, const char* run, bool window) {
    if (witness) return;
    const auto crash = fs::absolute(root) / "Pipeline/panel/cache/crash";
    std::error_code none;
    fs::create_directories(crash, none);
    wcscpy_s(folder, crash.c_str());
    wcscpy_s(root_of, fs::absolute(root).c_str());
    wcscpy_s(self, own_path().c_str());
    strcpy_s(run_name, run);
    is_window = window;
    if (window) {
        after_a_hard_end(crash);
        const HANDLE file = CreateFileW((crash / "window.run").c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (const HANDLE map = file == INVALID_HANDLE_VALUE ? nullptr : CreateFileMappingW(file, nullptr, PAGE_READWRITE, 0, sizeof(Black), nullptr)) {
            if (auto* at = static_cast<Black*>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Black)))) {
                std::memcpy(static_cast<void*>(at), &in_memory, sizeof(Black));
                black = at;
            }
            CloseHandle(map);
        }
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
    black->started = now();
    black->process = GetCurrentProcessId();
    ask = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    dumped = CreateEventW(nullptr, TRUE, FALSE, (L"Local\\UzCatalogFell-" + std::to_wstring(GetCurrentProcessId())).c_str());
    std::atomic<bool> stands = false;
    std::thread([&stands] {
        witness = GetCurrentThreadId();
        char warm[32];
        std::snprintf(warm, sizeof warm, "%.1f", 1.5);   // what the C library sets up at the first use is there
        stands = true;
        for (;;) {
            WaitForSingleObject(ask, INFINITE);
            serve();
            SetEvent(ready);
        }
    }).detach();
    while (!stands) Sleep(0);
    AddVectoredExceptionHandler(1, first_look);
    SetUnhandledExceptionFilter(unhandled);
    std::signal(SIGABRT, aborted);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _set_purecall_handler(pure_call);
    _set_invalid_parameter_handler(wrong_parameter);
    note("the program starts");
}

void over() {
    black->process = 0;   // nothing is left for after_a_hard_end()
}

void here(const char* name) {
    ULONG room = 64 * 1024;
    SetThreadStackGuarantee(&room);
    const int at = thread_count.fetch_add(1) % kThreads;
    threads[at].name = name;
    threads[at].id = GetCurrentThreadId();
}

void note(const char* format, ...) {
    auto& n = black->note[black->notes.fetch_add(1) % kNotes];
    n.at = 0;
    n.thread = GetCurrentThreadId();
    va_list v;
    va_start(v, format);
    std::vsnprintf(n.text, sizeof n.text, format, v);
    va_end(v);
    n.at = now();
}

void now_open(const std::string& model, const char* tab, const char* more) {
    strncpy_s(black->model, model.c_str(), _TRUNCATE);
    strncpy_s(black->tab, tab, _TRUNCATE);
    strncpy_s(black->more, more, _TRUNCATE);
}

void card_of(uz::IRHIDevice* d) {
    if (d) through = d->GetBackend() == uz::RHIBackend::DX12 ? L"d3d12" : L"d3d11";
    device = d;
}
void card_used(std::uint64_t bytes) { black->card_used = bytes; }

void card(HRESULT hr, const char* doing) {
    const bool lost = hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
    if (!lost && hr != E_OUTOFMEMORY) return;
    static std::atomic<ULONGLONG> last[2];
    const auto t = GetTickCount64() + 60000;   // never 0
    if (const auto before = last[lost].load(); before && t - before < 60000) return;
    last[lost] = t;
    const auto* reason = [&] {
        auto* d = device.load();
        const HRESULT why = lost && d ? d->GetRemovedReason() : hr;
        switch (why) {
        case DXGI_ERROR_DEVICE_HUNG: return "DXGI_ERROR_DEVICE_HUNG: it took too long over what this program sent";
        case DXGI_ERROR_DEVICE_REMOVED: return "DXGI_ERROR_DEVICE_REMOVED: it was taken away, or its driver was renewed";
        case DXGI_ERROR_DEVICE_RESET: return "DXGI_ERROR_DEVICE_RESET: a wrong command stopped it";
        case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR: the driver fell";
        case E_OUTOFMEMORY: return "E_OUTOFMEMORY: it has no room";
        case S_OK: return "the card says that nothing is wrong with it";
        default: return "a reason that this program does not know";
        }
    }();
    note("the video card: %s (%08lx, %s)", reason, hr, doing);
    static thread_local CONTEXT context;
    static thread_local EXCEPTION_RECORD record;
    static thread_local EXCEPTION_POINTERS pointers;
    pointers = {&record, &context};
    RtlCaptureContext(&context);
    Asked a;
    a.what = lost ? "the video card was lost" : "the video card is full";
    std::snprintf(a.words, sizeof a.words, "%s (%08lx, %s)", reason, hr, doing);
    a.pointers = &pointers;
    a.thread = GetCurrentThreadId();
    a.goes_on = true;
    a.kind = lost ? "card-lost" : "card-full";
    give(a);
}

bool caught(const char* why) {
    Asked a;
    a.what = "an exception ended the program";
    strncpy_s(a.words, why, _TRUNCATE);
    a.thrown = &thrown;
    a.from_throw = true;
    a.thread = GetCurrentThreadId();
    return give(a);
}

// ---- falling on purpose

namespace {
struct Half {   // calls what is not there yet
    Half() { call(); }
    virtual ~Half() = default;
    void call() { body(); }
    virtual void body() = 0;
};
struct Whole : Half { void body() override {} };

#pragma warning(suppress : 4717)
__declspec(noinline) int deeper(volatile int* from) {
    volatile int room[1000];
    room[0] = from[0] + 1;
    return deeper(room) + room[0];
}
}  // namespace

void test(const std::string& kind) {
    note("a test of the crash log: %s", kind.c_str());
    if (kind == "memory") *reinterpret_cast<volatile int*>(8) = 1;
    if (kind == "terminate") std::terminate();
    if (kind == "throw") throw std::runtime_error("a test of the crash log");
    if (kind == "purecall") Whole();
    if (kind == "parameter") std::printf(nullptr);
    if (kind == "stack") { volatile int from[1] = {}; std::exit(deeper(from)); }
    if (kind == "heap") RaiseFailFastException(nullptr, nullptr, 0);   // as Windows ends a program whose memory is broken: nothing of ours runs any more
    if (kind == "card") {
        card(DXGI_ERROR_DEVICE_REMOVED, "a test");
        over();
        std::exit(0);
    }
    throw std::runtime_error("--crash-test does not know " + kind);
}

// ---- in the one that reads

namespace {

struct Symbols {   // of one log
    HANDLE key = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x5a5a));
    std::map<std::string, DWORD64> bases;
    DWORD64 next = 0x100000000;
    fs::path own, pdb;

    Symbols(const fs::path& program, const std::string& mark) : own(program) {
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS | SYMOPT_NO_PROMPTS);
        SymInitializeW(key, L"", FALSE);
        std::error_code none;
        for (const auto& f : fs::directory_iterator(program.parent_path(), none)) {   // a program that was replaced while it ran has its symbols beside it under another name
            if (f.path().extension() != ".pdb") continue;
            SYMSRV_INDEX_INFOW info{sizeof info};
            if (!SymSrvGetFileIndexInfoW(f.path().c_str(), &info, 0)) continue;
            char text[40];
            const auto& g = info.guid;
            std::snprintf(text, sizeof text, "%08lx-%04x-%04x-%02x%02x%02x%02x%02x%02x%02x%02x", g.Data1, g.Data2, g.Data3, g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
            if (mark == text) pdb = f.path();
        }
    }
    ~Symbols() { SymCleanup(key); }

    DWORD64 base_of(const std::string& module) {
        const auto [at, fresh] = bases.try_emplace(module, 0);
        if (!fresh) return at->second;
        const auto file = from_utf8(module);
        next += 0x40000000;
        if (_wcsicmp(file.filename().c_str(), own.filename().c_str()) == 0) at->second = pdb.empty() ? 0 : SymLoadModuleExW(key, nullptr, pdb.c_str(), nullptr, next, 0x20000000, nullptr, 0);
        else at->second = SymLoadModuleExW(key, nullptr, file.c_str(), nullptr, next, 0, nullptr, 0);
        return at->second;
    }

    struct Name { std::string function, line; };
    std::vector<Name> names(const std::string& module, DWORD64 offset, bool returns) {   // what was put into the function comes first
        const auto short_name = utf8(from_utf8(module).filename());
        char plain[64];
        std::snprintf(plain, sizeof plain, "+%llx", static_cast<unsigned long long>(offset));
        std::vector<Name> out;
        const auto base = module.empty() ? 0 : base_of(module);
        const bool ours = !pdb.empty() && _wcsicmp(from_utf8(module).filename().c_str(), own.filename().c_str()) == 0;
        const DWORD64 at = base + offset - (returns ? 1 : 0);
        alignas(SYMBOL_INFOW) char room[sizeof(SYMBOL_INFOW) + 600 * sizeof(wchar_t)];
        auto& s = *reinterpret_cast<SYMBOL_INFOW*>(room);
        const auto fresh = [&] { std::memset(room, 0, sizeof room); s.SizeOfStruct = sizeof(SYMBOL_INFOW); s.MaxNameLen = 599; };
        IMAGEHLP_LINEW64 l{sizeof l};
        DWORD64 away = 0;
        DWORD column = 0;
        const auto line = [&] { return utf8(fs::path(l.FileName).filename()) + ":" + std::to_string(l.LineNumber); };
        if (ours) {
            DWORD context = 0, index = 0;
            const DWORD within = SymAddrIncludeInlineTrace(key, at);
            if (within && SymQueryInlineTrace(key, at, INLINE_FRAME_CONTEXT_INIT, at, at, &context, &index))
                for (DWORD i = 0; i < within; ++i) {
                    fresh();
                    if (!SymFromInlineContextW(key, at, context + i, &away, &s)) continue;
                    const bool known = SymGetLineFromInlineContextW(key, at, context + i, 0, &column, &l);
                    out.push_back({utf8(fs::path(s.Name)), known ? line() : ""});
                }
        }
        fresh();
        if (base && SymFromAddrW(key, at, &away, &s) && (ours || away < 0x2000)) {
            const bool known = ours && SymGetLineFromAddrW64(key, at, &column, &l);
            out.push_back({utf8(fs::path(s.Name)) + (ours ? "" : "  " + short_name), known ? line() : ""});
        } else out.push_back({short_name.empty() ? "no module" : short_name + plain, ""});
        return out;
    }
};

std::string card_now() {   // of all programs
    const auto library = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) return {};
    struct Memory { unsigned long long total, free, used; } m{};
    void* one = nullptr;
    const auto call = [&](const char* name) { return GetProcAddress(library, name); };
    const auto init = reinterpret_cast<int (*)()>(call("nvmlInit_v2"));
    const auto get = reinterpret_cast<int (*)(unsigned, void**)>(call("nvmlDeviceGetHandleByIndex_v2"));
    const auto memory = reinterpret_cast<int (*)(void*, Memory*)>(call("nvmlDeviceGetMemoryInfo"));
    if (!init || !get || !memory || init() || get(0, &one) || memory(one, &m)) return {};
    char text[120];
    std::snprintf(text, sizeof text, "Card:     %.1f of %.1f GB in use by all programs, a moment later\n", m.used / 1073741824., m.total / 1073741824.);
    return text;
}

bool is_log(const fs::path& file) { return file.extension() == ".txt" && file.filename().native().size() > 18; }
std::string stem_of(const fs::path& log) { return utf8(log.stem()); }
bool of_window(const fs::path& log) { return stem_of(log).find("-window-") != std::string::npos; }

std::vector<fs::path> logs_in(const fs::path& where) {   // the newest first
    std::vector<fs::path> out;
    std::error_code none;
    for (const auto& f : fs::directory_iterator(where, none)) if (is_log(f.path())) out.push_back(f.path());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.filename() > b.filename(); });
    return out;
}

std::time_t time_of(const fs::path& log) {
    std::tm t{};
    if (std::sscanf(stem_of(log).c_str(), "%4d-%2d-%2d-%2d%2d%2d", &t.tm_year, &t.tm_mon, &t.tm_mday, &t.tm_hour, &t.tm_min, &t.tm_sec) != 6) return 0;
    t.tm_year -= 1900;
    --t.tm_mon;
    t.tm_isdst = -1;
    return std::mktime(&t);
}

bool runs(DWORD process) {
    const HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, process);
    const bool out = p && WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    if (p) CloseHandle(p);
    return out;
}

}  // namespace

std::optional<fs::path> reader() {
    int count = 0;
    LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count);
    std::map<std::wstring, std::wstring> a;
    for (int i = 1; i + 1 < count; ++i) if (!wcsncmp(list[i], L"--", 2)) a[list[i]] = list[i + 1];
    LocalFree(list);
    if (!a.contains(L"--fell")) return {};
    const fs::path log = a[L"--fell"];
    const auto number = [&](const wchar_t* name) { return a.contains(name) ? std::wcstoull(a[name].c_str(), nullptr, 10) : 0; };
    const auto process = static_cast<DWORD>(number(L"--process"));
    try { finish(log, process, static_cast<DWORD>(number(L"--thread")), number(L"--pointers")); } catch (const std::exception&) {}   // what was written stays
    if (const HANDLE p = process ? OpenProcess(SYNCHRONIZE, FALSE, process) : nullptr) {
        WaitForSingleObject(p, 15000);
        CloseHandle(p);
    }
    return log;
}

void finish(const fs::path& log, DWORD process, DWORD thread, std::uint64_t pointers) {
    std::string dump_line;
    if (process) {
        if (const HANDLE p = OpenProcess(PROCESS_ALL_ACCESS, FALSE, process)) {
            auto file = log;
            file.replace_extension(".dmp");
            const HANDLE out = CreateFileW(file.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            MINIDUMP_EXCEPTION_INFORMATION what{thread, reinterpret_cast<EXCEPTION_POINTERS*>(static_cast<std::uintptr_t>(pointers)), TRUE};
            const auto kind = static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
            const bool ok = out != INVALID_HANDLE_VALUE && MiniDumpWriteDump(p, process, out, kind, pointers ? &what : nullptr, nullptr, nullptr);
            if (out != INVALID_HANDLE_VALUE) CloseHandle(out);
            dump_line = "Dump:     " + (ok ? utf8(file.filename()) : std::string("could not be written")) + "\n";
            CloseHandle(p);
        }
        if (const HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, (L"Local\\UzCatalogFell-" + std::to_wstring(process)).c_str())) {   // what fell can go
            SetEvent(e);
            CloseHandle(e);
        }
    }
    auto text = bytes_of(log);
    const auto list = text.find("\nAddresses\n");
    if (list != text.npos && text.find(kUnread) != text.npos) {
        Symbols symbols(own_path(), after(text, "Symbols:"));
        std::istringstream in(text.substr(list + 11));
        struct Row { std::string text; bool ours; };
        std::vector<Row> rows;
        std::string where;
        bool first = true, uncaught = false;
        int number = 0;
        for (std::string line; std::getline(in, line); first = false) {
            unsigned long long address = 0, offset = 0;
            int used = 0;
            if (std::sscanf(line.c_str(), " %llx +%llx %n", &address, &offset, &used) != 2) continue;
            const auto names = symbols.names(line.substr(std::min<std::size_t>(used, line.size())), offset, !first);
            for (std::size_t i = 0; i < names.size(); ++i) {
                const auto& n = names[i];
                const bool way_here = n.function.starts_with("catalog::fall::") && n.function != "catalog::fall::test" && n.function.find("deeper") == n.function.npos && n.function.find("Half") == n.function.npos;
                const bool thrower = n.function.starts_with("CxxThrowException") || n.function.starts_with("_CxxThrowException");
                uncaught = uncaught || thrower;
                if (way_here || thrower) {   // all until now is how it got from the fault to the log
                    rows.clear();
                    where.clear();
                    number = 0;
                    continue;
                }
                char at[16];
                std::snprintf(at, sizeof at, i + 1 < names.size() ? "      " : "  %2d  ", number);
                rows.push_back({at + n.function + (n.line.empty() ? "" : "  " + n.line), !n.line.empty()});
                if (where.empty() && !n.line.empty() && n.function.find("catalog::") != n.function.npos && !n.function.starts_with("std::")) where = n.function + "  " + n.line;
                if (i + 1 == names.size()) ++number;
            }
        }
        std::string stack;
        for (const auto& r : rows) stack += r.text + "\n";
        if (symbols.pdb.empty()) stack = "  no symbols of that program were found (UzCatalog.pdb beside it); the addresses are below\n" + stack;
        const auto swap = [&](const std::string& old, const std::string& with) { if (const auto at = text.find(old); at != text.npos) text.replace(at, old.size(), with); };
        std::string words;
        if (const auto at = text.find(kLast); uncaught && at != text.npos && text.find("\nWords:") == text.npos) {   // that one ended it
            const auto from = text.find(": ", at) + 2;
            words = "Words:    " + text.substr(from, text.find('\n', from) - from) + "\n";
        }
        swap("Where:    " + std::string(kUnread + 2) + "\n", words + (where.empty() ? "" : "Where:    " + where + "\n"));
        swap("Symbols:", dump_line + card_now() + "Symbols:");
        swap(std::string(kUnread) + "\n", stack);
        std::ofstream(log, std::ios::binary) << text;
    }
    const auto all = logs_in(log.parent_path());
    std::set<std::string> kept;
    for (std::size_t i = 0; i < all.size(); ++i) {
        std::error_code none;
        if (i < kKept) kept.insert(stem_of(all[i]));
        else fs::remove(all[i], none);
    }
    std::error_code none;
    std::vector<fs::path> lone;
    for (const auto& f : fs::directory_iterator(log.parent_path(), none)) if (f.path().extension() == ".dmp" && !kept.contains(utf8(f.path().stem()))) lone.push_back(f.path());
    for (const auto& f : lone) fs::remove(f, none);
}

bool opens_again(const fs::path& log) {
    for (const auto& other : logs_in(log.parent_path())) {
        if (!(other.filename() < log.filename()) || stem_of(other).find("-card-") != std::string::npos) continue;
        if (of_window(other) == of_window(log)) return std::difftime(time_of(log), time_of(other)) >= 60;
    }
    return true;
}

Told told(const fs::path& log) {
    const auto text = bytes_of(log);
    Told out;
    out.log = log;
    if (const auto t = time_of(log)) {
        char when[40];
        std::strftime(when, sizeof when, "%d %b, %H:%M:%S", std::localtime(&t));
        out.when = when;
    }
    out.what = after(text, "What:");
    if (const auto words = after(text, "Words:"); !words.empty()) out.what = words;
    out.where = after(text, "Where:");
    return out;
}

void tell(const fs::path& log) {
    const auto t = told(log);
    const auto text = "The catalogue fell (" + t.when + ").\n\n" + t.what + (t.where.empty() ? "" : "\n" + t.where) + "\n\nThe log: " + utf8(log) + "\n\nIt had fallen less than a minute before, so it was not opened again. Look at the log now?";
    if (MessageBoxW(nullptr, from_utf8(text).c_str(), L"Catalogue", MB_YESNO | MB_ICONERROR | MB_SETFOREGROUND) == IDYES) ShellExecuteW(nullptr, L"open", log.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

std::optional<Told> untold(const fs::path& where) {
    const auto last = from_utf8(bytes_of(where / "seen"));
    for (const auto& log : logs_in(where)) {
        if (!of_window(log)) continue;
        if (log.filename() <= last) return {};
        if (bytes_of(log).find(kUnread) != std::string::npos) finish(log);   // nobody read it at the time
        return told(log);
    }
    return {};
}

void seen(const fs::path& log) { std::ofstream(log.parent_path() / "seen", std::ios::binary) << utf8(log.filename()); }

void after_a_hard_end(const fs::path& where) {
    const auto file = where / "window.run";
    const auto text = bytes_of(file);
    if (text.size() != sizeof(Black)) return;
    static Black last;
    std::memcpy(static_cast<void*>(&last), text.data(), sizeof last);
    if (!last.process || runs(last.process)) return;
    std::error_code none;
    fs::remove(file, none);
    const wchar_t* local_data = _wgetenv(L"LOCALAPPDATA");
    const auto dump = fs::path(local_data ? local_data : L"") / "CrashDumps" / (fs::path(own_path()).filename().wstring() + L"." + std::to_wstring(last.process) + L".dmp");
    const auto written = fs::last_write_time(dump, none);
    if (none) return;   // somebody ended it, or the computer went off: it did not fall
    const auto at = static_cast<ULONGLONG>(written.time_since_epoch().count());   // of this library the ticks of Windows
    const auto t = local(at);
    char name[120];
    std::snprintf(name, sizeof name, "%04u-%02u-%02u-%02u%02u%02u-window-%lu.txt", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, last.process);
    const HANDLE log = CreateFileW((where / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE) return;
    const Out out{log};
    head(out, "was ended by Windows", at);
    out("What:     Windows ended it at once, as it does when the memory of a program is broken; it could write nothing itself\n");
    write_open(out, last);
    out("Dump:     %s\n", utf8(dump).c_str());
    write_before(out, last, at);
    CloseHandle(log);
}

}  // namespace catalog::fall
