// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "function_captures.h"
#include "default_body.h"

#include <algorithm>
#include <bit>

namespace abcd::source {
std::variant<std::optional<IncomingCell>, FunctionCaptureError> CheckSignatureCapture(
    const DefaultBody& body, const analysis::ValueProgram& graph,
    std::span<const analysis::SemanticInstruction> instructions, analysis::InstructionId site) {
  using namespace analysis;
  using Error = FunctionCaptureError;
  const auto* moved = body.CaptureAt(site);
  const auto* single = body.Capture();
  if (!moved && !single) return std::optional<IncomingCell>{};
  if (graph.revision != body.Graph().revision || graph.cfg_revision != body.Graph().cfg_revision)
    return Error::kOrigin;
  const auto read = moved ? moved->read : single->candidate.shape.initializer;
  if (read.value >= graph.ops.size()) return Error::kOrigin;
  const auto& op = graph.ops[read.value];
  if (op.origin.value >= graph.origins.size()) return Error::kOrigin;
  const auto& origin = graph.origins[op.origin.value];
  if (!moved && origin.site.value != site.value) return std::optional<IncomingCell>{};
  if (site.value >= instructions.size() || site.value >= graph.input.sites.size() ||
      graph.input.sites[site.value] || origin.site.value != site.value ||
      origin.pc != instructions[site.value].pc || origin.original != instructions[site.value].origin ||
      origin.disposition != OriginDisposition::kRetained || op.life != ValueLife::kRemoved ||
      !std::holds_alternative<ValueNop>(op.operation)) return Error::kOrigin;
  const auto* load = std::get_if<LexicalLoad>(&instructions[site.value].operation);
  const auto address = moved ? moved->address : single->candidate.address;
  if (!load || load->address.depth.value != address.depth.value ||
      load->address.slot.value != address.slot.value) return Error::kBinding;
  return std::optional{moved ? moved->storage : single->storage};
}

namespace {
std::optional<FunctionCaptureError> CheckCaptureSites(
    const FunctionInput& input, const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments,
    const DefaultBody* defaults) {
  using Error = FunctionCaptureError;
  try {
    const auto accesses = input.CaptureAccesses();
    const auto captures = input.Captures();
    if (captures.size() != accesses.size()) return Error::kCoverage;
    std::size_t count = 0;
    for (const auto& binding : environments.flow.bindings) {
      const auto* depth = std::get_if<analysis::CapturedDepth>(&binding.binding.environment);
      if (!depth) continue;
      ++count;
      // The fresh environment checker established the operation bounds and
      // unique lexical-site ordering. Each original site maps back to this op,
      // so equal total counts cannot hide duplicated or dropped occurrences.
      const auto& op = graph.ops[binding.instruction];
      if (op.origin.value >= graph.origins.size()) return Error::kOrigin;
      const auto& origin = graph.origins[op.origin.value];
      if (origin.disposition != analysis::OriginDisposition::kRetained ||
          origin.site.value >= graph.input.sites.size() ||
          graph.input.sites[origin.site.value] != analysis::OpId{binding.instruction} ||
          origin.site.value >= input.Input().instructions.size()) return Error::kOrigin;
      const auto& original = input.Input().instructions[origin.site.value];
      if (origin.pc != original.pc || origin.original != original.origin) return Error::kOrigin;
      const auto found = std::lower_bound(accesses.begin(), accesses.end(), origin.site.value,
          [&](const auto& access, std::uint32_t site) { return access.instruction.value < site; });
      if (found == accesses.end() || found->instruction.value != origin.site.value) return Error::kCoverage;
      const auto& expected = captures[static_cast<std::size_t>(found - accesses.begin())].cell;
      if (*depth != expected.depth || binding.binding.slot.value != expected.slot.value)
        return Error::kBinding;
      switch (found->kind) {
        case analysis::LocalAccessKind::kLoad:
          if (!std::holds_alternative<analysis::ValueLexicalLoad>(op.operation)) return Error::kBinding;
          break;
        case analysis::LocalAccessKind::kStore:
          if (!std::holds_alternative<analysis::ValueLexicalStore>(op.operation)) return Error::kBinding;
          break;
      }
    }
    if (defaults && count != captures.size()) {
      for (std::size_t i = 0; i < accesses.size(); ++i) {
        const auto& access = accesses[i];
        const auto site = access.instruction;
        if (site.value >= graph.input.sites.size()) return Error::kOrigin;
        if (graph.input.sites[site.value]) continue;
        const auto checked = CheckSignatureCapture(*defaults, graph, input.Input().instructions, site);
        if (const auto* error = std::get_if<Error>(&checked)) return *error;
        const auto& storage = std::get<std::optional<IncomingCell>>(checked);
        if (!storage || access.kind != analysis::LocalAccessKind::kLoad) return Error::kCoverage;
        const auto& expected = captures[i].cell;
        if (storage->depth != expected.depth || storage->slot.value != expected.slot.value)
          return Error::kBinding;
        ++count;
      }
    }
    if (count != captures.size()) return Error::kCoverage;
    return std::nullopt;
  } catch (Error error) { return error; }
}
}  // namespace

// BuildValueEnvironments validates the graph and independently verifies the
// environment transitions. Check the capture mapping before either can change.
std::variant<analysis::ValueEnvironments, analysis::ValueEnvironmentError, FunctionCaptureError>
BuildFunctionEnvironments(const FunctionInput& input, const analysis::ValueProgram& graph) {
  auto built = analysis::BuildValueEnvironments(graph);
  if (const auto* error = std::get_if<analysis::ValueEnvironmentError>(&built)) return *error;
  auto& environments = std::get<analysis::ValueEnvironments>(built);
  if (const auto error = CheckCaptureSites(input, graph, environments, nullptr)) return *error;
  return std::move(environments);
}

std::variant<std::uint64_t, FunctionCaptureError> VerifyFunctionCaptures(
    const FunctionInput& input, const analysis::ValueProgram& graph,
    const analysis::ValueEnvironments& environments,
    const DefaultBody* defaults) {
  using Error = FunctionCaptureError;
  const auto verified = analysis::VerifyValueEnvironments(graph, environments);
  if (const auto* error = std::get_if<analysis::ValueEnvironmentError>(&verified)) {
    if (*error == analysis::ValueEnvironmentError::kResourceLimit) return Error::kResourceLimit;
    if (*error == analysis::ValueEnvironmentError::kWorkLimit) return Error::kWorkLimit;
    return Error::kEnvironment;
  }
  if (const auto error = CheckCaptureSites(input, graph, environments, defaults)) return *error;
  return std::uint64_t{};
}
}  // namespace abcd::source
