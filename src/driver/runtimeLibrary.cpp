#include "driver/runtimeLibrary.hpp"

namespace blitz
{

const std::string_view LinuxLibrary = R"(
extern fn @__blitz_syscall(i64, i64, i64, i64, i64, i64, i64) -> i64

// Writes everything to the standard output, or stops at an error.
fn @writeAll(ptr %data, i64 %size) {
entry:
    %empty = cmp.eq.i64 %size, 0
    br %empty, done, loop(%data, %size)
loop(ptr %position, i64 %left):
    %address = ptr.expose.i64 %position
    %written = call @__blitz_syscall(1, 1, %address, %left, 0, 0, 0)
    %failed = cmp.le.s.i64 %written, 0
    br %failed, done, next
next:
    %following = ptr.add %position, %written
    %rest = sub.i64 %left, %written
    %finished = cmp.eq.i64 %rest, 0
    br %finished, done, loop(%following, %rest)
done:
    ret
}

weak fn @putchar(i32 %code) -> i32 {
slot %byte 1
entry:
    %low = trunc.i8 %code
    store.i8 %low, %byte
    call @writeAll(%byte, 1)
    %result = zext.i32 %low
    ret %result
}

weak fn @strlen(ptr %text) -> i64 {
entry:
    br loop(0)
loop(i64 %length):
    %place = ptr.add %text, %length
    %byte = load.i8 %place
    %next = add.i64 %length, 1
    %atEnd = cmp.eq.i8 %byte, 0
    br %atEnd, done, loop(%next)
done:
    ret %length
}

const @newline { bytes "\n" }

weak fn @puts(ptr %text) -> i32 {
entry:
    %length = call @strlen(%text)
    call @writeAll(%text, %length)
    call @writeAll(@newline, 1)
    ret 0
}

weak fn @memcpy(ptr %to, ptr %from, i64 %size) -> ptr {
entry:
    mem.copy %to, %from, %size
    ret %to
}

weak fn @memmove(ptr %to, ptr %from, i64 %size) -> ptr {
entry:
    mem.move %to, %from, %size
    ret %to
}

weak fn @memset(ptr %to, i32 %value, i64 %size) -> ptr {
entry:
    %byte = trunc.i8 %value
    mem.fill %to, %byte, %size
    ret %to
}

weak fn @exit(i32 %code) noreturn {
entry:
    %wide = sext.i64 %code
    %result = call @__blitz_syscall(231, %wide, 0, 0, 0, 0, 0)
    trap explicit
}

weak fn @abort() noreturn {
entry:
    trap explicit
}

// Memory comes in blocks whose size is a power of two. The 16 bytes in front of a block hold
// the logarithm of its size. Freed blocks form one list for each size.
var @freeBlocks align 8 { zero 512 }
var @spaceStart align 8 { ptr null }
var @spaceLeft align 8 { i64 0 }

weak fn @malloc(i64 %size) -> ptr {
entry:
    %tooLarge = cmp.gt.u.i64 %size, 0x3fffffffffff
    br %tooLarge, failed, small
small:
    %larger = max.u.i64 %size, 16
    %last = sub.i64 %larger, 1
    %zeros = clz.i64 %last
    %log = sub.i64 64, %zeros
    %list = ptr.add @freeBlocks, %log * 8
    %first = load.ptr %list
    %none = cmp.eq.ptr %first, null
    br %none, fresh, reuse
reuse:
    %second = load.ptr %first
    store.ptr %second, %list
    ret %first
fresh:
    %block = shl.i64 1, %log
    %whole = add.i64 %block, 16
    %left = load.i64 @spaceLeft
    %fits = cmp.le.u.i64 %whole, %left
    %start = load.ptr @spaceStart
    br %fits, cut(%start, %left), grow
grow:
    // Asks the system for at least a megabyte of zeroed memory.
    %wanted = max.u.i64 %whole, 0x100000
    %rounded = add.i64 %wanted, 4095
    %pages = and.i64 %rounded, -4096
    %address = call @__blitz_syscall(9, 0, %pages, 3, 0x22, -1, 0)
    %isError = cmp.ge.u.i64 %address, -4095
    %space = ptr.fromint.ptr %address
    br %isError, failed, cut(%space, %pages)
cut(ptr %from, i64 %available):
    %rest = sub.i64 %available, %whole
    %end = ptr.add %from, %whole
    store.ptr %end, @spaceStart
    store.i64 %rest, @spaceLeft
    store.i64 %log, %from
    %result = ptr.add %from, 16
    ret %result
failed:
    ret null
}

weak fn @free(ptr %block) {
entry:
    %none = cmp.eq.ptr %block, null
    br %none, done, some
some:
    %header = ptr.add %block, -16
    %log = load.i64 %header
    %list = ptr.add @freeBlocks, %log * 8
    %first = load.ptr %list
    store.ptr %first, %block
    store.ptr %block, %list
    br done
done:
    ret
}
)";

} // namespace blitz
