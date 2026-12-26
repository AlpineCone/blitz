// Damages object files, archives and shared libraries at random. The linker must reject them or
// make some file, but never crash.

#include "base/mappedFile.hpp"
#include "blitz/link/link.hpp"
#include "support/test.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace blitz::testing
{
namespace
{

using Bytes = std::vector<std::uint8_t>;

// The files that the build made for this test, separated by `|`.
std::vector<Bytes> readInputs(Test& test)
{
    std::vector<Bytes> files;
    std::string_view paths = BLITZ_TEST_OBJECTS;
    while (!paths.empty())
    {
        const std::size_t end = std::min(paths.find('|'), paths.size());
        const std::optional<MappedFile> file = MappedFile::open(std::string(paths.substr(0, end)));
        test.expect(file.has_value(), "an input is there");
        if (file)
        {
            files.emplace_back(file->bytes().begin(), file->bytes().end());
        }
        paths.remove_prefix(std::min(end + 1, paths.size()));
    }
    return files;
}

// Changes a few numbers of any size. Most interesting ones are near the start and the end,
// where the headers are.
void damage(Random& random, Bytes& file)
{
    for (std::uint64_t left = 1 + random.below(3); left != 0; --left)
    {
        const std::size_t size = std::size_t{1} << random.below(4);
        const std::size_t range =
            random.below(2) == 0 ? file.size() : std::min<std::size_t>(file.size(), 4096);
        std::size_t offset = random.below(range) / size * size;
        offset = random.below(2) == 0 ? offset : file.size() - 1 - offset;
        const std::uint64_t number = random.below(4) == 0   ? random.next()
                                     : random.below(2) == 0 ? random.below(64)
                                                            : ~random.below(64);
        for (std::size_t index = 0; index < size && offset + index < file.size(); ++index)
        {
            file[offset + index] = static_cast<std::uint8_t>(number >> (8 * index));
        }
    }
    if (random.below(16) == 0)
    {
        file.resize(random.below(file.size()));
    }
}

const TestCase DamagedFiles("Link: damaged files never crash", [](Test& test)
{
    constexpr int rounds = 1000;
    Random random(5);
    const std::vector<Bytes> files = readInputs(test);
    int fineCount = 0;
    for (int round = 0; round < rounds; ++round)
    {
        std::vector<Bytes> copies = files;
        damage(random, copies[random.below(copies.size())]);
        std::vector<link::LinkInput> inputs;
        inputs.reserve(copies.size());
        for (std::size_t index = 0; index < copies.size(); ++index)
        {
            inputs.push_back({.name = std::format("file {}", index), .content = copies[index]});
        }
        const auto kind = static_cast<link::OutputKind>(random.below(3));
        const link::LinkOptions options{.output = kind,
                                        .entry = "main",
                                        .interpreter = "/lib/loader",
                                        .strip = static_cast<link::StripKind>(random.below(4)),
                                        .dropsUnused = random.below(2) == 0,
                                        .exportsAll = random.below(2) == 0,
                                        .allowsUndefined = random.below(4) != 0,
                                        .allowsRepeated = random.below(2) == 0,
                                        .hasBuildId = random.below(2) == 0,
                                        .largestFile = std::uint64_t{1} << 26};
        Diagnostics diagnostics;
        const auto file = link::link(inputs, options, diagnostics);
        test.expect(file.has_value() != diagnostics.hasErrors(), "every failure reports an error");
        fineCount += file.has_value() ? 1 : 0;
    }
    test.expect(fineCount > rounds / 20, std::format("only {} files were made", fineCount));
});

} // namespace
} // namespace blitz::testing
