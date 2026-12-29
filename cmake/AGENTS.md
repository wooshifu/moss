# Build and test registration

Inherit the [repository rules](../AGENTS.md). These rules also cover the root [CMakeLists.txt](../CMakeLists.txt)
and [build.py](../build.py).

- Keep CMake flat, name variables by purpose and explain non-obvious branches. Follow the existing split between
  [common presets](presets/base.json) and [architecture presets](presets/arch/) for toolchain, ISA and compiler flags.
  ARM64, x64 and RISC-V 64 each produce their own native image.
- Follow [ADR-0005](../docs/adr/0005-generic-kernels-and-independent-runners.md): configure and build without QEMU.
  Keep artifact paths relative in `moss-artifacts.json`. Runners select the machine, CPU, RAM, firmware and DTB at
  launch. For manifest changes, check the [runners](../scripts/AGENTS.md) and
  [artifact tests](../scripts/tests/test_artifacts.py).
- `uv run build.py` runs Debug, Release and RelWithDebInfo workflows for all three architectures by default.
  Select `<arch>-coverage` explicitly. ARM64 enforces thresholds; x64 and RISC-V 64 publish reports only.
  Run the [build tests](../scripts/tests/test_build.py) after changing preset selection.
- For [suite changes](../src/test/AGENTS.md), check `moss_add_functional_suite()`, `moss_add_selftest()`, architecture
  conditions and coverage report dependencies in the root CMake file. Routine CTest only runs a short subset.
  After configuring, list actual registrations with `uv run ctest --preset arm64-debug-test -N` or the target preset.
