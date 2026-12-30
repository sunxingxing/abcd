// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "function_context.h"
#include "abcd/analysis/derived_constructor.h"
#include "abcd/analysis/lexical.h"
#include "abcd/analysis/ordinary_call.h"

#include <algorithm>

namespace abcd::source {
namespace {
using namespace analysis;
using abc::Opcode;

// Symbolically execute the two activation records. A new lexical frame is
// private until it escapes; the only permitted consumer is the local arrow.
// All non-transport effects must have a corresponding native super event.
enum class Kind { kUnknown, kConstructor, kReceiver, kArrow, kLiteral, kParameter, kResult };
struct Value {
  Kind kind = Kind::kUnknown;
  std::uint32_t ordinal = 0;
  const abc::DecodedInstruction* literal = nullptr;
};
struct Invocation {
  const FunctionCreationSite& site;
  std::vector<Value> cells;
  std::vector<Value> arguments;
  std::optional<abc::DecodedInstruction> uninitialized, initialized;
  bool published = false;
  abc::CodeOffset invoked{};

  bool Run(const abc::MethodBody& body, const abc::FrameLayout& frame,
           const abc::MethodBody* child, const abc::FrameLayout& child_frame) {
    std::vector<Value> slots(frame.registers);
    if (child) {
      if (!frame.function || !frame.this_value) return false;
      slots[frame.function->value] = {Kind::kConstructor};
      slots[frame.this_value->value] = {Kind::kReceiver};
      // Keep the entry identity even if a local later reuses its register.
      for (std::uint32_t i = 0; i < frame.parameters; ++i)
        slots[frame.first_parameter.value + i] = {Kind::kParameter, i};
    }
    Value acc;
    bool called = false;
    for (const auto& instruction : body.instructions) {
      const auto& d = instruction.decoded;
      if (d.opcode == Opcode::kNOP) continue;
      if (d.opcode == Opcode::kRETURN || d.opcode == Opcode::kRETURNUNDEFINED) {
        if (!called || !published) return false;
        if (!child) return true; // The arrow's return value is discarded.
        return initialized && d.opcode == Opcode::kRETURN && acc.kind == Kind::kResult;
      }
      if (child && instruction.offset == site.pc) {
        const auto creation = LiftFunctionCreation(d);
        const auto* actual = std::get_if<FunctionCreation>(&creation);
        if (called || !actual || *actual != site.creation || cells.empty()) return false;
        acc = {Kind::kArrow};
        continue;
      }
      const auto invocation = LiftOrdinaryCall(d, frame.registers);
      if (const auto* invoke = std::get_if<OrdinaryCall>(&invocation)) {
        if (!child || called || invoke->Count() || !std::holds_alternative<Accumulator>(invoke->callee) ||
            acc.kind != Kind::kArrow || !Run(*child, child_frame, nullptr, child_frame))
          return false;
        invoked = instruction.offset;
        called = true;
        acc = {};
        continue;
      }
      const auto scalar = LiftScalarInstruction(d, frame.registers);
      if (const auto* assign = std::get_if<ScalarAssignment>(&scalar)) {
        const auto* value = std::get_if<ScalarValue>(&assign->expression);
        if (!value || assign->completion != CompletionEffect::kNormal) return false;
        Value source;
        if (std::holds_alternative<Accumulator>(*value)) source = acc;
        else if (const auto* reg = std::get_if<abc::RegisterId>(value)) source = slots[reg->value];
        else if (!std::holds_alternative<EmptyArray>(*value) &&
                 std::holds_alternative<Accumulator>(assign->destination)) source = {Kind::kLiteral, 0, &d};
        else return false;
        if (const auto* reg = std::get_if<abc::RegisterId>(&assign->destination)) slots[reg->value] = source;
        else acc = source;
        continue;
      }
      const auto lex = LiftLexicalInstruction(d, frame.registers);
      if (const auto* push = std::get_if<PushEnvironment>(&lex)) {
        if (!child || !cells.empty() || !push->slots) return false;
        cells.resize(push->slots);
        acc = {};
        continue;
      }
      if (const auto* load = std::get_if<LexicalLoad>(&lex)) {
        if (load->address.depth.value || load->address.slot.value >= cells.size()) return false;
        acc = cells[load->address.slot.value];
        if (acc.kind == Kind::kUnknown) return false;
        continue;
      }
      if (const auto* store = std::get_if<LexicalStore>(&lex)) {
        if (store->address.depth.value || store->address.slot.value >= cells.size() ||
            !std::holds_alternative<Accumulator>(store->value)) return false;
        auto& cell = cells[store->address.slot.value];
        if (child) {
          if (called || cell.kind != Kind::kUnknown ||
              (acc.kind != Kind::kConstructor && acc.kind != Kind::kReceiver && acc.kind != Kind::kParameter)) return false;
        } else {
          if (!uninitialized || published || cell.kind != Kind::kReceiver || acc.kind != Kind::kResult)
            return false;
          published = true;
        }
        cell = acc;
        continue;
      }
      const auto super = LiftSuperInstruction(d, frame.registers);
      if (const auto* range = std::get_if<SuperRange>(&super)) {
        if (child || called || range->callee != SuperCalleeSource::kAccumulator ||
            acc.kind != Kind::kConstructor) return false;
        for (std::uint32_t j = 0; j < range->count; ++j) {
          const auto argument = slots[range->first.value + j];
          if (argument.kind != Kind::kLiteral && argument.kind != Kind::kParameter) return false;
          arguments.push_back(argument);
        }
        called = true;
        acc = {Kind::kResult};
        continue;
      }
      if (const auto* check = std::get_if<SuperCheck>(&super)) {
        if (!called) return false;
        if (child && check->kind == SuperCheckKind::kRequireInitialized && acc.kind == Kind::kResult)
          initialized = d;
        else if (!child && check->kind == SuperCheckKind::kRequireUninitialized &&
                 acc.kind == Kind::kReceiver && !published) uninitialized = d;
        else return false;
        continue;
      }
      return false;
    }
    return false;
  }
};

// Lower the verified call into the normal direct-super IR. Its scratch frame
// is private to this occurrence. The file's method, call flags and signature
// stay unchanged. Scalar literal loads have no region-relative operands.
struct WorkingBody {
  abc::MethodBody body;
  abc::ProfileId profile;
  std::uint32_t pc = 0;
  void Put(const abc::DecodedInstruction& d) {
    body.instructions.push_back({{pc}, d, {}});
    pc += d.size;
  }
  bool Emit(Opcode opcode, std::initializer_list<std::uint8_t> operands) {
    std::array<std::uint8_t, 8> bytes{};
    const auto code = static_cast<std::uint16_t>(opcode);
    std::size_t n = 0;
    bytes[n++] = static_cast<std::uint8_t>(code);
    if (code > UINT8_MAX) bytes[n++] = static_cast<std::uint8_t>(code >> 8);
    for (auto operand : operands) bytes[n++] = operand;
    const auto decoded = abc::DecodeInstruction(std::span(bytes).first(n), profile);
    const auto* d = std::get_if<abc::DecodedInstruction>(&decoded);
    if (!d || d->opcode != opcode || d->size != n) return false;
    Put(*d);
    return true;
  }
  bool Move(std::uint16_t to, std::uint16_t from) {
    return Emit(Opcode::kMOV_V16_V16, {static_cast<std::uint8_t>(to), static_cast<std::uint8_t>(to >> 8),
        static_cast<std::uint8_t>(from), static_cast<std::uint8_t>(from >> 8)});
  }
  bool Lower(const Invocation& call, const abc::FrameLayout& frame) {
    const auto receiver = frame.this_value->value;
    const auto count = static_cast<std::uint16_t>(call.arguments.size());
    // Stage high registers through a low slot, preserving argument zero
    // by filling the range from the end.
    for (std::uint32_t i = count; i > 0; --i) {
      const auto& argument = call.arguments[i - 1];
      if (argument.kind == Kind::kParameter) {
        // Resizing the private scratch range shifts every incoming slot.
        if (argument.ordinal >= frame.parameters ||
            !Move(i - 1, frame.first_parameter.value + argument.ordinal)) return false;
        continue;
      }
      Put(*argument.literal);
      if (!Emit(Opcode::kSTA_V8, {0}) || (i > 1 && !Move(i - 1, 0))) return false;
    }
    if (!Emit(Opcode::kWIDE_SUPERCALLTHISRANGE_PREF_IMM16_V8,
              {static_cast<std::uint8_t>(count), static_cast<std::uint8_t>(count >> 8), 0}) ||
        !Emit(Opcode::kSTA_V8, {0}) || !Move(1, receiver) || !Emit(Opcode::kLDA_V8, {1})) return false;
    Put(*call.uninitialized);
    if (!Move(receiver, 0) || !Emit(Opcode::kLDA_V8, {0})) return false;
    Put(*call.initialized);
    return Emit(Opcode::kRETURN, {});
  }
};
}  // namespace

void FunctionContext::ProjectLocalSuper(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup,
    const analysis::FunctionCreationSites& sites) {
  if (local_super_ || !ConstructorSite() || ClassContext()->InstanceInitializer() ||
      Callable() != CallableKind::kDerivedConstructor || ModuleDomain() != analysis::ModuleDomain::kOrdinary ||
      !Frame().function || !Frame().this_value || Frame().parameters != Length()) return;
  const auto creators = sites.FromCreator(Target());
  if (creators.size() != 1) return;
  const auto* site = sites.At(creators.front());
  if (!site || site->creator != Target() || site->creation.kind != CreationKind::kFunction ||
      site->creation.home_object != HomeObjectInput::kCurrentFunction ||
      site->resolved.attributes.kind != abc::FunctionKind::kArrow ||
      site->resolved.attributes.sendable || site->creation.length.value ||
      lookup.Find(site->target) != site->resolved.position) return;
  const auto resolved = abc::ResolveMethodTarget(file, header, index, lookup, Target(), site->creation.method);
  const auto* actual = std::get_if<abc::MethodTarget>(&resolved);
  if (!actual || actual->position != site->resolved.position || actual->attributes.sendable ||
      actual->attributes.kind != abc::FunctionKind::kArrow || lookup.Find(Target()) != Position()) return;
  const auto& parent = index.methods[Position().value];
  const auto& child = index.methods[site->resolved.position.value];
  if (!parent.code || !child.code || parent.owner_offset != child.owner_offset) return;
  const auto layout = [&](const abc::MethodInfo& method, std::uint32_t locals) -> std::optional<abc::FrameLayout> {
    const auto call = abc::ReadCallType(file, header, index, method.annotations);
    const auto* type = std::get_if<abc::CallType>(&call);
    if (!type) return {};
    auto result = abc::BuildFrameLayout(locals, method.code->arguments, abc::DecodeCallFlags(type->value));
    if (const auto* frame = std::get_if<abc::FrameLayout>(&result)) return *frame;
    return {};
  };
  const auto child_frame = layout(child, child.code->registers);
  if (!child_frame || child_frame->parameters) return;
  auto outer = abc::BorrowMethodBody(file, header.profile, *parent.code);
  auto inner = abc::BorrowMethodBody(file, header.profile, *child.code);
  using Body = std::shared_ptr<const abc::MethodBody>;
  const auto* creator = std::get_if<Body>(&outer);
  const auto* arrow = std::get_if<Body>(&inner);
  if (!creator || !arrow || !(*arrow)->tries.empty()) return;
  // The parent's only possible protected operation after a successful
  // invocation is the redundant initialized check. Never absorb a handler
  // covering the actual call, even if it looks like a rethrow.
  Invocation call{*site};
  if (!call.Run(**creator, Frame(), arrow->get(), *child_frame)) return;
  for (const auto& region : (*creator)->tries)
    if (region.offset <= call.invoked) return;
  const auto frame = layout(parent, std::max<std::uint32_t>(2, call.arguments.size()));
  if (!frame || !frame->this_value || frame->registers > UINT16_MAX) return;
  WorkingBody lowered{{}, header.profile};
  if (!lowered.Lower(call, *frame)) return;
  local_super_ = std::make_shared<LocalSuper>(LocalSuper{*frame, std::move(lowered.body)});
}
}  // namespace abcd::source
