# Working on Moss

**Must** and **must not** are requirements. **Prefer** sets the default among choices that satisfy them.

## Before editing

1. Define the observable outcome, failure conditions and acceptance check. Treat one-off diagnostics, experiments,
   test runs and benchmarks as temporary tasks unless the user asks for a lasting change.
2. From the root down each affected path, read the existing `README.md`, `AGENTS.md`, `README.local.md` and
   `AGENTS.local.md`. Before changing code or tests, also read [LESSONS.md](LESSONS.md) and `LESSONS.local.md`
   along those paths. Identify applicable regressions. Child rules supplement parent rules; local guidance and
   lessons must not override shared rules.
3. If `.codegraph/` exists, use `codegraph_explore` or `codegraph explore` first to locate code and trace callers.
   Check build files, manifests and test registration for affected consumers, architecture variants and failure paths.
4. Obtain user authorization before changing engineering rules. Review relevant [ADRs](docs/adr/) and record lasting
   decisions on ownership, interface boundaries, dependency direction or compatibility before implementation.
   Use [CONTEXT.md](CONTEXT.md) for terminology, [ADR-0036](docs/adr/0036-develop-a-general-purpose-hybrid-kernel.md)
   for the current hybrid kernel boundary and the [roadmap](docs/kernel-roadmap.md) for progress. A design decision
   is not evidence of implementation or acceptance.

For root files and cross-directory changes, also consult the relevant guides and lessons in their directories:

- `CMakeLists.txt`, presets, `build.py`, CTest or coverage: [build rules](cmake/AGENTS.md).
- Python tools, `qemu.py`, artifacts or runners: [host tooling](scripts/AGENTS.md).
- Kernel, modules or shared ABI: [source rules](src/AGENTS.md).
- Services, mlibc or initramfs: [userspace](src/userspace/AGENTS.md).
- Validation images, catalog, `@@MOSS` protocol or test cases: [kernel validation](src/test/AGENTS.md).
- Pi 3B+ deployment, debugging or measurement: [hardware runbook](.agents/skills/moss-rpi3b-hardware/SKILL.md).
  An acceptance requirement does not authorize device operations.

## Temporary work and local guidance

- Report temporary results in the reply, not shared documentation. Keep scratch scripts, notes and logs in
  `build/tmp/` or outside the repository. Standard tools still write to `build/<preset>/`. Never stage temporary files.
- Removing a worktree or running `build.py --clean` removes `build/tmp/`. Archive evidence needed for later acceptance
  outside disposable directories. Preserve the first failure and record retries separately. Keep personal paths,
  private device identifiers and credentials out of shared files.
- At the nearest applicable directory, use `AGENTS.local.md` for personal workflows, `README.local.md` for machine
  setup and `LESSONS.local.md` for environment-specific findings. Never stage or commit these files.
- For unfinished work, prefer a local handoff with the objective, acceptance criteria, changed files, verified results,
  gaps and next command. On resumption, compare it with the worktree and rerun the relevant check.

## Implementation and lessons from defects

- Preserve caller behavior outside the requested change. Prefer existing interfaces, build entry points and fixtures.
  Add or extend tests for changed behavior. Write shared `AGENTS.md` and `README.md` files in English.
- Use only uv-managed Python 3.14+ for scripts and tools unless explicitly asked otherwise. Run scripts with
  `uv run script.py`. Declare dependencies in [pyproject.toml](pyproject.toml). Prefer established libraries that
  simplify the logic and keep it readable and maintainable.
- Reproduce a defect at the reported entry point under the reported conditions. Use the same deterministic test or
  command before and after the fix. Confirm it fails for the reported reason and passes after the fix. Explain what
  earlier checks missed. If reproduction is blocked, report the gap rather than claiming a verified fix.
- Record reusable lessons in the root `LESSONS.md` for project-wide issues or in the owning directory for local ones.
  Create the file on first use. Link to the original entry from other affected modules. Give each entry a descriptive
  heading, observation date, commit or reproducer, gap in earlier checks and test or command that catches the defect.
- Append recurrences to the same entry. After observations on three distinct dates, assess whether a formal rule is
  warranted. Obtain approval before changing `AGENTS.md`. Reduce an entry to a link when a test or approved rule fully
  explains it. Remove obsolete entries and their links when the behavior is retired.

## Verification and delivery

- For tooling, run the relevant `uv run python -m pytest` tests. Kernel, ABI and shared build changes must build on
  ARM64, x64 and RISC-V 64. Exercise affected QEMU suites and production consumers. See the [README](README.md) and
  [build guide](.claude/skills/moss-build/SKILL.md). Never weaken assertions, lower thresholds or exclude code to pass.
- Feature acceptance requires a physical Pi 3B+ run under ADR-0036. Mark missing hardware acceptance as pending.
  Compare Release builds on the same board with equivalent workloads. Record conditions and raw samples. QEMU timing
  cannot establish board performance; batch averages cannot establish per-operation tail latency.
- Report commands, environment, source and image identity, results and gaps. Distinguish host, QEMU, hardware and
  historical evidence. Limit claims to tested configurations. Verify documentation examples and link targets.
  When updating acceptance status, keep [capability](todo.md) and [audit](moss-todo.md) entries in sync and cite the
  exact preset, report and remaining gaps.
- Before staging an authorized commit, follow the [quality gate](.claude/skills/moss-quality-gate/SKILL.md): build,
  then `uv run lint.py --check`, `uv run ruff check .` and `uv run format --check`. All must pass with zero errors
  and warnings. Keep `-Weverything -Werror` and clang-tidy `WarningsAsErrors: '*'`. Use `--preset <name>` for lint
  on another configured architecture.
- Follow the [commit convention](.claude/skills/moss-commit/SKILL.md): `[module][subsystem] description` with a
  lowercase English imperative subject. The body is optional. Never add a `Co-Authored-By` or other AI attribution.
