"""Check the two CloneRecoverBase records without exporting their packages."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import artifacts


def main():
    engine, first, second, node = sys.argv[1:]
    _, storage, worktrees = artifacts.project_paths()
    with artifacts.lease(storage / "build", shared=True) as build_lock:
        with artifacts.decompile_scope(storage / "decompile", "clone-recovery-test") as (scope, _):
            scratch = Path(tempfile.mkdtemp(prefix="run-", dir=scope))
            try:
                for sample, entity, method in [(first, 437873, 438321), (second, 183089, 183543)]:
                    selection = scratch / f"{entity}.txt"
                    selection.write_text(f"{entity}\n")
                    output = scratch / str(entity)
                    result = subprocess.run([engine, sample, str(output), "--workers", "8",
                        "--entities", str(selection), "--debug-artifacts", "--require-complete"],
                        capture_output=True, text=True)
                    assert result.returncode == 3, result.stderr
                    records = json.loads((output / "manifest.json").read_text())["records"]
                    assert len(records) == 1 and records[0]["entity"] == entity
                    record = records[0]
                    assert record["source_status"] == 5 and record["source_approximate"]
                    assert not record["source_complete"] and not record["executable"]
                    assert not record.get("source_omitted_members")
                    choices = record["source_conditional_bindings"]
                    assert len(choices) == 1
                    choice = choices[0]
                    assert choice["method"] == method and choice["approximation_read_pc"] == 4105
                    assert choice["approximation"] == "ordinary-lexical-bindings"
                    assert choice["frame_slot_range"] == {
                        "pc": 4105, "creator": method, "creation_pc": 411, "slot": 1, "slots": 1}
                    source = output / record["approximate_source"]
                    positions = json.loads((output / record["method_positions"]).read_text())["positions"]
                    assert not any(row["origin_kind"] == "recovery_gap" for row in positions)
                    assert any(row["method"] == method and row.get("pc", 0) > 4105 for row in positions)
                    subprocess.run([node, "--check", str(source)], check=True)
                    subprocess.run([node, str(ROOT / "tests/integration/clone_recovery_approximate.mjs"),
                                    str(source)], check=True)
                build_lock.close()
                print("Both CloneRecoverBase records have full approximate bodies with retained slot-range evidence")
            finally:
                shutil.rmtree(scratch)
                artifacts.trim_decompile(storage / "decompile", worktrees=worktrees)


if __name__ == "__main__":
    main()
