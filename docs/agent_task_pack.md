# Agent Task Pack: building the engine with an AI coding agent

This document explains **how** the engine is built with an AI agent. It does not repeat the
rules or the task list; those each live in one place:

| What | Where |
|---|---|
| Agent rules, naming, build commands, report format | [`CLAUDE.md`](../CLAUDE.md) (loaded into every agent session) |
| The task list (Phases 0–12) | [`docs/TASKS.md`](TASKS.md) |
| What each phase is and why | `docs/engine_roadmap_v2.pdf` (read the matching chapter before each phase) |
| The machine the agent works on | [`docs/ENVIRONMENT.md`](ENVIRONMENT.md) |
| Decisions made along the way | `docs/decisions/NNN-title.md` |
| Checks only a human can do (Tracy viewer, timing, raw mouse, ...) | [`docs/HUMAN_CHECKS.md`](HUMAN_CHECKS.md) |

## Contents
1. [Workflow](#1-workflow)
2. [Task template](#2-task-template)
3. [Where an agent will struggle](#3-where-an-agent-will-struggle-and-what-to-do)
   - [Structural problems](#structural-problems)
   - [Hot spots by subsystem](#hot-spots-by-subsystem)
4. [Process rules](#4-process-rules-that-reduce-failure-the-most)

---

## 1. Workflow

1. Give the agent **one task at a time** from `docs/TASKS.md`, in order. Start each task in a
   fresh session (`/clear`).
2. The agent reads `CLAUDE.md`, the task, and the task's "Read first" files, then proposes a plan.
3. You approve the plan; the agent implements it, runs every acceptance command and reports
   in the format from `CLAUDE.md`.
4. Tasks marked 🧑 need a human check before moving on. If a task fails twice, split it
   instead of retrying.
5. One commit per task.

---

## 2. Task template

Use this for every task you give the agent (and for new tasks added to `TASKS.md`).

```
TASK <id>: <title>
Read first: <docs/chapters/files>
Goal: <one or two sentences>
Deliverables: <files / modules / commands>
Constraints: <what NOT to do, API boundaries, performance limits>
Acceptance (run these, paste output):
  1. <command> -> <expected result>
  2. ...
Out of scope: <things that look related but must wait>
Human check: yes/no (what to look at)
```

---

## 3. Where an agent will struggle (and what to do)

### Structural problems

| Problem | Why it hurts here | Mitigation |
|---|---|---|
| **It can't see the screen** | Graphics bugs are visual: black screen, wrong colors, flickering shadows. Reading code doesn't reveal them. | Build observability first (Task 0.5): headless run, screenshot to PNG, stats JSON, scripted input. Agents can view PNGs and compare to golden images. Treat "can the agent see the result?" as an acceptance criterion of every rendering task. |
| **GPU-dependent results** | This machine has a real NVIDIA GPU and **no software Vulkan device** (see ENVIRONMENT.md). Golden images come from one driver; other GPUs may differ. | Golden-image diffs with tolerance. Optionally install SwiftShader/lavapipe for a deterministic CPU device before Task 2.4. 🧑 test on at least one other vendor (AMD/Intel) after Phases 2, 5, 10. |
| **Vulkan synchronization bugs** | Missing barriers often work on one driver and corrupt on another. Validation layers catch many but not all races. | Zero-validation-errors gate, plus synchronization validation on, plus the render graph (Phase 5) so barriers are generated, not hand-written. |
| **Performance can't be judged by the agent** | The agent can run code but can't judge what a frame time means for the game. | Agent builds the measurement tools (Tracy zones, GPU timestamp stats); *you* run profiling sessions and give the agent the numbers. Agent optimizes against measured data you provide. |
| **Subjective quality: "feels good", "looks right"** | Character controller feel, mouse latency, lighting look, audio balance. | Agent implements and exposes tunable parameters + debug views; human tunes. For looks, give a reference (glTF Sample Viewer screenshot) and use golden-image diffs with tolerance. |
| **Long-horizon drift** | Across 100+ sessions it forgets conventions, duplicates helpers, breaks dependency rules. | `CLAUDE.md`, ARCHITECTURE.md, decision records, a dependency-direction check (Task 0.4), small tasks, fresh context per task, tests as memory. |
| **API hallucination** | Vulkan, vk-bootstrap, Jolt, sol2, Slang, ImGui APIs change between versions; agents recall old signatures. | Pin versions; require reading installed headers; compile after each step; prefer tiny steps over big generated files. |
| **Environment limits** | MSVC has no ThreadSanitizer or UBSan; Linux behaviour can't be tested on this machine. | Checked in Task 0.1 (ENVIRONMENT.md). TSan-based acceptance (1.6, 3.6, 10.6) and Linux builds (8.4) become CI jobs or 🧑 tasks. |
| **Overbuilding and early abstraction** | Agents love generic frameworks and "future-proof" layers. | Rule 2 in `CLAUDE.md`; every task has "Out of scope". Review diffs for new base classes/interfaces not required by acceptance. |
| **False "done"** | Agents may report success without running anything. | Rule 3: acceptance commands must be run and output pasted. Reject reports without output. |

### Hot spots by subsystem

What goes wrong, specifically, and the test that catches it.

| Subsystem | What goes wrong | Fix |
|---|---|---|
| Matrices and conventions | Y-flip, reversed-Z compare op, winding order, GLM depth range define, row/column layout in Slang. | Unit tests on projection math + golden image of a known cube + a "convention test scene". |
| Color management | sRGB vs linear formats; double gamma. | Test image with known gradient values read back from the framebuffer. |
| Swapchain and resize | Out-of-date handling, minimize (0×0), semaphore reuse warnings. | Scripted test that resizes and minimizes N times with validation on. |
| Destruction order and lifetime | Deletion queues, frames in flight. | Leak check on exit, validation object-leak report, AddressSanitizer runs. |
| Bindless descriptors | Flags, non-uniform indexing, update-after-bind. | Tiny test shader that samples 8 different textures + golden image. |
| Shadows | Bias, shimmering, cascade fitting; needs visual judgment. | Golden images from fixed cameras + a "camera moves 1 texel" shimmer test comparing consecutive frames. |
| Render graph | The first design is often wrong (resource aliasing, subresource tracking). | Version 1 *without* aliasing; synthetic-graph test + sync validation. |
| Multithreading | Data races only appear sometimes. | TSan build (CI), single-thread fallback cvar, deterministic stress tests, no shared mutable state without an owner. |
| ECS + reflection + serialization | Template-heavy code; huge error messages. | Small steps, one component at a time, round-trip tests (save → load → compare). |
| Physics (Jolt) | Layers, thread callbacks, character controller details; tuning is a human job. | Deterministic scenario tests (drop a box, walk up stairs, slide on a slope) with numeric assertions. |
| Animation | Bone order, bind-pose vs skinning matrices, coordinate conversion from glTF. | Test model with a known pose and numeric joint checks. |
| Lua bindings | Handle lifetime, protected calls, GC stalls. | Tests that destroy entities while scripts still hold them. |
| Shared library / game module boundary | Export macros, allocator mismatch across DLLs, duplicated static state. | Integration test with a toy module early (Task 8.4). |
| Editor UI | Layout and usability can't be judged from code. | ImGui screenshot tests for layout regressions; human checks usability. |
| Audio | Can't be heard. | Test mixer output buffers numerically (silence, level, panning); human listens. |
| Assets | Needs real test content. | Khronos glTF Sample Assets (GitHub); the agent does not invent art; keep a tiny `test_assets/` set in the repo. |

---

## 4. Process rules that reduce failure the most

1. **Smallest task that produces something visible or testable.** If the agent can't prove it, the task is too big.
2. **Tests before or with the code**: math, serialization round-trips, asset formats, job system, handle pool.
3. **One commit per task**, with the report in the commit message or `docs/reports/<task>.md`.
4. **Fresh context per task**; the agent re-reads `CLAUDE.md` + the task's "Read first" files.
5. **Review architecture yourself** at the end of each phase (30 minutes): dependency direction, public API surface, new abstractions.
6. **Keep a human gate** after Phases 2, 5, 7 and 9: run on real hardware, look at screenshots, play it.
