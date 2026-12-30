# 主机工具回归经验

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
