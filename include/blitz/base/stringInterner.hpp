#pragma once

#include "blitz/base/arena.hpp"
#include "blitz/base/handle.hpp"
#include "blitz/base/hashMap.hpp"
#include "blitz/base/smallVector.hpp"

#include <cstddef>
#include <string_view>

namespace blitz
{

// A name stored once. Two names are equal exactly when their handles are equal.
using Name = Handle<struct NameTag>;

class StringInterner
{
public:
    explicit StringInterner(Allocator& allocator = systemAllocator())
        : storage(allocator), texts(allocator), index(allocator)
    {}

    Name intern(std::string_view text);
    // Returns an invalid handle when the text was never interned.
    [[nodiscard]] Name find(std::string_view text) const;

    // The text stays valid as long as the interner. It is followed by a zero byte.
    [[nodiscard]] std::string_view text(Name name) const { return texts[name.index()]; }

    [[nodiscard]] std::size_t size() const { return texts.size(); }

private:
    Arena storage;
    SmallVector<std::string_view, 0> texts;
    HashIndex index;
};

} // namespace blitz
