# Third-Party Source Provenance

This inventory accompanies [ADR-0007](adr/0007-vendor-third-party-sources-with-native-cmake.md). Sources are checked into `third_party/<dependency>/` and built through the [native userspace CMake integration](../src/userspace/mlibc/CMakeLists.txt). The original cached source archives were SHA-256 verified before import on 2026-09-16. Configuration and compilation do not download, extract, patch or rewrite source trees, or invoke Meson or BusyBox Make.

## Pinned Source Inputs

Complete upstream source trees are retained for BusyBox, mlibc and their small supporting dependencies, while compiling only the agreed Moss functionality. compiler-rt is limited to builtins and necessary supporting files, with the required LLVM CMake modules; this does not import the full LLVM project. Original license and attribution files are retained. Unused source does not expand the supported application or architecture profile.

| Dependency | Exact upstream version or commit | Original source | Pinned source archive |
| --- | --- | --- | --- |
| BusyBox | `1.37.0` | [Upstream project](https://busybox.net/) | [busybox-1.37.0.tar.bz2](https://busybox.net/downloads/busybox-1.37.0.tar.bz2) |
| mlibc | `7.0.0`; `7c2a178142625cc9852e59a1a090468c61a62d3b` | [Pinned tree](https://github.com/managarm/mlibc/tree/7c2a178142625cc9852e59a1a090468c61a62d3b) | [Commit archive](https://codeload.github.com/managarm/mlibc/tar.gz/7c2a178142625cc9852e59a1a090468c61a62d3b) |
| frigg | `b0dbea66bc19f7c5546f0039a3be842feb02678c` | [Pinned tree](https://github.com/managarm/frigg/tree/b0dbea66bc19f7c5546f0039a3be842feb02678c) | [Commit archive](https://codeload.github.com/managarm/frigg/tar.gz/b0dbea66bc19f7c5546f0039a3be842feb02678c) |
| libsmarter | `f7d061bc37d485418344452c7ceb28d5df3ba85d` | [Pinned tree](https://github.com/managarm/libsmarter/tree/f7d061bc37d485418344452c7ceb28d5df3ba85d) | [Commit archive](https://codeload.github.com/managarm/libsmarter/tar.gz/f7d061bc37d485418344452c7ceb28d5df3ba85d) |
| freestnd-c-hdrs | `d33711241b46ecb8f2ad33927fcefdcb3ac0162e` | [Pinned tree](https://github.com/osdev0/freestnd-c-hdrs/tree/d33711241b46ecb8f2ad33927fcefdcb3ac0162e) | [Commit archive](https://codeload.github.com/osdev0/freestnd-c-hdrs/tar.gz/d33711241b46ecb8f2ad33927fcefdcb3ac0162e) |
| freestnd-cxx-hdrs | `a6b351e0ab3e74e5789b01fa1447e4cd62373da7` | [Pinned tree](https://github.com/osdev0/freestnd-cxx-hdrs/tree/a6b351e0ab3e74e5789b01fa1447e4cd62373da7) | [Commit archive](https://codeload.github.com/osdev0/freestnd-cxx-hdrs/tar.gz/a6b351e0ab3e74e5789b01fa1447e4cd62373da7) |
| compiler-rt builtins | `20.1.8`; tag `llvmorg-20.1.8` | [Pinned builtins tree](https://github.com/llvm/llvm-project/tree/llvmorg-20.1.8/compiler-rt/lib/builtins) | [compiler-rt-20.1.8.src.tar.xz](https://github.com/llvm/llvm-project/releases/download/llvmorg-20.1.8/compiler-rt-20.1.8.src.tar.xz) |
| LLVM CMake modules | `20.1.8`; tag `llvmorg-20.1.8` | [Pinned CMake tree](https://github.com/llvm/llvm-project/tree/llvmorg-20.1.8/cmake) | [cmake-20.1.8.src.tar.xz](https://github.com/llvm/llvm-project/releases/download/llvmorg-20.1.8/cmake-20.1.8.src.tar.xz) |

The pinned mlibc revision declares `7.0.0` in its [upstream build metadata](https://raw.githubusercontent.com/managarm/mlibc/7c2a178142625cc9852e59a1a090468c61a62d3b/meson.build). The two LLVM archives belong to the [LLVM 20.1.8 release](https://github.com/llvm/llvm-project/releases/tag/llvmorg-20.1.8).

### Original Archive SHA-256

These verified hashes describe the original archives, not extracted directories or locally adapted source trees. Reverify input archives before an update; do not replace these values with hashes of modified Moss sources.

| Dependency | Recorded SHA-256 |
| --- | --- |
| BusyBox | `3311dff32e746499f4df0d5df04d7eb396382d7e108bb9250e7b519b837043a4` |
| mlibc | `22535f15a789b463bf19abb45b6d4aded20cf5f0b207eb43922b2f95e4507603` |
| frigg | `10cbee1dab6e7b0a1ca8d6d59d9eeffab1ed3cf6b0031551fd63a6861cc07a41` |
| libsmarter | `1426e24f3c3c2a08983fad71d461faa415f0ccc1ca432dd80bebe1dac9cc7bce` |
| freestnd-c-hdrs | `d3f0c1e0720dec9da97175eebdc51ac4b9bdd776b5687b2a1ccd97f6e861498e` |
| freestnd-cxx-hdrs | `dc4a44daef5d50a6f9aea0cb7bd2164c208f159d273c51f3ff8334b5bd65ef95` |
| compiler-rt builtins | `15277402f6fd63397c0917a5c7171cda82d16d226094b828c1ed0f58f73b9c69` |
| LLVM CMake modules | `3319203cfd1172bbac50f06fa68e318af84dcb5d65353310c0586354069d6634` |

## In-Repository Layout and Adaptations

| Location | Imported scope and direct Moss changes |
| --- | --- |
| [busybox](../third_party/busybox) | Complete release. `include/platform.h` and `libbb/appletlib.c` retain the Moss compatibility guards. Added native `CMakeLists.txt`, `moss-host-tools/CMakeLists.txt`, explicit `moss-sources.cmake` and resolved `moss.config`. |
| [mlibc](../third_party/mlibc) | Complete commit tree. Added native CMake sources/configuration and `sysdeps/moss` (moved from `src/userspace/mlibc/sysdeps`, with demo ABI headers). `options/ansi/generic/file-io.cpp` avoids seeking when there is no buffered offset to undo; RV64 `setjmp.S` guards floating-point saves/restores for the soft-float ABI. [The x87 `powl` implementation](../third_party/mlibc/options/ansi/musl-generic-math/powl.c) reads the volatile underflow factor once before squaring it. No upstream Meson rewrite is required. |
| [frigg](../third_party/frigg), [libsmarter](../third_party/libsmarter), [freestnd-c-hdrs](../third_party/freestnd-c-hdrs), [freestnd-cxx-hdrs](../third_party/freestnd-cxx-hdrs) | Complete, unmodified commit archives, including licenses, documentation and unused architecture headers. Used as header dependencies. |
| [compiler-rt](../third_party/compiler-rt) | `lib/builtins/`, `cmake/`, `include/`, `LICENSE.TXT`, `CREDITS.TXT`, `README.txt`, `Maintainers.md` from the compiler-rt archive; added a small native CMake entry point. Upstream builtins CMake targets run inside the same build graph. Sanitizers, tests and other runtimes are not imported. |
| [cmake](../third_party/cmake) | Complete LLVM CMake archive, including license; used by compiler-rt. This is not an LLVM compiler source checkout. |

Upstream Meson, Make/Kbuild, wrap files and download helpers remain in the complete source snapshots for reference. They are not the active Moss build path. There are no source submodules or generated-source caches to populate before compilation.

## Native Build Contract

The [Moss mlibc adapter](../third_party/mlibc/sysdeps/moss/sysdeps.cpp) passes file status changes through
`F_SETFL`. Both `pipe` and `pipe2` use the two-int copyout in
[ADR-0037](adr/0037-publish-pipe-flags-with-descriptors.md) so a failed user copy rolls back the pair.
The [mlibc wrappers](../third_party/mlibc/options/posix/generic/unistd.cpp) pass zero flags for `pipe` and
the caller's flags for `pipe2` to `SYS_PIPE2`. The [kernel VFS](../src/vfs/src/vfs_syscall.cpp) accepts
`O_NONBLOCK` and `O_CLOEXEC` separately or together, applies them to both ends and rejects other pipe flags
with `EINVAL`. `F_SETFL` updates `O_APPEND` and `O_NONBLOCK` on the shared open file description.
`F_SETFD` controls `FD_CLOEXEC` per descriptor.

The [poll adapter](adr/0060-wait-for-ordinary-descriptor-readiness.md) checks the target record
layout and event masks against the [Moss ABI](../src/abi/include/moss/poll.h). Ordinary `read`,
`write` and `poll` share the kernel descriptor table, including in managed ash. The
[masked wait](adr/0061-share-poll-waits-with-atomic-signal-masks.md) uses slot 190 with
nanosecond timeouts. Both `select` and `pselect` translate descriptor sets into at most
256 records and count bits across the returned sets. The native mask represents signals
1 through 31. The [signal adapters](adr/0062-reuse-signal-waits-and-inspect-pending-signals.md)
implement `pause` and `sigsuspend` with an indefinite wait on zero descriptors. The latter
supplies a temporary mask. `sigpending` converts the blocked pending bits from slot 191
to the public `sigset_t`. Interactive BusyBox `top` waits for console
input through slot 108 and still consumes each raw key with `MOSS_IOCTL_TRY_GETC`.

[Console mode control](adr/0064-control-console-echo-and-input-mode.md) uses one
[native ioctl](../src/abi/include/moss/terminal.h) per `tcgetattr`, `tcsetattr` or `tcdrain` call.
`TCSANOW` applies the mode immediately. [Deferred changes](adr/0067-drain-console-output-before-changing-mode.md)
drain output before applying the mode. `TCSADRAIN` keeps unread input and `TCSAFLUSH` discards it
after the drain. `tcdrain` passes zero to `MOSS_IOCTL_DRAIN_OUTPUT` and leaves input and mode unchanged.
[`tcflush(TCIFLUSH)`](adr/0066-discard-unread-console-input.md) discards unread input on the
same terminal. Output flush selectors return `ENOTSUP` and unknown selectors return `EINVAL`.
The adapter supports echo, canonical editing, CR-to-LF conversion, eight-bit input,
`VMIN=1`, `VTIME=0`, [fixed `VEOF=4`](adr/0068-handle-canonical-console-eof.md) and
[fixed `VKILL=21`](adr/0069-discard-canonical-input-with-ctrl-u.md). Unsupported settings
and unknown actions return `EINVAL` before any ioctl.
Managed ash uses `tcgetattr` and `tcsetattr(TCSANOW)` for `read -s` and `read -n`.
The [BusyBox profile](../third_party/busybox/moss.config)
enables `CONFIG_MONOTONIC_SYSCALL` so timeouts ignore wall-clock changes. `CLOCK_REALTIME`, `clock_settime`,
`utimensat`, `futimens` and `stat` times use [ADR-0075](adr/0075-keep-wall-clock-time-and-file-timestamps.md).

The `setuid`, `setgid`, `seteuid` and `setegid` adapters use the production syscall slots in
[ADR-0038](adr/0038-keep-posix-credentials-in-process.md). The kernel retains the saved IDs across effective-only changes.
`access` calls `SYS_ACCESS` to check path permissions using the caller's real user and group IDs.
`faccessat` requires zero flags and either an absolute path or `AT_FDCWD`. It delegates these checks to
`access` and returns `ENOSYS` for other requests.
`chmod`, `fchmod`, `umask` and the path and descriptor forms of `fchownat` use the
[ADR-0074](adr/0074-change-file-modes-owners-and-set-id-execution.md) slots. `fchmodat` and path `fchownat` accept
the same directories as `faccessat`. `fchmodat` returns `ENOTSUP` for `AT_SYMLINK_NOFOLLOW`, as Linux does without
`fchmodat2`. `lchown` and `utimensat` with `AT_SYMLINK_NOFOLLOW` pass native flag 1. `link`, `symlink` and
`readlink` use the [ADR-0076](adr/0076-link-ramfs-names.md) slots.
`getrlimit`, `setrlimit`, `getrusage` and `times` use the [ADR-0078](adr/0078-report-resource-limits-and-cpu-usage.md)
slots. `sysconf(_SC_CLK_TCK)` returns 100, matching the `times` adapter.

[Ordinary process groups](adr/0056-control-ordinary-process-groups-in-the-kernel.md) use
`SYS_SETPGID` (slot 188) for both arguments. Slot 26 keeps its zero-argument behavior.
Callers with a managed session send the existing Process Service request. Under
[ADR-0057](adr/0057-observe-committed-exec-through-domain-inspection.md), the adapter translates
`MOSS_PROCESS_CHILD_EXECUTED` to `EACCES` and retains `EPERM` for session restrictions.

Under [ADR-0049](adr/0049-include-supplementary-groups-in-access-checks.md), `getgroups` uses
`SYS_GETGROUPS` (slot 186) and `setgroups` uses `SYS_SETGROUPS` (slot 187). The list starts empty and holds
up to eight 32-bit group IDs (`NGROUPS_MAX`). It preserves order and duplicates. The kernel never adds the
primary group implicitly. `getgroups(0, NULL)` returns the count. A short nonzero buffer fails with `EINVAL`
before any copy. Replacing the list or clearing it with `setgroups(0, NULL)` requires effective UID zero
(`EPERM` otherwise). An oversized list or the reserved all-ones ID yields `EINVAL`. A failed update leaves
the list intact. Fork and native spawn copy the list. Ordinary `exec` and primary ID changes preserve it.

VFS includes supplementary groups alongside real IDs for `access` and effective IDs for other path operations.
At each directory and at the target, VFS selects owner bits first, then group bits for any matching group,
then other bits. New files take the creator's primary group.

[Positioned I/O](adr/0071-position-regular-file-io.md) uses `SYS_PREAD` (192) and
`SYS_PWRITE` (193) with a signed 64-bit offset. Both preserve the shared open position.
`pwrite` honors its explicit offset on `O_APPEND` descriptions. A following `write`
still appends. Nonseekable streams return `ESPIPE`. Archive files support reads
and mutable ramfs files support both directions.

The [ramfs resize contract](adr/0053-resize-mutable-ramfs-files.md) uses slots 54 and 55
for `truncate` and `ftruncate`. The first checks the path with effective credentials.
The second uses a writable open description, including after unlink. Both keep file offsets,
zero newly visible bytes and preserve contents on allocation failure. BusyBox redirection
uses the same resize operation through `O_TRUNC`.

The `mmap` adapter forwards all six arguments to the [kernel](../src/kernel/src/memory_mapping.cpp).
Private file mappings require readable regular files and a page-aligned nonnegative offset.
[Archive mappings](adr/0052-map-private-initramfs-files.md) borrow reserved bytes.
[Mutable private mappings](adr/0055-snapshot-private-ramfs-mappings.md) snapshot the selected
range at admission. A private write changes only the caller's copy. The last page is zero-filled
past EOF. Accessing [a whole page past EOF](adr/0058-fault-on-whole-pages-past-end-of-file.md)
raises `SIGBUS` if the mapping permits the access. Shared archive mappings and devices yield
`ENODEV`. A private snapshot survives file resize, unlink and descriptor reuse.

[Shared ramfs mappings](adr/0054-share-ramfs-pages-with-mappings.md) require a readable
description. A read-only descriptor also limits later `mprotect` requests. The mlibc
`shm_open` and `shm_unlink` wrappers use the volatile `/dev/shm` mount. Moss preserves
`O_CLOEXEC` and `O_NONBLOCK`. Its open adapter translates each architecture's `O_NOFOLLOW` to the native
bit, so a final link fails with `ELOOP`. Unlink and name reuse leave the original mapping intact.

With live `MAP_SHARED` mappings, ramfs files and `/dev/shm` objects can
[grow across page boundaries](adr/0063-grow-live-shared-ramfs-mappings.md) and
[shrink to zero](adr/0070-revoke-truncated-shared-ramfs-pages.md). `truncate`, `ftruncate` and
`O_TRUNC` preserve the backing object, open file positions, mapping ranges, offsets and protections.
Shrinking clears the [unused tail of the final page](adr/0059-resize-the-final-shared-ramfs-page-in-place.md)
and revokes whole pages past EOF in every shared view. Access to those pages raises `SIGBUS`
if permissions allow it. When `ftruncate` grows the file again, newly exposed bytes read as zero.

Anonymous mappings require fd `-1` and offset zero.
The kernel accepts `MAP_PRIVATE | MAP_ANONYMOUS` or
`MAP_SHARED | MAP_ANONYMOUS` through `SYS_MMAP` and rejects `PROT_EXEC` with `EACCES`. For shared mappings it
allocates and zeroes an unnamed set of shared frames up front. Parent and child share those pages
across `fork`, including pages first touched after the fork. `munmap` uses `SYS_MUNMAP` and can remove part of
any mapping. [Sparse requests](adr/0047-ignore-holes-when-unmapping-anonymous-memory.md) skip
unmapped pages inside a valid user interval.

The `VmProtect` adapter forwards `mprotect(address, length, prot)` to `SYS_MPROTECT` (slot 62).
The [mlibc wrapper](../third_party/mlibc/options/posix/generic/sys-mman.cpp) returns zero on success
or `-1` with `errno` set on failure.
[ADR-0050](adr/0050-change-anonymous-mapping-permissions.md) requires a page-aligned start and rounds a
positive length up to whole pages. Private and shared anonymous mappings allow `PROT_NONE`, `PROT_READ`
and `PROT_WRITE`. Write implies read. Invalid ranges or unknown flags yield `EINVAL`. Holes and allocation
failures yield `ENOMEM`. `PROT_EXEC`, non-`mmap` regions and requests exceeding a Memory Object alias's
original permissions yield `EACCES`. A failed request leaves the whole range unchanged.

`PROT_NONE` preserves resident pages without faulting in absent pages. Restoring write access after
`fork` preserves copy-on-write for private pages and sharing for shared pages.

The static profile enables `__MLIBC_MADVISE_OPTION` in the public
[`sys/mman.h`](../third_party/mlibc/options/posix/include/sys/mman.h) and its generic wrapper.
With `_DEFAULT_SOURCE`, [`MADV_DONTNEED`](adr/0051-discard-private-anonymous-pages.md)
uses slot 67 to discard private anonymous pages. The next access receives zeroes.
Other advice, shared objects and file mappings return `EINVAL`. Gaps return `ENOMEM`.
`posix_madvise` remains separate and cannot discard private data.

The [group checks](../moss-todo.md#3122-supplementary-groups-and-production-recovery-2026-12-30)
and [anonymous protection checks](../moss-todo.md#3123-anonymous-mapping-permissions-2026-12-30)
passed on QEMU. Physical Raspberry Pi 3B+ acceptance remains open.

On managed fork the parent retries a transient `EAGAIN` from child attachment with the same
reservation and domain. Retries are bounded. A failed attachment retains the existing cleanup
path. The delay uses `nanosleep_ns` to pass an explicit null remaining-time pointer,
while the public sleep adapter keeps its writable remainder. The
[host test](../scripts/tests/test_userspace_build.py) injects the transient error and
checks both native sleep arguments.

ARM64, x64 and RV64 use static mlibc. The [BusyBox configuration](../third_party/busybox/moss.config) and
[CMake source list](../third_party/busybox/moss-sources.cmake) select 36 BusyBox applets including both shell names
(`ash` and `sh`), `basename`, `cat`, `chgrp`, `chmod`, `chown`, `cmp`, `cp`, `cut`, `date`, `dirname`, `find`, `free`,
`grep`, `head`, `kill`, `ln`, `ls`, `mkdir`, `mv`, `nproc`, `ps`, `readlink`, `rm`, `rmdir`, `sleep`, `sort`, `sync`,
`tee`, `top`, `touch`, `tr`, `uname`, `uniq` and `wc`. `ls -l` shows timestamps and link targets.
Ash supplies `echo`, `printf` and `test` as builtins. `find` supports name, path, type and size filters, depth
bounds, Boolean expressions and NUL-delimited output. Time filters, execution, deletion and the `sed` applet
are disabled. Verbose command help is uncompressed.

`nproc` counts CPUs in the caller's affinity mask. `nproc --all` uses `sysconf(_SC_NPROCESSORS_CONF)`.
The mlibc `sysconf` CPU and page counts and the `sysinfo` memory figures used by `free` come from `SYS_SYSTEM_INFO`.
`ps` and `top` use the [Moss monitoring adapters](../src/abi/include/moss/monitor.h) to query the Process Service
for process data. `top` also reads system counters and console input through these adapters. `sleep` uses
the mlibc adapter for `SYS_NANOSLEEP`.

The production initramfs contains `/init.elf`, `/code-authority-service.elf`, `/file-service.elf`,
`/namespace-service.elf`, `/process-service.elf`, `/pipe-service.elf`, `/console-service.elf`,
`/moss-file.elf`, `/moss-process.elf`, `/moss-domain.elf`, `/busybox.elf`, `/loader-service.elf`,
`/loader_probe.elf` and `/loader_libc_probe.elf`.

The embedded init trampoline starts `/init.elf`, which launches the capability-backed services and supervises interactive ash with `PATH=/`. `/moss-file.elf` opens `/scratch` through the namespace service and reads or writes through the returned file endpoint, independently of the kernel VFS. The Code Authority Service receives only delegated approval rights and requests from the supervisor; executable policy for ordinary programs remains pending. The validation initramfs instead provides `/validation.elf`, including the signal regression cases, which the same trampoline selects first. Standalone shell applet lookup re-executes `/busybox.elf`, so selected commands and `sh` work without applet symlinks or `/proc/self/exe`. Job control and a terminal line editor remain disabled. RV64 uses `rv64imac/lp64`; builtins supply compiler-generated arithmetic helpers, including the soft-float helpers needed by mlibc. There is no dynamic linker or Linux binary-compatibility promise.

The namespace service resolves flat root names and delegates per-file SEND authority. Lookup of a missing name
fails unless the client requests creation. The supervisor passes the file service read-only access to the boot
archive through a Memory Object. The [file service](../src/userspace/moss_file_service.c) enforces separate
[protocol limits](../src/userspace/moss_file_protocol.h) for boot files and volatile storage.

- Up to 64 read-only regular files map directly into the boot archive. Writable opens fail.
- The 16 volatile File Object slots include `/scratch`, unlisted objects and sealed snapshots. A snapshot of
  a boot file uses a slot but shares the archive bytes.
- The 16 MiB content budget covers all volatile files. The service charges each file's allocated capacity
  in 4 KiB pages. Boot archive bytes consume none of this budget. Each positional read or write transfers
  at most one 4 KiB page through a Memory Object with restricted mapping rights.

The Loader self-test uses snapshots of boot File Objects for its probes. Restarting the namespace service
preserves file objects. Restarting the file service reloads boot files and loses volatile contents. The
supervisor restarts dependent services and the shell with new endpoint capabilities after either failure.
Ordinary executable loading and BusyBox file operations use the kernel VFS under
[ADR-0036](adr/0036-develop-a-general-purpose-hybrid-kernel.md).

The checked-in [mlibc source and header lists](../third_party/mlibc/moss-sources.cmake) derive from the
pinned static profile. Builds do not regenerate the mlibc or BusyBox source lists from Meson or Kbuild.
Enabling an additional libc option or applet requires updating the profile, selected sources, generated-header
dependencies and runtime coverage together. Arbitrary BusyBox `.config` files are unsupported.

mlibc headers and configuration are generated/copied into the build sysroot. Its math, regex and static-runtime objects feed `libc.a`. Two host-native BusyBox generators produce the applet and usage tables using the upstream generation code. BusyBox and the libc probe link real CMake libraries, then produce the existing stripped validation ELF paths. All generated files stay in the build tree; compiler dependency files drive rebuilds after direct edits to vendored source.

The host build requires Clang/LLVM 23 or newer with LLD and LLVM binary tools, CMake 3.31 or newer,
Ninja, uv and the project's Python environment. BusyBox's two host generators need a native C compiler
and runtime. On Windows, install the Visual Studio C++ Build Tools and Windows SDK.
The [header generator](../scripts/gen_busybox_headers.py) uses Python's `bz2` module.
No POSIX shell or external `bzip2` executable is required. Configure and build work without QEMU.
Install QEMU to run the guest tests. Offline builds require the host tools and installed or cached uv dependencies.

Repository-wide format, Ruff and clang-tidy runs exclude `third_party/` to preserve upstream source style. Git attributes also disable automatic line-ending conversion there, preserving archive bytes. Format new Moss CMake integration files explicitly when editing them. Original license files and embedded notices are authoritative; this inventory does not replace their redistribution requirements.

## Previously Vendored Code

The following records distinguish a verified matching upstream baseline from a historical Moss import. They do not claim an exhaustive inventory of all historically adapted code.

| Existing code | Available evidence | Provenance boundary |
| --- | --- | --- |
| [libfdt](../src/fdt/libfdt) | Seven upstream files match [dtc commit `8d15a63e84ff62fd31e8278088fa1176f2735eef`](https://git.kernel.org/pub/scm/utils/dtc/dtc.git/tree/libfdt?id=8d15a63e84ff62fd31e8278088fa1176f2735eef) byte-for-byte: `fdt.c`, `fdt.h`, `fdt_addresses.c`, `fdt_ro.c`, `fdt_strerror.c`, `libfdt.h`, `libfdt_internal.h`. Moss import: `88680d9b9c33e7bf4b0e441b8735a60c066b333b`. | This establishes a matching upstream baseline, not proof of the original download revision. `libfdt_env.h` is the Moss freestanding replacement described by the import commit. This migration leaves the existing subset unchanged. |
| [ut_kernel](../src/test/framework/ut_kernel.hpp) | The header describes a simplified Boost.UT adaptation. Its [Moss introduction](https://github.com/wooshifu/moss/blob/3e49f32d2882eafcc0e550a3e122650bf91878ef/src/test/framework/ut_kernel.hpp) is `3e49f32d2882eafcc0e550a3e122650bf91878ef`. | No original Boost.UT revision or original archive was recorded. That historical provenance gap remains explicit; the Moss commit is not an upstream Boost.UT version. The framework is not replaced by this migration. |

Version updates must update upstream links, exact pins, archive digests and the documented adaptations together; do not silently substitute a moving branch or the latest release. Compare the complete imported source with the pinned archive, review the local adaptations, and rerun the [migration acceptance matrix](adr/0007-vendor-third-party-sources-with-native-cmake.md#migration-acceptance).
