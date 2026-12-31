---
status: accepted
date: 2026-12-30
---

# Wait for ordinary descriptor readiness in the kernel

Keep readiness with the ordinary open file description under
[ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md). Use the reserved `SYS_POLL` slot 108.
The input is an array of up to 256 eight-byte records with a signed 32-bit descriptor and
two 16-bit event masks, a count and a signed millisecond timeout. Ignore negative descriptors.
Report invalid descriptors, errors and hangups even when the caller requests no events.
Return the number of entries with events, including repeated descriptors. Only write `revents`.

Retain one image as in [ADR-0044](0044-bind-io-to-one-address-space.md). Snapshot the request
once and take a file reference for each probe. Release file references before sleeping.
The VFS probes readiness under the lock protecting the device state. A probe consumes no input.
Pipe state changes and interrupt-driven console input notify the kernel. The kernel compares
a change counter taken before probing with its value after waiter registration.
The queue serializes registration with notification. Recheck readiness after a wake.

Share the notification queue across descriptors initially. Unrelated wakes can cause extra scans.
Use a monotonic deadline across retries and the existing interruptible sleep handoff.
Only the polled UART needs a periodic recheck. Remove the waiter and synchronize timer
cancellation before returning. Verify timeout, interruption, failed user copies, pipe closure,
buffered data and independent duplicate entries through ordinary applications.
