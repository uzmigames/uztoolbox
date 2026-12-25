#pragma once

// The container of a .blend and the description of its structures (block DNA1), as far as writing and checking our own files
// needs it. Read from files saved by Blender and from public descriptions of the format; no code of Blender (docs/blend-export.md).

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace uzasset::blend {

struct Member {
    std::string type, name;  // as the file writes them: "Object", "*parent"; "float", "loc[3]"
    std::string key;         // the name alone: "parent", "loc"
    bool pointer{};
    int structure{-1};       // of a nested structure
    std::size_t offset{}, size{}, count{1};
};

struct Structure {
    std::string name;
    std::size_t size{};
    std::vector<Member> members;
    std::unordered_map<std::string, std::size_t> index;
};

struct Dna {
    std::vector<Structure> structures;
    std::unordered_map<std::string, int> index;
    std::string block;  // the content of DNA1

    static Dna from_schema(std::string_view text);  // "name: type member; type member" per line; lays the members out
    static Dna from_block(std::string_view block);

    struct Place {
        const Member* member{};
        std::size_t offset{};
    };
    Place place(int structure, std::string_view path) const;  // "id.name"; throws when there is none
};

struct Block {
    std::string code;
    int structure{};
    std::uint64_t old{};
    std::size_t offset{}, size{}, count{};
};

class File {
public:
    explicit File(std::string bytes);  // plain or gzip

    const Dna& dna() const { return dna_; }
    const std::vector<Block>& blocks() const { return blocks_; }
    std::vector<const Block*> with_code(std::string_view code) const;
    const Block* find(std::uint64_t old) const;  // nullptr for 0
    std::string_view content(const Block& block) const { return std::string_view(bytes_).substr(block.offset, block.size); }

    double number(const Block& block, std::string_view path, std::size_t row = 0, std::size_t element = 0) const;
    std::string text(const Block& block, std::string_view path, std::size_t row = 0) const;
    std::uint64_t pointer(const Block& block, std::string_view path, std::size_t row = 0) const;
    const Block* follow(const Block& block, std::string_view path, std::size_t row = 0) const { return find(pointer(block, path, row)); }
    std::vector<const Block*> chain(const Block& block, std::string_view list) const;  // a ListBase, by "next"

    // What a reader would stumble over: blocks whose size is not that of their structure, pointers that lead nowhere, raw
    // data that nobody or more than one owns, names of data that do not start with the code of their block or come twice.
    std::vector<std::string> faults() const;

private:
    std::string bytes_;
    Dna dna_;
    std::vector<Block> blocks_;
    std::unordered_map<std::uint64_t, std::size_t> by_old_;
};

std::string gzip(std::string_view bytes);
std::string gunzip(std::string_view bytes);

} // namespace uzasset::blend
