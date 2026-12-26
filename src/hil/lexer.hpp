#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/smallVector.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace blitz::hil
{

enum class TokenKind : std::uint8_t
{
    End,
    Word,      // `add`, or any name in backquotes
    At,        // `@checked`, including the sign
    Number,    // `42`, `0x1.8p3`
    Character, // `'a'`, including the quotes
    Text,      // `"..."`, including the quotes
    Sign,      // `+`, `<<=`, `..`
    Invalid
};

struct Token
{
    TokenKind kind = TokenKind::End;
    std::uint32_t offset = 0;
    std::uint32_t length = 0;
};

// Splits a whole file. The last token has the kind End.
[[nodiscard]] SmallVector<Token, 0> tokenize(std::string_view text);

} // namespace blitz::hil
