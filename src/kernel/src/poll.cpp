module moss.kernel;

import moss.abi;
import moss.vfs;

namespace moss::kernel::syscall::handlers {
namespace {
constexpr u64 ns_per_ms = 1'000'000;
atomic<u64> changes{0};
[[clang::no_destroy]] containers::WaitQueue waiters;

// A notification racing the scan either changes the generation before registration
// or sees the registered sleeper. Never hold the wait queue lock while probing a file.
long wait_for_change(u64 observed, bool watch_files, u64 expiry) noexcept {
  const bool restore_irqs = arch::interrupts_enabled();
  arch::disable_interrupts();
  void *thread = moss::abi::bridge::moss_prepare_io_wait();
  long error = 0;
  if (thread) {
    const bool registered = watch_files && waiters.try_add_waiter(thread);
    timer::HrTimer timeout;
    timeout.init(timer::TimerMode::OneShot, moss::abi::bridge::moss_wake_io_waiter, thread);
    if (watch_files && !registered) {
      error = -errc::ENOMEM;
    } else if (expiry) {
      auto armed = timeout.start(expiry);
      if (!armed) {
        error = armed.error() == ErrorCode::ResourceExhausted ? -errc::ENOMEM : -errc::EINVAL;
      }
    }
    if (error || (registered && changes.load(memory_order_acquire) != observed)) {
      moss::abi::bridge::moss_wake_io_waiter(thread);
    }
    moss::abi::bridge::moss_commit_io_wait();
    if (registered) {
      waiters.remove_waiter(thread);
    }
    if (expiry) {
      timeout.cancel_sync();
    }
  } else {
    error = -errc::ESRCH;
  }
  if (restore_irqs) {
    arch::enable_interrupts();
  }
  return error;
}
} // namespace

extern "C" void moss_poll_notify() noexcept {
  changes.fetch_add(1, memory_order_release);
  waiters.for_each_waiter(moss::abi::bridge::moss_wake_io_waiter);
}

long sys_poll(long fds_addr, long count, long timeout_ms, long /*unused*/, long /*unused*/, long /*unused*/) noexcept {
  if (static_cast<i32>(timeout_ms) != timeout_ms) {
    return -errc::EINVAL;
  }
  return sys_ppoll(fds_addr, count, timeout_ms < 0 ? -1 : timeout_ms * static_cast<long>(ns_per_ms), 0, 0, 0);
}

long sys_ppoll(long fds_addr, long count, long timeout_ns, long mask_addr, long flags, long /*unused*/) noexcept {
  if (count < 0 || count > vfs::MAX_FDS || timeout_ns < -1 || (flags != 0 && flags != moss::abi::MOSS_PPOLL_SELECT)) {
    return -errc::EINVAL;
  }
  auto caller = process::current_process();
  if (!caller) {
    return -errc::ESRCH;
  }
  auto space = caller->address_space();
  const auto address = static_cast<VirtAddr>(fds_addr);
  const auto size = static_cast<usize>(count);
  const auto bytes = size * sizeof(moss::abi::PollFd);
  moss::abi::PollFd records[vfs::MAX_FDS];
  if (size && (!space || !space->allows_user_access(address, bytes, process::vma_flags::WRITE) ||
               space->copy_from_user(records, address, bytes) != 0)) {
    return -errc::EFAULT;
  }
  auto &clock = timer::TimerSubsystem::instance();
  const u64 start = clock.now_ns();
  const u64 deadline = timeout_ns > 0 ? start + static_cast<u64>(timeout_ns) : 0;
  if (timeout_ns > 0 && deadline < start) {
    return -errc::EINVAL;
  }
  auto *thread = process::current_thread();
  u64 previous = 0;
  if (mask_addr) {
    u64 mask = 0;
    if (!space || space->copy_from_user(&mask, static_cast<VirtAddr>(mask_addr), sizeof(mask)) != 0) {
      return -errc::EFAULT;
    }
    previous = thread->signal_mask.exchange(mask & ~process::sig::UNCATCHABLE_MASK);
  }
  long result = 0;
  for (;;) {
    const u64 observed = changes.load(memory_order_acquire);
    long ready = 0;
    bool periodic = false;
    bool watch_files = false;
    for (usize index = 0; index < size; ++index) {
      auto &record = records[index];
      watch_files |= record.fd >= 0;
      record.revents = static_cast<i16>(
          vfs::syscall::do_poll(caller->fd_table(), record.fd, static_cast<u16>(record.events), periodic));
      if (flags == moss::abi::MOSS_PPOLL_SELECT) {
        using enum moss::abi::PollEvent;
        if (record.revents & MOSS_POLLHUP) {
          record.revents |= MOSS_POLLIN;
        }
        if (record.revents & MOSS_POLLERR) {
          record.revents |= MOSS_POLLIN | MOSS_POLLOUT;
        }
        record.revents &= (record.events & (MOSS_POLLIN | MOSS_POLLOUT | MOSS_POLLPRI)) | MOSS_POLLNVAL;
      }
      ready += record.revents != 0;
    }
    const u64 now = clock.now_ns();
    if (ready || timeout_ns == 0 || (deadline && now >= deadline)) {
      result = ready;
      break;
    }
    if (moss::abi::bridge::moss_io_wait_interrupted()) {
      result = -errc::EINTR;
      break;
    }
    // The RV64 UART has no receive interrupt. Bound only that device's recheck interval.
    constexpr u64 uart_interval = 10 * ns_per_ms;
    const u64 expiry = periodic && (!deadline || deadline - now > uart_interval) ? now + uart_interval : deadline;
    if (auto error = wait_for_change(observed, watch_files, expiry)) {
      result = error;
      break;
    }
  }
  if (mask_addr) {
    if (result == -errc::EINTR) {
      // Select the pending handler under the temporary mask, then restore on sigreturn.
      thread->interrupted_wait_mask = previous;
    } else {
      thread->signal_mask = previous;
    }
  }
  if (result < 0) {
    return result;
  }
  for (usize index = 0; index < size; ++index) {
    const auto output = address + index * sizeof(records[0]) + __builtin_offsetof(moss::abi::PollFd, revents);
    if (space->copy_to_user(output, &records[index].revents, sizeof(records[index].revents)) != 0) {
      return -errc::EFAULT;
    }
  }
  return result;
}
} // namespace moss::kernel::syscall::handlers
