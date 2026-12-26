#include "hil/bodyParser.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <format>
#include <utility>

namespace blitz::hil
{

bool BodyParser::isAtType(std::size_t distance) const
{
    const Token& token = cursor.peek(distance);
    const std::string_view word = cursor.spelling(token);
    if (token.kind == TokenKind::Sign)
    {
        return word == "*" || word == "?" || word == "[" || word == "<";
    }
    if (token.kind != TokenKind::Word)
    {
        return false;
    }
    constexpr std::array<std::string_view, 14> TypeWords = {
        "bf16", "bool",  "f128",  "f16", "f32",   "f64",  "f80",
        "fn",   "isize", "never", "raw", "usize", "void", ""};
    if (std::ranges::find(TypeWords, word) != TypeWords.end())
    {
        return true;
    }
    return word[0] == '`' || !isKeyword(word)
               ? declarations.findType(cursor.nameOf(token)).isValid()
               : (word[0] == 'i' || word[0] == 'u') && word.size() > 1 && word[1] >= '0' &&
                     word[1] <= '9';
}

bool BodyParser::isAtDeclaration(std::size_t distance) const
{
    if (cursor.isAtSign("(", distance))
    {
        return isAtDeclaration(distance + 1);
    }
    return isAtType(distance) && !cursor.isAtSign(".", distance + 1) &&
           !cursor.isAtSign("{", distance + 1);
}

std::uint64_t BodyParser::readCount()
{
    const SourceLocation place = cursor.currentLocation();
    const Node value =
        builder.coerce(readExpression(), module.types.pointerInt(Signedness::Unsigned));
    if (builder.isInvalid(value))
    {
        cursor.fail(place, "this needs a constant number");
        return 0;
    }
    const auto count = builder.constantUnsigned(value);
    if (!count)
    {
        cursor.fail(place, "this needs a constant number");
    }
    return count.value_or(0);
}

std::uint32_t BodyParser::readAlignment()
{
    cursor.expect("(");
    const SourceLocation place = cursor.currentLocation();
    const std::uint64_t value = readCount();
    cursor.expect(")");
    if (!cursor.hasFailed() && (!std::has_single_bit(value) || value > (1U << 30)))
    {
        cursor.fail(place, "an alignment is a power of two");
    }
    return cursor.hasFailed() ? 0 : static_cast<std::uint32_t>(value);
}

std::optional<WideInt> BodyParser::readConstant(Type type)
{
    const SourceLocation place = cursor.currentLocation();
    const Node value = builder.coerce(readExpression(), type);
    if (builder.isInvalid(value))
    {
        return std::nullopt;
    }
    const auto constant = builder.constantInteger(value);
    if (!constant)
    {
        cursor.fail(place, "this needs a constant number");
    }
    return constant;
}

Type BodyParser::readType()
{
    const Nesting nesting(*this);
    if (cursor.hasFailed())
    {
        return {};
    }
    const Type type = readBaseType();
    if (!type.isValid() || !cursor.isAtSign("!"))
    {
        return type;
    }
    if (module.types.kind(type) != TypeKind::ErrorSet)
    {
        cursor.fail(cursor.currentLocation(),
                    std::format("`{}` is not a set of errors", module.types.toString(type)));
        return {};
    }
    cursor.advance();
    const Type value = readType();
    if (!value.isValid())
    {
        return {};
    }
    return module.types.errorResult(type, value);
}

Type BodyParser::readBaseType()
{
    TypeTable& types = module.types;
    const Token token = cursor.peek();
    const std::string_view word = cursor.spelling(token);
    if (cursor.accept("*") || cursor.accept("?"))
    {
        PointerOptions options;
        if (word == "?")
        {
            options.isNullable = true;
            cursor.expect("*");
        }
        if (cursor.acceptWord("align"))
        {
            options.alignment = readAlignment();
        }
        options.isConst = cursor.acceptWord("const");
        const Type target = readType();
        return target.isValid() ? types.pointer(target, options) : Type();
    }
    if (cursor.accept("["))
    {
        if (cursor.accept("]"))
        {
            const bool isConst = cursor.acceptWord("const");
            const Type element = readType();
            return element.isValid() ? types.slice(element, isConst) : Type();
        }
        const std::uint64_t count = readCount();
        cursor.expect("]");
        const Type element = readType();
        return element.isValid() ? types.array(count, element) : Type();
    }
    if (cursor.accept("<"))
    {
        // A comparison cannot follow, because `>` ends the number.
        const SourceLocation place = cursor.currentLocation();
        const auto count =
            cursor.isAt(TokenKind::Number) ? builder.constantUnsigned(readNumber()) : std::nullopt;
        if (!count || *count == 0)
        {
            cursor.fail(place, "expected the number of elements");
            return {};
        }
        cursor.expect(">");
        const SourceLocation elementPlace = cursor.currentLocation();
        const Type element = readType();
        if (!element.isValid())
        {
            return {};
        }
        if (!types.isInteger(element) && types.kind(element) != TypeKind::Float &&
            types.kind(element) != TypeKind::Bool)
        {
            cursor.fail(elementPlace, "vectors consist of integers, floats or `bool`");
            return {};
        }
        return types.vector(*count, element);
    }
    if (cursor.accept("("))
    {
        SmallVector<Type, 4> members;
        while (!cursor.accept(")"))
        {
            members.push(readType());
            if (!members.back().isValid() || (!cursor.isAtSign(")") && !cursor.expect(",")))
            {
                return {};
            }
        }
        return types.tuple(members);
    }
    if (token.kind != TokenKind::Word)
    {
        cursor.failExpecting("a type");
        return {};
    }
    cursor.advance();
    constexpr std::pair<std::string_view, FloatKind> Floats[] = {
        {"bf16", FloatKind::BF16}, {"f16", FloatKind::F16}, {"f32", FloatKind::F32},
        {"f64", FloatKind::F64},   {"f80", FloatKind::F80}, {"f128", FloatKind::F128},
    };
    for (const auto& [name, kind] : Floats)
    {
        if (word == name)
        {
            return types.floatType(kind);
        }
    }
    if (word == "bool")
    {
        return types.boolType();
    }
    if (word == "void")
    {
        return types.voidType();
    }
    if (word == "never")
    {
        return types.neverType();
    }
    if (word == "usize" || word == "isize")
    {
        return types.pointerInt(word == "usize" ? Signedness::Unsigned : Signedness::Signed);
    }
    if (word == "raw")
    {
        cursor.expect("[");
        const std::uint64_t size = readCount();
        cursor.expect("]");
        return cursor.hasFailed() ? Type() : types.rawBytes(size);
    }
    if (word == "fn")
    {
        cursor.expect("(");
        SmallVector<Type, 8> parameters;
        bool isVariadic = false;
        while (!cursor.accept(")"))
        {
            isVariadic = cursor.accept("...");
            if (!isVariadic)
            {
                parameters.push(readType());
            }
            if (cursor.hasFailed() ||
                (!cursor.isAtSign(")") && (isVariadic || !cursor.expect(","))))
            {
                cursor.failExpecting("`)`");
                return {};
            }
        }
        const Type result = readType();
        return result.isValid()
                   ? types.function(result, parameters, CallingConvention::Blitz, isVariadic)
                   : Type();
    }
    if (isKeyword(word) && word.size() > 1 && word[1] >= '0' && word[1] <= '9')
    {
        std::uint32_t bits = 0;
        const auto [end, code] = std::from_chars(word.data() + 1, word.data() + word.size(), bits);
        if (code != std::errc() || bits == 0 || bits > MaxIntBits || word[1] == '0')
        {
            cursor.fail(cursor.locationOf(token),
                        std::format("integers have 1 to {} bits", MaxIntBits));
            return {};
        }
        return types.intType(bits, word[0] == 'i' ? Signedness::Signed : Signedness::Unsigned);
    }
    const Type named = isKeyword(word) ? Type() : declarations.findType(cursor.nameOf(token));
    if (!named.isValid())
    {
        cursor.fail(cursor.locationOf(token), std::format("there is no type `{}`", word));
    }
    return named;
}

} // namespace blitz::hil
