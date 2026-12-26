#pragma once

#include "blitz/base/diagnostics.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::link
{

// Collects errors from any thread. They are reported in an order that does not depend on the
// threads.
class Problems
{
public:
    // Errors about input files are ordered by the number of the file and the position in it.
    void add(std::uint32_t file, std::uint64_t position, std::string message);

    void add(std::string message) { add(~std::uint32_t{0}, 0, std::move(message)); }

    // Something at this place refers to a symbol that nothing defines. Reported once for each
    // symbol.
    void addMissing(std::string_view symbol, std::uint32_t file, std::uint64_t position,
                    std::string user);

    [[nodiscard]] bool any() const { return hasAny.load(std::memory_order_relaxed); }

    void report(Diagnostics& diagnostics);

private:
    struct Problem
    {
        std::uint32_t file;
        std::uint64_t position;
        std::string message;

        friend auto operator<=>(const Problem&, const Problem&) = default;
    };

    struct Missing
    {
        std::uint32_t file;
        std::uint64_t position;
        std::string user;
    };

    std::mutex mutex;
    std::vector<Problem> problems;
    std::map<std::string, Missing, std::less<>> missing; // The first use of each.
    std::atomic<bool> hasAny = false;
};

} // namespace blitz::link
