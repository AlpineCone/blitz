#pragma once

#include "blitz/hil/nodeBuilder.hpp"
#include "hil/tokenCursor.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace blitz::hil
{

// Finds what the file declares, in whatever order it does so.
class Declarations
{
public:
    // Both return an invalid handle for unknown names.
    virtual Type findType(std::string_view name) = 0;
    // Reads the initial value of a constant first, so that its value is known.
    virtual Symbol findSymbol(std::string_view name) = 0;
    // Defines every named type that the size of the type depends on.
    virtual void define(Type type) = 0;

protected:
    ~Declarations() = default;
};

// Reads types, expressions and statements, and checks them with a NodeBuilder.
class BodyParser
{
public:
    BodyParser(Declarations& surroundings, Module& owner, Body& target, Type returnType,
               const TokenCursor& start)
        : cursor(start), declarations(surroundings), module(owner),
          builder(owner, target, returnType, start.diagnostics)
    {}

    // Returns an invalid handle after an error.
    Type readType();
    // A constant of the type, or an error.
    std::optional<WideInt> readConstant(Type type);
    std::uint32_t readAlignment(); // The `align` was read already.
    Node readExpression();
    Node readInitialValue(Type type);
    Node readBlock();
    Local addParameter(std::string_view name, Type type, SourceLocation location);

    TokenCursor cursor;

private:
    struct VisibleName
    {
        Name name;
        Local local;
    };

    struct VisibleLoop
    {
        Name label;
        Loop loop;
    };

    Node syntaxError(std::string_view wanted);
    Node errorHere(std::string message);

    // Counts how deep the code is nested, as long as the object lives.
    class Nesting
    {
    public:
        explicit Nesting(BodyParser& owner);

        ~Nesting() { --parser.depth; }

        Nesting(const Nesting&) = delete;
        Nesting& operator=(const Nesting&) = delete;

    private:
        BodyParser& parser;
    };

    void locate() { builder.setLocation(cursor.currentLocation()); }

    [[nodiscard]] bool isAtType(std::size_t distance = 0) const;
    [[nodiscard]] bool isAtDeclaration(std::size_t distance = 0) const;
    Type readBaseType();
    std::uint64_t readCount();

    // The first three keep the variables that `is` declares visible.
    Node readChoice();
    Node readBinary(int weakest);
    Node readCast();
    Node readUnary();
    Node readPostfix();
    Node readPrimary();
    Node readNumber();
    Node readList();
    Node readTyped();
    Node readCaseName();
    Node readAt();
    Node readIs(Node value);
    Node readHandler(Node result);
    Node readArguments(Node function);
    Node readIndex(Node base);
    Node readMember(Node base);
    bool readOperands(SmallVector<Node, 4>& operands, SmallVector<lil::Ordering, 2>& orders);
    bool readParts(Type variant, std::optional<std::uint64_t> position,
                   SmallVector<Local, 4>& parts);

    Node readStatement();
    Node readScoped(); // A statement whose variables end with it.
    Node readDeclaration();
    Node readTupleDeclaration();
    Node readSimple(); // An assignment or expression, without the semicolon.
    Node readIf();
    Node readWhile(Name label);
    Node readFor(Name label);
    Node readForIn(Loop loop);
    Node readSwitch();
    Node readMatch(bool isStatement);
    Node readJump();

    std::optional<Local> declare(std::string_view name, Type type, bool isConst,
                                 SourceLocation location);
    [[nodiscard]] Local findLocal(Name name) const;
    Loop openLoop(Name label);
    std::optional<Loop> readLoopName();

    Declarations& declarations;
    Module& module;
    NodeBuilder builder;
    SmallVector<VisibleName, 16> names;
    SmallVector<VisibleLoop, 4> loops;
    std::uint32_t depth = 0;
};

} // namespace blitz::hil
