import moss.std;
import moss.types;
import moss.arch;
import moss.abi;
import moss.hal.timer;
import moss.boot;
import moss.fdt;
import moss.mm;
import moss.vfs;
import moss.process;
import moss.timer;
import moss.containers;
import moss.smart_ptr;
import moss.hal.uart;
import moss.hal.mmu;
import moss.logging;
import moss.drivers;
import moss.result;
import moss.platform;
import moss.interrupts;
import moss.drivers.console;

#include "framework/benchmark.hpp"
#include "framework/ut_kernel.hpp"
#include "hardware_regression.hpp"
#include "queue_regression.hpp"
#include "scheduler_regression.hpp"
#include "validation/core_cases.hpp"
#include "validation/isolation.hpp"
#include "validation/memory_cases.hpp"
#include "validation/memory_internal.hpp"
#include "validation/resources.hpp"
#include "validation/runtime.hpp"
#include "validation/runtime_state.hpp"
#include "validation/smp_cases.hpp"
#include "validation/uaccess.hpp"
#include "validation_internal.hpp"

#include "validation/timer_control.hpp"

using namespace moss::kernel;
namespace ut = boost::ut;
namespace bench = moss::bench;

namespace moss::test::validation {
namespace {
struct TimerCapacity {
  // One more than the production timer heap's 256 slots forces exhaustion;
  // the 1000-second delay prevents test timers from expiring during setup.
  timer::HrTimer *timers = new timer::HrTimer[257];
  timer::HrTimer reserved;
  bool full = false;

  TimerCapacity() {
    if (!ut::expect(timers != nullptr)) {
      return;
    }
    reserved.init(timer::TimerMode::OneShot, [](void *) noexcept {});
    ut::expect(static_cast<bool>(reserved.reserve()) && !reserved.is_active());
    constexpr u64 delay_ns = 1000000000000ULL;
    unsigned active = 0;
    for (unsigned i = 0; i < 257; ++i) {
      timers[i].init(timer::TimerMode::OneShot, [](void *) noexcept {});
      auto started = timers[i].start_relative(delay_ns);
      ut::expect(started ? timers[i].is_active()
                         : started.error() == ErrorCode::ResourceExhausted && !timers[i].is_active());
      full = full || (!started && started.error() == ErrorCode::ResourceExhausted);
      active += timers[i].is_active();
    }
    // The scheduler tick and the unused reservation both occupy fixed slots.
    ut::expect(full && active == 254);
    auto &retry = timers[256];
    const auto denied = retry.reserve();
    ut::expect(!denied && denied.error() == ErrorCode::ResourceExhausted);

    // Cancelling twice frees exactly one slot. Reuse it first as an unarmed
    // reservation, then as a queued timer, leaving the sleep fixture full.
    timers[0].cancel_sync();
    timers[0].cancel_sync();
    ut::expect(static_cast<bool>(retry.reserve()) && !retry.is_active());
    const auto blocked = timers[0].start_relative(delay_ns);
    ut::expect(!blocked && blocked.error() == ErrorCode::ResourceExhausted && !timers[0].is_active());
    retry.cancel_sync();
    ut::expect(static_cast<bool>(timers[0].start_relative(delay_ns)) && timers[0].is_active());
    // An exhausted heap cannot steal the reserved slot needed when the call
    // finally acquires a finite deadline.
    ut::expect(static_cast<bool>(reserved.tighten(timer::TimerSubsystem::instance().now_ns() + delay_ns)) &&
               reserved.is_active());
  }

  ~TimerCapacity() {
    reserved.cancel_sync();
    if (!timers) {
      return;
    }
    for (unsigned i = 0; i < 257; ++i) {
      timers[i].cancel_sync();
      ut::expect(!timers[i].is_active());
    }
    delete[] timers;
  }
};
TimerCapacity *sleep_capacity = nullptr;
u64 sleep_capacity_heap_before = 0;

struct TimerTightenObservation {
  timer::HrTimer *timer = nullptr;
  u64 deadline_ns = 0;
  u64 fired_ns = 0;
  u32 calls = 0;
  bool in_flight_tighten_ok = false;

  static void callback(void *data) noexcept {
    auto &self = *static_cast<TimerTightenObservation *>(data);
    self.fired_ns = timer::TimerSubsystem::instance().now_ns();
    // One nanosecond is the smallest strictly earlier expiry. The old
    // callback was already dispatched after it, so this must not wait.
    self.in_flight_tighten_ok = static_cast<bool>(self.timer->tighten(self.deadline_ns - 1));
    __atomic_store_n(&self.calls, 1U, __ATOMIC_RELEASE);
  }

  bool fired() const { return __atomic_load_n(&calls, __ATOMIC_ACQUIRE) != 0; }
};

struct TimerCancellation {
  static constexpr u32 arm_failed = 2;
  timer::HrTimer pending;
  timer::HrTimer remote_probe;
  timer::HrTimer exit_probe;
  shared_ptr<process::Process> exit_owner;
  process::Thread *exit_thread = nullptr;
  u32 exit_fired = 0, exit_cancelling = 0;
  bool exit_observed = false;
  u32 peers_ready = 0, peers_masked = 0, callback_cpu = ~0U;
  u32 entered = 0, release = 0, callback_returned = 0, cancel_returned = 0, observer_returned = 0;
  u32 probe_go = 0, probe_started = 0, probe_fired = 0, probe_done = 0;
  u32 probe_cancelling = 0, probe_checked = 0;
  u32 retired_fired = 0;
  containers::IrqSpinLock stack_lock;
  timer::HrTimer *stack_probe = nullptr;
  u32 stack_fired = 0, stack_cpu = ~0U, stack_waiters = 0, stack_checked = 0;
  bool both_waiting = false, second_held = false;
  bool cancel_ok = false, observer_ok = false;
  bool probe_arm_ok = false, probe_rearmed = false;

  static bool wait_bounded(auto ready) {
    const auto start = hal::timer::read_counter();
    const auto timeout = hal::timer::frequency(); // One second per handshake, including in IRQ context.
    while (!ready()) {
      if (hal::timer::read_counter() - start >= timeout) {
        return false;
      }
      arch::cpu_yield();
    }
    return true;
  }

  static bool wait_bounded(const u32 &phase, u32 target) {
    return wait_bounded([&] { return __atomic_load_n(&phase, __ATOMIC_ACQUIRE) >= target; });
  }

  static bool reuse_blocked(timer::HrTimer &probe) {
    // Cancellation must revoke the old dispatch even while a waiter is still draining.
    const auto tightened = probe.tighten(1);
    const auto restarted = probe.start_relative(1000000000ULL);
    const auto reserved = probe.reserve();
    return !tightened && tightened.error() == ErrorCode::InvalidState && !restarted &&
           restarted.error() == ErrorCode::InvalidState && !reserved && reserved.error() == ErrorCode::InvalidState &&
           !probe.is_active();
  }

  static void stack_callback(void *data) noexcept {
    auto &self = *static_cast<TimerCancellation *>(data);
    const auto cpu = arch::get_current_cpu_id();
    __atomic_store_n(&self.stack_cpu, cpu, __ATOMIC_RELAXED);
    if (__atomic_add_fetch(&self.stack_fired, 1U, __ATOMIC_RELEASE) != 1) {
      return; // Only the first dispatch has two cancellers.
    }
    // The hook runs after registration under queue_lock_. Both CPUs must be cancelling this dispatch.
    const bool joined = cpu == 0 && wait_bounded(self.stack_waiters, 6);
    __atomic_store_n(&self.both_waiting, joined, __ATOMIC_RELEASE);
  }

  bool cancel_stack_owner() {
    timer::HrTimer local;
    local.init(timer::TimerMode::OneShot, stack_callback, this);
    __atomic_store_n(&stack_probe, &local, __ATOMIC_RELEASE);
    const bool fired = local.start(1) && wait_bounded(stack_fired, 1);
    local.cancel_sync();
    // CPU1 has observed completion. CPU2 is still inside the hook outside the queue lock.
    bool blocked = fired && __atomic_load_n(&both_waiting, __ATOMIC_ACQUIRE) && reuse_blocked(local);
    // Neither a late cancel() nor a repeated cancel_sync() may clear CPU2's outstanding wait.
    local.cancel();
    blocked = blocked && reuse_blocked(local);
    local.cancel_sync();
    blocked = blocked && reuse_blocked(local);
    __atomic_store_n(&stack_checked, 1U, __ATOMIC_RELEASE);
    {
      // Join CPU2 or revoke access before a late peer can borrow this stack address on timeout.
      containers::LockGuard<containers::IrqSpinLock> guard(stack_lock);
      __atomic_store_n(&stack_probe, nullptr, __ATOMIC_RELEASE);
    }
    // After both waiters drain, dispatch the same timer again before control 23's later heap key.
    const bool reused = local.reserve() && !local.is_active() && __atomic_load_n(&stack_fired, __ATOMIC_ACQUIRE) == 1 &&
                        local.tighten(2) && wait_bounded(stack_fired, 2) && !local.is_active();
    local.cancel_sync();
    return blocked && reused && __atomic_load_n(&stack_cpu, __ATOMIC_RELAXED) == 0;
  }

  bool cancel_stack_peer() {
    if (!wait_bounded(stack_fired, 1)) {
      return false;
    }
    containers::LockGuard<containers::IrqSpinLock> guard(stack_lock);
    auto *probe = __atomic_load_n(&stack_probe, __ATOMIC_ACQUIRE);
    if (!probe) {
      return false;
    }
    probe->cancel_sync();
    return second_held;
  }

  static void exit_callback(void *data) noexcept {
    auto &self = *static_cast<TimerCancellation *>(data);
    const auto &state = self.exit_thread->state;
    const bool running = state.load() == process::ProcessState::Running;
    __atomic_add_fetch(&self.exit_fired, 1U, __ATOMIC_RELEASE);
    // do_exit marks the thread before teardown can need CPU0 to service an IPI.
    const bool observed = running && arch::get_current_cpu_id() == 0 &&
                          wait_bounded([&] { return state.load() == process::ProcessState::Terminated; });
    __atomic_store_n(&self.exit_observed, observed, __ATOMIC_RELEASE);
  }

  bool arm_exit_probe() {
    exit_owner = process::current_process();
    exit_thread = exit_owner ? exit_owner->get_main_thread() : nullptr;
    exit_probe.init(timer::TimerMode::OneShot, exit_callback, this);
    // CPU1 may exit only after CPU2 has registered its wait on CPU0's live callback.
    return exit_thread && exit_thread == process::current_thread() && exit_probe.start(1) &&
           wait_bounded(exit_cancelling, 1) && reuse_blocked(exit_probe);
  }

  bool cancel_exit_probe() {
    if (!wait_bounded(exit_fired, 1)) {
      return false;
    }
    exit_probe.cancel_sync();
    // CPU2 must see CPU1's exit before reusing the slot. CPU0 releases it after both waitpid calls.
    return __atomic_load_n(&exit_observed, __ATOMIC_ACQUIRE) && exit_probe.reserve() && !exit_probe.is_active();
  }

  bool check_owner_exit() {
    // Control 23 follows both waitpid calls. Dispatch behind the retired timer's heap key.
    const bool restore_irqs = arch::interrupts_enabled();
    arch::enable_interrupts();
    // CPU2's reservation survives its exit. Keep CPU1 pinned even on a late dispatch.
    const auto held = exit_probe.reserve();
    exit_probe.cancel_sync();
    const bool reclaimed =
        !held && held.error() == ErrorCode::InvalidState && exit_probe.reserve() && !exit_probe.is_active();
    exit_probe.cancel_sync();
    exit_owner.reset();
    const bool dispatched = __atomic_load_n(&probe_checked, __ATOMIC_ACQUIRE) &&
                            __atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) == 2 && remote_probe.start(3) &&
                            wait_bounded(probe_fired, 3);
    remote_probe.cancel_sync();
    if (!restore_irqs) {
      arch::disable_interrupts();
    }
    return reclaimed && dispatched && __atomic_load_n(&exit_observed, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&exit_fired, __ATOMIC_ACQUIRE) == 1 &&
           __atomic_load_n(&exit_cancelling, __ATOMIC_ACQUIRE) == 1 &&
           __atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) == 3 &&
           __atomic_load_n(&stack_fired, __ATOMIC_ACQUIRE) == 2 &&
           __atomic_load_n(&retired_fired, __ATOMIC_ACQUIRE) == 0;
  }

  static void probe_callback(void *data) noexcept {
    auto &self = *static_cast<TimerCancellation *>(data);
    if (__atomic_add_fetch(&self.probe_fired, 1U, __ATOMIC_RELEASE) == 2) {
      wait_for_phase(self.probe_cancelling, 1);
    }
  }

  bool retire_stack_timer() {
    timer::HrTimer local;
    // Keep the counter alive beyond the timer's scope, through the next dispatch.
    local.init(
        timer::TimerMode::OneShot,
        [](void *data) noexcept { __atomic_fetch_add(static_cast<u32 *>(data), 1U, __ATOMIC_RELEASE); },
        &retired_fired);
    const bool queued = local.start(1) && local.is_active();
    local.cancel_sync();
    return queued && !local.is_active();
  }

  static void callback(void *data) noexcept {
    auto &self = *static_cast<TimerCancellation *>(data);
    __atomic_store_n(&self.callback_cpu, arch::get_current_cpu_id(), __ATOMIC_RELAXED);
    __atomic_store_n(&self.entered, 1U, __ATOMIC_RELEASE);
    moss::test::validation::wait_for_phase(self.release, 1);
    __atomic_store_n(&self.callback_returned, 1U, __ATOMIC_RELEASE);
  }

  bool peer(long actor) {
    if (actor < 1 || actor > 2 || arch::get_current_cpu_id() != static_cast<u32>(actor)) {
      return false;
    }
    // Keep both peers preemptible while their parent still has to fork and
    // move from CPU1/CPU2 to CPU0. They mask IRQs only for the held callbacks.
    const bool restore_irqs = arch::interrupts_enabled();
    __atomic_fetch_or(&peers_ready, 1U << static_cast<u32>(actor), __ATOMIC_RELEASE);
    if (actor == 1) {
      moss::test::validation::wait_for_phase(probe_go, 1);
      remote_probe.init(timer::TimerMode::OneShot, probe_callback, this);
      // One nanosecond after boot is already due and precedes the scheduler
      // tick's heap key. This forces the remote tighten to replace the root;
      // hardware still applies its 100 us minimum compare interval.
      const auto reserved = remote_probe.reserve();
      probe_arm_ok = reserved && static_cast<bool>(remote_probe.tighten(1));
      __atomic_store_n(&probe_started, 1U, __ATOMIC_RELEASE);
    }
    moss::test::validation::wait_for_phase(probe_done, 1);
    // The timer queue is global: an IRQ must not take over either actor whose
    // progress the deliberately held callback needs.
    arch::disable_interrupts();
    __atomic_fetch_or(&peers_masked, 1U << static_cast<u32>(actor), __ATOMIC_RELEASE);
    moss::test::validation::wait_for_phase(entered, 1);
    if (__atomic_load_n(&entered, __ATOMIC_ACQUIRE) == arm_failed) {
      if (restore_irqs) {
        arch::enable_interrupts();
      }
      return false;
    }
    if (actor == 1) {
      // CPU0 is inside callback(), so even an already-due one-shot stays queued.
      // Restart after dispatch, then cancel before CPU2 observes pending's removal.
      const bool queued = remote_probe.start(1) && remote_probe.is_active();
      remote_probe.cancel_sync();
      const bool retired = retire_stack_timer();
      pending.cancel_sync();
      cancel_ok = __atomic_load_n(&callback_returned, __ATOMIC_ACQUIRE) == 1 && queued && retired;
      __atomic_store_n(&cancel_returned, 1U, __ATOMIC_RELEASE);
      wait_for_phase(observer_returned, 1);
      bool reused = false;
      if (probe_rearmed) {
        wait_for_phase(probe_fired, 2);
        // A dispatched one-shot is inactive but still satisfies an earlier deadline.
        const auto early = remote_probe.reserve();
        const bool dispatched =
            !early && early.error() == ErrorCode::InvalidState && !remote_probe.is_active() && remote_probe.tighten(1);
        // CPU0 holds the callback until the cancel_sync() hook. cancel() alone must revoke the fired deadline.
        remote_probe.cancel();
        const bool blocked = !__atomic_load_n(&probe_cancelling, __ATOMIC_ACQUIRE) && reuse_blocked(remote_probe);
        remote_probe.cancel_sync();
        reused = dispatched && blocked && remote_probe.reserve() && !remote_probe.is_active();
        remote_probe.cancel_sync();
      }
      const bool owner_ok = probe_rearmed && cancel_stack_owner() && arm_exit_probe();
      if (restore_irqs) {
        arch::enable_interrupts();
      }
      return cancel_ok && reused && owner_ok;
    }
    // A periodic timer remains queued while its callback runs. Inactive thus
    // proves CPU1 has reached cancellation, not merely its pre-call barrier.
    while (pending.is_active()) {
      arch::cpu_yield();
    }
    const auto restarted = pending.start_relative(1000000000ULL);
    observer_ok = !restarted && restarted.error() == ErrorCode::InvalidState;
    // CPU1 has cancelled both due timers. Rearm its one-shot from CPU2 with
    // a strictly later heap key, so its dispatch fences the retired stack timer.
    probe_rearmed =
        __atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) == 1 && !remote_probe.is_active() && remote_probe.start(2);
    observer_ok = observer_ok && probe_rearmed && remote_probe.is_active();
    // Hold the callback across a bounded observation window. Cancellation may
    // not return during it; the host deadline still bounds every peer barrier.
    auto &clock = timer::TimerSubsystem::instance();
    const u64 until = clock.now_ns() + 2000000ULL;
    while (!__atomic_load_n(&cancel_returned, __ATOMIC_ACQUIRE) && clock.now_ns() < until) {
      arch::cpu_yield();
    }
    observer_ok = observer_ok && !__atomic_load_n(&cancel_returned, __ATOMIC_ACQUIRE);
    __atomic_store_n(&release, 1U, __ATOMIC_RELEASE);
    __atomic_store_n(&observer_returned, 1U, __ATOMIC_RELEASE);
    const bool peer_ok = probe_rearmed && cancel_stack_peer() && cancel_exit_probe();
    if (restore_irqs) {
      arch::enable_interrupts();
    }
    return observer_ok && peer_ok;
  }

  bool owner() {
    moss::test::validation::wait_for_phase(peers_ready, 6);
    auto &clock = timer::TimerSubsystem::instance();
    const bool restore_irqs = arch::interrupts_enabled();
    arch::disable_interrupts();
    // This is the subsystem's existing one-second quiet interval. Parking
    // CPU 0's compare beyond the 200 ms check makes a missing remote IPI
    // observable; the interval is test policy, not a measured latency bound.
    hal::timer::set_compare(hal::timer::read_counter() + clock.clocksource().ns_to_cycles(1000000000ULL));
    __atomic_store_n(&probe_go, 1U, __ATOMIC_RELEASE);
    moss::test::validation::wait_for_phase(probe_started, 1);
    if (restore_irqs) {
      arch::enable_interrupts();
    }
    // The loose 200 ms window is shorter than the parked one-second compare;
    // its QEMU scheduling margin has no recorded measurement basis.
    const u64 probe_end = clock.now_ns() + 200000000ULL;
    while (!__atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) && clock.now_ns() < probe_end) {
      arch::cpu_yield();
    }
    // CPU0 has returned from dispatch. Leave the fired one-shot intact for CPU1's restart.
    const bool probe_ok =
        probe_arm_ok && __atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) == 1 && !remote_probe.is_active();
    if (!probe_ok) {
      remote_probe.cancel_sync();
    }
    // Always restore CPU 0's timer after the observation, including failure.
    clock.reprogram_local();
    __atomic_store_n(&probe_done, 1U, __ATOMIC_RELEASE);
    moss::test::validation::wait_for_phase(peers_masked, 6);

    pending.init(timer::TimerMode::Periodic, callback, this);
    if (!pending.start_relative(1000000ULL)) {
      // Both peers have masked IRQs and need a terminal phase even on exhaustion.
      __atomic_store_n(&entered, arm_failed, __ATOMIC_RELEASE);
      return false;
    }
    moss::test::validation::wait_for_phase(cancel_returned, 1);
    moss::test::validation::wait_for_phase(observer_returned, 1);
    pending.cancel_sync();
    bool blocked = false;
    if (probe_rearmed) {
      // CPU0 can resume here only after the second callback and its IRQ have
      // returned. CPU1 is still inside cancel_sync(), outside the queue lock.
      wait_for_phase(probe_cancelling, 1);
      blocked = reuse_blocked(remote_probe);
      __atomic_store_n(&probe_checked, 1U, __ATOMIC_RELEASE);
    } else {
      remote_probe.cancel_sync();
    }
    const u32 cpu = __atomic_load_n(&callback_cpu, __ATOMIC_ACQUIRE);
    return probe_ok && cancel_ok && observer_ok && callback_returned == 1 && !pending.is_active() && cpu == 0 &&
           blocked && __atomic_load_n(&probe_fired, __ATOMIC_ACQUIRE) == 2 &&
           __atomic_load_n(&retired_fired, __ATOMIC_ACQUIRE) == 0;
  }
};
TimerCancellation *timer_cancellation = nullptr;
process::Thread *early_sleep_thread = nullptr;
u32 early_sleep_visits = 0;
bool early_sleep_woken = true;

} // namespace

extern "C" void moss_validation_timer_cancel_wait(const void *timer) noexcept {
  if (timer_cancellation && timer == &timer_cancellation->remote_probe) {
    __atomic_store_n(&timer_cancellation->probe_cancelling, 1U, __ATOMIC_RELEASE);
    wait_for_phase(timer_cancellation->probe_checked, 1);
  } else if (timer_cancellation && timer == &timer_cancellation->exit_probe && arch::get_current_cpu_id() == 2) {
    __atomic_add_fetch(&timer_cancellation->exit_cancelling, 1U, __ATOMIC_RELEASE);
  } else if (timer_cancellation && timer == __atomic_load_n(&timer_cancellation->stack_probe, __ATOMIC_ACQUIRE)) {
    const auto cpu = arch::get_current_cpu_id();
    __atomic_fetch_or(&timer_cancellation->stack_waiters, 1U << cpu, __ATOMIC_RELEASE);
    if (cpu == 2) {
      timer_cancellation->second_held = TimerCancellation::wait_bounded(timer_cancellation->stack_checked, 1);
    }
  }
}

void timer_capacity() {
  const auto before = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  {
    TimerCapacity fixture;
  }
  ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == before);

  timer::HrTimer idle;
  idle.init(timer::TimerMode::OneShot, [](void *) noexcept {});
  ut::expect(static_cast<bool>(idle.reserve()));
  ut::expect(!idle.tighten(0) && !idle.tighten(~u64{0}) && !idle.is_active());
  idle.cancel_sync();
  ut::expect(static_cast<bool>(idle.reserve())); // cancel_sync returned the unused slot.
  idle.cancel_sync();
  ut::expect(!idle.tighten(1)); // Cancellation revoked the reservation.

  auto &clock = timer::TimerSubsystem::instance();
  timer::HrTimer moved, current_root;
  TimerTightenObservation observed;
  observed.timer = &moved;
  moved.init(timer::TimerMode::OneShot, TimerTightenObservation::callback, &observed);
  current_root.init(timer::TimerMode::OneShot, [](void *) noexcept {});
  ut::expect(static_cast<bool>(moved.reserve()) && static_cast<bool>(current_root.reserve()));
  // The long deadlines keep both timers pending while their heap order is
  // changed. The shorter 5 ms expiry must then reprogram hardware ahead of
  // the old 5-second root. The 200 ms observation bound is intentionally
  // loose; its measurement basis is unknown, and it ends before the old root.
  const u64 now = clock.now_ns();
  ut::expect(static_cast<bool>(moved.tighten(now + 10000000000ULL)) &&
             static_cast<bool>(current_root.tighten(now + 5000000000ULL)));
  observed.deadline_ns = clock.now_ns() + 5000000ULL;
  ut::expect(static_cast<bool>(moved.tighten(observed.deadline_ns)));
  const u64 observation_end = clock.now_ns() + 200000000ULL;
  while (!observed.fired() && clock.now_ns() < observation_end) {
    arch::cpu_yield();
  }
  moved.cancel_sync();
  current_root.cancel_sync();
  ut::expect(observed.fired() && observed.in_flight_tighten_ok && observed.fired_ns >= observed.deadline_ns);
}

extern "C" void moss_validation_sleep_armed(void *pending) noexcept {
  auto *thread = process::CfsScheduler::get_current_task();
  if (!thread || thread != early_sleep_thread) {
    return;
  }
  ++early_sleep_visits;
  auto &armed = *static_cast<timer::HrTimer *>(pending);
  // Local IRQs are masked by the real sleep syscall. Another CPU must expire
  // its timer before this caller saves its context. The host bounds the wait.
  while (armed.is_active()) {
    arch::cpu_yield();
  }
  armed.cancel_sync();
  early_sleep_woken = early_sleep_woken && !arch::interrupts_enabled() &&
                      (thread->state == process::ProcessState::Ready || thread->sleep_handoff.load() == 2);
}

long timer_control(long op, long arg1, long arg2) {
  if (op == 56 && ut::same_id(selection, "users.timers") && arch::get_current_cpu_id() == 1) {
    long mode = -1;
    if (ut::same_id(active_case, "relative_interrupted")) {
      mode = 0;
    } else if (ut::same_id(active_case, "clock_relative_interrupted")) {
      mode = 1;
    } else if (ut::same_id(active_case, "clock_absolute_interrupted")) {
      mode = 2;
    }
    auto child = process::current_process();
    if (!child || mode != arg2 || arg1 != static_cast<long>(child->parent_pid())) {
      return -1;
    }
    auto parent = process::g_process_manager->find_process(child->parent_pid());
    auto *thread = parent ? parent->get_main_thread() : nullptr;
    if (!thread) {
      return -1;
    }
    containers::LockGuard<containers::IrqSpinLock> guard(thread->sleep_lock);
    auto *frame = thread->trap_frame;
    // Native syscall numbers 86/87 are nanosleep/clock_nanosleep. Inspect the
    // actual frame after its sleep handoff completes, not a guessed delay.
    return thread->state == process::ProcessState::Sleeping && thread->sleep_handoff.load() == 0 && frame &&
           frame->syscall_number() == (mode == 0 ? 86U : 87U) &&
           (mode == 0 || frame->argument(1) == static_cast<u64>(mode == 2));
  }
  if (ut::same_id(selection, "users.timers") && ut::same_id(active_case, "arm_failure_recovery") && affinity_valid()) {
    if (op == 28 && !sleep_capacity) {
      sleep_capacity_heap_before = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
      sleep_capacity = new TimerCapacity();
      return sleep_capacity && sleep_capacity->full;
    }
    if (op == 29 && sleep_capacity) {
      delete sleep_capacity;
      sleep_capacity = nullptr;
      return mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == sleep_capacity_heap_before;
    }
  }
  if (ut::same_id(selection, "users.timers") && ut::same_id(active_case, "early_wakeup")) {
    if (op == 24 && !early_sleep_thread && arch::get_current_cpu_id() == 1) {
      early_sleep_visits = 0;
      early_sleep_woken = true;
      early_sleep_thread = process::CfsScheduler::get_current_task();
      return g_num_cpus >= 2;
    }
    if (op == 25 && early_sleep_thread == process::CfsScheduler::get_current_task()) {
      early_sleep_thread = nullptr;
      return early_sleep_woken && early_sleep_visits == 2;
    }
  }
  if (ut::same_id(selection, "users.timers") && ut::same_id(active_case, "cancel_in_flight")) {
    if (op == 20 && !timer_cancellation && affinity_valid()) {
      timer_cancellation = new TimerCancellation();
      return timer_cancellation && g_num_cpus >= 3;
    }
    if (op == 21 && timer_cancellation) {
      arch::enable_interrupts();
      return timer_cancellation->peer(arg1);
    }
    if (op == 22 && timer_cancellation && affinity_valid()) {
      arch::enable_interrupts();
      return timer_cancellation->owner();
    }
    if (op == 23 && timer_cancellation && affinity_valid()) {
      const bool retired = timer_cancellation->check_owner_exit();
      delete timer_cancellation;
      timer_cancellation = nullptr;
      return retired;
    }
  }
  invalid_control();
}
} // namespace moss::test::validation
