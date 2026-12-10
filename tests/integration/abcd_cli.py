"""Exercise the installed CLI contract using an existing dynamic ABC fixture."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


def main():
    executable, fixture = (Path(arg).resolve() for arg in sys.argv[1:])
    env = {**os.environ, "ABCD_DEBUG_ARTIFACTS": "0"}

    with tempfile.TemporaryDirectory(prefix="abcd-cli-", dir=Path.cwd()) as work:
        root = Path(work)
        sample = root / "应用 sample.abc"
        shutil.copyfile(fixture, sample)
        shutil.copyfile(fixture, root / "-sample.abc")

        def run(*args, status=0):
            result = subprocess.run(
                [executable, *args], cwd=root, env=env, capture_output=True,
                encoding="utf-8", check=False,
            )
            assert result.returncode == status, (args, result.returncode, result.stdout, result.stderr)
            return result

        top_help = run("--help").stdout
        assert top_help.isascii(), top_help
        assert "d, decompile" in top_help and "inspect" in top_help
        assert run().stdout == top_help
        decompile_help = run("decompile", "--help").stdout
        assert "--output" in decompile_help and "--require-complete" in decompile_help
        assert "--workers" in decompile_help
        assert decompile_help == run("d", "--help").stdout == run("help", "d").stdout
        assert decompile_help == run("help", "decompile").stdout
        inspect_help = run("inspect", "-h").stdout
        assert "--json" in inspect_help
        assert decompile_help in top_help and inspect_help in top_help
        assert re.fullmatch(r"abcd (?:[0-9a-f]{12,40}|source-archive)\n", run("--version").stdout)
        assert "Kind: dynamic" in run("inspect", sample.name).stdout
        report = json.loads(run("inspect", "--json", "--", "-sample.abc").stdout)
        assert report["kind"] == "dynamic"
        assert report["size_bytes"] == fixture.stat().st_size
        assert re.fullmatch(r"\d+\.\d+\.\d+\.\d+", report["abc_version"])

        args = ("--workers", "8", "--debug-artifacts")
        new = json.loads(run("decompile", "--output=explicit", sample.name, "--json",
                             "--require-complete", *args).stdout)
        old = json.loads(run(sample.name, "legacy", "--require-complete", *args).stdout)
        assert new["counts"] == old["counts"]
        assert "recovery" not in old
        assert new["recovery"] == {"selected": 4, "complete": 1, "incomplete": 0,
                                   "approximate": 0, "structural_only": 3, "without_source": 0}

        def artifacts(directory):
            return {path.relative_to(directory): path.read_bytes()
                    for path in directory.rglob("*") if path.is_file()}

        explicit = artifacts(root / "explicit")
        assert "manifest.json" in {path.as_posix() for path in explicit}
        assert Path(".manifest-rows") not in explicit
        assert explicit == artifacts(root / "legacy")
        alias = json.loads(run("d", sample.name, "-o", "alias", "--json", "--require-complete", *args).stdout)
        assert alias["recovery"] == new["recovery"]
        assert explicit == artifacts(root / "alias")

        unicode_input = root / "输入 文件" / "应用 𠀀.abc"
        unicode_input.parent.mkdir()
        shutil.copyfile(sample, unicode_input)
        inspected = json.loads(run("inspect", "--json", unicode_input).stdout)
        assert Path(inspected["input"]) == unicode_input
        assert f"Input: {unicode_input}" in run("inspect", unicode_input).stdout
        unicode_debug = root / "输出 目录" / "调试 𠀀"
        unicode_export = json.loads(run("d", unicode_input, "-o", unicode_debug, "--json", *args).stdout)
        assert Path(unicode_export["output"]) == unicode_debug
        assert unicode_export["recovery"] == new["recovery"]
        assert artifacts(unicode_debug) == explicit

        default = root / "应用 sample.decompiled"
        result = run("d", sample.name, "-j", "8")
        assert f"Output: {default.name}" in result.stdout
        assert "complete" in result.stdout
        assert any(default.rglob("*.mjs"))
        assert not (default / "manifest.json").exists()
        assert "-o" in run("decompile", sample.name, status=1).stderr
        assert "--workers" in run("decompile", sample.name, "-j", "9", status=2).stderr
        assert run("d", sample.name, "-j", "9", status=2).stderr == run(
            "decompile", sample.name, "-j", "9", status=2).stderr
        assert "--output" in run("decompile", sample.name, "-o", status=2).stderr
        assert "cannot open input" in run("decompile", "missing.abc", status=1).stderr
        run("decompile", "-odash/", "-j8", "--", "-sample.abc")
        assert artifacts(root / "dash") == artifacts(default)
        plain = json.loads(run("decompile", sample.name, "-o", "plain", "-j8",
                               "--json", "--require-complete").stdout)
        assert plain["recovery"] == new["recovery"]
        assert artifacts(root / "plain") == artifacts(default)

        # The first shard selects a compiler-only annotation. Strict mode
        # requires at least one complete source file, even with no refusals.
        source_only = run("d", unicode_input, "-o", "没有源码", "-j8", "--shard=0/4", status=3)
        assert "no source files were recovered" in source_only.stderr
        assert "--debug-artifacts" in source_only.stderr
        assert not (root / "没有源码").exists()
        assert not list(root.glob("没有源码.partial.*"))
        unselected = run("d", unicode_input, "-o", "not-selected", "-j8", "--shard=7/8", "--json", status=3)
        unselected_report = json.loads(unselected.stdout)
        assert unselected_report["recovery"]["selected"] == 0
        assert unselected_report["output"] is None
        assert "no records were selected" in unselected.stderr
        assert not (root / "not-selected").exists()
        debug_only = run("decompile", sample.name, "-o", "结构诊断", *args, "--shard=0/4", "--json", status=3)
        assert Path(json.loads(debug_only.stdout)["output"]) == Path("结构诊断")
        assert (root / "结构诊断" / "manifest.json").is_file()

        empty = run("decompile", sample.name, "-o", "empty", "-j8", "--shard=0/4",
                    "--json", "--require-complete", status=3)
        empty_report = json.loads(empty.stdout)
        recovery = empty_report["recovery"]
        assert recovery == {**new["recovery"], "selected": 1, "complete": 0, "structural_only": 1}
        assert empty_report["output"] is None
        assert not (root / "empty").exists()
        assert "--require-complete" in empty.stderr
        legacy_empty = run(sample.name, "legacy-empty", "-j8", "--shard=0/4",
                           "--require-complete", status=3)
        assert "--require-complete" in legacy_empty.stderr
        assert (root / "legacy-empty").is_dir() and not artifacts(root / "legacy-empty")
        assert "--require-complete" in run("inspect", sample.name, "--require-complete", status=2).stderr

        (root / "invalid.abc").write_bytes(b"invalid ABC")
        invalid = json.loads(run("inspect", "--json", "invalid.abc", status=1).stdout)
        assert invalid["kind"] == "invalid"


if __name__ == "__main__":
    main()
