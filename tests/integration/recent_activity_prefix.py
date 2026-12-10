"""Keep verified loadActivities source while its physical frame join is unresolved."""

import json
from pathlib import Path
import re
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
                build_lock.close()
                assert result.returncode == 3, result.stderr
                records = json.loads((output / "manifest.json").read_text())["records"]
                assert len(records) == 1 and records[0]["entity"] == 6753416
                record = records[0]
                assert record["source_status"] == 4 and not record["source_complete"]
                assert not record["executable"] and not record.get("source_omitted_members")
                source = output / record["incomplete_source"]
                data = source.read_bytes()
                assert re.search(rb'async loadActivities\([^\n]*= "init"\)', data)
                positions = json.loads((output / record["method_positions"]).read_text())["positions"]
                gaps = [p for p in positions if p["origin_kind"] == "recovery_gap"]
                assert len(gaps) == 1 and gaps[0]["method"] == 6755845 and gaps[0]["pc"] == 97901
                gap = gaps[0]
                assert data[gap["begin"][0]:gap["end"][0]] == b"/* UNRECOVERED: unresolved binding; PC 97901 */"
                # Partial bodies intentionally discard their full-body source receipt.
                assert not any(p["method"] == 6755845 and p["origin_kind"] == "instruction" for p in positions)
                subprocess.run([node, "--check", str(source)], check=True)
                print("loadActivities retained with its default signature and one explicit frame-selection gap")
            finally:
                shutil.rmtree(scratch)
                artifacts.trim_decompile(exports, worktrees=worktrees)


if __name__ == "__main__":
    main()
