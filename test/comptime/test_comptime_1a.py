#!/usr/bin/env python3
"""Verifies comptime step 1a: a free-function call is accepted as an array size.

Three cases:
  positive -- `int[one()]` accepts index 41, so the size is at least 42.
  overflow -- index 42 is rejected, so the size is at most 42.
  negative -- `int[inc(1)]` is diagnosed, not crashed on.

Together the first two pin the size to exactly 42.
Exit code 0 means every case behaved as expected.
"""

import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

POSITIVE = """\
comptime int one() { return 42; }

void main() {
    int[one()] buf;
    buf[41] = 7;
    assert(buf[41] == 7);
}
"""

OVERFLOW = """\
comptime int one() { return 42; }

void main() {
    int[one()] buf;
    buf[42] = 1;
}
"""

NEGATIVE = """\
int inc(int x) { return x + 1; }

void main() {
    int[inc(1)] buf;
}
"""

# A crash surfaces as a negative code (POSIX signal) or a large unsigned
# NTSTATUS (Windows). Anything else is a normal compiler exit.
CRASH_FLOOR = 0xC0000000


def is_crash(code: int) -> bool:
    return code < 0 or code >= CRASH_FLOOR


def run_case(cx, workdir, name, source, execute=True):
    path = workdir / f"{name}.cx"
    path.write_text(source, encoding="utf-8")
    cmd = [cx, "run", str(path)] if execute else [cx, str(path), "-o", str(workdir / f"{name}.exe")]
    proc = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return proc.returncode, (proc.stdout + proc.stderr).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cx", required=True, help="path to the cx executable")
    args = parser.parse_args()

    cx = str(Path(args.cx).resolve())
    failures = []

    with tempfile.TemporaryDirectory(prefix="comptime-1a-") as tmp:
        workdir = Path(tmp)

        code, output = run_case(cx, workdir, "positive", POSITIVE)
        if is_crash(code):
            failures.append(f"positive case crashed (exit {code})\n{output}")
        elif code != 0:
            failures.append(f"positive case exited {code}, expected 0\n{output}")

        code, output = run_case(cx, workdir, "overflow", OVERFLOW, execute=False)
        if is_crash(code):
            failures.append(f"overflow case crashed (exit {code})\n{output}")
        elif code != 0:
            failures.append(f"overflow case failed to compile (exit {code})\n{output}")
        elif "array size is 42" not in output:
            failures.append(
                "overflow case did not report the folded size as 42; the "
                f"comptime call did not fold\n{output}"
            )

        code, output = run_case(cx, workdir, "negative", NEGATIVE)
        if is_crash(code):
            failures.append(
                f"negative case crashed (exit {code}) instead of diagnosing; the "
                f"predicate admitted a call the evaluator cannot handle\n{output}"
            )
        elif code == 0:
            failures.append(f"negative case compiled cleanly, expected a diagnostic\n{output}")
        elif "constant" not in output.lower():
            failures.append(f"negative case failed without a constant-expression diagnostic\n{output}")

    if failures:
        print("FAIL")
        for item in failures:
            print(f"\n--- {item}")
        return 1

    print("PASS: size pinned to 42; non-constant argument rejected with a diagnostic")
    return 0


if __name__ == "__main__":
    sys.exit(main())
