# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Check literal C++ include edges and ownership boundaries without compiling."""
import posixpath
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ALLOWED = {
    "base": set(),
    "artifact": {"base"},
    "elf": {"artifact"},
    "ir": set(),
    "graph": {"ir"},
    "native": {"ir", "artifact", "graph"},
    "arm64": {"native"},
    "abi": {"native"},
    "factory": {"artifact", "arm64", "native", "abi", "elf"},
    "file": {"base"},
    "abc": {"base", "file"},
    "analysis": {"ir", "graph", "base", "file", "abc"},
    "source": {"ir", "graph", "base", "file", "abc", "analysis"},
    "structure": {"base", "file", "abc", "analysis", "source"},
    "corpus": {"base", "file", "abc"},
    "tools": {"artifact", "base", "file", "abc", "analysis", "source", "structure", "corpus"},
}
# Preserve include strings while masking comments, ordinary strings and raw literals.
TOKENS = re.compile(
    r'(?P<header>^[ \t]*#[ \t]*include[ \t]*["<](?P<path>[^">\n]+)[">])'
    r'|//[^\n]*|/\*.*?\*/|R"(?P<delimiter>[^ ()\\\s]{0,16})\(.*?\)(?P=delimiter)"'
    r'|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\\n])*\'', re.M | re.S)
BUDGET = re.compile(r'\b\w*budget\w*\b', re.I)
HOST_ENDIAN = re.compile(
    r'\b(?:endian\s*::\s*native|__BYTE_ORDER(?:__)?|__LITTLE_ENDIAN__|'
    r'__BIG_ENDIAN__|__ARMEB__|__ARMEL__|__AARCH64EB__|__AARCH64EL__)\b')
ANALYSIS = re.compile(r'\b(?:PlanControl|BuildPostdominators|BuildControlPlan|BuildControlSkeleton|BuildRecoveryFlow|'
                      r'BuildDominators|Build(?:Value|Exception)?EdgeDominance|'
                      r'SolveFlowNormalKinds|AnalyzeFlowNormalKinds|'
                      r'SolveProjectionDomains)\s*\(')


def layer(path):
    if path == "src/artifact/factory.cc":
        return "factory"
    if path.startswith(("tools/", "tests/")):
        return path.split("/")[0]
    for prefix in ("include/abcd/", "src/"):
        if path.startswith(prefix):
            tail = path[len(prefix):]
            if tail in ("corpus/abc_file.h", "corpus/abc_file.cc", "corpus/windows_file.h",
                        "corpus/content_digest.h"):
                return "file"
            return tail.split("/")[0] if "/" in tail else "base"
    return None


def resolve(owner, header):
    header = header.replace("\\", "/")
    if header.startswith("abcd/"):
        header = "include/" + header
    elif not header.startswith(("src/", "include/", "tests/", "tools/")):
        header = posixpath.join(posixpath.dirname(owner), header)
    return posixpath.normpath(header)


def check(path, text):
    source = layer(path)
    if source not in ALLOWED:
        yield 1, f"unclassified production layer {source}"
        return
    errors = []

    def mask(match):
        if match["header"]:
            target = resolve(path, match["path"])
            dest = layer(target)
            if '<' in match['header'] and not match["path"].startswith(
                    ("abcd/", "src/", "tests/", "tools/", "include/", ".")):
                return " "
            # File storage owns index caches and reads the ABC header.
            if (path, target) in {
                ("src/corpus/abc_file.cc", "src/abc/constant_pool_cache.h"),
                ("src/corpus/abc_file.cc", "src/abc/method_body_cache.h"),
                ("include/abcd/corpus/abc_file.h", "include/abcd/abc/header.h"),
            }:
                return " "
            if (dest and dest != source and dest not in ALLOWED[source]) or (
                    path.startswith("include/") and target.startswith("src/")):
                errors.append((text.count("\n", 0, match.start()) + 1,
                               f"forbidden include {source} -> {dest}: {target}"))
        return "\n" * match[0].count("\n") or " "

    code = TOKENS.sub(mask, text)
    yield from errors
    for number, line in enumerate(code.splitlines(), 1):
        if source != "tools" and BUDGET.search(line):
            yield number, "resource budget in engine code"
    if source in ("ir", "graph"):
        for match in HOST_ENDIAN.finditer(code):
            yield code.count("\n", 0, match.start()) + 1, "host byte order in shared analysis"
    if path in ("src/source/tree_printer.cc", "src/arm64/render.cc"):
        for call in ANALYSIS.finditer(code):
            yield code.count("\n", 0, call.start()) + 1, "printer starts analysis: " + call[0]


def main(root):
    count = failures = 0
    for folder in ("include/abcd", "src", "tools"):
        if not (root / folder).is_dir():
            sys.exit(f"Missing production directory: {folder}")
        for file in sorted((root / folder).rglob("*")):
            if file.suffix not in (".cc", ".cpp", ".h", ".hpp", ".inc"):
                continue
            count += 1
            path = file.relative_to(root).as_posix()
            for line, reason in check(path, file.read_text(encoding="utf-8")):
                print(f"{path}:{line}: {reason}", file=sys.stderr)
                failures += 1
    print(f"Architecture: {count} files, {failures} violations")
    return int(bool(failures) or not count)


if __name__ == "__main__":
    sys.exit(main(Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT))
