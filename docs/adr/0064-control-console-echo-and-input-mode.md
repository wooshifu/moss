---
status: accepted
date: 2026-12-30
---

# Control console echo and input mode

Managed BusyBox ash uses `tcgetattr` and `tcsetattr(TCSANOW)` for `read -s` and
`read -n`. Keep the terminal settings with the kernel console under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md). All opens, duplicates
and inherited descriptors see one atomic mode. Check the mode when a byte arrives.
Preserve the existing echo, line editing and CR-to-LF translation by default.
Disabling echo suppresses all input feedback, including erase and newline.
Noncanonical input returns after one byte and bypasses line editing.

Use scalar native ioctl commands `MOSS_IOCTL_GET_MODE` (0x4d03, zero argument)
and `MOSS_IOCTL_SET_MODE` (0x4d04, complete mode word). The low three bits are
`MOSS_TTY_ECHO`, `MOSS_TTY_ICANON` and `MOSS_TTY_ICRNL` respectively. Reject
unknown bits. Keep `MOSS_IOCTL_TRY_GETC` as the existing direct raw input path.

Translate only supported settings in mlibc. Report eight-bit characters,
`VMIN=1`, `VTIME=0` and the three flags. Reject unimplemented settings before
changing the terminal. This preserves Moss's existing bounded line reads.
Complete POSIX line buffering, drain/flush, foreground session ownership,
terminal-generated signals and managed group translation remain separate work.
