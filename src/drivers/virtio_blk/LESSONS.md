# Virtio block regression lessons

## Separate elapsed time from a stalled clock

2026-12-30, `arm64-relwithdebinfo` catalog 108, CTest 28, `storage.virtio/sector_io`.
One flush failed and five unchanged retries passed. The assertion did not capture the
error, so the cause of that failure remains open. A separate deterministic check exposed
an early timeout after a million fast polls while the counter was still advancing.
Ordinary QEMU runs with prompt completion missed this boundary.

Build the [driver](src/virtio_blk.cppm) with its `PollDeadline` assertions. A counter
advance just before the stalled limit must reset the count. A frozen clock must still
time out, and the elapsed limit must apply even when every poll observes progress.
Run `uv run ctest --preset arm64-relwithdebinfo-test -I 28,28 --output-on-failure`
and retain the first error code and quarantine state if the flush fails again.

2026-12-30, catalog 122, `riscv64-relwithdebinfo` CTest 29. The guest reported
`Timeout` on flush, acknowledged reset and passed readback. Three retries passed.
The error did not distinguish capacity polling from used-ring completion. The driver
now reports phase, elapsed ticks and consecutive stalled samples before reset.

The deadline arithmetic tests missed a separate last-probe race. The device may
complete between an unsuccessful probe and the deadline sample. Build the driver
with the `poll_until` assertions to check readiness on that final sample and
bounded failure when the device remains busy. Run
`uv run ctest --preset riscv64-relwithdebinfo-test -I 29,29 --output-on-failure`.
The original logs cannot establish whether this race caused either flush failure.

2026-12-31, reproduced at `f0c4d256`. Four background `dd bs=4M count=64 conv=fsync`
loops on the build filesystem made every ARM64 Debug and RV64 RelWithDebInfo flush
time out after a full second with used index 9 instead of 10 and no stalled samples.
A 512-byte host `fdatasync` took 0.33–2.49 s under the same load. QEMU completes a
flush only after that call, so the one-second deadline reported a healthy device as
failed. Unloaded retries and the earlier traces finished their host flushes quickly.
Request completions now wait up to the 30 s Linux block default. Run
`uv run scripts/kernel_validation.py run --manifest build/<preset>/moss-artifacts.json
--workload storage.virtio` during the same `dd` loops on both architectures. See
[§3.168](../../../moss-todo.md#3168-virtio-flush-latency-under-host-write-pressure-2026-12-31).
