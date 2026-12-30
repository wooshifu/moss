---
status: accepted
date: 2026-12-30
---

# Parse firmware into caller-owned platform data

Under [ADR-0005](0005-generic-kernels-and-independent-runners.md), the boot CPU populates
the platform description before other processors use it. The firmware parser and CPU topology
helpers accept a destination so an independent parse can never temporarily replace live interrupt
controller addresses. The boot entry points retain their existing default destination.

The caller owns the destination and the DTB backing its borrowed strings. Validation supplies
private storage for each tree, including rejected trees. Masking the caller's interrupts alone
cannot keep other CPUs from observing writes to shared platform data.
