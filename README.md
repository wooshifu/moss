# Moss

Moss is an operating system with a C++26 hybrid kernel for ARM64, x64 and RISC-V 64.

## Quick Start

Requires Clang/LLVM 23.0 or newer, including LLD and LLVM binary tools.

```bash
# Configure, build and test all non-coverage workflows concurrently (QEMU required for tests)
uv run build.py

# Limit concurrent presets (use --jobs 1 for sequential workflows)
uv run build.py --jobs 2

# List available build presets
uv run cmake --list-presets workflow
```

`--jobs` / `-j` limits simultaneous preset workflows; it does not change the
compiler parallelism within each preset. Architecture and build-type filters
still apply. Verbose output is grouped by preset and printed when it finishes.

### Windows (native PowerShell)

Install uv, LLVM 23 or newer (including LLD and LLVM binary tools), QEMU with
all three system emulators, and the Visual Studio C++ Build Tools/Windows SDK
for BusyBox's two host generators. Add LLVM and QEMU to `PATH`, then run:

```powershell
$env:PATH = "C:\Program Files\LLVM\bin;C:\Program Files\qemu;$env:PATH"
$env:PYTHONUTF8 = "1"
uv sync --frozen --no-install-project
uv run build.py --jobs 2
uv run python -m pytest
```

These commands use native Windows tools; WSL, MSYS and a POSIX shell are not
required. GDB is optional and is not needed by routine CTest. Failure
diagnostics still collect QMP evidence without GDB. Windows QEMU control connections use loopback
TCP. POSIX serial/PTY, signal-delivery and LP64-only host probes are skipped on
Windows; guest validation still exercises the native target ABI.

## Testing

CMake configures and builds a native kernel for each architecture without
QEMU. Workflows also run CTest, which launches QEMU for guest tests.

On all three architectures, native CMake targets build BusyBox and the system
services from checked-in sources and link them statically with mlibc.
See [third-party sources](docs/third-party-sources.md)
for exact upstream revisions, licenses, the supported profile and build requirements.

The production `initramfs.cpio` contains `/init.elf`, `/code-authority-service.elf`,
`/file-service.elf`, `/namespace-service.elf`, `/process-service.elf`,
`/pipe-service.elf`, `/console-service.elf`, `/moss-file.elf`,
`/moss-process.elf`, `/moss-domain.elf`, `/busybox.elf`, `/loader-service.elf`,
`/loader_probe.elf` and `/loader_libc_probe.elf`.
The embedded trampoline starts `/init.elf`. That supervisor launches the
services and an interactive BusyBox ash at the `moss$` prompt, including with
`MOSS_BUILD_TESTS=OFF`. The selected applets can be invoked by name using
BusyBox's standalone shell support. With `MOSS_BUILD_TESTS=ON` (the default),
the separate validation kernel runs `/validation.elf` from `validation-initramfs.cpio`.
That archive also includes `/validation_child.elf`, `/libc_validation.elf`,
BusyBox and test fixtures.

The capability-backed native file service holds up to 16 volatile, flat root
files within a 16 MiB writable-content allocation budget. Read-only boot
archive mappings use a separate entry limit and do not consume that budget. `/scratch` exists
at boot, and `/moss-file.elf write TEXT /name` creates another file. Reads and
writes use positional, page-sized transfers; a shorter replacement truncates
the file. `/moss-file.elf resize SIZE /name` changes an existing file's length
and zero-fills an extension.
The namespace validates the path and asks the file service to mint a per-file
sender capability; the kernel supplies its badge to the service on later
operations. `moss-init` selects each child's handles and rights when it
forks a service or shell. These native domains have no POSIX parent or zombie;
their capabilities authorize termination and retain exit status after the
diagnostic PID is retired. `moss-init` observes service exits by capability
and reaps orphaned POSIX children through `waitpid`.

The kernel handles ordinary POSIX execution, ELF `exec`, scheduling, VFS and VM.
The managed shell uses the kernel VFS for file I/O and a Process Service
session for process IDs, `fork`, `waitpid` and `kill`. The kernel rejects
PID-based control of unrelated native domains. The privileged shell receives
selected service and supervisor termination capabilities for recovery checks.
The supervisor delegates code approval to the Code Authority Service and
retains the revocation handle. The Loader Service can request approval.
Product code policy and ordinary ELF approval are pending.
[ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md) assigns
initial storage and network data paths to the kernel. Persistent filesystems
and networking remain on the [roadmap](docs/kernel-roadmap.md).

Try these commands at the production `moss$` prompt.

```sh
mkdir /work
printf 'moss\nother\nmoss again\n' > /work/input
cat /work/input | grep moss | wc -l
rm -rf /work
/busybox.elf ash -c 'printf "exec works\n"'
```

Files created during the session live in RAM. The kernel console handles
line input and backspace. Ash line editing, job control and tab completion are disabled.

```sh
# Configure, build and test in one workflow
uv run cmake --workflow --preset arm64-debug

# Or run each stage separately
uv run cmake --preset arm64-debug
uv run cmake --build --preset arm64-debug
uv run ctest --preset arm64-debug-test

# Optionally boot the interactive production shell
uv run qemu --manifest build/arm64-debug/moss-artifacts.json
```

Replace `arm64` with `riscv64` or `x64`. Select the machine, CPU, RAM and DTB
at launch. See [generic boot](docs/generic-boot.md)
and [ADR-0005](docs/adr/0005-generic-kernels-and-independent-runners.md).

### Opt-in QEMU checks

Routine CTest runs a subset of functional suites, framework self-tests and
the supervisor reset check. The [validation runner](docs/kernel-validation-usage.md)
boots a fresh guest per suite using TCG by default. Each example requires
the corresponding preset build.

```sh
# Default functional suites for the architecture and machine
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json

# Select individual suites or run the longer application recovery workload
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --workload users.libc --workload users.exec --workload users.busybox
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload users.applications

# Check shell and service recovery using a copy of the archive with /moss-init-selftest
uv run scripts/check_production_boot.py --manifest build/arm64-debug/moss-artifacts.json

# Check x64 PVH initrd handling
uv run scripts/check_x64_pvh_initrd.py --manifest build/x64-debug/moss-artifacts.json

# Test SIMD fault delivery on a compatible Linux x64 host with KVM access
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json --kvm --workload users.simd_fault
```

`--kvm` requires KVM with no fallback to TCG. In the
[recorded QEMU 11.1.3 runs](docs/kernel-validation-usage.md#user-floating-point-state),
the x64 SIMD fault check passed on KVM and failed on TCG. See the guide for
[`--stability`](docs/kernel-validation-usage.md#core-path-recovery-stability-and-irq-return-probes)
and [`--benchmark` (Release only)](docs/kernel-validation-usage.md#single-function-measurements).

### Compiler cache

If [sccache](https://github.com/mozilla/sccache) is installed, configuring
automatically uses it as the C, C++ and assembly (`.S`) compiler launcher;
without it the build works unchanged. sccache is the supported cache because
ccache cannot cache C++ module interface units. A launcher you set yourself
(`CMAKE_C_COMPILER_LAUNCHER`/`CMAKE_CXX_COMPILER_LAUNCHER`, as CI does) is kept
as is, and `-DMOSS_ENABLE_SCCACHE=OFF` disables the automatic use. The tool is
re-detected on every configure. Check hits with `sccache --show-stats`; a
second full rebuild after `clean` is served entirely from the cache.

### Coverage

Coverage is a separate RelWithDebInfo preset, so the normal debug/release/
relwithdebinfo presets keep their original compiler flags. It uses LLVM
source-based line and branch instrumentation for the kernel and the mlibc
userspace programs; third-party sources, standalone validation probes,
BusyBox and mlibc itself are not instrumented.

```bash
uv run cmake --workflow --preset arm64-coverage
uv run cmake --workflow --preset x64-coverage
uv run cmake --workflow --preset riscv64-coverage
```

`uv run build.py` intentionally skips coverage; select a coverage preset
explicitly. The report test writes `build/<preset>/coverage/summary.txt`,
`summary.json`, `.profdata` files and HTML under `coverage/html/<program>/`.
The ARM64 gate requires 92% kernel line coverage and 83% kernel branch
coverage, plus per-file branch floors for `syscall_table.cpp` (83.5%),
`process-scheduler.cppm` (83.5%) and `control_ipc.cpp` (71%); x64 and RISC-V
only publish the report. `MOSS_COVERAGE_ARENA_MIB` (default `32`) bounds the
kernel arena that exports userspace counters. Coverage CTest adds suites such
as `users.signals`, `users.ipc` and `users.busybox`. The validation archive
omits the instrumented production services.

For a physical Raspberry Pi 3B+, see the [uv serial console and JTAG RAM loader](docs/rpi3b.md).

## Lint and formatting

Install system LLVM with `clang-tidy` and `clang-apply-replacements` matching the
build compiler version. The lint script never downloads LLVM tools. Explicit
`--clang-tidy` / `--clang-apply-replacements` paths take priority, followed by tools
beside the build compiler and then PATH. Python dependencies are managed by uv.

```bash
# Configure once; lint incrementally builds to refresh module mappings and BMIs.
uv run cmake --preset arm64-debug
uv run lint.py --check
uv run lint.py --check --preset x64-debug
uv run lint.py --check --preset riscv64-debug

# Restrict files or check changes since merge-base(HEAD, origin/master).
uv run lint.py --check src/core -j 4
uv run lint.py --check src/userspace --preset arm64-debug
uv run lint.py --check --changed

# Collect fixes in parallel, apply once, rebuild BMIs, and check again.
uv run lint.py --fix

# Python lint and source formatting are separate commands.
uv run ruff check .
uv run format --check
uv run python -m pytest
```

The default preset is `arm64-debug`. `--preset NAME` selects `build/NAME`,
following the repository's CMake preset layout; configure that preset first.
`--check` leaves source files untouched, but
updates build artifacts. `--fix-errors` allows fixes despite clang-tidy compiler
diagnostics and requires `--fix`; CMake build failures always stop execution.

Full checks use Git-indexed C/C++ files under `src/`, including `.cppm`, tests and userspace,
intersected with the selected compilation database. `lint.toml` excludes vendored
libfdt sources and header diagnostics. Missing entries are reported explicitly:
other architectures' boot implementations are outside each database's coverage.
The userspace C programs use CMake compilation targets, so their actual
target and freestanding flags are available to the same lint command. Lint does
not invent compile flags for missing entries.

`--changed` includes committed, staged, unstaged and untracked changes, falling
back to HEAD if `origin/master` is unavailable. Headers, module interfaces and
Lint configuration changes trigger all available translation units, including
when headers/modules are deleted. Changed source files must have compile entries;
regenerate or choose the matching build directory if they are missing. Positional
paths further restrict the selection. Untracked sources are checked only in
`--changed` mode. Exclusion patterns must match indexed C/C++ files and cannot
reinclude files with `!`.

Use `-v` for complete clang-tidy commands and repeat
`--clang-extra-arg-before=ARG` for target-specific additions. Exit codes are `0`
for a clean final check, `1` for diagnostics, `2` for configuration/build/tool
errors, and `130` for interruption.
