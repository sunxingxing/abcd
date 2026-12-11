// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#ifndef ABCD_SOURCE_MEMBER_DEFINITIONS_H_
#define ABCD_SOURCE_MEMBER_DEFINITIONS_H_
#include "abcd/analysis/value_ir.h"
#include "abcd/abc/class_buffer.h"
#include <array>
#include <span>
namespace abcd::analysis { struct GuardedRead; }
namespace abcd::source {
class EffectOrder;
struct AccessorDefinition {
  std::optional<analysis::OpId> getter;
  std::optional<analysis::OpId> setter;
  bool operator==(const AccessorDefinition&) const = default;
};
struct MethodDefinition {
  analysis::OpId method;
  bool operator==(const MethodDefinition&) const = default;
};
struct DefinitionMethod {
  std::optional<analysis::OpId> operation;
  abc::ClassMethodKind kind;
};
struct DefinitionOrder {
  std::uint32_t value = 0;
  auto operator<=>(const DefinitionOrder&) const = default;
};
struct ComputedMemberKey {
  analysis::UseId use;
  bool operator==(const ComputedMemberKey&) const = default;
};
using MemberDefinitionKey = std::variant<abc::PoolIndex, ComputedMemberKey>;
struct MemberDefinitionSite {
  analysis::OpId creation;
  analysis::OpId definition;
  analysis::ValueId home;
  std::optional<analysis::OpId> prototype;
  MemberDefinitionKey key;
  std::variant<AccessorDefinition, MethodDefinition> members;
  // CFG reverse-postorder position, not bytecode/operation-ID order. It only
  // orders syntax after the common effect/dominance projection succeeds.
  DefinitionOrder order;
  std::array<DefinitionMethod, 2> Methods() const {
    if (const auto* accessor = std::get_if<AccessorDefinition>(&members))
      return {{{accessor->getter, abc::ClassMethodKind::kGetter}, {accessor->setter, abc::ClassMethodKind::kSetter}}};
    return {{{std::get<MethodDefinition>(members).method, abc::ClassMethodKind::kOrdinary}, {{}, abc::ClassMethodKind::kOrdinary}}};
  }
  std::optional<analysis::OpId> Method(abc::ClassMethodKind kind) const {
    for (const auto& method : Methods()) if (method.kind == kind && method.operation) return method.operation;
    return {};
  }
  bool operator==(const MemberDefinitionSite&) const = default;
};
struct MemberDefinitionSites {
  analysis::IrRevision revision;
  std::vector<MemberDefinitionSite> sites;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
};
struct ClassKeyPhases {
  analysis::WorkBlockId commit;
  std::optional<analysis::ValueHandler> handler;
  bool operator==(const ClassKeyPhases&) const = default;
};
// An explicit VM conversion with one observable use by its member install.
// Ordered by class creation and member order. This is original-graph evidence;
// the source expression still must preserve operand effects and catch state.
struct ClassKeyEvaluation {
  analysis::OpId creation, definition, conversion;
  analysis::UseId key, input;
  // Absent on a normal projection, where the original cleanup proof remains
  // the authority on dispatch. A phased exit with no handler propagates.
  std::optional<ClassKeyPhases> phases;
  bool operator==(const ClassKeyEvaluation&) const = default;
};
// Retain the serialized diagnostic domain used by existing class callers.
enum class ClassDefinitionError : std::uint8_t { kInput, kFlow, kResourceLimit, kWorkLimit };

using MemberDefinitionError = ClassDefinitionError;

enum class DefinitionReceiver : std::uint8_t { kClass, kObject };
// Discover member/function/home occurrences; this is not descriptor merging or
// permission to move effects. Object sites have a direct fresh object owner;
// class sites may additionally name a prototype read. Neither route proves
// absence of observation, property order, capture correctness or source syntax.
// Computed class sites retain the actual key use. Key conversion, collision
// and source evaluation order are separate from method/home discovery.
// Nonempty discovery can transfer its checked order for this same graph.
[[nodiscard]] std::variant<MemberDefinitionSites, MemberDefinitionError>
FindMemberDefinitions(const analysis::ValueProgram&, DefinitionReceiver,
                      analysis::SemanticBudget = {}, EffectOrder* retained_order = nullptr);
struct MemberDefinitionProjection {
  struct DataDefinition {
    analysis::OpId allocation, definition;
    DefinitionOrder order;
    bool operator==(const DataDefinition&) const = default;
  };
  std::vector<std::optional<analysis::OpId>> owners;
  std::vector<analysis::OpId> prototypes;
  std::size_t allocated_bytes = 0;
  std::uint64_t work = 0;
  std::vector<ClassKeyEvaluation> key_evaluations;
  std::vector<DataDefinition> data_definitions;
  bool guarded_operands = false;
};
// The verified installation carries the allocation as receiver or home
// object. Even an owned operation's other operands may observe a value.
[[nodiscard]] inline bool IsPrivateMemberReceiverUse(
    std::span<const std::optional<analysis::OpId>> owners, analysis::OpId owner,
    analysis::OpId allocation, analysis::OperandRole role) {
  return !owners.empty() && owners[owner.value] == allocation &&
      (role == analysis::OperandRole::kBase || role == analysis::OperandRole::kHomeObject);
}
// Proves a closed, unobserved allocation-to-installation effect corridor on
// fresh ordinary objects, rederiving supplied sites. No class private-cell,
// prototype-read or instance-initializer exceptions apply. This does not prove
// descriptor/key merging, buffer state, function bodies or source correspondence.
// A checked phased read/guard pair may occupy one operand of the corridor.
// Supply pairs for this graph, sorted by read, from the guarded-read proof.
[[nodiscard]] std::variant<MemberDefinitionProjection, MemberDefinitionError>
ProjectObjectDefinitions(const analysis::ValueProgram&,
                         std::span<const MemberDefinitionSite>,
                         analysis::SemanticBudget = {},
                         std::span<const analysis::GuardedRead> = {});
}  // namespace abcd::source
#endif
