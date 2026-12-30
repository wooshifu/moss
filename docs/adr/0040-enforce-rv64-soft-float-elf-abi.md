---
status: accepted
date: 2026-12-30
---

# Enforce the RV64 soft-float ELF ABI

Moss builds RV64 userspace for `rv64imac/lp64`. The ELF machine ID alone also matches
executables that pass arguments in floating-point registers, which this ABI does not support.

Require `(e_flags & EF_RISCV_FLOAT_ABI) == 0` on both RV64 ELF paths. The mask is
`0x6`. Reject single (`0x2`), double (`0x4`) and quad (`0x6`). Accept soft-float with
or without `EF_RISCV_RVC` (`0x1`), since the target supports compressed instructions.

Under [ADR-0036](0036-develop-a-general-purpose-hybrid-kernel.md), the kernel owns ordinary
ELF `exec` and returns `ENOEXEC` before replacing the address space. The native Loader Service
checks the sealed image independently and returns `MOSS_LOADER_BAD_IMAGE` before requesting
code approval or spawning an Execution Domain.

Leave other flag bits and the ARM64 and x64 checks unchanged. The float ABI field describes
the calling convention. It cannot establish which instructions the executable uses.
