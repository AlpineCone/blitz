#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/hil/module.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace blitz::hil
{

// Makes the nodes of one body. Each method checks the types of its parts, adds the conversions
// that happen on their own, and reports what is wrong. It then returns an Invalid node, which
// all methods accept without another message, so one mistake is reported once.
class NodeBuilder
{
public:
    // Results are checked against `returnType`. It is invalid for the initial value of a global.
    NodeBuilder(Module& owner, Body& target, Type returnType, Diagnostics& messages)
        : module(owner), types(owner.types), body(target), resultType(returnType),
          diagnostics(messages)
    {}

    // The place in the source that new nodes and messages refer to.
    void setLocation(SourceLocation position) { location = position; }

    // Goes in front of messages without a place, such as `in `main``.
    void setContext(std::string text) { context = std::move(text); }

    [[nodiscard]] SourceLocation currentLocation() const { return location; }

    Local addLocal(Name name, Type type, bool isConst = false, bool isParameter = false);
    Loop addLoop(Name label = {});

    // Literals. They have no type until `coerce`, or an operand next to them, gives them one.

    Node integer(const WideInt& value); // Read as signed.
    Node integer(std::int64_t value);
    Node floating(const FloatValue& value, std::string_view text = {});
    Node null();
    Node uninit(); // Any value.
    Node list(std::span<const Node> values);
    Node named(Name name, Node value); // For lists.
    Node caseName(Name name, std::span<const Node> arguments = {});

    // Values with a type

    Node boolean(bool value);
    Node text(std::string_view content);
    Node zero(Type type);
    Node local(Local variable);
    Node symbol(Symbol item); // A function or global.
    // A case of an enum, error set or variant.
    Node caseOf(Type type, Name name, std::span<const Node> arguments = {});
    Node make(Type type, std::span<const Node> values);

    // Gives the expression the type, with a conversion if one happens on its own.
    Node coerce(Node node, Type type);
    // Gives a literal the type that it has without any context, or reports that it needs one.
    Node settle(Node node);
    // Whether `coerce` would accept a value of the first type for the second.
    [[nodiscard]] bool converts(Type from, Type to) const;

    // Operations

    Node unary(UnaryOperator operation, Node operand);
    Node binary(BinaryOperator operation, Node left, Node right);
    Node compare(Comparison comparison, Node left, Node right);
    Node logicalAnd(Node left, Node right);
    Node logicalOr(Node left, Node right);
    Node convert(Conversion conversion, Type type, Node operand);
    Node addressOf(Node place);
    Node dereference(Node pointer);
    Node member(Node base, Name name);
    Node member(Node base, std::uint64_t position); // Of a tuple.
    Node element(Node base, Node index);
    Node slice(Node base, Node start, Node end); // Invalid nodes stand for omitted ends.
    Node call(Node function, std::span<const Node> arguments);
    Node select(Node condition, Node whenTrue, Node whenFalse);
    Node isNotNull(Node pointer, Local value);
    Node isCase(Node variant, Name name, std::span<const Local> parts);
    Node tryValue(Node result);
    Node catchError(Node result, Node handler, std::optional<Local> error = {});
    Node rule(RuleKind kind, Node operand);
    Node builtin(BuiltinKind kind, std::span<const Node> operands,
                 std::span<const lil::Ordering> orders = {});

    // The types of the variables that `isNotNull`, `isCase`, `matchCase` and `catchError` need.
    // Invalid or empty after an error, which is reported.
    Type notNullType(Node pointer);
    std::optional<std::uint64_t> findCase(Type variant, Name name);
    [[nodiscard]] SmallVector<Type, 4> partTypes(Type variant, std::uint64_t position) const;

    // Statements

    Node block(std::span<const Node> statements);
    Node declare(Local variable, Node value = {}); // Without a value, the variable has none.
    Node unpack(Node tuple, std::span<const Local> variables);
    Node assign(Node place, Node value);
    Node update(BinaryOperator operation, Node place, Node value);
    Node ifThen(Node condition, Node whenTrue, Node whenFalse = {});
    Node whileLoop(Loop loop, Node condition, Node content);
    Node forLoop(Loop loop, Node start, Node condition, Node step, Node content);
    Node forEach(Loop loop, Local value, std::optional<Local> index, Node values, Node content);
    Node forRange(Loop loop, Local counter, Node start, Node end, Node content);
    // No labels stand for `else`.
    // Its content can end with `fallthrough`.
    Node switchCase(Type type, std::span<const Node> labels, Node content);
    Node range(Node first, Node last); // As a label.
    Node switchOn(Node value, std::span<const Node> cases);
    Node matchCase(Type variant, Name name, std::span<const Local> parts, Node content);
    Node matchElse(Node content);
    Node matchOn(Node variant, std::span<const Node> cases);
    Node breakLoop(Loop loop);
    Node continueLoop(Loop loop);
    Node fallthrough();
    Node returnValue(Node value = {});
    Node defer(Node statement);
    // Checks that an expression makes sense as a statement.
    Node statement(Node expression);

    // The value of an integer expression that is known now.
    [[nodiscard]] std::optional<WideInt> constantInteger(Node node) const;
    [[nodiscard]] std::optional<std::uint64_t> constantUnsigned(Node node) const;

    // Reports an error at the current place and returns an Invalid node.
    Node error(std::string message);
    Node errorAt(Node place, std::string message);

    // Stands for something that was already reported.
    Node invalid() { return add(NodeKind::Invalid, {}); }

    [[nodiscard]] const NodeData& data(Node node) const { return body.data(node); }

    // The parts of the node that NodeKind lists.
    [[nodiscard]] std::span<const Node> partsOf(Node node) const { return body.children(node); }

    [[nodiscard]] Type typeOf(Node node) const { return body.type(node); }

    [[nodiscard]] bool isInvalid(Node node) const { return kindOf(node) == NodeKind::Invalid; }

private:
    [[nodiscard]] NodeKind kindOf(Node node) const { return body.kind(node); }

    [[nodiscard]] TypeKind typeKind(Node node) const { return types.kind(typeOf(node)); }

    [[nodiscard]] std::string nameOf(Type type) const { return types.toString(type); }

    [[nodiscard]] std::uint32_t bitsOf(Type type) const; // Of an integer type.
    [[nodiscard]] bool isUntyped(Node node) const;
    // Whether the node names something in memory or a variable.
    [[nodiscard]] bool hasPlace(Node node) const;
    [[nodiscard]] bool isWritable(Node place) const;
    // The alignment that the address of a place surely has, in bytes.
    [[nodiscard]] std::uint64_t alignmentOf(Node place) const;
    // An error result, or an error if the node is something else.
    bool isErrorResult(Node node);
    // Gives a message unless values of the type can be stored.
    bool checkStored(Type type);
    [[nodiscard]] bool isNever(Node node) const;
    [[nodiscard]] bool anyInvalid(std::initializer_list<Node> nodes) const;
    Node add(NodeKind kind, Type type, std::initializer_list<Node> children = {},
             std::uint64_t number = 0, std::uint8_t detail = 0);
    Node addList(NodeKind kind, Type type, std::span<const Node> children, std::uint64_t number = 0,
                 std::uint8_t detail = 0);
    Node addAt(Node place, NodeKind kind, Type type, std::initializer_list<Node> children,
               std::uint64_t number = 0, std::uint8_t detail = 0);
    Node convertTo(Conversion conversion, Type type, Node operand);
    Node emptyIfInvalid(Node node);

    Node coerceLiteral(Node node, Type type);
    Node coerceCase(Node node, Type type);
    Node coerceInteger(Node node, Type type);
    Node coerceFloat(Node node, Type type);
    Node coerceList(Node node, Type type);
    // Gives both operands the same type.
    bool unify(Node& left, Node& right);
    Node foldLiterals(BinaryOperator operation, Node left, Node right);
    Node condition(Node node);
    Node index(Node node);
    // Follows a pointer to a struct, union, tuple, array or slice.
    Node reach(Node base);
    Node memberAt(Node base, std::uint64_t position, Type type);
    Node checkCast(Type type, Node operand);
    Node castLiteral(Type type, Node operand);
    Node makeCatch(Node result, Node handler, std::optional<Local> error);
    void markAddressTaken(Node place);
    // `never` if all of the statements end that way.
    [[nodiscard]] Type flowOf(std::span<const Node> alternatives) const;
    [[nodiscard]] std::uint64_t alignmentOf(Type pointer) const;
    [[nodiscard]] bool isOpenNumber(Node node) const;
    // The type of a choice between values. It is invalid if something else has to tell the type.
    std::optional<Type> commonType(std::span<const Node> alternatives);
    [[nodiscard]] Type preferredType(std::span<const Node> alternatives) const;
    [[nodiscard]] std::optional<Node> findMismatch(std::span<const Node> alternatives) const;
    Node atomic(BuiltinKind kind, std::span<const Node> operands,
                std::span<const lil::Ordering> orders);
    Node finishBuiltin(BuiltinKind kind, Type type, std::span<const Node> operands,
                       std::uint64_t number = 0);
    bool checkCoverage(Type type, std::span<const Node> cases);

    Module& module;
    TypeTable& types;
    Body& body;
    Type resultType;
    Diagnostics& diagnostics;
    SourceLocation location;
    std::string context;
};

} // namespace blitz::hil
