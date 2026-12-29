// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "check_architecture.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
namespace fs = std::filesystem;
using Diagnostics = std::vector<std::string>;

void Write(const fs::path& path, std::string_view text) {
  fs::create_directories(path.parent_path());
  std::ofstream file;
  file.exceptions(std::ios::failbit | std::ios::badbit);
  file.open(path, std::ios::binary);
  file << text;
  file.close();
}

struct Fixture {
  const fs::path root = "architecture-test-" + std::to_string(std::random_device{}());

  Fixture() {
    if (!fs::create_directory(root)) throw std::runtime_error("Fixture directory already exists");
  }
  Fixture(const Fixture&) = delete;
  Fixture& operator=(const Fixture&) = delete;
  ~Fixture() {
    std::error_code error;
    fs::remove_all(root, error);
    if (error) std::cerr << "Cannot remove " << root << ": " << error.message() << '\n';
  }

  Diagnostics Check(const std::string& path, const std::string& code) const {
    const auto file = root / path;
    Write(file, code);
    auto issues = abcd::architecture::Check(root);
    fs::remove(file);
    return issues;
  }

  void Expect(const std::string& path, const std::string& code, bool forbidden) const {
    const auto issues = Check(path, code);
    if (forbidden ? issues.empty() : !issues.empty()) {
      throw std::runtime_error(path + ": " + code + "\n" +
                               (forbidden ? "Expected a violation" : issues.front()));
    }
  }
};

std::string Include(const std::string& layer) {
  return "#include \"abcd/" + layer + "/types.h\"";
}

void NativeBoundaries(const Fixture& fixture) {
  struct Boundary {
    const char* layer;
    const char* allowed;
    const char* forbidden;
  };
  constexpr Boundary cases[] = {
      {"graph", "ir", "analysis"}, {"native", "ir", "abc"},
      {"analysis", "ir", "native"}, {"native", "graph", "analysis"},
      {"analysis", "graph", "native"}, {"source", "graph", "native"},
      {"native", "artifact", "elf"}, {"elf", "artifact", "arm64"},
      {"arm64", "native", "abc"}, {"analysis", "abc", "arm64"},
      {"abi", "native", "ir"}, {"abi", "native", "arm64"},
      {"arm64", "native", "abi"}, {"artifact", "base", "source"}};
  for (const auto& [layer, allowed, forbidden] : cases) {
    const auto path = std::string("src/") + layer + "/probe.cc";
    fixture.Expect(path, Include(allowed), false);
    fixture.Expect(path, Include(forbidden), true);
  }
}

void ExplicitTargetOrder(const Fixture& fixture) {
  for (const std::string path : {"include/abcd/ir/effect.h", "src/graph/view.cc"}) {
    for (const std::string expression : {"std::endian::native", "endian ::\n native",
                                         "__BYTE_ORDER__", "__BYTE_ORDER", "__AARCH64EB__",
                                         "__LITTLE_ENDIAN__"}) {
      const auto issues = fixture.Check(path, "// target order\n" + expression);
      if (issues != Diagnostics{path + ":2: host byte order in shared analysis"}) {
        throw std::runtime_error(path + ": wrong byte order diagnostics for " + expression);
      }
    }
    for (const auto* code : {"if (target == std::endian::little) {}",
                             "/* __AARCH64EB__ */ // std::endian::native",
                             "auto label = \"__BYTE_ORDER__\";", "target_endian::native_layout"}) {
      fixture.Expect(path, code, false);
    }
  }
  fixture.Expect("src/abc/reader.cc",
                 "if constexpr (std::endian::native == std::endian::little) {}", false);
}

void LayerContracts(const Fixture& fixture) {
  for (const auto* path : {"src/arm64/render.cc", "src/source/tree_printer.cc"}) {
    fixture.Expect(path, "index.RecoverDispatch(id, targets);", true);
    fixture.Expect(path, "ResolveSealedCalls(flow, abi, domain);", true);
    fixture.Expect(path, "view.MatchesTransfer(site, kind, tail);", false);
  }
  for (const auto* path : {"src/native/call_index.cc", "src/analysis/call_operands.cc"})
    fixture.Expect(path, "#include \"abcd/ir/call_view.h\"", false);
  fixture.Expect("include/abcd/ir/call_view.h", "#include \"abcd/native/call_view.h\"", true);
  fixture.Expect("tools/native_export.cc", "#include \"abcd/ir/memory_range.h\"", true);
  fixture.Expect("tools/native_export.cc", "#include \"abcd/artifact/stack_aliases.h\"", false);
  fixture.Expect("src/arm64/render.cc", "native::PlanControl(graph);", true);
  fixture.Expect("src/arm64/render.cc", "auto layout = function.layout;", false);
  for (const auto* layer : {"graph", "abc", "native", "artifact", "analysis", "arm64", "source"}) {
    fixture.Expect("include/abcd/ir/probe.h", Include(layer), true);
  }
  for (const auto* layer : {"abc", "native", "artifact", "analysis", "arm64", "source"}) {
    fixture.Expect("include/abcd/graph/probe.h", Include(layer), true);
  }
  for (const std::string layer : {"elf", "abi", "arm64", "native"}) {
    const auto include = "#include \"abcd/" + layer + "/details.h\"";
    fixture.Expect("src/artifact/factory.cc", include, false);
    for (const auto* other : {"tools/export.cc", "include/abcd/artifact/frontend.h",
                              "src/artifact/other.cc"}) {
      fixture.Expect(other, include, true);
    }
  }
}

void Dependencies(const Fixture& fixture) {
  struct Dependency {
    const char* path;
    const char* header;
  };
  constexpr Dependency cases[] = {
      {"src/analysis/flow.cc", "../source/control_plan.h"},
      {"src/abc/input.cc", "abcd/analysis/value_ir.h"},
      {"src/source/plan.cc", "abcd/corpus/manifest.h"},
      {"src/phase_arena.h", "source/tree_flow.h"},
      {"src/phase_arena.h", "worker_context.h"},
      {"src/native/values.cc", "../worker_context.h"},
      {"include/abcd/source/api.h", "../../../src/source/detail.h"},
      {"tools/export.cc", "../tests/support/helper.h"},
      {"src/source/flow.cc", "../../tools/record_pipeline.h"}};
  for (const auto& [path, header] : cases) {
    fixture.Expect(path, std::string("#include \"") + header + "\"", true);
  }
  fixture.Expect("src/native/values.cc", "#include \"../phase_arena.h\"", false);
  fixture.Expect("src/analysis/x.cc", "# include <abcd/source/api.h>", true);
}

void Ownership(const Fixture& fixture) {
  const std::string printer = "src/source/tree_printer.cc";
  const std::string code = "/* BuildControlPlan(x); */\nconst char* s = \"Budget\";\n// budget\n";
  fixture.Expect(printer, code, false);
  fixture.Expect(printer, R"test(auto text = R"tag(
#include "abcd/native/operation.h"
PlanControl(graph); WorkBudget b;
)tag";)test", false);
  fixture.Expect(printer, "PlanControl /* comment */\n (graph);", true);
  fixture.Expect(printer, "auto n = 1'024; WorkBudget b;", true);
  fixture.Expect("src/graph/view.cc", "std::endian /* order */ :: native", true);
  auto issues = fixture.Check(printer, code + "analysis::SolveProjectionDomains\n(input);\nWorkBudget b;");
  std::ranges::sort(issues);
  if (issues.size() != 2 || !issues[0].starts_with(printer + ":4: ") ||
      !issues[1].starts_with(printer + ":6: ")) {
    throw std::runtime_error("Expected only tree_printer.cc violations on lines 4 and 6");
  }
  fixture.Expect("src/source/plan.cc",
                 "#include \"abcd/analysis/value_ir.h\"\nBuildControlPlan(input);", false);
  fixture.Expect("src/analysis/x.cc", "#include \"abcd/corpus/abc_file.h\"", false);
}

void PgoArchiveBoundaries(const fs::path& root) {
  const auto source = fs::path(__FILE__).parent_path().parent_path().parent_path();
  const auto guard = fs::canonical(source / "cmake/Architecture.cmake");
  Write(root / "CMakeLists.txt", R"(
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
include([==[)" + guard.generic_string() + "]==])\n");

  // Only the generated directory name and fixed options enter the shell command.
  const auto folder = root.string();
  for (bool invalid : {false, true}) {
    const auto command = "cmake -S " + folder + " -B " + folder + "/build -DINVALID=" +
                         (invalid ? "ON" : "OFF") + " 2>" + folder + "/stderr.txt";
    const int status = std::system(command.c_str());
    std::ifstream errors(root / "stderr.txt");
    std::string message;
    for (std::string word; errors >> word;) message += word + " ";
    if (!invalid && status != 0) throw std::runtime_error("Valid links rejected: " + message);
    if (invalid && (status == 0 || message.find("abcd_source_part2 -> abcd_structure") ==
                                       std::string::npos)) {
      throw std::runtime_error("Expected forbidden archive link diagnostic: " + message);
    }
  }
}
}  // namespace

int main() try {
  const Fixture fixture;
  for (const auto* folder : {"include/abcd", "src", "tools"}) {
    fs::create_directories(fixture.root / folder);
  }
  NativeBoundaries(fixture);
  ExplicitTargetOrder(fixture);
  LayerContracts(fixture);
  Dependencies(fixture);
  Ownership(fixture);
  PgoArchiveBoundaries(fixture.root);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
