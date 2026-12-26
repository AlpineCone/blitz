#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/lil/signature.hpp"
#include "lil/lexer.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace blitz::lil
{

// A lane type from its name. Pointers get address space zero.
[[nodiscard]] std::optional<Type> scalarTypeFromName(std::string_view name);

// Walks through tokens and reads the parts that all of LIL shares. Every function whose name
// starts with `read` reports an error and returns nothing or false when the text is wrong.
class TokenReader
{
public:
    TokenReader(const SourceManager& sources, SourceFile sourceFile,
                std::span<const Token> tokenList, Diagnostics& sink)
        : text(sources.text(sourceFile)), file(sourceFile), tokens(tokenList), diagnostics(sink)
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

    [[nodiscard]] SourceLocation locationOf(const Token& token) const
    {
        return {.file = file, .offset = token.offset, .length = token.length};
    }

    void advance()
    {
        if (position + 1 < tokens.size())
        {
            ++position;
        }
    }

    [[nodiscard]] bool isAt(TokenKind kind) const { return peek().kind == kind; }

    [[nodiscard]] bool isAt(char punctuation, std::size_t distance = 0) const
    {
        const Token& token = peek(distance);
        return token.kind == TokenKind::Punctuation && text[token.offset] == punctuation;
    }

    [[nodiscard]] bool isAtWord(std::string_view word) const
    {
        return isAt(TokenKind::Word) && spelling(peek()) == word;
    }

    // Whether the token follows the one before it without a space.
    [[nodiscard]] bool touchesPrevious(std::size_t distance) const
    {
        const Token& before = peek(distance - 1);
        return before.offset + before.length == peek(distance).offset;
    }

    bool accept(char punctuation);
    bool acceptWord(std::string_view word);
    bool readPunctuation(char punctuation);

    // Always returns false, so that callers can write `return fail(...)`.
    bool fail(const Token& token, std::string message);
    // Reports that the current token is not what the text needs here.
    bool failExpecting(std::string_view wanted);

    std::optional<std::uint64_t> readCount();
    bool readCount(std::uint64_t& value, std::uint64_t largest);
    std::optional<std::string> readText(); // The content of a string.
    std::optional<std::string> readSymbolName();
    // `align` was read already. Accepts powers of two.
    bool readAlignment(std::uint64_t& alignment);

    [[nodiscard]] bool isAtType() const;
    std::optional<Type> readType();
    // Reads the address space that may follow `ptr`.
    bool readAddressSpace(Type& type);

    // Read the value of a constant.
    std::optional<WideInt> readInt(Type type);
    std::optional<FloatValue> readFloat(Type type);

    // Reads a type and the attributes after it.
    bool readParameter(Parameter& parameter);
    // Reads the results and the attributes that belong to a signature.
    bool readSignatureEnd(Signature& signature);
    // Reads everything after `fn`.
    std::optional<Signature> readSignature();

    std::string_view text;
    SourceFile file;
    std::span<const Token> tokens;
    std::size_t position = 0;

private:
    std::optional<std::string> decode(const Token& token, std::string_view quoted);

    Diagnostics& diagnostics;
};

} // namespace blitz::lil
