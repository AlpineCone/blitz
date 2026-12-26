#pragma once

#include "blitz/base/smallVector.hpp"
#include "blitz/hil/node.hpp"
#include "blitz/lil/module.hpp"
#include "blitz/target/target.hpp"
#include "blitz/types/typeLayout.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::hil
{

using lil::InlineHint;
using lil::Linkage;
using lil::Visibility;

struct LocalData
{
    Name name = {}; // Invalid for unnamed variables.
    Type type = {};
    bool isConst = false;
    bool isParameter = false;
    bool isAddressTaken = false;
    SourceLocation location = {};
};

struct LoopData
{
    Name label = {}; // Invalid without a label.
    bool hasBreak = false;
};

// The nodes of one function, or of the initial value of one global.
class Body
{
public:
    [[nodiscard]] const NodeData& data(Node node) const { return nodes[node.index()]; }

    [[nodiscard]] NodeKind kind(Node node) const { return data(node).kind; }

    [[nodiscard]] Type type(Node node) const { return data(node).type; }

    [[nodiscard]] SourceLocation location(Node node) const { return data(node).location; }

    [[nodiscard]] std::span<const Node> children(Node node) const
    {
        const NodeData& item = data(node);
        return std::span<const Node>(pool).subspan(item.firstChild, item.childCount);
    }

    [[nodiscard]] Node child(Node node, std::size_t index) const { return children(node)[index]; }

    [[nodiscard]] const WideInt& integer(Node node) const { return integers[data(node).number]; }

    [[nodiscard]] const FloatValue& floating(Node node) const
    {
        return floats[data(node).number].value;
    }

    [[nodiscard]] Local local(Node node) const { return Local(data(node).number); }

    [[nodiscard]] Symbol symbol(Node node) const { return Symbol(data(node).number); }

    [[nodiscard]] const LocalData& data(Local local) const { return locals[local.index()]; }

    [[nodiscard]] const LoopData& data(Loop loop) const { return loops[loop.index()]; }

    [[nodiscard]] std::size_t nodeCount() const { return nodes.size(); }

    [[nodiscard]] std::size_t localCount() const { return locals.size(); }

    [[nodiscard]] std::size_t loopCount() const { return loops.size(); }

    // How many levels of nodes are inside each other.
    [[nodiscard]] std::uint32_t depth() const { return root.isValid() ? data(root).depth : 0; }

    // Whether something went wrong when it was built.
    [[nodiscard]] bool hasErrors() const { return isBroken; }

    // The block of a function, or an initial value. Invalid for declarations.
    Node root = {};

private:
    friend class NodeBuilder;

    struct FloatLiteral
    {
        FloatValue value;
        std::string text; // As written, so that it is only rounded once. Empty when calculated.
    };

    SmallVector<NodeData, 0> nodes;
    SmallVector<Node, 0> pool;
    SmallVector<WideInt, 0> integers;
    SmallVector<FloatLiteral, 0> floats;
    SmallVector<LocalData, 0> locals;
    SmallVector<LoopData, 0> loops;
    bool isBroken = false;
};

struct Function
{
    Type type = {}; // Always a function type.
    Body body = {}; // Its first locals are the parameters.
    InlineHint inlineHint = InlineHint::None;
    bool isCold = false;
};

struct Global
{
    Type type = {};
    Body body = {}; // Without a root, the global starts as zero.
    bool isConst = false;
    bool isThreadLocal = false;
};

struct SymbolInfo
{
    Name name = {};
    Linkage linkage = Linkage::Internal;
    Visibility visibility = Visibility::Default;
    bool isExtern = false; // Defined outside of this module.
    std::uint32_t alignment = 0;
    Name section = {};
    SourceLocation location = {};
};

// The types, functions and globals that are compiled together.
class Module
{
public:
    explicit Module(const Target& target);

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    // Functions and globals keep their address when more are added.
    Symbol addFunction(const SymbolInfo& info, Type type);
    Symbol addGlobal(const SymbolInfo& info, Type type);

    // Returns an invalid handle for an unknown name.
    [[nodiscard]] Symbol find(std::string_view symbolName) const;
    [[nodiscard]] Type findType(std::string_view typeName) const;

    // Whether zero is a value of the type. Pointers that cannot be null have no such value.
    [[nodiscard]] bool canBeZero(Type type) const;

    [[nodiscard]] std::size_t symbolCount() const { return entries.size(); }

    [[nodiscard]] const SymbolInfo& info(Symbol symbol) const
    {
        return entries[symbol.index()].info;
    }

    [[nodiscard]] SymbolInfo& info(Symbol symbol) { return entries[symbol.index()].info; }

    [[nodiscard]] std::string_view name(Symbol symbol) const
    {
        return names.text(info(symbol).name);
    }

    // Null when the symbol is of the other sort.
    [[nodiscard]] Function* function(Symbol symbol) const
    {
        return entries[symbol.index()].function.get();
    }

    [[nodiscard]] Global* global(Symbol symbol) const
    {
        return entries[symbol.index()].global.get();
    }

    // How many levels of nodes are inside each other, in the deepest body.
    [[nodiscard]] std::uint32_t depth() const;

    [[nodiscard]] std::string_view text(Name item) const { return names.text(item); }

    std::string moduleName;
    const Target target;
    const DataLayout layout;
    StringInterner names;
    TypeTable types{names};
    mutable TypeLayouts typeLayouts{types, layout}; // Remembers results, so const is enough.

private:
    struct Entry
    {
        SymbolInfo info;
        std::unique_ptr<Function> function;
        std::unique_ptr<Global> global;
    };

    Symbol add(Entry entry);

    std::vector<Entry> entries;
    HashMap<Name, Symbol> symbolByName;
    mutable HashMap<Name, Type> typeByName; // Filled when something is looked up.
    mutable std::size_t typesSeen = 0;
};

} // namespace blitz::hil
