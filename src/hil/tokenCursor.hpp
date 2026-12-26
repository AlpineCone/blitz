#pragma once

#include "blitz/base/diagnostics.hpp"
#include "hil/lexer.hpp"
#include "types/names.hpp"

#include <cstddef>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace blitz::hil
{

// Walks through the tokens of a file. After the first error it stands at the end and reports
// nothing more, so readers only have to stop there.
class TokenCursor
{
public:
    TokenCursor(const SourceManager& sources, SourceFile sourceFile,
                std::span<const Token> tokenList, Diagnostics& sink)
        : diagnostics(sink), text(sources.text(sourceFile)), file(sourceFile), tokens(tokenList)
    {}

    [[nodiscard]] const Token& peek(std::size_t distance = 0) const
    {
        const std::size_t index = position + distance;
        return index < tokens.size() ? tokens[index] : tokens.back();
    }

    [[nodiscard]] std::string_view spelling(const Token& token) const
    {
        return text.substr(token.offset, token.length);
    }

    // The name that a word stands for.
    [[nodiscard]] std::string_view nameOf(const Token& token) const
    {
        const std::string_view word = spelling(token);
        return word.starts_with('`') ? word.substr(1, word.size() - 2) : word;
    }

    [[nodiscard]] SourceLocation locationOf(const Token& token) const
    {
        return {.file = file, .offset = token.offset, .length = token.length};
    }

    [[nodiscard]] SourceLocation currentLocation() const { return locationOf(peek()); }

    void advance()
    {
        if (position + 1 < tokens.size())
        {
            ++position;
        }
    }

    void moveTo(std::size_t index) { position = index; }

    [[nodiscard]] std::size_t currentPosition() const { return position; }

    [[nodiscard]] bool isAt(TokenKind kind, std::size_t distance = 0) const
    {
        return peek(distance).kind == kind;
    }

    [[nodiscard]] bool isAtSign(std::string_view sign, std::size_t distance = 0) const
    {
        return isAt(TokenKind::Sign, distance) && spelling(peek(distance)) == sign;
    }

    [[nodiscard]] bool isAtWord(std::string_view word, std::size_t distance = 0) const
    {
        return isAt(TokenKind::Word, distance) && spelling(peek(distance)) == word;
    }

    bool accept(std::string_view sign)
    {
        const bool found = isAtSign(sign);
        if (found)
        {
            advance();
        }
        return found;
    }

    bool acceptWord(std::string_view word)
    {
        const bool found = isAtWord(word);
        if (found)
        {
            advance();
        }
        return found;
    }

    // These report an error if something else comes next.

    bool expect(std::string_view sign);
    // Reads a name that is not a word of the language.
    std::string_view expectName(std::string_view wanted);

    // Always returns false.
    bool fail(SourceLocation location, std::string message);
    bool failExpecting(std::string_view wanted);

    // Stops without a message, because there was one already.
    void giveUp()
    {
        isFailed = true;
        position = tokens.size() - 1;
    }

    [[nodiscard]] bool hasFailed() const { return isFailed; }

    // The bytes that a text or character token stands for.
    std::string decode(const Token& token);

    Diagnostics& diagnostics;

private:
    std::string_view text;
    SourceFile file;
    std::span<const Token> tokens;
    std::size_t position = 0;
    bool isFailed = false;
};

} // namespace blitz::hil
