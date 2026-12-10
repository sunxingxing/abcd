#include "staged_tree.h"

#include <fstream>
#include <iostream>
#include <string>

namespace {
void Check(bool condition, const char* message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}
std::string Read(const std::filesystem::path& path) {
  std::ifstream file(path);
  return {std::istreambuf_iterator<char>(file), {}};
}
}

int main() {
  namespace fs = std::filesystem;
  using abcd::tools::StagedTree;
  // Every mutation is confined to the fresh tree owned by this test.
  StagedTree workspace("staged-tree-test");
  Check(!workspace.path.empty(), "create test workspace");
  const auto destination = workspace.path / "output";
  fs::path staging;
  std::error_code error;
  {
    StagedTree tree(destination);
    staging = tree.path;
    Check(!staging.empty(), "create output staging");
    std::ofstream(staging / "source.mjs") << "export const value = 42;\n";
    fs::create_directory(destination);
    std::ofstream(destination / "existing.txt") << "untouched";
    Check(!tree.Publish(destination, error), "refuse a racing existing destination");
    Check(bool(error), "report the filesystem publication error");
  }
  Check(Read(destination / "existing.txt") == "untouched", "preserve existing destination");
  Check(Read(staging / "source.mjs") == "export const value = 42;\n",
        "failed publication must retain recovered source after destruction");

  const auto empty_destination = workspace.path / "empty-output";
  fs::create_directory(empty_destination);
  {
    StagedTree tree(empty_destination);
    Check(!tree.path.empty(), "create empty-destination staging");
    staging = tree.path;
    std::ofstream(staging / "source.mjs") << "recoverable";
    Check(!tree.Publish(empty_destination, error), "never replace even an empty destination");
  }
  Check(fs::is_empty(empty_destination), "leave racing empty destination unchanged");
  Check(Read(staging / "source.mjs") == "recoverable", "retain empty-collision output");

  const auto successful = workspace.path / "successful";
  {
    StagedTree tree(successful);
    Check(!tree.path.empty(), "create successful staging");
    std::ofstream(tree.path / "source.mjs") << "published";
    Check(tree.Publish(successful, error), "publish a fresh destination");
    Check(!error, "clear previous publication error on success");
  }
  Check(Read(successful / "source.mjs") == "published", "retain published output");
  {
    StagedTree tree(workspace.path / "abandoned");
    Check(!tree.path.empty(), "create abandoned staging");
    staging = tree.path;
    std::ofstream(staging / "scratch") << "unfinished";
  }
  Check(!fs::exists(staging), "clean staging before publication is attempted");
}
