// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "patch_module.h"

#include <deque>
#include <map>
#include <set>
#include <sstream>

#include "abcd/abc/call_type.h"
#include "abcd/abc/method_target.h"
#include "abcd/abc/string_entity.h"
#include "abcd/analysis/semantic_ir.h"
#include "abcd/source/scalar_expression.h"
#include "runtime_name.h"

namespace abcd::source {
namespace {
using namespace analysis;
struct UnsupportedPatch {};
void Check(bool ok) {
  if (!ok) throw UnsupportedPatch{};
}
template<class T, class... Ts>
T Take(std::variant<Ts...> value) {
  auto* result = std::get_if<T>(&value);
  if (!result) throw UnsupportedPatch{};
  return std::move(*result);
}

struct PatchSlot {
  std::uint16_t index;
  auto operator<=>(const PatchSlot&) const = default;
};
std::string Binding(PatchSlot slot) { return "patchSlot" + std::to_string(slot.index); }

// A closed, straight-line patch fragment. The original entry's activation
// cannot be reconstructed from a delta. Retain only values whose definitions
// and reads can be related without assuming a base-module lexical layout.
class PatchFragment {
 public:
  explicit PatchFragment(const RecordContext& context) : context_(context) {}

  PrintedSource Build() {
    const auto exports = Take<ModuleExports>(
        BuildModuleExports(context_.file, context_.header, *context_.module));
    published_.resize(exports.slot_count());
    const abc::MethodInfo* init = nullptr;
    const abc::MethodInfo* install = nullptr;
    for (const auto& method : context_.methods) {
      Check(method.owner_offset == context_.record.offset && method.code.has_value());
      if (method.name == "patch_main_0") {
        Check(!init);
        init = &method;
      } else if (method.name == "patch_main_1") {
        Check(!install);
        install = &method;
      }
    }
    const auto entry = context_.Entry();
    if (entry) {
      Check(!init && !install);
      Emit(context_.index.methods[entry->value], true);
      Check(!slots_.empty());
    } else {
      Check(init && install && !context_.HasEntry());
      Emit(*init, true);
      Emit(*install, true);
    }
    Check(!functions_.empty() && seen_.size() == context_.methods.size());
    std::string text = "/* INCOMPLETE: patch fragment. Base module and runtime installation are unavailable. */\n";
    for (auto slot : slots_) {
      if (!initialized_.contains(slot))
        text += "// INCOMPLETE: " + Binding(slot) + " requires external patch storage.\n";
    }
    for (auto slot : lexical_reads_) {
      if (!lexical_stores_.contains(slot))
        text += "// INCOMPLETE: baseCell" + std::to_string(slot) + " requires the original lexical environment.\n";
    }
    text += output_;
    std::size_t row = 0;
    for (const auto& item : context_.module->local_exports) {
      const auto& alias = exports.Aliases()[row++];
      const auto slot = alias.slot.value;
      const auto local = Name(item.local);
      Check(IsSourceIdentifier(alias.exported));
      const std::string exported(alias.exported.begin(), alias.exported.end());
      const auto found = functions_.find(local);
      if (entry && published_[slot]) Check(found != functions_.end() && found->second == *published_[slot]);
      if (found == functions_.end() || (entry && !published_[slot])) {
        text += "// INCOMPLETE: export " + exported + " requires the base module.\n";
      } else {
        text += "export { " + found->second + " as " + exported + " };\n";
      }
    }
    PrintedSource result;
    result.incomplete = true;
    result.text = SourceText(std::move(text));
    return result;
  }

 private:
  std::string Name(abc::EntityOffset entity) const {
    auto name = Take<std::u16string>(abc::ReadStringEntity(context_.file, context_.header, entity));
    Check(IsSourceIdentifier(name));
    return {name.begin(), name.end()};
  }

  void Emit(const abc::MethodInfo& method, bool entry, std::uint32_t length = 0) {
    const auto& file = context_.file;
    const auto& header = context_.header;
    const auto& index = context_.index;
    Check(seen_.insert(method.offset).second && method.code && method.owner_offset == context_.record.offset);
    const auto call = Take<abc::CallType>(abc::ReadCallType(file, header, index, method.annotations));
    const auto frame = Take<abc::FrameLayout>(abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(call.value)));
    Check(frame.parameters == length);
    const auto body = Take<abc::MethodBody>(abc::DecodeMethodBody(file, header.profile, *method.code));
    Check(body.tries.empty() && body.handlers.empty());
    std::deque<std::string> names;
    // Unassigned slots have no spelling. WriteScalarExpression refuses
    // reads of such values, including hidden ABI slots copied in a prologue.
    std::vector<std::string_view> registers(frame.registers);
    const std::string indent = entry ? "" : "  ";
    if (!entry) {
      const auto runtime = RuntimeName(method);
      Check(runtime && IsSourceIdentifier(*runtime));
      const auto id = "replacement" + std::to_string(functions_.size());
      Check(functions_.emplace(std::string(*runtime), id).second);
      output_ += "const " + id + " = function(";
      for (std::uint32_t i = 0; i < length; ++i) {
        auto& name = names.emplace_back("arg" + std::to_string(i));
        registers[frame.first_parameter.value + i] = name;
        if (i) output_ += ", ";
        output_ += name;
      }
      output_ += ") {\n";
    }
    std::string_view accumulator;
    const auto snapshot = [&](std::string_view expression) -> std::string_view {
      auto& name = names.emplace_back("value" + std::to_string(next_value_++));
      output_ += indent + "const " + name + " = ";
      output_ += expression;
      output_ += ";\n";
      return name;
    };
    const auto value = [&](const ScalarSlot& slot) -> std::string_view& {
      if (const auto* reg = std::get_if<abc::RegisterId>(&slot)) return registers.at(reg->value);
      return accumulator;
    };
    const auto render = [&](const ScalarExpression& expression) {
      std::ostringstream stream;
      ScalarNames scope{};
      scope.accumulator = accumulator;
      scope.registers = registers;
      Check(std::holds_alternative<std::size_t>(WriteScalarExpression(expression, scope, stream)));
      return std::move(stream).str();
    };
    bool returned = false;
    bool installation = false;
    std::optional<std::string> replacement;
    std::set<std::string_view> guarded_reads;
    for (const auto& instruction : body.instructions) {
      Check(!returned);
      const auto& decoded = instruction.decoded;
      const bool load = decoded.opcode == abc::Opcode::kWIDE_LDPATCHVAR_PREF_IMM16;
      if (load || decoded.opcode == abc::Opcode::kWIDE_STPATCHVAR_PREF_IMM16) {
        Check(decoded.operand_count == 1 && decoded.operands[0].raw_bits <= UINT16_MAX);
        const PatchSlot slot{static_cast<std::uint16_t>(decoded.operands[0].raw_bits)};
        slots_.insert(slot);
        if (load) {
          accumulator = snapshot(Binding(slot));
          guarded_reads.insert(accumulator);
        } else {
          Check(!accumulator.empty());
          const bool declare = entry && initialized_.insert(slot).second;
          output_ += indent + (declare ? "let " : "") + Binding(slot) + " = " + std::string(accumulator) + ";\n";
        }
        installation = false;
        continue;
      }
      const auto lifted = Take<SemanticInstruction>(
          LiftSemanticInstruction(instruction, header.profile, frame.registers, &frame));
      const auto& op = lifted.operation;
      if (std::holds_alternative<NoOperation>(op)) continue;
      if (const auto* push = std::get_if<PushEnvironment>(&op)) {
        // Only one persistent entry activation is representable here. A new
        // environment after a function creation changes its captured owner.
        Check(entry && !lexical_size_ && functions_.empty() && lexical_reads_.empty());
        lexical_size_ = push->slots;
        installation = false;
        accumulator = {};
        continue;
      }
      if (const auto* creation = std::get_if<FunctionCreation>(&op)) {
        Check(entry && creation->kind == CreationKind::kFunction);
        replacement.reset();
        auto target = abc::ResolveMethodTarget(file, header, index, context_.lookup, method.offset, creation->method);
        if (const auto* error = std::get_if<abc::MethodTargetError>(&target);
            error && *error == abc::MethodTargetError::kTargetMissing) {
          output_ += "// INCOMPLETE: function target in base module is absent.\n";
        } else {
          const auto resolved = Take<abc::MethodTarget>(target);
          Check(!resolved.attributes.sendable && (resolved.attributes.kind == abc::FunctionKind::kNone ||
              resolved.attributes.kind == abc::FunctionKind::kBaseConstructor));
          const auto& child = index.methods[resolved.position.value];
          Emit(child, false, creation->length.value);
          replacement = functions_.at(std::string(*RuntimeName(child)));
        }
        accumulator = {};
        installation = true;
        continue;
      }
      if (const auto* publish = std::get_if<ModuleStore>(&op)) {
        Check(entry && installation && publish->slot.value < published_.size());
        published_[publish->slot.value] = replacement;
        installation = false;
        continue;
      }
      installation = false;
      if (const auto* read = std::get_if<LexicalLoad>(&op)) {
        const auto slot = read->address.slot.value;
        Check(!read->address.depth.value && (!lexical_size_ || slot < *lexical_size_));
        lexical_reads_.insert(slot);
        accumulator = snapshot("baseCell" + std::to_string(slot));
        guarded_reads.insert(accumulator);
      } else if (const auto* store = std::get_if<LexicalStore>(&op)) {
        const auto slot = store->address.slot.value;
        const auto source = value(store->value);
        Check(!source.empty() && !store->address.depth.value && lexical_size_ && slot < *lexical_size_);
        const bool declare = entry && lexical_stores_.insert(slot).second;
        if (!declare) Check(lexical_stores_.contains(slot));
        output_ += indent + (declare ? "let " : "") + "baseCell" + std::to_string(slot) +
            " = " + std::string(source) + ";\n";
      } else if (const auto* move = std::get_if<ScalarAssignment>(&op)) {
        auto& destination = value(move->destination);
        if (const auto* scalar = std::get_if<ScalarValue>(&move->expression)) {
          if (const auto* reg = std::get_if<abc::RegisterId>(scalar)) {
            destination = registers.at(reg->value);
            continue;
          }
          if (std::holds_alternative<Accumulator>(*scalar)) {
            destination = accumulator;
            continue;
          }
        }
        destination = snapshot(render(move->expression));
      } else if (const auto* guard = std::get_if<HoleGuard>(&op)) {
        Check(guarded_reads.contains(value(guard->value)) && std::holds_alternative<HoleNameSlot>(guard->name));
        output_ += indent + "// INCOMPLETE: initialization check depends on runtime storage.\n";
      } else if (const auto* ret = std::get_if<ReturnOperation>(&op)) {
        if (entry) {
          const auto* special = std::get_if<SpecialValue>(&ret->value);
          Check(special && *special == SpecialValue::kUndefined);
        } else {
          output_ += indent + "return " + render(ret->value) + ";\n";
        }
        returned = true;
      } else throw UnsupportedPatch{};
    }
    Check(returned);
    if (!entry) output_ += "};\n";
  }

  const RecordContext& context_;
  std::vector<std::optional<std::string>> published_;
  std::set<abc::EntityOffset> seen_;
  std::set<PatchSlot> slots_, initialized_;
  std::optional<std::uint16_t> lexical_size_;
  std::set<std::uint16_t> lexical_reads_, lexical_stores_;
  std::map<std::string, std::string> functions_;
  std::size_t next_value_ = 0;
  std::string output_;
};
}  // namespace

std::optional<PrintedSource> RecoverPatchModule(const RecordContext& context, const RouteInputIdentity& identity) {
  if (!context.module || !context.attributes || context.attributes->common_js.value_or(false) ||
      context.attributes->shared.value_or(false) || context.attributes->top_level_await.value_or(false) ||
      !context.module->requests.empty() || !context.module->imports.empty() ||
      !context.module->namespace_imports.empty() || !context.module->indirect_exports.empty() ||
      !context.module->star_exports.empty() || context.attributes->json_content ||
      !SupportsRecordProgramProfile(context.header.profile) || identity.profile != context.header.profile ||
      identity.contract != kSourceContract) return {};
  try {
    if (context.file.Size() != context.header.file_size || context.file.CheckReadConsistency()) return {};
    auto result = PatchFragment(context).Build();
    if (!context.file.CheckReadConsistency()) return result;
  } catch (UnsupportedPatch) {}
  return {};
}
}  // namespace abcd::source
