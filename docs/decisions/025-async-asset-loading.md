# 025 - Async loading: jobs read, the main thread uploads, states change only in update()

Decision: asset files are read and validated on the job system, every GPU upload and every state change happens in `AssetManager::update()` on the main thread, in request order, under a per-call byte budget.
Why: the renderer and the handles are main-thread only; changing state only in update() makes the final state independent of timing, which a seeded stress test can compare across thread counts. Rejected: uploading from jobs (needs a transfer queue and locks in the renderer).
Consequence: a loaded asset shows up one `update()` after its job finishes; the budget bounds the upload work per frame; `finishLoading()` is the only blocking call.
