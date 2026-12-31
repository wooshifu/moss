# Userspace regression lessons

## Finish SMP rendezvous before reporting inherited state failures

2026-12-30, x64 Debug, catalog 132. Clearing XMM15 in the child immediately
before the mode 3 inheritance check timed out both `scheduler.smp` and `vfs.smp`.
Normal fork preserved XMM15 and hid the early exit. CPU 0 waited for a peer
that had already exited. Sample FP state before the first child syscall,
complete the required peer operations, then report exit 97. With the same
injection both suites must report assertion failures and reach protocol end.
See the [SMP failure experiment](../../moss-todo.md#3159-competing-dequeues-and-absent-pages-2026-12-30).

## Keep the runtime underflow operation in the x87 power function

2026-12-30. Fresh Clang 24 x64 Debug builds reported two unsequenced reads of
the same volatile object in [powl.c](../../third_party/mlibc/options/ansi/musl-generic-math/powl.c).
An incremental build reused the math object. Read the factor once and square
that value so the operation can still raise underflow and inexact. Compile
the x64 entry from `compile_commands.json` with `-Werror=unsequenced-volatile`
and check `powl(4.0L, -9000.0L)` and `powl(4.0L, -9000.5L)` in the default
rounding mode. Both must produce positive zero with both flags set.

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

## Pass the native sleep remainder even when unused

2026-12-31, `test_mlibc_managed_fork_retries_parent_attach_on_eagain`. The old
probe accepted a one-argument retry sleep. Successful sleeps never used the
remaining-time register, but an interrupted sleep may write to a non-null
second argument. Use `nanosleep_ns` for delays that discard the remainder.
The regression executes the real wrapper with a host syscall stub, requires a
positive duration and a zero second argument, and still checks the single retry.
Run `uv run python -m pytest scripts/tests/test_userspace_build.py -k managed_fork`.

## Warm the measured instruction path before counting free pages

2026-12-30, `x64-debug` report `1798576352188097200`. The measured interval recovered
15 of 16 pages. Changing code layout moved a cold instruction page into the release interval.
Warming a single library call did not cover all instructions. Exercise the same non-inlined
[measurement](libc_validation.c) twice, retaining the full 16-page checks. Run
`uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json
--workload users.sysinfo` and compare the three free-memory samples.

2026-12-31, recurrence in `users.libc/static_runtime` on x64 Debug after catalog 143 added
runtime cases. Two consecutive `sysconf(_SC_AVPHYS_PAGES)` samples differed by one page, and
releasing the last three shared frames measured two in five runs. The base image passed with the
new kernel. A non-inlined helper now unmaps an untouched page first and then measures the real
release. The three-frame requirement is unchanged. Run the command above with
`--workload users.libc`.

On the same date the ARM64 Debug production boot failed `moss-process.elf monitor-probe` twice
after new mlibc sysdeps shifted the static image. Adding two diagnostic `printf` calls made it pass,
with exactly three pages released. The resident-memory check now repeats the same non-inlined
sequence and measures only the second pass. Run `uv run scripts/check_production_boot.py
--manifest build/arm64-debug/moss-artifacts.json`.

## Declare non-returning syscall wrappers at the call site

2026-12-30, Clang 24. The child path in [vm_fork_inheritance](validation/vm.c) ends in
[`_exit`](syscall.h). Clang checks return paths before inlining, so the wrapper's
`__builtin_unreachable()` alone left a missing-return diagnostic. The freestanding C build
used `-Wall` and still linked. Keep the `noreturn` attribute on the wrapper and check from the repository root.

```sh
clang --target=aarch64-unknown-elf -ffreestanding -O2 -Wall -Werror=return-type \
  -Isrc/userspace -Isrc/abi/include -fsyntax-only src/userspace/validation/vm.c
```

## Filter descriptor-set events before ending the wait

2026-12-30, ARM64 Debug `except121`, `users.libc/static_runtime`, mask `0x3200`.
Filtering an unconditional pipe hangup only after the kernel returned let an exception-only
`pselect` return zero before its deadline. The earlier tests covered readable EOF and zero
timeouts. The [runtime test](libc_validation.c) checks the monotonic lower bound with only
the exception bit set on the same pipe. Run `uv run scripts/kernel_validation.py run
--manifest build/arm64-debug/moss-artifacts.json --workload users.libc`.

## Use the monotonic clock for BusyBox timeouts

2026-12-30, x64 Debug production boots `run-8giy5b6v` and `run-ldlmtez4`.
Ash `read -s -n 1 -t 2` returned immediately before polling the console. Without
`CONFIG_MONOTONIC_SYSCALL`, BusyBox used `gettimeofday` and ignored failure of the
unsupported realtime clock. The redirected read had data ready and missed the issue.
Keep the monotonic option enabled. Run `uv run scripts/check_production_boot.py
--manifest build/x64-debug/moss-artifacts.json` to exercise input sent after the
prompt, silent delivery and restored echo.
