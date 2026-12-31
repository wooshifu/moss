---
status: accepted
date: 2026-12-30
---

# Position regular file I/O

Append `pread` and `pwrite` at Moss syscall slots 192 and 193. The four
arguments are the descriptor, buffer, byte count and signed 64-bit offset.
Keep the [synchronous I/O lifetime](0044-bind-io-to-one-address-space.md).
Use one open file reference per operation and pass the position explicitly
to the filesystem. Never temporarily change the position shared by `dup`
and `fork`. Follow POSIX for `pwrite` on `O_APPEND` descriptions. The
explicit offset wins and ordinary writes continue to append.

Use the same ramfs storage, locking and partial transfers for sequential
and positioned calls. Read archive and mutable regular files. Only mutable
files accept writes. Preserve the existing rules for holes, allocation
failure, shared mappings and [private snapshots](0055-snapshot-private-ramfs-mappings.md).
An allowed zero-byte request leaves the file unchanged. Return the copied
prefix on a short transfer and `EFAULT` on a failed first byte.

Reject negative positions and counts with `EINVAL`, unsuitable descriptor
access with `EBADF`, directory reads with `EISDIR` and unsupported stream
positions with `ESPIPE`. A write extending beyond the signed offset range
returns `EFBIG`. No new service protocol is needed for ordinary POSIX I/O
under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md).
