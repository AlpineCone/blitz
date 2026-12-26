# The linker

Blitz has its own linker for ELF files on x86-64 Linux. It joins object files from Blitz, C, C++ and other compilers into programs and shared libraries. Every step runs on several threads, and the result does not depend on them.

## Use it

`blitz link` takes the same options as the program `ld`. Compilers can use it instead of the linker of the system. They look for a program with the name `ld` in the folder that `-B` names:

```sh
mkdir -p linker && ln -sf "$PWD/build/release/tools/blitz" linker/ld
gcc -Blinker main.c -o main
clang++ -Blinker -shared -fPIC shapes.cpp -o libshapes.so
```

From C++, `blitz::link::link` takes files or their contents and returns the finished file. `linkToFile` writes it to disk without a copy in memory. `LinkOptions` in [link.hpp](../include/blitz/link/link.hpp) lists the settings.

`blitz build program.hil helper.o tools.a` links a program without a C library and adds what it needs from other files.

## What it makes

| Output | Options |
| --- | --- |
| A static program | `-static` |
| A program that uses shared libraries | none, or `-no-pie` |
| A program that can run at any address | `-pie`, or `-static-pie` in the compiler |
| A shared library | `-shared` |

## What it does

- **Inputs:** object files, archives (also thin ones), shared libraries, and linker scripts that only name other files, as the C library has them.
- **Symbols:** strong, weak, common, hidden, protected and versioned ones. The order of archives does not matter, so no groups are needed. Version scripts decide what a library exports.
- **Repeated code:** templates and inline functions stay once. Equal strings and constants from all files share one place.
- **Unused code:** `--gc-sections` leaves out functions and variables that nothing refers to, if they have their own sections. `blitz build` always does this.
- **Thread-local variables:** every way to reach them, turned into the fastest one that the output allows.
- **Shared libraries:** the loader finds all functions when the program starts. After that, the table with their addresses is read-only. Loads of addresses that the linker knows skip the table.
- **Unwind data and debug information:** exceptions work, and debuggers find everything. `-S` leaves out the debug information, and `-s` the names of functions too.
- **Build IDs:** `--build-id` adds a hash of the file.

Errors name the function and the file with the problem:

```
error: nothing defines `add`, which `main` in main.o uses
error: `next` is defined twice, in first.o and in second.o
```

## What is still missing

The linker reports an error for these:

- Optimizing the whole program (`-flto`)
- Relocatable output (`-r`), and linker scripts that place sections (`-T`)
- Compressed debug information
- `--wrap`, `--defsym`, `--dynamic-list` and map files
- Names of C++ functions as people write them, in version scripts
- Constructors in `.ctors`, which compilers no longer use
- Outputs with more than 2 GB of code and data

Merging equal functions, separate debug files and linking only what changed come later too.
