# VFS regression lessons

## Copy each contiguous pipe span once

2026-12-31, RV64 Debug CTest `moss-functional-users`, report `1798659521269420307`.
A 65,600-byte streaming check exposed the cost of taking a VM copy lease for
each byte. The guest reached `end` but the five-second outer timeout interrupted
reporting. Shorter transfers hid the cost. Moving the writer to a second CPU did
not materially change it. Run `uv run ctest --preset riscv64-debug-test -j 1
-R '^moss-functional-users$'` and `vfs/pipe_edges`. The latter requires two
copy calls across wrap, a short second copy and an intact unread suffix.
The original scheduling delay at the deadline remains unattributed.

## Preserve the source across overlapping shared file transfers

2026-12-31, ARM64 RelWithDebInfo, catalog 136, `users.libc/static_runtime`, mask `0x8300`.
Earlier checks used distinct file and buffer storage. With `ABC` straddling a page boundary,
copying `AB` one byte to the right through the file's own mapping produced `AAA` instead
of `AAB` for both `pread` and `pwrite`. Per-page copying cannot protect the next chunk.
See [ADR-0072](../../docs/adr/0072-preserve-overlapping-ramfs-transfers.md). Run
`uv run scripts/kernel_validation.py run --manifest build/arm64-relwithdebinfo/moss-artifacts.json
--workload users.libc --workload syscall_contracts` for overlap, short transfers and heap recovery.

## Enumerate mount points alongside ordinary directory entries

2026-12-30, `arm64-debug` report `1798584360361823314`, `users.libc/static_runtime`,
mask `0x8600`. Path lookup could reach `/dev/shm` while `readdir("/dev")` omitted
`shm`. The old checks counted entries or looked for `null` and missed all child mounts.
Use separate cookies for static mounts because inode numbers are local to a filesystem.
Run `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json
--workload users.libc --workload vfs`. The [directory test](../test/validation/vfs.cpp)
also verifies retry through a duplicate descriptor after a failed mount entry copyout.

## Keep short writes from clearing existing bytes

2026-12-30, `arm64-debug` report `1798583544477739449`, `users.uaccess/partial_write`,
mask `0x101000`. A cross-page input fault returned four bytes and moved the offset by
four, yet overwrote the remaining file bytes with zeros. The old pipe test could only
observe the published prefix. The user copy helper clears its uncopied suffix, so copy
into scratch storage before committing an overwrite. The [regression](../userspace/validation/uaccess.c)
checks a short write and a first-byte fault against both heap and shared backing.
Run `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json
--workload users.uaccess`. Prepare both files before exhausting RAM so the test uses
one pressure interval and keeps its original deadline.

## Keep one process image for every piece of an I/O request

2026-12-30, `arm64-debug` reports `1798581625663750881` and `1798581680607441593`.
Holding each page stable during a copy still allowed two copies in one syscall to use
different images. A single contiguous transfer hid the problem. In
[`filesystem_syscall_paths`](../test/validation/core_syscall.cpp), switch the published
image and local root after the first byte of a wrapped pipe write and a two-byte read.
Use distinct replacement data for each direction so a misplaced read cannot restore
the replacement's original bytes by coincidence. Run `uv run scripts/kernel_validation.py
run --manifest build/arm64-debug/moss-artifacts.json --workload syscall_contracts`.
The [synchronous copy contract](../../docs/adr/0044-bind-io-to-one-address-space.md)
retains one image through VFS return.

## Serialize console writes across independent file descriptions

2026-12-30, `arm64-debug` production run `6zumb5_n` and `riscv64-debug` run `p4x82pem`.
The supervisor's restart output split the shell prompt. A per-file guard could not coordinate
separate opens of the same console. The production script timed out despite successful service
recovery. [Shared ownership](../../docs/adr/0045-serialize-console-writers-in-vfs.md) coordinates
task writes while allowing UART interrupts. Run `uv run scripts/check_production_boot.py
--manifest build/arm64-debug/moss-artifacts.json` and the `vfs` and `vfs.smp` workloads.
