---
status: accepted
date: 2026-12-30
---

# Change anonymous mapping permissions

Implement `mprotect` in existing slot 62. The kernel owns permission changes under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md). Accept page-aligned addresses,
positive lengths rounded up to a page, and read, write or no access. Write implies read on
the supported hardware. Reject unknown flags and invalid ranges with `EINVAL`, holes with
`ENOMEM`, and executable requests or changes to non-mmap regions with `EACCES`.

Private and shared anonymous mappings allow read and write. Each native Memory Object alias
retains its own ceiling from the validated mapping request. A read-only alias stays bounded
after a split, handle close or fork. A request crossing any ceiling fails with `EACCES`.

Hold the AddressSpace VM transaction across validation, metadata changes and leaf updates.
Prepare both possible boundary fragments before publishing either. Allocation failure returns
`ENOMEM` and preserves the full original range. Retain the backing offsets and frame references.
Do not fault absent pages into memory for a permissions change.

A resident page under `PROT_NONE` retains its frame and user attributes with the hardware
valid bit clear. Only user leaves can use this encoding. Clone, unmap, teardown, table pruning,
mapping collision checks and resident counts must all account for the retained frame.
On write restoration, multiply owned private pages use COW, including a page cloned while
read-only or inaccessible. Shared pages remain shared. Publish changed leaves atomically and
complete TLB invalidation before returning.
