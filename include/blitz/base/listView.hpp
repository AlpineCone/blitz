#pragma once

#include <initializer_list>
#include <span>

namespace blitz
{

// A list of values that belongs to the caller. Unlike a span, it also accepts `{1, 2, 3}`. Only
// parameters may have this type, because such a list ends with the call.
template <typename T>
class ListView : public std::span<const T>
{
public:
    ListView() = default;

    // NOLINTNEXTLINE(google-explicit-constructor): it stands for the list.
    ListView(std::initializer_list<T> items) : std::span<const T>(items.begin(), items.size()) {}

    template <typename List>
        requires std::convertible_to<const List&, std::span<const T>>
    // NOLINTNEXTLINE(google-explicit-constructor): it stands for the list.
    ListView(const List& items) : std::span<const T>(items)
    {}
};

} // namespace blitz
