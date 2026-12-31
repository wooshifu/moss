---
status: accepted
date: 2026-12-30
---

# Discard pending canonical input with Ctrl-U

BusyBox `cat` reads from the same console as ordinary POSIX programs.
Keep line editing in VFS alongside [canonical EOF](0068-handle-canonical-console-eof.md).
In canonical mode Ctrl-U (0x15) discards the bytes accumulated by this read,
including an empty prefix. Continue reading until the usual completion
condition. Echo `^U` and a newline only when echo is enabled. Noncanonical
mode delivers the literal byte.

The existing bounded read cannot retract bytes returned by an earlier read.
This change does not add line buffering across calls or modify Ctrl-C handling.
mlibc reports fixed `c_cc[VKILL]` and rejects a different value before applying
any terminal action. Programs should use the settings returned by `tcgetattr`.
