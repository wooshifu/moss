---
status: accepted
date: 2026-12-30
---

# Back shared anonymous mappings with Memory Objects

[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md) keeps ordinary VM in the kernel.
Use the same retained frames, fault handler and shared PTE rules for `MAP_SHARED | MAP_ANONYMOUS`
as for a mapped native Memory Object. A POSIX mapping creates an unnamed object without
installing any capability handle. Native mappings still require the requested handle rights.

Reserve and zero the frames before publishing the VMA. If allocation or admission fails,
release the object and leave the mapping cursor unchanged. Pages become resident on demand.
Fork shares both resident and untouched pages. Closing a handle or unmapping a fragment
cannot release another mapping's frames. [ADR-0039](0039-unmap-mmap-ranges-in-the-address-space.md)
governs fragment offsets. Reject executable anonymous mappings and ambiguous sharing flags.

This first backing is eager in physical memory. It has no persistent name or file descriptor.
Named shared memory, file-backed mappings and lazy backing allocation need separate coverage.
