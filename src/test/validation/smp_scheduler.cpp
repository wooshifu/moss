import moss.std;
import moss.types;
import moss.arch;
import moss.mm;
import moss.process;
import moss.containers;
import moss.hal.uart;

#include "validation/smp_cases.hpp"

namespace moss::test::validation {
namespace {
struct RunqueueRace {
  struct Attempt {
    u32 cpu;
    process::Thread *seen;
    process::Thread *taken;
  };

  process::Thread task{0, 0};
  process::CfsScheduler scheduler;
  u32 observed = 0;
  Attempt peer{};
  process::Thread *peer_worker = nullptr;

  Attempt compete() {
    // Both CPUs must see the same candidate before either can consume queue 0.
    auto *seen = scheduler.pick_next_task(0);
    __atomic_fetch_add(&observed, 1U, __ATOMIC_RELEASE);
    wait_for_phase(observed, 2);
    return {.cpu = arch::get_current_cpu_id(), .seen = seen, .taken = scheduler.take_next_task(0)};
  }

  void verify(Attempt owner) {
    ut::expect(owner.cpu == 0 && peer.cpu == 1);
    ut::expect(owner.seen == &task && peer.seen == &task);
    ut::expect((owner.taken == &task && !peer.taken) || (!owner.taken && peer.taken == &task));
    // Taking removes the node. Only a real context switch would install a running owner.
    ut::expect(task.cpu == 0 && task.state == process::ProcessState::Ready && task.cpu_affinity_mask.low_word() == 3);
    ut::expect(!task.se.rb_on_rq && !task.rt_on_rq && !task.budget_parked);
    if (ut::expect(!task.se.rb_parent && !task.se.rb_left && !task.se.rb_right)) {
      for (u32 cpu = 0; cpu < g_num_cpus; ++cpu) {
        ut::expect(process::CfsScheduler::get_current_task_on_cpu(cpu) != &task);
        ut::expect(scheduler.get_cpu_nr_running(cpu) == 0 && !scheduler.pick_next_task(cpu) &&
                   !scheduler.pick_last_task(cpu) && !scheduler.take_next_task(cpu));
      }
    }
  }
};

RunqueueRace *race = nullptr;
u32 phase = 0;

void pin_worker(process::Thread *worker, u32 mask) {
  containers::LockGuard<containers::IrqSpinLock> guard(worker->sleep_lock);
  process::g_scheduler->set_task_affinity_mask(worker, mask);
}

bool peer_take() {
  auto *worker = process::CfsScheduler::get_current_task();
  const bool pinned = worker && worker->cpu_affinity_mask.low_word() == 2 && arch::get_current_cpu_id() == 1;
  __atomic_store_n(&phase, 1U, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2);
  if (!race) {
    return false; // A malformed initial queue goes directly to cleanup.
  }
  race->peer = race->compete();
  containers::TicketSpinLock outer;
  outer.lock();
  race->peer_worker = worker;
  __atomic_store_n(&phase, 3U, __ATOMIC_RELEASE);
  wait_for_phase(phase, 4); // Keep exit and reap outside the heap check.

  // CPU0 has excluded this running lock owner from CPU1. Only the unlocked checkpoint may move it.
  arch::disable_interrupts();
  const auto running_on = [&](u32 cpu) {
    return worker && !arch::interrupts_enabled() && arch::get_current_cpu_id() == cpu &&
           process::CfsScheduler::get_current_task() == worker &&
           process::CfsScheduler::get_current_task_on_cpu(1U - cpu) != worker && worker->cpu == cpu &&
           worker->state == process::ProcessState::Running && !worker->se.rb_on_rq && !worker->rt_on_rq;
  };
  process::g_scheduler->check_need_resched();
  const bool deferred =
      running_on(1) && worker->preempt_count == 1 && worker->need_resched && worker->cpu_affinity_mask.low_word() == 1;
  outer.unlock();
  const bool released = running_on(1) && worker->is_preemptible() && worker->need_resched;
  process::g_scheduler->check_need_resched();
  const bool moved = running_on(0) && worker->cpu_affinity_mask.low_word() == 1 && !worker->need_resched;
  if (worker) {
    pin_worker(worker, 2);
    process::g_scheduler->check_need_resched();
  }
  const bool restored =
      running_on(1) && worker->cpu_affinity_mask.low_word() == 2 && !worker->need_resched && worker->is_preemptible();
  arch::enable_interrupts();
  return pinned && deferred && released && moved && restored;
}

void owner_take() {
  wait_for_phase(phase, 1);
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  auto *live = process::g_scheduler;
  auto *worker = process::CfsScheduler::get_current_task();
  race = new RunqueueRace();
  auto &task = race->task;
  auto &scheduler = race->scheduler;
  task.cpu_affinity_mask.set_from_u32(1);
  task.se.vruntime = 1ULL << 60; // Keep the private task behind both live workers.
  // Queue 1 must redirect its only candidate to queue 0 before the workers compete.
  scheduler.enqueue_task(&task, 1);
  const bool misplaced = ut::expect(task.cpu == 1 && task.cpu_affinity_mask.low_word() == 1 && task.se.rb_on_rq &&
                                    scheduler.get_cpu_nr_running(0) == 0 && scheduler.get_cpu_nr_running(1) == 1 &&
                                    scheduler.pick_next_task(1) == &task);
  const bool rejected = misplaced && ut::expect(scheduler.take_next_task(1) == nullptr);
  const bool queued = ut::expect(task.cpu == 0 && task.state == process::ProcessState::Ready && task.se.rb_on_rq &&
                                 !task.rt_on_rq && !task.budget_parked && task.se.rb_data == &task && !task.se.rb_red &&
                                 !task.se.rb_parent && !task.se.rb_left && !task.se.rb_right);
  if (rejected && queued && ut::expect(scheduler.get_cpu_nr_running(0) == 1 && scheduler.get_cpu_nr_running(1) == 0) &&
      ut::expect(task.cpu_affinity_mask.low_word() == 1 && scheduler.pick_next_task(0) == &task &&
                 !scheduler.pick_next_task(1))) {
    {
      containers::LockGuard<containers::IrqSpinLock> guard(task.sleep_lock);
      scheduler.set_task_affinity_mask(&task, 3);
    }
    __atomic_store_n(&phase, 2U, __ATOMIC_RELEASE);
    const auto owner = race->compete();
    wait_for_phase(phase, 3);
    race->verify(owner);
    auto *peer = race->peer_worker;
    if (ut::expect(peer && process::CfsScheduler::get_current_task_on_cpu(1) == peer && !peer->need_resched)) {
      pin_worker(peer, 1);
      ut::expect(peer->need_resched && process::CfsScheduler::get_current_task_on_cpu(1) == peer &&
                 process::CfsScheduler::get_current_task() == worker);
    }
  }
  delete race;
  race = nullptr;
  ut::expect(process::g_scheduler == live && process::CfsScheduler::get_current_task() == worker && affinity_valid());
  ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 4U, __ATOMIC_RELEASE);
}
} // namespace

void register_scheduler_smp() {
  ut::register_suite("scheduler.smp", [] { ut::register_test("competing_take", invalid_control); });
}

long start_scheduler_smp() {
  if (!ut::same_id(selected_suite(), "scheduler.smp")) {
    return 0;
  }
  start_case("competing_take");
  if (!ut::expect(g_num_cpus >= 2)) {
    end_case();
    finish("requires_smp");
  }
  return 3;
}

long control_scheduler_smp(long op, long arg1, [[maybe_unused]] long arg2) {
  if (!ut::same_id(running_case(), "competing_take")) {
    invalid_control();
  }
  if (op == 7 && arg1 == 0) {
    arch::enable_interrupts();
    return peer_take() ? 1 : 0;
  }
  if (op == 8) {
    if (!ut::expect(arg1 && affinity_valid())) {
      end_case();
      finish("worker_setup");
    }
    arch::enable_interrupts();
    owner_take();
    return 0;
  }
  if (op == 9) {
    ut::expect(arg1 && affinity_valid() && __atomic_load_n(&phase, __ATOMIC_ACQUIRE) == 4 && !race);
    end_case();
    finish();
  }
  invalid_control();
}
} // namespace moss::test::validation
