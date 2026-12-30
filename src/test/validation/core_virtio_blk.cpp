import moss.std;
import moss.types;
import moss.result;
import moss.platform;
import moss.logging;
import moss.drivers.virtio_blk;

#include "framework/ut_kernel.hpp"
#include "validation/core_cases.hpp"

namespace moss::test::validation {
namespace {
using namespace moss::kernel;
namespace ut = boost::ut;
using drivers::virtio_blk::Device;

bool check_sector(Device &device, u64 lba, u8 seed) {
  u8 bytes[512]{};
  if (!device.read(lba, bytes, sizeof(bytes))) {
    return false;
  }
  for (usize i = 0; i < sizeof(bytes); ++i) {
    if (bytes[i] != static_cast<u8>(seed + i)) {
      return false;
    }
  }
  return true;
}

void exercise_disk(Device &device, platform::MmioRegion region) {
  const bool read_only = device.read_only();
  const u8 seed = read_only ? 0x40 : 0x20;
  // Only modify the runner's disposable eight-sector fixture after checking every byte.
  if (!ut::expect(device.capacity() == 8)) {
    return;
  }
  for (u8 i = 0; i < 8; ++i) {
    if (!ut::expect(check_sector(device, i, static_cast<u8>(seed + i)))) {
      return;
    }
  }
  u8 data[512]{};
  for (usize i = 0; i < sizeof(data); ++i) {
    data[i] = static_cast<u8>(0x90 + i);
  }
  const auto high_lba = device.read(1ULL << 32, data, sizeof(data));
  ut::expect(!high_lba && high_lba.error() == ErrorCode::InvalidParameter);
  for (usize i = 0; i < sizeof(data); ++i) {
    if (!ut::expect(data[i] == static_cast<u8>(0x90 + i))) {
      return;
    }
  }
  const auto past_end = device.read(8, data, sizeof(data));
  ut::expect(!past_end && past_end.error() == ErrorCode::InvalidParameter);
  const auto partial = device.write(3, data, sizeof(data) - 1);
  ut::expect(!partial && partial.error() == ErrorCode::InvalidParameter);
  const auto write = device.write(3, data, sizeof(data));
  if (read_only) {
    ut::expect(!write && write.error() == ErrorCode::ReadOnly);
  } else {
    ut::expect(write.has_value());
    const auto flushed = device.flush();
    if (!flushed) {
      logging::klog::error("virtio-blk flush failed error={} quarantined={}", static_cast<u32>(flushed.error()),
                           device.quarantined());
    }
    ut::expect(flushed.has_value());
  }
  ut::expect(device.reset().has_value());
  ut::expect(!device.quarantined() && !device.capacity());
  const auto after_reset = device.read(0, data, sizeof(data));
  ut::expect(!after_reset && after_reset.error() == ErrorCode::InvalidState);
  if (ut::expect(device.initialize(region.base_addr, region.size).has_value())) {
    ut::expect(device.read_only() == read_only && check_sector(device, 3, read_only ? 0x43 : 0x90));
  }
}
} // namespace

void virtio_block_contracts() {
  const auto &info = platform::hardware;
  u32 writable = 0;
  u32 read_only = 0;
  for (u32 i = 0; i < info.virtio_mmio_count; ++i) {
    Device device;
    const auto region = info.virtio_mmio[i];
    const auto probe = device.initialize(region.base_addr, region.size);
    if (!probe) {
      ut::expect(probe.error() == ErrorCode::NotFound);
      continue;
    }
    ++(device.read_only() ? read_only : writable);
    exercise_disk(device, region);
    ut::expect(device.reset().has_value());
  }
  ut::expect(writable == 1 && read_only == 1);
}
} // namespace moss::test::validation
