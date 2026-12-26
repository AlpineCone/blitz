# Blitz

Blitz is a native code generation library in C++23. It has no dependencies beyond the C++ standard library.

It is in the design stage: there is no code to use yet.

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

`.clang-format` and `.clang-tidy` hold the full settings.

## License

Apache-2.0 with LLVM Exceptions. See [LICENSE](LICENSE).
