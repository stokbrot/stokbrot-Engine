#pragma once

// Profiling zones (Tracy). Compiled to nothing when the STOK_TRACY CMake option is OFF (the release
// preset), so nothing else in the code base includes Tracy.
//
//   void Renderer::drawFrame() {
//       STOK_PROFILE_ZONE("drawFrame");     // times the rest of the enclosing scope; one per scope
//       ...
//   }
//   STOK_PROFILE_FRAME();                   // once per rendered frame, marks the frame boundary
//
// Zone names must be string literals. Tracy runs in on-demand mode: it only records while a
// profiler is connected, so a development build costs next to nothing when nobody is watching.

#if defined(STOK_TRACY)
#include <tracy/Tracy.hpp>
#define STOK_PROFILE_ZONE(name) ZoneScopedN(name)
#define STOK_PROFILE_FRAME() FrameMark
#else
#define STOK_PROFILE_ZONE(name) ((void)0)
#define STOK_PROFILE_FRAME() ((void)0)
#endif

namespace stok {

// True if this build contains the Tracy client (recorded in the player's stats).
#if defined(STOK_TRACY)
inline constexpr bool PROFILER_ENABLED = true;
#else
inline constexpr bool PROFILER_ENABLED = false;
#endif

} // namespace stok
