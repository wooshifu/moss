# Userspace and services

Inherit the [repository rules](../../AGENTS.md) and [shared ABI rules](../AGENTS.md).

- Trace the actual consumer. Under [ADR-0036](../../docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md), ordinary
  POSIX execution, ELF `exec`, VFS and VM stay in the kernel. Isolated services handle supervision and recovery policy.
  The historical order in the [migration notes](../../docs/native-system-migration.md) is not the current target.
- For protocol changes, check `moss_*_protocol.h`, the service, the [supervisor](moss_init.c) and actual clients.
  Preserve capability rights and test denial, service restart and stale handles. Diagnostic PIDs do not grant authority.
  For ABI changes, check [syscall.h](syscall.h), the [mlibc build](mlibc/CMakeLists.txt) and
  [Moss sysdeps](../../third_party/mlibc/sysdeps/moss/). Record local adaptations in
  [third-party sources](../../docs/third-party-sources.md).
- Keep userspace C compile and link flags separate in [CMakeLists.txt](CMakeLists.txt).
  [gen_initramfs.py](../../scripts/gen_initramfs.py) assembles the production archive, which must boot with
  `MOSS_BUILD_TESTS=OFF`. [gen_validation_initramfs.py](../../scripts/gen_validation_initramfs.py) packages validation
  programs and fixtures separately.
- For userspace tests or private control protocol changes, follow the [validation checklist](../test/AGENTS.md) to
  align the host, kernel and userspace. Verify production boot, service recovery and shell behavior separately with
  [check_production_boot.py](../../scripts/check_production_boot.py) or real applications.
