#include "blitz/base/stringInterner.hpp"
#include "support/test.hpp"

#include <format>

namespace blitz::testing
{
namespace
{

const TestCase Interning("StringInterner: gives equal text one handle", [](Test& test)
{
    StringInterner names;
    const Name main = names.intern("main");
    const std::string_view text = names.text(main);
    for (int index = 0; index < 5000; ++index)
    {
        names.intern(std::format("name{}", index));
    }
    test.expect(names.intern("main") == main);
    test.expect(names.find("main") == main);
    test.expect(names.find("name4999").isValid());
    test.expect(!names.find("missing").isValid());
    test.expectEqual(names.size(), 5001U);
    test.expectEqual(text, "main", "text must stay valid");
    test.expectEqual(text.data()[text.size()], '\0');
    test.expectEqual(names.text(names.intern("")), "");
});

} // namespace
} // namespace blitz::testing
