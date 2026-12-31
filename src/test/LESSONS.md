# 内核验证回归经验

## Observe adoption outcomes separately from process removal

2026-12-30. The ARM64 RelWithDebInfo `falsepass126` run still passed after forcing
the CPU 1 reader to exit with code 98. Automatic reaping made the failure invisible
to PID 1. The same forced failure was detected in `caught126` after requiring
independent success records from both descendants. Run
`uv run scripts/kernel_validation.py run --manifest build/arm64-relwithdebinfo/moss-artifacts.json
--workload users.signals`. See the [process lesson](../process/LESSONS.md#check-both-orders-of-orphan-adoption)
for the separate wakeup and retained-status checks.

## Keep synthetic runqueues local to scheduler validation

2026-12-30, `x64-debug` CTest 18, catalog 112. The guest disappeared during
`scheduler/load_balancer_contracts`. Ten unchanged retries passed without explaining
the exit. Separately, the isolation check in report `1798585234232660898` showed
the case publishing stack-local scheduler and balancer pointers to other CPUs.
Earlier checks inspected only migration results. Keep valid migrations on the local
objects, exercise the global idle helper with an invalid CPU and check the live
identities. Run `uv run ctest --preset x64-debug-test -I 18,18 --output-on-failure`.

## Exhaust the smallest object in a mixed allocation test

2026-12-30, `arm64-debug` reports `1798577625152130193` and `1798577657853795941`.
At source `0b404e6b41e4`, [allocation_failures](validation/core_syscall.cpp) exhausted
64-byte requests but a smaller domain scope still fit. An earlier process layout hid the gap.
Exhaust down to the pointer-sized records that track heap pressure. Check for `ENOMEM`
and successful creation and close after release. Run `uv run scripts/kernel_validation.py run
--manifest build/arm64-debug/moss-artifacts.json --workload syscall_contracts`.

## Keep test firmware away from live interrupt routing

2026-12-30, `arm64-release` report `1798576438123363773`. Replacing the global topology
while testing [FDT](validation/core_fdt.cpp) redirected secondary CPU interrupt accesses.
Local IRQ masking and passing case counts missed the other CPUs' external aborts. Parse into a
private destination. Run `uv run scripts/kernel_validation.py run --manifest
build/arm64-release/moss-artifacts.json --cpus 16 --workload fdt --workload internals`
and check the guest result as well as each case.

## Advance both peers before reusing an SMP fixture

2026-12-30, `arm64-debug` report `1798568364130016376`. A single COW round could pass
even though cleanup let the peer observe a previous phase during the next round.
Use the same advancing phase on both CPUs. Run `uv run scripts/kernel_validation.py run
--manifest build/arm64-debug/moss-artifacts.json --workload mm.concurrent` through the
allocation failure and single-page retry.

## Debug 下同一函数的多个场景可能累积栈占用

2026-12-29，Clang 24 编译 `arm64-debug` 时，[FDT 用例](validation/core_fdt.cpp) 的每个场景都为设备树和平台快照预留独立栈槽，`memory_layout` 超时，`parser_edges` 的栈帧超过 1 MiB。优化后的 Coverage 构建通过，普通短 CTest 未注册该套件。大型夹具应由各场景在栈外独立持有。

构建 `arm64-debug` 后按单核配置运行，核对 `memory_layout` 和 `parser_edges` 均完成：

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --cpus 1 --workload fdt
```

2026-12-30, recurrence in [scheduler_state_matrix](validation/core_scheduler.cpp). Two scheduler
fixtures consumed an 81,856-byte Debug frame. The guest stopped during construction of the second
fixture before reporting the next assertion. The FDT check above never runs the scheduler workload.
Using heap-owned fixtures reduced the measured frame to 12,960 bytes in that build. Reproduce with
`uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload scheduler`.

## Release the actual COW owner before counting page references

2026-12-30, [mm.permissions](validation/memory.cpp). The stale-COW fixture retained
its parent while expecting the child's page to have one reference. Checking only the child PTE missed
the surviving owner. Releasing the parent first lets the test check both transitions from two owners
to one and then zero. Reproduce with `uv run scripts/kernel_validation.py run --manifest
build/arm64-debug/moss-artifacts.json --workload mm.permissions`.

## Run the last registered userspace case

2026-12-30, [users.ipc](../userspace/validation.c). The host and kernel both registered
`queued_reply_exit`, but the guest stopped after case 22. Agreement between catalogs missed this
execution gap. Run `uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json
--workload users.ipc` and check the last case and the suite end in the finalized report.

## 页表反例不能假定低地址未映射

2026-12-30, `arm64-debug` report `1798577000023658712`. An address rejected by user copies can
still belong to the reserved low 4 GiB on all three architectures. Use a separate valid user gap
for sparse unmap. Check both outcomes in `syscall_contracts/edge_paths` using the command above.

2026-11-25，`6badaf2e`。x64 启动仍使用低地址恒等映射，对固定低地址做负向 unmap 可能拆掉活跃内核映射。
其他架构的结果不能证明该地址在 x64 也空闲。[mapping_edges](validation/core_page_table.cpp) 改用预留的未映射范围。

普通短 CTest 不含 `page_table`。构建 `x64-debug` 后，在仓库根显式运行整个套件，核对 `mapping_edges`：

```sh
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json --workload page_table
```

## Guest registration precedes workload selection

2026-12-30, catalog 119. ARM64 exceeded the registry's 400 slots before sending ready.
The default functional count omitted registered cases, and both other Debug architectures fit.
After extending the catalog, run the ARM64 guest and inspect the serial log for `case_capacity`
if readiness fails. See [the two failed boots and rerun](../../moss-todo.md#3137-clone-rollback-with-the-parent-active-on-cpu-1-2026-12-30).

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload mm.concurrent
```

## Assert the origin and effect of a return frame

2026-12-30, `x64-debug`, catalog 124, `syscall_contracts/kernel_entry_edges`. The privileged
probe changed status after setting a user CS. A successful return alone passed even when the
handler performed the user checkpoint. Set the architectural origin field and check
`from_user()`. A pending syscall restart must survive both a kernel return and a user frame
without a current thread. It must clear on the next user return with the thread restored.

```sh
uv run scripts/kernel_validation.py run --manifest build/x64-debug/moss-artifacts.json --workload syscall_contracts
```
