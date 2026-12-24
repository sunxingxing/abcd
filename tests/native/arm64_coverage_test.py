# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

import unittest
import xml.etree.ElementTree as ET
from unittest.mock import patch
from pathlib import Path

import arm64_coverage as matrix


def documents():
    index = ET.Element("encodingindex")
    for _ in range(3):
        ET.SubElement(index, "tr", encname="MSR_SI_pstate", iformfile="state.xml")
    ET.SubElement(index, "tr", encname="UNALLOCATED_case")
    page = ET.fromstring("""<instructionsection type="instruction">
      <commit_id>2026-03_rel</commit_id>
      <classes><iclass><encoding name="MSR_SI_pstate">
        <docvars><docvar key="mnemonic" value="MSR"/>
          <docvar key="instr-class" value="system"/><docvar key="isa" value="A64"/>
        </docvars>
        <arch_variants><arch_variant name="revA || revB" feature="one &amp;&amp; two"/></arch_variants>
      </encoding></iclass></classes></instructionsection>""")
    alias = ET.fromstring("""<instructionsection type="alias">
      <commit_id>2026-03_rel</commit_id>
      <classes><iclass><encoding name="other_name">
        <equivalent_to><asmtemplate><a href="state.xml#MSR_SI_pstate"/></asmtemplate></equivalent_to>
      </encoding></iclass></classes></instructionsection>""")
    return [("encodingindex.xml", index), ("alias.xml", alias), ("state.xml", page)]


class Coverage(unittest.TestCase):
    def test_aliases_and_reserved(self):
        rows, reserved = matrix.catalog(documents())
        self.assertEqual(reserved, {"UNALLOCATED_case"})
        self.assertEqual(list(rows), ["MSR_SI_pstate"])
        row = rows["MSR_SI_pstate"]
        self.assertEqual(row["aliases"], ["other_name"])
        self.assertEqual(row["features"], "one && two")
        self.assertEqual(row["revision"], "revA || revB")
        with self.assertRaises(ValueError):
            matrix.report(rows, reserved, {"other_name": {}}, set())

    def test_inconsistent_catalog(self):
        for change in ("duplicate", "missing", "release", "target", "repeated_index"):
            docs = documents()
            if change == "duplicate":
                docs.append(docs[-1])
            elif change == "missing":
                docs.pop()
            elif change == "release":
                docs[-1][1].find("commit_id").text = "old"
            elif change == "target":
                docs[1][1].find(".//a").set("href", "wrong.xml#MSR_SI_pstate")
            else:
                docs[0][1].remove(docs[0][1][0])
            with self.subTest(change=change), self.assertRaises(ValueError):
                matrix.catalog(docs)

    def test_stage_evidence(self):
        rows, reserved = matrix.catalog(documents())
        name = "MSR_SI_pstate"
        data = matrix.report(rows, reserved, {name: {"decode": "probe"}}, {"probe"})
        self.assertEqual(rows[name]["status"], "partial")
        self.assertIn("execution", rows[name]["gaps"])
        self.assertEqual(data["groups"]["group=system"]["verified_fraction"], 0)
        matrix.report(rows, reserved, {name: {"decode": "probe"}}, set())
        self.assertEqual(rows[name]["status"], "unverified")

    @patch.object(matrix.subprocess, "run")
    def test_skipped_is_not_evidence(self, run):
        for failure in ("skipped", "failure", "error"):
            result = ET.Element("testsuite")
            for name in set(matrix.HINT.values()):
                case = ET.SubElement(result, "testcase", name=name, status="run")
            ET.SubElement(case, failure)
            with patch.object(matrix.ET, "parse", return_value=result), self.assertRaises(ValueError):
                matrix.measure(Path("."), Path("unused.xml"))


if __name__ == "__main__":
    unittest.main()
