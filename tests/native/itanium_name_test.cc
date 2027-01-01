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
  for (auto name : {"walk", "_Z", "_Z4walk", "_Z04walkv", "_Z0v", "_Z18446744073709551616av",
                    "_Z7shortv", "_ZN4walkEv", "_ZN2io3BoxD0Ei", "_ZNK3BoxC1Ev", "_Z1aR",
                    "_Z1aKKi", "_Z1aPRi", "_Z1aRv", "_Z1aiv", "_Z1azi", "_Z1av.cold", "_Z1aS_",
                    "_Z1aIiEvi", "_Z3a\nbv", "_Z3a/bv", "_Z3a\"bv", "_ZN2io3Boxv"})
    Check(name);
  for (auto n : {200, 201, 402, 804, 65536}) {
    const std::string prefix(n, 'P');
    Check("_Z1a" + prefix + "i", "a(int" + std::string(n, '*') + ")");
    Check("_Z1a" + prefix);
  }
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
