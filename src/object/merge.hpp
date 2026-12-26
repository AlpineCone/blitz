#pragma once

#include "blitz/object/object.hpp"

namespace blitz::object
{

// Defines the missing symbols of an object that a library has, by copying the sections of the
// library they need.
void mergeMissing(Object& object, const Object& library);

} // namespace blitz::object
