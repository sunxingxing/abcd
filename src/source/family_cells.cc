#include "family_cells.h"
#include "default_body.h"
#include "function_object.h"
#include "capture_requirement.h"

#include <bit>
#include <limits>
#include <new>
#include <stdexcept>

namespace abcd::source {
namespace {
struct BindingRequirement {
  CellStorage storage;
  analysis::CaptureDomain domain;
  std::optional<CaptureOrigin> source;
};
struct Requirement {
  std::optional<analysis::CaptureDomain> domain;
  std::optional<CaptureOrigin> source;
  analysis::CaptureDomain value_or(analysis::CaptureDomain fallback) const { return domain.value_or(fallback); }
};
void Combine(Requirement& state, analysis::CaptureDomain domain, std::optional<CaptureOrigin> source) {
  const auto joined = state.domain ? JoinCaptureRequirement(*state.domain, domain) : domain;
  if (!state.domain || joined != *state.domain) state.source = source;
  state.domain = joined;
}
}  // namespace
std::variant<FamilyCellCost, CaptureCellFailure> PlanFamilyCells(
    FileFamily& family, analysis::SemanticBudget budget, std::span<const FamilyCellDemand> external) {
  using Error = CaptureCellError;
  auto left = budget;
  const auto require = [](bool condition, Error error) { if (!condition) throw error; };
  const auto step = [&](std::uint64_t count = 1) {
    require(count <= left.work, Error::kWorkLimit); left.work -= count;
  };
  const auto admit = [&](std::size_t count, std::size_t width) {
    require(count <= left.bytes / width, Error::kResourceLimit); left.bytes -= count * width;
  };
  try {
    admit(family.members.size(), sizeof(std::vector<CellDemand>));
    std::vector<std::vector<CellDemand>> demands(family.members.size());
    admit(family.members.size(),sizeof(std::vector<BindingRequirement>));
    std::vector<std::vector<BindingRequirement>> bindings(family.members.size());
    const auto append=[&]<class T>(std::vector<T>& destination,T value) {
      if(destination.size()==destination.capacity()) {
        const auto capacity=destination.empty()?1:destination.size()*2;
        require(capacity>destination.size(),Error::kResourceLimit);admit(capacity,sizeof(T));destination.reserve(capacity);
        admit(destination.capacity()-capacity,sizeof(T));
      }
      destination.push_back(std::move(value));
    };
    // Count once by occurrence, then allocate before copying. No per-creator
    // scan of all external requirements and no lookup by method entity.
    if (!external.empty()) {
      admit(family.members.size(), sizeof(std::size_t));
      std::vector<std::size_t> counts(family.members.size());
      for (const auto& entry : external) {
        step(); require(entry.creator.value < family.members.size(), Error::kOwner);
        const auto& graph = family.members[entry.creator.value].function.Graph();
        require(entry.demand.creation.value < graph.ops.size(), Error::kCreation);
        const auto& op = graph.ops[entry.demand.creation.value];
        require(op.life == analysis::ValueLife::kLive && CapturesEnvironment(op.operation), Error::kCreation);
        require(counts[entry.creator.value] < std::numeric_limits<std::size_t>::max(), Error::kResourceLimit);
        ++counts[entry.creator.value];
      }
      for (std::size_t i=0;i<counts.size();++i) {
        step(); admit(counts[i],sizeof(CellDemand)); demands[i].reserve(counts[i]);
        admit(demands[i].capacity()-counts[i],sizeof(CellDemand));
      }
      for (const auto& entry : external) {step();demands[entry.creator.value].push_back(entry.demand);}
    }
    for (auto& member : family.members) {
      step();member.function.ClearStorage();const auto& defaults=member.function.Defaults();
      if(defaults&&!defaults->SignatureCreations().empty()) {
        require(defaults->Graph().revision==member.function.Graph().revision&&defaults->Graph().cfg_revision==member.function.Graph().cfg_revision,Error::kRevision);
        const auto checked=defaults->VerifyCellParameterSource(left);
        if(const auto* error=std::get_if<CellParameterDefaultFailure>(&checked))
          throw error->kind==CellParameterDefaultError::kResourceLimit?Error::kResourceLimit:error->kind==CellParameterDefaultError::kWorkLimit?Error::kWorkLimit:Error::kCreation;
        const auto cost=std::get<CellParameterDefaultCost>(checked);admit(cost.allocated_bytes,1);step(cost.work);
      }
    }
    for (std::size_t i = family.members.size(); i-- > 0;) {
      step(); auto& member = family.members[i]; auto& function = member.function;
      const auto* capture = function.Defaults() ? function.Defaults()->Capture() : nullptr;
      const auto* defaults = function.Defaults() ? &*function.Defaults() : nullptr;
      const auto signature = defaults ? defaults->SignatureCaptures() : std::span<const SignatureCapture>{};
      std::vector<IncomingCell> entry_storage;
      std::span<const IncomingCell> entries=capture?std::span<const IncomingCell>(&capture->storage,1):std::span<const IncomingCell>{};
      if(!signature.empty()) {
        require(!capture,Error::kBinding);admit(signature.size(),sizeof(IncomingCell));entry_storage.reserve(signature.size());
        admit(entry_storage.capacity()-signature.size(),sizeof(IncomingCell));
        for(const auto& item:signature){step();entry_storage.push_back(item.storage);}
        entries=entry_storage;
      }
      std::vector<CellStorage> binding_storage;admit(bindings[i].size(),sizeof(CellStorage));binding_storage.reserve(bindings[i].size());
      admit(binding_storage.capacity()-bindings[i].size(),sizeof(CellStorage));
      for(const auto& binding:bindings[i]){step();binding_storage.push_back(binding.storage);}
      if (!demands[i].empty() || !entries.empty() || !binding_storage.empty()) {
        const auto base = function.Capture();
        require(base.Environments() != nullptr, Error::kCell);
        require(!function.Phase()||binding_storage.empty(),Error::kCreation);
        auto result = function.Phase() ?
            BuildDemandedPhasedCellPlan(function.Graph(), *base.Environments(), demands[i], left) :
            BuildDemandedCellPlan(function.Graph(), *base.Environments(), demands[i], left, entries,binding_storage);
        if (const auto* error = std::get_if<CellError>(&result)) {
          if (*error == CellError::kResourceLimit) throw Error::kResourceLimit;
          if (*error == CellError::kWorkLimit) throw Error::kWorkLimit;
          throw Error::kCell;
        }
        auto cells = std::get<CellPlan>(std::move(result));
        admit(cells.allocated_bytes, 1); step(cells.work);
        // Both routes resolve descendants against their verified WORKING
        // environment, indexed by OpId. An exception-node or input-site index
        // cannot stand in for it. Aggregate obligations, never access proofs.
        admit(cells.cells.size(), sizeof(Requirement));
        std::vector<Requirement> requirements(cells.cells.size());
        admit(requirements.capacity() - requirements.size(), sizeof(Requirement));
        for (const auto& demand : demands[i]) {
          step(std::bit_width(cells.cells.size()) + std::numeric_limits<std::uint32_t>::digits);
          const auto cell = FindDemandCell(function.Graph(), *base.Environments(), cells, demand);
          require(cell.has_value(), Error::kCell);
          Combine(requirements[cell->value], demand.domain, demand.source);
        }
        for (const auto& entry : entries) {
          step(std::bit_width(cells.cells.size()) + 1);
          const auto cell = FindCell(cells, entry);
          require(cell.has_value(), Error::kCell);
          const auto read = capture ? capture->candidate.shape.initializer :
              signature[static_cast<std::size_t>(&entry - entries.data())].read;
          const auto location = OperationLocation(function.Graph(), read, function.Method());
          // Both default proofs preserve the conditional TDZ check as a
          // native signature read. An unguarded legacy read still needs the
          // cell's Language premise at creation. Other accesses to this same
          // cell keep their own requirements and can strengthen the join.
          const auto domain = capture && !capture->candidate.guard
              ? analysis::CaptureDomain::kLanguage : analysis::CaptureDomain::kGuarded;
          Combine(requirements[cell->value], domain,
              CaptureOrigin{function.Method(), location.pc, location.working_pc});
        }
        for(const auto& binding:bindings[i]) {
          step(std::bit_width(cells.cells.size())+1);const auto cell=FindCell(cells,binding.storage);
          require(cell.has_value(),Error::kCell);Combine(requirements[cell->value],binding.domain,binding.source);
        }
        const auto original = base.Input().Captures();
        std::size_t forwarded = 0;
        for (const auto& cell : cells.cells) {
          step(); forwarded += cell.count == 0 && std::holds_alternative<IncomingCell>(cell.storage);
        }
        admit(original.size() + forwarded, sizeof(CaptureUse));
        CaptureStorage storage{std::move(cells), {}};
        storage.uses.reserve(original.size() + forwarded);
        admit(storage.uses.capacity() - (original.size() + forwarded), sizeof(CaptureUse));
        const auto accesses=base.Input().CaptureAccesses();
        std::size_t occurrence=0;
        for (const auto& use : original) {
          // Preserve the original per-instruction ledger; only the family
          // obligation is strengthened by descendant/signature requirements.
          step(std::bit_width(storage.cells.cells.size()) + 1);
          auto strengthened = use;
          const auto cell = FindCell(storage.cells, IncomingCell{use.cell.depth, use.cell.slot});
          require(cell.has_value(), Error::kCoverage);
          const auto domain=use.domain!=analysis::CaptureDomain::kDefined && defaults && occurrence<accesses.size() && defaults->CaptureAt(accesses[occurrence].instruction)
              ? analysis::CaptureDomain::kGuarded : use.domain;
          ++occurrence;
          strengthened.domain = JoinCaptureRequirement(domain, requirements[cell->value].value_or(domain));
          if (strengthened.domain != use.domain) strengthened.source = requirements[cell->value].source;
          require(StrengthensCaptureRequirement(domain, strengthened.domain), Error::kBinding);
          storage.uses.push_back(strengthened);
        }
        for (std::size_t c = 0; c < storage.cells.cells.size(); ++c) {
          step(); const auto& cell = storage.cells.cells[c];
          if (const auto* incoming = std::get_if<IncomingCell>(&cell.storage); incoming && cell.count == 0)
            storage.uses.push_back({{incoming->depth, incoming->slot},
                requirements[c].value_or(analysis::CaptureDomain::kLanguage), requirements[c].source});
        }
        function.SetStorage(std::move(storage));
      }
      if (i == 0) continue;
      require(member.incoming && member.incoming->parent.value < i, Error::kOwner);
      const auto& edge = *member.incoming;
      const auto& parent = family.members[edge.parent.value].function;
      const auto& graph = parent.Graph();
      const auto* parent_defaults=parent.Defaults()?&*parent.Defaults():nullptr;
      step(parent_defaults?std::bit_width(parent_defaults->SignatureCreations().size())+1:1);
      const auto* signature_creation=parent_defaults?parent_defaults->CreationAt(edge.site):nullptr;
      require(!signature_creation||!edge.phase_operation,Error::kCreation);
      auto creation = signature_creation?std::optional{signature_creation->creation}:edge.phase_operation;
      if (!creation) {
        require(edge.site.value < graph.input.sites.size(), Error::kCreation);
        creation = graph.input.sites[edge.site.value];
      }
      require(creation.has_value(), Error::kCreation);
      if (const auto* cells = function.Cells()) {

        // This child's weakest use of each incoming cell, over its own accesses
        // and its already forwarded descendant obligations.
        admit(cells->cells.size(), sizeof(Requirement));
        std::vector<Requirement> requirements(cells->cells.size());
        admit(requirements.capacity() - requirements.size(), sizeof(Requirement));
        for (const auto& use : function.Capture().Input().Captures()) {
          step(std::bit_width(cells->cells.size()) + 1);
          const auto cell = FindCell(*cells, IncomingCell{use.cell.depth, use.cell.slot});
          require(cell.has_value(), Error::kCoverage);
          Combine(requirements[cell->value], use.domain, use.source);
        }
        for (std::size_t c = 0; c < cells->cells.size(); ++c) {
          step(); const auto& cell = cells->cells[c];
          const auto* incoming = std::get_if<IncomingCell>(&cell.storage);
          if (!incoming) continue;
          const auto domain=requirements[c].value_or(analysis::CaptureDomain::kLanguage);
          if(signature_creation) {
            step(std::numeric_limits<std::uint32_t>::digits);
            const auto* env=parent_defaults->CreationEnvironments();
            require(env&&creation->value<env->flow.before.size()&&env->flow.before[creation->value],Error::kCreation);
            const auto resolved=env->flow.environments.ResolveCapture(*env->flow.before[creation->value],incoming->depth,incoming->slot);
            const auto* binding=std::get_if<analysis::LexicalBinding>(&resolved);require(binding,Error::kBinding);
            CellStorage storage;
            if(const auto* local=std::get_if<analysis::EnvironmentId>(&binding->environment)) {
              const auto allocations=parent_defaults->CreationAllocations();require(local->value<allocations.size(),Error::kCell);
              storage=AllocatedCell{allocations[local->value],binding->slot};
            } else storage=IncomingCell{std::get<analysis::CapturedDepth>(binding->environment),binding->slot};
            append(bindings[edge.parent.value],BindingRequirement{storage,domain,requirements[c].source});
          } else append(demands[edge.parent.value],CellDemand{*creation,{incoming->depth,incoming->slot},domain,requirements[c].source});
        }
      }
    }
    return FamilyCellCost{budget.bytes - left.bytes, budget.work - left.work};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
