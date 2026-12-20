// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../phase_arena.h"
#include "../analysis/value_operation.h"
#include "module_aliases.h"
#include "record_module_reads.h"
#include "effect_order.h"
#include "module_binding_name.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <stdexcept>
#include <functional>
#include <type_traits>

#include "abcd/abc/string_entity.h"
#include "abcd/corpus/abc_file.h"
#include "../analysis/phased_value_import.h"
#include "../analysis/register_value_rule.h"

namespace abcd::source {
namespace {
using Error = ModuleAliasError;
struct AliasSource {
  const RouteInputIdentity& identity;
  abc::EntityOffset method, record;
  const analysis::ValueProgram& graph;
  const ModuleGuards& guards;
  const ModuleSlotSet* entry_modules;
  ModuleAccess access;
  bool entry = false;
  std::variant<std::reference_wrapper<const FunctionInput>,
      std::reference_wrapper<const analysis::PhasedValueInput>> input;
};
class AliasBinder {
 public:
  AliasBinder(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, AliasSource input, const RecordModuleContext& context,
      ModuleOwnerId owner, NameId first_name)
      : file_(file), header_(header), index_(index), input_(input),
        context_(context),
        result_{input.identity, input.method, input.record, owner, input.graph.revision,
            input.graph.cfg_revision, {}, {}, first_name} {}

  ModuleAliases Bind() {
    const auto& graph = input_.graph;
    const auto& identity = input_.identity;
    Require(context_.record() == input_.record && identity.profile == header_.profile &&
        identity.abc_version == header_.version && identity.file_size == header_.file_size,
        Error::kIdentity);
    const auto guards = std::visit([&](const auto& source) {
      if constexpr (std::is_same_v<std::decay_t<decltype(source.get())>, FunctionInput>)
        return VerifyModuleGuards(source.get(), graph, input_.guards);
      else return VerifyPhasedModuleGuards(source.get(), graph, input_.guards);
    }, input_.input);
    if (const auto* error = std::get_if<ModuleGuardError>(&guards)) throw *error;
    const auto module = context_.ForOwner(file_, input_.record);
    auto resolved = ResolveRecordModuleReads(file_, header_, module.get(), graph, identity.contract, context_);
    if (const auto* error = std::get_if<ModuleReadFailure>(&resolved)) throw *error;
    const auto& reads = std::get<ModuleReads>(resolved);
    Require(reads.bindings.size() == input_.guards.pairs.size(), Error::kCoverage);
    const auto count = reads.bindings.size();
    result_.evaluations.reserve(count);
    guard_names_.reserve(count);
    local_names_.reserve(count);
    order_.reserve(count);
    std::size_t external = 0;
    if (module) {
      Require(module->imports.size() <= kMaxId && module->namespace_imports.size() <=
          kMaxId - module->imports.size(), Error::kResourceLimit);
      external = module->imports.size() + module->namespace_imports.size();
    }
    for (std::size_t i = 0; i < count; ++i) {
      const auto& read = reads.bindings[i];
      const auto pair = input_.guards.pairs[i];
      Require(read.operation == pair.read, Error::kCoverage);
      if (pair.approximate)
        Require(!pair.guard && analysis::IsEagerExternalValue(read.read) &&
            std::holds_alternative<ImportedModuleBinding>(read.target) &&
            context_.ExternalReadPolicy(file_, input_.record) == analysis::ModuleReadPolicy::kApproximateExternal,
            Error::kCoverage);
      const auto local = std::visit([](const auto& binding) { return binding.local; }, read.target);
      local_names_.push_back(local);
      if (pair.guard)
        guard_names_.push_back(*std::get<analysis::ValueGuard>(graph.ops[pair.guard->value].operation).name);
      else guard_names_.push_back(std::monostate{});
      order_.push_back(i);
      // Allocate source identity by the record inventory, never by function
      // encounter order or name equality. Equal names in different VM slots
      // remain distinct bindings; the common spelling plan keeps them disjoint.
      const auto base = read.read.space == analysis::ModuleSpace::kLocal ? external : 0;
      Require(read.binding_slot.value <= kMaxId - base, Error::kResourceLimit);
      result_.evaluations.push_back({pair, read.read,
          {result_.owner, {static_cast<std::uint32_t>(base + read.binding_slot.value)}}});
    }
    result_.entry = input_.entry;
    ResolveWrites(external);
    ResolveGuardNames();
    DecodeNames();
    for (std::size_t i = 0; i < count; ++i) {
      if (!result_.evaluations[i].pair.guard) continue;
      if (classes_[NameIndex(local_names_[i])] != classes_[NameIndex(std::get<abc::EntityOffset>(guard_names_[i]))])
        throw ModuleAliasFailure{Error::kGuardName,
            graph.origins[graph.ops[result_.evaluations[i].pair.guard->value].origin.value].pc};
    }
    SharedBindingNames local_bindings;
    if (!result_.writes.empty() || !reads.bindings.empty()) {
      Require(module != nullptr, Error::kCoverage);
      auto named = RecordModuleNames::Get(context_, file_, header_);
      if (const auto* failure = std::get_if<ModuleBindingNameFailure>(&named)) {
        std::visit([&](auto error) {
          if constexpr (std::is_same_v<decltype(error), abc::MetadataError>) throw error;
          else switch (error) {
            case ModuleBindingNameError::kResourceLimit: throw Error::kResourceLimit;
            case ModuleBindingNameError::kWorkLimit: throw Error::kWorkLimit;
            case ModuleBindingNameError::kName: throw Error::kCoverage;
          }
        }, *failure);
      }
      local_bindings = std::get<SharedBindingNames>(std::move(named));
    }
    struct AliasEntry { ModuleSymbol target; std::optional<std::size_t> read; bool writable; };
    std::pmr::vector<AliasEntry> entries{&scratch_};
    Require(result_.writes.size() <= kMaxId - count, Error::kResourceLimit);
    entries.reserve(count + result_.writes.size());
    for (std::size_t i = 0; i < count; ++i) {
      entries.push_back({result_.evaluations[i].target, i, false});
    }
    for (const auto& write : result_.writes) {
      entries.push_back({write.binding.target, {}, true});
    }
    std::sort(entries.begin(), entries.end(), [&](const auto& a, const auto& b) {
      return a.target < b.target;
    });
    std::size_t aliases = 0;
    std::optional<ModuleSymbol> previous;
    for (const auto& entry : entries) {
      if (previous != entry.target) ++aliases;
      previous = entry.target;
    }
    Require(aliases <= kMaxId - result_.first_name.value, Error::kResourceLimit);
    result_.aliases.reserve(aliases); result_.names.reserve(aliases);
    for (std::size_t first = 0; first < entries.size();) {
      const auto target = entries[first].target;
      auto end = first + 1;
      bool writable = entries[first].writable;
      while (end < entries.size() && entries[end].target == target) {
        writable |= entries[end++].writable;
      }
      const bool local = target.symbol.value >= external;
      const auto slot = target.symbol.value - (local ? external : 0);
      Require(!writable || local, Error::kCoverage);
      Require(!local || (local_bindings && slot < local_bindings->locals.size()), Error::kCoverage);
      Require(local || (local_bindings && slot < local_bindings->imports.size() && entries[first].read.has_value()), Error::kCoverage);
      const auto& text = local ? local_bindings->locals[slot] : local_bindings->imports[slot];
      const NameId name{result_.first_name.value + static_cast<std::uint32_t>(result_.names.size())};
      result_.names.emplace_back(text);
      // The module entry owns (declares) the record's local bindings, exactly
      // as the record adapter's entry syntax does; every other member refers
      // to them as module bindings.
      const bool owned = local && input_.entry;
      result_.aliases.push_back({target, name, writable || owned ? ModuleAccess::kMutable : ModuleAccess::kReadOnly,
          local ? local_bindings->evidence[slot] : local_bindings->import_evidence[slot], owned});
      first = end;
    }
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    return std::move(result_);
  }
 private:
  static constexpr auto kMaxId = std::numeric_limits<std::uint32_t>::max();
  void Require(bool condition, Error error) const { if (!condition) throw error; }
  void ResolveWrites(std::size_t external) {
    // The record initializer binds reads here and proves declarations/stores
    // through its own original first-store adapter. Callable references request
    // mutable access; this request alone never establishes initialization.
    if (input_.access == ModuleAccess::kReadOnly) return;
    Require(input_.access == ModuleAccess::kMutable, Error::kCoverage);
    const auto& graph = input_.graph;
    std::size_t count = 0;
    for (const auto& op : graph.ops) {
      count += op.life == analysis::ValueLife::kLive &&
          analysis::IsValueOperation<analysis::ValueModuleWrite>(op.operation);
    }
    result_.writes.reserve(count);
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      const auto* write = std::get_if<analysis::ValueModuleWrite>(&op.operation);
      if (!write || op.life != analysis::ValueLife::kLive) continue;
      // STMODULEVAR can initialize Hole, whereas native assignment has TDZ.
      // Reuse the immutable creation-time premise, across arbitrary child CFG
      // and effects. Never infer initialization from a metadata export row.
      if (!input_.entry && (!input_.entry_modules || !input_.entry_modules->Contains(write->slot)) &&
          !GuardedWrite(analysis::OpId{static_cast<std::uint32_t>(i)}, write->slot)) {
        Require(op.origin.value < graph.origins.size(), Error::kCoverage);
        const auto pc = graph.origins[op.origin.value].pc;
        if (!context_.AmbientStore(write->slot.value)) throw ModuleAliasFailure{Error::kInitialization, pc};
        if (!result_.ambient_write) result_.ambient_write = pc;
      }
      Require(op.origin.value < graph.origins.size() && op.use_count == 1 && !op.result &&
          op.first_use.value < graph.uses.size(), Error::kCoverage);
      const auto& origin = graph.origins[op.origin.value];
      const auto& original = std::visit([&](const auto& source) -> const analysis::SemanticInstruction& {
        if constexpr (std::is_same_v<std::decay_t<decltype(source.get())>, FunctionInput>) {
          Require(origin.site.value < source.get().Input().instructions.size(), Error::kCoverage);
          return source.get().Input().instructions[origin.site.value];
        } else {
          Require(origin.site.value < source.get().flow.instructions.size(), Error::kCoverage);
          return source.get().flow.instructions[origin.site.value];
        }
      }, input_.input);
      const auto* store = std::get_if<analysis::ModuleStore>(&original.operation);
      Require(store && store->slot == write->slot && origin.pc == original.pc &&
          origin.original == original.origin && origin.disposition == analysis::OriginDisposition::kRetained &&
          op.normal == original.effects.normal && op.before_throw == original.effects.before_throw &&
          op.exceptional == original.effects.exceptional &&
          op.exception_cause == original.effects.exception_cause, Error::kCoverage);
      const auto& use = graph.uses[op.first_use.value];
      const analysis::OpId id{static_cast<std::uint32_t>(i)};
      const auto* owner = std::get_if<analysis::OpId>(&use.owner);
      const auto domain = std::visit([&](const auto& operand) -> analysis::ValueKinds {
        if constexpr (std::is_same_v<std::decay_t<decltype(operand)>, analysis::ValueId>) {
          Require(operand.value < graph.values.size() && graph.values[operand.value].life == analysis::ValueLife::kLive,
              Error::kCoverage);
          return graph.values[operand.value].domain;
        } else return analysis::detail::DescribeScalarValue(
            {analysis::Accumulator{}, analysis::ScalarValue{operand}}).seed;
      }, use.operand);
      Require(owner && *owner == id && use.role == analysis::OperandRole::kStoredValue &&
          use.purpose == analysis::ReadPurpose::kOperand && domain.IsLanguage(), Error::kCoverage);
      Require(write->slot.value <= kMaxId - external, Error::kResourceLimit);
      result_.writes.push_back({id, {write->slot,
          {result_.owner, {static_cast<std::uint32_t>(external + write->slot.value)}}, false}});
    }
  }
  // A write whose exact preceding effect on every path is a successful Hole
  // guard of the same local slot assigns an initialized binding: a slot never
  // reverts to Hole, and no effect lies between the check and the store, so
  // native `x = v` (TDZ checked at the assignment) is equivalent. One effect
  // order per method; O(guards + B log B) for blocks B.
  bool GuardedWrite(analysis::OpId write, analysis::ModuleSlot slot) {
    if (input_.guards.pairs.empty()) return false;
    const auto& graph = input_.graph;
    if (!guard_slots_) {
      auto built = BuildEffectOrder(graph);
      if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&built)) {
        Require(*error != analysis::ValueAvailabilityError::kResourceLimit, Error::kResourceLimit);
        Require(*error != analysis::ValueAvailabilityError::kWorkLimit, Error::kWorkLimit);
        return false;
      }
      effects_.emplace(std::get<EffectOrder>(std::move(built)));
      guard_slots_.emplace(&scratch_);
      guard_slots_->reserve(input_.guards.pairs.size());
      for (const auto& pair : input_.guards.pairs) {
        if (!pair.guard || pair.read.value >= graph.ops.size()) continue;
        const auto* read = std::get_if<analysis::ValueModuleRead>(&graph.ops[pair.read.value].operation);
        if (read && read->space == analysis::ModuleSpace::kLocal && !read->request_namespace)
          guard_slots_->push_back({*pair.guard, read->slot});
      }
      std::sort(guard_slots_->begin(), guard_slots_->end(), [&](const auto& a, const auto& b) {
        return a.first < b.first;
      });
    }
    const auto* previous = std::get_if<analysis::OpId>(&(*effects_)->before[write.value]);
    if (!previous) return false;
    const auto found = std::lower_bound(guard_slots_->begin(), guard_slots_->end(), *previous,
        [](const auto& entry, analysis::OpId id) { return entry.first < id; });
    return found != guard_slots_->end() && found->first == *previous && found->second == slot;
  }
  void ResolveGuardNames() {
    std::sort(order_.begin(), order_.end(), [&](auto a, auto b) {
      const auto* left = std::get_if<abc::PoolIndex>(&guard_names_[a]);
      const auto* right = std::get_if<abc::PoolIndex>(&guard_names_[b]);
      return left && right ? *left < *right : !left && right;
    });
    for (std::size_t first = 0; first < order_.size();) {
      if (std::holds_alternative<std::monostate>(guard_names_[order_[first]])) { ++first; continue; }
      const auto slot = std::get<abc::PoolIndex>(guard_names_[order_[first]]);
      auto end = first + 1;
      while (end < order_.size()) {
        const auto* next = std::get_if<abc::PoolIndex>(&guard_names_[order_[end]]);
        if (!next || *next != slot) break;
        ++end;
      }
      const auto resolved = abc::ResolvePoolReference(file_, header_, index_, input_.method, slot,
          abc::PoolEntityKind::kString);
      if (const auto* error = std::get_if<abc::MetadataError>(&resolved)) throw *error;
      const auto entity = std::get<abc::PoolReference>(resolved).offset;
      for (auto i = first; i < end; ++i) { guard_names_[order_[i]] = entity; }
      first = end;
    }
  }
  std::size_t NameIndex(abc::EntityOffset entity) {
    const auto found = std::lower_bound(entities_.begin(), entities_.end(), entity);
    Require(found != entities_.end() && *found == entity, Error::kCoverage);
    return static_cast<std::size_t>(found - entities_.begin());
  }
  void DecodeNames() {
    constexpr std::size_t kNamesPerRead = 2; // Metadata local and guard diagnostic.
    Require(local_names_.size() <= kMaxId / kNamesPerRead, Error::kResourceLimit);
    entities_.reserve(local_names_.size() * kNamesPerRead);
    for (std::size_t i = 0; i < local_names_.size(); ++i) {
      entities_.push_back(local_names_[i]);
      if (const auto* guard = std::get_if<abc::EntityOffset>(&guard_names_[i])) entities_.push_back(*guard);
    }
    std::sort(entities_.begin(), entities_.end());
    entities_.erase(std::unique(entities_.begin(), entities_.end()), entities_.end());
    decoded_.reserve(entities_.size()); classes_.reserve(entities_.size());
    std::pmr::vector<std::size_t> order{&scratch_};
    order.reserve(entities_.size());
    for (const auto entity : entities_) {
      auto parsed = abc::ReadStringEntity(file_, header_, entity);
      if (const auto* error = std::get_if<abc::MetadataError>(&parsed)) throw *error;
      auto text = std::get<std::u16string>(std::move(parsed));
      order.push_back(decoded_.size()); classes_.push_back(0);
      decoded_.push_back(std::move(text));
    }
    // Intern by text once. Repeated long names at different entities must not
    // incur a full string comparison for every instruction occurrence.
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
      return decoded_[a] < decoded_[b];
    });
    std::size_t group = 0;
    for (std::size_t i = 0; i < order.size(); ++i) {
      if (i) {
        const auto& a = decoded_[order[i - 1]];
        const auto& b = decoded_[order[i]];
        if (a != b) ++group;
      }
      classes_[order[i]] = group;
    }
  }
  std::optional<EffectOrder> effects_;
  PhaseArena scratch_;
  std::optional<std::pmr::vector<std::pair<analysis::OpId, analysis::ModuleSlot>>> guard_slots_;
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  AliasSource input_;
  const RecordModuleContext& context_;
  ModuleAliases result_;
  std::pmr::vector<std::variant<std::monostate, abc::PoolIndex, abc::EntityOffset>> guard_names_{&scratch_};
  std::pmr::vector<abc::EntityOffset> local_names_{&scratch_}, entities_{&scratch_};
  std::pmr::vector<std::size_t> order_{&scratch_}, classes_{&scratch_};
  std::pmr::vector<std::u16string> decoded_{&scratch_};
};
std::variant<ModuleAliases, ModuleAliasFailure> BindAliases(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, AliasSource input, const RecordModuleContext& context,
    ModuleOwnerId owner, NameId first_name) {
  try { return AliasBinder(file, header, index, input, context, owner, first_name).Bind();
  } catch (const ModuleAliasFailure& error) { return error;
  } catch (Error error) { return ModuleAliasFailure{error};
  } catch (ModuleGuardError error) { return ModuleAliasFailure{error};
  } catch (const ModuleReadFailure& error) { return ModuleAliasFailure{error, error.pc};
  } catch (abc::MetadataError error) { return ModuleAliasFailure{error};
  } catch (const std::bad_alloc&) { return ModuleAliasFailure{Error::kResourceLimit};
  } catch (const std::length_error&) { return ModuleAliasFailure{Error::kResourceLimit}; }
}
}  // namespace
std::variant<ModuleAliases, ModuleAliasFailure> BindModuleAliases(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const FunctionInput& input,
    NormalModuleInput source, const RecordModuleContext& context,
    ModuleOwnerId owner, NameId first_name, ModuleAccess access) {
  const auto& values = source.owner;
  if (values.identity != input.Identity() || values.method != input.Method() ||
      values.record != input.Record() || values.capture_mode != input.Mode())
    return ModuleAliasFailure{Error::kIdentity};
  return BindAliases(file, header, index, {input.Identity(), input.Method(), input.Record(),
      source.graph, source.guards, &input.EntryModules(), access, false, std::cref(input)}, context, owner, first_name);
}
std::variant<ModuleAliases, ModuleAliasFailure> BindPhasedModuleAliases(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const PhasedModuleInput& input,
    const RecordModuleContext& context, ModuleOwnerId owner, NameId first_name) {
  return BindAliases(file, header, index, {input.identity, input.method, input.record,
      input.graph, input.guards, input.entry_modules, ModuleAccess::kMutable, input.entry, std::cref(input.phases)}, context, owner, first_name);
}
}  // namespace abcd::source
