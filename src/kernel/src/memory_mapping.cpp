module moss.kernel;

import moss.abi;

namespace moss::kernel::syscall::handlers {
namespace {
class MemoryObject final : public capability::Object {
public:
  explicit MemoryObject(shared_ptr<mm::SharedPages> storage) noexcept
      : Object(capability::ObjectType::Memory), pages(moss::move(storage)) {}
  const shared_ptr<mm::SharedPages> pages;
};

[[nodiscard]] shared_ptr<capability::Object> make_memory_object(usize bytes, const u8 *source) noexcept {
  auto pages = mm::SharedPages::create(bytes, source);
  if (!pages) {
    return {};
  }
  return shared_ptr<capability::Object>::try_make<MemoryObject>(moss::abi::bridge::moss_heap_allocate,
                                                                moss::move(pages));
}

// A VMA retains its pages independently of the descriptor or capability that authorized the mapping.
[[nodiscard]] long map_region(process::AddressSpace &space, VirtAddr hint, usize size, u32 flags,
                              const shared_ptr<mm::SharedPages> &memory, const vfs::ramfs::PrivateView &file = {},
                              usize first_page = 0) noexcept {
  using namespace process;
  auto transaction = space.lock_vm();
  const auto admit = [&](VirtAddr address) {
    return mm::PageTableManager::is_user_range(address, size) &&
           space.add_vma(address, address + size, flags, VmaType::MMAP, file.data, 0, file.size, memory, first_page,
                         file.owner);
  };
  // A hint cannot replace an existing mapping. The cursor advances only on success.
  VirtAddr address = hint ? hint : space.mmap_next;
  if (!admit(address)) {
    if (address == space.mmap_next || !admit(space.mmap_next)) {
      return -errc::ENOMEM;
    }
    address = space.mmap_next;
  }
  if (address + size > space.mmap_next) {
    space.mmap_next = address + size;
  }
  return static_cast<long>(address);
}
} // namespace

long sys_mem_create(long size, long /*unused*/, long /*unused*/, long /*unused*/, long /*unused*/,
                    long /*unused*/) noexcept {
  if (size <= 0 || (static_cast<usize>(size) & (PAGE_SIZE - 1)) != 0) {
    return -errc::EINVAL;
  }
  auto proc = process::current_process();
  if (!proc) {
    return -errc::ESRCH;
  }
  auto object = make_memory_object(static_cast<usize>(size), nullptr);
  if (!object) {
    return -errc::ENOMEM;
  }
  constexpr u32 initial_rights = capability::rights::MAP_READ | capability::rights::MAP_WRITE |
                                 capability::rights::TRANSFER | capability::rights::DUPLICATE;
  auto handle = proc->capabilities().install(moss::move(object), initial_rights);
  return handle ? static_cast<long>(*handle) : cap_error(handle.error());
}

long sys_boot_archive(long size_addr, long /*unused*/, long /*unused*/, long /*unused*/, long /*unused*/,
                      long /*unused*/) noexcept {
  auto proc = process::current_process();
  if (!proc) {
    return -errc::ESRCH;
  }
  // The whole boot image is bootstrap authority, delegated only by the
  // initial supervisor. Other domains cannot acquire this raw source.
  if (!proc->is_initial_supervisor()) {
    return -errc::EACCES;
  }
  const u8 *source = initramfs::g_initramfs.bytes();
  const usize size = initramfs::g_initramfs.size_bytes();
  if (!source || !size) {
    return -errc::ENOENT;
  }
  auto as = proc->address_space();
  if (!as) {
    return -errc::ESRCH;
  }
  const u64 actual_size = size;
  if (as->copy_to_user(static_cast<VirtAddr>(size_addr), &actual_size, sizeof(actual_size)) != 0) {
    return -errc::EFAULT;
  }
  // Copy raw bytes into ordinary Memory Object frames so domain mappings use
  // the same frame ownership and read-only rights as other shared objects.
  auto object = make_memory_object(size, source);
  if (!object) {
    return -errc::ENOMEM;
  }
  constexpr u32 rights = capability::rights::MAP_READ | capability::rights::TRANSFER | capability::rights::DUPLICATE;
  auto handle = proc->capabilities().install(moss::move(object), rights);
  return handle ? static_cast<long>(*handle) : cap_error(handle.error());
}

static long map_memory(long handle, long rights, usize expected_size) noexcept {
  constexpr u32 mapping_rights = capability::rights::MAP_READ | capability::rights::MAP_WRITE;
  if (rights <= 0 || (static_cast<u64>(rights) & ~static_cast<u64>(mapping_rights)) != 0) {
    return -errc::EINVAL;
  }
  auto proc = process::current_process();
  if (!proc) {
    return -errc::ESRCH;
  }
  auto looked = proc->capabilities().lookup(static_cast<Handle>(handle), capability::ObjectType::Memory,
                                            static_cast<u32>(rights));
  if (!looked) {
    return cap_error(looked.error());
  }
  auto as = proc->address_space();
  if (!as) {
    return -errc::ESRCH;
  }
  // Every supported architecture makes a writable user mapping readable.
  const u32 flags =
      process::vma_flags::READ |
      ((rights & capability::rights::MAP_WRITE) ? process::vma_flags::WRITE : process::vma_flags::READ_ONLY_ALIAS);
  const auto &memory = static_cast<const MemoryObject *>((*looked).get())->pages;
  const usize size = memory->count() * PAGE_SIZE;
  if (expected_size && expected_size != size) {
    return -errc::EINVAL;
  }
  return map_region(*as, 0, size, flags, memory);
}

long sys_mem_map(long handle, long rights, long /*unused*/, long /*unused*/, long /*unused*/,
                 long /*unused*/) noexcept {
  return map_memory(handle, rights, 0);
}

long sys_mem_map_exact(long handle, long rights, long bytes, long /*unused*/, long /*unused*/,
                       long /*unused*/) noexcept {
  if (bytes <= 0 || static_cast<usize>(bytes) % PAGE_SIZE) {
    return -errc::EINVAL;
  }
  return map_memory(handle, rights, static_cast<usize>(bytes));
}

// Moss mmap constants (same numeric values on each supported ISA).
constexpr long PROT_READ = 0x1;
constexpr long PROT_WRITE = 0x2;
constexpr long PROT_EXEC = 0x4;
constexpr long MAP_SHARED = 0x01;
constexpr long MAP_PRIVATE = 0x02;
constexpr long MAP_ANONYMOUS = 0x20;

long sys_mmap(long addr, long length, long prot, long flags, long fd, long offset) noexcept {
  using namespace moss::kernel::process;

  const bool anonymous = (flags & MAP_ANONYMOUS) != 0;
  const long mode = flags & ~MAP_ANONYMOUS;
  if (length <= 0 || (mode != MAP_SHARED && mode != MAP_PRIVATE) || (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) ||
      offset < 0 || static_cast<usize>(offset) % PAGE_SIZE || (anonymous && (fd != -1 || offset != 0))) {
    return -errc::EINVAL;
  }
  // A file descriptor cannot grant execution authority.
  if (prot & PROT_EXEC) {
    return -errc::EACCES;
  }

  auto proc = current_process();
  if (!proc) {
    return -errc::ESRCH;
  }
  auto as = proc->address_space();
  if (!as) {
    return -errc::ENOMEM;
  }

  // Page-align length upward
  auto map_len = static_cast<usize>(length);
  if (map_len > USER_MAX - mm::PageTableManager::KERNEL_IDENTITY_END) {
    return -errc::ENOMEM;
  }
  map_len = (map_len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

  const auto hint = static_cast<VirtAddr>(addr) & ~(static_cast<VirtAddr>(PAGE_SIZE) - 1);
  if (addr && (!mm::PageTableManager::is_user_range(hint, map_len) ||
               !AddressSpace::valid_vma_range(hint, hint + map_len, VmaType::MMAP))) {
    return -errc::EINVAL;
  }
  static_assert(PROT_READ == vma_flags::READ && PROT_WRITE == vma_flags::WRITE);
  const auto access = static_cast<u32>(prot) | ((prot & PROT_WRITE) ? vma_flags::READ : 0U);
  if (!anonymous) {
    if (mode == MAP_SHARED) {
      vfs::ramfs::SharedView view{};
      const auto first_page = static_cast<usize>(offset) / PAGE_SIZE;
      if (const auto error = vfs::ramfs::map_shared(proc->fd_table(), fd, (prot & PROT_WRITE) != 0,
                                                    user_space::revoke_file_pages, view)) {
        return error;
      }
      const u32 ceiling = view.writable ? 0U : vma_flags::READ_ONLY_ALIAS;
      return map_region(*as, hint, map_len, access | ceiling | vma_flags::FILE_MAPPING, view.memory, {}, first_page);
    }
    vfs::ramfs::PrivateView file{};
    if (const auto error = vfs::ramfs::map_private(proc->fd_table(), fd, static_cast<usize>(offset), map_len, file)) {
      return error;
    }
    return map_region(*as, hint, map_len, access | vma_flags::FILE_MAPPING, {}, file);
  }
  if (mode == MAP_PRIVATE) {
    return map_region(*as, hint, map_len, access | vma_flags::DEMAND_ZERO, {});
  }
  auto memory = mm::SharedPages::create(map_len);
  return memory ? map_region(*as, hint, map_len, access, memory) : -errc::ENOMEM;
}

static long change_mapping(long addr, long length, auto change) noexcept {
  using namespace moss::kernel::process;

  auto map_addr = static_cast<VirtAddr>(static_cast<usize>(addr));
  if (map_addr & (PAGE_SIZE - 1)) {
    return -errc::EINVAL;
  }
  if (length <= 0) {
    return -errc::EINVAL;
  }
  auto map_len = static_cast<usize>(length);
  if (map_len > USER_MAX - mm::PageTableManager::KERNEL_IDENTITY_END) {
    return -errc::EINVAL;
  }
  map_len = (map_len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
  if (!mm::PageTableManager::is_user_range(map_addr, map_len) ||
      !AddressSpace::valid_vma_range(map_addr, map_addr + map_len, VmaType::MMAP)) {
    return -errc::EINVAL;
  }

  auto proc = current_process();
  if (!proc) {
    return -errc::ESRCH;
  }
  auto as = proc->address_space();
  if (!as) {
    return -errc::EINVAL;
  }

  const auto result = change(*as, map_addr, map_addr + map_len);
  if (result) {
    return 0;
  }
  if (result.error() == ErrorCode::PermissionDenied) {
    return -errc::EACCES;
  }
  return result.error() == ErrorCode::OutOfMemory || result.error() == ErrorCode::NotFound ? -errc::ENOMEM
                                                                                           : -errc::EINVAL;
}

long sys_munmap(long addr, long length, long /*unused*/, long /*unused*/, long /*unused*/, long /*unused*/) noexcept {
  return change_mapping(addr, length,
                        [](auto &as, VirtAddr start, VirtAddr end) { return as.unmap_range(start, end); });
}

long sys_mprotect(long addr, long length, long prot, long /*unused*/, long /*unused*/, long /*unused*/) noexcept {
  if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC)) {
    return -errc::EINVAL;
  }
  if (prot & PROT_EXEC) {
    return -errc::EACCES;
  }
  static_assert(PROT_READ == process::vma_flags::READ && PROT_WRITE == process::vma_flags::WRITE);
  return change_mapping(addr, length, [prot](auto &as, VirtAddr start, VirtAddr end) {
    return as.protect_range(start, end, static_cast<u32>(prot));
  });
}

long sys_madvise(long addr, long length, long advice, long /*unused*/, long /*unused*/, long /*unused*/) noexcept {
  constexpr long MADV_DONTNEED = 4;
  if (advice != MADV_DONTNEED) {
    return -errc::EINVAL;
  }
  return change_mapping(addr, length,
                        [](auto &as, VirtAddr start, VirtAddr end) { return as.discard_range(start, end); });
}

// Shared ramfs mappings use the file's own frames, so there is nothing to write back (ADR-0077).
long sys_msync(long addr, long length, long flags, long /*unused*/, long /*unused*/, long /*unused*/) noexcept {
  constexpr long MS_ASYNC = 1, MS_INVALIDATE = 2, MS_SYNC = 4;
  if ((flags & ~(MS_ASYNC | MS_INVALIDATE | MS_SYNC)) || (flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC) ||
      (static_cast<usize>(addr) & (PAGE_SIZE - 1))) {
    return -errc::EINVAL;
  }
  if (length == 0) {
    return 0;
  }
  return change_mapping(addr, length, [](auto &as, VirtAddr start, VirtAddr end) {
    return as.allows_user_access(start, end - start, 0) ? VoidResult{} : VoidResult{ErrorCode::NotFound};
  });
}

} // namespace moss::kernel::syscall::handlers
