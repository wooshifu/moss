---
status: accepted
date: 2026-12-30
---

# Serialize console writers in VFS

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), ordinary console writes
from independent open file descriptions share one output stream. Give one VFS writer ownership
until the write completes or a copy fault ends the transfer. Return zero immediately for empty
writes. Other writers use the existing interruptible I/O wait protocol or receive EAGAIN when
nonblocking. Drop ownership and wake waiters on both success and copy failure.

Hold the IRQ spin lock only when changing ownership or registering a waiter. Leave interrupts
enabled between UART bytes so reception can progress. Keep raw diagnostic output and input echo
independent of task waits. A sequence of separate writes does not constitute a single record.
