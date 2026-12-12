// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "module_guards.h"

#include <new>
#include <stdexcept>
#include "../analysis/phased_value_import.h"
#include "abcd/analysis/exception_modules.h"

namespace abcd::source {
namespace {
using Error = ModuleGuardError;
void Require(bool condition, Error error) { if (!condition) throw error; }
class PhasePairs {
 public:
  PhasePairs(const analysis::PhasedValueInput& input, const analysis::ValueProgram& graph) : graph_(graph) {
    // The raw graph is not edited: original PC/effects, phase successors,
    // guard operand and result-Commit identity all need import correspondence.
    const auto checked = analysis::VerifyImportedPhases(graph, input);
    if (const auto* failure = std::get_if<analysis::ValueImportFailure>(&checked)) {
      if (failure->kind == analysis::ValueImportError::kResourceLimit) throw Error::kResourceLimit;
      if (failure->kind == analysis::ValueImportError::kWorkLimit) throw Error::kWorkLimit;
      throw Error::kOrigin;
    }
    auto proved = analysis::ProveExceptionModules(input.flow, input.ssa, input.proof.initialized_modules, input.proof.module_reads);
    if (const auto* failure = std::get_if<analysis::ExceptionModuleError>(&proved)) {
      if (*failure == analysis::ExceptionModuleError::kResourceLimit) throw Error::kResourceLimit;
      throw Error::kUnsupportedProof;
    }
    modules_ = std::get<analysis::ExceptionModules>(std::move(proved));
  }
  std::size_t Count() const { return modules_.reads.size(); }
  ModuleReadSite Pair(std::size_t index) {
    const auto& fact = modules_.reads[index];
    switch (fact.proof) {
      case analysis::ModuleReadProof::kCallerGuarded:
      case analysis::ModuleReadProof::kCatchGuarded: break;
      case analysis::ModuleReadProof::kInitialized: {
        const auto site = fact.instruction.value;
        Require(site < graph_.input.sites.size() && graph_.input.sites[site], Error::kOrigin);
        const auto read = *graph_.input.sites[site];
        Require(read.value < graph_.ops.size(), Error::kRead);
        const auto& op = graph_.ops[read.value];
        const auto* current = std::get_if<analysis::ValueModuleRead>(&op.operation);
        Require(current && current->space == analysis::ModuleSpace::kLocal && op.result &&
            graph_.values[op.result->value].domain.IsLanguage() && !op.use_count, Error::kRead);
        return {read, {}};
      }
      case analysis::ModuleReadProof::kNamespace:
      case analysis::ModuleReadProof::kApproximate: {
        const auto site = fact.instruction.value;
        Require(site < graph_.input.sites.size() && graph_.input.sites[site], Error::kOrigin);
        const auto read = *graph_.input.sites[site];
        Require(read.value < graph_.ops.size(), Error::kRead);
        const auto& op = graph_.ops[read.value];
        const auto* current = std::get_if<analysis::ValueModuleRead>(&op.operation);
        const bool approximate = fact.proof == analysis::ModuleReadProof::kApproximate;
        Require(current && current->space == analysis::ModuleSpace::kExternal &&
            (approximate ? analysis::IsEagerExternalValue(*current) : current->request_namespace) &&
            op.result && op.result->value < graph_.values.size() &&
            graph_.values[op.result->value].domain.IsLanguage() && !op.use_count, Error::kRead);
        return {read, {}, approximate};
      }
      case analysis::ModuleReadProof::kGuarded:
      case analysis::ModuleReadProof::kStored: throw Error::kUnsupportedProof;
    }
    const auto site = fact.instruction.value;
    Require(fact.guard && fact.guard->value > site && fact.guard->value < graph_.input.sites.size() &&
        graph_.input.sites[site] && graph_.input.sites[fact.guard->value], Error::kOrigin);
    return {*graph_.input.sites[site], *graph_.input.sites[fact.guard->value]};
  }
 private:
  const analysis::ValueProgram& graph_;
  analysis::ExceptionModules modules_;
};
}  // namespace
std::variant<std::uint64_t, ModuleGuardError> VerifyPhasedModuleGuards(
    const analysis::PhasedValueInput& input, const analysis::ValueProgram& graph,
    const ModuleGuards& plan) {
  try {
    Require(plan.revision == graph.revision && plan.cfg_revision == graph.cfg_revision, Error::kRevision);
    PhasePairs original(input, graph);
    Require(plan.pairs.size() == original.Count(), Error::kCoverage);
    for (std::size_t i = 0; i < plan.pairs.size(); ++i)
      Require(plan.pairs[i] == original.Pair(i), Error::kCoverage);
    const auto lazy=VerifyLazyModuleReads(graph,plan);
    if(const auto* error=std::get_if<Error>(&lazy))return *error;
    return std::uint64_t{};
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<ModuleGuards, ModuleGuardError> BuildPhasedModuleGuards(
    const analysis::PhasedValueInput& input, const analysis::ValueProgram& graph) {
  try {
    PhasePairs original(input, graph);
    ModuleGuards plan{graph.revision, graph.cfg_revision};
    plan.pairs.reserve(original.Count());
    for (std::size_t i = 0; i < original.Count(); ++i) plan.pairs.push_back(original.Pair(i));
    const auto checked = VerifyPhasedModuleGuards(input, graph, plan);
    if (const auto* failure = std::get_if<Error>(&checked)) return *failure;
    return plan;
  } catch (Error error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
