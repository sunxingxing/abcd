// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/concurrent_directive.h"
#include "concurrent_completion.h"
#include "concurrent_async.h"
#include "function_context.h"
#include "method_timing.h"
#include "phased_function_file.h"
#include "exception_tree.h"
#include <limits>
#include <new>
#include <stdexcept>
namespace abcd::source {
std::size_t ConcurrentDirective::AllocatedBytes() const {
  return (requests_.capacity()+bindings_.capacity())*sizeof(abc::ModuleRequestId);
}
std::variant<ConcurrentDirective,ConcurrentFailure> ProveConcurrentDirective(
    const FunctionContext& owner, const analysis::ValueProgram& graph, const abc::MethodBody* original) {
  return ProveConcurrentDirective(owner, graph, original, nullptr);
}
std::variant<ConcurrentDirective,ConcurrentFailure> ProveConcurrentDirective(
    const FunctionContext& owner,const analysis::ValueProgram& graph,
    const abc::MethodBody* original,const FilePhasedFunction* phases,
    std::optional<ConcurrentParameterCapture> parameter_capture) {
  try {
  if(!owner.Concurrent() || !IsConcurrentCallable(owner.Callable()) ||
      (IsMethodCallable(owner.Callable()) && !owner.ClassSite()) ||
      ConcurrentOutput(owner.Identity().contract)!=ConcurrentOutputPolicy::kArkDirectiveV1) {
    ConcurrentFailure failure;failure.kind=ConcurrentError::kNotificationOwner;failure.method=owner.Target();return failure;
  }
  const auto& metadata=*owner.Concurrent();
  ConcurrentDirective result{owner.Target(),owner.Callable(),graph.revision,graph.cfg_revision};
  result.record_=metadata.location.record;result.identity_=owner.Identity();
  result.parameter_capture_=parameter_capture;
  if (IsAsyncCallable(owner.Callable())) {
    if (!original || !metadata.asynchronous) { auto e=metadata.location; e.kind=ConcurrentError::kAsync; return e; }
    if (phases && (!phases->MatchesOwner(owner) || phases->Record() != metadata.location.record ||
                   &phases->OriginalBody() != original ||
                   &phases->Phases().Graph() != &graph)) {
      auto failure = metadata.location;
      failure.kind = ConcurrentError::kCorrespondence;
      return failure;
    }
    const auto sites = phases ? phases->ConcurrentProjection() : std::span<const analysis::SemanticInstruction>{};
    const auto verify = [&](const auto& checked) {
      if (const auto* error = std::get_if<ConcurrentFailure>(&checked)) {
        auto failure = *error;
        failure.method = owner.Target();
        failure.record = metadata.location.record;
        throw failure;
      }
    };
    // Without the canonical file projection, use the caller's original while
    // the otherwise durable replay snapshot is still unallocated.
    if (sites.empty())
      verify(VerifyConcurrentAsync(*original, owner.Frame(), owner.Identity().profile, graph));
    auto evidence = std::make_shared<ConcurrentAsyncEvidence>();
    if (phases) evidence->defaults = phases->ParameterDefaults();
    evidence->frame=owner.Frame(); evidence->profile=owner.Identity().profile;
    if (sites.empty()) {
      auto& body = std::get<abc::MethodBody>(evidence->input);
      body.instructions = original->instructions;
      body.tries = original->tries;
      body.handlers = original->handlers;
    } else {
      // The file-owned lifted flow and the working value graph are distinct
      // facts. Retain just the original/working site and return classification
      // needed again after the file input dies.
      evidence->approximate_prelude = phases->TreeInput().approximate_async_prelude;
      auto& projected = evidence->input.emplace<std::vector<ConcurrentAsyncSite>>();
      projected.reserve(sites.size());
      for (const auto& site : sites) {
        projected.push_back({site.pc, site.origin, std::holds_alternative<analysis::ReturnOperation>(site.operation)});
      }
      verify(VerifyConcurrentAsync(*evidence, graph));
    }
    result.async_=std::move(evidence);
  } else {
    const auto checked=BuildConcurrentCompletion(graph);
    if(const auto* error=std::get_if<ConcurrentFailure>(&checked)){auto failure=*error;failure.method=owner.Target();failure.record=metadata.location.record;return failure;}
  }
  if (metadata.module.imports.size() > result.bindings_.max_size() ||
      metadata.module.namespace_imports.size() > result.bindings_.max_size() - metadata.module.imports.size())
    return ConcurrentFailure{ConcurrentError::kResourceLimit};
  if (metadata.requests.present) {
    result.requests_.reserve(metadata.requests.entries.size());
    for (const auto& request : metadata.requests.entries) result.requests_.push_back(request.request);
  } else {
    // GetConcurrentRequestedModules returns nullopt here: ModuleEvaluation
    // walks the whole table in index order. Materialize the effective set,
    // never a fabricated annotation. ConcurrentReferenceProof must witness
    // each request, including dependencies not read in the function body.
    const auto count = metadata.module.requests.size();
    if (count && count - 1 > std::numeric_limits<std::uint16_t>::max()) {
      auto failure = metadata.location;
      failure.kind = ConcurrentError::kRequests;
      return failure;
    }
    result.requests_.reserve(count);
    for (std::size_t i = 0; i < count; ++i)
      result.requests_.push_back(abc::ModuleRequestId{static_cast<std::uint16_t>(i)});
  }
  result.bindings_.reserve(metadata.module.imports.size()+metadata.module.namespace_imports.size());
  for(const auto& binding:metadata.module.imports)result.bindings_.push_back(binding.request);
  for(const auto& binding:metadata.module.namespace_imports)result.bindings_.push_back(binding.request);
  return result;
  }catch(const ConcurrentFailure& e){return e;}
  catch(const std::bad_alloc&){ConcurrentFailure e;e.kind=ConcurrentError::kResourceLimit;return e;}
  catch(const std::length_error&){ConcurrentFailure e;e.kind=ConcurrentError::kResourceLimit;return e;}
}
}
