#include "hil/lexer.hpp"

#include <algorithm>
#include <array>

namespace blitz::hil
{
namespace
{

// Longer ones come first.
constexpr std::array<std::string_view, 22> LongSigns = {
    "<<=", ">>=", "...", "..", ".*", "=>", "==", "!=", "<=", ">=", "&&",
    "||",  "<<",  ">>",  "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
};

constexpr bool isDigit(char character)
{
    return character >= '0' && character <= '9';
}

constexpr bool isLetter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           character == '_';
}

constexpr bool isInner(char character)
{
    return isLetter(character) || isDigit(character);
}

class Lexer
{
public:
    explicit Lexer(std::string_view source) : text(source) {}

    Token next()
    {
        skipSpace();
        const std::size_t start = position;
        const TokenKind kind = scan();
        isAfterDot = kind == TokenKind::Sign && text.substr(start, position - start) == ".";
        return {.kind = kind,
                .offset = static_cast<std::uint32_t>(start),
                .length = static_cast<std::uint32_t>(position - start)};
    }

private:
    [[nodiscard]] char at(std::size_t distance) const
    {
        return position + distance < text.size() ? text[position + distance] : '\0';
    }

    void skipSpace()
    {
        while (position < text.size())
        {
            const char character = text[position];
            if (character == '/' && at(1) == '/')
            {
                position = std::min(text.find('\n', position), text.size());
            }
            else if (character == ' ' || character == '\t' || character == '\r' ||
                     character == '\n')
            {
                ++position;
            }
            else
            {
                return;
            }
        }
    }

    void skipName()
    {
        while (isInner(at(0)))
        {
            ++position;
        }
    }

    TokenKind scan()
    {
        if (position == text.size())
        {
            return TokenKind::End;
        }
        const char first = text[position];
        if (isLetter(first))
        {
            skipName();
            return TokenKind::Word;
        }
        if (isDigit(first))
        {
            scanNumber();
            return TokenKind::Number;
        }
        if (first == '@' && isLetter(at(1)))
        {
            ++position;
            skipName();
            return TokenKind::At;
        }
        if (first == '"' || first == '\'')
        {
            const TokenKind kind = first == '"' ? TokenKind::Text : TokenKind::Character;
            return scanQuoted(first) ? kind : TokenKind::Invalid;
        }
        if (first == '`')
        {
            return scanQuoted(first) ? TokenKind::Word : TokenKind::Invalid;
        }
        const std::string_view rest = text.substr(position);
        for (const std::string_view sign : LongSigns)
        {
            if (rest.starts_with(sign))
            {
                position += sign.size();
                return TokenKind::Sign;
            }
        }
        ++position;
        return std::string_view("(){}[]<>,;:.=+-*/%&|^!~?").contains(first) ? TokenKind::Sign
                                                                            : TokenKind::Invalid;
    }

    void scanNumber()
    {
        if (isAfterDot)
        {
            // In `pair.0.1`, the numbers choose members.
            skipName();
            return;
        }
        const bool isHex = text[position] == '0' && (at(1) == 'x' || at(1) == 'X');
        while (true)
        {
            skipName();
            // A sign continues the number only after an exponent letter.
            const char last = static_cast<char>(text[position - 1] | 0x20);
            const bool isExponent = isHex ? last == 'p' : last == 'e';
            const bool continuesWithSign =
                isExponent && (at(0) == '-' || at(0) == '+') && isDigit(at(1));
            const bool continuesWithDot =
                at(0) == '.' && (isDigit(at(1)) || (isHex && isInner(at(1))));
            if (!continuesWithSign && !continuesWithDot)
            {
                return;
            }
            ++position;
        }
    }

    bool scanQuoted(char quote)
    {
        ++position;
        while (position < text.size() && text[position] != '\n')
        {
            const char character = text[position++];
            if (character == quote)
            {
                return true;
            }
            if (character == '\\' && position < text.size() && text[position] != '\n')
            {
                ++position;
            }
        }
        return false;
    }

    std::string_view text;
    std::size_t position = 0;
    bool isAfterDot = false;
};

} // namespace

SmallVector<Token, 0> tokenize(std::string_view text)
{
    SmallVector<Token, 0> tokens;
    Lexer lexer(text);
    do
    {
        tokens.push(lexer.next());
    }
    while (tokens.back().kind != TokenKind::End);
    return tokens;
}

} // namespace blitz::hil
