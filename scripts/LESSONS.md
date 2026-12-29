# 主机工具回归经验

## 串口探针按事件顺序判定，不按缓冲区结尾判定

2026-10-18，`67a3032a`。只检查缓冲区是否以 prompt 结尾，会把下一条异步服务日志误判为超时，
也可能接受发送探针前的旧结果。只测完整、无后续日志的响应会漏掉两种错误。
[串口回放与真机记录](../docs/rpi3b-shell-check-validation.md)要求发送后先收到独立结果行，再出现下一次 prompt。

用 [POSIX PTY 回归](tests/test_rpi.py)检查分包、异步日志、回显和旧结果；这是主机检查，不依赖真机：

```sh
uv run python -m pytest scripts/tests/test_rpi.py::test_boot_check_requires_command_output
```
