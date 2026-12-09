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

        assert "decompile" in run().stdout
        assert "inspect" in run("--help").stdout
        assert "--output" in run("help", "decompile").stdout
        assert "--json" in run("inspect", "-h").stdout
        assert re.fullmatch(r"abcd (?:[0-9a-f]{12,40}|source-archive)\n", run("--version").stdout)
        assert "Kind: dynamic" in run("inspect", sample.name).stdout
        report = json.loads(run("inspect", "--json", "--", "-sample.abc").stdout)
        assert report["kind"] == "dynamic"
        assert report["size_bytes"] == fixture.stat().st_size
        assert re.fullmatch(r"\d+\.\d+\.\d+\.\d+", report["abc_version"])

        args = ("--workers", "8", "--debug-artifacts")
        new = json.loads(run("decompile", "--output=explicit", sample.name, "--json", *args).stdout)
        old = json.loads(run(sample.name, "legacy", *args).stdout)
        assert new["counts"] == old["counts"]

        def artifacts(directory):
            return {path.relative_to(directory): path.read_bytes()
                    for path in directory.rglob("*") if path.is_file()}

        explicit = artifacts(root / "explicit")
        assert "manifest.json" in {path.as_posix() for path in explicit}
        assert explicit == artifacts(root / "legacy")

        default = root / "应用 sample.decompiled"
        result = run("decompile", sample.name, "-j", "8")
        assert f"Output: {default.name}" in result.stdout
        assert "complete" in result.stdout
        assert any(default.rglob("*.mjs"))
        assert not (default / "manifest.json").exists()
        assert "-o" in run("decompile", sample.name, status=1).stderr
        assert "--workers" in run("decompile", sample.name, "-j", "9", status=2).stderr
        assert "--output" in run("decompile", sample.name, "-o", status=2).stderr
        assert "cannot open input" in run("decompile", "missing.abc", status=1).stderr
        run("decompile", "-odash/", "-j8", "--", "-sample.abc")
        assert artifacts(root / "dash") == artifacts(default)

        (root / "invalid.abc").write_bytes(b"invalid ABC")
        invalid = json.loads(run("inspect", "--json", "invalid.abc", status=1).stdout)
        assert invalid["kind"] == "invalid"


if __name__ == "__main__":
    main()
