---
status: accepted
date: 2026-12-30
---

# Unmap mmap ranges in the address space

[ADR-0047](0047-ignore-holes-when-unmapping-anonymous-memory.md) supersedes the rejection of holes.

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md) the address space owns VMA
edits and page-table changes. The syscall validates and rounds a request, then serializes it
with faults, fork and user copies through the existing VM transaction.

Allow a prefix, suffix or interior range of a private anonymous or Memory Object mapping
to be removed. Support removal across adjacent mappings. Keep the existing Moss rejection
of unmapped ranges and partial cuts into other VMA types. Keep exact removal of existing
eligible VMAs compatible. Keep the allocation cursor independent of these edits.

Validate the full interval before changing any VMA. A middle split needs one new list node.
If it cannot be allocated, return `ENOMEM` with the original mappings, contents, page counts
and permissions intact. Preserve both surviving fragments' backing ownership and the right
fragment's page offset. Revoke only the removed leaves using the existing synchronous TLB
invalidation and frame release path. An untouched COW or shared page keeps its old semantics.

Check the syscall, real application mappings, lazy faults after handle close, COW isolation,
rejected ranges and allocation failure with successful retry.
