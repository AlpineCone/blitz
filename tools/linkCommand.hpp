#pragma once

#include <span>
#include <string_view>

namespace blitz
{

// Whether a program with this name should behave like `ld`. Compilers look for such names.
bool isLinkerName(std::string_view path);

// Links files with the command line options of `ld`. Returns the exit code.
int runLinker(std::span<char* const> words);

} // namespace blitz
