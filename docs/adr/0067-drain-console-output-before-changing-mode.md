---
status: accepted
date: 2026-12-30
---

# Drain console output before changing mode

Use the [VFS writer queue](0045-serialize-console-writers-in-vfs.md) for
`tcdrain` and deferred [terminal mode changes](0064-control-console-echo-and-input-mode.md).
Keep the open file description and writer ownership until completion. Enable interrupts
while waiting for the transmit FIFO and shift register to empty. Raw diagnostics and
echo keep their existing independent access to the UART.

Use one ioctl per operation. `MOSS_IOCTL_DRAIN_OUTPUT` (0x4d06) takes zero.
`MOSS_IOCTL_SET_MODE_DRAIN` (0x4d07) and `MOSS_IOCTL_SET_MODE_FLUSH` (0x4d08)
take the same mode word as `MOSS_IOCTL_SET_MODE`. Reject invalid arguments before
waiting or consuming input. Both mode changes wait for output. Only `TCSAFLUSH`
then [discards unread input](0066-discard-unread-console-input.md).
Publish the mode only after all requested operations succeed.

A competing writer or a busy UART can return `EAGAIN` on a nonblocking descriptor.
Blocking waits are interruptible. Limit polling after writer acquisition to one second
and report `EIO` if the UART still shows outstanding data. A failed input flush
can discard some bytes. Output discard remains unsupported.
