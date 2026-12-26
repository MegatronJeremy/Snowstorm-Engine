#!/usr/bin/env python3
"""Tests for smoke-test.py's hang watchdog, device-lost marker and crash report (no GPU). Run directly or under pytest."""
import importlib.util
import inspect
import sys
from pathlib import Path

_spec = importlib.util.spec_from_file_location("smoke_test", Path(__file__).resolve().parent / "smoke-test.py")
st = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(st)

PY = sys.executable


def test_device_lost_is_an_error_marker():
    hits = st.scan_output("[info] ok\n[warning] vkQueueSubmit returned VK_ERROR_DEVICE_LOST\n", st.ERROR_MARKERS)
    assert len(hits) == 1


def test_clean_run_returns_output():
    rc, out, reason = st.run_with_watchdog([PY, "-c", "print('hello')"], ".", {}, 20, 10)
    assert rc == 0 and "hello" in out and reason is None


def test_silent_process_is_killed_on_stall():
    rc, out, reason = st.run_with_watchdog([PY, "-c", "import time; print('x', flush=True); time.sleep(60)"],
                                           ".", {}, 30, 2)
    assert reason and "no output" in reason


def test_wall_clock_timeout_kills():
    code = "import time\nwhile True:\n print('y', flush=True); time.sleep(0.2)"
    rc, out, reason = st.run_with_watchdog([PY, "-c", code], ".", {}, 2, 0)
    assert reason and "timed out" in reason


EVENTS = """Event[0]
  Source: Application Error
  Description: 
Faulting application name: Other.exe, version: 0.0.0.0, time stamp: 0x1
Faulting module name: other.dll, version: 1.0.0.0, time stamp: 0x2
Exception code: 0xc0000409
Fault offset: 0x1

Event[1]
  Source: Application Error
  Description: 
Faulting application name: Snowstorm-Pong.exe, version: 0.0.0.0, time stamp: 0x6950
Faulting module name: MSVCP140.dll, version: 14.36.32532.0, time stamp: 0x04f9
Exception code: 0xc0000005
Fault offset: 0x0000000000012f58
Faulting process id: 0x2F5C
"""


def test_crash_site_is_taken_from_the_entry_of_that_exe():
    assert st.parse_crash_site(EVENTS, "Snowstorm-Pong.exe") == (
        "Faulting module name: MSVCP140.dll, Exception code: 0xc0000005, Fault offset: 0x0000000000012f58")
    assert st.parse_crash_site(EVENTS, "Snowstorm-Editor.exe") is None


def test_only_exception_statuses_count_as_crashes():
    assert st.is_crash_code(3221225477)
    assert not st.is_crash_code(1) and not st.is_crash_code(None) and not st.is_crash_code(-9)


def test_nonzero_exit_prints_the_last_output(tmp_path, capsys, monkeypatch):
    monkeypatch.setattr(st, "run_with_watchdog", lambda *args: (3, "booting\nlast words\n", None))
    ok = st.run_target("X", Path(PY), tmp_path, 1, 1, False, None, False, None, 0, 0, {})
    out = capsys.readouterr().out
    assert not ok and "FAIL: exit code 3" in out and "last words" in out and "crash site" not in out


if __name__ == "__main__":
    for n, f in list(globals().items()):
        if n.startswith("test_"):
            if not inspect.signature(f).parameters:
                f()
                print("ok", n)
