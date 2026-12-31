#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/sysinfo.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define MOSS_SYSCALL_RAW_ONLY
#include "syscall.h"
#include <moss/monitor.h>

// Fixture exit protocol: 37 reports a completed runtime/permission worker;
// 39 proves a selected exec continuation ran. The signal suite expects 42 from pause.
// Other nonzero returns identify failed checks and must match validation.c.
// Patterns 0xa5/0x5a and distinct TLS sentinels reveal unchanged, zeroed or
// aliased storage. Page fixtures use the kernel's 4096-byte granule.
extern char **environ;

// A nonzero .tdata initializer and a separate .tbss zero initializer exercise
// both halves of TLS startup; the marker is deliberately unlike later writes.
static _Thread_local volatile unsigned long tls_value = 0x12345678;
static _Thread_local volatile unsigned long tls_zero;

// Separate cold read-only pages: neither copying the file nor starting its
// new image faults these pages in before the backing file is destroyed.
// 8192 bytes span two base pages; distinct markers at bytes 0/8191 check both
// ends after destruction rather than merely verifying the first mapped page.
static const unsigned char snapshot_canary[8192] __attribute__((aligned(4096))) = {[0] = 0x37, [8191] = 0xa9};

static volatile sig_atomic_t delivered;

// Measure through one helper warmed on a dummy mapping, so demand paging of this image's
// code or stack inside the window cannot hide frames the unmap released.
// LONG_MIN reports a failed call; the warm-up itself may see a negative difference.
static __attribute__((noinline)) long pages_freed_by_unmap(void *address, size_t length) {
  const long before = sysconf(_SC_AVPHYS_PAGES);
  if (before < 0 || munmap(address, length)) {
    return LONG_MIN;
  }
  const long after = sysconf(_SC_AVPHYS_PAGES);
  return after < 0 ? LONG_MIN : after - before;
}

static int system_snapshot_runtime(void) {
  struct {
    unsigned long before;
    struct moss_system_info info;
    unsigned long after;
  } result;
  // Distinct nonzero guards expose short or oversized writes to the native ABI.
  memset(&result, 0xa5, sizeof(result));
  if (syscall2(SYS_SYSTEM_INFO, (long)&result.info, sizeof(result.info)) || result.before != 0xa5a5a5a5a5a5a5a5UL ||
      result.after != result.before) {
    return 1;
  }
  struct sysinfo info;
  if (sysinfo(&info) || !info.totalram || !info.mem_unit || info.freeram > info.totalram ||
      info.totalram * info.mem_unit != result.info.memory_total_bytes || !info.procs ||
      sysconf(_SC_PHYS_PAGES) != (long)(result.info.memory_total_bytes / (unsigned long)sysconf(_SC_PAGESIZE))) {
    return 2;
  }
  if (syscall2(SYS_SYSTEM_INFO, (long)&result.info, sizeof(result.info) - 1) != -EINVAL ||
      syscall2(SYS_SYSTEM_INFO, 0, sizeof(result.info)) != -EFAULT ||
      syscall2(SYS_SYSTEM_INFO, -1, sizeof(result.info)) != -EFAULT ||
      syscall2(SYS_SYSTEM_INFO, (long)snapshot_canary, sizeof(result.info)) != -EFAULT) {
    return 3;
  }
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  char *area = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  char *guard = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (area == MAP_FAILED || guard == MAP_FAILED || guard != area + page || munmap(guard, page)) {
    return 4;
  }
  // Half the structure falls into an unmapped page; the kernel must not fault.
  int failed = syscall2(SYS_SYSTEM_INFO, (long)(guard - sizeof(result.info) / 2), sizeof(result.info)) != -EFAULT;
  failed |= syscall2(SYS_SYSTEM_INFO, (long)area, sizeof(result.info)) != 0;
  failed |= munmap(area, page) != 0;
  if (failed) {
    return 5;
  }
  printf("SYSTEM_INFO configured=%lu online=%lu total=%lu free=%lu\n", result.info.cpu_count,
         result.info.online_cpu_count, result.info.memory_total_bytes, result.info.memory_free_bytes);
  return 37;
}

static int system_affinity_runtime(void) {
  cpu_set_t original, one, actual;
  memset(&original, 0xa5, sizeof(original));
  const long configured = sysconf(_SC_NPROCESSORS_CONF), online = sysconf(_SC_NPROCESSORS_ONLN);
  if (configured <= 0 || online <= 0 || online > configured || get_nprocs() != online ||
      get_nprocs_conf() != configured || sched_getaffinity(0, sizeof(original), &original) ||
      CPU_COUNT(&original) != online) {
    return 1;
  }
  unsigned first = 0;
  while (!CPU_ISSET(first, &original)) {
    ++first;
  }
  CPU_ZERO(&one);
  CPU_SET(first, &one);
  if (sched_setaffinity(0, sizeof(one), &one) || sched_getaffinity(0, sizeof(actual), &actual) ||
      CPU_COUNT(&actual) != 1 || !CPU_ISSET(first, &actual) || sysconf(_SC_NPROCESSORS_ONLN) != online ||
      sysconf(_SC_NPROCESSORS_CONF) != configured) {
    return 2;
  }
  uint32_t native;
  if (syscall3(SYS_SCHED_GETAFFINITY, 0, sizeof(native) - 1, (long)&native) != -EINVAL ||
      syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(native) - 1, (long)&native) != -EINVAL ||
      syscall3(SYS_SCHED_GETAFFINITY, 0, sizeof(native), 0) != -EFAULT ||
      syscall3(SYS_SCHED_GETAFFINITY, 0, sizeof(native), -1) != -EFAULT ||
      syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(native), -1) != -EFAULT) {
    return 3;
  }
  CPU_ZERO(&one);
  errno = 0;
  if (sched_setaffinity(0, sizeof(one), &one) != -1 || errno != EINVAL ||
      sched_setaffinity(0, sizeof(original), &original)) {
    return 4;
  }
  return 37;
}

// Both passes must execute the same instructions so a cold code page cannot skew the measured release.
__attribute__((noinline)) static int system_memory_pass(int warmup) {
  enum { pages = 16 };
  const long page_size = sysconf(_SC_PAGESIZE);
  if (page_size <= 0 || (size_t)page_size > SIZE_MAX / pages) {
    return 1;
  }
  // Sixteen touched pages make the change visible without stressing small guests.
  const size_t page = (size_t)page_size;
  const size_t length = page * pages;
  volatile char *area = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  struct sysinfo before, during, after;
  if ((void *)area == MAP_FAILED) {
    return 1;
  }
  const long available_before = sysconf(_SC_AVPHYS_PAGES);
  if (sysinfo(&before)) {
    munmap((void *)area, length);
    return 1;
  }
  for (size_t i = 0; i < length; i += page) {
    area[i] = 1; // Force lazy anonymous pages to become real physical allocations.
  }
  // Keep other libc calls outside the interval measuring release of the sixteen pages.
  const long available = sysconf(_SC_AVPHYS_PAGES);
  int during_status = sysinfo(&during);
  int released = munmap((void *)area, length);
  int snapshot = sysinfo(&after);
  if (during_status || during.totalram != before.totalram || before.freeram < during.freeram ||
      (before.freeram - during.freeram) * before.mem_unit < length) {
    return 2;
  }
  if (available_before <= 0 || available <= 0 || available_before - available < pages ||
      (unsigned long)available > before.freeram * before.mem_unit / page || released || snapshot ||
      after.totalram != before.totalram ||
      (!warmup && (after.freeram < during.freeram || (after.freeram - during.freeram) * after.mem_unit < length))) {
    printf("SYSTEM_MEMORY_FAIL unmap=%d sysinfo=%d available=%ld before=%lu during=%lu after=%lu unit=%u "
           "available_before=%ld warmup=%d\n",
           released, snapshot, available, before.freeram, during.freeram, snapshot ? 0UL : after.freeram,
           before.mem_unit, available_before, warmup);
    return 3;
  }
  if (warmup) {
    return 0;
  }
  printf("SYSTEM_MEMORY before=%lu allocated=%lu released=%lu bytes=%lu\n", before.freeram * before.mem_unit,
         during.freeram * during.mem_unit, after.freeram * after.mem_unit, (unsigned long)length);
  return 37;
}

static int system_memory_runtime(void) {
  int status = system_memory_pass(1);
  return status ? status : system_memory_pass(0);
}

static int capture_system_command(const char *script, char *output, size_t capacity) {
  int fds[2];
  if (pipe(fds)) {
    return -1;
  }
  pid_t child = fork();
  if (!child) {
    close(fds[0]);
    if (dup2(fds[1], STDOUT_FILENO) < 0) {
      _exit(1);
    }
    close(fds[1]);
    char *const args[] = {"busybox", "ash", "-c", (char *)script, NULL};
    execve("/busybox.elf", args, NULL);
    _exit(1);
  }
  close(fds[1]);
  size_t used = 0;
  ssize_t count;
  int overflow = 0;
  // Fixture choice: 128-byte chunks bound scratch stack use; correctness is
  // independent of the chunk size. Drain overflow too, avoiding pipe deadlock.
  char chunk[128];
  while ((count = read(fds[0], chunk, sizeof(chunk))) > 0) {
    if ((size_t)count >= capacity - used) {
      overflow = 1;
    } else {
      memcpy(output + used, chunk, (size_t)count);
      used += (size_t)count;
    }
  }
  output[used] = 0;
  close(fds[0]);
  int status;
  const int reaped = child > 0 && waitpid(child, &status, 0) == child;
  return reaped && count == 0 && !overflow && status == 0 ? 0 : -1;
}

static int system_commands_runtime(void) {
  // One KiB covers free's three formatted lines, including the longest byte totals.
  // The expected CPU output needs at most four 20-digit longs plus newlines;
  // rounding that capacity up to 128 bytes leaves room for the terminating NUL.
  char output[1024], expected[128];
  long configured = sysconf(_SC_NPROCESSORS_CONF), online = sysconf(_SC_NPROCESSORS_ONLN);
  snprintf(expected, sizeof(expected), "%ld\n%ld\n%ld\n1\n", online, configured, online > 1 ? online - 1 : 1);
  // INT_MAX exercises the largest BusyBox --ignore value and its minimum-one rule.
  if (capture_system_command("nproc && nproc --all && nproc --ignore=1 && nproc --ignore=2147483647", output,
                             sizeof(output)) ||
      strcmp(output, expected)) {
    return 1;
  }
  cpu_set_t original, one;
  if (sched_getaffinity(0, sizeof(original), &original) || CPU_COUNT(&original) <= 0) {
    return 2;
  }
  unsigned first = 0;
  while (!CPU_ISSET(first, &original)) {
    ++first;
  }
  CPU_ZERO(&one);
  CPU_SET(first, &one);
  snprintf(expected, sizeof(expected), "1\n%ld\n", configured);
  if (sched_setaffinity(0, sizeof(one), &one) ||
      capture_system_command("nproc && nproc --all", output, sizeof(output)) || strcmp(output, expected) ||
      sched_setaffinity(0, sizeof(original), &original)) {
    return 3;
  }
  struct sysinfo info;
  if (sysinfo(&info)) {
    return 4;
  }
  const char *commands[] = {"free -b", "free", "free -k", "free -m", "free -g"};
  // Binary display units used by BusyBox; default and -k both mean KiB.
  const unsigned long units[] = {1, 1024, 1024, 1024UL * 1024, 1024UL * 1024 * 1024};
  for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
    unsigned long total, used, available, shared, cached, idle;
    if (capture_system_command(commands[i], output, sizeof(output))) {
      return 5;
    }
    char *line = strstr(output, "Mem:");
    if (!line ||
        sscanf(line, "Mem: %lu %lu %lu %lu %lu %lu", &total, &used, &idle, &shared, &cached, &available) != 6 ||
        // Each field is rounded independently by BusyBox's formatter, allowing
        // used + free to differ from total by one display unit.
        total != (info.totalram * info.mem_unit + units[i] / 2) / units[i] || used > total || idle > total ||
        used + idle > total + 1 || total > used + idle + 1 || available != idle || shared || cached ||
        !strstr(output, "Swap:")) {
      return 6;
    }
  }
  if (capture_system_command("free -h", output, sizeof(output)) || !strstr(output, "Mem:") ||
      !strstr(output, "available")) {
    return 7;
  }
  return 37;
}

static int uname_runtime(void) {
  struct {
    unsigned char before[16];
    struct utsname identity;
    unsigned char after[16];
  } result;
  memset(&result, 0xa5, sizeof(result));
  if (uname(&result.identity)) {
    return 1;
  }
#if defined(__aarch64__)
  const char *machine = "aarch64";
#elif defined(__x86_64__)
  const char *machine = "x86_64";
#else
  const char *machine = "riscv64";
#endif
  // The native uname layout has six fixed 65-byte fields (64 chars + NUL).
  // Sixteen-byte guards and 0xa5 fill expose writes beyond or short of that ABI.
  _Static_assert(sizeof(struct utsname) == (size_t)6 * 65, "Moss uname ABI");
  const char *expected[] = {"Moss", "moss", MOSS_TEST_RELEASE, MOSS_TEST_VERSION, machine, ""};
  for (unsigned i = 0; i < 6; ++i) {
    const char *field = (const char *)&result.identity + (size_t)(i * 65);
    size_t length = strlen(expected[i]);
    if (memcmp(field, expected[i], length + 1)) {
      return 2;
    }
    for (size_t j = length + 1; j < 65; ++j) {
      if (field[j]) {
        return 3;
      }
    }
  }
  for (unsigned i = 0; i < sizeof(result.before); ++i) {
    if (result.before[i] != 0xa5 || result.after[i] != 0xa5) {
      return 4;
    }
  }
  struct utsname native;
  memset(&native, 0xa5, sizeof(native));
  if (syscall1(SYS_UNAME, (long)&native) || memcmp(&native, &result.identity, sizeof(native))) {
    return 5;
  }
  if (syscall1(SYS_UNAME, 0) != -EFAULT || syscall1(SYS_UNAME, 1) != -EFAULT || syscall1(SYS_UNAME, -1) != -EFAULT ||
      syscall1(SYS_UNAME, (long)0xffff800000000000UL) != -EFAULT) {
    return 6;
  }
  char *area = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  char *guard = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (area == MAP_FAILED || guard == MAP_FAILED || guard != area + 4096) {
    return 7;
  }
  memset(area, 0xa5, 4096);
  memset(guard, 0xa5, 4096);
  char *across = area + 4096 - sizeof(native) / 2;
  if (syscall1(SYS_UNAME, (long)across) || memcmp(across, &native, sizeof(native)) ||
      (unsigned char)across[-1] != 0xa5 || (unsigned char)across[sizeof(native)] != 0xa5) {
    return 8;
  }
  // Native munmap releases a complete VMA, as in the directory-copyout fixture.
  if (munmap(guard, 4096)) {
    return 9;
  }
  memset(across, 0xa5, sizeof(native) / 2);
  if (syscall1(SYS_UNAME, (long)across) != -EFAULT) {
    return 9;
  }
  for (unsigned i = 0; i < sizeof(native) / 2; ++i) {
    if ((unsigned char)across[i] != 0xa5) {
      return 9;
    }
  }
  if (munmap(area, 4096)) {
    return 9;
  }
  area = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (area == MAP_FAILED || syscall1(SYS_UNAME, (long)area) != -EFAULT || munmap(area, 4096)) {
    return 10;
  }
  // Rejected output pointers must not corrupt the immutable system identity.
  return uname(&native) == 0 && !memcmp(&native, &result.identity, sizeof(native)) ? 0 : 11;
}

// Only the last group grants read access. Preserve the duplicate and the order across fork and exec.
static const gid_t permission_groups[] = {94, 94, 93};

static int permission_groups_match(void) {
  gid_t actual[3] = {0};
  return getgroups(0, NULL) == 3 && getgroups(3, actual) == 3 && !memcmp(actual, permission_groups, sizeof(actual));
}

static int saved_ids_after_exec(void) {
  if (getuid() != 0 || geteuid() != 98 || getgid() != 0 || getegid() != 97) {
    return 36;
  }
  // Real UID 0 cannot clear the inherited list while the effective UID is unprivileged.
  if (!permission_groups_match() || setgroups(0, NULL) != -1 || errno != EPERM || !permission_groups_match()) {
    return 44;
  }
  // Make both saved IDs distinct from the real and effective IDs before fork.
  if (seteuid(0) || setegid(95) || seteuid(96)) {
    return 38;
  }
  pid_t child = fork();
  if (!child) {
    if (getuid() != 0 || geteuid() != 96 || getgid() != 0 || getegid() != 95 || !permission_groups_match()) {
      _exit(40);
    }
    // Real UID 0 alone must not authorize an arbitrary change.
    if (setegid(98) != -1 || errno != EPERM || seteuid(97) != -1 || errno != EPERM) {
      _exit(41);
    }
    if (setegid(97) || seteuid(98) || getegid() != 97 || geteuid() != 98 || getgid() != 0 || getuid() != 0) {
      _exit(42);
    }
    _exit(37);
  }
  int status;
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
    return 43;
  }
  return WEXITSTATUS(status);
}

static int filesystem_permissions_runtime(void) {
  // Directory modes 0555/0777/0700 distinguish search-only, public mutation
  // and owner-only search; file modes 0600/0000 separate owner access from
  // the initial create-open exception. The child drops to UID/GID 99.
  // These exact modes test permission checks, not the default creation mask.
  umask(0);
  if (mkdir("/permission-lock", 0555) || mkdir("/permission-open", 0777) || mkdir("/permission-hidden", 0700) ||
      mkdir("/permission-lock/sub", 0777)) {
    return 1;
  }
  int held = open("/permission-lock/data", O_CREAT | O_EXCL | O_RDWR, 0600);
  int source = open("/permission-open/source", O_CREAT | O_EXCL | O_RDWR, 0);
  if (held < 0 || source < 0 || write(held, "safe", 4) != 4 || close(source) || lseek(held, 0, SEEK_SET) != 0) {
    return 2;
  }
  source = open("/libc_validation.elf", O_RDONLY);
  int program = open("/permission-lock/program", O_CREAT | O_EXCL | O_WRONLY, 0600);
  if (source < 0 || program < 0) {
    return 6;
  }
  char image_buffer[4096];
  ssize_t count;
  while ((count = read(source, image_buffer, sizeof(image_buffer))) > 0) {
    if (write(program, image_buffer, count) != count) {
      return 7;
    }
  }
  if (count < 0 || close(source) || close(program)) {
    return 8;
  }
  if (getgroups(0, NULL) != 0 || setegid(93)) {
    return 45;
  }
  // Group members can read, but must not fall back to the write bit for others.
  const char *group_path = "/permission-lock/group";
  int group_fd = open(group_path, O_CREAT | O_EXCL | O_WRONLY, 0042);
  if (group_fd < 0 || close(group_fd) || setegid(0) || setgroups(3, permission_groups) || !permission_groups_match()) {
    return 46;
  }
  gid_t untouched = 0;
  if (getgroups(1, &untouched) != -1 || errno != EINVAL || untouched != 0) {
    return 47;
  }
  const gid_t invalid[] = {92, (gid_t)-1};
  errno = 0;
  if (setgroups(2, invalid) != -1 || errno != EINVAL || !permission_groups_match()) {
    return 48;
  }
  pid_t child = fork();
  if (!child) {
    if (setegid(98) || seteuid(98) || getuid() != 0 || geteuid() != 98 || getgid() != 0 || getegid() != 98 ||
        access("/permission-lock/data", R_OK) || open("/permission-lock/data", O_RDONLY) != -1 || errno != EACCES) {
      _exit(30);
    }
    // Real root can write, while the effective user gets only supplementary group read access.
    group_fd = open(group_path, O_RDONLY);
    if (group_fd < 0 || close(group_fd) || access(group_path, W_OK) || open(group_path, O_WRONLY) != -1 ||
        errno != EACCES) {
      _exit(51);
    }
    if (faccessat(AT_FDCWD, "permission-lock/data", R_OK, 0) || seteuid(0) || setegid(0)) {
      _exit(32);
    }
    if (setgid(99) || setuid(99) || getuid() != 99 || geteuid() != 99 || getgid() != 99 || getegid() != 99) {
      _exit(10);
    }
    if (setgroups(1, permission_groups) != -1 || errno != EPERM || !permission_groups_match()) {
      _exit(49);
    }
    if (access(group_path, R_OK) || access(group_path, W_OK) != -1 || errno != EACCES) {
      _exit(50);
    }
    char output[1];
    if (capture_system_command("test -r /permission-lock/group && ! test -w /permission-lock/group", output,
                               sizeof(output))) {
      _exit(52);
    }
    if (setuid(0) != -1 || errno != EPERM || setgid(0) != -1 || errno != EPERM || seteuid(0) != -1 || errno != EPERM ||
        setegid(0) != -1 || errno != EPERM || setuid((uid_t)-1) != -1 || errno != EINVAL || setgid((gid_t)-1) != -1 ||
        errno != EINVAL || setuid(99) || setgid(99) || kill(getppid(), 0) != -1 || errno != EPERM) {
      _exit(31);
    }
    char bytes[4];
    // An inherited, already authorized descriptor remains usable after the drop.
    if (read(held, bytes, sizeof(bytes)) != 4 || memcmp(bytes, "safe", 4) || close(held)) {
      _exit(11);
    }
    errno = 0;
    if (open("/permission-lock/data", O_RDONLY) != -1 || errno != EACCES) {
      _exit(12);
    }
    errno = 0;
    if (faccessat(AT_FDCWD, "permission-lock/data", R_OK, 0) != -1 || errno != EACCES) {
      _exit(33);
    }
    errno = 0;
    if (open("/permission-lock/data", O_WRONLY | O_TRUNC) != -1 || errno != EACCES) {
      _exit(13);
    }
    errno = 0;
    if (mkdir("/permission-lock/new-dir", 0700) != -1 || errno != EACCES) {
      _exit(14);
    }
    errno = 0;
    if (open("/permission-lock/new-file", O_CREAT | O_WRONLY, 0600) != -1 || errno != EACCES) {
      _exit(15);
    }
    struct stat metadata;
    memset(&metadata, 0xa5, sizeof(metadata));
    errno = 0;
    if (stat("/permission-hidden/../permission-lock/data", &metadata) != -1 || errno != EACCES) {
      _exit(23);
    }
    for (size_t i = 0; i < sizeof(metadata); ++i) {
      if (((unsigned char *)&metadata)[i] != 0xa5) {
        _exit(23);
      }
    }
    // Stat requires path search, not permission to read the file's contents.
    if (stat("/permission-lock/data", &metadata) || metadata.st_size != 4) {
      _exit(24);
    }
    char *forbidden[] = {"libc_validation", "forbidden-exec", NULL};
    volatile unsigned long canary = 0x12345678;
    errno = 0;
    if (execve("/permission-lock/program", forbidden, NULL) != -1 || errno != EACCES || canary != 0x12345678) {
      _exit(25);
    }
    errno = 0;
    if (execve("/permission-hidden/../libc_validation.elf", forbidden, NULL) != -1 || errno != EACCES ||
        canary != 0x12345678) {
      _exit(25);
    }
    errno = 0;
    if (unlink("/permission-lock/data") != -1 || errno != EACCES) {
      _exit(16);
    }
    errno = 0;
    if (rmdir("/permission-lock/sub") != -1 || errno != EACCES) {
      _exit(17);
    }
    errno = 0;
    if (rename("/permission-lock/data", "/permission-open/moved") != -1 || errno != EACCES) {
      _exit(18);
    }
    errno = 0;
    if (rename("/permission-open/source", "/permission-lock/data") != -1 || errno != EACCES) {
      _exit(19);
    }
    // Namespace changes require parent permissions, not the file's mode bits.
    if (rename("/permission-open/source", "/permission-open/moved") || unlink("/permission-open/moved")) {
      _exit(20);
    }
    int fd = open("/permission-open/new", O_CREAT | O_EXCL | O_RDWR, 0);
    struct stat status;
    if (fd < 0 || write(fd, "user", 4) != 4 || fstat(fd, &status) || status.st_uid != 99 || status.st_gid != 99 ||
        (status.st_mode & 0777) || close(fd)) {
      _exit(21);
    }
    errno = 0;
    if (open("/permission-open/new", O_RDONLY) != -1 || errno != EACCES || unlink("/permission-open/new") ||
        mkdir("/permission-open/new-dir", 0700) || rmdir("/permission-open/new-dir")) {
      _exit(22);
    }
    pid_t peer = fork();
    if (!peer) {
      _exit(getuid() == 99 && geteuid() == 99 && getgid() == 99 && getegid() == 99 ? 37 : 26);
    }
    int peer_status = 0;
    if (peer < 0 || waitpid(peer, &peer_status, 0) != peer || peer_status != (37 << 8)) {
      _exit(26);
    }
    char *after_exec[] = {"libc_validation", "credentials-after-exec", NULL};
    execve("/libc_validation.elf", after_exec, NULL);
    _exit(27);
  }
  int status = 0;
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
    return 3;
  }
  if (WEXITSTATUS(status) != 37) {
    return WEXITSTATUS(status);
  }
  // Root also needs at least one execute bit on a regular executable file.
  child = fork();
  if (!child) {
    char *forbidden[] = {"libc_validation", "forbidden-exec", NULL};
    errno = 0;
    if (execve("/permission-lock/program", forbidden, NULL) != -1 || errno != EACCES) {
      _exit(28);
    }
    if (setegid(97) || seteuid(98)) {
      _exit(34);
    }
    char *args[] = {"libc_validation", "saved-ids-after-exec", NULL};
    execve("/libc_validation.elf", args, NULL);
    _exit(35);
  }
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
    return 28;
  }
  if (WEXITSTATUS(status) != 37) {
    return WEXITSTATUS(status);
  }
  if (!permission_groups_match() || setgroups(0, NULL) || getgroups(0, NULL) != 0 || unlink(group_path)) {
    return 52;
  }
  char bytes[4];
  struct stat metadata;
  if (getuid() || geteuid() || getgid() || getegid() || stat("/permission-lock/data", &metadata) ||
      metadata.st_size != 4 || lseek(held, 0, SEEK_SET) != 0 || read(held, bytes, sizeof(bytes)) != 4 ||
      memcmp(bytes, "safe", 4) || close(held)) {
    return 4;
  }
  if (unlink("/permission-lock/data") || unlink("/permission-lock/program") || rmdir("/permission-lock/sub") ||
      rmdir("/permission-lock") || rmdir("/permission-open") || rmdir("/permission-hidden")) {
    return 5;
  }
  return 37;
}

static int mode_bits(const char *path) {
  struct stat status;
  return stat(path, &status) || (!S_ISREG(status.st_mode) && !S_ISDIR(status.st_mode)) ? -1
                                                                                       : (int)(status.st_mode & 07777);
}

static int owner_matches(const char *path, uid_t uid, gid_t gid, int mode) {
  struct stat status;
  return !stat(path, &status) && status.st_uid == uid && status.st_gid == gid && (int)(status.st_mode & 07777) == mode;
}

static int wait_exit(pid_t child) {
  int status;
  return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Run an image as UID/GID 99. "ruid:euid:rgid:egid" names the IDs the new image must observe.
static int setid_probe(const char *path, const char *expected) {
  pid_t child = fork();
  if (!child) {
    char *args[] = {"mode-probe", "setid-after-exec", (char *)expected, NULL};
    if (!setgid(99) && !setuid(99)) {
      execve(path, args, NULL);
    }
    _exit(61);
  }
  return wait_exit(child);
}

static int setid_after_exec(const char *expected) {
  unsigned ruid, euid, rgid, egid;
  if (sscanf(expected, "%u:%u:%u:%u", &ruid, &euid, &rgid, &egid) != 4 || getuid() != ruid || geteuid() != euid ||
      getgid() != rgid || getegid() != egid) {
    return 63;
  }
  // Exec saves the new effective IDs, so each can be dropped to the real ID and regained.
  return setegid(rgid) || setegid(egid) || seteuid(ruid) || seteuid(euid) || geteuid() != euid ? 64 : 37;
}

static int file_modes_unprivileged(void) {
  if (setgid(99) || setuid(99)) {
    return 80;
  }
  // The owner may change mode bits, but S_ISGID needs membership in the file's group (98).
  if (chmod("/mode-file", 02755) || mode_bits("/mode-file") != 0755) {
    return 81;
  }
  errno = 0;
  if (chown("/mode-file", (uid_t)-1, 97) != -1 || errno != EPERM) {
    return 82;
  }
  errno = 0;
  if (chown("/mode-file", 100, (gid_t)-1) != -1 || errno != EPERM || !owner_matches("/mode-file", 99, 98, 0755)) {
    return 83;
  }
  if (chown("/mode-file", (uid_t)-1, 99) || chmod("/mode-file", 06777) || !owner_matches("/mode-file", 99, 99, 06777)) {
    return 84;
  }
  // An unprivileged write or truncation removes S_ISUID, and S_ISGID while group execute is set.
  int writer = open("/mode-file", O_WRONLY);
  if (writer < 0 || write(writer, "x", 1) != 1 || mode_bits("/mode-file") != 0777) {
    return 85;
  }
  if (fchmod(writer, 06777) || ftruncate(writer, 0) || mode_bits("/mode-file") != 0777) {
    return 86;
  }
  if (fchmod(writer, 02764) || write(writer, "y", 1) != 1 || mode_bits("/mode-file") != 02764 || close(writer)) {
    return 87;
  }
  int reader = open("/mode-root", O_RDONLY);
  errno = 0;
  if (reader < 0 || chmod("/mode-root", 0777) != -1 || errno != EPERM) {
    return 88;
  }
  errno = 0;
  if (fchmod(reader, 0777) != -1 || errno != EPERM || fchown(reader, 99, 99) != -1 || errno != EPERM ||
      mode_bits("/mode-root") != 0644 || close(reader)) {
    return 89;
  }
  return 37;
}

static int copy_image(const char *source_path, const char *target_path) {
  int source = open(source_path, O_RDONLY);
  int target = open(target_path, O_WRONLY | O_CREAT | O_EXCL, 0755);
  char buffer[4096];
  ssize_t count = source < 0 || target < 0 ? -1 : 0;
  while (count >= 0 && (count = read(source, buffer, sizeof(buffer))) > 0) {
    if (write(target, buffer, count) != count) {
      count = -1;
    }
  }
  return count == 0 && !close(source) && !close(target);
}

static int file_modes_runtime(void) {
  // A fresh process inherits the kernel's initial mask; fork inherits it and exec keeps it.
  if (umask(077) != 022 || umask(022) != 077) {
    return 1;
  }
  int fd = open("/mode-file", O_CREAT | O_EXCL | O_RDWR, 0666);
  if (fd < 0 || mode_bits("/mode-file") != 0644 || mkdir("/mode-dir", 07777) || mode_bits("/mode-dir") != 01755) {
    return 2;
  }
  pid_t child = fork();
  if (!child) {
    char *args[] = {"libc_validation", "umask-after-exec", NULL};
    if (umask(027) == 022) {
      execve("/libc_validation.elf", args, NULL);
    }
    _exit(70);
  }
  if (wait_exit(child) != 39 || umask(022) != 022) {
    return 3;
  }
  // Root keeps the file type and every requested permission and set-ID bit.
  struct stat status;
  if (chmod("/mode-file", 07777) || mode_bits("/mode-file") != 07777 || fchmod(fd, 0600) || fstat(fd, &status) ||
      !S_ISREG(status.st_mode) || (status.st_mode & 07777) != 0600) {
    return 4;
  }
  // -1 keeps a field. A new owner clears S_ISUID, and S_ISGID while group execute is set.
  if (fchmod(fd, 06755) || chown("/mode-file", 4242, (gid_t)-1) || !owner_matches("/mode-file", 4242, 0, 0755)) {
    return 5;
  }
  if (fchmod(fd, 02644) || fchown(fd, (uid_t)-1, 4243) || !owner_matches("/mode-file", 4242, 4243, 02644)) {
    return 6;
  }
  if (chmod("/mode-dir", 02755) || chown("/mode-dir", 99, 99) || !owner_matches("/mode-dir", 99, 99, 02755)) {
    return 7;
  }
  errno = 0;
  if (chmod("/mode-missing", 0600) != -1 || errno != ENOENT || fchmod(-1, 0600) != -1 || errno != EBADF) {
    return 8;
  }
  errno = 0;
  if (fchmodat(AT_FDCWD, "/mode-file", 0600, AT_SYMLINK_NOFOLLOW) != -1 || errno != ENOTSUP ||
      mode_bits("/mode-file") != 02644) {
    return 9;
  }
  int root_file = open("/mode-root", O_CREAT | O_EXCL | O_WRONLY, 0644);
  if (root_file < 0 || close(root_file) || chown("/mode-file", 99, 98) || chmod("/mode-file", 0666)) {
    return 10;
  }
  child = fork();
  if (!child) {
    _exit(file_modes_unprivileged());
  }
  if (wait_exit(child) != 37) {
    return 11;
  }
  // Writes through root's effective identity keep both set-ID bits.
  if (chmod("/mode-file", 06777) || write(fd, "z", 1) != 1 || mode_bits("/mode-file") != 06777 || close(fd)) {
    return 12;
  }
  // S_ISUID and S_ISGID with group execute select both effective and saved IDs.
  if (!copy_image("/libc_validation.elf", "/mode-setid.elf") || chown("/mode-setid.elf", 4242, 4243) ||
      chmod("/mode-setid.elf", 06755) || setid_probe("/mode-setid.elf", "99:4242:99:4243") != 37) {
    return 20;
  }
  // S_ISGID without group execute leaves the group unchanged.
  if (chmod("/mode-setid.elf", 06745) || setid_probe("/mode-setid.elf", "99:4242:99:99") != 37) {
    return 21;
  }
  if (chmod("/mode-setid.elf", 0755) || setid_probe("/mode-setid.elf", "99:99:99:99") != 37) {
    return 22;
  }
  if (unlink("/mode-setid.elf") || unlink("/mode-root") || unlink("/mode-file") || rmdir("/mode-dir")) {
    return 23;
  }
  return 37;
}

static int time_equals(struct timespec time, time_t seconds, long nanoseconds) {
  return time.tv_sec == seconds && time.tv_nsec == nanoseconds;
}

static int time_at_least(struct timespec time, struct timespec floor) {
  return time.tv_sec > floor.tv_sec || (time.tv_sec == floor.tv_sec && time.tv_nsec >= floor.tv_nsec);
}

static int set_clock(time_t seconds, struct timespec *now) {
  const struct timespec value = {seconds, 0};
  return !clock_settime(CLOCK_REALTIME, &value) && !clock_gettime(CLOCK_REALTIME, now);
}

static int file_times_unprivileged(void) {
  const struct timespec value = {1, 0};
  struct timespec stamps[2] = {{5, 0}, {6, 0}};
  if (setgid(99) || setuid(99)) {
    return 80;
  }
  // Only root sets the clock. Write access allows "now" for both times, but nothing else.
  errno = 0;
  if (clock_settime(CLOCK_REALTIME, &value) != -1 || errno != EPERM || utimensat(AT_FDCWD, "/time-file", NULL, 0)) {
    return 81;
  }
  errno = 0;
  if (utimensat(AT_FDCWD, "/time-file", stamps, 0) != -1 || errno != EPERM) {
    return 82;
  }
  stamps[0].tv_nsec = UTIME_NOW;
  stamps[1].tv_nsec = UTIME_OMIT;
  errno = 0;
  if (utimensat(AT_FDCWD, "/time-file", stamps, 0) != -1 || errno != EPERM) {
    return 83;
  }
  errno = 0;
  if (utimensat(AT_FDCWD, "/time-root", NULL, 0) != -1 || errno != EACCES) {
    return 84;
  }
  return 37;
}

static int file_times_runtime(void) {
  // Wall-clock time starts at the epoch on each boot and advances with the monotonic clock.
  struct timespec now, later, stamps[2];
  if (clock_gettime(CLOCK_REALTIME, &now) || now.tv_sec > 3600) {
    return 1;
  }
  const time_t base = 1893553445; // 2030-01-02T03:04:05Z
  struct timeval wall;
  if (!set_clock(base, &now) || now.tv_sec < base || now.tv_sec > base + 60 || time(NULL) < base ||
      gettimeofday(&wall, NULL) || wall.tv_sec < base) {
    return 2;
  }
  const struct timespec bad = {base, 1000000000};
  errno = 0;
  if (clock_settime(CLOCK_MONOTONIC, &now) != -1 || errno != EINVAL || clock_settime(CLOCK_REALTIME, &bad) != -1 ||
      errno != EINVAL) {
    return 3;
  }
  // A new file starts with the current time in all three fields.
  struct stat status;
  int fd = open("/time-file", O_CREAT | O_EXCL | O_RDWR, 0644);
  if (fd < 0 || fstat(fd, &status) || !time_at_least(status.st_mtim, now) ||
      !time_equals(status.st_atim, status.st_mtim.tv_sec, status.st_mtim.tv_nsec) ||
      !time_equals(status.st_ctim, status.st_mtim.tv_sec, status.st_mtim.tv_nsec)) {
    return 4;
  }
  // Explicit times are exact. UTIME_OMIT keeps a field and UTIME_NOW reads the clock.
  stamps[0] = (struct timespec){1000, 1};
  stamps[1] = (struct timespec){2000, 2};
  if (utimensat(AT_FDCWD, "/time-file", stamps, 0) || stat("/time-file", &status) ||
      !time_equals(status.st_atim, 1000, 1) || !time_equals(status.st_mtim, 2000, 2) ||
      !time_at_least(status.st_ctim, now)) {
    return 5;
  }
  stamps[0].tv_nsec = UTIME_OMIT;
  stamps[1].tv_nsec = UTIME_NOW;
  if (futimens(fd, stamps) || fstat(fd, &status) || !time_equals(status.st_atim, 1000, 1) ||
      !time_at_least(status.st_mtim, now)) {
    return 6;
  }
  stamps[0] = (struct timespec){1, -1};
  errno = 0;
  if (futimens(fd, stamps) != -1 || errno != EINVAL) {
    return 7;
  }
  // Writes update data and status times. Reads follow relatime: an access time older than
  // the last change is refreshed once, then left alone.
  stamps[0] = stamps[1] = (struct timespec){3000, 0};
  if (futimens(fd, stamps) || !set_clock(base + 100, &now) || write(fd, "x", 1) != 1 || fstat(fd, &status) ||
      !time_equals(status.st_atim, 3000, 0) || !time_at_least(status.st_mtim, now) ||
      !time_at_least(status.st_ctim, now)) {
    return 8;
  }
  char byte;
  struct stat accessed;
  if (pread(fd, &byte, 1, 0) != 1 || fstat(fd, &accessed) || !time_at_least(accessed.st_atim, now) ||
      !set_clock(base + 200, &later) || pread(fd, &byte, 1, 0) != 1 || fstat(fd, &status) ||
      !time_equals(status.st_atim, accessed.st_atim.tv_sec, accessed.st_atim.tv_nsec)) {
    return 9;
  }
  // Mode changes and truncation: the first changes only ctime, the second both data times.
  stamps[0] = stamps[1] = (struct timespec){4000, 0};
  if (futimens(fd, stamps) || !set_clock(base + 300, &now) || fchmod(fd, 0666) || fstat(fd, &status) ||
      !time_equals(status.st_mtim, 4000, 0) || !time_at_least(status.st_ctim, now) || ftruncate(fd, 0) ||
      fstat(fd, &status) || !time_at_least(status.st_mtim, now)) {
    return 10;
  }
  // Entry creation and removal update the directory's modification time.
  stamps[0] = stamps[1] = (struct timespec){5000, 0};
  if (mkdir("/time-dir", 0755) || utimensat(AT_FDCWD, "/time-dir", stamps, 0) || !set_clock(base + 400, &now) ||
      mkdir("/time-dir/child", 0755) || stat("/time-dir", &status) || !time_at_least(status.st_mtim, now) ||
      utimensat(AT_FDCWD, "/time-dir", stamps, 0) || rmdir("/time-dir/child") || stat("/time-dir", &status) ||
      !time_at_least(status.st_mtim, now)) {
    return 11;
  }
  int root_file = open("/time-root", O_CREAT | O_EXCL | O_WRONLY, 0644);
  if (root_file < 0 || close(root_file)) {
    return 12;
  }
  pid_t child = fork();
  if (!child) {
    _exit(file_times_unprivileged());
  }
  if (wait_exit(child) != 37 || close(fd) || unlink("/time-file") || unlink("/time-root") || rmdir("/time-dir")) {
    return 13;
  }
  return 37;
}

static int same_file(const char *path, const struct stat *expected) {
  struct stat status;
  return !stat(path, &status) && status.st_ino == expected->st_ino && status.st_dev == expected->st_dev;
}

static int has_link_entry(const char *name) {
  DIR *dir = opendir("/");
  struct dirent *entry;
  int found = 0;
  while (dir && (entry = readdir(dir))) {
    found |= !strcmp(entry->d_name, name) && entry->d_type == DT_LNK;
  }
  return dir && !closedir(dir) && found;
}

static int link_chain(int count) {
  char name[32], target[32];
  for (int i = 0; i < count; ++i) {
    snprintf(name, sizeof(name), "/link-chain/c%d", i);
    if (i) {
      snprintf(target, sizeof(target), "c%d", i - 1);
    } else {
      strcpy(target, "/link-hard");
    }
    if (symlink(target, name)) {
      return 0;
    }
  }
  return 1;
}

static int links_runtime(void) {
  // Hard links share one inode; unlink removes one name and keeps the data.
  struct stat file, status;
  int fd = open("/link-file", O_CREAT | O_EXCL | O_RDWR, 0644);
  if (fd < 0 || write(fd, "moss", 4) != 4 || link("/link-file", "/link-hard") || stat("/link-hard", &file) ||
      file.st_nlink != 2 || !same_file("/link-file", &file)) {
    return 1;
  }
  if (rename("/link-file", "/link-hard") || !same_file("/link-file", &file) || unlink("/link-file") ||
      fstat(fd, &status) || status.st_nlink != 1 || stat("/link-hard", &status) || status.st_size != 4) {
    return 2;
  }
  errno = 0;
  if (mkdir("/link-dir", 0755) || link("/link-dir", "/link-x") != -1 || errno != EPERM) {
    return 3;
  }
  errno = 0;
  if (link("/link-hard", "/link-dir") != -1 || errno != EEXIST || link("/dev/null", "/link-x") != -1 ||
      errno != EXDEV) {
    return 4;
  }
  // Absolute and relative targets, including one that leaves its directory.
  char target[16];
  if (symlink("/link-hard", "/link-abs") || symlink("link-abs", "/link-rel") ||
      symlink("../link-hard", "/link-dir/up") || readlink("/link-rel", target, sizeof(target)) != 8 ||
      memcmp(target, "link-abs", 8) || readlink("/link-abs", target, 3) != 3 || memcmp(target, "/li", 3)) {
    return 5;
  }
  errno = 0;
  if (readlink("/link-hard", target, sizeof(target)) != -1 || errno != EINVAL) {
    return 6;
  }
  if (!same_file("/link-rel", &file) || !same_file("/link-dir/up", &file) || lstat("/link-rel", &status) ||
      !S_ISLNK(status.st_mode) || status.st_size != 8 || (status.st_mode & 07777) != 0777 ||
      !has_link_entry("link-rel")) {
    return 7;
  }
  char data[4];
  int via = open("/link-rel", O_RDONLY);
  if (via < 0 || read(via, data, 4) != 4 || memcmp(data, "moss", 4) || close(via)) {
    return 8;
  }
  errno = 0;
  if (open("/link-rel", O_RDONLY | O_NOFOLLOW) != -1 || errno != ELOOP) {
    return 9;
  }
  // Directory links: later components and ".." use the physical tree.
  char cwd[32];
  if (symlink("/link-dir", "/link-to-dir") || !same_file("/link-to-dir/up", &file) || lstat("/link-to-dir/", &status) ||
      !S_ISDIR(status.st_mode) || chdir("/link-to-dir") || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/link-dir") ||
      chdir("..") || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/")) {
    return 10;
  }
  // Forty links resolve; the forty-first and a cycle fail with ELOOP.
  errno = 0;
  if (mkdir("/link-chain", 0755) || !link_chain(41) || !same_file("/link-chain/c39", &file) ||
      stat("/link-chain/c40", &status) != -1 || errno != ELOOP) {
    return 11;
  }
  errno = 0;
  if (symlink("/link-loop-b", "/link-loop-a") || symlink("/link-loop-a", "/link-loop-b") ||
      stat("/link-loop-a", &status) != -1 || errno != ELOOP) {
    return 12;
  }
  // O_CREAT creates the file a dangling link names; O_EXCL treats the link as existing.
  errno = 0;
  if (symlink("/link-new", "/link-dangling") || open("/link-dangling", O_CREAT | O_EXCL | O_WRONLY, 0644) != -1 ||
      errno != EEXIST) {
    return 13;
  }
  int created = open("/link-dangling", O_CREAT | O_WRONLY, 0644);
  if (created < 0 || close(created) || stat("/link-new", &status) || !S_ISREG(status.st_mode)) {
    return 14;
  }
  // Removal and rename act on the link itself; a trailing slash rejects it.
  errno = 0;
  if (rmdir("/link-to-dir") != -1 || errno != ENOTDIR || rmdir("/link-to-dir/") != -1 || errno != ENOTDIR) {
    return 15;
  }
  if (rename("/link-to-dir", "/link-moved") || lstat("/link-moved", &status) || !S_ISLNK(status.st_mode) ||
      stat("/link-dir", &status) || !S_ISDIR(status.st_mode)) {
    return 16;
  }
  // lchown and AT_SYMLINK_NOFOLLOW change the link; chown follows it.
  struct timespec stamps[2] = {{10, 0}, {20, 0}};
  if (lchown("/link-moved", 4242, 4243) || lstat("/link-moved", &status) || status.st_uid != 4242 ||
      stat("/link-dir", &status) || status.st_uid != 0 ||
      utimensat(AT_FDCWD, "/link-moved", stamps, AT_SYMLINK_NOFOLLOW) || lstat("/link-moved", &status) ||
      status.st_mtim.tv_sec != 20 || stat("/link-moved", &status) || status.st_mtim.tv_sec == 20) {
    return 17;
  }
  // Exec follows a link to an image.
  pid_t child = fork();
  if (!child) {
    char *args[] = {"libc_validation", "umask-after-exec", NULL};
    if (umask(027) == 022 && !symlink("/libc_validation.elf", "/link-exec")) {
      execve("/link-exec", args, NULL);
    }
    _exit(70);
  }
  if (wait_exit(child) != 39 || close(fd)) {
    return 18;
  }
  const char *names[] = {"/link-hard",   "/link-abs",    "/link-rel",      "/link-dir/up", "/link-moved",
                         "/link-loop-a", "/link-loop-b", "/link-dangling", "/link-new",    "/link-exec"};
  for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
    if (unlink(names[i])) {
      return 19;
    }
  }
  for (int i = 0; i < 41; ++i) {
    snprintf(cwd, sizeof(cwd), "/link-chain/c%d", i);
    if (unlink(cwd)) {
      return 20;
    }
  }
  return rmdir("/link-chain") || rmdir("/link-dir") ? 21 : 37;
}

static int flush_runtime(void) {
  // Volatile files have nothing to write back; pipes and devices still reject a flush (ADR-0077).
  int fd = open("/flush-file", O_CREAT | O_EXCL | O_RDWR, 0644);
  int dir = open("/", O_RDONLY);
  int null = open("/dev/null", O_WRONLY);
  int pipes[2];
  if (fd < 0 || dir < 0 || null < 0 || pipe(pipes) || write(fd, "moss", 4) != 4 || fsync(fd) || fdatasync(fd) ||
      fsync(dir)) {
    return 1;
  }
  errno = 0;
  if (fsync(pipes[0]) != -1 || errno != EINVAL || fdatasync(null) != -1 || errno != EINVAL) {
    return 2;
  }
  errno = 0;
  if (fsync(-1) != -1 || errno != EBADF) {
    return 3;
  }
  sync();
  // A shared mapping already uses the file's pages. Flag and alignment errors come first.
  char *map = ftruncate(fd, 4096) ? MAP_FAILED : mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (map == MAP_FAILED) {
    return 4;
  }
  map[0] = 'M';
  char data = 0;
  if (msync(map, 4096, MS_SYNC) || msync(map, 4096, MS_ASYNC | MS_INVALIDATE) || msync(map, 0, MS_SYNC) ||
      pread(fd, &data, 1, 0) != 1 || data != 'M') {
    return 5;
  }
  errno = 0;
  if (msync(map, 4096, MS_SYNC | MS_ASYNC) != -1 || errno != EINVAL || msync(map + 1, 1, MS_SYNC) != -1 ||
      errno != EINVAL || msync(map, 4096, 8) != -1 || errno != EINVAL) {
    return 6;
  }
  errno = 0;
  if (munmap(map, 4096) || msync(map, 4096, MS_SYNC) != -1 || errno != ENOMEM) {
    return 7;
  }
  return close(fd) || close(dir) || close(null) || close(pipes[0]) || close(pipes[1]) || unlink("/flush-file") ? 8 : 37;
}

static int limit_is(int resource, rlim_t soft, rlim_t hard) {
  struct rlimit limit;
  return !getrlimit(resource, &limit) && limit.rlim_cur == soft && limit.rlim_max == hard;
}

static long user_usec(int who) {
  struct rusage usage;
  return getrusage(who, &usage) || usage.ru_stime.tv_sec || usage.ru_stime.tv_usec
             ? -1
             : usage.ru_utime.tv_sec * 1000000L + usage.ru_utime.tv_usec;
}

static int resource_limits_runtime(void) {
  // Defaults: 256 descriptors, no core dumps, the 8 MiB stack reservation and no other limits (ADR-0078).
  struct rlimit limit;
  errno = 0;
  if (!limit_is(RLIMIT_NOFILE, 256, 256) || !limit_is(RLIMIT_CORE, 0, 0) || !limit_is(RLIMIT_STACK, 8 << 20, 8 << 20) ||
      !limit_is(RLIMIT_CPU, RLIM_INFINITY, RLIM_INFINITY) || getrlimit(99, &limit) != -1 || errno != EINVAL) {
    return 1;
  }
  // Unenforced limits accept only their current values.
  limit = (struct rlimit){RLIM_INFINITY, RLIM_INFINITY};
  errno = 0;
  if (setrlimit(RLIMIT_CPU, &limit)) {
    return 2;
  }
  limit.rlim_cur = 10;
  errno = 0;
  if (setrlimit(RLIMIT_CPU, &limit) != -1 || errno != EINVAL) {
    return 2;
  }
  // A lower soft limit bounds new descriptor numbers and keeps open ones.
  limit = (struct rlimit){16, 64};
  if (dup2(0, 200) != 200 || setrlimit(RLIMIT_NOFILE, &limit) || !limit_is(RLIMIT_NOFILE, 16, 64)) {
    return 3;
  }
  int last = -1, fd;
  while ((fd = open("/dev/null", O_RDONLY)) >= 0) {
    last = fd;
  }
  if (errno != EMFILE || last != 15 || fcntl(200, F_GETFD) < 0) {
    return 4;
  }
  errno = 0;
  if (fcntl(0, F_DUPFD, 16) != -1 || errno != EINVAL || dup2(0, 16) != -1 || errno != EBADF) {
    return 5;
  }
  // Fork inherits the limit and exec keeps it. Only root raises the hard value.
  pid_t child = fork();
  if (!child) {
    struct rlimit raised = {16, 128};
    char *args[] = {"libc_validation", "rlimit-after-exec", NULL};
    if (!setuid(99) && setrlimit(RLIMIT_NOFILE, &raised) == -1 && errno == EPERM) {
      execve("/libc_validation.elf", args, NULL);
    }
    _exit(70);
  }
  if (wait_exit(child) != 39) {
    return 6;
  }
  limit = (struct rlimit){32, 16};
  errno = 0;
  if (setrlimit(RLIMIT_NOFILE, &limit) != -1 || errno != EINVAL) {
    return 7;
  }
  limit = (struct rlimit){256, 257};
  errno = 0;
  if (setrlimit(RLIMIT_NOFILE, &limit) != -1 || errno != EPERM) {
    return 8;
  }
  limit = (struct rlimit){256, 256};
  for (fd = 3; fd <= last; ++fd) {
    close(fd);
  }
  if (close(200) || setrlimit(RLIMIT_NOFILE, &limit) || !limit_is(RLIMIT_NOFILE, 256, 256)) {
    return 9;
  }
  // A reaped child adds its charged CPU to the parent's child usage; system time stays zero.
  const long before = user_usec(RUSAGE_CHILDREN);
  child = fork();
  if (!child) {
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    do {
      clock_gettime(CLOCK_MONOTONIC, &now);
    } while (user_usec(RUSAGE_SELF) < 20000 && now.tv_sec - start.tv_sec < 20);
    _exit(user_usec(RUSAGE_SELF) >= 20000 ? 0 : 71);
  }
  struct tms usage;
  if (before < 0 || wait_exit(child) != 0 || user_usec(RUSAGE_CHILDREN) < before + 20000 ||
      user_usec(RUSAGE_SELF) <= 0 || times(&usage) <= 0 || usage.tms_cutime < 2 || usage.tms_cstime) {
    return 10;
  }
  errno = 0;
  return getrusage(1, &(struct rusage){0}) != -1 || errno != EINVAL || sysconf(_SC_CLK_TCK) != 100 ? 11 : 37;
}

static int terminal_mode_matches(int fd, const struct termios *expected) {
  struct termios actual;
  return !tcgetattr(fd, &actual) && actual.c_iflag == expected->c_iflag && actual.c_oflag == expected->c_oflag &&
         actual.c_cflag == expected->c_cflag && actual.c_lflag == expected->c_lflag &&
         !memcmp(actual.c_cc, expected->c_cc, sizeof(actual.c_cc));
}

static int terminal_flush_fails(int fd, int selector, int expected) {
  errno = 0;
  return tcflush(fd, selector) == -1 && errno == expected;
}

static const int terminal_actions[] = {TCSANOW, TCSADRAIN, TCSAFLUSH};

static int terminal_modes(int input, int console, int duplicate, const struct termios *original) {
  struct termios mode = *original;
  mode.c_lflag = ICANON;
  if (tcsetattr(console, TCSANOW, &mode) || !terminal_mode_matches(duplicate, &mode) ||
      !terminal_mode_matches(input, &mode)) {
    return 13;
  }
  mode.c_lflag = 0;
  if (tcsetattr(duplicate, TCSANOW, &mode) || !terminal_mode_matches(console, &mode) ||
      !terminal_mode_matches(input, &mode)) {
    return 13;
  }
  if (tcflush(input, TCIFLUSH) || !terminal_mode_matches(duplicate, &mode)) {
    return 12;
  }
  if (!terminal_flush_fails(console, TCOFLUSH, ENOTSUP) || !terminal_flush_fails(console, TCIOFLUSH, ENOTSUP) ||
      !terminal_flush_fails(input, -1, EINVAL) || !terminal_mode_matches(input, &mode)) {
    return 14;
  }
  if (tcdrain(console) || !terminal_mode_matches(input, &mode)) {
    return 12;
  }
  // Both deferred changes flip all three flags between nondefault modes.
  struct termios drained = *original;
  drained.c_iflag = 0;
  if (tcsetattr(console, TCSADRAIN, &drained) || !terminal_mode_matches(duplicate, &drained) ||
      !terminal_mode_matches(input, &drained)) {
    return 13;
  }
  if (tcsetattr(duplicate, TCSAFLUSH, &mode) || !terminal_mode_matches(console, &mode) ||
      !terminal_mode_matches(input, &mode)) {
    return 13;
  }
  mode.c_iflag = 0;
  if (tcsetattr(input, TCSANOW, &mode) || !terminal_mode_matches(duplicate, &mode)) {
    return 13;
  }

  // Each rejected request also tries to re-enable all three flags, exposing partial updates.
  errno = 0;
  if (tcsetattr(console, -1, original) != -1 || errno != EINVAL || !terminal_mode_matches(input, &mode)) {
    return 14;
  }
  struct termios invalid[] = {*original, *original, *original, *original, *original, *original, *original, *original};
  invalid[0].c_iflag |= IXON;
  invalid[1].c_oflag = OPOST;
  invalid[2].c_cflag = CS7;
  invalid[3].c_lflag |= ISIG;
  invalid[4].c_cc[VMIN] = 0;
  invalid[5].c_cc[VTIME] = 1;
  invalid[6].c_cc[VEOF] = 0;
  invalid[7].c_cc[VKILL] = 0;
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
    for (size_t j = 0; j < sizeof(terminal_actions) / sizeof(terminal_actions[0]); ++j) {
      errno = 0;
      if (tcsetattr(console, terminal_actions[j], &invalid[i]) != -1 || errno != EINVAL ||
          !terminal_mode_matches(input, &mode)) {
        return 14;
      }
    }
  }
  return 0;
}

static int terminal_fd_fails(int fd, int expected, const struct termios *valid) {
  struct termios mode;
  errno = 0;
  if (isatty(fd) || errno != expected) {
    return 0;
  }
  errno = 0;
  if (tcgetattr(fd, &mode) != -1 || errno != expected) {
    return 0;
  }
  for (size_t i = 0; i < sizeof(terminal_actions) / sizeof(terminal_actions[0]); ++i) {
    errno = 0;
    if (tcsetattr(fd, terminal_actions[i], valid) != -1 || errno != expected) {
      return 0;
    }
  }
  errno = 0;
  return tcdrain(fd) == -1 && errno == expected && terminal_flush_fails(fd, TCIFLUSH, expected);
}

static int terminal_runtime(void) {
  int input = open("/dev/console", O_RDONLY | O_NONBLOCK);
  if (input < 0) {
    return 12;
  }
  char byte;
  if (read(input, &byte, 1) != -1 || errno != EAGAIN) {
    close(input);
    return 12;
  }
  int console = open("/dev/console", O_WRONLY);
  if (console < 0) {
    close(input);
    return 1;
  }
  // Choose a high valid fd (200 < native MAX_FDS 256) to exercise descriptor
  // identity separately from stdio and the just-opened console slot.
  int duplicate = fcntl(console, F_DUPFD, 200);
  int error = 0;
  struct termios original;
  if (duplicate < 200) {
    error = 2;
  } else if (tcgetattr(input, &original) || original.c_iflag != ICRNL || original.c_oflag || original.c_cflag != CS8 ||
             original.c_lflag != (ECHO | ICANON) || original.c_cc[VMIN] != 1 || original.c_cc[VTIME] != 0 ||
             original.c_cc[VEOF] != 4 || original.c_cc[VKILL] != 0x15) {
    error = 13;
  } else {
    error = terminal_modes(input, console, duplicate, &original);
    if ((tcsetattr(console, TCSANOW, &original) || !terminal_mode_matches(input, &original)) && !error) {
      error = 15;
    }
  }
  if (close(input) && !error) {
    error = 12;
  }
  if (close(console) && !error) {
    error = 2;
  }
  if (error || isatty(duplicate) != 1) {
    if (duplicate >= 0) {
      close(duplicate);
    }
    return error ? error : 2;
  }
  // Native commands are 32-bit, descriptors remain full-width, and this
  // query takes no payload. Rejected requests must leave the stream usable.
  if (syscall3(SYS_IOCTL, (1L << 32) + duplicate, MOSS_IOCTL_ISATTY, 0) != -EBADF ||
      syscall3(SYS_IOCTL, duplicate, (1L << 32) | MOSS_IOCTL_ISATTY, 0) != -EINVAL ||
      syscall3(SYS_IOCTL, duplicate, -1, 0) != -EINVAL || syscall3(SYS_IOCTL, duplicate, 0, 0) != -ENOTTY ||
      syscall3(SYS_IOCTL, duplicate, MOSS_IOCTL_ISATTY, 1) != -EINVAL || isatty(duplicate) != 1) {
    close(duplicate);
    return 11;
  }
  FILE *stream = fdopen(duplicate, "w");
  if (!stream) {
    close(duplicate);
    return 3;
  }
  int failed = fputs("mlibc terminal ok\n", stream) == EOF || fflush(stream) || tcdrain(duplicate);
  if (fclose(stream) || failed) {
    return 3;
  }
  if (!terminal_fd_fails(duplicate, EBADF, &original)) {
    return 4;
  }
  const char *paths[] = {"/fixture.bin", "/dev/null", "/dev/zero"};
  for (unsigned i = 0; i < sizeof(paths) / sizeof(paths[0]); ++i) {
    int fd = open(paths[i], O_RDONLY);
    if (fd < 0) {
      return 5;
    }
    if (!terminal_fd_fails(fd, ENOTTY, &original)) {
      close(fd);
      return 6;
    }
    stream = fdopen(fd, "r");
    if (!stream) {
      close(fd);
      return 7;
    }
    failed = fflush(stream);
    if (fclose(stream) || failed) {
      return 7;
    }
  }
  int fds[2];
  if (pipe(fds)) {
    return 8;
  }
  for (int i = 0; i < 2; ++i) {
    failed = !terminal_fd_fails(fds[i], ENOTTY, &original);
    if (close(fds[i]) || failed) {
      error = 9;
    }
  }
  if (!terminal_fd_fails(-1, EBADF, &original) && !error) {
    error = 10;
  }
  return error;
}

static int access_runtime(void) {
  int fd = open("/access-file", O_CREAT | O_EXCL | O_RDWR, 0640);
  if (fd < 0 || close(fd) || access("/access-file", F_OK) || access("/access-file", R_OK | W_OK)) {
    return 1;
  }
  errno = 0;
  if (access("/access-file", X_OK) != -1 || errno != EACCES) {
    return 2;
  }
  errno = 0;
  if (access("/access-missing", F_OK) != -1 || errno != ENOENT) {
    return 3;
  }
  errno = 0;
  if (access("/access-file", 8) != -1 || errno != EINVAL ||
      syscall2(SYS_ACCESS, (long)"/access-file", 1L << 32) != -EINVAL || syscall2(SYS_ACCESS, 1, R_OK) != -EFAULT) {
    return 4;
  }
  errno = 0;
  if (access("/access-file/", F_OK) != -1 || errno != ENOTDIR) {
    return 5;
  }
  if (mkdir("/access-dir", 0700) || chdir("/access-dir") || access("../access-file", W_OK) ||
      access(".", R_OK | W_OK | X_OK) || chdir("/") || rmdir("/access-dir") || unlink("/access-file")) {
    return 6;
  }
  errno = 0;
  return access("/access-file", F_OK) == -1 && errno == ENOENT ? 0 : 7;
}

// The parent stays on CPU 0. Exercise a second CPU whenever one is online.
static int filesystem_peer_cpu(void) {
  const long online = sysconf(_SC_NPROCESSORS_ONLN);
  if (online < 1) {
    return -1;
  }
  return online > 1;
}

static int pin_filesystem_peer(void) {
  const int cpu = filesystem_peer_cpu();
  if (cpu < 0) {
    return -1;
  }
  const unsigned mask = 1U << cpu;
  return syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(mask), (long)&mask) ? -1 : cpu;
}

static int working_directory_runtime(void) {
  char cwd[256];
  if (getcwd(cwd, sizeof(cwd)) != cwd || strcmp(cwd, "/")) {
    return 1;
  }
  // Root requires exactly two bytes ("/" plus NUL); the third-byte sentinel
  // proves an exact-sized output does not overrun, while size 1 must fail.
  char exact[3] = {'x', 'y', 'z'};
  if (getcwd(exact, 2) != exact || exact[0] != '/' || exact[1] || exact[2] != 'z') {
    return 5;
  }
  errno = 0;
  if (getcwd(cwd, 1) || errno != ERANGE) {
    return 6;
  }
  errno = 0;
  if (getcwd(cwd, 0) || errno != EINVAL || syscall2(SYS_GETCWD, 1, sizeof(cwd)) != -EFAULT ||
      syscall2(SYS_GETCWD, (long)cwd, -1) != -EINVAL) {
    return 7;
  }
  char too_long[1024];
  memset(too_long, 'x', sizeof(too_long));
  if (syscall1(SYS_CHDIR, (long)too_long) != -ENAMETOOLONG) {
    return 17;
  }
  // The native path snapshot is 1024 bytes; libc's pinned adapter separately
  // caps path strings at 256, so test both boundaries rather than equating them.
  too_long[256] = 0;
  errno = 0;
  if (chdir(too_long) != -1 || errno != ENAMETOOLONG) {
    return 18;
  }
  if (chdir("/dev") || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/dev") || chdir(".././dev/..") ||
      !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/")) {
    return 8;
  }
  if (mkdir("/cwd-sandbox", 0755) || chdir("/cwd-sandbox") || !getcwd(cwd, sizeof(cwd)) ||
      strcmp(cwd, "/cwd-sandbox")) {
    return 2;
  }
  int fd = open("payload", O_CREAT | O_WRONLY, 0644);
  struct stat relative, absolute;
  if (fd < 0 || write(fd, "cwd", 3) != 3 || close(fd) || stat("./payload", &relative) ||
      stat("/cwd-sandbox/payload", &absolute) || relative.st_ino != absolute.st_ino || relative.st_size != 3) {
    return 3;
  }
  const char *bad_paths[] = {"", "missing/..", "payload", "payload/..", "payload/"};
  const int errors[] = {ENOENT, ENOENT, ENOTDIR, ENOTDIR, ENOTDIR};
  for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); ++i) {
    errno = 0;
    if (chdir(bad_paths[i]) != -1 || errno != errors[i] || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/cwd-sandbox")) {
      return 9;
    }
  }
  if (syscall1(SYS_CHDIR, 1) != -EFAULT || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/cwd-sandbox")) {
    return 10;
  }
  if (rename("payload", "renamed") || unlink("renamed") || mkdir("child", 0755) || chdir("./child/..") ||
      !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/cwd-sandbox") || chdir("child")) {
    return 4;
  }
  int go[2], ready[2];
  if (pipe(go) || pipe(ready) || current_cpu() != 0) {
    return 15;
  }
  pid_t child = fork();
  if (!child) {
    const int peer = pin_filesystem_peer();
    unsigned long pause = 1000000;
    char byte;
    if (peer < 0 || syscall2(SYS_NANOSLEEP, (long)&pause, 0) || current_cpu() != peer || close(go[1]) ||
        close(ready[0]) || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/cwd-sandbox/child") ||
        write(ready[1], "R", 1) != 1 || read(go[0], &byte, 1) != 1 || byte != 'G' || !getcwd(cwd, sizeof(cwd)) ||
        strcmp(cwd, "/cwd-moved/child") || chdir("..") || close(go[0]) || close(ready[1])) {
      _exit(98);
    }
    char *args[] = {"libc_validation", "cwd-after-exec", NULL};
    execve("../libc_validation.elf", args, NULL);
    _exit(99);
  }
  char byte;
  if (child < 0 || close(go[0]) || close(ready[1]) || read(ready[0], &byte, 1) != 1 || byte != 'R' ||
      rename("/cwd-sandbox", "/cwd-moved") || write(go[1], "G", 1) != 1 || close(go[1]) || close(ready[0])) {
    return 16;
  }
  int status;
  if (child < 0 || waitpid(child, &status, 0) != child || status != (39 << 8) || !getcwd(cwd, sizeof(cwd)) ||
      strcmp(cwd, "/cwd-moved/child") || current_cpu() != 0) {
    return 11;
  }
  if (rmdir("/cwd-moved/child") || rmdir("/cwd-moved")) {
    return 12;
  }
  errno = 0;
  if (getcwd(cwd, sizeof(cwd)) || errno != ENOENT || stat(".", &relative) || relative.st_nlink != 0 || chdir("..")) {
    return 13;
  }
  errno = 0;
  if (getcwd(cwd, sizeof(cwd)) || errno != ENOENT || chdir("..") || !getcwd(cwd, sizeof(cwd)) || strcmp(cwd, "/")) {
    return 14;
  }
  return 0;
}

static int process_group_runtime(void) {
  const pid_t group = getpgrp();
  int ready[2], go[2];
  if (group <= 0 || pipe(ready)) {
    return 0;
  }
  if (pipe(go)) {
    close(ready[0]);
    close(ready[1]);
    return 0;
  }
  char byte;
  const pid_t child = fork();
  if (!child) {
    char *args[] = {"libc_validation", "group-after-exec", NULL};
    if (close(ready[0]) || close(go[1]) || dup2(go[0], STDIN_FILENO) < 0 || dup2(ready[1], STDOUT_FILENO) < 0 ||
        close(go[0]) || close(ready[1]) || getpgrp() != group) {
      _exit(98);
    }
    errno = 0;
    if (execve("/missing-exec", args, NULL) != -1 || errno != ENOENT || write(STDOUT_FILENO, "F", 1) != 1 ||
        read(STDIN_FILENO, &byte, 1) != 1 || byte != 'G' || getpgrp() != getpid()) {
      _exit(98);
    }
    execve("/libc_validation.elf", args, NULL);
    _exit(99);
  }
  int cleanup = close(ready[1]);
  cleanup |= close(go[0]);
  // Repeat the same join on either side of successful exec while the child waits for us.
  int ok = child > 0 && !cleanup && read(ready[0], &byte, 1) == 1 && byte == 'F' && getpgid(child) == group &&
           !setpgid(child, 0) && getpgid(child) == child && !setpgid(child, group) && getpgid(child) == group &&
           !setpgid(child, child) && write(go[1], "G", 1) == 1 && read(ready[0], &byte, 1) == 1 && byte == 'E';
  if (ok) {
    errno = 0;
    ok = setpgid(child, group) == -1 && errno == EACCES && getpgid(child) == child && getpgrp() == group;
  }
  // EOF releases the child on both success and failure.
  cleanup |= close(go[1]);
  cleanup |= close(ready[0]);
  if (child < 0) {
    return 0;
  }
  int status;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  return ok && !cleanup && waited == child && status == (39 << 8);
}

static void handle_usr1(int signo) {
  sigset_t mask;
  delivered = signo == SIGUSR1 && sigprocmask(SIG_SETMASK, NULL, &mask) == 0 && sigismember(&mask, SIGUSR1) == 1 &&
              sigismember(&mask, SIGUSR2) == 1;
}

static int signal_runtime(void) {
  struct sigaction action = {0}, previous, observed;
  sigset_t original, blocked, current;
  if (sigprocmask(SIG_SETMASK, NULL, &original)) {
    return 0;
  }
  action.sa_handler = handle_usr1;
  action.sa_flags = SA_ONSTACK | SA_RESTART;
  sigemptyset(&action.sa_mask);
  sigaddset(&action.sa_mask, SIGUSR2);
  if (sigaction(SIGUSR1, &action, &previous) || sigaction(SIGUSR1, NULL, &observed) ||
      observed.sa_handler != handle_usr1 || observed.sa_flags != (SA_ONSTACK | SA_RESTART) ||
      sigismember(&observed.sa_mask, SIGUSR2) != 1 || sigismember(&observed.sa_mask, SIGUSR1) != 0) {
    return 0;
  }
  // Unknown flags must not silently change the installed action.
  action.sa_flags = SA_SIGINFO;
  errno = 0;
  if (sigaction(SIGUSR1, &action, NULL) != -1 || errno != EINVAL || sigaction(SIGUSR1, NULL, &observed) ||
      observed.sa_flags != (SA_ONSTACK | SA_RESTART)) {
    return 0;
  }
  struct sigaction chld = {0}, previous_chld, observed_chld;
  chld.sa_handler = SIG_DFL;
  chld.sa_flags = SA_NOCLDSTOP;
  if (sigaction(SIGCHLD, &chld, &previous_chld) || sigaction(SIGCHLD, NULL, &observed_chld) ||
      observed_chld.sa_flags != SA_NOCLDSTOP) {
    return 0;
  }
  chld.sa_flags = SA_NOCLDWAIT;
  if (sigaction(SIGCHLD, &chld, NULL) || sigaction(SIGCHLD, NULL, &observed_chld) ||
      observed_chld.sa_flags != SA_NOCLDWAIT || sigaction(SIGCHLD, &previous_chld, NULL)) {
    return 0;
  }
  sigfillset(&blocked);
  if (sigprocmask(SIG_SETMASK, &blocked, NULL) || sigprocmask(SIG_SETMASK, NULL, &current)) {
    return 0;
  }
  // Moss implements signals 1..31; KILL and STOP cannot be blocked.
  for (int signo = 1; signo < 32; ++signo) {
    if (sigismember(&current, signo) != (signo != SIGKILL && signo != SIGSTOP)) {
      return 0;
    }
  }
  if (raise(SIGUSR1) || delivered || sigprocmask(SIG_SETMASK, &original, NULL) || !delivered) {
    return 0;
  }
  if (sigprocmask(SIG_SETMASK, NULL, &current) || memcmp(&current, &original, sizeof(current)) ||
      sigaction(SIGUSR1, &previous, NULL)) {
    return 0;
  }
  errno = 0;
  if (sigaction(32, NULL, &observed) != -1 || errno != ENOSYS) {
    return 0; // mlibc's reserved cancellation signal is not implemented.
  }
  errno = 0;
  return sigaction(33, NULL, &observed) == -1 && errno == EINVAL;
}

// Both libc entry points use SYS_PIPE2's two ints. Catch a legacy two-long copy.
struct pipe_pair {
  int fds[2];
  unsigned long guard;
};

static int pipe_copyout_runtime(void) {
  int slots[2] = {-1, -1};
  char byte;
  if (pipe2(slots, O_NONBLOCK) || fcntl(slots[0], F_GETFD) != 0 || fcntl(slots[1], F_GETFD) != 0 ||
      fcntl(slots[0], F_GETFL) != (O_RDONLY | O_NONBLOCK) || fcntl(slots[1], F_GETFL) != (O_WRONLY | O_NONBLOCK) ||
      read(slots[0], &byte, 1) != -1 || errno != EAGAIN || close(slots[0]) || close(slots[1])) {
    return 1;
  }
  if (syscall2(SYS_PIPE2, -1, O_CLOEXEC | O_NONBLOCK) != -EFAULT) {
    return 2;
  }
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  int *readonly = mmap(NULL, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (readonly == MAP_FAILED || syscall2(SYS_PIPE2, (long)readonly, O_CLOEXEC) != -EFAULT) {
    return 3;
  }
  // Both reservations must be available again, even after a late copyout fault.
  struct pipe_pair next = {{-1, -1}, 0x12345678};
  if (syscall2(SYS_PIPE2, (long)next.fds, 0) || next.guard != 0x12345678 || next.fds[0] != slots[0] ||
      next.fds[1] != slots[1] || close(next.fds[0]) || close(next.fds[1])) {
    return 4;
  }
  errno = 0;
  if (pipe(readonly) != -1 || errno != EFAULT) {
    return 5;
  }
  errno = 0;
  if (pipe2(readonly, O_CLOEXEC | O_NONBLOCK) != -1 || errno != EFAULT || munmap(readonly, page)) {
    return 6;
  }
  int fds[2] = {-1, -1};
  if (pipe(fds) || fds[0] != slots[0] || fds[1] != slots[1] || fcntl(fds[0], F_GETFD) != 0 ||
      fcntl(fds[1], F_GETFD) != 0 || fcntl(fds[0], F_GETFL) != O_RDONLY || fcntl(fds[1], F_GETFL) != O_WRONLY) {
    return 7;
  }
  if (write(fds[1], "p", 1) != 1 || read(fds[0], &byte, 1) != 1 || byte != 'p' || close(fds[1]) || close(fds[0])) {
    return 8;
  }
  return 0;
}

static int pipe_runtime(void) {
  struct pipe_pair pipe_result = {{-1, -1}, 0x12345678};
  if (pipe(pipe_result.fds) || pipe_result.guard != 0x12345678) {
    return 0;
  }
  int input = pipe_result.fds[0], output = pipe_result.fds[1];
  int duplicate = dup(input);
  if (duplicate < 0 || dup2(duplicate, input) != input || dup2(input, input) != input) {
    return 0;
  }
  if (fcntl(input, F_GETFL) != O_RDONLY || fcntl(output, F_GETFL) != O_WRONLY ||
      fcntl(duplicate, F_GETFL) != O_RDONLY) {
    return 0;
  }
  errno = 0;
  if (fcntl(-1, F_GETFL) != -1 || errno != EBADF) {
    return 0;
  }
  char byte = 0;
  if (fcntl(input, F_SETFL, O_NONBLOCK) || fcntl(duplicate, F_GETFL) != (O_RDONLY | O_NONBLOCK) ||
      fcntl(output, F_GETFL) != O_WRONLY || read(duplicate, &byte, 1) != -1 || errno != EAGAIN) {
    return 0;
  }
  if (syscall3(SYS_FCNTL, input, F_SETFL, 1L << 32) != -EINVAL || fcntl(input, F_GETFL) != (O_RDONLY | O_NONBLOCK) ||
      fcntl(duplicate, F_SETFL, 0) || fcntl(input, F_GETFL) != O_RDONLY) {
    return 0;
  }
  // One queued byte leaves the pipe just short of room for an atomic write.
  static const char record[4096] = {0};
  if (fcntl(output, F_SETFL, O_NONBLOCK) || fcntl(output, F_GETFL) != (O_WRONLY | O_NONBLOCK) ||
      write(output, "!", 1) != 1 || write(output, record, sizeof(record)) != -1 || errno != EAGAIN ||
      read(input, &byte, 1) != 1 || byte != '!') {
    return 0;
  }
  if (syscall2(SYS_FCNTL, input, 3 + (1UL << 32)) != -ENOSYS) {
    return 0;
  }
  errno = 0;
  if (isatty(input) != 0 || errno != ENOTTY) {
    return 0;
  }
  errno = 0;
  if (isatty(-1) != 0 || errno != EBADF) {
    return 0;
  }
  if (write(output, "m", 1) != 1 || read(duplicate, &byte, 1) != 1 || byte != 'm' || close(output) ||
      read(input, &byte, 1) != 0 || close(duplicate) || close(input)) {
    return 0;
  }
  errno = 0;
  if (pipe2(pipe_result.fds, O_APPEND) != -1 || errno != EINVAL || pipe2(pipe_result.fds, O_CLOEXEC | O_NONBLOCK) ||
      pipe_result.guard != 0x12345678) {
    return 0;
  }
  input = pipe_result.fds[0];
  output = pipe_result.fds[1];
  if (fcntl(input, F_GETFL) != (O_RDONLY | O_NONBLOCK) || fcntl(output, F_GETFL) != (O_WRONLY | O_NONBLOCK) ||
      pread(input, &byte, 1, 0) != -1 || errno != ESPIPE || read(input, &byte, 1) != -1 || errno != EAGAIN ||
      pwrite(output, "x", 1, 0) != -1 || errno != ESPIPE) {
    return 0;
  }
  pid_t child = fork();
  if (child == 0) {
    _exit(fcntl(input, F_GETFD) == FD_CLOEXEC && fcntl(output, F_GETFD) == FD_CLOEXEC && !fcntl(input, F_SETFD, 0) &&
                  !fcntl(input, F_SETFL, 0)
              ? 0
              : 1);
  }
  int status = -1;
  return child > 0 && waitpid(child, &status, 0) == child && status == 0 && fcntl(input, F_GETFD) == FD_CLOEXEC &&
         fcntl(input, F_GETFL) == O_RDONLY && !close(output) && !read(input, &byte, 1) && !close(input);
}

static int poll_mask_matches(const sigset_t *expected) {
  sigset_t current;
  return !sigprocmask(SIG_SETMASK, NULL, &current) && !memcmp(&current, expected, sizeof(current));
}

static int masked_poll_runtime(int file) {
  struct sigaction action = {.sa_handler = handle_usr1}, previous;
  sigset_t original, blocked, temporary;
  // Only the temporary mask supplies SIGUSR2 to handle_usr1.
  if (sigemptyset(&blocked) || sigaddset(&blocked, SIGUSR1) || sigemptyset(&temporary) ||
      sigaddset(&temporary, SIGUSR2) || sigemptyset(&action.sa_mask) || sigaction(SIGUSR1, &action, &previous)) {
    return 31;
  }
  int error = 0;
  if (sigprocmask(SIG_SETMASK, &blocked, &original)) {
    error = 31;
  } else {
    const struct timespec timeout = {.tv_nsec = 2000000};
    struct pollfd entry = {file, POLLIN | POLLOUT, -1};
    fd_set reads, writes, exceptions;
    FD_ZERO(&reads);
    FD_SET(file, &reads);
    writes = exceptions = reads;
    // One ready poll record corresponds to two ready bits across the descriptor sets.
    if (ppoll(&entry, 1, &timeout, &temporary) != 1 || entry.revents != (POLLIN | POLLOUT) ||
        !poll_mask_matches(&blocked)) {
      error = 32;
    } else if (ppoll(NULL, 0, &timeout, &temporary) || !poll_mask_matches(&blocked)) {
      error = 33;
    } else if (pselect(file + 1, &reads, &writes, &exceptions, &timeout, &temporary) != 2 || !FD_ISSET(file, &reads) ||
               !FD_ISSET(file, &writes) || FD_ISSET(file, &exceptions) || !poll_mask_matches(&blocked)) {
      error = 34;
    } else {
      FD_SET(file, &exceptions);
      if (pselect(file + 1, NULL, NULL, &exceptions, &timeout, &temporary) || FD_ISSET(file, &exceptions) ||
          !poll_mask_matches(&blocked)) {
        error = 35;
      }
    }

    // Queue the signal before each wait. The deadline only bounds a missed interruption.
    const struct timespec limit = {.tv_sec = 1};
    for (int test = 0; !error && test < 2; ++test) {
      delivered = 0;
      if (raise(SIGUSR1) || delivered) {
        error = 36;
        break;
      }
      errno = 0;
      int result = test ? pselect(0, NULL, NULL, NULL, &limit, &temporary) : ppoll(NULL, 0, &limit, &temporary);
      if (result != -1 || errno != EINTR || !delivered || !poll_mask_matches(&blocked)) {
        error = 37 + test;
      }
    }
    if (!error) {
      action.sa_flags = SA_RESTART;
      delivered = 0;
      sigset_t pending = {0}, repeated = {0};
      if (sigaction(SIGUSR1, &action, NULL) || raise(SIGUSR1) || delivered) {
        error = 36;
      } else if (sigpending(&pending) || memcmp(&pending, &blocked, sizeof(pending)) || sigpending(&repeated) ||
                 memcmp(&repeated, &blocked, sizeof(repeated)) || delivered || !poll_mask_matches(&blocked)) {
        error = 28;
      } else {
        // sigsuspend has no timeout, so both queries must confirm SIGUSR1 is pending first.
        errno = 0;
        if (sigsuspend(&temporary) != -1 || errno != EINTR || !delivered || !poll_mask_matches(&blocked) ||
            sigpending(&pending) || sigisemptyset(&pending) != 1) {
          error = 29;
        }
      }
    }
    if (sigprocmask(SIG_SETMASK, &original, NULL) && !error) {
      error = 39;
    }
  }
  if (sigaction(SIGUSR1, &previous, NULL) && !error) {
    error = 39;
  }
  return error;
}

static int poll_runtime(void) {
  enum { max_entries = 256, timeout_ms = 2 };
  struct timespec before, after;
  const struct timespec invalid = {.tv_nsec = 1000000000};
  const struct timespec zero = {0};
  errno = 0;
  if (ppoll(NULL, 0, &zero, NULL) || ppoll(NULL, 0, &invalid, NULL) != -1 || errno != EINVAL) {
    return 30;
  }
  errno = 0;
  if (pselect(0, NULL, NULL, NULL, &invalid, NULL) != -1 || errno != EINVAL) {
    return 30;
  }
  errno = 0;
  if (select(-1, NULL, NULL, NULL, &(struct timeval){0}) != -1 || errno != EINVAL) {
    return 30;
  }
  struct pollfd ignored = {-2, POLLIN, -1};
  if (poll(NULL, 0, 0) || poll(&ignored, 1, timeout_ms) || ignored.revents || clock_gettime(CLOCK_MONOTONIC, &before) ||
      poll(NULL, 0, timeout_ms) || clock_gettime(CLOCK_MONOTONIC, &after)) {
    return 1;
  }
  // Scheduling can delay the return arbitrarily after the deadline.
  if ((after.tv_sec - before.tv_sec) * 1000000000L + after.tv_nsec - before.tv_nsec < timeout_ms * 1000000L) {
    return 2;
  }

  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  struct pollfd *entries = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (entries == MAP_FAILED) {
    return 3;
  }
  // One page fits the ADR-0060 limit plus a guard entry. Only the last in-range fd is nonnegative.
  memset(entries, -1, page);
  entries[0] = (struct pollfd){-2, POLLIN, -1};
  entries[max_entries - 1] = (struct pollfd){INT_MAX, 0, -1};
  errno = 0;
  int error = 0;
  if (poll(NULL, 1, 0) != -1 || errno != EFAULT || poll(entries, max_entries + 1, 0) != -1 || errno != EINVAL) {
    error = 4;
  } else if (poll(entries, max_entries, 0) != 1 || entries[0].fd != -2 || entries[0].events != POLLIN ||
             entries[0].revents || entries[max_entries - 1].revents != POLLNVAL || entries[max_entries].revents != -1) {
    error = 5;
  } else {
    entries[max_entries - 1].revents = 0;
    errno = 0;
    if (mprotect(entries, page, PROT_READ)) {
      error = 6;
    } else if (poll(&entries[max_entries - 1], 1, 0) != -1 || errno != EFAULT) {
      error = 7;
    }
  }
  if (munmap(entries, page) || error) {
    return error ? error : 8;
  }

  int file = open("/libc-poll", O_CREAT | O_EXCL | O_RDWR, 0600);
  if (file < 0) {
    return 9;
  }
  const short both = POLLIN | POLLOUT;
  const short normal = POLLRDNORM | POLLWRNORM;
  struct pollfd files[] = {
      {file, POLLIN, -1}, {file, POLLOUT, -1}, {file, both, -1}, {file, normal, -1}, {file, POLLPRI, -1}};
  char byte;
  if (write(file, "f", 1) != 1 || lseek(file, 0, SEEK_SET) || poll(files, 5, 0) != 4 || files[0].revents != POLLIN ||
      files[1].revents != POLLOUT || files[2].revents != both || files[3].revents != normal || files[4].revents ||
      files[4].fd != file || files[4].events != POLLPRI || read(file, &byte, 1) != 1 || byte != 'f') {
    error = 10;
  } else {
    error = masked_poll_runtime(file);
  }
  int cleanup = close(file);
  cleanup |= unlink("/libc-poll");
  if (cleanup || error) {
    return error ? error : 11;
  }

  int pair[2];
  if (pipe2(pair, O_NONBLOCK)) {
    return 12;
  }
  struct pollfd ends[] = {{pair[0], both, -1}, {pair[0], 0, -1}, {pair[1], both, -1}};
  const int nfds = (pair[0] > pair[1] ? pair[0] : pair[1]) + 1;
  fd_set reads, writes;
  FD_ZERO(&reads);
  FD_ZERO(&writes);
  FD_SET(pair[0], &reads);
  FD_SET(pair[1], &writes);
  if (poll(ends, 1, 0) || ends[0].revents || poll(ends, 3, 0) != 1 || ends[0].revents || ends[1].revents ||
      ends[2].revents != POLLOUT) {
    error = 13;
  } else if (write(pair[1], "p", 1) != 1 || poll(ends, 2, 0) != 1 || ends[0].revents != POLLIN || ends[1].revents) {
    error = 14;
  } else if (select(nfds, &reads, &writes, NULL, &(struct timeval){0}) != 2 || !FD_ISSET(pair[0], &reads) ||
             !FD_ISSET(pair[1], &writes)) {
    error = 22;
  }
  cleanup = close(pair[1]);
  if (!error && (poll(ends, 3, 0) != 3 || ends[0].revents != (POLLIN | POLLHUP) || ends[1].revents != POLLHUP ||
                 ends[2].revents != POLLNVAL)) {
    error = 15;
  }
  if (!error && (read(pair[0], &byte, 1) != 1 || byte != 'p' || poll(ends, 1, 0) != 1 || ends[0].revents != POLLHUP ||
                 read(pair[0], &byte, 1) != 0)) {
    error = 16;
  }
  struct pollfd closed[] = {{pair[0], POLLIN, -1}, {pair[1], POLLOUT, -1}};
  // EOF belongs to the read set. An exception-only wait still owes its timeout.
  fd_set exceptional;
  FD_ZERO(&exceptional);
  FD_SET(pair[0], &exceptional);
  const struct timespec brief = {.tv_nsec = 2000000};
  if (!error && (clock_gettime(CLOCK_MONOTONIC, &before) || pselect(nfds, NULL, NULL, &exceptional, &brief, NULL) ||
                 FD_ISSET(pair[0], &exceptional) || clock_gettime(CLOCK_MONOTONIC, &after) ||
                 (after.tv_sec - before.tv_sec) * 1000000000L + after.tv_nsec - before.tv_nsec < brief.tv_nsec)) {
    error = 40;
  }
  if (!error && (ppoll(closed, 2, &zero, NULL) != 2 || closed[0].revents != POLLHUP || closed[1].revents != POLLNVAL)) {
    error = 23;
  }
  if (!error && (pselect(nfds, &reads, NULL, NULL, &zero, NULL) != 1 || !FD_ISSET(pair[0], &reads))) {
    error = 24;
  }
  // The invalid writer takes precedence over readable EOF and leaves both sets intact.
  if (!error && (select(nfds, &reads, &writes, NULL, &(struct timeval){0}) != -1 || errno != EBADF ||
                 !FD_ISSET(pair[0], &reads) || !FD_ISSET(pair[1], &writes))) {
    error = 25;
  }
  FD_SET(FD_SETSIZE - 1, &reads);
  errno = 0;
  if (!error && (pselect(FD_SETSIZE, &reads, NULL, NULL, &zero, NULL) != -1 || errno != EBADF ||
                 !FD_ISSET(pair[0], &reads) || !FD_ISSET(FD_SETSIZE - 1, &reads))) {
    error = 26;
  }
  cleanup |= close(pair[0]);
  if (cleanup || error) {
    return error ? error : 17;
  }

  if (pipe2(pair, O_NONBLOCK)) {
    return 18;
  }
  // A single atomic write fills the Moss pipe without a retry loop.
  static const char full[PIPE_BUF] = {0};
  struct pollfd writers[] = {{pair[1], POLLOUT, -1}, {pair[1], 0, -1}};
  if (write(pair[1], full, sizeof(full)) != sizeof(full) || poll(writers, 2, 0) || writers[0].revents ||
      writers[1].revents) {
    error = 19;
  }
  cleanup = close(pair[0]);
  if (!error && (poll(writers, 2, 0) != 2 || writers[0].revents != POLLERR || writers[1].revents != POLLERR)) {
    error = 20;
  }
  // A failed write is immediately actionable. POLLERR does not imply exceptional data.
  FD_ZERO(&writes);
  FD_SET(pair[1], &writes);
  exceptional = writes;
  if (!error && (pselect(pair[1] + 1, NULL, &writes, &exceptional, &zero, NULL) != 1 || !FD_ISSET(pair[1], &writes) ||
                 FD_ISSET(pair[1], &exceptional))) {
    error = 41;
  }
  cleanup |= close(pair[1]);
  if (error) {
    return error;
  }
  return cleanup ? 21 : 0;
}

static int closed_on_exec(int fd) {
  errno = 0;
  return fcntl(fd, F_GETFD) == -1 && errno == EBADF;
}

static int descriptor_runtime(void) {
  int boundary_fd = open("/descriptor-width", O_RDWR | O_CREAT | O_EXCL, 0600);
  if (boundary_fd < 0 || write(boundary_fd, "fd", 2) != 2 || lseek(boundary_fd, 0, SEEK_SET) != 0) {
    return 7;
  }
  // Cross the real syscall entry with values that must not alias this live FD.
  // 256 is the exclusive table bound. +/-2^32 preserve the live descriptor
  // if incorrectly narrowed to 32 bits, exposing aliasing instead of a true EBADF.
  const long invalid_fds[] = {-1, 256, boundary_fd + (1L << 32), boundary_fd - (1L << 32)};
  for (unsigned i = 0; i < sizeof(invalid_fds) / sizeof(invalid_fds[0]); ++i) {
    unsigned char byte = 0xa5;
    if (syscall3(SYS_READ, invalid_fds[i], (long)&byte, 1) != -EBADF || byte != 0xa5) {
      return 8;
    }
    if (syscall3(SYS_WRITE, invalid_fds[i], (long)"x", 1) != -EBADF) {
      return 9;
    }
    if (syscall1(SYS_CLOSE, invalid_fds[i]) != -EBADF) {
      return 10;
    }
    if (lseek(boundary_fd, 0, SEEK_CUR) != 0) {
      return 11;
    }
  }
  // Creation flags must neither truncate the existing data nor change the access mode.
  if (fcntl(boundary_fd, F_SETFL, O_CREAT | O_TRUNC) || fcntl(boundary_fd, F_GETFL) != O_RDWR) {
    return 13;
  }
  const int both = O_APPEND | O_NONBLOCK;
  if (fcntl(boundary_fd, F_SETFL, both) || fcntl(boundary_fd, F_GETFL) != (O_RDWR | both) ||
      fcntl(boundary_fd, F_SETFL, O_APPEND) || fcntl(boundary_fd, F_GETFL) != (O_RDWR | O_APPEND)) {
    return 14;
  }
  // pwrite through the duplicate replaces the second byte. The next write must still append.
  int alias = dup(boundary_fd);
  char byte;
  if (alias < 0 || pread(alias, &byte, 1, 1) != 1 || byte != 'd' || lseek(boundary_fd, 0, SEEK_CUR) != 0 ||
      pwrite(alias, "D", 1, 1) != 1 || read(boundary_fd, &byte, 1) != 1 || byte != 'f' ||
      lseek(alias, 0, SEEK_CUR) != 1 || close(alias)) {
    return 27;
  }
  if (write(boundary_fd, "!", 1) != 1 || fcntl(boundary_fd, F_SETFL, both) ||
      fcntl(boundary_fd, F_GETFL) != (O_RDWR | both) || fcntl(boundary_fd, F_SETFL, 0) ||
      fcntl(boundary_fd, F_GETFL) != O_RDWR) {
    return 15;
  }
  char original[3];
  if (lseek(boundary_fd, 0, SEEK_SET) != 0 || read(boundary_fd, original, sizeof(original)) != sizeof(original) ||
      memcmp(original, "fD!", sizeof(original)) || close(boundary_fd) || unlink("/descriptor-width")) {
    return 12;
  }
  const long ignored_modes[] = {-1, 1L << 32};
  for (unsigned i = 0; i < sizeof(ignored_modes) / sizeof(ignored_modes[0]); ++i) {
    long opened = syscall3(SYS_OPEN, (long)"/dev/null", O_RDONLY, ignored_modes[i]);
    if (opened < 0 || close(opened)) {
      return 5;
    }
  }
  struct stat absent;
  errno = 0;
  if (syscall3(SYS_OPEN, (long)"/mode-uncreated", O_WRONLY | O_CREAT, 1L << 32) != -EINVAL ||
      stat("/mode-uncreated", &absent) != -1 || errno != ENOENT ||
      syscall3(SYS_OPEN, (long)"/dev/null", 1L << 32, 0) != -EINVAL) {
    return 6;
  }
  // 200/201 are adjacent high valid slots reused by the fd-after-exec selector:
  // the CLOEXEC duplicate disappears only on successful exec; its peer survives.
  int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
  if (fd < 0 || fcntl(fd, F_GETFD) != FD_CLOEXEC || fcntl(fd, F_DUPFD_CLOEXEC, 200) != 200 ||
      fcntl(fd, F_DUPFD, 201) != 201 || fcntl(200, F_GETFD) != FD_CLOEXEC || fcntl(201, F_GETFD) != 0 ||
      dup2(fd, fd) != fd || fcntl(fd, F_GETFD) != FD_CLOEXEC || dup2(fd, 201) != 201 || fcntl(201, F_GETFD) != 0) {
    return 1;
  }
  errno = 0;
  if (fcntl(fd, F_DUPFD, 256) != -1 || errno != EINVAL || syscall3(SYS_FCNTL, fd, F_DUPFD, 1L << 32) != -EINVAL) {
    return 2;
  }
  errno = 0;
  if (fcntl(fd, F_SETFD, 2) != -1 || errno != EINVAL || fcntl(fd, F_GETFD) != FD_CLOEXEC || fcntl(fd, F_SETFD, 0) ||
      fcntl(fd, F_GETFD) != 0 || fcntl(fd, F_SETFD, FD_CLOEXEC)) {
    return 3;
  }
  int pair[2] = {-1, -1};
  if (pipe2(pair, O_CLOEXEC) || fcntl(pair[0], F_GETFD) != FD_CLOEXEC || fcntl(pair[1], F_GETFD) != FD_CLOEXEC ||
      fcntl(pair[0], F_GETFL) != O_RDONLY || fcntl(pair[1], F_GETFL) != O_WRONLY) {
    return 30;
  }
  pid_t child = fork();
  if (!child) {
    char endpoints[sizeof("255 255")];
    snprintf(endpoints, sizeof(endpoints), "%d %d", pair[0], pair[1]);
    char *args[] = {"libc_validation", "fd-after-exec", endpoints, NULL};
    errno = 0;
    if (fcntl(200, F_GETFD) != FD_CLOEXEC || execve("/missing-exec", args, NULL) != -1 || errno != ENOENT ||
        fcntl(200, F_GETFD) != FD_CLOEXEC || fcntl(pair[0], F_GETFD) != FD_CLOEXEC ||
        fcntl(pair[1], F_GETFD) != FD_CLOEXEC) {
      _exit(98);
    }
    execve("/libc_validation.elf", args, NULL);
    _exit(99);
  }
  int status;
  if (child < 0 || waitpid(child, &status, 0) != child || !WIFEXITED(status)) {
    return 4;
  }
  if (WEXITSTATUS(status) == 141) {
    return 31;
  }
  if (WEXITSTATUS(status) != 39 || fcntl(200, F_GETFD) != FD_CLOEXEC || close(200) || close(201) || close(fd)) {
    return 4;
  }
  if (fcntl(pair[0], F_GETFD) != FD_CLOEXEC || fcntl(pair[1], F_GETFD) != FD_CLOEXEC || close(pair[0]) ||
      close(pair[1])) {
    return 32;
  }
  return 0;
}

static int stream_redirection_runtime(void) {
  FILE *stream = fopen("/stream-data", "w+");
  if (!stream || fputs("abc", stream) < 0 || fflush(stream) || fseek(stream, 0, SEEK_SET) || fgetc(stream) != 'a' ||
      fflush(stream) || lseek(fileno(stream), 0, SEEK_CUR) != 1) {
    return 1;
  }
  int fds[2];
  if (pipe(fds) || dup2(fds[1], fileno(stream)) != fileno(stream) || close(fds[1])) {
    return 2;
  }
  // An existing FILE can outlive dup2 redirection. No reposition is needed
  // after writing or when flushing an empty buffer, even if it cached a file.
  char byte = 0;
  if (fputs("m", stream) < 0 || fflush(stream) || fflush(stream) || ferror(stream) || read(fds[0], &byte, 1) != 1 ||
      byte != 'm') {
    return 3;
  }
  errno = 0;
  if (lseek(fileno(stream), 0, SEEK_CUR) != -1 || errno != ESPIPE || fclose(stream) || read(fds[0], &byte, 1) != 0 ||
      close(fds[0]) || unlink("/stream-data")) {
    return 4;
  }
  return 0;
}

static int executable_snapshot_child(void) {
  int fd = open("/libc-copy.elf", O_WRONLY);
  struct stat st;
  char buffer[4096];
  memset(buffer, 0xa5, sizeof(buffer));
  if (fd < 0 || fstat(fd, &st)) {
    return 145;
  }
  // Overwrite existing storage before truncation so a stale lazy ELF backing
  // pointer cannot pass merely because freed heap memory retained its bytes.
  for (off_t left = st.st_size; left > 0;) {
    size_t count = left < (off_t)sizeof(buffer) ? (size_t)left : sizeof(buffer);
    if (write(fd, buffer, count) != (ssize_t)count) {
      return 146;
    }
    left -= count;
  }
  if (close(fd)) {
    return 147;
  }
  fd = open("/libc-copy.elf", O_WRONLY | O_TRUNC);
  if (fd < 0 || close(fd) || unlink("/libc-copy.elf")) {
    return 147;
  }
  pid_t child = fork();
  if (!child) {
    const volatile unsigned char *canary = snapshot_canary;
    _exit(canary[0] == 0x37 && canary[4095] == 0 && canary[8191] == 0xa9 && tls_value == 0x12345678 && !tls_zero ? 39
                                                                                                                 : 148);
  }
  int status;
  return child > 0 && waitpid(child, &status, 0) == child && status == (39 << 8) ? 39 : 149;
}

static int executable_snapshot_runtime(void) {
  int source = open("/libc_validation.elf", O_RDONLY);
  int target = open("/libc-copy.elf", O_WRONLY | O_CREAT | O_EXCL, 0700);
  if (source < 0 || target < 0) {
    return 1;
  }
  char buffer[4096];
  ssize_t count;
  while ((count = read(source, buffer, sizeof(buffer))) > 0) {
    if (write(target, buffer, count) != count) {
      fprintf(stderr, "snapshot fixture copy failed: errno=%d offset=%ld\n", errno, (long)lseek(target, 0, SEEK_CUR));
      return 2;
    }
  }
  if (count < 0 || close(source) || close(target)) {
    return 3;
  }
  pid_t child = fork();
  if (!child) {
    char *args[] = {"libc-copy", "snapshot", NULL};
    execve("/libc-copy.elf", args, NULL);
    _exit(150);
  }
  int status;
  struct stat st;
  errno = 0;
  return child > 0 && waitpid(child, &status, 0) == child && status == (39 << 8) && stat("/libc-copy.elf", &st) == -1 &&
                 errno == ENOENT
             ? 0
             : 4;
}

static int rename_runtime(void) {
  int source = open("/libc-rename-source", O_RDWR | O_CREAT | O_EXCL, 0600);
  int target = open("/libc-rename-target", O_RDWR | O_CREAT | O_EXCL, 0600);
  struct stat original, replaced, current;
  if (source < 0 || target < 0 || write(source, "new", 3) != 3 || write(target, "old", 3) != 3 ||
      fstat(source, &original) || fstat(target, &replaced)) {
    return 1;
  }
  char unterminated[1024];
  memset(unterminated, 'a', sizeof(unterminated));
  if (syscall2(SYS_RENAME, (long)"/libc-rename-source", 1) != -EFAULT ||
      syscall2(SYS_RENAME, 0, (long)"/libc-rename-target") != -EFAULT ||
      syscall2(SYS_RENAME, (long)"/libc-rename-source", (long)unterminated) != -ENAMETOOLONG ||
      stat("/libc-rename-source", &current) || current.st_ino != original.st_ino ||
      stat("/libc-rename-target", &current) || current.st_ino != replaced.st_ino) {
    return 2;
  }
  // Slash + 256-byte component + NUL needs 258 bytes; shortening the component
  // by one next checks the native 255-byte MAX_NAME_LEN acceptance boundary.
  char leaf[258];
  leaf[0] = '/';
  memset(leaf + 1, 'x', 256);
  leaf[257] = 0;
  if (syscall2(SYS_RENAME, (long)"/libc-rename-source", (long)leaf) != -ENAMETOOLONG) {
    return 2;
  }
  leaf[256] = 0; // Exactly MAX_NAME_LEN characters is valid.
  if (rename("/libc-rename-source", leaf) || stat(leaf, &current) || current.st_ino != original.st_ino ||
      rename(leaf, "/libc-rename-source")) {
    return 2;
  }
  int go[2], reply[2];
  if (pipe(go) || pipe(reply)) {
    return 3;
  }
  pid_t child = fork();
  if (!child) {
    char byte, bytes[3];
    const int peer = pin_filesystem_peer();
    if (peer < 0 || close(source) || close(go[1]) || close(reply[0]) || write(reply[1], "R", 1) != 1 ||
        read(go[0], &byte, 1) != 1 || byte != 'G') {
      _exit(161);
    }
    // Parent has closed its old-target descriptor and atomically replaced the
    // pathname. This child is the sole remaining owner of the removed file.
    if (current_cpu() != peer || fstat(target, &current) || current.st_ino != replaced.st_ino ||
        current.st_nlink != 0 || lseek(target, 0, SEEK_SET) != 0 || read(target, bytes, 3) != 3 ||
        memcmp(bytes, "old", 3)) {
      _exit(162);
    }
    int moved = open("/libc-rename-target", O_RDONLY);
    if (moved < 0 || fstat(moved, &current) || current.st_ino != original.st_ino || read(moved, bytes, 3) != 3 ||
        memcmp(bytes, "new", 3) || close(moved) || close(target) || close(go[0]) || write(reply[1], "D", 1) != 1 ||
        close(reply[1])) {
      _exit(163);
    }
    _exit(39);
  }
  char byte;
  if (child < 0 || close(go[0]) || close(reply[1]) || read(reply[0], &byte, 1) != 1 || byte != 'R' || close(target) ||
      rename("/libc-rename-source", "/libc-rename-target") || close(source) || write(go[1], "G", 1) != 1 ||
      close(go[1]) || read(reply[0], &byte, 1) != 1 || byte != 'D' || close(reply[0])) {
    return 4;
  }
  int status;
  if (waitpid(child, &status, 0) != child || status != (39 << 8) || unlink("/libc-rename-target")) {
    return 5;
  }
  errno = 0;
  return stat("/libc-rename-source", &current) == -1 && errno == ENOENT ? 0 : 6;
}

static int truncate_runtime(void) {
  const char *dir = "/libc-truncate", *path = "/libc-truncate/data", *moved = "/libc-truncate/moved";
  if (mkdir(dir, 0700)) {
    return 1;
  }
  int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
  int reader = open(path, O_RDONLY);
  struct stat st;
  char bytes[6];
  int error = 0;
  // Both independent offsets lie beyond the shortened file.
  if (fd < 0 || reader < 0 || chdir(dir) || write(fd, "abcdef", 6) != 6 || lseek(reader, 4, SEEK_SET) != 4) {
    error = 2;
  } else if (pread(reader, bytes, 2, 5) != 1 || bytes[0] != 'f' || pread(reader, bytes, 1, 6) != 0 ||
             pread(reader, bytes, 1, 1L << 32) != 0 || pwrite(reader, "x", 1, 0) != -1 || errno != EBADF ||
             lseek(reader, 0, SEEK_CUR) != 4) {
    error = 9;
  } else if (pread(fd, bytes, 1, -1) != -1 || errno != EINVAL || pwrite(fd, "x", 1, LONG_MAX) != -1 || errno != EFBIG ||
             pwrite(fd, "x", 1, -1) != -1 || errno != EINVAL || lseek(fd, 0, SEEK_CUR) != 6) {
    error = 10;
  } else if (truncate("data", 2) || fstat(fd, &st) || st.st_size != 2 || lseek(fd, 0, SEEK_CUR) != 6 ||
             lseek(reader, 0, SEEK_CUR) != 4) {
    error = 3;
  } else if (rename(path, moved) || ftruncate(fd, 5) || stat(moved, &st) || st.st_size != 5 ||
             lseek(fd, 0, SEEK_CUR) != 6 || lseek(reader, 0, SEEK_CUR) != 4) {
    error = 4;
  } else if (ftruncate(-1, 0) != -1 || errno != EBADF || ftruncate(reader, 0) != -1 || errno != EINVAL ||
             truncate(dir, 0) != -1 || errno != EISDIR || ftruncate(fd, -1) != -1 || errno != EINVAL ||
             truncate(path, 0) != -1 || errno != ENOENT || truncate(moved, -1) != -1 || errno != EINVAL ||
             truncate("/libc_validation.elf", 0) != -1 || errno != EACCES || truncate("/dev/null", 0) != -1 ||
             errno != EINVAL) {
    error = 5;
  } else if (lseek(reader, 0, SEEK_SET) != 0 || read(reader, bytes, sizeof(bytes)) != 5 ||
             memcmp(bytes, "ab\0\0\0", 5)) {
    error = 6;
  } else if (unlink(moved) || truncate(moved, 0) != -1 || errno != ENOENT || ftruncate(fd, 0) || fstat(reader, &st) ||
             st.st_nlink || st.st_size || lseek(fd, 0, SEEK_CUR) != 6 || lseek(reader, 0, SEEK_CUR) != 5) {
    error = 7;
  }
  if (error && fd >= 0) {
    unlink(path);
    unlink(moved);
  }
  int cleanup = chdir("/");
  cleanup |= reader >= 0 && close(reader);
  cleanup |= fd >= 0 && close(fd);
  cleanup |= rmdir(dir);
  if (error) {
    return error;
  }
  return cleanup ? 8 : 0;
}

static int directory_runtime(void) {
  struct stat root, device, created, held, current;
  if (stat("/", &root) || stat("/dev/null", &device) || !S_ISDIR(root.st_mode) || !S_ISCHR(device.st_mode) ||
      root.st_dev == device.st_dev) {
    return 1;
  }
  // Exceed both 256-entry pools: deletion must reclaim names, not only hide them.
  for (unsigned cycle = 0; cycle < 300; ++cycle) {
    if (mkdir("/libc-dir", 0700) || stat("/libc-dir", &created) || !S_ISDIR(created.st_mode) ||
        (created.st_mode & 0777) != 0700 || created.st_uid != geteuid() || created.st_gid != getegid() ||
        created.st_nlink != 2 || created.st_size || created.st_dev != root.st_dev) {
      return 2;
    }
    errno = 0;
    if (mkdir("/libc-dir", 0700) != -1 || errno != EEXIST) {
      return 3;
    }
    int fd = open("/libc-dir", O_RDONLY);
    if (fd < 0 || fstat(fd, &held) || held.st_dev != created.st_dev || held.st_ino != created.st_ino) {
      return 4;
    }
    if (mkdir("/libc-dir/child", 0750)) {
      return 5;
    }
    errno = 0;
    if (rmdir("/libc-dir") != -1 || errno != ENOTEMPTY) {
      return 6;
    }
    if (rmdir("/libc-dir/child") || rmdir("/libc-dir")) {
      return 7;
    }
    errno = 0;
    if (stat("/libc-dir", &current) != -1 || errno != ENOENT || fstat(fd, &held) || held.st_ino != created.st_ino ||
        held.st_nlink != 0) {
      return 8;
    }
    if (mkdir("/libc-dir", 0700) || stat("/libc-dir", &current) || current.st_ino == held.st_ino || close(fd) ||
        rmdir("/libc-dir")) {
      return 9;
    }
  }
  if (stat("/", &current) || current.st_nlink != root.st_nlink) {
    return 10;
  }
  return 0;
}

static int directory_entries_runtime(void) {
  struct dirent entry;
  // Native record: 19-byte dirent prefix + 256-byte name + 5 explicit tail bytes.
  // A 280-byte fixed record must match vfs::DirEntry and the pinned mlibc layout.
  _Static_assert(sizeof(entry) == 280, "Moss fixed directory record");
  if (mkdir("/libc-entries", 0700) || mkdir("/libc-entries/one", 0700) || mkdir("/libc-entries/two", 0700)) {
    return 1;
  }
  int fd = open("/libc-entries", O_RDONLY), regular = open("/busybox.elf", O_RDONLY);
  struct stat directory;
  if (fd < 0 || regular < 0 || fstat(fd, &directory)) {
    return 2;
  }
  if (pread(fd, &entry, 1, 0) != -1 || errno != EISDIR) {
    return 10;
  }
  if (syscall3(SYS_GETDENTS, -1, (long)&entry, sizeof(entry)) != -EBADF ||
      syscall3(SYS_GETDENTS, fd + (1L << 32), (long)&entry, sizeof(entry)) != -EBADF ||
      syscall3(SYS_GETDENTS, regular, (long)&entry, sizeof(entry)) != -ENOTDIR ||
      syscall3(SYS_GETDENTS, fd, (long)&entry, sizeof(entry) - 1) != -EINVAL ||
      syscall3(SYS_GETDENTS, fd, (long)&entry, -1) != -EINVAL ||
      syscall3(SYS_GETDENTS, fd, 0, sizeof(entry)) != -EFAULT || close(regular)) {
    return 3;
  }
  char *area = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  char *guard = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  // Native mmap advances a cursor; unmap the second complete VMA to leave a known hole.
  // Place the record 100 bytes before the boundary: a 280-byte copy then crosses
  // it. Exact offset 100 is a fixture choice; any value strictly inside the record
  // width forces full-range admission to fail before altering user memory.
  if (area == MAP_FAILED || guard == MAP_FAILED || guard != area + 4096 || munmap(guard, 4096) ||
      syscall3(SYS_GETDENTS, fd, (long)(area + 4096 - 100), sizeof(entry)) != -EFAULT || munmap(area, 4096)) {
    return 4;
  }
  // Failed copyout must leave the first entry available, and dup shares its cursor.
  int alias = dup(fd);
  if (alias < 0 || syscall3(SYS_GETDENTS, fd, (long)&entry, sizeof(entry)) != sizeof(entry) ||
      strcmp(entry.d_name, ".") || entry.d_ino != directory.st_ino || entry.d_type != DT_DIR ||
      entry.d_reclen != sizeof(entry) || entry.d_off != 1 ||
      syscall3(SYS_GETDENTS, alias, (long)&entry, sizeof(entry)) != sizeof(entry) || strcmp(entry.d_name, "..") ||
      entry.d_off != 2) {
    return 5;
  }
  if (syscall3(SYS_GETDENTS, fd, (long)&entry, sizeof(entry)) != sizeof(entry) || strcmp(entry.d_name, "one") ||
      entry.d_type != DT_DIR || rmdir("/libc-entries/one") ||
      syscall3(SYS_GETDENTS, alias, (long)&entry, sizeof(entry)) != sizeof(entry) || strcmp(entry.d_name, "two") ||
      rmdir("/libc-entries/two") || syscall3(SYS_GETDENTS, fd, (long)&entry, sizeof(entry)) != 0 ||
      syscall3(SYS_GETDENTS, alias, (long)&entry, sizeof(entry)) != 0 || rmdir("/libc-entries") ||
      syscall3(SYS_GETDENTS, fd, (long)&entry, sizeof(entry)) != 0 || close(alias) || close(fd)) {
    return 6;
  }
  errno = 0;
  if (opendir("/busybox.elf") != NULL || errno != ENOTDIR) {
    return 7;
  }
  DIR *stream = opendir("/dev");
  if (!stream) {
    return 8;
  }
  unsigned seen = 0;
  unsigned mounts = 0;
  errno = 0;
  for (;;) {
    struct dirent *next = readdir(stream);
    if (!next) {
      break;
    }
    if (!strcmp(next->d_name, "null")) {
      seen += next->d_type == DT_CHR ? 1 : 100;
    } else if (!strcmp(next->d_name, "shm")) {
      mounts += next->d_type == DT_DIR ? 1 : 100;
    }
  }
  const int read_error = errno;
  return closedir(stream) || read_error || seen != 1 || mounts != 1 ? 9 : 0;
}

enum { caught_sigbus_exit = 47 };

static void handle_sigbus(int signo) { _exit(signo == SIGBUS ? caught_sigbus_exit : 1); }

static int expect_sigbus(const volatile unsigned char *address, void (*handler)(int), int blocked) {
  const pid_t child = fork();
  if (child < 0) {
    return 0;
  }
  if (!child) {
    struct sigaction action = {0};
    action.sa_handler = handler;
    if (sigemptyset(&action.sa_mask) || sigaction(SIGBUS, &action, NULL)) {
      _exit(1);
    }
    if (blocked && (sigaddset(&action.sa_mask, SIGBUS) || sigprocmask(SIG_BLOCK, &action.sa_mask, NULL))) {
      _exit(1);
    }
    (void)*address;
    _exit(2);
  }
  int status;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != child) {
    return 0;
  }
  if (handler == handle_sigbus && !blocked) {
    return WIFEXITED(status) && WEXITSTATUS(status) == caught_sigbus_exit;
  }
  return WIFSIGNALED(status) && WTERMSIG(status) == SIGBUS;
}

static int file_mapping_runtime(size_t page) {
  const char *path = "/boundary_load.elf";
  int fd = open(path, O_RDONLY), writer = open(path, O_WRONLY), device = open("/dev/null", O_RDONLY);
  int scratch = open("/libc-mmap", O_CREAT | O_EXCL | O_RDWR, 0600);
  struct stat st;
  if (fd < 0 || writer < 0 || device < 0 || scratch < 0 || write(scratch, "x", 1) != 1 || fstat(fd, &st) || !page ||
      st.st_size <= (off_t)page || st.st_size % (off_t)page == 0) {
    return 1;
  }
  errno = 0;
  if (mmap(NULL, page, PROT_READ, MAP_PRIVATE, device, 0) != MAP_FAILED || errno != ENODEV ||
      mmap(NULL, page, PROT_READ, MAP_SHARED, fd, 0) != MAP_FAILED || errno != ENODEV) {
    return 2;
  }
  volatile char *snapshot = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE, scratch, 0);
  // Overwrite and extend before the first fault to distinguish a snapshot from a live file.
  if (snapshot == MAP_FAILED || lseek(scratch, 0, SEEK_CUR) != 1 || lseek(scratch, 0, SEEK_SET) != 0 ||
      write(scratch, "yz", 2) != 2 || snapshot[0] != 'x') {
    return 30;
  }
  for (size_t i = 1; i < page; ++i) {
    if (snapshot[i]) {
      return 31;
    }
  }
  snapshot[0] = 'a';
  snapshot[1] = 'b';
  errno = 0;
  if (madvise((void *)snapshot, page, MADV_DONTNEED) != -1 || errno != EINVAL) {
    return 32;
  }
  char bytes[2];
  if (lseek(scratch, 0, SEEK_SET) != 0 || read(scratch, bytes, 2) != 2 || memcmp(bytes, "yz", 2) ||
      ftruncate(scratch, 0) || lseek(scratch, 0, SEEK_END) != 0 || snapshot[0] != 'a' || snapshot[1] != 'b') {
    return 33;
  }
  volatile unsigned char *live = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, scratch, 0);
  if (live == MAP_FAILED || write(scratch, "yz", 2) != 2 || live[0] != 'y' || live[1] != 'z') {
    return 20;
  }
  // A child's sparse write must clear the dirty gap and leave the shared position at two.
  live[0] = 'M';
  live[2] = 'x';
  pid_t child = fork();
  if (!child) {
    _exit(pread(scratch, bytes, 1, 0) != 1 || bytes[0] != 'M' || lseek(scratch, 0, SEEK_CUR) != 2 ||
          pwrite(scratch, "W", 1, 4) != 1);
  }
  int status;
  if (child < 0 || waitpid(child, &status, 0) != child || status || lseek(scratch, 0, SEEK_CUR) != 2 || live[2] ||
      live[3] || live[4] != 'W' || pread(scratch, bytes, 2, 4) != 1 || bytes[0] != 'W') {
    return 45;
  }
  // The source and destination overlap through the file's own shared mapping.
  char *alias = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_SHARED, scratch, 0);
  if (alias == MAP_FAILED || ftruncate(scratch, (off_t)(2 * page))) {
    return 46;
  }
  memcpy(alias + page - 2, "ABC", 3);
  const int write_overlap =
      pwrite(scratch, alias + page - 2, 2, (off_t)page - 1) != 2 || memcmp(alias + page - 2, "AAB", 3);
  memcpy(alias + page - 2, "ABC", 3);
  const int read_overlap =
      pread(scratch, alias + page - 1, 2, (off_t)page - 2) != 2 || memcmp(alias + page - 2, "AAB", 3);
  if (munmap(alias, page) || lseek(scratch, 0, SEEK_CUR) != 2) {
    return 47;
  }
  if (write_overlap || read_overlap) {
    return 48 + write_overlap + 2 * read_overlap;
  }
  // 保留的视图从文件第二页开始。顺序 I/O 的重叠跨过多个复制块。
  char *view = alias + page;
  for (int writing = 0; writing <= 1; ++writing) {
    for (size_t i = 0; i < 514; ++i) {
      view[i] = (char)(i % 97);
    }
    const off_t start = (off_t)page + writing;
    if (lseek(scratch, start, SEEK_SET) != start ||
        (writing ? write(scratch, view, 513) : read(scratch, view + 1, 513)) != 513 ||
        lseek(scratch, 0, SEEK_CUR) != start + 513 || view[0]) {
      return 52;
    }
    for (size_t i = 0; i < 513; ++i) {
      if (view[i + 1] != (char)(i % 97)) {
        return 53;
      }
    }
  }
  // 第三页仍在映射范围内，但整页位于 EOF 之后。只提交可访问的前缀。
  const off_t end = (off_t)(2 * page);
  memcpy(view + page - 4, "abcd", 4);
  struct stat scratch_stat;
  if (pwrite(scratch, view + page, 1, end) != -1 || errno != EFAULT || fstat(scratch, &scratch_stat) ||
      scratch_stat.st_size != end || pread(scratch, view + page - 2, 4, end - 4) != 2 ||
      memcmp(view + page - 4, "abab", 4) || pwrite(scratch, view + page - 2, 4, end - 1) != 2 ||
      memcmp(view + page - 2, "aab", 3) || lseek(scratch, 0, SEEK_END) != end + 1 || lseek(scratch, 2, SEEK_SET) != 2 ||
      munmap(view, 2 * page)) {
    return 54;
  }
  int truncated = open("/libc-mmap", O_RDWR | O_TRUNC);
  if (truncated < 0 || close(truncated) || lseek(scratch, 0, SEEK_CUR) != 2 || lseek(scratch, 0, SEEK_END) != 0 ||
      !expect_sigbus(live, SIG_DFL, 0) || ftruncate(scratch, 2) || lseek(scratch, 0, SEEK_END) != 2 || live[0] ||
      live[1]) {
    return 27;
  }
  live[1] = 'r';
  if (lseek(scratch, 0, SEEK_SET) != 0 || read(scratch, bytes, 2) != 2 || bytes[0] || bytes[1] != 'r' ||
      truncate("/libc-mmap", 0) || lseek(scratch, 0, SEEK_END) != 0 || !expect_sigbus(live, SIG_DFL, 0) ||
      snapshot[0] != 'a' || snapshot[1] != 'b' || munmap((void *)live, page) || munmap((void *)snapshot, page)) {
    return 28;
  }
  if (pread(writer, bytes, 1, 0) != -1 || errno != EBADF ||
      mmap(NULL, page, PROT_READ, MAP_PRIVATE, writer, 0) != MAP_FAILED || errno != EACCES ||
      mmap(NULL, page, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0) != MAP_FAILED || errno != EACCES || close(writer) ||
      close(device) || close(scratch) || unlink("/libc-mmap")) {
    return 3;
  }
  const size_t used = (size_t)st.st_size % page;
  const off_t offset = st.st_size - (off_t)used;
  if (mmap(NULL, page, PROT_READ, MAP_PRIVATE, -1, 0) != MAP_FAILED || errno != EBADF ||
      mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, 1) != MAP_FAILED || errno != EINVAL ||
      mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, -(off_t)page) != MAP_FAILED || errno != EINVAL) {
    return 4;
  }
  unsigned char *data = mmap(NULL, 2 * page, PROT_READ, MAP_PRIVATE, fd, offset);
  unsigned char *beyond = mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, offset + (off_t)page);
  // A short read into a zeroed page supplies both the archive bytes and the expected tail.
  unsigned char expected[4096] = {0};
  const int ready = data != MAP_FAILED && beyond != MAP_FAILED && page <= sizeof(expected) &&
                    lseek(fd, 0, SEEK_CUR) == 0 && lseek(fd, offset, SEEK_SET) == offset &&
                    read(fd, expected, page) == (ssize_t)used;
  int error = 0;
  if (close(fd) || !ready) {
    error = 5;
  } else if (data[0] != 0xc3 || data[used - 1] != 0xd4 || memcmp(data, expected, page)) {
    error = 6;
  } else if (!expect_sigbus(data + page, SIG_DFL, 0)) {
    error = 34;
  } else if (!expect_sigbus(beyond, handle_sigbus, 0)) {
    error = 35;
  } else if (!expect_sigbus(beyond, SIG_IGN, 0) || !expect_sigbus(data + page, handle_sigbus, 1)) {
    error = 36;
  }
  if (beyond != MAP_FAILED && munmap(beyond, page) && !error) {
    error = 9;
  }
  if (error) {
    if (data != MAP_FAILED) {
      munmap(data, 2 * page);
    }
    return error;
  }
  errno = 0;
  if (getcwd((char *)data, page) || errno != EFAULT || mprotect(data, page, PROT_READ | PROT_WRITE) ||
      data[0] != 0xc3) {
    return 7;
  }
  data[0] = 37;
  data[page - 1] = 19;
  errno = 0;
  if (madvise(data, page, MADV_DONTNEED) != -1 || errno != EINVAL || data[0] != 37 || data[page - 1] != 19) {
    return 8;
  }
  unsigned char original;
  fd = open(path, O_RDONLY);
  if (fd < 0 || lseek(fd, offset, SEEK_SET) != offset || read(fd, &original, 1) != 1 || original != 0xc3 || close(fd) ||
      munmap(data, 2 * page)) {
    return 9;
  }
  return 0;
}

static int shm_open_fails(const char *name, int flags, int expected) {
  errno = 0;
  int fd = shm_open(name, flags, 0600);
  if (fd == -1) {
    return errno == expected;
  }
  close(fd);
  return 0;
}

static int shm_runtime(size_t page) {
  const char *invalid[] = {"", "/", "/.", "/..", "/libc/shm"};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
    errno = 0;
    if (shm_unlink(invalid[i]) != -1 || errno != EINVAL || !shm_open_fails(invalid[i], O_RDONLY, EINVAL)) {
      return 1;
    }
  }
  char too_long[NAME_MAX + 3];
  memset(too_long, 'x', sizeof(too_long));
  too_long[0] = '/';
  too_long[sizeof(too_long) - 1] = 0;
  if (!shm_open_fails(too_long, O_RDONLY, ENAMETOOLONG)) {
    return 1;
  }

  const char *name = "/libc-shm";
  const int create = O_CREAT | O_EXCL | O_RDWR;
  int fd = shm_open(name, create, 0600);
  if (fd < 0) {
    return 2;
  }
  int reader = shm_open(name, O_RDONLY, 0);
  struct stat st;
  int error = 0;
  const size_t length = 3 * page;
  volatile unsigned char *shared = MAP_FAILED, *readonly = MAP_FAILED, *third = MAP_FAILED;
  if (reader < 0 || !shm_open_fails(name, create, EEXIST) || fcntl(fd, F_GETFD) != FD_CLOEXEC ||
      fcntl(reader, F_GETFD) != FD_CLOEXEC || fstat(fd, &st) || st.st_size || ftruncate(fd, (off_t)page) ||
      fstat(reader, &st) || st.st_size != (off_t)page || write(fd, "A", 1) != 1) {
    error = 3;
  } else {
    shared = mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    readonly = mmap(NULL, length, PROT_READ, MAP_SHARED, reader, 0);
    third = mmap(NULL, page, PROT_READ, MAP_SHARED, reader, (off_t)(2 * page));
    if (shared == MAP_FAILED || readonly == MAP_FAILED || third == MAP_FAILED || shared[0] != 'A' ||
        readonly[0] != 'A' || readonly[page - 1] || mprotect((void *)readonly, page, PROT_READ | PROT_WRITE) != -1 ||
        errno != EACCES || getcwd((char *)readonly, page) || errno != EFAULT) {
      error = 4;
    } else {
      char byte;
      shared[0] = 'B';
      if (readonly[0] != 'B' || read(reader, &byte, 1) != 1 || byte != 'B' || write(fd, "C", 1) != 1 ||
          shared[1] != 'C' || readonly[1] != 'C') {
        error = 5;
      } else if (ftruncate(fd, (off_t)page) || lseek(fd, 0, SEEK_END) != (off_t)page || readonly[0] != 'B' ||
                 readonly[1] != 'C') {
        error = 6;
      }
    }
  }

  // Each operation removes a resident page. Keep both original mappings and offsets live.
  for (int by_open = 0; !error && by_open <= 1; ++by_open) {
    shared[page - 1] = 'X';
    if (by_open) {
      int truncated = shm_open(name, O_RDWR | O_TRUNC, 0);
      if (truncated < 0 || close(truncated)) {
        error = 6;
        break;
      }
    } else if (ftruncate(fd, 0)) {
      error = 6;
      break;
    }
    char byte;
    if (fstat(reader, &st) || st.st_size || lseek(fd, 0, SEEK_CUR) != (off_t)page || lseek(reader, 0, SEEK_CUR) != 1 ||
        read(reader, &byte, 1) != 0 || !expect_sigbus(shared, SIG_DFL, 0) || ftruncate(fd, (off_t)page) ||
        fstat(fd, &st) || st.st_size != (off_t)page || read(reader, &byte, 1) != 1 || byte) {
      error = 6;
      break;
    }
    for (size_t i = 0; i < page; ++i) {
      if (shared[i] || readonly[i]) {
        error = 6;
        break;
      }
    }
    if (error) {
      break;
    }
    shared[0] = 'B';
    shared[1] = 'C';
    if (readonly[0] != 'B' || readonly[1] != 'C' || lseek(reader, 0, SEEK_SET) != 0 || read(reader, &byte, 1) != 1 ||
        byte != 'B') {
      error = 5;
    }
  }

  if (!error) {
    char tail[2] = {'x', 'y'};
    const size_t end = page - sizeof(tail);
    shared[end - 1] = 'P';
    shared[end] = 'X';
    shared[page - 1] = 'Y';
    if (ftruncate(fd, (off_t)end) || lseek(reader, 0, SEEK_END) != (off_t)end || readonly[end - 1] != 'P' ||
        shared[end] || shared[page - 1] || readonly[end] || readonly[page - 1]) {
      error = 11;
    } else {
      // Stores beyond EOF are shared, but must not become file data on regrowth.
      shared[end] = 'x';
      shared[page - 1] = 'y';
      if (readonly[end] != 'x' || readonly[page - 1] != 'y' || read(reader, tail, sizeof(tail)) != 0 ||
          ftruncate(fd, (off_t)page) || fstat(reader, &st) || st.st_size != (off_t)page || readonly[end - 1] != 'P' ||
          shared[end] || shared[page - 1] || readonly[end] || readonly[page - 1] ||
          read(reader, tail, sizeof(tail)) != sizeof(tail) || tail[0] || tail[1]) {
        error = 12;
      }
    }
  }

  // Both crossings start with two dirty bytes past EOF in the old page.
  for (int by_write = 0; !error && by_write <= 1; ++by_write) {
    const size_t boundary = by_write ? 2 * page : page;
    const size_t prefix = boundary - 3;
    const off_t end = (off_t)boundary - 2;
    const off_t size = (off_t)boundary + 2;
    const off_t cursor = by_write ? size : (off_t)page;
    if (ftruncate(fd, end) || lseek(reader, -1, SEEK_END) != (off_t)prefix) {
      error = 11;
      break;
    }
    shared[prefix] = 'P';
    shared[boundary - 2] = 'x';
    shared[boundary - 1] = 'y';
    if (readonly[boundary - 2] != 'x' || readonly[boundary - 1] != 'y') {
      error = 5;
      break;
    }
    if (by_write) {
      if (lseek(fd, size - 1, SEEK_SET) != size - 1 || write(fd, "W", 1) != 1) {
        error = 5;
        break;
      }
    } else if (ftruncate(fd, size)) {
      error = 12;
      break;
    }

    const char expected[] = {'P', 0, 0, 0, by_write ? 'W' : 0};
    char bytes[sizeof(expected)];
    if (fstat(reader, &st) || st.st_size != size || lseek(fd, 0, SEEK_CUR) != cursor ||
        read(reader, bytes, sizeof(bytes)) != sizeof(bytes) || memcmp(bytes, expected, sizeof(bytes)) ||
        shared[0] != 'B' || readonly[1] != 'C') {
      error = 12;
      break;
    }
    for (size_t i = 0; i < sizeof(expected); ++i) {
      if (shared[prefix + i] != expected[i] || readonly[prefix + i] != expected[i]) {
        error = 5;
        break;
      }
    }
    if (error) {
      break;
    }
    shared[boundary] = 'M';
    if (readonly[boundary] != 'M' || (by_write && (third[0] != 'M' || third[1] != 'W'))) {
      error = 5;
      break;
    }
    if (lseek(reader, -2, SEEK_CUR) != (off_t)boundary || read(reader, bytes, 2) != 2 || bytes[0] != 'M' ||
        bytes[1] != expected[4] || ftruncate(fd, (off_t)boundary) || fstat(fd, &st) || st.st_size != (off_t)boundary ||
        lseek(fd, 0, SEEK_CUR) != cursor || lseek(reader, 0, SEEK_CUR) != size || readonly[prefix] != 'P' ||
        !expect_sigbus(by_write ? third : readonly + boundary, SIG_DFL, 0)) {
      error = 6;
      break;
    }
    if (lseek(reader, -2, SEEK_CUR) != (off_t)boundary || read(reader, bytes, 1) != 0 || ftruncate(fd, size) ||
        fstat(reader, &st) || st.st_size != size || lseek(fd, 0, SEEK_CUR) != cursor || read(reader, bytes, 2) != 2 ||
        bytes[0] || bytes[1] || shared[prefix] != 'P' || shared[boundary] || shared[boundary + 1] ||
        readonly[boundary] || readonly[boundary + 1] || (by_write && (third[0] || third[1]))) {
      error = 12;
      break;
    }
    shared[boundary] = 'R';
    if (readonly[boundary] != 'R' || (by_write && third[0] != 'R') || lseek(reader, -2, SEEK_CUR) != (off_t)boundary ||
        read(reader, bytes, 1) != 1 || bytes[0] != 'R') {
      error = 5;
    }
  }

  int cleanup = close(fd);
  cleanup |= reader >= 0 && close(reader);
  cleanup |= third != MAP_FAILED && munmap((void *)third, page);
  cleanup |= shm_unlink(name);
  // Only the two mappings retain the old bytes when the name is reused.
  if (!error && (cleanup || !shm_open_fails(name, O_RDONLY, ENOENT))) {
    error = 7;
  }
  if (!error) {
    fd = shm_open(name, create, 0600);
    if (fd < 0) {
      error = 7;
    } else if (fstat(fd, &st) || st.st_size || ftruncate(fd, (off_t)page)) {
      error = 8;
    } else {
      volatile char *fresh = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
      if (fresh == MAP_FAILED || fresh[0] || fresh[page - 1]) {
        error = 8;
      } else {
        shared[page - 1] = 'D';
        fresh[0] = 'E';
        if (readonly[0] != 'B' || readonly[page - 1] != 'D' || fresh[0] != 'E' || fresh[page - 1] || ftruncate(fd, 0) ||
            fstat(fd, &st) || st.st_size || readonly[0] != 'B' || readonly[page - 1] != 'D' ||
            ftruncate(fd, (off_t)page) || fstat(fd, &st) || st.st_size != (off_t)page || fresh[0] || fresh[page - 1] ||
            write(fd, "F", 1) != 1 || fresh[0] != 'F' || readonly[0] != 'B' || readonly[page - 1] != 'D') {
          error = 9;
        }
      }
      cleanup |= fresh != MAP_FAILED && munmap((void *)fresh, page);
      cleanup |= ftruncate(fd, 0);
    }
    if (fd >= 0) {
      cleanup |= close(fd);
      cleanup |= shm_unlink(name);
    }
  }
  cleanup |= readonly != MAP_FAILED && munmap((void *)readonly, length);
  cleanup |= shared != MAP_FAILED && munmap((void *)shared, length);
  if (error) {
    return error;
  }
  return cleanup ? 10 : 0;
}

// Resolve TLS afresh after fork; the compiler may otherwise reuse a TLS address
// cached in a preserved register before the fork syscall.
__attribute__((noinline)) static int tls_matches(unsigned long value, unsigned long zero, int error) {
  return tls_value == value && tls_zero == zero && errno == error;
}

int main(int argc, char **argv) {
  if (tls_value != 0x12345678 || tls_zero) {
    return 90;
  }
  if (!argc) {
    return argv && !argv[0] && !environ[0] ? 39 : 111;
  }
  // Match exec_probe's exact limit fixtures: 64 argv plus 64 environment strings
  // hit 128 total; "bytes" plus NUL uses 6 bytes and 16377 'a's plus NUL use
  // 16378, totaling the inclusive 16384-byte native exec budget.
  if (!strcmp(argv[0], "count")) {
    if (argc != 64 || argv[64]) {
      return 112;
    }
    for (int i = 1; i < argc; ++i) {
      if (strcmp(argv[i], "x")) {
        return 112;
      }
    }
    for (int i = 0; i < 64; ++i) {
      char name[] = "M00";
      name[1] = (char)('0' + i / 10);
      name[2] = (char)('0' + i % 10);
      const char *value = getenv(name);
      if (!environ[i] || !value || strcmp(value, "1")) {
        return 112;
      }
    }
    return !environ[64] ? 39 : 112;
  }
  if (!strcmp(argv[0], "bytes")) {
    if (argc != 2 || argv[2] || environ[0] || strlen(argv[1]) != 16377) {
      return 113;
    }
    for (int i = 0; i < 16377; ++i) {
      if (argv[1][i] != 'a') {
        return 113;
      }
    }
    return 39;
  }
  if (argc == 3 && !strcmp(argv[1], "fd-after-exec")) {
    int input, output;
    if (sscanf(argv[2], "%d %d", &input, &output) != 2 || !closed_on_exec(input) || !closed_on_exec(output)) {
      return 141;
    }
    return closed_on_exec(200) && fcntl(201, F_GETFD) == 0 && fcntl(201, F_GETFL) == O_RDONLY ? 39 : 140;
  }
  if (argc == 3 && !strcmp(argv[1], "setid-after-exec")) {
    return setid_after_exec(argv[2]);
  }
  if (argc != 2) {
    return 90;
  }
  if (!strcmp(argv[1], "pause")) {
    struct sigaction action = {.sa_handler = handle_usr1, .sa_flags = SA_RESTART};
    sigset_t mask;
    if (sigemptyset(&action.sa_mask) || sigaction(SIGUSR1, &action, NULL) || sigemptyset(&mask) ||
        sigaddset(&mask, SIGUSR2) || sigprocmask(SIG_SETMASK, &mask, NULL)) {
      return 98;
    }
    // users.signals sends SIGUSR1 only after observing this thread asleep.
    errno = 0;
    return pause() == -1 && errno == EINTR && delivered && poll_mask_matches(&mask) ? 42 : 98;
  }
  if (!strcmp(argv[1], "permissions")) {
    return filesystem_permissions_runtime();
  }
  if (!strcmp(argv[1], "file-modes")) {
    return file_modes_runtime();
  }
  if (!strcmp(argv[1], "file-times")) {
    return file_times_runtime();
  }
  if (!strcmp(argv[1], "links")) {
    return links_runtime();
  }
  if (!strcmp(argv[1], "flush")) {
    return flush_runtime();
  }
  if (!strcmp(argv[1], "resource-limits")) {
    return resource_limits_runtime();
  }
  if (!strcmp(argv[1], "rlimit-after-exec")) {
    return limit_is(RLIMIT_NOFILE, 16, 64) ? 39 : 72;
  }
  if (!strcmp(argv[1], "umask-after-exec")) {
    return umask(0) == 027 ? 39 : 72;
  }
  if (!strcmp(argv[1], "system-snapshot")) {
    return system_snapshot_runtime();
  }
  if (!strcmp(argv[1], "system-affinity")) {
    return system_affinity_runtime();
  }
  if (!strcmp(argv[1], "system-memory")) {
    return system_memory_runtime();
  }
  if (!strcmp(argv[1], "system-commands")) {
    return system_commands_runtime();
  }
  if (!strcmp(argv[1], "credentials-after-exec")) {
    return getuid() == 99 && geteuid() == 99 && getgid() == 99 && getegid() == 99 ? 37 : 29;
  }
  if (!strcmp(argv[1], "saved-ids-after-exec")) {
    return saved_ids_after_exec();
  }
  if (!strcmp(argv[1], "snapshot")) {
    return executable_snapshot_child();
  }
  if (!strcmp(argv[1], "group-after-exec")) {
    char byte;
    return getpgrp() == getpid() && write(STDOUT_FILENO, "E", 1) == 1 && read(STDIN_FILENO, &byte, 1) == 0 ? 39 : 98;
  }
  if (!strcmp(argv[1], "cwd-after-exec")) {
    char cwd[256];
    const int peer = filesystem_peer_cpu();
    return peer >= 0 && getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/cwd-moved") && current_cpu() == peer ? 39 : 199;
  }
  if (!strcmp(argv[1], "after-exec")) {
    const char *value = getenv("MOSS_TEST"), *empty = getenv("MOSS_EMPTY"), *equal = getenv("MOSS_EQ");
    return value && !strcmp(value, "value with spaces") && empty && !*empty && equal && !strcmp(equal, "a=b") ? 39
                                                                                                              : 110;
  }
  if (strcmp(argv[1], "runtime")) {
    return 90;
  }
  // The validation init process and its children start with root credentials.
  if (getuid() != 0 || geteuid() != 0 || getgid() != 0 || getegid() != 0 || getppid() <= 0) {
    return 104;
  }
  int uname_error = uname_runtime();
  if (uname_error) {
    return 230 + uname_error;
  }
  int terminal_error = terminal_runtime();
  if (terminal_error) {
    return 200 + terminal_error;
  }
  int access_error = access_runtime();
  if (access_error) {
    return 215 + access_error;
  }
  int cwd_error = working_directory_runtime();
  if (cwd_error) {
    return 170 + cwd_error;
  }
  if (!process_group_runtime()) {
    return 161;
  }
  if (!signal_runtime()) {
    return 105;
  }
  if (!pipe_runtime()) {
    return 106;
  }
  int copyout_error = pipe_copyout_runtime();
  if (copyout_error) {
    return 50 + copyout_error;
  }
  int poll_error = poll_runtime();
  if (poll_error) {
    return 10 + poll_error;
  }
  int descriptor_error = descriptor_runtime();
  if (descriptor_error) {
    return 135 + descriptor_error;
  }
  int stream_error = stream_redirection_runtime();
  if (stream_error) {
    return 140 + stream_error;
  }
  int snapshot_error = executable_snapshot_runtime();
  if (snapshot_error) {
    return 150 + snapshot_error;
  }
  int rename_error = rename_runtime();
  if (rename_error) {
    return 155 + rename_error;
  }
  int truncate_error = truncate_runtime();
  if (truncate_error) {
    return 240 + truncate_error;
  }
  int seek_fd = open("/fixture.bin", O_RDONLY);
  if (seek_fd < 0 || syscall3(SYS_LSEEK, seek_fd, 0, 1L << 32) != -EINVAL ||
      syscall3(SYS_LSEEK, seek_fd, 0, -1) != -EINVAL || lseek(seek_fd, 0, SEEK_CUR) != 0 || close(seek_fd)) {
    return 155;
  }
  int directory_error = directory_runtime();
  if (directory_error) {
    return 114 + directory_error;
  }
  directory_error = directory_entries_runtime();
  if (directory_error) {
    return 125 + directory_error;
  }
#if defined(__x86_64__)
  unsigned long base = 0, after = 0;
  if (syscall2(SYS_ARCH_PRCTL, 0x1003, (long)&base) || !base || syscall2(SYS_ARCH_PRCTL, 0, 0) != -EINVAL ||
      syscall2(SYS_ARCH_PRCTL, 0x1002, 1) != -EINVAL || syscall2(SYS_ARCH_PRCTL, 0x1002, -1) != -EINVAL ||
      syscall2(SYS_ARCH_PRCTL, 0x1003, 1) != -EFAULT || syscall2(SYS_ARCH_PRCTL, 0x1003, (long)&after) ||
      after != base) {
    return 103;
  }
#endif
  // Two pages test allocator startup and a later byte (4096) beyond the first
  // page; independent parent/child TLS markers verify COW isolation after fork.
  char *buffer = malloc(8192);
  if (!buffer) {
    return 91;
  }
  memset(buffer, 0x5a, 8192);
  tls_value = 37;
  tls_zero = 19;
  errno = 0;
  if (close(-1) != -1 || errno != EBADF || getpid() <= 0 || buffer[4096] != 0x5a) {
    return 92;
  }
  free(buffer);
  if (sched_yield() != 0 || tls_value != 37 || tls_zero != 19) {
    return 93;
  }
  jmp_buf saved;
  int jump = setjmp(saved);
  if (!jump) {
    longjmp(saved, 37);
  }
  if (jump != 37) {
    return 95;
  }
  // Binary-exact inputs/results avoid rounding tolerance and cover compiler-rt
  // arithmetic/conversion paths across float, double, long double and integers.
  volatile float single = 1.5F;
  volatile double twice = 2.0;
  volatile long double wide = 4.0L;
  volatile long long integer = 7;
  const float factor = single;
  if (factor * single != 2.25F || twice * single != 3.0 || twice / 4.0 != 0.5 || wide / twice != 2.0L ||
      (long long)(wide + single) != 5 || (float)wide != 4.0F || (long double)integer != 7.0L) {
    return 96;
  }
  long initial_break = syscall1(SYS_BRK, 0);
  if (initial_break <= 0) {
    return 109;
  }
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  const int shared_flags = MAP_SHARED | MAP_ANONYMOUS;
  errno = 0;
  if (mmap(NULL, page, PROT_READ | PROT_EXEC, shared_flags, -1, 0) != MAP_FAILED || errno != EACCES ||
      mmap(NULL, page, PROT_READ, shared_flags | MAP_PRIVATE, -1, 0) != MAP_FAILED || errno != EINVAL) {
    return 60;
  }
  errno = 0;
  if (mmap(NULL, page, PROT_READ, shared_flags, 0, 0) != MAP_FAILED || errno != EINVAL ||
      mmap(NULL, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, (off_t)page) != MAP_FAILED || errno != EINVAL) {
    return 65;
  }
  int file_error = file_mapping_runtime(page);
  if (file_error) {
    return 80 + file_error;
  }
  int shm_error = shm_runtime(page);
  if (shm_error) {
    return 188 + shm_error;
  }
  char *readonly = mmap(NULL, page, PROT_READ, shared_flags, -1, 0);
  errno = 0;
  if (readonly == MAP_FAILED || readonly[0] || getcwd(readonly, page) || errno != EFAULT || readonly[0] ||
      munmap(readonly, page)) {
    return 61;
  }
  if (mprotect(readonly, page, PROT_READ) != -1 || errno != ENOMEM) {
    return 71;
  }
  // Leave the right page untouched until the child splits the mapping and faults it in.
  char *mapping = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, shared_flags, -1, 0);
  volatile char *shared = mapping;
  if (mapping == MAP_FAILED || shared[0] || shared[page]) {
    return 62;
  }
  if (mprotect(mapping + 1, page, PROT_READ) != -1 || errno != EINVAL ||
      mprotect(mapping, page, PROT_READ | PROT_EXEC) != -1 || errno != EACCES ||
      mprotect(mapping, 0, PROT_READ) != -1 || errno != EINVAL) {
    return 72;
  }
  shared[0] = 'P';
  errno = 0;
  if (madvise(mapping, page, MADV_DONTNEED) != -1 || errno != EINVAL || shared[0] != 'P') {
    return 77;
  }
  // Probe copyout and copyin without faulting the worker. Keep the mapping intact for the child's split.
  errno = 0;
  if (mprotect(mapping, 3 * page, PROT_READ) || getcwd(mapping, page) || errno != EFAULT || shared[0] != 'P') {
    return 73;
  }
  errno = 0;
  if (mprotect(mapping, 3 * page, PROT_NONE) || write(STDOUT_FILENO, mapping, 1) != -1 || errno != EFAULT) {
    return 74;
  }
  errno = 0;
  if (getcwd(mapping, page) || errno != EFAULT || mprotect(mapping, 3 * page, PROT_READ | PROT_WRITE) ||
      shared[0] != 'P') {
    return 75;
  }
  shared[page] = 'M';
  errno = E2BIG;
  pid_t child = fork();
  if (child < 0) {
    return 97;
  }
  if (!child) {
    if (!tls_matches(37, 19, E2BIG)) {
      _exit(98);
    }
    if (syscall1(SYS_BRK, 0) != initial_break) {
      _exit(109);
    }
    if (shared[0] != 'P' || shared[page] != 'M' || munmap(mapping + page, page) || getcwd(mapping + page, page) ||
        errno != EFAULT || shared[2 * page]) {
      _exit(63);
    }
    // Restoring write access with two owners must keep the left page shared.
    errno = 0;
    if (mprotect(mapping, 1, PROT_READ) || getcwd(mapping, page) || errno != EFAULT ||
        mprotect(mapping, page, PROT_READ | PROT_WRITE) || shared[0] != 'P') {
      _exit(76);
    }
    // Repeating the cut must leave both shared fragments writable.
    if (munmap(mapping + page, page)) {
      _exit(66);
    }
    shared[0] = 'L';
    shared[2 * page] = 'R';
    if (munmap(mapping, 3 * page)) {
      _exit(67);
    }
    errno = 0;
    if (getcwd(mapping, page) || errno != EFAULT) {
      _exit(68);
    }
    errno = 0;
    if (getcwd(mapping + 2 * page, page) || errno != EFAULT) {
      _exit(69);
    }
    // A forked libc must be able to acquire new anonymous memory, not only
    // reuse the parent's already-mapped allocator arenas.
    char *area = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED || area[0] || area[page - 1]) {
      _exit(107);
    }
    area[0] = 37;
    area[page - 1] = 19;
    errno = 0;
    if (madvise(area, page, MADV_WILLNEED) != -1 || errno != EINVAL || area[0] != 37 || area[page - 1] != 19) {
      _exit(78);
    }
    if (madvise(area, 1, MADV_DONTNEED) || area[0] || area[page - 1]) {
      _exit(79);
    }
    if (munmap(area, page)) {
      _exit(108);
    }
    tls_value = 101;
    tls_zero = 202;
    errno = EDOM;
    // Thirty-two yields provide repeated save/restore opportunities; this
    // bounded fixture count is not proof that every CPU interleaving occurs.
    for (int i = 0; i < 32; ++i) {
      sched_yield();
      if (!tls_matches(101, 202, EDOM)) {
        _exit(99);
      }
    }
    char *args[] = {"libc_validation", "after-exec", NULL};
    char *environment[] = {"MOSS_TEST=value with spaces", "MOSS_EMPTY=", "MOSS_EQ=a=b", NULL};
    execve("/libc_validation.elf", args, environment);
    _exit(100);
  }
  for (int i = 0; i < 32; ++i) {
    sched_yield();
    if (!tls_matches(37, 19, E2BIG)) {
      return 101;
    }
  }
  int status = 0;
  if (waitpid(child, &status, 0) != child || !WIFEXITED(status) || WEXITSTATUS(status) != 39) {
    return 102;
  }
  if (shared[0] != 'L' || shared[page] != 'M' || shared[2 * page] != 'R') {
    return 64;
  }
  // The parent now owns the last mapping of all three backing frames.
  void *warm = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (warm == MAP_FAILED || pages_freed_by_unmap(warm, page) == LONG_MIN) {
    return 64;
  }
  const long freed = pages_freed_by_unmap(mapping, 3 * page);
  if (freed == LONG_MIN) {
    return 64;
  }
  if (freed < 3) {
    return 70;
  }
  return write(1, "mlibc runtime ok\n", 17) == 17 ? 37 : 94;
}
