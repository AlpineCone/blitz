#include "hil/bodyParser.hpp"
#include "hil/signs.hpp"

#include <algorithm>
#include <format>

namespace blitz::hil
{

Node BodyParser::readBlock()
{
    const SourceLocation place = cursor.currentLocation();
    cursor.expect("{");
    const std::size_t mark = names.size();
    SmallVector<Node, 16> statements;
    while (!cursor.hasFailed() && !cursor.accept("}"))
    {
        if (cursor.isAt(TokenKind::End))
        {
            return syntaxError("`}`");
        }
        statements.push(readStatement());
    }
    names.truncate(mark);
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid() : builder.block(statements);
}

Node BodyParser::readScoped()
{
    const std::size_t mark = names.size();
    const Node result = readStatement();
    names.truncate(mark);
    return result;
}

Node BodyParser::readStatement()
{
    const Nesting nesting(*this);
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    const std::string_view word = cursor.spelling(cursor.peek());
    if (cursor.isAtSign("{"))
    {
        return readBlock();
    }
    if (cursor.isAtSign(";"))
    {
        return syntaxError("a statement");
    }
    if (cursor.isAt(TokenKind::Word))
    {
        Name label = {};
        std::string_view start = word;
        if (cursor.isAtSign(":", 1) && !isKeyword(word))
        {
            label = module.names.intern(cursor.nameOf(cursor.peek()));
            cursor.advance();
            cursor.advance();
            start = cursor.spelling(cursor.peek());
            if (start != "while" && start != "for")
            {
                return syntaxError("a loop after the label");
            }
        }
        if (start == "while")
        {
            return readWhile(label);
        }
        if (start == "for")
        {
            return readFor(label);
        }
        if (word == "if")
        {
            return readIf();
        }
        if (word == "switch")
        {
            return readSwitch();
        }
        if (word == "match")
        {
            return readMatch(true);
        }
        if (word == "defer")
        {
            const SourceLocation place = cursor.currentLocation();
            cursor.advance();
            const Node content = readScoped();
            builder.setLocation(place);
            return builder.defer(content);
        }
        if (word == "fallthrough")
        {
            locate();
            cursor.advance();
            cursor.expect(";");
            return builder.fallthrough();
        }
    }
    const Node result =
        cursor.isAtWord("const") || isAtDeclaration() ? readDeclaration() : readSimple();
    cursor.expect(";");
    return cursor.hasFailed() ? builder.invalid() : result;
}

Node BodyParser::readDeclaration()
{
    const SourceLocation start = cursor.currentLocation();
    const bool isConst = cursor.acceptWord("const");
    if (cursor.isAtSign("("))
    {
        // `(u32 a, bool b) = ...` or `(u32, bool) pair = ...`
        const std::size_t position = cursor.currentPosition();
        cursor.advance();
        const Type first = readType();
        const bool hasNames = first.isValid() && cursor.isAt(TokenKind::Word);
        if (!cursor.hasFailed())
        {
            cursor.moveTo(position);
        }
        if (hasNames)
        {
            return readTupleDeclaration();
        }
    }
    const Type type = readType();
    const SourceLocation place = cursor.currentLocation();
    const std::string_view name = cursor.expectName("a name");
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    Node value = {};
    if (cursor.accept("="))
    {
        value = readExpression();
    }
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    const auto local = declare(name, type, isConst, place);
    if (!local)
    {
        return builder.invalid();
    }
    builder.setLocation(value.isValid() ? place : start);
    return builder.declare(*local, value);
}

Node BodyParser::readTupleDeclaration()
{
    struct Part
    {
        Type type;
        std::string_view name;
        SourceLocation location;
        bool isConst;
    };

    const SourceLocation place = cursor.currentLocation();
    cursor.expect("(");
    SmallVector<Part, 4> parts;
    while (!cursor.accept(")"))
    {
        const bool isConst = cursor.acceptWord("const");
        const Type type = readType();
        const SourceLocation location = cursor.currentLocation();
        const std::string_view name = cursor.expectName("a name");
        parts.push({.type = type, .name = name, .location = location, .isConst = isConst});
        if (cursor.hasFailed() || (!cursor.isAtSign(")") && !cursor.expect(",")))
        {
            return builder.invalid();
        }
    }
    cursor.expect("=");
    const Node tuple = readExpression();
    SmallVector<Local, 4> locals;
    for (const Part& part : parts)
    {
        const auto local = declare(part.name, part.type, part.isConst, part.location);
        if (!local)
        {
            return builder.invalid();
        }
        locals.push(*local);
    }
    builder.setLocation(place);
    return builder.unpack(tuple, locals);
}

Node BodyParser::readSimple()
{
    const Node left = readExpression();
    const SourceLocation place = cursor.currentLocation();
    const std::string_view sign = cursor.spelling(cursor.peek());
    if (cursor.isAt(TokenKind::Sign) && sign == "=")
    {
        cursor.advance();
        const Node value = readExpression();
        builder.setLocation(place);
        return builder.assign(left, value);
    }
    if (cursor.isAt(TokenKind::Sign) && sign.size() > 1 && sign.back() == '=')
    {
        if (const auto operation =
                findSign<BinaryOperator>(OperatorSigns, sign.substr(0, sign.size() - 1)))
        {
            cursor.advance();
            const Node value = readExpression();
            builder.setLocation(place);
            return builder.update(*operation, left, value);
        }
    }
    return cursor.hasFailed() ? builder.invalid() : builder.statement(left);
}

Node BodyParser::readIf()
{
    struct Branch
    {
        SourceLocation place;
        Node condition;
        Node content;
    };

    // Long chains of `else if` need no recursion.
    SmallVector<Branch, 4> branches;
    Node result = {};
    do
    {
        const SourceLocation place = cursor.currentLocation();
        cursor.advance();
        const std::size_t mark = names.size();
        cursor.expect("(");
        const Node condition = readChoice();
        cursor.expect(")");
        const Node content = readScoped();
        names.truncate(mark);
        branches.push({.place = place, .condition = condition, .content = content});
        if (!cursor.acceptWord("else"))
        {
            break;
        }
        if (!cursor.isAtWord("if"))
        {
            result = readScoped();
            break;
        }
    }
    while (!cursor.hasFailed());
    for (std::size_t index = branches.size(); index != 0 && !cursor.hasFailed(); --index)
    {
        const Branch& branch = branches[index - 1];
        builder.setLocation(branch.place);
        result = builder.ifThen(branch.condition, branch.content, result);
    }
    return cursor.hasFailed() ? builder.invalid() : result;
}

Loop BodyParser::openLoop(Name label)
{
    const bool isTaken = label.isValid() && std::ranges::any_of(loops, [&](const VisibleLoop& item)
    { return item.label == label; });
    if (isTaken)
    {
        cursor.fail(cursor.currentLocation(),
                    std::format("an outer loop has the label `{}`", module.text(label)));
    }
    const Loop loop = builder.addLoop(label);
    loops.push({.label = label, .loop = loop});
    return loop;
}

Node BodyParser::readWhile(Name label)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    const std::size_t mark = names.size();
    cursor.expect("(");
    const Node condition = readChoice();
    cursor.expect(")");
    const Loop loop = openLoop(label);
    const Node content = readScoped();
    loops.pop();
    names.truncate(mark);
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid() : builder.whileLoop(loop, condition, content);
}

Node BodyParser::readFor(Name label)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    cursor.expect("(");
    const std::size_t mark = names.size();
    const Loop loop = openLoop(label);
    Node start = {};
    Node condition = {};
    Node step = {};
    if (!cursor.isAtSign(";"))
    {
        const bool isDeclaration = isAtDeclaration() || cursor.isAtWord("const");
        if (isDeclaration)
        {
            const std::size_t position = cursor.currentPosition();
            const Type type = cursor.isAtWord("const") ? Type() : readType();
            const bool isIn = type.isValid() && cursor.isAt(TokenKind::Word) &&
                              (cursor.isAtWord("in", 1) || cursor.isAtSign(",", 1));
            if (cursor.hasFailed())
            {
                return builder.invalid();
            }
            cursor.moveTo(position);
            if (isIn)
            {
                const Node result = readForIn(loop);
                loops.pop();
                names.truncate(mark);
                return result;
            }
        }
        start = isDeclaration ? readDeclaration() : readSimple();
    }
    cursor.expect(";");
    if (!cursor.isAtSign(";"))
    {
        condition = readChoice();
    }
    cursor.expect(";");
    if (!cursor.isAtSign(")"))
    {
        step = readSimple();
    }
    cursor.expect(")");
    const Node content = readScoped();
    loops.pop();
    names.truncate(mark);
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid()
                              : builder.forLoop(loop, start, condition, step, content);
}

// The first name follows.
Node BodyParser::readForIn(Loop loop)
{
    const SourceLocation place = cursor.currentLocation();
    const Type type = readType();
    const SourceLocation namePlace = cursor.currentLocation();
    const std::string_view name = cursor.expectName("a name");
    Type indexType = {};
    SourceLocation indexPlace = {};
    std::string_view indexName;
    if (cursor.accept(","))
    {
        indexType = readType();
        indexPlace = cursor.currentLocation();
        indexName = cursor.expectName("a name");
    }
    if (!cursor.acceptWord("in"))
    {
        return syntaxError("`in`");
    }
    const Node values = readExpression();
    Node end = {};
    if (indexName.empty() && cursor.accept(".."))
    {
        end = readExpression();
    }
    cursor.expect(")");
    const auto local = declare(name, type, true, namePlace);
    const auto index =
        indexName.empty() ? std::nullopt : declare(indexName, indexType, true, indexPlace);
    if (!local || cursor.hasFailed())
    {
        return builder.invalid();
    }
    const Node content = readScoped();
    builder.setLocation(place);
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    return end.isValid() ? builder.forRange(loop, *local, values, end, content)
                         : builder.forEach(loop, *local, index, values, content);
}

Node BodyParser::readSwitch()
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    cursor.expect("(");
    const Node value = readExpression();
    cursor.expect(")");
    cursor.expect("{");
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    if (builder.isInvalid(value) || !builder.typeOf(value).isValid())
    {
        // The labels cannot be understood without the type.
        builder.setLocation(place);
        if (!builder.isInvalid(value))
        {
            builder.error("the type of this value is not clear");
        }
        cursor.giveUp();
        return builder.invalid();
    }
    const Type type = builder.typeOf(value);
    SmallVector<Node, 16> cases;
    while (!cursor.accept("}"))
    {
        const SourceLocation casePlace = cursor.currentLocation();
        SmallVector<Node, 8> labels;
        if (cursor.acceptWord("case"))
        {
            do
            {
                const Node first = readExpression();
                const SourceLocation rangePlace = cursor.currentLocation();
                if (cursor.accept(".."))
                {
                    const Node last = readExpression();
                    builder.setLocation(rangePlace);
                    labels.push(builder.range(first, last));
                }
                else
                {
                    labels.push(first);
                }
            }
            while (cursor.accept(","));
        }
        else if (!cursor.acceptWord("else"))
        {
            return syntaxError("`case` or `else`");
        }
        cursor.expect(":");
        const std::size_t mark = names.size();
        SmallVector<Node, 16> statements;
        while (!cursor.hasFailed() && !cursor.isAtWord("case") && !cursor.isAtWord("else") &&
               !cursor.isAtSign("}"))
        {
            statements.push(readStatement());
        }
        names.truncate(mark);
        builder.setLocation(casePlace);
        cases.push(builder.switchCase(type, labels, builder.block(statements)));
        if (cursor.hasFailed())
        {
            return builder.invalid();
        }
    }
    builder.setLocation(place);
    return builder.switchOn(value, cases);
}

Node BodyParser::readMatch(bool isStatement)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    cursor.expect("(");
    const Node value = readExpression();
    cursor.expect(")");
    cursor.expect("{");
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    const Type type = builder.isInvalid(value) ? Type() : builder.typeOf(value);
    builder.setLocation(place);
    if (!type.isValid() || module.types.kind(type) != TypeKind::Variant)
    {
        if (!builder.isInvalid(value))
        {
            builder.error("`match` works with variants");
        }
        cursor.giveUp();
        return builder.invalid();
    }
    SmallVector<Node, 8> cases;
    while (!cursor.accept("}"))
    {
        const SourceLocation casePlace = cursor.currentLocation();
        const std::size_t mark = names.size();
        const bool isElse = cursor.acceptWord("else");
        SmallVector<Local, 4> parts;
        Name name = {};
        if (!isElse)
        {
            if (!cursor.isAt(TokenKind::Word))
            {
                return syntaxError("the name of a case");
            }
            name = module.names.intern(cursor.nameOf(cursor.peek()));
            cursor.advance();
            builder.setLocation(casePlace);
            if (!readParts(type, builder.findCase(type, name), parts))
            {
                cursor.giveUp();
                return builder.invalid();
            }
        }
        cursor.expect("=>");
        Node content = {};
        if (cursor.isAtSign("{"))
        {
            content = readBlock();
        }
        else if (isStatement)
        {
            content = readStatement();
            builder.setLocation(casePlace);
            content = builder.block({&content, 1});
        }
        else
        {
            content = readExpression();
            cursor.expect(";");
        }
        names.truncate(mark);
        builder.setLocation(casePlace);
        if (cursor.hasFailed())
        {
            return builder.invalid();
        }
        cases.push(isElse ? builder.matchElse(content)
                          : builder.matchCase(type, name, parts, content));
    }
    builder.setLocation(place);
    return builder.matchOn(value, cases);
}

std::optional<Loop> BodyParser::readLoopName()
{
    if (cursor.isAt(TokenKind::Word) && !isKeyword(cursor.spelling(cursor.peek())))
    {
        const Name label = module.names.find(cursor.nameOf(cursor.peek()));
        const auto* const found = std::ranges::find(loops, label, &VisibleLoop::label);
        if (!label.isValid() || found == loops.end())
        {
            cursor.fail(cursor.currentLocation(), "no loop around this has that label");
            return std::nullopt;
        }
        cursor.advance();
        return found->loop;
    }
    if (loops.empty())
    {
        cursor.fail(cursor.currentLocation(), "there is no loop here");
        return std::nullopt;
    }
    return loops.back().loop;
}

// `return`, `break` and `continue` are expressions, so that `x catch return` works.
Node BodyParser::readJump()
{
    const SourceLocation place = cursor.currentLocation();
    const std::string_view word = cursor.spelling(cursor.peek());
    cursor.advance();
    if (word != "return")
    {
        const auto loop = readLoopName();
        builder.setLocation(place);
        return !loop             ? builder.invalid()
               : word == "break" ? builder.breakLoop(*loop)
                                 : builder.continueLoop(*loop);
    }
    const bool isEmpty = cursor.isAtSign(";") || cursor.isAtSign(")") || cursor.isAtSign(",") ||
                         cursor.isAtSign(":");
    const Node value = isEmpty ? Node() : readExpression();
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid() : builder.returnValue(value);
}

} // namespace blitz::hil
