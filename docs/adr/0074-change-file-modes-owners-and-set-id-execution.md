---
status: accepted
date: 2026-12-31
---

# Change file modes, owners and set-ID execution

Complete the ordinary POSIX permission model of [ADR-0038](0038-keep-posix-credentials-in-process.md)
and [ADR-0049](0049-include-supplementary-groups-in-access-checks.md) in kernel VFS. Dispatch the
reserved slots 39–41 to `chmod`, `chown` and `umask`. Allocate slots 194 and 195 to `fchmod` and
`fchown`. Use effective credentials and take one credential snapshot per call.

Only effective root or the file owner may change permission bits. They keep `07777` and the file type.
An unprivileged caller outside the file's group loses `S_ISGID` without an error. The ID `0xFFFFFFFF`
leaves an owner or group unchanged. Only effective root may change the owner. The owner may select its
effective group or a supplementary group. A successful ownership change of a non-directory clears
`S_ISUID`, and also `S_ISGID` when group execute is set. Writes and truncation by a non-root effective
user apply the same clearing to regular files before changing data. This follows Linux.

Each Process owns a creation mask. It starts at `022`, follows fork and native spawn and survives exec.
`umask` stores the permission bits of its argument and returns the previous mask. `open` with
`O_CREAT` keeps `07777` and `mkdir` keeps permissions and `S_ISVTX`. Both remove masked bits.
Kernel-internal callers pass exact modes.

Exec samples the image's mode, owner and group with the image under the namespace lock. `S_ISUID`
sets the effective and saved user IDs to the owner. `S_ISGID` with group execute sets the effective
and saved group IDs to the group. Real IDs and supplementary groups do not change. Moss has no
symbolic links yet, so `lchown` follows the same path. `fchmodat` rejects `AT_SYMLINK_NOFOLLOW`
with `ENOTSUP` until links exist. Native file objects keep their capability rights.
