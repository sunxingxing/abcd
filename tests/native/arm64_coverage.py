# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
"""Audit a pinned Arm specification offline, independently of the decoder."""

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import subprocess
import tarfile
import tempfile
import xml.etree.ElementTree as ET

RELEASE = "2026-03"
DIGEST = "40954b8af39dbd35863c13fee1ee3e1b95bf9d77c7d460f7cbcbff1169abc8e8"
PREFIX = f"ISA_A64_xml_A_profile-{RELEASE}/"
STAGES = ("decode", "lift", "effects", "output", "negative", "execution",
          "feature_gate", "runtime_state")
# A passing test supplies evidence only for the specific property it checks.
# QEMU memory equality cannot establish microarchitectural ordering.
HINT = dict(decode="native_arm64_test", lift="native_memory_execution_test",
            effects="common_effects_test", output="native_memory_execution_test",
            negative="native_arm64_test")
EVIDENCE = {"DGH_HI_hints": HINT, "CSDB_HI_hints": HINT}


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def catalog(documents):
    rows, aliases, index = {}, {}, {}
    multiplicity = Counter()
    reserved = set()
    for filename, root in documents:
        if filename == "encodingindex.xml":
            for item in root.iter("tr"):
                name = item.get("encname")
                if not name:
                    continue
                if name.startswith("UNALLOCATED_"):
                    require(name not in reserved and not item.get("iformfile"), name)
                    reserved.add(name)
                    continue
                page = item.attrib["iformfile"]
                require(index.setdefault(name, page) == page, name)
                multiplicity[name] += 1
            continue
        if root.tag != "instructionsection" or root.get("type") == "pseudocode":
            continue
        require(root.findtext("commit_id") == RELEASE + "_rel", filename)
        require(root.get("type") in ("instruction", "alias"), filename)
        for group in root.findall("classes/iclass"):
            for form in group.findall("encoding"):
                name = form.attrib["name"]
                require(name not in rows and name not in aliases, name)
                if root.get("type") == "alias":
                    link = form.find("equivalent_to/asmtemplate/a")
                    require(link is not None, name)
                    aliases[name] = link.attrib["href"]
                    continue
                fields = {d.attrib["key"]: d.attrib["value"]
                          for d in form.findall("docvars/docvar")}
                variants = (group.findall("arch_variants/arch_variant") +
                            form.findall("arch_variants/arch_variant"))
                require(len(variants) <= 1 and fields["isa"] == "A64", name)
                variant = variants[0] if variants else {}
                rows[name] = dict(page=filename, mnemonic=fields["mnemonic"],
                                  group=fields["instr-class"],
                                  revision=variant.get("name", "unspecified"),
                                  features=variant.get("feature", "unspecified"),
                                  aliases=[])
    require({k: n for k, n in multiplicity.items() if n > 1} ==
            {"MSR_SI_pstate": 3}, "unexpected encoding index repetitions")
    require({k: v["page"] for k, v in rows.items()} == index, "index mismatch")
    for alias, link in aliases.items():
        page, _, target = link.partition("#")
        require(target in rows and rows[target]["page"] == page, link)
        rows[target]["aliases"].append(alias)
    return rows, reserved


def load_spec(path):
    with path.open("rb") as stream:
        digest = hashlib.sha256()
        for part in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(part)
        require(digest.hexdigest() == DIGEST, "unexpected Arm release or file digest")
        stream.seek(0)
        with tarfile.open(fileobj=stream, mode="r|gz") as archive:
            rows, reserved = catalog(
                (member.name[len(PREFIX):], ET.parse(archive.extractfile(member)).getroot())
                for member in archive if member.isfile() and
                member.name.startswith(PREFIX) and member.name.endswith(".xml"))
    counts = len(rows), sum(len(r["aliases"]) for r in rows.values()), len(reserved)
    require(counts == (4331, 291, 792), counts)
    return rows, sorted(reserved)


def report(rows, reserved, evidence, passed):
    require(evidence.keys() <= rows.keys(), "unknown or alias evidence key")
    groups = defaultdict(Counter)
    for name, row in sorted(rows.items()):
        tests = evidence.get(name, {})
        require(tests.keys() <= set(STAGES), name)
        observed = {stage: test for stage, test in tests.items() if test in passed}
        gaps = [stage for stage in STAGES if stage not in observed]
        status = "unverified" if not observed else "partial" if gaps else "verified"
        row.update(status=status, evidence=observed, gaps=gaps)
        for axis in ("group", "revision", "features"):
            bucket = groups[axis + "=" + row[axis]]
            bucket["forms"] += 1
            bucket[status] += 1
            bucket.update(observed.keys())
    for bucket in groups.values():
        bucket["verified_fraction"] = bucket["verified"] / bucket["forms"]
    return dict(release=RELEASE, sha256=DIGEST, forms=rows, groups=groups,
                unallocated=reserved)


def measure(build, result):
    requested = {test for stages in EVIDENCE.values() for test in stages.values()}
    subprocess.run(["ctest", "--test-dir", str(build), "--no-tests=error",
                    "--output-on-failure", "--output-junit", str(result.resolve()),
                    "-R", "^(" + "|".join(sorted(requested)) + ")$"], check=True)
    tests = ET.parse(result).findall(".//testcase")
    passed = {t.attrib["name"] for t in tests if t.get("status") == "run"
              and all(t.find(tag) is None for tag in ("failure", "skipped", "error"))}
    require(passed == requested and len(tests) == len(requested), "missing evidence")
    return passed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--build", type=Path, help="run linked tests for evidence")
    args = parser.parse_args()
    rows, reserved = load_spec(args.archive)
    require(args.output.resolve() != args.archive.resolve(), "archive is read-only")
    passed = set()
    if args.build:
        with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
            passed = measure(args.build, Path(tmp) / "results.xml")
    data = report(rows, reserved, EVIDENCE, passed)
    args.output.write_text(json.dumps(data, indent=2, sort_keys=True), encoding="utf8")
    print(len(rows), "canonical forms", Counter(r["status"] for r in rows.values()))
