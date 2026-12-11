// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "tree_constants.h"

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
      const analysis::ValueProgram& graph, analysis::SemanticBudget budget,
      std::span<const SignatureConstant> signature, std::span<const analysis::OpId> named_guards)
      : file_(file), header_(header), index_(index), method_(method), graph_(graph),
        budget_(budget), bytes_(budget.bytes), work_(budget.work), signature_(signature), named_guards_(named_guards) {}
  TreeConstants Resolve(const ObjectDescriptorPlan* descriptors) {
    CheckInput();
    const auto maximum = std::numeric_limits<std::size_t>::max() - graph_.ops.size();
    if (signature_.size() > maximum || named_guards_.size() > maximum - signature_.size())
      throw Error::kResourceLimit;
    Reserve(uses_, graph_.ops.size() + signature_.size() + named_guards_.size());
    Reserve(result_.operations, graph_.ops.size());
    result_.operations.resize(graph_.ops.size());
    std::size_t indexed_names = 0;
    bool needs_iter_result = false;
    for (const auto& op : graph_.ops) {
      Step(); indexed_names += op.life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueIndexedWrite>(op.operation);
      needs_iter_result |= op.life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueIterResult>(op.operation);
    }
    if (needs_iter_result) indexed_names += IterResultConstant::kProperties;
    Reserve(result_.names, indexed_names);
    bool needs_number_type = false;
    for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
      Step();
      const auto& op = graph_.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      const analysis::OpId id{static_cast<std::uint32_t>(i)};
      if (const auto* indexed = std::get_if<analysis::ValueIndexedWrite>(&op.operation)) {
        const auto text = std::to_string(indexed->index);
        Admit(1, sizeof(std::u16string)); Admit(text.size(), sizeof(char16_t));
        result_.operations[i] = NameId{static_cast<std::uint32_t>(result_.names.size())};
        result_.names.emplace_back(text.begin(), text.end());
      }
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
      std::vector<std::uint8_t> seen;
      Reserve(seen,graph_.ops.size()); seen.resize(graph_.ops.size()); Step(graph_.ops.size());
      for (const auto& literal : signature_) {
        Step();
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
    ResolveUses(indexed_names, needs_number_type, result_.operations, result_.texts);
    if (needs_number_type) {
      result_.number_type_text = TextId{static_cast<std::uint32_t>(result_.texts.size())};
      Copy(u"number", result_.texts);
    }
    if (needs_iter_result) {
      const IterResultConstant keys{NameId{static_cast<std::uint32_t>(result_.names.size())},
          NameId{static_cast<std::uint32_t>(result_.names.size() + 1)}};
      Copy(u"value", result_.names); Copy(u"done", result_.names);
      for (std::size_t i = 0; i < graph_.ops.size(); ++i) {
        Step();
        if (graph_.ops[i].life == analysis::ValueLife::kLive &&
            std::holds_alternative<analysis::ValueIterResult>(graph_.ops[i].operation))
          result_.operations[i] = keys;
      }
    }
    const auto objects = ResolveObjectConstants(file_, header_, index_, method_, graph_, result_, {bytes_, work_}, signature_);
    if (const auto* error = std::get_if<TreeConstantError>(&objects)) throw *error;
    if (const auto* error = std::get_if<abc::MetadataError>(&objects)) throw *error;
    const auto storage = std::get<ObjectConstantStorage>(objects);
    Admit(storage.bytes, 1); Step(storage.work);
    if (descriptors) AppendObjectKeys(*descriptors);
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    result_.allocated_bytes = budget_.bytes - bytes_;
    result_.work = budget_.work - work_;
    result_.method = method_;
    result_.value_revision = graph_.revision;
    result_.cfg_revision = graph_.cfg_revision;
    return std::move(result_);
  }
  NamedTdzConstantCost ResolveNamed(std::span<ExpressionConstant> operations,
                                  std::vector<std::u16string>& texts) {
    CheckInput();
    if (operations.size() != graph_.ops.size()) throw Error::kGuardName;
    std::optional<analysis::OpId> previous;
    for (const auto guard : named_guards_) {
      Step();
      if (guard.value >= operations.size() || (previous && *previous >= guard) ||
          !std::holds_alternative<std::monostate>(operations[guard.value])) throw Error::kGuardName;
      previous = guard;
    }
    Reserve(uses_, named_guards_.size());
    AppendNamedGuards();
    ResolveUses(0, false, operations, texts, true);
    if (file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    return {budget_.bytes - bytes_, budget_.work - work_};
  }
 private:
  void CheckInput() {
    if (file_.Size() != header_.file_size || file_.CheckReadConsistency()) throw abc::MetadataError::kFileChanged;
    if (graph_.ops.size() >= std::numeric_limits<std::uint32_t>::max()) throw Error::kResourceLimit;
    Admit(1, sizeof(ConstantResolver));
    if (named_guards_.size() > graph_.ops.size()) throw Error::kGuardName;
  }
  void AppendNamedGuards() {
    for (const auto id : named_guards_) {
      Step();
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
    if (names > result_.names.capacity()) Reserve(result_.names, names);
    Reserve(result_.object_keys, count);
    for (const auto& property : descriptors.state.properties) {
      Step();
      result_.object_keys.push_back({static_cast<std::uint32_t>(result_.names.size())});
      Copy(property.key, result_.names);
    }
    result_.object_descriptors = &descriptors;
  }
  void ResolveUses(std::size_t indexed_names, bool needs_number_type,
                   std::span<ExpressionConstant> operations,
                   std::vector<std::u16string>& output_texts, bool late = false) {
    std::sort(uses_.begin(), uses_.end(), [&](const auto& a, const auto& b) {
      Step(); return std::get<abc::PoolIndex>(a.reference) < std::get<abc::PoolIndex>(b.reference);
    });
    for (std::size_t first = 0; first < uses_.size();) {
      Step();
      const auto slot = std::get<abc::PoolIndex>(uses_[first].reference);
      auto end = first + 1;
      while (end < uses_.size() && std::get<abc::PoolIndex>(uses_[end].reference) == slot) { Step(); ++end; }
      const auto resolved = abc::ResolvePoolReference(file_, header_, index_, method_, slot, abc::PoolEntityKind::kString);
      const auto* target = std::get_if<abc::PoolReference>(&resolved);
      if (!target) throw std::get<abc::MetadataError>(resolved);
      for (auto i = first; i < end; ++i) { Step(); uses_[i].reference = target->offset; }
      first = end;
    }
    std::sort(uses_.begin(), uses_.end(), [&](const auto& a, const auto& b) {
      Step();
      const auto left = std::get<abc::EntityOffset>(a.reference);
      const auto right = std::get<abc::EntityOffset>(b.reference);
      return left != right ? left < right : a.use < b.use;
    });
    std::size_t names = 0;
    std::size_t texts = needs_number_type ? 1 : 0;
    for (std::size_t i = 0; i < uses_.size(); ++i) {
      Step();
      if (i != 0 && uses_[i - 1].reference == uses_[i].reference &&
          (uses_[i - 1].use == TextUse::kMember) == (uses_[i].use == TextUse::kMember)) continue;
      if (uses_[i].use == TextUse::kMember) ++names;
      else ++texts;
    }
    Reserve(result_.names, names + indexed_names);
    constexpr auto kMaxTextId = std::numeric_limits<std::uint32_t>::max();
    if (output_texts.size() > kMaxTextId || texts > kMaxTextId - output_texts.size())
      throw Error::kResourceLimit;
    const auto text_size = output_texts.size() + texts;
    if (!late || text_size > output_texts.capacity()) {
      Reserve(output_texts, text_size);
      if (late) Step(output_texts.size());  // Existing arena entries may move.
    }
    for (std::size_t first = 0; first < uses_.size();) {
      Step();
      const auto entity = std::get<abc::EntityOffset>(uses_[first].reference);
      auto read = abc::ReadStringEntity(file_, header_, entity, {bytes_});
      auto* text = std::get_if<std::u16string>(&read);
      if (!text) throw std::get<abc::MetadataError>(read);
      Step(text->size());
      // Keep the read payload admitted while copies for both name/literal
      // namespaces coexist. The input reader separately bounds MUTF-8 scratch.
      Admit(text->capacity(), sizeof(char16_t)); Admit(1, sizeof(char16_t));
      std::optional<NameId> name;
      std::optional<TextId> literal;
      std::shared_ptr<const std::u16string> guard_spelling;
      auto end = first;
      while (end < uses_.size() && std::get<abc::EntityOffset>(uses_[end].reference) == entity) {
        Step();
        const auto& use = uses_[end++];
        if (use.use == TextUse::kMember) {
          if (!name) {
            if (IsElementName(*text)) throw Error::kElementName;
            name = NameId{static_cast<std::uint32_t>(result_.names.size())};
            Copy(*text, result_.names);
          }
          operations[use.operation.value] = *name;
        } else {
          if (!literal) {
            literal = TextId{static_cast<std::uint32_t>(output_texts.size())};
            Copy(*text, output_texts);
          }
          if (use.use == TextUse::kNamedGuard) {
            constexpr auto kSharedOverhead = 2 * sizeof(void*) + alignof(std::max_align_t);
            if (!guard_spelling) {
              Step(text->size());
              if (!IsSourceIdentifier(std::u16string_view{*text})) throw Error::kGuardName;
              Admit(1, sizeof(std::u16string) + kSharedOverhead);
              Admit(text->size() + 1, sizeof(char16_t));
              Step(text->size()); // One immutable copy per resolved entity.
              guard_spelling = std::make_shared<const std::u16string>(*text);
              Admit(guard_spelling->capacity() - text->size(), sizeof(char16_t));
            }
            const auto& operation = graph_.ops[use.operation.value].operation;
            const auto* guard = std::get_if<analysis::ValueGuard>(&operation);
            const auto slot = guard ? *guard->name : *std::get<analysis::ValueThrow>(operation).tdz_name;
            Admit(1, sizeof(NamedTdzConstant) + kSharedOverhead);
            operations[use.operation.value] = std::make_shared<const NamedTdzConstant>(
                NamedTdzConstant{slot, *literal, guard_spelling});
          } else operations[use.operation.value] = *literal;
        }
      }
      first = end;
    }
  }
  void Step(std::uint64_t count = 1) {
    if (count > work_) throw Error::kWorkLimit;
    work_ -= count;
  }
  void Admit(std::size_t count, std::size_t width) {
    if (count > bytes_ / width) throw Error::kResourceLimit;
    bytes_ -= count * width;
  }
  template <class T> void Reserve(std::vector<T>& array, std::size_t count) {
    Admit(count, sizeof(T)); array.reserve(count); Admit(array.capacity() - count, sizeof(T));
  }
  void Copy(std::u16string_view text, std::vector<std::u16string>& output) {
    Step(text.size());
    Admit(text.size(), sizeof(char16_t)); Admit(1, sizeof(char16_t));
    auto& owned = output.emplace_back(text);
    Admit(owned.capacity() - text.size(), sizeof(char16_t));
  }
  const corpus::AbcFile& file_;
  const abc::Header& header_;
  const abc::MetadataIndex& index_;
  abc::EntityOffset method_;
  const analysis::ValueProgram& graph_;
  analysis::SemanticBudget budget_;
  std::size_t bytes_;
  std::uint64_t work_;
  TreeConstants result_;
  std::vector<ConstantUse> uses_;
  std::span<const SignatureConstant> signature_;
  std::span<const analysis::OpId> named_guards_;
};
}  // namespace
TreeConstantResult ResolveTreeConstants(const corpus::AbcFile& file,
    const abc::Header& header, const abc::MetadataIndex& index,
    abc::EntityOffset method, const analysis::ValueProgram& graph,
    analysis::SemanticBudget budget, std::span<const SignatureConstant> signature,
    std::span<const analysis::OpId> named_guards,
    const ObjectDescriptorPlan* object_descriptors) {
  try { return ConstantResolver(file, header, index, method, graph, budget, signature, named_guards).Resolve(object_descriptors);
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
std::variant<NamedTdzConstantCost, TreeConstantError, abc::MetadataError> ResolveNamedTdzConstants(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::EntityOffset method,
    const analysis::ValueProgram& graph, std::span<const analysis::OpId> guards,
    std::span<ExpressionConstant> operations, std::vector<std::u16string>& texts,
    analysis::SemanticBudget budget) {
  if (guards.empty()) return NamedTdzConstantCost{};
  try { return ConstantResolver(file, header, index, method, graph, budget, {}, guards).ResolveNamed(operations, texts);
  } catch (Error error) { return error;
  } catch (abc::MetadataError error) { return error;
  } catch (const std::bad_alloc&) { return Error::kResourceLimit;
  } catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace abcd::source
