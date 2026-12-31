---
status: accepted
date: 2026-12-31
---

# Report resource limits and CPU usage

Dispatch slots 112–115 to `getrlimit`, `setrlimit`, `getrusage` and `times`. Use Linux resource
numbers 0–15. A native limit is two 64-bit values, soft then hard, where all ones means unlimited.
Unknown resources return `EINVAL`.

The descriptor table enforces `RLIMIT_NOFILE` (7). Both values start at the table capacity of 256,
follow fork and survive exec. New descriptors at or above the soft limit fail with `EMFILE`. An
`F_DUPFD` minimum at or above it fails with `EINVAL`, and a `dup2` target with `EBADF`.
Descriptors that are already open stay open. A soft value above the hard value returns `EINVAL`.
Raising the hard value requires effective root, and neither value may exceed 256.

The remaining limits describe fixed behavior. `RLIMIT_CORE` is 0 because Moss writes no core
dumps, and `RLIMIT_STACK` is the 8 MiB stack reservation. Other resources report unlimited.
`setrlimit` accepts their current values unchanged and rejects other values with `EINVAL`, since
the kernel cannot enforce them yet.

Usage reports charged CPU nanoseconds for `RUSAGE_SELF` (0) and `RUSAGE_CHILDREN` (−1). Moss does
not yet split user and system time, so all of it is reported as user time and system time is zero.
A child adds its own time and its reaped descendants' time to its parent when `wait` reaps it.
Automatically reaped children are not counted. `times` returns the same values and the monotonic
time since boot. mlibc reports 100 clock ticks per second.
