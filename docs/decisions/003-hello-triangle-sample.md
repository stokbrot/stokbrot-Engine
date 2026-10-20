# 003 — Pre-engine triangle kept as samples/hello_triangle

Decision: the original GLFW + render-pass triangle lives in `samples/hello_triangle/` as its own target; it does not link the engine.
Why: it is a working Phase 2 reference, but the engine uses SDL3, vk-bootstrap and dynamic rendering, so it is not ported as-is.
It is exempt from /WX (it has /W4 warnings) and is off in the release preset (`STOK_BUILD_SAMPLES=OFF`).
Known issue: its debug build logs VUID-vkQueueSubmit-pSignalSemaphores-00067 (semaphore reused while the swapchain still holds it); not fixed, because the engine's own swapchain (Task 2.5) uses one semaphore per image.
