---
status: accepted
date: 2026-12-30
---

# Share ramfs pages with mappings

[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md) keeps POSIX file and mapping
state in the kernel. Use the existing mlibc `shm_open` and `shm_unlink` path under a
volatile ramfs mount at `/dev/shm`. Give the mount its own device number and mode 01777.
Check sticky-directory ownership for removal, rename and replacement. Keep file modes,
exclusive creation, close-on-exec and working-directory lookup in the existing VFS.
The namespace has no symbolic links. Revisit `O_NOFOLLOW` before admitting any.

Move frame storage from the native Memory Object into MM. Share one reference-counted
owner with anonymous mappings and ramfs. Keep the native capability wrapper and handle
rights in the kernel. Each VMA holds its backing independently of names and descriptors.
Resident PTEs retain separate frame references. Fork and partial unmap preserve offsets.

On first `MAP_SHARED` of a mutable regular file, copy the file into zero-tailed frames
under the namespace lock. Publish the backing only after all allocations succeed.
Reads, writes and mappings use those same bytes. Keep ordinary executable snapshots
private. Drop the namespace lock before taking the VM transaction. An unsuccessful
VMA insertion may leave equivalent page-backed contents on the inode. It must leave
the cursor, size, offsets and mapping permissions unchanged and release its own reference.

Require a readable descriptor and a writable descriptor for shared write access.
Enforce the descriptor ceiling through `mprotect`. Reject executable mappings and pages
wholly beyond EOF. Keep [private archive mappings](0052-map-private-initramfs-files.md)
separate. Mutable private mappings remain unsupported.

Until coordinated invalidation and EOF faults are available, fail size changes, including
extending writes and `O_TRUNC`, with `EBUSY` while a shared view survives. Same-size
truncation leaves bytes intact. After the final view, [normal resize](0053-resize-mutable-ramfs-files.md)
applies. Unlink removes only the name. A new file with that name gets independent storage.
This initial implementation provides neither persistent writeback nor swap.
