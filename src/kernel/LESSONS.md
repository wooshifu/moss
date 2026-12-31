# Kernel syscall regressions

## Check clock selection separately from copyout

2026-12-31, ARM64 RelWithDebInfo, `users.timers/invalid_arguments`, mask `0x180`.
An unsupported ID with a null output returned an error even when `clock_gettime`
ignored the ID. With a writable output it succeeded and replaced the sentinel.
Check both unsupported IDs with valid storage and require `EINVAL` and unchanged
bytes. Run `uv run scripts/kernel_validation.py run --manifest
build/arm64-relwithdebinfo/moss-artifacts.json --workload users.timers`.
See [ADR-0073](../../docs/adr/0073-validate-native-clock-ids.md).
