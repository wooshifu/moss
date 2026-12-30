---
status: accepted
date: 2026-12-30
---

# Publish pipe flags with both descriptors

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), the kernel VFS owns ordinary pipe state.
Keep the single argument of `SYS_PIPE` (44). Its callers can leave other argument registers unspecified.
Keep its two native longs. Append `SYS_PIPE2` (180) for two 32-bit descriptors and a flags word.
Both mlibc pipe entry points pass the caller's buffer directly to this new slot so a failed copy
can roll back both descriptors. Unknown pipe flags return `EINVAL` before reserving either slot.

Set `O_NONBLOCK` on each open file description before publication. Install both `O_CLOEXEC` bits in
the existing descriptor-table transaction after successful copyout. A fork or exec observing the table
must see either the complete pair with its flags or neither descriptor.

`F_SETFL` replaces `O_APPEND` and `O_NONBLOCK` together on the shared open file description.
Access mode survives the update. Descriptor-local `FD_CLOEXEC` stays under `F_SETFD`.
Check this distinction through dup, fork, failed copyout and the static mlibc consumer.
