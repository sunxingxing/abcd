// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;

void Check(const fs::path& probe, const fs::path& compiler, const string& stem, const string& program) {
  const fs::path source = stem + ".js";
  std::ofstream output(source, std::ios::binary);
  output << program;
  output.close();
  Require(output.good(), "cannot write " + source.string());

  for (const string level : {"0", "1"}) {
    const fs::path abc = stem + ".O" + level + ".abc";
    // Keep both SDK paths relative so Windows es2abc can open them under WSL.
    RunChecked({compiler.string(), "--module", "--merge-abc", "--opt-level=" + level,
                "--record-name=" + stem, "--output", abc.generic_string(), source.generic_string()});
    const auto result = RunChecked({probe.string(), fs::absolute(abc).string()});
    std::cout << stem << " O" << level << ' ' << result << std::flush;
  }
}

void Exercise(const fs::path& probe, const fs::path& compiler, int count) {
  const auto suffix = "_" + std::to_string(count);
  string self = "export class C {\n";
  string outer = "let outer = 7;\nexport class C {\n";
  string completed = "class C { static x = new C(); static getInstance() { return this.x; } }\n"
                     "export const values = [";
  string members = "export class C {\n";
  string nested = "export class C {\nstatic get() { ";
  for (int i = 0; i < count; ++i) {
    const auto index = std::to_string(i);
    self += "static x" + index + " = new C();\n";
    outer += "static x" + index + " = C.read(outer);\n";
    if (i) completed += ',';
    completed += "C.getInstance()";
    members += "static m" + index + "() { return C; }\n";
    nested += "function f" + index + "() { ";
  }
  // Each enclosing function forwards the result of its immediate child.
  nested += "return C; ";
  for (int i = count - 1; i >= 0; --i) nested += "} return f" + std::to_string(i) + "(); ";

  Check(probe, compiler, "self" + suffix, self + "}\n");
  Check(probe, compiler, "outer" + suffix, outer + "static read(value) { return value; }\n}\n");
  Check(probe, compiler, "completed" + suffix, completed + "];\n");
  Check(probe, compiler, "members" + suffix, members + "static x = C.m0();\n}\n");
  Check(probe, compiler, "nested_members" + suffix, nested + "}\nstatic x = C.get();\n}\n");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: class_self_initialization_scale_test probe compiler");
  const auto probe = fs::canonical(argv[1]);
  const auto compiler = fs::absolute(argv[2]);
  cli_fixture::Workspace workspace;
  for (int count : {200, 201, 400, 800}) Exercise(probe, compiler, count);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
