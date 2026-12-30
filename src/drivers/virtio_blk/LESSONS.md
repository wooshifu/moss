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
