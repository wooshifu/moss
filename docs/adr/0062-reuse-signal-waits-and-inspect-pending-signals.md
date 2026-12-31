---
status: accepted
date: 2026-12-30
---

# Reuse signal waits and inspect pending signals

The [masked descriptor wait](0061-share-poll-waits-with-atomic-signal-masks.md) already
sleeps until interrupted when given no descriptors and no timeout. Use it for `pause`
with the existing mask and for `sigsuspend` with a temporary mask. Both calls return
`EINTR` after a caught signal, including one with `SA_RESTART`.

Add `SYS_SIGPENDING` in slot 191. It takes no arguments and returns the calling thread's
blocked pending signal bits without consuming them. The native signal range 1–31 fits in
a nonnegative signed 64-bit result. Exclude the uncatchable signals and reserved bits.
Use the existing mlibc signal-set conversions at the POSIX boundary.
