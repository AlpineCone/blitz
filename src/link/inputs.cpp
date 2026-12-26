#include "link/inputs.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <format>
#include <utility>

namespace blitz::link
{
namespace
{

constexpr std::string_view ArchiveStart = "!<arch>\n";
constexpr std::string_view ThinArchiveStart = "!<thin>\n";

[[nodiscard]] std::string_view asText(std::span<const std::uint8_t> bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

[[nodiscard]] bool isElf(std::span<const std::uint8_t> content)
{
    return content.size() >= sizeof(elf::FileHeader) &&
           std::ranges::equal(content.first(elf::Identification.size()), elf::Identification);
}

// Compilers put their own representation into object files for optimizing the whole program.
[[nodiscard]] bool isBitcode(std::string_view text)
{
    return text.starts_with("BC\xc0\xde") || text.starts_with("\xde\xc0\x17\x0b");
}

[[nodiscard]] elf::FileType fileTypeOf(std::span<const std::uint8_t> content)
{
    return reinterpret_cast<const elf::FileHeader*>(content.data())->type;
}

// The header of an archive member. Everything is text, filled up with spaces.
struct MemberHeader
{
    std::array<char, 16> name;
    std::array<char, 32> details;
    std::array<char, 10> size;
    std::array<char, 2> end;
};

static_assert(sizeof(MemberHeader) == 60);

[[nodiscard]] std::optional<std::uint64_t> numberIn(std::string_view text)
{
    std::uint64_t number = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    return error == std::errc() ? std::optional(number) : std::nullopt;
}

[[nodiscard]] std::string_view trimmed(std::string_view text)
{
    const std::size_t last = text.find_last_not_of(' ');
    return last == std::string_view::npos ? std::string_view() : text.substr(0, last + 1);
}

struct Member
{
    std::string name;
    std::span<const std::uint8_t> content; // Empty in archives that only list their members.
};

// Returns nothing if the archive is damaged.
[[nodiscard]] std::optional<std::vector<Member>> readArchive(std::span<const std::uint8_t> bytes)
{
    const bool isThin = asText(bytes).starts_with(ThinArchiveStart);
    std::vector<Member> members;
    std::string_view longNames;
    std::uint64_t offset = ArchiveStart.size();
    while (offset + sizeof(MemberHeader) <= bytes.size())
    {
        const auto& header = *reinterpret_cast<const MemberHeader*>(bytes.data() + offset);
        offset += sizeof(MemberHeader);
        const std::optional<std::uint64_t> size =
            numberIn(std::string_view(header.size.data(), header.size.size()));
        std::string_view name = trimmed({header.name.data(), header.name.size()});
        const bool isTable = name == "/" || name == "//" || name == "/SYM64/";
        if (!size || (!(isThin && !isTable) && *size > bytes.size() - offset))
        {
            return std::nullopt;
        }
        std::span<const std::uint8_t> content;
        if (!isThin || isTable)
        {
            content = bytes.subspan(offset, *size);
            offset += *size + *size % 2;
        }
        if (name == "//")
        {
            longNames = asText(content);
        }
        if (isTable || name.starts_with("__.SYMDEF"))
        {
            continue;
        }
        if (name.starts_with('/'))
        {
            const std::optional<std::uint64_t> place = numberIn(name.substr(1));
            if (!place || *place >= longNames.size())
            {
                return std::nullopt;
            }
            name = longNames.substr(*place);
            name = name.substr(0, name.find('\n'));
        }
        else if (name.starts_with("#1/"))
        {
            const std::optional<std::uint64_t> length = numberIn(name.substr(3));
            if (!length || *length > content.size())
            {
                return std::nullopt;
            }
            name = asText(content).substr(0, *length);
            name = name.substr(0, name.find('\0'));
            content = content.subspan(*length);
        }
        name = name.ends_with('/') ? name.substr(0, name.size() - 1) : name;
        members.push_back({std::string(name), content});
    }
    return members;
}

// Splits the few parts of linker scripts that libraries use.
class ScriptReader
{
public:
    explicit ScriptReader(std::string_view script) : text(script) {}

    // Returns an empty word at the end.
    std::string_view next()
    {
        skipSpace();
        if (text.empty())
        {
            return {};
        }
        if (text.front() == '"')
        {
            const std::size_t end = std::min(text.find('"', 1), text.size() - 1);
            return take(end + 1).substr(1, end - 1);
        }
        constexpr std::string_view marks = "(),;";
        if (marks.contains(text.front()))
        {
            return take(1);
        }
        return take(std::min(text.find_first_of("(),;\"\t\r\n "), text.size()));
    }

private:
    std::string_view take(std::size_t length)
    {
        const std::string_view word = text.substr(0, length);
        text.remove_prefix(length);
        return word;
    }

    void skipSpace()
    {
        for (;;)
        {
            text.remove_prefix(std::min(text.find_first_not_of("\t\r\n "), text.size()));
            if (!text.starts_with("/*"))
            {
                return;
            }
            const std::size_t end = text.find("*/", 2);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 2);
        }
    }

    std::string_view text;
};

} // namespace

std::optional<InputCollector::Bytes> InputCollector::open(const std::string& path)
{
    std::optional<MappedFile> file = MappedFile::open(path);
    if (!file)
    {
        return std::nullopt;
    }
    if (link.options.readPaths != nullptr)
    {
        link.options.readPaths->push_back(path);
    }
    files.push_back(std::move(*file));
    return files.back().bytes();
}

void InputCollector::add(const LinkInput& input)
{
    if (!input.content.empty())
    {
        addContent(input.name, input.content, input);
        return;
    }
    if (input.isLibrary)
    {
        addLibrary(input);
        return;
    }
    if (const std::optional<Bytes> content = open(input.name))
    {
        addContent(input.name, *content, input);
        return;
    }
    link.problems.add(nextNumber++, 0, std::format("cannot read {}", input.name));
}

std::string InputCollector::inSystemRoot(const std::string& path) const
{
    return path.starts_with('=')          ? link.options.systemRoot + path.substr(1)
           : path.starts_with("$SYSROOT") ? link.options.systemRoot + path.substr(8)
                                          : path;
}

void InputCollector::addLibrary(const LinkInput& input)
{
    std::vector<std::string> names;
    if (input.name.starts_with(':'))
    {
        names.push_back(input.name.substr(1));
    }
    else
    {
        if (!input.isStatic)
        {
            names.push_back("lib" + input.name + ".so");
        }
        names.push_back("lib" + input.name + ".a");
    }
    for (const std::string& folder : folders)
    {
        for (const std::string& name : names)
        {
            const std::string path = inSystemRoot(folder) + "/" + name;
            const std::optional<Bytes> content = open(path);
            // Folders may contain the libraries of another machine.
            const bool isOther =
                content && isElf(*content) &&
                reinterpret_cast<const elf::FileHeader*>(content->data())->machine !=
                    link.machine.number;
            if (content && !isOther)
            {
                addContent(path, *content, input);
                return;
            }
        }
    }
    link.problems.add(nextNumber++, 0, std::format("cannot find the library `{}`", input.name));
}

void InputCollector::addContent(const std::string& path, Bytes content, const LinkInput& options)
{
    const std::string_view text = asText(content);
    if (text.starts_with(ArchiveStart) || text.starts_with(ThinArchiveStart))
    {
        addArchive(path, content, options);
    }
    else if (isElf(content) && fileTypeOf(content) == elf::FileType::Shared)
    {
        addShared(path, content, options);
    }
    else if (isElf(content) && fileTypeOf(content) == elf::FileType::Relocatable)
    {
        link.objects.push_back(
            std::make_unique<ObjectFile>(path, content, nextNumber++, options.isOptional));
    }
    else if (isBitcode(text))
    {
        reportBitcode(path);
    }
    else if (!text.contains('\0') && !text.empty())
    {
        addScript(path, text, options);
    }
    else
    {
        link.problems.add(nextNumber++, 0,
                          std::format("{} is not an object file, archive or library", path));
    }
}

void InputCollector::addShared(const std::string& path, Bytes content, const LinkInput& options)
{
    if (!link.hasLoader())
    {
        link.problems.add(nextNumber++, 0,
                          std::format("a static program cannot use the shared library {}", path));
        return;
    }
    if (!sharedPaths.insert(path).second)
    {
        return;
    }
    auto file = std::make_unique<SharedFile>(path, content, nextNumber++, options.isOnlyIfNeeded);
    // The name to load it by, if the library does not tell its own.
    file->libraryName = options.isLibrary ? std::filesystem::path(path).filename().string() : path;
    link.libraries.push_back(std::move(file));
}

void InputCollector::addArchive(const std::string& path, Bytes content, const LinkInput& options)
{
    const std::optional<std::vector<Member>> members = readArchive(content);
    if (!members)
    {
        link.problems.add(nextNumber++, 0, std::format("the archive {} is damaged", path));
        return;
    }
    const bool isThin = asText(content).starts_with(ThinArchiveStart);
    for (const Member& member : *members)
    {
        if (!isThin)
        {
            addMember(std::format("{}({})", path, member.name), member.content, options);
            continue;
        }
        const std::filesystem::path file = std::filesystem::path(path).parent_path() / member.name;
        const std::optional<Bytes> bytes = open(file.string());
        if (!bytes)
        {
            link.problems.add(nextNumber++, 0,
                              std::format("cannot read {}, which {} lists", file.string(), path));
            continue;
        }
        addMember(file.string(), *bytes, options);
    }
}

void InputCollector::addMember(const std::string& name, Bytes content, const LinkInput& options)
{
    // Archives may contain other things too, such as descriptions for tools.
    if (isElf(content) && fileTypeOf(content) == elf::FileType::Relocatable)
    {
        link.objects.push_back(
            std::make_unique<ObjectFile>(name, content, nextNumber++, !options.isWhole));
    }
    else if (isBitcode(asText(content)))
    {
        reportBitcode(name);
    }
}

void InputCollector::reportBitcode(const std::string& name)
{
    link.problems.add(nextNumber++, 0,
                      std::format("{} was compiled with -flto, which is not supported yet", name));
}

void InputCollector::addMentioned(const std::string& script, std::string_view name,
                                  const LinkInput& options)
{
    LinkInput input = options;
    input.content = {};
    input.isLibrary = name.starts_with("-l");
    input.name = name.substr(input.isLibrary ? 2 : 0);
    if (input.isLibrary)
    {
        addLibrary(input);
        return;
    }
    std::vector<std::string> places;
    const std::string& root = link.options.systemRoot;
    if (input.name.starts_with('/') && !root.empty() && script.starts_with(root))
    {
        places.push_back(root + input.name);
    }
    places.push_back(inSystemRoot(input.name));
    if (!input.name.starts_with('/'))
    {
        places.push_back((std::filesystem::path(script).parent_path() / input.name).string());
        for (const std::string& folder : folders)
        {
            places.push_back(inSystemRoot(folder) + "/" + input.name);
        }
    }
    for (const std::string& place : places)
    {
        if (const std::optional<Bytes> content = open(place))
        {
            input.name = place;
            addContent(place, *content, input);
            return;
        }
    }
    link.problems.add(nextNumber++, 0,
                      std::format("cannot read {}, which {} mentions", input.name, script));
}

void InputCollector::addScript(const std::string& path, std::string_view text,
                               const LinkInput& options)
{
    constexpr std::uint32_t deepest = 16;
    const auto fail = [&](std::string_view word)
    {
        link.problems.add(nextNumber++, 0,
                          std::format("{} is not an object file, archive, library or simple linker "
                                      "script (at `{}`)",
                                      path, word));
    };
    if (++depth > deepest)
    {
        link.problems.add(nextNumber++, 0,
                          std::format("the linker script {} mentions itself", path));
        --depth;
        return;
    }
    ScriptReader reader(text);
    for (std::string_view command = reader.next(); !command.empty(); command = reader.next())
    {
        if (command == ";")
        {
            continue;
        }
        const bool isList = command == "INPUT" || command == "GROUP";
        const bool isIgnored =
            command == "OUTPUT_FORMAT" || command == "OUTPUT_ARCH" || command == "TARGET";
        if ((!isList && !isIgnored && command != "SEARCH_DIR") || reader.next() != "(")
        {
            fail(command.substr(0, 40));
            break;
        }
        LinkInput current = options;
        std::uint32_t open = 1;
        while (open != 0)
        {
            const std::string_view word = reader.next();
            if (word.empty())
            {
                fail("the end");
                break;
            }
            if (word == "AS_NEEDED")
            {
                current.isOnlyIfNeeded = true;
            }
            else if (word == "(")
            {
                ++open;
            }
            else if (word == ")")
            {
                --open;
                current.isOnlyIfNeeded = options.isOnlyIfNeeded;
            }
            else if (command == "SEARCH_DIR")
            {
                folders.emplace_back(word);
            }
            else if (isList && word != ",")
            {
                addMentioned(path, word, current);
            }
        }
    }
    --depth;
}

} // namespace blitz::link
