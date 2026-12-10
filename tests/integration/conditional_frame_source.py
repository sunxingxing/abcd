"""Direct record checks for default ordinary-frame approximations."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import artifacts

CASES = {
    "app_history": ("b58b037ac1335adce11886eff1414920.abc", 706882, 707235, 1738, "app_history"),
    "permission": ("c77c94cd6210f1fe2947c9302693e5ce.abc", 24770, 25192, 478, "permission"),
    "shopcart": ("d16ea822a38173e00972a975dedb3f7f.abc", 3816779, 3817230, 627, "config_blacklist"),
    "product_detail": ("d16ea822a38173e00972a975dedb3f7f.abc", 6110940, 6111254, 648, "config_blacklist"),
    "web_message": ("f437b2b5b34c5ce33b37b1acbb22b3fd.abc", 1889231, 1889607, 633, "web_message"),
    "aix_cloud": ("modules.abc", 9703209, 9703882, 9638, "aix_cloud"),
}

def verify(output, case, node):
    _, entity, method, pc, harness = CASES[case]
    records = json.loads((output / "manifest.json").read_text())["records"]
    assert len(records) == 1 and records[0]["entity"] == entity
    record = records[0]
    assert record["source_status"] == 5 and record["source_approximate"]
    assert not record["source_complete"] and not record["executable"]
    assert not record.get("source_omitted_members")
    assert "incomplete_source" not in record
    choices = record["source_conditional_bindings"]
    assert len(choices) == 1
    choice = choices[0]
    assert method is None or choice["method"] == method
    assert choice["approximation"] == "ordinary-lexical-bindings"
    assert choice["approximation_join_pc" if case == "shopcart" else "approximation_read_pc"] == pc
    positions = json.loads((output / record["method_positions"]).read_text())["positions"]
    assert not any(row["origin_kind"] == "recovery_gap" for row in positions)
    source = output / record["approximate_source"]
    subprocess.run([node, "--input-type=module", "--check"], input=source.read_bytes(), check=True)
    subprocess.run([node, str(ROOT / f"tests/integration/{harness}_approximate.mjs"), str(source)], check=True)
    return record


def main():
    engine, case, node = sys.argv[1:]
    sample, entity, *_ = CASES[case]
    if not (ROOT / "samples/abc/dynamic" / sample).is_file():
        print(f"Missing optional corpus input: {sample}")
        sys.exit(77)
    _, storage, worktrees = artifacts.project_paths()
    with artifacts.lease(storage / "build", shared=True) as build_lock:
        with artifacts.decompile_scope(storage / "decompile", f"conditional-frame-{case}") as (scope, _):
            scratch = Path(tempfile.mkdtemp(prefix="run-", dir=scope))
            try:
                selection = scratch / "entities.txt"
                selection.write_text(f"{entity}\n")
                output = scratch / "record"
                result = subprocess.run([engine, str(ROOT / "samples/abc/dynamic" / sample), str(output),
                    "--workers", "8", "--entities", str(selection), "--debug-artifacts", "--require-complete"],
                    capture_output=True, text=True)
                build_lock.close()
                assert result.returncode == 3, result.stderr
                verify(output, case, node)
            finally:
                shutil.rmtree(scratch)
                artifacts.trim_decompile(storage / "decompile", worktrees=worktrees)

if __name__ == "__main__":
    main()
