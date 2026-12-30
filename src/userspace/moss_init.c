#include <elf.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MOSS_SYSCALL_RAW_ONLY
#include "moss_code_authority_protocol.h"
#include "moss_console_protocol.h"
#include "moss_file_protocol.h"
#include "moss_loader_protocol.h"
#include "moss_process_protocol.h"
#include "syscall.h"

// The monotonic syscall returns nanoseconds; integer milliseconds keep boot
// timings compact on the serial console (sub-millisecond parts are truncated).
#define INIT_NS_PER_MS 1000000UL
// One second between launches bounds a failing service's restart rate.
#define RESTART_DELAY_NS 1000000000UL
// A failed scope drain cannot be followed by a new compatibility namespace.
// The original five-second bound and ten-millisecond polling tradeoff have no
// documented measurement; changing them affects recovery latency and wakeups.
#define SCOPE_SHUTDOWN_TIMEOUT_NS 5000000000UL
#define SCOPE_SHUTDOWN_POLL_NS 10000000UL
// Match the native IPC validation bound so a stalled service cannot hold boot indefinitely.
#define CODE_CALL_TIMEOUT_NS 5000000000UL
// Five seconds bounds both delivery and release in the boot recovery probe.
#define RECOVERY_PROBE_TIMEOUT_NS 5000000000UL
// Only the observed EPIPE path uses this child exit code; other returns exit 1.
enum { RECOVERY_PROBE_EXIT_CODE = 37 };

struct Service {
  pid_t pid;
  long send;
  long domain;
};

struct LoaderImages {
  long probe;
  long libc_probe;
  long bad;
  long hard_float;
  long stack_guard;
  long named_source;
  long named_snapshot;
};

struct PendingProbe {
  pid_t pid;
  long domain;
};

struct InitTiming {
  unsigned long start_ns;
  unsigned long last_ns;
  int enabled;
};

enum ServiceLoss {
  NO_SERVICE_LOSS = -1,
  FILE_LOST,
  NAMESPACE_LOST,
  PROCESS_LOST,
  PIPE_LOST,
  CONSOLE_LOST,
  SUPERVISOR_FAILURE
};

static volatile sig_atomic_t pending_probe_requested;

static void report(int fd, const char *message) { (void)write(fd, message, strlen(message)); }

static void report_started(const char *name, pid_t pid) {
  // 80 bytes cover the fixed marker, longest static service name, signed
  // 64-bit decimal PID, newline and NUL; the truncation guard remains below.
  char message[80];
  int size = snprintf(message, sizeof(message), "moss-init: %s started pid=%ld\n", name, (long)pid);
  if (size > 0 && (size_t)size < sizeof(message)) {
    (void)write(STDOUT_FILENO, message, (size_t)size);
  }
}

static void report_init_timing(struct InitTiming *timing, const char *phase) {
  if (!timing->enabled) {
    return;
  }
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now < timing->last_ns) {
    timing->enabled = 0;
    return;
  }
  // This holds the longest static phase and two 20-digit 64-bit millisecond values.
  char message[160];
  int size = snprintf(message, sizeof(message), "moss-init timing: phase=%s since_init_ms=%lu delta_ms=%lu\n", phase,
                      (now - timing->start_ns) / INIT_NS_PER_MS, (now - timing->last_ns) / INIT_NS_PER_MS);
  if (size > 0 && (size_t)size < sizeof(message)) {
    timing->last_ns = now;
    (void)write(STDOUT_FILENO, message, (size_t)size);
  }
}

static void reap_finished_children(void) {
  int status;
  pid_t child;
  do {
    child = waitpid(-1, &status, WNOHANG);
  } while (child > 0 || (child < 0 && errno == EINTR));
}

static void child_exited(int signo) {
  (void)signo;
  int saved_errno = errno;
  // Reap in the handler so an orphan cannot exit between a drain and the
  // supervisor's domain wait. Supervised domains retire independently.
  reap_finished_children();
  errno = saved_errno;
}

static void request_pending_probe(int signo) {
  (void)signo;
  pending_probe_requested = 1;
}

static pid_t fork_domain(long *domain, const struct moss_fork_capability *handles, size_t count, long scope) {
  *domain = 0;
  if (scope > 0) {
    return (pid_t)syscall6(SYS_FORK_DOMAIN_SCOPED, (long)domain, (long)handles, (long)count, scope, 0, 0);
  }
  return (pid_t)syscall3(SYS_FORK_DOMAIN_SELECT, (long)domain, (long)handles, (long)count);
}

static void stop_child(pid_t child, long domain) {
  if (child > 0) {
    long result = domain > 0 ? syscall1(SYS_DOMAIN_TERMINATE, domain) : -EBADF;
    if (result != 0 && result != -ESRCH) {
      // Losing the authority for a live supervised child leaves no safe
      // recovery owner. Exiting init enters the kernel's fatal reset path.
      report(STDERR_FILENO, "moss-init: child domain termination failed\n");
      _exit(1);
    }
    // Native domains auto-retire their diagnostic PID after publishing exit.
    do {
      result = syscall1(SYS_DOMAIN_WAIT, domain);
    } while (result == -EINTR);
    if (result != 0) {
      report(STDERR_FILENO, "moss-init: child domain wait failed\n");
      _exit(1);
    }
  }
  if (domain > 0) {
    (void)syscall1(SYS_CAP_CLOSE, domain);
  }
}

static void stop_service(struct Service *service) {
  stop_child(service->pid, service->domain);
  if (service->send > 0) {
    (void)syscall1(SYS_CAP_CLOSE, service->send);
  }
  service->pid = 0;
  service->send = 0;
  service->domain = 0;
}

static void close_loader_images(struct LoaderImages *images) {
  if (images->probe > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->probe);
  }
  if (images->libc_probe > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->libc_probe);
  }
  if (images->bad > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->bad);
  }
  if (images->hard_float > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->hard_float);
  }
  if (images->stack_guard > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->stack_guard);
  }
  if (images->named_source > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->named_source);
  }
  if (images->named_snapshot > 0) {
    (void)syscall1(SYS_CAP_CLOSE, images->named_snapshot);
  }
  *images = (struct LoaderImages){0};
}

static int retire_scope(long scope) {
  if (syscall1(SYS_DOMAIN_SCOPE_TERMINATE, scope) != 0) {
    return -1;
  }
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 ||
      now > LONG_MAX - SCOPE_SHUTDOWN_TIMEOUT_NS) {
    return -1;
  }
  unsigned long deadline = now + SCOPE_SHUTDOWN_TIMEOUT_NS;
  for (;;) {
    long live = syscall1(SYS_DOMAIN_SCOPE_STATUS, scope);
    if (live == 0) {
      return 0;
    }
    if (live < 0 || syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now >= deadline) {
      return -1;
    }
    unsigned long delay = SCOPE_SHUTDOWN_POLL_NS;
    (void)syscall1(SYS_NANOSLEEP, (long)&delay);
  }
}

static int restart_delay(void) {
  // The native syscall accepts nanoseconds; this mlibc port has no
  // nanosleep sysdep yet.
  unsigned long delay = RESTART_DELAY_NS;
  unsigned long remaining = 0;
  long result;
  while ((result = syscall2(SYS_NANOSLEEP, (long)&delay, (long)&remaining)) == -EINTR) {
    delay = remaining;
  }
  return result == 0 ? 0 : -1;
}

static long bounded_call(long session, const struct moss_ipc_message *request, struct moss_ipc_message *response) {
  // A dead or wedged service must not stall init's recovery loop forever.
  static const unsigned long call_timeout_ns = MOSS_PROCESS_RESERVATION_TIMEOUT_NS;
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now > LONG_MAX - call_timeout_ns) {
    return -1;
  }
  return syscall6(SYS_IPC_CALL, session, (long)request, (long)response, (long)(now + call_timeout_ns), 0, 0);
}

static int console_waiter_count(long console) {
  struct moss_ipc_message request = {.size = 1, .payload = {MOSS_CONSOLE_WAITER_COUNT}};
  struct moss_ipc_message response = {0};
  long result = bounded_call(console, &request, &response);
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return result == MOSS_CONSOLE_WAITER_COUNT_REPLY_BYTES && response.payload[0] == MOSS_CONSOLE_OK &&
                 !response.capability && !response.rights
             ? response.payload[1]
             : -1;
}

static int pending_probe_running(long domain) {
  struct moss_domain_exit status = {0};
  return domain > 0 && syscall2(SYS_DOMAIN_STATUS, domain, (long)&status) == -EAGAIN;
}

static int start_pending_probe(long session, long console, struct PendingProbe *probe) {
  // The management shell still uses kernel stdio, so this native Console
  // Service has no waiters before the probe transfers its Reply.
  if (console_waiter_count(console) != 0) {
    return -1;
  }
  const struct moss_fork_capability handles[] = {
      {(unsigned long)session, MOSS_CAP_SEND, 0},
  };
  pid_t child = fork_domain(&probe->domain, handles, 1, 0);
  if (child == 0) {
    struct moss_ipc_message request = {.size = MOSS_PROCESS_FD_WAIT_BYTES, .payload = {MOSS_PROCESS_FD_WAIT}};
    struct moss_ipc_message response = {0};
    // This child is outside the shell scope so its pending call remains
    // observable while that scope drains after Process Service death.
    moss_process_put_u64(request.payload + 1, 0);
    request.payload[9] = MOSS_PROCESS_FD_WAIT_READ;
    request.payload[10] = 1;
    long result = syscall6(SYS_IPC_CALL, session, (long)&request, (long)&response, 0, 0, 0);
    _exit(result == -EPIPE ? RECOVERY_PROBE_EXIT_CODE : 1);
  }
  if (child <= 0 || probe->domain <= 0) {
    return -1;
  }
  probe->pid = child;

  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 ||
      now > LONG_MAX - RECOVERY_PROBE_TIMEOUT_NS) {
    return -1;
  }
  unsigned long deadline = now + RECOVERY_PROBE_TIMEOUT_NS;
  for (;;) {
    int held = console_waiter_count(console);
    if (!pending_probe_running(probe->domain) || held < 0 || held > 1) {
      return -1;
    }
    if (held == 1) {
      return 0;
    }
    if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now >= deadline) {
      return -1;
    }
    unsigned long delay = SCOPE_SHUTDOWN_POLL_NS;
    (void)syscall1(SYS_NANOSLEEP, (long)&delay);
  }
}

static int pending_probe_released(long domain) {
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 ||
      now > LONG_MAX - RECOVERY_PROBE_TIMEOUT_NS) {
    return 0;
  }
  unsigned long deadline = now + RECOVERY_PROBE_TIMEOUT_NS;
  for (;;) {
    struct moss_domain_exit status = {0};
    long result = syscall2(SYS_DOMAIN_STATUS, domain, (long)&status);
    if (result == 0) {
      return status.code == RECOVERY_PROBE_EXIT_CODE && status.signal == 0;
    }
    if (result != -EAGAIN || syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now >= deadline) {
      return 0;
    }
    unsigned long delay = SCOPE_SHUTDOWN_POLL_NS;
    (void)syscall1(SYS_NANOSLEEP, (long)&delay);
  }
}

static int process_reply_ok(long result, struct moss_ipc_message *response) {
  if (response->capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response->capability);
    return 0;
  }
  return result == 1 && response->rights == 0 && response->payload[0] == MOSS_PROCESS_OK;
}

static long register_supervisor(long root) {
  long self = syscall0(SYS_DOMAIN_SELF);
  if (self <= 0) {
    return 0;
  }
  struct moss_ipc_message request = {.size = 1,
                                     .capability = (unsigned long)self,
                                     .rights =
                                         MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DOMAIN_SIGNAL,
                                     .payload = {MOSS_PROCESS_REGISTER}};
  struct moss_ipc_message response = {0};
  long result = bounded_call(root, &request, &response);
  (void)syscall1(SYS_CAP_CLOSE, self);
  if (result == MOSS_PROCESS_REPLY_VALUE_BYTES && response.payload[0] == MOSS_PROCESS_OK &&
      moss_process_get_u64(response.payload + 1) == MOSS_PROCESS_INIT_ID && response.capability &&
      response.rights == (MOSS_CAP_SEND | MOSS_CAP_DUPLICATE)) {
    return (long)response.capability;
  }
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return 0;
}

static int console_input_sender(long root, long *input) {
  *input = 0;
  struct moss_ipc_message request = {.size = 1, .payload = {MOSS_CONSOLE_INPUT_CAP}};
  struct moss_ipc_message response = {0};
  long result = bounded_call(root, &request, &response);
  if (result == 1 && response.payload[0] == MOSS_CONSOLE_OK && response.capability &&
      response.rights == (MOSS_CAP_SEND | MOSS_CAP_DUPLICATE)) {
    *input = (long)response.capability;
    return 1;
  }
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return 0;
}

static int process_rejects_unscoped_child(long session, long domain) {
  // A leaked parent badge must not register a domain outside this epoch's
  // cleanup scope. The supervisor itself is deliberately unscoped.
  struct moss_ipc_message request = {.size = 1,
                                     .capability = (unsigned long)domain,
                                     .rights =
                                         MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DOMAIN_SIGNAL,
                                     .payload = {MOSS_PROCESS_REGISTER_CHILD}};
  struct moss_ipc_message response = {0};
  long result = bounded_call(session, &request, &response);
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return result == 1 && response.payload[0] == MOSS_PROCESS_BAD_REQUEST && !response.capability && !response.rights;
}

static int stale_process_session_closed(long session) {
  struct moss_ipc_message request = {.size = 1, .payload = {MOSS_PROCESS_STATUS}};
  struct moss_ipc_message response = {0};
  long result = bounded_call(session, &request, &response);
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  // An old badge names its original endpoint; it cannot join a new registry.
  return result == -EPIPE && !response.capability;
}

static int process_child_request(long parent_session, unsigned char operation, unsigned long child_id,
                                 unsigned long domain) {
  struct moss_ipc_message request = {
      .size = MOSS_PROCESS_REPLY_VALUE_BYTES,
      .capability = domain,
      .rights = domain ? MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DOMAIN_SIGNAL : 0,
      .payload = {operation}};
  moss_process_put_u64(request.payload + 1, child_id);
  struct moss_ipc_message response = {0};
  return process_reply_ok(bounded_call(parent_session, &request, &response), &response);
}

static int reap_shell(long parent_session, unsigned long child_id) {
  struct moss_ipc_message request = {.size = MOSS_PROCESS_REPLY_VALUE_BYTES, .payload = {MOSS_PROCESS_WAIT_CHILD}};
  moss_process_put_u64(request.payload + 1, child_id);
  struct moss_ipc_message response = {0};
  long result = bounded_call(parent_session, &request, &response);
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return result == MOSS_PROCESS_REPLY_WAIT_BYTES && response.payload[0] == MOSS_PROCESS_EXITED &&
         moss_process_get_u64(response.payload + 1) == child_id && !response.capability && !response.rights;
}

static int start_endpoint_service(struct Service *service, const char *program, long scope, long namespace_capability,
                                  long pipe_capability, long console_capability, long archive_capability,
                                  unsigned long archive_size) {
  struct moss_ipc_endpoints endpoints = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoints) != 0) {
    return -1;
  }
  long mint = 0;
  long receive = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.receive, MOSS_CAP_RECEIVE | MOSS_CAP_DUPLICATE);
  if (receive <= 0) {
    goto fail;
  }
  // The service owns mint authority. The supervisor retains only an
  // attenuated sender for clients and recovery.
  mint = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.send,
                  MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE | MOSS_CAP_MINT);
  if (mint <= 0) {
    goto fail;
  }
  char receive_arg[32], mint_arg[32], scope_arg[32], namespace_arg[32], pipe_arg[32], console_arg[32], archive_arg[32],
      archive_size_arg[32]; // Decimal 64-bit handles and archive size.
  int receive_size = snprintf(receive_arg, sizeof(receive_arg), "%lu", (unsigned long)receive);
  int mint_size = snprintf(mint_arg, sizeof(mint_arg), "%lu", (unsigned long)mint);
  int scope_size = scope > 0 ? snprintf(scope_arg, sizeof(scope_arg), "%lu", (unsigned long)scope) : 0;
  int namespace_size = namespace_capability > 0
                           ? snprintf(namespace_arg, sizeof(namespace_arg), "%lu", (unsigned long)namespace_capability)
                           : 0;
  int pipe_size = pipe_capability > 0 ? snprintf(pipe_arg, sizeof(pipe_arg), "%lu", (unsigned long)pipe_capability) : 0;
  int console_size =
      console_capability > 0 ? snprintf(console_arg, sizeof(console_arg), "%lu", (unsigned long)console_capability) : 0;
  int archive_arg_size =
      archive_capability > 0 ? snprintf(archive_arg, sizeof(archive_arg), "%lu", (unsigned long)archive_capability) : 0;
  int archive_size_size =
      archive_capability > 0 ? snprintf(archive_size_arg, sizeof(archive_size_arg), "%lu", archive_size) : 0;
  if (receive_size < 0 || (size_t)receive_size >= sizeof(receive_arg) || mint_size < 0 ||
      (size_t)mint_size >= sizeof(mint_arg) || scope_size < 0 || (size_t)scope_size >= sizeof(scope_arg)) {
    goto fail;
  }
  if (namespace_size < 0 || (size_t)namespace_size >= sizeof(namespace_arg) || pipe_size < 0 ||
      (size_t)pipe_size >= sizeof(pipe_arg) || console_size < 0 || (size_t)console_size >= sizeof(console_arg) ||
      (namespace_capability > 0 && scope <= 0) || (pipe_capability > 0 && namespace_capability <= 0) ||
      (console_capability > 0 && pipe_capability <= 0) || archive_arg_size < 0 ||
      (size_t)archive_arg_size >= sizeof(archive_arg) || archive_size_size < 0 ||
      (size_t)archive_size_size >= sizeof(archive_size_arg) ||
      (archive_capability > 0 &&
       (!archive_size || scope > 0 || namespace_capability > 0 || pipe_capability > 0 || console_capability > 0)) ||
      (archive_capability <= 0 && archive_size)) {
    goto fail;
  }

  long domain = 0;
  // Slot three carries either the boot archive or the process scope. The
  // argument checks above keep those service roles mutually exclusive.
  const struct moss_fork_capability handles[] = {
      {(unsigned long)receive, MOSS_CAP_RECEIVE, 0},
      {(unsigned long)mint, MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE | MOSS_CAP_MINT, 0},
      {(unsigned long)(archive_capability > 0 ? archive_capability : scope),
       archive_capability > 0 ? MOSS_CAP_MAP_READ : MOSS_CAP_DOMAIN_SCOPE_INSPECT, 0},
      {(unsigned long)namespace_capability, MOSS_CAP_SEND, 0},
      {(unsigned long)pipe_capability, MOSS_CAP_SEND, 0},
      {(unsigned long)console_capability, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, 0}};
  size_t handle_count = 2 + (archive_capability > 0) + (scope > 0) + (namespace_capability > 0) +
                        (pipe_capability > 0) + (console_capability > 0);
  pid_t child = fork_domain(&domain, handles, handle_count, 0);
  if (child == 0) {
    char *role_arg = NULL;
    char *next_arg = NULL;
    if (archive_capability > 0) {
      role_arg = archive_arg;
      next_arg = archive_size_arg;
    } else if (scope > 0) {
      role_arg = scope_arg;
      if (namespace_capability > 0) {
        next_arg = namespace_arg;
      }
    }
    char *const argv[] = {(char *)program,
                          receive_arg,
                          mint_arg,
                          role_arg,
                          next_arg,
                          pipe_capability > 0 ? pipe_arg : NULL,
                          console_capability > 0 ? console_arg : NULL,
                          NULL};
    execve(program, argv, NULL);
    _exit(127);
  }
  (void)syscall1(SYS_CAP_CLOSE, mint);
  (void)syscall1(SYS_CAP_CLOSE, receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  if (child < 0) {
    stop_child(child, domain);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
    return -1;
  }
  long send = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.send, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  if (send <= 0) {
    stop_child(child, domain);
    return -1;
  }
  service->pid = child;
  service->send = send;
  service->domain = domain;
  return 0;

fail:
  if (mint > 0) {
    (void)syscall1(SYS_CAP_CLOSE, mint);
  }
  if (receive > 0) {
    (void)syscall1(SYS_CAP_CLOSE, receive);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  return -1;
}

static int start_code_service(struct Service *service, long approver) {
  struct moss_ipc_endpoints endpoints = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoints) != 0) {
    return -1;
  }
  char receive_arg[32], approver_arg[32]; // Each holds a decimal 64-bit handle.
  int receive_size = snprintf(receive_arg, sizeof(receive_arg), "%lu", endpoints.receive);
  int approver_size = snprintf(approver_arg, sizeof(approver_arg), "%lu", (unsigned long)approver);
  if (receive_size < 0 || (size_t)receive_size >= sizeof(receive_arg) || approver_size < 0 ||
      (size_t)approver_size >= sizeof(approver_arg)) {
    goto fail;
  }

  // The child receives approval only. Its issuer lifetime cannot erase an
  // approval, and the supervisor alone retains this scope's revoke right.
  const struct moss_fork_capability handles[] = {{endpoints.receive, MOSS_CAP_RECEIVE, 0},
                                                 {(unsigned long)approver, MOSS_CAP_CODE_APPROVE, 0}};
  long domain = 0;
  pid_t child = fork_domain(&domain, handles, sizeof(handles) / sizeof(handles[0]), 0);
  if (child == 0) {
    char *const argv[] = {"code-authority-service", receive_arg, approver_arg, NULL};
    execve("/code-authority-service.elf", argv, NULL);
    _exit(127);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  if (child < 0) {
    stop_child(child, domain);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
    return -1;
  }
  // The loader receives only a selected sender for this code authority epoch.
  long send = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.send, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  if (send <= 0) {
    stop_child(child, domain);
    return -1;
  }
  service->pid = child;
  service->send = send;
  service->domain = domain;
  return 0;

fail:
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  return -1;
}

static long request_code_probe(long send) {
  // Bootstrap probes only the supervisor's own text, never caller-supplied
  // bytes. The private sender is this temporary policy's authorization.
  unsigned long page = (unsigned long)start_code_service & ~(MOSS_MEM_OBJECT_BYTES - 1UL);
  long version = syscall1(SYS_CODE_SNAPSHOT, (long)page);
  if (version <= 0) {
    return -1;
  }
  unsigned long now = 0;
  long approved = -1;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) == 0 && now <= LONG_MAX - CODE_CALL_TIMEOUT_NS) {
    const struct moss_ipc_message request = {
        .size = 1, .capability = (unsigned long)version, .rights = MOSS_CAP_MAP_READ, .payload = {MOSS_CODE_APPROVE}};
    struct moss_ipc_message response = {0};
    long result =
        syscall6(SYS_IPC_CALL, send, (long)&request, (long)&response, (long)(now + CODE_CALL_TIMEOUT_NS), 0, 0);
    if (result == 1 && response.size == 1 && response.payload[0] == MOSS_CODE_OK && response.capability &&
        response.rights == (MOSS_CAP_CODE_EXEC | MOSS_CAP_CODE_IDENTIFY | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE)) {
      approved = (long)response.capability;
    } else if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  (void)syscall1(SYS_CAP_CLOSE, version);
  return approved;
}

static int launch_code_service(struct Service *service, long approver, long *probe, int selftest) {
  if (start_code_service(service, approver) != 0) {
    return -1;
  }
  *probe = 0;
  if (selftest) {
    *probe = request_code_probe(service->send);
    if (*probe <= 0) {
      stop_service(service);
      return -1;
    }
  }
  report_started("code authority service", service->pid);
  return 0;
}

static long call_service(long send, const struct moss_ipc_message *request, struct moss_ipc_message *response) {
  unsigned long now = 0;
  if (syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&now) != 0 || now > LONG_MAX - CODE_CALL_TIMEOUT_NS) {
    return -1;
  }
  return syscall6(SYS_IPC_CALL, send, (long)request, (long)response, (long)(now + CODE_CALL_TIMEOUT_NS), 0, 0);
}

enum LoaderSeed { LOADER_TRUNCATED, LOADER_HARD_FLOAT, LOADER_STACK_GUARD, LOADER_NAMED_PROBE };

static int add_stack_segments(Elf64_Ehdr *header, size_t size, enum LoaderSeed seed) {
  struct moss_domain_layout layout = {0};
  if (syscall1(SYS_DOMAIN_LAYOUT, (long)&layout) != 0 || layout.page_size != MOSS_DOMAIN_PAGE_BYTES ||
      layout.stack_top < layout.stack_size || layout.stack_top - layout.stack_size < 2 * layout.page_size ||
      header->e_phentsize != sizeof(Elf64_Phdr) || header->e_phoff < sizeof(*header) || header->e_phoff > size ||
      header->e_phnum + 2U > (size - header->e_phoff) / sizeof(Elf64_Phdr)) {
    return 0;
  }
  Elf64_Phdr segments[2] = {0};
  unsigned char *padding = (unsigned char *)header + header->e_phoff + header->e_phnum * sizeof(Elf64_Phdr);
  if (memcmp(padding, segments, sizeof(segments)) != 0) {
    return 0;
  }
  // The named snapshot fits both boundaries. One extra BSS byte pushes the negative probe into the guard.
  segments[0] =
      (Elf64_Phdr){.p_type = PT_LOAD, .p_flags = PF_R, .p_memsz = layout.page_size, .p_align = layout.page_size};
  segments[1] = segments[0];
  segments[0].p_vaddr = layout.stack_top - layout.stack_size - 2 * layout.page_size;
  segments[1].p_vaddr = layout.stack_top;
  if (seed == LOADER_STACK_GUARD) {
    ++segments[0].p_memsz;
  }
  memcpy(padding, segments, sizeof(segments));
  header->e_phnum += 2;
  return 1;
}

static int seed_loader_file(long file, const char *name, enum LoaderSeed seed, long *image) {
  const char *source = seed == LOADER_TRUNCATED ? NULL : "loader_probe.elf";
  const int unlisted = seed != LOADER_NAMED_PROBE;
  *image = 0;
  long source_object = 0;
  unsigned long source_length = 0;
  if (source) {
    struct moss_ipc_message lookup = {.size = strlen(source) + 3, .payload = {MOSS_FILE_OPEN}};
    memcpy(lookup.payload + 2, source, strlen(source) + 1);
    struct moss_ipc_message found = {0};
    long opened = call_service(file, &lookup, &found);
    if (opened != 1 || found.size != 1 || found.payload[0] != MOSS_FILE_OK || !found.capability ||
        found.rights != (MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE)) {
      if (found.capability) {
        (void)syscall1(SYS_CAP_CLOSE, (long)found.capability);
      }
      return -1;
    }
    source_object = (long)found.capability;
    struct moss_ipc_message size_request = {.size = 1, .payload = {MOSS_FILE_SIZE}};
    struct moss_ipc_message size_reply = {0};
    long measured = call_service(source_object, &size_request, &size_reply);
    uint64_t length = measured == MOSS_FILE_SIZE_REPLY_BYTES ? moss_file_get_u64(size_reply.payload + 1) : 0;
    if (size_reply.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)size_reply.capability);
    }
    if (measured != MOSS_FILE_SIZE_REPLY_BYTES || size_reply.size != MOSS_FILE_SIZE_REPLY_BYTES ||
        size_reply.payload[0] != MOSS_FILE_OK || size_reply.capability || size_reply.rights || !length ||
        length > MOSS_FILE_CONTENT_BUDGET_BYTES) {
      (void)syscall1(SYS_CAP_CLOSE, source_object);
      return -1;
    }
    source_length = (unsigned long)length;
  }
  struct moss_ipc_message request = {
      .size = strlen(name) + 3,
      .payload = {MOSS_FILE_OPEN, MOSS_FILE_OPEN_CREATE | (unlisted ? MOSS_FILE_OPEN_UNLISTED : 0)}};
  memcpy(request.payload + 2, name, strlen(name) + 1);
  struct moss_ipc_message response = {0};
  long sent = call_service(file, &request, &response);
  if (sent != 1 || response.size != 1 || response.payload[0] != MOSS_FILE_OK || !response.capability ||
      response.rights != (MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE)) {
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
    if (source_object > 0) {
      (void)syscall1(SYS_CAP_CLOSE, source_object);
    }
    return -1;
  }
  long object = (long)response.capability;
  // Reserve the known immutable seed length once: per-page realloc would
  // repeatedly copy the growing libc image during each service recovery.
  if (source) {
    request = (struct moss_ipc_message){.size = MOSS_FILE_RESIZE_HEADER_BYTES, .payload = {MOSS_FILE_RESIZE}};
    moss_file_put_u64(request.payload + 1, source_length);
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
    if (sent != 1 || response.size != 1 || response.payload[0] != MOSS_FILE_OK || response.capability ||
        response.rights) {
      (void)syscall1(SYS_CAP_CLOSE, object);
      (void)syscall1(SYS_CAP_CLOSE, source_object);
      return -1;
    }
  }
  long memory = syscall1(SYS_MEM_CREATE, MOSS_MEM_OBJECT_BYTES);
  long mapped = memory > 0 ? syscall2(SYS_MEM_MAP, memory, MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE) : -1;
  int valid = mapped > 0;
  size_t offset = 0;
  while (valid) {
    unsigned int count;
    if (source) {
      request = (struct moss_ipc_message){.size = MOSS_FILE_IO_HEADER_BYTES,
                                          .capability = (unsigned long)memory,
                                          .rights = MOSS_CAP_MAP_WRITE,
                                          .payload = {MOSS_FILE_READ}};
      moss_file_put_u64(request.payload + 1, offset);
      moss_file_put_u16(request.payload + 9, MOSS_MEM_OBJECT_BYTES);
      response = (struct moss_ipc_message){0};
      sent = call_service(source_object, &request, &response);
      count = sent == MOSS_FILE_IO_REPLY_BYTES && response.payload[0] == MOSS_FILE_OK && !response.capability &&
                      !response.rights
                  ? moss_file_get_u16(response.payload + 1)
                  : MOSS_MEM_OBJECT_BYTES + 1;
      if (response.capability) {
        (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
      }
    } else {
      memcpy((void *)mapped, "BAD", 3);
      count = offset ? 0 : 3;
    }
    if (count > MOSS_MEM_OBJECT_BYTES || count > MOSS_FILE_CONTENT_BUDGET_BYTES - offset) {
      valid = 0;
      break;
    }
    if (!offset && source) {
      if (count < sizeof(Elf64_Ehdr)) {
        valid = 0;
        break;
      }
      Elf64_Ehdr *header = (Elf64_Ehdr *)mapped;
      if (seed == LOADER_HARD_FLOAT) {
        header->e_flags |= 0x4U; // EF_RISCV_FLOAT_ABI_DOUBLE, preserving RVC.
      } else if (!add_stack_segments(header, count, seed)) {
        valid = 0;
        break;
      }
    }
    if (!count) {
      break;
    }
    request = (struct moss_ipc_message){.size = MOSS_FILE_IO_HEADER_BYTES,
                                        .capability = (unsigned long)memory,
                                        .rights = MOSS_CAP_MAP_READ,
                                        .payload = {MOSS_FILE_WRITE}};
    moss_file_put_u64(request.payload + 1, offset);
    moss_file_put_u16(request.payload + 9, count);
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
    if (sent != MOSS_FILE_IO_REPLY_BYTES || response.payload[0] != MOSS_FILE_OK || response.capability ||
        response.rights || moss_file_get_u16(response.payload + 1) != count) {
      valid = 0;
      break;
    }
    offset += (size_t)count;
  }
  if (source && offset != source_length) {
    valid = 0;
  }
  if (valid && offset && unlisted) {
    // A root sender can create an unlisted object, but must not be able to
    // recover its authority by a later name lookup.
    request = (struct moss_ipc_message){.size = strlen(name) + 3, .payload = {MOSS_FILE_OPEN}};
    memcpy(request.payload + 2, name, strlen(name) + 1);
    response = (struct moss_ipc_message){0};
    sent = call_service(file, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_NO_ENTRY && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid && offset && unlisted) {
    request = (struct moss_ipc_message){.size = 1, .payload = {MOSS_FILE_SEAL}};
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_OK && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid && offset && unlisted) {
    // Deliberately try to corrupt the sealed ELF while we still own a sender
    // and mapped page. A bad WRITE implementation makes startup fail here.
    memcpy((void *)mapped, "BAD", 3);
    request = (struct moss_ipc_message){.size = MOSS_FILE_IO_HEADER_BYTES,
                                        .capability = (unsigned long)memory,
                                        .rights = MOSS_CAP_MAP_READ,
                                        .payload = {MOSS_FILE_WRITE}};
    moss_file_put_u64(request.payload + 1, 0);
    moss_file_put_u16(request.payload + 9, 3);
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_BAD_REQUEST && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid && offset && unlisted) {
    request = (struct moss_ipc_message){.size = MOSS_FILE_IO_HEADER_BYTES,
                                        .capability = (unsigned long)memory,
                                        .rights = MOSS_CAP_MAP_READ,
                                        .payload = {MOSS_FILE_APPEND}};
    moss_file_put_u64(request.payload + 1, 0);
    moss_file_put_u16(request.payload + 9, 3);
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_BAD_REQUEST && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid && offset && unlisted) {
    request = (struct moss_ipc_message){.size = MOSS_FILE_RESIZE_HEADER_BYTES, .payload = {MOSS_FILE_RESIZE}};
    moss_file_put_u64(request.payload + 1, 0);
    response = (struct moss_ipc_message){0};
    sent = call_service(object, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_BAD_REQUEST && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (mapped > 0 && syscall2(SYS_MUNMAP, mapped, MOSS_MEM_OBJECT_BYTES) != 0) {
    _exit(1); // Init cannot safely retry with an accumulating leaked mapping.
  }
  if (memory > 0) {
    (void)syscall1(SYS_CAP_CLOSE, memory);
  }
  if (source_object > 0) {
    (void)syscall1(SYS_CAP_CLOSE, source_object);
  }
  if (!valid || !offset) {
    (void)syscall1(SYS_CAP_CLOSE, object);
    return -1;
  }
  *image = object;
  return 0;
}

static int start_loader_service(const struct Service *code, long factory, long scope, struct Service *service) {
  struct moss_ipc_endpoints endpoints = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoints) != 0) {
    return -1;
  }
  char receive_arg[32], code_arg[32], factory_arg[32];
  int sizes[] = {snprintf(receive_arg, sizeof(receive_arg), "%lu", endpoints.receive),
                 snprintf(code_arg, sizeof(code_arg), "%lu", (unsigned long)code->send),
                 snprintf(factory_arg, sizeof(factory_arg), "%lu", (unsigned long)factory)};
  if (sizes[0] < 0 || (size_t)sizes[0] >= sizeof(receive_arg) || sizes[1] < 0 || (size_t)sizes[1] >= sizeof(code_arg) ||
      sizes[2] < 0 || (size_t)sizes[2] >= sizeof(factory_arg)) {
    goto fail;
  }
  // This child accepts explicitly transferred file objects, requests code
  // approval and spawns domains; it cannot discover unrelated files or mint.
  const struct moss_fork_capability handles[] = {{endpoints.receive, MOSS_CAP_RECEIVE, 0},
                                                 {(unsigned long)code->send, MOSS_CAP_SEND, 0},
                                                 {(unsigned long)factory, MOSS_CAP_DOMAIN_SPAWN, 0}};
  long domain = 0;
  pid_t child = fork_domain(&domain, handles, sizeof(handles) / sizeof(handles[0]), scope);
  if (child == 0) {
    char *const argv[] = {"loader-service", receive_arg, code_arg, factory_arg, NULL};
    execve("/loader-service.elf", argv, NULL);
    _exit(127);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  if (child < 0) {
    stop_child(child, domain);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
    return -1;
  }
  long send = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.send, MOSS_CAP_SEND);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  if (send <= 0) {
    stop_child(child, domain);
    return -1;
  }
  *service = (struct Service){.pid = child, .send = send, .domain = domain};
  return 0;
fail:
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  return -1;
}

static int request_loader(long send, long image, const char *program, unsigned char expected, long *domain) {
  struct moss_ipc_message request = {.size = MOSS_LOADER_RUN_HEADER_BYTES,
                                     .capability = (unsigned long)image,
                                     .rights = MOSS_CAP_SEND,
                                     .payload = {MOSS_LOADER_RUN, 2, 1}};
  const char *const strings[] = {program, "from-supervisor", "MOSS_LOADER=ready"};
  for (size_t index = 0; index < sizeof(strings) / sizeof(strings[0]); ++index) {
    size_t length = strlen(strings[index]) + 1;
    if (length > sizeof(request.payload) - request.size) {
      return -1;
    }
    memcpy(request.payload + request.size, strings[index], length);
    request.size += length;
  }
  struct moss_ipc_message response = {0};
  long sent = call_service(send, &request, &response);
  if (sent == 1 && response.size == 1 && response.payload[0] == expected &&
      ((expected == MOSS_LOADER_OK && response.capability &&
        response.rights == (MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DOMAIN_SIGNAL |
                            MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE)) ||
       (expected != MOSS_LOADER_OK && !response.capability && !response.rights))) {
    *domain = (long)response.capability;
    return 0;
  }
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  return -1;
}

static int run_loader_probe(long send, long image, const char *program, int expected_exit) {
  long domain = 0;
  if (request_loader(send, image, program, MOSS_LOADER_OK, &domain) != 0) {
    return -1;
  }
  long waited;
  do {
    waited = syscall1(SYS_DOMAIN_WAIT, domain);
  } while (waited == -EINTR);
  struct moss_domain_exit status = {0};
  int valid = waited == 0 && syscall2(SYS_DOMAIN_STATUS, domain, (long)&status) == 0 && status.code == expected_exit &&
              status.signal == 0;
  if (!valid) {
    (void)syscall1(SYS_DOMAIN_TERMINATE, domain);
    (void)syscall1(SYS_DOMAIN_WAIT, domain);
  }
  (void)syscall1(SYS_CAP_CLOSE, domain);
  return valid ? 0 : -1;
}

static int write_file_prefix(long file, const unsigned char *bytes, unsigned int count, unsigned char expected) {
  long memory = syscall1(SYS_MEM_CREATE, MOSS_MEM_OBJECT_BYTES);
  if (memory <= 0) {
    return -1;
  }
  long mapped = syscall2(SYS_MEM_MAP, memory, MOSS_CAP_MAP_READ | MOSS_CAP_MAP_WRITE);
  if (mapped <= 0) {
    (void)syscall1(SYS_CAP_CLOSE, memory);
    return -1;
  }
  memcpy((void *)mapped, bytes, count);
  struct moss_ipc_message request = {.size = MOSS_FILE_IO_HEADER_BYTES,
                                     .capability = (unsigned long)memory,
                                     .rights = MOSS_CAP_MAP_READ,
                                     .payload = {MOSS_FILE_WRITE}};
  moss_file_put_u64(request.payload + 1, 0);
  moss_file_put_u16(request.payload + 9, count);
  struct moss_ipc_message response = {0};
  long sent = call_service(file, &request, &response);
  int valid = sent == (expected == MOSS_FILE_OK ? MOSS_FILE_IO_REPLY_BYTES : 1) &&
              response.size == (expected == MOSS_FILE_OK ? MOSS_FILE_IO_REPLY_BYTES : 1) &&
              response.payload[0] == expected && !response.capability && !response.rights &&
              (expected != MOSS_FILE_OK || moss_file_get_u16(response.payload + 1) == count);
  if (response.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
  }
  if (syscall2(SYS_MUNMAP, mapped, MOSS_MEM_OBJECT_BYTES) != 0) {
    _exit(1); // Init cannot safely retry with an accumulating leaked mapping.
  }
  (void)syscall1(SYS_CAP_CLOSE, memory);
  return valid ? 0 : -1;
}

static long snapshot_named_file(long file_root, const char *name) {
  size_t name_size = strlen(name) + 1;
  // SNAPSHOT carries an opcode and a zero reserved byte before the NUL-terminated name.
  struct moss_ipc_message request = {.size = name_size + 2, .payload = {MOSS_FILE_SNAPSHOT, 0}};
  if (name_size > sizeof(request.payload) - 2) {
    return 0;
  }
  memcpy(request.payload + 2, name, name_size);
  struct moss_ipc_message response = {0};
  long sent = call_service(file_root, &request, &response);
  long snapshot = (long)response.capability;
  if (sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_OK && snapshot > 0 &&
      response.rights == (MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE)) {
    return snapshot;
  }
  if (snapshot > 0) {
    (void)syscall1(SYS_CAP_CLOSE, snapshot);
  }
  return 0;
}

static int prepare_named_snapshot(long file_root, struct LoaderImages *images) {
  static const char name[] = "loader-named-probe";
  struct moss_ipc_message request = {.size = sizeof(name) + 2, .payload = {MOSS_FILE_OPEN}};
  memcpy(request.payload + 2, name, sizeof(name));
  struct moss_ipc_message response = {0};
  long sent = call_service(file_root, &request, &response);
  long named = (long)response.capability;
  int valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_OK && named > 0 &&
              response.rights == (MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE);
  long snapshot = 0;
  if (valid) {
    request = (struct moss_ipc_message){.size = 1, .payload = {MOSS_FILE_SNAPSHOT}};
    response = (struct moss_ipc_message){0};
    sent = call_service(named, &request, &response);
    valid = sent == 1 && response.size == 1 && response.payload[0] == MOSS_FILE_BAD_REQUEST && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid) {
    snapshot = snapshot_named_file(file_root, name);
    valid = snapshot > 0;
  }
  if (valid) {
    // ponytail: keep one clone per File Service incarnation until object
    // release exists; a clone per Loader restart would exhaust 16 slots.
    (void)syscall1(SYS_CAP_CLOSE, images->named_source);
    images->named_source = named;
    images->named_snapshot = snapshot;
    return 0;
  }
  if (snapshot > 0) {
    (void)syscall1(SYS_CAP_CLOSE, snapshot);
  }
  if (named > 0) {
    (void)syscall1(SYS_CAP_CLOSE, named);
  }
  return -1;
}

static int verify_named_snapshot(long named, long snapshot, long loader) {
  static const unsigned char bad_magic[] = {'B', 'A', 'D', '!'};
  static const unsigned char elf_magic[] = {0x7f, 'E', 'L', 'F'};
  int sealed = write_file_prefix(snapshot, bad_magic, sizeof(bad_magic), MOSS_FILE_BAD_REQUEST) == 0;
  int changed = sealed && write_file_prefix(named, bad_magic, sizeof(bad_magic), MOSS_FILE_OK) == 0;
  // The probe validates argv[0] as part of the Loader startup ABI.
  int ran = changed && run_loader_probe(loader, snapshot, "loader-probe", MOSS_LOADER_PROBE_EXIT_CODE) == 0;
  // The named source stays writable for later opens and Loader restarts.
  int restored = !changed || write_file_prefix(named, elf_magic, sizeof(elf_magic), MOSS_FILE_OK) == 0;
  return sealed && changed && ran && restored ? 0 : -1;
}

static int launch_loader_service(const struct Service *code, const struct LoaderImages *images, long file_root,
                                 long factory, struct Service *loader, int selftest) {
  if (start_loader_service(code, factory, 0, loader) != 0) {
    return -1;
  }
  if (!selftest) {
    report_started("loader service", loader->pid);
    return 0;
  }
  struct moss_ipc_message open = {.size = sizeof("scratch") + 2, .payload = {MOSS_FILE_OPEN}};
  memcpy(open.payload + 2, "scratch", sizeof("scratch"));
  struct moss_ipc_message opened = {0};
  long result = call_service(file_root, &open, &opened);
  long named = (long)opened.capability;
  int named_valid = result == 1 && opened.size == 1 && opened.payload[0] == MOSS_FILE_OK && named > 0 &&
                    opened.rights == (MOSS_CAP_SEND | MOSS_CAP_TRANSFER | MOSS_CAP_DUPLICATE);
  long domain = 0;
  // A public file is readable, but its readers must not be able to seal it.
  // This request checks that Loader rejects it before reading any content.
  named_valid = named_valid && request_loader(loader->send, named, "loader-named", MOSS_LOADER_NO_IMAGE, &domain) == 0;
  if (named > 0) {
    (void)syscall1(SYS_CAP_CLOSE, named);
  }
  struct moss_ipc_message malformed = {.size = MOSS_LOADER_RUN_HEADER_BYTES,
                                       .capability = (unsigned long)images->probe,
                                       .rights = MOSS_CAP_SEND,
                                       .payload = {MOSS_LOADER_RUN, 1, 0}};
  struct moss_ipc_message rejected = {0};
  long sent = call_service(loader->send, &malformed, &rejected);
  int valid = named_valid && sent == 1 && rejected.size == 1 && rejected.payload[0] == MOSS_LOADER_BAD_REQUEST &&
              !rejected.capability && !rejected.rights;
  if (rejected.capability) {
    (void)syscall1(SYS_CAP_CLOSE, (long)rejected.capability);
  }
#if defined(__riscv)
  valid =
      valid && request_loader(loader->send, images->hard_float, "loader-probe", MOSS_LOADER_BAD_IMAGE, &domain) == 0;
#endif
  valid =
      valid && request_loader(loader->send, images->bad, "loader-bad", MOSS_LOADER_BAD_IMAGE, &domain) == 0 &&
      request_loader(loader->send, images->stack_guard, "loader-probe", MOSS_LOADER_BAD_IMAGE, &domain) == 0 &&
      run_loader_probe(loader->send, images->probe, "loader-probe", MOSS_LOADER_PROBE_EXIT_CODE) == 0 &&
      run_loader_probe(loader->send, images->libc_probe, "loader-libc-probe", MOSS_LOADER_LIBC_PROBE_EXIT_CODE) == 0 &&
      verify_named_snapshot(images->named_source, images->named_snapshot, loader->send) == 0;
  if (!valid) {
    stop_service(loader);
    return -1;
  }
  report_started("loader service", loader->pid);
  return 0;
}

static int verify_loader_process_bridge(const struct Service *code, long factory, long image, long parent_session,
                                        long scope) {
  // The compatibility registry accepts children only inside its recovery
  // scope. A scoped Loader also places the domain it spawns in that scope.
  struct Service scoped_loader = {0};
  if (start_loader_service(code, factory, scope, &scoped_loader) != 0) {
    return -1;
  }
  long domain = 0;
  long session = 0;
  uint64_t identity = 0;
  int valid = request_loader(scoped_loader.send, image, "loader-probe", MOSS_LOADER_OK, &domain) == 0;
  struct moss_ipc_message request = {0}, response = {0};
  long received = 0;
  if (valid) {
    request =
        (struct moss_ipc_message){.size = 1,
                                  .capability = (unsigned long)domain,
                                  .rights = MOSS_CAP_DOMAIN_OBSERVE | MOSS_CAP_DOMAIN_INSPECT | MOSS_CAP_DOMAIN_SIGNAL,
                                  .payload = {MOSS_PROCESS_REGISTER_CHILD}};
    received = call_service(parent_session, &request, &response);
    identity = received == MOSS_PROCESS_REPLY_VALUE_BYTES ? moss_process_get_u64(response.payload + 1) : 0;
    valid = received == MOSS_PROCESS_REPLY_VALUE_BYTES && response.size == MOSS_PROCESS_REPLY_VALUE_BYTES &&
            response.payload[0] == MOSS_PROCESS_OK && response.capability && identity > MOSS_PROCESS_INIT_ID &&
            response.rights == (MOSS_CAP_SEND | MOSS_CAP_DUPLICATE);
    if (valid) {
      session = (long)response.capability;
    } else if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid) {
    request = (struct moss_ipc_message){.size = 1, .payload = {MOSS_PROCESS_IDENTITY}};
    response = (struct moss_ipc_message){0};
    received = call_service(session, &request, &response);
    valid = received == MOSS_PROCESS_REPLY_IDENTITY_BYTES && response.size == MOSS_PROCESS_REPLY_IDENTITY_BYTES &&
            response.payload[0] == MOSS_PROCESS_OK && moss_process_get_u64(response.payload + 1) == identity &&
            moss_process_get_u64(response.payload + 9) == MOSS_PROCESS_INIT_ID && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid) {
    long waited;
    do {
      waited = syscall1(SYS_DOMAIN_WAIT, domain);
    } while (waited == -EINTR);
    valid = waited == 0;
  }
  if (valid) {
    request.payload[0] = MOSS_PROCESS_STATUS;
    response = (struct moss_ipc_message){0};
    received = call_service(session, &request, &response);
    valid = received == MOSS_PROCESS_REPLY_VALUE_BYTES && response.size == MOSS_PROCESS_REPLY_VALUE_BYTES &&
            response.payload[0] == MOSS_PROCESS_EXITED &&
            moss_process_get_u64(response.payload + 1) == MOSS_LOADER_PROBE_EXIT_CODE && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (valid) {
    request = (struct moss_ipc_message){.size = MOSS_PROCESS_REPLY_VALUE_BYTES, .payload = {MOSS_PROCESS_WAIT_CHILD}};
    moss_process_put_u64(request.payload + 1, identity);
    response = (struct moss_ipc_message){0};
    received = call_service(parent_session, &request, &response);
    valid = received == MOSS_PROCESS_REPLY_WAIT_BYTES && response.size == MOSS_PROCESS_REPLY_WAIT_BYTES &&
            response.payload[0] == MOSS_PROCESS_EXITED && moss_process_get_u64(response.payload + 1) == identity &&
            moss_process_get_u64(response.payload + 9) == MOSS_LOADER_PROBE_EXIT_CODE && !response.capability &&
            !response.rights;
    if (response.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)response.capability);
    }
  }
  if (session > 0) {
    (void)syscall1(SYS_CAP_CLOSE, session);
  }
  if (domain > 0) {
    if (!valid) {
      (void)syscall1(SYS_DOMAIN_TERMINATE, domain);
      (void)syscall1(SYS_DOMAIN_WAIT, domain);
    }
    (void)syscall1(SYS_CAP_CLOSE, domain);
  }
  stop_service(&scoped_loader);
  if (valid) {
    report(STDOUT_FILENO, "moss-init: loader process bridge ready\n");
  }
  return valid ? 0 : -1;
}

static int start_namespace_service(const struct Service *file, struct Service *service) {
  struct moss_ipc_endpoints endpoints = {0};
  if (syscall1(SYS_IPC_CREATE, (long)&endpoints) != 0) {
    return -1;
  }
  long receive = 0;
  // Selecting a child capability needs DUPLICATE. The namespace can ask the file
  // service to open an object, but cannot mint or transfer this root sender.
  long file_cap = syscall2(SYS_CAP_DUPLICATE, file->send, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE);
  if (file_cap <= 0) {
    goto fail;
  }
  receive = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.receive, MOSS_CAP_RECEIVE | MOSS_CAP_DUPLICATE);
  if (receive <= 0) {
    goto fail;
  }
  char receive_arg[32], file_arg[32]; // Each holds a decimal 64-bit handle.
  int receive_size = snprintf(receive_arg, sizeof(receive_arg), "%lu", (unsigned long)receive);
  int file_size = snprintf(file_arg, sizeof(file_arg), "%lu", (unsigned long)file_cap);
  if (receive_size < 0 || (size_t)receive_size >= sizeof(receive_arg) || file_size < 0 ||
      (size_t)file_size >= sizeof(file_arg)) {
    goto fail;
  }

  // The selected child handles keep their numbers for argv. The parent closes
  // its temporary file handle before it creates a shell.
  long domain = 0;
  const struct moss_fork_capability handles[] = {{(unsigned long)receive, MOSS_CAP_RECEIVE, 0},
                                                 {(unsigned long)file_cap, MOSS_CAP_SEND, 0}};
  pid_t child = fork_domain(&domain, handles, sizeof(handles) / sizeof(handles[0]), 0);
  if (child == 0) {
    char *const argv[] = {"namespace-service", receive_arg, file_arg, NULL};
    execve("/namespace-service.elf", argv, NULL);
    _exit(127);
  }
  (void)syscall1(SYS_CAP_CLOSE, file_cap);
  (void)syscall1(SYS_CAP_CLOSE, receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  if (child < 0) {
    stop_child(child, domain);
    (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
    return -1;
  }

  long send = syscall2(SYS_CAP_DUPLICATE, (long)endpoints.send, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  if (send <= 0) {
    if (send > 0) {
      (void)syscall1(SYS_CAP_CLOSE, send);
    }
    stop_child(child, domain);
    return -1;
  }
  service->pid = child;
  service->send = send;
  service->domain = domain;
  return 0;

fail:
  if (file_cap > 0) {
    (void)syscall1(SYS_CAP_CLOSE, file_cap);
  }
  if (receive > 0) {
    (void)syscall1(SYS_CAP_CLOSE, receive);
  }
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.receive);
  (void)syscall1(SYS_CAP_CLOSE, (long)endpoints.send);
  return -1;
}

static pid_t start_shell(long namespace_capability, long process_capability, long pipe_capability,
                         long console_input_capability, long parent_session, long scope, long file_domain,
                         long namespace_domain, long process_domain, long pipe_domain, long console_domain,
                         long code_domain, long loader_domain, long supervisor_domain, long *domain,
                         unsigned long *shell_id, long *delegated_session) {
  *domain = 0;
  *shell_id = 0;
  *delegated_session = 0;
  if (namespace_capability <= 0 || process_capability <= 0 || pipe_capability <= 0 || console_input_capability <= 0 ||
      parent_session <= 0 || scope <= 0 || file_domain <= 0 || namespace_domain <= 0 || process_domain <= 0 ||
      pipe_domain <= 0 || console_domain <= 0 || supervisor_domain <= 0 || (code_domain <= 0) != (loader_domain <= 0)) {
    return -1;
  }
  char namespace_env[64]; // Environment key plus decimal 64-bit handle.
  char process_env[64], pipe_env[64], console_input_env[64], file_domain_env[64], namespace_domain_env[64],
      process_domain_env[64], pipe_domain_env[64], console_domain_env[64], code_domain_env[64], loader_domain_env[64],
      supervisor_domain_env[64];
  int size =
      snprintf(namespace_env, sizeof(namespace_env), "MOSS_NAMESPACE_CAP=%lu", (unsigned long)namespace_capability);
  if (size < 0 || (size_t)size >= sizeof(namespace_env)) {
    return -1;
  }
  size = snprintf(process_env, sizeof(process_env), "MOSS_PROCESS_CAP=%lu", (unsigned long)process_capability);
  if (size < 0 || (size_t)size >= sizeof(process_env)) {
    return -1;
  }
  size = snprintf(pipe_env, sizeof(pipe_env), "MOSS_PIPE_CAP=%lu", (unsigned long)pipe_capability);
  if (size < 0 || (size_t)size >= sizeof(pipe_env)) {
    return -1;
  }
  size = snprintf(console_input_env, sizeof(console_input_env), "MOSS_CONSOLE_INPUT_CAP=%lu",
                  (unsigned long)console_input_capability);
  if (size < 0 || (size_t)size >= sizeof(console_input_env)) {
    return -1;
  }
  size = snprintf(file_domain_env, sizeof(file_domain_env), "MOSS_FILE_DOMAIN_CAP=%lu", (unsigned long)file_domain);
  if (size < 0 || (size_t)size >= sizeof(file_domain_env)) {
    return -1;
  }
  size = snprintf(namespace_domain_env, sizeof(namespace_domain_env), "MOSS_NAMESPACE_DOMAIN_CAP=%lu",
                  (unsigned long)namespace_domain);
  if (size < 0 || (size_t)size >= sizeof(namespace_domain_env)) {
    return -1;
  }
  size = snprintf(process_domain_env, sizeof(process_domain_env), "MOSS_PROCESS_DOMAIN_CAP=%lu",
                  (unsigned long)process_domain);
  if (size < 0 || (size_t)size >= sizeof(process_domain_env)) {
    return -1;
  }
  size = snprintf(pipe_domain_env, sizeof(pipe_domain_env), "MOSS_PIPE_DOMAIN_CAP=%lu", (unsigned long)pipe_domain);
  if (size < 0 || (size_t)size >= sizeof(pipe_domain_env)) {
    return -1;
  }
  size = snprintf(console_domain_env, sizeof(console_domain_env), "MOSS_CONSOLE_DOMAIN_CAP=%lu",
                  (unsigned long)console_domain);
  if (size < 0 || (size_t)size >= sizeof(console_domain_env)) {
    return -1;
  }
  size = snprintf(code_domain_env, sizeof(code_domain_env), "MOSS_CODE_DOMAIN_CAP=%lu", (unsigned long)code_domain);
  if (size < 0 || (size_t)size >= sizeof(code_domain_env)) {
    return -1;
  }
  size = snprintf(loader_domain_env, sizeof(loader_domain_env), "MOSS_LOADER_DOMAIN_CAP=%lu",
                  (unsigned long)loader_domain);
  if (size < 0 || (size_t)size >= sizeof(loader_domain_env)) {
    return -1;
  }
  size = snprintf(supervisor_domain_env, sizeof(supervisor_domain_env), "MOSS_SUPERVISOR_DOMAIN_CAP=%lu",
                  (unsigned long)supervisor_domain);
  if (size < 0 || (size_t)size >= sizeof(supervisor_domain_env)) {
    return -1;
  }
  struct moss_ipc_message prepare = {.size = 1, .payload = {MOSS_PROCESS_PREPARE_CHILD}};
  struct moss_ipc_message reservation = {0};
  long prepared = bounded_call(parent_session, &prepare, &reservation);
  if (prepared != MOSS_PROCESS_REPLY_VALUE_BYTES || reservation.payload[0] != MOSS_PROCESS_OK ||
      !reservation.capability || reservation.rights != (MOSS_CAP_SEND | MOSS_CAP_DUPLICATE)) {
    if (reservation.capability) {
      (void)syscall1(SYS_CAP_CLOSE, (long)reservation.capability);
    }
    return -1;
  }
  unsigned long child_id = moss_process_get_u64(reservation.payload + 1);
  long child_session = (long)reservation.capability;
  if (!child_id) {
    (void)syscall1(SYS_CAP_CLOSE, child_session);
    return -1;
  }
  // The privileged management shell receives attenuated domain-control rights.
  // Commands need INHERIT because ash forks before executing them; stable
  // handle numbers let their environment refer to the same local authority.
  // The pipe root is inherited only for the privileged direct-service probe;
  // managed descriptors use the Process Service session.
  const struct moss_fork_capability handles[] = {
      {(unsigned long)namespace_capability, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)process_capability, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)pipe_capability, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)console_input_capability, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)file_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)namespace_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)process_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)pipe_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)console_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)supervisor_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DOMAIN_SIGNAL | MOSS_CAP_DUPLICATE,
       MOSS_FORK_CAP_INHERIT},
      {(unsigned long)child_session, MOSS_CAP_SEND | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)code_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT},
      {(unsigned long)loader_domain, MOSS_CAP_DOMAIN_TERMINATE | MOSS_CAP_DUPLICATE, MOSS_FORK_CAP_INHERIT}};
  // The first normal shell precedes Code Authority and Loader. Their two
  // trailing management handles can be omitted without shifting the others.
  size_t handle_count = sizeof(handles) / sizeof(handles[0]) - (code_domain <= 0 ? 2 : 0);
  pid_t child = fork_domain(domain, handles, handle_count, scope);
  if (child == 0) {
    char *const argv[] = {"ash", "-i", NULL};
    char *const env[] = {"PATH=/",
                         "HOME=/",
                         "TERM=dumb",
                         "PS1=moss$ ",
                         "PS2=> ",
                         namespace_env,
                         process_env,
                         pipe_env,
                         console_input_env,
                         file_domain_env,
                         namespace_domain_env,
                         process_domain_env,
                         pipe_domain_env,
                         console_domain_env,
                         supervisor_domain_env,
                         code_domain > 0 ? code_domain_env : NULL,
                         loader_domain > 0 ? loader_domain_env : NULL,
                         NULL};
    long self = syscall0(SYS_DOMAIN_SELF);
    int attached = self > 0 && process_child_request(child_session, MOSS_PROCESS_ATTACH_CHILD, child_id, self);
    if (self > 0) {
      (void)syscall1(SYS_CAP_CLOSE, self);
    }
    if (!attached) {
      _exit(127);
    }
    (void)syscall6(SYS_EXECVE_CAP, (long)"/busybox.elf", (long)argv, (long)env, child_session, 0, 0);
    _exit(127);
  }
  int attached = child > 0 && *domain > 0 &&
                 process_child_request(parent_session, MOSS_PROCESS_ATTACH_CHILD, child_id, (unsigned long)*domain);
  if (!attached) {
    stop_child(child, *domain);
    *domain = 0;
    (void)process_child_request(parent_session, MOSS_PROCESS_CANCEL_CHILD, child_id, 0);
    child = -1;
  } else {
    *shell_id = child_id;
  }
  if (child > 0) {
    // Retain the session actually delegated to the shell so recovery can
    // verify that its old endpoint cannot reach the replacement service.
    *delegated_session = child_session;
  } else {
    (void)syscall1(SYS_CAP_CLOSE, child_session);
  }
  return child;
}

static enum ServiceLoss wait_to_retry_late_service(const struct Service *file, const struct Service *namespace,
                                                   const struct Service *process, const struct Service *pipe,
                                                   const struct Service *console, long shell_domain) {
  // WAIT_ANY cannot include the absent Code/Loader handles or time out. Poll
  // these six running domains before and after the one-second retry delay.
  const struct {
    long domain;
    enum ServiceLoss loss;
    const char *message;
  } observed[] = {{file->domain, FILE_LOST, "moss-init: file service died\n"},
                  {namespace->domain, NAMESPACE_LOST, "moss-init: namespace service died\n"},
                  {process->domain, PROCESS_LOST, "moss-init: process service died\n"},
                  {pipe->domain, PIPE_LOST, "moss-init: pipe service died\n"},
                  {console->domain, CONSOLE_LOST, "moss-init: console service died\n"},
                  {shell_domain, PROCESS_LOST, "moss-init: shell died during service launch\n"}};
  for (int check = 0; check < 2; ++check) {
    for (size_t i = 0; i < sizeof(observed) / sizeof(observed[0]); ++i) {
      struct moss_domain_exit status = {0};
      long result = syscall2(SYS_DOMAIN_STATUS, observed[i].domain, (long)&status);
      if (result == 0) {
        report(STDOUT_FILENO, observed[i].message);
        return observed[i].loss;
      }
      if (result != -EAGAIN) {
        report(STDERR_FILENO, "moss-init: domain status failed during service launch\n");
        return SUPERVISOR_FAILURE;
      }
    }
    if (check == 0 && restart_delay() != 0) {
      return SUPERVISOR_FAILURE;
    }
  }
  return NO_SERVICE_LOSS;
}

static enum ServiceLoss supervise(struct Service *file, struct Service *namespace, struct Service *process,
                                  struct Service *pipe, struct Service *console, struct Service *code,
                                  struct Service *loader, long console_input, long process_session, long scope,
                                  long approver, long revoker, long *code_probe, long factory,
                                  const struct LoaderImages *images, int selftest, int shell_has_service_handles,
                                  long supervisor_domain, pid_t *shell, long *shell_domain, unsigned long *shell_id,
                                  long *shell_session, struct PendingProbe *pending_probe) {
  for (;;) {
    if (pending_probe_requested) {
      pending_probe_requested = 0;
      if (pending_probe->domain || start_pending_probe(process_session, console->send, pending_probe) != 0) {
        report(STDERR_FILENO, "moss-init: pending process call did not reach console service\n");
        return SUPERVISOR_FAILURE;
      }
      report(STDOUT_FILENO, "moss-init: pending process call armed\n");
    }
    // Branch indices below must follow this domain order.
    const unsigned long domains[] = {(unsigned long)file->domain,    (unsigned long)namespace->domain,
                                     (unsigned long)process->domain, (unsigned long)*shell_domain,
                                     (unsigned long)pipe->domain,    (unsigned long)console->domain,
                                     (unsigned long)code->domain,    (unsigned long)loader->domain};
    long exited = syscall2(SYS_DOMAIN_WAIT_ANY, (long)domains, sizeof(domains) / sizeof(domains[0]));
    if (exited == -EINTR) {
      continue;
    }
    if (exited < 0 || (size_t)exited >= sizeof(domains) / sizeof(domains[0])) {
      char message[80];
      int size = snprintf(message, sizeof(message), "moss-init: domain wait failed: %ld\n", exited);
      if (size > 0 && (size_t)size < sizeof(message)) {
        (void)write(STDERR_FILENO, message, (size_t)size);
      }
      return SUPERVISOR_FAILURE;
    }
    if (exited == 0) {
      file->pid = 0;
      report(STDOUT_FILENO, "moss-init: file service died\n");
      return FILE_LOST;
    }
    if (exited == 1) {
      namespace->pid = 0;
      report(STDOUT_FILENO, "moss-init: namespace service died\n");
      return NAMESPACE_LOST;
    }
    if (exited == 2) {
      process->pid = 0;
      report(STDOUT_FILENO, "moss-init: process service died\n");
      if (pending_probe->domain && !pending_probe_running(pending_probe->domain)) {
        report(STDERR_FILENO, "moss-init: pending process call ended with its receiver\n");
        return SUPERVISOR_FAILURE;
      }
      return PROCESS_LOST;
    }
    if (exited == 4) {
      pipe->pid = 0;
      report(STDOUT_FILENO, "moss-init: pipe service died\n");
      return PIPE_LOST;
    }
    if (exited == 5) {
      console->pid = 0;
      report(STDOUT_FILENO, "moss-init: console service died\n");
      return CONSOLE_LOST;
    }
    if (exited == 6) {
      code->pid = 0;
      report(STDOUT_FILENO, "moss-init: code authority service died\n");
      // A loader's selected sender names this code-authority incarnation.
      stop_service(loader);
      // Only the validation path creates a surviving approval. Revoke it
      // before giving a replacement authority to approve code.
      if (*code_probe > 0) {
        if (syscall2(SYS_CODE_REVOKE, revoker, *code_probe) != 0) {
          return SUPERVISOR_FAILURE;
        }
        (void)syscall1(SYS_CAP_CLOSE, *code_probe);
        *code_probe = 0;
      }
      stop_service(code);
      enum ServiceLoss retry_loss;
      if (selftest) {
        retry_loss = restart_delay() == 0 ? NO_SERVICE_LOSS : SUPERVISOR_FAILURE;
      } else {
        retry_loss = wait_to_retry_late_service(file, namespace, process, pipe, console, *shell_domain);
      }
      if (retry_loss != NO_SERVICE_LOSS) {
        report(STDERR_FILENO, "moss-init: code authority service launch failed\n");
        return retry_loss;
      }
      while (launch_code_service(code, approver, code_probe, selftest) != 0) {
        report(STDERR_FILENO, "moss-init: code authority service launch failed\n");
        if (selftest) {
          return SUPERVISOR_FAILURE;
        }
        retry_loss = wait_to_retry_late_service(file, namespace, process, pipe, console, *shell_domain);
        if (retry_loss != NO_SERVICE_LOSS) {
          return retry_loss;
        }
      }
      while (launch_loader_service(code, images, file->send, factory, loader, selftest) != 0) {
        report(STDERR_FILENO, "moss-init: loader service launch failed\n");
        if (selftest) {
          return SUPERVISOR_FAILURE;
        }
        retry_loss = wait_to_retry_late_service(file, namespace, process, pipe, console, *shell_domain);
        if (retry_loss != NO_SERVICE_LOSS) {
          return retry_loss;
        }
      }
      // The first fast-boot shell never received either termination handle.
      // Replacing these services cannot leave a stale handle in that shell.
      if (!shell_has_service_handles) {
        continue;
      }
      // Refresh the management shell's old termination handle while keeping
      // the independent process, file, namespace, pipe and console services.
      stop_child(*shell, *shell_domain);
      *shell = 0;
      *shell_domain = 0;
      if (*shell_session > 0) {
        (void)syscall1(SYS_CAP_CLOSE, *shell_session);
      }
      *shell_session = 0;
      if (!reap_shell(process_session, *shell_id)) {
        return PROCESS_LOST;
      }
      *shell_id = 0;
      report(STDOUT_FILENO, "moss-init: restarting shell\n");
      *shell = start_shell(namespace->send, process->send, pipe->send, console_input, process_session, scope,
                           file->domain, namespace->domain, process->domain, pipe->domain, console->domain,
                           code->domain, loader->domain, supervisor_domain, shell_domain, shell_id, shell_session);
      if (*shell < 0) {
        return SUPERVISOR_FAILURE;
      }
      shell_has_service_handles = 1;
      continue;
    }
    if (exited == 7) {
      loader->pid = 0;
      report(STDOUT_FILENO, "moss-init: loader service died\n");
      stop_service(loader);
      enum ServiceLoss retry_loss;
      if (selftest) {
        retry_loss = restart_delay() == 0 ? NO_SERVICE_LOSS : SUPERVISOR_FAILURE;
      } else {
        retry_loss = wait_to_retry_late_service(file, namespace, process, pipe, console, *shell_domain);
      }
      if (retry_loss != NO_SERVICE_LOSS) {
        report(STDERR_FILENO, "moss-init: loader service launch failed\n");
        return retry_loss;
      }
      while (launch_loader_service(code, images, file->send, factory, loader, selftest) != 0) {
        report(STDERR_FILENO, "moss-init: loader service launch failed\n");
        if (selftest) {
          return SUPERVISOR_FAILURE;
        }
        retry_loss = wait_to_retry_late_service(file, namespace, process, pipe, console, *shell_domain);
        if (retry_loss != NO_SERVICE_LOSS) {
          return retry_loss;
        }
      }
      if (!shell_has_service_handles) {
        continue;
      }
      stop_child(*shell, *shell_domain);
      *shell = 0;
      *shell_domain = 0;
      if (*shell_session > 0) {
        (void)syscall1(SYS_CAP_CLOSE, *shell_session);
      }
      *shell_session = 0;
      if (!reap_shell(process_session, *shell_id)) {
        return PROCESS_LOST;
      }
      *shell_id = 0;
      report(STDOUT_FILENO, "moss-init: restarting shell\n");
      *shell = start_shell(namespace->send, process->send, pipe->send, console_input, process_session, scope,
                           file->domain, namespace->domain, process->domain, pipe->domain, console->domain,
                           code->domain, loader->domain, supervisor_domain, shell_domain, shell_id, shell_session);
      if (*shell < 0) {
        return SUPERVISOR_FAILURE;
      }
      shell_has_service_handles = 1;
      continue;
    }
    *shell = 0;
    (void)syscall1(SYS_CAP_CLOSE, *shell_domain);
    *shell_domain = 0;
    if (*shell_session > 0) {
      (void)syscall1(SYS_CAP_CLOSE, *shell_session);
    }
    *shell_session = 0;
    if (!reap_shell(process_session, *shell_id)) {
      return PROCESS_LOST;
    }
    *shell_id = 0;
    report(STDOUT_FILENO, "moss-init: restarting shell\n");
    if (restart_delay() != 0) {
      return SUPERVISOR_FAILURE;
    }
    *shell = start_shell(namespace->send, process->send, pipe->send, console_input, process_session, scope,
                         file->domain, namespace->domain, process->domain, pipe->domain, console->domain, code->domain,
                         loader->domain, supervisor_domain, shell_domain, shell_id, shell_session);
    if (*shell < 0) {
      report(STDERR_FILENO, "moss-init: shell launch failed\n");
      *shell = 0;
      return NAMESPACE_LOST;
    }
    shell_has_service_handles = 1;
  }
}

int main(void) {
  struct InitTiming timing = {0};
  timing.enabled = syscall2(SYS_CLOCK_GETTIME, MOSS_CLOCK_MONOTONIC, (long)&timing.start_ns) == 0;
  timing.last_ns = timing.start_ns;
  // The production probe adds this marker to its private boot archive copy.
  // Normal boot skips protocol self-tests while services enforce the same rules.
  int selftest = access("/moss-init-selftest", F_OK) == 0;
  if (!selftest && errno != ENOENT) {
    report(STDERR_FILENO, "moss-init: self-test mode check failed\n");
    return 1;
  }
  // POSIX shell descendants can be reparented to init. Native supervised
  // domains use capability observation and leave no waitpid zombie.
  struct sigaction action = {.sa_handler = child_exited};
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGCHLD, &action, NULL) != 0) {
    return 1;
  }
  action.sa_handler = request_pending_probe;
  if (sigaction(SIGUSR1, &action, NULL) != 0) {
    return 1;
  }
  long supervisor_domain = syscall0(SYS_DOMAIN_SELF);
  if (supervisor_domain <= 0) {
    report(STDERR_FILENO, "moss-init: self domain acquisition failed\n");
    return 1;
  }
  report(STDOUT_FILENO, "moss-init: supervisor ready\n");
  if (selftest) {
    report(STDOUT_FILENO, "moss-init: validation mode\n");
  }
  report_init_timing(&timing, "supervisor");
  long authority = syscall0(SYS_CODE_AUTHORITY);
  long approver =
      authority > 0 ? syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_APPROVE | MOSS_CAP_DUPLICATE) : -1;
  long revoker = authority > 0 ? syscall2(SYS_CAP_DUPLICATE, authority, MOSS_CAP_CODE_REVOKE) : -1;
  if (authority > 0) {
    (void)syscall1(SYS_CAP_CLOSE, authority);
  }
  if (approver <= 0 || revoker <= 0) {
    report(STDERR_FILENO, "moss-init: code authority acquisition failed\n");
    return 1;
  }
  long root_factory = syscall0(SYS_DOMAIN_FACTORY);
  long factory =
      root_factory > 0 ? syscall2(SYS_CAP_DUPLICATE, root_factory, MOSS_CAP_DOMAIN_SPAWN | MOSS_CAP_DUPLICATE) : -1;
  if (root_factory > 0) {
    (void)syscall1(SYS_CAP_CLOSE, root_factory);
  }
  if (factory <= 0) {
    report(STDERR_FILENO, "moss-init: domain factory acquisition failed\n");
    return 1;
  }
  report_init_timing(&timing, "authority_ready");
  unsigned long archive_size = 0;
  long archive = syscall1(SYS_BOOT_ARCHIVE, (long)&archive_size);
  long writable = archive > 0 ? syscall2(SYS_MEM_MAP, archive, MOSS_CAP_MAP_WRITE) : 0;
  if (archive <= 0 || !archive_size || writable != -EACCES) {
    char message[128];
    int length = snprintf(message, sizeof(message), "moss-init: boot archive failed cap=%ld size=%lu write=%ld\n",
                          archive, archive_size, writable);
    if (length > 0 && (size_t)length < sizeof(message)) {
      report(STDERR_FILENO, message);
    }
    return 1;
  }
  report_init_timing(&timing, "archive_ready");
  struct Service code = {0};
  long code_probe = 0;
  if (selftest) {
    while (launch_code_service(&code, approver, &code_probe, selftest) != 0) {
      report(STDERR_FILENO, "moss-init: code authority service launch failed\n");
      if (restart_delay() != 0) {
        return 1;
      }
    }
    report_init_timing(&timing, "code_verified");
  }
  for (;;) {
    struct Service file = {0};
    if (start_endpoint_service(&file, "/file-service.elf", 0, 0, 0, 0, archive, archive_size) != 0) {
      report(STDERR_FILENO, "moss-init: file service launch failed\n");
      if (restart_delay() != 0) {
        return 1;
      }
      continue;
    }
    report_started("file service", file.pid);
    report_init_timing(&timing, "file_forked");
    struct LoaderImages images = {0};
    if (selftest) {
      // Boot snapshots are private, sealed File Service objects backed by the
      // immutable archive. Their authority survives namespace restarts.
      images.probe = snapshot_named_file(file.send, "loader_probe.elf");
      images.libc_probe = images.probe > 0 ? snapshot_named_file(file.send, "loader_libc_probe.elf") : 0;
      if (images.probe <= 0 || images.libc_probe <= 0 ||
          seed_loader_file(file.send, "loader-bad", LOADER_TRUNCATED, &images.bad) != 0 ||
#if defined(__riscv)
          seed_loader_file(file.send, "loader-hard-float", LOADER_HARD_FLOAT, &images.hard_float) != 0 ||
#endif
          seed_loader_file(file.send, "loader-stack-guard", LOADER_STACK_GUARD, &images.stack_guard) != 0 ||
          seed_loader_file(file.send, "loader-named-probe", LOADER_NAMED_PROBE, &images.named_source) != 0 ||
          prepare_named_snapshot(file.send, &images) != 0) {
        report(STDERR_FILENO, "moss-init: loader image seeding failed\n");
        close_loader_images(&images);
        stop_service(&file);
        if (restart_delay() != 0) {
          return 1;
        }
        continue;
      }
      report_init_timing(&timing, "images_seeded");
    }
    for (;;) {
      struct Service namespace = {0};
      if (start_namespace_service(&file, &namespace) != 0) {
        report(STDERR_FILENO, "moss-init: namespace service launch failed\n");
        break;
      }
      report_started("namespace service", namespace.pid);
      report_init_timing(&timing, "namespace_forked");
      struct Service loader = {0};
      if (selftest) {
        if (launch_loader_service(&code, &images, file.send, factory, &loader, selftest) != 0) {
          report(STDERR_FILENO, "moss-init: loader service launch failed\n");
          stop_service(&namespace);
          break;
        }
        report_init_timing(&timing, "loader_verified");
      }
      enum ServiceLoss lost;
      long stale_session = 0;
      long stale_delegate = 0;
      for (;;) {
        struct Service process = {0};
        struct Service pipe = {0};
        struct Service console = {0};
        long scope = syscall0(SYS_DOMAIN_SCOPE_CREATE);
        long process_session = 0;
        long console_input = 0;
        long shell_domain = 0;
        long shell_session = 0;
        unsigned long shell_id = 0;
        pid_t shell = -1;
        struct PendingProbe pending_probe = {0};
        if (scope <= 0) {
          report(STDERR_FILENO, "moss-init: process scope creation failed\n");
          lost = PROCESS_LOST;
        } else if (start_endpoint_service(&pipe, "/pipe-service.elf", 0, 0, 0, 0, 0, 0) != 0) {
          report(STDERR_FILENO, "moss-init: pipe service launch failed\n");
          lost = PIPE_LOST;
        } else if (start_endpoint_service(&console, "/console-service.elf", 0, 0, 0, 0, 0, 0) != 0) {
          report(STDERR_FILENO, "moss-init: console service launch failed\n");
          lost = CONSOLE_LOST;
        } else if (start_endpoint_service(&process, "/process-service.elf", scope, namespace.send, pipe.send,
                                          console.send, 0, 0) != 0) {
          report(STDERR_FILENO, "moss-init: process service launch failed\n");
          lost = PROCESS_LOST;
        } else if (!console_input_sender(console.send, &console_input)) {
          // Process needs the Console sender, but it does not need this input
          // cap to initialize. Let its exec overlap the Console request.
          report(STDERR_FILENO, "moss-init: console input sender acquisition failed\n");
          lost = CONSOLE_LOST;
        } else {
          report_started("pipe service", pipe.pid);
          report_started("console service", console.pid);
          report_started("process service", process.pid);
          report_init_timing(&timing, "services_forked");
          lost = PROCESS_LOST;
          process_session = register_supervisor(process.send);
          if (process_session > 0) {
            report_init_timing(&timing, "process_registered");
          }
          if (process_session > 0 && (stale_session > 0 || stale_delegate > 0)) {
            int stale_closed = stale_session <= 0 || stale_process_session_closed(stale_session);
            int delegated_closed = stale_delegate <= 0 || stale_process_session_closed(stale_delegate);
            if (stale_session > 0) {
              (void)syscall1(SYS_CAP_CLOSE, stale_session);
            }
            if (stale_delegate > 0) {
              (void)syscall1(SYS_CAP_CLOSE, stale_delegate);
            }
            stale_session = 0;
            stale_delegate = 0;
            if (!stale_closed || !delegated_closed) {
              report(STDERR_FILENO, "moss-init: stale process session or delegate remained usable\n");
              _exit(1);
            }
          }
          int ready_for_shell =
              process_session > 0 && (!selftest || process_rejects_unscoped_child(process_session, supervisor_domain));
          int shell_has_service_handles = 0;
          if (ready_for_shell) {
            if (selftest) {
              report_init_timing(&timing, "scope_verified");
            }
            if (selftest && verify_loader_process_bridge(&code, factory, images.probe, process_session, scope) != 0) {
              report(STDERR_FILENO, "moss-init: loader process bridge failed\n");
              lost = SUPERVISOR_FAILURE;
            } else {
              if (selftest) {
                report_init_timing(&timing, "bridge_verified");
              }
              // Only a shell created after both services exist can inherit
              // their management handles. The first fast-boot shell omits them.
              shell_has_service_handles = code.domain > 0 && loader.domain > 0;
              shell = start_shell(namespace.send, process.send, pipe.send, console_input, process_session, scope,
                                  file.domain, namespace.domain, process.domain, pipe.domain, console.domain,
                                  shell_has_service_handles ? code.domain : 0,
                                  shell_has_service_handles ? loader.domain : 0, supervisor_domain, &shell_domain,
                                  &shell_id, &shell_session);
              if (shell >= 0) {
                // start_shell returns after the parent's Process Service attach;
                // this timestamp does not wait for the ash prompt.
                report_init_timing(&timing, "shell_spawned");
                if (selftest) {
                  // Validation mode has launched every service before the shell.
                  timing.enabled = 0;
                }
              }
            }
          }
          if (lost != SUPERVISOR_FAILURE) {
            if (shell < 0) {
              report(STDERR_FILENO, "moss-init: shell launch failed\n");
              lost = PROCESS_LOST;
            } else {
              lost = NO_SERVICE_LOSS;
              if (!selftest) {
                // These services are not needed to attach the first shell.
                // Retrying a failed launch keeps its core services available.
                while (code.domain <= 0 && launch_code_service(&code, approver, &code_probe, 0) != 0) {
                  report(STDERR_FILENO, "moss-init: code authority service launch failed\n");
                  lost = wait_to_retry_late_service(&file, &namespace, &process, &pipe, &console, shell_domain);
                  if (lost != NO_SERVICE_LOSS) {
                    break;
                  }
                }
                while (lost == NO_SERVICE_LOSS && loader.domain <= 0 &&
                       launch_loader_service(&code, &images, file.send, factory, &loader, 0) != 0) {
                  report(STDERR_FILENO, "moss-init: loader service launch failed\n");
                  lost = wait_to_retry_late_service(&file, &namespace, &process, &pipe, &console, shell_domain);
                  if (lost != NO_SERVICE_LOSS) {
                    break;
                  }
                }
              }
              if (lost == NO_SERVICE_LOSS) {
                if (!selftest && timing.enabled) {
                  report_init_timing(&timing, "services_ready");
                  // Recovery can happen long after boot; exclude idle time.
                  timing.enabled = 0;
                }
                lost = supervise(&file, &namespace, &process, &pipe, &console, &code, &loader, console_input,
                                 process_session, scope, approver, revoker, &code_probe, factory, &images, selftest,
                                 shell_has_service_handles, supervisor_domain, &shell, &shell_domain, &shell_id,
                                 &shell_session, &pending_probe);
              }
            }
          }
        }
        if (scope > 0) {
          if (retire_scope(scope) != 0) {
            report(STDERR_FILENO, "moss-init: process scope did not drain\n");
            _exit(1);
          }
          (void)syscall1(SYS_CAP_CLOSE, scope);
        }
        stop_child(shell, shell_domain);
        if (lost == PROCESS_LOST || lost == PIPE_LOST || lost == CONSOLE_LOST) {
          if (process_session > 0) {
            stale_session = process_session;
          }
          if (shell_session > 0) {
            stale_delegate = shell_session;
          }
        } else {
          if (process_session > 0) {
            (void)syscall1(SYS_CAP_CLOSE, process_session);
          }
          if (shell_session > 0) {
            (void)syscall1(SYS_CAP_CLOSE, shell_session);
          }
        }
        stop_service(&process);
        if (lost == PROCESS_LOST && pending_probe.domain && !pending_probe_running(pending_probe.domain)) {
          report(STDERR_FILENO, "moss-init: pending process call ended before reply holder exited\n");
          _exit(1);
        }
        if (console_input > 0) {
          (void)syscall1(SYS_CAP_CLOSE, console_input);
        }
        // These object authorities belong to this Process Service epoch.
        // Drain managed children before discarding the serving domains.
        stop_service(&console);
        if (lost == PROCESS_LOST && pending_probe.domain) {
          if (!pending_probe_released(pending_probe.domain)) {
            report(STDERR_FILENO, "moss-init: pending process call did not fail after reply holder exited\n");
            _exit(1);
          }
          report(STDOUT_FILENO, "moss-init: pending process call released\n");
        }
        stop_child(pending_probe.pid, pending_probe.domain);
        stop_service(&pipe);
        if (lost != PROCESS_LOST && lost != PIPE_LOST && lost != CONSOLE_LOST) {
          break;
        }
        if (restart_delay() != 0) {
          stop_service(&loader);
          stop_service(&namespace);
          close_loader_images(&images);
          stop_service(&file);
          return 1;
        }
      }
      if (stale_session > 0) {
        (void)syscall1(SYS_CAP_CLOSE, stale_session);
      }
      if (stale_delegate > 0) {
        (void)syscall1(SYS_CAP_CLOSE, stale_delegate);
      }
      stop_service(&loader);
      stop_service(&namespace);
      if (lost == SUPERVISOR_FAILURE) {
        close_loader_images(&images);
        stop_service(&file);
        return 1;
      }
      if (lost == FILE_LOST) {
        break;
      }
      // Namespace policy can restart while the independent file object and
      // capabilities already transferred to clients remain valid.
      if (restart_delay() != 0) {
        close_loader_images(&images);
        stop_service(&file);
        return 1;
      }
    }
    close_loader_images(&images);
    stop_service(&file);
    if (restart_delay() != 0) {
      return 1;
    }
  }
}
