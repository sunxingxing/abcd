// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "corpus_inspection.h"

int main(int argc, char** argv) {
  return abcd::tools::RunCorpusInspection(
      argc, argv, abcd::tools::InspectionStage::kExceptionDispatch);
}
