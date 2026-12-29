# Host tools and runners

Inherit the [repository rules](../AGENTS.md). These rules also apply to Python tools at the root. Put regressions in
[scripts/tests](tests/) and run `uv run python -m pytest scripts/tests/<test_file>` from the root. For build
orchestration, also read the [build rules](../cmake/AGENTS.md).

- Load the manifest with [Artifacts.load()](artifacts.py). Resolve artifacts by key rather than guessing names or
  mixing presets. `record_validation_provenance()` binds source, image, initramfs and symbol identity after linking.
  Validate and freeze matching inputs for each run. Report missing provenance as unknown rather than inferring it
  from the current checkout.
- [qemu.py](../qemu.py) boots the production image. In [kernel_validation.py](kernel_validation.py), use
  `functional_workloads()` for architecture-specific defaults and `Protocol` to validate `@@MOSS` events.
  For protocol or catalog changes, follow the [validation checklist](../src/test/AGENTS.md) and update the
  [host regressions](tests/test_kernel_validation.py).
- Use a fresh output directory per run. Retain failure reports, raw logs and `not_run` cases. Report host parsing,
  QEMU and board results separately. A serial `PASS` line cannot replace a complete protocol exchange.
  For console checks, see the [PTY regression](LESSONS.md).
- Before operating a Pi, check authorization, board identity and exclusive access per the
  [hardware runbook](../.agents/skills/moss-rpi3b-hardware/SKILL.md). Use [rpi.py](rpi.py) with the board's firmware
  DTB, cache handoff and full upload readback. Never take over another session, reset without permission or overwrite
  failure evidence. `deploy --check` only verifies a shell round trip. For kernel suites, follow the
  [physical validation procedure](../docs/rpi3b.md#physical-kernel-suite-validation).
