module moss.mm;

import moss.abi;
import moss.smart_ptr;

namespace moss::kernel::mm {

static_assert(!__is_constructible(SharedPages, const SharedPages &));
static_assert(!__is_assignable(SharedPages &, const SharedPages &));
static_assert(is_same_v<decltype(SharedPages::create(PAGE_SIZE)->pages()), const PhysAddr *>);

shared_ptr<SharedPages> SharedPages::create(usize bytes, const u8 *source) noexcept {
  const usize page_count = bytes / PAGE_SIZE + (bytes % PAGE_SIZE != 0);
  if (page_count > USER_MAX / PAGE_SIZE) {
    return {};
  }
  auto owner = shared_ptr<SharedPages>::try_make(moss::abi::bridge::moss_heap_allocate, CreateKey{}, page_count);
  // Even an empty shared file needs a retained owner to serialize resize.
  if (!owner || !page_count) {
    return owner;
  }
  auto storage = RuntimeHeapAllocator::allocate(page_count * sizeof(PhysAddr));
  if (!storage) {
    return {};
  }
  owner->pages_ = static_cast<PhysAddr *>(*storage);
  while (owner->count_ < page_count) {
    auto page = allocate_pages(0);
    if (!page) {
      return {};
    }
    auto *target = reinterpret_cast<u8 *>(phys_to_virt(*page));
    const usize offset = owner->count_ * PAGE_SIZE;
    const usize available = source ? bytes - offset : 0;
    const usize copied = available < PAGE_SIZE ? available : PAGE_SIZE;
    if (copied) {
      __builtin_memcpy(target, source + offset, copied);
    }
    __builtin_memset(target + copied, 0, PAGE_SIZE - copied);
    owner->pages_[owner->count_++] = *page;
  }
  return owner;
}

SharedPages::~SharedPages() noexcept {
  // Only the initialized prefix owns frames. Resident PTEs hold independent references.
  for (usize i = 0; i < count_; ++i) {
    if (PageFrameAllocator::page_ref_dec(pages_[i]) == 0) {
      (void)free_pages(pages_[i], 0);
    }
  }
  if (pages_) {
    (void)RuntimeHeapAllocator::deallocate(pages_, capacity_ * sizeof(PhysAddr));
  }
}

} // namespace moss::kernel::mm
