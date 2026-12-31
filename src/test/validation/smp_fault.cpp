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

using namespace moss::kernel;
namespace ut = boost::ut;
namespace bench = moss::bench;

namespace moss::test::validation {
struct FaultTransactions {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  using Scheduler = process::CfsScheduler;
  static constexpr VirtAddr address = process::user_layout::CODE_BASE;
  static constexpr u8 resident_byte = 0x5a; // Nonzero so demand-zero cannot masquerade as resident data.
  static constexpr u8 private_byte = resident_byte ^ 0xff;
  static constexpr u8 recycled_byte = 0x3c;
  // Each OOM case advances both clocks twice on the same roots.
  static constexpr const char *cases[] = {"cow_fault",     "demand_fault",         "fault_unmap",
                                          "fault_fork",    "fork_unmap",           "active_fork_unmap",
                                          "cow_oom_retry", "active_cow_oom_retry", "file_shrink"};
  static constexpr u32 scenarios = sizeof(cases) / sizeof(cases[0]), milestones = 6;
  shared_ptr<process::AddressSpace> source, target, clone;
  shared_ptr<mm::SharedPages> file;
  PhysAddr original = 0, owner_page = 0, peer_page = 0;
  u64 contents = 0;
  // Only active COW uses steps 4 and 5: acknowledge the private byte, then revoke before remapping.
  // Both clocks advance the full stride even when a round skips these steps.
  u32 phase = 0, arrived = 0, snapshots = 0, contentions = 0;
  u32 round_base = 0;
  bool demand = false, unmap = false, fork = false, fork_unmap = false, cow_oom = false;
  bool active_fork = false, active_cow = false, peer_ok = false;

  struct RootSwitch {
    shared_ptr<process::AddressSpace> saved;
    bool interrupts = false;

    void install(const shared_ptr<process::AddressSpace> &space) {
      interrupts = arch::interrupts_enabled();
      arch::disable_interrupts();
      saved = Scheduler::active_address_space();
      smp_require(saved);
      Scheduler::use_address_space(space);
    }

    bool restore() {
      const auto physical = saved->pgd_phys;
      const auto asid = saved->asid;
      Scheduler::use_address_space(moss::move(saved));
      const bool restored = tlb_active(physical, asid);
      if (interrupts) {
        arch::enable_interrupts();
      }
      return restored;
    }
  };

  static bool active_byte(const process::AddressSpace &space, u8 expected) {
    u8 byte = 0;
    return tlb_active(space) && tlb_read(byte, address) && byte == expected;
  }

  static bool write_private_byte() {
    using moss::abi::uaccess::moss_raw_copy_to_user;
    return moss_raw_copy_to_user(reinterpret_cast<void *>(address), &private_byte, sizeof(private_byte)) == 0;
  }

  void snapshot(PhysAddr root, VirtAddr fault_address) {
    if (!target || root != target->pgd_phys || fault_address != address) {
      return;
    }
    (void)__atomic_fetch_add(&snapshots, 1U, __ATOMIC_RELAXED);
    if (arch::get_current_cpu_id() == 0) {
      __atomic_store_n(&phase, round_base + 1, __ATOMIC_RELEASE);
      wait_for_phase(arrived, round_base + 2);
      if (file) {
        // Revocation is waiting for this VM transaction, between the EOF check and frame lookup.
        ut::expect(file->count() == 0 && Pfa::page_ref_get(original) == 1);
      }
    } else {
      // Without serialization the peer reaches the same old-frame snapshot.
      // Force it to publish only after the owner has committed its replacement.
      __atomic_store_n(&arrived, round_base + 2, __ATOMIC_RELEASE);
      wait_for_phase(phase, round_base + 2);
    }
  }

  void contended(PhysAddr root) {
    if (target && root == target->pgd_phys && arch::get_current_cpu_id() == 1) {
      (void)__atomic_fetch_add(&contentions, 1U, __ATOMIC_RELAXED);
      // With serialization this is the actual failed try_lock boundary. The
      // peer cannot snapshot the old PTE; let the owner complete before retry.
      __atomic_store_n(&arrived, round_base + 2, __ATOMIC_RELEASE);
    }
  }

  void committed(PhysAddr root, VirtAddr fault_address, PhysAddr page) {
    if (target && root == target->pgd_phys && fault_address == address && arch::get_current_cpu_id() == 0 &&
        (unmap || file)) {
      // The peer may unmap immediately after resolve_fault releases vm_lock_.
      owner_page = page;
    }
  }

  bool peer() {
    peer_ok = arch::get_current_cpu_id() == 1;
    u32 base = 0;
    for (u32 round = 0; round < scenarios; ++round) {
      __atomic_store_n(&arrived, base + 1, __ATOMIC_RELEASE);
      wait_for_phase(phase, base + 1);
      RootSwitch root;
      if (active_fork || active_cow) {
        root.install(target);
        peer_ok = active_byte(*target, resident_byte) && peer_ok;
      }
      if (cow_oom) {
        peer_ok = !target->resolve_fault(address, mm::UserFaultAccess::Write, true) && peer_ok;
        if (active_cow) {
          peer_ok = Pfa::page_ref_get(original) == 2 && active_byte(*target, resident_byte) && peer_ok;
        }
        __atomic_store_n(&arrived, base + 3, __ATOMIC_RELEASE);
        base += milestones;
        wait_for_phase(phase, base + 1);
      }
      if (file) {
        file->shrink(0, process::user_space::revoke_file_pages);
      } else if (fork) {
        auto transaction = target->lock_vm();
        peer_ok = static_cast<bool>(Tables::clone_user_page_tables(target->pgd_phys, clone->pgd_phys)) && peer_ok;
        const auto *pte = Tables::get_user_pte(clone->pgd_phys, address);
        peer_page = pte && pte->is_valid() ? pte->get_phys_addr() : 0;
        peer_ok = peer_page != 0 && peer_ok;
      } else if (unmap || fork_unmap) {
        unmap_peer();
        if (active_fork) {
          u8 byte = 0;
          peer_ok = tlb_active(*target) && !tlb_read(byte, address) && peer_ok;
          peer_ok = root.restore() && peer_ok;
        }
      } else {
        peer_ok = target->resolve_fault(address, mm::UserFaultAccess::Write, !demand) && peer_ok;
        const auto *pte = Tables::get_user_pte(target->pgd_phys, address);
        peer_page = pte ? pte->get_phys_addr() : 0;
      }
      __atomic_store_n(&arrived, base + 3, __ATOMIC_RELEASE);
      if (active_cow) {
        wait_for_phase(phase, base + 3);
        peer_ok = active_byte(*target, private_byte) && peer_ok;
        __atomic_store_n(&arrived, base + 4, __ATOMIC_RELEASE);
        wait_for_phase(phase, base + 4);
        peer_ok = target->unmap_range(address, address + page_size).has_value() && peer_ok;
        __atomic_store_n(&arrived, base + 5, __ATOMIC_RELEASE);
        wait_for_phase(phase, base + 5);
        peer_ok = active_byte(*target, recycled_byte) && !write_private_byte() && peer_ok;
        peer_ok = root.restore() && peer_ok;
        __atomic_store_n(&arrived, base + milestones, __ATOMIC_RELEASE);
      }
      wait_for_phase(phase, base + milestones);
      base += milestones;
    }
    return peer_ok;
  }

  void unmap_peer() {
    auto transaction = target->lock_vm();
    const auto *pte = Tables::get_user_pte(target->pgd_phys, address);
    peer_page = pte && pte->is_valid() ? pte->get_phys_addr() : 0;
    Tables::unmap_user_page(target->pgd_phys, address);
    peer_ok = target->remove_vma(address, address + page_size) && peer_page != 0 && peer_ok;
  }

  void owner() {
    for (u32 round = 0; round < scenarios; ++round) {
      wait_for_phase(arrived, round_base + 1);
      active_cow = round == 7;
      cow_oom = round == 6 || active_cow;
      demand = round != 0 && !cow_oom;
      unmap = round == 2;
      fork = round == 3;
      active_fork = round == 5;
      fork_unmap = round == 4 || active_fork;
      snapshots = 0;
      contentions = 0;
      if (round != 0) {
        end_case();
        start_case(cases[round]);
      }
      if (round == 8) {
        shrink_fault();
      } else {
        owner_round();
      }
      __atomic_store_n(&phase, round_base + milestones, __ATOMIC_RELEASE);
      round_base += milestones;
    }
  }

  void shrink_fault() {
    const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
    const auto pages = Pfa::get_memory_stats().free_pages;
    auto space = process::user_space::create_user_address_space();
    file = mm::SharedPages::create(1, &resident_byte);
    smp_require(space && file && file->page(0));
    target = moss::move(*space);
    constexpr u32 flags = process::vma_flags::READ | process::vma_flags::FILE_MAPPING;
    smp_require(target->add_vma(address, address + page_size, flags, process::VmaType::MMAP, nullptr, 0, 0, file));
    original = *file->page(0);
    owner_page = 0;
    bool past_eof = false;
    const bool resolved = target->resolve_fault(address, mm::UserFaultAccess::Read, false, nullptr, &past_eof);
    __atomic_store_n(&phase, round_base + 2, __ATOMIC_RELEASE);
    wait_for_phase(arrived, round_base + 3);
    ut::expect(peer_ok && affinity_valid() && snapshots == 1 && contentions == 1);
    ut::expect(!resolved && past_eof && owner_page == 0);
    const auto *pte = Tables::get_user_pte(target->pgd_phys, address);
    ut::expect((!pte || !pte->is_valid()) && !file->page(0) && Pfa::page_ref_get(original) == 0);

    // Disarm the hooks before faulting the same VMA back in. The allocator may reuse the frame.
    auto view = moss::move(target);
    smp_require(file->grow(1, [](const mm::SharedPages &) { return usize{1}; }));
    const auto frame = file->page(0);
    smp_require(frame && view->resolve_fault(address, mm::UserFaultAccess::Read, false, nullptr, &past_eof));
    pte = Tables::get_user_pte(view->pgd_phys, address);
    ut::expect(!past_eof && pte && pte->is_valid() && pte->is_shared() && pte->get_phys_addr() == *frame);
    ut::expect(Pfa::page_ref_get(*frame) == 2 && *reinterpret_cast<const u8 *>(phys_to_virt(*frame)) == 0);
    view.reset();
    ut::expect(Pfa::page_ref_get(*frame) == 1);
    file.reset();
    ut::expect(Pfa::page_ref_get(*frame) == 0 && Pfa::get_memory_stats().free_pages == pages);
    ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  }

  void owner_round() {
    if (fork_unmap) {
      fork_unmap_round();
      return;
    }
    const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
    const auto pages = Pfa::get_memory_stats().free_pages;
    auto original_space = process::user_space::create_user_address_space();
    auto copied_space = process::user_space::create_user_address_space();
    smp_require(original_space && copied_space);
    source = moss::move(*original_space);
    target = moss::move(*copied_space);
    constexpr u32 flags = process::vma_flags::READ | process::vma_flags::WRITE;
    smp_require(source->add_vma(address, address + page_size, flags));
    smp_require(target->add_vma(address, address + page_size, flags));
    if (fork) {
      auto cloned_space = process::user_space::create_user_address_space();
      smp_require(cloned_space.has_value());
      clone = moss::move(*cloned_space);
      smp_require(clone->add_vma(address, address + page_size, flags));
    }
    auto allocated = mm::allocate_pages(0);
    smp_require(allocated.has_value());
    original = *allocated;
    auto *bytes = reinterpret_cast<u8 *>(phys_to_virt(original));
    // A nonzero pattern distinguishes the copied contents from demand-zero.
    for (usize index = 0; index < page_size; ++index) {
      bytes[index] = demand ? 0 : resident_byte;
    }
    contents = memory_hash(phys_to_virt(original), page_size);
    smp_require(Tables::map_user_page(source->pgd_phys, address, original, mm::page_perms::USER_RW));
    if (!demand) {
      smp_require(Tables::clone_user_page_tables(source->pgd_phys, target->pgd_phys));
    }
    // COW starts with one shared mapping in each root. Demand starts with an
    // empty target and a separate resident zero-page content oracle in source.
    smp_require(Pfa::page_ref_get(original) == (demand ? 1U : 2U));
    PagePressure pressure;
    RootSwitch root;
    if (cow_oom) {
      const auto cow_leaf = [&](const process::AddressSpace &space) {
        const auto *pte = Tables::get_user_pte(space.pgd_phys, address);
        smp_require(pte && pte->is_valid() && pte->get_phys_addr() == original && pte->is_cow() && !pte->is_writable());
        return pte->raw;
      };
      const auto source_before = cow_leaf(*source);
      if (active_cow) {
        // Retain the leaf table: pruning would free extra frames and mask a missed VA invalidation.
        smp_require(target->add_vma(address + page_size, address + 2 * page_size, flags));
        smp_require(target->resolve_fault(address + page_size, mm::UserFaultAccess::Read, false));
      }
      smp_require(pressure.acquire(1));
      if (active_cow) {
        root.install(target);
        smp_require(active_byte(*target, resident_byte));
      }
      const auto before = cow_leaf(*target);
      const bool failed = !target->resolve_fault(address, mm::UserFaultAccess::Write, true);
      __atomic_store_n(&phase, round_base + 2, __ATOMIC_RELEASE);
      wait_for_phase(arrived, round_base + 3);
      ut::expect(failed && peer_ok && snapshots == 2 && contentions == 1);
      smp_require(cow_leaf(*target) == before && cow_leaf(*source) == source_before &&
                  Pfa::page_ref_get(original) == 2);
      ut::expect(memory_hash(phys_to_virt(original), page_size) == contents && Pfa::get_memory_stats().free_pages == 0);
      if (active_cow) {
        ut::expect(active_byte(*target, resident_byte));
      }
      pressure.give_one();
      smp_require(Pfa::get_memory_stats().free_pages == 1);
      snapshots = 0;
      contentions = 0;
      round_base += milestones;
    }
    owner_page = 0;
    const bool owner_ok = target->resolve_fault(address, mm::UserFaultAccess::Write, !demand);
    if (!unmap) {
      const auto *owner_pte = Tables::get_user_pte(target->pgd_phys, address);
      owner_page = owner_pte ? owner_pte->get_phys_addr() : 0;
    }
    __atomic_store_n(&phase, round_base + 2, __ATOMIC_RELEASE);
    wait_for_phase(arrived, round_base + 3);
    ut::expect(owner_ok && peer_ok && affinity_valid());
    if (unmap) {
      const auto *pte = Tables::get_user_pte(target->pgd_phys, address);
      ut::expect(owner_page != 0 && peer_page == owner_page && (!pte || !pte->is_valid()) &&
                 !target->find_vma(address) && Pfa::page_ref_get(owner_page) == 0);
      ut::expect(Pfa::page_ref_get(original) == 1 && memory_hash(phys_to_virt(original), page_size) == contents);
      ut::expect(snapshots == 1 && contentions == 1);
      target.reset();
      source.reset();
      ut::expect(Pfa::get_memory_stats().free_pages == pages);
      ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
      return;
    }
    if (fork) {
      const auto *parent_pte = Tables::get_user_pte(target->pgd_phys, address);
      const auto *child_pte = Tables::get_user_pte(clone->pgd_phys, address);
      ut::expect(owner_page != 0 && owner_page != original && peer_page == owner_page && parent_pte && child_pte &&
                 parent_pte->get_phys_addr() == owner_page && child_pte->get_phys_addr() == owner_page &&
                 parent_pte->is_cow() && child_pte->is_cow() && !parent_pte->is_writable() &&
                 !child_pte->is_writable() && Pfa::page_ref_get(owner_page) == 2);
      ut::expect(Pfa::page_ref_get(original) == 1 && memory_hash(phys_to_virt(original), page_size) == contents &&
                 memory_hash(phys_to_virt(owner_page), page_size) == contents);
      ut::expect(snapshots == 1 && contentions == 1);
      clone.reset();
      target.reset();
      source.reset();
      ut::expect(Pfa::get_memory_stats().free_pages == pages);
      ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
      return;
    }
    ut::expect(owner_page != 0 && owner_page == peer_page && owner_page != original);
    if (cow_oom) {
      ut::expect(Pfa::get_memory_stats().free_pages == 0);
      if (!active_cow) {
        pressure.release();
      }
    }
    const auto old_refs = Pfa::page_ref_get(original);
    const bool ownership =
        old_refs == 1 && peer_page != 0 && peer_page != original && Pfa::page_ref_get(peer_page) == 1;
    if (!ut::expect(ownership)) {
      // A red run may already have freed a frame still mapped by source. Do
      // not dereference it or run destructors that would release it twice.
      end_case();
      finish("fault_ownership");
    }
    const auto *source_pte = Tables::get_user_pte(source->pgd_phys, address);
    const auto *target_pte = Tables::get_user_pte(target->pgd_phys, address);
    ut::expect(source_pte && source_pte->get_phys_addr() == original && source_pte->is_cow() == !demand &&
               source_pte->is_writable() == demand);
    ut::expect(target_pte && target_pte->get_phys_addr() == peer_page && !target_pte->is_cow() &&
               target_pte->is_writable());
    ut::expect(memory_hash(phys_to_virt(original), page_size) == contents);
    ut::expect(memory_hash(phys_to_virt(peer_page), page_size) == contents);
    ut::expect(snapshots == 1 && contentions == 1);
    // A resident retry must neither refill modified bytes nor relax protection.
    auto *private_bytes = reinterpret_cast<u8 *>(phys_to_virt(peer_page));
    private_bytes[0] ^= 0xff; // Flip every bit of one byte to distinguish a refill.
    if (active_cow) {
      // Both copies initially match. Publish the changed byte before either CPU reloads its root.
      __atomic_store_n(&phase, round_base + 3, __ATOMIC_RELEASE);
      ut::expect(active_byte(*target, private_byte));
      wait_for_phase(arrived, round_base + 4);
      ut::expect(peer_ok);
    }
    const auto modified = memory_hash(phys_to_virt(peer_page), page_size);
    ut::expect(target->resolve_fault(address, mm::UserFaultAccess::Read, false));
    ut::expect(memory_hash(phys_to_virt(peer_page), page_size) == modified);
    ut::expect(!target->resolve_fault(address, mm::UserFaultAccess::Execute, false));
    if (!demand) {
      ut::expect(!source->resolve_fault(address, mm::UserFaultAccess::Write, false));
    }
    if (active_cow) {
      reuse_private_page();
      Scheduler::use_address_space(source);
      ut::expect(active_byte(*source, resident_byte) && memory_hash(phys_to_virt(original), page_size) == contents);
      ut::expect(root.restore());
      pressure.release();
    }
    target.reset();
    if (active_cow) {
      ut::expect(Pfa::page_ref_get(peer_page) == 0 && Pfa::page_ref_get(original) == 1);
    }
    source.reset();
    if (active_cow) {
      ut::expect(Pfa::page_ref_get(original) == 0);
    }
    ut::expect(Pfa::get_memory_stats().free_pages == pages);
    ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  }

  void reuse_private_page() {
    // Prime a writable translation after the resident retry's own invalidation. CPU 1 revokes it.
    smp_require(tlb_active(*target) && write_private_byte());
    __atomic_store_n(&phase, round_base + 4, __ATOMIC_RELEASE);
    wait_for_phase(arrived, round_base + 5);
    const auto *leaf = Tables::get_user_pte(target->pgd_phys, address);
    smp_require(peer_ok && leaf && leaf->raw == 0 && !target->find_vma(address));
    smp_require(Pfa::page_ref_get(peer_page) == 0 && Pfa::get_memory_stats().free_pages == 1);
    auto recycled = mm::allocate_pages(0);
    smp_require(recycled && *recycled == peer_page && Pfa::page_ref_get(*recycled) == 1);
    auto *bytes = reinterpret_cast<u8 *>(phys_to_virt(*recycled));
    moss::memset(bytes, recycled_byte, page_size);
    // Probe the hole before remapping can issue another invalidation, while we own the recycled frame.
    u8 byte = 0;
    ut::expect(tlb_active(*target) && !tlb_read(byte, address) && !write_private_byte());
    ut::expect(*bytes == recycled_byte);
    {
      auto transaction = target->lock_vm();
      smp_require(target->add_vma(address, address + page_size, process::vma_flags::READ));
      smp_require(Tables::map_user_page(target->pgd_phys, address, *recycled, mm::page_perms::USER_RO));
    }
    ut::expect(active_byte(*target, recycled_byte) && !write_private_byte());
    __atomic_store_n(&phase, round_base + 5, __ATOMIC_RELEASE);
    wait_for_phase(arrived, round_base + milestones);
    ut::expect(peer_ok && *bytes == recycled_byte && leaf->is_valid() && leaf->get_phys_addr() == *recycled &&
               !leaf->is_cow() && !leaf->is_writable() && Pfa::page_ref_get(*recycled) == 1);
  }

  void fork_unmap_round() {
    const auto heap = mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes;
    const auto pages = Pfa::get_memory_stats().free_pages;
    auto parent = process::user_space::create_user_address_space();
    auto child = process::user_space::create_user_address_space();
    smp_require(parent && child);
    target = moss::move(*parent);
    clone = moss::move(*child);
    constexpr u32 flags = process::vma_flags::READ | process::vma_flags::WRITE;
    smp_require(target->add_vma(address, address + page_size, flags));
    auto allocated = mm::allocate_pages(0);
    smp_require(allocated.has_value());
    original = *allocated;
    auto *bytes = reinterpret_cast<u8 *>(phys_to_virt(original));
    for (usize index = 0; index < page_size; ++index) {
      bytes[index] = resident_byte;
    }
    contents = memory_hash(phys_to_virt(original), page_size);
    smp_require(Tables::map_user_page(target->pgd_phys, address, original, mm::page_perms::USER_RW));

    const auto *leaf = Tables::get_user_pte(target->pgd_phys, address);
    smp_require(leaf && leaf->is_writable());
    const auto child_hash = page_table_hash(clone->pgd_phys);
    PagePressure pressure;
    smp_require(pressure.acquire(1));
    pressure.give_one();
    bool cloned = false;
    bool metadata_copied = false;
    {
      auto transaction = target->lock_vm();
      __atomic_store_n(&phase, round_base + 1, __ATOMIC_RELEASE);
      wait_for_phase(arrived, round_base + 2);
      const auto before = leaf->raw;
      // Exhaust the table reserve while the peer waits to unmap, then retry on the same roots.
      const auto failed = Tables::clone_user_page_tables(target->pgd_phys, clone->pgd_phys);
      smp_require(!failed && failed.error() == ErrorCode::OutOfMemory);
      ut::expect(Pfa::get_memory_stats().free_pages == 1 && Pfa::page_ref_get(original) == 1);
      ut::expect(leaf->raw == before && memory_hash(phys_to_virt(original), page_size) == contents);
      ut::expect(page_table_hash(clone->pgd_phys) == child_hash && !Tables::get_user_pte(clone->pgd_phys, address));
      pressure.release();
      cloned = static_cast<bool>(Tables::clone_user_page_tables(target->pgd_phys, clone->pgd_phys));
      auto vma = target->find_vma(address);
      metadata_copied = vma && clone->add_vma(vma->start_addr, vma->end_addr, vma->flags);
      __atomic_store_n(&phase, round_base + 2, __ATOMIC_RELEASE);
    }
    wait_for_phase(arrived, round_base + 3);
    const auto *parent_pte = Tables::get_user_pte(target->pgd_phys, address);
    const auto *child_pte = Tables::get_user_pte(clone->pgd_phys, address);
    const bool child_owned = child_pte && child_pte->is_valid() && child_pte->get_phys_addr() == original;
    ut::expect(cloned && metadata_copied && peer_ok && affinity_valid());
    ut::expect((!parent_pte || !parent_pte->is_valid()) && !target->find_vma(address) && peer_page == original);
    ut::expect(child_owned && child_pte->is_cow() && !child_pte->is_writable() && clone->find_vma(address) &&
               Pfa::page_ref_get(original) == 1);
    if (child_owned) {
      ut::expect(memory_hash(phys_to_virt(original), page_size) == contents);
    }
    ut::expect(snapshots == 0 && contentions == 1);
    clone.reset();
    target.reset();
    ut::expect(Pfa::get_memory_stats().free_pages == pages);
    ut::expect(mm::RuntimeHeapAllocator::get_heap_stats().allocated_bytes == heap);
  }
};
FaultTransactions *fault_transactions = nullptr;

static void empty_case() {}
void register_fault_smp() {
  ut::register_suite("mm.concurrent", [] {
    for (const auto *name : FaultTransactions::cases) {
      ut::register_test(name, empty_case);
    }
  });
}

long start_fault_smp() {
  const char *selection = selected_suite();
  if (ut::same_id(selection, "mm.concurrent")) {
    start_case("cow_fault");
    smp_require(g_num_cpus >= 2);
    fault_transactions = new FaultTransactions();
    return 3; // The same real fork/affinity/reap protocol as mm.lifetime.
  }
  return 0;
}

long control_fault_smp(long op, long arg1, [[maybe_unused]] long arg2) {
  const char *selection = selected_suite();
  const char *active_case = running_case();
  if (ut::same_id(selection, "mm.concurrent") && active_case && fault_transactions) {
    if (op == 7 && arg1 == 0) {
      arch::enable_interrupts();
      return fault_transactions->peer() ? 1 : 0;
    }
    if (op == 8) {
      smp_require(arg1 && affinity_valid());
      arch::enable_interrupts();
      fault_transactions->owner();
      return 0;
    }
    if (op == 9) {
      ut::expect(arg1 && affinity_valid());
      delete fault_transactions;
      fault_transactions = nullptr;
      end_case();
      finish();
    }
  }
  invalid_control();
}
extern "C" void moss_validation_cow_snapshot(PhysAddr root, VirtAddr address) noexcept {
  if (fault_transactions) {
    fault_transactions->snapshot(root, address);
  }
}

extern "C" void moss_validation_demand_snapshot(PhysAddr root, VirtAddr address) noexcept {
  if (fault_transactions) {
    fault_transactions->snapshot(root, address);
  }
}

extern "C" void moss_validation_demand_committed(PhysAddr root, VirtAddr address, PhysAddr page) noexcept {
  if (fault_transactions) {
    fault_transactions->committed(root, address, page);
  }
}

void fault_contended(PhysAddr root) {
  if (fault_transactions) {
    fault_transactions->contended(root);
  }
}
} // namespace moss::test::validation
