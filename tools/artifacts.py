#!/usr/bin/env python3
# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Store local build and decompilation artifacts and trim them after each run."""

import argparse
from contextlib import ExitStack, contextmanager, nullcontext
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


def local_directory(path):
    path.mkdir(exist_ok=True)
    if path.is_symlink() or not path.is_dir() or path.is_mount():
        raise ValueError(f"expected a local artifact directory: {path}")


def file_lock(path, *, shared=False, nonblocking=False):
    fd = os.open(path, os.O_CREAT | os.O_RDWR | os.O_NOFOLLOW, 0o600)
    handle = os.fdopen(fd, "rb")
    try:
        mode = fcntl.LOCK_SH if shared else fcntl.LOCK_EX
        fcntl.flock(fd, mode | (fcntl.LOCK_NB if nonblocking else 0))
    except BaseException:
        handle.close()
        raise
    return handle


def lease(directory, *, shared=False):
    for folder in (directory.parent, directory):
        local_directory(folder)
    return file_lock(directory.with_name(f".{directory.name}.lock"), shared=shared)


def scope_locks(root):
    directory = root.with_name(f".{root.name}-scopes")
    local_directory(directory)
    return directory


def scope_lock(directory, name, *, nonblocking=False):
    key = hashlib.sha256(os.fsencode(name)).hexdigest()
    return file_lock(directory / key, nonblocking=nonblocking)


@contextmanager
def decompile_scope(root, name):
    """Hold the export scope through publication and its final quota check."""
    target = root / artifact_name(name)
    # Shared root ownership keeps older exporters and cleaners, which take an
    # exclusive root lease, from deleting scopes they do not know about.
    with lease(root, shared=True) as root_lock:
        with scope_lock(scope_locks(root), name) as output_lock:
            local_directory(target)
            yield target, (root_lock, output_lock)


def allocated_bytes(path, info, device, *, changing=False):
    if info.st_dev != device:
        raise ValueError(f"unexpected filesystem beneath the artifact directory: {path}")
    size = info.st_blocks * STAT_BLOCK_BYTES
    if stat.S_ISDIR(info.st_mode):
        try:
            with os.scandir(path) as children:
                for child in children:
                    try:
                        entry = child.stat(follow_symlinks=False)
                    except FileNotFoundError:
                        if not changing:
                            raise
                        continue
                    size += allocated_bytes(child.path, entry, device, changing=changing)
        except FileNotFoundError:
            if not changing:
                raise
    return size


def trim(root, limit, *, newest=None, worktrees=(), scopes=None):
    info = root.lstat()
    base_bytes = info.st_blocks * STAT_BLOCK_BYTES
    total = base_bytes
    candidates = []
    for path in root.iterdir():
        try:
            entry = path.lstat()
        except FileNotFoundError:
            if scopes is None:
                raise
            continue
        size = allocated_bytes(path, entry, info.st_dev, changing=scopes is not None)
        total += size
        if any(path == checkout or path in checkout.parents for checkout in worktrees):
            continue
        priority = 0
        if path == newest:
            priority = -1 if size + base_bytes > limit else 1
        candidates.append((priority, entry.st_mtime_ns, path, entry.st_mode, size))

    active = False
    for _, _, path, mode, size in sorted(candidates):
        if total <= limit:
            break
        try:
            guard = scope_lock(scopes, path.name, nonblocking=True) if (
                scopes is not None and path != newest) else nullcontext()
        except BlockingIOError:
            active = True
            continue
        with guard:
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
        if active:
            print("active exports are protected and will recheck the quota on completion", flush=True)
            return
        raise ValueError(f"{root} still exceeds its limit with protected worktrees")


def trim_decompile(root, *, newest=None, worktrees=(), limit=LIMITS["decompile"]):
    """Serialize quota checks while callers hold a root or decompile scope lease."""
    locks = scope_locks(root)
    with file_lock(locks / ".trim"):
        trim(root, limit, newest=newest, worktrees=worktrees, scopes=locks)


def run_and_trim(commands, locks, root, limit, target, worktrees, *, scope=None,
                 binary_lease=None):
    code = 1
    try:
        for command in commands:
            code = subprocess.run(command, pass_fds=tuple(lock.fileno() for lock in locks)).returncode
            if code:
                break
    finally:
        # Once the exporter exits, cleanup only needs the output leases.
        # Release its binary before the shared output quota walk.
        if binary_lease is not None:
            binary_lease.close()
        if target.is_dir() and not target.is_symlink():
            os.utime(target)
        if scope is None:
            trim(root, limit, newest=target, worktrees=worktrees)
        else:
            os.utime(scope)
            trim_decompile(root, newest=scope, worktrees=worktrees, limit=limit)
    if not code and not target.is_dir():
        raise ValueError(f"completed artifact was removed because it exceeded the directory limit: {target}")
    return code if code >= 0 else 128 - code


def build_parallelism(jobs):
    if jobs is not None:
        return ["--parallel", str(jobs)]
    if os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL"):
        return []  # Let CMake honor the caller's setting.
    if shutil.which("nproc"):
        available = int(subprocess.check_output(["nproc"]))
    else:
        available = os.cpu_count() or 1
    return ["--parallel", str(max(1, available // 2))]


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    build = actions.add_parser("build", help="configure and build a named CMake tree")
    build.add_argument("name", type=artifact_name)
    build.add_argument("--target", default="abc_structure")
    build.add_argument("--jobs", type=int, help="override CMAKE_BUILD_PARALLEL_LEVEL or half the available CPUs")
    export = actions.add_parser("decompile", help="write a named abcd export")
    export.add_argument("input", type=Path)
    export.add_argument("name", type=artifact_name)
    export.add_argument("--build", default="release", type=artifact_name)
    export.add_argument("--scope", type=artifact_name, help="write under an independent decompilation directory")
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
            with lease(directory, shared=kind == "decompile"):
                if kind == "decompile":
                    trim_decompile(directory, worktrees=worktrees)
                else:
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
                ["cmake", "--build", target, "--target", args.target, *build_parallelism(args.jobs)],
            ], [lock], builds, LIMITS["build"], target, worktrees)
    exports = root / "decompile"
    with ExitStack() as stack:
        build_lock = stack.enter_context(lease(builds, shared=True))
        tool = builds / profile_name(source, root, args.build) / "abcd"
        if not tool.is_file():
            raise ValueError(f"build the abcd executable first: {tool}")
        scope = None
        if args.scope:
            scope, output_locks = stack.enter_context(decompile_scope(exports, args.scope))
        else:
            output_locks = (stack.enter_context(lease(exports)),)
        target = (scope or exports) / args.name
        if target.exists() or target.is_symlink():
            raise ValueError(f"export already exists: {target}")
        os.utime(tool.parent)  # Recent use protects this build from later eviction.
        return run_and_trim([[tool, args.input.resolve(strict=True), target, *extra]],
                            (build_lock, *output_locks), exports, LIMITS["decompile"], target, worktrees,
                            scope=scope, binary_lease=build_lock)


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
