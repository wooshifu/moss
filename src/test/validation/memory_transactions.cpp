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
#include "validation/memory_cases.hpp"
#include "validation/memory_internal.hpp"
#include "validation/memory_layout.hpp"

using namespace moss::kernel;
namespace ut = boost::ut;
namespace bench = moss::bench;
using moss::test::validation::HeapPressure;

namespace moss::test::validation {
static void stack_growth(process::AddressSpace &space) {
  using namespace process;
  using Access = mm::UserFaultAccess;
  const VirtAddr top = user_layout::STACK_TOP;
  const VirtAddr initial = top - user_layout::STACK_SIZE;
  const VirtAddr limit = top - user_layout::STACK_MAX;
  const VirtAddr blocker = limit + page_size;
  const VirtAddr guard = blocker + page_size;
  constexpr u32 flags = vma_flags::READ | vma_flags::WRITE | vma_flags::DEMAND_ZERO;
  if (!ut::expect(space.add_vma(initial, top, flags, VmaType::STACK))) {
    return;
  }
  ut::expect(!space.add_vma(initial - page_size, initial, vma_flags::DEMAND_ZERO, VmaType::MMAP));

  VirtAddr grown = top;
  const auto denied = [&](VirtAddr address, Access access) {
    grown = top;
    const auto free_before = mm::PageFrameAllocator::get_memory_stats().free_pages;
    ut::expect(!space.resolve_fault(address, access, false, &grown));
    const auto stack = space.find_vma(top - 1);
    ut::expect(grown == 0 && stack && stack->start_addr == initial && stack->end_addr == top);
    const auto *pte = mm::PageTableManager::get_user_pte(space.pgd_phys, address);
    ut::expect((!pte || !pte->is_valid()) && mm::PageFrameAllocator::get_memory_stats().free_pages == free_before);
  };
  denied(top, Access::Read);
  denied(limit - 1, Access::Write);
  denied(initial - 1, Access::Execute);

  // A nonresident PROT_NONE mapping must block both adjacent growth and a jump across it.
  if (!ut::expect(space.add_vma(blocker, guard, vma_flags::DEMAND_ZERO, VmaType::MMAP))) {
    return;
  }
  denied(guard + page_size - 1, Access::Write);
  denied(limit, Access::Read);

  // Leave exactly one guard page, then retry the same lower bound after removing the blocker.
  ut::expect(space.resolve_fault(guard + page_size, Access::Write, false, &grown) && grown == guard + page_size);
  ut::expect(!space.add_vma(guard, guard + page_size, flags, VmaType::MMAP));
  ut::expect(!space.find_vma(guard) && !space.allows_user_access(guard, page_size, vma_flags::READ));
  const auto *guard_leaf = mm::PageTableManager::get_user_pte(space.pgd_phys, guard);
  ut::expect(!guard_leaf || !guard_leaf->is_valid());
  ut::expect(space.remove_vma(blocker, guard));
  ut::expect(space.resolve_fault(limit, Access::Read, false, &grown) && grown == limit);
  const auto *leaf = mm::PageTableManager::get_user_pte(space.pgd_phys, limit);
  if (!ut::expect(leaf && leaf->is_valid() && leaf->is_writable())) {
    return;
  }
  const auto original = *leaf;
  const auto unmapped = space.unmap_range(limit, top);
  ut::expect(!unmapped && unmapped.error() == ErrorCode::InvalidArgument);
  const auto stack = space.find_vma(limit);
  ut::expect(stack && stack->type == VmaType::STACK && stack->start_addr == limit && stack->end_addr == top);
  const auto *retained = mm::PageTableManager::get_user_pte(space.pgd_phys, limit);
  ut::expect(retained && retained->raw == original.raw &&
             mm::PageFrameAllocator::page_ref_get(original.get_phys_addr()) == 1);
  ut::expect(!space.add_vma(limit - page_size, limit, flags, VmaType::MMAP));
  u8 value = 1;
  ut::expect(space.copy_from_user(&value, limit, sizeof(value)) == 0 && value == 0);
  ut::expect(space.resolve_fault(top - 1, Access::Write, false, &grown) && grown == 0);
}

void map_preserves_existing() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  const auto free_before = Pfa::get_memory_stats().free_pages;
  {
    auto space = process::user_space::create_user_address_space();
    if (!ut::expect(space.has_value())) {
      return;
    }
    auto original = mm::allocate_pages(0);
    auto replacement = mm::allocate_pages(0);
    if (!ut::expect(original && replacement)) {
      if (original) {
        (void)mm::free_pages(*original, 0);
      }
      if (replacement) {
        (void)mm::free_pages(*replacement, 0);
      }
      return;
    }
    constexpr VirtAddr address = process::user_layout::CODE_BASE;
    const PhysAddr root = (*space)->pgd_phys;
    if (!ut::expect(Tables::map_user_page(root, address, *original, mm::page_perms::USER_RO).has_value())) {
      (void)mm::free_pages(*original, 0);
      (void)mm::free_pages(*replacement, 0);
      return;
    }
    auto *pte = Tables::get_user_pte(root, address);
    const auto before = *pte;
    const auto free_mapped = Pfa::get_memory_stats().free_pages;
    const auto result = Tables::map_user_page(root, address, *replacement, mm::page_perms::USER_RW);
    ut::expect(!result && result.error() == ErrorCode::AlreadyExists);
    ut::expect(pte->raw == before.raw);
    ut::expect(Pfa::page_ref_get(*original) == 1 && Pfa::page_ref_get(*replacement) == 1);
    ut::expect(Pfa::get_memory_stats().free_pages == free_mapped);
    // This address space was never installed. Restore ownership for cleanup
    // even on the old, broken implementation that overwrites the leaf.
    *pte = before;
    ut::expect(mm::free_pages(*replacement, 0).has_value());
    stack_growth(**space);
  }
  ut::expect(Pfa::get_memory_stats().free_pages == free_before);
}

static void discard_private_pages(process::AddressSpace &space) {
  using namespace process;
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  constexpr VirtAddr base = user_layout::MMAP_BASE;
  constexpr VirtAddr gap = base + 2 * page_size;
  constexpr VirtAddr end = gap + 2 * page_size;
  constexpr VirtAddr addresses[] = {base, base + page_size, gap + page_size};
  constexpr u32 flags = vma_flags::READ | vma_flags::WRITE | vma_flags::DEMAND_ZERO;
  constexpr u8 markers[] = {0x31, 0x52, 0x73};
  mm::PageTableEntry original[3];
  for (usize i = 0; i < 3; ++i) {
    const auto address = addresses[i];
    if (!ut::expect(space.add_vma(address, address + page_size, flags, VmaType::MMAP)) ||
        !ut::expect(space.copy_to_user(address, &markers[i], 1) == 0)) {
      return;
    }
    const auto *leaf = Tables::get_user_pte(space.pgd_phys, address);
    if (!ut::expect(leaf && leaf->is_valid())) {
      return;
    }
    original[i] = *leaf;
  }
  constexpr VirtAddr cursor = end + page_size;
  space.mmap_next = cursor;
  const auto check_layout = [&](u32 second_flags) {
    ut::expect(space.mmap_next == cursor && space.vmas.size() == 3 && !space.find_vma(gap));
    for (const auto address : addresses) {
      const auto vma = space.find_vma(address);
      const auto expected = address == addresses[1] ? second_flags : flags;
      ut::expect(vma && vma->type == VmaType::MMAP && vma->start_addr == address &&
                 vma->end_addr == address + page_size && vma->flags == expected);
    }
  };

  const auto free_mapped = Pfa::get_memory_stats().free_pages;
  const auto rejected = space.discard_range(base, end);
  ut::expect(!rejected && rejected.error() == ErrorCode::NotFound);
  check_layout(flags);
  ut::expect(Pfa::get_memory_stats().free_pages == free_mapped);
  for (usize i = 0; i < 3; ++i) {
    const auto *leaf = Tables::get_user_pte(space.pgd_phys, addresses[i]);
    ut::expect(leaf && leaf->raw == original[i].raw && Pfa::page_ref_get(original[i].get_phys_addr()) == 1);
    u8 value = 0;
    ut::expect(space.copy_from_user(&value, addresses[i], 1) == 0 && value == markers[i]);
  }

  // The neighbor beyond the gap keeps the leaf table alive, so only the two data frames can be freed.
  if (!ut::expect(space.protect_range(addresses[1], gap, 0).has_value()) ||
      !ut::expect(Tables::resident_user_pages(space.pgd_phys) == 3) ||
      !ut::expect(space.discard_range(base, gap).has_value())) {
    return;
  }
  check_layout(vma_flags::DEMAND_ZERO);
  ut::expect(Pfa::get_memory_stats().free_pages == free_mapped + 2);
  ut::expect(Tables::resident_user_pages(space.pgd_phys) == 1);
  for (usize i = 0; i < 2; ++i) {
    const auto *leaf = Tables::get_user_pte(space.pgd_phys, addresses[i]);
    ut::expect(leaf && leaf->raw == 0 && Pfa::page_ref_get(original[i].get_phys_addr()) == 0);
  }
  u8 value = 0;
  ut::expect(space.copy_from_user(&value, addresses[2], 1) == 0 && value == markers[2]);
  ut::expect(space.copy_from_user(&value, base, 1) == 0 && value == 0);
  ut::expect(Tables::resident_user_pages(space.pgd_phys) == 2);
  ut::expect(space.protect_range(addresses[1], gap, vma_flags::READ).has_value());
  value = 1;
  ut::expect(space.copy_from_user(&value, addresses[1], 1) == 0 && value == 0);
  ut::expect(Tables::resident_user_pages(space.pgd_phys) == 3);
  ut::expect(space.unmap_range(base, end).has_value());
}

static void sparse_private_range(process::AddressSpace &space) {
  using namespace process;
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  constexpr VirtAddr base = user_layout::MMAP_BASE;
  // The sentinel shares the last leaf table and stops below the stack guard even on Sv39.
  const VirtAddr guard = user_layout::STACK_TOP - user_layout::STACK_MAX - page_size;
  const VirtAddr end = guard - page_size;
  constexpr u32 rw = vma_flags::READ | vma_flags::WRITE;
  constexpr u32 flags = rw | vma_flags::DEMAND_ZERO;
  constexpr u8 sentinel = 0xA5;
  const auto root = space.pgd_phys;
  if (!ut::expect(mm::break_virtual_address(base).pgd_index != mm::break_virtual_address(end - page_size).pgd_index) ||
      !ut::expect(space.add_vma(base, end, flags, VmaType::MMAP)) ||
      !ut::expect(space.add_vma(end, guard, flags, VmaType::MMAP)) ||
      !ut::expect(space.copy_to_user(end, &sentinel, 1) == 0)) {
    return;
  }
  const auto *neighbor = Tables::get_user_pte(root, end);
  if (!ut::expect(neighbor && neighbor->is_writable())) {
    return;
  }
  const auto original = *neighbor;
  const auto free_with_sentinel = Pfa::get_memory_stats().free_pages;
  const auto check_sentinel = [&] {
    const auto *leaf = Tables::get_user_pte(root, end);
    ut::expect(leaf && leaf->raw == original.raw && Pfa::page_ref_get(original.get_phys_addr()) == 1);
    u8 value = 0;
    ut::expect(space.allows_user_access(end, page_size, rw) && space.copy_from_user(&value, end, 1) == 0 &&
               value == sentinel);
  };

  struct Probe {
    VirtAddr address;
    u8 marker;
    PhysAddr frame = 0;
  };
  Probe pages[] = {{.address = base, .marker = 0x31},
                   {.address = base + (1ULL << 30), .marker = 0x52},
                   {.address = end - page_size, .marker = 0x73}};
  for (auto &page : pages) {
    ut::expect(space.copy_to_user(page.address, &page.marker, 1) == 0);
    const auto *leaf = Tables::get_user_pte(root, page.address);
    if (!ut::expect(leaf && leaf->is_writable())) {
      return;
    }
    page.frame = leaf->get_phys_addr();
  }

  // Restore retained PROT_NONE leaves once, then discard them while inaccessible.
  constexpr u32 protections[] = {0, vma_flags::READ, 0};
  for (const auto access : protections) {
    ut::expect(space.protect_range(base, end, access).has_value());
    ut::expect(Tables::resident_user_pages(root) == 4);
    for (const auto &page : pages) {
      const auto *leaf = Tables::get_user_pte(root, page.address);
      ut::expect(leaf && leaf->is_valid() == (access != 0) && !leaf->is_writable() &&
                 leaf->get_phys_addr() == page.frame && Pfa::page_ref_get(page.frame) == 1);
      ut::expect(space.copy_to_user(page.address, &page.marker, 1) == 1);
      u8 value = 0;
      if (access == 0) {
        ut::expect(space.copy_from_user(&value, page.address, 1) == 1);
      } else {
        ut::expect(space.copy_from_user(&value, page.address, 1) == 0 && value == page.marker);
      }
    }
    check_sentinel();
  }

  const auto check_released = [&] {
    for (const auto &page : pages) {
      const auto *leaf = Tables::get_user_pte(root, page.address);
      ut::expect((!leaf || leaf->raw == 0) && Pfa::page_ref_get(page.frame) == 0);
    }
    ut::expect(Tables::resident_user_pages(root) == 1 && Pfa::get_memory_stats().free_pages == free_with_sentinel);
    check_sentinel();
  };
  ut::expect(space.discard_range(base, end).has_value());
  check_released();
  const auto vma = space.find_vma(base);
  ut::expect(vma && vma->start_addr == base && vma->end_addr == end && vma->flags == vma_flags::DEMAND_ZERO);
  ut::expect(space.protect_range(base, end, rw).has_value());
  check_released();
  for (auto &page : pages) {
    u8 value = page.marker;
    ut::expect(space.copy_from_user(&value, page.address, 1) == 0 && value == 0);
    const auto *leaf = Tables::get_user_pte(root, page.address);
    if (!ut::expect(leaf && leaf->is_writable() && Pfa::page_ref_get(leaf->get_phys_addr()) == 1)) {
      return;
    }
    page.frame = leaf->get_phys_addr();
  }
  ut::expect(space.unmap_range(base, end).has_value());
  ut::expect(space.vmas.size() == 1 && !space.find_vma(base));
  check_released();
  ut::expect(space.unmap_range(end, guard).has_value());
  ut::expect(Pfa::page_ref_get(original.get_phys_addr()) == 0 && Tables::resident_user_pages(root) == 0);
}

void unmap_reclaims_tables() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  auto space = process::user_space::create_user_address_space();
  if (!ut::expect(space.has_value())) {
    return;
  }
  const PhysAddr root = (*space)->pgd_phys;
  const auto baseline = Pfa::get_memory_stats().free_pages;
  constexpr VirtAddr base = process::user_layout::CODE_BASE;
  // Adjacent leaves share a table; distant leaves also exercise parent-table
  // reclamation. Unmapping one must preserve the other and all kernel entries.
  constexpr VirtAddr offsets[] = {page_size, 1ULL << 21, 1ULL << 30};
  for (const auto offset : offsets) {
    auto first = mm::allocate_pages(0);
    auto second = mm::allocate_pages(0);
    if (!ut::expect(first && second)) {
      if (first) {
        (void)mm::free_pages(*first, 0);
      }
      if (second) {
        (void)mm::free_pages(*second, 0);
      }
      return;
    }
    const auto a = Tables::map_user_page(root, base, *first, mm::page_perms::USER_RW);
    const auto b = Tables::map_user_page(root, base + offset, *second, mm::page_perms::USER_RO);
    if (!ut::expect(a && b)) {
      if (!a) {
        (void)mm::free_pages(*first, 0);
      }
      if (!b) {
        (void)mm::free_pages(*second, 0);
      }
      return;
    }
    Tables::unmap_user_page(root, base);
    auto *neighbor = Tables::get_user_pte(root, base + offset);
    ut::expect(neighbor && neighbor->is_valid() && neighbor->get_phys_addr() == *second);
    ut::expect(Pfa::page_ref_get(*first) == 0 && Pfa::page_ref_get(*second) == 1);
    Tables::unmap_user_page(root, base + offset);
    Tables::unmap_user_page(root, base + offset); // Repeated unmap is harmless.
    if (!ut::expect(Pfa::get_memory_stats().free_pages == baseline)) {
      return;
    }
  }
  discard_private_pages(**space);
  ut::expect(Pfa::get_memory_stats().free_pages == baseline);
  sparse_private_range(**space);
  ut::expect(Pfa::get_memory_stats().free_pages == baseline);
}

void pte_ppn_roundtrip() {
  // Detached descriptors span the architectural address field, not installed RAM.
#if defined(MOSS_ARCH_RISCV64)
  constexpr unsigned ppn_shift = 10; // Both Sv39 and Sv48 use PTE[53:10].
  constexpr unsigned pa_bits = 56;
#else
  constexpr unsigned ppn_shift = 12;
  constexpr unsigned pa_bits = arch::is_x64 ? 52 : 48;
#endif
  constexpr PhysAddr limit = 1ULL << pa_bits;
  constexpr PhysAddr addresses[] = {0,          page_size,         (1ULL << 32) - page_size,
                                    1ULL << 32, limit - page_size, (limit >> 1) | 0x12345000};
  constexpr u64 permissions[] = {mm::page_perms::USER_RO | mm::page_attr::SW_COW,
                                 mm::page_perms::USER_RW | mm::page_attr::SW_SHARED};
  mm::PageTableEntry entry;
  for (const auto pa : addresses) {
    const u64 raw_ppn = mm::addr_to_page(pa) << ppn_shift;
    for (const auto attrs : permissions) {
      const u64 flags = attrs | (arch::is_arm64 ? mm::page_attr::TABLE : 0);
      entry.set_page(pa, attrs);
      ut::expect((entry.raw & hal::mmu::PTE_ADDR_MASK) == raw_ppn);
      ut::expect((entry.raw & ~hal::mmu::PTE_ADDR_MASK) == flags);
      ut::expect(entry.get_phys_addr() == pa);
      ut::expect(mm::PageTableEntry{raw_ppn | flags}.get_phys_addr() == pa);
    }
  }
}

void map_allocation_rollback() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  const auto free_before = Pfa::get_memory_stats().free_pages;
  {
    auto space = process::user_space::create_user_address_space();
    if (!ut::expect(space.has_value())) {
      return;
    }
    auto page = mm::allocate_pages(0);
    if (!ut::expect(page.has_value())) {
      return;
    }
    // Select a wholly absent root branch in either three- or four-level mode.
    const bool four_levels = Tables::is_user_range(1ULL << 39, page_size);
    const VirtAddr address = four_levels ? 1ULL << 39 : process::user_layout::CODE_BASE;
    const usize needed = four_levels ? 3 : 2;
    PagePressure pressure;
    if (!ut::expect(pressure.acquire(needed))) {
      (void)mm::free_pages(*page, 0);
      return;
    }
    for (usize budget = 0; budget < needed; ++budget) {
      const PhysAddr root = (*space)->pgd_phys;
      const u64 root_before = page_table_hash(root);
      const auto result = Tables::map_user_page(root, address, *page, mm::page_perms::USER_RW);
      ut::expect(!result && result.error() == ErrorCode::OutOfMemory);
      ut::expect(Pfa::get_memory_stats().free_pages == budget);
      ut::expect(page_table_hash(root) == root_before);
      auto *leaf = Tables::get_user_pte(root, address);
      ut::expect(!leaf || !leaf->is_valid());
      ut::expect(Pfa::page_ref_get(*page) == 1);
      // Recover even a partially modified, inactive tree on the failing baseline.
      if (leaf && leaf->is_valid()) {
        leaf->clear();
      }
      (*space)->pgd_phys = 0;
      Tables::free_user_page_tables(root);
      auto fresh = Tables::create_user_page_tables();
      if (!ut::expect(fresh.has_value())) {
        (void)mm::free_pages(*page, 0);
        return;
      }
      (*space)->pgd_phys = *fresh;
      pressure.give_one();
    }
    pressure.release();
    auto mapped = Tables::map_user_page((*space)->pgd_phys, address, *page, mm::page_perms::USER_RW);
    if (!ut::expect(mapped.has_value())) {
      (void)mm::free_pages(*page, 0);
    }
  }
  ut::expect(Pfa::get_memory_stats().free_pages == free_before);
}

void map_rejects_blocks() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  const auto free_before = Pfa::get_memory_stats().free_pages;
  {
    auto space = process::user_space::create_user_address_space();
    auto destination = process::user_space::create_user_address_space();
    if (!ut::expect(space && destination)) {
      return;
    }
    auto page = mm::allocate_pages(0);
    if (!ut::expect(page.has_value())) {
      return;
    }
    constexpr VirtAddr address = process::user_layout::CODE_BASE;
    const PhysAddr root = (*space)->pgd_phys;
    if (!ut::expect(Tables::map_user_page(root, address, *page, mm::page_perms::USER_RW).has_value())) {
      (void)mm::free_pages(*page, 0);
      return;
    }
    const auto free_mapped = Pfa::get_memory_stats().free_pages;
    auto *table = Tables::get_table_from_physical(root);
    const unsigned first_shift = Tables::is_user_range(1ULL << 39, page_size) ? 39 : 30;
    for (unsigned shift = first_shift; shift > 12; shift -= 9) {
      auto &entry = table->entries[(address >> shift) & 511];
      const auto original = entry;
      const auto child_hash = page_table_hash(original.get_phys_addr());
      // Only this inactive address space is changed. Keep backing storage owned
      // and accessible so a broken software walker cannot access arbitrary RAM.
      entry.set_block(original.get_phys_addr(), mm::page_perms::USER_RW & ~mm::page_attr::TABLE);
      const auto block = entry;
      const auto result = Tables::map_user_page(root, address, *page, mm::page_perms::USER_RO);
      ut::expect(!result && result.error() == ErrorCode::NotSupported);
      ut::expect(entry.raw == block.raw);
      ut::expect(page_table_hash(original.get_phys_addr()) == child_hash);
      ut::expect(Pfa::get_memory_stats().free_pages == free_mapped);
      const auto destination_hash = page_table_hash((*destination)->pgd_phys);
      const auto cloned = Tables::clone_user_page_tables(root, (*destination)->pgd_phys);
      ut::expect(!cloned && cloned.error() == ErrorCode::NotSupported);
      ut::expect(page_table_hash((*destination)->pgd_phys) == destination_hash);
      ut::expect(Pfa::get_memory_stats().free_pages == free_mapped);
      ut::expect(entry.raw == block.raw);
      entry = original;
      table = Tables::get_table_from_physical(original.get_phys_addr());
    }
  }
  ut::expect(Pfa::get_memory_stats().free_pages == free_before);
}

void clone_preserves_destination() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  const auto free_before = Pfa::get_memory_stats().free_pages;
  {
    auto source = process::user_space::create_user_address_space();
    auto destination = process::user_space::create_user_address_space();
    if (!ut::expect(source && destination)) {
      return;
    }
    const PhysAddr roots[] = {(*source)->pgd_phys, (*destination)->pgd_phys};
    constexpr VirtAddr address = process::user_layout::CODE_BASE;
    mm::PageTableEntry original[2];
    for (usize i = 0; i < 2; ++i) {
      auto page = mm::allocate_pages(0);
      if (!ut::expect(page.has_value())) {
        return;
      }
      if (!ut::expect(Tables::map_user_page(roots[i], address, *page, mm::page_perms::USER_RW).has_value())) {
        (void)mm::free_pages(*page, 0);
        return;
      }
      original[i] = *Tables::get_user_pte(roots[i], address);
    }
    const auto free_mapped = Pfa::get_memory_stats().free_pages;
    auto cloned = Tables::clone_user_page_tables(roots[0], roots[1]);
    ut::expect(!cloned && cloned.error() == ErrorCode::AlreadyExists);
    auto alias = Tables::clone_user_page_tables(roots[0], roots[0]);
    ut::expect(!alias && alias.error() == ErrorCode::InvalidParameter);
    for (usize i = 0; i < 2; ++i) {
      ut::expect(Tables::get_user_pte(roots[i], address)->raw == original[i].raw);
      ut::expect(Pfa::page_ref_get(original[i].get_phys_addr()) == 1);
    }
    ut::expect(Pfa::get_memory_stats().free_pages == free_mapped);
  }
  ut::expect(Pfa::get_memory_stats().free_pages == free_before);
}

void clone_allocation_rollback() {
  using Tables = mm::PageTableManager;
  using Pfa = mm::PageFrameAllocator;
  const auto free_before = Pfa::get_memory_stats().free_pages;
  {
    auto parent = process::user_space::create_user_address_space();
    auto child = process::user_space::create_user_address_space();
    if (!ut::expect(parent && child)) {
      return;
    }
    const PhysAddr parent_root = (*parent)->pgd_phys;
    const bool four_levels = Tables::is_user_range(1ULL << 39, page_size);
    constexpr VirtAddr base = process::user_layout::CODE_BASE;
    const VirtAddr addresses[] = {base, base + (1ULL << 21), base + (1ULL << 30),
                                  four_levels ? 1ULL << 39 : base + (1ULL << 37)};
    mm::PageTableEntry originals[4];
    for (usize i = 0; i < 4; ++i) {
      auto page = mm::allocate_pages(0);
      if (!ut::expect(page.has_value())) {
        return;
      }
      if (!ut::expect(Tables::map_user_page(parent_root, addresses[i], *page, mm::page_perms::USER_RW).has_value())) {
        (void)mm::free_pages(*page, 0);
        return;
      }
      originals[i] = *Tables::get_user_pte(parent_root, addresses[i]);
      *reinterpret_cast<u64 *>(phys_to_virt(*page)) = 0xc0ffeeULL + i;
    }
    // Straddle a table boundary so the second page still needs a new table after fork.
    constexpr VirtAddr lazy = process::user_layout::MMAP_BASE;
    constexpr VirtAddr shared = lazy - page_size;
    constexpr u32 rw = process::vma_flags::READ | process::vma_flags::WRITE;
    auto memory = mm::SharedPages::create(3 * page_size);
    if (!ut::expect(static_cast<bool>(memory))) {
      return;
    }
    const auto prefix = memory->pages()[0];
    const auto first = memory->pages()[1];
    const auto second = memory->pages()[2];
    if (!ut::expect((*parent)->add_vma(shared, lazy + page_size, rw, process::VmaType::MMAP, nullptr, 0, 0, memory,
                                       memory->pages() + 1, 2)) ||
        !ut::expect((*parent)->resolve_fault(shared, mm::UserFaultAccess::Write, false))) {
      return;
    }
    const auto check_shared = [](PhysAddr root, VirtAddr address, PhysAddr frame) {
      const auto *pte = Tables::get_user_pte(root, address);
      ut::expect(pte && pte->is_valid() && pte->is_shared() && pte->is_writable() && !pte->is_cow() &&
                 pte->get_phys_addr() == frame);
    };
    check_shared(parent_root, shared, first);
    auto recreate_child = [&]() {
      Tables::free_user_page_tables((*child)->pgd_phys);
      (*child)->pgd_phys = 0;
      auto fresh = Tables::create_user_page_tables();
      if (!ut::expect(fresh.has_value())) {
        return false;
      }
      (*child)->pgd_phys = *fresh;
      return true;
    };
    // Measure the real table-page requirement with ample memory, then undo this
    // inactive calibration clone. No parent user instruction can run here.
    const auto before_clone = Pfa::get_memory_stats().free_pages;
    if (!ut::expect(Tables::clone_user_page_tables(parent_root, (*child)->pgd_phys).has_value())) {
      return;
    }
    const usize needed = before_clone - Pfa::get_memory_stats().free_pages;
    if (!ut::expect(needed > 0 && needed <= 16) || !recreate_child()) {
      return;
    }
    for (usize i = 0; i < 4; ++i) {
      *Tables::get_user_pte(parent_root, addresses[i]) = originals[i];
    }
    PagePressure pressure;
    if (!ut::expect(pressure.acquire(needed))) {
      return;
    }
    for (usize budget = 0; budget < needed; ++budget) {
      const PhysAddr child_root = (*child)->pgd_phys;
      const auto root_hash = page_table_hash(child_root);
      const auto *root = Tables::get_table_from_physical(child_root);
      const PhysAddr mixed_pud = four_levels ? root->entries[0].get_phys_addr() : 0;
      const auto pud_hash = mixed_pud ? page_table_hash(mixed_pud) : 0;
      const auto cloned = Tables::clone_user_page_tables(parent_root, child_root);
      ut::expect(!cloned && cloned.error() == ErrorCode::OutOfMemory);
      ut::expect(Pfa::get_memory_stats().free_pages == budget);
      ut::expect(page_table_hash(child_root) == root_hash);
      ut::expect(!mixed_pud || page_table_hash(mixed_pud) == pud_hash);
      check_shared(parent_root, shared, first);
      ut::expect(memory.use_count() == 2 && Pfa::page_ref_get(prefix) == 1 && Pfa::page_ref_get(first) == 2 &&
                 Pfa::page_ref_get(second) == 1);
      for (usize i = 0; i < 4; ++i) {
        const auto *pte = Tables::get_user_pte(parent_root, addresses[i]);
        ut::expect(pte && pte->raw == originals[i].raw);
        ut::expect(Pfa::page_ref_get(originals[i].get_phys_addr()) == 1);
        ut::expect(*reinterpret_cast<const u64 *>(phys_to_virt(originals[i].get_phys_addr())) == 0xc0ffeeULL + i);
      }
      if (!recreate_child()) {
        return;
      }
      for (usize i = 0; i < 4; ++i) {
        *Tables::get_user_pte(parent_root, addresses[i]) = originals[i];
      }
      pressure.give_one();
    }
    // Exactly the required number of pages must suffice, including after all
    // preceding failed attempts; there is no extra reserve hidden in a mock.
    if (!ut::expect(Tables::clone_user_page_tables(parent_root, (*child)->pgd_phys).has_value())) {
      return;
    }
    ut::expect(Pfa::get_memory_stats().free_pages == 0);
    for (usize i = 0; i < 4; ++i) {
      const auto *pte = Tables::get_user_pte((*child)->pgd_phys, addresses[i]);
      ut::expect(pte && pte->is_cow() && pte->get_phys_addr() == originals[i].get_phys_addr());
      ut::expect(Pfa::page_ref_get(originals[i].get_phys_addr()) == 2);
    }
    auto view = (*parent)->find_vma(shared);
    if (!ut::expect(view && (*child)->add_vma(view->start_addr, view->end_addr, view->flags, view->type, nullptr, 0, 0,
                                              view->memory_object, view->shared_pages, view->shared_page_count))) {
      return;
    }
    view.reset();
    const auto child_root = (*child)->pgd_phys;
    check_shared(parent_root, shared, first);
    check_shared(child_root, shared, first);
    ut::expect(!(*child)->resolve_fault(lazy, mm::UserFaultAccess::Write, false));
    const auto *missing = Tables::get_user_pte(child_root, lazy);
    ut::expect(!missing || missing->raw == 0);
    if (!ut::expect(memory.use_count() == 3 && Pfa::page_ref_get(first) == 3 && Pfa::page_ref_get(second) == 1)) {
      return;
    }

    // Retiring the parent frees table pages and leaves the child VMA as the only backing owner.
    memory.reset();
    (*parent).reset();
    ut::expect(Pfa::page_ref_get(prefix) == 1 && Pfa::page_ref_get(first) == 2 && Pfa::page_ref_get(second) == 1);
    ut::expect((*child)->resolve_fault(lazy, mm::UserFaultAccess::Write, false));
    check_shared(child_root, lazy, second);
    ut::expect(Pfa::page_ref_get(second) == 2);
    (*child).reset();
    ut::expect(Pfa::page_ref_get(prefix) == 0 && Pfa::page_ref_get(first) == 0 && Pfa::page_ref_get(second) == 0);
  }
  ut::expect(Pfa::get_memory_stats().free_pages == free_before);
}

void asid_leases() {
  using namespace process;
  const auto before = mm::PageFrameAllocator::get_memory_stats().free_pages;
  auto *thread = CfsScheduler::get_current_task();
  auto proc = g_process_manager->find_process(thread->owner_pid);
  const auto active_asid = proc->address_space()->asid;
  {
    // The software allocator has 256 tags: zero is kernel-only, leaving 255
    // user leases. This worker already owns one, so exhaustion occurs at 254
    // new spaces; releasing alternate leases tests reuse without a full reset.
    shared_ptr<AddressSpace> spaces[255];
    bool used[256]{};
    used[active_asid] = true;
    unsigned count = 0;
    for (; count < 255; ++count) {
      auto next = user_space::create_user_address_space();
      if (!next) {
        ut::expect(next.error() == ErrorCode::ResourceExhausted);
        break;
      }
      const auto tag = (*next)->asid;
      if (!ut::expect(tag > 0 && tag < 256 && !used[tag])) {
        return;
      }
      used[tag] = true;
      spaces[count] = moss::move(*next);
    }
    ut::expect(count == 254); // One live lease belongs to this worker.
    if (count != 254) {
      return;
    }
    for (unsigned i = 0; i < count; i += 2) {
      used[spaces[i]->asid] = false;
      spaces[i].reset();
    }
    for (unsigned i = 0; i < count; i += 2) {
      auto next = user_space::create_user_address_space();
      if (!ut::expect(next.has_value())) {
        return;
      }
      const auto tag = (*next)->asid;
      if (!ut::expect(tag > 0 && tag < 256 && !used[tag])) {
        return;
      }
      used[tag] = true;
      spaces[i] = moss::move(*next);
    }
  }
  ut::expect(mm::PageFrameAllocator::get_memory_stats().free_pages == before);
}

} // namespace moss::test::validation
