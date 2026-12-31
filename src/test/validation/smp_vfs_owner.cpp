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
void FileReferences::shared_reads() {
  auto proc = process::current_process();
  require(native_table && proc && proc->fd_table() && proc->fd_table() != native_table);
  u8 first[] = {0xff, 0xff};
  auto output = vfs::OutputBuffer::user(reinterpret_cast<u64>(first), sizeof(first), copy_first);
  require(ut::eq(vfs::syscall::do_read(proc->fd_table(), shared_read_fd, output), 1L));
  require(ut::eq(first[0], u8{0}));
  require(ut::eq(first[1], u8{0xff}));
  wait_for_phase(offset_phase, 2);
  require(ut::eq(shared_read_result, 1L));
  require(ut::eq(shared_byte, u8{1}));
  require(ut::eq(vfs::syscall::do_lseek(proc->fd_table(), shared_read_fd, 0, 1), 2L));
  require(ut::eq(vfs::syscall::do_lseek(native_table, shared_read_fd, 0, 1), 2L));
  require(ut::eq(vfs::syscall::do_close(proc->fd_table(), shared_read_fd), 0L));

  // ramfs holds namespace_lock during copyout. Open the independent description
  // first so CPU0 can reuse the last descriptor with dup while CPU1 is paused.
  const long replacement = vfs::syscall::do_open(native_table, "/fixture.bin", vfs::O_RDONLY, 0);
  require(replacement >= 0 && replacement != shared_read_fd);
  __atomic_store_n(&offset_phase, 3U, __ATOMIC_RELEASE);
  wait_for_phase(offset_phase, 4);
  require(__atomic_load_n(&offset_phase, __ATOMIC_ACQUIRE) == 4);
  auto *original = native_table->get_file(shared_read_fd);
  require(original && original->ref_count.load() == 2); // Only the descriptor and CPU1's read.
  require(ut::eq(vfs::syscall::do_close(native_table, shared_read_fd), 0L));
  u8 byte = 0xff;
  auto buffer = vfs::OutputBuffer::kernel(&byte, 1);
  const long bad_fd = -static_cast<long>(vfs::VfsError::BadFd);
  require(ut::eq(vfs::syscall::do_read(native_table, shared_read_fd, buffer), bad_fd));
  require(ut::eq(vfs::syscall::do_dup(native_table, replacement), shared_read_fd));
  require(ut::eq(vfs::file_pool_usage(), before_fork.files + 2U));
  __atomic_store_n(&offset_phase, 5U, __ATOMIC_RELEASE);
  wait_for_phase(offset_phase, 6);
  require(ut::eq(shared_read_result, 1L));
  require(ut::eq(shared_byte, u8{2}));
  require(ut::eq(vfs::file_pool_usage(), before_fork.files + 1U));
  require(ut::eq(vfs::syscall::do_lseek(native_table, shared_read_fd, 0, 1), 0L));
  require(ut::eq(vfs::syscall::do_read(native_table, shared_read_fd, buffer), 1L));
  require(ut::eq(byte, u8{0}));
  require(ut::eq(vfs::syscall::do_lseek(native_table, replacement, 0, 1), 1L));
  require(ut::eq(vfs::syscall::do_close(native_table, shared_read_fd), 0L));
  require(ut::eq(vfs::syscall::do_close(native_table, replacement), 0L));
}

void FileReferences::flagged_pipe() {
  wait_for_phase(flagged_phase, 1);
  require(__atomic_load_n(&flagged_phase, __ATOMIC_ACQUIRE) == 1);
  require(!reader.get_file(0) && !reader.get_file(1));
  auto *copy = reader.clone();
  require(copy && !copy->get_file(0) && !copy->get_file(1));
  __atomic_store_n(&flagged_phase, 2U, __ATOMIC_RELEASE);

  wait_for_phase(flagged_phase, 3);
  require(__atomic_load_n(&flagged_phase, __ATOMIC_ACQUIRE) == 3);
  require(shared_pipe_fds[0] == 0 && shared_pipe_fds[1] == 1);
  require(!copy->get_file(0) && !copy->get_file(1));
  delete copy;

  copy = reader.clone();
  require(copy != nullptr);
  for (const long fd : shared_pipe_fds) {
    require(reader.get_file(fd) && copy->get_file(fd) == reader.get_file(fd));
    require(reader.descriptor_flags(fd) == 1 && copy->descriptor_flags(fd) == 1);
    const long status = (fd == 0 ? vfs::O_RDONLY : vfs::O_WRONLY) | vfs::O_NONBLOCK;
    require(vfs::syscall::do_fcntl(&reader, fd, 3, 0) == status);
    require(vfs::syscall::do_fcntl(copy, fd, 3, 0) == status);
  }
  copy->close_on_exec();
  require(!copy->get_file(0) && !copy->get_file(1));
  require(reader.descriptor_flags(0) == 1 && reader.descriptor_flags(1) == 1);
  delete copy;
  __atomic_store_n(&flagged_phase, 4U, __ATOMIC_RELEASE);
  wait_for_phase(flagged_phase, 5);
  require(shared_pipe_result == 0);
  reader.close_all();
}

vfs::FdTable *FileReferences::Writer::clone() {
  auto *copy = table.clone();
  const bool installed = copy && vfs::syscall::do_open(copy, "/fixture.bin", vfs::O_RDONLY, 0) == copies;
  opened = installed ? copy->get_file(copies) : nullptr;
  return copy;
}

void FileReferences::last_pipe_state(vfs::File *file) {
  constexpr long first = vfs::MAX_FDS - 2;
  for (auto &writer : writers) {
    for (long fd = copies; fd < first; ++fd) {
      require(writer.table.alloc_fd(file) == fd);
    }
  }
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  const auto baseline = vfs::pool_usage();
  require(baseline.files == vfs::MAX_FILES - 4);
  auto occupied = baseline;
  occupied.files += 2;
  ++occupied.inodes;
  const auto check_and_close = [&](Writer &writer, u8 sent) {
    require(writer.pipe_fds[0] == first && writer.pipe_fds[1] == first + 1);
    require(vfs::pool_usage() == occupied);
    auto &table = writer.table;
    require(vfs::syscall::do_write(&table, first + 1, vfs::InputBuffer::kernel(&sent, 1)) == 1);
    require(table.close_fd(first + 1) == 0);
    u8 received = 0;
    auto output = vfs::OutputBuffer::kernel(&received, 1);
    require(vfs::syscall::do_read(&table, first, output) == 1 && received == sent);
    require(vfs::syscall::do_read(&table, first, output) == 0);
    require(table.close_fd(first) == 0);
    require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  };
  for (u32 round = 1; round <= pipe_rounds; ++round) {
    __atomic_store_n(&pipe_round, round, __ATOMIC_RELEASE);
    race_pipe(writers[0], round);
    require(wait_for_pressure(peer_done, round));
    const bool owner_won = writers[0].pipe_result == 0;
    auto &winner = writers[owner_won ? 0 : 1];
    auto &loser = writers[owner_won ? 1 : 0];
    require(winner.pipe_result == 0 && loser.pipe_result == -static_cast<long>(vfs::VfsError::NoMemory));
    require(loser.pipe_fds[0] == -37 && loser.pipe_fds[1] == -73);
    require(!loser.table.get_file(first) && !loser.table.get_file(first + 1));
    check_and_close(winner, static_cast<u8>(round));
    auto retry = vfs::OutputBuffer::kernel(loser.pipe_fds, sizeof(loser.pipe_fds));
    require(vfs::syscall::do_pipe(&loser.table, retry, vfs::O_NONBLOCK) == 0);
    check_and_close(loser, static_cast<u8>(~round));
  }
}

void FileReferences::pool_pressure() {
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  long ends[2] = {-1, -1};
  require(vfs::syscall::do_pipe(&reader, ends) == 0 && ends[0] == 0 && ends[1] == 1);
  auto *file = reader.get_file(ends[1]);
  require(file != nullptr);
  for (auto &writer : writers) {
    for (u32 fd = 0; fd < copies; ++fd) {
      require(writer.table.alloc_fd(file) == static_cast<long>(fd));
    }
  }
  require(reader.close_fd(ends[1]) == 0);

  // PoolUsage omits PipeState. Leave just one of the 64 states for rollback and retry.
  constexpr long pipe_capacity = 64;
  long next = 1;
  for (long i = 1; i < pipe_capacity - 1; ++i) {
    long pair[2] = {-1, -1};
    require(vfs::syscall::do_pipe(&reader, pair) == 0 && pair[0] == next && pair[1] == next + 1);
    next += 2;
  }
  constexpr long last = vfs::MAX_FDS - 1;
  for (; next < last; ++next) {
    require(vfs::syscall::do_open(&reader, "/fixture.bin", vfs::O_RDONLY, 0) == next);
  }
  // Leave one File for the last shared descriptor and one for each clone's private open.
  const long first = static_cast<long>(vfs::MAX_FILES) - vfs::file_pool_usage() - 3;
  require(first > 0 && first + 1 < vfs::MAX_FDS);
  for (long fd = 0; fd < first; ++fd) {
    require(vfs::syscall::do_open(&pressure, "/fixture.bin", vfs::O_RDONLY, 0) == fd);
  }
  auto *anchor = pressure.get_file(0);
  require(anchor && anchor->inode && anchor->dentry);
  const auto inode_refs = anchor->inode->ref_count, dentry_refs = anchor->dentry->ref_count;
  const auto populated = vfs::pool_usage();
  require(populated.files == vfs::MAX_FILES - 3);
  auto recovered = populated;
  recovered.files += 2;
  ++recovered.inodes;
  for (u32 cycle = 0; cycle < cycles; ++cycle) {
    const u32 start = 2 * cycle + 1;
    __atomic_store_n(&phase, start, __ATOMIC_RELEASE);
    const long owner_fd = vfs::syscall::do_open(&reader, "/fixture.bin", vfs::O_RDONLY, 0);
    auto *copy = writers[0].clone();
    require(wait_for_pressure(arrived, start + 1));
    constexpr long full = -static_cast<long>(vfs::VfsError::TooManyFiles);
    require((owner_fd == last && shared_open_result == full) || (owner_fd == full && shared_open_result == last));
    // Only CPU1 requests close-on-exec, so the installed descriptor must identify the winner.
    require(reader.descriptor_flags(last) == (shared_open_result == last ? 1 : 0));
    auto *winner = reader.get_file(last);
    require(winner && winner->inode == anchor->inode && winner->dentry == anchor->dentry);
    require_refs(winner, 1, cycle);
    shared_open_result = -1;
    // Two original tables plus two clones each hold 'copies' writer refs;
    // after both clones close, only the two original tables remain.
    require_refs(file, 4 * copies, cycle);
    require(copy && writers[0].opened != writers[1].opened);
    for (auto &writer : writers) {
      require(writer.opened != winner);
      require(writer.opened && writer.opened->inode == anchor->inode && writer.opened->dentry == anchor->dentry);
      require_refs(writer.opened, 1, cycle);
      writer.opened = nullptr;
    }
    long pair[2] = {-37, -73};
    const auto check_rollback = [&](u32 opens) {
      auto expected = populated;
      expected.files += opens;
      require(anchor->inode->ref_count == inode_refs + opens && anchor->dentry->ref_count == dentry_refs + opens);
      require(vfs::pool_usage() == expected);
      require(vfs::syscall::do_pipe(&pressure, pair) == -static_cast<long>(vfs::VfsError::NoMemory));
      require(pair[0] == -37 && pair[1] == -73 && vfs::pool_usage() == expected);
      require(!pressure.get_file(first) && !pressure.get_file(first + 1));
      // get_file() cannot see an unpublished reservation.
      vfs::FdTable::Reservation read_slot(pressure), write_slot(pressure);
      require(read_slot.fd() == first && write_slot.fd() == first + 1);
    };
    check_rollback(3); // No File for the read end.
    require(reader.close_fd(last) == 0 && !reader.get_file(last));
    check_rollback(2); // Only the read end fits.
    __atomic_store_n(&phase, start + 1, __ATOMIC_RELEASE);
    copy->close_all();
    delete copy;
    require(wait_for_pressure(arrived, start + 2));
    require_refs(file, 2 * copies, cycle);
    require(anchor->inode->ref_count == inode_refs && anchor->dentry->ref_count == dentry_refs);
    require(vfs::pool_usage() == populated);
    require(vfs::syscall::do_pipe(&pressure, pair) == 0 && pair[0] == first && pair[1] == first + 1);
    require(vfs::pool_usage() == recovered);
    auto *read_end = pressure.get_file(first);
    auto *write_end = pressure.get_file(first + 1);
    require(read_end && write_end && read_end != write_end && read_end->inode == write_end->inode);
    require_refs(read_end, 1, cycle);
    require_refs(write_end, 1, cycle);
    require(read_end->inode && read_end->inode->ref_count == 2);
    require(pressure.close_fd(first + 1) == 0 && read_end->inode->ref_count == 1);
    require(pressure.close_fd(first) == 0);
    const u8 sent = static_cast<u8>(cycle);
    u8 received = 0;
    require(vfs::syscall::do_write(&writers[0].table, 0, vfs::InputBuffer::kernel(&sent, 1)) == 1);
    require(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(&received, 1)) == 1 && received == sent);
    require(vfs::pool_usage() == populated && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  }
  // Leave enough Files for both pairs so only the last PipeState is contested.
  require(pressure.close_fd(first - 1) == 0);
  last_pipe_state(file);
  __atomic_store_n(&phase, 2 * cycles + 1, __ATOMIC_RELEASE);
  writers[0].close_all();
  require(wait_for_pressure(arrived, 2 * cycles + 2));
  u8 byte = 0;
  require(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(&byte, 1)) == 0);
  pressure.close_all();
  reader.close_all();
}

void FileReferences::owner() {
  wait_for_phase(arrived, 1);
  require(peer_cpu == 1 && affinity_valid());
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  shared_reads();
  const auto baseline = vfs::pool_usage();
  require(baseline == before_fork && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  pool_pressure();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  logging::klog::info("File references: CPU0/CPU{}, {} clone/close cycles, EOF and pools restored", peer_cpu, cycles);

  // A blocked I/O must retain its endpoint after another CPU closes and
  // reuses that descriptor in the very same table.
  long ends[2] = {-1, -1};
  u8 byte = 0;
  require(vfs::syscall::do_pipe(&reader, ends) == 0);
  shared_read_fd = ends[0];
  __atomic_store_n(&phase, 2 * cycles + 2, __ATOMIC_RELEASE);
  wait_for_phase(arrived, 2 * cycles + 3);
  require(peer_thread != nullptr);
  __atomic_store_n(&phase, 2 * cycles + 3, __ATOMIC_RELEASE);
  for (;;) {
    {
      containers::LockGuard<containers::IrqSpinLock> guard(peer_thread->sleep_lock);
      if (peer_thread->state == process::ProcessState::Sleeping && peer_thread->sleep_handoff.load() == 0) {
        break;
      }
    }
    if (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) == 2 * cycles + 4) {
      require(false); // Returning before data or EOF is available is a failure.
    }
    arch::cpu_yield();
  }
  require(ut::eq(reader.close_fd(ends[0]), 0L));
  require(ut::eq(vfs::syscall::do_open(&reader, "/dev/null", 0, 0), ends[0]));
  const u8 sent = 37;
  require(ut::eq(vfs::syscall::do_write(&reader, ends[1], vfs::InputBuffer::kernel(&sent, 1)), 1L));
  wait_for_phase(arrived, 2 * cycles + 4);
  require(ut::eq(shared_read_result, 1L));
  require(ut::eq(shared_byte, sent));
  require(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(&byte, 1)) == 0);
  reader.close_all();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 4, __ATOMIC_RELEASE);

  require(vfs::syscall::do_pipe(&reader, ends) == 0);
  // Fill the real 4096-byte pipe without a page-sized kernel stack temporary.
  u8 bytes[64] = {};
  for (unsigned i = 0; i < 64; ++i) {
    require(ut::eq(vfs::syscall::do_write(&reader, ends[1], vfs::InputBuffer::kernel(bytes, sizeof(bytes))), 64L));
  }
  shared_write_fd = ends[1];
  __atomic_store_n(&phase, 2 * cycles + 5, __ATOMIC_RELEASE);
  for (;;) {
    {
      containers::LockGuard<containers::IrqSpinLock> guard(peer_thread->sleep_lock);
      if (peer_thread->state == process::ProcessState::Sleeping && peer_thread->sleep_handoff.load() == 0) {
        break;
      }
    }
    if (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) == 2 * cycles + 6) {
      require(false); // A full pipe cannot accept the peer's byte yet.
    }
    arch::cpu_yield();
  }
  require(ut::eq(reader.close_fd(ends[1]), 0L));
  require(ut::eq(vfs::syscall::do_open(&reader, "/dev/null", vfs::O_WRONLY, 0), ends[1]));
  // Reader, active writer and replacement descriptor each still own a File.
  require(ut::eq(vfs::pool_usage().files, baseline.files + 3U));
  for (unsigned i = 0; i < 64; ++i) {
    require(ut::eq(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(bytes, sizeof(bytes))), 64L));
    for (u8 value : bytes) {
      require(ut::eq(value, u8{0}));
    }
  }
  wait_for_phase(arrived, 2 * cycles + 6);
  require(ut::eq(shared_write_result, 1L));
  require(ut::eq(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(&byte, 1)), 1L));
  require(ut::eq(byte, u8{73}));
  require(ut::eq(vfs::syscall::do_read(&reader, ends[0], vfs::OutputBuffer::kernel(&byte, 1)), 0L));
  require(ut::eq(vfs::syscall::do_write(&reader, ends[1], vfs::InputBuffer::kernel(&byte, 1)), 1L));
  reader.close_all();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 6, __ATOMIC_RELEASE);

  require(ut::eq(vfs::syscall::do_open(&reader, "/shared-open", vfs::O_RDWR | vfs::O_CREAT | vfs::O_EXCL, 0600), 0L));
  require(ut::eq(vfs::syscall::do_write(&reader, 0, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  vfs::Stat original{}, after{};
  require(ut::eq(vfs::syscall::do_fstat(&reader, 0, &original), 0L));
  require(ut::eq(original.st_size, u64{1}));
  for (u32 fd = 1; fd + 1 < vfs::MAX_FDS; ++fd) {
    require(ut::eq(vfs::syscall::do_dup(&reader, 0), static_cast<long>(fd)));
  }
  const auto files_before_open = vfs::file_pool_usage();
  long competitor = -1;
  {
    // Hold mutation before launching the real open. File allocation makes
    // its progress observable without borrowing an unpublished object.
    containers::LockGuard<containers::IrqSpinLock> guard(vfs::namespace_lock);
    __atomic_store_n(&phase, 2 * cycles + 7, __ATOMIC_RELEASE);
    while (vfs::file_pool_usage() == files_before_open) {
      if (__atomic_load_n(&arrived, __ATOMIC_ACQUIRE) == 2 * cycles + 8) {
        require(false);
      }
      arch::cpu_yield();
    }
    require(ut::eq(vfs::file_pool_usage(), files_before_open + 1U));
    competitor = vfs::syscall::do_dup(&reader, 0);
  }
  wait_for_phase(arrived, 2 * cycles + 8);
  const long full = -static_cast<long>(vfs::VfsError::TooManyFiles);
  const long last = vfs::MAX_FDS - 1;
  require((competitor == last && shared_open_result == full) || (competitor == full && shared_open_result == last));
  require(ut::eq(vfs::syscall::do_lseek(&reader, 0, 0, 0), 0L));
  const long expected_bytes = shared_open_result == full ? 1 : 0;
  require(ut::eq(vfs::syscall::do_fstat(&reader, 0, &after), 0L));
  require(ut::eq(after.st_ino, original.st_ino));
  require(ut::eq(after.st_size, static_cast<u64>(expected_bytes)));
  require(ut::eq(vfs::syscall::do_read(&reader, 0, vfs::OutputBuffer::kernel(&byte, 1)), expected_bytes));
  if (expected_bytes) {
    require(ut::eq(byte, sent));
  }
  reader.close_all();
  require(ut::eq(vfs::syscall::do_unlink("/shared-open"), 0L));
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 8, __ATOMIC_RELEASE);

  require(ut::eq(vfs::syscall::do_open(&reader, "/dev/null", vfs::O_RDWR, 0), 0L));
  for (u32 fd = 1; fd + 1 < vfs::MAX_FDS; ++fd) {
    require(ut::eq(vfs::syscall::do_dup(&reader, 0), static_cast<long>(fd)));
  }
  __atomic_store_n(&phase, 2 * cycles + 9, __ATOMIC_RELEASE);
  while (!__atomic_load_n(&pipe_published, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&arrived, __ATOMIC_ACQUIRE) != 2 * cycles + 11) {
    arch::cpu_yield();
  }
  const bool published = __atomic_load_n(&pipe_published, __ATOMIC_ACQUIRE) != 0;
  if (published) {
    require(ut::eq(reader.close_fd(last), 0L));
  }
  require(ut::eq(vfs::syscall::do_dup(&reader, 0), last));
  require(ut::eq(vfs::syscall::do_write(&reader, last, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  __atomic_store_n(&phase, 2 * cycles + 10, __ATOMIC_RELEASE);
  wait_for_phase(arrived, 2 * cycles + 11);
  require(ut::eq(shared_pipe_result, full));
  require(ut::eq(shared_pipe_fds[0], -37L));
  require(ut::eq(shared_pipe_fds[1], -73L));
  require(ut::eq(vfs::syscall::do_write(&reader, 0, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  // A failed pipe must not close a descriptor installed by the other CPU,
  // nor transiently expose just one endpoint of the unsuccessful pair.
  require(ut::eq(vfs::syscall::do_write(&reader, last, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  require(!published);
  reader.close_all();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 11, __ATOMIC_RELEASE);

  // With two slots available, another CPU must see and clone both endpoints
  // together, even before the publishing syscall returns.
  __atomic_store_n(&pipe_published, 0U, __ATOMIC_RELEASE);
  require(ut::eq(vfs::syscall::do_open(&reader, "/dev/null", vfs::O_RDWR, 0), 0L));
  for (u32 fd = 1; fd + 2 < vfs::MAX_FDS; ++fd) {
    require(ut::eq(vfs::syscall::do_dup(&reader, 0), static_cast<long>(fd)));
  }
  __atomic_store_n(&phase, 2 * cycles + 12, __ATOMIC_RELEASE);
  while (!__atomic_load_n(&pipe_published, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&arrived, __ATOMIC_ACQUIRE) != 2 * cycles + 14) {
    arch::cpu_yield();
  }
  require(__atomic_load_n(&pipe_published, __ATOMIC_ACQUIRE) != 0);
  require(reader.get_file(last - 1) != nullptr && reader.get_file(last) != nullptr);
  require(ut::eq(vfs::syscall::do_fcntl(&reader, last - 1, 3, 0), static_cast<long>(vfs::O_RDONLY)));
  require(ut::eq(vfs::syscall::do_fcntl(&reader, last, 3, 0), static_cast<long>(vfs::O_WRONLY)));
  require(reader.descriptor_flags(last - 1) == 0 && reader.descriptor_flags(last) == 0);
  auto *copy = reader.clone();
  require(copy->get_file(last - 1) != nullptr && copy->get_file(last) != nullptr);
  require(ut::eq(vfs::syscall::do_write(&reader, last, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  require(ut::eq(vfs::syscall::do_read(copy, last - 1, vfs::OutputBuffer::kernel(&byte, 1)), 1L));
  require(ut::eq(byte, sent));
  copy->close_all();
  delete copy;
  __atomic_store_n(&phase, 2 * cycles + 13, __ATOMIC_RELEASE);
  wait_for_phase(arrived, 2 * cycles + 14);
  require(ut::eq(shared_pipe_result, 0L));
  require(ut::eq(shared_pipe_fds[0], last - 1));
  require(ut::eq(shared_pipe_fds[1], last));
  require(ut::eq(reader.close_fd(last), 0L));
  require(ut::eq(vfs::syscall::do_read(&reader, last - 1, vfs::OutputBuffer::kernel(&byte, 1)), 0L));
  reader.close_all();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 14, __ATOMIC_RELEASE);

  flagged_pipe();
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  wait_for_phase(arrived, 2 * cycles + 15);
  require(native_table != nullptr);
  const long anchor = vfs::syscall::do_open(native_table, "/dev/null", vfs::O_RDWR, 0);
  require(ut::eq(anchor, 3L));
  __atomic_store_n(&phase, 2 * cycles + 15, __ATOMIC_RELEASE);
  while (!__atomic_load_n(&copyout_ready, __ATOMIC_ACQUIRE) &&
         __atomic_load_n(&arrived, __ATOMIC_ACQUIRE) != 2 * cycles + 17) {
    arch::cpu_yield();
  }
  require(__atomic_load_n(&copyout_ready, __ATOMIC_ACQUIRE) != 0);
  require(native_fds[0] == 4 && native_fds[1] == 5);
  const bool visible = native_table->get_file(native_fds[0]) != nullptr;
  for (const long fd : native_fds) {
    if (visible) {
      require(ut::eq(native_table->close_fd(fd), 0L));
      require(ut::eq(vfs::syscall::do_dup2(native_table, anchor, fd), fd));
      require(ut::eq(vfs::syscall::do_write(native_table, fd, vfs::InputBuffer::kernel(&sent, 1)), 1L));
    } else {
      require(native_table->get_file(fd) == nullptr);
      require(ut::eq(native_table->close_fd(fd), -static_cast<long>(vfs::VfsError::BadFd)));
      require(ut::eq(vfs::syscall::do_dup2(native_table, anchor, fd), -static_cast<long>(vfs::VfsError::Busy)));
    }
  }
  if (!visible) {
    auto *pending_copy = native_table->clone();
    require(pending_copy->get_file(native_fds[0]) == nullptr && pending_copy->get_file(native_fds[1]) == nullptr);
    require(ut::eq(vfs::syscall::do_dup(pending_copy, anchor), native_fds[0]));
    pending_copy->close_all();
    delete pending_copy;
  }
  __atomic_store_n(&phase, 2 * cycles + 16, __ATOMIC_RELEASE);
  wait_for_phase(arrived, 2 * cycles + 17);
  require(ut::eq(native_result, -14L)); // The native copy into read-only user memory must fail.
  require(ut::eq(vfs::syscall::do_write(native_table, anchor, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  for (const long fd : native_fds) {
    if (!visible) {
      require(ut::eq(vfs::syscall::do_dup(native_table, anchor), fd));
    }
    require(ut::eq(vfs::syscall::do_write(native_table, fd, vfs::InputBuffer::kernel(&sent, 1)), 1L));
  }
  require(!visible);
  for (const long fd : native_fds) {
    require(ut::eq(native_table->close_fd(fd), 0L));
  }
  require(ut::eq(native_table->close_fd(anchor), 0L));
  require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  __atomic_store_n(&phase, 2 * cycles + 17, __ATOMIC_RELEASE);
  for (u32 kind = 0; kind < 4; ++kind) {
    const u32 start = 2 * cycles + 18 + 3 * kind;
    require(ut::eq(vfs::syscall::do_open(&reader, "/fixture.bin", vfs::O_RDONLY, 0), 0L));
    require(ut::eq(vfs::syscall::do_open(&reader, "/dev/null", vfs::O_WRONLY, 0), 1L));
    __atomic_store_n(&dup_ready, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&phase, start, __ATOMIC_RELEASE);
    while (!__atomic_load_n(&dup_ready, __ATOMIC_ACQUIRE) && __atomic_load_n(&arrived, __ATOMIC_ACQUIRE) != start + 2) {
      arch::cpu_yield();
    }
    require(__atomic_load_n(&dup_ready, __ATOMIC_ACQUIRE) != 0);
    require(ut::eq(reader.close_fd(0), 0L));
    require(reader.get_file(0) == nullptr);
    require(ut::eq(vfs::syscall::do_dup2(&reader, 1, 2), 2L));
    require(ut::eq(vfs::syscall::do_write(&reader, 2, vfs::InputBuffer::kernel(&sent, 1)), 1L));
    __atomic_store_n(&phase, start + 1, __ATOMIC_RELEASE);
    wait_for_phase(arrived, start + 2);
    // Atomic duplication either precedes source close, or sees EBADF. It
    // cannot resurrect source FD 0 or overwrite the later target replacement.
    require(dup_result == 2 || dup_result == -static_cast<long>(vfs::VfsError::BadFd));
    require(reader.get_file(0) == nullptr);
    require(ut::eq(vfs::syscall::do_write(&reader, 1, vfs::InputBuffer::kernel(&sent, 1)), 1L));
    require(ut::eq(vfs::syscall::do_write(&reader, 2, vfs::InputBuffer::kernel(&sent, 1)), 1L));
    require(ut::eq(reader.descriptor_flags(2), 0L));
    reader.close_all();
    require(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
    __atomic_store_n(&phase, start + 2, __ATOMIC_RELEASE);
  }
}
} // namespace moss::test::validation
