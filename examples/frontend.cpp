// Builds a function in memory, runs it, and writes a program that prints its result.

#include "blitz/driver/build.hpp"
#include "blitz/driver/jit.hpp"
#include "blitz/hil/builder.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <vector>

using namespace blitz;

int main(int argumentCount, char** arguments)
{
    hil::Module module(Target::host());
    Diagnostics diagnostics;
    hil::ModuleBuilder build(module, diagnostics);
    const hil::Types& types = build.types;

    // i64 sum([]const i32 data)
    const hil::Symbol sum =
        build.function("sum", types.i64, {{"data", types.constSlice(types.i32)}},
                       {.linkage = hil::Linkage::Export});
    build.define(sum, [&](hil::CodeBuilder& code)
    {
        const hil::Value total = code.variable("total", types.i64, 0);
        code.forEach(code.parameter(0), [&](hil::Value value) { total += value.as(types.i64); });
        code.ret(total);
    });

    // extern "C" i32 puts(*const u8 text)
    const hil::Symbol puts =
        build.externFunction("puts", types.i32, {{"text", types.constPointer(types.u8)}});
    const Type numberList = types.array(4, types.i32);
    const hil::Symbol start =
        build.function("main", types.i32, {}, {.linkage = hil::Linkage::Export});
    build.define(start, [&](hil::CodeBuilder& code)
    {
        const hil::Value numbers =
            code.variable("numbers", numberList, code.make(numberList, {1, 2, 3, 4}));
        code.ifThen(code.call(sum, {numbers.address()}) == 10,
                    [&] { code.run(code.call(puts, {"The sum is 10."})); });
        code.ret(0);
    });

    Jit jit;
    const bool isReady = jit.add(module, diagnostics);
    const auto executable =
        isReady ? buildExecutable(module, diagnostics, {.strip = true}) : std::nullopt;
    for (const Diagnostic& diagnostic : diagnostics.take())
    {
        std::fprintf(stderr, "%s\n", diagnostic.message.c_str());
    }
    if (!executable)
    {
        return 1;
    }

    // C sees a slice as a struct with a pointer and a length.
    struct Slice
    {
        const std::int32_t* data;
        std::size_t length;
    };

    const std::array<std::int32_t, 3> numbers = {10, 20, 30};
    auto* const function = jit.function<std::int64_t(Slice)>("sum");
    std::printf("In memory, the sum is %d.\n",
                static_cast<int>(function({.data = numbers.data(), .length = numbers.size()})));

    if (argumentCount == 2)
    {
        std::ofstream file(arguments[1], std::ios::binary);
        file.write(reinterpret_cast<const char*>(executable->data()),
                   static_cast<std::streamsize>(executable->size()));
    }
    return 0;
}
