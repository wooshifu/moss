# 主机工具回归经验

## Include the temporary root in Unix socket length checks

2026-12-31. With a long `TMPDIR`, four QMP fixture tests raised `AF_UNIX path
too long` and the x64 Debug `resources` guest failed before `ready`. Keeping
sockets outside the report directory did not bound the temporary root. Use
`socket_directory` with the longest endpoint name. Run `uv run python -m pytest
scripts/tests/test_qemu_sockets.py scripts/tests/test_qemu_diagnostics.py` and
repeat `resources` and the PVH scenarios under the same long root.

## Do not finalize a failed report write as a successful run

2026-12-31. Blocking the JUnit destination made the runner exit 1 after publishing
`finalized=true` in JSON. A transient partial XML write also let the old `finally`
block republish success. Normal output and cancellation tests missed storage errors.
Stage both files, publish JSON last and restore the previous XML on a JSON replacement
error. Test both replacements and an interrupted XML write with `uv run python -m pytest
scripts/tests/test_kernel_validation.py -k 'report_publish_failure or partial_junit_write'`.
This does not provide crash consistency across two files.

## Require all requested console writes before a live case passes

2026-12-30. The live runner accepted a successful IRQ case after fewer than two writes
and sent a third byte on an extra marker. Normal guest logs always contained both
requests. Keep input progress separate from passive replay and record each write
after it succeeds. Run
`uv run python -m pytest scripts/tests/test_kernel_validation.py::test_live_irq_fixture_requires_two_inputs`
and the fragmented PTY exchange in `scripts/tests/test_rpi.py`.

## Reject contradictory guest skip counts

2026-12-30. A v1 guest could send `skipped=1` alongside passing counts on `case_end` or `end`.
The parser allows event-specific fields. Tests for host-side `not_run` did not exercise this input.
Keep skip assignment on the host and replay both completions with
`uv run python -m pytest scripts/tests/test_kernel_validation.py::test_guest_skip_cannot_pass`.

## Reconcile completion counts with terminal events

2026-12-31. A full set of passing case counts hid a reported `invalid_control`
exit, and `invalid_sample` was still comparable offline. `self.fail` also accepted
failure in the wrong case. Clean output never emits these contradictory records.
Check the shared parser and the Pi PTY collector with `uv run python -m pytest
scripts/tests/test_kernel_validation.py scripts/tests/test_rpi.py -k 'error_reason
or fatal_case_cannot or expected_assertion_must_stop or invalid_saved_measurements'`.
Keep normal failing suites' original assertion results and diagnostic reasons.

## Keep cancellation handlers active through guest cleanup and report publication

2026-12-30, `users.lifecycle --stability`. SIGTERM during `wait()` left a started guest in `not_run`.
A second SIGTERM before the final write left the initial empty report. Testing an interrupt during
polling or returning a cancelled result missed both windows. Request cancellation without raising
from the handler, finish reaping and retain the guest's checkpoints and original outcome in the report.
Replay the signals in a disposable host process with a simulated guest.

```sh
uv run python -m pytest scripts/tests/test_kernel_validation.py::test_sigterm_preserves_reports_and_reaps_guest
```

2026-12-30. The production boot probe had the same gap. RV64 Release
`run-dip62spb` ended on SIGTERM without a report. A disposable runner reproduced lost
ownership during launch and a missing report on a second signal while waiting. Previous
tests only signalled the guest. Run `uv run python -m pytest
scripts/tests/test_production_boot.py::test_production_cancellation_keeps_report_and_reaps_guest`.

## Check the highest CPU index used by each selected suite

2026-12-30, catalog 125. `users.signals/console_multi_reader` timed out on all three
RelWithDebInfo targets with `--cpus 2`. The second reader needs CPU 2. The default
four-CPU runs concealed the missing admission check. Three CPUs passed on the same
images. Verify early rejection before loading the manifest with
`uv run python -m pytest scripts/tests/test_kernel_validation.py::test_three_cpu_fixture_rejects_two_cpus_before_loading_artifacts`.

2026-12-31, catalog 138. A single-CPU run reached `pipe_cross_cpu_roundtrip`
(`users`), `roundtrip` (`users.ipc`) or `irq_before_registration`
(`users.console_irq`) before failing. All three need CPU 1. Check rejection before
manifest loading with `test_smp_workload_rejects_one_cpu_before_loading_artifacts`
and keep single-CPU suites such as `users.libc` available.

## 串口探针按事件顺序判定，不按缓冲区结尾判定

2026-10-18，`67a3032a`。只检查缓冲区是否以 prompt 结尾，会把下一条异步服务日志误判为超时，
也可能接受发送探针前的旧结果。只测完整、无后续日志的响应会漏掉两种错误。
[串口回放与真机记录](../docs/rpi3b-shell-check-validation.md)要求发送后先收到独立结果行，再出现下一次 prompt。

用 [POSIX PTY 回归](tests/test_rpi.py)检查分包、异步日志、回显和旧结果；这是主机检查，不依赖真机：

```sh
uv run python -m pytest scripts/tests/test_rpi.py::test_boot_check_requires_command_output
```

2026-12-30. The same issue recurred in [the performance collector](rpi_perf.py). A service log after the prompt
kept the collector waiting. Searching for any zero exit status also let a second status hide a failure.
The original tests always ended at the prompt with one status. Replay split reads and require one
`RPI_PERF_DONE`, one `RPI_COMMAND_STATUS=0` and a subsequent prompt in that order.

```sh
uv run python -m pytest scripts/tests/test_rpi_perf.py::test_measure_replays_completion_in_order
```

## Use the same expected outcome for validation and reporting

2026-12-30, `arm64-debug` report `1798578285109573570`. The runner accepted the deliberate
`self.fault` page fault, but a separate report mapping recorded `expected="pass"` and JUnit emitted an error.
Protocol checks alone missed the disagreement. Check both JSON and JUnit with and without the fault diagnostic.

```sh
uv run python -m pytest scripts/tests/test_kernel_validation.py::test_arm64_fault_selftest_reports_require_evidence
```
