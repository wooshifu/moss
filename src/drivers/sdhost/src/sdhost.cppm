export module moss.drivers.sdhost;

import moss.std;
import moss.types;
import moss.result;
import moss.platform;

export namespace moss::kernel::drivers::sdhost {

struct Bus {
  // Confirm the pin mux and a stable rate for this host's clock specifier before probing.
  u32 parent_hz = 0;
  bool pins_confirmed = false;
};

struct Card {
  u32 clock_hz;
  u32 ocr;

  [[nodiscard]] bool high_capacity() const noexcept { return (ocr & (1U << 30)) != 0; }
};

enum class Error : u8 {
  NoHost,
  InvalidResources,
  PinsUnconfirmed,
  ClockUnavailable,
  ClockOutOfRange,
  TimerUnavailable,
  TimerStalled,
  ControllerBusy,
  ResetFailed,
  CommandTimeout,
  CommandFailed,
  CrcError,
  FifoError,
  InvalidEcho,
  AppCommandRejected,
  VoltageMismatch,
  PowerUpTimeout,
  UnsupportedCard,
  InvalidRca,
  InvalidCsd,
  CardStatus,
  DataTimeout,
  NotSelected,
  InvalidRequest,
  ReadOnly,
  FlushUnsupported
};

} // namespace moss::kernel::drivers::sdhost

namespace moss::kernel::drivers::sdhost {

// BCM2835 SDHOST uses 32-bit register accesses, including for the 16-bit command word.
enum Register : u32 {
  Command = 0x00,
  Argument = 0x04,
  Timeout = 0x08,
  Divider = 0x0C,
  Response = 0x10,
  Response1 = 0x14,
  Response2 = 0x18,
  Response3 = 0x1C,
  Status = 0x20,
  Power = 0x30,
  Debug = 0x34,
  Config = 0x38,
  ByteCount = 0x3C,
  Data = 0x40,
  BlockCount = 0x50
};

constexpr u32 sector_size = 512;

struct Geometry {
  u64 sectors;
  bool read_only;
};

template <typename Registers, typename Clock> class Controller {
  static constexpr u32 new_command = 1U << 15;
  static constexpr u32 failed = 1U << 14;
  static constexpr u32 no_response = 1U << 10;
  static constexpr u32 clear_status = 0x7F8;              // W1C interrupt and error bits, excluding the live data flag.
  static constexpr u32 voltage = (1U << 20) | (1U << 21); // 3.2 to 3.4 V
  static constexpr u32 r1_errors = 0xFFF9A008U;

  Registers &io_;
  Clock &clock_;
  PhysAddr base_{};
  u64 frequency_{};
  u64 start_{};
  u32 rca_{};

  u32 read(Register reg) const noexcept { return io_.read32(base_ + reg); }
  void write(Register reg, u32 value) const noexcept { io_.write32(base_ + reg, value); }
  u32 state() const noexcept { return read(Debug) & 0xFU; }
  u64 now() const noexcept { return clock_.read_counter() - start_; }
  u64 ticks(u32 ms) const noexcept { return (frequency_ * ms + 999) / 1000; }

  // A stopped counter must not turn a command or a power delay into an infinite loop.
  template <typename Ready> Result<void, Error> poll(Ready ready) const noexcept {
    u64 last = now();
    for (u32 stalled = 0; stalled < 65'536;) {
      if (ready(last)) {
        return {};
      }
      const u64 current = now();
      if (current < last) {
        return Error::TimerStalled;
      }
      stalled = current == last ? stalled + 1 : 0;
      last = current;
    }
    return Error::TimerStalled;
  }

  Result<void, Error> delay(u32 ms, u64 deadline = UINT64_MAX) const noexcept {
    const u64 end = now() + ticks(ms);
    return poll([end, deadline](u64 time) { return time >= end || time >= deadline; });
  }

public:
  void power_down() const noexcept {
    write(Config, 0);
    write(Power, 0);
    write(Command, 0);
    write(Argument, 0);
    write(ByteCount, 0);
    write(BlockCount, 0);
    write(Status, clear_status);
  }

private:
  Result<void, Error> reset(u32 divider, u32 card_hz) const noexcept {
    power_down();
    // Limit both FIFO thresholds to four words while preserving unrelated EDM bits.
    constexpr u32 thresholds = (31U << 14) | (31U << 9);
    write(Debug, (read(Debug) & ~thresholds) | (4U << 14) | (4U << 9));
    write(Divider, divider);
    write(Timeout, card_hz / 2); // 500 ms in SD clock cycles.
    // SLOW_CARD keeps the full divider active. WIDE_INT_BUS leaves the external bus at one bit.
    constexpr u32 config = (1U << 3) | (1U << 1);
    write(Config, config);
    if (read(Divider) != divider || read(Config) != config) {
      return Error::ResetFailed;
    }
    if (auto off = delay(20); !off) {
      return off.error();
    }
    write(Power, 1);
    if (auto on = delay(20); !on) {
      return on.error();
    }
    if (read(Power) != 1 || state() > 1) {
      return Error::ResetFailed;
    }
    return {};
  }

  static Result<void, Error> check_status(u32 status, Error timeout) noexcept {
    if (status & 0x40U) {
      return Error::CommandTimeout;
    }
    if (status & 0x80U) {
      return timeout;
    }
    if (status & 0x08U) {
      return Error::FifoError;
    }
    if (status & 0x30U) {
      return Error::CrcError;
    }
    return {};
  }

  Result<u32, Error> command(u32 index, u32 argument, u64 deadline = UINT64_MAX) const noexcept {
    if ((read(Command) & new_command) || state() > 1) {
      return Error::ControllerBusy;
    }
    const u64 begin = now();
    const Error expired = (index == 55 || index == 41) ? Error::PowerUpTimeout : Error::DataTimeout;
    if (begin >= deadline) {
      return expired;
    }
    write(Status, clear_status);
    u32 flags = 0;
    if (index == 0) {
      flags = no_response;
    } else if (index == 2 || index == 9) {
      flags = 1U << 9; // R2
    } else if (index == 7) {
      flags = 1U << 11; // R1b
    } else if (index == 17 || index == 24) {
      write(ByteCount, sector_size);
      write(BlockCount, 1);
      flags = index == 17 ? 1U << 6 : 1U << 7;
    }
    write(Argument, argument);
    write(Command, new_command | index | flags);

    const u64 end = begin + ticks(100);
    u32 cmd = 0;
    u64 time = 0;
    const auto complete = poll([&](u64 current) {
      time = current;
      cmd = read(Command);
      return !(cmd & new_command) || current >= end || current >= deadline;
    });
    if (!complete) {
      return complete.error();
    }
    if (time >= deadline) {
      return expired;
    }
    if (time >= end) {
      return Error::CommandTimeout;
    }
    // ACMD41 returns R3 without a CRC. Only an isolated CRC7 indication is benign.
    const u32 status = read(Status);
    constexpr u32 crc7 = 1U << 4;
    if (index == 41 && (status & 0xF8U) == crc7) {
      write(Status, crc7);
    } else if (auto result = check_status(status, Error::CommandTimeout); !result) {
      return result.error();
    } else if (cmd & failed) {
      return Error::CommandFailed;
    }
    return index == 0 ? 0U : read(Response);
  }

  Result<Card, Error> identify(u32 divider, u32 card_hz) const noexcept {
    if (auto result = reset(divider, card_hz); !result) {
      return result.error();
    }
    if (auto idle = command(0, 0); !idle) {
      return idle.error();
    }
    if (auto wait = delay(2); !wait) {
      return wait.error();
    }
    constexpr u32 pattern = 0x1AA; // 2.7 to 3.6 V and an alternating check pattern.
    const auto echo = command(8, pattern);
    if (!echo) {
      return echo.error();
    }
    if (*echo != pattern) {
      return Error::InvalidEcho;
    }

    // One budget covers both commands, all retries and the inter-pair delays.
    const u64 deadline = now() + frequency_;
    for (u32 attempt = 0; attempt < 1000; ++attempt) {
      const auto app = command(55, 0, deadline);
      if (!app) {
        return app.error();
      }
      constexpr u32 app_cmd = 1U << 5;
      if (!(*app & app_cmd) || (*app & r1_errors)) {
        return Error::AppCommandRejected;
      }
      const auto ocr = command(41, voltage | (1U << 30), deadline);
      if (!ocr) {
        return ocr.error();
      }
      if (!(*ocr & voltage) || (*ocr & (1U << 24))) { // Never requested a switch to 1.8 V.
        return Error::VoltageMismatch;
      }
      if (*ocr & (1U << 31)) {
        return Card{.clock_hz = card_hz, .ocr = *ocr};
      }
      if (auto wait = delay(1, deadline); !wait) {
        return wait.error();
      }
    }
    return Error::PowerUpTimeout;
  }

  Result<u32, Error> short_status(u32 index, u32 argument, u64 deadline) const noexcept {
    const auto response = command(index, argument, deadline);
    if (!response) {
      return response.error();
    }
    if (*response & (1U << 26)) {
      return Error::ReadOnly;
    }
    if (*response & r1_errors) {
      return Error::CardStatus;
    }
    return *response;
  }

  // Neither CMD7 nor the last FIFO access guarantees the card has finished programming.
  Result<void, Error> wait_ready(u64 deadline) const noexcept {
    for (u32 attempt = 0; attempt < 500; ++attempt) {
      const auto status = short_status(13, rca_, deadline);
      if (!status) {
        return status.error();
      }
      if ((*status & 0x1F00U) == 0x0900U) { // TRAN and READY_FOR_DATA
        return {};
      }
      if (auto wait = delay(1, deadline); !wait) {
        return wait.error();
      }
    }
    return Error::DataTimeout;
  }

public:
  Controller(Registers &io, Clock &clock) noexcept : io_(io), clock_(clock) {}

  Result<Card, Error> probe(const platform::SdHostInfo &host, Bus bus) noexcept {
    if (host.kind == platform::SdHostKind::None) {
      return Error::NoHost;
    }
    constexpr u64 mapped_end = 1ULL << 32;
    if (host.kind != platform::SdHostKind::Bcm2835 || !host.valid || !host.base_addr || host.base_addr % 4 ||
        host.base_addr >= mapped_end || host.size > mapped_end - host.base_addr ||
        host.size < BlockCount + sizeof(u32) || host.irq < 32 || host.irq >= 104 || !host.clock_phandle ||
        host.clock_phandle == UINT32_MAX || (host.bus_width != 1 && host.bus_width != 4)) {
      return Error::InvalidResources;
    }
    if (!bus.pins_confirmed) {
      return Error::PinsUnconfirmed;
    }
    if (!bus.parent_hz) {
      return Error::ClockUnavailable;
    }
    // SDCDIV encodes divisor minus two in 11 bits. Never round up the identification clock.
    const u32 required = 1 + (bus.parent_hz - 1) / 400'000;
    const u32 divisor = required < 2 ? 2 : required;
    const u32 card_hz = bus.parent_hz / divisor;
    if (divisor > 2049 || card_hz < 100'000) {
      return Error::ClockOutOfRange;
    }
    const u64 frequency = clock_.frequency();
    if (frequency < 1000 || frequency > UINT32_MAX) {
      return Error::TimerUnavailable;
    }
    base_ = host.base_addr;
    frequency_ = frequency;
    start_ = clock_.read_counter();
    // Only identification, data-idle and powered-down hosts can be reset safely.
    const u32 initial = state();
    if ((read(Command) & new_command) || (initial > 1 && initial != 8)) {
      return Error::ControllerBusy;
    }
    auto card = identify(divisor - 2, card_hz);
    if (!card) {
      power_down();
    }
    return card;
  }

  Result<Geometry, Error> select() noexcept {
    const u64 deadline = now() + ticks(500);
    if (auto cid = command(2, 0, deadline); !cid) {
      return cid.error();
    }
    const auto address = command(3, 0, deadline);
    if (!address) {
      return address.error();
    }
    rca_ = *address & 0xFFFF0000U;
    if (!rca_ || (*address & 0xE000U)) { // R6 carries CRC, illegal command and general error in bits 15:13.
      return Error::InvalidRca;
    }
    const auto csd = command(9, rca_, deadline);
    if (!csd) {
      return csd.error();
    }
    // SDHOST stores CSD bits 127:96 in SDRSP3. CSD v2 C_SIZE[69:48] counts 512 KiB units minus one.
    const u32 middle = read(Response2);
    const u32 classes = middle >> 20; // Command classes 2 and 4 cover block reads and writes.
    if ((read(Response3) >> 30) != 1 || !(classes & (1U << 2)) || ((middle >> 16) & 15U) != 9 ||
        ((*csd >> 22) & 15U) != 9) {
      return Error::InvalidCsd;
    }
    const u32 size = ((middle & 0x3FU) << 16) | (read(Response1) >> 16);
    const Geometry geometry{.sectors = (static_cast<u64>(size) + 1) << 10,
                            .read_only = !(classes & (1U << 4)) || (*csd & 0x3000U)};
    if (auto selected = short_status(7, rca_, deadline); !selected) {
      return selected.error();
    }
    if (auto ready = wait_ready(deadline); !ready) {
      return ready.error();
    }
    return geometry;
  }

  Result<void, Error> transfer(u32 lba, void *destination, const void *source) const noexcept {
    const u64 deadline = now() + ticks(500);
    u32 buffer[sector_size / sizeof(u32)];
    if (source) {
      moss::memcpy(buffer, source, sector_size);
    }
    if (auto response = short_status(source ? 24 : 17, lba, deadline); !response) {
      return response.error();
    }

    constexpr u32 count = sector_size / sizeof(u32);
    u32 moved = 0;
    u32 status = 0;
    bool finished = false;
    const auto result = poll([&](u64 time) {
      status = read(Status);
      if (time >= deadline || (status & 0xF8U)) {
        return true;
      }
      const u32 edm = read(Debug);
      const u32 fill = (edm >> 4) & 31U;
      if (fill > 16 || (destination && fill > count - moved)) {
        status |= 0x08U;
        return true;
      }
      const u32 fsm = edm & 15U;
      if (moved == count) {
        finished = !fill && fsm == 1;
        return finished;
      }
      // Only feed a write in WRITEDATA, WRITEWAIT or WRITESTART. An idle FIFO is empty too.
      if (source && fsm != 3 && fsm != 7 && fsm != 10 && fsm != 11 && fsm != 13) {
        return false;
      }
      if (destination && fsm != 1 && fsm != 2 && fsm != 4 && fsm != 5) {
        return false;
      }
      const u32 available = source ? 16 - fill : fill;
      for (u32 i = 0; i < available && moved < count; ++i) {
        if (source) {
          write(Data, buffer[moved]);
        } else {
          buffer[moved] = read(Data);
        }
        ++moved;
      }
      return false;
    });
    if (!result) {
      return result.error();
    }
    // CRC and FIFO errors can arrive after the last word. Check before CMD13 clears W1C status.
    if (auto checked = check_status(status | read(Status), Error::DataTimeout); !checked) {
      return checked.error();
    }
    if (!finished) {
      return Error::DataTimeout;
    }
    if (auto ready = wait_ready(deadline); !ready) {
      return ready.error();
    }
    if (destination) {
      moss::memcpy(destination, buffer, sector_size);
    }
    return {};
  }
};

template <typename Registers, typename Clock>
concept HostAccess = requires(Registers &io, Clock &clock, PhysAddr address, u32 value) {
  { io.read32(address) } noexcept;
  { io.write32(address, value) } noexcept;
  { clock.frequency() } noexcept;
  { clock.read_counter() } noexcept;
  requires is_same_v<decltype(io.read32(address)), u32>;
  requires is_same_v<decltype(clock.read_counter()), u64>;
};

// The caller owns the host exclusively. Register accesses use ordered physical addresses.
// The counter is independent of the card clock and must advance throughout the power cycle.
export template <typename Registers, typename Clock>
  requires HostAccess<Registers, Clock>
[[nodiscard]] Result<Card, Error> negotiate(const platform::SdHostInfo &host, Bus bus, Registers &io,
                                            Clock &clock) noexcept {
  return Controller<Registers, Clock>(io, clock).probe(host, bus);
}

export template <typename Registers, typename Clock>
  requires HostAccess<Registers, Clock>
class Device {
  Controller<Registers, Clock> controller_;
  atomic<bool> busy_{};
  atomic<u64> capacity_{};
  atomic<bool> read_only_{};

  struct Access {
    atomic<bool> &busy;
    bool acquired{!busy.exchange(true, memory_order_acquire)};
    ~Access() noexcept {
      if (acquired) {
        busy.store(false, memory_order_release);
      }
    }
  };

  Result<void, Error> transfer(u64 lba, void *destination, const void *source, usize length) noexcept {
    const Access access{busy_};
    if (!access.acquired) {
      return Error::ControllerBusy;
    }
    if (!capacity()) {
      return Error::NotSelected;
    }
    if ((!source && !destination) || length != sector_size || lba >= capacity()) {
      return Error::InvalidRequest;
    }
    if (source && read_only()) {
      return Error::ReadOnly;
    }
    const auto result = controller_.transfer(static_cast<u32>(lba), destination, source);
    if (!result) {
      // A failed write can already have reached the medium. Never retry it implicitly.
      capacity_.store(0);
      controller_.power_down();
      return result.error();
    }
    return {};
  }

public:
  Device(Registers &io, Clock &clock) noexcept : controller_(io, clock) {}

  [[nodiscard]] Result<void, Error> initialize(const platform::SdHostInfo &host, Bus bus) noexcept {
    const Access access{busy_};
    if (!access.acquired || capacity()) {
      return Error::ControllerBusy;
    }
    const auto card = controller_.probe(host, bus);
    if (!card) {
      return card.error();
    }
    if (!card->high_capacity()) {
      controller_.power_down();
      return Error::UnsupportedCard;
    }
    const auto geometry = controller_.select();
    if (!geometry) {
      controller_.power_down();
      return geometry.error();
    }
    read_only_.store(geometry->read_only);
    capacity_.store(geometry->sectors);
    return {};
  }

  [[nodiscard]] u64 capacity() const noexcept { return capacity_.load(); }
  [[nodiscard]] bool read_only() const noexcept { return read_only_.load(); }
  [[nodiscard]] Result<void, Error> read(u64 lba, void *data, usize length) noexcept {
    return transfer(lba, data, nullptr, length);
  }
  [[nodiscard]] Result<void, Error> write(u64 lba, const void *data, usize length) noexcept {
    return transfer(lba, nullptr, data, length);
  }
  [[nodiscard]] static Result<void, Error> flush() noexcept { return Error::FlushUnsupported; }
};

} // namespace moss::kernel::drivers::sdhost
