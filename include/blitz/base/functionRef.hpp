#pragma once

#include <memory>
#include <type_traits>
#include <utility>

namespace blitz
{

template <typename Signature>
class FunctionRef;

// A non-owning reference to something callable. It must not outlive its target.
template <typename Return, typename... Parameters>
class FunctionRef<Return(Parameters...)>
{
public:
    template <typename Callable>
        requires(!std::is_same_v<std::remove_cvref_t<Callable>, FunctionRef> &&
                 std::is_object_v<std::remove_reference_t<Callable>> &&
                 std::is_invocable_r_v<Return, Callable&, Parameters...>)
    FunctionRef(Callable&& callable) // NOLINT(bugprone-forwarding-reference-overload)
        : target(const_cast<void*>(static_cast<const void*>(std::addressof(callable)))),
          invoke([](void* object, Parameters... parameters) -> Return
    {
        return (*static_cast<std::remove_reference_t<Callable>*>(object))(
            std::forward<Parameters>(parameters)...);
    })
    {}

    Return operator()(Parameters... parameters) const
    {
        return invoke(target, std::forward<Parameters>(parameters)...);
    }

private:
    void* target;
    Return (*invoke)(void*, Parameters...);
};

} // namespace blitz
