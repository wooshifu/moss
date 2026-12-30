---
status: accepted
date: 2026-12-30
---

# Keep storage requests bounded and owned

The first storage path follows [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md).
The kernel owns device access, transfer ordering and the lifetime of every in-flight buffer.
Use synchronous whole-sector transfers with checked 64-bit logical block addresses. Validate
offset, length and medium capacity before issuing a request. Report read-only media and
unsupported flush explicitly. A successful write alone makes no durability promise.

Use firmware resources for BCM2835 SDHOST. Require a confirmed clock and pin configuration
before changing controller state. Use bounded polling and programmed I/O while IRQ and DMA
ownership remain unresolved. Keep discovery independent of media readiness. Absence, an
unsupported controller or a failed optional probe must leave the initramfs boot path usable.

Use disposable media for write and recovery tests. Never autoformat an unknown medium.
QEMU storage exercises the same sector and persistence semantics as board storage. Keep
controller-specific results, physical media tests and power-cycle evidence separate.
