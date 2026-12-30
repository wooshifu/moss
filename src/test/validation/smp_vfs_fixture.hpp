#pragma once

#include "validation/smp_cases.hpp"

namespace moss::test::validation {
using namespace moss::kernel;
struct FileReferences {
  vfs::FdTable reader, pressure;
  struct Writer {
    vfs::FdTable table;
    // Both CPUs open a fresh description in their clone. Borrow it only
    // between the clone acknowledgement and the owner's release.
    vfs::File *opened = nullptr;
    long pipe_result = -1, pipe_fds[2] = {};
    vfs::FdTable *clone();
    void close_all() { table.close_all(); }
  } writers[2];
  // phase is the owner's release-published milestone; arrived is the peer's
  // acknowledgement. Each ownership cycle uses two milestones (clone/release),
  // so subsequent scenarios start after 2 * cycles. Acquire waits make the
  // associated fixture fields visible for quiescent reference-count checks.
  u32 phase = 0, arrived = 0;
  // CPU0 starts each round, the loser releases copyout, then CPU0 waits for CPU1's result.
  static constexpr u32 pipe_rounds = 128;
  u32 pipe_round = 0, pipe_failed = 0, peer_done = 0;
  vfs::PoolUsage before_fork;
  // 1–2 overlap the inherited reads. 3–6 start the next read, pause at
  // copyout, release it after slot reuse and acknowledge its return.
  u32 offset_phase = 0;
  u32 peer_cpu = ~0U;
  process::Thread *peer_thread = nullptr;
  long shared_read_fd = -1, shared_read_result = -1;
  long shared_write_fd = -1, shared_write_result = -1;
  long shared_open_result = -1;
  // Distinct arbitrary negative sentinels expose unexpected output mutation;
  // successful descriptors are nonnegative, so neither can look like success.
  long shared_pipe_result = -1, shared_pipe_fds[2] = {-37, -73};
  u32 pipe_published = 0;
  // During phase 2 * cycles + 14, pause before copyout (1/2) and after publication (3/4).
  u32 flagged_phase = 0;
  vfs::FdTable *native_table = nullptr;
  long native_result = 0, native_fds[2] = {-1, -1};
  u32 copyout_ready = 0;
  u32 dup_ready = 0;
  long dup_result = -1;
  u8 shared_byte = 0;
  // Bounded stress dimensions: repeat 1000 ownership cycles and hold 64 copies
  // per cycle to exercise refcounts and pool reuse, not an API capacity limit.
  static constexpr u32 cycles = 1000, copies = 64;

  template <typename Condition> static void require(Condition valid) {
    if (!boost::ut::expect(static_cast<Condition &&>(valid))) {
      // Ownership may already be corrupt. Preserve the failure and discard this
      // guest without releasing suspect pointers or leaving a peer unbounded.
      end_case();
      finish("file_ownership");
    }
  }

  static void require_refs(vfs::File *file, u32 expected, u32 cycle) {
    const u32 actual = file->ref_count;
    if (actual != expected) {
      logging::klog::error("File references cycle {}: expected {}, observed {}", cycle, expected, actual);
    }
    require(actual == expected);
  }

  static usize copy_first(u64 destination, const void *source, usize count) noexcept;
  static usize copy_after_reuse(u64 destination, const void *source, usize count) noexcept;
  void shared_reads();
  static bool wait_for_pressure(const u32 &progress, u32 milestone);
  void race_pipe(Writer &writer, u32 round);
  void last_pipe_state(vfs::File *file);
  void pool_pressure();
  void flagged_pipe();
  long peer();
  bool dup_peer();
  void owner();
};
} // namespace moss::test::validation
