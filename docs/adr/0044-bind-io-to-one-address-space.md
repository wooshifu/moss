---
status: accepted
date: 2026-12-30
---

# Bind synchronous I/O to one address space

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), a single kernel VFS operation can
copy a user buffer in several pieces. A pipe reads one byte at a time and a write can wrap around
the ring. Looking up the process image for each piece can split one transfer across two images.

The syscall retains one `AddressSpace` from range validation through the return of the synchronous
VFS operation, including any wait. It passes a borrowed context and a copy function to `InputBuffer`
or `OutputBuffer`. VFS must finish using the view before returning. It needs no process dependency.
Keep kernel buffers and context-free copy callbacks available to existing callers.

Release publication and VMA list locks before entering VFS. Each copy still checks the mapping under
the existing VM transaction. Preserve short transfers and fault handling if a mapping changes.
Retaining the image grants no long-term page pin and does not authorize shared-thread exec.

Exercise both directions through a wrapped pipe write and a two-byte read. Replace the published
image and the local root during the first copy of each syscall. All bytes must come from or reach
the admitted image, the replacement must stay unchanged, and cleanup must restore resource counts.
