module moss.mm;

import moss.abi;
import moss.smart_ptr;

namespace moss::kernel::mm {

static_assert(!__is_constructible(SharedPages, const SharedPages &));
static_assert(!__is_assignable(SharedPages &, const SharedPages &));

shared_ptr<SharedPages> SharedPages::create(usize bytes, const u8 *source) noexcept {
  auto owner = shared_ptr<SharedPages>::try_make(moss::abi::bridge::moss_heap_allocate, CreateKey{});
  if (!owner || !owner->populate(bytes, source, nullptr)) {
    return {};
  }
  return owner;
}

usize SharedPages::count() const noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(lock_);
  return count_;
}

KernelResult<PhysAddr> SharedPages::page(usize index) const noexcept {
  containers::LockGuard<containers::IrqSpinLock> guard(lock_);
  if (index >= count_) {
    return KernelResult<PhysAddr>{ErrorCode::InvalidArgument};
  }
  return KernelResult<PhysAddr>{pages_[index]};
}

static constexpr usize pages_for(usize bytes) noexcept { return bytes / PAGE_SIZE + (bytes % PAGE_SIZE != 0); }

bool SharedPages::populate(usize bytes, const u8 *source, const SharedPages *prefix) noexcept {
  capacity_ = pages_for(bytes);
  if (capacity_ > USER_MAX / PAGE_SIZE || (prefix && capacity_ <= prefix->count_)) {
    return false;
  }
  if (!capacity_) {
    return true;
  }
  auto storage = RuntimeHeapAllocator::allocate(capacity_ * sizeof(PhysAddr));
  if (!storage) {
    return false;
  }
  pages_ = static_cast<PhysAddr *>(*storage);
  // Both lists own their frames until the old list or the failed attempt is released.
  while (prefix && count_ < prefix->count_) {
    const auto frame = prefix->pages_[count_];
    PageFrameAllocator::page_ref_inc(frame);
    pages_[count_++] = frame;
  }
  while (count_ < capacity_) {
    auto frame = allocate_pages(0);
    if (!frame) {
      return false;
    }
    auto *target = reinterpret_cast<u8 *>(phys_to_virt(*frame));
    const usize offset = count_ * PAGE_SIZE;
    const usize available = source ? bytes - offset : 0;
    const usize copied = available < PAGE_SIZE ? available : PAGE_SIZE;
    if (copied) {
      __builtin_memcpy(target, source + offset, copied);
    }
    __builtin_memset(target + copied, 0, PAGE_SIZE - copied);
    pages_[count_++] = *frame;
  }
  return true;
}

void SharedPages::publish(SharedPages &staged, usize bytes) noexcept {
  const auto used = pages_for(bytes);
  if (used <= count_ || used > staged.count_) {
    return;
  }
  staged.release_range(used, staged.count_);
  staged.count_ = used;
  containers::LockGuard<containers::IrqSpinLock> guard(lock_);
  moss::swap(pages_, staged.pages_);
  moss::swap(count_, staged.count_);
  moss::swap(capacity_, staged.capacity_);
}

void SharedPages::shrink(usize bytes, Revoke &revoke) noexcept {
  const auto keep = pages_for(bytes);
  usize previous;
  {
    containers::LockGuard<containers::IrqSpinLock> guard(lock_);
    if (keep >= count_) {
      return;
    }
    previous = count_;
    count_ = keep;
  }
  // A fault may still hold a borrowed frame under its VM transaction.
  revoke(*this);
  release_range(keep, previous);
}

void SharedPages::release_range(usize begin, usize end) noexcept {
  while (end > begin) {
    const auto frame = pages_[--end];
    if (PageFrameAllocator::page_ref_dec(frame) == 0) {
      (void)free_pages(frame, 0);
    }
  }
  if (!begin && pages_) {
    (void)RuntimeHeapAllocator::deallocate(pages_, capacity_ * sizeof(PhysAddr));
    pages_ = nullptr;
    capacity_ = 0;
  }
}

SharedPages::~SharedPages() noexcept { release_range(0, count_); }

} // namespace moss::kernel::mm
