"""Device tree fixtures for the QEMU virt page allocator checks."""

import subprocess
from pathlib import Path


def command(*args: str) -> str:
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT, timeout=15).strip()


def cells(*values: int) -> list[str]:
    return [f"{word:x}" for value in values for word in (value >> 32, value & 0xFFFFFFFF)]


def put(dtb: Path, node: str, name: str, *values: str) -> None:
    command("fdtput", "-p", "-t", "x", str(dtb), node, name, *values)


def reserve(dtb: Path, index: int, start: int, size: int) -> None:
    put(dtb, "/reserved-memory", "#address-cells", "2")
    put(dtb, "/reserved-memory", "#size-cells", "2")
    put(dtb, "/reserved-memory", "ranges")
    put(dtb, f"/reserved-memory/test{index}@{start:x}", "reg", *cells(start, size))


def reserved_fixture(arch: str) -> tuple[int, bytes]:
    # Span three pages of QEMU virt RAM with a nonzero pattern.
    base = {"ARM64": 0x40000000, "RISCV64": 0x80000000}[arch]
    return base + 64 * 2**20 + 37, bytes(1 + i % 251 for i in range(8193))


def checked_reservation(arch: str, dtb: Path) -> tuple[int, bytes]:
    address, seed = reserved_fixture(arch)
    prop = f"/reserved-memory/test2@{address:x}"
    try:
        words = command("fdtget", "-t", "x", str(dtb), prop, "reg").split()
    except subprocess.SubprocessError as error:
        raise ValueError("cannot read the test reservation in the DTB") from error
    if words != cells(address, len(seed)):
        raise ValueError("unexpected test reservation in the DTB")
    return address, seed
