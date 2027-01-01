// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/itanium_name.h"

#include <iostream>
#include <stdexcept>

namespace {
void Check(std::string_view input, std::string_view expected = {}) {
  const auto result = abcd::artifact::ItaniumFunctionSpelling(input);
  if (expected.empty() ? result.has_value() : !result || *result != expected)
    throw std::runtime_error(std::string(input) + " -> " + result.value_or("<none>"));
}
}  // namespace

int main() try {
  Check("_Z4walkv", "walk()");
  Check("_ZNK4work4Node4readEPKcm", "work::Node::read(char const*, unsigned long) const");
  Check("_ZNVR3Box4tickERKi", "Box::tick(int const&) volatile &");
  Check("_Z4takeON2io6BufferEPKPi", "take(io::Buffer&&, int* const*)");
  Check("_ZSt5flushPv", "std::flush(void*)");
  Check("_ZN3BoxC2Eib", "Box::Box(int, bool)");
  Check("_ZN2io3BoxD0Ev", "io::Box::~Box()");
  Check("_Z3logPKcz", "log(char const*, ...)");
  Check("_Z4sendPKcS0_", "send(char const*, char const*)");
  Check("_Z3Box3BoxS_", "Box(Box, Box)");
  Check("_Z1fPKvRS_");
  Check("_ZN2io3BoxC1ERKS0_", "io::Box::Box(io::Box const&)");
  Check("_ZNK2io3Box4readERKNS_4FileES3_", "io::Box::read(io::File const&, io::File const&) const");
  Check("_Z4copyN2io3BoxENS_4FileES0_S1_", "copy(io::Box, io::File, io::Box, io::File)");
  Check("_Z4pairPViRS_S0_", "pair(int volatile*, int volatile&, int volatile*)");
  Check("_Z1fPVKiS0_", "f(int const volatile*, int const volatile*)");
  Check("_Z1fPiPS_S0_", "f(int*, int**, int**)");
  Check("_Z1fSt9exceptionS_", "f(std::exception, std::exception)");
  Check("_Z1fO3BoxS0_", "f(Box&&, Box&&)");
  Check("_Z1fPPPPPPPPPPPPiSA_", "f(int************, int************)");
  Check("_Z1fPPPPPPPPPPPPiSa_");
  Check("_Z1f" + std::string(38, 'P') + "iS10_",
        "f(int" + std::string(38, '*') + ", int" + std::string(38, '*') + ")");
  for (auto name : {"_Z1fiS_", "_Z1fPiS0_", "_Z1fPiS", "_Z1fPiS00_", "_Z1fPiaSa_",
                    "_Z1fPiSZZZZZZZZZZZZZZZZZZZZZZ_", "_Z1fPiNS_3BoxE", "_Z1fRiPS_",
                    "_Z1fRiOS_", "_Z1fPKiKS_", "_Z1fPKiS_", "_Z1fPKiPKS_", "_Z1fPiS_-"})
    Check(name);
  for (auto name : {"walk", "_Z", "_Z4walk", "_Z04walkv", "_Z0v", "_Z18446744073709551616av",
                    "_Z7shortv", "_ZN4walkEv", "_ZN2io3BoxD0Ei", "_ZNK3BoxC1Ev", "_Z1aR",
                    "_Z1aKKi", "_Z1aPRi", "_Z1aRv", "_Z1aiv", "_Z1azi", "_Z1av.cold", "_Z1aS_",
                    "_Z1aIiEvi", "_Z3a\nbv", "_Z3a/bv", "_Z3a\"bv", "_ZN2io3Boxv"})
    Check(name);
  for (auto n : {200, 201, 402, 804, 65536}) {
    const std::string prefix(n, 'P');
    Check("_Z1a" + prefix + "i", "a(int" + std::string(n, '*') + ")");
    Check("_Z1a" + prefix);
    {
      std::string repeated = "_Z1fPi", expected = "f(int*";
      for (int i = 0; i < n; ++i) {
        repeated += "S_";
        expected += ", int*";
      }
      Check(repeated, expected + ")");
      Check(repeated + "S1_");
    }
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
