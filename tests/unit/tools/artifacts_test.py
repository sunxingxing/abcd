# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    "artifacts", Path(__file__).resolve().parents[3] / "tools" / "artifacts.py")
artifacts = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(artifacts)


class ArtifactPolicyTest(unittest.TestCase):
    def setUp(self):
        workspace = tempfile.TemporaryDirectory()
        self.addCleanup(workspace.cleanup)
        self.root = Path(workspace.name).resolve() / "artifacts" / "build"

    def record(self, name, time):
        path = self.root / name
        path.mkdir()
        (path / "output").write_bytes(b"data" * 2048)
        os.utime(path, ns=(time, time))
        return path

    def usage(self, path):
        info = path.lstat()
        return artifacts.allocated_bytes(path, info, self.root.stat().st_dev)

    def test_cleanup_runs_after_child_exits_and_keeps_new_result(self):
        with artifacts.lease(self.root) as lock:
            oldest = self.record("oldest", 10)
            retained = self.record("retained", 20)
            target = self.root / "current"
            # The child still needs the old artifact while it is running.
            code = ("from pathlib import Path; import sys; "
                    "assert Path(sys.argv[1]).is_dir(); "
                    "target = Path(sys.argv[2]); target.mkdir(); "
                    "(target / 'output').write_bytes(b'data' * 2048)")
            limit = self.usage(self.root) + self.usage(retained) // 2
            self.assertEqual(artifacts.run_and_trim(
                [[sys.executable, "-c", code, oldest, target]], [lock],
                self.root, limit, target, ()), 0)
        self.assertTrue(target.is_dir())
        self.assertTrue(retained.is_dir())
        self.assertFalse(oldest.exists())
        self.assertLessEqual(self.usage(self.root), limit)

    def test_cleanup_does_not_delete_worktrees_or_follow_symlinks(self):
        with artifacts.lease(self.root):
            checkout = self.record("checkout", 10)
            stale = self.record("stale", 20)
            link = self.root / "link"
            link.symlink_to(checkout)
            self.assertEqual(self.usage(link), link.lstat().st_blocks * artifacts.STAT_BLOCK_BYTES)
            artifacts.trim(self.root, self.usage(self.root) - self.usage(stale),
                           worktrees=(checkout,))
        self.assertTrue(checkout.is_dir())
        self.assertFalse(stale.exists())

    def test_result_larger_than_quota_is_removed_and_reported(self):
        with artifacts.lease(self.root) as lock:
            retained = self.record("retained", 10)
            target = self.root / "large"
            code = ("from pathlib import Path; import sys; "
                    "target = Path(sys.argv[1]); target.mkdir(); "
                    "(target / 'output').write_bytes(b'data' * 32768)")
            with self.assertRaisesRegex(ValueError, "completed artifact was removed"):
                artifacts.run_and_trim([[sys.executable, "-c", code, target]], [lock],
                                       self.root, self.usage(self.root), target, ())
        self.assertFalse(target.exists())
        self.assertTrue(retained.is_dir())

    def test_independent_export_finishes_and_preserves_active_scope(self):
        self.root = self.root.with_name("decompile")
        with artifacts.decompile_scope(self.root, "first") as (first, _):
            (first / "record").write_bytes(b"data" * 2048)
            os.utime(first, ns=(10, 10))
            stale = self.record("stale", 20)
            limit = self.usage(self.root)
            child = """
from pathlib import Path
import sys
sys.path.insert(0, sys.argv[1])
import artifacts
root, limit = Path(sys.argv[2]), int(sys.argv[3])
with artifacts.decompile_scope(root, "second") as (second, _):
    (second / "record").write_bytes(b"data" * 2048)
    artifacts.trim_decompile(root, newest=second, limit=limit)
"""
            result = subprocess.run(
                [sys.executable, "-c", child, Path(SPEC.origin).parent, self.root, str(limit)],
                capture_output=True, text=True, timeout=10, check=True)
            self.assertIn("removed", result.stdout)
            self.assertEqual((first / "record").read_bytes(), b"data" * 2048)
            self.assertEqual((self.root / "second" / "record").read_bytes(), b"data" * 2048)
            self.assertFalse(stale.exists())
        self.assertLessEqual(self.usage(self.root), limit)

    def test_clean_rechecks_quota_after_active_scope_exits(self):
        self.root = self.root.with_name("decompile")
        with artifacts.decompile_scope(self.root, "active") as (active, _):
            limit = self.usage(self.root)
            (active / "record").write_bytes(b"data" * 2048)
            with artifacts.lease(self.root, shared=True):
                artifacts.trim_decompile(self.root, limit=limit)
            self.assertTrue(active.is_dir())
        with artifacts.lease(self.root, shared=True):
            artifacts.trim_decompile(self.root, limit=limit)
        self.assertFalse(active.exists())
        self.assertLessEqual(self.usage(self.root), limit)

    def test_export_releases_binary_before_scoped_cleanup(self):
        builds = self.root
        exports = builds.with_name("decompile")
        with artifacts.lease(builds):
            tool = self.record("release", 10) / "abcd"
            tool.touch()
        source = builds.parent.parent
        input_path = source / "sample.abc"
        input_path.touch()
        build_lock = builds.with_name(".build.lock")
        scope = exports / "worker"
        target = scope / "current"
        original_trim = artifacts.trim_decompile

        def export(command, *, pass_fds):
            self.assertEqual(command, [tool, input_path, target])
            self.assertEqual(len(pass_fds), 3)
            with self.assertRaises(BlockingIOError):
                artifacts.file_lock(build_lock, nonblocking=True)
            target.mkdir()
            return subprocess.CompletedProcess(command, 0)

        def cleanup(root, **options):
            self.assertEqual(options["newest"], scope)
            with artifacts.file_lock(build_lock, nonblocking=True):
                with self.assertRaises(BlockingIOError):
                    artifacts.scope_lock(artifacts.scope_locks(root), "worker", nonblocking=True)
                original_trim(root, **options)

        with patch.object(artifacts, "project_paths", return_value=(source, builds.parent, ())), \
             patch.object(artifacts.subprocess, "run", side_effect=export), \
             patch.object(artifacts, "trim_decompile", side_effect=cleanup) as trim:
            self.assertEqual(artifacts.main([
                "decompile", str(input_path), "current", "--scope", "worker"]), 0)
            trim.assert_called_once()
        self.assertTrue(target.is_dir())


if __name__ == "__main__":
    unittest.main()
