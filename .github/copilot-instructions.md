# Moss：Copilot 工作入口

先读[仓库工程规则](../AGENTS.md)，再沿每条受影响路径读取适用的 `AGENTS.md`、说明和本地补充。
修改代码或测试前查阅各级 `LESSONS.md` 和 `LESSONS.local.md`。根文件或跨目录任务也按仓库规则查对应指引。

## 按任务定位

- [构建](../cmake/AGENTS.md)：工具链要求和配置步骤见 [README](../README.md)。用 `uv run` 调用 CMake、CTest。
  `uv run build.py -j 2` 限制并发的 preset 数，不限制单次编译的并行度。分配器测试可能触及整块 guest RAM。
- [内核源码](../src/AGENTS.md)：`src/aal` 提供 `moss.arch`，`src/hal` 提供硬件抽象，
  `src/boot/src/arch/` 和 `src/linker/` 按架构组织。模块布局和常见编译错误见
  [moss-cpp-modules](../.claude/skills/moss-cpp-modules/SKILL.md)。
- [用户态](../src/userspace/AGENTS.md)：按 [ADR-0036](../docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md)
  核对内核与服务的职责。普通 POSIX 执行和 VFS 保留在内核；跟踪实际消费者，不能把旧迁移计划当作现行要求。
- [内核验证](../src/test/AGENTS.md)：变更用例时按清单核对主机、内核注册与用户态执行顺序。
  修改运行器、产物或真机工具时另查[脚本约束](../scripts/AGENTS.md)。

## 常用入口

在仓库根执行，按需替换架构。先构建对应 preset，再启动生产镜像或运行定向验证：

```sh
uv run cmake --preset arm64-debug
uv run cmake --build --preset arm64-debug
uv run qemu.py --manifest build/arm64-debug/moss-artifacts.json
uv run ctest --preset arm64-debug-test -R '^moss-functional-vfs$' --no-tests=error
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json --workload users.signals
```

- [调试](../.claude/skills/moss-build/SKILL.md)：`qemu.py --debug` 在 `localhost:1234` 等待 GDB。
  x64 使用 manifest 对应的 ELF；ARM64/RV64 从 QEMU `info roms` 取得实际加载基址，再载入符号。
- [覆盖率](../README.md#coverage)单独选择。验证报告默认在 `build/<preset>/validation/<id>/results.json`，
  失败时查对应 workload 的 `diagnostics/`。历史结果、当前源码和本次实测须分开报告。
- [质量门禁](../.claude/skills/moss-quality-gate/SKILL.md)：`uv run lint.py --check --changed` 适合迭代，
  不替代提交前检查。变更接口或头文件时注意实际编译数据库覆盖的架构。
  提交格式见[提交规范](../.claude/skills/moss-commit/SKILL.md)。
