// MOSS Memory Management Module - Page Table partition
// Contains: PageTableEntry, PageTable, PageTableManager

export module moss.mm:page_table;

import :core;

import moss.std;
import moss.types;
import moss.result;
import moss.containers;
import moss.arch;
import moss.hal.mmu;
import moss.abi;

// ========================================================================
// page_table.hpp - ARM64 MMU types
// ========================================================================
export namespace moss::kernel::mm {

// Re-export basic types used throughout
using moss::kernel::ErrorCode;
using moss::kernel::KernelResult;
using moss::kernel::PhysAddr;
using moss::kernel::VirtAddr;
using moss::kernel::VoidResult;

// These values are the VMA READ/WRITE/EXEC bits carried across the ABI bridge.
// The process layer statically checks the encoding without an MM -> process import.
enum class UserFaultAccess : u32 { Read = 1U << 0, Write = 1U << 1, Execute = 1U << 2 };

// Borrowed for one complete fault transaction. The caller retains the address
// space/image and excludes VMA/PTE mutation until resolution has finished.
struct UserFaultContext {
  PhysAddr root;
  u32 flags;
  VirtAddr start;
  const u8 *backing;
  usize backing_offset;
  usize backing_size;
  const PhysAddr *shared_pages;
  usize shared_page_count;
};

[[nodiscard]] bool resolve_user_cow_fault(const UserFaultContext &context, VirtAddr far_addr) noexcept;
[[nodiscard]] bool resolve_user_demand_fault(const UserFaultContext &context, VirtAddr far_addr,
                                             UserFaultAccess access) noexcept;

enum class MemoryAttributes : u8 {
  NORMAL_CACHEABLE = 0,
  NORMAL_NON_CACHEABLE = 1,
  DEVICE_nGnRnE = 2,
  DEVICE_nGnRE = 3,
  DEVICE_GRE = 4
};

enum class PageLevel : u32 { PGD = 0, PUD = 1, PMD = 2, PTE = 3 };

enum class PageSize : u64 { Size4KB = PAGE_SIZE, Size2MB = 2ULL * 1024 * 1024, Size1GB = 1024ULL * 1024 * 1024 };

// page_attr and page_perms are re-exported from the MMU HAL.
// This provides architecture-specific PTE bit-field definitions
// (ARM64 descriptors, x64 PTE bits, RISC-V 64 Sv48 PTE bits)
// from a single source of truth in moss.hal.mmu.
namespace page_attr = ::moss::kernel::hal::mmu::page_attr;
namespace page_perms = ::moss::kernel::hal::mmu::page_perms;
static_assert((page_attr::SW_SHARED & hal::mmu::PTE_ADDR_MASK) == 0);

// RISC-V PPN starts at descriptor bit 10 while a byte address starts at bit
// 12. The shifts by 2 below bridge those encodings; other targets store PA bits.
struct PageTableEntry {
  u64 raw;
  constexpr PageTableEntry() : raw(0) {}
  constexpr explicit PageTableEntry(u64 value) : raw(value) {}
  [[nodiscard]] constexpr bool is_valid() const { return raw & page_attr::VALID; }
  [[nodiscard]] constexpr bool is_table() const {
    // ARM64: TABLE bit (bit 1) distinguishes table vs block descriptors.
    // x64: VALID=TABLE=bit 0 (same bit).  Use HUGE_PAGE (PS, bit 7) to
    //         distinguish: table pointer has PS=0, block/hugepage has PS=1.
    // RISC-V 64: VALID=TABLE=bit 0.  Non-leaf = V=1 AND R=W=X=0.
    //         Leaf (block/page) = V=1 AND (R|W|X)!=0.
#if defined(MOSS_ARCH_RISCV64)
    constexpr u64 RWX = page_attr::READ | page_attr::WRITE | page_attr::EXECUTE;
    return (raw & page_attr::VALID) != 0 && (raw & RWX) == 0;
#elif defined(MOSS_ARCH_X64)
    return (raw & page_attr::VALID) != 0 && (raw & page_attr::HUGE_PAGE) == 0;
#else
    return raw & page_attr::TABLE;
#endif
  }
  [[nodiscard]] constexpr bool is_block() const { return is_valid() && !is_table(); }
  [[nodiscard]] constexpr PhysAddr get_phys_addr() const {
    // RISC-V 64: PPN in bits[53:10], physical addr = PPN << 12 = (pte & mask) << 2
#if defined(MOSS_ARCH_RISCV64)
    return (raw & hal::mmu::PTE_ADDR_MASK) << 2;
#else
    return raw & hal::mmu::PTE_ADDR_MASK;
#endif
  }
  // Kernel-only by default. User page-table builders explicitly opt in.
  constexpr void set_table(PhysAddr next_table_pa, [[maybe_unused]] bool user_mapping = false) {
#if defined(MOSS_ARCH_RISCV64)
    // RISC-V 64 non-leaf: V=1, R=W=X=0. TABLE == VALID == bit 0.
    raw = ((next_table_pa >> 2) & hal::mmu::PTE_ADDR_MASK) | page_attr::VALID;
#elif defined(MOSS_ARCH_X64)
    // U/S is AND-ed across levels; only branches containing user pages need U/S.
    raw = (next_table_pa & hal::mmu::PTE_ADDR_MASK) | page_attr::VALID | page_attr::WRITABLE | page_attr::AF |
          (user_mapping ? page_attr::USER : 0);
#else
    raw = (next_table_pa & hal::mmu::PTE_ADDR_MASK) | page_attr::VALID | page_attr::TABLE;
#endif
  }
  constexpr void set_block(PhysAddr block_pa, u64 attributes) {
#if defined(MOSS_ARCH_RISCV64)
    raw = ((block_pa >> 2) & hal::mmu::PTE_ADDR_MASK) | attributes | page_attr::VALID;
#elif defined(MOSS_ARCH_X64)
    raw = (block_pa & hal::mmu::PTE_ADDR_MASK) | attributes | page_attr::VALID | page_attr::HUGE_PAGE;
#else
    raw = (block_pa & hal::mmu::PTE_ADDR_MASK) | attributes | page_attr::VALID;
#endif
  }
  // L3 page descriptor: ARM64/x86 bits[1:0]=0b11; RISC-V 64 leaf PTE (R|W|X ≠ 0).
  constexpr void set_page(PhysAddr page_pa, u64 attributes) {
#if defined(MOSS_ARCH_RISCV64)
    // RISC-V 64 leaf: V=1 + R/W/X from attributes (attributes must include at least R).
    raw = ((page_pa >> 2) & hal::mmu::PTE_ADDR_MASK) | attributes | page_attr::VALID;
#else
    raw = (page_pa & hal::mmu::PTE_ADDR_MASK) | attributes | page_attr::VALID | page_attr::TABLE;
#endif
  }
  constexpr void clear() { raw = 0; }

  // ---- COW (Copy-on-Write) helpers ----
  [[nodiscard]] constexpr bool is_cow() const { return (raw & page_attr::SW_COW) != 0; }
  [[nodiscard]] constexpr bool is_shared() const { return (raw & page_attr::SW_SHARED) != 0; }
  constexpr void set_cow() { raw |= page_attr::SW_COW; }
  constexpr void clear_cow() { raw &= ~page_attr::SW_COW; }

  [[nodiscard]] constexpr bool is_writable() const {
#if defined(MOSS_ARCH_ARM64)
    return is_valid() && (raw & page_attr::READONLY) == 0;
#elif defined(MOSS_ARCH_X64)
    return is_valid() && (raw & page_attr::WRITABLE) != 0;
#else
    return is_valid() && (raw & page_attr::WRITE) != 0;
#endif
  }

  // Make page read-only (architecture-specific bit manipulation)
  constexpr void make_readonly() {
#if defined(MOSS_ARCH_ARM64)
    raw |= page_attr::READONLY; // AP[2]=1 -> read-only
#elif defined(MOSS_ARCH_X64)
    raw &= ~page_attr::WRITABLE; // Clear R/W bit -> read-only
#elif defined(MOSS_ARCH_RISCV64)
    raw &= ~page_attr::WRITE; // Clear W bit -> read-only
#endif
  }

  // Make page writable (architecture-specific bit manipulation)
  constexpr void make_writable() {
#if defined(MOSS_ARCH_ARM64)
    raw &= ~page_attr::READONLY; // Clear AP[2] -> read-write
#elif defined(MOSS_ARCH_X64)
    raw |= page_attr::WRITABLE; // Set R/W bit -> read-write
#elif defined(MOSS_ARCH_RISCV64)
    raw |= page_attr::WRITE | page_attr::DIRTY; // A formerly read-only leaf may lack D on the first store.
#endif
  }
};

static_assert(sizeof(PageTableEntry) == sizeof(u64) && alignof(PageTableEntry) == alignof(u64));

// Hardware descriptors are 64 bits: one 4 KiB table holds 512 entries.
static_assert(sizeof(PageTableEntry) == 8, "PageTableEntry must be 8 bytes");

struct alignas(PAGE_SIZE) PageTable {
  static constexpr usize ENTRIES_PER_TABLE = PAGE_SIZE / sizeof(PageTableEntry);
  PageTableEntry entries[ENTRIES_PER_TABLE];
  constexpr PageTable() : entries{} {}
  [[nodiscard]] constexpr PageTableEntry &operator[](usize index) { return entries[index]; }
  [[nodiscard]] constexpr const PageTableEntry &operator[](usize index) const { return entries[index]; }
};

static_assert(sizeof(PageTable) == PAGE_SIZE, "PageTable must be one page");

// VirtualAddressBreakdown, break_virtual_address, and AddressSpaceConfig
// are re-exported from the MMU HAL -- architecture-specific definitions
// live in moss.hal.mmu (hal/mmu/src/mmu_hal.cppm).
using hal::mmu::AddressSpaceConfig;
using hal::mmu::break_virtual_address;
using hal::mmu::VirtualAddressBreakdown;

class PageTableManager {
private:
  // Pre-allocator reserve of 64 tables (256 KiB). Exhaustion must fail rather
  // than overrun early_tables; the original capacity justification is unrecorded.
  static constexpr usize MAX_EARLY_TABLES = 64;
  alignas(PAGE_SIZE) static inline PageTable early_tables[MAX_EARLY_TABLES];
  static inline usize next_table_index = 0;
  static inline PageTable *kernel_pgd = nullptr;
  static inline PageTable *kernel_high_pgd = nullptr; // TTBR1 high-half PGD
  static inline bool use_dynamic_alloc = false;       // Switch to buddy-backed alloc

public:
  // Kernel builders cover four 1 GiB entries. Keep user admission above this
  // 4 GiB identity map so a user mapping cannot replace borrowed kernel pages.
  static constexpr VirtAddr KERNEL_IDENTITY_END = 1ULL << 32;

  // Canonical positive user half, excluding the shared kernel identity map.
  // Subtraction checks the complete range without overflowing start + length.
  [[nodiscard]] static bool is_user_range(VirtAddr start, usize length) noexcept {
    return start >= KERNEL_IDENTITY_END && start < USER_MAX && length <= USER_MAX - start;
  }

  [[nodiscard]] static KernelResult<PageTable *> allocate_page_table();
  [[nodiscard]] static KernelResult<PhysAddr> create_user_page_tables();

  // Dynamically allocate a page table from buddy allocator (post-boot only)
  [[nodiscard]] static KernelResult<PageTable *> allocate_page_table_dynamic();

  [[nodiscard]] static PhysAddr get_physical_address(const PageTable *table) {
    auto va = reinterpret_cast<VirtAddr>(table);
#ifdef MOSS_ARCH_X64
    // WORKAROUND for x64: use identity mapping instead of high-half mapping
    // because virt_to_phys() doesn't work with identity-mapped dynamic allocations
    return static_cast<PhysAddr>(va);
#else
    if (is_kernel_addr(va)) {
      return virt_to_phys(va);
    }
    return static_cast<PhysAddr>(va); // identity-mapped (early boot)
#endif
  }
  [[nodiscard]] static PageTable *get_table_from_physical(PhysAddr pa) {
    if (use_dynamic_alloc) {
#ifdef MOSS_ARCH_X64
      // WORKAROUND for x64: use identity mapping instead of high-half mapping
      // because phys_to_virt() produces unmapped virtual addresses
      return reinterpret_cast<PageTable *>(static_cast<VirtAddr>(pa));
#else
      return reinterpret_cast<PageTable *>(phys_to_virt(pa));
#endif
    }
    return reinterpret_cast<PageTable *>(pa); // identity-mapped (early boot)
  }
  [[nodiscard]] static usize get_table_index(const PageTable *table) {
    if (!table || table < early_tables || table >= early_tables + MAX_EARLY_TABLES) {
      return MAX_EARLY_TABLES;
    }
    return static_cast<usize>(table - early_tables);
  }
  [[nodiscard]] static PageTable *get_table_by_index(usize index) {
    if (index >= MAX_EARLY_TABLES) {
      return nullptr;
    }
    return &early_tables[index];
  }
  [[nodiscard]] static VoidResult setup_kernel_page_tables();
  [[nodiscard]] static VoidResult map_region(VirtAddr virt_addr, PhysAddr phys_addr, usize size, u64 permissions);
  [[nodiscard]] static VoidResult map_page(VirtAddr virt_addr, PhysAddr phys_addr, u64 permissions);
  [[nodiscard]] static VoidResult enable_mmu();
  [[nodiscard]] static PageTable *get_kernel_pgd() { return kernel_pgd; }
  [[nodiscard]] static PageTable *get_kernel_high_pgd() { return kernel_high_pgd; }
  static void enable_dynamic_alloc() { use_dynamic_alloc = true; }
  [[nodiscard]] static bool is_dynamic_alloc() { return use_dynamic_alloc; }

  // Build TTBR1 kernel page table: map physical RAM at KERNEL_DIRECT_MAP_BASE
  [[nodiscard]] static VoidResult setup_kernel_high_half_tables();

  // Map a 4KB page into an empty user leaf; the caller serializes changes to
  // this address space. Success transfers the caller's frame reference to it.
  // Failure preserves all existing entries and leaves frame ownership with
  // the caller. Existing leaves and intermediate blocks are never replaced.
  [[nodiscard]] static VoidResult map_user_page(PhysAddr pgd_phys, VirtAddr va, PhysAddr pa, u64 perms);

  static void invalidate_tlb() { moss::kernel::arch::flush_tlb(); }
  [[nodiscard]] static VoidResult initialize_from_current() { return VoidResult{}; }
  static void print_page_table_details();
  static void print_pgd_entries();
  static void print_mmu_registers();

  // ---- Page fault support: unmap, query, TLB invalidation ----

  // Page mapping query result
  struct PageInfo {
    PhysAddr phys_addr; // Physical address (0 if unmapped)
    u64 attributes;     // Raw PTE attribute bits
    bool mapped;        // Whether a valid mapping exists
    u8 level;           // Mapping granularity: 1=1GB block, 2=2MB block, 3=4KB page
  };

  // Remove a 4KB page mapping. Returns NotFound if no valid PTE exists,
  // NotSupported if the address falls within a block mapping (1GB/2MB).
  [[nodiscard]] static VoidResult unmap_page(VirtAddr virt_addr);

  // Query the mapping state of a virtual address without modifying anything.
  [[nodiscard]] static PageInfo query_page(VirtAddr virt_addr);

  // Free all user page tables and demand-paged physical pages for a process.
  // Walks PGD->PUD->PMD->PTE, frees leaf pages and intermediate tables.
  // Shared kernel VA ranges are skipped even when they contain lower-level tables.
  // The PGD page itself is also freed.
  // COW-aware: only frees physical pages when refcount drops to 0.
  static void free_user_page_tables(PhysAddr pgd_phys);

  // Walk user page tables and return a mutable pointer to the L3 PTE.
  // Returns nullptr if any intermediate table is missing (does not allocate).
  // Used by the COW fault handler to modify PTE in-place.
  [[nodiscard]] static PageTableEntry *get_user_pte(PhysAddr pgd_phys, VirtAddr va);

  // Change a resident user leaf under the caller's VM transaction. Absent pages
  // stay lazy. PROT_NONE keeps the frame owned until unmap or teardown.
  static void protect_user_page(PhysAddr pgd_phys, VirtAddr va, bool accessible, bool writable) noexcept;

  // Count resident user pages, including PROT_NONE and shared/COW leaves once per mapping.
  // Caller retains the root and holds its AddressSpace VM transaction.
  [[nodiscard]] static usize resident_user_pages(PhysAddr pgd_phys) noexcept;

  // First resident 4 KiB page in aligned [start, end), including PROT_NONE, or end.
  // Keep the root and VM transaction held across the search and any leaf change.
  [[nodiscard]] static VirtAddr next_resident_user_page(PhysAddr pgd_phys, VirtAddr start, VirtAddr end) noexcept;

  // Unmap a single user page: clear PTE, invalidate TLB, free physical page
  // when refcount drops to 0 (COW-aware), and reclaim empty private tables.
  // No-op if the PTE is not mapped. Caller excludes concurrent address-space
  // changes and root lifetime; TLB completion alone does not serialize execution.
  static void unmap_user_page(PhysAddr pgd_phys, VirtAddr va) noexcept;

  // Clone into an owned, inactive destination with no user leaves. The caller
  // must exclude concurrent source/destination changes. Kernel ranges remain
  // borrowed. Originally writable leaves become COW; genuine RO leaves stay RO.
  // All table allocations/validation precede changes to PTEs or data-page refs:
  // any error leaves both trees and their frame references unchanged.
  [[nodiscard]] static VoidResult clone_user_page_tables(PhysAddr src_pgd_phys, PhysAddr dst_pgd_phys);

  // AAL completes ARM64's all-ASID broadcast or x64/RV64's remote ACK protocol
  // before frame reuse. VM serialization and active-root lifetime remain here.
  static void invalidate_tlb_addr(VirtAddr virt_addr) { moss::kernel::arch::flush_tlb_addr(virt_addr); }
};

[[nodiscard]] VoidResult setup_mmu();
void invalidate_all_tlb();

} // namespace moss::kernel::mm
