#pragma once

#include "blitz/base/threadPool.hpp"
#include "blitz/link/link.hpp"
#include "link/machine.hpp"
#include "link/problems.hpp"
#include "link/symbol.hpp"
#include "link/tables.hpp"
#include "link/versionScript.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace blitz::link
{

// Everything that the steps of a link share.
class Link
{
public:
    Link(const LinkOptions& settings, const Machine& target, Executor& threads)
        : options(settings), machine(target), executor(threads)
    {}

    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    [[nodiscard]] bool isShared() const { return options.output == OutputKind::SharedLibrary; }

    // Whether the output can run at any address.
    [[nodiscard]] bool canMove() const { return options.output != OutputKind::Executable; }

    // Whether a loader completes the output before it runs.
    [[nodiscard]] bool hasLoader() const { return isShared() || !options.interpreter.empty(); }

    [[nodiscard]] bool needsDynamicSection() const { return hasLoader() || canMove(); }

    [[nodiscard]] bool hasSectionTable() const { return options.strip != StripKind::All; }

    template <typename Body>
    void inParallel(std::size_t count, const Body& body)
    {
        parallelFor(executor, count, [&](std::size_t index) { body(index); });
    }

    template <typename Body>
    void forEachObject(const Body& body)
    {
        inParallel(objects.size(), [&](std::size_t index) { body(*objects[index]); });
    }

    [[nodiscard]] const SymbolEntries& entriesOf(const Symbol& symbol) const
    {
        return symbol.entries == SymbolEntries::none ? noEntries : symbolEntries[symbol.entries];
    }

    // Where code should go to reach a function, which may be a jump table entry.
    [[nodiscard]] std::uint64_t callAddress(const Symbol& symbol) const
    {
        const std::uint32_t jump = entriesOf(symbol).jump;
        return jump != SymbolEntries::none ? jumps->entryAddress(jump) : symbol.address();
    }

    // The address that the whole program sees.
    [[nodiscard]] std::uint64_t visibleAddress(const Symbol& symbol) const
    {
        const bool usesJump = symbol.isIndirect() ||
                              (symbol.needs.load(std::memory_order_relaxed) & need::FixedJump) != 0;
        return usesJump ? callAddress(symbol) : symbol.address();
    }

    template <typename Kind, typename... Arguments>
    Kind* addChunk(Arguments&&... arguments)
    {
        auto owned = std::make_unique<Kind>(std::forward<Arguments>(arguments)...);
        Kind* const chunk = owned.get();
        adoptChunk(std::move(owned));
        return chunk;
    }

    void adoptChunk(std::unique_ptr<Chunk> chunk)
    {
        chunks.push_back(chunk.get());
        ownedChunks.push_back(std::move(chunk));
    }

    // The number of the section with the symbol, for a symbol table.
    [[nodiscard]] std::uint16_t sectionNumberOf(const Symbol& symbol) const;

    [[nodiscard]] const Chunk* findChunk(std::string_view name) const
    {
        const auto found = std::ranges::find(chunks, name, &Chunk::name);
        return found == chunks.end() ? nullptr : *found;
    }

    // Leaves out the libraries that fit.
    template <typename Predicate>
    void dropLibraries(const Predicate& isDropped)
    {
        const auto dropped = std::ranges::stable_partition(libraries, [&](const auto& library)
        { return !isDropped(*library); });
        std::ranges::move(dropped, std::back_inserter(unusedLibraries));
        libraries.erase(dropped.begin(), dropped.end());
    }

    const LinkOptions& options;
    const Machine& machine;
    Executor& executor;
    Problems problems;
    SymbolTable symbols;
    VersionScript versionScript;
    // Maps the versions that libraries define to their numbers in the output.
    std::map<std::pair<const SharedFile*, std::uint16_t>, std::uint16_t> neededVersions;

    std::vector<std::unique_ptr<ObjectFile>> objects; // In the order of their numbers.
    std::vector<std::unique_ptr<SharedFile>> libraries;
    std::vector<std::unique_ptr<SharedFile>> unusedLibraries; // They own the names of symbols.

    std::vector<SymbolEntries> symbolEntries;
    std::vector<Symbol*> listedSymbols; // Those with entries, in the same order.

    std::vector<Chunk*> chunks; // In the order of the output.
    AddressTable* addresses = nullptr;
    JumpTable* jumps = nullptr;
    CopiedData* copies = nullptr;
    CopiedData* readOnlyCopies = nullptr;
    DynamicRelocations* dynamicRelocations = nullptr;
    DynamicNames* dynamicNames = nullptr;
    DynamicSymbols* dynamicSymbols = nullptr;
    SymbolHashes* symbolHashes = nullptr;
    SymbolVersions* symbolVersions = nullptr;
    VersionNeeds* versionNeeds = nullptr;
    VersionDefinitions* versionDefinitions = nullptr;
    DynamicSection* dynamicSection = nullptr;
    UnwindData* unwindData = nullptr;
    UnwindTable* unwindTable = nullptr;
    BuildId* buildId = nullptr;
    DebugSymbols* debugSymbols = nullptr;

    // In the order of the files. Those with a second part that is not in the file come last.
    std::vector<elf::SegmentHeader> segments;
    std::span<std::uint8_t> output; // The whole file, while it is written.
    elf::SegmentHeader threadSegment;
    std::uint64_t headerSize = 0;    // The file header and the segment headers.
    std::uint64_t sectionOffset = 0; // Of the section headers in the file.
    std::uint64_t fileSize = 0;
    std::atomic<bool> usesModuleEntry = false; // Some code asks for all variables of this file.

private:
    static inline const SymbolEntries noEntries;

    std::vector<std::unique_ptr<Chunk>> ownedChunks;
};

// The steps, in order.

// Takes the objects from archives that the program needs, and finds the definition of each
// symbol.
void resolveSymbols(Link& link);
// Leaves out sections that nothing uses.
void dropUnused(Link& link);
// Gives each section its place in an output section.
void placeSections(Link& link);
// Adds the tables that the references need.
void addTables(Link& link);
// Defines the symbols that the linker provides, such as the end of the program.
void defineLinkerSymbols(Link& link);
void assignLinkerSymbols(Link& link);
// Gives everything an address and a place in the file.
void assignAddresses(Link& link);
// Writes the file into `link.output`, which consists of zeros.
void writeFile(Link& link);

} // namespace blitz::link
