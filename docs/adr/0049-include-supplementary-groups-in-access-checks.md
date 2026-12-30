---
status: accepted
date: 2026-12-30
---

# Include supplementary groups in access checks

Extend [ADR-0038](0038-keep-posix-credentials-in-process.md) with up to eight supplementary
32-bit group IDs per process, matching the static mlibc profile's `NGROUPS_MAX`. The list starts
empty, preserves order and duplicates, and excludes any implicit primary group. Fork and native
spawn copy it. Ordinary exec and primary ID changes preserve it.

Use slots 186 and 187 for `getgroups` and `setgroups`. Zero capacity queries the count.
A short destination returns `EINVAL` before copying. Only effective root can replace or clear
the list. Copy and validate the entire input before committing under the credential lock.
Reject the reserved all-ones group ID. Never hold that lock across a user copy.

For each synchronous path operation, pass VFS an identity with the selected user, primary group
and a borrowed view of the snapshot's supplementary groups. Use real IDs for `access` and
effective IDs elsewhere. Apply owner bits first, then group bits for any matching group, then
other bits. Do the same on each directory traversal and for exec. Creation retains the primary
group. VFS has no dependency on process internals. Native capabilities keep their own authority.
