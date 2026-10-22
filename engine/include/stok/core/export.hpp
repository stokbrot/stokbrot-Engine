#pragma once

// Put STOK_API on every public class and function (Task 8.1, decision 060). The engine is a shared library by default
// (CMake option STOK_SHARED_ENGINE): STOK_SHARED is defined for everything that includes the headers, STOK_ENGINE_BUILD only
// while stok_engine itself is compiled. A static engine build (option OFF) makes the macro expand to nothing.
#if defined(STOK_SHARED) && defined(_WIN32)
#if defined(STOK_ENGINE_BUILD)
#define STOK_API __declspec(dllexport)
#else
#define STOK_API __declspec(dllimport)
#endif
#elif defined(STOK_SHARED)
#define STOK_API __attribute__((visibility("default")))
#else
#define STOK_API
#endif
