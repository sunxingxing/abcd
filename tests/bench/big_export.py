"""Gate the pinned big.abc export on elapsed time, kernel RSS and every output byte.

Usage: python3 tests/bench/big_export.py ABC_STRUCTURE BIG_ABC VERIFIED_TREE OUTPUT_ROOT
The two child processes share no decompiler state. OS file caches are untouched.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time

SHA256 = "d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242"
EXPECTED = {"written": 13964, "incomplete": 1, "skipped": 9}
LIMIT_BYTES = 1_000_000_000
# Original verified source-only export on the pinned corpus. See the serial
# baseline in docs/design/performance-regressions.md.
BASELINE_RSS_BYTES = 290_865_152
MAX_RSS_BYTES = min(LIMIT_BYTES, BASELINE_RSS_BYTES * 13 // 10)


def digest(path):
    checksum = hashlib.sha256()
    with path.open("rb") as source:
        while block := source.read(1024 * 1024):
            checksum.update(block)
    return checksum.digest()


def contents(tree):
    return {p.relative_to(tree): digest(p) for p in tree.rglob("*") if p.is_file()}


def compare_output(expected, root, workers):
    actual = contents(root / str(workers))
    missing = expected.keys() - actual.keys()
    extra = actual.keys() - expected.keys()
    changed = {key for key in expected.keys() & actual.keys() if expected[key] != actual[key]}
    print(f"{workers} workers: {len(missing)} missing, {len(extra)} extra, {len(changed)} changed",
          flush=True)
    if not (missing or extra or changed):
        return True
    differences = {kind: sorted(path.as_posix() for path in paths) for kind, paths in
                   (("missing", missing), ("extra", extra), ("changed", changed))}
    (root / f"{workers}-differences.json").write_text(json.dumps(differences, indent=2) + "\n")
    return False


def main():
    tool, abc, reference, root = (Path(arg).resolve() for arg in sys.argv[1:])
    if digest(abc).hex() != SHA256:
        raise SystemExit("the input differs from the pinned big.abc")
    expected = contents(reference)
    if len(expected) != EXPECTED["written"] + EXPECTED["incomplete"]:
        raise SystemExit("the verified tree does not contain the expected source files")
    root.mkdir(exist_ok=False)
    env = os.environ.copy()
    env.pop("ABCD_DEBUG_ARTIFACTS", None)
    failures = []
    for workers, seconds in ((8, 60), (1, 180)):
        target = root / str(workers)
        with (root / f"{workers}.json").open("wb") as report, (root / f"{workers}.log").open("wb") as errors:
            start = time.monotonic()
            with subprocess.Popen([tool, abc, target, "--workers", str(workers)],
                                  stdout=report, stderr=errors, env=env) as child:
                _, status, usage = os.wait4(child.pid, 0)
                elapsed = time.monotonic() - start
                child.returncode = os.waitstatus_to_exitcode(status)
        rss = usage.ru_maxrss if sys.platform == "darwin" else usage.ru_maxrss * 1024
        if child.returncode or elapsed > seconds or rss > MAX_RSS_BYTES:
            failures.append(workers)
        result = {} if child.returncode else json.loads((root / f"{workers}.json").read_text())
        if result.get("workers") != workers or result.get("counts") != EXPECTED:
            failures.append(workers)
        print(json.dumps({"workers": workers, "elapsed_s": elapsed, "limit_s": seconds,
                          "peak_rss_bytes": rss, "limit_rss_bytes": MAX_RSS_BYTES,
                          "status": child.returncode, "counts": result.get("counts")}), flush=True)
    for workers in (1, 8):
        if not compare_output(expected, root, workers):
            failures.append(workers)
    if failures:
        raise SystemExit(f"big.abc acceptance failed for {sorted(set(failures))}")


if __name__ == "__main__":
    main()
