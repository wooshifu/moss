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
#include "validation/benchmark.hpp"
#include "validation/core_cases.hpp"
#include "validation/memory_internal.hpp"

using namespace moss::kernel;
namespace ut = boost::ut;
namespace bench = moss::bench;

namespace moss::test::validation {
void empty_case() {}

void timer_contracts() {
  ut::expect(timer::Clocksource{}.deadline_counter(0) == 0);
  const auto &clock = timer::TimerSubsystem::instance().clocksource();
#if defined(MOSS_ARCH_X64)
  using hal::timer::pit_error_message;
  using hal::timer::pit_frequencies;
  using hal::timer::PitError;
  using hal::timer::TimerFrequencies;

  const auto rejected = [](const auto &sample, PitError expected) { return !sample && sample.error() == expected; };

  // Both ends of the PIT window, including a fractional Hz remainder on each counter.
  const auto short_sample = pit_frequencies(21'000, 1000, 40'000'000, 100'000);
  const auto long_sample = pit_frequencies(61'000, 1000, 120'000'001, 300'001);
  ut::expect(short_sample && short_sample->tsc_hz == 2'386'364'000 && short_sample->lapic_hz == 5'965'910);
  ut::expect(long_sample && long_sample->tsc_hz == 2'386'364'019 && long_sample->lapic_hz == 5'965'929);
  ut::expect(rejected(pit_frequencies(1000, 1000, 40'000'000, 100'000), PitError::InvalidInterval));
  ut::expect(rejected(pit_frequencies(1000, 21'000, 40'000'000, 100'000), PitError::CountIncreased));
  ut::expect(rejected(pit_frequencies(20'999, 1000, 40'000'000, 100'000), PitError::InvalidInterval));
  ut::expect(rejected(pit_frequencies(61'001, 1000, 40'000'000, 100'000), PitError::InvalidInterval));
  ut::expect(rejected(pit_frequencies(21'000, 1000, 0, 100'000), PitError::TscOutOfRange));
  ut::expect(rejected(pit_frequencies(21'000, 1000, 40'000'000, 0), PitError::LapicOutOfRange));
  // Without an overflow check the scaled TSC wraps back into the accepted range.
  const auto overflow = pit_frequencies(21'000, 1000, ~u64{0} / 1'193'182 + 40'000'000, 100'000);
  ut::expect(rejected(overflow, PitError::TscOverflow));

  // The PIT wraps below its initial count. Polling on to 45'000 would hide 65'536 elapsed ticks.
  constexpr u16 counts[] = {54'000, 64'000};
  unsigned reads = 0;
  const auto wrapped = hal::timer::poll_pit(65'000, [&] {
    const auto index = reads++;
    return index < 2 ? counts[index] : u16{45'000};
  });
  ut::expect(reads == 2);
  ut::expect(rejected(wrapped, PitError::CountIncreased));

  reads = 0;
  const auto stalled = hal::timer::poll_pit(65'000, [&] {
    ++reads;
    return u16{65'000};
  });
  ut::expect(reads == 1'000'000 && rejected(stalled, PitError::PollLimit));
  reads = 0;
  const auto completed = hal::timer::poll_pit(65'000, [&] { return ++reads == 1'000'000 ? u16{45'000} : u16{45'001}; });
  ut::expect(completed && *completed == 45'000 && reads == 1'000'000);

  ut::expect(ut::same_id(pit_error_message(PitError::CountIncreased), "PIT count increased (possible wrap)"));
  ut::expect(ut::same_id(pit_error_message(PitError::PollLimit), "PIT poll limit reached"));
  ut::expect(ut::same_id(pit_error_message(PitError::InvalidInterval), "PIT interval out of range"));
  ut::expect(ut::same_id(pit_error_message(PitError::TscOverflow), "TSC scaling overflow"));
  ut::expect(ut::same_id(pit_error_message(PitError::TscOutOfRange), "TSC frequency out of range"));
  ut::expect(ut::same_id(pit_error_message(PitError::LapicOutOfRange), "divided LAPIC frequency out of range"));

  // Exactly 5% spread is valid. One more TSC tick crosses the benchmark limit.
  bench::Clock samples{.calibration_ticks = {41'000'000, 40'000'000, 42'000'000},
                       .reference_ticks = {20'000, 20'000, 20'000}};
  ut::expect(calibrate_benchmark_pit(samples) == nullptr);
  ut::expect(samples.frequency == 2'446'023'100 && samples.uncertainty_ppm == 51'000);
  ++samples.calibration_ticks[2];
  ut::expect(ut::same_id(calibrate_benchmark_pit(samples), "pit_spread"));
  ut::expect(samples.frequency == 0 && samples.uncertainty_ppm == 0);
  ut::expect(samples.calibration_ticks[2] == 42'000'001 && samples.reference_ticks[2] == 20'000);

  // Unchecked scaling wraps to 2,446,023,052 Hz, within 5% of both other samples.
  samples.calibration_ticks[2] = ~u64{0} / 1'193'182 + 41'000'000;
  ut::expect(ut::same_id(calibrate_benchmark_pit(samples), "tsc_overflow"));

  samples = {.calibration_ticks = {32'768'000, 40'000'000, 120'000'000}, .reference_ticks = {16'384, 20'000, 60'000}};
  ut::expect(calibrate_benchmark_pit(samples) == nullptr && samples.frequency == 2'386'364'000);
  --samples.reference_ticks[0];
  ut::expect(ut::same_id(calibrate_benchmark_pit(samples), "pit_interval"));
  ++samples.reference_ticks[0];
  ++samples.reference_ticks[2];
  ut::expect(ut::same_id(calibrate_benchmark_pit(samples), "pit_interval"));

  // The scaled samples fit individually but the spread times one million does not.
  samples = {.calibration_ticks = {14'000'000'000'000, 14'000'000'000'000, 14'400'000'000'000},
             .reference_ticks = {16'384, 16'384, 16'384}};
  ut::expect(ut::same_id(calibrate_benchmark_pit(samples), "pit_ppm_overflow"));

  constexpr TimerFrequencies minimum{.tsc_hz = 1000, .lapic_hz = 1000};
  constexpr TimerFrequencies maximum{.tsc_hz = 100'000'000'000, .lapic_hz = 100'000'000};
  ut::expect(minimum.validate() && maximum.validate());
  ut::expect(rejected(TimerFrequencies{.tsc_hz = 999, .lapic_hz = 1000}.validate(), PitError::TscOutOfRange));
  ut::expect(rejected(TimerFrequencies{.tsc_hz = 1000, .lapic_hz = 999}.validate(), PitError::LapicOutOfRange));
  const TimerFrequencies fast_tsc{.tsc_hz = maximum.tsc_hz + 1, .lapic_hz = maximum.lapic_hz};
  const TimerFrequencies fast_lapic{.tsc_hz = maximum.tsc_hz, .lapic_hz = maximum.lapic_hz + 1};
  ut::expect(rejected(fast_tsc.validate(), PitError::TscOutOfRange));
  ut::expect(rejected(fast_lapic.validate(), PitError::LapicOutOfRange));

  // At these rates one LAPIC tick takes 1000 TSC cycles.
  constexpr u64 limit = 0xFFFFFFFFULL * 1000;
  ut::expect(maximum.lapic_ticks(1) == 1);
  ut::expect(maximum.lapic_ticks(limit - 1) == 0xFFFFFFFEU);
  ut::expect(maximum.lapic_ticks(limit + 1000) == 0xFFFFFFFFU);
  ut::expect(maximum.lapic_ticks(~u64{0}) == 0xFFFFFFFFU);

  const TimerFrequencies boot{.tsc_hz = hal::timer::frequency(), .lapic_hz = hal::timer::lapic_frequency};
  ut::expect(clock.frequency_hz() == boot.tsc_hz);
  if (ut::expect(boot.validate().has_value())) {
    // At 10 ms, 1 s and 1.5 s the direct product fits in u64 even at both frequency ceilings.
    const u64 intervals[] = {boot.tsc_hz / 100, boot.tsc_hz, boot.tsc_hz + boot.tsc_hz / 2};
    for (const u64 cycles : intervals) {
      ut::expect(boot.lapic_ticks(cycles) == cycles * boot.lapic_hz / boot.tsc_hz);
    }
  }
#endif
  for (unsigned i = 0; i < 16; ++i) {
    const auto before = bench::read_counter();
    const auto at_deadline = clock.deadline_counter(clock.now_ns());
    const auto after = bench::read_counter();
    ut::expect(at_deadline >= before && at_deadline <= after);
  }
  timer::HrTimer test;
  test.init(timer::TimerMode::OneShot, nullptr);
  auto result = test.start_relative(1);
  ut::expect(!result && result.error() == ErrorCode::InvalidParameter && !test.is_active());
  test.init(timer::TimerMode::OneShot, [](void *) noexcept {});
  result = test.start_relative(~u64{0});
  ut::expect(!result && result.error() == ErrorCode::InvalidParameter && !test.is_active());
  // One second in nanoseconds keeps these state/cancel checks armed in the
  // future; it is a fixture delay rather than a timer precision requirement.
  const auto expiry = timer::TimerSubsystem::instance().now_ns() + 1000000000ULL;
  ut::expect(static_cast<bool>(test.start(expiry)));
  result = test.start_relative(1);
  ut::expect(!result && result.error() == ErrorCode::InvalidState && test.is_active() && test.expires_ns() == expiry);
  test.cancel();
  test.cancel();
  ut::expect(!test.is_active());
  test.init(timer::TimerMode::Periodic, [](void *) noexcept {});
  result = test.start_relative(0);
  ut::expect(!result && result.error() == ErrorCode::InvalidParameter && !test.is_active());
  result = test.start(expiry);
  ut::expect(!result && result.error() == ErrorCode::InvalidParameter && !test.is_active());
  ut::expect(static_cast<bool>(test.start_relative(1000000000ULL)));
  test.cancel();
}

struct TimerObservation {
  unsigned count = 0;
  u64 first_ns = 0;
  static void fired(void *data) noexcept {
    auto *self = static_cast<TimerObservation *>(data);
    if (__atomic_load_n(&self->count, __ATOMIC_RELAXED) == 0) {
      self->first_ns = timer::TimerSubsystem::instance().now_ns();
    }
    __atomic_add_fetch(&self->count, 1U, __ATOMIC_RELEASE);
  }
  unsigned calls() const { return __atomic_load_n(&count, __ATOMIC_ACQUIRE); }
};

void timer_dispatch() {
  // Use 2 ms one-shot / 1 ms periodic delays and a 100 ms observation budget.
  // At least three callbacks distinguishes repetition from a one-shot; the
  // 5 ms post-cancel window spans multiple periods. These are test budgets,
  // not measured dispatch-latency guarantees.
  auto &subsystem = timer::TimerSubsystem::instance();
  for (unsigned phase = 0; phase != 2; ++phase) {
    TimerObservation once, periodic;
    timer::HrTimer one_shot, repeating;
    one_shot.init(timer::TimerMode::OneShot, TimerObservation::fired, &once);
    repeating.init(timer::TimerMode::Periodic, TimerObservation::fired, &periodic);
    const auto deadline = subsystem.now_ns() + 2000000ULL;
    ut::expect(static_cast<bool>(one_shot.start(deadline)));
    if (phase != 0) {
      // Model preemption between arming the two independent timers.
      while (subsystem.now_ns() < deadline + 100000000ULL) {
        arch::cpu_yield();
      }
    }
    const auto first_period = subsystem.now_ns() + 1000000ULL;
    ut::expect(static_cast<bool>(repeating.start_relative(1000000ULL)));
    // Each timer gets the same observation window, even after preemption
    // between registrations. Setup time is not periodic dispatch time.
    const auto observation_end = subsystem.now_ns() + 100000000ULL;
    while ((once.calls() == 0 || periodic.calls() < 3) && subsystem.now_ns() < observation_end) {
      arch::cpu_yield();
    }
    one_shot.cancel();
    repeating.cancel();
    ut::expect(ut::eq(once.calls(), 1U));
    ut::expect(ut::ge(once.first_ns, deadline));
    const auto stopped_count = periodic.calls();
    ut::expect(ut::ge(stopped_count, 3U));
    ut::expect(ut::ge(periodic.first_ns, first_period));
    const auto after_cancel = subsystem.now_ns() + 5000000ULL;
    while (subsystem.now_ns() < after_cancel) {
      arch::cpu_yield();
    }
    ut::expect(once.calls() == 1 && periodic.calls() == stopped_count);
  }
}

unsigned deferred_calls = 0;
void deferred_case() { ++deferred_calls; }
void accounting() {
  unsigned evaluations = 0;
  int before = ut::test_result::assertions_passed;
  if (!ut::expect(++evaluations == 1)) {
    return;
  }
  ut::expect(evaluations == 1 && ut::test_result::assertions_passed == before + 1);
  ut::Registry local;
  ut::expect(local.begin_suite("sample"));
  local.add_test("deferred", deferred_case);
  ut::expect(local.case_count == 1 && !local.error && deferred_calls == 0);
  local.cases[0].test_function();
  ut::expect(deferred_calls == 1);
  local.add_test("deferred", empty_case);
  ut::expect(ut::same_id(local.error, "duplicate_case"));
}
void registry_limits() {
  static ut::Registry local;
  static const ut::Registry empty; // Avoid reset temporaries on the 16 KiB kernel stack.
  static_assert(ut::Registry::suite_capacity <= ut::Registry::case_capacity);
  // One extra entry triggers overflow; each ID is 'c', three decimal digits,
  // and the zero-initialized terminator. Capacities here must stay below 1000.
  static char ids[ut::Registry::case_capacity + 1][5];
  for (unsigned i = 0; i <= ut::Registry::case_capacity; ++i) {
    ids[i][0] = 'c';
    ids[i][1] = static_cast<char>('0' + i / 100);
    ids[i][2] = static_cast<char>('0' + i / 10 % 10);
    ids[i][3] = static_cast<char>('0' + i % 10);
  }
  local.begin_suite("limit");
  for (unsigned i = 0; i <= ut::Registry::case_capacity; ++i) {
    local.add_test(ids[i], empty_case);
  }
  ut::expect(local.case_count == ut::Registry::case_capacity && ut::same_id(local.error, "case_capacity"));
  local = empty;
  for (unsigned i = 0; i <= ut::Registry::suite_capacity; ++i) {
    local.begin_suite(ids[i]);
    local.active_suite = nullptr;
  }
  ut::expect(local.suite_count == ut::Registry::suite_capacity && ut::same_id(local.error, "suite_capacity"));
  local = empty;
  local.begin_suite("duplicate");
  local.active_suite = nullptr;
  local.begin_suite("duplicate");
  ut::expect(ut::same_id(local.error, "duplicate_suite"));
  local = empty;
  local.begin_suite("invalid id");
  ut::expect(ut::same_id(local.error, "invalid_suite"));
  bench::Registry benchmarks;
  // The benchmark registry holds 16 entries; the seventeenth must report
  // exhaustion rather than silently dropping a registered workload.
  for (unsigned i = 0; i < 17; ++i) {
    benchmarks.add(ids[i], [](bench::Context &) {});
  }
  ut::expect(benchmarks.count == 16 && ut::same_id(benchmarks.error, "benchmark_capacity"));
}
void cleanup_guards() {
  // An arbitrary valid 1 MHz fixture clock: only cleanup/error accounting is
  // under test, so one iteration/sample and no warmup avoid unrelated work.
  bench::Clock clock{.frequency = 1000000};
  bench::Context context{.clock = clock, .iterations = 1, .capacity = 1, .warmup = 0, .samples = 1};
  unsigned cleaned = 0, called = 0;
  context.measure_batches([](usize) { return false; }, [&](usize) { ++called; },
                          [&](usize) {
                            ++cleaned;
                            return true;
                          });
  ut::expect(!context.valid && called == 0 && cleaned == 1);
  context.valid = true;
  context.measure_batches([](usize) { return true; }, [&](usize) { ++called; },
                          [&](usize) {
                            ++cleaned;
                            return false;
                          });
  ut::expect(!context.valid && called == 1 && cleaned == 2);

  // An uninstalled descriptor checks the snapshot filter, not MMU behavior.
  mm::PageTable table;
  auto &entry = table.entries[0];
  entry.set_page(page_size, mm::page_perms::USER_RW);
  const auto address = reinterpret_cast<PhysAddr>(&table);
  const auto original = entry.raw;
  const auto hash = page_table_hash(address);
  entry.raw ^= mm::page_attr::AF;
#if !defined(MOSS_ARCH_ARM64)
  entry.raw ^= mm::page_attr::DIRTY;
#endif
  ut::expect(page_table_hash(address) == hash);
  entry.raw = original ^ mm::page_attr::USER;
  ut::expect(page_table_hash(address) != hash);
  entry.raw = original ^ mm::page_attr::SW_COW;
  ut::expect(page_table_hash(address) != hash);
  entry.raw = original;
  entry.make_readonly();
  ut::expect(page_table_hash(address) != hash);
#if defined(MOSS_ARCH_RISCV64)
  entry.raw = original ^ mm::page_attr::EXECUTE;
#else
  entry.raw = original ^ mm::page_attr::XN;
#endif
  ut::expect(page_table_hash(address) != hash);
  entry.set_page(2 * page_size, mm::page_perms::USER_RW);
  ut::expect(page_table_hash(address) != hash);
}
void heap_bounds() {
  // One TiB is intentionally beyond the linker-reserved heap, testing rejection
  // without requiring allocation or iteration proportional to the request.
  auto before = mm::RuntimeHeapAllocator::get_heap_end();
  ut::expect(before <= moss::abi::linker::heap_end());
  ut::expect(!mm::RuntimeHeapAllocator::expand_heap(1ULL << 40));
  ut::expect(before == mm::RuntimeHeapAllocator::get_heap_end());
}
void register_self_cases() {
  ut::register_suite("self", [] {
    ut::register_test("accounting_registration", accounting);
    ut::register_test("registry_limits", registry_limits);
    ut::register_test("cleanup_guards", cleanup_guards);
    ut::register_test("heap_bounds", heap_bounds);
  });
}

} // namespace moss::test::validation
