#pragma once

#include "blitz/base/arena.hpp"
#include "blitz/base/hashMap.hpp"
#include "object/elf.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <vector>

namespace blitz::link
{

namespace elf = object::elf;

class Chunk;
class InputFile;
struct InputSection;
struct MergedPiece;

// What the references to a symbol need besides its address. Found by looking at all
// relocations.
namespace need
{
inline constexpr std::uint32_t Address = 1;       // An entry in the address table.
inline constexpr std::uint32_t Jump = 2;          // A small piece of code that jumps to it.
inline constexpr std::uint32_t FixedJump = 4;     // The same, and its place is the address.
inline constexpr std::uint32_t Copy = 8;          // A copy of a variable from a library.
inline constexpr std::uint32_t ThreadOffset = 16; // Table entry: distance to the thread pointer.
inline constexpr std::uint32_t ThreadPair = 32;   // Table entries for `__tls_get_addr`.
inline constexpr std::uint32_t ThreadCall = 64;   // Table entries for TLS descriptors.
inline constexpr std::uint32_t Dynamic = 128;     // The loader has to know the symbol.
inline constexpr std::uint32_t JumpTarget = 256;  // Only the table entry that a jump uses.
} // namespace need

// Where a symbol has its extra entries. Only few symbols have any.
struct SymbolEntries
{
    static constexpr std::uint32_t none = 0xffffffff;

    std::uint32_t address = none; // These count entries of the address table.
    std::uint32_t threadOffset = none;
    std::uint32_t threadPair = none;
    std::uint32_t threadCall = none;
    std::uint32_t jumpTarget = none; // Where the jump goes. Often the same as `address`.
    std::uint32_t jump = none;
    std::uint32_t dynamic = none; // In the table of dynamic symbols.
};

// A symbol after all files agree on its definition. Global ones exist once for all files.
struct Symbol
{
    std::string_view name;           // Without a version.
    InputFile* file = nullptr;       // The one that defines it, if any.
    InputSection* section = nullptr; // Null for absolute symbols and those of libraries.
    const Chunk* copy = nullptr;     // Where a copy from a library is. The value counts from it.
    MergedPiece* piece = nullptr;    // Set instead if the content of the section was merged.
    std::uint64_t value = 0;         // Relative to the section or piece.
    std::uint64_t rank = ~std::uint64_t{0};      // Definitions with a smaller one win.
    std::uint32_t index = 0;                     // In the symbol table of the file.
    std::uint32_t entries = SymbolEntries::none; // Position in the list of `SymbolEntries`.
    std::atomic<std::uint32_t> needs = 0;
    std::atomic<std::uint32_t> groupOwner = ~std::uint32_t{0}; // The first file with this group.
    std::atomic<bool> isRequired = false; // A reference does not accept that it is missing.
    std::uint16_t version = elf::GlobalVersion;
    elf::SymbolType type = elf::SymbolType::None;
    elf::Visibility visibility = elf::Visibility::Default; // The strictest of all files.
    bool isWeak = false;
    bool isImported = false;      // The loader chooses the definition.
    bool isExported = false;      // Others can use it.
    bool isDynamic = false;       // The loader knows it.
    bool isLinkerDefined = false; // `value` is the final address, known after the layout.

    [[nodiscard]] bool isDefined() const { return file != nullptr; }

    [[nodiscard]] bool isFunction() const
    {
        return type == elf::SymbolType::Function || type == elf::SymbolType::IndirectFunction;
    }

    // Whether the program asks a function for the address when it starts.
    [[nodiscard]] bool isIndirect() const
    {
        return type == elf::SymbolType::IndirectFunction && !isImported;
    }

    // Whether the value does not change with the place where the program is loaded.
    [[nodiscard]] bool isAbsolute() const
    {
        return section == nullptr && piece == nullptr && !isImported && !isLinkerDefined;
    }

    [[nodiscard]] bool isCopied() const { return copy != nullptr; }

    // The final address, without any table entry in between. Zero if nothing defines it.
    [[nodiscard]] std::uint64_t address() const;

    void require(std::uint32_t what)
    {
        // Most references find that everything is there already.
        if ((needs.load(std::memory_order_relaxed) & what) != what)
        {
            needs.fetch_or(what, std::memory_order_relaxed);
        }
    }
};

// All global symbols by name. Every method can be called from several threads.
class SymbolTable
{
public:
    // Returns the same symbol for equal names. The name has to stay valid.
    Symbol* intern(std::string_view name, std::uint64_t hash);

    Symbol* intern(std::string_view name) { return intern(name, hashValue(name)); }

    // Returns null for names that nothing mentions.
    [[nodiscard]] Symbol* find(std::string_view name);

    // Protects the definition of a symbol while files compete for it.
    [[nodiscard]] std::mutex& lockOf(const Symbol& symbol)
    {
        return locks[mixHash(reinterpret_cast<std::uintptr_t>(&symbol)) % locks.size()];
    }

    // Visits every symbol, in no particular order.
    template <typename Visit>
    void forEach(const Visit& visit)
    {
        for (Part& part : parts)
        {
            for (Symbol* const symbol : part.symbols)
            {
                visit(*symbol);
            }
        }
    }

private:
    struct alignas(64) Part
    {
        std::mutex mutex;
        HashIndex index;
        std::vector<Symbol*> symbols;
        Arena arena;
    };

    static std::size_t partOf(std::uint64_t hash) { return hash >> 58; }

    std::array<Part, 64> parts;
    std::array<std::mutex, 256> locks;
};

} // namespace blitz::link
