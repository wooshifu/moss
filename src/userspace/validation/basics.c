#include "validation/internal.h"
#include <moss/monitor.h>
#include <moss/poll.h>

static int decimal_equal(const char *actual, const char *expected) {
  while (*actual && *actual == *expected) {
    ++actual;
    ++expected;
  }
  return *actual == *expected;
}

unsigned long numbers_regression(void) {
  // These are the 64-bit unsigned/signed boundaries, rather than arbitrary
  // canaries. Signed subtraction stays representable while constructing MIN.
  const unsigned long unsigned_max = ~0UL;
  const long signed_min = -0x7fffffffffffffffL - 1;
  const long signed_max = 0x7fffffffffffffffL;
  char buffer[MOSS_DECIMAL_BUFFER_SIZE];
  unsigned long errors =
      ultoa(unsigned_max, buffer, sizeof(buffer)) != 20 || !decimal_equal(buffer, "18446744073709551615");
  errors |=
      (unsigned long)(ltoa(signed_min, buffer, sizeof(buffer)) != 20 || !decimal_equal(buffer, "-9223372036854775808"))
      << 1;
  errors |=
      (unsigned long)(ltoa(signed_max, buffer, sizeof(buffer)) != 19 || !decimal_equal(buffer, "9223372036854775807"))
      << 2;

  // A one-byte destination admits only NUL. Nonzero neighbours catch the old
  // zero-value fast path writing two bytes and signed formatting skipping NUL.
  unsigned char one[3] = {0xa5, 0xa5, 0xa5};
  errors |= (unsigned long)(ultoa(0, (char *)one + 1, 1) != 0 || one[0] != 0xa5 || one[1] != 0 || one[2] != 0xa5) << 3;
  one[1] = 0xa5;
  errors |=
      (unsigned long)(ltoa(signed_min, (char *)one + 1, 1) != 0 || one[0] != 0xa5 || one[1] != 0 || one[2] != 0xa5)
      << 4;
  one[1] = 0xa5;
  errors |= (unsigned long)(ultoa(unsigned_max, (char *)one + 1, 0) != 0 || ltoa(signed_min, (char *)one + 1, 0) != 0 ||
                            one[1] != 0xa5)
            << 5;
  // Four bytes admit a three-character prefix and NUL, never the low digits.
  errors |= (unsigned long)(ultoa(12345, buffer, 4) != 3 || !decimal_equal(buffer, "123") ||
                            ltoa(signed_min, buffer, 4) != 3 || !decimal_equal(buffer, "-92"))
            << 6;

  long ends[2];
  if (pipe(ends) != 0) {
    return errors | (1UL << 7);
  }
  long child = fork();
  if (child == 0) {
    if (close((int)ends[0]) != 0 || dup2((int)ends[1], 1) != 1 || close((int)ends[1]) != 0) {
      _exit(99);
    }
    // Capture the real output helpers through Moss write syscalls. Width 22
    // adds two spaces to each 20-character boundary value; small width 3 also
    // covers zero/sign padding. The complete output fits one 4096-byte pipe.
    print_ulong(unsigned_max);
    print("\n");
    print_num_padded(unsigned_max, 22);
    print("\n");
    print_long(signed_min);
    print("\n");
    print_snum_padded(signed_min, 22);
    print("\n");
    print_num_padded(0, 3);
    print("\n");
    print_snum_padded(-1, 3);
    print("\n");
    _exit(37);
  }
  int failed = close((int)ends[1]) != 0 || child < 0;
  const char expected[] = "18446744073709551615\n"
                          "  18446744073709551615\n"
                          "-9223372036854775808\n"
                          "  -9223372036854775808\n"
                          "  0\n"
                          " -1\n";
  unsigned long received = 0;
  char chunk[32];
  long count;
  // Drain even mismatched output before reaping, so regressions cannot strand
  // the writer behind pipe backpressure. The chunk size is a bounded stack choice.
  while ((count = read((int)ends[0], chunk, sizeof(chunk))) > 0) {
    for (long i = 0; i < count; ++i, ++received) {
      failed |= received >= sizeof(expected) - 1 || chunk[i] != expected[received];
    }
  }
  failed |= count < 0 || received != sizeof(expected) - 1;
  failed |= close((int)ends[0]) != 0;
  if (child > 0) {
    failed |= !wait_exit(child, 37);
  }
  return errors | ((unsigned long)(failed != 0) << 7);
}

static int wait_for_pipe_sleep(long child, long fd) {
  // Op 39 checks the sleeping syscall frame and fd for this case.
  long ready;
  while ((ready = control(39, child, fd)) == 0) {
    sched_yield();
  }
  return ready == 1;
}

enum { PIPE_POLL_MS = 1000, PIPE_POLL_NS = PIPE_POLL_MS * 1000000 };

static int wait_for_poll_sleep(long parent) {
  struct moss_domain_info info;
  unsigned long start;
  if (clock_gettime_ns(&start) != 0) {
    return 0;
  }
  // Only poll can sleep between phases on the parent's nonblocking pipe.
  while (syscall3(SYS_DOMAIN_INFO, parent, (long)&info, sizeof(info)) == 0 && info.sampled_ns - start < PIPE_POLL_NS) {
    if (info.state == 3) { // ProcessState::Sleeping
      return 1;
    }
    sched_yield();
  }
  return 0;
}

static int poll_pipe(int fd, int16_t events, int16_t expected) {
  struct moss_pollfd entry = {.fd = fd, .events = events};
  unsigned long start, end;
  // A lost wake can still report readiness on the deadline's final scan.
  return clock_gettime_ns(&start) == 0 && syscall3(SYS_POLL, (long)&entry, 1, PIPE_POLL_MS) == 1 &&
         entry.revents == expected && clock_gettime_ns(&end) == 0 && end - start < PIPE_POLL_NS;
}

static unsigned long pipe_poll_wakes(unsigned char record[static sizeof(vm_rodata)]) {
  enum { O_NONBLOCK = 0x800 };
  int ends[2];
  if (pipe2(ends, O_NONBLOCK) != 0) {
    return 1;
  }
  const long self = syscall0(SYS_DOMAIN_SELF);
  const long parent = self > 0 ? syscall2(SYS_CAP_DUPLICATE, self, MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DUPLICATE) : -1;
  const long child = parent > 0 && syscall2(SYS_CAP_SET_INHERIT, parent, 1) == 0 ? fork() : -1;
  if (child == 0) {
    if (close(ends[0]) != 0 || !wait_for_poll_sleep(parent) ||
        write(ends[1], vm_rodata, sizeof(vm_rodata)) != sizeof(vm_rodata)) {
      _exit(91);
    }
    // The full pipe becomes writable only after the parent drains the record.
    if (!poll_pipe(ends[1], MOSS_POLLOUT, MOSS_POLLOUT) || !wait_for_poll_sleep(parent)) {
      _exit(92);
    }
    _exit(close(ends[1]) == 0 ? 37 : 93);
  }
  unsigned long errors = close(ends[1]) != 0 || child < 0;
  if (parent > 0) {
    errors |= syscall1(SYS_CAP_CLOSE, parent) != 0;
  }
  if (self > 0) {
    errors |= syscall1(SYS_CAP_CLOSE, self) != 0;
  }
  if (!errors) {
    errors |= (unsigned long)!poll_pipe(ends[0], MOSS_POLLIN, MOSS_POLLIN) << 1;
    // Control 39 with -1 observes a committed one-entry poll on the full pipe.
    errors |= (unsigned long)!wait_for_pipe_sleep(child, -1) << 7;
    errors |=
        (unsigned long)(read(ends[0], record, sizeof(vm_rodata)) != sizeof(vm_rodata) || record[0] != vm_rodata[0])
        << 2;
    errors |= (unsigned long)!poll_pipe(ends[0], 0, MOSS_POLLHUP) << 3;
    errors |= (unsigned long)(read(ends[0], record, 1) != 0) << 4;
  }
  errors |= (unsigned long)(close(ends[0]) != 0) << 5;
  if (child > 0) {
    errors |= (unsigned long)!wait_exit(child, 37) << 6;
  }
  return errors;
}

static volatile int pipe_writer_signal;

static void pipe_writer_handler(int signo) { pipe_writer_signal = signo; }

static unsigned long pipe_atomic_interrupt(void) {
  long ends[2];
  if (pipe(ends) != 0) {
    return 1;
  }
  // Leave room for all but the last byte of a PIPE_BUF record.
  const long child = write((int)ends[1], "!", 1) == 1 ? fork() : -1;
  if (child == 0) {
    const struct sigaction_t action = {(unsigned long)pipe_writer_handler, 0, 0};
    if (close((int)ends[0]) != 0 || moss_sigaction(SIGUSR1, &action, 0) != 0) {
      _exit(91);
    }
    const long result = write((int)ends[1], vm_rodata, sizeof(vm_rodata));
    _exit(result == -4 && pipe_writer_signal == SIGUSR1 ? 37 : 92); // EINTR
  }
  unsigned long errors = close((int)ends[1]) != 0 || child < 0;
  if (child > 0) {
    if (!wait_for_pipe_sleep(child, ends[1]) || kill(child, SIGUSR1) != 0) {
      errors |= 2;
      (void)kill(child, SIGKILL);
    }
    // Reap before draining so the reader cannot make the write succeed.
    errors |= (unsigned long)!wait_exit(child, 37) << 2;
  }
  if (!errors) {
    unsigned char marker;
    errors |= (unsigned long)(read((int)ends[0], &marker, 1) != 1 || marker != '!') << 3;
    errors |= (unsigned long)(read((int)ends[0], &marker, 1) != 0) << 4;
  }
  errors |= (unsigned long)(close((int)ends[0]) != 0) << 5;
  return errors;
}

static unsigned long pipe_stream(unsigned char record[static sizeof(vm_rodata)], int close_reader) {
  // Odd drains move both ring positions across the wrap on successive refills.
  enum { CAPACITY = sizeof(vm_rodata), DRAIN = 1025, BLOCK = 8 * DRAIN, TOTAL = 8 * BLOCK };
  long ends[2];
  if (pipe(ends) != 0) {
    return 1;
  }
  const long child = fork();
  if (child == 0) {
    const struct sigaction_t action = {(unsigned long)pipe_writer_handler, 0, SA_RESTART};
    if (close((int)ends[0]) != 0 || moss_sigaction(SIGPIPE, &action, 0) != 0) {
      _exit(91);
    }
    unsigned char data[BLOCK];
    for (unsigned base = 0; base < TOTAL; base += BLOCK) {
      for (unsigned i = 0; i < BLOCK; ++i) {
        data[i] = (unsigned char)((base + i) % 251);
      }
      const long written = write((int)ends[1], data, BLOCK);
      if (close_reader && base == TOTAL - BLOCK) {
        if (written != CAPACITY + DRAIN || pipe_writer_signal != SIGPIPE) {
          _exit(92);
        }
        pipe_writer_signal = 0;
        _exit(write((int)ends[1], data, 1) == -32 && pipe_writer_signal == SIGPIPE ? 37 : 93); // EPIPE
      }
      if (written != BLOCK || pipe_writer_signal) {
        _exit(94);
      }
    }
    _exit(37);
  }
  unsigned long errors = close((int)ends[1]) != 0 || child < 0;
  for (unsigned offset = 0; !errors && offset < TOTAL;) {
    const unsigned remaining = TOTAL - offset;
    if (remaining > CAPACITY) {
      if (!wait_for_pipe_sleep(child, ends[1])) {
        errors = 2;
        break;
      }
      // The last write has refilled the ring after one drain of its own data.
      if (close_reader && offset == TOTAL - BLOCK + DRAIN) {
        break;
      }
    } else if (!poll_pipe((int)ends[0], 0, MOSS_POLLHUP)) {
      errors = 4;
      break;
    }
    const unsigned count = remaining > CAPACITY ? DRAIN : remaining;
    if (read((int)ends[0], record, count) != count) {
      errors = 8;
      break;
    }
    for (unsigned i = 0; i < count; ++i) {
      errors |= (unsigned long)(record[i] != (offset + i) % 251) << 4;
    }
    offset += count;
  }
  if (!errors && !close_reader) {
    errors |= (unsigned long)(read((int)ends[0], record, 1) != 0) << 5;
  }
  errors |= (unsigned long)(close((int)ends[0]) != 0) << 6;
  if (child > 0) {
    if (errors) {
      (void)kill(child, SIGKILL);
    }
    errors |= (unsigned long)!wait_exit(child, 37) << 7;
  }
  return errors;
}

unsigned long pipe_atomic_write(void) {
  long ends[2];
  if (pipe(ends) != 0) {
    return 1;
  }
  enum { RECORDS_PER_WRITER = 4 };
  // One marker leaves both writers' first PIPE_BUF-sized records one byte short of fitting.
  // After draining it, each complete record must wrap around the ring.
  unsigned char record[4096];
  long writers[2] = {-1, -1};
  unsigned long errors = write((int)ends[1], "!", 1) != 1 ? 2 : 0;
  for (unsigned w = 0; w < 2 && !errors; ++w) {
    writers[w] = fork();
    if (writers[w] == 0) {
      if (close((int)ends[0]) != 0) {
        _exit(91);
      }
      for (unsigned seq = 0; seq < RECORDS_PER_WRITER; ++seq) {
        const unsigned tag = 2 * seq + w;
        for (unsigned i = 0; i < sizeof(record); ++i) {
          record[i] = (unsigned char)(i + tag);
        }
        if (write((int)ends[1], record, sizeof(record)) != sizeof(record)) {
          _exit(92);
        }
      }
      _exit(37);
    }
    if (writers[w] < 0) {
      errors = 4;
      break;
    }
    if (!wait_for_pipe_sleep(writers[w], ends[1])) {
      errors = 8;
    }
  }
  errors |= (unsigned long)(close((int)ends[1]) != 0) << 4;
  if (!errors) {
    errors |= (unsigned long)(read((int)ends[0], record, sizeof(record)) != 1 || record[0] != '!') << 5;
    // Either writer may win. Drain even malformed records before reaping.
    unsigned next[2] = {0};
    long count;
    while ((count = read((int)ends[0], record, sizeof(record))) > 0) {
      const unsigned tag = record[0];
      const unsigned w = tag % 2;
      if (count != sizeof(record) || tag >= 2 * RECORDS_PER_WRITER || tag / 2 != next[w]) {
        errors |= 64;
        continue;
      }
      ++next[w];
      for (unsigned i = 1; i < sizeof(record); ++i) {
        errors |= (unsigned long)(record[i] != (unsigned char)(i + tag)) << 7;
      }
    }
    errors |= (unsigned long)(count != 0 || next[0] != RECORDS_PER_WRITER || next[1] != RECORDS_PER_WRITER) << 8;
  }
  errors |= (unsigned long)(close((int)ends[0]) != 0) << 9;
  for (unsigned w = 0; w < 2; ++w) {
    if (writers[w] > 0) {
      errors |= (unsigned long)!wait_exit(writers[w], 37) << 10;
    }
  }
  if (!errors) {
    errors = pipe_atomic_interrupt() << 19;
  }
  if (!errors) {
    errors = pipe_poll_wakes(record) << 11;
  }
  if (!errors) {
    errors = pipe_stream(record, 0) << 25;
  }
  return errors ? errors : pipe_stream(record, 1) << 33;
}

unsigned long pipe_multi_reader(void) {
  long ends[2], reports[2];
  if (pipe(ends) != 0) {
    return 1;
  }
  if (pipe(reports) != 0) {
    close((int)ends[0]);
    close((int)ends[1]);
    return 2;
  }

  long readers[2] = {-1, -1};
  unsigned long errors = 0;
  for (unsigned i = 0; i < 2; ++i) {
    readers[i] = fork();
    if (readers[i] == 0) {
      if (close((int)ends[1]) != 0 || close((int)reports[0]) != 0) {
        _exit(91);
      }
      char bytes[2] = {0};
      long count = read((int)ends[0], bytes, sizeof(bytes));
      // Each reader reports only its first read. Either can get the short payload.
      const char report = count == 0 ? 'E' : 'D';
      if (write((int)reports[1], &report, 1) != 1) {
        _exit(92);
      }
      if (count != 0) {
        if (count != 1 || bytes[0] != '!' || bytes[1] != 0) {
          _exit(93);
        }
        count = read((int)ends[0], bytes, sizeof(bytes));
      }
      _exit(count == 0 ? 37 : 94);
    }
    if (readers[i] < 0 || !wait_for_pipe_sleep(readers[i], ends[0])) {
      errors = 4;
      break;
    }
  }
  errors |= (unsigned long)(close((int)reports[1]) != 0) << 3;
  char report;
  // Wait for consumption before checking that both readers are asleep again.
  if (!errors && (write((int)ends[1], "!", 1) != 1 || read((int)reports[0], &report, 1) != 1 || report != 'D')) {
    errors = 16;
  }
  for (unsigned i = 0; i < 2 && !errors; ++i) {
    errors |= (unsigned long)!wait_for_pipe_sleep(readers[i], ends[0]) << 5;
  }
  errors |= (unsigned long)(close((int)ends[1]) != 0) << 6;
  errors |= (unsigned long)(close((int)ends[0]) != 0) << 7;
  for (unsigned i = 0; i < 2; ++i) {
    if (readers[i] > 0) {
      errors |= (unsigned long)!wait_exit(readers[i], 37) << 8;
    }
  }
  if (!errors) {
    errors |= (unsigned long)(read((int)reports[0], &report, 1) != 1 || report != 'E') << 9;
  }
  errors |= (unsigned long)(close((int)reports[0]) != 0) << 10;
  return errors;
}

unsigned long user_ranges(void) {
  unsigned check = 0;
  unsigned long failures = 0;
#define CHECK_RANGE(expr)                                                                                              \
  do {                                                                                                                 \
    if (!(expr))                                                                                                       \
      failures |= 1UL << check;                                                                                        \
    ++check;                                                                                                           \
  } while (0)
  // 2^47 is the exclusive user limit; 0x1000 lies in inherited kernel mappings.
  // Near-end and negative ranges test wrap/overflow. 0x180000000 (6 GiB) is
  // the kernel-installed SIGRETURN_PAGE, which mmap/munmap must preserve.
  // 0x32 adds unsupported MAP_FIXED, and prot bit 8 is outside R/W/X.
  CHECK_RANGE(syscall1(SYS_DEBUG_PRINT, 0) == -22);
  CHECK_RANGE(syscall1(SYS_DEBUG_PRINT, 0x800000000000L) == -14);
  CHECK_RANGE(syscall3(SYS_WRITE, 1, 0x800000000000L, 0) == -22); // current Moss zero-count ABI
  CHECK_RANGE(syscall3(SYS_WRITE, 1, 0x1000, 1) == -14);
  CHECK_RANGE(syscall3(SYS_WRITE, 1, -2L, 4) == -14);
  CHECK_RANGE(syscall3(SYS_CLOCK_GETTIME, 0, (long)"read-only", 0) == -14);
  CHECK_RANGE(syscall6(SYS_MMAP, 0x1000, 4096, 3, 0x22, -1, 0) == -22);
  CHECK_RANGE(syscall6(SYS_MMAP, 0x800000000000L - 4096, 8192, 3, 0x22, -1, 0) == -22);
  CHECK_RANGE(syscall6(SYS_MMAP, 0x180000000L, 4096, 3, 0x22, -1, 0) == -22);
  CHECK_RANGE(syscall6(SYS_MMAP, 0, 4096, 3, 0x32, -1, 0) == -22); // MAP_FIXED unsupported
  CHECK_RANGE(syscall6(SYS_MMAP, 0, 4096, 8, 0x22, -1, 0) == -22);
  CHECK_RANGE(syscall6(SYS_MMAP, 0, 4096, 3, 0x22, -1, 4096) == -22);
  CHECK_RANGE(syscall6(SYS_MMAP, 0, 0x7fffffffffffffffL, 3, 0x22, -1, 0) == -12);
  CHECK_RANGE(syscall2(SYS_MUNMAP, 0x180000000L, 4096) == -22);
  CHECK_RANGE(syscall2(SYS_MUNMAP, -4096L, 8192) == -22);
  char too_long[1024]; // Native MAX_PATH_LEN bytes, with no terminating NUL.
  for (unsigned i = 0; i < sizeof(too_long); ++i) {
    too_long[i] = 'a';
  }
  CHECK_RANGE(syscall3(SYS_OPEN, (long)too_long, 0, 0) == -36);
  long first = syscall6(SYS_MMAP, 0, 4096, 3, 0x22, -1, 0);
  CHECK_RANGE(first > 0);
  if (first > 0) {
    long second = syscall6(SYS_MMAP, first + 4096, 4096, 3, 0x22, -1, 0);
    CHECK_RANGE(second == first + 4096);
    if (second == first + 4096) {
      // Page offsets 4094/4092/4093 leave 2/4/3 bytes respectively in the
      // first VMA, forcing the u32 mask, u64 clock and path to cross into the next.
      unsigned char *mask = (unsigned char *)(first + 4094);
      mask[0] = 1;
      mask[1] = 0;
      mask[2] = 0;
      mask[3] = 0;
      CHECK_RANGE(syscall3(20, 0, 4, (long)mask) == 0);                  // copy_from_user across VMAs
      CHECK_RANGE(syscall3(SYS_CLOCK_GETTIME, 0, first + 4092, 0) == 0); // Moss writes one u64, crossing VMAs
      const char name[] = "/missing-range-test";
      char *path = (char *)(first + 4093);
      for (unsigned i = 0; i < sizeof(name); ++i) {
        path[i] = name[i];
      }
      CHECK_RANGE(syscall3(SYS_OPEN, (long)path, 0, 0) == -2); // string spans two VMAs
    }
    if (second > 0) {
      CHECK_RANGE(syscall2(SYS_MUNMAP, second, 4096) == 0);
    }
    CHECK_RANGE(syscall3(SYS_CLOCK_GETTIME, 0, first + 4092, 0) == -14); // second VMA now absent
    long collision = syscall6(SYS_MMAP, first, 4096, 3, 0x22, -1, 0);
    CHECK_RANGE(collision > 0 && collision != first);
    if (collision > 0 && collision != first) {
      CHECK_RANGE(syscall2(SYS_MUNMAP, collision, 4096) == 0);
    }
    CHECK_RANGE(syscall2(SYS_MUNMAP, first, 4096) == 0);
  }
  long none = syscall6(SYS_MMAP, 0, 4096, 0, 0x22, -1, 0);
  CHECK_RANGE(none > 0);
  if (none > 0) {
    CHECK_RANGE(syscall3(SYS_WRITE, 1, none, 1) == -14);
    CHECK_RANGE(syscall3(SYS_CLOCK_GETTIME, 0, none, 0) == -14);
    CHECK_RANGE(syscall2(SYS_MUNMAP, none, 4096) == 0);
  }
#undef CHECK_RANGE
  return failures;
}
