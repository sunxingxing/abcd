// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/semantic_ir.h"
#include "abcd/analysis/isa_catalog.h"
#include <array>
#include <cstdlib>
#include <variant>
#include <vector>
#include "analysis/ssa_fixture.h"
#include "skipped_branches.h"

namespace {
using namespace abcd;
using Op = abc::Opcode;
using test::Check;
constexpr auto Byte(Op opcode) { return static_cast<std::uint8_t>(opcode); }
constexpr auto kUnsupported = Byte(Op::kJSTRICTEQNULL_IMM8);

void CheckSkippedBranches() {
  const auto lift = [](const abc::MethodBody& body) {
    return analysis::BuildSemanticMethod(body, abc::ProfileId::kDynamic1206, 4);
  };
  const auto refuses = [&](const abc::MethodBody& body) {
    const auto result = lift(body);
    const auto* error = std::get_if<analysis::SemanticFailure>(&result);
    return error && error->kind == analysis::SemanticError::kNonExecutableInstruction;
  };
  for (const auto jump : {Op::kJEQZ_IMM8, Op::kJNEZ_IMM8}) {
    for (const std::uint8_t value : {0, 1}) {
      auto body = test::Body({Byte(Op::kLDAI_IMM32), value, 0, 0, 0,
                              Byte(jump), 4, kUnsupported, 0, Byte(Op::kRETURN)});
      Check(refuses(body));
      analysis::ProjectSkippedBranches(body);
      const auto& code = body.instructions;
      Check(code.size() == 4 && code.front().decoded.opcode == Op::kLDAI_IMM32);
      Check(code.back().offset.value == 9 && code.back().decoded.opcode == Op::kRETURN);
      if ((value == 0) == (jump == Op::kJEQZ_IMM8)) {
        Check(std::holds_alternative<analysis::SemanticMethod>(lift(body)));
        for (const auto i : {1, 2}) {
          Check(code[i].decoded.opcode == Op::kNOP && code[i].decoded.size == 2);
          Check(!code[i].branch_target && !code[i].decoded.branch_delta);
        }
      } else {
        Check(refuses(body) && code[1].decoded.opcode == jump);
      }
    }
  }
  for (const std::uint8_t entry : {7, 9}) {
    // A second edge can bypass the load or enter the skipped region.
    auto body = test::Body({Byte(Op::kJNEZ_IMM8), entry, Byte(Op::kLDAI_IMM32), 0, 0, 0, 0,
                            Byte(Op::kJEQZ_IMM8), 4, kUnsupported, 0, Byte(Op::kRETURN)});
    analysis::ProjectSkippedBranches(body);
    Check(refuses(body));
    auto caught = test::Body({Byte(Op::kLDAI_IMM32), 0, 0, 0, 0, Byte(Op::kJEQZ_IMM8), 4,
                              kUnsupported, 0, Byte(Op::kRETURN)});
    caught.handlers.push_back({{}, {static_cast<std::uint32_t>(entry - 2)}, 2});
    analysis::ProjectSkippedBranches(caught);
    Check(caught.instructions[1].decoded.opcode == Op::kJEQZ_IMM8);
    Check(caught.instructions[2].decoded.opcode == Op::kJSTRICTEQNULL_IMM8);
  }
  // An incoming edge at an unconditional guard does not change its target.
  auto body = test::Body({Byte(Op::kJEQZ_IMM8), 2, Byte(Op::kJMP_IMM16), 5, 0,
                          kUnsupported, 0, Byte(Op::kRETURNUNDEFINED)});
  analysis::ProjectSkippedBranches(body);
  Check(body.instructions[0].branch_target == abc::CodeOffset{2});
  Check(body.instructions[1].decoded.opcode == Op::kNOP);
  Check(body.instructions[2].decoded.opcode == Op::kNOP);
}
}  // namespace
int main() {
  CheckSkippedBranches();
  using namespace abcd;
  static_assert(static_cast<unsigned>(analysis::SemanticError::kResourceLimit) == 6);
  static_assert(static_cast<unsigned>(analysis::SemanticError::kNonExecutableInstruction) == 7);
  for (const auto n : {200,201,400,800}) {
    std::vector<std::uint8_t> islands;
    for (int i = 0; i < n; ++i)
      islands.insert(islands.end(), {Byte(Op::kJMP_IMM8), 4, kUnsupported, 0});
    islands.push_back(Byte(Op::kRETURNUNDEFINED));
    auto repeated = test::Body(islands);
    analysis::ProjectSkippedBranches(repeated);
    for (int i = 0; i < n * 2; ++i) Check(repeated.instructions[i].decoded.opcode == Op::kNOP);
    for (int i=0;i<n;++i) for (const auto opcode : analysis::kNonExecutableBranches) {
      const auto* spec = analysis::FindPinnedInstruction(opcode);
      Check(spec != nullptr);
      std::array<std::uint8_t, 8> bytes{};
      bytes[0] = static_cast<std::uint8_t>(opcode);
      const auto decoded = abc::DecodeInstruction(std::span(bytes).first(spec->size), abc::ProfileId::kDynamic1206);
      const auto* instruction = std::get_if<abc::DecodedInstruction>(&decoded);
      Check(instruction != nullptr);
      abc::BodyInstruction site{{0}, *instruction, abc::CodeOffset{0}};
      const auto lifted = analysis::LiftSemanticInstruction(site, abc::ProfileId::kDynamic1206, 4);
      const auto* failure = std::get_if<analysis::SemanticFailure>(&lifted);
      Check(failure && failure->kind == analysis::SemanticError::kNonExecutableInstruction);
      Check(failure->pc.value == 0 && failure->non_executable == analysis::NonExecutable(opcode));
      // A missing resolved target is malformed input, not runtime evidence.
      site.branch_target.reset();
      Check(std::get<analysis::SemanticFailure>(analysis::LiftSemanticInstruction(site,
          abc::ProfileId::kDynamic1206,4)).kind == analysis::SemanticError::kMalformedInstruction);
    }
  }
  Check(!analysis::NonExecutable(abc::Opcode::kJEQZ_IMM8));
  Check(!analysis::NonExecutable(abc::Opcode::kJNEZ_IMM16));
  Check(!analysis::NonExecutable(abc::Opcode::kDYNAMICIMPORT));
}
