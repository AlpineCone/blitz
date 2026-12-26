# Blitz

Blitz is a native code generation library in C++23. It has no dependencies beyond the C++ standard library.

It is at an early stage. The foundation exists, but it does not generate code yet:

- `base`: arenas, containers, thread pool, diagnostics, integers of any width, and software floating point for `bf16`, `f16`, `f32`, `f64`, `f80` and `f128`
- `target`: target names, data layout, CPU features and host detection
- `types`: the HIL type table and memory layout
- `lil`: the language that the optimizer works on, with a builder, a text form, a verifier and an interpreter. [docs/lil.md](docs/lil.md) defines it

## Build

Blitz needs CMake 3.28 and GCC 14, Clang 19 or Visual Studio 2022, or newer.

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
```

The other presets are `release`, `sanitize` and `threadSanitize`. To pick a compiler, add `-DCMAKE_CXX_COMPILER=clang++-19` to the first command.

## Try it

The build makes a small command, `build/debug/tools/blitz`, that works on LIL files:

```sh
blitz check program.lil   # report every error
blitz format program.lil  # print the file in its usual form
blitz run program.lil     # run @main in the interpreter
```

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
