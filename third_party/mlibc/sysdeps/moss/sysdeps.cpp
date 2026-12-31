#include <bit>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <mlibc/all-sysdeps.hpp>
#include <mlibc/arch-defs.hpp>
#include <mlibc/tcb.hpp>
#include <poll.h>
#include <stddef.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define MOSS_SYSCALL_RAW_ONLY
#include <moss-process-protocol.h>
#include <moss/monitor.h>
#include <moss/poll.h>
#include <moss/terminal.h>
#include <moss-syscall.h>

namespace {
int error(long result) { return result < 0 ? static_cast<int>(-result) : 0; }

// The child's attach is idempotent for the same domain, but service scope
// publication can race fork under load. Retry briefly before declaring the
// permanent fork failure that exit 127 represents.
constexpr unsigned long fork_attach_retry_ns = 10000000UL;
enum { FORK_ATTACH_RETRIES = 100 };

unsigned long forked_session = 0;
// Compatibility PIDs are stable for an image lifetime. Fork publishes the
// reserved child identity before returning; exec starts with a fresh cache.
// Atomic access allows concurrent getpid calls without a libc lock after fork.
unsigned long cached_pid = 0;

unsigned long process_session() {
  if (forked_session)
    return forked_session;
  int saved_errno = errno;
  unsigned long session = getauxval(MOSS_AT_STARTUP_CAP);
  errno = saved_errno;
  return session;
}

long process_call(unsigned long session, const moss_ipc_message &request,
                  moss_ipc_message &response) {
  // Keep a lost process service from hanging a managed libc call indefinitely.
  constexpr unsigned long timeout_ns = MOSS_PROCESS_RESERVATION_TIMEOUT_NS;
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC,
               reinterpret_cast<long>(&now)) != 0 ||
      now > LONG_MAX - timeout_ns)
    return -EIO;
  return syscall6(SYS_IPC_CALL, session, reinterpret_cast<long>(&request),
                  reinterpret_cast<long>(&response), now + timeout_ns, 0, 0);
}

bool no_capability(moss_ipc_message &response) {
  if (response.capability) {
    syscall1(SYS_CAP_CLOSE, response.capability);
    return false;
  }
  return !response.rights;
}

int process_status_error(unsigned char status) {
  switch (status) {
  case MOSS_PROCESS_OK:
    return 0;
  case MOSS_PROCESS_NO_ENTRY:
    return ESRCH;
  case MOSS_PROCESS_BAD_DESCRIPTOR:
    return EBADF;
  case MOSS_PROCESS_NOT_FOUND:
    return ENOENT;
  case MOSS_PROCESS_TOO_MANY_FILES:
    return EMFILE;
  case MOSS_PROCESS_NO_SPACE:
    return ENOSPC;
  case MOSS_PROCESS_EXISTS:
    return EEXIST;
  case MOSS_PROCESS_READ_ONLY:
    return EROFS;
  case MOSS_PROCESS_BAD_REQUEST:
    return EINVAL;
  case MOSS_PROCESS_DENIED:
    return EPERM;
  case MOSS_PROCESS_CHILD_EXECUTED:
    return EACCES;
  case MOSS_PROCESS_RUNNING:
    return EAGAIN;
  case MOSS_PROCESS_BUSY:
    return EBUSY;
  default:
    return EIO;
  }
}

int process_group_ids(unsigned long session, pid_t pid, pid_t &group,
                      pid_t &sid) {
  if (pid < 0)
    return EINVAL;
  moss_ipc_message request{};
  request.size = MOSS_PROCESS_REPLY_VALUE_BYTES;
  request.payload[0] = MOSS_PROCESS_GET_GROUP;
  moss_process_put_u64(request.payload + 1, static_cast<unsigned long>(pid));
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result < 0)
    return error(result);
  if (result == 1)
    return response.payload[0] == MOSS_PROCESS_OK
               ? EIO
               : process_status_error(response.payload[0]);
  if (result != MOSS_PROCESS_REPLY_GROUP_BYTES ||
      response.payload[0] != MOSS_PROCESS_OK)
    return EIO;
  unsigned long group_id = moss_process_get_u64(response.payload + 1);
  unsigned long session_id = moss_process_get_u64(response.payload + 9);
  if (!group_id || !session_id || group_id > INT_MAX || session_id > INT_MAX)
    return EOVERFLOW;
  group = static_cast<pid_t>(group_id);
  sid = static_cast<pid_t>(session_id);
  return 0;
}

int process_identity(unsigned long session, unsigned long &id,
                     unsigned long &parent) {
  moss_ipc_message request{};
  request.size = 1;
  request.payload[0] = MOSS_PROCESS_IDENTITY;
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response) || result != MOSS_PROCESS_REPLY_IDENTITY_BYTES ||
      response.payload[0] != MOSS_PROCESS_OK)
    return result < 0 ? error(result) : EIO;
  id = moss_process_get_u64(response.payload + 1);
  parent = moss_process_get_u64(response.payload + 9);
  if (!id)
    return EIO;
  return id <= INT_MAX && parent <= INT_MAX ? 0 : EOVERFLOW;
}

int process_child_request(unsigned long session, unsigned char operation,
                           unsigned long child_id, unsigned long domain) {
  moss_ipc_message request{};
  request.size = MOSS_PROCESS_REPLY_VALUE_BYTES;
  request.capability = domain;
  request.rights = domain ? MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT |
                                MOSS_CAP_DOMAIN_SIGNAL
                          : 0;
  request.payload[0] = operation;
  moss_process_put_u64(request.payload + 1, child_id);
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result != 1)
    return result < 0 ? error(result) : EIO;
  return process_status_error(response.payload[0]);
}

// Parent and child can submit the same idempotent attachment concurrently.
// A full IPC queue rejects the request before delivery. Keep both handles
// alive while retrying, without creating another child or reservation.
int attach_child(unsigned long session, unsigned long id, unsigned long domain) {
  for (unsigned int attempt = 0; ; ++attempt) {
    long handle = domain ? static_cast<long>(domain) : syscall0(SYS_DOMAIN_SELF);
    int result = handle > 0 ? process_child_request(session, MOSS_PROCESS_ATTACH_CHILD, id, handle)
                            : handle < 0 ? error(handle) : EIO;
    if (!domain && handle > 0)
      syscall1(SYS_CAP_CLOSE, handle);
    if (!result || (domain && result != EAGAIN) || attempt + 1 == FORK_ATTACH_RETRIES)
      return result;
    unsigned long delay = fork_attach_retry_ns;
    nanosleep_ns(&delay);
  }
}

// The pinned mlibc ABI uses bit signo-1 in a 128-byte set. Moss uses bit
// signo in one word and only implements signals 1..31 (including sigfillset).
unsigned long moss_signal_mask(const sigset_t &set) { return (set.__sig[0] & 0x7fffffffUL) << 1; }
void libc_signal_mask(unsigned long mask, sigset_t &set) {
  memset(&set, 0, sizeof(set));
  set.__sig[0] = (mask & 0xfffffffeUL) >> 1;
}

struct MossSigaction {
  unsigned long handler, mask, flags;
};

// Native action bits differ from mlibc's public signal.h encoding.
constexpr unsigned long moss_sa_onstack = 0x1;
constexpr unsigned long moss_sa_restart = 0x2;
constexpr unsigned long moss_sa_nocldstop = 0x8;
constexpr unsigned long moss_sa_nocldwait = 0x10;

// Native vfs::Stat layout, not the mlibc public struct stat.
struct MossStat {
  uint64_t ino;
  uint32_t mode, nlink;
  uint64_t size;
  uint32_t rdev, uid, gid, reserved;
  uint64_t dev;
  uint64_t atime_ns, mtime_ns, ctime_ns;
};
static_assert(sizeof(MossStat) == 72);

// ADR-0075: wall-clock nanoseconds, with two reserved values for utimens.
constexpr long moss_realtime_clock = 2;
constexpr unsigned long moss_utime_now = ~0UL, moss_utime_omit = ~0UL - 1;

timespec moss_timespec(uint64_t ns) {
  return {static_cast<time_t>(ns / 1000000000), static_cast<long>(ns % 1000000000)};
}

int moss_time(const timespec &time, unsigned long &ns) {
  if (time.tv_nsec == UTIME_NOW || time.tv_nsec == UTIME_OMIT) {
    ns = time.tv_nsec == UTIME_NOW ? moss_utime_now : moss_utime_omit;
    return 0;
  }
  // Native times count unsigned nanoseconds and reserve the two values above.
  if (time.tv_sec < 0 || time.tv_nsec < 0 || time.tv_nsec >= 1000000000 ||
      static_cast<unsigned long>(time.tv_sec) >= (moss_utime_omit - 999999999) / 1000000000)
    return EINVAL;
  ns = static_cast<unsigned long>(time.tv_sec) * 1000000000 + static_cast<unsigned long>(time.tv_nsec);
  return 0;
}
} // namespace

extern "C" int moss_monitor_process(uint64_t cursor, uint64_t ceiling, int exact, moss_process_info *info) {
  if (!info)
    return EFAULT;
  unsigned long session = process_session();
  if (!session)
    return ENOTSUP;
  moss_ipc_message request{};
  request.size = MOSS_PROCESS_MONITOR_REQUEST_BYTES;
  request.payload[0] = exact ? MOSS_PROCESS_MONITOR_GET : MOSS_PROCESS_MONITOR_NEXT;
  moss_process_put_u64(request.payload + 1, cursor);
  moss_process_put_u64(request.payload + 1 + sizeof(uint64_t), ceiling);
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result < 0)
    return error(result);
  if (result == 1 && response.payload[0] != MOSS_PROCESS_OK)
    return process_status_error(response.payload[0]);
  if (result != 1 + sizeof(*info) || response.payload[0] != MOSS_PROCESS_OK)
    return EIO;
  memcpy(info, response.payload + 1, sizeof(*info));
  // Treat malformed/stale replies as errors, never an endless cursor loop.
  if (!info->pid || info->pid > INT_MAX || info->pid > info->ceiling ||
      (exact ? info->pid != cursor : info->pid <= cursor) || (ceiling && info->ceiling != ceiling) ||
      !memchr(info->domain.name, 0, sizeof(info->domain.name)) ||
      !memchr(info->domain.command, 0, sizeof(info->domain.command)))
    return EIO;
  return 0;
}

extern "C" int moss_monitor_key(unsigned timeout_ms) {
  unsigned long now = 0;
  long result = syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, reinterpret_cast<long>(&now));
  if (result < 0) {
    errno = error(result);
    return -1;
  }
  const unsigned long deadline = now + static_cast<unsigned long>(timeout_ms) * 1000000; // ms -> ns.
  for (;;) {
    result = syscall3(SYS_IOCTL, 0, MOSS_IOCTL_TRY_GETC, 0);
    if (result >= 0)
      return static_cast<int>(result);
    if (result != -EAGAIN || now >= deadline) {
      errno = error(result);
      return -1;
    }
    // Another reader may consume the byte before TRY_GETC. Keep the original deadline.
    const unsigned long remaining = (deadline - now + 999999) / 1000000;
    struct pollfd input = {0, POLLIN, 0};
    result = syscall3(SYS_POLL, reinterpret_cast<long>(&input), 1, remaining > INT_MAX ? INT_MAX : remaining);
    if (result >= 0)
      result = syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, reinterpret_cast<long>(&now));
    if (result < 0) {
      errno = error(result);
      return -1;
    }
  }
}

extern "C" int moss_monitor_system(moss_system_info *info) {
  return info ? error(syscall2(SYS_SYSTEM_INFO, reinterpret_cast<long>(info), sizeof(*info))) : EFAULT;
}

extern "C" int __moss_process_after_exec() {
	unsigned long session = process_session();
	if (!session)
		return 1;
	moss_ipc_message request{};
	request.size = 1;
	request.payload[0] = MOSS_PROCESS_FD_EXEC;
	moss_ipc_message response{};
	long result = process_call(session, request, response);
	return no_capability(response) && result == 1 && response.payload[0] == MOSS_PROCESS_OK;
}

namespace mlibc {
void Sysdeps<Exit>::operator()(int status) {
  syscall1(SYS_EXIT, status);
  __builtin_trap();
}
void Sysdeps<LibcLog>::operator()(const char *message) {
  syscall3(SYS_WRITE, 2, reinterpret_cast<long>(message), strlen(message));
  syscall3(SYS_WRITE, 2, reinterpret_cast<long>("\n"), 1);
}
void Sysdeps<LibcPanic>::operator()() {
  sysdep<LibcLog>("mlibc: fatal runtime error");
  sysdep<Exit>(127);
}
int Sysdeps<Write>::operator()(int fd, const void *buffer, size_t size, ssize_t *written) {
  long result = syscall3(SYS_WRITE, fd, reinterpret_cast<long>(buffer), size);
  if (result >= 0)
    *written = result;
  return error(result);
}
int Sysdeps<Read>::operator()(int fd, void *buffer, size_t size, ssize_t *read) {
  long result = syscall3(SYS_READ, fd, reinterpret_cast<long>(buffer), size);
  if (result >= 0)
    *read = result;
  return error(result);
}
int Sysdeps<Pread>::operator()(int fd, void *buffer, size_t size, off_t offset, ssize_t *read) {
  static_assert(SYS_PREAD == 192);
  long result = syscall6(SYS_PREAD, fd, reinterpret_cast<long>(buffer), size, offset, 0, 0);
  if (result >= 0)
    *read = result;
  return error(result);
}
int Sysdeps<Pwrite>::operator()(int fd, const void *buffer, size_t size, off_t offset, ssize_t *written) {
  static_assert(SYS_PWRITE == 193);
  long result = syscall6(SYS_PWRITE, fd, reinterpret_cast<long>(buffer), size, offset, 0, 0);
  if (result >= 0)
    *written = result;
  return error(result);
}
int Sysdeps<Open>::operator()(const char *path, int flags, mode_t mode, int *fd) {
  static_assert(O_CREAT == 0x40 && O_EXCL == 0x80 && O_TRUNC == 0x200 && O_APPEND == 0x400 && O_CLOEXEC == 0x80000);
  constexpr auto moss_flags = [](int bits) {
    // Each architecture encodes O_NOFOLLOW differently; Moss uses one native bit (ADR-0076).
    constexpr int native_nofollow = 0x20000;
    const int nofollow = bits & O_NOFOLLOW ? native_nofollow : 0;
    bits &= ~O_NOFOLLOW;
    if (bits & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND | O_NONBLOCK | O_CLOEXEC))
      return -ENOSYS;
    // mlibc includes O_PATH in O_ACCMODE. Preserve VFS's invalid-mode check before EOPNOTSUPP.
    if (bits & O_PATH)
      return (bits & O_ACCMODE) == O_ACCMODE ? -EINVAL : -EOPNOTSUPP;
    return bits | nofollow;
  };
  constexpr int shm_create = O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NONBLOCK;
  static_assert(moss_flags(shm_create | O_NOFOLLOW) == (shm_create | 0x20000));
  static_assert(moss_flags(O_NOFOLLOW | O_DIRECTORY) == -ENOSYS);
  static_assert(moss_flags(O_PATH) == -EOPNOTSUPP && moss_flags(O_ACCMODE) == -EINVAL);
  flags = moss_flags(flags);
  if (flags < 0)
    return -flags;
  long result = syscall3(SYS_OPEN, reinterpret_cast<long>(path), flags, mode);
  if (result >= 0)
    *fd = result;
  return error(result);
}
int Sysdeps<Close>::operator()(int fd) { return error(syscall1(SYS_CLOSE, fd)); }
int Sysdeps<Access>::operator()(const char *path, int mode) {
  return error(syscall2(SYS_ACCESS, reinterpret_cast<long>(path), mode));
}
int Sysdeps<Faccessat>::operator()(int dirfd, const char *path, int mode, int flags) {
  if (flags || (dirfd != AT_FDCWD && (!path || *path != '/')))
    return ENOSYS;
  return Sysdeps<Access>{}(path, mode);
}
int Sysdeps<Chmod>::operator()(const char *path, mode_t mode) {
  return error(syscall2(SYS_CHMOD, reinterpret_cast<long>(path), mode));
}
int Sysdeps<Fchmod>::operator()(int fd, mode_t mode) { return error(syscall2(SYS_FCHMOD, fd, mode)); }
int Sysdeps<Fchmodat>::operator()(int dirfd, const char *path, mode_t mode, int flags) {
  // Like Linux without fchmodat2, refuse to change a mode without following a link.
  if (flags & AT_SYMLINK_NOFOLLOW)
    return ENOTSUP;
  if (flags)
    return EINVAL;
  if (dirfd != AT_FDCWD && (!path || *path != '/'))
    return ENOSYS;
  return Sysdeps<Chmod>{}(path, mode);
}
int Sysdeps<Fchownat>::operator()(int dirfd, const char *path, uid_t owner, gid_t group, int flags) {
  if (flags & ~(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW))
    return EINVAL;
  if ((flags & AT_EMPTY_PATH) && path && !*path)
    return error(syscall3(SYS_FCHOWN, dirfd, owner, group));
  if (dirfd != AT_FDCWD && (!path || *path != '/'))
    return ENOSYS;
  // Native flag 1 leaves a final link unfollowed, as lchown requires (ADR-0076).
  return error(
      syscall6(SYS_CHOWN, reinterpret_cast<long>(path), owner, group, flags & AT_SYMLINK_NOFOLLOW ? 1 : 0, 0, 0));
}
int Sysdeps<Umask>::operator()(mode_t mode, mode_t *old) {
  long result = syscall1(SYS_UMASK, mode);
  if (result < 0)
    return error(result);
  *old = static_cast<mode_t>(result);
  return 0;
}
int Sysdeps<Utimensat>::operator()(int dirfd, const char *path, const struct timespec times[2], int flags) {
  if (flags & ~AT_SYMLINK_NOFOLLOW)
    return EINVAL;
  unsigned long native[2];
  for (int i = 0; times && i < 2; ++i) {
    if (int result = moss_time(times[i], native[i]))
      return result;
  }
  long pointer = times ? reinterpret_cast<long>(native) : 0;
  // futimens passes no path.
  if (!path)
    return error(syscall2(SYS_FUTIMENS, dirfd, pointer));
  if (dirfd != AT_FDCWD && *path != '/')
    return ENOSYS;
  return error(
      syscall3(SYS_UTIMENS, reinterpret_cast<long>(path), pointer, flags & AT_SYMLINK_NOFOLLOW ? 1 : 0));
}
int Sysdeps<Link>::operator()(const char *old_path, const char *new_path) {
  return error(syscall2(SYS_LINK, reinterpret_cast<long>(old_path), reinterpret_cast<long>(new_path)));
}
int Sysdeps<Symlink>::operator()(const char *target_path, const char *link_path) {
  return error(syscall2(SYS_SYMLINK, reinterpret_cast<long>(target_path), reinterpret_cast<long>(link_path)));
}
int Sysdeps<Readlink>::operator()(const char *path, void *buffer, size_t max_size, ssize_t *length) {
  long result = syscall3(SYS_READLINK, reinterpret_cast<long>(path), reinterpret_cast<long>(buffer),
                         static_cast<long>(max_size > LONG_MAX ? LONG_MAX : max_size));
  if (result < 0)
    return error(result);
  *length = result;
  return 0;
}
int Sysdeps<Uname>::operator()(struct utsname *out) {
  // The pinned public layout matches Moss's six fixed-width native fields.
  static_assert(sizeof(*out) == 6 * 65 && offsetof(utsname, sysname) == 0 && offsetof(utsname, nodename) == 65 &&
                offsetof(utsname, release) == 130 && offsetof(utsname, version) == 195 &&
                offsetof(utsname, machine) == 260);
  return error(syscall1(SYS_UNAME, reinterpret_cast<long>(out)));
}
int Sysdeps<Sysinfo>::operator()(struct sysinfo *out) {
  if (!out)
    return EFAULT;
  moss_system_info native{};
  if (int e = error(syscall2(SYS_SYSTEM_INFO, reinterpret_cast<long>(&native), sizeof(native))))
    return e;
  memset(out, 0, sizeof(*out));
  // Native time is in ns; sysinfo uptime is in whole seconds.
  out->uptime = native.uptime_ns / 1000000000UL;
  out->totalram = native.memory_total_bytes;
  out->freeram = native.memory_free_bytes;
  out->mem_unit = 1; // Native memory counters are already bytes.
  out->procs = native.process_count > USHRT_MAX ? USHRT_MAX : native.process_count;
  // Moss has no swap/highmem pool or reclaimable block/page cache. Shared
  // mappings remain in used RAM; there is no separate shmem accounting yet.
  // shortcut: load averages remain unavailable, add them when CFS tracks history.
  return 0;
}
int Sysdeps<Sysconf>::operator()(int number, long *out) {
  switch (number) {
  case _SC_CLK_TCK:
    *out = 100; // ADR-0078: times() reports hundredths of a second.
    return 0;
  case _SC_NPROCESSORS_CONF:
  case _SC_NPROCESSORS_ONLN:
  case _SC_PHYS_PAGES:
  case _SC_AVPHYS_PAGES:
    break;
  default:
    return EINVAL; // Let mlibc handle its existing static POSIX values.
  }
  moss_system_info info{};
  if (int e = error(syscall2(SYS_SYSTEM_INFO, reinterpret_cast<long>(&info), sizeof(info))))
    return e;
  switch (number) {
  case _SC_NPROCESSORS_CONF:
    *out = info.cpu_count;
    break;
  case _SC_NPROCESSORS_ONLN:
    *out = info.online_cpu_count;
    break;
  case _SC_PHYS_PAGES:
    *out = info.memory_total_bytes / mlibc::page_size;
    break;
  case _SC_AVPHYS_PAGES:
    *out = info.memory_free_bytes / mlibc::page_size;
    break;
  }
  return 0;
}
int Sysdeps<GetAffinity>::operator()(pid_t pid, size_t size, cpu_set_t *mask) {
  if (size < sizeof(uint32_t))
    return EINVAL;
  if (!mask)
    return EFAULT;
  // Managed POSIX PIDs belong to Process Service, not the kernel's PID table.
  // Self works in either model; foreign managed PIDs need service translation.
  if (pid && process_session())
    return ENOSYS;
  uint32_t native = 0;
  if (int e = error(syscall3(SYS_SCHED_GETAFFINITY, pid, sizeof(native), reinterpret_cast<long>(&native))))
    return e;
  memset(mask, 0, size); // BusyBox counts the entire caller-provided set.
  memcpy(mask, &native, sizeof(native));
  return 0;
}
int Sysdeps<SetAffinity>::operator()(pid_t pid, size_t size, const cpu_set_t *mask) {
  if (size < sizeof(uint32_t))
    return EINVAL;
  if (!mask)
    return EFAULT;
  if (pid && process_session())
    return ENOSYS;
  // The kernel intersects this native word with online CPUs. Higher bits
  // cannot select a CPU on Moss's current firmware-supported topology.
  uint32_t native;
  memcpy(&native, mask, sizeof(native));
  return error(syscall3(SYS_SCHED_SETAFFINITY, pid, sizeof(native), reinterpret_cast<long>(&native)));
}
int Sysdeps<GetCwd>::operator()(char *buffer, size_t size) {
  return error(syscall2(SYS_GETCWD, reinterpret_cast<long>(buffer), size));
}
int Sysdeps<Chdir>::operator()(const char *path) { return error(syscall1(SYS_CHDIR, reinterpret_cast<long>(path))); }
int Sysdeps<Mkdir>::operator()(const char *path, mode_t mode) {
  return error(syscall2(SYS_MKDIR, reinterpret_cast<long>(path), mode));
}
int Sysdeps<Rmdir>::operator()(const char *path) { return error(syscall1(SYS_RMDIR, reinterpret_cast<long>(path))); }
int Sysdeps<Rename>::operator()(const char *old_path, const char *new_path) {
  return error(syscall2(SYS_RENAME, reinterpret_cast<long>(old_path), reinterpret_cast<long>(new_path)));
}
int Sysdeps<Truncate>::operator()(const char *path, off_t length) {
  static_assert(SYS_TRUNCATE == 54);
  return error(syscall2(SYS_TRUNCATE, reinterpret_cast<long>(path), length));
}
int Sysdeps<Ftruncate>::operator()(int fd, size_t size) {
  static_assert(SYS_FTRUNCATE == 55);
  // mlibc passes the signed off_t through size_t. Preserve negative lengths for kernel validation.
  static_assert(sizeof(off_t) == sizeof(size_t) && sizeof(size_t) == sizeof(long));
  return error(syscall2(SYS_FTRUNCATE, fd, static_cast<long>(size)));
}
int Sysdeps<Unlinkat>::operator()(int dirfd, const char *path, int flags) {
  if (flags & ~AT_REMOVEDIR)
    return EINVAL;
  if (dirfd != AT_FDCWD && (!path || *path != '/'))
    return ENOSYS;
  return error(syscall1(flags & AT_REMOVEDIR ? SYS_RMDIR : SYS_UNLINK, reinterpret_cast<long>(path)));
}
int Sysdeps<OpenDir>::operator()(const char *path, int *handle) {
  int fd;
  if (int result = sysdep<Open>(path, O_RDONLY, 0, &fd))
    return result;
  struct stat status;
  int result = sysdep<Stat>(fsfd_target::fd, fd, "", 0, &status);
  if (result || !S_ISDIR(status.st_mode)) {
    (void)sysdep<Close>(fd);
    return result ? result : ENOTDIR;
  }
  *handle = fd;
  return 0;
}
int Sysdeps<ReadEntries>::operator()(int fd, void *buffer, size_t size, size_t *bytes_read) {
  static_assert(offsetof(struct dirent, d_ino) == 0 && offsetof(struct dirent, d_off) == 8 &&
                offsetof(struct dirent, d_reclen) == 16 && offsetof(struct dirent, d_type) == 18 &&
                offsetof(struct dirent, d_name) == 19 && sizeof(dirent::d_name) >= 256);
  static_assert(DT_REG == 8 && DT_DIR == 4 && DT_CHR == 2 && DT_BLK == 6 && DT_FIFO == 1 && DT_SOCK == 12 &&
                DT_LNK == 10);
  long result = syscall3(SYS_GETDENTS, fd, reinterpret_cast<long>(buffer), size);
  if (result >= 0)
    *bytes_read = result;
  return error(result);
}
int Sysdeps<Stat>::operator()(fsfd_target target, int fd, const char *path, int flags, struct stat *out) {
  if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH))
    return EINVAL;
  MossStat native{};
  long result;
  if (target == fsfd_target::fd || (target == fsfd_target::fd_path && (flags & AT_EMPTY_PATH) && path && !*path)) {
    result = syscall2(SYS_FSTAT, fd, reinterpret_cast<long>(&native));
  } else if (target == fsfd_target::path ||
             (target == fsfd_target::fd_path && (fd == AT_FDCWD || (path && *path == '/')))) {
    result = syscall2(flags & AT_SYMLINK_NOFOLLOW ? SYS_LSTAT : SYS_STAT, reinterpret_cast<long>(path),
                      reinterpret_cast<long>(&native));
  } else {
    return ENOSYS;
  }
  if (result < 0)
    return error(result);
  memset(out, 0, sizeof(*out));
  out->st_ino = native.ino;
  out->st_mode = native.mode;
  out->st_nlink = native.nlink;
  out->st_size = native.size;
  out->st_rdev = native.rdev;
  out->st_dev = native.dev;
  out->st_uid = native.uid;
  out->st_gid = native.gid;
  out->st_blksize = 4096;
  out->st_atim = moss_timespec(native.atime_ns);
  out->st_mtim = moss_timespec(native.mtime_ns);
  out->st_ctim = moss_timespec(native.ctime_ns);
  // The in-memory VFS does not track allocated disk blocks.
  return 0;
}
int Sysdeps<Fcntl>::operator()(int fd, int command, va_list args, int *out) {
  if (command != F_GETFL && command != F_SETFL && command != F_GETFD && command != F_SETFD &&
      command != F_DUPFD && command != F_DUPFD_CLOEXEC)
    return ENOSYS;
  static_assert(F_DUPFD == 0 && F_GETFD == 1 && F_SETFD == 2 && F_GETFL == 3 && F_SETFL == 4 &&
                F_DUPFD_CLOEXEC == 1030 && FD_CLOEXEC == 1);
  int argument = command == F_GETFD || command == F_GETFL ? 0 : va_arg(args, int);
  long result = syscall3(SYS_FCNTL, fd, command, argument);
  if (result >= 0)
    *out = result;
  return error(result);
}
int Sysdeps<Pipe>::operator()(int *fds, int flags) {
  static_assert(sizeof(int) == 4 && O_NONBLOCK == 0x800 && O_CLOEXEC == 0x80000);
  return error(syscall2(SYS_PIPE2, reinterpret_cast<long>(fds), flags));
}
int Sysdeps<Poll>::operator()(struct pollfd *fds, nfds_t count, int timeout, int *num_events) {
  static_assert(SYS_POLL == 108);
  static_assert(sizeof(pollfd) == sizeof(moss_pollfd) && alignof(pollfd) == alignof(moss_pollfd) &&
                offsetof(pollfd, fd) == offsetof(moss_pollfd, fd) &&
                offsetof(pollfd, events) == offsetof(moss_pollfd, events) &&
                offsetof(pollfd, revents) == offsetof(moss_pollfd, revents));
  static_assert(POLLIN == MOSS_POLLIN && POLLPRI == MOSS_POLLPRI && POLLOUT == MOSS_POLLOUT &&
                POLLERR == MOSS_POLLERR && POLLHUP == MOSS_POLLHUP && POLLNVAL == MOSS_POLLNVAL &&
                POLLRDNORM == MOSS_POLLRDNORM && POLLWRNORM == MOSS_POLLWRNORM);
  // Ordinary read, write and poll share the kernel descriptor table even in a managed session.
  long result = syscall3(SYS_POLL, reinterpret_cast<long>(fds), count, timeout);
  if (result >= 0)
    *num_events = result;
  return error(result);
}
static int wait_for_events(struct pollfd *fds, nfds_t count, const struct timespec *timeout,
                           const sigset_t *mask, int flags, int *num_events) {
  static_assert(SYS_PPOLL == 190 && sizeof(long) == 8);
  constexpr long ns_per_second = 1000000000;
  constexpr auto nanoseconds = [](timespec ts) -> long {
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= ns_per_second)
      return -EINVAL;
    if (ts.tv_sec > (LONG_MAX - ts.tv_nsec) / ns_per_second)
      return -EOVERFLOW;
    return ts.tv_sec * ns_per_second + ts.tv_nsec;
  };
  static_assert(nanoseconds({1, 1}) == ns_per_second + 1 && nanoseconds({0, ns_per_second}) == -EINVAL);
  static_assert(nanoseconds({-1, 0}) == -EINVAL && nanoseconds({0, -1}) == -EINVAL);
  static_assert(nanoseconds({LONG_MAX / ns_per_second, LONG_MAX % ns_per_second}) == LONG_MAX);
  static_assert(nanoseconds({LONG_MAX / ns_per_second, LONG_MAX % ns_per_second + 1}) == -EOVERFLOW);
  const long duration = timeout ? nanoseconds(*timeout) : -1;
  if (timeout && duration < 0)
    return error(duration);
  const unsigned long input = mask ? moss_signal_mask(*mask) : 0;
  long result = syscall6(SYS_PPOLL, reinterpret_cast<long>(fds), count, duration,
                         mask ? reinterpret_cast<long>(&input) : 0, flags, 0);
  if (result >= 0)
    *num_events = result;
  return error(result);
}
int Sysdeps<Ppoll>::operator()(struct pollfd *fds, nfds_t count, const struct timespec *timeout,
                               const sigset_t *mask, int *num_events) {
  return wait_for_events(fds, count, timeout, mask, 0, num_events);
}
int Sysdeps<Pselect>::operator()(int num_fds, fd_set *read_set, fd_set *write_set, fd_set *except_set,
                                 const struct timespec *timeout, const sigset_t *mask, int *num_events) {
  if (num_fds < 0 || num_fds > FD_SETSIZE)
    return EINVAL;
  constexpr int max_fds = 256; // vfs::MAX_FDS bounds descriptors even when fd_set is larger.
  pollfd fds[max_fds];
  nfds_t count = 0;
  for (int fd = 0; fd < num_fds; ++fd) {
    short events = 0;
    if (read_set && FD_ISSET(fd, read_set))
      events |= POLLIN;
    if (write_set && FD_ISSET(fd, write_set))
      events |= POLLOUT;
    if (except_set && FD_ISSET(fd, except_set))
      events |= POLLPRI;
    if (!events)
      continue;
    if (fd >= max_fds)
      return EBADF;
    fds[count++] = {fd, events, 0};
  }

  int ready_fds;
  if (int e = wait_for_events(fds, count, timeout, mask, MOSS_PPOLL_SELECT, &ready_fds))
    return e;
  // Leave all caller sets intact if any descriptor was invalid.
  for (nfds_t i = 0; i < count; ++i)
    if (fds[i].revents & POLLNVAL)
      return EBADF;

  if (read_set)
    FD_ZERO(read_set);
  if (write_set)
    FD_ZERO(write_set);
  if (except_set)
    FD_ZERO(except_set);
  int bits = 0;
  for (nfds_t i = 0; i < count; ++i) {
    const auto events = static_cast<unsigned>(fds[i].events & fds[i].revents);
    if (events & POLLIN)
      FD_SET(fds[i].fd, read_set);
    if (events & POLLOUT)
      FD_SET(fds[i].fd, write_set);
    if (events & POLLPRI)
      FD_SET(fds[i].fd, except_set);
    bits += std::popcount(events);
  }
  *num_events = bits;
  return 0;
}
int Sysdeps<Dup>::operator()(int fd, int flags, int *newfd) {
  if (flags)
    return ENOSYS;
  long result = syscall1(SYS_DUP, fd);
  if (result >= 0)
    *newfd = result;
  return error(result);
}
int Sysdeps<Dup2>::operator()(int fd, int flags, int newfd) {
  if (flags)
    return ENOSYS;
  return error(syscall2(SYS_DUP2, fd, newfd));
}
int Sysdeps<Seek>::operator()(int fd, off_t offset, int whence, off_t *position) {
  long result = syscall3(SYS_LSEEK, fd, offset, whence);
  if (result >= 0)
    *position = result;
  return error(result);
}
int Sysdeps<VmMap>::operator()(void *hint, size_t size, int prot, int flags, int fd, off_t offset, void **out) {
  static_assert(MAP_PRIVATE == 0x02 && MAP_SHARED == 0x01 && MAP_ANONYMOUS == 0x20);
  long result = syscall6(SYS_MMAP, reinterpret_cast<long>(hint), size, prot, flags, fd, offset);
  if (result >= 0)
    *out = reinterpret_cast<void *>(result);
  return error(result);
}
int Sysdeps<VmUnmap>::operator()(void *address, size_t size) {
  return error(syscall2(SYS_MUNMAP, reinterpret_cast<long>(address), size));
}
int Sysdeps<VmProtect>::operator()(void *address, size_t size, int prot) {
  static_assert(PROT_NONE == 0 && PROT_READ == 1 && PROT_WRITE == 2 && PROT_EXEC == 4);
  return error(syscall3(SYS_MPROTECT, reinterpret_cast<long>(address), size, prot));
}
int Sysdeps<Madvise>::operator()(void *address, size_t size, int advice) {
  static_assert(SYS_MADVISE == 67);
  static_assert(MADV_DONTNEED == 4);
  return error(syscall3(SYS_MADVISE, reinterpret_cast<long>(address), size, advice));
}
int Sysdeps<Msync>::operator()(void *address, size_t size, int flags) {
  static_assert(MS_ASYNC == 1 && MS_INVALIDATE == 2 && MS_SYNC == 4);
  return error(syscall3(SYS_MSYNC, reinterpret_cast<long>(address), static_cast<long>(size), flags));
}
int Sysdeps<Fsync>::operator()(int fd) { return error(syscall1(SYS_FSYNC, fd)); }
// Native limits are two u64 values, soft then hard; all ones matches RLIM_INFINITY (ADR-0078).
int Sysdeps<GetRlimit>::operator()(int resource, struct rlimit *limit) {
  static_assert(sizeof(rlim_t) == 8 && RLIM_INFINITY == ~rlim_t{});
  unsigned long native[2];
  if (int e = error(syscall2(SYS_GETRLIMIT, resource, reinterpret_cast<long>(native))))
    return e;
  limit->rlim_cur = native[0];
  limit->rlim_max = native[1];
  return 0;
}
int Sysdeps<SetRlimit>::operator()(int resource, const struct rlimit *limit) {
  const unsigned long native[2] = {limit->rlim_cur, limit->rlim_max};
  return error(syscall2(SYS_SETRLIMIT, resource, reinterpret_cast<long>(native)));
}
int Sysdeps<GetRusage>::operator()(int scope, struct rusage *usage) {
  unsigned long native[2];
  if (int e = error(syscall2(SYS_GETRUSAGE, scope, reinterpret_cast<long>(native))))
    return e;
  memset(usage, 0, sizeof(*usage));
  usage->ru_utime = {static_cast<time_t>(native[0] / 1000000000), static_cast<suseconds_t>(native[0] % 1000000000 / 1000)};
  usage->ru_stime = {static_cast<time_t>(native[1] / 1000000000), static_cast<suseconds_t>(native[1] % 1000000000 / 1000)};
  return 0;
}
int Sysdeps<Times>::operator()(struct tms *tms, clock_t *out) {
  constexpr unsigned long tick_ns = 1000000000 / 100;
  unsigned long native[5];
  if (int e = error(syscall1(SYS_TIMES, reinterpret_cast<long>(native))))
    return e;
  tms->tms_utime = static_cast<clock_t>(native[0] / tick_ns);
  tms->tms_stime = static_cast<clock_t>(native[1] / tick_ns);
  tms->tms_cutime = static_cast<clock_t>(native[2] / tick_ns);
  tms->tms_cstime = static_cast<clock_t>(native[3] / tick_ns);
  *out = static_cast<clock_t>(native[4] / tick_ns);
  return 0;
}
int Sysdeps<Fdatasync>::operator()(int fd) { return error(syscall1(SYS_FDATASYNC, fd)); }
void Sysdeps<Sync>::operator()() { (void)syscall0(SYS_SYNC); }
int Sysdeps<AnonAllocate>::operator()(size_t size, void **out) {
  return sysdep<VmMap>(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0, out);
}
int Sysdeps<AnonFree>::operator()(void *address, size_t size) { return sysdep<VmUnmap>(address, size); }
int Sysdeps<ClockGet>::operator()(int clock, time_t *seconds, long *nanoseconds) {
  if (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME)
    return ENOSYS;
  unsigned long value = 0;
  long result =
      syscall2(SYS_CLOCK_GETTIME, clock == CLOCK_REALTIME ? moss_realtime_clock : 1, reinterpret_cast<long>(&value));
  if (result < 0)
    return error(result);
  *seconds = value / 1000000000;
  *nanoseconds = value % 1000000000;
  return 0;
}
int Sysdeps<ClockSet>::operator()(int clock, time_t seconds, long nanoseconds) {
  if (clock != CLOCK_REALTIME)
    return EINVAL;
  unsigned long value = 0;
  if (int result = moss_time({seconds, nanoseconds}, value); result || value >= moss_utime_omit)
    return result ? result : EINVAL;
  return error(syscall2(SYS_CLOCK_SETTIME, moss_realtime_clock, reinterpret_cast<long>(&value)));
}
int Sysdeps<Sleep>::operator()(time_t *seconds, long *nanoseconds) {
  constexpr unsigned long nanos_per_second = 1000000000UL;
  if (*seconds < 0 || *nanoseconds < 0 || *nanoseconds >= static_cast<long>(nanos_per_second))
    return EINVAL;
  if (static_cast<unsigned long>(*seconds) > (ULONG_MAX - static_cast<unsigned long>(*nanoseconds)) / nanos_per_second)
    return EOVERFLOW;
  unsigned long requested =
      static_cast<unsigned long>(*seconds) * nanos_per_second + static_cast<unsigned long>(*nanoseconds);
  unsigned long remaining = 0;
  long result = syscall2(SYS_NANOSLEEP, reinterpret_cast<long>(&requested), reinterpret_cast<long>(&remaining));
  // mlibc's sleep() ignores EINTR while nanosleep() reports it with the
  // remaining duration, so both wrappers need the remainder on interruption.
  if (result == -EINTR) {
    *seconds = remaining / nanos_per_second;
    *nanoseconds = remaining % nanos_per_second;
    return EINTR;
  }
  if (result < 0)
    return error(result);
  *seconds = 0;
  *nanoseconds = 0;
  return 0;
}
pid_t Sysdeps<GetPid>::operator()() {
  unsigned long session = process_session();
  if (!session)
    return syscall0(SYS_GETPID);
  unsigned long id = __atomic_load_n(&cached_pid, __ATOMIC_RELAXED), parent = 0;
  if (id)
    return static_cast<pid_t>(id);
  int result = process_identity(session, id, parent);
  if (result) {
    errno = result;
    return -1;
  }
  __atomic_store_n(&cached_pid, id, __ATOMIC_RELAXED);
  return static_cast<pid_t>(id);
}
pid_t Sysdeps<GetPpid>::operator()() {
  unsigned long session = process_session();
  if (!session)
    return syscall0(SYS_GETPPID);
  unsigned long id = 0, parent = 0;
  int result = process_identity(session, id, parent);
  if (result) {
    errno = result;
    return -1;
  }
  return static_cast<pid_t>(parent);
}
int Sysdeps<GetPgid>::operator()(pid_t pid, pid_t *group) {
  unsigned long session = process_session();
  if (!session) {
    long result = syscall1(SYS_GETPGID, pid);
    if (result < 0)
      return error(result);
    *group = static_cast<pid_t>(result);
    return 0;
  }
  pid_t sid = 0;
  return process_group_ids(session, pid, *group, sid);
}
int Sysdeps<GetSid>::operator()(pid_t pid, pid_t *sid) {
  unsigned long session = process_session();
  if (!session) {
    long result = syscall1(SYS_GETSID, pid);
    if (result < 0)
      return error(result);
    *sid = static_cast<pid_t>(result);
    return 0;
  }
  pid_t group = 0;
  return process_group_ids(session, pid, group, *sid);
}
int Sysdeps<SetPgid>::operator()(pid_t pid, pid_t group) {
  unsigned long session = process_session();
  if (!session) {
    return error(syscall2(SYS_SETPGID, pid, group));
  }
  if (pid < 0 || group < 0)
    return EINVAL;
  moss_ipc_message request{};
  request.size = MOSS_PROCESS_SET_GROUP_REQUEST_BYTES;
  request.payload[0] = MOSS_PROCESS_SET_GROUP;
  moss_process_put_u64(request.payload + 1, static_cast<unsigned long>(pid));
  moss_process_put_u64(request.payload + 9, static_cast<unsigned long>(group));
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result < 0)
    return error(result);
  return result == 1 ? process_status_error(response.payload[0]) : EIO;
}
int Sysdeps<SetSid>::operator()(pid_t *sid) {
  unsigned long session = process_session();
  if (!session) {
    long result = syscall0(SYS_SETSID);
    if (result < 0)
      return error(result);
    *sid = static_cast<pid_t>(result);
    return 0;
  }
  moss_ipc_message request{};
  request.size = 1;
  request.payload[0] = MOSS_PROCESS_NEW_SESSION;
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result < 0)
    return error(result);
  if (result == 1)
    return response.payload[0] == MOSS_PROCESS_OK
               ? EIO
               : process_status_error(response.payload[0]);
  if (result != MOSS_PROCESS_REPLY_VALUE_BYTES ||
      response.payload[0] != MOSS_PROCESS_OK)
    return EIO;
  unsigned long id = moss_process_get_u64(response.payload + 1);
  if (!id || id > INT_MAX)
    return EOVERFLOW;
  *sid = static_cast<pid_t>(id);
  return 0;
}
uid_t Sysdeps<GetUid>::operator()() { return syscall0(SYS_GETUID); }
uid_t Sysdeps<GetEuid>::operator()() { return syscall0(SYS_GETEUID); }
gid_t Sysdeps<GetGid>::operator()() { return syscall0(SYS_GETGID); }
gid_t Sysdeps<GetEgid>::operator()() { return syscall0(SYS_GETEGID); }
int Sysdeps<GetGroups>::operator()(size_t size, gid_t *list, int *ret) {
  static_assert(NGROUPS_MAX == 8 && sizeof(gid_t) == 4);
  long result = syscall2(SYS_GETGROUPS, size, reinterpret_cast<long>(list));
  if (result >= 0)
    *ret = static_cast<int>(result);
  return error(result);
}
int Sysdeps<SetUid>::operator()(uid_t uid) { return error(syscall1(SYS_SETUID, uid)); }
int Sysdeps<SetEuid>::operator()(uid_t uid) { return error(syscall1(SYS_SETEUID, uid)); }
int Sysdeps<SetGid>::operator()(gid_t gid) { return error(syscall1(SYS_SETGID, gid)); }
int Sysdeps<SetEgid>::operator()(gid_t gid) { return error(syscall1(SYS_SETEGID, gid)); }
int Sysdeps<SetGroups>::operator()(size_t size, const gid_t *list) {
  return error(syscall2(SYS_SETGROUPS, size, reinterpret_cast<long>(list)));
}
int Sysdeps<Kill>::operator()(pid_t pid, int signo) {
  // A compatibility PID is never a native PID; forwarding it could signal an
  // unrelated domain. The badged session limits this route to self and
  // children.
  unsigned long session = process_session();
  if (!session)
    return error(syscall2(SYS_KILL, pid, signo));
  if (pid == -1)
    return ENOSYS; // Broadcast needs a compatibility credential policy.
  if (signo < 0 || signo >= MOSS_PROCESS_SIGNAL_LIMIT)
    return EINVAL;
  moss_ipc_message request{};
  request.size = MOSS_PROCESS_SIGNAL_REQUEST_BYTES;
  request.payload[0] =
      pid > 0 ? MOSS_PROCESS_SIGNAL : MOSS_PROCESS_SIGNAL_GROUP;
  unsigned long target =
      pid < -1  ? static_cast<unsigned long>(-static_cast<long>(pid))
      : pid > 0 ? static_cast<unsigned long>(pid)
                : 0;
  moss_process_put_u64(request.payload + 1, target);
  moss_process_put_u64(request.payload + 9, static_cast<unsigned long>(signo));
  moss_ipc_message response{};
  long result = process_call(session, request, response);
  if (!no_capability(response))
    return EIO;
  if (result < 0)
    return error(result);
  if (result != 1)
    return EIO;
  return process_status_error(response.payload[0]);
}
int Sysdeps<Sigaction>::operator()(int signo, const struct sigaction *action, struct sigaction *previous) {
  // mlibc explicitly accepts ENOSYS here to opt out of pthread cancellation.
  // Its reserved signal lies outside Moss's supported signal range.
  if (signo == SIGCANCEL)
    return ENOSYS;
  MossSigaction input{}, output{};
  if (action) {
    if (action->sa_flags & ~(SA_ONSTACK | SA_RESTART | SA_NOCLDSTOP | SA_NOCLDWAIT))
      return EINVAL;
    input.handler = reinterpret_cast<unsigned long>(action->sa_handler);
    input.mask = moss_signal_mask(action->sa_mask);
    input.flags = (action->sa_flags & SA_ONSTACK ? moss_sa_onstack : 0) |
                  (action->sa_flags & SA_RESTART ? moss_sa_restart : 0) |
                  (action->sa_flags & SA_NOCLDSTOP ? moss_sa_nocldstop : 0) |
                  (action->sa_flags & SA_NOCLDWAIT ? moss_sa_nocldwait : 0);
  }
  long result = syscall3(SYS_SIGACTION, signo, action ? reinterpret_cast<long>(&input) : 0,
                         previous ? reinterpret_cast<long>(&output) : 0);
  if (result >= 0 && previous) {
    memset(previous, 0, sizeof(*previous));
    previous->sa_handler = reinterpret_cast<void (*)(int)>(output.handler);
    libc_signal_mask(output.mask, previous->sa_mask);
    previous->sa_flags = (output.flags & moss_sa_onstack ? SA_ONSTACK : 0) |
                         (output.flags & moss_sa_restart ? SA_RESTART : 0) |
                         (output.flags & moss_sa_nocldstop ? SA_NOCLDSTOP : 0) |
                         (output.flags & moss_sa_nocldwait ? SA_NOCLDWAIT : 0);
  }
  return error(result);
}
int Sysdeps<Sigpending>::operator()(sigset_t *set) {
  if (!set)
    return EFAULT;
  long result = syscall0(SYS_SIGPENDING);
  if (result >= 0)
    libc_signal_mask(static_cast<unsigned long>(result), *set);
  return error(result);
}
int Sysdeps<Sigsuspend>::operator()(const sigset_t *mask) {
  if (!mask)
    return EFAULT;
  int ready;
  return sysdep<Ppoll>(nullptr, 0, nullptr, mask, &ready);
}
int Sysdeps<Pause>::operator()() {
  int ready;
  return sysdep<Ppoll>(nullptr, 0, nullptr, nullptr, &ready);
}
int Sysdeps<Sigprocmask>::operator()(int how, const sigset_t *set, sigset_t *previous) {
  unsigned long input = set ? moss_signal_mask(*set) : 0, output = 0;
  long result = syscall3(SYS_SIGPROCMASK, how, set ? reinterpret_cast<long>(&input) : 0,
                         previous ? reinterpret_cast<long>(&output) : 0);
  if (result >= 0 && previous)
    libc_signal_mask(output, *previous);
  return error(result);
}
void Sysdeps<Yield>::operator()() { syscall0(SYS_SCHED_YIELD); }
int Sysdeps<Fork>::operator()(pid_t *child) {
  unsigned long session = process_session();
  if (session) {
    moss_ipc_message prepare{};
    prepare.size = 1;
    prepare.payload[0] = MOSS_PROCESS_PREPARE_CHILD;
    moss_ipc_message reservation{};
    long result = process_call(session, prepare, reservation);
    if (result != MOSS_PROCESS_REPLY_VALUE_BYTES ||
        reservation.payload[0] != MOSS_PROCESS_OK || !reservation.capability ||
        reservation.rights != (MOSS_CAP_SEND | MOSS_CAP_DUPLICATE)) {
      if (reservation.capability)
        syscall1(SYS_CAP_CLOSE, reservation.capability);
      return result < 0 ? error(result) : EIO;
    }
    unsigned long id = moss_process_get_u64(reservation.payload + 1);
    unsigned long child_session = reservation.capability;
    if (!id || id > INT_MAX ||
        syscall2(SYS_CAP_SET_INHERIT, child_session, 1) != 0) {
      process_child_request(session, MOSS_PROCESS_CANCEL_CHILD, id, 0);
      syscall1(SYS_CAP_CLOSE, child_session);
      return id > INT_MAX ? EOVERFLOW : EIO;
    }
    unsigned long domain = 0;
    result = syscall1(SYS_FORK_DOMAIN_INHERIT, reinterpret_cast<long>(&domain));
    if (result == 0) {
      // The inherited parent sender must not grant this child authority over
      // its siblings. The child keeps only its own newly badged session.
      syscall1(SYS_CAP_CLOSE, session);
      forked_session = child_session;
      __atomic_store_n(&cached_pid, id, __ATOMIC_RELAXED);
      if (attach_child(child_session, id, 0)) {
        static const char message[] = "MOSS_FORK_ATTACH_FAILED\n";
        syscall3(SYS_WRITE, STDERR_FILENO, reinterpret_cast<long>(message), sizeof(message) - 1);
        sysdep<Exit>(127);
      }
      *child = 0;
      return 0;
    }
    syscall2(SYS_CAP_SET_INHERIT, child_session, 0);
    int attach_error = result > 0 && domain ? attach_child(session, id, domain)
                                             : result < 0 ? error(result) : EIO;
    if (attach_error) {
      if (result > 0 && domain) {
        syscall1(SYS_DOMAIN_TERMINATE, domain);
        syscall1(SYS_DOMAIN_WAIT, domain);
      }
      process_child_request(session, MOSS_PROCESS_CANCEL_CHILD, id, 0);
    }
    if (domain)
      syscall1(SYS_CAP_CLOSE, domain);
    syscall1(SYS_CAP_CLOSE, child_session);
    if (attach_error)
      return attach_error;
    *child = static_cast<pid_t>(id);
    return 0;
  }
  long result = syscall0(SYS_FORK);
  if (result >= 0)
    *child = result;
  return error(result);
}
int Sysdeps<Waitpid>::operator()(pid_t pid, int *status, int flags, rusage *usage, pid_t *waited) {
  if (usage)
    return ENOSYS;
  unsigned long session = process_session();
  if (session) {
    if (flags & ~WNOHANG)
      return EINVAL;
    moss_ipc_message request{};
    request.size = pid == -1 ? 1 : MOSS_PROCESS_REPLY_VALUE_BYTES;
    request.payload[0] = pid == -1 ? MOSS_PROCESS_WAIT_ANY
                         : pid > 0 ? MOSS_PROCESS_WAIT_CHILD
                                   : MOSS_PROCESS_WAIT_GROUP;
    if (pid > 0)
      moss_process_put_u64(request.payload + 1,
                           static_cast<unsigned long>(pid));
    else if (pid < -1)
      moss_process_put_u64(request.payload + 1,
                           static_cast<unsigned long>(-static_cast<long>(pid)));
    const bool blocking = !(flags & WNOHANG);
    if (blocking) {
      // Blocking POSIX waits may outlive the ordinary five-second service
      // timeout. The kernel still cancels this call on a delivered signal.
      const unsigned char selector = request.payload[0];
      unsigned long target = request.size > 1 ? moss_process_get_u64(request.payload + 1) : 0;
      request.size = MOSS_PROCESS_WAIT_REQUEST_BYTES;
      request.payload[0] = MOSS_PROCESS_WAIT_BLOCK;
      request.payload[1] = selector;
      moss_process_put_u64(request.payload + 2, target);
    }
    moss_ipc_message response{};
    long result = blocking ? syscall6(SYS_IPC_CALL, session, reinterpret_cast<long>(&request),
                                     reinterpret_cast<long>(&response), 0, 0, 0)
                           : process_call(session, request, response);
    if (!no_capability(response))
      return EIO;
    if (result < 0)
      return error(result);
    if (result == MOSS_PROCESS_REPLY_WAIT_BYTES &&
        response.payload[0] == MOSS_PROCESS_EXITED) {
      unsigned long id = moss_process_get_u64(response.payload + 1);
      unsigned long state = moss_process_get_u64(response.payload + 9);
      if (!id || (pid > 0 && id != static_cast<unsigned long>(pid)))
        return EIO;
      if (id > INT_MAX)
        return EOVERFLOW;
      if (status)
        *status = state >> 32 ? static_cast<int>((state >> 32) & 0x7f)
                              : static_cast<int>((state & 0xff) << 8);
      *waited = static_cast<pid_t>(id);
      return 0;
    }
    if (result != 1)
      return EIO;
    if (response.payload[0] == MOSS_PROCESS_NO_ENTRY)
      return ECHILD;
    if (response.payload[0] != MOSS_PROCESS_RUNNING)
      return EIO;
    if (!blocking) {
      *waited = 0;
      return 0;
    }
    return EIO; // A retained blocking request must never answer RUNNING.
  }
  long result = syscall3(SYS_WAITPID, pid, reinterpret_cast<long>(status), flags);
  if (result >= 0)
    *waited = result;
  return error(result);
}
int Sysdeps<Execve>::operator()(const char *path, char *const argv[], char *const envp[]) {
  unsigned long session = process_session();
  return error(session ? syscall6(SYS_EXECVE_CAP, reinterpret_cast<long>(path),
                                  reinterpret_cast<long>(argv),
                                  reinterpret_cast<long>(envp), session, 0, 0)
                       : syscall3(SYS_EXECVE, reinterpret_cast<long>(path),
                                  reinterpret_cast<long>(argv),
                                  reinterpret_cast<long>(envp)));
}

// ARM64 and RV64 let userspace write its own thread pointer directly.
int Sysdeps<TcbSet>::operator()(void *pointer) {
#if defined(__aarch64__)
  uintptr_t tp = reinterpret_cast<uintptr_t>(pointer) + sizeof(Tcb) - 16;
  asm volatile("msr tpidr_el0, %0" : : "r"(tp) : "memory");
  return 0;
#elif defined(__riscv)
  uintptr_t tp = reinterpret_cast<uintptr_t>(pointer) + sizeof(Tcb);
  asm volatile("mv tp, %0" : : "r"(tp) : "memory");
  return 0;
#elif defined(__x86_64__)
  return error(syscall2(SYS_ARCH_PRCTL, 0x1002, reinterpret_cast<long>(pointer)));
#else
  (void)pointer;
  return ENOSYS;
#endif
}
// Explicit failures, not pretend success, until these interfaces are adapted.
int Sysdeps<FutexWait>::operator()(int *, int, const timespec *) { return ENOSYS; }
int Sysdeps<FutexWake>::operator()(int *, bool) { return ENOSYS; }
int Sysdeps<Isatty>::operator()(int fd) { return error(syscall3(SYS_IOCTL, fd, MOSS_IOCTL_ISATTY, 0)); }

static constexpr termios libc_termios(long mode) {
  termios attr{};
  attr.c_iflag = (mode & MOSS_TTY_ICRNL) ? ICRNL : 0;
  attr.c_cflag = CS8;
  attr.c_lflag = ((mode & MOSS_TTY_ECHO) ? ECHO : 0) | ((mode & MOSS_TTY_ICANON) ? ICANON : 0);
  attr.c_cc[VMIN] = 1;
  attr.c_cc[VEOF] = MOSS_TTY_VEOF;
  attr.c_cc[VKILL] = MOSS_TTY_VKILL;
  return attr;
}

int Sysdeps<Tcgetattr>::operator()(int fd, struct termios *attr) {
  if (!attr)
    return EFAULT;
  long mode = syscall3(SYS_IOCTL, fd, MOSS_IOCTL_GET_MODE, 0);
  if (mode < 0)
    return error(mode);
  if (mode & ~(MOSS_TTY_ECHO | MOSS_TTY_ICANON | MOSS_TTY_ICRNL))
    return EIO;
  *attr = libc_termios(mode);
  return 0;
}

static constexpr int moss_terminal_command(int action) {
  switch (action) {
  case TCSANOW:
    return MOSS_IOCTL_SET_MODE;
  case TCSADRAIN:
    return MOSS_IOCTL_SET_MODE_DRAIN;
  case TCSAFLUSH:
    return MOSS_IOCTL_SET_MODE_FLUSH;
  default:
    return -EINVAL;
  }
}

static_assert(moss_terminal_command(TCSANOW) == MOSS_IOCTL_SET_MODE);
static_assert(moss_terminal_command(TCSADRAIN) == MOSS_IOCTL_SET_MODE_DRAIN);
static_assert(moss_terminal_command(TCSAFLUSH) == MOSS_IOCTL_SET_MODE_FLUSH);
static_assert(moss_terminal_command(-1) == -EINVAL && moss_terminal_command(3) == -EINVAL);

static constexpr int moss_terminal_mode(const termios &attr) {
  if ((attr.c_iflag & ~ICRNL) || attr.c_oflag || attr.c_cflag != CS8 || (attr.c_lflag & ~(ECHO | ICANON)) ||
      attr.c_line || attr.c_ibaud || attr.c_obaud)
    return -EINVAL;
  constexpr auto supported = libc_termios(0);
  for (int i = 0; i < NCCS; ++i)
    if (attr.c_cc[i] != supported.c_cc[i])
      return -EINVAL;
  return ((attr.c_lflag & ECHO) ? MOSS_TTY_ECHO : 0) | ((attr.c_lflag & ICANON) ? MOSS_TTY_ICANON : 0) |
         ((attr.c_iflag & ICRNL) ? MOSS_TTY_ICRNL : 0);
}

static_assert([] {
  auto attr = libc_termios(MOSS_TTY_ECHO | MOSS_TTY_ICANON | MOSS_TTY_ICRNL);
  attr.c_lflag &= ~(ECHO | ICANON);
  if (moss_terminal_mode(attr) != MOSS_TTY_ICRNL)
    return false;
  attr.c_cc[VTIME] = 1;
  return moss_terminal_mode(attr) == -EINVAL;
}());

int Sysdeps<Tcsetattr>::operator()(int fd, int action, const struct termios *attr) {
  if (!attr)
    return EFAULT;
  int command = moss_terminal_command(action);
  if (command < 0)
    return error(command);
  int mode = moss_terminal_mode(*attr);
  if (mode < 0)
    return error(mode);
  return error(syscall3(SYS_IOCTL, fd, command, mode));
}

int Sysdeps<Tcflush>::operator()(int fd, int queue) {
  if (queue == TCIFLUSH)
    return error(syscall3(SYS_IOCTL, fd, MOSS_IOCTL_FLUSH_INPUT, 0));
  if (queue == TCOFLUSH || queue == TCIOFLUSH)
    return ENOTSUP;
  return EINVAL;
}

int Sysdeps<Tcdrain>::operator()(int fd) {
  return error(syscall3(SYS_IOCTL, fd, MOSS_IOCTL_DRAIN_OUTPUT, 0));
}
} // namespace mlibc
