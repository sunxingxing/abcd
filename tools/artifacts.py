#!/usr/bin/env python3
"""Store local build and decompilation artifacts and trim them after each run."""

import argparse
import fcntl
import hashlib
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys


LIMITS = {"build": 5_000_000_000, "decompile": 100_000_000_000}
STAT_BLOCK_BYTES = 512


def artifact_name(name):
    if not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]{0,95}", name):
        raise argparse.ArgumentTypeError(f"invalid artifact name: {name}")
    return name


def project_paths():
    source = Path(__file__).resolve().parents[1]
    entries = subprocess.check_output(
        ["git", "-C", source, "worktree", "list", "--porcelain", "-z"]
    ).split(b"\0")
    worktrees = [Path(os.fsdecode(item[9:])).resolve() for item in entries
                 if item.startswith(b"worktree ")]
    return source, worktrees[0] / "artifacts", worktrees


def profile_name(source, root, name):
    if source == root.parent:
        return name
    # CMake caches absolute source paths. Linked worktrees share the quota,
    # while each checkout owns its own build tree.
    identity = hashlib.sha256(os.fsencode(source)).hexdigest()[:16]
    return f"{identity}-{name}"


def lease(directory, *, shared=False):
    for folder in (directory.parent, directory):
        folder.mkdir(exist_ok=True)
        if folder.is_symlink() or not folder.is_dir() or folder.is_mount():
            raise ValueError(f"expected a local artifact directory: {folder}")
    path = directory.with_name(f".{directory.name}.lock")
    fd = os.open(path, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    handle = os.fdopen(fd, "rb")
    try:
        fcntl.flock(fd, fcntl.LOCK_SH if shared else fcntl.LOCK_EX)
    except BaseException:
        handle.close()
        raise
    return handle


def allocated_bytes(path, info, device):
    if info.st_dev != device:
        raise ValueError(f"unexpected filesystem beneath the artifact directory: {path}")
    size = info.st_blocks * STAT_BLOCK_BYTES
    if stat.S_ISDIR(info.st_mode):
        with os.scandir(path) as children:
            for child in children:
                size += allocated_bytes(child.path, child.stat(follow_symlinks=False), device)
    return size


def trim(root, limit, *, newest=None, worktrees=()):
    info = root.lstat()
    base_bytes = info.st_blocks * STAT_BLOCK_BYTES
    total = base_bytes
    candidates = []
    for path in root.iterdir():
        entry = path.lstat()
        size = allocated_bytes(path, entry, info.st_dev)
        total += size
        if any(path == checkout or path in checkout.parents for checkout in worktrees):
            continue
        priority = 0
        if path == newest:
            priority = -1 if size + base_bytes > limit else 1
        candidates.append((priority, entry.st_mtime_ns, path, entry.st_mode, size))

    for _, _, path, mode, size in sorted(candidates):
        if total <= limit:
            break
        if stat.S_ISDIR(mode):
            shutil.rmtree(path)
        else:
            path.unlink()
        next_base = root.lstat().st_blocks * STAT_BLOCK_BYTES
        total = total - size - base_bytes + next_base
        base_bytes = next_base
        print(f"removed {path} ({size} bytes)", flush=True)
    print(f"{root}: {total} / {limit} bytes", flush=True)
    if total > limit:
        raise ValueError(f"{root} still exceeds its limit with protected worktrees")


def run_and_trim(commands, locks, root, limit, target, worktrees):
    code = 1
    try:
        for command in commands:
            code = subprocess.run(command, pass_fds=tuple(lock.fileno() for lock in locks)).returncode
            if code:
                break
    finally:
        if target.is_dir() and not target.is_symlink():
            os.utime(target)
        trim(root, limit, newest=target, worktrees=worktrees)
    if not code and not target.is_dir():
        raise ValueError(f"completed artifact was removed because it exceeded the directory limit: {target}")
    return code if code >= 0 else 128 - code


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    build = actions.add_parser("build", help="configure and build a named CMake tree")
    build.add_argument("name", type=artifact_name)
    build.add_argument("--target", default="abc_structure")
    build.add_argument("--jobs", type=int, default=4)
    export = actions.add_parser("decompile", help="write a named abc_structure export")
    export.add_argument("input", type=Path)
    export.add_argument("name", type=artifact_name)
    export.add_argument("--build", default="release", type=artifact_name)
    clean = actions.add_parser("clean", help="check one or both directories now")
    clean.add_argument("kind", nargs="?", choices=LIMITS)
    split = argv.index("--") if "--" in argv else len(argv)
    args = parser.parse_args(argv[:split])
    extra = argv[split + 1:]
    source, root, worktrees = project_paths()
    builds = root / "build"
    if args.action == "clean":
        if extra:
            parser.error("unexpected arguments after --")
        for kind in (args.kind,) if args.kind else LIMITS:
            directory = root / kind
            with lease(directory):
                trim(directory, LIMITS[kind], worktrees=worktrees)
        return 0
    if args.action == "build":
        if any(arg.startswith(("-S", "-B", "-H", "--preset", "--build", "--install"))
               for arg in extra):
            parser.error("CMake source and build directories are managed here")
        target = builds / profile_name(source, root, args.name)
        with lease(builds) as lock:
            if target.is_symlink() or target.is_mount():
                raise ValueError(f"unsafe build path: {target}")
            return run_and_trim([
                ["cmake", "-S", source, "-B", target, "-DCMAKE_BUILD_TYPE=Release", *extra],
                ["cmake", "--build", target, "--target", args.target, "--parallel", str(args.jobs)],
            ], [lock], builds, LIMITS["build"], target, worktrees)
    exports = root / "decompile"
    with lease(builds, shared=True) as build_lock, lease(exports) as export_lock:
        tool = builds / profile_name(source, root, args.build) / "abc_structure"
        if not tool.is_file():
            raise ValueError(f"build abc_structure first: {tool}")
        target = exports / args.name
        if target.exists() or target.is_symlink():
            raise ValueError(f"export already exists: {target}")
        os.utime(tool.parent)  # Recent use protects this build from later eviction.
        return run_and_trim([[tool, args.input.resolve(strict=True), target, *extra]],
                            [build_lock, export_lock], exports, LIMITS["decompile"], target, worktrees)


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
