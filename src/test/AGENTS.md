# Kernel validation

Inherit the [repository rules](../../AGENTS.md) and [source rules](../AGENTS.md). Exercise
[real kernel paths](../../docs/adr/0001-validate-real-kernel-functions.md). The
[dedicated validation image](../../docs/adr/0002-dedicated-kernel-validation-image.md) `moss.test.elf` reuses
production modules and initialization. Do not substitute test implementations or coverage-only production branches.

## Adding or changing cases

1. Use [ut_kernel](framework/ut_kernel.hpp) for explicit registration. Call `ut::register_suite` and `ut::register_test`
   in [declare_cases()](validation/registry.cpp) or a domain's `register_*_cases()` function. Tests in `validation/`
   are ordinary translation units that import production modules, not module implementation units. List new files in
   [CMakeLists.txt](CMakeLists.txt).
2. Maintain the host's independent [CATALOG](../../scripts/kernel_validation.py). Match case names, counts and order
   within each suite. Update `CATALOG_VERSION` and [protocol tests](../../scripts/tests/test_kernel_validation.py)
   when identities or meanings change. Never derive expected cases from guest output.
3. For `users` and `users.*`, `empty_case` is a placeholder. Match positional indices in
   [validation.c](../userspace/validation.c) and its [domain implementations](../userspace/validation/).
   `control(1, index, ...)` starts a case; `control(2, passed, errors)` reports its result. Check the
   [userspace build and fixtures](../userspace/AGENTS.md) as well.
4. For suite changes, check `FUNCTIONAL`, architecture selection in `functional_workloads()`, CPU requirements and
   [CTest registration](../../cmake/AGENTS.md) separately. Run affected suites explicitly with the
   [runner](../../docs/kernel-validation-usage.md#build-and-test) and `--workload <suite>`. Confirm the intended cases
   actually ran in the report. See the [page-table regression](LESSONS.md).

## Isolation and failures

[Boot a fresh guest per functional suite](../../docs/adr/0003-suite-level-kernel-test-isolation.md). Cases within a
suite run sequentially and share state. Release resources and check cleanup after each case. Isolate cases that panic,
fault fatally or cannot restore global state. Stop the suite on the first failure and mark remaining cases `not_run`.
Inspect `results.json` and available `diagnostics/`. Record retries separately.
