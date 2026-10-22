#pragma once

#include "stok/core/export.hpp"

#include <filesystem>
#include <string>

// A loaded shared library (DLL / .so), Task 8.2: open it, look up exported functions by name, close it. Move-only; the destructor closes.
// Closing a library whose code is still referenced (function pointers, std::function objects, vtables of its types) is undefined behaviour:
// the caller removes everything that points into it first (the game module host does, decision 061).

namespace stok {

class STOK_API DynamicLibrary {
  public:
    DynamicLibrary() = default;
    ~DynamicLibrary();
    DynamicLibrary(DynamicLibrary &&other) noexcept;
    DynamicLibrary &operator=(DynamicLibrary &&other) noexcept;
    DynamicLibrary(const DynamicLibrary &) = delete;
    DynamicLibrary &operator=(const DynamicLibrary &) = delete;

    // Loads `file` (dependent libraries are searched next to it first). On failure the result is not valid() and `error` names the file and the
    // system's reason.
    static DynamicLibrary open(const std::filesystem::path &file, std::string *error);

    bool valid() const { return handle_ != nullptr; }
    const std::filesystem::path &path() const { return path_; }

    // The address of an exported symbol, or nullptr (a C function should be declared extern "C" so its name is not decorated).
    void *symbol(const char *name) const;

    void close(); // does nothing for an empty library
    // Forgets the library without unloading it: it stays in the process until the program ends. For code that cannot prove nothing points into
    // the library any more (objects of its types are still alive somewhere).
    void detach();

  private:
    void *handle_ = nullptr;
    std::filesystem::path path_;
};

} // namespace stok
