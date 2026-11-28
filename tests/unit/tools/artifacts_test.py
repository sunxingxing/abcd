import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest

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


if __name__ == "__main__":
    unittest.main()
