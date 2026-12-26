// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunCombined;
using std::string;
using Command = std::vector<string>;

void CheckSuccess(const Command& command, const string& message) {
  const auto result = RunCombined(command);
  Require(result.status == 0, message + ": " + result.output);
}

void CheckPin(const string& cmake, const fs::path& project, const fs::path& pinned,
              const string& ruby) {
  const auto root = fs::current_path();
  const auto source = root / "source";
  const auto build = root / "build";
  const auto isa = root / "isa";
  const auto templates = source / "tools/templates";
  fs::create_directories(templates);
  fs::create_directory(isa);
  constexpr const char* inputs[] = {"isa.yaml", "isapi.rb", "gen.rb"};
  for (const auto* name : inputs) fs::copy_file(pinned / name, isa / name);
  for (const auto* name : {"isa_opcode.h.erb", "isa_table.inc.erb", "isa_cases.inc.erb",
                           "isa_flow.inc.erb", "access_catalog.inc.erb", "isa_catalog.inc.erb"}) {
    fs::copy_file(project / "tools/templates" / name, templates / name);
  }
  std::ofstream file(source / "CMakeLists.txt");
  file << "cmake_minimum_required(VERSION 3.20)\n"
          "project(isa_pin LANGUAGES CXX)\n"
          "include([==[" << (project / "cmake/IsaDependency.cmake").generic_string() << "]==])\n";
  file.close();
  Require(file.good(), "cannot write fixture CMakeLists.txt");

  const Command configure{cmake, "-S", source.string(), "-B", build.string(),
                          "-DABCD_ISA_ROOT=" + isa.generic_string(), "-DRuby_EXECUTABLE=" + ruby};
  CheckSuccess(configure, "valid pinned ISA configure failed");
  CheckSuccess({cmake, "--build", build.string(), "--target", "abcd_isa_generated"},
               "valid pinned ISA build failed");

  const auto header = build / "generated/abcd/abc/generated_isa.h";
  for (const string name : inputs) {
    const auto before = fs::last_write_time(header);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::ofstream changed(isa / name, std::ios::app | std::ios::binary);
    changed << "\n# pin-change regression fixture\n";
    changed.close();
    Require(changed.good(), "cannot modify fixture " + name);

    const auto result = RunCombined({cmake, "--build", build.string(), "--parallel", "2",
                                     "--target", "abcd_isa_generated"});
    const auto& output = result.output;
    Require(result.status != 0 && output.find("Pinned ISA input changed") != string::npos,
            "changed " + name + " was not rejected:\n" + output);
    Require(fs::last_write_time(header) == before,
            "generator ran before " + name + " pin verification");
    fs::copy_file(pinned / name, isa / name, fs::copy_options::overwrite_existing);
    CheckSuccess(configure, "restored " + name + " configure failed");
  }
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 5, "usage: isa_pin_test cmake source_root isa_root ruby");
  const auto project = fs::absolute(argv[2]);
  const auto pinned = fs::absolute(argv[3]);
  cli_fixture::Workspace workspace;
  CheckPin(argv[1], project, pinned, argv[4]);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
