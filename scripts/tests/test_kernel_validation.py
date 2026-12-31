"""Host-tool tests only; real kernel acceptance is run separately in QEMU."""

import copy
import json
import signal
import subprocess
import sys
import xml.etree.ElementTree as ET
from contextlib import nullcontext
from pathlib import Path
from unittest.mock import Mock

import pytest
from typer.testing import CliRunner

from scripts import kernel_validation as kv
from scripts.artifacts import BOOT_PROTOCOLS, Artifacts

LIFECYCLE_RESOURCES = dict(
    heap_bytes=4096,
    free_pages=100000,
    processes=1,
    threads=1,
    descriptors=3,
    file_refs=3,
    user_pages=8,
    stack_pages=2,
    vfs_inodes=30,
    vfs_dentries=30,
    vfs_files=3,
)


def event(workload, event_type, **fields):
    return dict(v=1, event=event_type, workload=workload, **fields)


def emit(state, event_type, **fields):
    state.accept(b"@@MOSS " + json.dumps(event(state.workload, event_type, **fields)).encode())


def ready(workload="mm", warmup=1, samples=2, stability=False, lifecycle_cycles=None):
    state = kv.Protocol(workload, 4, 2048, warmup, samples, stability, lifecycle_cycles)
    emit(state, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000)
    for name in kv.CATALOG[workload]:
        emit(state, "catalog", case=name)
    emit(state, "worker", cpu=0, affinity=1)
    return state


def finish(state, failed=False):
    for name in state.expected:
        emit(state, "case_start", case=name)
        emit(state, "case_end", case=name, passed=1, failed=int(failed))
        if failed:
            break
    emit(state, "end", completed=len(state.cases), selected=len(state.expected), failed=int(failed))


def benchmark_report():
    state = ready("bench.allocate")
    emit(state, "case_start", case=state.workload)
    emit(state, "clock", source="cntfrq_el0", frequency=1000000, uncertainty_ppm=0)
    for i in range(3):
        emit(state, "batch", index=i, ticks=100 + i, operations=4, warmup=int(i == 0), cpu=0, overhead_ticks=1)
    emit(state, "case_end", case=state.workload, passed=0, failed=0)
    emit(state, "end", completed=1, selected=1, failed=0)
    return {
        "schema_version": 2,
        "finalized": True,
        "requested": [state.workload],
        "not_run": [],
        "comparison_environment": {"arch": "ARM64", "settings": dict(cpus=4, memory_mib=2048, warmup=1, samples=2)},
        "provenance": {"revision": "old"},
        "guests": [
            dict(
                workload=state.workload,
                version=1,
                status="passed",
                observed="pass",
                expected="pass",
                ready=state.ready,
                worker=state.worker,
                clock=state.clock,
                calibration=[],
                batches=state.batches,
                cases=state.cases,
                completion=state.end,
                raw_exit=0,
                termination="protocol_end",
                parameters={},
            )
        ],
    }


def test_required_performance_catalog_covers_all_core_paths():
    assert set(kv.BENCHMARKS) == {
        f"bench.{name}"
        for name in (
            "allocate",
            "release",
            "combined",
            "read",
            "getpid",
            "fault",
            "cow",
            "switch",
            "wakeup",
            "timer",
            "lifecycle",
            "signal",
            "pipe",
        )
    }


def test_latency_batches_require_explicit_measurement_semantics():
    state = ready("bench.signal")
    emit(state, "case_start", case=state.workload)
    emit(state, "clock", source="cntfrq_el0", frequency=1000000, uncertainty_ppm=0)
    with pytest.raises(ValueError, match="measurement kind"):
        emit(state, "batch", index=0, ticks=100, operations=4, warmup=1, cpu=0, overhead_ticks=1)
    emit(
        state,
        "batch",
        index=0,
        ticks=100,
        operations=4,
        warmup=1,
        cpu=0,
        overhead_ticks=1,
        measurement_kind="event_sum",
    )


def test_full_functional_completion_and_exit_are_both_required():
    state = ready()
    assert state.outcome("protocol_end", None, b"PASS")[0] == "error"
    finish(state)
    assert state.outcome("protocol_end", None, b"") == ("passed", "pass")
    assert state.outcome("process_exit", None, b"")[0] == "error"
    assert state.outcome("protocol_end", None, b"[P] allocator corruption") == ("error", "unexpected_kernel_panic")
    with pytest.raises(ValueError):
        emit(state, "end", completed=2, selected=2, failed=0)


@pytest.mark.parametrize(
    "workload,last_case",
    [
        ("users.ipc", "received_reply_exit"),
        ("scheduler", "runqueue_ownership"),
        ("scheduler.smp", "competing_take"),
        ("users", "pipe_multi_reader"),
        ("mm.concurrent", "file_shrink"),
        ("mm.uaccess", "copy_shrink"),
        ("storage", "sdhost"),
        ("storage.virtio", "sector_io"),
    ],
)
def test_registered_tail_case_must_run(workload, last_case):
    state = ready(workload)
    assert state.expected[-1] == last_case
    for name in state.expected[:-1]:
        emit(state, "case_start", case=name)
        emit(state, "case_end", case=name, passed=1, failed=0)
    with pytest.raises(ValueError, match="missing cases"):
        emit(state, "end", completed=len(state.cases), selected=len(state.expected), failed=0)


def test_users_vm_rejects_starting_kernel_isolation_before_fork_inheritance():
    state = ready("users.vm")
    after_publication = state.expected.index("instruction_publication") + 1
    assert state.expected[after_publication : after_publication + 4] == [
        "fork_inheritance",
        "partial_unmap",
        "shared_anonymous",
        "kernel_text",
    ]

    for name in state.expected[:after_publication]:
        emit(state, "case_start", case=name)
        emit(state, "case_end", case=name, passed=1, failed=0)

    with pytest.raises(ValueError, match="unexpected case identity/order"):
        emit(state, "case_start", case="kernel_text")


def test_failed_case_keeps_later_cases_and_reports_assertion():
    state = ready("mm.concurrent")
    assert state.expected[-5:] == [
        "fork_unmap",
        "active_fork_unmap",
        "cow_oom_retry",
        "active_cow_oom_retry",
        "file_shrink",
    ]
    for name in state.expected:
        emit(state, "case_start", case=name)
        emit(state, "case_end", case=name, passed=1, failed=int(name == "fault_unmap"))
    emit(state, "end", completed=len(state.expected), selected=len(state.expected), failed=1)
    assert [case["status"] for case in state.cases] == [
        "passed",
        "passed",
        "failed",
        "passed",
        "passed",
        "passed",
        "passed",
        "passed",
        "passed",
    ]
    assert state.outcome("protocol_end", None, b"") == ("failed", "assertion")


def _mock_runner(tmp_path, monkeypatch, arch="ARM64"):
    image = tmp_path / "test.Image"
    fixture = tmp_path / "test.initrd"
    image.write_bytes(b"image")
    fixture.write_bytes(b"fixture")
    cfg = Artifacts(
        tmp_path / "manifest.json",
        arch,
        BOOT_PROTOCOLS[arch],
        {"type": "Debug"},
        {"validation_kernel": image, "validation_initramfs": fixture, "validation_debug_symbols": None},
    )
    monkeypatch.setattr(kv.Artifacts, "load", classmethod(lambda _cls, _path: cfg))
    monkeypatch.setattr(kv, "resolve_qemu", lambda *_args: "unused-qemu")
    monkeypatch.setattr(kv, "get_qemu_version", lambda *_args: "unused")
    return cfg


@pytest.mark.parametrize("missing", ["validation_kernel", "validation_initramfs"])
def test_missing_validation_input_fails_cli(tmp_path, monkeypatch, missing):
    cfg = _mock_runner(tmp_path, monkeypatch)
    cfg.require(missing).unlink()
    run_guest = Mock()
    monkeypatch.setattr(kv, "run_guest", run_guest)
    output = tmp_path / "report"
    result = CliRunner().invoke(
        kv.app, ["run", "--manifest", str(cfg.manifest), "--workload", "mm", "--output", str(output)]
    )
    assert result.exit_code == 1, result.output
    assert isinstance(result.exception, ValueError)
    assert f"artifact {missing} is not built" in str(result.exception)
    run_guest.assert_not_called()
    assert not (output / "results.json").exists()
    assert not (output / "junit.xml").exists()


@pytest.mark.parametrize(("blocked", "preserved"), [("junit.xml", "results.json"), ("results.json", "junit.xml")])
def test_report_publish_failure_keeps_previous_evidence(tmp_path, blocked, preserved):
    kv.write_reports({"finalized": False, "guests": [], "not_run": ["mm"]}, tmp_path)
    previous = (tmp_path / preserved).read_bytes()
    (tmp_path / blocked).rename(tmp_path / "initial")
    (tmp_path / blocked).mkdir()
    with pytest.raises(OSError, match=blocked):
        kv.write_reports(benchmark_report(), tmp_path)
    assert (tmp_path / preserved).read_bytes() == previous


def test_partial_junit_write_is_not_retried_as_success(tmp_path, monkeypatch):
    cfg = _mock_runner(tmp_path, monkeypatch)
    output = tmp_path / "report"
    write = ET.ElementTree.write

    def short_write(_tree, path, **_kwargs):
        monkeypatch.setattr(ET.ElementTree, "write", write)
        path.write_bytes(b"<testsuites>")
        raise OSError("interrupted JUnit write")

    def passed(_cfg, workload, _directory, _settings, _iterations):
        monkeypatch.setattr(ET.ElementTree, "write", short_write)
        state = ready(workload)
        finish(state)
        return dict(workload=workload, status="passed", observed="pass", expected="pass", cases=state.cases)

    monkeypatch.setattr(kv, "run_guest", passed)
    result = CliRunner().invoke(
        kv.app, ["run", "--manifest", str(cfg.manifest), "--workload", "mm", "--output", str(output)]
    )
    assert result.exit_code == 1, result.output
    assert isinstance(result.exception, OSError) and "interrupted JUnit write" in str(result.exception)
    assert json.loads((output / "results.json").read_text())["finalized"] is False
    assert ET.parse(output / "junit.xml").find("testsuite") is None


@pytest.mark.parametrize("started", [False, True])
def test_malformed_guest_preserves_junit_errors(tmp_path, monkeypatch, python_command, started):
    cfg = _mock_runner(tmp_path, monkeypatch)
    names = kv.CATALOG["mm"]
    records = []
    if started:
        records = [
            event("mm", "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
            *(event("mm", "catalog", case=name) for name in names),
            event("mm", "worker", cpu=0, affinity=1),
            event("mm", "case_start", case=names[0]),
        ]
    serial = "".join(f"@@MOSS {json.dumps(record)}\n" for record in records) + "x@@MOSS {}"
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_args, **_kwargs: python_command(f"print({serial!r})"))
    monkeypatch.setattr(kv, "capture_failure", lambda *_args: {})
    output = tmp_path / "report"
    result = CliRunner().invoke(
        kv.app, ["run", "--manifest", str(cfg.manifest), "--workload", "mm", "--output", str(output)]
    )
    assert result.exit_code == 1, result.output
    report = json.loads((output / "results.json").read_text())
    assert report["finalized"] is True and report["not_run"] == []
    (guest,) = report["guests"]
    assert guest["status"] == "error" and guest["observed"].startswith("infrastructure: malformed")
    error_case = names[0] if started else "infrastructure"
    unstarted = names[1:] if started else names
    assert [(case["name"], case["status"]) for case in guest["cases"]] == [
        (name, "error" if name == error_case else "not_run") for name in names
    ]
    suite = ET.parse(output / "junit.xml").find("./testsuite[@name='mm']")
    assert suite is not None
    (error,) = suite.findall("testcase[error]")
    assert error.get("name") == error_case and error.find("error").get("message") == guest["observed"]
    assert [case.get("name") for case in suite.findall("testcase[skipped]")] == unstarted


@pytest.mark.parametrize("kvm", [False, True])
def test_accelerator_matches_guest_command_and_report(tmp_path, monkeypatch, kvm):
    cfg = _mock_runner(tmp_path, monkeypatch, "X64")
    output = tmp_path / "report"
    args = ["run", "--manifest", str(cfg.manifest), "--workload", "users.simd_fault", "--output", str(output)]
    if kvm:
        args.append("--kvm")
    # The missing executable must remain an error, with the requested command preserved.
    result = CliRunner().invoke(kv.app, args)
    assert result.exit_code == 1
    report = json.loads((output / "results.json").read_text())
    environment = report["comparison_environment"]
    assert environment["accelerator"] == ("kvm" if kvm else "tcg")
    assert environment["tcg_cache_mib"] == (None if kvm else kv.TCG_CACHE_MIB)
    (guest,) = report["guests"]
    assert guest["status"] == "error"
    command = guest["qemu_args"]
    assert command.count("-accel") == 1
    assert command[command.index("-accel") + 1] == ("kvm" if kvm else f"tcg,tb-size={kv.TCG_CACHE_MIB}")


def test_cancelled_run_fails_and_marks_remaining_suite_skipped(tmp_path, monkeypatch):
    cfg = _mock_runner(tmp_path, monkeypatch)
    launched = []

    def cancelled(_cfg, workload, _directory, _settings, _iterations):
        launched.append(workload)
        return {"workload": workload, "status": "error", "observed": "cancelled", "expected": "pass", "cases": []}

    monkeypatch.setattr(kv, "run_guest", cancelled)
    output = tmp_path / "report"
    result = CliRunner().invoke(
        kv.app,
        ["run", "--manifest", str(cfg.manifest), "--workload", "mm", "--workload", "pfa", "--output", str(output)],
    )
    assert result.exit_code == 1, result.output
    report = json.loads((output / "results.json").read_text())
    assert launched == ["mm"]
    assert report["finalized"] is True and report["not_run"] == ["pfa"]
    skipped = ET.parse(output / "junit.xml").getroot().find("./testsuite[@name='pfa']")
    assert skipped is not None and len(skipped.findall("./testcase/skipped")) == len(kv.CATALOG["pfa"])


def _signal_runner():
    directory, phase = Path(sys.argv[1]), sys.argv[2]
    cfg = _mock_runner(directory, pytest.MonkeyPatch(), "RISCV64")
    workload = "users.lifecycle"
    case = kv.CATALOG[workload][0]
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case=case),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case=case),
        event(workload, "checkpoint", case=case, cycles=0, application_cycles=0, elapsed_ns=0, **LIFECYCLE_RESOURCES),
    ]
    child = Mock(stdin=None)
    child.poll.return_value = None

    def spawn(_args, *, stdout, **_kwargs):
        stdout.writelines(b"@@MOSS " + json.dumps(record).encode() + b"\n" for record in records)
        stdout.flush()
        return child

    def sleep(_seconds):
        if phase == "poll":
            signal.raise_signal(signal.SIGTERM)
        kv.time.monotonic.return_value += 31

    def wait(timeout):
        if "wait" in phase:
            signal.raise_signal(signal.SIGTERM)
        child.returncode = -signal.SIGTERM

    write = kv.write_reports

    def publish(report, output):
        if report["finalized"] and "final" in phase:
            signal.raise_signal(signal.SIGTERM)
        write(report, output)
        if not report["finalized"] and phase == "initial":
            signal.raise_signal(signal.SIGTERM)

    child.wait.side_effect = wait
    kv.write_reports = publish
    kv.build_qemu_args = lambda *_args, **_kwargs: ["unused"]
    kv.subprocess = Mock(Popen=spawn, PIPE=subprocess.PIPE, TimeoutExpired=subprocess.TimeoutExpired)
    kv.capture_failure = lambda *_args: {"status": "captured"}
    kv.time = Mock(sleep=sleep)
    kv.time.monotonic.return_value = 1.0
    previous = signal.getsignal(signal.SIGTERM)
    with pytest.raises(kv.typer.Exit) as exit_info:
        kv.run(cfg.manifest, output=directory / "report", stability=True)
    assert exit_info.value.exit_code == 1
    assert signal.getsignal(signal.SIGTERM) == previous
    if phase != "initial":
        child.terminate.assert_called_once()
        child.wait.assert_called_once()


@pytest.mark.skipif(sys.platform == "win32", reason="POSIX signal delivery")
@pytest.mark.parametrize("phase", ["initial", "poll", "wait", "wait_final", "final"])
def test_sigterm_preserves_reports_and_reaps_guest(tmp_path, phase):
    # A missing handler must only terminate the disposable runner.
    script = "from scripts.tests.test_kernel_validation import _signal_runner; _signal_runner()"
    subprocess.run([sys.executable, "-c", script, str(tmp_path), phase], check=True, timeout=10)
    output = tmp_path / "report"
    report = json.loads((output / "results.json").read_text())
    xml = ET.parse(output / "junit.xml")
    assert report["finalized"] and report["cancelled"]
    if phase == "initial":
        assert not (output / "users.lifecycle").exists()
        assert report["guests"] == [] and report["not_run"] == ["users.lifecycle"]
        assert xml.find(".//skipped") is not None
        return
    (guest,) = report["guests"]
    assert not report["not_run"] and guest["raw_exit"] == -signal.SIGTERM
    assert guest["observed"] == ("cancelled" if phase == "poll" else "no_progress_timeout")
    assert guest["checkpoints"][0]["cycles"] == 0
    assert guest["cases"][0]["status"] == "error" and xml.find(".//error") is not None


@pytest.mark.parametrize(
    "field", ["application_cycles", "user_pages", "stack_pages", "vfs_inodes", "vfs_dentries", "vfs_files"]
)
def test_lifecycle_requires_application_and_pool_evidence(field):
    state = ready("users.lifecycle")
    case = state.expected[0]
    emit(state, "case_start", case=case)
    fields = LIFECYCLE_RESOURCES | {"application_cycles": 0}
    del fields[field]
    with pytest.raises(ValueError, match=field):
        emit(state, "checkpoint", case=case, cycles=0, elapsed_ns=0, **fields)


@pytest.mark.parametrize("application_cycles", [None, -1, True, 9, 11])
def test_lifecycle_rejects_unmatched_application_cycles(application_cycles):
    state = ready("users.applications")
    case = state.expected[0]
    emit(state, "case_start", case=case)
    emit(state, "checkpoint", case=case, cycles=0, application_cycles=0, elapsed_ns=0, **LIFECYCLE_RESOURCES)
    emit(state, "checkpoint", case=case, cycles=5, application_cycles=5, elapsed_ns=5 * 10**8, **LIFECYCLE_RESOURCES)
    with pytest.raises(ValueError, match="application_cycles"):
        emit(
            state,
            "checkpoint",
            case=case,
            cycles=10,
            application_cycles=application_cycles,
            elapsed_ns=10**9,
            **LIFECYCLE_RESOURCES,
        )


@pytest.mark.parametrize("mode", ["complete", "missing", "duplicate", "wrong_case", *LIFECYCLE_RESOURCES])
@pytest.mark.parametrize("workload", ["users.lifecycle", "users.applications"])
def test_lifecycle_requires_ordered_resource_recovery_evidence(mode, workload):
    state = ready(workload)
    interval = kv.LIFECYCLE_INTERVAL[workload]
    case = state.expected[0]
    emit(state, "case_start", case=case)
    fields = LIFECYCLE_RESOURCES
    if mode in ("duplicate", "wrong_case"):
        emit(state, "checkpoint", case=case, cycles=0, application_cycles=0, elapsed_ns=0, **fields)
        with pytest.raises(ValueError):
            emit(
                state,
                "checkpoint",
                case="wrong" if mode == "wrong_case" else case,
                cycles=0,
                application_cycles=0,
                elapsed_ns=0,
                **fields,
            )
        return
    for cycle in range(0, 1001, interval):
        if mode == "missing" and cycle == 1000:
            break
        emit(
            state,
            "checkpoint",
            case=case,
            cycles=cycle,
            application_cycles=cycle if workload == "users.applications" else 0,
            elapsed_ns=cycle * 10**6,
            **(fields | {mode: fields[mode] + 1} if mode in fields and cycle else fields),
        )
    if mode != "complete":
        with pytest.raises(ValueError, match="resource recovery"):
            emit(state, "case_end", case=case, passed=1, failed=0)
        return
    emit(state, "case_end", case=case, passed=1, failed=0)
    emit(state, "end", completed=1, selected=1, failed=0)
    assert state.outcome("protocol_end", None, b"") == ("passed", "pass")
    assert len(state.checkpoints) == 1000 // interval + 1


def test_application_lifecycle_requires_a_checkpoint_every_five_cycles():
    state = ready("users.applications", lifecycle_cycles=10)
    case = state.expected[0]
    emit(state, "case_start", case=case)
    emit(state, "checkpoint", case=case, cycles=0, application_cycles=0, elapsed_ns=0, **LIFECYCLE_RESOURCES)
    with pytest.raises(ValueError, match="resource checkpoint sequence"):
        emit(state, "checkpoint", case=case, cycles=10, application_cycles=10, elapsed_ns=10**7, **LIFECYCLE_RESOURCES)
    for cycle in (5, 10):
        emit(
            state,
            "checkpoint",
            case=case,
            cycles=cycle,
            application_cycles=cycle,
            elapsed_ns=cycle * 10**6,
            **LIFECYCLE_RESOURCES,
        )
    emit(state, "case_end", case=case, passed=1, failed=0)
    emit(state, "end", completed=1, selected=1, failed=0)
    assert state.outcome("protocol_end", None, b"") == ("passed", "pass")


def test_lifecycle_rejects_a_cycle_count_outside_its_checkpoint_cadence():
    with pytest.raises(ValueError, match="checkpoint interval"):
        ready("users.applications", lifecycle_cycles=11)


@pytest.mark.parametrize(
    "workload",
    [
        None,
        ["containers.smp"],
        ["vfs.smp"],
        ["mm.lifetime"],
        ["mm.concurrent"],
        ["mm.uaccess"],
        ["mm.tlb_broadcast"],
        ["scheduler"],
        ["scheduler.smp"],
        ["users"],
        ["users.ipc"],
        ["users.console_irq"],
    ],
)
def test_smp_workload_rejects_one_cpu_before_loading_artifacts(workload):
    with pytest.raises(kv.typer.BadParameter, match="requires at least 2 CPUs"):
        kv.run(manifest=Path("not-loaded.json"), workload=workload, cpus=1)


@pytest.mark.parametrize("workload", ["users.signals", "users.timers"])
def test_three_cpu_fixture_rejects_two_cpus_before_loading_artifacts(workload):
    with pytest.raises(kv.typer.BadParameter, match=rf"{workload} .*requires at least 3 CPUs"):
        kv.run(manifest=Path("not-loaded.json"), workload=[workload], cpus=2)


@pytest.mark.parametrize("cycles,seconds", [(9900, 1800), (10000, 1799), (10000, 1800), (12000, 1900)])
@pytest.mark.parametrize("workload", ["users.lifecycle", "users.applications"])
def test_stability_requires_both_duration_and_complete_cycles(cycles, seconds, workload):
    state = ready(workload, stability=True)
    case = state.expected[0]
    emit(state, "case_start", case=case)
    for cycle in range(0, cycles + 1, kv.LIFECYCLE_INTERVAL[workload]):
        emit(
            state,
            "checkpoint",
            case=case,
            cycles=cycle,
            application_cycles=cycle if workload == "users.applications" else 0,
            elapsed_ns=seconds * 10**9 * cycle // cycles,
            **LIFECYCLE_RESOURCES,
        )
    if cycles < 10000 or seconds < 1800:
        with pytest.raises(ValueError, match="resource recovery"):
            emit(state, "case_end", case=case, passed=1, failed=0)
    else:
        emit(state, "case_end", case=case, passed=1, failed=0)
        emit(state, "end", completed=1, selected=1, failed=0)
        assert state.outcome("protocol_end", None, b"") == ("passed", "pass")


@pytest.mark.parametrize("mode", ["stalled", "false_time", "false_time_exit"])
def test_stability_host_rejects_stalls_and_instant_guest_duration(tmp_path, monkeypatch, mode, python_command):
    workload = "users.lifecycle"
    case = kv.CATALOG[workload][0]
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case=case),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case=case),
    ]
    for cycle in range(0, 1 if mode == "stalled" else 10001, 100):
        records.append(
            event(
                workload,
                "checkpoint",
                case=case,
                cycles=cycle,
                application_cycles=0,
                elapsed_ns=cycle * 180000000,
                **LIFECYCLE_RESOURCES,
            )
        )
    if mode != "stalled":
        records += [
            event(workload, "case_end", case=case, passed=1, failed=0),
            event(workload, "end", completed=1, selected=1, failed=0),
        ]
    script = "\n".join(f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True)" for record in records)
    if mode != "false_time_exit":
        script += "\nimport time; time.sleep(30)"
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_a, **_kw: python_command(script))
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(
        cpus=4,
        memory_mib=2048,
        warmup=1,
        samples=2,
        order=0,
        startup_timeout=30,
        case_timeout=0.1,
        guest_timeout=35,
        stability=True,
    )
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, 0)
    assert result["status"] == "error"
    assert result["observed"] == (
        "no_progress_timeout"
        if mode == "stalled"
        else "infrastructure: stability guest completed before 30 host minutes"
    )


@pytest.mark.parametrize("workload", ["users.lifecycle", "users.applications"])
def test_stability_host_releases_live_guest_only_after_duration_and_cycles(tmp_path, monkeypatch, workload):
    case = kv.CATALOG[workload][0]
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case=case),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case=case),
    ]
    script = "import sys, json\n" + "\n".join(
        f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True)" for record in records
    )
    # Generate checkpoints in the child to keep python -c below Linux's single-argument size limit.
    checkpoint = event(workload, "checkpoint", case=case, **LIFECYCLE_RESOURCES)
    script += (
        f"\nfor cycle in range(0, 10001, {kv.LIFECYCLE_INTERVAL[workload]}):\n"
        f" record = {checkpoint!r} | dict(cycles=cycle, application_cycles="
        f"cycle if {workload == 'users.applications'} else 0, elapsed_ns=cycle * 180000000)\n"
        " print('@@MOSS ' + json.dumps(record), flush=True)\n"
    )
    script += "\nassert sys.stdin.buffer.read(1) == b'S'\n"
    for record in [
        event(workload, "case_end", case=case, passed=1, failed=0),
        event(workload, "end", completed=1, selected=1, failed=0),
    ]:
        script += f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True)\n"
    script += "import time; time.sleep(30)\n"
    real_clock, offset = kv.time.monotonic, [0]
    monkeypatch.setattr(kv.time, "monotonic", lambda: real_clock() + offset[0])
    original_accept = kv.Protocol.accept

    def accept(state, line):
        if b'"cycles": 10000' in line:
            offset[0] = 1800
        original_accept(state, line)

    monkeypatch.setattr(kv.Protocol, "accept", accept)
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_a, **_kw: [sys.executable, "-c", script])
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(
        cpus=4,
        memory_mib=2048,
        warmup=1,
        samples=2,
        order=0,
        startup_timeout=1,
        case_timeout=1,
        guest_timeout=1805,
        stability=True,
    )
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, 0)
    assert result["status"] == "passed", result["observed"]
    assert len(result["checkpoints"]) == (2001 if workload == "users.applications" else 101)
    assert result["stability_release_seconds"] >= 1800
    assert result["cases"][0]["elapsed_seconds"] >= 1800


@pytest.mark.parametrize("stability,cycles,guest_timeout", [(False, 1000, 6060), (True, 10000, 60060)])
def test_application_default_watchdog_budgets(tmp_path, monkeypatch, stability, cycles, guest_timeout):
    workload = "users.applications"
    assert ready(workload, stability=stability).lifecycle_cycles == cycles
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_args, **_kwargs: [str(tmp_path / "missing-qemu")])
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(cpus=4, memory_mib=2048, warmup=1, samples=2, order=0, startup_timeout=30, stability=stability)
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, iterations=0)
    assert result["status"] == "error"
    assert result["case_timeout_kind"] == "no_progress"
    assert result["case_timeout_seconds"] == 30
    assert result["guest_timeout_seconds"] == guest_timeout


@pytest.mark.parametrize("mode", ["progress", "stalled", "total_limit"])
def test_application_watchdog_requires_progress_and_a_total_bound(tmp_path, monkeypatch, mode):
    workload, case = "users.applications", "core_application_recovery"
    interval = kv.LIFECYCLE_INTERVAL[workload]
    # With --iterations omitted, the runner requires 1,000 routine lifecycle
    # cycles. Advancing ten cycles per virtual second keeps this host-only test
    # fast while separating its two-second progress and five-second total bounds.
    routine_cycles = 1000
    virtual_cycles_per_second = 10
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case=case),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case=case),
    ]
    script = "import time, json\n" + "\n".join(
        f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True)" for record in records
    )
    checkpoint = event(workload, "checkpoint", case=case, **LIFECYCLE_RESOURCES)
    script += (
        f"\nfor cycle in range(0, {1 if mode == 'stalled' else routine_cycles + 1}, {interval}):\n"
        f" record = {checkpoint!r} | dict(cycles=cycle, application_cycles=cycle, "
        f"elapsed_ns=cycle * {10**9 // virtual_cycles_per_second})\n"
        " print('@@MOSS ' + json.dumps(record), flush=True)\n time.sleep(0.01)\n"
    )
    if mode != "stalled":
        for record in [
            event(workload, "case_end", case=case, passed=1, failed=0),
            event(workload, "end", completed=1, selected=1, failed=0),
        ]:
            script += f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True)\n"
    script += "time.sleep(30)\n"
    real_clock, offset = kv.time.monotonic, [0]
    monkeypatch.setattr(kv.time, "monotonic", lambda: real_clock() + offset[0])
    original_accept = kv.Protocol.accept

    def accept(state, line):
        if b'"event": "checkpoint"' in line:
            offset[0] = json.loads(line[7:])["cycles"] / virtual_cycles_per_second
        original_accept(state, line)

    monkeypatch.setattr(kv.Protocol, "accept", accept)
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_a, **_kw: [sys.executable, "-c", script])
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(
        cpus=4,
        memory_mib=2048,
        warmup=1,
        samples=2,
        order=0,
        startup_timeout=30,
        case_timeout=2,
        guest_timeout=5 if mode == "total_limit" else None,
    )
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, 0)
    assert (
        result["observed"]
        == {"progress": "pass", "stalled": "no_progress_timeout", "total_limit": "guest_timeout"}[mode]
    )
    assert result["case_timeout_kind"] == "no_progress"
    if mode == "progress":
        assert len(result["checkpoints"]) == 201
        assert result["cases"][0]["elapsed_seconds"] >= routine_cycles / virtual_cycles_per_second
        assert (
            result["guest_timeout_seconds"]
            == (routine_cycles // interval + 1) * settings["case_timeout"] + settings["startup_timeout"]
        )


def test_simd_fault_is_explicit_and_failure_is_not_an_expected_pass():
    assert "users.simd_fault" not in kv.FUNCTIONAL
    state = ready("users.simd_fault")
    finish(state, failed=True)
    assert state.outcome("protocol_end", 0, b"") == ("failed", "assertion")


def test_simd_fault_rejects_other_architectures_before_launch(tmp_path, monkeypatch):
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    monkeypatch.setattr(Artifacts, "load", lambda _: cfg)
    with pytest.raises(kv.typer.BadParameter, match="requires x64"):
        kv.run(manifest=cfg.manifest, workload=["users.simd_fault"])


def test_lifetime_is_default_with_hardware_root_retirement():
    assert "mm.lifetime" in kv.FUNCTIONAL
    assert kv.CATALOG["mm.lifetime"] == ["held_readers", "hardware_root", "kernel_root"]


def test_descriptor_and_signal_wait_cases_are_in_the_default_run():
    for workload, case in (
        ("users", "pipe_atomic_write"),
        ("users.libc", "static_runtime"),
        ("users.uaccess", "devices"),
        ("users.signals", "pipe_interrupted"),
        ("users.signals", "sigprocmask"),
        ("users.signals", "sigaction_discard"),
        ("users.signals", "adoption"),
        ("users.signals", "pid_lifecycle"),
        ("scheduler", "process_surfaces"),
        ("containers", "map_and_wait_edges"),
        ("users.timers", "arm_failure_recovery"),
        ("syscall_contracts", "kernel_entry_edges"),
        ("syscall_contracts", "filesystem_syscall_paths"),
    ):
        assert workload in kv.FUNCTIONAL
        assert case in kv.CATALOG[workload]


def test_shared_file_growth_and_lifetime_cases_are_in_the_default_run():
    for workload, case in (
        ("users.vm", "partial_unmap"),
        ("users.vm", "fork_inheritance"),
        ("scheduler", "try_lock_preemption"),
        ("vfs", "devfs_edges"),
        ("vfs", "console_write_irqs"),
        ("users.libc", "static_runtime"),
        ("mm.permissions", "vma_boundaries"),
        ("syscall_contracts", "memory_allocation_matrix"),
        ("users.signals", "inheritance"),
        ("users.signals", "console_multi_reader"),
        ("users.signals", "console_eof"),
        ("users.signals", "console_kill"),
        ("users.timers", "cancel_in_flight"),
        ("vfs.smp", "shared_references"),
    ):
        assert workload in kv.FUNCTIONAL
        assert case in kv.CATALOG[workload]


def test_signal_stack_attacks_are_required_for_default_acceptance():
    assert "users.signals" in kv.FUNCTIONAL
    assert {"sigaltstack", "frame_validation", "altstack_overflow", "altstack_boundaries"} <= set(
        kv.CATALOG["users.signals"]
    )
    state = ready("users.signals")
    finish(state, failed=True)
    assert state.outcome("protocol_end", 0, b"") == ("failed", "assertion")


@pytest.mark.parametrize("arch", ["X64", "RISCV64", "ARM64"])
def test_arch_specific_defaults_follow_the_native_protocol(arch):
    expected = (
        kv.FUNCTIONAL
        + (["irqchip"] if arch == "ARM64" else [])
        + (["users.console_irq"] if arch != "RISCV64" else [])
        + (kv.TLB_JOIN if arch != "ARM64" else [])
        + (["storage.virtio"] if arch != "X64" else [])
    )
    assert kv.functional_workloads(arch) == expected
    assert kv.CATALOG["users.console_irq"] == ["irq_before_registration"]
    assert all(kv.CATALOG[name] == ["registration"] for name in kv.TLB_JOIN)
    assert not any(name in kv.FUNCTIONAL for name in (*kv.TLB_JOIN, "users.console_irq", "irqchip"))


@pytest.mark.parametrize("arch,machine", [("X64", None), ("ARM64", "raspi3b")])
def test_virtio_disks_require_virt(tmp_path, monkeypatch, arch, machine):
    assert "storage.virtio" not in kv.functional_workloads(arch, machine)
    cfg = Artifacts(tmp_path / "manifest.json", arch, "linux-image", {}, {})
    monkeypatch.setattr(Artifacts, "load", lambda _: cfg)
    with pytest.raises(kv.typer.BadParameter, match=r"storage\.virtio requires"):
        kv.run(manifest=cfg.manifest, workload=["storage.virtio"], machine=machine)


@pytest.mark.parametrize(
    "arch,machine,workload", [("X64", None, "pfa"), ("ARM64", "raspi3b", "pfa"), ("ARM64", None, "users")]
)
def test_pfa_reservation_requires_virt_allocator(tmp_path, monkeypatch, arch, machine, workload):
    cfg = _mock_runner(tmp_path, monkeypatch, arch)
    with pytest.raises(kv.typer.BadParameter, match="--pfa-reservation"):
        kv.run(
            manifest=cfg.manifest,
            machine=machine,
            workload=[workload],
            pfa_reservation=True,
            dtb=tmp_path / "board.dtb",
        )


def test_pfa_reservation_requires_dtb(tmp_path, monkeypatch):
    cfg = _mock_runner(tmp_path, monkeypatch)
    with pytest.raises(kv.typer.BadParameter, match="--pfa-reservation"):
        kv.run(manifest=cfg.manifest, workload=["pfa"], pfa_reservation=True)


@pytest.mark.parametrize("damage", [None, "peak", "after", "missing", "misplaced", "duplicate"])
def test_pfa_requires_intact_reservation(tmp_path, monkeypatch, python_command, damage):
    cfg = _mock_runner(tmp_path, monkeypatch)
    names = kv.CATALOG["pfa"]
    records = [
        event("pfa", "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        *(event("pfa", "catalog", case=name) for name in names),
        event("pfa", "worker", cpu=0, affinity=1),
    ]
    for name in names:
        records.append(event("pfa", "case_start", case=name))
        records.append(event("pfa", "case_end", case=name, passed=1, failed=0))
    records.append(event("pfa", "end", completed=len(names), selected=len(names), failed=0))
    serial = ""
    peak_case = "release_contract" if damage == "misplaced" else "exhaustion"
    for record in records:
        serial += f"@@MOSS {json.dumps(record)}\n"
        if record["event"] == "case_start" and record["case"] == peak_case and damage != "missing":
            serial += "MOSS_PFA_RESERVED_PEAK\n" * (2 if damage == "duplicate" else 1)
    script = f"import time; print({serial!r}, flush=True); time.sleep(5)"
    if damage in (None, "after", "peak"):
        before, after = serial.split("MOSS_PFA_RESERVED_PEAK\n")
        script = (
            f"import sys,time; print({before!r}+'MOSS_PFA_RESERVED_PEAK', flush=True); "
            f"assert sys.stdin.read(1)=='R'; print({after!r}, flush=True); time.sleep(5)"
        )
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_a, **kw: python_command(script) + kw["extra_args"])
    monkeypatch.setattr(kv, "capture_failure", lambda *_a: {})
    monkeypatch.setattr(kv, "qmp_session", lambda *_a: nullcontext())
    monkeypatch.setattr(kv, "checked_reservation", lambda *_a: (0x44000025, b"abcd"))

    def read_back(_command, address, size, path):
        assert address == 0x44000025 and size == 4
        seed = (path.parent / "reserved-before.bin").read_bytes()
        assert seed == b"abcd"
        return seed[:-1] + b"x" if path.name == f"reserved-{damage}.bin" else seed

    monkeypatch.setattr(kv, "read_pmemsave", read_back)
    settings = dict(
        cpus=4,
        memory_mib=2048,
        warmup=1,
        samples=2,
        order=0,
        startup_timeout=3,
        dtb=tmp_path / "board.dtb",
        pfa_reservation=True,
    )
    directory = tmp_path / "guest,with,commas"
    guest = kv.run_guest(cfg, "pfa", directory, settings, 0)
    args = guest["qemu_args"]
    path = str(directory / "reserved-before.bin").replace(",", ",,")
    assert args[args.index("-device") + 1] == f"loader,file={path},addr=0x44000025,force-raw=on"
    assert guest["status"] == ("error" if damage else "passed")
    if damage in ("peak", "after"):
        assert f"reserved RAM changed during allocation ({damage})" in guest["observed"]
    elif damage:
        assert "reserved RAM peak" in guest["observed"]
    assert "moss.pfa_reservation=1" in args[args.index("-append") + 1].split()


@pytest.mark.parametrize("damage", ["writable", "protected", None])
def test_virtio_success_requires_complete_disk_contents(tmp_path, monkeypatch, damage):
    workload = "storage.virtio"
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case="sector_io"),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case="sector_io"),
        event(workload, "case_end", case="sector_io", passed=1, failed=0),
        event(workload, "end", completed=1, selected=1, failed=0),
    ]
    directory = tmp_path / "guest"
    script = f"""
from pathlib import Path
root = Path({str(directory)!r})
with (root / "writable.raw").open("r+b") as disk:
    disk.seek(3 * 512)
    disk.write(bytes((i + 0x90) % 256 for i in range(512)))
"""
    if damage:
        script += f'(root / "{damage}.raw").write_bytes(b"bad")\n'
    script += "\n".join(f"print({('@@MOSS ' + json.dumps(record))!r})" for record in records)
    monkeypatch.setattr(kv, "build_qemu_args", lambda *args, **kwargs: [sys.executable, "-c", script])
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(cpus=4, memory_mib=2048, warmup=1, samples=2, order=0, startup_timeout=30)
    result = kv.run_guest(cfg, workload, directory, settings, 0)
    assert result["status"] == ("failed" if damage else "passed")
    if damage:
        assert damage + ".raw" in result["observed"]


@pytest.mark.parametrize("arch", ["X64", "RISCV64"])
def test_irqchip_rejects_unsupported_guests_before_launch(tmp_path, monkeypatch, arch):
    cfg = Artifacts(tmp_path / "manifest.json", arch, "linux-image", {}, {})
    monkeypatch.setattr(Artifacts, "load", lambda _: cfg)
    with pytest.raises(kv.typer.BadParameter, match="irqchip requires ARM64"):
        kv.run(manifest=cfg.manifest, workload=["irqchip"])


@pytest.mark.parametrize("workload", kv.TLB_JOIN)
@pytest.mark.parametrize("arch,cpus,error", [("ARM64", 4, "require x64 or riscv64"), ("X64", 1, "at least 2 CPUs")])
def test_tlb_join_rejects_unsupported_guests_before_launch(tmp_path, monkeypatch, workload, arch, cpus, error):
    cfg = Artifacts(tmp_path / "manifest.json", arch, "linux-image", {}, {})
    monkeypatch.setattr(Artifacts, "load", lambda _: cfg)
    with pytest.raises(kv.typer.BadParameter, match=error):
        kv.run(manifest=cfg.manifest, workload=[workload], cpus=cpus)


def test_console_irq_rejects_polling_guest_before_launch(tmp_path, monkeypatch):
    cfg = Artifacts(tmp_path / "manifest.json", "RISCV64", "linux-image", {}, {})
    monkeypatch.setattr(Artifacts, "load", lambda _: cfg)
    with pytest.raises(kv.typer.BadParameter, match="interrupt-driven console"):
        kv.run(manifest=cfg.manifest, workload=["users.console_irq"])


def test_tlb_broadcast_is_default_with_hardware_lock_and_publisher_scenarios():
    assert "mm.tlb_broadcast" in kv.FUNCTIONAL
    assert kv.CATALOG["mm.tlb_broadcast"] == [
        "local_remap",
        "remote_remap",
        "locked_remap",
        "ipi_remap",
        "pruned_remap",
        "concurrent_remap_0",
        "concurrent_remap_1",
    ]


def test_case_duration_uses_host_observation_time(monkeypatch):
    observed = iter([10.0, 10.75])
    monkeypatch.setattr(kv.time, "monotonic", lambda: next(observed))
    state = ready()
    emit(state, "case_start", case=state.expected[0])
    emit(state, "case_end", case=state.expected[0], passed=1, failed=0)
    assert state.cases[0]["elapsed_seconds"] == 0.75


@pytest.mark.parametrize(
    "workload,override,expected",
    [
        ("pfa", None, 30),
        ("mm", None, 5),
        ("pfa", 0.1, 0.1),
        ("pfa", 40, 40),
        ("users.busybox", None, 30),
        ("users.busybox", 1, 1),
        ("users.sysinfo", None, 30),
    ],
)
def test_workload_deadline_is_recorded_and_explicit_override_wins(tmp_path, monkeypatch, workload, override, expected):
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_args, **_kwargs: [str(tmp_path / "missing-qemu")])
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(cpus=4, memory_mib=2048, warmup=1, samples=2, order=0, case_timeout=override)
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, 0)
    assert result["case_timeout_seconds"] == expected
    assert result["status"] == "error"  # Selecting a budget must never turn launch failure into success.


@pytest.mark.parametrize(
    "line",
    [
        b"@@MOSS {}",
        b"x@@MOSS {}",
        b"@@MOSS not json",
        b"@@MOSS []",
        b'@@MOSS {"v":1,"v":1,"event":"ready","workload":"mm"}',
        b"@@MOSS " + b"x" * 1024,
        b'@@MOSS {"v":2,"event":"ready","workload":"mm"}',
    ],
)
def test_malformed_protocol_fails_closed(line):
    with pytest.raises(ValueError):
        kv.Protocol("mm", 4, 2048, 1, 2).accept(line)


@pytest.mark.parametrize(
    "field,value",
    [
        ("detected_cpus", 1),
        ("online_mask", 7),
        ("work_mask", 7),
        ("ram_bytes", 2**28),
        ("managed_pages", 0),
        ("managed_pages", 524289),
        ("detected_cpus", True),
    ],
)
def test_reported_resources_must_match_real_profile(field, value):
    fields = dict(detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000)
    fields[field] = value
    with pytest.raises(ValueError):
        emit(kv.Protocol("mm", 4, 2048, 1, 2), "ready", **fields)


def test_small_memory_profile_has_valid_allocator_accounting():
    state = kv.Protocol("mm", 4, 256, 1, 2)
    emit(state, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=256 * 2**20, managed_pages=60000)
    for name in kv.CATALOG["mm"]:
        emit(state, "catalog", case=name)
    emit(state, "worker", cpu=0, affinity=1)
    finish(state)
    assert state.outcome("protocol_end", None, b"") == ("passed", "pass")


@pytest.mark.parametrize(
    "kind,fields",
    [
        ("case_start", {"case": "unknown"}),
        ("case_end", {"case": "orders_alignment", "passed": 1, "failed": 0}),
        ("worker", {"cpu": 0, "affinity": 1}),
        ("catalog", {"case": "reuse"}),
        ("end", {"completed": 0, "selected": 2, "failed": 0}),
    ],
)
def test_bad_lifecycle_events_are_rejected(kind, fields):
    with pytest.raises(ValueError):
        emit(ready(), kind, **fields)


@pytest.mark.parametrize("reason", ["invalid_control", "worker_setup", "", None, 0])
def test_success_counts_cannot_override_an_error_reason(reason):
    state = ready("resources")
    emit(state, "case_start", case="cpu_memory")
    emit(state, "case_end", case="cpu_memory", passed=1, failed=0)
    with pytest.raises(ValueError, match="completion reason"):
        emit(state, "end", completed=1, selected=1, failed=0, reason=reason)
    assert state.end is None


@pytest.mark.parametrize("kind", ["timeout", "panic"])
def test_fatal_case_cannot_report_success(kind):
    state = ready("resources")
    emit(state, "case_start", case="cpu_memory")
    emit(state, "fatal", case="cpu_memory", kind=kind)
    with pytest.raises(ValueError, match="after fatal"):
        emit(state, "case_end", case="cpu_memory", passed=1, failed=0)
    assert state.active == "cpu_memory" and not state.cases


@pytest.mark.parametrize("where", ["case_end", "end"])
def test_guest_skip_cannot_pass(where):
    state = ready("mm")
    for name in state.expected:
        emit(state, "case_start", case=name)
        if where == "case_end":
            with pytest.raises(ValueError, match="skipped"):
                emit(state, "case_end", case=name, passed=1, failed=0, skipped=1)
            return
        emit(state, "case_end", case=name, passed=1, failed=0)
    with pytest.raises(ValueError, match="skipped"):
        emit(state, "end", completed=len(state.expected), selected=len(state.expected), failed=0, skipped=1)


@pytest.mark.parametrize("sent", [0, 1, 2, 3])
def test_live_irq_fixture_requires_two_inputs(sent):
    state = ready("users.console_irq")
    writes = []
    case = state.expected[0]
    start = event(state.workload, "case_start", case=case)
    end = event(state.workload, "case_end", case=case, passed=1, failed=0)
    state.accept_live(b"@@MOSS " + json.dumps(start).encode(), writes.append)
    for _ in range(sent):
        state.accept_live(b"MOSS_CONSOLE_IRQ_READY", writes.append)
    assert writes == [b"r"] * min(sent, 2)
    line = b"@@MOSS " + json.dumps(end).encode()
    if sent < 2:
        with pytest.raises(ValueError, match="console input"):
            state.accept_live(line, writes.append)
        assert state.active == case and not state.cases
    else:
        state.accept_live(line, writes.append)
        assert state.cases[0]["status"] == "passed"


def test_failed_console_write_preserves_incomplete_case():
    state = ready("users.console_irq")
    case = state.expected[0]
    state.accept_live(b"@@MOSS " + json.dumps(event(state.workload, "case_start", case=case)).encode(), Mock())
    with pytest.raises(OSError, match="disconnected"):
        state.accept_live(b"MOSS_CONSOLE_IRQ_READY", Mock(side_effect=OSError("disconnected")))
    assert not state.serial_inputs and state.active == case
    emit(state, "case_end", case=case, passed=0, failed=1)
    assert state.cases[0]["status"] == "failed"


def test_assertion_failure_stops_suite_without_losing_not_run_cases():
    state = ready("self.fail")
    finish(state, failed=True)
    assert len(state.cases) == 1
    assert state.outcome("protocol_end", None, b"") == ("passed", "assertion")
    assert state.outcome("process_exit", None, b"")[0] == "error"


@pytest.mark.parametrize("failure_index", [0, 1])
def test_expected_assertion_must_stop_at_the_declared_case(failure_index):
    state = ready("self.fail")
    for index, name in enumerate(state.expected):
        emit(state, "case_start", case=name)
        emit(state, "case_end", case=name, passed=1, failed=int(index == failure_index))
    emit(state, "end", completed=2, selected=2, failed=1, reason="complete")
    assert state.outcome("protocol_end", None, b"") == ("failed", "assertion")


def test_explicit_failure_reason_preserves_normal_assertion_failure():
    state = ready("mm.concurrent")
    name = state.expected[0]
    emit(state, "case_start", case=name)
    emit(state, "case_end", case=name, passed=1, failed=1)
    emit(state, "end", completed=1, selected=len(state.expected), failed=1, reason="fault_ownership")
    assert state.outcome("protocol_end", None, b"") == ("failed", "assertion")


def test_expected_panic_needs_matching_case_and_actual_panic_evidence():
    state = ready("self.panic")
    emit(state, "case_start", case=state.expected[0])
    emit(state, "fatal", case=state.expected[0], kind="panic")
    assert state.outcome(None, "case_timeout", b"")[0] == "error"
    panic = b"[P] validation intentional panic\nKERNEL PANIC: validation intentional panic"
    assert state.outcome(None, "case_timeout", panic) == ("passed", "panic")
    assert state.outcome(None, "cancelled", b"[P] validation intentional panic")[0] == "error"


def test_offline_comparison_recomputes_samples_and_allows_revision_changes():
    before = benchmark_report()
    after = copy.deepcopy(before)
    after["provenance"]["revision"] = "new"
    for batch in after["guests"][0]["batches"]:
        batch["ticks"] *= 2
    after["guests"][0]["measurement"] = {"median_ns_per_operation": 1}
    result = kv.comparison(before, after)[0]
    assert result["status"] == "comparable"
    assert result["relative_change"] == 1
    assert result["informational_only"]


@pytest.mark.parametrize("previous_version", [2, 132, 133, 134, 135, 136, 137, 138])
def test_catalog_version_keeps_legacy_evidence_but_rejects_cross_version(previous_version):
    legacy = benchmark_report()  # Reports written before catalog v2 had no catalog_version field.
    previous = copy.deepcopy(legacy)
    previous["catalog_version"] = previous_version
    current = copy.deepcopy(legacy)
    current["catalog_version"] = kv.CATALOG_VERSION
    assert kv.saved_measurement(legacy, legacy["guests"][0]) is not None
    assert kv.comparison(legacy, legacy)[0]["status"] == "comparable"
    assert kv.comparison(previous, previous)[0]["status"] == "comparable"
    assert kv.comparison(previous, current)[0]["status"] == "not_comparable"
    assert kv.comparison(legacy, current)[0]["status"] == "not_comparable"
    assert kv.comparison(current, current)[0]["status"] == "comparable"


@pytest.mark.parametrize("termination", ["process_exit", "timeout", None, True])
def test_saved_measurement_requires_protocol_termination(termination):
    report = benchmark_report()
    report["guests"][0]["termination"] = termination
    assert kv.comparison(report, report)[0]["status"] == "not_comparable"


def test_saved_measurement_requires_architecture_specific_clock():
    report = benchmark_report()
    report["comparison_environment"]["arch"] = "X64"
    guest = report["guests"][0]
    guest["clock"]["source"] = "cpuid.15"
    guest["raw_exit"] = -15  # Host-owned termination is not a test result.
    assert kv.comparison(report, report)[0]["status"] == "comparable"
    guest["clock"]["source"] = "cntfrq_el0"
    assert kv.comparison(report, report)[0]["status"] == "not_comparable"


def test_uncalibrated_clock_frequency_changes_are_not_comparable():
    before = benchmark_report()
    after = copy.deepcopy(before)
    after["guests"][0]["clock"]["frequency"] *= 2
    assert kv.comparison(before, after)[0]["status"] == "not_comparable"


@pytest.mark.parametrize(
    "damage", ["failed", "missing_batch", "clock", "count", "cpu", "version", "completion", "reason"]
)
def test_invalid_saved_measurements_are_not_comparable(damage):
    before = benchmark_report()
    after = copy.deepcopy(before)
    guest = after["guests"][0]
    if damage == "failed":
        guest["status"] = "failed"
    elif damage == "missing_batch":
        guest["batches"].pop()
    elif damage == "clock":
        guest["clock"]["frequency"] = 0
    elif damage == "count":
        guest["batches"][1]["operations"] = 8
    elif damage == "cpu":
        guest["batches"][0]["cpu"] = 1
    elif damage == "version":
        guest["version"] = 2
    elif damage == "reason":
        guest["completion"]["reason"] = "invalid_sample"
    else:
        guest["completion"] = None
    assert kv.comparison(before, after)[0]["status"] == "not_comparable"


def test_unfinished_or_duplicate_reports_are_rejected():
    report = benchmark_report()
    report["finalized"] = False
    with pytest.raises(ValueError):
        kv.comparison(report, report)
    report["finalized"] = True
    report["guests"] *= 2
    with pytest.raises(ValueError):
        kv.comparison(report, report)


@pytest.mark.parametrize("change", ["cpus", "governor", "accelerator"])
def test_environment_changes_are_not_comparable(change):
    before = benchmark_report()
    before["comparison_environment"]["host"] = {"cpu_governors": {"8": "ondemand"}}
    after = copy.deepcopy(before)
    if change == "cpus":
        after["comparison_environment"]["settings"]["cpus"] = 8
    elif change == "accelerator":
        before["comparison_environment"]["accelerator"] = "tcg"
        after["comparison_environment"]["accelerator"] = "kvm"
    else:
        after["comparison_environment"]["host"]["cpu_governors"]["8"] = "performance"
    assert kv.comparison(before, after)[0]["status"] == "not_comparable"


@pytest.mark.parametrize("diagnostic", ["[P] KERNEL PAGE FAULT: no mapping for addr=0x800000000000", ""])
def test_arm64_fault_selftest_reports_require_evidence(tmp_path, monkeypatch, python_command, diagnostic):
    workload, case = "self.fault", "kernel_page_fault"
    records = [
        event(workload, "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000),
        event(workload, "catalog", case=case),
        event(workload, "worker", cpu=0, affinity=1),
        event(workload, "case_start", case=case),
        event(workload, "fatal", case=case, kind="panic"),
    ]
    serial = "".join(f"@@MOSS {json.dumps(record)}\n" for record in records) + diagnostic
    script = f"import time\nprint({serial!r}, flush=True)\ntime.sleep(30)"
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_args, **_kwargs: python_command(script))
    monkeypatch.setattr(kv, "capture_failure", lambda *_args: {})
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    settings = dict(cpus=4, memory_mib=2048, warmup=1, samples=2, order=0, startup_timeout=30, case_timeout=0.1)
    result = kv.run_guest(cfg, workload, tmp_path / "guest", settings, 0)
    kv.write_reports({"guests": [result]}, tmp_path)

    guest = json.loads((tmp_path / "results.json").read_text())["guests"][0]
    node = ET.parse(tmp_path / "junit.xml").find(".//testcase[@name='kernel_page_fault']")
    assert node is not None
    if diagnostic:
        assert (guest["status"], guest["observed"]) == ("passed", "fault")
        assert list(node) == []
    else:
        assert (guest["status"], guest["observed"]) == ("error", "case_timeout")
        assert node.find("error[@message='case_timeout']") is not None
    assert guest["expected"] == "fault"


def test_junit_preserves_failed_and_unstarted_cases(tmp_path):
    report = {
        "guests": [
            dict(
                workload="mm",
                status="failed",
                expected="pass",
                observed="assertion",
                cases=[{"name": "orders_alignment", "status": "failed"}, {"name": "reuse", "status": "not_run"}],
            )
        ],
        "not_run": ["vfs"],
    }
    kv.write_reports(report, tmp_path)
    xml = ET.parse(tmp_path / "junit.xml")
    assert len(xml.findall(".//failure")) == 1
    assert len(xml.findall(".//skipped")) == 1 + len(kv.CATALOG["vfs"])
    assert json.loads((tmp_path / "results.json").read_text()) == report


@pytest.mark.parametrize(
    "mode",
    [
        "early_exit",
        "malformed",
        "timeout",
        "ignore_term",
        "cancel",
        "launch_failure",
        "complete",
        "duplicate_end",
        "capture_error",
    ],
)
def test_host_child_lifecycle_reaps_every_spawn(monkeypatch, tmp_path, mode):
    prefix = ""
    if mode in ("timeout", "ignore_term", "cancel", "complete", "duplicate_end", "capture_error"):
        records = [
            event("mm", "ready", detected_cpus=4, online_mask=15, work_mask=15, ram_bytes=2**31, managed_pages=500000)
        ]
        records += [event("mm", "catalog", case=name) for name in kv.CATALOG["mm"]]
        records += [event("mm", "worker", cpu=0, affinity=1)]
        if mode in ("complete", "duplicate_end"):
            for name in kv.CATALOG["mm"]:
                records += [
                    event("mm", "case_start", case=name),
                    event("mm", "case_end", case=name, passed=1, failed=0),
                ]
            records += [event("mm", "end", completed=len(kv.CATALOG["mm"]), selected=len(kv.CATALOG["mm"]), failed=0)]
            if mode == "duplicate_end":
                records += [records[-1]]
        else:
            records += [event("mm", "case_start", case=kv.CATALOG["mm"][0])]
        prefix = "".join(f"print({('@@MOSS ' + json.dumps(record))!r}, flush=True);" for record in records)
    if mode == "ignore_term":
        prefix = "import signal;signal.signal(signal.SIGTERM, signal.SIG_IGN);" + prefix
    script = prefix + (
        "import time;time.sleep(30)" if prefix else "print('@@MOSS invalid')" if mode == "malformed" else "pass"
    )
    args = [sys.executable, "-c", script, "stdio,id=char0,mux=on,signal=off", "-mon", "placeholder"]
    if mode == "launch_failure":
        args[0] = str(tmp_path / "missing-qemu")
    if mode == "cancel":
        original_sleep = kv.time.sleep
        interrupted_once = False

        def interrupted(_seconds):
            nonlocal interrupted_once
            if not interrupted_once:
                interrupted_once = True
                raise KeyboardInterrupt
            original_sleep(_seconds)

        monkeypatch.setattr(kv.time, "sleep", interrupted)
    monkeypatch.setattr(kv, "build_qemu_args", lambda *_args, **_kwargs: args)
    children = []
    original = subprocess.Popen

    def spawn(*args, **kwargs):
        child = original(*args, **kwargs)
        children.append(child)
        return child

    monkeypatch.setattr(kv.subprocess, "Popen", spawn)
    captures = []

    def capture(_cfg, process, _sockets, _directory, _cpus, _gdb):
        # Malformed guests may already have exited after writing their evidence.
        if mode != "malformed":
            assert process.poll() is None
        captures.append(process.pid)
        if mode == "capture_error":
            raise OSError("capture failed")
        return {"status": "captured"}

    monkeypatch.setattr(kv, "capture_failure", capture)
    cfg = Artifacts(tmp_path / "manifest.json", "ARM64", "linux-image", {}, {})
    # This checks post-startup timeout/reaping, not Python launch latency under
    # concurrent cross-compilation. Keep the case and termination deadlines tight.
    settings = dict(
        cpus=4, memory_mib=2048, warmup=1, samples=2, order=0, startup_timeout=30, case_timeout=0.1, guest_timeout=35
    )
    result = kv.run_guest(cfg, "mm", tmp_path / "guest", settings, 0)
    assert result["status"] == ("passed" if mode == "complete" else "error")
    if mode == "complete":
        assert result["termination"] == "protocol_end"
    assert all(child.poll() is not None for child in children)
    assert Path(result["serial_log"]).exists()
    if mode in ("timeout", "ignore_term", "capture_error"):
        assert result["observed"] == "case_timeout"
        assert result["cases"][0]["elapsed_seconds"] >= 0.1
        if mode == "ignore_term" and sys.platform != "win32":
            assert result["elapsed_seconds"] - result["cases"][0]["elapsed_seconds"] >= 2
        assert result["cases"][1]["status"] == "not_run"
        assert "elapsed_seconds" not in result["cases"][1]
        assert captures
        assert result["diagnostics"]["status"] == ("error" if mode == "capture_error" else "captured")
    if mode == "cancel":
        assert result["observed"] == "cancelled"
        assert not captures
    if mode == "complete":
        assert not captures and result["diagnostics"]["status"] == "not_needed"


def test_timeout_selftest_does_not_hide_an_unrelated_panic():
    state = ready("self.timeout")
    emit(state, "case_start", case=state.expected[0])
    emit(state, "fatal", case=state.expected[0], kind="timeout")
    assert state.outcome(None, "case_timeout", b"[P] allocator corrupted") == ("error", "unexpected_kernel_panic")


def test_counter_calibration_must_match_raw_reference_samples():
    state = ready("bench.allocate")
    emit(state, "case_start", case=state.workload)
    emit(state, "clock", source="pit.channel0", frequency=1193182, uncertainty_ppm=1000)
    for i in range(2):
        emit(state, "calibration", index=i, ticks=20000, reference_ticks=20000, reference_frequency=1193182)
    with pytest.raises(ValueError, match="inconsistent PIT"):
        emit(state, "calibration", index=2, ticks=40000, reference_ticks=20000, reference_frequency=1193182)
