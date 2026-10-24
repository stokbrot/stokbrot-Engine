#pragma once

#include "stok/core/export.hpp"
#include "stok/core/perf_recorder.hpp"

// Task 10.0: the performance graph and pass table as ImGui calls, shared by the player's in-game overlay (cvar perf.overlay) and the
// editor's Performance panel. Call between ImGui::NewFrame and Render (RenderView::ui does).

namespace stok {

// The widgets only: a headline (CPU and GPU median/p95/max), a graph of the newest frames (CPU and GPU ms), draws and triangles, and a table
// of the GPU passes (p50, p95, max). Goes into whatever window is current.
STOK_API void drawPerfWidgets(const PerfRecorder &perf);

// A small fixed window in the top-left corner with the widgets; takes no input. `title` makes the window id.
STOK_API void drawPerfOverlay(const PerfRecorder &perf);

// Fixed synthetic numbers (120 frames, three passes) so that the overlay looks the same on every machine: the golden image of perf.overlay
// with perf.overlay_freeze.
STOK_API PerfRecorder makeFrozenPerfRecorder();

} // namespace stok
