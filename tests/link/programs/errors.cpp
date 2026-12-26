#include "parts.h"

#include <stdexcept>
#include <string>
#include <vector>

namespace
{

struct Shape
{
    virtual ~Shape() = default;
    [[nodiscard]] virtual int corners() const = 0;
};

struct Square final : Shape
{
    [[nodiscard]] int corners() const override { return 4; }
};

struct Counter
{
    explicit Counter(int& number) : count(number) { ++count; }

    ~Counter() { --count; }

    int& count;
};

int fail(int depth, int& living)
{
    const Counter counter(living);
    if (depth == 0)
    {
        throw std::runtime_error("deep inside");
    }
    return fail(depth - 1, living) + 1;
}

} // namespace

extern "C" void testErrors()
{
    int living = 0;
    std::string message;
    try
    {
        fail(10, living);
    }
    catch (const std::exception& error)
    {
        message = error.what();
    }
    expect(message == "deep inside", "an exception arrives");
    expect(living == 0, "an exception destroys objects on its way");

    const Square square;
    const Shape& shape = square;
    expect(dynamic_cast<const Square*>(&shape) != nullptr && shape.corners() == 4,
           "virtual functions work");
    const std::vector<int> numbers{3, 1, 2};
    bool isCaught = false;
    try
    {
        expect(numbers.at(7) == 0, "a wrong index fails");
    }
    catch (const std::out_of_range&)
    {
        isCaught = true;
    }
    expect(isCaught, "an exception comes from the standard library");
}
