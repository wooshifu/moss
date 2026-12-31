#!/usr/bin/env python3
"""Verify x64 PVH boot metadata and its production failure modes."""

import argparse
import hashlib
import json
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
from dataclasses import replace
from pathlib import Path
from typing import Any

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from qemu import build_qemu_args, resolve_qemu
from scripts.artifacts import Artifacts
from scripts.gen_initramfs import make_cpio_entry, make_cpio_trailer
from scripts.qemu_sockets import connect_socket, server_socket, socket_directory

# One MiB is large enough to move QEMU's page-aligned module interval while
# remaining negligible beside the minimum supported 256-MiB guest RAM.
INITRD_PADDING_BYTES = 1024 * 1024
# Debug builds normally reach the shell in a few seconds under TCG. Fifteen
# seconds preserves a wide host-load margin without turning a hang into a pass.
CASE_TIMEOUT_SECONDS = 15.0
# Polling every 20 ms keeps marker detection responsive without busy-spinning
# while TCG owns the CPU.
POLL_INTERVAL_SECONDS = 0.02
# Give QEMU two seconds to flush and exit after SIGTERM before forcing SIGKILL;
# this is cleanup time and does not extend a guest's acceptance deadline.
STOP_GRACE_SECONDS = 2.0
# Boot logs are normally well below one MiB; this ceiling bounds a runaway
# logger while retaining enough context for a failure report.
MAX_SERIAL_BYTES = 16 * 1024 * 1024
# Both profiles exceed Moss's 256-MiB floor. The 256-MiB difference moves
# QEMU's top-of-RAM module placement while keeping each acceptance boot small.
BASE_MEMORY_MIB = 512
RELOCATED_MEMORY_MIB = 768

# QEMU starts paused at the reset vector, then reaches the ELF entry after
# firmware has installed the PVH registers. Five seconds is a generous TCG
# bound for that short transition without inheriting the full boot timeout.
GDB_BREAK_TIMEOUT_SECONDS = 5.0
# RSP uses an eight-bit additive checksum and identifies hardware breakpoints
# as type one; QEMU's x86 target accepts a one-byte breakpoint kind.
GDB_CHECKSUM_MODULUS = 1 << 8
GDB_HARDWARE_BREAKPOINT_TYPE = 1
GDB_X86_BREAKPOINT_KIND = 1
# ELF64 stores e_entry at byte 24 of its little-endian file header.
ELF64_ENTRY_OFFSET = 24
ELF64_ENTRY_END = ELF64_ENTRY_OFFSET + 8
# AMD64's GDB remote register numbering assigns RSI register number four. The
# 32-bit PVH stub deliberately preserves EBX in ESI until the 64-bit ELF entry.
AMD64_RSI_REGISTER_NUMBER = 4
# The 56-byte PVH start_info includes the module list and memory-map pointer.
# Module size is the second 64-bit field in each 32-byte hvm_modlist_entry.
PVH_START_INFO_BYTES = 56
# Xen fixes HVM_START_MAGIC_VALUE to this value for PVH start_info discovery.
PVH_MAGIC = 0x336EC578
PVH_MODULE_LIST_OFFSET = 16
PVH_MODULE_SIZE_OFFSET = 8
PVH_MODULE_SIZE_BYTES = 8
# These match HvmStartInfo and PvhMemoryEntry in the production boot parser.
PVH_MEMORY_MAP_OFFSET = 40
# hvm_start_info stores the 32-bit entry count after the 64-bit map pointer.
PVH_MEMORY_COUNT_OFFSET = PVH_MEMORY_MAP_OFFSET + 8
PVH_MEMORY_ENTRY_BYTES = 24
# PVH memory-map type 1 identifies usable RAM.
PVH_RAM_TYPE = 1
PVH_BOOT_ADDRESS_LIMIT = 1 << 32
X64_PAGE_BYTES = 4096
# Match the production PVH admission bound before requesting the GDB packet.
PVH_MAX_MEMORY_ENTRIES = 128
# Adding two bytes to the final 64-bit address must be rejected as overflow.
PVH_OVERFLOW_BASE = (1 << 64) - 1
PVH_OVERFLOW_BYTES = 2
# Only the bootstrap CPU participates in these boot-contract checks. A single
# vCPU also makes the temporary entry breakpoint unambiguous and keeps CI cheap.
PVH_TEST_VCPUS = 1
# The production generator enumerates real entries from one. Match that
# convention even though neither parser nor boot policy consumes the inode.
FIXTURE_INODE = 1

INITRD_RANGE = re.compile(rb"initramfs: found at 0x([0-9a-f]+)-0x([0-9a-f]+) \(([0-9]+) bytes\)")
BOOT_COMPLETED = b"[boot] MOSS kernel boot completed"
MEMORY_SETUP_FAILED = b"Error: Memory management setup failed"
PANIC_MARKERS = (b"KERNEL PANIC", b"KERNEL PAGE FAULT", b"=== x64 PANIC ===")


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def stop(child: subprocess.Popen[bytes]) -> None:
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=STOP_GRACE_SECONDS)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()


class GdbRemote:
    """Minimal acknowledged-mode GDB remote client for one paused QEMU CPU."""

    def __init__(self, connection: socket.socket):
        self.connection = connection

    def _receive_exact(self, length: int) -> bytes:
        data = bytearray()
        while len(data) < length:
            chunk = self.connection.recv(length - len(data))
            if not chunk:
                raise ConnectionError("QEMU closed the GDB socket mid-packet")
            data.extend(chunk)
        return bytes(data)

    def _receive_packet(self) -> bytes:
        while self._receive_exact(1) != b"$":
            continue
        payload = bytearray()
        while True:
            byte = self._receive_exact(1)
            if byte == b"#":
                break
            payload.extend(byte)
        # RSP encodes its one-byte checksum as exactly two hexadecimal digits.
        checksum_text = self._receive_exact(2)
        if int(checksum_text, 16) != sum(payload) % GDB_CHECKSUM_MODULUS:
            self.connection.sendall(b"-")
            raise ConnectionError("QEMU sent an invalid GDB packet checksum")
        self.connection.sendall(b"+")
        return bytes(payload)

    def command(self, payload: str) -> bytes:
        encoded = payload.encode("ascii")
        checksum = sum(encoded) % GDB_CHECKSUM_MODULUS
        self.connection.sendall(b"$" + encoded + f"#{checksum:02x}".encode("ascii"))
        if self._receive_exact(1) != b"+":
            raise ConnectionError("QEMU did not acknowledge the GDB command")
        return self._receive_packet()


def elf64_entry(kernel: Path) -> int:
    header = kernel.read_bytes()[:ELF64_ENTRY_END]
    if len(header) < ELF64_ENTRY_END or not header.startswith(b"\x7fELF\x02\x01"):
        raise ValueError("PVH acceptance kernel is not a little-endian ELF64 image")
    return struct.unpack_from("<Q", header, ELF64_ENTRY_OFFSET)[0]


def mutate_pvh_boot_info(
    kernel: Path, gdb_socket: Path, child: subprocess.Popen[bytes], mutation: str
) -> dict[str, int]:
    deadline = time.monotonic() + GDB_BREAK_TIMEOUT_SECONDS
    with connect_socket(gdb_socket, child, deadline) as connection:
        remote = GdbRemote(connection)
        entry = elf64_entry(kernel)
        breakpoint = f"{GDB_HARDWARE_BREAKPOINT_TYPE},{entry:x},{GDB_X86_BREAKPOINT_KIND}"
        if remote.command(f"Z{breakpoint}") != b"OK":
            raise RuntimeError("QEMU rejected the temporary PVH-entry breakpoint")
        stopped = remote.command("c")
        if not stopped.startswith((b"S", b"T")):
            raise RuntimeError(f"QEMU did not stop at the PVH entry: {stopped!r}")
        if remote.command(f"z{breakpoint}") != b"OK":
            raise RuntimeError("QEMU could not remove the temporary PVH-entry breakpoint")

        encoded_pointer = remote.command(f"p{AMD64_RSI_REGISTER_NUMBER:x}")
        try:
            start_info = int.from_bytes(bytes.fromhex(encoded_pointer.decode("ascii")), "little")
        except ValueError as error:
            raise RuntimeError(f"QEMU returned an invalid PVH pointer: {encoded_pointer!r}") from error
        encoded_start = remote.command(f"m{start_info:x},{PVH_START_INFO_BYTES:x}")
        try:
            start = bytes.fromhex(encoded_start.decode("ascii"))
        except ValueError as error:
            raise RuntimeError(f"QEMU could not read PVH start info: {encoded_start!r}") from error
        if len(start) != PVH_START_INFO_BYTES:
            raise RuntimeError("QEMU returned truncated PVH start info")
        magic, module_count = struct.unpack_from("<I8xI", start)
        (module_list,) = struct.unpack_from("<Q", start, PVH_MODULE_LIST_OFFSET)
        if magic != PVH_MAGIC:
            raise RuntimeError("QEMU did not provide PVH start info")
        if mutation in ("empty-memory-map", "oversized-memory-map"):
            count_address = start_info + PVH_MEMORY_COUNT_OFFSET
            invalid_count = 0 if mutation == "empty-memory-map" else PVH_MAX_MEMORY_ENTRIES + 1
            replacement = struct.pack("<I", invalid_count)
            if remote.command(f"M{count_address:x},{len(replacement):x}:{replacement.hex()}") != b"OK":
                raise RuntimeError(f"QEMU rejected the {mutation} mutation")
            details = {"memory_map_entries": invalid_count}
        elif mutation in ("null-memory-map", "memory-map-cross-limit"):
            original_map, count = struct.unpack_from("<QI", start, PVH_MEMORY_MAP_OFFSET)
            if not original_map or not 1 < count <= PVH_MAX_MEMORY_ENTRIES:
                raise RuntimeError("QEMU did not provide a multi-entry PVH memory map")
            map_address = 0
            if mutation == "memory-map-cross-limit":
                # Keep the count intact and put only the last entry's two u32 fields beyond 4 GiB.
                map_address = PVH_BOOT_ADDRESS_LIMIT - count * PVH_MEMORY_ENTRY_BYTES + 8
            pointer_address = start_info + PVH_MEMORY_MAP_OFFSET
            replacement = struct.pack("<Q", map_address)
            if remote.command(f"M{pointer_address:x},{len(replacement):x}:{replacement.hex()}") != b"OK":
                raise RuntimeError(f"QEMU rejected the {mutation} mutation")
            details = {"memory_map_address": map_address, "memory_map_entries": count}
        elif mutation == "invalid-module":
            if not module_count or not module_list:
                raise RuntimeError("QEMU did not provide the expected PVH module descriptor")
            size_address = module_list + PVH_MODULE_SIZE_OFFSET
            encoded_size = remote.command(f"m{size_address:x},{PVH_MODULE_SIZE_BYTES:x}")
            try:
                original_size = int.from_bytes(bytes.fromhex(encoded_size.decode("ascii")), "little")
            except ValueError as error:
                raise RuntimeError(f"QEMU could not read the PVH module size: {encoded_size!r}") from error
            if not original_size:
                raise RuntimeError("QEMU unexpectedly supplied an empty PVH module")
            zero_size = bytes(PVH_MODULE_SIZE_BYTES).hex()
            if remote.command(f"M{size_address:x},{PVH_MODULE_SIZE_BYTES:x}:{zero_size}") != b"OK":
                raise RuntimeError("QEMU rejected the invalid-module mutation")
            details = {"module_size_before": original_size}
        elif mutation in (
            "reserved-overlap",
            "reserved-overflow",
            "reserved-initrd",
            "reserved-cross-limit",
            "ram-overlap",
            "entry-reserved",
            "ram-above-limit",
            "ram-cross-limit",
        ):
            map_address, count = struct.unpack_from("<QI", start, PVH_MEMORY_MAP_OFFSET)
            if not map_address or not 1 < count <= PVH_MAX_MEMORY_ENTRIES:
                raise RuntimeError("QEMU did not provide a usable PVH memory map")
            encoded_map = remote.command(f"m{map_address:x},{count * PVH_MEMORY_ENTRY_BYTES:x}")
            try:
                memory_map = bytes.fromhex(encoded_map.decode("ascii"))
            except ValueError as error:
                raise RuntimeError(f"QEMU could not read the PVH memory map: {encoded_map!r}") from error
            if len(memory_map) != count * PVH_MEMORY_ENTRY_BYTES:
                raise RuntimeError("QEMU returned truncated PVH memory map")
            entries = [
                struct.unpack_from("<QQII", memory_map, index * PVH_MEMORY_ENTRY_BYTES) for index in range(count)
            ]
            if mutation in ("reserved-overlap", "reserved-initrd", "reserved-cross-limit"):
                if not module_count or not module_list:
                    raise RuntimeError("QEMU did not provide the expected PVH module descriptor")
                module_bytes = PVH_MODULE_SIZE_OFFSET + PVH_MODULE_SIZE_BYTES
                encoded_module = remote.command(f"m{module_list:x},{module_bytes:x}")
                try:
                    module = bytes.fromhex(encoded_module.decode("ascii"))
                except ValueError as error:
                    raise RuntimeError(f"QEMU could not read the PVH module: {encoded_module!r}") from error
                if len(module) != module_bytes:
                    raise RuntimeError("QEMU returned a truncated PVH module")
                module_base, module_size = struct.unpack("<QQ", module)
                if not module_base or not module_size:
                    raise RuntimeError("QEMU supplied an empty PVH module")
            non_ram = [index for index, (_, _, kind, _) in enumerate(entries) if kind != PVH_RAM_TYPE]
            if mutation == "reserved-cross-limit":
                # Keep the low firmware reservations intact.
                non_ram = [i for i in non_ram if entries[i][0] >= module_base + module_size]
            if not non_ram:
                raise RuntimeError("QEMU did not provide a suitable non-RAM entry for the memory-map check")
            reserved = non_ram[0]
            entry_address = map_address + reserved * PVH_MEMORY_ENTRY_BYTES
            reserved_kind = entries[reserved][2]
            if mutation in ("reserved-overlap", "ram-overlap"):
                usable = [
                    (size, base)
                    for base, size, kind, _ in entries
                    if kind == PVH_RAM_TYPE
                    and base < PVH_BOOT_ADDRESS_LIMIT
                    and 0 < size <= PVH_BOOT_ADDRESS_LIMIT - base
                ]
                if not usable:
                    raise RuntimeError("QEMU did not provide RAM for the overlap check")
                size, base = max(usable)
                if mutation == "reserved-overlap":
                    # Leave the module outside this reservation so the failure
                    # remains attributable to the allocator's exclusion rule.
                    if not base < module_base < base + size:
                        raise RuntimeError("QEMU did not place the PVH module in the largest RAM bank")
                    size = module_base - base
                details = {
                    "ram_base": base,
                    "ram_size": size,
                    "reserved_entry": reserved,
                    "reserved_type": reserved_kind,
                }
                if mutation == "reserved-overlap":
                    details["module_base"] = module_base
            elif mutation == "reserved-overflow":
                base, size = PVH_OVERFLOW_BASE, PVH_OVERFLOW_BYTES
                details = {
                    "overflow_base": base,
                    "overflow_size": size,
                    "reserved_entry": reserved,
                    "reserved_type": reserved_kind,
                }
            elif mutation in ("reserved-initrd", "reserved-cross-limit"):
                base, size = module_base, module_size
                details = {
                    "module_base": base,
                    "module_size": size,
                    "reserved_entry": reserved,
                    "reserved_type": reserved_kind,
                }
                if mutation == "reserved-cross-limit":
                    # Clipping at 4 GiB must retain the overlap with the last initrd page.
                    module_end = module_base + module_size
                    base = (module_end - 1) & -X64_PAGE_BYTES
                    if not module_base < base < module_end <= PVH_BOOT_ADDRESS_LIMIT:
                        raise RuntimeError("Expected a multi-page PVH module below 4 GiB")
                    size = PVH_BOOT_ADDRESS_LIMIT + X64_PAGE_BYTES - base
                    details.update(reserved_base=base, reserved_size=size)
            elif mutation in ("ram-above-limit", "ram-cross-limit"):
                # Both end one byte beyond 4 GiB; only the second starts inside the identity map.
                below_limit = X64_PAGE_BYTES if mutation == "ram-cross-limit" else 0
                base, size = PVH_BOOT_ADDRESS_LIMIT - below_limit, below_limit + 1
                details = {"ram_base": base, "ram_size": size, "replaced_entry": reserved}
            else:
                base, size, _, _ = entries[reserved]
                details = {"reserved_entry": reserved, "reserved_bits": 1}
            replacement_type = PVH_RAM_TYPE if mutation.startswith("ram-") else reserved_kind
            replacement_reserved = 1 if mutation == "entry-reserved" else 0
            replacement = struct.pack("<QQII", base, size, replacement_type, replacement_reserved)
            if remote.command(f"M{entry_address:x},{len(replacement):x}:{replacement.hex()}") != b"OK":
                raise RuntimeError(f"QEMU rejected the {mutation} mutation")
        else:
            raise ValueError(f"unknown PVH mutation: {mutation}")
        if remote.command("D") != b"OK":
            raise RuntimeError("QEMU could not detach and resume the mutated guest")
        return details


def run_case(
    cfg: Artifacts,
    *,
    kernel: Path,
    initrd: Path | None,
    memory_mib: int,
    expected: bytes,
    positive: bool,
    qemu: str,
    output: Path,
    mutation: str | None = None,
    gdb_socket: Path | None = None,
) -> dict[str, Any]:
    output.mkdir()
    files = dict(cfg.files)
    files.update(kernel=kernel, initramfs=initrd)
    args = build_qemu_args(replace(cfg, files=files), smp=PVH_TEST_VCPUS, memory_mib=memory_mib, qemu=qemu)
    if mutation:
        if gdb_socket is None:
            raise ValueError("PVH mutation requires a GDB socket")
        args += ["-S", "-gdb", server_socket(gdb_socket)]
    marker = re.escape(expected)
    if expected.startswith(b"BOOT ERROR: "):
        # SeaBIOS can leave "Booting from ROM.." on the same line as the first kernel diagnostic.
        marker += rb"\r?\nError: Hardware init failed\r?\n"
    elif expected == MEMORY_SETUP_FAILED:
        # Both overlap cases fail in the allocator, immediately after successful MMU setup.
        marker = rb"(?:^|\n)  Phase 1 complete: kernel PGD initialized\r?\n" + marker + rb"\r?\n"
    serial = output / "serial.log"
    qemu_log = output / "qemu.log"
    started = time.monotonic()
    child: subprocess.Popen[bytes] | None = None
    evidence = b""
    observed = "timeout"
    mutation_error = None
    mutation_details = None
    try:
        with serial.open("wb") as out, qemu_log.open("wb") as err:
            child = subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=out, stderr=err)
            if mutation:
                try:
                    mutation_details = mutate_pvh_boot_info(kernel, gdb_socket, child, mutation)
                except (ConnectionError, OSError, RuntimeError, TimeoutError, ValueError) as error:
                    mutation_error = str(error)
                    observed = "mutation_error"
            while time.monotonic() - started < CASE_TIMEOUT_SECONDS:
                evidence = serial.read_bytes()
                if len(evidence) > MAX_SERIAL_BYTES:
                    observed = "serial_limit"
                    break
                if mutation_error is not None:
                    break
                if re.search(marker, evidence):
                    observed = "expected_marker"
                    break
                if child.poll() is not None:
                    observed = "unexpected_exit"
                    break
                time.sleep(POLL_INTERVAL_SECONDS)
    finally:
        if child is not None:
            stop(child)
        evidence = serial.read_bytes() if serial.exists() else evidence

    match = INITRD_RANGE.search(evidence)
    initrd_range = None
    if match:
        start, end, size = int(match[1], 16), int(match[2], 16), int(match[3])
        initrd_range = {"start": start, "end": end, "size": size}
    completed = BOOT_COMPLETED in evidence
    panicked = any(marker in evidence for marker in PANIC_MARKERS)
    passed = observed == "expected_marker" and (completed and not panicked if positive else not completed)
    result = {
        "status": "passed" if passed else "error",
        "observed": observed,
        "expected": expected.decode(),
        "positive": positive,
        "memory_mib": memory_mib,
        "initrd": str(initrd) if initrd else None,
        "initrd_range": initrd_range,
        "boot_completed": completed,
        "panicked": panicked,
        "mutation_error": mutation_error,
        "mutation_details": mutation_details,
        "elapsed_seconds": time.monotonic() - started,
        "qemu_args": args,
        "raw_exit": child.returncode if child else None,
    }
    (output / "results.json").write_text(json.dumps(result, indent=2) + "\n")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--qemu")
    parser.add_argument("--output", type=Path)
    options = parser.parse_args()

    cfg = Artifacts.load(options.manifest)
    if cfg.arch != "X64" or cfg.boot_protocol != "xen-pvh":
        parser.error("this acceptance check requires an X64 xen-pvh artifact manifest")
    qemu = resolve_qemu(cfg.arch, options.qemu)
    root = options.output or cfg.manifest.parent / "pvh-initrd" / str(time.time_ns())
    root = root.resolve()
    root.mkdir(parents=True, exist_ok=False)

    source_kernel = cfg.require("kernel")
    source_initrd = cfg.require("initramfs")
    source_hashes = {"kernel": sha256(source_kernel), "initramfs": sha256(source_initrd)}
    kernel = root / "moss.elf"
    base = root / "base.cpio"
    shutil.copy2(source_kernel, kernel)
    shutil.copy2(source_initrd, base)
    if sha256(kernel) != source_hashes["kernel"] or sha256(base) != source_hashes["initramfs"]:
        raise ValueError("boot artifacts changed while freezing PVH acceptance inputs")

    padded = root / "padded.cpio"
    padded.write_bytes(base.read_bytes() + bytes(INITRD_PADDING_BYTES))
    invalid = root / "invalid.cpio"
    bad_archive = bytearray(make_cpio_trailer())
    bad_archive[0] = ord("X")  # Corrupt the first byte of the fixed six-byte newc magic.
    invalid.write_bytes(bad_archive)
    no_init = root / "no-init.cpio"
    no_init.write_bytes(
        make_cpio_entry("fixture.txt", b"not an init executable", ino=FIXTURE_INODE) + make_cpio_trailer()
    )

    scenarios = (
        ("base-512", base, BASE_MEMORY_MIB, b"moss$ ", True, None),
        ("padded-512", padded, BASE_MEMORY_MIB, b"moss$ ", True, None),
        ("base-768", base, RELOCATED_MEMORY_MIB, b"moss$ ", True, None),
        ("missing-module", None, BASE_MEMORY_MIB, b"BOOT ERROR: PVH initrd module is required", False, None),
        ("invalid-module", base, BASE_MEMORY_MIB, b"BOOT ERROR: invalid PVH initrd module", False, "invalid-module"),
        (
            "reserved-overlap",
            base,
            BASE_MEMORY_MIB,
            MEMORY_SETUP_FAILED,
            False,
            "reserved-overlap",
        ),
        (
            "reserved-overflow",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH memory map entry",
            False,
            "reserved-overflow",
        ),
        (
            "reserved-initrd",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH initrd module",
            False,
            "reserved-initrd",
        ),
        (
            "reserved-cross-limit",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH initrd module",
            False,
            "reserved-cross-limit",
        ),
        (
            "ram-overlap",
            base,
            BASE_MEMORY_MIB,
            MEMORY_SETUP_FAILED,
            False,
            "ram-overlap",
        ),
        (
            "empty-memory-map",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH start info",
            False,
            "empty-memory-map",
        ),
        (
            "oversized-memory-map",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH start info",
            False,
            "oversized-memory-map",
        ),
        ("null-memory-map", base, BASE_MEMORY_MIB, b"BOOT ERROR: invalid PVH memory map", False, "null-memory-map"),
        (
            "memory-map-cross-limit",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH memory map",
            False,
            "memory-map-cross-limit",
        ),
        (
            "entry-reserved",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH memory map entry",
            False,
            "entry-reserved",
        ),
        (
            "ram-above-limit",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH RAM range",
            False,
            "ram-above-limit",
        ),
        (
            "ram-cross-limit",
            base,
            BASE_MEMORY_MIB,
            b"BOOT ERROR: invalid PVH RAM range",
            False,
            "ram-cross-limit",
        ),
        ("invalid-archive", invalid, BASE_MEMORY_MIB, b"Error: Invalid initramfs archive", False, None),
        ("missing-init", no_init, BASE_MEMORY_MIB, b"Error: Required init executable is missing", False, None),
    )
    results: dict[str, dict[str, Any]] = {}
    longest_name = max((name for name, *_, mutation in scenarios if mutation), key=len)
    with socket_directory(f"{longest_name}.sock") as socket_dir:
        for name, initrd, memory_mib, expected, positive, mutation in scenarios:
            result = run_case(
                cfg,
                kernel=kernel,
                initrd=initrd,
                memory_mib=memory_mib,
                expected=expected,
                positive=positive,
                qemu=qemu,
                output=root / name,
                mutation=mutation,
                gdb_socket=Path(socket_dir) / f"{name}.sock" if mutation else None,
            )
            results[name] = result
            print(f"{name}: {result['status']} ({result['observed']})", flush=True)

    base_512 = results["base-512"]["initrd_range"]
    padded_512 = results["padded-512"]["initrd_range"]
    base_768 = results["base-768"]["initrd_range"]
    range_checks = bool(base_512 and padded_512 and base_768)
    if range_checks:
        base_size = base.stat().st_size
        for item, expected_size in ((base_512, base_size), (padded_512, padded.stat().st_size), (base_768, base_size)):
            range_checks &= item["size"] == expected_size and item["end"] - item["start"] == expected_size
        range_checks &= base_512["start"] != padded_512["start"]
        range_checks &= base_512["start"] != base_768["start"]

    final_source_hashes = {"kernel": sha256(source_kernel), "initramfs": sha256(source_initrd)}
    frozen_hashes = {"kernel": sha256(kernel), "initramfs": sha256(base)}
    artifacts_unchanged = final_source_hashes == source_hashes and frozen_hashes == source_hashes
    report = {
        "schema_version": 1,
        "manifest": str(cfg.manifest),
        "qemu": qemu,
        "source_sha256": source_hashes,
        "final_source_sha256": final_source_hashes,
        "frozen_sha256": frozen_hashes,
        "artifacts_unchanged": artifacts_unchanged,
        "range_checks": range_checks,
        "cases": results,
    }
    (root / "results.json").write_text(json.dumps(report, indent=2) + "\n")
    passed = range_checks and artifacts_unchanged and all(result["status"] == "passed" for result in results.values())
    print(root / "results.json")
    return int(not passed)


if __name__ == "__main__":
    raise SystemExit(main())
