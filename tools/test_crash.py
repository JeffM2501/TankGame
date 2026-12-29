#!/usr/bin/env python3
"""Crashes the real server (and client) in every way and checks the reports.

    python tools/test_crash.py [FOLDER]      (default: this system's Release build)

Each crash must end the program with an error and leave a log and a report
(on Windows a minidump too) in a folder of its own.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = os.name == "nt"
KINDS = {
    "access": "bad memory access",
    "throw": "uncaught exception: a test crash",
    "abort": "abort() called",
    "overflow": "stack overflow" if WINDOWS else "bad memory access",
    "thread": "uncaught exception: a test crash on a thread",
}


def crash(program: Path, args: list[str], kind: str, logs: Path) -> list[str]:
    r = subprocess.run([str(program), *args, "--test-crash", kind], capture_output=True, timeout=60,
                       env={**os.environ, "TANKGAME_LOGS": str(logs)})
    files = sorted(p.name for p in logs.iterdir()) if logs.is_dir() else []
    problems = [] if r.returncode else ["it ended as if nothing had happened"]
    for suffix in (".log", ".crash.txt") + ((".dmp",) if WINDOWS else ()):
        if sum(f.endswith(suffix) for f in files) != 1:
            problems.append(f"not one {suffix}: {files}")
    if problems:
        return problems + [r.stderr.decode(errors="replace")[-500:]]
    report = next(logs.glob("*.crash.txt")).read_text(encoding="utf-8")
    if KINDS[kind] not in report:
        problems.append(f"no '{KINDS[kind]}' in the report:\n{report[:600]}")
    if not report.startswith(f"TankGame {program.stem} "):
        problems.append(f"no heading:\n{report[:200]}")
    if report.partition("Call stack")[2].count(program.stem) < (2 if kind != "thread" else 1):
        problems.append(f"no call stack:\n{report}")
    if WINDOWS and next(logs.glob("*.dmp")).read_bytes()[:4] != b"MDMP":
        problems.append("the minidump isn't one")
    return problems


def main() -> int:
    system = "windows" if WINDOWS else "linux"
    folder = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "bin" / f"{system}-Release"
    failed = 0
    for name, args in (("server", ["--no-auth"]), ("client", ["--offline", "--no-sound"])):
        program = folder / (name + (".exe" if WINDOWS else ""))
        if not program.exists():
            print(f"{name}: not built, skipped")
            continue
        for kind in KINDS:
            with tempfile.TemporaryDirectory(prefix="tankgame-crash-") as tmp:
                problems = crash(program, args, kind, Path(tmp) / "logs é")
            print(f"{name} {kind}: {'FAILED: ' + chr(10).join(problems) if problems else 'ok'}")
            failed += bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
