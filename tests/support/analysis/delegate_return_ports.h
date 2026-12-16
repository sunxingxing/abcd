// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_TEST_ANALYSIS_DELEGATE_RETURN_PORTS_H_
#define ABCD_TEST_ANALYSIS_DELEGATE_RETURN_PORTS_H_

#include <algorithm>
#include <iostream>

#include <nlohmann/json.hpp>

#include "abcd/abc/call_type.h"
#include "abcd/abc/method_attributes.h"
#include "../../../src/analysis/capture_flow.h"
#include "../../../src/source/generator_completion.h"
#include "../../../src/source/generator_delegate_cleanup.h"
#include "../../../src/source/generator_delegate_flow.h"
#include "ssa_fixture.h"

namespace abcd::test {
inline void PrintDelegateReturnPorts(const char* path) {
  using namespace analysis;
  using abc::Opcode;
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(
      abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  auto results = nlohmann::json::array();
  for (const auto& method : index.methods) {
    if (!method.code) continue;
    const auto attributes = abc::DecodeMethodAttributes(method.access_flags, header.profile);
    const auto* kind = std::get_if<abc::MethodAttributes>(&attributes);
    if (!kind || (kind->kind != abc::FunctionKind::kAsyncGenerator &&
                  kind->kind != abc::FunctionKind::kGenerator)) continue;
    const bool async = kind->kind == abc::FunctionKind::kAsyncGenerator;
    const auto call = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method.annotations));
    const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(call.value)));
    const auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method.code));
    const auto& sites = body.instructions;
    ExceptionDispatch dispatch;
    const auto flow = std::get<ExceptionFlow>(
        BuildCaptureFlow(body, header.profile, frame.registers, &frame, &dispatch));
    const auto ssa = std::get<ExceptionSsa>(ExceptionSsa::Build(flow, frame.registers));
    const auto created = std::ranges::find_if(sites, [async](const auto& site) {
      return site.decoded.opcode == (async ? Opcode::kCREATEASYNCGENERATOROBJ_V8 : Opcode::kCREATEGENERATOROBJ_V8);
    });
    Check(created != sites.end() && created + 1 != sites.end() && (created + 1)->decoded.opcode == Opcode::kSTA_V8);
    const auto state = abc::RegisterId{static_cast<std::uint32_t>((created + 1)->decoded.operands[0].raw_bits)};
    const source::GeneratorNames names{*file, header, index, method.offset};
    std::vector<source::DelegateModeFact> constants(ssa.Values().size());
    source::DelegateOrigins origins{static_cast<std::size_t>(created - sites.begin()), {}};
    const auto acquire = [async](const auto& site) {
      const auto op = site.decoded.opcode;
      return async ? op == Opcode::kGETASYNCITERATOR_IMM8 :
          op == Opcode::kGETITERATOR_IMM8 || op == Opcode::kGETITERATOR_IMM16;
    };
    for (auto next = std::find_if(created + 2, sites.end(), acquire); next != sites.end();) {
      const auto begin = next;
      next = std::find_if(begin + 1, sites.end(), acquire);
      // Probe nested acquisitions across the full synchronous method. Only
      // the raw protocol determines which return paths belong to this yield.
      const auto limit = async ? static_cast<std::size_t>(next - sites.begin()) : sites.size();
      const auto proof = source::ProveGeneratorDelegateFlow(body, begin - sites.begin(), limit,
          state, frame, names, flow, dispatch, ssa, constants,
          async ? YieldExecution::kAsynchronous : YieldExecution::kSynchronous, &origins);
      const auto* open = std::get_if<source::DelegateOpenReturns>(&proof);
      if (!open) continue;
      const auto port = [&](const std::optional<source::DelegateReturnPort>& found) -> nlohmann::json {
        if (!found) return nullptr;
        const auto& from = flow.nodes[found->edge.source.value];
        const auto& to = flow.nodes[from.successors[found->edge.successor].target.value];
        Check(from.phase == ExceptionPhase::kCommit && to.phase == ExceptionPhase::kBefore &&
            sites[to.instruction.value].offset == found->entry);
        auto uses = nlohmann::json::array();
        for (const auto& use : found->transported) {
          const auto& node = flow.nodes[use.before.value];
          Check(node.phase == ExceptionPhase::kBefore);
          const auto reads = ssa.Reads(use.before);
          Check(std::ranges::find(reads, use.value, &SsaRead::value) != reads.end());
          const auto instruction = node.instruction.value;
          const auto start = method.code->instruction_offset.value;
          uses.push_back({{"byte", start + sites[instruction].offset.value},
              {"previous", instruction ? start + sites[instruction - 1].offset.value : 0}});
        }
        auto tail = nlohmann::json(nullptr);
        if (async && found->transported.size() == 1) {
          // These fixture tails start at the pending await or the final state
          // update. The production tail proof receives an original close exit.
          auto entry = flow.nodes[found->transported.front().before.value].instruction.value;
          if (!found->pending_await) {
            while (entry > static_cast<std::size_t>(begin - sites.begin()) &&
                   sites[entry].decoded.opcode != Opcode::kSETGENERATORSTATE_IMM8) --entry;
          }
          const auto finish = std::ranges::lower_bound(sites, open->delegate.origin.continuation, {},
              &abc::BodyInstruction::offset);
          const auto target = source::OriginalNode(flow, entry, ExceptionPhase::kBefore);
          for (std::uint32_t n = 0; n < flow.nodes.size() && tail.is_null(); ++n) {
            const auto& predecessor = flow.nodes[n];
            if (predecessor.phase != ExceptionPhase::kCommit) continue;
            for (std::uint8_t successor = 0; successor < predecessor.successor_count; ++successor) {
              if (predecessor.successors[successor].target != target) continue;
              const auto checked = source::ProveDelegateReturnTail(body, begin - sites.begin(),
                  finish - sites.begin(), state, frame, names, flow, dispatch, ssa, constants,
                  *found, {{n}, successor});
              if (const auto* proof = std::get_if<source::DelegateReturnTail>(&checked)) {
                const auto start = method.code->instruction_offset.value;
                tail = {{"settlement", start + proof->settlement.value},
                    {"return", start + proof->completion.value}, {"rejections", proof->rejections.size()}};
                break;
              }
            }
          }
        }
        auto exits = nlohmann::json::array();
        for (const auto& exit : found->exits) {
          switch (found->Classify(flow, exit)) {
            case source::DelegateExitKind::kForwardedReturn: exits.push_back("forwarded"); break;
            case source::DelegateExitKind::kUnprovedReturn: exits.push_back("other"); break;
            case source::DelegateExitKind::kThrow: exits.push_back("throw"); break;
            case source::DelegateExitKind::kNormal: exits.push_back("normal"); break;
          }
        }
        return {{"exits", exits}, {"entry", found->entry.value}, {"copies", found->payload.size()},
            {"pending_await", found->pending_await}, {"uses", uses}, {"tail", tail}};
      };
      const auto cleanup = source::ProveDelegateCleanup(body, frame, names, flow, dispatch, ssa, constants,
          *open, body.handlers.back().offset, ExternalExceptionPolicy::kNoHoleV1);
      auto comparisons = nlohmann::json::array();
      bool normalized_close = false;
      if (const auto* proved = std::get_if<source::DelegateCleanup>(&cleanup)) {
        for (const auto edge : proved->replaced_exceptions) {
          const auto& raw = sites[flow.nodes[edge.source.value].instruction.value];
          if (raw.decoded.opcode == Opcode::kEQ_IMM8_V8 || raw.decoded.opcode == Opcode::kNOTEQ_IMM8_V8)
            comparisons.push_back(method.code->instruction_offset.value + raw.offset.value);
        }
        const auto normalized = source::NormalizeGenerator(body, frame, header.profile,
            source::ResourceFailureScope::kExcluded, &names,
            async ? source::GeneratorExecution::kAsynchronous : source::GeneratorExecution::kSynchronous,
            source::GeneratorEntry::kNativeFormals,
            ExternalExceptionPolicy::kNoHoleV1);
        if (const auto* result = std::get_if<source::GeneratorBody>(&normalized))
          normalized_close = std::ranges::any_of(result->yields, [&](const auto& site) {
            return site.origin.return_iterator == proved->acquisition;
          });
      }
      results.push_back({{"paired", source::MatchDelegateReturnEffects(body, frame, names, flow, ssa, *open, dispatch, constants, origins)},
          {"without_method", port(open->without_method)},
          {"completed_method", port(open->completed_method)},
          {"close_and_return", std::holds_alternative<source::DelegateCleanup>(cleanup)},
          {"close_comparisons", comparisons}, {"normalized_close", normalized_close}});
    }
  }
  std::cout << results.dump() << '\n';
}
}  // namespace abcd::test
#endif
