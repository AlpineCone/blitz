#pragma once

#include <string_view>

namespace blitz
{

// LIL code for the functions that programs without a C library most often need. All of them are
// weak, so that a program can bring its own. It is for programs with one thread.
extern const std::string_view LinuxLibrary;

} // namespace blitz
