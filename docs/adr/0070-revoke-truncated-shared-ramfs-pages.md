---
status: accepted
date: 2026-12-30
---

# Revoke truncated shared ramfs pages

Replace the remaining `EBUSY` restriction in [ADR-0063](0063-grow-live-shared-ramfs-mappings.md).
Use the same resize path for `truncate`, `ftruncate` and `O_TRUNC`, including files in
`/dev/shm`. Retain the backing identity even at zero length. Preserve open offsets, mapping
extents, protections, file offsets and private snapshots. Clear the unused suffix of a
surviving partial page. Newly exposed bytes are zero on regrowth.

The syscall layer supplies the process module's revocation function when ramfs first
creates shared storage. VFS serializes resize with file I/O under the namespace lock.
MM publishes a smaller page count under its short backing lock, then releases the lock
but keeps the removed frames alive. A fault that loses the race between the EOF check and
frame lookup rechecks the limit for [SIGBUS](0058-fault-on-whole-pages-past-end-of-file.md).

Use process-owned ASID leases to locate address spaces, including unpublished children
and roots retained across exec or exit. Attach after successful construction and detach
before freeing tables. Under the lease lock, take one VM transaction at a time, then
walk the VMA list. Match the backing and use each fragment's first page to revoke only
resident leaves past EOF, including protected leaves. Dropping each PTE completes its
synchronous TLB invalidation. MM drops the backing references after the walk. No allocation
or fallible operation follows publication of the smaller limit.

Fork holds the parent and its fresh, unpublished child's VM transactions through cloning.
Check each inherited shared file range against the current limit before releasing the
child. This covers a sweep that visited the empty child before reaching its parent.
No VM transaction takes the lease or namespace lock. The sweep is bounded by 255 leased
spaces and scales with their VMA lists and affected resident pages. Revisit per-file
reverse mappings if measurements show this scan limits concurrency.
