#pragma once

#include "stok/core/export.hpp"

namespace stok {

// "major.minor.patch" of the engine, taken from project(VERSION) in CMakeLists.txt.
STOK_API const char *engineVersion();

} // namespace stok
