# Moss 内核设计与实现审计报告及修复清单

> 原始审计：2026-09-05，源码基线：`d86077b258d5abcea6b8c02fb340421cd4aeb532`。
> 源码复核基线：2026-09-23，`abeba591`（当次未重跑 QEMU）。第 3.4～3.20 节保留此前实测及当时状态；后续实现与运行记录见第 3.21～3.101 节，源码与历史证据的对应关系见第 3.41 节。前一轮九预设运行见第 3.59～3.75 节。本文与 [todo.md](todo.md) 同步。
> ADR 迁移复核基线：2026-09-24，`ded02f6` 加后续实现。第 3.75 节以前的测试数值不自动覆盖新服务路径或 ADR 收敛改动；IPC 分界见 3.76，启动驱动边界见 3.77，优先级继承见 3.78，取消与服务死亡交错见 3.79，已认领请求的 deadline 见 3.80，reply/取消竞争见 3.81，执行域构造机制见 3.82，不可变代码版本见 3.83，多页代码范围见 3.84，可信版本长度见 3.85，优先级倒置时延见 3.86，代码批准实例撤销见 3.87，批准服务死亡后的权能存续见 3.88，真实审批服务与监督者交接见 3.89，普通原生域的用户态装载见 3.90，Reply capability 跨进程交接见 3.91，失败回滚见 3.92，Loader/Process Service 交接见 3.93，质量门禁参数长度见 3.94，Loader 启动参数见 3.95，静态 libc 镜像与 TLS 模板见 3.96，私有镜像封存见 3.97，启动文件与交接整合见 3.98，Loader 入站文件封存见 3.99，同步 IPC deadline 继承见 3.100，具名文件的不可变装载快照见 3.101，文件内容配额错误见 3.102，当前目标与进度另见 [todo.md 的 ADR 迁移清单](todo.md#adr-迁移)。
> 第 3.1～3.2 节保留原始运行证据；第 5～9 节未标新日期的“位置与事实”、地址和行号属于原始审计，不能当作当前仍然失败的运行结果。带日期的“工作区”指当时的验证状态，不表示当前仍未提交；当前状态以第 4 节及各项更新说明为准。

## 1. 当前结论

The [audit table](#4-问题总表与当前状态) tracks 32 items. As of 2026-12-31,
11 have met their original conditions and 21 remain open. The [capability
list](todo.md#current-verification) gives the corresponding implementation status.

[ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md) keeps scheduling,
VM, ordinary POSIX process and ELF execution, VFS and the initial storage and network
data paths in the kernel. Isolated services handle supervision, discovery and recovery.
The [roadmap](docs/kernel-roadmap.md) tracks durable storage, networking, consistent
authority across ordinary and managed paths, and remaining concurrency work.

[Catalog 139](#3166-pipe-read-spans-and-cpu-requirements-2026-12-31)
passed 3,552 functional cases, nine 257-step production boots and 315 serial
CTest entries across ARM64, RV64 and x64. The earlier RV64 Debug `users`
CTest timeout remains a separate result (§3.165). On catalog
128, three concurrent CTest entries timed out. Both affected
presets passed serially (§3.150). The explicit x64 SIMD exception test passed
on KVM and failed on TCG (§3.151). Six Debug and Release core stability runs
completed 1,293,200 cycles (§3.152). See §3.153 for BusyBox runs.
Catalog 129 completed another 1,995,700 core cycles (§3.156).
[Catalog 139](#3167-catalog-139-lifecycle-and-terminal-reports-2026-12-31)
passed 27,000 routine cycles across three CPU counts and another 1,633,400
cycles in six four-CPU stability runs.
The original cycle-28 stall still needs attribution. Current-image Pi 3B+ acceptance and same-board Linux comparisons
remain open.

### Historical scope of the September audit

Moss 已具备三架构真实启动、SMP、用户态与进程执行路径。后续提交 `f7768373` 建立了生产内核验证和函数基准；`83f5fa94` 实现了同 ISA 通用镜像、运行时硬件发现与独立 runner；`0a7f1d7c` 恢复了全部 9 个 CMake workflow 的 CTest 步骤。RISC-V 64/x64 不是启动桩，旧 x86 测试 ELF 装载失败和 initramfs fallback 也不再代表当前正常路径。

但“能启动、能完成一次 fork/exec/wait”仍不等于可靠的多架构研究内核：

1. **隔离缺陷尚未全部闭合。** 已修复内核映射 USER，并收紧三架构最终内核 W^X；syscall 0 原始 UART 指针旁路已删除，用户地址域/VMA 准入与跨 VMA 权限校验已补。`3461c749` 改为原生 TrapFrame、按 ISA 净化信号返回状态；3.20～3.34 补共享用户复制、受控 COW OOM、地址空间持有、软件 VM 事务和同步页租约。3.35～3.39 补三架构 TLB 失效、活动硬件 root 拥有权及首次 CPU 注册交错；3.40 已关闭原生信号帧/备用栈的恶意输入验收。共享 exec 的线程/root 协调、异步长期页 pin 和更多并发 VM 交错仍未闭合。
2. **部分基础修复已落地，但所有权验收未完成。** `e7fe8c91` 已验证 heap/PFA 对齐与释放、保留洞和多 bank 耗尽、当前布局及页表/元数据哨兵。`c895c876` 修复指针发布误删可达节点；伪 RCU 已删除，锁保护的拥有型容器已有持有读者、重入与双 CPU 交错测试。IRQ/驱动/IPC 复合生命周期、页引用并发及完整启动保留集合仍待完成。
3. **跨架构入口已统一，完整进程语义仍待补。** 三 ISA 用单一原生帧指针传递 syscall，fork 不再猜内核栈偏移，信号返回桩由各 ISA 汇编产生；3.24～3.26 已闭合当前单地址空间模型下的 brk、exec 事务和受支持静态 ELF LoadPlan。GP/条件码、基本信号往返、nanosleep 捕获信号中断、限定 SA_RESTART 重试、CPU-bound IRQ 返回投递、基本 STOP/CONT 交接、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 一致快照、进程组 wait 筛选和成员变更唤醒，以及 waitpid 停止/继续与信号致死状态报告通过，不代表全部 FP/TLS 继承、完整 POSIX job control、动态加载、共享 LOAD 页或共享地址空间 VM 并发已经可靠。
4. Exit returns to the bootstrap stack via `context_switch`. Later ARM64 Debug checks passed 1,000 cycles at 1, 4 and 16 CPUs (§3.125).
5. **测试已从基础语言检查升级为真实内核检查，覆盖仍有边界。** 3.75 的九预设 CTest 为 44/44，IPC 和启动驱动边界收敛后的两轮均为 53/53（3.76～3.77）；后者包含 Release 的三个 benchmark、ARM64 Debug console 登记探针，以及 ARM64/x64 的真实 IRQ/等待登记交错。默认用户套件包含 COW/OOM、恶意信号帧、部分用户复制故障、双 console 读者、管道与 nanosleep 信号中断、限定 SA_RESTART 重试、基本 STOP/CONT、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 更新的受控交错及忽略动作的待处理清理、进程组 wait 筛选和成员变更唤醒、waitpid 停止/继续与信号致死状态报告及 1,000 次生命周期；这不证明全部 uaccess 故障、确定性调度竞争或真机可靠性。

2026-09-24 的代码已经有进程局部 capability、同步控制 IPC、多页共享内存对象、用户态 supervisor、进程兼容服务、处理启动归档和 `/scratch` 的平坦文件/命名空间服务，以及由启动域工厂 capability 授权的原生域构造。独立 Code Authority Service 接受 supervisor 与受委托 Loader 的私有批准请求；Loader 可从不具名文件装载带有界启动参数的静态原生域，supervisor 可将进入当前恢复 scope 的域登记为兼容服务子进程。普通 shell 文件、POSIX `execve` 的 ELF 加载和启动设备仍依赖内核路径；POSIX 进程/信号仍有内核兼容路径。这些限定服务与机制不能视为 ADR-0015、0018、0024～0027 已完成。

## 2. 证据标准、范围与限制

### 2.1 如何阅读严重性和证据

| 标记 | 含义 |
| --- | --- |
| P0 | 破坏内核/用户隔离、基础内存所有权或关键入口契约；应作为后续功能工作的前置阻断项 |
| P1 | 破坏进程语义、跨架构可用性、并发安全、资源回收或测试可信度 |
| P2 | 能力表达、可维护性、可移植性和观测方面的问题；部分工作需提前配合 P0/P1 |
| 静态确认 | 已沿真实调用路径检查源码，可以指出违反的具体不变量；不等于已执行利用程序 |
| 运行复现 | 本次实际构建、测试或 QEMU 交互出现了对应现象 |
| 待验证风险 | 存在源码风险或定位线索，但尚未通过针对性实验确定触发条件或根因 |

P0 是本项目的实现优先级，不是 CVSS 评级。研究内核也需要隔离错误进程；这里不要求它立即具备生产操作系统的全部安全机制。

原审计行号指 `d86077b2`，初次更新说明中的符号和路径按 `0a7f1d7c` 核对；后续提交与各轮当时的工作区修复另标。请用“路径 + 符号 + 不变量”定位。第 3 节按日期记录已执行的验收，3.41 只做源码复核；不能把普通用例或旧报告外推成当前 HEAD 的全部验收通过。`[x]` 只关闭该行限定的子任务，`[ ]` 包括待实现、部分实现及待专项验收。

### 2.2 原审计方法与历次复核

以下是原审计和 2026-09-06 复核的方法记录，不表示 2026-09-23 重跑了对应构建或 QEMU：

- 优先使用 codebase-memory-mcp 的符号搜索、调用关系和源码片段，检查索引覆盖及引用路径；对汇编、链接脚本、部分解析范围和负向结论补充直接源码检查。
- 从启动到用户态、系统调用到缺页、fork/exec 到退出回收追踪实际路径，而非只看接口声明或 `todo.md`。
- 对已有六个 QEMU 构建目录执行增量构建和 CTest，并进行 ARM64/RISC-V 64 用户态交互；对重复执行停滞使用 QEMU 寄存器采样和 `llvm-addr2line` 定位。
- 对页权限、异常返回、RISC-V 64 PTE、PVH 和 RCU 契约参考官方资料。知识图谱覆盖是辅助信号，不是源码完整性证明。

2026-09-06 复核先比较 `d86077b2..0a7f1d7c`，再对相关符号、调用链和当时源码进行检查。知识图谱使用 Tier 2，初始 generation 为 `2026-09-06T10:43:22Z`；已检查证据路径覆盖，并直接读取汇编、链接脚本及部分解析范围。对于图谱未捕获的全限定 C++ 方法，使用直接源码确认。该轮没有重新执行全部历史故障实验；2026-09-23 的源码复核范围另见 3.41。

范围涵盖启动、AAL/HAL、物理与虚拟内存、页表与缺页、容器、调度、进程、信号、系统调用、ELF、VFS/pipe、定时器、IPC/驱动框架及测试入口。没有完成真实硬件验收、长时间 SMP 压力、所有错误注入、完整指令集状态覆盖或第三方库逐行审计。

### 2.3 当前架构判断

```text
各 ISA 启动汇编 / BootImpl
  → 早期页表、启动信息、物理页分配器、运行时堆
  → Kernel 初始化、计时器、中断、调度器
  → initramfs、VFS、/dev、初始进程
  → 用户态 trampoline → exec shell
  → 系统调用 / 异常 / IRQ
  → VM、VFS、信号、调度、wait/exit/回收
```

该图描述原审计时的主要内核路径。当前生产 initramfs 还包含 `/init.elf`、文件/命名空间、代码审批、Loader 和 Process Compatibility 服务：`moss-init` 在用户态启动并监护这些服务，`/scratch` 请求经 capability 控制 IPC 与共享内存对象处理。Loader 产生的受限原生域可由 supervisor 交给 Process Service 观察。内核 VFS、普通 ELF 加载、POSIX 进程和启动设备仍在特权域；因此现状是已有**有限隔离服务路径**的过渡架构，距离 ADR-0008～0033 的目标仍有明确缺口。

值得保留的基础包括 C++ 模块边界、架构封装、显式错误结果、现有 ELF/用户态闭环、调度器的红黑树实现以及 libfdt 的复用。主要设计改进应集中在少数深层接口：内存所有权、用户访问、陷阱现场、阻塞/唤醒和进程资源事务。

## 3. 验证记录：历史故障与当前基线

### 3.1 原审计环境与构建（2026-09-05，历史）

本机工具：Homebrew Clang `23.1.0`，QEMU `11.1.1`，项目虚拟环境 Python `3.14`。命令通过 `uv run --frozen` 使用现有项目环境。

对以下每个预设执行：

```sh
uv run --frozen cmake --build build/<preset> --parallel 4
uv run --frozen ctest --test-dir build/<preset> --output-on-failure
```

| 预设 | 增量构建 | CTest | 实际意义 |
| --- | --- | --- | --- |
| arm64-qemu-debug | 退出 0，ninja 无工作 | 通过，约 0.70 s | 独立基础测试可运行 |
| arm64-qemu-release | 退出 0，ninja 无工作 | 通过，约 1.11 s | 同上 |
| riscv64-qemu-debug | 退出 0，ninja 无工作 | 通过，约 0.59 s | 同上，不代表进程/信号正确 |
| riscv64-qemu-release | 退出 0，ninja 无工作 | 通过，约 1.29 s | 同上 |
| x64-qemu-debug | 退出 0，ninja 无工作 | 失败，ctest 退出 8 | QEMU 拒绝测试 ELF |
| x64-qemu-release | 退出 0，ninja 无工作 | 失败，ctest 退出 8 | 同上 |

这六次构建是**已有产物的增量检查，不是清空目录后的完整重建**。不能据此宣称全新机器配置、依赖下载和完整编译矩阵均已验证。CTest 日志位于对应构建目录的 `Testing/Temporary/LastTest.log`，后续运行会覆盖。

整理报告期间，工作区另外出现了 lint/格式化脚本、Python 依赖及说明文档的并行改动；本次没有修改或回退它们。上述运行结果对应审计时的配置与源码基线，不自动覆盖这些后续工具配置变更。最终检查时未发现本文引用的内核源码有并行修改。

x64 两个测试的装载错误：

```text
Error loading uncompressed kernel without PVH ELF Note
```

### 3.2 原审计内核交互（2026-09-05，历史）

基础启动命令形式：

```sh
uv run --frozen qemu.py \
  --config build/arm64-qemu-debug/qemu_config.json \
  --timeout 20 --smp 1
```

替换配置路径测试其他架构；进入 shell 后输入程序名。脚本达到观察期限而返回 `124` 是本次主动终止方式，不能单独作为内核失败证据，应看此前是否达到目标检查点。

| 场景 | 观察结果 | 结论边界 |
| --- | --- | --- |
| ARM64 debug，SMP 1 | shell → hello → shell 成功 | 一次完整基本生命周期可运行 |
| ARM64 debug，SMP 4 / GICv2 | 同上 | 多核启动及一次交互可运行，不证明迁移竞争正确 |
| ARM64 debug，SMP 16 / GICv3 | 同上 | GICv3 配置的基本路径可运行 |
| ARM64 debug / release，signal_test | basic、nested、mask、altstack、ignore 报告通过；SIGCHLD 为 SKIP | 只覆盖正常形状；不能称完整信号验收 |
| RISC-V 64 debug，hello | hello 输出后非法指令，PID 1 被终止，无新提示符 | 退出/调度路径未闭环 |
| RISC-V 64 debug，signal_test | 第一个 basic 测试出现 load access fault | 信号路径无法工作 |
| x64 debug，正常内核 | initramfs magic 错误，0 个条目，shell 不存在，PID 1 退出 | 正常内核能进入初始化，但用户态启动失败 |
| ARM64 debug，连续 hello | 两次均在第 28 个 hello 输出后不再返回提示符 | 明确的重复执行可靠性缺陷，根因仍需专项验证 |

RISC-V 64 信号故障摘录：

```text
scause=0x5 sepc=0x802195d4 stval=0x116
```

`sepc` 在本次 debug ELF 中解析为 `setup_sigframe()`，`src/process/src/signal.cpp:136`，正在读取陷阱帧。随后还出现 `scause=0x2`，PC 对应 `g_idle_tasks` 数据符号附近。单独运行 hello 时也出现非法指令，PC 为 `0x803dabbe`。这些地址只适用于此次构建。

ARM64 重复执行实验在首个提示符后等待约 0.5 s 再发命令，此后按提示符逐次发送，避免启动阶段串口输入被清空。计划发送 90 次，实际发送 28 次，取得 28 次 hello 输出和 28 个总提示符；总提示符包含最初的 shell 提示符，因此缺少第 28 次执行完成后的提示符。两个独立观察期限分别为 20 s 和 12 s，均停在该位置。

停滞后读取 QEMU monitor 寄存器：

```text
PC  = 0x4022bd98
X30 = 0x4022bd6c
SP  = 0x40249a40
PSTATE: EL1h
```

PC 解析为 `src/aal/src/arch.cppm:143` 的 `cpu_idle_once()`；X30 解析到 `src/process/src/process-scheduler.cppm:2139` 的 `schedule_after_exit()`。这证明采样时停在退出后的空闲调度路径，**尚未证明是哪一个父进程状态、队列、计时器或对象生命周期错误导致无任务可运行**。尤其不能把“第 28 次”直接解释为 RCU 回调池或堆容量阈值。

### 3.3 实施前的复核证据（2026-09-06，0a7f1d7c）

本轮重新运行 `uv run pytest -q scripts/tests`：**102 passed in 30.91s**。这覆盖宿主工具、协议和构建回归，不是 102 项内核子系统验收。

已读取现有 `build/<preset>/workflow-ctest.log`、CTest 的 `Testing/Temporary/LastTest.log` 和其结果报告；本轮文档更新未重新启动这六个 QEMU workflow：

| 预设 | workflow CTest 结果 | 日志中的总时长 |
| --- | --- | --- |
| arm64-debug | functional / framework：2/2 通过 | 14.45 s |
| riscv64-debug | functional / framework：2/2 通过 | 15.15 s |
| x64-debug | functional / framework：2/2 通过 | 16.18 s |
| arm64-release | functional / framework / benchmark：3/3 通过 | 18.09 s |
| riscv64-release | functional / framework / benchmark：3/3 通过 | 16.73 s |
| x64-release | functional / framework / benchmark：3/3 通过 | 18.23 s |

本次复核到的结果报告如下，目录为 `build/<preset>/validation/<ID>/results.json`；它们是保留的运行记录，不是本轮重新执行的结果。各报告均 finalized，guest 的 expected/observed 一致；故意失败自检的 case 仍保留 failed/error/not_run，不伪装成普通 case 通过。

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788691226372005000 | 1788691228631333000 | — |
| riscv64-debug | 1788691163475287000 | 1788691166023132000 | — |
| x64-debug | 1788691183675696000 | 1788691186651464000 | — |
| arm64-release | 1788691294814863000 | 1788691296162780000 | 1788691307751560000 |
| riscv64-release | 1788691231717949000 | 1788691234013457000 | 1788691245874994000 |
| x64-release | 1788691253466864000 | 1788691255947137000 | 1788691268354819000 |

原始报告是 ignored 构建产物，清理后可能不再存在；上表保留本次查验位置。修复后应生成新记录，而不是覆盖旧记录或修改其 provenance。

9 个 workflow 均注册 configure → build → test；RelWithDebInfo 的三项只有预设匹配检查，没有本次完整运行证据。独立 configure/build 不要求 QEMU，只有测试阶段通过 runner 执行 QEMU。当前命令为：

```sh
uv run cmake --workflow --preset arm64-debug
uv run ctest --preset arm64-debug-test
uv run qemu.py --manifest build/arm64-debug/moss-artifacts.json
```

`src/test/CMakeLists.txt` 复用生产内核模块；该提交的功能 catalog 是 resources/mm/vfs/users，共 7 个用例。`src/userspace/validation.c` 实际执行一次 fork → exec child → exit(37) → wait → 拒绝重复 reap。框架自检有真实断言失败、panic、timeout、未运行后续 case 和堆边界检查；`scripts/kernel_validation.py` 用完整 `@@MOSS` 记录判定并由宿主回收 QEMU，不再采用旧模拟器退出设备编码。

这不是信号、COW 权限、坏用户指针、失败回滚、保留页耗尽或 1,000 次资源压力的替代测试。`signal_test.c` 仍可输出 SIGCHLD SKIP，且不属于默认功能 catalog。

[通用启动验收记录](docs/generic-boot-acceptance.md) 另有无 QEMU 构建、三架构正常 shell、同镜像 ARM64 GICv3/合成 raspi4b、RV64 无 Sstc、x86 q35/pc 的历史验收证据；本次仅复核记录，不声称重新执行真机或这些附加配置。保存报告中的 revision/dirty/hash 按实际运行时保留，不能改写成新提交版本。第 3.1～3.2 节旧 `*-qemu-*`/`--config` 命令仅供历史追溯，不能再用于当前构建。

### 3.4 基础堆与 CPU 就绪修复（2026-09-06，工作区）

修复与测试复用生产模块，未增加堆容量、QEMU 内核依赖或替代分配器：

- [x] `RuntimeHeapAllocator` 对齐返回地址，头部记录原块和请求大小；拆分保留 16 字节粒度，释放收回对齐填充。拒绝零/非二次幂对齐、超大尺寸、越界/内部地址、错误大小及重复释放；零大小的 free 仍表示已有 unsized-delete 契约。
- [x] 先按预留区容量检查再取整/相加；初始化不再向下对齐而借用未拥有空间。扩容、分配、释放及统计共用锁，内部扩容不递归加锁。删除未使用的 shrink 声明、假映射/归还 PFA 页面路径和未声明的空 debug 验证。
- [x] 新增 `heap` 功能套件：alignment、invalid_requests、release_contract、reuse、exhaustion。覆盖 1～4096 的若干二次幂对齐、极值请求、4,096 次混合分配/释放（seed `0x5eed`）、全缓冲区模式、非重叠和计数恢复；以 64 KiB 块耗尽预留堆，检查独立 PFA 页哨兵及 free-page 计数不变，释放后复用合并的 1 MiB 块。
- [x] 真实回归先红后绿：旧分配器的 `--workload heap` 在 ARM64 报 alignment 断言失败（11 pass / 1 fail），报告 `build/arm64-debug/validation/1788692989477573000/results.json`；修复后同入口通过，再执行下面六配置矩阵。当前默认功能共 5 个套件、12 个用例。
- [x] 修复验证中暴露的 SMP 就绪误报：ARM64 `wait_for_cpu_state` 用硬件计时器代替循环次数；三个 ISA 的 `wait_for_all_cpus_active` 收敛到 `boot.cpp`，只等待从核实际发布的 online 位，不把主核写入的 Active 当作完成；调度器初始化在 CPU 缺失超时后返回错误。

SMP 原失败：堆修复后的第一次并行 Debug CTest 中，ARM64 的 heap guest 在开始用例前上报 `online_mask=work_mask=7`，而请求 4 CPU；runner 正确报 infrastructure error。原始报告 `build/arm64-debug/validation/1788693766207790000/results.json` 保留，不能被一次重跑通过抹去。修复后重新构建、执行六配置 CTest，并让 ARM64 四核 heap 连续运行 10 次（`build/arm64-debug/smp-ready-repeat.log`），均通过；额外 GICv3 16 核 heap 报告为 `1788694151491872000`。这不等于已覆盖全部 CPU 启动失败注入或调度交错。

命令：对表中每个 preset 执行 `uv run cmake --build --preset <preset> -j4` 和 `uv run ctest --preset <preset>-test --output-on-failure`；Release CTest 串行执行，避免基准 guest 互相竞争。日志分别为 `build/<preset>/smp-ready-build.log`、`smp-ready-ctest.log`；全部 15 个 CTest 入口通过。报告路径仍为 `build/<preset>/validation/<ID>/results.json`，报告中的 revision 是改写前的历史值（当前对应提交为 `0a7f1d7c`），dirty 为 true，镜像 hash 和工具版本保留在报告中。

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788694074154549000 | 1788694077820841000 | — |
| riscv64-debug | 1788694075453235000 | 1788694079547809000 | — |
| x64-debug | 1788694076553963000 | 1788694080593837000 | — |
| arm64-release | 1788694154176555000 | 1788694156140490000 | 1788694167811780000 |
| riscv64-release | 1788694170383590000 | 1788694172571935000 | 1788694184478034000 |
| x64-release | 1788694187347547000 | 1788694190433892000 | 1788694202800013000 |

宿主 `uv run pytest -q scripts/tests`：102 passed（38.00 s）；Ruff、受改 C++ 的 clang-format dry-run 和 `git diff --check` 通过。仍未完成页表/PFA 元数据的专项哨兵及全布局不重叠检查、所有保留区耗尽、PFA 错误 order、分配器 SMP 确定性交错、真实硬件或 RelWithDebInfo 验收。因此这里只关闭已验收子项，004/005/013/028/032 整项保持未完成。

### 3.5 PFA 分配归属与固件边界（2026-09-06，工作区）

以下接续 3.4 的历史结果，修复共享分配器及真实启动路径，没有把硬件夹具加入内核或 CMake：

- [x] 复用每页 flags 记录分配头和原 order，不增加 PageMetadata 大小；每个分配页的引用初始化为 1。释放先完整校验地址、头/order、范围、每页标志和共享引用，再修改任何页或自由链。错误 order、内部地址、重复释放明确失败；存在共享尾页引用时返回 PageInUse，失败保持整个分配不变。统计在同一锁内取快照。
- [x] `pfa.release_contract` 遍历 order 0～MAX_ORDER，检查对齐、完整页计数、每页引用、错误释放不改变原数据及状态；`pfa.exhaustion` 按大到小 order 耗尽所管理区域，核对每块属于固件 RAM、不重叠 kernel/initrd/reserved 或其他分配，写验每页首尾模式、保持 initrd 校验和，逆序释放后恢复计数并复用最大 order。
- [x] 初始化验证表容量、RAM/保留区加法溢出；有效保留区末端 UINT64_MAX 必须先裁剪至可用 RAM 再向上取整，不能回绕到零地址安放元数据。RV64 的 PFA/heap 失败和 x86 的 heap 失败不再只告警后继续启动。
- [x] 独立 `scripts/check_pfa_firmware.py` 使用原有 runner 和 dtc 工具修改实际 DTB。ARM64 每配置 4 项，RV64 每配置 5 项，Debug/Release 共 18 项检查；同一次检查的镜像 SHA-256 保持不变。覆盖相交/非对齐保留洞、RV64 非对齐 RAM 起止与两 bank 间洞、覆盖全部可用内存的有效极值保留区、区间回绕、保留表容量溢出。正向检查必须核对 guest ready 的 RAM 大小，不能仅凭测试通过断言夹具生效。

先红后绿证据：旧 PFA 允许 order 2 分配按 order 0 释放，`build/arm64-debug/validation/1788694541105235000/results.json` 中契约断言失败；保留区取整修复前，`build/arm64-debug/pfa-firmware/1788695494578572000/reserved_end_max/results.json` 为 startup_timeout，没有应有的内存初始化失败诊断。修复后以上入口及下面矩阵通过。负向固件 guest 的原始报告仍为 error；检查脚本要求失败阶段诊断准确且没有 ready，绝不将未运行改写为内核测试通过。ARM64 失败后的 panic 关机路径还会触发异常，未在本节修复。

命令：`uv run cmake --build --preset <preset> -j4`、`uv run ctest --preset <preset>-test --output-on-failure`。构建日志为 `build/<preset>/pfa-firmware-build.log`，CTest 日志为 `pfa-final-ctest.log`；15 个 CTest 入口全部通过。默认功能当前为 resources/mm/pfa/heap/vfs/users 六套件、14 用例。报告保留改写前的 revision（当前对应提交为 `0a7f1d7c`）、dirty=true 及实际 hash，路径为 `build/<preset>/validation/<ID>/results.json`：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788696137021848000 | 1788696144046044000 | — |
| riscv64-debug | 1788696156600819000 | 1788696164022112000 | — |
| x64-debug | 1788696176947198000 | 1788696184039990000 | — |
| arm64-release | 1788696274818062000 | 1788696279255332000 | 1788696290823541000 |
| riscv64-release | 1788696293475764000 | 1788696298257648000 | 1788696310262940000 |
| x64-release | 1788696314241398000 | 1788696319728458000 | 1788696332465375000 |

固件命令：`uv run scripts/check_pfa_firmware.py --manifest build/<preset>/moss-artifacts.json`。结果为 `build/<preset>/pfa-firmware/<ID>/<case>/results.json`；arm64-debug `1788696135083326000`、riscv64-debug `1788696151466299000`、arm64-release `1788696335929927000`、riscv64-release `1788696351084913000`。ARM64 QEMU loader 会重建 `/memory`，所以此脚本明确拒绝 ARM64 ram_hole 夹具，只在 RV64 核验真实 RAM bank 输入；原理见 [QEMU arm_load_dtb](https://github.com/qemu/qemu/blob/master/hw/arm/boot.c)。早期未核对 RAM 大小的 ARM64 “ram_hole 通过”不作为证据。

宿主 pytest：102 passed（38.76 s）；脚本 Ruff 和 `git diff --check` 通过。该轮未验证全布局和页表/PFA 元数据哨兵；当时 PFA 只管理包含 kernel_end 的一个 bank，RV64 两 bank 测试核对管理容量低于首 bank 的 512 MiB，不能据此宣称联合管理（后续扩展见 3.6）。页引用增减本身的并发/下溢、完整 COW 生命周期、x86 PVH 非法表、真实硬件及 RelWithDebInfo 仍待完成。MOSS-013 的所列对齐/释放/耗尽专项验收通过，修复尚未提交；005/028 等整项不关闭。

### 3.6 多 RAM bank 分配（2026-09-06，工作区）

- [x] 共享 PFA 不再在找到包含 kernel_end 的 bank 后停止：排序固件区域，拒绝重叠 usable 条目，先合并相邻条目再向内页对齐；保留实际物理洞。继续复用 MemoryRegion 链与 buddy 自由链，没有新增架构分支、板名选择或分配器接口。
- [x] 元数据按物理 PFN 跨度索引，必须完整放在一个真实且未保留的 RAM 区域；首 bank 无空间时继续查找后续 bank。元数据自身单独从自由页中排除，其前方未保留空间不再跟着整段丢弃；无可用页明确失败。
- [x] 加强 `check_pfa_firmware.py`：正向多 bank 夹具同时验证实际 RAM 大小、管理容量和真实分配至耗尽。RV64 新增乱序 8 段 RAM、首 bank 全保留而元数据放到后续 bank、非页对齐相邻段、9 段 RAM 容量溢出检查；ARM64 仍只执行其 loader 不重写的 4 个保留区夹具。

根因回归：仅将原 ram_hole 的容量断言改为应利用其余 bank 后，命令 `uv run scripts/check_pfa_firmware.py --manifest build/riscv64-debug/moss-artifacts.json --case ram_hole` 在原实现失败。固件报告 2,147,373,047 字节，PFA 仅管理 127,335 页；报告 `build/riscv64-debug/pfa-firmware/1788696910064555000/ram_hole/results.json` 保留，guest 的局部 PFA 套件虽通过，宿主容量断言仍正确失败。修复后同形状 DTB 管理 518,966 页，两个 bank 的分配/释放和洞检查均通过；乱序 8 段管理 518,963 页，首 bank 全保留的后续元数据布局管理 391,131 页。

同时修正一个测试假设：kernel_end 是排他末端，不保证它是保留页。元数据移到别处后，该地址可能已合法分配给运行中的对象，测试不可盲目释放它。原断言失败报告 `build/riscv64-debug/pfa-firmware/1788697163577302000/unaligned_reserved/results.json` 保留；现在用 kernel_end 前的最后一个内核页验证拒绝释放，并让耗尽测试按固件 RAM 的并集检查跨相邻条目的块，不把相邻条目误判成物理洞。

最终重新构建三架构 Debug/Release、执行全部 15 个 CTest 入口，全部通过；报告镜像 hash 已逐项与当前产物核对。命令与 3.5 相同，日志换为 `build/<preset>/pfa-banks-{build,ctest}.log`，报告路径仍为 `build/<preset>/validation/<ID>/results.json`：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788697295243791000 | 1788697301095081000 | — |
| riscv64-debug | 1788697313646863000 | 1788697320813879000 | — |
| x64-debug | 1788697333684843000 | 1788697340440754000 | — |
| arm64-release | 1788697342860846000 | 1788697347048032000 | 1788697358726459000 |
| riscv64-release | 1788697361286381000 | 1788697366014494000 | 1788697377879375000 |
| x64-release | 1788697380684124000 | 1788697385839136000 | 1788697398387624000 |

同镜像固件检查共 26 项（每模式 ARM64 4、RV64 9），全部满足预期；负向条目仍保留 error/no-ready 和对应启动错误，未当作已运行通过。目录 `build/<preset>/pfa-firmware/<ID>/`：arm64-debug `1788697353153873000`、riscv64-debug `1788697239915258000`、arm64-release `1788697401600645000`、riscv64-release `1788697416149442000`。`uv run pytest -q scripts/tests` 为 **102 passed in 34.72s**，Ruff、受改 C++ 的 clang-format dry-run 和 `git diff --check` 通过。

剩余边界：仍只支持低于 4 GiB 的物理映射；稠密元数据包含洞的索引，当前最多约 16 MiB，稀疏/高地址 RAM 后续改为分 bank 元数据。kernel_end 以下继续整体保留，因为 PVH 低地址启动参数和 AP trampoline 等尚未完全进入显式保留集合；不能冒充精确回收所有启动 RAM。全布局/页表与元数据哨兵、页引用并发、PVH 异常内存表、真机和 RelWithDebInfo 仍待完成，MOSS-004/005 整项不关闭。

### 3.7 堆、页表与 PFA 元数据所有权（2026-09-06，工作区）

- [x] 复用 PFA 统计快照补充真实 metadata_start/metadata_size，保持 PageMetadata 私有；启动输出堆、链接页表区和元数据的实际地址/大小。PFA 初始化在任何元数据/自由链写入前比较 BSS、heap、pagetable 和 kernel_end 的顺序，重叠布局明确拒绝。
- [x] `LayoutSnapshot` 复用当前页表访问接口与 MMU 层级信息，检查并记录内核低/高映射、当前用户地址空间的表树，以及整个 early table pool 和链接页表预留区。表页必须属于 RAM、与 heap/metadata 分离；动态表页必须有 PFA 引用。重复共享表去重，超过 128 张表明确断言失败，不静默截断。
- [x] heap 耗尽测试持有并填充 4/64/256 KiB 块，逐次检查真实元数据及页表校验和，再执行完整预留堆耗尽/释放检查；PFA 耗尽逐块排除元数据和已记录页表，释放后复核元数据和表内容恢复。两者仍是现有套件中的用例，不增加平行分配器或测试专用内核实现。

先红后绿：新增 `uv run scripts/check_heap_layout.py --manifest build/arm64-debug/moss-artifacts.json`，复用 Ninja 的实际链接命令，仅把临时镜像 `_heap_end_addr` 定义为 `_kernel_end_addr+4096`。修复前符号表显示真实 heap_end 为 `0xa3f000`，pagetable 为 `0xa3f000..0xa4f000`，却向运行时声明 heap_end_addr=`0xa50000`。旧 heap 套件仍报告通过，宿主的“必须启动拒绝”断言正确失败，原始报告 `build/arm64-debug/heap-layout-pw4fqpo1/report/results.json` 保留。这证明只比较 heap 自报边界和单个远端 PFA 哨兵，不能排除堆与相邻所有权区域重叠。新共享启动检查在 ready 之前报告 `PFA: invalid linker memory layout` 和内存初始化失败。

该脚本只生成临时 ELF/bin、派生 manifest 和报告，验证原镜像 hash 未变，不修改源码、默认产物或 CMake 配置。负向 guest 仍记录 error（ARM64 panic、RV64 提前退出、x86 halt 后 startup_timeout）；脚本要求准确的布局错误和没有 ready，不能只凭超时判定成功。

最终重建三架构 Debug/Release 并执行各自 CTest，全部 15 个入口通过；报告镜像 hash 已与当前产物逐一核对，默认仍为 6 套件/14 用例。日志 `build/<preset>/layout-build.log`、`layout-ctest.log`；报告路径为 `build/<preset>/validation/<ID>/results.json`：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788698806689573000 | 1788698814284499000 | — |
| riscv64-debug | 1788698826905793000 | 1788698834196268000 | — |
| x64-debug | 1788698847245567000 | 1788698854693428000 | — |
| arm64-release | 1788698999637122000 | 1788699005387653000 | 1788699018976215000 |
| riscv64-release | 1788699024688094000 | 1788699033076453000 | 1788699045819398000 |
| x64-release | 1788699049843855000 | 1788699055676250000 | 1788699068170407000 |

当前 Debug 真实布局（全部地址为物理/恒等映射地址）：

| ISA | heap 起止 | 链接页表区起止 | PFA 元数据起始 / 字节数 |
| --- | --- | --- | --- |
| ARM64 | 0x40440000..0x40c40000 | 0x40c40000..0x40c50000 | 0x40c50000 / 8,339,456 |
| RV64 | 0x80497000..0x80c97000 | 0x80c97000..0x80ca7000 | 0x80ca7000 / 8,339,456 |
| x64 | 0x003ba000..0x00bba000 | 0x00bba000..0x00bca000 | 0x00bca000 / 8,343,552 |

early table pool 位于 BSS，与表中链接预留区分开；动态用户页表由 PFA 拥有，不应假定所有表页都在链接预留区。测试从实际根表递归发现它们并逐页核对，而非仅检查上表三个区间。

26 项同镜像固件检查全部符合预期，目录 `build/<preset>/pfa-firmware/<ID>/`：arm64-debug `1788698867301499000`、riscv64-debug `1788698884809182000`、arm64-release `1788698957764323000`、riscv64-release `1788698974637652000`。其中多 bank、后续 bank 元数据布局也执行了新增校验和检查。

6 项坏布局拒绝检查全部符合预期，报告为 `build/<preset>/<目录>/report/results.json`：arm64-debug `heap-layout-84e7bjam`、riscv64-debug `heap-layout-v8n77vyl`、x64-debug `heap-layout-olg3r29b`、arm64-release `heap-layout-bafzsfis`、riscv64-release `heap-layout-uh7v9kx8`、x64-release `heap-layout-kbb90upr`。宿主 pytest **102 passed in 37.84s**；Ruff、受改 C++ 的 clang-format dry-run 和 `git diff --check` 通过。

默认 RV64 为 Sv48；另以同一镜像执行 `uv run scripts/kernel_validation.py run --manifest build/<preset>/moss-artifacts.json --cpu rv64,sv48=false --workload heap --workload pfa`。Debug 报告 `1788699127367993000`、Release 报告 `1788699133296375000` 的两套件均通过，原始串口明确为 `MMU mode: Sv39 (3-level page table)`，镜像 hash 与对应默认配置一致；覆盖三层与四层页表遍历。

范围限制：覆盖当前启动/单 worker 工作负载下的所有活动页表树、early pool、链接页表区及元数据，不外推到多进程创建/销毁交错或页引用 SMP 生命周期。kernel_end 以下精确保留/回收仍属 MOSS-005，不能因本节边界检查通过而关闭。

### 3.8 发布指针不等于放弃节点所有权（2026-09-06，工作区）

这是 MOSS-006 的第一步，不是并发容器验收完成。生产修改集中在现有 `containers.cppm`：删除自动析构旧指针的 RcuPtr，head/next 复用 AtomicPtr；push_front 发布新 head 时保留仍经 next 可达的旧 head，remove 只有在摘除后才由链表显式安排删除。clear 沿用显式摘除和删除；未增加定时 drain、扩大回调池或添加兼容指针包装。

真实红例命令：`uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload containers`。在未改生产模块的 `e7fe8c91` 上，仅增加验证入口，插入 A/B/C 后执行已有回收入口，串口记录 `2 reachable values destroyed after insertion`，assertion failed。报告 `build/arm64-debug/validation/1788699891158090000/results.json`；重复运行 `1788699918870233000` 同样失败。只增加 RcuReadLock 后，`1788699939492883000` 仍失败，证明读深度/屏障没有阻止该回收。编译失败后误启动旧 catalog 的 `1788699873602934000` 是基础设施错误，不计作缺陷复现。

改用 AtomicPtr 后原用例通过，报告 `1788700317254909000`。新增的 `containers` 套件包含三项真实用例：

- `ownership`：A/B/C 插入后仍全部可达且无析构，销毁恰好析构三个对象。
- `release_reuse`：1,024 次插入不析构可达值；分别删除尾/中/头节点并检查其余数据；clear 超过原 512 个回调槽，再插入/销毁仍正确。
- `map_ownership`：强制所有 key 落入一个 bucket，使用真实 unique_ptr 拥有对象；插入、同 key 替换、重复 remove 和清空按对象计数恰好析构。

每项验证实际 heap allocated_bytes 恢复。扩展检查初次暴露全局计数基线差异：`1788700641829247000` 开始已有 4 个待处理回调，heap 从 105,744 降至 105,360 字节，不能将这 384 字节算作本用例资源。将测试开始前已摘除节点的回收放在计数基线之前后，三项通过（`1788700698067821000`）。这只在单 worker 测试环境清理旧状态，不是给生产代码增加回收循环；临时诊断已删除。

最终重建三架构 Debug/Release；六配置的 functional（各 7 套件/17 用例）及 framework 全部通过，报告已 finalized，镜像 hash 均与当前产物核对一致。全部 CTest 入口为 **14/15 通过**，不是全绿：x64 Release 的 benchmark 因一次时钟校准拒绝失败，详情见下。日志 `build/<preset>/containers-{build,ctest}.log`，原始报告 `build/<preset>/validation/<ID>/results.json`：

| 预设 | functional ID | framework ID | benchmark ID / 结果 |
| --- | --- | --- | --- |
| arm64-debug | 1788700799828016000 | 1788700808754441000 | — |
| riscv64-debug | 1788700834423828000 | 1788700843243004000 | — |
| x64-debug | 1788700867108318000 | 1788700875456561000 | — |
| arm64-release | 1788700916125328000 | 1788700921062133000 | 1788700932786773000 / passed |
| riscv64-release | 1788700935553499000 | 1788700942985985000 | 1788700954978055000 / passed |
| x64-release | 1788700958018677000 | 1788700964124686000 | 1788700976895209000 / error |

宿主 `uv run pytest -q scripts/tests`：**102 passed in 41.47s**；Ruff、clang-format dry-run 及 `git diff --check` 通过。本轮没有重跑上一节的 26 项固件/6 项坏布局输入矩阵，不将旧镜像 hash 当作新镜像验收。

x64 Release 的 bench.allocate 在准备阶段发出 `clock frequency=0, source=invalid` 和 `reason=invalid_clock`，其余四个函数基准通过。沿调用路径确认拒绝来自测试镜像 `discover_clock()`，该 x86 路径自行读取 CPUID 或用 PIT 取样，不读取启动期 HAL 的 frequency 值；不能把这个 0 直接断言为运行时定时器频率为 0，也未证明由本次容器修改导致。该函数有样本区间、三样本离散度、计数器单调性/频率范围等拒绝分支，当前失败记录未保留具体分支和原始校准样本，根因仍待定位（028/029/032）。

保持相同 x64 Release 镜像 SHA-256 `ede1df1622754bd56e2de29294eabbc2e02562a8a57d836f37d9e962aab23517`，串行运行上述 runner 加 `--workload bench.allocate` 共 10 次，均通过；这不改写原失败，也不视作已修复。报告 ID：1788701026818659000、1788701028048282000、1788701029450754000、1788701030695773000、1788701031932169000、1788701033090776000、1788701034119988000、1788701035108861000、1788701036073295000、1788701037006896000。后续应先让拒绝保留准确诊断，再用同镜像重复或受控计时扰动复现，不能增加重试到成功或放松有效性阈值。

尚未关闭的真实契约：回调队列没有宽限期，池满会主动执行；RcuReadLock 不固定 CPU/禁止抢占；find/find_if 可返回已退出借用期的裸指针；list 的多写者 remove 仍无完整串行化。下一步必须迁移拥有型锁容器与 scoped borrowing，并覆盖 AddressSpace/VMA、Process/线程/子进程表、WaitQueue、IRQ 描述符、DeviceManager 和两类 IPC 管理器。已有读者持有对象及确定性并发增删查仍需红绿对照，不能以本节单 worker 结果关闭 MOSS-006/A4。

### 3.9 拥有型锁容器、真实双 CPU 交错与从核 MMU（2026-09-06，工作区）

接续 `c895c876`，生产容器改为复用现有 IrqSpinLock 的 LockedList/LockedHashMap；删除 RcuReadLock、回调队列/池和 RCU 容器，不保留同名兼容层。节点由容器拥有，查找返回 Optional 值副本；共享对象使用现有 shared_ptr 保持查找后的生命周期。发布、查找、摘除在锁内，节点析构在锁外；scoped for_each/update_if 不允许阻塞、重入或外逸引用，可能重入的调用者使用锁外 for_each_snapshot。快照为 O(n) 临时复制，不引入新的回收框架。

已迁移 VMA/线程/子进程列表、ProcessManager、WaitQueue、IRQ 表、DeviceManager 和两个 IPC 管理器。VMA 重叠检查与插入合并为 push_front_unless；栈增长使用 update_if，brk 后续在 3.24 改为 update_if_unless，使目标选择、冲突检查、驻留页撤销和端点更新共享一次加锁。Process、IRQ 描述符、IPC 对象及嵌套进程列表使用拥有型查找，get_or_insert 保留并发创建的唯一赢家，extract 认领一次摘除。退出进程的引用转交 per-CPU scheduler 状态，返回活跃 bootstrap 栈后再释放，避免释放仍在执行的内核栈；成功 exec 放弃旧 syscall 栈前释放局部引用。

持有读者红例：`uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload containers`。在旧生产容器中持有 RcuReadLock，find 后删除并处理回调，仍出现 `1 values destroyed before reader release`；报告 `1788701992102814000`、重复 `1788702034245676000`。仅把裸借用改成 shared_ptr 值副本的探针 `1788702074071464000` 通过，证明旧 read guard 不保留对象；探针已移除，新 API 直接返回拥有者副本，原 held_reader 用例通过（首次锁容器报告 `1788702982808043000`）。上述 ID 均位于 `build/arm64-debug/validation/<ID>/results.json`。

当前 `containers` 五项：ownership、release_reuse、map_ownership、held_reader、reentry。覆盖 A/B/C 可达、1,024 次清空/复用、强制单 bucket 替换/删除、持有读者、同容器快照回调/析构重入以及实际 heap 计数恢复。map_ownership 现使用 shared_ptr，旧 3.8 的 unique_ptr/回调 drain 描述只适用于当时实现。

新增 `containers.smp.interleaving` 通过真实 fork 继承 CPU1 affinity，主线程恢复 CPU0 affinity。两个线程从用户态进入验证 syscall，acquire/release 屏障强制“CPU1 持有 → CPU0 删除 → CPU1 释放”，以及两个创建者都越过同 key 初次查找，再竞争发布、删除。只有 CPU0 记录断言，检查真实 CPU ID、同一个赢家、恰好一次删除/析构，waitpid 回收子进程后才删除测试对象。没有替代调度器、host 模拟容器或定时 sleep；缺少对端进度由宿主 case deadline 判失败。默认 CTest 功能集合现为 **8 套件/20 用例**；至少需要 2 CPU，单 CPU 必须显式选择单 worker 套件。

该真实从核路径先暴露 ARM64 启动缺陷：`1788704095049991000`、`1788704118068808000` 在 CPU1 首次用户指令 `0x200000224` 发生 instruction abort，随后访问内核直映地址 `0xffff800048039000` panic，未到容器交错阶段。探针报告 `1788704281432256000` 显示三个从核 `SCTLR.M=0`；原 secondary_cpu_entry 没有配置/开启各 CPU 的 MMU，主核的寄存器状态不会共享。现在在从核发布 online 前复用 hal::mmu::enable_mmu 与 arch::setup_kernel_mmu，安装现有 identity/high-half 页表，并修正汇编注释。只加此修复后 ARM64 `1788704346538492000` 通过；RV64 `1788704363943481000`、x64 `1788704385995799000` 同一交错用例通过。临时 `[DEBUG-moss006-smp]` 日志已删除；不是 QEMU 特判，也没有放宽地址权限或改变固件假设。

最终六配置均构建通过；串行 CTest **14/15**，不是全绿。六配置的 containers、containers.smp 及 framework 全部通过，三配置 Release benchmark 全部通过；RV64 Debug 的 pfa.exhaustion 仍超时，其余功能套件通过。日志为 `build/<preset>/locked-final-ctest.log`，报告为 `build/<preset>/validation/<ID>/results.json`，均 finalized、无遗漏的请求套件，镜像 hash 与对应当前产物一致：

| 预设 | functional ID / 结果 | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788704603964592000 / passed | 1788704614995840000 | — |
| riscv64-debug | 1788704628804793000 / pfa.exhaustion timeout | 1788704646016996000 | — |
| x64-debug | 1788704660990548000 / passed | 1788704673307549000 | — |
| arm64-release | 1788704686353442000 / passed | 1788704692133979000 | 1788704703729661000 |
| riscv64-release | 1788704706069904000 / passed | 1788704711287132000 | 1788704723019396000 |
| x64-release | 1788704725409350000 / passed | 1788704731795402000 | 1788704744118072000 |

宿主 `uv run pytest -q scripts/tests` **104 passed in 85.01s**，含新增的单 CPU 拒绝检查；Ruff、受改 C/C++ clang-format dry-run 和 diff whitespace 检查通过。本轮未重跑 26 项固件/6 项坏布局矩阵，不把此前镜像的结果当作当前镜像的完整硬件验收。

本轮保留的非全绿记录：最初 RV64 Debug `1788703299066126000`、x64 Debug `1788703300483634000` 的 pfa.exhaustion 在默认 5 秒 case deadline 超时（当时并行构建 Release）；相同镜像单独执行 pfa 的 `1788703689411365000`、`1788703710300045000` 通过。但 x64 Debug 后续 `1788704051110135000` 又超时；最终串行矩阵 RV64 `1788704628804793000` 仍超时，因此不能仅归因于并行构建负载，也不能凭重跑通过认定修复。未改超时阈值、未增加自动重试；这些报告与 3.8 的 x86 benchmark 校准拒绝均继续保留（028/029/032）。

**MOSS-006/A4 尚不关闭。** 该轮建立容器节点和查找引用契约，不保证 IRQ 注销后外部 context 已停止使用、Driver 裸指针/设备绑定的生命周期、IPC connect/unregister、map/destroy、cleanup/new-entry 等复合事务。共享内存的既有占位实现仍属 030；Process/Thread 状态与资源转换、VMA/PTE 事务、WaitQueue lost wakeup 和跨管理器锁序仍需相应专项验收。双 CPU 容器测试不替代 017/023 的单一运行者与长循环验收，也不证明真实硬件正确。

### 3.10 PFA 耗尽的宿主执行预算与逐用例观测（2026-09-06，工作区）

本节处理 3.9 遗留的 pfa.exhaustion 超时，不修改生产分配器、内存大小、断言、校验和或退出判定。全部诊断使用相同 RV64 Debug 镜像，SHA-256 为 `b59a48cb6f095b8cb5790bb0e135f7d26fa9e6094a6b69629ce4a822ef8e96a8`。单独运行五次均通过（1788705008101108000、1788705012852382000、1788705017586258000、1788705022268892000、1788705027083954000）；后续带逐用例观测的 `1788705318227165000` 显示 exhaustion 为 3.294 s，整套 guest 为 4.059 s。

提高复现率的方法是同时运行四个独立的 4-vCPU/2-GiB guest，保持每个 guest 的工作量和执行路径不变。命令为四个并行的 `uv run scripts/kernel_validation.py run --manifest build/riscv64-debug/moss-artifacts.json --workload pfa`，不是同一内核内增加测试线程。旧 5 s 预算稳定出现 **4/4 case_timeout**；再仅指定 `--case-timeout 20`，四个相同镜像都完成了逐页模式、保留区、元数据、耗尽/释放和计数校验。该实验说明宿主资源压力下正常的全 RAM 工作会超过 5 s，不支持把这些超时直接称为内核死锁；不能据此断言所有历史停滞均有同一原因。

| 固定四并发实验 | pfa.exhaustion 宿主观测耗时 | 结果 | 报告 ID（`build/riscv64-debug/validation/<ID>/results.json`） |
| --- | --- | --- | --- |
| 原 5 s 预算 | 5.002～5.011 s 后终止 | 4/4 timeout | 1788705363893964000、1788705363911709000、1788705363900111000、1788705363923710000 |
| 显式 20 s 诊断窗口 | 14.369～14.443 s | 4/4 passed | 1788705547579098000、1788705547579164000、1788705547579184000、1788705547579166000 |
| 修复后的默认 PFA 30 s | 10.709～10.802 s | 4/4 passed | 1788705720540865000、1788705720545937000、1788705720552271000、1788705720577501000 |

宿主为 16 GiB RAM；`/usr/bin/time -l` 记录单独运行峰值 RSS 约 2.17 GB、约 56 万次 page reclaim，20 s 并发诊断约 93～95 万次 reclaim、1,069～3,052 次 page fault。不同批次宿主压力会变化，上表 **不是 14 s → 10 s 的内核性能改进**，也不是硬件性能测量。

修复在独立 runner：PFA 默认 case 预算为 30 s，其他 workload 保留 5 s；显式 `--case-timeout` 无条件优先。JSON 的每个 guest 记录实际 `case_timeout_seconds`；执行过的 case 记录从宿主观察 case_start 到 case_end/终止决定的 `elapsed_seconds`，未运行的 case 不伪造耗时，超时耗时不含 SIGTERM/SIGKILL 等待。观测有轮询/调度误差，不冒充内核精确计时。CTest 的 functional/framework 外层总时限改为 600 s，覆盖八个最多 60 s 的 guest 及报告/回收；配置后实际 CTest 属性已核验。CMake 不读取机器配置，编译和生产内核不因此依赖 QEMU。

显式短预算仍能失败：新 runner 加 `--case-timeout 0.1` 的 `1788705954378643000` 返回非零及 case_timeout，结果仍记录为 error，不改写成成功。宿主回归先分别暴露缺少逐 case 耗时/实际预算字段，再由修复通过；最终 **109 项宿主测试通过（35.75 s）**，覆盖预算选择、显式覆盖、超时/未运行耗时区分和子进程回收。没有加自动重试，所有旧失败报告保留；MOSS-028 的其他审计覆盖和 MOSS-029 的历史校准拒绝仍未关闭。

重新 configure/build 六配置后，串行 CTest **15/15 通过**，每个 functional 仍是 8 套件/20 用例。日志 `build/<preset>/deadline-{build,ctest}.log`；以下报告均 finalized、无缺失的请求套件，实际 deadline 为 PFA 30 s/其他 5 s，镜像 hash 与对应当前产物一致：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788706012771337000 | 1788706020779256000 | — |
| riscv64-debug | 1788706033163678000 | 1788706043183702000 | — |
| x64-debug | 1788706056063223000 | 1788706064949004000 | — |
| arm64-release | 1788706077903344000 | 1788706083059769000 | 1788706094791591000 |
| riscv64-release | 1788706097147162000 | 1788706102679866000 | 1788706114682616000 |
| x64-release | 1788706117504457000 | 1788706123770470000 | 1788706136268248000 |

报告路径为 `build/<preset>/validation/<ID>/results.json`。这关闭的是本节可复现的 PFA 执行预算不足，不是并发分配器、所有平台输入、真实硬件或全部审计项的验收；3.8/3.9 的旧失败记录没有被重写。

### 3.11 内核映射默认 supervisor-only（2026-09-06，工作区）

本节关闭 B1 的 U/S 构造与最终页表结构检查，不关闭整个 MOSS-001。x86 的 normal/device 内核块不再设置 USER；`PageTableEntry::set_table()` 默认构造内核专用上级表，只有 `create_user_address_space`、`map_user_page` 和 `clone_user_page_tables` 显式启用用户权限。用户低地址根中共享的内核叶子仍为 supervisor-only。`map_page` 修改内核 PGD，现直接拒绝 USER 属性；没有替代页表、QEMU 特判或向用户态暴露内核指针的验证接口。

真实结构红例：仅加入页表检查、尚未修改生产构造时，运行 `uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json --workload mm.permissions`，`kernel_mappings` 记录 **15 个失败断言**，后续用例为 not_run，报告 `1788707394008747000`。修复后的同一入口与 users、containers.smp 联合通过（`1788707497164923000`）。两份报告均在 `build/x64-debug/validation/<ID>/results.json`；旧失败不改写。

默认 functional 新增 `mm.permissions`，现为 **9 套件/23 用例**。新增三项复用真实页表和生产用户线程：table_defaults 检查安全默认/显式用户分支与内核 API 拒绝；kernel_mappings 遍历 kernel identity/direct-map；active_user_mappings 从 CR3/TTBR0/satp 读取实际根，与当前进程核对后检查继承的内核叶子和 x86 用户完整 U/S 权限链，ARM64 另核对活动 TTBR1。检查涵盖当前 0-4 GiB identity/direct-map 契约，不是任意物理布局证明。

重建全部六配置，串行 CTest **15/15 通过**；宿主 `uv run pytest -q scripts/tests` **109 passed in 45.72s**，Ruff、受改测试区间 clang-format dry-run 与 `git diff --check` 通过。日志 `build/<preset>/permissions-{final-build,ctest}.log`，所有报告 finalized、没有缺失的请求套件、镜像 hash 与当前产物一致：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788707600770441000 | 1788707615847250000 | — |
| riscv64-debug | 1788707636220283000 | 1788707649586226000 | — |
| x64-debug | 1788707668171058000 | 1788707677878692000 | — |
| arm64-release | 1788707704099898000 | 1788707712156786000 | 1788707724226817000 |
| riscv64-release | 1788707737422859000 | 1788707747453394000 | 1788707760308970000 |
| x64-release | 1788707763721405000 | 1788707777699426000 | 1788707790687286000 |

默认 RV64 为 Sv48。保持各自镜像不变，增加运行参数 `--cpu rv64,sv48=false --workload mm.permissions --workload users --workload containers.smp`，Debug（`1788707833244672000`）和 Release（`1788707836364967000`）的 Sv39 三层页表及合法用户路径也通过。以上报告均位于 `build/<preset>/validation/<ID>/results.json`。

**本阶段保留边界：** 当时未收紧 text/rodata 的 RO、data/MMIO 的 NX 或直映别名 W^X，也未移除共享内核映射对 block/table 形状的依赖；后续修复见 3.12。本阶段没有重跑固件/坏布局矩阵或实机。这不是用户违规访存/异常终止隔离的完整验收，B 阶段整体退出条件、MOSS-001/002 仍未满足；3.8 的历史基准校准拒绝继续保留待定位。

### 3.12 最终内核 W^X 与共享页表归属（2026-09-06，工作区）

- [x] `PageTableManager::create_user_page_tables` 统一构造用户根表，process 层不再复制架构页表。create/clone/free 按内核 VA 范围判断共享归属，不再把 block 形状当所有权；四层模式保留每进程私有的混合低 PUD，Sv39 直接借用内核根项。用户映射入口拒绝内核根、内核 VA、非对齐地址和缺少 USER 的权限。
- [x] 三架构最终 identity/direct-map 在固件 RAM 和链接权限边界按需拆分 1 GiB → 2 MiB → 4 KiB。包含 boot text 的代码范围 RX，rodata 为 RO/NX，其余 RAM/device 为 RW/NX；直映全部 NX，text/rodata 的直映别名也只读。删除旧宽权限 normal/device block helper，复用现有 PTE 构造和 64 页 early pool，不增加板型开关。
- [x] x86 开启 CR0.WP；AP 只在离开低地址 trampoline 前使用现有 PVH 临时页表，进入 C++ 入口后安装最终页表并设置 WP，再发布 online。最终映射不为 trampoline 保留 RWX 例外。
- [x] `mm.permissions` 增加 kernel_wx 和 address_space_ownership：遍历生产页表，检查叶子权限与直映别名；实际创建两个地址空间、映射用户页、clone 后核对引用、销毁并核对 PFA 计数与共享表快照。默认 functional 现为 **9 套件/25 用例**，不是仅测静态权限常量。

W^X 的真实结构红例：只增加检查、尚未收紧生产映射时，ARM64 Debug `1788708649766301000` 的 kernel_wx 有 **26 个失败断言**。这不运行越权用户程序，也没有新增内核指针暴露接口。报告保存在 `build/arm64-debug/validation/<ID>/results.json`。

拆页后 x86 Debug 的 PFA/heap 耗尽又暴露快照误报：`1788709086648885000` 分别有 2/3 个页表 hash 断言失败；探针 `1788709372722382000` 保留失败断言，并证明三次变化忽略硬件 A/D 位后 hash 完全一致。快照现只过滤架构 Accessed/Dirty 状态，仍包含地址、USER、读写、执行和 COW 位；self.cleanup_guards 用未安装的本地表验证这些位的变化仍能被发现。PFA 元数据和链接预留区仍按原字节校验，不改分配器、不重试、不扩大预算。删除临时探针后 `1788709589819331000` 的 permissions/pfa/heap/self 全部通过。以上报告在 `build/x64-debug/validation/<ID>/results.json`，原失败保留。

最终重建六配置，串行 CTest **15/15 通过**；每个 functional 为 9/25，framework 为 4/8，Release benchmark 为 5/5。日志 `build/<preset>/wx-{final-build,ctest}.log`，下列报告全部 finalized、not_run 为空，镜像 SHA-256 与本轮最终产物一致：

| 预设 | functional ID | framework ID | benchmark ID |
| --- | --- | --- | --- |
| arm64-debug | 1788709701428902000 | 1788709710394146000 | — |
| riscv64-debug | 1788709737323140000 | 1788709753128364000 | — |
| x64-debug | 1788709771770096000 | 1788709786682531000 | — |
| arm64-release | 1788709819877226000 | 1788709828168390000 | 1788709840645049000 |
| riscv64-release | 1788709861533332000 | 1788709874086716000 | 1788709890014452000 |
| x64-release | 1788709916783675000 | 1788709926529837000 | 1788709939838580000 |

所有报告位于 `build/<preset>/validation/<ID>/results.json`。宿主 `uv run pytest -q scripts/tests` 为 **109 passed in 44.53s**（`build/wx-host-tests.log`）；Ruff 和 `git diff --check` 通过。

保持各自最终镜像不变，RV64 增加 `--cpu rv64,sv48=false --workload mm.permissions --workload users --workload containers.smp`，Debug `1788710167407561000`、Release `1788710171026805000` 均通过；串口确认为 Sv39，报告 hash 与各自默认 Sv48 镜像一致。

`uv run scripts/check_pfa_firmware.py --manifest build/<preset>/moss-artifacts.json` 重跑 ARM64/RV64 Debug/Release 共 **26 项**：ARM64 各 4 项，RV64 各 9 项。非对齐保留区、多 bank/洞、乱序八段、后续 bank 元数据和相邻段实际耗尽通过；保留区极值/回绕、容量溢出则匹配指定启动错误且不发布 ready。所有报告 hash 与各自最终镜像一致。`check_heap_layout.py` 六配置临时重链接坏 heap_end，全部在 ready 前报告 `PFA: invalid linker memory layout` 与内存初始化失败；原始产物未修改。负向报告中的 panic/missing_completion/startup_timeout 是 runner 的终止分类，脚本必须另核对上述具体错误，不能仅凭超时视为通过。

| 预设 | pfa-firmware 目录 ID | 坏布局目录 |
| --- | --- | --- |
| arm64-debug | 1788710173614904000 | heap-layout-8spmxm64 |
| riscv64-debug | 1788710189217031000 | heap-layout-gt2y8f5f |
| x64-debug | — | heap-layout-99yek664 |
| arm64-release | 1788710214706234000 | heap-layout-cf9i8nzi |
| riscv64-release | 1788710229165539000 | heap-layout-qlkx3emn |
| x64-release | — | heap-layout-ltfvqss2 |

固件原始报告：`build/<preset>/pfa-firmware/<ID>/<case>/results.json`；坏布局报告：`build/<preset>/<坏布局目录>/report/results.json`。汇总日志为 `build/<preset>/wx-{firmware,heap-layout}.log`。

**保留边界：** 当前只覆盖 0–4 GiB identity/direct-map、64 页 early pool 与已声明固件布局；不证明任意 SoC、真实硬件或 RelWithDebInfo。用户违规访问的受控异常/终止隔离、uaccess、信号返回、用户 COW 权限和 clone OOM 回滚均未因此完成；MOSS-001 整项及 B 阶段退出条件保持打开。3.8 的历史校准失败不因本轮 benchmark 通过而关闭。

### 3.13 用户地址域与跨 VMA 访问策略（2026-09-07，工作区）

- [x] 删除 `system_call_handler` 分发前的原始 puts；syscall 0 只经过现有有界字符串处理函数，不再输出两次或先访问后校验。未增加兼容旁路。
- [x] `PageTableManager::is_user_range` 用减法检查完整区间，统一排除低 4 GiB 内核 identity 区和 active USER_MAX 以外的非规范/内核地址；页表入口、VMA 查询/准入和用户复制检查复用该接口，RV64 上界随 Sv39/Sv48 确定。
- [x] `AddressSpace::valid_vma_range/add_vma` 拒绝倒置、非页对齐、越界、未知权限及普通空区间；3.24 后仅固定 `HEAP_START` 的唯一 HEAP 可为空。sigreturn 页有独立 VmaType，只有精确范围的只读可执行 stub VMA 可覆盖。mmap/munmap 限制完整范围；mmap 明确只支持 ANONYMOUS|PRIVATE、fd=-1、offset=0，拒绝 FIXED/未知 flags/prot，合法冲突 hint 可尝试单调 cursor 而不替换原映射。堆增长辅助与 brk/栈增长补地址域检查；当时尚未完成的 VM 事务后续见 3.24。
- [x] `AddressSpace::allows_user_access` 检查完整跨 VMA 范围，缺口或任一权限不符则失败；字符串逐字节复用现有 copy-in 策略，未在上限内遇到 NUL 返回 ENAMETOOLONG，不再静默截断 pathname。无新 VM 管理器或测试专用复制实现。

真实结构红例：仅加入 `mm.permissions.vma_boundaries`、尚未修改生产准入时，ARM64 Debug 报告 `1788710845613280000` 有 **9 个失败断言**，对应 9 类非法 VMA 均被接受。用例只登记/删除元数据，不访问非法地址。修复后增加相邻 VMA、跨段只读/可写、缺口、未知 flags 和保留 stub 检查，仍通过生产地址空间创建/回收路径。

`users.user_ranges` 使用三架构真实 syscall 入口：拒绝坏 debug 指针、内核/越界/reserved mmap、FIXED/未知权限与只读/PROT_NONE 输出；实际创建相邻匿名页，跨 VMA 执行 affinity copy-in、时钟 copy-out 和字符串 open，移除第二 VMA 后要求 EFAULT，并核对冲突 hint 不覆盖原映射、最后 munmap 成功。默认 functional 现为 **9 套件/27 用例**，其中 permissions 6 项、users 3 项；不是 27 组完整安全验收。

首轮 users 报告 `1788711165303037000` 失败掩码为 `0x400004`。核对生产 ABI 后确认测试假设有误：Moss clock_gettime 输出单个 u64 纳秒值，原 offset=4088 并未跨页；只把 offset 改为 4092 后，`1788711273193033000` 仅剩 `0x4`，证明移除 VMA 的拒绝已通过。最后按当前 read/write 对零长度返回 EINVAL 的约定修正期望，没有改 ABI 或删除该检查。ARM64 Debug `1788711360810565000` 的 permissions/users/containers.smp 全部通过。以上报告均在 `build/arm64-debug/validation/<ID>/results.json`，失败记录保留。

该阶段宿主 `uv run pytest -q scripts/tests` **109 passed in 35.87s**（`build/user-range-host-tests.log`）；Ruff 与 `git diff --check` 通过。首轮六配置 CTest **13/15**：ARM64/RV64 通过，x86 Debug/Release 的 users 在编译器生成的 `movaps` 处 #UD，报告分别为 `1788711542287028000` / `1788711651067986000`。这是继续执行用例后暴露的 CPU 状态缺口，修复及后续验证见 3.14；不以早期 ARM64 单架构绿例冒充完整矩阵。

**保留边界：** MOSS-002 整项仍打开。当前复制和 VFS 缓冲区访问仍是普通 load/store，没有架构异常 fixup、页固定或完整 VM 并发事务；合法 VMA 内驻留/权限故障及 OOM 仍可能终止进程或 panic，不能宣称 fault-safe uaccess。fork 元数据复制与 rollback 仍属于 010/014～016；brk 空堆、缩堆和增长重叠在本节当时尚未闭合，后续修复与验收见 3.24。信号复制/返回净化、错误进程故障隔离、真实硬件与 RelWithDebInfo 未验收。

### 3.14 x86 基础 FP 状态、入口栈和 userspace 段布局（2026-09-07，工作区）

- [x] BSP/AP 按 CPU 能力启用 x87/FXSR/SSE2，清 EM/TS，配置 OSFXSR/OSXMMEXCPT；不启用尚无保存协议的 AVX/XSAVE。复用 CpuContext 内嵌的 16 字节对齐 FXSAVE64 状态，每次切换保存/恢复；fork 复制调用者的实时 FP 状态，exec 重置默认状态，没有 lazy-owner 管理器或 QEMU 特判。
- [x] AP 汇编通过 C 调用进入 `x86_secondary_entry`。新 ELF 按 Moss 现有 `_start(argc, argv)` C ABI 准备 x86 栈（RSP mod 16 = 8），不改 fork 恢复 SP 或内嵌汇编 init 的入口约定。
- [x] 公共 userspace 链接脚本收拢 `.ltext/.lrodata/.ldata/.lbss`、small-data 和 GOT，并按页分离 RX/R/RW。自有 ELF 不再因代码/常量/数据共页触发加载器权限 OR；这不修复任意外来 ELF 的重叠/加载事务（015/016 仍打开）。
- [x] x86 users 检查 x87 数据/控制字、MXCSR、XMM15 经 yield/fork 的继承、子修改不污染父进程、exec 默认状态与 argc/argv；SMP 检查真实 CPU1 子进程的 FP 继承。用户 #MF 走已有进程终止路径，父进程 wait 后继续且 FP 状态不变。
- [ ] SIMD #XM 隔离的真实验收、全扩展状态/信号帧、ARM64/RV64 扩展状态与硬件覆盖；不因 legacy x86 子检查通过关闭 001/007/014。

逐步保留的 x86 Debug 证据（`build/x64-debug/validation/<ID>/results.json`）：

| 报告 ID | 实测结果与处理 |
| --- | --- |
| 1788712115790861000 | FP 初始化加入后启动提前退出；CPU trace 在 AP `initialize_fpu` 的 `fxrstor64` 处 #GP，缓冲区地址仅 8 字节对齐，继而三重故障。修 AP 跳转的 C 栈约定，不取消 FP 指令。 |
| 1788712540532469000 | AP 修正后 SMP/permissions 通过，users 的 `movaps` 写栈 #GP；修 exec 新 C 入口栈。 |
| 1788712615521632000 | users 能继续，掩码 `0x20`：只读 literal 所在页实际被合并为 RWX；readelf 验证大模型段共页，修公共链接布局。 |
| 1788712702927877000 | users/containers.smp/mm.permissions 全部通过，readelf 显示 RX/R/RW 页分离。 |
| 1788712770776836000、1788712870013673000 | 新增浮点异常验收失败；细化阶段掩码为 `0x8`，仅 SIMD 异常项失败，不能记为完整通过。 |
| 1788713116723580000 | 默认 users/containers.smp/mm.permissions 通过，含 FP 状态、x87 异常和 argv 检查。 |
| 1788713120635633000 | 显式 `users.simd_fault` 保留为 failed/assertion，不转换为 expected pass。 |

`build/x64-debug/fpu-fault-cpu.log` 的 CPU 记录只有受控 #MF，没有 #XM；本机 QEMU 11.1.1 TCG 在未屏蔽的 `divss 0/0` 后继续执行。该观察与 [QEMU 上游对状态位和陷阱支持的区分](https://github.com/qemu/qemu/commit/418b0f93d12a1589d5031405de857844f32e9ccc) 一致，但不是实机内核 #XM 已通过的证据。完整断言留在非默认 `users.simd_fault` 专项；kernel 不检测 emulator，不合成软件异常，不禁用 SIMD。

提交前单独执行全部 9 个 preset 的 configure/build，再逐一执行 `cmake --build --preset <preset> --clean-first`，ARM64/x64/RV64 的 Debug、Release、RelWithDebInfo 全部编译通过，未复现新的编译错误。日志为 `build/<preset>/commit-{configure,build,clean-build}.log`。这是编译验证，RelWithDebInfo 运行时尚未由本轮独立验收。

宿主测试 **111 passed in 44.95s**（`build/fpu-host-tests.log`），Ruff、修改行格式检查及 `git diff --check` 通过。六配置 Debug/Release 的两轮 CTest 均为 **14/15**，不能报告整体验收通过：

- 首轮 `build/<preset>/fpu-matrix-ctest.log`：ARM64 Release benchmark 入口失败，报告 `1788713325136420000` 的 `bench.read` 在执行基准前因 CPU3 未上线而 panic，其余测试通过。无并发构建后同镜像连续 20 次 `resources` 启动通过（`fpu-smp-boot-probe.log`），不是启动故障已修复的证据。
- 无并发构建的隔离复测 `build/<preset>/fpu-isolated-ctest.log`：ARM64 Debug functional 失败，报告 `1788713649870304000` 的 `containers.smp` 完成容器交错、子进程记录 Zombie/exit 37 后发生 `case_timeout`；其余 14 个 CTest 入口通过。保留 5 秒用例期限，不通过加时或重试把该失败变绿。启动协调和 wait/调度竞争的根因尚未确认，MOSS-017/018 仍打开。

同镜像附加 `mm.permissions/users/containers.smp` 全部通过：RV64 Sv39 Debug/Release 报告 `1788713808806661000` / `1788713827343812000`；x86 `pc`、16 CPU、1 GiB Debug/Release 报告 `1788713819212658000` / `1788713835773807000`。默认与附加配置使用各自相同构建产物；不外推到实机。

**保留边界：** 默认集合仍为 9 套件/27 用例；额外 SIMD 专项单独计数且当前失败。MOSS-002 的 fault-safe copy、014 的全部状态继承、015/016 的 exec/ELF 事务、上述 SMP 间歇失败及真实硬件验收未完成。

### 3.15 ARM64 启动事件发布与停机现场（2026-09-10，工作区）

- [x] `activate_secondary_cpus` 在发布 `Active` 后、`SEV` 前执行 `DSB SY`，不再把 release store 当作事件发送前的完成屏障。ARM64 Debug 构建和修改行格式检查通过，实际指令为 `mark_cpu_active → dsb sy → sev`。
- [ ] 从核启动偶发挂起的完整根因与回归验收；以下现场定位不能独自证明补屏障已解决 QEMU 上的全部挂起。
- [ ] `containers.smp` 子进程 Zombie 后的 wait/调度超时仍单独跟踪，MOSS-017/018 不关闭。

未修改 `38aa678f` 内核时，ARM64 Debug `containers.smp` 连续运行前 24 次通过，第 25 次在测试开始前发生 `unexpected_kernel_panic`；报告 `build/arm64-debug/validation/1789049114268692000/results.json` 的 ready 为空、用例为 not_run。不能把它归因于 waitpid，因为用户测试还没有运行。

缩小到默认四核、2 GiB、GICv2 的 `resources` 启动后，60 次标准 runner 检查通过；加 GDB socket 的首批 100 次启动完成，下一批在第 484 次抓到同样的启动失败。调试脚本只以协议 end 作为正常停止点，其 completed 数不是完整功能验收。原始串口与停机现场保留在 `build/arm64-debug/smp-gdb-anyhz67j/484.{serial,gdb}.log`：

```text
CPU0: kernel_panic("Kernel initialization failed", Timeout)
CPU1/CPU2: cpu_idle_once / cpu_startup_entry
CPU3: secondary_cpu_entry, PC=0x4020b438, halted at activation WFE
g_cpu_topology: online_cpus=3, cpu_states={Online,Online,Online,Active,...}
early_uart_lock=0
```

因此已排除本次失败卡在 UART 锁或从核 MMU/GIC 初始化内部：CPU3 尚未越过激活等待。原符号 ELF SHA-256 为 `36fc35d481cdf1cc6fdd82f1f7ac1f32b59e71b555485e30e9fc64cc1e65c21c`。`DSB` 补齐的是独立可确认的架构契约：release 对内存访问排序，不保证非访存 `SEV` 等到写入完成；依据 [Armv8-A Memory Systems 第 16 页](https://documentation-service.arm.com/static/62d6777531ea212bb6627683?token=)。这不是 QEMU 检测或机器特判，也没有加超时、重试或替代调度器。

**反证保留：** 只补 `DSB SY` 后，相同调试循环的前 646 次完成，第 647 次仍失败；`build/arm64-debug/smp-gdb-df2j_8kb/647.{serial,gdb}.log` 显示同一 CPU3 PC、Active 状态和空闲 UART 锁。因此“仅缺少屏障即可解释本机偶发启动挂起”的假设已被反例否定；屏障修正不能记为该故障修复。此候选 validation image SHA-256 为 `fe94a26bc87807c9752bb58bd67f71034dd5debb1d2280d76618d10e06f738da`，符号 ELF 为 `078942a5f8f1d4c85fcd61ca8cefde3cf02ab2c822ad22b82e4d622fe8c33753`。没有把前 646 次完成或一次普通回归通过作为启动可靠性的证明。

**独立模拟器诊断，不计入内核功能覆盖：** 临时 `build/arm64-debug/event-probe.{S,py}` 不加载 Moss，仅用 CPU0/CPU3、acquire/release 序号、发送侧 `DSB SY; SEV` 和等待侧 `DSB SY; WFE` 握手，无 MMU、定时中断、分配器、调度器或 UART 锁。相同 428 字节镜像 SHA-256 `efa58102c5abab1fc037a01b515cfadcea74c522426e815a00ac6936e875c2df`，连续三次多线程 TCG 分别在 request/ack 为 324/323、42/41、71/70 时超时；单线程 TCG 三次均完成 100,000 次握手。日志 `event-probe-{multi,single}-{1,2,3}.log`；这不是把失败重试成成功，而是只改变执行模式的独立对照。

LLDB 检查本机 QEMU 11.1.1 进程时，CPU3 为 `halted=1, halt_reason=HALT_WFE(3), event_register=1`，对应宿主线程仍在 `qemu_process_cpu_events → qemu_cond_wait_impl → pthread_cond_wait`。不修改 guest 状态，仅调试调用一次该 CPU 的 `qemu_cpu_kick` 后，CPU3 消费了待处理 request，ack 追上 request；见 `event-probe-host-debug.log`、`event-probe-host-kick{-2,}.log`。宿主字段偏移按本机二进制反汇编核对，不假定任意 QEMU 版本 ABI 相同。该独立复现确认本机模拟器存在事件已发布但宿主等待线程未被唤醒的问题；Moss 的 WFE 现场与之相符，但还没有用修正后的模拟器完成原始长循环对照，不能关闭启动验收。

本机反汇编确认 `helper_sev` 设置事件并广播，但没有与宿主 idle 检查/条件等待使用同一锁；这也与上游 [SEV helper](https://github.com/qemu/qemu/blob/master/target/arm/tcg/op_helper.c) 和 [CPU 事件等待](https://github.com/qemu/qemu/blob/master/system/cpus.c) 的结构一致。未改动安装的 QEMU，未把正式 runner 改成单线程，未在内核加入 emulator 分支、重复 SEV 或轮询绕过；独立诊断保留在明确的 build 调试目录，不进入正常构建与 CTest。

**本轮普通回归：** ARM64 Debug/Release/RelWithDebInfo 三配置构建通过（`build/<preset>/smp-event-build.log`）；Debug/Release CTest **5/5 通过**（`smp-event-ctest.log`）。原始报告均 finalized、not_run 为空，hash 与当前产物一致：

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789050194173601000 | 1789050204916237000 | 不适用 |
| arm64-release | 1789050217496590000 | 1789050223438748000 | 1789050235251722000 |

报告路径为 `build/<preset>/validation/<ID>/results.json`。Release image SHA-256 为 `41bc35a71e26f15f4d26611cbb8dd45cd7e139b8587fbc525c12e0119479f5aa`；Debug 同上述反例镜像，说明普通 CTest 通过并不能消除偶发失败。修改行 clang-format 与 `git diff --check` 通过；本轮没有改动 x86/RV64，也没有重跑它们的完整矩阵或实机验证。下一步内核等待/调度修复仍按 MOSS-017/018 的真实生产路径执行，不能把模拟器问题当作所有 wait 超时的解释。

### 3.16 COW 权限与缺页分类（2026-09-10，部分修复）

`clone_user_page_tables` 现在只给原本可写的用户叶子新增 COW，保留真正只读页及多代 fork 已有的 COW 标志。当前 mmap 仅支持私有映射。`try_cow_fault` 重新检查用户地址域、可写 VMA、用户只读 COW PTE 和非零页引用；替换物理页通过 `PageTableEntry::set_page` 编码，避免把 RISC-V 64 PPN 当作直接物理地址字段。替换并失效本地翻译后才释放旧引用。

三个 ISA 的故障入口区分读、写、执行访问；demand 路径拒绝已有有效叶子，并在分配前检查对应 VMA 权限。RISC-V 64 先处理合法 COW 写故障，避免把驻留页重新填充；x86 保留位错误不进入 demand/COW。映射失败时释放尚未交给页表的新数据页，不代表中间表页已经具有完整回滚。

**先失败再修复的证据：** ARM64 Debug 报告 `1789050943430875000` 的新 `cow_clone_permissions` 用例为 17 个断言通过、6 个失败，后续用例未运行。只修 clone 后，ARM64 报告 `1789051244969892000` 的页表检查通过，但 `users.vm.access_permissions` 仍以 `mask=0x2` 失败（PROT_NONE 读取被允许）；RISC-V 64 报告 `1789051245994490000` 的 `users.vm.private_cow` 以 `mask=0x1` 失败，后两项未运行。这些原始失败报告保留，不用成功重跑覆盖。

补齐 fault 修复后，ARM64/RISC-V 64 Debug 的 `mm.permissions` 与 `users.vm` 均通过，报告分别为 `1789051673139223000`、`1789051674378797000`。新增测试使用真实页表/PFA 和真实用户 fork、mmap、访问异常、wait、munmap：检查三代页权限、引用与释放计数，多页数据隔离，最后引用的 COW 写入，驻留 text/rodata 写入拒绝，以及 PROT_NONE 读写和 NX 执行拒绝。`users.vm` 已加入默认 functional 集合；默认共 10 个 suite、31 个 case。

**构建和普通回归：** `cmake --workflow --preset <preset>` 的九配置全部完成 configure/build/test，CTest 合计 **21/21**；格式收尾后的最终产物再次完成九配置 workflow，仍为 **21/21**。两轮日志分别为 `build/<preset>/compile-fix-workflow.log` 和 `compile-fix-final-workflow.log`。宿主 `uv run pytest -q` **111/111**，Ruff、clang-format 与 diff 格式检查通过。本次未复现新的 C/C++ 编译错误，收尾修正了新增测试的格式及 Python 超长行。下表为最终报告，均 finalized、not_run 为空，且报告中的 image SHA-256 与对应 manifest 指向的当前测试镜像逐项一致。

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789051963930521000 | 1789051973639017000 | 不适用 |
| arm64-release | 1789051990335243000 | 1789051996832263000 | 1789052008456881000 |
| arm64-relwithdebinfo | 1789052014689405000 | 1789052020290759000 | 不适用 |
| riscv64-debug | 1789051965173596000 | 1789051976560858000 | 不适用 |
| riscv64-release | 1789051994096733000 | 1789052000906683000 | 1789052012893911000 |
| riscv64-relwithdebinfo | 1789052019698245000 | 1789052026522714000 | 不适用 |
| x64-debug | 1789051966308835000 | 1789051977866715000 | 不适用 |
| x64-release | 1789051995767787000 | 1789052003693917000 | 1789052016156046000 |
| x64-relwithdebinfo | 1789052024576747000 | 1789052033219927000 | 不适用 |

报告路径为 `build/<preset>/validation/<ID>/results.json`。另以同一 RISC-V 64 Debug 镜像运行 `--cpu rv64,sv48=false --workload mm.permissions --workload users.vm`，Sv39 专项通过，最终报告 `1789051963203443000`；镜像 SHA-256 为 `a686d3b5708e1b15a9672d91eab657ff2dba87e215caac516da0a68b2156b580`。

**仍不关闭 MOSS-008/009：** 尚无统一 VMA/PTE/ref/TLB 事务锁、同时写故障与 fork/unmap 交错验收、OOM 逐点注入及完整回滚。`map_user_page` 的有效叶子覆盖与 block/table 冲突仍归 MOSS-010；本次 demand 的驻留检查不是并发防覆盖协议。用户异常测试证明访问被拒绝，但未直接计量拒绝路径没有额外分配，也未单独强制构造 VMA 不可写而 PTE 遗留 COW 的故障。fork 前的独立 text/rodata 写入、多物理地址 PTE 编解码专项及实机验证仍待补。普通矩阵通过不取消 3.15 的偶发启动失败，也不替代显式 `users.simd_fault` 或完整 SMP 验收。

### 3.17 页表 map/clone 分配失败事务（2026-09-10，工作区）

本轮继续 MOSS-010，保留页表模块的职责：调用者不管理分配日志或手工回滚。新增内部 `TableReserve`，用尚未发布的表页自身保存分配链，不增加 heap 依赖或固定地址空间容量上限。

- `map_user_page` 拒绝覆盖有效叶子，遇到中间 block 返回 `NotSupported`。缺失路径的所有表页先分配并初始化，成功后才发布第一个连接；失败释放暂存表页，原树与调用者的数据页引用不变。
- `clone_user_page_tables` 改为显式 `VoidResult`。先检查目标无用户叶子、源描述符受支持，并分配所需表页；这些步骤不改父子 PTE 或数据页引用。之后进入不再分配的提交阶段，保留只读/COW 语义及借用的内核分支。`sys_fork` 检查结果，页表 OOM 返回 ENOMEM，不继续绑定或调度部分克隆。
- PTE 保持 8 字节大小并改为自然对齐，新描述符通过 release 原子存储发布；ARM64 Debug 反汇编确认 `publish_entry` 使用 `stlr x8, [x9]`。这是发布顺序的局部修正，不是完整的并发页表/TLB 协议。通用内存顺序动机参考 [Linux memory barriers](https://docs.kernel.org/core-api/wrappers/memory-barriers.html)。

**反例保留：** 同一命令 `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload mm.transactions` 逐步验证真实实现：

| 报告 ID | 当时改动 | 结果 |
| --- | --- | --- |
| 1789052486817825000 | 仅添加已有映射保护用例 | map 覆盖已有叶子，断言失败 |
| 1789052641489739000 | 只补 map 占用与 block 检查 | 已有映射用例通过 |
| 1789052743297182000 | 添加真实 PFA 耗尽用例 | map 分配失败仍留下中间表，4 个断言失败 |
| 1789052880007688000 | map 离线准备后发布 | map 事务、权限及 users.vm 通过 |
| 1789052954564607000 | 添加 clone 逐点耗尽用例 | clone 改动父 PTE/引用/子树后失败，44 个断言失败 |
| 1789053200083831000 | clone 先准备后提交并返回结果 | 事务、权限、users.vm 与 users 通过 |

`mm.transactions` 的五项默认回归覆盖已有叶子/非空目标/源目标别名拒绝、各级 block 拒绝、map 每次表页分配处的 OOM、跨多个表级/分支的 clone 每次表页分配处 OOM，以及释放后再次成功。`PagePressure` 持有真实 PFA 页块，再逐个放回预算页；没有 allocator mock、返回假失败的 hook 或替代 fork。clone 用例检查失败前后原父页权限/物理内容/引用、目标根与混合低地址 PUD，以及空闲页计数；恰好足够的预算能成功，最终释放恢复基线。测试里的 block 描述符只放入自有、未激活的真实页表中，用于验证软件 walker 拒绝，不代表支持用户大页。

**表级修复首轮矩阵：** 三架构 Debug/Release/RelWithDebInfo 九配置 configure/build 全部通过；默认 functional 为 **11 个 suite、36 个 case**，九配置全部通过。CTest 合计 **20/21**，不是全绿；宿主 pytest **111/111**，Ruff、clang-format 与 diff 检查通过。日志 `build/<preset>/vm-transaction-workflow.log`，报告 `build/<preset>/validation/<ID>/results.json`：

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789053472180227000 | 1789053488576058000 | 不适用 |
| arm64-release | 1789053520114647000 | **1789053530620345000，启动失败** | 1789053572642324000 |
| arm64-relwithdebinfo | 1789053653778603000 | 1789053659725116000 | 不适用 |
| riscv64-debug | 1789053482209345000 | 1789053502105309000 | 不适用 |
| riscv64-release | 1789053535175189000 | 1789053543011577000 | 1789053554967769000 |
| riscv64-relwithdebinfo | 1789053576105731000 | 1789053583289946000 | 不适用 |
| x64-debug | 1789053483246643000 | 1789053501791029000 | 不适用 |
| x64-release | 1789053534781109000 | 1789053543786539000 | 1789053556268329000 |
| x64-relwithdebinfo | 1789053577773257000 | 1789053585959764000 | 不适用 |

首轮 21 份报告均 finalized，报告层 not_run 为空，image SHA-256 已与该轮对应产物逐项核对。失败报告的 `self` guest 尚未 ready，四个用例均 not_run：串口显示 CPU1/2 进入调度循环，CPU3 未打印激活后的标记，8 秒后 `SMP startup timed out: 3 of 4 CPUs online`，随后初始化 panic；其余三个 framework guest 达到各自预期结果。本次没有抓 CPU PC，不能仅凭症状将根因归于 3.15 的 QEMU 问题，也没有覆盖该失败报告。

首轮同一 RISC-V 64 Debug 镜像还通过 `--cpu rv64,sv48=false --workload mm.transactions --workload mm.permissions --workload users.vm`，报告 `1789053613334273000`，SHA-256 `420e49589a30d3b3f5f6586fc033b4648a45889879cf1c36a5cf5ca0b56b8db1`。这验证了 Sv39 与默认 Sv48 的同镜像路径，不是另一个板级构建。

**调用方收尾与最终矩阵：** 继续核对调用者后，补齐 `kernel-main.cppm::create_init_process` 中 x86 原始程序路径 map 失败时的数据页释放，并保留具体错误码；该原始启动分支没有定点 OOM 运行证据，不能算作表级测试已经覆盖。此修改后重建并运行全部九配置，构建全部通过，CTest 仍为 **20/21**，但失败位置不同；不能用后一轮 ARM64 通过抵消首轮的失败。最终 `mm.transactions` 五项在九配置均通过。

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789054087674031000 | 1789054099456243000 | 不适用 |
| arm64-release | 1789054123333753000 | 1789054131311932000 | 1789054143167372000 |
| arm64-relwithdebinfo | 1789054156785267000 | 1789054164878569000 | 不适用 |
| riscv64-debug | **1789054088760333000，users.vm 启动失败** | 1789054163951238000 | 不适用 |
| riscv64-release | 1789054249091880000 | 1789054255886792000 | 1789054268353760000 |
| riscv64-relwithdebinfo | 1789054281927732000 | 1789054289449191000 | 不适用 |
| x64-debug | 1789054089639000000 | 1789054105013620000 | 不适用 |
| x64-release | 1789054129001330000 | 1789054138518509000 | 1789054151584601000 |
| x64-relwithdebinfo | 1789054166991979000 | 1789054176481668000 | 不适用 |

最终日志为 `build/<preset>/vm-transaction-caller-workflow.log`；报告均 finalized，报告层 not_run 为空，image SHA-256 与最终 manifest 对应产物逐项一致。RISC-V 64 失败 guest 已 ready、四核上线，但没有 worker 事件，三个 VM case 均 not_run；串口显示首次调度 PID 1 后 `scause=0xc, addr=0, pc=0`，进程以 -11 退出成 Zombie，最终被 host 记为 `guest_timeout`。本次没有保留现场寄存器，根因尚未确定；应继续排查首次用户执行/陷阱返回/抢占路径，不能误称 COW 用例断言失败或直接归因于模拟器。两轮失败均保留。

最终 RISC-V 64 Debug 镜像的 Sv39 专项也通过，报告 `1789054394589676000`，SHA-256 `17b86cc71619491d9d1870d9d305fa27c91cffa529fe2be44c3fc4eb6afc4388`，与最终默认 Sv48 报告使用同一产物。该不同 MMU 模式的成功不消除默认模式那次首次取指失败。

宿主 111/111 的全量结果发生在并行 `README.md`、`build.py`、`scripts/tests/test_build.py` 修改出现之前；收尾重新运行本轮相关的 `scripts/tests/test_kernel_validation.py` 为 **57/57**，不代替并行构建脚本改动的验收。

**提交前复核（2026-09-10，基线 `1c4685e5`）：** `uv run build.py --jobs 3` 的九配置 configure/build 全部通过，未复现编译器或链接器错误；完整 workflow 为 **8/9**，CTest 为 **19/21**。`mm.transactions` 五项在九配置均通过。x64 Release 的两个失败均发生在运行阶段：functional 报告 `1789055109377273000` 中，VFS guest 在 ready 前因 `PIT/TSC/APIC clock calibration failed` 启动失败，尚未执行 VFS 用例；benchmark 报告 `1789055177434585000` 中，`bench.release` 发出 `frequency=0, source=invalid` 并以 `invalid_clock` 结束。报告位于 `build/x64-release/validation/<ID>/results.json`，保留原始串口记录，未通过重试、放宽超时或跳过 CTest 将其改判成功。它们不证明 VFS 或页表事务断言失败，也不能直接归因于 QEMU。当前运行时失败仍待排查；相关宿主测试再次通过 **57/57**。

另外对 `arm64-relwithdebinfo`、`x64-release`、`riscv64-debug` 分别运行 `cmake --build --preset <preset> --clean-first --parallel 4`，三者干净编译均通过。重新生成的镜像各自通过 `mm.transactions`、`mm.permissions`、`users.vm` 专项，报告依次为 `1789055337050159000`、`1789055338287025000`、`1789055339719556000`。这些专项不覆盖上述时钟失败，不是完整 CTest 转绿的证据。

**MOSS-010 仍为部分完成：** 当前测试证明页表函数在稳定源、自有未激活目标条件下的分配失败契约。接口尚依赖调用方排除并发修改，统一 VMA/PTE/ref/TLB 锁与跨 CPU 生命周期仍属 MOSS-008/011/028。`sys_fork` 的页表错误传播已实现，但完整系统调用的逐点 OOM 专项尚未运行；页表 clone 成功后的 kernel-stack、VMA、FD 等后续失败仍需纳入整次 fork 的事务。没有以这些表级用例关闭整个 fork 或完整内核目标，实机与长期 SMP 验收仍待补。

### 3.18 首次用户调度的 IRQ 临界区（2026-09-11，工作区）

继续 MOSS-007/017，确认并修复一个会损坏首次用户返回现场的真实交错，不以普通启动偶然通过作为修复依据。

**根因与修复：** `CfsScheduler::context_switch_to_task` 原来先发布 current task、准备首次上下文、切换地址空间和内核入口栈，最后才屏蔽 IRQ。RV64 的 `set_user_kernel_stack` 写入非零 `sscratch` 后，如果此时从 S-mode 进入 IRQ，统一异常入口会将其当作用户来源栈进行交换。待恢复的初始 `CpuContext` 与新陷阱帧占用同一栈区，`sd tp, 256(sp)` 将用户 PC 覆盖成当前 hart ID。hart 0 会产生 `pc=0`；hart 2 对照产生 `pc=2`。这不是 ELF 入口值最初为零，也不是 COW 断言失败。

现在在发布 current task 之前屏蔽本 CPU 的 IRQ；保护范围覆盖上下文、地址空间、入口栈和汇编切换。返回时仅恢复调用者原有的 IRQ 使能状态，IRQ 调用者不能在陷阱帧恢复前被无条件重新开中断。改动在三 ISA 共用的调度路径中，RV64 栈设置接口补充该前置条件；`sys_execve` 的调用点已有显式关中断。没有新增板名、QEMU 地址或模拟器依赖。

**真实写入现场：** `build/riscv64-debug/diagnostics/first-user-7v4ry6vu/0001/gdb.log` 保留硬件观察点：用户 PC 从 `0x200000000` 变成 `2`，写入者为 `syscall_entry_point` 的 `sd tp, 256(sp)`，`sstatus.SPP=1`，`sepc` 指向仍在 S-mode 的栈发布函数；随后用户在地址 2 取指失败。此前不带断点的自然失败仍保留在 `first-user-f9tfl9ga/0027`（前 26 次到达 worker，第 27 次 `PC=0`）。最初报告 `1789054088760333000` 没有寄存器现场，因此不能声称本路径已证明是每一次历史 `PC=0` 的唯一原因。

新增独立回归 `scripts/check_riscv64_dispatch.py`：GDB 在生产栈发布函数的返回点设置真实 SSIP pending/enable，不修改内核代码、PC、栈数据或调度器实现；验证初始 PC 未改变、切换期间 IRQ 关闭，以及 SSIP 仅在首次 SRET 后以正确用户 PC/SP 进入真实异常入口，最后必须完成全部 `users.vm` 用例。软件 IRQ 的 pending/enable 语义依据 [RISC-V 64 Supervisor ISA](https://docs.riscv.org/reference/isa/priv/supervisor.html)。脚本使用已有 artifact reader、QEMU runner 和严格串口协议解析，冻结 kernel/initramfs/symbols 并记录 SHA-256；每次 fresh guest，第一次失败即停止并保留报告。它是需要 RISC-V 64 GDB 的专项入口，尚未加入默认 CTest，不把它计入默认测试数量。

```sh
uv run python scripts/check_riscv64_dispatch.py \
  --manifest build/riscv64-debug/moss-artifacts.json \
  --symbols build/riscv64-debug/bin/moss.test.elf --cpus 4 --runs 10
# 同一镜像再用 --cpus 1，或 --cpu rv64,sv48=false
```

环境为 QEMU 11.1.1 TCG、GDB 17.2、2 GiB RAM；`virt`/OpenSBI 装载地址仅属于上述专项 runner fixture。报告路径为 `build/riscv64-debug/dispatch-irq/<目录>/results.json`，各 guest 的串口及 GDB 现场在其编号子目录：

| 镜像与条件 | 报告目录 | 结果 |
| --- | --- | --- |
| 修复前，4 CPU，默认 Sv48 | `run-_m9opl74` | 首次 PC 被改成 2，专项失败 |
| 修复前，1 CPU，默认 Sv48 | `run-2o526_hw` | 首次 PC 被改成 0，专项失败 |
| 修复后，4 CPU，默认 Sv48 | `run-7fg12n67` | 10/10，包含 IRQ 时序检查及完整 users.vm |
| 修复后，1 CPU，默认 Sv48 | `run-q_qukbyk` | 10/10，包含 IRQ 时序检查及完整 users.vm |
| 修复后，4 CPU，Sv39 | `run-vig8w16h` | 3/3，同一镜像，包含 IRQ 时序检查及完整 users.vm |

修复前 RV64 Debug image SHA-256 为 `17b86cc71619491d9d1870d9d305fa27c91cffa529fe2be44c3fc4eb6afc4388`，修复后为 `b19256bbf48e53f356f0b70af71b3408b688508b9ec6716366c0d22eeb3a92ad`。不带调试器的后置启动循环 `build/riscv64-debug/diagnostics/first-user-hv92vdc0/results.json` 为 100/100 到达 worker；这个循环只证明到达用户执行，不能算作 100 次完整功能套件。旧镜像带“未处理缺页分支”断点的 100 次循环也未复现自然失败，说明断点会影响时序；修复依据是上述确定性交错的前后对照，不是重试到绿。

**三架构回归：** `uv run build.py --jobs 3` 的九配置 configure/build 全通过，完整 workflow **8/9**、CTest **20/21**。三架构九配置的 `users`、`users.vm` 均通过。宿主 pytest **121/121**，新增脚本 Ruff 与格式检查、改动行 clang-format 及 diff 检查通过。各报告为 `build/<preset>/validation/<ID>/results.json`：

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789058556614572000 | 1789058571568943000 | 不适用 |
| arm64-release | 1789058557674388000 | 1789058566914500000 | 1789058578854512000 |
| arm64-relwithdebinfo | 1789058559449795000 | 1789058568421515000 | 不适用 |
| x64-debug | 1789058605929820000 | 1789058627285295000 | 不适用 |
| x64-release | 1789058609642577000 | 1789058622808073000 | 1789058635901872000 |
| x64-relwithdebinfo | 1789058617151552000 | 1789058627790634000 | 不适用 |
| riscv64-debug | **1789058648884619000，mm.transactions 超时** | 1789058680175489000 | 不适用 |
| riscv64-release | 1789058673907584000 | 1789058685608673000 | 1789058698620711000 |
| riscv64-relwithdebinfo | 1789058676734790000 | 1789058688003835000 | 不适用 |

失败 guest 已 ready 且启动 worker，`map_preserves_existing` 通过，随后 `map_allocation_rollback` 在 5.012 秒超时，其后三例 not_run；没有捕获 PC 或断言失败。该矩阵与部分诊断循环并行执行，宿主压力、页分配耗尽速度或内核交错均未完成因果对照，不能擅自归为环境问题。同一镜像另一次定向 `mm.transactions` 报告 `1789058733949855000` 通过，但不抵消原失败，也没有放宽原期限。

- [x] 限定关闭：首次用户上下文在入口栈发布与汇编切换之间被本 CPU IRQ 覆盖的路径；真实 IRQ 注入前后对照已完成。
- [ ] 完整 TrapFrame/syscall/信号返回仍属 MOSS-007；跨 CPU 的原子取任务、on-CPU 交接、迁移与等待所有权仍属 MOSS-017/018，本地 IRQ 屏蔽不能替代它们。
- [ ] 上述 `mm.transactions` 超时、历史 ARM64 启动/wait 超时及 x86 时钟校准失败仍待独立查因；真机、全异常入口交错及长期 SMP 验收未完成。

### 3.19 原生 TrapFrame、fork 与信号返回（2026-09-14，`3461c749`）

- [x] `moss.abi:trap_frame` 定义各 ISA 的原生帧、GP/参数/返回值访问和用户状态白名单；所有字段偏移及总大小与汇编共享常量逐项静态断言。C 入口只接收有效帧指针，线程只在 syscall 或用户返回检查点借用它。
- [x] syscall 先写回结果，再在 syscall/IRQ/可返回用户异常出口检查信号；不再由汇编覆盖 handler 参数。RV64 保存完整 GP，x86 SYSCALL 构造与 IDT 一致的 IRETQ 帧，ARM64 删除不兼容的第二套 syscall 保存路径。
- [x] fork 从实际用户帧复制 GP；ARM64 分离完整用户快照与内核调度跳板，修复 x30 被跳板地址覆盖；x86 首次返回保留用户条件码，不再固定丢弃 CF。
- [x] 移除 init/exec 中共用的 ARM64 指令字节；`src/abi/src/sigreturn.S` 按 ISA 生成 RX 返回桩。信号帧 V2 序列化原生 GP，检查 PC/SP 用户域、状态白名单和 x86 MXCSR，保存/恢复 x86 legacy FP；仍不把普通复制称为 fault-safe uaccess。
- [x] 默认新增真实用户态 `users.frame`：有效帧/全部六参数、GP/条件码 fork、信号 handler 内嵌 syscall 后的 GP/返回值恢复；x86 另检查 handler 改变 FP 后恢复原状态。suite 容量由 16 改为 32，溢出自检随常量调整，拒绝保护保留。

**失败证据保留：** 旧 RV64 `native_frame` 报告 `1789392990073436000` 捕获 `frame=0x1ff`，不是内核栈；ARM64 `1789393808264973000` 的子退出码指向 x30；x86 `1789394012207023000` 的增强用例捕获 fork 丢 CF。原生返回桩修复前 RV64 `1789393643823636000`、x86 `1789393643851972000` 在 signal_return 超时，串口显示执行共用 ARM64 字节后的错误指令/地址。早期 x86 报告因 suite_capacity 在 ready 前停止，只算框架容量失败，不算 TrapFrame 运行证据。ARM64 `1789393931460233000` 使用了编译失败后残留的旧镜像，不作为修复后验收。

**提交前矩阵：** `uv run build.py --jobs 3`：九个 configure/build/test workflow 全通过（162.1 s），CTest **21/21**；宿主 `uv run pytest -q scripts/tests` **121/121**，Ruff 与 diff 检查通过。原始报告的 revision 保持改写前的运行时值（当前对应提交为 `16e51d5f`）、dirty=true，不回写成提交后的 SHA；对应源码随后提交为 `3461c749`。各报告路径为 `build/<preset>/validation/<ID>/results.json`：

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789394530915195000 | 1789394556420772000 | 不适用 |
| arm64-release | 1789394555145071000 | 1789394565341261000 | 1789394577090541000 |
| arm64-relwithdebinfo | 1789394556723693000 | 1789394563451235000 | 不适用 |
| x64-debug | 1789394574398580000 | 1789394601647936000 | 不适用 |
| x64-release | 1789394604935876000 | 1789394614483541000 | 1789394627074884000 |
| x64-relwithdebinfo | 1789394611011849000 | 1789394619524257000 | 不适用 |
| riscv64-debug | 1789394620691560000 | 1789394636139993000 | 不适用 |
| riscv64-release | 1789394662261567000 | 1789394669778572000 | 1789394681757791000 |
| riscv64-relwithdebinfo | 1789394664061012000 | 1789394671552789000 | 不适用 |

- [ ] 3.19 当时尚未覆盖全异常/抢占交错、全部 FP/TLS fork 继承、恶意/嵌套/备用信号帧、可恢复复制、CPU-bound 投递及 STOP/CONT/SIGCHLD；其中信号帧见 3.40、CPU-bound 见 3.66、基本 STOP/CONT 见 3.67，当前仍待完整 FP/TLS、异常交错及更广进程语义验收。
- [ ] 本轮全绿不取消 3.18 的 mm.transactions 超时、历史 ARM64 启动/wait 及 x86 校准失败，也不等于重新完成 IRQ 注入、真机或长期 SMP 验收。

### 3.20 用户复制异常恢复（2026-09-14，基于 `3461c749`）

- [x] 新增 `moss.process:uaccess` 共享接口，统一完整区间的用户域/VMA 读写准入；调用期间持有 Process 所有者。底层按 ISA 执行复制，返回未复制字节数；输入复制失败时清零内核缓冲区未复制尾部。
- [x] `src/abi/src/uaccess.S` 为用户操作数的实际 load/store 登记只读、自相对异常表；三架构缺页入口传递原生 TrapFrame，仅匹配的内核复制 PC 和用户地址可以转到恢复点。内核缓冲区操作数没有登记恢复点。
- [x] demand/COW 分配失败交回异常入口处理，允许共享复制返回失败并由 syscall 转为 `EFAULT`；普通用户不可恢复异常仍终止进程。原有 syscall 复制调用已接入共享接口。
- [x] 新增默认 `users.uaccess.allocation_fault`：真实 mmap 保留合法但未驻留的可写页，耗尽真实 PFA，再调用 clock_gettime 写出。检查 `EFAULT`、进程存活、PTE 仍未安装、释放压力后的页数恢复及同一地址重试成功；不 mock 分配器或故障 PC。

**修复前后证据：** 以下报告均在 `build/<preset>/validation/<ID>/results.json`。修复前串口记录内核用户复制遇到 OOM 后终止 PID 1，case 随后超时；修复后相同用例通过。报告保持实际运行时 revision/dirty/image hash，不改写为提交后的版本。

| preset | 修复前（case_timeout） | 修复后（passed） |
| --- | --- | --- |
| arm64-debug | 1789395097579673000 | 1789396191884195000 |
| x64-debug | 1789395098712892000 | 1789396191912766000 |
| riscv64-debug | 1789395079843119000 | 1789395851917794000 |

**提交前回归：** `NO_COLOR=1 TERM=dumb uv run build.py --jobs 3` 九个 configure/build/test workflow 全通过（158.0 s），CTest **21/21**；每个配置的默认功能包含 `users.uaccess`。宿主 `uv run pytest -q scripts/tests` **121/121**；全仓格式检查、新增模块文件的 clang-format 检查、runner Ruff 检查和 diff 检查通过。原始报告均基于 `3461c749`、dirty=true；本轮通过不取消 3.18 的间歇失败记录。

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789396307743705000 | 1789396322976302000 | 不适用 |
| arm64-release | 1789396308602584000 | 1789396317458047000 | 1789396329267466000 |
| arm64-relwithdebinfo | 1789396309807560000 | 1789396318523582000 | 不适用 |
| x64-debug | 1789396350173698000 | 1789396366978318000 | 不适用 |
| x64-release | 1789396352782328000 | 1789396362910295000 | 1789396375573153000 |
| x64-relwithdebinfo | 1789396358435391000 | 1789396367506679000 | 不适用 |
| riscv64-debug | 1789396407444576000 | 1789396425003863000 | 不适用 |
| riscv64-release | 1789396409285437000 | 1789396418079184000 | 1789396430373237000 |
| riscv64-relwithdebinfo | 1789396410819718000 | 1789396419489860000 | 不适用 |

- [ ] VFS read/write 和信号帧仍需迁移；输入复制/COW 的 OOM、部分跨页复制、恶意/嵌套信号帧尚无本轮专项验收。
- [ ] 复制允许部分前缀成功，不是事务；持有 Process 也不等于锁定 AddressSpace 或页表，不能替代并发 exec/unmap/COW 的 VM 生命周期协议。MOSS-002/003 整项不关闭。

### 3.21 VFS/信号安全复制与部分 I/O（2026-09-14，基于 `c74c3e12`）

- [x] `moss.process:uaccess` 对外返回未复制字节数，零代表完整成功；syscall 的 errno 转换保留在调用侧。输入失败仍清零未复制的内核缓冲区尾部。
- [x] 新增 `moss.vfs:buffer` 的有界 `InputBuffer`/`OutputBuffer`。内核调用者提供稳定内核存储，syscall 注入共享用户复制策略；FileOps 不再接收裸用户指针，VFS 不引入对 process 的依赖，也不增加堆分配或任意短 I/O 上限。
- [x] ramfs、pipefs、devfs 的现有 read/write 回调迁移到视图。ramfs offset、管道读写位置和可用字节只按实际复制前缀推进；首字节失败返回 EFAULT，部分成功返回已复制字节数。保留现有 EOF、只读 ramfs 和非阻塞管道行为。
- [x] 删除 `signal_copy` 的普通用户地址循环。信号帧与 x86 返回地址写出使用 `copy_to_user`，sigreturn 读回使用 `copy_from_user`；完整复制及帧检查成功后才提交恢复现场。未改变信号检查点的 `128 + signo` 退出策略。
- [x] 默认 `users.uaccess` 扩为九项：allocation_fault、write_fault、read_fault、partial_read、partial_write、partial_pipe_read、sigframe_fault、sigreturn_fault、devices。真实 PFA 耗尽覆盖输入/输出失败、4/8 字节跨页短复制、offset/管道剩余数据、输入尾部清零、备用栈写出失败及 sigreturn 读回失败；释放压力后检查可重试。devfs 检查 zero 的正常/部分/失败读取、console 写出失败，以及 null 不触碰合法未驻留缓冲区的行为。

**缺陷红灯证据：** 报告路径为 `build/<preset>/validation/<ID>/results.json`。用例先落地，再修生产实现。三架构故障 PC 均已符号化：ramfs_read、pipe_write 分别直接访问用户输出/输入；signal_copy 的写、读循环分别在 signal.cpp 原第 141、143 行触发故障。下面的信号读回红灯来自写出迁移后的中间阶段，不伪称为同一版镜像。

| preset | ramfs read 红灯 | pipe write 红灯 | 信号帧写出红灯 | sigreturn 读回红灯 |
| --- | --- | --- | --- | --- |
| arm64-debug | 1789397160755843000 | 1789397479168774000 | 1789399751019719000 | 1789400279490114000 |
| x64-debug | 1789397160788187000 | 1789397478854227000 | 1789400171632712000 | 1789400278428979000 |
| riscv64-debug | 1789397160736720000 | 1789397479229565000 | 1789399751011447000 | 1789400436091370000 |

**测试前置条件与未关闭失败：**

- x86 报告 `1789399751048613000` 在合并跨页测试中触发用户代码页取指缺页（PC=0x200002000），不是信号路径证据。userspace linker 增加 text 区间符号，压力测试开始前读取每个代码页；目标匿名数据页仍由内核检查为未驻留，不硬编码测试函数地址。
- ARM64 首次信号帧测试的退出码预期也曾误写为负信号码，已按现有检查点实现改为 `128 + SIGUSR1`。红灯依据是实际 signal_copy 故障 PC，而非错误退出码断言本身；内核退出策略未为测试改变。
- RV64 Debug 报告 `1789400280670714000` 的合并 partial_io 在 5 s 超时，同轮单次耗尽用例为 2.0～2.7 s；将三次耗尽拆成独立跨页用例，没有放宽预算。之后报告 `1789400574263859000` 又在首个 allocation_fault 超时，新用例均未运行，且没有停机 PC 证据，根因仍未定位。后续矩阵通过不取消这两份失败，也不把它们直接归因于宿主负载或 QEMU。

**完整回归：** `NO_COLOR=1 TERM=dumb uv run build.py --jobs 3` 九个 configure/build/test workflow 通过（177.2 s），CTest **21/21**。默认功能为 **13 套件/48 用例**，每个配置的 users.uaccess 九项均通过。宿主 `uv run pytest -q scripts/tests` **121/121**；全仓格式检查、新模块 clang-format、runner Ruff 及 diff 检查通过。下面 21 份原始报告均 finalized，revision 为改写前的历史值（当前对应提交为 `c74c3e12`）、dirty=true，未改写运行时 provenance/image hash。

| preset | functional | framework | benchmark |
| --- | --- | --- | --- |
| arm64-debug | 1789400691668343000 | 1789400720701503000 | 不适用 |
| arm64-release | 1789400702316033000 | 1789400716065800000 | 1789400729351502000 |
| arm64-relwithdebinfo | 1789400703142982000 | 1789400716068330000 | 不适用 |
| x64-debug | 1789400737610084000 | 1789400782316832000 | 不适用 |
| x64-release | 1789400759557543000 | 1789400775876334000 | 1789400789428980000 |
| x64-relwithdebinfo | 1789400762485254000 | 1789400776974079000 | 不适用 |
| riscv64-debug | 1789400798321803000 | 1789400847297282000 | 不适用 |
| riscv64-release | 1789400800985703000 | 1789400822744553000 | 1789400836409062000 |
| riscv64-relwithdebinfo | 1789400823508709000 | 1789400835455385000 | 不适用 |

- [x] 本轮尚缺的受控 COW OOM、重试与父子回收验收已在后续 3.31 补齐。
- [ ] 并发 exec/unmap/COW、AddressSpace/PTE/页引用生命周期仍未闭合；持有 Process 和借用缓冲区视图不等于锁定页或 VM。
- [ ] 信号特权字段攻击、全部嵌套/备用栈边界、console_read 真实串口输入故障未专项验收；本轮不关闭 MOSS-002/003，也不宣称所有用户访问路径均已穷尽验证。
- [ ] File/FD/管道的并发、访问模式、阻塞/EOF 和失败回滚仍归 MOSS-024～026；部分复制不是事务，不保证 PIPE_BUF 原子写入。历史间歇失败及 x86 SIMD 专项限制继续保留。

### 3.22 x64 PVH initrd 契约与启动失败闭合（2026-09-19，基于 `915ebdbf`，工作区）

- [x] x64 启动现在拒绝非零 PVH 保留字段、越过 4 GiB 早期恒等映射的完整模块表、空模块、非零模块保留字段，以及未被可用 RAM bank 连续覆盖的 initrd。相邻可用 bank 可以共同覆盖模块，RAM 洞、MMIO/保留区和溢出范围不能。
- [x] `initramfs` 的 newc 解析器校验全部十三个十六进制字段、文件名 NUL/边界、数据和 padding 边界、固定索引容量及必需 `TRAILER!!!`；失败会清空部分索引并保持未初始化，空但结构合法的 archive 交给启动策略报告缺少 init。
- [x] initramfs、`/validation.elf` 或 `/busybox.elf`、VFS 和初始进程建立前不再发布 `[boot] MOSS kernel boot completed`。缺失 initrd、格式错误、缺少必需 init 或初始进程创建失败均在完成标记前停止。
- [x] 新增 x64-only `moss-pvh-initrd` CTest。runner 冻结并散列同一生产 kernel/initramfs，依次执行七个真实 QEMU 场景；非法模块场景只在 QEMU 到达真实 ELF 入口后把 PVH 模块大小改为零，再让未修改内核继续运行，不使用测试专用内核或生产绕过。

**真实 PVH 区间证据：** 512 MiB 基线 archive 为 1,110,744 字节，QEMU 报告 `0x1fec8000..0x1ffd72d8`；追加 1 MiB 合法尾部 padding 后为 2,159,320 字节，区间移动为 `0x1fdc8000..0x1ffd72d8`；同一基线 archive 在 768 MiB RAM 下移动为 `0x2fec8000..0x2ffd72d8`。runner 同时检查日志大小等于实际文件大小、`end - start == size`、三个要求变化的区间确实不同，且运行前后源 artifact SHA-256 不变。

| 模式 | 报告 | 七场景 | 区间/源 hash 检查 |
| --- | --- | --- | --- |
| x64-debug | `build/x64-debug/pvh-initrd/1789799435146586000/results.json` | 全部 passed | true / unchanged |
| x64-release | `build/x64-release/pvh-initrd/1789799435135892000/results.json` | 全部 passed | true / unchanged |

**负向结果：** 无 `-initrd` 精确得到 `BOOT ERROR: PVH initrd module is required`；零长度 PVH 描述符精确得到 `BOOT ERROR: invalid PVH initrd module`；坏 newc magic 得到 `Error: Invalid initramfs archive`；结构正确但没有必需 init 得到 `Error: Required init executable is missing`。四项都记录 `boot_completed=false`；前两项先在早期硬件初始化输出精确 BOOT ERROR，后两项由内核启动策略明确 panic。生产 CPIO 源提取回归还覆盖非十六进制未使用字段、未终止文件名、截断数据和缺 trailer；生产 PVH helper 源提取回归覆盖模块表越界、模块保留字段、零长度、RAM 洞及 RAM 外范围。

**限定回归：** 九个 preset 的当前工作区均完成 configure/build；x64 Debug/Release 的 `moss-production-boot` 与 `moss-pvh-initrd` 各 **2/2**，x64 RelWithDebInfo 的新 gate **1/1**，ARM64/RV64 Debug/Release 的生产 boot 各 **1/1**。`moss-production-boot` 使用真实 BusyBox ash，实际 exec、管道/文件操作、子进程回收后命令和返回 shell 均通过。专项宿主测试 **3/3**。

不把额外全量结果伪报为全绿：`uv run pytest -q scripts/tests` 为 **353 passed / 8 failed**；四项是 macOS `AF_UNIX` 路径过长，四项依赖本机不存在的 Linux `os.sched_setaffinity`，均位于未修改测试。额外九 preset runner 的 ARM64 Debug 生产 boot 通过，但同时保留了 `vfs.smp` panic、`users.applications` 无进展和缺少 `gdb-multiarch` 三个非本项失败；其余超长 applications 流程在不再能为 MOSS-027 提供新证据后停止。因此本节关闭 MOSS-027/C1b，不扩大为 MOSS-028 或全仓回归通过。

### 3.23 ASID、信号状态与退出 FD 生命周期（2026-09-19，工作区）

本节重新沿当前源码核对了原审计的 MOSS-011、MOSS-021、MOSS-022。三项生产实现已在此前提交中落地，而本节更新前第 4 节仍保留原始“未修复”状态；本轮没有重写生产路径，只强化用户态回归并以当前 dirty 源码重新构建、运行。下面的关闭结论只覆盖对应不变量，不外推到 MOSS-012 的 VMA/PTE 事务、MOSS-017 的完整迁移协议或 MOSS-025 的一般 pipe 阻塞语义。

**实现复核：**

- MOSS-011：`user_space::allocate_asid()` 以 IRQ spin lock 保护 256 位活跃表，标签 0 保留给内核，1…255 是用户租约；耗尽返回 `ResourceExhausted`，不再回绕覆盖活跃所有者。`AddressSpace` 析构释放标签；ARM64 在归还前广播按 ASID 的 TLB 失效，RV64 每次 SATP 切换都失效，x64 当前未启用 PCID。锁使分配/释放线性化；这不是无锁 generation 方案。
- MOSS-021：信号状态由 `Process` 拥有，不再按绝对 PID 查询固定数组。fork 复制进程 disposition、线程 mask 与 altstack；exec 保留忽略动作、重置其他 disposition 和 altstack；退出随 `Process` 生命周期回收。
- MOSS-022：`do_exit()` 在拆地址空间和发布 Zombie 前调用 `Process::cleanup_files()`；该操作先摘下 FD table 再 `close_all()`/删除，析构仅作兜底，避免重复关闭。exec 只执行 close-on-exec 规则，不误关普通继承描述符。

**强化验证：**

- `mm.transactions/asid_leases` 在当前进程之外保持 254 个地址空间存活，验证所有 255 个用户标签唯一、下一次分配显式耗尽、隔项释放后只复用已归还标签，最终物理页计数回到基线；每次运行 511 项断言。
- `users.signals/pid_lifecycle` 仍顺序运行 300 个子进程，跨越 255 个用户 ASID 与旧 256 槽信号表边界；每个子进程在同一用户 VA 写入逐次唯一的非零模式，交替设置 CPU0/CPU1 affinity，睡眠后核对实际 CPU，并在八次重新调度中检查内容。父进程同址值必须始终为零，同时保留信号安装、投递与返回检查。
- `users.lifecycle/core_paths_recovery` 的 warmup 在 `waitpid` 之前读取 pipe 最终 EOF，直接证明子进程退出已关闭最后一个继承 writer；随后 1,000 个资源周期保留原有 wait-before-EOF 顺序，以免每周期额外的阻塞/唤醒掩盖 FD 回收测量。每 100 次精确比较 heap、页、进程/线程、描述符、文件引用及 VFS 池占用。

六个受影响 Debug/Release 构建均成功。下表报告均 finalized，取证时共同记录改写前的 revision（当前对应提交为 `915ebdbf6abfd5fdd894e2a2e99e30beebe3aeb0`）、dirty=true 与 source hash `af2d1442f941a79e901a0e3cbf5f5542cf93ba4f1df126d4e89c9c6aa2470531`；随后只更新了本节等交付文档，因此该哈希不是文档完成后的工作区身份：

| preset | `mm.transactions/asid_leases` 与 `users.signals/pid_lifecycle` | 默认 `users.lifecycle/core_paths_recovery` |
| --- | --- | --- |
| arm64-debug | `1789801308711624000`，通过 | 同报告，1,000 次 / 3,026 断言通过 |
| arm64-release | `1789801347726477000`，通过 | 同报告，1,000 次 / 3,026 断言通过 |
| riscv64-debug | `1789801463490433000`，通过 | `1789801038486023000`，30 秒预算在第 600 次稳定检查点超时 |
| riscv64-release | `1789801373375143000`，通过 | 同报告，1,000 次 / 3,026 断言通过 |
| x64-debug | `1789801398825575000`，通过 | 同报告，1,000 次 / 3,029 断言通过 |
| x64-release | `1789801435917554000`，通过 | 同报告，1,000 次 / 3,026 断言通过 |

RV64 Debug 的最终默认报告在 guest elapsed 29.644042 秒时已到第 600 次检查点，所有资源仍与基线相等，没有 EOF 死锁或泄漏证据。同一源码的显式 60 秒诊断报告 `1789801163232597000` 在 guest elapsed 40.080208 秒完成 1,000 次、3,026 项断言且资源完全恢复。该诊断说明当前障碍是默认时限下的吞吐，不替代默认 gate；仓库的 30 秒预算没有放宽。

宿主侧 `scripts/tests/test_kernel_validation.py` **124/124** 通过；userspace 变更的 clang-format dry-run 与全工作区 `git diff --check` 通过。这些宿主检查验证报告/runner 契约和代码形状，不替代上述真实 QEMU 结果。

因此 MOSS-011 与 MOSS-021 关闭：生产不变量、边界/耗尽检查和当前六配置真实用户态复用均有证据。MOSS-022 只记“实现已修复、验收部分”：五个默认配置和 RV64 Debug 加长诊断证明功能/回收，但原定默认六配置矩阵仍缺一项。原始失败报告和后续其他长循环任务继续保留。

### 3.24 brk/VMA/PTE 生命周期事务（2026-09-19，工作区）

本节关闭 MOSS-012 的限定契约：所有声称成功的 brk、匿名 mmap 和整段 munmap 都必须让 VMA 授权与实际 PTE 可达性一致；部分 munmap 继续明确拒绝。PROT_NONE/只读/NX 的 demand-fault 拒绝已在 3.16 落地，本轮没有复制另一套权限逻辑，重点补齐空堆、缩堆撤销、重新增长清零和增长冲突回滚。

**生产路径：**

- init 与 exec 现在都安装固定 `HEAP_START` 的空 HEAP VMA，`brk_base == brk_current == HEAP_START`；`HEAP_INIT` 只保留为 ELF 与堆之间的 64 KiB 排除窗口，不再提前授权 16 个页。VMA 准入拒绝其他起点的 HEAP 和第二个 HEAP，fork 仍复制唯一空/非空堆元数据。
- 新的 `LockedList::update_if_unless` 在同一次 IRQ spin-lock 持有期内选择精确旧 VMA、扫描新范围冲突并执行更新回调。`AddressSpace::resize_vma` 复用它；增长撞到 mmap/stack 时不执行回调、不改变 VMA 或 `brk_current`。
- 跨整页缩小时，回调在缩短 VMA 前逐页调用 `unmap_user_page`。该原语先清叶 PTE、执行架构 TLB 失效，再递减 COW 页引用、在最后引用时归还物理页，并剪除空用户页表。页内缩小明确保留所在硬件页及其尾部内容；这是当前 ABI，而不是伪造字节粒度撤销。
- 无调用者的 `allocate_user_heap` 辅助也改为同一空堆/resize 契约，避免未来重新引入重叠 VMA。当前地址空间模型没有共享地址空间的多 CPU 同时执行；page-fault lookup 到 map 的通用并发事务与跨 CPU shootdown 仍属于 MOSS-008～010，不能由本节单进程 brk 结果外推。

**红绿回归：** 新增 `users.vm/brk_lifecycle`，先确认初始 break 不可访问，再增长三页并写入模式；缩到一页加 37 字节后，完整离开的第三页必须故障，重新增长必须为零。随后在第四页放置匿名映射，尝试把 break 增长穿过第五页必须返回旧 break，保留映射内容且不授权中间缺口；缩回 base 后第一页故障，最终重新增长仍为零。固定数字都在用例旁说明页边界或冲突布局来源。

只加入用例、尚未修改生产路径时，ARM64 Debug 报告 `1789803020518526000`（source hash `cd9ae34486837d39e261b125ae9ec152639183e42cc2733026b75795618abd10`）保留为红例：前三个 `users.vm` case 通过，`brk_lifecycle` 以掩码 `0x14b52` 失败。置位项证明旧实现提前授权空堆、缩堆后页和旧内容仍可见、冲突增长被部分提交、间隙被授权，以及缩回/再增长仍看到旧字节；不是先写修复再构造“红例”。

修复后六个 Debug/Release 构建全部成功。3.26 的 ELF LoadPlan 验收落地后又以最终生产源码重跑：每个 preset 的 finalized 报告都包含 `users.vm` 四项、`mm.permissions` 七项、`mm.transactions` 九项、`users.exec` 二十八项及 libc/BusyBox 消费者，共 **6 套件 / 73 case**，全部通过。报告在执行时共同记录改写前的 revision（当前对应提交为 `915ebdbf6abfd5fdd894e2a2e99e30beebe3aeb0`）、dirty=true 和 source hash `c936891a8035d9aaaaead297cd85f5ab002b3dc07cd865edfad75804503cfe8b`；交付文档随后更新，因此该哈希是被执行源码身份，不是文档完成后的工作区哈希。

| preset | 最终 73-case 报告 |
| --- | --- |
| arm64-debug | `1789814154497644000` |
| arm64-release | `1789814177535478000` |
| riscv64-debug | `1789814194506681000` |
| riscv64-release | `1789814222503529000` |
| x64-debug | `1789814238346898000` |
| x64-release | `1789814264526648000` |

`mm.permissions/vma_boundaries` 还验证空堆只允许固定起点、重复堆拒绝、无冲突增长、冲突失败不调用更新回调、缩回空哨兵及精确移除。`mm.transactions/unmap_reclaims_tables` 在真实页表上检查清叶后页引用归零、相邻映射保持、重复 unmap 无害和 PFA 空闲页恢复。`users.libc`、`users.exec` 与真实 BusyBox ash 覆盖从空 break 启动后的分配、exec 及 shell 消费者，不以单一 syscall case 代替集成路径。

并行启动三个 Debug runner 的早期报告 `1789803823431979000`、`1789803823427498000`、`1789803823427213000` 出现默认 case/guest 超时；随后按 preset 串行、保持原 5/30/60 秒预算的同源码报告通过。RV64 Debug 串行报告 `1789803979141898000` 的 exec OOM rollback 也曾在 5.010 秒越界，单独默认预算重跑 `1789804114118442000` 通过。这里保留这些失败并只把串行成功作为功能证据；没有放宽仓库阈值，也不声称精确定位了宿主负载波动。

宿主 runner 测试 `scripts/tests/test_kernel_validation.py` **124/124** 通过。MOSS-012 因此按上述当前模型关闭；不包含部分 munmap、同地址空间多线程并发 fault/resize、一般 COW/fork OOM 原子性、真实硬件或 RelWithDebInfo。

### 3.25 exec 准备/提交与逐级失败回滚（2026-09-19，工作区）

本节关闭 MOSS-015 的当前契约。原审计所述“先释放旧页表、提前改名”已经与实现不符：`sys_execve` 先复制全部用户输入并构造独立映像，直到没有可失败准备工作后才提交。后续 MOSS-016 的通用 ELF LoadPlan 与边界页验收另见 3.26；两项仍以各自证据关闭。

**生产路径：**

- 路径、argv 和 envp 在旧地址空间仍活动时完整复制；128 个合计字符串和含 NUL 的 16 KiB 是显式 Moss ABI，坏指针、缺少终止符与超限分别返回 EFAULT/ENAMETOOLONG/E2BIG。参数快照不再使用 OOM 会 panic 的普通 `new`，而是通过 `RuntimeHeapAllocator::allocate_aligned` 加 placement construction 建立可失败 `unique_ptr`。
- immutable CPIO ELF 借用只读 backing；可写 ramfs ELF 在 namespace lock 内一次性复制到 `ExecutableImage`。其对象和 `SharedPtr` control block 都通过 `try_make` 独立失败，映像字节也显式检查分配结果；control block 失败会由临时 `unique_ptr` 释放已构造对象。
- header/segment 检查后创建独立 `AddressSpace`，逐项加入 LOAD、sigreturn、stack 与固定空 HEAP VMA，再分配并通过物理映射填充完整启动栈。任一失败只析构 prepared ownership；旧 AS、用户栈、进程名、信号和 FD table 尚未改变。
- commit 先屏蔽 IRQ 并切换 TTBR0/SATP/CR3，再把非空 prepared owner 交给 `Process`；旧页表此后才析构。随后执行 close-on-exec、改名、信号/altstack 重置和不可失败的上下文赋值并直接 `switch_to_user`。当前 commit 段没有可恢复失败点，因而没有用“半提交后杀进程”替代错误返回。

**逐级真实压力：** `users.exec/allocation_rollback` 保留根页、stack leaf 和各级中间页表的真实 PFA 预算；夹具现在只耗尽 PFA 一次，再逐轮多释放一页，仍给出完全相同的 0…N 页失败点，最终一次释放并与完整资源基线比较。它还显式检查不存在文件、损坏入口、旧 AS 指针/root hash/name、栈 canary、FD offset，以及压力解除后的成功 fork/exec。

新增 `mutable_snapshot_rollback` 先把真实 `/validation_child.elf` 复制成可写 ramfs `/exec-copy.elf`，再对六个独立 heap 边界逐一施加真实耗尽：参数块、映像对象、共享 control block、映像字节、地址空间，以及至少已有一个节点的部分 VMA 列表。每次必须返回 ENOMEM，保持旧 AS 身份/root hash/name、canary 与连续 FD offset，并在释放探针后让 heap、物理页、进程/线程、用户/栈页、描述符/文件引用和 VFS pool 精确回到基线。64 KiB 起逐级减半的 heap 压力先消耗大块再封住目标大小碎片；它改变夹具成本，不替换目标分配结果或放宽 5 秒阈值。

成功语义由当前矩阵中的 `users.libc/static_runtime` 继续覆盖：普通 FD 跨 exec 保留，FD_CLOEXEC 只在成功提交时关闭；失败的 missing exec 不改变它们。可写 ELF 成功启动后会截断并删除自己的 backing，证明执行映像由独立快照持有。3.23 的生命周期循环还在重复成功 exec/exit/reap 后精确比较页和对象资源；生产 `set_address_space` 的所有权顺序与这些回归共同覆盖旧地址空间回收。

**红绿证据：** 第一个新 heap 阶段在修复前真实触发 fatal `operator new`，ARM64 Debug 报告 `1789807628141897000`（source hash `3005e7829f49bcc54ee09945f0bcce53eb8dfc8aac4bab2fe182d44659cffcb0`）记录 `mutable_snapshot_rollback` 的 `unexpected_kernel_panic`，回溯精确落在 `make_unique<Arguments>`。改成可失败参数分配后，报告 `1789807781399619000` 进入共享 control-block 阶段，但旧夹具用 16 字节块填满并逐块释放整个 8 MiB heap，在 5.017 秒达到默认超时；这是保留的夹具成本失败，不是将超时改长。分层压力后，隔离默认预算报告 `1789807979527823000` 的 13/13 exec case 全通过，其中页表回滚 0.931 秒、六级 heap 回滚 0.069 秒。

3.26 落地后的最终六个 Debug/Release 构建均成功；与 3.24 共用的最终报告各含 **6 套件 / 73 case**，全部通过并共同记录执行时 source hash `c936891a8035d9aaaaead297cd85f5ab002b3dc07cd865edfad75804503cfe8b`：

| preset | 最终报告 |
| --- | --- |
| arm64-debug | `1789814154497644000` |
| arm64-release | `1789814177535478000` |
| riscv64-debug | `1789814194506681000` |
| riscv64-release | `1789814222503529000` |
| x64-debug | `1789814238346898000` |
| x64-release | `1789814264526648000` |

最终宿主 `scripts/tests/test_kernel_validation.py` 与 `scripts/tests/test_userspace_build.py` 合计 **134/134** 通过。MOSS-015 因此按当前单线程进程/独立地址空间模型关闭；多线程共享地址空间的 exec/fault/unmap 互斥仍留给 MOSS-002/008～010。静态 ELF 子集、动态段拒绝和边界页语义由 3.26 单独验收。

### 3.26 不可变 ELF LoadPlan 与边界页语义（2026-09-19，工作区）

本节关闭 MOSS-016 的当前静态 ELF 子集。`build_load_plan` 在创建地址空间前一次性验证 ELF64 header 和最多 64 个 program header，将每个 PT_LOAD 固化为页范围、文件 backing 范围和最终权限；后续 VMA 构造只读消费该计划，不再重复 program-header 算术。文件大小、用户范围、页圆整和 file-prefix 均使用减法式上界检查；入口必须位于可执行段。W+X、保留的 sigreturn/stack/heap 区、LOAD 共享页、PT_INTERP/PT_DYNAMIC 和未知 flag 均返回 ENOEXEC。

PT_TLS 不单独产生 VMA。纯 NOBITS TLS 只保留为静态 runtime 元数据；存在文件模板时，其内存区间、文件区间和 VA/file 平移必须完全落在同一已验证 PT_LOAD 内。线程指针和完整 TLS 继承不是本项承诺，仍属于 userspace runtime 与 MOSS-014；这里保证 loader 不把孤立 file-backed TLS 当成已映射数据。

正向 `/boundary_load.elf` 在真实 child 后追加两个与原映像绝对平移不同的非页对齐 PT_LOAD。RX 段的文件内容跨页，RW 段包含 BSS 并跨页；child 核对页前缀、文件尾、BSS 和圆整页尾的实际字节，执行目标 ISA 的 `return 42` 指令，直接写 RW BSS，并分别要求 RX 写入和 RW 执行在 fork child 中以 SIGSEGV 终止。这样同时验证 demand fault 的 backing offset/长度、零填充和最终 PTE 权限，不以 exec 成功代替内容检查。

负向集合共有 17 个独立映像：无效入口、错误 phentsize、`filesz > memsz`、截断 header/table、文件回绕、内核地址、地址回绕、页内 offset 不一致、非二次幂对齐、保留区、LOAD 页重叠、65 个 program header、RWX、PT_DYNAMIC、PT_INTERP 和孤立 file-backed TLS。拒绝 probe 使用 `must-reject` argv；若 loader 错误接受，新的 child 会以启动错误码退出，不能再与“ENOEXEC 后旧进程退出 37”混为成功。

该 oracle 修复实际暴露了此前被隐藏的接受路径。ARM64 Debug `1789813438676220000` 在前 16 个拒绝 case 通过后单独失败于 `rejects_tls`。粗暴拒绝全部 PT_TLS 的诊断 `1789813531418854000` 又使真实 mlibc 的 `exact_combined_count` 失败，证明合法 file-backed TLS 不能一刀切。随后 `1789813725768099000` 暴露 containment 先减后判导致的无符号下溢；六份 `1789813880514573000`～`1789813919429130000` 则证明把纯 NOBITS TLS 也要求落入 LOAD 会破坏真实 BusyBox。最终策略只约束 file-backed TLS，并保留这些红报告而不把它们改写成通过。

最终六个 Debug/Release 构建均成功。以下串行报告各含 **6 套件 / 73 case**：`users.exec` 28 项、`users.vm` 4 项、`mm.permissions` 7 项、`mm.transactions` 9 项、`users.libc` 2 项和 `users.busybox` 23 项；全部通过、无 not_run，并共同记录改写前的 revision（当前对应提交为 `915ebdbf6abfd5fdd894e2a2e99e30beebe3aeb0`）、dirty=true、source hash `c936891a8035d9aaaaead297cd85f5ab002b3dc07cd865edfad75804503cfe8b`：

| preset | 最终 73-case 报告 |
| --- | --- |
| arm64-debug | `1789814154497644000` |
| arm64-release | `1789814177535478000` |
| riscv64-debug | `1789814194506681000` |
| riscv64-release | `1789814222503529000` |
| x64-debug | `1789814238346898000` |
| x64-release | `1789814264526648000` |

宿主 runner、fixture 打包与三 ISA vendored userspace 构建测试合计 **134/134** 通过。一次较早的 ARM64 Release 全矩阵报告 `1789811660833369000` 在进入 `mm.permissions` 前因 4 个从核仅 3 个 online 而启动 panic；同配置专项 `1789811773578266000` 和上述最终完整报告均通过，因此保留为 MOSS-017/018 范围的 SMP 启动诊断，不归因于 LoadPlan。

当前契约仍只接受固定地址 ET_EXEC 静态子集；动态解释器、动态重定位、共享 LOAD 页和内核负责的 TLS 初始化被拒绝或不在范围内。本节的专项六报告未覆盖 RelWithDebInfo；后续 3.27 的九 preset 普通 functional 矩阵补齐了该构建类型，但真实硬件和多线程共享地址空间并发 exec/fault/unmap 仍未覆盖。关闭 MOSS-016 表示上述有限子集及明确拒绝策略已验收，不表示任意外部 ELF 均可执行。

### 3.27 九 preset CTest 错误修复与收口（2026-09-19，工作区）

MOSS-016 完成后串行执行全部九个 CTest preset。首个 ARM64 Debug 运行保留了三个红项，而不是直接重跑覆盖：`moss-applications` 报告 `1789815040270100000` 的 0/10 周期检查点资源完全相等，但 runner 在最终串口回放时漏传本次 `lifecycle_cycles=10`，错误按默认 1,000 周期拒绝；`moss-framework` 报告 `1789815056415011000` 的 `self.panic` 尚未进入 validation ready，第四个从核停在启动期 WFE，CPU0 以初始化超时 panic；`moss-console-input` 的 `run-k0tdvahz` 在启动 QEMU 前因 CMake 硬编码本机不存在的 `gdb-multiarch` 失败。

三项分别修复其真实原因。串口回放现在复用当前 guest 已计算的 lifecycle 周期数；ARM64 从核在定时器和 IRQ 尚不可用的 Active 握手阶段用 `cpu_yield()` 轮询，不再依赖一次可能无法唤醒 QEMU 11.1.1 多线程 TCG 宿主线程的 SEV/WFE；发送侧只保留与 acquire 轮询配对的 release 状态发布，旧 DSB/SEV 已没有睡眠消费者并被删除。CTest 配置在 configure 时要求并解析 `gdb-multiarch` 或 `gdb`，当前工作区选择 `/usr/local/bin/gdb`，不再硬编码 Linux 包名。没有关闭测试、放宽 deadline、改成单线程 TCG 或把启动 panic 当成预期 self-test panic。

三个红项先单项通过，随后九个配置重新 configure/build 并串行完成 **43/43 CTest**：

| preset | CTest | 总时长 | 最终 functional 报告（171 case） |
| --- | ---: | ---: | --- |
| arm64-debug | 5/5 | 98.76 s | `1789817091021342000` |
| arm64-release | 5/5 | 71.34 s | `1789817203567493000` |
| arm64-relwithdebinfo | 4/4 | 63.75 s | `1789817294018303000` |
| x64-debug | 5/5 | 105.71 s | `1789815900880040000` |
| x64-release | 6/6 | 79.80 s | `1789816020589431000` |
| x64-relwithdebinfo | 5/5 | 69.46 s | `1789816137722556000` |
| riscv64-debug | 4/4 | 117.06 s | `1789816220220585000` |
| riscv64-release | 5/5 | 72.12 s | `1789816361313349000` |
| riscv64-relwithdebinfo | 4/4 | 64.80 s | `1789816456994123000` |

每份 functional 报告均为 23 套件、171 case 全部通过且无失败 guest；Release 的 13 项 benchmark、x64 的 PVH/initrd、普通 production boot 和 ARM64 Debug 受控首读也全部通过。最终受控首读证据为 `run-3p24rz28`，11 个 shell/exec/wait 步骤完成。修改后的宿主回归为 runner **126/126**、硬件与 production probe **19/19**；Ruff、修改行 ClangFormat 和 `git diff --check` 通过。

启动轮询只关闭此次可复现的 CTest 前进性错误，不代替 ARM 实机覆盖、启动压力循环或 MOSS-017/018 的完整调度/等待验收。九 preset 的普通通过也不满足 30 分钟稳定性、性能门禁、网络或持久存储范围。

### 3.28 MM 初始化发布与 affinity 返回契约（2026-09-20，基于 `eea4752e`，工作区）

MOSS-030 原实现先以 CAS 把单一 `initialized_` 布尔值设为 true，之后才分配并写入 `instance_`；并发调用者可以据此提前返回成功，而实例仍为空。当前实现改用 `Uninitialized`、`Initializing`、`Ready`、`ShuttingDown` 四态原子状态机：初始化竞争者等待构造者发布 Ready，关闭与初始化互斥，实例指针以 release 写入后才 release 发布 Ready，读取 Ready 使用 acquire。未实现的 allocation-info、prefault、usage advice、reclaim/compaction、NUMA 和 huge-page 操作同时改为 `MMError::NotSupported`，不再返回空成功或固定基页大小。

验证镜像沿用现有弱观察点模式，在实例已经发布而 Ready 尚未发布的唯一边界记录状态；生产镜像观察点为空，不替换分配或同步。`mm.initialization_publication` 检查该边界看不到 Ready、能取得实例，且启动完成后 Ready 可见。故意把 Ready 移到观察点之前时，报告 `1789911285744141000` 以 3 项通过、1 项失败变红；恢复正确顺序后报告 `1789911357350730000` 通过。该证据关闭“Ready 早于实例”的发布顺序子问题；没有据此宣称高级内存统计、Buddy 占位查询、共享映射或运行期任意借用与 shutdown 并发已实现。

随后 ARM64 Debug 默认 CTest 首轮报告 `1789908683631496000` 同时暴露 `users.signals/pid_lifecycle` 断言和 `users.lifecycle` 30 秒超时。信号用例原先在 `sched_setaffinity()` 后用 1 ms nanosleep 间接等待迁移；宿主负载使 deadline 在真正阻塞前过期时，线程仍可在已被新 mask 排除的 CPU0 上继续执行。新增的直接返回后 CPU 断言把旧行为稳定为 cycle 1 红例（`1789910138455376000`）。调度器现在复用 sleep handoff：先在源 CPU 保存 continuation，bootstrap 再把线程发布到 mask 允许的目标 CPU，系统调用只在目标 CPU 重新调度后返回，避免远端在源端仍写上下文时恢复同一线程。

修复后的单例 `users.signals` 报告 `1789910546894653000` 通过，与原复现负载一致的 32 个客体、8 路并发压力为 32/32 通过。最终 ARM64 Debug CTest 为 **5/5**、139.75 秒；functional 报告 `1789911561500158000` 的 24 个 guest、180 case 全部通过，framework 报告 `1789911672427670000` 通过。`users.lifecycle` 在最终普通串行环境中通过，未放宽 30 秒 case deadline。runner 单测 126/126、MM 定向 lint、Ruff 与 `git diff --check` 通过；全仓 lint 仍有本工作区既存诊断，不能据这些定向结果宣称全仓 lint 通过。

本节仅验证 ARM64 Debug 的调用线程自身 affinity 收紧和 MM 初始化发布边界。其他进程/线程的 affinity、一般抢占与 load-balancer on-CPU 所有权仍属于 MOSS-017；MOSS-030 当时缺少的三架构矩阵与 shutdown 借用边界由 3.29 继续闭合。

### 3.29 MOSS-030 能力契约闭合与 applications 前进性修复（2026-09-20，基于 `eea4752e`，工作区）

MOSS-030 的剩余占位能力已按“真实实现或明确拒绝”收口。BuddyAllocatorV2 的 initialize/compact/watermark/pressure/fragmentation/statistics 接口改为带 `BuddyError::NotSupported` 的结果；UnifiedMemoryManager 的 reallocate、压力/性能、counter reset、history dump 和 leak report 等未实现接口返回 `MMError::NotSupported`，默认压力为 `UNKNOWN`，不再伪造 LOW、100% 成功率或零统计。启动日志只报告 memory ready，并明确 pressure unsupported；真实布局诊断来自 PFA，而不是固定页大小。公开的 `UnifiedMemoryManager::get_instance()` 原始借用已删除，发布边界测试只接收 opaque 指针，因此 shutdown 期间没有对外逃逸的 singleton 引用。

IPC 共享区 create/destroy/stats 使用实际分配与对象表，live direct-map region 的 sync 验证真实对象状态；尚未建立进程地址空间映射所有权的 map/unmap/process-mapping cleanup 统一返回 `NotSupported`。进程 IPC 清理不会因这个已知 unsupported 分支跳过实际共享区回收。原先 host shared-memory 回归为 **2 failed / 4 passed**，ARM64 Debug 报告 `1789912745979019000` 的 `mm.unsupported_contracts` 为 **5 passed / 4 failed**；修复后该用例扩展到 **27/27**，同时核对错误码、输出地址不变及 PFA/heap 统计无副作用。

最终九份 functional 报告均含 24 个通过 guest，且 `mm.unsupported_contracts` 为 27/27：ARM64 `1789917623340436000`、`1789917723149759000`、`1789917793935042000`，x64 `1789917855339589000`、`1789917963346620000`、`1789918043921536000`，RV64 `1789918114298668000`、`1789918230081591000`、`1789918300552788000`。相关 MM/IPC 文件的反向文本审计未再发现固定成功映射地址、假 LOW/HIGH/100% 或公开 Unified singleton 借用；索引对精确路径无相关缺口，已对 `validation.c` 的已标记 parse-partial 范围补做源文件核对。

九 preset CTest 首轮在 ARM64 Release 的 `moss-applications` 暴露默认 30 秒无进展失败，报告 `1789914050302540000` 只到 cycle 0。有效的 20 秒反馈环也以 `1789914758029681000` 复现；两次暂停分别落在定时器打断用户态 slab 分配和用户态 `mlibc::putenv`，并非固定内核死锁位置。根因是十个包含多次 BusyBox exec 的周期之间只有末尾检查点：仍在执行的 TCG guest 会被整段误判为无进展。userspace、kernel validation 与 host parser 的 application cadence 同步改为 5，在保留十个周期和 30 秒 deadline 的同时报告 baseline/midpoint/completion；协议单测先红后绿，20 秒反馈环随后连续 **6/6** 通过，首份为 `1789915654570534000`，三次资源快照一致。

收尾验证为 runner/shared-memory host 测试 **132/132**，九个 Debug/Release/RelWithDebInfo 构建全部成功；最终工作区的串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。各 applications 项均使用默认 30 秒进度门槛，在 10.98～17.90 秒内通过，没有以放宽 timeout 覆盖原失败；最终 ARM64 Release applications 报告为 `1789917759977009000`。本项涉及的 6 个生产翻译单元通过定向 Clang-Tidy，相关 C/C++ 格式、Ruff 与 `git diff --check` 通过；全仓 lint 仍有 drivers/FDT/syscall/旧 validation 代码共 8 个翻译单元的既存诊断，故不宣称全仓 lint 已通过。

本项关闭的是公开能力的诚实契约，不表示 NUMA、huge page、reclaim/compaction 或进程共享映射已经实现；这些接口仍明确 Unsupported，未来实现必须另行建立所有权、回滚和并发验收。MOSS-017/018 及一般 VM 生命周期问题也不在本结论内。

### 3.30 MOSS-001 用户态内核映射隔离验收（2026-09-20～21，基于 `0cab79d1`，工作区）

生产页表的 supervisor-only、W^X 和内核共享子树修复提交为 `38aa678f`，本轮已核对其 `set_table` 用户权限参数及 `build_kernel_entry` 按链接段选择 KERNEL_RX/KERNEL_RO 的实际 diff；本节补齐该实现剩余的受控用户异常验收。

`users.vm` 新增 `kernel_text`、`kernel_rodata`、`kernel_data`、`kernel_page_table`、`kernel_mmio` 五项。每项使用四个独立子进程，分别读写目标的 identity mapping 和 high direct-map alias，合计 20 次真实用户态违规访存。地址由验证镜像的私有控制接口按运行时链接段、当前进程根页表和固件发现的中断控制器取得；不硬编码板级物理地址，也不向生产 syscall ABI 增加内核地址查询。准备阶段检查对象确实属于对应链接段，并遍历活动用户页表（ARM64 高地址使用 TTBR1 根）确认目标存在、物理地址一致且叶子为 supervisor-only，避免未映射地址制造假隔离结果。

每次违规操作必须以当前 Moss 的负 SIGSEGV 退出码终止子进程，成功读写会走不同的失败退出码。父进程随后检查 PID、合法用户页的读写及原有数据，验证端检查目标内容、独立 data/rodata 哨兵和根页表描述符哈希；哈希沿用已有规则，仅忽略硬件 A/D 更新。用例与原 `mm.permissions` 最终 U/S、W^X、RO/NX、共享页表生命周期检查共同验收，不能只凭没有 panic 判成功。

MMIO 测试只使用当前验收机型的无中断消费寄存器：ARM64 GICv2/v3 的 GICD_TYPER（偏移 4，32 位只读，见 [Arm GIC-600 TRM](https://documentation-service.arm.com/static/5e7ddb7fa3736a0d2e8619bb)），x64 Local APIC version（偏移 `0x30`，见 [Intel SDM 的 Local APIC Register Map](https://cdrdv2-public.intel.com/868137/325462-089-sdm-vol-1-2abcd-3abcd-4.pdf)），以及 RV64 PLIC 保留 source 0 priority 槽（[PLIC 规范](https://docs.riscv.org/reference/plic/plic-priority.html)、[QEMU SiFive PLIC 的读零/忽略写实现](https://github.com/qemu/qemu/blob/master/hw/intc/sifive_plic.c)）。MMIO 的设备边界是上述 GIC/APIC/PLIC 配置，不外推到 BCM2836 或任意真实硬件。

首轮 ARM64 Debug 报告 `1789919504581037000` 在进入测试前准确拒绝 `case_capacity`：新增五项超过旧 192 槽静态注册表。注册容量改为 256，覆盖当前 209 项宿主目录并保留有界余量；这是测试元数据容量，不是扩大内核资源池掩盖泄漏，原容量溢出自检继续保留。另修正仅 ARM64 使用的局部类型别名在 x64 严格构建中的 unused 告警。

反向对照将 `kernel_data` 的低地址读写临时指向合法用户页，两次操作均成功并走失败退出码：ARM64 Debug 报告 `1789919682639066000` 在该项以 `mask=0x2`、1 个失败断言变红，其余已经执行的隔离检查不变。该对照验证退出结果判定能拒绝成功访问，不声称重建了历史内核 U/S 缺陷。临时变异已撤回。初步正式用例通过报告：ARM64 Debug `1789919738999121000`、x64 Debug `1789919699118321000`、RV64 Debug `1789919768991227000`；宿主 runner 测试 126/126。

3.11～3.12 的旧红例报告在本轮构建目录中已不可读取，历史记录仍保留。本轮另在生产 `build_kernel_entry` 中临时给 x64 data 起始页加入 USER 位：`1789921161630954000` 的 `mm.permissions/kernel_mappings` 以 3 个结构断言失败变红。撤回该生产权限变异后，`1789921206131163000` 的 `mm.permissions`、`users.vm` 全通过；验证镜像 SHA-256 恢复为 `ca7a721d70eac521cabe13ce97b11cbe2245182906dc122c7fa645aa6fc6eade`，与下面完整矩阵的 x64 Debug 镜像完全一致。生产页表文件无遗留 diff。

最终加入链接段归属断言后的九 preset 构建全部成功；完整串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。每份 functional 报告均有 24 个通过 guest、186 个通过 case，其中 `users.vm` 为 9/9，`mm.permissions` 为 7/7。九份串口分别核对到五类对象各四次、合计 20 次真实页故障；x64 的读/写错误码分别为 `0x5`/`0x7`，明确是 present 页上的用户权限违例，RV64 为 load/store page fault `0xd`/`0xf`。报告位于 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789919926755906000` | `1789920034641756000` | `1789920117540051000` |
| x64 | `1789920187253389000` | `1789920302541605000` | `1789920392114279000` |
| RV64 | `1789920467665838000` | `1789920592715390000` | `1789920672897478000` |

同一镜像另跑 `mm.permissions` 和 `users.vm`：RV64 Debug/Release 的 `--cpu rv64,sv48=false` 报告为 `1789920781080582000`、`1789920845965953000`，ARM64 Debug 的 `--machine virt,gic-version=3` 报告为 `1789920847954001000`，全部通过；各自镜像 SHA-256 与上表默认配置一致。新增用例沿用普通 5 秒 case deadline，applications 仍为 30 秒进度门槛，本轮没有放宽 timeout 或引入自动重试。

据此关闭 MOSS-001 和 B1b 的当前三架构页权限与受控用户异常隔离验收。Ruff、两份修改过的 C/C++ 源文件格式和 `git diff --check` 通过。定向 Clang-Tidy 检查仍在 `validation.cpp`、`validation.c` 的既存代码报告 braces、enum 初始化、整数乘法扩宽和嵌套条件诊断；新增隔离代码未命中诊断，不据此宣称全仓 lint 通过。MOSS-002/003 的 syscall/uaccess、伪造信号返回和并发 VM 生命周期仍是独立待办，也不据此宣称真实硬件或完整混合内核隔离已经实现。

### 3.31 COW OOM 的复制恢复与共享页生命周期验收（2026-09-21，基于 `0cab79d1`，工作区）

生产修复 `c74c3e12` 已使 `try_cow_fault` 在分配失败时返回异常入口，由原生用户异常终止进程或由共享 uaccess fixup 返回复制失败。本轮补齐其 COW OOM 专项验收，并在失败分支旁注明不变量：分配成功前不得放开原 PTE 写权限、递减共享页引用或改变数据。没有替换 allocator、手工伪造页引用或给生产 syscall 增加测试控制。

`users.uaccess` 默认目录新增三项（总计 12 项）：

- `cow_copy_fault`：真实 fork 保持父子两个映射共享同一驻留页，耗尽 PFA 后，`clock_gettime` 输出和文件 `read` 返回 EFAULT，文件 offset 不前进；同页输入复制仍成功。释放压力后，同址 `read` 成功并恰好分配一个新页。
- `cow_partial_read`：子进程先将前一页变为私有可写，后一页仍为真实双引用 COW；跨页八字节 `read` 在 OOM 下仅复制前四字节并仅推进四字节 offset，释放压力后从剩余位置继续。逐字节检查完整目标页，验证新页保留未覆盖的原内容。
- `cow_user_fault`：在同样的真实 COW/PFA 耗尽条件下直接执行用户态 store，只终止该子进程；父进程 reap 后释放压力，仍能读取原内容并继续写入。

私有验证控制 `52..57` 在各阶段核对父子 PTE（只忽略硬件 A/D）、原物理页整页内容哈希、精确引用计数和 PFA 空闲页数。失败必须保持双引用与只读 COW；恢复后的新页引用为 1、原页仅归父进程，所有其他 PTE 属性保持。父进程保留管道门控，先让 wait 输出栈私有且驻留，才允许子进程耗尽内存。验证夹具不跨控制调用保留 Process 所有者，避免阻止真实回收；reap 后对比 fork 前的 heap、PFA、进程/线程、用户/栈映射、FD、File 引用及 VFS 池完整基线。

ARM64 Debug 首轮 `1789922481787423000` 为 12/12。随后仅在生产 COW OOM 分支临时错误地清 COW、放开共享页写权限并返回成功：`1789922555328813000` 的 `cow_copy_fault` 以 **8 个失败断言**准确变红，后两项按失败即停止策略标记 not_run。这是权限/内容不变量的变异对照，不是声称重建了历史修复前的整个内核。变异已撤回；恢复后的镜像 SHA-256 为 `76719173ac36d2e2b6727f601ddcf358bdd02794f50e79443358249c41881817`，validation initramfs 为 `77965fc584ecc99f35ba6b4c6df35352eb9f907ca1f1848db8ecaf5eb4efdfb4`，均与变异前一致。

恢复后的定向 `users.uaccess` 报告：ARM64 Debug `1789922635756792000`、x64 Debug `1789922642463129000`、RV64 Debug `1789922651088493000`，均 12/12 通过，沿用默认超时。直接写目标页的原生异常分别为 ARM64 lower-EL data abort、x64 present/user/write protection fault `0x7`、RV64 store page fault `0xf`。ARM64 终止路径仍沿用泛化的 `no VMA for address` 文案，不能据此误判缺 VMA；本例的可写 VMA、驻留双引用 COW 和 PFA 零空闲均已在故障前检查。

最终九 preset 构建全部成功，完整串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。每份 finalized functional 报告均为 24 个 guest、189 个 case 全通过，`users.uaccess` 为 12/12，新增三项无失败或跳过；九份串口均核对到目标页的实际用户写故障。报告位于 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789922699029198000` | `1789922809635458000` | `1789922891607662000` |
| x64 | `1789922952582816000` | `1789923071346185000` | `1789923164607983000` |
| RV64 | `1789923235988393000` | `1789923372278166000` | `1789923450154254000` |

RV64 Debug/Release 同镜像以 `--cpu rv64,sv48=false` 补跑 `users.uaccess`，报告为 `1789923559808314000`、`1789923573269752000`，均 12/12；串口确认实际使用 Sv39 三层页表。九配置最终验证镜像、initramfs 和符号文件的 SHA-256 均逐一匹配各自 CTest 冻结输入；两个 Sv39 报告的镜像和 initramfs 也与默认配置一致。矩阵期间只补写文档，未修改被测代码，没有放宽超时或自动重跑失败。

本节关闭的是单线程进程、受控父子生命周期下的 COW OOM 验收子项。共享地址空间的并发 exec/unmap/fork/COW、地址空间与页锁定仍未实现，MOSS-002/008/009 整项保持打开。Ruff、修改源码格式、补丁检查通过；宿主 runner 测试 126/126。定向 Clang-Tidy 的生产 `page_fault.cpp` 通过，两个测试文件仍有既存诊断，新增 COW 代码未命中；不宣称全仓 lint 全绿。

### 3.32 地址空间持有读者、替换与控制块 OOM（2026-09-21，基于 `0cab79d1`，工作区）

原 `Process::address_space()` 从 `unique_ptr<AddressSpace>` 返回裸指针。保留 Process 并不能保留被 `set_address_space()` 替换的旧对象，`do_exit()` 还会直接释放其页表并清零 root。本轮将地址空间改为拥有型共享引用：取得快照、发布新版本和摘除使用同一短 IRQ-safe 锁；退休引用在锁外释放。exec 仍先切换硬件 root 再发布，exit 先切回内核 root 再调用 `clear_address_space()`，页表、映像和 ASID 随最后一个地址空间所有者释放。syscall、共享 uaccess、信号、调度和 fault 桥接中的元数据访问均迁移到显式持有快照。

这不是 VMA/PTE 事务锁：快照只保住所取得的版本，既不保证它仍是 Process 的当前映像，也不阻止同一 AddressSpace 内的 unmap、COW 或 VMA 修改。fault 桥接返回的 backing/root，以及按当前硬件映射执行的 raw uaccess，仍需要后续跨调用的 VM 事务与页锁定协议；代码旁已明确限制。当前单线程进程模型没有因此变成共享地址空间多线程模型。

新增默认 `mm.lifetime/held_readers`，复用真实 fork、CPU affinity 和 wait/reap 协议：CPU1 取得旧地址空间，CPU0 经生产 setter 替换；CPU1 再取得新版本，CPU0 摘除、重复摘除并销毁目标 Process。检查旧 VMA、PTE、整页内容、root/数据页引用、未被复用的 ASID；读者最后释放后，堆和 PFA 恢复精确基线。目标是独立、不调度的真实 Process，测试不把其 root 装入硬件；它验证生产所有权接口，不能替代共享地址空间真实 exec/unmap/fault 交错验收。PFA 引用表示实际页表所有权，不随每个软件快照增加。失败路径先查 PFA 元数据，不在已释放对象上继续解引用。

修复前，命令 `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload mm.lifetime` 连续两次产生确定性红例：`1789924632965809000`、`1789924661671051000`，每次 4 个断言失败；首轮用例约 23 ms，失败从替换后的页存活检查开始。改用同步取得的拥有型快照后，初步消费者回归 `1789924944581237000` 的 `mm.lifetime`、`mm.transactions`、`users.exec`、`users.uaccess` 全通过。

地址空间工厂使用已有 `SharedPtr::try_make` 和真实可失败堆分配。对象先以不拥有页表/ASID 的零状态构造，控制块成功后才提交资源所有权，避免控制块失败时对象析构与工厂回滚重复释放。原对象分配 OOM 用例保留；新增 `mm.transactions/address_space_control_rollback` 在对象已构造后耗尽控制块所需的真实堆空间，重复八次并检查每次 heap/PFA 基线，随后检查全部可用 ASID 容量。临时仅跳过控制块失败后的页表/ASID 回滚，报告 `1789925229218526000` 准确失败 10 个断言；前六项通过，后三项为 not_run。变异已完整撤回，不把拒绝分配改成伪造返回值。

最终九配置构建成功，串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。九份 finalized functional 报告均为 **25 guests / 191 cases** 全通过，新增两项没有失败或跳过；每份镜像、initramfs 和符号文件 SHA-256 均与最终构建产物匹配。报告路径为 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789925578345144000` | `1789925674567395000` | `1789925745748176000` |
| x64 | `1789925805727775000` | `1789925910400620000` | `1789925989673554000` |
| RV64 | `1789926056997687000` | `1789926176466666000` | `1789926244772795000` |

同镜像补验：RV64 Debug/Release 使用 `--cpu rv64,sv48=false` 跑 `mm.lifetime`、`mm.transactions`、`users.uaccess`、`users.exec`，报告 `1789926335799014000`、`1789926357025484000`，各 **51/51**，逐 guest 串口确认实际 Sv39；ARM64 Debug 使用 `--machine virt,gic-version=3` 跑前两个套件，报告 `1789926360787402000`，**11/11**。三个补验报告的镜像、initramfs、符号哈希均匹配默认配置。本轮未放宽超时或自动重跑失败。

本轮修改涉及的八个 C++ 单元通过 ARM64 Debug 定向 Clang-Tidy；同时修复这两份已改文件 `syscall_table.cpp`、`validation.cpp` 中的既存初始化、括号、参数命名、乘法类型及嵌套条件诊断。Ruff、修改源码格式、补丁检查通过，宿主 runner 测试 **127/127**；未重跑全仓 lint，不据此宣称其余模块全部通过。这里只关闭地址空间对象生命周期和新增控制块 OOM 子项，MOSS-002/008/009/010 的完整 VM 并发事务、页锁定与 fork 后续失败回滚仍保持打开。

### 3.33 地址空间软件事务与双 CPU 缺页竞争（2026-09-21，基于 `0cab79d1`，工作区）

`Process` 的拥有型快照只能延长对象生命，不能阻止两个 fault 同时读取旧 COW PTE/引用并分别提交新页。本轮将 fault 桥接改为持有同一个 AddressSpace 到处理结束：`resolve_current_user_fault` 调用 `AddressSpace::resolve_fault`，在一次事务内取得 VMA/root/backing 上下文并调用生产 MM 算法，不再从分离桥接返回借用 backing 或 root 供缺页路径继续使用。

新增每地址空间 `VmTransaction`，按 VM → VMA list → MM allocator 的顺序持锁。COW、demand paging 和栈增长由 fault 方法持有该锁；fork 在父页表 clone、TLB 失效、VMA/映像/游标复制之间保持同一事务，随后才做进程清理或调度相关工作；mmap、munmap、brk、用户堆分配和 `map_user_memory` 也使用同一锁。未发布地址空间的构造仍可独占操作。事务不能阻塞、切换地址空间或通过可缺页用户指针复制；这不是 raw uaccess 的页锁定协议。

等待事务锁后，故障可能已由另一 CPU 修好。COW 路径仅在 VMA 允许写且现有用户叶子已可写、非 COW 时失效本地翻译并重试，不再重复复制/减引用或错误终止任务。demand 路径按 VMA 与现有叶子的实际访问权限决定是否重试，不能重填驻留内容、绕过 NX/只读限制或把 COW 保护当成缺页。

默认 `mm.concurrent` 增加 `cow_fault` 与 `demand_fault`：真实 fork/affinity/wait 协议将两个工作线程固定到 CPU0/CPU1，对同一个真实但未装入硬件的目标地址空间执行生产缺页方法。弱钩子只在旧页/缺页快照和真实 `try_lock` 竞争点排序，不替换算法或分配器。检查两个调用都成功、只提交一份新页、原共享页引用和内容保持、新页权限正确、驻留重试不重填修改后的内容、禁止访问仍失败，以及销毁后的精确 heap/PFA 基线。该用例不证明活动共享 root 的远程 TLB、exec 交接或硬件访存并发已安全。

红绿证据使用 `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload mm.concurrent`：

- 未加事务锁的生产算法连续两次失败，报告 `1789928047885823000`、`1789928084452460000`，各两个断言失败；首轮 `cow_fault` 约 26 ms，两个 CPU 提交不同新页且原页所有权损坏。
- 仅加入锁后，`1789928176256917000` 的页内容、唯一新页和资源基线均恢复，但等待者返回失败，连带 worker 退出状态共两个失败断言。补上已解决故障的重试处理后，`1789928346486548000` 的并发 COW 及 transactions/uaccess/vm/exec 回归全部通过。
- 增加 demand 场景后的 `1789928709196220000` 两项均通过（23/20 个成功断言）。临时仅恢复驻留写故障的旧拒绝分支，`1789928766338085000` 中 COW 仍通过、demand 精确失败两个断言；变异已撤回。

最终九配置构建成功，完整串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。九份 finalized functional 报告各为 **26 guests / 193 cases**，全部通过、没有 not_run；每份镜像、initramfs 和符号 SHA-256 均匹配最终构建产物。报告位于 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789928872487599000` | `1789928980109010000` | `1789929062295501000` |
| x64 | `1789929129561826000` | `1789929244821789000` | `1789929336543149000` |
| RV64 | `1789929412200694000` | `1789929543063062000` | `1789929625281915000` |

同镜像补验：RV64 Debug/Release 用 `--cpu rv64,sv48=false` 跑 concurrent/lifetime/transactions/uaccess/vm/exec，报告 `1789929749583439000`、`1789929772224972000`，各 **62/62**；每个 guest 串口均确认实际 Sv39。ARM64 Debug 用 `--machine virt,gic-version=3` 跑 concurrent/lifetime/transactions，报告 `1789929777431888000`，**13/13**。三个报告的镜像、initramfs、符号哈希均匹配默认配置；本轮没有提高超时或重跑失败的最终 gate。

ARM64 Debug 八个修改 C++ 单元的定向 Clang-Tidy、修改源码格式、Ruff、补丁检查与宿主 runner **128/128** 通过。未重跑全仓 lint，不把定向检查扩大为其余模块的完整验收。

这里只推进软件 VMA/PTE 事务及双 fault 验收。共享 exec 与活动硬件 root 的协调、x64/RV64 远程 TLB shootdown、uaccess 页锁定、完整 fork 失败事务和更多并发交错仍未闭合；MOSS-002/008/009/010 整项保持打开。当前事务使用 IRQ-safe 自旋锁，持锁内不能调用阻塞式 pager；大地址空间 clone/unmap 的最坏 IRQ 关闭时长尚未测量，不据此声称满足实时延迟预算。

### 3.34 uaccess 地址空间绑定与同步页租约（2026-09-21，基于 `0cab79d1`，工作区）

仅持有 `AddressSpace` 不足以保证 raw 用户 VA 复制访问的是准入时的映像：CPU 当前 root 可以在准入后被替换。本轮让公共 `process::copy_*_user` 取得并持有一个地址空间版本，随后通过该版本的生产复制方法访问页面。先保留原有完整范围/VMA 准入，再逐页在短 `VmTransaction` 内重新检查权限、解析 demand/COW、经内核物理别名复制并记录访问状态；输入失败仍清零未复制尾部，跨页 OOM/unmap 仍允许报告已复制前缀。

页租约使用映射已有的 PFA 引用和同一 VM 锁，不新增跨调用 pin 计数。锁覆盖每页的实际字节复制，因此 unmap 不能中途释放该页，fork 也不能中途把它变为共享 COW 后再被物理别名写穿。`resolve_fault_locked` 复用真实缺页算法，避免持锁的复制再次递归获取 VM 锁。物理别名不会替用户 PTE 记录硬件 A/D，因此复制以原子 OR 记录 AF，并在 x64/RV64 输出复制后记录 DIRTY，不覆盖硬件并发更新；ARM64 当前没有在此引入独立的 dirty-bit 协议。

新增默认验收：

- `mm.transactions/user_copy_version` 在实际公共复制的准入边界，受控替换 Process 映像和硬件 root；检查输入/输出仍绑定原版本、替换映像不被修改、三架构记录 AF，以及 x64/RV64 输入不置 DIRTY、输出置 DIRTY，并精确回收 heap/PFA。两个映像全程持有，返回用户态前恢复原 root；这不是完整多线程 exec/调度交接验收。
- `mm.uaccess/copy_unmap,copy_fork` 复用真实 fork/affinity/reap 协议把工作线程固定到 CPU0/CPU1；在取得真实页帧后的弱钩子与竞争方实际失败的 `try_lock` 处排序。读复制与 unmap 竞争后内容正确、页被释放、后续输入失败清零；写复制先于 clone 提交，克隆页内容正确且双方只读 COW，后续输出复制恰好分裂一页、不改子映像，并恢复精确资源基线。目标页表是真实但未装入硬件的地址空间，不越过现有 x64/RV64 unmap 的远程执行限制。
- `mm.transactions/raw_copy_fixup` 直接调用两种真实汇编复制，从驻留页最后一个字节跨到没有 VMA/PTE 的下一页，检查成功前缀、剩余计数和返回后存活。公共 uaccess 已不走该汇编路径，不能用其 OOM 回归替代底层异常 fixup 验收。runner 对新双 CPU 套件在载入镜像前拒绝单 CPU 配置。

红绿证据：

- 地址空间绑定修复前，ARM64 Debug `1789930578029558000`、`1789930623223263000` 连续两次在原/替换映像字节断言失败，各 **14 passed / 2 failed**。绑定版本后 `1789930904205744000` 的 transactions/uaccess/exec/vm/signals 全部通过。
- 加入用户叶子脏位断言后，x64 Debug `1789931567001362000`、`1789931594567927000` 连续两次精确失败 DIRTY 断言，各 **17 passed / 1 failed**。原子置位后 `1789931674368904000` 的 transactions/uaccess/vm 全部通过；最终回归还清除初始 AF/D 默认值，分别验证读和写的记账。
- 双 CPU 两项初始绿色报告 `1789931853765523000` 为 **15/20** 个成功断言。临时仅撤掉逐页 VM 锁，`1789931910614878000` 的 copy_unmap 检测到页面已失去所有权，**6 passed / 1 failed**，在解引用前结束；copy_fork 未运行。变异已撤回，不把未运行项算作红例。
- 完整修复后的 ARM64 Debug 定向报告 `1789932087972732000`，transactions/uaccess 及 users.uaccess/vm/exec/signals 全部通过，包含原始异常 fixup。
- 首轮矩阵暴露 x64 注册容量不足：新增套件后 x64 有 33 个唯一套件，超过旧 32 槽；ARM64/RV64 没有 x64 专属 SIMD 套件，未触发该边界。x64 Debug functional/applications/framework 报告 `1789932418225539000`、`1789932452082358000`、`1789932453699364000` 在 ready 前以 `suite_capacity` 结束，定向 self `1789932556897044000` 重现同因。静态套件预算扩至 40，注释说明 33 个当前套件、7 个预留槽和 320 字节指针开销，保留耗尽拒绝与 `registry_limits` 自检；失败报告不删除。
- 同时运行全宿主测试的用户态冷构建时，RV64 Debug `1789933027968162000` 的 lifecycle/libc 分别触发默认 30/5 秒门限；新 uaccess 用例仍通过。生命周期到 900 轮仍保持资源基线，故障快照显示工作线程尚在执行、未证明死锁。冷构建结束后，以相同镜像、initramfs、符号哈希和原门限串行对照，`1789933332283144000` 两套件通过：生命周期 1000 轮约 16.51 秒，libc 首项约 2.61 秒。该对照支持宿主负载影响，但不抹去原默认超时，也不证明压力下时限已满足。

最终九配置构建成功，完整串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**。这是修复注册预算、结束并行冷编译后的最终复验；上列初始失败及默认超时记录保留。九份 finalized functional 报告各为 **27 guests / 197 cases**，全部通过、没有 not_run，镜像、initramfs 和符号 SHA-256 均匹配最终构建产物。报告位于 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789933845113145000` | `1789933953168439000` | `1789934030232082000` |
| x64 | `1789932716779221000` | `1789932837324468000` | `1789932938162460000` |
| RV64 | `1789933565755808000` | `1789933698428154000` | `1789933782527738000` |

同镜像补验：RV64 Debug/Release 用 `--cpu rv64,sv48=false` 跑 uaccess/concurrent/lifetime/transactions 及 users.uaccess/vm/exec，报告 `1789934131786808000`、`1789934153047971000`，各 **66/66**；所有 guest 串口确认实际 Sv39。ARM64 Debug 用 `--machine virt,gic-version=3` 跑 uaccess/concurrent/lifetime/transactions，报告 `1789934159136793000`，**17/17**。三份报告的镜像、initramfs、符号哈希均匹配默认配置，没有修改门限。

本轮七个修改 C++ 单元的 ARM64 Debug 定向 Clang-Tidy、源码格式、Ruff、补丁检查与宿主 runner **129/129** 通过；框架容量修改后再次检查包含该头文件的 validation 单元通过。这不是全仓 lint 验收。

扩展运行完整宿主测试首次为 **366 passed / 8 failed，546.07 秒**；包含三架构真实用户态冷构建和增量依赖检查。失败均在宿主测试前置条件：四项诊断模拟把 socket 放进过长的 pytest 路径，四项 affinity 模拟假设 macOS 存在 Linux affinity API。测试改用共享的短临时 socket 目录，并显式模拟 Linux affinity API 与限定的 `/proc/<pid>/task/<tid>` 所有权；保留 foreign-thread、绑定未生效、超时子进程回收及不得提前 resume 的断言。两模块修复后 **23/23** 通过，未改变生产 QMP/affinity 策略。随后 `uv run pytest -q --ignore=scripts/tests/test_userspace_build.py` 为 **366/366，72.84 秒**；被排除的 8 项未改用户态构建测试已在首次运行中通过。这是分组覆盖全部 374 项的证据，不是修复后再次完整冷构建的单次全绿报告。

本项只闭合同步公共 uaccess 的版本绑定及所测页租约交错，不等于 DMA/异步 I/O 的长期 pin、整段缓冲区原子快照或对并发用户写的内容隔离。共享 exec 与活动硬件 root 协调、远程 TLB shootdown、更多并发 VM 交错和完整 fork 失败事务仍未完成；MOSS-002/008/009/010 整项保持打开。持锁期间仍只能运行当前非阻塞缺页算法，不能直接接入会等待 IPC 的未来 Pager Service；最坏 IRQ 关闭延迟未测量。

### 3.35 ARM64 按地址 TLB 广播与活动 root 回归（2026-09-21，基于 `0cab79d1`，工作区）

检查硬件访问隔离时发现，MM 的 `invalidate_tlb_addr` 使用 `VALE1IS`，AAL 的 `flush_tlb_addr` 使用 `VAE1IS`，但两者只传 VA 页号、没有 ASID。按 [Arm Memory Management 第 8.1 节](https://developer.arm.com/-/media/Arm%20Developer%20Community/PDF/Learn%20the%20Architecture/LearnTheArchitecture-MemoryManagement-101811_0100_00_en.pdf)，`VA` 形式匹配指定 ASID，`VAA` 才覆盖所有 ASID，`IS` 才向 inner-shareable 域广播；裸页号会把 ASID 字段留为 0，不能正确覆盖非零 ASID 的 demand/COW 页。调用者还可能修改本 CPU 没有激活的地址空间，因此不能简单补入“当前 ASID”。

本轮将 MM 的重复汇编收拢到 AAL 的同一失效接口，ARM64 使用 `DSB ISHST → TLBI VAAE1IS → DSB ISH → ISB`，包括编译器 memory clobber。操作数只编码 VA[55:12] 的 44 位，避免高半区规范地址的扩展位进入 TTL/RES0 字段；失效覆盖所有 ASID 和 walk 层级，返回前完成共享域广播。x64 `INVLPG` 和 RV64 `SFENCE.VMA` 仍是本核指令，本轮没有把它们包装成已经实现的远程 shootdown。

新增 ARM64 默认套件 `mm.tlb_broadcast/local_remap,remote_remap`：

- 两个工作线程通过真实 fork/affinity/reap 固定到 CPU0/CPU1。目标是拥有型真实地址空间，实际安装到 TTBR0；检查非零 ASID、用户页 nG 和硬件寄存器回读，而非只检查软件对象。CPU0 的本核轮及 CPU1 的远程轮都先经真实 raw uaccess 填充翻译缓存，再由 CPU0 通过生产 unmap/map 替换映射，检查后续读到新页字节。
- 远程轮的 CPU0 保持另一个地址空间，CPU1 在关 IRQ 的情况下等待和读取，检验硬件广播不依赖目标 CPU 处理中断。测试在同一 leaf table 保留驻留邻页，防止空表回收的全量刷新掩盖按地址失效错误；另持有旧帧引用，红例读旧翻译时仍访问受拥有的页面。两 CPU 切回原 root 后才释放目标表和最后旧帧引用，heap/PFA 必须精确回基线。
- runner 在单 CPU 时提前拒绝此套件，在 x64/RV64 上明确报告未实现，而不是跳过后算通过；ARM64 默认 functional 集合加入它，其他 ISA 保持原集合。宿主回归检查选择集合不被原地修改及不支持架构在启动前失败。

红绿与证据边界：

- 旧 `VALE1IS` 实现的 QEMU 报告 `1789935180892040000` 两项通过。这不是原 ASID 问题的运行时红例，不能据此声称本机模拟器验证了真实硬件的 ASID 选择语义。
- 临时仅将该指令改为不广播的 `VALE1`，`1789935264223215000`、`1789935393321795000` 连续两次本核 **18/18**、远程 **16 passed / 1 failed**：远程新页字节断言失败，页表、新旧帧归属及资源断言仍通过。该受控对照验证跨 CPU 翻译失效的效果；此变异已经撤回。
- 新宿主门禁直接提取两个生产函数体，用 ARM64 Clang 编译并反汇编，检查所有 ASID/全层级/广播的指令形式、前后屏障及精确 44 位 VA 编码。旧实现输出 `LSR; TLBI VAE1IS; DSB SY; ISB`，门禁明确变红；修复后通过。该门禁验证架构指令契约，不冒充硬件运行测试。最终 ARM64 Debug 生产 ELF 亦实查到 `UBFX #12,#44; DSB ISHST; TLBI VAAE1IS; DSB ISH; ISB`。
- 修复后的定向报告 `1789935563297467000` 覆盖新广播套件、transactions/uaccess 及 users.vm/uaccess，全部通过。该报告已保留输入快照；最终配置验证另列，不混用镜像哈希。

本轮三个修改 C++ 单元的 ARM64 Debug Clang-Tidy 通过；包含框架头文件的 validation 单元亦经过检查。修改的三份 Python 文件 Ruff/格式和补丁检查通过，定向宿主测试 **146/146**，排除冷用户态构建的宿主集合 **373/373，72.49 秒**。这不是全仓 C++ lint，也未在本轮重跑那 8 项用户态冷构建测试。

最终九个 preset 全部构建成功，串行 CTest 为 ARM64 **14/14**、x64 **16/16**、RV64 **13/13**，合计 **43/43**，没有放宽默认时限。九份 finalized functional 报告全部通过且没有 not_run；ARM64 各 **28 guests / 199 cases**，x64/RV64 各 **27 guests / 197 cases**。每份报告的镜像、initramfs、符号 SHA-256 均与最终构建产物一致。报告仍位于 `build/<preset>/validation/<ID>/results.json`：

| 架构 | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | `1789935749340835000` | `1789935863168631000` | `1789935945843313000` |
| x64 | `1789936014852246000` | `1789936134084568000` | `1789936227806627000` |
| RV64 | `1789936304991943000` | `1789936436099095000` | `1789936520384463000` |

同镜像补验：ARM64 Debug/Release 分别用 `--machine virt,gic-version=3 --cpus 16` 运行 tlb_broadcast/concurrent/uaccess 及 users.vm，报告 `1789936582026117000`、`1789936585688387000`，各 **4 guests / 15 cases** 全部通过。逐 guest 核对实际 QEMU 参数，三类产物哈希与默认配置一致。广播回归的活动读者仍为 CPU0/CPU1，不把 16 CPU 配置说成 16 个并发读者；本轮没有另跑 RV64 Sv39。此前 3.34 的负载下默认超时及历史失败继续保留，当前串行矩阵通过不关闭它们的原验收边界。

这里只修复并验证 ARM64 按地址失效的架构契约及所述活动 root 重映射。没有完成跨 CPU 共享 exec/root 发布与退休、所有 CPU 同时访存时的页表生命周期、全部 COW/权限撤销交错或真机验收。x64/RV64 远程请求—确认协议、IRQ 关闭时的互等防护、异步长期 pin 仍是后续工作；MOSS-002/008/009/010 整项继续打开。

### 3.36 x64/RV64 同步 TLB shootdown 与 IRQ 等待互等修复（2026-09-21，基于 `0cab79d1`，工作区）

新增 `src/aal/src/tlb.cpp`：x64/RV64 使用单个、无分配的串行请求槽，发布页表写入与失效描述，通知已完成启动注册的 CPU，等待各 CPU 执行本地失效及内存屏障后清除待确认位，再允许调用者回收旧页。注册与发布使用同一串行化协议；初始无远端参与者时只刷新本核。ARM64 仍使用原生广播，不绕软件 IPI；全量失效的最终 DSB/ISB 补齐编译器 `memory` 屏障声明，公开同步入口也转发至对应原生失效。该次序参考 [RISC-V Supervisor ISA 的远程 SFENCE 协议](https://docs.riscv.org/reference/isa/v20260120/priv/supervisor.html#_supervisor_memory_management_fence_instruction)。

发布者和竞争发布者都在关 IRQ 时处理待办请求；`cpu_yield` 同样处理待办，使真实 VM/ticket 锁等待不阻止持锁 CPU 完成 shootdown。消费路径不分配、不取 VM/调度锁，也不递归调用等待函数。消费直到清除确认位期间保持 IRQ 关闭，避免中断重入后用旧请求的确认覆盖新请求。发送失败走 fail-closed panic；不以超时后继续释放页面伪装成功。

x64 专用 IPI 使用向量 72（通用 SGI 0…7 之后的 8，按既有 64+SGI 路由）；原生 IDT 入口直接处理。xAPIC 发送在本核关 IRQ 时写 ICR high/low，并在重用前等待 Delivery Status 清除，按目标 mask 逐 CPU 发送。全量刷新包括启用 PGE 时的全局翻译；注册拒绝 PCID 已开启的配置，因为当前 root 切换依赖 CR3 刷新、尚无 PCID/no-flush 跟踪。硬件依据为 [Intel SDM Volume 3A](https://cdrdv2-public.intel.com/835754/253668-sdm-vol-3a.pdf) 的失效和 ICR 章节。

RV64 在每个注册 hart 开启 SSIE；软件中断先清 SSIP 再处理请求，避免确认后才清中断而丢掉下一次通知。按 VA 刷新使用所有 ASID 的 `SFENCE.VMA va,x0`，非叶子修改用 `SFENCE.VMA x0,x0`；`map_user_page` 发布新页表链时改为全量失效，空表摘除继续在全量确认后释放。所有在线 CPU 都参与，尚未用活动 root 集合减少无关广播，也不支持 CPU 热拔除。

`mm.tlb_broadcast` 扩展为三架构默认五场景：`local_remap`、`remote_remap`、`locked_remap`、`ipi_remap`、`pruned_remap`。工作线程通过真实 fork/affinity/reap 固定到 CPU0/CPU1，安装目标 CR3/SATP/TTBR0，raw uaccess 先读旧页填充翻译再读替换页。普通按地址场景保留同表邻页以阻止剪枝全量刷新掩盖错误；旧帧额外持有引用，失败也不会读已回收存储。锁场景的弱钩子只观察实际失败的 VM try_lock；IPI 场景屏蔽本核调度 timer、开 IRQ、禁止协作轮询，并在读前复查 root。剪枝场景不留邻页，检查真实表页释放与重建。最终检查旧帧内容/引用及精确 heap/PFA 基线。

红绿证据（报告均位于对应 `build/<preset>/validation/<ID>/results.json`，保留输入快照）：

- 只有本地失效的旧 x64/RV64 Debug 分别为 `1789937681263643000`、`1789937855539163000`：本核通过，远端新字节断言失败；远端其他 16 项断言仍通过。不是用软件 PTE 检查代替硬件翻译观察。
- 三架构首轮五场景通过：x64 `1789938106588126000`、RV64 `1789938107753246000`（两者另含 concurrent/uaccess）、ARM64 `1789938108940456000`。这些是中间构建证据，最终产物验证另记。
- 临时让 x64 ticket 锁只执行 PAUSE、不处理 TLB：`1789938504721659000` 的 local/remote 通过，`locked_remap` 默认时限超时；后续用例未运行。恢复后又临时屏蔽纯 IPI 场景的接收端 IRQ：`1789938612011206000` 前三项通过，只有 `ipi_remap` 超时。两处变异均已撤回。曾准备但未运行的全局丢通知变异亦已撤回，不计作运行证据。
- 扩展场景编译过程中遇到缺少 timer 模块 import 和命名歧义，已修复；一次误用旧两场景镜像的 `1789938006161423000` 被 runner 判为 catalog 不完整，保留为基础设施失败，不计入绿色验收。

全量 RV64 Debug 暴露了真实交互问题：`1789938143282796000` 及独立重跑 `1789938280026161000` 都在 `users.signals/console_interrupted` 达到原 30 秒时限。回溯显示 CPU1 在 COW 后等待 TLB 确认，CPU2 在控制台读的 WFI 循环；寄存器显示 CPU2 的 `sie=0x222`、`sip=0x22`，软件中断已经递送，但 `sstatus.SIE=0` 阻止处理。RV64 控制台等待改用允许 IRQ 递送、随后恢复调用者 IRQ 状态的 `cpu_idle_once`；ARM64/x64 无可调度等待者的 fallback 也不再带着 IRQ mask 直接 halt。修复后同一信号套件及五场景报告 `1789938444046263000` 通过。这里没有把 RV64 轮询控制台改成完整的中断等待队列，也不据此关闭 MOSS-018。

最终三架构九 preset 构建通过，默认 CTest 串行 **43/43** 通过；未提高用例或 guest 的默认超时时限。RV64/x64 Debug 在最后一次源码调整后另行重建、重跑，以下采用刷新后的报告。每个功能报告均 finalized、无 not-run，全部 **28 guests / 202 cases** 通过；逐一核对镜像、initramfs 和调试符号的 SHA-256 与当前 manifest 产物相同。

| Preset | CTest | 最终功能报告 ID |
| --- | --- | --- |
| riscv64-debug | 4/4 | `1789939976910636000` |
| riscv64-release | 5/5 | `1789939192373125000` |
| riscv64-relwithdebinfo | 4/4 | `1789939673548837000` |
| x64-debug | 5/5 | `1789940142360760000` |
| x64-release | 6/6 | `1789939293465016000` |
| x64-relwithdebinfo | 5/5 | `1789939770128716000` |
| arm64-debug | 5/5 | `1789939078681167000` |
| arm64-release | 5/5 | `1789939587067899000` |
| arm64-relwithdebinfo | 4/4 | `1789939866407579000` |

同镜像补验均运行 `mm.tlb_broadcast`、`users.vm`，每份 **2 guests / 14 cases** 通过：x64 Debug/Release 的 `--cpus 16` 报告为 `1789940264603201000`、`1789940267795928000`；RV64 Debug/Release 的 `--cpus 16 --cpu rv64,sv48=false` 报告为 `1789940270530043000`、`1789940273940236000`。逐 guest 核对实际 QEMU 参数及三类产物哈希，确认使用默认矩阵的同一镜像。TLB 场景的活动读者仍只有 CPU0/CPU1；16 CPU 配置覆盖更多在线确认参与者，不表示 16 个并发读者。本轮没有重跑 ARM64 GICv3；3.35 的结果保留为当时镜像的证据。

宿主 `uv run pytest -q --ignore=scripts/tests/test_userspace_build.py` 最终 **369/369** 通过（73.69 秒）；排除文件的 8 项仅复核收集数量，本轮未重跑其中的冷构建/增量依赖等测试。此前 runner/hardware 两文件的 142 项为该集合的子集，不重复累计。新 `tlb.cpp` 在三架构 Debug 编译数据库下直接 Clang-Tidy 均通过；其余本轮相关编译单元已分架构选择检查，修复了 console/IRQ 与原有邻近诊断，但不声称全仓 lint 通过。相关 C++ 文件的 clang-format 检查（未整体格式化旧 `ut_kernel.hpp`）、三个 Python 文件的 Ruff 检查/格式验证、AAL CMake 格式检查与 `git diff --check` 均通过。

本项尚不证明多发布者/CPU 加入的全部确定性交错、共享 exec/root 发布与退休、异步长期 pin、所有 CPU 同时访问的完整 VM 生命周期或真机正确性。MOSS-002/008/009/010 整项继续打开；最坏 IRQ 关闭时间和广播开销仍待测量。此前默认时限失败与受控变异失败均保留，不用后续绿色报告抹去。

### 3.37 双发布者 TLB 请求交错验收（2026-09-21，基于 `0cab79d1`，工作区）

在 3.36 的真实 TLB fixture 中增加 `concurrent_remap_0`、`concurrent_remap_1`。CPU0/CPU1 各持一个独立地址空间的 VM 锁，运行在对方的实际 CR3/SATP/TTBR0 上，先 raw 读取旧页填充硬件翻译，再各自 unmap/map 不同 VA，最后读取对方的新页。两棵树均保留同表邻页，不让剪枝的全量失效掩盖错误的按地址请求；旧帧额外持有引用，失败时也不访问已释放页面。用不同 VA、不同字节检查描述符串行化，并复查活动 root、叶子身份、新页物理地址、旧页内容/引用，以及双方退休 root 后的精确 PFA/heap 基线。

x64/RV64 两轮分别强制 CPU0、CPU1 先取得真实发布锁。生产 TLB 文件提供空 weak 观察点；验证镜像只在锁已取得但请求尚未发布时等待另一 CPU 实际获取失败，不替换锁或构造第二份协议。竞争者必须在生产发布锁的关 IRQ 等待中处理对方请求；先完成的发布者也继续确认后续请求，直到双方 remap 返回。观察点仅在两个 worker 均关 IRQ、完成旧页读取之后启用，并在任一 worker 恢复 IRQ 前关闭，避免无关被调度任务进入夹具屏障。获取循环仅为一次性报告实际竞争作等价展开，原有请求—确认语义不变。

ARM64 运行同样的双地址空间并发重映射与硬件访存/回收检查，但仍使用原生广播；两个场景不证明 ARM64 存在软件发布锁或被强制取得该锁的先后顺序。`mm.tlb_broadcast` 默认由五项增至七项，宿主 catalog 为 227 项，功能集合为 28 guests / 204 cases，未扩大注册池。

受控负向证据：临时只删除 `acquire_publisher` 等待循环的协作处理，x64 Debug 报告 `1789940985959815000` 中原五场景全部通过，`concurrent_remap_0` 达到默认 5 秒用例时限，第二个并发场景未运行。GDB 显示 CPU0 在 `synchronize_tlb` 等待确认，CPU1 在 `acquire_publisher` 等待锁；两者持有不同硬件 root、提交不同 VA，且 RFLAGS.IF 均关闭。该变异已撤回。恢复后的三架构 Debug 七场景报告为 x64 `1789941045001911000`、RV64 `1789941085036250000`、ARM64 `1789941089796572000`，全部通过。更早的 x64 `1789940886689408000` 使用重命名前的用例 ID，仅保留为中间证据。

宿主 `uv run pytest -q --ignore=scripts/tests/test_userspace_build.py` **369/369** 通过（75.44 秒），所排除文件的 8 项本轮仍未重跑。`tlb.cpp`、`validation.cpp` 在三架构 Debug 编译数据库下的 Clang-Tidy 均通过，相关 C++ 格式检查、两个 Python 文件的 Ruff 检查/格式检查与 `git diff --check` 通过；不是全仓 lint 结论。

最终九 preset 构建及默认 CTest 串行 **43/43** 通过。所有功能报告均 finalized、无未运行项，分别 **28 guests / 204 cases** 通过。没有提高默认超时；各报告的镜像、initramfs、调试符号 SHA-256 均与当前 manifest 产物一致。

| Preset | CTest | 最终功能报告 ID | 16 CPU 补验报告 ID |
| --- | --- | --- | --- |
| x64-debug | 5/5 | `1789941213858834000` | `1789942083626664000` |
| x64-release | 6/6 | `1789941584507739000` | `1789942086804261000` |
| x64-relwithdebinfo | 5/5 | `1789941850090530000` | — |
| riscv64-debug | 4/4 | `1789941334267460000` | `1789942089533251000` |
| riscv64-release | 5/5 | `1789941680661741000` | `1789942092838771000` |
| riscv64-relwithdebinfo | 4/4 | `1789941935404224000` | — |
| arm64-debug | 5/5 | `1789941477648898000` | `1789942095211725000` |
| arm64-release | 5/5 | `1789941773541526000` | `1789942097392382000` |
| arm64-relwithdebinfo | 4/4 | `1789942022491041000` | — |

六份同镜像补验均运行 `mm.tlb_broadcast`、`users.vm`，每份 **2 guests / 16 cases** 通过。全部使用 `--cpus 16`，RV64 另加 `--cpu rv64,sv48=false`，ARM64 另加 `--machine virt,gic-version=3`；逐 guest 核对实际启动参数，以及与默认矩阵相同的三类产物哈希。活动硬件读者和发布者仍为 CPU0/CPU1，不把 16 CPU 的在线参与者配置表述为 16 个并发发布者。

该项补齐两个 CPU 分别先获发布锁的确定性交错，不等于穷尽所有 SMP 时序。CPU 加入期间的请求协调、共享 exec/root 发布与退休、异步长期 pin、一般并发 unmap/fork/fault 和真机验收仍未完成，MOSS-002/008/009/010 整项保持打开。

### 3.38 活动硬件页表根的拥有权与退休（2026-09-21，基于 `0cab79d1`，工作区）

此前调度器只在写 CR3/SATP/TTBR0 时临时持有 `AddressSpace`，离开局部作用域后，CPU 的实际页表根没有独立拥有者。另一 CPU 替换或清空 Process 映像时，最后一个软件引用可能释放仍在硬件使用的页表及 ASID。现在 `CfsScheduler::use_address_space` 统一所覆盖的运行期用户调度、exec、本核退出和 bootstrap 切换：本核关 IRQ，先在 per-CPU 槽位持有新树，以参数保留旧树，完成原生 root 写入后才释放旧拥有者，并恢复调用者的 IRQ 状态。空拥有者明确选择 kernel root；不在 VM/Process 锁内执行可能销毁整棵树和同步 TLB 失效的最后释放。

原生缺页桥接和 `get_current_pgd_phys` 改为取得 CPU 实际安装版本的拥有型快照，不能用 Process 最新发布版本代替 faulting root。公共 uaccess 仍使用 3.34 的 Process 版本快照，两者在共享 exec 下的完整协调尚未完成。fork clone 已在生产页表提交后完成同步失效，删除其后重复的架构本地失效/裸 CR3 重载。测试的 root 安装也复用生产入口，不另写一份切换实现。

per-CPU 槽位最初引入静态析构注册，x64 freestanding 链接报告缺少 `__cxa_atexit`；对这个 kernel-lifetime 存储采用局部 `[[clang::no_destroy]]`，其语义参见 [Clang 属性文档](https://clang.llvm.org/docs/AttributeReference.html#no-destroy)。只禁止退出时析构，不禁用正常 root 切换时的引用释放，也不添加伪造的退出运行库。初始选定 TU 的 Clang-Tidy 还发现 syscall 条件分支缺少 braces，已在相邻 x64/RV64 分支补齐。

`mm.lifetime` 新增 `hardware_root`、`kernel_root`，继续复用真实 fork/affinity/reap 协议：CPU1 安装夹具拥有的真实页表，释放栈上的临时引用；CPU0 替换 Process 映像，或清空并销毁该夹具 Process。检查旧树、数据页和 ASID 仍被 CPU root 持有，raw 用户读取仍访问旧字节，并通过未驻留邻页的真实异常验证缺页解析绑定旧树。CPU1 分别切回原用户树、先切至 kernel root 再恢复；退休观察点在释放表页之前核对硬件已离开旧树，之后检查仅析构一次、PFA 引用归零和精确 heap/PFA 基线。被销毁的是夹具 Process，不据此证明运行中 Thread/Process 的完整生命周期。

保留两个独立负向对照：

- x64 Debug `1789942930540744000` 去掉 CPU 拥有者时，原 `held_readers` 通过，新增 `hardware_root` 有 7 个失败断言。退休观察点在释放前要求远端先离开，避免用读取已释放页表作为红例。此时尚未加入第三项 `kernel_root`。
- x64 Debug `1789943468361167000` 保留 CPU 拥有者、仅把原生缺页桥接临时恢复到 Process 快照时，`held_readers` 通过，`hardware_root` 达到默认 5 秒时限，`kernel_root` 未运行；GDB 的 CPU1 栈位于 raw 读取后的缺页解析与 TLB 通知路径，CR2 为邻页 `0x200001000`。变异均已撤回，不能把后续绿色结果用于抹去该默认超时。

恢复后、补齐 braces 前的三架构 Debug 定向报告为 x64 `1789943545826510000`、RV64 `1789943601162657000`、ARM64 `1789943609409288000`。每份 `mm.lifetime`、`mm.tlb_broadcast`、`mm.uaccess`、`mm.concurrent` 共 **4 guests / 14 cases** 全通过。catalog 由 227 增至 229 项，默认功能集合为 28 guests / 206 cases，注册池容量未扩大。

宿主 `uv run pytest -q --ignore=scripts/tests/test_userspace_build.py` **370/370** 通过（73.20 秒）；所排除文件的 8 项冷构建测试本轮未重跑。六个相关 C++ TU 在三架构 Debug 下的构建、Clang-Tidy 和格式检查通过，两个 Python 文件的 Ruff 检查与格式检查及 `git diff --check` 通过；不是全仓 lint 结论。

最终九 preset 的 configure/build 与默认 CTest 串行 **43/43** 通过，没有扩大默认时限。各功能报告均 finalized、无未运行项，分别 **28 guests / 206 cases** 全通过，包含 `mm.lifetime` 三项；镜像、initramfs、调试符号 SHA-256 均与当前对应 manifest 的产物一致。

| Preset | CTest | 最终功能报告 ID | 16 CPU 补验报告 ID |
| --- | --- | --- | --- |
| x64-debug | 5/5 | `1789944333789454000` | `1789945264207074000` |
| x64-release | 6/6 | `1789944710429948000` | `1789945268662007000` |
| x64-relwithdebinfo | 5/5 | `1789944992200794000` | — |
| riscv64-debug | 4/4 | `1789944456316082000` | `1789945272520747000` |
| riscv64-release | 5/5 | `1789944811662854000` | `1789945277198081000` |
| riscv64-relwithdebinfo | 4/4 | `1789945083122599000` | — |
| arm64-debug | 5/5 | `1789944599224783000` | `1789945280475040000` |
| arm64-release | 5/5 | `1789944909719734000` | `1789945283447922000` |
| arm64-relwithdebinfo | 4/4 | `1789945175676359000` | — |

六份补验均运行 `mm.lifetime`、`mm.tlb_broadcast`、`users.vm`，每份 **3 guests / 19 cases** 全通过。均使用 `--cpus 16`，RV64 另加 `--cpu rv64,sv48=false`，ARM64 另加 `--machine virt,gic-version=3`；逐 guest 核对实际启动参数、16 个 CPU 在线，以及与默认矩阵一致的三类产物哈希。拥有权夹具的活动读者和发布者仍是 CPU0/CPU1，不宣称 16 个 CPU 都是并发 root 替换者。

本项只补 CPU 安装期间的树/ASID 拥有权、本核退休次序及原生缺页版本绑定，不会让其他 CPU 自动切换 PC、栈或地址空间。共享 exec 的完整线程协调、CPU 加入期间的请求交错、异步长期 pin、一般并发 VM 生命周期与真机验收仍打开，MOSS-002/008/009/010 整项不关闭。

### 3.39 首个辅助 CPU 的 TLB 注册与请求交错（2026-09-21，基于 `0cab79d1`，工作区）

3.36 的 x64/RV64 生产注册路径已经与请求发布共用一把锁：注册前的请求不包含新 CPU，注册时的全量本地失效消除旧翻译；成员位发布之后的请求必须包含它。本轮不改写该协议，增加弱观察点、启动同步点及两项默认功能验收，直接作用于真实启动中逻辑 CPU1 的首次注册，不修改在线 mask、不把已在线 CPU 重新注册来替代首次加入。BSP 在真实 SIPI/HSM 启动请求之后、继续启动其他 CPU 之前参与测试。

- `mm.tlb_join.request_first`：CPU1 安装并实际读取用户页表中的旧映射，在获取注册锁之前等待；BSP 原子替换 PTE，并先获得生产发布锁，直到观察到 CPU1 争用。该请求的远端目标必须为空，随后 CPU1 的注册全量失效必须使最终硬件读取取得新字节。
- `mm.tlb_join.cpu_first`：CPU1 完成注册刷新和成员位发布，在锁内重新预热旧映射；BSP 替换 PTE 后争用该锁。CPU1 释放锁并在关 IRQ 等待中协作处理请求，目标 mask 必须包含 CPU1，最终读取必须取得新字节。

两个 guest 均检查真实硬件 root、IRQ 屏蔽、争用方向、请求目标和旧/新数据，并在切回 kernel root 后验证页引用归零及精确 heap/PFA 基线。夹具额外持有旧物理页，漏刷对照读取的仍是拥有中的旧数据，不使用已释放页制造失败。替换采用真实 VM 锁内的一次原子叶 PTE 提交和一次生产失效请求，避免 unmap/map 的第二次刷新掩盖缺陷；这不是一般 MM 修改事务的穷尽验收。ARM64 继续验证原生广播，不注册这两个软件协议 guest；runner 拒绝 ARM64 显式选择及不足两个 CPU 的选择。

初始 RV64 Debug 默认 4 CPU 报告 `1789946195294780000` 的两个 guest 都达到启动时限；最小 2 CPU、3 秒启动窗口的 `1789946309112143000` 同样复现。后续诊断报告 `1789946377027442000`、`1789946465266746000`、`1789946554646330000` 均保留，最后一份 GDB 栈落在启动夹具的 raw 用户读取。硬件断点确认 raw load 时 `sstatus.SUM` 未开启，而页表有效；正常异常入口只是在保存返回状态之后开启 SUM，返回后仍会恢复导致再次缺页的原状态。这是启动测试缺少前置条件，不是注册协议失效。夹具现在只在其关 IRQ 生命周期内开启 SUM，预热和最终读取之间保持不变，退出时只恢复该位，并检查恢复结果；raw 汇编旁补充调用者条件。SUM 的访问规则见 [RISC-V Supervisor ISA](https://docs.riscv.org/reference/isa/priv/supervisor.html)。修复后的最小复现 `1789947161267931000` 通过，原默认 4 CPU 两 guest 的 `1789947176573511000` 也通过，未扩大原时限。

两类受控变异均在 x64/RV64 Debug 执行并撤回：

| 临时变异 | x64 报告 ID | RV64 报告 ID | 结果 |
| --- | --- | --- | --- |
| 仅跳过 CPU1 注册全量失效 | `1789947233227556000` | `1789947238182242000` | request_first 一项硬件读取断言失败；cpu_first 通过 |
| 请求目标漏掉 CPU1 | `1789947270520531000` | `1789947275442414000` | cpu_first 的读取和目标 mask 两项断言失败；request_first 通过 |

恢复后的默认 4 CPU 报告 x64 `1789947338818691000`、RV64 `1789947340483045000` 均为两项通过。之后仅补充 `prime() const` 以修复定向 Clang-Tidy 诊断。最终相关 C++ 单元在三架构 Debug 下通过 Clang-Tidy，x64/RV64 各四个 TU、ARM64 三个 TU；未跟踪的 `tlb.cpp` 使用对应编译数据库直接检查，不能将跨架构 `--changed` 的缺失 TU 报错当作代码诊断或完整检查。相关 C++ 格式、两个 Python 文件的 Ruff/格式及补丁检查通过，非全仓 lint 结论。宿主 `uv run pytest -q --ignore=scripts/tests/test_userspace_build.py` **377/377** 通过（73.34 秒），所排除文件的八项冷构建测试未重跑。

最终九 preset configure/build 和默认 CTest 串行 **43/43** 通过，未延长默认时限。x64/RV64 默认功能集合各为 **30 guests / 208 cases**，ARM64 保持 **28 guests / 206 cases**；host catalog 为 231 项，注册池容量未扩大。每份功能报告 finalized、无未运行项且全部通过；报告快照、记录的 SHA-256 和当前 manifest 的 kernel/initramfs/debug-symbols 三类产物逐一一致。

| Preset | CTest | 最终功能报告 ID | 16 CPU 补验报告 ID |
| --- | --- | --- | --- |
| x64-debug | 5/5 | `1789947482028962000` | `1789948428754958000` |
| x64-release | 6/6 | `1789947859660519000` | `1789948435520210000` |
| x64-relwithdebinfo | 5/5 | `1789948136369239000` | — |
| riscv64-debug | 4/4 | `1789947607557618000` | `1789948441518423000` |
| riscv64-release | 5/5 | `1789947959341431000` | `1789948448792190000` |
| riscv64-relwithdebinfo | 4/4 | `1789948227152456000` | — |
| arm64-debug | 5/5 | `1789947750928018000` | `1789948453672106000` |
| arm64-release | 5/5 | `1789948055792360000` | `1789948456514487000` |
| arm64-relwithdebinfo | 4/4 | `1789948317521071000` | — |

六份同镜像补验全部通过，均为 `--cpus 16`；RV64 另用 `--cpu rv64,sv48=false`，ARM64 另用 `--machine virt,gic-version=3`。共同运行 `mm.lifetime`、`mm.tlb_broadcast`、`users.vm`，x64/RV64 还运行两个 join guest，因此分别为 **5 guests / 21 cases** 和 ARM64 的 **3 guests / 19 cases**。逐 guest 核对实际 QEMU 参数、16 个 CPU 的 online/work mask 及三类产物哈希，未为补验重建镜像。注册交错的参与者仍是 BSP 与首个辅助 CPU，不据此宣称 16 个 CPU 同时参与修改。

本项关闭当前首次注册的两个确定性顺序验收，不声称穷尽 SMP 时序、支持 CPU 热移除/重新加入或完成真机验收。共享 exec 的完整线程/root 协调、异步长期 pin 和更广泛的并发 unmap/fork/fault 生命周期仍打开，MOSS-002/008/009/010 整项不关闭；原始启动失败和变异失败不被后续绿色报告覆盖。

### 3.40 信号帧与备用栈的敌意输入验收（2026-09-21，基于 `0cab79d1`，工作区）

本轮沿用原生 `sigaltstack → kill → sigreturn → waitpid` 边界，复用生产投递、安全复制和返回入口；不增加模拟 signal 实现。既有 magic、PC/SP、状态净化和 OOM 用例仍保留，新增默认 `altstack_overflow`、`altstack_boundaries`，并加强 `sigaltstack`、`frame_validation`。

新增溢出用例先在旧生产实现上稳定变红：注册备用栈下方保留一页可写用户内存，外层 handler 确认 `SS_ONSTACK` 后用原生汇编将 SP 移至注册基址上方一个 16 字节对齐单位，再触发不同信号。旧实现仍写出 848 字节嵌套帧并执行内层 handler，子进程退出 94（wait status 24064），而非既定的 `128 + SIGUSR2` 投递失败结果。

| 旧实现红例 | 报告 ID |
| --- | --- |
| x64 Debug，首次 / 重复 | `1789949113051560000` / `1789949154586450000` |
| RV64 Debug | `1789949199040163000` |
| ARM64 Debug | `1789949200927034000` |

每份红例先通过前八项，在 `altstack_overflow` 失败；其后的九项未运行，不能把 guest 顶层空 `not_run` 数组解释为 case 全执行。根因是可写 VMA 不等于已注册的栈容量。`setup_sigframe` 现在在任何写出之前检查完整注册区间和加法溢出，同时包含对齐、x64 red zone 与返回地址槽；首次进入和已经位于备用栈的嵌套投递均适用。失败仍只终止目标进程，退出契约未改。最初绿色报告 x64 `1789952974848096000`、RV64 `1789952976020907000`、ARM64 `1789952977244716000` 均通过。

补充验收如下：

- 合法嵌套分别覆盖内层带/不带 `SA_ONSTACK`，检查两层实际栈内地址、运行中禁止更换栈、屏蔽字逐层恢复、栈内哨兵与最终 `SS_ONSTACK` 清除。复用全 GP/算术标志探针包住完整信号往返；探针改为接受真实 PID，不再误向 PID 1 发信号。
- 错误 magic、真实内核 data 地址 PC/SP、用户不可执行 PC、只读/空 SP、非法前驱帧、ARM/RV 未对齐 PC/SP、未对齐帧地址及复制到非活动位置的有效帧均返回 EFAULT，随后原帧仍可正常返回。既有高地址越界和 x64 MXCSR 保留位用例保留。
- 注入各 ISA 特权/中断控制位及不可屏蔽信号 mask；返回后在下一份真实陷阱生成的帧中检查特权位已清除，同时验证 GP、合法条件码和屏蔽字，不只检查进程仍活着。
- 备用栈拒绝真实内核 data 的 identity/direct-map 两别名、只读页、RW→RO 跨 VMA、未映射区及末端精确回绕。注册后再 unmap 或以只读 VMA 替换，两种独立子进程均准确以 `128 + SIGUSR1` 退出；父进程 COW 哨兵内容保持不变。
- 复用既有 kernel-isolation 观察入口，检查攻击前后实际内核 data/rodata 哨兵与页表根描述符 hash；不是用猜测的未映射“内核地址”代替隔离验证。观察入口仍仅存在于专用验证镜像。

扩展后的三架构 Debug `users.signals`、`users.frame`、`users.uaccess` 定向报告分别为 x64 `1789953453553163000`、RV64 `1789953454716153000`、ARM64 `1789953455915117000`，均通过。过程中一次 x64 链接失败由裸用户程序的结构体赋值引入未提供的 `memcpy`，已改为显式 volatile 字节复制后重新构建，并未运行失败构建的旧镜像。

宿主非冷构建回归 **378/378** 通过（91.44 秒）；`scripts/tests/test_userspace_build.py` 的八项冷构建测试未重跑。相关三个 C/C++ TU 在三架构 Debug 的 Clang-Tidy 均通过，六个已修改 Python 文件 Ruff/格式通过。定向检查同时清理了 `validation.c` 既存的枚举混合初始化、整数乘法扩宽、缺少括号和嵌套条件诊断；没有全仓 lint 通过的声明。

首轮九配置 CTest 43/43 通过后，16 CPU 同镜像补验的 x64 Debug/Release 报告 `1789954683146518000`、`1789954701742534000` 通过；RV64 Debug Sv39 报告 `1789954711598472000` 在 `frame_validation` 的页表根 hash 断言失败，随后十一项信号 case 未运行，独立 `users.frame`/`users.uaccess` 仍通过。缩为默认 4 CPU 的 Sv39 报告 `1789954799611379000` 重复同因，排除需要 16 CPU 并发才能触发的假设。临时根项前后快照诊断 `1789954864950947000` 只发现 root entry 6 从空变为有效表描述符：它覆盖按需加载的 6 GiB sigreturn 用户返回桩。Sv48 下该区间与已有用户区共享更高层根项，故默认矩阵没有命中。

夹具现在先完成一次正常信号返回、确认 handler 执行，再冻结内核哨兵与根 hash；恶意输入发生在快照之后，严格 hash 断言没有删除或放宽。临时 `[DEBUG-sigframe-root]` 诊断及快照数组已撤回，生产内核未为该测试误报改变。修正后 4 CPU Sv39 `1789954959789531000` 与 16 CPU Sv39 `1789954967613549000` 通过。最终矩阵使用修正后的夹具重新运行，先前失败继续保留。

修正后的最终九 preset 构建及串行 CTest **43/43** 通过，未扩大默认时限。默认 x64/RV64 各 **30 guests / 210 cases**，ARM64 各 **28 guests / 208 cases**，其中 `users.signals` 为 19 项，host catalog 总计 233 项；注册池未扩容。每份功能报告 finalized、无未运行项且全部通过，报告快照、SHA-256 与当前 manifest 的 kernel/initramfs/debug-symbols 三类产物一致。

| Preset | 最终 CTest | 最终功能报告 ID | 16 CPU 补验报告 ID |
| --- | --- | --- | --- |
| x64-debug | 5/5 | `1789955287437091000` | `1789955068712308000` |
| x64-release | 6/6 | `1789955673730076000` | `1789955095537816000` |
| x64-relwithdebinfo | 5/5 | `1789955928121741000` | — |
| riscv64-debug | 4/4 | `1789955415847473000` | `1789955105532421000` |
| riscv64-release | 5/5 | `1789955768663328000` | `1789955139174015000` |
| riscv64-relwithdebinfo | 4/4 | `1789956014851168000` | — |
| arm64-debug | 5/5 | `1789955563892871000` | `1789955153918709000` |
| arm64-release | 5/5 | `1789955859330736000` | `1789955179092842000` |
| arm64-relwithdebinfo | 4/4 | `1789956096741307000` | — |

所有 ID 均位于 `build/<preset>/validation/<ID>/results.json`。六份同镜像补验每份 **3 guests / 34 cases**（signals/frame/uaccess）全部通过；均用 `--cpus 16`，RV64 另用 `--cpu rv64,sv48=false`，ARM64 另用 `--machine virt,gic-version=3`。逐 guest 确认实际参数、16 CPU online/work mask 和三类产物哈希，最终 CTest 之后再次确认补验与默认矩阵使用相同产物。该 CPU 数配置不表示信号帧由 16 个线程同时构造。

据此关闭 MOSS-003 的当前原生信号帧/备用栈不可信输入验收，不把结果外推为完整信号语义、共享 exec 协调、全部异常/抢占交错或真机验证。相关剩余项继续保留；原始溢出和 Sv39 夹具失败不被后续绿色报告覆盖。

### 3.41 当前源码与历史运行证据复核（2026-09-23，`abeba591`）

本节只核对源码和已有报告，未重新构建或运行 QEMU。第 3.40 节记录的九预设 CTest **43/43**、16 CPU/Sv39/GICv3 同镜像补验，是当时的运行证据；不能写成 `abeba591` 的新测试结果。下文的“已实现”只表示当前路径存在，不替代未列出的专项验收。

- `register_boot_devices()` 向 `DeviceManager` 注册启动时的中断控制器、计时器和可用串口设备及其 `BootDriver`，并检查设备进入 Active；HAL 仍负责实际硬件操作。旧审计中的设备数为 0 和 `UartDriver` 不代表当前启动路径。动态总线枚举、热插拔及通用 DMA 仍未由此实现。
- `sys_wait4()` 在准备睡眠后登记 waiter 并重查 Zombie，坏 status 的复制失败不提交 reap；console 使用受锁保护的检查/登记和多 waiter，pipe 也有阻塞等待与信号中断路径。剩余的是多读者、child-exit/RX 精确交错，以及 wait/nanosleep 的完整 EINTR/重启语义。
- `sleep_until()` 已处理定时器 arm 失败、跨 CPU 睡眠交接和同步取消；`clock_getres`、SIGCHLD 基本断言及 pipe/console 信号用例已进入默认功能集。第 3.23 节的 RV64 Debug 30 秒超时、3.14～3.15 节的 ARM64 停滞保留为历史失败，不再当作当前稳定复现。
- VFS 的 FD 访问模式、稳定 File 引用和池锁已有实现；pipe 空读/满写会等待，最后 writer 关闭才 EOF，断端写返回 EPIPE 并投递 SIGPIPE；inode/FD/pipe 槽回收和 `sys_pipe` 输出失败回滚也已有实现。原始 MOSS-024～026 的“未修复”描述只适用于旧基线；共享 offset、关闭并发、确定性交错和逐阶段故障注入仍需按验收项检查。
- 默认 `users.lifecycle` 循环 1,000 次，覆盖 fork/COW、信号、计时器、pipe、exec、exit/wait 及资源恢复；最近记录的九预设矩阵包含它。旧第 28 次停滞的因果对照和 1/16 CPU 长循环仍未完成。

### 3.42 execve 输入版本绑定（2026-09-23，工作区）

`sys_execve` 现在持有入口时的 `AddressSpace`，从同一版本复制 pathname、argv/envp 指针及字符串，复制完毕即释放。此前 pathname 读取之后的每次用户复制都会重新取得 `Process` 当前地址空间；若其间发布了新版本，一次调用会混用两个版本。

新增真实用户态 `users.exec/source_version`：在 pathname 读取后，验证钩子发布一个同地址但 `argv[0]` 从 `exec` 改成 `fail` 的地址空间。修复前 ARM64 Debug 的 `users.exec` 只有该项失败，其余 28 项通过；修复后九配置 `users.exec` 各 29/29、完整 CTest 合计 43/43 通过。隔离 userspace 构建夹具补齐 BusyBox 生成脚本及 `uv` 路径后，宿主 `scripts/tests` 为 386 passed、1 skipped。原始报告分别位于 `build/arm64-debug/exec-source-red/results.json`、`build/<preset>/exec-source-green/results.json` 和 `build/<preset>/exec-source-ctest.log`。

这只保证一次 `execve` 的输入来源版本一致；共享进程的线程停顿/退出、其他 CPU 已安装 root 协调、异步长期页 pin 和更广 VM 交错仍在 MOSS-002 中保持未完成。

### 3.43 缺页提交与同址 unmap 交错（2026-09-23，工作区）

`mm.concurrent/fault_unmap` 用现有双 CPU 协议固定顺序：CPU0 持目标地址空间的 VM 事务进入 demand fault 快照，CPU1 在同址 `unmap` 的事务入口等待；CPU0 提交新页后，CPU1 摘除 PTE/VMA。用例核对锁竞争次数、提交页与摘除页身份、目标页引用归零、源页内容及堆/PFA 基线。只在验证侧去掉对端 `unmap` 的 VM 锁时，原 `cow_fault`/`demand_fault` 仍绿而新增项变红；恢复后九配置 `mm.concurrent` 各 3/3、完整 CTest 合计 43/43 通过，宿主 runner 测试 140/140 通过。原始报告位于 `build/arm64-debug/fault-unmap-peer-red/results.json`、`build/<preset>/fault-unmap-green/results.json` 和 `build/<preset>/fault-unmap-ctest.log`。

这是生产 VM 原语上的同址 fault/unmap 确定性交错，不是从用户态调用 `munmap` 的端到端实验；进程级共享 exec、异步页 pin 及其余 VM 组合仍在 MOSS-002 中保持未完成。

### 3.44 未支持的多线程 exec 先失败关闭（2026-09-23，工作区）

当前没有用户态线程创建 syscall，但内核 `Process` 仍提供线程注册入口。`sys_execve` 现在只接纳恰好一个已注册线程的进程；`Process` 的 exec 门闩与注册前的线程计数预留按顺序一致的原子次序协调，使准备期间的新注册失败。多线程进程返回 EAGAIN，准备失败自动放开门闩；成功路径在不返回的用户态切换前显式放开。

新增真实 `execve` 回归：`shared_thread_gate` 先向子进程注册一个不入队的第二线程，再要求 `execve` 拒绝；`registration_gate` 在 pathname 复制后尝试注册第二线程，要求注册失败且正常 exec 成功。旧实现分别在该两项变红；修复后九配置 `users.exec` 各 31/31、完整 CTest 合计 43/43 通过。原始失败报告在 `build/arm64-debug/exec-gate-red/results.json`、`build/arm64-debug/exec-gate-registration-red/results.json`，最终报告在 `build/<preset>/exec-gate-sc/results.json` 和 `exec-gate-sc-ctest.log`。

这只是当前单线程能力边界的失败关闭；未在两个正在运行的共享线程上执行 Linux 式 `exec`，未停顿远端 CPU 或退休其旧 root，MOSS-002 的完整共享 exec 条目仍保持未完成。ADR-0024 的执行域/兼容服务分离也尚未实现。

### 3.45 缺页提交与 fork 克隆交错（2026-09-23，工作区）

`mm.concurrent/fault_fork` 复用双 CPU 确定性交错：CPU0 持目标地址空间的 VM 事务进入 demand fault 快照，CPU1 在 fork 使用的页表克隆事务入口等待；提交后才克隆。检查父子 PTE 均为只读 COW、同一提交页引用数为 2、原源页仍有独立引用且内容不变、锁竞争次数和堆/PFA 回收基线。只在验证侧去掉克隆的 VM 锁，原三项仍通过，新增项失败；恢复后九配置 `mm.concurrent` 各 4/4、完整 CTest 合计 43/43、宿主 runner 测试 140/140 通过。红例报告在 `build/arm64-debug/fault-fork-peer-red/results.json`，最终报告在 `build/<preset>/fault-fork-final/results.json` 和 `fault-fork-ctest.log`。

这是生产缺页和克隆原语上的软件 VM 事务交错，不是用户态 `fork` 与另一运行线程的端到端实验；活动 root、异步页 pin 和完整共享 exec 仍未闭合。

### 3.46 fork 克隆与同址 unmap 交错（2026-09-23，工作区）

`mm.concurrent/fork_unmap` 沿用双 CPU 协议：CPU0 持父地址空间的 VM 事务，在同一临界区克隆页表并复制 VMA；CPU1 在同址 `unmap` 入口等待，克隆完成后才摘除父 PTE/VMA。检查子页仍为只读 COW、页面只剩子引用且内容不变、父映射已撤销，以及锁竞争与堆/PFA 基线。验证侧仅跳过这次 `unmap` 的 VM 锁时，原四项通过而新增项失败；恢复后九配置 `mm.concurrent` 各 5/5、完整 CTest 合计 43/43、宿主 runner 测试 140/140 通过。红例报告在 `build/arm64-debug/fork-unmap-peer-red/results.json`，最终报告在 `build/<preset>/fork-unmap-final/results.json` 和 `fork-unmap-ctest.log`。

测试调用的是 `sys_fork` 所用的生产克隆原语，目标 root 未装入硬件；这不代表用户态两个运行线程共享地址空间时的完整 fork/unmap 行为已验收。

### 3.47 x64 PVH 非 RAM 区间进入启动保留集合（2026-09-23，工作区）

x64 PVH 解析现在把低于 4 GiB 的非 RAM 内存表区间记录到 `reserved_regions`，跨 4 GiB 的区间先裁剪；区间溢出或保留槽不足直接拒绝启动。PFA 原有的 metadata 放置和自由块发布均排除该集合，因此重叠的非 RAM 描述符不会因另一条 RAM 描述符而被发布为可分配页。

真实 QEMU 负向验收在 PVH ELF 入口暂停同一生产镜像，将现有非 RAM 描述符改为覆盖主 RAM 区间并保留原 type；修改前内核仍完成启动，修复后在内存管理阶段失败且不产生完成标记。x64 Debug、Release、RelWithDebInfo 各八个 PVH 启动场景通过，正常 initrd 大小/位置变化和原有失败路径仍绿；九配置完整 CTest 合计 43/43、宿主硬件回归 11/11 通过。初次 RelWithDebInfo CTest 因验收脚本的 Unix socket 路径过长使 QEMU 无法启动；改用短临时路径后，x64 三配置 CTest 重跑通过，最终脚本调整后的 PVH 单项又各 1/1 通过。旧逻辑红例在 `build/x64-debug/pvh-reserved-old-red/results.json`，修复报告在 `build/x64-<config>/pvh-reserved-type-final/results.json`、`pvh-reserved-socket-ctest.log` 和 `pvh-reserved-type-ctest.log`。

低于 `kernel_end` 的完整启动对象仍未列齐，也未回收那部分内存；其他 PVH 异常表组合和真实固件场景仍归 MOSS-005，不能据此关闭整项。

### 3.48 x64 PVH 非 RAM 条目长度溢出验收（2026-09-23，工作区）

在真实 PVH ELF 入口把已有非 RAM 描述符改为 `base=UINT64_MAX, size=2`，要求启动解析拒绝会回绕的区间并报告 `BOOT ERROR: invalid PVH memory map entry`。只移除生产溢出检查时，原八个 PVH 场景仍通过，新增场景却错误完成启动；恢复后 x64 Debug、Release、RelWithDebInfo 各九场景及完整 CTest 合计 16/16 通过。红例在 `build/x64-debug/pvh-overflow-old-red/results.json`，最终报告在 `build/x64-<config>/pvh-overflow-final/results.json` 和 `pvh-overflow-ctest.log`。

本项补的是非 RAM 区间的真实启动负向验收；仍未穷尽 PVH 表的容量、别名与固件兼容组合，也不改变 `kernel_end` 以下的保守保留策略。

### 3.49 x64 PVH initrd 与非 RAM 描述符别名拒绝（2026-09-23，工作区）

PVH initrd 原先只要求被 RAM 条目覆盖；当同一物理区间也被非 RAM 条目保留时，旧内核仍完成启动并进入 shell。现在 `valid_pvh_initrd` 在接受模块前检查保留区重叠，冲突时报告 `BOOT ERROR: invalid PVH initrd module`。真实 PVH ELF 入口注入仅覆盖 initrd 的非 RAM 描述符，旧逻辑红例在 `build/x64-debug/pvh-reserved-initrd-old-red/results.json`，修复后三套 x64 构建各十场景通过。

原有“大范围重叠”场景改为只保留 RAM bank 中 initrd 之前的区间，使它继续单独约束 PFA：暂时移除保留区传递时内核错误完成启动（`build/x64-debug/pvh-overlap-no-reserve-red/results.json`），恢复后在内存初始化阶段拒绝。x64 Debug、Release、RelWithDebInfo 完整 CTest 合计 16/16 通过；最终报告在 `build/x64-<config>/pvh-reserved-initrd-final/results.json`。完整低地址保留与回收、更多 PVH 异常表组合仍未完成。

### 3.50 x64 PVH 重叠 RAM 描述符验收（2026-09-23，工作区）

在真实 PVH ELF 入口把现有非 RAM 描述符改成与最大 RAM bank 完全重复的 RAM 描述符。`PageFrameAllocator::parse_memory_layout` 应在内存初始化阶段拒绝重叠可用区；暂时移除其重叠检查时，启动越过内存初始化后触发 x64 GP 异常，红例保存在 `build/x64-debug/pvh-ram-overlap-no-guard-red/`。恢复检查后，x64 Debug、Release、RelWithDebInfo 各十一项 PVH 场景与各自的 `moss-pvh-initrd` CTest 均通过，报告见 `build/x64-<config>/pvh-ram-overlap-final/results.json`。

本项验证了现有 PFA 规则在真实 PVH 输入路径上的作用；更多异常表组合及低地址启动对象显式保留/回收仍未完成。

### 3.51 x64 PVH 内存表准入边界验收（2026-09-23，工作区）

真实 PVH ELF 入口新增三种负向输入：内存表计数超出当前 128 项上限、描述符的保留字段非零，以及 RAM 起点等于当前 4 GiB 身份映射上界。启动分别报告 `invalid PVH start info`、`invalid PVH memory map entry` 和 `invalid PVH RAM range`，均未完成启动。x64 Debug、Release、RelWithDebInfo 各十四场景及各自的 `moss-pvh-initrd` CTest 通过，报告见 `build/x64-debug/pvh-admission-debug/results.json` 与 `build/x64-{release,relwithdebinfo}/pvh-admission-final/results.json`。

这项只把现有准入检查接入真实 PVH 启动回归；保留区/可用区数组容量、其他固件表组合及低地址回收仍未穷尽。

### 3.52 IRQ 注销与回调 context 生命周期（2026-09-23，工作区）

`GenericInterruptController` 原先只用共享指针延长中断描述符寿命，注销移除表项后就返回；另一 CPU 已取得描述符却尚未退出回调时，注册者仍可能释放裸 `context`。现在描述符把回调准入和停止准入串行化，注销先关闭准入并禁用 IRQ，等待已进入的回调退出后再摘除表项；注销进行中重复注销或重新启用同一 IRQ 返回 `ResourceBusy`。注销等待必须由线程上下文调用，回调不能同步注销自身。

双 CPU `interrupts.smp/irq_context_retirement` 让 CPU1 持有旧回调租约，CPU0 同时注销；临时移除停止准入和等待时用例稳定 `case_timeout`（`build/x64-debug/irq-unbind-no-retire-red/results.json`），恢复后九构建配置目标用例通过。完整 CTest 九配置 43/43，宿主回归 151/151；同时修正 PVH initrd 宿主用例对现有函数签名的调用，并补局部保留区重叠边界。该交错验证的是与真实 IRQ 路径共用的描述符准入协议，尚未构造硬件 IRQ 回调与动态驱动解绑的完整交错；MOSS-006 仍未关闭。

### 3.53 硬件 IPI 初始化失败的 SGI 回滚（2026-09-23，工作区）

`SimpleHardwareIpi::initialize()` 原先注册 Ping 后若 Reschedule 注册失败，或两个 SGI 注册后启用失败，会直接返回；`initialized_` 仍为 false，析构也不注销已注册的描述符，留下借用已删除对象的 `context`。现在按已取得的 SGI 所有权逐项注销，等待旧回调退出后才允许释放对象；已有的冲突注册保持原样。宿主故障注入直接编译生产 `initialize()`，覆盖首个/第二个 SGI 冲突、两个启用失败以及失败后重试；提交前源码在此测试中失败。九配置构建、完整 CTest 43/43 及宿主硬件回归 12/12 通过。宿主替身没有投递真实 SGI；动态设备解绑和实际硬件 IRQ 回调仍需独立验收。

### 3.54 IPC 服务注销与连接发布交错（2026-09-23，工作区）

`IpcManager::connect_to_service()` 原先先取得服务共享指针，再在锁外初始化通道；若此时 `unregister_service()` 删除服务并扫描完现有连接，旧连接仍可随后发布新通道，留下无服务归属的连接。容量检查也不与发布串行化。现在服务注册/注销、借用名称的比较、连接最终准入与多表发布、断开连接共用生命周期锁；耗时的通道初始化在锁外完成，发布前重新确认同一服务仍在表中且未超出容量。注销移除服务后再关闭此前完整发布的通道；断开时把通道的最终释放移到锁外。

宿主回归直接编译生产连接方法，在初始化中同步移除服务；提交前源码会错误发布通道，新实现拒绝。九配置的真实内核 `containers.ipc_service_lifecycle` 还覆盖重名拒绝、按名连接、容量、断开后重连、注销及共享页回收；九构建配置、完整 CTest 43/43 与宿主相关回归 150/150 通过。x64 RelWithDebInfo 完整测试曾一次在独立的 `mm.concurrent/fault_unmap` 页引用断言处失败；该项随后定向连续 11 次及完整重跑通过，后续根因与修复见 3.55。这只验收服务与连接的发布/移除边界，进程退出清理、在途消息、借用名称的外部有效期和全分配阶段失败回滚仍需专项验收。

### 3.55 缺页与 unmap 交错测试的提交页身份采样（2026-09-23，工作区）

`mm.concurrent/fault_unmap` 原先在 `resolve_fault()` 返回之后读取目标 PTE，作为 CPU0 刚提交的页身份；该调用返回时 VM 锁已释放，CPU1 可能先完成同址 unmap，使 PTE 为空。失败现场为 `owner_page=0`、`peer_page` 非零、目标映射/VMA 均已撤销且页引用为 0，说明这是测试采样竞态，不能据此断言生产 VM 事务失败。旧镜像定向运行分别在第 36 次和第 31 次复现；修复后在生产缺页路径新增弱验证钩子，在映射提交、VM 锁仍由调用者持有时记录物理页，保留原有的锁竞争和页回收检查。修复镜像 x64 RelWithDebInfo 连续 200 次通过；临时移除 CPU1 的 VM 锁后 `fault_unmap` 仍按预期失败，说明新观察点没有掩盖缺失事务锁。九配置定向 `mm.concurrent`、完整 CTest 43/43 及宿主 runner 回归 140/140 通过。

这只修正验证侧的页身份观察时点。用户态端到端并发、共享 exec/root、并发 OOM 回滚和其他 VM 组合仍归 MOSS-002/008，未因此关闭。

### 3.56 断言失败后的 case 报告分类（2026-09-23，工作区）

宿主 `Protocol.accept()` 原先在任一 `case_end.failed > 0` 后拒绝下一条 `case_start`。真实内核会继续执行后续 case 并发送完整的 `end`，因此 3.55 的红例虽已在串口中报告 `fault_unmap` 断言失败，宿主却标为 `infrastructure: invalid case start`，丢失后续 case 与完成事件。现在继续校验 case 顺序、活动状态和数量，但允许断言失败后接收后续 case。新增宿主红绿回归；重放原始失败串口可解析全部五项，结果为 `failed/assertion`，而非基础设施错误。宿主 runner 测试 141/141、x64 Debug 完整 CTest 5/5 通过。

这只修复断言的报告归类；非法事件顺序、缺失完成、超时和 panic 仍按各自协议拒绝。MOSS-028 的其他覆盖缺口仍未关闭。

### 3.57 验证输入缺失与未运行套件的负向验收（2026-09-23，工作区）

新增宿主负向回归：即使生产内核/initramfs 仍存在，缺少验证内核或验证 initramfs 时，`Artifacts.snapshot_validation()` 也必须在装载前拒绝，不能退回生产镜像。CLI 手动复核缺少验证内核时退出码为 1，未生成虚假的成功报告。另以两个套件的 runner 调用模拟首个 guest 被取消，核对命令退出码为 1、报告 `finalized` 且第二项在 `not_run` 中、JUnit 对第二项逐 case 标为 skipped，而非通过。宿主 `test_artifacts.py` 与 `test_kernel_validation.py` 合计 187 passed、1 skipped；此项只验收宿主输入/报告路径，没有启动真实 QEMU，也不替代 ARM64 历史失败重放或 T01～T12 审计覆盖。

### 3.58 ARM64 `containers.smp` 历史超时重放入口（2026-09-23，工作区）

新增 `scripts/replay_arm64_containers_smp.sh`，逐次调用生产验证 runner 的 ARM64 Debug `containers.smp`，保留默认四核、2 GiB、5 秒 case deadline 与 60 秒 guest deadline；每次单独保存报告，首个失败立即停止，且比较报告中的镜像/initramfs/符号哈希，拒绝把重建前后的运行混作同一重复样本。命令为 `scripts/replay_arm64_containers_smp.sh build/arm64-debug/moss-artifacts.json 100`，可选第三参数指定输出目录。脚本经 Bash 语法、ShellCheck 和两次端到端冒烟检查；同一当前镜像的独立 100 次定向运行全部通过，100 份报告均 finalized、无未运行项，镜像与 fixture 哈希各只有一种。3.14 的旧 Zombie 后 `case_timeout` 报告已不在当前构建目录，当前 100 次未复现不能证明旧调度/wait 根因已经消失；MOSS-017/018 与 A1b 的历史因果确认继续保持未完成。

### 3.59 wait4 首次扫描与登记间的 child-exit 交错（2026-09-23，工作区）

新增真实用户态 `users.signals/wait_registration`：父进程先布置验证门闩，子进程绑到 CPU1 并用 pipe 确认已运行；父进程首次扫描没有 Zombie 后，验证钩子放行子进程。子进程发布 Zombie 并执行真实父等待队列唤醒，此时父进程尚未登记；另一个钩子确认唤醒已经完成，父进程才继续 `prepare/register/recheck/commit` 并回收状态码 42。钩子只观察和控制顺序，不替代生产唤醒或重查逻辑。

临时移除 `sys_wait4()` 登记后的 Zombie 重查，x64 Debug 的新用例在 `wait_registration` 稳定报告 `case_timeout`（`build/x64-debug/wait-registration-no-recheck-red/results.json`）；恢复后，三架构九预设的定向 `users.signals` 均为 20/20。宿主 runner 回归为 187 passed、1 skipped；九预设完整 CTest 为 x64 16/16、ARM64 14/14、RV64 13/13，合计 43/43（40 项 `kernel` 标签与 3 项 Release benchmark）。RX 与登记交错、多读者、wait EINTR/重启和历史 `containers.smp` Zombie 超时因果仍未关闭。

### 3.60 wait4 信号中断与准备睡眠交接（2026-09-23，工作区）

`sys_wait4()` 原先被信号唤醒后只重新扫描子进程并再次睡眠；没有 Zombie 时，已捕获的信号也不会使阻塞等待返回。现在沿用 pipe/console 的可中断信号判定：先让 Zombie/`WNOHANG` 优先，再对可中断的待处理信号返回 `-EINTR`；准备睡眠改用共享 `moss_prepare_io_wait()`，让检查后、睡眠发布前到达的信号也能自唤醒。等待者仍在提交睡眠后从队列摘除，坏 status 指针仍不消耗 Zombie。

新增 `users.signals/wait_interrupted`：子进程绑到 CPU1，验证父进程的真实 waitpid 帧已经处于 Sleeping 后才发送 SIGUSR1，并等待父进程的 pipe 确认才退出。父进程要求首次 wait 返回 `-EINTR`、status 保持哨兵值且 handler 已运行，然后放行子进程并成功 reap。临时恢复旧 wait 实现时，新用例在 `wait_interrupted` 报 `case_timeout`（`build/x64-debug/wait-interrupted-old-red/results.json`）；修复后三架构九预设定向 `users.signals` 各 21/21、完整 CTest 43/43，宿主 runner 回归 187 passed、1 skipped。当时 `sigaction` 仍拒绝 SA_RESTART，wait 自动重启和 RX/多读者交错尚未验收。

### 3.61 nanosleep 捕获信号中断和剩余时间（2026-09-23，工作区）

`sleep_until()` 原先把信号造成的提前唤醒也当作定时器到期，返回 0。现在每次阻塞前和被唤醒后都检查 deadline 与可中断的待处理信号；复用 `moss_prepare_io_wait()` 覆盖信号检查与发布 Sleeping 之间的窗口。返回前仍同步取消栈上 timer；被捕获信号中断时返回 `-EINTR`，两个相对调用向非空 remaining 写入剩余纳秒，绝对 deadline 调用保持 remaining 不变。忽略信号或其他提前唤醒会继续等到原 deadline。

新增三个真实用户态 `users.timers` 用例：CPU1 上的子进程观察父进程真实 nanosleep/clock_nanosleep 帧完成 Sleeping 交接后发送 SIGUSR1，并等待父进程确认才退出，避免子进程退出造成第二个唤醒。分别验证原生 nanosleep、clock_nanosleep 相对/绝对调用的 EINTR、handler 和 remaining 语义。旧实现的 x64 Debug 首个新用例断言失败（`build/x64-debug/timer-signal-old-red/results.json`）；修复后三架构九预设的定向 `users.timers` 各 10/10，完整 CTest 43/43，宿主 runner 187 passed、1 skipped。当时更广的跨 CPU timer 交错、STOP/CONT 和 SA_RESTART 仍单独保留。

### 3.62 console 空检查与 waiter 登记之间的真实 RX 排队（2026-09-23，工作区）

ARM64 Debug 的生产镜像在 `console::getc_blocking()` 空 ring 检查后、仍持有 `event_lock` 且尚未登记 waiter 时提供一个无行为的弱符号停点。新增 `--registration-race` 探针让 GDB 停在该符号，宿主将真实串口命令送入 QEMU，并在停机期间读取 PL011 UARTFR，确认 RX FIFO 已非空才恢复；随后要求 shell 完成 exec/wait 和后续命令。原有首次 VFS 读取前输入探针继续单独运行。GDB 不读取 FIFO 字节，也不改写内核状态。

临时移除 waiter 发布时，同一探针仍命中停点并确认 UART RX 已排队，但首条命令后停滞，12 秒负向运行记录为 `error/timeout`、`completed_steps=2`（`build/arm64-debug/console-registration-no-waiter-red/results.json`）；恢复后定向 `moss-console-registration` 与 `moss-console-input` 均通过。该试验固定了**硬件字节到达**的窗口；GDB 暂停所有 vCPU，未强制 IRQ handler 在登记前执行。后续双读者及跨 CPU IRQ 交错见 3.63～3.64。

新增的默认 ARM64 Debug CTest 与原探针并行保留；三架构九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44。宿主生产启动探针测试 9/9，Ruff 格式与静态检查通过。

### 3.63 console 双读者的真实输入与唤醒（2026-09-23，工作区）

新增 `users.signals/console_multi_reader`：两个子进程分别绑到 CPU1/CPU2 并各从 `/dev/console` 读一个字节。父进程通过验证调用确认两者的真实 read 帧已进入阻塞状态；RV64 仍是轮询路径，只确认活跃 read 帧。随后父进程输出独立标记，宿主 runner 收到该标记才向 QEMU 串口发送 `ab`。两个子进程分别经 pipe 返回所读字节，父进程要求结果恰好是 `a` 和 `b`，两个子进程均正常退出。父进程在上报用例结果前补换行，避免 console 回显粘连验证协议。

首轮宿主匹配漏掉串口行尾 `\r`，没有注入输入，x64 Debug 在新用例超时；改为复用协议解析时的行尾规范化后，x64/ARM64/RV64 Debug 均通过。临时把 RX 唤醒缩成只唤醒第一个 waiter，x64 Debug 的旧用例通过，新用例在宿主已注入 `ab` 后 `case_timeout`（`build/x64-debug/console-multi-one-wake-red/results.json`）；恢复全员唤醒后，三架构九预设 `users.signals` 各 22/22，完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44。宿主 runner 测试为 187 passed、1 skipped，Ruff 检查通过。ARM64/x64 验证多等待者队列，RV64 验证两个轮询读者；后续 IRQ/登记交错见 3.64；SA_RESTART 在当时仍待验收。

### 3.64 console IRQ handler 与等待登记的双 CPU 交错（2026-09-23，工作区）

新增仅在 ARM64/x64 默认功能集运行的 `users.console_irq/irq_before_registration`。读者固定在 CPU1，在空 ring 检查之后持有 console 事件锁；父进程确认读者到达该点后，宿主向真实 QEMU 串口注入 `r`。UART IRQ 默认投递到 CPU0，验证镜像的 RX 钩子记录 handler 已在 CPU0 抵达事件锁前，然后读者才继续登记 waiter 并释放锁。父进程要求读者从 `/dev/console` 得到该字节、经 pipe 返回且正常退出，最后检查两个钩子的记录。生产镜像的钩子仍为空实现；原有 RX 和等待协议不变。RV64 使用轮询 console，故不运行该 IRQ 专项。

ARM64/x64 六配置的真实输入用例均通过。临时去掉 waiter 发布后，宿主仍注入 `r`，x64 Debug 新用例按预期 `case_timeout`（`build/x64-debug/console-irq-no-waiter-red/results.json`）；源码已恢复。该测试把 IRQ handler 抵达与 reader 登记的顺序固定在不同 CPU 上，覆盖先前 3.62 的全 vCPU 暂停探针未覆盖的并发窗口；SA_RESTART 在当时仍待实现。

并行九预设首轮中，RV64 Release 的旧 `interrupts.smp/irq_context_retirement` 一次断言失败：旧测试在 `end_callback()` 释放租约后才写完成标志，注销可在这两步之间合法返回。10 次定向重放及一次完整 CTest 重试通过；将完成标志移到释放租约之前后，最终九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44。此修正只消除测试自身的假失败，不改变 IRQ 注销实现。独立 console 宿主夹具补齐生产镜像的两个空验证钩子后，专项测试 32/32 通过；完整宿主测试 393 passed、1 skipped，Ruff 格式与静态检查通过。

### 3.65 捕获信号后的限定 SA_RESTART 重试（2026-09-23，工作区）

`sigaction` 现在接受原生 `SA_RESTART`，mlibc 在公共标志与 Moss 原生位值之间双向转换。系统调用返回 `-EINTR` 时，只有 `wait4/waitpid/read/write` 保存重试现场；信号处理函数启用 `SA_RESTART` 才在信号帧中退回到原系统调用指令，并恢复被返回值覆盖的首参数（ARM64/RV64）或系统调用号（x64）。`sigreturn` 按普通现场恢复路径重新执行该调用。无信号处理函数、未启用标志或其他调用不会重试；已完成部分传输的正数返回值也不会重复读写。原生 nanosleep 与 clock_nanosleep 即使启用该标志仍报告 `EINTR` 和既有 remaining 语义。

新增真实用户态 `users.signals/wait_restarted`、`pipe_restarted`（读、写）及 `console_restarted`。子进程确认父进程的真实阻塞帧后发信号，wait/pipe 的处理函数才放行子进程；console 的宿主输入在处理函数打印握手标记后才注入，确保观察的是重试的 read。`pipe_partial_interrupt` 改为带 `SA_RESTART` 验证已传字节数不被重复处理；三个 `users.timers` 中断用例改为带该标志，继续要求 `EINTR`；libc 验证同时检查 ONSTACK/RESTART 往返和未支持标志的拒绝。

三架构 Debug 定向运行的 `users.signals` 各 25/25、`users.timers` 各 10/10、`users.libc` 各 2/2。九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，修改的 runner 文件通过 Ruff 格式与静态检查。此项只覆盖声明的可重启调用子集；CPU-bound 信号投递、STOP/CONT、其他阻塞调用及历史 SMP 超时因果仍按 MOSS-018/020 保留。

### 3.66 CPU-bound 用户循环中的 IRQ 返回信号投递（2026-09-23，工作区）

新增 `users.signals/cpu_bound_irq`：子进程绑到 CPU1，在不含系统调用的用户态循环内等待；验证内核以该子进程的 PC 范围观察至少两次用户返回后，CPU0 才发送 SIGUSR1。handler 必须在子进程再次调用系统调用之前运行，子进程随后退出且父进程核对状态。三架构 Debug 定向 `users.signals` 各 26/26 通过。

x64 初始验证在该用例超时：GDB 快照显示子进程仍在 CPU1 的循环中，SIGUSR1 已处于未屏蔽 pending 状态，IRQ 返回曾发生但不再持续。次级 CPU 从空闲状态派发任务时现在重新装载 LAPIC 单次定时器；CPU0 的定时器仍由 HrTimer 队列管理。修复后 x64 用例通过。此项验证 CPU-bound 的中断返回投递，STOP/CONT 与其他等待状态语义仍保留在 MOSS-020。

九预设完整 CTest 均通过：x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，修改的 runner 文件通过 Ruff 检查与格式检查。

### 3.67 STOP/CONT 的停止交接与恢复（2026-09-23，工作区）

新增 `users.signals/stop_continue`：CPU1 子进程进入无 syscall 的用户循环，CPU0 发送 SIGSTOP 或默认动作的 SIGTSTP。父进程确认子进程完成调度切出、CPU1 不再以它为当前任务，并在停止期间发送 SIGUSR1；随后分别以默认、忽略及已屏蔽但已注册 handler 的 SIGCONT 恢复，检查 SIGUSR1 仅在恢复后处理、SIGCONT handler 在解除屏蔽后才执行。另验证停止期间 SIGKILL 能结束子进程，以及已屏蔽 SIGTSTP/SIGCONT 在两种生成顺序下互相清除 pending 位。

旧实现的 x64 Debug 新用例超时（`build/x64-debug/validation/1790156059089082756/results.json`）：子进程已标为 Stopped，却仍占用 CPU1 的用户现场。现在 STOP 在持有 `sleep_lock` 时登记停止交接并退出运行队列，通过 bootstrap 保存续执行现场后才允许远端唤醒发布；CONT/KILL 在生成时唤醒已停止任务，即使 CONT 被屏蔽或忽略也能恢复。生成 STOP/CONT 时清除相反组的待处理标准信号。三架构 Debug 定向 `users.signals` 各 27/27 通过。九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，修改的 runner 文件通过 Ruff 与格式检查。

此项关闭限定的 STOP/CONT 停止与恢复用例，不提供 `waitpid(WUNTRACED/WCONTINUED)` 状态通知，也不代替更广信号与阻塞调用交错验收；MOSS-020 仍保留。

### 3.68 waitpid 的一次性停止/继续状态报告（2026-09-23，工作区）

新增 `users.signals/wait_job_status`：CPU1 子进程确认 CPU0 父进程的真实 `waitpid(WUNTRACED)` 帧已进入 Sleeping，才向自身发送 SIGSTOP。父进程先用坏 status 指针要求 `EFAULT` 且事件不被消耗，再要求停止状态为 `(SIGSTOP << 8) | 0x7f`；相同事件只能报告一次，不带 `WUNTRACED` 的 `WNOHANG` 不得报告停止。发送 SIGCONT 后，`WCONTINUED` 返回 `0xffff` 且只能报告一次；最后 SIGUSR1 使子进程正常退出，普通 waitpid 才执行回收。新增选项与状态编码同 mlibc 的 Linux 兼容 `abi-bits/wait.h`。

旧实现拒绝 `WUNTRACED/WCONTINUED`，x64 Debug 的新增用例先报断言失败（隔离工作树报告 `1790157676594790066`）。现在 STOP 在调度交接时发布带代际号的状态，CONT 在生成时发布继续状态，父等待队列与 SIGCHLD 收到通知；退出清除旧 job-control 事件。waitpid 先用 CAS 保留当前代际事件，再写用户状态；坏指针时仅在事件未被新状态替换的情况下恢复并唤醒等待者，避免重复报告或清除后来的事件。三架构 Debug 定向 `users.signals` 各 28/28 通过。隔离工作树九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，修改的 runner 文件通过 Ruff 与格式检查。

此项只覆盖单线程子进程的停止/继续报告；当时进程组选择式 wait、`SA_NOCLDSTOP`、信号致死状态的完整 POSIX 编码和更广并发仍未实现。信号致死状态、`SA_NOCLDSTOP` 和进程组 wait 的后续修复分别见 3.69～3.71；MOSS-020 继续保留。

### 3.69 waitpid 区分普通退出与信号致死（2026-09-23，隔离工作树）

新增 `users.signals/signal_exit_status`：子进程分别以 SIGKILL、`_exit(-SIGSEGV)` 和非法用户地址访问终止，父进程要求 `waitpid` 依次返回原始状态 `SIGKILL`、`((unsigned char)-SIGSEGV) << 8` 和 `SIGSEGV`。这区分信号致死与数值相同的普通退出；不声称内核已经生成 core dump。旧实现将 SIGKILL 和 SIGSEGV 两种致命信号折成普通退出码，x64 Debug 新用例先报断言失败（隔离工作树报告 `1790159394526716711`）。

`Process` 在发布 Zombie 前分别保存内部退出码和终止信号，`wait4` 根据两者产生状态；sys_exit 保持普通退出，用户返回的致命信号与三架构异常桥传入显式信号号。原来把 SIGSEGV/SIGFPE/SIGPIPE 当作退出码的 VM、uaccess、FP、信号帧及子镜像断言已同步改为核对原始信号状态。三架构 Debug 定向 `users.signals` 各 29/29 通过；x64 Debug 完整测试首轮暴露两处遗留断言，修正后 `users` 和 `users.uaccess` 专项通过。九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，修改的 runner 文件通过 Ruff 与格式检查。

此项只关闭已覆盖的信号致死 wait 状态编码；当时进程组选择式 wait、`SA_NOCLDSTOP`、core dump 状态位与更广并发仍保留在 MOSS-020。`SA_NOCLDSTOP` 和进程组 wait 的后续修复分别见 3.70～3.71。

### 3.70 SA_NOCLDSTOP 抑制停止/继续通知但保留 waitpid 唤醒（2026-09-23，隔离工作树）

`users.signals/no_cldstop` 复用父进程真实阻塞的 waitpid 探针：子进程确认父进程已在 `waitpid(WUNTRACED)` 中睡眠后自发 SIGSTOP。父进程设置 SIGCHLD handler 和 `SA_NOCLDSTOP`，要求 STOP、CONT 均可由 `waitpid` 报告，但这两个事件都不调用 handler；最终正常退出仍须调用 handler 并返回普通退出状态。mlibc 验证公共 `SA_NOCLDSTOP` 与原生位值双向转换，未知标志仍被拒绝。

旧实现先因拒绝标志使 x64 Debug 新用例失败（报告 `1790160982563842243`）；仅放开标志后用例仍因停止/继续发送 SIGCHLD 而失败（报告 `1790161025512920397`）。现在作业状态通知先检查父进程 SIGCHLD action 的标志；只抑制 SIGCHLD，仍唤醒父进程等待队列。三架构 Debug 定向 `users.signals` 各 30/30、`users.libc` 各 2/2 通过。九预设完整 CTest 为 x64 16/16、ARM64 15/15、RV64 13/13，合计 44/44；宿主测试 393 passed、1 skipped，Ruff 和修改行格式检查通过。

此项只覆盖单线程子进程的停止/继续抑制和退出仍通知；当时进程组选择式 wait、`SA_NOCLDWAIT`、信号 action 的并发更新与更广 job control 仍保留在 MOSS-020。进程组 wait、`SA_NOCLDWAIT` 的后续修复分别见 3.71～3.72。

### 3.71 waitpid 按进程组筛选退出和作业状态（2026-09-23，隔离工作树）

`users.signals/wait_process_group` 让子进程调用 `setpgrp`，在父进程真实阻塞于 `waitpid(-pgid, WUNTRACED)` 后自发 SIGSTOP；父进程分别检查负进程组选择的 STOP、CONT、退出与 EFAULT 不消耗事件。仅有该组子进程时，`waitpid(0, WNOHANG)` 和不存在组的选择须返回 ECHILD，不因其他组的子进程存在而阻塞；另起继承父组的子进程验证 `waitpid(0)` 成功回收。旧实现拒绝组选择，新用例 x64 Debug 失败（报告 `1790162091151831593`）。

现在 `wait4/waitpid` 对僵尸、停止/继续事件、无匹配子进程以及入睡后的重查使用相同的 PID/进程组选择规则；对超出原生 PID 范围的正负参数返回 ECHILD，先检查范围再取负值。`pgid` 改为原子访问，以免跨 CPU 的 `setpgrp` 写入与父进程扫描形成数据竞争。三架构 Debug 定向 `users.signals` 各 31/31 通过；九预设完整 CTest 合计 44/44，宿主测试 393 passed、1 skipped，Ruff 与修改行格式检查通过。

此项覆盖稳定进程组成员关系下的 wait 筛选和等待唤醒；当时组成员在等待期间变化的交错、`SA_NOCLDWAIT`、信号 action 的并发更新与完整 job control 仍保留在 MOSS-020。后续分别见 3.72～3.74。

### 3.72 SA_NOCLDWAIT 与显式 SIG_IGN 自动回收子进程（2026-09-23，隔离工作树）

[POSIX.1-2024 的退出语义](https://pubs.opengroup.org/onlinepubs/9799919799/functions/_exit.html)要求父进程设置 `SA_NOCLDWAIT` 或显式将 SIGCHLD 置为 `SIG_IGN` 时丢弃终止状态、避免 Zombie，并使等待该子进程的 `waitpid` 在无匹配子进程时返回 ECHILD。`users.signals/no_cldwait` 分别覆盖带 handler 的 `SA_NOCLDWAIT`、默认 handler 配合该标志、显式 `SIG_IGN` 三种情况：子进程在 CPU1 等父进程真实睡入 `waitpid` 后退出；父进程要求 status 未写、返回 ECHILD、PID 从进程表消失。此实现对非显式忽略的父进程发送 SIGCHLD，带 handler 的用例验证通知到达；显式忽略时不发送。旧实现拒绝新标志，新用例在 x64 Debug 失败（报告 `1790163233055752567`）。

退出路径现在先移除进程表记录和父子关系，再通知父进程；退出进程的最后引用由调度器持有至切回稳定栈之后，避免提前释放当前线程栈。普通 Zombie 仍只唤醒一个独占 wait 者；自动回收时唤醒全部 wait 者，让各自重新判断是否应返回 ECHILD。原生及 mlibc `SA_NOCLDWAIT` 标志往返已接通，默认 SIGCHLD disposition 仍保留可等待的退出状态。三架构 Debug 定向 `users.signals` 各 32/32、`users.libc` 各 2/2 通过，x64 Debug `users.lifecycle` 1,000 次通过。九预设完整 CTest 合计 44/44；宿主测试 393 passed、1 skipped，Ruff 与修改行格式检查通过。

此项覆盖直接子进程的自动回收；当时信号 action 并发更新、重设 SIGCHLD 时已存在的 Zombie、重认领子进程及更广 job control 交错仍保留在 MOSS-020。action 一致快照及更新交错的后续修复见 3.74。

### 3.73 waitpid 等待期间进程组变更的唤醒（2026-09-23，隔离工作树）

`users.signals/wait_group_change` 让 CPU1 子进程先确认 CPU0 父进程已真实睡入 `waitpid(0)`，再分别通过 `setpgrp` 和 `setsid` 离开父进程组。父进程须在仍有该子进程、但已无匹配组成员时返回 ECHILD，status 不被改写；之后仍可用明确 PID 等待并回收子进程。旧实现只在退出或作业状态变化时唤醒，x64 Debug 新用例在 `wait_group_change` 稳定超时（报告 `1790164749495861830`）。

两个改变 pgid 的 syscall 现在共用发布与唤醒路径：pgid 原子写入后唤醒父进程的全部 wait 者，让各自重查选中的子进程集合。若变化发生在首次扫描后、登记前，原有登记后重查负责发现它；若发生在登记后，新唤醒负责打断睡眠。三架构 Debug 定向 `users.signals` 各 33/33 通过；九预设完整 CTest 合计 44/44，宿主测试 393 passed、1 skipped，Ruff 与修改行格式检查通过。

此项验收单个子进程通过现有公开 `setpgrp`/`setsid` 路径离组时的等待交错；进程组的其他 POSIX 限制、并发重认领、当时未修复的信号 action 更新及完整 job control 仍保留在 MOSS-020。action 的后续修复见 3.74。

### 3.74 信号 action 的一致快照与更新交错（2026-09-23，隔离工作树）

`Process::SignalState` 原来把可写数组引用直接交给 syscall、fork、exec 和信号路径；`sys_sigaction` 分字段写 handler/mask/flags，另一 CPU 的子进程退出、作业状态通知或信号投递可能读到混合状态。`users.signals/sigaction_race` 在旧 action 复制到用户态之后、发布新 action 之前插入一次受控更新：必须把真正被替换的完整 action 写回 oldact，最终保留请求的新 action。旧实现在 x64 Debug 的新用例失败（报告 `1790166200610889719`）。

现在 `Process` 用短 IRQ 自旋锁保护 action 数组，所有读取返回值快照；fork 在父锁内复制，exec 在本进程锁内重置，退出通知与用户返回检查点也读取快照。`sys_sigaction` 把用户输入/输出复制留在锁外，若复制 oldact 后发现另一更新已发布，就重新复制最新旧值并重试替换；坏 oldact 指针不会安装新 action，符合 [POSIX.1-2024 sigaction 的失败语义](https://pubs.opengroup.org/onlinepubs/9799919799/functions/sigaction.html)。三架构 Debug 定向 `users.signals` 各 34/34、`users.libc` 各 2/2、`users.exec` 各 31/31 通过；九预设完整 CTest 合计 44/44，宿主测试 393 passed、1 skipped，Ruff 与修改行格式检查通过。

受控交错验证了 oldact 与发布的原子关系，代码路径核对了信号 action 的加锁读写；真实跨 CPU 持续更新与子进程退出的长时间压力、已有 Zombie 的处理、重认领及完整 job control 仍需分别验收。改变 disposition 时待处理信号的清除后续见 3.75。

### 3.75 忽略动作与待处理信号的清理（2026-09-23，隔离工作树）

[POSIX.1-2024 的信号动作规则](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html)要求：把已待处理信号的动作改为 `SIG_IGN`，或改为默认忽略的 `SIG_DFL`，应清除待处理信号，即使它已被屏蔽。此前内核只在投递检查点跳过忽略动作；若先屏蔽并产生 SIGUSR1，再设 `SIG_IGN`、重设 handler、解除屏蔽，旧待处理位会导致 handler 错误运行。新增 `users.signals/sigaction_discard` 在旧实现的 x64 Debug 失败（报告 `1790167684263685490`）。

现在 `sigaction` 发布忽略动作时会清除进程所有线程对应的待处理位；`exec` 重置动作时也清除重置后默认忽略的信号。发信号在同一进程 action 锁下判断忽略动作并更新待处理位，避免清理和并发发送之间重留旧信号；被忽略的 `SIGCONT` 仍执行恢复停止进程的作业控制效果。三架构 Debug 的 `users.signals` 各 35/35、`users.exec` 各 31/31、`users.libc` 各 2/2 通过；九预设完整 CTest 合计 44/44，宿主 pytest 393 passed、1 skipped，Ruff 与修改行格式检查通过。

该用例覆盖已屏蔽信号在改设忽略后的清理、忽略期间新产生信号的丢弃，以及重设 handler 后正常接收新信号。真实跨 CPU 长时间发送/更新压力、SIGCHLD 已有 Zombie 的处理、重认领和完整 job control 仍未关闭。

### 3.76 旧 IPC 与生产 capability IPC 分界（2026-09-24）

`2008aa3` 已让生产服务使用进程局部 capability、同步控制 IPC 和共享内存对象，但启动时仍创建旧的 PID/全局服务 ID `IpcManager` 与 `SharedMemoryManager`，并将旧管理器的消息数作为系统 IPC 统计。该计数不包含新服务流量，旧对象也不参与生产服务调用。

`c970c13` 让 native IPC 按需创建对象，生产内核不再初始化或链接旧 IPC 模块，也不再展示旧计数；已无空操作的旧 IPC 启动阶段。旧模块暂留在验证镜像，`ipc_service_lifecycle` 自己持有共享内存 backing 并在退出时恢复测试专用全局指针。九个 workflow 均通过，合计 **53/53 CTest**；宿主 `scripts/tests` 为 **393 passed、1 skipped**。六个保留符号的 Debug/RelWithDebInfo 生产 `moss.elf` 均无旧 `g_shared_memory_manager`/`IpcManager` 符号；Release 镜像已剥离符号，不能据此检查。x64 Debug 验证镜像仍有旧模块符号。

这只关闭生产启动中的双重 IPC 管理器，不等于 ADR-0009～0014 全部完成。传递式 IPC 优先级继承、能力撤销与资源预算、完整服务失败交错，以及内核 POSIX/VFS/驱动的迁移仍需分别验收。

### 3.77 启动机制与旧设备框架分界（2026-09-24，隔离工作树）

此前 DeviceInit 为已启动的 irqchip、timer 和可用 UART 分配 `Device`/`BootDriver`，注册进内核 `DeviceManager` 后通过 probe 检查。实际中断路由、计时器和串口访问始终由 boot/HAL/console 机制负责；登记的设备资源表没有生产消费者，却将旧的匹配和回调模型保留在特权域，并在启动统计中展示为“Registered devices”。

当前 DeviceInit 沿用 boot-owned 中断控制器，验证 `TimerSubsystem` 已初始化，在固件选定 UART 时直接调用生产 `moss.drivers.console::initialize()`；该函数的 IRQ 登记失败仍使启动失败。生产构建仅链接 console 和硬件机制，旧 `moss.drivers` 匹配/回调框架只链接验证镜像，保留已有注册顺序、所有权和失败回滚测试；`console_ring` 改为验证真实启动后的控制台状态及重复初始化。原第 3.41 节的静态绑定和设备数描述是当时的源码事实，不再代表当前生产启动路径。

九个 workflow 全部通过，合计 **53/53 CTest**；宿主 `scripts/tests` 为 **393 passed、1 skipped**。`MOSS_BUILD_TESTS=OFF` 的独立 x64 Debug 构建成功且没有验证 ELF。六个保留符号的 Debug/RelWithDebInfo 生产镜像均无旧 `DeviceManager`/`BootDriver` 符号，x64 Debug 验证镜像仍包含 `DeviceManager`；Release 镜像已剥离符号，不以其符号表作判断。

这仅移除无生产用途的内核驱动注册包装。中断控制器、计时器及早期控制台仍是 ADR-0015 允许的最小启动机制例外；设备资源 capability、用户态枚举/驱动服务、DMA/IOMMU 限制和服务死亡后的资源回收尚未实现。

### 3.78 同步 IPC 的传递式优先级继承（2026-09-24）

`4a4ddea` 与 `ee6f071` 已将 `PendingCall` 持有的优先级捐赠记录接入同步控制 IPC：调用开始记录等待依赖，服务线程收到请求前即绑定捐赠；请求被另一接收者认领时转移，回复、取消、超时、通道关闭或线程销毁时解除。调度器分别计算 RT 优先级和 CFS nice 的有效值，保持基础配置不变，并在有效值变化时重新放置已排队线程。嵌套调用和多个调用者沿依赖链传播；环路按环内基础优先级和外部捐赠重算，避免最后一个外部调用者离开后保留旧提升。

本次让基础 nice 和继承优先级的队列转换在调度转换锁内读取 CPU 归属，避免迁移与重新入队使用不一致的 CPU。进程清理先从运行队列摘除线程；初始监督进程退出时使用同步紧急日志，确保复位前输出诊断。`scheduler/ipc_priority_inheritance` 覆盖就绪线程迁移、嵌套、多捐赠、环路、基础 nice 变更及线程销毁；`users.ipc/nested_roundtrip` 用三个实际进程验证两级同步调用和回复。当前生产 syscall 表没有暴露 RT 基础策略修改入口。

本次九预设 workflow **9/9**、CTest **53/53** 通过；九份已定稿功能报告中的上述两个用例及合入的 `users.ipc/badged_sender` 均通过，ARM64 Release 的监督进程早期失败复位检查也通过。宿主 `scripts/tests` 为 **393 passed、1 skipped**。

这些检查还没有确定性覆盖认领后的取消/超时/reply 竞争、服务线程死亡时回复句柄的交接和端到端倒置时延；CPU 预算、deadline 传播、最大调用深度和死锁策略仍按 ADR-0012 单独决策。现有实现仅是该 ADR 的机制基础，不能据此关闭完整可靠性验收。

### 3.79 已认领 IPC 的取消与服务死亡交错（2026-09-24）

`users.ipc/signal_cancel` 增加已认领请求的交错：服务先收到请求，再向调用方发信号；调用方确认 `EINTR` 和 handler 执行后才放行服务使用一次性 reply，后者必须返回 `EPIPE`。`users.ipc/peer_death` 保持接收端存活，让正在等待的调用只能因持有 reply 的服务退出而得到 `EPIPE`；随后替代服务在同一通道接收并回复下一次调用，验证失败调用的清理没有损坏通道。

信号门控逻辑实现后，九预设 workflow **9/9**、CTest **53/53** 通过；随后为新增单行条件补齐花括号，x64 Debug **6/6 CTest** 再通过。九份功能报告中的上述两个用例均通过；宿主 `scripts/tests` 为 **378 passed、1 skipped**。

这些回归关闭了上述两个具体交错的验证缺口。已认领请求的 deadline 与并发 reply 竞争、回复句柄转移、端到端优先级倒置时延，以及 ADR-0012 的 CPU 预算、deadline 传播和死锁策略仍需后续验收。

### 3.80 已认领 IPC 的 deadline 与迟到 reply（2026-09-24）

`users.ipc/deadline` 原来只让无人接收的请求到期，不能证明请求已被服务认领后仍可到期并使迟到 reply 失效。新增交错由子进程发起带绝对 deadline 的调用，父进程先接收并持有一次性 reply；子进程返回 `ETIMEDOUT` 后经管道通知父进程，父进程才调用 reply，并要求它同样返回 `ETIMEDOUT`。管道顺序确保迟到回复发生在调用方已观察到超时之后，不靠固定睡眠决定竞争结果。

九预设 workflow **9/9**、CTest **53/53** 通过；九份已定稿功能报告中的 `users.ipc/deadline` 均通过。

这只覆盖已认领请求的超时与迟到回复。reply 与取消同时发生时的唯一胜者、回复句柄交接、端到端优先级倒置时延，以及 CPU 预算、deadline 传播和死锁策略仍未验收。

### 3.81 同步 reply 与信号取消的胜者一致性（2026-09-24）

`users.ipc/signal_cancel` 增加两个已认领请求的交错：服务先完成 reply 再发信号时，调用方仍必须得到回复；服务先发信号并立即 reply 时，允许任一方赢，但调用方得到回复仅当服务的 reply 成功，调用方得到 `EINTR` 仅当服务的 reply 返回 `EPIPE`。两种路径都要求信号 handler 执行、服务正常退出；结果经管道传回调用方，读取和等待子进程时重试被该信号打断的系统调用。

九预设 workflow **9/9**、CTest **53/53** 通过；九份已定稿功能报告中的该用例均通过。x64 Debug 的 `users.ipc` 另重复运行五次，均通过。

这验证一次性回复与取消结果的一致性，没有为跨线程或跨进程转交 reply 句柄建立新权限，也没有量化优先级倒置时延。

### 3.82 工厂 capability 授权的原生执行域构造（2026-09-24，隔离工作树）

`SYS_DOMAIN_FACTORY` 只允许内核指定的初始启动域铸造工厂 capability；普通 fork 子进程不会继承这一铸造资格。装载者必须持有 `DOMAIN_SPAWN` 权限才可调用 `SYS_DOMAIN_SPAWN`，工厂句柄可经显式 capability 传递交给后续 Loader Service。`SYS_DOMAIN_LAYOUT` 给出当前架构/MMU 的用户地址、栈和保留区布局，避免 RV64 的 Sv39/Sv48 运行时差异被用户态硬编码。

`SYS_DOMAIN_SPAWN` 从调用方同一个已持有的地址空间版本读取描述符、页面字节和选定句柄；内核拒绝越界、重叠、保留区及 W+X 映射，建立私有页和初始栈，只在全部准备成功后发布可运行域。失败时未发布的地址空间与已建进程回滚；成功返回域 capability，内部 PID 仅用于诊断且不建立 POSIX 父子关系。ARM64 的普通用户只读/可写页补上执行禁止，用户 RX 页补上特权执行禁止；首次用户调度同步本 CPU 指令缓存。

`users.ipc/domain_spawn` 验证无工厂权限、收窄权限、fork 子进程私自铸造、W+X、非代码入口和不可读源缓冲区均被拒绝，并让新域从提交的代码页运行、读取初始栈后以指定状态退出；`waitpid` 不把诊断 PID 当作子进程。九预设 workflow **9/9**、CTest **53/53** 通过，九份已定稿功能报告中的新增用例均通过。

这只闭合原生域构造机制。单次镜像最多 4096 个 4 KiB 页面，初始栈受当前 32 KiB 预算限制；普通 ELF 仍由内核 `execve` 解析和加载，用户态 Loader Service、授权文件/Memory Object 输入、POSIX `exec` 原子身份替换及可执行内容批准与启动信任链仍待实现（ADR-0024～0026）。本节原先允许调用者直接提供 RX 页字节；3.83 将其收紧为必须引用已批准的不可变代码版本。

### 3.83 不可变代码版本与独立执行授权（2026-09-24，隔离工作树）

`SYS_CODE_SNAPSHOT` 将调用者的一页字节复制为内核持有的不可变代码版本；`SYS_CODE_READ` 只允许持有读权限的服务检查这一确切版本。只有初始启动域可铸造独立的代码批准 authority，持有 `CODE_APPROVE` 的策略服务才能通过 `SYS_CODE_APPROVE` 为某一版本派生 `CODE_EXEC` 句柄。代码版本和批准句柄均可按 capability 权限显式传递，不能仅凭域工厂或普通 Memory Object 的可写权得到执行权。

`SYS_DOMAIN_SPAWN` 现在拒绝直接从可写调用者缓冲区建立 RX 页：可执行页面必须引用持有 `CODE_EXEC` 的代码版本，内核把获批的完整页复制到新域的私有 RX 帧。原始缓冲区后续修改或释放不会改变获批版本及新域代码，也不会形成跨域可写/可执行物理别名。现有 IPC 验证覆盖未批准版本、无批准权限、收窄 authority、源缓冲区改写后读取快照和新域执行，以及工厂 capability 经 IPC 显式委托。初始启动域的普通 fork 子进程不能自行铸造工厂或代码批准 authority。

九预设 workflow **9/9**、CTest **53/53** 通过；九份最新已定稿 `users.ipc` 报告的 `domain_spawn` 用例均通过。主机 `scripts/tests` 为 **378 通过、1 跳过**。针对修改行的 `clang-analyzer` 与 `clang-format`、Ruff 均通过；全量 `lint.py` 仍被既有展开排除列表触发的 `E2BIG` 阻断，全仓 `format --check` 仍报告本次修改范围以外的旧格式差异。

这是 ADR-0026 的内核机制切片，不是产品代码审核策略：用户态 Code Authority Service、授权文件到代码版本的身份协议、服务重启与批准撤销、Pager/设备共享别名、JIT 生命周期及 ADR-0027 启动信任链仍待实现。本节先采用一页一个代码版本句柄；3.84 将其扩展为多页范围。

### 3.84 有界多页代码版本（2026-09-24）

`SYS_CODE_SNAPSHOT_RANGE` 一次复制连续的调用者页面，生成一个内核持有的不可变代码版本；`SYS_CODE_READ_RANGE` 让持有读权限的策略服务按页审查相同的版本。原有 `SYS_CODE_SNAPSHOT` 和 `SYS_CODE_READ` 仍分别对应单页快照和第 0 页读取。整个范围经一次 `SYS_CODE_APPROVE` 授权，可执行页用 `moss_domain_page.code_page_index` 指定该版本中的页面；内核拒绝越界索引，普通数据页不得指定版本或索引。描述符增加索引字段，使用旧结构布局的二进制需重新编译。

每个版本最多 4096 页（16 MiB），与单次执行域构造上限一致。复制失败时未发布句柄，已复制页面随版本对象销毁，当前页面直接释放。`users.ipc/domain_spawn` 使用 65 页的一个版本（超过 64 个 capability 槽位），在快照后清空源缓冲区，读取完整范围，再以最后一页启动新域；同时验证旧单页接口、部分源不可读、超限请求和越界索引。

九预设 workflow **9/9**、CTest **53/53** 通过；九份最新已定稿 `users.ipc` 报告中的 `domain_spawn` 用例均通过。

这是用户态 Loader Service 装载较大文本段的内核前提。Loader Service、真实 ELF/授权文件输入、按域资源配额、Code Authority Service、批准撤销和启动信任链仍待实现；有界单次请求不能代替资源配额。

### 3.85 代码审批可核对完整版本长度（2026-09-24）

一次 `SYS_CODE_APPROVE` 授权整个不可变范围，因此审批服务不能仅凭请求者报告的页数决定检查多少页。新增 `SYS_CODE_PAGE_COUNT` 返回代码版本对象在内核记录的完整页数，要求 `MAP_READ`；仅有 `CODE_EXEC` 的执行句柄不能借此读取审查元数据。`users.ipc/domain_spawn` 验证单页版本返回 1、65 页版本返回 65，并验证执行句柄查询遭拒。九预设 workflow **9/9**、CTest **53/53** 通过，九份最新已定稿 `users.ipc` 报告中的该用例均通过。

这只提供可核对的版本边界。实际审批策略、文件身份和服务协议仍待定义；调用方报告的长度本身不构成批准依据。

### 3.86 同步 IPC 优先级倒置时延验收（2026-09-24）

`users.ipc/priority_latency` 在同一个 CPU 上运行高优先级调用者、低优先级服务和八个中优先级的持续计算进程。服务收到请求后先完成一段需要多次调度机会的计算，再用一次性 reply 回复；调用以一秒内完成为本回归夹具的界限。负载维持两秒，以确保没有捐赠时调用先到截止时间。该界限用于检测优先级倒置回归，不是对外服务时延承诺。

x64 Debug 的反向对照临时禁用 `CfsScheduler::bind_ipc_server` 捐赠时，调用在一秒截止前未完成；恢复原有调度代码后，同一夹具约 17 毫秒完成。临时改动未保留在提交中。最终用例在 x64、ARM64、RISC-V Debug 的 QEMU `users.ipc` 定向运行均通过；随后九预设 workflow **9/9**、CTest **53/53** 通过，九份最新已定稿 `users.ipc` 报告中的 `priority_latency` 均通过。

这证明当前同步调用路径在该绑核竞争场景下把调用者优先级传给服务；不证明所有调度负载下的尾延迟或实时截止保证。回复句柄交接、CPU 预算、deadline 传播及死锁策略仍待实现和验收。

### 3.87 原生域代码批准实例与撤销（2026-09-24）

此前 `SYS_CODE_APPROVE` 只给同一个不可变 `CodeVersion` 增加 `CODE_EXEC` 句柄；复制或转交该句柄后，内核没有独立批准实例可供撤销，同内容重新批准也无法区分新旧授权。现在每次批准生成独立的 `CodeApproval` 对象，持有原始不可变版本和颁发它的 `CodeAuthority` 作用域。`SYS_CODE_REVOKE=164` 需要该作用域的 `CODE_REVOKE` 权限及目标实例的 `CODE_IDENTIFY` 权限；两者均可从启动域铸造的完整 authority/approval 句柄分别削减和委托，只有识别权限不能执行，只有撤销权限不能批准或执行。新权限占位为 bit 13/14；原有代码读取、页数查询及未批准版本执行的拒绝结果仍为 `EACCES`。

撤销设置实例状态，不关闭复制或转交出去的句柄；这些句柄仍指向旧实例，不能再为 `SYS_DOMAIN_SPAWN` 授权。用同一不可变版本重新批准会生成新的实例，旧句柄不会复活。新域构造先把代码复制到私有页，在全部可能失败的准备结束后，持有所有使用过的批准实例引用并在与撤销共用的锁下完成最后准入检查；检查通过是这一批新域映射的准入提交点。之后撤销不回收已建立的可执行映射，也不终止域。新用例验证独立作用域、批准/撤销/识别权限削减、复制及 IPC 转交的旧句柄、同内容重新批准、撤销前已创建域的继续执行，以及新实例再次撤销。x64 Debug 临时让撤销不改变状态时该用例按预期失败；生产实现已恢复。三架构 Debug 的 `users.ipc/code_revocation` 定向运行及九预设最终 `users.ipc` 报告均通过。完整构建矩阵并发运行时，x64 Release 与 RelWithDebInfo 的 `vfs` workload 曾超时；矩阵结束后串行重跑这两个 CTest 预设均通过，最终九预设合计 **53/53 CTest**。

这一阶段只管原生 `SYS_DOMAIN_SPAWN` 的执行准入。普通内核 `exec`、fork 后可执行映射、权限升级及未来 pager 路径仍未迁到批准机制；Code Authority Service、supervisor 独立保留撤销作用域、服务失败恢复、确定性并发提交/撤销交错和终止权限隔离的完整验收也未完成。因此 ADR-0028～0032 仍保持打开。

### 3.88 代码批准服务进程退出后的权能存续（2026-09-24）

验证用例让独立 fork 子进程模拟一次代码审批服务 incarnation：父进程仅委托批准权而不委托撤销权，通过 IPC 传入不可变版本的读取权，子进程批准并返回绑定该实例的执行/识别句柄，随后退出。父进程先关闭完整 authority，只保留独立削减的批准委托权和撤销权；在发行者退出后，旧批准仍可建立并执行原生域，说明内核的已提交实例不依赖服务继续运行。父进程仍能撤销该实例，并阻止旧句柄再准入。未得到新委托的替代子进程不能铸造 authority 或批准代码；显式重新委托后可发行新实例，旧实例仍保持撤销状态；仅有撤销权也不能批准。九预设串行构建和 CTest **53/53** 通过，九份最终 `users.ipc/code_service_survival` 报告均通过。

这是 ADR-0031/0032 的权能生命周期和显式交接机制验收，不是实际 Code Authority Service 或产品签名策略。服务请求在提交边界的失败竞态、真实 supervisor 重启协议、正常 `exec`/pager 的执行准入及启动信任链仍未实现或验收；ADR-0026～0033 的总项继续打开。

### 3.89 独立代码审批服务与 supervisor 交接（2026-09-24）

该切片的生产 initramfs 包含独立的 `code-authority-service.elf`。初始 supervisor 铸造单个 `CodeAuthority` 作用域，分出可用于显式重启委托的 `CODE_APPROVE|DUPLICATE` 句柄和独立 `CODE_REVOKE` 句柄后关闭完整句柄。服务由 `SYS_FORK_DOMAIN_SELECT` 启动，只得到 `CODE_APPROVE` 和私有 IPC 接收端；在本节时点，supervisor 仅保留不可复制、不可转交的 `SEND` 请求端。策略是“supervisor 明确提交的不可变版本可批准”：服务检查传入的 `MAP_READ` 版本句柄和内核报告的页数，批准后返回独立实例。本节时点没有把请求端委托给 shell、普通进程或 Loader Service，也没有产品签名策略；3.90 对受信任 Loader 增加了限定委托。

启动时 supervisor 对自身文本页做一次快照并通过真实 IPC 请求批准，保留返回的实例作为探针。服务进程退出后，supervisor 用独立的撤销句柄撤销该存续实例，关闭旧端点，再显式把批准权交给新服务，重建端点并再次请求批准。管理 shell 随后刷新它所持有的服务域终止句柄；文件、命名空间和进程服务保持原 incarnation。生产启动回归用 `moss-domain.elf terminate code` 触发这一过程，核对新服务 PID、shell 恢复及已有文件内容继续可读。合并前主线的三架构九预设串行 workflow **53/53 CTest** 全部通过，九份生产启动结果均完成 92 步并确认代码服务恢复。与 Process/Pipe/Console 服务合并后，本分支 x64 Debug 全套 6/6、六配置应用和生产启动 12/12、用户态构建 8/8，以及关闭测试的 x64 生产镜像 146 步通过；其余合并态九预设整套检查尚未重跑。

这只建立受限的用户态审批入口和真实 supervisor 失败交接。supervisor 为重启保留的批准委托本身仍可直接调用批准 syscall，因此尚无防止 supervisor 越过服务的更强隔离。服务镜像仍由现有内核 ELF 路径装载，尚无已认证启动链；普通 `exec`、fork、pager、权限升级、产品代码身份/签名策略、并发撤销交错和真机交接仍待实现，ADR-0026～0033 总项保持打开。

### 3.90 用户态 Loader Service 的首条原生程序路径（2026-09-24）

生产 initramfs 增加独立的 `loader-service.elf` 与不依赖 libc 的 `loader_probe.elf`。supervisor 用现有内核文件路径读取探针镜像，仅在启动时复制到易失 File Service 的不具名对象，另写入短小畸形映像；Loader 本身不通过内核 VFS 读映像。`OPEN_UNLISTED` 创建的对象仍按 badge 存活，却不进入名称索引；即使持有文件服务根发送端，也不能靠猜名字重新打开。supervisor 保留两份对象 capability，显式选择代码审批服务 `SEND` 和执行域工厂 `DOMAIN_SPAWN` 权限给 Loader，并单独保留私有 `RUN` 请求端。shell 和普通进程均未得到这些文件对象、装载请求端或代码审批请求端。

supervisor 的 `RUN` 请求显式传递单个文件 capability；Loader 经 File Service IPC 读取镜像，按当时文件服务 64 KiB 容量限制验证固定地址 ELF64：ISA、程序头与文件边界、对齐、用户地址范围、栈/堆/信号页保留区、段页面重叠、W^X 和可执行入口。它为代码页创建不可变版本，经独立 Code Authority Service 请求批准，再用通用 `SYS_DOMAIN_SPAWN` 建立原生域；仅返回观察和终止权限。启动探针要求畸形映像被拒绝、有效镜像以退出码 37 结束。Loader 死亡时 supervisor 重建服务及 shell；代码审批服务换代时还更新 Loader 持有的审批端点。生产启动回归显式终止 Loader，检查新 PID、shell 与既有文件内容；shell 可以创建同名公开文件，但无法读写不具名对象，也不能改变 Loader 探针结果。

这是一条当时受限的原生装载路径：仅支持静态 `ET_EXEC`，至多 64 个程序头和 16 页镜像；此后的容量扩大及静态 TLS 模板见 3.96。请求端的私有持有者及其显式传入的文件对象是现阶段授权策略，Code Authority Service 尚无签名或内容身份策略。File Service 是易失存储，内核仍解析和装载初始 supervisor、服务、shell 与 POSIX `execve` 的 ELF；POSIX 原子替换、Pager Service、启动认证及 ADR-0025/0026 的完整迁移仍待完成。

三架构九预设串行 workflow **53/53 CTest** 全部通过，九份生产启动结果均完成 **109 步**，包括根发送端名称查找拒绝、公开同名文件与不具名探针隔离、Loader 自身死亡后新 PID、代码服务换代后的 Loader 重建，以及文件/命名空间服务恢复。ARM64 的 freestanding 探针最初因链接器默认 64 KiB 段对齐达到 66,112 字节，超过文件服务容量；显式使用三架构统一的 4 KiB 基础页对齐后，探针为 4,672 字节且实际启动通过。上述结果为 QEMU/宿主验证，不是硬件或产品代码认证。

### 3.91 Reply capability 跨进程交接（2026-09-24）

此前接收端只得到 `SEND` Reply 句柄，而消息转交要求 `TRANSFER|DUPLICATE`，所以服务无法把回复权交给另一线程或进程。现在收到的 Reply 带 `SEND|TRANSFER`、不带 `DUPLICATE`；它可随同步 IPC 的请求或响应移动到另一进程，并可进一步削减为仅 `SEND`。能力表在同一把锁下把源句柄转换为消息 escrow：源句柄立即失效，escrow 在目标句柄安装前维持对象生命；普通 capability 仍按既有复制语义转交。丢弃未交付消息或关闭最后一个 Reply 句柄时，仍在等待的原调用方得到 `EPIPE`。Reply 不能自附于其响应，以免调用持有自己的 Reply 形成引用环；回复 syscall 在提交前原子消费表中句柄，使并发转交与回复只有一个持有者胜出。

请求交接在选择接收线程、响应交接在提交回复时，将原调用者的优先级捐赠重绑给新持有者，均发生在唤醒低优先级线程之前。最后一个通道接收句柄关闭会拒绝新请求并取消尚未交付的请求；已交付调用仍由 Reply 持有者、调用方取消或原 deadline 决定终态。`users.ipc/reply_handoff` 验证请求路径跨进程移动、旧句柄失权、不可复制/继承及一次性回复；`reply_handoff_drop` 验证受托者丢弃句柄时原调用方得到 `EPIPE`。`reply_handoff_latency` 验证原服务经响应交给低优先级工作者并退出后，工作者在同核八个中优先级负载下仍于一秒调用截止前回复；负载持续两秒。x64 Debug 临时关闭响应提交时的捐赠重绑后，该新增时延用例按预期超时，原 `priority_latency` 仍通过；临时代码未保留。

最终三架构九预设串行 workflow **9/9**、CTest **53/53** 通过，九份最终 `users.ipc` 报告中的三个新增用例均通过；九份生产启动各完成 **109 步**。宿主 `scripts/tests` **378 passed、1 skipped**，Ruff、改动范围格式和 `git diff --check` 通过。这是 ADR-0011/0012/0023 的回复权移动与优先级机制验收；CPU 预算、deadline 向下游传播、最大调用链深度、死锁策略及硬件时延保证仍未完成。此前各节标出的“交接待做”属于当时状态，以本节及当前清单为准。

### 3.92 Reply 转交失败时的权能回滚（2026-09-24）

3.91 的成功交接已保证 Reply 只能移动一次，但请求携带 Reply 时，原句柄在目标通道确认入队之前就被撤销。若端点已关闭、队列满、调用期限已过、在途调用分配失败或线程无法开始等待，临时 escrow 随失败路径销毁，原调用方收到 `EPIPE`，服务却未成功转交回复权。回复携带另一个 Reply 时也有同类问题：当前回复可能输给取消或期限到期，附件却已被移动。

能力表现在把待移动的 Reply 源句柄暂时隐藏，并以 escrow 保持对象存活；请求成功入队或回复确实提交后才撤销原句柄。这两个提交点之前的失败恢复相同句柄和权限，普通可复制 capability 继续按既有语义处理。`capability_regression` 覆盖隐藏、失败回滚、原句柄复用和成功提交；`users.ipc/reply_handoff` 先以同一个 Reply 调用已关闭的端点，要求得到 `EPIPE`，再用恢复的原句柄完成真实跨进程交接。已入队消息之后被丢弃仍终止原调用，这不是失败回滚的范围。

三架构九预设串行 workflow **9/9**、CTest **53/53** 通过。九份已定稿的 `users.ipc` 功能报告中，`reply_handoff`、`reply_handoff_drop` 和 `reply_handoff_latency` 均通过；保留的生产启动结果均完成 **109 步**。宿主 `scripts/tests` **378 passed、1 skipped**，改动行 clang-format 检查和 `git diff --check` 通过。矩阵原始日志及结果 JSON 保存在本工作区的 `build/ipc-transfer-*` 与 `build/ipc-transfer-evidence/`；为避免磁盘写满，逐预设保存结果后清理了可重建的生成产物。这项回归只证明失败的权能提交可回滚，不代表 CPU 预算、deadline 传播、调用链深度或死锁策略已完成。

### 3.93 Loader 原生域与 Process Compatibility Service 交接（2026-09-24）

此前 Loader 的成功响应只给 supervisor 域观察与终止权限，缺少 `INSPECT` 以及 IPC 转交普通 capability 所需的 `TRANSFER|DUPLICATE`，因此 Process Service 无法登记 Loader 新建的域。现在 Loader 只向私有 supervisor 返回完整的这组权限；supervisor 发起 `MOSS_PROCESS_REGISTER` 时把附件削减为 `OBSERVE|INSPECT`，Process Service 无法借登记句柄终止域。登记返回带 badge 的会话及非零身份号；supervisor 通过该会话核对父身份为 0，等原生域结束后读取退出码 37，并释放记录。这样验证的是真实 Loader→域工厂→Process Service 路径，不是由 Process Service 自行创建测试域。

每个 Process Service incarnation 启动后都重复这次交接；生产启动探针要求首次启动和三次服务恢复各出现一次成功标记。此处登记的是一次性探针根记录，尚未把普通 POSIX 子进程、shell `execve` 或长期存活域的兼容身份迁移到服务；服务重启后的旧身份恢复与动态装载也仍未实现。ADR-0024/0025 总项继续打开。

三架构九预设串行 workflow **9/9**、CTest **53/53** 通过；保存的 **11 份**生产启动报告各完成 **113 步**，其中 ARM64 Debug 的三份包括受控串口输入探针。宿主 `scripts/tests` **379 passed、1 skipped**，包含缺少交接成功标记必须失败的负向用例。Ruff、改动文件格式与 `git diff --check` 通过。仓库 `lint.py` 在构建后因扩展排除文件正则导致命令行过长，未进入 clang-tidy；使用同一编译数据库直接检查本次两个 C 文件时，关闭已有源码普遍违反的 `readability-braces-around-statements` 规则后无诊断。全仓格式检查仍报告未改文件的既有差异。原始 workflow 日志、CTest 日志和结果 JSON 保存在本工作区的 `build/bridge-*` 与 `build/bridge-evidence/`；每个预设结束后仅清理可重建的构建目录，以免磁盘写满。

### 3.94 clang-tidy 排除过滤器的参数长度（2026-09-24）

提交前质量门禁在 ARM64 Debug 构建成功后、clang-tidy 启动前报 `Argument list too long`。`lint.toml` 的两条 vendored 排除规则匹配 3363 个已跟踪文件；`lint.py` 将逐文件转义后的正则拼成约 181 KiB 的单个 `--exclude-header-filter` 参数，超过 Linux 单个参数的长度限制。此前的错误是工具无法启动，不是源码诊断。

现在仍按原有 Git 排除语义展开文件集合并构造相同正则，但只把该选项写入构建目录中的 clang-tidy response file，子进程命令行仅包含该文件路径。文件在启动并发检查前写好，避免任务间重写。新增宿主用例构造超过 128 KiB 的过滤器并核对参数文件内容；`scripts/tests/test_lint.py` **47/47** 通过。真实 `lint.py --check --preset arm64-debug src/intrinsics/src/intrinsics-bitops.cppm` 完成构建并成功检查该翻译单元；Ruff、改动文件格式及 `git diff --check` 通过。此修复只恢复 lint 工具运行，不替现有源码的大括号诊断或未改文件的全仓格式差异背书；MOSS-032 总项继续开放。

### 3.95 Loader 原生域启动参数（2026-09-24）

此前 Loader 用 16 字节全零初始栈启动静态探针，没有为真实程序构造 `argc/argv/envp`；即使域工厂已有三个入口寄存器，服务也未填写。私有 `RUN` 请求现在随文件 capability 携带一个字节宽度的参数与环境字符串数量，以及按顺序拼接的 NUL 结尾字符串。Loader 在读取镜像和请求代码批准之前检查计数、终止符及恰好消费的消息长度；再用运行时 `SYS_DOMAIN_LAYOUT` 给出的栈边界，构造与现有 Moss `execve` 相同的 `argc, argv..., NULL, envp..., NULL, AT_NULL, 0` 启动向量。x64 预留原生 C 入口所需的返回槽，并把 `argc/argv/envp` 地址放进 `SYS_DOMAIN_SPAWN` 的三个入口参数。

生产探针不再无条件退出 37：它逐项检查两个实参、一个环境变量、栈向量里的 `argc` 和 `AT_NULL`，失败时退出 1；supervisor 还先发送声明一个实参却没有字符串的请求，要求 Loader 返回 `BAD_REQUEST` 且无域句柄。畸形请求在读文件前被拒绝；有效探针在 Loader 每次启动及 Process Service 交接时走真实文件、代码批准与域构造路径。此阶段的参数仍受单条 256 字节 IPC 消息限制，文件容量与静态 ET_EXEC 限制未变；后续容量及静态 TLS 模板见 3.96。大参数传递、动态链接、普通 POSIX `execve` 和兼容身份原子替换继续开放。

三架构九预设串行 workflow **9/9**、CTest **53/53** 通过；保留的 **11 份**生产启动报告各完成 **113 步**。X64 Debug/Release/RelWithDebInfo 分别为 6/7/6，ARM64 为 7/6/5，RV64 为 5/6/5。每个预设的 workflow 日志、CTest 原始日志和生产启动 JSON 保存在本工作区 `build/loader-startup-*` 与 `build/loader-startup-evidence/`；逐预设保存结果后清理可重建的生成目录，避免磁盘耗尽。

最终源码的 X64 Debug 另复跑 **6/6 CTest**、生产启动 **113 步**，替换了该预设的保存报告。宿主 `scripts/tests` **380 passed、1 skipped**，Ruff、改动 C 文件与协议头的 clang-format、`git diff --check` 均通过。定向 `lint.py` 对两个 C 文件仅报 `readability-braces-around-statements`；这项现有规则与用户态 C 的单句分支风格冲突，关闭该规则后本次三个翻译单元无其他 clang-tidy 诊断。全仓 `format --check` 仍报告未改文件的既有差异。上述验收不覆盖大参数协议、动态装载或内核 `execve` 替换。

### 3.96 Loader 静态 libc 镜像与 TLS 模板（2026-09-24）

此前 File Service 的内容总额仅 64 KiB，Loader 单次最多构造 16 个页面并拒绝 `PT_TLS`，因此 3.95 的启动向量只能供小型 freestanding 探针使用。现在文件服务总额扩大到 16 MiB，与原生域工厂的 4096 个 4 KiB 映像页面上限一致；对象数仍限制为 16。Loader 同步扩大有界文件和页面缓冲，继续拒绝解释器及动态段；对于静态 `PT_TLS`，核对文件、地址、标志及对齐边界，要求含初始化字节的模板在同一个 `PT_LOAD` 中有一致的文件/虚拟地址映射。TLS 不生成额外页面：静态 mlibc 运行时负责建立线程指针。

生产 initramfs 新增静态 `loader_libc_probe.elf`，其文件大小超过旧的 64 KiB 限制，并含有初始化数据和零初始化 TLS。supervisor 将它写入不可按名字重开的 File Service 对象；已知种子文件长度先一次性预留，避免服务恢复时逐页 `realloc` 反复复制增长中的镜像，并要求最终读取量与文件长度一致。每次 Loader 启动时都通过 `RUN` 传入实参和环境，等待真实原生域读取 `argv/envp`、`getenv` 和两类 TLS 变量后以 41 退出，探针失败则 Loader 不标记就绪。生产文件配额回归改为要求已占用对象存在时，对完整 16 MiB 的另一文件扩容失败且旧内容保持。此路径仍为静态 `ET_EXEC`；内核 VFS 提供启动种子，普通 POSIX `execve`、动态链接、运行时页调入及产品代码审批策略仍待迁移。

最终源码的三架构九预设串行 workflow **9/9**、CTest **53/53** 通过；X64 Debug/Release/RelWithDebInfo 分别为 6/7/6，ARM64 为 7/6/5，RV64 为 5/6/5。保存的 **11 份**生产启动报告各完成 **113 步**，包含 ARM64 Debug 两项受控串口输入。RV64 Debug 的初轮在 30 秒时停于文件服务恢复后的第 81 步；60 秒观察窗口下全程耗时 36.29 秒。种子预分配后，单项按原 30 秒窗口耗时 26.22 秒，最终完整 workflow 耗时 26.39 秒；未放宽超时或省略恢复步骤。逐预设保存的 workflow、CTest 日志及生产启动 JSON 位于本工作区 `build/loader-libc-final-evidence/`，可重建构建目录在保存结果后清理。

最终宿主 `scripts/tests` **380 passed、1 skipped**，其中相关的 `test_userspace_build.py` 与 `test_production_boot.py` 另单独完成 **19/19**。Ruff、改动 Python 文件的格式、改动 C 文件与协议头的 clang-format、`git diff --check` 通过。定向 clang-tidy 的两个原有用户态翻译单元只报仓库现有单句分支风格触发的 `readability-braces-around-statements`；关闭该规则后本次三个 C 翻译单元无其他诊断。全仓 `format --check` 仍报告既有源码及 CMake 格式差异，包括本次涉及但原本已不符合 cmake-format 的两个文件。验收为 QEMU/宿主结果，不代表动态链接、普通 POSIX `execve` 已迁移或真实硬件已验证。

### 3.97 Loader 私有镜像封存与拒绝写入（2026-09-24）

3.96 的 Loader 已把文件页复制到自身缓冲并请求代码批准，但 File Service 中原始不具名对象仍可通过留存或复制的发送端写入、缩容。现在 File Service 接受对不具名对象的幂等 `SEAL`，由单个接收循环把它排在此前写入之后、后续请求之前；对象封存后所有发送端的 `WRITE` 与 `RESIZE` 都返回 `BAD_REQUEST`，`READ` 仍可用。具名文件不接受封存，避免普通读取者拿到 `SEND` 后阻止其他客户端写入。File Service 仍是易失服务，此处没有引入持久文件或签名身份。

supervisor 每次写完三份私有镜像并核对名称不可重新打开后，先封存，再用原发送端尝试将文件头改成 `BAD` 以及缩容到零；两次必须由真实 File Service IPC 拒绝，之后才将镜像句柄交给 Loader。若任一步失败，该次服务初始化失败并重新建立文件服务，不会把可变镜像当成已验证输入。公开 `/scratch` 和公开同名文件的既有写入、读取、服务重启回归仍在生产启动脚本中执行。代码批准仍由独立 Code Authority Service 对不可变代码版本完成；此切片只固定私有启动镜像在 File Service 当前存活期内的字节，不代表普通 POSIX `execve`、pager、产品代码策略或恶意文件服务已解决。

验收：三架构 Debug、Release、RelWithDebInfo 九预设构建与测试全部通过，共 **53/53 CTest**；11 份生产启动报告均为 `passed`、各完成 **113 步**（ARM64 Debug 三次，其他预设各一次）。仅调整分支大括号后，又以最终源码重跑 x64 Debug **6/6 CTest**，其中生产启动通过。宿主 `scripts/tests` **380 passed、1 skipped**；改动 C 文件与协议头的 clang-format、Ruff 和 `git diff --check` 通过。定向 clang-tidy 仍因仓库既有的单句分支大括号规则失败，关闭该规则后两个改动翻译单元无其他诊断。生产启动路径在每次服务重建时对三份镜像实际执行封存和拒绝写入、缩容检查；这些结果属于 QEMU 和宿主验证，尚无真实硬件或持久存储验证。

### 3.98 启动文件与 Loader/Process 交接整合（2026-09-24）

当前工作树把只读启动归档的用户态 File Service 路径与 Loader 启动参数、Process Service 交接合在一起。supervisor 仍用普通 Loader 验证私有不具名镜像；每次创建 Process Service 恢复 scope 后，另起一个处于该 scope 的 Loader，将其创建的探针域经 supervisor 的带 badge 父会话登记为子进程。交给 Process Service 的域权限仅为 `OBSERVE|INSPECT|SIGNAL`，supervisor 保留终止权；探针验证父子身份、退出码和父会话等待。这样服务重启后的交接和 scope 清理使用同一所有权边界。

旧生产探针把 Loader 镜像固定算作两页，再要求 `/note` 扩至 49152 字节；合并后的 x64 Debug 镜像实际为 13032 字节、占四页，这一容量假设不再成立。删除该镜像大小相关的重复断言；仍验证超过服务总预算的扩容被拒绝且原内容保持不变。

定向 clang-tidy 在关闭用户态 C 既有的单句分支大括号规则后，对 init、Loader 和探针没有诊断；发现的五处 init 可读性问题已做等价清理。最终源码的九个 CMake 预设构建和 CTest **53/53** 通过，九份真实 QEMU 生产启动报告均为 `passed`、完成 **165 步**。宿主 `scripts/tests` 为 **381 passed、1 skipped**；Ruff、改动行 clang-format 和 `git diff --check` 通过。日志保存在本工作树 `build/results/merge-matrix-final/`，不把这些 QEMU 与宿主结果当作真机、普通 POSIX `execve` 或完整 ADR 迁移的验收。

后续把 3.96 的 16 MiB 文件预算、静态 libc TLS 探针和 3.97 的私有镜像封存合入同一启动路径。supervisor 从只读 File Service 对象查询种子长度，再一次性预留、逐页复制并封存私有镜像；Loader 运行前的真实 IPC 现在同时要求 `WRITE`、`APPEND`、`RESIZE` 无法修改它。合并后发现旧描述符探针把 BusyBox 镜像大小与易失文件预算比较，预算提高后这一条件失效；改为跨 4 KiB 页面读取启动文件。归档新增 libc 探针后目录可超过 16 个易失对象，遍历上限也改用文件服务执行的 64 个启动项加 16 个易失对象，并保留一次末尾检查。

这次整合后的九预设 workflow 再次 **53/53 CTest** 通过，九份生产启动报告均为 `passed`、各 **165 步**；原始日志与 JSON 保存在 `build/results/merge-master-libc/`。相关宿主测试 **20/20** 通过。该阶段仍未合入随后提交的 Loader 入站封存门禁；以上数字只覆盖本节这一阶段的源码。

### 3.99 Loader 入站文件封存门禁（2026-09-24）

3.97 在 supervisor 写入启动镜像后封存文件，但 Loader 的 `RUN` 入口仍只要求一个 `SEND` 句柄。如果后续增加其他调用方，单靠 supervisor 约定无法保证 Loader 实际读取的来源在多页读取期间保持不变。现在 Loader 在校验启动参数后、第一次文件读取前，对收到的对象发送幂等 `SEAL`，并检查精确的成功状态和空权能响应；失败时返回 `NO_IMAGE`，不会申请代码批准或创建执行域。保留 supervisor 在交接前的封存及写入、缩容负向检查，使交接和读取两端都能验证同一对象的状态。

每次启动 Loader Service 时，supervisor 从 File Service 打开公开具名的 `/scratch`，通过真实 `RUN` 请求交给 Loader，要求返回 `NO_IMAGE` 且无域句柄。这个负向路径证明 Loader 在读取或解释文件内容前执行封存门禁；File Service 对具名文件拒绝 `SEAL`，避免普通读取者借此阻止写入。现有三份不具名镜像仍继续通过装载或坏镜像拒绝检查。此切片使受限 Loader 的入站文件身份不再依赖单一调用方；普通 POSIX `execve`、动态链接、持久文件身份和恶意文件服务仍未迁移或验收。

验收：三架构 Debug、Release、RelWithDebInfo 九预设 **53/53 CTest**，11 份生产启动报告均为 `passed`、各完成 **113 步**（ARM64 Debug 三次，其余各一次）；只补分支大括号后，最终源码又通过 x64 Debug **6/6 CTest** 和 **113 步**生产启动。宿主 `scripts/tests` **380 passed、1 skipped**；改动 C 文件与协议头的 clang-format、Ruff 和 `git diff --check` 通过。定向 clang-tidy 仍因仓库既有单句分支的大括号规则失败，关闭该规则后两个改动翻译单元无其他诊断。验证范围为 QEMU 与宿主，没有覆盖真实硬件、持久文件服务或恶意服务实现。

本工作树随后将入站门禁与 3.98 的启动归档、静态 libc、`APPEND` 封存拒绝及受管子进程交接合并。常规 Loader 由 supervisor 传入当前 File Service 根句柄，每次启动都以具名 `/scratch` 发出真实 `RUN`，确认 Loader 自行封存失败时返回 `NO_IMAGE`；已经由 supervisor 封存的三份私有镜像仍可通过幂等 `SEAL` 装载或被识别为坏镜像。合并后的九预设 workflow **53/53 CTest**，九份真实 QEMU 生产启动报告均为 `passed`、各 **165 步**；宿主 `scripts/tests` **381 passed、1 skipped**，Ruff、改动行 clang-format、定向 clang-tidy（关闭既有单句大括号规则）及差异检查通过。原始日志和生产 JSON 见 `build/results/merge-master-loader-gate/`。这些结果不证明普通 POSIX `execve`、持久文件或恶意服务的镜像身份已解决。

### 3.100 同步 IPC 嵌套调用的 deadline 继承（2026-09-24）

此前每次 `SYS_IPC_CALL` 只使用本次调用显式传入的绝对 deadline；服务线程接到有截止时间的请求后，若对下游服务发起无截止时间或更晚截止时间的嵌套调用，外层调用过期后仍可能被下游阻住。现在同步等待依赖保存其绝对 deadline，并在服务线程建立下一次调用时，于 IPC 依赖锁下取显式 deadline 与当前活跃调用者 deadline 的最早非零值。该值写入新请求、一次性 Reply 交接所携带的依赖和定时器；若建立调用时已过期，则在入队前撤销等待依赖并返回 `ETIMEDOUT`。

截止时间在嵌套调用开始时取快照。之后才交给该线程的新请求不追溯缩短已在途的下游调用；一个线程同时持有多个调用者 Reply 时，取当前最早截止时间作保守界限。调度器回归以合成绝对时间检查显式较早值、多调用者最早值、两级传递与依赖结束清理；真实三进程 IPC 中，外层两秒截止、内层传零、后端三秒后回复，验证外层和内层均超时且迟到 Reply 被拒绝。CPU 预算、在途调用的动态 deadline 收紧、最大调用链深度及调用环策略仍属于未完成的 ADR-0012/0023 项。

验收：三架构 Debug、Release、RelWithDebInfo 九预设 **53/53 CTest**，11 份生产启动报告均为 `passed`、各完成 **113 步**；新增 `users.ipc/deadline_propagation` 在九预设全部通过。补齐新增分支的大括号后，最终源码又通过 x64 Debug **6/6 CTest**、**113 步**生产启动，新增用例通过。宿主 `scripts/tests` **380 passed、1 skipped**；改动 C/C++ 文件的 clang-format、Ruff 与 `git diff --check` 通过。全文件 clang-tidy 仍被仓库既存诊断阻断，按本次新增行过滤后零诊断。运行验收限于 QEMU 与宿主；在途调用的动态 deadline 收紧、真实硬件时钟与恶意服务实现尚未覆盖。

本工作树将上述 deadline 继承与原生文件、Loader、Process Service 路径合并后，重新运行三架构 Debug、Release、RelWithDebInfo 九预设，**53/53 CTest** 全部通过；九份最新生产启动报告均为 `passed`、各完成 **165 步**，新增 `users.ipc/deadline_propagation` 在九预设全部通过。宿主 `scripts/tests` **381 passed、1 skipped**，Ruff 与差异检查通过。逐预设 CTest 日志、功能报告、生产报告和汇总保存在 `build/results/merge-master-ipc/`。这些结果不覆盖真实硬件、恶意服务或完整 POSIX 路径。

### 3.101 具名文件的不可变装载快照（2026-09-24）

此前 File Service 只允许不具名对象 `SEAL`；Loader 因此必须拒绝具名文件，无法从可继续写入的源文件取得稳定镜像。现在只有持有文件服务根发送端的调用者可按名称请求 `SNAPSHOT`；普通具名文件 `SEND` 句柄不能凭单个对象反复创建副本。File Service 在单接收循环内复制当前长度和字节，创建新的不具名、已封存对象并转交发送端。原文件保持可写，快照的 `WRITE`、`APPEND` 和 `RESIZE` 被拒绝。复制计入现有 16 MiB 内容总额和 16 个易失对象上限；启动归档文件单独计数，若回复交接失败，刚创建的快照从对象表和配额中回滚。Namespace Service 的 `CREATE` 仍能申请具名对象，完整客户端资源计费并未实现。

supervisor 启动时从只读启动文件复制一份具名 ELF 到易失 File Service，经根发送端按名称重新打开；验证普通具名发送端不能申请快照后，由根发送端只生成一次快照。快照句柄随 File Service 存续，供每次 Loader 重启复用，避免当前没有对象回收协议时耗尽对象槽位。每次 Loader 启动验收先确认快照拒绝写入，再把原具名文件的 ELF 头改坏；Loader 仍从快照启动探针并得到预期退出码，随后恢复源文件头。原来的直接具名 `RUN` 拒绝和三份私有镜像封存检查仍保留。这个路径还没有把普通 POSIX `execve`、持久文件、pager、动态链接或产品代码审批迁出内核。

原快照工作树基于 `5578eb3` 的验收：九预设 **53/53 CTest**，11 份生产启动报告均为 `passed`、各完成 **113 步**；其余旧基线检查见提交 `ec222fb`。这些数字不覆盖随后合入的只读启动归档和原生服务路径。

与当前主线合并后，三架构 Debug、Release、RelWithDebInfo 九预设重新执行 **53/53 CTest**；九份最新生产启动报告均为 `passed`、各完成 **165 步**，包含每次 Loader 启动的权限、封存、源文件破坏后装载及换代检查。宿主 `scripts/tests` **381 passed、1 skipped**，本次改动行 clang-format 与 `git diff --check` 通过。逐预设 workflow 日志和生产 JSON 保存在 `build/results/merge-master-file-snapshot/`。这些结果来自 QEMU 和宿主，不证明恶意文件服务、持久存储或真实硬件上的镜像身份。

### 3.102 原生文件描述符的内容配额错误（2026-09-24）

原 File Service 的 `resize_file` 把 16 MiB 内容配额与堆分配失败合并为 `UNAVAILABLE`；Process Service 因而只能向原生描述符调用方返回通用失败，受管状态映射会成为 `EIO`。本次为内容配额增加独立的 `MOSS_FILE_NO_SPACE` 和 `MOSS_PROCESS_NO_SPACE`，写入、追加和扩容在超出配额前拒绝，堆分配失败仍报告 `UNAVAILABLE`。受管 mlibc 状态映射将新状态转换为 `ENOSPC`。普通 mlibc 描述符调用仍走内核 VFS；这里只修正了将来切换所需的服务协议。

生产 `fd-probe` 先在 `/note` 写入 `abc`，再把共享 offset 移到内容上限前一字节并尝试写入一字节。其他启动镜像已计入同一配额，服务必须返回 `NO_SPACE`，探针随后检查 offset、文件长度和原字节不变。旧实现的 x64 Debug 反例在 `build/x64-debug/production-boot/run-tpufj2t8/guest/` 输出 `MOSS_PROCESS_ERROR`，生产启动因缺少 `MOSS_FD_READY` 而超时。修复后三架构 Debug、Release、RelWithDebInfo 九预设完整 CTest **53/53**；九份生产启动报告均为 `passed`、各完成 **165 步**。三架构 Debug 在补充 offset 不变断言后又单独重跑生产启动通过。对象数量配额、分配失败的精确 POSIX 映射、不确定写入和取消协议仍未关闭。

### 3.103 Process Service 在途 Reply 持有者的恢复交错（2026-09-25）

此前内核 IPC 回归已验证 Reply 转交，但生产恢复只检查旧会话失效与 scope 排空，尚未让实际 Process Service 的已交付请求跨越接收端死亡。现在管理 shell 用仅授予该 shell 的 supervisor `DOMAIN_SIGNAL` 权能触发一次受控探针。Supervisor 创建 scope 外的原生调用方，只给它带 badge 的 Process Service 发送权；调用方对 supervisor 已有的控制台描述符 0 发起 `FD_WAIT`，Process Service 把唯一的 Reply 转交 Console Service。管理 shell 仍使用内核 stdio，因此 Console Service 的根端点可先确认 waiter 数为零，再确认该 Reply 已被持有且调用方仍在等待。这个 scope 外调用方可以在旧 shell tree 排空后继续被观察。

生产脚本等到旧受管孙进程确实已被收养后才武装探针，再等 supervisor 报告 Reply 已到 Console Service，随后终止 Process Service。Supervisor 在发现服务死亡和清理旧服务之后两次确认调用方尚未退出；停止 Console Service 后，要求调用方仅因 `SYS_IPC_CALL` 返回 `EPIPE` 才以指定退出码结束。宿主假串口测试还覆盖缺少释放标记时的拒绝。三架构 Debug、Release、RelWithDebInfo 九预设工作流均通过，完整 CTest **53/53**；九份最新 QEMU 生产启动报告均为 `passed`、各完成 **167 步**。格式调整后的 x64 Debug 完整 CTest 另行重跑 **6/6**；宿主 `scripts/tests` **382 passed、1 skipped**。这只覆盖实际 `FD_WAIT` 的单个转交与服务重启顺序；孤儿退出记录在并发服务死亡下的回收、其他后端与恶意服务仍待验收。

### 3.104 调度器 CPU 时间记账基础（2026-09-26）

原 `CfsScheduler::get_current_time()` 直接返回 ARM64 `cntvct`、x64 `rdtsc` 或 RV64 `rdtime` 的原始计数，虽然 CFS、RR 时间片和负载均衡间隔以纳秒定义，各架构的频率并不相同。现在复用已校准的 `TimerSubsystem::now_ns()`；`SchedEntity::cpu_runtime_ns` 独立累计线程已获 CPU 时的纳秒间隔，在调度 tick、主动阻塞/让出/迁移/退出的统一离开路径及轮询公平性重置前结算。CFS 的 `sum_exec_runtime` 仍可按原规则截断用于公平性，不作为预算计数；非前进的时间戳不会回退基线或重复计费。

新增 `scheduler.cpu_runtime_accounting` 用合成纳秒时间覆盖 RT/CFS 两类线程的分段累加、同值和回退采样。目录身份随新用例升级为 v2；旧版报告仍可读取，但不跨目录版本比较性能。三架构 Debug 的真实 QEMU `scheduler` 均为 10/10、`timers` 均为 4/4，三份 v2 报告均 finalized 且全部通过：x64 `1790404064785282000`、ARM64 `1790404075783326000`、RV64 `1790403781333065000`。修复串口和宿主脚本前，x64 Debug 完整 CTest **6/6**、ARM64 Debug **7/7**；修复后 x64 生产启动 **1/1**、ARM64 控制输入探针 **2/2**，RV64 Debug 完整 CTest **5/5**，其中 `users.signals.console_multi_reader`、`users.uaccess.write_fault` 和 `users.lifecycle.core_paths_recovery` 均通过。定向宿主测试：`test_kernel_validation.py` **144 passed**、`test_production_boot.py` **14 passed**。

RV64 Debug 首轮完整 CTest **4/5**，生产启动在原 50 秒总上限处中止；同一构建以 120 秒诊断上限完成 167/167 步，耗时 65.94 秒。随后一次并行 QEMU 重跑中，三个用户态用例失败或超时，生产启动被调试日志插入 `moss-init` 消息中间后卡在第 2 步；相同功能套件在后续独占运行中 32 个 workload 全部通过。生产脚本现在只在匹配时去除完整内核日志行，保留原始串口证据；RV64 多读者轮询以短锁保护 16550 状态检查与取字节，修正真实串口竞态。普通生产启动总上限改为 90 秒，CTest 外层 105 秒；ARM GDB 探针保留 50 秒内部上限，CTest 外层 65 秒。修复后的 RV64 Debug 生产启动两次均完成 167/167 步，分别耗时 62.09 和 65.78 秒。

这建立了预算计时前提，不提供 CPU 预算的范围、补充周期、超额动作或权能准入；计时器初始化失败时也不能把未校准的时间作为预算依据。在途 deadline 收紧和 IPC 死锁/调用链深度策略仍开放。

### 3.105 内核内部的线程周期 CPU 预算（2026-09-26）

`SchedEntity::cpu_budget` 现在可在发布线程前显式配置正的运行量与周期（运行量不大于周期），默认关闭。调度器仍按 3.104 的校准纳秒时钟记账；运行量属于实际占用 CPU 的线程，即使该线程因同步 IPC 继承了调用者的优先级。一个周期未用完的运行量不会结转；中断屏蔽或不可抢占区造成的超额作为债务，由后续周期偿还，避免跨越周期边界的长执行段抹掉消耗。

耗尽预算的 Ready 线程从 RT/CFS 队列移入调度器持有的等待链表，周期到期后重新入队。入队前先结算仍在 CPU 上的 `sched_yield` 线程，离开 CPU 的最后一段也结算，派发前复查预算；因此让出、优先级继承和队列迁移不能绕过门禁。真正等待 IPC、I/O 或信号的 Sleeping/Stopped 线程不因预算补充而唤醒。远程亲和性变化与补充共用队列转换锁，补充时改选当前允许的 CPU。等待链表为无分配线性扫描；线程清理前复用现有出队路径摘链。未申请预算的线程在入队与取任务的预算门禁不读时钟；等待链表为空时，各 CPU 的 tick 只做一次宽松原子读便返回，不获取全局转换锁。3.106 的远程申请要求最终派发持有全局转换锁，不能再把预算默认关闭理解为整个派发路径无锁。

这是在原有 6 ms 调度 tick 检查的**软限制**，不是实时执行截止保证：tick 抖动及不可抢占区允许超额，超额债务只约束之后的运行。在 3.105 阶段，生产系统还没有配置预算的用户态入口，计时器未初始化时也没有受支持的预算准入或补充路径。对外能力、范围、准入、指标及服务失效契约随后在 3.106 补齐；在途 deadline 动态收紧、调用链深度及死锁策略仍开放。进程结构中原有 `max_cpu_time` 未被调度器使用，不等于此机制。

三架构 Debug 构建通过；x64、ARM64、RV64 QEMU `scheduler` 各 **13/13**，`users.signals` 各 **35/35**，包括预算边界/债务、CFS 与 RT 停调度和补充、被阻塞线程、捐赠后仍受本线程预算约束、派发复查、让出时先扣费、不可抢占 tick 延后，以及预算等待期间的亲和性变更。报告保存在各 `build/<arch>-debug/validation/cpu-budget-final-20260926/` 和 `cpu-budget-signals-20260926/` 的 `results.json`；三架构报告均为 `finalized` 且无失败。加入上述快速路径后重跑同两个 suite，三架构仍为 **13/13** 与 **35/35**，报告在 `build/<arch>-debug/validation/cpu-budget-fastpath-20261006/`。`uv run lint --check` 在 arm64/x64/riscv64 Debug preset 下各检查 **141** 个翻译单元，宿主 `test_kernel_validation.py` **144 passed**。调度 catalog 升至 v3，既有 v1/v2 报告仍可读取，跨版本比较明确标为不可比。

### 3.106 有界 CPU Scheduling Profile Capability（2026-10-06）

公开 `PROFILE_CREATE`、`PROFILE_APPLY`、`PROFILE_STATUS`：只有引导 supervisor 的工厂权源能为持有 `DOMAIN_INSPECT` 的执行域当前主线程创建配置权能；权能绑定域实例及线程身份，可按 `SCHED_APPLY`、`SCHED_OBSERVE` 缩减并通过现有 IPC 转交。创建时固定正的周期与最大运行量；远程申请一次实际运行量，不得超过上限，反复申请返回 `EBUSY`，避免重新开始计费窗口。普通 fork 子线程不继承预算，旧权能不能借复用 PID 指向新线程。这里的 Profile 只控制 CPU 运行量，不替代现有 POSIX `nice` 权限或实现完整前后台优先级策略。

内核按同一周期对公开预算执行精确整数准入，所有预约运行量之和最多一个 CPU 周期；这是对任意亲和性和迁移都成立的保守上限，超额返回 `EAGAIN`，不同周期返回 `EINVAL`。远程申请先在调度转换锁下预约，目标线程下一次 tick、入队或派发安全点才安装预算；安装前一段仍按旧状态计费，待安装状态可查询。计时器未初始化时申请返回 `EAGAIN`，不使用原始架构计数。同步 IPC 由实际运行的服务线程付费；6 ms tick 和不可抢占区仍允许软限制超额，后续周期偿还债务。查询只暴露已预约运行量/周期、累计 CPU 纳秒、停调度转换次数与待安装/停放/退出标志。关闭最后一个权能或策略服务退出不取消已经申请的预算；目标线程退出时立即释放预约，即使域权能继续持有其对象。更丰富的动态配置、多周期或亲和性容量模型仍需另外设计。

三架构 Debug 构建通过；`scheduler` 各 **14/14**、`users.ipc` 各 **21/21**，报告分别保存在 `build/<arch>-debug/validation/profile-contract-20261006/results.json`，catalog v4，全部 `finalized` 且通过。补充停调度指标断言后三架构 `scheduler` 又各 **14/14**，见 `profile-metric-20261006/results.json`。新增内核用例检查精确准入、待安装/安装状态、重复请求及退出释放；真实用户态用例覆盖创建与削减权限、错误类型、远程策略服务退出、最后一个权能关闭后的存续、容量拒绝、目标退出和状态指标。既有调度用例继续覆盖预算停放、跨 CPU 亲和性迁移和 IPC 优先级捐赠。x64 Debug 生产启动 CTest 两次均 **1/1** 通过（77.74、62.94 秒）；三架构 `lint.py --check` 各检查 **141** 个翻译单元，宿主 `test_kernel_validation.py` **144 passed**，格式和 Ruff 检查通过。动态 deadline 收紧、最大调用链深度及死锁策略仍开放。

审查补齐目标在申请与调度准入之间退出时的 `ESRCH` 映射，并明确 Zombie 线程不可创建或申请 Profile。修订后重新构建三架构；最终 QEMU `scheduler` 各 **14/14**、`users.ipc` 各 **21/21**，六份报告均为 catalog v4、`finalized`、无 `not_run` 且通过，见 `build/<arch>-debug/validation/profile-final-20261006/results.json`。同阶段 x64 Debug 完整 CTest **6/6** 通过；三架构最终 `lint.py --check` 各检查 **141** 个翻译单元并通过。

### 3.107 在途 IPC deadline 的内核收紧机制（2026-10-06）

原 3.100 只在下游调用开始时取 donor deadline 快照。现在每个待决调用先预留一个固定定时器槽，再与请求一起在 Channel 锁下装载；后续绑定更早 donor 时，在 IPC 依赖锁下沿服务线程的等待链单调收紧期限，并原地提前定时器堆键。零仍表示无限期，解绑 donor 不延长已承诺的期限；严格递减使有环等待链的传播停下，但不解决死锁。Reply 读取当前原子期限，Channel 锁仍决定回复、取消、超时等终态的唯一胜者。定时器队列由 CPU 0 处理，其他 CPU 的变更通知 CPU 0 重装其本地比较寄存器，避免覆盖发送 CPU 的调度 tick。

这是内核机制切片，尚非完整用户态动态 deadline 验收。当前 Reply 只有 `SEND|TRANSFER`，不能复制或经 fork 继承；接收线程领取请求后离开等待队列，阻塞于下游调用时无法再接收新 donor。因此现有生产 ABI 不能构造“下游已阻塞后新增更早 donor”的交错。调度器合成等待链、定时器及其接线测试覆盖内核路径；真实 IPC 仍只覆盖初始与开始时继承的期限。将来增加可触发该交错的生产操作时，须补真实阻塞调用与迟到 Reply 的端到端验收，清单上级项目保持未完成。

最终源码三架构 Debug 构建与 catalog v5 定向 QEMU 通过：`scheduler` 各 **15/15**、`timers` 各 **4/4**、`users.ipc` 各 **21/21**、`users.timers` 各 **10/10**；共十二个报告分组均为 `passed`，三份结果均 `finalized`、无 `not_run`，见 `build/<arch>-debug/validation/deadline-final-v2-20261006/results.json`。新增 `ipc_deadline_tightening` 以合成等待链核对多级传播、重绑、有环停止、donor 退出后单调性，并将预留定时器接入等待链后观测实际提前触发；`users.timers/cancel_in_flight` 的多核前奏让 CPU1 装载已过期定时器、CPU0 的本地比较值先停在一秒后，检查回调在较短窗口内发生。其他 SGI0 也可能重装该比较值，因此这个探针不单独证明通知来源；观察窗口仅是 QEMU 回归界限，未测得硬件最坏时延。

x64 Debug 完整 CTest **6/6** 通过；三架构 `lint.py --check` 各检查 **141** 个翻译单元并通过（各预设跳过其余架构的两个启动源文件）。宿主 `test_kernel_validation.py` **144 passed**；改动 C/C++ 文件的 clang-format、Python 的 Ruff 与 `git diff --check` 均通过。

### 3.108 已知 IPC 调用边的深度与成环准入（2026-10-06）

在同步调用的接收线程绑定或重绑时，调度器在同一 IPC 依赖锁下检查拟加入的边：从接收线程沿下游等待链到达调用者则拒绝为 `EDEADLK`；最长上游 donor 分支加本边及下游路径超过 16 条边则拒绝为 `ELOOP`。16 是当前固定策略上限，用于限制嵌套服务调用和持锁图遍历，不是测得的生产链深，也不由单个 Channel 的待决槽数推导。拒绝不发布新边、不捐赠优先级或 deadline；已排队调用由其自身 Channel 发表终态，避免 Reply 跨 Channel 转交时嵌套 Channel 锁。Channel 终态与 IPC 摘边共用锁顺序，迟到 Reply 不会覆盖先发生的拒绝。入队前立即拒绝仍走原有 escrow 回滚；成功入队后权能转移的契约不变。

接收线程未知时没有可检查的边。真实三进程 A→B→A 互等用例让最末调用保持未绑定，依靠有限绝对期限让三方退出，再验证迟到 Reply 失败与同端点的新一轮通信；这证明有界恢复，不表示无限期、未绑定的用户态等待都不会死锁。合成调度器用例还检查自环、两/三节点成环、重绑、16/17 边界、多 donor 分支取最长路径、拒绝后的图和优先级清理及重新准入。

旧实现的 x64 Debug QEMU `scheduler/ipc_call_graph_limits` 红例为 **2 个断言通过、1 个失败**，见 `build/x64-debug/validation/ipc-depth-old-red-v2-20261006/results.json`；首次尝试因测试注册表 272 槽耗尽而未进入用例，随后扩充 16 个槽并记录了有效红例。最终三架构 Debug 构建通过，catalog v6 的 `scheduler` 各 **16/16**、`users.ipc` 各 **22/22**，六个 workload 均为 `passed`、报告 `finalized` 且无 `not_run`，见 `build/<arch>-debug/validation/ipc-depth-final-20261006/results.json`。x64 Debug 生产启动的独立探针以 150 秒上限完整通过 **168/168** 步，实际用时 64.06 秒，见 `build/x64-debug/production-boot/ipc-depth-extended-20261006/results.json`；同一宿主同时有 Xcode 编译高负载，默认 90 秒 CTest 两次分别在 150 和 90 步超时，因此本阶段不记为默认 CTest 通过。宿主 `test_kernel_validation.py` **144 passed**；定向 x64 clang-tidy **5** 个翻译单元、改动 C/C++ 文件格式（历史未整体格式化的测试框架头文件除外）、Ruff 与 `git diff --check` 通过。

### 3.109 通用混合目标与 Pi fork FP/NEON 红绿验证（2026-10-18）

按本轮确认的 [ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md)
保留内核 VFS/VM/普通 exec 及首批存储/网络数据路径，服务监督和管理策略保持隔离。
旧服务迁移 ADR、README 容量、MOSS-010/017 和共享内存表述已按当前源码澄清，
后续优先级见 [开发路线](docs/kernel-roadmap.md)，不据此把未实现目标勾为完成。

新增 `rpi.py validate` 复用完整 RAM 回读与严格 Protocol，独立快照验证镜像、
initramfs、symbols/provenance；首批选择无输入注入的四个套件。ARM64 fork
捕获实时 q0～q31、FPCR/FPSR，汇编探针在父子进程不经 exec 检查，catalog 升至 v9。
旧实现 QEMU/Pi 均在 fork_registers 失败，最终 Pi 的 users.frame **3/3**、
同镜像 mm **7/7** 通过；未执行的旧 signal_return 正确为 not_run。

三架构 Debug 构建和 8 个相关 QEMU workload、共 **152 个 case** 通过；
记录及逐字节原始 UART 见 [Pi 验收](docs/rpi3b-fork-validation.md)。
宿主全量首轮唯一失败为 ARM64 冷构建 300 秒超时，该节点按原时限单独重跑通过；
定向回归、lint/格式检查及精确验证范围亦见验收记录，首轮失败保留。
本轮未建立 Release/Linux 性能对照，也未关闭 MOSS-014 整项、抢占闭环、
完整 VM/进程事务或其余套件的物理覆盖。

### 3.110 try_lock 的抢占计数配对（2026-10-18）

`TicketSpinLock::try_lock()` 原先成功不增加抢占计数、unlock 却递减，会消耗
外层锁的保护。现与普通 lock 共用 hook：CAS 前禁止抢占，失败回滚、成功保持
到解锁。VM 事务、日志和 IRQ 锁包装均使用这一根部修复，没有增加阻塞或分配。

新增 `scheduler/try_lock_preemption` 使用真实 scheduler_tick，检查普通锁和
IRQ 锁的成功/失败/嵌套计数，以及外锁尚在时的 RR 抢占延后。
旧 ARM64 QEMU 为 3 个断言通过、2 个失败，后九项保留 not_run；修复后
三架构 Debug 的 scheduler、users.frame、users.uaccess、users.exec 共 **192 case**
通过。真机同镜像 scheduler **17/17**、users.uaccess **12/12** 通过，
runner 增加 scheduler，catalog 升至 v10。
宿主定向回归 **173 passed**，lint/格式通过，完整范围与原始日志见
[本批验收](docs/rpi3b-try-lock-validation.md)。
本批结束时 check_need_resched、最外层抢占恢复与 on-CPU 交接仍未闭环；
统一用户返回随后见 3.111，MOSS-017 保持开放。
本批没有 Release/Linux 性能对照，不以 Debug 正确性断言推导性能结论。

### 3.111 统一用户返回的抢占安全点（2026-10-18）

三 ISA 的 user_return_handler 在信号检查前调用公开的 check_need_resched。
无请求立即返回；IRQ 未屏蔽、preempt_count 非零或非 Running 时保留请求。
安全时原子消费请求，补记实际 sub-tick CPU/CFS 时间，复用现有 bootstrap
保存/恢复和自选路径；借用 TrapFrame 保留到原线程恢复后，再处理期间到达的信号。
真正派发时在已有转换锁内清除上次运行的请求，避免旧 tick 标志导致重复调度。
没有在任意 unlock/preempt_enable 内加入调度，最外层恢复仍只减少嵌套计数。

新增 scheduler/reschedule_safe_point 的旧实现为 **4 个断言通过、2 个失败**；
新增 users.frame/return_reschedule 用两个 CPU0 真实进程及寄存器探针，
在父进程 syscall 返回时关闭本核 timer 并唤醒 RT 子进程，要求子进程先运行再返回父进程。
旧实现错误 mask 为 `0x4`，不能由稍后的 tick 掩盖；清理恢复 timer 并检查子进程回收。
x64 首次探针误用已被结果覆盖的 RAX 识别 syscall，失败记录保留；
最终三 ISA 均按汇编 post-syscall PC 触发，没有调整生产 ABI 或断言。

三架构 Debug 构建通过；最终 ARM64、x64 QEMU 各 **147/147**，
RV64 为 **140 passed、1 timeout、6 not_run**。该超时发生于 users.exec 的
PagePressure 页面回收，原 5 秒时限未调整；相同镜像隔离 users.exec **32/32** 通过，
但根因仍未确认，不将矩阵记为一次全绿。宿主 **173 passed**，定向 lint/格式通过。
Pi 同一最终镜像 users.frame **4/4**、scheduler **18/18**、users.ipc **22/22** 已通过；
首次 2 MHz 回读差异在进入内核前中止，四字节差异、只读复查和 1 MHz 全量重部署均保留。
完整范围、原始日志与镜像身份见[本批验收](docs/rpi3b-return-reschedule-validation.md)。

内核态 IRQ 返回、其他最外层抢占恢复、完整迁移/on-CPU 协议、长期负载与
Release/Linux 性能继续开放；MOSS-017 未关闭。

### 3.112 用户返回的 Release 成本与无请求路径（2026-10-18）

第三批原候选 `24a8975` 无请求时仍调用调度函数并再次取得 current。
同板 Release 两轮 raw getpid 约 0.973 µs，最初基线 `cd9abbf` 为 0.890–0.891 µs。
本批在 user_return_handler 直接读取已有线程的 need_resched；无请求时跳过调用，
有请求时仍由 check_need_resched 完整重查安全条件，再消费请求。
最终两轮为 0.894–0.902 µs，回切基线为 0.888–0.889 µs。
这些是七个保留批次平均耗时的中位数，不是单次 p99 或某个函数的独占周期。

九个场景使用字节一致的用户态归档和探针，内核为 Clang 23.1.2、Release -Os、
PMU-OFF。顺序为基线、原候选、最终候选、回切基线，各启动两轮；记录 44.008–46.160°C
的轮次前后温度，计时期间不 halt。回切 fork/exec 和 IPC 存在漂移，不能将最初差值
全部归因版本。原/最终候选的 Pi Release users.frame 各 **4/4**，最终三架构 Debug
定向 QEMU 各 **44/44**，lint **1 TU** 和格式检查通过。

两次候选默认启动检查均在收到相同的 `echo MOSS_RPI_IN` 前缀后按原 90 秒期限失败；
换行后实际执行截断命令，随后限速独立 marker 及下一 prompt 验证通过。
两次基线原检查通过；全部性能采集完整。原失败保留，不能算原启动通过。
UART TransmitGuard 在完整字符串输出和 FIFO 等待时屏蔽本核 IRQ，是待验证路径，
但当前尚无 overrun/交错证据建立根因。该接收可靠性缺口归 MOSS-018 继续跟踪。

详见[Release 真机记录与数据](docs/rpi3b-return-reschedule-performance.md)。
MOSS-017 仍开放：其他返回点、最外层抢占恢复、完整所有权、Linux 对照和长期尾延迟
未完成。第三批 RV64 users.exec 原 5 秒超时继续保留，不能由本批定向回归关闭。

### 3.113 混合内核术语与当前待办同步（2026-10-18）

`CONTEXT.md` 的旧定义把所有较大内核路径视为驻留例外，并要求 VFS、pager、
网络、普通进程及 ELF 解析全走隔离服务，与已接受的 ADR-0036 冲突。
本批修正这些定义，区分普通 POSIX 内核路径与显式委托的原生服务角色；
术语定义不代表功能实现或验收。`todo.md` 两条仍要求全部外迁的开放任务
改为单一 POSIX/VM 真值的边界收敛及资源/恢复/DMA/成本验收。
历史 ADR 和带日期的运行记录保留，原有权限与恢复缺口不据此关闭。

本批只有文档变更，完成相对链接、术语与差异核对；没有新增构建、QEMU 或真机结果。

### 3.114 控制台输出期间的 Pi RX 溢出（2026-10-18）

重部署 3.112 的相同固定服务镜像和归档后，默认检查再次只留下
`echo MOSS_RPI_IN`，按原 90 秒期限失败；进一步输入前读取 PL011 RSR 为 `0x8`
（overrun），观察前后四核 running。CPU0 的 getpid/exec 探针输出期间注入命令，
也出现截断和 overrun；getpid 无需 fork/exec 即复现。原普通镜像的空闲/长输出
13 次未复现、失败后的限速恢复及清 ECR 均另记，不能覆盖原失败。

根因路径为普通 `do_write -> console_write` 沿用 syscall 的 IRQ mask，导致整个
TX 等待期间不能及时处理 RX。本批只在已释放 FD-table 锁、持稳定 File 引用的
task-context 控制台写中开放 IRQ，并在完整写、部分写和零进度 EFAULT 后恢复入口状态。
原用户复制与逐字 UART guard 保留，没有新增分配、缓冲层或 syscall。

同归档新镜像的原默认启动检查通过；在同一结果行前 32 字节注入的 getpid **3/3**、
exec **3/3**，空闲输入和 4096 字节输出期间输入 **13/13** 通过，重放前后 RSR 为零。
新增 vfs/console_write_irqs 对两种入口 IRQ 状态及三种写进度检查 **20 个断言**：
旧实现 **17 passed、3 failed**，新三 ISA QEMU 均 **20/20**，新 Pi Release VFS
套件 **12/12**。Pi runner 接通无宿主输入的 vfs，catalog 升至 v12。

ARM64 Release 与三架构 Debug 构建通过，宿主 **181/181**、定向 lint **2 TU**
和格式检查通过。七套件首次 QEMU 为 ARM64 **110 passed、1 timeout、3 not_run**、
x64 **114/114**、RV64 **102 passed、1 timeout、11 not_run**。ARM64 rename 和
RV64 allocation_fault 的原 5 秒超时/GDB 保留，同镜像独立 VFS/uaccess 各 **12/12**
不覆盖首次失败。旧启动另有 Loader 用户缺页后被 supervisor 重启，因果未确认。

完整镜像身份、红绿范围、原始串口与首次失败见
[本批验收](docs/rpi3b-console-write-validation.md)。本批不声明吞吐或尾延迟改善；
其他长 IRQ 屏蔽、持续全双工负载、量化成本和历史 SMP 超时仍开放，MOSS-017/018 未关闭。

### 3.115 ARM64 可执行页发布与 Loader 启动（2026-10-18）

3.114 留下的 Loader 用户缺页在真实 Pi 三次独立重启循环中复现。
普通 ELF 的 demand population 发生在首次 dispatch 的本核 I-cache 失效之后，
此前缺页路径写完 direct-map alias 就发布 RX PTE，遗漏 D-cache 到 I-cache 的同步。
现在 ARM64 demand resolver 与原生域构造共用 CVAU 到 PoU、DSB ISH、IC IALLUIS、
DSB ISH、ISB 发布顺序，然后才安装可执行 PTE；普通数据页与 syscall 无新增维护。

新增 catalog v13 `users.vm/instruction_publication`，要求同物理 frame 从返回 37
重填为返回 41，CPU0、CPU1、回迁 CPU0 均实际执行新指令。相同 fixture 在旧 Pi
为 **13 passed、1 failed**、后五 case not_run；旧 QEMU ARM64 却 **10/10**。
新 Pi `users.vm` **10/10**、新增断言 **14/14**，生产 Loader 换代和新 shell 存活
**50/50**。Pi runner 加入 users.vm，BCM MMIO fixture 使用确认类型后的 PL011
只读 Peripheral ID0，实际隔离检查 **57/57**。

ARM64 Release 和三架构 Debug 构建通过；宿主 **254 passed、1 skipped**，定向 lint
**3 TU**、格式和差异检查通过。六个相关 QEMU 套件 ARM64/x64 各 **88/88**；
RV64 首轮 **82 passed、1 timeout、5 not_run**，其 `clone_allocation_rollback` 现场在 PagePressure
析构的 order-10 free_pages 引用计数扫描，未放宽原 5 秒期限。
红例 sidecar 遗漏使 provenance 保留 unrecorded，另存精确二进制与构建/patch 证据；
不以事后来源补造 recorded。完整范围见[本批验收](docs/rpi3b-instruction-cache-validation.md)。

同板 Release、同用户归档与探针两轮对照中，raw getpid 为 0.893–0.897 µs，
fork+exec+wait 为 9.71–9.72 ms，较本次旧镜像约高 0.6%；两版温度 42.932–43.470°C，
计时期间不 halt。首轮回读不匹配在启动前停止，降速后完整匹配才继续；基线启动检查
因 prompt 后异步日志按原期限失败，独立恢复和一次 UART 忙的 collector 失败均另记。
没有回切、单次尾延迟或 Linux 对照，不能据此声明整体性能达标。

P0-3 后续源码复核发现各核 timer 均进入 scheduler_tick，而 tick_count_ 与
periodic_balance 的 last_balance_time_ 仍为共享普通字段；下一步需明确全局扫描
拥有者/同步并补确定性回归。尚未运行该交错，不把它当作上述超时的已确认根因。
此为第七批当时状态；该字段归属切片随后由 3.117 闭合，历史超时没有合并归因。

### 3.116 Pi host 输入检查与异步服务日志（2026-10-18）

3.115 基线启动已收到独立结果行和下一 prompt，但随后 supervisor 日志使旧
`console()` 的 endswith(PROMPT) 判定按原 90 秒超时。现在只接受探针发送后
收到的独立结果行及其后的 prompt，后续服务日志不撤销已完成往返；发送前残留
marker 也不能使新探针误报成功。复用原 UART 独占和日志路径，期限保持原值。

八个真实 PTY 用例覆盖 echo-only、正常结果、异步日志、分包、无 prompt、
prompt 在结果前、嵌入 marker 和探针前旧结果。旧实现 **3 failed、5 passed**，
新实现全部通过；完整原始 Pi 失败响应回放也为旧超时、新通过。
相关宿主 **260 passed、1 skipped**，Ruff/format 通过。当前普通生产镜像运行于
Pi 3B+，新 runner 实际 UART 探针及下一 prompt 通过，退出后释放串口。

原部署结果仍为 failed，主机回放与新真机往返分别记录。本批没有改动内核镜像，
不将主机误报当作 3.114 输入截断、其他 IRQ 屏蔽或历史 SMP 超时的共同原因。
范围、镜像身份和原始证据见[本批验收](docs/rpi3b-shell-check-validation.md)。

### 3.117 全局周期扫描的 CPU0 所有权（2026-10-18）

3.115 的两个共享字段现在由 CPU0 独占：scheduler_tick 仅在 CPU0 递增
tick_count_ 并调用全局扫描，periodic_balance 在读取 last_balance_time_ 前
拒绝从核。复用 CPU0 现有 HrTimer owner，不在各核 tick 上增加共享原子或锁；
本地预算补充、CPU 时间记账与抢占逻辑保留。原八 tick（约 48 ms）及默认
4 ms balancer gate 不变，没有把未校准的旧常量描述成新的性能目标。

catalog v14 的 periodic_scan_ownership 通过真实 continuation 迁移遍历四核，
验证第八 tick、扫描核、从核本地记账/延后抢占，以及实际队列迁移的间隔边界。
相同最终用例旧 Pi 为 **7 passed、4 failed**（scans=5、scan_cpus=15），
新 Pi 为 **11/11**（scans=2、scan_cpus=1），完整 scheduler **19/19**。
首版 RR 回归误读 CFS 字段而产生的额外失败保留；修正后重新完成真机红绿。

ARM64 Release、三架构 Debug 构建、宿主 **260 passed、1 skipped**、定向 lint
**3 TU** 和格式检查通过。默认四核五个相关 QEMU 套件三 ISA 各 **59/59**，
ARM64 两核 scheduler **19/19**。额外十六核首轮仍为 **9 passed、1 timeout、
9 not_run**，现场各核等待 task_transition_lock_；同镜像隔离重跑 **19/19**，
原 5 秒期限和首轮判定不变，不能据此关闭锁竞争或长期负载问题。

idle 注释原称 NO_HZ_IDLE，但周期调度 timer 实际保持全局 heap 非空；
本批仅更正注释，未实现动态 tick 或 CPU owner 热插拔交接。
同板 Release、同用户归档的旧/新版各两轮成本采集已完成：raw getpid 两版均约
0.897–0.904 µs，exec 旧 10.196–10.301 ms、新 10.279–10.288 ms。两次性能镜像
启动的 prompt 均被 init/shell 字符交错打散，原 90 秒失败保留，独立新往返后
才采样；MOSS-018 继续开放。没有回切、Linux 或持续 SMP 性能达标结论。
完整镜像身份、Release 成本对照、原始证据与剩余范围见
[本批验收](docs/rpi3b-periodic-scan-validation.md)。MOSS-017 和历史超时继续开放。

### 3.118 Hybrid kernel regression evidence

2026-12-30, Linux host, Clang 24.0.0, QEMU 11.1.3, working tree based on `16593140`.
Report IDs below resolve to `build/<preset>/validation/<ID>/results.json`. The source and
validation image columns are SHA-256 prefixes from each report. The complete hashes, fixture,
symbol identity, guest arguments, serial log and per-case results belong to that run.
Do not combine different source snapshots into one release claim.

Catalog 95, four CPUs. All selected cases passed in these focused runs.
Debug ran `users.libc`, `mm.transactions`, `users`, `vfs`, `syscall_contracts`,
`users.signals`, `users.vm` and `users.ipc`. Release also ran `timers`, `users.timers`,
`scheduler`, `vfs.smp`, `page_table` and `mm.permissions`.

| Preset | Report | Cases | Source | Image |
| --- | --- | ---: | --- | --- |
| arm64-debug | 1798562380777379293 | 157 | 4697bb43a25b | de2488bfd495 |
| x64-debug | 1798562411146822313 | 157 | 9a1195de00b6 | a02862968f92 |
| riscv64-debug | 1798562380779106781 | 157 | 4697bb43a25b | 39c9b15d60db |
| arm64-release | 1798562506606442807 | 221 | 8045d5eae651 | 963640e14569 |
| x64-release | 1798562506610638731 | 221 | 8045d5eae651 | 22f85e45f3e0 |
| riscv64-release | 1798562506603832950 | 221 | 8045d5eae651 | b064dd78662a |

- MOSS-002/008–010. Stack growth checks the entire extension and a guard page before committing.
  Tests cover stale COW permissions, preservation of denied mappings and page counts, multiple PPNs
  and fork allocation rollback including the kernel stack. The fork rollback cases belong to
  `users`. Additional `riscv64-debug` Sv39 report `1798561735650697397` passed 68 cases
  (source `c08d491d6ca1`, image `027d51c3de62`).
- MOSS-014/020/031. Kernel real, effective and saved IDs, signal permission and mlibc setters
  were exercised. Slots 22–24 retain the deployed scheduler queries. See [ADR-0038](docs/adr/0038-keep-posix-credentials-in-process.md).
  Supplementary groups, set-ID executables and complete managed-session semantics remain open.
- MOSS-017/019/029. Run-queue ownership, RB reinsertion, timer cancellation and x64 frequency
  conversion have focused cases. `arm64-debug` 16-CPU GICv3 scheduler report `1798561931083036061`
  passed 32 cases (source `703f6fafcb3d`, image `709c4713f02c`). These predate further dispatch changes.
- MOSS-022/023. `arm64-debug` 1-CPU GICv2 report `1798562914493555715` and 16-CPU GICv3
  report `1798562846711958799` each passed 1,000 lifecycle iterations and 3,036 assertions
  (source `8045d5eae651`, image `025f902a3c19`). EOF preceded wait and all eleven counters
  recovered at every checkpoint. The historical cycle-28 stall still lacks a causal comparison.
- MOSS-024–026. Shared offsets, FD reuse during a retained read, paired pipe flags, blocked
  writers losing their last reader, multi-reader/writer behavior and resource exhaustion were exercised.
  These runs used the initial two-long libc adapter. The revised two-int copyout in
  [ADR-0037](docs/adr/0037-publish-pipe-flags-with-descriptors.md) requires fresh validation.

Retained failures include `arm64-debug` libc result 106 (`1798561353356346839`), stale COW ownership
on ARM64/x64/RV64 Debug (`1798561475472532935`, `1798561476657996185`, `1798561476658261508`),
and 22 of 23 IPC cases plus a scheduler catalog mismatch (`arm64-debug` `1798561607935589785`).
Scheduler timeouts on `arm64-debug` (`1798561735652561056`, `1798561767668081211`) and
`arm64-release` (`1798561861111944047`) preceded moving oversized fixtures off the stack.
The missing libc group setter (`1798561989393953070`) and signal/stack assertions
(`1798562206818472635`) preceded the passing `arm64-debug` retry `1798562357466561438`.

The broader Debug run at source `7db238d99e34` failed. The concurrent COW peer reused the
first round's phase after cleanup. ARM64 also logged unhandled secondary CPU exceptions
during `irqchip` despite completing all six cases. x64 and RV64 attempted the unregistered
ARM-only suite, and x64 faulted in `page_table/block_mapping_paths`.
The focused reruns `1798568364130016376`, `1798568433361875348` and `1798568433826512818`
reproduced the COW failures. Catalog 96 advances both peers together and exercises concurrent
OOM followed by a one-page retry. It selects the IRQ controller suite only on ARM64.

| Preset | Full catalog 95 failure | Image | Catalog 96 mm.concurrent only | Image | Cases |
| --- | --- | --- | --- | --- | ---: |
| arm64-debug | 1798568262648393309 | 592e931b44a6 | 1798568929170008033 | a2ae80fa8689 | 6/6 |
| x64-debug | 1798568262658807898 | cce63dbcce48 | 1798568929176734391 | b8c832aa9ea7 | 6/6 |
| riscv64-debug | 1798568262649056786 | 9ebf65d6e5e9 | 1798568929174938923 | 3e49dba45b4e | 6/6 |

The three focused catalog 96 reports used source `63437c81e475`. The wider failures remain
separate. None of these QEMU checks establishes physical Pi 3B+ acceptance, sustained-load
behavior or same-board Release/Linux performance under [ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md).

### 3.119 VM boundaries and block I/O (2026-12-30)

Catalog 100, QEMU 11.1.3, four CPUs and 2048 MiB. Report IDs below refer to
`build/<preset>/validation/<ID>/results.json`. Hashes are SHA-256 prefixes.
Each column identifies a distinct build of the working tree based on `16593140`.

| Preset | Storage and VM, source `faad62d98f75` | Image | Cases | Integrated, source `9726948b0a8e` | Image | Cases |
| --- | --- | --- | ---: | --- | --- | ---: |
| arm64-debug | 1798574834993647115 | e9225e548ca8 | 50/50 | 1798575411924461896 | 3079586da46f | 172/172 |
| x64-debug | 1798574918848668852 | 0d93eeff4c94 | 49/49 | 1798575411923870430 | 7f9ae79a2153 | 172/172 |
| riscv64-debug | 1798574834990290388 | 0713be505429 | 50/50 | 1798575411928495627 | 3d500b3295e5 | 172/172 |

The first set ran `storage fdt mm.transactions mm.permissions users.vm`. ARM64 and RV64 also ran
`storage.virtio` on disposable read-only and writable devices. The guest read all sectors, checked
write protection and range errors, flushed, reset and reopened the device. The host compared both
complete raw disks after QEMU exited. This assumes coherent identity DMA. The integrated set ran
the five common workloads plus `users.libc users.exec users.ipc users.busybox users.timers vfs.smp scheduler`.
It includes the later SDHC PIO register fixture. Physical power, clock, pins, media, write durability,
filesystem recovery and Pi performance remain open under [ADR-0042](docs/adr/0042-keep-storage-requests-bounded-and-owned.md).

[Partial unmap](docs/adr/0039-unmap-mmap-ranges-in-the-address-space.md) preserves the right
fragment's object offset through lazy faults after both handles close. [Shared anonymous mappings](docs/adr/0041-share-anonymous-memory-through-memory-objects.md)
preserve writes across fork on resident and previously untouched pages. The stack guard remains
reserved after growth. ELF and native construction reject a segment touching the guard while
accepting adjacent layouts. See [ADR-0043](docs/adr/0043-preserve-stack-guard-gaps.md).

| Preset | Guard errors, source `5369c7658371` | libc exit 65, source `63b6b3328011` |
| --- | --- | --- |
| arm64-debug | 1798575266513324224 | 1798575342061955620 |
| x64-debug | 1798575266512955870 | 1798575342054711998 |
| riscv64-debug | 1798575266508993251 | 1798575342052610156 |

The first failures were `boundary_load_plan` (mask `0x8`) and `domain_spawn` (mask `0x10000000`).
The earlier checks exercised VMA admission alone and missed how the loaders reported conflicts.
The next build passed those cases but failed anonymous mapping argument checks in `static_runtime`.
Rebuilding the mlibc adapter to forward fd and offset gave the integrated results above.
File backing, named shared memory, full regression coverage and current-board acceptance remain open.

### 3.120 Console, managed fork and firmware isolation (2026-12-30)

Catalog 100 on QEMU 11.1.3. The reports below use the paths and SHA-256 prefixes in §3.119.
Each full run selected 39 workloads. Guest failure overrides the case count.

| Preset | Source | Image | Report | Result |
| --- | --- | --- | --- | --- |
| arm64-debug | 960afb1ee757 | 9bafc42dc458 | 1798576130397290725 | 390 passed |
| x64-debug | 960afb1ee757 | 69b404050f10 | 1798576130397271334 | 383 passed, one failed, one unrun |
| riscv64-debug | 960afb1ee757 | abea23796e05 | 1798576130397864561 | 385 passed |
| arm64-release | 2d404e512a89 | 1e0b6af5f3e0 | 1798576438123363773 | Failed during FDT despite 390 passing cases |
| x64-release | 2d404e512a89 | 1fdeb04354eb | 1798576438120258041 | 385 passed |
| riscv64-release | 2d404e512a89 | d05e21f4b5ac | 1798576438120256601 | 385 passed |
| arm64-relwithdebinfo | 23ffcee3e3f0 | 7e3a88bc8a76 | 1798576646385843611 | 390 passed |
| x64-relwithdebinfo | 23ffcee3e3f0 | b8e4a90826d5 | 1798576646380330634 | 385 passed |
| riscv64-relwithdebinfo | 23ffcee3e3f0 | 02d995785b50 | 1798576646381695538 | 385 passed |

The x64 Debug `users.sysinfo/memory` check counted a page fault in its own measurement interval.
Reports `1798576240049510507`, `1798576274126474026`, `1798576319612066339` and
`1798576352188097200` retained the failure. After warming the mapping path, `1798576393768066034`
measured 2120757248 bytes during the allocation and 2120822784 after release, exactly 16 pages recovered.

On ARM64 Release, secondary CPUs took external aborts at `0x800100c` while the topology fixture
replaced live interrupt data. [Private firmware snapshots](docs/adr/0046-parse-firmware-into-caller-owned-platform-data.md)
passed `fdt internals storage` on source `cd9349e08d2e`, 26 cases each. Reports were
`arm64-release` `1798576592890656157`, `x64-release` `1798576592890439225` and
`riscv64-release` `1798576592894789140`. The 16-CPU `arm64-release` run `1798576593351721303`
passed 32 cases in `fdt internals irqchip storage.virtio`.

Production IDs resolve to `build/<preset>/production-boot/run-<ID>/guest/results.json`.
Managed fork failed during fanout on ARM64 and RV64. RV64 diagnostic run `lttnymoy` recorded
parent attachment returning `EAGAIN`. Bounded retry on the same reservation fixed fanout.
The next timeouts showed prompts interleaved with supervisor output. The ARM64 Debug
`vfs/console_write_irqs` regression failed in `1798575963558471069`. After
[VFS writer serialization](docs/adr/0045-serialize-console-writers-in-vfs.md), all three
Debug production runs completed 184 steps. The focused reports at source `0af20ee59acd`
passed 83 cases each in `vfs vfs.smp users.signals users.timers users.libc users`.

| Preset | First production | Attachment retry | Serialized production | Kernel | Focused report |
| --- | --- | --- | --- | --- | --- |
| arm64-debug | 5cw5wsiw failed | 6zumb5_n timeout | 11vq5wwy | ec6d24fac0e4 | 1798576005983231058 |
| x64-debug | j9aubnn9 passed | lrz_wamt passed | 14b25bsl | 6f1c8a7638e4 | 1798576005986954467 |
| riscv64-debug | rh45ubh9 failed | p4x82pem timeout | r0p8s2br | c20e4ed94063 | 1798576005981809453 |

### 3.121 Sparse unmap and exact object length (2026-12-30)

Catalog 101. ARM64 Debug `1798576922131279716` reproduced rejection of valid holes.
After [ADR-0047](docs/adr/0047-ignore-holes-when-unmapping-anonymous-memory.md), three fixtures
still failed on each ISA. Two userspace checks expected the former error. The kernel fixture
treated `0xdead0000` as a user hole despite the reserved low 4 GiB. It now distinguishes a
valid hole from a reserved address and checks that a protected VMA beyond a gap prevents
any partial removal. [ADR-0048](docs/adr/0048-bound-native-service-mappings-to-one-page.md)
adds an exact-size mapping check for one-page transfers while preserving whole-archive mapping.

| Preset | Three failures, source 2f50c4df7c2a | Retry, source d9d386a8a37d | Retry image | Passed |
| --- | --- | --- | --- | ---: |
| arm64-debug | 1798577000023658712 | 1798577216030729825 | 4439c6683194 | 168/168 |
| x64-debug | 1798577000020906234 | 1798577216035213630 | ec89e37b22ab | 168/168 |
| riscv64-debug | 1798577000020366889 | 1798577216029759265 | 6f5ce401ef7d | 168/168 |

The retry ran `syscall_contracts users.vm users users.ipc users.libc mm.transactions mm.permissions
mm.concurrent vfs vfs.smp fdt internals users.sysinfo`. These reports cover the syscall and
user mappings. Production service recovery, sustained contention, physical Pi 3B+ validation
and same-board performance require separate evidence.

### 3.122 Supplementary groups and production recovery (2026-12-30)

[ADR-0049](docs/adr/0049-include-supplementary-groups-in-access-checks.md) adds eight supplementary
group slots per process. The VFS receives a borrowed snapshot per operation. The tests cover lookup
through directories, owner precedence, saved identities, failed list replacement, fork and exec.
A non-root BusyBox ash process checks both read and write permissions on a group-owned file.

At source `0b404e6b41e4`, ARM64 Debug reports `1798577625152130193` and `1798577657853795941`
failed `syscall_contracts/allocation_failures`. Exhausting 64-byte requests left room for smaller
objects. Exhaustion down to a pointer-sized record now requires `ENOMEM` and a successful retry.
Source `ed875cfa5a96` passed 167 focused cases each on `arm64-debug` `1798577697958958367`,
`x64-debug` `1798577697959218159` and `riscv64-debug` `1798577697962141990`.

Catalog 102 ran 39 functional workloads per preset on QEMU 11.1.3, four CPUs, 2048 MiB.
All nine reports below are finalized at source `e16598689d97`. §3.119 defines the paths.
CTest ran separately with one test at a time per architecture and all three architectures in parallel.

| Preset | Report | Image | Cases passed | Initial CTest |
| --- | --- | --- | ---: | ---: |
| arm64-debug | 1798578083313198927 | 3c72c3ea58d4 | 390 | 34/34 |
| arm64-release | 1798578003040507698 | 64bf1454fe48 | 390 | 34/34 |
| arm64-relwithdebinfo | 1798578045096921121 | d66ad66b43af | 390 | 34/34 |
| x64-debug | 1798578101798830474 | e3cc6a6b1cd8 | 385 | 34/34 |
| x64-release | 1798578003046644762 | 9bcb7a8ad943 | 385 | 34/34 |
| x64-relwithdebinfo | 1798578054642389345 | 1adf76ca7c02 | 385 | 34/34 |
| riscv64-debug | 1798578101968132641 | 4dd58e4dd5a6 | 385 | 33/34 |
| riscv64-release | 1798578003039397237 | 67b4d1ea33dc | 385 | 34/34 |
| riscv64-relwithdebinfo | 1798578054025391312 | 1aed804f63ab | 385 | 34/34 |

`riscv64-debug` CTest timed out after 5.04 seconds on `moss-functional-vfs`.
Report `1798578256667925823` had all 18 guest cases complete but remained unfinalized.
Three isolated retries with the same deadline passed in 3.80, 3.78 and 3.86 seconds
(`1798578347357181467`, `1798578351157568992`, `1798578354946331097`). The cause of
the extra elapsed time remains open.

The production checks used separate Debug artifacts before the initializer formatting change.
Each completed 184 steps including rejection of two-page file, pipe and console transfers followed
by successful one-page requests. IDs use the production path in §3.120.

| Preset | Run | Kernel | Test initramfs |
| --- | --- | --- | --- |
| arm64-debug | kv5kt6vk | cbd564f42985 | f16d8c7d0b29 |
| x64-debug | 8kroka4n | f08e83356179 | 0af41c1ee759 |
| riscv64-debug | 0u_m8_mr | d78a33c21a12 | 0897767a38e6 |

The 15 x64 PVH scenarios passed in `build/x64-debug/pvh-initrd/1798577901344315500/results.json`.
Set-ID binaries, managed-session policy, current-source physical acceptance and Linux comparisons remain open.

### 3.123 Anonymous mapping permissions (2026-12-30)

The [slot 62 implementation](docs/adr/0050-change-anonymous-mapping-permissions.md) supports
private and shared anonymous mappings. Read-only native aliases retain their ceiling across fork,
handle closure and splits. `PROT_NONE` retains resident frames. Writable restoration preserves
copy-on-write on private frames and shared writes on shared frames. Holes, a failed first or
second split allocation and permission violations must leave the range unchanged.

The original `arm64-debug` stub returned `ENOSYS` in report `1798578510917517520`.
The new `users.vm/access_permissions`, `users.ipc/memory_object` and `users.libc/static_runtime`
checks all failed there. The first implementation passed 150 focused cases on each Debug
architecture, with different source snapshots during integration. The following reports all
use the same source `85fe97539247` and include the allocation rollback and remote CPU tests.
The focused run selected `mm.tlb_broadcast syscall_contracts mm.permissions users.vm users.ipc users.libc`.
The full run selected all 39 default workloads. Report paths follow §3.119.

| Preset | Focused, 92 passed | Full report | Image | Full cases passed |
| --- | --- | --- | --- | ---: |
| arm64-debug | 1798578689419421918 | 1798578824097423318 | 88cae1599292 | 390 |
| arm64-release | — | 1798578745162041049 | d4cc3b3359b1 | 390 |
| arm64-relwithdebinfo | — | 1798578785294520498 | ced55ffb5ade | 390 |
| x64-debug | 1798578689420504849 | 1798578842729887684 | 7fc4d373655b | 385 |
| x64-release | — | 1798578745165216482 | da3a974d0fe0 | 385 |
| x64-relwithdebinfo | — | 1798578794766639696 | 1a7d351be2d0 | 385 |
| riscv64-debug | 1798578689416591159 | 1798578843010263882 | 384b4b2020bc | 385 |
| riscv64-release | — | 1798578745161935108 | 09e4e102a5cf | 385 |
| riscv64-relwithdebinfo | — | 1798578794234074653 | 9b0fe12807ab | 385 |

Catalog 103, QEMU 11.1.3, four CPUs and 2048 MiB. All reports finalized.
The remote CPU kept its active root across RW, RO, inaccessible and RW transitions, checking
the same frame and contents. The host suite passed 701 tests with one Windows skip and six
deselections. The offline Pi runner now selects 17 suites including BusyBox and system information.
This leaves file mappings, shared-thread teardown, physical Pi 3B+ checks and same-board
Release/Linux comparisons open.

### 3.124 Private page discard and CPU coverage (2026-12-30)

[ADR-0051](docs/adr/0051-discard-private-anonymous-pages.md) adds explicit private page
discard at slot 67. The ARM64 Debug client first failed to compile because the static
profile hid the declaration and constants. After enabling the public interface,
report `1798579884310842184` reproduced failures in `private_cow` and `static_runtime`
against the stub. The kernel now validates the full range before releasing resident
frames, including retained inaccessible pages. Tests cover holes, sharing, COW and refault.

Catalog 104, source `8475546a1469`, QEMU 11.1.3, four CPUs and 2048 MiB. Report paths
follow §3.119. All three reports finalized with 221 passes each across `users.vm`,
`users.libc`, `mm.transactions`, `mm.permissions`, `mm.lifetime`, `mm.tlb_broadcast`,
`syscall_contracts`, `scheduler`, `users.timers`, `users.signals`, `vfs`, `vfs.smp`,
`users` and `users.ipc`. This includes fork from an alternate-stack signal handler,
two synchronous timer cancellers, flagged pipe publication and sparse FD cleanup.

| Preset | Focused report | Image | Fixture |
| --- | --- | --- | --- |
| arm64-debug | 1798579925713158488 | 7a71ffe29481 | cf1b17e62efc |
| x64-debug | 1798579925713804965 | 6e273a8264d5 | 379c56732c94 |
| riscv64-debug | 1798579925720908469 | 172befbce7dd | b6e1a616c8d7 |

On `riscv64-debug`, CTest repeated `moss-functional-vfs` in 1.60, 1.57 and 1.57 seconds
and `moss-functional-vfs.smp` in 1.21, 1.20 and 1.21 seconds with the unchanged five-second
limit. These retries leave the original §3.122 timeout attribution open.

Catalog 103 used source `ebf735d1ba3b` and the §3.123 Debug images. On `riscv64-debug`,
Sv39 report `1798579162047849329` passed 98 cases with `--cpu rv64,sv48=false`.
SBI timer report `1798579162509169377` passed 50 with `--cpu rv64,sstc=false`.
On `arm64-debug` with one CPU, report `1798579162972939910` passed lifecycle and VM
before failing `users.libc/static_runtime`. Two fixtures selected CPU 1 unconditionally.
The fixed fixtures select CPU 0 only on single-CPU guests. The isolated `users.libc`
retries used source `b01fe562b1fd` and passed both cases in each configuration.

| Preset | Original 1-CPU failure | 1-CPU retry | 4-CPU retry |
| --- | --- | --- | --- |
| arm64-debug | 1798579198199044398 | 1798579333214646692 | 1798579357685756125 |
| x64-debug | 1798579198201878347 | 1798579333215415450 | 1798579357685623474 |
| riscv64-debug | 1798579198201980968 | 1798579333217914526 | 1798579357688761907 |

Automatic reclaim, sustained pressure, physical Pi 3B+ acceptance and same-board
Release/Linux comparisons remain open.

### 3.125 Private file mappings and pipe contention (2026-12-30)

[ADR-0052](docs/adr/0052-map-private-initramfs-files.md) maps readable immutable initramfs
files privately. Only the reserved bytes outlive VFS lookup. The VM owns page faults,
splits and COW. The original `arm64-debug` report `1798580243765439322` failed
`private_cow`, `static_runtime` and `memory_allocation_matrix` before kernel and libc
integration. Both VFS workloads passed in that run.

Catalog 105, source `a27307957478`, QEMU 11.1.3, four CPUs and 2048 MiB. Each Debug preset
passed 72 cases across `users.vm users.libc syscall_contracts vfs vfs.smp`. The focused reports
were `1798580273124038670` on ARM64, `1798580273122802477` on x64 and `1798580273116677513`
on RV64. Checks include allocation rollback, descriptor reuse before first touch, lazy
fork and independent writes, offsets after splits, zero tails and unchanged archive data.
The SMP test runs 128 rounds with two CPUs competing for the final PipeState. It holds
the winning descriptors until the other CPU observes exhaustion, then verifies retry,
payloads, EOF and resource recovery.

All 39 default workloads finalized successfully on each preset, totaling 3,480 cases.
All nine production reports passed 184 steps each. Validation paths follow §3.119.
Production paths are `build/<preset>/production-boot/<run>/guest/results.json`.
Image columns give SHA-256 prefixes for the validation kernel and the production guest.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | 1798580406767618809 | 4df759453366 | 390 | run-9o6_a6yj | af18bb87ca67 | a73503efff27 |
| arm64-release | 1798580316380419774 | 8f8a7b01cf16 | 390 | run-mjfdpny7 | 5ad1313f3c72 | a73503efff27 |
| arm64-relwithdebinfo | 1798580368585783329 | 1310bac74d45 | 390 | run-kwkhjn31 | c59cb1178c57 | a73503efff27 |
| x64-debug | 1798580424955552005 | 264f42ab2d6c | 385 | run-k_8r9qst | 82d25b467863 | 9499d6a5be57 |
| x64-release | 1798580316376077109 | accb61b3741c | 385 | run-l0vahtj3 | 26218d6b499a | 9499d6a5be57 |
| x64-relwithdebinfo | 1798580376386186700 | 72e34b6403f8 | 385 | run-sq4vrq3l | b2f149d5eed6 | 9499d6a5be57 |
| riscv64-debug | 1798580424584529585 | f9ca467fdcf0 | 385 | run-146v0_6g | 2ffdfefbf775 | d4ba323862c2 |
| riscv64-release | 1798580316374875537 | 4ebbe151d453 | 385 | run-g1tm_2ta | c4abd68edd6e | d4ba323862c2 |
| riscv64-relwithdebinfo | 1798580376742984462 | 08573447e663 | 385 | run-v67vhezw | dc62505b735e | d4ba323862c2 |

Single-CPU Debug reports passed 16 cases each across `users.lifecycle users.vm users.libc`
on ARM64 (`1798580535192637526`), x64 (`1798580535189668896`) and RV64
(`1798580535191625346`). ARM64 Debug GICv3 with 16 CPUs passed all 85 cases in
`1798580534726402675` with `users.signals vfs.smp scheduler` added. The host suite passed
701 tests with one Windows skip and six deselections. Mutable mapping, writeback,
longer stress, hardware acceptance and Release/Linux board comparisons remain open.

### 3.126 x64 benchmark clock diagnostics (2026-12-30)

Catalog 106, source `0a65d8450a12`, QEMU 11.1.3. The x64 benchmark now records
the rejection reason and available PIT samples before reporting a failed clock.
The deterministic `timers/contracts` case checks the 16,384 and 60,000 tick boundaries,
the 5% spread limit, one tick above that limit and overflow during scaling.
The separate boot calibration path retains its existing policy.

All three Debug runs passed 86 cases across `timers users.timers users.vm users.libc
syscall_contracts vfs vfs.smp`. Report paths follow §3.119.

| Preset | Report | Image |
| --- | --- | --- |
| arm64-debug | 1798580884747384092 | 41b4e1a7cada |
| x64-debug | 1798580884752710697 | e38dafdbecf4 |
| riscv64-debug | 1798580884748894508 | b11797510f0c |

On `x64-release`, `--benchmark --workload bench.getpid` passed in report
`1798580885211623743`, image `e69507094b25`. Channel 0 recorded 57,585,444,
57,669,150 and 57,669,738 TSC ticks over 16,384 PIT ticks each. The reported median
was 4,199,816,390 Hz. The historical rejection remains unattributed. Independent clock
accuracy, firmware variants and board acceptance remain open.

### 3.127 Synchronous I/O and sparse virtual memory (2026-12-30)

[ADR-0044](docs/adr/0044-bind-io-to-one-address-space.md) binds synchronous `read`, `write`,
`getcwd`, `getdents`, `pipe` and `pipe2` to one retained address space. The VFS copy view
borrows that context for the duration of the call. In `arm64-debug` reports
`1798581625663750881` and `1798581680607441593`, replacing the published process image
and local root after the first byte exposed a split transfer. The strengthened test uses
distinct replacement data for a wrapped pipe write and two-byte read and checks cleanup.

Protection, discard and unmap now walk populated page-table branches. They restart after
each mutation, since the previous leaf table may have been released. The sparse VMA case
checks distant residents, a retained inaccessible page, the exclusive end, permission
restoration, zero refault and frame recovery. x64 calibration uses typed rejection reasons
with the same admission thresholds.

Catalog 107 QEMU reports in `build/<preset>/validation/<id>/results.json` follow.
The first column of runs passed 125 cases per preset at source `cfc2c9ad27b3`. The
second passed 67 per preset at `1e18c64b104a`.

| Preset | I/O report | Image | Sparse VM and timers report | Image |
| --- | --- | --- | --- | --- |
| arm64-debug | 1798581774604454606 | 82361fb01884 | 1798581970837979746 | a211f1c0d3a6 |
| x64-debug | 1798581774604003131 | 73f36a009716 | 1798581970839630272 | 17132f3d06f4 |
| riscv64-debug | 1798581774607810919 | 85121dda9e64 | 1798581970835958925 | 8219eb05592b |

With `--cpu rv64,sv48=false`, the same RV64 image passed 67 cases in
`1798581971297752104`. ARM64 report `1798581971753273499` retained the raw `self.fault`
error and correctly passed the expected-fault workload in both JSON and JUnit.
Shared-thread exec, concurrent frame retirement and the remaining T01–T12 cases stay open.

### 3.128 Ramfs resize and block polling (2026-12-30)

[ADR-0053](docs/adr/0053-resize-mutable-ramfs-files.md) adds `truncate` and `ftruncate`
at Moss slots 54 and 55. Both share the ramfs resize operation with `O_TRUNC`.
Path checks use the working directory and effective credentials. Descriptor access
survives unlink. Regrowth clears newly visible bytes and offsets remain unchanged.
The old dispatcher failed `users.libc/static_runtime` in `arm64-debug` report
`1798582039593979281`. Catalog 108 at `227ce0f38b62` passed 121 focused cases per
Debug preset in `1798582105850177556` (ARM64), `1798582105853506550` (x64) and
`1798582105850177086` (RV64).

Catalog 108 at `e716e3ab1e2e` passed 3,480 functional cases and nine production boots.
CTest passed 305 of 306. In `arm64-relwithdebinfo` test 28, `storage.virtio/sector_io`
reported one failed flush and 1,093 successful assertions. Five unchanged retries passed.
The original report lacked the device error. Separately, a compile-time check reproduced
premature timeout when the old poll limit counted advancing ticks. Only consecutive
unchanged readings now count toward the stalled-clock limit. The one-second deadline
remains. Failures include the device error and quarantine state. The original cause is open.

Catalog 109 at source `b5d48d3ee4dd` passed all nine builds with Clang 24 and all
3,480 cases in 39 functional workloads per preset under QEMU 11.1.3. Each production
boot completed 184 steps. Validation paths follow §3.127. Production reports use
`build/<preset>/production-boot/<run>/guest/results.json`. Hashes are SHA-256 prefixes.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | 1798582669589587274 | 3b29abef4c03 | 390 | run-551v9nwr | 97298d616c9a | df71d9ad2967 |
| arm64-release | 1798582589334455117 | 933d8fba3794 | 390 | run-l5eeof7d | d340fec66fd8 | df71d9ad2967 |
| arm64-relwithdebinfo | 1798582629647458576 | ea83ae3f70da | 390 | run-yujnwdvb | 659cf6896132 | df71d9ad2967 |
| x64-debug | 1798582689557019223 | 0e52f05eda08 | 385 | run-ex4urq66 | f37fb8ab41a4 | 661a98cc1bc6 |
| x64-release | 1798582589334343086 | 5261f2ec236b | 385 | run-znrcef6l | a729229a2bbb | 661a98cc1bc6 |
| x64-relwithdebinfo | 1798582640437709686 | 08a90e55d551 | 385 | run-3gvo45gr | 84bc0dbb1b11 | 661a98cc1bc6 |
| riscv64-debug | 1798582687708468515 | 378df1520eac | 385 | run-garfk8ye | 49473200cfa2 | 7f5347bb3650 |
| riscv64-release | 1798582589334629809 | 10d17b93ff2a | 385 | run-96uypb13 | 13dfaede88a2 | 7f5347bb3650 |
| riscv64-relwithdebinfo | 1798582639176794992 | b5dccd80c70b | 385 | run-276cv7wn | 9a68e3ac1617 | 7f5347bb3650 |

CTest 4.4.3 passed 34/34 per preset, invoked one index at a time with separate output
directories for 1–33 and the standard supervisor reset for 34. All 297 validation
reports matched their preset's source, image and fixture hashes. Ten additional
`arm64-relwithdebinfo` runs of index 28 passed independently.

Host pytest with `dtc` passed 703 tests, skipped one Windows case and deselected six.
Ruff and formatting passed. Each Debug lint run checked 146 indexed translation units
and clang-tidy 24 checked the five new units separately. The per-preset databases omit
other architectures, coverage sources and `scripts/rpi_perf.c`. Physical Pi 3B+ runs,
same-board Release/Linux comparisons, named shared memory, durable storage and
power-loss recovery remain open.

### 3.129 Named shared memory and short writes (2026-12-30)

[ADR-0054](docs/adr/0054-share-ramfs-pages-with-mappings.md) adds a volatile
`/dev/shm` ramfs mount with sticky-directory checks. The static mlibc wrappers use
ordinary file descriptors. Anonymous mappings, mutable shared files and native Memory
Objects retain the same MM frame storage type. The native capability wrapper controls
handle rights. The [workloads](docs/kernel-validation-usage.md#named-shared-memory-and-shared-ramfs-mappings)
exercise allocation rollback, offset views, coherent I/O, descriptor ceilings, fork,
partial unmap, unlink, name reuse, executable snapshots and frame retirement.

At source `beed2c3e7756`, eleven focused workloads passed 184 cases per Debug preset
in reports `1798583407777982586` (ARM64), `1798583407777958885` (x64) and
`1798583407782025112` (RV64). A new real allocation-fault test then exposed an
overwrite outside the reported prefix in both storage forms. ARM64 report
`1798583544477739449` failed `users.uaccess/partial_write` with mask `0x101000`.
The [fix](src/vfs/LESSONS.md#keep-short-writes-from-clearing-existing-bytes)
commits only copied bytes. At `39a65833a1fc`, ARM64 `1798583594766418877` and x64
`1798583594765036912` passed. RV64 `1798583594776735974` timed out during parallel
builds. The unchanged isolated retry `1798583617308817814` passed.

The final test prepares both files first and exhausts memory once for both files and the
pipe. All 12 cases passed with the original deadline on ARM64 `1798583679796275703`,
x64 `1798583679797320385` and RV64 `1798583679797488147`. The earlier timeout remains
recorded separately.

Catalog 110, source `c39aa54e6596`, Clang 24 and QEMU 11.1.3. All nine builds passed.
All 39 workloads per preset passed for a total of 3,480 functional cases. Each production
boot passed 184 steps. Report paths, hash prefixes and CTest invocation follow §3.128.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | 1798583777946468535 | c0c92d5c7f7b | 390 | run-n69e2qbm | c5bcfb7c4af3 | c5ef68e8a563 |
| arm64-release | 1798583696098275312 | 96c45877162a | 390 | run-c_0dro3i | ec979196da85 | c5ef68e8a563 |
| arm64-relwithdebinfo | 1798583738239721851 | 07f17b681e78 | 390 | run-_s70rbfu | 786b0f8da02d | c5ef68e8a563 |
| x64-debug | 1798583797339606578 | 720504796da8 | 385 | run-fse5fxew | f44efeb388f1 | 812e045c46b6 |
| x64-release | 1798583696100048792 | dbf4f9d17ea5 | 385 | run-kfs0f2hg | af57c9e3f705 | 812e045c46b6 |
| x64-relwithdebinfo | 1798583748310522777 | 0bf3207c55f4 | 385 | run-estseuxu | 97a86682d618 | 812e045c46b6 |
| riscv64-debug | 1798583796065786980 | 4ceb29d2bc38 | 385 | run-e6ad1ler | 33def274cfbd | 0ade661c40db |
| riscv64-release | 1798583696100714159 | 51c5bde585db | 385 | run-ba911do1 | 8fd62218d9bf | 0ade661c40db |
| riscv64-relwithdebinfo | 1798583747504571915 | addd857c2ac2 | 385 | run-2r9poa69 | cc7e0b268f8d | 0ade661c40db |

All 306 CTest invocations passed, including nine supervisor resets. Each of the other
297 reports matched its full run's source, image and fixture hashes. Host pytest passed
703 tests with one Windows skip and six deselections. Ruff, formatting and three Debug
lint runs passed. Each lint database covered 146 indexed units with the gaps in §3.128.
The six new units passed clang-tidy 24 using the project's existing header filter.
A direct ARM64 invocation without that filter had flagged vendored `fdt_header_size_`.

Size changes with live mappings return `EBUSY`. Mutable private mappings, coordinated EOF
invalidation, swap, durable writeback, Pi 3B+ acceptance and same-board measurements
remain open.

### 3.130 Mount enumeration and private file snapshots (2026-12-30)

ARM64 Debug report `1798584360361823314` failed `users.libc/static_runtime` with mask
`0x8600`. Opening `/dev/shm` succeeded but listing `/dev` omitted it. The
[VFS regression](src/vfs/LESSONS.md#enumerate-mount-points-alongside-ordinary-directory-entries)
now checks separate mount cookies, failed copyout, retry through a duplicate descriptor
and stable EOF. Ordinary entries hidden by mounts are skipped. Catalog 111 at
`a085d05589ee` passed 66 focused cases per Debug preset in ARM64 `1798584642852021894`,
x64 `1798584642858779566` and RV64 `1798584642854282538`.

[ADR-0055](docs/adr/0055-snapshot-private-ramfs-mappings.md) extends private mapping to
readable mutable ramfs files. The VFS captures only the selected bytes up to EOF. Fork
and split fragments retain the original snapshot. The [VM regression](src/userspace/validation/vm.c)
checks both ordinary and shared-page file storage, descriptor reuse, truncation, unlink,
a nonzero offset, private writes and delayed faults. A private mapping does not prevent
resize. A surviving fragment retains its full captured range. Synchronization with
concurrent stores through shared mappings remains the application's responsibility.

Catalog 112 at `9df7b2f57b99` passed 175 focused cases per Debug preset in ARM64
`1798584894523040305`, x64 `1798584894525639993` and RV64 `1798584894526308980`.
Additional checks cover shared subview clone rollback under memory pressure,
one-shot timer cancellation during synchronous retirement and fork within a signal
handler. The handler test distinguishes x64 live x87 and MXCSR values from interrupted
state and RV64 live `tp` from its interrupted value.

### 3.131 Scheduler fixture isolation and integrated matrix (2026-12-30)

Catalog 112 at `ca0982ebcc82` passed 3,480 functional cases and nine production boots.
CTest passed 305/306. The `x64-debug` guest exited during test 18,
`scheduler/load_balancer_contracts`, with `missing_completion` and no live guest
available for diagnostics. Ten unchanged retries passed. Full report
`1798585109690768670` used image `606589a355ea`.

A separate check on `x64-debug` failed in report `1798585234232660898` because the
fixture published its local scheduler and balancer globally. The
[isolated fixture](src/test/LESSONS.md#keep-synthetic-runqueues-local-to-scheduler-validation)
now keeps the live pointers intact. The original guest exit remains unattributed.
All 32 scheduler cases passed in ARM64 Debug `1798585283394613038`, x64 Debug
`1798585283395674398` and RV64 Debug `1798585283396973130`. Twenty more runs of
`x64-debug` CTest 18 passed.

Catalog 113 at `4d5010050a0b`, Clang 24, QEMU 11.1.3. All nine builds passed.
Each preset passed 39 functional workloads, totaling 3,480 cases. Each production boot
completed 184 steps. Report locations, hashes and per-index CTest commands follow §3.128.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | 1798585387206951406 | c577dc4789d4 | 390 | run-ialsxcku | d6adb4b876c4 | c5ef68e8a563 |
| arm64-release | 1798585305802894492 | 08b5e821b218 | 390 | run-ck1fsgsc | 4fbc8085784b | c5ef68e8a563 |
| arm64-relwithdebinfo | 1798585347393195196 | 5f7e5e4840b8 | 390 | run-e5fbcrhh | c2862921e7ea | c5ef68e8a563 |
| x64-debug | 1798585407978782897 | 676c3eb4f67a | 385 | run-sgsoz78j | a808cc4673ff | 812e045c46b6 |
| x64-release | 1798585305808278465 | cb3f1999e46c | 385 | run-5_rlx3j5 | 06b106de4c5d | 812e045c46b6 |
| x64-relwithdebinfo | 1798585357951537571 | 6d1ab508eeec | 385 | run-8b1o6bzm | 5629081367f7 | 812e045c46b6 |
| riscv64-debug | 1798585408334450824 | 4e59a937b4e5 | 385 | run-927b9z8u | 459c6b1bb10b | 0ade661c40db |
| riscv64-release | 1798585305802876782 | 2228b1e334d0 | 385 | run-celw5_qp | dc62f5022fd9 | 0ade661c40db |
| riscv64-relwithdebinfo | 1798585357038023685 | d4c96136250e | 385 | run-8qsxcmm7 | dbbe8987d009 | 0ade661c40db |

CTest passed 34/34 per preset. The 297 validation reports matched the full source,
image and fixture hashes. Nine supervisor resets passed. Host pytest passed 703 tests
with one Windows skip and six deselections. Ruff and formatting passed. Debug lint
checked 146 indexed translation units per architecture with the omissions in §3.128.
The six new translation units passed the same clang-tidy configuration in catalog 112.
Physical Pi 3B+ validation, sustained concurrency, full extended register coverage and
same-board Release/Linux comparisons remain open.

### 3.132 Ordinary process groups and sessions (2026-12-30)

[ADR-0056](docs/adr/0056-control-ordinary-process-groups-in-the-kernel.md) adds `setpgid` at slot 188.
Slot 26 remains the zero-argument `setpgrp`. Ordinary fork publishes the inherited group and session
with the child. Successful exec ends parent-directed group changes with `EACCES`. A failed exec
preserves them. Group membership survives a leader's departure. Session creation checks all members.

After exposing the previous handler, ARM64 Debug `red114kernel` (source `cb3ddc1f0028`, image
`aee5665e6337`) failed `syscall_contracts/edge_paths` on invalid IDs, admission and repeated
`setsid`. `red114usr` (source `8ac97f320ed3`, image `56f50770c882`) failed
`users.signals/group_signal_wait` and `users.libc/static_runtime`. The first fix exposed an
obsolete slot 26 success expectation after session creation on all three Debug builds.
`process_paths` now checks success before `setsid` and `EPERM` afterwards.

Catalog 114 at `c76566c81206`, Clang 24 and QEMU 11.1.3. All nine builds passed. Each Debug preset
passed 108 cases across `syscall_contracts`, `users.signals`, `users.libc` and `users.exec`.
Full runs passed 39 workloads per preset and 3,480 cases overall. Each production boot passed
184 steps, including the managed group checks. Reports use the §3.128 commands with
`--output "$archive/$preset/$report"` for functional runs. The archive is `moss-validation114.bmQRhcZu`.
The two red reports are under `<name>/arm64-debug/results.json` in that archive.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full114-1798586261448454781 | 6127d9392515 | 390 | run-82p28bap | cb0c37cccfba | a7d3d8cb3e68 |
| arm64-release | full114-1798586181782734909 | c0b4d5597e8b | 390 | run-3y9c2ms9 | f9d5e7ca76fc | a7d3d8cb3e68 |
| arm64-relwithdebinfo | full114-1798586221893656842 | 3a112dd474f8 | 390 | run-vptrrojn | e59be9434fc3 | a7d3d8cb3e68 |
| x64-debug | full114-1798586282036191970 | 60fff4c65a88 | 385 | run-emapjnze | cb63acf9885e | 768fabca0796 |
| x64-release | full114-1798586181784266795 | 5b77be35e8cc | 385 | run-8x_6y0qo | 3021b711ff7d | 768fabca0796 |
| x64-relwithdebinfo | full114-1798586232350147413 | 9b49f958fd9f | 385 | run-ldchrokf | 9431335fa3fe | 768fabca0796 |
| riscv64-debug | full114-1798586281484945057 | 67aeaa63bb74 | 385 | run-o3numwc1 | baf4ee336ff1 | e4148f36223d |
| riscv64-release | full114-1798586181782768190 | 3bb26ba7495a | 385 | run-oi4c7a82 | be29b46ec125 | e4148f36223d |
| riscv64-relwithdebinfo | full114-1798586230962129302 | cfd50f78e0f2 | 385 | run-9ctycfrc | b940faf36a86 | e4148f36223d |

CTest passed 305/306 on the first run. The 296 completed validation reports matched the full source,
image and fixture hashes. All nine supervisor resets passed. In archive `moss-ctest114.HP2LrnrH`,
`riscv64-debug/23` timed out at 5.07 s. The guest emitted all ten `users.timers` passes and its
completion record. The host left an unfinalized report with no guests. Ten isolated reruns with
`uv run ctest --preset riscv64-debug-test -I 23,23 --no-tests=error --output-on-failure` and separate
output directories `retry23-1` through `retry23-10` took 3.13–3.29 s and passed with identical hashes.
Keep the original timeout open.

Host pytest passed 703 tests with one Windows skip and six deselections. Ruff, formatting and
146 indexed Debug lint units per architecture passed. The six additional translation units passed
Clang 24 clang-tidy on each architecture. Managed exec notification, terminal job control, sustained
reparenting, Pi 3B+ acceptance and same-board Release/Linux comparisons remain open.

### 3.133 Managed group admission after exec (2026-12-30)

[ADR-0057](docs/adr/0057-observe-committed-exec-through-domain-inspection.md) lets the Process Service
check the kernel's committed exec flag on the actual child domain. Slot 189 requires `DOMAIN_INSPECT`.
The managed protocol maps an executed child to `EACCES`. A failed exec retains the parent's permission
to move the child. The new image can still change its own group.

With the old service, ARM64 Debug production run `run-pb74ghan` (kernel `fb5b077aa2e2`, initramfs
`7b8ca42f8a73`) stopped after 16 steps with `MOSS_PROCESS_ERROR group`. The same kernel passed with
the updated service. The [production probe](src/userspace/moss_process.c) synchronizes the two exec
outcomes and checks both parent and child operations. The [kernel case](src/test/validation/core_syscall.cpp)
checks fresh and committed domains, an observe-only duplicate and a closed handle.

Catalog 115 at `993f9869b729`, Clang 24 and QEMU 11.1.3. All nine builds passed. Every preset passed
39 functional workloads and 184 production steps. The 3,480 functional cases and all 306 first-run CTest
invocations passed. The 297 validation reports matched full source, image and fixture hashes.
All nine supervisor resets passed. The earlier §3.132 RV64 timer timeout remains unexplained.
Archives follow §3.132 under `moss-validation115.BuC9ug1l` and `moss-ctest115.BIUK6du1`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full115-1798586950325151182 | ab7279c67416 | 390 | run-gam3gvi4 | fb5b077aa2e2 | bfa5ee5f0bc0 |
| arm64-release | full115-1798586869801601739 | c537d7c4b2ff | 390 | run-60gotxyg | 8807d277f19b | bfa5ee5f0bc0 |
| arm64-relwithdebinfo | full115-1798586908933698039 | 52f2264569bd | 390 | run-yvwkj5t2 | e0cd9fea3e37 | bfa5ee5f0bc0 |
| x64-debug | full115-1798586971244780646 | 71bd3d06d9e2 | 385 | run-_012zwy2 | 64bc7aa4b0f4 | a1178f923746 |
| x64-release | full115-1798586869802747851 | 5117ca156853 | 385 | run-hp45s4fj | 1a89bb9a1ed1 | a1178f923746 |
| x64-relwithdebinfo | full115-1798586923138115786 | ab840e865a4e | 385 | run-25azvy34 | f4536f0f34cb | a1178f923746 |
| riscv64-debug | full115-1798586969466781299 | 419affc0793b | 385 | run-oz73zexw | 2e9ad646486b | 3a0ccf80b09d |
| riscv64-release | full115-1798586869802559629 | 6e61e5dceff8 | 385 | run-6zdhupwg | ab673e919289 | 3a0ccf80b09d |
| riscv64-relwithdebinfo | full115-1798586921749334399 | 2a2c7c65e801 | 385 | run-04onj37y | 8b2598c56ab5 | 3a0ccf80b09d |

Host pytest passed 703 tests with one Windows skip and six deselections. Ruff, formatting, 146 indexed
Debug lint units and six additional clang-tidy units per architecture passed. Foreground terminal
ownership, concurrent adoption, hardware acceptance and same-board performance remain open.

### 3.134 File mappings beyond EOF (2026-12-30)

[ADR-0058](docs/adr/0058-fault-on-whole-pages-past-end-of-file.md) admits private and shared file
mappings beyond EOF. The final partial page has a zero-filled tail. A permitted access to a whole
page beyond EOF raises `SIGBUS` without allocating a PTE. Access denied by `mprotect` still raises
`SIGSEGV`. Kernel copies stop at the page boundary and preserve their short-copy contracts.
Shared views of empty files retain the resize restriction until the last unmap.

Before changing the kernel, ARM64 Debug `red116` (source `d41b50e89898`, image `d53e05dfd9a8`)
failed `vfs/ramfs_errors`, `syscall_contracts/memory_allocation_matrix` and `users.vm/private_cow`.
`redlibc116` (source `bb91f0aec5d1`, same image) failed `users.libc/static_runtime`. The initial
build needed the qualified ABI termination bridge on all three architectures. Each Debug preset then
passed 132 cases in `eof116` across VFS, syscall, VM, libc, uaccess, signal and MM transaction workloads.
These focused reports use `<label>/<preset>/results.json` in the validation archive.

Catalog 116 at `3f88affb9ba9`, Clang 24 and QEMU 11.1.3. All nine builds passed. Every preset passed
39 functional workloads and 184 production steps. All 3,480 functional cases, 306 CTest invocations
and nine supervisor resets passed. The 297 CTest validation reports matched the full source, image and
fixture hashes. Archives follow §3.132 under `moss-validation116.xcWKCP4X` and `moss-ctest116.lx3cHJiV`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full116-1798587881256701546 | 4031ef756670 | 390 | run-n_4341ug | 404d18560d97 | bfa5ee5f0bc0 |
| arm64-release | full116-1798587802918978801 | 660c97289301 | 390 | run-mx74z3js | d0d306eab75c | bfa5ee5f0bc0 |
| arm64-relwithdebinfo | full116-1798587842051520429 | 6766a4b81072 | 390 | run-omox_zgt | 4c560279f266 | bfa5ee5f0bc0 |
| x64-debug | full116-1798587902346263362 | 74d023e22ceb | 385 | run-r860xxvw | 33cc2a77872a | a1178f923746 |
| x64-release | full116-1798587802918646087 | 493a480a054c | 385 | run-xn6_46zl | 3832028c75d3 | a1178f923746 |
| x64-relwithdebinfo | full116-1798587852920067867 | c384699e8f32 | 385 | run-8bz6l05v | 6eb79fbed2a9 | a1178f923746 |
| riscv64-debug | full116-1798587899924117067 | 124fd8ee01fb | 385 | run-g7pep5t1 | 5234bb936589 | 3a0ccf80b09d |
| riscv64-release | full116-1798587802919142213 | d25b1c0c1ada | 385 | run-i5lmv_7a | 45c94c8676d6 | 3a0ccf80b09d |
| riscv64-relwithdebinfo | full116-1798587851593512303 | f01e0a60d29b | 385 | run-2y1ay57n | 0381788c7f6f | 3a0ccf80b09d |

Host pytest passed 703 tests with one Windows skip and six deselections. Ruff, formatting and lint
passed, including the six additional clang-tidy units on all three Debug presets. Live shared resize
still returns `EBUSY`. Coordinated invalidation, physical Pi acceptance and board comparisons remain open.

### 3.135 Live resize within a shared page (2026-12-30)

[ADR-0059](docs/adr/0059-resize-the-final-shared-ramfs-page-in-place.md) keeps the same shared frames
and EOF fault boundary while the length changes within the final page. Truncation clears removed
bytes. Growth clears newly visible bytes even after a mapped store past EOF. Extending writes
clear the gap only after the first successful byte and publish only the copied prefix.

ARM64 Debug `red117` (source `6bfd75ae8a01`) failed `users.vm/partial_unmap` and
`users.libc/static_runtime`. `redcopy117` (source `cf77424ef232`) failed `users.uaccess/partial_write`.
Both used kernel image `4031ef756670` with the earlier blanket resize restriction.

Catalog 117, source `26b0b8453ccb`, Clang 24 and QEMU 11.1.3. All nine builds passed. Each Debug
preset passed 83 cases across `users.uaccess`, `users.vm`, `users.libc`, `syscall_contracts` and `vfs`.
Reports in `moss-validation117.wP6u031k` use `final117/<preset>/results.json`. Each Debug production
boot passed 184 steps. Ruff, formatting and 146 indexed Debug lint units per architecture passed.

| Preset | Validation | Fixture | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- |
| arm64-debug | 8215d871c592 | a3b9afddecb8 | run-a_hu84nb | f2b1a35820ab | bfa5ee5f0bc0 |
| x64-debug | 530020bdcc93 | 277881eb2cc9 | run-_5rw_cpg | f5bdffe91b41 | a1178f923746 |
| riscv64-debug | d6859e2a74d5 | cf729f5d578a | run-ub1ct021 | e882f909c32c | 3a0ccf80b09d |

All nine presets passed 39 functional workloads and 184 production steps each. All 3,480 cases and
306 CTest invocations passed, including nine supervisor resets. The 297 CTest validation reports
matched the full runs' source, image and fixture hashes. The archives follow §3.132 under
`moss-validation117.wP6u031k` and `moss-ctest117.8UL7PgKL`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full117-1798588585054034638 | 8215d871c592 | 390 | run-a_hu84nb | f2b1a35820ab | bfa5ee5f0bc0 |
| arm64-release | full117-1798588505044010774 | afd7bb48f433 | 390 | run-6wadx1if | 7c4e5929e9c3 | bfa5ee5f0bc0 |
| arm64-relwithdebinfo | full117-1798588544156971383 | e15cadf00526 | 390 | run-1ub9yvn2 | 657a79472ddd | bfa5ee5f0bc0 |
| x64-debug | full117-1798588604586432319 | 530020bdcc93 | 385 | run-_5rw_cpg | f5bdffe91b41 | a1178f923746 |
| x64-release | full117-1798588505044640961 | c84380f9d006 | 385 | run-mqvmg_x6 | 9df8f1bed42a | a1178f923746 |
| x64-relwithdebinfo | full117-1798588555344707687 | e3cbecd93555 | 385 | run-req4e_wr | d4b3941a3d99 | a1178f923746 |
| riscv64-debug | full117-1798588602233930462 | d6859e2a74d5 | 385 | run-ub1ct021 | e882f909c32c | 3a0ccf80b09d |
| riscv64-release | full117-1798588505044792552 | 595df5176028 | 385 | run-g2ozr64a | 5d761a63ab70 | 3a0ccf80b09d |
| riscv64-relwithdebinfo | full117-1798588554019754917 | ec90a88ae8da | 385 | run-h52fzeu5 | dc593bf0929c | 3a0ccf80b09d |

Host pytest passed 703 tests with one Windows skip and six deselections. The six additional
translation units passed clang-tidy on all three Debug presets.

Changing the shared page count still returns `EBUSY`. Coordinated invalidation, hardware acceptance
and same-board performance comparisons remain open.

### 3.136 Clone rollback with a waiting unmap (2026-12-30)

In `mm.concurrent/fork_unmap`, CPU 1 contends for the VM lock before CPU 0 clones with one
free page. The allocation fails with `OutOfMemory`. The fixture checks the original PTE, frame
reference, contents, child root and free page count before releasing pressure. CPU 0 retries
on the same roots, then CPU 1 unmaps the parent. The child retains the original data under COW.

Catalog 118, source `ca2c6eef3b46`, Clang 24 and QEMU 11.1.3. All nine builds and 54 focused cases
passed. Reports are in `moss-validation118.Dsakqps7/fork118/<preset>/results.json`. The 161 host
protocol tests, formatting, Ruff on both changed scripts and 146 Debug lint units per architecture
passed. The fixture uses inactive roots. Active hardware roots and physical Pi acceptance remain open.

| Preset | Validation | Fixture | Passed fork_unmap assertions |
| --- | --- | --- | --- |
| arm64-debug | aa3ea8f541c6 | a3b9afddecb8 | 528 |
| arm64-release | c4dd33f05a55 | 30498792daa3 | 530 |
| arm64-relwithdebinfo | 0405c2a3444a | 2b6d4a282816 | 528 |
| x64-debug | 0e2aeb12bdb3 | 277881eb2cc9 | 531 |
| x64-release | c204ba256bc3 | 511994033554 | 530 |
| x64-relwithdebinfo | 3c2f260b54e6 | 1a26fe8a8b3c | 531 |
| riscv64-debug | 604640a5b6aa | cf729f5d578a | 532 |
| riscv64-release | 35bf7cabb332 | 7940ce10b177 | 533 |
| riscv64-relwithdebinfo | 22102ff1446a | 9196d77fe608 | 532 |

### 3.137 Clone rollback with the parent active on CPU 1 (2026-12-30)

`mm.concurrent/active_fork_unmap` repeats §3.136 after CPU 1 installs the parent page tables
and reads the resident byte. CPU 1 keeps interrupts masked while it waits for the VM lock,
unmaps the parent page and checks that a raw read fails on the same hardware root.
CPU 0 verifies the child's frame, COW permissions and contents after the unmap.

Catalog 119 initially exceeded the 400 registered cases available in the guest. ARM64 Debug
`active119` and `retry119` (source `f4c85c4b2f7e`, image `181220ce5794`) stopped before ready
with `case_capacity`. Both runs executed zero cases. The other two Debug guests passed.
Increasing the registry to 512 entries kept the overflow check and allowed ARM64 to start.

Source `19d16f634945`, Clang 24 and QEMU 11.1.3. Nine builds and all 63 focused cases passed.
Reports use `moss-validation119.S9jPJEOr/<label>/<preset>/results.json` with `fixed119` for
the final runs. The 161 host protocol tests and 146 Debug lint units per architecture passed.
Other fork publication failures and physical board acceptance remain open.

| Preset | Validation | Fixture | Passed active_fork_unmap assertions |
| --- | --- | --- | --- |
| arm64-debug | 5383bedc3ab7 | a3b9afddecb8 | 529 |
| arm64-release | 794cb5e4d8bf | 30498792daa3 | 531 |
| arm64-relwithdebinfo | 3ebb6acc18a3 | 2b6d4a282816 | 529 |
| x64-debug | cb3dc35fc10d | 277881eb2cc9 | 530 |
| x64-release | 788f644d4992 | 511994033554 | 531 |
| x64-relwithdebinfo | efc7a28807cb | 1a26fe8a8b3c | 531 |
| riscv64-debug | 48d200e078d8 | cf729f5d578a | 532 |
| riscv64-release | 5a4becd466a2 | 7940ce10b177 | 536 |
| riscv64-relwithdebinfo | 6820166e4e03 | 9196d77fe608 | 536 |

### 3.138 Ordinary descriptor readiness (2026-12-30)

[ADR-0060](docs/adr/0060-wait-for-ordinary-descriptor-readiness.md) activates `SYS_POLL` at slot 108.
VFS owns readiness checks for pipes and the console. The kernel takes one request snapshot,
retains the caller's image across waits and writes only the result fields. A generation check
after registration covers notifications during the scan. ARM64 and x64 use receive interrupts.
RV64 rechecks the polled UART at intervals of up to 10 ms before scheduling delay.

ARM64 Debug `red120/arm64-debug/results.json` in `moss-validation120.KKbHjr33` failed
`users.libc/static_runtime` with mask `0xb00` before dispatch was enabled (source `003f1d8c4948`,
image `f854816b9370`). The original host console fixture also lacked the notification bridge.
All 36 fixture cases passed after it checked repeated nonconsuming probes and lock release.

Catalog 120, source `aef10e694ed9`, Clang 24 and QEMU 11.1.3. All nine builds, 3,489 functional
cases and nine production boots passed. Each preset ran 39 functional workloads and 186 production
steps including managed ash `read -t` and interactive `top`. The pipe fixture checks committed writer
sleep before freeing space. Interrupt, timer exhaustion, same-image copyout and invalid inputs
are covered. The console IRQ guest consumes the second injected byte after two successful probes.

All 306 CTest invocations passed, including nine supervisor resets. All 297 validation reports
matched the full runs' source, image and fixture hashes. Archives follow §3.132 under
`moss-validation120.KKbHjr33` and `moss-ctest120.j1dNhMZv`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full120-1798598134449619342 | d9509774b80f | 391 | run-dsw0ltk2 | 0f56921b3277 | 6b114189657d |
| arm64-release | full120-1798598052860341115 | ca3d790d17cc | 391 | run-i0fzrafh | ac2db56aaa94 | 6b114189657d |
| arm64-relwithdebinfo | full120-1798598093874993881 | fcf868c20ca1 | 391 | run-drkjeg8o | 22adeccf68d0 | 6b114189657d |
| x64-debug | full120-1798598152070220409 | e4c95b09f363 | 386 | run-12xoa5yl | 13559694a66e | 1979739dfbcc |
| x64-release | full120-1798598052861170384 | 8bfccdd30f8c | 386 | run-bmdran40 | 19e30603d876 | 1979739dfbcc |
| x64-relwithdebinfo | full120-1798598103928494153 | 415d85ec3042 | 386 | run-hx0awub1 | 3b564f1236e2 | 1979739dfbcc |
| riscv64-debug | full120-1798598150739070854 | e66b24b487f8 | 386 | run-o7lf37mb | 740d13e58939 | 0740d77f2639 |
| riscv64-release | full120-1798598052860200944 | b78dbf3e489b | 386 | run-ml5k0_u_ | 26a2aa567582 | 0740d77f2639 |
| riscv64-relwithdebinfo | full120-1798598102670160919 | d7cb2b618526 | 386 | run-4h4thj2w | 69a44fe09dc4 | 0740d77f2639 |

The first host run passed 688 tests with 22 skips. With the device-tree tools on PATH, pytest
passed 709 tests with one Windows skip and six deselections. Ruff, formatting and all 153 Debug
lint units per architecture passed after the ABI module took sole ownership of the C record.
Atomic signal-mask changes for `ppoll`, physical Pi acceptance and board comparisons remain open.

### 3.139 Temporary signal masks and descriptor sets (2026-12-30)

[ADR-0061](docs/adr/0061-share-poll-waits-with-atomic-signal-masks.md) adds `SYS_PPOLL` at slot 190.
The mlibc `ppoll`, `select` and `pselect` adapters use the same wait as `poll`. A handler runs under
the temporary mask and saves the original mask for sigreturn. If the interrupting signal disappears,
the common return path restores the original mask and checks newly eligible pending signals.

Two ARM64 Debug failures in `moss-validation121.1chhZMkx` are retained under
`<label>/arm64-debug/results.json`. `withdraw121` (source `6385b046e63b`, image `d933d7af680d`)
failed `syscall_contracts/kernel_entry_edges` before the second pending check. `except121`
(source `9776c5a026b9`, image `402b80fa3d68`) failed `users.libc/static_runtime` with mask
`0x3200`. An exception-only wait at EOF ended early until the kernel filtered hangups before
deciding whether to return.

Catalog 121, source `a86c1ad858f3`, Clang 24 and QEMU 11.1.3. The `final121` reports passed
102 focused cases per Debug architecture. All nine builds, 3,489 functional cases and nine
production boots passed, covering 39 workloads and 186 production steps per preset.
All 306 CTest invocations passed. The 297 validation reports matched the full runs' source,
image and fixture hashes. Nine supervisor resets passed. Archives follow §3.132 under
`moss-validation121.1chhZMkx` and `moss-ctest121.y5En3574`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full121-1798599134187320315 | 5886ade87121 | 391 | run-8ofov296 | 6c11bcc3fff0 | 93fb9156bf2b |
| arm64-release | full121-1798599055183596125 | f484b805dd76 | 391 | run-vahff9x7 | d82ca3c10a2a | 93fb9156bf2b |
| arm64-relwithdebinfo | full121-1798599094720954409 | 073e3d7a5cf6 | 391 | run-rmd5c7h0 | 7de2c3d75142 | 93fb9156bf2b |
| x64-debug | full121-1798599153549748709 | 2a8133774321 | 386 | run-q5rgxq9x | d03ac624cdf1 | f6de4cdf57cf |
| x64-release | full121-1798599055183099840 | e957a441d9d7 | 386 | run-til4blji | cc53304474e4 | f6de4cdf57cf |
| x64-relwithdebinfo | full121-1798599105422700930 | fbc8a8b0ccc1 | 386 | run-xvr7gpo0 | ed16ce1761d7 | f6de4cdf57cf |
| riscv64-debug | full121-1798599152080574570 | cd44353e6758 | 386 | run-yfdepflk | 8f30c8ab39fa | fe7b135942b8 |
| riscv64-release | full121-1798599055184047330 | a73fabe5a474 | 386 | run-bdd1onx9 | 45e1b9a8c2a8 | fe7b135942b8 |
| riscv64-relwithdebinfo | full121-1798599104199026905 | 8f2867866264 | 386 | run-j8mxgew3 | df7b634c8ccb | fe7b135942b8 |

Host pytest passed 709 tests with one Windows-only skip and six deselections. Ruff, formatting
and Debug lint passed on all three targets. Signal masks cover signals 1–31 and the kernel
descriptor table has 256 slots. Board acceptance and unrelated-wakeup costs remain open.

### 3.140 Pending signals and interruptible waits (2026-12-30)

[ADR-0062](docs/adr/0062-reuse-signal-waits-and-inspect-pending-signals.md) adds `SYS_SIGPENDING`
at slot 191. The caller can inspect blocked pending signals without draining them. Unblocked,
uncatchable and reserved bits are excluded. The signal cases cover coalescing, discard on
`SIG_IGN`, handler delivery and mask restoration. Public `pause` and `sigsuspend` share the
empty descriptor wait and return `EINTR` even with `SA_RESTART`.

Catalog 122, Clang 24 and QEMU 11.1.3. After correcting two test lint findings, source
`7bf340c29cc3` passed 102 cases per Debug ISA under `clean122` and 3,489 functional cases
across all nine presets under `redo122`. The unchanged production images passed all 186
steps per preset. Archives follow §3.132 under `moss-validation122.q1IMJw1d` and
`moss-ctest122.bgX4aAs4`. Host pytest passed 709 tests with one skip and six deselections.
Ruff, formatting and changed-file lint passed on all three Debug targets.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | redo122-1798600116188995862 | 47dcdc56dda9 | 391 | run-79rczpga | 135d323df14f | a259941ac197 |
| arm64-release | redo122-1798600033676744589 | abc9068f6ea6 | 391 | run-svq4kf2l | bd0f782602ce | a259941ac197 |
| arm64-relwithdebinfo | redo122-1798600074698668033 | 2984473be1c3 | 391 | run-ntpuc6wp | ceaf922cf0d7 | a259941ac197 |
| x64-debug | redo122-1798600134595129903 | 3195dc88055c | 386 | run-dgqb45zc | 0f880d605b9a | 08a885ff4bfd |
| x64-release | redo122-1798600033677229375 | 9dbd002d8907 | 386 | run-5a2l5swz | 732b4973afa1 | 08a885ff4bfd |
| x64-relwithdebinfo | redo122-1798600084883527241 | efc5b83174cf | 386 | run-dhzytvis | af5e1d0830a5 | 08a885ff4bfd |
| riscv64-debug | redo122-1798600134375439717 | 6d159cb51209 | 386 | run-_in4m9wz | d716dafe6d53 | c4c64339d51c |
| riscv64-release | redo122-1798600033676689679 | 49fdacab8efe | 386 | run-e7jel2fp | 01ca6c3106f0 | c4c64339d51c |
| riscv64-relwithdebinfo | redo122-1798600083846930102 | 3e57f5c9bca6 | 386 | run-s8e65irj | f1a1467f3e7e | c4c64339d51c |

CTest passed 305 of 306 invocations, including all nine supervisor resets. All 297 validation
reports matched the full source, image and fixture hashes. Under `riscv64-relwithdebinfo/29`,
`storage.virtio/sector_io` failed the flush assertion with guest error 7 (`Timeout`) and
`quarantined=false`. Readback succeeded. The three unchanged runs under `29-retry1` through
`29-retry3` passed. The original failure remains open alongside the earlier ARM64 failure.

With the same Release images, `users.lifecycle` passed 10,000 cycles each at 1, 4 and 16 CPUs
on ARM64 and at 4 CPUs on x64 and RV64. All eleven resource counts matched baseline at
all 101 checkpoints per run. See `lifecycle/<preset>-<cpus>/results.json` under the validation
archive. These separate runs used `--iterations 10000 --case-timeout 300 --guest-timeout 360`.
The 30-minute stability gate, historical cycle-28 stall, old RV64 timeout and physical Pi
acceptance remain open.

### 3.141 Live shared file growth and resource pressure (2026-12-30)

[ADR-0063](docs/adr/0063-grow-live-shared-ramfs-mappings.md) lets existing mappings see
new pages after `ftruncate` or an extending write. The VMA retains the MM owner and the
first backing page index. Faults resolve frames under the owner's lock. Growth preserves
resident frames, zeroes holes and publishes only the committed extent. Tests cover empty
files, split and forked views beyond EOF, alias coherence, unchanged private snapshots,
zero or one free frame for two-page growth and release of unused staged pages. Removing
pages with a surviving shared view still returns `EBUSY`.

The ARM64 handler-fork case now checks q0–q31, FPCR and FPSR in both processes.
`users.timers/cancel_in_flight` checks cancellation and reuse while a one-shot callback
is held. In `vfs.smp/shared_references` two CPUs race for the last descriptor over
1,000 cycles. Each cycle checks the winner's flags, rollback when either pipe endpoint
runs out of Files and resource recovery.

An exact-deadline `poll_until` assertion failed the RV64 RelWithDebInfo build before the
virtio driver rechecked readiness on expiry. A second assertion bounds the final probe.
The driver now records the polling phase, elapsed and stalled counts, and the used index
for completion timeouts. Neither historical flush failure can be attributed to this race.

The first expanded `mm.permissions/vma_boundaries` runs failed on all three Debug ISAs
at source `03e52899fdc1`. The fixture removed a pair of adjacent VMAs using a single
range instead of the second VMA's exact bounds. Reports remain under `growth123` for
ARM64 and RV64 and `growth123x` for x64. Remove both before admission checks so overlaps
cannot mask invalid indices. The x64 runner rejected selection of the virt-only disk
workload before boot. Storage ran on the ARM64 and RV64 virt targets.

Catalog 123, source `b2c31f5479f1`, Clang 24 and QEMU 11.1.3. `final123` passed 157 focused
cases each on ARM64 and RV64 Debug and 156 on x64 Debug. All nine builds, 3,489 functional
cases, nine 186-step production boots and 306 CTest invocations passed. All 297 CTest
validation reports matched the full source, image and fixture hashes. All nine supervisor
resets passed. Archives follow §3.132 under `moss-validation123.CtUUIOKu` and
`moss-ctest123.1uUsmD2w`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full123-1798600977028054041 | 761ad4c83292 | 391 | run-eknn6srb | af37c2e5d328 | a259941ac197 |
| arm64-release | full123-1798600896589108694 | 64bc3e392cd0 | 391 | run-4vh5h4t_ | 00cb06598d82 | a259941ac197 |
| arm64-relwithdebinfo | full123-1798600936808181238 | c8d78d960279 | 391 | run-dav3na04 | f73431853a18 | a259941ac197 |
| x64-debug | full123-1798600997307306469 | 520ff3cd1685 | 386 | run-9v4cc3cp | 7ea0998edc85 | 08a885ff4bfd |
| x64-release | full123-1798600896589328746 | ff177360af49 | 386 | run-qiumpuz9 | c742c5757d39 | 08a885ff4bfd |
| x64-relwithdebinfo | full123-1798600947100668803 | ea917072675f | 386 | run-u6hw8p5c | 95ec6dc50e5f | 08a885ff4bfd |
| riscv64-debug | full123-1798600997058774898 | 93cec3321499 | 386 | run-7v51gosn | 24d617bb6579 | c4c64339d51c |
| riscv64-release | full123-1798600896589256956 | ed4e7c87d084 | 386 | run-iezv8fmb | 69f7a953ba07 | c4c64339d51c |
| riscv64-relwithdebinfo | full123-1798600946541894152 | 1366160118b9 | 386 | run-02tixpga | b4f39c903ed5 | c4c64339d51c |

Host pytest passed 710 tests with one Windows skip and six deselections. Ruff, format
and 153 changed or dependent lint units per Debug architecture passed. Coordinated
shrink, reclamation, sustained hardware load and physical Pi acceptance remain open.

### 3.142 Console input and architectural return checks (2026-12-30)

[ADR-0064](docs/adr/0064-control-console-echo-and-input-mode.md) adds atomic console
settings shared across independent opens, duplicates and inherited descriptors.
Static mlibc supports `tcgetattr` and `tcsetattr(TCSANOW)` for echo, canonical editing
and CR-to-LF conversion with eight-bit characters, `VMIN=1` and `VTIME=0`.
The managed ash probe sends one byte after its prompt. It requires silent input, the
correct value and restored echo on the next command. Full line discipline, terminal
session ownership and foreground job control remain open.

The x64 Debug production probe stopped after step 60 on `run-8giy5b6v` and
`run-ldlmtez4`. Timed reads failed before entering poll. The corresponding untimed
reads worked. BusyBox ignored a failed realtime clock read. Enabling its monotonic
clock option changed the initramfs from `0fe0b55f4d32` to `c68ce85cc967` with kernel
`a9f0d925424d` unchanged. `run-mtc_k5f_` passed all 189 steps.

At source `279ece9b1ab4` the x64 Debug `privilege124` image `0b59f7e0b771` failed
`syscall_contracts/kernel_entry_edges`. The test still selected a user frame through CS.
The corrected `fixed124` image `18cd21acda7f` passed. The scheduler now has a test
that carries actual RR expiry through outer unlock to one explicit reschedule.
ARM64 fork tests include TPIDR_EL0 isolation and high bits of both vector lanes.
The signal suite sends a signal after observing a masked sleeper as well as before entry.

Catalog 124, source `aa8c168eac1e`, Clang 24 and QEMU 11.1.3. `final124` passed 166 cases
on each Debug target. All nine builds, 3,489 functional cases and nine 189-step production
boots passed. CTest passed 305 of 306 invocations including all nine supervisor resets.
All 297 validation reports matched the full source, image and fixture hashes. Archives
follow §3.132 under `moss-validation124.15cGUQiX` and `moss-ctest124.hjkhtZbI`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full124-1798602180742725903 | ad3804c5d42f | 391 | run-krfkg83f | 9343e2ddfb6f | d9adfaebd0ad |
| arm64-release | full124-1798602091750939918 | fd009dd13719 | 391 | run-xus8gchs | 2111506e75bf | d9adfaebd0ad |
| arm64-relwithdebinfo | full124-1798602138085842937 | 37e4c90c14a9 | 391 | run-kjltkjmn | 10f88be66706 | d9adfaebd0ad |
| x64-debug | full124-1798602198977980843 | 7edc5ff94b5f | 386 | run-x_k_vr0a | a9f0d925424d | c68ce85cc967 |
| x64-release | full124-1798602091751006679 | cb93bbab524a | 386 | run-7f2pyt3g | 6952014dd899 | c68ce85cc967 |
| x64-relwithdebinfo | full124-1798602147404596171 | 2a36461cfd7e | 386 | run-ayfo3b_0 | 9b7f5c1bc27c | c68ce85cc967 |
| riscv64-debug | full124-1798602198369059608 | bfe6bc08b65e | 386 | run-i59vce23 | ba933b2555cd | e7ca43169594 |
| riscv64-release | full124-1798602091751024919 | 03e931eaba97 | 386 | run-669a365h | f1bb388fdae8 | e7ca43169594 |
| riscv64-relwithdebinfo | full124-1798602146408893003 | 12e2b01b05db | 386 | run-xbrc8t1w | b35afacc0039 | e7ca43169594 |

The failed CTest was ARM64 Release `28/storage.virtio`. Flush reached the completion
deadline after 62,500,001 ticks at 62.5 MHz with zero stalled samples and used index
9 instead of 10. Reset acknowledged. Retries 1 and 3 passed, retry 2 failed again at
62,500,003 ticks. Preserve both failures. Of 40 serial and 45 concurrent traced CTest
runs all passed. QEMU's host `fdatasync` on the writable fixture took 5.925–734.232 ms
across `28-trace*` and `28-repeat*` on ARM64 Release. The `*-parallel*` runs covered
ARM64 Release, ARM64 RelWithDebInfo and RV64 RelWithDebInfo. None establishes the
host latency during the failed runs or physical flush durability.

Host pytest passed 712 tests with one Windows skip and six deselections. Ruff,
formatting and 153 changed or dependent lint units per Debug target passed.
Physical Pi acceptance remains pending.

### 3.143 Core lifecycle stability and application recovery (2026-12-30)

All six four-CPU QEMU runs completed `users.lifecycle --stability` with catalog 124
and source `aa8c168eac1e`. Each report in `moss-validation124.15cGUQiX/stability124/<preset>/results.json`
matched §3.142's full source, validation image, symbols and fixture. The host and guest
each observed at least 1,800 seconds. The host sent the permit only after both its
time and cycle requirements were met.

| Preset | Image | Cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | ad3804c5d42f | 169,600 | 1,697 | 1800.836 | 1800.793 | 1800.010 |
| arm64-release | fd009dd13719 | 431,900 | 4,320 | 1800.353 | 1800.337 | 1800.007 |
| riscv64-debug | bfe6bc08b65e | 119,600 | 1,197 | 1801.005 | 1800.955 | 1800.018 |
| riscv64-release | 03e931eaba97 | 297,400 | 2,975 | 1800.168 | 1800.145 | 1800.005 |
| x64-debug | 7edc5ff94b5f | 158,600 | 1,587 | 1809.703 | 1800.820 | 1800.012 |
| x64-release | cb93bbab524a | 362,000 | 3,621 | 1803.708 | 1800.020 | 1800.005 |

Across 1,539,100 cycles, all 15,397 checkpoints including baselines matched on
heap bytes, free pages, process and thread counts, user and stack pages, descriptors,
file references and VFS inode, dentry and file counts. The reports had a checkpoint
every 100 cycles with strictly advancing guest time.

On the same images, `users.applications` completed 10 and 1,000 full BusyBox workflows
per preset. Reports in `app10x124/<preset>` and `app1000x124/<preset>` recorded three
and 201 checkpoints respectively. All eleven counters returned to baseline and
application counts matched core counts every five cycles. The
[runner guide](docs/kernel-validation-usage.md#core-path-recovery-stability-and-irq-return-probes)
now reflects that cadence and the 60,060-second application stability budget.

These measurements precede the exit changes in §3.144. The separate 10,000-workflow
application stability run, historical cycle-28 stall and RV64 timeout attribution,
and physical Pi acceptance remain open.

### 3.144 Child adoption and exit (2026-12-30)

[ADR-0065](docs/adr/0065-transfer-ordinary-children-on-exit.md) makes the process
manager serialize ordinary child transfer with exit publication. It moves one list
entry at a time, preserves group and session membership and applies PID 1's
SIGCHLD disposition to an adopted zombie. Notifications run outside the job
control lock. Native domains keep their existing capability-based exit path.

In `moss-validation125.C3StPKuj`, ARM64 RelWithDebInfo `adoption125` first caught
a fixture error. An exec child cannot observe PID 1's wait results. With the new
`users.signals/adoption` case in PID 1, `red125` (source `03acd75334a5`, image
`399d844818ae`) failed the adopted-zombie auto-reap assertion. The same suite in
`green125` (source `542507524247`, image `4a4ff6073cdb`) passed all 37 cases.
`race125` added CPU 1 wakeup on the last writer's exit. The catalog 125 case covers both orders for waitable children, one-time status
collection and 16 cross-CPU iterations for each of
`SIG_IGN` and `SA_NOCLDWAIT`. The container probe transfers and discards entries
while a fresh allocation fails.

The `heap125/<preset>` runs passed 150 cases on each RelWithDebInfo architecture.
Coverage includes repeated synchronous timer cancellation with a peer still
waiting, interrupted atomic pipe writes, and distinct x64 x87 rounding modes
across handler fork and signal return. `paircpu125` timed out on
`users.signals/console_multi_reader` on all three targets before reaching adoption.
The second reader requires CPU 2. The runner now rejects two CPUs before launch.
`mincpu125` passed 53 cases per target with three CPUs on the same images.

Catalog 125 used Clang 24 and QEMU 11.1.3. RelWithDebInfo source `cfd8fa8a9e77`
preceded the host CPU check and documentation updates. Debug and Release used
`4118b409c5c8`. All nine builds, 3,498 functional cases and nine 189-step production
boots passed. The report and image columns follow §3.142.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full125-1798604182942083963 | ec66d9fe6ceb | 392 | run-fn_j96ub | 109d3996642b | d9adfaebd0ad |
| arm64-release | full125-1798604164926627453 | bc66124c4011 | 392 | run-_s4fcden | 06f2054bc508 | d9adfaebd0ad |
| arm64-relwithdebinfo | full125-1798603485836768323 | 08513fdf56e5 | 392 | run-sh1dofjd | 05417f183b9a | d9adfaebd0ad |
| x64-debug | full125-1798604182700474479 | 53f255fcc28b | 387 | run-qhnv6lxf | 78d575816a6a | c68ce85cc967 |
| x64-release | full125-1798604164647824224 | ccaff0915a1b | 387 | run-j1kbgx3c | 101b8b706a91 | c68ce85cc967 |
| x64-relwithdebinfo | full125-1798603485840119911 | 8f0fc55923e6 | 387 | run-bzhulxm5 | d9f5cab33e2a | c68ce85cc967 |
| riscv64-debug | full125-1798604495786057539 | 8400573da9d0 | 387 | run-1z8kyl73 | f93c69d0a090 | e7ca43169594 |
| riscv64-release | full125-1798604164762103004 | 12da68c1caed | 387 | run-zv3iko46 | 97a3e8be21e1 | e7ca43169594 |
| riscv64-relwithdebinfo | full125-1798603485836786984 | 87902c953225 | 387 | run-l5tlcl0k | 4693a891bf98 | e7ca43169594 |

`single125/<preset>`, the full runs and `wide125/<preset>` each completed 1,000
`users.lifecycle` cycles on one, four and 16 CPUs respectively. All 27 reports
matched the corresponding full source, image, symbols and fixture. All 297
checkpoints retained the eleven baseline counters. Keep the historical cycle-28
stall and the older RV64 lifecycle timeout open.

CTest 4.4.3 passed 305 of 306 invocations in `moss-ctest125.YiO5nwUk`. The 297
validation reports matched their full-run identities. All nine supervisor resets
passed. RV64 RelWithDebInfo `29/storage.virtio` failed flush after 10,000,000
ticks at 10 MHz, zero stalled samples and used index 9 instead of 10. Reset
acknowledged. The three `29-trace*` retries passed with writable disk
`fdatasync` taking 16.070–24.947 ms. The original host latency is unknown.

Three additional batches repeated all 34 CTest entries on the three RelWithDebInfo
presets concurrently, tracing the storage entries. All 306 invocations passed.
The slowest writable-disk `fdatasync` took 797.700 ms on ARM64 in the first batch.
Archives are `moss-ctest125-tracebatch1.ncb5Q94k`, `moss-ctest125-tracebatch2.X7fYCh92`
and `moss-ctest125-tracebatch3.zKcj7vDZ`. Keep the original failure and deadline.

Host pytest passed 716 tests with one Windows skip and six deselections. Ruff,
formatting and 153 changed or dependent lint units per Debug target passed.
Hardware acceptance and same-board comparisons remain pending.

### 3.145 Stability after the exit changes (2026-12-30)

Catalog 125 repeated both profiles on the Debug and Release images in §3.144
(source `4118b409c5c8`). The reports under `moss-validation125.C3StPKuj` matched
the full source, image, symbols and fixture for each preset. The runner froze
all inputs before subsequent builds.

| Preset | Image | Cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | ec66d9fe6ceb | 164,700 | 1,648 | 1800.817 | 1800.783 | 1800.012 |
| arm64-release | bc66124c4011 | 410,500 | 4,106 | 1800.161 | 1800.154 | 1800.017 |
| riscv64-debug | 8400573da9d0 | 111,000 | 1,111 | 1801.054 | 1800.993 | 1800.005 |
| riscv64-release | 12da68c1caed | 275,800 | 2,759 | 1800.262 | 1800.242 | 1800.018 |
| x64-debug | 53f255fcc28b | 149,300 | 1,494 | 1808.247 | 1800.041 | 1800.012 |
| x64-release | ccaff0915a1b | 329,100 | 3,292 | 1801.524 | 1800.136 | 1800.014 |

The six four-CPU `stability125/<preset>` reports passed both 30-minute requirements.
All 14,410 checkpoints over 1,440,400 cycles retained the eleven baselines from §3.143.
Each `app1000x125/<preset>` run completed 1,000 BusyBox workflows and passed all
201 checkpoints. Neither that profile nor the earlier one ran 10,000 BusyBox
workflows in a single guest. The long runs precede the changes in §3.146.

### 3.146 Adopted stop wakeups and retained status (2026-12-30)

Catalog 126 keeps PID 1's direct child alive while a deeper descendant exits.
The newly adopted child has a pending stop event. Notifying PID 1 through the
normal job-status path wakes its blocked `waitpid(-1, ..., WUNTRACED)`. PID 1
consumes the stop once, resumes the child and collects the exit. Reaping a zombie
now preserves its published status for domain observers. A process that has
no published zombie status receives its final code before becoming terminated.

All reports below use `moss-validation126.hicPxC0L` unless separately named.
ARM64 RelWithDebInfo exposed three distinct failures.

- `falsepass126` still passed after forcing a grandchild to fail its EOF check.
  Automatic reaping hid the failed status. `caught126` rejected the same forced
  failure with two independent success records. Both used kernel `08513fdf56e5`
  with different fixtures. The forced failure was removed. The final case forces
  both exit orders for each disposition and gives the intermediate parent sole
  ownership of the writer before it exits.
- `red126` (source `748371908f0a`, image `86f3e0686a47`) timed out in
  `users.signals/adoption` with the pending stop. The old parent notification
  could not wake PID 1. `scheduler/process_surfaces` also observed a changed
  exit code through a retained process after removal.
- `green126` (source `ccec5890aa5f`, image `7035e4e1da4d`) passed both suites.
  The final `final126` reports passed 140 cases per RelWithDebInfo target.
  `mincpu126` passed all 37 signal cases on each target at three CPUs.

All nine builds used source `8aacfa44a2d5`, Clang 24 and QEMU 11.1.3. All 3,498
functional cases and nine 189-step production boots passed.

| Preset | Full report | Validation | Passed | Production run | Kernel | Initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full126-1798605737543018891 | be2e617272cd | 392 | run-w8vyha67 | 65a62008a1d0 | d9adfaebd0ad |
| arm64-release | full126-1798605611276723593 | 3c000d91fe60 | 392 | run-852zs3yr | 789ae1a787cf | d9adfaebd0ad |
| arm64-relwithdebinfo | full126-1798605471922134717 | 7035e4e1da4d | 392 | run-y9mym6nu | 53bb4e1e8a3d | d9adfaebd0ad |
| x64-debug | full126-1798605737547412832 | 0ac0c6371d42 | 387 | run-xsfupmdx | 55c28c74eaff | c68ce85cc967 |
| x64-release | full126-1798605611276843325 | dc3f42c26f7d | 387 | run-lxf8ql1o | 5e34104bd3ec | c68ce85cc967 |
| x64-relwithdebinfo | full126-1798605471927478839 | fff84db01d27 | 387 | run-1eb55j75 | 91c6a8e1ee08 | c68ce85cc967 |
| riscv64-debug | full126-1798605737547025816 | be5915e6f138 | 387 | run-robd1ozf | eefc6f99717a | e7ca43169594 |
| riscv64-release | full126-1798605611277971951 | 1936736c4ba8 | 387 | run-a4z8ghbw | a0f19cdacbd0 | e7ca43169594 |
| riscv64-relwithdebinfo | full126-1798605471923870837 | b4e90efbe7ec | 387 | run-y0aik0no | 402537cbfcfa | e7ca43169594 |

The 1,000-cycle `users.lifecycle` runs used `single126`, the full reports and
`wide126` for one, four and 16 CPUs. RV64 Debug at 16 CPUs reached 900 cycles at
27.343 guest seconds and hit the unchanged 30-second case limit. The identical
image finished in 28.473 host seconds in `wide126retry1` and 14.918 seconds in
`wide126serial`. With the first successful retry, all 27 configurations retained
the eleven baseline counters at every checkpoint. The original timeout remains
recorded separately.

CTest 4.4.3 completed 305 of 306 entries successfully in `moss-ctest126.Y5lxe4gU`.
All 297 guest reports passed and matched the full source, image, symbols and
fixture. All nine supervisor resets passed. Preserve two separate RV64 Debug events.

- The first invocation of entry 3 was interrupted before writing a guest report.
  Its log and CTest state are in `3-interrupted.log` and `3-interrupted-ctest`.
  The resumed sequence started at entry 3 and passed that entry.
- Entry 24, `users.libc`, completed both guest cases but exceeded the five-second
  CTest limit at 5.05 seconds. The same happened on `24-retry1` and `24-retry2`.
  `24-retry3` passed in 4.97 seconds. After concurrent guests finished,
  `moss-ctest126-serial.40yuK0tu` passed all 34 entries, including 24 in
  3.52 seconds. No deadline changed. These runs do not isolate a single cause.

Host pytest passed 716 tests with one Windows skip and six deselections. Ruff,
formatting and 153 changed or dependent clang-tidy units on each Debug architecture
passed. The 30-minute results in §3.145 apply to catalog 125. Physical Pi acceptance,
same-board performance, the original cycle-28 stall and storage flush timeouts
remain open.

### 3.147 Core and application stability after adoption (2026-12-30)

The four-CPU runs used the six Debug and Release images from §3.146, catalog 126,
source `8aacfa44a2d5`. The frozen kernel, symbols and validation initramfs in
`moss-validation126.hicPxC0L` matched the corresponding functional reports.
The host case, guest clock and completion permit each reached 1,800 seconds.

| Preset | Image | Core cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | be2e617272cd | 160,900 | 1,610 | 1800.662 | 1800.623 | 1800.017 |
| arm64-release | 3c000d91fe60 | 427,000 | 4,271 | 1800.335 | 1800.307 | 1800.008 |
| riscv64-debug | be5915e6f138 | 107,700 | 1,078 | 1800.280 | 1800.237 | 1800.016 |
| riscv64-release | 1936736c4ba8 | 254,500 | 2,546 | 1800.191 | 1800.149 | 1800.007 |
| x64-debug | 0ac0c6371d42 | 143,100 | 1,432 | 1810.281 | 1800.656 | 1800.002 |
| x64-release | dc3f42c26f7d | 318,100 | 3,182 | 1802.126 | 1800.417 | 1800.012 |

All 14,119 checkpoints across 1,411,300 cycles retained the eleven resource
baselines in §3.143. Only ARM64 Release finished its first `stability126` run.
The other five sessions exited with status 143 and unfinished reports. Their
last checkpoints were ARM64 Debug 63,300, RV64 Debug 19,500, RV64 Release
113,600, x64 Debug 58,400 and x64 Release 133,200 cycles. The table uses
`stability126retry/<preset>` for those five images. The interruptions remain
unattributed. Partial cycles do not contribute to the totals.

| Preset | Image | BusyBox workflows | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | be2e617272cd | 10,005 | 2,002 | 8377.071 | 8375.960 | 8373.498 |
| arm64-release | 3c000d91fe60 | 10,005 | 2,002 | 5448.114 | 5447.526 | 5445.782 |
| x64-release | dc3f42c26f7d | 10,005 | 2,002 | 7465.751 | 7459.748 | 7462.579 |

The completed `users.applications --stability` reports retained all eleven
baselines at every fifth workflow, with matching application and core counts.
ARM64 Debug and x64 Release completed in `appsStability126`. ARM64 Release
reached 185 workflows before interruption and completed in `appsStability126retry`.
RV64 Debug stopped at 45 and 4,880, x64 Debug at 7,900 and RV64 Release at
8,070 workflows. In `appsStability126rerun` all three hit the unchanged 30-second
no-progress deadline. RV64 Debug last reported 965 workflows, x64 Debug
1,525 and RV64 Release 1,570. Their reports and QMP captures remain separate
from the successful runs. The earlier RV64 timeout and cycle-28 attribution
remain open.

### 3.148 Firmware tables and the RV64 timer (2026-12-30)

The host checks exercised the catalog 126 artifacts from §3.146 under
`moss-validation126.hicPxC0L/firmware126/<preset>`. The six DTB runs used the
validation images from that table. The x64 checks used the corresponding
production kernels and unmarked initramfs `9eb722da489f`. The production boot
probe in §3.146 adds a self-test marker to its own copy.

| Preset | Report directory | Scenarios |
| --- | --- | ---: |
| arm64-debug | pfa-firmware/1798607810333193628 | 4 |
| arm64-release | pfa-firmware/1798607826840404875 | 4 |
| arm64-relwithdebinfo | pfa-firmware/1798607841991969115 | 4 |
| riscv64-debug | pfa-firmware/1798616119442968120 | 11 |
| riscv64-release | pfa-firmware/1798616148201479342 | 11 |
| riscv64-relwithdebinfo | pfa-firmware/1798616171492064449 | 11 |
| x64-debug | pvh | 16 |
| x64-release | pvh | 16 |
| x64-relwithdebinfo | pvh | 16 |

All 93 scenarios produced their expected outcomes on QEMU 11.1.3. Negative
cases retain the failure reports. The three x64 `memory-map-cross-limit` cases
kept the firmware count and moved the table so the last eight bytes were
above 4 GiB. Each produced the specific PVH map error followed by hardware
initialization failure, without a boot-completed marker.

The first RV64 runs (`1798607721629859364`, `1798607756151870411`,
`1798607783175056416` in table order) expected a Moss diagnostic for a missing
`/cpus/timebase-frequency`. Instead OpenSBI 1.8.1 stopped before kernel entry
with timer error `-1006`. The reruns checked that exact firmware failure separately.
A zero frequency reached Moss and failed hardware initialization on all three
images. Neither input produced a ready event. The host parser also reported
zero for both mutations of the 24 MHz fixture. Missing-property handling after
firmware handoff, absolute clock accuracy and board behavior remain open.

### 3.149 Received Replies, x64 register state and runner cancellation (2026-12-30)

Catalog 127 extends `users.ipc` to 24 cases. In `received_reply_exit` a backend
exits after installing a delegated Reply and the nested call's Reply. Keeping
both receive endpoints open isolates Reply teardown. Both calls failed with
`EPIPE`, the transferred handle returned `EBADF`, both queues were empty and a
second handoff through the same endpoints completed. The host tail regression
failed against the former catalog and passed after adding the new case.

On x64, `users.signals/inheritance` now verifies two lanes of each XMM0–XMM15
register plus x87 data and control and MXCSR. Parent and child both saw the
handler pattern across fork and the interrupted pattern after signal return.
AVX and delivery of the explicit SIMD exception remain separate.

Five host cancellation tests failed before the runner change and passed after it.
Signals now request cancellation through guest teardown and report publication.
Interrupting `wait()` previously could misclassify a started guest as skipped.
A repeated signal during finalization could leave an empty report. The real
`cancel127/<preset>` probes interrupted the runner for ARM64 Debug with SIGINT
and x64 and RV64 Debug with SIGTERM. All three preserved the first three
checkpoints, reaped the guest, finalized JSON, recorded a JUnit error and
exited nonzero. The probes do not establish why the sessions in §3.147 ended.

All nine builds used source `4a56db47f35b`, Clang 24 and QEMU 11.1.3.
`moss-validation127.Oi95JiuA` contains the full reports, three Debug
`focused127` runs and cancellation probes.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full127-1798616564279558895 | 6244a084f353 | 393 | run-8s023xxw | 65a62008a1d0 | d9adfaebd0ad |
| arm64-release | full127-1798616343688025801 | c3283b48084d | 393 | run-7byz3n9t | 789ae1a787cf | d9adfaebd0ad |
| arm64-relwithdebinfo | full127-1798616454369824141 | 46ea05869f4f | 393 | run-mapzer8p | 53bb4e1e8a3d | d9adfaebd0ad |
| x64-debug | full127-1798616564281113184 | 65ee5e68492b | 388 | run-ec2taxyo | 55c28c74eaff | c68ce85cc967 |
| x64-release | full127-1798616343687349743 | 216c1bfb8f3e | 388 | run-pq3lqqq3 | 5e34104bd3ec | c68ce85cc967 |
| x64-relwithdebinfo | full127-1798616454372204810 | 31a8986737e9 | 388 | run-u_eb0y8t | 91c6a8e1ee08 | c68ce85cc967 |
| riscv64-debug | full127-1798616564279470734 | 102eb32378f8 | 388 | run-1c2d9vcq | eefc6f99717a | e7ca43169594 |
| riscv64-release | full127-1798616343687663517 | ef3acdb466ba | 388 | run-pd16ma0o | a0f19cdacbd0 | e7ca43169594 |
| riscv64-relwithdebinfo | full127-1798616454370217566 | c94b8b35667b | 388 | run-yjd30qfu | 402537cbfcfa | e7ca43169594 |

All 3,507 functional cases and all nine 189-step production boots passed.
CTest passed 306/306 in `moss-ctest127.9fxBUnnj`. All 297 guest reports matched
the source, image, fixture and symbols of their functional runs. All nine
supervisor resets passed. Six traced storage runs recorded writable-disk
`fdatasync` times between 8.741 and 60.744 ms. They did not reproduce the
earlier flush failure. Host pytest passed 727 tests with one Windows skip
and six deselections. Physical acceptance remains pending.

### 3.150 Discard unread console input (2026-12-30)

[ADR-0066](docs/adr/0066-discard-unread-console-input.md) implements
`tcflush(fd, TCIFLUSH)` through the native console ioctl. The driver clears
the receive queue and drains the UART under the existing receive lock. It
returns `EAGAIN` if the hardware remains readable after 256 bytes. Output
flushes return `ENOTSUP`. Unknown selectors return `EINVAL`.

Catalog 128 used `moss-validation128.PiscAAl0`. ARM64 RelWithDebInfo
`red128` (source `1eebb1a58627`, image `c358da062b20`) failed
`users.signals/console_multi_reader` and `vfs/devfs_edges` before the VFS
operation was connected. The prior libc probe passed without exercising the
new call. `green128` (source `8130f072571b`, image `7ee7a7edeb19`) passed
those suites and the extended `users.libc` checks. All nine integrated
reports recorded the byte `z` before flushing and `ab` for the two blocked
readers. A rejected ioctl preserved readiness. A successful flush cleared
both poll readiness and the raw input path.

All nine Clang 24 builds recorded source `e64d1dba8484`. QEMU 11.1.3
passed 3,507 functional cases and all nine 189-step production boots.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | --- | --- | --- | --- |
| arm64-debug | full128-1798617925383275268 | 875bf24419fa | 393 | run-5of8prnj | 2289c7e0b5ed | 3348b94d0a77 |
| arm64-release | full128-1798617680513103216 | e33c93005e52 | 393 | run-bdjaczdb | f05487401844 | 3348b94d0a77 |
| arm64-relwithdebinfo | full128-1798617807841431048 | 7ee7a7edeb19 | 393 | run-7pswjt4u | c72b197dc01a | 3348b94d0a77 |
| x64-debug | full128-1798617925383432820 | 138b8b5a1a31 | 388 | run-mcb32a1z | 5a0f52b1d95c | 519cac367c9e |
| x64-release | full128-1798617680512964965 | 448fac5e27e4 | 388 | run-p7rd329c | 7f6efb0a642d | 519cac367c9e |
| x64-relwithdebinfo | full128-1798617807843073598 | 2904fd07463e | 388 | run-6_16_uxn | ffbbfe670a46 | 519cac367c9e |
| riscv64-debug | full128-1798617925383276108 | 44d66e9e5a5d | 388 | run-oow2ts7e | d7e0f9b02670 | 96135071238a |
| riscv64-release | full128-1798617680514834648 | fd0db4642c25 | 388 | run-fvafhxp4 | 15bead0d88ca | 96135071238a |
| riscv64-relwithdebinfo | full128-1798617807841429738 | 90f9085b6527 | 388 | run-nqkju33q | 2a0b26cb344a | 96135071238a |

CTest passed 303/306 under concurrent execution in `moss-ctest128.QCo8QxLq`.
The 294 completed guest reports and nine supervisor resets passed. Three
Debug reports remained unfinished when the outer five-second deadline expired.
The same two presets passed 68/68 under serial execution in
`moss-ctest128-serial.up1zAgd6`. Both attempts used the same source, kernel,
symbols and fixture per preset.

| Preset | Entry | Workload | First timeout s | Serial pass s |
| --- | ---: | --- | ---: | ---: |
| riscv64-debug | 24 | users.libc | 5.12 | 3.57 |
| riscv64-debug | 25 | users.sysinfo | 5.13 | 2.64 |
| x64-debug | 25 | users.sysinfo | 5.10 | 2.24 |

The first host run passed 726 tests and failed the `complete` QMP capture
fixture before it observed the stop command. The isolated case passed and
the unchanged full rerun passed 727 tests with one Windows skip and six
deselections. Ruff, formatting and clang-tidy on 153 changed or dependent
units per Debug architecture passed. The timeouts remain unattributed.
Sustained UART input, output handling and physical board checks remain open.

### 3.151 Architecture variants and x64 SIMD exception delivery (2026-12-30)

All runs used the catalog 128 images from §3.150, QEMU 11.1.3 and four CPUs.
`moss-validation128.PiscAAl0/<profile>/<preset>/results.json` retains the
source, kernel, fixture and symbol hashes. The variants kept the corresponding
functional image and used Debug, Release and RelWithDebInfo on each ISA.

| Profile | Selection | Cases per preset | Outcome |
| --- | --- | ---: | --- |
| gic3 | ARM64 `virt,gic-version=3`, signals, frame and console IRQ | 42 | Passed |
| sbi | RV64 `rv64,sstc=false`, timers, userspace timers and frame | 18 | Passed |
| sv39 | RV64 `rv64,sv48=false`, VM, frame and signals | 54 | Passed |
| simd and tcg-replay | x64 TCG, `users.simd_fault` | 1 per run | Assertion failed twice per preset |
| kvm | x64 KVM, `users.simd_fault`, frame and signals | 42 | Passed |
| kvm-full | x64 KVM, default functional suites | 388 | Passed |

`users.simd_fault/isolation` executes unmasked SSE division of zero by zero.
The parent must reap the exact child with `SIGFPE`. The same assertion passed
with KVM on all three x64 images. TCG failures remain recorded. No guest
assertion or default suite selection changed. The earlier CPU trace in §3.14
belongs to QEMU 11.1.1.

The [validation runner](docs/kernel-validation-usage.md#user-floating-point-state)
now accepts `--kvm` explicitly. It records the accelerator and sets the TCG
cache size to null for KVM measurements. Comparing different accelerators returns
`not_comparable`. New host checks verified the request, recorded command and
report on launch failure. Host pytest passed 730 tests with one Windows skip
and six deselections. The KVM result covers the local virtual x64 CPU and
leaves other extended register combinations and board acceptance open.

### 3.152 Core stability with input flushing (2026-12-30)

All six `stability128/<preset>` runs under `moss-validation128.PiscAAl0`
passed on the first attempt. They used the four-CPU TCG configuration and the
same source, kernel, symbols and fixture as §3.150. All 12,938 checkpoints
across 1,293,200 cycles preserved the eleven resource baselines. Both clocks
and the host completion permit reached 1,800 seconds.

| Preset | Image | Cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | 875bf24419fa | 151,000 | 1,511 | 1800.115 | 1800.050 | 1800.013 |
| arm64-release | e33c93005e52 | 376,900 | 3,770 | 1800.418 | 1800.400 | 1800.012 |
| riscv64-debug | 44d66e9e5a5d | 98,700 | 988 | 1800.772 | 1800.702 | 1800.007 |
| riscv64-release | fd0db4642c25 | 237,900 | 2,380 | 1800.504 | 1800.464 | 1800.018 |
| x64-debug | 138b8b5a1a31 | 130,600 | 1,307 | 1820.930 | 1800.903 | 1800.006 |
| x64-release | 448fac5e27e4 | 298,100 | 2,982 | 1806.317 | 1800.254 | 1800.016 |

These results cover the core workload. The application workload adds a
complete BusyBox workflow per cycle and has its own five-cycle checkpoints.

### 3.153 BusyBox stability with input flushing (2026-12-30)

Catalog 128 used the frozen §3.150 inputs, source `e64d1dba8484`, QEMU 11.1.3
TCG and four CPUs. Reports are in `moss-validation128.PiscAAl0/appsStability128/<preset>`.
Each cycle runs both the core checks and one BusyBox workflow. The 30-second
no-progress timeout and 60,060-second guest budget were unchanged.

RV64 Debug stopped after 490 workflows at the no-progress deadline. GDB
captured CPU 0 in `synchronize_tlb` during a demand fault. The other three
CPUs were idle. The saved mailbox value and CPU 3's machine software interrupt
are consistent with a pending acknowledgment. One snapshot cannot establish
the duration of that wait or the cause of the timeout. The separate
`appsStability128retry1/riscv64-debug` command exited with signal 15 after
3,795 workflows. The next two commands, `appsStability128retry2/riscv64-debug`
and `appsStability128retry3/riscv64-debug`, exited with signal 15 after 255 and
70 workflows. `appsStability128retry4/riscv64-debug` received signal 15 after
7,990 workflows. Its 1,599 checkpoints retained all eleven counter baselines.
The four interrupted runs have serial logs and incomplete reports. On 2026-12-31,
`appsStability128retry5/riscv64-debug/results.json` (`b79a949bf807f44e`)
recorded a finalized pass with `protocol_end`, 899,188 assertions and no unrun
cases. Its kernel, fixture (`ed410d81024b`) and symbols (`5e128e031a2c`) matched
the timed-out run. The fifth retry did not change the deadlines or explain the timeout.

Six completed runs preserved all eleven counters at each of 12,012
checkpoints across 60,030 workflows. Each reached 1,800 seconds on the host,
in the guest and at the completion permit.

| Preset | Image | Workflows | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | 875bf24419fa | 10,005 | 2,002 | 8164.427 | 8163.420 | 8160.884 |
| arm64-release | e33c93005e52 | 10,005 | 2,002 | 5156.603 | 5155.993 | 5154.329 |
| riscv64-debug | 44d66e9e5a5d | 10,005 | 2,002 | 12465.210 | 12463.842 | 12459.267 |
| riscv64-release | fd0db4642c25 | 10,005 | 2,002 | 10119.096 | 10117.694 | 10114.833 |
| x64-debug | 138b8b5a1a31 | 10,005 | 2,002 | 10325.494 | 10248.980 | 10321.335 |
| x64-release | 448fac5e27e4 | 10,005 | 2,002 | 7225.242 | 7156.845 | 7222.204 |

### 3.154 Console output and active COW retry (2026-12-30)

[ADR-0067](docs/adr/0067-drain-console-output-before-changing-mode.md) adds
`tcdrain`, `TCSADRAIN` and `TCSAFLUSH`. The VFS shares the writer queue
across console opens and retains the file while blocked. UART status includes
the shift register. Only a successful drain can commit a deferred mode.
`TCSAFLUSH` also discards pending input. Output discard remains unsupported.

In `moss-validation129.bA7AaEjg`, ARM64 RelWithDebInfo `red129` (source
`8223cd4f6d4f`, image `913e64548573`) failed `vfs/console_write_irqs` and
`users.signals/console_multi_reader` before the kernel operation was present.
The old libc check still passed. `probe129` (source `26196406c98f`, image
`49e78a3c51f2`) passed nine targeted suites with the new libc calls.
Both rejection and drain alone preserved the queued byte. The two input
discard operations cleared readiness separately. Every integrated report
records `7a`, `7a` and then `6162` for the two blocked readers.

Catalog 129 adds `mm.concurrent/active_cow_oom_retry`. Two CPUs keep the same
target root active through allocation failure and a one-page retry. They
observe the private byte while the source retains the original data. Both
restore their roots and the fixture checks page references, free pages and heap
usage. Other tests check descriptor closure during a blocked drain, the last
eligible task after migration, timer redispatch after both cancellers return,
channel reuse after dropping a received Reply and process group syscall slots.

The nine Clang 24 builds recorded source `8ca962861fdc`. QEMU 11.1.3 passed
3,516 default cases and nine 189-step production boots. ARM64 Release
`full129-1798626043279606089` stopped after 31 suites when the command
exited with signal 15. Its unfinished report is separate from the rerun below.
Full reports are under `moss-validation129.bA7AaEjg/<preset>`, production
reports under `build/<preset>/production-boot/<run>/guest`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full129-1798625688747054105 | 8bb6fcb00eb7 | 394 | run-4f1gq0ef | a15ac5bafcd3 | ce8faa71d6de |
| arm64-release | full129-1798626481880122987 | d08ef0236878 | 394 | run-dhdm9jhw | 5d986366a64f | ce8faa71d6de |
| arm64-relwithdebinfo | full129-1798625249066330876 | 49e78a3c51f2 | 394 | run-ci7z8t6t | dc06446e4c8f | ce8faa71d6de |
| riscv64-debug | full129-1798625504044173166 | 23b878f7646e | 389 | run-tk1rjy47 | b59aaaa9c467 | b9d40f825f96 |
| riscv64-release | full129-1798625933166112878 | e32a212382a9 | 389 | run-cu2rvve6 | d187b209a353 | b9d40f825f96 |
| riscv64-relwithdebinfo | full129-1798626681704774786 | 54da77a5f24c | 389 | run-5y52ivkz | 0e4086cbc9d4 | b9d40f825f96 |
| x64-debug | full129-1798625343099600445 | 19e708521420 | 389 | run-lvouvz0_ | c6cbf84371a5 | 1441c352dfd4 |
| x64-release | full129-1798625825181562567 | 3f53af6f9b53 | 389 | run-60qiueak | 70098ed6bbcb | 1441c352dfd4 |
| x64-relwithdebinfo | full129-1798626576986088544 | d005e0b0aebc | 389 | run-3mg0mjhq | 93f17bcf5448 | 1441c352dfd4 |

The same images passed 1,596 additional cases in 39 reports under
`moss-validation129.bA7AaEjg/<profile>/<preset>`. Each ISA used Debug,
Release and RelWithDebInfo.

| Profile | CPUs | Presets | Workloads | Cases per preset |
| --- | ---: | --- | --- | ---: |
| one | 1 | All nine | VFS and static libc | 20 |
| two | 2 | All nine | VFS handoff, VM concurrency, TLB broadcast and scheduler | 48 |
| three | 3 | All nine | Userspace timers and signals | 47 |
| gic3 | 4 | ARM64 GICv3 | VM concurrency, VFS handoff, signals and console IRQ | 47 |
| sv39 | 4 | RV64 Sv39 | VM concurrency, TLB broadcast and userspace VM | 28 |
| sbi | 4 | RV64 without Sstc | VM concurrency, timers and signals | 55 |
| kvm | 4 | x64 KVM | SIMD fault, VM concurrency, VFS handoff, signals and timers | 57 |

Serial CTest passed 306/306 in `moss-ctest129.qOYGgk8d`, including nine
supervisor resets. The 297 guest reports matched their preset's source,
kernel, fixture and symbol hashes. Host pytest passed 730 tests with one
skip and six deselections. Ruff, formatting and clang-tidy on 153 translation
units per Debug architecture passed. The x64 TCG SIMD result in §3.151,
physical UART behavior under sustained load and Pi 3B+ acceptance remain open.

### 3.155 Fresh builds and x64 long double underflow (2026-12-30)

All six Debug and Release presets started in empty build directories using
`uv run cmake --preset <preset> -B <directory> -DMOSS_ENABLE_SCCACHE=OFF`.
Each built with Clang 24 and `uv run cmake --build <directory> --parallel 2`.
Using the resulting manifests, QEMU 11.1.3 passed 2,344 default cases, six
189-step production boots and 204 serial CTest entries on catalog 129.
These runs establish the fresh builds required by §12.3. Stage C still needs
the remaining concurrency, allocation rollback and register checks.

The first x64 Debug build passed its tests but reported two unsequenced
volatile reads in the vendored [power function](third_party/mlibc/options/ansi/musl-generic-math/powl.c).
The same compile command with `-Werror=unsequenced-volatile` failed before
the fix and passed after it. A single volatile read supplies both operands
of the runtime multiplication. Host probes linked to the new x64 Debug and
Release objects verified finite results, positive zero, underflow and inexact
for integer and fractional underflow. See the [regression note](src/userspace/LESSONS.md#keep-the-runtime-underflow-operation-in-the-x87-power-function).

All rows below used source `1877590e1d5e`. The archive is
`moss-fresh129.zTTmUi88/<preset>`, with the two replacement ARM64 and x64
Debug builds in `moss-fresh129.zTTmUi88-fixed/<preset>`. Both initial Debug
runs from `5d3a86b761c5` are retained separately. Each directory contains
the build logs, cache and Ninja records, `full/results.json`, the production
boot and CTest results.

| Preset | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | ---: | --- | --- | --- |
| arm64-debug | 8bb6fcb00eb7 | 394 | run-jfqenmbh | a15ac5bafcd3 | ce8faa71d6de |
| arm64-release | d08ef0236878 | 394 | run-al5i6sh1 | 5d986366a64f | ce8faa71d6de |
| riscv64-debug | 23b878f7646e | 389 | run-qx1g3u0d | b59aaaa9c467 | b9d40f825f96 |
| riscv64-release | e32a212382a9 | 389 | run-8xt_nbpw | d187b209a353 | b9d40f825f96 |
| x64-debug | c9ed386236d4 | 389 | run-joaaq5c7 | 261a72cfb3d9 | 1441c352dfd4 |
| x64-release | 3f53af6f9b53 | 389 | run-3vuh8uuk | 70098ed6bbcb | 1441c352dfd4 |

All nine standard preset directories recompiled `powl.c`. Each second build
reported no work. All nine validation images, fixtures, symbol files and
production kernels and archives matched the corresponding §3.154 hashes.
The new provenance records the source change. Host pytest passed 730 tests
with one skip and six deselections. Ruff and formatting passed.

### 3.156 Core stability with deferred terminal modes (2026-12-30)

The six four-CPU TCG runs under `moss-validation129.bA7AaEjg/stability129/<preset>`
passed on the first attempt. All eleven resource counters matched their
initial values across 19,963 checkpoints and 1,995,700 cycles. Each report
records at least 1,800 seconds on the host, in the guest and at release.

ARM64 and x64 used source `8ca962861fdc` from §3.154. RV64 used the standard
incremental build at `1877590e1d5e`. The two `rvstandard/<preset>` reruns
passed 389 cases each using identical source, kernel, symbols and fixtures to
the corresponding stability runs. The fresh RV64 Debug build in §3.155 has
the same validation kernel and different symbols and fixture. These core
runs do not exercise the full BusyBox workload.

| Preset | Image | Cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | 8bb6fcb00eb7 | 216,200 | 2,163 | 1800.451 | 1800.423 | 1800.007 |
| arm64-release | d08ef0236878 | 533,900 | 5,340 | 1800.102 | 1800.077 | 1800.018 |
| riscv64-debug | 23b878f7646e | 162,400 | 1,625 | 1800.065 | 1800.024 | 1800.004 |
| riscv64-release | e32a212382a9 | 405,800 | 4,059 | 1800.331 | 1800.298 | 1800.006 |
| x64-debug | 19e708521420 | 208,400 | 2,085 | 1804.823 | 1800.440 | 1800.020 |
| x64-release | 3f53af6f9b53 | 469,000 | 4,691 | 1801.312 | 1800.283 | 1800.002 |

### 3.157 Process recovery and interactive validation (2026-12-30)

The nine standard presets built catalog 130 at `c40b62d2` plus working-tree changes,
source fingerprint `8d3aa8609eb5`. The validation images use the same catalog names
and order as §3.154. Four stronger cases now check these conditions.

- `users.signals/pid_lifecycle` keeps SIGUSR1 pending across 300 forks. Children
  inherit the blocked mask with no pending signal. The parent receives it once.
- `users/pipe_atomic_write` checks all eight 4 KiB records for exact contents and
  per-writer order after two writers block on the same ring.
- `users.exec/mutable_snapshot_rollback` now injects a seventh heap failure at the
  address-space control block. After restoring the caller, a child executes the
  same mutable image and exits with status 37.
- `users.timers/cancel_in_flight` observes a thread enter exit during a one-shot
  callback. The probe retains the owner until the callback drains. Concurrent
  thread destruction remains outside this check.

The default runner passed 3,516 cases. The production probe (`07055e00aa42`)
passed 253 steps per boot, including 32 successive external BusyBox launches.
Each launch required the numbered child output, the parent's success line and
the next interactive prompt. A host replay missing greeting 28 failed the new
check. The current shell differs from the original `hello` workload. These
results leave the original stall unattributed.

Full reports are in `moss-validation130.NVady4ue/<preset>`. The production reports
are in `build/<preset>/production-boot/<run>/guest`. Hashes below are SHA-256 prefixes.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full130-1798637227795587886 | 3351e1d6d421 | 394 | run-oapjbqtx | a15ac5bafcd3 | ce8faa71d6de |
| arm64-release | full130-1798637580158919326 | b06ff5bd3141 | 394 | run-ut59_osz | 5d986366a64f | ce8faa71d6de |
| arm64-relwithdebinfo | full130-1798636810648954588 | 6030c273e2b3 | 394 | run-v9lbeqeh | dc06446e4c8f | ce8faa71d6de |
| riscv64-debug | full130-1798637045904869484 | 576a6d1f3622 | 389 | run-yaoxoaha | b59aaaa9c467 | b9d40f825f96 |
| riscv64-release | full130-1798637470896662911 | e4feac839f53 | 389 | run-9lmtogzg | d187b209a353 | b9d40f825f96 |
| riscv64-relwithdebinfo | full130-1798637773107359743 | 5cb89151352f | 389 | run-m6naskrm | 0e4086cbc9d4 | b9d40f825f96 |
| x64-debug | full130-1798636899988761107 | b2e73df4c396 | 389 | run-a_z2eazh | c6cbf84371a5 | 1441c352dfd4 |
| x64-release | full130-1798637367101227390 | 41e01060e325 | 389 | run-24i433hv | 70098ed6bbcb | 1441c352dfd4 |
| x64-relwithdebinfo | full130-1798637671495851778 | 74501a94db08 | 389 | run-27ha2ouf | 93f17bcf5448 | 1441c352dfd4 |

Serial CTest passed 306/306 under `moss-ctest130.4itkh9aa`. All 297 guest
reports matched the source, image, fixture and symbols for their preset.
In a separate negative matrix, copies of the generated `moss-functional-mm`
registration used isolated manifests with either the validation kernel or
initramfs absent. All 12 Debug and Release invocations returned CTest exit 8,
with a failed CTest result and no guest success report (`absent/<preset>/<artifact>`).
These are prelaunch failures. An emulator failure during image load remains a
separate check.

The host previously accepted nonzero guest skip counts alongside passing
assertions. Both case and suite completions now reject these counts.
The host owns `not_run` and JUnit skip reporting. Replays also verify that a
malformed stream produces an error and preserves unstarted cases.

The [Pi collector](docs/rpi3b.md#physical-kernel-suite-validation) selects 23
suites. It shares live UART inputs with QEMU and records completed writes
and lifecycle checkpoints. The original runner sent an extra byte on a third IRQ
marker and accepted incomplete exchanges in host simulation. Both regressions
now pass. The final runner (`cff3a74a8f3a`, Pi frontend `f044e8c4ecd4`) reran
the affected suites after the host changes during the full matrix.

| Report under `moss-validation130.NVady4ue` | Presets | Passed cases |
| --- | --- | ---: |
| `interactions/<preset>` | All nine, signals plus IRQ on ARM64 and x64 | 339 |
| `piFinal/<preset>` | Three ARM64 presets with QEMU `--machine raspi3b`, all 23 suites | 837 |

Each emulated Pi run passed 279 cases, including 1,000 lifecycle cycles with
eleven stable counters. The host suite passed 810 tests with one skip and six
deselections. Ruff and format checks passed. Each Debug clang-tidy run checked
153 units with `--changed`. The tool warned about two other architecture boot
files, two coverage sources and the Pi performance probe outside each preset's
compilation database. Physical UART timing and Pi 3B+ acceptance remain pending.

### 3.158 Canonical EOF and reserved RAM (2026-12-30)

[ADR-0068](docs/adr/0068-handle-canonical-console-eof.md) defines a fixed
`VEOF` of 4. In canonical mode Ctrl-D ends the current read without entering
the buffer or echo. A subsequent read can receive new input. Noncanonical
mode returns the byte. mlibc rejects changes before applying terminal settings.
On ARM64 RelWithDebInfo, `red131` (image `5dba2e660875`) failed
`users.libc/static_runtime` and `users.signals/console_eof`.
Both suites passed in `green131` (`34a59965caf0`).

The 39 default suites per preset passed 3,525 cases on QEMU 11.1.3 TCG.
The six serial inputs for `users.signals` ended with `610404620a04`.
Handler fork now checks two x87 values on x64 and live `gp` on RV64.
The mutable exec rollback test reaches the last page-table allocation
with budgets 0–5 on four-level targets and 0–3 on Sv39.
All nine production boots completed 256 steps. In addition to the 32 shell
launches from §3.157, BusyBox `cat` returned buffered input and then EOF.
The probe required the exact echoed and copied `okok` line and a fresh prompt.
The first x64 Release production command ended on signal 15 (`run-69na6jps`).
Its incomplete directory remains separate from the successful retry below.

The first builds used Clang 24 and working tree `c40b62d2` plus changes,
source `9d095a479256`. Full reports are in
`moss-validation131.8p3LrlmQ/<preset>`. See `before-format/<preset>`
for the original inputs and `build/<preset>/production-boot/<run>/guest`
for production results. The validation runner was `b4758b41ab15` and
the production probe was `32574a8703d2`. Hashes are SHA-256 prefixes.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full131-1798639418405667715 | 809be5d72389 | 395 | run-k0hzbbil | d632cce22ff7 | b99ca6819504 |
| arm64-release | full131-1798639815726506443 | f7ed7f8fac7f | 395 | run-wc55aqrg | 08d61035938d | b99ca6819504 |
| arm64-relwithdebinfo | full131-1798639005781756823 | 34a59965caf0 | 395 | run-ja3oblu1 | ae61c058ce34 | b99ca6819504 |
| riscv64-debug | full131-1798639248182944701 | 936e8d7e0b2f | 390 | run-e9lck4_b | 5d5c135bcf22 | ae529c148d62 |
| riscv64-release | full131-1798639706499994119 | 0fb8ff8beadd | 390 | run-n5nfd3dr | 8d2605138795 | ae529c148d62 |
| riscv64-relwithdebinfo | full131-1798640009098939219 | 15d692107117 | 390 | run-b9pgfw05 | 3a3d3254cbe7 | ae529c148d62 |
| x64-debug | full131-1798639098614778411 | 47113a21d59f | 390 | run-d0xfceyo | f22345301c22 | 8eec972d0431 |
| x64-release | full131-1798639551726400185 | ecf18aa430cc | 390 | run-p4mcaj69 | dcce7a6354cc | 8eec972d0431 |
| x64-relwithdebinfo | full131-1798639907050264812 | 6a9fd7c93c7d | 390 | run-2wuli67o | d1b2abe2acac | 8eec972d0431 |

After clang-format reordered two ABI declarations, all nine builds used source
`e3d82577db13`. Every initramfs matched. ARM64 and RV64 changed only their
separate Debug and RelWithDebInfo validation symbols among the recorded inputs.
The two corresponding x64 presets changed both kernel files, which include
symbols. Both passed the full suite and production boot again under `after-format`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| x64-debug | full131-1798640209852059637 | 89eab7d153a7 | 390 | run-zk2igmtp | 8e3acf1db6d5 | 8eec972d0431 |
| x64-relwithdebinfo | full131-1798640361355135840 | 53d0632ac11e | 390 | run-zju941_h | c1af0759c3b3 | 8eec972d0431 |

Serial CTest passed 306/306 in `moss-ctest131.fHVJaofD`. All 297 guest
reports matched their rebuilt source, validation image, symbols and fixture.
The other nine entries exercised supervisor reset. Additional rebuilt runs
in `moss-validation131.8p3LrlmQ` passed as follows.

| Directory | Presets and scope | Passed cases |
| --- | --- | ---: |
| `piFinal/<preset>` | Three ARM64 `raspi3b` runs, 23 suites each, eleven stable counters over 1,000 lifecycle cycles each | 840 |
| `sv39/<preset>` | Three RV64 `rv64,sv48=false` runs of frame, signals, libc and exec | 228 |
| `kvm/<preset>` | Three x64 KVM runs of those four suites plus `users.simd_fault` | 231 |

The negative matrix used isolated copies of the generated
`moss-functional-drivers` registration. In Debug and Release, QEMU rejected
an oversized ARM64 header and empty RV64 and x64 kernels before readiness.
Each invocation returned QEMU exit 1 and CTest exit 8. The runner recorded
`error/missing_completion`, seven unrun cases, seven JUnit skips and one
infrastructure error. See `side-loaderr/summary.tsv` and `side-loaderr/fixtures/<preset>`
for the six synthetic inputs and emulator diagnostics.

The firmware runner now checks the unaligned DTB reservation on ARM64 and RV64
`virt` before seeding 8,193 bytes across three pages. After the PFA suite
exhausted and released pages, QMP returned all bytes intact (`b8eb582e771c`).
The host tests reject a changed byte, a mismatched DTB and incompatible guests.
The readback cannot exclude a temporary overwrite restored before completion.
The validation runner for these runs was `1f76f4d4ce42`. Reports and binary
samples are in `build/<preset>/pfa-firmware/<id>/unaligned_reserved`.

| Architecture | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | 1798640516517610645 | 1798640524634931658 | 1798640508222209548 |
| RV64 | 1798640511842863805 | 1798640521075663331 | 1798640528269619380 |

Python 3.14.3 passed 819 host tests with one skip and six deselections.
Ruff and format checks passed. Every Debug clang-tidy run checked 152 units
and 153 with `--changed`. The same five compilation database omissions as
§3.157 produced warnings. Physical Pi 3B+ verification remains open.

### 3.159 Competing dequeues and absent pages (2026-12-30)

Catalog 132 used source `d7efb244c2a2` and runner `e2f79d869bc6`.
In `scheduler.smp/competing_take`, two pinned workers observe the same task
before either removes it from a private CFS queue. One succeeds. The case
checks queue counts, detached links, the live workers and heap recovery.
The observation barrier permits sequential lock acquisition. A real context
switch and contention timing remain separate checks.
`mm.permissions/vma_boundaries` inspects a private RW mapping immediately
after a denied first instruction fetch. The VMA, PTE, residency and frame
counts stayed unchanged. Neither stack growth nor a file boundary was reported.

The nine four-CPU runs passed 3,534 functional cases and nine 256-step
production boots. See `moss-validation132.5lwL3yRp/<preset>` and the frozen
manifests in `frozen/<preset>`. Serial CTest passed 315/315, including the new
suite on all nine presets. See `moss-ctest132.PJHXvTb7`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full132-1798641291439969034 | def29dcd0b85 | 396 | run-yxm7fid0 | d632cce22ff7 | b99ca6819504 |
| arm64-release | full132-1798641640159418880 | 09275b845abd | 396 | run-ar7eqbw5 | 08d61035938d | b99ca6819504 |
| arm64-relwithdebinfo | full132-1798640876181096319 | 8f405bbd815d | 396 | run-z_9lakgp | ae61c058ce34 | b99ca6819504 |
| riscv64-debug | full132-1798641120726702785 | 101da5c80771 | 391 | run-2wut4cdl | 5d5c135bcf22 | ae529c148d62 |
| riscv64-release | full132-1798641530216334709 | 8f1056cba4d0 | 391 | run-u9u9uut6 | 8d2605138795 | ae529c148d62 |
| riscv64-relwithdebinfo | full132-1798641841758100969 | 254d8b623ec7 | 391 | run-tkqh2awk | 3a3d3254cbe7 | ae529c148d62 |
| x64-debug | full132-1798640969337436237 | 3b49a153503e | 391 | run-c6a2ed9_ | 8e3acf1db6d5 | 8eec972d0431 |
| x64-release | full132-1798641425561801348 | fe256c3db1eb | 391 | run-7_t8yibp | dcce7a6354cc | 8eec972d0431 |
| x64-relwithdebinfo | full132-1798641735025913698 | a02339cf2364 | 391 | run-0rubjuyk | c1af0759c3b3 | 8eec972d0431 |

Both changed suites passed 90 cases on two CPUs and 90 on sixteen
(`<preset>/dual` and `wide/<preset>`). The `variants/<preset>` reports
cover another 945 cases. The three ARM64 QEMU `raspi3b` runs passed 843
cases across 24 suites per preset. The three x64 KVM runs added SIMD fault
delivery to both changed suites (33 cases). The RV64 Sv39 runs added
`users.vm` (69 cases). Host tests passed 833 with one skip and six deselections.

On x64 Debug, clearing the child's XMM15 before its inheritance check exposed
a reporting defect. Early exit 97 stranded the parent before the first peer
phase in both `scheduler.smp` and `vfs.smp`. The isolated 8-second
experiment used copies of the frozen validation archive in `side-fp-failure`.
Both `frozen-before-bad` guests timed out. With the FP check sampled at the
same point and exit deferred through all peer operations, `frozen-after-bad`
reported one assertion per suite. A separate probe confirmed the parent
reaped status 97. Both clean controls passed. The modified fixtures have
unrecorded source provenance. See the [userspace lesson](src/userspace/LESSONS.md#finish-smp-rendezvous-before-reporting-inherited-state-failures).

The nine production archives lack the original `/shell.elf` and `/hello.elf`
from `d86077b2`. See `side-t10/inventory.txt`. The BusyBox runs do not
explain the missing prompt after greeting 28.

### 3.160 Canonical line discard and peak exhaustion (2026-12-30)

[ADR-0069](docs/adr/0069-discard-canonical-input-with-ctrl-u.md) fixes
`VKILL` at 21. VFS discards only the prefix accumulated during the current
canonical read. It echoes `^U` and a newline when echo is enabled. mlibc
rejects changes before taking any terminal action. Noncanonical mode keeps
the literal byte. Buffering across reads remains open.

On ARM64 RelWithDebInfo, the new tests in `red133` (image `ac80768d5744`)
failed `users.libc/static_runtime` and `users.signals/console_kill`. Both
suites passed in `green133` (`eb5e22a55acd`). The same production probe
(`9c058877ed87`) timed out after step 254 in `run-zhz3bgkv`. Both the
echo and BusyBox `cat` included the discarded bytes and literal Ctrl-U.
With the change, `run-sq3008bg` finished all 256 steps. The probe requires
the exact `bad^U` and `okok` lines, a completion marker and the next prompt.
A separate host replay with greeting 28 present and prompt 29 missing now
fails at step 244. The original stall remains unattributed.

The `unaligned_reserved` firmware fixture now checks all 8,193 bytes while
the allocator has zero free pages. The validation guest holds its allocations
until QMP completes the comparison and the host sends a release byte.
The host reads the region again after release. All six samples matched the
seed at both points (`b8eb582e771c`). The three binary snapshots are in
`build/<preset>/pfa-firmware/<id>/unaligned_reserved/pfa`. These results
cover only the test-owned reservation on QEMU `virt`.

| Architecture | Debug | Release | RelWithDebInfo |
| --- | --- | --- | --- |
| ARM64 | 1798642150030124618 | 1798642158327478866 | 1798642140878073847 |
| RV64 | 1798642144989279666 | 1798642154550023479 | 1798642162099383954 |

The final nine builds used Clang 24, revision `c40b62d2` plus working-tree
changes, source fingerprint `5c89188ad5c3` and runner `b38e2422e4ff`.
The SDHOST fixture rejects an invalid write block length even when the read
length is valid. The x64 SMP peer now completes its phases before reporting
an inherited FP mismatch (§3.159). The Pi boot tests check the selected
suite, four CPUs and firmware memory in both boot arguments and the parser.

The supplemental `variants/<preset>` runs passed 948 cases. Three ARM64
`raspi3b` runs passed 282 cases each across all 24 Pi suites. The x64 KVM
and RV64 Sv39 selections from §3.159 passed 33 and 69 cases respectively.
The host suite passed 840 tests, with one skip and six deselections.
Ruff and repository formatting passed. Clang-tidy checked 152 units per
Debug preset and 154 with `--changed`, with the same compilation database
warnings as §3.157. Physical Pi 3B+ acceptance remains open.

The default QEMU 11.1.3 TCG matrix passed 3,543 functional cases and
nine 256-step production boots. All nine default and three Pi-model logs
showed no echo between the Ctrl-U input marker and the successful case
completion. Reports are in `moss-validation133.QGhuJsOC/<preset>` and
`build/<preset>/production-boot/<run>/guest`. Hashes are SHA-256 prefixes.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full133-1798642095286966382 | 4d360369d2f9 | 397 | run-wdty7t8t | 7b586db1defa | 0783f73b045c |
| arm64-release | full133-1798642253081156493 | 1cb2d507303e | 397 | run-5dm56z9r | b3433a6fcc6d | 0783f73b045c |
| arm64-relwithdebinfo | full133-1798642380169859562 | 82f70e06ad78 | 397 | run-v0ws53rp | 3a4cde165861 | 0783f73b045c |
| riscv64-debug | full133-1798642095295723833 | 85ea7fba22b7 | 392 | run-cvrpuxw_ | b15e526ff45b | 2bd5a8ee1c6c |
| riscv64-release | full133-1798642237239100350 | 8183c97645f2 | 392 | run-1znayafc | b44502ea3358 | 2bd5a8ee1c6c |
| riscv64-relwithdebinfo | full133-1798642346846357630 | 868bb997608c | 392 | run-9my8kty3 | 89149e50c7c2 | 2bd5a8ee1c6c |
| x64-debug | full133-1798642095286904011 | 189ad6110a2b | 392 | run-s87g4az_ | 2ca20d61c9fd | a4692d10d7e0 |
| x64-release | full133-1798642273536031678 | 29e9bac78f27 | 392 | run-ucillz9a | 226980e4f132 | a4692d10d7e0 |
| x64-relwithdebinfo | full133-1798642348236458755 | 3c23fd40c45d | 392 | run-ide_s5o6 | 91de8e01a1b7 | a4692d10d7e0 |

Serial CTest passed 315/315 under `moss-ctest133.3jFUQDk1`. The first
ARM64 Release command received SIGTERM at test 27 (`moss-functional-users.exec`).
Its partial log is in `interrupted/arm64-release`. The entire preset passed on
retry. The 306 completed guest reports matched the source, kernel, symbols
and fixture of each preset. Nine supervisor reset tests also passed.

### 3.161 Live shared ramfs truncation (2026-12-30)

[ADR-0070](docs/adr/0070-revoke-truncated-shared-ramfs-pages.md) removes
the cross-page shrink restriction from §3.141. The kernel uses the same
resize path for `truncate`, `ftruncate` and `O_TRUNC` on mutable ramfs and
`/dev/shm`. MM lowers the page limit and holds the old frames while the
process module revokes resident leaves in the affected ASID leases. Fork
checks each inherited file view before publishing its child. Whole pages
past EOF raise `SIGBUS` when access is permitted. Protection failures still
raise `SIGSEGV`, and kernel copies report uncopied bytes.

ARM64 RelWithDebInfo reports in `moss-validation134.mcMAOvDi` compare
the same validation fixture (`42c344c1685b`) before and after each change.
The `red134-<suite>` reports (`f8478e7c0b83`) failed the live shrink checks
in `syscall_contracts/memory_allocation_matrix`, `users.vm/partial_unmap`
(mask `0x1c00`) and `users.libc/static_runtime` (mask `0x6b00`).
All three suites passed in `green134-<suite>` (`457e4d29b245`).
A later check in `heapred-syscall_contracts` (`ba8ac9af592f`) showed that
the empty file still held its frame index. Freeing that allocation on
zero-length shrink passed in `heapgreen-syscall_contracts` (`9998da3ad6ec`).

The final allocation matrix checks aliases in a second, unpublished address
space. The userspace checks cover a stopped child with a resident offset
view, split mappings, `PROT_NONE`, unchanged offsets, private snapshots and
zero-filled regrowth. `mm.concurrent/file_shrink` orders a second CPU's
resize between the EOF check and frame lookup. It verifies the old frame
stays live until the VM transaction ends, then checks EOF classification,
regrowth, references and heap recovery.

The nine Clang 24 builds used revision `c40b62d2` plus working-tree changes,
source fingerprint `6776dfbc4379` and runner `84f2736b2ba5`. Identifiers
below are SHA-256 prefixes. QEMU 11.1.3 reports are under
`moss-validation134.mcMAOvDi/<preset>` and
`build/<preset>/production-boot/<run>/guest`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full134-1798643940305890049 | 69d8e8d93aac | 398 | run-zj9h05vz | 29ba06858940 | 0783f73b045c |
| arm64-release | full134-1798644085949019055 | 0f6f140f9dc7 | 398 | run-thzq8sjp | c433984c5a59 | 0783f73b045c |
| arm64-relwithdebinfo | full134-1798644179887282705 | 2657f00bdf0a | 398 | run-_nkbqyz4 | 29b1aa4e47a0 | 0783f73b045c |
| riscv64-debug | full134-1798643940305889679 | 9966d6743138 | 393 | run-qvmsda4t | cb3dd2a9da31 | 2bd5a8ee1c6c |
| riscv64-release | full134-1798644121511737157 | 35425f48d6f7 | 393 | run-py44b9hv | 77c8c01acd13 | 2bd5a8ee1c6c |
| riscv64-relwithdebinfo | full134-1798644238680180726 | 5ccec33a226c | 393 | run-31ettppe | a38545697bc6 | 2bd5a8ee1c6c |
| x64-debug | full134-1798643940305974980 | a07425648239 | 393 | run-0x_7x3p9 | 7bf23f42e0c4 | a4692d10d7e0 |
| x64-release | full134-1798644098319673601 | 801ce9ad8742 | 393 | run-hkblpc_a | 2356aad201df | a4692d10d7e0 |
| x64-relwithdebinfo | full134-1798644203410472739 | 5de75af86742 | 393 | run-75o7cmcq | 045be43726d4 | a4692d10d7e0 |

The default TCG runs passed 3,552 functional cases and nine 256-step
production boots. The first RV64 Release production command exited on
SIGTERM (143). Its `run-dip62spb` directory has partial serial output
ending at the process probe and no final report. The separate retry above
passed. The source of the interruption remains unknown. Serial CTest passed
315 of 315 entries. All 306 guest reports archived under
`moss-ctest134.cQp95cmN/<preset>/reports` matched the corresponding
source, validation image, symbols and fixture.

The supplemental `variants/<preset>` runs passed 1,278 cases. ARM64
`raspi3b` passed all 24 Pi suites (283 cases per build). RV64 Sv39
passed 71 cases per build across `mm.concurrent`, `syscall_contracts`,
`users.libc`, `users.vm` and `mm.permissions`. x64 KVM added
`users.simd_fault` for 72 cases per build. The nine RelWithDebInfo
`scaled/<preset>-<cpus>` runs passed 171 cases across the three ISAs
with `users.vm` on 1, 2 and 16 CPUs and `mm.concurrent` on 2 and 16.

Host tests passed 841 with one skip and six deselections. Ruff and
formatting passed. Clang-tidy checked 152 units per Debug preset and 154
with `--changed`. Each database still omitted five tracked units (§3.157).
The ASID walk couples shrink time to live address spaces and their mapping
counts. Contention measurements, wider fork and teardown interleavings,
physical Pi 3B+ acceptance and same-board Linux comparisons remain open.

### 3.162 Production boot cancellation (2026-12-30)

The missing report in §3.161 prompted a replay with a disposable host
runner. A signal during launch prevented the caller from acquiring its
guest. A second signal during cleanup ended the runner before report
publication. All three cases of
`scripts/tests/test_production_boot.py::test_production_cancellation_keeps_report_and_reaps_guest`
failed on the original probe (`cancel-host-red.log`). The replay explains
how evidence can be lost. The signal sequence in the original run is unknown.

[The production runner](scripts/check_production_boot.py) now records a
cancellation request, reaps the guest and writes the report before restoring
the prior handlers. The regression checks `SIGINT` and `SIGTERM`, child
cleanup and preservation of an earlier process probe failure. With probe
`2bacbe9073fc`, a deliberate interruption of RV64 Release QEMU recorded
`cancelled` after 17 steps and left no child running
(`moss-validation134.mcMAOvDi/cancel-real/results.json`).

Using the same Release kernels and marked archives as §3.161, all three
normal production runs passed 256 steps. Reports are under
`build/<preset>/production-boot/<run>/guest`.

| Preset | Kernel | Run |
| --- | --- | --- |
| arm64-release | c433984c5a59 | run-nceuy3zk |
| x64-release | 2356aad201df | run-7i22noya |
| riscv64-release | 77c8c01acd13 | run-n6xn7fno |

On Linux x86_64 with uv-managed Python 3.14.3, `uv run python -m pytest
-q scripts/tests` passed 844 tests with one skip and six deselections.
Ruff and formatting passed. This is host and QEMU evidence only.

### 3.163 Positioned regular file I/O (2026-12-30)

[ADR-0071](docs/adr/0071-position-regular-file-io.md) adds `pread` and
`pwrite` at slots 192 and 193. Native and static mlibc calls use the same
open file, address-space reference and ramfs storage as sequential I/O.
Positioned I/O leaves the cursor shared by `dup` and `fork` unchanged.
An explicit write position takes precedence over `O_APPEND`.

ARM64 RelWithDebInfo reports in `moss-validation135.sGtSMiVQ` use fixture
`0c0037656b9e`. Before dispatch was connected, `red135-users.uaccess`
and `red135-users.libc` (image `f859e7f4abe5`) failed with masks `0x17400`
and `0x6a00`. Image `f149d8866ce1` passed both suites, `syscall_contracts`
and `vfs` under `green135-<suite>`. The final `more-edges` run covered
empty requests, invalid buffers and signed lengths. The suites also check
archive reads, sparse growth through a shared mapping, pipes, offset
overflow, short transfers and first-byte faults under allocation pressure.

Clang 24 built nine presets at `c40b62d2` plus local changes. Source
fingerprint `da1084ec39a4`, runner `9e3b3e95adcb` and the image IDs
below are SHA-256 prefixes. QEMU 11.1.3 reports are under
`moss-validation135.sGtSMiVQ/<preset>` and
`build/<preset>/production-boot/<run>/guest`.

| Preset | Full report | Validation | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | full135-1798645627935788641 | 49dc9723de05 | 398 | run-mxgu0ccg | 1d96009df45e | 2e8f8562ea49 |
| arm64-release | full135-1798645768141754281 | 86f0c0444b54 | 398 | run-d_cti_pz | e5545e586f9f | 2e8f8562ea49 |
| arm64-relwithdebinfo | full135-1798645863470197440 | a0b98e9d79b0 | 398 | run-69a1xp7v | 318aa420f81e | 2e8f8562ea49 |
| riscv64-debug | full135-1798645627937038405 | 99ef1efebb6e | 393 | run-ryp1tshm | 5e675a611782 | e5a8f16afc77 |
| riscv64-release | full135-1798645803761680848 | aab8fccf0fa5 | 393 | run-anbcdmu5 | 6c1f3a1319a9 | e5a8f16afc77 |
| riscv64-relwithdebinfo | full135-1798645916818924613 | 7dfe3f9edc66 | 393 | run-my_blq6s | aa24201a882e | e5a8f16afc77 |
| x64-debug | full135-1798645627937401899 | 629446f387b3 | 393 | run-ogdh5zrp | 7b76ac8816a6 | 8bdb3cbecb16 |
| x64-release | full135-1798645779045888970 | 5ed7422ea1e5 | 393 | run-z21cqrju | 9fb592532894 | 8bdb3cbecb16 |
| x64-relwithdebinfo | full135-1798645888070296465 | 4c483dced84e | 393 | run-cf7p2chy | 03181a6e15ba | 8bdb3cbecb16 |

All nine TCG runs passed 3,552 functional cases in total and all nine
production boots completed 256 steps. Serial CTest passed 315 of 315.
All 306 guest reports under `moss-ctest135.Bg4X9ZDq/<preset>/reports`
matched the source, validation image, symbols and fixture.

The `variants/<preset>` reports passed 1,272 cases. Each ARM64
`raspi3b` run passed all 24 Pi suites (283 cases). RV64 Sv39 passed
70 cases per preset across `syscall_contracts`, `users.uaccess`,
`users.libc` and `vfs`. x64 KVM added `users.simd_fault` for 71.
Host tests passed 845 with one skip and six deselections. Ruff and
formatting passed. Debug clang-tidy checked 152 units per ISA, 154
with `--changed`, with the five database omissions from §3.157.
These tests used separate source and destination storage. Overlapping
mapped buffers and physical Pi acceptance remain outside this evidence.

### 3.164 Shared file I/O, clocks and concurrent lifetimes (2026-12-31)

Catalog 137 keeps the case names and order. The nine builds used Clang 24.0.0,
`c40b62d2` plus working-tree changes, source SHA-256 prefix `74ed773fe67c`
before recording these results. `moss-validation137.q0xaokVw` contains the
build inputs (`revision`, `source.diff`, `new-files.tar`), `hosts.sha256`,
`diagnostics/` and the per-preset results below. Hashes are SHA-256 prefixes.
The retained `moss-validation137.q0xaokVw.tar.zst` archive has prefix `8493dfdcdd5b`.

#### Failures and fixes

- **MOSS-002/024.** The existing catalog 136 ARM64 RelWithDebInfo
  `users.libc/static_runtime` probe failed with mask `0x8300` in
  `diagnostics/initial-libc` (image `619739a9e951`, fixture `ae654d79d142`).
  Both directions of a two-byte transfer through the file's own shared mapping
  overwrote the second source byte. `diagnostics/ready-users.libc` passed
  with image `26433f1b1ddd`. [ADR-0072](docs/adr/0072-preserve-overlapping-ramfs-transfers.md)
  stages only overlapping transfers. The final tests include a trimmed view,
  513-byte sequential transfers, a short read and write at EOF, an inaccessible
  first byte and unchanged positioned cursors. `syscall_contracts/memory_allocation_matrix`
  verifies `ENOMEM` before mutation, a disjoint read under the same heap pressure,
  successful retries and release. A staging allocation proportional to the transfer
  can fail. Concurrent remapping or external stores are not an atomic snapshot.
- **MOSS-019/031.** On the same preset `users.timers/invalid_arguments` failed
  with `0x180` in `diagnostics/clock-before-users.timers` (image `26433f1b1ddd`).
  `clock_gettime` ignored the ID when given a writable output. The previous null
  output check could fail for the wrong reason. [ADR-0073](docs/adr/0073-validate-native-clock-ids.md)
  limits all three native clock calls to IDs 0 and 1. The unchanged rejection
  checks passed in `diagnostics/clock-after-users.timers` (image `a0d30860af38`).
  Neither ID provides calendar time. Clang compiled the independent size, alignment
  and field offsets of eight C ABI structures for C and C++ on all three targets.
- **MOSS-028/032.** A JUnit write failure could leave successful JSON, including
  after a transient error retried during cleanup. Two host regressions now cover
  both replacement failures and an interrupted XML write. Stage both files, publish
  JSON last and restore the previous JUnit file if JSON replacement fails. This
  covers local I/O errors, not a crash or a second failure during rollback.
- Two early ARM64 RelWithDebInfo and x64 Debug builds stopped before launch.
  `diagnostics/{arm,x64}-first.log` records a signed offset conversion and a fork
  fixture still being edited. `*-next.log` records the unfinished fixture's unused
  flag. The explicit conversion and completed fixture compiled without weakening
  warnings. The first CPU-width command used Zsh's reserved `options` parameter;
  the CLI rejected the extra arguments before launch (`cpu{2,16}.log`).

#### Integration matrix

For each preset run `uv run cmake --preset <preset>` and
`uv run cmake --build --preset <preset>`, then `uv run scripts/kernel_validation.py run
--manifest build/<preset>/moss-artifacts.json --output <archive>/<preset>/full`.
The four-CPU, 2 GiB QEMU 11.1.3 TCG runs passed 3,552 cases across 360 guests.
All `full/results.json` and JUnit reports matched the selected cases, frozen
inputs and protocol ends. `uv run scripts/check_production_boot.py --manifest
build/<preset>/moss-artifacts.json` completed 257 steps on all nine images.
After 32 shell launches the new `pipefail` probe verified both lines through
`cat`, the upstream exit status 7 and the next prompt. Production logs are in
`build/<preset>/production-boot/<run>/guest`. Runner `874b3fc59d83`, production
probe `1bcca014f227`.

| Preset | Validation | Fixture | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | 44bee7edf13e | 38bb35a6b787 | 398 | run-02i1m3r0 | 853f831f51e0 | 2e8f8562ea49 |
| arm64-release | f5f03873278e | 0e02f9ed5efa | 398 | run-u2xd4lf2 | 39a1111c148f | 2e8f8562ea49 |
| arm64-relwithdebinfo | 5d996dda6132 | 428f5b2395ef | 398 | run-z9kpjmqa | 44a04fba60c8 | 2e8f8562ea49 |
| riscv64-debug | 607dffcfae7b | 77a4dba28f71 | 393 | run-8qe3rdgy | bd122d9157d6 | e5a8f16afc77 |
| riscv64-release | 23f752faf4d5 | 94ff5c078ffd | 393 | run-ced4ci4_ | b16c62b3a1d3 | e5a8f16afc77 |
| riscv64-relwithdebinfo | 7ff2ac0d4cb7 | e9279bd77d1a | 393 | run-d5ewbo_7 | dfd3876e12d4 | e5a8f16afc77 |
| x64-debug | e6d6d4998d14 | 2dd4dd89e83e | 393 | run-rwpkplb1 | b8d0e716bd26 | 8bdb3cbecb16 |
| x64-release | a9b611b0f3fb | 599746248891 | 393 | run-kxpwxto4 | 1ea0550c6d70 | 8bdb3cbecb16 |
| x64-relwithdebinfo | 6f393b79da91 | 9e5e6b0c8b66 | 393 | run-h7y6dqop | caec9859294e | 8bdb3cbecb16 |

`uv run ctest --preset <preset>-test -j 1` passed 315/315 entries. Each
`ctest.log` indexes 34 guest reports and one supervisor reset entry. All 306
reports matched their image, symbols, source and fixture hashes. An initial
archive check treated the deliberate `self.fail/not_run` tail as unexpected.
The corrected check required exactly that skipped tail, the expected assertion,
panic, timeout and ARM64 fault outcomes, and no functional omissions.

#### Additional coverage and limits

- **MOSS-008/009/017.** On each Debug image, `cpu2` and `cpu16` passed
  `scheduler.smp`, `mm.concurrent`, `mm.lifetime` and `mm.tlb_broadcast` (120
  cases). The 16-CPU ARM64 guest used GICv3 and RV64 used Sv39. Two CPUs held
  the active root through COW allocation failure, a one-frame retry, unmap,
  immediate reuse of that frame and a read-only remap. The scheduler case
  migrated a real lock owner only at the unlocked safe point, then returned it
  to CPU 1. This does not cover all teardown or kernel IRQ return sequences.
- **MOSS-010/025/026.** `fork_page_failure_matrix` repeated the table and
  stack budgets with the parent active and failed a domain handle copy into
  both COW and absent pages. `users` retained four process allocation failures
  and added address-space and control-block failures. `vfs/pool_exhaustion`
  faulted on the second output word with the final inode and pipe available.
  Neither FD was published and one returned page allowed retry. The pipe
  streaming case checked 65,600 ordered bytes and EOF. Last-reader closure
  returned a 5,121-byte prefix and `SIGPIPE`, then `EPIPE` and another signal.
- **MOSS-006/019/020.** Closing the last receiver released a queued call with
  `EPIPE` while a delivered Reply still succeeded. CPU 2 registered cancellation
  during CPU 0's callback before CPU 1 exited, then reserved the slot again.
  `sigaction_race` changed handler, mask and flags in three successive retries.
  These are controlled sequences, not sustained contention or full job control.
- **MOSS-005/029.** Each `x64-*/pvh137/results.json` passed all 19 scenarios
  with range and artifact checks, including empty and null memory maps and a RAM
  range extending one byte past 4 GiB. Each `riscv64-*/sv39` report passed 72
  cases (`fdt`, `mm.concurrent`, `syscall_contracts`, `users.libc`, `users.timers`).
  The private platform snapshot discarded missing, zero, empty and wrong-size
  timebase values. This does not establish a missing-property handoff by OpenSBI.
- **MOSS-007/014/028.** Each `x64-*/kvm` run passed 56 cases including the
  explicit SIMD exception, all eight x87 slots, status, tags and XMM lanes.
  The earlier TCG exception failure is separate. Each `arm64-*/raspi3b` run
  passed the [34 Pi suites](docs/rpi3b.md#physical-kernel-suite-validation)
  (331 cases). This is simulation, not a physical board run.
- **MOSS-017/019/022/023.** Each Debug image passed ten three-CPU runs of
  `scheduler.smp` plus `users.timers` (`handoff-1` through `handoff-10`, 330
  cases total). The nine full runs recorded 99 checkpoints over 9,000 lifecycle
  cycles. Each Debug and Release image also passed `users.applications
  --iterations 100` (`apps100`, 600 workflows and 126 checkpoints). All eleven
  counters matched baseline. These short runs are separate from the frozen
  catalog 128 application runs in §3.153. They do not explain earlier stalls.
- **Platform checks.** All three RV64 presets passed `timers`, `users.timers`,
  `users.frame` and `scheduler.smp` with `--cpu rv64,sstc=false` (`sstc-off`,
  57 cases total). All three x64 `--machine pc` runs passed `resources`,
  `users.frame`, `users.timers`, `users.libc` and `mm.concurrent` (`pc`, 78 cases).
  `uv run scripts/check_pfa_firmware.py --manifest build/<preset>/moss-artifacts.json`
  verified 4 scenarios on each ARM64 image and 11 on each RV64 image. See
  `<preset>/firmware.log` and `firmware/<run>/<scenario>/results.json`.
  The 8,193 bytes matched before exhaustion, at zero free pages and after release.
  All three missing-timebase runs stopped in OpenSBI (`-1006`), while zero
  frequency reached kernel rejection. Expected boot rejections count as
  firmware scenarios, not as passed `pfa` guests.

`uv run python -m pytest -q -rs scripts/tests` on Python 3.14.3 passed 979,
skipped the Windows console probe and deselected six slow tests. All six
passed separately with `uv run python -m pytest -q -m slow -rs scripts/tests/test_userspace_build.py`
(`host-slow.log`), including clean offline builds and incremental checks for all three targets.
Ruff and formatting passed. `uv run lint.py --check --preset <preset>` checked 152
translation units per Debug preset, 154 with `--changed`. Each compilation
database warned about five omissions: the two other boot implementations,
two coverage-only files and `scripts/rpi_perf.c`. Pi 3B+ acceptance, same-board
Release/Linux comparisons and attribution of earlier intermittent faults remain open.

### 3.165 Flagged pipe recovery and native sleep calls (2026-12-31)

Catalog 138 used `c40b62d2` plus changes, source `ffcce43af96f`, runner
`2154f9f8e56c` and the same compiler, QEMU and commands as §3.164. The retained
`moss-validation138.zMMrvaSS.tar.zst` archive (`14c1dbd0fbe7`) contains frozen
inputs, raw output, logs, source changes and `<preset>/full/results.json`.

- **MOSS-025/026.** `vfs/pool_exhaustion` now tests `pipe` and `pipe2` in the
  same zero-free-page window. Both return `EFAULT` after delivering only the
  first number. Both slots stay free. One page permits retry and reuse of
  the pair. `users.uaccess/partial_pipe_read` verifies `pipe2` through the native
  syscall, both `EBADF` results before retry, both close-on-exec and nonblocking
  flags afterwards and the original pipe's short read, suffix and EOF.
- **MOSS-019/031.** The [managed fork host test](scripts/tests/test_userspace_build.py)
  failed on a one-argument sleep during `EAGAIN` recovery (`attach-before.log`).
  The adapter and 20 supervisor/process probe calls now pass a null second
  argument via `nanosleep_ns`. The test checked the positive delay and zero
  remainder (`attach-after.log`). The delayed domain fixture does the same on
  all three ISAs. Each Debug folder retains `managed-attach.dis` and
  `delayed-exit.dis`. Actual remainder consumers, including supervisor restart,
  still use two arguments with writable storage. No interrupted production
  retry failure was observed; the reproduced defect was the omitted argument.

The nine full runs passed 3,552 cases. All nine production kernels matched
§3.164 byte for byte, the archives changed and all boots passed 257 steps.
The three `raspi3b` runs passed 993 cases, `sv39` passed 312 and `kvm` passed
330. `uv run python -m pytest -q -rs -o addopts= scripts/tests` passed 986
with only the Windows console check skipped. Lint, Ruff and formatting had
the same results and database omissions as §3.164.

| Preset | Validation | Fixture | Passed | Production run | Marked initramfs |
| --- | --- | --- | ---: | --- | --- |
| arm64-debug | c32d481d7f2e | 0bda9391b65b | 398 | run-3gei91_b | 7d5ce9197d21 |
| arm64-release | f7b5dcfa965a | d1ded1cfd7a0 | 398 | run-pjcjgxrn | 7d5ce9197d21 |
| arm64-relwithdebinfo | b47c51c751b8 | 412c13d8a45f | 398 | run-8hqae6z4 | 7d5ce9197d21 |
| riscv64-debug | 3003281e6207 | 794cc0379f68 | 393 | run-0lp4w26z | 30605d0fea78 |
| riscv64-release | f66c7ac7185f | 6172dfc2ae2b | 393 | run-v4oxm_hv | 30605d0fea78 |
| riscv64-relwithdebinfo | 40d99ebdb871 | e016d30738af | 393 | run-3jtou0wg | 30605d0fea78 |
| x64-debug | 5f60b969b05e | 984ac2f9442d | 393 | run-he5d2qtx | 20681525a155 |
| x64-release | d70aa7ebefa7 | 2c66f827f8f3 | 393 | run-4799f35d | 20681525a155 |
| x64-relwithdebinfo | 79aa2df12c6c | 7f3afd66dd7d | 393 | run-nc607ihl | 20681525a155 |

**First CTest matrix: 314/315.** Each preset ran with `-j 1` alongside other
host work. RV64 Debug `moss-functional-users` exceeded five seconds (5.064 s).
`riscv64-debug/ctest-timeout-1798659521269420307` has all 16 successful serial
case ends and `end`, but an unfinished initial JSON report. QEMU recorded
termination by its runner. This is a failed CTest, not a successful report.
Three isolated runs (`isolated1`–`isolated3`) with the same image and deadline
passed in 4.70, 4.54 and 4.54 seconds. Moving the streaming writer to CPU 1
alone (`pinned1`–`pinned3`, fixture `d1ac86ad18bf`) took 4.64, 4.52 and 4.53
seconds. That experiment was reverted. The exact delay at the first timeout
is unknown. The subsequent pipe change does not reclassify this run.

### 3.166 Pipe read spans and CPU requirements (2026-12-31)

Catalog 139, source `3a80cfb4bbdf` (`c40b62d2` plus working-tree changes),
runner `d321138cf820`, production probe `1bcca014f227`. The archive
`moss-validation139.NfT8zwA8.tar.zst` (`f162dc22a45c`) contains the changes,
logs and reports below. Commands, compiler and QEMU versions match §3.164.
The validation and marked production archives match §3.165 for each preset.

**Pipe reads (MOSS-002/018/025).** `pipe_read` took a separate user-copy lease
per byte. It now submits each contiguous span once under the existing pipe lock.
Only the copied prefix advances the ring. A failed first byte leaves the ring
unchanged. A short first span prevents a second copy. A short second span
leaves the unread suffix available. The original [one-image rule](docs/adr/0044-bind-io-to-one-address-space.md),
sleep, nonblocking and EOF checks still apply.

In RV64 Debug `red-vfs`, the first added fixture drained the pipe before an
existing full-pipe poll check. That poll and the new copy-count assertion failed.
Refilling the ring restored the original precondition. With the old reader,
`probe-vfs` (image `06cf56d6e944`) then failed only `probe.calls == 2`.
`green-vfs` (image `b1fd46c0b883`) passed all 18 cases. The final case also
rejects the first copy, reads four bytes at the ring tail and two at the head,
then receives the remaining `cdef` unchanged.

The original and revised `users` fixtures both hash to `794cc0379f68`.
`uv run ctest --preset riscv64-debug-test -j 1 -R '^moss-functional-users$'`
kept the five-second limit and the 65,600-byte streaming check. Three isolated
CTest times fell from 4.70, 4.54 and 4.54 s (§3.165) to 2.11, 2.08 and 2.07 s
(`green1`–`green3`). Host-observed `pipe_atomic_write` case times went from
2.612, 2.490 and 2.510 s to 0.101, 0.100 and 0.100 s. These QEMU observations
do not establish hardware throughput or explain all delays at the first timeout.

**CPU requirements (MOSS-028/032).** On catalog 138, single-CPU `users` and
`users.ipc` reached failing CPU 1 checks in RV64 Debug and `users.console_irq`
failed in ARM64 Debug. See `single-<suite>` under each preset in the §3.165
archive. All three host checks attempted to load `not-loaded.json` before the
fix. `single-red.log` and `single-green.log` retain the failures and the
12 passing admission checks. The CLI then exited 2 without launching a guest
or creating a report (`rejected-<suite>.log`). On catalog 139, `cpu1` passed
`users.libc` and `vfs` on all three Debug builds. `cpu2` passed `users` and
`users.ipc`, plus `users.console_irq` on ARM64 and x64 (182 cases total).

| Preset | Validation | Fixture | Passed | Production run | Kernel | Marked initramfs |
| --- | --- | --- | ---: | --- | --- | --- |
| arm64-debug | 08c94101e63c | 0bda9391b65b | 398 | run-p0nrzdsr | fc69d670dc8b | 7d5ce9197d21 |
| arm64-release | 6bda50c89a0b | d1ded1cfd7a0 | 398 | run-a7rf0d9d | 33e77f54cfd1 | 7d5ce9197d21 |
| arm64-relwithdebinfo | 72e72d5518a7 | 412c13d8a45f | 398 | run-tqkaz4z9 | 607d7d08a14d | 7d5ce9197d21 |
| riscv64-debug | 8a7d439c6837 | 794cc0379f68 | 393 | run-v9kuov7q | 1fc8d534d9e7 | 30605d0fea78 |
| riscv64-release | 1e9eb0cc8922 | 6172dfc2ae2b | 393 | run-1jxnltvk | 4ff612ace130 | 30605d0fea78 |
| riscv64-relwithdebinfo | a4fa916a22b5 | e016d30738af | 393 | run-b31kzc6z | 30f4e507e6ce | 30605d0fea78 |
| x64-debug | 5db539a99de0 | 984ac2f9442d | 393 | run-6duuoh9b | 78da2e474dcc | 20681525a155 |
| x64-release | b738e7944563 | 2c66f827f8f3 | 393 | run-p2caztbl | de25c797c1d8 | 20681525a155 |
| x64-relwithdebinfo | e3ee11bf6856 | 7f3afd66dd7d | 393 | run-33qle4at | a579c665baaf | 20681525a155 |

All nine `<preset>/full/results.json` reports passed (3,552 cases), including
9,000 core cycles with stable counters. The nine production boots completed
257 steps each. CTest passed 315/315 on the first catalog 139 matrix, including
RV64 Debug `users` in 2.33 s. The 306 guest reports under `ctest-guests/`
matched their build fingerprints, expected outcomes and JUnit results.

The `raspi3b`, `sv39` and `kvm` subdirectories passed 993, 312 and 330 cases,
respectively. Sv39 ran `users.uaccess`, `vfs`, `users.timers`, `users.ipc`,
`users.libc` and `syscall_contracts`. KVM replaced `syscall_contracts` with
`users.frame`, `users.signals` and `users.simd_fault`. Each Pi simulation
ran all 34 selectable suites. The default host run passed 984, skipping the
Windows-only check and deselecting six slow tests. The six passed separately.
Ruff, formatting and three Debug lint runs passed with the five compilation
database omissions per target listed in §3.164. Physical Pi acceptance, longer
contended runs and same-board performance measurements remain pending.

### 3.167 Catalog 139 lifecycle and terminal reports (2026-12-31)

**MOSS-022/023.** Every preset in §3.166 used the same validation image,
fixture and symbols (source `3a80cfb4bbdf`, QEMU 11.1.3 TCG). The additional
archive is `moss-lifetime139.gzzNpBGI`. Run `uv run scripts/kernel_validation.py
run --manifest build/<preset>/moss-artifacts.json --workload users.lifecycle
--cpus <n>` with 1 or 16 CPUs. `<preset>/core1` and `core16` contain the new
reports. The four-CPU samples are from `<preset>/full` in §3.166, not additional
runs. All 27 runs completed 1,000 cycles on the first attempt. The 297 serial
checkpoints matched JSON and all eleven counters matched each run's baseline.
Both CPU masks were 1, 15 and 65,535 respectively. ARM64 used GICv3 at 16 CPUs.
The 30-second case and 60-second guest deadlines did not change. `width.txt`
records host and guest durations. This does not attribute the original cycle-28
stall, establish all exit-stack interleavings or substitute for a board run.

The six four-CPU Debug and Release `--workload users.lifecycle --stability`
runs passed on their first attempt. They completed 1,633,400 cycles, with
16,340 serial and JSON checkpoints. Every counter matched its own baseline.
The case, guest and host release all reached 1,800 seconds independently.
`<preset>/stability/results.json` contains the unrounded times. Width and
stability runs used runner `d321138cf820`. The workloads overlapped other
host jobs. These are recovery checks, not performance comparisons.

| Preset | Image | Cycles | Checkpoints | Host case s | Guest s | Permit s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| arm64-debug | 08c94101e63c | 179,900 | 1,800 | 1800.666 | 1800.624 | 1800.000 |
| arm64-release | 6bda50c89a0b | 447,100 | 4,472 | 1800.201 | 1800.188 | 1800.016 |
| riscv64-debug | 8a7d439c6837 | 133,100 | 1,332 | 1800.586 | 1800.535 | 1800.001 |
| riscv64-release | 1e9eb0cc8922 | 318,400 | 3,185 | 1800.502 | 1800.480 | 1800.016 |
| x64-debug | 5db539a99de0 | 168,300 | 1,684 | 1808.046 | 1800.578 | 1800.002 |
| x64-release | b738e7944563 | 386,600 | 3,867 | 1801.165 | 1800.034 | 1800.016 |

Each of the nine presets separately ran `--workload users.applications`
with the four-CPU defaults, the 30-second no-progress guard and the 6,060-second
guest budget. All 9,000 BusyBox workflows passed on the first attempt. Each
`<preset>/apps1000` report recorded 201 checkpoints, with equal core and
application counts and all eleven resource baselines intact (1,809 checkpoints
in total). These are routine runs, not `--stability` application acceptance.
The batched launch overlapped the following host-only changes. The original
per-process script digest was not recorded for every application run. The
final runner replayed all 33 new routine and stability serial logs and reproduced
their complete checkpoint arrays and normal outcomes (`lifetime-replay.json`).

**MOSS-006/029.** Nine four-CPU variant reports under `<preset>` used the
final host runner (`5a2f833597e7`). All executed `interrupts.smp` and `drivers`.
ARM64 `virt,gic-version=3` (`gic3-irq`) and x64 `pc` (`pc-irq`) each added
`users.console_irq` and passed 27 cases per architecture, including two
`0x72` inputs per console probe. RV64 `rv64,sv48=false,sstc=false`
(`sv39-sbi-irq`) added `users.timers` and `mm.concurrent` and passed 81 cases.
All 135 cases passed without retry. This tests software callback retirement
on those QEMU configurations, not physical interrupt delivery or DMA isolation.

**MOSS-028/032.** The host parser now rejects explicit non-completion reasons
on otherwise successful results and rejects protocol events following `fatal`.
A `self.fail` pass requires a failed first case and an unrun second case.
Ordinary assertion failures keep their evidence. Historical v1 events without a
reason remain readable. `all-before.log` and `all-after.log` show the same 44
host checks failing then passing: 34 Pi PTY replays, five bad reasons, two
fatal sequences, two misplaced self-test failures and one invalid saved sample.
A separate regression keeps a normal assertion failure with `fault_ownership`.

The updated host runner (`307432fd0c90`) replayed all 360 functional and 306
CTest serial logs in §3.166 with the original outcomes. The three Debug presets
also ran `ctest --preset <preset>-test -R '^moss-framework-' -j 1` (13/13) and
`--workload resources --workload users.lifecycle` (six successful guests).
See `<preset>/ctest-protocol.log`, `framework/`, `guest-protocol/results.json`
and `protocol-replay.json`. No guest or catalog change was required. The
original nine-preset CTest matrix used the §3.166 runner, not this later host fix.
Replays of the 720 functional serial logs from catalogs 137 and 138 also
retained their outcomes. `end-replay-comparison.json` records two in-memory
variants of each new Debug guest log. All six logs with an explicit
`invalid_control` were rejected; omitting `reason` retained six valid legacy
outcomes without modifying the original logs.

A long `TMPDIR` caused four `AF_UNIX path too long` failures in the initial
host run (1,031 passed, four failed, one skipped). On the same root, actual
x64 Debug `resources` (`long-tmp-before`, image `5db539a99de0`) exited before
`ready` with QEMU's 108-byte path diagnostic. The [socket helper](scripts/qemu_sockets.py)
now checks the encoded length including the endpoint name. Only the private
control directory moves to `/tmp` when necessary. `long-tmp-after` passed with
the unchanged image. Host runner `5a2f833597e7` and socket helper `d7552a17d267`
passed all 16 Debug CTest resource and framework entries (`ctest-long.log`),
and `pvh-long-root/results.json` passed all 19 x64 Debug PVH scenarios. The
control directories were removed afterwards. `uv run python -m pytest -q -rs
-o addopts= scripts/tests` on the same long root passed 1,037 tests with one
Windows-only skip (`host-protocol-fixed.log`). Ruff and formatting passed.
The long-path tests ran on Linux only. No board or Windows execution is claimed.

The final host runner then passed the nine complete default selections
(`final-full/results.json`, 3,552 cases) and 315/315 serial CTest entries
(`final-ctest.log`, `final-ctest.xml`, 306 `final-ctest-guests` reports plus
nine reset probes). All used the unchanged §3.166 image identities. The three
Release runs with `--benchmark --workload bench.timer --workload bench.pipe`
produced six valid `bench-protocol` measurements. Offline replay rejected
all six when only `completion.reason` was changed to `invalid_sample` in memory.
These are reporting checks, not performance acceptance. The retained
`moss-lifetime139.gzzNpBGI.tar.zst` archive has SHA-256 prefix `41dfa6cd6624`.

### 3.168 Virtio flush latency under host write pressure (2026-12-31)

The `storage.virtio/sector_io` failures on ARM64 RelWithDebInfo (catalog 108), ARM64
Release (catalog 124) and RV64 RelWithDebInfo (catalogs 122 and 125) all stopped at
used index 9 while the flush was request 10.
The guest counted a full second with no stalled clock samples. The traced retries in
§3.142 measured host `fdatasync` at 5.925–734.232 ms and passed.

At `f0c4d256`, four background `dd if=/dev/zero of=build/tmp/<run>/stress<n>.bin
bs=4M count=64 conv=fsync` loops on the loop-mounted build filesystem reproduced
the failure in all six ARM64 Debug runs (image `647b819c334e`). With the previous
one-second completion deadline, all four RV64 RelWithDebInfo runs also failed.
Every serial log shows the archived signature, for example `completion timeout
ticks=10000000 frequency=10000000 stalled=0` and `op=4 expected=10 used=9`. Reset
then succeeded without quarantine. Under the same load, a 512-byte host write with
`conv=fdatasync` took 0.33–2.49 s. Eight of twelve probes exceeded one second.
The unloaded ARM64 case took 0.02 s.

QEMU completes a virtio flush only after the host `fdatasync`, so the driver reported
a slow but healthy device as failed. [Request completions](src/drivers/virtio_blk/src/virtio_blk.cppm)
now wait up to 30 seconds, the Linux block layer's default request timeout. Reset and
capacity handshakes keep one second. Under the same load, six ARM64 Debug
(`d24329c89173`), six RV64 Debug (`f9886715f950`) and four RV64 RelWithDebInfo
runs passed. The cases took 1.61–4.51 s, so each flush outlasted the old deadline.

Routine CTest still bounds each entry by 5 s. A host flush above about 4.5 s
therefore remains a harness timeout. x64 has no virtio-mmio disk path. These QEMU
runs do not measure SD card flush latency or physical durability. The reports are in
`moss-virtio-flush168.tar.zst` (SHA-256 prefix `f1548f831a94`), under the
`virtio-stress*`, `red-rv-rwdi*`, `fixed-stress-*` and `green-rv-rwdi*` directories.

### 3.169 File modes, owners and set-ID execution (2026-12-31)

[ADR-0074](docs/adr/0074-change-file-modes-owners-and-set-id-execution.md) replaces the
`ENOSYS` handlers in slots 39–41 with `chmod`, `chown` and `umask` and adds `fchmod` (194)
and `fchown` (195). Each Process starts with mask `022`. `open` with `O_CREAT` and `mkdir`
apply it, and `mkdir` now keeps `S_ISVTX`. Exec applies the image's set-user-ID and
set-group-ID bits to the effective and saved IDs. mlibc gained the five adapters, and
BusyBox gained `chmod`, `chown` and `chgrp`.

`users.libc/file_modes` and `users.busybox/chmod_chown` are new in catalog 141. The
permission case now clears the mask first because it depends on exact 0777 and 0042 modes.
`syscall_contracts/edge_paths` expected `EINVAL` for mode 01000. Under the new contract
it uses 010000. The first BusyBox fixture failed because this profile's `ls -l` omits
owners. It now uses `ls -ln`.

On top of `4d12076c`, the default functional selections passed 401 ARM64 Debug, 396 x64 Debug
and 396 RV64 Debug cases. The validation images were `b25b6d7122c5`, `645fdc6dfe69` and
`ba5d74d9c82c`. The x64 and RV64 Debug production boots passed (`run-ndlikc48`, `run-z6k5lz0f`).
The first ARM64 Debug boot (`run-q8u7kgcz`) ran alongside two other boot probes and three
Release builds. It reported `MOSS_PROCESS_ERROR wait` in the managed wait probe, whose
cancellation deadline is 20 ms. A serial rerun of the same image (`run-xti8k6j9`) passed.
This file-mode change does not touch that IPC path, but the cause of the first failure is
unconfirmed. After formatting, `users.libc` and `users.busybox` passed again on all three
architectures. The three Release presets built. Lint for changed sources on the three Debug
presets, Ruff, formatting and 244 host tests passed.

Symbolic links, managed-session permission policy and Pi runs remain open. The kernel
does not pass `AT_SECURE`, so static set-ID programs must not trust their environment.
The reports are in `moss-modes169.tar.zst` (SHA-256 prefix `edd0c8c4084d`).

### 3.170 Wall-clock time and file timestamps (2026-12-31)

[ADR-0075](docs/adr/0075-keep-wall-clock-time-and-file-timestamps.md) adds native clock ID 2.
It is the monotonic count plus an offset that effective root sets through slot 84. Inodes
record access, modification and status-change times. The native `stat` record grows to
72 bytes. Slots 196 and 197 set file times by path or descriptor. mlibc now supports
`CLOCK_REALTIME`, `clock_settime`, `gettimeofday`, `time`, `utimensat`, `futimens` and
`stat` times. BusyBox gained `date` and `touch`, and `ls -l` shows timestamps.

Catalog 142 adds `users.libc/file_times` and `users.busybox/touch_date`. Two older checks
encoded ID 2 as invalid under ADR-0073: `users.timers/invalid_arguments` and
`syscall_contracts/process_paths`. Both now expect reads of ID 2 to succeed and still reject
ID 3. Sleeps still reject ID 2.

On top of `0bb6e792`, the default functional selections passed 403 ARM64 Debug, 398 x64 Debug
and 398 RV64 Debug cases with validation images `8f58a3334c3c`, `48a06928ced2` and `9ed4099cf97c`.
The first full run failed only `process_paths` on each architecture because of the old clock check.
Serial production boots passed on all three Debug presets (`run-e17mem92`, `run-ir7b2ake`,
`run-niuhbra3`). After formatting, `users.libc`, `users.busybox`, `users.timers` and
`syscall_contracts` passed again on all three architectures. The three Release presets built.
Lint for changed sources on the three Debug presets, Ruff, formatting and 244 host tests passed.

No real-time clock driver is used, so every boot starts at the epoch. Absolute sleeps do not
follow wall-clock changes. `find` time filters stay disabled. Device and pipe inodes keep their
creation times. Pi runs remain open. The reports are in `moss-times170.tar.zst` (SHA-256 prefix
`7ef8f76f0d7a`).

### 3.171 Symbolic and hard links (2026-12-31)

[ADR-0076](docs/adr/0076-link-ramfs-names.md) replaces the `ENOSYS` handlers for `link`, `symlink`
and `readlink`. `lstat` no longer follows a final link. Path resolution follows up to 40 links,
splicing each target in front of the unresolved suffix, and a trailing slash forces following.
`O_NOFOLLOW` uses native bit `0x20000`, translated by mlibc on every architecture. `chown` and
`utimens` gained a no-follow flag for `lchown` and `AT_SYMLINK_NOFOLLOW`. Every ramfs name holds an
inode reference, so `unlink` drops one link count. BusyBox gained `ln` and `readlink`.

Catalog 143 adds `users.libc/links` and `users.busybox/ln_readlink`. In the first full matrix,
x64 Debug failed `users.libc/static_runtime` with exit 70 in five of five runs. The parent binary
from `b6c52e4d` passed against the new kernel. With the new binary, two consecutive
`sysconf(_SC_AVPHYS_PAGES)` samples differed by one page, and releasing the last three shared
frames measured two. The new cases had moved a cold instruction page into the measured
interval, as recorded in the [userspace lesson](src/userspace/LESSONS.md#warm-the-measured-instruction-path-before-counting-free-pages).
A warmed helper now measures the release. It still requires three frames and passed four reruns.

On top of `b6c52e4d`, the default functional selections passed 405 ARM64 Debug, 400 x64 Debug and
400 RV64 Debug cases with validation images `5d4d686e1c7e`, `d12fe6089ff7` and `418cf49b56f1`.
Serial production boots passed on all three Debug presets (`run-4w5_h1n7`, `run-d_rkigqr`,
`run-6iysa0d3`). Lint then rejected a nested conditional in the resolver. After that change and
formatting, `users.libc`, `users.busybox`, `vfs`, `syscall_contracts` and `users` passed again on all
three architectures. The Release presets built, and lint, Ruff, formatting and 244 host tests passed.

The ramfs directory limit of 64 entries and the global pools of 256 inodes and dentries also bound
links. `fchmodat` with `AT_SYMLINK_NOFOLLOW` still returns `ENOTSUP`. Dirfd-relative calls other
than `AT_FDCWD` remain unsupported. Pi runs remain open. The reports are in `moss-links171.tar.zst`
(SHA-256 prefix `45b9466f4ac9`).

### 3.172 Flushes on volatile files (2026-12-31)

[ADR-0077](docs/adr/0077-complete-flushes-on-volatile-files.md) replaces the `ENOSYS` handlers for
`fsync`, `fdatasync`, `sync` and `msync`. ramfs has nothing to write back. Pipes and character devices
reject `fsync` with `EINVAL`, and `msync` validates its flags, alignment and mapping. BusyBox gained
`sync`. Catalog 144 adds `users.libc/flush_calls` and `users.busybox/sync`.

On top of `ae827cee`, the default selections passed 407 ARM64 Debug and 402 x64 Debug cases.
RV64 Debug passed 400 cases. Its `users.busybox` guest reached the 60-second guest deadline during
`ln_readlink` after 28 completed cases, leaving one case unrun. During this run the host was running
unrelated VMs and builds, with a load average of about 38 on 24 CPUs and `some` CPU pressure averaging
30%. The same suite took 17.9 s in §3.170. Bisecting by checking out the §3.170 sources gave 28.0 s for
`users.lifecycle` against 26.8 s for `ae827cee` under the same load, so no source change slowed it. An
explicit `--guest-timeout 180` rerun passed all 29 BusyBox cases in 53.0 s. The default deadline is unchanged.

Serial production boots passed on x64 and RV64 Debug. ARM64 Debug failed `moss-process.elf
monitor-probe` in `run-jcmxo8bf` and again in `run-91nfgx6q`. The new mlibc functions had shifted the
static image. A build with two diagnostic `printf` calls passed (`run-sgt513dq`) with exactly three
resident pages released, which matches the cold-page interval in the
[userspace lesson](src/userspace/LESSONS.md#warm-the-measured-instruction-path-before-counting-free-pages).
The probe now repeats its non-inlined resident-memory sequence and measures only the second pass.
The exact three-page requirement is unchanged. Two ARM64 boots then passed.
The x64 and RV64 production boots passed again with the change (`run-69w2_f29`, `run-mukiuln8`).
After formatting, `users.libc` and `users.busybox` passed on all three Debug presets with
`--guest-timeout 180` under the same host load. The Release presets built. Lint, Ruff, formatting
and 244 host tests passed.

The handlers make no durability promise. A durable filesystem must add writeback and device flushes.
The reports are in `moss-flush172.tar.zst` (SHA-256 prefix `4896155cb353`).

### 3.173 Resource limits and CPU usage (2026-12-31)

[ADR-0078](docs/adr/0078-report-resource-limits-and-cpu-usage.md) replaces the `ENOSYS` handlers
for `getrlimit`, `setrlimit`, `getrusage` and `times`. The descriptor table enforces `RLIMIT_NOFILE`
for new descriptors, `F_DUPFD` and `dup2`, and fork copies the limit. Other limits report fixed
values and refuse changes. Processes record charged CPU at exit, and `wait` adds a reaped child's
total to its parent. All CPU time is reported as user time because Moss does not yet split it
by mode. mlibc reports 100 clock ticks per second.

Catalog 145 adds `users.libc/resource_limits` and `users.busybox/ulimit_times`. On top of
`07e12c94`, the default selections with `--guest-timeout 180` passed 409 ARM64 Debug, 404 x64 Debug and
404 RV64 Debug cases with validation images `7a811ae94a7c`, `dbffc66ad61a` and `548f5a4a37bb`.
The longer guest deadline matched the §3.172 host load, with a load average of about 33. Serial
production boots passed on all three Debug presets (`run-2c6oia7q`, `run-ikj173s9`, `run-f2y48ipc`).
Lint then required designated initializers and an assignment outside an `if` condition. After those
changes, `users.libc`, `users.busybox` and `vfs` passed again on all three architectures. The Release
presets built, and Ruff, formatting and 244 host tests passed.

User and system time are not separated, automatically reaped children are not counted, and `wait4`
does not yet return usage. Pi runs remain open. The reports are in `moss-limits173.tar.zst`
(SHA-256 prefix `d4a1cba6d7a8`).

## 4. 问题总表与当前状态

| 编号 | 优先级 | 审计主题 | 当前状态与下一步 |
| --- | --- | --- | --- |
| MOSS-001 | P0 | 内核映射 USER / W^X | 已关闭（3.30）；最终 U/S、W^X/RO/NX 结构检查和五类内核对象的 identity/direct-map 用户读写隔离均通过三架构九配置；Sv39、GICv3 同镜像补验通过。 |
| MOSS-002 | P0 | 用户域 / uaccess / 调试旁路 | 部分修复（3.13、3.20～3.21、3.31～3.39、3.42～3.46）；共享 uaccess/COW OOM、拥有型地址空间、软件 VM 事务、同步页租约、三架构 TLB 协议、双发布者交错、活动 root 拥有权/本核退休、首次 CPU 注册两顺序、单次 exec 输入版本绑定、缺页/unmap、缺页/fork 与 fork/unmap 交错及多线程 exec 失败关闭已补；完整共享 exec、异步页 pin 与完整并发验收未完成。 Stack guards survive later mappings. Synchronous VFS calls retain one image across copies. Partial writes preserve existing bytes after a fault. Whole pages beyond EOF stop kernel copies and raise `SIGBUS` on permitted direct access, including after live shrink. Overlapping ramfs transfers preserve the readable prefix and leave non-overlapping copies on the direct path (§3.164). Shared address-space teardown and board acceptance remain open. (§3.119, §3.127, §3.129, §3.134, §3.161) |
| MOSS-003 | P0 | 信号帧与特权状态恢复 | 已关闭（3.40）；修复注册栈容量越界，恶意帧、栈准入/撤销、内核哨兵及合法嵌套现场验收通过；不代表全部信号语义或共享 exec 协调完成。 |
| MOSS-004 | P0 | 堆与页表/PFA 所有权重叠 | 已关闭（`e7fe8c91`）；当前布局、活动页表树/早期表池及元数据哨兵、耗尽、坏布局启动拒绝专项验收通过，见 3.7。 |
| MOSS-005 | P0 | 启动保留区未排除 | 多 bank、保留洞、非对齐/重叠、容量/溢出及耗尽已验证；x64 PVH 非 RAM 保留、溢出、initrd 别名、重叠 RAM 和准入边界有真实启动验收（3.47～3.51）；低地址启动区仍保守保留，完整保留集合/回收及其他 PVH 异常表待补。 x64 rejected a final PVH table entry crossing 4 GiB (§3.148), empty and null tables, and a one-byte RAM overrun (§3.164). All six ARM64 and RV64 presets preserved an 8,193-byte DTB reservation both at zero free pages and after release (§3.160, §3.164). |
| MOSS-006 | P0 | 容器与使用者的所有权 | Locked containers replaced the old RCU wrappers. IRQ unregister drains callbacks and partial IPI registration rolls back. Commit `efcb72dc` removed the legacy IPC module. QEMU verified channel reuse after a backend exited or dropped a received Reply (§3.149, §3.154). Closing the last receiver failed only the queued caller, not the delivered Reply (§3.164). ARM64 GICv3, x64 `pc` and RV64 Sv39 without Sstc passed callback retirement in QEMU (§3.167). Verify hardware callbacks, isolated driver teardown and wider IPC interleavings. (§3.52–54, §3.76–77, §3.118, §3.149) |
| MOSS-007 | P0 | 跨 ISA TrapFrame / syscall 参数 | 部分实现（3.18～3.19）；有效原生帧、布局断言、六参数/GP/条件码与 native sigreturn 已通过九配置；全异常交错及完整扩展状态仍待验收。 The handler fork probe checks x64 XMM0–XMM15, all eight 80-bit x87 values, control, status, tags and MXCSR (§3.164), ARM64 vector and FP state, and RV64 thread-pointer state. KVM passed x64 SIMD exception isolation. TCG failed the same assertion. Complete exception and preemption interleavings. (§3.130–131, §3.141–142, §3.144, §3.149, §3.151) |
| MOSS-008 | P0 | 只读页被 COW 放宽权限 | 部分修复；只读 VMA、受控 OOM、多代 COW 与双 CPU fault 软件事务已有回归（3.16、3.31、3.33）；活动硬件 root 拥有权已有 3.38 验收，fault/unmap 夹具的提交页采样竞态已修复（3.55）；共享 exec/root 协调与完整并发 VM 生命周期仍待补。 Denied stale-COW writes preserve bytes, permissions and frame references. Concurrent COW OOM and a one-page retry passed on all three Debug builds. Sparse permission changes preserve inaccessible resident pages. Two CPUs retained the active root through OOM, retry, remote removal, reuse of the same frame and read-only remapping (§3.164). Denied first instruction fetch preserved the absent RW mapping and its counts (§3.159). Verify broader VM teardown and hardware. (§3.118, §3.127, §3.154) |
| MOSS-009 | P1 | RV64 fault 分类 / PPN | RV64 tests cover multiple PPNs, zero-allocation denials and sparse traversal on Sv39 and Sv48. Sv39 and Sv48 passed immediate frame reuse after remote unmap (§3.164). Verify additional retirement paths and firmware. (§3.118, §3.127) |
| MOSS-010 | P1 | 页表 clone/map 回滚 | The `users` suite checks FD, process and metadata allocation failures. `syscall_contracts/fork_page_failure_matrix` checks kernel-stack exhaustion and retry. Sparse operations restore frame counts. Clone failure preserves nonzero shared subviews. Clone rollback with a waiting unmap passed on inactive and active roots. Mutable exec rollback now covers the final page-table allocation on four-level targets and Sv39 (§3.158). Active-root rollback now covers page tables, kernel stack, COW and lazy-page handle copyout (§3.164). Audit remaining publication points and verify on hardware. (§3.118, §3.127, §3.130–131, §3.136–137) |
| MOSS-011 | P1 | 活跃 ASID 回绕重用 | 已关闭（3.23）；加锁的 1…255 活跃租约、耗尽错误、析构归还和 ARM64 广播失效已核对，内核边界测试及同 VA/跨 CPU 的 300 次用户复用在六配置通过。 |
| MOSS-012 | P1 | brk/VMA/PTE 权限生命周期 | 已关闭（3.24）；空堆、缩堆 PTE/ref/TLB 撤销、重新增长清零、增长冲突回滚及权限拒绝已在六配置通过；部分 munmap 与共享地址空间并发仍明确留在范围外。 |
| MOSS-013 | P1 | 对齐 / buddy / 释放契约 | 已关闭（`e7fe8c91`）；heap/PFA 对齐、释放归属、保留洞分段/耗尽专项验收通过；页引用并发不在此结论内，见 3.4～3.5。 |
| MOSS-014 | P1 | fork 用户现场与继承状态 | Fork preserves GP state, saved IDs, VM cursors, shared offsets and active signal state. Handler-fork tests cover ARM64 q0–q31/FPCR/FPSR, x64 XMM0–XMM15, all eight x87 registers, control, status, tags and MXCSR, and RV64 `tp` and `gp` (§3.158, §3.164). ARM64 fork also preserves TPIDR_EL0 and the upper bits of both vector lanes. The explicit SIMD case passed under KVM and failed under TCG. Verify remaining register combinations and hardware. (§3.124–125, §3.130–131, §3.141–142, §3.144, §3.149, §3.151) |
| MOSS-015 | P1 | exec 原子替换 | 已关闭（3.25）；全部可失败准备均在旧地址空间仍有效时完成，提交后才回收旧所有权；PFA 与六级 heap 失败、可变 ELF 快照及 FD 语义已在六配置通过。 |
| MOSS-016 | P1 | ELF 校验与分段策略 | 已关闭（3.26）；不可变 LoadPlan、checked arithmetic、严格拒绝 oracle、17 个畸形映像，以及非页对齐 RX/RW 的实际字节/零填充/最终权限已在六配置通过。 |
| MOSS-017 | P1 | 运行队列 / 迁移 / on-CPU | Deterministic checks cover RB reuse, duplicate enqueue, dispatch affinity, deferred redirects and parked budgets. The local load balancer test verifies that a second migration leaves the final eligible task on the source queue (§3.154). RR expiry survives outer unlock and is consumed once at the explicit safe point. A private queue had one dequeue winner (§3.159). A remote affinity change moved a running worker only at the unlocked checkpoint (§3.164). Trace the earlier x64 guest exit and verify contention and remaining preemption points. (§3.124–125, §3.131, §3.142) |
| MOSS-018 | P1 | wait/console 丢失唤醒 | Wait registration, interrupted waits, selected SA_RESTART calls and serialized console writes have tests. Pipe and console readiness, masked waits, descriptor sets, pending signal inspection and pause passed QEMU. Managed ash silent input, restored echo and input flushing before two readers passed QEMU. Draining with a competing writer, deferred modes and close during a blocked drain passed QEMU (§3.154). QEMU verified canonical Ctrl-D with buffered and empty reads, raw Ctrl-D and BusyBox `cat` (§3.158). Canonical Ctrl-U, silent discard and raw delivery passed (§3.160). After 32 launches the new pipe probe verified both lines, upstream status 7 and the next prompt (§3.164). Preserve earlier boot timeouts and check physical UART traffic under load. (§3.120–125, §3.138–140, §3.142, §3.150) |
| MOSS-019 | P1 | nanosleep / timer 生命周期 | Tests cover capacity, deadline overflow, EINTR, owner retirement, simultaneous cancellers and reuse while cancellation is in flight. Repeated cancellation preserves the peer's wait. The same timer fires exactly once more after both cancellers return (§3.154). A one-shot callback observed exit before owner release. A third CPU cancelled it and reserved the slot again (§3.157, §3.164). Native callers that discard the remainder now explicitly pass zero (§3.165). Extend cross-CPU teardown stress. (§3.124–125, §3.130–131, §3.141, §3.144) |
| MOSS-020 | P1 | 信号投递 / STOP/CONT/SIGCHLD | QEMU covers group signals and waits, STOP/CONT, handler fork, ordinary and managed `setpgid` across exec, and session admission. QEMU verified live, stopped and zombie adoption, automatic reaping in both exit orders, and preserved exit status. The action update retried handler, mask and flag changes separately (§3.164). Complete terminal ownership, foreground groups, other delivery races and board checks. (§3.124–125, §3.132–133, §3.142, §3.144, §3.146) |
| MOSS-021 | P1 | 信号状态生命周期 | 已关闭（3.23）；状态由 `Process` 拥有，fork/exec/exit 规则已核对，继承/重置及跨旧 256 槽边界的 300 次生命周期在六配置通过。 |
| MOSS-022 | P1 | 退出 FD 关闭 | The warmup checks EOF before reap. Catalog 139 passed 1,000 BusyBox workflows per preset (§3.167). Catalog 128 passed six core runs and six application runs of 10,005 BusyBox workflows each. RV64 Debug passed on retry 5 with the original inputs and deadlines. Investigate the first timeout; four interrupted retries remain separate. (§3.125, §3.140, §3.143–147, §3.152–153) |
| MOSS-023 | P1 | 退出换栈 / 连续执行停滞 | Catalogs 128, 129 and 139 each passed all six core runs on the first attempt (§3.152, §3.156, §3.167). RV64 Debug passed the application workload on retry 5. The original timeout remains unexplained (§3.153). Catalog 139 passed all 27 runs of 1,000 cycles across 1, 4 and 16 CPUs (§3.167). Catalogs 124–126 passed core stability earlier. Catalog 126 needed five restarts. It also passed 1,000 cycles at 1, 4 and 16 CPUs on nine presets after a 16-CPU RV64 Debug timeout and retry. Keep cycle-28 attribution, stack lifetime and board acceptance open. (§3.118, §3.125, §3.140, §3.143–147) |
| MOSS-024 | P1 | VFS 访问模式 / 引用 / offset | Shared offsets, 1,000 FD reuse cycles, one-image I/O, short writes, mount enumeration and snapshot lifetime passed QEMU. Two CPUs also raced for the last FD 1,000 times. Positioned I/O preserved the cursor across duplication and fork (§3.163). Sequential and positioned I/O preserved overlapping mapped data including short copies at EOF (§3.164). Verify longer hardware workloads. (§3.125, §3.127–131, §3.141) |
| MOSS-025 | P1 | pipe 阻塞与 EOF | Flagged publication, failed copyout, fork, exec and multi-reader EOF passed QEMU. A blocked 4,096-byte atomic write with 4,095 free bytes returned `EINTR` and left only the original byte before EOF. Two writers each preserved FIFO across four full records (§3.157). A streaming writer delivered 65,600 ordered bytes. Closing the reader mid-write returned a prefix and `SIGPIPE` (§3.164). Reads now copy at most two ring spans and retain the suffix on a short copy (§3.166). Verify longer load and hardware. (§3.124–125, §3.144) |
| MOSS-026 | P1 | 固定池回收与 pipe 回滚 | Tests cover allocation rollback, concurrent pool recovery and 128 races for the final PipeState. Both File allocations and FD reservations have failure tests. Both `pipe` and flagged `pipe2` rolled back a cross-page copyout fault at the last available inode and pipe, then succeeded with one returned page (§3.164–165). Repeat on hardware and extend concurrent pressure. (§3.125, §3.141) |
| MOSS-027 | P1 | x86 PVH / initramfs | 已关闭（3.22）；真实模块表/可用 RAM 范围、严格 newc、完成标记顺序及七场景生产 QEMU gate 已通过 Debug/Release。 |
| MOSS-028 | P1 | 真实内核测试与失败传播 | 框架已替换，覆盖待补；生产模块、串口协议及三架构自检已落地，断言失败后的报告分类（3.56）、验证输入/未运行套件负向验收（3.57）及 ARM64 `containers.smp` 重放入口（3.58）已补；历史因果和 T01～T12 仍待闭合。 The guest runs both Reply exit cases. Host checks reject missing tails and unsupported IRQ controller selections. Interrupted runs retained guest checkpoints and finalized JSON and JUnit in three Debug probes (§3.149). JUnit now agrees with the expected-fault result. The runner rejects two CPUs for the three-CPU signal fixture. QEMU image load errors propagated through all six Debug and Release CTest probes (§3.158). Injected x64 FP failures now report assertions after peer cleanup (§3.159). A failed local write no longer finalizes a successful report (§3.164). The runner also rejects one CPU for `users`, `users.ipc` and `users.console_irq` (§3.166). Contradictory terminal events and long Unix socket paths have separate host regressions (§3.167). Keep crash recovery, the RV64 Debug libc CTest timeout and remaining T01–T12 coverage open. (§3.118, §3.127–128, §3.144, §3.146) |
| MOSS-029 | P2 | 计时源和 ISA 能力 | x64 calibration reports typed failures for interval, overflow and spread checks. RV64 checks SBI TIME availability and results. RV64 rejected zero timer frequency in the kernel. OpenSBI stopped before kernel entry on the missing property. RV64 passed timer and frame checks with Sstc disabled on all three presets. Private FDT tests verify stale frequency removal, and native clocks reject unsupported IDs before copyout (§3.164). Verify missing-property handoff, clock accuracy and other firmware. (§3.124, §3.126–127, §3.148, §3.151) Preserve the historical §3.8 failure. (§3.124, §3.126–127) |
| MOSS-030 | P2 | 空成功 / 固定地址 / 假统计 | 已关闭（3.28～3.29）；MM/IPC 未实现操作显式返回 `NotSupported` 且无副作用，真实 create/destroy/stats/sync 使用实际对象，假压力/成功率/固定地址已移除；初始化有序发布且不再公开原始 singleton 借用。三架构九 preset 的契约回归和完整 CTest 通过。 |
| MOSS-031 | P2 | 核心边界与 ABI | 部分边界改善；启动/硬件/runner 已拆分，uaccess/TrapFrame/进程事务和共用 ABI 仍待收敛。 Preserve scheduler slots 22–24. Assertions cover `setpgrp` (26), `truncate` and `ftruncate` (54–55), `poll` (108), `setpgid` (188), `ppoll` (190), `sigpending` (191), `pread` (192) and `pwrite` (193). Independent C/C++ probes check 60 field offsets across eight structures and pin slots 154–155 and 178–179. Native clock IDs 0 and 1 share one monotonic counter (§3.164). Production delay callers now supply both `nanosleep` arguments (§3.165). Verify the remaining ABI contracts. (§3.118, §3.128, §3.154, §3.163) |
| MOSS-032 | P2 | 文档 / 状态 / 统计一致性 | 文档部分已更新；能力矩阵及历史/当前证据已分开，启动假成功已随 3.22 修复，MOSS-030 的假 MM/IPC 统计与成功契约已随 3.29 关闭；其余日志、skip 与完整验收仍未关闭。 §3.158 separates the original images, rebuilds, emulator failures and host tests. Production cancellation preserves guest exit and progress evidence (§3.162). The host checks interrupted JUnit publication, the shell's nonzero pipeline result (§3.164) and terminal event consistency (§3.167). Keep hardware and performance acceptance pending. (§3.118) |

001 已按 3.30 的当前页权限结构和用户异常隔离专项验收关闭，004/013 已按所列专项验收和修复提交关闭，011/021 已按 3.23 的当前实现复核和六配置专项验收关闭，012 已按 3.24 的红绿回归与六配置专项验收关闭，015 已按 3.25 的准备/提交事务、逐级真实压力与六配置验收关闭，016 已按 3.26 的 LoadPlan、畸形输入和边界页语义验收关闭，027 已按 3.22 的工作区修复和专项验收关闭，030 已按 3.28～3.29 的有序发布、显式 Unsupported 与九配置验收关闭；其余包含未完成验收的整项仍保持打开，有限子任务在第 11 节单独勾选。以下保留原始问题细节，避免修复后丢失回归依据。

## 5. 隔离与基础内存

### MOSS-001 · x64 内核页表允许用户态访问内核映射

**当前状态：已关闭（工作区，3.30）。** U/S 构造、三架构最终内核 W^X/RO/NX、直映别名及共享页表归属已修复，生产结构/生命周期检查见 3.11～3.12。3.30 补齐 text、rodata、data、活动页表和 MMIO 的用户态读写、identity/direct-map 双地址及异常后父进程/内核哨兵完整性验收，九配置与同镜像 Sv39/GICv3 补验通过。MOSS-002/003 的 uaccess、信号返回和并发 VM 生命周期不因本项关闭而关闭。

**原始审计证据（修复前）：** `src/hal/mmu/src/mmu_hal.cppm:392` 的 device block 和 `:410` 附近的 normal block 构造包含 `USER | WRITABLE | HUGE_PAGE`；`src/mm/src/mm-page_table.cppm:76` 的 x86 表项也传播 USER/WRITABLE。`src/process/src/process.cpp:276` 创建用户页表时复制低地址的内核 identity blocks。检查到的内核 PUD 块值包括 `0xe7`，上级表项也允许用户访问。

**原始影响：** 硬件权限链允许 CPL3 访问同一映射中的内核 RAM、代码/数据、页表或 MMIO。这里的问题是页表 U/S 权限错误，不是只有侧信道威胁模型下才需要讨论的 KPTI。原审计时 x86 用户态启动还有 MOSS-027 阻塞；当时没有执行 CPL3 攻击程序。

**修复：**

- 内核叶子映射必须为 supervisor-only；审计所有上级表和叶子，不要只改启动期临时页表。
- 将内核 text、rodata、data、MMIO 权限分别表达；可执行代码 RX，数据 RW 且 NX，避免整个大块可写可执行。
- 在页表构造接口区分用户映射与内核映射，调用者不能用默认属性意外获得 USER。

原 `make_normal_block()` 的 ARM64 大块未按 text/data 拆分权限，RISC-V 64 同时设置 READ/WRITE/EXECUTE；该 helper 已删除。3.12 先把用户页表创建/clone/free 改为按 VA 范围借用内核映射，再拆分最终页表；早期临时宽权限不再成为最终运行权限。用户 huge page 生命周期、COW 权限和分配失败事务仍属待办，不因共享内核子树的创建/回收通过而关闭。

**验收：** x86 用户态恢复后，用户程序读取/写入内核 text、data、页表和 MMIO 地址均产生可控用户异常，只终止该进程；合法用户页仍可读写。增加最终页表的 U/S、RW、NX 结构检查。权限语义参见 [Intel SDM Volume 3A](https://cdrdv2-public.intel.com/874249/253668-090-sdm-vol-3a.pdf)。

### MOSS-002 · 用户地址合法性不等于“找到一个 VMA”

**当前状态：** 第 3.13 节已补地址域、VMA 准入/跨段权限检查和字符串长度错误，删除 syscall 0 先 puts 后分发的旁路；3.20～3.21 补共享复制异常 fixup、VFS/信号迁移、输入/输出缺页 OOM 和跨页部分 I/O 回归；3.31 补受控父子生命周期的 COW OOM、重试与回收验收；3.32～3.34 补拥有型地址空间、软件 VM 事务、公共复制的版本绑定与同步页租约；3.35～3.37 补 ARM64 全 ASID 广播、x64/RV64 同步远程确认、关 IRQ 锁等待与原生 IPI，并验证活动 root 重映射、表页剪枝及两个 CPU 分别先获发布锁的确定性交错；3.38 补 CPU 实际安装页表根的独立拥有权、硬件切换后的本核退休与原生缺页版本绑定；3.39 补真实启动中首个辅助 CPU 的请求先发布/成员先注册两顺序及独立负向对照。公共复制现在先解析页面再使用受租约保护的内核物理别名；原生用户 VA 的异常 fixup 仍保留，并有独立跨页故障验收。完整共享 exec 的线程/root 协调、全部故障覆盖与并发 VM 生命周期未完成，整项不关闭。

**原始位置与事实（准入修复前）：** `src/kernel/src/syscall_table.cpp:56` 的 `validate_user_range()` 主要检查溢出及一个 VMA 的覆盖/标志；`:89` 和 `:104` 的复制为直接访存。`:1657` 的 `sys_mmap()` 接受用户给出的地址，但没有完整限制到架构用户地址域。`src/process/src/process-types.cppm:288` 的 `add_vma()` 没有承担地址域、有效区间等统一约束。

更直接的旁路在 `src/kernel/src/kernel_main.cpp:133`：系统调用 0 在正常 dispatcher 校验前，使用参数指针调用 UART `puts()`。因此，即使修复 `sys_debug_print()` 的普通 handler，这条入口仍可读取内核地址或因坏指针故障。

**影响：** 用户可以使一个内核可访问区间被软件登记成“用户 VMA”，随后通过内核态 copy 路径访问它；这不要求对应页对 EL0/CPL3 直接开放。已有内核 identity mapping 与任意 mmap hint 的组合尤其危险。跨两个合法相邻 VMA 的缓冲区又可能被当前单 VMA 检查错误拒绝。

**修复：**

1. 定义每个架构的 `UserAddressRange`：含规范地址约束、上下界、保留洞、内核 identity 区和 trampoline 保留区；所有创建/修改 VMA 的入口调用同一检查。
2. 对加法、对齐、长度取整做溢出检查；拒绝不支持的 flags，明确 hint 与 fixed 的语义。
3. 删除入口的未校验调试输出旁路；所有用户字符串采用有上限的复制。
4. 建立可恢复的 `copy_from_user` / `copy_to_user`，覆盖完整跨页/跨 VMA 区间，使用异常 fixup 返回 EFAULT。不能用“可能杀进程或 panic 的普通 load/store”冒充可失败复制。
5. 将页表是否存在、VMA 是否允许、地址是否属于用户域区分开：合法尚未驻留的用户页可以按策略缺页；已有 PTE 不得绕过用户地址域和权限策略。

**验收：** 对空指针、非规范地址、内核地址、末端溢出、跨页未映射、只读输出缓冲区、合法跨 VMA 缓冲区逐项验证。尝试先 mmap 内核地址再 copy 必须失败；错误用户指针不能导致全局 panic。

### MOSS-003 · 信号帧是用户输入，不能直接恢复为特权现场

**2026-09-21 更新：已关闭（工作区，3.40）。** 本轮补齐上述原生 ABI 的恶意帧和备用栈输入验收，并修复嵌套投递可写出注册栈之外的缺陷；九配置 CTest 43/43 通过。特权位净化、非法地址/格式拒绝、内核哨兵和合法嵌套 GP/标志/mask 往返均有真实用户态证据。共享 exec 协调、全部异常/抢占交错、完整信号语义与真机仍分别留在 002/007/020 及硬件验收中；下列旧地址和缺陷描述属于原始审计。

**2026-09-14 更新：** 原生帧、地址/状态净化及基本信号返回已实现（3.19），安全复制和帧写出/读回 OOM 已补（3.21）；下述原始风险不再等于当前仍能直接恢复任意特权状态。恶意/备用帧完整验收仍待完成。

**位置与事实：** `src/process/src/signal.cpp:128` 的 `setup_sigframe()` 用原始 `u64*` 解释陷阱帧，取 `[33]` 为用户 SP，直接 `memcpy` 写信号帧；备用栈地址加法、下减帧大小和可写性未完整校验。`:208` 的 `do_sigreturn()` 直接读取用户帧，只校验 magic，就恢复 PC、SPSR、SP 和通用寄存器。`src/boot/src/arch/arm64/start_arm64.S:894` 至返回段将这些值装入 ELR_EL1/SPSR_EL1 后 ERET。`src/kernel/src/syscall_table.cpp:1454` 的 `sigaltstack` 检查最小尺寸，未充分验证地址域和溢出。

**影响：** 用户可修改公开布局中的返回状态。magic 只能帮助识别格式，不能证明内容可信；用户可提供指向内核可写区的备用栈，或构造非 EL0 的返回状态。是否能直接执行用户页还受 PXN 等控制，但这不能阻止选择已有内核可执行地址，所以不能据此认为特权返回已安全。本次未执行提权利用。

**修复：** 先用 MOSS-002 的 uaccess 将帧完整复制到内核临时对象，检查后再一次性提交：PC/SP 属于有效用户域、对齐合规、返回模式强制 EL0、特权/中断控制位只能采用内核允许的状态；恢复掩码清除不可阻塞信号。备用栈的完整区间、溢出、帧空间和嵌套状态也必须验证。每个 ISA 的允许状态由该 ISA 实现，禁止共用 ARM64 数组下标。

**验收：** 伪造特权状态、越界 PC/SP、内核地址备用栈、只读/未映射栈、整数溢出、错误 magic 均只能导致明确错误或终止当前进程；内核哨兵内存不改变；合法嵌套和备用栈往返保留现场。ERET 恢复异常级别和状态的依据见 [Arm ERET 文档](https://developer.arm.com/documentation/100069/0606/General-Instructions/ERET?lang=en)。

### MOSS-004 · 运行时堆占用超过真正预留的内存

**2026-09-06 更新：已关闭，修复提交 `e7fe8c91`。** `f7768373` 将三个 `src/linker/kernel_*.ld` 的 heap 改为 8 MiB NOLOAD 预留；`RuntimeHeapAllocator::initialize_heap/expand_heap` 以 linker `heap_end()` 为上限，检查越界/回绕。现有 256 KiB 起始 arena 在预留区内，扩容不再吞并 PFA 页面。第 3.7 节补充区域间启动约束、真实元数据位置、活动页表树/early pool/链接表区的校验和以及重叠堆末端的负向镜像；六配置和多 bank 固件输入均已验证。原 4 KiB/256 KiB 重叠和下列地址仅属历史；大数 size/alignment 的专项结果见 MOSS-013。

**后续工作区修复：** 第 3.4 节覆盖预留堆耗尽、块内模式、独立 PFA 页哨兵和页计数；3.7 补全当前单 worker 下的区域布局、页表/元数据哨兵和失败启动检查。不将这些结果推广为多进程/SMP 引用正确性；完整启动保留集合仍属 MOSS-005。

**位置与事实：** 三个 BootImpl 分别在 `src/boot/src/arch/arm64/boot_impl.cpp:682`、`src/boot/src/arch/riscv64/boot_impl.cpp:260`、`src/boot/src/arch/x64/boot_impl.cpp:330` 用 `_heap_start` 初始化 256 KiB 堆。ARM64 链接脚本 `src/linker/kernel_arm64.ld:187` 只为 heap 保留 4 KiB，之后紧邻页表预留区。`src/mm/src/page_frame_allocator.cpp:178` 把 PFA 元数据放到 `_kernel_end` 后。

本次 ARM64 debug ELF 的实际符号：

```text
_heap_start                     0x403ec000
_heap_end / _pagetable_start    0x403ed000
_kernel_end / _pagetable_end    0x403fd000
运行时初始堆声称的结束地址       0x4042c000
```

因此，运行时堆声称拥有的 `[0x403ec000, 0x4042c000)` 确定覆盖链接保留的页表区域，并继续跨入 `_kernel_end` 后的 PFA 元数据范围。这证明所有权重叠，不表示这些字节在启动瞬间已全部被覆盖。

`src/mm/src/runtime_heap_allocator.cpp:22` 还设置连续增长上限；`:154` 的扩容调用 `:225` 的 `map_heap_pages()`，后者主要检查地址低于 4 GiB 和对齐便返回成功，没有从 PFA 取得页面，也没有建立相应的独占映射。

**修复：**

- 第一步先使链接脚本、BootInfo 保留区、PFA 初始化和初始 heap 大小一致。最小安全版本可以使用明确预留、不可扩容的静态 arena，并在耗尽时正确失败。
- 后续动态扩容只能取得有所有权的 PFA 页面，再映射到专用内核堆虚拟区；不得直接把后续物理地址视为可用堆。
- 页分配失败、映射失败均回滚；释放只能归还堆真正取得的页；把内存布局检查加入启动诊断。

**验收：** 初始堆、所有页表、PFA 元数据、可分配物理页区间两两不重叠；堆跨过当前 4 KiB、64 KiB、256 KiB 边界时页表/PFA 哨兵保持不变；耗尽返回失败而不是吞并邻接区域。修复此项前，长时间压力结果可能被基础内存破坏污染。

### MOSS-005 · 物理内存需要保留区集合，不能只用 kernel_end 切一刀

**2026-09-23 更新：部分验收。** `f7768373` / `83f5fa94` 已在 `platform.cppm::PlatformInfo`、`fdt.cppm`、PVH 解析和 `PageFrameAllocator::parse_memory_layout/initialize_free_lists` 传递实际 RAM、DTB/固件保留信息；metadata 放置及自由块发布会绕过 initrd/reserved ranges。第 3.5 节补齐真实耗尽、保留洞/非对齐/重叠、initrd 校验和与极值区间边界；3.6 进一步联合管理 kernel_end 以上的合格 RAM bank，覆盖乱序多段、相邻合并和后续 bank 安放元数据，当前布局与元数据/页表保护检查见 3.7。3.47～3.51 补 x64 PVH 非 RAM 保留区传递、重叠/溢出表、initrd 别名拒绝、重叠 RAM 与准入边界的真实启动验收。低地址启动数据尚未全部显式保留，暂不回收 kernel_end 以下；完整保留集合、回收及其他 PVH 异常表仍待补。

**当前实现：** `PageFrameAllocator::parse_memory_layout/initialize_free_lists` 按实际 RAM bank 建立可分配区，跳过 `kernel_end` 以下、initrd、固件/DTB 保留区及 PFA 元数据；x64 PVH 的非 RAM 条目现在也进入同一保留集合，initrd 与保留区别名会在启动早期拒绝。多 bank、保留洞、非对齐/重叠、耗尽及 initrd 后备数据校验已专项验证，见 3.5～3.7、3.47～3.51。

**剩余风险与工作：** `kernel_end` 以下仍整体保留，因为 PVH 低地址启动参数、AP trampoline 等活跃对象尚未全部进入显式集合。按启动协议补齐这些对象的所有权和保留区后，才可回收其余低地址可用页；initrd 也只能在后备引用解除或内容复制完成后归还。其他 PVH 异常表及真机固件交接仍需专项验收。

### MOSS-006 · 当前 RCU 容器既没有安全退休语义，也没有宽限期

**2026-09-23 更新：部分验收。** IRQ 描述符新增回调准入/注销同步：注销返回后，之前已取得描述符的回调不再持有注册者借出的 `context`；双 CPU 确定性交错和去同步红例见 3.52。硬件 IPI 部分注册失败会按已取得所有权回滚，见 3.53。IPC 服务/连接发布与注销事务见 3.54。实际硬件 IRQ 回调、动态驱动解绑及 IPC 进程清理/在途消息的复合生命周期尚未闭合。

**2026-09-06 更新：部分修复，工作区。** `c895c876` 的指针发布修复见 3.8；当前已删除 RcuList/RcuHashMap、读锁和回调池，使用 IRQ-safe LockedList/LockedHashMap，查找返回值副本或 shared_ptr。VMA、进程、WaitQueue、IRQ、驱动和 IPC 调用者已迁移；析构与可能重入的快照回调在解锁后执行，3.9 保留持有读者的红绿对照及真实双 CPU 交错证据。下列旧 RCU 源码是原始审计事实，不再代表当前实现；所有使用者的复合生命周期尚未验收，本项和 A4 仍不关闭。

**位置与事实：** `src/containers/src/containers.cppm:1075` 的 `RcuPtr::store_rcu/compare_exchange_rcu` 对替换下来的指针自动排队删除。`:1129` 的 `RcuList::push_front()` 把旧 head 接到新节点 next 后替换 head，于是**仍通过 next 可达的旧 head 被安排删除**。CAS 重试中对 next 的替换也混淆了发布与所有权释放。

`:937` 的固定回调池耗尽后直接处理回调，处理路径不等待读侧宽限期，极端情况下还同步执行删除。`:1007` 的读锁主要维护每 CPU 深度/屏障，没有证明所有旧读者退出的机制；查找还可能在 guard 析构后返回裸指针。检查到的运行路径没有正常的按宽限期回收闭环。

**影响：** 可达节点被释放、读者访问已释放对象、多个指针位置对同一对象重复承担删除责任；扩大回调池或增加定时 drain 只能改变触发时间。**不能先加周期性 drain 来“补齐 RCU”**，这会更早执行错误退休。

**修复：** 当前推荐使用锁保护的拥有型链表/映射，明确容器拥有节点、查找者借用的有效期和删除位置。原子指针只负责发布，不自动拥有被替换对象。如果未来确需 RCU，再单独实现 unlink → 等待已存在读者退出 → reclaim，并定义写者串行化、CPU 迁移及引用外逸策略。参考 [Linux RCU 基本契约](https://cdn.kernel.org/doc/html/latest/RCU/whatisRCU.html)。

**验收：** 连续插入 A/B/C 后全部可达且无删除；删除一次只析构一次；读者持有期间不可回收；超过 512 次发布/退休仍正确；并发增删查有可重复交错测试。修复需覆盖所有使用该基础容器的拥有者，不能只修改一个调用点。

### MOSS-007 · 陷阱帧新增参数没有贯穿三个架构

**2026-09-14 更新：** `3461c749` 已将三 ISA 改为原生帧单指针入口并完成 3.19 的寄存器/信号正常路径验收；下面的第八参数/ARM64 共用数组描述仅保留为历史根因。

**2026-09-06 更新：部分实现，入口契约仍未完成。** x86 已显式压入第八参数，但值是 `$0`，不是 TrapFrame；RV64 入口恢复 CPU 身份/用户 gp/tp 的代码已补，调用 dispatcher 前仍仅安排 a0～a6。`signal.cpp` 没有改成按 ISA 的帧访问。基础 syscall 和 fork/exec 通过不能关闭信号/完整寄存器返回任务；不要再把“x86 少压一个参数”当唯一剩余修复。

**位置与事实：** `src/abi/src/abi.cppm:84` 和 `src/kernel/src/kernel_main.cpp:133` 的系统调用处理入口已有第八个 `trap_frame` 参数。ARM64 入口 `src/boot/src/arch/arm64/start_arm64.S:876` 传入当前 SP；RISC-V 64 的 `src/kernel/src/arch/riscv64_syscall.S:417` 只安排 a0–a6，没有把 a7 改成帧指针；x64 的 `src/kernel/src/arch/x64_syscall.S:91` 只安排第七个栈参数，缺少第八个参数。

与此同时 `src/process/src/signal.cpp:136` 一律把该参数解释为 ARM64 的 34 个槽位。RISC-V 64 信号测试在读取这里时出现 `stval=0x116`，与错误参数被当成指针的路径吻合。

**修复：**

- 为每个 ISA 定义自己的 `TrapFrame` 和编译期偏移校验；汇编入口保存完整用户状态，准确满足 C 调用约定、栈对齐和全部参数传递。
- `SwitchContext` 仅表示内核调度切换现场，不能代替用户异常现场。
- 共同代码通过 `user_pc()`、`user_sp()`、`set_syscall_result()`、`sanitize_user_return()` 等小接口操作，布局转换由架构层承担。
- 信号 trampoline、sigreturn 以及 fork 用户返回都按 ISA 实现。当前 exec 中写入的 ARM 指令序列不能在 RISC-V 64/x86 被当作通用信号返回桩。

**验收：** 每架构用全部参数和哨兵寄存器往返系统调用；触发信号前后验证通用寄存器、PC/SP、返回值、合法状态位；RISC-V 64 basic signal 不再读取低地址假指针；x86 缺失栈参数有结构性回归检查。

## 6. 虚拟内存、分配器与加载

### MOSS-008 · COW 不能把原本只读的页变成可写

**位置与事实：** `src/mm/src/page_table.cpp:196` 的 `clone_user_page_tables()` 对有效叶子统一设置 COW 并清写权限，没有先区分原本只读与可写私有页。`src/mm/src/page_fault.cpp:346` 的 `try_cow_fault()` 主要看 COW 位，成功后给页恢复可写，没有先检查 VMA 是否允许写。

**影响：** fork 后向代码或只读数据写入可能被解释为合法 COW，从而绕过原本的只读保护。这与“COW 是否节约内存”无关，是权限提升问题。

**修复：** 仅对原本可写且允许私有复制的映射建立 COW；原本只读页保持只读共享。故障入口携带读/写/执行类型，COW 仅接受合法私有 VMA 的写保护故障；页引用计数、PTE 更新和 TLB 失效作为同一受锁保护的状态变更。

**验收：** fork 前后写 text/rodata 都失败；写私有数据只改变写入方；多代 fork、引用计数为 1 的快速路径、同时写故障及分配失败均不放宽只读权限。

### MOSS-009 · RISC-V 64 缺页必须区分“没有页”和“已有页但权限不符”

**位置与事实：** `src/mm/src/page_fault.cpp:604` 的 RISC-V 64 路径先尝试 demand paging，再尝试 COW。demand 路径并不以“叶子不存在”为充分前置条件，可能重新分配/填充页面；`src/mm/src/page_table.cpp:458` 的 `map_user_page()` 又允许覆盖已有项。`:346` 的共用 COW 路径在替换物理地址时直接把 `new_pa & PTE_ADDR_MASK` 写入 raw PTE，但 RISC-V 64 PPN 编码与 ARM/x86 的地址字段不同。

**影响：** COW 写故障可能先被当作首次映射，丢失已修改的栈/数据并漏掉旧页引用；错误 PPN 会指向错误物理地址。执行权限故障如果被重复当作 demand fault，还可能反复分配而不消除真正原因。

**修复：** 根据异常原因和页表 walk 结果生成明确的 `FaultInfo`：访问类型、来源特权级、页不存在或权限错误。仅缺页进入 demand；合法 COW 写故障进入 COW；其他权限错误终止用户访问。所有 PTE 编解码调用对应 HAL 构造函数，禁止在共用代码手工拼某一 ISA 的地址位。

**验收：** 已修改匿名页 fork 后分别写入仍保留原内容；执行 NX、写 RO、读 PROT_NONE 不新增替代页；PTE 编解码对多个物理地址双向一致；旧页引用在覆盖/失败路径正确变化。编码及访问检查依据见 [RISC-V 64 Supervisor 规范](https://docs.riscv.org/reference/isa/priv/supervisor.html)。

### MOSS-010 · 页表克隆失败不能以“部分成功”发布子进程

**位置与事实：** `src/mm/src/page_table.cpp:196` 的克隆接口返回 void，分配失败只能提前退出当前路径；调用者无法可靠获知未复制完整的子页表。过程中还已经修改父 PTE/COW 和引用计数。`src/mm/src/page_table.cpp:458` 的映射路径也没有完整地区分中间 block、table、空叶子和替换叶子。

**影响：** fork 可以成功返回一个缺失映射的子进程；半初始化页表、错误引用和父页权限修改难以回滚。把有效 block 当 table 继续走还可能把普通映射内存解释成页表。

**修复：** `clone_address_space()` 返回显式 Result 和尚未发布的地址空间；记录新分配表页、取得的页引用及父权限改动，失败统一回滚。walk 返回类型化结果，遇到 block 时显式拒绝或拆分；映射默认要求空叶子，替换必须使用承担旧页释放/TLB 责任的专用操作。

**验收：** 在第 1…N 次页分配逐点注入失败，fork 返回 ENOMEM，父进程仍可读写原数据，页/引用计数回到基线；不出现半初始化可运行子进程。对 block/table 冲突有拒绝或正确拆分用例。

### MOSS-011 · ASID 是地址空间租约，不是可以直接回绕的计数器

**2026-09-19 更新：已关闭（工作区 3.23）。** 当前实现已改为加锁的活跃租约表、显式耗尽、地址空间析构归还和 ARM64 广播失效。`asid_leases` 的 255 个活跃标签边界以及用户态 300 次同 VA/CPU0—CPU1 复用在当前三架构 Debug/Release 均通过。下面是原始审计事实与修复要求，不能再当作当前实现描述。

**原始位置与事实：** `src/process/src/process.cpp:256` 用 1…255 分配 ARM64 ASID，回绕执行本地 `tlbi vmalle1` 后从 1 重用。它不证明旧 ASID 的拥有者已经退出；其他 CPU 的 TLB 也不由该本地失效覆盖。

**影响：** 两个仍存活地址空间可得到相同 ASID；旧进程之后仍能重新填充该标签的 TLB。即使回绕瞬间全局 flush，也不能单独解决存活拥有者冲突；并发回绕还需额外序列化。

**修复：** 最小实现使用有锁的活跃 ASID 分配/释放表，直到地址空间销毁才归还，并在重用前完成所需 CPU 的失效；资源耗尽明确失败。若需要超过硬件标签容量的并发地址空间，再采用 generation 与每 CPU 激活协议，不要只放大计数器。

**验收：** 保持多个进程存活，累计创建超过 255 个地址空间；同一 VA 放不同模式并反复切换、迁移，内容不能串扰；销毁/重用及并发分配无重复活跃租约。

### MOSS-012 · VMA 修改必须同步改变页表和访问能力

**原审计位置与事实（修复前）：** `src/kernel/src/syscall_table.cpp:1782` 的 brk 缩小主要修改 VMA 端点，没有同步解除已驻留 PTE、引用和 TLB；增长没有完整的相邻映射冲突事务。demand fault 对读/执行限制的表达也不完整，例如 flags 为零的 PROT_NONE 区仍可能得到可读映射。

**影响：** 缩小后已映射页仍可访问，重新增长可能看到旧内容；VMA 与硬件实际可访问范围不一致。VMA 是授权策略，不应成为与页表互不约束的记录。

**修复：** 集中实现 VMA 与页表的 map/unmap/resize 操作，检查相邻区间、页边界和访问类型。brk 释放完整离开有效范围的页，更新引用并完成 TLB 失效；部分页按已定义的 ABI 处理。PROT_NONE 不可通过 demand paging 获得可读页。

**边界：** 当前 munmap 只处理完整匹配 VMA 可以作为明确声明的研究内核限制；如果尚不支持部分拆分，应明确拒绝，不必为追求 POSIX 名称一次实现复杂合并树。但任何声称成功的操作必须与实际访问能力一致。

**验收：** 缩小跨页后访问释放页故障，重新增长按约定初始化；增长撞到 mmap/stack 被拒绝；NONE/RO/RW/RX 的读写执行组合逐项验证；失败不部分改变 VMA。

**2026-09-19 工作区更新：已按当前模型关闭。** 3.16 已让 demand fault 在分配前按读/写/执行检查 VMA，覆盖只读 COW、PROT_NONE 与 NX；3.24 又把固定空堆、整页缩堆的 PTE/TLB/引用撤销、重新增长清零及 mmap 冲突无部分提交做成红绿回归，并在三架构 Debug/Release 通过。部分 munmap 仍明确拒绝，页内 brk 缩小保留所在页；共享地址空间并发事务不在本项关闭范围内。

### MOSS-013 · 分配器对齐与伙伴系统边界需要成为显式不变量

**2026-09-06 更新：已关闭，修复提交 `e7fe8c91`。** `PageFrameAllocator::initialize_free_lists` 循环选择符合物理地址对齐、剩余长度和保留区约束的 order。heap 修复及五项用例见 3.4；PFA 原分配头/order、所有页的引用/标志、完整范围检查及两项真实套件见 3.5。六配置 CTest 与 ARM64/RV64 固件边界检查已通过本项所列对齐、错误释放和保留洞后的分段/耗尽验收。此结论不覆盖页引用 API 自身的并发/下溢或完整 COW 生命周期；那些仍需 008～010/028 验收。

**位置与事实：** `src/mm/src/runtime_heap_allocator.cpp:57` 的 aligned allocation 主要对尺寸取整，却返回 header 后的地址，不保证返回指针满足大于 header 对齐的请求，也未完整检查对齐是否为 2 的幂和算术溢出。`src/mm/src/page_frame_allocator.cpp:238` 初始化空闲块遇到不对齐时只降一次 order，不能保证任意起始 PFN 对该 order 对齐；`:120` 的释放检查不足以证明地址、order 与原分配完全匹配。

**影响：** 页表、SIMD 或其他对齐对象可获得错误地址；伙伴 XOR/合并逻辑建立在无效块边界上；错误释放可破坏相邻分配。

**修复：** 对齐的是用户返回地址，保存可恢复原块的元数据；所有 size/align 运算检查溢出。初始化空闲区时循环选择满足起始对齐与剩余长度的最大 order；释放验证分配头、order、范围和状态。内部可信快速路径也应有 debug 断言和清楚的调用契约。

**验收：** 覆盖 8/16/64/4096 等对齐，非法对齐与大数溢出；非大块对齐的 RAM 起始、保留洞后的分段、拆分/合并至耗尽；重复释放和错误 order 被检测，不能污染空闲链。

## 7. 进程、调度、阻塞与信号

### MOSS-014 · fork 应复制用户执行状态，不应复制再清空内核切换现场

**2026-10-18 更新：** ARM64 fork 直接快照调用线程实时 q0～q31、FPCR、FPSR；
不能复制上次切换遗留的 CpuContext。扩展原有汇编探针，使父子进程在任何 exec/C 调用前
检查两个向量半部和非默认控制/状态值，再恢复调用方 ABI。旧内核在 QEMU 与 Pi 3B+ 均于
fork_registers 失败，修复后两者通过；catalog 升至 v9，旧 GP-only 覆盖不能充当新基线。
完整继承表和其他扩展状态仍开放。

**2026-09-07 工作区更新：** x86 legacy FP 的实时 fork 快照、切换恢复和 exec 默认化已补，限定状态及红绿证据见 3.14。完整继承表、其他 ISA 扩展状态、信号及 OOM 回滚仍未完成。

**2026-09-06 更新：部分实现。** `f7768373` 的 `sys_fork` 已提取 x86 PC/SP、RV64/x86 GP 寄存器；首次运行先在新内核栈保存完整 CpuContext，再经架构 trampoline 返回用户态。三架构 `validation.c` 的一次 fork/exec/exit/wait 已通过。尚需 fork 不立即 exec 的快照验证、VM 元数据/凭据/信号继承、FP/SIMD 状态与资源失败回滚；共用 syscall 仍手写架构槽位。

**原始位置与事实（修复前）：** `src/kernel/src/syscall_table.cpp:238` 的 fork 初始化用户 PC/SP 为 0；ARM64、RISC-V 64 有部分提取，x86 路径没有补齐用户 PC/SP。RISC-V 64/x86 的部分处理复制内核保存上下文，但 `src/process/src/process-scheduler.cppm:1874` 的首次运行路径重新清空上下文并只重建部分参数寄存器。这不是对父用户寄存器现场的完整克隆。

原始审计时 fork 对 VMA 有复制，但未完整继承 `brk_base/brk_current/mmap_next` 等 VM 状态，以及凭据、信号动作/掩码/备用栈。当前源码已有这些 VM 游标复制；剩余属性须按继承表继续核对，不沿用原始缺项当作当前源码结论。

**影响：** 子进程的 PC/SP、调用保存寄存器或堆状态可能不符合父进程观察到的 fork 语义；x86 子进程可能从 0 地址开始。当前 shell 的“fork 后立即 exec”会掩盖许多寄存器和进程属性继承错误。

**修复：** 在 MOSS-007 统一入口后，使用架构 `clone_user_frame()` 复制完整用户现场，只改子返回值为 0，父返回值为 PID；为子任务准备独立的内核首次返回桩。制定进程属性继承表：哪些复制、哪些共享引用、哪些重置，并据此复制凭据、VM 元数据、FD 引用及信号状态。

**验收：** 子进程不立即 exec，直接验证栈局部变量、全部约定寄存器、堆当前位置、映射游标、父子返回值、FD 共享偏移和信号动作；扩展状态按支持能力做独立用例。只有 hello 成功不能关闭此项。

### MOSS-015 · exec 必须先准备新地址空间，再提交替换

**2026-09-19 工作区更新：已按当前单线程进程/独立地址空间模型关闭。** `sys_execve` 现在先快照用户输入与可变 ELF，构造独立地址空间、VMA、页表和用户栈；只有全部可失败步骤成功后才切换页表并转交所有权，随后执行 close-on-exec、进程名和信号状态提交。PFA 各级与参数、可变映像对象/控制块/字节、地址空间、部分 VMA 六级 heap 失败均有真实压力回归，旧 AS/root hash/name、栈 canary、FD offset 和完整资源基线保持，详见 3.25。以下位置与影响保留为修复前审计证据。

**原始位置与事实（修复前）：** `src/kernel/src/syscall_table.cpp:441` 的 exec 在所有新资源确认可用前就释放旧页表；进程名等状态也在加载完全成功之前发生变化。部分失败分支直接把线程标为 Terminated、出队、调度，没有统一走进程 Zombie、父等待者唤醒和资源关闭路径。

**影响：** 本来应返回错误的 exec 失败会毁掉仍可运行的进程；父进程可能等不到一致的退出事件；不同失败阶段遗留不同资源。失败处理若只是继续追加 `delete/free`，仍难保证闭环。

**修复：**

1. 在旧地址空间仍有效时复制路径、argv 等用户输入，进行完整大小检查；超限明确返回 E2BIG。
2. 准备 `ExecImage`：验证后的 ELF、独立新地址空间、栈/参数、架构返回桩及所需文件引用。
3. 所有可失败工作结束后，在受控点一次性交换地址空间和用户现场，再释放旧资源。
4. fork/exec/exit 的资源转换用少数明确接口完成；不可恢复失败必须进入统一退出路径。

**验收：** 不存在文件、损坏 ELF、参数过大、每一级分配失败都保留原进程继续运行能力；成功 exec 后旧页全部回收，继承 FD 按已声明语义保留。不要用“exec 一律关闭全部 FD”修补退出泄漏。

### MOSS-016 · ELF 映射需要按文件区间和页权限生成加载计划

**2026-09-19 工作区更新：已按受支持的固定地址静态 ELF 子集关闭。** `build_load_plan` 一次完成 header/program-header、文件/用户范围、加法回绕、标志、对齐、保留区、LOAD 页重叠、入口及 file-backed TLS containment 校验；VMA 只读消费计划。17 个畸形映像使用严格拒绝 oracle，独立非页对齐 RX/RW 映像核对实际前缀/文件/BSS/页尾字节及 RX/RW 最终权限，六配置报告均为 28/28 exec case 通过，详见 3.26。PT_INTERP/PT_DYNAMIC、共享 LOAD 页和内核 TLS 初始化不属于已支持能力。

**2026-09-07 工作区更新：** 自有 userspace ELF 已按页分离 RX/R/RW，包含 x86 large-model 段；外来 ELF 的以下加载器问题仍未修复，不以约束构建产物替代输入验证。

**位置与事实：** `src/kernel/src/kernel-elf.cppm:81` 检查 ELF 基本标识和部分 program header 范围，但没有完整覆盖 `e_phentsize`、所有加乘溢出、每段文件范围、`filesz <= memsz`、用户地址域、对齐和入口可执行性。`src/kernel/src/syscall_table.cpp:441` 的加载还存在最多若干段的固定处理和重叠时聚合策略：用总区间及合并权限表示多个段，隐含文件偏移与虚拟地址具有相同平移关系。

**影响：** 合法但布局不同的 ELF 可能映射错误；BSS、非页对齐段的页内内容和跨段空洞不能由单一 backing offset 正确表示；简单 OR 权限可能把较大区域变成 RWX。忽略 `add_vma()` 的失败还可能让日志与实际映射不一致。

**修复：** 生成不可变的 `LoadPlan`，对每个段进行 checked arithmetic 和文件/用户域校验。对边界页明确来自文件的字节区间、零填充区间及最终权限；重叠规则不支持时返回 ENOEXEC。允许暂时只支持有限 ELF 子集，但必须验证并明确拒绝其余情况，不能静默截断或错误聚合。入口必须落在允许执行的有效用户映射内。

**验收：** 用独立构造的小 ELF 覆盖 header 截断、错误 entry size、整数溢出、filesz 大于 memsz、文件越界、内核地址、非页对齐、不同 VA/offset 平移、BSS、边界页重叠、过多段和 RWX 冲突。检查实际字节及最终页权限，而不只检查“exec 返回成功”。

### MOSS-017 · 调度器缺少从运行、入队到迁移的统一所有权协议

**2026-10-18 源码复核：** 当前已有 `task_transition_lock_` 下的取任务/迁移、
出队当前任务和保存 continuation 后交接，以及 `migration_current_owner` 回归。
下面保留原审计位置作为历史；3.110 已补 try-lock 抢占计数配对，
3.111 接通统一用户返回的 `check_need_resched()`，保留不安全上下文的请求。
3.112 减少无请求路径工作并完成该返回点的局部 Release 真机对照。
3.117 将两个共享周期扫描字段限定为 CPU0 拥有，并补真实四核红绿回归；
额外十六核首次锁等待超时及原始现场保留，未将它与历史超时合并归因。
内核态 IRQ 返回、最外层抢占恢复、完整交接交错与性能验收仍未闭合。

**原始位置与事实（修复前）：** `src/process/src/process-scheduler.cppm:407` 的入队会初始化节点，缺少足够的重复入队防护；`:452` 选中任务后返回裸指针并解锁，之后另行出队。`:1156` 的公共入队路径在队列操作后再更新部分线程状态。`:1630` 的 tick 在旧任务现场完全切换保存前将其重新放回可被选择的集合。

`src/process/src/process-load_balancer.cppm:124`、`:260` 的迁移/窃取分开进行选择、出队、入队，没有一个同时保护来源、目标和任务拥有者的转移事务；迁移路径也没有完整落实目标 CPU affinity 检查。

**影响：** 竞争时可重复出队、双 CPU 选择同一任务、破坏红黑树节点或把尚在旧 CPU 执行的任务交给新 CPU。现有一次 SMP hello 成功不能覆盖这些交错。

原始审计时 `check_need_resched()` 为空；3.111 现在在用户返回时消费安全的调度请求。
`preempt_enable()` 仍只减少计数，不在任意锁释放处调度；非用户返回安全点仍待单独审计。

**修复：**

- 定义任务状态与所有权：Sleeping/Stopped 不在运行队列；Runnable 只在一个队列；Running 只由一个 CPU 拥有；切换保存完成之前不能被其他 CPU 运行。
- 提供在队列锁内选择并摘取的 `take_next()`；迁移按固定 CPU 锁顺序进行，并再次检查 affinity、状态和拥有者。
- 明确 `on_cpu` 清除及切换完成的发布时机；将 CPU、队列归属和状态一起发布。
- 在安全的 IRQ/syscall 返回路径及最外层抢占恢复点处理调度请求，禁止持有不允许调度的锁时切换。

**验收：** 以可控 hook 强制两个 CPU 同时选择/唤醒/迁移同一任务，检查每个任务最多一个运行者；持续检查队列节点、计数与 RB 不变量；绑核任务永不越界；高优先任务的唤醒延迟有上界。现有插入/删除红黑树平衡实现应保留，不应按旧 TODO 再写一套。

### MOSS-018 · 检查条件、登记等待和进入睡眠必须是一个协议

**2026-09-23 更新：部分修复，见 3.41、3.59～3.60、3.62～3.65。** `sys_wait4()` 已在准备睡眠后登记 waiter 并重查 Zombie；child exit 在登记前完成唤醒的双 CPU 交错及 wait EINTR 已通过红绿对照。console 的检查与登记由锁串行化，支持多个 waiter 和待处理信号唤醒；真实 RX 排队窗口、双读者及跨 CPU IRQ/登记交错均已有回归。SA_RESTART 的限定重启子集已补；历史 SMP 超时因果仍待确认。

**原始位置与事实（修复前）：** `src/kernel/src/syscall_table.cpp:988` 的 wait4 先扫描 Zombie，再登记等待和改变状态；子进程可在这段窗口退出，使唤醒早于有效等待登记。`:2695` 的 console 阻塞路径也把缓冲区检查、状态/队列修改和单个 `blocked_reader` 注册分开；另一个 CPU 的 RX 可穿过窗口，且单指针无法支持多个等待者。

原先 wait4 先 reap 后复制 status 的问题已在工作区修复：现在先 copyout，成功后才提交回收。`users/wait_status_rollback` 的旧实现失败及 16 次错误重试/回收回归见[当前验收记录](docs/kernel-validation.md#continued-acceptance-on-2026-09-15)。该次修复未关闭原子等待协议；随后 EINTR 见 3.60。 Limited restart for waitpid, pipes and console reads is covered in §3.65.

**修复：** 为条件变量对应的等待队列定义原子协议：持锁检查条件 → 登记等待者和状态 → 安全释放并调度；唤醒方在同一协议下发布条件。醒来后重新检查条件并识别退出、数据、信号或超时原因。console 使用多等待者队列。wait 先保证输出可交付或保留可重试的退出结果，再完成不可逆 reap。

**验收：** 在检查条件与登记等待之间强制 child exit/RX；每次都能结束等待。覆盖“事件已经发生后才调用 wait”、多个读者、信号中断、坏 status 指针后再次 wait。不能用固定 sleep 避开竞争窗口作为修复。

### MOSS-019 · nanosleep 和定时器缺少可失败、可取消的生命周期

**2026-09-23 更新：部分修复，见 3.61。** `sleep_until()` 已使用 prepare/arm/commit/synchronous cancel 交接，timer 满队列错误和 deadline 溢出有处理；`clock_getres` 已在默认 `users.timers`。捕获信号的 EINTR 和相对剩余时间通过九预设红绿验收；更多跨 CPU 时序仍待验证。下面的旧位置属于修复前。

**2026-09-15 工作区进展：** 下述原始缺陷中的三 ISA 实际切换、先 Sleeping 后 arm、队列容量 Result 和 in-flight callback 同步取消已修复并回归；三 CPU 持有回调的负向注入能检出提前返回。跨 CPU 上下文交接与信号中断仍待闭合，不能整体关闭。证据见[当前验收记录](docs/kernel-validation.md#continued-acceptance-on-2026-09-15)及该节之前的定时器记录。

**位置与事实：** `src/kernel/src/syscall_table.cpp:2225` 在任务进入 Sleeping 前启动定时器，若提前到期，回调可能看不到应唤醒状态。实际切换代码仅在 ARM64 条件分支；x86/RISC-V 64 可在已改为 Sleeping 的情况下取消定时器并返回。

`src/timer/src/timer.cppm:373` 的固定队列满时直接返回，但启动接口没有向调用者报告失败，定时器可能已被标为 active；`:420` 的到期处理从锁内取出回调、锁外执行，取消并不自动等待已取出的回调结束。nanosleep 使用局部定时器及当前任务指针，返回与正在执行的回调需要额外生命周期保证。

**影响：** 无法被唤醒的睡眠、立即返回却保留错误任务状态、信号中断与定时器回调交错造成的悬空访问。取消链表节点不等于取消正在执行的回调。

**修复：** 与 MOSS-018 共用阻塞协议；让各架构调度切换通过统一接口发生。`start_timer()` 返回 Result，容量满和 deadline 溢出必须可见；采用同步取消或受引用保护的回调上下文，明确不能同步取消的中断上下文限制。无需立刻改成复杂定时器树，先保证当前有界队列行为正确。

**验收：** 零/极短 sleep、最大队列容量及第 257 个请求、取消与触发交错、信号中断、CPU 迁移；三架构测得真实阻塞及恢复，线程状态与队列一致，栈上回调对象离开作用域后无访问。

### MOSS-020 · 信号正常演示通过，仍不代表投递和返回语义正确

**2026-09-23 更新：部分修复，见 3.19、3.41、3.60～3.61、3.65～3.74。** handler 参数/返回值已有回归；默认 `users.signals` 已包含 SIGCHLD 基本断言、pipe/console 中断与部分传输、wait EINTR，`users.timers` 已包含 nanosleep EINTR。SA_RESTART 限定重启子集、CPU-bound IRQ 返回投递、基本 STOP/CONT 停止/恢复、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 一致快照，以及 `waitpid` 的停止、继续、信号致死状态、进程组筛选与成员变更唤醒已补；完整 job control 与更广阻塞/信号交错仍待实现和验收。

**原始位置与事实（修复前）：** `src/process/src/signal.cpp:128` 写 `frame[0] = signo`，但 ARM64 系统调用返回段 `src/boot/src/arch/arm64/start_arm64.S:879` 随后把 C 返回值写回相同槽位，覆盖 handler 参数；建立信号帧时也需要先确定被中断系统调用的最终返回值。当时用户测试 handler 未充分断言该参数，无法检测这个错误。

原审计时，信号 checkpoint 主要在系统调用路径；纯用户计算循环不一定经过投递点。STOP 改状态/出队后若继续返回用户态，不能完成停止；CONT 对 Stopped 的恢复不能只依赖“线程再次执行 checkpoint”。当时 `src/process/src/process.cpp:437` 的退出路径未形成完整 SIGCHLD 投递闭环，测试跳过该项；当前基本 SIGCHLD 用例已取消跳过。

需要区分：`src/kernel/src/syscall_table.cpp:1112` 的 kill 已包含对 Sleeping 任务的唤醒，不能声称实现完全没有信号唤醒；缺失的是对所有状态、返回点和等待结果的一致协议。

**修复：** 在共同返回用户态路径处理 pending signal：先提交 syscall 结果，再允许投递修改返回现场，汇编不得覆盖已编辑帧。把 IRQ 返回纳入投递/重调度检查。显式实现 STOP/CONT 状态转换和 SIGCHLD 产生；为可中断阻塞定义 EINTR 或已声明的重启子集；sigreturn 使用专门的“现场已恢复”结果，避免普通返回值覆盖。

**验收：** handler signo/返回值、SIGCHLD 基本断言、CPU-bound 进程投递、STOP 后切出/CONT 后恢复、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 更新受控交错、一次性 waitpid 停止/继续与信号致死状态、进程组 wait 筛选及离组唤醒已有覆盖；还需完整进程组 job control、core dump 状态位、wait/console/sleep 更广的中断结果与交错。console 已有部分中断用例，不以此代替整组验收。

### MOSS-021 · 信号状态不能以绝对 PID 作为固定数组下标

**2026-09-19 更新：已关闭（工作区 3.23）。** 当前 `Process` 直接拥有信号状态，fork、exec、exit 规则已沿生产调用链核对；现有继承/exec-reset 用例与强化后的 300 次生命周期在当前六配置通过。下面保留原始审计事实解释修复动机。

**原始位置与事实：** `src/process/src/signal.cpp:95` 使用固定大小 256 的进程信号状态数组，按 PID 直接取项；PID 达到该范围后取不到状态。状态没有完整随进程创建、fork、exec、退出回收管理。

**影响：** 即使同时存活的进程很少，顺序创建超过阈值后也会丧失信号能力；PID 复用还可能继承历史状态。增大数组只会推迟问题。

**修复：** 将信号状态作为 Process 拥有的资源，或由具有 generation 的进程句柄映射管理；定义 fork 复制、exec 重置及 exit 释放规则。区分进程共享动作与线程级掩码/备用栈，当前不支持多线程的部分也要明确边界。

**验收：** 顺序创建并销毁超过 256 个进程后信号仍正常；PID/槽位复用不继承旧 handler、mask、altstack；fork 和 exec 分别满足继承表。

### MOSS-022 · Zombie 只应保留等待结果，不应继续占有打开文件

**2026-09-23 源码复核：实现已修复，验收部分，见 3.41。** 当前 `do_exit()` 在发布 Zombie 前调用幂等的 `cleanup_files()`，析构兜底；warmup 已在 wait/reap 前观测 EOF。默认 1,000 次生命周期随最近记录的九预设矩阵通过。2026-09-19 的 RV64 Debug 30 秒超时及 60 秒诊断保留为旧实测，不写成当前稳定失败；原故障因果对照和更广压力仍缺。下面是原始审计事实。

**原始位置与事实：** `src/process/src/process-types.cppm:501` 用 `void*` 保存 FD table，析构 `:529` 主要清理线程；`src/process/src/process.cpp:437` 的退出没有关闭 FD table。`src/vfs/src/vfs-file.cppm:125` 有 `close_all()`，但检查退出调用链未形成调用。`src/vfs/src/vfs_init.cpp:274` 的 fork 克隆会分配新表并增加文件引用。

**影响：** 每次 fork/退出可遗留 FD table 和文件引用；pipe 的最后一个写端实际上不归零，读者收不到正确 EOF；固定对象池迟早耗尽。不能等待父进程 reap 才释放所有打开文件，因为 Zombie 可能长期存在。

**修复：** 由 Process 的资源对象拥有 FD table；进入 Zombie 前关闭全部 FD，统一触发 file release 和 pipe 端点引用变化，随后只保留 PID、退出状态、统计和亲属关系所需信息。析构作为最终兜底，并保证关闭恰好一次；fork/创建失败也走同一拥有关系回滚。

**验收：** 反复 fork/exit/wait 后 fd/file/table/page 计数回到稳定基线；子写端退出而父读端未关闭时获得 EOF；父暂不 wait 时 FD 已释放；exec 保留应继承 FD，不因本修复误关。

### MOSS-023 · 退出换栈需要汇编边界；连续执行停滞需要单独关闭

**2026-09-23 源码复核：部分验收，见 3.41。** `CfsScheduler::schedule_after_exit` 已用 `context_switch(&discarded, &bootstrap_contexts_.get_cpu(cpu))` 返回现有调度栈；默认 4 CPU 的 `users.lifecycle` 1,000 次和资源检查随最近九预设矩阵通过。 The later 1/16-CPU loops passed (§3.118, §3.125). The original cycle-28 failure still lacks a causal comparison. 下面 2026-09-06 的采样 PC 属于旧实现，不能用于定位新实现。

**位置与事实：** `src/process/src/process-scheduler.cppm:2097` 的 `schedule_after_exit()` 在普通 C++ 函数内部直接用 inline asm 修改 SP/RSP，然后继续执行 C++ 循环和函数调用。编译器已经建立的帧、局部变量和寄存器溢出位置不能依赖这种换栈后仍正确；仅添加 `memory` clobber 不会建立新的 C++ 调用帧契约。

**运行事实：** 第 3 节的 ARM64 重复执行停滞采样就在此函数调用的 `cpu_idle_once()`。RISC-V 64 hello 之后也不能返回 shell。换栈方式是应修复的独立风险，但本次没有证明它就是这些运行故障的唯一根因。

**修复：**

- 已通过现有汇编 `context_switch` 返回活跃 bootstrap 栈；后续验证该边界的栈对齐与生命周期，不再要求新增另一套 noreturn exit 栈入口。
- 旧任务的内核栈必须在任何 CPU 和保存上下文都不再引用之后才回收；审计 bootstrap context 与每 CPU idle context 的复用关系。
- 为停滞专项记录 parent/child 状态、runqueue 内容、`on_cpu`、等待队列、timer pending/enable 状态和 wakeup 原因；在第 27–29 次执行附近保存事件环形缓冲区。
- 检查 idle 的“无任务判定—关闭 timer—进入 WFI”与新任务发布/IPI 是否有原子握手；不能以永久开 timer 的方式掩盖丢失唤醒而关闭问题。

**验收：** Debug/Release 均连续 fork/exec/wait 至少 1,000 次，且在 1/4/16 CPU 的已支持配置下完成；每次恰有退出和父唤醒，资源稳定。第 28 次停滞的回归必须先能在原版本失败，再由对应修复消除。修复内存与容器基础后应重新定位，避免把多个独立问题混为一个。

## 8. VFS、管道与资源池

### MOSS-024 · FD 访问模式和共享文件对象需要独立保护

**2026-09-23 源码复核：部分修复，见 3.41。** `do_read()`/`do_write()` 检查 O_ACCMODE，FD 查找获取稳定 File 引用；FD table、File 池及 ramfs 偏移已有锁保护。共享 offset 顺序、close/read 和池分配/关闭的专项并发交错仍未验收。

**原始位置与事实（修复前）：** `src/vfs/src/vfs_syscall.cpp:73` 的 read/write 路径未完整执行 O_ACCMODE 检查。`src/vfs/src/vfs-file.cppm` 的 FD table、共享 File 的位置/引用及 `src/vfs/src/vfs_init.cpp` 的全局 file pool 没有足够的并发保护。

**影响：** 只读打开的对象可能被写；fork 共享 File 后，文件偏移竞争；多 CPU 分配/关闭同一池可能出现重复占用、引用丢失或 use-after-free。进程当前是否支持多个用户线程不消除全局池和 fork 共享对象的多进程竞争。

**修复：** read/write 前检查访问模式；FD table 锁保护安装/摘除和引用取得；IO 期间持有稳定 File 引用；全局池独立保护分配标志；共享偏移在 File 层串行更新。避免跨可能阻塞的设备 IO 或用户缺页长期持自旋锁，先取得稳定引用再进入相应睡眠锁/操作协议。

**验收：** 只读 FD 写与只写 FD 读返回 EBADF；fork 后对共享偏移的并发读有明确序列；并发 open/close 不重复分配槽位；close 与 read 交错无悬空引用。

### MOSS-025 · 管道的“暂时为空”与 EOF 是不同事件

**2026-09-23 源码复核：主路径已实现，见 3.41。** `pipe_read()` 在空但有 writer 时等待，最后 writer 关闭才 EOF；`pipe_write()` 在满缓冲区等待，无 reader 时返回 EPIPE 并投递 SIGPIPE，O_NONBLOCK 和部分传输也有处理。现有定时延迟测试不足以证明确定性交错或多读写者协议，整项保持打开。

**原始位置与事实（修复前）：** `src/vfs/src/vfs_init.cpp:360` 的 pipe 读在空但仍有 writer 时返回 0；`:426` 的满管道写返回 0，断开的读端错误为 EINVAL；读写共享缓冲区也没有完整等待和互斥协议。

**影响：** 常规用户程序把 0 长度读解释为 EOF，会提前结束消费；生产者在满缓冲区时收到无法表达阻塞原因的结果；fork/close/exit 后端点计数又受 MOSS-022 影响。

**修复：** 空且有 writer 时阻塞，空且无 writer 才 EOF；满且仍有 reader 时阻塞，只有明确支持的 nonblocking 模式才返回 EAGAIN；无 reader 的写按已声明 ABI 返回 EPIPE，并在支持时产生 SIGPIPE。读写使用一致的环形缓冲区锁和等待队列，处理部分读写与小写入原子性。

**验收：** 读者先读、写者稍后写不会得到假 EOF；写超过缓冲容量能随消费继续；关闭最后一端、进程退出、信号中断和多读写者交错有明确结果。若声明 PIPE_BUF 语义，多个不超过其大小的写入不可交错。

### MOSS-026 · 固定容量可以接受，不回收和失败泄漏不能接受

**2026-09-23 源码复核：部分修复，见 3.41。** inode/File/FD/pipe 的复用和失败清理已有实现，`do_pipe()` 使用 FD reservation，在结果 copyout 成功后才安装端点；已有 1,000 次 pipe 复用和 FD 回滚用例。原验收要求的逐阶段故障注入及并发池复用仍待补。

**原始位置与事实（修复前）：** `src/vfs/src/vfs_init.cpp:163` 的 inode 分配使用单调增长计数，固定容量 256；pipe 创建消耗 inode，关闭未形成可重用槽位协议。`src/vfs/src/vfs_syscall.cpp:169` 的 do_pipe 在部分失败分支直接 free File，绕过其 release 所承担的 PipeState/inode 释放。`src/kernel/src/syscall_table.cpp:1627` 的 sys_pipe 创建成功后，如果结果数组 `copy_to_user` 失败，直接返回 EFAULT，没有关闭已安装的两个 FD。

**影响：** 顺序创建/关闭也会耗尽对象池；用户提供坏输出指针即可反复消耗 FD/pipe 资源；失败分支和正常关闭产生不同引用结果。

**修复：** 池槽位在最终引用归零后可重用；分配过程使用局部拥有对象，两个端点、File、inode、FD 安装和用户结果交付任一步失败都统一回滚。保留固定池是可行的最小实现，但容量满必须可预测地返回错误且不破坏已有对象。

**验收：** 创建/关闭至少 1,000 次 pipe 后容量不降低；分别注入第一/第二 File、inode、第一/第二 FD 和用户结果复制失败；每次前后资源计数一致，已成功安装的 FD 不残留。

## 9. 启动、测试与架构能力

### MOSS-027 · x64 启动应消费真实 PVH 信息，不能猜 initramfs

**2026-09-19 更新：已关闭。** `X86BootImpl::hardware_early_init` 校验 PVH start info/memory map、完整模块表及模块在可用 RAM 中的连续覆盖，直接消费真实 initrd 地址/大小；扫描和固定 fallback 已移除。3.22 的同一生产镜像 gate 已覆盖大小/位置变化、缺失/非法模块、坏 archive、必需 init 缺失和完成标记顺序，Debug/Release 全部通过。旧独立测试入口已删除，MOSS-028 继续使用生产启动路径；MOSS-028 的其他覆盖缺口不因本项关闭。

**原始位置与事实（修复前）：** `src/boot/src/arch/x64/boot_impl.cpp:233` 的 initramfs 发现扫描低内存 magic，失败后退到固定 `0x1000000` 和 `102400` 字节。实际运行打印该 fallback，但当时镜像约 46.2 KiB，随后出现 `bad magic at offset 0x0`、解析 0 条目、`/shell.elf` 不存在。

启动汇编 `src/boot/src/arch/x64/start_x64.S:61` 已有保存 PVH EBX 指针的尝试。因此不能简单断言“EBX 从未保存”；需要修复的是从 PVH 入口、跨模式转换、早期数据生命周期到 BootInfo 消费的完整传递链。

**修复：** 严格按 PVH 启动信息的真实指针和模块表取得 initrd 地址/长度，校验 magic、结构范围与模块范围；不要扫描候选地址代替协议，也不要把猜测的镜像区间当成功。无 initrd、格式错误或缺少必需 init 进程时给出明确启动失败，不能继续显示完整初始化成功。协议依据见 [Xen PVH boot ABI](https://xenbits.xenproject.org/docs/unstable/misc/pvh.html)。

**验收：** 改变 initrd 大小和装载地址后都能找到真实模块；非法/缺失模块有准确错误；x86 shell → fork/exec hello → wait → shell 完整运行。测试 ELF 的 PVH 缺失是 MOSS-028 的独立问题，修好正常内核不会自动修好独立测试入口。

### MOSS-028 · 测试必须测试真实内核，并证明失败能传到 CTest

**2026-09-06 更新：框架已重写，整项仍待覆盖验收。** 原 `test_main.cpp`、`minimal_boot_support.cpp`、`moss_ut.hpp` 和两份基础 case 已删除；`src/test/CMakeLists.txt` 链接生产模块，`validation.cpp` 使用 `ut_kernel.hpp` 与真实 userspace。`kernel_validation.py::Protocol` 区分完整成功、assert、panic、timeout、protocol failure 与未运行；host 测试覆盖进程提前退出/回收和坏协议。结束依据改为串口协议，宿主负责终止 QEMU，不能按原 ISA magic exit code 方案再修一次。当时剩余的是审计用例、SIGCHLD skip、各架构故障路径及 CI 持续门槛，见第 3.3/12 节。

**位置与事实：** `src/test/CMakeLists.txt:3` 的独立测试主要链接 `moss_core`；`src/test/cases/kernel_modern_validation.cpp:19` 的 12 个测试、63 个断言主要覆盖算术、指针、循环、常量、局部缓冲区等，不能证明真实 PFA、页表、调度器、VFS 和生命周期正确。`src/test/test_main.cpp:35` 的独立 `_start` 没有普通 x86 内核入口所需的完整 PVH 启动转换，本次两个 x86 CTest 均未运行到断言。

`src/test/framework/moss_ut.hpp:74` 的 x86 `isa-debug-exit` 成功值会被 QEMU 编码成非零退出状态，而 `qemu.py:591` 的普通返回处理直接传播进程状态；这会在装载问题修复后继续产生假失败。不能简单把所有退出 1 当成功，因为装载失败也可返回 1。

同一测试框架 `:87` 的 RISC-V 64 SBI reset 路径没有根据测试失败设置不同失败 reason，存在失败仍退出成功的风险，需要故意失败用例确认端到端效果。`src/userspace/signal_test.c` 的 SIGCHLD 为 SKIP，末尾仍输出 ALL TESTS PASSED，也夸大覆盖。

**修复：**

1. `f8d0b79d` removed the standalone `signal_test.c`. The active `users.signals/sigchld` case passed in all nine finalized §3.154 reports. Track skip accounting separately in §12.2.
2. 以完整串口协议及宿主记录的实际终止原因为准，保留装载错误、panic、断言、timeout 的负向验证；不恢复旧架构退出设备或 magic exit code。
3. 已有三架构故意失败、panic、timeout 自检；继续验证普通非预期失败必然令 runner/CTest 失败，不能把自检“预期失败匹配”用于忽略实际错误。
4. 保留当前真实内核/userspace 套件，补齐 T01～T12 和宿主可运行的生产算法检查；不复制另一套容易测试却未用于内核的算法。

**验收：** 三架构 Debug/Release 的通过、断言失败、panic、超时、镜像装载失败、跳过场景均被正确区分；完整进程/内存/信号用例纳入 CI，不能把 63 个基础断言当作这些子系统的覆盖证明。

### MOSS-029 · 时间与指令能力不能依赖碰巧匹配的 QEMU 常量

**2026-09-06 更新：主要平台假设已移除，验收未齐。** `timer_hal.cppm::calibrate` 用 PIT 分别测 TSC 和 LAPIC，`set_compare` 使用独立频率换算；RV64 改为 SBI TIME，DTB 提供 timebase，已有 `sstc=false` 记录。仍需验证缺失/失败的固件计时能力、SBI 错误返回、多个间隔误差和 CPU 能力变化，不把“无 Sstc 可启动”扩大成任意计时硬件已支持。

**位置与事实：** `src/hal/timer/src/timer_hal.cppm:31` 的 x86 时间换算使用平台假定频率，LAPIC 事件设置又以固定关系换算 TSC delta。RISC-V 64 路径使用 stimecmp，但没有完整的 Sstc 能力检查和不支持时的 SBI fallback 协议。

**影响：** clock_gettime/nanosleep/调度时间在频率不同或扩展缺失的平台上失真或异常。现有 QEMU 配置可运行不能证明硬件能力探测正确；本次未做真实硬件计时误差测量。

**修复：** 将 clocksource 的频率和 clockevent 的编程单位分开；使用平台/固件提供的可信频率或经验证的校准，记录来源。对 Sstc、定时器和中断控制器显式探测；提供已实现的 fallback，否则启动时准确报告不支持。对各架构分别声明 SMP、用户态、信号等能力，不要把单个全局“支持架构”标志扩大解释。

**验收：** 与 QEMU/宿主观察时间比较多个间隔，设定并记录误差容限；改变虚拟 CPU 能力和频率来源后仍有正确结果或明确拒绝；不支持扩展的配置不能在首次 sleep 才非法指令。

### MOSS-030 · 空实现返回成功使上层无法建立可靠契约

**2026-09-20 更新：已关闭。** UnifiedMemoryManager 的未实现查询/高级操作、BuddyAllocatorV2 的占位初始化/压缩/watermark/压力/碎片/统计，以及旧 IPC 模块中尚无真实进程映射所有权的 map/unmap/cleanup 均返回明确的 `NotSupported` 且保持状态不变。旧共享区 create/destroy/stats/sync 使用实际分配对象；假 LOW/100%/零统计和固定映射地址已删除。初始化采用四态原子发布，公开原始 singleton 借用已移除；红绿证据及九配置验收见 3.28～3.29。新 capability 内存对象的映射路径是后续独立实现，不应混同于旧 IPC 接口；未实现能力仍是后续功能，不因本项关闭而被宣称可用。

**原始审计位置与事实：** `src/mm/src/mm_interface_impl.cpp:22` 一些初始化/压缩、watermark、压力和统计为固定结果；`:125` 的大小查询固定返回页大小，prefault、reclaim、hugepage promotion 等路径含成功占位；性能统计还包含固定成功率。`:51` 的初始化状态发布顺序也先标记 initialized 再发布实例，若被并发调用会暴露未完成状态。

`src/ipc/src/ipc.cppm:304` 附近的共享内存相关辅助路径返回固定物理/虚拟地址，映射操作为空成功。这些接口并非都已接到当前用户态 syscall，故应记录为**潜在错误能力**，而不是声称现有 shell 已通过它们分配共享内存。

**修复：** 未实现的操作返回 NotSupported，并在能力表中标为未实现；已实现接口只能报告真实状态。初始化采用状态机或有序 once 发布，所有依赖就绪后再标 Ready。需要统计时维护真实计数，不需要时删除虚假指标。共享内存等功能等基础 VM 稳定后按真实页面/映射所有权实现。

**验收：** 每个公开接口都有明确的 implemented/unsupported 状态，Unsupported 无副作用；查询值能与实际对象核对；并发初始化不会看到空实例；固定地址不会作为成功分配结果流到外部调用者。

### MOSS-031 · 需要收紧少数核心接口，而不是再增加一层通用框架

**2026-09-06 更新：部分边界已改善。** ADR-0005 的架构启动协议→运行时硬件资源、构建产物→独立 runner 已落地，不需要再引入板级工厂。下表中的 uaccess、TrapFrame、AddressSpace 和进程资源/ELF 事务仍需实现；当前 ABI 仍不能仅凭 syscall 名称宣称 Linux/POSIX 兼容。

**位置与事实：** `src/kernel/src/syscall_table.cpp` 同时承担用户复制、ELF 加载、进程状态构造、页表操作、等待和设备 IO；`src/process/src/process-types.cppm:501` 的 void FD table 及原始陷阱帧指针使资源与布局契约越过模块边界。`src/kernel/src/syscall_table.cpp:2198` 的 clock_gettime 忽略 clock_id 并写入一个 u64 纳秒值，nanosleep 也采用自定义参数；用户封装在 `src/userspace/syscall.h`，不能仅凭函数名宣称 Linux/POSIX ABI 兼容。

**修复设计：**

| 边界 | 对外负责什么 | 必须隐藏什么 |
| --- | --- | --- |
| BootMemoryMap / PhysicalAllocator | 取得/归还具有所有权的物理页 | 保留区裁剪、buddy 元数据与 order 校验 |
| AddressSpace | 合法 map/unmap/fault/clone/activate | PTE 编码、ASID、TLB、页引用及回滚 |
| UserAccess | 有界、可失败的用户复制 | 架构地址域与异常 fixup |
| ArchTrapFrame | 用户状态读取、克隆、安全恢复 | ISA 布局、特权位、返回指令 |
| Scheduler / WaitQueue | 状态转换、原子阻塞、唤醒与迁移 | 运行队列锁、on_cpu、上下文交接 |
| ProcessResources | fork 继承、exec 提交、exit 关闭 | FD/信号/地址空间生命周期 |
| ExecLoader | 从文件生成已验证加载计划 | ELF 边界字节、重叠段和栈布局 |

这些是职责边界，不要求逐项引入虚函数、依赖注入容器或新文件层次。先通过当前修复形成最小 API，再按需要移动代码。优先复用已有 HAL、错误类型、libfdt；不要重新发明设备树解析或再做平行的内存框架。

**ABI 决策：** 先明确并版本化 Moss ABI，维护内核和 userspace 共用的系统调用号、定长结构、错误码和布局断言；支持的行为有测试，未支持行为明确拒绝。是否迁移 POSIX timespec、完整 envp、部分 munmap 等属于后续兼容性决策，不应混入隔离修复而无声破坏现有程序。

**验收：** syscall handler 不再手工解释其他 ISA 的寄存器槽位，也不手工管理多阶段资源回滚；同一 ABI 定义在三架构具有明确布局；所有接口既能说明成功后保证什么，也能说明失败后保留什么。

### MOSS-032 · 文档、日志和统计需要如实表达当前能力

**2026-09-20 更新：清单与能力矩阵继续同步，整项未关闭。** `todo.md` 现区分已有实现、通过配置和待验收；不再要求重做 RB 平衡或从零实现 RV64/x86，workflow 也已注明 configure/build/test。本文保留旧故障与新基线，不将历史 timeout 当当前失败。`mm_interface_impl.cpp` 的固定统计已随 MOSS-030 关闭；其他启动阶段和持续文档同步仍需处理，文档更新不能替代实现验收。 The old `signal_test` skip belongs to the historical audit. See MOSS-028 and §12.2 for the active signal and reporting checks.

**事实：** 原审计时的 `todo.md` 中“x86/RISC-V 64 只有桩”“红黑树平衡未实现”等表述不准确：调度器 `src/process/src/process-scheduler.cppm:882` 有插入平衡，`:1011` 有删除平衡；三个架构也都有大量真实代码。反过来，凭据结构存在不代表完整权限策略，信号正常例子通过不代表完整信号语义，存在 validate helper 不代表所有用户指针都安全。

第 3.41 节记录的启动静态绑定已由 3.77 的直接启动机制检查取代：生产不再创建 DeviceManager/BootDriver，也不再打印无意义的注册设备数。UART 硬件操作仍由 HAL 承担；这不等于动态设备管理、热插拔或通用 DMA 已可用。启动阶段打印成功、固定统计和末尾 ALL TESTS PASSED 同样需要与真实条件绑定。

**修复：** 维护按架构划分的能力矩阵，至少区分 declared/implemented/tested/unsupported；启动关键依赖失败就停在准确失败阶段；测试结果分别统计 pass/fail/skip。旧 TODO 作为历史保留或加迁移说明，新任务以本文的源码证据和验收为依据，关闭条目时附修复提交与实测证据。

**验收：** 每个“完成/支持/通过”均能指向实际调用路径及对应测试；没有实现的 IPC、hugepage、pressure 等不会报成功；文档不再要求重做已有能力，也不掩盖已复现的故障。

## 10. 修复后必须成立的核心不变量

后续实现评审优先检查以下不变量。它们比“使用某种模式”“新增某个 Manager”更能判断设计是否真正改善。

| 编号 | 不变量 | 主要关联项 |
| --- | --- | --- |
| I-01 | 任意物理页在一个时刻只有明确的拥有者；共享通过显式引用表达，保留页不进入普通空闲池 | 004、005、010、013 |
| I-02 | 用户无法通过硬件权限、伪造 VMA、系统调用指针或恢复现场获得内核访问权限 | 001、002、003、008 |
| I-03 | VMA 策略、PTE 权限和 TLB 中可观察权限一致；权限放宽必须有合法策略依据 | 008–012 |
| I-04 | 发布给其他 CPU/进程的对象已经完整初始化；最后一个读者/引用退出后才释放 | 006、010、017、022、024 |
| I-05 | 一个线程最多由一个 CPU 执行、最多属于一个运行队列；保存完成前不转交运行权 | 017、023 |
| I-06 | 条件成立与等待登记之间不会丢失事件；取消后不会访问已结束生命周期的回调上下文 | 018、019、025 |
| I-07 | fork 复制的是用户执行快照；exec 失败保留旧映像；exit 一次性释放运行资源 | 014–016、021、022 |
| I-08 | 每个用户返回路径只接受该 ISA 合法的用户态现场，并统一处理结果、信号与重调度 | 003、007、020 |
| I-09 | 对外返回成功就兑现全部后置条件；失败保持旧状态或执行明确、完整的回滚 | 010、015、026、030 |
| I-10 | 测试失败必定使自动化失败；没有执行、被跳过和通过是三种不同结果 | 028、032 |

## 11. 实施顺序与可交付阶段

下面是建议依赖顺序，不是估算工期。基础错误会污染上层症状，不能同时改十几个模块后只看 shell 是否恢复。每一步保存可比较的资源计数和失败用例，完成一个边界再推进下一层。

### 阶段 A：建立可观察基线，并修复基础内存所有权

- [x] A1a：建立生产内核功能套件、框架失败/panic/timeout 自检、串口协议和宿主报告；六配置已有通过记录（028，`f7768373` / `83f5fa94`）。
- [ ] A1b：补 ARM64 原重复失败的可重放脚本、未覆盖装载/skip 负向用例和审计 T01～T12，不把已有功能套件当完整覆盖（028）。
  - [x] 断言失败后继续执行的 case 保留原有失败归类及完整报告；真实失败串口重放和宿主红绿回归见 3.56。
  - [x] 验证镜像/initramfs 缺失时不退回生产产物，取消后未运行套件保持 CLI 失败与 JUnit skipped；宿主负向验收见 3.57。
  - [x] ARM64 Debug `containers.smp` 逐次重放脚本保留默认时限与同镜像约束；当前 100 次通过，旧 Zombie 超时因果仍待查（3.58）。
- [x] A1c：修复 Active/Online 混淆和循环次数超时造成的 CPU 就绪误报；统一三架构等待，六配置 CTest、ARM64 四核 10 次与 16 核 heap 通过（3.4）。
- [x] A1d：逐 case 宿主耗时与实际 deadline 可观测；PFA 全 RAM 耗尽预算按真实工作量调整，四并发红绿对照和显式短超时负向检查通过，不减少断言或忽略失败（028，工作区 3.10）。
- [x] A2a：三个 linker 预留 8 MiB heap，起始 arena/扩容不得越过 heap_end；加入并通过 heap_bounds（004，`f7768373`）。
- [x] A2b：PFA 选择真实 RAM bank，metadata 和自由块跳过 initrd/固件保留区（005，`f7768373` / `83f5fa94`）；这里只标实现，不标穷尽验收。
- [ ] A2c：完成堆边界/耗尽哨兵与保留区多段/洞/重叠/容量/算术验收（004、005）。
  - [x] 堆耗尽返回失败、块内数据与独立 PFA 页哨兵不变、分配计数恢复及大块合并复用（3.4）。
  - [x] 所选 RAM bank 分配至耗尽、保留洞/重叠/非对齐、initrd 校验和及 DTB 极值/容量边界检查（3.5）。
  - [x] 联合管理 kernel_end 以上多 bank；RV64 同镜像两段/乱序八段、后续 bank 元数据、相邻合并及容量溢出验收（3.6）。
  - [x] x64 PVH 非 RAM 描述符进入保留集合，重叠主 RAM 的真实启动红绿对照、三构建配置八场景及 CTest 43/43 通过（3.47）。
  - [x] x64 PVH 非 RAM 区间长度回绕的真实启动红绿对照，三构建配置九场景及 CTest 16/16 通过（3.48）。
  - [x] x64 PVH initrd 与非 RAM 描述符别名时启动早期拒绝；保留 PFA 重叠保护的独立红绿对照，三构建配置十场景及 CTest 16/16 通过（3.49）。
  - [x] x64 PVH 重叠 RAM 条目被 PFA 拒绝；移除检查会引发后续 GP，三构建配置十一场景及各自 PVH CTest 通过（3.50）。
  - [x] x64 PVH 内存表计数越界、描述符保留位非零及 RAM 超出 4 GiB 身份映射时启动早期拒绝；三构建配置十四场景及各自 PVH CTest 通过（3.51）。
  - [x] All three x64 presets rejected a zero entry count, a null table with a valid count and RAM crossing 4 GiB by one byte. All 19 PVH scenarios per preset matched their boot markers and artifact hashes (§3.164).
  - [ ] 完整显式启动保留集合、kernel_end 以下可用页回收及其他 PVH 异常内存表。
  - [x] 当前 heap/活动页表树/early pool/链接表区/PFA 元数据布局、增长与耗尽校验和，以及坏布局启动拒绝（004，3.7）；多进程/SMP 引用交错仍待专项验收。
- [x] A3a：初始自由块按物理对齐、长度和保留区循环降 order；真实 PFA orders/reuse/free-page 检查已接通（013）。
- [x] A3b：修复 heap 返回地址对齐/溢出与错误释放 order 契约，补全页/对象计数及边界验收（013，工作区 3.4～3.5）。
  - [x] 共享 RuntimeHeapAllocator 的对齐、溢出、错误释放与计数/复用回归（3.4）。
  - [x] PFA 原分配头/order/范围校验及保留洞后的分段、拆分/合并至耗尽（3.5）。
- [ ] A4 — Locked containers replaced automatic retirement. Verify callback quiescence on hardware and complete device resource teardown and native IPC ownership checks (006).
  - [x] 指针发布不自动析构仍通过 next 可达的旧节点（`c895c876`，3.8）。
  - [x] 删除伪 RCU，迁移 LockedList/LockedHashMap；查找复制值/拥有者，摘除与发布受锁保护，析构/快照回调移到锁外（工作区，3.9）。
  - [x] 持有读者的真实红绿对照、同容器回调/析构重入、双 CPU 查找—删除与同 key 创建/删除交错（工作区，3.9）。
  - [x] IRQ 描述符注销停止新回调并等待已有回调退出，关闭期间拒绝重复注销/启用；双 CPU 去同步红例、九配置目标用例及完整 CTest 43/43 通过（3.52）。
  - [x] 硬件 IPI 部分 SGI 注册/启用失败回滚已取得的描述符；宿主故障注入旧版失败、新版通过，九配置构建及完整 CTest 43/43 通过（3.53）。
  - [x] IPC 服务注销与连接最终发布串行化，断开连接时在锁外释放通道；旧版孤儿通道红例、九配置真实内核服务/连接/回收用例通过（3.54）。
  - [ ] 闭合所有使用者的复合操作、外部对象生命周期及跨锁顺序：实际硬件 IRQ 回调、驱动绑定/解绑、IPC 进程退出清理/在途消息及各分配阶段失败回滚等；补针对这些协议的交错验收。

**退出条件：** 分配至边界/耗尽和失败注入不越界；对象插入/删除压力不释放可达节点；已有 ARM64 基础路径保持可运行。不要为了通过这一步增加 heap/回调池大小。

### 阶段 B：封闭权限边界与架构异常入口

- [x] B1：x86 内核页权限改为 supervisor-only，补最终页表结构检查（001，工作区 3.11）；不代表 W^X 或用户异常隔离完整验收。
- [x] B1a：三架构最终内核 W^X/RO/NX，全部直映 NX 且 text/rodata 别名只读，用户页表按 VA 归属共享内核子树；生产结构与创建/clone/回收检查、六配置 CTest 通过（001，工作区 3.12）。
- [x] B1b：五类内核对象的用户读写、identity/direct-map 双地址、子进程异常终止及父进程/内核哨兵完整性验收，三架构九配置和 Sv39/GICv3 同镜像通过（001，3.30）。
- [ ] B2：统一用户地址域与可恢复 uaccess，移除 syscall 0 调试旁路（002）。
  - [x] 统一 MM 用户地址域和 VMA 准入/跨段权限策略；删除入口原始 puts，字符串有界且不静默截断（工作区，3.13）。
  - [x] 三架构共享复制异常 fixup；合法未驻留 VMA 在 PFA 耗尽时输出复制返回 EFAULT，并能在释放压力后重试（3.20）。
  - [x] VFS/信号迁移，输入/输出缺页 OOM、跨页短 I/O、offset/管道数据保留及输入尾部清零，九配置通过（3.21）。
  - [x] 受控 COW OOM 的复制失败、跨页短读、原生用户写异常、恢复后单页分裂与 reap 后资源基线，九配置及 Sv39 Debug/Release 通过（3.31）。
  - [x] 地址空间拥有型快照、发布/摘除的短锁与锁外析构；双 CPU 替换/销毁、页与 ASID 持有和最终资源恢复，九配置及 Sv39/GICv3 通过（3.32）。
  - [x] 每地址空间软件 VM 事务与稳定 fault 上下文，双 CPU COW/demand 竞争、驻留重试和资源基线的红绿回归；九配置及同镜像 Sv39/GICv3 通过（3.33）。
  - [x] 公共 uaccess 版本绑定和逐页 VM 租约；版本替换、复制与 unmap/fork 竞争、用户 PTE A/D 和独立 raw fixup 回归，九配置最终 43/43 CTest 及同镜像 Sv39/GICv3 通过；原始失败和验证边界见 3.34。
  - [x] ARM64 按地址失效改为全 ASID/全层级广播，MM 复用 AAL；真实活动 root 的本核/远程重映射、去广播红例与架构指令门禁通过；不外推为真机 ASID 验收（3.35）。
  - [x] x64/RV64 同步远程 TLB 请求—确认、IRQ 关闭时的协作处理与原生 IPI 入口；三架构五场景、锁/IRQ 变异及 RV64 控制台互等修复的证据见 3.36。
  - [x] 双 CPU、双地址空间/不同 VA 的并发 TLB 发布；分别强制两个 CPU 先获发布锁，旧/新硬件翻译与回收基线检查、仅删除发布锁协作处理的负向对照通过（3.37）；ARM64 验证原生广播并发，不声明软件锁顺序。
  - [x] CPU 实际安装 root 独立持有页表/数据/ASID，本核写入新 root 后才退休旧拥有者；Process 替换/销毁与原生缺页绑定、用户/内核 root 退休的双 CPU 红绿回归，九配置及 16 CPU/Sv39/GICv3 补验通过（3.38）。
  - [x] 真实启动中首个辅助 CPU 注册与 TLB 请求的两个确定性顺序；硬件旧/新翻译、成员目标与资源基线，以及漏注册刷新/漏目标的双架构负向对照通过。九配置 43/43 CTest 及同镜像 16 CPU/Sv39/GICv3 补验通过，不外推为热插拔或全部交错验收（3.39）。
  - [x] 单次 `execve` 的全部用户输入绑定入口地址空间；路径复制后替换 `Process` 地址空间的真实用户态回归先红后绿，九配置 `users.exec` 与 CTest 43/43 通过（3.42）。
  - [x] 双 CPU 缺页与同址 `unmap` 的确定性交错：事务锁阻塞对端，提交后摘除映射并回收页；验证侧去锁的负向对照只让新增用例失败，九配置 `mm.concurrent` 与 CTest 43/43 通过（3.43）。
  - [x] 未支持多线程 exec 前先失败关闭：已有第二线程时 `execve` 返回 EAGAIN，准备期间线程注册被门闩拒绝；两条真实用户态旧实现红例、九配置 `users.exec` 及 CTest 43/43 通过（3.44）。
  - [x] 双 CPU 缺页与 fork 页表克隆的确定性交错：克隆等待缺页提交，父子 PTE/COW 引用及资源基线一致；验证侧去锁只让新增用例失败，九配置 `mm.concurrent` 各 4/4、CTest 43/43 通过（3.45）。
  - [x] 双 CPU fork 页表/VMA 克隆与同址 `unmap` 的确定性交错：克隆完成后摘除父映射，子 COW 引用/内容及资源基线一致；验证侧去锁只让新增项失败，九配置 `mm.concurrent` 各 5/5、CTest 43/43 通过（3.46）。
  - [x] `fault_unmap` 提交页身份在持有 VM 事务时采样，消除锁释放后的测试竞态；旧版重复红例、修复版 200 次和去锁红例对照见 3.55。
  - [ ] 完整共享 exec 的线程/root 协调、异步访问的长期页 pin 及更多并发 unmap/fork/fault 专项验收。
- [x] B3a：RV64/x86 首次用户返回与基本 fork 用户 GP 现场恢复已补，三架构真实 users 套件通过（007、014，`f7768373`）。
- [ ] B3b：三个 ISA 有效 TrapFrame 传参、布局断言、完整用户现场、信号桩及安全返回仍待统一（007）。
  - [x] 单一原生帧入口、全部布局断言、GP/六参数/条件码往返、fork 和 native sigreturn，九配置通过（`3461c749`，3.19）。
  - [ ] 完整 FP/TLS、非信号返回状态和全异常/抢占交错验收；原生信号帧输入验收见 3.40。
- [x] B3c：修复首次上下文/入口栈发布的本地 IRQ 覆盖；RV64 Sv48 的 1/4 CPU 注入前后对照、Sv39 的 4 CPU 后置回归及 users.vm 通过（007/017，工作区 3.18）。
- [ ] B4：信号帧复制与返回状态净化，修复结果/handler 参数写回顺序（003、020 的入口部分）。
  - [x] 结果先写回、再保存信号现场与设置 handler 参数；三 ISA 的真实 GP/返回值信号往返通过（`3461c749`，3.19）。
  - [x] 信号帧复用可恢复复制，合法未驻留备用栈写出失败及 sigreturn 读回 OOM，九配置通过（3.21）。
  - [x] 恶意帧、注册备用栈容量、只读/未映射/回绕、内核哨兵与合法嵌套往返验收，九配置通过（003，3.40）。
  - [x] CPU-bound 的 IRQ 返回投递专项通过三架构用户态验证（3.66）。
  - [x] STOP 后切出运行队列、CONT/KILL 唤醒及阻塞/忽略 CONT 时的恢复通过三架构用户态验证（3.67）。
  - [x] waitpid 的 WUNTRACED/WCONTINUED 一次性状态报告、坏指针不消耗事件及实际阻塞唤醒通过三架构用户态验证（3.68）。
  - [x] waitpid 区分 SIGKILL/SIGSEGV 致死与普通 `_exit(-SIGSEGV)`，旧 VM/uaccess/FP 等断言同步更新并通过九预设验证（3.69）。
  - [x] SA_NOCLDSTOP 抑制 STOP/CONT 的 SIGCHLD，但保留 waitpid 状态及父等待队列唤醒；退出仍通知，三架构用户态验证通过（3.70）。
  - [x] waitpid 的 pid=0/负进程组选择按子进程 pgid 筛选退出与 STOP/CONT，并对无匹配子进程返回 ECHILD（3.71）。
  - [x] SA_NOCLDWAIT 与显式 SIG_IGN 不留下 Zombie；等待中的父进程返回 ECHILD，三架构真实用户态验收通过（3.72）。
  - [x] 子进程在父进程等待期间通过 setpgrp/setsid 离组，父进程被唤醒并返回 ECHILD，三架构真实用户态验收通过（3.73）。
  - [x] 信号 action 在 Process 锁内发布和读取完整快照；oldact 复制后遇更新时重试，三架构受控交错验收通过（3.74）。
  - [ ] 020 的其余投递语义；不因 003 或基本 STOP/CONT 已验收而勾选整个 B4。

**退出条件：** 各架构静态页表/布局检查通过；能运行用户态的架构上，坏指针、坏栈、特权状态和只读映射攻击只影响调用进程。MOSS-001/003 的限定攻击矩阵已有用户态回归；共享 exec、更多并发 VM 与 MOSS-020 信号投递仍须按各自范围验收。

### 阶段 C：建立三架构真实用户态闭环与 VM 事务

- [x] C1a：正常 PVH 模块发现、用户态基本闭环及复用生产启动的验证镜像已接通（027、028，`f7768373` / `83f5fa94`）。
- [x] C1b：initrd 大小/位置变化、缺失/非法模块、坏 archive、关键 init 失败及无假完成标记的生产 QEMU 验收通过（027，工作区 3.22）。
- [ ] C2 — Two CPUs passed the active COW allocation failure and one-page retry (§3.154). Keep concurrent frame retirement, shared teardown and remaining rollback sites open (008–010).
- [x] C3a：实现并验证 ASID 活跃租约、耗尽与跨 CPU 重用隔离（011，工作区 3.23）。
- [x] C3b — VMA/PTE consistency for brk, map and whole-region unmap (012, §3.24). See §§3.119, 3.121 and 3.123 for sparse unmap, anonymous protection and pending hardware acceptance.
- [ ] C4：完成 fork 用户现场/继承状态、ELF LoadPlan 与 exec 替换事务（014–016）；当前仅 MOSS-014 仍阻止整项关闭。
  - [x] C4a：exec 的独立准备、单点提交、逐级 PFA/heap 回滚与成功 FD/可变 backing 语义已通过六配置验收（015，工作区 3.25）。
  - [x] C4b：外来 ELF 的不可变 LoadPlan、checked arithmetic、严格拒绝 oracle、边界页实际字节和最终权限已通过六配置验收（016，工作区 3.26）。
  - [ ] C4c — Extend saved-ID, native spawn and active-handler fork checks to full extended register state (014, §3.124–125).

**退出条件：** 三架构 Debug/Release 均完成 shell → fork/exec hello → wait → shell；只读/COW/PROT_NONE 用例通过；每个分配失败点可回滚；fork 不立即 exec 的状态验证通过。

### 阶段 D：闭合调度、等待和退出生命周期

- [ ] D1 — Stress final dispatch affinity, deferred redirects, parked budgets and ownership after their deterministic checks (017, §3.124–125).
- [ ] D2：wait/console 的登记—睡眠、nanosleep 交接与同步取消已实现；child-exit/登记交错、wait/nanosleep EINTR、RX 排队窗口、双读者及跨 CPU IRQ/登记交错已验收，继续补更多定时交错（018、019）。
  - [x] child exit 完成唤醒后才登记 wait 的确定性交错；移除 Zombie 重查的红例与九预设 `users.signals` 20/20 通过（3.59）。
  - [x] waitpid 对捕获信号返回 EINTR，并保留状态与可重试回收；旧实现超时红例、九预设 `users.signals` 21/21 和完整 CTest 43/43 通过（3.60）。
  - [x] nanosleep/clock_nanosleep 捕获信号后返回 EINTR；相对调用写剩余纳秒，绝对调用不改 remaining；旧实现断言红例，九预设 `users.timers` 各 10/10（3.61）。
  - [x] ARM64 Debug 将真实 PL011 RX 固定在 console 空检查之后、waiter 登记之前排队；去掉 waiter 登记的负向探针超时，恢复后 shell 完成（3.62）。该探针不强制 IRQ handler 并发，另见 3.64。
  - [x] 两个绑核 console 读者各取得真实串口输入的一个字节；单 waiter 唤醒变异使新用例超时，九预设 `users.signals` 各 22/22（3.63）。
  - [x] CPU1 读者持锁到达空检查/登记间隙后注入真实串口字节；CPU0 IRQ handler 已抵达同一锁，读者继续登记并成功读取。去掉 waiter 发布的负向用例超时（3.64）。
  - [x] 捕获信号的 SA_RESTART 对 waitpid、pipe 读写和 console 读重试；部分传输不重试，nanosleep 仍返回 EINTR（3.65）。
- [x] D3a：删除 C++ inline 换栈，复用已有 context_switch 返回活跃 bootstrap 调度上下文（023，`f7768373`）。
- [ ] D3b — All nine presets passed 1,000 cycles at 1, 4 and 16 CPUs on catalogs 125 and 139. Catalog 126 required a retry on RV64 Debug (§3.144, §3.146, §3.167). Catalogs 128, 129 and 139 each passed all six four-CPU core stability checks (§3.152, §3.156, §3.167). RV64 Debug completed the application run on retry 5 after four interruptions (§3.153). Keep cycle-28 attribution and broader stack/context lifetime testing open (023).
- [x] D4a：`Process` 拥有信号状态，fork 继承、exec 重置、exit 回收及跨旧固定槽边界验收通过（021，工作区 3.23）。
- [ ] D4b — FD ownership, close before zombie publication and EOF before reap have tests. Nine presets passed the default 1,000 cycles. All six long BusyBox runs passed after RV64 Debug retry 5. Attribute the original application timeout separately from the §3.23 timeout (§3.153, 022).
- [ ] D5：基本 SIGCHLD、pipe/console 中断、wait/nanosleep EINTR、CPU-bound IRQ 返回、STOP/CONT 交接、SA_NOCLDSTOP、SA_NOCLDWAIT/显式 SIG_IGN 自动回收、信号 action 更新交错、进程组 wait 筛选和成员变更唤醒及 waitpid 停止/继续与信号致死状态报告已有用例；补完整 job control 与其余信号交错（020）。
  - [x] SA_RESTART 限定子集及 libc 标志往返通过三架构真实内核验证（3.65）。
  - [x] CPU-bound 用户循环中的两次 IRQ 返回及跨 CPU SIGUSR1 处理通过三架构真实内核验证（3.66）。
  - [x] 停止任务退出 CPU、CONT/KILL 恢复与待处理 STOP/CONT 互斥通过三架构真实内核验证（3.67）。
  - [x] waitpid 停止/继续状态各报告一次，子进程在父进程睡眠后自发 STOP 并唤醒父进程（3.68）。
  - [x] waitpid 对致命信号返回原始信号状态，普通负退出码仍按退出码编码（3.69）。
  - [x] SA_NOCLDSTOP 在停止/继续时保留可等待状态与唤醒，只抑制 SIGCHLD；子进程退出仍产生 SIGCHLD（3.70）。
  - [x] waitpid 对 pid=0 和负进程组 ID 筛选僵尸与停止/继续事件，无匹配子进程时返回 ECHILD（3.71）。
  - [x] SA_NOCLDWAIT 或显式 SIG_IGN 自动回收子进程；等待中的 waitpid 返回 ECHILD，保留带 handler 的 SIGCHLD 通知（3.72）。
  - [x] setpgrp/setsid 改变子进程组时唤醒父进程全部 wait 者，重新判断所选进程组是否仍有子进程（3.73）。
  - [x] sigaction 复制 oldact 后若另一更新已发布，则重试完整替换；fork/exec/信号路径的 action 读取共用进程锁（3.74）。

**退出条件：** 连续 1,000 次进程生命周期和可控并发交错通过；CPU-bound 信号可达；阻塞、取消、退出都无丢失唤醒；运行者/队列/资源计数始终满足不变量。一次性启动成功不满足此阶段。

### 阶段 E：修复 VFS 语义并收敛对外能力

- [ ] E1 — Extend 1,000 FD reuse cycles and 128 final-slot races to sustained concurrent pool pressure and remaining allocation failures (024, 026, §3.125).
- [ ] E2 — Extend flagged pipe publication, rollback, fork and exec coverage to prolonged cancellation and hardware runs (025, §3.124–125).
- [x] E3a：x86 TSC/LAPIC 独立 PIT 校准，RV64 DTB timebase + SBI TIME；无 Sstc 配置已有验收（029，`83f5fa94`）。
- [ ] E3b：缺失/失败的计时能力、SBI 返回、误差和 CPU 变化验收；所有空实现改为 Unsupported（029、030）。
- [x] E4a：按 ADR-0005 拆分内核/构建/runner；本次同步两份清单和能力矩阵，保留历史证据（031、032）。
- [ ] E4b：核心资源/异常接口和 Moss ABI 仍待收敛；启动状态、统计、skip 与真实能力一致，不能仅关闭文档部分（031、032）。

**退出条件：** 被声明支持的能力都有真实内核测试；未实现能力不会伪装成功；错误输入/容量耗尽不会消耗永久资源。新增驱动、共享内存、高级回收和更广 POSIX 兼容再依据明确需求单独立项。

### 如何拆分每个修复提交

建议遵循“一个不变量 + 一个能在旧版本失败的验证 + 一个最小修复”。涉及底层 ABI 的变更允许同时修改对应 C++、汇编和 userspace 定义，因为只提交一侧会产生不可运行中间状态。不要把文档清理、目录搬迁、算法替换和语义修复捆绑在一起。

基础内存/调度修复前后的行为可能变化；保留原失败记录，然后重新定位余下故障。某个症状消失后，只有关联验收通过才能关闭对应问题，不能据此推断其他独立缺陷也被修好。

## 12. 后续验证矩阵与关闭规则

### 12.1 分层测试

| 层级 | 适合验证的对象 | 最低要求 |
| --- | --- | --- |
| 宿主纯逻辑测试 | 保留区裁剪、checked arithmetic、ELF LoadPlan、buddy/RB/容器不变量 | 使用生产实现或可提取的同一核心；可随机生成并记录 seed |
| 架构结构测试 | TrapFrame 偏移、PTE 编解码、页权限、ABI 布局 | 三个 ISA 分别断言；不能把 ARM64 常量作为所有平台预期 |
| 真实内核单核集成 | usercopy、权限、fault/COW、fork/exec/wait、signal、pipe | 内核启动后实际从用户态触发；失败必须传回 runner |
| 可控并发测试 | wake/block、迁移、timer cancel、FD close/read、COW 同页写 | 使用 hook/barrier 强制交错；不能仅靠概率压力 |
| 长循环/资源测试 | 进程、ASID、信号 PID、pipe/inode、堆和页回收 | 超过当前阈值；记录开始、峰值和结束资源数量 |
| 平台验收 | QEMU CPU/中断控制器配置、频率、扩展缺失 | 先声明支持矩阵；不支持应清晰失败 |

### 12.2 必须能变红的验收用例

| 用例组 | 关键触发 | 成功条件 |
| --- | --- | --- |
| T01 隔离 | kernel VA、伪造 mmap VMA、坏用户指针、RO 输出页 | EFAULT/受控用户异常，无全局 panic 或内核写入 |
| T02 信号返回 | 非用户返回模式、越界 PC/SP、恶意 altstack、signo 检查 | 拒绝非法帧，合法现场和参数保持 |
| T03 内存所有权 | 堆跨预留边界、分配至 initrd/保留洞附近、非法 free | 保留数据不变，所有权无重叠 |
| T04 COW/权限 | 只读页 fork 后写、已修改页 fork、NONE/NX 故障 | 只复制合法可写页，数据保留，无错误重映射 |
| T05 失败事务 | fork/exec/pipe 在每个资源获取点失败 | 旧进程可继续，计数恢复，无半发布对象 |
| T06 ASID/PID | 累计超过 255/256 次并保留部分活跃对象 | 地址不串扰，信号状态不丢失/串用 |
| T07 调度 | 双 CPU 抢同一任务、迁移时仍运行、affinity 限制 | 单一拥有者，队列/RB 一致，绑核有效 |
| T08 等待 | child exit/RX 正好发生在登记窗口、signal 中断 | 无丢唤醒，返回原因正确 |
| T09 定时器 | 第 257 个 timer、到期与 cancel/exit 同时发生 | 明确容量错误，无永久睡眠/悬空回调 |
| T10 生命周期 | 连续 hello、fork 不 exec、父暂不 wait、退出写端 | 每次返回，FD/页回收，EOF 正确 |
| T11 VFS | 只读写入、共享 offset、多读写者、反复创建 pipe | 访问模式正确，结果有序，池可重用 |
| T12 测试协议 | 人工断言失败、装载失败、panic、timeout、skip | CTest 准确区分，失败不能绿，成功不能误红 |

阈值 255、256、512 来自对应有界实现，第 28 次来自原审计观测，只用于确保回归越过现有边界。修复不能以调整阈值替代不变量证明；1,000 次循环是最低验收建议，也不是可靠性的数学证明。

#### Current QEMU coverage by trigger

Unless a smaller set is specified, §3.164 verified these functional cases in
nine catalog 137 reports. §§3.165–166 cover later changes to pipes and reporting. The table maps tests to the original
criteria above. Hardware acceptance, historical failure attribution and
untested interleavings remain separate.

| Group | Evidence | Remaining check or limit |
| --- | --- | --- |
| T01 | `users/user_ranges` and the five `users.vm/kernel_*` cases check invalid ranges, read-only output and kernel mappings. | Cover the remaining mapping and syscall combinations. |
| T02 | `users.signals/frame_validation`, `altstack_overflow`, `altstack_boundaries` and `users.uaccess/sigreturn_fault` check return state, alternate stacks and failed copies. | Check all architecture-specific frame variants. |
| T03 | `heap/exhaustion`, `pfa/exhaustion` and `pfa/release_contract` check bounds, initrd contents, disjoint allocations and invalid frees. | The QEMU fixture matched at zero free pages and after release (§3.160). Other firmware reservations remain untested. |
| T04 | `users.vm/private_cow`, `readonly_cow`, `access_permissions` and `mm.concurrent/active_cow_oom_retry` cover data isolation, access faults and active COW recovery. | `mm.permissions/vma_boundaries` verified unchanged absence after a denied execute fault (§3.159). Two CPUs checked remote removal, immediate frame reuse and read-only remap (§3.164). Check other teardown interleavings. |
| T05 | `syscall_contracts/fork_page_failure_matrix`, `users.exec/mutable_snapshot_rollback` and `vfs/fd_boundaries` verify rollback and reuse. | Exec covers the last table allocation (§3.158). Fork covers active roots and late handle copyout (§3.164). `pipe` and `pipe2` cover second-word copyout failure and retry (§3.165). Check other publication interleavings. |
| T06 | `mm.transactions/asid_leases` retains live leases. `users.signals/pid_lifecycle` checks 300 sequential children and their private data. | The surviving parent retained one pending SIGUSR1 across all forks. Verify hardware reuse. |
| T07 | `scheduler/runqueue_ownership`, `migration_current_owner` and `wake_and_migrate_edges` check queue invariants, running ownership and affinity. | `scheduler.smp/competing_take` verified a single dequeue winner and deferred remote migration of a running lock owner (§3.159, §3.164). Check other dispatch and contention patterns. |
| T08 | `users.signals/wait_registration` and `wait_interrupted` check child exit and EINTR. `users.console_irq/irq_before_registration` ran on all six ARM64 and x64 presets. | RV64 polls RX. IRQ results apply to the other two targets. |
| T09 | `timers/capacity`, `users.timers/arm_failure_recovery` and `cancel_in_flight` verify rejection of timer 257, recovery and cancellation during dispatch. | CPU 2 registers cancellation while CPU 0 holds the callback and CPU 1 exits. The fixture retains the owner through cancellation (§3.164). |
| T10 | `users.lifecycle/core_paths_recovery` checks EOF before reap and 1,000 cycles with resource baselines. `users/cross_cpu_exit_reap` checks fork without exec. | The 32 launches, `pipefail` status and interactive `cat` passed (§3.164). The host rejects a missing prompt after greeting 28. Attribute the original cycle-28 stall. |
| T11 | `vfs/writable_lifecycle`, `vfs.smp/shared_references`, `users/pipe_multi_reader` and `pipe_atomic_write` cover shared offsets, pool reuse, reader EOF and intact writes. | Both writers preserved order across four records each. A separate stream checked 65,600 bytes and partial progress at last-reader close (§3.164). Extend sustained pressure. |
| T12 | All nine CTest runs exercise intentional assertion, panic and timeout. Unstarted cases become `not_run` in JSON and skipped in JUnit (§3.57). | Missing images failed before launch (§3.157). Invalid images failed during QEMU loading (§3.158). Host tests reject incomplete publication (§3.164) and single-CPU configurations for fixtures needing CPU 1 (§3.166). Guest skips remain unsupported. |

### 12.3 执行矩阵

- 三架构均验证 Debug 与 Release，避免调试版栈布局偶然掩盖汇编/C++ 边界问题。
- Core recovery covers 1, 4 and 16 CPUs on all three architectures (§3.144, §3.167). The 30-minute core runs used four CPUs (§3.143, §3.145, §3.147, §3.152, §3.156, §3.167). Six application runs completed. RV64 Debug passed after a timeout and four interrupted retries (§3.153). See §3.146 for the separate RV64 Debug timeouts. Keep hardware checks separate.
- 每次运行记录源码提交、配置、QEMU/编译器版本、随机种子、timeout、pass/fail/skip 和原始输出。
- 结构/逻辑测试按修改范围运行；改变页分配、调度或异常入口时必须运行受影响的真实内核用例。纯文档更新不要求重新跑全部压力。
- Historical runs used [earlier presets](docs/kernel-validation-acceptance.md) and a [fresh ARM64 directory without QEMU](docs/generic-boot-acceptance.md). Catalog 129 verified six Debug and Release builds from empty directories (§3.155). Repeat this matrix after the remaining Stage C fixes.

### 12.4 一个问题可以关闭的条件

1. 指向具体修复提交，描述最终保证的不变量。
2. 至少一个验收能在修复前触发真实错误或结构断言失败；修复后通过。
3. 覆盖相关失败回滚；涉及共享对象时覆盖生命周期，涉及 SMP 时覆盖关键交错。
4. 标明验证架构与配置，未验证的平台保留待验收状态。
5. 若只消除了症状而没有解释根因，保留“待定位”，不能标为已修复。

## 13. 尚未解决的定位问题与本次未作的断言

以下问题仍需后续专项实验，本文没有把它们编造成确定答案：

- 原 ARM64 第 28 次停滞的父/子任务与等待队列快照仍缺。当前 exit 已更换实现，需以旧版本重放和新版本长循环确认症状/根因，不能沿用旧 idle PC 推断新失败。
- 原 RV64 hello 后非法指令已有用户返回/退出路径修复；原生 TrapFrame、基本信号返回和信号复制故障已有 3.19～3.21 的专项证据，但未完成全部扩展状态、COW、连续退出和旧故障因果对照，不能宣称整体跨架构语义已完成。
- 3.21 两份 RV64 Debug 用户复制超时继续保留；特别是首个 allocation_fault 的超时没有停机 PC，不能仅凭后续矩阵通过认定根因已经消除。
- 调度迁移和 timer cancel 的具体交错触发概率、影响 CPU 数量，以及页表/TLB 跨 CPU 回收是否还有遗漏，需要在基础内存和所有权修复后用确定性交错验证。
- 3.30 已执行三架构用户态对内核 text/rodata/data/页表/MMIO 的直接读写攻击并验证异常隔离；3.40 补齐原生信号帧/备用栈输入验收。经 syscall 用户指针的完整攻击矩阵及共享 exec 协调仍未完成，不能从这些已测边界外推。
- 未完成所有功能的真实硬件覆盖、长期负载、全部 FP/SIMD/向量扩展、完整文件系统格式攻击面、第三方代码、所有锁顺序和每条系统调用的穷尽检查。已有有限 Pi 真机结果不关闭这些缺口。因此“本文列出的问题全部修复”不等于“内核再无缺陷”。

这些限制不妨碍开始已经有充分证据的修复。应先消除确定的所有权和权限错误，再用更可信的运行状态定位剩余故障。

## 14. 最终建议

Moss 当前最需要的是建立一条可信的工程闭环：**正确拥有内存 → 正确隔离用户态 → 正确保存/恢复现场 → 原子调度与唤醒 → 完整退出回收 → 测试能真实判错**。内核页权限、原生信号帧、伪 RCU 替换和退出切换已有明确验收或修复；共享 VM、调度等待、资源并发与真机验收仍有独立缺口，不能由单次演示替代。

在此基础上，现有代码完全可以继续演进为可靠的多架构研究内核。优先修复本文 P0/P1，按阶段验收；暂缓新增复杂功能，保留简单、可解释、有界且失败行为明确的实现。后续方案若改变本文判断，应附新的源码或运行证据，并更新对应条目的事实状态与验收结果，而不是只修改完成标记。
