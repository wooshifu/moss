---
status: accepted
date: 2026-12-30
---

# Resize mutable ramfs files

Expose `truncate` and `ftruncate` in slots 54 and 55. Under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md) the kernel VFS owns file size.
Use one ramfs resize operation for both syscalls and `O_TRUNC`. Serialize it with ordinary
I/O under the namespace lock. Keep the prefix, zero all newly visible bytes, leave every
open description's position unchanged and preserve all prior state on allocation failure.
Truncation to zero releases the buffer.

The pathname operation checks directory search and effective write permission, using the
caller's working directory. The descriptor operation retains the open description and
requires write access, including after rename or unlink. Return `EBADF` for a missing
descriptor, `EINVAL` for a read-only descriptor, negative length or nonregular file,
`EISDIR` for a directory pathname and `EACCES` for immutable files or denied access.
Allocation failure yields `ENOMEM`.

[Private archive mappings](0052-map-private-initramfs-files.md) remain immutable at their
source. Mutable and shared mappings require storage with a lifetime independent of this
resizable heap buffer and coordinated invalidation on shrink.
