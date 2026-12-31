"""Exercise the production supervisor and its real interactive shell."""

import argparse
import hashlib
import json
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
from dataclasses import replace
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from qemu import build_qemu_args, resolve_dtb, resolve_qemu
from scripts.artifacts import Artifacts
from scripts.gen_initramfs import make_cpio_entry, make_cpio_trailer

# Match the aggregate limit in src/userspace/moss_file_protocol.h.
FILE_CONTENT_BUDGET_BYTES = 4096 * 4096
# Kernel diagnostics can interrupt a userspace serial write mid-marker. Strip
# complete diagnostic lines from matching, while serial.log retains raw bytes.
KERNEL_DIAGNOSTIC = re.compile(rb"\[[DIEW]\]\[\d+\.\d+\]\[[^\r\n]*\r?\n")
VALIDATION_MARKER = "moss-init-selftest"


def add_validation_marker(archive: bytes) -> bytes:
    """Enable init self-tests in the runner's copied production archive."""
    trailer = make_cpio_trailer()
    if not archive.endswith(trailer):
        raise ValueError("production initramfs lacks its expected newc trailer")
    # The kernel parser ignores inode numbers; generated files start at one,
    # so zero identifies this runner-only, empty regular read-only file.
    marker = make_cpio_entry(VALIDATION_MARKER, b"", ino=0, mode=0o100444)
    return archive[: -len(trailer)] + marker + trailer


def monitor_cpu_observed(trace: bytes) -> bool:
    """Require a numeric top row, not an echoed command or an empty header."""
    for line in trace.splitlines():
        fields = line.split()
        # PID PPID USER STAT VSZ %VSZ CPU %CPU COMMAND ARG; Moss top uses
        # the existing BusyBox decimal columns and the real busy probe argv.
        if len(fields) == 10 and fields[-1] == b"monitor-busy" and fields[0].isdigit() and fields[1].isdigit():
            try:
                if 0 < float(fields[7]) <= 100:
                    return True
            except ValueError:
                pass
    return False


def run(
    cfg: Artifacts,
    output: Path,
    timeout: float | None = None,
    *,
    gdb: str | None = None,
    registration_race: bool = False,
    machine: str | None = None,
    dtb: Path | None = None,
) -> dict:
    if timeout is None:
        # Controlled ARM GDB probes retain a 90 s barrier bound; concurrent
        # Debug GDB probes can exceed the ordinary 54 s production path.
        # With monitor checks, ARM64 Debug completed all 184 steps in 100.35 s
        # on a shared host; RISCV64 previously needed 124.67 s. Reuse its 180 s
        # budget for ordinary runs, including headroom and bounded failure.
        # Keep CMake's outer timeout above this bound for copies and cleanup.
        timeout = 90 if gdb else 180
    # The debugger barriers below use virt's Image load base and PL011 registers.
    if registration_race and not gdb:
        raise ValueError("registration race probe requires GDB")
    if gdb and (
        cfg.arch != "ARM64"
        or cfg.build["type"] != "Debug"
        or (machine and not machine.split(",")[0].startswith("virt"))
    ):
        raise ValueError("controlled first-read input requires ARM64 Debug on virt")
    dtb = resolve_dtb(cfg.arch, machine, dtb)
    output.mkdir(parents=True, exist_ok=False)
    files, hashes = dict(cfg.files), {"probe": hashlib.sha256(Path(__file__).read_bytes()).hexdigest()}
    source_hashes = {}
    sources = {key: cfg.require(key) for key in ("kernel", "initramfs") + (("debug_symbols",) if gdb else ())}
    if dtb is not None:
        sources["dtb"] = dtb
    for key, source in sources.items():
        before = hashlib.sha256(source.read_bytes()).hexdigest()
        target = output / f"{key}-{source.name}"
        shutil.copy2(source, target)
        if hashlib.sha256(target.read_bytes()).hexdigest() != before:
            raise ValueError("production artifact changed during copy")
        files[key], hashes[key], source_hashes[key] = target, before, before
    initramfs = files["initramfs"]
    initramfs.write_bytes(add_validation_marker(initramfs.read_bytes()))
    hashes["initramfs"] = hashlib.sha256(initramfs.read_bytes()).hexdigest()
    args = build_qemu_args(
        replace(cfg, files=files),
        qemu=resolve_qemu(cfg.arch),
        smp=4,
        machine=machine,
        dtb=files.get("dtb"),
    )
    console_listener = None
    if sys.platform == "win32" and "-chardev" in args:
        chardev = args.index("-chardev") + 1
        if args[chardev].startswith("stdio,id=char0,"):
            # QEMU's Windows stdio backend drops line terminators written
            # through an anonymous pipe.  A loopback chardev preserves the
            # serial byte stream and keeps the probe fully non-interactive.
            console_listener = socket.socket()
            console_listener.bind(("127.0.0.1", 0))
            console_listener.listen(1)
            console_listener.settimeout(5)
            port = console_listener.getsockname()[1]
            args[chardev] = f"socket,id=char0,host=127.0.0.1,port={port},mux=on"
    capture = output / "console-input.gdb"
    pause_marker = "MOSS_CONSOLE_REGISTRATION_PAUSED" if registration_race else "MOSS_CONSOLE_FIRST_READ_PAUSED"
    breakpoint = "break moss_validation_console_before_register" if registration_race else "rbreak console_read"
    if gdb:
        with socket.socket() as port:
            port.bind(("127.0.0.1", 0))
            address = f"127.0.0.1:{port.getsockname()[1]}"
        args += ["-S", "-gdb", f"tcp:{address}"]
        # The registration probe stops after the empty ring check, under the
        # event lock. Queue real UART input before resuming that same path.
        # The older first-read probe still covers input before lazy RX init.
        # Neither probe drains FIFO data or changes kernel state.
        capture.write_text(f"""set pagination off
set confirm off
symbol-file -readnever -o 0x40200000 {files["debug_symbols"]}
target remote {address}
{breakpoint}
continue
python
import gdb, time
print('{pause_marker}', flush=True)
deadline = time.monotonic() + {timeout!r}
while int(gdb.parse_and_eval('*(unsigned int*)0x9000018')) & 16:
    if time.monotonic() > deadline:
        raise gdb.GdbError('no UART input at first-read barrier')
    time.sleep(0.005)
print('MOSS_CONSOLE_INPUT_QUEUED', flush=True)
end
detach
quit
""")
    serial = output / "serial.log"
    result = dict(
        status="error",
        observed="timeout",
        arch=cfg.arch,
        build=cfg.build,
        sha256=hashes,
        source_sha256=source_hashes,
        qemu_args=args,
        input_timing=("registration_barrier" if registration_race else "first_read_barrier") if gdb else "prompt",
    )
    child, debugger, console, stage, pending = None, None, None, 0, b""
    service_pid = None
    namespace_pid = None
    pipe_pid = None
    console_pid = None
    process_pid = None
    old_child_started = False
    code_pid = None
    loader_pid = None
    bulk_data = b"0" * 300
    # One byte past a shared transfer page proves the file service retains
    # content across multiple positional calls.
    page_crossing_size = 4096 + 1
    page_crossing_data = b"0" * page_crossing_size
    canary = b"Z"
    echo_probe = b"echo MOSS_ECHO_RESTORED\n"
    # cat must drain both lines and reach EOF; the interactive parent must see the writer's failure.
    pipeline_probe = (
        b"/busybox.elf ash -c 'set -o pipefail && (echo one; echo two; exit 7) | /busybox.elf cat'; "
        b"echo MOSS_PIPE_STATUS=$?\n"
    )
    # Require native process observation, namespace lookup and direct file
    # capabilities alongside shell workflows and independent service recovery.
    steps = [
        (b"moss-init: supervisor ready", None),
        (b"moss-init: validation mode", None),
        (b"moss-init: code authority service started", None),
        (b"moss-init: file service started", None),
        (b"moss-init: namespace service started", None),
        (b"moss-init: loader service started", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        # This runner boots four vCPUs; exercise the installed ash applets and
        # managed fork path, not just the validation image's raw-PID runtime.
        (
            b"moss$ ",
            b'[ "$(nproc)" = 4 ] && [ "$(nproc --all)" = 4 ] && '
            b'[ "$(nproc --ignore=1)" = 3 ] && printf "MOSS_NPROC_OK\\n"\n',
        ),
        (b"\nMOSS_NPROC_OK\n", None),
        (
            b"moss$ ",
            b"free -b > /free-output && set -- $(cat /free-output | grep '^Mem:') && "
            b'[ "$2" -gt 0 ] && [ "$7" -eq "$4" ] && cat /free-output && '
            b'free -h && rm /free-output && printf "MOSS_FREE_OK\\n"\n',
        ),
        (b"\nMOSS_FREE_OK\n", None),
        (b"moss$ ", b"/moss-process.elf probe\n"),
        (b"\nMOSS_PROCESS_READY\n", None),
        (b"moss$ ", b"/moss-process.elf monitor-probe\n"),
        (b"\nMOSS_MONITOR_READY\n", None),
        (
            b"moss$ ",
            b"ps && ps -lw > /monitor-ps && cat /monitor-ps && "
            b"grep 'ash -i' /monitor-ps && rm /monitor-ps && echo MOSS_PS_READY\n",
        ),
        (b"\nMOSS_PS_READY\n", None),
        (b"moss$ ", b"/moss-process.elf monitor-top\n"),
        (b"Uptime:", None),
        (b"Uptime:", None),
        (b"\nMOSS_TOP_BATCH_READY\n", None),
        (b"moss$ ", b"top -d 1\n"),
        (b"Uptime:", b"q"),
        (b"moss$ ", b"top -n invalid > /monitor-invalid 2>&1; [ $? -ne 0 ] && echo MOSS_TOP_TERMINAL_READY\n"),
        (b"\nMOSS_TOP_TERMINAL_READY\n", None),
        (b"moss$ ", b"/moss-file.elf read /missing\n"),
        (b"\nMOSS_FILE_ERROR\n", None),
        (b"moss$ ", b"/moss-file.elf read /loader-probe\n"),
        (b"\nMOSS_FILE_ERROR\n", None),
        (b"moss$ ", b"/moss-file.elf write hijack /loader-probe\n"),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read /loader-probe\n"),
        (b"\nMOSS_FILE_READ=hijack\n", None),
        (b"moss$ ", b"/moss-file.elf write native\n"),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf size\n"),
        (b"\nMOSS_FILE_SIZE=6\n", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=native\n", None),
        (b"moss$ ", b"/moss-file.elf write separate /note\n"),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=separate\n", None),
        (b"moss$ ", b"/moss-file.elf read /../note\n"),
        (b"\nMOSS_FILE_READ=separate\n", None),
        # Root's parent is root, but a regular file cannot be traversed.
        (b"moss$ ", b"/moss-file.elf read /note/../scratch\n"),
        (b"\nMOSS_FILE_ERROR\n", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=native\n", None),
        (b"moss$ ", b"/busybox.elf ash -c 'printf \"MOSS_EXEC_READY\\n\"'\n"),
        (b"\nMOSS_EXEC_READY\n", None),
        (
            b"moss$ ",
            b"mkdir /shell-check && printf 'moss\\nskip\\nmoss\\n' > /shell-check/input && "
            b"cp /shell-check/input /shell-check/copy && mv /shell-check/copy /shell-check/result\n",
        ),
        # Managed ash polls redirected stdin before each byte. A zero timeout would only probe readiness.
        (b"moss$ ", b'read -t 2 poll_line < /shell-check/result && printf "MOSS_POLL_READ=%s\\n" "$poll_line"\n'),
        (b"\nMOSS_POLL_READ=moss\n", None),
        (
            b"moss$ ",
            b'read -s -n 1 -t 2 -p MOSS_READ_BYTE: byte && printf "MOSS_SILENT_READ=%s\\n" "$byte"\n',
        ),
        # Only the read prompt starts on a new line. Send the public byte without a terminator.
        (b"\nMOSS_READ_BYTE:", canary),
        (b"moss$ ", echo_probe),
        (
            b"moss$ ",
            b"count=$(cat /shell-check/result | grep moss | wc -l); "
            b'[ "$count" -eq 2 ] && [ "$(ls /shell-check | wc -l)" -eq 2 ] && '
            b"rm -rf /shell-check && [ ! -e /shell-check ] && printf 'MOSS_BUSYBOX_READY\\n'\n",
        ),
        (b"\nMOSS_BUSYBOX_READY\n", None),
        (b"moss$ ", b"sh -c 'printf \"MOSS_NESTED_SHELL\\n\"'\n"),
        (b"\nMOSS_NESTED_SHELL\n", None),
        (b"moss$ ", b"echo MOSS_PRODUCTION_READY\n"),
        (b"\nMOSS_PRODUCTION_READY\n", None),
        (b"moss$ ", b"sleep 1 &\n"),
        (b"moss$ ", b"exit\n"),
        (b"moss-init: restarting shell", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"sleep 2 && echo MOSS_SLEEP_READY\n"),
        (b"\nMOSS_SLEEP_READY\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate code\n"),
        (b"moss-init: code authority service died", None),
        (b"moss-init: code authority service started", None),
        (b"moss-init: loader service started", None),
        (b"moss-init: restarting shell", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=native\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate loader\n"),
        (b"moss-init: loader service died", None),
        (b"moss-init: loader service started", None),
        (b"moss-init: restarting shell", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=native\n", None),
        (b"moss$ ", b"/moss-process.elf crash-survivor &\n"),
        (b"MOSS_OLD_CHILD_STARTED", b"/moss-domain.elf arm process\n"),
        (b"moss-init: pending process call armed", b"/moss-domain.elf terminate process\n"),
        (b"moss-init: process service died", None),
        (b"moss-init: pending process call released", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"sleep 3\n"),
        (b"moss$ ", b"/moss-process.elf probe\n"),
        (b"\nMOSS_PROCESS_READY\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate namespace\n"),
        (b"moss-init: namespace service died", None),
        (b"moss-init: namespace service started", None),
        (b"moss-init: loader service started", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=native\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=separate\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate file\n"),
        (b"moss-init: file service died", None),
        (b"moss-init: file service started", None),
        (b"moss-init: namespace service started", None),
        (b"moss-init: loader service started", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_ERROR\n", None),
        (b"moss$ ", b"/moss-file.elf write \"$(printf '%0300d' 0)\"\n"),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=" + bulk_data + b"\n", None),
        (b"moss$ ", f"/moss-file.elf write \"$(printf '%0{page_crossing_size}d' 0)\" /note\n".encode()),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=" + page_crossing_data + b"\n", None),
        (b"moss$ ", b"/moss-file.elf write short /note\n"),
        (b"\nMOSS_FILE_WRITE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=short\n", None),
        (b"moss$ ", b"/moss-file.elf resize 7 /note\n"),
        (b"\nMOSS_FILE_RESIZE_OK\n", None),
        (b"moss$ ", b"/moss-file.elf size /note\n"),
        (b"\nMOSS_FILE_SIZE=7\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=short\0\0\n", None),
        # /scratch and the volatile private probes still own storage, so /note
        # cannot claim the whole budget. Boot-backed snapshots consume none.
        (b"moss$ ", f"/moss-file.elf resize {FILE_CONTENT_BUDGET_BYTES} /note\n".encode()),
        (b"\nMOSS_FILE_ERROR\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=short\0\0\n", None),
        (b"moss$ ", b"/moss-file.elf read\n"),
        (b"\nMOSS_FILE_READ=" + bulk_data + b"\n", None),
        (b"moss$ ", b"/moss-file.elf append A /note\n"),
        (b"\nMOSS_FILE_APPEND_OK\n", None),
        (b"moss$ ", b"/moss-file.elf append B /note\n"),
        (b"\nMOSS_FILE_APPEND_OK\n", None),
        (b"moss$ ", b"/moss-file.elf read /note\n"),
        (b"\nMOSS_FILE_READ=short\0\0AB\n", None),
        (b"moss$ ", b"/moss-file.elf size /note\n"),
        (b"\nMOSS_FILE_SIZE=9\n", None),
        (b"moss$ ", b"/moss-process.elf fd-probe\n"),
        (b"\nMOSS_FD_READY\n", None),
        (b"moss$ ", b"/moss-process.elf pipe-probe\n"),
        (b"\nMOSS_PIPE_READY\n", None),
        (b"moss$ ", b"/moss-process.elf fd-pipe-probe\n"),
        (b"\nMOSS_FD_PIPE_READY\n", None),
        (b"moss$ ", b"/moss-process.elf console-fd-probe\n"),
        (b"MOSS_CONSOLE_OBJECT_WRITE\n", None),
        (b"MOSS_CONSOLE_READY\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate pipe\n"),
        (b"moss-init: pipe service died", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-process.elf fd-pipe-probe\n"),
        (b"\nMOSS_FD_PIPE_READY\n", None),
        (b"moss$ ", b"/moss-domain.elf terminate console\n"),
        (b"moss-init: console service died", None),
        (b"moss-init: pipe service started", None),
        (b"moss-init: console service started", None),
        (b"moss-init: process service started", None),
        (b"moss-init: loader process bridge ready", None),
        (b"built-in shell (ash)", None),
        (b"moss$ ", b"/moss-process.elf console-fd-probe\n"),
        (b"MOSS_CONSOLE_OBJECT_WRITE\n", None),
        (b"MOSS_CONSOLE_READY\n", None),
    ]
    # Cross the historical 28th launch with a fresh external process and prompt each time.
    for cycle in range(1, 33):
        command = f"/busybox.elf ash -c 'echo hello-{cycle}' && echo reaped-{cycle}\n"
        steps.append((b"moss$ ", command.encode()))
        steps.append((f"\nhello-{cycle}\nreaped-{cycle}\n".encode(), None))
    # Ctrl-U discards "bad" before cat reads "ok". Neither EOF byte may appear.
    steps.extend(
        [
            (b"moss$ ", pipeline_probe),
            (b"moss$ ", b"printf 'MOSS_EOF_READY\\n'; /busybox.elf cat && printf '\\nMOSS_EOF_DONE\\n'\n"),
            (b"\nMOSS_EOF_READY\n", b"bad\x15ok\x04\x04"),
            (b"bad^U\nokok\nMOSS_EOF_DONE\n", None),
            (b"moss$ ", None),
        ]
    )
    started = time.monotonic()
    cancelled = False

    def request_cancel(_signum, _frame):
        nonlocal cancelled
        cancelled = True

    # Keep ownership of a just-started guest through cleanup and report publication.
    previous_term = signal.signal(signal.SIGTERM, request_cancel)
    previous_int = signal.signal(signal.SIGINT, request_cancel)
    try:
        with (
            serial.open("wb") as out,
            serial.open("rb") as incoming,
            (output / "qemu.log").open("wb") as err,
            (output / "gdb.log").open("wb") as debug_log,
        ):
            child = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=out, stderr=err)
            if console_listener and not cancelled:
                console = console_listener.accept()[0]
                console.setblocking(False)
            if gdb and not cancelled:
                debugger = subprocess.Popen(
                    [gdb, "-nx", "-batch", "-x", str(capture)], stdout=debug_log, stderr=subprocess.STDOUT
                )
            while not cancelled and time.monotonic() - started < timeout:
                try:
                    chunk = console.recv(2**20) if console else incoming.read(2**20)
                except (BlockingIOError, ConnectionResetError):
                    chunk = b""
                if console and chunk:
                    out.write(chunk)
                    out.flush()
                chunk = chunk.replace(b"\r", b"")
                pending += chunk
                if serial.stat().st_size > 32 * 2**20:
                    raise ValueError("production serial log exceeds 32 MiB")
                if any(marker in pending for marker in (b"[P]", b"KERNEL PANIC", b"KERNEL PAGE FAULT", b"@@MOSS")):
                    raise ValueError("production boot panicked or entered validation")
                if b"mlibc: fatal runtime error" in pending:
                    raise ValueError("production service hit a fatal runtime error")
                if b"MOSS_PROCESS_ERROR" in pending:
                    raise ValueError("production process probe failed")
                pending = KERNEL_DIAGNOSTIC.sub(b"", pending)
                old_child_started |= b"MOSS_OLD_CHILD_STARTED" in pending
                while not cancelled and stage < len(steps) and steps[stage][0] in pending:
                    if gdb and stage == 0 and pause_marker.encode() not in (output / "gdb.log").read_bytes():
                        break
                    marker, command = steps[stage]
                    if command == b"/moss-domain.elf terminate process\n" and not old_child_started:
                        break
                    before, _, after = pending.partition(marker)
                    if marker == b"moss$ ":
                        # A substring match would accept an echoed canary before the correct result.
                        previous = steps[stage - 1][1]
                        if previous == canary and before != b"MOSS_SILENT_READ=" + canary + b"\n":
                            raise ValueError("unexpected silent console read response")
                        if previous == echo_probe and before != echo_probe + b"MOSS_ECHO_RESTORED\n":
                            raise ValueError("console echo was not restored")
                        if previous == pipeline_probe and before != pipeline_probe + b"one\ntwo\nMOSS_PIPE_STATUS=7\n":
                            raise ValueError("unexpected pipeline output or exit status")
                    if marker in (
                        b"moss-init: file service started",
                        b"moss-init: namespace service started",
                        b"moss-init: pipe service started",
                        b"moss-init: console service started",
                        b"moss-init: process service started",
                        b"moss-init: code authority service started",
                        b"moss-init: loader service started",
                    ):
                        match = re.match(rb" pid=(\d+)\n", after)
                        if not match:
                            break
                        next_pid = int(match.group(1))
                        previous_pid = {
                            b"moss-init: file service started": service_pid,
                            b"moss-init: namespace service started": namespace_pid,
                            b"moss-init: pipe service started": pipe_pid,
                            b"moss-init: console service started": console_pid,
                            b"moss-init: process service started": process_pid,
                            b"moss-init: code authority service started": code_pid,
                            b"moss-init: loader service started": loader_pid,
                        }[marker]
                        if next_pid <= 1 or next_pid == previous_pid:
                            raise ValueError("service incarnation did not change")
                        if marker == b"moss-init: file service started":
                            service_pid = next_pid
                        elif marker == b"moss-init: namespace service started":
                            namespace_pid = next_pid
                        elif marker == b"moss-init: pipe service started":
                            pipe_pid = next_pid
                        elif marker == b"moss-init: console service started":
                            console_pid = next_pid
                        elif marker == b"moss-init: process service started":
                            process_pid = next_pid
                        elif marker == b"moss-init: loader service started":
                            loader_pid = next_pid
                        else:
                            code_pid = next_pid
                        after = after[match.end() :]
                    pending = after
                    if command:
                        if callable(command):
                            command = command(service_pid, namespace_pid)
                        if console:
                            console.sendall(command)
                        else:
                            child.stdin.write(command)
                            child.stdin.flush()
                    stage += 1
                if stage == len(steps) and (not debugger or debugger.poll() is not None):
                    trace = KERNEL_DIAGNOSTIC.sub(b"", serial.read_bytes().replace(b"\r", b""))
                    child_start_offset = trace.find(b"MOSS_OLD_CHILD_STARTED")
                    process_loss_offset = trace.find(b"moss-init: process service died")
                    if child_start_offset < 0 or process_loss_offset < child_start_offset:
                        raise ValueError("adopted managed grandchild was not live before process service loss")
                    # The old child can report while command dispatch is delayed.
                    # A report after the new service starts means scope drain failed.
                    recovery_offset = trace.find(b"moss-init: process service started", process_loss_offset)
                    if recovery_offset < 0:
                        raise ValueError("process service did not restart after scope drain")
                    if b"MOSS_OLD_CHILD_SURVIVED" in trace[recovery_offset:]:
                        raise ValueError("old managed child survived process service loss")
                    # ash's fixed profile has no arithmetic expansion. Check
                    # byte accounting here, using the real captured free output.
                    free_row = re.search(rb"^Mem:\s+(\d+)\s+(\d+)\s+(\d+)\s+", trace, re.MULTILINE)
                    if not free_row or int(free_row[1]) != int(free_row[2]) + int(free_row[3]):
                        raise ValueError("free memory accounting does not balance")
                    if not monitor_cpu_observed(trace):
                        raise ValueError("top did not report CPU usage for the busy process")
                    result.update(status="passed", observed="code_loader_process_namespace_and_file_services_recovered")
                    break
                if child.poll() is not None:
                    result["observed"] = "unexpected_exit"
                    break
                time.sleep(0.02)
    except (OSError, ValueError) as error:
        result["observed"] = str(error)
    except KeyboardInterrupt:
        result["observed"] = "cancelled"
    finally:
        try:
            if child:
                if child.poll() is None:
                    child.terminate()
                    try:
                        child.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        child.kill()
                        child.wait()
                child.stdin.close()
                result["raw_exit"] = child.returncode
            if console:
                console.close()
            if console_listener:
                console_listener.close()
            if debugger:
                if debugger.poll() is None:
                    debugger.terminate()
                    try:
                        debugger.wait(timeout=2)
                    except subprocess.TimeoutExpired:
                        debugger.kill()
                        debugger.wait()
                result["gdb_exit"] = debugger.returncode
                if debugger.returncode != 0 or b"MOSS_CONSOLE_INPUT_QUEUED" not in (output / "gdb.log").read_bytes():
                    barrier = "registration input barrier" if registration_race else "first-read input barrier"
                    result.update(status="error", observed=f"{barrier} not verified")
            evidence = serial.read_bytes() if serial.exists() else b""
            if any(marker in evidence for marker in (b"[P]", b"KERNEL PANIC", b"KERNEL PAGE FAULT", b"@@MOSS")):
                result.update(status="error", observed="production boot panicked or entered validation")
            if b"mlibc: fatal runtime error" in evidence:
                result.update(status="error", observed="production service hit a fatal runtime error")
            if b"MOSS_PROCESS_ERROR" in evidence:
                result.update(status="error", observed="production process probe failed")
            if cancelled:
                result["cancelled"] = True
                if result["status"] == "passed" or result["observed"] == "timeout":
                    result.update(status="error", observed="cancelled")
            result.update(elapsed_seconds=time.monotonic() - started, completed_steps=stage)
            (output / "results.json").write_text(json.dumps(result, indent=2) + "\n")
        finally:
            signal.signal(signal.SIGINT, previous_int)
            signal.signal(signal.SIGTERM, previous_term)
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, required=True)
    parser.add_argument("--gdb", help="ARM64 Debug: inject input at a controlled console read boundary")
    parser.add_argument(
        "--registration-race",
        action="store_true",
        help="Inject RX after the empty check and before waiter registration",
    )
    parser.add_argument("--machine", help="QEMU machine (defaults to the architecture's normal machine)")
    parser.add_argument("--dtb", type=Path, help="Override the machine's device tree")
    options = parser.parse_args()
    cfg = Artifacts.load(options.manifest)
    root = cfg.manifest.parent / "production-boot"
    root.mkdir(exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="run-", dir=root)) / "guest"
    result = run(
        cfg,
        directory,
        gdb=options.gdb,
        registration_race=options.registration_race,
        machine=options.machine,
        dtb=options.dtb,
    )
    print(f"{cfg.arch}: {result['status']} ({result['observed']})\n{directory / 'results.json'}")
    return int(result["status"] != "passed")


if __name__ == "__main__":
    raise SystemExit(main())
