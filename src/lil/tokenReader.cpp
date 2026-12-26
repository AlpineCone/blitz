#include "lil/tokenReader.hpp"

#include <bit>
#include <charconv>
#include <concepts>
#include <format>
#include <utility>

namespace blitz::lil
{
namespace
{

int hexDigit(char character)
{
    if (character >= '0' && character <= '9')
    {
        return character - '0';
    }
    const char lower = static_cast<char>(character | 0x20);
    return lower >= 'a' && lower <= 'f' ? lower - 'a' + 10 : -1;
}

// Whether all of the text is one decimal number that fits.
bool parseDigits(std::string_view text, std::unsigned_integral auto& value)
{
    const char* start = text.data();
    const char* end = start + text.size();
    const auto [stop, error] = std::from_chars(start, end, value);
    return error == std::errc() && stop == end;
}

} // namespace

std::optional<Type> scalarTypeFromName(std::string_view name)
{
    if (name == "ptr")
    {
        return Type::pointer();
    }
    if (name.size() >= 2 && name.size() <= 6 && name[0] == 'i' && name[1] != '0')
    {
        std::uint32_t width = 0;
        return parseDigits(name.substr(1), width) && width <= MaxIntBits
                   ? std::optional(Type::integer(width))
                   : std::nullopt;
    }
    for (const FloatKind kind : {FloatKind::BF16, FloatKind::F16, FloatKind::F32, FloatKind::F64,
                                 FloatKind::F80, FloatKind::F128})
    {
        if (name == floatFormat(kind).name)
        {
            return Type::floatingPoint(kind);
        }
    }
    return std::nullopt;
}

bool TokenReader::accept(char punctuation)
{
    const bool found = isAt(punctuation);
    if (found)
    {
        advance();
    }
    return found;
}

bool TokenReader::acceptWord(std::string_view word)
{
    const bool found = isAtWord(word);
    if (found)
    {
        advance();
    }
    return found;
}

bool TokenReader::readPunctuation(char punctuation)
{
    return accept(punctuation) || failExpecting(std::format("`{}`", punctuation));
}

bool TokenReader::fail(const Token& token, std::string message)
{
    diagnostics.error(locationOf(token), std::move(message));
    return false;
}

bool TokenReader::failExpecting(std::string_view wanted)
{
    const Token& token = peek();
    return fail(token, token.kind == TokenKind::End
                           ? std::format("expected {}, but the file ends here", wanted)
                           : std::format("expected {}, got `{}`", wanted, spelling(token)));
}

std::optional<std::uint64_t> TokenReader::readCount()
{
    const std::string_view digits = spelling(peek());
    std::uint64_t value = 0;
    if (!isAt(TokenKind::Number) || !parseDigits(digits, value))
    {
        failExpecting("a decimal number");
        return std::nullopt;
    }
    advance();
    return value;
}

bool TokenReader::readCount(std::uint64_t& value, std::uint64_t largest)
{
    const Token& token = peek();
    const std::optional<std::uint64_t> number = readCount();
    value = number.value_or(0);
    return number &&
           (value <= largest || fail(token, std::format("the number must not exceed {}", largest)));
}

std::optional<std::string> TokenReader::decode(const Token& token, std::string_view quoted)
{
    const std::string_view content = quoted.substr(1, quoted.size() - 2);
    std::string result;
    for (std::size_t index = 0; index < content.size(); ++index)
    {
        if (content[index] != '\\')
        {
            result += content[index];
            continue;
        }
        const char escape = content[++index];
        const int high = hexDigit(escape);
        const int low = index + 1 < content.size() ? hexDigit(content[index + 1]) : -1;
        if (escape == '"' || escape == '\\')
        {
            result += escape;
        }
        else if (escape == 'n' || escape == 't' || escape == 'r')
        {
            result += escape == 'n' ? '\n' : escape == 't' ? '\t' : '\r';
        }
        else if (high >= 0 && low >= 0)
        {
            result += static_cast<char>(high * 16 + low);
            ++index;
        }
        else
        {
            fail(token, std::format("unknown escape `\\{}`; bytes are written as two hexadecimal "
                                    "digits, such as `\\00`",
                                    escape));
            return std::nullopt;
        }
    }
    return result;
}

std::optional<std::string> TokenReader::readText()
{
    if (!isAt(TokenKind::Text))
    {
        failExpecting("a string");
        return std::nullopt;
    }
    const Token& token = peek();
    advance();
    return decode(token, spelling(token));
}

std::optional<std::string> TokenReader::readSymbolName()
{
    if (!isAt(TokenKind::Global))
    {
        failExpecting("a name that starts with `@`");
        return std::nullopt;
    }
    const Token& token = peek();
    advance();
    const std::string_view name = spelling(token).substr(1);
    return name[0] == '"' ? decode(token, name) : std::string(name);
}

bool TokenReader::readAlignment(std::uint64_t& alignment)
{
    const Token& token = peek();
    return readCount(alignment, std::uint64_t{1} << 31) &&
           (std::has_single_bit(alignment) || fail(token, "an alignment must be a power of two"));
}

bool TokenReader::isAtType() const
{
    if (isAt('<'))
    {
        return peek(1).kind == TokenKind::Number && isAt('>', 2) &&
               peek(3).kind == TokenKind::Word && touchesPrevious(3);
    }
    return isAt(TokenKind::Word) && scalarTypeFromName(spelling(peek())).has_value();
}

bool TokenReader::readAddressSpace(Type& type)
{
    if (!type.isPointer() || !isAt('(') || peek().offset == 0 || text[peek().offset - 1] != 'r')
    {
        return true;
    }
    advance();
    std::uint64_t space = 0;
    if (!readCount(space, 0xffff) || !readPunctuation(')'))
    {
        return false;
    }
    type = Type::pointer(static_cast<std::uint16_t>(space));
    return true;
}

std::optional<Type> TokenReader::readType()
{
    std::uint32_t lanes = 0;
    bool isScalable = false;
    if (accept('<'))
    {
        std::string_view digits = spelling(peek());
        isScalable = digits.ends_with('n');
        digits.remove_suffix(isScalable ? 1 : 0);
        if (!isAt(TokenKind::Number) || !parseDigits(digits, lanes) || lanes == 0)
        {
            failExpecting("a number of lanes, such as `4` or `4n`");
            return std::nullopt;
        }
        advance();
        if (!readPunctuation('>'))
        {
            return std::nullopt;
        }
    }
    std::optional<Type> type =
        isAt(TokenKind::Word) ? scalarTypeFromName(spelling(peek())) : std::nullopt;
    if (!type)
    {
        failExpecting("a type");
        return std::nullopt;
    }
    advance();
    if (!readAddressSpace(*type))
    {
        return std::nullopt;
    }
    return lanes == 0 ? type : Type::vector(*type, lanes, isScalable);
}

std::optional<WideInt> TokenReader::readInt(Type type)
{
    const std::uint32_t width = type.intWidth();
    if (type.isBool() && (isAtWord("true") || isAtWord("false")))
    {
        const std::uint64_t value = isAtWord("true") ? 1 : 0;
        advance();
        return WideInt(width, value);
    }
    if (!isAt(TokenKind::Number))
    {
        failExpecting(std::format("a value of type `{}`", type.toString()));
        return std::nullopt;
    }
    const Token& token = peek();
    std::string digits(spelling(token));
    const std::size_t start = digits[0] == '-' ? 1 : 0;
    unsigned base = 10;
    if (digits.size() > start + 2 && digits[start] == '0')
    {
        const char letter = digits[start + 1];
        base = letter == 'x' ? 16 : letter == 'b' ? 2 : letter == 'o' ? 8 : 10;
        digits.erase(start, base == 10 ? 0 : 2);
    }
    Result<WideInt> value = WideInt::parse(digits, width, Signedness::Unsigned, base);
    if (!value)
    {
        value = WideInt::parse(digits, width, Signedness::Signed, base);
    }
    if (!value)
    {
        fail(token,
             std::format("`{}` is not a value of type `{}`", spelling(token), type.toString()));
        return std::nullopt;
    }
    advance();
    return *value;
}

std::optional<FloatValue> TokenReader::readFloat(Type type)
{
    const FloatKind kind = type.floatKind();
    if (acceptWord("bits"))
    {
        if (!readPunctuation('('))
        {
            return std::nullopt;
        }
        const Token& token = peek();
        const std::string_view digits = spelling(token);
        const std::uint32_t width = floatFormat(kind).bits;
        const Result<WideInt> value =
            digits.starts_with("0x")
                ? WideInt::parse(digits.substr(2), width, Signedness::Unsigned, 16)
                : failure("");
        if (!value)
        {
            fail(token,
                 std::format("expected at most {} hexadecimal digits, such as `0x1f`", width / 4));
            return std::nullopt;
        }
        advance();
        return readPunctuation(')') ? std::optional(FloatValue::fromBits(kind, *value))
                                    : std::nullopt;
    }
    const bool canBeFloat = isAt(TokenKind::Number) || isAtWord("inf") || isAtWord("nan");
    const Result<FloatResult> value =
        canBeFloat ? FloatValue::parse(spelling(peek()), kind) : failure("");
    if (!value)
    {
        failExpecting(std::format("a value of type `{}`", type.toString()));
        return std::nullopt;
    }
    advance();
    return value->value;
}

bool TokenReader::readParameter(Parameter& parameter)
{
    const std::optional<Type> type = readType();
    if (!type)
    {
        return false;
    }
    parameter.type = *type;
    while (true)
    {
        if (acceptWord("sext"))
        {
            parameter.extension = Extension::Sign;
        }
        else if (acceptWord("zext"))
        {
            parameter.extension = Extension::Zero;
        }
        else if (acceptWord("nonnull"))
        {
            parameter.nonNull = true;
        }
        else if (isAtWord("sret") || isAtWord("byval"))
        {
            parameter.pass = isAtWord("sret") ? PassKind::StructReturn : PassKind::ByValue;
            advance();
            std::uint64_t alignment = 0;
            if (!readPunctuation('(') || !readCount(parameter.size, ~std::uint64_t{0}) ||
                !readPunctuation(',') || !readAlignment(alignment) || !readPunctuation(')'))
            {
                return false;
            }
            parameter.alignment = static_cast<std::uint32_t>(alignment);
        }
        else
        {
            return true;
        }
    }
}

bool TokenReader::readSignatureEnd(Signature& signature)
{
    if (isAt(TokenKind::Arrow))
    {
        do
        {
            advance();
            const std::optional<Type> type = readType();
            if (!type)
            {
                return false;
            }
            signature.results.push(*type);
        }
        while (isAt(','));
    }
    while (true)
    {
        if (acceptWord("noreturn"))
        {
            signature.neverReturns = true;
        }
        else if (acceptWord("nounwind"))
        {
            signature.neverUnwinds = true;
        }
        else if (acceptWord("conv"))
        {
            if (!readPunctuation('('))
            {
                return false;
            }
            if (isAtWord("auto"))
            {
                signature.convention = CallingConvention::Auto;
            }
            else if (isAtWord("c"))
            {
                signature.convention = CallingConvention::C;
            }
            else if (isAtWord("sysv"))
            {
                signature.convention = CallingConvention::SysV;
            }
            else if (isAtWord("win64"))
            {
                signature.convention = CallingConvention::Win64;
            }
            else
            {
                return failExpecting("`auto`, `c`, `sysv` or `win64`");
            }
            advance();
            if (!readPunctuation(')'))
            {
                return false;
            }
        }
        else
        {
            return true;
        }
    }
}

std::optional<Signature> TokenReader::readSignature()
{
    Signature signature;
    if (!readPunctuation('('))
    {
        return std::nullopt;
    }
    while (!isAt(')'))
    {
        if (isAt(TokenKind::Ellipsis))
        {
            advance();
            signature.isVariadic = true;
            break;
        }
        if (!readParameter(signature.parameters.emplace()))
        {
            return std::nullopt;
        }
        if (!accept(','))
        {
            break;
        }
    }
    if (!readPunctuation(')') || !readSignatureEnd(signature))
    {
        return std::nullopt;
    }
    return signature;
}

} // namespace blitz::lil
