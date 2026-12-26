#pragma once

#include "base/mappedFile.hpp"
#include "blitz/link/link.hpp"
#include "link/state.hpp"

#include <deque>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

// Opens the files of a link and everything that they mention: the members of archives, and the
// files in linker scripts.
class InputCollector
{
public:
    explicit InputCollector(Link& state) : link(state), folders(state.options.libraryFolders) {}

    InputCollector(const InputCollector&) = delete;
    InputCollector& operator=(const InputCollector&) = delete;

    void add(const LinkInput& input);

private:
    using Bytes = std::span<const std::uint8_t>;

    // Opens a file and keeps it. Returns nothing if it does not exist.
    [[nodiscard]] std::optional<Bytes> open(const std::string& path);
    void addLibrary(const LinkInput& input);
    void addContent(const std::string& path, Bytes content, const LinkInput& options);
    void addArchive(const std::string& path, Bytes content, const LinkInput& options);
    void addMember(const std::string& name, Bytes content, const LinkInput& options);
    void reportBitcode(const std::string& name);
    void addShared(const std::string& path, Bytes content, const LinkInput& options);
    void addScript(const std::string& path, std::string_view text, const LinkInput& options);
    // A file that a linker script mentions.
    void addMentioned(const std::string& script, std::string_view name, const LinkInput& options);
    [[nodiscard]] std::string inSystemRoot(const std::string& path) const;

    Link& link;
    std::vector<std::string> folders;
    std::deque<MappedFile> files;
    std::set<std::string> sharedPaths; // Mentioning a library twice does not change anything.
    std::uint32_t nextNumber = 1;
    std::uint32_t depth = 0; // Of linker scripts that mention others.
};

} // namespace blitz::link
