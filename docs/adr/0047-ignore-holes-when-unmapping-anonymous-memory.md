---
status: accepted
date: 2026-12-30
---

# Ignore holes when unmapping anonymous memory

Follow POSIX `munmap` for absent pages in an otherwise valid native user interval.
This revises [ADR-0039](0039-unmap-mmap-ranges-in-the-address-space.md). Removing the same
mapping twice succeeds and a single request may span untouched gaps. Iterate over intersecting
VMAs under the VM lock so a large empty interval has no per-page cost.

Keep address, size, alignment, reserved-range and non-mmap restrictions. Reject any conflicting
VMA before revoking pages. Only a strict interior split can require allocation and such a split
is the only intersection in its request. Preserve its rollback and all surviving backing offsets.
