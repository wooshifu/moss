"""Compile the production parser against firmware-style bindings, not QEMU's simplified tree."""

import json
import re
import shutil
import struct
import subprocess
import tarfile
from pathlib import Path

import pytest

from scripts import check_pfa_firmware as firmware
from scripts import pfa_fixture

ROOT = Path(__file__).resolve().parents[2]


@pytest.mark.parametrize("arch,base", [("ARM64", 0x44000025), ("RISCV64", 0x84000025)])
def test_unaligned_reservation_matches_fixture(tmp_path, monkeypatch, arch, base):
    dtb = tmp_path / "fixture.dtb"
    cells = f"0 {base:x} 0 2001"

    def read_property(*args):
        assert args == ("fdtget", "-t", "x", str(dtb), f"/reserved-memory/test2@{base:x}", "reg")
        return cells

    monkeypatch.setattr(pfa_fixture, "command", read_property)
    address, data = pfa_fixture.checked_reservation(arch, dtb)
    assert address == base and len(data) == 8193 and data[0] and data[-1]
    cells = f"0 {base:x} 0 2000"
    with pytest.raises(ValueError, match="unexpected test reservation"):
        pfa_fixture.checked_reservation(arch, dtb)


def without_modules(source):
    source = re.sub(r"^(?:export )?module[^;]*;|^import[^;]*;", "", source, flags=re.MULTILINE)
    return source.replace("export namespace", "namespace")


@pytest.fixture(scope="module")
def parser_binary(tmp_path_factory):
    clang, clangxx = shutil.which("clang"), shutil.which("clang++")
    if not clang or not clangxx:
        pytest.skip("LLVM is required for the production FDT parser harness")
    output = tmp_path_factory.mktemp("fdt-firmware")
    include = ROOT / "src/fdt/libfdt"
    objects = []
    # The parser uses readers only; fdt_addresses.c also references unvendored writer APIs.
    for name in ("fdt.c", "fdt_ro.c", "fdt_strerror.c"):
        source = include / name
        obj = output / (source.stem + ".o")
        subprocess.run([clang, "-I", str(include), "-c", str(source), "-o", str(obj)], check=True, capture_output=True)
        objects.append(str(obj))
    source = output / "parser.cpp"
    source.write_text(
        """
#include <cstdint>
#include <cstdio>
namespace moss {
using u8 = std::uint8_t; using u16 = std::uint16_t;
using u32 = std::uint32_t; using u64 = std::uint64_t;
using PhysAddr = u64; using VirtAddr = u64; using usize = std::size_t;
namespace kernel { using moss::PhysAddr; using moss::VirtAddr; using moss::usize; constexpr usize PAGE_SIZE = 4096; }
}
"""
        + without_modules((ROOT / "src/platform/src/platform.cppm").read_text())
        + without_modules((ROOT / "src/fdt/src/fdt.cppm").read_text())
        + r"""
int main(int argc, char **argv) {
  if (argc != 2) return 2;
  auto *input = std::fopen(argv[1], "rb");
  if (!input) return 2;
  // Fixtures are small; a 64 KiB bound avoids depending on hosted C++ string
  // headers, whose libc declarations conflict with the kernel's freestanding ones on macOS.
  alignas(std::uint64_t) char tree[64 * 1024];
  auto size = std::fread(tree, 1, sizeof(tree), input);
  std::fclose(input);
  if (!size || size == sizeof(tree) || !moss::fdt::parse_dtb(tree)) return 3;
  const auto &p = moss::kernel::platform::hardware;
  const auto window = [](const auto &region) {
    std::printf("[%llu,%llu]", static_cast<unsigned long long>(region.base_addr),
                static_cast<unsigned long long>(region.size));
  };
  std::printf("{\"memory_valid\":%s,\"timer\":%u,\"uart\":%u,\"intc_valid\":%s,\"sdhost\":",
              p.memory_map_valid ? "true" : "false", p.timer_interrupt, p.uart.irq, p.intc.valid ? "true" : "false");
  const auto &host = p.sdhost;
  if (host.kind == moss::kernel::platform::SdHostKind::None) {
    std::printf("null");
  } else {
    std::printf("{\"valid\":%s,\"base\":%llu,\"size\":%llu,\"irq\":%u,\"bus_width\":%u,"
                "\"clock_phandle\":%u,\"clock_id\":%u,\"pinctrl_gpio\":",
                host.valid ? "true" : "false", static_cast<unsigned long long>(host.base_addr),
                static_cast<unsigned long long>(host.size), host.irq, host.bus_width,
                host.clock_phandle, host.clock_id);
    window(host.pinctrl_gpio);
    std::printf(",\"firmware_mailbox\":");
    window(host.firmware_mailbox);
    std::printf("}");
  }
  std::printf(",\"timebase_frequency\":%llu", static_cast<unsigned long long>(p.timebase_frequency));
  std::printf(",\"virtio_mmio\":[");
  for (unsigned i = 0; i < p.virtio_mmio_count; ++i) {
    if (i) std::printf(",");
    window(p.virtio_mmio[i]);
  }
  std::printf("]");
  const auto &usb = p.usb_host;
  std::printf(",\"usb_host\":");
  if (usb.kind == moss::kernel::platform::UsbHostKind::None) {
    std::puts("null}");
  } else {
    std::printf("{\"valid\":%s,\"base\":%llu,\"size\":%llu,\"mphi_base\":%llu,\"mphi_size\":%llu,"
                "\"irq\":%u,\"soft_irq\":%u,\"clock_phandle\":%u,\"clock_freq\":%u,\"phy_phandle\":%u,"
                "\"power_phandle\":%u,\"power_domain\":%u,\"dma_bus_base\":%llu,\"dma_cpu_base\":%llu,"
                "\"dma_size\":%llu}}\n",
                usb.valid ? "true" : "false", static_cast<unsigned long long>(usb.base_addr),
                static_cast<unsigned long long>(usb.size), static_cast<unsigned long long>(usb.mphi_base),
                static_cast<unsigned long long>(usb.mphi_size), usb.irq, usb.soft_irq, usb.clock_phandle,
                usb.clock_freq, usb.phy_phandle, usb.power_phandle, usb.power_domain,
                static_cast<unsigned long long>(usb.dma_bus_base), static_cast<unsigned long long>(usb.dma_cpu_base),
                static_cast<unsigned long long>(usb.dma_size));
  }
}
"""
    )
    binary = output / "parser"
    result = subprocess.run(
        [clangxx, "-std=c++23", "-I", str(include), str(source), *objects, "-o", str(binary)],
        capture_output=True,
        text=True,
    )
    assert result.returncode == 0, result.stderr
    return binary


def parse_tree(binary, tree):
    result = subprocess.run([str(binary), str(tree)], check=True, capture_output=True, text=True)
    return json.loads(result.stdout)


def compile_tree(tmp_path, source):
    dtc = shutil.which("dtc")
    if not dtc:
        pytest.skip("dtc is required to compile the generated firmware tree")
    tree = tmp_path / "firmware.dtb"
    subprocess.run([dtc, "-q", "-O", "dtb", "-o", tree], input=source, text=True, check=True, capture_output=True)
    return tree


@pytest.fixture(scope="module")
def pi_firmware():
    archive = ROOT / "docs/performance/rpi3b-2026-10-17-pmu-evidence.tar.gz"
    with tarfile.open(archive) as evidence:
        return evidence.extractfile("references/firmware.dtb").read()


def test_pi_sdhost(parser_binary, pi_firmware, tmp_path):
    tree = tmp_path / "pi.dtb"
    tree.write_bytes(pi_firmware)
    # The same tree has disabled SDHCI and an enabled, non-removable SDIO function.
    assert parse_tree(parser_binary, tree)["sdhost"] == {
        "valid": True,
        "base": 0x3F202000,
        "size": 0x100,
        "irq": 88,
        "bus_width": 4,
        "clock_phandle": 7,
        "clock_id": 20,
        "pinctrl_gpio": [0x3F200000, 0xB4],
        "firmware_mailbox": [0x3F00B880, 0x40],
    }


@pytest.mark.parametrize(
    ("resource", "original", "invalid"),
    [
        ("pinctrl_gpio", (0x7E200000, 0xB4), (0x7E200000, 0x14)),
        ("pinctrl_gpio", (0x7E200000, 0xB4), (0x7E202000, 0xB4)),
        ("firmware_mailbox", (0x7E00B880, 0x40), (0x7E00B880, 0x20)),
        ("firmware_mailbox", (0x7E00B880, 0x40), (0x7E00B881, 0x40)),
    ],
)
def test_bad_sdhost_window(parser_binary, pi_firmware, tmp_path, resource, original, invalid):
    tree = tmp_path / "pi.dtb"
    tree.write_bytes(pi_firmware)
    expected = parse_tree(parser_binary, tree)
    assert all(expected["sdhost"][resource])
    expected["sdhost"][resource] = [0, 0]
    cells = struct.pack(">II", *original)
    assert pi_firmware.count(cells) == 1
    tree.write_bytes(pi_firmware.replace(cells, struct.pack(">II", *invalid)))
    assert parse_tree(parser_binary, tree) == expected


@pytest.mark.parametrize(
    ("resource", "node", "prop", "values"),
    [
        ("pinctrl_gpio", "mmc@7e202000", "pinctrl-0", [28]),  # Same pins, eMMC function.
        ("pinctrl_gpio", "gpio@7e200000/sdhost_gpio48", "brcm,pins", [48, 49, 50, 51, 52, 52]),
        ("pinctrl_gpio", "gpio@7e200000/sdhost_gpio48", "brcm,function", [4, 4]),
        ("firmware_mailbox", "cprman@7e101000", "firmware", [0]),
        ("firmware_mailbox", "firmware", "mboxes", [31, 0]),
        ("firmware_mailbox", "mailbox@7e00b880", "#mbox-cells", [1]),
        ("firmware_mailbox", "mailbox@7e00b880", "reg", [0x7E201000, 0x40]),  # UART alias.
    ],
)
def test_bad_sdhost_binding(parser_binary, pi_firmware, tmp_path, resource, node, prop, values):
    fdtput = shutil.which("fdtput")
    if not fdtput:
        pytest.skip("fdtput is required to modify individual firmware properties")
    tree = tmp_path / "pi.dtb"
    tree.write_bytes(pi_firmware)
    expected = parse_tree(parser_binary, tree)
    assert all(expected["sdhost"][resource])
    expected["sdhost"][resource] = [0, 0]
    subprocess.run([fdtput, "-t", "u", tree, f"/soc/{node}", prop, *map(str, values)], check=True, capture_output=True)
    assert parse_tree(parser_binary, tree) == expected


def test_pi_usb_host(parser_binary, pi_firmware, tmp_path):
    tree = tmp_path / "pi.dtb"
    tree.write_bytes(pi_firmware)
    assert parse_tree(parser_binary, tree)["usb_host"] == {
        "valid": True,
        "base": 0x3F980000,
        "size": 0x10000,
        "mphi_base": 0x3F006000,
        "mphi_size": 0x1000,
        "irq": 41,
        "soft_irq": 64,
        "clock_phandle": 0x18,
        "clock_freq": 480_000_000,
        "phy_phandle": 0x19,
        "power_phandle": 0x14,
        "power_domain": 6,
        "dma_bus_base": 0xC0000000,
        "dma_cpu_base": 0,
        "dma_size": 0x3F000000,
    }


@pytest.mark.parametrize(
    ("original", "invalid"),
    [
        ((0x7E202000, 0x100), (0x7E202000, 0x50)),
        ((0x7E202000, 0x100), (0x7FFFFFF0, 0x100)),
        ((2, 24), (2, 32)),
    ],
)
def test_bad_sdhost_preserves_boot_resources(parser_binary, pi_firmware, tmp_path, original, invalid):
    # Replace one unique pair of big-endian cells without changing any DTB offsets.
    cells = struct.pack(">II", *original)
    assert pi_firmware.count(cells) == 1
    tree = tmp_path / "bad.dtb"
    tree.write_bytes(pi_firmware.replace(cells, struct.pack(">II", *invalid)))
    info = parse_tree(parser_binary, tree)
    assert info["memory_valid"] and info["intc_valid"] and info["timer"] == 19 and info["uart"] == 89
    assert info["usb_host"]["valid"]
    assert info["sdhost"] == {
        "valid": False,
        "base": 0,
        "size": 0,
        "irq": 0,
        "bus_width": 0,
        "clock_phandle": 0,
        "clock_id": 0,
        "pinctrl_gpio": [0, 0],
        "firmware_mailbox": [0, 0],
    }


@pytest.mark.parametrize(
    ("original", "invalid"),
    [
        ((0x7E980000, 0x10000), (0x7E980000, 0x1000)),
        ((0x7E980000, 0x10000), (0x7E980002, 0x10000)),
        ((0x7E980000, 0x10000), (0x7E201000, 0x10000)),  # USB core aliases PL011.
        ((0x7E006000, 0x1000), (0x7E201000, 0x1000)),  # MPHI aliases PL011.
        ((0x7E006000, 0x1000), (0x7E006000, 0x100)),
        ((0x7E006000, 0x1000), (0x7E980000, 0x1000)),
        ((0x7E006000, 0x1000), (0x7EFFFFFC, 0x1000)),
        ((1, 9, 2, 0), (1, 32, 2, 0)),
        ((1, 9, 2, 0), (1, 9, 3, 0)),
        ((1, 9, 2, 0), (1, 9, 1, 9)),
        ((480_000_000,), (0,)),
        ((0x14, 6), (0x18, 6)),
        ((0x14, 6), (0x14, 5)),
        ((0xC0000000, 0, 0x3F000000), (0xC0000000, 0, 0x40000001)),
    ],
)
def test_bad_usb_preserves_boot_resources(parser_binary, pi_firmware, tmp_path, original, invalid):
    tree = tmp_path / "pi.dtb"
    tree.write_bytes(pi_firmware)
    expected = parse_tree(parser_binary, tree)
    cells = struct.Struct(f">{len(original)}I")
    assert pi_firmware.count(cells.pack(*original)) == 1
    tree.write_bytes(pi_firmware.replace(cells.pack(*original), cells.pack(*invalid)))
    info = parse_tree(parser_binary, tree)
    usb = info.pop("usb_host")
    assert usb["valid"] is False and not any(usb.values())
    assert expected.pop("usb_host")["valid"] and expected["sdhost"]["valid"]
    assert info == expected


@pytest.mark.parametrize("machine", ["raspi3ap", "raspi3b", "raspi4b"])
def test_qemu_pi_without_sdhost(parser_binary, machine):
    info = parse_tree(parser_binary, ROOT / f"scripts/qemu/{machine}.dtb")
    assert info["memory_valid"] and info["intc_valid"] and info["sdhost"] is None
    assert info["usb_host"] is None
    assert info["virtio_mmio"] == []


@pytest.mark.parametrize(("base", "size", "count"), [(0xA000000, 0x200, 32), (0x10001000, 0x1000, 8)])
def test_virtio_mmio_transports(parser_binary, tmp_path, base, size, count):
    # ARM virt uses root nodes, RV64 virt places the transports under /soc with identity ranges.
    windows = [[base + i * size, size] for i in range(count)]
    # An extra ARM node must not overrun the fixed transport table.
    candidates = [*windows, [base + count * size, size]] if count == 32 else windows
    devices = "".join(
        f'virtio_mmio@{addr:x} {{ compatible = "virtio,mmio"; reg = <0 {addr} 0 {extent}>; }};'
        for addr, extent in candidates
    )
    if count == 8:
        devices = "soc { #address-cells = <2>; #size-cells = <2>; ranges;" + devices + "};"
    tree = compile_tree(
        tmp_path,
        "/dts-v1/; / { #address-cells = <2>; #size-cells = <2>;"
        'memory@80000000 { device_type = "memory"; reg = <0 0x80000000 0 0x10000000>; };' + devices + "};",
    )
    assert parse_tree(parser_binary, tree)["virtio_mmio"] == windows


def test_virtio_mmio_filters_unsafe_windows(parser_binary, tmp_path):
    tree = compile_tree(
        tmp_path,
        """/dts-v1/;
/ {
  #address-cells = <2>; #size-cells = <2>;
  memory@10000 { device_type = "memory"; reg = <0 0x10000 0 0x1000>, <0 0x20000 0 0x1000>; };
  memory@40800 { device_type = "memory"; reg = <0 0x40800 0 0x1000>; };
  uart { compatible = "arm,pl011"; reg = <0 0x30000 0 0x200>; };
  first { compatible = "virtio,mmio"; reg = <0 0x1000 0 0x200>; };
  duplicate { compatible = "virtio,mmio"; reg = <0 0x1000 0 0x200>; };
  overlap { compatible = "virtio,mmio"; reg = <0 0x1100 0 0x200>; };
  disabled { compatible = "virtio,mmio"; status = "disabled"; reg = <0 0x2000 0 0x200>; };
  small { compatible = "virtio,mmio"; reg = <0 0x3000 0 0x100>; };
  unaligned { compatible = "virtio,mmio"; reg = <0 0x4001 0 0x200>; };
  odd { compatible = "virtio,mmio"; reg = <0 0x5000 0 0x201>; };
  multiple { compatible = "virtio,mmio"; reg = <0 0x6000 0 0x200>, <0 0x7000 0 0x200>; };
  high { compatible = "virtio,mmio"; reg = <1 0 0 0x200>; };
  wrap { compatible = "virtio,mmio"; reg = <0 0xffffff00 0 0x200>; };
  ram { compatible = "virtio,mmio"; reg = <0 0x20000 0 0x200>; };
  partial { compatible = "virtio,mmio"; reg = <0 0xff00 0 0x200>; };
  before-ram { compatible = "virtio,mmio"; reg = <0 0x40600 0 0x200>; };
  after-ram { compatible = "virtio,mmio"; reg = <0 0x41800 0 0x200>; };
  console { compatible = "virtio,mmio"; reg = <0 0x30000 0 0x200>; };
  zero { compatible = "virtio,mmio"; reg = <0 0 0 0x200>; };
  off { status = "disabled"; #address-cells = <2>; #size-cells = <2>; ranges;
    child { compatible = "virtio,mmio"; reg = <0 0x8000 0 0x200>; };
  };
  soc { #address-cells = <1>; #size-cells = <1>; ranges = <0 0 0x9000 0x1000>;
    outside { compatible = "virtio,mmio"; reg = <0xf00 0x200>; };
    last { compatible = "virtio,mmio"; reg = <0x200 0x200>; status = "ok"; };
  };
  boundary { compatible = "virtio,mmio"; reg = <0 0xfffffef8 0 0x108>; };
};""",
    )
    info = parse_tree(parser_binary, tree)
    assert info["memory_valid"]
    assert info["virtio_mmio"] == [[0x1000, 0x200], [0x9200, 0x200], [0xFFFFFEF8, 0x108]]


def test_virtio_mmio_requires_valid_ram_map(parser_binary, tmp_path):
    tree = compile_tree(
        tmp_path,
        """/dts-v1/;
/ {
  #address-cells = <1>; #size-cells = <1>;
  memory@0 { device_type = "memory"; reg = <0 0x10000>, <0x8000 0x10000>; };
  device { compatible = "virtio,mmio"; reg = <0x20000 0x200>; };
};""",
    )
    info = parse_tree(parser_binary, tree)
    assert not info["memory_valid"] and info["virtio_mmio"] == []


@pytest.mark.parametrize(("case", "expected"), [("timebase_missing", "missing"), ("timebase_zero", "0 0 0 0")])
def test_rv64_timebase_firmware(parser_binary, tmp_path, case, expected):
    if not shutil.which("fdtget") or not shutil.which("fdtput"):
        pytest.skip("fdtget and fdtput are required for the RV64 firmware fixtures")
    tree = compile_tree(
        tmp_path,
        """/dts-v1/;
/ {
  #address-cells = <1>; #size-cells = <1>;
  memory@80000000 { device_type = "memory"; reg = <0x80000000 0x10000000>; };
  cpus { #address-cells = <1>; #size-cells = <0>; timebase-frequency = <24000000>;
    cpu@0 { device_type = "cpu"; reg = <0>;
      intc: interrupt-controller { interrupt-controller; #interrupt-cells = <1>; };
    };
  };
  plic@c000000 { compatible = "sifive,plic-1.0.0"; reg = <0xc000000 0x400000>;
    interrupts-extended = <&intc 9>;
  };
};""",
    )
    info = parse_tree(parser_binary, tree)
    assert info["memory_valid"] and info["intc_valid"] and info["timebase_frequency"] == 24_000_000
    firmware.invalidate_timebase(tree, case)
    assert firmware.command("fdtget", "-t", "bx", "-d", "missing", str(tree), "/cpus", "timebase-frequency") == expected
    assert parse_tree(parser_binary, tree) == {**info, "timebase_frequency": 0}


@pytest.mark.parametrize("case", ["timebase_missing", "timebase_zero"])
def test_rv64_timebase_kernel_rejection(case):
    serial = "OpenSBI v1.8.1\r\nError: Hardware init failed\r\n\r\n=== RISC-V 64 PANIC ===\r\n"
    assert firmware.timebase_rejection(case, serial) == "kernel rejected the timebase"
    assert firmware.timebase_rejection(case, "Error: Hardware init failed unexpectedly") is None
    assert firmware.timebase_rejection(case, "startup_timeout") is None
    assert firmware.timebase_rejection(case, "Error: Memory management setup failed") is None


def test_only_missing_timebase_allows_opensbi_timer_failure():
    serial = (
        "\r\nOpenSBI v1.8.1\r\n\r\n"
        "fdt_driver_init_by_offset: clint@2000000 (sifive,clint0) init failed: -1006\r\n"
        "init_coldboot: timer init failed (error -1006)\r\n"
    )
    outcome = firmware.timebase_rejection("timebase_missing", serial)
    assert outcome == "OpenSBI timer init failed (-1006) before kernel entry"
    assert firmware.timebase_rejection("timebase_zero", serial) is None
    assert firmware.timebase_rejection("timebase_missing", serial.replace("-1006", "-1005")) is None
    assert firmware.timebase_rejection("timebase_missing", serial.replace("clint@2000000", "other")) is None
    assert firmware.timebase_rejection("timebase_missing", serial + "=== RISC-V 64 PANIC ===\n") is None


@pytest.mark.parametrize("timer", ["arm,armv7-timer", "arm,armv8-timer"])
@pytest.mark.parametrize(
    ("pool", "memory_valid"),
    [
        ("size = <0x4000000>; reusable;", True),
        ("reg = <0x10000000 0x1000000>;", True),
        ("size = <0>; reusable;", False),
        ("size = <0x4000000>; reusable; no-map;", False),
        ("reusable;", False),
    ],
)
def test_real_binding_timer_uart_and_memory(parser_binary, tmp_path, timer, pool, memory_valid):
    tree = compile_tree(
        tmp_path,
        """/dts-v1/;
/ {
  #address-cells = <1>; #size-cells = <1>; interrupt-parent = <&armctrl>;
  memory@0 { device_type = "memory"; reg = <0 0x3b400000>; };
  cpus { #address-cells = <1>; #size-cells = <0>;
    cpu@0 { device_type = "cpu"; reg = <0>; };
  };
  reserved-memory { #address-cells = <1>; #size-cells = <1>; ranges;
    pool { compatible = "shared-dma-pool"; POOL };
  };
  local: local_intc@40000000 { compatible = "brcm,bcm2836-l1-intc";
    reg = <0x40000000 0x100>; interrupt-controller; #interrupt-cells = <2>;
  };
  armctrl: interrupt-controller@3f00b200 { compatible = "brcm,bcm2836-armctrl-ic";
    reg = <0x3f00b200 0x200>; interrupt-controller; #interrupt-cells = <2>;
    interrupt-parent = <&local>; interrupts = <8 4>;
  };
  timer { compatible = "TIMER"; interrupt-parent = <&local>;
    interrupts = <0 4>, <1 4>, <3 4>, <2 4>;
  };
  serial@3f201000 { compatible = "arm,pl011"; reg = <0x3f201000 0x200>;
    interrupts = <2 25>;
  };
};
""".replace("POOL", pool).replace("TIMER", timer),
    )
    # BCM local source 3 maps to HAL IRQ 19; ARMCTRL bank 2 source 25 maps to IRQ 89.
    assert parse_tree(parser_binary, tree) == {
        "memory_valid": memory_valid,
        "timebase_frequency": 0,
        "timer": 19,
        "uart": 89,
        "intc_valid": True,
        "sdhost": None,
        "virtio_mmio": [],
        "usb_host": None,
    }
