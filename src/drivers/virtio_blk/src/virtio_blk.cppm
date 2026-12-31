export module moss.drivers.virtio_blk;

import moss.std;
import moss.types;
import moss.result;
import moss.arch;
import moss.platform;
import moss.hal.timer;
import moss.logging;
import moss.mm;

export namespace moss::kernel::drivers::virtio_blk {

// The caller owns the firmware MMIO range exclusively and supplies a coherent, identity-DMA transport.
class Device {
public:
  Device() noexcept = default;
  Device(const Device &) = delete;
  Device &operator=(const Device &) = delete;
  ~Device() noexcept;

  [[nodiscard]] VoidResult initialize(PhysAddr base, u64 size) noexcept;
  [[nodiscard]] VoidResult read(u64 lba, void *data, usize length) noexcept;
  [[nodiscard]] VoidResult write(u64 lba, const void *data, usize length) noexcept;
  [[nodiscard]] VoidResult flush() noexcept;
  [[nodiscard]] VoidResult reset() noexcept;

  // Capacity is in 512-byte sectors. A reset closes the device until the next initialize().
  [[nodiscard]] u64 capacity() const noexcept { return capacity_.load(); }
  [[nodiscard]] bool read_only() const noexcept { return (features_.load() & READ_ONLY) != 0; }
  [[nodiscard]] bool quarantined() const noexcept { return quarantined_.load(); }

private:
  static constexpr u32 READ_ONLY = 1U << 5;
  static constexpr u32 FLUSH = 1U << 9;
  static constexpr u32 SECTOR_SIZE = 512;
  static constexpr u16 QUEUE_SIZE = 4; // Smallest power of two for a three-descriptor chain.
  enum class Operation : u32 { Read = 0, Write = 1, Flush = 4 };
  struct Queue;

  [[nodiscard]] u32 read_reg(u32 offset) const noexcept;
  void write_reg(u32 offset, u32 value) const noexcept;
  [[nodiscard]] bool reset_transport() noexcept;
  [[nodiscard]] VoidResult stop(ErrorCode reason) noexcept;
  [[nodiscard]] VoidResult refresh_capacity() noexcept;
  [[nodiscard]] VoidResult transfer(Operation op, u64 lba, void *destination, const void *source) noexcept;

  PhysAddr base_{};
  Queue *queue_{};
  u16 index_{};
  atomic<bool> busy_{};
  atomic<bool> quarantined_{};
  atomic<u64> capacity_{};
  atomic<u32> features_{};
};

} // namespace moss::kernel::drivers::virtio_blk

namespace moss::kernel::drivers::virtio_blk {

// Virtio 1.2, sections 2.7 (split rings), 4.2 (MMIO) and 5.2 (block).
enum Register : u32 {
  Magic = 0x00,
  Version = 0x04,
  DeviceId = 0x08,
  DeviceFeatures = 0x10,
  DeviceFeaturesSel = 0x14,
  DriverFeatures = 0x20,
  DriverFeaturesSel = 0x24,
  QueueSel = 0x30,
  QueueNumMax = 0x34,
  QueueNum = 0x38,
  QueueReady = 0x44,
  QueueNotify = 0x50,
  InterruptStatus = 0x60,
  InterruptAck = 0x64,
  Status = 0x70,
  QueueDesc = 0x80,
  QueueDriver = 0x90,
  QueueDevice = 0xA0,
  ConfigGeneration = 0xFC,
  CapacityLow = 0x100,
  CapacityHigh = 0x104
};

enum StatusBits : u32 { Acknowledge = 1, Driver = 2, DriverOk = 4, FeaturesOk = 8 };

struct Device::Queue {
  struct alignas(16) Descriptor {
    u64 address;
    u32 length;
    u16 flags;
    u16 next;
  } descriptors[QUEUE_SIZE];
  struct {
    u16 flags;
    volatile u16 index;
    u16 ring[QUEUE_SIZE];
    u16 used_event;
  } available;
  struct {
    u16 flags;
    volatile u16 index;
    struct {
      volatile u32 id;
      volatile u32 length;
    } ring[QUEUE_SIZE];
    u16 available_event;
  } used;
  struct Header {
    u32 type;
    u32 reserved;
    u64 sector;
  } header;
  u8 data[SECTOR_SIZE];
  volatile u8 status;
  static_assert(sizeof(Descriptor) == 16 && sizeof(Header) == 16);
};

// Reject concurrent submission/reset without holding off interrupts or preemption during polling.
struct Access {
  atomic<bool> &busy;
  bool acquired{!busy.exchange(true, memory_order_acquire)};
  ~Access() noexcept {
    if (acquired) {
      busy.store(false, memory_order_release);
    }
  }
};

struct PollDeadline {
  const u64 start;
  const u64 second;
  u64 previous = start;
  u32 stalled = 0;

  constexpr bool expired(u64 now) noexcept {
    // Count consecutive unchanged readings only. Fast polling must not shorten the deadline.
    stalled = now == previous ? stalled + 1 : 0;
    previous = now;
    return now - start >= second || stalled >= 1'000'000;
  }
};

static_assert([] {
  PollDeadline clock{.start = 100, .second = 10, .stalled = 999'999};
  return !clock.expired(101) && !clock.expired(101) && !clock.expired(109) && clock.expired(110);
}());
static_assert(PollDeadline{.start = 100, .second = 10, .stalled = 999'999}.expired(100));

static constexpr bool poll_until(PollDeadline &clock, auto ready, auto now) noexcept {
  while (!ready()) {
    if (clock.expired(now())) {
      // Completion can arrive after the first probe but before the deadline sample.
      return ready();
    }
    arch::cpu_yield();
  }
  return true;
}

static_assert([] {
  unsigned probes = 0;
  PollDeadline clock{.start = 100, .second = 10};
  return poll_until(clock, [&] { return ++probes == 2; }, [] { return 110; });
}());
static_assert([] {
  unsigned probes = 0;
  PollDeadline clock{.start = 100, .second = 10};
  return !poll_until(clock, [&] { return ++probes == 3; }, [] { return 110; }) && probes == 2;
}());

static bool poll(const char *phase, auto ready, u64 seconds = 1) noexcept {
  PollDeadline clock{.start = hal::timer::read_counter(), .second = hal::timer::frequency() * seconds};
  if (poll_until(clock, ready, [] { return hal::timer::read_counter(); })) {
    return true;
  }
  logging::klog::error("virtio-blk {} timeout ticks={} frequency={} stalled={}", phase, clock.previous - clock.start,
                       clock.second, clock.stalled);
  return false;
}

static PhysAddr dma_address(const volatile void *field) noexcept {
  return virt_to_phys(reinterpret_cast<VirtAddr>(field));
}

// Only a complete successful read may expose the bounce buffer to the caller.
static constexpr bool valid_completion(u32 id, u32 length, u32 expected, u8 status) noexcept {
  return id == 0 && length != 0 && length <= expected && status <= 2 && (status != 0 || length == expected);
}

static_assert(valid_completion(0, 513, 513, 0) && valid_completion(0, 1, 1, 0));
static_assert(!valid_completion(0, 512, 513, 0) && !valid_completion(1, 513, 513, 0));
static_assert(!valid_completion(0, 1, 1, 0xFF) && !valid_completion(0, 2, 1, 0));

u32 Device::read_reg(u32 offset) const noexcept {
  const u32 value = *reinterpret_cast<volatile u32 *>(base_ + offset);
  arch::io_barrier();
  return value;
}

void Device::write_reg(u32 offset, u32 value) const noexcept {
  *reinterpret_cast<volatile u32 *>(base_ + offset) = value;
  arch::io_barrier();
}

Device::~Device() noexcept {
  if (base_ && !quarantined()) {
    (void)reset();
  }
}

bool Device::reset_transport() noexcept {
  write_reg(Status, 0);
  const bool acknowledged = poll("reset", [this] { return read_reg(Status) == 0; });
  quarantined_.store(!acknowledged);
  return acknowledged;
}

VoidResult Device::stop(ErrorCode reason) noexcept {
  capacity_.store(0);
  features_.store(0);
  // A timeout does not revoke DMA. Keep the entire page until an explicit reset succeeds.
  if (!reset_transport()) {
    return ErrorCode::Timeout;
  }
  base_ = 0;
  index_ = 0;
  if (queue_) {
    const auto page = dma_address(queue_);
    queue_ = nullptr;
    if (!mm::free_pages(page, 0)) {
      return ErrorCode::InternalError;
    }
  }
  return reason == ErrorCode::Success ? VoidResult{} : VoidResult{reason};
}

VoidResult Device::reset() noexcept {
  const Access access{.busy = busy_};
  if (!access.acquired) {
    return ErrorCode::DeviceBusy;
  }
  return base_ ? stop(ErrorCode::Success) : VoidResult{};
}

VoidResult Device::refresh_capacity() noexcept {
  u64 sectors = 0;
  if (!poll("capacity", [&] {
        const u32 generation = read_reg(ConfigGeneration);
        const u64 low = read_reg(CapacityLow);
        sectors = low | (static_cast<u64>(read_reg(CapacityHigh)) << 32);
        return generation == read_reg(ConfigGeneration);
      })) {
    return stop(ErrorCode::Timeout);
  }
  if (!sectors) {
    return stop(ErrorCode::NotFound);
  }
  capacity_.store(sectors);
  return {};
}

VoidResult Device::initialize(PhysAddr base, u64 size) noexcept {
  const Access access{.busy = busy_};
  if (!access.acquired || base_) {
    return ErrorCode::DeviceBusy;
  }
  constexpr u64 limit = mm::PageTableManager::KERNEL_IDENTITY_END;
  if (!base || base % 4 || size % 4 || size < CapacityHigh + sizeof(u32) || base >= limit || size > limit - base) {
    return ErrorCode::InvalidParameter;
  }
  const auto &hardware = platform::hardware;
  if (!hardware.memory_map_valid || hardware.memory_region_count > platform::MAX_MEMORY_REGIONS) {
    return ErrorCode::InvalidState;
  }
  for (u32 i = 0; i < hardware.memory_region_count; ++i) {
    const auto &ram = hardware.memory_regions[i];
    if (ram.size && (base >= ram.base ? base - ram.base < ram.size : base + size > ram.base)) {
      return ErrorCode::InvalidParameter;
    }
  }
  base_ = base;
  if (read_reg(Magic) != 0x74726976 || read_reg(DeviceId) != 2) {
    base_ = 0;
    return ErrorCode::NotFound;
  }
  if (read_reg(Version) != 2 || !hal::timer::frequency()) {
    base_ = 0;
    return ErrorCode::NotSupported;
  }
  if (!reset_transport()) {
    return ErrorCode::Timeout;
  }
  write_reg(Status, Acknowledge);
  write_reg(Status, Acknowledge | Driver);
  write_reg(DeviceFeaturesSel, 1);
  // Bits 32 and 33 are VERSION_1 and ACCESS_PLATFORM. No IOMMU mappings are owned here.
  if ((read_reg(DeviceFeatures) & 3U) != 1U) {
    return stop(ErrorCode::NotSupported);
  }
  write_reg(DeviceFeaturesSel, 0);
  const u32 features = read_reg(DeviceFeatures) & (READ_ONLY | FLUSH);
  write_reg(DriverFeaturesSel, 0);
  write_reg(DriverFeatures, features);
  write_reg(DriverFeaturesSel, 1);
  write_reg(DriverFeatures, 1);
  constexpr u32 negotiated = Acknowledge | Driver | FeaturesOk;
  write_reg(Status, negotiated);
  if (read_reg(Status) != negotiated) {
    return stop(ErrorCode::NotSupported);
  }
  write_reg(QueueSel, 0);
  if (read_reg(QueueReady) || read_reg(QueueNumMax) < QUEUE_SIZE) {
    return stop(ErrorCode::NotSupported);
  }
  static_assert(sizeof(Queue) <= PAGE_SIZE);
  const auto page = mm::page_alloc::alloc_kernel_pages(0);
  if (!page) {
    return stop(ErrorCode::OutOfMemory);
  }
  queue_ = new (reinterpret_cast<void *>(phys_to_virt(*page))) Queue{};
  queue_->available.flags = 1; // VRING_AVAIL_F_NO_INTERRUPT
  const auto set_address = [this](u32 offset, const void *field) {
    const auto address = dma_address(field);
    write_reg(offset, static_cast<u32>(address));
    write_reg(offset + 4, static_cast<u32>(address >> 32));
  };
  write_reg(QueueNum, QUEUE_SIZE);
  set_address(QueueDesc, queue_->descriptors);
  set_address(QueueDriver, &queue_->available);
  set_address(QueueDevice, &queue_->used);
  arch::io_barrier();
  write_reg(QueueReady, 1);
  write_reg(Status, negotiated | DriverOk);
  if (read_reg(Status) != (negotiated | DriverOk) || read_reg(QueueReady) != 1) {
    return stop(ErrorCode::DeviceError);
  }
  features_.store(features);
  return refresh_capacity();
}

VoidResult Device::read(u64 lba, void *data, usize length) noexcept {
  if (!data || length != SECTOR_SIZE) {
    return ErrorCode::InvalidParameter;
  }
  return transfer(Operation::Read, lba, data, nullptr);
}

VoidResult Device::write(u64 lba, const void *data, usize length) noexcept {
  if (!data || length != SECTOR_SIZE) {
    return ErrorCode::InvalidParameter;
  }
  return transfer(Operation::Write, lba, nullptr, data);
}

VoidResult Device::flush() noexcept { return transfer(Operation::Flush, 0, nullptr, nullptr); }

VoidResult Device::transfer(Operation op, u64 lba, void *destination, const void *source) noexcept {
  const Access access{.busy = busy_};
  if (!access.acquired) {
    return ErrorCode::DeviceBusy;
  }
  if (!queue_ || quarantined()) {
    return ErrorCode::InvalidState;
  }
  if (op == Operation::Write && read_only()) {
    return ErrorCode::ReadOnly;
  }
  if (op == Operation::Flush && !(features_.load() & FLUSH)) {
    return ErrorCode::NotSupported;
  }
  auto &queue = *queue_;
  constexpr u32 running = Acknowledge | Driver | FeaturesOk | DriverOk;
  if (read_reg(Status) != running || queue.used.index != index_) {
    return stop(ErrorCode::DeviceError);
  }
  if (auto result = refresh_capacity(); !result) {
    return result;
  }
  if (lba >= capacity()) {
    return ErrorCode::InvalidParameter;
  }
  constexpr u16 next = 1;
  constexpr u16 writable = 2;
  queue.header = {.type = static_cast<u32>(op), .reserved = 0, .sector = lba};
  queue.status = 0xFF;
  if (source) {
    moss::memcpy(queue.data, source, SECTOR_SIZE);
  }
  queue.descriptors[0] = {.address = dma_address(&queue.header),
                          .length = sizeof(queue.header),
                          .flags = next,
                          .next = static_cast<u16>(op == Operation::Flush ? 2 : 1)};
  queue.descriptors[1] = {.address = dma_address(queue.data),
                          .length = SECTOR_SIZE,
                          .flags = static_cast<u16>(destination ? next | writable : next),
                          .next = 2};
  queue.descriptors[2] = {.address = dma_address(&queue.status), .length = 1, .flags = writable, .next = 0};

  const u16 slot = index_ % QUEUE_SIZE;
  const u16 published = static_cast<u16>(index_ + 1U);
  queue.available.ring[slot] = 0;
  arch::io_barrier();
  queue.available.index = published;
  arch::io_barrier();
  write_reg(QueueNotify, 0);
  // QEMU completes a flush only after host fdatasync, which took up to 2.49 s under write
  // pressure. Requests use the Linux block layer's 30 s default; handshakes keep one second.
  if (!poll("completion", [&] { return queue.used.index != index_; }, 30)) {
    logging::klog::error("virtio-blk op={} expected={} used={}", static_cast<u32>(op), published,
                         static_cast<u16>(queue.used.index));
    return stop(ErrorCode::Timeout);
  }
  arch::io_barrier();
  const u32 pending = read_reg(InterruptStatus) & 3U;
  if (pending) {
    write_reg(InterruptAck, pending);
  }
  const auto &entry = queue.used.ring[slot];
  const u32 expected = destination ? SECTOR_SIZE + 1 : 1;
  const u8 status = queue.status;
  if (read_reg(Status) != running || queue.used.index != published ||
      !valid_completion(entry.id, entry.length, expected, status)) {
    return stop(ErrorCode::DeviceError);
  }
  index_ = published;
  if (status) {
    return status == 2 ? ErrorCode::NotSupported : ErrorCode::IoError;
  }
  if (destination) {
    moss::memcpy(destination, queue.data, SECTOR_SIZE);
  }
  return {};
}

} // namespace moss::kernel::drivers::virtio_blk
