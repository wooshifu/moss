---
status: accepted
date: 2026-12-30
---

# Grow live shared ramfs mappings

Extend [in-place final-page resize](0059-resize-the-final-shared-ramfs-page-in-place.md)
to growth across page boundaries, including empty files and extending writes. Store the
first backing page number in each shared VMA and retain the same MM owner through fork,
protection changes and partial unmap. Resolve frames by index at fault time. This also
preserves the offset of a view that starts beyond EOF. Keep the original virtual extent,
permissions and [private snapshots](0055-snapshot-private-ramfs-mappings.md).

Serialize growth with existing ramfs operations under the namespace lock. Stage an expanded
frame list that keeps every existing frame and zeroes all new ones. Clear newly visible
holes in the old final page only after allocation and the first successful write byte.
Publish only the pages needed for the committed length. Allocation failure or a failed first
byte leaves position, length, contents and mappings intact.

Use a short MM lock for frame lookup and publication. Keep allocation, user copies and
frame release outside this lock. A fault may take it under the VM transaction without a
VFS lookup. Old resident PTEs keep their frame references. Whole pages still beyond EOF
retain [SIGBUS behavior](0058-fault-on-whole-pages-past-end-of-file.md).

Removing pages while a shared mapping survives still returns `EBUSY`. It needs coordinated
PTE revocation and TLB invalidation across address spaces. As before, applications must
synchronize concurrent stores through writable mappings with file operations.
