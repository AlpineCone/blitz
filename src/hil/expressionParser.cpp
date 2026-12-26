#include "blitz/hil/builtins.hpp"
#include "hil/bodyParser.hpp"
#include "hil/signs.hpp"
#include "types/names.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <string>

namespace blitz::hil
{

Node BodyParser::readExpression()
{
    const std::size_t mark = names.size();
    const Node result = readChoice();
    names.truncate(mark);
    return result;
}

Node BodyParser::readChoice()
{
    const Nesting nesting(*this);
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    const std::size_t mark = names.size();
    Node result = readBinary(strength::Or);
    if (cursor.isAtSign("?"))
    {
        const SourceLocation place = cursor.currentLocation();
        cursor.advance();
        const Node whenTrue = readExpression();
        cursor.expect(":");
        names.truncate(mark);
        const Node whenFalse = readExpression();
        builder.setLocation(place);
        result = builder.select(result, whenTrue, whenFalse);
    }
    while (cursor.isAtWord("catch"))
    {
        names.truncate(mark);
        result = readHandler(result);
    }
    return cursor.hasFailed() ? builder.invalid() : result;
}

Node BodyParser::readHandler(Node result)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    const std::size_t mark = names.size();
    std::optional<Local> caught;
    if (isAtType() && cursor.isAt(TokenKind::Word, 1))
    {
        const SourceLocation typePlace = cursor.currentLocation();
        const Type type = readType();
        const SourceLocation namePlace = cursor.currentLocation();
        caught = declare(cursor.expectName("a name for the error"), type, true, namePlace);
        const bool isResult = !builder.isInvalid(result) && builder.typeOf(result).isValid() &&
                              module.types.kind(builder.typeOf(result)) == TypeKind::ErrorResult;
        if (caught && isResult && module.types.errorSet(builder.typeOf(result)) != type)
        {
            cursor.fail(typePlace, std::format("the errors here are `{}`",
                                               module.types.toString(
                                                   module.types.errorSet(builder.typeOf(result)))));
        }
    }
    const Node handler = cursor.isAtSign("{") ? readBlock() : readExpression();
    names.truncate(mark);
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid() : builder.catchError(result, handler, caught);
}

Node BodyParser::readBinary(int weakest)
{
    const std::size_t mark = names.size();
    Node left = readCast();
    while (!cursor.hasFailed())
    {
        const SourceLocation place = cursor.currentLocation();
        const std::string_view sign = cursor.spelling(cursor.peek());
        if (cursor.isAtWord("is") && weakest <= strength::Compare)
        {
            left = readIs(left);
            continue;
        }
        if (!cursor.isAt(TokenKind::Sign))
        {
            return left;
        }
        const auto operation = findSign<BinaryOperator>(OperatorSigns, sign);
        const auto comparison = findSign<Comparison>(ComparisonSigns, sign);
        const int found = operation      ? strength::of(*operation)
                          : comparison   ? strength::Compare
                          : sign == "&&" ? strength::And
                          : sign == "||" ? strength::Or
                                         : -1;
        if (found < weakest)
        {
            return left;
        }
        cursor.advance();
        // Only `&&` leads to code where both sides hold.
        if (found != strength::And)
        {
            names.truncate(mark);
        }
        const Node right = readBinary(found + 1);
        if (found != strength::And)
        {
            names.truncate(mark);
        }
        builder.setLocation(place);
        left = operation                ? builder.binary(*operation, left, right)
               : comparison             ? builder.compare(*comparison, left, right)
               : found == strength::And ? builder.logicalAnd(left, right)
                                        : builder.logicalOr(left, right);
        if (comparison && cursor.isAt(TokenKind::Sign) &&
            findSign<Comparison>(ComparisonSigns, cursor.spelling(cursor.peek())))
        {
            return errorHere("comparisons cannot be chained; use `&&` or parentheses");
        }
    }
    return builder.invalid();
}

bool BodyParser::readParts(Type variant, std::optional<std::uint64_t> position,
                           SmallVector<Local, 4>& parts)
{
    const SourceLocation place = cursor.currentLocation();
    SmallVector<Token, 4> words;
    const bool hasList = cursor.accept("(");
    while (hasList && !cursor.accept(")"))
    {
        words.push(cursor.peek());
        if (cursor.expectName("a name").empty() || (!cursor.isAtSign(")") && !cursor.expect(",")))
        {
            return false;
        }
    }
    if (!position)
    {
        return false;
    }
    const auto types = builder.partTypes(variant, *position);
    // Without a list, the values are not used.
    if (hasList && types.size() != words.size())
    {
        return cursor.fail(place, std::format("this case has {}, not {}",
                                              countOf(types.size(), "value"), words.size()));
    }
    for (std::size_t index = 0; index < types.size(); ++index)
    {
        if (hasList)
        {
            const auto local = declare(cursor.nameOf(words[index]), types[index], true,
                                       cursor.locationOf(words[index]));
            if (!local)
            {
                return false;
            }
            parts.push(*local);
        }
        else
        {
            parts.push(builder.addLocal({}, types[index], true));
        }
    }
    return true;
}

Node BodyParser::readIs(Node value)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    if (cursor.isAtSign("*"))
    {
        const Type type = readType();
        const SourceLocation namePlace = cursor.currentLocation();
        const auto local =
            declare(cursor.expectName("a name for the pointer"), type, true, namePlace);
        builder.setLocation(place);
        return local ? builder.isNotNull(value, *local) : builder.invalid();
    }
    const std::string_view name = cursor.expectName("a pointer type or the name of a case");
    if (cursor.hasFailed() || builder.isInvalid(value))
    {
        // The rest cannot be understood without the type.
        return errorHere(cursor.hasFailed() ? "" : "this has no known type");
    }
    const Type type = builder.typeOf(value);
    const bool isVariant = type.isValid() && module.types.kind(type) == TypeKind::Variant;
    builder.setLocation(place);
    if (!isVariant)
    {
        return errorHere("only variants have cases");
    }
    const Name handle = module.names.intern(name);
    SmallVector<Local, 4> parts;
    if (!readParts(type, builder.findCase(type, handle), parts))
    {
        return errorHere("this case is wrong");
    }
    builder.setLocation(place);
    return builder.isCase(value, handle, parts);
}

Node BodyParser::readCast()
{
    Node value = readUnary();
    while (cursor.isAtWord("as"))
    {
        const SourceLocation place = cursor.currentLocation();
        cursor.advance();
        const Type type = readType();
        builder.setLocation(place);
        value = type.isValid() ? builder.convert(Conversion::As, type, value) : builder.invalid();
    }
    return value;
}

Node BodyParser::readUnary()
{
    const Nesting nesting(*this);
    if (cursor.hasFailed())
    {
        return builder.invalid();
    }
    const SourceLocation place = cursor.currentLocation();
    const auto operand = [&]
    {
        const std::size_t mark = names.size();
        cursor.advance();
        const Node value = readUnary();
        names.truncate(mark);
        builder.setLocation(place);
        return value;
    };
    if (cursor.isAtSign("-"))
    {
        return builder.unary(UnaryOperator::Negate, operand());
    }
    if (cursor.isAtSign("~"))
    {
        return builder.unary(UnaryOperator::Invert, operand());
    }
    if (cursor.isAtSign("!"))
    {
        return builder.unary(UnaryOperator::Not, operand());
    }
    if (cursor.isAtSign("&"))
    {
        return builder.addressOf(operand());
    }
    if (cursor.isAtWord("try"))
    {
        return builder.tryValue(operand());
    }
    return readPostfix();
}

Node BodyParser::readPostfix()
{
    Node value = readPrimary();
    while (true)
    {
        if (cursor.isAtSign(".*"))
        {
            locate();
            cursor.advance();
            value = builder.dereference(value);
        }
        else if (cursor.isAtSign("."))
        {
            value = readMember(value);
        }
        else if (cursor.isAtSign("("))
        {
            value = readArguments(value);
        }
        else if (cursor.isAtSign("["))
        {
            value = readIndex(value);
        }
        else
        {
            return value;
        }
    }
}

Node BodyParser::readMember(Node base)
{
    cursor.advance();
    locate();
    if (cursor.isAt(TokenKind::Number))
    {
        const std::string_view digits = cursor.spelling(cursor.peek());
        std::uint64_t position = 0;
        const auto [end, code] =
            std::from_chars(digits.data(), digits.data() + digits.size(), position);
        if (code != std::errc() || end != digits.data() + digits.size())
        {
            return syntaxError("the number of a member");
        }
        cursor.advance();
        return builder.isInvalid(base) ? base : builder.member(base, position);
    }
    if (!cursor.isAt(TokenKind::Word))
    {
        return syntaxError("the name of a member");
    }
    // Fields can have any name, because nothing else can stand here.
    const Name name = module.names.intern(cursor.nameOf(cursor.peek()));
    cursor.advance();
    return builder.isInvalid(base) ? base : builder.member(base, name);
}

Node BodyParser::readArguments(Node function)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    SmallVector<Node, 8> arguments;
    while (!cursor.accept(")"))
    {
        arguments.push(readExpression());
        if (cursor.hasFailed() || (!cursor.isAtSign(")") && !cursor.expect(",")))
        {
            return builder.invalid();
        }
    }
    builder.setLocation(builder.isInvalid(function) ? place : builder.data(function).location);
    return builder.isInvalid(function) ? function : builder.call(function, arguments);
}

Node BodyParser::readIndex(Node base)
{
    const SourceLocation place = cursor.currentLocation();
    cursor.advance();
    const Node start = cursor.isAtSign("..") ? Node() : readExpression();
    if (!cursor.accept(".."))
    {
        cursor.expect("]");
        builder.setLocation(place);
        return cursor.hasFailed() ? builder.invalid() : builder.element(base, start);
    }
    const Node end = cursor.isAtSign("]") ? Node() : readExpression();
    cursor.expect("]");
    builder.setLocation(place);
    return cursor.hasFailed() ? builder.invalid() : builder.slice(base, start, end);
}

Node BodyParser::readNumber()
{
    const Token token = cursor.peek();
    locate();
    cursor.advance();
    std::string text(cursor.spelling(token));
    std::erase(text, '_');
    const bool isHex = text.starts_with("0x") || text.starts_with("0X");
    if (text.find_first_of(isHex ? ".pP" : ".eE") != std::string::npos)
    {
        const auto value = FloatValue::parse(text, FloatKind::F128);
        if (!value)
        {
            return errorHere(value.error().message);
        }
        return builder.floating(value->value, text);
    }
    unsigned base = 10;
    std::string_view digits = text;
    if (text.size() > 2 && text[0] == '0')
    {
        const char letter = static_cast<char>(text[1] | 0x20);
        base = letter == 'x' ? 16 : letter == 'b' ? 2 : letter == 'o' ? 8 : 10;
        digits.remove_prefix(base == 10 ? 0 : 2);
    }
    const auto value = WideInt::parse(digits, 1024, Signedness::Signed, base);
    if (!value)
    {
        cursor.fail(cursor.locationOf(token), value.error().message);
        return builder.invalid();
    }
    return builder.integer(*value);
}

Node BodyParser::readList()
{
    const SourceLocation place = cursor.currentLocation();
    cursor.expect("{");
    SmallVector<Node, 8> items;
    while (!cursor.accept("}"))
    {
        if (cursor.isAtSign(".") && cursor.isAtSign("=", 2))
        {
            cursor.advance();
            const SourceLocation namePlace = cursor.currentLocation();
            const Name name = module.names.intern(cursor.nameOf(cursor.peek()));
            cursor.advance();
            cursor.advance();
            const Node value = readExpression();
            builder.setLocation(namePlace);
            items.push(builder.named(name, value));
        }
        else
        {
            items.push(readExpression());
        }
        if (cursor.hasFailed() || (!cursor.isAtSign("}") && !cursor.expect(",")))
        {
            return builder.invalid();
        }
    }
    builder.setLocation(place);
    return builder.list(items);
}

Node BodyParser::readCaseName()
{
    cursor.expect(".");
    const SourceLocation place = cursor.currentLocation();
    if (!cursor.isAt(TokenKind::Word))
    {
        return syntaxError("a name");
    }
    const Name name = module.names.intern(cursor.nameOf(cursor.peek()));
    cursor.advance();
    SmallVector<Node, 8> arguments;
    if (cursor.accept("("))
    {
        while (!cursor.accept(")"))
        {
            arguments.push(readExpression());
            if (cursor.hasFailed() || (!cursor.isAtSign(")") && !cursor.expect(",")))
            {
                return builder.invalid();
            }
        }
    }
    builder.setLocation(place);
    return builder.caseName(name, arguments);
}

// Starts with a type: `Point{1, 2}` or `Color.red`.
Node BodyParser::readTyped()
{
    const SourceLocation place = cursor.currentLocation();
    const Type type = readType();
    if (!type.isValid())
    {
        return builder.invalid();
    }
    if (!cursor.isAtSign("{") && !cursor.isAtSign("."))
    {
        return syntaxError("`{` or `.` after a type");
    }
    const Node value = cursor.isAtSign("{") ? readList() : readCaseName();
    builder.setLocation(place);
    return builder.coerce(value, type);
}

bool BodyParser::readOperands(SmallVector<Node, 4>& operands, SmallVector<lil::Ordering, 2>& orders)
{
    while (!cursor.accept(")"))
    {
        const auto order =
            cursor.isAtSign(".") ? orderingFromName(cursor.nameOf(cursor.peek(1))) : std::nullopt;
        if (order)
        {
            cursor.advance();
            cursor.advance();
            orders.push(*order);
        }
        else
        {
            operands.push(readExpression());
        }
        if (cursor.hasFailed() || (!cursor.isAtSign(")") && !cursor.expect(",")))
        {
            return false;
        }
    }
    return true;
}

Node BodyParser::readAt()
{
    const SourceLocation place = cursor.currentLocation();
    const std::string_view name = cursor.spelling(cursor.peek());
    cursor.advance();
    if (!cursor.expect("("))
    {
        return builder.invalid();
    }
    if (const auto rule = findSign<RuleKind>(RuleNames, name))
    {
        const Node value = readExpression();
        cursor.expect(")");
        builder.setLocation(place);
        return cursor.hasFailed() ? builder.invalid() : builder.rule(*rule, value);
    }
    if (const auto* const found = std::ranges::find(NamedConversions, name, &NamedConversion::name);
        found != std::end(NamedConversions))
    {
        const Type type = readType();
        cursor.expect(",");
        const Node value = readExpression();
        cursor.expect(")");
        builder.setLocation(place);
        return cursor.hasFailed() ? builder.invalid()
                                  : builder.convert(found->conversion, type, value);
    }
    if (name == "@toAddress")
    {
        const Node value = readExpression();
        cursor.expect(")");
        builder.setLocation(place);
        return cursor.hasFailed() ? builder.invalid()
                                  : builder.convert(Conversion::ToAddress, {}, value);
    }
    if (name == "@sizeOf" || name == "@alignOf" || name == "@offsetOf")
    {
        const Type type = readType();
        if (!type.isValid())
        {
            return builder.invalid();
        }
        declarations.define(type);
        Name field = {};
        if (name == "@offsetOf")
        {
            cursor.expect(",");
            field = module.names.intern(cursor.nameOf(cursor.peek()));
            cursor.advance();
        }
        cursor.expect(")");
        builder.setLocation(place);
        const auto layout = module.typeLayouts.layout(type);
        if (!layout)
        {
            cursor.fail(place, layout.error().message);
        }
        if (cursor.hasFailed())
        {
            return builder.invalid();
        }
        if (name != "@offsetOf")
        {
            return builder.integer(
                static_cast<std::int64_t>(name == "@sizeOf" ? layout->size : layout->alignment));
        }
        const TypeKind kind = module.types.kind(type);
        if (kind == TypeKind::Struct || kind == TypeKind::Union)
        {
            const auto fields = module.types.fields(type);
            const auto found = std::ranges::find(fields, field, &Field::name);
            if (found != fields.end())
            {
                const auto position = static_cast<std::size_t>(found - fields.begin());
                const std::uint64_t bits = (*module.typeLayouts.partOffsets(type))[position];
                return bits % 8 == 0 ? builder.integer(static_cast<std::int64_t>(bits / 8))
                                     : builder.error("this field does not start at a full byte");
            }
        }
        return builder.error(
            std::format("`{}` has no field `{}`", module.types.toString(type), module.text(field)));
    }
    const auto kind = builtinFromName(name.substr(1));
    if (!kind)
    {
        cursor.fail(place, std::format("there is no `{}`", name));
        return builder.invalid();
    }
    SmallVector<Node, 4> operands;
    SmallVector<lil::Ordering, 2> orders;
    if (!readOperands(operands, orders))
    {
        return builder.invalid();
    }
    builder.setLocation(place);
    return builder.builtin(*kind, operands, orders);
}

Node BodyParser::readPrimary()
{
    const Token token = cursor.peek();
    const std::string_view word = cursor.spelling(token);
    locate();
    switch (token.kind)
    {
    case TokenKind::Number:
        return readNumber();
    case TokenKind::Character:
    {
        const std::string content = cursor.decode(token);
        if (content.size() != 1)
        {
            return errorHere("a character is one byte");
        }
        cursor.advance();
        return builder.integer(static_cast<unsigned char>(content[0]));
    }
    case TokenKind::Text:
    {
        const std::string content = cursor.decode(token);
        cursor.advance();
        return builder.text(content);
    }
    case TokenKind::At:
        return readAt();
    case TokenKind::Sign:
        if (word == "(")
        {
            cursor.advance();
            // Variables of an `is` in here stay visible.
            const Node value = readChoice();
            cursor.expect(")");
            return cursor.hasFailed() ? builder.invalid() : value;
        }
        if (word == "{")
        {
            return readList();
        }
        if (word == ".")
        {
            return readCaseName();
        }
        return isAtType() ? readTyped() : syntaxError("an expression");
    case TokenKind::Word:
        break;
    default:
        return syntaxError("an expression");
    }
    if (isAtType())
    {
        return readTyped();
    }
    if (word == "return" || word == "break" || word == "continue")
    {
        return readJump();
    }
    if (word == "match")
    {
        return readMatch(false);
    }
    if (isKeyword(word))
    {
        const bool isKnown =
            word == "true" || word == "false" || word == "null" || word == "uninit";
        if (!isKnown)
        {
            return syntaxError("an expression");
        }
        cursor.advance();
        return word == "null"     ? builder.null()
               : word == "uninit" ? builder.uninit()
                                  : builder.boolean(word == "true");
    }
    const std::string_view text = cursor.nameOf(token);
    cursor.advance();
    if (const Name name = module.names.find(text); name.isValid())
    {
        if (const Local local = findLocal(name); local.isValid())
        {
            return builder.local(local);
        }
    }
    const Symbol symbol = declarations.findSymbol(text);
    return symbol.isValid() ? builder.symbol(symbol)
                            : builder.error(std::format("there is no `{}` here", text));
}

Node BodyParser::readInitialValue(Type type)
{
    return builder.coerce(readExpression(), type);
}

} // namespace blitz::hil
