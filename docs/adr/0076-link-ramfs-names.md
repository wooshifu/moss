---
status: accepted
date: 2026-12-31
---

# Link ramfs names

Dispatch the reserved slots 47, 49 and 50 to `link`, `symlink` and `readlink`. Slot 37, `lstat`,
stops following a final symbolic link. `chown` (slot 40) and `utimens` (slot 196) take a final flags
argument, where 1 leaves a final link unfollowed. Other flag bits return `EINVAL`.
[ADR-0074](0074-change-file-modes-owners-and-set-id-execution.md) and
[ADR-0075](0075-keep-wall-clock-time-and-file-timestamps.md) followed every link before links existed.
`open` accepts native `O_NOFOLLOW` `0x20000` and returns `ELOOP` for a final link. This revisits the
[ADR-0054](0054-share-ramfs-pages-with-mappings.md) condition. mlibc translates each
architecture's `O_NOFOLLOW` to this value.

Path resolution follows links in every component except a final one that the caller excludes.
A trailing slash also forces following. Each link splices its target in front of the unresolved suffix.
An absolute target restarts at the root. A relative target continues in the link's directory. Later
`..` components use the physical parent. The 41st link fails with `ELOOP`. An empty target fails with
`ENOENT`. A combined path of `MAX_PATH_LEN` bytes or more fails with `ENAMETOOLONG`.

ramfs stores a target of up to `MAX_PATH_LEN` minus one bytes verbatim, with mode `0777` and the
creator's effective IDs. `readlink` copies at most the caller's size without a terminator and returns
`EINVAL` for other file types. `link` does not follow a final link in the existing path. It rejects
directories with `EPERM` and other filesystems with `EXDEV`. Every name holds an inode reference.
`unlink` removes one name, and storage remains while another name or description refers to it.
Renaming one name of an inode onto another succeeds without change. `rmdir`, `unlink` and
`rename` never follow the final link and reject a link named with a trailing slash with `ENOTDIR`.
`open` with `O_CREAT` creates the regular file named by a dangling final link unless `O_EXCL` is set.
