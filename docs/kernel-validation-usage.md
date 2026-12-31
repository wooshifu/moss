# Running Kernel Validation

The validation executable links the same production object modules and follows the same boot, memory, VFS, scheduler, userspace entry and exec paths as `moss.elf`. Its initramfs contains deterministic fixtures and real userspace validation programs. The framework is `ut_kernel`, from `unit_kenel`, not Unity.

`users.ipc` and `scripts/check_production_boot.py` exercise capability-backed control IPC and Memory Objects used by production. The production file-descriptor probe opens a file with close-on-exec, duplicates and replaces descriptors, queries open status, checks minimum-descriptor allocation and descriptor flags, distinguishes missing paths and bad descriptors, and imports a transferable File Object Capability while rejecting a send-only one. It compares descriptor metadata with a namespace path query, checks a missing and an invalid path, and lists the native flat root with a shared directory cursor across duplication. It then forks and executes a new managed image: a constructor sees the original closed, the new image retains the replacement, and the parent retains its original descriptor. Finally, it fills its descriptor table and verifies that a rejected `O_TRUNC` open leaves the file contents intact.

`users.ipc/memory_object` checks [mapping lifetime](#vm-and-memory-object-regressions)
and denies raw boot-archive access outside the initial supervisor. At production
boot the supervisor passes its read-only archive capability to the File Service
and seeds the Loader probe through that service.

The [File Service protocol](../src/userspace/moss_file_protocol.h) allows
16 volatile objects sharing a **16 MiB** content budget
(`MOSS_FILE_CONTENT_BUDGET_BYTES`) and up to 64 read-only boot entries.
The [service](../src/userspace/moss_file_service.c) charges allocated capacity
in 4 KiB pages. Boot archive mappings consume none of that budget.
The [descriptor probe](../src/userspace/moss_process.c) reads four bytes from
`/busybox.elf` at offsets 0 and 4096 and checks that writable opens and truncation
fail. With other files already consuming space, a one-byte write at offset
`MOSS_FILE_CONTENT_BUDGET_BYTES - 1` must return `NO_SPACE` and preserve the
volatile file's length, contents and shared offset.

`users.ipc/badged_sender` checks that the receiver gets the sender capability's badge, user-supplied badges are rejected, and attenuated or minted sender handles cannot mint new identities. Production boot exercises `/scratch` and a second native file with distinct badges, rejects an escaping path, checks a write across the shared-page boundary followed by a shorter replacement and zero-filled extension, rejects an over-budget resize without changing content, and checks that namespace restart preserves file contents while file-service restart discards the volatile second file. Ordinary shell file paths still use the kernel VFS.
`users.ipc/domain_control` checks that `SYS_DOMAIN_SELF` returns a capability for the caller, `SYS_FORK_DOMAIN` returns a child capability only to the creator, native children have no POSIX parent/wait status, unrelated PID-based signals are rejected, and even an ordinary fork child cannot change its native parent's CPU affinity by PID. Inspection, observation, signaling and forced termination use distinct capability bits; signaling includes SIGKILL, while `DOMAIN_TERMINATE` does not authorize other signals. A signal-only domain capability can probe and signal that exact running domain without using its diagnostic PID, but cannot inspect, observe or call the separate termination operation. `SYS_DOMAIN_SAME` compares the domain incarnation behind two inspection capabilities, including distinct self handles and an exited child, without relying on diagnostic PID values; wrong type, missing rights and closed handles are rejected. `SYS_DOMAIN_STATUS` retains a native exit result after the diagnostic PID is retired. Production `moss-init` uses domain capabilities to terminate and wait for services and shells; `waitpid` reaps only orphaned POSIX descendants. Production recovery checks use termination capabilities explicitly delegated to the management shell.
`users.ipc/domain_selection` checks that the empty native fork omits even parent handles opted into inheritance, while `SYS_FORK_DOMAIN_INHERIT` creates a native child with only those opted-in handles, preserves them through exec, and gives it no POSIX parent or wait status. Explicit native selection copies only listed handles at stable numbers with reduced rights and rejects duplicate or unauthorized selections. A selected handle survives a real exec; only handles marked for later fork inheritance reach ordinary fork children. It also checks that ordinary fork inheritance and exec retention can be changed independently, including rejecting retention without `DUPLICATE` authority. A scoped child delegates factory authority to spawn another native domain; the scope must count and terminate the child, its forked child and the spawned domain. Production `moss-init` selects each service's and shell's handles and rights.
`users.ipc/domain_wait_any` checks waiting for the first exit in a capability list, native exit status, retry after a failed status copy, duplicate target rejection and observe-right enforcement. Production `moss-init` uses this list to identify exited services and shells.
Production boot starts a userspace process service, registers init as compatibility ID 1, and starts the shell with a badged child session in its auxiliary vector. Managed mlibc `getpid`, `getppid`, `fork`, `execve`, `waitpid`, `getpgid`, `getsid`, `setpgid`, `setsid` and `kill` use that session; processes without a startup session retain the kernel compatibility path. `SYS_EXECVE_CAP` retains the selected session handle and publishes its number in `MOSS_AT_STARTUP_CAP` without adding an environment variable. The boot probe exercises the managed libc fork/exec/wait route with an empty environment, then transfers observation and signal authority for separate native child domains, checks service-issued badged sessions, reservation cancellation, child identity, release denial, readiness, parent-authorized wait-by-ID and wait-any reaping. It verifies that a child can attach its own domain and the parent can repeat that attachment, then probes that a managed process can signal itself or its child but not its parent. The probe also covers inherited process groups and sessions, parent-controlled group changes, group-directed signal and wait, and session creation. It creates more orphan generations than the process service has record slots: each child must observe init as its new parent, and exited adopted children are reclaimed on the next service request. A reserved child can attach itself after its parent exits; an unattached reservation expires after five seconds. The service compares domain capabilities directly to prevent duplicate registration even if diagnostic PIDs are reused. Numeric compatibility IDs do not authorize a lookup, wait or signal without the matching badged session. Group signals currently reach only the caller and its direct children; broadcast `kill(-1)`, terminal foreground groups, compatibility credentials, asynchronous child notification, and service-state reconstruction remain outside this slice. The boot test kills and restarts the process service while retaining the independent file and namespace services; registrations from the crashed service incarnation are lost.

The process-service restart probe also holds a real `FD_WAIT` call across receiver death: init checks that the console service has accepted the transferred Reply, observes the unscoped caller still blocked after the process service exits, then requires `EPIPE` when the console service holding that Reply exits. The shell itself still uses kernel stdio; the root-only console waiter count is empty before this native probe starts.

[Managed `setpgid`](adr/0057-observe-committed-exec-through-domain-inspection.md) uses domain inspection to reject a parent moving a child after successful exec. The production group probe checks both exec outcomes and the child's own group change. The ordinary kernel path supports [two-argument `setpgid`](adr/0056-control-ordinary-process-groups-in-the-kernel.md). `users.libc/static_runtime` checks the parent's right to move a child before and after exec. `users.signals/group_signal_wait` checks a group after its leader leaves and is reaped.

The unbadged process registration is a one-use bootstrap for init. The production probe confirms that a second root registration is rejected and that the same native child can register through its parent's badged session.

A parent can cancel an attached child record only after the native domain has exited. This reclaims a child that became invisible to the parent when the attach reply was lost; a running child cannot be canceled.

The `drivers` registry cases likewise link the former `moss.drivers` matching/callback module only into validation. Production boot uses `moss.drivers.console` directly with the boot-owned interrupt controller and timer; the console readiness and RX cases still exercise that production module.

## Build and Test

Run from the repository root. Replace `arm64` with `x64` or `riscv64` for the other architectures.

```sh
uv run cmake --preset arm64-debug
uv run cmake --build --preset arm64-debug
uv run ctest --preset arm64-debug-test
```

Routine CTest runs short `moss-functional-*` guests, `moss-framework-*` selftests
and `moss-supervisor-reset` with a 5 s deadline per test. The four suites selected
by `--selftest` are `self`, `self.fail`, `self.panic` and `self.timeout`. ARM64 CTest
adds `self.fault`. Use `--workload self.fault` to run it separately on ARM64.

Production boot, application recovery, GDB console, PVH initrd, benchmark and
stability probes require explicit CLI runs. `test-kernel` runs the CTest tests
labelled `kernel`. Use `kernel_validation.py run` for validation. The normal runner
does not dispatch tests. Configure with `-DMOSS_BUILD_TESTS=OFF` to exclude
validation images and validation userspace programs.

The default is QEMU TCG with four real online vCPUs and 2048 MiB RAM. CPU count is never silently clamped. The resource suite verifies work executed on every requested CPU and writes to owned memory beyond the old 256 MiB window. The present early mappings require RAM/device addresses below 4 GiB; the largest usable RAM size therefore depends on the firmware's physical layout. The default resource profile remains the baseline regression; additional machine/layout profiles verify image portability.

The `users`, `users.ipc` and `users.console_irq` fixtures require CPU 1. The runner
rejects single-CPU selection before loading a manifest. `users.libc` still supports one CPU.

The `scheduler` workload requires at least two CPUs. Its enabled
`migration_current_owner` regression protects the previously observed window
where migration could take a still-executing thread before its context was
saved. It passes in the current nine-preset functional matrix; this bounded
regression does not prove every scheduler interleaving. See the retained
[diagnostic checkpoint](kernel-validation.md#scheduler-migration-diagnostic-checkpoint-2026-09-16).

`scheduler.smp/competing_take` requires two or more CPUs. Two pinned workers
observe the same task on a private CFS run queue before either attempts to
remove it. Exactly one must succeed. The case checks queue counts, detached
links, the current workers and heap recovery. It never executes the private task.
CPU 0 then restricts the running CPU 1 worker to CPU 0 while the worker holds a lock.
Only an explicit safe point after unlock may migrate it. The worker returns to CPU 1
before reporting success.

`mm.permissions/vma_boundaries` checks that an initial execute fault on an
absent private read/write page leaves its mapping, page tables, resident count
and allocator counts unchanged. The rejected fault reports neither stack
growth nor a file boundary.

`mm.concurrent/active_cow_oom_retry` keeps both CPUs on the target root across
a failed COW fault and a one-page retry. A neighboring mapping keeps the leaf
table alive. CPU 1 unmaps the private page, CPU 0 reuses the only free frame
and checks the old address before either CPU can remap it. Both CPUs must then
read the new marker through a read-only mapping and reject writes.

`syscall_contracts/fork_page_failure_matrix` repeats page-table and stack
allocation failures with the parent root active. A `fork_domain` handle copy
must also roll back when the last frame is needed for COW or a demand fault.
`users/fork_process_allocation_rollback` checks allocation of the child process,
address space and shared ownership record, then forks successfully after each failure.

`users.ipc/peer_death` holds a delivered Reply while another caller is queued.
Closing the last receiver must wake the queued caller with `EPIPE` and preserve
the delivered Reply until it is consumed once.

`scheduler/ipc_priority_inheritance` uses the production run queues with
synthetic threads to check transitive RT and CFS nice donations, multiple
callers, receiver handoff, cycles, and restoration after call completion or
thread death. The receive path assigns a queued call to a waiting receiver
before waking it, then transfers the donation to the actual claimant.
`users.ipc` and production boot exercise that call lifecycle with ordinary
threads. They do not yet establish end-to-end inversion bounds under an
admitted real-time scheduling profile.

`users.ipc/queued_reply_exit` covers backend exit while the delegated Reply is
queued. In `received_reply_exit`, the backend has received both Replies before
it exits. The parent keeps both receive endpoints open. Both callers must get
`EPIPE`, the transferred handle must yield `EBADF`, both queues must be empty
and a second call through the same endpoints must complete.

Each functional suite boots once, executes its cases sequentially, and stops after failure. Subsequent suites get fresh guests. Panic and timeout self-checks each use their own guest. Five warmups and thirty recorded benchmark batches share one guest per scenario, not one boot per sample.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload mm
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --selftest
uv run scripts/kernel_validation.py run --manifest build/arm64-release/moss-artifacts.json --benchmark --order 2 --output build/results/order2
```

Use the actual `moss-artifacts.json` path printed by your preset if using an overridden build directory. With no `--output`, each run creates a unique directory under `<build>/validation/`. Explicit output directories must not already exist. The terminal prints the canonical report path.

Each run copies its validation image, initramfs and optional DTB into `inputs/`.
New manifests also provide `validation_debug_symbols`: the companion ELF from
the same test-kernel link, frozen into `inputs/validation_debug_symbols/`.
Image/fixture copies must match their captured build provenance before any guest
starts. All guests use these copies, so a concurrent rebuild cannot mix artifacts
within one report. The report retains the frozen paths and content hashes,
including `provenance.symbols_sha256`. A declared symbol file must exist and match
the build record; rebuild after configuring the new manifest. Older manifests
remain usable with explicitly unavailable validation symbols. Release keeps ELF
symbols in the companion while the boot image stays stripped; its existing `-g0`
policy means source lines and typed task inspection are unavailable.

Before terminating a failed, still-live guest (including expected fatal
self-checks), the runner stops it through QMP and retains all vCPU registers and
`info roms` in `<workload>/diagnostics/qmp.json`. GDB adds per-vCPU backtraces,
instructions, stack memory and, when DWARF is usable, current task IDs, states
and wait objects. `results.json` embeds the capture status, errors, paths and
actual symbol relocation offset in each guest's `diagnostics` field. ARM64/RV64
offsets come from the exact loaded Image in `info roms`; x64 uses its ELF addresses.
No fixed machine load address is substituted.

Capture has an independent **10-second** budget outside case/guest deadlines and
reported workload duration. GDB defaults to `gdb-multiarch`, then `gdb` on PATH;
use `--gdb /path/to/gdb` for another target-capable version. If full DWARF loading
fails or hangs, the remaining budget permits an ELF-only `-readnever` attempt.
Scripts, debugger logs and completed JSON snapshots are retained. Missing GDB,
unusable symbols or capture errors produce partial diagnostics without changing
the original verdict. Successful runs do not attach GDB. Ctrl-C/SIGTERM skips
capture and reaps the guest. Exited guests have no live snapshot. Each guest uses
private Unix sockets on POSIX or loopback TCP on Windows. If the temporary
directory would make a Unix socket path exceed the portable limit, the
runner uses a private directory under `/tmp` for the endpoints only. Report
and fixture locations do not change.

`--cpus`, `--memory-mib`, `--warmup`, `--samples`, `--iterations`, and `--order` are explicit overrides.
`--machine`, `--cpu`, `--qemu` and `--dtb` select the runtime environment.
`--expected-ram-mib` checks firmware-visible RAM and is recorded separately.
It defaults to the machine's firmware RAM setting for Raspberry Pi models and
to `--memory-mib` otherwise.

Ordinary host deadlines are 30 s for startup, 60 s per guest and 5 s per case.
The case default is 30 s for `pfa`, `users.signals`, `users.console_irq`, `users.busybox`,
`users.sysinfo`, `users.lifecycle` and all eight [additional benchmarks](#single-function-measurements).
`users.applications` uses the progress-based budget below. `--case-timeout` overrides the case default,
including a shorter value. `--guest-timeout` overrides the total guest budget, subject to the stability minimum.
Reports retain `case_timeout_seconds`, its `case_timeout_kind` (`total` or `no_progress`),
`guest_timeout_seconds` and each case's host-observed `elapsed_seconds`. These are host timings.
CTest passes `--case-timeout 2` to every framework selftest. Ctrl-C or SIGTERM finalizes partial
reports and terminates/reaps QEMU. Workloads not started are recorded as such.

## Storage and Platform Selection

The manifest selects the architecture and `--machine` selects the QEMU board.
For a functional run without `--workload`, the [runner](../scripts/kernel_validation.py)
selects suites for that combination. Repeat `--workload` to run only the named
suites. In this guide, `suite/case` identifies a result. Pass just the suite ID.

Catalog 139 defines 44 functional suites across the three architectures.
The runner stages JSON and JUnit together, then replaces JSON last. If a checkpoint
write fails, it exits nonzero rather than retrying the write as a successful completion.
This does not guarantee crash consistency across both files.

Protocol v1 requires every selected case to run for a passing functional suite.
An explicit `end.reason` other than `complete` cannot report success. Older
records without `reason` still use the completion counts. A `fatal` record
ends protocol events, not the plain-text diagnostic stream. The `self.fail`
probe must fail its first case and leave its second case unrun. A nonzero
guest `skipped` count is an error. The host marks unstarted cases `not_run`
and reports them as skipped in JUnit.
The default runs share 37 suites (390 cases).

- [Routine CTest](../CMakeLists.txt) includes `drivers`, `storage`, `resources`, `mm`,
  `mm.permissions`, `mm.transactions`, `mm.lifetime`, `mm.concurrent`, `mm.uaccess`,
  `mm.tlb_broadcast`, `heap`, `containers`, `containers.smp`, `vfs.smp`, `interrupts.smp`,
  `vfs`, `timers`, `scheduler`, `scheduler.smp`, `process`, `users`, `users.vm`, `users.frame`, `users.timers`,
  `users.libc`, `users.sysinfo` and `users.exec`.
- The default CLI run and coverage CTest also include `fdt`, `internals`, `page_table`,
  `syscall_contracts`, `pfa`, `users.uaccess`, `users.signals`, `users.lifecycle`, `users.ipc`
  and `users.busybox`.

The totals include the platform additions and count selected functional suites and cases only.

| Default machine | Additional suites | Default CLI suites / cases | Routine CTest suites / cases |
| --- | --- | ---: | ---: |
| ARM64 `virt` | `irqchip`, `users.console_irq`, `storage.virtio` | 40 / 398 | 29 / 220 |
| x64 `q35` | `users.console_irq`, `mm.tlb_join.request_first`, `mm.tlb_join.cpu_first` | 40 / 393 | 30 / 221 |
| RV64 `virt` | `mm.tlb_join.request_first`, `mm.tlb_join.cpu_first`, `storage.virtio` | 40 / 393 | 30 / 221 |

Routine CTest omits `irqchip`. ARM64 coverage runs it with `--cpus 1` and repeats
`internals` on GICv3 and `fdt` on `raspi3b`. Two suites require explicit selection
with `--workload`. All three architectures support `users.applications`. Only x64
supports `users.simd_fault`.

Each command uses the matching Debug manifest.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --machine virt --workload storage --workload storage.virtio --workload fdt
uv run scripts/kernel_validation.py run --manifest build/riscv64-debug/moss-artifacts.json \
  --machine virt --workload storage.virtio
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json \
  --machine q35 --workload storage --workload fdt
```

Both the default functional run and [short CTest selection](../CMakeLists.txt)
include `storage.virtio` on ARM64 and RISC-V 64 with their default machine,
`virt`. The runner omits it on x64 and on non-`virt` machines such as
`--machine raspi3b`. An explicit request there fails before launch.

For [`storage.virtio/sector_io`](../src/test/validation/core_virtio_blk.cpp)
the runner creates two disposable raw disks under `<run>/storage.virtio/`.
Use only these fixtures. The [virtio-MMIO driver](../src/drivers/virtio_blk/src/virtio_blk.cppm)
assumes coherent, identity-mapped DMA. On each disk the guest verifies all
eight patterned 512-byte sectors before attempting writes. It checks rejection
of out-of-range reads, short writes and writes to the read-only disk. It writes
and flushes LBA 3 on `writable.raw` and checks LBA 3 on each disk after reset
and reinitialization.

After QEMU exits, the host compares both complete images. LBA 3 on
`writable.raw` must contain the new pattern. Every other byte, including all
of `protected.raw`, must match the original. A mismatch fails the guest even
if the case passed. Check the guest's `status` and `observed` in `results.json`.

All three architectures include [`storage/sdhost`](../src/test/validation/core_sdhost.cpp).
It exercises the BCM2835 SDHOST driver with simulated registers and a simulated
clock, including card selection, programmed I/O, timeouts and unsupported flush.
[`fdt/interrupt_sources`](../src/test/validation/core_fdt.cpp) checks SDHOST and
virtio-MMIO discovery using synthetic device trees. Even on a physical Pi 3B+,
`storage` performs no card I/O. Board clocks, pins, real media transfers and
power-loss recovery need separate verification under
[ADR-0042](adr/0042-keep-storage-requests-bounded-and-owned.md).

## Pipe Regression

The `users` suite also exercises blocking pipes through real syscalls: a delayed
writer must not produce premature EOF, a delayed reader must release a full
pipe's blocked writer, and CPU 0/CPU 1 exchange 256 request/reply records. The
child sleeps and checks its reported CPU assignment after setting affinity;
a successful affinity syscall alone is not placement evidence. The
`users.uaccess` partial-copy cases close the writer before checking pipe EOF;
they still verify fault handling and the exact bytes transferred.

QEMU and the [Pi runner](rpi3b.md#physical-kernel-suite-validation) share the live
serial exchange for `users.signals` and `users.console_irq`. Each runner records
successful writes in `serial_inputs`. A passing case requires all its inputs.
Replaying the saved output never writes to the console.

[Canonical EOF](adr/0068-handle-canonical-console-eof.md) is tested by
`users.signals/console_eof`. The first Ctrl-D returns the buffered byte.
The second returns zero. A later line remains readable and the raw read
returns a literal Ctrl-D. `users.signals/console_kill` discards empty and nonempty
input with [Ctrl-U](adr/0069-discard-canonical-input-with-ctrl-u.md) and checks
raw delivery. Production boot checks the echoed line, BusyBox `cat` output and
the next prompt.

`users.signals` requires at least three CPUs. The console reader probe pins its
two readers to CPU 1 and CPU 2 while the parent observes them from CPU 0.
The suite covers `SIGPIPE`/`EPIPE`, caught-signal interruption of empty
reads and full writes, ignored/blocked signals that must not interrupt I/O,
positive partial-write counts, and wakeup respecting CPU affinity. The signal
sender and interrupted parent check their CPU 1/CPU 0 assignments through
`topinfo`. In the validation image, the sender observes the parent's actual
blocked read/write and FD after sleep handoff, not a guessed delay; the fixture
deliberately includes 30 ms of parent preparation. A separate pipe acknowledges
caught-signal interruption before the sender releases data I/O. The observer
does not treat preparation nanosleep as pipe readiness and is absent from the
production image. These are focused regressions, not complete pipe, job-control,
immediate-migration or deterministic SMP acceptance.

`users.signals/adoption` runs directly in PID 1 to verify
[ordinary reparenting](adr/0065-transfer-ordinary-children-on-exit.md).
It checks a live orphan and an existing zombie, group selection, one-time status
consumption and automatic reaping under either explicit `SIG_IGN` or
`SA_NOCLDWAIT`. Another child waits for pipe EOF on CPU 1. The parent's exit
closes the last writer during teardown. Both descendants must report successful
checks independently of the discarded statuses. A separate four-generation
test keeps PID 1's child alive while a stopped descendant is adopted.
`containers/map_and_wait_edges` checks
that the child-list transfer can reuse existing entries under heap exhaustion.

In `users/pipe_atomic_write`, two blocked writers each send four 4,096-byte
records. Records can arrive from either writer first. The reader checks each
byte, each writer's sequence and EOF after all eight records. A second phase
checks 65,600 bytes in order with 1,025-byte drains. `vfs/pipe_edges` checks that
a read across wrap uses two contiguous copies. A short copy in the second span
must leave the rest of the ring readable in order. Closing the last reader
after partial progress must yield 5,121 bytes and `SIGPIPE`; the next write
must return `EPIPE` with a new signal. In `vfs/pool_exhaustion`, a missing
second output page causes `EFAULT` after the first descriptor number is copied.
Neither descriptor may be installed. Returning one page allows the same pair to succeed.
Test both native `long` descriptors and the two `int` descriptors from [flagged `pipe2`](adr/0037-publish-pipe-flags-with-descriptors.md).
`users.uaccess/partial_pipe_read` repeats the `pipe2` boundary through the user syscall.
Check that neither number is open on failure, that the retry reuses both slots with
`O_NONBLOCK` and `FD_CLOEXEC`, and that the original pipe still delivers its data and EOF.

The `users.signals/pid_lifecycle` case creates 300 sequential children, crossing
both the 255-user-ASID capacity and the former 256-entry signal-state boundary.
Each child writes a distinct nonzero pattern at the same user virtual address,
alternates affinity between CPU 0 and CPU 1, verifies its reported CPU after a
sleep/wakeup, and checks the pattern across eight bounded redispatches. The
parent's value at that address must remain zero. The parent keeps SIGUSR1
blocked and pending for all 300 forks. Children inherit the mask with no
pending signal. The parent must receive one delivery after unblocking.
The eight yields add repeated
TLB use without turning this boundary regression into an unbounded stress test.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload users.signals
```

`vfs.smp/shared_references` separately runs 1000 cross-table clone/close cycles,
then same-table close/reuse while a CPU 1 pipe reader or writer is actually
blocked. It requires the original operation's data, eventual EOF, a still usable
replacement FD and exact resource recovery. The write case also checks that the
active File remains allocated until its I/O finishes. These checks do not cover
every multi-step descriptor publication/rollback or duplication interleaving.

The same SMP case now forces competition for the last FD before namespace
mutation. Failed `open(O_TRUNC)` must preserve the original inode and data;
successful open and competing dup cannot both claim the slot. The ordinary
FD-boundary case covers pending-slot visibility, clone, cancellation and
recovery after path errors and real File-pool exhaustion. Pipe-pair publication
and atomic source/target duplication remain distinct obligations.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload vfs.smp
```

## Production Boot

`scripts/check_production_boot.py` freezes the production kernel and copies the initramfs,
adds `/moss-init-selftest` only to its QEMU copy, then boots four vCPUs with
2 GiB. It rejects an unknown namespace path, opens `/scratch` and
writes and reads through the userspace file service, executes
`/busybox.elf ash -c` through the real shell, requires a second shell command
after child reaping, exits the shell and verifies the same file survives its
restart, kills and restarts the namespace service while requiring the file
contents to survive, then kills the file service and requires new service
instances with empty volatile contents. After the last service restart,
the probe launches 32 external BusyBox shells in succession. It requires
each child's numbered greeting, the parent's matching success line and
the next prompt. A prompt or echoed input alone cannot pass. The next pipeline
must deliver `one` and `two` through `cat`, close the writer and report its exit
status 7 through `pipefail` before the interactive prompt returns.
It also writes and reads a 300-byte value through the shared Memory Object
data path, beyond the 256-byte control-message limit.
Panics, validation output, unexpected exit
and timeout fail the probe. The mlibc-backed ELF copies in the initramfs omit
symbol tables; their `.unstripped.elf` companions remain in the build for debugging.
Source and runtime image hashes plus serial/QEMU logs are retained in
`<build>/production-boot/run-*/guest/` with `results.json`.

`moss-supervisor-reset` checks that the production Initial System Supervisor's
death resets the platform. It requests termination through a delegated domain
capability after the shell prompt, then boots a valid archive without
`/init.elf` to force an early exec failure. Both cases
require the kernel diagnostic and an actual QEMU reset exit with `-no-reboot`.
Frozen images, serial logs and results are under `<build>/supervisor-reset/run-*/`.
The x64 path supports the ACPI FADT 8-bit System I/O reset register; ARM64 uses
PSCI and RV64 uses SBI SRST.

```sh
uv run scripts/check_production_boot.py --manifest build/arm64-debug/moss-artifacts.json
uv run scripts/check_supervisor_reset.py --manifest build/arm64-debug/moss-artifacts.json
uv run scripts/check_production_boot.py --manifest build/arm64-debug/moss-artifacts.json --gdb gdb-multiarch
uv run scripts/check_production_boot.py --manifest build/arm64-debug/moss-artifacts.json --gdb gdb-multiarch --registration-race
```

The optional GDB probe supports ARM64 Debug on the fixed QEMU virt platform.
Pass `gdb-multiarch` or a target-capable `gdb` with `--gdb` when running the
script directly. CMake configuration does not require GDB.
The probe freezes matching production symbols, stops at the first VFS console read
after the prompt, injects the first command and verifies its arrival through
UARTFR before resuming. It does not consume FIFO bytes or patch kernel state.
The same shell workflow must finish; missing barrier evidence, debugger failure
or the 90-second GDB timeout fails the run. The generated GDB script and
debugger log accompany the ordinary serial log and report. This checks console
readiness, not general concurrent-reader or scheduler handoff correctness.

The `--registration-race` probe stops inside `console::getc_blocking()` after
its empty-ring check and before waiter registration, while the event lock is
held. It confirms a real PL011 byte is queued in UARTFR before resuming, then
requires the same shell workflow to finish. This covers RX arrival in that
window on ARM64 Debug virt; it does not force the IRQ handler itself to run
before waiter registration or cover multiple readers.

## x64 PVH Initrd Contract

`scripts/check_x64_pvh_initrd.py` freezes and hashes the production x64 kernel/initramfs, then
boots the same kernel with two initramfs sizes and two RAM layouts. It checks
that the logged interval matches the real file and moves when QEMU changes the
PVH module placement. Missing and zero-length module descriptors, malformed
newc data and a valid archive missing the required init executable must produce
their exact errors before the boot-completed marker. `empty-memory-map` checks
zero entries, `null-memory-map` keeps the count but clears the pointer, and
`ram-cross-limit` extends the last possible RAM page one byte beyond 4 GiB.
`memory-map-cross-limit`
retains the entry count and places the last eight bytes of the table above the
4 GiB boundary. The harness uses QEMU's GDB remote protocol to change bootloader
data at the ELF entry. Kernel code remains unchanged. This follows the [Xen PVH boot
ABI](https://xenbits.xenproject.org/docs/unstable/misc/pvh.html).

```sh
uv run scripts/check_x64_pvh_initrd.py --manifest build/x64-debug/moss-artifacts.json
```

Per-case serial/QEMU logs and the aggregate hash/range verdict are retained in
`<build>/pvh-initrd/<timestamp>/`.

## Core-Path Recovery, Stability and IRQ Return Probes

`users.lifecycle/core_paths_recovery` runs one warmup plus 1,000 complete cycles
in one guest. Each cycle maps a private page, forks and verifies COW isolation,
delivers and returns from a signal handler, sleeps through a real timer wakeup,
transfers and checks pipe bytes, reads an inherited descriptor, executes a new
image, exits, waits/reaps, checks pipe EOF and releases all parent resources.
The warmup deliberately reads final pipe EOF before `waitpid`, proving that exit
closes the child's last inherited writer before the Zombie can be reaped. The
1,000 measured cycles retain wait-before-EOF ordering: repeating the blocking
EOF-first handoff would primarily add scheduler wake/block traffic to the
resource-recovery workload rather than strengthen the ownership assertion.
Every 100 cycles it verifies heap, physical pages, process/thread counts,
parent descriptors, their file references, user/stack pages and VFS inode/dentry/file
pool occupancy against the warm baseline. The
`checkpoints` array in `results.json` retains the raw resource records. Missing
or unequal recovery evidence cannot pass.

`users.applications/core_application_recovery` reuses that complete core cycle
and then forks, execs and reaps a new BusyBox ash running all nine selected applets.
It verifies the uname-derived `HOSTNAME=moss`, exact captured stdout, pipeline
results, directory/file cleanup and exit status. An independent counter advances
only after a successful application workflow; `application_cycles` must match
the core count. One warmup is excluded from both counts. The guest records a
baseline and checks resource recovery every **five** cycles. The core-only
workload still records every 100 cycles and reports zero application cycles.

Select `--workload users.applications` explicitly. Routine CTest skips this workload.
For a short run, `--iterations 10` produces checkpoints at 0, 5 and 10 with a
120-second total budget. The default 1,000 cycles produce 201 checkpoints with a
6,060-second total budget. Each budget includes 30 seconds for startup and
30 seconds per checkpoint, including the baseline. The 30-second no-progress
watchdog resets only on valid progress. An explicit total budget can still
terminate a progressing guest.

The pinned ash profile enables upstream `ASH_BASH_COMPAT`, which contains
pipefail. Scripts must successfully enable it; the text-pipeline probe additionally
requires an upstream exit 7 to propagate through a successful downstream cat.
Enabling this bundled upstream option does not establish support for every bash
extension. The workflow changes directories and exercises relative paths;
getcwd, Uname and the selected terminal/stdio adapter diagnostics are resolved.
These tests check stdout and status, not a clean-stderr contract or complete
POSIX behavior. Earlier failed runs remain evidence, not the latest source's
acceptance status. See the design document's latest evidence and remaining limits.

The static-libc descriptor check also enters the real native read/write/close
syscalls with out-of-range full-width FDs, including positive and negative
values sharing a live descriptor's low 32 bits. Rejection must preserve the
read output, file contents and offset, and the original descriptor itself;
direct FD-table tests alone do not cover syscall argument narrowing.

`users.libc/static_runtime` checks native/real-libc working-directory behavior,
including failed changes, buffer/pointer/path boundaries, fork and relative
exec, cross-CPU ancestor rename, and directories removed while retained.
`vfs/working_directory_lifecycle` repeats directory-reference recovery 1000 times
and checks exact root references, pool occupancy and heap recovery. Paths remain
bounded by the kernel's 1024-byte buffer. Dirfd-relative APIs and dynamic
mount behavior are not established by these checks.

`users.libc/filesystem_permissions` uses mlibc to change effective IDs, restore
them and then drop a child to UID/GID 99. It checks invalid IDs, denied privilege
restoration, signal permission, denied file open/truncate, path search,
create/delete/rename and exec through the real static-libc syscall path, unchanged
data and stat output after rejection, allowed namespace changes in a writable
directory, creation ownership, inherited descriptors, and fork/exec credentials.
`vfs/access_permissions` repeats owner/group/other precedence and rejected
namespace mutations for 64 lifecycles with exact pool/heap recovery.
[ADR-0038](adr/0038-keep-posix-credentials-in-process.md) covers the kernel
credential path.

`users.libc/file_modes` checks [ADR-0074](adr/0074-change-file-modes-owners-and-set-id-execution.md).
A fresh process starts with mask `022`. Fork inherits it and exec keeps it. The case creates files and
a sticky directory through the mask. It covers root and owner `chmod`, `fchmod`, `chown` and `fchown`,
including `-1` IDs and `EPERM` for non-owners. It checks set-ID clearing after ownership changes,
unprivileged writes and truncation. A copied image runs as UID/GID 99 with set-user-ID and
set-group-ID bits. The child checks its effective IDs and regains each saved ID.
`users.busybox/chmod_chown` runs the `chmod`, `chown` and `chgrp` applets with numeric IDs.
Managed-session permission policy remains outside these checks.

`users.libc/file_times` checks [ADR-0075](adr/0075-keep-wall-clock-time-and-file-timestamps.md).
Wall-clock time starts near the epoch. Root sets it and unprivileged `clock_settime` returns `EPERM`.
The case covers creation times, exact and `UTIME_OMIT`/`UTIME_NOW` updates, rejected nanoseconds,
writes, truncation, `relatime` reads, mode changes and directory entry changes. A non-owner with write
access may only set both times to now. `users.busybox/touch_date` sets the clock with `date -s`, stamps a
file with `touch -d` and reads it back through `ls -l --full-time` and `date -r`.

`users.libc/links` checks [ADR-0076](adr/0076-link-ramfs-names.md). Hard links share an inode and count
names. Renaming one name onto another changes nothing. Directories, existing names and other filesystems
are rejected. Absolute, relative and directory links resolve through later components and physical `..`.
The case covers `readlink` truncation, `stat` versus `lstat`, `DT_LNK` entries, `O_NOFOLLOW`, a 40-link
chain with the 41st and a cycle failing with `ELOOP`, creation through a dangling link, trailing slashes
on removal, renaming a link, `lchown`, no-follow `utimensat` and exec through a link.
`users.busybox/ln_readlink` checks `ln`, `ln -s`, `readlink`, link counts in `ls -ln` and a dangling link.

`users.libc/flush_calls` checks [ADR-0077](adr/0077-complete-flushes-on-volatile-files.md). `fsync` and
`fdatasync` succeed for a file and a directory, return `EINVAL` for a pipe and `/dev/null` and `EBADF`
for a closed descriptor. `msync` succeeds on a shared file mapping whose byte is visible through
`pread`. It rejects combined `MS_ASYNC` and `MS_SYNC`, unknown flags and an unaligned address with
`EINVAL`, and an unmapped range with `ENOMEM`. `users.busybox/sync` runs the `sync` applet.

`users.libc/resource_limits` checks [ADR-0078](adr/0078-report-resource-limits-and-cpu-usage.md).
It reads the default limits and unknown resources. It refuses changes to unenforced limits and lowers
`RLIMIT_NOFILE` while descriptor 200 stays open. The case checks `EMFILE` at the new soft limit,
`F_DUPFD` and `dup2` bounds, inheritance through fork and exec, refused unprivileged raises, invalid
orderings and the 256 ceiling. A child burns 20 ms of charged CPU, and the parent's child usage and
`times` then include it. System time remains zero. `users.busybox/ulimit_times` runs ash's `ulimit`
and `times` builtins.

The `users.timers` suite requires at least three CPUs. `absolute_sleep` and
`invalid_arguments` check [native clock IDs](adr/0073-validate-native-clock-ids.md),
including equal tick resolution, a single nanosecond word, unchanged outputs
on rejection and an already expired absolute deadline. Reads accept wall-clock ID 2
and reject ID 3. Sleeps still reject ID 2. Callers that do not
request a remainder must still pass a zero second argument to native `nanosleep`.
The managed-fork [host probe](../scripts/tests/test_userspace_build.py) checks both
arguments while retrying a transient child attachment error.
The `users.timers/cancel_in_flight` fixture waits until its CPU 1/CPU 2 actors
have masked local IRQs before arming the real periodic timer. The callback
must execute off those actor CPUs, so it cannot preempt a participant whose
progress it deliberately waits for. The real cancellation and rejected-restart
assertions, observation window and five-second host deadline are unchanged.
A separate one-shot callback observes CPU 1 enter exit during expiry. CPU 2 must
register its cancellation before CPU 1 exits, wait for dispatch to drain and
reserve the timer again. CPU 0 checks that reservation after both children exit.
The fixture retains the owner through cancellation. Thread destruction happens later.

`timers/dispatch` checks ordinary setup and delayed registration of the second
timer. Its unchanged 100 ms dispatch observation window begins only after both
timers are armed; setup delay cannot consume it. Both phases still require
one-shot and periodic callbacks at or after their deadlines, minimum callback
counts, and no callbacks after cancellation.

`--stability` accepts one core or application lifecycle workload and requires both at least 10,000 completed
cycles and 30 minutes in the same guest. It continues cycling after 10,000 until
the duration is reached. Both guest elapsed time and host-observed case duration
must reach 30 minutes. The host sends a completion permit over the guest's serial
input only after its own 30-minute case deadline and 10,000 reported cycles.
The guest polls that permit through the shared nonblocking console RX owner,
not directly from a UART whose interrupt handler may already have drained it.
The guest continues full cycles until it receives that permit and meets its own
duration gate; calibrated clock drift cannot cause an early successful stop.
Reports record `stability_release_seconds`. The default 30-second case budget becomes a no-progress
deadline, refreshed only by ordered checkpoints with advancing guest time.
The overall guest budget is at least 30 minutes + startup budget + 60 seconds.
Core-only stability remains the default. Full-profile stability must select
`users.applications`. Completing 10,000 real workflows may take longer than
30 minutes. The default total budget is **60,060 seconds** for 2,001 checkpoints
and startup. Both profiles continue running until the host releases the guest.
Neither the minimum duration nor the cycle/resource requirements are reduced.
The required stage matrix is all three architectures in both Debug and Release;
one passing configuration does not establish that matrix or concurrency closure.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload users.lifecycle
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload users.applications
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --stability
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --stability --workload users.applications
uv run scripts/check_riscv64_dispatch.py --manifest build/arm64-debug/moss-artifacts.json --symbols build/arm64-debug/bin/moss.test.elf --gdb gdb-multiarch --runs 3
```

Despite its historical filename, the IRQ probe supports ARM64 exception return
after waitpid and RV64 initial user-stack publication. Both require Debug symbols
and a target-capable GDB. ARM64 executes the kernel's existing timer-compare MSR
under debugger single-step to make a real IRQ pending, restores scratch PC/registers,
then verifies IRQ delivery is deferred until EL0. The complete signal suite must
also pass. RV64 uses the existing pending-software-IRQ probe plus `users.vm`.
Frozen images, symbol hashes, GDB/serial/QEMU logs and results are retained under
`<build>/dispatch-irq/`; failure is not replaced by a later retry. GDB 10.2 works
for the ARM64 probe with ELF-only symbols but rejected the current RV64 QEMU
register description. A locally built GDB 17.2 with its matching data directory
completed three RV64 probe runs; supply that target-capable debugger via `--gdb`.
Debugger setup failures remain errors, not accepted kernel checks.

## Memory Ownership and Boot Inputs

The `heap` and `pfa` suites check real allocation/release and exhaustion. They
snapshot PFA metadata, the early table pool and current page-table trees; heap
writes must not change them, and PFA must never return their pages as free memory.
These are single-worker ownership checks, not concurrent allocator/COW acceptance.

Additional boot-input checks run independently of CMake configure/build:

```sh
uv run scripts/check_pfa_firmware.py --manifest build/riscv64-debug/moss-artifacts.json
uv run scripts/check_heap_layout.py --manifest build/arm64-debug/moss-artifacts.json
```

The firmware check requires QEMU and dtc's `fdtget`/`fdtput`. It reuses an unchanged
image with altered DTBs. On ARM64 and RV64, `--case unaligned_reserved`
checks the test reservation in the frozen DTB, loads a nonzero 8,193-byte
pattern and checks it through QMP at zero free pages and after release. The
validation guest holds the allocations until the runner sends `R` after a
successful peak comparison. The `pfa` directory retains `reserved-before.bin`,
`reserved-peak.bin` and `reserved-after.bin`. RV64 also tests RAM
bank shape, order and capacity, plus missing and zero `/cpus/timebase-frequency`.
OpenSBI can reject a missing property before the kernel starts. The runner records
that firmware diagnostic separately from kernel rejection. A zero value must
reach the kernel and fail hardware initialization. The separate `fdt/interrupt_controllers`
case parses a private platform snapshot with valid RAM, two harts and PLIC contexts.
An absent, empty, zero or oversized timebase must not retain the previous frequency.
`fdt/parser_edges` checks a three-byte property. Neither case reinitializes live hardware.

The heap-layout check requires an existing Ninja build
and LLVM tools. It reuses that build's actual link command to create a disposable
image with an overlapping heap limit; original artifacts and sources are untouched.
Generated images, manifests, DTBs and reports remain under the supplied build directory.

Negative checks require the expected boot diagnostic and no `ready` event. Their
raw guest reports remain errors; the check script succeeds only when rejection is
verified. They do not count an unexecuted functional test as passed.

## Page Permission Boundaries

`mm.permissions` is part of the default functional run. It checks supervisor-only
table defaults, rejects USER attributes in the kernel mapping API, and walks the
production kernel identity/direct-map trees and the current process's hardware
page-table root. Kernel leaves must not carry USER; x86 user mappings must retain
USER throughout their permission chain. ARM64 also verifies the active TTBR1 root.
`kernel_wx` checks that executable kernel leaves are read-only and confined to
the linked text range (including boot text), all direct-map aliases are NX,
and no alias of text/rodata is writable. x86 also checks CR0.WP. The
`address_space_ownership` case creates, COW-clones and destroys real address
spaces, checking inherited kernel permissions, physical-page references,
page-count recovery and unchanged shared kernel tables.
`vma_boundaries` exercises production AddressSpace admission: complete user
address bounds, alignment, reversed ranges, permissions and the reserved
sigreturn page. Ordinary empty VMAs are rejected; the sole exception is the
fixed `HEAP_START` sentinel used for `brk == brk_base`. The case grows that VMA,
rejects an overlapping resize without invoking its mutation callback, shrinks
it back to empty, and rejects a second or displaced HEAP. It also checks access
across adjacent VMAs and rejection at a gap or incompatible permission.
It also rejects a writable executable VMA. `users.vm/access_permissions`
requires anonymous executable `mmap` requests to fail with EACCES, while
ordinary non-executable mappings remain usable. This closes the current
anonymous-memory execution path; code approval and immutable executable
Memory Objects remain separate work under
[ADR-0026](adr/0026-require-explicit-authority-for-executable-memory.md).

`users.vm/brk_lifecycle` enters through the real `brk`, `mmap`, `munmap`, fork,
fault and wait paths. It proves that the initial empty heap faults, a page fully
removed by a non-page-aligned shrink faults, and regrowth supplies a zero page.
It then places an anonymous mapping beyond a guard page and requires conflicting
heap growth to preserve the old break, mapping contents, and inaccessible gap.
Shrinking to the base and regrowing checks the first page again. A sub-page
shrink intentionally retains its containing hardware page.

This is structural U/S and W^X evidence for the present 0-4 GiB mapping contract,
not complete malicious-user fault containment or physical-hardware acceptance.
Ownership snapshots ignore only hardware Accessed/Dirty state; address, permission
and software ownership bits remain protected by the hash. Framework self-checks
verify this distinction without modifying an installed page table.

The `users/user_ranges` case uses actual architecture syscalls to reject invalid
debug pointers, kernel/overflow/reserved mmap ranges, unsupported flags and
read-only/PROT_NONE output. It creates two adjacent anonymous VMAs and exercises
copy-in, copy-out and pathname copying across their boundary, then removes one
VMA and requires EFAULT. Bounded strings without a NUL return ENAMETOOLONG instead
of silently using a truncated name. This follows the current Moss ABI:
clock_gettime writes one u64 nanosecond value for IDs 0–2 and rejects other IDs with EINVAL;
zero-count read/write return EINVAL.
For recoverable copy faults, check `mm.transactions/raw_copy_fixup` and
`users.uaccess`. The `mm.uaccess` suite checks copies racing with unmap and
fork. Full VM lifetime coverage remains open under MOSS-002.
The next case is `users/fork_exec_exit_reap`. `containers.smp` covers CPU1.

## VM and Memory Object Regressions

Run the kernel checks and their userspace consumers together. Repeat with the
`x64-debug` and `riscv64-debug` manifests. Routine short CTest omits
`syscall_contracts` and `users.ipc`.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --workload mm.permissions --workload mm.transactions --workload syscall_contracts \
  --workload users --workload users.vm --workload users.ipc --workload users.libc --workload users.exec
```

- For [partial unmap](adr/0039-unmap-mmap-ranges-in-the-address-space.md),
  `syscall_contracts/edge_paths` checks page rounding, cuts across adjacent
  mappings, surviving PTEs and frame references. Both this case and
  `users/mmap_heap_rollback` force a middle split to fail with `ENOMEM`,
  check the original mapping and cursor, then retry. `users.vm/partial_unmap`
  checks that removed pages fault and private writes leave the parent's bytes
  intact. `users.vm/fork_inheritance` checks that the child inherits the heap
  break and the mapping cursor even when the last mapping has been removed.
- For [shared anonymous memory](adr/0041-share-anonymous-memory-through-memory-objects.md),
  `syscall_contracts/memory_allocation_matrix` checks frame reservation, lazy
  page-table installation and rollback on allocation or VMA admission failure.
  `users.vm/shared_anonymous` and `users.libc/static_runtime` check that the
  parent sees writes to both resident and previously untouched pages after
  the child unmaps the middle page.
- For [stack guards](adr/0043-preserve-stack-guard-gaps.md),
  `mm.permissions/vma_boundaries` and `mm.transactions/map_preserves_existing`
  check the unmapped page below adjacent stack fragments, stack growth and
  rejection of stack removal. `users.exec/boundary_load_plan` and
  `users.ipc/domain_spawn` check the guard during ELF and native domain setup.
- [`users.ipc/memory_object`](../src/userspace/validation/ipc.c) maps a three-page
  object through writable and read-only aliases. It checks size and rights
  errors, zero fill and shared writes across fork and capability transfer.
  It splits a fresh alias, closes both handles, then faults in the surviving
  fragments and checks that the right fragment still addresses the third page.

### Named shared memory and shared ramfs mappings

For [ADR-0054](adr/0054-share-ramfs-pages-with-mappings.md), run these workloads and check the named cases.

- `vfs/writable_lifecycle` checks ownership in the sticky `/dev/shm` directory and cross-device rename.
- `users.libc/static_runtime` checks names, exclusive creation, close-on-exec, descriptor permissions,
  coherence, unlink, name reuse and [live resize within the final page](adr/0059-resize-the-final-shared-ramfs-page-in-place.md).
  A mapped store past the shortened EOF must read as zero after regrowth. Exercise
  [growth through new pages](adr/0063-grow-live-shared-ramfs-mappings.md) with both `ftruncate`
  and extending writes. For [live truncation](adr/0070-revoke-truncated-shared-ramfs-pages.md),
  exercise `truncate` on a ramfs file, `ftruncate` on a `/dev/shm` object and `O_TRUNC` through
  both `open` and `shm_open`. Verify that open file positions and private snapshots stay intact
  and that newly exposed bytes read as zero through existing shared views after regrowth.
- `users.vm/partial_unmap` checks split views, nonzero offsets and growth from zero. After shrink,
  a forked reader must receive `SIGBUS` when it rereads a removed page. A `PROT_NONE` alias must
  raise `SIGSEGV` until access is restored, then `SIGBUS` while the page remains past EOF.
- `syscall_contracts/memory_allocation_matrix` verifies rollback with zero or one free frame
  and final frame recovery. Shrinking must preserve the first frame, remove the second page's
  PTEs from both aliases and drop the second frame's reference count to zero. After regrowth,
  both aliases must share a zero-filled page and retain their original permissions. Check the
  same backing in an unpublished address space and heap recovery when the file becomes empty.
- `mm.concurrent/file_shrink` orders a shrink on a second CPU between the fault's EOF check
  and frame lookup. Check the EOF result, frame lifetime, zero-filled regrowth and cleanup.
- `mm.permissions/vma_boundaries` checks owner-relative indices and release of unused staged pages.
- `users.exec/mutable_snapshot_rollback` checks executable snapshots after page promotion.
- `users.uaccess/partial_read` and `partial_write` check short transfers and first-byte faults.
  [Positioned I/O](adr/0071-position-regular-file-io.md) keeps the shared open position on both paths.
  `syscall_contracts` checks the two slots, signed offsets, access errors and append behavior.
  `users.libc/static_runtime` uses duplicate descriptions and a forked writer with a shared view.
  For [overlapping transfers](adr/0072-preserve-overlapping-ramfs-transfers.md), check the same
  file through a shared buffer across page boundaries, after trimming its first page and at EOF.
  `syscall_contracts/memory_allocation_matrix` checks `ENOMEM` before any overlap is published,
  non-overlapping reads under the same heap pressure and successful retries.
- `vfs/devfs_edges` checks that `getdents` exposes `dev` and `shm` once in their respective
  parents, including copyout retry through a duplicated descriptor. `users.libc/static_runtime`
  enumerates `/dev` through `readdir`.

For [private ramfs snapshots](adr/0055-snapshot-private-ramfs-mappings.md), repeat the VFS,
libc, VM, syscall and exec workloads. A later file change must leave even unfaulted bytes
at their original values. Check that private writes stay private and that the snapshot
does not block truncation.

For [EOF faults](adr/0058-fault-on-whole-pages-past-end-of-file.md), `users.libc/static_runtime` checks
default, caught, ignored and blocked `SIGBUS`. Ignoring or blocking this synchronous fault terminates
the faulting child with `SIGBUS`. `users.vm/private_cow` and `partial_unmap` exercise fork, split
views and `PROT_NONE` precedence. `syscall_contracts/memory_allocation_matrix` checks short copies
and verifies that whole pages past EOF retain no PTE. `vfs/ramfs_errors` checks empty captures.

### Sparse unmap and bounded transfers

- Follow [ADR-0047](adr/0047-ignore-holes-when-unmapping-anonymous-memory.md).
  In `syscall_contracts/edge_paths`, `users.vm/partial_unmap`,
  `users/mmap_heap_rollback`, `users.ipc/memory_object` and `users.libc/static_runtime`,
  verify that repeated `munmap` succeeds and that requests spanning holes
  remove only the mapped portions of the requested range. Invalid ranges and
  attempts to remove protected VMAs must still fail without partial changes.
- Follow [ADR-0048](adr/0048-bound-native-service-mappings-to-one-page.md).
  In `users.ipc/memory_object`, verify that `SYS_MEM_MAP_EXACT` rejects invalid
  or mismatched lengths with `EINVAL` and insufficient rights with `EACCES`.
  The exact three-page mapping must succeed at the unchanged cursor. Verify
  that the production File, Pipe and Console services accept only one-page
  transfer objects and that `SYS_MEM_MAP` still maps the entire boot archive.

Check the named cases and suite completion in current-image reports. The
[focused Debug reports](../moss-todo.md#3121-sparse-unmap-and-exact-object-length-2026-12-30)
cover the syscalls. Both changes still require [physical Pi 3B+ checks](rpi3b.md#physical-kernel-suite-validation)
required by [ADR-0036](adr/0036-develop-a-general-purpose-hybrid-kernel.md).

### Synchronous file operations

Run `syscall_contracts/filesystem_syscall_paths`, `vfs/syscall_error_paths`, `mm.uaccess`
and `users.uaccess` for the [one-image I/O contract](adr/0044-bind-io-to-one-address-space.md).

For [descriptor readiness](adr/0060-wait-for-ordinary-descriptor-readiness.md), run `syscall_contracts`,
`vfs`, `users`, `users.libc`, `users.uaccess`, `users.timers` and `users.signals`. The full-pipe test
waits until the writer has committed its poll sleep before draining the pipe. A handled signal
interrupts the wait even with `SA_RESTART`. On ARM64 and x64 the `users.console_irq` runner sends
one byte at each of two ready markers. The second byte survives two readiness probes and is
consumed by exactly one read. Production boot also checks redirected `read -t` and interactive `top`.

For [console input modes](adr/0064-control-console-echo-and-input-mode.md), run
`vfs/devfs_edges` and `users.libc/static_runtime`. Independent opens and duplicated
descriptors must observe mode changes. Rejected settings leave the old mode intact.
Production boot waits for the prompt from managed ash `read -s -n 1 -t 2`, sends one
public byte without a newline and requires only the explicit result before the next
prompt. The following command must be echoed and produce its own output.

The [masked wait](adr/0061-share-poll-waits-with-atomic-signal-masks.md) adds
`syscall_contracts/kernel_entry_edges` for withdrawal of an interrupting signal and
`users.libc/static_runtime` for exception-only waits at EOF. The same user suites check
temporary mask installation, handler delivery, sigreturn and timer exhaustion.

For [signal inspection and waits](adr/0062-reuse-signal-waits-and-inspect-pending-signals.md),
run `syscall_contracts`, `users.signals` and `users.libc`. Check `kernel_entry_edges` for
signal 31 and reserved bits. `sigaction_race` changes only the handler, then only the mask,
then only the flags between copyout and replacement. The caller must receive the last
old action and install its requested action. The `sigprocmask` and `sigaction_discard` cases exercise
coalescing, repeated inspection, single delivery and removal of ignored signals.
`static_runtime` verifies `sigpending` and `sigsuspend`. In `pipe_interrupted` the parent
waits for the libc child to sleep in `pause` before sending `SIGUSR1`. Both waits return
`EINTR` with `SA_RESTART` and preserve the caller's mask.

Verify both bytes of a wrapped pipe transfer stay with the original image, the replacement
image remains unchanged, and VFS pools and free pages return to their prior counts.

For [mutable ramfs resizing](adr/0053-resize-mutable-ramfs-files.md), run
`vfs/writable_lifecycle`, `users.libc/static_runtime` and `users.busybox/file_redirection`.
Check failed growth, zeroed regrowth, access checks, unchanged positions across independent
descriptions and descriptor use after unlink. The BusyBox case exercises `O_TRUNC`.

### Private page discard

Check [ADR-0051](adr/0051-discard-private-anonymous-pages.md) with `mm.transactions/unmap_reclaims_tables`,
`users.vm/private_cow`, `users.vm/partial_unmap`, `users.vm/access_permissions` and
`users.libc/static_runtime`. Require exact frame recovery, preserved allocation cursor,
unchanged parent bytes, zero-filled refaults and no partial discard across a gap.
Run `users.libc` with both `--cpus 1` and `--cpus 4` to cover filesystem peer selection.

### Private archive mappings

Check [ADR-0052](adr/0052-map-private-initramfs-files.md) in `vfs/ramfs_errors`,
`syscall_contracts/memory_allocation_matrix`, `users.vm/private_cow` and `users.libc/static_runtime`.
Require no position change or retained descriptor reference, rollback under heap pressure,
lazy page reads after close and reuse, correct split offsets and zeroes after the last file byte.
Verify that parent, child and original archive bytes remain independent across writes.

## Static Runtime and Exec

The default functional selection includes `users.libc`, `users.exec` and
`users.busybox`. Run just these real user/kernel paths with:

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --workload users.libc --workload users.exec --workload users.busybox
```

`users.exec` has 32 cases. It checks malformed entry/header/load rejection, file
and address wraparound, page-offset/alignment and reserved/overlap policy,
PT_INTERP/PT_DYNAMIC, orphan file-backed TLS, bad environment pointers, combined
argument/environment count and byte limits, exact accepted boundaries, and empty
vectors. Rejection cases use an argv marker that makes accidental exec observably
different from ENOEXEC. The accepted native limit is 128 strings and 16 KiB
including NULs; static mlibc validates the delivered arguments/environment.
`allocation_rollback` exhausts the real physical-page allocator once, then exposes
one additional page per root/stack/intermediate-table preparation stage. Each
failed syscall must return ENOMEM without replacing the old address space or
process name, changing the open file's position, or leaking heap/pages/files.

`mutable_snapshot_rollback` copies the real child ELF into writable ramfs and
separately exhausts the runtime heap at argument storage, mutable-image object,
image control block, image bytes, address-space object, a partially prepared
VMA list and the address-space control block. Every stage preserves the old address-space identity/root hash/name,
stack canary, sequential file offset, and the complete lifecycle-resource baseline.
After pressure is released, the suite successfully fork/execs. `boundary_load_plan`
executes an independently constructed ELF with non-page-aligned RX/RW segments. It
checks file-prefix and cross-page bytes, BSS/page-tail zero fill, target code execution,
RW writes, RX write faults and RW execute faults. The final four cases are
`source_version`, `registration_gate`, `shared_thread_gate` and `startup_capability`.
`users.libc` also checks that successful exec retains an independent mutable-file snapshot, preserves
ordinary descriptors, and closes only descriptors marked close-on-exec. These
checks close MOSS-016 for the documented fixed-address static subset. They do not
cover multithreaded exec, dynamic linking/relocation, shared LOAD pages or kernel
TLS initialization; unsupported layouts are rejected instead of merged.

BusyBox tests execute the pinned real ash for exit status, command substitution
with exact captured stdout, environment export followed by external shell exec,
pipelines, redirection, directory lifecycle, copy/rename and the combined
application workflow. Repeated application acceptance is the separate
`users.applications` workload described above.

## Console input flushing and output draining

Run `users.signals`, `vfs`, `vfs.smp` and `users.libc` to verify
[input flushing](adr/0066-discard-unread-console-input.md) and
[output draining](adr/0067-drain-console-output-before-changing-mode.md).
In `console_multi_reader`, the runner sends `z` at each of two `MOSS_CONSOLE_FLUSH_READY`
markers. Rejection and `TCSADRAIN` must preserve input. Both `TCIFLUSH` and `TCSAFLUSH`
must clear poll readiness and raw input. After both readers block, the runner sends
`ab` at `MOSS_CONSOLE_MULTI_READY`. Each reader must receive one fresh byte. The report
records `7a`, `7a` and `6162`. The libc test checks the public calls and descriptor
errors. The VFS tests cover writer contention and descriptor lifetime.

## User Floating-Point State

On x64, `users/fork_exec_exit_reap` also checks x87 data/control, MXCSR and
XMM15 across yield and fork, child state changes without parent contamination,
default state after exec, and real x87 invalid-operation termination followed by
parent continuation. Exec validates argc/argv. `containers.smp` additionally
checks inherited FP state on its actual CPU1 child and the surviving CPU0 parent.
`users.signals/inheritance` checks both lanes of XMM0–XMM15, all eight 80-bit x87
values, the x87 control, status and tag fields, and MXCSR across a fork inside a signal handler. Both parent and child must see
the handler pattern after fork and recover the interrupted pattern on signal return.
These checks do not cover every extended register, signal frame or CPU feature.

The additional `users.simd_fault` workload requires a real unmasked SSE invalid
operation to terminate only the child. It is explicit, not part of the default
functional set, and a missing exception remains a failure:

```sh
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json \
  --workload users.simd_fault
```

On a compatible Linux x64 host with access to KVM, run the same guest with
hardware acceleration. The validation runner defaults to TCG. Explicit `--kvm`
requires KVM and records the accelerator in `comparison_environment`. The
`tcg_cache_mib` field is null on KVM. Measurements across different accelerators
are incomparable.

```sh
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json \
  --kvm --workload users.simd_fault --workload users.frame --workload users.signals
```

[QEMU 11.1.3 results](../moss-todo.md#3151-architecture-variants-and-x64-simd-exception-delivery-2026-12-30)
show the assertion passing on KVM and failing on TCG for all three x64 presets.
An earlier QEMU 11.1.1 TCG trace recorded #MF without #XM. QEMU's
[upstream explanation](https://github.com/qemu/qemu/commit/418b0f93d12a1589d5031405de857844f32e9ccc)
distinguishes SSE status-flag emulation from trapping support. Keep the real
arithmetic and require the child's `SIGFPE` wait status.

## Container Ownership

The `containers` suite runs production `LockedList` and `LockedHashMap`: reachable
values survive insertion, unlink/replacement destroys each owned value once, and
a 1,024-node clear/reuse restores heap accounting. Lookup returns a value copy
(a retained `shared_ptr` for owned objects), not node storage. The `held_reader`
case keeps that owner across removal; `reentry` checks snapshot callbacks and
destructors accessing the same container after its lock is released. The fake
RCU reader/callback queue has been removed, not given a periodic drain.

`containers.smp` forks a real userspace child with inherited CPU1 affinity. CPU0
removes an object while CPU1 retains it, then barriers force two creators past
the same-key lookup and race insertion/removal. Assertions verify the actual CPU
IDs, a single published value, exactly one successful removal and final destruction.
Only CPU0 records assertions; the peer publishes results with acquire/release
handshakes. The parent reaps the child before destroying the fixture. A stuck
handshake fails the host case deadline; there are no timed sleeps or mock workers.

Both suites are in the default functional selection.
Run either alone with `--workload containers` or `--workload containers.smp`.
The SMP suite requires at least two CPUs; for `--cpus 1`, explicitly select
single-worker workloads. This is bounded container/SMP boot coverage, not full
scheduler, IRQ-context, driver or IPC lifecycle acceptance; MOSS-006 remains open.

## Single-Function Measurements

There are thirteen built-ins. The original five are `bench.allocate`, `bench.release`, `bench.combined`, `bench.read`, and `bench.getpid`. Allocation and release support orders 0 through 4. `bench.read` measures 256-byte reads from a real 64 KiB ramfs file. `bench.getpid` brackets real user-to-kernel-to-user calls from userspace, rather than calling a handler directly.

The eight additional version-1 scenarios use these fixed parameters and boundaries:

| Scenario | Measured operation and untimed checks |
| --- | --- |
| `bench.fault` | First byte write to each of up to 64 fresh 4 KiB anonymous pages. Mapping and absent-PTE validation precede timing; payload validation and unmapping follow it. Measures the faulting instruction and complete fault/return path, not exclusive handler time. |
| `bench.cow` | First write to each of up to 64 resident 4 KiB pages shared with a live forked child. Before timing, validate COW PTEs and at least two references; afterwards verify the parent's new bytes and child's unchanged bytes, reap and unmap. Fork/setup is not timed. |
| `bench.switch` | Real userspace `sched_yield` round trips, including syscall entry, scheduler and saved-context transfers away and back. A scheduler-counter check rejects a yield that does not switch. This is not the duration of one assembly context-switch routine. |
| `bench.wakeup` | Each real one-shot timer callback captures a counter immediately before the shared `task_wakeup` path; stop at the sleeping CPU-0 worker's first resumed counter read. The 1 ms pre-wakeup wait is excluded. |
| `bench.timer` | Lateness from each one-shot timer's 1 ms deadline to the callback's first counter read. The timer clock's exact rounded conversion is inverted to obtain the deadline counter; setup and the pre-deadline wait are excluded. |
| `bench.lifecycle` | Complete fork, child exec of `/validation_child.elf`, exit 37 and parent wait/reap, up to 64 cycles per batch. Child creation and teardown belong inside this measurement. |
| `bench.signal` | Individually bracket self `SIGUSR1` send to the userspace handler's first counter read. Verify exactly one handler call per send; handler return is excluded from the reported interval. |
| `bench.pipe` | One 1,024-byte write/read pair through real pipe syscalls. Check both transfer lengths, then verify final payload and close descriptors outside timing. Useful throughput is 1,024 bytes per pair, not double-counted; this is single-process transfer, not blocking producer/consumer throughput. |

Signal, switch and pipe batches have a 65,536-operation safety cap. Timer and
wakeup batches have a 64-event cap, so their summed measured latency need not
reach the pilot's approximate 1 ms target. New scenarios have a 30 s default
case deadline; explicit runner budgets still take precedence.

Raw batches identify `measurement_kind`: `event_sum` for signal, wakeup and timer,
`elapsed_batch` for the others. Event sums retain total event ticks and counts;
their reported values are means within each batch and a median across batches,
not per-event percentiles. Empty instrumentation costs are retained without
subtraction. User fixtures are warmed before exact pre/post resource accounting;
later batches must restore heap, physical pages, processes, threads, user/stack
pages, descriptors and File references. Timer fixtures also require exact
resource recovery and synchronous callback cancellation before stack teardown.

Register a kernel callback inside `register_benchmarks()` in
[benchmark_control.cpp](../src/test/validation/benchmark_control.cpp).
For a named callback such as `allocation_benchmark`, put the implementation in
[benchmark_cases.cpp](../src/test/validation/benchmark_cases.cpp) and its declaration in
[benchmark.hpp](../src/test/validation/benchmark.hpp).

```cpp
bench::register_benchmark("bench.my_function", [](bench::Context& context) {
  // Create bounded, scenario-owned fixtures here, not during registration.
  context.measure_batches(
      [&](usize count) { return prepare_owned_inputs(count); },
      [&](usize index) { invoke_production_function(index); },
      [&](usize count) { return validate_and_release_owned_inputs(count); });
});
```

The three application-specific functions above are author-provided: prepare and cleanup return `bool`; the operation returns `void` and retains its result in the fixture for untimed validation. A failed prepare still invokes cleanup, so partially initialized fixtures must be safe to release. Cleanup failures invalidate the scenario. Refer to `allocation_benchmark` for a complete production example with bounded ownership and free-page accounting.

Add the `bench.*` ID to `CATALOG` in [kernel_validation.py](../scripts/kernel_validation.py).
For functional cases, call `ut::register_test` inside `ut::register_suite` in
[`declare_cases()`](../src/test/validation/registry.cpp) or a domain registration function.
Match the host case order and, for user cases, the [userspace dispatch](../src/userspace/validation.c).
Bump `CATALOG_VERSION` when identities or meanings change. Check `functional_workloads()`
and [CTest registration](../CMakeLists.txt) separately for new suites.

Use unique suite and benchmark IDs and unique case IDs within each suite.
IDs need static lifetime and 1–80 ASCII letters, digits or characters from `_-.=/`.
The [test registry](../src/test/framework/ut_kernel.hpp) holds 512 cases across 48 suites.
The [benchmark registry](../src/test/framework/benchmark.hpp) holds 16 benchmarks.
The guest registers all suites in the image, including selftests and explicit-only suites,
before it filters cases by workload.

Counters are ordered and frequencies are validated: ARM64 CNTFRQ/CNTVCT, RISC-V 64 DTB timebase/time, and x86 CPUID.15 or three bounded PIT-channel-0 calibration samples. A bounded pilot selects an operation count, then all batches keep it fixed. The worker is pinned to CPU 0; other CPUs stay online and normal interrupts remain enabled during measured kernel operations.

Raw ticks and empty-loop/counter overhead are retained, without exact overhead subtraction. Reported medians summarize batch-average elapsed time per operation, including callees and residual loop/result-storage costs. They are not per-call latency percentiles, exclusive function CPU time, hardware CPU cycles, or native-hardware performance claims. Do not run other benchmark runners concurrently when collecting comparison data.

On Linux, `--host-cpus 8,9,10,11` additionally binds guest vCPUs 0–3 to those
distinct eligible host CPUs. This is separate from the kernel worker's CPU-0
affinity. The runner starts QEMU paused, uses its
[QMP control protocol](https://www.qemu.org/docs/master/interop/qmp-spec.html)
to discover vCPU thread IDs, verifies each belongs to its child QEMU process,
applies and reads back every affinity, then resumes the guest. Missing or failed
binding cannot silently launch an unpinned accepted measurement. Reports retain
the actual thread/CPU mappings; offline comparison validates that evidence.
Select CPUs appropriate to your host; this option does not isolate their SMT
siblings, reserve exclusive CPU time, or change the host frequency governor.
For pinned runs, the report also records each selected CPU's governor (or its
unavailability); different recorded governors are incompatible comparison
environments. Changing a governor is a separate, explicitly authorized host
operation, not an automatic runner side effect.

## Reports and Baselines

Completed runs retain `results.json`, per-case `junit.xml`, and original `<workload>/serial.log` and `qemu.log`. A local write failure may leave only the last complete checkpoint; check the exit status and `finalized` before using a report. The JSON records build/compiler flags, revision, dirty state, image/fixture hashes, QEMU arguments, resources, clock calibration, raw batches, completion, host termination reason and raw child exit status. Expected fatal self-checks retain both the expected and observed outcome.

The validation build writes `<validation-image>.provenance.json` beside the image. Reports use that build-time record, not the current checkout's HEAD. An image/initramfs mismatch requires a rebuild; missing source records are marked `source_status: unrecorded`, not attributed to the current source. Keep source files stable while building: the source snapshot is recorded at link completion, not continuously during compilation.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-release/moss-artifacts.json --benchmark --output build/results/baseline
uv run scripts/kernel_validation.py run --manifest build/arm64-release/moss-artifacts.json --benchmark --baseline build/results/baseline/results.json --output build/results/current
uv run scripts/kernel_validation.py compare build/results/baseline/results.json build/results/current/results.json
```

The baseline is read-only and explicit. Matching scenarios reuse its valid operation count. Offline comparison launches no QEMU, revalidates raw evidence, and refuses incomplete/invalid or incompatible measurements. Revision and image hashes can differ; workload version, parameters, fixtures, build policy and execution environment must match. The two-report `compare` command is informational; use the separate repeat-based gate below for a blocking decision.

### Repeated-Measurement Gate

`scripts/performance_gate.py` requires at least five independent baseline reports
from one exact source/image/fixture and three independent candidate reports from
one exact source/image/fixture. Each must complete the full current benchmark
catalog in Release. Collect them sequentially without competing validation or
benchmark jobs, using `run --baseline` to keep per-scenario operation counts fixed.
Repeated or relabelled raw measurements cannot manufacture independent runs.

Supply each path with repeated `--baseline` and `--current` arguments, plus a new
`--output` path. The gate retains the input paths and report hashes and never
overwrites prior results. Without `--max-noise`, it reports calibration values
but remains incomplete; no maximum acceptable noise has been silently chosen.
After reviewing repeated-run variability, explicitly supply an accepted maximum
run-to-run noise ratio with `--max-noise` in a separate output run.

The user confirmed **5% as the trial noise ceiling on 2026-09-15**. Use
`--max-noise 0.05`; the CLI still requires an explicit value for a gate decision.
This caps variability in both repeat groups, not the permitted slowdown.
Set `perf_evidence` to your campaign directory and choose a new output filename.
This example uses the historical pinned x64 Release path.

```sh
perf_evidence=build/performance-pinned.uoPXu1/x64-release
uv run scripts/performance_gate.py --max-noise 0.05 \
  --baseline "$perf_evidence/run-0/results.json" \
  --baseline "$perf_evidence/run-1/results.json" \
  --baseline "$perf_evidence/run-2/results.json" \
  --baseline "$perf_evidence/run-3/results.json" \
  --baseline "$perf_evidence/run-4/results.json" \
  --current "$perf_evidence/run-5/results.json" \
  --current "$perf_evidence/run-6/results.json" \
  --current "$perf_evidence/run-7/results.json" \
  --output "$perf_evidence/trial-noise-005-replay.json"
```

For each scenario, let `B` be its five-or-more baseline run medians. Observed noise
is `max(B) / min(B) - 1`; the empirical upper bound is
`max(B) * (1 + noise)`. All candidate run medians above that bound establish a
regression; all at or below it pass that scenario. Mixed results, incompatible
evidence, or baseline/candidate noise exceeding the explicit maximum remain
incomplete. This conservative empirical rule is not a statistical confidence
interval. The output records every run median, calibrated bound and decision.
Exit codes are `0` for all scenarios passed, `1` for a confirmed regression, and
`2` for incomplete evidence. A noise limit is not a fixed regression percentage;
the scenario regression bounds come from the measured baselines.

The gate's host tests include real command-line exit codes. The historical
five-scenario results do not cover the expanded thirteen-scenario catalog.
Current collection settings, raw evidence and acceptance outcomes are recorded
in the [expanded performance acceptance record](kernel-validation.md#expanded-performance-acceptance-on-2026-09-15).

Host-tool regression tests use `uv run pytest scripts/tests`. The default marker
expression excludes `slow` isolated runtime builds. Run the expensive integration
tier explicitly with `uv run pytest scripts/tests -m slow -o addopts=`. Report
host checks, QEMU results and physical Pi 3B+ acceptance separately.
