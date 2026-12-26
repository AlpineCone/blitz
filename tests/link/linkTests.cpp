// Links several modules into executables with the linker of Blitz.

#include "backend/x86/startup.hpp"
#include "blitz/codegen/compile.hpp"
#include "blitz/lil/text.hpp"
#include "blitz/lil/verifier.hpp"
#include "blitz/link/linkExecutable.hpp"
#include "native/nativeProgram.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <initializer_list>
#include <memory>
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
            if (auto object = codegen::compile(*module, diagnostics))
            {
                objects.push_back(std::move(*object));
            }
        }
    }
    Linked result;
    if (auto file = link::linkExecutable(objects, diagnostics, options))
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
    expectExit(test, linkModules({library, program}, {.strip = true}), "exit 165");
    test.expect(linkModules({library, program}, {.strip = true}).file.size() + 200 <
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
                     std::string("`value` is defined twice\n"));
    test.expectEqual(linkModules({program}).errors, std::string("no object defines `value`\n"));
    test.expectEqual(linkModules({strong}).errors, std::string("no object defines `main`\n"));
    test.expectEqual(linkModules({program, strong}, {.entry = "begin"}).errors,
                     std::string("no object defines `begin`, where the program starts\n"));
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
