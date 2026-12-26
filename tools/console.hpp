#pragma once

#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>

namespace blitz
{

void write(std::FILE* stream, std::string_view text);

// Reports an error and returns the exit code for it.
int fail(std::string_view message);

// Replaces a file. Reports errors and returns false after one.
bool writeFile(const std::string& path, std::span<const std::uint8_t> content, bool isProgram);

} // namespace blitz
