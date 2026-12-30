---
status: accepted
date: 2026-12-30
---

# Preserve stack guard gaps

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), the kernel address space reserves
one unmapped user page below the lowest address of each contiguous run of `STACK` VMAs. Adjacent
stack fragments may touch. No VMAs may overlap. A non-stack mapping may end at the start of the
gap or begin at the top of the stack. The gap has no VMA, backing, access rights or resident page.

Check this boundary in either insertion order, including ELF and native domain setup, anonymous
and Memory Object mappings, heap resize and fork replay. Derive it from the current VMA bounds.
Fork needs no extra allocation or per-thread guard state. A conflicting hint follows the usual
cursor fallback. Failed admission leaves the cursor and program break unchanged.

Stack growth may consume the old gap only after checking the entire extension and the new gap
under the VM and VMA list locks. Publish the lower bound only after demand paging succeeds.
Keep the gap even at the stack size limit.

Reject removal of any stack fragment, even an exact match, before changing metadata or page tables.
The address space releases its stack on teardown. Preserve [ADR-0039](0039-unmap-mmap-ranges-in-the-address-space.md)
for other eligible mappings. This decision leaves per-thread stack ownership open.
