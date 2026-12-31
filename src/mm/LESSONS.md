# Memory management regressions

## Free shared page indices when a live file becomes empty

2026-12-30, catalog 134, ARM64 RelWithDebInfo. Truncating a mapped file to zero
released all its frames but kept its page-index allocation until regrowth or
destruction. The final free-page count missed heap retention while a view survived.
Compare heap bytes immediately across truncation and preserve the mapping for
later faults. Run `uv run scripts/kernel_validation.py run
--manifest build/arm64-relwithdebinfo/moss-artifacts.json --workload syscall_contracts`.
See [the allocation matrix](../test/validation/core_syscall.cpp).
