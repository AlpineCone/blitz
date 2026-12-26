#include "blitz/base/stringInterner.hpp"

#include <algorithm>
#include <cstdint>

namespace blitz
{

Name StringInterner::find(std::string_view text) const
{
    const std::uint32_t position = index.find(hashValue(text), [&](std::uint32_t candidate)
    { return texts[candidate] == text; });
    return position == HashIndex::notFound ? Name{} : Name{position};
}

Name StringInterner::intern(std::string_view text)
{
    if (const Name existing = find(text); existing.isValid())
    {
        return existing;
    }
    const std::span<char> copy = storage.createArray<char>(text.size() + 1);
    std::ranges::copy(text, copy.begin());

    const Name name{texts.size()};
    texts.push(std::string_view(copy.data(), text.size()));
    index.insert(hashValue(text), name.index(),
                 [&](std::uint32_t position) { return hashValue(texts[position]); });
    return name;
}

} // namespace blitz
