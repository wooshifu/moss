---
status: accepted
date: 2026-12-30
---

# Control ordinary process groups in the kernel

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), ordinary fork, exec, wait and signal
delivery share the kernel process table. Allocate slot 188 for the two-argument `setpgid` operation.
Preserve slot 26 as the zero-argument `setpgrp` operation. Managed mlibc callers continue to use their
badged Process Service session. Numeric group membership grants no native domain authority.

The process manager serializes group changes and session creation with the point at which successful
exec ends a parent's right to move its child. Failed exec retains that right. Fork inherits membership
and starts a fresh interval for parent changes. A new group uses the target PID. Joining a different
group requires an existing member in the same session, even if its original leader has left. A session
leader cannot change groups. A new session requires that no group still uses the caller's PID.

Keep the process table as the membership index. A locked scan avoids allocating a second registry or
copying the table on each join. Notify group-selecting waiters after releasing the membership locks.
Terminal foreground ownership and managed exec notification remain separate work.
