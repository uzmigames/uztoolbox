#include "uzasset/blend_file.hpp"

#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <unordered_set>

namespace uzasset::blend {
namespace {

struct Basic {
    const char* name;
    std::uint16_t size;
};
// The first types of our own description, in this order.
constexpr Basic basics[] = {{"char", 1}, {"uchar", 1}, {"short", 2}, {"ushort", 2}, {"int", 4}, {"long", 4}, {"ulong", 4},
                            {"float", 4}, {"double", 8}, {"int64_t", 8}, {"uint64_t", 8}, {"void", 0}, {"int8_t", 1}};

[[noreturn]] void bad(const std::string& what) { throw std::runtime_error("blend: " + what); }

template <class T> T take(std::string_view bytes, std::size_t at) {
    if (at > bytes.size() || bytes.size() - at < sizeof(T)) bad("the file ends too early");
    T value;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    return value;
}

template <class T> void put(std::string& out, T value) { out.append(reinterpret_cast<const char*>(&value), sizeof(T)); }

void pad(std::string& out, std::size_t to) { out.resize((out.size() + to - 1) / to * to, '\0'); }

// "*next" -> next, pointer; "co[2][3]" -> co, 6 of them
Member member_of(std::string type, std::string name) {
    Member m;
    m.pointer = name.front() == '*' || name.front() == '(';
    std::size_t from = name.find_first_not_of("*(");
    std::size_t to = name.find_first_of("[)", from);
    m.key = name.substr(from, to == std::string::npos ? to : to - from);
    for (std::size_t open = name.find('['); open != std::string::npos; open = name.find('[', open + 1)) m.count *= std::stoul(name.substr(open + 1));
    m.type = std::move(type);
    m.name = std::move(name);
    return m;
}

void add(Structure& s, Member m) {
    s.index.emplace(m.key, s.members.size());
    s.members.push_back(std::move(m));
}

double number_at(std::string_view bytes, const Member& m, std::size_t at) {
    const std::string& t = m.type;
    if (m.pointer) return static_cast<double>(take<std::uint64_t>(bytes, at));
    if (t == "float") return take<float>(bytes, at);
    if (t == "int") return take<std::int32_t>(bytes, at);
    if (t == "short") return take<std::int16_t>(bytes, at);
    if (t == "char" || t == "int8_t") return take<std::int8_t>(bytes, at);
    if (t == "uchar") return take<std::uint8_t>(bytes, at);
    if (t == "ushort") return take<std::uint16_t>(bytes, at);
    if (t == "double") return take<double>(bytes, at);
    if (t == "int64_t") return static_cast<double>(take<std::int64_t>(bytes, at));
    if (t == "uint64_t") return static_cast<double>(take<std::uint64_t>(bytes, at));
    bad("'" + m.name + "' of type " + t + " is not a number");
}

} // namespace

Dna Dna::from_schema(std::string_view text) {
    Dna dna;
    std::unordered_map<std::string, std::uint16_t> size;
    for (const Basic& b : basics) size[b.name] = b.size;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = std::min(text.find('\n', at), text.size());
        std::string line(text.substr(at, end - at));
        at = end + 1;
        if (line.empty()) continue;
        std::size_t colon = line.find(':');
        if (colon == std::string::npos) bad("schema: '" + line + "'");
        Structure s;
        s.name = line.substr(0, colon);
        std::size_t gaps = 0;
        auto align = [&](std::size_t to) {
            std::size_t miss = (to - s.size % to) % to;
            if (!miss) return;
            Member gap = member_of("uchar", "_pad" + std::to_string(gaps++) + "[" + std::to_string(miss) + "]");
            gap.offset = s.size;
            gap.size = 1;
            s.size += miss;
            add(s, std::move(gap));
        };
        for (std::size_t from = colon + 1; from < line.size();) {
            std::size_t stop = std::min(line.find(';', from), line.size());
            from = line.find_first_not_of(' ', from);
            if (from == std::string::npos || from >= stop) break;
            std::size_t space = line.find(' ', from);
            Member m = member_of(line.substr(from, space - from), line.substr(space + 1, stop - space - 1));
            from = stop + 1;
            auto nested = dna.index.find(m.type);
            if (m.pointer) m.size = 8;
            else if (nested != dna.index.end()) {
                m.structure = nested->second;
                m.size = dna.structures[nested->second].size;
            } else {
                auto basic = size.find(m.type);
                if (basic == size.end() || !basic->second) bad("schema: type of '" + m.type + " " + m.name + "'");
                m.size = basic->second;
            }
            align(m.structure >= 0 ? 8 : m.size);
            m.offset = s.size;
            s.size += m.size * m.count;
            add(s, std::move(m));
        }
        if (s.size) align(8);
        dna.index.emplace(s.name, static_cast<int>(dna.structures.size()));
        dna.structures.push_back(std::move(s));
    }

    std::vector<std::string> names, types;
    std::unordered_map<std::string, std::int16_t> name_at, type_at;
    auto number = [](std::vector<std::string>& all, std::unordered_map<std::string, std::int16_t>& at, const std::string& what) {
        auto [found, is_new] = at.emplace(what, static_cast<std::int16_t>(all.size()));
        if (is_new) all.push_back(what);
        return found->second;
    };
    for (const Basic& b : basics) number(types, type_at, b.name);
    for (const Structure& s : dna.structures) {
        if (s.size > 32767) bad("schema: " + s.name + " is too large");
        size[s.name] = static_cast<std::uint16_t>(s.size);
    }
    std::string body;
    for (const Structure& s : dna.structures) {
        put(body, number(types, type_at, s.name));
        put(body, static_cast<std::int16_t>(s.members.size()));
        for (const Member& m : s.members) {
            put(body, number(types, type_at, m.type));
            put(body, number(names, name_at, m.name));
        }
    }
    std::string& out = dna.block;
    auto strings = [&](const char* tag, const std::vector<std::string>& all) {
        out += tag;
        put(out, static_cast<std::int32_t>(all.size()));
        for (const std::string& one : all) out.append(one.c_str(), one.size() + 1);
        pad(out, 4);
    };
    out = "SDNA";
    strings("NAME", names);
    strings("TYPE", types);
    out += "TLEN";
    for (const std::string& type : types) put(out, size[type]);
    pad(out, 4);
    out += "STRC";
    put(out, static_cast<std::int32_t>(dna.structures.size()));
    out += body;
    return dna;
}

Dna Dna::from_block(std::string_view block) {
    Dna dna;
    dna.block = block;
    std::size_t at = 0;
    auto tag = [&](const char* expected) {
        at = (at + 3) / 4 * 4;
        if (block.substr(std::min(at, block.size()), 4) != expected) bad(std::string("DNA1 has no ") + expected);
        at += 4;
    };
    auto strings = [&](const char* expected) {
        tag(expected);
        std::vector<std::string> all(static_cast<std::size_t>(std::max(0, take<std::int32_t>(block, at))));
        at += 4;
        for (std::string& one : all) {
            std::size_t end = block.find('\0', at);
            if (end == std::string_view::npos) bad("DNA1 ends too early");
            one = block.substr(at, end - at);
            at = end + 1;
        }
        return all;
    };
    tag("SDNA");
    std::vector<std::string> names = strings("NAME"), types = strings("TYPE");
    tag("TLEN");
    std::unordered_map<std::string, std::size_t> size;
    for (const std::string& type : types) {
        size[type] = take<std::uint16_t>(block, at);
        at += 2;
    }
    tag("STRC");
    int count = take<std::int32_t>(block, at);
    at += 4;
    auto index = [&](const std::vector<std::string>& all) -> const std::string& {
        auto i = static_cast<std::size_t>(take<std::uint16_t>(block, at));
        at += 2;
        if (i >= all.size()) bad("DNA1 names something that it does not hold");
        return all[i];
    };
    for (int i = 0; i < count; ++i) {
        Structure s;
        s.name = index(types);
        int members = take<std::uint16_t>(block, at);
        at += 2;
        for (int k = 0; k < members; ++k) {
            const std::string& type = index(types);
            Member m = member_of(type, index(names));
            m.size = m.pointer ? 8 : size[m.type];
            m.offset = s.size;
            s.size += m.size * m.count;
            add(s, std::move(m));
        }
        if (s.size != size[s.name]) bad("DNA1: the members of " + s.name + " do not add up to its size");
        dna.index.emplace(s.name, i);
        dna.structures.push_back(std::move(s));
    }
    for (Structure& s : dna.structures)
        for (Member& m : s.members)
            if (auto nested = dna.index.find(m.type); !m.pointer && nested != dna.index.end()) m.structure = nested->second;
    return dna;
}

Dna::Place Dna::place(int structure, std::string_view path) const {
    std::size_t offset = 0;
    for (std::string_view rest = path;;) {
        const Structure& s = structures.at(static_cast<std::size_t>(structure));
        std::size_t dot = rest.find('.');
        std::string key(rest.substr(0, dot));
        std::size_t element = 0, bracket = key.find('[');  // "cm[2]": the third of an array
        if (bracket != std::string::npos) {
            element = std::stoul(key.substr(bracket + 1));
            key.resize(bracket);
        }
        auto found = s.index.find(key);
        if (found == s.index.end()) bad(s.name + " has no '" + key + "'");
        const Member& m = s.members[found->second];
        if (element >= m.count) bad(s.name + "." + key + " has no element " + std::to_string(element));
        offset += m.offset + element * m.size;
        if (dot == std::string_view::npos) return {&m, offset};
        if (m.structure < 0) bad(s.name + "." + m.key + " holds no members");
        structure = m.structure;
        rest = rest.substr(dot + 1);
    }
}

File::File(std::string bytes) : bytes_(std::move(bytes)) {
    if (bytes_.starts_with("\x1f\x8b")) bytes_ = gunzip(bytes_);
    if (bytes_.starts_with("\x28\xb5\x2f\xfd")) bad("the file is packed with Zstandard, which is not read here");
    if (!bytes_.starts_with("BLENDER17-01v")) bad("not a .blend of the format of Blender 5");
    std::size_t at = 17;
    bool ended = false, described = false;
    while (!ended) {
        Block b;
        if (bytes_.size() - at < 32) bad("the file ends without ENDB");
        b.code = bytes_.substr(at, 4);
        b.code.resize(std::strlen(b.code.c_str()));
        b.structure = take<std::int32_t>(bytes_, at + 4);
        b.old = take<std::uint64_t>(bytes_, at + 8);
        b.size = take<std::uint64_t>(bytes_, at + 16);
        b.count = take<std::uint64_t>(bytes_, at + 24);
        b.offset = at + 32;
        if (b.size > bytes_.size() - b.offset) bad("block " + b.code + " ends after the file");
        at = b.offset + b.size;
        ended = b.code == "ENDB";
        if (b.code == "DNA1") {
            dna_ = Dna::from_block(content(b));
            described = true;
        } else if (!ended) {
            by_old_.emplace(b.old, blocks_.size());
            blocks_.push_back(std::move(b));
        }
    }
    if (!described) bad("the file has no DNA1");
    if (at != bytes_.size()) bad("bytes after ENDB");
}

std::vector<const Block*> File::with_code(std::string_view code) const {
    std::vector<const Block*> found;
    for (const Block& b : blocks_)
        if (b.code == code) found.push_back(&b);
    return found;
}

const Block* File::find(std::uint64_t old) const {
    auto found = by_old_.find(old);
    return !old || found == by_old_.end() ? nullptr : &blocks_[found->second];
}

double File::number(const Block& block, std::string_view path, std::size_t row, std::size_t element) const {
    Dna::Place p = dna_.place(block.structure, path);
    if (row >= block.count || element >= p.member->count) bad("no such row or element of " + std::string(path));
    return number_at(content(block), *p.member, row * dna_.structures[block.structure].size + p.offset + element * p.member->size);
}

std::string File::text(const Block& block, std::string_view path, std::size_t row) const {
    Dna::Place p = dna_.place(block.structure, path);
    std::string_view all = content(block).substr(row * dna_.structures[block.structure].size + p.offset, p.member->count);
    return std::string(all.substr(0, all.find('\0')));
}

std::uint64_t File::pointer(const Block& block, std::string_view path, std::size_t row) const {
    Dna::Place p = dna_.place(block.structure, path);
    if (!p.member->pointer) bad(std::string(path) + " is not a pointer");
    return take<std::uint64_t>(content(block), row * dna_.structures[block.structure].size + p.offset);
}

std::vector<const Block*> File::chain(const Block& block, std::string_view list) const {
    std::vector<const Block*> all;
    for (const Block* b = follow(block, std::string(list) + ".first"); b; b = follow(*b, "next")) {
        if (all.size() > blocks_.size()) bad("the list " + std::string(list) + " runs in a circle");
        all.push_back(b);
    }
    return all;
}

std::vector<std::string> File::faults() const {
    std::vector<std::string> wrong;
    auto fault = [&](const std::string& what) {
        if (wrong.size() < 50) wrong.push_back(what);
    };
    if (by_old_.size() != blocks_.size()) fault("two blocks have the same address");
    auto raw_index = dna_.index.find("raw_data");
    auto is_raw = [&](const Block& b) { return raw_index != dna_.index.end() && b.structure == raw_index->second; };

    // Where the pointers of each structure lie, those of nested structures included.
    struct Pointer {
        std::size_t offset;
        bool to_pointers;
        std::string name;
    };
    std::vector<std::vector<Pointer>> pointers(dna_.structures.size());
    auto collect = [&](auto&& self, int structure, std::size_t base, const std::string& prefix, std::vector<Pointer>& into) -> void {
        for (const Member& m : dna_.structures[structure].members)
            for (std::size_t i = 0; i < m.count; ++i) {
                std::size_t at = base + m.offset + i * m.size;
                if (m.pointer) into.push_back({at, m.name.starts_with("**"), prefix + m.key});
                else if (m.structure >= 0) self(self, m.structure, at, prefix + m.key + ".", into);
            }
    };
    for (std::size_t i = 0; i < pointers.size(); ++i) collect(collect, static_cast<int>(i), 0, dna_.structures[i].name + ".", pointers[i]);

    std::unordered_map<std::uint64_t, int> users;
    std::unordered_set<std::string> names;
    for (const Block& b : blocks_) {
        if (b.structure < 0 || static_cast<std::size_t>(b.structure) >= dna_.structures.size()) {
            fault("block " + b.code + " has a structure that DNA1 does not hold");
            continue;
        }
        const Structure& s = dna_.structures[b.structure];
        if (is_raw(b)) {
            if (b.size % 8) fault("raw data of " + std::to_string(b.size) + " bytes does not end on 8");
            continue;
        }
        if (b.size != b.count * s.size) {
            fault(s.name + ": " + std::to_string(b.size) + " bytes for " + std::to_string(b.count) + " of " + std::to_string(s.size));
            continue;
        }
        if (b.code != "DATA" && b.code != "GLOB") {
            std::string name = text(b, "id.name");
            if (!name.starts_with(b.code == "SN" ? "SR" : b.code)) fault("block " + b.code + " holds '" + name + "'");
            if (!names.insert(name).second) fault("'" + name + "' comes twice");
        }
        std::string_view bytes = content(b);
        for (std::size_t row = 0; row < b.count; ++row)
            for (const Pointer& p : pointers[b.structure]) {
                std::uint64_t old = take<std::uint64_t>(bytes, row * s.size + p.offset);
                if (!old) continue;
                const Block* target = find(old);
                if (!target) {
                    fault(p.name + " leads nowhere");
                    continue;
                }
                if (is_raw(*target) && ++users[old] == 2) fault(p.name + ": its data has a second owner");
                if (!p.to_pointers || !is_raw(*target)) continue;
                std::string_view list = content(*target);
                for (std::size_t at = 0; at + 8 <= list.size(); at += 8)
                    if (auto entry = take<std::uint64_t>(list, at); entry && !find(entry)) fault(p.name + ": an entry leads nowhere");
            }
    }
    for (const Block& b : blocks_)
        if (is_raw(b) && !users.contains(b.old)) fault("raw data that nothing points to");
    return wrong;
}

std::string gzip(std::string_view bytes) {
    std::string out("\x1f\x8b\x08\0\0\0\0\0\0\xff", 10);
    mz_stream stream{};
    if (mz_deflateInit2(&stream, MZ_DEFAULT_LEVEL, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 9, MZ_DEFAULT_STRATEGY) != MZ_OK) bad("packing failed");
    std::vector<unsigned char> buffer(1 << 20);
    mz_ulong crc = MZ_CRC32_INIT;
    int state = MZ_OK;
    for (std::size_t at = 0; state != MZ_STREAM_END;) {
        std::size_t step = std::min<std::size_t>(bytes.size() - at, 1 << 26);
        stream.next_in = reinterpret_cast<const unsigned char*>(bytes.data()) + at;
        stream.avail_in = static_cast<unsigned>(step);
        crc = mz_crc32(crc, stream.next_in, step);
        at += step;
        do {
            stream.next_out = buffer.data();
            stream.avail_out = static_cast<unsigned>(buffer.size());
            state = mz_deflate(&stream, at == bytes.size() ? MZ_FINISH : MZ_NO_FLUSH);
            out.append(reinterpret_cast<const char*>(buffer.data()), buffer.size() - stream.avail_out);
        } while (state == MZ_OK && (stream.avail_in || !stream.avail_out));
        if (state != MZ_OK && state != MZ_STREAM_END && state != MZ_BUF_ERROR) {
            mz_deflateEnd(&stream);
            bad("packing failed");
        }
    }
    mz_deflateEnd(&stream);
    put(out, static_cast<std::uint32_t>(crc));
    put(out, static_cast<std::uint32_t>(bytes.size()));
    return out;
}

std::string gunzip(std::string_view bytes) {
    if (bytes.size() < 18 || bytes[2] != 8) bad("not a gzip file");
    int flags = static_cast<unsigned char>(bytes[3]);
    std::size_t at = 10;
    if (flags & 4) at += 2 + take<std::uint16_t>(bytes, at);
    for (int name : {8, 16})
        if (flags & name) at = bytes.find('\0', at) + 1;
    if (flags & 2) at += 2;
    if (at + 8 > bytes.size()) bad("the gzip file ends too early");
    // The last four bytes are the size modulo 4 GiB; deflate shrinks at most 1032 times, which bounds a damaged number.
    const std::size_t size = take<std::uint32_t>(bytes, bytes.size() - 4);
    if (size / 1032 > bytes.size()) bad("the gzip file is damaged");
    std::string out(size, '\0');
    if (tinfl_decompress_mem_to_mem(out.data(), size, bytes.data() + at, bytes.size() - at - 8, 0) != size) bad("the gzip file is damaged or larger than 4 GiB");
    if (static_cast<std::uint32_t>(mz_crc32(MZ_CRC32_INIT, reinterpret_cast<const unsigned char*>(out.data()), size)) != take<std::uint32_t>(bytes, bytes.size() - 8))
        bad("the check sum of the gzip file is wrong");
    return out;
}

} // namespace uzasset::blend
