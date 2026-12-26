#pragma once

#include "link/problems.hpp"
#include "link/symbol.hpp"

#include <atomic>
#include <bit>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

class ObjectFile;
class Chunk;
class MergedSection;

// A string or constant that several files share.
struct MergedPiece
{
    MergedSection* parent = nullptr;
    std::string_view content;
    std::uint64_t offset = 0; // In the merged section.
    // The first input piece with this content, which decides about its place: the number of the
    // file and the position in it.
    std::uint64_t owner = 0;
    std::uint8_t alignmentShift = 0;

    [[nodiscard]] std::uint64_t address() const;
};

// How the content of a section was cut into pieces.
struct SectionPieces
{
    MergedSection* parent = nullptr;
    std::vector<std::uint32_t> offsets; // Where each piece starts in the input.
    std::vector<MergedPiece*> pieces;

    // The piece that covers the offset, and the position in it.
    [[nodiscard]] std::pair<MergedPiece*, std::uint64_t> find(std::uint64_t offset) const;
};

struct InputSection
{
    ObjectFile* file = nullptr;
    std::string_view name;
    std::span<const std::uint8_t> content; // Empty for zeros.
    std::span<const elf::RelocationEntry> relocations;
    std::uint64_t size = 0;
    std::uint64_t alignment = 1;
    std::uint64_t flags = 0;
    std::uint64_t entrySize = 0;
    elf::SectionType type = elf::SectionType::None;
    std::uint32_t index = 0;
    std::uint32_t linked = 0;  // The section that it belongs to, with the flag `LinkOrder`.
    bool isAlive = false;      // Part of the output.
    bool isUnwindData = false; // Its entries are used instead.
    std::atomic<bool> isReached = false; // Something uses it.
    Chunk* output = nullptr;
    std::uint64_t offset = 0; // In the output section.
    std::unique_ptr<SectionPieces> pieces = nullptr;
    std::uint32_t firstUnwind = 0; // The unwind entries of its functions, in the list of the file.
    std::uint32_t unwindCount = 0;
    // The references that the loader has to complete, counted while looking at all relocations.
    // Those that only depend on where the file was loaded are separate.
    std::uint32_t relativeCount = 0;
    std::uint32_t symbolicCount = 0;
    std::uint64_t firstRelative = 0;
    std::uint64_t firstSymbolic = 0;

    [[nodiscard]] bool isLoaded() const { return (flags & elf::Loaded) != 0; }

    [[nodiscard]] bool isWritable() const { return (flags & elf::Writable) != 0; }

    // Whether it has a place in the output. Known after `placeSections`.
    [[nodiscard]] bool isPlaced() const { return output != nullptr; }

    [[nodiscard]] std::uint64_t address() const;
};

// One entry of `.eh_frame`: how to unwind the stack in one function, or what several of those
// have in common.
struct UnwindEntry
{
    std::span<const std::uint8_t> content; // With its length at the start.
    std::span<const elf::RelocationEntry> relocations;
    std::uint64_t inputOffset = 0;    // The relocations count from the start of the section.
    InputSection* section = nullptr;  // `.eh_frame` itself.
    InputSection* function = nullptr; // What it describes. Null for common parts.
    std::uint32_t common = 0;         // For functions, the position of the common part.
    // Equal common parts use the first one.
    const UnwindEntry* leader = nullptr;
    std::uint64_t outputOffset = 0;
    bool isAlive = false;
};

class InputFile
{
public:
    InputFile(std::string path, std::span<const std::uint8_t> bytes, std::uint32_t order,
              bool shared)
        : name(std::move(path)), content(bytes), number(order), isShared(shared)
    {}

    InputFile(const InputFile&) = delete;
    InputFile& operator=(const InputFile&) = delete;
    virtual ~InputFile() = default;

    std::string name; // For messages, such as `libc.a(printf.o)`.
    std::span<const std::uint8_t> content;
    std::uint32_t number; // The place among all inputs. Earlier definitions win.
    bool isShared;
    std::atomic<bool> isAlive = false; // Part of the program.
    std::span<const elf::SymbolEntry> entries;
    // For each entry. Null for those that the file does not use.
    std::vector<Symbol*> symbols;
    std::uint32_t firstGlobal = 0;

    [[nodiscard]] std::string_view entryName(const elf::SymbolEntry& entry) const;

protected:
    // Checks that the range is inside of the file.
    [[nodiscard]] std::optional<std::span<const std::uint8_t>> range(std::uint64_t offset,
                                                                     std::uint64_t size) const;

    // Reads the file header and the section headers. False if the file is damaged.
    bool readHeaders(Problems& problems, elf::Machine machine);

    template <typename Entry>
    [[nodiscard]] std::optional<std::span<const Entry>>
    arrayIn(const elf::SectionHeader& header) const
    {
        const auto bytes = range(header.offset, header.size);
        if (!bytes || header.size % sizeof(Entry) != 0)
        {
            return std::nullopt;
        }
        return std::span(reinterpret_cast<const Entry*>(bytes->data()),
                         bytes->size() / sizeof(Entry));
    }

    bool damaged(Problems& problems, std::string_view what) const;

    std::span<const elf::SectionHeader> headers;
    std::string_view names; // Of the symbols.
};

class ObjectFile final : public InputFile
{
public:
    struct Group
    {
        Symbol* owner; // Its name identifies equal groups.
        std::span<const Little32> members;
    };

    ObjectFile(std::string path, std::span<const std::uint8_t> bytes, std::uint32_t order,
               bool isOptional)
        : InputFile(std::move(path), bytes, order, false), isLazy(isOptional)
    {
        isAlive = !isOptional;
    }

    // The symbols, without looking at the sections. A file that is not used yet only takes part
    // with its definitions.
    bool readSymbols(Problems& problems, SymbolTable& table, elf::Machine machine);
    // The symbols that a file refers to, for one that turned out to be used.
    void readReferences(SymbolTable& table);
    bool readSections(Problems& problems, SymbolTable& table);
    // Finds the entries of `.eh_frame`.
    bool readUnwind(Problems& problems);

    [[nodiscard]] std::uint32_t sectionNumber(std::size_t symbol) const;
    // The section that defines the symbol, or null.
    [[nodiscard]] InputSection* sectionOf(std::size_t symbol);

    [[nodiscard]] Symbol& symbolOf(const elf::RelocationEntry& relocation) const
    {
        return *symbols[relocation.symbol];
    }

    // Reserves zeros for a variable that several files declare without initial value.
    InputSection& addCommon(std::uint64_t size, std::uint64_t alignment, bool isThreadLocal);

    const bool isLazy;                 // From an archive.
    std::deque<InputSection> sections; // As in the file, followed by common ones.
    std::vector<Group> groups;
    std::vector<UnwindEntry> unwindCommons;
    std::vector<UnwindEntry> unwindEntries; // Sorted by function section.
    bool needsExecutableStack = false;

    // The definitions with a version in their name, such as `open@@GLIBC_2.2.5`.
    std::vector<std::pair<std::size_t, std::string_view>> namedVersions;

private:
    [[nodiscard]] std::string_view globalName(std::size_t index);
    bool splitUnwind(Problems& problems, InputSection& section);

    std::deque<Symbol> locals;
    std::span<const Little32> extendedSections;
};

class SharedFile final : public InputFile
{
public:
    SharedFile(std::string path, std::span<const std::uint8_t> bytes, std::uint32_t order,
               bool onlyIfNeeded)
        : InputFile(std::move(path), bytes, order, true)
    {
        isAlive = !onlyIfNeeded;
    }

    bool read(Problems& problems, SymbolTable& table, elf::Machine machine);

    // The version of a defined symbol as the file numbers them.
    [[nodiscard]] std::uint16_t versionOf(std::size_t symbol) const;

    // Whether the loader makes the content of the symbol read-only.
    [[nodiscard]] bool isReadOnly(const elf::SymbolEntry& entry) const;

    // As far as the section tells.
    [[nodiscard]] std::uint64_t alignmentOf(const elf::SymbolEntry& entry) const;

    std::string libraryName;
    std::vector<std::string_view> versionNames; // By number.

private:
    std::span<const Little16> versions;
    std::deque<std::string> versionedNames; // Such as `memcpy@GLIBC_2.2.5`.
    std::span<const elf::SegmentHeader> segments;
};

} // namespace blitz::link
