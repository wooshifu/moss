---
status: accepted
date: 2026-12-30
---

# Fault on whole pages past end of file

Replace mapping-time rejection of whole pages past EOF in [ADR-0052](0052-map-private-initramfs-files.md),
[ADR-0054](0054-share-ramfs-pages-with-mappings.md) and [ADR-0055](0055-snapshot-private-ramfs-mappings.md).
Reserve the full requested range, including for an empty regular file. Keep only actual file bytes
or existing shared pages in its VMA. The final partial page retains its zero-filled tail.
Shared views retain the backing even with no accessible pages. Live shared resize still returns
`EBUSY` until a coordinated invalidation protocol is available.

Distinguish ordinary file mappings from anonymous memory, native capability views and ELF segments.
After checking permissions, classify whole pages past the backing as a bus fault under the same
VM transaction used for demand paging. Never install a PTE there. Preserve this boundary through
fork, protection changes and partial unmap. User faults raise `SIGBUS`. Kernel accesses use the
existing recoverable copy path. No VFS lookup, descriptor or namespace lock is needed at fault time.
