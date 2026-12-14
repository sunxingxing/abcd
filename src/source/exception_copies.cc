// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "exception_copies.h"

#include <new>
#include <stdexcept>
#include "edge_copy_index.h"

namespace abcd::source {
namespace {
using namespace analysis;
using Error = ExceptionCopyError;
void Require(bool condition, Error error) { if (!condition) throw error; }
Error CopyFailure(CopyError error) {
  if (error == CopyError::kWorkLimit) return Error::kWorkLimit;
  if (error == CopyError::kResourceLimit) return Error::kResourceLimit;
  return Error::kPhi;
}
VerifiedPhiCopies CheckCopies(const ValueProgram& graph, const PhiCopies& copies, std::span<const ForOfUseDisposition> for_of) {
  Require(graph.values.size() <= std::numeric_limits<std::uint32_t>::max(), Error::kResourceLimit);
  const auto checked = VerifiedPhiCopies::Check(graph, copies, PhiFlow::kPhased, for_of);
  if (const auto* error = std::get_if<PhiCopyError>(&checked)) {
    if (*error == PhiCopyError::kWorkLimit) throw Error::kWorkLimit;
    if (*error == PhiCopyError::kResourceLimit) throw Error::kResourceLimit;
    throw Error::kPhi;
  }
  const auto& verified = std::get<VerifiedPhiCopies>(checked);
  return verified;
}
std::vector<std::uint8_t> ProtocolPhis(const ValueProgram& graph,
    std::span<const ForOfUseDisposition> for_of) {
  std::vector<std::uint8_t> owned;
  if(for_of.empty())return owned;
  Require(for_of.size()==graph.uses.size(),Error::kPhi);
  owned.resize(graph.values.size());
  for(std::size_t u=0;u<graph.uses.size();++u) {
    const auto& use=graph.uses[u];
    if(use.life==ValueLife::kLive && for_of[u].protocol)
      if(const auto* phi=std::get_if<ValueId>(&use.owner))owned[phi->value]=1;
  }
  for(std::size_t u=0;u<graph.uses.size();++u) {
    const auto& use=graph.uses[u];
    if(use.life==ValueLife::kLive)if(const auto* phi=std::get_if<ValueId>(&use.owner))
      Require(!owned[phi->value] || for_of[u].protocol.has_value(),Error::kPhi);
  }
  return owned;
}
// Private enumeration and iteration phis have no catch slot. The verified
// copy layout supplies the enumeration ownership of every input; retain the
// independent for-of coverage check for its projected continuation edges.
std::vector<std::uint8_t> SlotlessPhis(const ValueProgram& graph, const PhiCopies& copies,
    std::span<const ForOfUseDisposition> for_of, ExceptionCopyProjection projection) {
  auto owned=projection==ExceptionCopyProjection::kForOfProtocol ? ProtocolPhis(graph,for_of) : std::vector<std::uint8_t>{};
  for(std::size_t i=0;i<copies.copies.size();++i) {
    if(!ConsumedCopyUse(projection,copies.projection[i]))continue;
    if(owned.empty())owned.resize(graph.values.size());
    owned[copies.copies[i].destination.value]=1;
  }
  return owned;
}
std::optional<WorkBlockId> CatchPhi(const ValueProgram& graph, const ValueDefinition& value,
    bool protocol = false) {
  if(protocol)return {};
  const auto* phi = std::get_if<PhiDefinition>(&value.origin);
  if (value.life != ValueLife::kLive || !phi) return {};
  Require(phi->block.value < graph.phases.size(), Error::kPhi);
  if (graph.phases[phi->block.value].phase != ExceptionPhase::kCatch) return {};
  return phi->block;
}
bool SlotLess(const CatchSlot& a, const CatchSlot& b) {
  return a.block != b.block ? a.block < b.block : a.destination < b.destination;
}
CopyPlacement Placement(const ValueProgram& graph, const PhiBundle& bundle) {
  const auto* id = std::get_if<EdgeId>(&bundle.incoming);
  if (!id) return EntryCopies{};
  Require(id->value < graph.edges.size(), Error::kPlacement);
  const auto& edge = graph.edges[id->value];
  if (edge.kind != FlowEdgeKind::kException) return NormalCopies{*id};
  const auto& before = graph.phases[edge.source.value];
  Require(before.phase == ExceptionPhase::kBefore && before.operation &&
      graph.phases[edge.target.value].phase == ExceptionPhase::kCatch, Error::kPlacement);
  return ThrowCopies{*id, *before.operation, edge.target};
}
}  // namespace

std::variant<ExceptionCopies, ExceptionCopyError> BuildExceptionCopies(
    const ValueProgram& graph, const PhiCopies& copies, std::span<const ForOfUseDisposition> for_of,
    ExceptionCopyProjection projection) {
  try {
    const auto verified = CheckCopies(graph, copies, for_of);
    const auto protocol=SlotlessPhis(graph,copies,for_of,projection);
    ExceptionCopies plan{graph.revision, graph.cfg_revision};
    plan.projection=projection;
    plan.placements.resize(copies.bundles.size());
    plan.staging.resize(copies.copies.size());
    std::size_t count = 0;
    for (std::size_t v=0;v<graph.values.size();++v) { count += CatchPhi(graph, graph.values[v], !protocol.empty() && protocol[v]).has_value(); }
    plan.slots.reserve(count);
    plan.commits.reserve(count);
    for (std::size_t v = 0; v < graph.values.size(); ++v) {
      if (const auto block = CatchPhi(graph, graph.values[v], !protocol.empty() && protocol[v]))
        plan.slots.push_back({*block, ValueId{static_cast<std::uint32_t>(v)}});
    }
    std::sort(plan.slots.begin(), plan.slots.end(), [&](const auto& a, const auto& b) {
      return SlotLess(a, b);
    });
    std::vector<std::optional<CatchSlotId>> slots;
    slots.resize(graph.values.size());
    for (std::size_t s = 0; s < plan.slots.size(); ++s) {
      const auto& slot = plan.slots[s];
      const CatchSlotId id{static_cast<std::uint32_t>(s)};
      slots[slot.destination.value] = id;
      if (plan.commits.empty() || plan.commits.back().block != slot.block)
        plan.commits.push_back({slot.block, id, 1});
      else ++plan.commits.back().count;
    }
    for (std::size_t b = 0; b < copies.bundles.size(); ++b) {
      const auto& bundle = copies.bundles[b];
      plan.placements[b] = Placement(graph, bundle);
      if (!std::holds_alternative<ThrowCopies>(plan.placements[b])) continue;
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        if(ConsumedCopyUse(projection,copies.projection[i]))continue;
        const auto slot = slots[copies.copies[i].destination.value];
        Require(slot.has_value(), Error::kSlot);
        plan.staging[i] = slot;
      }
    }
    const auto checked = VerifyExceptionCopies(graph, copies, plan,
        for_of, projection, &verified);
    if (const auto* error = std::get_if<Error>(&checked)) return *error;
    return plan;
  } catch (Error error) { return error;
  } catch (CopyError error) { return CopyFailure(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<std::uint64_t, ExceptionCopyError> VerifyExceptionCopies(
    const ValueProgram& graph, const PhiCopies& copies, const ExceptionCopies& plan, std::span<const ForOfUseDisposition> for_of,
    ExceptionCopyProjection projection, const VerifiedPhiCopies* verified) {
  try {
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    Require(plan.projection==projection,Error::kPlacement);
    if (verified) {
      Require(verified->Matches(graph, copies, PhiFlow::kPhased, for_of), Error::kPhi);
    } else CheckCopies(graph, copies, for_of);
    const auto protocol=SlotlessPhis(graph,copies,for_of,projection);
    Require(plan.placements.size() == copies.bundles.size(), Error::kPlacement);
    Require(plan.staging.size() == copies.copies.size(), Error::kSlot);
    std::vector<std::optional<CatchSlotId>> slots;
    slots.resize(graph.values.size());
    Require(plan.slots.size() <= graph.values.size(), Error::kSlot);
    for (std::size_t s = 0; s < plan.slots.size(); ++s) {
      const auto& slot = plan.slots[s];
      Require(slot.destination.value < graph.values.size() &&
          CatchPhi(graph, graph.values[slot.destination.value], !protocol.empty() && protocol[slot.destination.value]) == slot.block &&
          !slots[slot.destination.value] && (!s || SlotLess(plan.slots[s - 1], slot)), Error::kSlot);
      slots[slot.destination.value] = CatchSlotId{static_cast<std::uint32_t>(s)};
    }
    for (std::size_t v = 0; v < graph.values.size(); ++v) {
      Require(slots[v].has_value() == CatchPhi(graph, graph.values[v], !protocol.empty() && protocol[v]).has_value(), Error::kSlot);
    }
    std::size_t first = 0;
    std::optional<WorkBlockId> previous;
    for (const auto& commit : plan.commits) {
      Require(commit.first.value == first && commit.count && commit.count <= plan.slots.size() - first &&
          (!previous || *previous < commit.block), Error::kCommit);
      for (std::size_t i = first; i < first + commit.count; ++i) {
        Require(plan.slots[i].block == commit.block, Error::kCommit);
      }
      first += commit.count;
      previous = commit.block;
    }
    Require(first == plan.slots.size(), Error::kCommit);
    for (std::size_t b = 0; b < copies.bundles.size(); ++b) {
      const auto& bundle = copies.bundles[b];
      Require(plan.placements[b] == Placement(graph, bundle), Error::kPlacement);
      const auto* raised = std::get_if<ThrowCopies>(&plan.placements[b]);
      for (std::size_t i = bundle.first; i < std::size_t(bundle.first) + bundle.count; ++i) {
        if (!raised || ConsumedCopyUse(projection,copies.projection[i])) { Require(!plan.staging[i], Error::kSlot); continue; }
        const auto slot = slots[copies.copies[i].destination.value];
        Require(slot && plan.staging[i] == slot && plan.slots[slot->value].block == raised->handler, Error::kSlot);
      }
    }
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (CopyError error) { return CopyFailure(error);
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
