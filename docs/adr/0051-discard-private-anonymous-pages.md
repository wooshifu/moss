---
status: accepted
date: 2026-12-30
---

# Discard private anonymous pages on request

Support `madvise(address, length, MADV_DONTNEED)` at slot 67 for demand-zero private anonymous
mappings. This gives applications explicit control over resident memory. Automatic reclaim
and page replacement still need their own policy and evidence.

Use the same address alignment, positive length and page rounding as
[mprotect](0050-change-anonymous-mapping-permissions.md). Require complete coverage.
Return `ENOMEM` for holes and `EINVAL` for invalid input, unsupported advice, shared objects,
file-backed regions and non-mmap memory. Preserve every page on rejection.

The AddressSpace validates and discards under one VM transaction. Revoke each resident leaf
through the existing synchronous unmap path, including inaccessible retained pages. Keep the
VMA, protections and allocation cursor. A later permitted access faults in a zero page.
Other processes keep their COW references and contents.

Expose this through the mlibc `Madvise` adapter. Keep `posix_madvise` separate because its
advisory contract does not permit throwing away modified data.
