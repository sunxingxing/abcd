// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <span>
#include <unordered_set>
#include <utility>

#include "abcd/arm64/decode.h"
#include "abcd/native/record_view.h"
#include "abcd/arm64/open_transfer.h"
#include "abcd/arm64/open_state.h"
#include "abcd/native/call_view.h"
#include "abcd/native/control_layout.h"
#include "abcd/native/register_access.h"
#include "abcd/native/return_view.h"
#include "system_register.h"
#include "vector_transform.h"
namespace abcd::arm64 {
using native::Failure;
using native::Op;
using native::Operation;
using native::Point;
using native::Source;

// Re-encode the arguments in the order consumed by PackedExpression. The
// descriptor supplies fixed bits only, never the original operand fields.
bool MatchesVectorTransform(std::uint32_t word, const Operation& op) {
  using enum TransformInputs;
  if (op.op != Op::kVectorIntrinsic || op.vector_intrinsic >= std::size(kTransforms) ||
      op.flags || op.immediate || op.indexed_right || op.input_element_bits || op.upper_half ||
      op.lane_pattern != native::LanePattern::kIndependent || op.dst >= 32 ||
      op.left >= 32 || op.right >= 32 || op.extra >= 32) return false;
  const auto& form = kTransforms[op.vector_intrinsic];
  const bool scalar = form.inputs == kScalarN;
  const auto view = scalar ? native::RegisterView::kVectorLow : native::RegisterView::kVectorFull;
  if (op.element_bits != form.element || op.bits != (scalar ? 32u : 128u) ||
      op.left_view != view || op.data_view != view ||
      (form.inputs == kIndexedDNM ? op.source_lane >= 4 : op.source_lane != 0)) return false;
  const auto base = form.bits | op.dst;
  switch (form.inputs) {
    case kN:
    case kScalarN:
      return !op.right && !op.extra && word == (base | (op.left << 5));
    case kNM:
    case kNMA:
      return (form.inputs == kNMA || !op.extra) &&
             word == (base | (op.left << 5) | (op.extra << 10) | (op.right << 16));
    case kDN:
      return op.left == op.dst && !op.extra && word == (base | (op.right << 5));
    case kDNM:
    case kDScalarNM:
    case kIndexedDNM:
      return op.left == op.dst &&
             word == (base | (op.right << 5) | (op.source_lane << 12) | (op.extra << 16));
  }
  return false;
}

std::optional<OpenStateChecks::SystemEvent>
OpenStateChecks::SystemRegisterAccess(std::size_t site) {
  if (!UnseenInstruction(site)) return {};
  const auto& op = *graph_[site].operation;
  const bool read = op.op == Op::kSystemRead || op.op == Op::kSystemInstructionResult;
  if ((!read && op.op != Op::kSystemWrite && !op.SingleSystemInstruction()) || op.bits != 64 || op.flags || op.immediate ||
      op.symbolic_pc || !op.GeneralData() || op.left_view != native::RegisterView::kGeneral ||
      op.destination_stack || op.left_stack || (!read && op.dst != kRegisters.zero)) return {};
  // Check direction, selector and Rt independently of the decoded operation.
  // Rt=31 still performs the access and can trap.
  const auto word = Word(site);
  const auto selector = (word >> 5) & 0xffff;
  if (selector != op.value || (word & 31) != (read ? op.dst : op.left)) return {};
  if (op.SingleSystemInstruction()) {
    // SYS and SYSL forward the complete selector and Rt to the host.
    // Permission, storage effects and faults belong to that dynamic event.
    if ((word & 0xfff80000u) != (read ? 0xd5280000u : 0xd5080000u)) return {};
  } else {
    const auto* reg = DataRegister(selector);
    if (!reg || (!read && !reg->writable) || (word >> 20) != (read ? 0xd53u : 0xd51u)) return {};
  }
  if (!order_.Consume(site)) return {};
  MarkLocal(site, false);
  steps_[site].boundary = native::OpenStep::Boundary::kEnvironment;
  return SystemEvent{Pc(site), word};
}

namespace {
using std::string;
using std::to_string;
string Reg(unsigned reg, unsigned bits) {
  if (reg == kRegisters.zero) return bits == 32 ? "0u" : "0ull";
  // Both views fit in short strings. Avoid formatting the register
  // number and wrapping it on each use of the physical machine state.
  constexpr std::string_view cast = "u32(";
  static constexpr auto names = [] {
    constexpr std::string_view prefix = "u32(s.x";
    std::array<std::array<char, prefix.size() + 3>, 31> result{};
    for (unsigned i = 0; i < result.size(); ++i) {
      auto& name = result[i];
      std::ranges::copy(prefix, name.begin());
      auto cursor = prefix.size();
      if (i >= 10) name[cursor++] = char('0' + i / 10);
      name[cursor++] = char('0' + i % 10);
      name[cursor] = ')';
    }
    return result;
  }();
  if (reg < names.size()) {
    auto text = std::string_view(names[reg].data(), names[reg].size() - (reg < 10));
    if (bits == 64) {
      text.remove_prefix(cast.size());
      text.remove_suffix(1);
    }
    return string(text);
  }
  const auto name = "s.x" + to_string(reg);
  if (bits == 64) return name;
  return "u32(" + name + ")";
}

string StateParameter(unsigned reg, std::uint32_t addresses, std::uint32_t indices) {
  const auto bit = std::uint32_t{1} << reg;
  return (addresses & bit ? "address" : indices & bit ? "index" : "input") + to_string(reg);
}

string EntryValue(const native::ControlLayout& layout, unsigned reg, unsigned bits) {
  const auto roles = layout.stateful.roles;
  auto value = layout.stateful.Aliases(reg) ? "inout" + to_string(reg)
                                           : StateParameter(reg, roles.addresses, roles.NamedIndices());
  if (bits == layout.stateful.signature.ParameterBits(reg)) return value;
  return (bits == 64 ? "u64(" : "u32(") + value + ")";
}

const char* IntegerName(native::ScalarBinding::IntegerRole role) {
  using Role = native::ScalarBinding::IntegerRole;
  switch (role) {
    case Role::kSignedHighProduct: return "signed_high_product";
    case Role::kUnsignedHighProduct: return "unsigned_high_product";
    case Role::kSignedQuotient: return "signed_quotient";
    case Role::kUnsignedQuotient: return "unsigned_quotient";
    case Role::kCountdown: return "countdown";
    case Role::kSignMask: return "sign_mask";
    case Role::kUnknown: return nullptr;
  }
  return nullptr;
}

// The consumer may apply its own narrowing cast directly to the storage.
string ScalarStorage(const native::ScalarPlan* plan, unsigned id,
                     std::uint32_t pending = 0) {
  if (id == kRegisters.zero) return "0";
  if (!plan || !plan->BodyInterface().result_bits) return Reg(id, 64);
  if (pending & (std::uint32_t{1} << id))
    return (plan->ignored_inputs & (std::uint32_t{1} << id)) ? "0u" : "input" + to_string(id);
  if (!plan->selection.predicate_count && plan->result_storage_bits &&
      id == plan->BodyInterface().result_register)
    return "result";
  if (plan->local_outputs & (std::uint32_t{1} << id)) {
    if (const auto* role = IntegerName(plan->output_roles[id]))
      return string(role) + "_local" + to_string(id);
    return "local" + to_string(id);
  }
  if (plan->ignored_inputs & (std::uint32_t{1} << id)) return "0u";
  return "input" + to_string(id);
}

string ScalarRead(const native::ScalarPlan& plan, unsigned id, unsigned bits,
                  std::uint32_t pending = 0) {
  const auto& scalar = plan.BodyInterface();
  if (!scalar.result_bits || id == kRegisters.zero) return Reg(id, bits);
  const auto bit = std::uint32_t{1} << id;
  const bool result = !plan.selection.predicate_count && plan.result_storage_bits &&
                      id == scalar.result_register && !(pending & bit);
  const auto storage = scalar.wide_inputs | (plan.wide_local_outputs & ~pending);
  const bool wide = result ? plan.result_storage_bits == 64 : (storage & bit) != 0;
  auto value = ScalarStorage(&plan, id, pending);
  if (wide != (bits == 64)) value = (wide ? "u32(" : "u64(") + value + ")";
  return value;
}

string VectorWordName(native::RegisterView view, unsigned reg) {
  return (view == native::RegisterView::kVectorFull ? "whole_v" : "packed_v") + to_string(reg);
}

string VectorLowBits(string value, unsigned bits) {
  if (bits > 32) return value;
  value = "u32(" + value + ")";
  if (bits == 32) return value;
  return "(" + value + " & " + to_string((1u << bits) - 1) + "u)";
}

string ReadBits(native::RegisterView view, unsigned reg, unsigned bits,
                const native::ScalarPlan* plan = nullptr, std::uint32_t pending = 0) {
  if (view == native::RegisterView::kVectorFull)
    return "s.vectors[" + to_string(reg) + "]";
  if (view == native::RegisterView::kGeneral && bits < 32)
    return "(" + ReadBits(view, reg, 32, plan, pending) + " & " + to_string((1u << bits) - 1) +
           "u)";
  if (view == native::RegisterView::kGeneral)
    return plan ? ScalarRead(*plan, reg, bits, pending) : Reg(reg, bits);
  auto lane = "s.vectors[" + to_string(reg) + "]" +
              (view == native::RegisterView::kVectorHigh ? "[1]" : "[0]");
  return VectorLowBits(std::move(lane), bits);
}
string WriteVector(native::RegisterView view, unsigned reg,
                   const string& value) {
  auto name = "s.vectors[" + to_string(reg) + "]";
  if (view == native::RegisterView::kVectorFull)
    return name + " = " + value + ";";
  if (view == native::RegisterView::kVectorHigh)
    return name + "[1] = " + value + ";";
  return name + " = {" + value + ", 0ull};";
}
void AppendNumber(string& text, std::uint64_t value) {
  char digits[20];  // decimal UINT64_MAX
  const auto end = std::to_chars(digits, digits + sizeof digits, value).ptr;
  text.append(digits, end);
}

string Constant(std::uint64_t value, unsigned bits) {
  string result;
  AppendNumber(result, value);
  result += bits == 32 ? "u" : "ull";
  return result;
}

string FloatingUnary(const Operation& op, unsigned bits, const string& input) {
  if (op.op == Op::kFloatAbs || op.op == Op::kFloatNegate)
    return input + (op.op == Op::kFloatAbs ? " & ~" : " ^ ") +
           Constant(std::uint64_t{1} << (bits - 1), bits);
  if (op.op == Op::kFloatReciprocalExponent)
    return "abcd::arm64::FloatReciprocalExponent<" + to_string(bits) + ">(s, " +
           input + ")";
  if (op.op == Op::kFloatReciprocalEstimate ||
      op.op == Op::kFloatReciprocalSquareRootEstimate)
    return "abcd::arm64::FloatEstimate<" + to_string(bits) +
           (op.op == Op::kFloatReciprocalEstimate ? ", false" : ", true") +
           ">(s, " + input + ")";
  if (op.op == Op::kFloatSquareRoot)
    return "abcd::arm64::FloatSquareRoot<" + to_string(bits) + ">(s, " + input +
           ")";
  if (op.op == Op::kIntegerToFloat || op.op == Op::kFloatToInteger) {
    const bool to_integer = op.op == Op::kFloatToInteger;
    return string("abcd::arm64::") +
           (to_integer ? "FloatToInteger<" : "IntegerToFloat<") +
           to_string(bits) + ", " + to_string(op.source_bits) +
           (op.unsigned_integer ? ", true" : ", false") + ">(s, " + input +
           ", " + to_string(op.fractional_bits) +
           (to_integer ? ", " + to_string(static_cast<unsigned>(op.rounding))
                       : "") +
           ")";
  }
  if (op.op == Op::kFloatRound)
    return "abcd::arm64::FloatRound<" + to_string(bits) + ", " +
           to_string(op.signed_range_bits) + ">(s, " + input + ", " +
           (op.rounding == native::Rounding::kCurrent
                ? "((s.fpcr >> 22) & 3)"
                : to_string(static_cast<unsigned>(op.rounding))) +
           (op.signal_inexact ? ", true)" : ", false)");
  return {};
}

const char* FloatingRelationName(Op op) {
  switch (op) {
    case Op::kFloatEqualMask:
      return "kEqual";
    case Op::kFloatGreaterMask:
    case Op::kFloatMagnitudeGreaterMask:
      return "kGreater";
    case Op::kFloatGreaterEqualMask:
    case Op::kFloatMagnitudeGreaterEqualMask:
      return "kGreaterEqual";
    case Op::kFloatLessMask:
      return "kLess";
    case Op::kFloatLessEqualMask:
      return "kLessEqual";
    default:
      return nullptr;
  }
}

const char* FloatingBinaryName(Op op) {
  switch (op) {
    case Op::kFloatMin:
      return "Min";
    case Op::kFloatMax:
      return "Max";
    case Op::kFloatScale:
      return "Scale";
    case Op::kFloatAbsoluteMin:
      return "AbsoluteMin";
    case Op::kFloatAbsoluteMax:
      return "AbsoluteMax";
    case Op::kFloatMinNumber:
      return "MinNumber";
    case Op::kFloatMaxNumber:
      return "MaxNumber";
    case Op::kFloatMultiply:
      return "Multiply";
    case Op::kFloatMultiplyExtended:
      return "MultiplyExtended";
    case Op::kFloatAbsoluteDifference:
      return "AbsoluteDifference";
    case Op::kFloatReciprocalStep:
      return "ReciprocalStep";
    case Op::kFloatReciprocalSquareRootStep:
      return "ReciprocalSquareRootStep";
    case Op::kFloatDivide:
      return "Divide";
    case Op::kFloatAdd:
      return "Add";
    case Op::kFloatSubtract:
      return "Subtract";
    case Op::kFloatNegatedMultiply:
      return "NegatedMultiply";
    default:
      return nullptr;
  }
}
string LanePermutationExpression(native::LanePermutation permutation) {
  using Order = native::LanePermutation::Order;
  const auto name = [](Order order) {
    switch (order) {
      case Order::kZip: return "kZip";
      case Order::kUnzip: return "kUnzip";
      case Order::kTranspose: return "kTranspose";
      case Order::kExtract: return "kExtract";
      case Order::kReverse: return "kReverse";
      case Order::kNone: return "kNone";
    }
    return "kNone";
  };
  return string("abcd::native::LanePermutation{abcd::native::LanePermutation::Order::") +
         name(permutation.order) + ", " + to_string(permutation.offset) + "}";
}

string PackedName(std::uint32_t definition) {
  return "packed" + to_string(definition);
}

string WordComponent(const native::StructuredFunction& function, std::uint32_t definition,
                     unsigned lane) {
  const auto kind = function.graph[definition - 1].operation->op;
  if (kind == Op::kLoad || kind == Op::kInsertLane)
    return "u32(" + PackedName(definition) + (lane ? " >> 32)" : ")");
  const char* role = kind == Op::kAdd ? "sum" : kind == Op::kSub ? "difference" :
                     kind == Op::kXor ? "xor" : kind == Op::kAnd ? "and" : "or";
  return string(lane ? "high_" : "low_") + role + to_string(definition);
}

string PackedWordExpression(const native::StructuredFunction& function, const native::PackedWord& row) {
  const auto& op = *function.graph[row.site].operation;
  const auto join = [](const string& low, const string& high) {
    return "u64(" + low + ") | (u64(" + high + ") << 32)";
  };
  if (op.op == Op::kInsertLane) {
    const auto kept = WordComponent(function, row.left, 1 - op.destination_lane);
    const auto inserted = WordComponent(function, row.right, op.source_lane);
    const auto name = PackedName(row.site + 1);
    return "const u64 " + name + " = " +
           (op.destination_lane ? join(kept, inserted) : join(inserted, kept)) +
           ";\n  s.vectors[" + to_string(op.dst) + "][0] = " + name + ";";
  }
  const char* symbol = op.op == Op::kAdd ? " + " : op.op == Op::kSub ? " - " :
                       op.op == Op::kXor ? " ^ " : op.op == Op::kAnd ? " & " : " | ";
  string text;
  string parts[2];
  for (unsigned lane = 0; lane < 2; ++lane) {
    parts[lane] = WordComponent(function, row.site + 1, lane);
    text += "const u32 " + parts[lane] + " = " + WordComponent(function, row.left, lane) +
            symbol + WordComponent(function, row.right, lane) + ";\n  ";
  }
  return text + WriteVector(native::RegisterView::kVectorLow, op.dst, join(parts[0], parts[1]));
}

string PackedExpression(const Operation& op) {
  string expr;
  bool third = false, writes_status = false;
  unsigned element = op.element_bits;
  const auto* floating = FloatingBinaryName(op.op);
  const bool fused =
      op.op == Op::kFloatMultiplyAdd || op.op == Op::kFloatMultiplySubtract ||
      op.op == Op::kBFloatMultiplyAdd;
  const auto ordered = [&](const string& relation, bool signed_order) {
    if (!signed_order) return "a " + relation + " b";
    const auto bias = to_string(std::uint64_t{1} << (element - 1)) + "ull";
    return "(a ^ " + bias + ") " + relation + " (b ^ " + bias + ")";
  };
  const auto reg = [](unsigned id) {
    return "s.vectors[" + to_string(id) + "]";
  };
  if (op.op == Op::kVectorIntrinsic) {
    if (op.vector_intrinsic >= std::size(kTransforms)) return {};
    const auto& descriptor = kTransforms[op.vector_intrinsic];
    using I = TransformInputs;
    const auto inputs = descriptor.inputs;
    string call = reg(op.dst) + " = s." + string(descriptor.name);
    if (inputs == I::kIndexedDNM) call += "<" + to_string(op.source_lane) + ">";
    call += "(" + reg(op.left);
    if (inputs != I::kN && inputs != I::kScalarN) call += ", " + reg(op.right);
    if (inputs == I::kDNM || inputs == I::kDScalarNM || inputs == I::kNMA ||
        inputs == I::kIndexedDNM)
      call += ", " + reg(op.extra);
    return call + ");";
  }
  const auto prefix = reg(op.dst) + " = abcd::native::";
  const auto shape = to_string(op.bits) + ", " + to_string(element);
  if (op.op == Op::kPolynomialMultiply && op.input_element_bits == 64)
    return prefix + "PolynomialProductWide<" +
           (op.upper_half ? "true" : "false") + ">(" + reg(op.left) + ", " +
           reg(op.right) + ");";
  if (op.op == Op::kComplexAdd || op.op == Op::kComplexMultiplyAdd) {
    const bool add = op.op == Op::kComplexAdd;
    const auto pair = op.indexed_right ? ", " + to_string(op.source_lane) : "";
    const auto action =
        add ? "[&s](auto a, auto b) { return abcd::arm64::FloatAdd<" +
                  to_string(element) + ">(s, a, b); }"
            : "[&s](auto a, auto b, auto c) { return "
              "abcd::arm64::FloatFusedMultiplyAdd<" +
                  to_string(element) + ", false, false>(s, a, b, c); }";
    return prefix + "ComplexLanes<" + shape + ", " +
           to_string(op.quarter_turns) + pair + ">(" + action + ", " +
           reg(op.left) + ", " + reg(op.right) +
           (add ? "" : ", " + reg(op.extra)) + ");";
  }
  if (const auto* relation = FloatingRelationName(op.op)) {
    const bool magnitude = op.op == Op::kFloatMagnitudeGreaterMask ||
                           op.op == Op::kFloatMagnitudeGreaterEqualMask;
    return prefix + "MapLanes<" + shape + ">([&s](auto a" +
           (op.immediate ? "" : ", auto b") +
           ") { return abcd::arm64::FloatMask<" + to_string(element) +
           ", abcd::arm64::FloatRelation::" + relation +
           (magnitude ? ", true" : "") + ">(s, a, " +
           (op.immediate ? "0" : "b") + "); }, " + reg(op.left) +
           (op.immediate ? "" : ", " + reg(op.right)) + ");";
  }
  if (op.op == Op::kFloat8MatrixProduct || op.op == Op::kFloat8DotProduct ||
      op.op == Op::kFloat8MultiplyAdd) {
    const bool matrix = op.op == Op::kFloat8MatrixProduct;
    const bool multiply = op.op == Op::kFloat8MultiplyAdd;
    const auto bits = to_string(element);
    const auto count = to_string(multiply ? 1 : element / (matrix ? 4 : 8));
    auto right = reg(op.right);
    if (op.indexed_right)
      right = "abcd::native::SelectedLane<" + bits + ">{abcd::native::ReadLane<" +
              (multiply ? "8" : bits) + ">(" + right + ", " + to_string(op.source_lane) + ")}";
    const auto shift = " >> " + to_string(8 * op.product_byte);
    const auto left_value = matrix ? "a | (b << " + bits + ")" : multiply ? "a" + shift : "a";
    const auto right_value = matrix ? "c | (d << " + bits + ")"
                             : multiply && !op.indexed_right ? "b" + shift : "b";
    return prefix + (matrix ? "MapMatrixTiles<" + bits : "MapLanes<" + shape) +
           ">([&s, mode = s.fp8_mode()](auto a, auto b, " +
           (matrix ? "auto c, auto d, " : "") +
           "auto sum) { return abcd::arm64::Float8DotAdd<" + bits + ", " + count +
           ">(s.fpcr, mode, " + left_value + ", " + right_value + ", sum); }, " +
           reg(op.left) + ", " + right + ", " + reg(op.extra) + ");";
  }
  if (op.op == Op::kFloat8ToHalf || op.op == Op::kFloat8ToBFloat) {
    return prefix + "ConvertLanes<16, 8, " + (op.upper_half ? "true" : "false") +
           ">([&s, mode = s.fp8_mode()](auto a) { return abcd::arm64::WidenFloat8<" +
           (op.op == Op::kFloat8ToBFloat ? "true" : "false") +
           ">(s, a, mode, " + (op.second_float8_format ? "true" : "false") +
           "); }, " + reg(op.left) + ");";
  }
  if (op.op == Op::kFloatToFloat8) {
    const auto input = to_string(op.input_element_bits);
    const auto call = "abcd::native::NarrowLanePair<" + to_string(op.bits) +
                      ", " + input + ">([&s, mode = s.fp8_mode()](auto a) { "
                      "return abcd::arm64::NarrowFloat8<" + input +
                      ">(s, a, mode); }, " + reg(op.left) + ", " + reg(op.right) + ")";
    return WriteVector(op.data_view, op.dst,
                       op.data_view == native::RegisterView::kVectorFull ? call : call + "[0]");
  }
  if (op.op == Op::kBFloatConvert)
    return WriteVector(op.data_view, op.dst,
                       "abcd::native::ConvertLanes<16, 32, false>([&s](auto a) { "
                       "return abcd::arm64::FloatToBFloat(s, a); }, " +
                           reg(op.left) + ")[0]");
  if (op.op == Op::kFloatConvert) {
    const auto widths =
        to_string(element) + ", " + to_string(op.input_element_bits);
    const auto call = "abcd::native::ConvertLanes<" + widths +
                      (op.upper_half ? ", true" : ", false") +
                      ">([&s](auto a) { return abcd::arm64::FloatConvert<" +
                      widths +
                      (op.rounding == native::Rounding::kOdd ? ", true" : "") +
                      ">(s, a); }, " + reg(op.left) + ")";
    return WriteVector(op.data_view, op.dst,
                       op.bits == 64 ? call + "[0]" : call);
  }
  if (const auto unary = FloatingUnary(op, element, "a"); !unary.empty()) {
    const bool status = op.op != Op::kFloatAbs && op.op != Op::kFloatNegate;
    return prefix + "MapLanes<" + shape + ">(" + (status ? "[&s]" : "[]") +
           "(auto a) { return " + unary + "; }, " + reg(op.left) + ");";
  }
  auto right = reg(op.right);
  if (op.indexed_right) {
    const bool dot = op.op == Op::kDotProduct || op.op == Op::kBFloatDotProduct ||
                     op.op == Op::kHalfDotProduct;
    const auto width = to_string(dot ? 32
                                 : op.input_element_bits ? op.input_element_bits
                                                         : element);
    right = "abcd::native::SelectedLane<" + width +
            ">{abcd::native::ReadLane<" + width + ">(" + right + ", " +
            to_string(op.source_lane) + ")}";
  }
  const auto sources = reg(op.left) + ", " + right;
  if (const auto permutation = op.Permutation())
    return prefix + "ShuffleLanes<" + shape + ">(" + LanePermutationExpression(permutation) +
           ", " + sources + ");";
  if (op.immediate && (op.op == Op::kOr || op.op == Op::kAndNot))
    return prefix + "MapLanes<" + shape + ">([](auto a) { return a " +
           (op.op == Op::kOr ? "| " : "& ~") + Constant(op.value, 64) +
           "; }, " + reg(op.left) + ");";
  const auto unary = [&](const string& value) {
    return prefix + "MapLanes<" + shape + ">([](auto a) { return " + value +
           "; }, " + reg(op.left) + ");";
  };
  switch (op.op) {
    case Op::kUnsignedReciprocalEstimate:
      return unary("abcd::arm64::UnsignedEstimate<false>(a)");
    case Op::kUnsignedReciprocalSquareRootEstimate:
      return unary("abcd::arm64::UnsignedEstimate<true>(a)");
    case Op::kHalfMatrixProduct:
      return prefix + "MapMatrixTiles<" + to_string(element) +
             ">([&s](auto a, auto b, auto c, auto d, auto sum) { return "
             "abcd::arm64::HalfMatrixElement<" + to_string(element) +
             ">(s, a, b, c, d, sum); }, " + sources + ", " + reg(op.extra) + ");";
    case Op::kHalfDotProduct:
    case Op::kBFloatDotProduct:
    case Op::kBFloatMatrixProduct:
      return prefix + "AccumulateGroups<" + to_string(op.bits) +
             (op.op == Op::kBFloatMatrixProduct ? ", true" : ", false") +
             ">([&s](auto a, auto b, auto sum) { return "
             "abcd::arm64::" +
             (op.op == Op::kHalfDotProduct ? "HalfDotAdd(s" : "BFloatDotAdd(s.fpcr") +
             ", a, b, sum); }, " +
             sources + ", " + reg(op.extra) + ");";
    case Op::kDotProduct:
    case Op::kMatrixProduct:
      return prefix + "AccumulateByteProducts<" + to_string(op.bits) +
             (op.unsigned_integer ? ", true" : ", false") +
             (op.unsigned_right ? ", true" : ", false") +
             (op.op == Op::kMatrixProduct ? ", true" : ", false") + ">(" +
             sources + ", " + reg(op.extra) + ");";
    case Op::kReverseGroups:
      return prefix + "ReverseGroups<" + shape + ", " + to_string(op.distance) +
             ">(" + reg(op.left) + ");";
    case Op::kComplement:
      return unary("~a");
    case Op::kNegate:
      return unary("0 - a");
    case Op::kAbs:
      return unary("a >> " + to_string(element - 1) + " ? 0 - a : a");
    case Op::kClz:
      return unary("std::countl_zero(a) - " + to_string(64 - element));
    case Op::kCountLeadingSign:
      return unary("abcd::native::CountLeadingSign<" + to_string(element) +
                   ">(a)");
    case Op::kPopcount:
      return unary("std::popcount(a)");
    case Op::kRbit:
      return unary("abcd::native::ReverseByte(a)");
    case Op::kSaturatingAbs:
    case Op::kSaturatingNegate:
      return prefix + "MapLanes<" + shape +
             ">([&s](auto a) { return abcd::native::SaturatingMagnitude<" +
             to_string(element) +
             (op.op == Op::kSaturatingNegate ? ", true" : ", false") +
             ">(a, [&s] { s.fpsr |= 1u << 27; }); }, " + reg(op.left) + ");";
    case Op::kMixedSaturatingAdd:
      return prefix + "MapLanes<" + shape +
             ">([&s](auto a, auto b) { return "
             "abcd::native::MixedSaturatingAdd<" +
             to_string(element) + (op.unsigned_integer ? ", true" : ", false") +
             ">(a, b, [&s] { s.fpsr |= 1u << 27; }); }, " + sources + ");";
    case Op::kTableLookup:
    case Op::kTableExtend:
      if (op.source_bits)
        return "abcd::native::LookupLanes<" + to_string(op.bits) + ", " +
               to_string(op.register_count) + ", false, " + to_string(element) +
               ", " + to_string(op.source_bits) + ">(s.vectors, " +
               to_string(op.dst) + ", " + to_string(op.left) + ", " +
               to_string(op.right) + ", " + to_string(op.source_lane) + ");";
      return "abcd::native::LookupBytes<" + to_string(op.bits) + ", " +
             to_string(op.register_count) +
             (op.op == Op::kTableExtend ? ", true" : ", false") +
             ">(s.vectors, " + to_string(op.dst) + ", " + to_string(op.left) +
             ", " + to_string(op.right) + ");";
    case Op::kSaturatingShift:
    case Op::kSaturatingShiftToUnsigned:
      return prefix + "MapLanes<" + shape + ">([&s](auto a" +
             (op.immediate ? "" : ", auto b") +
             ") { return abcd::native::SaturatingShift<" + to_string(element) +
             (op.unsigned_integer ? ", true" : ", false") +
             (op.op == Op::kSaturatingShiftToUnsigned ? ", true" : ", false") +
             (op.round_shift ? ", true" : ", false") + ">(a, " +
             (op.immediate ? to_string(op.distance)
                           : "abcd::native::SignedShiftCount(b)") +
             ", [&s] { s.fpsr |= 1u << 27; }); }, " +
             (op.immediate ? reg(op.left) : sources) + ");";
    case Op::kBroadcast:
    case Op::kInsertLane:
    case Op::kExtractLane: {
      const auto operand =
          op.left_view == native::RegisterView::kGeneral
              ? Reg(op.left, op.source_bits)
              : "abcd::native::ReadLane<" + to_string(element) +
                    (op.op == Op::kExtractLane && !op.unsigned_integer
                         ? ", false"
                         : "") +
                    ">(" + reg(op.left) + ", " + to_string(op.source_lane) +
                    ")";
      if (op.op == Op::kExtractLane) {
        if (op.dst == kRegisters.zero) return "(void)" + operand + ";";
        return Reg(op.dst, 64) + " = " +
               (op.bits == 32 ? "u32(" + operand + ")" : operand) + ";";
      }
      if (op.op == Op::kInsertLane)
        return "abcd::native::InsertLane<" + to_string(element) + ">(" +
               reg(op.dst) + ", " + to_string(op.destination_lane) + ", " +
               operand + ");";
      if (op.immediate)
        return "abcd::native::BroadcastLane<" + shape + ">(" + reg(op.dst) +
               ", " + Constant(op.value, 64) + ");";
      if (op.bits == element) return WriteVector(op.data_view, op.dst, operand);
      return "abcd::native::BroadcastLane<" + shape + ">(" + reg(op.dst) +
             ", " + operand + ");";
    }
    case Op::kLsl:
      return prefix + "WidenShift<" + to_string(op.input_element_bits) +
             (op.unsigned_integer ? ", true" : ", false") +
             (op.upper_half ? ", true" : ", false") + ">(" + reg(op.left) +
             ", " + to_string(op.distance) + ");";
    case Op::kShiftLanes: {
      const bool binary =
          !op.immediate || op.insert_shift || op.accumulate_shift;
      const string count = op.immediate
                               ? (op.shift == native::Shift::kLeft ? "" : "-") +
                                     to_string(op.distance)
                               : "abcd::native::SignedShiftCount(b)";
      const bool logical = op.immediate ? op.shift != native::Shift::kArithmetic
                                        : op.unsigned_integer;
      const string shift =
          op.insert_shift ? "abcd::native::ShiftInsert<" + to_string(element) +
                                ">(a, b, " + count + ")"
                          : "abcd::native::ShiftLane<" + to_string(element) +
                                (logical ? ", true" : ", false") +
                                (op.round_shift ? ", true" : ", false") +
                                ">(a, " + count + ")";
      return prefix + "MapLanes<" + shape + ">([](auto a" +
             (binary ? ", auto b" : "") + ") { return " +
             (op.accumulate_shift ? "b + " : "") + shift + "; }, " +
             (binary ? sources : reg(op.left)) + ");";
    }
    case Op::kNarrow:
    case Op::kNarrowSigned:
    case Op::kNarrowUnsigned:
    case Op::kNarrowSignedToUnsigned: {
      const auto mode = op.op == Op::kNarrow           ? "kTruncate"
                        : op.op == Op::kNarrowSigned   ? "kSigned"
                        : op.op == Op::kNarrowUnsigned ? "kUnsigned"
                                                       : "kSignedToUnsigned";
      const auto notify =
          op.op == Op::kNarrow ? "[] {}" : "[&s] { s.fpsr |= 1u << 27; }";
      return WriteVector(op.data_view, op.dst,
                         "abcd::native::NarrowLanes<" + to_string(element) +
                             ", abcd::native::Narrowing::" + mode + ", " +
                             to_string(op.distance) +
                             (op.round_shift ? ", true" : ", false") +
                             (op.bits == 64 ? "" : ", " + to_string(op.bits)) +
                             ">(" + reg(op.left) + ", " + notify + ")");
    }
    case Op::kRoundedDoubleMultiplyAddHigh:
    case Op::kRoundedDoubleMultiplySubHigh:
      return prefix + "MapLanes<" + shape +
             ">([&s](auto a, auto b, auto c) { return "
             "abcd::native::DoubleMultiplyHigh<" +
             to_string(element) +
             (op.op == Op::kRoundedDoubleMultiplySubHigh ? ", true, true"
                                                         : ", true") +
             ">(a, b, [&s] { s.fpsr |= 1u << 27; }, c); }, " + sources + ", " +
             reg(op.extra) + ");";
    case Op::kSaturatingDoubleMultiplyHigh:
      return prefix + "MapLanes<" + shape +
             ">([&s](auto a, auto b) { return "
             "abcd::native::DoubleMultiplyHigh<" +
             to_string(element) + (op.round_shift ? ", true" : ", false") +
             ">(a, b, [&s] { s.fpsr |= 1u << 27; }); }, " + sources + ");";
    case Op::kSaturatingAdd:
    case Op::kSaturatingSubtract:
      return prefix + "SaturatingLanes<" + shape +
             (op.unsigned_integer ? ", true" : ", false") +
             (op.op == Op::kSaturatingSubtract ? ", true" : ", false") + ">(" +
             sources + ", [&s] { s.fpsr |= 1u << 27; });";
    default:
      break;
  }
  if (floating) {
    expr = string("abcd::arm64::Float") + floating + "<" + to_string(element) +
           ">(s, a, b)";
  } else if (fused) {
    third = true;
    const string subtract =
        op.op == Op::kFloatMultiplySubtract ? "true" : "false";
    if (op.op == Op::kBFloatMultiplyAdd)
      expr = "abcd::arm64::BFloatMultiplyAdd(s, a, b, c)";
    else if (op.lane_pattern == native::LanePattern::kWiden)
      expr = "abcd::arm64::FloatWidenMultiplyAdd<" + subtract + ">(s, a, b, c)";
    else
      expr = "abcd::arm64::FloatFusedMultiplyAdd<" + to_string(element) + ", " +
             subtract + ", false>(s, a, b, c)";
  } else
    switch (op.op) {
      case Op::kSaturatingDoubleMultiply:
      case Op::kSaturatingDoubleMultiplyAdd:
      case Op::kSaturatingDoubleMultiplySub:
        third = op.op != Op::kSaturatingDoubleMultiply;
        writes_status = true;
        expr =
            "abcd::native::DoubleMultiplyLong<" +
            to_string(op.input_element_bits) +
            (op.op == Op::kSaturatingDoubleMultiplySub ? ", true" : ", false") +
            ">(a, b, [&s] { s.fpsr |= 1u << 27; }" + (third ? ", c)" : ")");
        break;
      case Op::kAccumulateSum:
        third = true;
        expr = "c + a + b";
        break;
      case Op::kAdd:
        expr = "a + b";
        break;
      case Op::kSub:
        expr = "a - b";
        break;
      case Op::kHalvingAdd:
      case Op::kRoundedHalvingAdd:
      case Op::kHalvingSubtract:
        expr = "abcd::native::HalveLane<" + to_string(element) +
               (op.unsigned_integer ? ", true" : ", false") +
               (op.op == Op::kHalvingSubtract ? ", true" : ", false") +
               (op.op == Op::kRoundedHalvingAdd ? ", true" : ", false") +
               ">(a, b)";
        break;
      case Op::kAbsoluteDifference:
      case Op::kAccumulateAbsoluteDifference:
        third = op.op == Op::kAccumulateAbsoluteDifference;
        expr =
            string(third ? "c + " : "") + "abcd::native::AbsoluteDifference<" +
            to_string(op.input_element_bits ? op.input_element_bits : element) +
            (op.unsigned_integer ? ", true" : ", false") + ">(a, b)";
        break;
      case Op::kPolynomialMultiply:
        expr = "abcd::native::PolynomialByteProduct(a, b)";
        break;
      case Op::kMultiply:
        expr = "a * b";
        break;
      case Op::kMultiplyAdd:
        third = true;
        expr = "c + a * b";
        break;
      case Op::kMultiplySub:
        third = true;
        expr = "c - a * b";
        break;
      case Op::kAnd:
        element = 64;
        expr = "a & b";
        break;
      case Op::kAndNot:
        element = 64;
        expr = "a & ~b";
        break;
      case Op::kOr:
        element = 64;
        expr = "a | b";
        break;
      case Op::kOrNot:
        element = 64;
        expr = "a | ~b";
        break;
      case Op::kXor:
        element = 64;
        expr = "a ^ b";
        break;
      case Op::kXorThree:
      case Op::kXorAndNot:
        element = 64;
        third = true;
        expr = op.op == Op::kXorThree ? "a ^ b ^ c" : "a ^ (b & ~c)";
        break;
      case Op::kXorRotatedRightOperand:
        expr = "a ^ std::rotr(b, " + to_string(op.distance) + ")";
        break;
      case Op::kRotateXorResult:
        expr = "std::rotr(a ^ b, " + to_string(op.distance) + ")";
        break;
      case Op::kBitSelect:
        element = 64;
        third = true;
        expr = "(a & c) | (b & ~c)";
        break;
      case Op::kEqualMask:
        expr = "a == b ? ~0ull : 0ull";
        break;
      case Op::kTestMask:
        expr = "(a & b) ? ~0ull : 0ull";
        break;
      case Op::kLessSignedMask:
      case Op::kLessEqualSignedMask:
        expr = ordered(op.op == Op::kLessSignedMask ? "<" : "<=", true) +
               " ? ~0ull : 0ull";
        break;
      case Op::kGreaterSignedMask:
      case Op::kGreaterUnsignedMask:
        expr =
            ordered(">", op.op == Op::kGreaterSignedMask) + " ? ~0ull : 0ull";
        break;
      case Op::kGreaterEqualSignedMask:
      case Op::kGreaterEqualUnsignedMask:
        expr = ordered(">=", op.op == Op::kGreaterEqualSignedMask) +
               " ? ~0ull : 0ull";
        break;
      case Op::kMaxSigned:
      case Op::kMaxUnsigned:
        expr = ordered(">", op.op == Op::kMaxSigned) + " ? a : b";
        break;
      case Op::kMinSigned:
      case Op::kMinUnsigned:
        expr = ordered("<", op.op == Op::kMinSigned) + " ? a : b";
        break;
      default:
        return {};
    }
  if (op.immediate &&
      (op.op == Op::kEqualMask || op.op == Op::kGreaterSignedMask ||
       op.op == Op::kGreaterEqualSignedMask || op.op == Op::kLessSignedMask ||
       op.op == Op::kLessEqualSignedMask))
    return prefix + "MapLanes<" + shape +
           ">([](auto a) { constexpr auto b = 0ull; return " + expr + "; }, " +
           reg(op.left) + ");";
  string parameters = to_string(op.bits) + ", " + to_string(element);
  string inputs = sources + (third ? ", " + reg(op.extra) : "");
  string helper;
  switch (op.lane_pattern) {
    case native::LanePattern::kIndependent:
      helper = "MapLanes";
      break;
    case native::LanePattern::kPairs:
      helper = "PairLanes";
      break;
    case native::LanePattern::kNarrowHigh:
      return WriteVector(op.data_view, op.dst,
                         "abcd::native::NarrowHigh<" + to_string(element) +
                             (op.round_shift ? ", true" : ", false") +
                             ">([](auto a, auto b) { return " + expr + "; }, " +
                             sources + ")");
    case native::LanePattern::kWidenPairs:
      helper = "WidenPairs";
      parameters = to_string(op.bits) + ", " +
                   to_string(op.input_element_bits) +
                   (op.unsigned_integer ? ", true" : ", false");
      inputs = reg(op.left) + (third ? ", " + reg(op.extra) : "");
      break;
    case native::LanePattern::kWidenInterleaved:
    case native::LanePattern::kWidenRight:
    case native::LanePattern::kWiden:
      helper = "WidenLanes";
      parameters = to_string(op.input_element_bits) +
                   (fused || op.unsigned_integer ? ", true" : ", false") +
                   (op.upper_half ? ", true" : ", false");
      if (op.lane_pattern == native::LanePattern::kWidenInterleaved)
        parameters += ", false, " + to_string(op.bits) + ", true";
      else if (op.lane_pattern == native::LanePattern::kWidenRight)
        parameters += ", true";
      else if (op.bits != 128)
        parameters += ", false, " + to_string(op.bits);
      break;
    case native::LanePattern::kTreeReduction:
      helper = "TreeReduceLanes";
      inputs = reg(op.left);
      break;
    case native::LanePattern::kReduction:
      helper = "ReduceLanes";
      inputs = reg(op.left);
      parameters =
          to_string(op.bits) + ", " +
          to_string(op.input_element_bits ? op.input_element_bits : element) +
          ", " + to_string(element) +
          (!op.input_element_bits || op.unsigned_integer ? ", true"
                                                         : ", false");
      break;
  }
  return prefix + helper + "<" + parameters + ">(" +
         (floating || fused || writes_status ? "[&s]" : "[]") +
         "(auto a, auto b" + (third ? ", auto c" : "") + ") { return " + expr +
         "; }, " + inputs + ");";
}

// C++20 conversions narrow modulo the destination width. The rendering
// contract uses 8/16/32/64-bit char/short/int/long long on supported hosts.
string SignedView(unsigned width, const string& value) {
  switch (width) {
    case 8:
      return "static_cast<signed char>(" + value + ")";
    case 16:
      return "short(" + value + ")";
    case 32:
      return "int(" + value + ")";
    case 64:
      return "static_cast<long long>(" + value + ")";
    default:
      return {};
  }
}

string StackName(std::int64_t offset) {
  return "stack_" + to_string(std::uint64_t{0} - static_cast<std::uint64_t>(offset));
}

string MemberName(std::uint64_t displacement, std::size_t name) {
  return "member_" + to_string(displacement) + "_address" + to_string(name);
}

string ChildValue(std::size_t definition) { return "child" + to_string(definition); }

string UpdatedArgument(const native::StructuredFunction& function, std::size_t site, unsigned reg) {
  const auto& updates = function.layout.address_updates;
  const auto group = std::ranges::equal_range(updates, site, {}, &native::AddressUpdate::call);
  for (const auto& update : group)
    if (update.reg == reg)
      return MemberName(function.graph[update.definition].operation->displacement, update.definition + 1);
  return {};
}

// Only a single immutable definition can carry the origin of its load.
// The canonical name of a mutable Phi may also receive unrelated values.
template <class Layout>
const Layout* LayoutAt(std::span<const native::ControlLayout::PointeeSite> sites,
                       const std::vector<Layout>& layouts, std::size_t offset) {
  const auto found = std::ranges::lower_bound(sites, offset, {}, &native::ControlLayout::PointeeSite::offset);
  return found != sites.end() && found->offset == offset ? &layouts[found->layout] : nullptr;
}

const artifact::PointeeLayout* ElementAt(const native::ControlLayout& plan, std::size_t offset) {
  return LayoutAt(plan.pointee_elements, plan.pointee_layouts, offset);
}

const artifact::ReloadedPointeeLayout* ReloadAt(const native::ControlLayout& plan, std::size_t offset) {
  return LayoutAt(plan.reloaded_pointees, plan.reloaded_pointee_layouts, offset);
}

const native::ControlLayout::CallView* CallViewAt(const native::ControlLayout& plan, std::size_t offset) {
  const auto& views = plan.call_pointees;
  const auto it = std::ranges::lower_bound(views, offset, {}, &native::ControlLayout::CallView::offset);
  return it != views.end() && it->offset == offset ? &*it : nullptr;
}

string ElementName(std::size_t offset) {
  return "item" + to_string(offset / 4 + 1);
}

const native::ControlLayout::JoinedSlice* SliceAt(const native::ControlLayout& plan, std::size_t name) {
  const auto& slices = plan.joined_slices;
  if (!name || slices.empty()) return nullptr;
  const auto it = std::ranges::lower_bound(slices, name, {}, &native::ControlLayout::JoinedSlice::name);
  return it != slices.end() && it->name == name ? &*it : nullptr;
}

string SliceName(std::size_t name) {
  return "slice" + to_string(name);
}

string VariableName(const native::ControlLayout& plan, std::size_t name, bool read_address = false) {
  if (!plan.reading_calls.empty() && name > plan.scalars.bindings.size()) {
    // A branch join is not a snapshot of one particular call.
    const auto index = name - plan.scalars.bindings.size() - 1;
    const auto& output = plan.scalars.call_outputs[index];
    if (output.joined_reply) return "joined_x" + to_string(output.reg) + "_" + to_string(name);
    string result = output.scalar_observation ? "x" : output.bits == 32 ? "word_w" : "base_x";
    result += to_string(output.reg);
    result += "_after_call";
    result += to_string(output.site + 1);
    // Non-field uses, including casts and predicates that bypass LocalRead,
    // consume the integer address observed on the normal edge.
    if (read_address && plan.reading_origins) {
      const auto* fields = plan.reading_origins->ResponseFields(index);
      if (fields && fields->size() > 1) result += ".address";
    }
    return result;
  }
  // A selection can reuse one arm's ID for a synthetic join with an entry value.
  if (name && name != plan.scalars.selection.phi && name <= plan.scalars.bindings.size()) {
    const auto& binding = plan.scalars.bindings[name - 1];
    if (!binding.entry_value && !binding.selected && (binding.local || binding.destination == name)) {
      if (const auto* role = IntegerName(binding.integer_role)) return role + to_string(name);
      // A mutable join can share the call's ID with non-call definitions.
      if (binding.initialize && binding.call_result_bits) {
        if (!plan.reading_calls.empty())
          return "x" + to_string(plan.reading_register) + "_after_call" + to_string(name);
        return "call_result" + to_string(name);
      }
    }
  }
  string result = "value";
  AppendNumber(result, name);
  return result;
}

string LocalName(const native::StructuredFunction& function, std::size_t name,
                 const native::FrameAccess* access = nullptr) {
  const auto& plan = function.layout;
  if (name && name <= plan.scalars.bindings.size()) {
    if (const auto& copy = plan.scalars.bindings[name - 1]; copy.reuse_name) {
      if (copy.destination) name = copy.destination;
      if (plan.scalars.bindings[name - 1].reuse_name) {
        const auto& source = *function.graph[name - 1].operation;
        if (plan.scalars.bindings[name - 1].reduction == native::ScalarBinding::Reduction::kZero)
          return Constant(0, source.bits);
        if (plan.scalars.bindings[name - 1].reduction == native::ScalarBinding::Reduction::kLiteral)
          return Constant(plan.scalars.LiteralAt(name - 1), source.bits);
        if (source.op == Op::kConstant) return Constant(source.value, source.bits);
        return EntryValue(plan, source.right, source.bits);
      }
    }
    const auto& binding = plan.scalars.bindings[name - 1];
    if (SliceAt(plan, name)) return SliceName(name) + ".base";
    if (!plan.joined_elements.empty()) {
      const auto offset = function.graph[name - 1].Word(name - 1) * 4;
      if (LayoutAt(plan.joined_elements, plan.joined_pointees, offset))
        return ElementName(offset) + ".address";
    }
    if (!plan.pointee_elements.empty() && binding.left) {
      const auto offset = function.graph[name - 1].Word(name - 1) * 4;
      if (ElementAt(plan, offset))
        return ElementName(offset) + ".address";
    }
    if (binding.carried_address) {
      const auto& names = plan.carried_addresses;
      const auto it = std::ranges::lower_bound(names, name, {}, &native::CarriedAddress::definition);
      if (it != names.end() && it->definition == name) {
        if (it->displacement < 0) return "prior_address" + to_string(name);
        return it->displacement ? MemberName(static_cast<std::uint64_t>(it->displacement), name)
                                : "element" + to_string(name) + "_address";
      }
    }
    if (binding.member_address) {
      if (binding.array_view) {
        const auto& layout = plan.element_layouts[binding.array_view - 1];
        if (static_cast<std::uint64_t>(layout.displacement) != function.graph[name - 1].operation->value)
          return "container" + to_string(name) + ".address";
        return "entries" + to_string(name) + ".base";
      }
      if (const auto* use = plan.SubobjectAt(name - 1);
          use && use->kind != native::SubobjectUse::Kind::kRecord)
        return ChildValue(name) + ".address";
      if (binding.element_field_bits)
        return "element_field" + to_string(name) + ".address";
      if (plan.FieldBaseAt(name)) return "field_base" + to_string(name) + ".address";
      const auto& producer = *function.graph[name - 1].operation;
      if (producer.op == Op::kSub) return "prior_address" + to_string(name);
      return MemberName(producer.value, name);
    }
    if (binding.element_address) return "element" + to_string(name) + "_address";
    if (!plan.reading_calls.empty() &&
        ((binding.loaded_address && (binding.local || binding.initialize)) ||
         (!plan.open_call_base && binding.OwnsDefinition(name) &&
          function.graph[name - 1].operation->StackOffsetRead()))) {
      // Identify the original address operand at this read. A later
      // load through the same register can observe a different object.
      const auto& load = *function.graph[name - 1].operation;
      const auto delta = load.AccessDisplacement();
      const auto offset = static_cast<std::uint64_t>(delta);
      const auto base = load.memory.stack ? "sp" : "x" + to_string(load.left);
      return base + (delta < 0 ? "_minus_" : "_plus_") +
             to_string(delta < 0 ? 0 - offset : offset) + "_read" + to_string(name);
    }
    const bool frame_load = binding.OwnsDefinition(name) && !plan.frame.accesses.empty() &&
                            function.graph[name - 1].operation->op == Op::kLoad;
    if (frame_load && (!access || access->site != name - 1)) access = plan.frame.At(name - 1);
    if (binding.local && plan.stateful.named_result == name - 1 && !binding.loaded_address &&
        !binding.returned_address) return "result";
    const auto after_store = [](const native::FrameAccess& read) {
      return StackName(read.range.begin) + "_after_store" + to_string(read.reload_site) +
             "_read" + to_string(read.site + 1);
    };
    if (frame_load && access && access->reload == native::FrameAccess::Reload::kPossibleWrite)
      return after_store(*access);
    if (frame_load && access && access->reload == native::FrameAccess::Reload::kPriorRead) {
      const auto prior = access->reload_site;
      if (const auto* earlier = plan.frame.At(prior - 1);
          earlier && earlier->reload == native::FrameAccess::Reload::kPossibleWrite)
        return after_store(*earlier) + "_reread" + to_string(name);
      const auto& first = plan.scalars.bindings[prior - 1];
      const auto origin = first.loaded_address ? "loaded_address" : StackName(access->range.begin) + "_value";
      return origin + to_string(prior) + "_reread" + to_string(name);
    }
    if (binding.loaded_address) return "loaded_address" + to_string(name);
    if (binding.returned_address) return "returned_address" + to_string(name);
    if (frame_load && access) {
      if (const auto source = access->ReloadedLocal(); source && source < name) {
        const auto& original = plan.scalars.bindings[source - 1];
        if (!original.reuse_name && !original.member_address && !original.element_address &&
            !original.carried_address && !original.loaded_address && !original.returned_address)
          return "reloaded_" + VariableName(plan, source) + "_at" + to_string(name);
      }
      return StackName(access->range.begin) + "_value" + to_string(name);
    }
  }
  return VariableName(plan, name, true);
}

unsigned LocalWidth(const native::StructuredFunction& function, std::uint32_t name) {
  if (name > function.graph.size()) {
    if (function.layout.reading_calls.empty()) return 64;  // Helper output reference.
    return function.layout.scalars.call_outputs[name - function.graph.size() - 1].bits;
  }
  const auto& selection = function.layout.scalars.selection;
  if (selection.phi && name == selection.phi) return selection.phi_bits;
  const auto& binding = function.layout.scalars.bindings[name - 1];
  if (binding.entry_value) return 64;
  return binding.DefinitionBits(function.graph[name - 1].operation->bits);
}

// A joined value uses the widest contributing definition as its storage.
// Each consumer still reads its own architectural view.
string LocalRead(const native::StructuredFunction& function,
                 std::uint32_t definition, unsigned bits) {
  string value = LocalName(function, definition);
  const auto width = LocalWidth(function, definition);
  const auto container = bits < 32 ? 32u : bits;
  if (width != container)
    value = (container == 32 ? "u32(" : "u64(") + value + ")";
  if (bits < 32)
    value = "(" + value + " & " + to_string((1u << bits) - 1) + "u)";
  return value;
}

bool HasMemoryInput(const native::ControlLayout& layout, unsigned reg) {
  return reg < 8 && (layout.load_result || (layout.store_operand && layout.scalars.computed_store)) &&
         (layout.memory_parameters.scalar_inputs & (1u << reg));
}

string MemoryOperand(const artifact::MemoryParameters& inputs, unsigned reg, unsigned bits);

string Predicate(const Operation& o,
                 const native::StructuredFunction* function = nullptr,
                 std::size_t index = 0, std::uint32_t pending = 0, bool negate = false) {
  const auto* plan = function ? &function->layout.scalars : nullptr;
  const auto binding = plan && !plan->bindings.empty()
                           ? plan->bindings[index]
                           : native::ScalarBinding{};
  auto read = [&](unsigned reg, std::uint32_t definition, bool sign = false) {
    if (!definition && function && function->layout.stateful.Reads(index, reg)) {
      auto value = EntryValue(function->layout, reg, std::max(32u, o.bits));
      if (sign) return SignedView(o.bits, value);
      if (o.bits < 32) value = "(" + value + " & " + to_string((1u << o.bits) - 1) + "u)";
      return value;
    }
    if (!definition && function && o.left_view == native::RegisterView::kGeneral &&
        HasMemoryInput(function->layout, reg)) {
      auto value = MemoryOperand(function->layout.memory_parameters, reg, std::max(32u, o.bits));
      if (sign) return SignedView(o.bits, value);
      if (o.bits < 32) value = "(" + value + " & " + to_string((1u << o.bits) - 1) + "u)";
      return value;
    }
    if (sign)
      return SignedView(o.bits, definition ? LocalName(*function, definition)
                                           : ScalarStorage(plan, reg, pending));
    return definition ? LocalRead(*function, definition, o.bits)
                      : ReadBits(o.left_view, reg, o.bits, plan, pending);
  };
  if (o.op == Op::kCompareBranch) {
    const auto left = read(o.left, binding.left, !o.unsigned_integer);
    // Encoded immediates are nonnegative six-bit quantities.
    const auto right = !o.immediate ? read(o.right, binding.right, !o.unsigned_integer)
                       : o.unsigned_integer ? Constant(o.value, o.bits)
                                            : to_string(o.value);
    using Relation = native::IntegerRelation;
    switch (o.relation) {
      case Relation::kEqual:
        return left + (negate ? " != " : " == ") + right;
      case Relation::kNotEqual:
        return left + (negate ? " == " : " != ") + right;
      case Relation::kGreater:
        return left + (negate ? " <= " : " > ") + right;
      case Relation::kGreaterEqual:
        return left + (negate ? " < " : " >= ") + right;
      case Relation::kLess:
        return left + (negate ? " >= " : " < ") + right;
    }
  }
  if (o.op == Op::kLandingIs) return (negate ? "landing != " : "landing == ") + Constant(o.value, 64);
  if (o.op == Op::kFloatConditionalCompare || o.op == Op::kFloatSelect ||
      o.op == Op::kConditional || o.op == Op::kCompareAdd ||
      o.op == Op::kCompareSub || o.op == Op::kSelect ||
      o.op == Op::kSelectIncrement || o.op == Op::kSelectInvert ||
      o.op == Op::kSelectNegate) {
    constexpr const char* tests[] = {"s.z",
                                     "!s.z",
                                     "s.c",
                                     "!s.c",
                                     "s.n",
                                     "!s.n",
                                     "s.v",
                                     "!s.v",
                                     "s.c && !s.z",
                                     "!s.c || s.z",
                                     "s.n == s.v",
                                     "s.n != s.v",
                                     "!s.z && s.n == s.v",
                                     "s.z || s.n != s.v",
                                     "true",
                                     "true"};
    // AL and NV are both unconditional. Only 0..13 form inverse pairs.
    if (o.condition >= 14) return negate ? "false" : "true";
    return tests[o.condition ^ unsigned(negate)];
  }
  auto value = read(o.left, binding.left);
  if (o.op == Op::kBitClear || o.op == Op::kBitSet)
    value = "(" + value + " & " +
            Constant(std::uint64_t{1} << o.value, o.bits) + ")";
  const bool zero = o.op == Op::kBitClear || o.op == Op::kZero;
  return value + (zero != negate ? " == 0" : " != 0");
}

string PairName(std::size_t site) { return "pair_at_" + to_string(site + 1); }

string PairValue(const native::StructuredFunction& function,
                 const native::ScalarPlan::PairRead& pair, unsigned bits) {
  auto value = PairName(pair.producer) + "[" + to_string(pair.component) + "]";
  const auto& load = *function.graph[pair.producer].operation;
  // Both the local pair and the outer-scope snapshot hold memory
  // elements. Reconstruct the register before any wide use.
  if (bits == 64 && load.memory.bits == 32)
    value = load.memory.sign ? SignedView(load.memory.bits, value) : "u32(" + value + ")";
  return "u" + to_string(bits) + "(" + value + ")";
}

string ArithmeticRight(unsigned bits, const string& value, const string& distance) {
  return (bits == 32 ? "u32(" : "u64(") + SignedView(bits, value) + " >> " + distance + ")";
}

string Transfer(unsigned bits, native::BitField range, bool sign_extend, string field);

string ExtendOperand(unsigned bits, native::Extension extension, string value) {
  if (!extension.width) return value;
  return Transfer(bits, {0, 0, extension.width}, extension.sign, std::move(value));
}

// The producer and a proven consumer use the same unsigned word, even
// when the comparison subsequently interprets that word as signed.
string ShiftOperand(const Operation& op, string value) {
  if (!op.distance) return value;
  const auto distance = to_string(op.distance);
  // Extended arithmetic always shifts left after widening.
  switch (op.right_extension.width ? native::Shift::kLeft : op.shift) {
    case native::Shift::kLeft:
    case native::Shift::kRight:
      return "(" + value + (op.shift == native::Shift::kLeft ? " << " : " >> ") + distance + ")";
    case native::Shift::kArithmetic:
      return ArithmeticRight(op.bits, value, distance);
    case native::Shift::kRotate:
      return "std::rotr(" + value + ", " + distance + ")";
  }
  return value;
}

enum class PredicateContext { kDirect, kLeaf };
string ProvenPredicate(native::PredicateCursor& predicates, std::size_t site,
                       unsigned condition, PredicateContext context) {
  const auto& function = predicates.function;
  // MI/PL compare the signed *result* with zero, not the two inputs.
  constexpr const char* relations[] = {" == ", " != ", " >= ", " < ", " < ", " >= ",
                                       nullptr, nullptr, " > ", " <= ", " >= ", " < ", " > ", " <= "};
  if (condition < std::size(relations)) {
    const auto inputs = predicates.Inputs(site);
    auto group = [&](string test) {
      return context == PredicateContext::kLeaf ? "(" + test + ")" : std::move(test);
    };
    if (inputs.result_site || inputs.arithmetic_site) {
      const auto index = (inputs.result_site ? inputs.result_site : inputs.arithmetic_site) - 1;
      const auto& producer = *function.graph[index].operation;
      const auto bits = producer.bits;
      const bool logical = producer.op == Op::kAnd || producer.op == Op::kAndNot;
      if (logical) {
        // C and V are clear, so HS, VS and HI are false, and their
        // complements are true. GE/LT reduce to PL/MI respectively.
        if (condition == 2 || condition == 6 || condition == 8) return group("false");
        if (condition == 3 || condition == 7 || condition == 9) return group("true");
      } else if (!relations[condition]) {
        return {};
      }
      if (inputs.result_site) {
        if (condition <= 1 && inputs.result_name)
          return group(LocalName(function, inputs.result_name) + relations[condition] + "0");
        auto value = inputs.result_name ? LocalRead(function, inputs.result_name, bits)
                                        : Reg(producer.dst, bits);
        if (condition > 1) value = SignedView(bits, value);
        return group(value + relations[condition] + "0");
      }
      const auto& bindings = function.layout.scalars.bindings;
      const auto binding = bindings.empty() ? native::ScalarBinding{} : bindings[index];
      auto operand = [&](unsigned reg, std::uint32_t name) {
        if (name) return LocalRead(function, name, bits);
        if (const auto* pair = function.layout.scalars.PairOperand(index, reg))
          return PairValue(function, *pair, bits);
        if (reg < 32 && (inputs.state_inputs & (std::uint32_t{1} << reg))) return Reg(reg, bits);
        return reg == kRegisters.zero ? Constant(0, bits) : EntryValue(function.layout, reg, bits);
      };
      auto left = operand(producer.left, binding.left);
      auto right = producer.immediate ? Constant(producer.value, bits)
          : ShiftOperand(producer, ExtendOperand(bits, producer.right_extension,
                                                operand(producer.right, binding.right)));
      if (logical) {
        if (producer.op == Op::kAndNot) right = "~" + right;
        auto result = "(" + left + " & " + right + ")";
        if (condition > 1) result = SignedView(bits, result);
        return group(result + relations[condition] + "0");
      }
      if (condition == 4 || condition == 5) {
        // Wrap in the original unsigned word before observing its sign.
        const auto result = left + (producer.op == Op::kAdd ? " + " : " - ") + right;
        return group(SignedView(bits, result) + relations[condition] + "0");
      }
      if (producer.op == Op::kAdd) {
        const auto maximum = bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
        const auto value = producer.value & maximum;
        if (condition >= 8) {
          // Signed GE is a > -b-1, representable as ~b even for MIN.
          // Strict GT needs -b itself. For b == MIN it is impossible,
          // just as unsigned HI cannot carry past zero when b == 0.
          const bool sign = condition >= 10;
          const bool inverse = condition & 1;
          const auto boundary = sign ? std::uint64_t{1} << (bits - 1) : 0;
          if (sign) left = SignedView(bits, left);
          if (producer.immediate) {
            if (value == boundary) return group(inverse ? "true" : "false");
            const auto limit = -value & maximum;
            if (!sign) return group(left + relations[condition] + Constant(limit, bits));
            // MIN was excluded above, so the magnitude fits a signed literal.
            const auto literal = bits == 32 ? to_string(static_cast<std::int32_t>(limit))
                                            : to_string(static_cast<std::int64_t>(limit)) + "ll";
            return group(left + relations[condition] + literal);
          }
          const auto comparison = inverse ? " <= " : " > ";
          if (condition == 10 || condition == 11)
            return group(left + comparison + SignedView(bits, "~" + right));
          auto limit = "(" + Constant(0, bits) + " - " + right + ")";
          if (sign) limit = SignedView(bits, limit);
          return group(right + (inverse ? " == " : " != ") + Constant(boundary, bits) +
                       (inverse ? " || " : " && ") + left + comparison + limit);
        }
        // For N-bit unsigned addition, Z iff a == -b (mod 2^N) and
        // C iff a > MAX - b. Never repeat the addition or widen it to
        // the consumer's width. The original NZCV write stays observable.
        const bool carry = condition >= 2;
        const auto comparison = carry ? (condition == 2 ? " > " : " <= ") : relations[condition];
        if (producer.immediate) {
          if (carry && !value) return condition == 2 ? "false" : "true";
          const auto limit = carry ? maximum - value : (-value & maximum);
          return group(left + comparison + Constant(limit, bits));
        }
        const auto zero = Constant(0, bits);
        return group(left + comparison + "(" + (carry ? "~" : "") + zero + " - " + right + ")");
      }
      if (condition >= 10) {
        left = SignedView(bits, left);
        right = SignedView(bits, right);
      }
      return group(left + relations[condition] + right);
    }
  }
  return {};
}

string BranchPredicate(native::PredicateCursor& predicates, std::size_t site,
                       bool negate = false, std::uint32_t pending = 0,
                       PredicateContext context = PredicateContext::kDirect) {
  const auto& function = predicates.function;
  const auto& op = *function.graph[site].operation;
  auto proven = ProvenPredicate(predicates, site, op.condition ^ unsigned(negate), context);
  if (!proven.empty()) return proven;
  auto test = Predicate(op, &function, site, pending, negate);
  return context == PredicateContext::kDirect ? std::move(test) : "(" + test + ")";
}

// C is unsigned overflow for addition and no borrow for subtraction.
// The source comparison controls the width, independently of ADC/SBC.
string CarryPredicate(native::PredicateCursor& predicates, std::size_t site, bool borrow = false) {
  return ProvenPredicate(predicates, site, borrow ? 3u : 2u, PredicateContext::kLeaf);
}

// A guard is oriented toward fallthrough. Inverting every leaf and
// connective selects the jump arm without changing evaluation order.
void AppendPredicate(string& line, native::PredicateCursor& predicates,
                     std::size_t& i, bool invert, std::uint32_t pending = 0,
                     PredicateContext context = PredicateContext::kLeaf,
                     OpenStateChecks* checks = nullptr) {
  for (;;) {
    const auto& leaf = predicates.function.layout.points[i];
    if (leaf.grouping > 0) line.append(leaf.grouping, '(');
    line += BranchPredicate(predicates, i, leaf.negated != invert, pending, context);
    if (leaf.grouping < 0) line.append(-leaf.grouping, ')');
    if (leaf.after == native::PredicateJoin::kLeaf) return;
    line += ((leaf.after == native::PredicateJoin::kAnd) != invert) ? " && " : " || ";
    ++i;
    if (checks) checks->Record(i);
  }
}

string Transfer(unsigned bits, native::BitField range, bool sign_extend,
                string field) {
  const auto [source, destination, width] = range;
  if (width == bits) return field;
  if (source) field = "(" + field + " >> " + to_string(source) + ")";
  const bool extend = sign_extend && width + destination < bits;
  if (auto view = extend ? SignedView(width, field) : string{}; !view.empty()) {
    // Widen before shifting or multiplying. Doing the arithmetic in
    // the signed type would lose the machine's modular semantics.
    field = (bits == 32 ? "u32(" : "u64(") + view + ")";
  } else {
    // An unsigned shift already discards everything above the field
    // when its last bit lands at the top of the destination word.
    if (source + width != bits && destination + width != bits) {
      const auto mask = (std::uint64_t{1} << width) - 1;
      field = "(" + field + " & " + Constant(mask, bits) + ")";
    }
    if (extend) {
      // Arbitrary-width fields have no corresponding host integer type.
      auto sign = Constant(std::uint64_t{1} << (width - 1), bits);
      field = "((" + field + " ^ " + sign + ") - " + sign + ")";
    }
  }
  if (destination) field = "(" + field + " << " + to_string(destination) + ")";
  return field;
}

string FieldExpression(const Operation& op, const string& input,
                       const string& previous) {
  const auto [source, destination, width] = op.field;
  if (width == op.bits) return input;
  auto field = Transfer(op.bits, op.field, op.op == Op::kSignedField, input);
  const auto mask = (std::uint64_t{1} << width) - 1;
  if (op.op == Op::kMergeField)
    return "(" + previous + " & ~" +
           Constant(mask << destination, op.bits) + ") | " + field;
  return field;
}

enum class AssignmentForm { kStatement, kExpression, kAtDefinition };

string Expression(const Operation& o, string left, const string& right,
                  const string& accumulator, native::PredicateCursor& predicates,
                  std::size_t site, AssignmentForm form) {
  auto binary = [&](const string& fn) {
    return fn + "(" + left + ", " + right + ")";
  };
  switch (o.op) {
    case Op::kConstant:
      return Constant(o.value, o.bits);
    case Op::kInsert:
      return "(" + left + " & ~" +
             Constant(std::uint64_t{65535} << o.distance, o.bits) + ") | " +
             Constant(o.value, o.bits);
    case Op::kStackAddress:
      return left + (o.subtract_offset ? " - " : " + ") + right;
    case Op::kAddCarry:
    case Op::kSubCarry: {
      const bool subtract = o.op == Op::kSubCarry;
      const auto condition = form == AssignmentForm::kAtDefinition
                                 ? string{} : CarryPredicate(predicates, site, subtract);
      if (condition.empty()) return left + (subtract ? " + ~" : " + ") + right + " + s.c";
      const auto sign = subtract ? " - " : " + ";
      return std::move(left) + sign + right + sign + condition;
    }
    case Op::kAdd:
      return std::move(left) + " + " + right;
    case Op::kSub:
      return std::move(left) + " - " + right;
    case Op::kSetIndexedBit: {
      const auto bit = Transfer(o.bits, o.field, false, left);
      const auto flag = "(" + Constant(1, o.bits) + " << " + bit + ")";
      return o.right == kRegisters.zero ? flag : right + " | " + flag;
    }
    case Op::kAnd:
      return std::move(left) + " & " + right;
    case Op::kOr:
      return o.left == kRegisters.zero ? right : std::move(left) + " | " + right;
    case Op::kXor:
      return std::move(left) + " ^ " + right;
    case Op::kAndNot:
      return left + " & ~" + right;
    case Op::kOrNot:
      return left + " | ~" + right;
    case Op::kXorNot:
      return left + " ^ ~" + right;
    case Op::kMultiplyAdd:
      if (o.extra == kRegisters.zero) return std::move(left) + " * " + right;
      return accumulator + " + " + left + " * " + right;
    case Op::kMultiplySub:
      return accumulator + " - " + left + " * " + right;
    case Op::kSignedMultiplyHigh:
      return binary("signed_multiply_high");
    case Op::kUnsignedMultiplyHigh:
      return binary("unsigned_multiply_high");
    case Op::kUDiv:
      return right + " == 0 ? " + Constant(0, o.bits) + " : " + left + " / " +
             right;
    case Op::kSDiv:
      return binary("sdiv_wrap_zero");
    case Op::kLsl:
      return std::move(left) + " << (" + right + " & " + to_string(o.bits - 1) + ")";
    case Op::kLsr:
      return std::move(left) + " >> (" + right + " & " + to_string(o.bits - 1) + ")";
    case Op::kAsr:
      return ArithmeticRight(o.bits, left, "(" + right + " & " + to_string(o.bits - 1) + ")");
    case Op::kRor:
      if (o.immediate)
        return "std::rotr(" + left + ", " + to_string(o.value & (o.bits - 1)) + ")";
      return "std::rotr(" + left + ", int(" + right + " & " + to_string(o.bits - 1) + "))";
    case Op::kUnsignedField:
    case Op::kSignedField:
    case Op::kMergeField:
      if (o.ArithmeticRightImmediate())
        return ArithmeticRight(o.bits, left, to_string(o.field.source));
      return FieldExpression(o, left, right);
    case Op::kExtractPair:
      if (!o.symbolic_pc && !o.value) return right;
      return "(" + left + " << " + to_string(o.bits - o.value) + ") | (" +
             right + " >> " + to_string(o.value) + ")";
    case Op::kSelect:
    case Op::kSelectIncrement:
    case Op::kSelectInvert:
    case Op::kSelectNegate: {
      auto alternative = right;
      if (o.op == Op::kSelectIncrement)
        alternative += " + " + Constant(1, o.bits);
      if (o.op == Op::kSelectInvert) alternative = "~" + right;
      if (o.op == Op::kSelectNegate)
        alternative = Constant(0, o.bits) + " - " + right;
      const auto test = form == AssignmentForm::kAtDefinition ? Predicate(o)
                                                              : BranchPredicate(predicates, site);
      return "(" + test + ") ? " + left + " : " + alternative;
    }
    case Op::kCtz:
      return "ctz(" + left + ")";
    case Op::kClz:
      return "clz(" + left + ")";
    case Op::kCrc32:
    case Op::kCrc32Castagnoli:
      return binary(
          string(o.op == Op::kCrc32 ? "crc32_update" : "crc32c_update") + "<" +
          to_string(o.source_bits) + ">");
    case Op::kRbit:
      return "reverse_bits(" + left + ")";
    case Op::kReverse16:
      return "reverse_bytes_per_16(" + left + ")";
    case Op::kReverse32:
      return "reverse_bytes_per_32(" + left + ")";
    case Op::kCountLeadingSign:
      return "count_leading_sign_bits(" + left + ")";
    case Op::kRev:
      return "byteswap(" + left + ")";
    case Op::kAbs:
      return "abs_wrap(" + left + ")";
    case Op::kPopcount:
      return "popcount(" + left + ")";
    case Op::kMaxSigned:
      return binary("signed_max");
    case Op::kMaxUnsigned:
      return binary("unsigned_max");
    case Op::kMinSigned:
      return binary("signed_min");
    case Op::kMinUnsigned:
      return binary("unsigned_min");
    default:
      return {};
  }
}

using native::Adjusted;

string EntryIndexName(unsigned reg, unsigned bits) {
  auto name = "entry_index" + to_string(reg);
  return bits == 32 ? "u32(" + name + ")" : name;
}

string MemoryIndex(const Operation& op, string raw_index) {
  return Transfer(64, {0, 0, op.right_extension.width}, op.right_extension.sign,
                  raw_index.empty() ? Reg(op.right, 64) : std::move(raw_index));
}

string IndexedAddress(const Operation& op, string base, string raw_index = {}) {
  if (op.right == kRegisters.zero) return base;
  auto index = MemoryIndex(op, std::move(raw_index));
  if (op.distance)
    index = "(" + index + " << " + to_string(op.distance) + ")";
  return base + (op.subtract_offset ? " - " : " + ") + index;
}

string OpenAddress(std::uint64_t linked, bool rebased) {
  auto address = Constant(linked, 64);
  return rebased ? "(image_bias + " + address + ")" : address;
}

string ProgramAddress(const Operation& op, std::size_t offset,
                      std::optional<std::uint64_t> linked_entry = {},
                      std::optional<std::int64_t> displacement = {}) {
  if (!op.symbolic_pc) return Constant(op.value, 64);
  auto address = linked_entry ? OpenAddress(*linked_entry, true)
                              : "s.function_address(" + to_string(op.value) + ")";
  if (offset) address = "(" + address + " + " + Constant(offset, 64) + ")";
  if (op.op == Op::kCall || op.op == Op::kTailCall) return address;
  if (op.distance)
    address =
        "(" + address + " & " + Constant(UINT64_MAX << op.distance, 64) + ")";
  return Adjusted(address, displacement.value_or(op.displacement));
}

string PreparedExpression(const native::StructuredFunction& function,
                          const native::ReadingOrigins::PreparedValue& value, unsigned bits) {
  if (!value.anchor_site) return Constant(value.value, bits);
  const auto& anchor = function.graph[*value.anchor_site];
  if (anchor.operation->DerivesFrameAddress())
    return Adjusted("s.sp", std::bit_cast<std::int64_t>(value.value));
  return ProgramAddress(*anchor.operation, anchor.Word(*value.anchor_site) * 4, {},
                        std::bit_cast<std::int64_t>(value.value));
}

// Only residual gotos can bypass initialization. They are emitted in
// physical order, so their furthest target proves whether a jump crosses
// this declaration. Structured transfers never add a raw label.
struct PairLoads {
  std::size_t emitted = 0;
  std::size_t jump_end = 0;

  template <class Assign>
  string Read(std::size_t site, string call, bool first, bool second, Assign assign,
              bool named = false) {
    ++emitted;
    const auto name = named ? PairName(site) : emitted == 1 ? "pair" : "pair" + to_string(emitted);
    // A named result already has a proved lexical lifetime. An outer
    // jump leaving that scope must not hide it from its consumers.
    const bool scoped = !named && site < jump_end;
    const auto line = scoped ? "\n    " : "\n  ";
    // Reuse the load buffer. Append the two publications in architectural
    // order, without constructing a second copy of the memory expression.
    call.insert(0, " = ");
    call.insert(0, name);
    call.insert(0, scoped ? "{\n    const auto " : "const auto ");
    call += ';';
    if (first) {
      call += line;
      call += assign(0, name + "[0]");
    }
    if (second) {
      call += line;
      call += assign(1, name + "[1]");
    }
    if (scoped) call += "\n  }";
    return call;
  }
};

string SystemAccessStatement(const Operation& op, std::size_t site, PairLoads& pairs) {
  if (op.op == Op::kWriteProcessorState)
    return "s.write_processor_state(" + to_string(op.value >> 4) + ", " +
           to_string(op.value & 15) + ");";

  // Preserve the register number as well as the operand. Some selectors
  // constrain Rt, and a trap syndrome can identify the encoded register.
  const bool read = op.op == Op::kSystemRead || op.op == Op::kSystemReadPair ||
                    op.op == Op::kSystemInstructionResult;
  const auto rt = read ? op.dst : op.left;
  if (op.op == Op::kSystemRead || op.op == Op::kSystemWrite) {
    const auto* reg = DataRegister(op.value);
    if (!reg || (!read && !reg->writable)) return {};
    const auto args = string(reg->name) + "(" + to_string(rt);
    if (!read) return "s.write_" + args + ", " + Reg(rt, 64) + ");";
    const auto call = "s.read_" + args + ");";
    return rt == kRegisters.zero ? call : Reg(rt, 64) + " = " + call;
  }
  const auto args = to_string(op.value) + ", " + to_string(rt);
  if (op.op == Op::kSystemReadPair) {
    // Evaluate both halves before committing either register.
    return pairs.Read(site, "s.read_system_pair(" + args + ")", true, true,
                      [&](unsigned half, const string& value) {
                        return Reg(half ? op.SecondResult() : rt, 64) + " = " + value + ";";
                      });
  }
  if (op.op == Op::kSystemInstructionResult) {
    const auto call = "s.system_result(" + args + ");";
    return rt == kRegisters.zero ? call : Reg(rt, 64) + " = " + call;
  }
  const auto first = args + ", " + Reg(rt, 64);
  if (op.op == Op::kSystemInstruction) return "s.system_instruction(" + first + ");";
  const string method = op.op == Op::kSystemWritePair ? "s.write_system_pair("
                                                      : "s.system_instruction_pair(";
  return method + first + ", " + Reg(op.right, 64) + ");";
}

string SystemStatement(const Operation& op) {
  switch (op.op) {
    case Op::kWaitEvent:
      return "s.wait_for_event();";
    case Op::kWaitInterrupt:
      return "s.wait_for_interrupt();";
    case Op::kWaitEventTimed:
      return "s.wait_for_event_until(" + Reg(op.left, 64) + ");";
    case Op::kWaitInterruptTimed:
      return "s.wait_for_interrupt_until(" + Reg(op.left, 64) + ");";
    case Op::kBranchTargetIdentification:
      return "s.branch_target_identification(" + to_string(op.value) + ");";
    case Op::kClearBranchHistory:
      return "s.clear_branch_history();";
    case Op::kSharedUpdateHint:
      return "s.shared_update_hint(" + to_string(op.value) + ");";
    case Op::kStorePriorityHint:
      return "s.store_priority_hint();";
    case Op::kStoreSharedHint:
      return "s.store_shared_hint(" + to_string(op.value) + ");";
    case Op::kErrorSyncBarrier:
      return "s.error_sync_barrier();";
    case Op::kGuardedStackBarrier:
      return "s.guarded_stack_barrier();";
    case Op::kProfileSyncBarrier:
      return "s.profile_sync_barrier();";
    case Op::kTraceSyncBarrier:
      return "s.trace_sync_barrier();";
    case Op::kDataSyncBarrierNonXS:
      return "s.data_sync_barrier_non_xs(" + to_string(op.value) + ");";
    default:
      break;
  }
  if (op.op == Op::kConsumptionOfSpeculativeDataBarrier)
    return "s.consumption_of_speculative_data_barrier();";
  if (op.op == Op::kDataGatheringHint) return "s.data_gathering_hint();";
  if (op.op == Op::kInstructionSyncBarrier)
    return "s.instruction_sync_barrier();";
  if (op.op == Op::kSpeculationBarrier) return "s.speculation_barrier();";
  if (op.op == Op::kDataSyncBarrier && op.value == 0)
    return "s.speculative_store_bypass_barrier();";
  if (op.op == Op::kDataSyncBarrier && op.value == 4)
    return "s.physical_speculative_store_bypass_barrier();";
  constexpr const char* domains[] = {"OuterShareable", "NonShareable",
                                     "InnerShareable", "FullSystem"};
  constexpr const char* types[] = {"Reserved", "Reads", "Writes", "All"};
  string call = op.op == Op::kDataSyncBarrier ? "s.data_sync_barrier("
                                              : "s.data_memory_barrier(";
  return call + "BarrierDomain::" + domains[(op.value >> 2) & 3] +
         ", BarrierAccess::" + types[op.value & 3] + ");";
}

string SlotAddress(std::int64_t offset) {
  return StackName(offset) + "_address";
}

string InputAddress(unsigned reg) { return "address" + to_string(reg); }
string ElementAddress(unsigned reg) {
  return "record" + to_string(reg) + ".address";
}

std::int64_t SubobjectOrigin(const native::ControlLayout& plan, std::optional<std::size_t> parent) {
  return parent ? plan.subobjects[*parent].displacement : 0;
}

string ChildName(const native::ControlLayout& plan, const artifact::SubobjectLayout& view) {
  return "child_" + to_string(view.displacement - SubobjectOrigin(plan, view.parent));
}

string RecordName(const native::ControlLayout& plan, unsigned base,
                  std::optional<std::size_t> parent) {
  string name = "record" + to_string(base);
  if (!parent) return name;
  if (!plan.subobjects[*parent].parent)
    return name + "." + ChildName(plan, plan.subobjects[*parent]);
  std::vector<std::size_t> path;
  while (parent) {
    path.push_back(*parent);
    parent = plan.subobjects[*parent].parent;
  }
  for (auto it = path.rbegin(); it != path.rend(); ++it)
    name += "." + ChildName(plan, plan.subobjects[*it]);
  return name;
}

string SubobjectAddress(const native::ControlLayout& plan, std::size_t view) {
  return RecordName(plan, plan.subobjects[view].base, view) + ".address";
}

// The path is type information. Only one original SSA operand is read,
// even when several enclosing views contribute to the displacement.
string DeclareSubobject(const native::ControlLayout& plan, const native::SubobjectUse& use,
                        const string& operand) {
  string text = "const abcd::native::GuestSubobject<";
  const auto* node = &plan.subobjects[use.view];
  if (!node->parent) {
    text += to_string(node->displacement);
  } else {
    std::vector<std::int64_t> offsets;
    while (node->parent) {
      const auto* parent = &plan.subobjects[*node->parent];
      offsets.push_back(node->displacement - parent->displacement);
      node = parent;
    }
    text += to_string(node->displacement);
    for (auto it = offsets.rbegin(); it != offsets.rend(); ++it)
      text += ", " + to_string(*it);
  }
  return text + "> " + ChildValue(use.site + 1) + "{" + operand + "};";
}

string FieldName(const native::ControlLayout& plan, const artifact::AddressField& field) {
  std::optional<std::size_t> parent;
  if (!plan.field_parents.empty())
    parent = plan.field_parents[&field - plan.address_fields.data()];
  return RecordName(plan, field.base, parent) + ".field_" +
         to_string(field.displacement - SubobjectOrigin(plan, parent));
}

string InputIndex(unsigned reg) { return "index" + to_string(reg); }

// A shared X operand needs the whole slot. AddressExpression still applies
// the encoded W extension independently of the parameter's storage width.
unsigned MemoryIndexBits(const artifact::MemoryParameters& inputs) {
  return inputs.index_width && (inputs.wide_inputs & (1u << inputs.index))
             ? 64u : inputs.index_width;
}

string MemoryOperand(const artifact::MemoryParameters& inputs, unsigned reg, unsigned bits) {
  const bool base = reg == inputs.base;
  const bool index = inputs.index_width && reg == inputs.index;
  auto value = base ? InputAddress(reg) : index ? InputIndex(reg) : "input" + to_string(reg);
  const bool wide = base || (index ? MemoryIndexBits(inputs) == 64
                                   : (inputs.wide_inputs & (1u << reg)) != 0);
  // A signed W index is an unsigned bit pattern in integer expressions.
  if (bits == 32 && (wide || (index && inputs.signed_index))) return "u32(" + value + ")";
  if (bits == 64 && !wide) return "u64(u32(" + value + "))";
  return value;
}

string IndexExpression(const artifact::AddressIndex& term) {
  auto index = InputIndex(term.input);
  if (term.width == 32 && !term.sign)
    return "u64(u32(" + index + "))";
  return Transfer(64, {0, 0, term.width}, term.sign, std::move(index));
}

string AddressExpression(unsigned input, const artifact::AddressIndex& term) {
  auto address = InputAddress(input);
  if (!term.width) return address;
  auto index = IndexExpression(term);
  if (term.Stride() != 1)
    index += " * " + Constant(term.Stride(), 64);
  return address + (term.Subtract() ? " - " : " + ") + index;
}

string Subscript(unsigned input, const artifact::AddressIndex& term, string index) {
  return "array" + to_string(input) + "[" + (term.Subtract() ? "0ull - " : "") + index + "]";
}

string Subscript(const native::ControlLayout& plan, unsigned input, const artifact::AddressIndex& term) {
  // operator[] widens an unsigned word itself. Keep explicit truncation for
  // a wide entry snapshot, including an index shared with an address.
  const auto bit = 1u << term.input;
  const bool word = term.width == 32 && !term.sign &&
      ((plan.load_result && MemoryIndexBits(plan.memory_parameters) == 32) ||
       (plan.stateful.signature.result_bits && (plan.stateful.roles.indices & bit) &&
        !(plan.stateful.roles.addresses & bit) &&
        plan.stateful.signature.ParameterBits(term.input) == 32));
  return Subscript(input, term, word ? InputIndex(term.input) : IndexExpression(term));
}

string EntryElement(unsigned base, std::size_t selection = 0) {
  auto name = "element" + to_string(base);
  if (selection) name += "_" + to_string(selection);
  return name;
}

string StrideLiteral(std::uint64_t stride) {
  return to_string(stride) + (stride > INT64_MAX ? "ull" : "");
}

string ArrayType(std::uint64_t stride, const string& element = {}) {
  auto type = "abcd::native::AddressArray<" + StrideLiteral(stride);
  if (!element.empty()) type += ", " + element;
  return type + ">";
}

string DeclareArray(unsigned base, std::uint64_t stride, const string& element = {}) {
  return "  const " + ArrayType(stride, element) + " array" +
         to_string(base) + "{" + InputAddress(base) + "};\n";
}

string LoadedFieldName(std::size_t definition, const Operation& op) {
  if (op.memory.stack) return "sp_slot_" + to_string(op.AccessDisplacement());
  if (op.AccessDisplacement() < 0)
    return "base" + to_string(definition) + "_minus_" +
           to_string(0 - static_cast<std::uint64_t>(op.AccessDisplacement()));
  return "read" + to_string(definition) + "_field_" + to_string(op.AccessDisplacement());
}

using native::FieldType;

string FieldArrayType(std::uint64_t stride, unsigned bits, bool address) {
  return !address && stride == bits / 8 ? "abcd::native::GuestArray<" + to_string(bits) + ">"
      : ArrayType(stride, FieldType(bits, address));
}

string DeclareFieldArray(std::uint64_t stride, unsigned bits, const string& name, const string& origin,
                         bool address = false) {
  const auto type = FieldArrayType(stride, bits, address);
  return "  const " + type + " " + name + "{" + origin + "};\n";
}

using native::FieldIdentifier;

string ReloadViewName(const native::StructuredFunction& function, std::size_t load) {
  const auto& bindings = function.layout.scalars.bindings;
  const auto base = bindings[load].right;
  const auto& op = *function.graph[load].operation;
  if (!base && !op.memory.stack) return "View_frame_" + FieldIdentifier(op.AccessDisplacement());
  if (bindings[load].response_field && base > bindings.size())
    return "View_" + VariableName(function.layout, base) + "_" + FieldIdentifier(op.AccessDisplacement());
  return "View_" + LoadedFieldName(base, op);
}

using native::AppendField;

template<class Field>
void DeclareField(string& body, string& values, const string& origin,
                  const Field& field, std::int64_t parent, std::size_t indent) {
  body.append(indent, ' ');
  AppendField(body, field.bits, field.displacement - parent, origin.empty(), field.uses.address);
  if (origin.empty()) return;
  if (!values.empty()) values += ", ";
  values += "{" + Adjusted(origin, field.displacement) + "}";
}

// Sparse views can have siblings inside their observed span. Merge the
// two sorted streams into each owner's declaration order, then emit both
// the type and its aggregate initializer in the same iterative traversal.
void DeclareNested(string& body, string& values, const native::ControlLayout& plan,
                   const string& origin, std::span<const artifact::AddressField> fields,
                   std::span<const artifact::SubobjectLayout> views) {
  struct Member {
    const artifact::AddressField* field;
    std::size_t child;
  };
  const auto start = static_cast<std::size_t>(views.data() - plan.subobjects.data());
  const auto slot = [start](std::optional<std::size_t> id) { return id ? *id - start + 1 : 0; };
  std::vector<std::vector<Member>> members(views.size() + 1);
  auto field = fields.begin();
  for (std::size_t i = 0; i <= views.size(); ++i) {
    while (field != fields.end() && (i == views.size() || field->displacement < views[i].displacement)) {
      const auto parent = plan.field_parents[&*field - plan.address_fields.data()];
      members[slot(parent)].push_back({&*field, 0});
      ++field;
    }
    if (i < views.size() && views[i].rendered)
      members[slot(views[i].parent)].push_back({nullptr, i + 1});
  }
  struct Level { std::size_t owner, next; };
  std::vector<Level> stack{{0, 0}};
  while (!stack.empty()) {
    auto& [owner, next] = stack.back();
    const auto indent = stack.size() * 2 + 2;
    if (next == members[owner].size()) {
      if (owner) {
        body.append(indent - 2, ' ');
        const auto& child = views[owner - 1];
        body += "} " + ChildName(plan, child);
        if (origin.empty()) {
          const auto offset = child.displacement - SubobjectOrigin(plan, child.parent);
          body += "{" + Adjusted("address", offset) + "}";
        } else {
          values += "}";
        }
        body += ";\n";
      }
      stack.pop_back();
      continue;
    }
    const auto& member = members[owner][next++];
    if (member.field) {
      const auto parent = owner ? views[owner - 1].displacement : 0;
      DeclareField(body, values, origin, *member.field, parent, indent);
    } else {
      body.append(indent, ' ');
      body += "struct {\n";
      body.append(indent + 2, ' ');
      body += "u64 address;\n";
      if (!origin.empty()) {
        if (!values.empty()) values += ", ";
        values += "{" + Adjusted(origin, views[member.child - 1].displacement);
      }
      stack.push_back({member.child, 0});
    }
  }
}

// Only pure guest address arithmetic can move into the prologue. Keep all
// loads, stores, privilege checks and writebacks at their original sites.
void DeclareAddressViews(string& body, const native::ControlLayout& plan,
                         artifact::RecordInterface* parameters = nullptr) {
  if (plan.scalar_fields) {
    for (const auto& shape : plan.parameter_layouts) {
      if (!(plan.scalar_fields & (1u << shape.base))) continue;
      const auto& field = shape.members->front();
      body += "  const " + FieldType(field.bits, field.uses.address) + " field" +
              to_string(shape.base) + "{" + Adjusted(InputAddress(shape.base), field.displacement) + "};\n";
    }
  }
  if (auto remaining = plan.element_arrays) {
    for (const auto& access : plan.indexed_accesses) {
      if (remaining & (1u << access.base)) {
        if (access.displacement) {
          const auto type = "InputElement" + to_string(access.base);
          body += "  struct " + type + " {\n    u64 address;\n    ";
          AppendField(body, access.element_bits, access.displacement, true);
          body += "  };\n" + DeclareArray(access.base, access.index.Stride(), type);
        } else {
          body += DeclareFieldArray(access.index.Stride(), access.element_bits,
                                    "array" + to_string(access.base), InputAddress(access.base));
        }
        if (plan.shared_elements & (1u << access.base))
          body += "  const auto " + EntryElement(access.base) + " = " +
                  Subscript(plan, access.base, access.index) + ";\n";
        remaining &= ~(1u << access.base);
        if (!remaining) break;
      }
    }
  }
  std::size_t selection = 0;
  for (const auto slot : plan.repeated_elements) {
    const auto& access = plan.indexed_accesses[slot];
    body += "  const auto " + EntryElement(access.base, ++selection) + " = " +
            Subscript(plan, access.base, access.index) + ";\n";
  }
  if (plan.address_fields.empty()) return;
  const auto owners = plan.SharedRecordOwners();
  // Only lift a complete group of fixed parameter views. Other projections
  // keep their original independently verified entry and address bindings.
  if (parameters) {
    std::uint32_t shared = 0;
    for (unsigned slot = 0; slot < owners.size(); ++slot)
      if (owners[slot]) shared |= 1u << slot;
    if (!shared || shared != plan.addresses.Registers()) parameters = nullptr;
  }
  std::span<const artifact::AddressField> rest = plan.address_fields;
  std::span<const artifact::SubobjectLayout> children = plan.subobjects;
  while (!rest.empty()) {
    const auto& first = rest.front();
    const auto base = first.base;
    const unsigned owner = base < owners.size() ? owners[base] : 0;
    const auto type = owner ? "InputRecord" + to_string(owner - 1)
                    : first.index.width ? "InputElement" + to_string(base) : string{};
    const bool reuse = owner && owner != base + 1;
    // Named views derive field addresses from the particular instance.
    const auto origin = type.empty() ? InputAddress(base) : string{};
    if (!reuse) body += type.empty() ? "  const struct {\n" : "  struct " + type + " {\n    u64 address;\n";
    string values;
    while (!children.empty() && children.front().base < base) children = children.subspan(1);
    std::size_t count = 0;
    while (count < children.size() && children[count].base == base) ++count;
    const auto views = children.first(count);
    children = children.subspan(count);
    if (std::ranges::any_of(views, &artifact::SubobjectLayout::rendered)) {
      const auto group = rest;
      do {
        rest = rest.subspan(1);
      } while (!rest.empty() && rest.front().base == base);
      DeclareNested(body, values, plan, origin, group.first(group.size() - rest.size()), views);
    } else {
      do {
        if (!reuse) DeclareField(body, values, origin, rest.front(), 0, 4);
        rest = rest.subspan(1);
      } while (!rest.empty() && rest.front().base == base);
    }
    if (owner) {
      if (!reuse) body += "  };\n";
      if (parameters) parameters->inputs.push_back({base, owner - 1});
      else body += "  const " + type + " record" + to_string(base) + "{" + InputAddress(base) + "};\n";
    } else if (first.index.width) {
      body += "  };\n";
      body += DeclareArray(base, first.index.Stride(), type);
      body += "  const auto record" + to_string(base) + " = " + Subscript(plan, base, first.index) + ";\n";
    } else {
      body += "  } record" + to_string(base) + "{" + values + "};\n";
    }
  }
}

const artifact::PointeeLayout* PointeeAt(const native::ControlLayout& plan, std::size_t definition) {
  const auto& layouts = plan.pointee_layouts;
  const auto found = std::ranges::lower_bound(layouts, definition, {}, &artifact::PointeeLayout::definition);
  return found != layouts.end() && found->definition == definition ? &*found : nullptr;
}

string RecordName(std::size_t definition) {
  return "pointee" + to_string(definition / 4 + 1);
}

string ElementArrayName(std::size_t definition) {
  return "elements" + to_string(definition / 4 + 1);
}

string PointeeName(const artifact::PointeeLayout& layout) {
  if (layout.ScalarCell()) return "cell" + to_string(layout.definition / 4 + 1);
  return layout.stride ? ElementArrayName(layout.definition) : RecordName(layout.definition);
}

string JoinedType(const artifact::JoinedPointee& layout) {
  return "JoinedRecord" + to_string(layout.accesses.front().offset / 4 + 1);
}

string JoinedArrayType(const artifact::JoinedPointee& layout) {
  if (!layout.LeadingField()) return ArrayType(layout.stride, JoinedType(layout));
  const auto& member = layout.members.front();
  return FieldArrayType(layout.stride, member.bits, member.uses.address);
}

// Reuse only the exact typed definition at the preceding dimension.
// A copy or a different lexical owner still supplies a valid raw base.
string SliceExpression(const native::ControlLayout& plan, const artifact::JoinedPointee& view,
                       std::size_t level, std::size_t definition, const string& base) {
  if (level) {
    const auto* parent = SliceAt(plan, definition);
    if (parent && &plan.joined_pointees[parent->layout] == &view && parent->level + 1 == level)
      return SliceName(definition);
  }
  string type;
  for (auto i = level; i < view.slices.size(); ++i)
    type += "abcd::native::AddressArray<" + StrideLiteral(view.slices[i].index.Stride()) + ", ";
  type += JoinedArrayType(view);
  type.append(view.slices.size() - level, '>');
  return type + "{" + base + "}";
}

string StoredType(const artifact::ReloadedPointeeLayout& layout) {
  return "StoredRecord" + to_string(layout.store / 4 + 1);
}

string CallRecordType(const artifact::CallPointeeLayout& layout) {
  return "CallRecord" + to_string(layout.definitions.front() / 4 + 1);
}

string DeclareRecord(const string& type, const artifact::AddressMembers& members,
                     const string& indent = "  ",
                     std::span<const artifact::ReturnPointee> children = {},
                     std::size_t child_id = 0, const string& child_prefix = {}) {
  string declaration = indent + "struct " + type + " {\n" + indent + "  u64 address;\n";
  for (const auto& member : members) {
    declaration += indent + "  ";
    if (!children.empty() && children.front().offset == member.displacement) {
      declaration += "abcd::native::GuestPointerField<" + child_prefix + to_string(child_id++) +
                     "> field_" + to_string(member.displacement) +
                     "{" + Adjusted("address", member.displacement) + "};\n";
      children = children.subspan(1);
    } else {
      AppendField(declaration, member.bits, member.displacement, true, member.uses.address);
    }
  }
  return declaration + indent + "};\n";
}

string ElementType(const artifact::PointeeLayout& layout) {
  return "Element" + to_string(layout.definition / 4 + 1);
}

// Construct a pure address view only after the defining load succeeds.
// No element index or guest memory request is evaluated here.
string DeclarePointee(const artifact::PointeeLayout& layout, const string& origin) {
  const auto name = PointeeName(layout);
  if (layout.ScalarCell()) {
    const auto& field = layout.members.front();
    return "  const " + FieldType(field.bits, field.uses.address) + " " + name +
           "{" + Adjusted(origin, field.displacement) + "};\n";
  }
  if (const auto bits = layout.LeadingFieldBits())
    return DeclareFieldArray(layout.stride, bits, name, origin, layout.members.front().uses.address);
  if (layout.stride) {
    const auto type = ElementType(layout);
    return DeclareRecord(type, layout.members) + "  const " + ArrayType(layout.stride, type) +
           " " + name + "{" + origin + "};\n";
  }
  string body = "  const struct {\n", values;
  for (const auto& member : layout.members) DeclareField(body, values, origin, member, 0, 4);
  return body + "  } " + name + "{" + values + "};\n";
}

// Authentication, SP checks, target address arithmetic and the load form
// one fault boundary. Only the runtime knows the effective writeback address.
string AuthenticatedLoad(const Operation& op, artifact::ByteOrder order) {
  const auto& access = op.memory;
  const string base = access.stack ? "s.sp" : Reg(op.left, 64);
  const bool discard = op.dst == kRegisters.zero;
  string call = access.authentication == native::AddressAuthentication::kDataA
                    ? "s.load_authenticated_a" : "s.load_authenticated_b";
  call += order == artifact::ByteOrder::kLittle ? "_le" : "_be";
  call += "<64>(" + base + ", " + to_string(op.displacement);
  call += access.stack ? ", true" : ", false";
  call += access.Writeback() ? ", true)" : ", false)";
  if (!access.Writeback() && discard) return call + ";";
  string result = "{\n    const auto loaded = " + call + ";";
  if (!discard) result += "\n    " + Reg(op.dst, 64) + " = loaded.value;";
  if (access.Writeback()) result += "\n    " + base + " = loaded.address;";
  return result + "\n  }";
}

// The runtime owns address translation, tag state and partial faults.
// Pass the old operands together and commit writeback only on success.
string TagStatement(const Operation& op, artifact::ByteOrder order,
                    const string& base, const string& destination) {
  const auto& access = op.memory;
  const string stack = access.stack ? ", true" : ", false";
  const string data = Reg(op.dst, 64);
  const string assign = op.dst == kRegisters.zero ? "(void)" : data + " = ";
  if (op.op == Op::kLoadTagBlock)
    return assign + "s.load_tag_block(" + base + stack + ");";
  if (op.DynamicTagBlock()) {
    const string method = op.op == Op::kStoreZeroTagBlock
                              ? "s.zero_tag_block" : "s.store_tag_block";
    return method + "(" + base + stack + ", " + data + ");";
  }
  const string address = base + stack + ", " + to_string(op.displacement);
  if (op.op == Op::kLoadTag)
    return assign + "s.load_tag(" + address + ", " + data + ");";
  string call = access.Writeback() ? destination + " = " : "(void)";
  const bool pair = op.op == Op::kStoreTaggedPair;
  if (pair)
    call += order == artifact::ByteOrder::kLittle ? "s.store_tagged_pair_le"
                                                  : "s.store_tagged_pair_be";
  else
    call += op.op == Op::kStoreZeroTag ? "s.zero_granules" : "s.store_tags";
  call += "(" + address;
  call += access.mode == native::AddressMode::kPostIndex ? ", true, " : ", false, ";
  if (pair) return call + data + ", " + Reg(access.second, 64) + ");";
  call += op.dst == kRegisters.zero ? "s.sp" : data;
  return call + (access.two_granules ? ", 2);" : ", 1);");
}

// Snapshot all store inputs before publishing an overlapping status.
// A throwing load has not defined any of its destination registers.
string AtomicBlockStatement(const Operation& op, artifact::ByteOrder order,
                            const string& base) {
  const string suffix = order == artifact::ByteOrder::kLittle ? "_le" : "_be";
  const string address = base + (op.memory.stack ? ", true" : ", false");
  if (op.op == Op::kAtomicBlockLoad) {
    string result = "{\n    const auto block = s.load_atomic_block" + suffix +
                    "(" + address + ");";
    for (unsigned i = 0; i < op.register_count; ++i)
      result += "\n    " + Reg(op.dst + i, 64) + " = block[" + to_string(i) + "];";
    return result + "\n  }";
  }
  string call;
  if (op.BlockStoreStatus() && op.memory.status != kRegisters.zero)
    call = Reg(op.memory.status, 64) + " = ";
  call += "s.store_atomic_block";
  if (op.op == Op::kAtomicBlockStoreAccessData) call += "_accdata";
  else if (op.BlockStoreStatus()) call += "_status";
  call += suffix + "(" + address + ", {";
  for (unsigned i = 0; i < op.register_count; ++i) {
    if (i) call += ", ";
    call += Reg(op.dst + i, 64);
  }
  return call + "});";
}

string NamedResult(const native::StatefulPlan& plan, const string& value,
                   std::size_t site, bool commit = true) {
  string statement = "result = " + value + ";";
  if (plan.declare_at_definition)
    statement.insert(0, plan.signature.result_bits == 64 ? "const u64 " : "const u32 ");
  else if (plan.joined_initializer == site)
    statement.insert(0, plan.signature.result_bits == 64 ? "u64 " : "u32 ");
  if (commit && plan.publish_at_definition)
    statement += "\n  " + Reg(plan.signature.result_register, 64) + " = result;";
  return statement;
}

string EntryFieldName(const artifact::ReadingAccess& access) {
  return "entry" + to_string(access.reg) + "_" + FieldIdentifier(access.member.displacement);
}

// Use the same proven address at the transfer and in a historical call
// observation. A proposed record can still have failed overlap validation.
string ReadingField(const native::StructuredFunction& function, const native::ScalarBinding& binding,
                    const Operation& op, std::size_t site) {
  const auto& plan = function.layout;
  if (binding.reloaded_field) {
    const auto load = binding.right - 1;
    return ReloadViewName(function, load) + "{" + LocalRead(function, binding.right, 64) + "}." +
           FieldIdentifier(op.AccessDisplacement());
  }
  if (binding.relative_frame_field)
    return "FrameSlots{" + LocalRead(function, binding.right, 64) + "}." +
           FieldIdentifier(op.AccessDisplacement());
  if (binding.loaded_field) {
    if (!op.memory.stack && !binding.right)
      return "FrameSlots{" + Reg(op.left, 64) + "}." + FieldIdentifier(op.AccessDisplacement());
    if (!op.memory.stack && plan.scalars.bindings[binding.right - 1].UsesLocalRecord())
      return "LocalRecord" + to_string(binding.right) + "{" + LocalRead(function, binding.right, 64) +
             "}." + FieldIdentifier(op.AccessDisplacement());
    return LoadedFieldName(binding.right, op);
  }
  if (binding.response_field) {
    const auto* fields = plan.reading_origins->ResponseFields(
        binding.right - plan.scalars.bindings.size() - 1);
    if (fields)
      return VariableName(plan, binding.right) + (fields->size() == 1 ? "_" : ".") +
             FieldIdentifier(op.AccessDisplacement());
  }
  if (binding.entry_object && !op.DynamicMemoryOffset(kRegisters.zero)) {
    const unsigned reg = binding.entry_object - 1;
    const auto offset = op.AccessDisplacement(plan.reading_origins->EntryDelta(site));
    if (plan.reading_origins->record_bases & (1u << reg))
      return "object" + to_string(reg) + "." + FieldIdentifier(offset);
    const auto& fields = plan.reading_origins->fixed_accesses;
    const auto field = std::ranges::lower_bound(fields, reg, {}, &artifact::ReadingAccess::reg);
    if (field != fields.end() && field->reg == reg && field->NamedField() &&
        !op.memory.pair && field->member.bits == op.memory.bits &&
        field->member.displacement == offset)
      return EntryFieldName(*field);
  }
  return {};
}

string EntryArrayName(unsigned reg, unsigned bits, std::int64_t delta, unsigned stride) {
  auto name = "entry" + to_string(reg);
  if (delta < 0) name += "_minus_" + to_string(0 - static_cast<std::uint64_t>(delta));
  if (delta > 0) name += "_plus_" + to_string(delta);
  return name + (stride == bits / 8 ? "_elements" : "_byte_offsets") + to_string(bits);
}

string ReadingArrayName(const native::StructuredFunction& function, std::size_t source,
                        unsigned bits, unsigned stride) {
  const auto& point = function.graph[source];
  auto name = ElementArrayName(point.Word(source) * 4);
  const auto& binding = function.layout.scalars.bindings[source];
  if (stride != bits / 8)
    name += "_byte_offsets" + to_string(bits);
  else if (!std::has_single_bit(unsigned(binding.reading_elements)))
    name += "_u" + to_string(bits);
  if (binding.reloaded_field) {
    const auto& slot = *function.graph[binding.right - 1].operation;
    if (slot.memory.stack)
      name = LoadedFieldName(0, slot) + "_" + FieldIdentifier(point.operation->AccessDisplacement()) +
             "_" + name;
  }
  return name;
}

string ReadingElement(const native::StructuredFunction& function, std::size_t site,
                      const native::ScalarBinding& binding, const Operation& op) {
  const auto& plan = function.layout;
  const bool narrow = op.right_extension.width == 32 && !op.right_extension.sign;
  const auto bits = narrow ? 32u : 64u;
  string index;
  if (binding.entry_subscript && (plan.reading_origins->entry_indices & (1u << op.right)))
    index = EntryIndexName(op.right, bits);
  else if (binding.accumulator)
    index = LocalRead(function, binding.accumulator, bits);
  else if (const auto* pair = plan.scalars.PairOperand(site, op.right))
    index = PairValue(function, *pair, bits);
  else if (!narrow && plan.stateful.Reads(site, op.right))
    index = EntryValue(plan, op.right, bits);
  else
    index = Reg(op.right, bits);
  if (!narrow) index = MemoryIndex(op, std::move(index));
  // ReadingIndexStride admits only byte offsets and natural strides.
  const auto stride = op.distance ? op.memory.bits / 8u : 1u;
  if (binding.entry_object)
    return EntryArrayName(binding.entry_object - 1, op.memory.bits,
                          plan.reading_origins->EntryDelta(site), stride) +
           "[" + index + "]";
  if (binding.dynamic_reading_base) {
    const auto* pair = binding.right ? nullptr : plan.scalars.PairOperand(site, op.left);
    auto base = binding.right ? LocalRead(function, binding.right, 64)
              : pair ? PairValue(function, *pair, 64)
              : plan.stateful.Reads(site, op.left) ? EntryValue(plan, op.left, 64)
                                                  : Reg(op.left, 64);
    return FieldArrayType(stride, op.memory.bits, false) + "{" + base + "}[" + index + "]";
  }
  return ReadingArrayName(function, binding.right - 1, op.memory.bits, stride) + "[" + index + "]";
}

// A completed statement may lend its allocation to the next one in the
// same render. Only the main emission loop recycles text, after appending
// it to the body. Folded expressions and recursive renders own their text.
class StatementBuffer {
 public:
  void Take(string& empty) { empty.swap(spare_); }
  void Recycle(string& emitted) {
    if (emitted.capacity() <= spare_.capacity()) return;
    emitted.clear();
    spare_.swap(emitted);
  }

 private:
  string spare_;
};

string MemoryStatement(const Operation& op, artifact::ByteOrder order,
                       std::size_t offset, const native::FrameAccess* slot,
                       const native::StructuredFunction& function,
                       const native::AddressUse* use, std::size_t site, PairLoads& pairs,
                       OpenMemoryOrder* witness = nullptr,
                       const native::StructuredFunction::StoreRun* repeated_store = nullptr,
                       const native::PackedWord* packed = nullptr, bool* local_array = nullptr,
                       StatementBuffer* buffer = nullptr) {
  const auto& plan = function.layout;
  const auto& access = op.memory;
  if (access.Authenticated()) return AuthenticatedLoad(op, order);
  const auto vector_words = plan.reading_origins ? plan.reading_origins->NamedVectorWords(site, op) : 0u;
  const auto vector_word = [&](unsigned reg) { return reg < 32 && (vector_words & (1u << reg)); };
  const auto input = use ? use->input : op.left;
  const auto* binding = plan.scalars.bindings.empty() ? nullptr : &plan.scalars.bindings[site];
  const bool named = plan.NamedBase(op, use);
  const artifact::PointeeLayout* pointee = nullptr;
  std::optional<std::size_t> index_offset;
  std::optional<std::size_t> record;
  if ((!plan.pointee_layouts.empty() || !plan.reloaded_pointees.empty() || !plan.call_pointees.empty()) &&
      binding && binding->right && !named && !slot) {
    const auto& rows = plan.local_dereferences;
    const auto row = std::ranges::lower_bound(rows, offset, {}, &artifact::LocalDereference::offset);
    if (row != rows.end() && row->offset == offset) {
      pointee = PointeeAt(plan, row->definition);
      if (!pointee && (ReloadAt(plan, row->definition) || CallViewAt(plan, row->definition)))
        record = row->definition;
      index_offset = row->index_offset;
    }
  }
  const auto displacement = named && use ? use->displacement : std::uint64_t{0};
  const bool indexed = named && plan.NamedIndex(use);
  const auto term = indexed ? use->index : artifact::AddressIndex{};
  const bool array = indexed && (plan.element_arrays & (1u << input));
  const auto selection = array ? plan.RepeatedElement(input, term) : 0;
  const auto* pair_base = !named && !access.stack && (!binding || !binding->right)
                              ? plan.scalars.PairOperand(site, op.left) : nullptr;
  // Pairs borrow the first member's address but retain the original
  // request, including its lane order, fault and publication semantics.
  auto field_name = binding && plan.reading_origins ? ReadingField(function, *binding, op, site) : string{};
  const bool reading_pair = access.pair && !field_name.empty();
  const auto second_field = [&] {
    const auto delta = binding->entry_object ? plan.reading_origins->EntryDelta(site) : 0;
    return "/* " + FieldIdentifier(op.AccessDisplacement(std::uint64_t(delta) + access.bits / 8)) + " */";
  };
  const bool reading_field = !access.pair && !field_name.empty();
  auto origin = !field_name.empty() ? string{}
                : array && (selection || (plan.shared_elements & (1u << input))) ? EntryElement(input, selection)
                : array ? Subscript(plan, input, term)
                : named ? AddressExpression(input, term)
                : access.stack ? string("s.sp")
                : binding && binding->right ? LocalRead(function, binding->right, 64)
                : pair_base ? PairValue(function, *pair_base, 64)
                : plan.stateful.Reads(site, op.left) ? EntryValue(plan, op.left, 64)
                                            : Reg(op.left, 64);
  auto base = displacement && !array
                        ? Adjusted(origin, std::bit_cast<std::int64_t>(displacement))
                        : std::move(origin);
  auto writeback = [&] { return access.stack ? string("s.sp") : Reg(op.left, 64); };
  if (op.op == Op::kGuardedStore) {
    const string method = order == artifact::ByteOrder::kLittle
                              ? "s.store_guarded_le" : "s.store_guarded_be";
    return method + "(" + base + ", " + Reg(op.dst, 64) +
           ", abcd::arm64::GuardedStoreAccess{" + to_string(op.left) + ", " +
           to_string(op.dst) + (access.unprivileged_request ? ", true});" : ", false});");
  }
  if (op.AtomicBlock()) return AtomicBlockStatement(op, order, base);
  if (op.TagLoad() || op.TagStore())
    return TagStatement(op, order, base, writeback());
  const bool literal = access.mode == native::AddressMode::kLiteral;
  auto adjusted =
      reading_pair ? std::move(field_name) + ".address"
      : reading_field && access.Writeback() ? field_name + ".address"
      : reading_field ? string{}
      : array ? base
      : literal ? ProgramAddress(op, offset, plan.open_image_function ? plan.open_call_base : std::nullopt)
      : !named && access.mode == native::AddressMode::kOffset &&
                access.layout == native::StructureLayout::kNone && plan.joined_fields.empty() &&
                op.op != Op::kRangePrefetch
          ? Adjusted(std::move(base), op.displacement)
      : named && displacement && op.displacement
          ? Adjusted(origin,
                     std::bit_cast<std::int64_t>(displacement + op.displacement))
          : Adjusted(base, op.displacement);
  if (repeated_store) adjusted += repeated_store->descending ? " - byte_offset" : " + byte_offset";
  const artifact::JoinedPointee* joined = nullptr;
  bool copied_element = false;
  if (!named && !slot && !plan.joined_fields.empty()) {
    const auto it = std::ranges::lower_bound(plan.joined_fields, offset, {},
                                             &native::ControlLayout::JoinedField::offset);
    if (it != plan.joined_fields.end() && it->offset == offset) {
      joined = &plan.joined_pointees[it->layout];
      index_offset = it->index_offset;
      copied_element = it->through_copy;
    }
  }
  const bool reading_element = binding && binding->reading_subscript;
  const bool explicit_index = access.Indexed() && !term.width && !(named && use && use->folded_offset);
  if (explicit_index && reading_element) {
    adjusted = ReadingElement(function, site, *binding, op);
  } else if (explicit_index) {
    const auto* pair_index = (!binding || !binding->accumulator)
                                 ? plan.scalars.PairOperand(site, op.right) : nullptr;
    const bool local = local_array && binding && binding->local_subscript && !named && !slot &&
                       !joined && !pointee && !record && !plan.reading_origins && !witness;
    const bool narrow = local && op.right_extension.width == 32 && !op.right_extension.sign &&
                        binding->accumulator;
    auto raw = binding && binding->accumulator ? LocalRead(function, binding->accumulator, narrow ? 32 : 64)
               : pair_index ? PairValue(function, *pair_index, 64)
               : plan.stateful.Reads(site, op.right) ? EntryValue(plan, op.right, 64) : string{};
    if ((joined && joined->stride) || (pointee && pointee->stride && !index_offset)) {
      if (joined) {
        adjusted = SliceExpression(plan, *joined, joined->slices.size(), binding ? binding->right : 0, base);
      } else {
        adjusted = PointeeName(*pointee);
      }
      adjusted += op.subtract_offset ? "[0ull - " : "[";
      adjusted += MemoryIndex(op, std::move(raw)) + "]";
    } else if (local) {
      // Sample both operands here, never hoist a changing base out of a loop.
      *local_array = true;
      if (!narrow) raw = MemoryIndex(op, std::move(raw));
      adjusted = ArrayType(access.bits / 8) + "{" + adjusted + "}[" + raw + "]";
    } else {
      adjusted = IndexedAddress(op, std::move(adjusted), std::move(raw));
    }
  }
  if (op.Prefetch()) {
    const auto code = to_string(access.prefetch_code);
    if (op.op == Op::kRangePrefetch)
      return "s.range_prefetch(" + base + ", abcd::arm64::DecodePrefetchRange(" +
             Reg(op.right, 64) + "), " + code + ");";
    return "s.prefetch(" + adjusted + ", " + code + ");";
  }
  const auto memory = native::ProjectEffects(op).Normal().memory;
  const bool atomic = memory.atomic_update;
  const bool load = memory.Reads();
  const bool tagged =
      !literal && (!access.stack || access.Writeback() || access.Indexed());
  const auto* field = named && !slot ? plan.TransferField(op, use) : nullptr;
  // Only a pre-indexed transfer writes back the actual field address.
  // Post-indexing reads the old address and publishes the adjustment
  // separately, after the complete pair request succeeds.
  const auto* pair_field = named && !slot && op.PlainFieldPair() && (plan.complete_fields & (1u << input))
                               ? plan.Field(input, op.AccessDisplacement(displacement), term) : nullptr;
  if (pair_field && access.mode != native::AddressMode::kPostIndex)
    adjusted = FieldName(plan, *pair_field) + ".address";
  // A local leading field can be part of a wider shared record.
  auto element_bits = pointee ? pointee->LeadingFieldBits() : 0;
  if (element_bits && ReloadAt(plan, pointee->definition)) element_bits = 0;
  const bool local_field = pointee && (!pointee->stride || (index_offset && !element_bits));
  const bool scalar_field = named && !slot && (plan.scalar_fields & (1u << input));
  const bool frame_view = slot && slot->stack_view;
  const bool typed = frame_view || reading_field || field || local_field || record || element_bits || array || scalar_field ||
                     joined || reading_element;
  const bool signed_field = typed && load && access.sign && access.bits < op.bits;
  string call;
  if (typed) {
    if (frame_view) {
      call = StackName(slot->range.begin);
    } else if (joined) {
      if (copied_element && joined->LeadingField()) {
        const auto& member = joined->members.front();
        call = FieldType(member.bits, member.uses.address) + "{" + base + "}";
      } else if (!joined->stride || copied_element) call = JoinedType(*joined) + "{" + base + "}";
      else call = index_offset ? ElementName(*index_offset) : std::move(adjusted);
      if (!joined->LeadingField()) call += ".field_" + to_string(op.AccessDisplacement());
    } else if (reading_field) {
      call = std::move(field_name);
    } else if (scalar_field) {
      call = "field" + to_string(input);
    } else if (array || element_bits || reading_element) {
      // Leading field accesses have zero combined displacement. A
      // previously selected local remains valid across index changes.
      call = index_offset ? ElementName(*index_offset) : std::move(adjusted);
      if (array) {
        const auto member = op.AccessDisplacement(displacement);
        if (member) call += ".field_" + to_string(member);
      }
    } else if (local_field || record) {
      call = record ? RecordName(*record)
                      : index_offset ? ElementName(*index_offset) : PointeeName(*pointee);
      if (!pointee || !pointee->ScalarCell()) call += ".field_" + to_string(op.AccessDisplacement());
    } else {
      call = FieldName(plan, *field);
    }
    call += load ? ".load" : ".store";
  } else {
    // Most machine accesses include a base, width and two policy arguments.
    // Leave space for the destination so publication can reuse this buffer.
    if (buffer) buffer->Take(call);
    call.reserve(load && access.pair ? 128 : 64);
    call = atomic ? "s.atomic" : load ? "s.load" : "s.store";
  }
  if (signed_field) call += "_signed";
  // This callback owns the runtime descriptor-width check and commits
  // NZCV on normal completion only, even when the data result goes to XZR.
  if (memory.write_check == ir::WriteCheck::kRestricted) call += "_checked";
  if (memory.write_check == ir::WriteCheck::kSoftRestricted) call += "_soft_checked";
  if (memory.unprivileged_request) call += "_unprivileged";
  if (memory.exclusive) call += "_exclusive";
  if (access.pair) call += "_pair";
  if (access.non_temporal) call += "_non_temporal";
  using native::MemoryOrder;
  switch (memory.order) {
    case MemoryOrder::kPlain:
      if (access.combined_pair) call += "_combined";
      break;
    case MemoryOrder::kAcquire:
      call += "_acquire";
      break;
    case MemoryOrder::kRelease:
      call += "_release";
      break;
    case MemoryOrder::kAcquireRelease:
      call += "_acquire_release";
      break;
    case MemoryOrder::kLimitedAcquire:
      call += "_limited_acquire";
      break;
    case MemoryOrder::kLimitedRelease:
      call += "_limited_release";
      break;
    case MemoryOrder::kAcquireRcpc:
      call += "_acquire_rcpc";
      break;
  }
  if (memory.highest_address_first) call += "_high_first";
  call += order == artifact::ByteOrder::kLittle ? "_le" : "_be";
  if (access.layout != native::StructureLayout::kNone) {
    using native::StructureLayout;
    const auto layout =
        access.layout == StructureLayout::kContiguous    ? "kContiguous"
        : access.layout == StructureLayout::kInterleaved ? "kInterleaved"
        : access.layout == StructureLayout::kLane        ? "kLane"
                                                         : "kReplicate";
    call += "<" + to_string(access.bits) + ">(" + base + " + offset";
    if (!load) call += ", value";
    call += access.stack ? ", true" : ", false";
    call += tagged ? ", true)" : ", false)";
    auto result =
        "abcd::native::TransferStructure<" + to_string(op.bits) + ", " +
        to_string(access.bits) + ", " + to_string(op.register_count) +
        ", abcd::native::StructureLayout::" + layout +
        (load ? ", true" : ", false") + ">(s.vectors, " + to_string(op.dst) +
        ", " + to_string(load ? op.destination_lane : op.source_lane) +
        (term.width ? ", [&" : named ? ", [&s, " + InputAddress(input) : ", [&s") +
        "](unsigned offset" +
        (load ? ") { return " : ", auto value) { ") +
        call + "; });";
    if (witness && !typed && !slot && !named && !binding && !pair_field && !pair_base &&
        !use && !joined && !repeated_store && !plan.stateful.Reads(site, op.left) &&
        !plan.stateful.Reads(site, op.right))
      witness->Structure(load, access.layout, op.bits, access.bits, op.register_count,
                         op.dst, load ? op.destination_lane : op.source_lane);
    if (access.Writeback()) {
      result += "\n  " + writeback() + " = " + adjusted + ";";
      if (witness && plan.address_updates.empty()) witness->Writeback(op.left);
    }
    return result;
  }
  if (typed) {
    if (signed_field) call += "<" + to_string(op.bits) + ">";
    call += "(s";
  } else {
    call += '<';
    AppendNumber(call, access.bits);
    call += ">(";
    if (slot) call += SlotAddress(slot->range.begin);
    else if (reading_pair) call += adjusted;
    else if (pair_field && access.mode == native::AddressMode::kPostIndex)
      call += FieldName(plan, *pair_field) + ".address";
    else call += access.mode == native::AddressMode::kPostIndex ? base : adjusted;
  }
  std::optional<unsigned> compare_input;
  if (atomic && !op.GeneralData()) {
    constexpr const char* updates[]{"Add", "Max", "Min", "MaxNumber", "MinNumber"};
    const bool bfloat = access.action >= native::AtomicAction::kBFloatAdd;
    const auto first = bfloat ? native::AtomicAction::kBFloatAdd
                              : native::AtomicAction::kFloatAdd;
    const auto index = static_cast<unsigned>(access.action) - static_cast<unsigned>(first);
    call += ", abcd::arm64::AtomicFloatUpdate<" + to_string(access.bits) +
            (bfloat ? ", true>" : ", false>") + "{abcd::arm64::FloatUpdate::" +
            updates[index] + ", s.fpcr}, " + ReadBits(op.data_view, op.right, op.bits);
  } else if (atomic) {
    constexpr const char* actions[] = {
        "Add",       "Clear",          "Xor",         "Set",
        "SignedMax", "SignedMin",      "UnsignedMax", "UnsignedMin",
        "Exchange",  "CompareExchange"};
    if (memory.write_check != ir::WriteCheck::kNone) {
      call += ", abcd::arm64::DescriptorUpdate<" + string(access.pair ? "128" : "64") +
              (memory.write_check == ir::WriteCheck::kSoftRestricted ? ", true" : ", false") +
              (order == artifact::ByteOrder::kBig ? ", true>{}" : ", false>{}");
    }
    call += ", AtomicAction::" +
            string(actions[static_cast<unsigned>(access.action)]) + ", " +
            Reg(op.right, op.bits);
    if (access.pair) call += ", " + Reg(op.extra, op.bits);
    if (access.action == native::AtomicAction::kCompareExchange) {
      compare_input = op.dst;
      call += ", " + Reg(*compare_input, op.bits);
      if (access.pair) call += ", " + Reg(access.second, op.bits);
    }
  } else if (!load) {
    const bool parameter = plan.store_operand && !plan.scalars.computed_store;
    const auto saved = slot ? slot->stored_input : std::nullopt;
    call += ", ";
    if (packed)
      call += PackedName(packed->left);
    else if (vector_word(op.dst))
      call += VectorLowBits(VectorWordName(op.data_view, op.dst), op.bits);
    else if (!parameter && saved && *saved < 32 &&
        ((plan.addresses.Registers() | plan.index_inputs) & (1u << *saved))) {
      auto value = (plan.addresses.Registers() & (1u << *saved)) ? InputAddress(*saved) : InputIndex(*saved);
      call += (op.bits == 32 ? "u32(" + value + ")" : value);
    } else if (reading_element && binding->entry_store_data &&
               (plan.reading_origins->entry_indices & (1u << op.dst)))
      call += EntryIndexName(op.dst, op.bits);
    else if (!parameter && binding && binding->left)
      call += LocalRead(function, binding->left, op.bits);
    else if (const auto* pair = !parameter && op.GeneralData()
                                    ? plan.scalars.PairOperand(site, op.dst) : nullptr)
      call += PairValue(function, *pair, op.bits);
    else if (!parameter && plan.stateful.Reads(site, op.dst))
      call += EntryValue(plan, op.dst, op.bits);
    else if (!parameter || op.dst == kRegisters.zero) {
      if (witness) witness->StoreInput(op.dst);
      call += ReadBits(op.data_view, op.dst, op.bits);
    } else if (op.dst == input)
      call += InputAddress(input);
    else if (indexed && op.dst == term.input)
      call += InputIndex(term.input);
    else
      call += "input" + to_string(op.dst);
    if (access.pair) {
      call += ", ";
      if (reading_pair) call += second_field() + " ";
      if (vector_word(access.second))
        call += VectorLowBits(VectorWordName(op.data_view, access.second), op.bits);
      else if (binding && binding->accumulator)
        call += LocalRead(function, binding->accumulator, op.bits);
      else if (const auto* pair = !parameter && op.GeneralData()
                                      ? plan.scalars.PairOperand(site, access.second) : nullptr)
        call += PairValue(function, *pair, op.bits);
      else if (plan.stateful.Reads(site, access.second))
        call += EntryValue(plan, access.second, op.bits);
      else {
        if (witness) witness->StoreInput(access.second);
        call += ReadBits(op.data_view, access.second, op.bits);
      }
    }
  }
  if (typed) {
    call += ")";
  } else {
    call += access.stack ? ", true" : ", false";
    call += tagged ? ", true)" : ", false)";
  }
  if (witness && !typed && !slot && !named && !binding && !pair_field &&
      !plan.stateful.Reads(site, op.left) && !plan.stateful.Reads(site, op.right)) {
    if (atomic)
      witness->IssueAtomic(op.left, access.action, op.right, access.bits, memory.order, compare_input);
    else
      witness->Issue(load, access.bits, access.pair,
                     {memory.order, memory.exclusive, false, memory.exclusive && access.pair});
  }
  auto assign = [&](unsigned id, string value, unsigned half = 0) {
    if ((op.GeneralData() && id == kRegisters.zero) || (binding && binding->discard_result) ||
        (plan.load_result && plan.scalars.read_transform_bits &&
         (!binding || (!binding->local && !binding->initialize && !binding->destination)))) {
      value += ';';  // Retain the access when only its effect is live.
      return value;
    }
    if (access.sign && !signed_field)
      value = Transfer(op.bits, {0, 0, access.bits}, true, std::move(value));
    if (op.bits == 32 && (!access.sign || access.bits == 32)) {
      value.insert(0, "u32(");
      value += ')';
    }
    if (!op.GeneralData()) {
      if (witness) witness->Publish(half, id);
      auto result = WriteVector(op.data_view, id, value);
      if (plan.reading_origins && op.data_view == native::RegisterView::kVectorFull && id < 32) {
        const auto low = native::RegisterView::kVectorLow;
        if (plan.reading_origins->low_words.registers &
            native::ReadingOrigins::VectorWords(op, low) & (1u << id)) {
          result += site < pairs.jump_end ? "\n    " : "\n  ";
          result += VectorWordName(low, id) + " = " + ReadBits(low, id, 64) + ";";
        }
      }
      return result;
    }
    if (plan.stateful.named_result == site) return NamedResult(plan.stateful, value, site);
    if (plan.load_result && !plan.scalars.read_transform_bits) {
      value.insert(0, "return ");
      value += ';';
      return value;
    }
    if (binding && (binding->local || binding->destination)) {
      const auto name = LocalName(function, binding->destination ? binding->destination : site + 1, slot);
      const auto declaration = binding->local || binding->initialize
                                   ? (op.bits == 32 ? "const u32 " : "const u64 ") : "";
      value.insert(0, " = ");
      value.insert(0, name);
      value.insert(0, declaration);
      value += ';';
      if (binding->write_state) {
        value += "\n  ";
        value += Reg(id, 64);
        value += " = ";
        value += name;
        value += ';';
      }
      return value;
    }
    if (witness) witness->Publish(half, id);
    value.insert(0, Reg(id, 64) + " = ");
    value += ';';
    return value;
  };
  string statement;
  if (op.ConditionalStore() && access.status != kRegisters.zero) {
    if (witness) witness->PublishStatus(access.status);
    statement = Reg(access.status, 64) + " = u32(" + call + ");";
  } else if (load && access.pair) {
    const bool named_pair = binding && binding->named_pair;
    const bool capture = named_pair && binding->capture_pair;
    statement = pairs.Read(site, std::move(call), !op.GeneralData() || op.dst != kRegisters.zero,
                           !op.GeneralData() || access.second != kRegisters.zero,
                           [&](unsigned half, string value) {
                             const auto reg = half ? access.second : op.dst;
                             if (reading_pair && half)
                               value += " " + second_field();
                             if (!capture && !vector_word(reg)) return assign(reg, std::move(value), half);
                             const auto lane = capture ? PairName(site) + "[" + to_string(half) + "]"
                                                       : VectorWordName(op.data_view, reg);
                             const auto line = site < pairs.jump_end ? ";\n    " : ";\n  ";
                             return lane + " = " + value + line + assign(reg, lane, half);
                           }, named_pair && !capture);
  } else if (load && !access.discard_result) {
    if (packed) {
      const auto name = PackedName(packed->site + 1);
      statement = "const u64 " + name + " = " + call + ";\n  " + assign(op.dst, name);
    } else if (vector_word(op.dst)) {
      const auto name = VectorWordName(op.data_view, op.dst);
      statement = name + " = " + call + ";\n  " + assign(op.dst, name);
    } else {
      statement = assign(op.dst, std::move(call));
    }
  } else {
    call += ';';
    statement = std::move(call);
  }
  // Keep the faulting access before writeback. Aliasing a writeback
  // register with a transfer register was ruled out by the decoder.
  if (access.Writeback()) {
    // The field already denotes the actual access address. Only a
    // post-indexed request still owes a displacement after success.
    if ((reading_pair || reading_field) && access.mode == native::AddressMode::kPostIndex)
      adjusted = Adjusted(std::move(adjusted), op.displacement);
    if (!plan.address_updates.empty() &&
        std::ranges::binary_search(plan.address_updates, site, {}, &native::AddressUpdate::definition)) {
      const auto name = MemberName(op.displacement, site + 1);
      const auto* child = plan.SubobjectAt(site);
      const auto address = child ? SubobjectAddress(plan, child->view)
          : Adjusted(indexed ? ElementAddress(input) : InputAddress(input), op.displacement);
      statement += "\n  const u64 " + name + " = " + address + ";";
      adjusted = name;
    }
    if (witness && plan.address_updates.empty()) witness->Writeback(op.left);
    statement += "\n  ";
    statement += writeback();
    statement += " = ";
    statement += adjusted;
    statement += ';';
  }
  return statement;
}

// Combined returns authenticate and branch without writing X30. A separate
// authentication writes X30 only after the runtime operation completes.
string LinkStatement(const Operation& op) {
  using enum native::PointerAction;
  const bool sign = op.pointer_action == kSignCodeA || op.pointer_action == kSignCodeB;
  const bool key_b = op.pointer_action == kSignCodeB || op.pointer_action == kAuthenticateCodeB;
  string call = op.op == Op::kReturn ? "s.return_authenticated"
                : sign ? "s.x30 = s.sign_link" : "s.x30 = s.authenticate_link";
  call += key_b ? "_b" : "_a";
  if (op.ReadsLinkSite()) call += "_register";
  if (op.UsesLinkPC()) {
    call += op.link_modifier == native::LinkModifier::kNonLandingProgramCounter
                ? "_nonlanding" : "_pc";
  }
  call += "(s.x30, s.sp";
  if (op.UsesLinkPC()) call += ", " + ProgramAddress(op, 0);
  if (op.ReadsLinkSite()) call += ", " + Reg(op.extra, 64);
  return call + ");";
}

// The execution context owns authentication state and fault behavior.
// Capture the prior destination before committing any returned pointer.
string PointerStatement(const Operation& op) {
  constexpr const char* actions[]{
      "sign_code_a", "sign_code_b", "sign_data_a", "sign_data_b",
      "authenticate_code_a", "authenticate_code_b", "authenticate_data_a",
      "authenticate_data_b", "strip_code", "strip_data", "generic_code"};
  string result;
  if (op.dst != kRegisters.zero) result = Reg(op.dst, 64) + " = ";
  string call = "s.";
  call += actions[static_cast<unsigned>(op.pointer_action)];
  call += "(" + Reg(op.left, 64);
  if (op.UsesPointerKey()) {
    call += ", ";
    call += op.right_stack ? "s.sp" : Reg(op.right, 64);
    if (op.conditional_second_modifier)
      return result + "s.pacm ? " + call + ", " + Reg(op.extra, 64) + ") : " + call + ");";
    if (op.extra != kRegisters.zero) call += ", " + Reg(op.extra, 64);
  }
  return result + call + ");";
}

// Keep each restart point visible. The state owns progress, NZCV, tag
// storage and any synchronous fault. Do not snapshot progress operands.
string BulkStatement(const Operation& op) {
  using Action = ir::BulkTransfer::Action;
  using Stage = ir::BulkTransfer::Stage;
  const auto& bulk = op.bulk;
  string call = "s.";
  switch (bulk.action) {
    case Action::kForwardCopy: call += "copy_forward"; break;
    case Action::kMove: call += "move_bytes"; break;
    case Action::kFill: call += "fill_bytes"; break;
    case Action::kTaggedFill: call += "fill_tagged"; break;
    case Action::kNone: return {};
  }
  switch (bulk.stage) {
    case Stage::kPrologue: call += "_prologue"; break;
    case Stage::kMain: call += "_main"; break;
    case Stage::kEpilogue: call += "_epilogue"; break;
  }
  call += "(" + Reg(op.dst, 64) + ", " + Reg(op.left, 64) + ", " + Reg(op.right, 64);
  const auto policy = [&](bool unprivileged, bool non_temporal) {
    call += unprivileged ? ", true" : ", false";
    call += non_temporal ? ", true" : ", false";
  };
  if (bulk.Copies()) policy(bulk.read_unprivileged, bulk.read_non_temporal);
  policy(bulk.write_unprivileged, bulk.write_non_temporal);
  return call + ");";
}

string ConditionalCompare(const Operation& o, const string& guard, const string& compare) {
  return "if (" + guard + ") {\n    " + compare +
         "\n  } else {\n    set_nzcv(s, " + to_string(o.fallback_flags) +
         "u);\n  }";
}
struct FoldedExpression {
  string text;
  std::size_t definition = 0;
};

// Match the machine operation to a proven term, never to its printed spelling.
// A projection names the element base only. Any subsequent field displacement
// and the architectural publication of this arithmetic stay in place.
const artifact::ParameterLayout* ElementProjection(const native::StructuredFunction& function,
                                                   const Operation& op, std::size_t site,
                                                   std::uint32_t definition) {
  const auto& plan = function.layout;
  const auto& entry = plan.stateful;
  if (op.flags || op.left_stack || op.right_stack || op.left_extension.width ||
      op.left >= 32 || entry.Aliases(op.left) || entry.Aliases(op.right) ||
      !(entry.roles.addresses & (1u << op.left)) || !entry.Reads(site, op.left)) return nullptr;
  const auto& shapes = plan.parameter_layouts;
  const auto shape = std::ranges::find(shapes, op.left, &artifact::ParameterLayout::base);
  if (shape == shapes.end() || !shape->index.width ||
      (!shape->through_call && !(plan.complete_fields & (1u << op.left)))) return nullptr;
  const auto term = shape->index;
  const auto extension = op.right_extension;
  if (term.Subtract() != (op.op == Op::kSub) ||
      term.Stride() != (std::uint64_t{1} << op.distance)) return nullptr;
  if (definition) {
    // A word snapshot already performed the extension. Use the actual
    // local, never the canonical name of a merged or mutable definition.
    if (!shape->through_call || extension.width || term.width != 32 || term.sign ||
        definition > plan.scalars.bindings.size()) return nullptr;
    const auto& producer = plan.scalars.bindings[definition - 1];
    if ((!producer.local && !producer.initialize) || producer.entry_value || producer.selected)
      return nullptr;
    const auto& move = *function.graph[definition - 1].operation;
    if (move.bits != 32 || !move.RegisterMove(kRegisters.zero) || move.dst != op.right ||
        move.right != term.input || entry.Aliases(move.right) ||
        !entry.Reads(definition - 1, move.right)) return nullptr;
  } else if (term.input != op.right || term.width != (extension.width ? extension.width : 64) ||
             (term.width < 64 && term.sign != extension.sign)) {
    return nullptr;
  }
  return &*shape;
}

struct ArgumentArrays {
  std::uint32_t entries = 0;
  bool local = false;
  bool field_base = false;
};

string Assignment(const Operation& o, native::PredicateCursor& predicates,
                  std::size_t index, std::uint32_t pending = 0, FoldedExpression* folded = nullptr,
                  AssignmentForm form = AssignmentForm::kStatement, ArgumentArrays* argument_arrays = nullptr,
                  StatementBuffer* buffer = nullptr, bool* direct_stack = nullptr) {
  const auto& function = predicates.function;
  const auto& bindings = function.layout.scalars.bindings;
  const auto& scalar = function.layout.scalars.BodyInterface();
  auto binding = bindings.empty() ? native::ScalarBinding{} : bindings[index];
  const auto& selection = function.layout.scalars.selection;
  if (selection.phi && index == selection.phi_use) {
    if (selection.left) binding.left = selection.phi;
    if (selection.right) binding.right = selection.phi;
  }
  if (o.op == Op::kReadFlags)
    return Reg(o.dst, 64) +
           " = (u64(s.n) << 31) | (u64(s.z) << 30) | (u64(s.c) << 29) | "
           "(u64(s.v) << 28);";
  if (o.op == Op::kWriteFlags)
    return "set_nzcv(s, u32((" + Reg(o.left, 64) + " >> 28) & 15u));";
  if (o.op == Op::kInvertCarry) return "s.c = !s.c;";
  if (o.op == Op::kToExternalFlags)
    return "s.c = s.c && !s.v;\n  s.z = s.z || s.v;\n  s.n = s.v = false;";
  if (o.op == Op::kFromExternalFlags)
    return "{\n    const bool carry = s.c, zero = s.z;\n    s.n = !(carry || "
           "zero);\n    s.z = carry && zero;\n    s.c = carry || zero;\n    "
           "s.v = zero && !carry;\n  }";
  if (o.op == Op::kRotateFlags)
    return "merge_nzcv(s, ror_masked(" + Reg(o.left, 64) + ", " +
           Constant(o.distance, 64) + "), " + Constant(o.value, 32) + ");";
  if (o.op == Op::kEvaluateFlags)
    return "evaluate_flags<" + to_string(o.field.width) + ">(s, " +
           Reg(o.left, 32) + ");";
  const bool commute = folded && !folded->text.empty() && binding.inline_next &&
                       binding.right == folded->definition && binding.CanCommuteBinary(o.op);
  // SignedView performs its own narrowing. Only an unshifted low
  // source with a native signed cast may consume the storage directly.
  const bool narrow_field = o.op == Op::kSignedField && !o.field.source &&
      o.field.width + o.field.destination < o.bits &&
      (o.field.width == 8 || o.field.width == 16 || o.field.width == 32);
  auto operand = [&](unsigned id, native::Extension extension,
                     std::uint32_t definition, unsigned bits, bool stack = false,
                     bool subscript = false, bool* register_word = nullptr,
                     bool* widened_word = nullptr) {
    // Guest array operators widen an unsigned word to u64. Require
    // actual word storage, not just a word view of a wide register.
    const bool word_index = subscript && bits == 64 && !extension.sign &&
                            (!extension.width || extension.width == 32);
    string value;
    if (stack) {
      value = "s.sp";
    } else if (const auto* pair = definition ? nullptr : function.layout.scalars.PairOperand(index, id)) {
      value = PairValue(function, *pair, bits);
    } else if (!definition && function.layout.stateful.Reads(index, id)) {
      const auto width = function.layout.stateful.signature.ParameterBits(id);
      if (narrow_field || (word_index && width == 32 && !function.layout.stateful.Aliases(id)))
        return EntryValue(function.layout, id, width);
      value = EntryValue(function.layout, id, bits);
      // The ABI parameter already excludes the high bits. A wider input
      // reused as a word, or a signed extension, still needs Transfer.
      if (!extension.sign && extension.width >= width)
        return value;
    } else if (!definition && HasMemoryInput(function.layout, id)) {
      const auto& inputs = function.layout.memory_parameters;
      // Only a separately declared u32 scalar proves the implicit zero
      // extension. Address and shared index parameters have their own views.
      if (bits == 64 && !extension.sign && extension.width == 32 &&
          id != inputs.base && (!inputs.index_width || id != inputs.index) &&
          !(inputs.wide_inputs & (1u << id)))
        return "u64(input" + to_string(id) + ")";
      value = MemoryOperand(inputs, id, bits);
    } else if (narrow_field || (extension.sign && extension.width && extension.width < bits)) {
      value = definition ? LocalName(function, definition)
                         : ScalarStorage(&function.layout.scalars, id, pending);
    } else if (definition) {
      if (folded && !folded->text.empty() && definition == folded->definition) {
        value.swap(folded->text);
        if (binding.NeedsGrouping(function.graph[definition - 1].operation->op, o.op,
                                  !commute && binding.right == definition))
          value = "(" + value + ")";
      } else {
        // Widening a named unsigned word already clears the high half.
        // Use the storage width, not the use width or one arm of a Phi.
        // Folded expressions above have no such storage guarantee.
        if (bits == 64 && !extension.sign && extension.width == 32 &&
            !function.layout.reading_calls.empty() &&
            definition <= bindings.size() && bindings[definition - 1].reuse_name) {
          const auto& source = *function.graph[definition - 1].operation;
          if (source.op == Op::kConstant && !source.symbolic_pc)
            return Constant(static_cast<std::uint32_t>(source.value), 64);
        }
        if ((word_index || (bits == 64 && !extension.sign && extension.width == 32)) &&
            LocalWidth(function, definition) == 32) {
          auto name = LocalName(function, definition);
          return word_index ? std::move(name) : "u64(" + name + ")";
        }
        value = LocalRead(function, definition, bits);
        if (widened_word && bits == 64 && !extension.width &&
            o.op == Op::kUnsignedField && !function.layout.reading_calls.empty())
          *widened_word = LocalWidth(function, definition) == 32;
        // LocalRead already narrows wider storage to the requested word.
        if (register_word && bits == 32 && !function.layout.reading_calls.empty())
          *register_word = true;
      }
    } else if (scalar.result_bits && o.op != Op::kConstant) {
      value = ScalarRead(function.layout.scalars, id, bits, pending);
    } else {
      value = Reg(id, bits);
      if (register_word) *register_word = bits == 32 && id != kRegisters.zero;
    }
    return ExtendOperand(bits, extension, std::move(value));
  };
  bool widened_word = false;
  auto left = o.op == Op::kStackAddress
                        ? (o.bits == 32 ? "u32(s.sp)" : "s.sp")
                        : operand(o.op == Op::kInsert ? o.dst : o.left,
                                  o.left_extension, binding.left, o.bits, o.left_stack,
                                  false, nullptr, &widened_word);
  const auto& plan = function.layout;
  const auto* child = binding.member_address ? plan.SubobjectAt(index) : nullptr;
  if (child && child->kind != native::SubobjectUse::Kind::kRecord)
    return DeclareSubobject(plan, *child, left);
  if (binding.element_field_bits)
    return "const abcd::native::ElementField<" + to_string(o.value) + ", " +
           to_string(binding.element_field_bits) + "> element_field" + to_string(index + 1) +
           "{" + left + "};";
  if (binding.member_address) {
    if (const auto* field = plan.FieldBaseAt(index + 1)) {
      if (argument_arrays) argument_arrays->field_base = true;
      const auto displacement = (o.op == Op::kSub ? "-" : "") + to_string(o.value);
      return "const abcd::native::FieldBase<" + displacement + ", " + to_string(field->offset) +
             ", " + to_string(field->bits) + "> field_base" + to_string(index + 1) + "{" + left + "};";
    }
  }
  const auto& entry = function.layout.stateful;
  const artifact::ParameterLayout* element = nullptr;
  // Express a proven subscript in bytes. Keep unsigned 64-bit arithmetic,
  // including the encoded extension, before applying the scale.
  const bool scaled = (o.op == Op::kAdd || o.op == Op::kSub) && o.bits == 64 && !commute &&
                      !o.immediate && (o.distance || binding.element_address) &&
                      o.distance < 64 && o.right < 32 &&
                      (o.right_extension.width || o.shift == native::Shift::kLeft);
  const bool entry_index = scaled && !binding.right && (entry.roles.indices & (1u << o.right)) &&
                           entry.Reads(index, o.right);
  if (scaled && (entry_index || binding.right) && argument_arrays && !binding.left &&
      !function.layout.parameter_layouts.empty())
    element = ElementProjection(function, o, index, binding.right);
  const bool local_element = !element && scaled && binding.element_address && argument_arrays &&
                             !o.flags && !o.left_stack && !o.right_stack &&
                             !o.left_extension.width;
  const auto* joined = plan.joined_elements.empty() ? nullptr :
      LayoutAt(plan.joined_elements, plan.joined_pointees, function.graph[index].Word(index) * 4);
  const auto* slice = SliceAt(plan, index + 1);
  const auto* computed = !plan.pointee_elements.empty() && binding.left
                             ? ElementAt(plan, function.graph[index].Word(index) * 4) : nullptr;
  bool right_word = false;
  const bool entry_copy = binding.entry_object && plan.reading_origins &&
      (plan.reading_origins->record_bases & (1u << (binding.entry_object - 1))) &&
      o.bits == 64 && o.RegisterMove(kRegisters.zero);
  auto right = entry_copy ? "object" + to_string(binding.entry_object - 1) + ".address"
               : o.op == Op::kMergeField ? operand(o.dst, {}, binding.right, o.bits)
               : o.op == Op::kExtractPair && !o.value
                   ? operand(o.right, {}, binding.left, o.bits)
               : o.immediate ? Constant(o.value, o.bits)
               : operand(o.right, o.right_extension, binding.right,
                         o.RightRegisterBits(), o.right_stack, computed || joined || slice || element || local_element,
                         &right_word);
  if (commute) left.swap(right);
  std::uint64_t factor = 0;
  if (computed || joined || slice) {
    // Evaluate the index here even if the first transfer is in another
    // block or the same register is subsequently defined again.
    if (o.op == Op::kSub) right = "0ull - (" + right + ")";
    const auto array = slice ? SliceExpression(plan, plan.joined_pointees[slice->layout], slice->level,
                                              binding.left, left)
                     : joined ? SliceExpression(plan, *joined, joined->slices.size(), binding.left, left)
                              : PointeeName(*computed);
    right = array + "[" + right + "]";
  } else if (element) {
    const auto bit = 1u << element->base;
    const bool record = function.layout.complete_fields & bit;
    // ElementProjection admits an immutable word copy of the same
    // entry, never a reload. A local record already owns its subscript.
    if (element->through_call && !record) {
      if (!(function.layout.element_arrays & bit)) argument_arrays->entries |= bit;
      right = plan.shared_elements & bit ? EntryElement(element->base)
              : binding.right ? Subscript(element->base, element->index, std::move(right))
                              : Subscript(function.layout, element->base, element->index);
      if (function.layout.element_arrays & bit) right += ".address";
    } else {
      right = ElementAddress(element->base);
    }
  } else if (local_element) {
    if (o.op == Op::kSub) right = "0ull - (" + right + ")";
    if (binding.entry_array) {
      const auto base = binding.entry_array - 1;
      argument_arrays->entries |= 1u << base;
      right = "array" + to_string(base) + "[" + right + "]";
    } else {
      argument_arrays->local = true;
      right = ArrayType(std::uint64_t{1} << o.distance) + "{" + left + "}[" + right + "]";
    }
  } else if (entry_index) {
    right += " * " + Constant(std::uint64_t{1} << o.distance, 64);
  } else if (o.right_extension.width && o.distance) {
    right = ShiftOperand(o, std::move(right));
  } else if (!o.immediate && o.distance && o.op != Op::kInsert &&
             o.op != Op::kConstant) {
    factor = binding.SelfScale(o);
    if (!factor) right = ShiftOperand(o, std::move(right));
  }
  if (o.op == Op::kCompareAdd || o.op == Op::kCompareSub) {
    const auto compare = o.op == Op::kCompareSub ? "sub_flags" : "add_flags";
    return ConditionalCompare(
        o, BranchPredicate(predicates, index), string(compare) + "(s, " + left + ", " + right + ");");
  }
  // The carry helper consumes old C and produces NZCV and Rd together.
  // A historical expression reads old C without repeating the flag write.
  const bool carry = form == AssignmentForm::kStatement && o.flags &&
                     (o.op == Op::kAddCarry || o.op == Op::kSubCarry);
  auto carry_value = [&] {
    auto condition = CarryPredicate(predicates, index);
    if (condition.empty()) condition = "s.c";
    if (o.op == Op::kSubCarry) right = "~" + right;
    return "add_carry_flags(s, " + left + ", " + right + ", " + condition + ")";
  };
  const auto accumulator = o.op == Op::kMultiplyAdd || o.op == Op::kMultiplySub
                               ? operand(o.extra, {}, binding.accumulator, o.bits)
                               : string{};
  // A dead entry input can take the representative zero. A local
  // definition or Phi in the same register is a different operand.
  const bool identity = scalar.result_bits && plan.scalars.ignored_inputs &&
      !binding.right && !o.immediate && !o.flags && !o.right_stack &&
      o.right < 32 && o.right != scalar.result_register &&
      ((plan.scalars.ignored_inputs & ~plan.scalars.local_outputs) & (1u << o.right)) &&
      (o.op == Op::kAsr || o.op == Op::kRor || o.op == Op::kLsl || o.op == Op::kLsr ||
       (o.PreservesLeftPrefix() && o.distance && o.shift == native::Shift::kLeft &&
        !o.left_extension.width && !o.right_extension.width && !o.left_stack &&
        !o.symbolic_pc && !commute && !element && !local_element && !computed && !joined && !slice));
  // A chain transfers its growing buffer through every left operand. Flag
  // writers still need the original operand below, even when Rd aliases it.
  using Reduction = native::ScalarBinding::Reduction;
  // Only an unchanged W read carries its own zero extension through
  // publication. A folded producer or an arithmetic result can be wider.
  bool narrow_result = o.bits == 32;
  auto expression = [&] {
    // LocalRead has widened the unsigned snapshot before the shift.
    // An inlined expression has no such storage guarantee.
    if (o.op == Op::kUnsignedField && o.bits == 64 && !o.field.source &&
        o.field.width == 32 && o.field.destination && widened_word)
      return "(" + left + " << " + to_string(o.field.destination) + ")";
    if (right_word && !commute && o.RegisterMove(kRegisters.zero)) {
      narrow_result = false;
      return std::move(right);
    }
    return Expression(o, o.flags ? string(left) : std::move(left), right, accumulator,
                      predicates, index, form);
  };
  bool frame_expression = false;
  auto frame_address = [&] {
    frame_expression = true;
    return Adjusted("s.sp", o.displacement);
  };
  auto value = child ? SubobjectAddress(plan, child->view)
               : binding.reuse_field_address
                   ? ((plan.scalar_fields & (1u << o.left))
                          ? "field" + to_string(o.left)
                          : FieldName(plan, *plan.Field(o.left, static_cast<std::int64_t>(o.value), {}))) + ".address"
               : carry ? carry_value()
               : identity ? std::move(left)
               : element || local_element || computed || joined || slice ? std::move(right)
               : binding.reduction == Reduction::kZero ? Constant(0, o.bits)
               : binding.reduction == Reduction::kLiteral ? Constant(plan.scalars.LiteralAt(index), o.bits)
               : binding.reduction == Reduction::kLeft ? (o.flags ? left : std::move(left))
               : binding.reduction == Reduction::kRight ? (o.flags ? right : std::move(right))
               : binding.reduction == Reduction::kAccumulator ? accumulator
               : factor ? std::move(left) + " * " + Constant(factor, o.bits)
               : o.DerivesFrameAddress() && !o.flags && !o.StackRegisterOffset()
                   ? frame_address()
               : expression();
  if (value.empty()) return {};
  if (binding.inline_next || form != AssignmentForm::kStatement) return value;
  if (o.LogicalStackWrite())
    return "s.sp = " + (o.bits == 32 ? "u32(" + value + ")" : value) + ";";
  if ((o.dst == kRegisters.zero || binding.discard_result) && carry)
    return value + ";";
  // Arithmetic flags consume the old inputs, including a loop-carried
  // destination. Logical flags instead use the newly computed narrow value.
  string result;
  if (buffer) buffer->Take(result);
  auto assign = [&](std::string_view destination, bool narrow) {
    result += destination;
    result += " = ";
    if (narrow) result += "u32(";
    result += value;
    if (narrow) result += ')';
    result += ';';
  };
  const bool arithmetic = o.flags &&
      (o.op == Op::kSub || o.op == Op::kAdd || o.op == Op::kStackAddress);
  if (arithmetic) {
    const bool subtract = o.op == Op::kSub || o.subtract_offset;
    result += subtract ? "sub_flags(s, " : "add_flags(s, ";
    result += left;
    result += ", ";
    result += right;
    result += ");";
  }
  const bool logical = o.flags && !arithmetic && !carry;
  // The flag effect remains live even when every path replaces Rd.
  if (binding.discard_result && o.flags) {
    if (logical) return "logical_flags(s, " + value + ");";
    return result;
  }
  if (binding.destination || binding.local || binding.initialize) {
    if (!result.empty()) result += "\n  ";
    const auto name = binding.destination ? binding.destination : index + 1;
    if (binding.decrement) return result + "--" + LocalName(function, name) + ";";
    // Keep the address and its fields in a single local. Physical register
    // publication and any non-field consumers read this same address.
    if (slice) return "const auto " + SliceName(index + 1) + " = " + value + ";";
    if (computed || joined)
      return "const auto " + ElementName(function.graph[index].Word(index) * 4) + " = " + value + ";";
    if (binding.array_view) {
      const auto& layout = plan.element_layouts[binding.array_view - 1];
      if (argument_arrays) argument_arrays->local = true;
      if (const auto remaining = static_cast<std::uint64_t>(layout.displacement) - o.value)
        return "const abcd::native::RecordArray<" + StrideLiteral(layout.stride) + ", u64, " +
               StrideLiteral(remaining) + "> container" + to_string(name) + "{{" + value + "}};";
      return "const " + ArrayType(layout.stride) + " entries" + to_string(name) + "{" + value + "};";
    }
    if (binding.local || binding.initialize) {
      result += o.bits == 32 ? "const u32 " : "const u64 ";
    } else {
      if (binding.declares_mutable)
        result += LocalWidth(function, name) == 32 ? "u32 " : "u64 ";
    }
    assign(LocalName(function, name), narrow_result && !binding.local && !binding.initialize);
    if (logical) result += "\n  logical_flags(s, " + LocalRead(function, name, o.bits) + ");";
    return result;
  }
  if (pending && (pending & (std::uint32_t{1} << o.dst))) {
    const auto& plan = function.layout.scalars;
    const bool wide = o.dst == scalar.result_register ? plan.result_storage_bits == 64
        : (plan.wide_local_outputs & (std::uint32_t{1} << o.dst)) != 0;
    if (wide && narrow_result) value = "u32(" + value + ")";
    return (wide ? "const u64 " : "const u32 ") + ScalarStorage(&plan, o.dst) + " = " +
           value + ";";
  }
  if (function.layout.scalars.result_storage_bits || function.layout.scalars.local_outputs)
    return ScalarStorage(&function.layout.scalars, o.dst) + " = " +
           (narrow_result ? "u32(" + value + ")" : value) + ";";
  if (scalar.result_bits) return "return " + value + ";";
  if (logical) result = "logical_flags(s, " + value + ");";
  if (o.dst != kRegisters.zero) {
    if (!result.empty()) result += "\n  ";
    const auto& stateful = function.layout.stateful;
    if (stateful.named_result == index || stateful.Joins(o.dst)) {
      if (narrow_result) value = "u32(" + value + ")";
      result += NamedResult(stateful, value, index);
    } else {
      if (direct_stack && frame_expression && o.immediate && !o.AdjustsStack() &&
          !narrow_result && !stateful.Aliases(o.dst) && result.empty())
        *direct_stack = true;
      assign(stateful.Aliases(o.dst) ? "inout" + to_string(o.dst) : Reg(o.dst, 64), narrow_result);
    }
  }
  return result;
}

struct ScalarSyntax {
  string declaration, expression;
};

// With no binding, describe the physical operands at the original read.
// A later reply must never refer to an out-of-scope local or reissue a load.
string ReadingLoad(const native::StructuredFunction& function, std::size_t index,
                   const native::ScalarBinding* binding, const Operation& op, unsigned result) {
  const auto location = [&] {
    if (binding) {
      if (binding->reading_subscript) return ReadingElement(function, index, *binding, op);
      auto field = ReadingField(function, *binding, op, index);
      if (!field.empty()) return field;
    }
    auto base = op.memory.stack ? string("s.sp")
        : binding && binding->right ? LocalRead(function, binding->right, 64) : Reg(op.left, 64);
    // Pair order follows increasing addresses in either byte order. LDPSW
    // extends each word independently, so use the memory element width.
    const bool second = op.HasPairedResult() && result == op.SecondResult();
    auto address = Adjusted(std::move(base), op.AccessDisplacement(second ? op.memory.bits / 8 : 0));
    if (op.memory.mode == native::AddressMode::kRegisterOffset)
      return IndexedAddress(op, std::move(address));
    return address;
  };
  return string(op.memory.sign ? "read_s" : "read_u") + to_string(op.memory.bits) +
         "(" + location() + ")";
}

// Produce definitions and direct invocations from the same ordered ABI
// signature. Reference operands always alias the actual state slot. Only
// snapshots may use a reaching local or a narrowed entry value.
// Use the proof for this operand only. Copies, state writes and checks
// preceding the call are still emitted at their own physical sites.
// Describe the producer at its own evaluation point. Never emit another
// load, read a register after the call, or guess which slots are arguments.
void DescribeReadingInputs(const native::StructuredFunction& function, std::size_t site,
                           const artifact::ReadingCall& call, native::ReadingOperands origins) {
  const auto offset = call.offset;
  const bool state_only = !call.function;
  const auto& bindings = function.layout.scalars.bindings;
  const auto& rows = origins.producers;
  auto it = std::ranges::lower_bound(rows, site, {}, &native::LocalArgument::site);
  for (; it != rows.end() && it->site == site; ++it) {
    const auto index = it->definition - 1;
    if (it->joined_input) {
      if (function.jump_operands) {
        if (index < origins.joined_integers.size())
          origins.output.push_back({offset, offset, it->reg, 64,
              Constant(origins.joined_integers[index], 64), artifact::ReadingInput::Evaluation::kJoined});
        continue;
      }
      if (index >= bindings.size()) continue;
      const auto& local = bindings[index];
      if (local.destination != it->definition || local.initialize || local.inline_next ||
          local.dead || local.discard_result || local.reuse_name) continue;
      const auto width = LocalWidth(function, it->definition);
      if (width != 32 && width != 64) continue;
      origins.output.push_back({offset, offset, it->reg, width,
          LocalRead(function, it->definition, width), artifact::ReadingInput::Evaluation::kJoined});
      continue;
    }
    const auto& point = function.graph[index];
    const auto& op = *point.operation;
    const auto bits = op.op == Op::kCall ? 64u : op.bits;
    if (bits != 32 && bits != 64) continue;
    const auto* binding = bindings.empty() ? nullptr : &bindings[index];
    using Evaluation = artifact::ReadingInput::Evaluation;
    auto evaluation = Evaluation::kAtDefinition;
    string expression;
    if (op.op == Op::kLoad && op.memory.pair && !function.jump_operands) {
      // A pair has no single scalar binding. Describe the original
      // physical address before writeback, independently for each lane.
      if (state_only && op.PlainIntegerTransfer())
        origins.output.push_back({offset, point.Word(index) * 4, it->reg, bits,
            ReadingLoad(function, index, nullptr, op, it->reg), Evaluation::kMemoryRead});
      continue;
    }
    // A target read can consume a previous call's normal-edge state.
    // Keep that site even if the pretty-printer also named the snapshot.
    // It proves neither the value's type nor the implementation invoked.
    if (op.op == Op::kCall && call.target_register == it->reg &&
        function.layout.reading_register < 32 && !call.address && !call.section_target &&
        !call.target_input && !call.function) {
      origins.output.push_back({offset, point.Word(index) * 4, it->reg, bits,
                                {}, Evaluation::kAfterReturn});
      if (it->reg != function.layout.reading_register)
        origins.output.back().reply_source = function.layout.reading_register + 1;
      continue;
    }
    {
      const auto& values = origins.prepared_values;
      if (const auto found = values.find(index); found != values.end()) {
        const auto& value = found->second;
        if (value.anchor_site && function.graph[*value.anchor_site].operation->DerivesFrameAddress()) {
          origins.output.push_back({offset, point.Word(index) * 4, it->reg, bits,
                                    PreparedExpression(function, value, bits), Evaluation::kStackAddress});
          auto& input = origins.output.back();
          input.detail.stack_displacement = static_cast<std::int32_t>(value.value);
          if (*value.anchor_site != index) input.stack_pointer_offset = *value.anchor_site * 4;
          continue;
        }
        const bool relative = value.anchor_site && bits == 64 && call.image_relative;
        if (state_only || relative || (function.jump_operands && !value.anchor_site)) {
          expression = !state_only && binding && binding->initialize && binding->destination == it->definition
                           ? LocalRead(function, it->definition, bits)
                           : PreparedExpression(function, value, bits);
          origins.output.push_back({offset, point.Word(index) * 4, it->reg, bits,
                                    std::move(expression), Evaluation::kImmutable});
          if (relative) {
            const auto& anchor = function.graph[*value.anchor_site];
            origins.output.back().pc_address = artifact::TargetLoad::TableBase{
                value.value, anchor.Word(*value.anchor_site) * 4, anchor.operation->distance};
          }
          continue;
        }
      }
    }
    // A declaration or a folded predecessor cannot stand alone at this site.
    const bool standalone = !binding || ((!index || !bindings[index - 1].inline_next) &&
                                        !binding->member_address && !binding->element_field_bits);
    if (binding && binding->initialize && binding->destination == it->definition) {
      expression = LocalRead(function, it->definition, bits);
      evaluation = Evaluation::kImmutable;
    } else if (op.op == Op::kCall) {
      if (state_only) continue;
      expression = Reg(it->reg, bits);
      evaluation = Evaluation::kAfterReturn;
    } else if (op.RegisterMove(kRegisters.zero)) {
      if (binding && function.layout.scalars.ImmutableReadingOperand(binding->right))
        evaluation = Evaluation::kImmutable;
      else if (op.right != kRegisters.zero && op.right != op.dst)
        evaluation = Evaluation::kRegisterRead;
      expression = binding && binding->right ? LocalRead(function, binding->right, bits)
                                              : Reg(op.right, bits);
    } else if (op.op == Op::kRelativeAddress && op.symbolic_pc && bits == 64) {
      // Use the original writer PC, including the page alignment step.
      // The function index is not an absolute machine address.
      expression = ProgramAddress(op, point.Word(index) * 4);
      evaluation = Evaluation::kImmutable;
    } else if (op.op == Op::kConstant && !op.symbolic_pc) {
      expression = Constant(op.value, bits);
      evaluation = Evaluation::kImmutable;
    } else if (op.DerivesFrameAddress() && op.immediate && !op.flags &&
               !op.StackRegisterOffset() && !op.AdjustsStack()) {
      // Capture the SP version at the writer. Even a plain copy is not
      // an immutable address when the stack moves before the transfer.
      evaluation = bits == 64 && std::in_range<std::int32_t>(op.displacement)
                       ? Evaluation::kStackAddress : Evaluation::kRegisterRead;
      expression = Adjusted("s.sp", op.displacement);
    } else if ((function.jump_operands && op.op == Op::kLoad && op.PlainIntegerTransfer()) ||
               op.ScalarOffsetRead() ||
               (binding && binding->reading_subscript && op.op == Op::kLoad && op.PlainScalarTransfer())) {
      // Only the result at this definition survives. Neither the base
      // register nor the addressed bytes need remain unchanged.
      evaluation = Evaluation::kMemoryRead;
      expression = ReadingLoad(function, index, binding, op, it->reg);
    } else if (state_only && op.PlainScalarRead()) {
      // Use physical operands for base updates and indices without a
      // proven subscript. Never substitute the updated address.
      evaluation = Evaluation::kMemoryRead;
      expression = ReadingLoad(function, index, nullptr, op, it->reg);
    } else if (standalone && (native::FlagDependentScalarWriter(op, kRegisters) ||
                              native::ScalarIntegerResult(op, kRegisters))) {
      // Observe flags and operands together before the write. Replaying
      // predicate discovery here could rescan an entire block per input.
      // A pure operation on captured values can describe a prepared
      // slot even if the physical registers have since changed. Keep
      // the original producer offset and the actual machine write.
      const auto& scalars = function.layout.scalars;
      if (binding && op.GeneralData() && !op.symbolic_pc &&
          native::ScalarBinding::PlainBinary(op, kRegisters) &&
          scalars.ImmutableReadingOperand(binding->left) &&
          (op.immediate || scalars.ImmutableReadingOperand(binding->right)))
        evaluation = Evaluation::kImmutable;
      // A known entry can lack a callable interface. Physical operands
      // share one read point. Keep mixed local/register expressions in
      // the projection unless a separate state or offset proof applies.
      else if (!binding || (!binding->left && !binding->right && !binding->accumulator) ||
               state_only || (op.immediate && (op.op == Op::kAdd || op.op == Op::kSub) &&
                              native::ScalarBinding::PlainBinary(op, kRegisters)))
        evaluation = Evaluation::kRegisterRead;
      native::PredicateCursor local(function, kRegisters);
      expression = Assignment(op, local, index, 0, nullptr, AssignmentForm::kAtDefinition);
      if (expression.empty()) evaluation = Evaluation::kAtDefinition;
      if (!expression.empty() && bits == 32) expression = "u32(" + expression + ")";
    }
    if (state_only && evaluation != Evaluation::kImmutable && evaluation != Evaluation::kMemoryRead &&
        evaluation != Evaluation::kRegisterRead && evaluation != Evaluation::kStackAddress) continue;
    origins.output.push_back({offset, point.Word(index) * 4, it->reg, bits, std::move(expression), evaluation});
    if (bits == 64 && op.RegisterMove(kRegisters.zero))
      origins.output.back().caller_base = it->caller_base;
    auto& input = origins.output.back();
    if (call.image_relative && bits == 64 && op.op == Op::kRelativeAddress &&
        op.symbolic_pc && evaluation == Evaluation::kImmutable)
      input.pc_address = artifact::TargetLoad::TableBase{
          static_cast<std::uint64_t>(op.displacement), input.definition_offset, op.distance};
    if (evaluation == Evaluation::kStackAddress)
      input.detail.stack_displacement = static_cast<std::int32_t>(op.displacement);
    if (evaluation == Evaluation::kImmutable && binding && op.RegisterMove(kRegisters.zero) &&
        op.right < kRegisters.zero && !input.caller_base) {
      const auto producer = function.layout.ReplySite(binding->right, op.right);
      if (!producer || *producer >= function.graph.size()) continue;
      const auto& prior = function.graph[*producer];
      if (!prior.operation || prior.operation->op != Op::kCall ||
          prior.Word(*producer) > UINT32_MAX / 4) continue;
      input.reply_source = op.right + 1;
      input.detail.reply_offset = static_cast<std::uint32_t>(prior.Word(*producer) * 4);
    }
  }
}

string LocalCallInput(const native::StructuredFunction& caller, const native::LocalArgument& local,
                      unsigned bits) {
  const auto& plan = caller.layout;
  if (bits == 64 && !plan.call_pointees.empty()) {
    const auto offset = caller.graph[local.site].Word(local.site) * 4;
    const auto& uses = plan.local_address_uses;
    auto it = std::ranges::lower_bound(uses, offset, {}, &artifact::LocalAddressUse::offset);
    for (; it != uses.end() && it->offset == offset; ++it) {
      const auto* shape = std::get_if<artifact::ParameterLayout>(&it->layout);
      if (it->index_offset || !shape || shape->base != local.reg) continue;
      const auto* view = CallViewAt(plan, it->definition);
      if (!view) continue;
      const auto* record = std::get_if<std::size_t>(&view->projection);
      const auto argument = static_cast<std::size_t>(it - uses.begin());
      if (!record || std::ranges::binary_search(plan.call_pointee_layouts[*record].arguments, argument))
        return RecordName(it->definition) + ".address";
    }
  }
  return LocalRead(caller, local.definition, bits);
}

ScalarSyntax EffectFunction(std::size_t id, const artifact::ScalarInterface& signature,
                            std::uint32_t references, artifact::ParameterRoles roles,
                            const native::StructuredFunction* caller = nullptr,
                            std::size_t site = 0, bool local = false) {
  const auto name = "effect_" + to_string(id);
  string parameters = caller ? "RegisterState&" : "RegisterState& s", arguments = "s";
  auto locals = caller ? caller->layout.scalars.ArgumentsAt(site)
                       : std::span<const native::LocalArgument>{};
  for (auto mask = signature.inputs; mask; mask &= mask - 1) {
    const unsigned reg = std::countr_zero(mask);
    const auto bits = signature.ParameterBits(reg);
    const bool reference = references & (1u << reg);
    if (reference) {
      parameters += ", u64&";
      if (!caller) parameters += " inout" + to_string(reg);
    } else if (caller) {
      parameters += bits == 64 ? ", u64" : ", u32";
    } else {
      parameters += (bits == 64 ? ", const u64 " : ", const u32 ") +
                    StateParameter(reg, roles.addresses, roles.NamedIndices());
    }
    if (!reference && !locals.empty() && locals.front().reg == reg) {
      arguments += ", " + LocalCallInput(*caller, locals.front(), bits);
      locals = locals.subspan(1);
    } else if (const auto updated = caller && !reference && bits == 64 && !caller->layout.address_updates.empty()
                   ? UpdatedArgument(*caller, site, reg) : string{}; !updated.empty()) {
      arguments += ", " + updated;
    } else if (caller && caller->layout.stateful.Reads(site, reg) &&
               (!reference || caller->layout.stateful.Aliases(reg))) {
      arguments += ", " + EntryValue(caller->layout, reg, bits);
    } else {
      arguments += ", " + Reg(reg, bits);
    }
  }
  if (local)
    return {"const auto execute = [](" + parameters + ") -> " +
                (signature.result_bits == 64 ? "u64" : "u32"), "execute(" + arguments + ")"};
  return {(signature.result_bits == 64 ? "u64 " : "u32 ") + name + "(" + parameters + ")",
          name + "(" + arguments + ")"};
}
enum class MemorySyntax { kDefinition, kCall, kForward };
struct MemorySignature {
  std::optional<unsigned> store_input;
  unsigned store_bits, load_bits;
};

ScalarSyntax MemoryFunction(std::size_t id, artifact::MemoryParameters inputs,
                            MemorySyntax syntax, MemorySignature signature,
                            const native::StructuredFunction* caller = nullptr,
                            std::size_t site = 0) {
  const auto [store_input, store_bits, load_bits] = signature;
  const auto base = inputs.base, index = inputs.index;
  const bool definition = syntax == MemorySyntax::kDefinition;
  const bool forward = syntax == MemorySyntax::kForward;
  const bool writer = store_bits != 0;
  unsigned width = MemoryIndexBits(inputs);
  const auto name = (writer ? "write_" : "read_") + to_string(id);
  string parameters = definition ? "RegisterState& s, const u64 " + InputAddress(base)
                                 : "RegisterState&, u64";
  const auto locals = caller ? caller->layout.scalars.ArgumentsAt(site)
                             : std::span<const native::LocalArgument>{};
  auto operand = [&](unsigned reg, unsigned bits, bool explicit_cast = false) {
    const auto it = std::ranges::find(locals, reg, &native::LocalArgument::reg);
    if (it == locals.end()) {
      if (caller && bits == 64 && !caller->layout.address_updates.empty()) {
        auto updated = UpdatedArgument(*caller, site, reg);
        if (!updated.empty()) return updated;
      }
      if (caller && caller->layout.stateful.Reads(site, reg))
        return EntryValue(caller->layout, reg, bits);
      return Reg(reg, explicit_cast ? 64 : bits);
    }
    return explicit_cast ? LocalName(*caller, it->definition) : LocalCallInput(*caller, *it, bits);
  };
  string arguments = "s, " + (forward ? InputAddress(base) : operand(base, 64));
  const bool shared_index = width && writer && store_input == index;
  if (width) {
    // W-index extension still happens in AddressExpression. A simultaneous
    // X-store needs the original high bits of the very same incoming value.
    if (shared_index && store_bits > width) width = store_bits;
    const bool signed_word = !writer && width == 32 && inputs.signed_index;
    const string type = signed_word ? "std::int32_t" : width == 32 ? "u32" : "u64";
    parameters += definition ? ", const " + type + " " + InputIndex(index) : ", " + type;
    if (forward) {
      arguments += ", " + InputIndex(index);
    } else {
      const auto offset = operand(index, width, signed_word);
      arguments += ", " + (signed_word ? type + "(" + offset + ")" : offset);
    }
  }
  if (writer && store_input && store_input != base && !shared_index) {
    const unsigned slot = *store_input;
    const unsigned bits = store_bits;
    const string type = bits == 8 ? "std::uint8_t" : bits == 16 ? "std::uint16_t" :
                        bits == 32 ? "u32" : "u64";
    parameters += ", const " + type + " input" + to_string(slot);
    if (forward) {
      arguments += ", input" + to_string(slot);
    } else {
      const auto value = operand(slot, 64, bits < 64);
      arguments += ", " + (bits == 64 ? value : type + "(" + value + ")");
    }
  }
  for (unsigned regs = inputs.scalar_inputs; regs; regs &= regs - 1) {
    const unsigned reg = std::countr_zero(regs);
    if (reg == base || (width && reg == index)) continue;
    const bool wide = (inputs.wide_inputs & (1u << reg)) != 0;
    const string type = wide ? "u64" : "u32";
    const auto input = "input" + to_string(reg);
    parameters += definition ? ", const " + type + " " + input : ", " + type;
    arguments += ", " + (forward ? input : operand(reg, wide ? 64 : 32));
  }
  const auto result_type = writer ? "void " : load_bits == 32 ? "u32 " : "u64 ";
  return {result_type + name + "(" + parameters + ")", name + "(" + arguments + ")"};
}

ScalarSyntax ScalarFunction(const artifact::ScalarInterface& scalar,
                            std::size_t index,
                            const native::ScalarPlan* caller = nullptr,
                            std::uint32_t outputs = 0,
                            const native::StructuredFunction* function = nullptr,
                            std::size_t site = 0, string* prologue = nullptr) {
  auto locals = function ? function->layout.scalars.ArgumentsAt(site)
                         : std::span<const native::LocalArgument>{};
  string parameters, arguments;
  for (unsigned id = 0; id < kRegisters.size; ++id) {
    const auto bit = std::uint32_t{1} << id;
    if (!(scalar.inputs & bit)) continue;
    if (!parameters.empty()) {
      parameters += ", ";
      arguments += ", ";
    }
    const auto width = scalar.ParameterBits(id);
    const unsigned bits = width == 64 ? 64 : 32;
    const auto slot = to_string(id);
    if (width < 32) {
      const char* type = width == 8 ? "std::uint8_t" : "std::uint16_t";
      parameters += type;
      parameters += " low" + slot;
      arguments += type;
      arguments += '(';
      // Restore W-register semantics before any operation (including
      // predicates). Narrow integer operands promote to signed int in C++.
      if (prologue)
        *prologue += "  const u32 input" + slot + " = low" + slot + ";\n";
    } else {
      parameters += (bits == 64 ? "u64 input" : "u32 input") + slot;
    }
    if (!locals.empty() && locals.front().reg == id) {
      arguments += LocalRead(*function, locals.front().definition, bits);
      locals = locals.subspan(1);
    } else {
      arguments += caller ? ScalarRead(*caller, id, bits)
                   : function && function->layout.stateful.Reads(site, id)
                       ? EntryValue(function->layout, id, bits) : Reg(id, bits);
    }
    if (width < 32) arguments += ')';
  }
  const bool multi = outputs != 0;
  auto references = multi && function ? function->layout.scalars.OutputsAt(site)
                                      : std::span<const native::LocalArgument>{};
  for (; outputs; outputs &= outputs - 1) {
    const unsigned id = std::countr_zero(outputs);
    if (!parameters.empty()) {
      parameters += ", ";
      arguments += ", ";
    }
    parameters += "u64& output" + to_string(id);
    if (!references.empty() && references.front().reg == id) {
      arguments += "value" + to_string(references.front().definition);
      references = references.subspan(1);
    } else {
      arguments += caller ? "output" + to_string(id) : Reg(id, 64);
    }
  }
  const auto name = (multi ? "compute_" : "scalar_") + to_string(index);
  return {(scalar.result_bits == 32 ? "u32 " : "u64 ") + name + "(" +
              parameters + ")",
          name + "(" + arguments + ")"};
}
string SourcePrelude(const Source& source) {
  string prelude;
  if (source.address_arrays || source.uses_local_address_array || source.uses_field_base ||
      std::ranges::any_of(source.pointee_layouts, [](const auto& layout) { return layout.stride; }))
    prelude += "#include \"abcd/native/address_array.h\"\n";
  if (source.scalar_arrays || source.strided_fields || source.scalar_fields || !source.address_fields.empty() ||
      std::ranges::any_of(source.frame_slots, &artifact::FrameSlot::stack_view) ||
      !source.reloaded_pointee_layouts.empty() ||
      std::ranges::any_of(source.joined_pointees, [](const auto& view) { return !view.members.empty(); }) ||
      !source.call_pointee_layouts.empty() ||
      !source.pointee_layouts.empty())
    prelude += "#include \"abcd/native/guest_field.h\"\n";
  if (!source.subobject_instances.empty())
    prelude += "#include \"abcd/native/guest_subobject.h\"\n";
  return prelude;
}
template<class Capture>
void VisitReturnRegisters(native::ReturnChecks registers, Capture capture) {
  for (auto mask = registers.general; mask; mask &= mask - 1) {
    const unsigned id = std::countr_zero(mask);
    capture("entry_x" + to_string(id), Reg(id, 64), "general", id);
  }
  for (auto mask = registers.vector_low64; mask; mask &= mask - 1) {
    const unsigned id = std::countr_zero(mask);
    capture("entry_d" + to_string(id), "s.vectors[" + to_string(id) + "][0]", "vector_low64", id);
  }
}

string ReturnCondition(string* text, native::ReturnChecks registers, std::int64_t stack_offset = 0) {
  if (text) *text += "  const u64 entry_sp = s.sp;\n";
  string condition = "s.sp == entry_sp";
  if (stack_offset < 0) condition += " - " + Constant(0 - std::uint64_t(stack_offset), 64);
  if (stack_offset > 0) condition += " + " + Constant(stack_offset, 64);
  VisitReturnRegisters(registers, [&](const string& saved, const string& reg, const char*, unsigned) {
    if (text) *text += "  const u64 " + saved + " = " + reg + ";\n";
    condition += " && " + reg + " == " + saved;
  });
  return condition;
}
}  // namespace

string DefineOpenReturnObserver(native::ReturnChecks checks, unsigned link) {
  if (link >= 32 || !(checks.general & (1u << link))) return {};
  // Capture exactly the ABI projection. The state itself remains borrowed.
  string text = "template<class Machine>\n"
                "auto observe_open_return(const Machine& s, bool& matched) {\n";
  const auto condition = ReturnCondition(&text, checks);
  text += "  return [=, &matched](const Machine& s, u64 target) {\n"
          "    matched = target == entry_x" + to_string(link) + " && " + condition +
          ";\n  };\n}\n";
  // A reply's actual destination establishes resumption. The guest
  // need not retain the published link in its volatile link register.
  checks.general &= ~(1u << link);
  text += R"cpp(struct OpenResumeChanges {
  unsigned general = 0, vector_low64 = 0;
  bool stack_pointer = false;
  bool any() const { return general || vector_low64 || stack_pointer; }
  void include(OpenResumeChanges other) {
    general |= other.general;
    vector_low64 |= other.vector_low64;
    stack_pointer |= other.stack_pointer;
  }
};
template<class Machine>
auto capture_open_resume(const Machine& s) {
  const u64 entry_sp = s.sp;
)cpp";
  string compare = "  return [=](const Machine& s) {\n"
                   "    OpenResumeChanges changed;\n"
                   "    changed.stack_pointer = s.sp != entry_sp;\n";
  VisitReturnRegisters(checks, [&](const string& saved, const string& reg, const char* bank, unsigned id) {
    text += "  const u64 " + saved + " = " + reg + ";\n";
    compare += "    if (" + reg + " != " + saved + ") changed." + bank + " |= 1u << " + to_string(id) + ";\n";
  });
  return text + compare + "    return changed;\n  };\n}\n";
}

void DefineChecked(artifact::CheckedSource& checked, std::size_t index,
                   artifact::EntryRegion::StopStatement stop,
                   std::span<const artifact::DispatchStop> failures) {
  auto& source = checked.body;
  if (checked.incomplete_before)
    source.text.replace(stop.begin, stop.end - stop.begin, "  { completed = false; return; }\n");
  auto text = SourcePrelude(source) +
      "// False leaves the actual return state in s. Do not resume the caller.\n"
      "[[nodiscard]] bool checked_function_" + to_string(index) + "(RegisterState& s) {\n";
  auto condition = ReturnCondition(&text, {checked.checked_registers, checked.checked_vector_low64});
  if (checked.delegates_to_body) {
    const auto function = "function_" + to_string(index);
    source.text = text + "  void " + function + "(RegisterState&);\n  " + function +
                  "(s);\n  return " + condition + ";\n}\n";
    return;
  }
  // All original returns leave this local body. There is no public
  // unchecked helper, and memory faults bypass the normal exit test.
  ScalarSyntax syntax{"const auto execute = [](RegisterState& s)", "execute(s)"};
  if (!checked.dependencies.empty() || checked.incomplete_before || checked.guarded_dispatch ||
      checked.checks_closed_tail || !checked.call_frame_checks.empty()) {
    text += "  bool completed = true;\n";
    syntax.declaration = "const auto execute = [&](RegisterState& s)";
    condition = "completed && (" + condition + ")";
  }
  string commit;
  if (source.stateful.result_bits) {
    syntax = EffectFunction(index, source.stateful, source.stateful_references,
                            source.stateful_roles, nullptr, 0, true);
    if (source.adapter_commits_result) commit = Reg(source.stateful.result_register, 64) + " = ";
  }
  text += "  " + syntax.declaration + " {\n";
  for (std::string_view lines = source.text; !lines.empty();) {
    const auto end = lines.find('\n');
    text += "  ";
    auto line = lines.substr(0, end);
    if (!failures.empty()) {
      const auto offset = source.text.size() - lines.size();
      if (failures.front().begin < offset + line.size()) {
        const auto [begin, finish] = failures.front();
        if (begin < offset || finish > offset + line.size()) {
          source.text.clear();
          return;
        }
        text.append(line.substr(0, begin - offset));
        text += "void(completed = false)";
        line.remove_prefix(finish - offset);
        failures = failures.subspan(1);
      }
    }
    text.append(line);
    text += '\n';
    if (end == std::string_view::npos) break;
    lines.remove_prefix(end + 1);
  }
  if (!failures.empty()) {
    source.text.clear();
    return;
  }
  source.text = text + "  };\n  " + commit + syntax.expression + ";\n  return " + condition + ";\n}\n";
}

std::string DefineReturnView(std::size_t index, unsigned result_register,
                             std::uint64_t stride, const artifact::AddressMembers& members,
                             std::int64_t displacement, const artifact::AddressMembers& prefix,
                             std::span<const std::uint64_t> slice_strides,
                             std::span<const artifact::ReturnPointee> pointees) {
  if (result_register >= kRegisters.zero ||
      !native::ValidReturnView(stride, members, displacement, prefix, slice_strides) ||
      (!pointees.empty() && !native::ValidReturnPointees(members, prefix, pointees))) return {};
  const auto suffix = to_string(index);
  const auto record = "ReturnView" + suffix;
  auto type = stride ? "ReturnArray" + suffix : record;
  string body = "\n// Optional projection of observed uses. No guest memory is read by the view.\n"
                "#include \"abcd/native/guest_field.h\"\n";
  if (stride || std::ranges::any_of(pointees, &artifact::ReturnPointee::stride))
    body += "#include \"abcd/native/address_array.h\"\n";
  // Children precede parents in source. IDs are stable regardless of
  // caller discovery order. Each edge participates in exactly one range.
  const auto child_prefix = record + "Child";
  auto end = pointees.size();
  for (auto node = end + 1; node-- > 0;) {
    auto begin = end;
    while (begin && pointees[begin - 1].parent == node) --begin;
    const auto* child = node ? &pointees[node - 1] : nullptr;
    const auto step = child ? child->stride : stride;
    const auto steps = child ? std::span<const std::uint64_t>(child->slice_strides) : slice_strides;
    const auto delta = child ? child->displacement : displacement;
    const auto& fields = child ? child->members : members;
    const auto& head = child ? child->prefix : prefix;
    const auto name = node ? child_prefix + to_string(node) : type;
    const auto element = node ? (step ? name + "Element" : name) : record;
    auto split = begin;
    while (split < end && !pointees[split].in_header) ++split;
    body += DeclareRecord(element, fields, "", pointees.subspan(begin, split - begin),
                          begin + 1, child_prefix);
    if (step) {
      const auto header = node ? name + "Header" : "ReturnHeader" + suffix;
      if (!head.empty())
        body += DeclareRecord(header, head, "", pointees.subspan(split, end - split),
                              split + 1, child_prefix);
      const auto array = node && !steps.empty() ? name + "Array" : name;
      body += "using " + array + " = abcd::native::RecordArray<" + StrideLiteral(step) + ", " + element;
      if (delta || !head.empty()) body += ", " + to_string(delta);
      if (!head.empty()) body += ", " + header;
      body += ">;\n";
      if (!steps.empty()) {
        const auto slices = node ? name : "ReturnSlices" + suffix;
        body += "// Supply extended, direction-adjusted indices. Slices may overlap.\n";
        auto inner = array;
        for (auto i = steps.size(); i-- > 0;) {
          auto layer = i ? slices + "Level" + to_string(i) : slices;
          body += "using " + layer + " = " + ArrayType(steps[i], inner) + ";\n";
          inner = std::move(layer);
        }
        if (!node) type = slices;
      }
    }
    end = begin;
  }
  const auto values = Reg(result_register, 64);
  return body + "[[nodiscard]] " + type + " function_" + suffix + "_view(RegisterState& s) {\n"
         "  function_" + suffix + "(s);\n  return {" + values + "};\n}\n";
}

void DefineFunction(Source& source, std::size_t index) {
  const auto prelude = SourcePrelude(source);
  const auto& scalar = source.extra_outputs ? source.computation : source.scalar;
  const auto suffix = to_string(index);
  const auto adapter = "void function_" + suffix + "(RegisterState& s) {\n";
  if (source.load_result || source.store_bits) {
    const auto syntax = MemoryFunction(index, source.memory_parameters, MemorySyntax::kDefinition,
                                       {source.store_input, source.store_bits, source.load_bits});
    const auto commit = source.load_result ? Reg(*source.load_result, 64) + " = " : "";
    source.text = prelude + syntax.declaration + " {\n" + source.text + "}\n" + adapter + "  " +
                  commit + syntax.expression + ";\n}\n";
    return;
  }
  if (source.stateful.result_bits) {
    const auto& signature = source.stateful;
    const auto syntax = EffectFunction(index, signature, source.stateful_references, source.stateful_roles);
    const auto commit = source.adapter_commits_result ? Reg(signature.result_register, 64) + " = " : "";
    source.text = prelude + syntax.declaration + " {\n" + source.text + "}\n" +
                  adapter + "  " + commit + syntax.expression + ";\n}\n";
    return;
  }
  if (!scalar.result_bits) {
    source.text = prelude + "// Unsigned register-state semantics.\n" + adapter +
                  source.text + "}\n";
    return;
  }
  string prologue;
  auto [declaration, expression] =
      ScalarFunction(scalar, index, nullptr, source.extra_outputs, nullptr, 0, &prologue);
  source.text = prelude + "// Observed integer inputs and result, unsigned bit patterns.\n" +
                declaration + " {\n" + prologue + source.text + "}\n" + adapter + "  " +
                Reg(scalar.result_register, 64) + " = " + expression + ";\n}\n";
}

// Emit the same reply steps checked by VerifyCallReplies. A service
// has a dynamic continuation flag. An ordinary call's scope is fixed.
enum class ReplyProtocol { kCall, kSupervisor, kRangeEnd };
static void AppendReply(string& output, ReplyProtocol protocol, std::size_t indent = 0) {
  const bool supervisor = protocol == ReplyProtocol::kSupervisor;
  const bool handoff = protocol == ReplyProtocol::kRangeEnd;
  auto line = [&](std::string_view text) {
    output.append(indent + (handoff ? 4 : 6), ' ');
    output += text;
    output += '\n';
  };
  for (auto action : resume_steps) {
    switch (action) {
      case ResumeStep::kRequest:
        if (handoff) line("const auto& reply = env.call_with_resume(s, pc, target);");
        else if (supervisor) line("const auto& reply = context.supervisor_with_resume(state, pc, immediate);");
        else line("const auto& reply = context.call_with_resume(state, pc, target);");
        break;
      case ResumeStep::kStop:
        line(handoff ? "if (!static_cast<bool>(reply.resumed)) return;"
                     : "if (!static_cast<bool>(reply.resumed)) return false;");
        break;
      case ResumeStep::kCaptureDestination:
        line("const u64 destination = reply.destination;");
        break;
      case ResumeStep::kContinueAtLink:
        if (!handoff)
          line(supervisor ? "if (local_successor && destination == pc + 4) return true;"
                          : "if (destination == pc + 4) return true;");
        break;
      case ResumeStep::kRedirect:
        line(handoff ? "env.redirect(s, pc, destination);" : "context.redirect(state, pc, destination);");
        break;
      case ResumeStep::kExit:
        line(handoff ? "return;" : "return false;");
        break;
    }
  }
}

native::Result Render(const native::StructuredFunction& function) {
  using native::Transfer;
  native::PredicateCursor predicate_cursor(function, kRegisters);
  const auto& [graph, plan, count, order, cleanups, cleanup_body, open, stop_statement,
               dispatch_stops, stop_point, jump_operands] = function;
  // Consume the requested protocol before resetting per-emission proofs.
  const bool supervisor_events = open && open->supervisor_events;
  const bool range_exit = open && open->range_exit;
  const auto fragmented = open ? open->fragmented_instructions : 0;
  const bool instruction_stops = open && open->instruction_stops;
  const bool no_local_exit = open && open->no_local_exit;
  const auto taken_exits = open ? open->taken_exits : 0;
  // The input bytes are borrowed. Every proof belongs to this emission,
  // including when an early return rejects the new layout.
  if (open) *open = native::OpenLowering{open->code};
  PairLoads pairs;
  if (!plan.jump_entries.empty()) pairs.jump_end = graph.size();
  auto packed_words = std::span(plan.packed_words);
  const auto& layout = plan.points;
  const bool transformed_read = plan.load_result && plan.scalars.read_transform_bits;
  const bool structured_read = transformed_read && !plan.points.empty();
  const bool linear_read = transformed_read && !structured_read;
  const bool computed_store = plan.store_operand && plan.scalars.computed_store;
  if (!plan.dispatch.empty() && (plan.load_result || plan.store_operand || plan.scalars.constant_result ||
                           plan.scalars.selection.predicate_count || !plan.reading_calls.empty() || open))
    return Failure{plan.dispatch.front().site.origin, "conflicting_dispatch_layout", artifact::Stage::kRender};
  if ((plan.load_result && !transformed_read) || (plan.store_operand && !computed_store)) {
    const auto& op = *graph.front().operation;
    if (op.op == Op::kTailCall) {
      const auto& call = plan.state_calls.front();
      const auto syntax = MemoryFunction(graph.front().target, plan.memory_parameters,
                                         MemorySyntax::kForward,
                                         {call.store_input, call.store_bits, call.load_bits});
      return Source{"  " + syntax.declaration + ";\n  " + (plan.load_result ? "return " : "") +
                    syntax.expression + ";\n", count};
    }
    const auto* use = plan.address_uses.empty() ? nullptr : &plan.address_uses.front();
    string body;
    DeclareAddressViews(body, plan);
    body += "  " + MemoryStatement(op, order, 0, nullptr, function, use, 0, pairs) + "\n";
    return Source{std::move(body), count};
  }
  if (const auto value = plan.scalars.constant_result) {
    const auto& scalar = plan.scalars.interface_facts;
    return Source{"  return " + Constant(*value, scalar.result_bits) + ";\n",
                  count, 0, scalar};
  }
  string body;
  // Reading and open views publish state at instruction boundaries.
  // One initial allocation also accommodates the observer declarations.
  const bool state_view = plan.reading_origins || !plan.reading_calls.empty();
  if (state_view) body.reserve(graph.size() * (open ? 64 : 40));
  const auto& selection = plan.scalars.selection;
  auto declare_value = [&](std::uint32_t name, std::size_t indent) {
    body.append(indent, ' ');
    body += LocalWidth(function, name) == 32 ? "const u32 " : "const u64 ";
    body += LocalName(function, name) + " = ";
  };
  auto expression = [&](std::size_t first, std::size_t end, unsigned indent,
                        std::uint32_t inputs = 0) {
    FoldedExpression prefix;
    for (auto i = first; i < end; ++i) {
      if (plan.scalars.Elided(i, *graph[i].operation)) continue;
      auto value = Assignment(*graph[i].operation, predicate_cursor, i, inputs, &prefix,
                              AssignmentForm::kExpression);
      if (value.empty() || !prefix.text.empty()) return string{};
      const auto* binding = plan.scalars.bindings.empty() ? nullptr : &plan.scalars.bindings[i];
      const bool mirror = linear_read && binding && binding->write_state &&
                          graph[i].operation->dst != plan.load_result;
      if (binding && (!binding->inline_next || mirror) &&
          (binding->initialize || (linear_read && binding->local))) {
        const auto name = binding->destination ? binding->destination : i + 1;
        declare_value(name, indent);
        body += value + ";\n";
        if (mirror) {
          body.append(indent, ' ');
          body += Reg(graph[i].operation->dst, 64) + " = " + LocalName(function, name) + ";\n";
        }
      } else {
        prefix.text = std::move(value);
        prefix.definition = i + 1;
      }
    }
    return std::move(prefix.text);
  };
  if (const auto predicates = selection.predicate_count) {
    const auto join = selection.join;
    const auto terminal = graph.size() - 1;
    const auto& scalar = plan.scalars.interface_facts;
    if (selection.scoped) {
      if (selection.phi) {
        body += selection.phi_bits == 32 ? "  u32 value" : "  u64 value";
        body += to_string(selection.phi) + ";\n";
      }
      body += predicates == 1 ? "  if " : "  if (";
    } else if (selection.phi) {
      declare_value(selection.phi, 2);
    } else {
      body += "  return ";
    }
    const bool wrap = !selection.scoped && predicates != 1;
    if (wrap) body += '(';
    std::size_t leaf = 0;
    AppendPredicate(body, predicate_cursor, leaf, true);
    if (wrap) body += ')';
    if (selection.scoped) body += predicates == 1 ? " {\n" : ") {\n";
    const auto taken = selection.entry_bits && !selection.fallthrough_entry
                           ? ScalarRead(plan.scalars, scalar.result_register, selection.entry_bits)
                           : expression(selection.target, join, 4);
    if (taken.empty()) return Failure{0, "missing_scalar_expression", artifact::Stage::kRender};
    if (selection.scoped) {
      if (selection.phi)
        body += "    value" + to_string(selection.phi) + " = " + taken + ";\n  } else {\n";
      else
        body += "    return " + taken + ";\n  }\n";
    }
    const auto fallthrough = selection.fallthrough_entry
                                 ? ScalarRead(plan.scalars, scalar.result_register, selection.entry_bits)
                                 : expression(predicates, selection.fallthrough_end, selection.phi ? 4 : 2);
    if (fallthrough.empty()) return Failure{0, "missing_scalar_expression", artifact::Stage::kRender};
    if (!selection.scoped)
      body += " ? " + taken + " : " + fallthrough + ";\n";
    else if (selection.phi)
      body += "    value" + to_string(selection.phi) + " = " + fallthrough + ";\n  }\n";
    else
      body += "  return " + fallthrough + ";\n";
    if (selection.phi) {
      const auto result = expression(join, terminal, 2);
      if (result.empty())
        return Failure{graph[join].Word(join) * 4, "missing_scalar_expression", artifact::Stage::kRender};
      body += "  return " + result + ";\n";
    }
    return Source{std::move(body), count, 0, plan.scalars.interface_facts};
  }
  std::size_t indent = 0;
  auto append_number = [&](std::uint64_t value) { AppendNumber(body, value); };
  const bool rebased = plan.open_image_function.has_value();
  auto begin_address_line = [&](std::string_view prefix, std::uint64_t address) {
    body.append(indent, ' ');
    body += prefix;
    if (rebased) body += "image_bias + ";
    append_number(address);
    body += "ull";
  };
  auto emit_copy = [&](std::string_view target, std::string_view value, unsigned declare_bits = 0) {
    body.append(indent + 2, ' ');
    if (declare_bits) body += declare_bits == 32 ? "const u32 " : "const u64 ";
    body += target;
    body += " = ";
    body += value;
    body += ";\n";
  };
  auto emit = [&](std::string_view lines) {
    if (!indent) {
      body += lines;
      return;
    }
    while (!lines.empty()) {
      body.append(indent, ' ');
      const auto newline = lines.find('\n');
      if (newline == lines.npos) {
        body += lines;
        break;
      }
      body += lines.substr(0, newline + 1);
      lines.remove_prefix(newline + 1);
    }
  };
  StatementBuffer buffer;
  auto emit_statement = [&](string& statement) {
    // Preserve the statement's continuation spaces without allocating
    // another string to wrap a pair load or writeback in whitespace.
    body += "  ";
    emit(statement);
    if (statement.empty() || statement.back() == '\n') body.append(indent, ' ');
    body += '\n';
    buffer.Recycle(statement);
  };
  ArgumentArrays argument_arrays;
  auto emit_view = [&](std::size_t site, const native::FrameAccess* slot = nullptr) {
    const auto definition = graph[site].Word(site) * 4;
    if (plan.reading_origins && plan.scalars.bindings[site].initialize &&
        plan.scalars.bindings[site].repeated_address) {
      const auto& fields = plan.reading_origins->loaded_fields;
      auto it = std::ranges::lower_bound(fields, site + 1, {}, &native::ReadingOrigins::LoadedField::definition);
      for (; it != fields.end() && it->definition == site + 1; ++it) {
        const auto& op = *graph[it->site].operation;
        emit("  const " + FieldType(op.memory.bits, it->address) + " " + LoadedFieldName(site + 1, op) +
             "{" + Adjusted(LocalName(function, site + 1, slot), op.AccessDisplacement()) + "};\n");
      }
    }
    const auto& binding = plan.scalars.bindings[site];
    if (binding.HasReadingArrays()) {
      const auto origin = LocalName(function, site + 1, slot);
      const auto arrays = [&](unsigned widths, bool byte_offsets) {
        for (; widths; widths &= widths - 1) {
          const auto bytes = 1u << std::countr_zero(widths);
          const auto stride = byte_offsets ? 1u : bytes;
          emit(DeclareFieldArray(stride, bytes * 8, ReadingArrayName(function, site, bytes * 8, stride),
                                 origin));
        }
      };
      arrays(binding.reading_elements, false);
      arrays(binding.reading_byte_offsets, true);
      return;
    }
    if (const auto* view = CallViewAt(plan, definition)) {
      string type;
      if (const auto* field = std::get_if<native::ControlLayout::CallView::Field>(&view->projection)) {
        type = "abcd::native::PointeeField<" + to_string(field->displacement) + ", " +
               to_string(field->bits) + ">";
        argument_arrays.field_base = true;
      } else {
        type = CallRecordType(plan.call_pointee_layouts[std::get<std::size_t>(view->projection)]);
      }
      emit("  const " + type + " " + RecordName(definition) + "{" +
           LocalName(function, site + 1, slot) + "};\n");
    } else if (const auto* shared = ReloadAt(plan, definition)) {
      const auto type = shared->stride ? ArrayType(shared->stride, StoredType(*shared)) : StoredType(*shared);
      const auto name = shared->stride ? ElementArrayName(definition) : RecordName(definition);
      emit("  const " + type + " " + name + "{" + LocalName(function, site + 1, slot) + "};\n");
    } else if (const auto* pointee = PointeeAt(plan, definition))
      emit(DeclarePointee(*pointee, LocalName(function, site + 1, slot)));
  };
  const auto& scalar = plan.scalars.BodyInterface();
  // A layout that wraps the entry in a nested scope cannot expose a
  // declaration there to the entire function. Keep prologue storage.
  auto pending = plan.scalars.entry_constants;
  if (!plan.ranges.empty() && (plan.ranges.front().kind != native::LayoutRange::Kind::kBlock ||
                               plan.ranges.front().first != 0))
    pending = 0;
  string publications;
  FoldedExpression folded;
  string return_statement =
      plan.scalars.result_storage_bits ? "return result;\n" : "return;\n";
  if (state_view) return_statement = "return_to(s.x30, s);\n";
  // Even a const-reference observer must receive a value independent of
  // the register file it can mutate during the same event.
  if (plan.open_call_base) return_statement = "return env.return_to(s, u64(s.x30));\n";
  native::CallSiteCursor call_sites(plan.reading_calls);
  native::DispatchCursor dispatch_sites(plan.dispatch);
  OpenStateChecks state_checks(open && plan.open_call_base && plan.scalars.bindings.empty() &&
                         plan.frame.accesses.empty() && plan.address_uses.empty() &&
                         plan.stateful.entry_reads.empty() && plan.local_selections.empty() &&
                         !plan.transfer_checks && !cleanups && !cleanup_body &&
                         !plan.stateful.signature.result_bits && !plan.scalars.interface_facts.result_bits &&
                         !plan.scalars.result_storage_bits && !plan.scalars.extra_outputs &&
                         !plan.load_result && !plan.store_operand && plan.state_calls.empty() &&
                         plan.scalar_calls.empty() && plan.loop_publications.empty()
                             ? open->code : artifact::Bytes{}, graph, plan.open_call_base, plan.ranges,
                             plan.open_image_function, range_exit, fragmented, taken_exits);
  // Record failure expressions as they are emitted. The checked projection
  // changes only their completion protocol, never the target or the guard.
  const auto emit_failure = [&](const string& prefix, std::string_view failure) {
    string line = prefix;
    line.append(failure);
    line += ";\n";
    emit(line);
    const auto end = body.size() - 2;
    if (dispatch_stops) dispatch_stops->push_back({end - failure.size(), end});
  };
  constexpr std::string_view invalid_return = "s.incomplete_return()";
  string dispatch_condition;
  if (plan.transfer_checks && !plan.dispatch.empty()) {
    dispatch_condition = ReturnCondition(&body, plan.transfer_checks);
  }
  const auto emit_return = [&](const string& prefix) {
    if (dispatch_condition.empty()) emit(prefix + return_statement);
    else emit_failure(prefix + "return (" + dispatch_condition + ") ? void() : ", invalid_return);
  };
  const auto& stateful = plan.stateful.signature;
  if (stateful.result_bits) {
    if (plan.stateful.named_result || plan.stateful.joined_result) {
      if (!plan.stateful.declare_at_definition && !plan.stateful.direct_return &&
          plan.stateful.joined_initializer == SIZE_MAX)
        emit(stateful.result_bits == 64 ? "  u64 result;\n" : "  u32 result;\n");
      return_statement = "return result;\n";
      if (const auto site = plan.stateful.named_result;
          site && !plan.scalars.bindings.empty() &&
          (plan.scalars.bindings[*site].local || plan.scalars.bindings[*site].initialize))
        return_statement = "return " + LocalName(function, *site + 1) + ";\n";
    } else {
      const auto reg = stateful.result_register;
      const auto value = plan.stateful.Aliases(reg) ? EntryValue(plan, reg, stateful.result_bits)
                                                   : Reg(reg, stateful.result_bits);
      return_statement = "return " + value + ";\n";
    }
  }
  if (structured_read) {
    if (plan.scalars.bindings.size() != graph.size())
      return Failure{0, "missing_scalar_expression", artifact::Stage::kRender};
  } else if (plan.scalars.result_storage_bits &&
             !(pending & (std::uint32_t{1} << scalar.result_register))) {
    string declaration =
        plan.scalars.result_storage_bits == 64 ? "  u64 result" : "  u32 result";
    if (scalar.inputs & (std::uint32_t{1} << scalar.result_register))
      declaration += " = input" + to_string(scalar.result_register);
    else if (plan.scalars.ignored_inputs &
             (std::uint32_t{1} << scalar.result_register))
      declaration += " = 0u";
    emit(declaration + ";\n");
  } else if (!plan.scalars.result_storage_bits && plan.scalars.extra_outputs &&
             (scalar.inputs & (std::uint32_t{1} << scalar.result_register))) {
    return_statement = "return input" + to_string(scalar.result_register) + ";\n";
  }
  const auto selected_output = !plan.local_selections.empty() && !plan.local_selections.front().name
                                   ? std::uint32_t{1} << plan.local_selections.front().output
                                   : 0u;
  for (auto regs = plan.scalars.local_outputs & ~(pending | selected_output); regs; regs &= regs - 1) {
    const auto id = std::countr_zero(regs);
    const auto bit = std::uint32_t{1} << id;
    const auto type = (plan.scalars.wide_local_outputs & bit) ? "  u64 " : "  u32 ";
    const auto init = (scalar.inputs & bit) ? " = input" + to_string(id)
                      : (plan.scalars.ignored_inputs & bit) ? " = 0u" : string{};
    emit(type + ScalarStorage(&plan.scalars, id) + init + ";\n");
  }
  // Commit only outputs that this exit does not forward by reference.
  auto publish = [&](std::uint32_t forwarded) {
    for (auto regs = plan.scalars.extra_outputs & ~forwarded; regs; regs &= regs - 1) {
      const auto id = std::countr_zero(regs);
      emit("  output" + to_string(id) + " = " + ScalarStorage(&plan.scalars, id) + ";\n");
    }
  };
  // Typed memory helpers already receive these snapshots as parameters.
  const bool plain_entry = body.empty();
  const bool memory_helper = computed_store || transformed_read;
  if (stateful.result_bits) {
    for (auto mask = plan.stateful.roles.addresses & plan.stateful.roles.indices &
                     ~plan.stateful.references; mask; mask &= mask - 1) {
      const unsigned reg = std::countr_zero(mask);
      emit("  const u64 " + InputIndex(reg) + " = " + InputAddress(reg) + ";\n");
    }
  } else if (!memory_helper) {
    for (auto mask = plan.addresses.Registers(); mask; mask &= mask - 1) {
      const unsigned reg = std::countr_zero(mask);
      emit("  const u64 " + InputAddress(reg) + " = " + Reg(reg, 64) + ";\n");
    }
    for (auto mask = plan.index_inputs; mask; mask &= mask - 1) {
      const unsigned reg = std::countr_zero(mask);
      emit("  const u64 " + InputIndex(reg) + " = " + Reg(reg, 64) + ";\n");
    }
  }
  artifact::RecordInterface records;
  const bool lift_records = plain_entry && !state_view && !open && !cleanups && !cleanup_body &&
      !memory_helper && !stateful.result_bits && !scalar.result_bits && !plan.scalars.extra_outputs &&
      !plan.address_fields.empty() && !plan.index_inputs && !plan.scalar_fields && !plan.element_arrays &&
      !plan.transfer_checks && !plan.open_call_base;
  DeclareAddressViews(body, plan, lift_records ? &records : nullptr);
  if (!records.inputs.empty()) {
    // A local, noncapturing computation has no access to adapter locals.
    // Rebind raw address uses to the same immutable parameter snapshots.
    body += "  const auto apply_records = [](RegisterState& s";
    for (const auto& input : records.inputs)
      body += ", const InputRecord" + to_string(input.type_slot) + " record" + to_string(input.slot);
    body += ") {\n";
    indent += 2;
    for (const auto& input : records.inputs)
      body += "    [[maybe_unused]] const u64 " + InputAddress(input.slot) + " = record" +
              to_string(input.slot) + ".address;\n";
  }
  for (const auto& layout : plan.joined_pointees)
    if (!layout.members.empty() && !layout.LeadingField()) body += DeclareRecord(JoinedType(layout), layout.members);
  for (const auto& layout : plan.reloaded_pointee_layouts)
    body += DeclareRecord(StoredType(layout), layout.members);
  for (const auto& layout : plan.call_pointee_layouts)
    body += DeclareRecord(CallRecordType(layout), *layout.members);
  const auto prologue = body.size();
  // Keep top-level prototypes at first use. Only a nested first use
  // needs a declaration in the prologue for sibling branches. Remember
  // the first signature without allocating a hash table for one callee.
  string declarations;
  if (rebased) declarations = plan.jump_entries.empty()
      ? "  const u64 image_bias = env.image_load_bias();\n" : "  const u64 image_bias = bias;\n";
  if (open && plan.open_call_base) {
    using Binding = artifact::OpenImageBinding;
    open->binding = Binding{*plan.open_call_base, open->code.size(), 4,
                            rebased ? Binding::Model::kRebased : Binding::Model::kFixed};
  }
  bool service_declared = false;
  bool memory_observer = false;
  bool system_observer = false;
  bool wait_observer = false;
  bool count_observer = false;
  bool scalable_observer = false;
  const auto observe_site = [&](const OpenStateChecks::SystemEvent& event, bool& declared,
                                const string& name) {
    if (!declared) {
      declarations +=
          "  const auto " + name + " = [](auto& context, u64 pc, unsigned word) {\n"
          "    if constexpr (requires { context.observe_" + name + "(pc, word); })\n"
          "      context.observe_" + name + "(pc, word);\n"
          "  };\n";
      declared = true;
    }
    begin_address_line("  " + name + "(env, ", event.pc);
    body += ", " + Constant(event.word, 32) + ");\n";
  };
  std::size_t guarded_resumes = 0, forwarded_tails = 0;
  bool local_reply_declared = false;
  bool vector_guard = false;
  string first_prototype;
  std::unordered_set<string> other_prototypes;
  if (linear_read) {
    // Emit after shared field addresses are declared. Even coincident
    // offsets are separate reads and have separate fault points.
    const auto reads = plan.scalars.read_count;
    for (unsigned i = 0; i < reads; ++i) {
      const auto* use = i < plan.address_uses.size() ? &plan.address_uses[i] : nullptr;
      emit("  " + MemoryStatement(*graph[i].operation, order, graph[i].Word(i) * 4, nullptr,
                                   function, use, i, pairs) + "\n");
    }
    auto result = expression(reads, graph.size() - 1, 2);
    if (result.empty())
      return Failure{0, "missing_scalar_expression", artifact::Stage::kRender};
    body += "  return " + result + ";\n";
    return Source{std::move(body), count};
  }
  // Only declarations in the outer scope can serve all nested uses.
  // Reload aliases keep the original slot names, never the loaded values.
  native::RecordDeclarations views;
  auto declare_view = [&](const string& name, const artifact::AddressMembers& fields) {
    if (const auto* owner = views.Bind(fields, name))
      emit("  using " + name + " = " + *owner + ";\n");
    else emit(DeclareRecord(name, fields));
  };
  if (plan.reading_origins) {
    const auto& fields = plan.reading_origins->loaded_fields;
    for (std::size_t i = 0; i < fields.size();) {
      const auto definition = fields[i].definition;
      if (!definition && !fields[i].current_frame) {
        const auto& op = *graph[fields[i++].site].operation;
        emit("  constexpr abcd::native::GuestStackSlot<" + to_string(op.memory.bits) + "> " +
             LoadedFieldName(0, op) + "{" + to_string(op.AccessDisplacement()) + "ull};\n");
      } else if (definition && !plan.scalars.bindings[definition - 1].UsesLocalRecord()) {
        ++i;
      } else {
        const auto type = definition ? "LocalRecord" + to_string(definition) : "FrameSlots";
        string record = "  struct " + type + " {\n    u64 address;\n";
        do {
          const auto& member = fields[i++];
          const auto& op = *graph[member.site].operation;
          record += "    ";
          AppendField(record, op.memory.bits, member.Offset(op), true, member.address);
        } while (i < fields.size() && fields[i].definition == definition);
        emit(record + "  };\n");
      }
    }
    for (const auto& view : plan.reading_origins->reload_layouts) {
      declare_view(ReloadViewName(function, view.load), view.members);
    }
    // Capture the entry address once. Each original load or store still
    // performs its own memory request, including on mutually exclusive paths.
    for (const auto& access : plan.reading_origins->fixed_accesses) {
      if (!access.NamedField()) continue;
      const auto& field = access.member;
      emit("  const " + FieldType(field.bits, field.uses.address) + " " + EntryFieldName(access) +
           "{" + Adjusted(Reg(access.reg, 64), field.displacement) + "};\n");
    }
    for (const auto& record : plan.reading_origins->records) {
      const auto id = to_string(record.reg);
      const auto type = "EntryRecord" + id;
      declare_view(type, record.members);
      emit("  const " + type + " object" + id +
           "{" + Reg(record.reg, 64) + "};\n");
    }
    for (const auto& [bytes, reg, delta, stride] : plan.reading_origins->entry_arrays) {
      auto base = plan.reading_origins->record_bases & (1u << reg)
                      ? "object" + to_string(reg) + ".address" : Reg(reg, 64);
      emit(DeclareFieldArray(stride, bytes * 8, EntryArrayName(reg, bytes * 8, delta, stride),
                             Adjusted(std::move(base), delta)));
    }
    for (auto mask = plan.reading_origins->low_words.registers; mask; mask &= mask - 1)
      emit("  u64 " + VectorWordName(native::RegisterView::kVectorLow, std::countr_zero(mask)) + ";\n");
    for (auto mask = plan.reading_origins->full_vectors.registers; mask; mask &= mask - 1) {
      const auto reg = std::countr_zero(mask);
      const auto view = native::RegisterView::kVectorFull;
      emit("  std::remove_cvref_t<decltype(" + ReadBits(view, reg, 128) + ")> " +
           VectorWordName(view, reg) + ";\n");
    }
    for (auto mask = plan.reading_origins->entry_indices; mask; mask &= mask - 1) {
      const auto reg = std::countr_zero(mask);
      emit("  const u64 " + EntryIndexName(reg, 64) + " = " + Reg(reg, 64) + ";\n");
    }
  }
  for (const auto& slot : plan.frame.slots) {
    const auto address = Adjusted("s.sp", slot.offset);
    if (slot.stack_view)
      emit("  const abcd::native::GuestFrameSlot<" + to_string(slot.bits) + "> " +
           StackName(slot.offset) + "{" + address + "};\n");
    else
      emit("  const auto " + SlotAddress(slot.offset) + " = " + address + ";\n");
  }
  for (const auto& read : plan.scalars.pair_reads) {
    if (read.declare_snapshot && plan.scalars.bindings[read.producer].capture_pair)
      emit("  u64 " + PairName(read.producer) + "[2];\n");
  }
  // Consecutive observations in one declaration scope can reuse a type.
  // Their addresses and the operations that refresh them stay independent.
  const artifact::AddressMembers* last_response = nullptr;
  std::size_t response_type = 0;
  auto declare = [&](std::uint32_t name) {
    if (!plan.reading_calls.empty() && name > plan.scalars.bindings.size()) {
      const auto index = name - plan.scalars.bindings.size() - 1;
      const auto& output = plan.scalars.call_outputs[index];
      if (output.inline_observation || output.definition != name) return;
      if (const auto* fields = plan.reading_origins ? plan.reading_origins->ResponseFields(index) : nullptr) {
        const auto base = VariableName(plan, name);
        if (fields->size() > 1) {
          const bool reuse = last_response && *last_response == *fields;
          if (!reuse) {
            last_response = fields;
            response_type = index + 1;
          }
          const auto type = "ResponseRecord" + to_string(response_type);
          if (!reuse) {
            if (!indent) declare_view(type, *fields);
            else emit(DeclareRecord(type, *fields));
          }
          emit("  " + type + " " + base + "{};\n");
        } else {
          const auto& field = fields->front();
          emit("  u64 " + base + ";\n  " + FieldType(field.bits, field.uses.address) +
               " " + base + "_" + FieldIdentifier(field.displacement) + ";\n");
        }
        return;
      }
    }
    if (name <= plan.scalars.bindings.size()) {
      const auto& binding = plan.scalars.bindings[name - 1];
      if (binding.selected || binding.declared_in_body || binding.reuse_name) return;
    }
    const auto bits = LocalWidth(function, name);
    // A hoisted load retains the same storage name as its assignment.
    // Synthetic call outputs instead declare the view, not its .address.
    const auto* storage = name && name <= plan.scalars.bindings.size()
                              ? &plan.scalars.bindings[name - 1] : nullptr;
    const bool named_load = storage && (storage->loaded_address ||
        (storage->OwnsDefinition(name) && graph[name - 1].operation &&
         graph[name - 1].operation->op == Op::kLoad));
    string declaration = string(bits == 32 ? "  u32 " : "  u64 ") +
                         (named_load ? LocalName(function, name) : VariableName(plan, name));
    if (storage && storage->entry_value) {
      const auto reg = graph[name - 1].operation->dst;
      const auto entry = memory_helper ? MemoryOperand(plan.memory_parameters, reg, 64)
                         : stateful.inputs & (1u << reg) ? EntryValue(plan, reg, 64)
                                       : Reg(reg, 64);
      declaration += " = " + entry;
    }
    emit(declaration + ";\n");
  };
  auto declaration = plan.local_declarations.begin();
  std::uint32_t scope = 0;
  auto declare_scope = [&] {
    last_response = nullptr;
    while (declaration != plan.local_declarations.end() && declaration->scope == scope)
      declare((declaration++)->name);
    ++scope;
  };
  if (!plan.local_declarations.empty()) {
    declare_scope();
  } else {
    for (std::size_t i = 0; i < plan.scalars.bindings.size(); ++i) {
      const auto& binding = plan.scalars.bindings[i];
      if (binding.destination == i + 1 && !binding.initialize) declare(binding.destination);
    }
    for (std::uint32_t i = 0; i < plan.scalars.output_names; ++i)
      declare(static_cast<std::uint32_t>(graph.size()) + i + 1);
  }
  auto enter_scope = [&] {
    indent += 2;
    if (declaration != plan.local_declarations.end()) declare_scope();
  };
  if (cleanups) {
    // One lexical scope per connected cleanup region keeps labels local.
    for (const auto& [offset, path] : cleanups->paths) {
      const auto landing = path.landing;
      auto nested = Render(
          {path.graph, path.layout, path.instructions, order, nullptr, &path});
      if (auto* failure = std::get_if<Failure>(&nested)) return *failure;
      const bool rebased = path.rebase.has_value();
      const auto destination = path.entry_count > 1
          ? (rebased ? "(image_bias + landing)" : "landing") : OpenAddress(landing, rebased);
      emit("  const auto cleanup_" + to_string(landing) +
           " = [&s](const RegisterState::Unwind& unwind" +
           (path.entry_count > 1 ? ", unsigned long long landing" : "") + ") {\n");
      if (path.rebase)
        emit("    const auto image_bias = s.function_address(" + to_string(path.rebase->function) +
             ") - " + Constant(path.rebase->linked_entry, 64) + ";\n");
      emit("    s.enter_cleanup(unwind, " + destination + ", " + OpenAddress(path.resume, rebased) +
           ");\n"
           "    s.x0 = unwind.object;\n    s.x1 = unwind.selector;\n");
      indent += 2;
      const auto& cleanup = std::get<Source>(nested);
      argument_arrays.local |= cleanup.uses_local_address_array;
      argument_arrays.field_base |= cleanup.uses_field_base;
      emit(cleanup.text);
      indent -= 2;
      emit("  };\n");
    }
  }
  auto join_reads = plan.reading_origins
      ? std::span<const native::LocalArgument>(plan.reading_origins->join_reads)
      : std::span<const native::LocalArgument>{};
  // Keep only plain writes in the current straight-line segment. Match
  // them to sealed SSA inputs at the transfer, in original emission order.
  struct StackCandidate {
    std::size_t site, begin, end;
  };
  std::vector<StackCandidate> stack_candidates;
  auto local = plan.local_selections.begin();
  auto publication = plan.loop_publications.begin();
  bool consumed_close = false;
  auto uses = plan.address_uses;
  std::size_t range = 0, end = plan.ranges.empty() ? graph.size() : 0;
  if (!plan.jump_entries.empty()) {
    if (plan.jump_registers) {
      if (!plan.open_call_base) return Failure{0, "missing_jump_base", artifact::Stage::kRender};
      emit("  u64 next_landing = landing_offset;\n"
           "  const auto try_jump = [&](u64 at, unsigned reg, u64 target) -> bool {\n"
           "    const u64 base = " + OpenAddress(*plan.open_call_base, rebased) + ";\n"
           "    if (target < base) return false;\n"
           "    bool matches = true;\n"
           "    const u64 offset = lookup_landing(at, [&](unsigned expected) {\n"
           "      matches = expected == reg;\n"
           "      return target;\n"
           "    }, target - base);\n"
           "    if (!matches || offset != target - base) return false;\n"
           "    switch (offset) {\n");
      for (auto at : plan.jump_entries) emit("      case " + to_string(at) + "ull:\n");
      emit("        break;\n"
           "      default: return false;\n"
           "    }\n"
           "    if (!s.accept_jump(base + at, reg, target)) return false;\n"
           "    next_landing = offset;\n"
           "    return true;\n"
           "  };\n"
           "dispatch_landing:\n"
           "  switch (next_landing) {\n");
    } else {
      emit("  switch (landing_offset) {\n");
    }
    for (auto at : plan.jump_entries)
      emit("    case " + to_string(at) + "ull: goto block_" + to_string(at / 4) + ";\n");
    emit("    default: return s.incomplete_before(jump_offset);\n  }\n");
  }
  for (std::size_t i = 0;; ++i) {
    while (i == end) {
      if (range == plan.ranges.size()) {
        if (!dispatch_sites.Complete())
          return Failure{dispatch_sites.PendingOffset(), "omitted_guarded_call", artifact::Stage::kRender};
        if (!call_sites.Complete())
          return Failure{0, plan.open_call_base ? "omitted_open_call" : "omitted_reading_call",
                         artifact::Stage::kRender};
        if (argument_arrays.entries) {
          for (const auto& shape : plan.parameter_layouts)
            if (argument_arrays.entries & (1u << shape.base))
              declarations += DeclareArray(shape.base, shape.index.Stride());
          for (const auto& shape : plan.element_layouts)
            if (argument_arrays.entries & (1u << shape.base))
              declarations += DeclareArray(shape.base, shape.stride);
        }
        if (!declarations.empty()) {
          body.insert(prologue, declarations);
          if (dispatch_stops)
            for (auto& stop : *dispatch_stops) {
              stop.begin += declarations.size();
              stop.end += declarations.size();
            }
          if (stop_statement && stop_statement->end && stop_statement->end != string::npos) {
            stop_statement->begin += declarations.size();
            stop_statement->end += declarations.size();
          }
          if (plan.reading_origins)
            for (auto& write : plan.reading_origins->stack_writes) {
              write.begin += declarations.size();
              write.end += declarations.size();
            }
          if (plan.reading_origins)
            for (auto& site : plan.reading_origins->positions) {
              site.statement += declarations.size();
              site.position += declarations.size();
              site.end += declarations.size();
            }
        }
        if (!records.inputs.empty()) {
          body += "  };\n  apply_records(s";
          for (const auto& input : records.inputs)
            body += ", InputRecord" + to_string(input.type_slot) + "{" + InputAddress(input.slot) + "}";
          body += ");\n";
        }
        Source source{std::move(body), count, cleanups ? cleanups->edges.size() : 0,
                      plan.scalars.interface_facts};
        if (!records.inputs.empty())
          source.record_interface = std::make_shared<const artifact::RecordInterface>(std::move(records));
        source.address_arrays = argument_arrays.entries;
        source.uses_local_address_array = argument_arrays.local;
        source.uses_field_base = argument_arrays.field_base;
        if (open && plan.open_call_base) {
          open->requests_verified = true;
          open->completions_verified = !cleanups && !cleanup_body;
          open->entry = state_checks.Evidence();
          open->paths = std::move(state_checks).Finish();
          open->paths.no_local_exit &= no_local_exit;
          // The site cursor and Request bind each terminal to its own
          // physical transfer. Cross-check the emitted routes against the
          // settled path proof after all backedge withdrawals.
          const auto& paths = open->paths;
          if (open->completions_verified && plan.reading_calls.empty() &&
              !forwarded_tails && !guarded_resumes &&
              (paths.CoversStoppedPrefix() || paths.CoversLoadedLeaf() || paths.CoversStatePrefix()))
            open->resume = artifact::OpenResumeProof::kNoCalls;
          else if (open->completions_verified && paths.Covers(plan.reading_calls.size()) &&
              forwarded_tails == paths.tails && guarded_resumes == paths.requests - paths.tails)
            open->resume = guarded_resumes ? artifact::OpenResumeProof::kExplicitDestination
                                           : artifact::OpenResumeProof::kTailOnly;
        }
        source.computation = plan.scalars.computation;
        source.extra_outputs = plan.scalars.extra_outputs;
        return source;
      }
      stack_candidates.clear();
      const auto& part = plan.ranges[range++];
      if (part.kind == native::LayoutRange::Kind::kBlock) {
        if (!plan.address_uses.empty() && i != part.first) {
          const auto all = plan.address_uses;
          uses = all.subspan(std::ranges::lower_bound(
                                 all, part.first, {}, &native::AddressUse::site) -
                             all.begin());
        }
        i = part.first;
        end = part.end;
      } else if (part.kind == native::LayoutRange::Kind::kBeginScope) {
        if (plan.open_call_base || state_view) {
          if (plan.open_call_base) emit("  {\n");
          else emit("  loop_" + to_string(part.first) + ": {\n");
          enter_scope();
          continue;
        }
        emit(plan.addresses.Registers() || plan.index_inputs || scalar.result_bits ||
                     stateful.result_bits || !plan.frame.slots.empty() || !plan.scalars.bindings.empty()
                 ? "  [&] {\n"
                 : "  [&s] {\n");
        enter_scope();
      } else if (part.kind == native::LayoutRange::Kind::kEndScope) {
        indent -= 2;
        emit(!plan.open_call_base && !state_view ? "  }();\n" : "  }\n");
        if (plan.open_call_base) emit("  resume_" + to_string(part.first) + ": ;\n");
      } else if (part.kind == native::LayoutRange::Kind::kLeave) {
        if (plan.open_call_base) emit("  goto resume_" + to_string(part.first) + ";\n");
        else if (!state_view) emit("  return;\n");
        else emit("  break loop_" + to_string(part.first) + ";\n");
      } else if (part.kind == native::LayoutRange::Kind::kLoop) {
        emit("  for (;;) {\n");
        enter_scope();
      } else if (part.kind == native::LayoutRange::Kind::kBreak ||
                 part.kind == native::LayoutRange::Kind::kContinue) {
        emit(part.kind == native::LayoutRange::Kind::kBreak ? "  break;\n"
                                                            : "  continue;\n");
      } else {
        indent -= 2;
        if (part.kind == native::LayoutRange::Kind::kElse) {
          emit("  } else {\n");
          enter_scope();
        } else
          emit("  }\n");
      }
    }
    const auto& point = graph[i];
    const auto step = layout.empty() ? native::LayoutPoint{} : layout[i];
    if (!stack_candidates.empty() && (point.leader || step.label || step.closes ||
        !point.operation || Branch(point.operation->op) || stack_candidates.back().site >= i))
      stack_candidates.clear();
    for (auto n = step.closes; n > consumed_close; --n) {
      indent -= 2;
      emit("  }\n");
    }
    consumed_close = false;
    if (local != plan.local_selections.end() && local->guard == i) {
      const auto& region = *local++;
      const auto inputs = i ? pending : pending | scalar.inputs;
      const native::SelectionValue single{region.name, region.last + 1, region.target - 1,
                                          region.target, region.join};
      std::span<const native::SelectionValue> values(&single, 1);
      std::size_t leaf = region.guard;
      string predicate;
      if (region.value_count)
        values = std::span(plan.selection_values).subspan(region.first_value, region.value_count);
      for (const auto& value : values) {
        if (value.name && plan.scalars.bindings[value.name - 1].reuse_name) continue;
        if (region.value_count && predicate.empty()) {
          predicate = "take" + to_string(region.guard);
          emit("  const bool " + predicate + " = ");
          AppendPredicate(body, predicate_cursor, leaf, true, inputs);
          body += ";\n";
        }
        const auto taken = expression(value.taken_begin, value.taken_end, 2, inputs);
        const auto fallthrough = expression(value.fallthrough_begin, value.fallthrough_end, 2, inputs);
        if (taken.empty() || fallthrough.empty())
          return Failure{point.Word(i) * 4, "missing_scalar_expression", artifact::Stage::kRender};
        if (value.name) {
          declare_value(value.name, indent + 2);
        } else {
          const bool wide = (plan.scalars.wide_local_outputs & selected_output) != 0;
          emit(string(wide ? "  const u64 " : "  const u32 ") +
               ScalarStorage(&plan.scalars, region.output) + " = ");
        }
        if (region.value_count) {
          body += predicate;
        } else {
          const bool compound = region.last != region.guard;
          if (compound) body += '(';
          AppendPredicate(body, predicate_cursor, leaf, true, inputs);
          if (compound) body += ')';
        }
        body += " ? " + taken + " : " + fallthrough + ";\n";
      }
      // Finish every selection before publishing registers to the fault-visible suffix.
      for (const auto& value : values) {
        if (!value.name || !plan.scalars.bindings[value.name - 1].write_state) continue;
        const auto reg = graph[value.name - 1].operation->dst;
        if (structured_read && plan.load_result == reg) continue;
        emit("  " + Reg(reg, 64) + " = " + LocalName(function, value.name) + ";\n");
      }
      scope += 2;  // Preserve the numbering of later lexical declarations.
      i = region.join - 1;
      consumed_close = true;
      continue;
    }
    if (!point.operation) continue;
    if (step.label) emit("block_" + to_string(point.Word(i)) + ": ;\n");
    if (step.loop == native::LoopKind::kPostTest ||
        step.loop == native::LoopKind::kUnconditional) {
      emit(step.loop == native::LoopKind::kPostTest ? "  do {\n"
                                                    : "  for (;;) {\n");
      enter_scope();
    }
    while (!join_reads.empty() && join_reads.front().site == i) {
      const auto& read = join_reads.front();
      emit_copy(VariableName(plan, read.definition), Reg(read.reg, 64));
      join_reads = join_reads.subspan(1);
    }
    const auto& o = *point.operation;
    if (open && plan.open_call_base && o.TransformsLink()) {
      const auto link = state_checks.StackLink(i);
      if (!link) return Failure{i * 4, "unverified_link_operation", artifact::Stage::kRender};
      const auto operands = OpenAddress(link->pc, rebased) + ", " + Constant(link->word, 32) +
                            ", u64(s.x30), u64(s.sp)";
      if (link->returns)
        emit("  return env.return_to(s, u64(s.authenticated_return_target_at(" + operands + ")));\n");
      else
        emit("  s.x30 = s.link_operation_at(" + operands + ");\n");
      continue;
    }
    if (open && plan.open_call_base && native::SynchronousTrap(o.op)) {
      const auto trap = state_checks.Trap(i);
      if (!trap) return Failure{i * 4, "unverified_trap", artifact::Stage::kRender};
      emit("  return s.synchronous_trap_at(" + OpenAddress(trap->pc, rebased) +
           ", " + Constant(trap->word, 32) + ");\n");
      continue;
    }
    if (open && plan.open_call_base && o.op == Op::kBranchTargetIdentification) {
      const auto pc = state_checks.Landing(i);
      if (!pc) return Failure{i * 4, "unverified_landing", artifact::Stage::kRender};
      emit("  s.branch_target_identification_at(" + OpenAddress(*pc, rebased) + ", " +
           Constant(o.value, 32) + ");\n");
      continue;
    }
    if (open && plan.open_call_base && o.op == Op::kRegionExit && o.register_target) {
      const auto pc = state_checks.RegisterExit(i);
      if (!pc) return Failure{i * 4, "unverified_register_exit", artifact::Stage::kRender};
      emit("  {\n    const u64 target = " + Reg(o.left, 64) + ";\n    return env.before_jump(s, " +
           OpenAddress(*pc, rebased) + ", target);\n  }\n");
      continue;
    }
    if (taken_exits && o.op == Op::kRegionExit && o.immediate) {
      const auto pc = state_checks.TakenExit(i);
      if (!pc) return Failure{i * 4, "unverified_taken_exit", artifact::Stage::kRender};
      emit("  return env.taken_edge(s, " + OpenAddress(*pc, rebased) + ", " +
           to_string(o.displacement) + "ll);\n");
      continue;
    }
    if (instruction_stops && o.op == Op::kRegionExit && i < open->code.size() / 4) {
      const auto pc = state_checks.InstructionExit(i);
      if (!pc) return Failure{i * 4, "unverified_instruction_exit", artifact::Stage::kRender};
      emit("  return env.before_instruction(s, " + OpenAddress(*pc, rebased) + ");\n");
      continue;
    }
    if (range_exit && o.op == Op::kRegionExit) {
      const bool fallthrough = i && graph[i - 1].operation &&
          graph[i - 1].operation->op != Op::kCall && graph[i - 1].operation->op != Op::kSupervisorCall;
      if (!state_checks.ConsumeRangeExit(i, fallthrough))
        return Failure{i * 4, "unverified_range_exit", artifact::Stage::kRender};
      if (fallthrough)
        emit("  return env.fallthrough(s, " + OpenAddress(*plan.open_call_base + i * 4, rebased) + ");\n");
      // The request itself emitted the terminal protocol. This synthetic
      // point only witnesses its place in the layout.
      continue;
    }
    if (supervisor_events &&
        (o.op == Op::kSupervisorCall || o.op == Op::kRegionExit)) {
      const auto event = state_checks.Supervisor(i);
      if (!event) return Failure{i * 4, "unverified_supervisor_request", artifact::Stage::kRender};
      if (!service_declared) {
        declarations +=
            "  const auto resume_service = [](auto& context, auto& state, const u64 pc,"
            " const unsigned immediate, bool local_successor) -> bool {\n";
        AppendReply(declarations, ReplyProtocol::kSupervisor);
        declarations += "  };\n";
        service_declared = true;
      }
      emit("  if (!resume_service(env, s, " + OpenAddress(event->pc, rebased) + ", " +
           Constant(event->immediate, 32) + (event->local_successor ? ", true)) return;\n" : ", false)) return;\n"));
      continue;
    }
    if (plan.jump_registers && o.PlainJump() && o.register_target) {
      const auto at = to_string(point.Word(i) * 4);
      emit("  if (!try_jump(" + at + "ull, " + to_string(o.left) + ", " + Reg(o.left, 64) +
           ")) return s.incomplete_before(" + at + ");\n  goto dispatch_landing;\n");
      continue;
    }
    if (o.op == Op::kRegionExit) {
      if (plan.jump_range_exit && i + 1 == graph.size()) continue;
      if (state_view && o.immediate) {
        emit("  return s.incomplete_taken_edge(" + to_string(o.value) + ", " +
             to_string(o.displacement) + ");\n");
        continue;
      }
      const auto jump = state_view && o.register_target
          ? " // unresolved jump via " + Reg(o.left, 64) : string{};
      const auto begin = body.size();
      emit("  return s.incomplete_before(" + to_string(point.Word(i) * 4) + ");" + jump + "\n");
      if (stop_statement && (!stop_point || *stop_point == i)) {
        // Multiple emitted copies need a separate all-sites proof.
        if (stop_statement->end) stop_statement->end = string::npos;
        else *stop_statement = {begin, body.size()};
      }
      continue;
    }
    // Authentication belongs to the original transfer, even if its edge
    // becomes fallthrough, a loop latch, a break or a shared return.
    if (o.AuthenticatesTarget()) {
      const bool link = o.op == Op::kCall;
      const bool local = o.op == Op::kBranch;
      const string modifier = o.right_stack ? "s.sp" : Reg(o.right, 64);
      string expected;
      if (local) {
        expected = ProgramAddress(o, graph[point.target].Word(point.target) * 4);
      } else if (o.symbolic_pc) {
        expected = "s.function_address(" + to_string(point.target) + ")";
      } else {
        expected = Constant(o.value + static_cast<std::uint64_t>(o.displacement), 64);
      }
      string check = link ? "s.authenticate_call_" : "s.authenticate_jump_";
      check += o.pointer_action == native::PointerAction::kAuthenticateCodeB ? "b" : "a";
      check += "(" + Reg(o.left, 64) + ", " + modifier + ", " +
               to_string(o.left) + ", " + expected;
      if (link) check += ", " + ProgramAddress(o, point.Word(i) * 4 + 4);
      emit("  " + check + ");\n");
    }
    // Record even folded transfers. AppendPredicate consumes any later
    // leaves of this group in their original evaluation order.
    if (open && Branch(o.op)) state_checks.Record(i);
    // A C++20 loop without observable progress may be deleted. Keep the
    // access local so it cannot touch the machine or invoke the host.
    if (open && (step.open_progress || (no_local_exit && Branch(o.op))))
      emit("  { volatile unsigned progress = 0; (void)progress; }\n");
    if (step.transfer == Transfer::kFallthrough) continue;
    if (structured_read && (o.PlainReturn() || step.transfer == Transfer::kReturn)) {
      // Resolve the exit before AppendPredicate advances to the last leaf.
      const auto& binding = plan.scalars.bindings[i];
      const auto result = o.PlainReturn() ? binding.left : binding.accumulator;
      if (!result || result > graph.size())
        return Failure{point.Word(i) * 4, "missing_scalar_expression", artifact::Stage::kRender};
      return_statement =
          "return " + LocalRead(function, result, plan.scalars.read_transform_bits) + ";\n";
    }
    if (step.transfer == Transfer::kLoopEnd ||
        step.transfer == Transfer::kExitTest) {
      if (step.transfer == Transfer::kExitTest)
        emit("  if (" + BranchPredicate(predicate_cursor, i, true) + ") break;\n");
      indent -= 2;
      emit("  }\n");
      continue;
    }
    const bool guard =
        step.transfer == Transfer::kGuard || step.transfer == Transfer::kWhile;
    if (guard || step.transfer == Transfer::kBreak ||
        step.transfer == Transfer::kContinue ||
        step.transfer == Transfer::kReturn) {
      string line = "  ";
      if (o.op != Op::kBranch) {
        line += step.transfer == Transfer::kWhile ? "while (" : "if (";
        AppendPredicate(line, predicate_cursor, i, false, 0, step.after == native::PredicateJoin::kLeaf
            ? PredicateContext::kDirect : PredicateContext::kLeaf, open ? &state_checks : nullptr);
        line += ") ";
      }
      if (guard) {
        emit(line + "{\n");
        enter_scope();
        // A pre-test loop can revisit its condition without re-entering
        // the statement before the loop.
        if (no_local_exit && step.transfer == Transfer::kWhile)
          emit("  { volatile unsigned progress = 0; (void)progress; }\n");
      } else if (step.transfer == Transfer::kReturn) {
        if (!plan.scalars.extra_outputs) {
          emit_return(line);
        } else {
          emit(line + "{\n");
          indent += 2;
          publish(0);
          emit_return("  ");
          indent -= 2;
          emit("  }\n");
        }
      } else {
        emit(line +
             (step.transfer == Transfer::kBreak ? "break;\n" : "continue;\n"));
      }
      continue;
    }
    if (step.transfer == Transfer::kElse) {
      indent -= 2;
      emit("  } else {\n");
      enter_scope();
      continue;
    }
    if (step.transfer == Transfer::kRepeat) {
      indent -= 2;
      emit("  } while (" + BranchPredicate(predicate_cursor, i) + ");\n");
      while (publication != plan.loop_publications.end() && publication->site == i) {
        emit("  " + Reg(publication->reg, 64) + " = " +
             LocalName(function, publication->definition) + ";\n");
        ++publication;
      }
      continue;
    }
    if (o.op == Op::kCall || o.op == Op::kTailCall) {
      if (!plan.reading_calls.empty()) {
        const auto offset = point.Word(i) * 4;
        const auto* call = call_sites.Consume(offset);
        if (!call)
          return Failure{offset, "missing_reading_call", artifact::Stage::kRender};
        if (!plan.jump_entries.empty()) {
          if (!plan.open_call_base || open)
            return Failure{offset, "missing_jump_call_base", artifact::Stage::kRender};
          const auto event = native::BindOpenTransfer(graph, i, *call, *plan.open_call_base,
                                                       kRegisters, rebased);
          if (!event)
            return Failure{offset, "inconsistent_jump_call", artifact::Stage::kRender};
          if (jump_operands)
            DescribeReadingInputs(function, i, *call, *jump_operands);
          const auto* reg = std::get_if<unsigned>(&event->target);
          const auto target = reg ? Reg(*reg, 64)
              : OpenAddress(std::get<artifact::VirtualAddress>(event->target).value, rebased);
          if (!event->resume) {
            emit("  return s.jump_to(" + OpenAddress(event->pc, rebased) + ", " + target + ");\n");
            continue;
          }
          // Capture the operand before BLR overwrites a possible X30 input.
          emit("  {\n    const u64 target = " + target + ";\n"
               "    s.x30 = " + OpenAddress(*event->resume, rebased) + ";\n");
          if (plan.jump_range_exit && i + 2 == graph.size()) {
            // Even an exact link reply belongs to the host at this boundary.
            emit("    const u64 pc = " + OpenAddress(event->pc, rebased) + ";\n"
                 "    [&]() {\n");
            AppendReply(body, ReplyProtocol::kRangeEnd, indent + 2);
            emit("    }();\n    return s.jump_departed();\n  }\n");
            continue;
          }
          if (!local_reply_declared) {
            local_reply_declared = true;
            declarations +=
                "  const auto resume_call = [](auto& context, auto& state, const u64 pc, const u64 target) -> bool {\n";
            AppendReply(declarations, ReplyProtocol::kCall);
            declarations += "  };\n";
          }
          emit("    if (!resume_call(env, s, " + OpenAddress(event->pc, rebased) +
               ", target)) return s.jump_departed();\n  }\n");
          continue;
        }
        if (plan.open_call_base) {
          const bool matched = state_checks.Request(i, *call, [&](const native::OpenTransfer& event,
                                                                 OpenRequestEmission& witness) {
            const auto* reg = std::get_if<unsigned>(&event.target);
            const auto target = reg ? Reg(witness.CaptureRegister(*reg), 64)
                : OpenAddress(witness.CaptureAddress(std::get<artifact::VirtualAddress>(event.target).value,
                                                     rebased), rebased);
            emit("  {\n    const u64 target = " + target + ";\n");
            if (!event.resume) {
              ++forwarded_tails;
              begin_address_line("    return env.tail(s, ",
                                 witness.Transfer(ir::CallTransfer::kTail, event.pc, rebased));
              body += ", target);\n  }\n";
              return;
            }
            constexpr unsigned link = kRegisters.link;
            begin_address_line("    " + Reg(link, 64) + " = ", witness.PublishLink(link, *event.resume, rebased));
            body += ";\n";
            ++guarded_resumes;
            if (witness.HandsOff()) {
              // Even a reply at the architectural link leaves this extent.
              // Do not enter a local observer or synthesize a destination.
              begin_address_line("    const u64 pc = ",
                                 witness.Transfer(ir::CallTransfer::kOrdinary, event.pc, rebased,
                                                  ResumeScope::kRangeEnd));
              body += ";\n";
              AppendReply(body, ReplyProtocol::kRangeEnd, indent);
              emit("  }\n");
              return;
            }
            if (!local_reply_declared) {
              local_reply_declared = true;
              // The event supplies the actual destination. The callback
              // can legally destroy X30 before transferring control.
              declarations +=
                  "  const auto resume_call = [](auto& context, auto& state, const u64 pc, const u64 target) -> bool {\n"
                  "    const auto request = [&]() -> bool {\n"
                  "    if constexpr (requires { context.call_with_resume(state, pc, target); }) {\n";
              AppendReply(declarations, ReplyProtocol::kCall);
              declarations +=
                  "    } else return context.call(state, pc, target);\n"
                  "    };\n"
                  "    if constexpr (requires { context.observe_return.before_resume(state, pc, target); }) {\n"
                  "      const auto compare = context.observe_return.before_resume(state, pc, target);\n"
                  "      if (!request()) return false;\n"
                  "      compare(state);\n"
                  "      return true;\n"
                  "    } else return request();\n"
                  "  };\n";
            }
            begin_address_line("    if (!resume_call(env, s, ",
                               witness.Transfer(ir::CallTransfer::kOrdinary, event.pc, rebased));
            body += ", target)) return;\n";
            emit("  }\n");
          });
          if (!matched) return Failure{offset, "inconsistent_open_call", artifact::Stage::kRender};
          continue;
        }
        // The operand is read before BLR replaces LR, including BLR X30.
        if (!plan.reading_origins || !plan.reading_origins->MatchesCall(graph, i, *call, kRegisters))
          return Failure{offset, "inconsistent_reading_call", artifact::Stage::kRender};
        auto& origins = *plan.reading_origins;
        const auto first_input = origins.output.size();
        if (!origins.producers.empty())
          DescribeReadingInputs(function, i, *call, {origins.producers, origins.output, origins.prepared_values});
        // Only a local entry can supply a verified stack record layout.
        if (!call->function) stack_candidates.clear();
        if (!stack_candidates.empty()) {
          const auto inputs = std::span<const artifact::ReadingInput>(origins.output).subspan(first_input);
          for (const auto& write : stack_candidates) {
            const auto& writer = graph[write.site];
            const auto reg = writer.operation->dst;
            const auto it = std::ranges::lower_bound(inputs, reg, {}, &artifact::ReadingInput::reg);
            if (it == inputs.end() || it->reg != reg ||
                it->evaluation != artifact::ReadingInput::Evaluation::kStackAddress ||
                it->definition_offset != writer.Word(write.site) * 4) continue;
            origins.stack_writes.push_back({first_input + static_cast<std::size_t>(it - inputs.begin()),
                                            write.begin, write.end});
          }
          stack_candidates.clear();
        }
        std::string indirect;
        if (call->target_register) {
          const auto target = plan.scalars.bindings.empty() ? 0 : plan.scalars.bindings[i].left;
          indirect = target ? LocalRead(function, target, 64) : Reg(*call->target_register, 64);
          // Capture at the physical request, never at entry. A conditional
          // identity cannot name the dynamic operand after a prior return.
          if (call->target_load) {
            const auto name = "target_from_load_" + to_string(call->target_load->offset) +
                              "_at_" + to_string(offset);
            emit_copy(name, indirect, 64);
            indirect = name;
          } else if (call->conditional_target_load) {
            body.append(indent + 2, ' ');
            body += "// Target comes from load at +";
            append_number(call->conditional_target_load->offset);
            body += " if preceding returns preserve ABI state.\n";
          } else if (call->target_input) {
            if (call->input_requires_preservation) {
              body.append(indent + 2, ' ');
              body += "// Target comes from entry x";
              append_number(*call->target_input);
              body += " if preceding returns preserve ABI state.\n";
            } else {
              auto name = "callback_from_x" + to_string(*call->target_input) + "_at_" + to_string(offset);
              emit_copy(name, indirect, 64);
              indirect = std::move(name);
            }
          }
        }
        const auto statement_start = body.size();
        body.append(indent + 2, ' ');
        body += call->tail ? "tail_transfer(" : "s = normal_return_of(";
        if (call->target_register) {
          body += indirect;
        } else if (call->function) {
          body += "function_";
          append_number(*call->function);
          if (!call->symbol.empty() && call->symbol.find_first_not_of(
                  "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") == string::npos) {
            body += '[';
            body += call->symbol;
            body += ']';
          }
        } else if (call->image_relative) {
          body += "image_address(" + Constant(call->address->value, 64) + ")";
        } else body += Constant(call->address->value, 64);
        const auto position = body.size();
        body += ", s, site=+";
        append_number(offset);
        body += ");";
        // Keep the position of every rendered transfer. Even an unnamed
        // address without visible inputs may have a physical landing.
        origins.positions.push_back({
            offset, position, body.size(),
            static_cast<std::size_t>(call - plan.reading_calls.data()),
            origins.output.size(), statement_start, static_cast<std::size_t>(indent + 2),
            call->function.value_or(SIZE_MAX)});
        body += '\n';
        if (!call->tail) {
          const auto index = static_cast<std::size_t>(call - plan.reading_calls.data());
          auto refresh = [&](const native::ReadingOrigins::VectorObservations& values,
                             native::RegisterView view, unsigned bits) {
            if (!values.registers) return;
            for (auto mask = values.registers & values.refresh[index]; mask; mask &= mask - 1) {
              const auto reg = std::countr_zero(mask);
              emit_copy(VectorWordName(view, reg), ReadBits(view, reg, bits));
            }
          };
          refresh(origins.low_words, native::RegisterView::kVectorLow, 64);
          refresh(origins.full_vectors, native::RegisterView::kVectorFull, 128);
        }
        if (!call->tail && !plan.scalars.bindings.empty()) {
          const auto& observation = plan.scalars.bindings[i];
          if (observation.call_result_bits && observation.destination)
            emit_copy(VariableName(plan, observation.destination), Reg(plan.reading_register, 64),
                      observation.initialize ? 64 : 0);
          if (plan.scalars.output_names)
            for (const auto& output : plan.scalars.OutputsAt(i)) {
              const auto index = output.definition - plan.scalars.bindings.size() - 1;
              if (plan.scalars.call_outputs[index].deferred_reply) continue;
              const auto name = VariableName(plan, output.definition);
              const auto* fields = plan.reading_origins->ResponseFields(index);
              if (fields && fields->size() > 1 && !output.inline_observation) {
                emit("  " + name + " = {" + Reg(output.reg, 64) + "};\n");
              } else if (fields && fields->size() > 1) {
                const auto type = "ResponseRecord" + to_string(index + 1);
                emit(DeclareRecord(type, *fields) + "  const " + type + " " + name +
                     "{" + Reg(output.reg, 64) + "};\n");
              } else {
                emit_copy(name, Reg(output.reg, output.bits), output.inline_observation ? output.bits : 0);
              }
              const auto& prior = origins.prior_observations;
              // A label may force the declaration into the prologue.
              // The assignment here still observes this normal return.
              if (!output.joined_reply && index < prior.size() && prior[index].writer) {
                const auto site = prior[index].writer - 1;
                const auto first = prior[index].first_call - 1;
                const auto& writer = *graph[site].operation;
                body.pop_back();  // append to the observation, never substitute the old value
                body += " // if x" + to_string(output.reg) + " preserved across all calls from +";
                append_number(graph[first].Word(first) * 4);
                body += ": ";
                const auto prepared = origins.prepared_values.find(site);
                const bool exact = prepared != origins.prepared_values.end();
                if (exact ? output.bits == 32 && writer.bits == 64
                          : output.bits == 32 || writer.bits == 32)
                  body += "low 32 bits of ";
                if (exact && prepared->second.anchor_site &&
                    graph[*prepared->second.anchor_site].operation->DerivesFrameAddress()) {
                  body += "at(+";
                  append_number(*prepared->second.anchor_site * 4);
                  body += ", " + PreparedExpression(function, prepared->second, writer.bits) + ")";
                } else if (writer.op == Op::kLoad) {
                  body += "at(+";
                  append_number(graph[site].Word(site) * 4);
                  body += ", " + ReadingLoad(function, site, nullptr, writer, output.reg) + ")";
                } else {
                  body += exact ? PreparedExpression(function, prepared->second, writer.bits)
                                : "x" + to_string(writer.right);
                  body += " at +";
                  append_number(graph[site].Word(site) * 4);
                }
                body += '\n';
              }
              if (fields && fields->size() == 1) {
                const auto& field = fields->front();
                const auto slot = name + "_" + FieldIdentifier(field.displacement);
                const auto prefix = output.inline_observation
                    ? "  const " + FieldType(field.bits, field.uses.address) + " " + slot
                    : "  " + slot + " = ";
                emit(prefix + "{" + Adjusted(name, field.displacement) + "};\n");
              }
            }
        }
        continue;
      }
      if (!plan.dispatch.empty() && o.register_target) {
        const auto offset = point.Word(i) * 4;
        const auto* pending_dispatch = dispatch_sites.Consume(offset);
        if (!pending_dispatch || !pending_dispatch->Matches(point, i))
          return Failure{offset, "mismatched_guarded_call", artifact::Stage::kRender};
        const auto& targets = pending_dispatch->targets;
        emit("  switch (" + Reg(o.left, 64) + ") {\n");
        for (const auto& target : targets.entries) {
          const auto name = "function_" + to_string(target.function);
          emit("    case " + Constant(target.address, 64) + ": {\n");
          emit((target.checked_return ? "      bool checked_" : "      void ") +
               name + "(RegisterState&);\n");
          if (o.op == Op::kTailCall) {
            if (!dispatch_condition.empty())
              emit_failure("      if (!(" + dispatch_condition + ")) return ", invalid_return);
          } else {
            emit("      s.x30 = " + ProgramAddress(o, offset + 4) + ";\n");
          }
          if (target.checked_return)
            emit_failure("      if (!checked_" + name + "(s)) return ", invalid_return);
          else
            emit("      " + name + "(s);\n");
          emit(o.op == Op::kTailCall ? "      return;\n    }\n" : "      break;\n    }\n");
        }
        if (targets.NeedsFallback())
          emit_failure("    default: return ", "s.incomplete_before(" + to_string(offset) + ")");
        emit("  }\n");
        continue;
      }
      if (!o.symbolic_pc && !o.value)
        return Failure{point.Word(i) * 4, "unresolved_call",
                       artifact::Stage::kRender};
      // A tail transfer observes the restored link and stack before the
      // destination executes. A failed check must not run its side effects.
      if (o.op == Op::kTailCall && !dispatch_condition.empty())
        emit_failure("  if (!(" + dispatch_condition + ")) return ", invalid_return);
      if (o.op == Op::kTailCall && plan.transfer_checks && plan.dispatch.empty())
        emit("  if (!(" + ReturnCondition(nullptr, plan.transfer_checks) +
             ")) return void(completed = false);\n");
      if (o.op == Op::kCall && !plan.call_frame_checks.empty()) {
        const auto offset = point.Word(i) * 4;
        const auto frame = std::ranges::lower_bound(plan.call_frame_checks, offset, {},
                                                    &artifact::CallFrameCheck::byte_offset);
        if (frame != plan.call_frame_checks.end() && frame->byte_offset == offset) {
          // Ordinary calls may run inside a live frame with dirty saved
          // registers. Check the call boundary before writing the link.
          native::ReturnChecks reserved;
          if (frame->platform_register) reserved.general = 1u << *frame->platform_register;
          emit("  if (!(" + ReturnCondition(nullptr, reserved, frame->stack_offset) +
               ")) return void(completed = false);\n");
        }
      }
      if (o.relocated_call)
        emit(string(o.op == Op::kTailCall ? "  s.require_direct_jump("
                                          : "  s.require_direct_call(") +
             ProgramAddress(o, point.Word(i) * 4) + ", s.function_address(" +
             to_string(point.target) + "));\n");
      auto begin_call = [&](const string& declaration) {
        if (first_prototype.empty() ||
            (first_prototype != declaration && other_prototypes.insert(declaration).second)) {
          if (first_prototype.empty()) first_prototype = declaration;
          auto& output = indent ? declarations : body;
          output.append("  ").append(declaration).append(";\n");
        }
        if (o.op == Op::kCall)
          emit("  s.x30 = " + ProgramAddress(o, point.Word(i) * 4 + 4) + ";\n");
      };
      auto emit_local_call = [&](const ScalarSyntax& syntax, unsigned result, bool commit = true) {
        if (o.op != Op::kCall) return false;
        // Keep the original immutable definition when other consumers
        // already refer to its SSA name, including typed address views.
        const bool named = plan.stateful.named_result == i &&
                           (plan.scalars.bindings.empty() || !plan.scalars.bindings[i].initialize);
        if (!named) {
          if (plan.scalars.bindings.empty()) return false;
          const auto& binding = plan.scalars.bindings[i];
          if (!binding.call_result_bits || (!binding.destination && !binding.discard_result)) return false;
        }
        // The link changes before a possible fault. Publish the result
        // only on the normal path, keeping it in scope for later reads.
        begin_call(syntax.declaration);
        if (named) {
          // An effect helper may already have published its normal result.
          emit("  " + NamedResult(plan.stateful, syntax.expression, i, commit) + "\n");
          return true;
        }
        const auto& binding = plan.scalars.bindings[i];
        if (binding.discard_result) {
          emit("  " + syntax.expression + ";\n");
          return true;
        }
        const string type = binding.initialize
                                ? (binding.call_result_bits == 32 ? "const u32 " : "const u64 ")
                                : "";
        const auto value = binding.returned_address ? LocalName(function, i + 1)
                                                    : VariableName(plan, binding.destination);
        emit("  " + type + value + " = " + syntax.expression + ";\n");
        if (commit && binding.write_state) emit("  " + Reg(result, 64) + " = " + value + ";\n");
        if (binding.returned_address) emit_view(i);
        return true;
      };
      if (!plan.state_calls.empty() && o.PlainDirectCall()) {
        const auto access = std::ranges::lower_bound(plan.state_calls, i, {}, &native::StateCall::site);
        if (access != plan.state_calls.end() && access->site == i && access->normal.bits) {
          const auto& normal = access->normal;
          const auto syntax = EffectFunction(point.target, normal.Signature(), normal.references, {}, &function, i);
          if (emit_local_call(syntax, normal.result_register, normal.commit)) continue;
          begin_call(syntax.declaration);
          const bool forward = o.op == Op::kTailCall && stateful.result_bits &&
                               (!normal.commit || plan.stateful.forward_tail_result);
          const auto prefix = forward ? "return " :
                              normal.commit ? Reg(normal.result_register, 64) + " = " : "";
          emit("  " + prefix + syntax.expression + ";\n");
          if (!forward && o.op == Op::kTailCall) emit_return("  ");
          continue;
        }
        if (access != plan.state_calls.end() && access->site == i &&
            (access->load_result || access->frame_store || (o.op == Op::kTailCall && access->store_bits))) {
          const auto syntax = MemoryFunction(point.target, access->Parameters(), MemorySyntax::kCall,
              {access->store_input, access->store_bits, access->load_bits},
              &function, i);
          if (access->load_result && emit_local_call(syntax, *access->load_result)) continue;
          begin_call(syntax.declaration);
          const bool forward = o.op == Op::kTailCall && plan.stateful.forward_tail_result;
          const auto commit = forward ? "return " :
                              access->load_result ? Reg(*access->load_result, 64) + " = " : "";
          emit("  " + commit + syntax.expression + ";\n");
          if (!forward && o.op == Op::kTailCall) emit_return("  ");
          continue;
        }
      }
      const auto call = std::ranges::lower_bound(
          plan.scalar_calls, i, {}, &native::ScalarCall::site);
      if (call != plan.scalar_calls.end() && call->site == i) {
        const bool forwarding = scalar.result_bits != 0;
        const auto syntax = ScalarFunction(
            call->scalar, point.target, forwarding ? &plan.scalars : nullptr,
            call->extra_outputs, &function, i);
        if (emit_local_call(syntax, call->scalar.result_register)) continue;
        begin_call(syntax.declaration);
        if (forwarding) {
          publish(call->extra_outputs);
          emit("  return " + syntax.expression + ";\n");
        } else {
          emit("  " + Reg(call->scalar.result_register, 64) + " = " +
               syntax.expression + ";\n");
          if (o.op == Op::kTailCall) emit("  return;\n");
        }
        continue;
      }
      const auto name = "function_" + to_string(point.target);
      if (!plan.checked_dependencies.empty() &&
          std::ranges::binary_search(plan.checked_dependencies, point.target)) {
        begin_call("bool checked_" + name + "(RegisterState&)");
        emit_failure("  if (!checked_" + name + "(s)) return ",
                     plan.dispatch.empty() ? "void(completed = false)" : invalid_return);
        if (o.op == Op::kTailCall) emit("  return;\n");
        continue;
      }
      begin_call("void " + name + "(RegisterState&)");
      if (point.NormalControl() == ir::NormalPath::kTerminal) {
        emit("  return " + name + "(s);\n");
        continue;
      }
      const native::CleanupEdge* cleanup = nullptr;
      if (cleanups) {
        auto it = cleanups->edges.find(i);
        if (it != cleanups->edges.end()) cleanup = &it->second;
      }
      if (!cleanup) {
        emit("  " + name + "(s);\n");
        continue;
      }
      emit("  try {\n    " + name +
           "(s);\n"
           "  } catch (const RegisterState::Unwind& unwind) {\n"
           "    cleanup_" +
           to_string(cleanup->path->landing) + "(unwind" +
           (cleanup->path->entry_count > 1
                ? ", " + Constant(cleanup->landing, 64)
                : "") +
           ");\n  }\n");
      continue;
    }
    if (o.op == Op::kResume) {
      if (!cleanup_body)
        return Failure{point.Word(i) * 4, "unexpected_resume",
                       artifact::Stage::kRender};
      const bool rebased = cleanup_body->rebase.has_value();
      emit("  s.x30 = " + OpenAddress(o.value, rebased) +
           ";\n"
           "  s.prepare_resume(unwind, " +
           OpenAddress(cleanup_body->resume, rebased) +
           ");\n"
           "  throw;\n");
      continue;
    }
    if (o.SystemAccess()) {
      const auto statement = SystemAccessStatement(o, i, pairs);
      if (statement.empty())
        return Failure{point.Word(i) * 4, "unsupported_system_register", artifact::Stage::kRender};
      if (open && plan.open_call_base &&
          (o.op == Op::kSystemRead || o.op == Op::kSystemWrite || o.SingleSystemInstruction())) {
        const auto event = state_checks.SystemRegisterAccess(i);
        if (!event) return Failure{point.Word(i) * 4, "unverified_system_register", artifact::Stage::kRender};
        observe_site(*event, system_observer, "system_site");
      }
      emit("  " + statement + "\n");
      continue;
    }
    const auto scalable_input = [&](unsigned reg) {
      return plan.stateful.Reads(i, reg) ? EntryValue(plan, reg, o.bits) : Reg(reg, o.bits);
    };
    const auto scalable_write = [&](const string& value) {
      if (plan.stateful.named_result == i || plan.stateful.Joins(o.dst))
        return NamedResult(plan.stateful, value, i);
      const auto destination = plan.stateful.Aliases(o.dst) ? "inout" + to_string(o.dst) : Reg(o.dst, 64);
      return destination + " = " + value + ";";
    };
    if (open && plan.open_call_base && (o.ScalableWhile() || o.op == Op::kScalableBroadcast || o.ScalableVectorMemory())) {
      const auto event = state_checks.ScalableVector(i);
      if (!event) return Failure{point.Word(i) * 4, "unverified_scalable_vector", artifact::Stage::kRender};
      observe_site(*event, scalable_observer, "scalable_vector_site");
    }
    if (o.ScalableWhile()) {
      const auto width = to_string(o.element_bits);
      const auto type = string(o.unsigned_integer ? "std::uint" : "std::int") + to_string(o.bits) + "_t";
      const auto inclusive = o.op == Op::kScalableWhileLessEqual ? "true" : "false";
      emit("  {\n    const auto predicate = abcd::arm64::ScalablePredicate::While<" +
           type + ", " + inclusive + ">(s.sve_vector_bits(), " + width + ", " +
           scalable_input(o.left) + ", " + scalable_input(o.right) + ");\n"
           "    s.n = (predicate.Bytes().front() & 1) != 0;\n    s.z = !s.n;\n"
           "    s.c = !predicate.LastActive(" + width + ");\n    s.v = false;\n"
           "    s.write_sve_predicate(" + to_string(o.dst) + ", predicate);\n  }\n");
      continue;
    }
    if (o.op == Op::kScalablePredicateInit) {
      const auto predicate =
          "abcd::arm64::ScalablePredicate::Initialize(s.sve_vector_bits(), " +
          to_string(o.element_bits) + ", " + to_string(o.value) + ")";
      const auto write = "s.write_sve_predicate(" + to_string(o.dst) + ", ";
      if (o.flags) {
        // PredTest(result, result, esize): an initialized prefix is nonempty
        // exactly when bit zero is set. Both writes follow the checked read.
        emit("  {\n    const auto predicate = " + predicate +
             ";\n    s.n = (predicate.Bytes().front() & 1) != 0;\n"
             "    s.z = s.c = !s.n;\n    s.v = false;\n    " + write + "predicate);\n  }\n");
      } else {
        emit("  " + write + predicate + ");\n");
      }
      continue;
    }
    if (o.ReadsScalablePredicates()) {
      if (o.op == Op::kScalablePredicateCount && o.dst == kRegisters.zero) {
        emit("  (void)s.sve_vector_bits();\n");
        continue;
      }
      const auto read = [](unsigned id) {
        return "s.read_sve_predicate(" + to_string(id) + ", vector_bits)";
      };
      const auto predicate_flags = [&](const string& expression) {
        emit("    const auto flags = " + expression + ";\n"
             "    s.n = flags.n;\n    s.z = flags.z;\n    s.c = flags.c;\n    s.v = false;\n");
      };
      const bool permutation = o.PermutesScalablePredicates();
      const bool unpack = o.op == Op::kScalablePredicateUnpack;
      const bool unary = unpack || o.op == Op::kScalablePredicateReverse;
      const string first = permutation || unpack ? "left" : "mask";
      emit("  {\n    const auto vector_bits = s.sve_vector_bits();\n"
           "    const auto " + first + " = " + read(o.left) + ";\n");
      if (!unary)
        emit("    const auto operand = " + (o.left == o.right ? first : read(o.right)) + ";\n");
      if (unpack) {
        emit("    const auto result = abcd::arm64::ScalablePredicate::Unpack(vector_bits, " +
             string(o.upper_half ? "true" : "false") + ", left);\n    s.write_sve_predicate(" +
             to_string(o.dst) + ", result);\n");
      } else if (permutation) {
        emit("    const auto result = abcd::arm64::ScalablePredicate::Permute(vector_bits, " +
             to_string(o.element_bits) + ", " + LanePermutationExpression(o.Permutation()) +
             (unary ? ", left" : ", left, operand") + ");\n    s.write_sve_predicate(" +
             to_string(o.dst) + ", result);\n");
      } else if (o.op == Op::kScalablePredicateFirst || o.op == Op::kScalablePredicateNext) {
        const auto width = to_string(o.element_bits);
        const string action = o.op == Op::kScalablePredicateFirst
                                  ? "First(vector_bits, " : "Next(vector_bits, " + width + ", ";
        emit("    const auto result = abcd::arm64::ScalablePredicate::" + action + "mask, operand);\n");
        predicate_flags("abcd::arm64::ScalablePredicatePair(vector_bits, mask, result.Bytes()).Test(" +
                        width + ")");
        emit("    s.write_sve_predicate(" + to_string(o.dst) + ", result);\n");
      } else if (o.op == Op::kScalableBreakBefore || o.op == Op::kScalableBreakAfter) {
        const string boundary = o.op == Op::kScalableBreakBefore ? "kBefore" : "kAfter";
        string previous;
        if (o.merge_inactive)
          previous = ", " + (o.dst == o.left ? "mask" : o.dst == o.right ? "operand" : read(o.dst));
        emit("    const auto result = abcd::arm64::ScalablePredicate::Break(vector_bits, "
             "abcd::arm64::ScalablePredicate::Boundary::" + boundary + ", mask, operand" + previous + ");\n");
        if (o.flags)
          predicate_flags("abcd::arm64::ScalablePredicatePair(vector_bits, mask, result.Bytes()).Test()");
        emit("    s.write_sve_predicate(" + to_string(o.dst) + ", result);\n");
      } else if (o.op == Op::kScalablePredicateLogic) {
        constexpr std::array names{"kAnd", "kBitClear", "kXor", "kSelect", "kOr",
                                   "kOrNot", "kNor", "kNand"};
        const auto action = static_cast<unsigned>(o.predicate_logic);
        if (action >= names.size())
          return Failure{point.Word(i) * 4, "invalid_predicate_logic", artifact::Stage::kRender};
        const auto other = o.extra == o.left ? "mask" : o.extra == o.right
                               ? "operand" : read(o.extra);
        emit("    const auto other = " + other + ";\n"
             "    const auto result = abcd::arm64::ScalablePredicate::Logic(vector_bits, "
             "abcd::native::PredicateLogic::" + names[action] + ", mask, operand, other);\n");
        // Do not read the governing mask after committing an aliased Pd.
        if (o.flags)
          predicate_flags("abcd::arm64::ScalablePredicatePair(vector_bits, mask, result.Bytes()).Test()");
        emit("    s.write_sve_predicate(" + to_string(o.dst) + ", result);\n");
      } else {
        emit("    const abcd::arm64::ScalablePredicatePair predicates(vector_bits, mask, operand);\n");
        if (o.op == Op::kScalablePredicateTest) {
          predicate_flags("predicates.Test()");
        } else {
          emit("    " + scalable_write("predicates.CountActive(" + to_string(o.element_bits) + ")") + "\n");
        }
      }
      emit("  }\n");
      continue;
    }
    if (o.op == Op::kScalableBroadcast) {
      const auto input = o.left_stack ? string("s.sp") :
          plan.stateful.Reads(i, o.left) ? EntryValue(plan, o.left, o.element_bits == 64 ? 64 : 32)
                                        : Reg(o.left, 64);
      emit("  {\n    const auto vector_bits = s.sve_vector_bits();\n"
           "    abcd::arm64::BroadcastScalable(s, vector_bits, " + to_string(o.dst) + ", " +
           to_string(o.element_bits) + ", " + input + ");\n  }\n");
      continue;
    }
    if (o.ScalableVectorMemory()) {
      const string action = o.WritesMemory() ? "StoreScalableVector"
                          : o.memory.sign ? "LoadScalableVector<true>" : "LoadScalableVector";
      const auto base = o.memory.stack ? string("s.sp")
                       : plan.stateful.Reads(i, o.left) ? EntryValue(plan, o.left, 64) : Reg(o.left, 64);
      emit("  {\n    const auto vector_bits = s.sve_vector_bits();\n"
           "    abcd::arm64::" + action + "(s, vector_bits, " + to_string(o.dst) + ", " +
           to_string(o.right) + ", " + to_string(o.element_bits) + ", " + to_string(o.memory.bits) +
           ", " + base + ", " + to_string(o.displacement) + (o.memory.stack ? ", true" : ", false") +
           (order == artifact::ByteOrder::kBig ? ", true" : ", false") + ");\n  }\n");
      continue;
    }
    if (o.ScalablePredicateMemory()) {
      const string action = o.ReadsMemory() ? "LoadScalablePredicate" : "StoreScalablePredicate";
      const auto base = o.memory.stack ? string("s.sp")
                       : plan.stateful.Reads(i, o.left) ? EntryValue(plan, o.left, 64) : Reg(o.left, 64);
      emit("  {\n    const auto vector_bits = s.sve_vector_bits();\n"
           "    abcd::arm64::" + action + "(s, vector_bits, " + to_string(o.dst) + ", " + base +
           ", " + to_string(o.displacement) + (o.memory.stack ? ", true);\n" : ", false);\n") + "  }\n");
      continue;
    }
    if (o.ScalarScalableCount()) {
      const auto length = "abcd::arm64::CountScalableElements(s.sve_vector_bits(), " +
                          to_string(o.element_bits) + ", " + to_string(o.value) + ", " +
                          to_string(o.displacement) + ")";
      if (o.destination_stack)
        return Failure{point.Word(i) * 4, "unproven_scalable_stack", artifact::Stage::kRender};
      if (open && plan.open_call_base) {
        const auto event = state_checks.ScalableCount(i);
        if (!event) return Failure{point.Word(i) * 4, "unverified_scalable_count", artifact::Stage::kRender};
        observe_site(*event, count_observer, "scalable_count_site");
      }
      if (o.dst == kRegisters.zero) {
        // Even a discarded XZR result must perform the checked state read.
        emit("  (void)" + length + ";\n");
      } else if (o.op == Op::kScalableLengthAdd) {
        const auto base = o.left_stack ? string("s.sp") : scalable_input(o.left);
        // Check the active length before reading the base and committing Rd.
        emit("  {\n    const auto delta = " + length + ";\n    " +
             scalable_write(base + " + delta") + "\n  }\n");
      } else {
        emit("  " + scalable_write(length) + "\n");
      }
      continue;
    }
    if (o.EnvironmentTransfer()) {
      // The only supported open environment request was consumed above
      // by the dedicated supervisor protocol. A local helper cannot prove it.
      if (open)
        return Failure{point.Word(i) * 4, "unverified_environment_request", artifact::Stage::kRender};
      const auto method = o.op == Op::kSupervisorCall ? "supervisor_call"
                        : o.op == Op::kHypervisorCall ? "hypervisor_call"
                        : o.op == Op::kMonitorCall ? "monitor_call" : "debug_halt";
      if (plan.reading_origins)
        emit(string("  s = normal_resume_of(") + method + ", s, immediate=" +
             to_string(o.value) + ", pc=+" + to_string(point.Word(i) * 4) + ");\n");
      else
        emit(string("  s.") + method + "(" + Constant(o.value, 32) + ");\n");
      continue;
    }
    if (o.op == Op::kSetPointerModifierMode) {
      emit("  s.pacm = s.pacm_enabled();\n");
      continue;
    }
    if (o.op == Op::kFeatureCheck) {
      emit("  s.x16 &= s.guarded_control_stack_enabled() ? ~1ull : ~0ull;\n");
      continue;
    }
    if (o.op == Op::kDebugChangeState) {
      emit("  return s.debug_change_state_undefined(" + to_string(o.destination_level) +
           ", " + Constant(o.value, 32) + ");\n");
      continue;
    }
    if (o.op == Op::kDebugRestore) {
      emit("  return s.debug_restore_undefined();\n");
      continue;
    }
    if (o.op == Op::kExceptionReturn) {
      if (!o.right_stack) {
        emit("  return s.exception_return();\n");
        continue;
      }
      emit(o.pointer_action == native::PointerAction::kAuthenticateCodeB
               ? "  return s.exception_return_authenticated_b(s.sp);\n"
               : "  return s.exception_return_authenticated_a(s.sp);\n");
      continue;
    }
    if (native::SynchronousTrap(o.op)) {
      const auto callback = o.op == Op::kSoftwareBreakpoint
                                ? "software_breakpoint"
                                : "undefined_instruction";
      emit(string("  return s.") + callback + "(" + Constant(o.value, 32) + ");\n");
      continue;
    }
    if (o.TransformsLink() && o.link_modifier != native::LinkModifier::kZero) {
      // A combined authenticated return transfers to the checked
      // destination itself. Do not follow it with an unchecked LR read.
      if (o.op == Op::kReturn && state_view && !open) {
        emit("  return " + LinkStatement(o) + "\n");
      } else {
        emit("  " + LinkStatement(o) + "\n");
        if (o.op == Op::kReturn) emit_return("  ");
      }
      continue;
    }
    if (o.op == Op::kReturn) {
      if (!plan.jump_entries.empty()) {
        emit("  return s.jump_return(" + Reg(o.left, 64) + ");\n");
        continue;
      }
      if (open) state_checks.Record(i);
      if (open && o.left != kRegisters.link) {
        emit("  return env.return_to(s, u64(" + Reg(o.left, 64) + "));\n");
        continue;
      }
      if (state_view && !open && o.left != kRegisters.link) {
        emit("  return_to(" + Reg(o.left, 64) + ", s);\n");
        continue;
      }
      if (publications.empty())
        publish(0);
      else
        emit(publications);
      if (!plan.scalars.interface_facts.result_bits || plan.scalars.result_storage_bits)
        emit_return("  ");
      continue;
    }
    if (o.ExecutionHint()) {
      if (open) state_checks.Record(i);
      emit(o.op == Op::kYieldHint   ? "  s.yield_hint();\n"
           : o.op == Op::kSendEvent ? "  s.send_event();\n"
                                    : "  s.send_local_event();\n");
      continue;
    }
    if (o.Barrier() || o.SystemHint() || o.Waits()) {
      if (open && plan.open_call_base && o.Waits()) {
        const auto event = state_checks.Wait(i);
        if (!event) return Failure{point.Word(i) * 4, "unverified_wait", artifact::Stage::kRender};
        observe_site(*event, wait_observer, "wait_site");
      }
      if (open && (o.Barrier() || o.SystemHint())) state_checks.Record(i);
      emit("  " + SystemStatement(o) + "\n");
      continue;
    }
    if (o.op == Op::kClearExclusive) {
      if (open) state_checks.Record(i);
      emit("  s.clear_exclusive(" + Constant(o.value, 32) + ");\n");
      continue;
    }
    const native::PackedWord* packed = nullptr;
    if (!packed_words.empty() && packed_words.front().site == i) {
      packed = &packed_words.front();
      packed_words = packed_words.subspan(1);
    }
    std::optional<std::uint64_t> vector_check;
    if (open && plan.open_call_base && OpenStateChecks::NeedsVectorAccess(o)) {
      if (!vector_guard) {
        declarations +=
            "  const auto vector_access = [](auto& context, const auto& state, u64 pc) -> void {\n"
            "    if constexpr (requires { context.check_vector_access(state, pc); })\n"
            "      return context.check_vector_access(state, pc);\n"
            "  };\n";
        vector_guard = true;
      }
      vector_check = *plan.open_call_base + point.Word(i) * 4;
      begin_address_line("  vector_access(env, s, ", *vector_check);
      body += ");\n";
    }
    if (vector_check && !o.element_bits && ScalarFloatingStep(o)) state_checks.Record(i, nullptr, vector_check);
    if (o.op == Op::kFloatCompare || o.op == Op::kFloatConditionalCompare) {
      const auto left = ReadBits(o.left_view, o.left, o.bits);
      const auto right = o.immediate ? Constant(0, o.bits)
                                     : ReadBits(o.left_view, o.right, o.bits);
      const auto compare = "abcd::arm64::CompareFloat<" + to_string(o.bits) +
                           ">(s, " + left + ", " + right +
                           (o.signal_all_nans ? ", true);" : ", false);");
      emit("  " +
           (o.op == Op::kFloatCompare ? compare
                                      : ConditionalCompare(o, Predicate(o), compare)) +
           "\n");
      continue;
    }
    auto emit_vector_result = [&](const string& expression) {
      emit("  " + expression + "\n");
      if (!plan.reading_origins) return;
      // Observe the committed state once the operation has succeeded.
      // Re-evaluating the expression could repeat a floating-point effect
      // or read a destination aliased with one of its inputs.
      const auto& origins = *plan.reading_origins;
      auto capture = [&](native::RegisterView view, unsigned bits, std::uint32_t registers) {
        if (registers && (registers & native::ReadingOrigins::VectorWords(o, view)))
          emit_copy(VectorWordName(view, o.dst), ReadBits(view, o.dst, bits));
      };
      capture(native::RegisterView::kVectorLow, 64, origins.low_words.registers);
      capture(native::RegisterView::kVectorFull, 128, origins.full_vectors.registers);
    };
    if (o.element_bits) {
      const auto expression = packed ? PackedWordExpression(function, *packed) : PackedExpression(o);
      if (expression.empty())
        return Failure{point.Word(i) * 4, "unsupported_vector_operation",
                       artifact::Stage::kRender};
      emit_vector_result(expression);
      if (vector_check) state_checks.Record(i, nullptr, vector_check);
      continue;
    }
    if (o.op == Op::kFloatMultiplyAdd || o.op == Op::kFloatMultiplySubtract ||
        o.op == Op::kFloatNegatedMultiplyAdd ||
        o.op == Op::kFloatNegatedMultiplySubtract) {
      const bool negate_left = o.op == Op::kFloatMultiplySubtract ||
                               o.op == Op::kFloatNegatedMultiplyAdd;
      const bool negate_addend = o.op == Op::kFloatNegatedMultiplyAdd ||
                                 o.op == Op::kFloatNegatedMultiplySubtract;
      const auto value = "abcd::arm64::FloatFusedMultiplyAdd<" +
                         to_string(o.bits) +
                         (negate_left ? ", true" : ", false") +
                         (negate_addend ? ", true" : ", false") + ">(s, " +
                         ReadBits(o.left_view, o.left, o.bits) + ", " +
                         ReadBits(o.left_view, o.right, o.bits) + ", " +
                         ReadBits(o.left_view, o.extra, o.bits) + ")";
      emit_vector_result(WriteVector(o.data_view, o.dst, value));
      continue;
    }
    if (o.op == Op::kBFloatConvert) {
      emit_vector_result("abcd::arm64::WriteBFloat(s, " + to_string(o.dst) + ", " +
                         ReadBits(o.left_view, o.left, o.source_bits) + ");");
      continue;
    }
    if (o.op == Op::kFloatConvert) {
      const auto value =
          "abcd::arm64::FloatConvert<" + to_string(o.bits) + ", " +
          to_string(o.source_bits) +
          (o.rounding == native::Rounding::kOdd ? ", true" : "") + ">(s, " +
          ReadBits(o.left_view, o.left, o.source_bits) + ")";
      emit_vector_result(WriteVector(o.data_view, o.dst, value));
      continue;
    }
    if (o.op == Op::kFloatRound || o.op == Op::kFloatSquareRoot ||
        o.op == Op::kFloatAbs || o.op == Op::kFloatNegate) {
      const auto value =
          FloatingUnary(o, o.bits, ReadBits(o.left_view, o.left, o.bits));
      emit_vector_result(WriteVector(o.data_view, o.dst, value));
      continue;
    }
    if (const auto* name = FloatingBinaryName(o.op)) {
      const auto value = string("abcd::arm64::Float") + name + "<" +
                         to_string(o.bits) + ">(s, " +
                         ReadBits(o.left_view, o.left, o.bits) + ", " +
                         ReadBits(o.left_view, o.right, o.bits) + ")";
      emit_vector_result(WriteVector(o.data_view, o.dst, value));
      continue;
    }
    if (o.op == Op::kFloatSelect) {
      const auto value = "(" + Predicate(o, &function, i) + ") ? " +
                         ReadBits(o.left_view, o.left, o.bits) + " : " +
                         ReadBits(o.left_view, o.right, o.bits);
      emit_vector_result(WriteVector(o.data_view, o.dst, value));
      continue;
    }
    if (o.op == Op::kFloatToInt32Modulo) {
      const auto destination =
          o.dst == kRegisters.zero ? string{} : Reg(o.dst, 64) + " = ";
      emit("  " + destination + "abcd::arm64::FloatToInt32Modulo(s, " +
           ReadBits(o.left_view, o.left, o.source_bits) + ");\n");
      continue;
    }
    if (o.op == Op::kIntegerToFloat || o.op == Op::kFloatToInteger) {
      const auto value = FloatingUnary(
          o, o.bits, ReadBits(o.left_view, o.left, o.source_bits));
      // A zero-register destination discards only the result, not FP
      // exceptions.
      if (!o.GeneralData() && o.left_view == native::RegisterView::kVectorLow)
        emit_vector_result("abcd::arm64::CommitScalarConversion<" + to_string(o.bits) +
                           ">(s, " + to_string(o.dst) + ", " + value + ");");
      else if (!o.GeneralData())
        emit_vector_result(WriteVector(o.data_view, o.dst, value));
      else
        emit("  " +
             (o.dst == kRegisters.zero ? string{} : Reg(o.dst, 64) + " = ") +
             value + ";\n");
      continue;
    }
    if (o.op == Op::kBitMove) {
      if (open) state_checks.Record(i, nullptr, vector_check);
      const auto value = o.immediate ? Constant(o.value, o.bits)
                                     : ReadBits(o.left_view, o.left, o.bits);
      if (!o.GeneralData())
        emit_vector_result(WriteVector(o.data_view, o.dst, value));
      else if (o.dst != kRegisters.zero)
        emit("  " + Reg(o.dst, 64) + " = " + value + ";\n");
      continue;
    }
    if (o.op == Op::kCheckedPointerOffset || o.op == Op::kCheckedPointerProduct) {
      const string base = o.left_stack ? "s.sp" : Reg(o.left, 64);
      const string dest = o.destination_stack ? "s.sp" : Reg(o.dst, 64);
      const auto right = Reg(o.right, 64);
      string call;
      if (o.op == Op::kCheckedPointerProduct) {
        call = "CheckedPointerProduct(" + Reg(o.extra, 64) + ", " + base + ", " + right;
      } else {
        call = "CheckedPointerOffset(" + base + ", " + right;
        if (o.distance) call += " << " + to_string(o.distance);
      }
      call += o.subtract_offset ? ", true" : ", false";
      emit("  " + dest + " = abcd::arm64::" + call + ", s.pointer_checks);\n");
      continue;
    }
    if (o.op == Op::kRandomTag) {
      const string source = o.left_stack ? "s.sp" : Reg(o.left, 64);
      const string dest = o.destination_stack ? "s.sp" : Reg(o.dst, 64);
      emit("  " + dest + " = s.random_tag(" + source + ", " + Reg(o.right, 64) + ");\n");
      continue;
    }
    if (o.op == Op::kPointerTransform) {
      if (open && plan.open_call_base) {
        if (const auto event = state_checks.Pointer(i)) {
          const auto target = o.dst == kRegisters.zero ? string{} : Reg(o.dst, 64) + " = ";
          const auto modifier = o.right_stack ? "s.sp" : Reg(o.right, 64);
          const auto extra = Reg(o.extra, 64);
          if (o.conditional_second_modifier) emit("  { const bool use_second = bool(s.pacm);\n");
          const auto active = o.conditional_second_modifier ? "use_second" :
                              o.extra == kRegisters.zero ? "false" : "true";
          const auto second = o.conditional_second_modifier ? "(use_second ? " + extra + " : 0ull)" : extra;
          emit("  " + target + "s.pointer_operation_at(" + OpenAddress(event->pc, rebased) +
               ", " + Constant(event->word, 32) + ", u64(" + Reg(o.left, 64) + "), u64(" +
               modifier + "), " + active + ", u64(" + second + "));\n");
          if (o.conditional_second_modifier) emit("  }\n");
          continue;
        }
      }
      emit("  " + PointerStatement(o) + "\n");
      continue;
    }
    if (o.Bulk()) {
      emit("  " + BulkStatement(o) + "\n");
      continue;
    }
    if (o.AccessesMemory() || o.Prefetch()) {
      if (plan.reading_origins && o.op == Op::kStore) {
        const auto limit = join_reads.empty() ? end : std::min<std::size_t>(end, join_reads.front().site);
        if (const auto run = function.RepeatedStores(i, limit)) {
          emit("  for (u64 byte_offset = 0; byte_offset < " + to_string((run->end - i) * run->stride) +
               "ull; byte_offset += " + to_string(run->stride) + "ull) {\n");
          emit("    " + MemoryStatement(o, order, point.Word(i) * 4, nullptr, function, nullptr,
                                        i, pairs, nullptr, &*run) + "\n  }\n");
          i = run->end - 1;
          continue;
        }
      }
      const auto* slot = plan.frame.At(i);
      // In a projected method each use needs its own proof. A different
      // use of the same physical register may have a different origin.
      while (!uses.empty() && uses.front().site < i) uses = uses.subspan(1);
      const auto* use = !uses.empty() && uses.front().site == i
                            ? &uses.front()
                            : nullptr;
      OpenMemoryOrder memory(o);
      if (open && plan.open_call_base && (OpenMemoryOrder::Supports(o) || ScalarAtomicUpdate(o, true))) {
        // One observation per dynamic instruction, before either half.
        // The environment may consume it without touching machine state.
        if (!memory_observer) {
          declarations +=
              "  const auto memory_site = [](auto& context, u64 pc, unsigned count) {\n"
              "    if constexpr (requires { context.observe_memory_site(pc, count); })\n"
              "      context.observe_memory_site(pc, count);\n"
              "  };\n";
          memory_observer = true;
        }
        const auto pc = *plan.open_call_base + point.Word(i) * 4;
        const auto steps = o.TransferSequence().count;
        memory.Site(pc, steps);
        begin_address_line("  memory_site(env, ", pc);
        body += ", ";
        append_number(steps);
        body += ");\n";
      }
      auto statement = MemoryStatement(o, order, point.Word(i) * 4, slot, function, use, i, pairs,
                                       open ? &memory : nullptr, nullptr, packed, &argument_arrays.local, &buffer);
      if (o.op == Op::kStore && !plan.scalars.bindings.empty() && plan.scalars.bindings[i].frame_write_anchor)
        statement += " /* store" + to_string(i + 1) + " */";
      emit_statement(statement);
      if (open) state_checks.Record(i, o.Prefetch() ? nullptr : &memory, vector_check);
      if (plan.LoadedAddress(i)) emit_view(i, slot);
      continue;
    }
    if (o.op == Op::kRelativeAddress) {
      if (o.dst != kRegisters.zero)
        emit("  " + Reg(o.dst, 64) + " = " +
             ProgramAddress(o, point.Word(i) * 4, rebased ? plan.open_call_base : std::nullopt) + ";\n");
      if (open) state_checks.Record(i);
      continue;
    }
    if (o.op == Op::kTaggedOffset) {
      const auto base = o.left_stack ? "s.sp" : Reg(o.left, 64);
      const auto dest = o.destination_stack ? "s.sp" : Reg(o.dst, 64);
      emit("  " + dest + " = abcd::arm64::TaggedOffset(" + base + ", " +
           to_string(o.displacement) + ", " + to_string(o.value) +
           ", s.tag_control);\n");
      continue;
    }
    if (o.LogicalStackWrite()) {
      emit("  " + Assignment(o, predicate_cursor, i) + "\n");
      if (open) state_checks.Record(i);
      continue;
    }
    // Immediate SP reads use normal scalar bindings. Indexed reads and
    // writes to SP retain their dedicated architectural transfer.
    if ((o.DerivesFrameAddress() && !o.flags && o.StackRegisterOffset()) || o.AdjustsStack()) {
      const auto base = o.op == Op::kSetStack ? Reg(o.left, 64) : "s.sp";
      const auto dest = o.AdjustsStack() ? "s.sp" : Reg(o.dst, 64);
      const auto address = o.StackRegisterOffset()
                               ? IndexedAddress(o, base)
                               : Adjusted(base, o.displacement);
      emit("  " + dest + " = " +
           (o.TruncatesStack() ? "u32(" + address + ")" : address) + ";\n");
      if (open) state_checks.Record(i);
      continue;
    }
    if (plan.scalars.Elided(i, o))
      continue;
    if (Branch(o.op)) {
      if (point.target == i + 1) continue;
      const auto prefix =
          o.op == Op::kBranch ? string{} : "if (" + BranchPredicate(predicate_cursor, i) + ") ";
      pairs.jump_end = std::max(pairs.jump_end, point.target);
      emit("  " + prefix + "goto block_" +
           to_string(graph[point.target].Word(point.target)) + ";\n");
      continue;
    }
    if (o.dst == kRegisters.zero && !o.flags) continue;
    if (!plan.scalars.bindings.empty() && plan.scalars.bindings[i].reuse_name) {
      if (!folded.text.empty())
        return Failure{point.Word(i) * 4, "unconsumed_scalar", artifact::Stage::kRender};
      // A private definition contributes only its SSA identity. Mirrored values
      // still commit here, before any subsequent fault or external call.
      if (plan.scalars.bindings[i].write_state)
        emit_copy(Reg(o.dst, 64), LocalName(function, i + 1));
      continue;
    }
    const bool direct_return =
        (plan.stateful.direct_return && plan.stateful.named_result == i) ||
        (!plan.scalars.bindings.empty() && plan.scalars.bindings[i].direct_return);
    bool direct_stack = false;
    auto statement = Assignment(o, predicate_cursor, i, pending, &folded,
                                direct_return ? AssignmentForm::kExpression : AssignmentForm::kStatement,
                                &argument_arrays, &buffer, plan.reading_origins ? &direct_stack : nullptr);
    if (!folded.text.empty())
      return Failure{point.Word(i) * 4, "unconsumed_scalar", artifact::Stage::kRender};
    if (pending && (plan.scalars.bindings.empty() || !plan.scalars.bindings[i].destination))
      pending &= ~(std::uint32_t{1} << o.dst);
    if (statement.empty())
      return Failure{point.Word(i) * 4, "missing_effect",
                     artifact::Stage::kRender};
    if (direct_return) {
      return_statement = "return " + std::move(statement) + ";\n";
      continue;
    }
    if (!plan.scalars.bindings.empty() && plan.scalars.bindings[i].inline_next) {
      folded.text = std::move(statement);
      folded.definition = i + 1;
      continue;
    }
    const auto statement_start = body.size();
    emit_statement(statement);
    if (direct_stack)
      stack_candidates.push_back({i, statement_start, body.size()});
    if (plan.reading_origins && o.DerivesFrameAddress() && !plan.scalars.bindings.empty() &&
        plan.scalars.bindings[i].repeated_address)
      emit_view(i);
    if (open) state_checks.Record(i);
    if (!plan.scalars.bindings.empty() && plan.scalars.bindings[i].write_state &&
        !(structured_read && plan.load_result == o.dst)) {
      const auto destination = plan.scalars.bindings[i].destination;
      const auto output = plan.stateful.Aliases(o.dst) ? "inout" + to_string(o.dst) : Reg(o.dst, 64);
      const auto value = LocalName(function, destination ? destination : i + 1);
      if (plan.stateful.Joins(o.dst))
        emit("  " + NamedResult(plan.stateful, value, i) + "\n");
      else
        emit_copy(output, value);
    }
    if (plan.scalars.extra_outputs && !plan.scalars.bindings.empty() &&
        plan.scalars.bindings[i].publish) {
      const auto value = LocalName(function, i + 1);
      if (o.dst == plan.scalars.computation.result_register)
        return_statement = "return " + value + ";\n";
      else
        publications += "  output" + to_string(o.dst) + " = " + value + ";\n";
    }
  }
}
}  // namespace abcd::arm64
