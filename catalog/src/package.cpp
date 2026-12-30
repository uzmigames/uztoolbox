#include "package.hpp"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include "uzasset/posix.hpp"
#include <cwctype>
#include <strings.h>
#include <unistd.h>
#endif
#define ZSTD_STATIC_LINKING_ONLY   // for ZSTD_c_stableInBuffer
#include <zstd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace catalog::package {
namespace fs = std::filesystem;
using nlohmann::json;
namespace {

constexpr char kMagic[9] = "UZPACK\r\n";
constexpr std::uint32_t kVersion = 1;
constexpr std::uint64_t kStart = 64, kSolid = 64u << 20, kSmall = 4u << 20, kMost = 1ull << 40, kHeadMost = 1u << 30;
constexpr std::size_t kPart = 4096;                       // a smaller part is not worth its line in the list
constexpr std::string_view kFrame{"\x28\xB5\x2F\xFD", 4};   // how a zstd frame starts

struct Start {
    char magic[8];
    std::uint32_t version, kept;
    std::uint64_t length, head, packed, raw;
    std::uint8_t sha[16];   // of the packed head, its first half
};
static_assert(sizeof(Start) == kStart);

struct Piece { std::uint64_t at; std::uint32_t size, part; };   // these bytes of the file come next out of that part
static_assert(sizeof(Piece) == 16);

[[noreturn]] void fail(const std::string& why) { throw std::runtime_error(why); }
[[noreturn]] void damaged(const std::string& why) { fail("The package is damaged or incomplete: " + why + ". Copy or download it again."); }
// Where a package may write: into the one creature, and into the previews that the catalogue keeps of it. Never beside them: the scripts of the project are started by the catalogue.
bool places(const std::string& id) {
    const auto first = id.substr(0, id.find('/'));
    return safe(id) && first != id && (first == "Creatures" || first == "Races" || first == "Environments" || first == "VFX" || first == "Equipment");
}
bool belongs(const std::string& path, const std::string& id) {
    return safe(path) && (path.starts_with(id + '/') || (path.starts_with("Pipeline/panel/cache/glb/") && path.ends_with(".glb"))
                          || (path.starts_with("Pipeline/panel/cache/sets" + id.substr(id.find('/')) + '/') && path.ends_with(".uzset")));
}
std::string utf8(const fs::path& p) { const auto s = p.generic_u8string(); return {s.begin(), s.end()}; }
fs::path wide(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())).make_preferred(); }   // a path behind \\?\ knows no /

fs::path far_path(const fs::path& p) {   // so that a path may be longer than 260 characters
#ifdef _WIN32
    const auto whole = fs::absolute(p).lexically_normal().make_preferred().wstring();
    return whole.starts_with(L"\\\\") ? fs::path(whole) : fs::path(L"\\\\?\\" + whole);
#else
    return fs::absolute(p).lexically_normal();
#endif
}

#ifdef _WIN32
class Sha {
    BCRYPT_HASH_HANDLE hash_ = nullptr;
public:
    Sha() { if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash_, nullptr, 0, nullptr, 0, 0)) fail("SHA-256 is not available"); }
    ~Sha() { BCryptDestroyHash(hash_); }
    Sha(const Sha&) = delete;
    Sha& operator=(const Sha&) = delete;
    void add(const void* data, std::size_t size) {
        for (auto p = static_cast<const char*>(data); size;) {
            const auto n = static_cast<ULONG>(std::min<std::size_t>(size, 1u << 30));
            if (BCryptHashData(hash_, reinterpret_cast<PUCHAR>(const_cast<char*>(p)), n, 0)) fail("SHA-256 failed");
            p += n;
            size -= n;
        }
    }
    std::array<std::uint8_t, 32> raw() {
        std::array<std::uint8_t, 32> out{};
        if (BCryptFinishHash(hash_, out.data(), 32, 0)) fail("SHA-256 failed");
        return out;
    }
    std::string text() {
        std::string s;
        for (const auto b : raw()) { s += "0123456789abcdef"[b >> 4]; s += "0123456789abcdef"[b & 15]; }
        return s;
    }
};

std::wstring small_letters(std::wstring s) { CharLowerBuffW(s.data(), static_cast<DWORD>(s.size())); return s; }
bool is_text(const std::string& s) { return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0; }   // UTF-8 without a fault
bool same_letters(const char* a, const char* b) { return !_stricmp(a, b); }
int own_number() { return static_cast<int>(GetCurrentProcessId()); }
enum class There { Nothing, Folder, Link, File };
There there(const fs::path& at) {
    const auto kind = GetFileAttributesW(at.c_str());
    if (kind == INVALID_FILE_ATTRIBUTES) return There::Nothing;
    if (kind & FILE_ATTRIBUTE_REPARSE_POINT) return There::Link;
    return kind & FILE_ATTRIBUTE_DIRECTORY ? There::Folder : There::File;
}
bool put(const fs::path& from, const fs::path& to) { return MoveFileExW(from.c_str(), to.c_str(), 0); }   // never over a file that is there
// The time of a file in a package: 100 ns since 1601, as Windows counts.
std::int64_t time_of(const fs::path& p) { return fs::last_write_time(p).time_since_epoch().count(); }
void set_time(const fs::path& p, std::int64_t t) { fs::last_write_time(p, fs::file_time_type(fs::file_time_type::duration(t))); }
#else
class Sha {
    uzasset::posix::Sha256 hash_;
public:
    void add(const void* data, std::size_t size) { hash_.update(data, size); }
    std::string text() { return hash_.hex(); }
    std::array<std::uint8_t, 32> raw() {
        const auto s = text();
        const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
        std::array<std::uint8_t, 32> out{};
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = static_cast<std::uint8_t>(digit(s[2 * i]) << 4 | digit(s[2 * i + 1]));
        return out;
    }
};

std::wstring small_letters(std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(std::towlower(static_cast<std::wint_t>(c))); return s; }   // names that differ in accented capitals alone are two files here
bool is_text(const std::string& s) {   // UTF-8 without a fault: nothing longer than it has to be, no halves of a pair, nothing past the last sign
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : 4;
        if (more == 4 || i + more >= s.size()) return false;
        for (std::size_t k = 1; k <= more; ++k) if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        const auto next = more ? static_cast<unsigned char>(s[i + 1]) : 0;
        if ((c == 0xE0 && next < 0xA0) || (c == 0xED && next > 0x9F) || (c == 0xF0 && next < 0x90) || (c == 0xF4 && next > 0x8F)) return false;
        i += more + 1;
    }
    return !s.empty();
}
bool same_letters(const char* a, const char* b) { return !strcasecmp(a, b); }
int own_number() { return static_cast<int>(getpid()); }
enum class There { Nothing, Folder, Link, File };
There there(const fs::path& at) {
    std::error_code none;
    switch (fs::symlink_status(at, none).type()) {
    case fs::file_type::none: case fs::file_type::not_found: return There::Nothing;
    case fs::file_type::directory: return There::Folder;
    case fs::file_type::symlink: return There::Link;
    default: return There::File;
    }
}
bool put(const fs::path& from, const fs::path& to) { return uzasset::posix::move_no_replace(from, to); }   // never over a file that is there
// The time of a file in a package: 100 ns since 1601, as Windows counts. Here a file counts single ns from 1970, so what is below 100 ns is lost.
using Ticks = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
constexpr std::int64_t kSince1601 = 116'444'736'000'000'000;
std::int64_t time_of(const fs::path& p) { return std::chrono::floor<Ticks>(std::chrono::file_clock::to_sys(fs::last_write_time(p)).time_since_epoch()).count() + kSince1601; }
void set_time(const fs::path& p, std::int64_t t) {
    const Ticks since(std::clamp<std::int64_t>(t, kSince1601 - 20'000'000'000'000'000, kSince1601 + 90'000'000'000'000'000) - kSince1601);   // 1906 to 2255: a package may say anything, and ns do not reach farther
    fs::last_write_time(p, std::chrono::file_clock::from_sys(std::chrono::sys_time<std::chrono::nanoseconds>(since)));
}
#endif

std::string read_part(std::ifstream& in, std::uint64_t at, std::uint64_t size) {
    std::string s(size, '\0');
    in.clear();
    in.seekg(static_cast<std::streamoff>(at));
    if (size && !in.read(s.data(), static_cast<std::streamsize>(size))) fail("a file ends too early");
    return s;
}

std::string read_file(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) fail("Cannot read " + utf8(file));
    in.seekg(0, std::ios::end);
    const auto size = static_cast<std::uint64_t>(in.tellg());
    return read_part(in, 0, size);
}

void write_file(const fs::path& file, std::string_view s) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out.write(s.data(), static_cast<std::streamsize>(s.size()));
    out.close();
    if (!out) fail("Cannot write " + utf8(file) + ": is the disk full?");
}

std::string sha_of_file(const fs::path& file, const Job& job) {
    std::ifstream in(file, std::ios::binary);
    if (!in) fail("Cannot read " + utf8(file));
    Sha sha;
    std::string part(4u << 20, '\0');
    while (in.read(part.data(), static_cast<std::streamsize>(part.size())), in.gcount()) {
        if (job.cancel && *job.cancel) fail("Stopped");   // one file may have gigabytes
        sha.add(part.data(), static_cast<std::size_t>(in.gcount()));
    }
    if (in.bad()) fail("Cannot read " + utf8(file));
    return sha.text();
}

struct Folder {   // of our own, gone when we are
    fs::path at;
    explicit Folder(fs::path p) : at(std::move(p)) { fs::remove_all(at); fs::create_directories(at); }
    ~Folder() { std::error_code none; fs::remove_all(at, none); }
};

// ---- the work, on several threads

struct Told {
    const Job& job;
    const char* what;
    std::uint64_t total, done = 0;
    std::mutex lock;
    void add(std::uint64_t n) {
        const std::lock_guard hold(lock);
        done += n;
        if (job.progress) job.progress(what, done, total);
    }
};

template <class Do> void each(const Job& job, std::size_t count, unsigned threads, Do&& run) {
    std::atomic<std::size_t> next = 0;
    std::atomic<bool> over = false;
    std::exception_ptr wrong;
    std::mutex lock;
    const auto work = [&] {
        while (!over) {
            const auto i = next++;
            if (i >= count) return;
            try {
                if (job.cancel && *job.cancel) fail("Stopped");
                run(i);
            } catch (...) {
                const std::lock_guard hold(lock);
                if (!wrong) wrong = std::current_exception();
                over = true;
            }
        }
    };
    std::vector<std::thread> all;
    for (unsigned i = 1; i < std::min<std::size_t>(std::max(1u, threads), count); ++i) all.emplace_back(work);
    work();
    for (auto& t : all) t.join();
    if (wrong) std::rethrow_exception(wrong);
}

// ---- zstd

std::size_t good(std::size_t code, const char* what) {
    if (ZSTD_isError(code)) fail(std::string(what) + ": " + ZSTD_getErrorName(code));
    return code;
}

std::string squeeze(std::string_view s, int level, bool whole_window, const std::atomic<bool>* cancel = nullptr) {
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> c(ZSTD_createCCtx(), ZSTD_freeCCtx);
    if (!c) fail("not enough memory");
    ZSTD_CCtx_setParameter(c.get(), ZSTD_c_compressionLevel, level);
    ZSTD_CCtx_setParameter(c.get(), ZSTD_c_checksumFlag, 1);
    if (whole_window && s.size() > (8u << 20)) {
        ZSTD_CCtx_setParameter(c.get(), ZSTD_c_windowLog, 27);
        ZSTD_CCtx_setParameter(c.get(), ZSTD_c_enableLongDistanceMatching, 1);
    }
    std::string out(ZSTD_compressBound(s.size()), '\0');
    if (!cancel) {
        out.resize(good(ZSTD_compress2(c.get(), out.data(), out.size(), s.data(), s.size()), "zstd"));
        return out;
    }
    // A block takes half a minute: in steps of a MB, so that whoever cancels does not wait for it.
    good(ZSTD_CCtx_setPledgedSrcSize(c.get(), s.size()), "zstd");
    good(ZSTD_CCtx_setParameter(c.get(), ZSTD_c_stableInBuffer, 1), "zstd");
    ZSTD_inBuffer in{s.data(), 0, 0};
    ZSTD_outBuffer to{out.data(), out.size(), 0};
    for (bool last = false; !last;) {
        if (*cancel) fail("Stopped");
        in.size = std::min(in.size + (1u << 20), s.size());
        last = in.size == s.size();
        while (good(ZSTD_compressStream2(c.get(), &to, &in, last ? ZSTD_e_end : ZSTD_e_continue), "zstd") && last) if (*cancel) fail("Stopped");
    }
    out.resize(to.pos);
    return out;
}

std::string project_frame(std::string_view s) { return squeeze(s, 3, false); }   // exactly as UzPainter writes a blob of its project

std::string expand(std::string_view s, std::uint64_t size) {
    std::string out(size, '\0');
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> d(ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (!d) fail("not enough memory");
    ZSTD_DCtx_setParameter(d.get(), ZSTD_d_windowLogMax, 27);
    const auto n = ZSTD_decompressDCtx(d.get(), out.data(), out.size(), s.data(), s.size());
    if (ZSTD_isError(n)) damaged(ZSTD_getErrorName(n));
    if (n != size) damaged("a block has another length than its head says");
    return out;
}

std::string planes(std::string_view s, std::size_t n) {   // the first bytes of all numbers, then the second ones...; what is left over stays at the end
    std::string out(s);
    const auto rows = s.size() / n;
    for (std::size_t k = 0; k < n; ++k) for (std::size_t i = 0; i < rows; ++i) out[k * rows + i] = s[i * n + k];
    return out;
}

std::string numbers(std::string_view s, std::size_t n) {
    std::string out(s);
    const auto rows = s.size() / n;
    for (std::size_t k = 0; k < n; ++k) for (std::size_t i = 0; i < rows; ++i) out[i * n + k] = s[k * rows + i];
    return out;
}

// How a blob is best packed, from three samples of it: the width of its numbers (1: as it is), or 0 for "it does not get smaller".
unsigned best_way(std::string_view s) {
    std::string sample;
    constexpr std::size_t take = 256u << 10;
    if (s.size() <= 3 * take) sample = s;
    else for (const auto part : {1, 3, 5}) sample += s.substr(s.size() / 6 * part / 16 * 16, take);
    std::size_t least = sample.size() - sample.size() / 100;
    unsigned way = 0;
    for (const unsigned n : {1u, 4u, 8u, 2u}) {
        const auto size = squeeze(n == 1 ? sample : planes(sample, n), 3, false).size();
        if (size < least - (way ? least / 50 : 0)) { least = size; way = n; }
    }
    return way;
}

// ---- files that are made of others

struct Part { std::string bytes; bool frame; };   // frame: in the file it stands as the frame of UzPainter
struct Apart { std::vector<Part> parts; std::vector<Piece> pieces; };

std::uint64_t big(const char* p, int n) { std::uint64_t v = 0; while (n--) v = v << 8 | static_cast<std::uint8_t>(*p++); return v; }

// The images of a GLB, as they stand in its buffer.
Apart images_of(std::string_view s) {
    Apart out;
    const auto word = [&](std::size_t at) { std::uint32_t v = 0; if (at + 4 <= s.size()) std::memcpy(&v, s.data() + at, 4); return v; };
    if (!s.starts_with("glTF") || word(16) != 0x4E4F534A) return out;
    const std::uint64_t length = word(12), buffer = 20 + length;
    if (buffer + 8 > s.size()) return out;
    const auto j = json::parse(s.substr(20, length), nullptr, false);
    if (j.is_discarded() || !j.contains("images") || !j.contains("bufferViews")) return out;
    std::set<std::uint64_t> seen;
    for (const auto& image : j["images"]) {
        const auto view = image.value("bufferView", std::uint64_t{~0ull});
        if (view >= j["bufferViews"].size()) continue;
        const auto& v = j["bufferViews"][view];
        const auto at = buffer + 8 + v.value("byteOffset", std::uint64_t{0}), size = v.value("byteLength", std::uint64_t{0});
        if (size < kPart || size > 0xFFFFFFFFu || at > s.size() || size > s.size() - at || !seen.insert(at).second) continue;
        out.pieces.push_back({at, static_cast<std::uint32_t>(size), static_cast<std::uint32_t>(out.parts.size())});
        out.parts.push_back({std::string(s.substr(at, size)), false});
    }
    return out;
}

// The blobs of an UzPainter project: a SQLite file, in whose table leaves the rows start and run on over chains of pages (sqlite.org/fileformat2.html).
Apart blobs_of(std::string_view s) {
    Apart out;
    if (!s.starts_with(std::string_view("SQLite format 3\0", 16)) || s.size() < 100) return out;
    std::uint64_t page = big(s.data() + 16, 2);
    if (page == 1) page = 65536;
    const std::uint64_t used = page - static_cast<std::uint8_t>(s[20]), count = page ? s.size() / page : 0;
    if (page < 512 || used < 480) return out;
    std::vector<bool> taken(count);
    const auto number = [&](std::uint64_t& at, std::uint64_t end) {   // SQLite's own, up to nine bytes
        std::uint64_t v = 0;
        for (int i = 0; i < 9 && at < end; ++i) {
            const auto b = static_cast<std::uint8_t>(s[at++]);
            if (i == 8) return v << 8 | b;
            v = v << 7 | (b & 127);
            if (b < 128) break;
        }
        return v;
    };
    for (std::uint64_t p = 0; p < count; ++p) {
        const std::uint64_t base = p * page, head = base + (p ? 0 : 100), end = base + used;
        if (taken[p] || s[head] != 0x0D) continue;
        const auto cells = big(s.data() + head + 3, 2);
        for (std::uint64_t c = 0; c < cells && head + 10 + 2 * c <= end; ++c) {
            std::uint64_t at = base + big(s.data() + head + 8 + 2 * c, 2);
            if (at >= end) continue;
            const auto size = number(at, end);
            number(at, end);
            const std::uint64_t most = used - 35;
            if (size <= most || size > s.size()) continue;   // a row on one page has nothing worth it
            const std::uint64_t least = (used - 12) * 32 / 255 - 23, rest = least + (size - least) % (used - 4), local = rest <= most ? rest : least;
            if (at + local + 4 > end) continue;
            std::vector<std::pair<std::uint64_t, std::uint64_t>> runs{{at, local}};
            std::vector<std::uint64_t> chain;
            std::uint64_t left = size - local, next = big(s.data() + at + local, 4);
            for (; left && next && next <= count && !taken[next - 1]; ) {
                const auto from = (next - 1) * page, n = std::min(left, used - 4);
                chain.push_back(next - 1);
                taken[next - 1] = true;
                runs.emplace_back(from + 4, n);
                left -= n;
                next = big(s.data() + from, 4);
            }
            if (left) { for (const auto q : chain) taken[q] = false; continue; }
            std::string row;
            row.reserve(size);
            for (const auto& [from, n] : runs) row.append(s.substr(from, n));
            // the row: length of its head, the kinds of its columns, the columns
            std::uint64_t h = 0;
            const auto small = [&]() { std::uint64_t v = 0; for (int i = 0; i < 9 && h < row.size(); ++i) { const auto b = static_cast<std::uint8_t>(row[h++]); if (i == 8) return v << 8 | b; v = v << 7 | (b & 127); if (b < 128) break; } return v; };
            const auto columns = small();
            std::uint64_t column = columns;
            while (h < columns && h < row.size()) {
                const auto kind = small();
                static constexpr std::uint64_t fixed[12] = {0, 1, 2, 3, 4, 6, 8, 8, 0, 0, 0, 0};
                const std::uint64_t n = kind < 12 ? fixed[kind] : (kind - 12) / 2, from = column;
                if (n > row.size() || from > row.size() - n) break;
                column += n;
                if (kind < 12 || kind % 2 || n < kPart) continue;
                const std::string_view frame(row.data() + from, n);
                if (!frame.starts_with(kFrame)) continue;
                const auto whole = ZSTD_getFrameContentSize(frame.data(), frame.size());
                if (whole == ZSTD_CONTENTSIZE_ERROR || whole == ZSTD_CONTENTSIZE_UNKNOWN || whole > (4ull << 30)) continue;
                std::string bytes(whole, '\0');
                if (ZSTD_decompress(bytes.data(), bytes.size(), frame.data(), frame.size()) != whole || project_frame(bytes) != frame) continue;
                const auto part = static_cast<std::uint32_t>(out.parts.size());
                std::uint64_t row_at = 0;
                for (const auto& [start, length] : runs) {
                    const auto a = std::max(row_at, from), b = std::min(row_at + length, from + n);
                    if (a < b) out.pieces.push_back({start + (a - row_at), static_cast<std::uint32_t>(b - a), part});
                    row_at += length;
                }
                out.parts.push_back({std::move(bytes), true});
            }
        }
    }
    return out;
}

// The parts laid at their places, and `rest` in what is left between them. The pieces of a part come in the order of its bytes, which need
// not be the order of the file: a SQLite file uses its free pages again.
std::string together(std::uint64_t size, std::string_view rest, std::string_view pieces, const std::vector<std::string>& parts) {
    if (pieces.size() % sizeof(Piece)) damaged("a list of parts");
    std::vector<Piece> all(pieces.size() / sizeof(Piece));
    if (!all.empty()) std::memcpy(all.data(), pieces.data(), pieces.size());
    std::string out(size, '\0');
    std::vector<std::uint64_t> read(parts.size());
    for (const auto& p : all) {
        if (p.part >= parts.size() || p.at > size || p.size > size - p.at || p.size > parts[p.part].size() - read[p.part]) damaged("the parts of a file do not fit");
        std::memcpy(out.data() + p.at, parts[p.part].data() + read[p.part], p.size);
        read[p.part] += p.size;
    }
    std::sort(all.begin(), all.end(), [](const Piece& x, const Piece& y) { return x.at < y.at; });
    all.push_back({size, 0, 0});
    std::uint64_t at = 0, from = 0;
    for (const auto& p : all) {
        if (p.at < at || p.at - at > rest.size() - from) damaged("the parts of a file do not fit");
        std::memcpy(out.data() + at, rest.data() + from, p.at - at);
        from += p.at - at;
        at = p.at + p.size;
    }
    if (from != rest.size()) damaged("the parts of a file do not fit");
    return out;
}

// ---- the package, read

struct Block { std::uint64_t at, packed, raw; unsigned way; };
struct Blob { std::size_t block; std::uint64_t at, size; };

class Reader {
    fs::path file_;
    std::mutex lock_;
    std::ifstream in_;
    std::vector<std::pair<std::size_t, std::shared_ptr<const std::string>>> near_;   // the blocks of many small blobs that were asked last
public:
    json head;
    std::uint64_t end = 0;   // of the blocks
    std::vector<Block> blocks;
    std::vector<Blob> blobs;

    explicit Reader(const fs::path& file) : file_(far_path(file)), in_(file_, std::ios::binary) {
        if (!in_) fail("Cannot open " + utf8(file));
        Start start{};
        const auto size = fs::file_size(file_);
        if (size < kStart || !in_.read(reinterpret_cast<char*>(&start), kStart) || std::memcmp(start.magic, kMagic, 8)) fail(utf8(file.filename()) + " is not a package of UzCatalog");
        if (start.version > kVersion) fail("This package was made by a newer UzCatalog (format " + std::to_string(start.version) + "). Update the catalogue first.");
        if (start.length != size) damaged("it has " + std::to_string(size) + " bytes and should have " + std::to_string(start.length));
        if (start.head < kStart || start.head > size || start.packed != size - start.head || start.raw > kHeadMost) damaged("its head");
        const auto packed = read_part(in_, start.head, start.packed);
        Sha sha;
        sha.add(packed.data(), packed.size());
        const auto is = sha.raw();
        if (std::memcmp(is.data(), start.sha, sizeof start.sha)) damaged("its head");
        end = start.head;
        try {
            head = json::parse(expand(packed, start.raw));
            for (const auto& b : head.at("blocks")) blocks.push_back({b.at(0), b.at(1), b.at(2), b.at(3)});
            for (const auto& b : head.at("blobs")) blobs.push_back({b.at(0), b.at(1), b.at(2)});
            for (const auto& b : blocks) if (b.at < kStart || b.at > end || b.packed > end - b.at || b.raw > kMost || b.way > 8 || (!b.way && b.raw != b.packed)) damaged("a block");
            for (const auto& b : blobs) if (b.block >= blocks.size() || b.at > blocks[b.block].raw || b.size > blocks[b.block].raw - b.at) damaged("a blob");
            const auto blob = [&](const json& i) { if (i.get<std::size_t>() >= blobs.size()) damaged("the list of files"); };
            std::set<std::wstring> seen;
            const auto id = head.at("id").get<std::string>();
            if (!places(id)) fail("The package names a place where no creature lies, nothing was imported: " + id);
            if (head.at("entry").is_object() && head["entry"].value("id", "") != id) damaged("its entry of the catalogue");
            for (const auto& f : head.at("files")) {
                const auto path = f.at("path").get<std::string>();
                if (!belongs(path, id)) fail("The package names a file outside the folder of its creature, nothing was imported: " + path);
                if (!seen.insert(small_letters(wide(path).wstring())).second) damaged("two files with one name, " + path);
                if (f.at("sha256").get<std::string>().size() != 64 || f.at("size").get<std::uint64_t>() > kMost) damaged("the list of files");
                (void)f.at("time").get<std::int64_t>();
                if (f.contains("blob")) {
                    blob(f["blob"]);
                    if (blobs[f["blob"].get<std::size_t>()].size != f["size"].get<std::uint64_t>()) damaged("the list of files");
                } else {
                    blob(f.at("rest"));
                    blob(f.at("pieces"));
                    for (const auto& p : f.at("parts")) { blob(p.at(0)); (void)p.at(1).get<int>(); }
                }
            }
        } catch (const json::exception& e) { damaged(std::string("its list, ") + e.what()); }
    }

    std::string block(std::size_t i) {
        const auto& b = blocks[i];
        std::string s;
        {
            const std::lock_guard hold(lock_);
            s = read_part(in_, b.at, b.packed);
        }
        if (!b.way) return s;
        s = expand(s, b.raw);
        return b.way == 1 ? s : numbers(s, b.way);
    }

    std::string blob(std::size_t i) {
        const auto& b = blobs[i];
        if (b.size == blocks[b.block].raw) return block(b.block);
        std::shared_ptr<const std::string> have;
        {
            const std::lock_guard hold(lock_);
            for (const auto& [n, s] : near_) if (n == b.block) have = s;
        }
        if (!have) {
            have = std::make_shared<const std::string>(block(b.block));
            const std::lock_guard hold(lock_);
            near_.emplace_back(b.block, have);
            if (near_.size() > 4) near_.erase(near_.begin());
        }
        return have->substr(b.at, b.size);
    }

    std::string file(const json& f) {   // checked by whoever asks
        if (f.contains("blob")) return blob(f["blob"]);
        std::vector<std::string> parts;
        for (const auto& p : f["parts"]) {
            parts.push_back(blob(p[0]));
            if (p[1].get<int>()) parts.back() = project_frame(parts.back());
        }
        return together(f["size"], blob(f["rest"]), blob(f["pieces"]), parts);
    }
};

void right(const json& f, std::string_view s) {
    if (s.size() != f["size"].get<std::uint64_t>() || sha256(s.data(), s.size()) != f["sha256"].get<std::string>()) damaged(f["path"].get<std::string>() + " does not come out as it went in");
}

// Every wanted file is made and handed over, with its place in the list.
template <class Take> void make_all(Reader& r, const Job& job, const char* what, const std::vector<bool>& wanted, Take&& take) {
    const auto& files = r.head["files"];
    std::vector<std::vector<std::size_t>> of_block(r.blocks.size());
    std::vector<std::size_t> made;
    Told told{job, what, 0};
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!wanted[i]) continue;
        told.total += files[i]["size"].get<std::uint64_t>();
        if (files[i].contains("blob")) of_block[r.blobs[files[i]["blob"].get<std::size_t>()].block].push_back(i);
        else made.push_back(i);
    }
    each(job, of_block.size(), job.threads, [&](std::size_t b) {
        if (of_block[b].empty()) return;
        const auto s = r.block(b);
        for (const auto i : of_block[b]) {
            const auto& blob = r.blobs[files[i]["blob"].get<std::size_t>()];
            const std::string_view bytes(s.data() + blob.at, blob.size);
            right(files[i], bytes);
            take(i, bytes);
            told.add(blob.size);
        }
    });
    each(job, made.size(), std::min(job.threads, 3u), [&](std::size_t n) {   // each of them may be large
        const auto s = r.file(files[made[n]]);
        right(files[made[n]], s);
        take(made[n], std::string_view(s));
        told.add(s.size());
    });
}

void list_entry(const fs::path& root, const json& head) {   // the list of the catalogue: the entry in it is ours now, all others stay as they are
    const auto file = root / wide("Pipeline/panel/cache/catalog.json");
    json all = {{"format", "uz.catalog/1"}, {"groups", json::array()}, {"entries", json::array()}, {"problems", json::array()}};
    if (fs::exists(file)) {
        all = json::parse(read_file(file), nullptr, false);
        if (!all.is_object() || !all.contains("entries") || !all["entries"].is_array()) fail("All files are in, but the list of the catalogue (Pipeline/panel/cache/catalog.json) cannot be read, so the creature is not in it yet");
    }
    bool put = false;
    for (auto& e : all["entries"]) if (e.is_object() && e.value("id", "") == head["id"].get<std::string>()) { e = head["entry"]; put = true; }
    if (!put) all["entries"].push_back(head["entry"]);
    const auto group = head["entry"].value("group", "");
    const auto groups = all.value("groups", json());   // a list without groups stays one
    if (groups.is_array() && !group.empty() && std::none_of(groups.begin(), groups.end(), [&](const json& g) { return g.is_string() && g.get_ref<const std::string&>() == group; })) all["groups"].push_back(group);
    auto part = file;
    part += L".uzpart";
    write_file(part, all.dump(-1, ' ', false, json::error_handler_t::replace));
    fs::rename(part, file);
}

}   // namespace

std::string sha256(const void* data, std::size_t size) { Sha s; s.add(data, size); return s.text(); }

bool safe(const std::string& path) {
    if (path.empty() || path.size() > 2000 || path.front() == '/' || path.back() == '/') return false;
    if (!is_text(path)) return false;
    for (const unsigned char c : path) if (c < 32 || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') return false;
    for (std::size_t at = 0; at <= path.size();) {
        const auto next = std::min(path.find('/', at), path.size());
        const auto name = path.substr(at, next - at);
        if (name.empty() || name.back() == '.' || name.back() == ' ') return false;   // "." and ".." too
        auto stem = name.substr(0, name.find('.'));
        while (!stem.empty() && stem.back() == ' ') stem.pop_back();
        for (auto& c : stem) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
        if (same_letters(name.c_str(), ".git") || stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '0' && stem[3] <= '9')) return false;
        at = next + 1;
    }
    return true;
}

void seal(const fs::path& file, std::uint64_t end, const json& head) {
    const auto path = far_path(file);
    fs::resize_file(path, end);
    const auto raw = head.dump();
    const auto packed = squeeze(raw, 19, true);
    Start start{};
    std::memcpy(start.magic, kMagic, 8);
    start.version = kVersion;
    start.length = end + packed.size();
    start.head = end;
    start.packed = packed.size();
    start.raw = raw.size();
    Sha sha;
    sha.add(packed.data(), packed.size());
    const auto is = sha.raw();
    std::memcpy(start.sha, is.data(), sizeof start.sha);
    std::fstream out(path, std::ios::binary | std::ios::in | std::ios::out);
    out.seekp(static_cast<std::streamoff>(end));
    out.write(packed.data(), static_cast<std::streamsize>(packed.size()));
    out.seekp(0);
    out.write(reinterpret_cast<const char*>(&start), kStart);
    out.close();
    if (!out) fail("Cannot write " + utf8(file) + ": is the disk full?");
}

json read(const fs::path& file) { return std::move(Reader(file).head); }

std::string content(const fs::path& file, const std::string& path) {
    Reader r(file);
    for (const auto& f : r.head["files"]) if (f["path"] == path) {
        auto s = r.file(f);
        right(f, s);
        return s;
    }
    fail("The package has no " + path);
}

void check(const fs::path& file, const Job& job) {
    Reader r(file);
    make_all(r, job, "checking", std::vector<bool>(r.head["files"].size(), true), [](std::size_t, std::string_view) {});
}

Packed pack(const json& list, const fs::path& out, const Job& job) {
    const auto root = far_path(wide(list.at("root").get<std::string>()));
    const auto target = far_path(out);
    const auto id = list.at("id").get<std::string>();
    if (!places(id)) fail("No creature: " + id);
    auto part = target;
    part += L".part";
    fs::create_directories(target.parent_path());
    const Folder own(fs::path(part).concat(L"s"));   // what does not lie on the disk as a file of its own: parts of a .uzp, the rest of a .glb
    struct File { std::string path, sha; std::uint64_t size = 0; std::int64_t time = 0; json made; };
    std::vector<File> files;
    std::uint64_t bytes = 0;
    for (const auto& f : list.at("files")) {
        files.push_back({f.at("path").get<std::string>()});
        auto& n = files.back();
        if (!belongs(n.path, id)) fail("This path cannot go into a package: " + n.path);
        n.size = fs::file_size(root / wide(n.path));
        n.time = time_of(root / wide(n.path));
        bytes += n.size;
    }
    Packed said{files.size(), bytes};
    {
        Told told{job, "reading", bytes};
        each(job, files.size(), job.threads, [&](std::size_t i) { files[i].sha = sha_of_file(root / wide(files[i].path), job); told.add(files[i].size); });
    }

    struct Source { std::string sha; fs::path file; std::uint64_t size; std::wstring kind; unsigned way = 1; };
    std::vector<Source> blobs;
    std::unordered_map<std::string, std::size_t> of;   // by SHA-256
    std::mutex lock;
    std::unordered_map<std::string, std::size_t> first;   // the first file with that content
    std::vector<std::size_t> composed;
    const auto small = [](std::wstring s) { for (auto& c : s) c = static_cast<wchar_t>(towlower(c)); return s; };
    for (std::size_t i = 0; i < files.size(); ++i) {
        const auto& f = files[i];
        if (!first.emplace(f.sha, i).second) { ++said.same_files; said.same_bytes += f.size; continue; }
        const auto kind = small(wide(f.path).extension().wstring());
        if (kind == L".uzp" || kind == L".glb") composed.push_back(i);
        else { of.emplace(f.sha, blobs.size()); blobs.push_back({f.sha, root / wide(f.path), f.size, kind}); }
    }
    const auto keep = [&](const std::string& s, const wchar_t* kind) {   // as a blob, once
        const auto sha = sha256(s.data(), s.size());
        {
            const std::lock_guard hold(lock);
            if (const auto have = of.find(sha); have != of.end()) return have->second;
            of.emplace(sha, blobs.size());
            blobs.push_back({sha, own.at / wide(sha), s.size(), kind});
        }
        write_file(own.at / wide(sha), s);
        const std::lock_guard hold(lock);
        return of.at(sha);
    };
    {
        std::uint64_t total = 0;
        for (const auto i : composed) total += files[i].size;
        Told told{job, "taking apart", total};
        each(job, composed.size(), std::min(job.threads, 3u), [&](std::size_t n) {
            auto& f = files[composed[n]];
            const auto s = read_file(root / wide(f.path));
            if (sha256(s.data(), s.size()) != f.sha) fail(f.path + " was changed while it was being packed");
            auto a = s.starts_with("glTF") ? images_of(s) : blobs_of(s);
            auto placed = a.pieces;
            std::sort(placed.begin(), placed.end(), [](const Piece& x, const Piece& y) { return x.at < y.at; });
            std::string rest;
            std::uint64_t at = 0;
            bool fits = !a.pieces.empty();
            for (const auto& p : placed) {
                if (p.at < at) { fits = false; break; }
                rest += std::string_view(s).substr(at, p.at - at);
                at = p.at + p.size;
            }
            if (fits) {
                rest += std::string_view(s).substr(at);
                const std::string pieces(reinterpret_cast<const char*>(a.pieces.data()), a.pieces.size() * sizeof(Piece));
                std::vector<std::string> parts;
                for (const auto& p : a.parts) parts.push_back(p.frame ? project_frame(p.bytes) : p.bytes);
                std::string again;
                try { again = together(s.size(), rest, pieces, parts); } catch (const std::runtime_error&) {}
                fits = again == s;
                if (fits) {
                    json from = json::array();
                    for (const auto& p : a.parts) from.push_back({keep(p.bytes, L".part"), p.frame ? 1 : 0});
                    f.made = {{"rest", keep(rest, L".rest")}, {"pieces", keep(pieces, L".pieces")}, {"parts", from}};
                }
            }
            {
                const std::lock_guard hold(lock);
                if (fits) { ++said.made_files; said.made_bytes += f.size; }
                else {
                    said.whole += !a.pieces.empty();
                    if (of.emplace(f.sha, blobs.size()).second) blobs.push_back({f.sha, root / wide(f.path), f.size, small(wide(f.path).extension().wstring())});
                }
            }
            told.add(f.size);
        });
    }

    // Small blobs of a kind share a block, beside those of the same folder; a large one, or one that does not get smaller, has its own.
    const auto bytes_of = [&](const Source& b) {
        auto s = read_file(b.file);
        if (sha256(s.data(), s.size()) != b.sha) fail(utf8(b.file) + " was changed while it was being packed");
        return s;
    };
    std::uint64_t total = 0;
    for (const auto& b : blobs) total += b.size;
    {
        Told told{job, "measuring", total};
        each(job, blobs.size(), job.threads, [&](std::size_t i) {
            if (blobs[i].size > 2048) blobs[i].way = best_way(bytes_of(blobs[i]));
            told.add(blobs[i].size);
        });
    }
    std::vector<std::size_t> order(blobs.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    const auto alone = [&](std::size_t i) { return blobs[i].size >= kSmall || !blobs[i].way; };
    std::sort(order.begin(), order.end(), [&](std::size_t x, std::size_t y) {
        const auto key = [&](std::size_t i) { const auto& b = blobs[i]; return std::tuple(!alone(i), alone(i) ? ~b.size : 0, b.way, b.kind, b.file.wstring()); };   // the long ones first, so that the threads end together
        return key(x) < key(y);
    });
    std::vector<std::vector<std::size_t>> groups;
    std::uint64_t filled = 0;
    for (const auto i : order) {
        const bool new_one = groups.empty() || alone(i) || alone(groups.back().back()) || blobs[groups.back().back()].way != blobs[i].way || filled + blobs[i].size > kSolid;
        if (new_one) { groups.emplace_back(); filled = 0; }
        groups.back().push_back(i);
        filled += blobs[i].size;
    }
    std::vector<Block> blocks(groups.size());
    std::vector<Blob> where(blobs.size());
    struct Unfinished { fs::path at; ~Unfinished() { std::error_code none; if (!at.empty()) fs::remove(at, none); } } unfinished{part};
    std::uint64_t end = kStart;
    {
        std::ofstream file(part, std::ios::binary);
        if (!file) fail("Cannot write " + utf8(out));
        file.write(std::string(kStart, '\0').data(), kStart);
        Told told{job, "packing", total};
        each(job, groups.size(), job.threads, [&](std::size_t g) {
            std::string raw;
            for (const auto i : groups[g]) {
                where[i] = {g, raw.size(), blobs[i].size};
                raw += bytes_of(blobs[i]);
            }
            auto way = blobs[groups[g].front()].way;
            const auto size = raw.size();
            if (way) {
                auto s = squeeze(way == 1 ? raw : planes(raw, way), 19, true, job.cancel);
                if (s.size() < size) raw = std::move(s);
                else way = 0;
            }
            {
                const std::lock_guard hold(lock);
                blocks[g] = {end, raw.size(), size, way};
                file.write(raw.data(), static_cast<std::streamsize>(raw.size()));
                if (!file) fail("Cannot write " + utf8(out) + ": is the disk full?");
                end += raw.size();
            }
            told.add(size);
        });
        file.close();
        if (!file) fail("Cannot write " + utf8(out) + ": is the disk full?");
    }

    json head = {{"format", kVersion}, {"zstd", ZSTD_versionString()}, {"id", list.at("id")}, {"name", list.at("name")}, {"date", list.value("date", "")}, {"tools", list.value("tools", json::object())},
                 {"preview", list.value("preview", "")}, {"entry", list.value("entry", json())}, {"bytes", bytes}, {"blocks", json::array()}, {"blobs", json::array()}, {"files", json::array()}};
    for (const auto& b : blocks) head["blocks"].push_back({b.at, b.packed, b.raw, b.way});
    for (const auto& b : where) head["blobs"].push_back({b.block, b.at, b.size});
    for (const auto& f : files) {
        json one = {{"path", f.path}, {"size", f.size}, {"time", f.time}, {"sha256", f.sha}};
        const auto& made = files[first.at(f.sha)].made;
        if (made.is_null()) one["blob"] = of.at(f.sha);
        else one.update(made);
        head["files"].push_back(std::move(one));
    }
    seal(part, end, head);
    fs::rename(part, target);
    unfinished.at.clear();
    said.size = fs::file_size(target);
    return said;
}

Imported unpack(const fs::path& file, const fs::path& to, Differing differing, const Job& job) {
    if (!fs::is_directory(to)) fail("The project folder is not there: " + utf8(to));
    Reader r(file);
    const auto root = far_path(fs::canonical(to));
    const auto& files = r.head["files"];
    const auto id = r.head["id"].get<std::string>();
    Imported out;
    std::vector<bool> wanted(files.size(), true), other(files.size());
    std::uint64_t need = 0;
    std::set<fs::path> folders;
    for (const auto& f : files) {   // a link in the project folder must not lead out of it
        auto at = root;
        for (const auto& name : wide(f["path"].get<std::string>()).parent_path()) {
            at /= name;
            if (!folders.insert(at).second) continue;
            const auto kind = there(at);
            if (kind == There::Link) fail("A folder on the way is a link, nothing was imported: " + utf8(at));
            if (kind == There::File) fail("A file has the name of a folder of the package, nothing was imported: " + utf8(at));
        }
    }
    {
        Told told{job, "comparing", files.size()};
        std::mutex lock;
        std::vector<char> state(files.size());   // 1: the same is there, 2: another one
        each(job, files.size(), job.threads, [&](std::size_t i) {
            const auto at = root / wide(files[i]["path"].get<std::string>());
            if (fs::exists(fs::symlink_status(at))) state[i] = fs::is_regular_file(fs::symlink_status(at)) && fs::file_size(at) == files[i]["size"].get<std::uint64_t>() && sha_of_file(at, job) == files[i]["sha256"].get<std::string>() ? 1 : 2;
            told.add(1);
        });
        for (std::size_t i = 0; i < files.size(); ++i) {
            if (state[i] == 1) ++out.same;
            if (state[i] == 2) { out.differing.push_back(files[i]["path"]); other[i] = true; }
            wanted[i] = state[i] == 0 || (state[i] == 2 && differing == Differing::Replace);
            if (wanted[i]) need += files[i]["size"].get<std::uint64_t>();
        }
    }
    if (!out.differing.empty() && differing == Differing::Stop) return out;
    if (const auto room = fs::space(root).available; room < need + (256u << 20)) fail("There is not enough room on the disk: the import needs " + std::to_string((need >> 20) + 256) + " MB and " + std::to_string(room >> 20) + " MB are free");
    // Everything is made and checked beside its place first: a package that turns out to be damaged leaves nothing behind.
    const Folder beside(root / (L".uzpack-import-" + std::to_wstring(own_number())));
    make_all(r, job, "importing", wanted, [&](std::size_t i, std::string_view s) {
        const auto at = beside.at / wide(files[i]["path"].get<std::string>());
        write_file(at, s);
        set_time(at, files[i]["time"].get<std::int64_t>());
    });
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (!wanted[i]) continue;
        const auto path = wide(files[i]["path"].get<std::string>());
        fs::create_directories((root / path).parent_path());
        if (other[i]) {
            const auto kept = root / wide(id) / wide("Temp/before-import");
            auto old = kept / path;
            for (int n = 2; fs::exists(old); ++n) old = kept / (path.wstring() + L"." + std::to_wstring(n));
            fs::create_directories(old.parent_path());
            fs::rename(root / path, old);
        }
        if (!put(beside.at / path, root / path)) fail("Cannot put " + utf8(path) + " in its place (" + std::to_string(out.written) + " files are in, start the import again)");   // never over a file that came meanwhile
        ++out.written;
    }
    if (r.head["entry"].is_object() && (differing != Differing::Keep || out.differing.empty())) { list_entry(root, r.head); out.listed = true; }
    return out;
}

}
