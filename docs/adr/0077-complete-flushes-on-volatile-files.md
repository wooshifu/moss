---
status: accepted
date: 2026-12-31
---

# Complete flushes on volatile files

ramfs and devfs keep no durable copy, so a flush has nothing to write. Dispatch slots 56–58 and 68
to `fsync`, `fdatasync`, `sync` and `msync` instead of returning `ENOSYS`. `fsync` and `fdatasync`
return `EBADF` for a closed descriptor and `EINVAL` for pipes and character devices, as Linux does.
They succeed for ramfs files and directories. `sync` always succeeds. `msync` accepts Linux's
`MS_ASYNC` (1), `MS_INVALIDATE` (2) and `MS_SYNC` (4). It rejects `MS_ASYNC` with `MS_SYNC`, other
bits and an unaligned address with `EINVAL`, and a range outside existing mappings with `ENOMEM`.
A zero length succeeds. Shared ramfs mappings already use the file's pages.

Success makes no durability promise. A durable filesystem must replace these handlers with real
writeback and device flushes under [ADR-0042](0042-keep-storage-requests-bounded-and-owned.md).
