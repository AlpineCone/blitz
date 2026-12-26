# HIL

HIL is the language that frontends produce. It looks like C, but every type reads from left to right, and nothing depends on hidden conversions. This page defines its text form and its meaning. The C++ builder in `blitz/hil/builder.hpp` makes the same things without text.

```
module config;

error ParseError { Empty, BadDigit, TooLarge }

export ParseError!u32 parseNumber([]const u8 input) {
    if (input.len == 0) {
        return ParseError.Empty;
    }
    u32 value = 0;
    for (u8 c in input) {
        if (c < '0' || c > '9') {
            return ParseError.BadDigit;
        }
        (u32 next, bool overflowed) = @overflowing(value * 10 + (c - '0') as u32);
        if (overflowed) {
            return ParseError.TooLarge;
        }
        value = next;
    }
    return value;
}
```

## Text

Comments start with `//` and end with the line. Names consist of letters, digits and `_`, and do not start with a digit. Any other name, and one that is a word of the language, stands in backquotes: `` `error` ``. A file may start with `module name;`. Its declarations can come in any order.

| Literal | Examples |
| --- | --- |
| Integers | `42` `0xff` `0b1010` `0o17` `1_000_000` `'a'` `'\n'` |
| Floats | `1.5` `2.5e-3` `0x1.8p3` |
| Others | `true` `false` `null` `"text"` |

`uninit` is any value, and stands wherever the type is known. `{}` is zero.

Inside quotes, `\n` `\t` `\r` `\0` `\'` `\"` `\\` and `\x41` are escapes. A text literal has the type `*const [N]u8`. A zero byte that `N` does not count follows it, so C functions can read it.

Number literals have no type of their own. They take the type that their place asks for, and it is an error if the value does not fit. Calculations with only literals happen exactly. In `good ? 1 : 2` and `-(good ? 1 : 2)`, the numbers take the type that the place asks for too.

## Types

| Type | Meaning |
| --- | --- |
| `u8` `i32` `u5` `i128` | Integers of any width from 1 to 65535 bits |
| `usize` `isize` | Integers as wide as a pointer |
| `bf16` `f16` `f32` `f64` `f80` `f128` | Floats |
| `bool` | `true` or `false`. One byte in memory |
| `void` | No value |
| `never` | The type of what does not return |
| `*T` | A pointer, never null |
| `?*T` | A pointer that may be null |
| `*const T` `*align(16) T` | A pointer that cannot write, or to memory with another alignment |
| `[]T` `[]const T` | A slice: a pointer `.ptr` and a length `.len` |
| `[4]T` | An array. Its length is a constant expression |
| `<4>f32` | A vector |
| `(i32, bool)` | A tuple. Its members are `.0`, `.1` and so on |
| `E!T` | An error of the set `E`, or a value |
| `fn(i32, *u8) i64` | A pointer to a function |
| `raw[16]` | Bytes that can hold anything |

### Named types

```
struct Point { f32 x; f32 y; }
packed struct Header { u4 version; u4 length; u16 size; }
reorder struct Entry { u8 kind; u64 value; u8 flags; }
align(64) struct Counter { align(16) u64 value; }
union Bits { u32 whole; [4]u8 bytes; }
enum Color { red, green = 5, blue }
enum Level : u8 { low, high }
error ParseError { Empty, BadDigit }
variant Shape { f32 circle; (f32, f32) rectangle; void empty; }
```

A struct has the layout of C, unless `packed` removes all padding or `reorder` lets Blitz sort the fields. A packed struct stores a `u4` in exactly four bits. Its fields that do not fill whole bytes have no address. The integer behind an enum is `i32` unless the enum names another.

C sees the other types like this:

| Type | In C |
| --- | --- |
| `[]T` | A struct of the pointer and the length |
| `(A, B)` | A struct of the members |
| `E!T` | A struct of a 32-bit number and the value. The number is 0 for a value, or the position of the error in its set, starting at 1 |
| A variant | A struct of a number and a union. The number is the position of the case, starting at 0, in 8 bits, or in 16 for more than 256 cases |

## Declarations

```
const u32 limit = 4 * 1024;
u32 counter = 0;
threadlocal u32 depth;
export const [3]u8 table = {1, 2, 3};

i32 add(i32 a, i32 b) { return a + b; }
export void start() { }
extern "C" i32 printf(*const u8 format, ...);
extern "C" i32 errorCount;
```

| Prefix | Meaning |
| --- | --- |
| nothing | Visible only in this module |
| `export` | Visible to the linker |
| `weak` | Exported, and another definition may replace it |
| `once` | Exported, and the linker keeps one of several equal copies |
| `extern "C"` | Defined elsewhere |
| `hidden` | Added to the above: not visible outside the linked file |
| `threadlocal` | Every thread has its own copy |

Attributes stand in front of a declaration: `@cold`, `@inline`, `@noinline`, `@section("name")` and `@align(64)`.

Exported and external functions, and all functions whose address is taken, follow the C calling convention of the target. The rest use what is quickest.

A global without an initial value is zero. The initial value of a global or constant is computed at compile time by the interpreter, so it may call functions. This has a step limit. Pointers to globals and functions are allowed in it.

## Statements

| Statement | Meaning |
| --- | --- |
| `i32 x = 1;` | A variable |
| `const i32 x = 1;` | A variable that cannot change |
| `i32 x;` | A variable that must get a value before it is used. The compiler checks this |
| `i32 x = uninit;` | The same without the check. Reading it too early gives a useless value |
| `(u32 a, bool b) = f();` | Takes a tuple apart |
| `x = 1;` `x += 1;` | Assignment, also with `-=` `*=` `/=` `%=` `&=` `\|=` `^=` `<<=` `>>=` |
| `if (c) { } else { }` | |
| `while (c) { }` | |
| `for (i32 i = 0; i < n; i += 1) { }` | The loop of C |
| `for (T v in slice) { }` | For each element of an array or slice. `for (T v, usize i in slice)` also counts |
| `for (T i in a..b) { }` | From `a` up to, but not including, `b` |
| `switch (x) { case 1, 2: ... case 5..9: ... else: ... }` | Has to cover every value. A case only continues into the next after `fallthrough;`. `5..9` includes 9 |
| `match (v) { circle(r) => ...; empty => ...; }` | Chooses by the case of a variant. A missing case is an error unless there is `else` |
| `break;` `continue;` | `break outer;` leaves the loop that has the label `outer:` in front |
| `return x;` | |
| `defer f();` | Runs when the block around it is left, in whichever way. The last one runs first |
| `{ }` | A block. Its variables end with it |

Conditions must be `bool`. A variable can have the name of a function or a global variable, and hides it. It cannot have the name of a type or of another variable that is visible. The variables of a loop over elements or a range, and those that a condition or a `match` declares, cannot change.

Two conditions declare variables for the code that runs when they hold:

```
if (pointer is *Node node) { }          // not null
while (shape is circle(radius)) { }     // this case of the variant
```

They also hold for the right side of `&&`.

## Expressions

From the strongest to the weakest:

| Operators | Notes |
| --- | --- |
| `f(x)` `a[i]` `a[i..j]` `p.*` `s.x` | |
| `-x` `!x` `~x` `&x` `try x` | |
| `x as T` | |
| `*` `/` `%` | |
| `+` `-` | |
| `<<` `>>` | |
| `&` | Stronger than comparisons, unlike in C |
| `^` | |
| `\|` | |
| `==` `!=` `<` `<=` `>` `>=` `is` | Cannot be chained |
| `&&` | |
| `\|\|` | |
| `c ? a : b` `x catch y` | |

Operands are evaluated from left to right.

- Both sides of an arithmetic operator need the same type. Integers wrap around.
- Division rounds toward zero. It traps for a zero divisor, and when the result does not fit.
- `>>` repeats the sign bit of signed integers. The amount of a shift is taken modulo the width. It has the type of the left side, or any unsigned type.
- `p + n` and `p - n` move a pointer by `n` elements, and `p[n]` accesses one. Nothing checks these.
- `p[i..j]` makes a slice from a pointer, and needs an end.
- `a[i]` and `a[i..j]` on arrays and slices trap if the index is out of bounds. `a[i..]` and `a[..]` leave out an end. An index can have any integer type.
- `p.x` also works if `p` is a pointer to a struct, and `p[i]` if it is a pointer to an array.
- `&x` is a pointer to a variable, global, field or element. A function name without a call is a pointer to the function.
- `Point{1, 2}`, `Point{.x = 1, .y = 2}` and `[3]u8{1, 2, 3}` make values. Fields that are not named are zero. Where the type is known, `{1, 2}` is enough.
- `Color.red`, `ParseError.Empty` and `Shape.circle(2.0)` name cases. Where the type is known, `.red` is enough.

### Conversions

These happen on their own, because they never lose anything:

- `*T` to `?*T`, and adding `const` to what a pointer or slice points to
- `*[N]T` to `[]T` and to `*T`
- a value or an error to `E!T`
- `never` to every type

`x as T` keeps the value, and traps if it cannot:

- between integers, and from `bool` to an integer
- from integers to floats and between floats, rounded to the nearest value
- from floats to integers, rounded toward zero
- from enums to integers. The other way traps if no enumerator has the value
- from `?*T` to `*T`, which traps for null

Everything else has a name: `@truncate(T, x)` keeps the low bits, `@bitCast(T, x)` keeps all bits, `@pointerCast(T, p)` changes what a pointer points to, and `@toAddress(p)` and `@fromAddress(T, n)` convert between pointers and `usize`.

### Errors

`try x` gives the value of `x`, or returns its error from the function. The function must return a result with the same error set. `x catch y` gives `y` if `x` is an error, where `y` may also leave: `x catch return`. `x catch ParseError e { ... }` runs a block that must not end normally, or `x catch ParseError e y` uses the error in `y`.

### Overflow

These change the arithmetic operators `+` `-` `*` inside them, but not in the arguments of calls:

| Form | Overflow |
| --- | --- |
| `@checked(a + b)` | Traps |
| `@saturating(a + b)` | Gives the nearest value |
| `@overflowing(a + b)` | Gives a tuple of the wrapped result and whether anything overflowed |
| `@nowrap(a + b)` | Never happens, and the optimizer may rely on it. Also drops the checks of divisions and `as`, and shift amounts are in range |
| `@unchecked(a[i])` | Not about overflow: drops bounds checks |

### Built-in operations

| Operation | Meaning |
| --- | --- |
| `@sizeOf(T)` `@alignOf(T)` `@offsetOf(T, field)` | Constants of any integer type |
| `@min(a, b)` `@max(a, b)` `@abs(x)` | For integers and floats. A number wins over NaN |
| `@popCount(x)` `@leadingZeros(x)` `@trailingZeros(x)` `@byteSwap(x)` `@bitReverse(x)` | For integers |
| `@rotateLeft(x, n)` `@rotateRight(x, n)` | |
| `@multiplyHigh(a, b)` | The upper half of the full product |
| `@addCarry(a, b, c)` `@subtractBorrow(a, b, c)` | A tuple of the result and the new carry |
| `@sqrt(x)` `@fma(a, b, c)` `@copySign(x, y)` | For floats |
| `@floor(x)` `@ceil(x)` `@truncateFraction(x)` `@round(x)` | Rounds to a whole number. `@round` picks the even one of two equally near |
| `@isNan(x)` | |
| `@memoryCopy(to, from, n)` `@memoryMove(to, from, n)` `@memoryFill(to, byte, n)` | `n` counts bytes |
| `@volatileLoad(p)` `@volatileStore(p, x)` | |
| `@atomicLoad(p, .order)` `@atomicStore(p, x, .order)` | The orders are `relaxed` `acquire` `release` `acquireRelease` `sequential` |
| `@atomicAdd(p, x, .order)`, same for `Sub` `And` `Or` `Xor` `Min` `Max` `Exchange` | Gives the old value |
| `@atomicCompareExchange(p, old, new, .order, .order)` | A tuple of the old value and whether it wrote |
| `@fence(.order)` | |
| `@prefetch(p)` | |
| `@assume(c)` `@unreachable()` | Promises. Breaking one is undefined behavior |
| `@trap()` | Stops the program |
| `@stackAllocate(n)` | `n` bytes until the function returns, as `*align(16) u8` |

## Undefined behavior

The rules of [LIL](lil.md#undefined-behavior) apply. In HIL, only these can break them: pointers to memory that no longer exists, data races, and the operations that drop a check or make a promise.

## Limits

A file can be up to 4 GiB. Parentheses, blocks and types can be nested 1000 levels deep, and the longest chain of operations in one expression, or of `else if`, can have 4000 parts.

## Not supported yet

| Feature | Milestone |
| --- | --- |
| `safe`, `own`, `ref`, `mut`, `move` | Memory safety |
| `coro`, `yield` | Optimizer |
| `asm`, `@versions` | Blitz assembly |
| `goto` | When a frontend needs it |

These words are reserved, so programs cannot use them as names.
