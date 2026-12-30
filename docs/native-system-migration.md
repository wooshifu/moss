# Native System Migration Status

This preserves the implementation snapshot and historical service-migration
plan under [ADRs 0008–0033](adr/0008-default-to-isolated-system-services.md).
[ADR-0036](adr/0036-develop-a-general-purpose-hybrid-kernel.md) now changes the
destination: ordinary VFS, VM, POSIX execution and initial storage/network
data paths remain in the kernel. The first two table columns describe existing
paths; the third column and implementation order below retain the superseded
plan for reference. Use the [current roadmap](kernel-roadmap.md) for new work.
The earlier [BusyBox delivery](adr/0006-validate-general-purpose-kernel-capabilities.md)
excluded network/persistence; that exclusion does not limit the expanded goal.

| Boundary | Current source and observed behavior | Historical service-migration plan (superseded) |
| --- | --- | --- |
| Native authority and IPC | Capability handles, bounded calls, Memory Objects, domain observation and termination are exercised by [production validation](kernel-validation-usage.md). Nested calls inherit the earliest active caller deadline when each call begins; the kernel also tightens an active wait chain when a later donor is bound. The [supervisor](../src/userspace/moss_init.c) starts and restarts isolated process, namespace and file services. | Close service-specific recovery and resource ownership under caller timeout, concurrent exit and service death. The current user ABI cannot bind a new donor to a server already blocked downstream, so this deadline path still needs a production interleaving test. A restarted endpoint must not inherit authority from the old incarnation. |
| POSIX processes | The [Process Compatibility Service](../src/userspace/moss_process_service.c) owns managed IDs, parentage, process groups, sessions, wait records and scoped signals. [Managed mlibc](../third_party/mlibc/sysdeps/moss/sysdeps.cpp) uses badged sessions for these operations. The [supervisor](../src/userspace/moss_init.c) places its shell tree in a native scope and drains that scope before replacing a failed process service. In validation mode it also launches a scoped Loader to register a native probe as its managed child. The service checks native scope membership for child registration and attachment. After replacement, the supervisor checks that both its old session and a session delegated to the old shell return `EPIPE`. A controlled recovery probe now checks that a Console Service holding a delegated Reply keeps a real Process Service call pending across that service's death, and that dropping the holder releases the caller with `EPIPE`. The [kernel syscall table](../src/kernel/src/syscall_table.cpp) still supplies the legacy PID, credential, signal and wait paths. Under [ADR-0049](adr/0049-include-supplementary-groups-in-access-checks.md), `getgroups` and `setgroups` operate on supplementary groups in the kernel process credentials. VFS uses these groups for path traversal and `exec`. Group membership grants no native capability rights. The managed service [checks committed exec](adr/0057-observe-committed-exec-through-domain-inspection.md) before a parent changes a child's process group. | Exercise orphaned exit records under concurrent service loss. Move compatibility credentials and complete child notification, terminal job control and signal policy. Remove legacy POSIX policy only after its remaining callers migrate. |
| Files and paths | The [native namespace service](../src/userspace/moss_namespace_service.c) handles a flat root; the [file service](../src/userspace/moss_file_service.c) keeps volatile file contents and returns file capabilities. Opened file capabilities support size queries, atomic append and exclusive create within one service request. The [process service](../src/userspace/moss_process_service.c) holds an internal 0–255 descriptor view for file, directory, pipe and console objects, with shared open descriptions, duplication, status queries and mutable close-on-exec. It can enumerate the flat root through a read-only directory capability and import a caller's transferable File Object Capability without repeating namespace lookup. Supervised [pipe](../src/userspace/moss_pipe_service.c) and [console](../src/userspace/moss_console_service.c) services serve bounded object I/O; the console input ring has no physical reader yet. Validation mode uses private Loader images in unlisted objects hidden from the directory listing. Boot-backed snapshots share immutable archive bytes without consuming the 16 MiB volatile-file content budget; writable probe files and snapshots of mutable files still consume it. Sealing one of these objects rejects later write, append and resize requests through every sender. The [mlibc descriptor path](../third_party/mlibc/sysdeps/moss/sysdeps.cpp) still calls the kernel, whose [open handler](../src/kernel/src/syscall_table.cpp) invokes kernel VFS. | Complete blocking, cancellation and lost-reply semantics, physical console input, current directories, traversal and remaining metadata before redirecting mlibc. Migrate selected BusyBox workflows before deleting the kernel VFS path. Define filesystem-service restart and file-object lifetime separately from namespace restart, and account for private images independently of ordinary file capacity. |
| Executable images and memory | The kernel accepts explicit data pages, approved immutable code versions and an initial stack through a factory-authorized native domain spawn. A spawn made inside a recovery scope inherits that scope, including when factory authority was delegated. Code snapshot and approval are separate capabilities; a reviewer can query a version's kernel-held page count before approval, and native spawn rejects unapproved executable pages. The supervised [Loader Service](../src/userspace/moss_loader_service.c) parses bounded static ELF, including a static libc TLS template, from an explicitly transferred, sealed and unlisted File Object Capability. In validation mode, the supervisor prepares that object from the boot file service, runs both freestanding and libc probes, and registers a child spawned by a scoped Loader with the Process Compatibility Service. Production checks cover malformed images and Loader/Code Authority restarts. Ordinary [exec](../src/kernel/src/syscall_table.cpp) still parses and maps ELF in the kernel. The kernel denies executable anonymous `mmap`. [ADR-0050](adr/0050-change-anonymous-mapping-permissions.md) limits `mprotect` on private and shared anonymous mappings to read, write or no access. Each native Memory Object mapping retains its original permission ceiling across splits, handle closure and `fork`. This implements only the initial authority boundary in [ADR-0026](adr/0026-require-explicit-authority-for-executable-memory.md). | Extend the Loader protocol from the probe to ordinary images and define pager contracts, then enforce approval-instance rights across aliases, repaging, revocation and service failure before moving ordinary loading out of the kernel. Verified bootstrap authority is a separate [ADR-0027](adr/0027-establish-initial-authority-through-verified-boot.md) gate. |
| Devices and higher services | Production still links [console and platform drivers](../src/drivers/) in the kernel. The kernel socket handlers return `ENOSYS`; this does not provide the Network Stack Service in [ADR-0020](adr/0020-run-network-stacks-as-userspace-services.md). | Isolate a driver only after interrupt, MMIO, DMA and reset authority are scoped to its recovery domain, with hardware DMA confinement or an explicit trusted exception. Network, graphics and power policy services follow their own device and recovery prerequisites. |

The [mlibc contracts](third-party-sources.md#native-build-contract) for supplementary groups and anonymous
`mprotect` passed the [nine-preset QEMU matrix](../moss-todo.md#3123-anonymous-mapping-permissions-2026-12-30).
The kernel VFS [retains one address space](adr/0044-bind-io-to-one-address-space.md)
for each synchronous copy operation. [Ramfs resize](adr/0053-resize-mutable-ramfs-files.md)
serves ordinary `truncate`, `ftruncate` and `O_TRUNC` callers. The native file service
retains its separate sealing and quota rules. [Catalog 109](../moss-todo.md#3128-ramfs-resize-and-block-polling-2026-12-30)
covers those QEMU images. [Named shared memory](adr/0054-share-ramfs-pages-with-mappings.md) now uses
ordinary kernel descriptors and shared ramfs frames. The native capability wrapper retains its own
rights checks. [Catalog 110](../moss-todo.md#3129-named-shared-memory-and-short-writes-2026-12-30)
covers both paths. Physical Raspberry Pi 3B+ acceptance remains open.

The file service receives the raw boot archive as a read-only Memory Object, parses its root entries in userspace and serves boot images without charging them to the volatile-file budget. In validation mode, the supervisor requests private, sealed snapshots of its boot-backed Loader probes; these share the immutable archive mapping for the File Service incarnation. That mode also creates a malformed private image and a mutable named probe, checks that sealing rejects mutation, and verifies that a snapshot of mutable content is independent of its source. The Loader also requires a successful seal before reading any incoming image; a named public file fails that gate. Ordinary `exec` and BusyBox file descriptors still use kernel VFS, so this remains a boot-file data boundary rather than completion of the filesystem and Loader ADRs.

Normal boot starts the services needed by the managed shell, creates that shell, then launches Code Authority and Loader without waiting for protocol self-tests. The first shell has no termination handles for those two later services. `shell_spawned` timing marks the parent's successful shell attach, not the first interactive prompt; `services_ready` marks completion of the deferred launches. The production boot runner adds `/moss-init-selftest` only to its private copy of the boot archive, enabling the full Loader, Code Authority and Process bridge checks before shell creation for validation and recovery coverage.

## Historical implementation order (superseded by ADR-0036)

1. Close process-service recovery first. Fault injection showed that an old
   managed grandchild survived process-service restart because the old
   registry disappeared and the supervisor only retained its direct shell
   handle. Native fork now inherits the supervisor's shell scope, and the
   supervisor closes, terminates and drains that scope before starting a new
   compatibility namespace. The production boot probe waits for an adopted,
   live grandchild before killing the process service and rejects survival after restart.
   The process service now requires that child registration and attachment
   target domains in the same scope. After a restart, the supervisor confirms
   both its previous badged session and the session delegated to its old shell
   cannot call the replacement endpoint. The production recovery probe now
   sends an unscoped caller's `FD_WAIT` through the real process service,
   confirms that the console service holds its Reply, kills the process
   service, and observes the caller still blocked. It then stops the reply
   holder and requires `EPIPE` from the pending call. The management shell
   still uses kernel-backed stdio, so the console waiter's root-only count
   isolates this probe. Exercise orphaned exit records under concurrent
   service loss before treating process recovery as complete.
2. Establish one POSIX descriptor view for regular files, pipes and console
   under the [descriptor migration contract](native-posix-descriptors.md)
   before redirecting mlibc's `open`/`read`/`write`/`close` calls. Its interface
   must preserve shared open-description offsets across `dup` and `fork`,
   per-descriptor close-on-exec behavior, and capability cleanup on close,
   exit and service death. Then move operation families through namespace and
   file-object capabilities. Run real ash and file-utility workflows on the
   new path in all six architecture/build combinations. Keep the old VFS path
   until those workflows and failure cleanup pass on the replacement.
   The current managed process session survives `exec` through the startup
   auxiliary vector; a userspace descriptor table needs an equally explicit
   handoff. During the transition, kernel-backed pipes and console handles
   still share POSIX descriptor numbers with capability-backed files. A table
   copied only in libc memory would split offsets after `fork` and disappear
   after `exec`.
   An internal file, pipe and console descriptor view now shares offsets and
   object references through the process service and clones references for
   managed children. Native `FD_STAT` reports file kind, incarnation-scoped
   identity and size without changing a shared open-description offset.
   Native `FD_READDIR` lists the flat root using a shared cursor; libc still
   uses kernel `getdents`.
   Native `PATH_STAT` queries a path through the namespace without allocating
   a descriptor. Relative names resolve from the native flat root; the
   namespace resolves leading `.` and `..` there and reports object kind on
   open. Libc still uses kernel `stat` and `lstat`.
   Managed libc reports successful exec from the preinit
   array so the service closes marked entries before program constructors.
   The production probe checks that
   `dup` clears that flag, the duplicate survives fork and exec, and the
   parent's marked entry remains open. A caller can explicitly request a
   transferable file capability from the namespace and install it into this
   view; a send-only lookup remains nondelegable. The supervisor seeds 0–2
   from a console service and the process service installs pipe pairs in the
   same table. Managed libc still uses the kernel descriptor table.
3. Extend the current capability-fed Loader probe to ordinary image parsing,
   then move external page supply to userspace after its kernel authority and
   immutable-content invariants are testable. Use separate checks for
   approval, revocation, repaging and failed services.
4. Isolate device recovery domains and add network, graphics and power policy
   services when their platform mechanisms exist. QEMU results alone do not
   establish physical DMA confinement, display isolation or power behavior.

For each migrated boundary, retain the original failure evidence and require
six-configuration build/application/production checks, targeted fault
injection, resource recovery and comparable performance evidence. Report
physical-board validation separately from QEMU and cross-compilation.
