// Links several modules into executables with the linker of Blitz.

#include "backend/x86/startup.hpp"
#include "blitz/codegen/compile.hpp"
#include "blitz/driver/build.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "blitz/link/link.hpp"
#include "blitz/object/elf.hpp"
#include "link/versionScript.hpp"
#include "native/nativeProgram.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

struct Linked
{
    std::vector<std::uint8_t> file = {};
    std::string errors = {};
};

// Compiles each text as a module of its own and links all of them with the startup code.
Linked linkModules(std::initializer_list<std::string_view> texts,
                   const link::LinkOptions& options = {})
{
    const Target target = *Target::parse("x86_64-linux-gnu");
    std::vector<object::Object> objects;
    objects.push_back(x86::makeLinuxStartup(target, true));
    SourceManager sources;
    Diagnostics diagnostics;
    for (const std::string_view text : texts)
    {
        const SourceFile file = sources.addFile("test.lil", std::string(text));
        const std::unique_ptr<lil::Module> module = lil::parse(sources, file, diagnostics, target);
        if (module != nullptr && lil::verify(*module, diagnostics))
        {
            if (auto object = codegen::compile(*module, diagnostics, {.hasOwnSections = true}))
            {
                objects.push_back(std::move(*object));
            }
        }
    }
    Linked result;
    if (auto file = link::link(objects, options, diagnostics))
    {
        result.file = std::move(*file);
    }
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        result.errors += diagnostic.message + "\n";
    }
    return result;
}

// The exit code tells what the program found.
void expectExit(Test& test, const Linked& linked, std::string_view end,
                std::source_location where = std::source_location::current())
{
    if (test.expectEqual(linked.errors, std::string(), "", where) && CanRunNative)
    {
        test.expectEqual(runNative(linked.file).end, end, "", where);
    }
}

const TestCase Modules("Link: modules use functions and variables of each other", [](Test& test)
{
    const std::string_view program = R"(
extern fn @next() -> i32
extern var @counter
extern var threadlocal @own
export var threadlocal @first align 64 { i32 1 }
var threadlocal @zeros align 4 { zero 100 }
export var @here align 8 { ptr @counter }

export fn @main() -> i32 {
entry:
    %a = call @next()
    %b = call @next()
    %c = load.i32 @counter
    %p = load.ptr @here
    store.i32 40, %p
    %d = load.i32 @counter
    %q = tls.addr @own
    %e = load.i32 %q
    %r = tls.addr @zeros
    %s = ptr.add %r, 96
    %f = load.i32 %s
    store.i32 7, %s
    %t = tls.addr @first
    %g = load.i32 %t
    %place = ptr.addr.i64 %t
    %low = and.i64 %place, 63
    %h = trunc.i32 %low
    %x = add.i32 %b, %c
    %y = add.i32 %d, %e
    %z = add.i32 %f, %g
    %u = add.i32 %x, %y
    %v = add.i32 %z, %h
    %w = add.i32 %u, %v
    ret %w
}
)";
    const std::string_view library = R"(
export var @counter align 4 { i32 10 }
export var threadlocal @own align 4 { i32 100 }

export fn @next() -> i32 {
entry:
    %a = load.i32 @counter
    %b = add.i32 %a, 1
    store.i32 %b, @counter
    ret %b
}
)";
    // 12 + 12 + 40 + 100 + 0 + 1 + 0, in either order.
    expectExit(test, linkModules({program, library}), "exit 165");
    expectExit(test, linkModules({library, program}), "exit 165");
    expectExit(test, linkModules({library, program}, {.strip = link::StripKind::All}), "exit 165");
    test.expect(linkModules({library, program}, {.strip = link::StripKind::All}).file.size() + 200 <
                linkModules({library, program}).file.size());
});

const TestCase ZeroThreadLocals("Link: thread-local variables may all be zero", [](Test& test)
{
    expectExit(test, linkModules({R"(
var threadlocal @zeros align 32 { zero 40 }
export fn @main() -> i32 {
entry:
    %r = tls.addr @zeros
    %s = ptr.add %r, 36
    %a = load.i32 %s
    store.i32 5, %s
    %b = load.i32 %s
    %place = ptr.addr.i64 %r
    %low = and.i64 %place, 31
    %c = trunc.i32 %low
    %x = add.i32 %a, %b
    %y = add.i32 %x, %c
    ret %y
}
)"}),
               "exit 5");
});

const TestCase Definitions("Link: weak and repeated definitions", [](Test& test)
{
    const std::string_view program = R"(
extern fn @value() -> i32
once fn @shared() -> i32 {
entry:
    ret 3
}
export fn @main() -> i32 {
entry:
    %a = call @value()
    %b = call @shared()
    %c = add.i32 %a, %b
    ret %c
}
)";
    const std::string_view weak = R"(
weak fn @value() -> i32 {
entry:
    ret 10
}
once fn @shared() -> i32 {
entry:
    ret 3
}
)";
    const std::string_view strong = R"(
export fn @value() -> i32 {
entry:
    ret 20
}
)";
    expectExit(test, linkModules({program, weak}), "exit 13");
    expectExit(test, linkModules({program, weak, strong}), "exit 23");
    expectExit(test, linkModules({strong, weak, program}), "exit 23");
    test.expectEqual(linkModules({program, strong, strong}).errors,
                     std::string("`value` is defined twice, in object 3 and in object 4\n"));
    test.expectEqual(linkModules({program}).errors,
                     std::string("nothing defines `value`, which `main` in object 2 uses\n"));
    test.expectEqual(linkModules({strong}).errors,
                     std::string("nothing defines `main`, which `_start` in object 1 uses\n"));
    test.expectEqual(linkModules({program, strong}, {.entry = "begin"}).errors,
                     std::string("nothing defines `begin`, where the program starts\n"));
});

// The object file of a module, as other tools would see it.
std::vector<std::uint8_t> compileFile(Test& test, std::string_view text)
{
    SourceManager sources;
    Diagnostics diagnostics;
    const SourceFile file = sources.addFile("test.lil", std::string(text));
    const std::unique_ptr<lil::Module> module =
        lil::parse(sources, file, diagnostics, *Target::parse("x86_64-linux-gnu"));
    auto object = buildObject(*module, diagnostics);
    test.expect(object.has_value(), "the module compiles");
    return object ? std::move(*object) : std::vector<std::uint8_t>();
}

struct ArchiveMember
{
    std::string_view name;
    std::span<const std::uint8_t> content;
};

std::vector<std::uint8_t> makeArchive(std::initializer_list<ArchiveMember> members)
{
    std::string archive = "!<arch>\n";
    // Names that are too long for the header have a table of their own.
    std::string names;
    for (const ArchiveMember& member : members)
    {
        names += std::format("{}/\n", member.name);
    }
    const auto add = [&](std::string_view name, std::string_view content)
    {
        archive +=
            std::format("{:<16}{:<12}{:<6}{:<6}{:<8}{:<10}`\n", name, 0, 0, 0, 644, content.size());
        archive += content;
        archive += content.size() % 2 != 0 ? "\n" : "";
    };
    add("//", names);
    std::size_t place = 0;
    for (const ArchiveMember& member : members)
    {
        add(std::format("/{}", place),
            {reinterpret_cast<const char*>(member.content.data()), member.content.size()});
        place += member.name.size() + 2;
    }
    return {archive.begin(), archive.end()};
}

constexpr std::string_view UsesTwo = R"(
extern fn @two() -> i32
export fn @main() -> i32 {
entry:
    %a = call @two()
    ret %a
}
)";
constexpr std::string_view DefinesOne = R"(
export fn @one() -> i32 {
entry:
    ret 1
}
)";
constexpr std::string_view DefinesTwo = R"(
extern fn @one() -> i32
export fn @two() -> i32 {
entry:
    %a = call @one()
    %b = add.i32 %a, 1
    ret %b
}
)";
constexpr std::string_view Broken = R"(
extern fn @nowhere()
export fn @three() {
entry:
    call @nowhere()
    ret
}
)";

const TestCase Archives("Link: programs take what they need from archives", [](Test& test)
{
    const std::vector<std::uint8_t> one = compileFile(test, DefinesOne);
    const std::vector<std::uint8_t> two = compileFile(test, DefinesTwo);
    const std::vector<std::uint8_t> broken = compileFile(test, Broken);
    const std::vector<std::uint8_t> archive = makeArchive(
        {{"one.o", one}, {"aVeryLongNameForAnObjectFile.o", two}, {"broken.o", broken}});
    const std::vector<std::uint8_t> program = compileFile(test, UsesTwo);
    const std::vector<std::uint8_t> start =
        *object::writeElf(x86::makeLinuxStartup(*Target::parse("x86_64-linux-gnu"), false));
    const auto link = [&](std::initializer_list<link::LinkInput> inputs)
    {
        Diagnostics diagnostics;
        Linked result;
        if (auto file = link::link(inputs, {}, diagnostics))
        {
            result.file = std::move(*file);
        }
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            result.errors += diagnostic.message + "\n";
        }
        return result;
    };
    const link::LinkInput first{.name = "start.o", .content = start};
    const link::LinkInput main{.name = "main.o", .content = program};
    // The order does not matter.
    expectExit(test, link({first, main, {.name = "all.a", .content = archive}}), "exit 2");
    expectExit(test, link({{.name = "all.a", .content = archive}, first, main}), "exit 2");
    test.expectEqual(
        link({first, main, {.name = "all.a", .content = archive, .isWhole = true}}).errors,
        std::string("nothing defines `nowhere`, which `three` in all.a(broken.o) uses\n"));
    expectExit(test,
               link({first,
                     main,
                     {.name = "one.o", .content = one},
                     {.name = "two.o", .content = two},
                     {.name = "broken.o", .content = broken, .isOptional = true}}),
               "exit 2");
    const std::string_view text = "This is no object file.";
    test.expect(
        link({{.name = "text",
               .content = {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()}}})
            .errors.starts_with("text is not an object file, archive, library or simple "
                                "linker script (at `This`)"));
    test.expectEqual(link({{.name = "nowhere/missing.o"}}).errors,
                     std::string("cannot read nowhere/missing.o\n"));
    test.expectEqual(link({{.name = "missing", .isLibrary = true}}).errors,
                     std::string("cannot find the library `missing`\n"));
});

const TestCase ReadPaths("Link: the caller learns which files the linker read", [](Test& test)
{
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "blitzReadPaths";
    std::filesystem::create_directories(folder);
    const std::vector<std::uint8_t> content =
        makeArchive({{"two.o", compileFile(test, DefinesTwo)}});
    const std::string path = folder.generic_string() + "/libtwo.a";
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(content.data()),
               static_cast<std::streamsize>(content.size()));
    std::vector<std::string> paths;
    Diagnostics diagnostics;
    const std::vector<link::LinkInput> inputs = {{.name = "two", .isLibrary = true}};
    static_cast<void>(link::link(inputs,
                                 {.output = link::OutputKind::SharedLibrary,
                                  .libraryFolders = {"nowhere", folder.generic_string()},
                                  .readPaths = &paths},
                                 diagnostics));
    test.expectEqual(paths, std::vector{path});
    std::filesystem::remove_all(folder);
});

const TestCase Inputs("Link: programs use object files of other tools", [](Test& test)
{
    const std::vector<std::uint8_t> one = compileFile(test, DefinesOne);
    const std::vector<std::uint8_t> two = compileFile(test, DefinesTwo);
    const std::vector<std::uint8_t> archive = makeArchive({{"one.o", one}});
    SourceManager sources;
    Diagnostics diagnostics;
    const std::unique_ptr<lil::Module> module =
        lil::parse(sources, sources.addFile("test.lil", std::string(UsesTwo)), diagnostics,
                   *Target::parse("x86_64-linux-gnu"));
    const std::vector<link::LinkInput> inputs = {{.name = "two.o", .content = two},
                                                 {.name = "one.a", .content = archive}};
    const auto file = buildExecutable(*module, diagnostics, {.inputs = inputs});
    test.expect(file.has_value(), "the program links");
    if (file && CanRunNative)
    {
        test.expectEqual(runNative(*file).end, std::string("exit 2"));
    }
});

const TestCase Unused("Link: unused functions can be left out", [](Test& test)
{
    const std::string_view program = R"(
const @text { bytes "used" }
const @unusedText { zero 5000 }
fn @unused() -> ptr {
entry:
    ret @unusedText
}
fn @used() -> i32 {
entry:
    %a = load.i8 @text
    %b = zext.i32 %a
    ret %b
}
export fn @main() -> i32 {
entry:
    %a = call @used()
    ret %a
}
)";
    const Linked whole = linkModules({program});
    const Linked small = linkModules({program}, {.dropsUnused = true});
    expectExit(test, whole, "exit 117");
    expectExit(test, small, "exit 117");
    test.expect(small.file.size() + 5000 < whole.file.size());
});

const TestCase VersionScripts("Link: version scripts", [](Test& test)
{
    const auto script = link::parseVersionScript(R"(
# The first version.
ONE { global: start*; exact; "quoted*"; local: *; };
TWO { newer; /* and nothing else */ } ONE;
)");
    test.expect(script.has_value(), "the script is valid");
    if (script)
    {
        test.expectEqual(script->names, std::vector<std::string>{"ONE", "TWO"});
        test.expectEqual(script->parents, std::vector<std::uint16_t>{0, 2});
        test.expectEqual(script->versionOf("started"), std::uint16_t{2});
        test.expectEqual(script->versionOf("exact"), std::uint16_t{2});
        test.expectEqual(script->versionOf("quoted*"), std::uint16_t{2});
        test.expectEqual(script->versionOf("quoted1"), std::uint16_t{0});
        test.expectEqual(script->versionOf("newer"), std::uint16_t{3});
        test.expectEqual(script->versionOf("other"), std::uint16_t{0});
    }
    for (const std::string_view wrong :
         {"ONE", "ONE {", "ONE { a b; };", "ONE { a; }", "ONE { a; } TWO;", "{ other: a; };", "}"})
    {
        test.expect(!link::parseVersionScript(wrong), wrong);
    }
    test.expect(link::matches("a*c?", "abbcd") && link::matches("*", "") &&
                link::matches("*a*b", "aabab") && !link::matches("a*c", "abcd") &&
                !link::matches("a?", "a") && link::matches("exact", "exact"));
});

const TestCase Library("Link: programs get the library functions that they use", [](Test& test)
{
    SourceManager sources;
    Diagnostics diagnostics;
    const SourceFile file = sources.addFile("test.lil", R"(
extern fn @puts(ptr) -> i32
extern fn @putchar(i32) -> i32
extern fn @malloc(i64) -> ptr
extern fn @free(ptr)
extern fn @memcpy(ptr, ptr, i64) -> ptr
const @text { bytes "in memory\00" }

// Uses every size twice, so that the second block comes from the list of free ones.
export fn @main() -> i32 {
entry:
    %x = call @puts(@text)
    br loop(0, 0)
loop(i64 %i, i32 %reused):
    %size = shl.i64 3, %i
    %a = call @malloc(%size)
    %last = sub.i64 %size, 1
    %end = ptr.add %a, %last
    store.i8 1, %end
    call @free(%a)
    %b = call @malloc(%size)
    %c = call @malloc(%size)
    store.i8 2, %c
    %same = cmp.eq.ptr %a, %b
    %other = cmp.ne.ptr %b, %c
    %good = and.i1 %same, %other
    %one = zext.i32 %good
    %count = add.i32 %reused, %one
    %next = add.i64 %i, 1
    %again = cmp.lt.u.i64 %next, 24
    br %again, loop(%next, %count), done
done:
    %copy = call @malloc(10)
    %y = call @memcpy(%copy, @text, 10)
    %z = call @puts(%copy)
    %w = call @putchar(33)
    %huge = call @malloc(-1)
    %failed = cmp.eq.ptr %huge, null
    %more = zext.i32 %failed
    %result = add.i32 %count, %more
    ret %result
}
)");
    const std::unique_ptr<lil::Module> module =
        lil::parse(sources, file, diagnostics, *Target::parse("x86_64-linux-gnu"));
    const auto executable = buildExecutable(*module, diagnostics);
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        test.expect(false, diagnostic.message);
    }
    if (executable && CanRunNative)
    {
        const RunResult result = runNative(*executable);
        test.expectEqual(result.output, std::string("in memory\nin memory\n!"));
        test.expectEqual(result.end, std::string("exit 25"));
    }
});

const TestCase SameOutput("Link: the output does not depend on the threads", [](Test& test)
{
    std::string text = "export fn @main() -> i32 {\nentry:\n    ret 0\n}\n";
    for (int index = 0; index < 500; ++index)
    {
        text += std::format("export fn @f{}(i32 %a) -> i32 {{\nentry:\n    %b = add.i32 %a, {}\n"
                            "    ret %b\n}}\n",
                            index, index);
    }
    SourceManager sources;
    Diagnostics diagnostics;
    const std::unique_ptr<lil::Module> module =
        lil::parse(sources, sources.addFile("test.lil", text), diagnostics,
                   *Target::parse("x86_64-linux-gnu"));
    const auto alone = buildExecutable(*module, diagnostics);
    ThreadPool pool(4);
    const auto together = buildExecutable(*module, diagnostics, {.executor = &pool});
    test.expect(alone && together && *alone == *together);
    const auto object = buildObject(*module, diagnostics);
    const auto same = buildObject(*module, diagnostics, {.executor = &pool});
    test.expect(object && same && *object == *same);
});

} // namespace
} // namespace blitz::testing
