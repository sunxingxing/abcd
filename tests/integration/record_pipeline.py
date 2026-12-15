# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Check ordered export and artifact identity across independent record workers."""
import json
import os
import re
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

tool, compiler = sys.argv[1:]
env = os.environ.copy()
env.pop("ABCD_DEBUG_ARTIFACTS", None)


def files(root):
    return {p.relative_to(root): p.read_bytes() for p in root.rglob("*") if p.is_file()}


with TemporaryDirectory() as scratch:
    root = Path(scratch)
    inputs = []
    for i in range(24):
        name = f"parallel_{i:02d}"
        source = root / f"{name}.js"
        body = "input += 1;" * (i % 8)
        source.write_text(f"export function value(input) {{ {body} return input + {i}; }}\n")
        inputs.append(f"{source};{name};module;{source.name};workers")
    entries = root / "entries"
    entries.write_text("\n".join(inputs) + "\n")
    abc = root / "batch.abc"
    subprocess.run([compiler, "--module", "--merge-abc", "--extension=js",
                    f"--output={abc}", f"@{entries}"], check=True)
    for mode, options in (("source", []), ("debug", ["--debug-artifacts"])):
        trees = []
        calls = []
        for count in (1, 8):
            out = root / f"{mode}-{count}"
            result = subprocess.run([tool, abc, out, "--workers", str(count), "--performance-summary", *options],
                                    check=True, env=env, capture_output=True, text=True)
            report = json.loads(result.stdout)
            assert report["workers"] == count, report
            performance = report["performance"]
            assert performance["io_workers"] == performance["coordinator_threads"] == 1
            assert performance["source_index_builds"] == 1
            assert performance["record_schedule"] == ("input_order" if count == 1 else "bytecode_buckets")
            assert performance["record_schedule_wall_ns"] >= 0
            assert performance["workers"] == count and performance["writer_work_ns"] > 0
            assert performance["source_bytes"] > 0 and performance["peak_output_bytes"] > 0
            calls.append({phase: values["calls"] for phase, values in performance["phases"].items()})
            trees.append(files(out))
        assert trees[0] == trees[1] and calls[0] == calls[1], mode
    for policy in ("auto", "balanced", "performance", "efficiency"):
        out = root / policy
        result = subprocess.run([tool, "d", abc, "-o", out, f"--cpu-policy={policy}", "--performance-summary"],
                                check=True, env={**env, "ABCD_CACHE_DIR": "off"}, capture_output=True, text=True)
        report = json.loads(result.stdout)
        cpu = report["performance"]["cpu"]
        print(policy, report["workers"], cpu, report["performance"]["record_schedule_wall_ns"])
        assert cpu["policy"] == policy and report["recovery"]["complete"] == len(inputs)
        assert report["performance"]["coordinator_threads"] == report["performance"]["io_workers"] == 1
        assert sum(cpu[k + "_claims"] for k in ("performance", "efficiency", "system")) == report["recovery"]["selected"]
        p, e = cpu["performance_cores"], cpu["efficiency_cores"]
        assert not cpu["coordinator_efficiency_applied"] and not cpu["writer_efficiency_applied"]
        assert report["performance"]["source_submit_wait_ns"] >= 0
        if policy == "auto":
            assert cpu["mechanism"] == "system"
            assert report["workers"] == min(cpu["available_threads"], report["recovery"]["selected"])
        elif p and e:
            count = {"balanced": p + e,
                     "performance": p, "efficiency": e}[policy]
            assert report["workers"] == min(count, report["recovery"]["selected"])
            if policy == "performance":
                assert cpu["efficiency_workers"] == 0
            if policy == "efficiency":
                assert cpu["performance_workers"] == 0
    # Exercise opposite ends of the queue with the same worker count,
    # original manifest order and cache settings as the eight-worker run.
    for policy in ("performance", "efficiency"):
        out = root / f"debug-{policy}"
        subprocess.run([tool, abc, out, "-j8", "--cpu-policy", policy, "--debug-artifacts"],
                       check=True, env=env, capture_output=True)
        assert files(out) == files(root / "debug-8")
    release = files(root / "source-1")
    assert len(release) == len(inputs) and all(p.suffix == ".mjs" for p in release)
    manifest = json.loads((root / "debug-8/manifest.json").read_bytes())
    records = [row for row in manifest["records"] if row.get("source_complete")]
    assert len(records) == len(inputs)
    for row in records:
        debug_source = Path(row["source"])
        assert (root / "debug-8" / debug_source).read_bytes() == release[debug_source.relative_to("sources")]
    entities = root / "selected.txt"
    env["ABCD_CACHE_DIR"] = str(root / "selected-cache")

    def selected(name, rows):
        entities.write_text("".join(f"{row['entity']}\n" for row in rows), encoding="ascii")
        out = root / name
        result = subprocess.run([tool, "d", abc, "-o", out, "-j8", "--performance-summary",
                                 "--entities", entities], check=True, env=env, capture_output=True, text=True)
        report = json.loads(result.stdout)
        assert report["recovery"]["complete"] == len(rows)
        paths = [Path(row["source"]).relative_to("sources") for row in rows]
        assert files(out) == {path: release[path] for path in paths}
        return report

    cold = selected("prime", records[:1])
    assert cold["record_cache_hits"] == 0 and cold["performance"]["source_index_builds"] == 1
    partial = selected("partial", records[:2])
    assert partial["record_cache_hits"] == 1 and partial["performance"]["source_index_builds"] == 1
    assert partial["performance"]["cache_prefetched_bytes"] == cold["performance"]["source_bytes"]
    warm = selected("selected-warm", records[1:2])
    assert warm["record_cache_hits"] == 1 and warm["performance"]["source_index_builds"] == 0
    help_text = subprocess.check_output([tool, "d", "--help"], env=env, text=True)
    limit = int(re.search(r"--workers <n>.*?1 to (\d+)", help_text).group(1))
    assert limit >= 8
    for bad in ("0", str(limit + 1), "8x", "9999999999999999999999"):
        out = root / f"bad-{bad}"
        result = subprocess.run([tool, abc, out, "--workers", bad], env=env, capture_output=True)
        assert result.returncode and not out.exists(), bad
