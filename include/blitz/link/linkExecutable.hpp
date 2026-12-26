#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/object/object.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace blitz::link
{

struct LinkOptions
{
    std::string entry = "_start"; // Where the program starts.
    bool strip = false;           // Leaves out everything that running does not need.
};

// The symbols with these names are defined by the linker. Their values describe the initial
// content of thread-local variables, for the code that starts the program and new threads.
inline constexpr std::string_view ThreadImageSymbol = "__blitz_thread_image";
inline constexpr std::string_view ThreadImageSizeSymbol = "__blitz_thread_image_size";
inline constexpr std::string_view ThreadSizeSymbol = "__blitz_thread_size";
inline constexpr std::string_view ThreadAlignmentSymbol = "__blitz_thread_alignment";

// Joins objects into a static ELF executable at a fixed address. Returns nothing after
// reporting an error, such as a symbol that no object defines.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
linkExecutable(std::span<const object::Object> objects, Diagnostics& diagnostics,
               const LinkOptions& options = {});

} // namespace blitz::link
