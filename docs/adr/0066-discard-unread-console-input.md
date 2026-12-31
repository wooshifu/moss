---
status: accepted
date: 2026-12-30
---

# Discard unread console input

Extend [console mode control](0064-control-console-echo-and-input-mode.md)
with `tcflush(fd, TCIFLUSH)`. Use the existing console ioctl path and reserve
`MOSS_IOCTL_FLUSH_INPUT` (0x4d05) with a zero argument. Reject a nonzero argument
before consuming input. Input belongs to the terminal across opens and duplicates.
The operation leaves the mode, output, registered waiters and bytes already
delivered to readers alone.

The console driver owns both the software queue and UART receive path. Discard
input under the same lock as readers and the interrupt handler, including the
polling path on RV64. A continuous sender must not hold the lock indefinitely.
Return `EAGAIN` if the bounded drain cannot observe an empty receiver. Earlier
bytes may already have been discarded. Input arriving after the empty observation
remains available. Unsupported output flushes return `ENOTSUP`. Full output
draining and foreground process groups remain separate work.
