#include "lil/lexer.hpp"

#include <cstddef>

namespace blitz::lil
{
namespace
{

constexpr bool isDigit(char character)
{
    return character >= '0' && character <= '9';
}

constexpr bool isLetter(char character)
{
    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
           character == '_' || character == '$';
}

constexpr bool isInner(char character)
{
    return isLetter(character) || isDigit(character) || character == '.';
}

class Lexer
{
public:
    explicit Lexer(std::string_view source) : text(source) {}

    Token next()
    {
        const bool startsLine = skipSpace();
        const std::size_t start = position;
        const TokenKind kind = scan();
        return {.kind = kind,
                .startsLine = startsLine,
                .offset = static_cast<std::uint32_t>(start),
                .length = static_cast<std::uint32_t>(position - start)};
    }

private:
    [[nodiscard]] char at(std::size_t distance) const
    {
        return position + distance < text.size() ? text[position + distance] : '\0';
    }

    // Returns whether the next token is the first one in its line.
    bool skipSpace()
    {
        bool startsLine = position == 0;
        while (position < text.size())
        {
            const char character = text[position];
            if (character == '/' && at(1) == '/')
            {
                while (position < text.size() && text[position] != '\n')
                {
                    ++position;
                }
            }
            else if (character == ' ' || character == '\t' || character == '\r' ||
                     character == '\n')
            {
                startsLine |= character == '\n';
                ++position;
            }
            else
            {
                break;
            }
        }
        return startsLine;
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
        if (isDigit(first) || (first == '-' && (isDigit(at(1)) || at(1) == 'i')))
        {
            return scanNumber();
        }
        if (first == '%' && isInner(at(1)))
        {
            ++position;
            skipName();
            return TokenKind::Local;
        }
        if (first == '@' && (isInner(at(1)) || at(1) == '"'))
        {
            ++position;
            if (at(0) == '"')
            {
                return scanText() ? TokenKind::Global : TokenKind::Invalid;
            }
            skipName();
            return TokenKind::Global;
        }
        if (first == '"')
        {
            return scanText() ? TokenKind::Text : TokenKind::Invalid;
        }
        if (first == '.')
        {
            return scanDot();
        }
        if (first == '-' && at(1) == '>')
        {
            position += 2;
            return TokenKind::Arrow;
        }
        ++position;
        return std::string_view("(){}<>[],:=*+-|").contains(first) ? TokenKind::Punctuation
                                                                   : TokenKind::Invalid;
    }

    TokenKind scanNumber()
    {
        const std::size_t digits = position + (text[position] == '-' ? 1 : 0);
        const bool isHex = digits + 1 < text.size() && text[digits] == '0' &&
                           (text[digits + 1] == 'x' || text[digits + 1] == 'X');
        ++position;
        while (true)
        {
            skipName();
            // A sign continues the number only after an exponent letter.
            const char last = static_cast<char>(text[position - 1] | 0x20);
            const bool isExponent = isHex ? last == 'p' : last == 'e';
            if (!isExponent || (at(0) != '-' && at(0) != '+') || !isDigit(at(1)))
            {
                return TokenKind::Number;
            }
            ++position;
        }
    }

    TokenKind scanDot()
    {
        if (at(1) == '.' && at(2) == '.')
        {
            position += 3;
            return TokenKind::Ellipsis;
        }
        const char second = at(1);
        ++position;
        if (isDigit(second))
        {
            while (isDigit(at(0)))
            {
                ++position;
            }
            return TokenKind::BlockNumber;
        }
        skipName();
        return isLetter(second) ? TokenKind::Word : TokenKind::Invalid;
    }

    bool scanText()
    {
        ++position;
        while (position < text.size() && text[position] != '\n')
        {
            const char character = text[position++];
            if (character == '"')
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

} // namespace blitz::lil
