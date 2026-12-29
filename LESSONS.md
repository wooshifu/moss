# Moss 跨模块回归经验

## ARM64 可执行页重新发布要在真机验证

2026-10-18，`c79f2c62`。旧实现把首次调度时的本核指令缓存失效当作发布，遗漏了随后缺页填充、
物理页复用和跨核取指。同一旧实现在 QEMU ARM64 通过，在 Pi 3B+ 读到了旧指令。
见[真机红绿对照](docs/rpi3b-instruction-cache-validation.md)。

获授权后按[真机套件流程](docs/rpi3b.md#physical-kernel-suite-validation)运行 `--workload users.vm`，
核对 [instruction_publication](src/userspace/validation/vm.c)：同一物理页重填后，CPU0、CPU1 和回迁后的 CPU0
都应执行新指令。仅在 QEMU 运行该套件无法排除这次缓存问题。
