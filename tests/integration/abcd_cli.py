# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Exercise the installed CLI contract using an existing dynamic ABC fixture."""

from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zlib


def main():
    executable, fixture = (Path(arg).resolve() for arg in sys.argv[1:3])
    diagnostics = len(sys.argv) == 3 or sys.argv[3] == "ON"
    env = {**os.environ, "ABCD_DEBUG_ARTIFACTS": "0", "ABCD_CACHE_DIR": "off"}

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
        assert "d, decompile" in top_help and "i, inspect" in top_help
        assert run().stdout == top_help
        decompile_help = run("decompile", "--help").stdout
        assert "--output" in decompile_help and "--require-complete" in decompile_help
        limits = re.search(r"--workers <n> +Positive compute worker count \(default: (\d+), available logical processors", decompile_help)
        assert limits, decompile_help
        automatic = int(limits.group(1))
        assert automatic >= 1
        assert decompile_help == run("d", "--help").stdout == run("help", "d").stdout
        assert decompile_help == run("help", "decompile").stdout
        inspect_help = run("inspect", "-h").stdout
        assert "--json" in inspect_help and "Alias: abcd i" in inspect_help
        assert inspect_help == run("i", "--help").stdout == run("help", "i").stdout
        assert inspect_help == run("help", "inspect").stdout
        assert decompile_help in top_help and inspect_help in top_help
        for label, meaning in (
            (".mjs", "ES module"), (".cjs", "CommonJS"), (".js", "JavaScript script"),
            (".ets", "ArkTS"), ("manifest.json", "Record status"),
            ("dependencies.json", "Module requests"),
            ("records/*.record.json", "metadata"), ("records/*.d.ts", "without bodies"),
            ("positions/*.entry-positions.json", "Bytecode"),
            ("positions/*.method-positions.json", "Partial"),
        ):
            assert any(line.strip().startswith(label + " ") and meaning in line
                       for line in decompile_help.splitlines()), label
        assert "approximate_source" in decompile_help and "incomplete_source" in decompile_help
        assert "~r0000007b" in decompile_help and "%26" in decompile_help
        version = run("--version").stdout
        assert re.fullmatch(r"abcd \d+\.\d+\.\d+ \((?:[0-9a-f]{12,40}|source-archive)\)\n", version)
        assert run("-V").stdout == version
        before_inspect = set(root.iterdir())
        mismatch = run('i', '--json', sample.name, '--target-profile=arm64', status=2)
        assert json.loads(mismatch.stdout)['error'] == 'profile_requires_native_input'
        inspection = run("inspect", sample.name).stdout
        assert "Kind: dynamic" in inspection and inspection == run("i", sample.name).stdout
        report = json.loads(run("inspect", "--json", "--", "-sample.abc").stdout)
        assert report["kind"] == "dynamic"
        assert report["size_bytes"] == fixture.stat().st_size
        assert re.fullmatch(r"\d+\.\d+\.\d+\.\d+", report["abc_version"])
        short_report = json.loads(run("i", "--json", "--", "-sample.abc").stdout)
        for field in ("input", "kind", "abc_version", "size_bytes"):
            assert short_report[field] == report[field]
        assert set(root.iterdir()) == before_inspect

        args = ("--workers", "8", "--debug-artifacts")
        new = json.loads(run("decompile", "--output=explicit", sample.name, "--json",
                             "--require-complete", *args).stdout)
        old = json.loads(run(sample.name, "legacy", "--require-complete", *args).stdout)
        assert new["counts"] == old["counts"]
        assert "recovery" not in old
        assert new["recovery"] == {"selected": 4, "complete": 1, "incomplete": 0,
                                   "approximate": 0, "structural_only": 3, "without_source": 0}

        # Independently built API 18 fixture. Corrupt either of two instructions
        # in the body (see completion_ports_test.py) without changing metadata.
        raw = fixture.with_name('terminal_close_return-O0.abc').read_bytes()
        guard = bytes.fromhex('fb14129bdd006004')
        assert raw.count(guard) == 1
        for offset in (0, 3):
            damaged = bytearray(raw)
            damaged[raw.index(guard) + offset] = 0xff  # invalid primary opcode
            damaged[8:12] = zlib.adler32(damaged[12:]).to_bytes(4, 'little')
            (root / 'damaged.abc').write_bytes(damaged)
            output = 'damaged-' + str(offset)
            failure = json.loads(run('d', 'damaged.abc', '-o', output, '--json', *args, status=3).stdout)
            rows = json.loads((root / output / 'manifest.json').read_text())['records']
            assert failure['recovery']['without_source'] == 1, failure
            assert failure['recovery']['structural_only'] == len(rows) - 1 > 0
            [failed] = [row for row in rows if row['source_status'] != 2]
            assert failed['source_status'] == 3
            assert failed['source_causes'][0]['domain'] == 'abcd::abc::BodyError'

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

        result = run("d", sample.name, "-j", "8")
        output_line = next(line for line in result.stdout.splitlines() if line.startswith("Output: "))
        default = root / output_line.removeprefix("Output: ")
        assert re.fullmatch(r"应用 sample\.abc_\d{8}_\d{6}_\d{6}", default.name)
        repeated = json.loads(run("d", sample.name, "-j8", "--json").stdout)
        assert root / repeated["output"] != default
        assert artifacts(root / repeated["output"]) == artifacts(default)
        extensionless = root / "无扩展名"
        shutil.copyfile(sample, extensionless)
        no_extension = json.loads(run("d", extensionless.name, "-j8", "--json").stdout)
        assert re.fullmatch(r"无扩展名_\d{8}_\d{6}_\d{6}", no_extension["output"])
        assert artifacts(root / no_extension["output"]) == artifacts(default)
        assert "complete" in result.stdout
        assert any(default.rglob("*.mjs"))
        assert not (default / "manifest.json").exists()
        for invalid in ("0", str(1 << 32)):
            message = run("decompile", sample.name, "-j", invalid, status=2).stderr
            assert "--workers" in message
            assert run("d", sample.name, "-j", invalid, status=2).stderr == message
        assert "--cpu-policy" in decompile_help and "--cpu-policy" in top_help
        for policy_args in [("--cpu-policy=invalid",), ("--cpu-policy", "auto", "--cpu-policy=balanced")]:
            assert "--cpu-policy" in run("d", sample.name, *policy_args, status=2).stderr
        for mode in ("auto", "balanced", "performance", "efficiency"):
            result_cpu = json.loads(run("d", sample.name, "-o", mode, "-j8", "--cpu-policy", mode,
                                        "--performance-summary").stdout)
            cpu = result_cpu["performance"]["cpu"]
            assert cpu["policy"] == mode
            selected = result_cpu["recovery"]["selected"]
            assert sum(cpu[k + "_workers"] for k in ("performance", "efficiency", "system")) == min(8, selected)
            assert sum(cpu[k + "_claims"] for k in ("performance", "efficiency", "system")) == selected
            if not (cpu["performance_cores"] and cpu["efficiency_cores"]):
                assert cpu["mechanism"] == "system" and cpu["system_claims"] == selected
            assert artifacts(root / mode) == artifacts(default)
        auto = json.loads(run("d", sample.name, "-o", "automatic", "--json").stdout)
        assert auto["workers"] == min(automatic, auto["recovery"]["selected"])
        single = json.loads(run("d", sample.name, "-o", "single", "-j1", "--json").stdout)
        assert single["workers"] == 1
        upper = json.loads(run("d", sample.name, "-o", "upper", "-j", str(automatic + 1), "--json").stdout)
        assert upper["workers"] == min(automatic + 1, upper["recovery"]["selected"])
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
        assert (root / "没有源码").is_dir() and not artifacts(root / "没有源码")
        assert not list(root.glob("没有源码.partial.*"))
        unselected = run("d", unicode_input, "-o", "not-selected", "-j8", "--shard=7/8",
                         "--performance-summary", status=3)
        unselected_report = json.loads(unselected.stdout)
        assert unselected_report["recovery"]["selected"] == 0
        assert unselected_report["performance"]["source_index_builds"] == 0
        assert unselected_report["output"] == "not-selected"
        assert "no records were selected" in unselected.stderr
        assert (root / "not-selected").is_dir() and not artifacts(root / "not-selected")
        debug_only = run("decompile", sample.name, "-o", "结构诊断", *args, "--shard=0/4", "--json", status=3)
        assert Path(json.loads(debug_only.stdout)["output"]) == Path("结构诊断")
        assert (root / "结构诊断" / "manifest.json").is_file()

        empty = run("decompile", sample.name, "-o", "empty", "-j8", "--shard=0/4",
                    "--json", "--require-complete", status=3)
        empty_report = json.loads(empty.stdout)
        recovery = empty_report["recovery"]
        assert recovery == {**new["recovery"], "selected": 1, "complete": 0, "structural_only": 1}
        assert empty_report["output"] == "empty"
        assert (root / "empty").is_dir() and not artifacts(root / "empty")
        assert "--require-complete" in empty.stderr
        legacy_empty = run(sample.name, "legacy-empty", "-j8", "--shard=0/4",
                           "--require-complete", status=3)
        assert "--require-complete" in legacy_empty.stderr
        assert (root / "legacy-empty").is_dir() and not artifacts(root / "legacy-empty")
        assert "--require-complete" in run("inspect", sample.name, "--require-complete", status=2).stderr
        assert run("i", sample.name, "-j", "2", status=2).stderr == run(
            "inspect", sample.name, "-j", "2", status=2).stderr

        # Existing destinations are never reused, even when they are empty or files.
        for occupied in ("plain", "occupied-empty", "occupied-file"):
            target = root / occupied
            if occupied == "occupied-empty":
                target.mkdir()
            elif occupied == "occupied-file":
                target.write_text("keep", encoding="utf-8")
            before = artifacts(target) if target.is_dir() else target.read_bytes()
            collision = json.loads(run("d", sample.name, "-o", occupied, "-j8", "--json").stdout)
            assert re.fullmatch(re.escape(occupied) + r"_[0-9a-f]{32}", collision["output"])
            assert artifacts(root / collision["output"]) == artifacts(default)
            assert before == (artifacts(target) if target.is_dir() else target.read_bytes())
        with ThreadPoolExecutor(max_workers=2) as executor:
            collisions = list(executor.map(lambda _: json.loads(run(
                "d", sample.name, "-o", "concurrent-output", "-j8", "--json").stdout), range(2)))
        assert collisions[0]["output"] != collisions[1]["output"]
        for collision in collisions:
            assert artifacts(root / collision["output"]) == artifacts(default)
        assert not list(root.glob("*.partial.*"))

        cache = root / "源码 缓存"
        env["ABCD_CACHE_DIR"] = str(cache)
        cold = json.loads(run("d", unicode_input, "-o", "cold", "-j8", "--performance-summary").stdout)
        assert cold["performance"]["source_index_builds"] == 1
        assert cold["performance"]["io_workers"] == cold["performance"]["coordinator_threads"] == 1
        assert "duplicate shard" in run("d", unicode_input, "--shard=1,1/2", status=2).stderr
        combined = json.loads(run("d", unicode_input, "-o", "combined", "--shard=1,0/2",
                                  "--performance-summary").stdout)
        assert combined["recovery"] == cold["recovery"]
        assert combined["performance"]["source_index_builds"] == 0
        assert artifacts(root / "combined") == artifacts(root / "cold")
        if diagnostics:
            assert cold.keys().isdisjoint({"memory_baseline_bytes", "memory_baseline_exceeded"})
            assert not cold["allocation_failure_observed"]
            if cold["peak_rss_bytes"] is not None:
                assert cold["peak_rss_bytes"] >= 0
        else:
            assert cold.keys().isdisjoint({"memory_baseline_bytes", "memory_baseline_exceeded",
                                          "allocation_failure_observed", "peak_rss_bytes",
                                          "process_limit", "address_space_limit_bytes"})
        warm = json.loads(run("d", unicode_input, "-o", "warm", "-j8", "--json").stdout)
        assert cold["record_cache_hits"] == 0 and warm["record_cache_hits"] == 1
        assert cold["recovery"] == warm["recovery"] == new["recovery"]
        assert artifacts(root / "cold") == artifacts(root / "warm") == artifacts(default)
        manifest = json.loads(explicit[Path("manifest.json")])
        record, = (row["entity"] for row in manifest["records"] if row.get("source_complete"))
        entities = root / "选择记录.txt"
        entities.write_text(f"{record}\n", encoding="ascii")
        selected = json.loads(run("d", unicode_input, "-o", "selected", "-j8", "--performance-summary",
                                  "--entities", entities).stdout)
        assert selected["performance"]["source_index_builds"] == 0
        assert selected["record_cache_hits"] == selected["recovery"]["selected"] == 1
        assert artifacts(root / "selected") == artifacts(root / "warm")
        measured_warm = json.loads(run("d", unicode_input, "-o", "measured-warm", "-j8", "--performance-summary").stdout)
        assert measured_warm["record_cache_hits"] == 1
        assert measured_warm["performance"]["record_cache_enabled"]
        assert measured_warm["performance"]["source_index_builds"] == 0
        assert measured_warm["performance"]["census_wall_ns"] == 0
        assert measured_warm["performance"]["record_schedule"] == "input_order"
        assert measured_warm["performance"]["record_schedule_wall_ns"] == 0
        assert measured_warm["performance"]["source_index_wall_ns"] == 0
        assert measured_warm["performance"]["cache_prefetched_bytes"] == measured_warm["performance"]["source_bytes"]
        assert measured_warm["recovery"] == cold["recovery"]
        assert 0 <= measured_warm["performance"]["cache_open_wall_ns"] <= measured_warm["performance"]["setup_wall_ns"]
        assert not measured_warm["performance"]["slow_records"]
        assert artifacts(root / "measured-warm") == artifacts(root / "warm")
        env["ABCD_CACHE_DIR"] = "off"
        measured = json.loads(run("d", unicode_input, "-o", "measured", "-j8", "--performance-summary").stdout)
        assert measured["performance"]["record_schedule"] == "bytecode_buckets"
        assert not measured["performance"]["record_cache_enabled"]
        slow, = measured["performance"]["slow_records"]
        assert slow["source_stem"] == "completion_ports" and slow["methods"] > 0
        assert slow["recovery_wall_ns"] > 0
        timing = measured["performance"]
        assert timing["peak_prepared_source_capacity_bytes"] >= timing["source_bytes"] > 0
        assert timing["cache_open_wall_ns"] == 0
        assert timing["source_index_builds"] == 1
        assert 0 < timing["census_wall_ns"] <= timing["source_index_wall_ns"]
        assert 0 < timing["source_index_wall_ns"] <= timing["setup_wall_ns"]
        assert 0 < timing["pipeline_wall_ns"] <= timing["export_wall_ns"] - timing["setup_wall_ns"]
        assert artifacts(root / "measured") == artifacts(root / "warm")
        env["ABCD_CACHE_DIR"] = str(cache)
        cached_record, = cache.rglob("*.record")
        # The file length is unchanged. Only the payload digest can reject it.
        damaged = bytearray(cached_record.read_bytes())
        damaged[-1] ^= 1
        cached_record.write_bytes(damaged)
        rejected = json.loads(run("d", unicode_input, "-o", "bad-digest", "-j8", "--json").stdout)
        assert rejected["record_cache_hits"] == 0
        assert artifacts(root / "bad-digest") == artifacts(root / "warm")
        cached_record.write_bytes(cached_record.read_bytes()[:-1])
        repaired = json.loads(run("d", unicode_input, "-o", "repaired", "-j8", "--performance-summary").stdout)
        assert repaired["performance"]["source_index_builds"] == 1
        assert repaired["record_cache_hits"] == 0
        assert repaired["performance"]["census_cache_hit"]
        site_file, = cache.rglob("sites-*.bin")
        site_file.write_bytes(site_file.read_bytes()[:-1])
        cached_record.write_bytes(b"broken")
        rebuilt = json.loads(run("d", unicode_input, "-o", "rebuilt", "-j8",
                                 "--performance-summary").stdout)
        assert not rebuilt["performance"]["census_cache_hit"]
        assert artifacts(root / "rebuilt") == artifacts(root / "cold")
        assert artifacts(root / "repaired") == artifacts(root / "warm")
        if os.name == "posix":
            # A valid payload behind a substituted directory link is still a miss.
            shard = cached_record.parent
            saved_shard = root / "detached-shard"
            shard.rename(saved_shard)
            shard.symlink_to(saved_shard, target_is_directory=True)
            linked = json.loads(run("d", unicode_input, "-o", "linked-cache", "--json").stdout)
            assert linked["record_cache_hits"] == 0
            assert artifacts(root / "linked-cache") == artifacts(root / "warm")
            shard.unlink()
            saved_shard.rename(shard)

        env["ABCD_CACHE_DIR"] = str(root / "共享缓存")
        with ThreadPoolExecutor(max_workers=2) as executor:
            parallel = [executor.submit(run, "d", unicode_input, "-o", name, "-j8", "--json")
                        for name in ("parallel-a", "parallel-b")]
            for result in parallel:
                assert json.loads(result.result().stdout)["recovery"] == warm["recovery"]
        assert artifacts(root / "parallel-a") == artifacts(root / "parallel-b") == artifacts(default)
        after_parallel = json.loads(run("d", unicode_input, "-o", "after-parallel", "-j8", "--json").stdout)
        assert after_parallel["record_cache_hits"] == 1

        (root / "invalid.abc").write_bytes(b"invalid ABC")
        invalid = json.loads(run("inspect", "--json", "invalid.abc", status=1).stdout)
        assert json.loads(run("i", "--json", "invalid.abc", status=1).stdout)["kind"] == invalid["kind"]
        assert invalid["kind"] == "invalid"


if __name__ == "__main__":
    main()
