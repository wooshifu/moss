# MOSS 内核能力与待办

> 当前目标（2026-10-18）：按 [ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md)
> 开发通用混合内核，优先级与验收门槛见 [路线图](docs/kernel-roadmap.md)。旧 ADR 的服务迁移清单保留为历史切片，不再要求迁出普通 VFS/VM/exec 或先完成第二套 POSIX 系统。

> 源码复核基线：2026-09-23，`abeba591`（当次未重跑 QEMU）。之后的当前九预设运行验收见 [moss-todo.md](moss-todo.md) 第 3.59～3.75 节。历史实现与实测保留原日期；源码与旧报告的对应关系见第 3.41 节。
> ADR 迁移复核基线：2026-09-24，`c970c13`；新增能力和服务的状态见下文“ADR 迁移”。上面的 44/44 九预设记录早于该基线；IPC 收敛后的 **53/53 CTest** 见 [3.76](moss-todo.md#376-旧-ipc-与生产-capability-ipc-分界2026-09-24)。
> 启动驱动边界复核：2026-09-24，`290339e`；九预设 **53/53 CTest**、关闭测试的独立生产构建及符号检查见 [3.77](moss-todo.md#377-启动机制与旧设备框架分界2026-09-24隔离工作树)。
> IPC 优先级继承复核：2026-09-24，`ded02f6` 加本次工作树；九预设 **53/53 CTest**，细节与剩余交错验收见 [3.78](moss-todo.md#378-同步-ipc-的传递式优先级继承2026-09-24)。
> IPC 取消与服务死亡复核：2026-09-24，九预设 **53/53 CTest**，两个已认领请求交错见 [3.79](moss-todo.md#379-已认领-ipc-的取消与服务死亡交错2026-09-24)。
> IPC 已认领超时复核：2026-09-24，九预设 **53/53 CTest**；调用方及迟到 reply 的 `ETIMEDOUT` 顺序见 [3.80](moss-todo.md#380-已认领-ipc-的-deadline-与迟到-reply2026-09-24)。
> IPC reply 与取消竞争复核：2026-09-24，九预设 **53/53 CTest**、x64 Debug 重复五次；胜者一致性见 [3.81](moss-todo.md#381-同步-reply-与信号取消的胜者一致性2026-09-24)。
> IPC 优先级倒置时延复核：2026-09-24，九预设 **53/53 CTest**，全部 `users.ipc/priority_latency` 通过；关闭优先级捐赠的 x64 反向对照超时，见 [3.86](moss-todo.md#386-同步-ipc-优先级倒置时延验收2026-09-24)。
> IPC deadline 继承复核：2026-09-24，嵌套调用按当前调用者的最早绝对 deadline 截止；验证范围与在途调用的限制见 [3.100](moss-todo.md#3100-同步-ipc-嵌套调用的-deadline-继承2026-09-24)。
> 代码批准实例撤销复核：2026-09-24，九预设最终 **53/53 CTest**，`users.ipc/code_revocation` 全部通过；关闭撤销状态变更的 x64 反向对照失败。并发矩阵中两次 x64 `vfs` 超时已在串行重跑通过，见 [3.87](moss-todo.md#387-原生域代码批准实例与撤销2026-09-24)。
> 批准服务死亡后权能存续复核：2026-09-24，九预设 **53/53 CTest**，`users.ipc/code_service_survival` 全部通过；服务进程退出后的已发行实例准入、保留撤销权及替代进程的显式重新委托见 [3.88](moss-todo.md#388-代码批准服务进程退出后的权能存续2026-09-24)。
> 独立代码审批服务复核：2026-09-24，九预设串行 workflow **53/53 CTest**、全部生产启动 92 步通过；supervisor 私有请求、旧服务死亡后的独立撤销和新服务交接见 [3.89](moss-todo.md#389-独立代码审批服务与-supervisor-交接2026-09-24)。
> 用户态 Loader 首条原生程序路径复核：2026-09-24，九预设串行 workflow **53/53 CTest**、全部生产启动 109 步通过；不具名文件 capability、有效/畸形 ELF、服务死亡恢复及限定范围见 [3.90](moss-todo.md#390-用户态-loader-service-的首条原生程序路径2026-09-24)。
> Reply capability 交接复核：2026-09-24，九预设 **53/53 CTest**，三项新增 `users.ipc` 用例全部通过；请求/响应路径的跨进程移动、持有者丢弃与服务退出后的优先级重绑见 [3.91](moss-todo.md#391-reply-capability-跨进程交接2026-09-24)。
> Loader/Process Service 交接复核：2026-09-24，九预设 **53/53 CTest**、11 份生产启动报告各完成 **113 步**；原生域登记、身份与退出观察、服务换代后的再次交接见 [3.93](moss-todo.md#393-loader-原生域与-process-compatibility-service-交接2026-09-24)。
> Lint 工具可执行性复核：2026-09-24，排除 3363 个 vendored 文件时不再把约 181 KiB 正则放进单个命令行参数；47 个定向宿主测试和真实 ARM64 clang-tidy 启动通过，见 [3.94](moss-todo.md#394-clang-tidy-排除过滤器的参数长度2026-09-24)。
> Loader 启动参数复核：2026-09-24，九预设 **53/53 CTest**、11 份生产启动报告各完成 **113 步**；私有 `RUN` 请求传递有界 `argv/envp`、畸形请求拒绝与三架构真实启动验收见 [3.95](moss-todo.md#395-loader-原生域启动参数2026-09-24)。
> Loader 静态 libc 镜像复核：2026-09-24，九预设 **53/53 CTest**、11 份生产启动报告各 **113 步**；文件服务容量与原生域 4096 页上限对齐，用户态 Loader 可装载含文件初始化 TLS 的静态 mlibc 程序，见 [3.96](moss-todo.md#396-loader-静态-libc-镜像与-tls-模板2026-09-24)。
> Loader 私有镜像封存复核：2026-09-24，九预设 **53/53 CTest**、11 份生产启动报告各 **113 步**；不具名镜像在交给 Loader 前不可再写入或缩容，见 [3.97](moss-todo.md#397-loader-私有镜像封存与拒绝写入2026-09-24)。
> 启动文件与服务交接整合复核：2026-09-24，九预设 **53/53 CTest**、九份生产启动报告各 **165 步**；静态 libc 镜像从只读 File Service 复制并封存，Loader 子域在恢复 scope 中登记，见 [3.98](moss-todo.md#398-启动文件与-loaderprocess-交接整合2026-09-24)。
> Loader 入站封存门禁复核：2026-09-24，主线阶段九预设 **53/53 CTest**、11 份生产启动报告各 **113 步**；与启动归档及受管子进程交接合并后再通过 **53/53 CTest**、九份生产启动报告各 **165 步**。Loader 在读取前自行封存，公开具名文件经真实 `RUN` 被拒绝，见 [3.99](moss-todo.md#399-loader-入站文件封存门禁2026-09-24)。
> 具名文件快照装载复核：2026-09-24，与只读启动归档和原生服务路径合并后，九预设 **53/53 CTest**、九份生产启动报告各 **165 步**；根端点按名生成已封存快照，源文件继续可写，Loader 在源文件被改坏时仍从快照启动，见 [3.101](moss-todo.md#3101-具名文件的不可变装载快照2026-09-24)。
> 原生描述符容量错误复核：2026-09-24，九预设 **53/53 CTest**、九份生产启动报告各 **165 步**；File Service 内容配额拒绝沿 Process Service 保留为 `NO_SPACE`，受管状态映射为 `ENOSPC`，见 3.102。
> Process Service 在途 Reply 恢复复核：2026-09-25，九预设 **53/53 CTest**、九份生产启动报告各 **167 步**；真实 `FD_WAIT` 经 Process Service 把 Reply 转交 Console Service 后，接收端死亡不提前结束调用，持有者退出才返回 `EPIPE`，见 3.103。
> 本文取代旧清单中“完成即可靠”“x86/RISC-V 64 仅为启动桩”的描述。
> 审计问题的原始证据、当前状态及完整验收条件见 [moss-todo.md](moss-todo.md)；MOSS-001～032 沿用原编号，不重新编号。

## Current verification

[Catalog 139](moss-todo.md#3166-pipe-read-spans-and-cpu-requirements-2026-12-31)
passed 3,552 functional cases, nine 257-step production boots and 315 serial CTest entries.
The pipe reader now copies up to two ring spans instead of one byte per user copy.
With the same RV64 Debug fixture, three isolated `users` CTest runs took 2.07–2.11 s
instead of 4.54–4.70 s. The outer limit remains five seconds.
All [34 Pi suites](docs/rpi3b.md#physical-kernel-suite-validation) passed on each of three
QEMU `raspi3b` builds (331 cases each). Physical acceptance remains open.
See [shared file I/O and clock checks](moss-todo.md#3164-shared-file-io-clocks-and-concurrent-lifetimes-2026-12-31),
[flagged pipes and native sleep](moss-todo.md#3165-flagged-pipe-recovery-and-native-sleep-calls-2026-12-31)
and the original RV64 Debug CTest timeout. Retries do not erase the first result.
The [later host checks](moss-todo.md#3167-catalog-139-lifecycle-and-terminal-reports-2026-12-31)
include terminal event consistency and QEMU control sockets under long temporary paths.
All 1,037 applicable tests passed. The Windows console check did not run on Linux.
The final runner repeated all 3,552 default cases and 315 CTest entries on unchanged images.
[Additional QEMU runs](moss-todo.md#3164-shared-file-io-clocks-and-concurrent-lifetimes-2026-12-31)
covered 2- and 16-CPU handoffs, 30 three-CPU scheduler/timer repetitions, Sv39, Sstc off,
x64 `pc` and KVM, 57 PVH and 45 DTB scenarios. Six Debug and Release images passed
100 application workflows each. These short runs are not long-term stability evidence.
[Fresh Debug and Release builds](moss-todo.md#3155-fresh-builds-and-x64-long-double-underflow-2026-12-30)
passed 2,344 cases, six production boots and 204 serial CTest entries with compiler caching disabled.
Six [catalog 139 core stability runs](moss-todo.md#3167-catalog-139-lifecycle-and-terminal-reports-2026-12-31)
completed 1,633,400 cycles. All eleven counters matched baseline at 16,340 checkpoints.
The earlier [catalog 129 runs](moss-todo.md#3156-core-stability-with-deferred-terminal-modes-2026-12-30)
completed 1,995,700 cycles.
The nine catalog 139 images each passed 1,000 four-CPU `users.applications` workflows
(9,000 total, 1,809 checkpoints). These were routine runs. The [BusyBox stability runs](moss-todo.md#3153-busybox-stability-with-input-flushing-2026-12-30)
completed 60,030 workflows on the earlier catalog 128 images, including RV64 Debug retry 5. The audit tracks 11 closed and 21 open items.

The [2026-12-30 audit](moss-todo.md#3118-hybrid-kernel-regression-evidence) identifies exact presets, source and
image hashes, failures and retries. Focused QEMU coverage advances the items below. Keep physical Pi 3B+
acceptance and same-board Release/Linux performance open for current-source features.
See [console and firmware checks](moss-todo.md#3120-console-managed-fork-and-firmware-isolation-2026-12-30)
and [sparse unmap and exact mappings](moss-todo.md#3121-sparse-unmap-and-exact-object-length-2026-12-30)
for the updated Debug runs and earlier failures.
The [supplementary group checks](moss-todo.md#3122-supplementary-groups-and-production-recovery-2026-12-30)
and [anonymous mprotect checks](moss-todo.md#3123-anonymous-mapping-permissions-2026-12-30) include
nine-preset QEMU results. The first RISC-V Debug CTest run timed out on VFS. Three isolated retries passed.
See [synchronous I/O and sparse VM](moss-todo.md#3127-synchronous-io-and-sparse-virtual-memory-2026-12-30)
and [ramfs resize and block polling](moss-todo.md#3128-ramfs-resize-and-block-polling-2026-12-30).
[Catalog 113](moss-todo.md#3131-scheduler-fixture-isolation-and-integrated-matrix-2026-12-30) passed 3,480 QEMU cases, 306 CTest runs and nine 184-step production boots.
See [private mappings and mount enumeration](moss-todo.md#3130-mount-enumeration-and-private-file-snapshots-2026-12-30). The earlier x64 scheduler guest exit remains unattributed.
Host write pressure reproduces the catalog 108 and [catalog 122](moss-todo.md#3140-pending-signals-and-interruptible-waits-2026-12-30) flush timeouts. See [§3.168](moss-todo.md#3168-virtio-flush-latency-under-host-write-pressure-2026-12-31).

See [live shared growth](moss-todo.md#3141-live-shared-file-growth-and-resource-pressure-2026-12-30) and [console input and architectural return checks](moss-todo.md#3142-console-input-and-architectural-return-checks-2026-12-30) for the catalog 123 and 124 results.

See [core stability and application recovery](moss-todo.md#3143-core-lifecycle-stability-and-application-recovery-2026-12-30) and [child adoption and exit](moss-todo.md#3144-child-adoption-and-exit-2026-12-30) for the initial adoption checks. The RV64 RelWithDebInfo flush timeout matches the host flush delay in §3.168.
See [catalog 125 stability](moss-todo.md#3145-stability-after-the-exit-changes-2026-12-30) and [catalog 126 stop wakeups and retained status](moss-todo.md#3146-adopted-stop-wakeups-and-retained-status-2026-12-30) for the separate RV64 Debug timeouts.
See [catalog 126 stability](moss-todo.md#3147-core-and-application-stability-after-adoption-2026-12-30) and [firmware scenarios](moss-todo.md#3148-firmware-tables-and-the-rv64-timer-2026-12-30) for later checks.

The [catalog 127 matrix](moss-todo.md#3149-received-replies-x64-register-state-and-runner-cancellation-2026-12-30) covers received Replies, x64 XMM inheritance and cancellation during report publication.

See [console input flushing](moss-todo.md#3150-discard-unread-console-input-2026-12-30) for the catalog 128 builds, initial timeouts and serial reruns.

See [architecture variants and x64 KVM](moss-todo.md#3151-architecture-variants-and-x64-simd-exception-delivery-2026-12-30) and [core stability](moss-todo.md#3152-core-stability-with-input-flushing-2026-12-30) for additional catalog 128 checks.

## 状态口径

- `[x]`：这一行限定的实现或验证已完成，不代表整个子系统已可靠。
- `[ ]`：仍有实现或验收工作；“部分实现”“待专项验收”不算关闭。
- “已有代码”与“实测通过”分别列出。单次 fork/exec、四核启动和宿主测试通过，不能代替隔离、并发、失败回滚或长循环验收。
- 带日期的“工作区”沿用当时验证记录的措辞，不表示当前 `abeba591` 仍有未提交实现；3.40 的运行结果也不表示本次重新测试。
- 原清单重复列出的 fork/exec/wait、信号、内存等能力已按下面的能力表和审计任务归并；不再维护估算行数、过时源码行号及手绘模块依赖图。

## 当前架构与构建边界

MOSS 当前是 C++26 freestanding 内核，三架构已有实际启动、中断、调度及用户态执行路径。内核承担 POSIX 进程、普通 ELF、VFS 和启动驱动；独立的用户态 supervisor、文件/命名空间服务、Code Authority Service、受限 Loader Service 和 Process Compatibility Service 已经通过 capability 控制 IPC 协作。文件服务已从只读启动归档供应启动文件，并承载 `/scratch` 易失文件。Loader 可从已封存的不具名文件装载带有界启动参数及静态 libc TLS 模板的原生域，再由 supervisor 将恢复 scope 内的域登记为 Process Service 子进程；普通 shell 文件路径和 POSIX `execve` 按 ADR-0036 继续由内核处理。

按 [ADR-0005](docs/adr/0005-generic-kernels-and-independent-runners.md)，同一源码树生成三个 ISA 各自的原生镜像；**同一 ISA 的镜像在满足已支持启动协议和设备契约的机器间复用，不是一个二进制跨三个 ISA 运行**。

| 架构 | 当前启动和硬件发现 | 已有运行证据 | 尚不能声称 |
| --- | --- | --- | --- |
| ARM64 | Linux Image + DTB；PL011/16550；GICv2/v3；PSCI 或 spin-table | Debug/Release 默认四核真实内核测试；GICv3 16 核资源测试；QEMU 合成 DTB；另有 [Pi 3B+ 有限真机/PMU 记录](docs/rpi3b-pmu.md) | 任意 SoC、所有功能真机覆盖、完整信号投递/阻塞语义 |
| RV64 | Linux Image + DTB/SBI；Sv39/Sv48；16550、PLIC、SBI TIME/IPI/HSM | Debug/Release 默认四核真实内核测试；同镜像 `sstc=false` 双核配置 | 完整信号投递/阻塞语义、并发 COW/VM、AIA/IMSIC/APLIC 支持 |
| x64 | PVH + 内存表、最小 ACPI MADT/SPCR/BDA 发现；IDT、xAPIC/I/O APIC、PIT 校准、SYSCALL、AP 启动 | Debug/Release 默认四核真实内核测试；同镜像 `q35`/`pc`；正常镜像 shell；三个构建配置的页权限和用户违规访存隔离验收（3.30） | 完整信号投递/阻塞语义、并发 VM 隔离、UEFI/x2APIC/完整 ACPI |

表中运行证据来自 [通用启动验收记录](docs/generic-boot-acceptance.md)，有配置与范围限制，不自动推广到所有机器。当前最多 16 CPU、8 个固件 RAM 区域，早期物理映射低于 4 GiB；PFA 已联合管理 kernel_end 以上的合格 RAM bank，保留物理洞。kernel_end 以下仍整体保留，尚不能声称精确回收全部启动内存。

### 已完成的构建与运行拆分

- [x] 架构预设共 9 个：`{arm64,riscv64,x64}-{debug,release,relwithdebinfo}`；每个 workflow 为 configure → build → matching CTest preset（`0a7f1d7c`）。3.40 的九 preset **43/43 CTest** 及 16 CPU/Sv39/GICv3 同镜像补验是当时记录；本轮补 console RX 排队、双读者、跨 CPU IRQ/登记回归、限定 SA_RESTART 重试、CPU-bound 信号、基本 STOP/CONT、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 更新交错、进程组 wait 筛选和成员变更唤醒与 waitpid 停止/继续及信号致死状态验收后，九预设通过 **44/44 CTest**，见 3.62～3.74。3.34～3.40 的初始失败、默认超时与受控变异失败仍保留。
- [x] 独立 configure/build 不查找、不启动 QEMU；workflow 的 test 阶段通过独立 runner 使用 QEMU。
- [x] CMake 产出版本化、相对路径的 `moss-artifacts.json`，只描述架构、构建与产物；机器、CPU、RAM、SMP、固件选项由 runner 决定。
- [x] 删除旧 `*-qemu-*` 预设、生成的 QEMU wrapper/config 和内核平台默认地址；以启动信息填充 `platform::hardware`。
- [x] ARM64/RV64 Image 启动重定位及静态头/重定位校验；x64 使用 PVH ELF。
- [x] 独立验证镜像复用生产内核模块与启动路径，使用 `@@MOSS` 串口协议；宿主负责终止、回收 QEMU，不使用 guest 端模拟器退出设备。
- [x] userspace 是真实 CMake 编译目标，进入编译数据库；正常/验证 initramfs 分离。

入口：`CMakeLists.txt`、`cmake/presets/arch/`、`build.py`、`scripts/artifacts.py`、`qemu.py`、`scripts/kernel_validation.py`、`src/userspace/CMakeLists.txt`。

```sh
# 仅编译，不要求安装 QEMU
uv run cmake --preset arm64-debug
uv run cmake --build --preset arm64-debug

# 完整 workflow，包括 CTest；测试阶段需要 QEMU
uv run cmake --workflow --preset arm64-debug

# 单独测试 / 启动已有正常内核
uv run ctest --preset arm64-debug-test
uv run qemu.py --manifest build/arm64-debug/moss-artifacts.json
```

仅需正常内核时，在 configure 加 `-DMOSS_BUILD_TESTS=OFF`，随后使用独立 build；不要将此配置的“无测试”视为验收通过。当前产物：ARM64/RV64 `moss.bin`，x64 `bin/moss.elf`。完整用法和限制见 [generic-boot.md](docs/generic-boot.md)。

## 已接通的功能，不等于可靠性任务已关闭

| 子系统 | 已有实现 | 剩余可靠性任务 |
| --- | --- | --- |
| Boot / AAL / HAL | 三架构启动、CPU 身份、per-CPU 栈与上下文、异常/IRQ、用户返回、UART；DTB 或 PVH/ACPI 资源发现、SMP/IPI、硬件定时器 | 007、023、029；001 的当前页权限隔离已关闭，真机和未知设备仍需适配/验收 |
| 物理内存与堆 | Buddy PFA、页引用、order 分配/释放、统计；链接预留 8 MiB NOLOAD 堆，256 KiB 起始 arena，扩容限制在预留内；SlabCache/SlabAllocator 代码 | 005 及 008～010/028 的页引用生命周期；004/013 已按限定验收关闭，不能据此声称 COW 或 Slab 并发可靠 |
| Virtual memory | Page tables, user roots, demand paging, COW, private and shared anonymous mmap, sparse range updates, private snapshots, shared ramfs growth and shrink, brk and guarded stacks | 002, 008–010. Check concurrent teardown, fork rollback and resize contention |
| Processes and scheduling | CFS and RT scheduling, affinity, process groups and sessions, fork, static exec, group waits, exit, [child adoption and reaping](docs/adr/0065-transfer-ordinary-children-on-exit.md) | 014, 017–020, 022–023. Verify remaining register state, migration, preemption and lifetime interleavings. Complete foreground job control. |
| Signals and syscalls | Native trap frames, checked user copies, signal handlers and alternate stacks, STOP/CONT, `sigpending`, `sigsuspend`, `pause`, clocks, interruptible sleep and selected `SA_RESTART` paths | 002, 007, 019–020, 031. Verify shared VM lifetimes, timer teardown, concurrent delivery and the remaining ABI contracts. |
| ELF / userspace / initramfs | ELF64 checked LoadPlan、逐段 PT_LOAD/VMA 后备、按 ISA 的 trampoline 和 syscall wrapper；静态 mlibc、BusyBox ash、独立 validation 映像、CPIO newc 与 VFS exec | 014；015/016 的事务与受支持静态 ELF 子集已关闭；动态加载、共享 LOAD 页和完整进程继承不是已支持能力 |
| VFS and terminal | ramfs, devfs, shared file descriptions, mounts, truncation, [file timestamps and wall-clock time](docs/adr/0075-keep-wall-clock-time-and-file-timestamps.md), [symbolic and hard links](docs/adr/0076-link-ramfs-names.md), [resource limits and CPU usage](docs/adr/0078-report-resource-limits-and-cpu-usage.md), pipe and console readiness, `poll`, `ppoll`, `select`, `pselect`, echo, input modes, `tcflush(TCIFLUSH)`, `tcdrain` and deferred `tcsetattr` | 018, 022, 024–026. Verify long concurrent I/O and rollback under resource pressure. Complete terminal ownership, output discard and durable storage. |
| 核心与同步 | C++ 模块、freestanding types/std/concepts、Result、unique_ptr/shared_ptr、klog；ticket/IRQ spinlock、RAII guard、atomics、PerCpuData/计数/队列、MPSC、拥有型锁容器、WaitQueue | 尤其 006、017、018；容器节点/查找引用安全不等于使用者的复合生命周期或调度协议安全 |
| Native IPC and services | Capabilities, synchronous calls, transferable Replies, priority and deadline inheritance, Memory Objects, sealed Loader snapshots and supervision. Queued and received Reply teardown tests check channel reuse. | 006. Exercise late donors, unbound calls and concurrent cleanup. Reconcile ordinary and managed authority under [ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md). |
| Boot and device ownership | Interrupts, timers and serial console use the HAL. The validation image exercises the legacy driver manager. Unsupported NUMA, huge-page, reclaim and compaction operations return explicit errors. | 006, 031–032. Complete discovery, isolated device ownership and DMA confinement |

主要实现分别位于 `src/boot/`、`src/aal/`、`src/hal/`、`src/drivers/`、`src/mm/`、`src/containers/`、`src/process/`、`src/kernel/`、`src/vfs/`、`src/userspace/` 和 `third_party/mlibc/`。下面以稳定审计编号追踪未完成工作，详细源码符号见 [审计状态表](moss-todo.md#4-问题总表与当前状态)。

## ADR 迁移

ADR-0008～0033 中的实现记录不是完成声明；其强制服务迁移边界现按 ADR-0036 调整。下面仅勾选行内明确限定的历史切片；旧 MOSS-001～032 审计项仍按原验收标准追踪。

- [x] ADR-0009/0010/0011 的第一条可运行路径：进程局部 capability、同步控制调用和单页共享内存已供独立服务使用；不代表通用权限撤销或完整数据面已完成。
- [x] ADR-0014/0018 的第一条服务路径：`moss-init` 监护文件与命名空间服务，后者解析单层绝对路径（默认已有 `/scratch`，也可创建其他具名文件），服务死亡后的重连由用户态显式处理；内核 VFS 仍处理普通文件。
- [x] §3.76 verified that production no longer linked the legacy PID/global-service IPC stack. Commit `efcb72dc` subsequently removed its validation-only implementation and tests. The native capability path remains in use.
- [x] 生产启动不再创建 `DeviceManager` 或通过 `BootDriver` 重新包装已启用的中断控制器、计时器和控制台；旧匹配/回调框架仅链接验证镜像。九预设 53/53 CTest、关闭测试的独立构建及符号检查通过；内核仍保留上述启动机制，资源 capability 和隔离驱动服务仍未实现（ADR-0015，见 3.77）。
- [x] 同步 IPC 的等待依赖参与内核 RT/CFS 有效优先级计算；嵌套调用、多调用者、基础 nice 变更、服务线程死亡和恢复有内核回归，另有实际三进程嵌套 IPC 往返（ADR-0012/0023，见 3.78）。
- [x] 服务线程发起嵌套同步 IPC 时，以本次显式 deadline 和当前活跃调用者的最早绝对 deadline 为界；无显式截止时间的下游调用也随上游超时，迟到 Reply 被拒绝。3.100 阶段只保证调用开始时的快照；后续内核在途收紧机制见 3.107（ADR-0012/0023 的限定传播切片）。
- [x] 已认领 IPC 请求收到信号后取消调用，过期 reply 返回 `EPIPE`；服务持有 reply 退出时等待者得到 `EPIPE`，原通道由替代服务继续使用（ADR-0012，见 3.79）。
- [x] 已认领 IPC 请求到期后，调用方与迟到 reply 均返回 `ETIMEDOUT`；服务只在调用方报告超时后回复（ADR-0012，见 3.80）。
- [x] 已认领同步调用在 reply 先提交时保持回复结果，在信号与 reply 并发时调用方和服务端只观察到一致的胜者（ADR-0012，见 3.81）。
- [x] 初始启动域可铸造可转交的执行域工厂 capability；持有 `DOMAIN_SPAWN` 权限的用户态装载者可提交页面、初始栈和显式继承句柄来启动无 POSIX 父关系的原生域。三架构九预设 53/53 CTest 与实际新域执行通过（ADR-0024/0025，见 3.82）。
- [x] 原生域的可执行页面只能取自不可变代码版本；代码版本可读取供策略服务审核，必须另持 `CODE_APPROVE` 才能派生 `CODE_EXEC` 句柄。域工厂、普通内存写权限及未批准版本均不能直接授予执行权。九预设 53/53 CTest 与新域执行通过（ADR-0026 的机制切片，见 3.83）。
- [x] 一个不可变代码版本可覆盖至多 4096 页，批准一次后按页索引构造可执行页；65 页范围的快照、读取及新域执行已验证，旧单页接口保留（ADR-0025/0026 的装载前提，见 3.84）。
- [x] 审批服务可用要求 `MAP_READ` 的内核接口取得代码版本完整页数，避免依赖请求者报告的长度；单页、65 页及仅执行句柄权限边界已验证（ADR-0026，见 3.85）。
- [x] 原生新域的代码批准具有独立实例和作用域；撤销旧实例阻止复制、IPC 转交及重批后的旧句柄新建可执行域，已准入域仍能正常退出，批准/撤销/目标识别权限可独立削减（ADR-0028/0030/0032 的限定机制，见 3.87）。
- [x] 已发行批准在发行子进程退出后仍可准入原生域；父进程保留的独立撤销权继续有效，未受委托的替代进程不能取得旧权能，显式重新委托可发行新实例（ADR-0031/0032 的限定生命周期验收，见 3.88）。
- [x] 独立 Code Authority Service 以仅有批准权的用户域运行；supervisor 保留同作用域的独立撤销权和私有请求端，通过真实 IPC 提交自身文本页版本并在服务死亡后撤销存续探针、重新委托新服务。产品策略、完整普通装载和启动认证仍待实现（ADR-0026/0031/0032 的限定生产服务切片，见 3.89；后续 Loader 委托见 3.90）。
- [x] 独立 Loader Service 从 capability 寻址的易失文件读取有界静态 ELF，请求代码批准后经执行域工厂启动普通原生域；有效镜像退出码、畸形镜像拒绝及服务死亡后重启已在生产启动路径验证。启动归档已作为只读 Memory Object 交给 File Service，私有 Loader 镜像从该服务复制；内核 VFS 仍处理 POSIX `execve`。静态 libc TLS 模板另见 3.96；动态链接、产品代码策略与完整迁移继续开放（ADR-0025 的限定切片，见 3.90）。
- [x] Loader 新建的原生域可由私有 supervisor 以 `OBSERVE|INSPECT|SIGNAL` 削减权限登记为 Process Compatibility Service 的受管子进程；带 badge 的会话完成父子身份、退出状态及等待检查，并在每个服务 incarnation 重新验证。普通 POSIX 进程身份和 `execve` 仍未迁出内核（ADR-0024/0025 的限定交接，见 3.93）。
- [x] Loader 的私有 `RUN` 协议接收单次 IPC 内的有界 `argv/envp`，在用户态构造与现有 `execve` 一致的启动向量、对齐栈和三个入口参数寄存器；畸形参数在读镜像及请求代码批准前拒绝，生产探针检查实参、环境和 `AT_NULL`。后续静态 TLS 模板路径见 3.96；大参数、动态链接与普通 POSIX `execve` 迁移仍开放（ADR-0025 的启动状态切片，见 3.95）。
- [x] Loader 从能力寻址的易失文件装载超过旧 64 KiB 限制的静态 mlibc ELF；`PT_TLS` 文件模板须由匹配的 `PT_LOAD` 承载，静态运行时可读取初始化与零初始化线程变量。supervisor 每次启动 Loader 都等待探针退出码 41；三架构九预设 53/53 CTest、11 份生产启动报告各 113 步为 3.96 阶段记录。文件服务总容量限 16 MiB，普通 `execve` 尚未迁移（ADR-0025 的静态 libc 切片，见 3.96）。
- [x] supervisor 将私有不具名镜像写入 File Service 后，在交给 Loader 前执行不可逆 `SEAL`；同一对象后续通过任何发送端的 `WRITE`、`APPEND`、`RESIZE` 均被拒绝，启动时以真实 IPC 尝试破坏镜像并检查拒绝。公开具名文件保持可写；持久文件、pager 与普通 POSIX `execve` 的内容身份仍待迁移（ADR-0025/0026 的有界镜像身份切片，见 3.97）。
- [x] Loader 对每个 `RUN` 附带的不具名 File Object 在首次读取前自行执行 `SEAL`，精确校验回执；无法封存则不读取、不申请代码批准、不创建域。每次服务启动时用公开 `/scratch` 的具名句柄验证 `NO_IMAGE` 拒绝，避免未来新调用方绕过 supervisor 的封存步骤；普通 POSIX `execve`、持久文件及恶意文件服务仍待迁移（ADR-0025/0026 的 Loader 入站门禁切片，见 3.99）。
- [x] File Service 根发送端可按名称把具名文件复制为不具名、已封存快照；普通具名 `SEND` 句柄不能申请快照。supervisor 每个文件服务存活期只保留一份，原文件头被写坏期间 Loader 仍从快照启动；合并后九预设 53/53 CTest、九份生产启动报告各 165 步。对象回收、完整资源计费、持久文件及普通 POSIX `execve` 仍开放（ADR-0025/0026 的限定内容身份切片，见 3.101）。
- [x] File Service 内容配额拒绝写入、追加和扩容时返回独立 `NO_SPACE`，Process Service 保留此状态，受管 mlibc 的状态映射对应 `ENOSPC`；生产描述符探针验证失败后的长度、原字节和共享 offset。受管 mlibc 描述符尚未改用服务路径，对象数配额及不确定写入仍开放（ADR-0018 的限定错误语义切片，见 3.102）。
- [x] 实际 Process Service 的 `FD_WAIT` 转交一次性 Reply 到 Console Service 后，生产故障注入确认调用在 Process Service 死亡及旧 shell scope 排空后仍等待，Console Service 退出才以 `EPIPE` 结束；九预设 53/53 CTest、九份生产启动报告各 167 步。孤儿退出记录与服务死亡的并发交错仍待验收（ADR-0011/0012/0024 的限定恢复切片，见 3.103）。
- [x] 三架构真实用户态 IPC 在同核八个中优先级 CPU 负载下，由高优先级调用低优先级服务，服务完成计算后在调用截止前回复；九预设通过，关闭捐赠的 x64 反向对照超时（ADR-0012/0023 的限定时延验收，见 3.86）。
- [x] 一次性 Reply capability 可在同步 IPC 的请求或响应中跨进程移动；原句柄失效、持有者丢弃唤醒调用方、接收端退出后已交付调用继续有效，优先级捐赠在唤醒新持有者前重绑。九预设和反向对照见 3.91（ADR-0011/0012/0023 的限定交接机制）。
- [x] 附带 Reply 的请求入队或回复提交失败时恢复原句柄；成功提交仍保持一次性移动。能力表回滚及已关闭端点上的真实 IPC 失败后重试见 3.92（ADR-0011 的权能提交边界）。
- [ ] 完成在途调用动态 deadline 的真实迟到 donor 入口与端到端验收；CPU 预算和已知 IPC 调用边的深度、成环准入已有各自的限定验收（ADR-0012/0023）。
  - [x] CPU 预算的计时基础：三架构调度器统一使用校准后的纳秒时钟，RT/CFS 在线程运行 tick 与离开 CPU 时累计调度占用时间；CFS 公平性计数仍独立。合成时间回归及真实 QEMU 范围见 3.104；后续内部周期机制见 3.105。
  - [x] CPU 预算的内核内部线程周期机制：显式配置运行量与周期后，按实际执行线程扣费；超额线程离开运行队列，到期按未偿超额补充，普通阻塞仍等待自身事件。入队、离开 CPU、派发和跨 CPU 亲和性路径均有门禁；三架构调度和信号回归见 3.105。这是随调度 tick 检查的软限制，尚无生产配置入口。
  - [x] 定义对外预算契约并实现有界 Scheduling Profile Capability、准入和可观察指标；线程范围、同步 IPC 的费用归属、时钟不可用时的拒绝规则及策略服务失效行为见 3.106。动态 deadline 的完整验收仍开放。
  - [x] 在途 deadline 的内核收紧机制：后续绑定的更早 donor 沿当前等待链单调收紧绝对期限，预留定时器容量并原地提前到期，Reply 按最新可见期限判定；合成等待链与定时器集成回归见 3.107。现有用户态 Reply 不能复制且服务线程阻塞后不能再接收，尚无真实在途新增 donor 的入口与端到端验收，故上级动态 deadline 项继续开放。
  - [x] 已知 IPC 调用边的深度与死锁准入：绑定和重绑在 IPC 依赖锁下拒绝成环及超过 16 条边的路径，分别返回 `EDEADLK`、`ELOOP`；多 donor 分支、16/17 边界、拒绝清理和有限期限互等恢复经三架构 Debug QEMU 验收，见 3.108。尚未绑定接收线程的无限期调用仍需外部取消，不能据此声称所有用户态死锁已解决。
- [ ] 按 ADR-0036 收敛普通 POSIX 与原生域/Process/Loader 服务的重叠边界，保留单一 POSIX 文件描述和 VM 真值；现有 ABI、消费者及恢复契约须逐项验收，普通 PID/信号/ELF exec 留在内核。
- [ ] 为新增隔离设备或服务明确资源授权、所有权、失败恢复与 DMA 限制，并测量端到端成本；普通 VFS/page cache、首批存储和网络数据路径按 ADR-0036 留在内核，不再以全部迁移为前置任务。
- [ ] 将代码批准及撤销准入扩展到普通 exec、fork、权限升级和 pager；把现有 supervisor 私有 Code Authority Service 扩展为具备产品审核策略和授权输入的装载链，建立启动认证并验证并发撤销及真实平台交接。现有原生域机制和受限服务不等于这些目标已实现（ADR-0026～0033）。

## P0：隔离与基础所有权

优先级沿用审计，不沿用旧清单按“新增功能”划分的 P0/P1。

- [x] **MOSS-001（3.30 已关闭）**：x86 内核映射去掉 USER；收紧三架构最终内核 W^X，验证 supervisor/RO/NX 权限及受控用户异常隔离。
  - [x] 内核叶子/专用上级表默认 supervisor-only；用户页表显式启用 U/S，内核 map_page 拒绝 USER 属性（工作区，moss-todo.md 第 3.11 节）。
  - [x] 生产内核表与活动用户页表结构检查；三架构 Debug/Release CTest 15/15，RV64 额外 Sv39 用户路径通过（3.11）。
  - [x] 三架构最终 text RX、rodata RO/NX、其余 RAM/device RW/NX；全部直映 NX，text/rodata 别名只读。共享内核子树按 VA 归属借用，生产创建/clone/回收与六配置 CTest 通过（工作区，3.12）。
  - [x] 五类内核对象（text/rodata/data/活动页表/MMIO）的 identity/direct-map 用户读写共 20 次均只终止违规子进程；父进程用户页、内核哨兵与根表保持，三架构九配置及同镜像 Sv39/GICv3 补验通过。合法用户地址替换攻击目标的反向对照准确变红（3.30）。
- [ ] **MOSS-002**：统一用户地址域，限制 VMA/mmap，移除 syscall 0 原始 UART 指针旁路；实现可恢复、跨页/跨 VMA 的 uaccess。
  - Stack guards survive later mappings. Synchronous VFS calls retain one image across copies. Partial writes preserve existing bytes after a fault. Whole pages beyond EOF stop kernel copies and raise `SIGBUS` on permitted direct access, including after live shrink. Overlapping ramfs transfers preserve the readable prefix and leave non-overlapping copies on the direct path (§3.164). Shared address-space teardown and board acceptance remain open. (§3.119, §3.127, §3.129, §3.134, §3.161)
  - [x] 用户域、VMA 准入与保留 sigreturn 页检查；mmap/munmap 拒绝完整范围溢出和不支持的 flags，复制策略覆盖相邻 VMA（工作区，3.13）。
  - [x] 删除分发前原始 puts，复用有界字符串路径；超长字符串报错而非静默截断，真实 syscall 检查已加入 users（3.13）。
  - [x] 三架构共享复制及异常 fixup；真实 PFA 耗尽时输出复制返回 EFAULT，进程存活且释放压力后同址重试成功（3.20）。
  - [x] VFS 使用有界输入/输出视图、信号帧复用共享复制；输入/输出缺页 OOM、跨页部分 I/O、失败后的 offset/管道数据保留及未复制输入尾部清零通过九配置（3.21）。
  - [x] 真实 fork/PFA 耗尽下的 COW 输出 EFAULT、跨页部分复制、直接用户写隔离及恢复后恰好一页分裂；PTE/内容/引用与 reap 后完整资源基线保持，九配置 CTest 43/43、Sv39 Debug/Release 同镜像补验通过（工作区，3.31）。
  - [x] 地址空间返回持有快照，发布/取得引用使用短 IRQ 锁、锁外析构；替换、exit 摘除和 Process 销毁不提前释放读者的页表/数据/ASID。双 CPU 持有读者红绿回归、九配置及 Sv39/GICv3 补验通过（3.32）。
  - [x] 每地址空间的软件 VM 事务；缺页桥接全程持有同一 VMA/root/backing 上下文，fork/mmap/munmap/brk 使用同一锁。双 CPU COW/demand 重复故障与资源回收有红绿回归，九配置及同镜像 Sv39/GICv3 通过（3.33）。
  - [x] 公共 uaccess 绑定所持地址空间版本，逐页短 VM 租约覆盖解析和物理别名复制；版本替换、复制与 unmap/fork 竞争、用户 PTE A/D 及独立 raw fixup 已有回归，九配置最终 43/43 CTest 及同镜像 Sv39/GICv3 通过；原始失败和验证边界见 3.34。
  - [x] ARM64 按地址失效改为全 ASID/全层级广播，MM 复用 AAL；真实活动 root 的本核/远程重映射、去广播红例与架构指令门禁通过。QEMU 未暴露旧 ASID 错误，不能把它的通过外推为真机验收（3.35）。
  - [x] x64/RV64 同步远程 TLB 请求—确认、IRQ 关闭时的协作处理与原生 IPI 入口；三架构本核/远端、VM 锁竞争、纯 IPI 和表页剪枝五场景通过，锁/IRQ 变异与 RV64 控制台互等的红绿证据见 3.36。
  - [x] 两个 CPU 分别先获 TLB 发布锁的确定性交错；双地址空间/不同 VA 的真实重映射、旧/新翻译与资源恢复、去除发布锁协作处理的负向对照已补（3.37）。ARM64 使用原生广播并发验收。
  - [x] 活动硬件 root 独立持有页表/数据/ASID，切换后才退休；原生缺页绑定实际安装版本。双 CPU 替换/销毁、用户/内核 root 退休红绿回归、九配置及 16 CPU/Sv39/GICv3 同镜像补验通过（3.38）。
  - [x] 真实启动中首个辅助 CPU 注册与 TLB 请求的两个确定性顺序；硬件旧/新翻译、目标 mask 和资源基线、漏注册刷新/漏目标的双架构负向对照通过。九配置 43/43 CTest 及同镜像 16 CPU/Sv39/GICv3 补验通过，不外推为热插拔或全部交错验收（3.39）。
  - [x] 单次 `execve` 的 pathname、argv/envp 指针及字符串固定从同一持有的地址空间版本读取；路径读取后强制发布另一版本的真实用户态回归先红后绿，九配置 `users.exec` 与 CTest 43/43 通过（3.42）。
  - [x] 双 CPU 缺页与同址 `unmap` 的确定性交错：缺页持 VM 事务时对端等待，提交后摘除 PTE/VMA 并回收页；去掉验证侧 `unmap` 锁只有新增用例变红，九配置 `mm.concurrent` 与 CTest 43/43 通过（3.43）。
  - [x] 未支持多线程 `exec` 前先拒绝不安全组合：已有第二线程时 `execve` 返回 EAGAIN，准备期间注册线程失败；两条真实 `execve` 回归各有旧实现红例，九配置 `users.exec` 及 CTest 43/43 通过（3.44）。
  - [x] 双 CPU 缺页与 fork 页表克隆的确定性交错：克隆等待缺页提交，父子 COW/ref 与资源基线一致；验证侧去锁只让新增项变红，九配置 `mm.concurrent` 各 4/4、CTest 43/43 通过（3.45）。
  - [x] 双 CPU fork 页表/VMA 克隆与同址 `unmap` 的确定性交错：克隆后摘除父映射，子 COW/ref 与资源基线一致；验证侧去锁只让新增项变红，九配置 `mm.concurrent` 各 5/5、CTest 43/43 通过（3.46）。
  - [ ] 完整共享 exec 的线程/root 协调、异步访问的长期页 pin 及更多并发 unmap/fork/fault 交错；不把同步页租约、root 拥有权或所测 TLB 场景当作完整硬件访问隔离。
- [x] **MOSS-003（3.40 已关闭）**：将用户信号帧/altstack 当不可信输入，安全复制并净化 PC/SP/特权状态。
  - [x] 信号帧 V2、原生 GP、PC/SP 用户域和按 ISA 的状态白名单、x86 MXCSR 检查；基本信号返回在三架构九配置通过（`3461c749`，3.19）。
  - [x] 信号帧写出/读回移除普通用户指针循环；合法未驻留备用栈 OOM 只终止目标子进程，伪造 sigreturn SP 在 OOM 时返回 EFAULT，九配置通过（3.21）。
  - [x] 注册栈容量越界先红后绿；恶意特权字段、无效 PC/SP/magic/帧地址、只读/未映射/回绕及内核栈地址、注册后撤销/只读替换、合法嵌套 GP/标志/mask 往返和内核哨兵验收通过，九配置 43/43 CTest（3.40）。不外推为完整信号语义、共享 exec 协调或真机验收。
- [x] **MOSS-004（`e7fe8c91`）**：当前堆、活动页表树/early pool/链接表区、PFA 元数据布局与耗尽校验和，以及坏布局启动拒绝已验证；不外推到并发进程页表生命周期。
  - [x] heap 耗尽返回失败，缓冲区模式/PFA 页哨兵及页计数不变，释放后可重新分配合并大块。
  - [x] 4/64/256 KiB 边界写入及堆/PFA 耗尽时检查页表与元数据；三架构 Debug/Release 拒绝重叠堆布局（[证据](moss-todo.md#37-堆页表与-pfa-元数据所有权2026-09-06工作区)）。
- [ ] **MOSS-005（部分验收）**：保留洞、区间重叠/非对齐、容量/溢出、多 bank 耗尽及当前布局已验证；x64 PVH 非 RAM 描述符已纳入保留集合，initrd 与保留区别名会被拒绝。仍保守保留 kernel_end 以下，需补完整启动保留集合、回收和其他 PVH 异常内存表。
  - All six ARM64 and RV64 presets preserved an 8,193-byte DTB reservation both at zero free pages and after release (§3.160, §3.164).
  - [x] x64 PVH 非 RAM 区间与主 RAM 重叠时，启动保留优先于可分配 RAM；旧逻辑错误完成启动，修复后三构建配置八场景及 CTest 43/43 通过（3.47）。
  - [x] x64 PVH 非 RAM 条目长度溢出时启动早期拒绝；旧逻辑错误完成启动，三构建配置九场景及 CTest 16/16 通过（3.48）。
  - [x] x64 PVH initrd 同时落在 RAM 与非 RAM 描述符内时拒绝启动；旧逻辑错误完成启动，三构建配置十场景及 CTest 16/16 通过（3.49）。
  - [x] x64 PVH 重叠 RAM 描述符在内存初始化阶段拒绝；移除 PFA 重叠检查会在后续触发 GP，三构建配置十一场景及各自 PVH CTest 通过（3.50）。
  - [x] x64 PVH 内存表计数超 128、描述符保留位非零及 RAM 起点达到 4 GiB 时启动早期拒绝；三构建配置十四场景及各自 PVH CTest 通过（3.51）。
  - [x] x64 rejected the final PVH memory-map entry crossing 4 GiB in all three build types. (§3.148)
  - [x] All three x64 presets rejected a zero entry count, a null table with a valid count and RAM crossing 4 GiB by one byte. All 19 PVH scenarios per preset matched their boot markers and artifact hashes (§3.164).
  - [ ] 完整显式保留集合、kernel_end 以下可用页回收及其他 PVH 异常表。
  - [x] 三架构 PFA 耗尽不返回保留页；逐页模式、initrd 校验和及释放后页数恢复通过。
  - [x] ARM64/RV64 Debug/Release 固件输入共 18 项检查；有效区间末端 UINT64_MAX 在裁剪前取整导致回绕的问题已修复，异常输入在启动阶段拒绝（[证据](moss-todo.md#35-pfa-分配归属与固件边界2026-09-06工作区)）。
  - [x] PFA 联合管理 kernel_end 以上多 bank、排序/合并相邻段、独立排除元数据；RV64 实际 DTB 验证两段/乱序八段、元数据放入后续 bank、非对齐相邻段及 RAM 表溢出（[证据](moss-todo.md#36-多-ram-bank-分配2026-09-06工作区)）。
- [ ] **MOSS-006** — Locked containers replaced the old RCU wrappers. IRQ unregister drains callbacks and partial IPI registration rolls back. Commit `efcb72dc` removed the legacy IPC module. QEMU verified channel reuse after a backend exited or dropped a received Reply (§3.149, §3.154). Closing the last receiver failed only the queued caller, not the delivered Reply (§3.164). ARM64 GICv3, x64 `pc` and RV64 Sv39 without Sstc passed callback retirement in QEMU (§3.167). Verify hardware callbacks, isolated driver teardown and wider IPC interleavings. (§3.52–54, §3.76–77, §3.118, §3.149)
  - [x] QEMU verified IRQ callback retirement on ARM64 GICv3, x64 `pc` and RV64 Sv39 without Sstc on all three build types. The console IRQ probes on ARM64 and x64 received both inputs (§3.167).
  - [ ] Repeat controller retirement and physical UART checks on hardware.
  - [x] 删除 RcuPtr 隐式析构；A/B/C 插入误删可达值已复现并修复（`c895c876`，moss-todo.md 第 3.8 节）。
  - [x] LockedList/LockedHashMap 查找复制值/拥有者，串行化摘除与发布；析构及快照回调在锁外执行（工作区，3.9）。
  - [x] 持有读者、1,024 次清空/复用、回调/析构重入与真实双 CPU 同 key 创建/删除交错用例（工作区，3.9）。
  - [x] 启动时沿用 boot-owned irqchip 和 timer、验证计时器就绪并按发现的 UART 初始化 console；HAL 承担实际硬件操作。3.41 的 `BootDriver` 静态注册是历史状态，现已退出生产路径（3.77）。
  - [x] IRQ 描述符注销停止新回调并等待已有回调退出；双 CPU 去同步红例、九配置目标用例、完整 CTest 43/43 及宿主回归 151/151 通过（3.52）。
  - [x] 硬件 IPI 部分 SGI 注册/启用失败回滚；故障注入覆盖原有注册、两个启用失败和失败后重试（3.53）。
  - [x] IPC 服务注销与连接发布竞态已修复；旧实现会发布孤儿通道，三架构真实内核服务/连接/回收用例通过（3.54）。
- [ ] **MOSS-007（部分实现）**：原生 TrapFrame 与用户返回已统一，完整扩展状态及全异常交错仍待验收。
  - The handler fork probe checks x64 XMM0–XMM15, all eight 80-bit x87 values, control, status, tags and MXCSR (§3.164), ARM64 vector and FP state, and RV64 thread-pointer state. KVM passed x64 SIMD exception isolation. TCG failed the same assertion. Complete exception and preemption interleavings. (§3.130–131, §3.141–142, §3.144, §3.149, §3.151)
  - [x] 三 ISA 原生帧单指针入口、全部字段/大小偏移断言、六参数/GP/条件码往返与 native sigreturn；默认 users.frame 三项九配置通过（`3461c749`，3.19）。
  - [x] 首次上下文/入口栈发布提前关 IRQ，恢复调用者原有 IRQ 状态；已捕获 RV64 `sd tp, 256(sp)` 覆盖初始 PC 的真实交错。修复前 1/4 CPU 注入均失败，修复后各 10 次通过，Sv39 另 3 次同镜像通过，均包含完整 users.vm（3.18）。
  - [ ] 完整异常入口与抢占交错验收；最初自然 `pc=0` 报告 `1789054088760333000` 未抓寄存器现场，不能以本次确认的一个原因宣称所有历史/后续启动故障已解决。
- [ ] **MOSS-008**：仅可写私有页允许 COW；RO/text/NX/NONE 不能因 fork 或 fault 被放宽权限。
  - Denied stale-COW writes preserve bytes, permissions and frame references. Concurrent COW OOM and a one-page retry passed on all three Debug builds. Sparse permission changes preserve inaccessible resident pages. Two CPUs retained the active root through OOM, retry, remote removal, reuse of the same frame and read-only remapping (§3.164). Denied first instruction fetch preserved the absent RW mapping and its counts (§3.159). Verify broader VM teardown and hardware. (§3.118, §3.127, §3.154)
  - [x] ARM64 新可执行页在 RX PTE 发布前清 D-cache 到 PoU 并广播 I-cache 失效，demand 与 native domain 共用发布契约。同物理 frame 重填/跨核执行在 Pi 旧实现红、新实现绿；Pi users.vm 10/10、生产 Loader 换代 50/50，见 [3.115 验收](docs/rpi3b-instruction-cache-validation.md)。不关闭其余权限与生命周期工作。
  - [x] clone 保留真实只读页，fault 检查可写 VMA；真实页表三代引用/释放及用户态多代 COW、最后引用写入、fork 后 text/rodata 写入拒绝，三架构九配置默认回归通过（3.16）。
  - [x] 双引用 COW 页分配失败不放宽权限或损坏内容/引用；共享页错误放开写权限的变异准确变红，恢复后单页分裂、用户异常和回收验收通过（3.31）。
  - [x] 修复 `mm.concurrent/fault_unmap` 的提交页身份采样竞态；旧版可复现、修复版 200 次通过且去锁红例仍失败（3.55）。
  - [ ] 同时写故障、fork/unmap 交错的 VMA/PTE/ref/TLB 事务锁及并发 OOM 回滚；fork 前只读写入和遗留 COW/VMA 权限冲突的独立异常验收。

## P1：VM、进程、并发、VFS 与验收

- [ ] **MOSS-009**：修正 RV64 demand/COW 分类及 PPN 编码；已驻留页不得被缺页路径重新填充。
  - RV64 tests cover multiple PPNs, zero-allocation denials and sparse traversal on Sv39 and Sv48. Sv39 and Sv48 passed immediate frame reuse after remote unmap (§3.164). Verify additional retirement paths and firmware. (§3.118, §3.127)
  - [x] fault 区分读/写/执行，demand 拒绝驻留页与无权限访问，COW 使用 HAL PTE 编码；匿名页内容隔离、PROT_NONE/NX 拒绝在三架构及 RV64 Sv39/Sv48 上通过（3.16）。
  - [x] 受控 COW OOM 保持旧物理页与双引用，恢复后的编码/属性与单页分裂、父子退出后的页回收通过真实压力验收（3.31）。
  - [x] After a failed COW allocation and one-page retry, two CPUs retained the active root while the private frame was unmapped, immediately reused and remapped read-only. The old address was inaccessible between removal and reuse of the mapping (§3.164).
  - [ ] Verify additional concurrent replacement failures and wider firmware coverage.
- [ ] **MOSS-010**：页表 clone/map 显式失败、完整回滚；不得发布部分成功的 fork。
  - The `users` suite checks FD, process and metadata allocation failures. `syscall_contracts/fork_page_failure_matrix` checks kernel-stack exhaustion and retry. Sparse operations restore frame counts. Clone failure preserves nonzero shared subviews. Clone rollback with a waiting unmap passed on inactive and active roots. Mutable exec rollback now covers the final page-table allocation on four-level targets and Sv39 (§3.158). Active-root rollback now covers page tables, kernel stack, COW and lazy-page handle copyout (§3.164). Audit remaining publication points and verify on hardware. (§3.118, §3.127, §3.130–131, §3.136–137)
  - [x] map 拒绝已有叶子与中间 block；完整缺失路径准备失败不改原树/数据页引用，逐级真实 PFA 耗尽与恢复后成功通过（3.17）。
  - [x] clone 校验与表页分配先于 PTE/引用修改，显式返回错误且 fork 检查结果；跨表级/分支的逐点 PFA 耗尽、父页权限/数据/引用保持、目标拒绝及恰好足够预算成功，三架构九配置与 Sv39 专项通过（3.17）。
  - [x] AddressSpace 对象和共享引用控制块的堆分配失败均显式返回 OOM，归还页表、ASID 和堆对象；真实控制块耗尽、泄漏变异反例、九配置及 Sv39 补验通过（3.32）。
  - [x] A clone with one free page rolls back while a second CPU waits to unmap. Retrying on the same inactive roots succeeds on all nine QEMU presets. (§3.136)
  - [x] The waiting CPU kept the parent root active through clone failure and retry, then lost read access after unmapping. All nine QEMU presets passed. (§3.137)
  - [x] Repeated the table and kernel-stack failure matrix with the parent root active, including COW and lazy-page handle copyout failures (§3.164).
  - [ ] Check other publication interleavings and repeat on hardware.
- [x] **MOSS-011（3.23 已关闭）**：活跃 ASID 使用加锁租约表，地址空间销毁前不复用，ARM64 复用前广播失效；255 个用户标签耗尽显式失败。
  - [x] `mm.transactions/asid_leases` 验证全部活跃标签唯一、耗尽、隔项释放后只复用已归还标签并恢复页计数；当前三架构 Debug/Release 均通过。
  - [x] `users.signals/pid_lifecycle` 顺序创建 300 个子进程，在同一用户 VA 写入逐次唯一模式，交替迁移 CPU0/CPU1 并重复调度；父地址空间始终保持原值，当前六配置均通过。
- [x] **MOSS-012（3.24 已关闭）**：brk/mmap/munmap 的成功操作同步维护 VMA/PTE/引用/TLB；PROT_NONE、缩堆、重新增长与增长冲突均有真实用户态回归。
  - [x] HEAP 从固定 `HEAP_START` 的空 VMA 开始；跨整页缩小先清 PTE、失效 TLB、递减引用并回收空页表，再发布新端点。页内缩小明确保留所在页。
  - [x] `users.vm/brk_lifecycle` 的修复前 ARM64 Debug 红例与当前六配置绿例均保留；`mm.permissions`、`mm.transactions` 及 libc/exec/BusyBox 消费者路径同步通过。
  - [x] 部分 munmap 仍被明确拒绝，只支持整段匹配；这是后续兼容能力，不把未执行的拆分伪报成功。共享地址空间并发 fault/resize 锁仍归 008～010。
- [x] **MOSS-013（`e7fe8c91`）**：heap 对齐/极值/错误释放和 PFA 原分配头/order、边界、保留洞分段及耗尽/合并已验证；SMP 页引用生命周期仍归 008～010/028，不能以此声称 COW 安全。
  - [x] PFA 拒绝错误 order、内部/非对齐地址、重复释放及仍有共享引用的整块释放，失败不部分改变元数据、数据或统计。
  - [x] heap 返回地址对齐、溢出拒绝、原块/请求大小追踪与错误释放检查；4,096 次混合分配/释放和计数恢复，六配置真实内核测试通过。
- [ ] **MOSS-014** — Fork preserves GP state, saved IDs, VM cursors, shared offsets and active signal state. Handler-fork tests cover ARM64 q0–q31/FPCR/FPSR, x64 XMM0–XMM15, all eight x87 registers, control, status, tags and MXCSR, and RV64 `tp` and `gp` (§3.158, §3.164). ARM64 fork also preserves TPIDR_EL0 and the upper bits of both vector lanes. The explicit SIMD case passed under KVM and failed under TCG. Verify remaining register combinations and hardware. (§3.124–125, §3.130–131, §3.141–142, §3.144, §3.149, §3.151)
  - [x] ARM64 fork 实时复制 q0～q31、FPCR/FPSR；父子进程不经 exec 的全向量/状态检查在旧内核 QEMU/Pi 红、修复后绿（2026-10-18，catalog v9）。限定为 ARM64 基础 FP/NEON，不关闭全部扩展状态或整项继承验收。
  - [x] fork 从实际用户帧复制 GP，不再猜栈顶偏移；ARM64 x30 和 x86 CF 修复有不立即 exec 的用户汇编回归，九配置通过（`3461c749`，3.19）。
  - [x] x86 legacy FP 实时快照/切换/exec 默认化；yield、fork、真实 CPU1 子进程状态及 x87 异常后父继续的子检查（工作区 3.14）。
  - [x] `users.simd_fault` observed child `SIGFPE` on all three x64 KVM presets. QEMU 11.1.3 TCG failed the assertion twice per preset. (§3.151)
  - [x] x64 TCG and KVM checked all eight x87 values, status, control, abridged tags and XMM lanes across handler fork and return (§3.164).
  - [ ] Complete the remaining extended state and signal-frame coverage.
- [x] **MOSS-015（3.25 已关闭）**：exec 在独立地址空间完成参数、ELF/VMA、栈和返回现场准备后一次提交；失败保留旧进程并回收全部临时所有权。
  - [x] 不存在文件、损坏 ELF、超限/坏指针、页表逐级 PFA OOM，以及参数、可变映像对象/控制块/字节、地址空间、部分 VMA 的六级真实 heap OOM 均返回错误，旧 AS/root hash/name、栈 canary 与 FD offset 保持。
  - [x] 可变 ramfs ELF 使用可失败共享所有权和独立字节快照；libc 回归验证成功 exec 后 backing 可截断/删除，以及普通 FD 保留、CLOEXEC FD 关闭。
  - [x] 当前六个 Debug/Release 预设的 `users.exec`、VM/页表及 libc/BusyBox 消费者共 73 case 全通过；多线程共享地址空间 exec 仍归 002/008～010。
- [x] **MOSS-016（3.26 已关闭）**：ELF checked arithmetic、不可变 LoadPlan、段/入口/权限校验、边界页与明确重叠策略已有构造验收。
  - [x] 自有 userspace 链接产物 RX/R/RW 页分离，覆盖 x86 large-model/small-data/GOT；不关闭外来 ELF 加载器校验（3.14）。
  - [x] loader 一次生成并只读消费固定容量 LoadPlan；拒绝截断/错误 header、文件与地址回绕、`filesz > memsz`、W+X、非法对齐、保留区/页重叠、过多段、解释器/动态段、孤立 file-backed TLS 和非可执行入口。
  - [x] 独立非页对齐 RX/RW fixture 检查页前缀、跨页文件字节、BSS/圆整页尾清零、真实执行/写入，以及 RX 禁写、RW 禁执行；严格拒绝 oracle 防止误接受伪装成成功，六配置 `users.exec` 28/28 通过。
  - [x] 当前契约明确拒绝 PT_INTERP/PT_DYNAMIC 和共享页的 LOAD；纯 NOBITS TLS 可作为 runtime 元数据，file-backed TLS 必须由一个 LOAD 覆盖。关闭本项不表示支持动态加载、内核 TLS 初始化或任意可加载 ELF。
- [ ] **MOSS-017** — Deterministic checks cover RB reuse, duplicate enqueue, dispatch affinity, deferred redirects and parked budgets. The local load balancer test verifies that a second migration leaves the final eligible task on the source queue (§3.154). RR expiry survives outer unlock and is consumed once at the explicit safe point. A private queue had one dequeue winner (§3.159). A remote affinity change moved a running worker only at the unlocked checkpoint (§3.164). Trace the earlier x64 guest exit and verify contention and remaining preemption points. (§3.124–125, §3.131, §3.142)
  - [x] 全局周期扫描由 CPU0 独占，其他核不访问 tick_count_ 或 last_balance_time_，本核 CPU 时间、预算与抢占处理保留。Pi 同最终回归旧实现 7 passed/4 failed、新 scheduler 19/19；不解释历史超时或关闭完整所有权工作，见 [3.117 验收](docs/rpi3b-periodic-scan-validation.md)。
  - 当前源码已有 `task_transition_lock_`、`take_next_task()`、`migrate_ready_task()` 和 `migration_current_owner` 回归；剩余是所有权交接/抢占安全点和负载验收，不是缺少整套原子队列实现。本次不凭源码将整项关闭。
  - [x] `TicketSpinLock::try_lock()` 与普通加锁配对抢占保护：CAS 前禁止抢占，失败回滚、成功由 unlock 释放；嵌套外层锁的真实 tick 回归已通过 Pi scheduler 17/17（3.110）。本项不涵盖返回安全点与完整交接。
  - [x] 统一用户返回调用 `check_need_resched()`：IRQ masked、Running 且可抢占时消费请求并经 bootstrap 交接；不安全时保留请求，不在任意 unlock 调度。旧实现红例、新 Pi users.frame 4/4 与 scheduler 18/18 已通过（3.111）。内核态返回、最外层抢占恢复、完整迁移/on-CPU 协议仍开放。
  - [x] 用户返回无请求路径复用已有 current 指针，保留调度函数的完整安全检查；Pi Release users.frame 4/4、三架构定向 QEMU 共 132 项通过。九场景、四次启动的 Release 对照保留全部原始批次与回切漂移；raw getpid 从原候选约 0.973 µs 降至 0.894–0.902 µs，不代表所有 syscall 或 Linux 性能达标（3.112）。
  - [x] current task、初始上下文、地址空间及入口栈在本 CPU 的同一 IRQ 临界区内发布；这不替代跨 CPU 的运行队列/on-CPU 所有权协议（3.18）。
  - [x] 修复实际双 CPU 用例暴露的 ARM64 从核未开启 MMU：复用主核已建页表，在各从核配置 MMU 和高地址直映后才发布 online（工作区，3.9）；不代表运行队列所有权或运行中任务迁移已完成。
  - [x] ARM64 激活从核时补齐 `Active` 发布后的 `DSB SY → SEV` 完成顺序；三模式构建、Debug/Release CTest 5/5 与实际指令检查通过，偶发挂起完整验收另列（3.15）。
  - [x] 调用线程收紧自身 affinity 时，在返回用户态前经 bootstrap 保存 continuation，再发布到目标 CPU；旧实现的 cycle 1 确定性红例、单例绿例及 32/32 并发压力已保留（3.28）。远程目标、一般抢占迁移及完整 on-CPU 协议仍未关闭。
- [ ] **MOSS-018** — Wait registration, interrupted waits, selected SA_RESTART calls and serialized console writes have tests. Preserve earlier boot timeouts and check physical UART output under load. (§3.120–125)
  - [x] QEMU covered pipe and console readiness, interrupted waits, timer exhaustion and managed ash `read -t` across the applicable presets. (§3.138)
  - [x] QEMU covered `ppoll` and `pselect` temporary masks, pending signal delivery, withdrawal and `select` readiness at EOF. (§3.139)
  - [x] QEMU covered non-consuming `sigpending`, coalescing, ignored signals, `pause` and `sigsuspend` under `SA_RESTART`. (§3.140)
  - [x] Managed ash reads a byte silently with a monotonic timeout and restores echo. QEMU also covered masked interruption after sleep. (§3.142)
  - [x] QEMU verified `tcflush(TCIFLUSH)`, readiness after rejection and delivery of fresh bytes to two blocked readers. (§3.150)
  - [x] QEMU verified `tcdrain`, `TCSADRAIN`, `TCSAFLUSH` and file lifetime across close during a blocked drain. (§3.154)
  - [x] QEMU verified canonical Ctrl-D with buffered and empty reads, raw Ctrl-D and BusyBox `cat` (§3.158).
  - [x] QEMU verified canonical Ctrl-U, silent discard, raw Ctrl-U and the next prompt after `cat` (§3.160).
  - [x] All nine production probes verified both lines through BusyBox `cat`, upstream status 7 under `pipefail` and the next prompt after 32 shell launches (§3.164).
  - [ ] Verify the descriptor waits on the physical console and measure the effect of unrelated wakeups.
  - [ ] Preserve the §3.117 prompt interleaving failure and verify the §3.120 serialization on the physical UART.
  - [x] Pi host `--check` 改按探针发送后的独立结果行与下一 prompt 完成，prompt 后异步日志不再造成误报，旧结果不能误判新往返。PTY 红绿、原始失败字节回放及新 runner 的真实 Pi 往返通过；原 90 秒失败记录不改判（[3.116](docs/rpi3b-shell-check-validation.md)）。
  - [x] Pi Release 的 16 字节输入截断已复现并读取到 PL011 RX overrun：普通 VFS console_write 在 TX 等待期间沿用 syscall 的 IRQ mask。本批只在该 task-context 操作中开放 IRQ 并恢复入口状态；同归档默认启动、getpid/exec 输出期间输入各 3/3、空闲/长输出输入 13/13 及 Pi VFS 12/12 通过（3.114）。原 90 秒失败和独立恢复记录保留。
  - [ ] printk/长字符串 TransmitGuard 等其他 IRQ 屏蔽窗口、持续全双工负载和量化输出成本仍需验收；不因普通 VFS 路径修复关闭整项（3.114）。
  - [x] `sys_wait4()` 准备睡眠后登记 waiter、重查 Zombie；status copyout 失败不 reap。console 受锁保护检查/登记、支持多 waiter，已有 console 信号中断用例（3.41）。
  - [x] child exit 在 wait 登记前完成真实唤醒的双 CPU 顺序已有验证钩子固定；移除登记后的 Zombie 重查使新用例超时，恢复后九预设 `users.signals` 各 20/20、完整 CTest 43/43（3.59）。
  - [x] waitpid 被捕获信号唤醒后返回 EINTR，保留未写的 status 和可重试回收；旧实现超时红例、九预设 `users.signals` 各 21/21、完整 CTest 43/43（3.60）。
  - [x] ARM64 Debug 在 console 空 ring 检查之后、waiter 登记之前暂停，确认真实 PL011 RX 已排队后恢复，shell 完成；去掉 waiter 登记的负向变异在首次命令超时（3.62）。该探针不强制 IRQ handler 并发，另见 3.64。
  - [x] CPU1/CPU2 两个 `/dev/console` 读者都进入真实 read 后，宿主注入 `ab`；三架构九预设各 22/22，单 waiter 唤醒变异只使新用例超时（3.63）。RV64 验证轮询读者，ARM64/x64 验证等待队列。
  - [x] ARM64/x64 的 CPU1 读者持锁停在空检查与等待登记之间，注入真实串口字节使 CPU0 IRQ handler 抵达同一锁；读者登记后成功读回，去掉 waiter 发布的负向试验超时（3.64）。RV64 是轮询路径，不运行该 IRQ 专项。
  - [x] SA_RESTART 限定重启子集：waitpid、pipe 读写及 console 读；部分 I/O 保持已传字节数，nanosleep 仍返回 EINTR（3.65）。
  - [ ] 3.14～3.15 的 ARM64 Debug `containers.smp` Zombie 超时及 CPU3 WFE 现场保留为历史失败；当前镜像同配置 100 次通过且已有逐次重放脚本，旧故障因果仍未确认，不写成当前稳定超时（3.58）。
  - [x] 独立诊断确认本机 QEMU MTTCG 事件已置位但宿主线程仍睡眠；不加载 Moss 也能稳定复现，仅补宿主 kick 即继续。该诊断不算内核修复或 SMP 验收，正式 runner 模式不变（3.15）。
- [ ] **MOSS-019** — Tests cover capacity, deadline overflow, EINTR, owner retirement, simultaneous cancellers and reuse while cancellation is in flight. Repeated cancellation preserves the peer's wait. The same timer fires exactly once more after both cancellers return (§3.154). A one-shot callback observed exit before owner release. A third CPU cancelled it and reserved the slot again (§3.157, §3.164). Extend cross-CPU teardown stress. (§3.124–125, §3.130–131, §3.141, §3.144)
  - [x] Three-CPU QEMU ran `scheduler.smp` and `users.timers` ten times per Debug preset. CPU 2 waited for the callback and the CPU 1 exit before reusing the timer (§3.164).
  - [x] The supervisor, process probes and managed-fork adapter supply an explicit zero remainder for native delays that do not consume one. The managed retry host probe failed before the change and passed afterwards (§3.165).
  - [x] `sleep_until()` 以 prepare/arm/commit 交接睡眠；arm 失败回滚，返回前同步取消栈上 timer（3.41）。
  - [x] `clock_getres` 以原生 `u64` 纳秒 ABI 实现：支持 clock-id 0/1、以 `ceil(10^9 / frequency_hz)` 报告硬件 tick，拒绝空输出指针和其他 clock-id；用例已进入默认 `users.timers`，最近九预设矩阵包含它。2026-09-20 的 ARM64 Debug 5/5 是较早记录。
  - [x] `nanosleep`/`clock_nanosleep` 在真实跨 CPU SIGUSR1 唤醒后返回 EINTR；相对调用写剩余纳秒，绝对调用不改 remaining；旧实现断言失败，九预设 `users.timers` 各 10/10（3.61）。
- [ ] **MOSS-020** — QEMU covers group signals and waits, STOP/CONT, handler fork, ordinary and managed `setpgid` across exec, and session admission. QEMU verified live, stopped and zombie adoption, automatic reaping in both exit orders, and preserved exit status. The action update retried handler, mask and flag changes separately (§3.164). Complete terminal ownership, foreground groups, other delivery races and board checks. (§3.124–125, §3.132–133, §3.142, §3.144, §3.146)
  - [x] The `sigaction_race` fixture advanced through handler-only, mask-only and flag-only changes before publishing the requested action. Both the returned and installed values matched (§3.164).
  - [x] 统一用户返回检查点、结果先写回及准确终止 signo；三 ISA 基本信号与 handler 嵌套 syscall 后的 GP/返回值恢复通过（`3461c749`，3.19）。
  - [x] 默认 `users.signals` 已有 SIGCHLD、SIGPIPE、pipe/console 中断及部分传输用例；不等于所有阻塞调用已处理信号（3.41）。
  - [x] 被捕获的 SIGUSR1 中断 waitpid 后返回 EINTR，status 未写且子进程仍可 reap；九预设 `users.signals` 21/21（3.60）。
  - [x] 捕获信号中断相对/绝对 nanosleep 的返回与 remaining 语义；九预设 `users.timers` 10/10（3.61）。
  - [x] SA_RESTART 对 waitpid、pipe 读写及 console 读重试；部分传输与 nanosleep 不重试，libc 标志往返通过（3.65）。
  - [x] CPU1 纯用户计算循环经两次 IRQ 返回后，CPU0 发 SIGUSR1；子进程不再执行系统调用即可进入 handler 并正常退出。x64 空闲后重新装载单次 LAPIC 定时器（3.66）。
  - [x] STOP 后切出 CPU、CONT 后恢复、已屏蔽或忽略 CONT 仍能唤醒，停止期间 SIGKILL 及 STOP/CONT pending 互斥；三架构 Debug `users.signals` 各 27/27（3.67）。
  - [x] `waitpid(WUNTRACED/WCONTINUED)` 一次性报告停止/继续，不带选项时不误报，EFAULT 不消耗事件；父进程阻塞后子进程自发 STOP 的真实唤醒通过三架构 Debug `users.signals` 各 28/28（3.68）。
  - [x] `waitpid` 区分 SIGKILL/SIGSEGV 致死和普通 `_exit(-SIGSEGV)`；旧 VM/uaccess/FP 等断言同步更新，三架构 Debug `users.signals` 各 29/29 且九预设 CTest 44/44（3.69）。
  - [x] `SA_NOCLDSTOP` 抑制停止/继续的 SIGCHLD，但保留 waitpid 状态与唤醒，退出仍发送 SIGCHLD；三架构 Debug `users.signals` 各 30/30、`users.libc` 各 2/2，九预设 CTest 44/44（3.70）。
  - [x] `waitpid(0/-pgid)` 按子进程进程组筛选停止、继续与退出状态，无匹配子进程返回 ECHILD；三架构 Debug `users.signals` 各 31/31，九预设 CTest 44/44（3.71）。
  - [x] `SA_NOCLDWAIT` 或显式 `SIG_IGN` 自动回收退出子进程，等待中的父进程返回 ECHILD；三架构 Debug `users.signals` 各 32/32、`users.libc` 各 2/2，九预设 CTest 44/44（3.72）。
  - [x] 子进程通过 `setpgrp`/`setsid` 在父进程睡入 `waitpid(0)` 后离组，唤醒父进程返回 ECHILD；三架构 Debug `users.signals` 各 33/33，九预设 CTest 44/44（3.73）。
  - [x] `sigaction` action 用进程锁保护完整快照与替换；oldact 复制后遇受控更新会重试，三架构 Debug `users.signals` 各 34/34、`users.libc` 各 2/2、`users.exec` 各 31/31，九预设 CTest 44/44（3.74）。
- [x] **MOSS-021（3.23 已关闭）**：信号状态由 `Process` 拥有；fork 复制 disposition、线程 mask/altstack，exec 重置非忽略 disposition 与 altstack，退出随进程回收。
  - [x] 继承/exec-reset 用例及跨越原 256 槽边界的 300 次生命周期用例在当前三架构 Debug/Release 均通过。
- [ ] **MOSS-022** — The warmup checks EOF before reap. Catalog 139 passed 1,000 BusyBox workflows per preset (§3.167). Catalog 128 passed six core runs and six application runs of 10,005 BusyBox workflows each. RV64 Debug passed on retry 5 with the original inputs and deadlines. Investigate the first timeout; four interrupted retries remain separate. (§3.125, §3.140, §3.143–147, §3.152–153)
  - [x] Catalog 139 completed 1,000 `users.lifecycle` cycles at 1, 4 and 16 CPUs on each of nine presets, with all eleven counters stable at 297 checkpoints (§3.167). The four-CPU rows reuse §3.166.
  - [x] 默认 `users.lifecycle` 的 1,000 次 fork/COW/信号/timer/pipe/exec/exit/wait 与资源恢复随最近记录的九预设矩阵通过（3.40～3.41）。
  - [ ] 3.23 的 RV64 Debug 默认 30 秒超时和 60 秒诊断保留为旧实测；补原故障因果对照及更广负载/CPU 配置，不把旧报告写成当前稳定失败。
- [ ] **MOSS-023** — Catalogs 128, 129 and 139 each passed all six core runs on the first attempt (§3.152, §3.156, §3.167). RV64 Debug passed the application workload on retry 5. The original timeout remains unexplained (§3.153). Catalog 139 passed all 27 runs of 1,000 cycles across 1, 4 and 16 CPUs (§3.167). Catalogs 124–126 passed core stability earlier. Catalog 126 needed five restarts. It also passed 1,000 cycles at 1, 4 and 16 CPUs on nine presets after a 16-CPU RV64 Debug timeout and retry. Keep cycle-28 attribution, stack lifetime and board acceptance open. (§3.118, §3.125, §3.140, §3.143–147)
- [ ] **MOSS-024** — Shared offsets, 1,000 FD reuse cycles, one-image I/O, short writes, mount enumeration and snapshot lifetime passed QEMU. Two CPUs also raced for the last FD 1,000 times. Positioned I/O preserved the cursor across duplication and fork (§3.163). Sequential and positioned I/O preserved overlapping mapped data including short copies at EOF (§3.164). Verify longer hardware workloads. (§3.125, §3.127–131, §3.141)
- [ ] **MOSS-025** — Flagged publication, failed copyout, fork, exec and multi-reader EOF passed QEMU. A blocked 4,096-byte atomic write with 4,095 free bytes returned `EINTR` and left only the original byte before EOF. Two writers each preserved FIFO across four full records (§3.157). A streaming writer delivered 65,600 ordered bytes. Closing the reader mid-write returned a prefix and `SIGPIPE` (§3.164). Reads now copy at most two ring spans and retain the suffix on a short copy (§3.166). Verify longer load and hardware. (§3.124–125, §3.144)
- [ ] **MOSS-026** — Tests cover allocation rollback, concurrent pool recovery and 128 races for the final PipeState. Both File allocations and FD reservations have failure tests. Both `pipe` and flagged `pipe2` rolled back a cross-page copyout fault at the last available inode and pipe, then succeeded with one returned page (§3.164–165). Repeat on hardware and extend concurrent pressure. (§3.125, §3.141)
  - [x] `users.uaccess/partial_pipe_read` verified both descriptors were absent after short copyout, the retry reused the same slots with both flags, and the original pipe retained its data and EOF (§3.165).
- [x] **MOSS-027（3.22 已关闭）**：PVH 模块表/可用 RAM 校验、严格 newc 和真实完成标记已修复；同一生产镜像的大小/位置变化、缺失/非法模块、坏 archive 与必需 init 失败七场景在 Debug/Release 通过且无假完成标记。
- [ ] **MOSS-028（框架已落地，覆盖待补）**：保留真实内核套件、协议、失败/panic/timeout 自检；逐项补审计 T01～T12，特别是信号、坏指针、COW、资源长循环、失败回滚及确定性交错；纳入持续验收。
  - [x] The host rejects success after a fatal event or explicit failure reason. The `self.fail` case must fail at the expected position. All 666 earlier guest logs replayed with their recorded outcome (§3.167).
  - See [T01–T12 coverage](moss-todo.md#current-qemu-coverage-by-trigger) for the verified cases and gaps. The current `users.signals/sigchld` case replaces the retired standalone skip.
  - The guest runs both Reply exit cases. Host checks reject missing tails and unsupported IRQ controller selections. Interrupted runs retained guest checkpoints and finalized JSON and JUnit in three Debug probes (§3.149). JUnit now agrees with the expected-fault result. The runner rejects two CPUs for the three-CPU signal fixture. QEMU image load errors propagated through all six Debug and Release CTest probes (§3.158). Injected x64 FP failures now report assertions after peer cleanup (§3.159). A failed local write no longer finalizes a successful report (§3.164). The runner also rejects one CPU for `users`, `users.ipc` and `users.console_irq` (§3.166). Contradictory terminal events and long Unix socket paths have separate host regressions (§3.167). Keep crash recovery, the RV64 Debug libc CTest timeout and remaining T01–T12 coverage open. (§3.118, §3.127–128, §3.144, §3.146)
  - [x] 断言失败后继续执行的 case 不再误报 `invalid case start`；原始失败串口重放为 `failed/assertion`（3.56）。
  - [x] 缺少验证内核/initramfs 时装载前拒绝；取消后未运行套件保持非零退出并在 JUnit 标为 skipped（3.57）。
  - [x] ARM64 Debug `containers.smp` 同镜像逐次重放入口及当前 100 次检查（3.58）；历史 Zombie 后超时未据此关闭。
  - [x] 3.21 扩展 users.uaccess 为九项，九个 workflow/CTest 21/21、宿主 121/121；两份 RV64 Debug 超时继续保留，不能以之后矩阵通过关闭（3.21）。
  - [x] 3.20 新增 users.uaccess 后九个 workflow/CTest 21/21、宿主 121/121；原始报告及仍未验收的范围见 3.20。
  - [x] `3461c749` 提交前九个 workflow/CTest 21/21、宿主 121/121，通过范围和全部原始报告见 3.19；不是全部 T01～T12 验收。
  - [ ] 3.18 历史矩阵 CTest 20/21：RV64 Debug 的 `mm.transactions.map_allocation_rollback` 在 5.012 秒超时；报告 `1789058648884619000` 保留，本轮矩阵通过不关闭该间歇故障。
  - [x] 记录逐 case 宿主观测耗时及实际 deadline；四并发复现并修复 PFA 全 RAM 工作超过普通预算的问题，保留短超时拒绝和所有旧失败（工作区，3.10）。

## P2：能力契约与文档

- [ ] **MOSS-029（部分实现）**：x86 TSC/LAPIC 分别用 PIT 校准，RV64 使用 SBI TIME 且已有 `sstc=false` 验收；补缺失 SBI/计时设备、失败返回、时钟误差与 CPU 能力变化测试。
  - x64 calibration reports typed errors for the PIT interval, overflow and 5% spread boundary. RV64 checks SBI TIME availability and results. RV64 rejected zero timer frequency in the kernel. OpenSBI stopped before kernel entry on the missing property. RV64 passed timer and frame checks with Sstc disabled on all three presets. Private FDT tests verify stale frequency removal, and native clocks reject unsupported IDs before copyout (§3.164). Verify missing-property handoff, clock accuracy and other firmware. (§3.124, §3.126–127, §3.148, §3.151)
- [x] **MOSS-030（3.28～3.29 已关闭）**：内存/IPC 未实现操作返回 Unsupported，不返回固定地址、假成功率或假压力；初始化 Ready 只能在实例发布后可见。
  - [x] UnifiedMemoryManager 的 allocation-info、prefault、usage advice、reclaim/compaction、NUMA 与 huge-page 操作不再返回空成功；统一返回新增的 `MMError::NotSupported`。
  - [x] 初始化改为 `Uninitialized → Initializing → Ready → ShuttingDown` 原子状态机，实例指针先发布、Ready 后发布；确定性边界测试能在顺序变异时变红，恢复后通过（3.28）。公开原始 singleton 借用已删除，测试只接收发布边界的 opaque 指针。
  - [x] Buddy V2 的初始化/压缩/watermark/压力/碎片/统计，以及 Unified 的压力/性能/reset/history/leak 等占位接口返回明确的 `NotSupported`；未知压力使用 `UNKNOWN`，不再伪造 LOW、100% 或零统计。
  - [x] 旧 IPC 模块的共享区 create/destroy/stats/sync 只报告真实对象状态；其尚无进程地址空间所有权协议的 map/unmap/process-cleanup 明确返回 `NotSupported`，不再返回固定地址或空成功。新 capability 内存对象有独立的映射路径，不适用这条旧接口结论。三架构九 preset 的 `mm.unsupported_contracts` 均为 27/27，完整 CTest 43/43（3.29）。
- [ ] **MOSS-031**：收敛 UserAccess/AddressSpace/TrapFrame/ProcessResources/ExecLoader 等已有职责；明确 Moss ABI、号表、定长结构与错误语义，不把同名 syscall 宣称为 Linux/POSIX ABI。
  - Preserve scheduler slots 22–24. Assertions cover `setpgrp` (26), `truncate` and `ftruncate` (54–55), `poll` (108), `setpgid` (188), `ppoll` (190), `sigpending` (191), `pread` (192) and `pwrite` (193). Independent C/C++ probes check 60 field offsets across eight structures and pin slots 154–155 and 178–179. Native clock IDs 0 and 1 share one monotonic counter (§3.164). Production delay callers now supply both `nanosleep` arguments (§3.165). Verify the remaining ABI contracts. (§3.118, §3.128, §3.154, §3.163)
- [ ] **MOSS-032（本文档部分已更新）**：持续同步代码、启动错误、统计和 pass/fail/skip；MOSS-030 的假能力契约已关闭，其他文档与验收缺口仍需继续同步。
  - §3.158 separates the original images, rebuilds, emulator failures and host tests. Production cancellation preserves guest exit and progress evidence (§3.162). The host checks interrupted JUnit publication, the shell's nonzero pipeline result (§3.164) and terminal event consistency (§3.167). Keep hardware and performance acceptance pending. (§3.118)
  - [x] clang-tidy 排除过滤器改由 response file 传入，避免 vendored 文件列表超过单个命令行参数限制；真实 lint 入口恢复可执行，其他既有诊断和全仓格式差异仍单独开放（3.94）。

依赖顺序及每阶段退出条件见 [审计实施顺序](moss-todo.md#11-实施顺序与可交付阶段)。各编号只有满足原验收条件后才整体关闭；上面的“已修复”子问题不免除同项剩余工作。

## 后续功能：保留需求，但不抢在 P0/P1 之前

- [ ] **KPTI / 高半区布局**：作为后续隔离加固；MOSS-001 的直接 U/S 权限错误和当前页权限验收已关闭，用户/内核页表拆分及入口切换仍需另行设计。
- [ ] **Stack and VM** — Guards, sparse range updates, private discard, private file snapshots and shared ramfs mappings passed QEMU. Whole pages beyond EOF raise `SIGBUS`. Live shared mappings retain their ranges across growth and shrink. Complete concurrent teardown and board acceptance. (§3.119–131, §3.134–135, §3.141, §3.161)
- [ ] **x64 端口完善**：复用已有 IDT、MMU、APIC、timer、context switch、SYSCALL、fault 和 AP startup；先完成 007/014/019 等跨架构契约，001 的页权限隔离已验收，不再从 boot stub 重写。
- [ ] **RV64 端口完善**：复用已有 satp/trap/PLIC/SBI/context switch/ecall/HSM；先完成 007/009/014/019，按需求另增 AIA 等驱动。
- [ ] **同 ISA 通用镜像扩展与真机验收**：已有低于 4 GiB 的多 RAM bank 分配；继续精确回收启动区、细粒度 RAM/MMIO 映射、更多启动协议/设备与真机固件交接，以不变镜像 hash 验收，不能退回 virt/板名编译矩阵。
- [ ] **Persistent storage** — QEMU virtio-blk covers sector I/O, flush and bounded polling. Host write pressure reproduced the ARM64 and RV64 flush timeouts. Requests now wait up to the 30 s Linux block default (§3.168). Verify Pi clock, pins, media and durability, then integrate caching and recovery. (§3.119, §3.128, §3.140–142, §3.144)
- [ ] **网络设备与协议栈**：先完成 Pi USB 主机/LAN7800，再接内核 Ethernet/ARP/IP/UDP/TCP 与 socket 路径；virtio-net 仅是补充回归设备。
- [ ] **隔离驱动资源契约**：按 ADR-0036 保留首批内核设备数据路径；后续隔离设备时补 capability 限定的 MMIO/端口、IRQ、DMA 与独占复位权限、用户态枚举/绑定及故障回收。不得把未约束 DMA 的用户驱动称为已隔离。
- [ ] **userspace libc/ABI 兼容**：已集成静态 mlibc，BusyBox 和验证程序使用现有用户态运行时；继续按实际程序需求补 syscall/errno/启动契约与不支持能力的明确返回，不重复实现一套最小 libc。
- [ ] **NUMA**：固件拓扑、per-node zones 与实际分配策略；现有策略/距离矩阵不是完整 NUMA。
- [ ] **Huge pages**：已有早期大块映射和管理接口；补用户大页分配/回收与 PMD/PUD 映射。THP/hugetlbfs 按需求单列。
- [ ] **Memory reclaim** — Explicit private page discard passed QEMU checks. Implement reclaimable page ownership, replacement policy and watermark-triggered recovery. (§3.124–125)
- [ ] **Memory compaction** — The current API returns `NotSupported`. Implement migration, PTE/TLB updates, scanning and triggers. (§3.29)
- [ ] **POSIX shared memory** — Named objects under `/dev/shm`, fork, descriptor coherence, unlink and name reuse passed QEMU. Empty mappings and EOF faults passed QEMU. Live growth and shrink passed QEMU, including truncation to zero and zero-filled regrowth. Complete reclaim, contention and board checks. (§3.129, §3.134–135, §3.141, §3.161)
- [ ] **Credentials and permissions** — Supplementary groups, fork and exec inheritance, BusyBox and path checks passed QEMU. [Mode and owner changes, the creation mask and set-ID executables](docs/adr/0074-change-file-modes-owners-and-set-id-execution.md) passed QEMU (§3.169). Complete managed-session policy and board acceptance. (§3.122)

## `e7fe8c91` 内存修复的验证证据

- [x] 布局修复后运行 `uv run pytest -q scripts/tests`：**102 passed**（37.84 s），验证宿主工具与构建回归，不代表 102 个内核功能均已验收。
- [x] 布局修复后重建三架构 Debug/Release 并执行各自 CTest：Debug 各 2 项、Release 各 3 项，全部 15 个入口通过；日志 `build/<preset>/layout-{build,ctest}.log`，原始报告见 [布局修复证据](moss-todo.md#37-堆页表与-pfa-元数据所有权2026-09-06工作区)。
- [x] ARM64/RV64 Debug/Release 共 26 项固件输入检查符合预期；同配置镜像 hash 不变，正向真实耗尽，负向准确失败且不发布 ready。
- [x] `check_heap_layout.py` 的 6 项重叠布局负向检查符合预期；实际链接输入复用，默认产物不变，临时坏镜像明确启动失败。
- [x] RV64 Debug/Release 同镜像补跑 Sv39 的 heap/pfa，两套件通过；默认矩阵为 Sv48，串口模式与镜像 hash 均已核对。
- [x] 对照生产内核测试和 runner：默认功能是 resources/mm/pfa/heap/vfs/users 共 14 个用例；heap 5 项、pfa 2 项，进程仍只是一次 fork/exec/exit/wait，不是 1,000 次压力或完整信号测试。
- [x] 修复实测暴露的 CPU 就绪误报：统一等待从核发布 online、真实时钟超时，缺核不再假成功；ARM64 四核 heap 连续 10 次和 GICv3 16 核通过，保留原失败报告。
- [x] 9 个 workflow/test preset 的匹配由 `scripts/tests/test_artifacts.py` 回归覆盖；仅六个 Debug/Release 有上述运行证据。
- [x] RelWithDebInfo 三架构默认功能/框架 workflow 已在 `3461c749` 提交前完成（3.19）；完整审计/真机验收仍列于下一项。
- [ ] 审计 T01～T12 的完整覆盖、资源耗尽/故障注入、长时间 SMP 和真实硬件验收。

`c895c876` 阶段新增 containers 三项用例，当时为 7 套件/17 用例。该轮 CTest **14/15**：x64 Release 的 bench.allocate 一次校准失败，后续同镜像 10 次通过但不覆盖原失败，具体拒绝原因仍待定位（028/029/032）。历史报告见 [moss-todo.md](moss-todo.md) 第 3.8 节。

3.9 阶段新增 held_reader、reentry 和 containers.smp.interleaving，当时默认为 **8 套件/20 用例**，实际运行记录及未覆盖范围见第 3.9 节。完整默认集合至少需要 2 CPU；单 CPU 时显式选择单 worker 套件。三架构双 CPU 交错通过不等于长时间 SMP、运行队列竞争或所有管理器生命周期验收。

3.9 阶段六配置构建通过；串行 CTest **14/15**，RV64 Debug 的 pfa.exhaustion 超时，宿主 **104 项通过**。这些原始失败继续保留。

3.10 已用相同镜像的四并发实验复现预算不足：5 s 时 4/4 超时，20 s 诊断窗口下同样的完整校验耗时约 14.4 s 并通过。PFA 默认 case 预算改为 30 s，其他套件仍为 5 s；显式参数优先，CTest 外层留足 600 s。逐 case 耗时和实际预算写入报告，未删除断言或增加重试；宿主 **109 项通过**。详见 [moss-todo.md](moss-todo.md) 第 3.10 节。

3.11～3.12 新增默认 mm.permissions，当时为 **9 套件/25 用例**，覆盖真实内核/活动用户页表的 U/S、最终内核 W^X 及共享表创建/clone/回收。该轮六配置 build 与串行 CTest **15/15 通过**，宿主 **109 项通过**；原始报告和镜像 hash 见第 3.12 节。拆页后 x86 页表快照的 A/D 硬件状态误报已用红绿对照定位，只过滤 A/D、不忽略地址或权限改变。这不关闭 MOSS-001 的受控用户异常隔离、MOSS-002/003 或 MOSS-006/017 尚缺的生命周期与并发验收。

同轮补验 RV64 Debug/Release Sv39 权限/用户/SMP 用例、26 项固件内存输入与 6 项坏堆布局，均符合预期；各配置原始镜像保持不变。详见第 3.12 节，真机、RelWithDebInfo 和完整 T01～T12 仍未验收。

3.13 新增 vma_boundaries 和真实用户态 user_ranges，当时默认 **9 套件/27 用例**。该轮验证地址准入、跨 VMA 权限、有界字符串与旁路删除，不证明故障恢复；共享 uaccess 及信号返回的后续实现见 3.19～3.21。

3.21 默认功能集合为 **13 套件/48 用例**。VFS 和信号帧已复用共享安全复制；九配置均通过包含真实 PFA 耗尽、跨页短 I/O、信号帧写出/读回故障和 devfs 行为的九项 users.uaccess。完整报告、测试前置条件修正及仍未定位的超时见 [moss-todo.md](moss-todo.md) 第 3.21 节；MOSS-002/003 整项仍打开。

原始通用启动/同镜像记录见 [generic-boot-acceptance.md](docs/generic-boot-acceptance.md)；更早的 [kernel-validation-acceptance.md](docs/kernel-validation-acceptance.md) 已标历史，其旧预设命令不再使用。后续关闭任务需附修复提交、对应原始结果和未覆盖边界，不能只改勾选。
