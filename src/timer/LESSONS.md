# Timer regression lessons

## Block rearming until synchronous cancellation observes callback completion

2026-12-30, MOSS-019. [`cancel_sync()`](src/timer.cppm) dequeued the timer and then waited for
`callbacks_in_flight_` to reach zero. Once the callback finished, another CPU could restart the timer
or reserve a slot before the waiter reacquired `queue_lock_`. Cancellation could then return with a new
expiry or reservation still live. Count waiters under the same lock as dequeue and reject reuse until
the last waiter observes completion. Owners still need to exclude new users before freeing the timer or its data.

The earlier check tried to restart a periodic timer while its callback was still running.
[`users.timers/cancel_in_flight`](../test/validation/timer_control.cpp) now also pauses CPU1 in
`moss_validation_timer_cancel_wait` outside the lock. After the second one-shot callback returns,
CPU0 checks that `start_relative()` and `reserve()` both return `InvalidState`. CPU1 then checks that
`reserve()` succeeds after `cancel_sync()` returns.

Run the suite from the repository root with an up-to-date validation image and at least three CPUs.

```sh
uv run scripts/kernel_validation.py run --manifest build/arm64-debug/moss-artifacts.json \
  --cpus 4 --workload users.timers
```
