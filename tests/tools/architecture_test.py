# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from check_architecture import check


class Architecture(unittest.TestCase):
    def test_dependencies(self):
        for path, header in (
            ("src/analysis/flow.cc", "../source/control_plan.h"),
            ("src/abc/input.cc", "abcd/analysis/value_ir.h"),
            ("src/source/plan.cc", "abcd/corpus/manifest.h"),
            ("src/phase_arena.h", "source/tree_flow.h"),
            ("include/abcd/source/api.h", "../../../src/source/detail.h"),
            ("tools/export.cc", "../tests/support/helper.h"),
            ("src/source/flow.cc", "../../tools/record_pipeline.h"),
        ):
            with self.subTest(path=path):
                self.assertTrue(list(check(path, f'#include "{header}"')))
        self.assertTrue(list(check("src/analysis/x.cc", "# include <abcd/source/api.h>")))

    def test_ownership(self):
        printer = "src/source/tree_printer.cc"
        code = '/* BuildControlPlan(x); */\nconst char* s = "Budget";\n// budget\n'
        self.assertFalse(list(check(printer, code)))
        self.assertCountEqual([line for line, _ in check(printer, code +
                         "analysis::SolveProjectionDomains\n(input);\nWorkBudget b;")], [4, 6])
        self.assertFalse(list(check("src/source/plan.cc",
                         '#include "abcd/analysis/value_ir.h"\nBuildControlPlan(input);')))
        self.assertFalse(list(check("src/analysis/x.cc", '#include "abcd/corpus/abc_file.h"')))


if __name__ == "__main__":
    unittest.main()
