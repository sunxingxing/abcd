// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/analysis/function_creation_sites.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <tuple>
#include <type_traits>

#include "abcd/analysis/creation_site_instructions.h"
#include "abcd/corpus/abc_file.h"

namespace abcd::analysis {
namespace {
using Error = FunctionSiteError;
class SiteScan {
 public:
  explicit SiteScan(SemanticBudget budget) : remaining_(budget) {}
  [[noreturn]] void Fail(Error error) const { throw FunctionSiteFailure{error, creator_, pc_}; }
  void Step(std::uint64_t count = 1) {
    if (count > remaining_.work) Fail(Error::kWorkLimit);
    remaining_.work -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    if (count > remaining_.bytes / width) Fail(Error::kResourceLimit);
    remaining_.bytes -= count * width;
  }
  void Release(std::size_t bytes) { remaining_.bytes += bytes; }
  template <class T, class... Alternatives> T Take(std::variant<Alternatives...> result) const {
    if (auto* value = std::get_if<T>(&result)) return std::move(*value);
    std::visit([&](const auto& error) {
      if constexpr (!std::is_same_v<std::decay_t<decltype(error)>, T>)
        throw FunctionSiteFailure{error, creator_, pc_};
    }, result);
    Fail(Error::kMalformedCreation);
  }
  // Visits (caller, pc, creation, literal target, property, tag, buffer). Instruction
  // creations carry no literal target. Unreadable or non-object-shaped literals
  // are skipped: ReadObjectBuffer independently refuses them at their creation.
  template <class Visit, class OpenLiteral> void Scan(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, const CreationSiteInstructions* instructions,
      Visit visit, OpenLiteral open_literal) {
    const auto publish = [&](abc::EntityOffset creator, abc::CodeOffset pc, const FunctionSiteAction& action) {
      if (const auto* buffered = std::get_if<BufferedObjectCreation>(&action)) {
        if (!Literal(file, header, index, creator, pc, buffered->literal, visit)) open_literal(creator);
      } else {
        visit(creator, pc, std::get<FunctionCreation>(action), std::optional<abc::EntityOffset>{},
              kNoLiteralProperty, abc::LiteralTag::kNull, std::optional<abc::PoolIndex>{});
      }
    };
    if (instructions) {
      for (const auto& site : instructions->Functions()) {
        creator_ = site.creator; pc_ = site.pc; Step();
        publish(site.creator, site.pc, site.action);
      }
    } else {
      for (const auto& method : index.methods) {
        creator_ = method.offset; pc_.reset(); Step();
        if (!method.code) continue;
        Step(method.code->instruction_bytes);
        const auto failure = abc::VisitMethodInstructions(
            file, header.profile, *method.code, {remaining_.bytes},
            [&](const abc::BodyInstruction& instruction, std::size_t scratch,
                std::size_t& decoder_limit) {
              pc_ = instruction.offset;
              Step();
              const auto lifted = LiftFunctionSiteAction(instruction.decoded);
              if (const auto* action = std::get_if<FunctionSiteAction>(&lifted)) {
                Admit(scratch, 1);
                publish(method.offset, instruction.offset, *action);
                Release(scratch);
                decoder_limit = remaining_.bytes;
              } else if (std::get<CreationError>(lifted) != CreationError::kUnsupportedOpcode) {
                Fail(Error::kMalformedCreation);
              }
              return true;
            });
        if (failure) throw FunctionSiteFailure{*failure, creator_, failure->offset};
      }
    }
    creator_.reset(); pc_.reset();
  }
  template <class Visit> bool Literal(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, abc::EntityOffset caller, abc::CodeOffset pc,
      abc::PoolIndex slot, Visit& visit) {
    const auto reference = abc::ResolvePoolReference(file, header, index, caller, slot,
                                                     abc::PoolEntityKind::kLiteralArray);
    if (const auto* error = std::get_if<abc::MetadataError>(&reference)) {
      if (*error == abc::MetadataError::kResourceLimit) Fail(Error::kResourceLimit);
      if (*error == abc::MetadataError::kFileChanged) throw FunctionSiteFailure{*error, creator_, pc_};
      return false;
    }
    const auto read = abc::ReadLiteralArrayView(file, header, std::get<abc::PoolReference>(reference).offset,
                                            {remaining_.bytes});
    const auto* view = std::get_if<const abc::LiteralArray*>(&read);
    if (!view) {
      const auto kind = std::get<abc::LiteralFailure>(read).kind;
      if (kind == abc::LiteralError::kResourceLimit) Fail(Error::kResourceLimit);
      if (kind == abc::LiteralError::kFileChanged)
        throw FunctionSiteFailure{abc::MetadataError::kFileChanged, creator_, pc_};
      return false;
    }
    const auto* literal = *view;
    Step(literal->entries.size());
    const auto& entries = literal->entries;
    bool complete = true;
    std::uint32_t property = 0;
    for (std::size_t at = 0; at < entries.size(); ++property) {
      // v7 ExtractObjectDatas: a key followed by one data entry, or by a
      // METHOD-family entry whose METHOD_AFFILIATE creates the function.
      if (at + 1 >= entries.size() || property == kNoLiteralProperty) return false;
      const auto& value = entries[at + 1];
      // The runtime also installs literal accessors. The current occurrence
      // index does not bind them, so a writer census must remain open.
      complete &= entries[at].tag == abc::LiteralTag::kString &&
          value.tag != abc::LiteralTag::kGetter && value.tag != abc::LiteralTag::kSetter &&
          value.tag != abc::LiteralTag::kMethodAffiliate;
      const bool method = value.tag == abc::LiteralTag::kMethod ||
          value.tag == abc::LiteralTag::kGeneratorMethod ||
          value.tag == abc::LiteralTag::kAsyncGeneratorMethod;
      if (!method) { at += 2; continue; }
      if (at + 2 >= entries.size() || entries[at + 2].tag != abc::LiteralTag::kMethodAffiliate) return false;
      const auto* target = std::get_if<abc::EntityOffset>(&value.value);
      const auto* length = std::get_if<abc::LiteralBits>(&entries[at + 2].value);
      at += 3;
      if (!target || !length || length->value > UINT8_MAX) { complete = false; continue; }
      const FunctionCreation creation{CreationKind::kMethod, {}, {static_cast<std::uint8_t>(length->value)},
                                      HomeObjectInput::kLiteralObject, 0};
      visit(caller, pc, creation, std::optional<abc::EntityOffset>{*target}, property, value.tag,
            std::optional{slot});
    }
    return complete;
  }
  std::size_t Bytes() const { return remaining_.bytes; }
  std::uint64_t Work() const { return remaining_.work; }
 private:
  SemanticBudget remaining_;
  std::optional<abc::EntityOffset> creator_;
  std::optional<abc::CodeOffset> pc_;
};
}  // namespace

FunctionSiteRange FunctionCreationSites::Find(abc::EntityOffset method) const {
  const auto first = std::lower_bound(sites_.begin(), sites_.end(), method,
      [](const auto& site, auto target) { return site.target < target; });
  const auto end = std::upper_bound(first, sites_.end(), method,
      [](auto target, const auto& site) { return target < site.target; });
  return {{static_cast<std::uint32_t>(first - sites_.begin())},
          static_cast<std::uint32_t>(end - first)};
}
std::optional<FunctionSiteId> FunctionCreationSites::FindOccurrence(
    abc::EntityOffset target, abc::EntityOffset creator, abc::CodeOffset pc,
    std::uint32_t property) const {
  const auto key = std::tuple{target, creator, pc, property};
  const auto found = std::lower_bound(sites_.begin(), sites_.end(), key,
      [](const auto& site, const auto& wanted) {
        return std::tuple{site.target, site.creator, site.pc, site.property} < wanted;
      });
  if (found == sites_.end() ||
      std::tuple{found->target, found->creator, found->pc, found->property} != key) return {};
  return FunctionSiteId{static_cast<std::uint32_t>(found - sites_.begin())};
}
std::span<const FunctionSiteId> FunctionCreationSites::FindLiteral(
    abc::EntityOffset creator, abc::CodeOffset pc) const {
  const auto key = std::tuple{creator, pc};
  const auto less = [&](FunctionSiteId id) {
    const auto& site = sites_[id.value]; return std::tuple{site.creator, site.pc};
  };
  const auto first = std::lower_bound(creator_order_.begin(), creator_order_.end(), key,
      [&](FunctionSiteId id, const auto& wanted) { return less(id) < wanted; });
  const auto end = std::lower_bound(first, creator_order_.end(), std::tuple{creator, pc, kNoLiteralProperty},
      [&](FunctionSiteId id, const auto& wanted) {
        const auto& site = sites_[id.value];
        return std::tuple{site.creator, site.pc, site.property} < wanted;
      });
  return std::span(creator_order_).subspan(first - creator_order_.begin(), end - first);
}
bool FunctionCreationSites::HasCreations(abc::EntityOffset creator) const {
  const auto first = std::lower_bound(creator_order_.begin(), creator_order_.end(), creator,
      [&](FunctionSiteId id, auto wanted) { return sites_[id.value].creator < wanted; });
  return first != creator_order_.end() && sites_[first->value].creator == creator;
}
std::span<const FunctionSiteId> FunctionCreationSites::FromCreator(abc::EntityOffset creator) const {
  const auto first = std::lower_bound(creator_order_.begin(), creator_order_.end(), creator,
      [&](FunctionSiteId id, auto wanted) { return sites_[id.value].creator < wanted; });
  const auto end = std::upper_bound(first, creator_order_.end(), creator,
      [&](auto wanted, FunctionSiteId id) { return wanted < sites_[id.value].creator; });
  return std::span(creator_order_).subspan(first - creator_order_.begin(), end - first);
}
bool FunctionCreationSites::HasOpenLiteralTargets(abc::EntityOffset creator) const {
  return std::binary_search(open_literal_creators_.begin(), open_literal_creators_.end(), creator);
}
std::variant<FunctionCreationSites, FunctionSiteFailure> FunctionCreationSites::Build(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    SemanticBudget allowance, const CreationSiteInstructions* instructions) {
  try {
    if (header.kind != abc::AbcKind::kDynamic || !std::holds_alternative<abc::DynamicLayout>(header.layout))
      return FunctionSiteFailure{abc::MetadataError::kUnsupportedProfile, {}, {}};
    if (file.Size() != header.file_size || file.CheckUnchanged())
      return FunctionSiteFailure{abc::MetadataError::kFileChanged, {}, {}};
    if (instructions && !instructions->Matches(file, header, index)) instructions = nullptr;
    SiteScan scan(allowance);
    scan.Admit(1, sizeof(FunctionCreationSites) + sizeof(SiteScan));
    std::size_t count = 0;
    scan.Scan(file, header, index, instructions, [&](auto, auto, const auto&, auto, auto, auto, auto) {
      if (count >= std::numeric_limits<std::uint32_t>::max() ||
          count >= scan.Bytes() / sizeof(FunctionCreationSite)) scan.Fail(Error::kResourceLimit);
      ++count;
    }, [](auto) {});
    // Count then reserve once: retained occurrence storage is admitted before
    // the second bounded scan. No growing vector overlaps uncharged bodies.
    FunctionCreationSites result;
    scan.Admit(count, sizeof(FunctionCreationSite));
    result.sites_.reserve(count);
    scan.Admit(result.sites_.capacity() - count, sizeof(FunctionCreationSite));
    // ResolveMethodTarget looks up both caller and target, and resolves one
    // regional pool entry. Charge every binary-search comparison upper bound.
    constexpr std::size_t kMethodLookups = 2;
    const auto lookup_work = std::bit_width(index.regions.size()) +
        kMethodLookups * std::bit_width(index.methods.size()) + 1;
    scan.Scan(file, header, index, instructions, [&](auto caller, auto pc, const auto& creation,
                                       std::optional<abc::EntityOffset> literal,
                                       std::uint32_t property, abc::LiteralTag tag,
                                       std::optional<abc::PoolIndex> buffer) {
      if (result.sites_.size() >= count)
        throw FunctionSiteFailure{abc::MetadataError::kFileChanged, caller, pc};
      scan.Step(lookup_work);
      const auto target = scan.Take<abc::MethodTarget>(literal
          ? abc::ResolveLiteralMethodTarget(index, header, lookup, caller, *literal)
          : abc::ResolveMethodTarget(file, header, index, lookup, caller, creation.method));
      result.sites_.push_back({index.methods[target.position.value].offset, caller, pc, creation, target,
                               property, tag, buffer});
    }, [&](abc::EntityOffset creator) {
      auto& open = result.open_literal_creators_;
      if (!open.empty() && open.back() == creator) return;
      if (open.size() == open.capacity()) {
        const auto previous = open.capacity();
        if (previous > std::numeric_limits<std::size_t>::max() / 2) scan.Fail(Error::kResourceLimit);
        const auto capacity = std::max(std::size_t{1}, previous * 2);
        scan.Admit(capacity, sizeof(abc::EntityOffset));
        open.reserve(capacity);
        scan.Admit(open.capacity() - capacity, sizeof(abc::EntityOffset));
        scan.Release(previous * sizeof(abc::EntityOffset));
      }
      open.push_back(creator);
    });
    if (result.sites_.size() != count || file.CheckUnchanged())
      return FunctionSiteFailure{abc::MetadataError::kFileChanged, {}, {}};
    std::sort(result.open_literal_creators_.begin(), result.open_literal_creators_.end(), [&](auto a, auto b) {
      scan.Step(); return a < b;
    });
    std::sort(result.sites_.begin(), result.sites_.end(), [&](const auto& a, const auto& b) {
      scan.Step();
      return std::tuple{a.target, a.creator, a.pc, a.property} <
             std::tuple{b.target, b.creator, b.pc, b.property};
    });
    scan.Admit(count, sizeof(FunctionSiteId));
    result.creator_order_.reserve(count);
    scan.Admit(result.creator_order_.capacity() - count, sizeof(FunctionSiteId));
    for (std::size_t i = 0; i < result.sites_.size(); ++i) {
      scan.Step();
      result.creator_order_.push_back({static_cast<std::uint32_t>(i)});
    }
    std::sort(result.creator_order_.begin(), result.creator_order_.end(), [&](auto a, auto b) {
      scan.Step();
      const auto& x = result.sites_[a.value]; const auto& y = result.sites_[b.value];
      return std::tuple{x.creator, x.pc, x.property} < std::tuple{y.creator, y.pc, y.property};
    });
    // Reuse the sizing result after admitting every required occurrence index.
    // It does not affect semantic admission or the fallback index route.
    if (instructions) {
      const auto counts = instructions->InstructionCounts();
      const auto available = scan.Bytes() / sizeof(std::uint32_t);
      if (!counts.empty() && counts.size() <= available && counts.size() <= scan.Work()) {
        try {
          std::vector<std::uint32_t> exact(counts.begin(), counts.end());
          if (exact.capacity() <= available) {
            scan.Step(counts.size());
            result.instruction_counts_ = std::move(exact);
          }
        } catch (const std::bad_alloc&) { }
      }
    }
    result.work_ = allowance.work - scan.Work();
    return result;
  } catch (const FunctionSiteFailure& failure) { return failure;
  } catch (const std::bad_alloc&) { return FunctionSiteFailure{Error::kResourceLimit, {}, {}};
  } catch (const std::length_error&) { return FunctionSiteFailure{Error::kResourceLimit, {}, {}}; }
}
}  // namespace abcd::analysis
