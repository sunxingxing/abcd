// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_ANALYSIS_FUNCTION_CREATION_SITES_H_
#define ABCD_ANALYSIS_FUNCTION_CREATION_SITES_H_

#include <span>

#include "abcd/abc/literal_array.h"
#include "abcd/abc/method_target.h"
#include "abcd/analysis/function_creation.h"
#include "abcd/analysis/semantic_ir.h"

namespace abcd::analysis {
class CreationSiteInstructions;
struct FunctionSiteId {
  std::uint32_t value = 0;
  auto operator<=>(const FunctionSiteId&) const = default;
};
struct FunctionSiteRange { FunctionSiteId first; std::uint32_t count = 0; };
inline constexpr std::uint32_t kNoLiteralProperty = UINT32_MAX;
struct FunctionCreationSite {
  abc::EntityOffset target;
  abc::EntityOffset creator;
  abc::CodeOffset pc;
  FunctionCreation creation;
  abc::MethodTarget resolved;
  // Object-literal method occurrence: CREATEOBJECTWITHBUFFER key ordinal and
  // literal tag. Its creation has kMethod/kLiteralObject, a buffer-affiliate
  // length and no pool slot. kNoLiteralProperty for DEFINEFUNC/DEFINEMETHOD.
  std::uint32_t property = kNoLiteralProperty;
  abc::LiteralTag tag = abc::LiteralTag::kNull;
  std::optional<abc::PoolIndex> object_literal;
};
enum class FunctionSiteError : std::uint8_t {
  kMalformedCreation, kResourceLimit, kWorkLimit
};
struct FunctionSiteFailure {
  std::variant<FunctionSiteError, abc::MetadataError, abc::BodyFailure,
               abc::MethodTargetError, abc::MethodAttributeError> error;
  std::optional<abc::EntityOffset> creator;
  std::optional<abc::CodeOffset> pc;
};
// Immutable occurrences of modern DEFINEFUNC/DEFINEMETHOD and of method entries
// in modern CREATEOBJECTWITHBUFFER literals (v7 ExtractObjectDatas pairs a key
// with METHOD*+METHOD_AFFILIATE; CloneObjectLiteral binds env/home), resolved in each
// caller's pool region. Includes unreachable sites: reachability, runtime kind,
// home object, captures and child publication require separate owner proofs.
// Never collapse two sites referring to the same target into one closure.
// Same unchanged file/header/index/lookup precondition as ClassMethodSites.
class FunctionCreationSites {
 public:
  FunctionCreationSites(FunctionCreationSites&&) noexcept = default;
  FunctionCreationSites& operator=(FunctionCreationSites&&) noexcept = default;
  [[nodiscard]] static std::variant<FunctionCreationSites, FunctionSiteFailure> Build(
      const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
      const CreationSiteInstructions* instructions = nullptr);
  [[nodiscard]] FunctionSiteRange Find(abc::EntityOffset method) const;
  // Exact occurrence lookup in the same target/caller/PC index. Family readers
  // must not scan all uses of a shared target for every creation.
  [[nodiscard]] std::optional<FunctionSiteId> FindOccurrence(abc::EntityOffset target,
      abc::EntityOffset creator, abc::CodeOffset pc,
      std::uint32_t property = kNoLiteralProperty) const;
  // Object-literal method occurrences of one CREATEOBJECTWITHBUFFER, in key
  // order. O(log S); the span stays valid for this immutable index.
  [[nodiscard]] std::span<const FunctionSiteId> FindLiteral(abc::EntityOffset creator,
                                                            abc::CodeOffset pc) const;
  // All indexed creations by this method, ordered by PC and literal ordinal.
  [[nodiscard]] std::span<const FunctionSiteId> FromCreator(abc::EntityOffset creator) const;
  // A skipped literal is safe for occurrence lookup, but cannot close a census
  // of everything the creator can instantiate.
  [[nodiscard]] bool HasOpenLiteralTargets(abc::EntityOffset creator) const;
  [[nodiscard]] std::size_t OpenLiteralCreatorCount() const { return open_literal_creators_.size(); }
  [[nodiscard]] bool HasCreations(abc::EntityOffset creator) const;
  [[nodiscard]] std::uint32_t InstructionCount(abc::MethodPosition method) const {
    return method.value < instruction_counts_.size() ? instruction_counts_[method.value] : 0;
  }
  // This candidate selects the phased reader. Only the checked property
  // enumeration protocol and its control/exception proofs authorize output.
  [[nodiscard]] bool HasPropertyEnumeration(abc::MethodPosition) const;
  [[nodiscard]] std::size_t Size() const { return sites_.size(); }
  [[nodiscard]] const FunctionCreationSite* At(FunctionSiteId site) const {
    return site.value < sites_.size() ? &sites_[site.value] : nullptr;
  }
  [[nodiscard]] std::size_t AllocatedBytes() const {
    return sizeof(*this) + sites_.capacity() * sizeof(FunctionCreationSite) +
           creator_order_.capacity() * sizeof(FunctionSiteId) +
           open_literal_creators_.capacity() * sizeof(abc::EntityOffset) +
           instruction_counts_.capacity() * sizeof(std::uint32_t) +
           property_enumeration_methods_.capacity() * sizeof(abc::MethodPosition);
  }
 private:
  FunctionCreationSites() = default;
  std::vector<FunctionCreationSite> sites_;
  std::vector<FunctionSiteId> creator_order_;  // Sorted by (creator, pc, property).
  std::vector<abc::EntityOffset> open_literal_creators_;
  std::vector<std::uint32_t> instruction_counts_;
  std::vector<abc::MethodPosition> property_enumeration_methods_;
};
}  // namespace abcd::analysis
#endif
