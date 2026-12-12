// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_GENERATOR_COMPLETION_H_
#define ABCD_SOURCE_GENERATOR_COMPLETION_H_

#include "abcd/analysis/yield_region.h"
#include "abcd/analysis/catch_payload_domain.h"
#include "generator_delegate.h"
#include "abcd/source/async_completion.h"
#include "abcd/source/generator_failure.h"

namespace abcd::source {
enum class GeneratorExecution : std::uint8_t { kSynchronous, kAsynchronous };
enum class GeneratorEntry : std::uint8_t { kNative, kOrdinaryMethod, kNativeFormals };
struct GeneratorBody {
  abc::MethodBody body;
  std::vector<abc::CodeOffset> source_pcs;
  std::vector<analysis::YieldSite> yields;
  std::vector<analysis::AwaitSite> awaits;
  abc::CodeOffset creation;
  // This normalized body still has invocation-time source events. Only a
  // verified native signature can publish it as a generator callable.
  bool requires_formal_projection = false;
  bool writes_parameters = false;
  bool ark_explicit_return = false;
};
// A routing hint only. Normalization must prove the allocator, callable and
// complete control protocol before admitting a generator body.
[[nodiscard]] bool HasRawGeneratorCreation(const abc::MethodBody&);
// Normalize decoded OH7 synchronous generator entry and direct/delegated exits.
// Resume dispatch uses the common typed JEQZ predicate, independent of encoding
// width; destinations must still skip exactly the RETURN and THROW routes.
// Keep user handlers through shared catch-input analysis and exact PC rebasing.
// Preserve inline RETURN cleanup in the common value/control graph;
// CompletionPlan/FunctionTree route those effects at the native yield without
// reading its private pending payload. Cleanup cannot observe VM resume writes
// or depend on the dispatch accumulator. Follow original successors for
// accumulator availability, including cleanup-owned exceptional entries. SSA
// owns values and merges. Cleanup may suspend at another certified direct yield with
// independent result/mode slots. OH7 handleReturn_ prevents reinjecting outer
// cleanup; nested RETURN routes remain unsupported. Branches stay within the
// cleanup/payload boundary and cannot enter inner resume interiors. Native
// RETURN/THROW at the inner yield overrides the outer pending completion.
// Never erase user effects or admit a coroutine by schema resemblance.
// Exact synchronous YieldStar folds to ValueYield(kDelegate) at GetIterator;
// only its matched Iterator.Close handler is removed. All private slots must
// be dead at continuation/user catch, and no user boundary/interior entry may
// bisect delegation. Injected RETURN cleanup in yield* remains unsupported.
// Async execution admits Prepare, direct yields and shared AwaitRegion
// continuations, with an implicit exit or one terminal ExplicitReturn.
// Both intrinsic yield waits fold into native yield. A verified inline
// RETURN cleanup uses the same completion route as synchronous yield.
// Private slots stay unobserved outside their original protocols. An
// explicit settlement is Ark source because the native request queue
// resolves with the raw await resume value on either mode.
// I instructions,
// B branches, H handlers, Y yields, R dispatch spans: normalization/rebasing
// O(I+(Y+B+H) log(I+1)), shared catch analysis O((I+Y+H) log(Y+1)+I log(R+1))
// after dispatch construction; O(I+Y+R) storage.
[[nodiscard]] std::variant<GeneratorBody, GeneratorCompletionFailure, abc::MetadataError> NormalizeGenerator(
    const abc::MethodBody& body, const abc::FrameLayout& frame,
    abc::ProfileId profile, ResourceFailureScope resources, std::size_t bytes, const GeneratorNames* names = nullptr,
    GeneratorExecution execution = GeneratorExecution::kSynchronous,
    GeneratorEntry entry = GeneratorEntry::kNative,
    analysis::ExternalExceptionPolicy exceptions = analysis::ExternalExceptionPolicy::kPinnedRuntime);
}  // namespace abcd::source
#endif
