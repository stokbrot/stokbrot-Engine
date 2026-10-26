#pragma once

#include "stok/core/export.hpp"

#include <filesystem>
#include <string>
#include <vector>

// Runs the cooker (or any program) and waits for it, with stdout and stderr captured (Task 11.9b: the lightmap baker cooks the atlases it wrote).
// False when the program could not be started; `exitCode` and `output` are filled either way.
namespace stok {

STOK_API bool runCookerProcess(const std::filesystem::path &program, const std::vector<std::string> &arguments, int *exitCode, std::string *output);

} // namespace stok
