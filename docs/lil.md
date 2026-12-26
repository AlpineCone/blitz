# LIL: the language and its meaning

LIL is the form Blitz optimizes. A function is a control-flow graph in SSA form: every value is defined once, and blocks take parameters instead of phi nodes. This document defines the text form and the exact meaning of every operation. The interpreter in `blitz/lil/interpreter.hpp` executes the same definitions, and any difference between the two is a bug.

```
target "x86_64-linux-gnu"

export fn @sum(ptr %data, i64 %len) -> i64 {
entry:
    %empty = cmp.eq.i64 %len, 0
    br %empty, exit(0), loop(0, 0)
loop(i64 %i, i64 %total):
    %p = ptr.add %data, %i * 4
    %v = load.i32 %p
    %wide = sext.i64 %v
    %sum = add.i64 %total, %wide
    %next = add.i64.nuw %i, 1
    %more = cmp.lt.u.i64 %next, %len
    br %more, loop(%next, %sum), exit(%sum)
exit(i64 %result):
    ret %result
}
```

## Types

| Type | Meaning |
| --- | --- |
| `i1` to `i65535` | An integer without a sign. Operations that depend on the sign say so in their name |
| `bf16` `f16` `f32` `f64` `f80` `f128` | Floating point |
| `ptr`, `ptr(N)` | A pointer, optionally into address space N |
| `<4>f32` | A vector with 4 lanes. Lanes are integers, floats or pointers |
| `<4n>f32` | A scalable vector. `n` is a power of two that the processor fixes, and `vscale` reads it |

There are no aggregate types. Structs and arrays exist only in memory.

## Values

An operand is one of these:

| Text | Meaning |
| --- | --- |
| `%name`, `%12` | A parameter, a result or a stack slot. Numbers stand for values without a name |
| `42`, `-1`, `0xff` | An integer. It must fit the type as signed or as unsigned |
| `true`, `false` | The two values of `i1` |
| `1.5`, `0x1.8p3`, `inf`, `-inf`, `nan`, `bits(0x7fc1)` | A float. `bits` gives the exact encoding |
| `null` | The pointer with address zero |
| `@name` | The address of a function or global |
| `<1, 2, 3, 4>`, `splat 1` | A vector. Scalable vectors only have the `splat` form |
| `poison` | An invalid value |

The operation decides the type of a constant. Where it cannot, the type comes first, as in `sext.i64 i32 5`. Only `true`, `false`, `null` and addresses never need one.

### Poison

Poison marks the result of a broken promise, such as an `nuw` addition that wrapped, and the content of uninitialized memory. There is no `undef`.

- An operation with a poison operand gives poison, unless its description says otherwise. In vectors this holds lane by lane.
- `select` looks only at the condition and the chosen operand.
- Moving poison around is fine: storing it, passing it and returning it.
- `freeze` turns poison into some fixed value of its type. Every use sees the same one.

### Pointers

A pointer is an address plus the allocation it belongs to. Allocations are globals, functions, stack slots, `stack.alloc` results and whatever the host program allocates. A pointer may only access its own allocation, however its address was computed.

- `ptr.addr` reads the address. The result is an ordinary integer.
- `ptr.expose` reads the address too, and lets pointers made from integers access the allocation from then on.
- `ptr.fromint` makes a pointer that may access any exposed allocation.
- Reading pointer bytes from memory as an integer works like `ptr.expose`. Reading integer bytes as a pointer works like `ptr.fromint`. An unused load may be removed together with the exposure it causes.

Pointer subtraction and alignment tests need only `ptr.addr`, so they never stop the optimizer from tracking the allocation.

## Undefined behavior

This is the complete list. The interpreter reports each of these as an error, except data races.

1. Accessing memory outside a live allocation, or through a pointer that does not belong to it.
2. Letting poison decide what happens: branching or switching on it, calling through it, or using it as an address, a memory size, or an operand of an operation that may trap.
3. Reaching `unreachable`, or an `assume` that is false or poison.
4. Calling a function with a signature or calling convention it does not have. Attributes belong to the signature.
5. A data race on non-atomic memory.
6. Accessing memory with less alignment than the operation states.
7. Writing to constant memory, or an `unchecked` division by zero or with an overflowing result.

A trap is not undefined behavior. It stops the program at that point, after every earlier side effect.

## Operations

The form is `name.type.flags operands`. The type in the name is the one that matters most: usually the type of the operands, and for conversions the type of the result. All integer and float operations also work on vectors, lane by lane.

An operation is **pure** if it has no side effects, cannot trap and does not read memory. All others are **ordered**: they run in the order they appear in their block. The tables mark ordered operations.

### Integers

| Operation | Result |
| --- | --- |
| `add` `sub` `mul` | Wraps. `nuw` and `nsw`: poison if the unsigned or signed result wraps |
| `add.trap.s` `add.trap.u`, same for `sub` `mul` | Traps with `overflow` instead of wrapping. Ordered |
| `add.sat.s` `add.sat.u`, same for `sub` `mul` | The nearest value that fits |
| `add.overflow.s` `add.overflow.u`, same for `sub` `mul` | Two results: the wrapped value, and an `i1` that tells whether it wrapped |
| `add.carry` | Adds two values and an `i1`. Results: the sum and the carry |
| `sub.borrow` | Subtracts a value and an `i1`. Results: the difference and the borrow |
| `mul.wide.s` `mul.wide.u` | The double-width product. Results: the low half and the high half |
| `div.s` `div.u` `rem.s` `rem.u` | Rounds toward zero, and the remainder has the sign of the dividend. Ordered. Traps with `divideByZero`, or `overflow` when a signed division overflows. `rem.s` of the smallest value by -1 is 0. `exact`: poison if a division has a remainder. `unchecked`: no trap, see rule 7 |
| `abs` | Wraps for the smallest value. `nsw`: poison for it |
| `min.s` `min.u` `max.s` `max.u` | The smaller or larger operand |

There is no negate or invert operation. They are `sub.i32 0, %x` and `xor.i32 %x, -1`, so each computation has one form. The builder offers `negate` and `invert`.

### Bits

| Operation | Result |
| --- | --- |
| `and` `or` `xor` | Bitwise |
| `shl` `shr.s` `shr.u` | The amount is taken modulo the width. `inrange`: poison if the amount is not below the width. `shl` accepts `nuw` and `nsw`: poison if a lost bit was set, or if the sign changes along the way. `shr` accepts `exact`: poison if a lost bit was set |
| `rotl` `rotr` | Rotates by the amount modulo the width |
| `funnel.l` `funnel.r` | Joins two values with the first on top, shifts by the third modulo the width, and keeps the top or bottom half |
| `popcount` | The number of set bits |
| `clz` `ctz` | Leading or trailing zeros. The width for zero, or poison with `nonzero` |
| `byteswap` | Reverses the bytes. The width must be a multiple of 8 |
| `bitreverse` | Reverses the bits |

### Comparisons

`cmp.eq` `cmp.ne` `cmp.lt.s` `cmp.le.s` `cmp.gt.s` `cmp.ge.s` `cmp.lt.u` `cmp.le.u` `cmp.gt.u` `cmp.ge.u` compare integers or the addresses of pointers and give `i1`, or a vector of `i1`.

`fcmp` compares floats. `o` is ordered, so it is false if an operand is NaN. `u` is unordered, so it is true then: `fcmp.oeq` `one` `olt` `ole` `ogt` `oge` `ueq` `une` `ult` `ule` `ugt` `uge`. `fcmp.ord` tells that neither operand is NaN, and `fcmp.uno` that one is.

### Floats

Results follow IEEE 754 with rounding to nearest, ties to even. The status flags of the processor cannot be observed. When a result is NaN, its sign and payload are unspecified, except for the three sign operations, `select` and everything that only moves bits.

| Operation | Result |
| --- | --- |
| `fadd` `fsub` `fmul` `fdiv` | Rounded once |
| `frem` | The exact remainder with the sign of the dividend, like C's `fmod` |
| `fma` | `a * b + c`, rounded once |
| `fsqrt` | The square root, rounded once |
| `fneg` `fabs` `fcopysign` | Changes only the sign bit |
| `fround.even` `.away` `.zero` `.down` `.up` | Rounds to an integral value. `even` and `away` choose the nearest and differ on ties |
| `fmin` `fmax` | IEEE `minimum` and `maximum`: NaN wins, and -0 is below +0 |
| `fmin.num` `fmax.num` | The same, but a number wins over NaN |
| `fclass` | `i1`: whether the value is in one of the listed classes, as in `fclass.f64 %x, qnan\|snan` |

Classes: `snan` `qnan` `neginf` `negnormal` `negsubnormal` `negzero` `poszero` `possubnormal` `posnormal` `posinf`.

These flags allow results that differ from IEEE 754:

| Flag | Permission |
| --- | --- |
| `nnan` `ninf` | Poison if an operand or the result is NaN, or infinite |
| `nsz` | The sign of a zero result does not matter |
| `contract` | Fuse with neighboring operations, such as a multiply with an add |
| `reassoc` | Reorder |
| `recip` | Multiply by the reciprocal instead of dividing |
| `approx` | Use a less accurate method |
| `fast` | Short for all of them |

### Conversions

The suffix is the type of the result.

| Operation | Result |
| --- | --- |
| `trunc` | The low bits. `nuw`, `nsw`: poison if the value changes |
| `sext` `zext` | Repeats the sign bit, or fills with zeros. `zext` accepts `nneg`: poison if the sign bit is set |
| `fconvert` | Another float type, rounded once |
| `itof.s` `itof.u` | Integer to float, rounded once |
| `ftoi.s` `ftoi.u` | Float to integer, rounded toward zero. Gives the nearest integer that fits, and 0 for NaN. `inrange`: poison in those cases |
| `ftoi.trap.s` `ftoi.trap.u` | The same, but traps with `conversion` in those cases. Ordered |
| `bitcast` | The same bits as another type of the same size, without pointers. Lane 0 holds the lowest bits |
| `ptr.addr` `ptr.expose` `ptr.fromint` | See [Pointers](#pointers). The integer is as wide as a pointer. `ptr.expose` is ordered |

### Selection and vectors

| Operation | Result |
| --- | --- |
| `select.T cond, a, b` | `a` if the condition is true, else `b`. A vector condition chooses lane by lane |
| `freeze` | See [Poison](#poison) |
| `splat` | Every lane gets the operand |
| `extract` | One lane. Poison if the index is out of range |
| `insert.T vector, element, index` | The vector with one lane replaced. Poison if the index is out of range |
| `shuffle.T a, b, [0, 5, _]` | Picks lanes from both vectors, counted through `a` and then `b`. `_` gives poison. Not for scalable vectors |
| `reduce.op` | Combines all lanes: `add` `mul` `and` `or` `xor` `min.s` `min.u` `max.s` `max.u` `fadd` `fmul` `fmin` `fmax` `fmin.num` `fmax.num`. Floats are combined from lane 0 upward unless `reassoc` is set |
| `vscale` | The `n` of scalable vectors |

### Memory

`align N` states the alignment of the address. Without it, the natural alignment of the type applies. That is the type of one lane for the masked and gathered forms, and 1 for operations without a type.

| Operation | Effect |
| --- | --- |
| `load.T ptr` | Reads a value |
| `store.T value, ptr` | Writes a value |
| `load.masked.T ptr, mask, other` | Reads only the lanes whose mask is set. The rest come from `other`. Each lane must take whole bytes, here and in the next three |
| `store.masked.T value, ptr, mask` | Writes only the lanes whose mask is set |
| `load.gather.T ptrs, mask, other` | Like `load.masked`, with one address for each lane |
| `store.scatter.T value, ptrs, mask` | Like `store.masked`, with one address for each lane. Lanes are written in order |
| `mem.copy to, from, size` | Copies bytes. If the ranges overlap without being equal, the target becomes poison |
| `mem.move to, from, size` | Copies bytes between ranges that may overlap |
| `mem.fill to, byte, size` | Sets bytes |
| `stack.alloc size` | New stack memory, freed when the function returns |
| `stack.save`, `stack.restore ptr` | Frees everything `stack.alloc` made since the matching `stack.save` |
| `lifetime.start slot`, `lifetime.end slot` | The slot becomes live with poison content, or dead. Slots are live when the function starts |
| `prefetch ptr`, `prefetch.write ptr` | A hint, allowed for any address |
| `ptr.add p, index * scale` | Pure. The address plus the wrapped product. `inbounds`: poison unless the result stays inside the allocation or just past its end |
| `tls.addr @name` | The address of a thread-local global in the current thread. Ordered |

Memory is little-endian:

- An integer takes the size its type has in C. Narrower widths are zero-extended, and loading other bits there gives poison. An `i1` is one byte.
- An `f80` reads and writes 10 bytes.
- Vector lanes are packed without gaps, so `<8>i1` is one byte. Only whole bytes that hold lanes are accessed.
- Loading a value with a poison byte gives poison, for vectors only in the lanes that touch it.

`load` accepts `frozen`: poison bytes read as some fixed value, and the others keep theirs. This moves structs with padding.

`load` and `store` accept `volatile`: the access happens exactly as written, and is never added, removed or reordered with other volatile accesses.

### Atomics

Orderings are `relaxed` `acquire` `release` `acqrel` `seqcst`, with the meaning they have in C++. Atomic accesses are for scalar types whose size is a power of two, and are always aligned to that size.

| Operation | Effect |
| --- | --- |
| `atomic.load.T ptr, order` | Reads |
| `atomic.store.T value, ptr, order` | Writes |
| `atomic.rmw.op.T ptr, value, order` | Replaces the value and gives the old one: `exchange` `add` `sub` `and` `nand` `or` `xor` `min.s` `min.u` `max.s` `max.u` `fadd` `fsub` `fmin` `fmax` |
| `atomic.cas.T ptr, expected, new, success, failure` | Writes `new` if the bits equal `expected`. Results: the old value, and whether it wrote. `weak`: may fail for no reason |
| `fence order` | Orders the accesses around it |

### Calls

| Operation | Effect |
| --- | --- |
| `%r = call @f(%a, 1)` | Calls a function |
| `%r = call.indirect fn(ptr, i32) -> i32 at %p(%a, 1)` | Calls through a pointer |

A call has as many results as the signature: `%error, %value = call @parse(%text)`. Extra arguments of a variadic function need a type if they are constants.

### Ending a block

Each block ends with exactly one of these:

| Operation | Effect |
| --- | --- |
| `br next(%a)` | Continues in `next`, giving its parameters |
| `br %cond, yes(%a), no` | Continues in one of two blocks |
| `switch.T %x, other, 0: zero, 1: one(%a)` | Continues in the block of the matching constant, or in the first one |
| `ret %a, %b` | Returns |
| `ret.call @f(%a)`, `ret.call.indirect fn(ptr) at %p(%a)` | Replaces the current function with a call. Uses no stack, however often it repeats. The results and the convention must match, and the stack slots are gone |
| `invoke @f(%a), next(%b), cleanup(%c)` | Calls. If the function returns, `next` gets its results followed by `%b`. If it unwinds, `cleanup` gets the exception pointer followed by `%c` |
| `invoke.indirect fn(ptr) at %p(%a), next, cleanup` | The same through a pointer |
| `unwind %exception` | Leaves the function and unwinds its caller. In a `nounwind` function this traps with `unwind` |
| `trap reason` | Stops the program: `explicit` `overflow` `divideByZero` `conversion` `bounds` `null` `unwind` |
| `unreachable` | Undefined behavior |

A target may carry a relative weight, as in `br %c, hot weight 90, cold weight 10`.

`assume %cond` is an ordinary operation that promises the condition is true.

## Functions

```
fn @name(i32 %a, i8 zext %b) -> i32, i1 nounwind {
slot %buffer 64 align 16
entry:
    ...
}
extern fn @printf(ptr, ...) -> i32
```

The parameters belong to the first block, which cannot be a branch target. Slots are fixed stack memory with poison content at the start, and their names are pointers.

| Before `fn` | Meaning |
| --- | --- |
| nothing | Visible only in this module |
| `export` | Visible to the linker |
| `weak` | Exported, and another definition may replace it |
| `once` | Exported, and the linker keeps one of several equal copies |
| `extern` | Defined elsewhere |
| `hidden`, `protected` | Added to the above: not visible outside the linked file, or visible but not replaceable |

| After the results | Meaning |
| --- | --- |
| `conv(name)` | `auto`, `c`, `sysv` or `win64`. `auto` lets Blitz pick the registers. It is the default for module functions and only works for direct calls. Everything else defaults to `c` |
| `noreturn` | Never returns. The body cannot contain `ret` |
| `nounwind` | Never unwinds |
| `cold`, `inline`, `noinline` | Optimizer hints |
| `section("name")`, `align N` | Placement |

| After a parameter type | Meaning |
| --- | --- |
| `sext`, `zext` | The caller extends the value as the C convention requires |
| `sret(size, align)` | Points to space for a result returned in memory |
| `byval(size, align)` | Points to a struct that the convention passes by value |
| `nonnull` | Poison if the argument is null |

### Wide types in C signatures

With the conventions of C, values that C also has go where its compilers expect them:

| Type | C type | Place on x86-64 Linux |
| --- | --- | --- |
| `i65` to `i128` | `__int128`, `_BitInt` | Two general registers, or the stack if fewer are left |
| Wider integers | `_BitInt` | The stack, and results in memory |
| `f16` `bf16` `f128` | `_Float16` `__bf16` `__float128` | One vector register |
| `f80` | `long double` | The stack, and results in an x87 register |
| Vectors of 8 and 16 bytes | `__m64`, `__m128` | One vector register |
| Vectors of 32 and 64 bytes | `__m256`, `__m512` | The stack, and results in memory. C does the same for programs that do not require larger registers |

The lanes of all other vectors travel as if they were separate values. If the results need more than eight registers of a kind, they are returned in memory.

## Globals

```
export const @primes align 4 { i32 2, i32 3, i32 5 }
var @buffer align 16 { zero 4096 }
const @greeting { bytes "hello\n\00" }
const @table align 8 { ptr @primes, ptr @buffer + 16 }
var threadlocal @depth align 4 { i32 0 }
extern var @environ
```

`const` memory cannot be written. The content is a list of items without automatic padding. The printer writes plain data as `bytes`, because a global stores only its bytes and the addresses in it. In text, `\n` `\t` `\r` `\"` `\\` and two hexadecimal digits such as `\00` are escapes.

## Floating operations

The builder puts every operation in a block, so the fast code generator can run through a function once. The optimizer takes pure operations out of their blocks. Such an operation is available wherever all its operands are, which makes merging duplicates and moving code trivial. Before code generation, every operation gets a block again.

In text, floating operations stand before the first block:

```
fn @twice(i64 %a) -> i64 {
floating:
    %b = add.i64 %a, %a
entry:
    ret %b
}
```

## What the code generator does not support yet

It reports an error for these:

- `invoke`, `unwind` and other unwinding
- The convention `win64`
- Atomic accesses to integers wider than 64 bits, and to floats other than `f32` and `f64`
- Tail calls that need more stack space for arguments than the function itself got, or that pass structs or 16-byte values on the stack
- Masked accesses outside of the normal address space
- Values that C passes in memory as extra arguments of a variadic function

Scalable vectors have a `vscale` of 1 for now. A processor instruction that is missing, such as for `f128` or dividing 128-bit integers, becomes a call to a small library that Blitz compiles into the object. So programs need no other library for them.

## Planned additions

These arrive with the milestone that first needs them:

| Addition | Milestone |
| --- | --- |
| Reading variable arguments, inline assembly, indirect branches | HIL |
| Debug locations and variables | ELF linker |
| Alias tags, profile counts, loop hints | Optimizer core |
| Interleaving and other scalable shuffles | Vectorization |
| Coroutines, garbage-collector safepoints, atomic wait and notify | Frontend features |

## Comments and names

`//` starts a comment. Names contain letters, digits, `_`, `.` and `$`, and cannot start with a digit. Other global names are quoted: `@"operator new"`. Blocks without a name are written `.1`, `.2` and so on. Line breaks have no meaning.
