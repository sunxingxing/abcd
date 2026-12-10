#include "staged_tree.h"

#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <chrono>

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
#if defined(_WIN32)
abcd::corpus::detail::WindowsHandle OpenReader(const std::filesystem::path& path) {
  return abcd::corpus::detail::WindowsHandle(CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
}
#endif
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

#if defined(_WIN32)
  const auto transient_destination = workspace.path / "transient-output";
  {
    StagedTree tree(transient_destination);
    Check(!tree.path.empty(), "create transient-file staging");
    std::ofstream(tree.path / "source.mjs") << "transient source";
    auto reader = OpenReader(tree.path / "source.mjs");
    Check(bool(reader), "open transient source reader");
    Check(!MoveFileExW(tree.path.c_str(), transient_destination.c_str(), MOVEFILE_WRITE_THROUGH),
          "source reader must block native directory rename");
    std::thread release([reader = std::move(reader)] {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    const bool published = tree.Publish(transient_destination, error);
    release.join();
    Check(published, "retry publication when a temporary reader releases the file");
  }
  Check(Read(transient_destination / "source.mjs") == "transient source", "publish transiently occupied output");
  const auto occupied_destination = workspace.path / "occupied-output";
  {
    StagedTree tree(occupied_destination);
    Check(!tree.path.empty(), "create occupied-file staging");
    std::ofstream(tree.path / "source.mjs") << "locked source";
    // Readers such as indexers can temporarily deny a directory rename.
    auto reader = OpenReader(tree.path / "source.mjs");
    Check(bool(reader), "open source reader");
    Check(!tree.Publish(occupied_destination, error), "report occupied-file publication failure");
    Check(error.value() == ERROR_ACCESS_DENIED || error.value() == ERROR_SHARING_VIOLATION,
          "report native sharing failure");
    Check(!fs::exists(occupied_destination), "do not publish occupied output");
    Check(Read(tree.path / "source.mjs") == "locked source", "keep source while occupied");
    CloseHandle(reader.Release());
    Check(tree.Publish(occupied_destination, error), "allow publication after reader releases file");
  }
  Check(Read(occupied_destination / "source.mjs") == "locked source", "retain recovered occupied output");
#endif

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
