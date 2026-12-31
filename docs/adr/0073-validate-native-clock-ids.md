---
status: accepted
date: 2026-12-31
---

# Validate native clock IDs consistently

The native `clock_gettime`, `clock_getres` and `clock_nanosleep` calls accept
IDs 0 and 1. Both use the existing monotonic counter since boot and a single
64-bit nanosecond value, not a POSIX `timespec`. ID 0 remains a compatibility
alias for native callers. It does not supply calendar time. The mlibc adapter
continues to support only `CLOCK_MONOTONIC` for `clock_gettime`.

Reject other IDs with `EINVAL` before reading or writing user memory. In
particular, do not silently return boot time for an unsupported CPU clock.
Keep the existing IDs, syscall numbers, rounding and sleep semantics.
