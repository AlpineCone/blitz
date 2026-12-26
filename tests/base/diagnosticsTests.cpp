#include "blitz/base/diagnostics.hpp"
#include "blitz/base/threadPool.hpp"
#include "support/test.hpp"

#include <format>

namespace blitz::testing
{
namespace
{

const TestCase Formatting("Diagnostics: show the source line", [](Test& test)
{
    SourceManager sources;
    const SourceFile file = sources.addFile("demo.hil", "module demo;\r\n\ti32 x = y;\nlast");
    const Diagnostic diagnostic{.severity = Severity::Error,
                                .location = {file, 23, 1},
                                .message = "'y' is not declared",
                                .notes = {{{file, 7, 4}, "while reading this module"}}};
    test.expectEqual(formatDiagnostic(diagnostic, sources),
                     "demo.hil:2:10: error: 'y' is not declared\n"
                     "    2 | \ti32 x = y;\n"
                     "      | \t        ^\n"
                     "demo.hil:1:8: note: while reading this module\n"
                     "    1 | module demo;\n"
                     "      |        ^~~~\n");
    test.expectEqual(formatDiagnostic({.message = "no input files"}, sources),
                     "error: no input files\n");

    const LineColumn end = sources.lineColumn({file, 30, 0});
    test.expectEqual(end.line, 3U);
    test.expectEqual(end.column, 5U);
});

const TestCase Order("Diagnostics: order does not depend on threads", [](Test& test)
{
    ThreadPool pool(3);
    const auto collect = [&]
    {
        Diagnostics diagnostics;
        parallelFor(pool, 200, [&](std::size_t index)
        {
            const auto offset = static_cast<std::uint32_t>(index % 50);
            diagnostics.error({SourceFile{0}, offset, 1}, std::format("message {}", index));
        });
        test.expectEqual(diagnostics.errorCount(), 200U);
        std::string all;
        for (const Diagnostic& diagnostic : diagnostics.take())
        {
            all += diagnostic.message + "\n";
        }
        test.expect(!diagnostics.hasErrors());
        return all;
    };
    const std::string first = collect();
    for (int round = 0; round < 5; ++round)
    {
        test.expect(collect() == first);
    }
});

} // namespace
} // namespace blitz::testing
