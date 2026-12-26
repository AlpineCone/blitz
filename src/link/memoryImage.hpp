#pragma once

#include "base/executableMemory.hpp"
#include "blitz/base/diagnostics.hpp"
#include "blitz/base/functionRef.hpp"
#include "blitz/object/object.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace blitz::link
{

// The code and data of one object, ready to run in this process.
struct MemoryImage
{
    std::unique_ptr<ExecutableMemory> memory;
    // What others may use, with addresses.
    std::vector<std::pair<std::string, std::uint64_t>> symbols;
};

// Gives the address of a symbol that the object does not define.
using FindSymbol = FunctionRef<std::optional<std::uint64_t>(std::string_view)>;

// Returns nothing after reporting an error, such as a symbol that nothing defines.
[[nodiscard]] std::optional<MemoryImage>
loadIntoMemory(const object::Object& object, FindSymbol findSymbol, Diagnostics& diagnostics);

} // namespace blitz::link
