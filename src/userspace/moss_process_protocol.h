#pragma once

#include <stdint.h>

// The unbadged REGISTER operation bootstraps init once as ID 1. Later domains
// require REGISTER_CHILD or PREPARE_CHILD through a parent's badged sender.
// A registration transfers OBSERVE|INSPECT|SIGNAL authority for one native domain.
// The returned sender's kernel-authenticated badge is the compatibility identity;
// numeric IDs in payloads never authorize status, parentage, or wait operations.
// REGISTER_CHILD requires the parent's badged sender and creates a child
// relationship. WAIT_ANY uses that sender to reap one exited child without
// blocking the service; RUNNING is an immediate, nonblocking observation.
// WAIT_BLOCK retains its Reply until an exit/error and leaves the service free
// to process other clients. Cancellation does not reap the selected child.
enum {
  MOSS_PROCESS_REGISTER = 1,
  MOSS_PROCESS_STATUS = 2,
  MOSS_PROCESS_RELEASE = 3,
  MOSS_PROCESS_REGISTER_CHILD = 4,
  MOSS_PROCESS_WAIT_ANY = 5,
  MOSS_PROCESS_PREPARE_CHILD = 6,
  MOSS_PROCESS_ATTACH_CHILD = 7,
  MOSS_PROCESS_CANCEL_CHILD = 8,
  MOSS_PROCESS_IDENTITY = 9,
  MOSS_PROCESS_READY = 10,
  MOSS_PROCESS_WAIT_CHILD = 11,
  MOSS_PROCESS_SIGNAL = 12,
  MOSS_PROCESS_GET_GROUP = 13,
  MOSS_PROCESS_SET_GROUP = 14,
  MOSS_PROCESS_NEW_SESSION = 15,
  MOSS_PROCESS_WAIT_GROUP = 16,
  MOSS_PROCESS_SIGNAL_GROUP = 17,
  MOSS_PROCESS_FD_OPEN = 18,
  MOSS_PROCESS_FD_CLOSE = 19,
  MOSS_PROCESS_FD_DUP = 20,
  MOSS_PROCESS_FD_READ = 21,
  MOSS_PROCESS_FD_WRITE = 22,
  MOSS_PROCESS_FD_SEEK = 23,
  MOSS_PROCESS_FD_EXEC = 24,
  MOSS_PROCESS_FD_DUP_TO = 25,
  MOSS_PROCESS_FD_GET_FLAGS = 26,
  MOSS_PROCESS_FD_SET_FLAGS = 27,
  MOSS_PROCESS_FD_GET_STATUS = 28,
  MOSS_PROCESS_FD_DUP_MIN = 29,
  MOSS_PROCESS_FD_INSTALL = 30,
  MOSS_PROCESS_FD_PIPE = 31,
  MOSS_PROCESS_FD_STAT = 32,
  MOSS_PROCESS_FD_READDIR = 33,
  MOSS_PROCESS_PATH_STAT = 34,
  MOSS_PROCESS_FD_WAIT = 35,
  MOSS_PROCESS_WAIT_BLOCK = 36,
  MOSS_PROCESS_MONITOR_NEXT = 37,
  MOSS_PROCESS_MONITOR_GET = 38
};
enum {
  MOSS_PROCESS_OK = 0,
  MOSS_PROCESS_BAD_REQUEST = 1,
  MOSS_PROCESS_NO_ENTRY = 2,
  MOSS_PROCESS_UNAVAILABLE = 3,
  MOSS_PROCESS_RUNNING = 4,
  MOSS_PROCESS_EXITED = 5,
  MOSS_PROCESS_BUSY = 6,
  MOSS_PROCESS_DENIED = 7,
  MOSS_PROCESS_BAD_DESCRIPTOR = 8,
  MOSS_PROCESS_NOT_FOUND = 9,
  MOSS_PROCESS_TOO_MANY_FILES = 10,
  MOSS_PROCESS_EXISTS = 11,
  MOSS_PROCESS_WOULD_BLOCK = 12,
  MOSS_PROCESS_BROKEN_PIPE = 13,
  MOSS_PROCESS_NOT_SEEKABLE = 14,
  MOSS_PROCESS_NOT_DIRECTORY = 15,
  MOSS_PROCESS_IS_DIRECTORY = 16,
  MOSS_PROCESS_READ_ONLY = 17,
  MOSS_PROCESS_NO_SPACE = 18,
  MOSS_PROCESS_CHILD_EXECUTED = 19
};
// BAD_DESCRIPTOR also covers I/O through a descriptor opened without the
// requested access mode, matching POSIX EBADF rather than process DENIED.
enum { MOSS_PROCESS_INIT_ID = 1 };
// Match the current kernel compatibility limit. The supervisor seeds 0..2
// with console descriptions before managed children inherit the view.
enum { MOSS_PROCESS_FD_LIMIT = 256, MOSS_PROCESS_FD_FIRST = 3 };
enum {
  MOSS_PROCESS_FD_KIND_FILE = 1,
  MOSS_PROCESS_FD_KIND_PIPE = 2,
  MOSS_PROCESS_FD_KIND_CONSOLE = 3,
  MOSS_PROCESS_FD_KIND_DIRECTORY = 4
};
enum {
  MOSS_PROCESS_FD_READABLE = 1U << 0,
  MOSS_PROCESS_FD_WRITABLE = 1U << 1,
  MOSS_PROCESS_FD_CREATE = 1U << 2,
  MOSS_PROCESS_FD_TRUNCATE = 1U << 3,
  MOSS_PROCESS_FD_APPEND = 1U << 4,
  MOSS_PROCESS_FD_CLOEXEC = 1U << 5,
  MOSS_PROCESS_FD_EXCLUSIVE = 1U << 6
};
enum { MOSS_PROCESS_FD_SEEK_SET = 0, MOSS_PROCESS_FD_SEEK_CUR = 1, MOSS_PROCESS_FD_SEEK_END = 2 };
// Native process::sig::NSIG is 32: zero probes existence, 1..31 are signals.
enum { MOSS_PROCESS_SIGNAL_LIMIT = 32 };
// Match the managed IPC call bound so an abandoned fork reservation cannot
// occupy a record indefinitely after its parent or child exits.
#define MOSS_PROCESS_RESERVATION_TIMEOUT_NS 5000000000UL
enum {
  MOSS_PROCESS_REPLY_VALUE_BYTES = 9,
  MOSS_PROCESS_REPLY_WAIT_BYTES = 17,
  MOSS_PROCESS_SIGNAL_REQUEST_BYTES = 17,
  MOSS_PROCESS_SET_GROUP_REQUEST_BYTES = 17,
  MOSS_PROCESS_REPLY_GROUP_BYTES = 17,
  MOSS_PROCESS_REPLY_IDENTITY_BYTES = MOSS_PROCESS_REPLY_WAIT_BYTES
};
// WAIT_BLOCK: opcode, WAIT_CHILD/ANY/GROUP selector, then one little-endian
// u64 child/group ID. A retained one-shot Reply completes on exit, never RUNNING.
// Keep the old wait operations as nonblocking queries for existing clients.
enum { MOSS_PROCESS_WAIT_REQUEST_BYTES = 10 };
enum {
  MOSS_PROCESS_FD_IO_BYTES = 11,
  MOSS_PROCESS_FD_IO_REPLY_BYTES = 3,
  MOSS_PROCESS_FD_SEEK_BYTES = 18,
  MOSS_PROCESS_FD_DUP_TO_BYTES = 17,
  MOSS_PROCESS_FD_SET_FLAGS_BYTES = 10,
  MOSS_PROCESS_FD_DUP_MIN_BYTES = 18,
  MOSS_PROCESS_FD_INSTALL_BYTES = 2
};
// FD_WAIT carries [opcode, descriptor:u64 LE, direction:u8, count:u16 LE]
// without a capability. Direction 0 waits for read, 1 for write. The reply
// is [OK] when the caller should retry FD_READ/WRITE; it can wake spuriously.
// A canceled call consumes no backend bytes and does not block the registry.
enum { MOSS_PROCESS_FD_WAIT_BYTES = 12, MOSS_PROCESS_FD_WAIT_READ = 0, MOSS_PROCESS_FD_WAIT_WRITE = 1 };
enum { MOSS_PROCESS_FD_PIPE_REPLY_BYTES = 17 };
// FD_STAT returns [OK, kind, file ID: u64 LE, size: u64 LE]. Pipe and console
// report zero ID/size until their own metadata contracts are defined.
enum { MOSS_PROCESS_FD_STAT_REPLY_BYTES = 18 };
// FD_READDIR carries [opcode, descriptor:u64 LE] plus a writable shared
// page. The response is [OK, type:u8, id:u64 LE, next cookie:u64 LE,
// name bytes:u16 LE] with the NUL-terminated name in that page. Zero name
// bytes means EOF and returns the unchanged cursor. A failed reply leaves
// the shared directory cursor intact.
enum { MOSS_PROCESS_FD_READDIR_REPLY_BYTES = 20 };
// PATH_STAT carries [opcode, zero flags, NUL-terminated path] and
// returns the same [OK, kind, ID, size] shape as FD_STAT. No descriptor is
// allocated, and it reports the object's current metadata by path. Relative
// names resolve from the only native cwd, the root directory.

// REGISTER returns [OK, ID:u64 LE]. STATUS returns [EXITED, status:u64 LE].
// WAIT_ANY returns [EXITED, child ID:u64 LE, status:u64 LE] and atomically
// reaps that child after a successful reply. Status packs signal in the high
// 32 bits and exit code in the low 32 bits. Other replies are one byte.
// PREPARE_CHILD returns a child ID and a badged session to inherit across a
// native fork. ATTACH_CHILD transfers the new domain under the parent's or
// child's session and accepts a repeat for the same domain. CANCEL_CHILD
// removes an unattached reservation or a child whose attached domain exited.
// IDENTITY returns [OK, ID:u64 LE, parent ID:u64 LE] through the child's session.
// READY returns RUNNING until the reserved identity is attached. WAIT_CHILD
// selects one child by ID under the parent's badge and uses WAIT_ANY's reply.
// SIGNAL accepts [operation, target ID:u64 LE, signal:u64 LE]. Only a record's
// own badge or its parent's badge may signal it; a bare numeric ID has no authority.
// GET_GROUP returns [OK, group ID:u64 LE, session ID:u64 LE] for self or a child.
// SET_GROUP accepts [operation, target ID:u64 LE, group ID:u64 LE], with zero
// selecting the caller/target respectively. NEW_SESSION returns [OK, ID:u64 LE].
// WAIT_GROUP selects children by group ID, with zero selecting the caller's
// current group; the service still requires the parent's badge to reap them.
// SIGNAL_GROUP selects the caller's group for ID zero. It can signal only the
// caller and its direct children that belong to that group.
// FD_OPEN carries [opcode, flags, NUL-terminated namespace path], resolves
// relative names from the native root cwd, and returns [OK, descriptor:u64 LE].
// EXCLUSIVE requires CREATE and reports
// EXISTS without truncating or opening an existing file. FD_CLOSE and FD_DUP
// carry [opcode, descriptor:u64 LE]; DUP returns the new descriptor. FD_DUP_TO carries
// [opcode, source:u64 LE, target:u64 LE] and returns the target. A different
// source replaces an occupied target and clears its close-on-exec flag;
// duplicating a descriptor onto itself preserves that flag.
// FD_GET_FLAGS returns [OK, close-on-exec:u64 LE]. FD_SET_FLAGS carries
// [opcode, descriptor:u64 LE, close-on-exec:u8] where only values 0 and 1 are
// valid. The new flag commits after the reply reaches the caller.
// FD_GET_STATUS returns [OK, READABLE|WRITABLE|APPEND:u64 LE] for the shared
// open description. FD_DUP_MIN carries [opcode, source:u64 LE, minimum:u64 LE,
// close-on-exec:u8] and returns the first available descriptor at or above
// minimum; a closed stdio slot can be reused like any other descriptor.
// FD_INSTALL carries [opcode, READABLE|WRITABLE|APPEND|CLOEXEC:u8] and a
// transferred File Object Capability with SEND rights. The caller needs
// TRANSFER|DUPLICATE on its source for synchronous IPC; reply failure releases
// the import.
// FD_PIPE carries only its opcode and returns [OK, read FD:u64 LE, write
// FD:u64 LE]. The pair is installed only if the reply reaches the caller.
// Empty reads and full writes return WOULD_BLOCK; writes after the final read
// endpoint closes return BROKEN_PIPE. Seeking either endpoint returns
// NOT_SEEKABLE.
// File requests distinguish BAD_DESCRIPTOR, NOT_FOUND, TOO_MANY_FILES,
// READ_ONLY and content-budget NO_SPACE from process identity NO_ENTRY and
// backend UNAVAILABLE.
// FD_READ/WRITE carry
// [opcode, descriptor:u64 LE, count:u16 LE] plus a transferred Memory Object
// with MAP_WRITE|TRANSFER|DUPLICATE or MAP_READ|TRANSFER|DUPLICATE respectively,
// and return
// [OK, transferred:u16 LE]. FD_SEEK carries [opcode, descriptor:u64 LE,
// offset:i64 LE, whence] and returns [OK, position:u64 LE]. FD_CLOEXEC is a
// descriptor flag: DUP clears it, fork copies it, and FD_EXEC closes marked
// entries after a successful exec. FD_EXEC carries only its opcode.
static inline uint64_t moss_process_get_u64(const unsigned char *bytes) {
  uint64_t value = 0;
  for (unsigned int index = 0; index < 8; ++index) {
    value |= (uint64_t)bytes[index] << (index * 8);
  }
  return value;
}

static inline void moss_process_put_u64(unsigned char *bytes, uint64_t value) {
  for (unsigned int index = 0; index < 8; ++index) {
    bytes[index] = (unsigned char)(value >> (index * 8));
  }
}

// Monitoring requires a live badged session and exposes only this service's
// namespace. NEXT carries (after_pid, ceiling), GET carries (pid, 0).
// A zero ceiling starts a scan. Replies are status + moss_process_info bytes;
// NO_ENTRY ends enumeration. These operations never transfer capabilities.
enum { MOSS_PROCESS_MONITOR_REQUEST_BYTES = 1 + 2 * sizeof(uint64_t) };
