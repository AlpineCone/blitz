#pragma once

#include "blitz/base/listView.hpp"
#include "blitz/hil/nodeBuilder.hpp"
#include "blitz/hil/types.hpp"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

// The interface for programs that make HIL, such as the frontend of a language:
//
//     hil::Module module(Target::host());
//     hil::ModuleBuilder build(module, diagnostics);
//     const hil::Types& types = build.types;
//     const hil::Symbol sum = build.function("sum", types.i64, {{"data", types.slice(types.i32)}});
//     build.define(sum, [&](hil::CodeBuilder& fn)
//     {
//         const hil::Value total = fn.variable("total", types.i64, 0);
//         fn.forEach(fn.parameter(0), [&](hil::Value value) { total += value.as(types.i64); });
//         fn.ret(total);
//     });
//
// Mistakes are reported to the diagnostics, and building goes on. `hil::verify` finds the rest.
namespace blitz::hil
{

class CodeBuilder;
class Operand;

// An expression. Making one runs nothing: it runs where a statement uses it. Variables and places
// such as `point.x` can be used any number of times, and everything else once. To use a result
// more often, keep it with `CodeBuilder::let`.
class Value
{
public:
    Value(CodeBuilder& owner, Node expression) : code(&owner), content(expression) {}

    [[nodiscard]] CodeBuilder& builder() const { return *code; }

    [[nodiscard]] Node node() const { return content; }

    [[nodiscard]] Type type() const; // Invalid for literals without a type.

    // Parts. Pointers to structs, arrays and slices are followed on the way.

    [[nodiscard]] Value member(std::string_view name) const;
    [[nodiscard]] Value member(std::size_t position) const; // Of a tuple.
    [[nodiscard]] Value operator[](const Operand& index) const;
    [[nodiscard]] Value slice(const Operand& start, const Operand& end) const;
    [[nodiscard]] Value sliceFrom(const Operand& start) const;
    [[nodiscard]] Value operator*() const; // What a pointer points to.
    [[nodiscard]] Value address() const;

    // Conversions

    [[nodiscard]] Value as(Type type) const; // Keeps the value, or traps.
    [[nodiscard]] Value truncate(Type type) const;
    [[nodiscard]] Value bitCast(Type type) const;
    [[nodiscard]] Value pointerCast(Type type) const;

    [[nodiscard]] Value operator-() const;
    [[nodiscard]] Value operator~() const;
    [[nodiscard]] Value operator!() const;

    // Statements that change the variable or memory

    void set(const Operand& value) const;
    void operator+=(const Operand& value) const;
    void operator-=(const Operand& value) const;
    void operator*=(const Operand& value) const;
    void operator/=(const Operand& value) const;
    void operator%=(const Operand& value) const;
    void operator&=(const Operand& value) const;
    void operator|=(const Operand& value) const;
    void operator^=(const Operand& value) const;
    void operator<<=(const Operand& value) const;
    void operator>>=(const Operand& value) const;

private:
    CodeBuilder* code;
    Node content;
};

// What functions take as a value: an expression, a function or global, or a literal of C++.
// Numbers get their type from the place where they are used.
// NOLINTBEGIN(google-explicit-constructor)
class Operand
{
public:
    Operand(Value value) : content(value) {}

    Operand(Symbol symbol) : content(symbol) {}

    Operand(std::nullptr_t) : content(nullptr) {}

    Operand(std::same_as<bool> auto value) : content(value) {}

    template <std::integral Number>
        requires(!std::same_as<Number, bool>)
    Operand(Number value)
        : content(Integer{.bits = static_cast<std::uint64_t>(value),
                          .isNegative = std::is_signed_v<Number> && value < 0})
    {}

    Operand(double value) : content(value) {}

    Operand(const char* text) : content(std::string_view(text)) {}

    Operand(std::string_view text) : content(text) {}

    // The builder of the expression, if it is one.
    [[nodiscard]] CodeBuilder* builder() const;
    [[nodiscard]] Node node(CodeBuilder& code) const;

private:
    struct Integer
    {
        std::uint64_t bits;
        bool isNegative;
    };

    std::variant<Value, Symbol, std::nullptr_t, bool, Integer, double, std::string_view> content;
};

// NOLINTEND(google-explicit-constructor)

// At least one side of each has to be a Value.

[[nodiscard]] Value operator+(const Operand& left, const Operand& right);
[[nodiscard]] Value operator-(const Operand& left, const Operand& right);
[[nodiscard]] Value operator*(const Operand& left, const Operand& right);
[[nodiscard]] Value operator/(const Operand& left, const Operand& right);
[[nodiscard]] Value operator%(const Operand& left, const Operand& right);
[[nodiscard]] Value operator&(const Operand& left, const Operand& right);
[[nodiscard]] Value operator|(const Operand& left, const Operand& right);
[[nodiscard]] Value operator^(const Operand& left, const Operand& right);
[[nodiscard]] Value operator<<(const Operand& left, const Operand& right);
[[nodiscard]] Value operator>>(const Operand& left, const Operand& right);
[[nodiscard]] Value operator==(const Operand& left, const Operand& right);
[[nodiscard]] Value operator!=(const Operand& left, const Operand& right);
[[nodiscard]] Value operator<(const Operand& left, const Operand& right);
[[nodiscard]] Value operator<=(const Operand& left, const Operand& right);
[[nodiscard]] Value operator>(const Operand& left, const Operand& right);
[[nodiscard]] Value operator>=(const Operand& left, const Operand& right);
// The right side only runs if it matters, as in C.
[[nodiscard]] Value operator&&(const Operand& left, const Operand& right);
[[nodiscard]] Value operator||(const Operand& left, const Operand& right);

class SwitchBuilder;
class MatchBuilder;

// Makes the code of one function. The functions `content` add the statements inside of a block.
class CodeBuilder
{
public:
    CodeBuilder(Module& owner, Symbol target, Diagnostics& messages);
    CodeBuilder(const CodeBuilder&) = delete;
    CodeBuilder& operator=(const CodeBuilder&) = delete;

    // Completes the function. ModuleBuilder::define does this on its own.
    void finish();

    // The place in the source that messages and debug information refer to from now on.
    void setLocation(SourceLocation location) { nodes.setLocation(location); }

    // Values

    [[nodiscard]] Value parameter(std::size_t position);
    // The operand as an expression, of the given type if there is one.
    [[nodiscard]] Value value(const Operand& operand, Type type = {});
    [[nodiscard]] Value zero(Type type);
    [[nodiscard]] Value uninit(); // Any value.
    // The members of a struct or tuple, or the elements of an array or vector.
    [[nodiscard]] Value make(Type type, ListView<Operand> values);
    // A name of an enum or error set, or a case of a variant.
    [[nodiscard]] Value caseOf(Type type, std::string_view name, ListView<Operand> values = {});
    [[nodiscard]] Value call(const Operand& function, ListView<Operand> arguments);
    [[nodiscard]] Value select(const Operand& condition, const Operand& whenTrue,
                               const Operand& whenFalse);
    [[nodiscard]] Value rule(RuleKind kind, const Operand& operand);
    [[nodiscard]] Value builtin(BuiltinKind kind, ListView<Operand> operands,
                                ListView<lil::Ordering> orders = {});
    // The value of an error result. Returns the error from the function, if it is one.
    [[nodiscard]] Value tryValue(const Operand& result);
    [[nodiscard]] Value catchError(const Operand& result, const Operand& otherwise);

    // The content gets the error, and has to leave the block. For results without a value, it
    // may also reach its end.
    template <std::invocable<Value> Content>
    [[nodiscard]] Value catchError(const Operand& result, Content&& content)
    {
        const Node node = result.node(*this);
        const Local error = errorOf(node);
        const Node handler = collect([&] { content(value(error)); });
        return {*this, nodes.catchError(node, handler, error)};
    }

    // Variables

    [[nodiscard]] Value variable(std::string_view name, Type type); // Without a value.
    [[nodiscard]] Value variable(std::string_view name, Type type, const Operand& initial);

    // Runs the expression now and keeps the result.
    [[nodiscard]] Value let(const Operand& operand) { return let("value", operand); }

    [[nodiscard]] Value let(std::string_view name, const Operand& operand);

    // Statements

    void run(const Operand& call); // Ignores the result.
    void ret();
    void ret(const Operand& result);
    void trap();

    template <std::invocable Content>
    void block(Content&& content)
    {
        addStatement(collect(content));
    }

    template <std::invocable Content>
    void ifThen(const Operand& condition, Content&& content)
    {
        const Node chosen = condition.node(*this);
        addStatement(nodes.ifThen(chosen, collect(content)));
    }

    template <std::invocable Content, std::invocable Other>
    void ifThen(const Operand& condition, Content&& content, Other&& otherwise)
    {
        const Node chosen = condition.node(*this);
        const Node whenTrue = collect(content);
        addStatement(nodes.ifThen(chosen, whenTrue, collect(otherwise)));
    }

    // Runs the content with a pointer that is not null.
    template <std::invocable<Value> Content>
    void ifNotNull(const Operand& pointer, Content&& content)
    {
        ifNotNull(pointer, content, [] {});
    }

    template <std::invocable<Value> Content, std::invocable Other>
    void ifNotNull(const Operand& pointer, Content&& content, Other&& otherwise)
    {
        const Checked checked = checkNotNull(pointer.node(*this));
        const Node whenTrue = collect([&] { content(value(checked.variables[0])); });
        addStatement(nodes.ifThen(checked.condition, whenTrue, collect(otherwise)));
    }

    // Runs the content with the values of the case, if the variant holds it.
    template <std::invocable<std::span<const Value>> Content>
    void ifCase(const Operand& variant, std::string_view name, Content&& content)
    {
        ifCase(variant, name, content, [] {});
    }

    template <std::invocable<std::span<const Value>> Content, std::invocable Other>
    void ifCase(const Operand& variant, std::string_view name, Content&& content, Other&& otherwise)
    {
        const Checked checked = checkCase(variant.node(*this), name);
        const std::vector<Value> parts = values(checked.variables);
        const Node whenTrue = collect([&] { content(std::span(parts)); });
        addStatement(nodes.ifThen(checked.condition, whenTrue, collect(otherwise)));
    }

    // Loops. Their conditions and steps run again each time.

    template <std::invocable Content>
    void whileLoop(const Operand& condition, Content&& content)
    {
        const Node chosen = condition.node(*this);
        const Loop loop = openLoop();
        const Node inside = collect(content);
        closeLoop(nodes.whileLoop(loop, chosen, inside));
    }

    // Repeats until something leaves the loop.
    template <std::invocable Content>
    void loop(Content&& content)
    {
        whileLoop(true, content);
    }

    // The step is one statement that changes something. It also runs after `continueLoop`.
    template <std::invocable Step, std::invocable Content>
    void forLoop(const Operand& condition, Step&& step, Content&& content)
    {
        const Node chosen = condition.node(*this);
        const Node next = onlyStatement(collect(step));
        const Loop loop = openLoop();
        const Node inside = collect(content);
        closeLoop(nodes.forLoop(loop, {}, chosen, next, inside));
    }

    // Counts from `start` to the number in front of `end`.
    template <std::invocable<Value> Content>
    void forRange(Type type, const Operand& start, const Operand& end, Content&& content)
    {
        const Node first = start.node(*this);
        const Node last = end.node(*this);
        const Loop loop = openLoop();
        const Local counter = nodes.addLocal(intern("index"), type, true);
        const Node inside = collect([&] { content(value(counter)); });
        closeLoop(nodes.forRange(loop, counter, first, last, inside));
    }

    // Visits an array or slice. The content gets each element, and its position if it wants.
    template <typename Content>
        requires std::invocable<Content, Value> || std::invocable<Content, Value, Value>
    void forEach(const Operand& elements, Content&& content)
    {
        const Node list = elements.node(*this);
        const Loop loop = openLoop();
        const Local item = nodes.addLocal({}, elementType(list), true);
        if constexpr (std::invocable<Content, Value, Value>)
        {
            const Local position = nodes.addLocal(
                intern("index"), module.types.pointerInt(Signedness::Unsigned), true);
            const Node inside = collect([&] { content(value(item), value(position)); });
            closeLoop(nodes.forEach(loop, item, position, list, inside));
        }
        else
        {
            const Node inside = collect([&] { content(value(item)); });
            closeLoop(nodes.forEach(loop, item, {}, list, inside));
        }
    }

    // The innermost loop around the current place.
    [[nodiscard]] Loop currentLoop();

    void breakLoop() { breakLoop(currentLoop()); }

    void breakLoop(Loop loop);

    void continueLoop() { continueLoop(currentLoop()); }

    void continueLoop(Loop loop);

    // Runs the content when the block around it ends, in whatever way.
    template <std::invocable Content>
    void defer(Content&& content)
    {
        addStatement(nodes.defer(collect(content)));
    }

    // The content adds cases to the builder that it gets.
    template <std::invocable<SwitchBuilder&> Content>
    void switchOn(const Operand& operand, Content&& content);
    template <std::invocable<MatchBuilder&> Content>
    void match(const Operand& variant, Content&& content);

    // For everything that has no function here.

    [[nodiscard]] NodeBuilder& nodeBuilder() { return nodes; }

    void addStatement(Node statement);

    // The statements that the content adds, as one block.
    template <std::invocable Content>
    [[nodiscard]] Node collect(Content&& content)
    {
        openBlocks.emplace_back();
        content();
        const Node result = nodes.block(openBlocks.back());
        openBlocks.pop_back();
        return result;
    }

    [[nodiscard]] Name intern(std::string_view name);

    [[nodiscard]] Value value(Local local) { return {*this, nodes.local(local)}; }

private:
    friend class MatchBuilder;

    // A condition that also gives variables a value.
    struct Checked
    {
        Node condition;
        SmallVector<Local, 4> variables;
    };

    [[nodiscard]] Node onlyStatement(Node block);
    Checked checkNotNull(Node pointer);
    Checked checkCase(Node variant, std::string_view name);
    Loop openLoop();
    void closeLoop(Node loop);
    Local errorOf(Node result);
    [[nodiscard]] Type elementType(Node list) const;
    [[nodiscard]] SmallVector<Local, 4> partsOf(Type variant, Name name);
    [[nodiscard]] std::vector<Value> values(std::span<const Local> locals);
    [[nodiscard]] SmallVector<Node, 8> nodesOf(std::span<const Operand> operands);

    Module& module;
    Symbol symbol;
    NodeBuilder nodes;
    std::vector<SmallVector<Node, 8>> openBlocks;
    std::vector<Loop> openLoops;
};

// A label of a switch: one value, or all from the first to the last.
class Label
{
public:
    // NOLINTNEXTLINE(google-explicit-constructor): most labels are one value.
    Label(const Operand& value) : first(value), last(value), isRange(false) {}

    template <typename Number>
        requires std::constructible_from<Operand, Number>
    // NOLINTNEXTLINE(google-explicit-constructor)
    Label(Number value) : Label(Operand(value))
    {}

    Label(const Operand& from, const Operand& to) : first(from), last(to), isRange(true) {}

    [[nodiscard]] Node node(CodeBuilder& code) const;

private:
    Operand first;
    Operand last;
    bool isRange;
};

class SwitchBuilder
{
public:
    SwitchBuilder(CodeBuilder& owner, Type valueType) : code(owner), type(valueType) {}

    template <std::invocable Content>
    void on(ListView<Label> labels, Content&& content)
    {
        SmallVector<Node, 4> items;
        for (const Label& label : labels)
        {
            items.push(label.node(code));
        }
        cases.push_back(code.nodeBuilder().switchCase(type, items, code.collect(content)));
    }

    // For all other values.
    template <std::invocable Content>
    void otherwise(Content&& content)
    {
        cases.push_back(code.nodeBuilder().switchCase(type, {}, code.collect(content)));
    }

    // Ends the content of a case, and goes on with the next one.
    void fallthrough() { code.addStatement(code.nodeBuilder().fallthrough()); }

private:
    friend class CodeBuilder;

    CodeBuilder& code;
    Type type;
    std::vector<Node> cases;
};

class MatchBuilder
{
public:
    MatchBuilder(CodeBuilder& owner, Type variantType) : code(owner), type(variantType) {}

    // The content gets the values of the case.
    template <std::invocable<std::span<const Value>> Content>
    void on(std::string_view name, Content&& content)
    {
        const Name caseName = code.intern(name);
        const SmallVector<Local, 4> parts = code.partsOf(type, caseName);
        const std::vector<Value> values = code.values(parts);
        const Node inside = code.collect([&] { content(std::span(values)); });
        cases.push_back(code.nodeBuilder().matchCase(type, caseName, parts, inside));
    }

    // For all other cases.
    template <std::invocable Content>
    void otherwise(Content&& content)
    {
        cases.push_back(code.nodeBuilder().matchElse(code.collect(content)));
    }

private:
    friend class CodeBuilder;

    CodeBuilder& code;
    Type type;
    std::vector<Node> cases;
};

template <std::invocable<SwitchBuilder&> Content>
void CodeBuilder::switchOn(const Operand& operand, Content&& content)
{
    const Node node = nodes.settle(operand.node(*this));
    SwitchBuilder builder(*this, nodes.typeOf(node));
    content(builder);
    addStatement(nodes.switchOn(node, builder.cases));
}

template <std::invocable<MatchBuilder&> Content>
void CodeBuilder::match(const Operand& variant, Content&& content)
{
    const Node node = nodes.settle(variant.node(*this));
    MatchBuilder builder(*this, nodes.typeOf(node));
    content(builder);
    addStatement(nodes.matchOn(node, builder.cases));
}

struct ParameterSpec
{
    std::string_view name;
    Type type;
};

struct FunctionOptions
{
    Linkage linkage = Linkage::Internal;
    Visibility visibility = Visibility::Default;
    bool isVariadic = false; // Only for functions from elsewhere.
    InlineHint inlineHint = InlineHint::None;
    bool isCold = false;
    SourceLocation location = {};
};

struct GlobalOptions
{
    Linkage linkage = Linkage::Internal;
    Visibility visibility = Visibility::Default;
    bool isConst = false;
    bool isThreadLocal = false;
    bool isExtern = false; // Defined elsewhere.
    std::uint32_t alignment = 0;
    std::string_view section = {};
    SourceLocation location = {};
};

// Fills a module.
class ModuleBuilder
{
public:
    ModuleBuilder(Module& owner, Diagnostics& messages)
        : types(owner), module(owner), diagnostics(messages)
    {}

    const Types types;

    // A function of this module. `define` adds its code, so functions can call each other.
    Symbol function(std::string_view name, Type result, ListView<ParameterSpec> parameters,
                    const FunctionOptions& options = {});
    // A function from elsewhere that follows the conventions of C.
    Symbol externFunction(std::string_view name, Type result, ListView<ParameterSpec> parameters,
                          const FunctionOptions& options = {});

    template <std::invocable<CodeBuilder&> Content>
    void define(Symbol function, Content&& content)
    {
        CodeBuilder code(module, function, diagnostics);
        content(code);
        code.finish();
    }

    // Starts as zero, unless `initialize` gives it a value.
    Symbol global(std::string_view name, Type type, const GlobalOptions& options = {});
    void initialize(Symbol global, const Operand& value);

    // The content returns the value. It may call functions, which then run at compile time.
    template <typename Content>
        requires std::convertible_to<std::invoke_result_t<Content, CodeBuilder&>, Operand>
    void initialize(Symbol global, Content&& content)
    {
        CodeBuilder code(module, global, diagnostics);
        finishGlobal(global, code, content(code));
    }

private:
    Name newName(std::string_view name, SourceLocation location);
    Symbol addFunction(std::string_view name, Type result, ListView<ParameterSpec> parameters,
                       const FunctionOptions& options, bool isExtern);
    void finishGlobal(Symbol global, CodeBuilder& code, const Operand& value);

    Module& module;
    Diagnostics& diagnostics;
};

} // namespace blitz::hil
