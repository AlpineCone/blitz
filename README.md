# Blitz

Blitz is a native code generation library in C++23. It has no dependencies beyond the C++ standard library.

It is at an early stage. It compiles HIL, its C-like language for frontends, to x86-64 Linux programs or straight into memory, but does not optimize yet:

- `base`: arenas, containers, thread pool, diagnostics, integers of any width, and software floating point for `bf16`, `f16`, `f32`, `f64`, `f80` and `f128`
- `target`: target names, data layout, CPU features and host detection
- `types`: the HIL type table and memory layout
- `hil`: the language for frontends, with a C++ builder, a text form, checks and a translation to LIL. [docs/hil.md](docs/hil.md) defines it
- `lil`: the language that the optimizer works on, with a builder, a text form, a verifier and an interpreter. [docs/lil.md](docs/lil.md) defines it
- `codegen` and `backend/x86`: a one-pass code generator for fast compilation. It first splits vectors, wide integers and the less common floats into parts that every processor has. Unwinding is missing so far
- `runtime`: helper functions for wide division and software floats, written in HIL. Programs only get the ones that they use
- `object` and `link`: ELF object files, and a linker for programs and shared libraries that also takes C and C++ code. [docs/linker.md](docs/linker.md) describes it
- `driver`: all of it together, from a module to a file or to code in memory

## Build

Blitz needs CMake 3.28 and GCC 14, Clang 19 or Visual Studio 2022, or newer.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

The other presets are `release`, `sanitize` and `threadSanitize`. To pick a compiler, add `-DCMAKE_CXX_COMPILER=clang++-19` to the first command.

## Try it

The build makes a small command, `build/debug/tools/blitz`, that works on HIL and LIL files:

```sh
blitz check program.hil   # report every error
blitz format program.hil  # print the file in its usual form
blitz lower program.hil   # print the file as LIL
blitz run program.hil     # run main in the interpreter
blitz jit program.hil     # run main as machine code, without making a file
blitz build program.hil   # make a static Linux executable that starts with main
blitz link main.o -o main # link object files, with the options of ld
```

`blitz build` needs no other tools and no C library. For example, this is `hello.hil`:

```c
extern "C" i32 puts(*const u8 text);

u64 factorial(u64 n) {
    u64 result = 1;
    for (u64 i in 1..n + 1) { result *= i; }
    return result;
}

export i32 main() {
    puts(factorial(20) == 2_432_902_008_176_640_000 ? "Hello from Blitz!" : "Oh no.");
    return 0;
}
```

With `-c` it makes an object file, which links with C and C++ code. Object files and archives after the name of the program become part of it. `--strip` leaves out symbol names, and `--cpu` allows newer processor features. Programs without a C library get small versions of `puts`, `putchar`, `strlen`, `memcpy`, `memmove`, `memset`, `malloc`, `free`, `exit` and `abort` if they use them.

## Use it from C++

A frontend builds functions with `blitz::hil::ModuleBuilder`:

```cpp
hil::Module module(Target::host());
Diagnostics diagnostics;
hil::ModuleBuilder build(module, diagnostics);
const hil::Types& types = build.types;

const hil::Symbol sum = build.function("sum", types.i64, {{"data", types.constSlice(types.i32)}},
                                       {.linkage = hil::Linkage::Export});
build.define(sum, [&](hil::CodeBuilder& code)
{
    const hil::Value total = code.variable("total", types.i64, 0);
    code.forEach(code.parameter(0), [&](hil::Value value) { total += value.as(types.i64); });
    code.ret(total);
});
```

Then `buildExecutable` or `buildObject` makes a file, and `Jit` runs the code right away. [examples/frontend.cpp](examples/frontend.cpp) shows a whole program.

## Design

Code moves through three levels:

| Level | What it is | Text form |
| --- | --- | --- |
| HIL | C-like, typed and structured | `.hil` |
| LIL | SSA control-flow graph used for optimization | `.lil` |
| MIR | Machine instructions for one CPU | Blitz assembly, `.basm` |

O0 and O1 generate machine code from LIL in one pass. O2, O3, Os and Oz go through MIR.

Planned targets, in order: x86-64 Linux, AArch64 Linux, Windows, macOS.

## Code style

- `PascalCase`: types, enum classes and their values, global variables and constants.
- `camelCase`: everything else, including functions, members, locals and namespaces.
- BSD (Allman) braces: each opening brace of a block goes on its own line.

`.clang-format` and `.clang-tidy` hold the full settings.

## License

Apache-2.0 with LLVM Exceptions. See [LICENSE](LICENSE).
