#include "instance_initialization.h"

#include <algorithm>
#include <iterator>
#include <utility>
#include <vector>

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
}  // namespace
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
    if (code[at + 2].decoded.accumulator_read) return Error::kAccumulator;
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
  for (const auto call : calls) { Erase(code[call - 1]); Erase(code[call]); }
  return calls.size();
}
std::variant<std::size_t, InstanceInitializationError> ProjectInstanceInitialization(
    abc::MethodBody& body, const abc::FrameLayout& frame, analysis::LexicalSlot slot) {
  if (!frame.this_value) return Error::kReceiver;
  // Registers known to hold the entry this; the accumulator separately.
  std::vector<std::uint8_t> holds(frame.registers, 0);
  if (frame.this_value->value >= holds.size()) return Error::kReceiver;
  holds[frame.this_value->value] = 1;
  bool acc_this = false;
  std::size_t at = 0;
  const auto reg = [&](const abc::InstructionOperand& operand) -> std::optional<std::size_t> {
    if (operand.kind != abc::OperandKind::kRegister || operand.raw_bits >= holds.size()) return {};
    return static_cast<std::size_t>(operand.raw_bits);
  };
  for (; at < body.instructions.size(); ++at) {
    const auto& decoded = body.instructions[at].decoded;
    std::uint64_t depth = 0, index = 0;
    if (LexicalLoad(decoded, depth, index)) break;
    switch (decoded.opcode) {
      case abc::Opcode::kMOV_V4_V4: case abc::Opcode::kMOV_V8_V8: case abc::Opcode::kMOV_V16_V16: {
        const auto to = reg(decoded.operands[0]), from = reg(decoded.operands[1]);
        if (decoded.operand_count != 2 || !to || !from) return Error::kPrefix;
        holds[*to] = holds[*from]; break;
      }
      case abc::Opcode::kLDA_V8: {
        const auto from = reg(decoded.operands[0]);
        if (decoded.operand_count != 1 || !from) return Error::kPrefix;
        acc_this = holds[*from]; break;
      }
      case abc::Opcode::kSTA_V8: {
        const auto to = reg(decoded.operands[0]);
        if (decoded.operand_count != 1 || !to) return Error::kPrefix;
        holds[*to] = acc_this; break;
      }
      // Rest-parameter copy allocates a fresh array from the frame's own
      // arguments without user code, so running it before the field
      // initializer (where native [[Construct]] runs fields first) is
      // unobservable. Default-parameter expressions are not admitted.
      case abc::Opcode::kCOPYRESTARGS_IMM8: case abc::Opcode::kWIDE_COPYRESTARGS_PREF_IMM16:
        acc_this = false; break;
      default: return Error::kPrefix;
    }
  }
  std::uint64_t depth = 0, index = 0;
  if (at + 2 >= body.instructions.size() || !LexicalLoad(body.instructions[at].decoded, depth, index) ||
      depth != 0 || index != slot.value) return Error::kLoad;
  const auto& call = body.instructions[at + 1].decoded;
  if (call.opcode != abc::Opcode::kCALLRUNTIME_CALLINIT_PREF_IMM8_V8 || call.operand_count != 2) return Error::kCall;
  const auto receiver = reg(call.operands[1]);
  if (!receiver || !holds[*receiver]) return Error::kReceiver;
  if (body.instructions[at + 2].decoded.accumulator_read) return Error::kAccumulator;
  const auto call_pc = body.instructions[at + 1].offset.value;
  for (const auto& instruction : body.instructions) {
    if (instruction.branch_target && instruction.branch_target->value <= call_pc) return Error::kReentry;
    std::uint64_t d = 0, s = 0;
    if (&instruction != &body.instructions[at] && LexicalLoad(instruction.decoded, d, s) && s == slot.value)
      return Error::kDuplicate;
  }
  for (const auto& region : body.tries)
    if (region.offset.value <= call_pc) return Error::kReentry;
  for (const auto& handler : body.handlers)
    if (handler.offset.value <= call_pc) return Error::kReentry;
  for (const auto i : {at, at + 1}) {
    auto& decoded = body.instructions[i].decoded;
    const auto size = decoded.size;
    decoded = abc::DecodedInstruction{};
    decoded.opcode = abc::Opcode::kNOP; decoded.size = size;
  }
  return at + 1;
}
}  // namespace abcd::source
