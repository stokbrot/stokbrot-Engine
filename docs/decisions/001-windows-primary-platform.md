# 001 — Windows is the primary platform

Decision: develop and verify on Windows 11 + MSVC 19.44 + the real RTX 3060 Ti (owner's choice, 2026-10-20).
Why: that is the actual machine; the task pack's Linux-sandbox assumption does not apply (docs/ENVIRONMENT.md).
Consequence: no TSan/UBSan locally (MSVC); Linux builds and TSan become CI or 🧑 tasks.
