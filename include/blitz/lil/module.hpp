#pragma once

#include "blitz/base/stringInterner.hpp"
#include "blitz/lil/function.hpp"
#include "blitz/target/dataLayout.hpp"
#include "blitz/target/target.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace blitz::lil
{

enum class Linkage : std::uint8_t
{
    Internal, // Visible only in its module.
    Export,
    Weak, // Another definition may replace it. A missing one has address zero.
    Once  // Several modules may define it equally, and one definition is kept.
};

enum class Visibility : std::uint8_t
{
    Default,
    Hidden,   // Not visible outside the linked file.
    Protected // Visible, but not replaceable at load time.
};

// What functions and globals have in common.
struct SymbolInfo
{
    Name name;
    Name section = {};           // Invalid for the usual section.
    std::uint32_t alignment = 0; // Zero for the usual alignment.
    Linkage linkage = Linkage::Internal;
    Visibility visibility = Visibility::Default;
};

// An address inside the content of a global.
struct AddressItem
{
    std::uint64_t offset;
    Symbol symbol;
    std::int64_t addend = 0;

    friend bool operator==(const AddressItem&, const AddressItem&) = default;
};

struct Global
{
    bool isConst = false;
    bool isThreadLocal = false;
    bool isDeclaration = false;
    std::vector<std::uint8_t> bytes = {};
    std::vector<AddressItem> addresses = {}; // Ordered by offset. Their bytes are zero.
    std::uint64_t zeroTail = 0;              // Zero bytes that follow `bytes`.

    [[nodiscard]] std::uint64_t size() const { return bytes.size() + zeroTail; }
};

// Functions and globals that are compiled together. Adding symbols needs exclusive access.
// Afterwards, threads may work on different functions at the same time.
class Module
{
public:
    explicit Module(const Target& target);

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    [[nodiscard]] const Target& target() const { return ownTarget; }

    [[nodiscard]] const DataLayout& layout() const { return ownLayout; }

    // The name must be new. The function starts as a declaration.
    Function& addFunction(std::string_view name, const Signature& signature,
                          Linkage linkage = Linkage::Internal);
    Symbol addGlobal(std::string_view name, Global global, Linkage linkage = Linkage::Internal);

    // Returns an invalid handle for an unknown name.
    [[nodiscard]] Symbol find(std::string_view name) const;

    [[nodiscard]] std::size_t symbolCount() const { return symbols.size(); }

    [[nodiscard]] const SymbolInfo& info(Symbol symbol) const
    {
        return symbols[symbol.index()].info;
    }

    [[nodiscard]] SymbolInfo& info(Symbol symbol) { return symbols[symbol.index()].info; }

    [[nodiscard]] std::string_view name(Symbol symbol) const
    {
        return names.text(info(symbol).name);
    }

    void setSection(Symbol symbol, std::string_view section)
    {
        info(symbol).section = names.intern(section);
    }

    // The text of an interned name, such as a section.
    [[nodiscard]] std::string_view text(Name name) const { return names.text(name); }

    // Null when the symbol is of the other sort.
    [[nodiscard]] Function* function(Symbol symbol);
    [[nodiscard]] const Function* function(Symbol symbol) const;
    [[nodiscard]] Global* global(Symbol symbol);
    [[nodiscard]] const Global* global(Symbol symbol) const;

    [[nodiscard]] bool isDeclaration(Symbol symbol) const;

private:
    struct Entry
    {
        SymbolInfo info;
        std::unique_ptr<Function> function;
        std::unique_ptr<Global> global;
    };

    Symbol addSymbol(std::string_view name, Linkage linkage);

    Target ownTarget;
    DataLayout ownLayout;
    StringInterner names;
    std::vector<Entry> symbols;
    std::vector<Symbol> symbolByName; // Indexed by Name.
};

} // namespace blitz::lil
