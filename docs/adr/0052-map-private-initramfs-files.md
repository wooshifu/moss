---
status: accepted
date: 2026-12-30
---

# Map private initramfs files

Keep ordinary file mapping in the kernel under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md).
Accept `MAP_PRIVATE` with read, private write or no access for readable immutable ramfs files.
Reject executable mappings with `EACCES`. A private write modifies only the process's copy.

VFS retains the open description while checking access and the immutable archive origin.
Only the reserved archive bytes and length outlive this lookup. Release the file and namespace
locks before taking the VM lock. Leave the file position unchanged. Close, descriptor reuse
and unlink cannot revoke a mapping.

Use the existing lazy VMA backing, split offsets, zero-filled final page and fork COW path.
Require a page-aligned nonnegative offset. Return `EINVAL` for invalid arguments or a whole
page beyond EOF, `EBADF` for an invalid descriptor, `EACCES` for write-only access and `ENODEV`
for unsupported file types, mutable files or shared file mappings. Preserve the allocation
cursor and VMA set on failure. Keep [explicit discard](0051-discard-private-anonymous-pages.md)
limited to private anonymous mappings.

Mutable mappings, shared writeback, truncation and fault-time `SIGBUS` need backing with
its own lifetime and coherence rules. The archive path borrows no reclaimable file buffers.
