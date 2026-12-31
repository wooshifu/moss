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

#include "framework/ut_kernel.hpp"
#include "validation/memory_internal.hpp"
#include "validation_internal.hpp"

using namespace moss::kernel;
namespace ut = boost::ut;

namespace moss::test::validation {
using enum moss::abi::PollEvent;
namespace {
constexpr u16 read_events = MOSS_POLLIN | MOSS_POLLRDNORM;
constexpr u16 write_events = MOSS_POLLOUT | MOSS_POLLWRNORM;

void *fd_table() {
  auto *thread = process::CfsScheduler::get_current_task();
  auto proc = process::g_process_manager->find_process(thread->owner_pid);
  return proc->fd_table();
}

void expect_pipe_no_memory(vfs::FdTable &table, long first_fd) {
  const auto before = vfs::pool_usage();
  long ends[2] = {-37, -73};
  ut::expect(vfs::syscall::do_pipe(&table, ends) == -static_cast<long>(vfs::VfsError::NoMemory));
  ut::expect(ends[0] == -37 && ends[1] == -73);
  ut::expect(vfs::pool_usage() == before);
  // An unpublished but leaked reservation is invisible to get_file().
  vfs::FdTable::Reservation first(table), second(table);
  ut::expect(first.fd() == first_fd && second.fd() == first_fd + 1);
}
} // namespace

void file_read() {
  void *table = fd_table();
  long fd = vfs::syscall::do_open(table, "/fixture.bin", 0, 0);
  if (!ut::expect(fd >= 0)) {
    return;
  }
  u8 bytes[256]{};
  ut::expect(vfs::syscall::do_read(table, fd, vfs::OutputBuffer::kernel(bytes, sizeof(bytes))) == 256);
  bool content = true;
  for (unsigned i = 0; i < 256; ++i) {
    content = content && bytes[i] == i;
  }
  ut::expect(content);
  ut::expect(vfs::syscall::do_lseek(table, fd, 0, 1) == 256);
  ut::expect(vfs::syscall::do_lseek(table, fd, 65536, 0) == 65536);
  ut::expect(vfs::syscall::do_read(table, fd, vfs::OutputBuffer::kernel(bytes, sizeof(bytes))) == 0);
  ut::expect(vfs::syscall::do_close(table, fd) == 0);
  ut::expect(vfs::syscall::do_close(table, fd) == -static_cast<long>(vfs::VfsError::BadFd));
}

void file_errors() {
  void *table = fd_table();
  ut::expect(vfs::syscall::do_open(table, "/missing.fixture", 0, 0) == -static_cast<long>(vfs::VfsError::NoEntry));
  long fd = vfs::syscall::do_open(table, "/fixture.bin", 2, 0);
  if (!ut::expect(fd >= 0)) {
    return;
  }
  const u8 byte = 7;
  ut::expect(vfs::syscall::do_write(table, fd, vfs::InputBuffer::kernel(&byte, 1)) ==
             -static_cast<long>(vfs::VfsError::PermDenied));
  ut::expect(vfs::syscall::do_close(table, fd) == 0);
}

namespace {
bool console_copy_irqs = false;
usize console_copy_remaining = 0;
vfs::FdTable *console_competitor = nullptr;
long competing_fd = -1;
long competing_result = 0;

usize console_irq_copy(void *target, u64 source, usize count) noexcept {
  console_copy_irqs = console_copy_irqs && arch::interrupts_enabled();
  if (console_competitor) {
    auto *table = console_competitor;
    console_competitor = nullptr;
    bool periodic = false;
    ut::expect(vfs::syscall::do_poll(table, static_cast<int>(competing_fd), write_events, periodic) == 0);
    using enum moss::abi::TerminalIoctl;
    const auto mode = vfs::syscall::do_ioctl(table, competing_fd, MOSS_IOCTL_GET_MODE, 0);
    constexpr long busy = -static_cast<long>(vfs::VfsError::WouldBlock);
    ut::expect(vfs::syscall::do_ioctl(table, competing_fd, MOSS_IOCTL_DRAIN_OUTPUT, 0) == busy);
    ut::expect(vfs::syscall::do_ioctl(table, competing_fd, MOSS_IOCTL_SET_MODE_FLUSH, 0) == busy);
    ut::expect(vfs::syscall::do_ioctl(table, competing_fd, MOSS_IOCTL_GET_MODE, 0) == mode);
    competing_result = vfs::syscall::do_write(table, competing_fd, vfs::InputBuffer::kernel("\n", 1));
  }
  const usize copied = count < console_copy_remaining ? count : console_copy_remaining;
  console_copy_remaining -= copied;
  __builtin_memcpy(target, reinterpret_cast<const void *>(source), copied);
  return count - copied;
}
} // namespace

void console_write_irqs() {
  vfs::FdTable table;
  const long fd = vfs::syscall::do_open(&table, "/dev/console", vfs::O_WRONLY, 0);
  if (!ut::expect(fd >= 0)) {
    return;
  }
  // Two bytes exercise no progress, partial output and full success. Newlines
  // keep actual UART output separate from the validation protocol records.
  constexpr char bytes[] = {'\n', '\n'};
  competing_fd = vfs::syscall::do_open(&table, "/dev/console", vfs::O_WRONLY | vfs::O_NONBLOCK, 0);
  ut::expect(competing_fd >= 0);
  constexpr bool entry_states[] = {false, true};
  const bool original_irqs = arch::interrupts_enabled();
  for (const bool enabled : entry_states) {
    for (usize limit = 0; limit <= sizeof(bytes); ++limit) {
      console_copy_irqs = true;
      console_copy_remaining = limit;
      console_competitor = &table;
      competing_result = 0;
      if (enabled) {
        arch::enable_interrupts();
      } else {
        arch::disable_interrupts();
      }
      const long result = vfs::syscall::do_write(
          &table, fd, vfs::InputBuffer::user(reinterpret_cast<u64>(bytes), sizeof(bytes), console_irq_copy));
      const bool restored = arch::interrupts_enabled() == enabled;
      if (original_irqs) {
        arch::enable_interrupts();
      } else {
        arch::disable_interrupts();
      }
      ut::expect(console_copy_irqs);
      console_competitor = nullptr;
      ut::expect(competing_result == -static_cast<long>(vfs::VfsError::WouldBlock));
      ut::expect(vfs::syscall::do_write(&table, competing_fd, vfs::InputBuffer::kernel("\n", 1)) == 1);
      ut::expect(restored);
      ut::expect(vfs::syscall::do_ioctl(&table, fd, moss::abi::TerminalIoctl::MOSS_IOCTL_DRAIN_OUTPUT, 0) == 0);
      ut::expect(arch::interrupts_enabled() == original_irqs);
      ut::expect(result == (limit ? static_cast<long>(limit) : -static_cast<long>(vfs::VfsError::BadAddress)));
    }
  }
  ut::expect(vfs::syscall::do_close(&table, fd) == 0);
  ut::expect(vfs::syscall::do_close(&table, competing_fd) == 0);
}

void fd_boundaries() {
  vfs::FdTable table;
  long fd = vfs::syscall::do_open(&table, "/fixture.bin", 0, 0);
  if (!ut::expect(fd >= 0)) {
    return;
  }
  constexpr long bad_fd = 1L << 32;
  auto *file = table.get_file(fd);
  bool valid = ut::expect(table.get_file(bad_fd + fd) == nullptr);
  valid = ut::expect(table.close_fd(bad_fd + fd) == -static_cast<long>(vfs::VfsError::BadFd)) && valid;
  if (valid) {
    ut::expect(vfs::syscall::do_dup2(&table, fd, bad_fd + fd) == -static_cast<long>(vfs::VfsError::BadFd));
    ut::expect(table.get_file(fd) == file && file->ref_count == 1);
  }
  constexpr long last = vfs::MAX_FDS - 1;
  {
    vfs::FdTable::Reservation pending(table);
    ut::expect(pending.fd() == 1 && table.get_file(1) == nullptr);
    ut::expect(table.close_fd(1) == -static_cast<long>(vfs::VfsError::BadFd));
    ut::expect(table.descriptor_flags(1) == -static_cast<long>(vfs::VfsError::BadFd));
    ut::expect(vfs::syscall::do_dup2(&table, fd, 1) == -static_cast<long>(vfs::VfsError::Busy));
    table.close_on_exec();
    ut::expect(vfs::syscall::do_dup(&table, fd) == 2);
    ut::expect(table.close_fd(2) == 0);
    long ends[2] = {-1, -1};
    if (ut::expect(vfs::syscall::do_pipe(&table, ends) == 0)) {
      ut::expect(ends[0] == 2 && ends[1] == 3 && table.get_file(1) == nullptr);
      ut::expect(table.close_fd(ends[0]) == 0);
      ut::expect(table.close_fd(ends[1]) == 0);
    }
    const long high = table.duplicate(fd, last, true);
    auto *copy = table.clone();
    ut::expect(high == last && copy->get_file(last) == file && copy->get_file(1) == nullptr &&
               vfs::syscall::do_dup(copy, fd) == 1);
    copy->close_all();
    delete copy;
    table.close_on_exec();
  }
  ut::expect(table.get_file(last) == nullptr && table.get_file(fd) == file && file->ref_count == 1 &&
             vfs::syscall::do_dup(&table, fd) == 1);
  ut::expect(table.close_fd(1) == 0);
  {
    vfs::FdTable::Reservation pending(table);
    ut::expect(pending.fd() == 1 && pending.install(file, true) == 1);
  }
  ut::expect(table.get_file(1) == file && table.descriptor_flags(1) == 1);
  table.close_on_exec();
  ut::expect(table.get_file(1) == nullptr && file->ref_count == 1);
  for (unsigned attempt = 0; attempt < vfs::MAX_FDS; ++attempt) {
    ut::expect(vfs::syscall::do_open(&table, "/missing-open-reservation", 0, 0) ==
               -static_cast<long>(vfs::VfsError::NoEntry));
  }
  const auto occupied = vfs::pool_usage();
  auto **held = new vfs::File *[vfs::MAX_FILES] {};
  u32 count = 0;
  while (count < vfs::MAX_FILES && (held[count] = vfs::alloc_file()) != nullptr) {
    ++count;
  }
  ut::expect(count == vfs::MAX_FILES - occupied.files);
  ut::expect(vfs::file_pool_usage() == vfs::MAX_FILES);
  expect_pipe_no_memory(table, 1);
  ut::expect(vfs::syscall::do_open(&table, "/uncreated-open-reservation", vfs::O_RDWR | vfs::O_CREAT, 0600) ==
             -static_cast<long>(vfs::VfsError::NoMemory));
  vfs::Stat missing{};
  ut::expect(vfs::syscall::do_stat("/uncreated-open-reservation", &missing) ==
             -static_cast<long>(vfs::VfsError::NoEntry));
  if (ut::expect(count >= 2)) {
    // Only the read end fits. The retry needs its slot back for the pair.
    vfs::release_file(held[--count]);
    ut::expect(vfs::file_pool_usage() == vfs::MAX_FILES - 1);
    expect_pipe_no_memory(table, 1);
    vfs::release_file(held[--count]);
    const auto before = vfs::pool_usage();
    ut::expect(before.files == vfs::MAX_FILES - 2);
    long pipe_ends[2] = {-37, -73};
    if (ut::expect(vfs::syscall::do_pipe(&table, pipe_ends) == 0)) {
      ut::expect(pipe_ends[0] == 1 && pipe_ends[1] == 2);
      ut::expect(vfs::file_pool_usage() == vfs::MAX_FILES);
      ut::expect(table.close_fd(pipe_ends[0]) == 0);
      ut::expect(table.close_fd(pipe_ends[1]) == 0);
    }
    ut::expect(vfs::pool_usage() == before);
  }
  for (u32 i = 0; i < count; ++i) {
    vfs::release_file(held[i]);
  }
  delete[] held;
  ut::expect(vfs::pool_usage() == occupied);
  ut::expect(table.get_file(fd) == file && file->ref_count == 1);
  ut::expect(vfs::syscall::do_dup(&table, fd) == 1);
  table.close_all();

  // A failed fork-table allocation must not acquire any file/CWD references
  // or modify the source. Once memory is returned, the same clone can succeed.
  const auto pools = vfs::pool_usage();
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  fd = vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_CLOEXEC, 0);
  if (!ut::expect(fd == 0 && vfs::syscall::do_chdir(&table, "/") == 0)) {
    return;
  }
  auto *source = table.get_file(fd);
  const auto populated = vfs::pool_usage();
  const auto populated_heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  const auto cwd_refs = table.working_directory()->ref_count;
  {
    HeapPressure pressure;
    if (ut::expect(pressure.acquire(sizeof(vfs::FdTable)))) {
      auto *copy = table.clone();
      ut::expect(copy == nullptr);
      if (copy) {
        copy->close_all();
      }
      delete copy;
      ut::expect(table.get_file(fd) == source && source->ref_count == 1 && table.descriptor_flags(fd) == 1);
      ut::expect(table.working_directory()->ref_count == cwd_refs && vfs::pool_usage() == populated);
    }
  }
  ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == populated_heap);
  auto *copy = table.clone();
  if (ut::expect(copy != nullptr)) {
    ut::expect(copy->get_file(fd) == source && source->ref_count == 2 && copy->descriptor_flags(fd) == 1);
    ut::expect(copy->working_directory() == table.working_directory() &&
               table.working_directory()->ref_count == cwd_refs + 1);
    copy->close_all();
    delete copy;
  }
  ut::expect(source->ref_count == 1 && table.working_directory()->ref_count == cwd_refs);
  u8 byte = 255;
  ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(&byte, 1)) == 1 && byte == 0);
  table.close_all();
  ut::expect(vfs::pool_usage() == pools && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
}

void pipe_reuse() {
  const auto baseline = vfs::pool_usage();
  vfs::FdTable table;
  const u8 sent[] = {0, 1, 2, 255};
  u8 received[sizeof(sent)]{};
  for (unsigned cycle = 0; cycle < 1000; ++cycle) {
    long ends[2] = {-1, -1};
    if (!ut::expect(vfs::syscall::do_pipe(&table, ends) == 0)) {
      break;
    }
    bool valid = ut::expect(ends[0] == 0 && ends[1] == 1);
    valid = ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(sent, sizeof(sent))) ==
                       sizeof(sent)) &&
            valid;
    valid = ut::expect(vfs::syscall::do_close(&table, ends[1]) == 0) && valid;
    valid = ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(received, sizeof(received))) ==
                       sizeof(received)) &&
            valid;
    valid = ut::expect(__builtin_memcmp(sent, received, sizeof(sent)) == 0) && valid;
    valid = ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(received, 1)) == 0) && valid;
    table.close_all();
    if (!ut::expect(vfs::pool_usage() == baseline) || !valid) {
      break;
    }
  }
  table.close_all();

  vfs::VfsError path_error = vfs::VfsError::NoEntry;
  ut::expect(vfs::resolve_path_locked(nullptr, &path_error, nullptr) == nullptr);
  ut::expect(vfs::resolve_path_locked("", &path_error, nullptr) == nullptr);
  auto *root = vfs::resolve_path("/");
  auto *file_dentry = vfs::resolve_path("/fixture.bin");
  if (ut::expect(root != nullptr && file_dentry != nullptr)) {
    ut::expect(vfs::resolve_path_locked(".", &path_error, root) == root);
    ut::expect(vfs::resolve_path_locked("..", &path_error, root) != nullptr);
    ut::expect(vfs::resolve_path_locked("fixture.bin/", &path_error, nullptr) == nullptr);
    ut::expect(path_error == vfs::VfsError::NotDirectory);
    ut::expect(vfs::resolve_path_locked("child", &path_error, file_dentry) == nullptr);
    ut::expect(path_error == vfs::VfsError::NotDirectory);
    vfs::Dentry no_inode_dentry{};
    path_error = vfs::VfsError::NoEntry;
    ut::expect(vfs::resolve_path_locked("child", &path_error, &no_inode_dentry) == nullptr);
    ut::expect(path_error == vfs::VfsError::NotDirectory);
    vfs::Inode denied_inode{};
    denied_inode.type = vfs::FileType::Directory;
    denied_inode.mode = vfs::S_IFDIR | 0700;
    denied_inode.uid = 1000;
    denied_inode.gid = 1000;
    denied_inode.nlink = 1;
    vfs::Dentry denied{};
    denied.inode = &denied_inode;
    denied.ref_count = 1;
    path_error = vfs::VfsError::NoEntry;
    ut::expect(vfs::resolve_path_locked("child", &path_error, &denied, {1001, 1001}) == nullptr);
    ut::expect(path_error == vfs::VfsError::PermDenied);
    char long_component[vfs::MAX_NAME_LEN + 2]{};
    for (usize i = 0; i < vfs::MAX_NAME_LEN + 1; ++i) {
      long_component[i] = 'x';
    }
    path_error = vfs::VfsError::NoEntry;
    ut::expect(vfs::resolve_path_locked(long_component, &path_error, root) == nullptr);
    ut::expect(path_error == vfs::VfsError::NameTooLong);
  }
}

void pipe_fd_rollback() {
  const auto baseline = vfs::pool_usage();
  const long full = -static_cast<long>(vfs::VfsError::TooManyFiles);
  for (unsigned free_slots = 0; free_slots < 2; ++free_slots) {
    vfs::FdTable table;
    long file = vfs::syscall::do_open(&table, "/fixture.bin", 0, 0);
    if (!ut::expect(file == 0)) {
      table.close_all();
      return;
    }
    for (u32 fd = 1; fd < vfs::MAX_FDS - free_slots; ++fd) {
      ut::expect(vfs::syscall::do_dup(&table, file) == static_cast<long>(fd));
    }
    const auto before = vfs::pool_usage();
    const long next_fd = free_slots ? vfs::MAX_FDS - 1 : full;
    bool valid = true;
    for (unsigned attempt = 0; valid && attempt < 1000; ++attempt) {
      long ends[2] = {-1, -1};
      valid = ut::expect(vfs::syscall::do_pipe(&table, ends) == full);
      valid = ut::expect(ends[0] == -1 && ends[1] == -1) && valid;
      valid = ut::expect(vfs::pool_usage() == before) && valid;
      vfs::FdTable::Reservation next(table);
      valid = ut::expect(next.fd() == next_fd) && valid;
    }
    // Make room for exactly one pair without clearing any leaked descriptors.
    for (u32 fd = vfs::MAX_FDS - 2; fd < vfs::MAX_FDS - free_slots; ++fd) {
      ut::expect(table.close_fd(fd) == 0);
    }
    long ends[2] = {-1, -1};
    ut::expect(vfs::syscall::do_pipe(&table, ends) == 0);
    ut::expect(ends[0] == vfs::MAX_FDS - 2 && ends[1] == vfs::MAX_FDS - 1);
    table.close_all();
    ut::expect(vfs::pool_usage() == baseline);
    if (!valid) {
      return;
    }
  }
}

void pipe_edges() {
  vfs::FdTable table;
  const auto baseline = vfs::pool_usage();
  long ends[2] = {-1, -1};
  // The first number can escape to user memory without either fd being installed.
  auto copy_first = [](u64 address, const void *source, usize count) noexcept {
    if (count != 2 * sizeof(long) && count != 2 * sizeof(int)) {
      return count;
    }
    __builtin_memcpy(reinterpret_cast<void *>(address), source, count / 2);
    return count / 2;
  };
  auto partial = vfs::OutputBuffer::user(reinterpret_cast<u64>(ends), sizeof(ends), copy_first);
  ut::expect(vfs::syscall::do_pipe(&table, partial) == -static_cast<long>(vfs::VfsError::BadAddress));
  ut::expect(ends[0] == 0 && ends[1] == -1 && vfs::pool_usage() == baseline);
  ends[0] = -1;
  ut::expect(vfs::syscall::do_pipe(&table, partial, 1L << 32) == -static_cast<long>(vfs::VfsError::InvalidArg));
  ut::expect(ends[0] == -1 && vfs::pool_usage() == baseline);
  ut::expect(vfs::syscall::do_pipe(&table, partial, vfs::O_CLOEXEC | vfs::O_NONBLOCK) ==
             -static_cast<long>(vfs::VfsError::BadAddress));
  ut::expect(ends[0] == 0 && ends[1] == -1 && vfs::pool_usage() == baseline);

  int fds[2] = {-1, -1};
  constexpr long flags = vfs::O_CLOEXEC | vfs::O_NONBLOCK;
  constexpr long invalid = -static_cast<long>(vfs::VfsError::InvalidArg);
  constexpr long fault = -static_cast<long>(vfs::VfsError::BadAddress);
  const auto missing = vfs::OutputBuffer::kernel(nullptr, sizeof(fds));
  ut::expect(vfs::syscall::do_pipe2(&table, missing, vfs::O_APPEND) == invalid);
  ut::expect(vfs::syscall::do_pipe2(&table, missing, flags) == fault);
  const auto short_copy = vfs::OutputBuffer::user(reinterpret_cast<u64>(fds), sizeof(fds), copy_first);
  ut::expect(vfs::syscall::do_pipe2(&table, short_copy, 1L << 32) == invalid);
  ut::expect(fds[0] == -1 && fds[1] == -1);
  ut::expect(vfs::syscall::do_pipe2(&table, short_copy, flags) == fault);
  ut::expect(fds[0] == 0 && fds[1] == -1 && vfs::pool_usage() == baseline);
  bool periodic = false;
  const auto poll = [&](long fd, u16 events) {
    return vfs::syscall::do_poll(&table, static_cast<int>(fd), events, periodic);
  };
  ut::expect(poll(fds[0], 0) == MOSS_POLLNVAL);
  ut::expect(poll(fds[1], read_events) == 0);
  if (ut::expect(vfs::syscall::do_pipe2(&table, vfs::OutputBuffer::kernel(fds, sizeof(fds)), flags) == 0)) {
    ut::expect(fds[0] == 0 && fds[1] == 1);
    ut::expect(poll(fds[0], read_events | write_events) == 0);
    ut::expect(poll(fds[1], read_events | write_events) == write_events && !periodic);
    ut::expect(table.descriptor_flags(fds[0]) == 1 && table.descriptor_flags(fds[1]) == 1);
    ut::expect(vfs::syscall::do_fcntl(&table, fds[0], 3) == (vfs::O_RDONLY | vfs::O_NONBLOCK));
    ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 3) == (vfs::O_WRONLY | vfs::O_NONBLOCK));

    const long alias = vfs::syscall::do_dup(&table, fds[1]);
    ut::expect(alias == 2);
    auto *child = table.clone();
    if (ut::expect(child != nullptr)) {
      constexpr long ignored = vfs::O_RDWR | vfs::O_CREAT | vfs::O_EXCL | vfs::O_TRUNC | vfs::O_CLOEXEC;
      ut::expect(vfs::syscall::do_fcntl(child, alias, 4, ignored | vfs::O_APPEND) == 0);
      ut::expect(child->descriptor_flags(alias) == 0 && child->descriptor_flags(fds[1]) == 1);
      ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 3) == (vfs::O_WRONLY | vfs::O_APPEND));
      ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 4, 1L << 30) == invalid);
      ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 4, (1L << 32) | vfs::O_NONBLOCK) == invalid);
      ut::expect(vfs::syscall::do_fcntl(child, alias, 3) == (vfs::O_WRONLY | vfs::O_APPEND));
      ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 4, vfs::O_NONBLOCK) == 0);
      ut::expect(vfs::syscall::do_fcntl(child, alias, 3) == (vfs::O_WRONLY | vfs::O_NONBLOCK));
      ut::expect(table.descriptor_flags(fds[1]) == 1);
      child->close_all();
      delete child;
    }

    // Only the last writer's close adds HUP. A probe must leave buffered input intact.
    ut::expect(vfs::syscall::do_write(&table, fds[1], vfs::InputBuffer::kernel("x", 1)) == 1);
    ut::expect(table.close_fd(fds[1]) == 0);
    ut::expect(poll(fds[1], write_events) == MOSS_POLLNVAL);
    ut::expect(poll(fds[0], MOSS_POLLRDNORM) == MOSS_POLLRDNORM);
    ut::expect(table.close_fd(alias) == 0);
    ut::expect(poll(fds[0], 0) == MOSS_POLLHUP);
    ut::expect(poll(fds[0], read_events) == (read_events | MOSS_POLLHUP));
    char byte = 0;
    ut::expect(vfs::syscall::do_read(&table, fds[0], vfs::OutputBuffer::kernel(&byte, 1)) == 1 && byte == 'x');
    ut::expect(poll(fds[0], read_events) == MOSS_POLLHUP);
  }
  table.close_all();
  ut::expect(vfs::pool_usage() == baseline);

  if (!ut::expect(vfs::syscall::do_pipe(&table, ends) == 0)) {
    table.close_all();
    return;
  }
  ut::expect(ends[0] == 0 && ends[1] == 1);
  auto *reader = table.get_file(ends[0]);
  auto *writer = table.get_file(ends[1]);
  if (!ut::expect(reader != nullptr && writer != nullptr)) {
    table.close_all();
    return;
  }
  u8 payload[vfs::PIPE_BUF_SIZE];
  for (usize i = 0; i < sizeof(payload); ++i) {
    payload[i] = static_cast<u8>(i);
  }
  ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(payload, 0)) == 0);
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, 0)) == 0);
  ut::expect(vfs::syscall::do_lseek(&table, ends[0], 0, 0) == -static_cast<long>(vfs::VfsError::IsPipe));
  ut::expect(vfs::syscall::do_write(&table, ends[0], vfs::InputBuffer::kernel(reader, 1)) ==
             -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(vfs::syscall::do_read(&table, ends[1], vfs::OutputBuffer::kernel(writer, 1)) ==
             -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(table.descriptor_flags(ends[0]) == 0 && table.descriptor_flags(ends[1]) == 0);
  ut::expect(vfs::syscall::do_fcntl(&table, ends[0], 4, vfs::O_NONBLOCK) == 0);
  ut::expect(vfs::syscall::do_fcntl(&table, ends[1], 4, vfs::O_NONBLOCK) == 0);
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, sizeof(payload))) ==
             static_cast<long>(sizeof(payload)));
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, 1)) ==
             -static_cast<long>(vfs::VfsError::WouldBlock));
  ut::expect(poll(ends[1], write_events) == 0);
  u8 received[32]{};
  ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(received, sizeof(received))) ==
             static_cast<long>(sizeof(received)));
  ut::expect(poll(ends[1], MOSS_POLLWRNORM) == MOSS_POLLWRNORM);
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, sizeof(payload))) ==
             -static_cast<long>(vfs::VfsError::WouldBlock));
  ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(payload, sizeof(payload))) ==
             static_cast<long>(sizeof(payload) - sizeof(received)));
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, sizeof(payload))) ==
             static_cast<long>(sizeof(payload)));
  // 将读位置留在环尾前四字节，回绕后只允许再交付两个字节。
  constexpr usize drain = sizeof(payload) - 4;
  ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(payload, drain)) ==
             static_cast<long>(drain));
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel("abcdef", 6)) == 6);
  struct ShortRead {
    u8 bytes[10]{};
    usize calls = 0;
  } probe;
  const auto copy_prefix = [](void *context, u64 dst, const void *src, usize size) noexcept {
    auto &sample = *static_cast<ShortRead *>(context);
    ++sample.calls;
    const auto offset = dst - reinterpret_cast<u64>(sample.bytes);
    const usize n = offset < 6 ? moss::min<usize>(size, 6 - offset) : 0;
    __builtin_memcpy(reinterpret_cast<void *>(dst), src, n);
    return size - n;
  };
  const auto wrapped =
      vfs::OutputBuffer::user(reinterpret_cast<u64>(probe.bytes), sizeof(probe.bytes), &probe, copy_prefix);
  const auto rejected =
      vfs::OutputBuffer::user(1, sizeof(probe.bytes), [](u64, const void *, usize size) noexcept { return size; });
  ut::expect(vfs::syscall::do_read(&table, ends[0], rejected) == fault);
  ut::expect(vfs::syscall::do_read(&table, ends[0], wrapped) == 6);
  ut::expect(probe.calls == 2);
  ut::expect(moss::memcmp(probe.bytes, payload + drain, 4) == 0 && moss::memcmp(probe.bytes + 4, "ab", 2) == 0 &&
             probe.bytes[6] == 0);
  ut::expect(vfs::syscall::do_read(&table, ends[0], vfs::OutputBuffer::kernel(received, sizeof(received))) == 4 &&
             moss::memcmp(received, "cdef", 4) == 0);
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, sizeof(payload))) ==
             static_cast<long>(sizeof(payload)));
  ut::expect(vfs::syscall::do_close(&table, ends[0]) == 0);
  ut::expect(poll(ends[1], 0) == MOSS_POLLERR);
  ut::expect(poll(ends[1], write_events) == MOSS_POLLERR);
  ut::expect(vfs::syscall::do_write(&table, ends[1], vfs::InputBuffer::kernel(payload, 1)) ==
             -static_cast<long>(vfs::VfsError::BrokenPipe));
  ut::expect(vfs::syscall::do_close(&table, ends[1]) == 0);

  ut::expect(vfs::syscall::do_pipe(nullptr, ends) == -static_cast<long>(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_pipe(&table, vfs::OutputBuffer::kernel(nullptr, 0)) ==
             -static_cast<long>(vfs::VfsError::InvalidArg));
  table.close_all();
}

static void expect_mount_entry(vfs::FdTable &table, const char *path, const char *mount) {
  const long fd = vfs::syscall::do_open(&table, path, vfs::O_RDONLY, 0);
  if (!ut::expect(fd >= 0)) {
    return;
  }
  const long duplicate = vfs::syscall::do_dup(&table, fd);
  if (ut::expect(duplicate >= 0 && duplicate != fd)) {
    struct Copyout {
      const char *mount;
      vfs::DirEntry entry;
    } probe{.mount = mount, .entry = {}};
    const auto fail_at_mount = [](void *context, u64, const void *source, usize count) noexcept -> usize {
      auto &out = *static_cast<Copyout *>(context);
      __builtin_memcpy(&out.entry, source, count);
      return __builtin_strcmp(out.entry.name, out.mount) == 0 ? count : 0;
    };
    const auto output = vfs::OutputBuffer::user(0x1000, sizeof(probe.entry), &probe, fail_at_mount);
    vfs::DirEntry retry{};
    const auto buffer = vfs::OutputBuffer::kernel(&retry, sizeof(retry));
    u32 matches = 0;
    for (u32 index = 0;; ++index) {
      const long result = vfs::syscall::do_getdents(&table, fd, output);
      if (result == 0) {
        break;
      }
      if (!ut::expect(index < 2 + vfs::Inode::MAX_CHILDREN + vfs::MAX_MOUNTS)) {
        break;
      }
      if (index < 2) {
        ut::expect(__builtin_strcmp(probe.entry.name, index == 0 ? "." : "..") == 0);
      }
      if (__builtin_strcmp(probe.entry.name, mount) == 0) {
        ut::expect(result == -static_cast<long>(vfs::VfsError::BadAddress));
        ut::expect(vfs::syscall::do_getdents(&table, duplicate, buffer) == sizeof(retry));
        ut::expect(__builtin_memcmp(&retry, &probe.entry, sizeof(retry)) == 0);
        ut::expect(retry.type == 4); // DT_DIR
        ++matches;
      } else if (!ut::expect(result == sizeof(probe.entry))) {
        break;
      }
    }
    ut::expect(matches == 1);
    ut::expect(vfs::syscall::do_getdents(&table, duplicate, buffer) == 0);
    ut::expect(vfs::syscall::do_getdents(&table, fd, buffer) == 0);
    ut::expect(vfs::syscall::do_close(&table, duplicate) == 0);
  }
  ut::expect(vfs::syscall::do_close(&table, fd) == 0);
}

void devfs_edges() {
  vfs::FdTable table;
  const long null_fd = vfs::syscall::do_open(&table, "/dev/null", vfs::O_RDWR, 0);
  const long zero_fd = vfs::syscall::do_open(&table, "/dev/zero", vfs::O_RDWR, 0);
  const long console_ro = vfs::syscall::do_open(&table, "/dev/console", vfs::O_RDONLY, 0);
  const long console_wo = vfs::syscall::do_open(&table, "/dev/console", vfs::O_WRONLY, 0);
  if (!ut::expect(null_fd >= 0 && zero_fd >= 0 && console_ro >= 0 && console_wo >= 0)) {
    table.close_all();
    return;
  }
  bool periodic = false;
  constexpr u16 normal = read_events | write_events;
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(null_fd), normal | MOSS_POLLPRI, periodic) == normal);
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(zero_fd), normal, periodic) == normal);
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(console_wo), write_events, periodic) == write_events);
  ut::expect(!periodic);
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(console_ro), MOSS_POLLRDNORM, periodic) == 0);
  ut::expect(periodic == arch::is_riscv64);
  periodic = true;
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(console_wo), 0, periodic) == 0 && periodic);
  u8 bytes[512]{};
  ut::expect(vfs::syscall::do_read(&table, null_fd, vfs::OutputBuffer::kernel(bytes, sizeof(bytes))) == 0);
  ut::expect(vfs::syscall::do_write(&table, null_fd, vfs::InputBuffer::kernel(bytes, sizeof(bytes))) ==
             static_cast<long>(sizeof(bytes)));
  ut::expect(vfs::syscall::do_lseek(&table, null_fd, 0, 0) == -static_cast<long>(vfs::VfsError::IsPipe));
  ut::expect(vfs::syscall::do_read(&table, zero_fd, vfs::OutputBuffer::kernel(bytes, sizeof(bytes))) ==
             static_cast<long>(sizeof(bytes)));
  bool zeroed = true;
  for (u8 byte : bytes) {
    zeroed = zeroed && byte == 0;
  }
  ut::expect(zeroed);
  ut::expect(vfs::syscall::do_read(&table, zero_fd, vfs::OutputBuffer::kernel(bytes, 0)) == 0);
  ut::expect(vfs::syscall::do_write(&table, zero_fd, vfs::InputBuffer::kernel(bytes, sizeof(bytes))) ==
             static_cast<long>(sizeof(bytes)));
  ut::expect(vfs::syscall::do_lseek(&table, zero_fd, 0, 0) == -static_cast<long>(vfs::VfsError::IsPipe));
  ut::expect(vfs::syscall::do_ioctl(&table, console_ro, vfs::MOSS_IOCTL_TRY_GETC, 0) < 0);
  ut::expect(vfs::syscall::do_ioctl(&table, console_ro, vfs::MOSS_IOCTL_TRY_GETC, 1) ==
             -static_cast<long>(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_ioctl(&table, console_wo, vfs::MOSS_IOCTL_TRY_GETC, 0) ==
             -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(vfs::syscall::do_ioctl(&table, console_ro, vfs::MOSS_IOCTL_ISATTY, 0) == 0);
  ut::expect(vfs::syscall::do_ioctl(&table, console_ro, vfs::MOSS_IOCTL_ISATTY, 1) ==
             -static_cast<long>(vfs::VfsError::InvalidArg));

  using enum moss::abi::TerminalIoctl;
  using enum moss::abi::TerminalFlag;
  const long original_mode = vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_GET_MODE, 0);
  if (ut::expect(original_mode == (MOSS_TTY_ECHO | MOSS_TTY_ICANON | MOSS_TTY_ICRNL))) {
    constexpr long invalid = -static_cast<long>(vfs::VfsError::InvalidArg);
    constexpr long not_terminal = -static_cast<long>(vfs::VfsError::NotTerminal);
    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_SET_MODE, MOSS_TTY_ICRNL) == 0);
    ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_GET_MODE, 0) == MOSS_TTY_ICRNL);
    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_GET_MODE, 1) == invalid);
    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_FLUSH_INPUT, 1) == invalid);
    ut::expect(vfs::syscall::do_ioctl(&table, null_fd, MOSS_IOCTL_FLUSH_INPUT, 0) == not_terminal);
    ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_FLUSH_INPUT, 0) == 0);
    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_DRAIN_OUTPUT, 1) == invalid);
    ut::expect(vfs::syscall::do_ioctl(&table, null_fd, MOSS_IOCTL_DRAIN_OUTPUT, 0) == not_terminal);
    ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_DRAIN_OUTPUT, 0) == 0);
    constexpr u64 invalid_modes[] = {1U << 3, (1ULL << 63) | MOSS_TTY_ECHO};
    for (const u64 mode : invalid_modes) {
      ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_SET_MODE, mode) == invalid);
      ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_SET_MODE_DRAIN, mode) == invalid);
      ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_SET_MODE_FLUSH, mode) == invalid);
      ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_GET_MODE, 0) == MOSS_TTY_ICRNL);
    }
    ut::expect(vfs::syscall::do_ioctl(&table, null_fd, MOSS_IOCTL_GET_MODE, 0) == not_terminal);
    ut::expect(vfs::syscall::do_ioctl(&table, null_fd, MOSS_IOCTL_SET_MODE, 0) == not_terminal);
    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_GET_MODE, 0) == MOSS_TTY_ICRNL);

    ut::expect(vfs::syscall::do_ioctl(&table, console_ro, MOSS_IOCTL_SET_MODE, static_cast<u64>(original_mode)) == 0);
    ut::expect(vfs::syscall::do_ioctl(&table, console_wo, MOSS_IOCTL_GET_MODE, 0) == original_mode);
  }

  ut::expect(vfs::syscall::do_ioctl(&table, console_ro, 0x1234, 0) == -static_cast<long>(vfs::VfsError::NotTerminal));
  ut::expect(vfs::syscall::do_lseek(&table, console_ro, 0, 0) == -static_cast<long>(vfs::VfsError::IsPipe));
  vfs::Stat status{};
  ut::expect(vfs::syscall::do_fstat(&table, null_fd, &status) == 0 && (status.st_mode & vfs::S_IFMT) == vfs::S_IFCHR);
  ut::expect(vfs::syscall::do_fstat(&table, zero_fd, &status) == 0 && (status.st_mode & vfs::S_IFMT) == vfs::S_IFCHR);

  expect_mount_entry(table, "/", "dev");
  expect_mount_entry(table, "/dev", "shm");
  table.close_all();
}

static void sticky_directory(vfs::FdTable &table) {
  constexpr vfs::AccessIdentity owner{.uid = 42, .gid = 43};
  constexpr vfs::AccessIdentity peer{.uid = 99, .gid = 43};
  constexpr long denied = -static_cast<long>(vfs::VfsError::PermDenied);
  constexpr u32 create = vfs::O_RDWR | vfs::O_CREAT | vfs::O_EXCL;
  constexpr const char *file = "/dev/shm/owned";
  constexpr const char *dir = "/dev/shm/shared";
  constexpr const char *other = "/dev/shm/shared/peer";
  vfs::Stat status{};
  ut::expect(vfs::syscall::do_stat("/dev/shm", &status) == 0 && status.st_dev == 3 &&
             status.st_mode == (vfs::S_IFDIR | 01777));
  if (!ut::expect(vfs::syscall::do_mkdir(dir, 0777, owner) == 0)) {
    return;
  }
  ut::expect(vfs::syscall::do_rmdir(dir, &table, peer) == denied);
  ut::expect(vfs::syscall::do_open(&table, file, create, 0666, owner) >= 0);
  ut::expect(vfs::syscall::do_open(&table, other, create, 0666, peer) >= 0);
  table.close_all();

  ut::expect(vfs::syscall::do_unlink(file, &table, peer) == denied);
  ut::expect(vfs::syscall::do_rename(file, "/dev/shm/shared/moved", &table, peer) == denied);
  ut::expect(vfs::syscall::do_rename(other, file, &table, peer) == denied);
  ut::expect(vfs::syscall::do_rename(file, "/shm-outside") == -static_cast<long>(vfs::VfsError::CrossDevice));
  ut::expect(vfs::syscall::do_stat(file, &status) == 0 && status.st_dev == 3 && status.st_uid == owner.uid &&
             status.st_mode == (vfs::S_IFREG | 0666));
  ut::expect(vfs::syscall::do_stat(other, &status) == 0 && status.st_uid == peer.uid);

  // mkdir retains only rwx bits. Set sticky on this fixture to distinguish the directory owner from root.
  {
    containers::LockGuard<containers::IrqSpinLock> guard(vfs::namespace_lock);
    auto *entry = vfs::resolve_path_locked(dir);
    if (ut::expect(entry && entry->inode)) {
      entry->inode->mode |= vfs::S_ISVTX;
    }
  }
  ut::expect(vfs::syscall::do_unlink(other, &table, {.uid = 77, .gid = 43}) == denied);
  ut::expect(vfs::syscall::do_rename(file, other, &table, owner) == 0);
  ut::expect(vfs::syscall::do_stat(file, &status) == -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_stat(other, &status) == 0 && status.st_uid == owner.uid);
  ut::expect(vfs::syscall::do_unlink(other) == 0);
  ut::expect(vfs::syscall::do_rmdir(dir, &table, owner) == 0);
}

void writable_lifecycle() {
  const auto baseline = vfs::pool_usage();
  const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  vfs::FdTable table;
  constexpr u32 create = vfs::O_RDWR | vfs::O_CREAT | vfs::O_EXCL;
  constexpr const char *path = "/writable";
  constexpr u8 payload[] = {0, 1, 2, 0xff};
  long fd = vfs::syscall::do_open(&table, path, create, 0600, {.uid = 0, .gid = 43});
  if (!ut::expect(fd == 0)) {
    return;
  }
  vfs::Stat original{}, status{};
  ut::expect(vfs::syscall::do_fstat(&table, fd, &original) == 0 && original.st_size == 0 && original.st_uid == 0 &&
             original.st_gid == 43 && (original.st_mode & 0777) == 0600);
  ut::expect(vfs::syscall::do_open(&table, path, create, 0600) == -static_cast<long>(vfs::VfsError::FileExists));
  ut::expect(vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, sizeof(payload))) == 4);
  long duplicate = vfs::syscall::do_dup(&table, fd);
  ut::expect(duplicate == 1 && vfs::syscall::do_lseek(&table, duplicate, 0, 0) == 0);
  u8 bytes[5]{};
  ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 4)) == 4 &&
             __builtin_memcmp(bytes, payload, 4) == 0 && vfs::syscall::do_lseek(&table, duplicate, 0, 1) == 4);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 4096, 0) == 4096);
  ut::expect(vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 4)) == 4);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 4095, 0) == 4095);
  ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 5)) == 5 && !bytes[0] &&
             __builtin_memcmp(bytes + 1, payload, 4) == 0);
  const auto populated_heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
  const auto populated_pool = vfs::pool_usage();
  ut::expect(vfs::syscall::do_lseek(&table, fd, 16384, 0) == 16384);
  auto rejected = vfs::InputBuffer::user(1, 4, [](void *, u64, usize size) noexcept { return size; });
  ut::expect(vfs::syscall::do_write(&table, fd, rejected) == -static_cast<long>(vfs::VfsError::BadAddress));
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == 16384 && vfs::syscall::do_fstat(&table, fd, &status) == 0 &&
             status.st_size == 4100);
  ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == populated_heap &&
             vfs::pool_usage() == populated_pool);
  ut::expect(vfs::syscall::do_ftruncate(&table, duplicate, 1LL << 40) == -static_cast<long>(vfs::VfsError::NoMemory));
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == 16384 && vfs::syscall::do_fstat(&table, fd, &status) == 0 &&
             status.st_size == 4100);
  ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == populated_heap &&
             vfs::pool_usage() == populated_pool);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 4096, 0) == 4096 &&
             vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 4)) == 4 &&
             __builtin_memcmp(bytes, payload, 4) == 0);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 1LL << 40, 0) == (1LL << 40));
  ut::expect(vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 1)) ==
             -static_cast<long>(vfs::VfsError::NoMemory));
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == (1LL << 40) &&
             mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == populated_heap &&
             vfs::pool_usage() == populated_pool);
  constexpr i64 max_offset = 0x7fffffffffffffffLL;
  ut::expect(vfs::syscall::do_lseek(&table, fd, max_offset, 0) == max_offset);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 1, 1) == -static_cast<long>(vfs::VfsError::Overflow));
  ut::expect(vfs::syscall::do_lseek(&table, fd, max_offset, 2) == -static_cast<long>(vfs::VfsError::Overflow));
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == max_offset);
  ut::expect(vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 1)) ==
             -static_cast<long>(vfs::VfsError::FileTooLarge));
  ut::expect(vfs::syscall::do_lseek(&table, fd, -1, 0) == -static_cast<long>(vfs::VfsError::InvalidArg));
  for (u32 next = 2; next < vfs::MAX_FDS; ++next) {
    ut::expect(vfs::syscall::do_dup(&table, fd) == static_cast<long>(next));
  }
  ut::expect(vfs::syscall::do_open(&table, "/uncreated", create, 0600) ==
             -static_cast<long>(vfs::VfsError::TooManyFiles));
  ut::expect(vfs::syscall::do_stat("/uncreated", &status) == -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_open(&table, path, vfs::O_WRONLY | vfs::O_TRUNC, 0) ==
             -static_cast<long>(vfs::VfsError::TooManyFiles));
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 4100 &&
             mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == populated_heap);
  table.close_all();
  fd = vfs::syscall::do_open(&table, path, vfs::O_RDONLY, 0);
  long append = vfs::syscall::do_open(&table, path, vfs::O_WRONLY | vfs::O_APPEND, 0);
  ut::expect(vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 4)) ==
             -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(vfs::syscall::do_read(&table, append, vfs::OutputBuffer::kernel(bytes, 4)) ==
             -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(vfs::syscall::do_lseek(&table, append, 0, 0) == 0 &&
             vfs::syscall::do_write(&table, append, vfs::InputBuffer::kernel(payload, 4)) == 4 &&
             vfs::syscall::do_lseek(&table, append, 0, 1) == 4104);
  constexpr long invalid = -static_cast<long>(vfs::VfsError::InvalidArg);
  constexpr long denied = -static_cast<long>(vfs::VfsError::PermDenied);
  ut::expect(vfs::syscall::do_ftruncate(&table, fd, 0) == invalid);
  ut::expect(vfs::syscall::do_ftruncate(&table, -1, 0) == -static_cast<long>(vfs::VfsError::BadFd));
  ut::expect(vfs::syscall::do_ftruncate(&table, append, -1) == invalid);
  ut::expect(vfs::syscall::do_truncate(&table, path, -1) == invalid);
  ut::expect(vfs::syscall::do_truncate(&table, "/", 0) == -static_cast<long>(vfs::VfsError::IsDirectory));
  ut::expect(vfs::syscall::do_truncate(&table, "/dev/null", 0) == invalid);
  ut::expect(vfs::syscall::do_truncate(&table, "/fixture.bin", 0) == denied);
  ut::expect(vfs::syscall::do_unlink(path) == 0);
  ut::expect(vfs::syscall::do_stat(path, &status) == -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_ino == original.st_ino &&
             status.st_nlink == 0 && status.st_size == 4104);
  ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 4)) == 4 &&
             __builtin_memcmp(bytes, payload, 4) == 0);

  // Both descriptions outlive the name. Regrowth must not expose the discarded payload.
  ut::expect(vfs::syscall::do_ftruncate(&table, append, 2) == 0);
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 2);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == 4 && vfs::syscall::do_lseek(&table, append, 0, 1) == 4104);
  ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 1)) == 0);
  ut::expect(vfs::syscall::do_ftruncate(&table, append, 5) == 0);
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 5);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 1) == 4 && vfs::syscall::do_lseek(&table, append, 0, 1) == 4104);
  ut::expect(vfs::syscall::do_lseek(&table, fd, 0, 0) == 0 &&
             vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 5)) == 5 &&
             __builtin_memcmp(bytes, payload, 2) == 0 && !bytes[2] && !bytes[3] && !bytes[4]);

  long replacement = vfs::syscall::do_open(&table, path, create, 0644);
  ut::expect(replacement >= 0 && vfs::syscall::do_fstat(&table, replacement, &status) == 0 &&
             status.st_ino != original.st_ino && status.st_size == 0);
  auto partial =
      vfs::InputBuffer::user(reinterpret_cast<u64>(payload), 4, [](void *target, u64 source, usize count) noexcept {
        __builtin_memcpy(target, reinterpret_cast<const void *>(source), 2);
        return count - 2;
      });
  ut::expect(vfs::syscall::do_write(&table, replacement, partial) == 2 &&
             vfs::syscall::do_fstat(&table, replacement, &status) == 0 && status.st_size == 2);
  constexpr vfs::AccessIdentity member{.uid = 42, .gid = 43};
  ut::expect(vfs::syscall::do_truncate(&table, path, 0, member) == denied);
  ut::expect(vfs::syscall::do_lseek(&table, replacement, 0, 0) == 0 &&
             vfs::syscall::do_read(&table, replacement, vfs::OutputBuffer::kernel(bytes, 4)) == 2 &&
             __builtin_memcmp(bytes, payload, 2) == 0);
  long truncate = vfs::syscall::do_open(&table, path, vfs::O_WRONLY | vfs::O_TRUNC, 0);
  ut::expect(truncate >= 0 && vfs::syscall::do_fstat(&table, replacement, &status) == 0 && status.st_size == 0 &&
             vfs::syscall::do_read(&table, replacement, vfs::OutputBuffer::kernel(bytes, 4)) == 0);
  ut::expect(vfs::syscall::do_unlink(path) == 0);
  table.close_all();
  ut::expect(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);

  // The file is writable by both callers, but only group 43 can search its parent.
  ut::expect(vfs::syscall::do_mkdir("/resize", 0710, {.uid = 0, .gid = 43}) == 0);
  ut::expect(vfs::syscall::do_chdir(&table, "/resize") == 0);
  fd = vfs::syscall::do_open(&table, "target", create, 0622);
  ut::expect(fd >= 0 && vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 4)) == 4);
  ut::expect(vfs::syscall::do_truncate(&table, "target", 0, {.uid = 42, .gid = 44}) == denied);
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 4);
  ut::expect(vfs::syscall::do_truncate(&table, "target", 1, member) == 0);
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 1 &&
             vfs::syscall::do_lseek(&table, fd, 0, 1) == 4);
  ut::expect(vfs::syscall::do_ftruncate(&table, fd, 0) == 0);
  ut::expect(vfs::syscall::do_fstat(&table, fd, &status) == 0 && status.st_size == 0 &&
             vfs::syscall::do_lseek(&table, fd, 0, 1) == 4 &&
             mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  ut::expect(vfs::syscall::do_unlink("target", &table) == 0);
  table.close_all();
  ut::expect(vfs::syscall::do_chdir(&table, "/") == 0);
  ut::expect(vfs::syscall::do_rmdir("/resize") == 0);
  ut::expect(vfs::pool_usage() == baseline && mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);

  sticky_directory(table);
  ut::expect(vfs::pool_usage() == baseline);

  for (unsigned cycle = 0; cycle < 1000; ++cycle) {
    fd = vfs::syscall::do_open(&table, path, create, 0600);
    ut::expect(fd == 0 && vfs::syscall::do_write(&table, fd, vfs::InputBuffer::kernel(payload, 4)) == 4);
    ut::expect(vfs::syscall::do_unlink(path) == 0 && vfs::syscall::do_lseek(&table, fd, 0, 0) == 0);
    ut::expect(vfs::syscall::do_read(&table, fd, vfs::OutputBuffer::kernel(bytes, 4)) == 4 &&
               __builtin_memcmp(bytes, payload, 4) == 0);
    table.close_all();
    if (!ut::expect(vfs::pool_usage() == baseline &&
                    mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap)) {
      break;
    }
  }
}

void syscall_edges() {
  vfs::FdTable table;
  constexpr auto err = [](vfs::VfsError value) { return -static_cast<long>(value); };
  ut::expect(vfs::syscall::do_chdir(nullptr, "/") == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_chdir(&table, "/fixture.bin") == err(vfs::VfsError::NotDirectory));
  ut::expect(vfs::syscall::do_access(&table, "/fixture.bin", 2, {}) == err(vfs::VfsError::PermDenied));
  ut::expect(vfs::syscall::do_access(&table, "/fixture.bin", 8, {}) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_access(&table, "/missing", 1, {}) == err(vfs::VfsError::NoEntry));

  ut::expect(vfs::syscall::do_open(nullptr, "/fixture.bin", 0, 0) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_open(&table, nullptr, 0, 0) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_ACCMODE, 0) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_open(&table, "/fixture.bin", 0x100, 0) == err(vfs::VfsError::NotSupported));
  ut::expect(vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_TRUNC | vfs::O_RDONLY, 0) ==
             err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_CREAT | vfs::O_EXCL, 0600) ==
             err(vfs::VfsError::FileExists));
  ut::expect(vfs::syscall::do_open(&table, "/newfile/", vfs::O_CREAT | vfs::O_RDWR, 0600) ==
             err(vfs::VfsError::IsDirectory));

  vfs::Stat status{};
  ut::expect(vfs::syscall::do_stat(nullptr, nullptr, &table) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_stat("/missing", &status, &table) == err(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_stat("/fixture.bin", &status, &table) == 0 && status.st_dev != 0);
  ut::expect(vfs::syscall::do_fstat(nullptr, 0, &status) == err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_fstat(&table, 8, &status) == err(vfs::VfsError::BadFd));

  ut::expect(vfs::syscall::do_getcwd(nullptr, vfs::OutputBuffer::kernel(&status, sizeof(status))) ==
             err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_getcwd(&table, vfs::OutputBuffer::kernel(&status, 0)) == err(vfs::VfsError::InvalidArg));
  if (ut::expect(vfs::syscall::do_chdir(&table, "/dev") == 0)) {
    ut::expect(vfs::syscall::do_getcwd(&table, vfs::OutputBuffer::kernel(&status, 4)) == err(vfs::VfsError::Range));
    auto fail_copy = [](u64, const void *, usize count) noexcept -> usize { return count; };
    ut::expect(vfs::syscall::do_getcwd(&table, vfs::OutputBuffer::user(0x1000, 8, fail_copy)) ==
               err(vfs::VfsError::BadAddress));
    ut::expect(vfs::syscall::do_chdir(&table, "/") == 0);
  }

  const long file_fd = vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_RDONLY, 0);
  const long dev_fd = vfs::syscall::do_open(&table, "/dev", vfs::O_RDONLY, 0);
  if (!ut::expect(file_fd >= 0 && dev_fd >= 0)) {
    table.close_all();
    return;
  }
  bool periodic = false;
  ut::expect(vfs::syscall::do_poll(nullptr, 0, 0, periodic) == MOSS_POLLNVAL);
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(file_fd), read_events, periodic) == read_events);
  ut::expect(vfs::syscall::do_poll(&table, static_cast<int>(dev_fd), MOSS_POLLIN, periodic) == MOSS_POLLIN);
  alignas(8) u8 directory_entry[sizeof(vfs::DirEntry)]{};
  ut::expect(
      vfs::syscall::do_getdents(&table, file_fd, vfs::OutputBuffer::kernel(directory_entry, sizeof(directory_entry))) ==
      err(vfs::VfsError::NotDirectory));
  ut::expect(vfs::syscall::do_getdents(&table, dev_fd, vfs::OutputBuffer::kernel(nullptr, 1)) ==
             err(vfs::VfsError::BadAddress));
  ut::expect(vfs::syscall::do_getdents(&table, dev_fd, vfs::OutputBuffer::kernel(&status, sizeof(status) - 1)) ==
             err(vfs::VfsError::InvalidArg));
  auto fail_copy = [](u64, const void *, usize count) noexcept -> usize { return count; };
  ut::expect(
      vfs::syscall::do_getdents(&table, dev_fd, vfs::OutputBuffer::user(0x1000, sizeof(vfs::DirEntry), fail_copy)) ==
      err(vfs::VfsError::BadAddress));
  table.get_file(dev_fd)->pos = -1;
  ut::expect(vfs::syscall::do_getdents(&table, dev_fd, vfs::OutputBuffer::kernel(&status, sizeof(vfs::DirEntry))) ==
             err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_lseek(&table, file_fd, 0, 99) == err(vfs::VfsError::InvalidArg));
  long pipe_fds[2] = {-1, -1};
  ut::expect(vfs::syscall::do_pipe(&table, vfs::OutputBuffer::kernel(pipe_fds, sizeof(pipe_fds) - 1)) ==
             err(vfs::VfsError::InvalidArg));
  ut::expect(vfs::syscall::do_pipe(&table, vfs::OutputBuffer::kernel(nullptr, sizeof(pipe_fds))) ==
             err(vfs::VfsError::BadAddress));

  ut::expect(vfs::syscall::do_mkdir("/", 0755, {}, &table) == err(vfs::VfsError::FileExists));
  ut::expect(vfs::syscall::do_mkdir(".", 0755, {}, &table) == err(vfs::VfsError::FileExists));
  char long_name[vfs::MAX_NAME_LEN + 3]{};
  long_name[0] = '/';
  for (u32 i = 1; i <= vfs::MAX_NAME_LEN + 1; ++i) {
    long_name[i] = 'a';
  }
  ut::expect(vfs::syscall::do_mkdir(long_name, 0755, {}, &table) == err(vfs::VfsError::NameTooLong));
  ut::expect(vfs::syscall::do_rmdir("/fixture.bin", &table) == err(vfs::VfsError::NotDirectory));
  ut::expect(vfs::syscall::do_unlink("/", &table) == err(vfs::VfsError::IsDirectory));
  ut::expect(vfs::syscall::do_rmdir("/", &table) == err(vfs::VfsError::Busy));
  ut::expect(vfs::syscall::do_unlink("/missing", &table) == err(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_rename("/missing", "/other", &table) == err(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_rename("/fixture.bin", "/missing/x", &table) == err(vfs::VfsError::NoEntry));

  vfs::MountLookupResult mount{.mount = nullptr, .residual = nullptr, .residual_len = 0};
  ut::expect(vfs::g_mount_table.lookup("/dev/null", mount) && mount.residual_len > 0);
  ut::expect(vfs::g_mount_table.lookup("/device", mount));
  ut::expect(!vfs::g_mount_table.lookup("", mount));
  ut::expect(vfs::g_mount_table.root_path(nullptr) == nullptr);
  ut::expect(vfs::g_mount_table.parent_of_root(nullptr) == nullptr);
  ut::expect(vfs::g_mount_table.child_mount(nullptr, "x", 1) == nullptr);

  ut::expect(vfs::devfs::devfs_init() != nullptr);
  ut::expect(vfs::ramfs::ramfs_init() != nullptr);

  table.close_all();

  // A bounded directory rejects children past its inline capacity; reclaim
  // them so later suites see the same namespace.
  ut::expect(vfs::syscall::do_mkdir("/pool", 0755, {}, &table) == 0);
  u32 made = 0;
  char path[32]{};
  for (u32 i = 0; i < vfs::Inode::MAX_CHILDREN + 2; ++i) {
    for (u32 j = 0; j < sizeof(path); ++j) {
      path[j] = 0;
    }
    path[0] = '/';
    path[1] = 'p';
    path[2] = 'o';
    path[3] = 'o';
    path[4] = 'l';
    path[5] = '/';
    u32 digits = 0;
    u32 value = i;
    char reversed[8]{};
    do {
      reversed[digits++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value);
    for (u32 d = 0; d < digits; ++d) {
      path[6 + d] = reversed[digits - 1 - d];
    }
    if (vfs::syscall::do_mkdir(path, 0755, {}, &table) != 0) {
      break;
    }
    ++made;
  }
  ut::expect(made > 0 && made <= vfs::Inode::MAX_CHILDREN);
  for (u32 i = 0; i < made; ++i) {
    for (u32 j = 0; j < sizeof(path); ++j) {
      path[j] = 0;
    }
    path[0] = '/';
    path[1] = 'p';
    path[2] = 'o';
    path[3] = 'o';
    path[4] = 'l';
    path[5] = '/';
    u32 digits = 0;
    u32 value = i;
    char reversed[8]{};
    do {
      reversed[digits++] = static_cast<char>('0' + value % 10);
      value /= 10;
    } while (value);
    for (u32 d = 0; d < digits; ++d) {
      path[6 + d] = reversed[digits - 1 - d];
    }
    ut::expect(vfs::syscall::do_rmdir(path, &table) == 0);
  }
  ut::expect(vfs::syscall::do_rmdir("/pool", &table) == 0);
}

namespace {
void user_buffer_contexts() {
  struct Context {
    u8 byte;
    u8 calls;
  };
  Context source{.byte = 42, .calls = 0}, destination{};
  const auto copy_in = [](void *context, void *target, u64 address, usize count) noexcept {
    auto &state = *static_cast<Context *>(context);
    ++state.calls;
    ut::expect(address == 0x1001 && count == 3);
    *static_cast<u8 *>(target) = state.byte;
    return count - 1;
  };
  const auto copy_out = [](void *context, u64 address, const void *data, usize count) noexcept {
    auto &state = *static_cast<Context *>(context);
    ++state.calls;
    ut::expect(address == 0x2002 && count == 3);
    state.byte = *static_cast<const u8 *>(data);
    return count - 1;
  };
  const auto input = vfs::InputBuffer::user(0x1000, 4, &source, copy_in);
  const auto output = vfs::OutputBuffer::user(0x2000, 5, &destination, copy_out);
  u8 bytes[3]{};
  ut::expect(input.copy_to(1, bytes, 3) == 1 && bytes[0] == 42 && bytes[1] == 0);
  ut::expect(output.copy_from(2, bytes, 3) == 1 && destination.byte == 42);
  ut::expect(input.copy_to(2, bytes, 3) == 0);
  ut::expect(output.copy_from(3, bytes, 3) == 0);
  ut::expect(!vfs::InputBuffer::user(0, 1, &source, copy_in).valid());
  ut::expect(!vfs::OutputBuffer::user(0, 1, &destination, copy_out).valid());
  ut::expect(!vfs::InputBuffer::user(~u64{0}, 1, &source, copy_in).valid());
  ut::expect(!vfs::OutputBuffer::user(~u64{0}, 1, &destination, copy_out).valid());
  ut::expect(!vfs::InputBuffer::user(1, 1, nullptr, copy_in).valid());
  ut::expect(!vfs::OutputBuffer::user(1, 1, nullptr, copy_out).valid());
  ut::expect(!vfs::InputBuffer::user(1, 1, &source, nullptr).valid());
  ut::expect(!vfs::OutputBuffer::user(1, 1, &destination, nullptr).valid());
  ut::expect(source.calls == 1 && destination.calls == 1);
}
} // namespace

void syscall_error_paths() {
  user_buffer_contexts();
  auto *table = new vfs::FdTable();
  if (!ut::expect(table != nullptr)) {
    return;
  }
  vfs::Stat status{};
  vfs::DirEntry entry{};
  u8 byte = 0;
  const auto output = vfs::OutputBuffer::kernel(&byte, sizeof(byte));
  const auto input = vfs::InputBuffer::kernel(&byte, sizeof(byte));
  const long invalid = -static_cast<long>(vfs::VfsError::InvalidArg);
  const long bad_fd = -static_cast<long>(vfs::VfsError::BadFd);
  ut::expect(!vfs::InputBuffer::user(0, 1, nullptr).valid());
  ut::expect(!vfs::InputBuffer::user(~u64{0}, 1, nullptr).valid());
  ut::expect(vfs::InputBuffer::kernel(&byte, 1).valid());
  ut::expect(vfs::InputBuffer::kernel(&byte, 1).copy_to(2, &byte, 1) == 0);
  ut::expect(vfs::InputBuffer::kernel(&byte, 1).copy_to(0, &byte, 2) == 0);
  ut::expect(vfs::InputBuffer::kernel(&byte, 1).copy_to(0, &byte, 0) == 0);
  ut::expect(!vfs::OutputBuffer::user(0, 1, nullptr).valid());
  ut::expect(!vfs::OutputBuffer::user(~u64{0}, 1, nullptr).valid());
  ut::expect(vfs::OutputBuffer::kernel(&byte, 1).valid());
  ut::expect(vfs::OutputBuffer::kernel(&byte, 1).copy_from(2, &byte, 1) == 0);
  ut::expect(vfs::OutputBuffer::kernel(&byte, 1).copy_from(0, &byte, 2) == 0);
  ut::expect(vfs::OutputBuffer::kernel(&byte, 1).copy_from(0, &byte, 0) == 0);

  auto *local = new vfs::FdTable();
  if (!ut::expect(local != nullptr)) {
    return;
  }
  local->init();
  ut::expect(local->duplicate(-1) == bad_fd);
  ut::expect(local->duplicate_to(0, -1) == bad_fd);
  ut::expect(local->duplicate_to(0, vfs::MAX_FDS) == bad_fd);
  ut::expect(local->acquire_file(-1).get() == nullptr);
  ut::expect(local->acquire_file(vfs::MAX_FDS).get() == nullptr);
  ut::expect(local->get_file(-1) == nullptr && local->get_file(vfs::MAX_FDS) == nullptr);
  ut::expect(local->descriptor_flags(-1) == bad_fd);
  ut::expect(local->set_descriptor_flags(-1, 0) == bad_fd);
  ut::expect(local->close_fd(-1) == bad_fd);
  local->close_on_exec();
  ut::expect(vfs::syscall::do_read(nullptr, 0, output) == invalid);
  ut::expect(vfs::syscall::do_read(table, 999, output) == bad_fd);
  ut::expect(vfs::syscall::do_read(table, 0, vfs::OutputBuffer::kernel(nullptr, 1)) == invalid);
  ut::expect(vfs::syscall::do_write(nullptr, 0, input) == invalid);
  ut::expect(vfs::syscall::do_write(table, 999, input) == bad_fd);
  ut::expect(vfs::syscall::do_write(table, 0, vfs::InputBuffer::kernel(nullptr, 1)) == invalid);
  ut::expect(vfs::syscall::do_lseek(nullptr, 0, 0, 0) == invalid);
  ut::expect(vfs::syscall::do_lseek(table, 999, 0, 0) == bad_fd);
  ut::expect(vfs::syscall::do_close(nullptr, 0) == invalid);
  ut::expect(vfs::syscall::do_close(table, 999) == bad_fd);
  ut::expect(vfs::syscall::do_fstat(nullptr, 0, &status) == invalid);
  ut::expect(vfs::syscall::do_fstat(table, 999, &status) == bad_fd);
  ut::expect(vfs::syscall::do_fcntl(nullptr, 0, 1, 0) == bad_fd);
  ut::expect(vfs::syscall::do_dup(nullptr, 0) == invalid);
  ut::expect(vfs::syscall::do_dup2(nullptr, 0, 1) == invalid);
  ut::expect(vfs::syscall::do_getdents(nullptr, 0, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) == bad_fd);
  ut::expect(vfs::syscall::do_getdents(table, 999, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) == bad_fd);
  ut::expect(vfs::syscall::do_stat(nullptr, &status, table) == invalid);
  ut::expect(vfs::syscall::do_stat("/missing-coverage", &status, table) == -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_rename(nullptr, "/other", table) < 0);
  ut::expect(vfs::syscall::do_rename("/fixture.bin", nullptr, table) < 0);
  ut::expect(vfs::syscall::do_rename("/fixture.bin", "/missing/x", table) ==
             -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_mkdir(nullptr, 0755, {}, table) < 0);
  ut::expect(vfs::syscall::do_rmdir(".", table) == invalid);
  ut::expect(vfs::syscall::do_rmdir("..", table) == invalid);
  ut::expect(vfs::syscall::do_unlink("/", table) == -static_cast<long>(vfs::VfsError::IsDirectory));
  ut::expect(vfs::syscall::do_rmdir("/", table) == -static_cast<long>(vfs::VfsError::Busy));
  ut::expect(vfs::syscall::do_open(nullptr, "/fixture.bin", 0, 0) == invalid);
  ut::expect(vfs::syscall::do_open(table, nullptr, 0, 0) == invalid);

  long pipefd[2] = {-1, -1};
  ut::expect(vfs::syscall::do_pipe(table, nullptr) == invalid);
  ut::expect(vfs::syscall::do_pipe(table, pipefd) == 0);
  auto *read_end = table->get_file(pipefd[0]);
  auto *write_end = table->get_file(pipefd[1]);
  if (ut::expect(read_end != nullptr && write_end != nullptr)) {
    ut::expect(read_end->f_ops->release(nullptr) == 0);
    ut::expect(write_end->f_ops->release(nullptr) == 0);
    ut::expect(read_end->f_ops->read(nullptr, output) == -static_cast<long>(vfs::VfsError::InvalidArg));
    ut::expect(write_end->f_ops->write(nullptr, input) == -static_cast<long>(vfs::VfsError::InvalidArg));
  }
  (void)vfs::syscall::do_close(table, pipefd[0]);
  (void)vfs::syscall::do_close(table, pipefd[1]);

  // File operation table gaps are reported as unsupported, not as bad fds.
  // An empty, blocking-capable pipe must not wait without a scheduler.
  {
    long empty_pipe[2] = {-1, -1};
    if (ut::expect(vfs::syscall::do_pipe(table, empty_pipe) == 0)) {
      auto *reader = table->get_file(empty_pipe[0]);
      auto *writer = table->get_file(empty_pipe[1]);
      if (ut::expect(reader != nullptr && writer != nullptr)) {
        ut::expect(reader->f_ops->write(reader, input) == -static_cast<long>(vfs::VfsError::BadFd));
        ut::expect(writer->f_ops->read(writer, output) == -static_cast<long>(vfs::VfsError::BadFd));
        ut::expect(vfs::syscall::do_fcntl(table, empty_pipe[0], 4, vfs::O_NONBLOCK) == 0);
        ut::expect(reader->f_ops->read(reader, output) == -static_cast<long>(vfs::VfsError::WouldBlock));
        auto *saved_scheduler = process::g_scheduler;
        process::g_scheduler = nullptr;
        ut::expect(vfs::syscall::do_fcntl(table, empty_pipe[0], 4, 0) == 0);
        ut::expect(reader->f_ops->read(reader, output) == -static_cast<long>(vfs::VfsError::NotSupported));
        process::g_scheduler = saved_scheduler;
      }
      (void)vfs::syscall::do_close(table, empty_pipe[0]);
      (void)vfs::syscall::do_close(table, empty_pipe[1]);
    }
  }

  const long file_fd = vfs::syscall::do_open(table, "/fixture.bin", vfs::O_RDWR, 0);
  if (ut::expect(file_fd >= 0)) {
    ut::expect(table->duplicate(file_fd, -1) == invalid);
    ut::expect(table->duplicate(file_fd, vfs::MAX_FDS) == invalid);
    auto *file = table->get_file(file_fd);
    if (ut::expect(file != nullptr)) {
      const auto *saved_ops = file->f_ops;
      auto *saved_inode = file->inode;
      const i64 saved_pos = file->pos;
      file->f_ops = nullptr;
      ut::expect(vfs::syscall::do_read(table, file_fd, output) == -static_cast<long>(vfs::VfsError::NotSupported));
      ut::expect(vfs::syscall::do_write(table, file_fd, input) == -static_cast<long>(vfs::VfsError::NotSupported));
      file->f_ops = saved_ops;
      file->inode = nullptr;
      ut::expect(vfs::syscall::do_fstat(table, file_fd, &status) == -static_cast<long>(vfs::VfsError::InvalidArg));
      ut::expect(saved_ops->read(file, output) == -static_cast<long>(vfs::VfsError::InvalidArg));
      ut::expect(saved_ops->lseek(file, 0, vfs::SeekWhence::Set) == -static_cast<long>(vfs::VfsError::InvalidArg));
      file->inode = saved_inode;
      file->pos = saved_pos;
    }
    ut::expect(vfs::syscall::do_close(table, file_fd) == 0);
  }
  const long mutable_fd =
      vfs::syscall::do_open(table, "/mutable-probe", vfs::O_CREAT | vfs::O_RDWR | vfs::O_TRUNC, 0600);
  if (ut::expect(mutable_fd >= 0)) {
    auto *mutable_file = table->get_file(mutable_fd);
    if (ut::expect(mutable_file != nullptr && mutable_file->inode != nullptr)) {
      const auto *ops = mutable_file->f_ops;
      mutable_file->pos = -1;
      ut::expect(ops->write(mutable_file, input) == -static_cast<long>(vfs::VfsError::InvalidArg));
      mutable_file->pos = 0;
      ut::expect(ops->write(mutable_file, vfs::InputBuffer::kernel(&byte, 0)) == 0);
      const u64 saved_size = mutable_file->inode->size;
      mutable_file->inode->size = 0x8000000000000000ULL;
      ut::expect(ops->lseek(mutable_file, 0, vfs::SeekWhence::End) == -static_cast<long>(vfs::VfsError::Overflow));
      mutable_file->inode->size = saved_size;
    }
    ut::expect(vfs::syscall::do_close(table, mutable_fd) == 0);
    ut::expect(vfs::syscall::do_unlink("/mutable-probe", table) == 0);
  }
  (void)vfs::devfs::console_file_ops();
  vfs::free_file(nullptr);
  vfs::g_dcache.insert(nullptr);

  // A locally owned mount table can reach its fixed capacity without touching
  // the live namespace.
  {
    vfs::MountTable mounts;
    mounts.init();
    vfs::MountLookupResult lookup{};
    ut::expect(!mounts.lookup("/", lookup));
    vfs::SuperBlock super{};
    vfs::Dentry root{};
    root.ref_count = 1;
    ut::expect(mounts.mount("/missing/child", &super, &root) == -static_cast<long>(vfs::VfsError::NotDirectory));
    for (u32 index = 0; index < vfs::MAX_MOUNTS; ++index) {
      char path[8] = "/m0";
      path[2] = static_cast<char>('0' + static_cast<char>(index));
      ut::expect(mounts.mount(path, &super, &root) == 0);
    }
    ut::expect(mounts.mount("/overflow", &super, &root) == -static_cast<long>(vfs::VfsError::NoMemory));
  }

  // A deep relative cwd overflows getcwd's fixed path buffer and fails closed.
  char long_name[vfs::MAX_NAME_LEN + 1];
  for (usize i = 0; i < vfs::MAX_NAME_LEN; ++i) {
    long_name[i] = 'x';
  }
  long_name[vfs::MAX_NAME_LEN] = 0;
  ut::expect(vfs::syscall::do_chdir(table, "/") == 0);
  for (unsigned depth = 0; depth < 6; ++depth) {
    ut::expect(vfs::syscall::do_mkdir(long_name, 0700, {}, table) == 0);
    ut::expect(vfs::syscall::do_chdir(table, long_name) == 0);
  }
  u8 cwd_buffer[vfs::MAX_PATH_LEN]{};
  ut::expect(vfs::syscall::do_getcwd(table, vfs::OutputBuffer::kernel(cwd_buffer, sizeof(cwd_buffer))) ==
             -static_cast<long>(vfs::VfsError::NameTooLong));
  ut::expect(vfs::syscall::do_chdir(table, "/") == 0);

  char oversized_path[vfs::MAX_PATH_LEN];
  for (usize i = 0; i < sizeof(oversized_path) - 1; ++i) {
    oversized_path[i] = 'y';
  }
  oversized_path[sizeof(oversized_path) - 1] = 0;
  ut::expect(vfs::syscall::do_mkdir(oversized_path, 0700, {}, table) == -static_cast<long>(vfs::VfsError::NameTooLong));
  ut::expect(vfs::syscall::do_mkdir("/fixture.bin/child", 0700, {}, table) ==
             -static_cast<long>(vfs::VfsError::NotDirectory));
  ut::expect(vfs::syscall::do_mkdir("/dev/child", 0700, {}, table) == -static_cast<long>(vfs::VfsError::NotSupported));
  ut::expect(vfs::syscall::do_rename("/dev/null", "/dev/null2", table) ==
             -static_cast<long>(vfs::VfsError::NotSupported));
  ut::expect(vfs::syscall::do_unlink("/dev/null", table) == -static_cast<long>(vfs::VfsError::NotSupported));

  // Use a root with no child mounts so only the synthetic entry follows "." and "..".
  constexpr const char *synthetic_dir = "/dev/shm";
  auto *root_dentry = vfs::resolve_path(synthetic_dir);
  if (ut::expect(root_dentry != nullptr && root_dentry->inode != nullptr)) {
    auto *root_inode = root_dentry->inode;
    const u32 saved_count = root_inode->child_count;
    auto *saved_first = root_inode->children[0];
    vfs::Dentry fake{};
    vfs::Inode fake_inode{};
    fake.name[0] = 'z';
    fake.name[1] = 0;
    fake.name_len = 1;
    fake.inode = &fake_inode;
    fake.parent = root_dentry;
    fake.ref_count = 1;
    fake_inode.type = vfs::FileType::Regular;
    fake_inode.mode = vfs::S_IFREG | 0644;
    fake_inode.nlink = 1;
    fake_inode.ino = 5;
    fake_inode.ref_count = 1;
    fake_inode.file_ops = nullptr;
    root_inode->children[0] = &fake;
    root_inode->child_count = 1;

    constexpr vfs::FileType types[] = {vfs::FileType::Regular,  vfs::FileType::Directory, vfs::FileType::CharDev,
                                       vfs::FileType::BlockDev, vfs::FileType::Fifo,      vfs::FileType::Socket,
                                       vfs::FileType::Symlink};
    constexpr u8 wire_types[] = {8, 4, 2, 6, 1, 12, 10};
    for (usize index = 0; index < sizeof(types) / sizeof(types[0]); ++index) {
      fake_inode.type = types[index];
      const long dir_fd = vfs::syscall::do_open(table, synthetic_dir, vfs::O_RDONLY, 0);
      if (!ut::expect(dir_fd >= 0)) {
        break;
      }
      ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                 sizeof(entry));
      ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                 sizeof(entry));
      ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                 sizeof(entry));
      ut::expect(entry.type == wire_types[index] && entry.name[0] == 'z');
      (void)vfs::syscall::do_close(table, dir_fd);
    }
    fake_inode.type = static_cast<vfs::FileType>(7);
    {
      const long dir_fd = vfs::syscall::do_open(table, synthetic_dir, vfs::O_RDONLY, 0);
      if (ut::expect(dir_fd >= 0)) {
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   sizeof(entry));
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   sizeof(entry));
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   -static_cast<long>(vfs::VfsError::IoError));
        (void)vfs::syscall::do_close(table, dir_fd);
      }
    }
    fake_inode.type = vfs::FileType::Regular;
    fake_inode.ino = 0x7ffffffffffffffdULL;
    {
      const long dir_fd = vfs::syscall::do_open(table, synthetic_dir, vfs::O_RDONLY, 0);
      if (ut::expect(dir_fd >= 0)) {
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   sizeof(entry));
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   sizeof(entry));
        ut::expect(vfs::syscall::do_getdents(table, dir_fd, vfs::OutputBuffer::kernel(&entry, sizeof(entry))) ==
                   -static_cast<long>(vfs::VfsError::Overflow));
        (void)vfs::syscall::do_close(table, dir_fd);
      }
    }

    static const vfs::FileOps failing_ops = {.open = +[](vfs::File *, vfs::Inode *, u32) noexcept -> long {
                                               return -static_cast<long>(vfs::VfsError::IoError);
                                             },
                                             .release = nullptr,
                                             .read = nullptr,
                                             .write = nullptr,
                                             .lseek = nullptr,
                                             .ioctl = nullptr};
    fake.ref_count = 1;
    fake_inode.ref_count = 1;
    fake_inode.ino = 9;
    fake_inode.file_ops = &failing_ops;
    ut::expect(vfs::syscall::do_open(table, "/dev/shm/z", vfs::O_RDONLY, 0) ==
               -static_cast<long>(vfs::VfsError::IoError));

    root_inode->children[0] = saved_first;
    root_inode->child_count = saved_count;
  }
  table->close_all();
  delete local;
  delete table;
}

void rename_lifecycle();
void rename_boundaries();
void access_permissions();
void working_directory_lifecycle();
void directory_capacity();

void ramfs_errors() {
  vfs::FdTable table;
  const auto files = vfs::file_pool_usage();
  constexpr usize page = moss::kernel::PAGE_SIZE;
  constexpr usize archive_size = 65536;
  constexpr long invalid = -static_cast<long>(vfs::VfsError::InvalidArg);
  vfs::ramfs::PrivateView view{};
  const long archive = vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_RDONLY, 0);
  if (ut::expect(archive >= 0)) {
    ut::expect(vfs::syscall::do_lseek(&table, archive, 17, 0) == 17);
    auto *entry = table.get_file(archive);
    if (ut::expect(entry && entry->inode)) {
      // Keep the immutable regular inode and change only this description's operations.
      const auto *ops = entry->f_ops;
      entry->f_ops = &vfs::devfs::console_file_ops();
      ut::expect(vfs::ramfs::map_private(&table, archive, 0, page, view) ==
                 -static_cast<long>(vfs::VfsError::NoDevice));
      entry->f_ops = ops;
      ut::expect(vfs::ramfs::map_private(&table, archive, 1, page, view) == invalid);
      ut::expect(vfs::ramfs::map_private(&table, archive, 0, 0, view) == invalid);
      ut::expect(vfs::ramfs::map_private(&table, archive, 0, page + 1, view) == invalid);
      ut::expect(vfs::ramfs::map_private(&table, archive, page, archive_size, view) == 0);
      ut::expect(!view.owner && view.data == entry->inode->data + page && view.size == archive_size - page);
      ut::expect(vfs::ramfs::map_private(&table, archive, archive_size, page, view) == 0);
      ut::expect(!view.owner && view.data == nullptr && view.size == 0);
      ut::expect(vfs::ramfs::map_private(&table, archive, 0, archive_size, view) == 0);
      ut::expect(!view.owner && view.data == entry->inode->data && view.size == archive_size);
      ut::expect(entry->pos == 17 && entry->ref_count == 1);
    }
    ut::expect(table.close_fd(archive) == 0);
    ut::expect(view.data && view.size == archive_size && view.data[view.size - 1] == 255);
    ut::expect(vfs::ramfs::map_private(&table, archive, 0, page, view) == -static_cast<long>(vfs::VfsError::BadFd));
  }
  const long writer = vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_WRONLY, 0);
  if (ut::expect(writer >= 0)) {
    ut::expect(vfs::ramfs::map_private(&table, writer, 0, page, view) == -static_cast<long>(vfs::VfsError::PermDenied));
    ut::expect(vfs::ramfs::map_private(&table, writer, archive_size, page, view) ==
               -static_cast<long>(vfs::VfsError::PermDenied));
    ut::expect(table.close_fd(writer) == 0);
  }
  ut::expect(vfs::syscall::do_open(&table, "/fixture.bin", vfs::O_WRONLY | vfs::O_TRUNC, 0) ==
             -static_cast<long>(vfs::VfsError::PermDenied));
  const long file = vfs::syscall::do_open(&table, "/mutable", vfs::O_CREAT | vfs::O_RDWR, 0644);
  if (ut::expect(file >= 0)) {
    ut::expect(vfs::ramfs::map_private(&table, file, 0, page, view) == 0);
    ut::expect(!view.owner && view.data == nullptr && view.size == 0);
    auto *entry = table.get_file(file);
    if (ut::expect(entry != nullptr)) {
      entry->pos = 0x7fffffffffffffffLL;
      ut::expect(vfs::syscall::do_lseek(&table, file, 1, 1) == -static_cast<long>(vfs::VfsError::Overflow));
      entry->pos = 0;
      entry->inode->size = 0x7fffffffffffffffULL;
      ut::expect(vfs::syscall::do_lseek(&table, file, 1, 2) == -static_cast<long>(vfs::VfsError::Overflow));
      entry->inode->size = 0;
    }
    // Straddle a page boundary so the two snapshots each include only one of the written bytes.
    constexpr long position = 2 * page - 1;
    ut::expect(vfs::syscall::do_lseek(&table, file, position, 0) == position);
    ut::expect(vfs::syscall::do_write(&table, file, vfs::InputBuffer::kernel("xy", 2)) == 2);
    ut::expect(vfs::ramfs::map_private(&table, file, 2 * page, 2 * page, view) == 0);
    ut::expect(view.owner && view.owner->size == 1 && view.owner->data == view.data);
    ut::expect(view.size == 1 && view.data && view.data[0] == 'y');
    ut::expect(vfs::ramfs::map_private(&table, file, 3 * page, page, view) == 0);
    ut::expect(!view.owner && view.data == nullptr && view.size == 0);
    ut::expect(vfs::ramfs::map_private(&table, file, page, page, view) == 0);
    ut::expect(vfs::syscall::do_ftruncate(&table, file, 0) == 0);
    ut::expect(view.owner && view.owner->size == page && view.owner->data == view.data && view.size == page &&
               view.data && view.data[page - 1] == 'x');
    ut::expect(vfs::syscall::do_close(&table, file) == 0);
  }
  ut::expect(vfs::syscall::do_open(&table, "/dev/missing", vfs::O_RDONLY, 0) ==
             -static_cast<long>(vfs::VfsError::NoEntry));
  vfs::Stat status{};
  ut::expect(vfs::syscall::do_stat("/dev/missing", &status, nullptr) == -static_cast<long>(vfs::VfsError::NoEntry));
  ut::expect(vfs::syscall::do_access(&table, "/dev/zero", 8, {}) == -static_cast<long>(vfs::VfsError::InvalidArg));
  table.close_all();
  ut::expect(vfs::file_pool_usage() == files);
}

static void pipe_copyout_oom(vfs::FdTable &table, long first_fd) {
  auto created = process::user_space::create_user_address_space();
  if (!ut::expect(created.has_value())) {
    return;
  }
  auto &space = **created;
  constexpr auto base = process::user_layout::MMAP_BASE;
  constexpr auto address = base + page_size - sizeof(long);
  constexpr auto flags = process::vma_flags::READ | process::vma_flags::WRITE | process::vma_flags::DEMAND_ZERO;
  long ends[2] = {-1, -1};
  // Both words are writable, but only the first is resident when the allocator runs dry.
  if (!ut::expect(space.add_vma(base, base + 2 * page_size, flags, process::VmaType::MMAP)) ||
      !ut::expect(space.copy_to_user(address, ends, sizeof(long)) == 0)) {
    return;
  }
  const auto copy_out = [](void *context, u64 dst, const void *src, usize size) noexcept {
    return static_cast<process::AddressSpace *>(context)->copy_to_user(dst, src, size);
  };
  const auto output = vfs::OutputBuffer::user(address, sizeof(ends), &space, copy_out);
  const auto before = vfs::pool_usage();
  PagePressure pressure;
  if (!ut::expect(pressure.acquire(1))) {
    return;
  }
  const auto check_rollback = [&](VirtAddr dst, auto &first) {
    ut::expect(space.copy_from_user(&first, dst, sizeof(first)) == 0 && first == first_fd);
    const auto *second = mm::PageTableManager::get_user_pte(space.pgd_phys, base + page_size);
    ut::expect(second && second->raw == 0);
    ut::expect(!table.get_file(first_fd) && !table.get_file(first_fd + 1) && vfs::pool_usage() == before);
  };
  constexpr long fault = -static_cast<long>(vfs::VfsError::BadAddress);
  ut::expect(vfs::syscall::do_pipe(&table, output) == fault);
  check_rollback(address, ends[0]);

  constexpr auto address32 = base + page_size - sizeof(int);
  constexpr long pipe_flags = vfs::O_NONBLOCK | vfs::O_CLOEXEC;
  int fds[2] = {-1, -1};
  const auto output32 = vfs::OutputBuffer::user(address32, sizeof(fds), &space, copy_out);
  ut::expect(space.copy_to_user(address32, fds, sizeof(int)) == 0);
  ut::expect(vfs::syscall::do_pipe2(&table, output32, pipe_flags) == fault);
  check_rollback(address32, fds[0]);

  // Retry with just the missing page, the last inode and the last PipeState.
  pressure.give_one();
  ut::expect(vfs::syscall::do_pipe(&table, output) == 0);
  ut::expect(space.copy_from_user(ends, address, sizeof(ends)) == 0 && ends[0] == first_fd && ends[1] == first_fd + 1);
  ut::expect(table.close_fd(first_fd) == 0);
  ut::expect(table.close_fd(first_fd + 1) == 0);

  // Neither int may come from the overlapping native-long result.
  fds[0] = -1;
  ut::expect(space.copy_to_user(address32, fds, sizeof(fds)) == 0);
  ut::expect(vfs::syscall::do_pipe2(&table, output32, pipe_flags) == 0);
  ut::expect(space.copy_from_user(fds, address32, sizeof(fds)) == 0 && fds[0] == first_fd && fds[1] == first_fd + 1);
  ut::expect(table.descriptor_flags(fds[0]) == 1 && table.descriptor_flags(fds[1]) == 1);
  ut::expect(vfs::syscall::do_fcntl(&table, fds[0], 3) == (vfs::O_RDONLY | vfs::O_NONBLOCK));
  ut::expect(vfs::syscall::do_fcntl(&table, fds[1], 3) == (vfs::O_WRONLY | vfs::O_NONBLOCK));
}

void pool_exhaustion() {
  const auto baseline = vfs::pool_usage();
  vfs::FdTable table;
  // PoolUsage omits PipeState. Keep all but the last slot busy across inode exhaustion.
  constexpr long pipe_capacity = 64;
  constexpr long last_pair = 2 * (pipe_capacity - 1);
  for (long fd = 0; fd <= last_pair; fd += 2) {
    long ends[2] = {-1, -1};
    if (!ut::expect(vfs::syscall::do_pipe(&table, ends) == 0 && ends[0] == fd && ends[1] == fd + 1)) {
      table.close_all();
      return;
    }
  }
  const auto full = vfs::pool_usage();
  ut::expect(full.inodes == baseline.inodes + pipe_capacity && full.files == baseline.files + 2 * pipe_capacity);
  // Pool counts alone cannot detect a rollback that resets an existing pipe.
  ut::expect(vfs::syscall::do_fcntl(&table, 0, 4, vfs::O_NONBLOCK) == 0);
  ut::expect(vfs::syscall::do_write(&table, 1, vfs::InputBuffer::kernel("x", 1)) == 1);
  expect_pipe_no_memory(table, last_pair + 2);
  ut::expect(table.close_fd(last_pair + 1) == 0);
  expect_pipe_no_memory(table, last_pair + 1);
  ut::expect(table.close_fd(last_pair) == 0);

  char long_name[vfs::MAX_NAME_LEN + 2]{};
  for (usize i = 0; i < vfs::MAX_NAME_LEN + 1; ++i) {
    long_name[i] = 'x';
  }
  auto **held = new vfs::Dentry *[vfs::DentryCache::CACHE_SIZE] {};
  u32 dentries = 0;
  {
    containers::LockGuard<containers::IrqSpinLock> guard(vfs::namespace_lock);
    ut::expect(vfs::alloc_dentry(long_name, vfs::MAX_NAME_LEN + 1, nullptr, nullptr) == nullptr);
    while (dentries < vfs::DentryCache::CACHE_SIZE &&
           (held[dentries] = vfs::alloc_dentry("d", 1, nullptr, nullptr)) != nullptr) {
      ++dentries;
    }
  }
  ut::expect(dentries > 0);
  const auto before = vfs::pool_usage();
  ut::expect(vfs::syscall::do_mkdir("/pool-full", 0755, {}, &table) == -static_cast<long>(vfs::VfsError::NoMemory));
  ut::expect(vfs::pool_usage() == before);

  // Give each allocated inode a dentry owner so final release returns both slots.
  u32 inodes = 0;
  {
    containers::LockGuard<containers::IrqSpinLock> guard(vfs::namespace_lock);
    while (inodes < dentries && (held[inodes]->inode = vfs::alloc_inode()) != nullptr) {
      ++inodes;
    }
  }
  auto release_to = [&](u32 keep) {
    containers::LockGuard<containers::IrqSpinLock> guard(vfs::namespace_lock);
    while (dentries > keep) {
      auto *entry = held[--dentries];
      vfs::g_dcache.remove(entry);
      vfs::release_dentry(entry);
    }
  };
  if (ut::expect(inodes > 0 && inodes < dentries)) {
    release_to(inodes); // Only the inode pool is full.
    expect_pipe_no_memory(table, last_pair);
    release_to(inodes - 1);
    const auto pages = mm::PageFrameAllocator::get_memory_stats().free_pages;
    const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
    pipe_copyout_oom(table, last_pair);
    ut::expect(mm::PageFrameAllocator::get_memory_stats().free_pages == pages &&
               mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  }
  release_to(0);
  delete[] held;
  ut::expect(vfs::pool_usage() == full);
  char byte = 0;
  ut::expect(vfs::syscall::do_read(&table, 0, vfs::OutputBuffer::kernel(&byte, 1)) == 1 && byte == 'x');
  table.close_all();
  ut::expect(vfs::pool_usage() == baseline);
}

void register_vfs_cases() {
  ut::register_suite("vfs", [] {
    ut::register_test("read_position_eof", file_read);
    ut::register_test("errors_readonly", file_errors);
    ut::register_test("console_write_irqs", console_write_irqs);
    ut::register_test("fd_boundaries", fd_boundaries);
    ut::register_test("pipe_reuse", pipe_reuse);
    ut::register_test("pipe_fd_rollback", pipe_fd_rollback);
    ut::register_test("pipe_edges", pipe_edges);
    ut::register_test("devfs_edges", devfs_edges);
    ut::register_test("directory_capacity", directory_capacity);
    ut::register_test("writable_lifecycle", writable_lifecycle);
    ut::register_test("rename_lifecycle", rename_lifecycle);
    ut::register_test("rename_boundaries", rename_boundaries);
    ut::register_test("access_permissions", access_permissions);
    ut::register_test("working_directory_lifecycle", working_directory_lifecycle);
    ut::register_test("syscall_edges", syscall_edges);
    ut::register_test("syscall_error_paths", syscall_error_paths);
    ut::register_test("ramfs_errors", ramfs_errors);
    ut::register_test("pool_exhaustion", pool_exhaustion);
  });
}
} // namespace moss::test::validation
