#pragma once

#include "blitz/codegen/compile.hpp"
#include "blitz/object/object.hpp"

#include <string_view>

namespace blitz
{

// LIL code for the functions that programs without a C library most often need. All of them are
// weak, so that a program can bring its own. It is for programs with one thread.
extern const std::string_view LinuxLibrary;

// Compiles a module together with the runtime functions for numbers that it needs.
[[nodiscard]] std::optional<object::Object> compileComplete(const lil::Module& module,
                                                            Diagnostics& diagnostics,
                                                            const codegen::CompileOptions& options);

} // namespace blitz
