# Kernel sources and shared interfaces

Inherit the [repository rules](../AGENTS.md). The module rules below apply to production kernel C++.
[Validation translation units](test/AGENTS.md) and [userspace C](userspace/AGENTS.md) have separate build rules.

## Modules and linking

- Use freestanding C++26 modules, concepts and constraints. No standard library, exceptions or RTTI. Reuse `moss.std`,
  `moss.types` and `moss.result`. Use `CamelCase` for types, `lower_case` for functions, variables and namespaces,
  and `lower_case_` for private and protected members.
- Follow [moss-cpp-modules](../.claude/skills/moss-cpp-modules/SKILL.md). Use one `.cppm` below 500 lines and
  partitions above 1,000 lines. In between, follow the existing layout. Register interfaces under
  `PUBLIC FILE_SET CXX_MODULES` and implementation `.cpp` files as `PRIVATE`. Put imports immediately after the
  module declaration. Include shared C headers through the Global Module Fragment.
- Keep kernel modules as OBJECT libraries with acyclic dependencies. Static archives can drop entry points referenced
  only by assembly or vector tables. For architecture changes, check `MOSS_TARGET_ARCH` source selection,
  `MOSS_ARCH_*` branches and [linker scripts](linker/).

## Changes across boundaries

- The [C ABI](abi/include/moss/) is shared by the kernel and userspace. Keep existing
  [syscall numbers](abi/include/moss/syscall_numbers.def) stable. Check the
  [kernel enum](kernel/src/kernel-syscall_table.cppm), [userspace wrappers](userspace/syscall.h) and mlibc consumers.
  Use `Result<T, E>` or `KernelResult<T>` (`Result<T, ErrorCode>`) internally. Preserve the errno mapping at the
  syscall boundary.
- For concurrency, resource or authority changes, identify who owns each resource and when it is published or released.
  Check interruption, cancellation, concurrent exit, partial success and rollback. Exercise permissions and resource
  counts through production paths with the relevant [kernel suites](test/AGENTS.md) and userspace consumers.
