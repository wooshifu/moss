import moss.std;
import moss.types;
import moss.result;
import moss.platform;
import moss.drivers.sdhost;

#include "framework/ut_kernel.hpp"
#include "validation/core_cases.hpp"

namespace moss::test::validation {
namespace {

using namespace moss::kernel;
namespace sd = drivers::sdhost;
namespace ut = boost::ut;

struct Counter {
  u64 hz = 10'000;
  u64 time = 0;
  u64 step = 1;

  u64 frequency() const noexcept { return hz; }
  u64 read_counter() noexcept {
    time += step;
    return time;
  }
};

// Model only the register boundary. All clock, reset, command and retry decisions belong to the driver.
struct Slot {
  static constexpr u64 base = 0x102000;
  platform::SdHostInfo host{.kind = platform::SdHostKind::Bcm2835,
                            .valid = true,
                            .bus_width = 4,
                            .base_addr = base,
                            .size = 0x54,
                            .irq = 88,
                            .clock_phandle = 7,
                            .clock_id = 20};
  sd::Bus bus{.parent_hz = 100'000'001, .pins_confirmed = true};
  Counter clock;
  u32 words[0x54 / 4]{};
  u32 reads = 0;
  u32 writes = 0;
  u32 commands = 0;
  u32 ready_after = 2;
  u32 ocr = 0xC0300000;
  u32 echo = 0x1AA;
  u32 app = 0x20;
  u32 fail_at = 0;
  u32 status = 0;
  u32 stuck_at = 0;
  u32 pending_reads = 0;
  u64 power_off = 0;
  u64 power_on = 0;
  u64 first_command = 0;
  u64 first_app = 0;
  bool valid_sequence = true;
  bool reject_divider = false;

  Slot() noexcept {
    words[0x20 / 4] = 0x7F9;
    words[0x34 / 4] = 0x8007FE00;
    words[0x3C / 4] = 512;
    words[0x50 / 4] = 1;
  }

  bool valid_address(u64 address) noexcept {
    if (address < base || address > base + 0x50 || address % 4 || address == base + 0x40) {
      valid_sequence = false;
      return false;
    }
    return true;
  }

  u32 read32(u64 address) noexcept {
    ++reads;
    if (!valid_address(address)) {
      return 0;
    }
    if (address == base && pending_reads && commands != stuck_at) {
      --pending_reads;
      if (!pending_reads) {
        words[0] &= ~0x8000U;
        if (commands == fail_at) {
          words[0] |= 0x4000;
          words[0x20 / 4] |= status;
        }
      }
    }
    return words[(address - base) / 4];
  }

  void write32(u64 address, u32 value) noexcept {
    ++writes;
    if (!valid_address(address)) {
      return;
    }
    const u64 offset = address - base;
    if (offset == 0x20) {
      words[0x20 / 4] &= ~value;
      return;
    }
    if (offset == 0x0C && reject_divider) {
      return;
    }
    if (offset == 0x30) {
      if (value) {
        power_on = clock.time;
      } else {
        power_off = clock.time;
      }
    }
    words[offset / 4] = value;
    if (offset == 0 && value == 0) {
      pending_reads = 0;
    }
    if (offset != 0 || !value) {
      return;
    }
    ++commands;
    if (pending_reads || words[0x20 / 4] != 1 || words[0x30 / 4] != 1 || words[0x38 / 4] != 10) {
      valid_sequence = false;
    }
    pending_reads = 2;
    const u32 argument = words[1];
    if (commands == 1) {
      first_command = clock.time;
      valid_sequence &= value == 0x8400 && argument == 0;
    } else if (commands == 2) {
      valid_sequence &= value == 0x8008 && argument == 0x1AA;
      words[4] = echo;
    } else if (commands % 2) {
      if (commands == 3) {
        first_app = clock.time;
      }
      valid_sequence &= value == 0x8037 && argument == 0;
      words[4] = app;
    } else {
      valid_sequence &= value == 0x8029 && argument == 0x40300000;
      words[4] = commands / 2 - 1 >= ready_after ? ocr : (ocr & 0x7FFFFFFFU);
    }
  }

  auto probe() noexcept { return sd::negotiate(host, bus, *this, clock); }
};

void expect_failure(Slot &slot, sd::Error expected) {
  const auto card = slot.probe();
  ut::expect(!card && card.error() == expected);
  ut::expect(slot.valid_sequence);
  if (slot.writes) {
    ut::expect(slot.words[0x30 / 4] == 0 && slot.words[0x38 / 4] == 0 && slot.words[0x20 / 4] == 1);
    ut::expect(!slot.words[0] && !slot.pending_reads);
  }
}

struct MediaSlot : Slot {
  u32 sector[128]{};
  u32 r6 = 0xA1230500;
  u32 csd[4] = {9U << 22, 0x12340000, 0x5B590001, 0x40000000};
  u32 card_status = 0x900;
  u32 data_response = 0x900;
  u32 data_cmd = 0;
  u32 lba = 0;
  u32 moved = 0;
  u32 available = 0;
  u32 polls = 0;
  u32 busy = 0;
  u32 status_reads = 0;
  u32 late_error = 0;
  bool stalled = false;
  bool idle_fifo = false;
  bool stuck_end = false;
  bool bad_fill = false;

  MediaSlot() noexcept { ready_after = 1; }

  u32 fifo_status() noexcept {
    ++polls;
    if (idle_fifo) {
      return 1;
    }
    if (moved == 128) {
      if (stuck_end || polls % 3) {
        return data_cmd == 17 ? 5U : 6U; // Controller is checking the block CRC.
      }
      words[8] |= late_error;
      data_cmd = 0;
      return 1;
    }
    if (bad_fill) {
      return 17U << 4;
    }
    // Alternate backpressure with short bursts. The final burst has fewer than seven words.
    available = stalled || polls % 2 ? 0 : 7;
    if (available > 128 - moved) {
      available = 128 - moved;
    }
    return data_cmd == 17 ? (available << 4) | 2U : ((16 - available) << 4) | 3U;
  }

  bool can_transfer(u32 cmd) noexcept {
    if (pending_reads || data_cmd != cmd || !available || moved >= 128) {
      valid_sequence = false;
      return false;
    }
    --available;
    return true;
  }

  u32 read32(u64 address) noexcept {
    if (address == base + 0x34 && data_cmd) {
      return fifo_status();
    }
    if (address == base + 0x40) {
      return can_transfer(17) ? sector[moved++] : 0;
    }
    return Slot::read32(address);
  }

  void write32(u64 address, u32 value) noexcept {
    if (address == base + 0x40) {
      if (can_transfer(24)) {
        sector[moved++] = value;
      }
      return;
    }
    if (address != base || !value || commands < 4) {
      Slot::write32(address, value);
      return;
    }
    ++commands;
    valid_sequence &= !pending_reads && !data_cmd && words[8] == 1 && words[0x38 / 4] == 10;
    pending_reads = 2;
    words[0] = value;
    const u32 argument = words[1];
    if (commands == 5) {
      valid_sequence &= value == 0x8202 && !argument;
      words[7] = 0x12345678;
    } else if (commands == 6) {
      valid_sequence &= value == 0x8003 && !argument;
      words[4] = r6;
    } else if (commands == 7) {
      valid_sequence &= value == 0x8209 && argument == 0xA1230000;
      moss::memcpy(words + 4, csd, sizeof(csd));
    } else if (commands == 8) {
      valid_sequence &= value == 0x8807 && argument == 0xA1230000;
      words[4] = 0x700;
      words[0x34 / 4] |= 1;
    } else if (value == 0x800D) {
      valid_sequence &= argument == 0xA1230000;
      ++status_reads;
      words[4] = card_status;
      if (busy) {
        words[4] = 0xE00;
        --busy;
      }
    } else {
      valid_sequence &= (value == 0x8051 || value == 0x8098) && words[0x3C / 4] == 512 && words[0x50 / 4] == 1;
      data_cmd = value & 63U;
      lba = argument;
      moved = 0;
      polls = 0;
      words[4] = data_response;
    }
  }
};

using Device = sd::Device<MediaSlot, Counter>;

void sector_roundtrip() {
  MediaSlot slot;
  Device device(slot, slot.clock);
  slot.busy = 2;
  const auto selected = device.initialize(slot.host, slot.bus);
  constexpr u64 sectors = 0x11235ULL << 10;
  ut::expect(selected && device.capacity() == sectors && !device.read_only());
  ut::expect(slot.valid_sequence && slot.status_reads == 3);
  u8 bytes[514]{};
  const u32 commands = slot.commands;
  const auto duplicate = device.initialize(slot.host, slot.bus);
  ut::expect(!duplicate && duplicate.error() == sd::Error::ControllerBusy);
  const auto past_end = device.write(sectors, bytes, 512);
  const auto overflow = device.read(1ULL << 32, bytes, 512);
  const auto short_buffer = device.read(0, bytes, 511);
  const auto missing = device.write(0, nullptr, 512);
  const auto flush = Device::flush();
  ut::expect(!past_end && past_end.error() == sd::Error::InvalidRequest);
  ut::expect(!overflow && overflow.error() == sd::Error::InvalidRequest);
  ut::expect(!short_buffer && short_buffer.error() == sd::Error::InvalidRequest);
  ut::expect(!missing && missing.error() == sd::Error::InvalidRequest);
  ut::expect(!flush && flush.error() == sd::Error::FlushUnsupported && slot.commands == commands);

  for (u32 i = 0; i < 512; ++i) {
    bytes[i + 1] = static_cast<u8>(i);
  }
  slot.busy = 3;
  const auto written = device.write(sectors - 1, bytes + 1, 512);
  ut::expect(written && slot.valid_sequence && slot.lba == sectors - 1 && slot.moved == 128);
  ut::expect(slot.status_reads == 7 && slot.sector[0] == 0x03020100 && slot.sector[127] == 0xFFFEFDFC);
  moss::memset(bytes, 0xAA, sizeof(bytes));
  const auto loaded = device.read(sectors - 1, bytes + 1, 512);
  ut::expect(loaded && slot.valid_sequence && slot.lba == sectors - 1 && slot.moved == 128);
  ut::expect(slot.status_reads == 8 && bytes[0] == 0xAA && bytes[513] == 0xAA);
  ut::expect(moss::memcmp(bytes + 1, slot.sector, 512) == 0);
}

void selection_failure(auto configure, sd::Error expected) {
  MediaSlot slot;
  Device device(slot, slot.clock);
  configure(slot);
  const auto result = device.initialize(slot.host, slot.bus);
  ut::expect(!result && result.error() == expected);
  ut::expect(!device.capacity() && slot.valid_sequence && !slot.words[0x30 / 4] && !slot.pending_reads);
}

void transfer_failure(auto configure, sd::Error expected, bool writing = false) {
  MediaSlot slot;
  Device device(slot, slot.clock);
  ut::expect(device.initialize(slot.host, slot.bus).is_ok());
  configure(slot);
  u8 data[512];
  moss::memset(data, 0x59, sizeof(data));
  const auto start = slot.clock.time;
  const auto result = writing ? device.write(0, data, 512) : device.read(0, data, 512);
  ut::expect(!result && result.error() == expected && slot.clock.time - start <= 5002);
  ut::expect(slot.valid_sequence && !device.capacity() && !slot.words[0x30 / 4]);
  bool unchanged = true;
  for (u8 byte : data) {
    unchanged &= byte == 0x59;
  }
  ut::expect(unchanged);
  const u32 commands = slot.commands;
  const auto retry = device.read(0, data, 512);
  ut::expect(!retry && retry.error() == sd::Error::NotSelected && slot.commands == commands);
  if (slot.idle_fifo || slot.stalled || slot.bad_fill || (slot.data_response & (1U << 26))) {
    ut::expect(slot.moved == 0);
  }
  if (slot.late_error || slot.stuck_end) {
    ut::expect(slot.moved == 128 && slot.status_reads == 1);
  }
}

void sector_contracts() {
  sector_roundtrip();
  MediaSlot slot;
  Device device(slot, slot.clock);
  slot.csd[0] |= 1U << 12;
  slot.csd[1] = 0xFFFF0000;
  slot.csd[2] |= 0x3F;
  ut::expect(device.initialize(slot.host, slot.bus).is_ok());
  ut::expect(device.read_only() && device.capacity() == 1ULL << 32);
  const auto denied = device.write(0, slot.sector, 512);
  ut::expect(!denied && denied.error() == sd::Error::ReadOnly && slot.commands == 9);
  u8 data[512];
  ut::expect(device.read(UINT32_MAX, data, sizeof(data)).is_ok() && slot.lba == UINT32_MAX);

  selection_failure([](MediaSlot &s) { s.ocr &= ~(1U << 30); }, sd::Error::UnsupportedCard);
  selection_failure([](MediaSlot &s) { s.r6 = 0; }, sd::Error::InvalidRca);
  selection_failure([](MediaSlot &s) { s.r6 |= 0x2000; }, sd::Error::InvalidRca);
  selection_failure([](MediaSlot &s) { s.csd[3] = 0; }, sd::Error::InvalidCsd);
  selection_failure([](MediaSlot &s) { s.csd[2] ^= 1U << 16; }, sd::Error::InvalidCsd);
  selection_failure([](MediaSlot &s) { s.csd[0] ^= 1U << 22; }, sd::Error::InvalidCsd); // WRITE_BL_LEN = 8
  selection_failure([](MediaSlot &s) { s.csd[2] &= ~(1U << 22); }, sd::Error::InvalidCsd);
  selection_failure([](MediaSlot &s) { s.stuck_at = 8; }, sd::Error::CommandTimeout);
  selection_failure([](MediaSlot &s) { s.card_status = 0x800; }, sd::Error::DataTimeout);
  transfer_failure([](MediaSlot &s) { s.stalled = true; }, sd::Error::DataTimeout);
  transfer_failure([](MediaSlot &s) { s.stalled = true; }, sd::Error::DataTimeout, true);
  transfer_failure([](MediaSlot &s) { s.idle_fifo = true; }, sd::Error::DataTimeout, true);
  transfer_failure([](MediaSlot &s) { s.stuck_end = true; }, sd::Error::DataTimeout);
  transfer_failure([](MediaSlot &s) { s.bad_fill = true; }, sd::Error::FifoError);
  transfer_failure([](MediaSlot &s) { s.late_error = 0x20; }, sd::Error::CrcError);
  transfer_failure([](MediaSlot &s) { s.late_error = 0x80; }, sd::Error::DataTimeout, true);
  transfer_failure([](MediaSlot &s) { s.card_status = 0xF00; }, sd::Error::DataTimeout, true);
  transfer_failure([](MediaSlot &s) { s.data_response |= 1U << 26; }, sd::Error::ReadOnly, true);
  transfer_failure([](MediaSlot &s) { s.card_status |= 1U << 19; }, sd::Error::CardStatus);
}

} // namespace

void sdhost_contracts() {
  Slot slot;
  slot.clock.time = UINT64_MAX - 100;
  const auto card = slot.probe();
  ut::expect(card && card->clock_hz == 398'406 && card->ocr == 0xC0300000 && card->high_capacity());
  ut::expect(slot.valid_sequence && slot.commands == 6 && slot.pending_reads == 0);
  ut::expect(slot.power_on - slot.power_off >= 200 && slot.first_command - slot.power_on >= 200);
  ut::expect(slot.words[0x0C / 4] == 249 && slot.words[0x08 / 4] == 199'203);
  ut::expect(slot.words[0x34 / 4] == 0x80010800 && !slot.words[0x3C / 4] && !slot.words[0x50 / 4]);

  slot = {};
  slot.host.bus_width = 1;
  slot.bus.parent_hz = 819'600'000;
  slot.ready_after = 1;
  slot.ocr = 0x80300000;
  slot.fail_at = 4;
  slot.status = 0x10; // R3 has no CRC7.
  const auto narrow = slot.probe();
  ut::expect(narrow && !narrow->high_capacity() && narrow->clock_hz == 400'000 && slot.words[3] == 0x7FF);
  ut::expect(slot.valid_sequence && slot.commands == 4 && slot.words[0x20 / 4] == 1);

  slot = {};
  slot.bus.parent_hz = 200'000;
  slot.clock.hz = 32'768;
  const auto slow = slot.probe();
  ut::expect(slow && slow->clock_hz == 100'000 && !slot.words[3]);
  ut::expect(slot.power_on - slot.power_off >= 656 && slot.first_command - slot.power_on >= 656);

  slot = {};
  slot.host.kind = platform::SdHostKind::None;
  expect_failure(slot, sd::Error::NoHost);
  slot.host.kind = platform::SdHostKind::Bcm2835;
  slot.host.valid = false;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.valid = true;
  slot.host.size = 0x53;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.size = 0x54;
  slot.host.irq = 104;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.irq = 88;
  slot.host.clock_phandle = UINT32_MAX;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.clock_phandle = 7;
  slot.host.base_addr = Slot::base + 1;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.base_addr = 0xFFFFFFF0;
  expect_failure(slot, sd::Error::InvalidResources);
  slot.host.base_addr = Slot::base;
  slot.bus.pins_confirmed = false;
  expect_failure(slot, sd::Error::PinsUnconfirmed);
  slot.bus.pins_confirmed = true;
  slot.bus.parent_hz = 0;
  expect_failure(slot, sd::Error::ClockUnavailable);
  slot.bus.parent_hz = 819'600'001;
  expect_failure(slot, sd::Error::ClockOutOfRange);
  slot.bus.parent_hz = 199'999;
  expect_failure(slot, sd::Error::ClockOutOfRange);
  slot.bus.parent_hz = 200'000;
  slot.clock.hz = 0;
  expect_failure(slot, sd::Error::TimerUnavailable);
  ut::expect(!slot.writes && !slot.reads);

  slot = {};
  slot.words[0] = 0x8000;
  expect_failure(slot, sd::Error::ControllerBusy);
  ut::expect(!slot.writes);
  slot = {};
  slot.words[0x34 / 4] |= 2; // The command has finished but a data transfer still owns the host.
  expect_failure(slot, sd::Error::ControllerBusy);
  ut::expect(!slot.writes);
  slot = {};
  slot.reject_divider = true;
  expect_failure(slot, sd::Error::ResetFailed);
  ut::expect(!slot.commands && !slot.power_on);
  slot = {};
  slot.clock.step = 0;
  expect_failure(slot, sd::Error::TimerStalled);
  ut::expect(!slot.commands);
  slot = {};
  slot.stuck_at = 1;
  expect_failure(slot, sd::Error::CommandTimeout);
  ut::expect(slot.commands == 1 && slot.clock.time - slot.first_command == 1000);

  slot = {};
  slot.echo = 0x2AA;
  expect_failure(slot, sd::Error::InvalidEcho);
  ut::expect(slot.commands == 2);
  slot = {};
  slot.app = 0x400020;
  expect_failure(slot, sd::Error::AppCommandRejected);
  ut::expect(slot.commands == 3);
  slot = {};
  slot.app = 0;
  expect_failure(slot, sd::Error::AppCommandRejected);
  ut::expect(slot.commands == 3);
  slot = {};
  slot.ocr = 0x80008000;
  expect_failure(slot, sd::Error::VoltageMismatch);
  ut::expect(slot.commands == 4);
  slot = {};
  slot.ocr = 0xC1300000;
  expect_failure(slot, sd::Error::VoltageMismatch);
  slot = {};
  slot.ocr = 0x00300000;
  expect_failure(slot, sd::Error::PowerUpTimeout);
  ut::expect(slot.commands > 4 && slot.clock.time - slot.first_app >= 9999 &&
             slot.clock.time - slot.first_app < 10'020);

  const auto command_error = [](u32 command, u32 status, sd::Error error) {
    Slot failed;
    failed.fail_at = command;
    failed.status = status;
    expect_failure(failed, error);
    ut::expect(failed.commands == command);
  };
  command_error(1, 0, sd::Error::CommandFailed);
  command_error(2, 0x10, sd::Error::CrcError);
  command_error(2, 0x80, sd::Error::CommandTimeout);
  command_error(3, 0x08, sd::Error::FifoError);
  command_error(4, 0x50, sd::Error::CommandTimeout);
  command_error(4, 0x30, sd::Error::CrcError);
  sector_contracts();
}

} // namespace moss::test::validation
