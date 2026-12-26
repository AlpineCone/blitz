#pragma once

#include "blitz/object/object.hpp"

namespace blitz::x86
{

// Makes `_start` for a static Linux program: it prepares the thread-local variables of the
// first thread if there are any, calls `main` with the usual arguments and exits with the
// result.
[[nodiscard]] object::Object makeLinuxStartup(const Target& target, bool hasThreadLocals);

// Makes `__blitz_syscall`, which calls the kernel. Its parameters are the number of the call
// and up to six arguments, and it returns what the kernel returns.
[[nodiscard]] object::Object makeLinuxSystemCall(const Target& target);

} // namespace blitz::x86
