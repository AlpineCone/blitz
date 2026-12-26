#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/hil/module.hpp"
#include "blitz/target/target.hpp"

#include <memory>
#include <string>

namespace blitz::hil
{

// Writes the text form that docs/hil.md defines. Conversions that happen on their own are left
// out where the text means the same without them.
[[nodiscard]] std::string print(const Module& module);

// Reads a module. Returns null after reporting at least one error. All types are checked, but
// only `verify` finds variables without a value and functions that forget to return.
[[nodiscard]] std::unique_ptr<Module> parse(const SourceManager& sources, SourceFile file,
                                            const Target& target, Diagnostics& diagnostics);

} // namespace blitz::hil
