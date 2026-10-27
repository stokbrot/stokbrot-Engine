# 112 Pak archive (.stokpak)

Status: accepted (Task 12.1a)

- One uncompressed file, 16-byte aligned data, an index with xxh64 per entry and for the index itself; opening validates everything, reads verify the data hash (decision 110: no compression in v1).
- Paths are `scheme/relative`, so one pak carries project, cache and engine files. Loose folders win over a pak at equal priority so a player can patch a shipped game by dropping a file.
- Files in a pak have no disk path; code that needs one (file watchers, hot reload, `std::ifstream` readers) must use the Vfs or switch off (12.1b).
