# 通用混合内核开发路线

2026-10-18 源码评估以 `6274d11` 为起点，架构目标按
[ADR-0036](adr/0036-develop-a-general-purpose-hybrid-kernel.md) 调整。
这份路线按依赖和风险排序；旧 TODO 中的历史通过记录保留其原始范围，
不按文件数量或代码行数估算“完成百分比”。

## 当前已经接通的路径

| Area | Implemented and observed | Remaining gaps |
| --- | --- | --- |
| Boot and platforms | Native ARM64, x64 and RV64 images, exceptions, interrupts, timers, SMP/IPI and user return. [Firmware checks](../moss-todo.md#3148-firmware-tables-and-the-rv64-timer-2026-12-30) cover ARM64 DTB, RV64 DTB/SBI and x64 PVH. x64 has minimal ACPI support. | Broader device and UEFI support, RV64 clock accuracy and firmware handoff of a missing timebase (OpenSBI stopped before entry; [private FDT checks](kernel-validation-usage.md#memory-ownership-and-boot-inputs) are separate) |
| Memory | Buddy PFA, heap, page references, VMAs, demand paging, COW, brk, anonymous mmap, [sparse munmap and exact object mappings](../moss-todo.md#3121-sparse-unmap-and-exact-object-length-2026-12-30), [mprotect](../moss-todo.md#3123-anonymous-mapping-permissions-2026-12-30), [private page discard](../moss-todo.md#3124-private-page-discard-and-cpu-coverage-2026-12-30), [private archive mappings](adr/0052-map-private-initramfs-files.md), [sparse page-table traversal and synchronous I/O](../moss-todo.md#3127-synchronous-io-and-sparse-virtual-memory-2026-12-30), [ramfs `MAP_SHARED` and POSIX shared memory](adr/0054-share-ramfs-pages-with-mappings.md), [live file growth](adr/0063-grow-live-shared-ramfs-mappings.md), [shared page revocation](adr/0070-revoke-truncated-shared-ramfs-pages.md), [mutable private snapshots](adr/0055-snapshot-private-ramfs-mappings.md), stack guards and TLB coordination | Concurrent teardown, page cache, automatic reclaim, swap and compaction |
| Storage | [QEMU virtio-blk sector I/O and flush, SDHOST register tests](../moss-todo.md#3119-vm-boundaries-and-block-io-2026-12-30), [poll deadlines and retries](../moss-todo.md#3128-ramfs-resize-and-block-polling-2026-12-30), [flush completion under host write pressure](../moss-todo.md#3168-virtio-flush-latency-under-host-write-pressure-2026-12-31) | Physical SD card transfers, durable files and recovery after power loss |
| Processes and scheduling | fork/exec/wait/exit, [ordinary process groups and sessions](adr/0056-control-ordinary-process-groups-in-the-kernel.md), [managed group admission after exec](adr/0057-observe-committed-exec-through-domain-inspection.md), [PID 1 adoption of live, stopped and zombie POSIX children](adr/0065-transfer-ordinary-children-on-exit.md), CFS red-black trees, affinity, migration, signals, timed waits, `task_transition_lock_` and atomic dequeue | Exec and teardown with a shared address space, remaining preemption points and extended register combinations |
| Applications and files | Static mlibc, BusyBox ash and file tools, ramfs/devfs, [file modes, owners and set-ID execution](adr/0074-change-file-modes-owners-and-set-id-execution.md), [file timestamps and wall-clock time](adr/0075-keep-wall-clock-time-and-file-timestamps.md), [symbolic and hard links](adr/0076-link-ramfs-names.md), [flushes](adr/0077-complete-flushes-on-volatile-files.md), [resource limits and CPU usage](adr/0078-report-resource-limits-and-cpu-usage.md), [truncate/ftruncate](adr/0053-resize-mutable-ramfs-files.md), [pread/pwrite](adr/0071-position-regular-file-io.md), [overlapping mapped buffers](adr/0072-preserve-overlapping-ramfs-transfers.md), directories, descriptor duplication, pipes, [poll](adr/0060-wait-for-ordinary-descriptor-readiness.md), [ppoll/select/pselect](adr/0061-share-poll-waits-with-atomic-signal-masks.md), [pending signals and waits](adr/0062-reuse-signal-waits-and-inspect-pending-signals.md), [console input modes](adr/0064-control-console-echo-and-input-mode.md), [`tcflush(fd, TCIFLUSH)`](adr/0066-discard-unread-console-input.md), [output draining](adr/0067-drain-console-output-before-changing-mode.md), [canonical Ctrl-D](adr/0068-handle-canonical-console-eof.md) and [Ctrl-U](adr/0069-discard-canonical-input-with-ctrl-u.md) | Console output discard, foreground job control, dynamic linking, full POSIX support and durable filesystems |
| Hybrid kernel | The kernel owns ordinary POSIX execution, ELF loading, VFS and VM. Isolated services handle supervision and native file, process and Loader requests. Native domains use capabilities, Memory Objects and synchronous IPC with [Reply cleanup on backend exit](../moss-todo.md#3149-received-replies-x64-register-state-and-runner-cancellation-2026-12-30) and [separate queued and delivered outcomes](../moss-todo.md#3164-shared-file-io-clocks-and-concurrent-lifetimes-2026-12-31). | Unified authority checks, wider service failure coverage and driver isolation |
| Validation | Separate validation images, strict `@@MOSS` protocol and a versioned catalog. [Catalog 139](../moss-todo.md#3166-pipe-read-spans-and-cpu-requirements-2026-12-31) passed 3,552 QEMU cases, nine 257-step production boots and 315 serial CTest entries. The [catalog 138 timeout](../moss-todo.md#3165-flagged-pipe-recovery-and-native-sleep-calls-2026-12-31) remains separate. | Three [catalog 128 Debug timeouts](../moss-todo.md#3150-discard-unread-console-input-2026-12-30) under concurrent execution, current Pi 3B+ acceptance and same-board Linux comparisons |

可追踪源码入口：`src/kernel/src/syscall_table.cpp`、
`src/process/src/process-scheduler.cppm`、`src/mm/`、`src/vfs/`、
`src/userspace/`、`scripts/kernel_validation.py`。
真实板历史证据见 [rpi3b-performance.md](rpi3b-performance.md) 和
[rpi3b-pmu.md](rpi3b-pmu.md)，与本轮回归分开记录。

## 实施优先级

| 顺序 | 工作 | 验收重点与依赖 |
| --- | --- | --- |
| P0-1 | Extend Pi suite coverage | The [Pi runner](rpi3b-fork-validation.md) checks uploads and protocol completion. The [current runner](../scripts/rpi.py) selects [34 suites](rpi3b.md#physical-kernel-suite-validation), including `interrupts.smp`, `vfs.smp`, `scheduler.smp`, `users.signals` and `users.lifecycle`. [QEMU raspi3b and host serial tests](../moss-todo.md#3164-shared-file-io-clocks-and-concurrent-lifetimes-2026-12-31) verified the offline path. Verify the current images on hardware and retain raw UART results, fixture identities and unrun cases. |
| P0-2 | Verify remaining extended register state | [Catalog 9](rpi3b-fork-validation.md) verified ARM64 FP/NEON inheritance on QEMU and Pi. QEMU also covers `TPIDR_EL0` across ARM64 fork. `users.signals/inheritance` checks fork and signal return for [ARM64 q0–q31, FPCR and FPSR](../moss-todo.md#3141-live-shared-file-growth-and-resource-pressure-2026-12-30), RV64 [`tp` and `gp`](../moss-todo.md#3158-canonical-eof-and-reserved-ram-2026-12-30) and [x64 XMM0–XMM15, x87 data, x87 control word and MXCSR](../moss-todo.md#3149-received-replies-x64-register-state-and-runner-cancellation-2026-12-30). [Catalog 131](../moss-todo.md#3158-canonical-eof-and-reserved-ram-2026-12-30) checked two x87 values. The [current probe](kernel-validation-usage.md#user-floating-point-state) checks all eight slots. MOSS-014 remains open for other register combinations and hardware validation. |
| P0-3 | Audit preemption and scheduler handoff | User return checks `need_resched` before signals. The [round-robin test](../moss-todo.md#3142-console-input-and-architectural-return-checks-2026-12-30) defers rescheduling through the outer unlock and consumes the request once at a safe point. The [Release comparison](rpi3b-return-reschedule-performance.md) measured the user return path. [Two-CPU dequeue](../moss-todo.md#3159-competing-dequeues-and-absent-pages-2026-12-30) has a single winner on a private queue. [A running worker](../moss-todo.md#3164-shared-file-io-clocks-and-concurrent-lifetimes-2026-12-31) deferred a remote affinity change through unlock and migrated at the safe point. Verify kernel IRQ return, other preemption and ownership transitions, and contention costs. |
| P0-4 | Process lifetime and failure recovery | Catalog 139 passed [1,000 `users.lifecycle` cycles per preset on 1, 4 and 16 CPUs](../moss-todo.md#3167-catalog-139-lifecycle-and-terminal-reports-2026-12-31) in QEMU. [Catalog 126](../moss-todo.md#3146-adopted-stop-wakeups-and-retained-status-2026-12-30) verified PID 1 wakeup on adoption of a stopped child and preserved exit status after reaping. Its 16-CPU RV64 Debug lifecycle run timed out before passing on retry. Catalog 139 also completed 1,000 BusyBox workflows per preset with stable resource counters, separate from the longer catalog 128 runs. Exec in a shared address space, concurrent VM teardown, late IPC donation, service death races and the cycle-28 stall remain open. |
| P1-1 | 存储基础：Pi SD 控制器、块 I/O、缓存和持久文件系统 | 根据实际 DTB 选择 SDHCI/SDHOST 路径；先完成 IRQ/超时/DMA/页寿命与 flush 契约，再接文件系统；验证落盘、重启、故障恢复及读写性能。virtio-blk 可补 QEMU 回归，不能代替 Pi 验收 |
| P1-2 | VM and VFS mappings | [Live shared growth](adr/0063-grow-live-shared-ramfs-mappings.md) passed QEMU. [Live shrink](adr/0070-revoke-truncated-shared-ramfs-pages.md) revokes whole pages. Measure contention across address spaces and bound snapshot memory use. [EOF faults](adr/0058-fault-on-whole-pages-past-end-of-file.md) passed QEMU. Complete writeback, OOM and reclaim coverage. |
| P1-3 | Pi 网络完整路径 | Pi 3B+ 有线网依赖 USB 主机与 LAN7800，先驱动/收发/缓冲区所有权，再 Ethernet/ARP/IPv4/ICMP/UDP、TCP、socket/poll 和 DHCP/DNS 消费者；逐层真机互通、错误包与负载验收 |
| P2-1 | 应用兼容与统一权限模型 | 按实际 CLI 程序扩展终端/job control、多线程同步、凭据/DAC 和 errno；审计普通 POSIX 与 native capability/代码审批路径，避免两套 FD/权限真值；动态链接按消费者需要引入 |
| P2-2 | 内存压力、资源限制和长期运行 | 将已有统计变为分配约束与可验证回收；覆盖文件缓存压力、进程/FD/capability 配额及饥饿，记录失败后的恢复和长期尾延迟 |
| P3 | 扩展平台、设备与高级策略 | Pi 主路径稳定后，再扩充 x64/RV64 真机、设备隔离、更多启动协议和平台；NUMA、THP、compaction、图形等按明确消费者和测量结果推进 |

P1 的存储与网络可按具体消费者分片推进，TCP 依赖可用的收发和定时器；
复杂页缓存/回收依赖先明确文件后备与页面所有权。不要同时重建另一套
用户态 POSIX/VFS 来阻塞这些主路径。设备 DMA 隔离能力必须实测；
在缺少硬件约束的平台，内核驱动属于受信任计算基的一部分。

## 本轮发现的偏移与问题

- ADR-0008/0015/0018/0019/0020/0024/0025 的默认边界与本次混合目标不一致；
  已由 ADR-0036 明确替代相关要求，保留原决策作为历史，不能把调整目标写成实现完成。
- `CONTEXT.md` 和 `todo.md` 的后续清单曾沿用“所有核心子系统必须外迁”的旧约束；
  第五批已将术语和当前任务同步到 ADR-0036，历史实现记录与未完成的安全/恢复验收继续保留。
- `todo.md` now records the limited Pi runs, scheduler checks (MOSS-017) and fork allocation failures (MOSS-010).
- The [README](../README.md) now lists the 16 MiB native file service budget and the separate boot archive limit.
- mlibc uses `shm_open` and `shm_unlink` on volatile `/dev/shm`. Native Memory Objects retain capability checks.
  [Shared ramfs mappings](../moss-todo.md#3141-live-shared-file-growth-and-resource-pressure-2026-12-30)
  see newly added pages within the mapped range. [Truncation](adr/0070-revoke-truncated-shared-ramfs-pages.md)
  clears the retained tail and revokes removed pages. Regrowth supplies zeroed bytes.
- The x64 [`users.simd_fault` case](../moss-todo.md#3151-architecture-variants-and-x64-simd-exception-delivery-2026-12-30)
  passed under KVM and failed under TCG on the same three images. AVX coverage remains open.
- All six [catalog 139 core stability runs](../moss-todo.md#3167-catalog-139-lifecycle-and-terminal-reports-2026-12-31)
  passed on the first attempt, with 1,633,400 cycles and 16,340 resource checkpoints.
  All six core stability runs also passed on the first attempt on both
  [catalog 128](../moss-todo.md#3152-core-stability-with-input-flushing-2026-12-30) and
  [catalog 129](../moss-todo.md#3156-core-stability-with-deferred-terminal-modes-2026-12-30). Six [catalog 128 BusyBox runs](../moss-todo.md#3153-busybox-stability-with-input-flushing-2026-12-30)
  passed 10,005 workflows each. RV64 Debug timed out after 490 workflows. Four retries ended on SIGTERM.
  Retry 5 passed with unchanged inputs and deadlines on 2026-12-31. Three [BusyBox runs](../moss-todo.md#3147-core-and-application-stability-after-adoption-2026-12-30)
  completed 10,005 workflows each on catalog 126. RV64 Debug, RV64 Release and x64 Debug hit the 30-second
  no-progress limit. The earlier RV64 lifecycle timeout remains unexplained.
- 首次评估时 `check_need_resched()` 原注释暗示已在返回点处理，但函数体不调度；
  第三批接通统一用户返回安全点，其他安全点和完整交接仍属于 P0-3。
  全局任务交接锁等可能限制扩展性，须用锁竞争/等待时间证据再优化。
- socket/bind/listen/accept 等内核入口返回 ENOSYS，不能把接口占位或旧网络服务 ADR 算成网络实现。
- 代码审批原生域、普通 ELF、凭据字段和实际授权并非同一完成状态；安全启动、
  完整权限控制以及所有执行入口的一致性仍需专项闭合。

## 每个功能的完成门槛

1. 先写明可观察契约与失败行为，复用已有组件；修复应有能击中旧错误的回归。
2. 构建受影响架构/配置，跑实际内核与真实应用消费者，完成相关 lint/format。
3. 在真实 Pi 3B+ 运行相应功能与失败/回收检查，保存源码/镜像身份、DTB、原始串口和结构化结果。
   主机测试与 QEMU 可先完成，缺少真机结果的功能保持待验收。
4. 性能使用同板 Release 基线，记录核亲和性、温度、时钟、参数、预热、逐批或逐次原始样本。
   区分吞吐、CPU 成本、批次平均和尾延迟；定时/串口/JTAG 观测开销须可解释。
5. 对有可比语义的应用负载与同板 Linux 比较；根据测得基线制定预算，再执行优化前后对照。
   不从 QEMU 数据、RAM 文件吞吐或微基准通过推出 SD/网络/整体高性能。
6. 更新 TODO 的精确切片与证据；未覆盖架构、失败分支和性能预算继续保留开放状态。

## 首批实施结果（2026-10-18）

- [x] ADR-0036 与当前路线已确立；README 和两份 TODO 的指定偏移已澄清。
- [x] 物理板套件入口已用旧实现断言失败、新实现完整通过验证，并保留 not_run/原始串口。
- [x] ARM64 fork 基础 FP/NEON 继承已通过 Pi users.frame 3/3；同最终镜像 mm 7/7。
- [x] 三架构 Debug 构建及相关 QEMU 共 152 个 case 通过。
- [ ] Release/Linux 同板性能基线、其余物理套件和 P0-3/4 继续推进；不由本批结果代替。

镜像身份、红绿对照与范围见 [本批验收记录](rpi3b-fork-validation.md)。

## 第二批实施结果（2026-10-18）

- [x] 修复 P0-3 的前置缺陷：try_lock 成功遗漏抢占计数，unlock 会错误消耗外层锁的保护。
  保护在 CAS 前建立，失败回滚，成功保持到解锁；VM 事务、日志和 IRQ 锁共用此修复。
- [x] 新增真实 scheduler_tick 回归，检查两种锁的成功/失败/嵌套计数，以及持外层锁时延后抢占；
  旧 ARM64 QEMU 为 3 个断言通过、2 个失败，新 Pi scheduler 17/17 通过。
- [x] 真机 runner 增加无需主机输入的 scheduler 套件，catalog 升至 v10。
- [ ] 第二批结束时 check_need_resched、IRQ/syscall 返回安全点、完整 on-CPU 交接和性能预算
  仍属于 P0-3；统一用户返回随后见第三批，不因锁保护修复而关闭其余工作。

详见 [本批验收记录](rpi3b-try-lock-validation.md)。

## 第三批实施结果（2026-10-18）

- [x] 统一用户返回在信号检查前消费安全的 need_resched 请求；不安全时保留请求，
  复用 bootstrap 保存/恢复、实际时间记账与自选路径，不在任意 unlock 内调度。
- [x] 新增持锁/状态/一次消费回归和关闭 timer 的真实用户寄存器交接探针；
  旧空实现分别断言失败，新 Pi 同一镜像 users.frame 4/4、scheduler 18/18、users.ipc 22/22。
- [x] 三架构 Debug 构建通过，ARM64/x64 QEMU 各 147/147；RV64 本轮矩阵为
  140 passed、1 个 5 秒超时、6 not_run。相同镜像隔离 users.exec 32/32 通过；
  原始超时/GDB 现场、首次 x64 探针错误和 Pi 回读失败均保留，不能记为一次三架构全绿。
- [ ] RV64 压力回收超时原因、其他内核抢占安全点、完整 on-CPU/迁移协议、
  长期负载和 Release/Linux 同板性能仍需后续批次；MOSS-017 保持开放。

详见 [本批验收记录](rpi3b-return-reschedule-validation.md)。

## 第四批实施结果（2026-10-18）

- [x] 用户返回无请求路径直接读取已取得线程的标志，跳过重复 current 查询；
  有请求时仍由调度函数重新检查安全条件，不更改请求消费与信号语义。
- [x] Pi Release 原候选及最终候选 users.frame 各 4/4；最终三架构 Debug 定向 QEMU
  各 44/44，定向 lint 1 TU 和格式检查通过。
- [x] 同板 PMU-OFF、相同用户态归档的九场景对照，按基线、原候选、最终候选、
  回切基线启动，各测两轮。raw getpid 从原候选约 0.973 µs 降至 0.894–0.902 µs；
  基线两次启动约 0.888–0.891 µs。fork/exec 回切存在漂移，不能归因全部差值。
- [ ] 两次候选启动的默认输入命令均截为同一前缀；独立恢复和后续采集成功不覆盖
  原超时。UART 输出期间的 IRQ 屏蔽、接收和调度交错需要单独定位，见 MOSS-018。
- [ ] Linux 同板对照、单次尾延迟、长期负载、其他安全点和完整 on-CPU 协议仍开放；
  第三批 RV64 users.exec 原超时也不由本批定向回归关闭。

详见 [Release 成本与原始证据](rpi3b-return-reschedule-performance.md)。

## 第五批文档纠偏（2026-10-18）

- [x] `CONTEXT.md` 的内核驻留、普通 POSIX/VM、VFS、pager、网络及 Process/Loader
  服务术语与 ADR-0036 一致；隔离服务角色的定义不表示相应能力已经实现。
- [x] `todo.md` 的两条强制迁移任务改为边界收敛与明确隔离契约，未将实现任务勾为完成。
- 本批仅修改文档，核对相对链接、术语和差异；不新增构建、QEMU 或真机运行证据。

## 第六批实施结果（2026-10-18）

- [x] 复现第四批的 Pi 输入截断并读取到 PL011 RX overrun；根因路径为普通 VFS
  控制台写沿用 syscall IRQ mask。本批在该 task-context 操作中开放 IRQ，
  完整/部分/失败写均恢复入口状态，复用现有用户复制与 UART TX guard。
- [x] 同用户归档的新镜像默认启动检查通过；输出期间输入的 getpid 和 exec
  各 3/3、空闲与长输出期间输入 13/13 通过，重放前后 RSR 为零。
- [x] 新增 IRQ 状态回归旧实现 17 passed、3 failed，新三 ISA 各 20/20；
  Pi Release VFS 12/12，物理 runner 增加 vfs，catalog v12；宿主 181/181。
- [ ] 首次七套件 QEMU 的 ARM64 rename、RV64 allocation_fault 原 5 秒超时保留；
  同镜像独立套件通过不关闭根因。旧启动另有 Loader 缺页后重启，仍待定位。
- [ ] 其他长 IRQ 屏蔽、持续全双工负载、量化输出成本、Linux 对照及完整调度交接
  继续开放，不因这个控制台路径修复关闭 MOSS-017/018。

详见 [本批验收记录](rpi3b-console-write-validation.md)。

## 第七批实施结果（2026-10-18）

- [x] 定位第六批 Loader 用户缺页的 ARM64 指令发布缺口：demand population
  晚于首次 dispatch 的本核 I-cache 失效。新增共享发布路径，在可执行 PTE 前
  清 D-cache 到 PoU 并广播 I-cache 失效，普通 demand 与 native domain 共用。
- [x] 同一物理 frame 重填与 CPU0/CPU1/回迁执行回归在旧 Pi 失败，新 Pi
  users.vm **10/10**、新断言 **14/14**；相同旧实现 QEMU 通过，不能代替真机。
  新生产镜像 Loader 重启和新 shell 存活 **50/50**。
- [x] 物理 runner 增加 users.vm，BCM fixture 的只读 MMIO 身份与隔离检查通过；
  catalog v13，宿主 **254 passed、1 skipped**，ARM64/x64 定向 QEMU 各 **88/88**。
- [x] 同板 Release、同用户归档两轮成本检查：raw getpid 约 0.893–0.897 µs，
  fork+exec+wait 约 9.71–9.72 ms，较本次旧镜像约高 0.6%；无回切和 Linux 对照，
  仅作成本参考。首次回读失败、基线启动检查误报和 UART 忙均保留独立记录。
- [ ] RV64 首轮 clone_allocation_rollback 压力释放超时保留；其他历史超时、
  长期负载、Linux 同板对照和完整调度/生命周期工作继续开放。
- [x] 第七批后续 P0-3 审计发现各核 timer 共享 tick_count_ 和 periodic_balance 的
  last_balance_time_ 普通字段；第九批已补 CPU0 拥有者及确定性红绿回归，见下文。
  第七批当时未修改这些路径，也没有据此解释上述超时。

详见 [本批验收记录](rpi3b-instruction-cache-validation.md)。

## 第八批实施结果（2026-10-18）

- [x] 修复 Pi host `--check` 对 prompt 后 supervisor 日志的误报；探针发送后
  的独立结果行及后续 prompt 完成往返，发送前残留结果不能作为新探针成功。
- [x] 八个真实 PTY 边界用例在旧实现为 3 failed、5 passed，新实现全部通过；
  原 Pi 失败响应逐字节回放也为旧超时、新通过。相关宿主 **260 passed、1 skipped**。
- [x] 当前普通镜像继续运行在 Pi 3B+，新 runner 的实际 UART 命令往返通过。
  原部署的 90 秒失败记录保持 failed；本批为主机判定修复，不关闭内核 RX/调度开放项。

详见 [本批验收记录](rpi3b-shell-check-validation.md)。

## 第九批实施结果（2026-10-18）

- [x] CPU0 独占全局 tick 计数和周期负载扫描，保持八个 CPU0 调度 tick 的既有策略；
  从核继续本地 CPU 时间、预算与抢占处理，不增加共享原子读改写或全局热路径锁。
- [x] catalog v14 新回归通过真实 continuation 迁移访问四核，验证扫描归属、
  第八 tick、负载迁移间隔及从核本地记账。最终同回归 Pi 旧实现 7 passed/4 failed，
  新 scheduler 19/19、新断言 11/11；首版 RR 测试误读 CFS 字段的失败也保留。
- [x] ARM64 Release 与三架构 Debug 构建、定向 lint 3 TU、宿主 260 passed/1 skipped；
  三架构默认四核五套相关 QEMU 各 59/59，ARM64 两核 scheduler 19/19。
- [ ] 额外 ARM64 十六核首轮为 9 passed、1 timeout、9 not_run，5 秒期限不变。
  现场各核等待 task_transition_lock_；相同镜像隔离重跑 19/19 不覆盖首次失败，
  锁竞争、长期负载和完整调度交接仍属 P0-3，不把它归因于本批两个字段。
- [ ] 原 idle 注释误称 NO_HZ_IDLE，实际周期 scheduler timer 保持全局 heap 非空；
  本批仅更正注释，未实现动态 tick、CPU 热插拔或负载策略调优。
- [x] 同板 Release、同探针/用户归档两版各两轮成本采集完成：raw getpid 两版均约
  0.897–0.904 µs，exec 旧 10.196–10.301 ms、新 10.279–10.288 ms；仅作局部成本参考。
  两次性能镜像启动的 prompt 被并发字符交错打散，原 90 秒检查失败保留，独立新往返后
  才采样。并发 TX 归 MOSS-018；无回切、Linux 或持续 SMP 性能结论。

详见 [本批验收记录](rpi3b-periodic-scan-validation.md)。
