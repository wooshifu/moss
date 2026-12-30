---
status: accepted
date: 2026-12-30
---

# Bound native service mappings to one page

File, pipe and console IPC exchange one page of data at a time. The existing two-argument
`SYS_MEM_MAP` maps the whole Memory Object, which can exceed the range a service releases.
After [ADR-0039](0039-unmap-mmap-ranges-in-the-address-space.md), releasing only the first page
leaves the remaining mapping live.

Add `SYS_MEM_MAP_EXACT(handle, rights, bytes)` at slot 185. Require a positive page-aligned
length equal to the immutable object size. Check this with the same retained capability used
for installation. Return EINVAL for a size mismatch without installing a VMA or advancing the
cursor. Keep ordinary rights checks and the existing two-argument syscall for whole-object
callers, including the variable-size boot archive. Single-page services request exactly one page.
