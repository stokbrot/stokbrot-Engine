# 111 Crash reports

Status: accepted (Task 12.3)

- Local only (decision 110): a minidump (threads, thread info, indirectly referenced memory; no heap) plus the last 200 log lines, both in `user://crashes`. No upload, no symbol server.
- One re-entrancy flag: a crash inside the handler ends the process at once. The previous unhandled-exception filter (Tracy) is called first.
- Exceptions that reach `std::terminate` are reported with their `what()`; before this they aborted without a trace.
