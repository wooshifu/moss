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
#include "validation/memory_internal.hpp"
#include "validation/smp_cases.hpp"
#include "validation/smp_vfs_fixture.hpp"

using namespace moss::kernel;
namespace ut = boost::ut;
namespace bench = moss::bench;

namespace moss::test::validation {
long FileReferences::peer() {
  peer_cpu = arch::get_current_cpu_id();
  auto proc = process::current_process();
  native_table = proc ? static_cast<vfs::FdTable *>(proc->fd_table()) : nullptr;
  __atomic_store_n(&arrived, 1U, __ATOMIC_RELEASE);
  wait_for_phase(offset_phase, 1);
  shared_read_result = vfs::syscall::do_read(native_table, shared_read_fd, vfs::OutputBuffer::kernel(&shared_byte, 1));
  __atomic_store_n(&offset_phase, 2U, __ATOMIC_RELEASE);
  wait_for_phase(offset_phase, 3);
  auto output = vfs::OutputBuffer::user(reinterpret_cast<u64>(&shared_byte), 1, copy_after_reuse);
  shared_read_result = vfs::syscall::do_read(native_table, shared_read_fd, output);
  __atomic_store_n(&offset_phase, 6U, __ATOMIC_RELEASE);
  for (u32 cycle = 0; cycle < cycles; ++cycle) {
    const u32 start = 2 * cycle + 1;
    if (!wait_for_pressure(phase, start)) {
      return 0;
    }
    shared_open_result = vfs::syscall::do_open(&reader, "/fixture.bin", vfs::O_RDONLY | vfs::O_CLOEXEC, 0);
    auto *copy = writers[1].clone();
    __atomic_store_n(&arrived, start + 1, __ATOMIC_RELEASE);
    if (!wait_for_pressure(phase, start + 1)) {
      return 0;
    }
    copy->close_all();
    delete copy;
    __atomic_store_n(&arrived, start + 2, __ATOMIC_RELEASE);
  }
  for (u32 round = 1; round <= pipe_rounds; ++round) {
    if (!wait_for_pressure(pipe_round, round)) {
      return 0;
    }
    race_pipe(writers[1], round);
    __atomic_store_n(&peer_done, round, __ATOMIC_RELEASE);
  }
  wait_for_phase(phase, 2 * cycles + 1);
  writers[1].close_all();
  __atomic_store_n(&arrived, 2 * cycles + 2, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 2);
  peer_thread = process::CfsScheduler::get_current_task();
  __atomic_store_n(&arrived, 2 * cycles + 3, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 3);
  shared_read_result = vfs::syscall::do_read(&reader, shared_read_fd, vfs::OutputBuffer::kernel(&shared_byte, 1));
  __atomic_store_n(&arrived, 2 * cycles + 4, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 4);
  wait_for_phase(phase, 2 * cycles + 5);
  // Arbitrary one-byte payload, checked at the receiving endpoint; it is
  // independent of the negative -73 descriptor sentinel above.
  const u8 sent = 73;
  shared_write_result = vfs::syscall::do_write(&reader, shared_write_fd, vfs::InputBuffer::kernel(&sent, 1));
  __atomic_store_n(&arrived, 2 * cycles + 6, __ATOMIC_RELEASE);
  // Force the valid interleaving where this peer resumes only after the owner
  // advances past its intermediate release. The earlier milestone is not lost.
  wait_for_phase(phase, 2 * cycles + 7);
  wait_for_phase(phase, 2 * cycles + 6);
  shared_open_result = vfs::syscall::do_open(&reader, "/shared-open", vfs::O_WRONLY | vfs::O_TRUNC, 0);
  __atomic_store_n(&arrived, 2 * cycles + 8, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 8);
  wait_for_phase(phase, 2 * cycles + 9);
  shared_pipe_result = vfs::syscall::do_pipe(&reader, shared_pipe_fds);
  __atomic_store_n(&arrived, 2 * cycles + 11, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 11);
  wait_for_phase(phase, 2 * cycles + 12);
  shared_pipe_result = vfs::syscall::do_pipe(&reader, shared_pipe_fds);
  __atomic_store_n(&arrived, 2 * cycles + 14, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 14);
  shared_pipe_result = vfs::syscall::do_pipe(
      &reader, vfs::OutputBuffer::kernel(shared_pipe_fds, sizeof(shared_pipe_fds)), vfs::O_CLOEXEC | vfs::O_NONBLOCK);
  __atomic_store_n(&flagged_phase, 5U, __ATOMIC_RELEASE);
  __atomic_store_n(&arrived, 2 * cycles + 15, __ATOMIC_RELEASE);
  wait_for_phase(phase, 2 * cycles + 15);
  return 2; // Continue through the real userspace pipe syscall, not a mock.
}

bool FileReferences::dup_peer() {
  // Four variants share the same fixture: dup, dup2, F_DUPFD (0), and
  // F_DUPFD_CLOEXEC (1030), using the project's Linux fcntl ABI constants.
  // After the earlier 17 milestones, each variant reserves three more:
  // enter the syscall, coordinate its copy, then acknowledge completion.
  for (u32 kind = 0; kind < 4; ++kind) {
    const u32 start = 2 * cycles + 18 + 3 * kind;
    wait_for_phase(phase, start);
    if (kind == 0) {
      dup_result = vfs::syscall::do_dup(&reader, 0);
    } else if (kind == 1) {
      dup_result = vfs::syscall::do_dup2(&reader, 0, 2);
    } else {
      dup_result = vfs::syscall::do_fcntl(&reader, 0, kind == 2 ? 0 : 1030, 0);
    }
    __atomic_store_n(&arrived, start + 2, __ATOMIC_RELEASE);
    wait_for_phase(phase, start + 2);
  }
  return arch::get_current_cpu_id() == 1;
}

FileReferences *file_references = nullptr;

bool FileReferences::wait_for_pressure(const u32 &progress, u32 milestone) {
  const auto timeout = hal::timer::frequency(); // One second per acknowledgement.
  const auto start = hal::timer::read_counter();
  while (__atomic_load_n(&progress, __ATOMIC_ACQUIRE) < milestone) {
    if (hal::timer::read_counter() - start >= timeout) {
      logging::klog::error("File ownership stalled at milestone {}", milestone);
      return false;
    }
    arch::cpu_yield();
  }
  return true;
}

void FileReferences::race_pipe(Writer &writer, u32 round) {
  // Keep the last PipeState allocated and both FDs unpublished until the other syscall rolls back.
  auto held_copy = [](u64 destination, const void *source, usize count) noexcept -> usize {
    auto &fixture = *file_references;
    const auto current = __atomic_load_n(&fixture.pipe_round, __ATOMIC_ACQUIRE);
    if (!wait_for_pressure(fixture.pipe_failed, current)) {
      return count;
    }
    __builtin_memcpy(reinterpret_cast<void *>(destination), source, count);
    return 0;
  };
  writer.pipe_fds[0] = -37;
  writer.pipe_fds[1] = -73;
  auto output = vfs::OutputBuffer::user(reinterpret_cast<u64>(writer.pipe_fds), sizeof(writer.pipe_fds), held_copy);
  // A leaked writer must fail the EOF check without putting the owner to sleep.
  writer.pipe_result = vfs::syscall::do_pipe(&writer.table, output, vfs::O_NONBLOCK);
  if (writer.pipe_result == -static_cast<long>(vfs::VfsError::NoMemory)) {
    __atomic_store_n(&pipe_failed, round, __ATOMIC_RELEASE);
  }
}

usize FileReferences::copy_first(u64 destination, const void *source, usize count) noexcept {
  auto &fixture = *file_references;
  auto shared = fixture.native_table->acquire_file(fixture.shared_read_fd);
  // Two inherited descriptors, CPU0's read and this probe. Let CPU1 pin the
  // same File before ramfs commits CPU0's offset; do not wait for its read to finish.
  if (count != 2 || !shared || shared->ref_count.load() != 4) {
    return count;
  }
  __atomic_store_n(&fixture.offset_phase, 1U, __ATOMIC_RELEASE);
  while (shared->ref_count.load() != 5) {
    if (__atomic_load_n(&fixture.offset_phase, __ATOMIC_ACQUIRE) == 2) {
      return count;
    }
    arch::cpu_yield();
  }
  // A short copy advances the shared position by one, despite the two-byte request.
  __builtin_memcpy(reinterpret_cast<void *>(destination), source, 1);
  return count - 1;
}

usize FileReferences::copy_after_reuse(u64 destination, const void *source, usize count) noexcept {
  auto &fixture = *file_references;
  __atomic_store_n(&fixture.offset_phase, 4U, __ATOMIC_RELEASE);
  wait_for_phase(fixture.offset_phase, 5);
  __builtin_memcpy(reinterpret_cast<void *>(destination), source, count);
  return 0;
}

// The four dup variants use milestones 18 through 29 after the clone cycles.
static constexpr u32 console_write_phase = 2 * FileReferences::cycles + 30;
static constexpr u32 console_drain_phase = console_write_phase + 1;
static constexpr u32 native_copyout = console_drain_phase + 1;
static constexpr u32 native_published = native_copyout + 1;
static constexpr u32 native_returned = native_published + 1;

static usize copy_after_peer_blocks(void *context, void *target, u64 source, usize count) noexcept {
  const auto phase = *static_cast<const u32 *>(context);
  auto &fixture = *file_references;
  auto *peer = fixture.peer_thread;
  // CPU0 owns the console here. Wait for CPU1's saved continuation before releasing it.
  const auto timeout = hal::timer::frequency();
  const auto start = hal::timer::read_counter();
  __atomic_store_n(&fixture.phase, phase, __ATOMIC_RELEASE);
  for (;;) {
    {
      containers::LockGuard<containers::IrqSpinLock> guard(peer->sleep_lock);
      if (peer->state == process::ProcessState::Sleeping && peer->sleep_handoff.load() == 0 && peer->wake_cpu == 1) {
        break;
      }
    }
    const bool returned = __atomic_load_n(&fixture.arrived, __ATOMIC_ACQUIRE) >= phase;
    if (returned || hal::timer::read_counter() - start >= timeout) {
      logging::klog::error("CPU1 failed to block in console phase {}, returned early={}", phase, returned);
      return count;
    }
    arch::cpu_yield();
  }
  // The sleeping write or drain must keep its own File alive after losing the descriptor.
  FileReferences::require(ut::eq(fixture.reader.close_fd(fixture.shared_write_fd), 0L));
  FileReferences::require(!fixture.reader.get_file(fixture.shared_write_fd));
  FileReferences::require(ut::eq(vfs::file_pool_usage(), fixture.before_fork.files + 2U));
  __builtin_memcpy(target, reinterpret_cast<const void *>(source), count);
  return 0;
}

static void console_writer_handoff(u32 phase, long expected) {
  auto &fixture = *file_references;
  const long owner_fd = vfs::syscall::do_open(&fixture.reader, "/dev/console", vfs::O_WRONLY, 0);
  fixture.shared_write_fd = vfs::syscall::do_open(&fixture.reader, "/dev/console", vfs::O_WRONLY, 0);
  FileReferences::require(owner_fd >= 0 && fixture.shared_write_fd >= 0 && owner_fd != fixture.shared_write_fd);
  auto input = vfs::InputBuffer::user(reinterpret_cast<u64>("\n"), 1, &phase, copy_after_peer_blocks);
  FileReferences::require(ut::eq(vfs::syscall::do_write(&fixture.reader, owner_fd, input), 1L));
  const auto timeout = hal::timer::frequency();
  const auto start = hal::timer::read_counter();
  while (__atomic_load_n(&fixture.arrived, __ATOMIC_ACQUIRE) < phase) {
    if (hal::timer::read_counter() - start >= timeout) {
      logging::klog::error("CPU1 stalled in console phase {} after CPU0 released the console", phase);
      FileReferences::require(false);
    }
    arch::cpu_yield();
  }
  FileReferences::require(ut::eq(fixture.shared_write_result, expected));
  FileReferences::require(ut::eq(fixture.reader.close_fd(owner_fd), 0L));
  FileReferences::require(vfs::pool_usage() == fixture.before_fork);
}

static void native_flagged_pipe() {
  auto &fixture = *file_references;
  __atomic_store_n(&fixture.phase, native_copyout, __ATOMIC_RELEASE);
  wait_for_phase(fixture.arrived, native_copyout);
  FileReferences::require(__atomic_load_n(&fixture.arrived, __ATOMIC_ACQUIRE) == native_copyout);
  FileReferences::require(fixture.native_fds[0] == 3 && fixture.native_fds[1] == 4);
  auto &table = *fixture.native_table;
  auto *before = table.clone();
  FileReferences::require(before != nullptr);
  for (const long fd : fixture.native_fds) {
    FileReferences::require(!table.get_file(fd) && !before->get_file(fd));
  }
  __atomic_store_n(&fixture.phase, native_published, __ATOMIC_RELEASE);

  wait_for_phase(fixture.arrived, native_published);
  FileReferences::require(__atomic_load_n(&fixture.arrived, __ATOMIC_ACQUIRE) == native_published);
  auto *after = table.clone();
  FileReferences::require(after != nullptr);
  for (const long fd : fixture.native_fds) {
    FileReferences::require(!before->get_file(fd));
    FileReferences::require(table.get_file(fd) && after->get_file(fd) == table.get_file(fd));
    FileReferences::require(table.descriptor_flags(fd) == 1 && after->descriptor_flags(fd) == 1);
    const long status = (fd == fixture.native_fds[0] ? vfs::O_RDONLY : vfs::O_WRONLY) | vfs::O_NONBLOCK;
    FileReferences::require(vfs::syscall::do_fcntl(&table, fd, 3) == status);
    FileReferences::require(vfs::syscall::do_fcntl(after, fd, 3) == status);
  }
  after->close_on_exec();
  for (const long fd : fixture.native_fds) {
    FileReferences::require(!after->get_file(fd) && table.descriptor_flags(fd) == 1);
  }
  before->close_all();
  delete before;
  after->close_all();
  delete after;
  __atomic_store_n(&fixture.phase, native_returned, __ATOMIC_RELEASE);
}

static void empty_case() {}

void register_vfs_smp_cases() {
  ut::register_suite("vfs.smp", [] { ut::register_test("shared_references", empty_case); });
}

long start_vfs_smp_suite() {
  const char *selection = selected_suite();
  if (ut::same_id(selection, "vfs.smp")) {
    start_case("shared_references");
    FileReferences::require(g_num_cpus >= 2);
    file_references = new FileReferences();
    auto proc = process::current_process();
    FileReferences::require(proc && proc->fd_table());
    file_references->before_fork = vfs::pool_usage();
    file_references->shared_read_fd = vfs::syscall::do_open(proc->fd_table(), "/fixture.bin", vfs::O_RDONLY, 0);
    FileReferences::require(file_references->shared_read_fd >= 0);
    return 3; // Reuse the existing CPU0/CPU1 fork, control and reap protocol.
  }
  return 0;
}

long vfs_smp_control(long op, long arg1, long arg2) {
  const char *selection = selected_suite();
  const char *active_case = running_case();
  if (ut::same_id(selection, "vfs.smp") && active_case && file_references) {
    if (op == 7 && arg1 == 0) {
      arch::enable_interrupts();
      return file_references->peer();
    }
    if (op == 7 && arg1 == 1) {
      file_references->native_result = arg2;
      __atomic_store_n(&file_references->arrived, 2 * FileReferences::cycles + 17, __ATOMIC_RELEASE);
      arch::enable_interrupts();
      wait_for_phase(file_references->phase, 2 * FileReferences::cycles + 17);
      const bool dup_ok = file_references->dup_peer();
      auto &fixture = *file_references;
      wait_for_phase(fixture.phase, console_write_phase);
      fixture.shared_write_result =
          vfs::syscall::do_write(&fixture.reader, fixture.shared_write_fd, vfs::InputBuffer::kernel("\n", 1));
      __atomic_store_n(&fixture.arrived, console_write_phase, __ATOMIC_RELEASE);
      wait_for_phase(fixture.phase, console_drain_phase);
      fixture.shared_write_result = vfs::syscall::do_ioctl(&fixture.reader, fixture.shared_write_fd,
                                                           moss::abi::TerminalIoctl::MOSS_IOCTL_DRAIN_OUTPUT, 0);
      __atomic_store_n(&fixture.arrived, console_drain_phase, __ATOMIC_RELEASE);
      wait_for_phase(fixture.phase, native_copyout);
      return dup_ok && arch::get_current_cpu_id() == 1;
    }
    if (op == 7 && arg1 == 2) {
      // A syscall that skips either hook must wake CPU0 and fail its exact phase check.
      __atomic_store_n(&file_references->arrived, native_returned, __ATOMIC_RELEASE);
      return arg2 == 0 && arch::get_current_cpu_id() == 1;
    }
    if (op == 8) {
      FileReferences::require(arg1 && affinity_valid());
      arch::enable_interrupts();
      file_references->owner();
      console_writer_handoff(console_write_phase, 1L);
      console_writer_handoff(console_drain_phase, 0L);
      native_flagged_pipe();
      return 0;
    }
    if (op == 9) {
      ut::expect(arg1 && affinity_valid());
      ut::expect(vfs::pool_usage() == file_references->before_fork);
      delete file_references;
      file_references = nullptr;
      end_case();
      finish();
    }
  }
  invalid_control();
}

extern "C" void moss_validation_pipe_published(void *table) noexcept {
  if (file_references && table == file_references->native_table &&
      __atomic_load_n(&file_references->phase, __ATOMIC_ACQUIRE) == native_published) {
    __atomic_store_n(&file_references->arrived, native_published, __ATOMIC_RELEASE);
    wait_for_phase(file_references->phase, native_returned);
    return;
  }
  if (!file_references || table != &file_references->reader) {
    return;
  }
  const u32 phase = __atomic_load_n(&file_references->phase, __ATOMIC_ACQUIRE);
  if (phase == 2 * FileReferences::cycles + 14) {
    __atomic_store_n(&file_references->flagged_phase, 3U, __ATOMIC_RELEASE);
    wait_for_phase(file_references->flagged_phase, 4);
    return;
  }
  if (phase != 2 * FileReferences::cycles + 9 && phase != 2 * FileReferences::cycles + 12) {
    return;
  }
  __atomic_store_n(&file_references->pipe_published, 1U, __ATOMIC_RELEASE);
  wait_for_phase(file_references->phase, phase + 1);
}

extern "C" void moss_validation_pipe_copyout(void *table, long first, long second) noexcept {
  if (file_references && table == &file_references->reader &&
      __atomic_load_n(&file_references->phase, __ATOMIC_ACQUIRE) == 2 * FileReferences::cycles + 14) {
    __atomic_store_n(&file_references->flagged_phase, 1U, __ATOMIC_RELEASE);
    wait_for_phase(file_references->flagged_phase, 2);
    return;
  }
  if (!file_references || table != file_references->native_table) {
    return;
  }
  const u32 phase = __atomic_load_n(&file_references->phase, __ATOMIC_ACQUIRE);
  if (phase != 2 * FileReferences::cycles + 15 && phase != native_copyout) {
    return;
  }
  file_references->native_fds[0] = first;
  file_references->native_fds[1] = second;
  if (phase == native_copyout) {
    __atomic_store_n(&file_references->arrived, native_copyout, __ATOMIC_RELEASE);
  } else {
    __atomic_store_n(&file_references->copyout_ready, 1U, __ATOMIC_RELEASE);
  }
  wait_for_phase(file_references->phase, phase + 1);
}

extern "C" void moss_validation_dup_selected(void *table) noexcept {
  if (!file_references || table != &file_references->reader || arch::get_current_cpu_id() != 1) {
    return;
  }
  const u32 phase = __atomic_load_n(&file_references->phase, __ATOMIC_ACQUIRE);
  const u32 offset = phase - (2 * FileReferences::cycles + 18);
  if (offset >= 12 || offset % 3 != 0) {
    return;
  }
  __atomic_store_n(&file_references->dup_ready, 1U, __ATOMIC_RELEASE);
  wait_for_phase(file_references->phase, phase + 1);
}

} // namespace moss::test::validation
