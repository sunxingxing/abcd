# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from check_architecture import check


class Architecture(unittest.TestCase):
    def test_native_boundaries(self):
        for layer, allowed, forbidden in [
                ("graph", "ir", "analysis"), ("native", "ir", "abc"),
                ("analysis", "ir", "native"),
                ("native", "graph", "analysis"), ("analysis", "graph", "native"),
                ("source", "graph", "native"),
                ("native", "artifact", "elf"), ("elf", "artifact", "arm64"),
                ("arm64", "native", "abc"), ("analysis", "abc", "arm64"),
                ("abi", "native", "ir"),
                ("abi", "native", "arm64"), ("arm64", "native", "abi"),
                ("artifact", "base", "source")]:
            self.assertFalse(list(check(f"src/{layer}/probe.cc", f'#include "abcd/{allowed}/types.h"')))
            self.assertTrue(list(check(f"src/{layer}/probe.cc", f'#include "abcd/{forbidden}/types.h"')))

    def test_shared_analysis_uses_explicit_target_order(self):
        for path in ("include/abcd/ir/effect.h", "src/graph/view.cc"):
            for expression in ("std::endian::native", "endian ::\n native",
                               "__BYTE_ORDER__", "__BYTE_ORDER", "__AARCH64EB__",
                               "__LITTLE_ENDIAN__"):
                with self.subTest(path=path, expression=expression):
                    issues = list(check(path, "// target order\n" + expression))
                    self.assertEqual(issues, [(2, "host byte order in shared analysis")])
            for code in ("if (target == std::endian::little) {}",
                         "/* __AARCH64EB__ */ // std::endian::native",
                         'auto label = "__BYTE_ORDER__";', "target_endian::native_layout"):
                self.assertFalse(list(check(path, code)))
        self.assertFalse(list(check("src/abc/reader.cc",
                                    "if constexpr (std::endian::native == std::endian::little) {}")))

    def test_native_renderer_consumes_layout(self):
        path = "src/arm64/render.cc"
        self.assertTrue(list(check(path, "native::PlanControl(graph);")))
        self.assertFalse(list(check(path, "auto layout = function.layout;")))

    def test_ir_has_no_engine_dependencies(self):
        for layer in ("graph", "abc", "native", "artifact", "analysis", "arm64", "source"):
            self.assertTrue(list(check("include/abcd/ir/probe.h",
                                       f'#include "abcd/{layer}/types.h"')))

    def test_graph_has_no_frontend_dependencies(self):
        for layer in ("abc", "native", "artifact", "analysis", "arm64", "source"):
            self.assertTrue(list(check("include/abcd/graph/probe.h",
                                       f'#include "abcd/{layer}/types.h"')))

    def test_factory_is_sole_composition_root(self):
        for layer in ("elf", "abi", "arm64", "native"):
            include = f'#include "abcd/{layer}/details.h"'
            self.assertFalse(list(check("src/artifact/factory.cc", include)))
            for other in ("tools/export.cc", "include/abcd/artifact/frontend.h",
                          "src/artifact/other.cc"):
                self.assertTrue(list(check(other, include)))

    def test_pgo_archive_boundaries(self):
        guard = Path(__file__).resolve().parents[2] / "cmake/Architecture.cmake"
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.20)
project(check_links NONE)
foreach(name native file abc analysis source source_part2 structure corpus json)
  add_library(abcd_${name} INTERFACE)
endforeach()
target_link_libraries(abcd_source INTERFACE abcd_source_part2)
target_link_libraries(abcd_source_part2 INTERFACE abcd_analysis abcd_json)
if(INVALID)
  target_link_libraries(abcd_source_part2 INTERFACE abcd_structure)
endif()
include("${GUARD}")
""", encoding="utf-8")
            for invalid in ("OFF", "ON"):
                result = subprocess.run(["cmake", "-S", folder, "-B", str(root / "build"),
                                         f"-DGUARD={guard.as_posix()}", f"-DINVALID={invalid}"],
                                        capture_output=True, text=True)
                if invalid == "OFF":
                    self.assertEqual(result.returncode, 0, result.stderr)
                else:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("abcd_source_part2 -> abcd_structure", " ".join(result.stderr.split()))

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
