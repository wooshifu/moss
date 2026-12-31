---
status: accepted
date: 2026-12-31
---

# Preserve overlapping ramfs transfers

A buffer passed to `read`, `write`, [`pread` or `pwrite`](0071-position-regular-file-io.md)
can be a `MAP_SHARED` view of the same file. Copying forward one page at a time
can overwrite bytes still needed by the next page. A per-page `memmove` is not
sufficient. Copying backwards would change which prefix survives a fault.

Keep the [admitted address space](0044-bind-io-to-one-address-space.md) and
let ramfs query the buffer for overlap with the file's shared backing and byte
range. Use mapping offsets, including split and nonresident views, not virtual
address equality. Do not expose user pointers to ramfs or make VFS depend on
process internals. Keep non-overlapping transfers on their existing path.

For overlap, capture the source before publishing any destination bytes. Limit
reads to the available file bytes. A short input copy publishes only its prefix;
a first-byte fault returns `EFAULT`. If temporary storage cannot be allocated,
return `ENOMEM` before changing file data, length, user output or the open
position. Release the temporary storage on every return. This is not an atomic
snapshot against concurrent stores or remapping by another thread.
