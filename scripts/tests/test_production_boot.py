import hashlib
import json
import signal
import subprocess
import sys
import time
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import Mock

import pytest

from scripts import check_production_boot as boot
from scripts.artifacts import Artifacts
from scripts.gen_initramfs import make_cpio_entry, make_cpio_trailer


def _interrupted_boot():
    directory, phase = Path(sys.argv[1]), sys.argv[2]
    files = {key: directory / key for key in ("kernel", "initramfs")}
    files["kernel"].write_bytes(b"image")
    files["initramfs"].write_bytes(make_cpio_entry("init.elf", b"ELF", ino=1) + make_cpio_trailer())
    cfg = Artifacts(directory / "manifest.json", "RISCV64", "linux-image", {"type": "Release"}, files)
    guest = Mock(returncode=-signal.SIGTERM)
    guest.poll.return_value = None

    def launch(_args, *, stdout, **_kwargs):
        if phase == "launch":
            signal.raise_signal(signal.SIGTERM)
        if phase == "wait":
            stdout.write(b"MOSS_PROCESS_ERROR\n")
            stdout.flush()
        return guest

    def wait(timeout):
        signal.raise_signal(signal.SIGTERM)
        signal.raise_signal(signal.SIGINT)

    guest.wait.side_effect = wait
    boot.resolve_qemu = lambda _: "unused"
    boot.build_qemu_args = lambda *_a, **_kw: ["unused"]
    boot.subprocess = Mock(Popen=launch, PIPE=subprocess.PIPE, TimeoutExpired=subprocess.TimeoutExpired)
    boot.time = SimpleNamespace(monotonic=time.monotonic, sleep=lambda _: signal.raise_signal(signal.SIGTERM))
    signals = (signal.SIGINT, signal.SIGTERM)
    previous = [signal.getsignal(sig) for sig in signals]
    result = boot.run(cfg, directory / "guest", timeout=2)
    assert previous == [signal.getsignal(sig) for sig in signals]
    guest.terminate.assert_called_once()
    guest.wait.assert_called_once()
    assert result == json.loads((directory / "guest/results.json").read_text())


@pytest.mark.skipif(sys.platform == "win32", reason="POSIX signal delivery")
@pytest.mark.parametrize("phase", ["launch", "poll", "wait"])
def test_production_cancellation_keeps_report_and_reaps_guest(tmp_path, phase):
    # Exercise real signals only in a disposable runner.
    script = "from scripts.tests.test_production_boot import _interrupted_boot; _interrupted_boot()"
    subprocess.run([sys.executable, "-c", script, str(tmp_path), phase], check=True, timeout=10)
    report = json.loads((tmp_path / "guest/results.json").read_text())
    assert report["cancelled"] and report["status"] == "error" and report["raw_exit"] == -signal.SIGTERM
    assert report["observed"] == ("production process probe failed" if phase == "wait" else "cancelled")
    assert report["completed_steps"] == 0


def test_validation_marker_is_added_only_to_copy():
    trailer = make_cpio_trailer()
    source = make_cpio_entry("init.elf", trailer, ino=1) + trailer
    marker = make_cpio_entry(boot.VALIDATION_MARKER, b"", ino=0, mode=0o100444)

    assert boot.add_validation_marker(source) == source[: -len(trailer)] + marker + trailer
    assert source.endswith(trailer)
    with pytest.raises(ValueError, match="lacks its expected newc trailer"):
        boot.add_validation_marker(source[:-1])


@pytest.mark.parametrize(
    "mode",
    [
        "complete",
        "slow_riscv_debug",
        "slow_arm_debug",
        "interleaved_kernel_log",
        "missing_validation_mode",
        "missing_bridge",
        "legacy_shell",
        "poll_read_wrong_value",
        "silent_read_echoed",
        "echo_not_restored",
        "applets_failed",
        "echo_only",
        "missing_hello_28",
        "missing_prompt_29",
        "truncated_pipeline",
        "masked_pipeline_failure",
        "echoed_eof",
        "discarded_input_leaked",
        "literal_kill",
        "exit",
        "late_panic",
        "sleep_runtime_failure",
        "old_child_reported_before_loss",
        "old_child_survived",
        "pending_call_not_released",
        "process_probe_failed",
        "gdb_complete",
        "gdb_unverified",
        "gdb_failure",
    ],
)
def test_production_probe_requires_exec_and_subsequent_shell_output(tmp_path, monkeypatch, mode, python_command):
    if mode == "late_panic" and sys.platform == "win32":
        pytest.skip("Windows TerminateProcess cannot deliver the fixture's POSIX SIGTERM handler")
    files = {name: tmp_path / name for name in ("kernel", "initramfs", "debug_symbols")}
    for path in files.values():
        path.write_bytes(b"image")
    files["initramfs"].write_bytes(make_cpio_entry("init.elf", b"ELF", ino=1) + make_cpio_trailer())
    arch = "RISCV64" if mode == "slow_riscv_debug" else "ARM64"
    cfg = Artifacts(tmp_path / "manifest.json", arch, "linux-image", {"type": "Debug"}, files)
    script = "import signal, sys, time\n"
    file_service_start = "moss-init: file service started pid=42"
    if mode == "interleaved_kernel_log":
        # Reproduce the RV64 Debug serial log interrupting this marker after "mo".
        file_service_start = (
            "mo[D][0.792][process-scheduler.cppm:1819(@cpu_startup_entry)] task running\\n"
            "ss-init: file service started pid=42"
        )
    script += (
        "print('moss-init: supervisor ready\\n"
        + ("" if mode == "missing_validation_mode" else "moss-init: validation mode\\n")
        + "moss-init: code authority service started pid=41\\n"
        + file_service_start
        + "\\nmoss-init: namespace service started pid=43\\n"
        "moss-init: loader service started pid=44\\n"
        "moss-init: pipe service started pid=45\\n"
        "moss-init: console service started pid=46\\n"
        "moss-init: process service started pid=47"
        + ("" if mode == "missing_bridge" else "\\nmoss-init: loader process bridge ready")
        + "', flush=True)\n"
    )
    if mode != "legacy_shell":
        script += "print('BusyBox built-in shell (ash)', flush=True)\n"
    script += r"""
print('moss$ ', end='', flush=True)
assert input().startswith('[ "$(nproc)" = 4 ]')
print('\nMOSS_NPROC_OK\nmoss$ ', end='', flush=True)
assert input().startswith('free -b > /free-output && ')
print('\nMem: 1000 400 600 0 0 600\nMOSS_FREE_OK\nmoss$ ', end='', flush=True)
assert input() == '/moss-process.elf probe'
print('\nMOSS_PROCESS_READY\nmoss$ ', end='', flush=True)
assert input() == '/moss-process.elf monitor-probe'
print('\nMOSS_MONITOR_READY\nmoss$ ', end='', flush=True)
assert input() == ("ps && ps -lw > /monitor-ps && cat /monitor-ps && "
                   "grep 'ash -i' /monitor-ps && rm /monitor-ps && echo MOSS_PS_READY")
print('  PID PPID USER STAT VSZ COMMAND\n 2 1 root S 1000 ash -i\nMOSS_PS_READY\nmoss$ ', end='', flush=True)
assert input() == '/moss-process.elf monitor-top'
print('Uptime: 1s\n 3 2 root R 1000 1.0 0 10.0 /moss-process.elf monitor-busy\n'
      'Uptime: 2s\nMOSS_TOP_BATCH_READY\nmoss$ ', end='', flush=True)
assert input() == 'top -d 1'
print('Uptime: 3s', flush=True)
assert sys.stdin.read(1) == 'q'
print('moss$ ', end='', flush=True)
assert input() == 'top -n invalid > /monitor-invalid 2>&1; [ $? -ne 0 ] && echo MOSS_TOP_TERMINAL_READY'
print('\nMOSS_TOP_TERMINAL_READY\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /missing'
print('\nMOSS_FILE_ERROR\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /loader-probe'
print('\nMOSS_FILE_ERROR\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf write hijack /loader-probe'
print('\nMOSS_FILE_WRITE_OK\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /loader-probe'
print('\nMOSS_FILE_READ=hijack\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf write native'
print('\nMOSS_FILE_WRITE_OK\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf size'
print('\nMOSS_FILE_SIZE=6\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read'
print('\nMOSS_FILE_READ=native\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf write separate /note'
print('\nMOSS_FILE_WRITE_OK\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /note'
print('\nMOSS_FILE_READ=separate\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /../note'
print('\nMOSS_FILE_READ=separate\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read /note/../scratch'
print('\nMOSS_FILE_ERROR\nmoss$ ', end='', flush=True)
assert input() == '/moss-file.elf read'
print('\nMOSS_FILE_READ=native\nmoss$ ', end='', flush=True)
assert input() == '/busybox.elf ash -c \'printf "MOSS_EXEC_READY\\n"\''
print('\nMOSS_EXEC_READY\nmoss$ ', end='', flush=True)
assert input().startswith('mkdir /shell-check && ')
print('moss$ ', end='', flush=True)
assert input() == 'read -t 2 poll_line < /shell-check/result && printf "MOSS_POLL_READ=%s\\n" "$poll_line"'
"""
    poll_line = "moss-extra" if mode == "poll_read_wrong_value" else "moss"
    script += rf"""
print('\nMOSS_POLL_READ={poll_line}\nmoss$ ', end='', flush=True)
command = input()
assert command == 'read -s -n 1 -t 2 -p MOSS_READ_BYTE: byte && printf "MOSS_SILENT_READ=%s\\n" "$byte"'
print(command + '\nMOSS_READ_BYTE:', end='', flush=True)
assert sys.stdin.read(1) == 'Z'
if {mode == "silent_read_echoed"}:
    print('Z', end='')
print('MOSS_SILENT_READ=Z\nmoss$ ', end='', flush=True)
command = input()
assert command == 'echo MOSS_ECHO_RESTORED'
if {mode != "echo_not_restored"}:
    print(command)
print('MOSS_ECHO_RESTORED\nmoss$ ', end='', flush=True)
assert input().startswith('count=$(cat /shell-check/result | grep moss | wc -l); ')
"""
    if mode == "applets_failed":
        script += "print('cat: not found\\nmoss$ ', end='', flush=True)\ntime.sleep(30)\n"
    script += r"""
print('\nMOSS_BUSYBOX_READY\nmoss$ ', end='', flush=True)
assert input().startswith("sh -c ")
print('\nMOSS_NESTED_SHELL\nmoss$ ', end='', flush=True)
assert input() == 'echo MOSS_PRODUCTION_READY'
"""
    if mode == "late_panic":
        script += "signal.signal(signal.SIGTERM, lambda *_: (print('[P] late panic', flush=True), sys.exit(1)))\n"
    if mode == "echo_only":
        script += "print('echo MOSS_PRODUCTION_READY\\nmoss$ ', end='', flush=True)\n"
    elif mode != "exit":
        script += "print('\\nMOSS_PRODUCTION_READY\\nmoss$ ', end='', flush=True)\n"
    if mode != "exit":
        script += "assert input() == 'sleep 1 &'\n"
        if mode == "sleep_runtime_failure":
            script += "print('mlibc: fatal runtime error', flush=True)\n"
        script += "print('moss$ ', end='', flush=True)\n"
        script += "assert input() == 'exit'\n"
        script += "print('moss-init: restarting shell\\nBusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == 'sleep 2 && echo MOSS_SLEEP_READY'\n"
        script += "print('\\nMOSS_SLEEP_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate code'\n"
        script += (
            "print('moss-init: code authority service died\\n"
            "moss-init: code authority service started pid=48\\n"
            "moss-init: loader service started pid=49\\n"
            "moss-init: restarting shell\\nBusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        )
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=native\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate loader'\n"
        script += (
            "print('moss-init: loader service died\\n"
            "moss-init: loader service started pid=50\\n"
            "moss-init: restarting shell\\nBusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        )
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=native\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf crash-survivor &'\n"
        script += "print('MOSS_OLD_CHILD_STARTED\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf arm process'\n"
        script += "print('moss-init: pending process call armed\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate process'\n"
        script += (
            "print('"
            + ("MOSS_OLD_CHILD_SURVIVED\\n" if mode == "old_child_reported_before_loss" else "")
            + "moss-init: process service died\\n"
            + ("" if mode == "pending_call_not_released" else "moss-init: pending process call released\\n")
            + "moss-init: pipe service started pid=51\\n"
            "moss-init: console service started pid=52\\n"
            "moss-init: process service started pid=53\\n"
            "moss-init: loader process bridge ready', flush=True)\n"
        )
        script += "print('BusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == 'sleep 3'\n"
        if mode == "old_child_survived":
            script += "print('MOSS_OLD_CHILD_SURVIVED', flush=True)\n"
        script += "print('moss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf probe'\n"
        if mode == "process_probe_failed":
            script += "print('\\nMOSS_PROCESS_ERROR\\nmoss$ ', end='', flush=True)\ntime.sleep(30)\n"
        else:
            script += "print('\\nMOSS_PROCESS_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate namespace'\n"
        script += (
            "print('moss-init: namespace service died\\nmoss-init: namespace service started pid=54\\n"
            "moss-init: loader service started pid=55\\n"
            "moss-init: pipe service started pid=56\\nmoss-init: console service started pid=57\\n"
            "moss-init: process service started pid=58\\n"
            "moss-init: loader process bridge ready', flush=True)\n"
        )
        script += "print('BusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=native\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=separate\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate file'\n"
        script += (
            "print('moss-init: file service died\\nmoss-init: file service started pid=59\\n"
            "moss-init: namespace service started pid=60\\n"
            "moss-init: loader service started pid=61\\n"
            "moss-init: pipe service started pid=62\\nmoss-init: console service started pid=63\\n"
            "moss-init: process service started pid=64\\n"
            "moss-init: loader process bridge ready', flush=True)\n"
        )
        script += "print('BusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_ERROR\\nmoss$ ', end='', flush=True)\n"
        script += 'assert input() == "/moss-file.elf write \\"$(printf \'%0300d\' 0)\\""\n'
        script += "print('\\nMOSS_FILE_WRITE_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=' + '0' * 300 + '\\nmoss$ ', end='', flush=True)\n"
        script += 'assert input() == "/moss-file.elf write \\"$(printf \'%04097d\' 0)\\" /note"\n'
        script += "print('\\nMOSS_FILE_WRITE_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=' + '0' * 4097 + '\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf write short /note'\n"
        script += "print('\\nMOSS_FILE_WRITE_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=short\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf resize 7 /note'\n"
        script += "print('\\nMOSS_FILE_RESIZE_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf size /note'\n"
        script += "print('\\nMOSS_FILE_SIZE=7\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=short\\0\\0\\nmoss$ ', end='', flush=True)\n"
        script += f"assert input() == '/moss-file.elf resize {boot.FILE_CONTENT_BUDGET_BYTES} /note'\n"
        script += "print('\\nMOSS_FILE_ERROR\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=short\\0\\0\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read'\n"
        script += "print('\\nMOSS_FILE_READ=' + '0' * 300 + '\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf append A /note'\n"
        script += "print('\\nMOSS_FILE_APPEND_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf append B /note'\n"
        script += "print('\\nMOSS_FILE_APPEND_OK\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf read /note'\n"
        script += "print('\\nMOSS_FILE_READ=short\\0\\0AB\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-file.elf size /note'\n"
        script += "print('\\nMOSS_FILE_SIZE=9\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf fd-probe'\n"
        script += "print('\\nMOSS_FD_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf pipe-probe'\n"
        script += "print('\\nMOSS_PIPE_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf fd-pipe-probe'\n"
        script += "print('\\nMOSS_FD_PIPE_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-process.elf console-fd-probe'\n"
        script += "print('MOSS_CONSOLE_OBJECT_WRITE\\n\\nMOSS_CONSOLE_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate pipe'\n"
        script += (
            "print('moss-init: pipe service died\\nmoss-init: pipe service started pid=65\\n"
            "moss-init: console service started pid=66\\n"
            "moss-init: process service started pid=67\\n"
            "moss-init: loader process bridge ready\\nBusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        )
        script += "assert input() == '/moss-process.elf fd-pipe-probe'\n"
        script += "print('\\nMOSS_FD_PIPE_READY\\nmoss$ ', end='', flush=True)\n"
        script += "assert input() == '/moss-domain.elf terminate console'\n"
        script += (
            "print('moss-init: console service died\\nmoss-init: pipe service started pid=68\\n"
            "moss-init: console service started pid=69\\n"
            "moss-init: process service started pid=70\\n"
            "moss-init: loader process bridge ready\\nBusyBox built-in shell (ash)\\nmoss$ ', end='', flush=True)\n"
        )
        script += "assert input() == '/moss-process.elf console-fd-probe'\n"
        script += "print('MOSS_CONSOLE_OBJECT_WRITE\\n\\nMOSS_CONSOLE_READY\\nmoss$ ', end='', flush=True)\n"
        script += rf"""
for cycle in range(1, 33):
    command = input()
    assert command == f"/busybox.elf ash -c 'echo hello-{{cycle}}' && echo reaped-{{cycle}}"
    print(command)
    if {mode != "missing_hello_28"} or cycle != 28:
        print(f'hello-{{cycle}}')
    print(f'reaped-{{cycle}}', flush=True)
    if {mode == "missing_prompt_29"} and cycle == 28:
        time.sleep(30)
    print('moss$ ', end='', flush=True)
command = input()
assert command == ("/busybox.elf ash -c 'set -o pipefail && (echo one; echo two; exit 7) | /busybox.elf cat'; "
                   "echo MOSS_PIPE_STATUS=$?")
print(command)
print('one')
if {mode != "truncated_pipeline"}:
    print('two')
print('MOSS_PIPE_STATUS={0 if mode == "masked_pipeline_failure" else 7}\nmoss$ ', end='', flush=True)
assert input() == r"printf 'MOSS_EOF_READY\n'; /busybox.elf cat && printf '\nMOSS_EOF_DONE\n'"
print('\nMOSS_EOF_READY', flush=True)
assert sys.stdin.read(8) == 'bad\x15ok\x04\x04'
print('bad\x15' if {mode == "literal_kill"} else 'bad^U')
if {mode == "discarded_input_leaked"}:
    print('okbadok')
else:
    print('ok\x04ok' if {mode == "echoed_eof"} else 'okok')
print('MOSS_EOF_DONE\nmoss$ ', end='', flush=True)
"""
        script += "time.sleep(30)\n"
    monkeypatch.setattr(boot, "resolve_qemu", lambda _: "unused")
    monkeypatch.setattr(boot, "build_qemu_args", lambda *_a, **_kw: python_command(script))
    popen = boot.subprocess.Popen

    def launch(args, **kwargs):
        if args[0] == "fake-gdb":
            probe = "print('MOSS_CONSOLE_FIRST_READ_PAUSED', flush=True)\n"
            if mode != "gdb_unverified":
                probe += "print('MOSS_CONSOLE_INPUT_QUEUED', flush=True)\n"
            probe += f"raise SystemExit({int(mode == 'gdb_failure')})\n"
            args = [sys.executable, "-c", probe]
        return popen(args, **kwargs)

    monkeypatch.setattr(boot.subprocess, "Popen", launch)
    if mode in ("slow_riscv_debug", "slow_arm_debug"):

        def slow_clock():
            serial = tmp_path / "run" / "serial.log"
            # Simulate 100 s elapsed while the guest is still recovering services:
            # this exceeds the old 90 s bound without delaying the test itself.
            slow = serial.exists() and b"moss-init: process service died" in serial.read_bytes()
            return time.monotonic() + (100 if slow else 0)

        monkeypatch.setattr(boot, "time", SimpleNamespace(monotonic=slow_clock, sleep=time.sleep))
    started = boot.time.monotonic()
    result = boot.run(
        cfg,
        tmp_path / "run",
        timeout=None if mode in ("slow_riscv_debug", "slow_arm_debug") else 4,
        gdb="fake-gdb" if mode.startswith("gdb_") else None,
    )
    assert 0 <= result["elapsed_seconds"] <= boot.time.monotonic() - started
    assert result["status"] == (
        "passed"
        if mode
        in (
            "complete",
            "slow_riscv_debug",
            "slow_arm_debug",
            "interleaved_kernel_log",
            "old_child_reported_before_loss",
            "gdb_complete",
        )
        else "error"
    )
    source = files["initramfs"].read_bytes()
    runtime = (tmp_path / "run" / "initramfs-initramfs").read_bytes()
    assert result["source_sha256"]["initramfs"] == hashlib.sha256(source).hexdigest()
    assert result["sha256"]["initramfs"] == hashlib.sha256(runtime).hexdigest()
    assert runtime == boot.add_validation_marker(source)
    if mode == "interleaved_kernel_log":
        assert result["completed_steps"] == 257
        assert b"mo[D][0.792]" in (tmp_path / "run" / "serial.log").read_bytes()
    assert result["raw_exit"] is not None
    # Partial fake shells stop at their first missing marker; prompts and
    # command outputs each count as one completed probe step.
    if mode == "echo_only":
        assert result["completed_steps"] == 66
    if mode in ("truncated_pipeline", "masked_pipeline_failure"):
        assert result["observed"] == "unexpected pipeline output or exit status"
        assert result["completed_steps"] == 253
    if mode in ("echoed_eof", "discarded_input_leaked", "literal_kill"):
        assert result["completed_steps"] == 255
    if mode == "missing_hello_28":
        assert result["completed_steps"] == 243
    if mode == "missing_prompt_29":
        assert result["completed_steps"] == 244
    if mode == "legacy_shell":
        assert result["completed_steps"] == 10
    if mode == "missing_bridge":
        assert result["completed_steps"] == 9
    if mode == "missing_validation_mode":
        assert result["completed_steps"] == 1
    if mode == "poll_read_wrong_value":
        assert result["observed"] == "timeout"
        assert result["completed_steps"] == 57
    if mode == "silent_read_echoed":
        assert result["observed"] == "unexpected silent console read response"
        assert result["completed_steps"] == 60
    if mode == "echo_not_restored":
        assert result["observed"] == "console echo was not restored"
        assert result["completed_steps"] == 61
    if mode == "applets_failed":
        assert result["completed_steps"] == 62
    if mode == "late_panic":
        assert "panicked" in result["observed"]
    if mode == "sleep_runtime_failure":
        assert "fatal runtime error" in result["observed"]
    if mode == "process_probe_failed":
        assert result["observed"] == "production process probe failed"
        assert result["elapsed_seconds"] < 4
    if mode == "old_child_survived":
        assert result["observed"] == "old managed child survived process service loss"
    if mode in ("gdb_unverified", "gdb_failure"):
        assert result["observed"] == "first-read input barrier not verified"


@pytest.mark.parametrize(
    "cpu, expected", [("0.0", False), ("0.1", True), ("100.0", True), ("101.0", False), ("oops", False)]
)
def test_monitor_requires_real_busy_cpu_row(cpu, expected):
    row = f" 3 2 root R 1000 1.0 0 {cpu} /moss-process.elf monitor-busy\n".encode()
    assert boot.monitor_cpu_observed(row) is expected
    assert not boot.monitor_cpu_observed(b"/moss-process.elf monitor-busy & top -b -n 2 -d 1\nUptime: 1s\n")
