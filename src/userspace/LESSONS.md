# Userspace regression lessons

## Select a filesystem peer from the CPUs present

2026-12-30, `arm64-debug` report `1798579162972939910`. The four-CPU suite hid a hard-coded
CPU 1 in two filesystem fixtures. The one-CPU run failed in `users.libc/static_runtime` with
mask `0xba00`. Run `uv run scripts/kernel_validation.py run --manifest
build/arm64-debug/moss-artifacts.json --cpus 1 --workload users.libc` and repeat with four
CPUs. Require the peer to run on CPU 1 when present and on CPU 0 on a single-CPU system.

## Compile a public client for each new mlibc entry point

2026-12-30, `uv run cmake --build --preset arm64-debug` failed in `libc_validation.c` on
undeclared `madvise` and advice constants. Compiling the sysdep alone missed the Linux
profile guards on the public header and generic wrapper. Build the client with the generated
Moss sysroot and run `users.libc/static_runtime` to check both successful calls and errno.

## Retry transient managed child attachment on the same reservation

2026-12-30, `riscv64-debug` production run `lttnymoy`. The child existed when parent
attachment returned `EAGAIN`. Cleanup reported `EIO`, hiding the transient error. Small
fork tests missed it until concurrent fanout filled the queue. Exercise the real adapter
and verify PID, handle ownership and cleanup with `uv run python -m pytest
scripts/tests/test_userspace_build.py -k managed_fork`.

## Warm the measured instruction path before counting free pages

2026-12-30, `x64-debug` report `1798576352188097200`. The measured interval recovered
15 of 16 pages. Changing code layout moved a cold instruction page into the release interval.
Warming a single library call did not cover all instructions. Exercise the same non-inlined
[measurement](libc_validation.c) twice, retaining the full 16-page checks. Run
`uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json
--workload users.sysinfo` and compare the three free-memory samples.

## Declare non-returning syscall wrappers at the call site

2026-12-30, Clang 24. The child path in [vm_fork_inheritance](validation/vm.c) ends in
[`_exit`](syscall.h). Clang checks return paths before inlining, so the wrapper's
`__builtin_unreachable()` alone left a missing-return diagnostic. The freestanding C build
used `-Wall` and still linked. Keep the `noreturn` attribute on the wrapper and check from the repository root.

```sh
clang --target=aarch64-unknown-elf -ffreestanding -O2 -Wall -Werror=return-type \
  -Isrc/userspace -Isrc/abi/include -fsyntax-only src/userspace/validation/vm.c
```
