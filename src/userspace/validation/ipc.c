#include "validation/internal.h"
#include <limits.h>

// The freestanding validation image has no libc; Clang lowers zeroing the
// fixed-size IPC message aggregate to this routine.
void *memset(void *destination, int value, unsigned long count) {
  volatile unsigned char *bytes = (volatile unsigned char *)destination;
  for (unsigned long i = 0; i < count; ++i) {
    bytes[i] = (unsigned char)value;
  }
  return destination;
}

enum {
  IPC_EPERM = 1,
  IPC_ESRCH = 3,
  IPC_EINTR = 4,
  IPC_EBADF = 9,
  IPC_ECHILD = 10,
  IPC_EAGAIN = 11,
  IPC_EACCES = 13,
  IPC_EFAULT = 14,
  IPC_EBUSY = 16,
  IPC_EINVAL = 22,
  IPC_EPIPE = 32,
  IPC_ETIMEDOUT = 110
};
static volatile int ipc_signal_seen;
// Bounds broken test services so a regression fails instead of hanging validation.
static const unsigned long ipc_call_timeout_ns = 5000000000UL;

static void ipc_signal_handler(int signo) { ipc_signal_seen = signo; }

static long deadline_after(unsigned long offset_ns) {
  unsigned long now = 0;
  return clock_gettime_ns(&now) == 0 ? (long)(now + offset_ns) : -1;
}

static long ipc_call(unsigned long endpoint, const struct moss_ipc_message *request, struct moss_ipc_message *response,
                     long deadline) {
  return syscall6(SYS_IPC_CALL, (long)endpoint, (long)request, (long)response, deadline, 0, 0);
}

static long ipc_receive(unsigned long endpoint, struct moss_ipc_message *request, unsigned long *reply) {
  return syscall3(SYS_IPC_RECEIVE, (long)endpoint, (long)request, (long)reply);
}

static long ipc_reply(unsigned long reply, const struct moss_ipc_message *response) {
  return syscall2(SYS_IPC_REPLY, (long)reply, (long)response);
}

static int ipc_set_nice(int target) {
  // The native getpriority result uses Linux's 20 - nice encoding.
  long priority = syscall2(SYS_GETPRIORITY, 0, 0);
  return priority >= 1 && priority <= 40 && syscall1(SYS_NICE, target + priority - 20) == target;
}

static int domain_exited(unsigned long domain, int code, unsigned int signal) {
  struct moss_domain_exit status = {0};
  return syscall1(SYS_DOMAIN_WAIT, (long)domain) == 0 &&
         syscall2(SYS_DOMAIN_STATUS, (long)domain, (long)&status) == 0 && status.code == code &&
         status.signal == signal;
}

// This position-independent entry reads its exit code from the new domain's
// startup stack. It has no relocations or dependency on the caller's libc.
__attribute__((naked, noinline, used, aligned(16))) static void spawned_stack_exit(void) {
#if defined(__x86_64__)
  __asm__ volatile("mov (%rsi), %edi\n\tmov $1, %eax\n\tsyscall\n\tud2");
#elif defined(__riscv)
  __asm__ volatile("lw a0, 0(a1)\n\tli a7, 1\n\tecall\n\tebreak");
#else
  __asm__ volatile("ldr w0, [x1]\n\tmov x8, #1\n\tsvc #0\n\tbrk #0");
#endif
}

// Raw image code cannot call libc; keep these embedded syscall numbers in sync
// with the shared ABI for both scope recovery and approval revocation.
// Alignment keeps this short entry inside the single page snapshotted for the image.
_Static_assert(SYS_NANOSLEEP == 86 && SYS_EXIT == 1, "raw domain syscall numbers changed");
__attribute__((naked, noinline, used, aligned(64))) static void spawned_delayed_exit(void) {
#if defined(__x86_64__)
  __asm__ volatile("mov %rsi, %rdi\n\txor %esi, %esi\n\tmov $86, %eax\n\tsyscall\n\t"
                   "mov $37, %edi\n\tmov $1, %eax\n\tsyscall\n\tud2");
#elif defined(__riscv)
  __asm__ volatile("mv a0, a1\n\tli a1, 0\n\tli a7, 86\n\tecall\n\tli a0, 37\n\tli a7, 1\n\tecall\n\tebreak");
#else
  __asm__ volatile("mov x0, x1\n\tmov x1, xzr\n\tmov x8, #86\n\tsvc #0\n\t"
                   "mov x0, #37\n\tmov x8, #1\n\tsvc #0\n\tbrk #0");
#endif
}

// A previously admitted domain must still execute after its approval is
// revoked. The stack supplies a native nanosecond duration and exit code.
__attribute__((naked, noinline, used, aligned(16))) static void spawned_sleep_exit(void) {
#if defined(__x86_64__)
  __asm__ volatile("mov %rsi, %rbx\n\tmov %rbx, %rdi\n\txor %esi, %esi\n\tmov $86, %eax\n\tsyscall\n\t"
                   "mov 8(%rbx), %edi\n\tmov $1, %eax\n\tsyscall\n\tud2");
#elif defined(__riscv)
  __asm__ volatile("mv s0, a1\n\tmv a0, s0\n\tli a1, 0\n\tli a7, 86\n\tecall\n\t"
                   "lw a0, 8(s0)\n\tli a7, 1\n\tecall\n\tebreak");
#else
  __asm__ volatile("mov x19, x1\n\tmov x0, x19\n\tmov x1, xzr\n\tmov x8, #86\n\tsvc #0\n\t"
                   "ldr w0, [x19, #8]\n\tmov x8, #1\n\tsvc #0\n\tbrk #0");
#endif
}

static int ipc_expect_spawn_error(long factory, struct moss_domain_spawn *image, long expected) {
  long result = syscall2(SYS_DOMAIN_SPAWN, factory, (long)image);
  if (result > 0) {
    (void)syscall1(SYS_DOMAIN_TERMINATE, result);
    (void)syscall1(SYS_DOMAIN_WAIT, result);
    (void)syscall1(SYS_CAP_CLOSE, result);
  }
  return result == expected;
}

static long ipc_return_code_cap(long source) {
  struct moss_ipc_endpoints endpoint = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoint) != 0) {
    return -1;
  }
  if (syscall2(SYS_CAP_SET_INHERIT, (long)endpoint.receive, 1) != 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
    return -1;
  }
  long child = fork();
  if (child == 0) {
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    const unsigned long sent_rights = MOSS_CAP_CODE_EXEC | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE;
    if (ipc_receive(endpoint.receive, &request, &reply) != 1 || request.payload[0] != 'c' ||
        request.rights != sent_rights || request.capability == 0) {
      _exit(91);
    }
    const struct moss_ipc_message response = {
        .size = 1, .capability = request.capability, .rights = MOSS_CAP_CODE_EXEC, .payload = {'c'}};
    _exit(ipc_reply(reply, &response) == 0 ? 37 : 92);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
  long returned = -1;
  if (child > 0) {
    const struct moss_ipc_message request = {.size = 1,
                                             .capability = (unsigned long)source,
                                             .rights = MOSS_CAP_CODE_EXEC | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE,
                                             .payload = {'c'}};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long result = deadline > 0 ? ipc_call(endpoint.send, &request, &response, deadline) : -1;
    if (result != 1 || response.payload[0] != 'c' || response.rights != MOSS_CAP_CODE_EXEC ||
        response.capability == 0) {
      (void)kill(child, SIGKILL);
    }
    int child_ok = wait_exit(child, 37);
    if (result == 1 && response.payload[0] == 'c' && response.rights == MOSS_CAP_CODE_EXEC &&
        response.capability != 0 && child_ok) {
      returned = (long)response.capability;
    } else if (response.capability != 0) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
  return returned;
}

// Each fork is a separate issuer incarnation. Only the explicitly inherited
// approval handle lets it issue; the caller retains revocation authority.
static long ipc_approve_from_child(long approver, long version, int delegated) {
  struct moss_ipc_endpoints endpoint = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoint) != 0) {
    return -1;
  }
  if (syscall2(SYS_CAP_SET_INHERIT, (long)endpoint.receive, 1) != 0 ||
      (delegated && syscall2(SYS_CAP_SET_INHERIT, approver, 1) != 0)) {
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
    return -1;
  }
  long child = fork();
  if (child == 0) {
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (syscall0(SYS_CODE_AUTHORITY) != -IPC_EACCES || ipc_receive(endpoint.receive, &request, &reply) != 1 ||
        request.capability == 0 || request.rights != MOSS_CAP_MAP_READ) {
      _exit(91);
    }
    long approved = syscall2(SYS_CODE_APPROVE, approver, (long)request.capability);
    if (!delegated) {
      const struct moss_ipc_message denied = {.size = 1, .payload = {'n'}};
      _exit(approved == -IPC_EBADF && ipc_reply(reply, &denied) == 0 ? 37 : 92);
    }
    if (approved <= 0) {
      _exit(93);
    }
    const struct moss_ipc_message issued = {.size = 1,
                                            .capability = (unsigned long)approved,
                                            .rights = MOSS_CAP_CODE_EXEC | MOSS_CAP_CODE_IDENTIFY | MOSS_CAP_TRANSFER |
                                                      MOSS_CAP_DUPLICATE,
                                            .payload = {'a'}};
    _exit(ipc_reply(reply, &issued) == 0 ? 37 : 94);
  }
  long unmarked = delegated ? syscall2(SYS_CAP_SET_INHERIT, approver, 0) : 0;
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
  long result = -1;
  if (unmarked != 0 && child > 0) {
    (void)kill(child, SIGKILL);
  }
  if (child > 0 && unmarked == 0) {
    const struct moss_ipc_message request = {
        .size = 1, .capability = (unsigned long)version, .rights = MOSS_CAP_MAP_READ, .payload = {'v'}};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long received = deadline > 0 ? ipc_call(endpoint.send, &request, &response, deadline) : -1;
    int valid =
        received == 1 && response.payload[0] == (delegated ? 'a' : 'n') && (response.capability != 0) == delegated &&
        response.rights ==
            (delegated ? (MOSS_CAP_CODE_EXEC | MOSS_CAP_CODE_IDENTIFY | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE) : 0);
    if (!valid) {
      (void)kill(child, SIGKILL);
    }
    int child_ok = wait_exit(child, 37);
    if (valid && child_ok) {
      result = delegated ? (long)response.capability : 0;
    } else if (response.capability != 0) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (child > 0 && unmarked != 0) {
    (void)wait_exit(child, 37);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
  return result;
}

unsigned long ipc_domain_spawn(void) {
  // Exceed capability::Table's current 64 slots: one approved version must
  // supply a text range that cannot fit as one handle per executable page.
  enum { CODE_RANGE_TEST_PAGES = 65 };
  static unsigned char mutable_code[CODE_RANGE_TEST_PAGES * MOSS_DOMAIN_PAGE_BYTES]
      __attribute__((aligned(MOSS_DOMAIN_PAGE_BYTES)));
  static unsigned char readback[MOSS_DOMAIN_PAGE_BYTES];
  struct moss_domain_layout layout = {0};
  if (syscall1(SYS_DOMAIN_LAYOUT, (long)&layout) != 0 || layout.page_size != MOSS_DOMAIN_PAGE_BYTES ||
      layout.stack_size < 16 || layout.stack_top <= layout.stack_size) {
    return 1;
  }

  const unsigned long entry = (unsigned long)spawned_stack_exit;
  const unsigned long code_page = entry & ~(MOSS_DOMAIN_PAGE_BYTES - 1UL);
  const unsigned long stack_pointer = layout.stack_top - 16;
  const unsigned char initial_stack[16] = {37};
  // The executable version must remain unchanged after its source is edited.
  volatile unsigned char *source = mutable_code;
  const volatile unsigned char *original = (const volatile unsigned char *)code_page;
  const unsigned char snapshot_marker = 0xa5;
  const unsigned long last_page = CODE_RANGE_TEST_PAGES - 1;
  for (unsigned long i = 0; i < MOSS_DOMAIN_PAGE_BYTES; ++i) {
    source[i] = snapshot_marker;
    source[last_page * MOSS_DOMAIN_PAGE_BYTES + i] = original[i];
  }
  struct moss_domain_page page = {.address = code_page,
                                  .source = code_page,
                                  .size = MOSS_DOMAIN_PAGE_BYTES,
                                  .flags = MOSS_DOMAIN_PAGE_READ | MOSS_DOMAIN_PAGE_EXEC};
  struct moss_domain_spawn image = {.entry = entry,
                                    .stack_pointer = stack_pointer,
                                    .stack_source = (unsigned long)initial_stack,
                                    .stack_size = sizeof(initial_stack),
                                    .arg0 = 99,
                                    .arg1 = stack_pointer,
                                    .pages = (unsigned long)&page,
                                    .page_count = 1};
  unsigned long errors = 0;
  long factory = syscall0(SYS_DOMAIN_FACTORY);
  long authority = syscall0(SYS_CODE_AUTHORITY);
  long single = syscall1(SYS_CODE_SNAPSHOT, (long)(mutable_code + last_page * MOSS_DOMAIN_PAGE_BYTES));
  errors |= (unsigned long)(single <= 0 || syscall2(SYS_CODE_READ, single, (long)readback) != 0 ||
                            readback[entry - code_page] != original[entry - code_page])
            << 18;
  errors |= (unsigned long)(single <= 0 || syscall1(SYS_CODE_PAGE_COUNT, single) != 1) << 25;
  if (single > 0) {
    (void)syscall1(SYS_CAP_CLOSE, single);
  }
  long version = syscall2(SYS_CODE_SNAPSHOT_RANGE, (long)mutable_code, CODE_RANGE_TEST_PAGES);
  if (factory <= 0 || authority <= 0 || version <= 0) {
    return errors | 1;
  }
  errors |= (unsigned long)(syscall1(SYS_CODE_PAGE_COUNT, version) != CODE_RANGE_TEST_PAGES) << 26;
  errors |= (unsigned long)(syscall2(SYS_CODE_SNAPSHOT_RANGE, (long)mutable_code, MOSS_DOMAIN_MAX_IMAGE_PAGES + 1) !=
                            -IPC_EINVAL)
            << 19;
  errors |= (unsigned long)(syscall2(SYS_CODE_SNAPSHOT_RANGE, (long)(layout.stack_top - MOSS_DOMAIN_PAGE_BYTES), 2) !=
                            -IPC_EFAULT)
            << 20;
  for (unsigned long i = 0; i < sizeof(mutable_code); ++i) {
    source[i] = 0;
  }
  errors |= (unsigned long)(syscall2(SYS_CODE_READ, version, (long)readback) != 0 || readback[0] != snapshot_marker)
            << 21;
  errors |=
      (unsigned long)(syscall6(SYS_CODE_READ_RANGE, version, 0, (long)mutable_code, CODE_RANGE_TEST_PAGES, 0, 0) != 0 ||
                      source[0] != snapshot_marker ||
                      source[last_page * MOSS_DOMAIN_PAGE_BYTES + entry - code_page] != original[entry - code_page])
      << 24;
  errors |= (unsigned long)(syscall6(SYS_CODE_READ_RANGE, version, last_page, (long)readback, 1, 0, 0) != 0) << 10;
  for (unsigned long i = 0; i < MOSS_DOMAIN_PAGE_BYTES; ++i) {
    if (readback[i] != original[i]) {
      errors |= 1UL << 11;
      break;
    }
  }
  errors |= (unsigned long)(syscall6(SYS_CODE_READ_RANGE, version, CODE_RANGE_TEST_PAGES, (long)readback, 1, 0, 0) !=
                            -IPC_EINVAL)
            << 22;
  errors |= (unsigned long)(syscall2(SYS_CODE_APPROVE, 0, version) != -IPC_EBADF) << 12;
  long reduced_authority = syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_TRANSFER);
  errors |=
      (unsigned long)(reduced_authority <= 0 || syscall2(SYS_CODE_APPROVE, reduced_authority, version) != -IPC_EACCES)
      << 13;
  if (reduced_authority > 0) {
    (void)syscall1(SYS_CAP_CLOSE, reduced_authority);
  }
  page.source = 0;
  page.size = 0;
  page.code = (unsigned long)version;
  page.code_page_index = last_page;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EACCES) << 14;
  long approved = syscall2(SYS_CODE_APPROVE, authority, version);
  if (approved <= 0) {
    return errors | (1UL << 15);
  }
  errors |= (unsigned long)(syscall2(SYS_CODE_READ, approved, (long)readback) != -IPC_EACCES) << 16;
  errors |= (unsigned long)(syscall1(SYS_CODE_PAGE_COUNT, approved) != -IPC_EACCES) << 27;
  page.code = (unsigned long)approved;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, 0, (long)&image) != -IPC_EBADF);
  long limited = syscall2(SYS_CAP_DUPLICATE, factory, MOSS_CAP_TRANSFER);
  errors |= (unsigned long)(limited <= 0 || syscall2(SYS_DOMAIN_SPAWN, limited, (long)&image) != -IPC_EACCES) << 1;
  if (limited > 0) {
    (void)syscall1(SYS_CAP_CLOSE, limited);
  }
  struct moss_ipc_endpoints delegation = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&delegation) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)delegation.receive, 1) != 0) {
    return errors | (1UL << 2);
  }
  long child = fork();
  if (child == 0) {
    if (syscall0(SYS_DOMAIN_FACTORY) != -IPC_EACCES || syscall0(SYS_CODE_AUTHORITY) != -IPC_EACCES) {
      _exit(96);
    }
    struct moss_ipc_message incoming = {0};
    unsigned long reply = 0;
    struct moss_domain_spawn invalid_image = {0};
    if (ipc_receive(delegation.receive, &incoming, &reply) != 1 || incoming.rights != MOSS_CAP_DOMAIN_SPAWN ||
        incoming.capability == 0 ||
        syscall2(SYS_DOMAIN_SPAWN, (long)incoming.capability, (long)&invalid_image) != -IPC_EINVAL) {
      _exit(97);
    }
    const struct moss_ipc_message accepted = {.size = 1, .payload = {37}};
    _exit(ipc_reply(reply, &accepted) == 0 ? 37 : 98);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)delegation.receive);
  if (child > 0) {
    const struct moss_ipc_message delegated = {
        .size = 1, .capability = (unsigned long)factory, .rights = MOSS_CAP_DOMAIN_SPAWN, .payload = {37}};
    struct moss_ipc_message accepted = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long sent = deadline > 0 ? ipc_call(delegation.send, &delegated, &accepted, deadline) : -1;
    if (sent != 1 || accepted.payload[0] != 37) {
      (void)kill(child, SIGKILL);
    }
    errors |= (unsigned long)(sent != 1 || accepted.payload[0] != 37 || !wait_exit(child, 37)) << 2;
  } else {
    errors |= 1UL << 2;
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)delegation.send);
  page.flags |= MOSS_DOMAIN_PAGE_WRITE;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EINVAL) << 3;
  page.flags &= ~MOSS_DOMAIN_PAGE_WRITE;
  image.entry = stack_pointer;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EINVAL) << 4;
  image.entry = entry;
  page.code_page_index = CODE_RANGE_TEST_PAGES;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EINVAL) << 23;
  page.code_page_index = last_page;
  page.code = 0;
  page.source = code_page;
  page.size = MOSS_DOMAIN_PAGE_BYTES;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EINVAL) << 17;
  page.flags = MOSS_DOMAIN_PAGE_READ;
  page.code_page_index = 0;
  page.source = 1;
  page.size = 1;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image) != -IPC_EFAULT) << 5;
  page.flags = MOSS_DOMAIN_PAGE_READ | MOSS_DOMAIN_PAGE_EXEC;
  page.source = 0;
  page.size = 0;
  page.code = (unsigned long)approved;
  page.code_page_index = last_page;

  const unsigned long guard = layout.stack_top - layout.stack_size - layout.page_size;
  struct moss_domain_page pages[] = {page,
                                     {.address = guard, .flags = MOSS_DOMAIN_PAGE_READ},
                                     {.address = layout.stack_top, .flags = MOSS_DOMAIN_PAGE_READ}};
  image.pages = (unsigned long)pages;
  image.page_count = 3;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EINVAL) << 28;
  pages[1].address -= layout.page_size;
  long domain = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
  (void)syscall1(SYS_CAP_CLOSE, factory);
  (void)syscall1(SYS_CAP_CLOSE, authority);
  (void)syscall1(SYS_CAP_CLOSE, version);
  (void)syscall1(SYS_CAP_CLOSE, approved);
  if (domain <= 0) {
    return errors | (1UL << 6);
  }
  long diagnostic_id = syscall1(SYS_DOMAIN_ID, domain);
  errors |= (unsigned long)(diagnostic_id <= 1 || syscall3(SYS_WAITPID, diagnostic_id, 0, 1) != -IPC_ECHILD) << 7;
  errors |= (unsigned long)!domain_exited((unsigned long)domain, 37, 0) << 8;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, domain) != 0) << 9;
  return errors;
}

unsigned long ipc_code_revocation(void) {
  static unsigned char code_copy[MOSS_DOMAIN_PAGE_BYTES] __attribute__((aligned(MOSS_DOMAIN_PAGE_BYTES)));
  struct moss_domain_layout layout = {0};
  if (syscall1(SYS_DOMAIN_LAYOUT, (long)&layout) != 0 || layout.page_size != MOSS_DOMAIN_PAGE_BYTES ||
      layout.stack_size < 16 || layout.stack_top <= layout.stack_size) {
    return 1;
  }

  const unsigned long entry = (unsigned long)spawned_sleep_exit;
  const unsigned long code_page = entry & ~(MOSS_DOMAIN_PAGE_BYTES - 1UL);
  const unsigned long stack_pointer = layout.stack_top - 16;
  // Keep the first domain alive while its already admitted code is revoked.
  const unsigned long live_domain_delay_ns = 300000000UL;
  const unsigned long initial_stack[2] = {live_domain_delay_ns, 37};
  const volatile unsigned char *original = (const volatile unsigned char *)code_page;
  for (unsigned long i = 0; i < MOSS_DOMAIN_PAGE_BYTES; ++i) {
    code_copy[i] = original[i];
  }
  struct moss_domain_page page = {.address = code_page, .flags = MOSS_DOMAIN_PAGE_READ | MOSS_DOMAIN_PAGE_EXEC};
  struct moss_domain_spawn image = {.entry = entry,
                                    .stack_pointer = stack_pointer,
                                    .stack_source = (unsigned long)initial_stack,
                                    .stack_size = sizeof(initial_stack),
                                    .arg1 = stack_pointer,
                                    .pages = (unsigned long)&page,
                                    .page_count = 1};
  unsigned long errors = 0;
  long factory = syscall0(SYS_DOMAIN_FACTORY);
  long authority = syscall0(SYS_CODE_AUTHORITY);
  long other_scope = syscall0(SYS_CODE_AUTHORITY);
  long version = syscall1(SYS_CODE_SNAPSHOT, (long)code_copy);
  long approved = 0, identify = 0, stale = 0, transferred = 0, revoker = 0, approver = 0, second = 0;
  long domain = 0, second_domain = 0;
  if (factory <= 0 || authority <= 0 || other_scope <= 0 || version <= 0) {
    errors |= 1;
    goto cleanup;
  }
  for (unsigned long i = 0; i < MOSS_DOMAIN_PAGE_BYTES; ++i) {
    code_copy[i] = 0;
  }
  approved = syscall2(SYS_CODE_APPROVE, authority, version);
  if (approved <= 0) {
    errors |= 1UL << 1;
    goto cleanup;
  }
  identify = syscall2(SYS_CAP_DUPLICATE, approved, MOSS_CAP_CODE_IDENTIFY);
  stale = syscall2(SYS_CAP_DUPLICATE, approved, MOSS_CAP_CODE_EXEC | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE);
  revoker = syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_REVOKE);
  approver = syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_APPROVE);
  if (identify <= 0 || stale <= 0 || revoker <= 0 || approver <= 0) {
    errors |= (unsigned long)(identify <= 0) << 2 | (unsigned long)(stale <= 0) << 3 |
              (unsigned long)(revoker <= 0) << 4 | (unsigned long)(approver <= 0) << 5;
    goto cleanup;
  }
  page.code = (unsigned long)approved;
  domain = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
  if (domain <= 0) {
    errors |= 1UL << 3;
    goto cleanup;
  }
  struct moss_domain_exit status = {0};
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, domain, (long)&status) != -IPC_EAGAIN) << 4;
  page.code = (unsigned long)identify;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 5;
  page.code = (unsigned long)approved;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, approver, identify) != -IPC_EACCES) << 6;
  errors |= (unsigned long)(syscall2(SYS_CODE_APPROVE, revoker, version) != -IPC_EACCES) << 7;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, other_scope, identify) != -IPC_EACCES) << 8;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, stale) != -IPC_EACCES) << 9;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, identify) != 0) << 10;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, identify) != 0) << 11;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 12;
  page.code = (unsigned long)stale;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 13;
  transferred = ipc_return_code_cap(stale);
  errors |= (unsigned long)(transferred <= 0) << 21;
  if (transferred > 0) {
    page.code = (unsigned long)transferred;
    errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 22;
  }
  page.code = (unsigned long)stale;
  second = syscall2(SYS_CODE_APPROVE, approver, version);
  if (second <= 0) {
    errors |= 1UL << 14;
    goto cleanup;
  }
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 15;
  page.code = (unsigned long)second;
  second_domain = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
  errors |= (unsigned long)(second_domain <= 0) << 16;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, second) != 0) << 17;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 18;

cleanup:
  if (domain > 0) {
    errors |= (unsigned long)!domain_exited((unsigned long)domain, 37, 0) << 19;
  }
  if (second_domain > 0) {
    errors |= (unsigned long)!domain_exited((unsigned long)second_domain, 37, 0) << 20;
  }
  const long handles[] = {domain,   second_domain, second,  approver,  revoker,     transferred, stale,
                          identify, approved,      version, authority, other_scope, factory};
  for (unsigned long i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
    if (handles[i] > 0) {
      (void)syscall1(SYS_CAP_CLOSE, handles[i]);
    }
  }
  return errors;
}

unsigned long ipc_code_service_survival(void) {
  static unsigned char code_copy[MOSS_DOMAIN_PAGE_BYTES] __attribute__((aligned(MOSS_DOMAIN_PAGE_BYTES)));
  struct moss_domain_layout layout = {0};
  if (syscall1(SYS_DOMAIN_LAYOUT, (long)&layout) != 0 || layout.page_size != MOSS_DOMAIN_PAGE_BYTES ||
      layout.stack_size < 16 || layout.stack_top <= layout.stack_size) {
    return 1;
  }

  const unsigned long entry = (unsigned long)spawned_stack_exit;
  const unsigned long code_page = entry & ~(MOSS_DOMAIN_PAGE_BYTES - 1UL);
  const unsigned long stack_pointer = layout.stack_top - 16;
  const unsigned char initial_stack[16] = {37};
  const volatile unsigned char *original = (const volatile unsigned char *)code_page;
  for (unsigned long i = 0; i < MOSS_DOMAIN_PAGE_BYTES; ++i) {
    code_copy[i] = original[i];
  }
  struct moss_domain_page page = {.address = code_page, .flags = MOSS_DOMAIN_PAGE_READ | MOSS_DOMAIN_PAGE_EXEC};
  struct moss_domain_spawn image = {.entry = entry,
                                    .stack_pointer = stack_pointer,
                                    .stack_source = (unsigned long)initial_stack,
                                    .stack_size = sizeof(initial_stack),
                                    .arg1 = stack_pointer,
                                    .pages = (unsigned long)&page,
                                    .page_count = 1};
  unsigned long errors = 0;
  long factory = syscall0(SYS_DOMAIN_FACTORY);
  long authority = syscall0(SYS_CODE_AUTHORITY);
  long version = syscall1(SYS_CODE_SNAPSHOT, (long)code_copy);
  long approver = 0, revoker = 0, first = 0, replacement = 0, domain = 0;
  if (factory <= 0 || authority <= 0 || version <= 0) {
    errors |= 1;
    goto cleanup;
  }
  approver = syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_APPROVE | MOSS_CAP_DUPLICATE);
  revoker = syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_REVOKE);
  if (approver <= 0 || revoker <= 0) {
    errors |= 1UL << 1;
    goto cleanup;
  }
  if (syscall1(SYS_CAP_CLOSE, authority) != 0) {
    errors |= 1UL << 15;
    goto cleanup;
  }
  authority = 0;
  first = ipc_approve_from_child(approver, version, 1);
  if (first <= 0) {
    errors |= 1UL << 2;
    goto cleanup;
  }
  page.code = (unsigned long)first;
  domain = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
  errors |= (unsigned long)(domain <= 0) << 3;
  if (domain > 0) {
    errors |= (unsigned long)!domain_exited((unsigned long)domain, 37, 0) << 4;
    (void)syscall1(SYS_CAP_CLOSE, domain);
    domain = 0;
  }
  errors |= (unsigned long)(ipc_approve_from_child(approver, version, 0) != 0) << 5;
  errors |= (unsigned long)(syscall2(SYS_CODE_APPROVE, revoker, version) != -IPC_EACCES) << 6;
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, first) != 0) << 7;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 8;
  replacement = ipc_approve_from_child(approver, version, 1);
  if (replacement <= 0) {
    errors |= 1UL << 9;
    goto cleanup;
  }
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 10;
  page.code = (unsigned long)replacement;
  domain = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
  errors |= (unsigned long)(domain <= 0) << 11;
  if (domain > 0) {
    errors |= (unsigned long)!domain_exited((unsigned long)domain, 37, 0) << 12;
    (void)syscall1(SYS_CAP_CLOSE, domain);
    domain = 0;
  }
  errors |= (unsigned long)(syscall2(SYS_CODE_REVOKE, revoker, replacement) != 0) << 13;
  errors |= (unsigned long)!ipc_expect_spawn_error(factory, &image, -IPC_EACCES) << 14;

cleanup:
  {
    const long handles[] = {domain, replacement, first, revoker, approver, version, authority, factory};
    for (unsigned long i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
      if (handles[i] > 0) {
        (void)syscall1(SYS_CAP_CLOSE, handles[i]);
      }
    }
  }
  return errors;
}

unsigned long ipc_roundtrip(void) {
  struct moss_ipc_endpoints pair = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return 1;
  }
  long limited = syscall2(SYS_CAP_DUPLICATE, (long)pair.send, MOSS_CAP_SEND);
  unsigned long errors = limited <= 0;
  if (limited > 0) {
    errors |= (unsigned long)(syscall2(SYS_CAP_DUPLICATE, limited, MOSS_CAP_SEND) != -IPC_EACCES) << 1;
    errors |= (unsigned long)(syscall2(SYS_CAP_SET_INHERIT, limited, 1) != -IPC_EACCES) << 2;
    struct moss_ipc_message unused = {0};
    unsigned long reply = 0;
    errors |= (unsigned long)(ipc_receive((unsigned long)limited, &unused, &reply) != -IPC_EINVAL) << 3;
  }
  if (syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) {
    errors |= 1UL << 4;
  }
  long child = fork();
  if (child == 0) {
    unsigned cpu1 = 2; // Affinity mask bit 1 selects CPU1, away from the parent on CPU0.
    unsigned long migration_wait = 1000000UL;
    if (syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(cpu1), (long)&cpu1) != 0 || nanosleep_ns(&migration_wait) != 0 ||
        current_cpu() != 1) {
      _exit(96);
    }
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (syscall1(SYS_CAP_CLOSE, (long)pair.send) != -IPC_EBADF) {
      _exit(91);
    }
    if (ipc_receive(pair.receive, &request, &reply) != 2 || request.size != 2 || request.payload[0] != 'h' ||
        request.payload[1] != 'i' || request.capability != 0) {
      _exit(92);
    }
    if (syscall2(SYS_CAP_DUPLICATE, (long)reply, MOSS_CAP_SEND) != -IPC_EACCES) {
      _exit(93);
    }
    const struct moss_ipc_message response = {.size = 2, .payload = {'o', 'k'}};
    if (ipc_reply(reply, &response) != 0 || syscall1(SYS_CAP_CLOSE, (long)reply) != -IPC_EBADF) {
      _exit(94);
    }
    _exit(syscall1(SYS_CAP_CLOSE, (long)pair.receive) == 0 ? 37 : 95);
  }
  if (child < 0) {
    syscall1(SYS_CAP_CLOSE, (long)pair.receive);
    syscall1(SYS_CAP_CLOSE, (long)pair.send);
    return errors | (1UL << 5);
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0) << 6;
  const struct moss_ipc_message request = {.size = 2, .payload = {'h', 'i'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
  errors |= (unsigned long)(result != 2 || response.size != 2 || response.payload[0] != 'o' ||
                            response.payload[1] != 'k' || response.capability != 0)
            << 7;
  errors |= (unsigned long)!wait_exit(child, 37) << 8;
  errors |= (unsigned long)(ipc_call(pair.send, &request, &response, 0) != -IPC_EPIPE) << 9;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 10;
  if (limited > 0) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, limited) != 0) << 11;
  }
  return errors;
}

unsigned long ipc_badged_sender(void) {
  enum { kTestBadge = 7 }; // Nonzero object identity; unbadged endpoints deliver zero.
  struct moss_ipc_endpoints pair = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return 1;
  }
  long minted = syscall2(SYS_IPC_MINT_BADGE, (long)pair.send, kTestBadge);
  long limited = minted > 0 ? syscall2(SYS_CAP_DUPLICATE, minted, MOSS_CAP_SEND) : -1;
  long attenuated = syscall2(SYS_CAP_DUPLICATE, (long)pair.send, MOSS_CAP_SEND | MOSS_CAP_MINT);
  unsigned long errors = (unsigned long)(minted <= 0 || limited <= 0 || attenuated <= 0);
  if (errors || syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) {
    errors |= 2;
    goto done;
  }

  long child = fork();
  if (child == 0) {
    for (unsigned int i = 0; i < 2; ++i) {
      struct moss_ipc_message request = {0};
      unsigned long reply = 0;
      unsigned long expected_badge = i == 0 ? kTestBadge : 0;
      if (ipc_receive(pair.receive, &request, &reply) != 1 || request.badge != expected_badge ||
          request.payload[0] != 'b') {
        _exit(91);
      }
      const struct moss_ipc_message response = {.size = 1, .payload = {'b'}};
      if (ipc_reply(reply, &response) != 0) {
        _exit(92);
      }
    }
    _exit(37);
  }
  if (child < 0) {
    errors |= 4;
    goto done;
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)pair.receive);
  pair.receive = 0;
  errors |= (unsigned long)(syscall2(SYS_IPC_MINT_BADGE, minted, kTestBadge) != -IPC_EACCES) << 3;
  errors |= (unsigned long)(syscall2(SYS_IPC_MINT_BADGE, limited, kTestBadge) != -IPC_EACCES) << 4;
  errors |= (unsigned long)(syscall2(SYS_IPC_MINT_BADGE, attenuated, kTestBadge) != -IPC_EACCES) << 8;
  struct moss_ipc_message request = {.size = 1, .badge = kTestBadge, .payload = {'b'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  errors |=
      (unsigned long)(deadline <= 0 || ipc_call((unsigned long)limited, &request, &response, deadline) != -IPC_EINVAL)
      << 5;
  request.badge = 0;
  deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call((unsigned long)limited, &request, &response, deadline) : -1;
  errors |= (unsigned long)(result != 1 || response.payload[0] != 'b' || response.badge != 0) << 6;
  if (result == 1) {
    deadline = deadline_after(ipc_call_timeout_ns);
    result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
    errors |= (unsigned long)(result != 1 || response.badge != 0) << 9;
  }
  if (result != 1) {
    (void)kill(child, SIGKILL);
  }
  errors |= (unsigned long)!wait_exit(child, 37) << 7;

done:
  if (attenuated > 0) {
    (void)syscall1(SYS_CAP_CLOSE, attenuated);
  }
  if (limited > 0) {
    (void)syscall1(SYS_CAP_CLOSE, limited);
  }
  if (minted > 0) {
    (void)syscall1(SYS_CAP_CLOSE, minted);
  }
  if (pair.receive) {
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.receive);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)pair.send);
  return errors;
}

static unsigned long ipc_claimed_deadline(struct moss_ipc_endpoints pair) {
  if (syscall2(SYS_CAP_SET_INHERIT, (long)pair.send, 1) != 0) {
    return 1;
  }
  long done[2];
  if (pipe(done) != 0) {
    return 2;
  }
  long child = fork();
  if (child == 0) {
    close((int)done[0]);
    const struct moss_ipc_message request = {.size = 1, .payload = {'t'}};
    struct moss_ipc_message response = {0};
    // Two seconds lets the forked caller enqueue while leaving room under
    // the five-second case watchdog to observe expiry and clean up.
    long deadline = deadline_after(2000000000UL);
    const unsigned char expired = deadline > 0 && ipc_call(pair.send, &request, &response, deadline) == -IPC_ETIMEDOUT;
    const int reported = write((int)done[1], &expired, 1) == 1;
    _exit(expired && reported ? 37 : 91);
  }
  close((int)done[1]);
  if (child < 0) {
    close((int)done[0]);
    return 4;
  }
  struct moss_ipc_message request = {0};
  unsigned long reply = 0;
  if (ipc_receive(pair.receive, &request, &reply) != 1 || request.payload[0] != 't') {
    (void)kill(child, SIGKILL);
    close((int)done[0]);
    (void)wait_exit(child, 37);
    if (reply) {
      (void)syscall1(SYS_CAP_CLOSE, (long)reply);
    }
    return 8;
  }
  // Observe Reply cancellation directly, with no endpoint traffic or domain
  // exit needed to wake the service. The ordinary five-second fixture bound
  // prevents a missing notification from hanging the validation guest.
  unsigned long errors = syscall6(SYS_OBJECT_WAIT, (long)&reply, 1, 0, deadline_after(ipc_call_timeout_ns), 0, 0) != 0;
  unsigned char expired = 0;
  // Wait until the caller has observed expiry before attempting its reply.
  errors |= read((int)done[0], &expired, 1) != 1 || expired != 1;
  close((int)done[0]);
  const struct moss_ipc_message answer = {.size = 1, .payload = {'r'}};
  errors |= (unsigned long)(ipc_reply(reply, &answer) != -IPC_ETIMEDOUT) << 1;
  errors |= (unsigned long)!wait_exit(child, 37) << 2;
  return errors;
}

unsigned long ipc_deadline(void) {
  struct moss_ipc_endpoints pair = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return 1;
  }
  unsigned long errors = 0;
  struct moss_ipc_message request = {.size = MOSS_IPC_MAX_MESSAGE + 1, .payload = {7}};
  struct moss_ipc_message response = {0};
  errors |= (unsigned long)(ipc_call(pair.send, &request, &response, 0) != -IPC_EINVAL);
  request.size = 1;
  // Three expired calls reuse the same bounded queue slots and timer state.
  for (unsigned i = 0; i < 3; ++i) {
    long deadline = deadline_after(1000000UL); // 1 ms is a fixture timeout, not a throughput target.
    if (deadline <= 0 || ipc_call(pair.send, &request, &response, deadline) != -IPC_ETIMEDOUT) {
      errors |= 2;
      break;
    }
  }
  if (!errors) {
    errors |= ipc_claimed_deadline(pair) << 5;
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0) << 2;
  errors |= (unsigned long)(ipc_call(pair.send, &request, &response, 0) != -IPC_EPIPE) << 3;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 4;
  return errors;
}

unsigned long ipc_deadline_propagation(void) {
  struct moss_ipc_endpoints front = {0, 0}, back = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&front) != 0 || syscall1(SYS_IPC_CREATE, (long)&back) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)front.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.send, 1) != 0) {
    return 1;
  }
  // The backend reply arrives after the outer deadline. A nested call with
  // deadline zero must still expire with its caller, within the case watchdog.
  const unsigned long outer_timeout_ns = 2000000000UL;
  const unsigned long backend_pause_ns = 3000000000UL;
  long backend = fork();
  if (backend == 0) {
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(back.receive, &request, &reply) != 1 || request.payload[0] != 'b') {
      _exit(91);
    }
    unsigned long pause = backend_pause_ns;
    if (nanosleep_ns(&pause) != 0) {
      _exit(92);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'c'}};
    _exit(ipc_reply(reply, &answer) == -IPC_ETIMEDOUT ? 37 : 93);
  }
  if (backend < 0) {
    return 2;
  }
  long frontend = fork();
  if (frontend == 0) {
    struct moss_ipc_message request = {0}, response = {0};
    unsigned long reply = 0;
    if (ipc_receive(front.receive, &request, &reply) != 1 || request.payload[0] != 'a') {
      _exit(94);
    }
    const struct moss_ipc_message nested = {.size = 1, .payload = {'b'}};
    if (ipc_call(back.send, &nested, &response, 0) != -IPC_ETIMEDOUT) {
      _exit(95);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'d'}};
    _exit(ipc_reply(reply, &answer) == -IPC_ETIMEDOUT ? 37 : 96);
  }
  if (frontend < 0) {
    kill(backend, SIGKILL);
    (void)wait_exit(backend, 37);
    return 4;
  }
  unsigned long errors = syscall1(SYS_CAP_CLOSE, (long)front.receive) != 0;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)back.receive) != 0);
  const struct moss_ipc_message request = {.size = 1, .payload = {'a'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(outer_timeout_ns);
  long result = deadline > 0 ? ipc_call(front.send, &request, &response, deadline) : -1;
  if (result != -IPC_ETIMEDOUT) {
    kill(frontend, SIGKILL);
    kill(backend, SIGKILL);
  }
  errors |= (unsigned long)(result != -IPC_ETIMEDOUT) << 1;
  errors |= (unsigned long)!wait_exit(frontend, 37) << 2;
  errors |= (unsigned long)!wait_exit(backend, 37) << 3;
  errors |=
      (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)front.send) != 0 || syscall1(SYS_CAP_CLOSE, (long)back.send) != 0)
      << 4;
  return errors;
}

unsigned long ipc_bounded_mutual_wait(void) {
  // 37 is the existing child-success sentinel; 91 through 98 distinguish which of
  // the two services or replacement receiver failed when wait_exit reaps it.
  struct moss_ipc_endpoints front = {0, 0}, back = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&front) != 0) {
    return 1;
  }
  if (syscall1(SYS_IPC_CREATE, (long)&back) != 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)front.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)front.send);
    return 2;
  }
  unsigned long errors = 0;
  long frontend = -1, backend = -1, replacement = -1;
  if (syscall2(SYS_CAP_SET_INHERIT, (long)front.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)front.send, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.send, 1) != 0) {
    errors = 4;
    goto done;
  }

  backend = fork();
  if (backend == 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)front.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)back.send);
    struct moss_ipc_message request = {0}, response = {0};
    unsigned long reply = 0;
    if (ipc_receive(back.receive, &request, &reply) != 1 || request.payload[0] != 'b') {
      _exit(91);
    }
    const struct moss_ipc_message nested = {.size = 1, .payload = {'c'}};
    if (ipc_call(front.send, &nested, &response, 0) != -IPC_ETIMEDOUT) {
      _exit(92);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'d'}};
    if (ipc_reply(reply, &answer) != -IPC_ETIMEDOUT) {
      _exit(93);
    }
    if (ipc_reply(reply, &answer) != -IPC_EBADF) {
      _exit(93);
    }
    _exit(37);
  }
  if (backend < 0) {
    errors = 8;
    goto done;
  }
  frontend = fork();
  if (frontend == 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)front.send);
    (void)syscall1(SYS_CAP_CLOSE, (long)back.receive);
    struct moss_ipc_message request = {0}, response = {0};
    unsigned long reply = 0;
    if (ipc_receive(front.receive, &request, &reply) != 1 || request.payload[0] != 'a') {
      _exit(94);
    }
    const struct moss_ipc_message nested = {.size = 1, .payload = {'b'}};
    if (ipc_call(back.send, &nested, &response, 0) != -IPC_ETIMEDOUT) {
      _exit(95);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'e'}};
    if (ipc_reply(reply, &answer) != -IPC_ETIMEDOUT) {
      _exit(96);
    }
    if (ipc_reply(reply, &answer) != -IPC_EBADF) {
      _exit(96);
    }
    _exit(37);
  }
  if (frontend < 0) {
    errors = 16;
    goto done;
  }

  const struct moss_ipc_message request = {.size = 1, .payload = {'a'}};
  struct moss_ipc_message response = {0};
  // One second bounds the user-level A→B→A wait and leaves time under the
  // five-second case watchdog to reap both children and retry the endpoint.
  const unsigned long outer_timeout_ns = 1000000000UL;
  long deadline = deadline_after(outer_timeout_ns);
  long result = deadline > 0 ? ipc_call(front.send, &request, &response, deadline) : -1;
  errors |= (unsigned long)(result != -IPC_ETIMEDOUT) << 5;
  if (result != -IPC_ETIMEDOUT) {
    goto done;
  }
  errors |= (unsigned long)!wait_exit(frontend, 37) << 6;
  frontend = -1;
  if (errors) {
    goto done;
  }
  errors |= (unsigned long)!wait_exit(backend, 37) << 7;
  backend = -1;
  if (errors) {
    goto done;
  }

  replacement = fork();
  if (replacement == 0) {
    struct moss_ipc_message next = {0};
    unsigned long reply = 0;
    if (ipc_receive(front.receive, &next, &reply) != 1 || next.payload[0] != 'r') {
      _exit(97);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'s'}};
    _exit(ipc_reply(reply, &answer) == 0 ? 37 : 98);
  }
  if (replacement < 0) {
    errors |= 1UL << 8;
    goto done;
  }
  const struct moss_ipc_message retry = {.size = 1, .payload = {'r'}};
  deadline = deadline_after(ipc_call_timeout_ns);
  result = deadline > 0 ? ipc_call(front.send, &retry, &response, deadline) : -1;
  errors |= (unsigned long)(result != 1 || response.payload[0] != 's') << 9;
  if (result != 1) {
    (void)kill(replacement, SIGKILL);
  }
  errors |= (unsigned long)!wait_exit(replacement, 37) << 10;
  replacement = -1;

done:
  if (frontend > 0) {
    (void)kill(frontend, SIGKILL);
    (void)wait_exit(frontend, 37);
  }
  if (backend > 0) {
    (void)kill(backend, SIGKILL);
    (void)wait_exit(backend, 37);
  }
  if (replacement > 0) {
    (void)kill(replacement, SIGKILL);
    (void)wait_exit(replacement, 37);
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)front.receive) != 0) << 11;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)front.send) != 0) << 12;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)back.receive) != 0) << 13;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)back.send) != 0) << 14;
  return errors;
}

unsigned long ipc_peer_death(void) {
  struct moss_ipc_endpoints pair = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0 || syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) {
    return 1;
  }
  long child = fork();
  if (child == 0) {
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(pair.receive, &request, &reply) != 1 || request.size != 1 || request.payload[0] != 19) {
      _exit(91);
    }
    // Exit without replying: the one-shot reply capability must wake the caller.
    _exit(37);
  }
  if (child < 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.send);
    return 2;
  }
  // Keep this receiver alive: EPIPE must come from the dead reply owner,
  // not from closing the channel's last receive capability.
  unsigned long errors = 0;
  const struct moss_ipc_message request = {.size = 1, .payload = {19}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
  if (result != -IPC_EPIPE) {
    (void)kill(child, SIGKILL);
  }
  errors |= (unsigned long)(result != -IPC_EPIPE) << 1;
  errors |= (unsigned long)!wait_exit(child, 37) << 2;

  if (!errors) {
    long replacement = fork();
    if (replacement == 0) {
      struct moss_ipc_message next = {0};
      unsigned long reply = 0;
      if (ipc_receive(pair.receive, &next, &reply) != 1 || next.payload[0] != 20) {
        _exit(93);
      }
      const struct moss_ipc_message answer = {.size = 1, .payload = {'r'}};
      _exit(ipc_reply(reply, &answer) == 0 ? 37 : 94);
    }
    if (replacement < 0) {
      errors |= 1UL << 4;
    } else {
      const struct moss_ipc_message next = {.size = 1, .payload = {20}};
      deadline = deadline_after(ipc_call_timeout_ns);
      result = deadline > 0 ? ipc_call(pair.send, &next, &response, deadline) : -1;
      if (result != 1) {
        (void)kill(replacement, SIGKILL);
      }
      errors |= (unsigned long)(result != 1 || response.payload[0] != 'r') << 5;
      errors |= (unsigned long)!wait_exit(replacement, 37) << 6;
    }
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0);
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 3;

  pair = (struct moss_ipc_endpoints){0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return errors | (1UL << 7);
  }
  if (syscall2(SYS_CAP_SET_INHERIT, (long)pair.send, 1) != 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.send);
    return errors | (1UL << 7);
  }
  child = fork();
  if (child == 0) {
    const struct moss_ipc_message request = {.size = 1, .payload = {20}};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
    _exit(result == 1 && response.payload[0] == 'r' ? 38 : 92);
  }
  if (child < 0) {
    errors |= 1UL << 8;
  } else {
    struct moss_ipc_message received = {0};
    unsigned long reply = 0;
    long size = ipc_receive(pair.receive, &received, &reply);
    errors |= (unsigned long)(size != 1 || received.payload[0] != 20 || !reply) << 9;
    // Keep the first Reply live. A blocking object wait could bind the second caller to this thread.
    long ready = syscall6(SYS_OBJECT_WAIT, (long)&pair.receive, 1, MOSS_WAIT_NONBLOCK, 0, 0, 0);
    errors |= (unsigned long)(ready != -IPC_EAGAIN) << 16;
    deadline = deadline_after(ipc_call_timeout_ns);
    const long queued = fork();
    if (queued == 0) {
      const struct moss_ipc_message pending = {.size = 1, .payload = {21}};
      const long outcome = deadline > 0 ? ipc_call(pair.send, &pending, &response, deadline) : -1;
      const long closed = syscall1(SYS_CAP_CLOSE, (long)pair.send);
      _exit(outcome == -IPC_EPIPE && closed == 0 ? 39 : 95);
    }
    unsigned long now = 0;
    while (queued > 0 && ready == -IPC_EAGAIN && deadline > 0 && clock_gettime_ns(&now) == 0 &&
           now < (unsigned long)deadline) {
      (void)sched_yield();
      ready = syscall6(SYS_OBJECT_WAIT, (long)&pair.receive, 1, MOSS_WAIT_NONBLOCK, 0, 0, 0);
    }
    errors |= (unsigned long)(ready != 0) << 17;
    // Closing the last receiver must release only the queued caller, before the first reply.
    if (syscall1(SYS_CAP_CLOSE, (long)pair.receive) == 0) {
      pair.receive = 0;
    } else {
      errors |= 1UL << 10;
      if (queued > 0) {
        (void)kill(queued, SIGKILL);
      }
    }
    errors |= (unsigned long)!wait_exit(queued, 39) << 18;
    const struct moss_ipc_message answer = {.size = 1, .payload = {'r'}};
    errors |= (unsigned long)(ipc_reply(reply, &answer) != 0) << 12;
    errors |= (unsigned long)!wait_exit(child, 38) << 11;
    if (reply) {
      errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)reply) != -IPC_EBADF) << 15;
    }
  }
  if (pair.receive) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0) << 13;
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 14;
  return errors;
}

unsigned long ipc_nested_roundtrip(void) {
  struct moss_ipc_endpoints front = {0, 0}, back = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&front) != 0 || syscall1(SYS_IPC_CREATE, (long)&back) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)front.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.send, 1) != 0) {
    return 1;
  }
  long backend = fork();
  if (backend == 0) {
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(back.receive, &request, &reply) != 1 || request.payload[0] != 'b') {
      _exit(91);
    }
    const struct moss_ipc_message response = {.size = 1, .payload = {'c'}};
    _exit(ipc_reply(reply, &response) == 0 ? 37 : 92);
  }
  if (backend < 0) {
    return 2;
  }
  long frontend = fork();
  if (frontend == 0) {
    struct moss_ipc_message request = {0}, response = {0};
    unsigned long reply = 0;
    if (ipc_receive(front.receive, &request, &reply) != 1 || request.payload[0] != 'a') {
      _exit(93);
    }
    const struct moss_ipc_message nested = {.size = 1, .payload = {'b'}};
    long deadline = deadline_after(ipc_call_timeout_ns);
    if (deadline <= 0 || ipc_call(back.send, &nested, &response, deadline) != 1 || response.payload[0] != 'c') {
      _exit(94);
    }
    const struct moss_ipc_message delivered = {.size = 1, .payload = {'d'}};
    _exit(ipc_reply(reply, &delivered) == 0 ? 37 : 95);
  }
  if (frontend < 0) {
    kill(backend, SIGKILL);
    wait_exit(backend, 37);
    return 4;
  }
  unsigned long errors = syscall1(SYS_CAP_CLOSE, (long)front.receive) != 0;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)back.receive) != 0);
  const struct moss_ipc_message request = {.size = 1, .payload = {'a'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call(front.send, &request, &response, deadline) : -1;
  if (result != 1) {
    kill(frontend, SIGKILL);
  }
  errors |= (unsigned long)(result != 1 || response.payload[0] != 'd') << 1;
  errors |= (unsigned long)!wait_exit(frontend, 37) << 2;
  if (errors) {
    kill(backend, SIGKILL);
  }
  errors |= (unsigned long)!wait_exit(backend, 37) << 3;
  errors |=
      (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)front.send) != 0 || syscall1(SYS_CAP_CLOSE, (long)back.send) != 0)
      << 4;
  return errors;
}

enum ipc_handoff {
  IPC_HANDOFF_REPLY,
  IPC_HANDOFF_DROP,
  IPC_HANDOFF_QUEUED_EXIT,
  IPC_HANDOFF_RECEIVED_EXIT,
  IPC_HANDOFF_CANCEL_EXIT
};

static int ipc_handoff_reuses_channels(enum ipc_handoff mode) {
  return mode == IPC_HANDOFF_DROP || mode == IPC_HANDOFF_RECEIVED_EXIT || mode == IPC_HANDOFF_CANCEL_EXIT;
}

static unsigned long ipc_reply_handoff_round(enum ipc_handoff mode, struct moss_ipc_endpoints front,
                                             struct moss_ipc_endpoints *back) {
  const int queued_exit = mode == IPC_HANDOFF_QUEUED_EXIT;
  const int cancel_exit = mode == IPC_HANDOFF_CANCEL_EXIT;
  const int received_exit = mode == IPC_HANDOFF_RECEIVED_EXIT || cancel_exit;
  const int backend_exit = queued_exit || received_exit;
  const int drop = mode != IPC_HANDOFF_REPLY;
  long backend = fork();
  if (backend == 0) {
    unsigned long next_reply = 0;
    if (queued_exit || cancel_exit) {
      // Observe enqueue without receiving the request or installing its delegated Reply.
      long deadline = deadline_after(ipc_call_timeout_ns);
      if (deadline <= 0 || syscall6(SYS_OBJECT_WAIT, (long)&back->receive, 1, 0, deadline, 0, 0) != 0) {
        _exit(98);
      }
      if (queued_exit) {
        _exit(37);
      }
      // The caller sends 'n' only after EINTR. Claim the old Reply while its caller has a new wait.
      const long parent = getppid();
      struct moss_ipc_message next = {0};
      if (parent <= 0 || kill(parent, SIGUSR1) != 0 ||
          syscall6(SYS_OBJECT_WAIT, (long)&front.receive, 1, 0, deadline, 0, 0) != 0 ||
          syscall3(SYS_IPC_TRY_RECEIVE, (long)front.receive, (long)&next, (long)&next_reply) != 1 ||
          next.payload[0] != 'n' || !next_reply) {
        _exit(100);
      }
    }
    struct moss_ipc_message request = {0};
    unsigned long nested_reply = 0;
    const long received = cancel_exit
                              ? syscall3(SYS_IPC_TRY_RECEIVE, (long)back->receive, (long)&request, (long)&nested_reply)
                              : ipc_receive(back->receive, &request, &nested_reply);
    if (received != 1 || request.payload[0] != 'b' || request.capability == 0 ||
        request.rights != (MOSS_CAP_SEND | MOSS_CAP_TRANSFER) ||
        syscall2(SYS_CAP_DUPLICATE, (long)request.capability, MOSS_CAP_SEND) != -IPC_EACCES ||
        syscall2(SYS_CAP_SET_INHERIT, (long)request.capability, 1) != -IPC_EACCES) {
      _exit(91);
    }
    if (received_exit) {
      if (!nested_reply || nested_reply == request.capability ||
          syscall2(SYS_CAP_DUPLICATE, (long)nested_reply, MOSS_CAP_SEND) != -IPC_EACCES) {
        _exit(99);
      }
      if (cancel_exit) {
        // Only the canceled Reply is terminal. Both live calls must wait for backend teardown.
        const unsigned long replies[] = {next_reply, nested_reply, request.capability};
        if (syscall6(SYS_OBJECT_WAIT, (long)replies, 3, MOSS_WAIT_NONBLOCK, 0, 0, 0) != 2) {
          _exit(101);
        }
      }
      // Leave all installed Replies for process teardown.
      _exit(37);
    }
    const struct moss_ipc_message original_response = {.size = 1, .payload = {'d'}};
    long completed =
        drop ? syscall1(SYS_CAP_CLOSE, (long)request.capability) : ipc_reply(request.capability, &original_response);
    if (completed != 0 || ipc_reply(request.capability, &original_response) != -IPC_EBADF) {
      _exit(92);
    }
    const struct moss_ipc_message nested_response = {.size = 1, .payload = {'c'}};
    _exit(ipc_reply(nested_reply, &nested_response) == 0 ? 37 : 93);
  }
  if (backend < 0) {
    return 2;
  }
  long frontend = fork();
  if (frontend == 0) {
    struct moss_ipc_message request = {0}, response = {0};
    unsigned long original_reply = 0;
    if (ipc_receive(front.receive, &request, &original_reply) != 1 || request.payload[0] != 'a' ||
        syscall2(SYS_CAP_DUPLICATE, (long)original_reply, MOSS_CAP_SEND) != -IPC_EACCES ||
        (queued_exit && syscall1(SYS_CAP_CLOSE, (long)back->receive) != 0)) {
      _exit(94);
    }
    const struct moss_ipc_message self = {
        .size = 1, .capability = original_reply, .rights = MOSS_CAP_SEND, .payload = {'x'}};
    if (ipc_reply(original_reply, &self) != -IPC_EINVAL) {
      _exit(95);
    }
    const struct moss_ipc_message nested = {
        .size = 1, .capability = original_reply, .rights = MOSS_CAP_SEND | MOSS_CAP_TRANSFER, .payload = {'b'}};
    if (!drop) {
      struct moss_ipc_endpoints rejected = {0, 0};
      if (syscall1(SYS_IPC_CREATE, (long)&rejected) != 0 || syscall1(SYS_CAP_CLOSE, (long)rejected.receive) != 0 ||
          ipc_call(rejected.send, &nested, &response, 0) != -IPC_EPIPE ||
          syscall1(SYS_CAP_CLOSE, (long)rejected.send) != 0) {
        _exit(97);
      }
    }
    long deadline = deadline_after(ipc_call_timeout_ns);
    long result = deadline > 0 ? ipc_call(back->send, &nested, &response, deadline) : -1;
    if (result != (backend_exit ? -IPC_EPIPE : 1) || (!backend_exit && response.payload[0] != 'c') ||
        syscall1(SYS_CAP_CLOSE, (long)original_reply) != -IPC_EBADF || ipc_reply(original_reply, &self) != -IPC_EBADF) {
      _exit(96);
    }
    _exit(37);
  }
  if (frontend < 0) {
    kill(backend, SIGKILL);
    wait_exit(backend, 37);
    return 4;
  }
  // Keep both receivers open during recovery so only losing an installed Reply can cause EPIPE.
  unsigned long errors = 0;
  if (!ipc_handoff_reuses_channels(mode)) {
    errors = syscall1(SYS_CAP_CLOSE, (long)back->receive) != 0;
    if (!errors) {
      back->receive = 0;
    }
  }
  const struct moss_ipc_message request = {.size = 1, .payload = {'a'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call(front.send, &request, &response, deadline) : -1;
  if (cancel_exit) {
    const int canceled = result == -IPC_EINTR && ipc_signal_seen == SIGUSR1;
    errors |= (unsigned long)!canceled << 7;
    const struct moss_ipc_message next = {.size = 1, .payload = {'n'}};
    result = canceled ? ipc_call(front.send, &next, &response, deadline) : -1;
  }
  if (result != (drop ? -IPC_EPIPE : 1)) {
    kill(frontend, SIGKILL);
  }
  errors |= (unsigned long)(result != (drop ? -IPC_EPIPE : 1) || (!drop && response.payload[0] != 'd')) << 1;
  errors |= (unsigned long)!wait_exit(frontend, 37) << 2;
  if (errors) {
    kill(backend, SIGKILL);
  }
  errors |= (unsigned long)!wait_exit(backend, 37) << 3;
  return errors;
}

static unsigned long ipc_reply_handoff_case(enum ipc_handoff mode) {
  struct moss_ipc_endpoints front = {0, 0}, back = {0, 0};
  unsigned long errors = 0;
  if (syscall1(SYS_IPC_CREATE, (long)&front) != 0 || syscall1(SYS_IPC_CREATE, (long)&back) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)front.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.receive, 1) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)back.send, 1) != 0) {
    errors = 1;
  } else {
    errors = ipc_reply_handoff_round(mode, front, &back);
  }
  if (!errors && ipc_handoff_reuses_channels(mode)) {
    const unsigned long receivers[] = {front.receive, back.receive};
    for (unsigned long i = 0; i < sizeof(receivers) / sizeof(receivers[0]); ++i) {
      struct moss_ipc_message message = {0};
      unsigned long reply = 0;
      if (syscall3(SYS_IPC_TRY_RECEIVE, (long)receivers[i], (long)&message, (long)&reply) != -IPC_EAGAIN) {
        errors |= 1UL << (5 + i);
        if (reply) {
          (void)syscall1(SYS_CAP_CLOSE, (long)reply);
        }
        if (message.capability) {
          (void)syscall1(SYS_CAP_CLOSE, (long)message.capability);
        }
      }
    }
    if (!errors) {
      errors = ipc_reply_handoff_round(IPC_HANDOFF_REPLY, front, &back) << 8;
    }
  }
  const unsigned long handles[] = {front.receive, front.send, back.receive, back.send};
  for (unsigned long i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
    if (handles[i] && syscall1(SYS_CAP_CLOSE, (long)handles[i]) != 0) {
      errors |= 1UL << 4;
    }
  }
  return errors;
}

unsigned long ipc_reply_handoff(void) { return ipc_reply_handoff_case(IPC_HANDOFF_REPLY); }

unsigned long ipc_reply_handoff_drop(void) { return ipc_reply_handoff_case(IPC_HANDOFF_DROP); }

unsigned long ipc_queued_reply_exit(void) { return ipc_reply_handoff_case(IPC_HANDOFF_QUEUED_EXIT); }

unsigned long ipc_received_reply_exit(void) { return ipc_reply_handoff_case(IPC_HANDOFF_RECEIVED_EXIT); }

static unsigned long ipc_priority_latency_case(int handoff) {
  // All participants share the validation worker's CPU. A low-priority
  // receiver must answer a high-priority caller before unrelated runnable
  // work completes; the bound is a regression fixture, not a product SLA.
  // Eight hogs and a two-second run keep the CPU contested beyond the
  // one-second call deadline in the no-donation control.
  // The high mask fields retain a failed handoff's wait status and errno
  // without colliding with the fixture's low error bits or elapsed millis.
  enum {
    HOG_COUNT = 8,
    HOG_CLOCK_SAMPLE_SPINS = 4096,
    SERVER_WORK_ITERATIONS = 10000000,
    WORKER_STATUS_SHIFT = 32,
    CALL_ERRNO_SHIFT = 48
  };
  const unsigned long hog_duration_ns = 2000000000UL;
  const unsigned long call_budget_ns = 1000000000UL;
  struct moss_ipc_endpoints endpoint = {0, 0}, worker_endpoint = {0, 0};
  long server_ready[2] = {-1, -1};
  long worker_ready[2] = {-1, -1};
  long hog_start[2] = {-1, -1};
  long hog_ready[2] = {-1, -1};
  long hogs[HOG_COUNT] = {0};
  long server = -1;
  long worker = -1;
  unsigned long errors = 0;
  unsigned long hog_count = 0;
  const unsigned int cpu_zero = 1;
  long priority = syscall2(SYS_GETPRIORITY, 0, 0);
  if (priority < 1 || priority > 40) {
    return 1;
  }
  const int original_nice = 20 - (int)priority;
  int parent_nice_changed = 0;
  if (syscall1(SYS_IPC_CREATE, (long)&endpoint) != 0 || syscall2(SYS_CAP_SET_INHERIT, (long)endpoint.receive, 1) != 0 ||
      pipe(server_ready) != 0 ||
      (handoff && (syscall1(SYS_IPC_CREATE, (long)&worker_endpoint) != 0 ||
                   syscall2(SYS_CAP_SET_INHERIT, (long)worker_endpoint.receive, 1) != 0 ||
                   syscall2(SYS_CAP_SET_INHERIT, (long)worker_endpoint.send, 1) != 0 || pipe(worker_ready) != 0))) {
    errors |= 1;
    goto cleanup;
  }
  server = fork();
  if (server == 0) {
    close(server_ready[0]);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
    int nice_ok = ipc_set_nice(19);
    long affinity = syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(cpu_zero), (long)&cpu_zero);
    char ready = 'r';
    if (affinity != 0) {
      ready = 'a';
    } else if (!nice_ok) {
      ready = 'n';
    }
    if (write(server_ready[1], &ready, 1) != 1) {
      _exit(91);
    }
    close(server_ready[1]);
    if (ready != 'r') {
      _exit(91);
    }
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(endpoint.receive, &request, &reply) != 1 || request.payload[0] != 'p') {
      _exit(92);
    }
    if (handoff) {
      struct moss_ipc_message work_request = {0};
      unsigned long work_reply = 0;
      if (ipc_receive(worker_endpoint.receive, &work_request, &work_reply) != 1 || work_request.payload[0] != 'w') {
        _exit(92);
      }
      const struct moss_ipc_message delegated = {
          .size = 1, .capability = reply, .rights = MOSS_CAP_SEND, .payload = {'h'}};
      _exit(ipc_reply(work_reply, &delegated) == 0 && syscall1(SYS_CAP_CLOSE, (long)reply) == -IPC_EBADF ? 37 : 93);
    }
    // Ten million volatile additions exceeded the initial wakeup slice in
    // x64 QEMU calibration; a shorter reply hid missing priority donation.
    volatile unsigned long work = 0;
    for (unsigned long i = 0; i < SERVER_WORK_ITERATIONS; ++i) {
      work += i;
    }
    const struct moss_ipc_message response = {.size = 1, .payload = {'q'}};
    _exit(ipc_reply(reply, &response) == 0 ? 37 : 93);
  }
  close(server_ready[1]);
  server_ready[1] = -1;
  if (server < 0) {
    errors |= 1UL << 1;
    goto cleanup;
  }
  char ready = 0;
  if (read(server_ready[0], &ready, 1) != 1 || ready != 'r') {
    errors |= (1UL << 2) | ((unsigned long)(unsigned char)ready << 16);
    goto cleanup;
  }
  close(server_ready[0]);
  server_ready[0] = -1;
  if (syscall1(SYS_CAP_CLOSE, (long)endpoint.receive) != 0) {
    errors |= 1UL << 3;
    goto cleanup;
  }
  endpoint.receive = 0;
  if (handoff) {
    worker = fork();
    if (worker == 0) {
      close(worker_ready[0]);
      (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
      (void)syscall1(SYS_CAP_CLOSE, (long)worker_endpoint.receive);
      int nice_ok = ipc_set_nice(19);
      long affinity = syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(cpu_zero), (long)&cpu_zero);
      char ready = 'r';
      if (affinity != 0) {
        ready = 'a';
      } else if (!nice_ok) {
        ready = 'n';
      }
      if (write(worker_ready[1], &ready, 1) != 1) {
        _exit(97);
      }
      close(worker_ready[1]);
      if (ready != 'r') {
        _exit(97);
      }
      const struct moss_ipc_message work_request = {.size = 1, .payload = {'w'}};
      struct moss_ipc_message delegated = {0};
      long deadline = deadline_after(ipc_call_timeout_ns);
      if (deadline <= 0 || ipc_call(worker_endpoint.send, &work_request, &delegated, deadline) != 1 ||
          delegated.payload[0] != 'h' || delegated.capability == 0 || delegated.rights != MOSS_CAP_SEND) {
        _exit(98);
      }
      // Work after the server has exited requires donation to move to this
      // low-priority holder before it is woken into the contended run queue.
      volatile unsigned long work = 0;
      for (unsigned long i = 0; i < SERVER_WORK_ITERATIONS; ++i) {
        work += i;
      }
      const struct moss_ipc_message response = {.size = 1, .payload = {'q'}};
      _exit(ipc_reply(delegated.capability, &response) == 0 ? 37 : 99);
    }
    close(worker_ready[1]);
    worker_ready[1] = -1;
    if (worker < 0) {
      errors |= 1UL << 15;
      goto cleanup;
    }
    char worker_signal = 0;
    if (read(worker_ready[0], &worker_signal, 1) != 1 || worker_signal != 'r') {
      errors |= 1UL << 16;
      goto cleanup;
    }
    close(worker_ready[0]);
    worker_ready[0] = -1;
    // Readiness precedes the worker's IPC call. Start contention only once the server can claim it.
    long deadline = deadline_after(ipc_call_timeout_ns);
    if (deadline <= 0 || syscall6(SYS_OBJECT_WAIT, (long)&worker_endpoint.receive, 1, 0, deadline, 0, 0) != 0 ||
        syscall1(SYS_CAP_CLOSE, (long)worker_endpoint.receive) != 0 ||
        syscall1(SYS_CAP_CLOSE, (long)worker_endpoint.send) != 0) {
      errors |= 1UL << 17;
      goto cleanup;
    }
    worker_endpoint.receive = worker_endpoint.send = 0;
  }
  if (pipe(hog_start) != 0 || pipe(hog_ready) != 0) {
    errors |= 1UL << 3;
    goto cleanup;
  }
  for (; hog_count < HOG_COUNT; ++hog_count) {
    long child = fork();
    if (child == 0) {
      close(hog_start[1]);
      close(hog_ready[0]);
      char gate = 0;
      if (!ipc_set_nice(0) || syscall3(SYS_SCHED_SETAFFINITY, 0, sizeof(cpu_zero), (long)&cpu_zero) != 0 ||
          read(hog_start[0], &gate, 1) != 1 || gate != 'g' || write(hog_ready[1], &gate, 1) != 1) {
        _exit(94);
      }
      close(hog_start[0]);
      close(hog_ready[1]);
      unsigned long start = 0, now = 0;
      if (clock_gettime_ns(&start) != 0) {
        _exit(95);
      }
      now = start;
      volatile unsigned long spins = 0;
      while (now - start < hog_duration_ns) {
        ++spins;
        // Sample the clock every 4096 spins so syscalls do not dominate load.
        if ((spins & (HOG_CLOCK_SAMPLE_SPINS - 1)) == 0 && clock_gettime_ns(&now) != 0) {
          _exit(96);
        }
      }
      _exit(37);
    }
    if (child < 0) {
      errors |= 1UL << 4;
      goto cleanup;
    }
    hogs[hog_count] = child;
  }
  close(hog_start[0]);
  hog_start[0] = -1;
  close(hog_ready[1]);
  hog_ready[1] = -1;
  for (unsigned long i = 0; i < HOG_COUNT; ++i) {
    const char gate = 'g';
    if (write(hog_start[1], &gate, 1) != 1) {
      errors |= 1UL << 5;
      goto cleanup;
    }
  }
  close(hog_start[1]);
  hog_start[1] = -1;
  for (unsigned long i = 0; i < HOG_COUNT; ++i) {
    char gate = 0;
    if (read(hog_ready[0], &gate, 1) != 1 || gate != 'g') {
      errors |= 1UL << 6;
      goto cleanup;
    }
  }
  close(hog_ready[0]);
  hog_ready[0] = -1;
  (void)sched_yield();
  parent_nice_changed = 1;
  if (!ipc_set_nice(-10)) {
    errors |= 1UL << 7;
    goto cleanup;
  }
  unsigned long start = 0, end = 0;
  if (clock_gettime_ns(&start) != 0 || start > (unsigned long)LONG_MAX - call_budget_ns) {
    errors |= 1UL << 8;
  } else {
    const struct moss_ipc_message request = {.size = 1, .payload = {'p'}};
    struct moss_ipc_message response = {0};
    long result = ipc_call(endpoint.send, &request, &response, (long)(start + call_budget_ns));
    if (clock_gettime_ns(&end) != 0 || end < start) {
      errors |= 1UL << 9;
    } else if (end - start > call_budget_ns) {
      errors |= (1UL << 10) | ((end - start) / 1000000UL << 16);
    }
    if (result != 1 || response.payload[0] != 'q') {
      errors |= 1UL << 11;
    }
    if (handoff && result < 0) {
      errors |= ((unsigned long)(-result & 255)) << CALL_ERRNO_SHIFT;
    }
  }
cleanup:
  if (parent_nice_changed && !ipc_set_nice(original_nice)) {
    errors |= 1UL << 12;
  }
  if (server_ready[0] >= 0) {
    close(server_ready[0]);
  }
  if (server_ready[1] >= 0) {
    close(server_ready[1]);
  }
  if (worker_ready[0] >= 0) {
    close(worker_ready[0]);
  }
  if (worker_ready[1] >= 0) {
    close(worker_ready[1]);
  }
  if (hog_start[0] >= 0) {
    close(hog_start[0]);
  }
  if (hog_start[1] >= 0) {
    close(hog_start[1]);
  }
  if (hog_ready[0] >= 0) {
    close(hog_ready[0]);
  }
  if (hog_ready[1] >= 0) {
    close(hog_ready[1]);
  }
  if (errors && server > 0) {
    (void)kill(server, SIGKILL);
  }
  for (unsigned long i = 0; i < hog_count; ++i) {
    if (errors) {
      (void)kill(hogs[i], SIGKILL);
    }
    int clean_exit = wait_exit(hogs[i], 37);
    if (!errors && !clean_exit) {
      errors |= 1UL << 13;
    }
  }
  if (server > 0 && !wait_exit(server, 37)) {
    errors |= 1UL << 14;
  }
  if (errors && worker > 0) {
    (void)kill(worker, SIGKILL);
  }
  if (worker > 0) {
    int status = 0;
    if (syscall3(SYS_WAITPID, worker, (long)&status, 0) != worker || ((status >> 8) & 255) != 37) {
      errors |= (1UL << 15) | ((unsigned long)(status & 0xffff) << WORKER_STATUS_SHIFT);
    }
  }
  if (endpoint.receive) {
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
  }
  if (endpoint.send) {
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
  }
  if (worker_endpoint.receive) {
    (void)syscall1(SYS_CAP_CLOSE, (long)worker_endpoint.receive);
  }
  if (worker_endpoint.send) {
    (void)syscall1(SYS_CAP_CLOSE, (long)worker_endpoint.send);
  }
  return errors;
}

unsigned long ipc_priority_latency(void) { return ipc_priority_latency_case(0); }

unsigned long ipc_reply_handoff_latency(void) { return ipc_priority_latency_case(1); }

static unsigned long ipc_claimed_signal_cancel(struct moss_ipc_endpoints pair) {
  if (syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) {
    return 1;
  }
  long release[2];
  if (pipe(release) != 0) {
    return 2;
  }
  const long parent = getpid();
  long child = fork();
  if (child == 0) {
    close((int)release[1]);
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(pair.receive, &request, &reply) != 1 || request.payload[0] != 'c') {
      _exit(91);
    }
    if (kill(parent, SIGUSR1) != 0) {
      _exit(92);
    }
    unsigned char ignored = 0;
    if (read((int)release[0], &ignored, 1) != 0) {
      _exit(93);
    }
    const struct moss_ipc_message answer = {.size = 1, .payload = {'r'}};
    _exit(ipc_reply(reply, &answer) == -IPC_EPIPE ? 37 : 94);
  }
  close((int)release[0]);
  if (child < 0) {
    close((int)release[1]);
    return 4;
  }
  ipc_signal_seen = 0;
  const struct moss_ipc_message request = {.size = 1, .payload = {'c'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
  const int canceled = result == -IPC_EINTR && ipc_signal_seen == SIGUSR1;
  unsigned long errors = (unsigned long)!canceled;
  // EOF releases the service only after the caller has observed cancellation.
  if (!canceled) {
    (void)kill(child, SIGKILL);
  }
  close((int)release[1]);
  errors |= (unsigned long)!wait_exit(child, 37) << 2;
  return errors;
}

static unsigned long ipc_reply_signal_races(struct moss_ipc_endpoints pair) {
  if (syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) {
    return 1;
  }
  unsigned long errors = 0;
  const long parent = getpid();
  for (unsigned mode = 0; mode < 2; ++mode) {
    long outcome[2];
    if (pipe(outcome) != 0) {
      return errors | (1UL << (mode * 4));
    }
    ipc_signal_seen = 0;
    long child = fork();
    if (child == 0) {
      close((int)outcome[0]);
      struct moss_ipc_message request = {0};
      unsigned long reply = 0;
      if (ipc_receive(pair.receive, &request, &reply) != 1 || request.payload[0] != 'r') {
        _exit(91);
      }
      const struct moss_ipc_message answer = {.size = 1, .payload = {'y'}};
      long result = 0;
      if (mode == 0) {
        result = ipc_reply(reply, &answer);
        if (kill(parent, SIGUSR1) != 0) {
          _exit(92);
        }
      } else {
        if (kill(parent, SIGUSR1) != 0) {
          _exit(92);
        }
        result = ipc_reply(reply, &answer);
      }
      _exit(write((int)outcome[1], &result, sizeof(result)) == sizeof(result) ? 37 : 93);
    }
    close((int)outcome[1]);
    if (child < 0) {
      close((int)outcome[0]);
      return errors | (1UL << (mode * 4));
    }
    const struct moss_ipc_message request = {.size = 1, .payload = {'r'}};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long result = deadline > 0 ? ipc_call(pair.send, &request, &response, deadline) : -1;
    if (result != 1 && result != -IPC_EINTR) {
      (void)kill(child, SIGKILL);
    }
    long replied = -1;
    // The signal under test may interrupt either blocking operation.
    long received = 0;
    do {
      received = read((int)outcome[0], &replied, sizeof(replied));
    } while (received == -IPC_EINTR);
    const int reported = received == sizeof(replied);
    close((int)outcome[0]);
    const int reply_won = result == 1 && response.size == 1 && response.payload[0] == 'y' && replied == 0;
    const int cancel_won = result == -IPC_EINTR && replied == -IPC_EPIPE;
    // The first ordering commits reply before signal; the second allows
    // either winner, but the caller and reply holder must agree on it.
    errors |= (unsigned long)!(reply_won || (mode == 1 && cancel_won)) << (mode * 4);
    errors |= (unsigned long)!reported << (mode * 4 + 2);
    int child_status = 0;
    long waited = 0;
    do {
      waited = syscall3(SYS_WAITPID, child, (long)&child_status, 0);
    } while (waited == -IPC_EINTR);
    errors |= (unsigned long)(ipc_signal_seen != SIGUSR1) << (mode * 4 + 1);
    errors |= (unsigned long)(waited != child || ((child_status >> 8) & 255) != 37) << (mode * 4 + 3);
    if (errors) {
      break;
    }
  }
  return errors;
}

unsigned long ipc_signal_cancel(void) {
  struct moss_ipc_endpoints pair = {0, 0};
  struct sigaction_t action = {(unsigned long)ipc_signal_handler, 0, 0};
  struct sigaction_t old_action = {0, 0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return 1;
  }
  if (moss_sigaction(SIGUSR1, &action, &old_action) != 0) {
    return 2;
  }
  ipc_signal_seen = 0;
  long parent = getpid();
  long child = fork();
  if (child == 0) {
    // Give the parent time to enter the blocking call before sending SIGUSR1.
    unsigned long delay = 10000000UL;
    _exit(nanosleep_ns(&delay) == 0 && kill(parent, SIGUSR1) == 0 ? 37 : 91);
  }
  unsigned long errors = child < 0;
  if (child > 0) {
    const struct moss_ipc_message request = {0};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    errors |= (unsigned long)(deadline <= 0 || ipc_call(pair.send, &request, &response, deadline) != -IPC_EINTR ||
                              ipc_signal_seen != SIGUSR1)
              << 1;
    errors |= (unsigned long)!wait_exit(child, 37) << 2;
  }
  if (!errors) {
    errors |= ipc_claimed_signal_cancel(pair) << 6;
  }
  if (!errors) {
    errors |= ipc_reply_signal_races(pair) << 9;
  }
  if (!errors) {
    ipc_signal_seen = 0;
    errors |= ipc_reply_handoff_case(IPC_HANDOFF_CANCEL_EXIT) << 17;
  }
  errors |= (unsigned long)(moss_sigaction(SIGUSR1, &old_action, 0) != 0) << 3;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0) << 4;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 5;
  return errors;
}

unsigned long ipc_capability_transfer(void) {
  enum { kDelegatedBadge = 17 }; // A nonzero badge distinguishes this sender from the endpoint's default.
  struct moss_ipc_endpoints control = {0, 0}, delegated = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&control) != 0 || syscall1(SYS_IPC_CREATE, (long)&delegated) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)control.receive, 1) != 0) {
    return 1;
  }
  long badged = syscall2(SYS_IPC_MINT_BADGE, (long)delegated.send, kDelegatedBadge);
  if (badged <= 0) {
    return 1;
  }
  long child = fork();
  if (child == 0) {
    struct moss_ipc_message request = {0};
    unsigned long control_reply = 0;
    if (ipc_receive(control.receive, &request, &control_reply) != 1 || request.payload[0] != 'a' ||
        request.capability == 0 || request.rights != MOSS_CAP_SEND ||
        syscall2(SYS_CAP_DUPLICATE, (long)request.capability, MOSS_CAP_SEND) != -IPC_EACCES) {
      _exit(91);
    }
    struct moss_ipc_endpoints returned = {0, 0};
    if (syscall1(SYS_IPC_CREATE, (long)&returned) != 0) {
      _exit(92);
    }
    const struct moss_ipc_message answer = {
        .size = 1, .capability = returned.receive, .rights = MOSS_CAP_RECEIVE, .payload = {'a'}};
    if (ipc_reply(control_reply, &answer) != 0 || syscall1(SYS_CAP_CLOSE, (long)returned.receive) != 0) {
      _exit(93);
    }
    const struct moss_ipc_message delegated_request = {.size = 1, .payload = {'b'}};
    struct moss_ipc_message delegated_response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    if (deadline <= 0 || ipc_call(request.capability, &delegated_request, &delegated_response, deadline) != 1 ||
        delegated_response.payload[0] != 'b') {
      _exit(94);
    }
    const struct moss_ipc_message returned_request = {.size = 1, .payload = {'c'}};
    struct moss_ipc_message returned_response = {0};
    deadline = deadline_after(ipc_call_timeout_ns);
    if (deadline <= 0 || ipc_call(returned.send, &returned_request, &returned_response, deadline) != 1 ||
        returned_response.payload[0] != 'c') {
      _exit(95);
    }
    deadline = deadline_after(ipc_call_timeout_ns);
    if (deadline <= 0 ||
        ipc_call(request.capability, &delegated_request, &delegated_response, deadline) != -IPC_EPIPE) {
      _exit(96);
    }
    _exit(37);
  }
  if (child < 0) {
    return 2;
  }
  unsigned long errors = syscall1(SYS_CAP_CLOSE, (long)control.receive) != 0;
  const struct moss_ipc_message request = {
      .size = 1, .capability = (unsigned long)badged, .rights = MOSS_CAP_SEND, .payload = {'a'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long completed = deadline > 0 ? ipc_call(control.send, &request, &response, deadline) : -1;
  errors |= (unsigned long)(completed != 1 || response.payload[0] != 'a' || response.capability == 0 ||
                            response.rights != MOSS_CAP_RECEIVE)
            << 1;
  if (completed == 1 && response.capability != 0) {
    errors |= (unsigned long)(syscall2(SYS_CAP_SET_INHERIT, (long)response.capability, 1) != -IPC_EACCES) << 2;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)delegated.send) != 0) << 3;
    struct moss_ipc_message incoming = {0};
    unsigned long reply = 0;
    errors |= (unsigned long)(ipc_receive(delegated.receive, &incoming, &reply) != 1 || incoming.payload[0] != 'b' ||
                              incoming.badge != kDelegatedBadge)
              << 4;
    const struct moss_ipc_message accepted = {.size = 1, .payload = {'b'}};
    errors |= (unsigned long)(ipc_reply(reply, &accepted) != 0) << 5;
    reply = 0;
    errors |= (unsigned long)(ipc_receive(response.capability, &incoming, &reply) != 1 || incoming.payload[0] != 'c')
              << 6;
    const struct moss_ipc_message returned = {.size = 1, .payload = {'c'}};
    // The returned endpoint is the barrier: the delegate cannot call again
    // until the receiver has closed, so the stale send must return EPIPE.
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)delegated.receive) != 0) << 12;
    delegated.receive = 0;
    errors |= (unsigned long)(ipc_reply(reply, &returned) != 0) << 7;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)response.capability) != 0) << 8;
  }
  errors |= (unsigned long)!wait_exit(child, 37) << 9;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)control.send) != 0) << 10;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, badged) != 0) << 11;
  if (delegated.receive) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)delegated.receive) != 0) << 13;
  }
  return errors;
}

unsigned long ipc_delivery_rollback(void) {
  struct moss_ipc_endpoints control = {0, 0}, delegated = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&control) != 0 || syscall1(SYS_IPC_CREATE, (long)&delegated) != 0 ||
      syscall2(SYS_CAP_SET_INHERIT, (long)control.receive, 1) != 0) {
    return 1;
  }
  long child = fork();
  if (child == 0) {
    struct moss_ipc_message first = {0};
    // The request copyout succeeds, but the reply-handle copyout fails.
    if (ipc_receive(control.receive, &first, 0) != -IPC_EFAULT || first.size != 1 || first.capability == 0 ||
        first.rights != MOSS_CAP_SEND || syscall1(SYS_CAP_CLOSE, (long)first.capability) != -IPC_EBADF ||
        syscall2(SYS_CAP_DUPLICATE, (long)first.capability, MOSS_CAP_SEND) != -IPC_EBADF) {
      _exit(91);
    }
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(control.receive, &request, &reply) != 1 || request.payload[0] != 'r' || request.capability == 0 ||
        request.capability == first.capability || syscall1(SYS_CAP_CLOSE, (long)request.capability) != 0) {
      _exit(92);
    }
    const struct moss_ipc_message response = {.size = 1, .payload = {'r'}};
    _exit(ipc_reply(reply, &response) == 0 ? 37 : 93);
  }
  if (child < 0) {
    return 2;
  }
  unsigned long errors = syscall1(SYS_CAP_CLOSE, (long)control.receive) != 0;
  const struct moss_ipc_message request = {
      .size = 1, .capability = delegated.send, .rights = MOSS_CAP_SEND, .payload = {'r'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  errors |= (unsigned long)(deadline <= 0 || ipc_call(control.send, &request, &response, deadline) != 1 ||
                            response.payload[0] != 'r')
            << 1;
  errors |= (unsigned long)!wait_exit(child, 37) << 2;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)control.send) != 0) << 3;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)delegated.send) != 0) << 4;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)delegated.receive) != 0) << 5;
  return errors;
}

unsigned long ipc_memory_object(void) {
  enum { PROT_NONE = 0, PROT_READ = 1, PROT_WRITE = 2 };
  const long page = MOSS_MEM_OBJECT_BYTES;
  const long memory_bytes = 3 * page;
  if (syscall1(SYS_MEM_CREATE, 0) != -IPC_EINVAL ||
      syscall1(SYS_MEM_CREATE, MOSS_MEM_OBJECT_BYTES + 1) != -IPC_EINVAL) {
    return 1;
  }
  if (syscall1(SYS_BOOT_ARCHIVE, 0) != -IPC_EACCES) {
    return 1;
  }
  long memory = syscall1(SYS_MEM_CREATE, memory_bytes);
  if (memory <= 0) {
    return 2;
  }
  long read_only = syscall2(SYS_CAP_DUPLICATE, memory, MOSS_CAP_MAP_READ);
  if (read_only <= 0) {
    return 4;
  }
  unsigned long errors = syscall2(SYS_MEM_MAP, read_only, MOSS_CAP_MAP_WRITE) != -IPC_EACCES;
  long writable_addr = syscall2(SYS_MEM_MAP, memory, MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE);
  long readable_addr = syscall2(SYS_MEM_MAP, read_only, MOSS_CAP_MAP_READ);
  if (writable_addr <= 0 || readable_addr <= 0) {
    return errors | 2;
  }
  volatile unsigned char *writable = (volatile unsigned char *)writable_addr;
  volatile const unsigned char *readable = (volatile const unsigned char *)readable_addr;
  writable[0] = 'm';
  writable[MOSS_MEM_OBJECT_BYTES] = 'b';
  writable[memory_bytes - 1] = 'z';
  errors |= (unsigned long)(readable[0] != 'm' || readable[MOSS_MEM_OBJECT_BYTES] != 'b' ||
                            readable[memory_bytes - 1] != 'z' || readable[MOSS_MEM_OBJECT_BYTES - 1] != 0)
            << 1;

  errors |= (unsigned long)(syscall3(SYS_MEM_MAP_EXACT, read_only, MOSS_CAP_MAP_WRITE, memory_bytes) != -IPC_EACCES)
            << 16;
  const long bad_sizes[] = {-page, 0, page, memory_bytes - 1, memory_bytes + page};
  for (unsigned long i = 0; i < sizeof(bad_sizes) / sizeof(bad_sizes[0]); ++i) {
    errors |= (unsigned long)(syscall3(SYS_MEM_MAP_EXACT, read_only, MOSS_CAP_MAP_READ, bad_sizes[i]) != -IPC_EINVAL)
              << 17;
  }
  // Rejected mappings must leave the cursor at the end of the last whole-object mapping.
  const long exact_addr = syscall3(SYS_MEM_MAP_EXACT, read_only, MOSS_CAP_MAP_READ, memory_bytes);
  errors |= (unsigned long)(exact_addr != readable_addr + memory_bytes) << 18;
  if (exact_addr > 0) {
    volatile const unsigned char *const exact = (volatile const unsigned char *)exact_addr;
    errors |= (unsigned long)(exact[0] != 'm' || exact[page] != 'b' || exact[memory_bytes - 1] != 'z') << 19;
    errors |= (unsigned long)(syscall3(SYS_MPROTECT, exact_addr, memory_bytes, PROT_READ | PROT_WRITE) != -IPC_EACCES)
              << 21;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, exact_addr, memory_bytes) != 0) << 20;
  }

  struct moss_ipc_endpoints control = {0, 0};
  if (syscall1(SYS_IPC_CREATE, (long)&control) != 0 || syscall2(SYS_CAP_SET_INHERIT, (long)control.receive, 1) != 0) {
    return errors | 4;
  }
  long child = fork();
  if (child == 0) {
    // This inherited writable VMA must remain shared after fork.
    if (writable[0] != 'm') {
      _exit(91);
    }
    writable[MOSS_MEM_OBJECT_BYTES + 1] = 'f';
    writable[memory_bytes - 1] = 'q';
    struct moss_ipc_message request = {0};
    unsigned long reply = 0;
    if (ipc_receive(control.receive, &request, &reply) != 1 || request.capability == 0 ||
        request.rights != (MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE) ||
        syscall2(SYS_CAP_DUPLICATE, (long)request.capability, MOSS_CAP_MAP_READ) != -IPC_EACCES) {
      _exit(92);
    }
    long transferred_addr = syscall2(SYS_MEM_MAP, (long)request.capability, MOSS_CAP_MAP_WRITE);
    if (transferred_addr <= 0) {
      _exit(93);
    }
    volatile unsigned char *transferred = (volatile unsigned char *)transferred_addr;
    if (transferred[0] != 'm' || transferred[MOSS_MEM_OBJECT_BYTES] != 'b' ||
        transferred[MOSS_MEM_OBJECT_BYTES + 1] != 'f' || transferred[memory_bytes - 1] != 'q') {
      _exit(94);
    }
    transferred[0] = 's';
    transferred[MOSS_MEM_OBJECT_BYTES] = 't';
    transferred[memory_bytes - 1] = 'x';
    if (syscall1(SYS_CAP_CLOSE, (long)request.capability) != 0 || transferred[0] != 's' ||
        transferred[memory_bytes - 1] != 'x') {
      _exit(95);
    }
    const struct moss_ipc_message response = {.size = 1, .payload = {'s'}};
    _exit(ipc_reply(reply, &response) == 0 ? 37 : 96);
  }
  if (child < 0) {
    return errors | 8;
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)control.receive) != 0) << 3;
  const struct moss_ipc_message request = {.size = 1,
                                           .capability = (unsigned long)memory,
                                           .rights = MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE,
                                           .payload = {'m'}};
  struct moss_ipc_message response = {0};
  long deadline = deadline_after(ipc_call_timeout_ns);
  long completed = deadline > 0 ? ipc_call(control.send, &request, &response, deadline) : -1;
  if (completed != 1) {
    kill(child, SIGKILL); // A failed enqueue could leave the child waiting to receive forever.
  }
  errors |= (unsigned long)(completed != 1 || response.payload[0] != 's') << 4;
  errors |= (unsigned long)!wait_exit(child, 37) << 5;
  errors |= (unsigned long)(readable[0] != 's' || readable[MOSS_MEM_OBJECT_BYTES] != 't' ||
                            readable[MOSS_MEM_OBJECT_BYTES + 1] != 'f' || readable[memory_bytes - 1] != 'x')
            << 6;

  // Even a writable handle grants this alias only the requested read access.
  const long limited = syscall2(SYS_MEM_MAP, memory, MOSS_CAP_MAP_READ);
  errors |= (unsigned long)(limited <= 0 || syscall2(SYS_MUNMAP, limited + page, page) != 0) << 22;
  // Both original aliases are resident. Fault the fresh alias only after the split and both handle closes.
  const long split_addr = syscall2(SYS_MEM_MAP, memory, MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE);
  const int split = split_addr > 0 && syscall2(SYS_MUNMAP, split_addr + page, page) == 0;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, memory) != 0) << 7;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, read_only) != 0 || writable[0] != 's') << 7;
  if (limited > 0) {
    errors |= (unsigned long)(syscall3(SYS_MPROTECT, limited + 2 * page, page, PROT_WRITE) != -IPC_EACCES ||
                              *(volatile const unsigned char *)(limited + memory_bytes - 1) != 'x')
              << 23;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, limited, memory_bytes) != 0) << 28;
  }
  if (split) {
    volatile unsigned char *const fragments = (volatile unsigned char *)split_addr;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, split_addr + page, page) != 0) << 11;
    writable[2 * page] = 'r';
    errors |= (unsigned long)(fragments[0] != 's' || fragments[2 * page] != 'r' || fragments[memory_bytes - 1] != 'x')
              << 12;
    fragments[0] = 'L';
    fragments[2 * page] = 'R';
    errors |= (unsigned long)(readable[0] != 'L' || readable[page] != 't' || readable[2 * page] != 'R') << 13;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, split_addr, page) != 0) << 14;
    errors |= (unsigned long)(syscall2(SYS_MUNMAP, split_addr + 2 * page, page) != 0) << 15;
  } else {
    errors |= 1UL << 10;
    if (split_addr > 0) {
      errors |= (unsigned long)(syscall2(SYS_MUNMAP, split_addr, memory_bytes) != 0) << 14;
    }
  }
  const long middle = readable_addr + page;
  errors |= (unsigned long)(syscall3(SYS_MPROTECT, middle, page, PROT_NONE) != 0) << 24;
  const long probe = fork();
  if (probe == 0) {
    if (syscall3(SYS_MPROTECT, middle, page, PROT_WRITE) != -IPC_EACCES) {
      _exit(97);
    }
    (void)readable[page];
    _exit(98);
  }
  errors |= (unsigned long)!wait_signal(probe, SIGSEGV) << 25;
  errors |= (unsigned long)(syscall3(SYS_MPROTECT, middle, page, PROT_READ) != 0 || readable[page] != 't' ||
                            readable[page + 1] != 'f')
            << 26;
  errors |= (unsigned long)(syscall3(SYS_MPROTECT, middle, page, PROT_WRITE) != -IPC_EACCES) << 27;
  const long writer = fork();
  if (writer == 0) {
    *(volatile unsigned char *)middle = '!';
    _exit(99);
  }
  errors |= (unsigned long)!wait_signal(writer, SIGSEGV) << 29;
  errors |= (unsigned long)(syscall2(SYS_MUNMAP, writable_addr, memory_bytes) != 0) << 8;
  errors |= (unsigned long)(syscall2(SYS_MUNMAP, readable_addr, memory_bytes) != 0) << 8;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)control.send) != 0) << 9;
  return errors;
}

unsigned long ipc_domain_control(void) {
  // A failed termination must complete with exit 97 within one second,
  // rather than leave the validation runner waiting on an immortal child.
  enum { DOMAIN_CHILD_SLEEP_NS = 10000000, DOMAIN_CHILD_SLEEP_CYCLES = 100, DOMAIN_OBSERVER_DELAY_NS = 50000000 };
  unsigned long errors = (unsigned long)(syscall1(SYS_FORK_DOMAIN, 0) != -IPC_EFAULT);
  long self = syscall0(SYS_DOMAIN_SELF);
  errors |= (unsigned long)(self <= 0) << 33;
  if (self > 0) {
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, self) != getpid()) << 34;
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, self) != -IPC_EINVAL) << 35;
    long another_self = syscall0(SYS_DOMAIN_SELF);
    errors |= (unsigned long)(another_self <= 0) << 37;
    if (another_self > 0) {
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, self, another_self) != 1) << 38;
      (void)syscall1(SYS_CAP_CLOSE, another_self);
    }
  }
  unsigned long domain = 0;
  long child = syscall1(SYS_FORK_DOMAIN, (long)&domain);
  if (child == 0) {
    if (domain != 0 || getppid() != 0) {
      _exit(96); // Native children have neither parent authority nor POSIX parentage.
    }
    for (unsigned int attempt = 0; attempt < DOMAIN_CHILD_SLEEP_CYCLES; ++attempt) {
      unsigned long delay = DOMAIN_CHILD_SLEEP_NS;
      (void)nanosleep_ns(&delay);
    }
    _exit(97); // Bound a failed termination test instead of hanging the suite.
  }
  if (child <= 1 || !domain) {
    if (domain) {
      (void)syscall1(SYS_DOMAIN_TERMINATE, (long)domain);
      (void)syscall1(SYS_DOMAIN_WAIT, (long)domain);
      (void)syscall1(SYS_CAP_CLOSE, (long)domain);
    }
    if (self > 0) {
      errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, self) != 0) << 36;
    }
    return errors | 2;
  }

  long inspect = syscall2(SYS_CAP_DUPLICATE, (long)domain, MOSS_CAP_DOMAIN_INSPECT);
  long observe = syscall2(SYS_CAP_DUPLICATE, (long)domain, MOSS_CAP_DOMAIN_OBSERVE);
  struct moss_domain_exit status = {0};
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, (long)domain) != child) << 2;
  errors |= (unsigned long)(syscall3(SYS_WAITPID, child, 0, 1) != -IPC_ECHILD) << 24;
  errors |= (unsigned long)(syscall2(SYS_KILL, child, 0) != -IPC_EPERM) << 30;
  errors |= (unsigned long)(syscall2(SYS_KILL, child, SIGKILL) != -IPC_EPERM) << 31;
  unsigned int affinity = 1;
  errors |= (unsigned long)(syscall3(SYS_SCHED_SETAFFINITY, child, sizeof(affinity), (long)&affinity) != -IPC_EPERM)
            << 32;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, (long)domain, (long)&status) != -IPC_EAGAIN) << 27;
  errors |= (unsigned long)(inspect <= 0) << 3;
  if (inspect > 0) {
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, inspect) != child) << 4;
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, inspect) != -IPC_EACCES) << 5;
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, inspect) != -IPC_EACCES) << 20;
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, inspect, (long)&status) != -IPC_EACCES) << 28;
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, inspect) != 1) << 40;
  }
  errors |= (unsigned long)(observe <= 0) << 13;
  if (observe > 0) {
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, observe) != -IPC_EACCES) << 14;
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, observe) != -IPC_EACCES) << 15;
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, observe) != -IPC_EACCES) << 41;
  }
  if (self > 0) {
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, self, (long)domain) != 0) << 39;
  }
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, 0) != -IPC_EBADF) << 42;
  struct moss_ipc_endpoints pair = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    errors |= 1UL << 43;
  } else {
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, (long)pair.send) != -IPC_EINVAL) << 44;
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.send);
    (void)syscall1(SYS_CAP_CLOSE, (long)pair.receive);
  }
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)domain) != 0) << 6;
  if (observe > 0) {
    errors |= (unsigned long)!domain_exited((unsigned long)observe, 0, SIGKILL) << 16;
  }
  errors |= (unsigned long)!domain_exited(domain, 0, SIGKILL) << 7;
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, (long)domain) != 0) << 17;
  errors |= (unsigned long)(syscall3(SYS_WAITPID, child, 0, 1) != -IPC_ECHILD) << 25;
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)domain) != -IPC_ESRCH) << 8;
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, (long)domain) != child) << 9;
  if (inspect > 0) {
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, inspect) != 1) << 45;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, inspect) != 0) << 10;
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_SAME, (long)domain, inspect) != -IPC_EBADF) << 46;
  }
  if (observe > 0) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, observe) != 0) << 18;
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)domain) != 0) << 11;
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)domain) != -IPC_EBADF) << 12;
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, (long)domain) != -IPC_EBADF) << 19;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, (long)domain, (long)&status) != -IPC_EBADF) << 29;

  unsigned long natural_domain = 0;
  long natural_child = syscall1(SYS_FORK_DOMAIN, (long)&natural_domain);
  if (natural_child == 0) {
    // PID 1 denies child signals; a non-supervisor native domain must allow
    // that POSIX relationship without granting scheduling control.
    long ordinary_child = fork();
    if (ordinary_child == 0) {
      unsigned int affinity = 1;
      long parent = getppid();
      _exit(parent > 1 && syscall2(SYS_KILL, parent, 0) == 0 &&
                    syscall3(SYS_SCHED_SETAFFINITY, parent, sizeof(affinity), (long)&affinity) == -IPC_EPERM
                ? 37
                : 96);
    }
    if (!wait_exit(ordinary_child, 37)) {
      _exit(96);
    }
    // This fixture delay exercises the blocking path, not a timing contract.
    unsigned long delay = DOMAIN_OBSERVER_DELAY_NS;
    if (nanosleep_ns(&delay) != 0) {
      _exit(96);
    }
    _exit(37);
  }
  if (natural_child <= 1 || !natural_domain) {
    errors |= 1UL << 21;
    if (natural_domain) {
      (void)syscall1(SYS_DOMAIN_TERMINATE, (long)natural_domain);
      (void)syscall1(SYS_DOMAIN_WAIT, (long)natural_domain);
      (void)syscall1(SYS_CAP_CLOSE, (long)natural_domain);
    }
  } else {
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, (long)natural_domain) != 0 ||
                              syscall2(SYS_DOMAIN_STATUS, (long)natural_domain, 1) != -IPC_EFAULT)
              << 21;
    errors |= (unsigned long)!domain_exited(natural_domain, 37, 0) << 22;
    errors |= (unsigned long)(syscall3(SYS_WAITPID, natural_child, 0, 1) != -IPC_ECHILD) << 26;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)natural_domain) != 0) << 23;
  }
  if (self > 0) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, self) != 0) << 36;
  }

  unsigned long signal_domain = 0;
  long signal_child = syscall1(SYS_FORK_DOMAIN, (long)&signal_domain);
  if (signal_child == 0) {
    for (unsigned int attempt = 0; attempt < DOMAIN_CHILD_SLEEP_CYCLES; ++attempt) {
      unsigned long delay = DOMAIN_CHILD_SLEEP_NS;
      (void)nanosleep_ns(&delay);
    }
    _exit(97); // A missed signal must finish the test instead of hanging it.
  }
  if (signal_child <= 1 || !signal_domain) {
    errors |= 1UL << 47;
  } else {
    long signal_only = syscall2(SYS_CAP_DUPLICATE, (long)signal_domain, MOSS_CAP_DOMAIN_SIGNAL);
    errors |= (unsigned long)(signal_only <= 0) << 48;
    if (signal_only <= 0) {
      (void)syscall1(SYS_DOMAIN_TERMINATE, (long)signal_domain);
      (void)syscall1(SYS_DOMAIN_WAIT, (long)signal_domain);
    }
    if (signal_only > 0) {
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_ID, signal_only) != -IPC_EACCES) << 49;
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, signal_only) != -IPC_EACCES) << 50;
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, signal_only) != -IPC_EACCES) << 51;
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SIGNAL, signal_only, 0) != 0) << 52;
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SIGNAL, signal_only, -1) != -IPC_EINVAL) << 53;
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SIGNAL, signal_only, SIGTERM) != 0) << 54;
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_WAIT, (long)signal_domain) != 0) << 55;
      errors |= (unsigned long)!domain_exited(signal_domain, 0, SIGTERM) << 56;
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SIGNAL, signal_only, 0) != -IPC_ESRCH) << 57;
      errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, signal_only) != 0) << 58;
    }
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)signal_domain) != 0) << 59;
  }
  return errors;
}

unsigned long ipc_domain_selection(void) {
  struct moss_ipc_endpoints pair = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&pair) != 0) {
    return 1;
  }
  unsigned long errors = (unsigned long)(syscall2(SYS_CAP_SET_INHERIT, (long)pair.send, 1) != 0);

  unsigned long empty_domain = 0;
  long empty_child = syscall1(SYS_FORK_DOMAIN, (long)&empty_domain);
  if (empty_child == 0) {
    _exit(getppid() == 0 && syscall1(SYS_CAP_CLOSE, (long)pair.send) == -IPC_EBADF &&
                  syscall1(SYS_CAP_CLOSE, (long)pair.receive) == -IPC_EBADF
              ? 37
              : 96);
  }
  errors |= (unsigned long)(empty_child <= 1 || !empty_domain) << 1;
  if (empty_domain) {
    errors |= (unsigned long)!domain_exited(empty_domain, 37, 0) << 2;
  }
  if (empty_child > 1) {
    errors |= (unsigned long)(syscall3(SYS_WAITPID, empty_child, 0, 1) != -IPC_ECHILD) << 17;
  }
  if (empty_domain) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)empty_domain) != 0) << 3;
  }

  unsigned long inherited_domain = 0;
  long inherited_child = syscall1(SYS_FORK_DOMAIN_INHERIT, (long)&inherited_domain);
  if (inherited_child == 0) {
    if (getppid() != 0 || syscall1(SYS_CAP_CLOSE, (long)pair.receive) != -IPC_EBADF) {
      _exit(96);
    }
    char inherited_arg[MOSS_DECIMAL_BUFFER_SIZE];
    (void)ultoa(pair.send, inherited_arg, sizeof(inherited_arg));
    const char *args[] = {"cap-present", inherited_arg, 0};
    syscall3(SYS_EXECVE, (long)"/validation_child.elf", (long)args, 0);
    _exit(96);
  }
  errors |= (unsigned long)(inherited_child <= 1 || !inherited_domain) << 29;
  if (inherited_domain) {
    errors |= (unsigned long)!domain_exited(inherited_domain, 37, 0) << 30;
  }
  if (inherited_child > 1) {
    errors |= (unsigned long)(syscall3(SYS_WAITPID, inherited_child, 0, 1) != -IPC_ECHILD) << 31;
  }
  if (inherited_domain) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)inherited_domain) != 0) << 32;
  }
  errors |= (unsigned long)(syscall1(SYS_FORK_DOMAIN_INHERIT, 0) != -IPC_EFAULT) << 33;

  const struct moss_fork_capability selected[] = {{pair.receive, MOSS_CAP_RECEIVE, 0}};
  unsigned long selected_domain = 0;
  long selected_child = syscall3(SYS_FORK_DOMAIN_SELECT, (long)&selected_domain, (long)selected, 1);
  if (selected_child == 0) {
    long denied_duplicate = syscall2(SYS_CAP_DUPLICATE, (long)pair.receive, MOSS_CAP_RECEIVE);
    long grandchild = syscall0(SYS_FORK);
    if (grandchild == 0) {
      _exit(syscall1(SYS_CAP_CLOSE, (long)pair.receive) == -IPC_EBADF ? 37 : 96);
    }
    if (denied_duplicate != -IPC_EACCES || grandchild <= 1 || !wait_exit(grandchild, 37) ||
        syscall1(SYS_CAP_CLOSE, (long)pair.send) != -IPC_EBADF) {
      _exit(96);
    }
    char selected_arg[MOSS_DECIMAL_BUFFER_SIZE];
    (void)ultoa(pair.receive, selected_arg, sizeof(selected_arg));
    const char *args[] = {"cap-present", selected_arg, 0};
    syscall3(SYS_EXECVE, (long)"/validation_child.elf", (long)args, 0);
    _exit(96);
  }
  errors |= (unsigned long)(selected_child <= 1 || !selected_domain) << 4;
  if (selected_domain) {
    errors |= (unsigned long)!domain_exited(selected_domain, 37, 0) << 5;
  }
  if (selected_child > 1) {
    errors |= (unsigned long)(syscall3(SYS_WAITPID, selected_child, 0, 1) != -IPC_ECHILD) << 18;
  }
  if (selected_domain) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)selected_domain) != 0) << 6;
  }

  unsigned long rejected_domain = 0;
  const struct moss_fork_capability duplicated[] = {{pair.receive, MOSS_CAP_RECEIVE, 0},
                                                    {pair.receive, MOSS_CAP_RECEIVE, 0}};
  errors |=
      (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, (long)duplicated, 2) != -IPC_EINVAL ||
                      rejected_domain != 0)
      << 7;
  long limited = syscall2(SYS_CAP_DUPLICATE, (long)pair.receive, MOSS_CAP_RECEIVE);
  errors |= (unsigned long)(limited <= 0) << 8;
  if (limited > 0) {
    const struct moss_fork_capability unauthorized[] = {{(unsigned long)limited, MOSS_CAP_RECEIVE, 0}};
    errors |= (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, (long)unauthorized, 1) !=
                                  -IPC_EACCES ||
                              rejected_domain != 0)
              << 9;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, limited) != 0) << 10;
  }
  long exec_limited = syscall2(SYS_CAP_DUPLICATE, (long)pair.receive, MOSS_CAP_RECEIVE);
  errors |= (unsigned long)(exec_limited <= 0) << 19;
  if (exec_limited > 0) {
    errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, exec_limited, 1) != -IPC_EACCES) << 20;
    errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, exec_limited, 0) != 0) << 21;
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, exec_limited) != 0) << 22;
  }
  errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, (long)pair.send, 2) != -IPC_EINVAL) << 23;
  errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, 0, 1) != -IPC_EBADF) << 24;
  errors |= (unsigned long)(syscall2(SYS_CAP_SET_INHERIT, (long)pair.receive, 1) != 0) << 25;
  errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, (long)pair.send, 0) != 0) << 26;
  errors |= (unsigned long)(syscall2(SYS_CAP_SET_EXEC, (long)pair.receive, 0) != 0 ||
                            syscall2(SYS_CAP_SET_EXEC, (long)pair.receive, 1) != 0)
            << 27;
  long exec_child = fork();
  if (exec_child == 0) {
    if (syscall2(SYS_CAP_SET_EXEC, (long)pair.send, 0) != 0) {
      _exit(96);
    }
    char closed_arg[MOSS_DECIMAL_BUFFER_SIZE], kept_arg[MOSS_DECIMAL_BUFFER_SIZE];
    (void)ultoa(pair.send, closed_arg, sizeof(closed_arg));
    (void)ultoa(pair.receive, kept_arg, sizeof(kept_arg));
    const char *args[] = {"cap-exec", closed_arg, kept_arg, 0};
    syscall3(SYS_EXECVE, (long)"/validation_child.elf", (long)args, 0);
    _exit(96);
  }
  errors |= (unsigned long)(exec_child <= 1 || !wait_exit(exec_child, 37)) << 28;
  errors |= (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, 0, 1) != -IPC_EFAULT) << 11;
  // A bit outside the published selection flags must be rejected.
  const struct moss_fork_capability invalid_flags[] = {{pair.receive, MOSS_CAP_RECEIVE, MOSS_FORK_CAP_INHERIT << 1}};
  errors |=
      (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, (long)invalid_flags, 1) != -IPC_EINVAL ||
                      rejected_domain != 0)
      << 14;
  const struct moss_fork_capability unauthorized_inherit[] = {{pair.receive, MOSS_CAP_RECEIVE, MOSS_FORK_CAP_INHERIT}};
  errors |= (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, (long)unauthorized_inherit, 1) !=
                                -IPC_EACCES ||
                            rejected_domain != 0)
            << 15;
  const struct moss_fork_capability excess_rights[] = {{pair.receive, MOSS_CAP_RECEIVE | MOSS_CAP_MINT, 0}};
  errors |=
      (unsigned long)(syscall3(SYS_FORK_DOMAIN_SELECT, (long)&rejected_domain, (long)excess_rights, 1) != -IPC_EACCES ||
                      rejected_domain != 0)
      << 16;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.receive) != 0) << 12;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)pair.send) != 0) << 13;

  // The two-second fallback bounds a missed termination; the one-second
  // parent poll leaves time to observe the child, grandchild and spawned domain.
  enum { SCOPE_CHILD_DELAY_NS = 10000000, SCOPE_CHILD_CYCLES = 200, SCOPE_STATUS_CYCLES = 100 };
  long scope = syscall0(SYS_DOMAIN_SCOPE_CREATE);
  errors |= (unsigned long)(scope <= 0) << 34;
  if (scope > 0) {
    long self = syscall0(SYS_DOMAIN_SELF);
    errors |= (unsigned long)(self <= 0) << 49;
    if (self > 0) {
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SCOPE_CONTAINS, scope, self) != 0) << 50;
      (void)syscall1(SYS_CAP_CLOSE, self);
    }
    long inspect = syscall2(SYS_CAP_DUPLICATE, scope, MOSS_CAP_DOMAIN_SCOPE_INSPECT);
    errors |= (unsigned long)(inspect <= 0) << 35;
    if (inspect > 0) {
      unsigned long rejected = 0;
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_SCOPE_STATUS, inspect) != 0) << 36;
      errors |= (unsigned long)(syscall1(SYS_DOMAIN_SCOPE_TERMINATE, inspect) != -IPC_EACCES) << 37;
      errors |= (unsigned long)(syscall6(SYS_FORK_DOMAIN_SCOPED, (long)&rejected, 0, 0, inspect, 0, 0) != -IPC_EACCES ||
                                rejected != 0)
                << 38;
      (void)syscall1(SYS_CAP_CLOSE, inspect);
    }

    long other = syscall0(SYS_DOMAIN_SCOPE_CREATE);
    errors |= (unsigned long)(other <= 0) << 39;
    if (other > 0) {
      const struct moss_fork_capability alternative[] = {{(unsigned long)other, MOSS_CAP_DOMAIN_SCOPE_ASSIGN, 0}};
      unsigned long escape_domain = 0;
      long escape = syscall6(SYS_FORK_DOMAIN_SCOPED, (long)&escape_domain, (long)alternative, 1, scope, 0, 0);
      if (escape == 0) {
        unsigned long rejected = 0;
        long result = syscall6(SYS_FORK_DOMAIN_SCOPED, (long)&rejected, 0, 0, other, 0, 0);
        _exit(result == -IPC_EACCES && rejected == 0 ? 37 : 96);
      }
      errors |= (unsigned long)(escape <= 1 || !escape_domain) << 40;
      if (escape_domain) {
        errors |= (unsigned long)!domain_exited(escape_domain, 37, 0) << 41;
        (void)syscall1(SYS_CAP_CLOSE, (long)escape_domain);
      }
      (void)syscall1(SYS_CAP_CLOSE, other);
    }

    long factory = syscall0(SYS_DOMAIN_FACTORY);
    errors |= (unsigned long)(factory <= 0) << 54;
    long code_authority = syscall0(SYS_CODE_AUTHORITY);
    long code_version =
        syscall1(SYS_CODE_SNAPSHOT, (long)((unsigned long)spawned_delayed_exit & ~(MOSS_DOMAIN_PAGE_BYTES - 1UL)));
    long approved_code =
        code_authority > 0 && code_version > 0 ? syscall2(SYS_CODE_APPROVE, code_authority, code_version) : -1;
    errors |= (unsigned long)(code_authority <= 0 || code_version <= 0 || approved_code <= 0) << 56;
    const struct moss_fork_capability spawn_authority[] = {{(unsigned long)factory, MOSS_CAP_DOMAIN_SPAWN, 0},
                                                           {(unsigned long)approved_code, MOSS_CAP_CODE_EXEC, 0}};
    unsigned long live_domain = 0;
    long live = factory > 0 && approved_code > 0
                    ? syscall6(SYS_FORK_DOMAIN_SCOPED, (long)&live_domain, (long)spawn_authority, 2, scope, 0, 0)
                    : -1;
    if (live == 0) {
      struct moss_domain_layout layout = {0};
      if (syscall1(SYS_DOMAIN_LAYOUT, (long)&layout) != 0 || layout.page_size != MOSS_DOMAIN_PAGE_BYTES) {
        _exit(96);
      }
      const unsigned long entry = (unsigned long)spawned_delayed_exit;
      const unsigned long stack_pointer = layout.stack_top - sizeof(unsigned long);
      const unsigned long duration_ns = (unsigned long)SCOPE_CHILD_DELAY_NS * SCOPE_CHILD_CYCLES;
      struct moss_domain_page page = {.address = entry & ~(MOSS_DOMAIN_PAGE_BYTES - 1UL),
                                      .flags = MOSS_DOMAIN_PAGE_READ | MOSS_DOMAIN_PAGE_EXEC,
                                      .code = (unsigned long)approved_code};
      struct moss_domain_spawn image = {.entry = entry,
                                        .stack_pointer = stack_pointer,
                                        .stack_source = (unsigned long)&duration_ns,
                                        .stack_size = sizeof(duration_ns),
                                        .arg1 = stack_pointer,
                                        .pages = (unsigned long)&page,
                                        .page_count = 1};
      long native = syscall2(SYS_DOMAIN_SPAWN, factory, (long)&image);
      if (native <= 0) {
        _exit(96);
      }
      (void)syscall1(SYS_CAP_CLOSE, native);
      unsigned long grandchild_domain = 0;
      long grandchild = syscall1(SYS_FORK_DOMAIN, (long)&grandchild_domain);
      if (grandchild == 0) {
        for (unsigned int i = 0; i < SCOPE_CHILD_CYCLES; ++i) {
          unsigned long delay = SCOPE_CHILD_DELAY_NS;
          (void)nanosleep_ns(&delay);
        }
        _exit(97);
      }
      if (grandchild <= 1 || !grandchild_domain) {
        _exit(96);
      }
      (void)syscall1(SYS_CAP_CLOSE, (long)grandchild_domain);
      for (unsigned int i = 0; i < SCOPE_CHILD_CYCLES; ++i) {
        unsigned long delay = SCOPE_CHILD_DELAY_NS;
        (void)nanosleep_ns(&delay);
      }
      _exit(97);
    }
    errors |= (unsigned long)(live <= 1 || !live_domain) << 42;
    if (live_domain) {
      errors |= (unsigned long)(syscall2(SYS_DOMAIN_SCOPE_CONTAINS, scope, (long)live_domain) != 1) << 51;
      long observe = syscall2(SYS_CAP_DUPLICATE, (long)live_domain, MOSS_CAP_DOMAIN_OBSERVE);
      errors |= (unsigned long)(observe <= 0) << 52;
      if (observe > 0) {
        errors |= (unsigned long)(syscall2(SYS_DOMAIN_SCOPE_CONTAINS, scope, observe) != -IPC_EACCES) << 53;
        (void)syscall1(SYS_CAP_CLOSE, observe);
      }
    }
    long members = syscall1(SYS_DOMAIN_SCOPE_STATUS, scope);
    for (unsigned int i = 0; members >= 0 && members < 3 && i < SCOPE_STATUS_CYCLES; ++i) {
      unsigned long delay = SCOPE_CHILD_DELAY_NS;
      (void)nanosleep_ns(&delay);
      members = syscall1(SYS_DOMAIN_SCOPE_STATUS, scope);
    }
    errors |= (unsigned long)(members != 3) << 43;
    errors |= (unsigned long)(syscall1(SYS_DOMAIN_SCOPE_TERMINATE, scope) != 0) << 44;
    if (live_domain) {
      errors |= (unsigned long)!domain_exited(live_domain, 0, SIGKILL) << 45;
      (void)syscall1(SYS_CAP_CLOSE, (long)live_domain);
    }
    members = syscall1(SYS_DOMAIN_SCOPE_STATUS, scope);
    for (unsigned int i = 0; members > 0 && i < SCOPE_STATUS_CYCLES; ++i) {
      unsigned long delay = SCOPE_CHILD_DELAY_NS;
      (void)nanosleep_ns(&delay);
      members = syscall1(SYS_DOMAIN_SCOPE_STATUS, scope);
    }
    errors |= (unsigned long)(members != 0) << 46;
    unsigned long rejected = 0;
    errors |= (unsigned long)(syscall6(SYS_FORK_DOMAIN_SCOPED, (long)&rejected, 0, 0, scope, 0, 0) != -IPC_EACCES ||
                              rejected != 0)
              << 47;
    if (factory > 0) {
      errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, factory) != 0) << 55;
    }
    if (code_authority > 0) {
      (void)syscall1(SYS_CAP_CLOSE, code_authority);
    }
    if (code_version > 0) {
      (void)syscall1(SYS_CAP_CLOSE, code_version);
    }
    if (approved_code > 0) {
      (void)syscall1(SYS_CAP_CLOSE, approved_code);
    }
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, scope) != 0) << 48;
  }
  return errors;
}

unsigned long ipc_domain_wait_any(void) {
  enum { CHILD_DELAY_NS = 10000000, SLOW_CHILD_CYCLES = 100, FAST_CHILD_CYCLES = 5 };
  unsigned long slow_domain = 0;
  long slow = syscall1(SYS_FORK_DOMAIN, (long)&slow_domain);
  if (slow == 0) {
    for (unsigned int i = 0; i < SLOW_CHILD_CYCLES; ++i) {
      unsigned long delay = CHILD_DELAY_NS;
      (void)nanosleep_ns(&delay);
    }
    _exit(97); // A failed termination must not hang validation indefinitely.
  }
  if (slow <= 1 || !slow_domain) {
    return 1;
  }

  unsigned long fast_domain = 0;
  long fast = syscall1(SYS_FORK_DOMAIN, (long)&fast_domain);
  if (fast == 0) {
    for (unsigned int i = 0; i < FAST_CHILD_CYCLES; ++i) {
      unsigned long delay = CHILD_DELAY_NS;
      (void)nanosleep_ns(&delay);
    }
    _exit(37);
  }
  if (fast <= 1 || !fast_domain) {
    (void)syscall1(SYS_DOMAIN_TERMINATE, (long)slow_domain);
    (void)syscall1(SYS_DOMAIN_WAIT, (long)slow_domain);
    (void)syscall1(SYS_CAP_CLOSE, (long)slow_domain);
    return 2;
  }

  unsigned long errors = 0;
  struct moss_ipc_endpoints events = {0};
  errors |= (unsigned long)(syscall1(SYS_IPC_CREATE, (long)&events) != 0) << 21;
  const unsigned long mixed[] = {events.receive, fast_domain};
  errors |=
      (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)&slow_domain, 1, MOSS_WAIT_NONBLOCK, 0, 0, 0) != -IPC_EAGAIN)
      << 22;
  // One millisecond is shorter than the fast child's 50 ms delay. This is a
  // timeout/cleanup check, not a timer accuracy or performance assertion.
  errors |= (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)&events.receive, 1, 0, deadline_after(1000000UL), 0, 0) !=
                            -IPC_ETIMEDOUT)
            << 23;
  struct moss_ipc_message empty = {0};
  unsigned long token = 0;
  errors |=
      (unsigned long)(syscall3(SYS_IPC_TRY_RECEIVE, (long)events.receive, (long)&empty, (long)&token) != -IPC_EAGAIN)
      << 24;
  errors |= (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)mixed, 2, 0, 0, 0, 0) != 1) << 25;
  errors |= (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)mixed, 0, 0, 0, 0, 0) != -IPC_EINVAL) << 26;
  const unsigned long aliases[] = {fast_domain, fast_domain};
  errors |= (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)aliases, 2, 0, 0, 0, 0) != -IPC_EINVAL) << 27;
  (void)syscall1(SYS_CAP_CLOSE, (long)events.send);
  (void)syscall1(SYS_CAP_CLOSE, (long)events.receive);
  const unsigned long domains[] = {slow_domain, fast_domain};
  struct moss_domain_exit status = {0};
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)domains, 2) != 1) << 0;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, (long)fast_domain, (long)&status) != 0) << 20;
  errors |= (unsigned long)(status.code != 37 || status.signal != 0) << 1;
  errors |= (unsigned long)(syscall3(SYS_WAITPID, fast, 0, 1) != -IPC_ECHILD) << 17;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_STATUS, (long)fast_domain, 1) != -IPC_EFAULT) << 18;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)domains, 0) != -IPC_EINVAL) << 2;
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, 0, 1) != -IPC_EFAULT) << 3;
  const unsigned long bad[] = {0};
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)bad, 1) != -IPC_EBADF) << 4;

  long inspect = syscall2(SYS_CAP_DUPLICATE, (long)slow_domain, MOSS_CAP_DOMAIN_INSPECT);
  long observe = syscall2(SYS_CAP_DUPLICATE, (long)fast_domain, MOSS_CAP_DOMAIN_OBSERVE);
  errors |= (unsigned long)(inspect <= 0 || observe <= 0) << 5;
  if (inspect > 0) {
    const unsigned long unauthorized[] = {(unsigned long)inspect};
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)unauthorized, 1) != -IPC_EACCES) << 6;
    errors |=
        (unsigned long)(syscall6(SYS_OBJECT_WAIT, (long)unauthorized, 1, MOSS_WAIT_NONBLOCK, 0, 0, 0) != -IPC_EACCES)
        << 28;
  }
  if (observe > 0) {
    const unsigned long duplicate_target[] = {fast_domain, (unsigned long)observe};
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)duplicate_target, 2) != -IPC_EINVAL) << 7;
    errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)&observe, 1) != 0) << 8;
  }

  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)slow_domain) != 0) << 9;
  const unsigned long slow_only[] = {slow_domain};
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)slow_only, 1) != 0) << 10;
  errors |= (unsigned long)!domain_exited(slow_domain, 0, SIGKILL) << 11;
  status = (struct moss_domain_exit){0};
  errors |= (unsigned long)(syscall2(SYS_DOMAIN_WAIT_ANY, (long)domains, 2) != 0 ||
                            syscall2(SYS_DOMAIN_STATUS, (long)slow_domain, (long)&status) != 0 || status.code != 0 ||
                            status.signal != SIGKILL)
            << 16;
  errors |= (unsigned long)(syscall3(SYS_WAITPID, slow, 0, 1) != -IPC_ECHILD) << 19;
  if (inspect > 0) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, inspect) != 0) << 12;
  }
  if (observe > 0) {
    errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, observe) != 0) << 13;
  }
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)slow_domain) != 0) << 14;
  errors |= (unsigned long)(syscall1(SYS_CAP_CLOSE, (long)fast_domain) != 0) << 15;
  return errors;
}

static long profile_park_target(unsigned long *domain) {
  // Local watchdog status: any positive code distinct from the expected
  // SIGKILL termination would work; 97 identifies this failure in logs.
  enum { PROFILE_TARGET_WATCHDOG_EXIT = 97 };
  long child = syscall1(SYS_FORK_DOMAIN, (long)domain);
  if (child == 0) {
    // Repeat the existing five-second IPC timeout four times to leave the
    // service call and admission checks time to finish; the child still exits
    // on a broken parent cleanup path instead of remaining an immortal test.
    for (unsigned int attempt = 0; attempt < 4; ++attempt) {
      unsigned long delay = ipc_call_timeout_ns;
      (void)nanosleep_ns(&delay);
    }
    _exit(PROFILE_TARGET_WATCHDOG_EXIT); // Distinct from the expected forced-termination status.
  }
  return child;
}

static int profile_apply_from_service(long profile, unsigned long runtime_ns, unsigned long period_ns) {
  // Local diagnostic exit codes: 37 is the image's shared success marker;
  // 96 and 98 distinguish rejection from reply failure in child-exit logs.
  enum { PROFILE_SERVICE_OK = 37, PROFILE_SERVICE_REJECTED = 96, PROFILE_SERVICE_REPLY_FAILED = 98 };
  struct moss_ipc_endpoints endpoint = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoint) != 0) {
    return 0;
  }
  if (syscall2(SYS_CAP_SET_INHERIT, (long)endpoint.receive, 1) != 0) {
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
    return 0;
  }
  long service = fork();
  if (service == 0) {
    // An ordinary child can receive bounded APPLY authority but cannot mint
    // profiles from its otherwise usable self-domain capability.
    long self = syscall0(SYS_DOMAIN_SELF);
    int denied = self > 0 && moss_profile_create(self, runtime_ns, period_ns) == -IPC_EACCES;
    if (self > 0) {
      (void)syscall1(SYS_CAP_CLOSE, self);
    }
    struct moss_ipc_message incoming = {0};
    unsigned long reply = 0;
    if (!denied || ipc_receive(endpoint.receive, &incoming, &reply) != 1 || incoming.rights != MOSS_CAP_SCHED_APPLY ||
        incoming.capability == 0 || moss_profile_apply((long)incoming.capability, runtime_ns) != 0) {
      _exit(PROFILE_SERVICE_REJECTED); // Authorization, transfer, or apply violated the service contract.
    }
    const struct moss_ipc_message accepted = {.size = 1, .payload = {PROFILE_SERVICE_OK}};
    _exit(ipc_reply(reply, &accepted) == 0 ? PROFILE_SERVICE_OK : PROFILE_SERVICE_REPLY_FAILED);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.receive);
  int success = 0;
  if (service > 1) {
    const struct moss_ipc_message request = {.size = 1,
                                             .capability = (unsigned long)profile,
                                             .rights = MOSS_CAP_SCHED_APPLY,
                                             .payload = {PROFILE_SERVICE_OK}};
    struct moss_ipc_message response = {0};
    long deadline = deadline_after(ipc_call_timeout_ns);
    long sent = deadline > 0 ? ipc_call(endpoint.send, &request, &response, deadline) : -1;
    if (sent != 1 || response.payload[0] != PROFILE_SERVICE_OK) {
      (void)kill(service, SIGKILL);
    }
    // 37 is the validation image's shared successful child-exit marker.
    int exited = wait_exit(service, PROFILE_SERVICE_OK); // Reap even after a failed call or forced kill.
    success = sent == 1 && response.payload[0] == PROFILE_SERVICE_OK && exited;
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoint.send);
  return success;
}

unsigned long ipc_sched_profile(void) {
  // A one-second common period and its three-quarter/half quotas make the
  // admission sum exceed one full CPU period. These ratios test capacity,
  // without asserting any wall-time or QEMU instruction-throughput bound.
  const unsigned long period_ns = 1000000000UL;
  const unsigned long first_runtime_ns = period_ns * 3 / 4;
  const unsigned long second_runtime_ns = period_ns / 2;
  unsigned long first_domain = 0, second_domain = 0;
  long first_child = profile_park_target(&first_domain);
  long second_child = profile_park_target(&second_domain);
  long first = 0, second = 0, different_period = 0, observe_first = 0, post_close = 0, apply_only = 0;
  long reduced_domain = 0;
  unsigned long errors =
      (unsigned long)(first_child <= 1 || !first_domain) | ((unsigned long)(second_child <= 1 || !second_domain) << 1);
  if (errors) {
    goto cleanup;
  }

  errors |= (unsigned long)(moss_profile_create(0, first_runtime_ns, period_ns) != -IPC_EBADF) << 2;
  errors |= (unsigned long)(moss_profile_create((long)first_domain, 0, period_ns) != -IPC_EINVAL) << 3;
  errors |= (unsigned long)(moss_profile_create((long)first_domain, first_runtime_ns, 0) != -IPC_EINVAL) << 4;
  errors |= (unsigned long)(moss_profile_create((long)first_domain, period_ns + 1, period_ns) != -IPC_EINVAL) << 5;
  reduced_domain = syscall2(SYS_CAP_DUPLICATE, (long)first_domain, MOSS_CAP_DOMAIN_OBSERVE);
  errors |= (unsigned long)(reduced_domain <= 0 ||
                            moss_profile_create(reduced_domain, first_runtime_ns, period_ns) != -IPC_EACCES)
            << 6;
  first = moss_profile_create((long)first_domain, first_runtime_ns, period_ns);
  second = moss_profile_create((long)second_domain, second_runtime_ns, period_ns);
  different_period = moss_profile_create((long)second_domain, second_runtime_ns, period_ns * 2);
  errors |= (unsigned long)(first <= 0 || second <= 0 || different_period <= 0) << 7;
  if (first <= 0 || second <= 0 || different_period <= 0) {
    goto cleanup;
  }
  errors |= (unsigned long)(moss_profile_create(first, first_runtime_ns, period_ns) != -IPC_EINVAL) << 8;

  struct moss_sched_profile_status before = {0}, active = {0}, terminated = {0};
  errors |= (unsigned long)(moss_profile_status(first, &before) != 0 || before.runtime_ns != 0 ||
                            before.period_ns != 0 || before.flags != 0)
            << 9;
  observe_first = syscall2(SYS_CAP_DUPLICATE, first, MOSS_CAP_SCHED_OBSERVE);
  apply_only = syscall2(SYS_CAP_DUPLICATE, first, MOSS_CAP_SCHED_APPLY);
  errors |= (unsigned long)(observe_first <= 0 || apply_only <= 0) << 10;
  if (observe_first > 0) {
    errors |= (unsigned long)(moss_profile_apply(observe_first, first_runtime_ns) != -IPC_EACCES) << 11;
  }
  if (apply_only > 0) {
    errors |= (unsigned long)(moss_profile_status(apply_only, &active) != -IPC_EACCES) << 12;
    errors |= (unsigned long)(syscall2(SYS_CAP_DUPLICATE, apply_only, MOSS_CAP_SCHED_APPLY) != -IPC_EACCES) << 13;
  }
  errors |= (unsigned long)(moss_profile_apply((long)first_domain, first_runtime_ns) != -IPC_EINVAL) << 14;
  errors |= (unsigned long)(moss_profile_status((long)first_domain, &active) != -IPC_EINVAL) << 15;
  errors |= (unsigned long)(moss_profile_apply(first, 0) != -IPC_EINVAL) << 16;
  errors |= (unsigned long)(moss_profile_apply(first, first_runtime_ns + 1) != -IPC_EINVAL) << 17;
  errors |= (unsigned long)(moss_profile_status(first, 0) != -IPC_EFAULT) << 18;

  errors |= (unsigned long)!profile_apply_from_service(first, first_runtime_ns, period_ns) << 19;
  errors |= (unsigned long)(observe_first <= 0 || moss_profile_status(observe_first, &active) != 0 ||
                            active.runtime_ns != first_runtime_ns || active.period_ns != period_ns ||
                            active.cpu_runtime_ns < before.cpu_runtime_ns ||
                            (active.flags & MOSS_SCHED_PROFILE_TERMINATED) != 0)
            << 20;
  errors |= (unsigned long)(moss_profile_apply(first, first_runtime_ns) != -IPC_EBUSY) << 21;
  errors |= (unsigned long)(moss_profile_apply(different_period, second_runtime_ns) != -IPC_EINVAL) << 22;
  errors |= (unsigned long)(moss_profile_apply(second, second_runtime_ns) != -IPC_EAGAIN) << 23;

  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)first_domain) != 0) << 24;
  errors |= (unsigned long)!domain_exited(first_domain, 0, SIGKILL) << 25;
  errors |= (unsigned long)(moss_profile_status(first, &terminated) != 0 ||
                            (terminated.flags & MOSS_SCHED_PROFILE_TERMINATED) == 0 || terminated.runtime_ns != 0 ||
                            terminated.period_ns != 0 || terminated.cpu_runtime_ns < active.cpu_runtime_ns ||
                            terminated.throttle_count < active.throttle_count)
            << 26;
  errors |= (unsigned long)(moss_profile_apply(first, first_runtime_ns) != -IPC_ESRCH) << 27;
  errors |= (unsigned long)(moss_profile_create((long)first_domain, first_runtime_ns, period_ns) != -IPC_ESRCH) << 28;

  errors |= (unsigned long)(moss_profile_apply(second, second_runtime_ns) != 0) << 29;
  // Close the last profile handle for this live target, then mint a new one.
  // Admission belongs to the thread, not to the lifetime of a policy handle.
  long close_different = syscall1(SYS_CAP_CLOSE, different_period);
  long close_second = syscall1(SYS_CAP_CLOSE, second);
  errors |= (unsigned long)(close_different != 0 || close_second != 0) << 30;
  if (close_different == 0) {
    different_period = 0;
  }
  if (close_second == 0) {
    second = 0;
  }
  post_close = moss_profile_create((long)second_domain, second_runtime_ns, period_ns);
  errors |= (unsigned long)(post_close <= 0) << 31;
  if (post_close > 0) {
    errors |= (unsigned long)(moss_profile_status(post_close, &active) != 0 || active.runtime_ns != second_runtime_ns ||
                              active.period_ns != period_ns || (active.flags & MOSS_SCHED_PROFILE_TERMINATED) != 0)
              << 32;
    errors |= (unsigned long)(moss_profile_apply(post_close, second_runtime_ns) != -IPC_EBUSY) << 36;
  }
  errors |= (unsigned long)(syscall1(SYS_DOMAIN_TERMINATE, (long)second_domain) != 0) << 33;
  errors |= (unsigned long)!domain_exited(second_domain, 0, SIGKILL) << 34;
  if (post_close > 0) {
    errors |= (unsigned long)(moss_profile_status(post_close, &terminated) != 0 ||
                              (terminated.flags & MOSS_SCHED_PROFILE_TERMINATED) == 0 || terminated.runtime_ns != 0 ||
                              terminated.period_ns != 0 || terminated.cpu_runtime_ns < active.cpu_runtime_ns)
              << 35;
  }

cleanup:
  {
    const long handles[] = {apply_only, post_close, observe_first, different_period, second, first, reduced_domain};
    for (unsigned long i = 0; i < sizeof(handles) / sizeof(handles[0]); ++i) {
      if (handles[i] > 0) {
        (void)syscall1(SYS_CAP_CLOSE, handles[i]);
      }
    }
  }
  const unsigned long domains[] = {first_domain, second_domain};
  for (unsigned long i = 0; i < sizeof(domains) / sizeof(domains[0]); ++i) {
    if (domains[i]) {
      (void)syscall1(SYS_DOMAIN_TERMINATE, (long)domains[i]);
      (void)syscall1(SYS_DOMAIN_WAIT, (long)domains[i]);
      (void)syscall1(SYS_CAP_CLOSE, (long)domains[i]);
    }
  }
  return errors;
}
