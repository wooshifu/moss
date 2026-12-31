import json
import struct
import sys
from contextlib import nullcontext

import pytest

from scripts import check_x64_pvh_initrd as pvh
from scripts.artifacts import Artifacts

MAP_ERROR = b"BOOT ERROR: invalid PVH memory map"
HARDWARE_FAILED = b"Error: Hardware init failed"
MEMORY_FAILED = b"Error: Memory management setup failed"
MMU_READY = b"  Phase 1 complete: kernel PGD initialized"


@pytest.mark.parametrize(
    "expected, serial, status",
    [
        (MAP_ERROR, MAP_ERROR + b"\r\n" + HARDWARE_FAILED + b"\r\n", "passed"),
        (MAP_ERROR, MAP_ERROR + b" entry\r\n" + HARDWARE_FAILED + b"\r\n", "error"),
        (MAP_ERROR, MAP_ERROR + b"\n" + MEMORY_FAILED + b"\n", "error"),
        (MAP_ERROR, MAP_ERROR + b"\n" + HARDWARE_FAILED + b"\n" + pvh.BOOT_COMPLETED, "error"),
        (
            b"BOOT ERROR: invalid PVH initrd module",
            b"Booting from ROM..BOOT ERROR: invalid PVH initrd module\r\nError: Hardware init failed\r\n",
            "passed",
        ),
        (MEMORY_FAILED, MMU_READY + b"\r\n" + MEMORY_FAILED + b"\r\n", "passed"),
        (MEMORY_FAILED, b"  ERROR: MMU setup failed\r\n" + MEMORY_FAILED + b"\r\n", "error"),
        (MEMORY_FAILED, MMU_READY + b"\n[I] PFA layout: heap=0x381000\n" + MEMORY_FAILED + b"\n", "error"),
    ],
)
def test_rejection_requires_exact_boot_stage(tmp_path, monkeypatch, python_command, expected, serial, status):
    args = python_command(f"import sys; sys.stdout.buffer.write({serial!r})")
    monkeypatch.setattr(pvh, "build_qemu_args", lambda *a, **kw: args)
    result = pvh.run_case(
        Artifacts(tmp_path / "manifest.json", "X64", "xen-pvh", {}, {}),
        kernel=tmp_path / "kernel",
        initrd=tmp_path / "initrd",
        memory_mib=512,
        expected=expected,
        positive=False,
        qemu="unused",
        output=tmp_path / "case",
    )
    assert result["status"] == status


@pytest.mark.parametrize(
    "padded_start, relocated_size, relocated_span, valid",
    [
        (0x1FD00000, 4096, 4096, True),
        (0x1FE00000, 4096, 4096, False),
        (0x1FD00000, 1, 1, False),
        (0x1FD00000, 4096, 1, False),
    ],
)
def test_gate_checks_all_initrd_ranges(tmp_path, monkeypatch, padded_start, relocated_size, relocated_span, valid):
    kernel = tmp_path / "kernel"
    kernel.write_bytes(b"kernel")
    base = tmp_path / "initrd"
    base.write_bytes(bytes(4096))
    cfg = Artifacts(tmp_path / "manifest", "X64", "xen-pvh", {}, {"kernel": kernel, "initramfs": base})
    output = tmp_path / "report"
    monkeypatch.setattr(Artifacts, "load", lambda path: cfg)
    monkeypatch.setattr(
        sys, "argv", ["pvh", "--manifest", str(cfg.manifest), "--output", str(output), "--qemu", sys.executable]
    )

    calls = {}

    def replay(cfg, *, output, initrd, positive, mutation, expected, **kwargs):
        calls[output.name] = (mutation, expected, positive)
        result = {"status": "passed", "observed": "expected_marker"}
        if positive:
            start = {"base-512": 0x1FE00000, "padded-512": padded_start, "base-768": 0x2FE00000}[output.name]
            size = span = initrd.stat().st_size
            if output.name == "base-768":
                size, span = relocated_size, relocated_span
            result["initrd_range"] = {"start": start, "end": start + span, "size": size}
        return result

    monkeypatch.setattr(pvh, "run_case", replay)
    exit_code = pvh.main()
    report = json.loads((output / "results.json").read_text())
    assert len(report["cases"]) == 19
    for name in ("empty-memory-map", "oversized-memory-map"):
        assert calls[name] == (name, b"BOOT ERROR: invalid PVH start info", False)
    for name in ("null-memory-map", "memory-map-cross-limit"):
        assert calls[name] == (name, MAP_ERROR, False)
    for name in ("ram-above-limit", "ram-cross-limit"):
        assert calls[name] == (name, b"BOOT ERROR: invalid PVH RAM range", False)
    assert report["range_checks"] is valid
    assert exit_code == (0 if valid else 1)


def replay_pvh_mutation(monkeypatch, tmp_path, mutation, module_size=0x800000):
    # A 512 MiB guest with low firmware reservations and ACPI data above the initrd.
    entries = [
        (0, 0x9FC00, 1, 0),
        (0x9FC00, 0x400, 2, 0),
        (0xF0000, 0x10000, 2, 0),
        (0x100000, 0x1FEE0000, 1, 0),
        (0x1FFE0000, 0x20000, 3, 0),
    ]
    start = struct.pack("<IIIIQQQQII", pvh.PVH_MAGIC, 1, 0, 1, 0x7000, 0x7800, 0xF6000, 0x6000, len(entries), 0)
    replies = {
        "Z1,100000,1": b"OK",
        "c": b"S05",
        "z1,100000,1": b"OK",
        "p4": struct.pack("<Q", 0x5000).hex().encode(),
        "m5000,38": start.hex().encode(),
        "m6000,78": b"".join(struct.pack("<QQII", *entry) for entry in entries).hex().encode(),
        "m7000,10": struct.pack("<QQ", 0x1F700000, module_size).hex().encode(),
        "D": b"OK",
    }
    writes = []

    def command(self, packet):
        if packet.startswith("M"):
            writes.append(packet)
            return b"OK"
        return replies[packet]

    monkeypatch.setattr(pvh, "connect_socket", lambda *args: nullcontext())
    monkeypatch.setattr(pvh, "elf64_entry", lambda kernel: 0x100000)
    monkeypatch.setattr(pvh.GdbRemote, "command", command)
    details = pvh.mutate_pvh_boot_info(tmp_path / "kernel", tmp_path / "socket", None, mutation)
    return writes, details


@pytest.mark.parametrize("mutation, count", [("empty-memory-map", 0), ("oversized-memory-map", 129)])
def test_invalid_memory_map_count_preserves_pointer(monkeypatch, tmp_path, mutation, count):
    writes, details = replay_pvh_mutation(monkeypatch, tmp_path, mutation)
    assert writes == ["M5030,4:" + struct.pack("<I", count).hex()]
    assert details == {"memory_map_entries": count}


@pytest.mark.parametrize("mutation, address", [("null-memory-map", 0), ("memory-map-cross-limit", 0xFFFFFF90)])
def test_invalid_memory_map_pointer_preserves_count(monkeypatch, tmp_path, mutation, address):
    # Five 24-byte entries at 0xFFFFFF90 end eight bytes beyond 4 GiB.
    writes, details = replay_pvh_mutation(monkeypatch, tmp_path, mutation)
    assert writes == ["M5028,8:" + struct.pack("<Q", address).hex()]
    assert details == {"memory_map_address": address, "memory_map_entries": 5}


@pytest.mark.parametrize(
    "mutation, base, size",
    [("ram-above-limit", 0x100000000, 1), ("ram-cross-limit", 0xFFFFF000, 0x1001)],
)
def test_ram_range_exceeds_limit_by_one_byte(monkeypatch, tmp_path, mutation, base, size):
    writes, details = replay_pvh_mutation(monkeypatch, tmp_path, mutation)
    assert writes == ["M6018,18:" + struct.pack("<QQII", base, size, 1, 0).hex()]
    assert details == {"ram_base": base, "ram_size": size, "replaced_entry": 1}


@pytest.mark.parametrize("module_size", [0x800000, 0x7FFC04])
def test_cross_limit_reservation_overlaps_only_last_initrd_page(monkeypatch, tmp_path, module_size):
    writes, details = replay_pvh_mutation(monkeypatch, tmp_path, "reserved-cross-limit", module_size)

    base = 0x1FEFF000
    size = 0x100001000 - base
    assert writes == ["M6060,18:" + struct.pack("<QQII", base, size, 3, 0).hex()]
    assert details["reserved_base"] == base
    assert details["reserved_size"] == size
