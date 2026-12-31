// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "instance_initialization.h"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

#include "abcd/abc/control_transfer.h"
#include "abcd/analysis/detail/register_identities.h"
#include "abcd/analysis/detail/register_transport.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/environment_flow.h"
#include "abcd/source/source_tree.h"
#include "../analysis/capture_flow.h"
#include "../analysis/register_value_rule.h"
#include "flow_cycles.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
using Error = InstanceInitializationError;
bool LexicalLoad(const abc::DecodedInstruction& instruction, std::uint64_t& depth, std::uint64_t& slot) {
  switch (instruction.opcode) {
    case abc::Opcode::kLDLEXVAR_IMM4_IMM4:
    case abc::Opcode::kLDLEXVAR_IMM8_IMM8:
    case abc::Opcode::kWIDE_LDLEXVAR_PREF_IMM16_IMM16:
      if (instruction.operand_count != 2) return false;
      depth = instruction.operands[0].raw_bits; slot = instruction.operands[1].raw_bits;
      return true;
    default: return false;
  }
}
bool SuperCall(abc::Opcode opcode) {
  return opcode == abc::Opcode::kSUPERCALLTHISRANGE_IMM8_IMM8_V8 || opcode == abc::Opcode::kWIDE_SUPERCALLTHISRANGE_PREF_IMM16_V8 ||
      opcode == abc::Opcode::kSUPERCALLSPREAD_IMM8_V8 || opcode == abc::Opcode::kCALLRUNTIME_SUPERCALLFORWARDALLARGS_PREF_V8;
}
void Erase(abc::BodyInstruction& instruction) {
  const auto size = instruction.decoded.size;
  instruction.decoded = abc::DecodedInstruction{};
  instruction.decoded.opcode = abc::Opcode::kNOP; instruction.decoded.size = size;
}

using FieldError = PrivateFieldInitializationError;


template<class T> FieldError FieldFailure(const T& error) {
  if constexpr (requires { error.kind; }) return FieldFailure(error.kind);
  if constexpr (requires { T::kResourceLimit; })
    if (error == T::kResourceLimit) return FieldError::kResourceLimit;
  if constexpr (requires { T::kWorkLimit; })
    if (error == T::kWorkLimit) return FieldError::kWorkLimit;
  return FieldError::kInput;
}

const analysis::DefinePrivateProperty* PrivateDefinition(const analysis::SemanticOperation& operation) {
  const auto* name = std::get_if<analysis::PrivateNameOperation>(&operation);
  return name ? std::get_if<analysis::DefinePrivateProperty>(name) : nullptr;
}

std::optional<PrivateFieldLiteral> FieldLiteral(const analysis::SemanticOperation& operation) {
  using namespace analysis;
  if (const auto* load = std::get_if<StringLoad>(&operation); load && load->kind == PoolTextKind::kString)
    return PrivateFieldString{load->value, {}};
  const auto* assignment = std::get_if<ScalarAssignment>(&operation);
  const auto* scalar = assignment ? std::get_if<ScalarValue>(&assignment->expression) : nullptr;
  if (!scalar || assignment->completion != CompletionEffect::kNormal) return {};
  if (const auto* special = std::get_if<SpecialValue>(scalar)) return *special;
  if (const auto* integer = std::get_if<analysis::IntegerLiteral>(scalar)) return *integer;
  if (const auto* number = std::get_if<Float64Bits>(scalar); number && detail::FloatNumberKinds(*number).IsNumber())
    return *number;
  return {};
}

bool SameFieldLiteral(const PrivateFieldLiteral& a, const PrivateFieldLiteral& b) {
  return std::visit([&](const auto& x) {
    const auto* y = std::get_if<std::decay_t<decltype(x)>>(&b);
    if (!y) return false;
    if constexpr (std::is_same_v<std::decay_t<decltype(x)>, analysis::SpecialValue>) return x == *y;
    else return x.value == y->value;
  }, a);
}

// The pre-invocation accumulator can survive NOPs, moves, and jumps after
// projection. A catch receives the pending exception, so only successful
// transfers can expose this result. Walk the decoded targets without making
// a CFG copy, once across all calls. A definite write needs no traversal.
std::optional<Error> CheckInitializerResultUses(const abc::MethodBody& body,
    std::span<const std::size_t> calls) {
  using Transfer = abc::ControlTransfer;
  const auto& code = body.instructions;
  const auto kill = [](const abc::DecodedInstruction& insn) {
    const auto control = abc::GetControlTransfer(insn.opcode);
    return insn.accumulator_write || control == Transfer::kReturn || control == Transfer::kThrow;
  };
  std::vector<std::uint8_t> seen;
  std::vector<std::size_t> pending;
  const auto add = [&](std::size_t index) {
    if (index >= code.size()) throw Error::kReentry;
    const auto& insn = code[index].decoded;
    if (insn.accumulator_read) throw Error::kAccumulator;
    if (kill(insn)) return;
    if (seen.empty()) {
      seen.resize(code.size());
      pending.reserve(code.size());
    }
    if (seen[index]) return;
    seen[index] = 1;
    pending.push_back(index);
  };
  try {
    for (const auto call : calls) {
      add(call + 1);
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto index = pending[i];
      const auto& instruction = code[index];
      const auto control = abc::GetControlTransfer(instruction.decoded.opcode);
      if (!control || control == Transfer::kSuspend) return Error::kAccumulator;
      if (control == Transfer::kJump || control == Transfer::kBranch) {
        if (!instruction.branch_target) return Error::kReentry;
        const auto target = std::ranges::lower_bound(code, *instruction.branch_target,
            [&](auto a, auto b) { return a < b; }, &abc::BodyInstruction::offset);
        if (target == code.end() || target->offset != *instruction.branch_target) return Error::kReentry;
        add(static_cast<std::size_t>(target - code.begin()));
      }
      if (control != Transfer::kJump) add(index + 1);
    }
    return {};
  } catch (Error error) { return error; }
    catch (TreeStructureError error) {
      return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
    } catch (const std::bad_alloc&) { return Error::kResourceLimit; }
      catch (const std::length_error&) { return Error::kResourceLimit; }
}
}  // namespace
std::variant<PrivateFieldInitialization, PrivateFieldInitializationError>
ProvePrivateFieldInitialization(const abc::MethodBody& body, abc::ProfileId profile,
    const abc::FrameLayout& frame, const analysis::PrivateNameWindow& names,
    analysis::CapturedDepth depth) {
  using namespace analysis;
  if (!frame.this_value || (!names.fields && !names.instance_brand)) return FieldError::kInput;
  try {
    auto built = BuildExceptionFlow(body, profile, frame.registers, {}, &frame,
        {}, {}, PrivateNameUse::kObserve);
    const auto* flow = std::get_if<ExceptionFlow>(&built);
    if (!flow) {
      if (const auto* failure = std::get_if<SemanticFailure>(&built))
        if (const auto* reason = std::get_if<SsaError>(&failure->ssa_cause);
            reason && *reason == SsaError::kWorkLimit) return FieldError::kWorkLimit;
      return std::visit([](const auto& error) { return FieldFailure(error); }, built);
    }
    if (flow->nodes.empty()) return FieldError::kInput;
    auto environments = EnvironmentFrames::Build(*flow);
    const auto* frames = std::get_if<EnvironmentFrames>(&environments);
    if (!frames) return FieldFailure(std::get<EnvironmentFrameError>(environments));

    const auto renamed = ExceptionSsa::Build(*flow, frame.registers);
    const auto* ssa = std::get_if<ExceptionSsa>(&renamed);
    if (!ssa) return std::visit([](const auto& error) { return FieldFailure(error); }, renamed);
    const auto operation = [&](ExceptionNodeId site) -> const SemanticInstruction& {
      return flow->instructions[flow->nodes[site.value].instruction.value];
    };
    const auto lookup = std::bit_width(ssa->Values().size()) + 1;
    const auto identities = detail::IndexRegisterIdentities(*ssa, [&](const auto& add) {
      for (const auto& read : ssa->AllReads()) {
        const auto& node = flow->nodes[read.instruction.value];
        if (read.ordinal || node.phase != ExceptionPhase::kBefore ||
            !detail::RegisterTransport(operation({read.instruction.value}).operation)) continue;
        for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
          if (edge.kind != ExceptionArcKind::kNormal) continue;
          if (const auto write = ssa->Write(edge.target)) add(read.value, *write);
        }
      }
    });

    PrivateFieldInitialization result;
    result.sites.reserve(frames->Observations().size());
    const auto end = std::uint32_t{names.first.value} + names.fields;
    const std::uint32_t brand_count = names.instance_brand.has_value();
    if (names.instance_brand && (!names.methods || names.instance_brand->value != end + names.methods))
      return FieldError::kBinding;
    const auto is_brand = [&](const DefinePrivateProperty& field) {
      return names.instance_brand && names.instance_brand->value == field.lexical_slot;
    };
    const auto input_literal = [&](ExceptionNodeId phase) {
      const auto input = ssa->Reads(phase)[1].value;
      const auto root = identities.roots[input.value];
      const auto* def = root ? std::get_if<InstructionValue>(&ssa->Values()[root->value].origin) : nullptr;
      return def ? FieldLiteral(operation({def->instruction.value}).operation) : std::nullopt;
    };
    for (const auto& observed : frames->Observations()) {
      const auto& instruction = operation(observed.phase);
      const auto* field = PrivateDefinition(instruction.operation);
      if (!field) continue;
      if ((!is_brand(*field) && (field->lexical_slot < names.first.value || field->lexical_slot >= end)) ||
          observed.ancestor.depth != depth ||
          !std::holds_alternative<EnvironmentFrameEntry>(frames->Definition(observed.ancestor.frame)))
        return FieldError::kBinding;
      const auto operands = ssa->Reads(observed.phase);
      if (operands.size() != 2 || operands.front().ordinal != 0) return FieldError::kInput;
      const auto root = identities.roots[operands.front().value.value];
      if (!root) return FieldError::kReceiver;
      if (!detail::IsEntryRegister(ssa->Values()[root->value],*frame.this_value))
        return FieldError::kReceiver;
      if (is_brand(*field)) {
        const auto literal = input_literal(observed.phase);
        const auto* value = literal ? std::get_if<SpecialValue>(&*literal) : nullptr;
        if (!value || *value != SpecialValue::kUndefined) return FieldError::kBinding;
        result.brand_sites.push_back(instruction.pc);
        continue;
      }
      result.sites.push_back({instruction.pc, {{field->lexical_level}, {field->lexical_slot}}});
    }
    if (result.sites.empty() && !brand_count) return FieldError::kBinding;

    // Arrival prefixes refer to one shared field sequence. An exception bypasses
    // Commit and carries the incoming prefix. A loop or merge cannot repeat a
    // field or change the prefix at an already visited phase.
    std::vector<std::optional<std::uint32_t>> arrivals;
    std::vector<std::uint8_t> ordered;
    std::vector<ExceptionNodeId> pending;
    arrivals.resize(flow->nodes.size());
    ordered.resize(names.fields);
    pending.reserve(flow->nodes.size());
    result.order.reserve(std::min<std::size_t>(names.fields, result.sites.size()));
    arrivals.front() = 0;
    pending.push_back({0});
    std::optional<std::uint32_t> returned;
    bool closed = true;
    bool backward_edge = false;
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto site = pending[i];
      auto prefix = *arrivals[site.value];
      const auto& node = flow->nodes[site.value];
      const auto& instruction = operation(site);
      const auto& semantic = instruction.operation;
      if (node.phase == ExceptionPhase::kCatch) closed = false;
      if (node.phase == ExceptionPhase::kBefore && !PrivateDefinition(semantic)) {
        const auto& effects = instruction.effects;
        const bool inert = effects.normal == LanguageEffect::kNone && effects.before_throw == LanguageEffect::kNone &&
            effects.exceptional == ExceptionalCompletion::kImpossible;
        closed &= inert;
        if (prefix < brand_count && !inert) result.brand_before_effects = false;
      }
      if (node.phase == ExceptionPhase::kCommit) {
        if (const auto* field = PrivateDefinition(semantic)) {
          const LexicalSlot slot{field->lexical_slot};
          // The brand precedes instance fields on every successful path.
          // Count its Commit in arrivals, never in source field ordinals.
          if (prefix < brand_count) {
            if (!is_brand(*field)) return FieldError::kOrder;
          } else if (prefix - brand_count < result.order.size()) {
            if (result.order[prefix - brand_count] != slot) return FieldError::kOrder;
          } else {
            if (slot.value < names.first.value || slot.value >= end) return FieldError::kBinding;
            const auto ordinal = slot.value - names.first.value;
            if (ordered[ordinal]) return FieldError::kOrder;
            ordered[ordinal] = true;
            result.order.push_back(slot);
          }
          ++prefix;
        }
        if (std::holds_alternative<ReturnOperation>(semantic)) {
          if (returned && *returned != prefix) return FieldError::kOrder;
          returned = prefix;
        }
      }
      for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
        backward_edge |= edge.target <= site;
        auto& arrival = arrivals[edge.target.value];
        if (arrival) {
          if (*arrival != prefix) return FieldError::kOrder;
        } else {
          arrival = prefix;
          pending.push_back(edge.target);
        }
      }
    }
    if (returned != result.order.size() + brand_count) return FieldError::kOrder;
    if (!closed) return result;

    // The fragment must account for the whole initializer, not just the
    // values at the last writes. Only inert paths plus the field events may
    // disappear. A backward edge may be an acyclic compiler layout.
    if (backward_edge) {
      const auto cycles = AnalyzeFlowCycles(*flow);
      const auto* proven = std::get_if<FlowCycles>(&cycles);
      if (!proven || std::ranges::any_of(pending, [&](auto site) { return proven->cyclic[site.value] != 0; }))
        return result;
    }
    try {
      std::vector<std::optional<PrivateFieldLiteral>> literals;
      literals.resize(names.fields);
      for (const auto& observed : frames->Observations()) {
        const auto* field = PrivateDefinition(operation(observed.phase).operation);
        if (!field) continue;
        if (is_brand(*field)) continue;
        const auto literal = input_literal(observed.phase);
        auto& stored = literals[field->lexical_slot - names.first.value];
        if (!literal || (stored && !SameFieldLiteral(*stored, *literal))) return result;
        stored = *literal;
      }
      result.declarations.reserve(result.order.size());
      for (const auto slot : result.order) {
        const auto ordinal = static_cast<std::uint16_t>(slot.value - names.first.value);
        result.declarations.push_back({ordinal, *literals[ordinal]});
      }
    } catch (TreeStructureError) {
      result.declarations = {};
    } catch (const std::bad_alloc&) {
      result.declarations = {};
    } catch (const std::length_error&) {
      result.declarations = {};
    }
    return result;
  } catch (const TreeStructureError& error) { return FieldFailure(error); }
    catch (const std::bad_alloc&) { return FieldError::kResourceLimit; }
    catch (const std::length_error&) { return FieldError::kResourceLimit; }
}

std::variant<std::size_t, InstanceInitializationError> ProjectDerivedInstanceInitialization(
    abc::MethodBody& body, analysis::LexicalSlot slot) {
  auto& code = body.instructions;
  std::vector<std::size_t> calls;  // CALLINIT indices, each preceded by its load.
  std::size_t loads = 0;
  for (std::size_t s = 0; s < code.size(); ++s) {
    std::uint64_t depth = 0, index = 0;
    if (LexicalLoad(code[s].decoded, depth, index) && index == slot.value) ++loads;
    if (!SuperCall(code[s].decoded.opcode)) continue;
    // Track the super result through register moves up to the slot load;
    // allow one this-binding check. Any other instruction refuses.
    constexpr std::size_t kHeld = 16;
    std::vector<std::uint64_t> held;
    bool acc_result = true, checked = false;
    const auto holds = [&](std::uint64_t r) { return std::find(held.begin(), held.end(), r) != held.end(); };
    const auto set = [&](std::uint64_t r, bool value) {
      std::erase(held, r);
      if (value) held.push_back(r);
      return held.size() <= kHeld;
    };
    std::size_t at = s + 1;
    for (; at < code.size(); ++at) {
      const auto& d = code[at].decoded;
      if (LexicalLoad(d, depth, index)) break;
      bool ok = true;
      switch (d.opcode) {
        case abc::Opcode::kSTA_V8:
          ok = d.operand_count == 1 && set(d.operands[0].raw_bits, acc_result); break;
        case abc::Opcode::kLDA_V8:
          ok = d.operand_count == 1; acc_result = holds(d.operands[0].raw_bits); break;
        case abc::Opcode::kMOV_V4_V4: case abc::Opcode::kMOV_V8_V8: case abc::Opcode::kMOV_V16_V16:
          ok = d.operand_count == 2 && set(d.operands[0].raw_bits, holds(d.operands[1].raw_bits)); break;
        case abc::Opcode::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM8:
        case abc::Opcode::kTHROW_IFSUPERNOTCORRECTCALL_PREF_IMM16:
          ok = !checked && d.operand_count == 1 && d.operands[0].raw_bits == 1; checked = true; break;
        default: ok = false;
      }
      if (!ok) return Error::kCall;
    }
    if (at + 2 >= code.size() || !LexicalLoad(code[at].decoded, depth, index) || depth != 0 || index != slot.value)
      return Error::kLoad;
    const auto& call = code[at + 1].decoded;
    if (call.opcode != abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8 || call.operand_count != 2) return Error::kCall;
    if (call.operands[1].kind != abc::OperandKind::kRegister || !holds(call.operands[1].raw_bits)) return Error::kReceiver;
    calls.push_back(at + 1);
  }
  if (calls.empty() || loads != calls.size()) return calls.empty() ? Error::kLoad : Error::kDuplicate;
  // No control or exception edge may enter or split a window (super call
  // through CALLINIT): each window sorted by pc, each check binary-searched.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> windows;
  windows.reserve(calls.size());
  for (const auto call : calls) {
    std::size_t s = call;
    while (!SuperCall(code[s].decoded.opcode)) --s;  // Windows hold no other super call.
    windows.emplace_back(code[s].offset.value, code[call].offset.value);
  }
  const auto inside = [&](std::uint32_t pc) {
    auto it = std::upper_bound(windows.begin(), windows.end(), pc,
        [](std::uint32_t value, const auto& window) { return value < window.first; });
    return it != windows.begin() && pc > std::prev(it)->first && pc <= std::prev(it)->second;
  };
  for (const auto& instruction : code)
    if (instruction.branch_target && inside(instruction.branch_target->value)) return Error::kReentry;
  for (const auto& region : body.tries)
    if (inside(region.offset.value) || inside(region.offset.value + region.length)) return Error::kReentry;
  for (const auto& handler : body.handlers)
    if (inside(handler.offset.value)) return Error::kReentry;
  if (const auto error = CheckInitializerResultUses(body, calls)) return *error;
  for (const auto call : calls) { Erase(code[call - 1]); Erase(code[call]); }
  return calls.size();
}
namespace {
using namespace analysis;

bool SameBinding(const std::optional<LexicalBinding>& a, const std::optional<LexicalBinding>& b) {
  return !a || !b ? a.has_value() == b.has_value() : a->environment == b->environment && a->slot == b->slot;
}

// Ark commits a captured receiver cell before calling the field helper.
// Native fields execute inside super(), before the emitted cell assignment.
// An earlier publication can therefore observe the delay from a field
// initializer or a Proxy trap. Fresh allocations and copies alone do not make
// the cell visible. Child-specific read sets are not available at this stage.
template<class Producer, class Transport>
void VerifyReceiverObservers(const ExceptionFlow& flow, const ExceptionSsa& ssa,
    const CaptureEnvironmentBindings& environments, std::span<std::uint8_t> receiver_frames,
    std::span<const std::optional<std::uint32_t>> field_owners,
    std::span<const std::optional<SsaValueId>> roots, const Producer& producer,
    const Transport& transport) {
  if (std::ranges::find(receiver_frames, std::uint8_t{1}) == receiver_frames.end()) return;
  for (std::uint32_t i = 0; i < receiver_frames.size(); ++i) {
    const auto* definition = environments.environments.Find(EnvironmentId{i});
    if (const auto* parent = std::get_if<EnvironmentId>(&definition->parent))
      receiver_frames[i] |= receiver_frames[parent->value];
  }
  std::vector<std::uint8_t> before_fields, captures_receiver;
  std::vector<ExceptionNodeId> pending;
  before_fields.resize(flow.nodes.size());
  captures_receiver.resize(flow.instructions.size());
  pending.reserve(flow.nodes.size());
  before_fields[0] = true;
  pending.push_back({0});
  for (std::size_t i = 0; i < pending.size(); ++i) {
    const auto at = pending[i];
    const auto& node = flow.nodes[at.value];
    const auto site = node.instruction.value;
    if (node.phase == ExceptionPhase::kBefore) {
      if (field_owners[site]) continue;
      const auto& op = flow.instructions[site].operation;
      if (std::holds_alternative<FunctionCreation>(op) || std::holds_alternative<ClassCreation>(op) ||
          std::holds_alternative<CurrentEnvironment>(op)) {
        const auto& frame = environments.before[at.value];
        if (!frame) throw Error::kReceiverObservation;
        const auto* local = std::get_if<EnvironmentId>(&*frame);
        if (local && receiver_frames[local->value]) captures_receiver[site] = true;
      }
    }
    for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
      if (before_fields[edge.target.value]) continue;
      before_fields[edge.target.value] = true;
      pending.push_back(edge.target);
    }
  }
  for (const auto& input : ssa.AllInputs()) {
    const auto* phi = std::get_if<PhiValue>(&ssa.Values()[input.phi.value].origin);
    const auto source = producer(input.value);
    if (phi && before_fields[phi->block.value] && source && captures_receiver[*source] &&
        roots[input.phi.value] != roots[input.value.value]) throw Error::kReceiverObservation;
  }
  for (const auto& read : ssa.AllReads()) {
    if (!before_fields[read.instruction.value]) continue;
    const auto source = producer(read.value);
    if (source && captures_receiver[*source] && !transport(flow.nodes[read.instruction.value].instruction.value))
      throw Error::kReceiverObservation;
  }
}

template<class Super, class Captured, class Input>
void VerifyFieldOrder(const ExceptionFlow& flow, const ExceptionDispatch& dispatch,
    std::span<const std::optional<std::uint32_t>> owners, std::size_t field_count,
    std::span<const std::optional<LexicalBinding>> bindings, std::span<const std::uint8_t> guard_source,
    std::span<std::uint8_t> receiver_frames, const Super& super, const Captured& captured,
    const Input& input) {
  const auto& code = flow.instructions;
  const auto& nodes = flow.nodes;
  const auto require = [](bool condition, Error error) { if (!condition) throw error; };
  const auto commit = [](std::uint32_t site) { return ExceptionNodeId{site * 2 + 1}; };
  // Follow the unchanged normal phase arcs from all successful super calls
  // to the field invocation. Every non-root entry must belong to the same
  // proof. A topological pass rejects bypass and divergence before fields.
  std::vector<std::uint8_t> members;
  std::vector<std::uint32_t> incoming, owned;
  std::vector<ExceptionNodeId> region, ready;
  members.resize(nodes.size());
  incoming.resize(nodes.size());
  owned.resize(nodes.size());
  region.reserve(nodes.size());
  ready.reserve(nodes.size());
  const auto arcs = [&](ExceptionNodeId id) { return std::span(nodes[id.value].successors).first(nodes[id.value].successor_count); };
  const auto add = [&](ExceptionNodeId id) {
    if (!members[id.value]) { members[id.value] = true; region.push_back(id); }
  };
  for (std::uint32_t i = 0; i < code.size(); ++i) {
    if (super(i)) add(commit(i));
  }
  for (std::size_t i = 0; i < region.size(); ++i) {
    const auto id = region[i];
    const auto& node = nodes[id.value];
    if (node.phase == ExceptionPhase::kBefore && owners[node.instruction.value]) continue;
    bool continues = false;
    for (const auto& edge : arcs(id)) {
      if (edge.kind == ExceptionArcKind::kException) continue;
      continues = true;
      ++owned[edge.target.value];
      add(edge.target);
    }
    require(continues, Error::kCall);
  }
  for (std::uint32_t i = 0; i < nodes.size(); ++i) {
    for (const auto& edge : arcs({i})) ++incoming[edge.target.value];
  }
  struct State {
    std::optional<std::uint32_t> construction;
    std::optional<LexicalBinding> guard;
    bool checked = false, bound = false;
  };
  std::vector<State> states;
  states.resize(nodes.size());
  for (const auto id : region) {
    const auto& node = nodes[id.value];
    const auto site = node.instruction.value;
    if (node.phase == ExceptionPhase::kCommit && super(site)) {
      require(!owned[id.value], Error::kReentry);
      states[id.value].construction = site;
      ready.push_back(id);
    } else require(owned[id.value] && owned[id.value] == incoming[id.value], Error::kReentry);
  }
  std::size_t proved_calls = 0;
  for (std::size_t i = 0; i < ready.size(); ++i) {
    const auto id = ready[i];
    const auto& node = nodes[id.value];
    const auto site = node.instruction.value;
    const auto& instruction = code[site];
    auto state = states[id.value];
    require(state.construction.has_value(), Error::kCall);
    if (node.phase == ExceptionPhase::kBefore) {
      if (owners[site]) {
        require(owners[site] == state.construction && (!state.guard || state.bound), Error::kReceiver);
        // A local handler may distinguish a throw during construction
        // from one after the new receiver has been bound. The existing
        // derived receiver projection does not model this distinction.
        require(!dispatch.Find(code[*state.construction].pc) && !dispatch.Find(instruction.pc), Error::kReentry);
        if (state.guard)
          receiver_frames[std::get<EnvironmentId>(state.guard->environment).value] = true;
        ++proved_calls;
        continue;
      }
      if (const auto* guard = std::get_if<SuperCheck>(&instruction.operation);
          guard && guard->kind == SuperCheckKind::kRequireUninitialized) {
        require(!state.checked && !dispatch.Find(instruction.pc), Error::kReentry);
        if (const auto loaded = input(site, Accumulator{}); loaded && guard_source[*loaded])
          state.guard = bindings[*loaded];
        state.checked = true;
      } else if (const auto* store = std::get_if<LexicalStore>(&instruction.operation)) {
        require(state.guard && !state.bound && SameBinding(state.guard, bindings[site]) &&
            input(site, store->value) == state.construction, Error::kReceiver);
        // The derived receiver proof independently checks the cell's entry
        // value, binding guard and every observable lexical capture.
        state.bound = true;
      } else require(captured(site) || guard_source[site] ||
          (instruction.effects.normal == LanguageEffect::kNone &&
           instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
           !std::holds_alternative<ReturnOperation>(instruction.operation)), Error::kPrefix);
    }
    for (const auto& edge : arcs(id)) {
      if (edge.kind == ExceptionArcKind::kException) continue;
      auto& target = states[edge.target.value];
      if (target.construction)
        require(target.construction == state.construction && target.checked == state.checked &&
            target.bound == state.bound && SameBinding(target.guard, state.guard), Error::kReentry);
      else target = state;
      if (!--owned[edge.target.value]) ready.push_back(edge.target);
    }
  }
  require(ready.size() == region.size() && proved_calls == field_count, Error::kReentry);
}

struct CapturedInitializerEdits {
  std::vector<std::uint8_t> erase;
  std::vector<std::size_t> calls;
};

// The old direct path has no lexical frame changes to resolve. When it
// refuses, prove the original captured binding, callee uses and post-super
// effect order before editing anything.
CapturedInitializerEdits ProveCapturedDerivedInitializer(
    const abc::MethodBody& body, const abc::FrameLayout& frame, LexicalSlot slot,
    abc::ProfileId profile) {
  const auto require = [](bool condition, Error error) { if (!condition) throw error; };
  ExceptionDispatch dispatch;
  auto observed = BuildCaptureFlow(body, profile, frame.registers,
      &frame, &dispatch, PrivateNameUse::kObserve);
  const auto* flow = std::get_if<ExceptionFlow>(&observed);
  require(flow != nullptr, std::visit([](const auto& item) {
    const auto failure = FieldFailure(item);
    return failure == FieldError::kResourceLimit ? Error::kResourceLimit :
        failure == FieldError::kWorkLimit ? Error::kWorkLimit : Error::kPrefix;
  }, observed));
  const auto capture = AnalyzeCaptureEnvironmentBindings(*flow);
  const auto* environments = std::get_if<CaptureEnvironmentBindings>(&capture);
  require(environments != nullptr, std::holds_alternative<EnvironmentFlowFailure>(capture) &&
      std::get<EnvironmentFlowFailure>(capture).kind == EnvironmentFlowError::kResourceLimit
          ? Error::kResourceLimit : Error::kLoad);
  auto renamed = ExceptionSsa::Build(*flow, frame.registers);
  const auto* ssa = std::get_if<ExceptionSsa>(&renamed);
  require(ssa != nullptr, std::visit([](const auto& item) {
    const auto failure = FieldFailure(item);
    return failure == FieldError::kResourceLimit ? Error::kResourceLimit :
        failure == FieldError::kWorkLimit ? Error::kWorkLimit : Error::kReceiver;
  }, renamed));
  const auto& code = flow->instructions;
  const auto& nodes = flow->nodes;
  const auto before = [](std::uint32_t site) { return ExceptionNodeId{site * 2}; };
  const auto commit = [](std::uint32_t site) { return ExceptionNodeId{site * 2 + 1}; };
  const auto super = [&](std::uint32_t site) {
    const auto& op = code[site].operation;
    return std::holds_alternative<SuperRange>(op) || std::holds_alternative<SuperSpread>(op) ||
        std::holds_alternative<SuperForward>(op);
  };
  std::vector<std::optional<LexicalBinding>> bindings;
  bindings.resize(code.size());
  for (const auto& access : environments->bindings) {
    require(access.instruction < nodes.size(), Error::kLoad);
    const auto& node = nodes[access.instruction];
    require(node.phase == ExceptionPhase::kBefore, Error::kLoad);
    bindings[node.instruction.value] = access.binding;
  }
  const auto captured = [&](std::uint32_t site) {
    const auto& binding = bindings[site];
    return binding && binding->slot == slot && binding->environment == EnvironmentRef{CapturedDepth{0}};
  };
  const auto transport = [&](std::uint32_t site) {
    const auto& instruction = code[site];
    return instruction.effects.normal == LanguageEffect::kNone &&
        instruction.effects.exceptional == ExceptionalCompletion::kImpossible &&
        detail::RegisterTransport(instruction.operation);
  };
  const auto roots = [&] {
    auto index = detail::IndexRegisterIdentities(*ssa, [&](auto edge) {
      for (std::uint32_t i = 0; i < code.size(); ++i) {
        if (!transport(i)) continue;
        const auto write = ssa->Write(commit(i));
        const auto reads = ssa->Reads(before(i));
        if (!write) continue;
        require(reads.size() == 1, Error::kReceiver);
        edge(reads.front().value, *write);
      }
    });
    return std::move(index.roots);
  }();
  const auto producer = [&](SsaValueId value) -> std::optional<std::uint32_t> {
    if (!roots[value.value]) return {};
    const auto* root = std::get_if<InstructionValue>(&ssa->Values()[roots[value.value]->value].origin);
    if (!root || nodes[root->instruction.value].phase != ExceptionPhase::kCommit) return {};
    return nodes[root->instruction.value].instruction.value;
  };
  const auto input = [&](std::uint32_t site, const ScalarSlot& storage) -> std::optional<std::uint32_t> {
    for (const auto& read : ssa->Reads(before(site))) {
      const auto& actual = ssa->Values()[read.value.value].slot;
      if (const auto* expected = std::get_if<abc::RegisterId>(&storage)) {
        const auto* actual_register = std::get_if<abc::RegisterId>(&actual);
        if (actual_register && *actual_register == *expected) return producer(read.value);
      } else if (std::holds_alternative<Accumulator>(actual)) return producer(read.value);
    }
    return {};
  };
  CapturedInitializerEdits edits;
  auto& [erase, calls] = edits;
  std::vector<std::uint8_t> guard_source;
  std::vector<std::optional<std::uint32_t>> owners;
  erase.resize(code.size());
  guard_source.resize(code.size());
  owners.resize(code.size());
  calls.reserve(code.size());
  for (std::uint32_t i = 0; i < code.size(); ++i) {
    const auto& operation = code[i].operation;
    if (captured(i)) {
      require(std::holds_alternative<analysis::LexicalLoad>(operation), Error::kDuplicate);
      erase[i] = true;
    }
    if (const auto* guard = std::get_if<SuperCheck>(&operation);
        guard && guard->kind == SuperCheckKind::kRequireUninitialized) {
      if (const auto load = input(i, Accumulator{}); load && bindings[*load] &&
          std::holds_alternative<analysis::LexicalLoad>(code[*load].operation) &&
          std::holds_alternative<EnvironmentId>(bindings[*load]->environment))
        guard_source[*load] = true;
    }
    if (body.instructions[i].decoded.opcode != abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8) continue;
    const auto* call = std::get_if<ReceiverCall>(&operation);
    require(call && call->Count() == 0, Error::kCall);
    const auto load = input(i, call->callee);
    require(load && captured(*load), Error::kLoad);
    const auto receiver = input(i, call->receiver);
    require(receiver && super(*receiver), Error::kReceiver);
    owners[i] = receiver;
    calls.push_back(i);
    erase[i] = true;
  }
  require(!calls.empty(), Error::kCall);
  // A callee loaded from the class cell can only reach its initializer calls
  // through pure copies and identity-preserving joins. An old receiver read
  // can only reach its binding guard. Do not hide either through a mixed Phi.
  for (const auto& edge : ssa->AllInputs()) {
    if (const auto def = producer(edge.value); def && (captured(*def) || guard_source[*def]))
      require(roots[edge.phi.value] == roots[edge.value.value], Error::kReceiver);
  }
  for (const auto& read : ssa->AllReads()) {
    const auto def = producer(read.value);
    if (!def) continue;
    const auto site = nodes[read.instruction.value].instruction.value;
    if (captured(*def)) {
      if (transport(site)) erase[site] = true;
      else require(owners[site] && std::holds_alternative<Accumulator>(ssa->Values()[read.value.value].slot),
                   Error::kDuplicate);
    } else if (guard_source[*def] && !transport(site)) {
      const auto* guard = std::get_if<SuperCheck>(&code[site].operation);
      require(guard && guard->kind == SuperCheckKind::kRequireUninitialized, Error::kReceiver);
    }
  }

  std::vector<std::uint8_t> receiver_frames;
  receiver_frames.resize(environments->environments.Size());
  VerifyFieldOrder(*flow, dispatch, owners, calls.size(), bindings, guard_source,
      receiver_frames, super, captured, input);
  VerifyReceiverObservers(*flow, *ssa, *environments, receiver_frames, owners, roots, producer, transport);
  return edits;
}

std::variant<std::size_t, Error> ProjectCapturedDerivedInitializer(
    abc::MethodBody& body, const abc::FrameLayout& frame, LexicalSlot slot,
    abc::ProfileId profile) {
  try {

    const auto [erase, calls] = ProveCapturedDerivedInitializer(body, frame, slot, profile);
    if (const auto error = CheckInitializerResultUses(body, calls)) return *error;
    // Erasing the invocation removes its throw edges. Downstream source
    // analysis builds the phase graph from the resulting body.
    for (std::size_t i = 0; i < erase.size(); ++i) {
      if (erase[i]) Erase(body.instructions[i]);
    }
    return calls.size();
  } catch (Error error) {
    return error;
  } catch (const TreeStructureError& error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}
}  // namespace

std::variant<std::size_t, InstanceInitializationError> ProjectDerivedInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot,
    abc::ProfileId profile) {
  auto result = ProjectDerivedInstanceInitialization(body, slot);
  const auto* failure = std::get_if<InstanceInitializationError>(&result);
  // The direct route counts uses by slot number. A second use can be a
  // different lexical binding, which the captured proof resolves by frame.
  if (failure && (*failure == Error::kCall || *failure == Error::kLoad || *failure == Error::kDuplicate))
    return ProjectCapturedDerivedInitializer(body, frame, slot, profile);
  return result;
}

std::variant<std::size_t, InstanceInitializationError> ProjectPrivateInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, const PrivateConstructorInitialization& initializer,
    CallableKind callable, analysis::LexicalSlot slot, abc::ProfileId profile) {
  if (const auto* base = std::get_if<BaseInitializationCall>(&initializer)) {
    if (callable != CallableKind::kBaseConstructor || slot != base->slot ||
        !ApplyBaseInstanceInitialization(body, *base)) return Error::kCall;
    return std::size_t{1};
  }
  if (callable != CallableKind::kDerivedConstructor || slot != std::get<DerivedInitializerSlot>(initializer).slot)
    return Error::kCall;
  return ProjectDerivedInstanceInitialization(body, frame, slot, profile);
}
static std::variant<BaseInitializationCall, InstanceInitializationError> ProveBaseInitializer(
    const abc::MethodBody& body, const abc::FrameLayout& frame, std::optional<analysis::LexicalSlot> slot, abc::ProfileId profile, BaseInitializationPrefix policy,
    const analysis::EnvironmentFlow* environment, std::span<const analysis::SemanticInstruction> original,
    bool keep_call_boundary = false) {
  using namespace analysis;
  const bool allow_private_order = policy == BaseInitializationPrefix::kUnobservedReceiver;
  if (!frame.this_value || frame.this_value->value >= frame.registers) return Error::kReceiver;
  const auto& code = body.instructions;
  enum class Receiver : std::uint8_t { kOther, kEntry, kMixed };
  struct Value {
    ValueKinds kinds = ValueKinds::Unknown();
    Receiver receiver = Receiver::kOther;
    Value Join(const Value& other) const {
      return {kinds.Join(other.kinds), receiver == other.receiver ? receiver : Receiver::kMixed};
    }
  };
  struct RegisterFact { Value all_paths, path; std::size_t segment = 0; };
  struct Arrival { std::optional<Value> accumulator; std::size_t forward_edges = 0; };
  const auto merge = [](std::optional<Value>& target, Value from) {
    target = target ? target->Join(from) : from;
  };

  try {
    if (code.size() > UINT32_MAX ||
        (environment && (environment->before.size() != code.size() || original.size() != code.size())))
      return Error::kPrefix;
    const auto binding_at = [&](std::size_t instruction) -> const LexicalBinding* {
      if (!environment) return nullptr;
      const auto binding = std::lower_bound(environment->bindings.begin(), environment->bindings.end(), instruction,
          [&](const BoundLexicalSite& site, auto wanted) { return site.instruction < wanted; });
      return binding != environment->bindings.end() && binding->instruction == instruction ? &binding->binding : nullptr;
    };
    const auto retained = [&](std::size_t instruction) {
      const auto* binding = binding_at(instruction);
      return binding && binding->environment == EnvironmentRef{CapturedDepth{0}} &&
          (!slot || binding->slot == *slot);
    };
    std::size_t at = 0;
    std::uint64_t depth = 0, index = 0;
    for (; at+1 < code.size(); ++at) {
      if (!LexicalLoad(code[at].decoded, depth, index)) continue;
      if (environment) {
        // Classify only constructor-captured slots. The direct depth-zero
        // protocol keeps its existing proof, without an extra prefix pass.
        if (depth && retained(at) &&
            code[at+1].decoded.opcode == abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8) break;
      } else if (!allow_private_order || (depth == 0 && index == slot->value)) {
        break;
      }
    }
    if (at + 2 >= code.size() || (!environment && depth != 0) || (slot && index != slot->value))
      return Error::kLoad;
    if (!slot) slot = LexicalSlot{static_cast<std::uint16_t>(index)};
    const auto& call = code[at + 1].decoded;
    if (call.opcode != abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8 || call.operand_count != 2)
      return Error::kCall;
    const auto receiver = call.operands[1];
    if (receiver.kind != abc::OperandKind::kRegister || receiver.raw_bits >= frame.registers)
      return Error::kReceiver;

    std::vector<RegisterFact> registers;
    if (at) {
      registers.resize(frame.registers);
      registers[frame.this_value->value].all_paths = {ValueKinds::Defined(), Receiver::kEntry};
    }
    using Cell = std::pair<EnvironmentId, LexicalSlot>;
    std::vector<Cell> cells;
    std::vector<RegisterFact> local_values;
    if (environment) {
      const auto prefix_end = std::lower_bound(environment->bindings.begin(), environment->bindings.end(), at,
          [&](const BoundLexicalSite& site, auto wanted) { return site.instruction < wanted; });
      cells.reserve(static_cast<std::size_t>(prefix_end - environment->bindings.begin()));
      for (auto site = environment->bindings.begin(); site != prefix_end; ++site) {
        if (const auto* frame = std::get_if<EnvironmentId>(&site->binding.environment))
          cells.emplace_back(*frame, site->binding.slot);
      }
      const auto less = [&](const Cell& a, const Cell& b) {
        return std::pair(a.first.value, a.second.value) < std::pair(b.first.value, b.second.value);
      };
      std::sort(cells.begin(), cells.end(), less);
      cells.erase(std::unique(cells.begin(), cells.end(), [&](const Cell& a, const Cell& b) {
        return a.first == b.first && a.second == b.second;
      }), cells.end());
      local_values.resize(cells.size());
    }
    std::vector<Arrival> arrivals;
    std::optional<Value> accumulator = Value{};
    std::size_t segment = 1, bypassed = 0;
    const auto join = [&](std::size_t instruction) {
      if (arrivals.empty() || !arrivals[instruction].accumulator) return;
      const auto& arrival = arrivals[instruction];
      bypassed -= arrival.forward_edges;
      merge(accumulator, *arrival.accumulator);
      ++segment;
    };
    const auto read = [&](const ScalarValue& operand) -> Value {
      if (std::holds_alternative<Accumulator>(operand)) return *accumulator;
      if (const auto* reg = std::get_if<abc::RegisterId>(&operand)) {
        const auto& known = registers[reg->value];
        return known.segment == segment ? known.path : known.all_paths;
      }
      if (const auto* integer = std::get_if<analysis::IntegerLiteral>(&operand)) {
        auto kinds = ValueKinds::FiniteNumber().WithIntegralNumber();
        if (integer->value != std::numeric_limits<std::int32_t>::min()) kinds = kinds.WithoutInt32MinTag();
        return {kinds};
      }
      if (const auto* number = std::get_if<Float64Bits>(&operand)) return {detail::FloatNumberKinds(*number)};
      if (const auto* special = std::get_if<SpecialValue>(&operand); special && *special == SpecialValue::kInfinity)
        return {ValueKinds::NonNaNNumber().WithoutInt32MinTag()};
      return {};
    };

    const auto write_fact = [&](RegisterFact& fact, Value value) {
      fact.path = value;
      fact.segment = segment;
      fact.all_paths = bypassed ? fact.all_paths.Join(value) : value;
    };
    const auto write = [&](const ScalarSlot& destination, Value value) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&destination))
        write_fact(registers[reg->value], value);
      else
        accumulator = value;
    };
    const auto local = [&](std::size_t instruction) -> RegisterFact* {
      const auto* binding = binding_at(instruction);
      const auto* id = binding ? std::get_if<EnvironmentId>(&binding->environment) : nullptr;
      if (!id) return nullptr;
      const auto found = std::ranges::lower_bound(cells, Cell{*id, binding->slot},
          [&](const Cell& a, const Cell& b) {
            return std::pair(a.first.value, a.second.value) < std::pair(b.first.value, b.second.value);
          });
      if (found == cells.end() || found->first != *id || found->second != binding->slot) return nullptr;
      return &local_values[found - cells.begin()];
    };
    const auto observation_free = [&](const SemanticInstruction& instruction) {
      const auto& effects = instruction.effects;
      const auto language = effects.normal | effects.before_throw;
      constexpr auto boundary = LanguageEffect::kHeapWrite | LanguageEffect::kModuleWrite |
          LanguageEffect::kEnvironmentRead | LanguageEffect::kEnvironmentWrite |
          LanguageEffect::kArgumentsRead | LanguageEffect::kSuspension |
          LanguageEffect::kDebugger | LanguageEffect::kConcurrentNotification;
      if ((static_cast<std::uint16_t>(language) & static_cast<std::uint16_t>(boundary)) != 0)
        return false;
      const auto& operation = instruction.operation;
      if (std::holds_alternative<ThisProperty>(operation)) return false;
      const auto super_lookup = std::visit([](const auto& op) {
        if constexpr (requires { op.lookup == PropertyLookup::kSuper; })
          return op.lookup == PropertyLookup::kSuper;
        else
          return false;
      }, operation);
      if (super_lookup || effects.exceptional == ExceptionalCompletion::kAlwaysThrow)
        return false;
      const auto& access = effects.normal_registers;
      for (std::size_t i = 0; i < access.read_count; ++i) {
        if (read(std::visit([](auto slot) -> ScalarValue { return slot; }, access.reads[i])).receiver != Receiver::kOther)
          return false;
      }
      if (access.range) {
        const auto [first, count] = *access.range;
        for (std::uint32_t r = first.value; r < first.value + count; ++r) {
          if (read(abc::RegisterId{r}).receiver != Receiver::kOther) return false;
        }
      }
      if (access.write) write(*access.write, {});
      return true;
    };

    // A forward join borrows decoded target PCs. Keep only shared register
    // facts and the current straight-line writes, with no per-edge frame copy.
    // For a private-field caller, effects can remain in the constructor only
    // while they cannot observe its newly allocated receiver. Environment
    // observers and implicit receiver operations carry authority outside the
    // ordinary register reads, so a receiver-use census alone cannot admit them.
    bool needs_private_field_order = false;
    bool saved_function = false;
    const auto end = code.begin() + at + 1;
    for (std::size_t i = 0; i < at; ++i) {
      join(i);
      if (!accumulator) continue;
      std::optional<InstructionLift> lifted;
      const auto* semantic = environment ? &original[i] : nullptr;
      if (!semantic) {
        lifted = LiftSemanticInstruction(code[i], profile, frame.registers, &frame);
        semantic = std::get_if<SemanticInstruction>(&*lifted);
      }
      if (!semantic || semantic->pc != code[i].offset) return Error::kPrefix;
      // Only the ordered entry-frame projection keeps the field call at
      // its original boundary. DEFINEFUNC captures the environment without
      // invoking the body. Until initialization, allow only register saves
      // and local loads, so the closure cannot escape or observe this.
      const auto opcode = code[i].decoded.opcode;
      if (saved_function && opcode != abc::Opcode::kSTA_V8 &&
          !std::holds_alternative<analysis::LexicalLoad>(semantic->operation)) return Error::kPrefix;
      if (keep_call_boundary && opcode == abc::Opcode::kDEFINEFUNC_IMM8_ID16_IMM8 &&
          i + 1 < at && code[i + 1].decoded.opcode == abc::Opcode::kSTA_V8) {
        const auto* creation = std::get_if<FunctionCreation>(&semantic->operation);
        if (!creation || creation->kind != CreationKind::kFunction ||
            creation->home_object != HomeObjectInput::kCurrentFunction) return Error::kPrefix;
        accumulator = Value{};
        saved_function = true;
        needs_private_field_order = true;
        continue;
      }
      const auto& op = semantic->operation;
      const auto pure = semantic->effects.normal == LanguageEffect::kNone &&
          semantic->effects.exceptional == ExceptionalCompletion::kImpossible;
      const auto* jump = std::get_if<JumpOperation>(&op);
      const auto* branch = std::get_if<BranchOperation>(&op);
      if (jump || branch) {
        if (!pure) return Error::kPrefix;
        const auto target = jump ? jump->target : branch->target;
        const auto found = std::ranges::lower_bound(code.begin() + i + 1, end, target,
            [&](auto left, auto right) { return left < right; }, &abc::BodyInstruction::offset);
        if (found == end || found->offset != target) return Error::kReentry;
        const auto destination = static_cast<std::size_t>(found - code.begin());
        if (destination != i + 1) {
          if (arrivals.empty()) arrivals.resize(at + 1);
          auto& arrival = arrivals[destination];
          merge(arrival.accumulator, *accumulator);
          ++arrival.forward_edges;
          ++bypassed;
          if (jump) accumulator.reset();
        }
        continue;
      }
      if (pure && std::holds_alternative<NoOperation>(op)) continue;
      const auto& effects = semantic->effects;
      const auto& access = effects.normal_registers;
      if (kSourceResourceFailures == ResourceFailureScope::kExcluded &&
          effects.normal == LanguageEffect::kAllocation &&
          (effects.exceptional == ExceptionalCompletion::kImpossible ||
           (effects.exceptional == ExceptionalCompletion::kMayThrow &&
            effects.before_throw == LanguageEffect::kAllocation &&
            effects.exception_cause == ExceptionCause::kResourceExhaustion)) &&
          access.write && !access.read_count && !access.range) {
        // The fresh value stays in this constructor's register frame.
        // Preserve its identity and original value use. Class fields have
        // their own lexical environment, and the allocation runs no user code.
        write(*access.write, {});
        continue;
      }
      if (std::holds_alternative<RestCopy>(op) || (pure && std::holds_alternative<StringLoad>(op))) {
        accumulator = Value{};
        continue;
      }
      if (environment) {
        // The original capture proof already checks the frame's lifetime
        // and excludes direct/indirect observations of the environment object.
        if (std::holds_alternative<PushEnvironment>(op) || std::holds_alternative<PopEnvironment>(op)) {
          if (semantic->effects.normal_registers.write) write(*semantic->effects.normal_registers.write, {});
          continue;
        }
        if (const auto* store = std::get_if<LexicalStore>(&op)) {
          auto* cell = local(i);
          if (!cell) return Error::kPrefix;
          write_fact(*cell, std::visit([&](auto source) { return read(source); }, store->value));
          continue;
        }
        if (std::holds_alternative<analysis::LexicalLoad>(op)) {
          auto* cell = local(i);
          if (!cell) return Error::kPrefix;
          accumulator = cell->segment == segment ? cell->path : cell->all_paths;
          continue;
        }
      }
      const auto* assignment = std::get_if<ScalarAssignment>(&op);
      if (allow_private_order && std::holds_alternative<FrameThisLoad>(op)) {
        const auto receiver = read(*frame.this_value);
        if (receiver.receiver != Receiver::kEntry) return Error::kReceiver;
        accumulator = receiver;
        continue;
      }
      if (assignment && pure) {
        Value value;
        if (const auto* scalar = std::get_if<ScalarValue>(&assignment->expression)) value = read(*scalar);
        write(assignment->destination, value);
        continue;
      }
      if (assignment) {
        if (const auto* unary = std::get_if<UnaryExpression>(&assignment->expression)) {
          const auto kind = read(unary->input).kinds;
          Value numeric;
          switch (detail::DescribeScalarValue(*assignment).kind) {
            case detail::ValueRuleKind::kNegate: numeric.kinds = detail::NegatedNumber(kind); break;
            case detail::ValueRuleKind::kLegacyNegate: numeric.kinds = detail::LegacyNegatedNumber(kind); break;
            default: break;
          }
          if (numeric.kinds.IsNumber()) {
            write(assignment->destination, numeric);
            continue;
          }
        }
      }
      if (!allow_private_order || pure ||
          abc::GetControlTransfer(code[i].decoded.opcode) != abc::ControlTransfer::kFallthrough ||
          !observation_free(*semantic))
        return Error::kPrefix;
      needs_private_field_order = true;
    }

    join(at);
    if (!accumulator || bypassed) return Error::kReentry;
    if (at) {
      const auto& fact = registers[receiver.raw_bits];
      if ((fact.segment == segment ? fact.path : fact.all_paths).receiver != Receiver::kEntry)
        return Error::kReceiver;
    } else if (receiver.raw_bits != frame.this_value->value) {
      return Error::kReceiver;
    }
    const auto call_pc = code[at + 1].offset.value;
    bool needs_binding_identity = false;
    for (std::size_t i = at; i < code.size(); ++i) {
      if (code[i].branch_target && code[i].branch_target->value <= call_pc) return Error::kReentry;
      std::uint64_t d = 0, s = 0;
      if (i == at || !LexicalLoad(code[i].decoded, d, s)) continue;
      if (environment && retained(i)) return Error::kDuplicate;
      if (!environment && s == slot->value) needs_binding_identity = true;
    }
    for (const auto& region : body.tries) {
      if (region.offset.value <= call_pc) return Error::kReentry;
    }
    for (const auto& handler : body.handlers) {
      if (handler.offset.value <= call_pc) return Error::kReentry;
    }
    if (needs_binding_identity) {
      // The same slot number can denote another caller's cell or a local
      // allocation. Resolve the original Before events with the shared frame
      // analysis before deciding whether the method has a second observation.
      auto observed = BuildCaptureFlow(body, profile, frame.registers, &frame,
          nullptr, PrivateNameUse::kObserve);
      const auto* flow = std::get_if<ExceptionFlow>(&observed);
      if (!flow) return std::visit([](const auto& item) {
        const auto failure = FieldFailure(item);
        return failure == FieldError::kResourceLimit ? Error::kResourceLimit
             : failure == FieldError::kWorkLimit ? Error::kWorkLimit : Error::kDuplicate;
      }, observed);
      auto checked = AnalyzeCaptureEnvironmentBindings(*flow);
      const auto* bindings = std::get_if<CaptureEnvironmentBindings>(&checked);
      if (!bindings) return std::get<EnvironmentFlowFailure>(checked).kind ==
          EnvironmentFlowError::kResourceLimit ? Error::kResourceLimit : Error::kDuplicate;
      const LexicalBinding retained_slot{EnvironmentRef{CapturedDepth{0}}, *slot};
      bool saw_initializer = false;
      for (const auto& bound : bindings->bindings) {
        if (bound.binding.environment != retained_slot.environment ||
            bound.binding.slot != retained_slot.slot) continue;
        const auto site = flow->nodes[bound.instruction].instruction.value;
        if (site == at) saw_initializer = true;
        else if (std::holds_alternative<analysis::LexicalLoad>(flow->instructions[site].operation))
          return Error::kDuplicate;
      }
      if (!saw_initializer) return Error::kLoad;
    }
    if (const auto error = CheckInitializerResultUses(body, std::array{at + 1})) return *error;
    return BaseInitializationCall{static_cast<std::uint32_t>(at + 1),
        LexicalDepth{static_cast<std::uint16_t>(depth)}, code[at + 1].offset,
        *slot, needs_private_field_order};
  } catch (TreeStructureError error) {
    return error == TreeStructureError::kWorkLimit ? Error::kWorkLimit : Error::kResourceLimit;
  } catch (const std::bad_alloc&) {
    return Error::kResourceLimit;
  } catch (const std::length_error&) {
    return Error::kResourceLimit;
  }
}

std::variant<BaseInitializationCall, InstanceInitializationError> ProveBaseInstanceInitialization(
    const abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId profile, BaseInitializationPrefix policy) {
  return ProveBaseInitializer(body, frame, slot, profile, policy, nullptr, {});
}
std::variant<BaseInitializationCall, InstanceInitializationError> ProveCapturedBaseInitializer(
    const abc::MethodBody& body, const abc::FrameLayout& frame, abc::ProfileId profile, BaseInitializationPrefix policy,
    const analysis::EnvironmentFlow& environment, std::span<const analysis::SemanticInstruction> original) {
  return ProveBaseInitializer(body, frame, {}, profile, policy, &environment, original);
}
static std::variant<std::size_t, InstanceInitializationError> FindBaseCall(
    const abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot,
    abc::ProfileId profile, BaseInitializationPrefix prefix) {
  const auto proof = ProveBaseInstanceInitialization(body, frame, slot, profile, prefix);
  if (const auto* call = std::get_if<BaseInitializationCall>(&proof))
    return static_cast<std::size_t>(call->instruction);
  const auto failure = std::get<InstanceInitializationError>(proof);
  const auto& code = body.instructions;
  if ((failure != Error::kLoad && failure != Error::kCall) || !body.tries.empty() ||
      kSourceResourceFailures != ResourceFailureScope::kExcluded || code.size() < 2 ||
      code.front().decoded.opcode != abc::Opcode::kNEWLEXENV_IMM8) return failure;

  // The entry allocation's accumulator is overwritten immediately. Resolve
  // local receiver spills and the class slot by frame identity, never by
  // matching slot numbers across the two environments.
  auto lifted = analysis::BuildCaptureSemanticMethod(body, profile, frame.registers);
  const auto* method = std::get_if<analysis::SemanticMethod>(&lifted);
  if (!method) return FieldFailure(std::get<analysis::SemanticFailure>(lifted)) ==
      FieldError::kResourceLimit ? Error::kResourceLimit : failure;
  // The entry frame must stay private. A literal load can discard the
  // allocation's accumulator just as a register load can. Check the lifted
  // data flow before admitting the rest of the captured initializer proof.
  if (method->instructions.size() != code.size()) return failure;
  const auto& overwrite = method->instructions[1];
  const auto* assignment = std::get_if<analysis::ScalarAssignment>(&overwrite.operation);
  const auto* input = assignment ? std::get_if<analysis::ScalarValue>(&assignment->expression) : nullptr;
  if (!input || !std::holds_alternative<analysis::Accumulator>(assignment->destination) ||
      std::holds_alternative<analysis::Accumulator>(*input) ||
      overwrite.effects.normal != analysis::LanguageEffect::kNone ||
      overwrite.effects.exceptional != analysis::ExceptionalCompletion::kImpossible) return failure;
  for (const auto& instruction : method->instructions) {
    if (std::holds_alternative<analysis::CurrentEnvironment>(instruction.operation) ||
        (&instruction != &method->instructions.front() &&
         std::holds_alternative<analysis::PushEnvironment>(instruction.operation))) return failure;
  }
  auto bound = analysis::AnalyzeEnvironments(body, method->flow, frame.registers);
  const auto* frames = std::get_if<analysis::EnvironmentFlow>(&bound);
  if (!frames) return std::get<analysis::EnvironmentFlowFailure>(bound).kind ==
      analysis::EnvironmentFlowError::kResourceLimit ? Error::kResourceLimit : failure;
  const auto captured = ProveBaseInitializer(body, frame, slot, profile,
      prefix, frames, method->instructions, prefix == BaseInitializationPrefix::kUnobservedReceiver);
  if (const auto* call = std::get_if<BaseInitializationCall>(&captured))
    return static_cast<std::size_t>(call->instruction);
  return std::get<InstanceInitializationError>(captured);
}
std::variant<std::size_t, InstanceInitializationError> FindBaseInstanceInitialization(
    const abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId profile) {
  return FindBaseCall(body, frame, slot, profile, BaseInitializationPrefix::kInert);
}
std::variant<std::size_t, InstanceInitializationError> FindOrderedBaseInitialization(
    const abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId profile) {
  return FindBaseCall(body, frame, slot, profile, BaseInitializationPrefix::kUnobservedReceiver);
}
std::variant<std::size_t, InstanceInitializationError> ProjectInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot, abc::ProfileId profile) {
  const auto position = FindBaseInstanceInitialization(body, frame, slot, profile);
  if (const auto* at = std::get_if<std::size_t>(&position); at && !ApplyBaseInstanceInitialization(body, *at))
    return Error::kCall;
  return position;
}
bool ApplyBaseInstanceInitialization(abc::MethodBody& body, const BaseInitializationCall& proof) {
  const auto call = proof.instruction;
  if (!call || call >= body.instructions.size()) return false;
  const auto& original = body.instructions[call];
  std::uint64_t depth = 0, slot = 0;
  return original.offset == proof.pc &&
      original.decoded.opcode == abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8 &&
      LexicalLoad(body.instructions[call - 1].decoded, depth, slot) &&
      depth == proof.load_depth.value && slot == proof.slot.value && ApplyBaseInstanceInitialization(body, call);
}
bool ApplyBaseInstanceInitialization(abc::MethodBody& body, std::size_t call) {
  if (!call || call >= body.instructions.size()) return false;
  Erase(body.instructions[call - 1]);
  Erase(body.instructions[call]);
  return true;
}
}  // namespace abcd::source
