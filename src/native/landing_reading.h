// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "abcd/artifact/call_binding.h"
#include "abcd/ir/exception_routes.h"
#include "discovery.h"

namespace abcd::native::detail {
// Reading views own independent SSA facts, even for identical physical PCs.
// Empty call contracts force opaque state transitions at every invocation.
inline void PlanReadingValues(const Flow& flow, const RegisterRoles& roles,
                              ScalarConvention convention, ControlLayout& layout) {
  layout.reading_register = convention.result;
  layout.scalars = PlanScalarJoins(flow, roles, convention, {}, {}, &layout);
  if (layout.scalars.bindings.empty()) return;
  PlanLocalDeclarations(layout, flow.graph, roles);
  if (layout.scalars.has_reusable_values) PlanValueReuse(layout, flow.graph, roles);
  PlanReadingElements(flow, roles, layout);
}

// Project only ordinary calls that have landing offsets in the selected table.
// Both views borrow the same code and address domain. Resolution can
// rewrite transfers, PC operands and synthetic stops. Recover these from
// their original word rather than propagating entry-dependent facts.
inline bool ReusableLandingOperation(const Point& point) {
  if (!point.operation || point.target_observed || point.fixup != Point::Fixup::kNone)
    return false;
  const auto& op = *point.operation;
  return op.op != Op::kRegionExit && op.op != Op::kCall && op.op != Op::kTailCall &&
         !op.register_target && !op.symbolic_pc && !op.TransformsLink() &&
         op.memory.mode != AddressMode::kLiteral;
}
template <class Describe>
std::shared_ptr<const artifact::RecoveryEvidence::LandingReading> ProjectLandings(
    const artifact::Function& fn, std::size_t index, AddressModel model,
    std::span<const artifact::Function> functions, const Target& target,
    const Flow& normal, const artifact::CallSummary& summary, ScalarConvention convention,
    Describe& describe,
    bool* expanded) {
  const auto* address = std::get_if<artifact::VirtualAddress>(&fn.start);
  if (!address || model == AddressModel::kSections || fn.fragmented_instructions ||
      !fn.calls.empty() || !fn.embedded_data.empty() || fn.code.size() % 4 ||
      fn.code.size() / 4 > normal.graph.size() ||
      fn.code.size() > UINT64_MAX - address->value) return {};

  artifact::RecoveryEvidence::LandingReading result;
  const auto layout = artifact::ReadingRoutes::From(fn.exceptions.get());
  if (!layout || !summary.decoded || !summary.reading_omits_handlers) return {};
  const artifact::ExceptionRoute* last = nullptr;
  layout->Visit(summary.calls, [&](auto, const auto* route) {
    if (!route || route == last) return;
    last = route;
    const auto offset = route->target;
    if (offset && !(offset % 4) && offset < fn.code.size())
      result.entries.push_back(static_cast<std::size_t>(offset));
  });
  auto& roots = result.entries;
  if (roots.empty()) return {};
  const auto canonicalize = [&] {
    std::ranges::sort(roots);
    roots.erase(std::unique(roots.begin(), roots.end()), roots.end());
  };
  canonicalize();

  const bool relative = model == AddressModel::kRebased;
  const CodeBase base = relative ? CodeBase{FunctionBase{index}} : CodeBase{*address};
  const Decoder bounded = [&](std::uint32_t word, std::size_t offset) -> Decoded {
    auto stop = [&](std::string_view reason) -> Decoded {
      result.stops.push_back({offset, reason});
      return Operation{Op::kRegionExit};
    };
    const auto& original = normal.graph[offset / 4];
    auto decoded = ReusableLandingOperation(original)
                       ? Decoded{*original.operation} : target.decode(word, offset);
    const auto* op = std::get_if<Operation>(&decoded);
    if (!op) return stop(std::get<Failure>(decoded).reason);
    if (op->EnvironmentTransfer()) return stop("environment_transfer");
    if (op->AuthenticatesTarget()) return stop("authenticated_transfer");
    if (op->op == Op::kBranch && op->register_target) return stop("register_jump");
    if (op->op == Op::kReturn && op->left != target.roles.link)
      return stop("non_link_return");
    if (Branch(op->op)) {
      const auto to = RelativeTarget(offset, op->displacement);
      if (to && !*to) return stop("branch_to_function_entry");
    }
    return decoded;
  };
  SparseFlow sparse;
  sparse.graph.SetLimit(fn.code.size() / 4);
  ReadingLimits limits{result.stops};
  for (auto offset : roots)
    if (ExtendFlow(fn.code, bounded, sparse, base, offset / 4, nullptr, &limits)) return {};
  // Use the append-only physical call list as the worklist. ExtendFlow
  // decodes each word once, so cycles in the metadata cannot cause replay.
  // A previously reached instruction can still be a new independent entry.
  if (expanded) {
    ir::ExceptionRouteCursor<artifact::ExceptionRoute> routes(layout->routes);
    const auto initial = roots.size();
    for (std::size_t i = 0; i < sparse.calls.size(); ++i) {
      const auto site = sparse.calls[i];
      if (sparse.graph[site].operation->op != Op::kCall) continue;
      const auto* route = routes.Find(site * 4);
      if (!route || route == last) continue;
      last = route;
      const auto offset = route->target;
      if (!offset || offset % 4 || offset >= fn.code.size() ||
          std::binary_search(roots.begin(), roots.begin() + initial, offset)) continue;
      *expanded = true;
      roots.push_back(static_cast<std::size_t>(offset));
      if (ExtendFlow(fn.code, bounded, sparse, base, offset / 4, nullptr, &limits)) return {};
    }
    if (*expanded) canonicalize();
  }
  // Taken-only boundaries keep the physical branch and its fallthrough.
  // Use the source itself as a valid remapping slot until compaction ends.
  auto physical_stops = result.stops.size();
  for (const auto& stop : result.stops) {
    if (!stop.taken_displacement) continue;
    --physical_stops;
    sparse.graph[stop.offset / 4].target = stop.offset / 4;
  }
  if (sparse.instructions <= physical_stops) return {};

  // Insert the entry selector once, outside the machine graph. A back edge
  // to an entry goes straight to its instruction, never through the selector.
  Flow flow;
  flow.graph.resize(roots.size());
  flow.leaders = sparse.leaders + roots.size() - 1;
  sparse.graph.Compact(flow, sparse.calls, [&](std::size_t word, const Point& point) {
    const auto& original = normal.graph[word].operation;
    if (!original || original->op == Op::kRegionExit ||
        !point.operation || point.operation->op == Op::kRegionExit) return;
    const auto offset = word * 4;
    auto& shared = result.shared_code;
    if (!shared.empty() && shared.back().end == offset)
      shared.back().end += 4;
    else
      shared.push_back({offset, offset + 4});
  });
  for (std::size_t i = 0; i < roots.size(); ++i) {
    auto& point = flow.graph[i];
    const bool fallback = i + 1 == roots.size();
    const auto offset = roots[fallback ? 0 : i + 1];
    point.operation.emplace(fallback ? Op::kBranch : Op::kLandingIs, 64);
    point.operation->value = offset;
    point.target = sparse.graph[offset / 4].target;
    point.leader = i;
  }
  result.instructions = sparse.instructions - physical_stops;
  if (limits.resume_outside) {
    // The final physical instruction falls through here, including on a
    // non-taken branch. No explicit jump may target this sentinel.
    auto& boundary = flow.graph.emplace_back();
    boundary.leader = flow.leaders++;
    boundary.original_word = fn.code.size() / 4;
    boundary.operation.emplace(Op::kRegionExit);
    result.stops.push_back({fn.code.size(), "end_of_range"});
  }
  for (const auto& stop : result.stops)
    if (stop.taken_displacement)
      AppendTakenBoundary(flow, sparse.graph[stop.offset / 4].target, stop);
  flow.instructions = sparse.instructions;
  flow.boundaries = sparse.boundaries;
  flow.has_exit = sparse.has_exit;
  auto local = describe(flow);
  if (!local.reading_control_available) return {};
  auto plan = PlanControl(flow.graph);
  plan.reading_calls = local.calls;
  ReadingOrigins origins{result.origins, result.positions, address->value, functions, relative};
  plan.reading_origins = &origins;
  if (!local.calls.empty()) PlanReadingValues(flow, target.roles, convention, plan);
  auto rendered = target.render({flow.graph, plan, flow.instructions, target.data_order});
  auto* body = std::get_if<artifact::Source>(&rendered);
  if (!body || body->text.empty()) return {};
  result.text = std::move(body->text);
  result.stack_writes = std::move(origins.stack_writes);
  result.calls = std::move(local.calls);
  return std::make_shared<const artifact::RecoveryEvidence::LandingReading>(std::move(result));
}

template <class Describe>
std::shared_ptr<const artifact::RecoveryEvidence::LandingReading> ReadLandings(
    const artifact::Function& fn, std::size_t index, AddressModel model,
    std::span<const artifact::Function> functions, const Target& target,
    const Flow& normal, const artifact::CallSummary& summary, ScalarConvention convention,
    Describe describe) {
  bool expanded = false;
  auto result = ProjectLandings(fn, index, model, functions, target, normal, summary,
                                convention, describe, &expanded);
  if (result || !expanded) return result;
  // An unsupported nested path must not erase the independently readable
  // initial projection. Discard the failed graph before rebuilding it.
  return ProjectLandings(fn, index, model, functions, target, normal, summary,
                         convention, describe, nullptr);
}
}  // namespace abcd::native::detail
