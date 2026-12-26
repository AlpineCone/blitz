#include "linkCommand.hpp"

#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "blitz/link/link.hpp"
#include "console.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace blitz
{
namespace
{

using link::LinkInput;
using link::OutputKind;
using link::StripKind;

// What an option of `ld` means.
enum class Action : std::uint8_t
{
    Ignore,
    IgnoreValue,
    Refuse,
    Output,
    Folder,
    Library,
    Entry,
    Start,
    Finish,
    Needed,
    Interpreter,
    NoInterpreter,
    LibraryName,
    SearchPath,
    SystemRoot,
    VersionScript,
    DependencyFile,
    ImageBase,
    Machine,
    Keyword, // `-z word`
    Shared,
    Static,
    Movable,
    NotMovable,
    PreferStatic,
    PreferShared,
    WholeArchive,
    NoWholeArchive,
    AsNeeded,
    NoAsNeeded,
    PushState,
    PopState,
    ExportAll,
    NoExportAll,
    BindLocally,
    DropUnused,
    KeepUnused,
    StripAll,
    StripDebug,
    BuildId,
    UnwindTable,
    NoUnwindTable,
    RequireDefined,
    AllowUndefined,
    Unresolved,
    AllowRepeated,
    Threads,
    NoThreads,
    Version
};

struct Option
{
    std::string_view name;
    Action action;
    bool hasValue = false;
};

constexpr auto Options = std::to_array<Option>({
    {"output", Action::Output, true},
    {"library-path", Action::Folder, true},
    {"library", Action::Library, true},
    {"entry", Action::Entry, true},
    {"init", Action::Start, true},
    {"fini", Action::Finish, true},
    {"undefined", Action::Needed, true},
    {"require-defined", Action::Needed, true},
    {"dynamic-linker", Action::Interpreter, true},
    {"no-dynamic-linker", Action::NoInterpreter},
    {"soname", Action::LibraryName, true},
    {"rpath", Action::SearchPath, true},
    {"rpath-link", Action::IgnoreValue, true},
    {"sysroot", Action::SystemRoot, true},
    {"version-script", Action::VersionScript, true},
    {"dependency-file", Action::DependencyFile, true},
    {"image-base", Action::ImageBase, true},
    {"Ttext-segment", Action::ImageBase, true},
    {"shared", Action::Shared},
    {"Bshareable", Action::Shared},
    {"static", Action::Static},
    {"non_shared", Action::PreferStatic},
    {"Bstatic", Action::PreferStatic},
    {"dn", Action::PreferStatic},
    {"Bdynamic", Action::PreferShared},
    {"dy", Action::PreferShared},
    {"call_shared", Action::PreferShared},
    {"pie", Action::Movable},
    {"pic-executable", Action::Movable},
    {"no-pie", Action::NotMovable},
    {"whole-archive", Action::WholeArchive},
    {"no-whole-archive", Action::NoWholeArchive},
    {"as-needed", Action::AsNeeded},
    {"no-as-needed", Action::NoAsNeeded},
    {"push-state", Action::PushState},
    {"pop-state", Action::PopState},
    {"export-dynamic", Action::ExportAll},
    {"no-export-dynamic", Action::NoExportAll},
    {"Bsymbolic", Action::BindLocally},
    {"Bsymbolic-functions", Action::Ignore},
    {"gc-sections", Action::DropUnused},
    {"no-gc-sections", Action::KeepUnused},
    {"strip-all", Action::StripAll},
    {"strip-debug", Action::StripDebug},
    {"build-id", Action::BuildId},
    {"eh-frame-hdr", Action::UnwindTable},
    {"no-eh-frame-hdr", Action::NoUnwindTable},
    {"no-undefined", Action::RequireDefined},
    {"allow-shlib-undefined", Action::Ignore},
    {"no-allow-shlib-undefined", Action::Ignore},
    {"unresolved-symbols", Action::Unresolved, true},
    {"noinhibit-exec", Action::AllowUndefined},
    {"warn-unresolved-symbols", Action::AllowUndefined},
    {"allow-multiple-definition", Action::AllowRepeated},
    {"threads", Action::Threads},
    {"no-threads", Action::NoThreads},
    {"version", Action::Version},
    // These do not change what the result does.
    {"start-group", Action::Ignore},
    {"end-group", Action::Ignore},
    {"plugin", Action::IgnoreValue, true},
    {"plugin-opt", Action::IgnoreValue, true},
    {"hash-style", Action::IgnoreValue, true},
    {"compress-debug-sections", Action::IgnoreValue, true},
    {"sort-section", Action::IgnoreValue, true},
    {"sort-common", Action::Ignore},
    {"relax", Action::Ignore},
    {"no-relax", Action::Ignore},
    {"fatal-warnings", Action::Ignore},
    {"no-fatal-warnings", Action::Ignore},
    {"no-warnings", Action::Ignore},
    {"warn-common", Action::Ignore},
    {"no-warn-mismatch", Action::Ignore},
    {"demangle", Action::Ignore},
    {"no-demangle", Action::Ignore},
    {"discard-all", Action::Ignore},
    {"discard-locals", Action::Ignore},
    {"discard-none", Action::Ignore},
    {"print-gc-sections", Action::Ignore},
    {"no-add-needed", Action::Ignore},
    {"add-needed", Action::Ignore},
    {"no-copy-dt-needed-entries", Action::Ignore},
    {"copy-dt-needed-entries", Action::Ignore},
    {"enable-new-dtags", Action::Ignore},
    {"disable-new-dtags", Action::Ignore},
    {"no-omagic", Action::Ignore},
    {"color-diagnostics", Action::Ignore},
    {"icf", Action::IgnoreValue, true},
    // Doing something else than asked would be worse than an error.
    {"relocatable", Action::Refuse},
    {"script", Action::Refuse, true},
    {"wrap", Action::Refuse, true},
    {"defsym", Action::Refuse, true},
    {"dynamic-list", Action::Refuse, true},
    {"retain-symbols-file", Action::Refuse, true},
    {"section-start", Action::Refuse, true},
    {"filter", Action::Refuse, true},
    {"auxiliary", Action::Refuse, true},
    {"Map", Action::Refuse, true},
    {"emit-relocs", Action::Refuse},
});

// Options with one letter. A value may follow directly.
constexpr auto Letters = std::to_array<Option>({
    {"o", Action::Output, true},
    {"L", Action::Folder, true},
    {"l", Action::Library, true},
    {"e", Action::Entry, true},
    {"u", Action::Needed, true},
    {"I", Action::Interpreter, true},
    {"h", Action::LibraryName, true},
    {"R", Action::SearchPath, true},
    {"m", Action::Machine, true},
    {"z", Action::Keyword, true},
    {"T", Action::Refuse, true},
    {"O", Action::IgnoreValue, true},
    {"y", Action::IgnoreValue, true},
    {"E", Action::ExportAll},
    {"s", Action::StripAll},
    {"S", Action::StripDebug},
    {"r", Action::Refuse},
    {"q", Action::Refuse},
    {"M", Action::Refuse},
    {"v", Action::Version},
    {"V", Action::Version},
    {"x", Action::Ignore},
    {"X", Action::Ignore},
    {"g", Action::Ignore},
    {"n", Action::Ignore},
    {"N", Action::Refuse},
    {"t", Action::Ignore},
    {"(", Action::Ignore},
    {")", Action::Ignore},
});

[[nodiscard]] const Option* findOption(std::span<const Option> options, std::string_view name)
{
    for (const Option& option : options)
    {
        if (option.name == name)
        {
            return &option;
        }
    }
    return nullptr;
}

[[nodiscard]] std::optional<std::string> readText(const std::string& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
    {
        return std::nullopt;
    }
    return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
}

// Splits the words of a file as a shell would.
[[nodiscard]] std::vector<std::string> splitWords(std::string_view text)
{
    std::vector<std::string> words;
    std::string word;
    bool hasWord = false;
    char quote = 0;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        const char character = text[index];
        const bool isSpace = std::string_view(" \t\r\n").contains(character);
        if (quote == 0 && isSpace)
        {
            if (hasWord)
            {
                words.push_back(std::exchange(word, {}));
            }
            hasWord = false;
            continue;
        }
        hasWord = true;
        if (character == '\\' && index + 1 < text.size())
        {
            word += text[++index];
        }
        else if (character == quote)
        {
            quote = 0;
        }
        else if (quote == 0 && (character == '"' || character == '\''))
        {
            quote = character;
        }
        else
        {
            word += character;
        }
    }
    if (hasWord)
    {
        words.push_back(word);
    }
    return words;
}

[[nodiscard]] std::string escapeForMake(std::string_view path)
{
    std::string result;
    for (const char character : path)
    {
        if (character == ' ' || character == '#')
        {
            result += '\\';
        }
        else if (character == '$')
        {
            result += '$';
        }
        result += character;
    }
    return result;
}

class CommandLine
{
public:
    explicit CommandLine(std::span<char* const> arguments)
    {
        for (const std::string_view argument : arguments)
        {
            addWord(std::string(argument), 0);
        }
    }

    int run()
    {
        for (position = 0; position < words.size() && !isFinished; ++position)
        {
            const std::string& word = words[position];
            if (!word.starts_with('-') || word == "-")
            {
                addInput(word, false);
            }
            else if (!parseOption(word))
            {
                return 1;
            }
        }
        return isFinished ? 0 : link();
    }

private:
    void addWord(std::string word, int depth)
    {
        constexpr int deepest = 10;
        if (word.starts_with('@') && depth < deepest)
        {
            if (const std::optional<std::string> text = readText(word.substr(1)))
            {
                for (std::string& part : splitWords(*text))
                {
                    addWord(std::move(part), depth + 1);
                }
                return;
            }
        }
        words.push_back(std::move(word));
    }

    void addInput(std::string name, bool isLibrary)
    {
        LinkInput input = style;
        input.name = std::move(name);
        input.isLibrary = isLibrary;
        inputs.push_back(std::move(input));
    }

    bool parseOption(const std::string& word)
    {
        std::string_view name = std::string_view(word).substr(word.starts_with("--") ? 2 : 1);
        std::optional<std::string> value;
        if (const std::size_t mark = name.find('='); mark != std::string_view::npos)
        {
            value = name.substr(mark + 1);
            name = name.substr(0, mark);
        }
        const Option* option = findOption(Options, name);
        if (option == nullptr && !word.starts_with("--"))
        {
            option = findOption(Letters, std::string_view(word).substr(1, 1));
            if (option == nullptr || (!option->hasValue && word.size() > 2))
            {
                fail(std::format("the option {} is not known", word));
                return false;
            }
            value =
                option->hasValue && word.size() > 2 ? std::optional(word.substr(2)) : std::nullopt;
        }
        else if (option == nullptr)
        {
            fail(std::format("the option {} is not known", word));
            return false;
        }
        if (option->hasValue && !value)
        {
            if (++position == words.size())
            {
                fail(std::format("the option {} needs a value", word));
                return false;
            }
            value = words[position];
        }
        return apply(word, option->action, value.value_or(std::string()));
    }

    bool apply(const std::string& word, Action action, const std::string& value)
    {
        switch (action)
        {
        case Action::Ignore:
        case Action::IgnoreValue:
            break;
        case Action::Refuse:
            fail(std::format("the option {} is not supported yet", word));
            return false;
        case Action::Output:
            output = value;
            break;
        case Action::Folder:
            options.libraryFolders.push_back(value);
            break;
        case Action::Library:
            addInput(value, true);
            break;
        case Action::Entry:
            options.entry = value;
            break;
        case Action::Start:
            options.start = value;
            break;
        case Action::Finish:
            options.finish = value;
            break;
        case Action::Needed:
            options.neededSymbols.push_back(value);
            break;
        case Action::Interpreter:
            options.interpreter = value;
            break;
        case Action::NoInterpreter:
            hasNoInterpreter = true;
            break;
        case Action::LibraryName:
            options.libraryName = value;
            break;
        case Action::SearchPath:
            options.searchPaths.push_back(value);
            break;
        case Action::SystemRoot:
            options.systemRoot = value;
            break;
        case Action::VersionScript:
            return readVersionScript(value);
        case Action::DependencyFile:
            dependencyFile = value;
            break;
        case Action::ImageBase:
            return readImageBase(value);
        case Action::Machine:
            if (value != "elf_x86_64")
            {
                fail(std::format("the machine {} is not supported yet", value));
                return false;
            }
            break;
        case Action::Keyword:
            applyKeyword(value);
            break;
        case Action::Shared:
            options.output = OutputKind::SharedLibrary;
            break;
        case Action::Static:
            isStatic = true;
            style.isStatic = true;
            break;
        case Action::Movable:
            options.output = OutputKind::PositionIndependent;
            break;
        case Action::NotMovable:
            options.output = OutputKind::Executable;
            break;
        case Action::PreferStatic:
            style.isStatic = true;
            break;
        case Action::PreferShared:
            style.isStatic = false;
            break;
        case Action::WholeArchive:
            style.isWhole = true;
            break;
        case Action::NoWholeArchive:
            style.isWhole = false;
            break;
        case Action::AsNeeded:
            style.isOnlyIfNeeded = true;
            break;
        case Action::NoAsNeeded:
            style.isOnlyIfNeeded = false;
            break;
        case Action::PushState:
            savedStyles.push_back(style);
            break;
        case Action::PopState:
            if (!savedStyles.empty())
            {
                style = savedStyles.back();
                savedStyles.pop_back();
            }
            break;
        case Action::ExportAll:
            options.exportsAll = true;
            break;
        case Action::NoExportAll:
            options.exportsAll = false;
            break;
        case Action::BindLocally:
            options.bindsLocally = true;
            break;
        case Action::DropUnused:
            options.dropsUnused = true;
            break;
        case Action::KeepUnused:
            options.dropsUnused = false;
            break;
        case Action::StripAll:
            options.strip = StripKind::Symbols;
            break;
        case Action::StripDebug:
            options.strip = std::max(options.strip, StripKind::DebugInfo);
            break;
        case Action::BuildId:
            options.hasBuildId = value != "none";
            break;
        case Action::UnwindTable:
            options.hasUnwindTable = true;
            break;
        case Action::NoUnwindTable:
            options.hasUnwindTable = false;
            break;
        case Action::RequireDefined:
            options.requiresDefined = true;
            break;
        case Action::AllowUndefined:
            options.allowsUndefined = true;
            break;
        case Action::Unresolved:
            options.allowsUndefined = value != "report-all";
            break;
        case Action::AllowRepeated:
            options.allowsRepeated = true;
            break;
        case Action::Threads:
            usesThreads = value != "1";
            break;
        case Action::NoThreads:
            usesThreads = false;
            break;
        case Action::Version:
            // Build systems look for these words to find out which options work.
            write(stdout, "Blitz linker (compatible with GNU ld)\n");
            isFinished = word != "-v" && word != "-V";
            isFinished = isFinished || words.size() == 1;
            break;
        }
        return true;
    }

    void applyKeyword(std::string_view keyword)
    {
        if (keyword == "execstack")
        {
            options.hasExecutableStack = true;
        }
        else if (keyword == "defs")
        {
            options.requiresDefined = true;
        }
        else if (keyword == "undefs")
        {
            options.requiresDefined = false;
        }
        else if (keyword == "muldefs")
        {
            options.allowsRepeated = true;
        }
        // The others ask for what Blitz always does, or only matter to other linkers.
    }

    bool readVersionScript(const std::string& path)
    {
        const std::optional<std::string> text = readText(path);
        if (!text)
        {
            fail(std::format("cannot read {}", path));
            return false;
        }
        options.versionScript = *text;
        readPaths.push_back(path);
        return true;
    }

    bool readImageBase(std::string_view value)
    {
        const bool isHexadecimal = value.starts_with("0x") || value.starts_with("0X");
        const std::string_view digits = value.substr(isHexadecimal ? 2 : 0);
        const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(),
                                                  options.imageBase, isHexadecimal ? 16 : 10);
        if (error != std::errc() || end != digits.data() + digits.size() ||
            options.imageBase % 0x1000 != 0)
        {
            fail(std::format("{} is not a valid start address", value));
            return false;
        }
        return true;
    }

    int link()
    {
        if (inputs.empty())
        {
            return fail("there are no input files");
        }
        const bool isProgram = options.output != OutputKind::SharedLibrary;
        const bool mentionsShared = !isStatic && !hasNoInterpreter;
        if (isProgram && !mentionsShared)
        {
            options.interpreter.clear();
        }
        else if (isProgram && options.interpreter.empty() &&
                 options.output == OutputKind::PositionIndependent)
        {
            options.interpreter = "/lib64/ld-linux-x86-64.so.2";
        }
        std::optional<ThreadPool> pool;
        if (usesThreads)
        {
            options.executor = &pool.emplace();
        }
        options.readPaths = &readPaths;
        Diagnostics diagnostics;
        const bool isFine = link::linkToFile(inputs, options, output, diagnostics);
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            fail(diagnostic.message);
        }
        return isFine && writeDependencies() ? 0 : 1;
    }

    // Tells build systems which files the output depends on, as a rule for `make`.
    [[nodiscard]] bool writeDependencies() const
    {
        if (dependencyFile.empty())
        {
            return true;
        }
        const std::set<std::string> paths(readPaths.begin(), readPaths.end());
        std::string text = escapeForMake(output) + ":";
        for (const std::string& path : paths)
        {
            text += " \\\n  " + escapeForMake(path);
        }
        text += '\n';
        // Without these rules, `make` stops when one of the files does not exist any more.
        for (const std::string& path : paths)
        {
            text += std::format("\n{}:\n", escapeForMake(path));
        }
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(text.data());
        return writeFile(dependencyFile, {bytes, text.size()}, /*isProgram=*/false);
    }

    std::vector<std::string> words;
    std::size_t position = 0;
    link::LinkOptions options;
    LinkInput style; // The options that apply to the files after them.
    std::vector<LinkInput> savedStyles;
    std::vector<LinkInput> inputs;
    std::string output = "a.out";
    std::string dependencyFile;
    std::vector<std::string> readPaths;
    bool isStatic = false;
    bool hasNoInterpreter = false;
    bool usesThreads = true;
    bool isFinished = false;
};

} // namespace

bool isLinkerName(std::string_view path)
{
    const std::string name = std::filesystem::path(path).filename().string();
    constexpr std::array<std::string_view, 6> names = {"ld",     "ld.bfd",  "ld.gold",
                                                       "ld.lld", "ld.mold", "ld.blitz"};
    return std::ranges::contains(names, name);
}

int runLinker(std::span<char* const> words)
{
    return CommandLine(words).run();
}

} // namespace blitz
