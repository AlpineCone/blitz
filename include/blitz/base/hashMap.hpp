#pragma once

#include "blitz/base/hash.hpp"
#include "blitz/base/smallVector.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace blitz
{

// Finds items by hash in a table owned by someone else. The table stores only positions,
// so callers can keep the items in whatever form suits them.
class HashIndex
{
public:
    static constexpr std::uint32_t notFound = 0xffffffff;

    explicit HashIndex(Allocator& allocator = systemAllocator()) : slots(allocator) {}

    // `isMatch(position)` decides whether an item with the right hash is the wanted one.
    template <typename Match>
    [[nodiscard]] std::uint32_t find(std::uint64_t hash, Match&& isMatch) const
    {
        if (slots.empty())
        {
            return notFound;
        }
        const std::size_t mask = slots.size() - 1;
        for (std::size_t slot = hash & mask;; slot = (slot + 1) & mask)
        {
            const Slot& entry = slots[slot];
            if (entry.position == notFound)
            {
                return notFound;
            }
            if (entry.tag == tagOf(hash) && isMatch(entry.position))
            {
                return entry.position;
            }
        }
    }

    // The item must not be present yet. `hashAt(position)` gives the hash of an earlier item.
    template <typename HashAt>
    void insert(std::uint64_t hash, std::uint32_t position, HashAt&& hashAt)
    {
        if ((used + 1) * 4 > slots.size() * 3)
        {
            rebuild(slots.empty() ? 16 : slots.size() * 2, hashAt);
        }
        place(hash, position);
        ++used;
    }

    // Removes the slot for `position` and closes the gap so that later searches still work.
    template <typename HashAt>
    void erase(std::uint64_t hash, std::uint32_t position, HashAt&& hashAt)
    {
        const std::size_t mask = slots.size() - 1;
        std::size_t hole = slotOf(hash, position);
        for (std::size_t next = (hole + 1) & mask; slots[next].position != notFound;
             next = (next + 1) & mask)
        {
            const std::size_t home = hashAt(slots[next].position) & mask;
            if (((next - home) & mask) >= ((next - hole) & mask))
            {
                slots[hole] = slots[next];
                hole = next;
            }
        }
        slots[hole] = {};
        --used;
    }

    void changePosition(std::uint64_t hash, std::uint32_t from, std::uint32_t to)
    {
        slots[slotOf(hash, from)].position = to;
    }

    void clear()
    {
        std::ranges::fill(slots, Slot{});
        used = 0;
    }

private:
    struct Slot
    {
        std::uint32_t position = notFound;
        std::uint32_t tag = 0;
    };

    static std::uint32_t tagOf(std::uint64_t hash)
    {
        return static_cast<std::uint32_t>(hash >> 32);
    }

    [[nodiscard]] std::size_t slotOf(std::uint64_t hash, std::uint32_t position) const
    {
        const std::size_t mask = slots.size() - 1;
        std::size_t slot = hash & mask;
        while (slots[slot].position != position)
        {
            check(slots[slot].position != notFound, "item is missing from its hash index");
            slot = (slot + 1) & mask;
        }
        return slot;
    }

    void place(std::uint64_t hash, std::uint32_t position)
    {
        const std::size_t mask = slots.size() - 1;
        std::size_t slot = hash & mask;
        while (slots[slot].position != notFound)
        {
            slot = (slot + 1) & mask;
        }
        slots[slot] = {.position = position, .tag = tagOf(hash)};
    }

    template <typename HashAt>
    void rebuild(std::size_t slotCount, HashAt&& hashAt)
    {
        const SmallVector<Slot, 0> old = std::move(slots);
        slots.resize(slotCount);
        for (const Slot& entry : old)
        {
            if (entry.position != notFound)
            {
                place(hashAt(entry.position), entry.position);
            }
        }
    }

    SmallVector<Slot, 0> slots; // The size is zero or a power of two.
    std::size_t used = 0;
};

// A hash map that iterates in insertion order, so results never depend on hash values.
// Erasing moves the last entry into the gap. Keys need `hashValue` and `==`.
template <typename Key, typename Value>
class HashMap
{
public:
    struct Entry
    {
        Key key;
        Value value;
    };

    explicit HashMap(Allocator& allocator = systemAllocator())
        : entries(allocator), index(allocator)
    {}

    [[nodiscard]] std::size_t size() const { return entries.size(); }

    [[nodiscard]] bool empty() const { return entries.empty(); }

    [[nodiscard]] auto begin() const { return entries.begin(); }

    [[nodiscard]] auto end() const { return entries.end(); }

    // Pointers stay valid until the map changes.
    [[nodiscard]] Value* find(const Key& key)
    {
        const std::uint32_t position = positionOf(key);
        return position == HashIndex::notFound ? nullptr : &entries[position].value;
    }

    [[nodiscard]] const Value* find(const Key& key) const
    {
        const std::uint32_t position = positionOf(key);
        return position == HashIndex::notFound ? nullptr : &entries[position].value;
    }

    [[nodiscard]] bool contains(const Key& key) const { return find(key) != nullptr; }

    struct InsertResult
    {
        Value& value;
        bool inserted;
    };

    // Keeps the existing value when the key is already present.
    InsertResult insert(Key key, Value value)
    {
        if (Value* existing = find(key))
        {
            return {*existing, false};
        }
        const std::uint64_t hash = hashValue(key);
        const auto position = static_cast<std::uint32_t>(entries.size());
        entries.push(Entry{std::move(key), std::move(value)});
        index.insert(hash, position, hashAt());
        return {entries.back().value, true};
    }

    Value& operator[](const Key& key)
    {
        Value* existing = find(key);
        return existing != nullptr ? *existing : insert(key, Value{}).value;
    }

    bool erase(const Key& key)
    {
        const std::uint32_t position = positionOf(key);
        if (position == HashIndex::notFound)
        {
            return false;
        }
        index.erase(hashValue(key), position, hashAt());
        const auto last = static_cast<std::uint32_t>(entries.size() - 1);
        if (position != last)
        {
            index.changePosition(hashValue(entries[last].key), last, position);
            entries[position] = std::move(entries[last]);
        }
        entries.truncate(last);
        return true;
    }

    void clear()
    {
        entries.clear();
        index.clear();
    }

private:
    [[nodiscard]] std::uint32_t positionOf(const Key& key) const
    {
        return index.find(hashValue(key),
                          [&](std::uint32_t position) { return entries[position].key == key; });
    }

    [[nodiscard]] auto hashAt() const
    {
        return [this](std::uint32_t position) { return hashValue(entries[position].key); };
    }

    SmallVector<Entry, 0> entries;
    HashIndex index;
};

} // namespace blitz
