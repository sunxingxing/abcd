// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "export_directory.h"
#include "native_export.h"

#include <fstream>
#include <iostream>
#include <sstream>

int main() {
  using namespace abcd;
  namespace fs = std::filesystem;
  std::error_code error;
  const auto directory = tools::CreateExportDirectory(
      fs::temp_directory_path() / "abcd-input-dispatch-test", error);
  if (error || directory.empty()) return 1;
  const auto input = directory / "test.abc";
  const auto output = directory / "output";
  bool ok = [&] {
    std::ofstream(input, std::ios::binary).write("\x7f" "ELF", 4);
    auto opened = corpus::AbcFile::Open(input);
    const auto* file = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
    if (!file || !(**file).Snapshot().empty()) return false;
    // Exercise the real positional reader without preparing a snapshot.
    std::ostringstream response;
    auto* previous = std::cout.rdbuf(response.rdbuf());
    const auto result = tools::DispatchInput(**file, &output, true, false, {}, {});
    std::cout.rdbuf(previous);
    auto* status = std::get_if<int>(&result);
    return status && *status == 1 && !fs::exists(output) &&
        response.str().find("snapshot_required") != std::string::npos;
  }();
  fs::remove_all(directory);
  if (!ok) std::cerr << "streaming ELF was not recognized before export\n";
  return ok ? 0 : 1;
}
