---
status: accepted
date: 2026-12-30
---

# Handle canonical console EOF in VFS

BusyBox cat and interactive shells need a way to finish reading a console
without closing the terminal. Keep interpretation with the existing
[console input modes](0064-control-console-echo-and-input-mode.md). The
kernel checks each byte against the shared mode. Both ordinary and managed
processes use this path.

In canonical mode, consume Ctrl-D (0x04) without echoing or copying it.
Return the bytes accumulated by the current read, or zero when empty.
Later reads can receive more data. Noncanonical reads and direct raw input
still deliver 0x04 as data. This preserves the existing bounded read model.

Report the fixed character through mlibc `c_cc[VEOF]`. Reject other values
before changing mode, draining output or discarding input. Applications
setting attributes should start with `tcgetattr`. An all-zero control array
with only `VMIN=1` no longer describes a supported configuration.
No new ioctl, mode bit or foreground process group is required.
