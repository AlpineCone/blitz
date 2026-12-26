#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/lil/module.hpp"

#include <memory>
#include <optional>
#include <string>

namespace blitz::lil
{

// Writes the text form that docs/lil.md defines. Reading it back gives an equal module, and
// writing that one gives the same text.
[[nodiscard]] std::string print(const Module& module);
[[nodiscard]] std::string print(const Function& function);
// One instruction, for messages.
[[nodiscard]] std::string print(const Function& function, Instruction instruction);
[[nodiscard]] std::string blockName(const Function& function, Block block);

// Reads a module. Returns null after reporting at least one error. The module is well formed,
// but only `verify` tells whether it is valid. Without a `target` line, the text needs
// `defaultTarget`.
[[nodiscard]] std::unique_ptr<Module> parse(const SourceManager& sources, SourceFile file,
                                            Diagnostics& diagnostics,
                                            std::optional<Target> defaultTarget = std::nullopt);

} // namespace blitz::lil
