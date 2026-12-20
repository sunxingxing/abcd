// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../analysis/value_operation.h"
#include "tree_constants.h"
#include "../phase_arena.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <new>
#include <stdexcept>

#include "abcd/corpus/abc_file.h"
#include "abcd/source/scalar_expression.h"
#include "element_name.h"
#include "object_constants.h"
#include "object_descriptor_file.h"

namespace abcd::source {
namespace {
enum class TextUse : std::uint8_t { kMember, kLiteral, kNamedGuard };
struct ConstantUse {
  std::variant<abc::PoolIndex, abc::EntityOffset> reference;
  analysis::OpId operation;
  TextUse use;
};
using Error = TreeConstantError;
class ConstantResolver {
 public:
  ConstantResolver(const corpus::AbcFile& file, const abc::Header& header,
      const abc::MetadataIndex& index, abc::EntityOffset method,
      const analysis::ValueProgram& graph,
      std::span<const SignatureConstant> signature, std::span<const analysis::OpId> named_guards)
      : file_(file), header_(header), index_(index), method_(method), graph_(graph),
        signature_(signature), named_guards_(named_guards) {}
  TreeConstants Resolve(const ObjectDescriptorPlan* descriptors) {
    CheckInput();
    const auto maximum = std::numeric_limits<std::size_t>::max() - graph_.ops.size();
    if (signature_.size() > maximum || named_guards_.size() > maximum - signature_.size())
      throw Error::kResourceLimit;
    // Grow with actual text references, not all operations in the graph.
    result_.operations.reserve(graph_.ops.size());
    result_.operations.resize(graph_.ops.size());
    bool needs_iter_result = false;
    bool needs_number_type = false;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      const auto& op = graph_.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      const analysis::OpId id{static_cast<std::uint32_t>(i)};
      if (const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&op.operation)) {
        const auto text = std::to_string(indexed->index);
        result_.operations[i] = NameId{static_cast<std::uint32_t>(result_.names.size())};
        result_.names.emplace_back(text.begin(), text.end());
      }
      else if (analysis::IsValueOperation<analysis::ValueIterResult>(op.operation)) needs_iter_result = true;
      else if (const auto* access = std::get_if<analysis::ValueThisProperty>(&op.operation);access && access->name)
        uses_.push_back({*access->name,id,TextUse::kMember});
      else if (const auto* read = std::get_if<analysis::ValueNamedRead>(&op.operation))
        uses_.push_back({read->name, id, TextUse::kMember});
      else if (const auto* write = std::get_if<analysis::ValueNamedWrite>(&op.operation))
        uses_.push_back({write->name, id, TextUse::kMember});
      else if (const auto* write = std::get_if<analysis::ValueOwnWrite>(&op.operation))
        uses_.push_back({write->name, id, TextUse::kMember});
      else if (const auto* string = std::get_if<analysis::ValueString>(&op.operation))
        uses_.push_back({string->string, id, TextUse::kLiteral});
      else if (const auto* pattern = std::get_if<analysis::ValueArrayPattern>(&op.operation)) {
        if (const auto* pool = pattern->fallback ? std::get_if<abc::PoolIndex>(&*pattern->fallback) : nullptr)
          uses_.push_back({*pool, id, TextUse::kLiteral});
      }
      else if (const auto* thrown = std::get_if<analysis::ValueThrow>(&op.operation);
               thrown && thrown->kind == analysis::ThrowKind::kNamedTdz) {
        if (!thrown->tdz_name) throw Error::kGuardName;
        uses_.push_back({*thrown->tdz_name, id, TextUse::kNamedGuard});
      }
      else if (const auto* store = std::get_if<analysis::ValueGlobalWrite>(&op.operation))
        uses_.push_back({store->name, id, TextUse::kMember});
      else if (const auto* global = std::get_if<analysis::ValueGlobalRead>(&op.operation))
        uses_.push_back({global->name, id, TextUse::kMember});
      else {
        const auto* unary = std::get_if<analysis::ValueUnary>(&op.operation);
        const auto* branch = std::get_if<analysis::ValueBranch>(&op.operation);
        // Reserving the one language literal even for a proven Boolean is
        // harmless; no source operation or semantic premise is inferred here.
        needs_number_type |= (unary && unary->op == analysis::UnaryOperator::kTrueOrNonzeroNumber) ||
                             (branch && branch->predicate == analysis::UnaryOperator::kTrueOrNonzeroNumber);
      }
    }
    if (!signature_.empty()) {
      std::pmr::vector<std::uint8_t> seen{&scratch_};
      seen.resize(graph_.ops.size());
      for (const auto& literal : signature_) {
        if (literal.operation.value >= graph_.ops.size() || seen[literal.operation.value]) throw Error::kSignatureLiteral;
        const auto& op = graph_.ops[literal.operation.value];
        if (op.life != analysis::ValueLife::kRemoved || op.origin.value >= graph_.origins.size() ||
            graph_.origins[op.origin.value].disposition != analysis::OriginDisposition::kRetained)
          throw Error::kSignatureLiteral;
        seen[literal.operation.value] = 1;
        if (literal.kind == SignatureConstantKind::kArrayBuffer ||
            literal.kind == SignatureConstantKind::kObjectBuffer) continue;
        uses_.push_back({literal.reference, literal.operation,
                         literal.kind == SignatureConstantKind::kString
                             ? TextUse::kLiteral
                             : TextUse::kMember});
      }
    }
    AppendNamedGuards();
    const auto indexed_names = result_.names.size() + (needs_iter_result ? IterResultConstant::kProperties : 0);
    ResolveUses(indexed_names, needs_number_type, result_.operations, result_.texts);
    if (needs_number_type) {
      result_.number_type_text = TextId{static_cast<std::uint32_t>(result_.texts.size())};
      result_.texts.emplace_back(u"number");
    }
    if (needs_iter_result) {
      const IterResultConstant keys{NameId{static_cast<std::uint32_t>(result_.names.size())},
          NameId{static_cast<std::uint32_t>(result_.names.size() + 1)}};
      result_.names.emplace_back(u"value"); result_.names.emplace_back(u"done");
      for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
        if (graph_.ops[i].life == analysis::ValueLife::kLive &&
            analysis::IsValueOperation<analysis::ValueIterResult>(graph_.ops[i].operation))
          result_.operations[i] = keys;
      }
    }
    const auto objects = ResolveObjectConstants(file_, header_, index_, method_, graph_, result_, signature_);
    if (const auto* error = std::get_if<TreeConstantError>(&objects)) throw *error;
    if (const auto* error = std::get_if<abc::MetadataError>(&objects)) throw *error;
    if (descriptors) AppendObjectKeys(*descriptors);
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    result_.method = method_;
    result_.value_revision = graph_.revision;
    result_.cfg_revision = graph_.cfg_revision;
    return std::move(result_);
  }
  std::vector<std::u16string> GlobalReads() {
    // This pass reserves only free names. Do not allocate a graph-sized
    // expression table or decode unrelated properties and signature literals.
    for (const auto& op : graph_.ops) {
      if (op.life != analysis::ValueLife::kLive) continue;
      if (const auto* global = std::get_if<analysis::ValueGlobalRead>(&op.operation))
        uses_.push_back({global->name, {}, TextUse::kMember});
    }
    if (uses_.empty()) return {};
    CheckInput();
    ResolveUses(0, false, {}, result_.texts);
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    return std::move(result_.names);
  }
  NamedTdzConstantsResolved ResolveNamed(std::span<ExpressionConstant> operations,
                                  std::vector<std::u16string>& texts) {
    CheckInput();
    if (operations.size() != graph_.ops.size()) throw Error::kGuardName;
    std::optional<analysis::OpId> previous;
    for (const auto guard : named_guards_) {
      if (guard.value >= operations.size() || (previous && *previous >= guard) ||
          !std::holds_alternative<std::monostate>(operations[guard.value])) throw Error::kGuardName;
      previous = guard;
    }
    uses_.reserve(named_guards_.size());
    AppendNamedGuards();
    ResolveUses(0, false, operations, texts);
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    return {};
  }
 private:
  void CheckInput() {
    if (file_.Size() != header_.file_size || file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    if (graph_.ops.size() >= std::numeric_limits<std::uint32_t>::max()) throw Error::kResourceLimit;
    if (named_guards_.size() > graph_.ops.size()) throw Error::kGuardName;
  }
  void AppendNamedGuards() {
    for (const auto id : named_guards_) {
      if (id.value >= graph_.ops.size()) throw Error::kGuardName;
      const auto& op = graph_.ops[id.value];
      const auto* guard = std::get_if<analysis::ValueGuard>(&op.operation);
      if (op.life != analysis::ValueLife::kLive || !guard || !guard->name) throw Error::kGuardName;
      uses_.push_back({*guard->name, id, TextUse::kNamedGuard});
    }
  }
  void AppendObjectKeys(const ObjectDescriptorPlan& descriptors) {
    if (!descriptors.MatchesConstants(graph_)) throw Error::kObjectLiteral;
    const auto count = descriptors.state.properties.size();
    constexpr auto kMaxNameId = std::numeric_limits<std::uint32_t>::max();
    if (result_.names.size() > kMaxNameId || count > kMaxNameId - result_.names.size())
      throw Error::kResourceLimit;
    const auto names = result_.names.size() + count;
    if (names > result_.names.capacity()) result_.names.reserve(names);
    result_.object_keys.reserve(count);
    for (const auto& property : descriptors.state.properties) {
      result_.object_keys.push_back({static_cast<std::uint32_t>(result_.names.size())});
      result_.names.emplace_back(property.key);
    }
    result_.object_descriptors = &descriptors;
  }
  void ResolveUses(std::size_t indexed_names, bool needs_number_type,
                   std::span<ExpressionConstant> operations,
                   std::vector<std::u16string>& output_texts) {
    const auto sort_if_needed = [&](auto less) {
      if (!std::is_sorted(uses_.begin(), uses_.end(), less))
        std::sort(uses_.begin(), uses_.end(), less);
    };
    sort_if_needed([](const auto& a, const auto& b) {
      return std::get<abc::PoolIndex>(a.reference) < std::get<abc::PoolIndex>(b.reference);
    });
    for (std::size_t first = 0; first < uses_.size();) {
      const auto slot = std::get<abc::PoolIndex>(uses_[first].reference);
      auto end = first + 1;
      while (end < uses_.size() && std::get<abc::PoolIndex>(uses_[end].reference) == slot) { ++end; }
      const auto resolved = abc::ResolvePoolReference(file_, header_, index_, method_, slot, abc::PoolEntityKind::kString);
      const auto* target = std::get_if<abc::PoolReference>(&resolved);
      if (!target) throw std::get<abc::MetadataError>(resolved);
      for (auto i = first; i < end; ++i) { uses_[i].reference = target->offset; }
      first = end;
    }
    sort_if_needed([](const auto& a, const auto& b) {
      const auto left = std::get<abc::EntityOffset>(a.reference);
      const auto right = std::get<abc::EntityOffset>(b.reference);
      return left != right ? left < right : a.use < b.use;
    });
    std::size_t names = 0;
    std::size_t texts = needs_number_type ? 1 : 0;
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      if (i != 0 && uses_[i - 1].reference == uses_[i].reference &&
          (uses_[i - 1].use == TextUse::kMember) == (uses_[i].use == TextUse::kMember)) continue;
      if (uses_[i].use == TextUse::kMember) ++names;
      else ++texts;
    }
    result_.names.reserve(names + indexed_names);
    constexpr auto kMaxTextId = std::numeric_limits<std::uint32_t>::max();
    if (output_texts.size() > kMaxTextId || texts > kMaxTextId - output_texts.size())
      throw Error::kResourceLimit;
    output_texts.reserve(output_texts.size() + texts);
    for (std::size_t first = 0; first < uses_.size();) {
      const auto entity = std::get<abc::EntityOffset>(uses_[first].reference);
      auto read = abc::ReadStringEntity(file_, header_, entity);
      auto* text = std::get_if<std::u16string>(&read);
      if (!text) throw std::get<abc::MetadataError>(read);
      std::optional<NameId> name;
      std::optional<TextId> literal;
      std::shared_ptr<const std::u16string> guard_spelling;
      auto end = first;
      while (end < uses_.size() && std::get<abc::EntityOffset>(uses_[end].reference) == entity) {
        const auto& use = uses_[end++];
        if (use.use == TextUse::kMember) {
          if (!name) {
            if (IsElementName(*text)) throw Error::kElementName;
            name = NameId{static_cast<std::uint32_t>(result_.names.size())};
            // Members precede other uses of this entity. Transfer the
            // decoded buffer to the name, borrowing it for any later uses.
            result_.names.emplace_back(std::move(*text));
            text = &result_.names.back();
          }
          if (!operations.empty()) operations[use.operation.value] = *name;
        } else {
          if (!literal) {
            literal = TextId{static_cast<std::uint32_t>(output_texts.size())};
            if (name) output_texts.push_back(*text);
            else output_texts.push_back(std::move(*text));
            text = &output_texts.back();
          }
          if (use.use == TextUse::kNamedGuard) {
            if (!guard_spelling) {
              if (!IsSourceIdentifier(std::u16string_view{*text})) throw Error::kGuardName;
              guard_spelling = std::make_shared<const std::u16string>(*text);
            }
            const auto& operation = graph_.ops[use.operation.value].operation;
            const auto* guard = std::get_if<analysis::ValueGuard>(&operation);
            const auto slot = guard ? *guard->name : *std::get<analysis::ValueThrow>(operation).tdz_name;
            operations[use.operation.value] = std::make_shared<const NamedTdzConstant>(
                NamedTdzConstant{slot, *literal, guard_spelling});
          } else operations[use.operation.value] = *literal;
        }
      }
      first = end;
    }
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  abc::EntityOffset method_;
  const analysis::ValueProgram& graph_;
  TreeConstants result_;
  PhaseArena scratch_;
  std::pmr::vector<ConstantUse> uses_{&scratch_};
  std::span<const SignatureConstant> signature_;
  std::span<const analysis::OpId> named_guards_;
};
}  // namespace
GlobalReadNames ResolveGlobalReadNames(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method, const analysis::ValueProgram& graph) {
  try { return ConstantResolver(file, header, index, method, graph, {}, {}).GlobalReads();
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
TreeConstantResult ResolveTreeConstants(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index,
    abc::EntityOffset method, const analysis::ValueProgram& graph, std::span<const SignatureConstant> signature,
    std::span<const analysis::OpId> named_guards,
    const ObjectDescriptorPlan* object_descriptors) {
  try { return ConstantResolver(file, header, index, method, graph, signature, named_guards).Resolve(object_descriptors);
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<NamedTdzConstantsResolved, TreeConstantError, abc::MetadataError> ResolveNamedTdzConstants(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const analysis::ValueProgram& graph, std::span<const analysis::OpId> guards,
    std::span<ExpressionConstant> operations, std::vector<std::u16string>& texts) {
  if (guards.empty()) return NamedTdzConstantsResolved{};
  try { return ConstantResolver(file, header, index, method, graph, {}, guards).ResolveNamed(operations, texts);
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
