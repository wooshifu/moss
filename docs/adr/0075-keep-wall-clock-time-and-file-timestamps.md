---
status: accepted
date: 2026-12-31
---

# Keep wall-clock time and file timestamps

Extend [ADR-0073](0073-validate-native-clock-ids.md) with native clock ID 2 for wall-clock time.
It reports nanoseconds since 1970 as the monotonic count plus a signed offset. The offset starts at
zero because no real-time clock driver is in use yet, so a fresh boot starts at the epoch.
`clock_gettime` and `clock_getres` accept ID 2. Slot 84, `clock_settime`, accepts only ID 2 and
effective root. `clock_nanosleep` keeps IDs 0 and 1 because absolute sleeps do not yet follow clock
changes. IDs 0 and 1 keep their monotonic meaning.

Every inode records access, modification and status-change times in wall-clock nanoseconds.
A new inode starts with the current time in all three. Data changes from writes and size changes
update the modification and status-change times. Mode, owner, link and directory entry changes
update the status-change time. Directory entry changes also update the directory's modification time.
Reads of mutable ramfs files follow Linux `relatime`. They update the access time only when it is not
newer than the modification or status-change time. Device and pipe inodes keep their creation times.

The native `stat` record grows from 48 to 72 bytes with the three times after `st_dev`. Slots 196 and
197, `utimens` and `futimens`, take two native nanosecond values for access and modification time.
`0xFFFFFFFFFFFFFFFF` requests the current time and `0xFFFFFFFFFFFFFFFE` omits a value. A null array
sets both to the current time. Only the owner or effective root may set explicit times. Write access
also allows setting both to the current time. Any update sets the status-change time to the current
time. mlibc converts `timespec` values. It rejects negative seconds and nanoseconds outside the
valid range with `EINVAL`. Native callers pass exact nanoseconds.
