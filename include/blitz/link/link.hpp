#pragma once

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/object/object.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

enum class OutputKind : std::uint8_t
{
    Executable,          // Runs at a fixed address.
    PositionIndependent, // An executable that can run at any address.
    SharedLibrary
};

enum class StripKind : std::uint8_t
{
    None,
    DebugInfo,
    Symbols, // Also the names of functions and variables.
    All      // Everything that running does not need, even the list of the sections.
};

// An object file, an archive, a shared library or a linker script that names some of these.
struct LinkInput
{
    std::string name;                           // The path. With content, only for messages.
    std::span<const std::uint8_t> content = {}; // Read from the path if it is empty.
    bool isLibrary = false;      // Look for `libNAME.so` and `libNAME.a` in the library folders.
    bool isStatic = false;       // Only accept archives when looking for a library.
    bool isWhole = false;        // Use every object of an archive, even if nothing needs it.
    bool isOnlyIfNeeded = false; // Mention a shared library only if something uses it.
    bool isOptional = false;     // Use an object only if something needs it, as in an archive.
};

struct LinkOptions
{
    OutputKind output = OutputKind::Executable;
    std::vector<std::string> libraryFolders = {};
    std::string systemRoot = {};  // Put before the folders that start with `=`.
    std::string entry = "_start"; // Where the program starts.
    std::string start = "_init";  // Runs when the file is loaded, if it exists.
    std::string finish = "_fini"; // Runs when the file is unloaded, if it exists.
    std::string interpreter = {}; // Loads the shared libraries. Empty for static programs.
    std::string libraryName = {}; // What programs that use this shared library look for.
    std::vector<std::string> searchPaths = {};   // Where the program looks for its libraries.
    std::vector<std::string> neededSymbols = {}; // Kept, and taken from archives.
    std::string versionScript = {}; // The content of a file that says what a library exports.
    StripKind strip = StripKind::None;
    bool dropsUnused = false;     // Leaves out sections that nothing refers to.
    bool exportsAll = false;      // An executable exports its symbols to libraries too.
    bool bindsLocally = false;    // A shared library uses its own definitions.
    bool allowsUndefined = false; // Shared libraries may always leave symbols undefined.
    bool requiresDefined = false; // Shared libraries may not leave symbols undefined.
    bool allowsRepeated = false;  // The first of several equal definitions wins.
    bool hasExecutableStack = false;
    bool hasBuildId = false;            // Adds a hash of the content that identifies the file.
    bool hasUnwindTable = true;         // Lets programs find the unwind data of a function fast.
    std::uint64_t imageBase = 0x400000; // For executables with a fixed address.
    std::uint64_t largestFile = std::uint64_t{1} << 36; // Making a larger one is an error.
    // Runs the work on several threads. The result does not depend on it.
    Executor* executor = nullptr;
    // Gets the paths of all files that the linker reads, also of those it finds in folders.
    std::vector<std::string>* readPaths = nullptr;
};

// Joins the inputs into one ELF file. Returns nothing after reporting an error, such as a
// symbol that nothing defines.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
link(std::span<const LinkInput> inputs, const LinkOptions& options, Diagnostics& diagnostics);

// The same, but writes a file. That is faster for large ones. Returns false after an error.
bool linkToFile(std::span<const LinkInput> inputs, const LinkOptions& options,
                const std::string& path, Diagnostics& diagnostics);

// The same for objects in memory.
[[nodiscard]] std::optional<std::vector<std::uint8_t>>
link(std::span<const object::Object> objects, const LinkOptions& options, Diagnostics& diagnostics);

// The symbols with these names are defined by the linker. Their values describe the initial
// content of thread-local variables, for the code that starts a program without a C library.
inline constexpr std::string_view ThreadImageSymbol = "__blitz_thread_image";
inline constexpr std::string_view ThreadImageSizeSymbol = "__blitz_thread_image_size";
inline constexpr std::string_view ThreadSizeSymbol = "__blitz_thread_size";
inline constexpr std::string_view ThreadAlignmentSymbol = "__blitz_thread_alignment";

} // namespace blitz::link
