"""Recover the whole loadActivities body with an explicit frame approximation."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import artifacts


def main():
    engine, sample, node = sys.argv[1:]
    _, storage, worktrees = artifacts.project_paths()
    exports = storage / "decompile"
    with artifacts.lease(storage / "build", shared=True) as build_lock:
        with artifacts.decompile_scope(exports, "recent-activity-prefix-test") as (scope, _):
            scratch = Path(tempfile.mkdtemp(prefix="run-", dir=scope))
            try:
                entities = scratch / "entities.txt"
                entities.write_text("6753416\n")
                output = scratch / "record"
                result = subprocess.run([
                    engine, sample, str(output), "--workers", "8", "--entities", str(entities),
                    "--debug-artifacts", "--require-complete",
                ], capture_output=True, text=True)
                assert result.returncode == 3, result.stderr
                records = json.loads((output / "manifest.json").read_text())["records"]
                assert len(records) == 1 and records[0]["entity"] == 6753416
                recovered = records[0]
                assert recovered.get("source_approximate") and not recovered["source_complete"], (
                    result.stderr, recovered.get("source_failure"), recovered.get("source_omitted_members")
                )
                assert not recovered["executable"] and not recovered.get("source_omitted_members")
                assert "approximate_source" in recovered and "incomplete_source" not in recovered
                recovered_source = output / recovered["approximate_source"]
                full = recovered_source.read_bytes()
                assert b'async loadActivities($arg0 = "init")' in full
                assert b"APPROXIMATE" in full and b"UNRECOVERED" not in full and b"INCOMPLETE" not in full
                choices = recovered["source_conditional_bindings"]
                assert len(choices) == 1 and choices[0]["method"] == 6755845
                assert choices[0]["approximation"] == "ordinary-lexical-bindings"
                assert choices[0]["approximation_read_pc"] == 97901
                mapping = json.loads((output / recovered["method_positions"]).read_text())["positions"]
                assert not any(p["origin_kind"] == "recovery_gap" for p in mapping)
                pcs = {p["pc"] for p in mapping if p["method"] == 6755845 and p["origin_kind"] == "instruction"}
                assert 97901 in pcs and max(pcs) > 98214
                subprocess.run([node, "--check", str(recovered_source)], check=True)
                subprocess.run([node, str(ROOT / "tests/integration/recent_activity_approximate.mjs"),
                                str(recovered_source)], check=True)
                plain = scratch / "plain"
                result = subprocess.run([
                    engine, sample, str(plain), "--workers", "8", "--entities", str(entities),
                    "--require-complete",
                ], capture_output=True, text=True, env={**os.environ, "ABCD_DEBUG_ARTIFACTS": "0"})
                build_lock.close()
                assert result.returncode == 3, result.stderr
                assert not (plain / "manifest.json").exists()
                assert (plain / Path(recovered["approximate_source"]).relative_to("sources")).read_bytes() == full
                print("loadActivities: default approximate body, tail and plain export verified")
            finally:
                shutil.rmtree(scratch)
                artifacts.trim_decompile(exports, worktrees=worktrees)


if __name__ == "__main__":
    main()
