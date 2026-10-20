# 017 — Swapchain owned by GpuDevice; target follows the window; tests use real hidden Vulkan windows

Decision: `GpuDevice` owns surface and swapchain when given a `Window` (`vulkan = true`); the renderer blits its offscreen sRGB target to the swapchain image and resizes the target to the window. Recreation uses `oldSwapchain`, per-image render-done semaphores, and a zero-area window skips the frame's present. sdl3 is built with the vcpkg `vulkan` feature. VK_KHR_surface is always enabled because vk-bootstrap caches instance function pointers from the process's first instance.
Why: keeps Vulkan private, makes screenshot and on-screen output the same image, and a stress test needs a real surface (no software Vulkan device exists here).
Consequence: GpuSwapchain tests deviate from "tests never open windows": they create hidden windows (the two minimize tests need a visible one for a moment). The 3000-frame resize stress is in the `slow` suite.
