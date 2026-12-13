// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "concurrent_boundary.h"
#include "default_body.h"
namespace abcd::source {
std::variant<std::optional<ConcurrentParameterCapture>, ConcurrentFailure> VerifyConcurrentBoundary(
    const analysis::ValueProgram& graph, const CellPlan* cells, const DefaultBody* defaults,
    const analysis::ValueEnvironments* environments) {
  const auto fail=[](ConcurrentError kind){ConcurrentFailure e;e.kind=kind;return e;};
  std::optional<ConcurrentParameterCapture> entry;
  if (cells) {
    const auto* capture = defaults ? defaults->Capture() : nullptr;
    if (capture && cells->entry_demands.size() == 1) {
      const auto& storage = cells->entry_demands.front();
      const auto id = FindCell(*cells, capture->storage);
      const auto& candidate = capture->candidate.shape;
      const auto& residual = defaults->Graph();
      if (id && cells->cells[id->value].count == 0 && storage.depth == capture->storage.depth &&
          storage.slot.value == capture->storage.slot.value &&
          candidate.initializer.value < graph.ops.size() && candidate.initializer.value < residual.ops.size() &&
          graph.revision == residual.revision && graph.cfg_revision == residual.cfg_revision) {
        const auto& read = graph.ops[candidate.initializer.value];
        // es2panda binds parameter initializers before crossing the callable
        // scope that enforces the concurrent body restriction. Reuse the
        // default proof only while its lexical read is outside the body.
        if (read.life == analysis::ValueLife::kRemoved && read.origin == residual.ops[candidate.initializer.value].origin) {
          entry = ConcurrentParameterCapture{candidate.parameter, candidate.initializer, read.origin,
              *id, storage.depth, storage.slot};
        }
      }
    }
    for (std::size_t i = 0; i < cells->cells.size(); ++i) {
      if (std::holds_alternative<IncomingCell>(cells->cells[i].storage) && (!entry || entry->cell.value != i))
        return fail(ConcurrentError::kCaptures);
    }
    if (entry) {
      // A body closure or a deferred binding cannot borrow the same slot
      // through the signature approval. Locally allocated cells are separate.
      for (const auto& demand : cells->demands) {
        const auto cell = environments ? FindDemandCell(graph, *environments, *cells, demand) : std::nullopt;
        if (!cell || *cell == entry->cell) return fail(ConcurrentError::kCaptures);
      }
      for (const auto& demand : cells->binding_demands) {
        if (std::holds_alternative<IncomingCell>(demand)) return fail(ConcurrentError::kCaptures);
      }
    }
  }
  for(std::size_t i=0;i<graph.ops.size();++i) {
    const auto& op=graph.ops[i];if(op.life!=analysis::ValueLife::kLive)continue;
    const auto* read=std::get_if<analysis::ValueModuleRead>(&op.operation);
    if((read&&read->space!=analysis::ModuleSpace::kExternal)||std::holds_alternative<analysis::ValueModuleWrite>(op.operation)) {
      auto failure=fail(ConcurrentError::kCaptures);failure.operation=analysis::OpId{static_cast<std::uint32_t>(i)};
      if(op.origin.value<graph.origins.size()){const auto& origin=graph.origins[op.origin.value];failure.pc=origin.original.value_or(origin.pc);failure.working_pc=origin.pc;}
      return failure;
    }
  }
  return entry;
}
}
