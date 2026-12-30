---
status: accepted
date: 2026-12-30
---

# Snapshot private ramfs mappings

Extend [private archive mappings](0052-map-private-initramfs-files.md) to readable mutable
regular files. This replaces the earlier mutable-file restriction in that decision and
[ADR-0054](0054-share-ramfs-pages-with-mappings.md). Keep devices and shared archive
mappings unsupported. Preserve the private mapping permission, offset and EOF rules.

At admission, the VFS retains the open description and captures the requested range up to
EOF under the namespace lock. Use the same byte storage owner in MM for these snapshots
and mutable executable images. Keep reserved archive bytes borrowed. Drop the VFS lock
before taking a VM transaction. Failed capture or admission releases temporary storage
and preserves descriptor position, file contents, mapping cursor and VMAs.

Each VMA retains the private image through splits and fork. Reuse the existing demand
fault, zero-tail and copy-on-write paths. Private writes cannot reach the file. Later
file writes, resize, unlink or descriptor reuse cannot change the captured bytes, even
on the first fault. A private mapping never blocks resize. Each surviving fragment
retains the original captured range until its final reference is released.

Cost is proportional to the selected file bytes before any page fault. Ordinary file
operations serialize with capture. Concurrent stores through writable shared mappings
are outside that lock and callers must synchronize them for an atomic snapshot.
Live shared resize, EOF signals, reclaim and writeback remain separate work.
