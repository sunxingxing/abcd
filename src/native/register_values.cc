// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <map>
#include <memory>
#include <memory_resource>
#include <tuple>
#include <type_traits>

#include "abcd/graph/disjoint_sets.h"
#include "abcd/graph/dense_components.h"
#include "abcd/graph/dominator_builder.h"
#include "abcd/graph/unique_phi_origin.h"
#include "abcd/graph/value_dependents.h"
#include "abcd/graph/value_flow.h"
#include "abcd/graph/widest_paths.h"
#include "abcd/ir/control_flow.h"
#include "abcd/ir/phi_row.h"
#include "abcd/ir/value_inputs.h"
#include "abcd/native/address_projection.h"
#include "abcd/native/call_view.h"
#include "abcd/native/recover.h"
#include "abcd/native/register_access.h"
#include "../phase_arena.h"
#include "condition_values.h"
#include "frame_definitions.h"
#include "frame_origins.h"
#include "frame_sources.h"
#include "integer_call.h"
#include "member_composition.h"
#include "product_origin.h"
#include "register_locations.h"
#include "scalar_transfer.h"

namespace abcd::native {
namespace {
using Id = std::uint32_t;
constexpr Id absent = ir::UseChains::end;
constexpr Id unknown = 0;
constexpr Id zero = 1;

// Ordinary pairs name the second register explicitly. Structure transfers
// instead enumerate consecutive registers with architectural wraparound.
void VisitVectorDestinations(const Operation& op, auto visit) {
  const unsigned count = op.memory.pair ? 2 :
      op.memory.layout != StructureLayout::kNone ? op.register_count : 1;
  for (unsigned i = 0; i < count; ++i)
    visit(i && op.memory.pair ? op.memory.second : (op.dst + i) % 32);
}

using detail::flags;
using detail::RegisterSet;
using detail::stack_pointer;

bool ReadsFlags(Op op) {
  return detail::UpdatesFlags(op) || detail::Selects(op) ||
         detail::ConditionalCompare(op) || detail::UsesCarry(op);
}

using detail::PredicateInputs;
using detail::ScalarTransfer;
using detail::ImmediateAddressStep;

std::optional<ScalarTransfer> Describe(const Operation& op,
                                       const RegisterRoles& roles) {
  // Full transfers have one explicit SSA input. Unlike partial flag
  // updates, an MSR does not depend on the prior flag tuple.
  if (op.op == Op::kReadFlags) return ScalarTransfer{{flags}, 1};
  if (op.op == Op::kWriteFlags && op.left < roles.size)
    return ScalarTransfer{{op.left}, 1};
  if (detail::UpdatesFlags(op.op)) {
    if (op.op == Op::kEvaluateFlags && op.field.width != 8 &&
        op.field.width != 16)
      return {};
    if (!detail::UsesFlagSource(op.op)) return ScalarTransfer{};
    if (op.left >= roles.size) return {};
    return ScalarTransfer{{op.left}, 1};
  }
  if (!ReadsFlags(op.op)) return ScalarTransfer::Describe(op, roles);
  if (!op.GeneralData() || op.left_view != RegisterView::kGeneral ||
      (op.bits != 32 && op.bits != 64) || op.condition >= 16 ||
      op.left >= roles.size ||
      (op.immediate ? !detail::ConditionalCompare(op.op)
                    : op.right >= roles.size))
    return {};
  return ScalarTransfer{{op.left, op.right}, op.immediate ? 1u : 2u};
}

// A value can lose precision but cannot regain it in this immutable view.
// Pending is distinct from an unknown input on a reachable path.
enum class Kind : unsigned char {
  kPending,
  kExact,
  kRelative,
  kAnchored,  // bits + aligned runtime PC of instruction index, only for entry reads
  kInput,
  kIndex,  // A transformed input usable as an index, never as a base.
  kFrame,
  kUnknown
};
struct Fact {
  std::uint64_t bits = 0;
  Kind kind = Kind::kPending;
  std::uint8_t known = 0xff;
  std::uint8_t origin = 0;  // Entry input. bits is a modular displacement.
  Id index = 0;  // One-based in the current projection. Zero means no term.
  bool InputExpression() const { return kind == Kind::kInput || kind == Kind::kIndex; }
  bool SameInput(const Fact& other, std::span<const artifact::AddressIndex> terms) const {
    if (origin != other.origin) return false;
    if (index == other.index) return true;
    return index && other.index && terms[index - 1] == terms[other.index - 1];
  }
  bool SymbolicAddress() const {
    return kind == Kind::kRelative || kind == Kind::kAnchored ||
           kind == Kind::kFrame || InputExpression();
  }
  // One unknown additive base per image, entry stack or aligned PC.
  // Input expressions have a separate, possibly scaled index.
  bool TranslationBase() const {
    return kind == Kind::kRelative || kind == Kind::kFrame || kind == Kind::kAnchored;
  }
  bool SameTranslation(const Fact& other) const {
    return kind == other.kind && (kind != Kind::kAnchored || index == other.index);
  }
  bool SamePayload(const Fact& other, std::span<const artifact::AddressIndex> terms) const {
    return kind == other.kind && bits == other.bits &&
           (kind != Kind::kAnchored || index == other.index) &&
           (!InputExpression() || SameInput(other, terms));
  }
  unsigned Bytes() const { return kind == Kind::kExact ? known : 0; }
  bool Merge(Fact input, bool flag_set, bool vector,
             std::span<const artifact::AddressIndex> terms) {
    if (vector && kind == Kind::kExact && input.kind == Kind::kExact) {
      const auto old = known;
      known &= input.known;
      for (auto changed = bits ^ input.bits; changed;) {
        const auto byte = std::countr_zero(changed) / 8;
        known &= ~(1u << byte);
        changed &= ~(std::uint64_t{255} << (byte * 8));
      }
      if (!known) kind = Kind::kUnknown;
      return known != old;
    }
    if (flag_set && kind == Kind::kExact && input.kind == Kind::kExact) {
      const auto old = bits;
      bits |= input.bits;
      return bits != old;
    }
    if (kind == Kind::kUnknown || input.kind == Kind::kPending) return false;
    if (kind == Kind::kPending)
      *this = input;
    else if (!SamePayload(input, terms))
      kind = Kind::kUnknown;
    else
      return false;
    return true;
  }
};

static_assert(sizeof(Fact) <= 16);

// A vector definition carries byte knowledge for one 64-bit half. Only
// complete scalar reads may leave the vector domain.
Fact TransferBits(const Operation& op, Fact source, Fact prior) {
  if (source.kind == Kind::kPending || prior.kind == Kind::kPending) return {};
  const bool lane_load = op.op == Op::kLoad;
  const unsigned width =
      lane_load ? op.memory.bits
                : (op.op == Op::kBitMove ? op.bits : op.element_bits);
  if (width != 8 && width != 16 && width != 32 && width != 64)
    return {0, Kind::kUnknown};
  const auto shift = (op.source_lane * width) % 64;
  const auto mask = UINT64_MAX >> (64 - width);
  const auto bytes = (1u << (width / 8)) - 1;
  auto value = (source.bits >> shift) & mask;
  unsigned known = (source.Bytes() >> (shift / 8)) & bytes;
  if (op.GeneralData()) {
    if (known != bytes) return {0, Kind::kUnknown};
    if (op.op == Op::kExtractLane && !op.unsigned_integer) {
      const auto sign = std::uint64_t{1} << (width - 1);
      value = (value ^ sign) - sign;
    }
    if (op.bits == 32) value &= UINT32_MAX;
    return {value, Kind::kExact};
  }
  if (op.op == Op::kInsertLane || lane_load) {
    const auto offset = (op.destination_lane * width) % 64;
    value = (prior.bits & ~(mask << offset)) | (value << offset);
    known =
        (prior.Bytes() & ~(bytes << (offset / 8))) | (known << (offset / 8));
  } else if (op.op == Op::kBroadcast && op.bits > width) {
    for (auto n = width; n < 64; n *= 2) {
      value |= value << n;
      known |= known << (n / 8);
    }
  } else {
    known |= 0xffu & ~bytes;
  }
  return {value, known ? Kind::kExact : Kind::kUnknown,
          static_cast<std::uint8_t>(known)};
}

// A byte crossing a rotation boundary needs both original bytes.
// Never infer equality from the shared unknown SSA sentinel.
Fact RotateBytes(Fact value, unsigned distance) {
  value.bits = std::rotr(value.bits, distance);
  auto mask = std::rotr(static_cast<std::uint8_t>(value.Bytes()), distance / 8);
  if (distance % 8) mask &= std::rotr(mask, 1);
  return {value.bits, mask ? Kind::kExact : Kind::kUnknown, mask};
}

// Only inspect bytes with a proof. Unknown positions may still carry
// bits from an earlier iteration of a phi and must not establish a mask.
unsigned EqualBytes(std::uint64_t a, std::uint64_t b, unsigned candidates) {
  const auto difference = a ^ b;
  unsigned equal = 0;
  while (candidates) {
    const auto byte = std::countr_zero(candidates);
    if (!((difference >> (byte * 8)) & 255)) equal |= 1u << byte;
    candidates &= candidates - 1;
  }
  return equal;
}

Fact VectorLogic(const Operation& op, Fact a, Fact b, Fact c) {
  if (a.kind == Kind::kPending || b.kind == Kind::kPending ||
      c.kind == Kind::kPending)
    return {};
  const auto left = a.Bytes(), right = b.Bytes(), mask = c.Bytes();
  auto known = left & right & mask;
  // A controlling byte can determine a result without the other input.
  const auto forced = [](Fact value, unsigned other, std::uint64_t pattern) {
    return EqualBytes(value.bits, pattern, value.Bytes() & ~other);
  };
  std::uint64_t bits;
  switch (op.op) {
    case Op::kAnd:
      known |= forced(a, right, 0) | forced(b, left, 0);
      bits = a.bits & b.bits;
      break;
    case Op::kAndNot:
      if (!op.immediate && op.left == op.right) return {0, Kind::kExact};
      known |= forced(a, right, 0) | forced(b, left, UINT64_MAX);
      bits = a.bits & ~b.bits;
      break;
    case Op::kOr:
      known |= forced(a, right, UINT64_MAX) | forced(b, left, UINT64_MAX);
      bits = a.bits | b.bits;
      break;
    case Op::kOrNot:
      if (op.left == op.right) return {UINT64_MAX, Kind::kExact};
      known |= forced(a, right, UINT64_MAX) | forced(b, left, 0);
      bits = a.bits | ~b.bits;
      break;
    case Op::kXorRotatedRightOperand:
      b = RotateBytes(b, op.distance);
      known = a.Bytes() & b.Bytes();
      bits = a.bits ^ b.bits;
      break;
    case Op::kRotateXorResult:
    case Op::kXor:
      if (op.left == op.right) return {0, Kind::kExact};
      bits = a.bits ^ b.bits;
      break;
    case Op::kXorThree:
      if (op.left == op.right) return c;
      if (op.left == op.extra) return b;
      if (op.right == op.extra) return a;
      bits = a.bits ^ b.bits ^ c.bits;
      break;
    case Op::kXorAndNot:
      if (op.right == op.extra) return a;
      known |= left & (forced(b, mask, 0) | forced(c, right, UINT64_MAX));
      bits = a.bits ^ (b.bits & ~c.bits);
      break;
    case Op::kBitSelect:
      if (op.left == op.right) return a;
      known |= left & forced(c, right, UINT64_MAX);
      known |= right & forced(c, left, 0);
      known |= EqualBytes(a.bits, b.bits, left & right & ~mask);
      bits = (a.bits & c.bits) | (b.bits & ~c.bits);
      break;
    default:
      return {0, Kind::kUnknown};
  }
  Fact result{bits, known ? Kind::kExact : Kind::kUnknown,
              static_cast<std::uint8_t>(known)};
  return op.op == Op::kRotateXorResult ? RotateBytes(result, op.distance)
                                       : result;
}

struct Definition {
  Fact fact;
  // The first use indexes the original ordered operand occurrences.
  Id first_use = absent;
  bool flag_set = false, vector = false;
  bool address_delta : 1 = false;
  bool upper : 1 = false;
  bool taken : 1 = false;
  bool reload : 1 = false;
  bool needs_preservation_check : 1 = false;
  bool inherited_after_resume : 1 = false;
  bool scalar_expression : 1 = false;
  // Only loaded data carries an element identity. The address update at
  // the same instruction is a different definition.
  std::optional<artifact::LoadPart> pointer_result;
  bool CarriesTargetProof() const {
    // A full direct-SP reload has exactly the stored value and SP as
    // inputs. Indirect bases need a separate address identity proof.
    return site == SIZE_MAX || scalar_expression || (reload && input_count == 2);
  }
  std::uint8_t input_count =
      0;  // Explicit operands only, excluding prior NZCV.
  // A physical site survives projection into the address plan without
  // retaining a pointer or resolving it by a second instruction scan.
  std::size_t site = SIZE_MAX;
};
struct Incoming {
  ir::EdgeId edge;
  Id next;
};
struct Phi {
  struct Pending {
    Id block;
    unsigned reg;
  };
  Id value;
  // During local binding the seal cursor separates completed rows from
  // pending lookups. Register propagation keeps pending active throughout.
  union {
    Pending pending;
    ir::PhiRow row;
  };
  Phi(Id block, unsigned reg, Id id) : value(id), pending{block, reg} {}
};
static_assert(std::is_trivially_copyable_v<Phi>);
struct Use {
  Id definition;
  Id consumer;
};
// A converged affine address proves the coordinates, not its evaluation
// site. Query the original sealed register operands only for such reads.
struct AddressOrigins {
  std::span<const Definition> values;
  std::span<const Use> uses;
  enum class Scope { kAbi, kSinceResponse };
  Scope scope = Scope::kAbi;

  auto size() const { return values.size(); }
  ir::PhiOrigin Origin(Id value) const {
    const auto& node = values[value];
    if (node.site != SIZE_MAX) return {value};
    if (scope == Scope::kSinceResponse && node.inherited_after_resume) return {};
    if (node.first_use == absent || node.vector || node.flag_set) return {};
    return {absent, value};
  }
  ir::PhiRow Row(Id value) const {
    // GPR operands are contiguous. Flag filters may add interleaved
    // uses but can never provide an indexed address.
    const auto first = values[value].first_use;
    auto end = first;
    while (end < uses.size() && uses[end].consumer == value) ++end;
    return {first, end - first};
  }
  ir::PhiOrigin Input(Id input) const { return Origin(uses[input].definition); }
};
using Purpose = RegisterFacts::Purpose;
struct Read {
  std::size_t instruction;
  Id value;
  Purpose purpose;
  std::uint8_t argument = 0;
  bool independent_candidate = false;
  bool inherited_after_resume = false;
};

// Borrow one sealed projection. Never mix local instruction numbers or
// seed exception entries from a normal return's register definitions.
struct RegisterProjection {
  std::span<const Point> graph;
  std::size_t leaders;
  std::uint32_t stack_indices;
  std::span<const std::size_t> calls;
  bool unwind_frame;
  bool track_bases;
  FrameEntry entry{};
  bool track_inputs = false;
  std::uint32_t link_modifiers = 0;
  std::uint32_t address_arguments = 0;
  FrameCallProofs frame_calls{};
  std::uint32_t environment_registers = 0;
  std::optional<std::uint8_t> stop_selector{};
  bool entry_targets = false;
  bool TrackExpressions() const { return track_inputs || address_arguments || environment_registers; }
};

// Describe the tested register separately from the operand used as a
// bound. A comparison of two distinct live registers has no fixed bound.
struct PredicateConstraint {
  unsigned variable;
  ir::IntegerConstraint edge;
};

PredicateConstraint ScalarPredicate(const Operation& op, const RegisterRoles& roles,
                                    bool taken) {
  const auto mask = UINT64_MAX >> (64 - op.bits);
  if (op.op == Op::kBitClear || op.op == Op::kBitSet) {
    if (op.value >= op.bits) return {roles.zero, {true, 0, 0, mask}};
    const auto bit = std::uint64_t{1} << op.value;
    const bool set = (op.op == Op::kBitSet) == taken;
    return {op.left, {true, bit, set ? bit : 0, bit}};
  }
  if (op.op == Op::kZero || op.op == Op::kNonzero) {
    const bool zero = (op.op == Op::kZero) == taken;
    return {op.left, {true, zero ? mask : 0, 0, mask}};
  }
  if (!op.immediate && op.left == op.right) {
    const bool equal = op.relation == IntegerRelation::kEqual ||
                       op.relation == IntegerRelation::kGreaterEqual;
    return {roles.zero, {equal == taken, 0, 0, 0}};
  }
  const bool left = op.immediate || op.right == roles.zero;
  if (!left && op.left != roles.zero)
    return {roles.zero, {true, 0, 0, mask}};
  return {left ? op.left : op.right,
          ir::IntegerConstraint::Compare(op.bits, op.unsigned_integer, op.relation,
                                         op.immediate ? op.value : 0, left, taken)};
}

// A proof about the current scalar projection, never a CFG rewrite. A
// register not represented by the return fact is an unconstrained input.
std::optional<bool> ScalarDecision(const Operation& op, const RegisterRoles& roles,
                                   unsigned result, ir::KnownBits value) {
  const auto inputs = PredicateInputs(op);
  if (!inputs.count) return {};
  using ir::KnownBits;
  const auto read = [&](unsigned reg) {
    if (reg == roles.zero) return KnownBits::Exact(0);
    return reg == result ? value : KnownBits{};
  };
  const auto left = read(op.left);
  if (op.op == Op::kCompareBranch) {
    if (!op.immediate && op.left == op.right)
      return ScalarPredicate(op, roles, true).edge.feasible;
    const auto right = op.immediate ? KnownBits::Exact(op.value) : read(op.right);
    return left.Compare(right, op.bits, op.unsigned_integer, op.relation);
  }
  if (op.op == Op::kZero || op.op == Op::kNonzero)
    return left.Compare(KnownBits::Exact(0), op.bits, true,
                        op.op == Op::kZero ? IntegerRelation::kEqual : IntegerRelation::kNotEqual);
  if (op.value >= op.bits || !left.Covers(std::uint64_t{1} << op.value)) return {};
  return ((left.value >> op.value) & 1) == (op.op == Op::kBitSet);
}

// Flags and SP can be read at the original execution point. Neither
// implicit input is available to a register-only function signature.
struct LocalTransfer : ScalarTransfer {
  bool reads_state;
};

// Observable operations publish old state before changing any register.
// A successful transfer can leave other general-register names available.
// Zero preservation is the conservative default for unmodelled effects.
struct EffectOperands {
  unsigned left = 32, right = 32, accumulator = 32;
  std::uint32_t preserved = 0;
  bool plain_memory = false;
  bool defines = false;
  // Unknown effects and possible faults observe every reaching write.
  // Preservation on the normal edge alone does not prove otherwise.
  bool observes_state = true;

  std::uint32_t Mask() const {
    std::uint32_t mask = 0;
    for (auto reg : {left, right, accumulator})
      if (reg < 32) mask |= std::uint32_t{1} << reg;
    return mask;
  }

  // Pair identities are per register version, even when one operand
  // supplies multiple roles in the same request. Observe before writeback.
  template<class Observe>
  void ObservePairInputs(const Operation& op, const ScalarBinding& binding, Observe observe) const {
    // A pair request is outside the single-memory helper contract, but
    // its base and both store operands still consume register versions.
    const bool pair = op.PlainFieldPair();
    if (!op.flags && !plain_memory && !pair) return;
    if (left < 32) observe(left, binding.left);
    if (right < 32 && right != left) observe(right, binding.right);
    if (((plain_memory && op.memory.Indexed()) || pair) && accumulator < 32 &&
        accumulator != left && accumulator != right)
      observe(accumulator, binding.accumulator);
  }

  template<class Read>
  void Bind(ScalarBinding& binding, Read read) const {
    if (left < 32) binding.left = read(left);
    if (right < 32) binding.right = read(right);
    if (accumulator < 32) binding.accumulator = read(accumulator);
  }
};

bool PairLoad(const Operation& op, const EffectOperands& effect) {
  // Each lane is a distinct register definition. A signed word pair
  // retains the raw memory width until a consumer requests its value.
  const bool supported = op.memory.sign ? op.memory.bits == 32 && op.bits == 64
                                        : op.memory.bits == op.bits;
  return op.op == Op::kLoad && op.memory.pair && effect.preserved &&
         op.PlainIntegerTransfer() && supported && op.dst != op.memory.second;
}

// A reading projection has physical calls but no trusted call summaries.
// The normal-edge register kill in BindJoins ends both lane identities.
// Keep the independently rendered environment adapter out of this view.
bool ReadingPairs(const ControlLayout* layout) {
  return layout && !layout->reading_calls.empty() && !layout->open_call_base;
}

EffectOperands FlagOperands(const Operation& op, const RegisterRoles& roles) {
  // Partial flag writes, stack operations and non-integer banks have
  // different operand contracts. Do not infer GPR effects from flags alone.
  if (op.dst >= roles.size || op.left_stack || op.right_stack || op.destination_stack ||
      !(op.op == Op::kAdd || op.op == Op::kSub || op.op == Op::kAnd ||
        op.op == Op::kAndNot || detail::UsesCarry(op.op) || detail::ConditionalCompare(op.op)))
    return {};
  const auto sources = Describe(op, roles);
  if (!sources) return {};
  EffectOperands result;
  result.preserved = UINT32_MAX;
  result.observes_state = false;
  result.defines = op.dst != roles.zero && !detail::ConditionalCompare(op.op);
  if (sources->count && sources->inputs[0] != roles.zero) result.left = sources->inputs[0];
  if (sources->count > 1 && sources->inputs[1] != roles.zero) result.right = sources->inputs[1];
  return result;
}

// Both planners visit sites monotonically. Consume the existing sparse
// address proofs in that order without allocating another site table.
template<bool Reverse = false>
class EffectOperandCursor {
 public:
  explicit EffectOperandCursor(const ControlLayout* layout) : layout_(layout) {
    if (layout) {
      slots_ = layout->frame.accesses;
      uses_ = layout->address_uses;
    }
  }

  EffectOperands At(std::size_t site, const Operation& op, const RegisterRoles& roles) {
    if (op.flags) return FlagOperands(op, roles);
    // A hint or barrier still observes the incoming state and may fault.
    // Its normal edge does not replace any general register definition.
    if (layout_ && layout_->reading_origins && op.PreservesRegisterFile())
      return {.preserved = UINT32_MAX};
    // A PC-derived address reads the pinned instruction position, not
    // machine registers or memory. Keep the symbolic anchor until rendering.
    if (layout_ && layout_->reading_origins && op.op == Op::kRelativeAddress &&
        op.symbolic_pc && op.bits == 64 && op.distance < 64 && op.dst < roles.size) {
      EffectOperands address;
      address.preserved = UINT32_MAX;
      address.defines = op.dst != roles.zero;
      address.observes_state = false;
      return address;
    }
    const auto& access = op.memory;
    // In a reading view the fixed vector bank is disjoint from the
    // general-register web. A fault still observes every prior write.
    // Never bind the vector data or the second lane as scalar inputs.
    if (layout_ && (layout_->reading_origins || !layout_->reading_calls.empty()) &&
        (op.data_view == RegisterView::kVectorFull || op.data_view == RegisterView::kVectorLow)) {
      EffectOperands vector;
      if (op.op == Op::kBroadcast || op.op == Op::kBitMove) {
        vector.preserved = UINT32_MAX;
        return vector;
      }
      if (!op.PlainVectorTransfer() && !(layout_->reading_origins && op.ReadingFieldAccess())) return {};
      vector.preserved = UINT32_MAX;
      if (access.stack) return vector;
      if (op.left >= roles.size || op.left == roles.zero) return {};
      if (access.Writeback()) vector.preserved &= ~(1u << op.left);
      if (!Find(slots_, site) && !layout_->NamedBase(op, Find(uses_, site))) {
        vector.right = op.left;
        vector.plain_memory = !access.Writeback();
        if (access.Indexed() && op.right < roles.size && op.right != roles.zero)
          vector.accumulator = op.right;
      }
      return vector;
    }
    if ((op.op != Op::kLoad && op.op != Op::kStore) || !op.GeneralData() ||
        (op.bits != 32 && op.bits != 64) || access.bits > op.bits ||
        (access.bits != 8 && access.bits != 16 && access.bits != 32 && access.bits != 64) ||
        access.register_post_index || access.Authenticated() || access.exclusive ||
        access.order != MemoryOrder::kPlain || op.dst >= roles.size)
      return {};
    EffectOperands result;
    auto physical = [&](unsigned reg) { return reg < roles.size && reg != roles.zero; };
    if (access.pair) {
      if (access.second >= roles.size) return result;
      const bool store = op.op == Op::kStore;
      if (store && access.bits != op.bits) return result;
      if (store && access.mode == AddressMode::kOffset)
        result.preserved = UINT32_MAX;
      if (!op.PlainIntegerTransfer() || (access.bits != 32 && access.bits != 64) ||
          (access.mode != AddressMode::kOffset && !access.Writeback())) return result;
      // A fault sees all prior definitions. Only the normal edge loses
      // the old load destinations and a written-back general base. SP
      // belongs to the frame analysis, not the general register set.
      result.preserved = UINT32_MAX;
      if (access.Writeback() && !access.stack) {
        if (!physical(op.left) || op.left == op.dst || op.left == access.second) return {};
        result.preserved &= ~(std::uint32_t{1} << op.left);
      }
      if (!store) {
        for (auto reg : {op.dst, unsigned(access.second)})
          if (physical(reg)) result.preserved &= ~(std::uint32_t{1} << reg);
      } else if (!access.stack) {
        // Immediate pairs use the index slot for the second datum.
        if (physical(op.dst)) result.left = op.dst;
        if (physical(access.second)) result.accumulator = access.second;
      }
      // Keep pair requests out of the single-scalar helper projection.
      if (!access.stack && physical(op.left) && !Find(slots_, site) &&
          !(layout_ && layout_->NamedBase(op, Find(uses_, site))))
        result.right = op.left;
      return result;
    }
    result.preserved = UINT32_MAX;
    result.plain_memory = !access.Writeback();
    if (access.Writeback() && !access.stack) {
      // The base is read before the transfer and replaced on success.
      // Updated address names belong to the existing address projection.
      if (!physical(op.left) || op.left == op.dst) return {};
      result.preserved &= ~(std::uint32_t{1} << op.left);
    }
    if (physical(op.dst) && !access.discard_result) {
      if (op.op == Op::kLoad) result.defines = true;
      else result.left = op.dst;
    }
    if ((!access.Writeback() && access.mode != AddressMode::kOffset &&
         access.mode != AddressMode::kRegisterOffset) || Find(slots_, site))
      return result;
    const auto* use = Find(uses_, site);
    const bool named = layout_ && layout_->NamedBase(op, use);
    if (!named && !access.stack && physical(op.left)) result.right = op.left;
    if (access.Indexed() && physical(op.right) &&
        !(named && use && (use->folded_offset || layout_->NamedIndex(use))))
      result.accumulator = op.right;
    return result;
  }

 private:
  template<class T>
  static const T* Find(std::span<const T>& entries, std::size_t site) {
    if constexpr (Reverse) {
      while (!entries.empty() && entries.back().site > site)
        entries = entries.first(entries.size() - 1);
      return !entries.empty() && entries.back().site == site ? &entries.back() : nullptr;
    } else {
      while (!entries.empty() && entries.front().site < site) entries = entries.subspan(1);
      return !entries.empty() && entries.front().site == site ? &entries.front() : nullptr;
    }
  }

  const ControlLayout* layout_;
  std::span<const FrameAccess> slots_;
  std::span<const AddressUse> uses_;
};

std::optional<LocalTransfer> LocalInputs(const Operation& op,
                                         const RegisterRoles& roles) {
  if (op.dst >= roles.size || op.dst == roles.zero ||
      ProjectEffects(op).Observable())
    return {};
  if (op.DerivesFrameAddress() && !op.flags && !op.AdjustsStack() &&
      !op.StackRegisterOffset() && op.GeneralData())
    return LocalTransfer{ScalarTransfer{}, true};
  const bool reads_flags = detail::Selects(op.op) || detail::UsesCarry(op.op);
  const auto inputs = reads_flags ? Describe(op, roles) : ScalarTransfer::Describe(op, roles);
  if (!inputs) return {};
  return LocalTransfer{*inputs, reads_flags};
}

// PlanScalarJoins validates all logical register numbers before publishing
// a row. A local constant has zero inputs and must not become a barrier.
// The state-read flag is consumed by the planner, never by SSA binding.
struct LocalRow {
  // The two projections are exclusive. Keep the normal-edge kill mask
  // beside the physical operands, without a second per-site table.
  static constexpr unsigned effect = 7;
  static_assert(ScalarTransfer::max_inputs == 3);
  std::array<std::uint8_t, ScalarTransfer::max_inputs> inputs{32, 32, 32};
  std::uint8_t count : 3 = effect;
  bool plain_memory : 1 = false;
  bool defines : 1 = false;
  bool observes_state : 1 = true;
  // Membership in this walk's physical reading projection, not a claim
  // about the callee or the value of any argument register.
  bool reading_call : 1 = false;
  std::uint32_t preserved = 0;
  explicit operator bool() const { return count != effect; }

  void SetEffect(const EffectOperands& operands) {
    inputs = {static_cast<std::uint8_t>(operands.left),
              static_cast<std::uint8_t>(operands.right),
              static_cast<std::uint8_t>(operands.accumulator)};
    preserved = operands.preserved;
    plain_memory = operands.plain_memory;
    defines = operands.defines;
    observes_state = operands.observes_state;
  }
  EffectOperands Effect() const {
    return {inputs[0], inputs[1], inputs[2], preserved, plain_memory, defines, observes_state};
  }
};

// Both binding paths have already validated LocalInputs. Use the transfer's
// logical sources, including implicit old destinations and zero-shift extracts.
template <class Read>
void BindInputs(ScalarBinding& binding, const auto& inputs, Read read) {
  if (inputs.count) binding.left = read(inputs.inputs[0]);
  if (inputs.count > 1) binding.right = read(inputs.inputs[1]);
  if (inputs.count > 2) binding.accumulator = read(inputs.inputs[2]);
}

using detail::IndependentOfOperand;

// For the supported operations only the first two logical inputs can
// carry an interpretation. Replays replace the provisional demand on this
// exact instruction, never on the local name assigned to its definition.
void RecordIntegerOperands(ScalarPlan& plan, std::size_t size, std::size_t site,
                           const Operation& op, const RegisterRoles& roles, std::uint64_t output) {
  const bool shifted = ScalarTransfer::ArithmeticRightOperand(op);
  const bool right = shifted || op.op == Op::kAdd || op.op == Op::kSub;
  const auto use = ScalarTransfer::IntegerUsesFor(op, right ? 1 : 0);
  if (use.Empty()) return;
  if (op.op == Op::kUnsignedMultiplyHigh || op.op == Op::kSignedMultiplyHigh)
    plan.has_high_product = true;
  if (plan.integer_operands.empty()) plan.integer_operands.resize(size);
  auto& operands = plan.integer_operands[site];
  if (op.op == Op::kSignedField || right) {
    // Only the replicated sign bits distinguish this operation from
    // zero extension. Replace provisional evidence on every replay.
    const auto end = shifted ? op.bits - op.distance
                   : right ? op.distance + op.right_extension.width
                           : op.field.destination + op.field.width;
    const auto result_mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    const auto demanded = output & result_mask;
    // A mask of just the sign and its replicas is not evidence that
    // the shifted magnitude participates in a signed calculation.
    const bool magnitude = !(shifted || op.ArithmeticRightImmediate()) ||
                           (demanded & ((std::uint64_t{1} << (end - 1)) - 1));
    operands[right ? 1 : 0] = magnitude && (demanded >> end) ? use : ir::IntegerUses{};
    return;
  }
  if (op.op == Op::kCompareBranch) {
    if (!ScalarPredicate(op, roles, true).edge.demand) return;
    operands[0] = use;
    if (!op.immediate) operands[1] = ScalarTransfer::IntegerUsesFor(op, 1);
  } else {
    for (unsigned j = 0; j < (op.immediate ? 1u : 2u); ++j) {
      const auto interpretation = j ? ScalarTransfer::IntegerUsesFor(op, j) : use;
      operands[j] = ScalarTransfer::RequiredBits(op, j, output) ? interpretation : ir::IntegerUses{};
    }
  }
}

ScalarBinding::IntegerRole IntegerResultRole(const Operation& operation) {
  using Role = ScalarBinding::IntegerRole;
  switch (operation.op) {
    case Op::kSignedField:
      return operation.ArithmeticRightImmediate() && operation.field.width == 1
                 ? Role::kSignMask : Role::kUnknown;
    case Op::kSignedMultiplyHigh: return Role::kSignedHighProduct;
    case Op::kUnsignedMultiplyHigh: return Role::kUnsignedHighProduct;
    case Op::kSDiv: return Role::kSignedQuotient;
    case Op::kUDiv: return Role::kUnsignedQuotient;
    default: return Role::kUnknown;
  }
}

// A logical immediate can fix just the bits consumed by a later shift
// or branch. Both scalar projections must retain that partial seed.
bool SeedsIntegerFacts(const Operation& op) {
  return op.op == Op::kConstant || ScalarTransfer::CancelsInputs(op) ||
         (op.immediate && (op.op == Op::kAnd || op.op == Op::kOr));
}

// Shared by the register SSA solver and the scalar return projection.
// The caller supplies logical operands before extension and shifting.
ir::KnownBits PartialResult(const Operation& op, ir::KnownBits left, ir::KnownBits right) {
  using ir::KnownBits;
  const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
  // Only for maps where each output bit is constant or selects a single
  // input bit. The two images disagree exactly at the unknown positions.
  const auto routed = [](std::uint64_t low, std::uint64_t high) {
    return KnownBits{~(low ^ high), low & high};
  };
  switch (op.op) {
    case Op::kAdd:
    case Op::kSub:
    case Op::kAnd:
    case Op::kAndNot:
    case Op::kOr:
    case Op::kOrNot:
    case Op::kXor:
    case Op::kXorNot: {
      auto rhs = routed(ScalarTransfer::RightOperand(op, right.value),
                        ScalarTransfer::RightOperand(op, right.value | ~right.known));
      if (op.op == Op::kAdd) return left.Add(rhs).And(KnownBits::Exact(mask));
      if (op.op == Op::kSub) {
        const auto lhs = routed(ScalarTransfer::LeftOperand(op, left.value),
                                ScalarTransfer::LeftOperand(op, left.value | ~left.known));
        return lhs.Subtract(rhs).And(KnownBits::Exact(mask));
      }
      if (op.op == Op::kAndNot || op.op == Op::kOrNot || op.op == Op::kXorNot)
        rhs = rhs.Invert();
      const auto bits = op.op == Op::kAnd || op.op == Op::kAndNot ? left.And(rhs)
                      : op.op == Op::kOr || op.op == Op::kOrNot ? left.Or(rhs)
                                                                : left.Xor(rhs);
      return bits.And(KnownBits::Exact(mask));
    }
    case Op::kLsl:
    case Op::kLsr:
    case Op::kAsr:
    case Op::kRor:
      if (!op.immediate && (op.right_extension.width || op.distance)) break;
      return left.MaskedShift(op.bits, op.immediate ? KnownBits::Exact(op.value) : right,
                              [&](std::uint64_t data, unsigned distance) -> std::uint64_t {
        if (op.bits == 32)
          return ScalarTransfer::WordOperation<std::uint32_t>(op, static_cast<std::uint32_t>(data), distance);
        return ScalarTransfer::WordOperation<std::uint64_t>(op, data, distance);
      });
    case Op::kRev:
    case Op::kReverse16:
    case Op::kReverse32:
    case Op::kRbit:
    case Op::kInsert:
    case Op::kUnsignedField:
    case Op::kSignedField:
    case Op::kMergeField:
    case Op::kExtractPair:
      return routed(ScalarTransfer::Evaluate(op, left.value, right.value),
                    ScalarTransfer::Evaluate(op, left.value | ~left.known,
                                             right.value | ~right.known));
    default:
      break;
  }
  return {~mask, 0};
}

// A partial integer is not itself an address, vector or flag fact.
// Only the solver keeps masks, allocated lazily on the first partial fact.
struct Contribution {
  Fact fact;
  std::uint64_t mask = 0;

  ir::KnownBits Integer() const {
    if (fact.kind == Kind::kExact) return ir::KnownBits::Exact(fact.bits);
    return {mask, fact.bits & mask};
  }
};

Fact ArithmeticFlags(const Operation& op, Fact left, Fact right, bool yes, bool no,
                     std::optional<std::uint64_t> difference) {
  if (left.kind == Kind::kPending || right.kind == Kind::kPending) return {};
  const auto flags = detail::ArithmeticFlagSet(op,
      left.kind == Kind::kExact ? std::optional{left.bits} : std::nullopt,
      right.kind == Kind::kExact ? std::optional{right.bits} : std::nullopt, yes, no, difference);
  return flags ? Fact{*flags, Kind::kExact} : Fact{0, Kind::kUnknown};
}

// Only a computation projection can publish a multi-register call interface.
// State leaves still use sealed Phi identities, without bit-demand storage.
enum class JoinMode { kBindings, kComputation, kStateLeaf, kStateRegions };
// A single address parameter can describe several ordered reads. Track the
// distinct versions supplied to the scalar suffix, never the memory contents.
struct MemoryLeaf {
  std::uint32_t reads = 0;
  bool store = false;

  explicit operator bool() const { return reads || store; }
  unsigned ReadCount() const { return std::popcount(reads); }
};

// Both the linear binder and the CFG solver consume this same entry proof.
// A second load can observe every preceding write on its fault edge. Admit
// only a contiguous, single-entry prefix with an unchanged address origin.
MemoryLeaf EntryReads(std::span<const Point> graph, const RegisterRoles& roles,
                      const ControlLayout* layout) {
  if (graph.empty() || !graph.front().operation || graph.front().operation->op != Op::kLoad)
    return {};
  const auto base = graph.front().operation->left;
  if (base >= roles.size) return {};
  const bool multiple = graph.size() > 1 && graph[1].operation && graph[1].operation->op == Op::kLoad;
  MemoryLeaf result;
  EffectOperandCursor<> cursor(layout);
  for (std::size_t i = 0; i < graph.size(); ++i) {
    const auto& point = graph[i];
    if (!point.operation || point.operation->op != Op::kLoad) break;
    const auto& op = *point.operation;
    const auto memory = cursor.At(i, op, roles);
    if (!memory.plain_memory || !memory.defines || point.leader) return {};
    if (multiple) {
      if (!layout || op.left != base || op.memory.stack || op.memory.Indexed() ||
          op.memory.mode != AddressMode::kOffset || (result.reads & (1u << base))) return {};
      const auto uses = layout->address_uses;
      const auto* use = i < uses.size() ? &uses[i] : nullptr;
      if (!layout->NamedBase(op, use) ||
          (use && (use->site != i || use->input != base || use->displacement || use->index.width)))
        return {};
    }
    const auto bit = std::uint32_t{1} << op.dst;
    if (result.reads & bit) return {};
    result.reads |= bit;
  }
  return result;
}

// Slice all requested reads together once local edges are sealed. A call
// reads its target before killing the outgoing register file.
class RegisterValues {
 public:
  RegisterValues(RegisterProjection flow, const RegisterRoles& roles,
                 std::optional<CallDomain> calls)
      : flow_(flow), roles_(roles), calls_(calls), dependent_stores_(&memory_) {}

  void SelectVectorDefinitions(const ControlLayout& layout, RegisterView view,
                               ReadingOrigins::VectorObservations& values);

  std::vector<ScalarBinding> BindJoins(std::span<const LocalRow> locals, std::uint32_t candidates,
                                       std::span<const ScalarCall> tails,
                                       ScalarConvention convention, ScalarPlan& projection,
                                       JoinMode mode, std::span<const ScalarCall> ordinary,
                                       std::span<const StateCall> state_calls,
                                       const ControlLayout* layout, MemoryLeaf transfer,
                                       std::uint32_t observations, std::uint32_t loop_seeds, std::uint32_t scalar_seeds,
                                       std::uint32_t join_candidates, bool observe_words,
                                       bool memory_loop_leaf);

  bool NarrowSource(const Operation& op) const {
    if (op.op != Op::kLoad || !op.PlainFieldTransfer() || op.memory.discard_result ||
        op.memory.bits >= 64 || (op.bits != 32 && op.bits != 64) ||
        op.dst >= roles_.size || op.dst == roles_.zero || op.left >= roles_.size ||
        op.left == roles_.zero || op.memory.register_post_index) return false;
    return op.memory.mode == AddressMode::kOffset || OffsetElement(op) ||
           (op.memory.Writeback() && op.left != op.dst);
  }

  bool NarrowSource(const Definition& node) const {
    return node.site != SIZE_MAX && !node.address_delta && !node.vector && !node.flag_set &&
           !node.reload && NarrowSource(*flow_.graph[node.site].operation);
  }

  // Distinguish ordered computation from identity-preserving alternatives.
  // The condition flags of a select are not a third possible address.
  struct ChoiceInputs {
    using Binary = artifact::TargetSources::Binary;
    const RegisterProjection& flow;
    const AddressOrigins& origins;
    std::span<unsigned char> demanded;
    enum class Query { kTarget, kFrame } query = Query::kTarget;
    std::size_t Size() const { return origins.size(); }
    bool Includes(Id id) const { return demanded[id]; }
    std::optional<Binary::Kind> Computation(Id id) const {
      const auto& node = origins.values[id];
      if (node.site == SIZE_MAX || node.reload || node.address_delta)
        return {};
      const auto& op = *flow.graph[node.site].operation;
      if ((op.bits != 32 && op.bits != 64) || op.distance >= op.bits) return {};
      // ScalarTransfer supplies the accumulator last, omitting only zero.
      if (!op.immediate && (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub) &&
          (node.input_count == 2 || node.input_count == 3))
        return Binary::Kind::kMultiply;
      if (node.input_count != (op.immediate ? 1 : 2)) return {};
      switch (op.op) {
        case Op::kAdd: return Binary::Kind::kAdd;
        case Op::kSub: return Binary::Kind::kSubtract;
        case Op::kAnd: return Binary::Kind::kAnd;
        case Op::kOr: return Binary::Kind::kOr;
        case Op::kXor: return Binary::Kind::kXor;
        default: return {};
      }
    }
    Id First(Id id) const {
      const auto& node = origins.values[id];
      if (node.fact.kind != Kind::kUnknown || node.pointer_result || node.vector ||
          node.flag_set || node.first_use == absent) return absent;
      if (node.site == SIZE_MAX) return node.first_use;
      const auto& op = *flow.graph[node.site].operation;
      if (op.op == Op::kSelect && op.bits == 64 && node.input_count == 2) return node.first_use;
      if (query == Query::kFrame)
        return node.address_delta || (node.input_count == 1 && ImmediateAddressStep(op))
            ? node.first_use : absent;
      return Computation(id) ? node.first_use : absent;
    }
    Id Next(Id id, Id edge) const {
      const auto& node = origins.values[id];
      if (node.site != SIZE_MAX)
        return edge - node.first_use + 1 < node.input_count ? edge + 1 : absent;
      return edge + 1 < origins.uses.size() && origins.uses[edge + 1].consumer == id
          ? edge + 1 : absent;
    }
    Id Target(Id, Id edge) const { return origins.uses[edge].definition; }
    void Include(Id root, std::pmr::vector<Id>& work) const {
      const auto add = [&](Id id) {
        if (demanded[id]) return;
        demanded[id] = 1;
        work.push_back(id);
      };
      work.clear();
      add(root);
      for (std::size_t i = 0; i < work.size(); ++i) {
        const auto id = work[i];
        for (auto e = First(id); e != absent; e = Next(id, e)) add(Target(id, e));
      }
    }
  };

  struct FrameBounds {
    std::int64_t low = INT64_MAX, high = INT64_MIN;
    bool complete = true, solved = false;
    std::int64_t inner_low = INT64_MAX, inner_high = INT64_MIN;
    // Translation rotates residues. They identify exact offsets only when
    // the entire closed range fits in one period.
    std::uint64_t residues = 0;

    void Include(std::int64_t offset) {
      residues |= std::uint64_t{1} << (offset & 63);
      // Retain the two smallest and two largest distinct values. When
      // an extreme moves, its old value becomes an interior candidate.
      if (low < high && offset != low && offset != high) {
        const auto interior = std::clamp(offset, low, high);
        inner_low = std::min(inner_low, interior);
        inner_high = std::max(inner_high, interior);
      }
      low = std::min(low, offset);
      high = std::max(high, offset);
    }

    void Publish(const Read& read, RegisterFacts& result) const {
      if (low > high) return;
      using Extent = RegisterFacts::FrameExtent;
      const auto span = static_cast<std::uint64_t>(high) - static_cast<std::uint64_t>(low);
      auto extent = !complete || !span ? Extent::kContinuous :
                    inner_low > inner_high ? Extent::kEndpoints : Extent::kWithInterior;
      if (complete && inner_low < inner_high && span < 64)
        extent = Extent::kMask;
      result.reads.push_back({.instruction = read.instruction, .value = static_cast<std::uint64_t>(low),
                              .purpose = complete ? Purpose::kFrameMinimum : Purpose::kPossibleFrameMinimum,
                              .argument = read.argument, .frame_extent = extent});
      result.reads.push_back({read.instruction, static_cast<std::uint64_t>(high),
                              complete ? Purpose::kFrameMaximum : Purpose::kPossibleFrameMaximum,
                              read.argument});
      if (extent == Extent::kMask) {
        result.reads.push_back({read.instruction, std::rotr(residues, static_cast<int>(low & 63)),
                                Purpose::kFrameOffsetMask, read.argument});
      } else if (extent == Extent::kWithInterior) {
        result.reads.push_back({read.instruction, static_cast<std::uint64_t>(inner_low),
                                Purpose::kFrameInteriorMinimum, read.argument});
        result.reads.push_back({read.instruction, static_cast<std::uint64_t>(inner_high),
                                Purpose::kFrameInteriorMaximum, read.argument});
      }
    }
  };

  // Solve a shared suffix once for all call operands in this sealed projection.
  // Only identity cycles can use their external inputs as a closed envelope.
  void SolveFrameBounds(const AddressOrigins& origins, std::pmr::vector<FrameBounds>& bounds) {
    bounds.resize(values_.size());
    std::pmr::vector<unsigned char> demanded(values_.size(), 0, &memory_);
    const ChoiceInputs view{flow_, origins, demanded, ChoiceInputs::Query::kFrame};
    std::pmr::vector<Id> work(&memory_);
    for (const auto& read : reads_)
      if (read.purpose == Purpose::kForwardedAddress && values_[read.value].fact.kind == Kind::kUnknown)
        view.Include(read.value, work);
    graph::VisitDenseComponents(view, memory_, [&](std::span<const Id> members, bool cyclic) {
      FrameBounds range;
      bool translated_cycle = false;
      for (auto id : members) {
        const auto& node = values_[id];
        const auto first = view.First(id);
        if (first == absent) {
          if (node.fact.kind == Kind::kFrame)
            range.Include(std::bit_cast<std::int64_t>(node.fact.bits));
          else
            range.complete = false;
          continue;
        }
        // A stack update may expose a possible frame input, but is not
        // an ordinary scalar translation. Never close a proof through it.
        if (node.address_delta) range.complete = false;
        std::int64_t delta = 0;
        if (node.site != SIZE_MAX && !node.address_delta && node.input_count == 1) {
          const auto& op = *flow_.graph[node.site].operation;
          delta = std::bit_cast<std::int64_t>(ScalarTransfer::Evaluate(op, 0, 0));
          translated_cycle |= cyclic && delta != 0;
        }
        for (auto edge = first; edge != absent; edge = view.Next(id, edge)) {
          const auto& input = bounds[view.Target(id, edge)];
          if (!input.solved) continue;  // Internal edge of this component.
          range.complete &= input.complete;
          if (input.low > input.high) continue;
          const auto low = ir::MemoryRange::Shift(input.low, delta);
          const auto high = ir::MemoryRange::Shift(input.high, delta);
          if (!low || !high) {
            range = {INT64_MIN, INT64_MAX, false};
            continue;
          }
          range.Include(*low);
          range.Include(*high);
          range.residues |= std::rotl(input.residues, static_cast<int>(delta & 63));
          // Ordered translation of both extremes proves the interior
          // cannot overflow. Interior points stay interior in a union.
          if (input.inner_low <= input.inner_high) {
            range.Include(input.inner_low + delta);
            range.Include(input.inner_high + delta);
          }
        }
      }
      if (range.low > range.high) range.complete = false;
      else if (translated_cycle) range = {INT64_MIN, INT64_MAX, false};
      range.solved = true;
      for (auto id : members) bounds[id] = range;
    });
  }

  artifact::EntryAddress EntryAddressOf(Fact fact) const {
    return {fact.origin, std::bit_cast<std::int64_t>(fact.bits), Term(fact.index)};
  }

  void ProjectTargetSources(const AddressOrigins& origins, RegisterFacts& result) {
    std::pmr::vector<unsigned char> demanded(values_.size(), 0, &memory_);
    const ChoiceInputs view{flow_, origins, demanded};
    std::pmr::vector<Id> work(&memory_);
    const auto is_source = [](const auto& read) {
      return read.purpose == Purpose::kTargetSource || read.purpose == Purpose::kTableBaseSource;
    };
    for (const auto& read : result.reads)
      if (is_source(read)) view.Include(static_cast<Id>(read.value), work);
    // Components close in dependency order. A back edge is neutral, a
    // closed unknown input poisons the whole choice, and a cycle lacking
    // any concrete source cannot justify itself.
    struct Resolution { Id source = absent; bool closed = false; };
    std::pmr::vector<Resolution> resolved(values_.size(), &memory_);
    auto& nodes = result.target_sources;
    graph::VisitDenseComponents(view, memory_, [&](std::span<const Id> members) {
      const auto first = members.front();
      const auto& node = values_[first];
      const auto& fact = node.fact;
      const auto publish = [&](Id source) {
        for (auto id : members) resolved[id] = {source, true};
      };
      const auto next_id = [&] {
        if (nodes.size() >= absent) throw std::length_error("target source overflow");
        return static_cast<Id>(nodes.size());
      };
      auto next = next_id();
      if (view.First(first) == absent) {
        if (node.pointer_result) {
          nodes.emplace_back(RegisterFacts::SourceLoad{node.site, *node.pointer_result});
        } else if (NarrowSource(node)) {
          nodes.emplace_back(RegisterFacts::SourceLoad{node.site, artifact::LoadPart::kSingle});
        } else if (fact.kind == Kind::kExact || fact.kind == Kind::kAnchored) {
          artifact::TargetLoad::TableBase base{fact.bits};
          if (fact.kind == Kind::kAnchored) {
            const auto& anchor = flow_.graph[fact.index];
            base.pc_offset = anchor.Word(fact.index) * 4;
            base.alignment_shift = anchor.operation->distance;
          }
          nodes.emplace_back(base);
        } else if (fact.kind == Kind::kInput && fact.origin < roles_.size) {
          if (fact.bits || fact.index) nodes.emplace_back(EntryAddressOf(fact));
          else nodes.emplace_back(artifact::TargetSources::Input{fact.origin});
        } else if (fact.kind == Kind::kIndex) {
          // A standalone scaled input has no base register. Keep the
          // extension on the factor, before modular multiplication.
          const auto term = Term(fact.index);
          if (!term.width || !term.coefficient || term.input >= roles_.size) return publish(absent);
          using Binary = ChoiceInputs::Binary;
          const auto append = [&](auto source) {
            const auto id = next_id();
            nodes.emplace_back(source);
            return id;
          };
          next = append(artifact::TargetSources::Input{term.input});
          Binary::Extension extension{};
          if (term.width < 64) extension = {term.width, term.sign};
          if (term.Stride() != 1) {
            const auto scale = append(artifact::TargetLoad::TableBase{term.Stride()});
            next = append(Binary{Binary::Kind::kMultiply, next, scale, 64, extension, {}});
            extension = {};
          }
          if (fact.bits || term.Subtract() || extension.width) {
            const auto offset = append(artifact::TargetLoad::TableBase{fact.bits});
            next = append(Binary{term.Subtract() ? Binary::Kind::kSubtract : Binary::Kind::kAdd,
                                 offset, next, 64, {}, extension});
          }
        } else return publish(absent);
      } else if (const auto kind = view.Computation(first)) {
        const auto left = resolved[view.Target(first, node.first_use)].source;
        if (members.size() != 1 || left == absent) return publish(absent);
        const auto& op = *flow_.graph[node.site].operation;
        Id right = next;
        if (op.immediate) {
          nodes.emplace_back(artifact::TargetLoad::TableBase{ScalarTransfer::RightOperand(op, 0)});
          next = next_id();
        } else {
          right = resolved[view.Target(first, node.first_use + 1)].source;
          if (right == absent) return publish(absent);
        }
        Id accumulator = absent;
        if (node.input_count == 3) {
          accumulator = resolved[view.Target(first, node.first_use + 2)].source;
          if (accumulator == absent) return publish(absent);
        }
        const auto extension = [&](Extension ext) -> ChoiceInputs::Binary::Extension {
          return ext.width && ext.width < op.bits
              ? ChoiceInputs::Binary::Extension{ext.width, ext.sign}
              : ChoiceInputs::Binary::Extension{};
        };
        // RightOperand already incorporates the immediate. Register
        // extension is followed by left scaling, never a signed shift.
        nodes.emplace_back(ChoiceInputs::Binary{*kind, left, right, op.bits,
            extension(op.left_extension), extension(op.right_extension),
            op.right_extension.width ? Shift::kLeft : op.shift, op.immediate ? 0u : op.distance});
        // Both stages wrap at the destination width. Only the factors
        // are extended. A subtract with no accumulator negates the product.
        if (accumulator != absent || op.op == Op::kMultiplySub) {
          const auto product = next;
          if (accumulator == absent) {
            accumulator = next_id();
            nodes.emplace_back(artifact::TargetLoad::TableBase{0});
          }
          next = next_id();
          using Kind = ChoiceInputs::Binary::Kind;
          nodes.emplace_back(ChoiceInputs::Binary{
              op.op == Op::kMultiplySub ? Kind::kSubtract : Kind::kAdd,
              accumulator, product, op.bits, {}, {}});
        }
      } else {
        work.clear();
        for (auto id : members) {
          // A recurrence that changes the value is not an identity cycle.
          if (view.Computation(id)) return publish(absent);
          for (auto e = view.First(id); e != absent; e = view.Next(id, e)) {
            const auto input = resolved[view.Target(id, e)];
            if (!input.closed) continue;
            if (input.source == absent) return publish(absent);
            work.push_back(input.source);
          }
        }
        if (work.empty()) return publish(absent);
        std::ranges::sort(work);
        const auto end = std::ranges::unique(work).begin();
        if (end == work.begin() + 1) return publish(work.front());
        nodes.emplace_back(artifact::TargetSources::Merge{{work.begin(), end}});
      }
      publish(next);
    });
    for (auto& read : result.reads)
      if (is_source(read)) read.value = resolved[read.value].source;
    std::erase_if(result.reads, [&](const auto& read) {
      return is_source(read) && read.value == absent;
    });
  }

  RegisterFacts Run() {
    if (!SelectRegisters() || tracked_.Empty()) return {};
    Initialize();
    Define({0, Kind::kUnknown});
    Define({0, Kind::kExact});
    // Both offsets refer to the original function entry SP. At a landing
    // this is not the current SP. Never seed normal-return temporaries.
    if (tracked_.Has(stack_pointer))
      entry_stack_ = Define(
          {static_cast<std::uint64_t>(flow_.entry.stack_offset), Kind::kFrame});
    if (flow_.entry.frame_origin && tracked_.Has(roles_.frame))
      entry_frame_ = Define({*flow_.entry.frame_origin, Kind::kFrame});
    // Outgoing values can retain their SSA identity across a call. Keep
    // the last boundary per block, without inventing new SSA definitions.
    std::pmr::vector<std::size_t> resumed(&memory_);
    std::pmr::vector<Id> pending(&memory_);
    Lift([&](Id block, std::size_t i, const Operation& op) {
      LiftOperation(block, i, op, resumed.empty() ? 0 : resumed[block], pending);
      if (calls_ && (op.op == Op::kCall || op.EnvironmentTransfer())) {
        if (resumed.empty()) resumed.resize(flow_.leaders);
        resumed[block] = values_.size();
      }
    });
    Seal([&](Id block, unsigned reg, Id consumer) {
      const auto source = ReadValue(block, reg);
      if (!resumed.empty() && reg < roles_.size && InheritedAfterResume(source, resumed[block]))
        values_[consumer].inherited_after_resume = true;
      if (!resumed.empty() && reg < roles_.size && !values_[consumer].needs_preservation_check &&
          !IndependentInput(source, resumed[block])) {
        values_[consumer].needs_preservation_check = true;
        pending.push_back(consumer);
      }
      return source;
    });
    const auto register_count = values_.size();
    const auto register_uses = uses_.size();
    const auto aliases = ResolveAliases();
    SealSpills(aliases, &pending);
    std::pmr::vector<std::uint64_t> masks(&memory_);
    Solve(masks, std::move(pending));
    RegisterFacts result;
    const auto forward = [&](const Read& read, const Fact& fact) {
      if (fact.kind != Kind::kInput || fact.bits || fact.index || fact.origin >= roles_.size)
        return false;
      result.reads.push_back({read.instruction, fact.origin, Purpose::kCallbackInput, read.argument});
      return true;
    };
    if (calls_ && calls_->conditional_forwarding) {
      // Keep this projection isolated even from other diagnostic address facts.
      for (const auto& read : reads_) {
        if (read.purpose == Purpose::kCodeArgument) forward(read, values_[read.value].fact);
        if (read.purpose == Purpose::kCallTarget) {
          const auto& fact = values_[read.value].fact;
          if (fact.kind == Kind::kInput && !fact.bits && !fact.index && fact.origin < roles_.size)
            result.reads.push_back({read.instruction, fact.origin, ignored_field_store_ ?
                Purpose::kIsolatedFrameCallbackInput : Purpose::kFrameCallbackInput});
        }
      }
      return result;
    }
    const bool project = call_blocked_spills_ && calls_->project_frame_candidate;
    std::pmr::vector<Read> requests(&memory_);
    const AddressOrigins origins{values_, uses_};
    graph::PhiOriginSearch unique(origins, &memory_);
    // ABI-preserved inputs remain valid for the address plan. A reading
    // only knows the new machine state after a reply, so its origin cache
    // must reject a join with even one inherited operand, including cycles.
    const AddressOrigins fresh{values_, uses_, AddressOrigins::Scope::kSinceResponse};
    graph::PhiOriginSearch fresh_origin(fresh, &memory_);
    std::pmr::vector<FrameBounds> frame_bounds(&memory_);
    const auto bounds = IndexBounds();
    if (flow_.track_inputs && !flow_.track_bases && !flow_.stack_indices &&
        !flow_.unwind_frame && !flow_.link_modifiers && !calls_)
      result.address_uses.reserve(reads_.size());
    else
      result.reads.reserve(reads_.size());
    bool derived_arguments = false;
    bool target_choices = false;
    const auto request_source = [&](const Read& read, Id root, Purpose purpose) {
      const auto& node = values_[root];
      if (node.fact.kind == Kind::kUnknown && !NarrowSource(node) &&
          !(purpose == Purpose::kTableBaseSource && node.pointer_result) &&
          ChoiceInputs{flow_, origins, {}}.First(root) == absent) return;
      result.reads.push_back({read.instruction, root, purpose});
      target_choices = true;
    };
    const auto record_address = [&](const Read& read, Fact fact, Purpose purpose) {
      result.reads.push_back({read.instruction, result.entry_addresses.size(), purpose, read.argument});
      result.entry_addresses.push_back(EntryAddressOf(fact));
    };
    for (const auto& read : reads_) {
      if (read.purpose == Purpose::kAddressUpdate) {
        result.reads.push_back({read.instruction, read.value, read.purpose, read.argument});
        continue;
      }
      const auto fact = values_[read.value].fact;
      if (read.purpose == Purpose::kStopConstant) {
        if (fact.kind == Kind::kExact)
          result.reads.push_back({read.instruction, fact.bits, read.purpose, read.argument});
        continue;
      }
      if (read.purpose == Purpose::kEnvironmentConstant) {
        if (fact.kind == Kind::kExact)
          result.reads.push_back({read.instruction, fact.bits, read.purpose, read.argument});
        else if (fact.kind == Kind::kInput && !fact.bits && !fact.index && fact.origin < roles_.size)
          result.reads.push_back({read.instruction, fact.origin, Purpose::kEnvironmentInput, read.argument});
        continue;
      }
      if (flow_.entry_targets &&
          (read.purpose == Purpose::kTableEntryBase || read.purpose == Purpose::kPointerSlot)) {
        if (fact.kind == Kind::kInput && fact.origin < roles_.size)
          record_address(read, fact, Purpose::kTableEntryBase);
        else if (read.purpose == Purpose::kTableEntryBase) {
          // Access-only bases can describe even a known address without
          // publishing a pointer slot, a table or a dispatch candidate.
          request_source(read, read.value, Purpose::kTableBaseSource);
        }
        if (read.purpose == Purpose::kTableEntryBase) continue;
      }
      if (flow_.entry_targets && read.purpose == Purpose::kEntryTarget) {
        const auto ones = TargetOneBits(fact, masks.empty() ? 0 : masks[read.value]);
        if (ones) result.reads.push_back({read.instruction, ones, Purpose::kTargetOneBits});
      }
      // A memory base and a transfer operand use the same coordinate
      // evidence. Keep the historical load separately on a proven reload.
      if (flow_.entry_targets &&
          (read.purpose == Purpose::kEntryTarget || read.purpose == Purpose::kPointerSlot) &&
          (fact.kind == Kind::kAnchored || fact.kind == Kind::kExact)) {
        result.reads.push_back({read.instruction, fact.bits, Purpose::kEntryAddress});
        if (fact.kind == Kind::kAnchored)
          result.reads.push_back({read.instruction, fact.index, Purpose::kEntryAnchor});
      }
      if (read.purpose == Purpose::kPointerSlot || read.purpose == Purpose::kPointerIndex) {
        if (flow_.entry_targets) {
          if (read.purpose == Purpose::kPointerSlot) {
            // Recovering a symbolic address does not erase the physical
            // reload. A unique producer and a common value are distinct.
            if (fact.kind == Kind::kUnknown || fact.kind == Kind::kAnchored) {
              const auto id = unique(origins.Origin(read.value));
              if (id != absent && values_[id].pointer_result)
                result.reads.push_back({read.instruction, values_[id].site, Purpose::kTableBaseLoad,
                                        0, false, *values_[id].pointer_result});
              else if (fact.kind == Kind::kUnknown)
                request_source(read, id == absent ? read.value : id, Purpose::kTableBaseSource);
            } else if (fact.kind == Kind::kIndex) {
              request_source(read, read.value, Purpose::kTableBaseSource);
            }
          } else {
            const auto& op = *flow_.graph[read.instruction].operation;
            const auto mask = masks.empty() ? 0 : masks[read.value];
            const auto bits = Contribution{fact, mask}.Integer();
            const auto width = op.right_extension.width;
            const auto limit = UINT64_MAX >> (64 - width);
            auto upper = (bits.value | ~bits.known) & limit;
            if (const auto it = bounds.find(read.value); it != bounds.end()) {
              upper = std::min(upper, it->second.full);
              // A low-word guard applies to a wide use only after an
              // independent proof that the high word is zero.
              if (upper <= UINT32_MAX) upper = std::min(upper, it->second.low);
            }
            // Exclude negative sign extensions, vacuous bounds and
            // scaled indices which might wrap in guest arithmetic.
            if (upper < limit && upper <= (UINT64_MAX >> op.distance) &&
                (!op.right_extension.sign || upper <= (limit >> 1)))
              result.reads.push_back({read.instruction, upper, Purpose::kTableIndexUpper});
          }
        }
        continue;
      }
      if (read.purpose == Purpose::kCodeArgument) {
        if (forward(read, fact)) continue;
        if (fact.kind == Kind::kExact) {
          result.reads.push_back({read.instruction, fact.bits, read.purpose, read.argument});
          continue;
        }
        // Query the unique physical definition, never merge two loads
        // merely because they contain the same bytes in the file.
        const auto definition = unique(origins.Origin(read.value));
        if (definition == absent) continue;
        const auto site = values_[definition].site;
        auto it = std::ranges::lower_bound(reads_, site, {}, &Read::instruction);
        for (; it != reads_.end() && it->instruction == site; ++it) {
          if (it->purpose != Purpose::kPointerSlot) continue;
          const auto base = values_[it->value].fact;
          if (base.kind != Kind::kExact) break;
          const auto& op = *flow_.graph[site].operation;
          auto address = base.bits + op.AccessDisplacement();
          auto purpose = Purpose::kPointerSlot;
          if (op.memory.Indexed()) {
            const auto index = std::next(it);
            if (index == reads_.end() || index->instruction != site ||
                index->purpose != Purpose::kPointerIndex) break;
            const auto value = values_[index->value].fact;
            if (value.kind == Kind::kExact) {
              std::int64_t delta = 0;
              if (!AddressProjection::IndexOffset(op, roles_, value.bits, delta)) break;
              address += static_cast<std::uint64_t>(delta);
            } else {
              purpose = Purpose::kPointerTable;
            }
          }
          result.reads.push_back({read.instruction, address, purpose, read.argument});
          break;
        }
        continue;
      }
      if ((read.purpose == Purpose::kEntryTarget || read.purpose == Purpose::kCallTarget) &&
          (fact.kind == Kind::kUnknown || fact.kind == Kind::kAnchored)) {
        auto definition = read.purpose == Purpose::kEntryTarget
            ? unique(origins.Origin(read.value))
            : read.inherited_after_resume ? absent : fresh_origin(fresh.Origin(read.value));
        // A normal reply invalidates the unconditional observation. The
        // ABI projection still kills volatile registers and requires the
        // same physical definition on every predecessor, including loops.
        const bool conditional = read.purpose == Purpose::kCallTarget && definition == absent;
        if (conditional) definition = unique(origins.Origin(read.value));
        if (definition != absent) {
          const auto site = values_[definition].site;
          if (auto part = values_[definition].pointer_result)
            result.reads.push_back({read.instruction, site,
                conditional ? Purpose::kPreservedTargetLoad : Purpose::kTargetLoad, 0, false, *part});
          else if (read.purpose == Purpose::kEntryTarget &&
                   ProjectRelativeTarget(read.instruction, definition, origins, unique, result))
            continue;
        }
        if (read.purpose == Purpose::kEntryTarget) {
          const auto root = definition == absent ? read.value : definition;
          if (fact.kind == Kind::kUnknown) request_source(read, root, Purpose::kTargetSource);
          continue;
        }
        // The unresolved call still participates in frame projection.
      }
      if (read.purpose == Purpose::kCallTarget && fact.kind == Kind::kInput &&
          !fact.bits && !fact.index && fact.origin < roles_.size) {
        // This is the incoming value, not an address in the call domain.
        result.reads.push_back({read.instruction, fact.origin, Purpose::kEntryTarget});
        continue;
      }
      if (fact.kind == Kind::kUnknown && !masks.empty() && masks[read.value]) {
        bool publish = flow_.track_bases && read.purpose == Purpose::kForwardedAddress;
        if (read.purpose == Purpose::kStackIndex || read.purpose == Purpose::kAddressIndex) {
          const auto& op = *flow_.graph[read.instruction].operation;
          publish = op.memory.mode == AddressMode::kRegisterOffset &&
                    (op.op == Op::kStore || (op.memory.stack && op.op == Op::kLoad));
        }
        if (publish) {
          result.reads.push_back({read.instruction, result.partial_indices.size(),
                                  Purpose::kPartialIndex, read.argument});
          result.partial_indices.push_back(Contribution{fact, masks[read.value]}.Integer());
        }
      }
      if (read.purpose == Purpose::kForwardedAddress || read.purpose == Purpose::kStoredInput ||
          read.purpose == Purpose::kEntryTarget) {
        if (read.purpose == Purpose::kForwardedAddress && fact.kind == Kind::kExact) {
          result.reads.push_back({read.instruction, fact.bits, Purpose::kForwardedConstant, read.argument});
          continue;
        }
        if (flow_.track_bases && fact.kind == Kind::kUnknown && read.purpose == Purpose::kForwardedAddress) {
          if (values_[read.value].first_use != absent) {
            if (frame_bounds.empty()) SolveFrameBounds(origins, frame_bounds);
            frame_bounds[read.value].Publish(read, result);
          }
          continue;
        }
        if (fact.kind == Kind::kFrame && read.purpose == Purpose::kForwardedAddress) {
          result.reads.push_back({read.instruction, fact.bits, Purpose::kFrameArgument, read.argument});
          continue;
        }
        // A W copy preserves only the low word. Keep it separate from
        // address identity and never allow it to reconstruct a pointer.
        if (read.purpose == Purpose::kForwardedAddress && fact.kind == Kind::kIndex && !fact.bits) {
          const auto term = Term(fact.index);
          if (term.width == 32 && term.coefficient == 1)
            result.reads.push_back({read.instruction, term.input, Purpose::kForwardedWord, read.argument});
          continue;
        }
        // A displacement or index proves a derived address, not identity.
        if (!fact.InputExpression() || fact.origin >= 32) continue;
        if (fact.kind == Kind::kInput && !fact.bits && !fact.index) {
          result.reads.push_back({read.instruction, fact.origin, read.purpose, read.argument});
        } else if (fact.kind == Kind::kInput && read.purpose == Purpose::kForwardedAddress) {
          record_address(read, fact, Purpose::kDerivedArgument);
          derived_arguments = true;
        } else if (flow_.entry_targets && read.purpose == Purpose::kEntryTarget) {
          request_source(read, read.value, Purpose::kTargetSource);
        }
        continue;
      }
      if (read.purpose == Purpose::kAddressIndex ||
          read.purpose == Purpose::kStackIndex) {
        // An indirect stack candidate and an input use share one observation
        // of the pre-writeback index. Only the stack consumer needs raw bits.
        if (!result.address_uses.empty() &&
            result.address_uses.back().site == read.instruction) {
          const auto& op = *flow_.graph[read.instruction].operation;
          if (op.memory.mode == AddressMode::kRegisterOffset)
            ResolveOffset(result.address_uses, op, fact);
        }
        if (read.purpose == Purpose::kAddressIndex) continue;
      }
      if (fact.kind == Kind::kInput && read.purpose == Purpose::kFrameBase) {
        const auto& op = *flow_.graph[read.instruction].operation;
        if (op.AccessesMemory() &&
            !(fact.index && op.memory.register_post_index)) {
          result.address_uses.push_back(
              {read.instruction, fact.origin, fact.bits, Term(fact.index)});
          if (fact.index) {
            const auto definition = unique(origins.Origin(read.value));
            if (definition != absent) {
              const auto site = values_[definition].site;
              if (site < read.instruction && site < UINT32_MAX)
                result.address_uses.back().base_definition = static_cast<Id>(site + 1);
            }
          }
        }
      }
      if (read.purpose == Purpose::kLinkSite) {
        const auto& op = *flow_.graph[read.instruction].operation;
        // Fixed ELF uses absolute addresses. For a movable image only
        // provenance-preserving relative values survive relocation.
        const auto origin = op.symbolic_pc ? (calls_ ? calls_->start : 0) : op.value;
        if (fact.kind == (op.symbolic_pc ? Kind::kRelative : Kind::kExact) &&
            fact.bits >= origin)
          result.reads.push_back({read.instruction, fact.bits - origin, read.purpose});
        continue;
      }
      auto expected = Kind::kExact;
      if (read.purpose == Purpose::kCallTarget && !calls_->fixed)
        expected = Kind::kRelative;
      if (read.purpose == Purpose::kFrameBase ||
          read.purpose == Purpose::kUnwindFrame)
        expected = Kind::kFrame;
      if (fact.kind == expected)
        result.reads.push_back({read.instruction, fact.bits, read.purpose, 0,
                                read.independent_candidate && !values_[read.value].needs_preservation_check});
      else if (project && read.purpose == Purpose::kCallTarget)
        requests.push_back(read);
    }
    if (target_choices) ProjectTargetSources(origins, result);
    // Call operands can be the only consumers of two reloads. Their
    // common physical store is independent of entry-expression recovery.
    if (derived_arguments || (flow_.TrackExpressions() && frame_reloads_.size() > 1))
      PublishFrameSources(result);
    if (!requests.empty())
      ProjectFrameCandidates(result, aliases, register_count, register_uses, masks, requests);
    return result;
  }

 private:
  // A symbolic displacement alone says nothing about the result. Only
  // bits below the alignment of the unknown summand survive every bias,
  // including modular wraparound and negative index coefficients.
  std::uint64_t TargetOneBits(Fact fact, std::uint64_t mask) const {
    if (fact.kind == Kind::kExact || fact.kind == Kind::kUnknown)
      return Contribution{fact, mask}.Integer().value;
    unsigned shift = 0;
    if (fact.kind == Kind::kAnchored)
      shift = flow_.graph[fact.index].operation->distance;
    else if (fact.kind == Kind::kIndex)
      shift = std::countr_zero(Term(fact.index).coefficient);
    return shift < 64 ? fact.bits & ((std::uint64_t{1} << shift) - 1) : 0;
  }

  // Only symbolic indices need wide coefficients. Facts carry stable IDs,
  // and joins compare the actual terms even when created on different paths.
  artifact::AddressIndex Term(Id id) const {
    return id ? terms_[id - 1] : artifact::AddressIndex{};
  }

  artifact::AddressIndex ScaledTerm(Fact value, unsigned width, bool sign,
                                    std::uint64_t scale) const {
    if (!value.InputExpression() || !scale) return {};
    auto term = Term(value.index);
    if (value.kind == Kind::kInput) {
      if (width < 64 && (value.bits || value.index)) return {};
      if (value.index) {
        // i + (i << n) can be a stride when used as a subscript. Never
        // combine different origins or a truncated second copy of i.
        if (term.input != value.origin || term.width != 64)
          return {};
        ++term.coefficient;
      } else {
        term = {value.origin, static_cast<std::uint8_t>(width), width < 64 && sign, 1};
      }
    } else if (width < 64) {
      // Re-extending a spilled low word is exact only for a single
      // unscaled term, with no arithmetic between the extensions.
      if (value.bits || term.width != width || term.coefficient != 1) return {};
      term.sign = sign;
    }
    term.coefficient *= scale;
    return term.coefficient ? term : artifact::AddressIndex{};
  }

  Fact ScaleIndex(Fact value, unsigned width, bool sign, std::uint64_t scale) {
    if (value.kind == Kind::kPending) return {};
    if (value.kind == Kind::kIndex && width == 64 && scale == 1) return value;
    const auto term = ScaledTerm(value, width, sign, scale);
    if (!term.width) return {0, Kind::kUnknown};
    value.kind = Kind::kIndex;
    value.bits *= scale;
    if (terms_.empty() || terms_.back() != term) {
      if (terms_.size() >= absent) throw std::length_error("index term overflow");
      terms_.push_back(term);
    }
    value.index = static_cast<Id>(terms_.size());
    return value;
  }

  static std::uint64_t IndexScale(const Operation& op) {
    if (op.distance >= 64) return 0;
    const auto scale = std::uint64_t{1} << op.distance;
    return op.op == Op::kSub || op.subtract_offset ? 0 - scale : scale;
  }

  // A multiply can define a standalone index or add it to an address.
  // Long forms extend both factors but never the accumulator.
  Fact ProductAddress(const Operation& op, Fact a, Fact b, Fact sum) {
    if (a.kind == Kind::kPending || b.kind == Kind::kPending ||
        sum.kind == Kind::kPending)
      return {};
    if (a.kind == Kind::kExact && b.kind == Kind::kExact) {
      sum.bits = ScalarTransfer::Evaluate(op, a.bits, b.bits, sum.bits);
      return sum;
    }
    if (a.kind == Kind::kExact) std::swap(a, b);
    if (b.kind != Kind::kExact ||
        (sum.kind != Kind::kExact && sum.kind != Kind::kInput) ||
        sum.index)
      return {0, Kind::kUnknown};
    auto coefficient = ScalarTransfer::RightOperand(op, b.bits);
    if (op.op == Op::kMultiplySub) coefficient = 0 - coefficient;
    const auto ext = op.right_extension;
    auto term = ScaleIndex(a, ext.width ? ext.width : 64, ext.sign, coefficient);
    if (term.kind != Kind::kIndex) return term;
    if (sum.kind == Kind::kExact) {
      term.bits += sum.bits;
      return term;
    }
    sum.index = term.index;
    sum.bits += term.bits;
    return sum;
  }

  void ResolveOffset(std::vector<AddressUse>& uses, const Operation& op,
                     Fact index) {
    auto& base = uses.back();
    std::int64_t delta;
    if (index.kind == Kind::kExact &&
        AddressProjection::IndexOffset(op, roles_, index.bits, delta)) {
      base.displacement += static_cast<std::uint64_t>(delta);
      base.folded_offset = true;
    } else if (base.index.width) {
      // Two dynamic terms cannot be represented by a single affine index.
      uses.pop_back();
    } else {
      // This observation is already final. Do not allocate a solver term.
      const auto ext = op.right_extension;
      const auto scale = IndexScale(op);
      base.index = ScaledTerm(index, ext.width ? ext.width : 64, ext.sign, scale);
      if (!base.index.width) return;
      const auto offset = index.bits * scale;
      base.displacement += offset;
      // Falling back to the physical register would count this delta twice.
      base.folded_offset = offset != 0;
    }
  }

  void PlanMemoryTransfer(ScalarPlan& plan, std::span<const ScalarBinding> bindings,
                          const ControlLayout& layout, ScalarConvention convention,
                          MemoryLeaf transfer, std::pmr::vector<Id>& pending);

  void Initialize() {
    auto needed = tracked_;
    while (!needed.Empty()) columns_[needed.Pop()] = width_++;
    const auto width = width_;
    if (flow_.leaders >= absent || flow_.leaders > outgoing_.max_size() / width)
      throw std::length_error("register projection overflow");
    outgoing_.assign(flow_.leaders * width, absent);
    first_.assign(flow_.leaders, absent);
  }

  bool SelectRegisters() {
    tracked_.core = (flow_.stack_indices | flow_.link_modifiers) &
                    ~(std::uint64_t{1} << roles_.zero);
    if (calls_) {
      for (const auto i : flow_.calls) {
        const auto& op = *flow_.graph[i].operation;
        if (op.register_target && op.left < roles_.size &&
            op.left != roles_.zero)
          tracked_.Add(op.left);
      }
    }
    tracked_.core |= flow_.address_arguments | flow_.environment_registers;
    if (flow_.unwind_frame) tracked_.Add(roles_.frame);
    if (tracked_.Empty() && !flow_.track_bases && !flow_.track_inputs) return true;
    std::array<RegisterSet, detail::location_count> dependencies{};
    RegisterSet stores, loads;
    struct Accesses {
      std::uint32_t stores = 0, loads = 0, copies = 0;
    };
    std::array<Accesses, 32> indirect{};
    for (const auto& point : flow_.graph) {
      if (!point.operation) continue;
      const auto& op = *point.operation;
      VisitLoadResults(op, [&](unsigned reg) {
        dependencies[reg].Add(op.left);
        if (op.memory.Indexed() && op.right != roles_.zero) {
          dependencies[reg].Add(op.right);
          if (flow_.entry_targets) dependencies[reg].Add(flags);
        }
      });
      if (flow_.TrackExpressions() || calls_) {
        if (flow_.track_bases && op.DerivesFrameAddress() && !op.StackRegisterOffset() &&
            op.dst < roles_.size && op.dst != roles_.zero)
          frame_candidates_.Add(op.dst);
        if (flow_.track_bases && ScalarTransfer::Copy(op, roles_) &&
            op.right < roles_.size && op.dst < roles_.size && op.dst != roles_.zero)
          indirect[op.right].copies |= std::uint32_t{1} << op.dst;
        if (EntryPairStore(op)) {
          for (auto reg : {op.dst, static_cast<unsigned>(op.memory.second)})
            if (reg < roles_.size && reg != roles_.zero) stores.Add(reg);
        } else if (SpillOperand(op)) {
          if (op.memory.stack) {
            (op.op == Op::kStore ? stores : loads).Add(op.dst);
          } else if (flow_.track_bases) {
            auto& group = indirect[op.left];
            (op.op == Op::kStore ? group.stores : group.loads) |= std::uint32_t{1} << op.dst;
          }
        }
      }
      if (flow_.track_inputs && ReadsBase(op)) {
        tracked_.Add(op.left);
        if (op.memory.mode == AddressMode::kRegisterOffset &&
            op.right < roles_.size && op.right != roles_.zero)
          tracked_.Add(op.right);
      }
      if (flow_.track_bases) {
        if (op.DerivesFrameAddress() && op.dst < roles_.size &&
            op.dst != roles_.zero) {
          dependencies[op.dst].Add(stack_pointer);
          if (op.StackRegisterOffset() && op.right < roles_.size &&
              op.right != roles_.zero)
            dependencies[op.dst].Add(op.right);
        }
        if (ReadsBase(op)) {
          tracked_.Add(op.left);
          if (op.memory.Indexed() && op.right < roles_.size &&
              op.right != roles_.zero)
            tracked_.Add(op.right);
        }
      }
      if (const auto count = detail::VectorWordArity(op)) {
        if (op.dst >= 32 || op.left >= 32 || (count >= 2 && op.right >= 32) ||
            (count == 3 && op.extra >= 32) ||
            (op.immediate && ((op.element_bits != 16 && op.element_bits != 32) ||
                              (op.value >> op.element_bits) != 0)) ||
            op.data_view != RegisterView::kVectorFull ||
            op.left_view != RegisterView::kVectorFull ||
            (op.bits != 64 && op.bits != 128) || op.distance >= 64 ||
            op.indexed_right || op.lane_pattern != LanePattern::kIndependent)
          return false;
        for (unsigned half = 0; half < op.bits / 64; ++half) {
          const auto inputs = detail::VectorWordSources(op, half);
          for (unsigned i = 0; i < count; ++i)
            dependencies[detail::Half(op.dst, half)].Add(inputs[i]);
        }
        continue;
      }
      if (const auto permutation = op.Permutation(); permutation && !op.PermutesScalablePredicates()) {
        if (!ValidFixedPermutation(op)) return false;
        for (unsigned half = 0; half < op.bits / 64; ++half) {
          const detail::PermutedHalf view{op, permutation, half};
          for (auto location : view.Sources())
            dependencies[detail::Half(op.dst, half)].Add(location);
        }
        continue;
      }
      if (detail::TransfersBits(op.op)) {
        if (op.immediate || op.dst >= 32 || op.left >= 32) continue;
        const auto source = detail::SourceLocation(op);
        if (source == roles_.zero) continue;
        if (op.GeneralData()) {
          if (op.dst != roles_.zero) dependencies[op.dst].Add(source);
        } else {
          const auto access = VectorDataAccess(op);
          for (unsigned half = 0; half < 2; ++half)
            if (access.Touches(half))
              dependencies[detail::Half(op.dst, half)].Add(source);
        }
        continue;
      }
      const auto transfer = Describe(op, roles_);
      if (!transfer || !transfer->count) continue;
      RegisterSet sources;
      for (unsigned i = 0; i < transfer->count; ++i)
        if (transfer->inputs[i] != roles_.zero)
          sources.Add(transfer->inputs[i]);
      if (ReadsFlags(op.op)) sources.Add(flags);
      if (op.dst < roles_.size && op.dst != roles_.zero)
        dependencies[op.dst].Include(sources);
      if (op.flags) dependencies[flags].Include(sources);
    }
    // Physical order need not be dominance order. Bind the candidate
    // masks after seeing all frame derivations, including a later block.
    auto bases = frame_candidates_;
    while (!bases.Empty()) {
      const auto& group = indirect[bases.Pop()];
      bases.core |= group.copies & ~frame_candidates_.core;
      frame_candidates_.core |= group.copies;
      stores.core |= group.stores;
      loads.core |= group.loads;
    }
    const auto reloads = loads.core;
    while (!loads.Empty()) dependencies[loads.Pop()].Include(stores);
    auto pending = tracked_;
    while (!pending.Empty()) {
      const auto sources = dependencies[pending.Pop()];
      pending.core |= sources.core & ~tracked_.core;
      pending.vectors |= sources.vectors & ~tracked_.vectors;
      tracked_.Include(sources);
    }
    const bool demanded = !stores.Empty() && (tracked_.core & reloads);
    // Retain the load definition even when the strict barrier kills its source.
    cross_spills_ = demanded && (flow_.leaders > 1 || (calls_ && calls_->project_frame_candidate));
    // Call resolution precedes publication of callee summaries. Only a
    // tracked reload needs an SP witness; calls still kill all reaching stores.
    target_spills_ = calls_ && demanded;
    if (target_spills_ || (flow_.entry_targets && demanded)) tracked_.Add(stack_pointer);
    return true;
  }

  Id Define(Fact fact = {}, std::size_t site = SIZE_MAX,
            bool flag_set = false, bool vector = false) {
    if (values_.size() >= absent)
      throw std::length_error("register value overflow");
    const auto id = static_cast<Id>(values_.size());
    values_.push_back({.fact = fact,
                       .first_use = site == SIZE_MAX ? absent : static_cast<Id>(uses_.size()),
                       .flag_set = flag_set, .vector = vector, .site = site});
    return id;
  }

  Id& Slot(Id block, unsigned reg) {
    return outgoing_[std::size_t{block} * width_ + columns_[reg]];
  }
  Id ReadValue(Id block, unsigned reg) {
    return ReadValue(block, reg, [&] {
      return Define({}, SIZE_MAX, reg == flags, reg >= detail::vector_start);
    });
  }
  template <class NewPhi>
  Id ReadValue(Id block, unsigned reg, NewPhi create) {
    if (reg == roles_.zero) return zero;
    if (!tracked_.Has(reg)) return unknown;
    auto& slot = Slot(block, reg);
    if (slot == absent) {
      slot = create();
      phis_.push_back({block, reg, slot});
    } else if (slot == unknown && flow_.entry_targets && tracked_.Has(flags) && reg < roles_.size) {
      // A guard may compare an opaque result before it is used as a table
      // index. Give that version an identity on first read. A later write
      // replaces the slot, even for a reload from the same address. Keep
      // the value unknown and the producer absent for address projections.
      slot = Define({0, Kind::kUnknown});
    }
    return slot;
  }

  void Edge(Id source, Id ordinal, std::size_t index) {
    const auto target = flow_.graph[index].leader;
    if (incoming_.size() >= absent)
      throw std::length_error("register edge overflow");
    incoming_.push_back({{{source}, ordinal}, first_[target]});
    first_[target] = static_cast<Id>(incoming_.size() - 1);
  }

  bool ReadsBase(const Operation& op) const {
    return op.ReadsAddressBase() && op.left < roles_.size &&
           op.left != roles_.zero;
  }

  struct IndexBound {
    unsigned width = 0;
    std::uint64_t upper = 0;
  };

  const Operation* IndexScalar(const Definition& node) const {
    if (!node.input_count || node.site == SIZE_MAX || node.vector ||
        node.flag_set || node.reload || node.address_delta) return nullptr;
    return &*flow_.graph[node.site].operation;
  }

  bool ZeroExtendsWord(const Definition& node) const {
    const auto* op = IndexScalar(node);
    return op && op->bits == 32 && node.input_count == 2 && op->RegisterMove(roles_.zero);
  }

  // Only inspect explicit scalar inputs. Their definitions precede the
  // result even when a later Phi seal introduces a loop.
  std::optional<Id> LowWordInput(const Definition& node) const {
    if (ZeroExtendsWord(node)) return uses_[node.first_use + 1].definition;
    const auto* op = IndexScalar(node);
    if (!op) return {};
    const auto copy = ScalarTransfer::PreservedPrefix(*op);
    if (copy.bits < 32) return {};
    const auto operands = ScalarTransfer::Describe(*op, roles_);
    if (!operands || operands->count != node.input_count) return {};
    for (unsigned i = 0; i < operands->count; ++i)
      if (operands->inputs[i] == copy.reg) return uses_[node.first_use + i].definition;
    return {};
  }

  // Compare identities in the requested width only. In particular, two
  // untracked registers share the unknown id and cannot prove equality.
  IndexBound EdgeBound(Id writer, detail::FlagSet selected, Id value,
                       graph::DisjointSets<Id>& identities) {
    if (value == unknown || !selected || selected == UINT16_MAX) return {};
    const auto& node = values_[writer];
    if (!node.flag_set || node.site == SIZE_MAX || !node.input_count) return {};
    const auto& cmp = *flow_.graph[node.site].operation;
    if (!detail::HasPredicateOperands(cmp, false)) return {};
    // The integer result and flags have separate definitions. Only an
    // index produced by this very operation can use its result interval.
    if (IndexScalar(values_[value]) == &cmp) {
      const bool sub = cmp.op == Op::kSub;
      const auto operand = [&](unsigned i) -> std::optional<std::uint64_t> {
        if (i >= node.input_count) return {};
        const auto& fact = values_[uses_[node.first_use + i].definition].fact;
        if (fact.Bytes() != 0xff) return {};
        return fact.bits;
      };
      // a - b = a + ~b + 1. Either summand may be the variable.
      auto known = cmp.immediate ? std::optional{cmp.value} : operand(1);
      if (known && sub) *known = ~*known;
      if (!known) known = operand(0);
      if (known) {
        if (auto upper = detail::VariableSumUpper(cmp.bits, *known, sub, selected))
          return {cmp.bits, *upper};
      }
      return {};
    }
    if (cmp.op != Op::kSub) return {};
    const auto matches = [&](unsigned input) {
      return identities.Root(uses_[node.first_use + input].definition) == identities.Root(value);
    };
    const bool reversed = !matches(0);
    auto limit = cmp.value;
    if (!cmp.immediate) {
      if (node.input_count != 2 || (reversed && !matches(1))) return {};
      const auto& other = values_[uses_[node.first_use + (reversed ? 0 : 1)].definition].fact;
      if (other.Bytes() != 0xff) return {};
      limit = other.bits;
    } else if (reversed) return {};
    limit &= UINT64_MAX >> (64 - cmp.bits);
    // Subtraction produces C && !Z precisely for unsigned greater-than.
    // Equal operands always produce N=0, Z=1, C=1, V=0.
    constexpr auto greater = detail::conditions[8];
    constexpr auto equal = detail::Tuple(6);
    constexpr auto lower = detail::conditions[3];
    if (selected & (reversed ? lower : greater)) return {};
    if (!(selected & equal)) {
      if (!limit) return {};
      --limit;
    }
    return {cmp.bits, limit};
  }

  struct IndexLimits {
    std::uint64_t low = UINT64_MAX, full = UINT64_MAX;
  };

  std::pmr::map<Id, IndexLimits> IndexBounds() {
    std::pmr::map<Id, IndexLimits> bounds(&memory_);
    if (!flow_.entry_targets || branch_tests_.empty()) return bounds;
    bool full = false;
    for (const auto& read : reads_) {
      if (read.purpose != Purpose::kPointerIndex) continue;
      bounds.try_emplace(read.value);
      const auto width = flow_.graph[read.instruction].operation->right_extension.width;
      full |= width > 32;
    }
    if (bounds.empty()) return bounds;
    PhaseArena scratch;
    const Id root = phis_.size();
    std::pmr::vector<Id> owner(values_.size(), root, &scratch);
    // Separate registers can carry the same value through distinct entry
    // Phis. A single incoming edge preserves identity, but must still
    // participate in bound propagation because it can carry a guard.
    graph::DisjointSets<Id> identities(static_cast<Id>(values_.size()), &scratch);
    for (Id id = 0; id < root; ++id) {
      const auto& phi = phis_[id];
      owner[phi.value] = id;
      const auto block = phi.pending.block;
      if (!block || phi.pending.reg >= roles_.size) continue;
      const auto edge = first_[block];
      if (edge == absent || incoming_[edge].next != absent) continue;
      const auto input = uses_[values_[phi.value].first_use].definition;
      if (input != unknown) identities.Connect(phi.value, input);
    }
    std::pmr::vector<Id> origin(values_.size(), &scratch);
    for (Id id = 0; id < origin.size(); ++id) origin[id] = id;
    if (full) PropagateIndexBounds(bounds, owner, origin, identities, 64);
    // Preserve the complete identity graph until all wide uses have been
    // solved. Low-word equivalence cannot restore a truncated address.
    for (Id id = 0; id < origin.size(); ++id) {
      if (const auto input = LowWordInput(values_[id])) {
        origin[id] = origin[*input];
        if (*input != unknown) identities.Connect(id, *input);
      }
    }
    PropagateIndexBounds(bounds, owner, origin, identities, 32);
    return bounds;
  }

  // A guard narrows one edge (min), while a Phi must cover every path
  // (max). A copy can pass through to an earlier Phi only at its proven width.
  void PropagateIndexBounds(std::pmr::map<Id, IndexLimits>& bounds, std::span<const Id> owner,
                            std::span<const Id> origin, graph::DisjointSets<Id>& identities, unsigned width) {
    PhaseArena scratch;
    const Id root = phis_.size();
    struct Edge { std::size_t source, target; IndexBound guard; };
    struct Query { Id phi; detail::FlagSet selected; std::size_t target; };
    std::pmr::vector<Edge> edges(&scratch);
    std::pmr::vector<Query> pending(&scratch);
    std::pmr::vector<bool> seen(root, false, &scratch);
    // A later branch can constrain flags inherited across a join. Keep
    // separate suffixes for the same Phi until their flag sets agree.
    // Unfiltered queries keep their original dense ids.
    std::pmr::map<std::pair<Id, detail::FlagSet>, std::size_t> filtered(&scratch);
    const auto demand = [&](Id id, detail::FlagSet selected = UINT16_MAX) -> std::size_t {
      if (id == root) return root;
      if (selected == UINT16_MAX) {
        if (!seen[id]) pending.push_back({id, selected, id});
        seen[id] = true;
        return id;
      }
      const auto [it, added] = filtered.try_emplace(std::pair{id, selected}, phis_.size() + 1 + filtered.size());
      if (added) pending.push_back({id, selected, it->second});
      return it->second;
    };
    for (auto& [value, limits] : bounds) {
      demand(owner[origin[value]]);
      if (width == 64 && ZeroExtendsWord(values_[value])) limits.full = UINT32_MAX;
    }
    while (!pending.empty()) {
      const auto [id, suffix, target] = pending.back();
      pending.pop_back();
      const auto& phi = phis_[id];
      const auto block = phi.pending.block;
      if (!block || first_[block] == absent) {
        edges.push_back({root, target, {}});
        continue;
      }
      auto use = values_[phi.value].first_use;
      for (auto e = first_[block]; e != absent; e = incoming_[e].next) {
        const auto source = origin[uses_[use++].definition];
        const auto edge = incoming_[e].edge;
        const auto pred = edge.source.value;
        const auto test = branch_tests_[pred];
        auto selected = suffix;
        if (test != SIZE_MAX)
          selected &= detail::BranchFlags(flow_.graph[test].operation->condition, edge.ordinal == 0);
        // Project the register and flags along the very same incoming
        // occurrence. A local writer (even an unknown kill) ends the
        // flag constraint, while earlier independent index guards remain.
        const auto writer = Slot(pred, flags);
        const bool inherited = writer == absent || owner[writer] != root;
        const auto input = demand(owner[source], inherited ? selected : UINT16_MAX);
        auto guard = inherited ? IndexBound{} : EdgeBound(writer, selected, source, identities);
        if (width == 64 && ZeroExtendsWord(values_[source]) &&
            (guard.width < 64 || guard.upper > UINT32_MAX))
          guard = {64, UINT32_MAX};
        edges.push_back({input, target, guard});
      }
    }
    if (edges.empty()) return;
    const graph::ValueDependents<Edge> users(
        phis_.size() + 1 + filtered.size(), std::span<const Edge>{edges},
        [](const Edge& edge) { return edge.source; }, [](Edge edge) { return edge; }, scratch);
    const auto limits = graph::WidestPaths<std::uint64_t>(users, std::size_t{root}, [width](const Edge& edge) {
      return edge.guard.width >= width ? edge.guard.upper : UINT64_MAX;
    }, scratch);
    for (auto& [value, result] : bounds) {
      auto& upper = width == 32 ? result.low : result.full;
      upper = std::min(upper, limits[owner[origin[value]]].value_or(UINT64_MAX));
    }
  }

  template<class Visit>
  void VisitLoadResults(const Operation& op, Visit visit) const {
    if (flow_.entry_targets && NarrowSource(op)) {
      visit(op.dst);
      return;
    }
    // Writeback changes the base after the read. Its entry expression
    // is useful at the access, but is not a stable table candidate.
    if (op.memory.pair || op.memory.Writeback()) {
      if (!flow_.entry_targets || op.memory.stack ||
          (!op.memory.Writeback() && op.memory.mode != AddressMode::kOffset) ||
          (op.memory.pair && !op.HasPairedResult())) return;
      if (detail::PointerResult(op, op.dst, roles_)) visit(op.dst);
      if (op.HasPairedResult() && detail::PointerResult(op, op.SecondResult(), roles_))
        visit(op.SecondResult());
      return;
    }
    // Byte offsets can select overlapping pointers. Keep their definition
    // identity without publishing slot, table or index-bound candidates.
    if ((flow_.entry_targets && (OffsetElement(op) || PlainPointerRead(op))) ||
        (calls_ && calls_->collect_arguments && PlainPointerRead(op) &&
         (!op.memory.Indexed() || op.distance == 3))) visit(op.dst);
  }

  bool OffsetElement(const Operation& op) const {
    return op.op == Op::kLoad && op.PlainFieldTransfer() &&
           op.memory.mode == AddressMode::kRegisterOffset && !op.memory.register_post_index &&
           !op.memory.discard_result && (op.bits == 32 || op.bits == 64) && op.bits >= op.memory.bits &&
           op.left < roles_.size && op.left != roles_.zero && op.dst < roles_.size &&
           op.dst != roles_.zero && op.right < roles_.size && op.right != roles_.zero &&
           (op.right_extension.width == 32 || op.right_extension.width == 64) &&
           ((!op.distance && op.memory.bits < 64) ||
            (op.distance <= 3 && (8u << op.distance) == op.memory.bits));
  }

  // Follow the two sealed operands of the final arithmetic operation. The base is
  // evaluated there, independently of the registers at the load and exit.
  bool ProjectRelativeTarget(std::size_t stop, Id definition, const AddressOrigins& origins,
                             graph::PhiOriginSearch<AddressOrigins>& unique, RegisterFacts& result) const {
    const auto& node = values_[definition];
    const auto& operation = *flow_.graph[node.site].operation;
    if ((operation.op != Op::kAdd && operation.op != Op::kSub) ||
        operation.bits != 64 || operation.immediate || operation.left_extension.width ||
        operation.shift != Shift::kLeft || operation.distance >= 64 || node.input_count != 2 ||
        node.flag_set || node.vector || node.address_delta || node.reload) return false;
    const auto known_base = [](const Fact& fact) {
      return fact.kind == Kind::kAnchored || fact.kind == Kind::kExact;
    };
    auto base_input = node.first_use;
    auto offset_input = base_input + 1;
    if (!known_base(values_[uses_[base_input].definition].fact)) {
      if (operation.op == Op::kSub) return false;
      // Only the right operand has an extension and scale. It can supply
      // the base only when the complete address survives unchanged.
      if (operation.distance || (operation.right_extension.width && operation.right_extension.width != 64)) return false;
      std::swap(base_input, offset_input);
    }
    const auto& base = values_[uses_[base_input].definition].fact;
    if (!known_base(base)) return false;
    const auto offset = unique(origins.Input(offset_input));
    if (offset == absent) return false;
    const auto site = values_[offset].site;
    const auto& load = *flow_.graph[site].operation;
    if (!OffsetElement(load)) return false;
    // Either extend exactly the loaded bits or consume a value already
    // widened by the load. A signed W result zeroes its upper 32 bits.
    const auto width = operation.right_extension.width;
    if (width && width < load.memory.bits) return false;
    if (width != load.memory.bits && load.memory.sign &&
        !((width == 32 && operation.right_extension.sign) ||
          ((!width || width == 64) && load.bits == 64))) return false;
    result.reads.push_back({stop, site, Purpose::kRelativeLoad});
    result.reads.push_back({stop, node.site, Purpose::kRelativeOperation});
    result.reads.push_back({stop, base.bits, Purpose::kRelativeBase});
    if (base.kind == Kind::kAnchored)
      result.reads.push_back({stop, base.index, Purpose::kRelativeAnchor});
    return true;
  }

  bool PlainPointerRead(const Operation& op) const {
    return detail::PlainPointerRead(op, roles_);
  }

  // Entry analysis needs values only. Call summaries also require an
  // unambiguous source operand at the physical store site.
  bool EntryPairStore(const Operation& op) const {
    return flow_.entry_targets && op.op == Op::kStore && op.memory.stack && op.memory.pair &&
           op.memory.mode == AddressMode::kOffset && !op.memory.Indexed() &&
           op.PlainIntegerTransfer() && op.memory.bits == 64;
  }

  bool SpillOperand(const Operation& op) const {
    const auto& access = op.memory;
    return (op.op == Op::kStore || op.op == Op::kLoad) && !access.Authenticated() &&
           (access.stack || ReadsBase(op)) &&
           access.mode == AddressMode::kOffset && !access.Indexed() &&
           !access.exclusive && !access.pair && !access.unprivileged_request &&
           !access.discard_result && access.order == MemoryOrder::kPlain &&
           (access.bits == 64 || access.bits == 32) && op.GeneralData() &&
           op.dst < roles_.size && op.dst != roles_.zero;
  }

  // For an inherited base, the two Phi operands must come from the same
  // edge. A raw numeric address, or equality of two unknowns, proves nothing.
  std::optional<std::int64_t> FrameDelta(Id base, Id stack) const {
    if (base == absent || base <= zero || stack == absent || stack <= zero) return {};
    const auto& definition = values_[base];
    if (!definition.address_delta || uses_[definition.first_use].definition != stack) return {};
    const auto& op = *flow_.graph[definition.site].operation;
    if (!op.DerivesFrameAddress() || op.StackRegisterOffset()) return {};
    return op.displacement;
  }

  // A register-based store may only be disjoint under the preservation
  // premise. A later full SP write supersedes it for that interval alone.
  struct SpillState : detail::FrameDefinitions {
    using FrameDefinitions::FrameDefinitions;
    std::size_t last_indirect = SIZE_MAX;

    void Record(ir::MemoryRange range, Id source, std::size_t site, bool direct) {
      if (!direct || site >= absent) last_indirect = site;
      Store(range, source, SiteId(site));
    }
  };

  struct SpillEvent {
    std::size_t site;
    Id block;
    Id value;  // Store operand or reload definition. Absent is a barrier.
    Id base = zero, stack = zero, alias = absent;
    std::size_t read = SIZE_MAX;
    Id second = absent;
  };
  using FrameSources = RegisterFacts::FrameSources;
  using Origin = FrameSources::Origin;
  struct ReloadSite {
    Id site, value;
    Origin origin;
  };

  static Id SiteId(std::size_t site) {
    return site < absent ? static_cast<Id>(site) : absent;
  }

  void ObserveReload(std::size_t site, Id value, Origin origin) {
    if (site < absent && flow_.graph[site].operation->memory.bits == 64 &&
        (origin.definition != absent || origin.join != absent))
      frame_reloads_.push_back({static_cast<Id>(site), value, origin});
  }

  // Freeze just the reachable origin rows after the joint worklist has
  // settled. In particular, a provisional value at a loop head is not a
  // proof. Sharing rows avoids enumerating paths through nested diamonds.
  void PublishFrameSources(RegisterFacts& result) {
    std::shared_ptr<FrameSources> paths;
    std::pmr::vector<Id> remap(&memory_), pending(&memory_);
    const auto project = [&](Origin origin) {
      if (origin.join == absent) return origin;
      if (remap.empty()) remap.resize(frame_joins_.size(), absent);
      auto& index = remap[origin.join];
      if (index == absent) {
        index = static_cast<Id>(pending.size());
        pending.push_back(origin.join);
      }
      return Origin{absent, index};
    };
    for (const auto& reload : frame_reloads_) {
      const auto& fact = values_[reload.value].fact;
      std::optional<RegisterFacts::ArgumentExpression> expression;
      if (fact.kind == Kind::kInput && (fact.bits || fact.index))
        expression.emplace(fact.origin, std::bit_cast<std::int64_t>(fact.bits), Term(fact.index));
      else if (!flow_.TrackExpressions() || frame_reloads_.size() < 2)
        continue;
      if (!paths) paths = std::make_shared<FrameSources>();
      paths->reloads.push_back({reload.site, project(reload.origin), expression});
    }
    for (std::size_t i = 0; i < pending.size(); ++i) {
      const auto first = paths->inputs.size();
      const auto row = frame_joins_[pending[i]];
      for (auto origin : row.Inputs<Origin>(frame_inputs_))
        paths->inputs.push_back(project(origin));
      paths->joins.push_back({static_cast<Id>(first), row.count});
    }
    result.frame_sources = std::move(paths);
  }

  static std::optional<ir::MemoryRange> SpillRange(
      const Operation& op, std::optional<std::int64_t> delta) {
    if (!delta) return {};
    const auto start = ir::MemoryRange::Shift(*delta, op.AccessDisplacement());
    if (!start) return {};
    return ir::MemoryRange::Project(*start, op.TransferSequence());
  }

  Id Reload(Id block, std::size_t site, Id source) {
    const auto& op = *flow_.graph[site].operation;
    const bool address = target_spills_ || (flow_.entry_targets && tracked_.Has(stack_pointer));
    const bool full = address && op.memory.bits == 64 && op.bits == 64;
    const auto extra = full ? (op.memory.stack ? 1u : 2u) : 0u;
    if (uses_.size() >= absent - extra)
      throw std::length_error("register use overflow");
    // Read both addresses before the load can overwrite its own base.
    const auto stack = full ? ReadValue(block, stack_pointer) : unknown;
    const auto base = extra == 2 ? ReadValue(block, op.left) : stack;
    const auto value = Define({}, site);
    values_[value].reload = true;
    values_[value].pointer_result = detail::PointerResult(op, op.dst, roles_);
    values_[value].input_count = static_cast<std::uint8_t>(1 + extra);
    uses_.push_back({source, value});
    if (full) uses_.push_back({stack, value});
    if (extra == 2) uses_.push_back({base, value});
    Slot(block, flow_.graph[site].operation->dst) = value;
    return value;
  }

  // Both the linear lift and the sealed spill events visit physical sites
  // in order. Advance borrowed views without allocating a second call index.
  void ApplySpillBarrier(detail::FrameDefinitions& slots, std::size_t site, const Operation& op) {
    // Narrow and zero-register stores need no value node. Their physical
    // footprint still kills exactly the covered bytes, including across a
    // block boundary. Never attach a reusable value or a defining site.
    if (op.op == Op::kStore && op.memory.stack &&
        (flow_.entry_targets ? op.PlainIntegerTransfer() : op.PlainScalarTransfer()) &&
        op.memory.mode == AddressMode::kOffset && !op.memory.Indexed()) {
      if (const auto range = SpillRange(op, 0)) {
        slots.Store(*range, unknown);
        return;
      }
    }
    // Multiple calls can read distinct slots. Each visit is guarded against
    // the actual loaded address. Under the explicitly isolated-frame
    // hypothesis only, non-frame field writes cannot kill this private slot.
    // Explicit frame stores, SP changes and unknown effects still kill it.
    if (target_spills_ && calls_->project_frame_candidate) {
      if (op.op == Op::kCall && op.register_target) {
        if (calls_->conditional_forwarding) {
          slots.PrivateCall();
          return;
        }
        call_blocked_spills_ = true;
      } else if (flow_.calls.size() == 1 && calls_->conditional_forwarding && op.op == Op::kStore &&
                 !op.memory.stack && op.PlainFieldTransfer() && !op.memory.Writeback() &&
                 !op.memory.Indexed() && op.left < roles_.size && op.left != roles_.frame &&
                 !frame_candidates_.Has(op.left)) {
        ignored_field_store_ = true;
        return;
      }
    }
    if (op.op == Op::kCall && op.PlainDirectCall()) {
      if (calls_ && calls_->conditional_forwarding) {
        slots.PrivateCall();
        return;
      }
      auto preserves = [site](auto& calls) {
        while (!calls.empty() && calls.front().site < site) calls = calls.subspan(1);
        return !calls.empty() && calls.front().site == site && calls.front().preserves_caller_frame;
      };
      if (preserves(flow_.frame_calls.states) || preserves(flow_.frame_calls.scalars)) {
        slots.PrivateCall();
        return;
      }
      if (target_spills_) call_blocked_spills_ = true;
    }
    slots.Barrier();
  }

  // Check the occurrence, not just its SSA value. An unchanged register
  // can be stored both before and after a call with the same definition ID.
  void CheckSpillInput(const SpillState& slots, Id store, Id consumer,
                       std::pmr::vector<Id>& pending) {
    if (!target_spills_ || values_[consumer].needs_preservation_check) return;
    const bool inherited = store == absent;
    if ((slots.last_indirect != SIZE_MAX && (inherited || store <= slots.last_indirect)) ||
        (!inherited && !dependent_stores_.empty() && dependent_stores_[store])) {
      values_[consumer].needs_preservation_check = true;
      pending.push_back(consumer);
    }
  }

  static void StorePair(SpillState& slots, const Operation& op, const SpillEvent& event) {
    const auto range = SpillRange(op, 0);
    const auto second = op.TransferSequence().At(1);
    if (!range || !second) {
      slots.Barrier();
      return;
    }
    // Register order follows increasing addresses on both byte orders.
    const auto middle = range->begin + second->offset;
    slots.Store({range->begin, middle}, event.value);
    slots.Store({middle, range->end}, event.second);
  }

  // Reserve a normal-edge value dependency only. Both physical accesses
  // stay in the effect stream, including a load that can fault.
  bool LiftSpill(Id block, std::size_t site, const Operation& op, std::size_t resumed,
                 std::pmr::vector<Id>& pending) {
    const bool barrier = op.op == Op::kCall || op.UnknownStorageEffect() ||
                         op.AdjustsStack() || (op.memory.stack && op.memory.Writeback());
    if (!barrier && EntryPairStore(op)) {
      auto source = [&](unsigned reg) {
        return reg < roles_.size && reg != roles_.zero && tracked_.Has(reg)
            ? ReadValue(block, reg) : unknown;
      };
      SpillEvent event{site, block, source(op.dst)};
      event.second = source(op.memory.second);
      if (cross_spills_) spill_events_.push_back(event);
      else StorePair(local_spills_, op, event);
      return false;
    }
    if (barrier || !SpillOperand(op) ||
        (!op.memory.stack && !frame_candidates_.Has(op.left))) {
      if (barrier || op.WritesMemory()) {
        if (cross_spills_) spill_events_.push_back({site, block, absent});
        else ApplySpillBarrier(local_spills_, site, op);
      }
      return false;
    }
    const bool store = op.op == Op::kStore;
    if (!store && !tracked_.Has(op.dst)) return false;
    const Id base = op.memory.stack ? zero : ReadValue(block, op.left);
    const Id stack = op.memory.stack ? zero : ReadValue(block, stack_pointer);
    const Id input = store ? ReadValue(block, op.dst) : unknown;
    if (store && target_spills_ && op.memory.stack && !IndependentInput(input, resumed)) {
      if (dependent_stores_.empty()) dependent_stores_.resize(flow_.graph.size());
      dependent_stores_[site] = true;
    }
    if (cross_spills_) {
      SpillEvent event{site, block, store ? input : Reload(block, site, unknown), base, stack};
      if (store && flow_.track_inputs && input != unknown) {
        event.read = reads_.size();
        reads_.push_back({site, unknown, Purpose::kStoredInput});
      }
      spill_events_.push_back(event);
      return !store;
    }
    const auto range = SpillRange(op, op.memory.stack ? 0 : FrameDelta(base, stack));
    if (!range) {
      if (store) local_spills_.Barrier();
      return false;
    }
    if (store) {
      if (flow_.leaders == 1) local_spills_.Record(*range, input, site, op.memory.stack);
      if (flow_.track_inputs && input != unknown)
        reads_.push_back({site, input, Purpose::kStoredInput});
      return false;
    }
    Origin origin;
    const auto source = local_spills_.Lookup(*range, &origin.definition).value_or(unknown);
    if (source == unknown) {
      // Record only the physical write. The ordinary load must still
      // define a fresh unknown value in the register projection.
      ObserveReload(site, unknown, origin);
      return false;
    }
    const auto value = Reload(block, site, source);
    CheckSpillInput(local_spills_, origin.definition, value, pending);
    ObserveReload(site, value, origin);
    return true;
  }

  // Project only the requested pairs of register and SP Phis. A pair is
  // keyed by the base definition since each block has one entry SP. Copy
  // elimination can change the register number, so use its defining Phi.
  struct Alias {
    Id block;
    unsigned reg;
    Fact delta;
  };
  std::pmr::vector<Alias> ResolveAliases() {
    std::pmr::vector<Id> by_value(&memory_), alias_ids(&memory_);
    std::pmr::vector<Alias> aliases(&memory_);
    std::pmr::vector<Use> links(&memory_);
    const auto request = [&](Id base, Id stack) -> Id {
      if (base <= zero || base == absent || stack <= zero || stack == absent ||
          values_[base].site != SIZE_MAX || values_[stack].site != SIZE_MAX ||
          values_[base].fact.kind != Kind::kPending ||
          values_[stack].fact.kind != Kind::kPending) return absent;
      if (by_value.empty()) {
        alias_ids.resize(phis_.size(), absent);
        by_value.resize(values_.size(), absent);
        for (Id i = 0; i < phis_.size(); ++i) by_value[phis_[i].value] = i;
      }
      if (by_value[base] == absent || by_value[stack] == absent) return absent;
      const auto [block, reg] = phis_[by_value[base]].pending;
      const auto sp = phis_[by_value[stack]].pending;
      if (block != sp.block || sp.reg != stack_pointer || reg >= roles_.size) return absent;
      auto& id = alias_ids[by_value[base]];
      if (id == absent) {
        id = static_cast<Id>(aliases.size());
        aliases.push_back({block, reg, {}});
      }
      return id;
    };
    for (auto& event : spill_events_) {
      if (event.base == zero) continue;
      event.alias = request(event.base, event.stack);
    }
    if (aliases.empty()) return aliases;
    for (Id i = 0; i < aliases.size(); ++i) {
      const auto block = aliases[i].block;
      const auto reg = aliases[i].reg;
      if (!block || first_[block] == absent) {
        aliases[i].delta.kind = Kind::kUnknown;
        continue;
      }
      for (auto e = first_[block]; e != absent; e = incoming_[e].next) {
        const auto pred = incoming_[e].edge.source.value;
        const auto base = Slot(pred, reg);
        const auto stack = Slot(pred, stack_pointer);
        const auto parent = request(base, stack);
        if (parent != absent) {
          links.push_back({parent, i});
        } else if (const auto delta = FrameDelta(base, stack)) {
          aliases[i].delta.Merge({static_cast<std::uint64_t>(*delta), Kind::kFrame},
                                 false, false, {});
        } else {
          aliases[i].delta.kind = Kind::kUnknown;
        }
        if (aliases[i].delta.kind == Kind::kUnknown) break;
      }
    }
    const graph::ValueDependents<Id, Id> users(
        aliases.size(), std::span<const Use>{links},
        [](Use use) { return use.definition; }, [](Use use) { return use.consumer; }, memory_);
    std::pmr::vector<Id> pending(&memory_);
    std::pmr::vector<std::uint8_t> queued(aliases.size(), &memory_);
    graph::PropagateDefinitions<graph::PropagationOrder::kDepthFirst>(
        users, pending, queued,
        [&](Id id) { return aliases[id].delta.kind != Kind::kPending; },
        [&](Id id, Fact delta) { return aliases[id].delta.Merge(delta, false, false, {}); },
        [&](Id id, std::span<const Id> row, const auto& offer) {
          for (auto next : row) offer(next, aliases[id].delta);
        });
    return aliases;
  }

  // Strict observations are already owned by result. Rebuild the slot Phi
  // suffix once for the shared frame premise, keeping register IDs stable.
  void ProjectFrameCandidates(RegisterFacts& result, std::span<const Alias> aliases,
                              std::size_t registers, std::size_t register_uses,
                              std::pmr::vector<std::uint64_t>& masks,
                              std::span<Read> requests) {
    values_.resize(registers);
    uses_.resize(register_uses);
    calls_->conditional_forwarding = true;
    std::pmr::vector<Id> changed(&memory_);
    SealSpills(aliases, nullptr, &changed);
    if (changed.empty()) return;
    if (!masks.empty()) masks.resize(values_.size());
    Solve(masks, std::pmr::vector<Id>(&memory_), changed, requests);

    // Compact the ordered nominations, then merge from the end. Inserting
    // each hypothesis separately would repeatedly move later strict reads.
    std::size_t accepted = 0;
    for (const auto& read : requests) {
      const auto& fact = values_[read.value].fact;
      if (fact.kind == Kind::kInput && !fact.bits && !fact.index && fact.origin < roles_.size)
        requests[accepted++] = {read.instruction, fact.origin, ignored_field_store_ ?
            Purpose::kIsolatedFrameCallbackInput : Purpose::kFrameCallbackInput};
    }
    if (!accepted) return;
    auto& reads = result.reads;
    auto original = reads.size();
    reads.resize(original + accepted);
    while (accepted) {
      const auto& next = requests[accepted - 1];
      const auto output = original + accepted - 1;
      if (original && reads[original - 1].instruction > next.instruction) {
        reads[output] = reads[--original];
      } else {
        reads[output] = {next.instruction, next.value, next.purpose};
        --accepted;
      }
    }
  }

  // Seal only those entry intervals actually demanded by a reload. A
  // successor sees the predecessor's final state, whereas the reload's own
  // operand is bound before any later write in the same block.
  void SealSpills(std::span<const Alias> aliases, std::pmr::vector<Id>* pending,
                  std::pmr::vector<Id>* changed = nullptr) {
    if (spill_events_.empty()) return;
    std::pmr::map<Id, SpillState> exits(&memory_);
    using Key = std::tuple<Id, std::int64_t, std::int64_t>;
    std::pmr::map<Key, Id> entries(&memory_);
    struct Demand {
      Id block;
      ir::MemoryRange range;
      Id consumer;
    };
    std::pmr::vector<Demand> demands(&memory_);
    // Only slot Phi definitions are allocated until sealing completes.
    // Their dense suffix gives each requested row a stable local index.
    const auto first_phi = static_cast<Id>(values_.size());
    const auto lookup = [&](Id block, ir::MemoryRange range, Origin& origin, Id consumer) -> Id {
      if (const auto it = exits.find(block); it != exits.end()) {
        const auto value = it->second.Lookup(range, &origin.definition);
        if (pending) CheckSpillInput(it->second, origin.definition, consumer, *pending);
        if (value) return *value;
      }
      if (!block || first_[block] == absent) return unknown;
      auto [it, fresh] = entries.try_emplace(Key{block, range.begin, range.end});
      if (fresh) {
        it->second = Define();
        demands.push_back({block, range, it->second});
      }
      origin.join = it->second - first_phi;
      return it->second;
    };
    for (const auto& event : spill_events_) {
      const auto& op = *flow_.graph[event.site].operation;
      const auto writes = [&]() -> auto& {
        return exits.try_emplace(event.block, memory_).first->second;
      };
      if (event.second != absent) {
        StorePair(writes(), op, event);
        continue;
      }
      if (event.value == absent) {
        ApplySpillBarrier(writes(), event.site, op);
        continue;
      }
      std::optional<std::int64_t> delta;
      if (op.memory.stack) delta = 0;
      else if (event.alias == absent) delta = FrameDelta(event.base, event.stack);
      else if (auto fact = aliases[event.alias].delta; fact.kind == Kind::kFrame)
        delta = std::bit_cast<std::int64_t>(fact.bits);
      const auto range = SpillRange(op, delta);
      if (op.op == Op::kStore) {
        if (!range) {
          writes().Barrier();
          continue;
        }
        writes().Record(*range, event.value, event.site, op.memory.stack);
        if (event.read != SIZE_MAX) reads_[event.read].value = event.value;
      } else if (range) {
        const auto operand = values_[event.value].first_use;
        Origin origin;
        const auto source = lookup(event.block, *range, origin, event.value);
        // Recycled slot Phi IDs may stand for entirely different inputs.
        if (!changed) ObserveReload(event.site, event.value, origin);
        else if (source != uses_[operand].definition || source >= first_phi)
          changed->push_back(event.value);
        uses_[operand].definition = source;
      }
    }
    // Entry identities are published before following backedges. Join
    // register and slot definitions in the same value worklist, including
    // later loss of precision when a loop contributes a conflicting value.
    for (std::size_t i = 0; i < demands.size(); ++i) {
      const auto [block, range, consumer] = demands[i];
      const auto first = frame_inputs_.size();
      for (auto e = first_[block]; e != absent; e = incoming_[e].next) {
        if (uses_.size() >= absent)
          throw std::length_error("register use overflow");
        Origin origin;
        const auto source = lookup(incoming_[e].edge.source.value, range, origin, consumer);
        uses_.push_back({source, consumer});
        if (!changed && !frame_reloads_.empty()) frame_inputs_.push_back(origin);
      }
      if (changed) changed->push_back(consumer);
      else if (!frame_reloads_.empty())
        frame_joins_.push_back({static_cast<Id>(first), static_cast<Id>(frame_inputs_.size() - first)});
    }
  }

  // The response cursor is the first unused definition ID in this block.
  // A lazy Phi denotes block entry even if allocated after the response.
  // Full register copies reuse the source ID. A physical load establishes
  // a new event regardless of how its base address was obtained.
  bool InheritedAfterResume(Id value, std::size_t resumed) const {
    return resumed && (value < resumed || values_[value].site == SIZE_MAX);
  }

  // This tests the use edge only. The sealed closure checks the producer's
  // operands separately. A lazy entry Phi predates every local boundary.
  // Address-domain eligibility is checked on the converged fact at export.
  bool IndependentInput(Id value, std::size_t resumed) const {
    const auto& node = values_[value];
    if (node.site != SIZE_MAX) return node.CarriesTargetProof() && value >= resumed;
    if (node.fact.kind == Kind::kPending) return resumed == 0;
    return value >= resumed && (node.fact.kind == Kind::kExact || node.fact.kind == Kind::kRelative);
  }

  void LiftOperation(Id block, std::size_t i, const Operation& op, std::size_t resumed,
                     std::pmr::vector<Id>& pending) {
    if (op.op == Op::kRegionExit && flow_.stop_selector && i + 1 == flow_.graph.size()) {
      const auto reg = *flow_.stop_selector;
      if (reg < roles_.size && tracked_.Has(reg))
        reads_.push_back({i, ReadValue(block, reg), Purpose::kStopConstant, reg});
    }
    if (op.op == Op::kSupervisorCall && !op.value) {
      for (auto mask = flow_.environment_registers; mask; mask &= mask - 1) {
        const auto reg = static_cast<std::uint8_t>(std::countr_zero(mask));
        reads_.push_back({i, ReadValue(block, reg), Purpose::kEnvironmentConstant, reg});
      }
    }
    if (op.op == Op::kRegionExit && op.register_target && op.left < roles_.size &&
        op.left != roles_.zero && tracked_.Has(op.left))
      reads_.push_back({i, ReadValue(block, op.left), Purpose::kEntryTarget});
    if (op.op == Op::kConditional && tracked_.Has(flags) &&
        op.condition < detail::conditions.size()) {
      if (branch_tests_.empty()) branch_tests_.resize(flow_.leaders, SIZE_MAX);
      branch_tests_[block] = i;
    }
    if (op.ReadsLinkSite() && flow_.link_modifiers && op.extra < roles_.size &&
        op.extra != roles_.zero)
      reads_.push_back({i, ReadValue(block, op.extra), Purpose::kLinkSite});
    if (flow_.unwind_frame && op.op == Op::kCall)
      reads_.push_back(
          {i, ReadValue(block, roles_.frame), Purpose::kUnwindFrame});
    const bool indirect = flow_.track_bases && ReadsBase(op);
    if (indirect || (flow_.track_inputs && ReadsBase(op)))
      reads_.push_back({i, ReadValue(block, op.left), Purpose::kFrameBase});
    if (op.NeedsStackIndex(indirect) && op.right != roles_.zero)
      reads_.push_back({i, ReadValue(block, op.right), Purpose::kStackIndex});
    else if (flow_.track_inputs && ReadsBase(op) &&
             op.memory.mode == AddressMode::kRegisterOffset)
      reads_.push_back({i, op.right < roles_.size ? ReadValue(block, op.right) : unknown,
                        Purpose::kAddressIndex});
    // Capture frame arguments before BLR overwrites the link and clobbers
    // volatile inputs. Never turn diagnostic callback candidates into facts.
    if (flow_.address_arguments && (op.PlainDirectCall() ||
        (calls_ && !calls_->collect_arguments && !calls_->conditional_forwarding &&
         op.op == Op::kCall && op.register_target))) {
      for (auto mask = flow_.address_arguments; mask; mask &= mask - 1) {
        const auto reg = static_cast<std::uint8_t>(std::countr_zero(mask));
        const auto value = ReadValue(block, reg);
        if (calls_ && calls_->collect_arguments) {
          reads_.push_back({i, value, Purpose::kCodeArgument, reg});
          continue;
        }
        reads_.push_back({i, value, Purpose::kForwardedAddress, reg});
        if (reg < updates_.size() && value > zero && updates_[reg].value == value)
          reads_.push_back({i, updates_[reg].site, Purpose::kAddressUpdate, reg});
      }
      // A later call must prove its own reaching definition, even when
      // the ABI preserves a register across this transfer.
      updates_ = {};
    }
    if (calls_ && op.register_target && op.op == Op::kCall &&
        op.left < roles_.size && op.left != roles_.zero) {
      const auto value = ReadValue(block, op.left);
      reads_.push_back({i, value, Purpose::kCallTarget, 0, IndependentInput(value, resumed),
                        InheritedAfterResume(value, resumed)});
    }
    const auto path = flow_.graph[i].NormalControl();
    if (path == ir::NormalPath::kTerminal) return;
    if (!ir::HasTaken(path)) {
      if ((calls_ ? !calls_->fixed : flow_.link_modifiers != 0) &&
          op.op == Op::kRelativeAddress &&
          op.symbolic_pc && !op.distance && op.dst < roles_.size &&
          tracked_.Has(op.dst)) {
        const auto pc = (calls_ ? calls_->start : 0) + flow_.graph[i].Word(i) * 4;
        Slot(block, op.dst) =
            Define({pc + static_cast<std::uint64_t>(op.displacement),
                    Kind::kRelative});
      } else if (flow_.entry_targets && op.op == Op::kRelativeAddress &&
                 op.symbolic_pc && op.dst < roles_.size && op.dst != roles_.zero &&
                 tracked_.Has(op.dst) && i < absent) {
        Slot(block, op.dst) = Define({static_cast<std::uint64_t>(op.displacement),
                                      Kind::kAnchored, 0xff, 0, static_cast<Id>(i)});
      } else {
        // A base register can denote a frame address at another site. Record
        // the pre-load operands independently of speculative slot lifting,
        // especially when the destination overwrites the base itself.
        bool tracked_load = false;
        VisitLoadResults(op, [&](unsigned reg) { tracked_load |= tracked_.Has(reg); });
        if (tracked_load) {
          // Indexed offset elements also feed relative jump tables. Keep
          // that existing projection separate from access-only evidence.
          const bool byte_indexed_pointer = op.memory.bits == 64 && op.memory.Indexed() && !op.distance;
          const bool access_only = op.memory.Writeback() || byte_indexed_pointer ||
                                   (op.memory.bits < 64 && !op.memory.Indexed());
          const auto purpose = access_only ? Purpose::kTableEntryBase : Purpose::kPointerSlot;
          reads_.push_back({i, ReadValue(block, op.left), purpose});
          if (!access_only && op.memory.Indexed())
            reads_.push_back({i, ReadValue(block, op.right), Purpose::kPointerIndex});
        }
        if ((flow_.TrackExpressions() || target_spills_) &&
            LiftSpill(block, i, op, resumed, pending)) return;
        Write(block, i, resumed, pending);
        // Keep a narrow integer definition separate from pointer evidence.
        // Write applies base writeback before we name the data result.
        if (flow_.entry_targets && NarrowSource(op) && tracked_.Has(op.dst)) {
          Slot(block, op.dst) = Define({0, Kind::kUnknown}, i);
          return;
        }
        // Write has applied the normal-edge base update and invalidated
        // the old data slots. Keep distinct identities even for two
        // destinations at one site, without claiming a memory value.
        if ((calls_ || flow_.entry_targets) && op.op == Op::kLoad) {
          const auto loaded = [&](unsigned reg) {
            const auto part = detail::PointerResult(op, reg, roles_);
            if (!part || !tracked_.Has(reg)) return;
            const auto value = Define({0, Kind::kUnknown}, i);
            values_[value].pointer_result = part;
            Slot(block, reg) = value;
          };
          loaded(op.dst);
          if (op.HasPairedResult()) loaded(op.SecondResult());
        }
        if (flow_.address_arguments && op.memory.mode == AddressMode::kPostIndex &&
            !op.memory.stack && op.left < updates_.size() &&
            (flow_.address_arguments & (1u << op.left)) && i < absent) {
          const auto value = Slot(block, op.left);
          if (value > zero && value != absent && values_[value].address_delta &&
              values_[value].site == i)
            updates_[op.left] = {value, static_cast<Id>(i)};
        }
      }
    }
  }

  template <class Visit>
  void Lift(Visit visit) {
    Id block = 0;
    const auto& points = flow_.graph;
    for (std::size_t i = 0; i < points.size(); ++i) {
      const auto& point = points[i];
      if (!point.operation) continue;
      if (point.leader) block = static_cast<Id>(point.leader);
      const auto& op = *point.operation;
      visit(block, i, op);
      point.VisitNormalSuccessors(i, [&](Id ordinal, ir::FlowEdgeKind kind, std::size_t next) {
        if (kind == ir::FlowEdgeKind::kTaken || (next < points.size() && points[next].leader))
          Edge(block, ordinal, next);
      });
    }
  }

  // A static definition in a cycle can denote different dynamic
  // observations at a load and at the following transfer. Borrow the sealed
  // predecessor lists; reversing all edges preserves component membership.
  void MarkSingleDefinitions(std::pmr::vector<bool>& single) {
    struct Predecessors {
      std::span<const Id> first;
      std::span<const Incoming> incoming;
      auto Size() const { return first.size(); }
      Id First(Id block) const { return first[block]; }
      Id Target(Id, Id edge) const { return incoming[edge].edge.source.value; }
      Id Next(Id, Id edge) const { return incoming[edge].next; }
    };
    std::pmr::vector<bool> cyclic(first_.size(), false, &memory_);
    graph::VisitDenseComponents(Predecessors{first_, incoming_}, memory_, [&](auto members, bool cycle) {
      if (cycle) for (auto block : members) cyclic[block] = true;
    });
    single.assign(flow_.graph.size(), false);
    Id block = 0;
    for (std::size_t i = 0; i < flow_.graph.size(); ++i) {
      const auto& point = flow_.graph[i];
      if (!point.operation) continue;
      if (point.leader) block = static_cast<Id>(point.leader);
      single[i] = !cyclic[block];
    }
    // Only unambiguous physical coordinates can identify a definition.
    for (std::size_t i = 0; i < flow_.graph.size(); ++i) {
      const auto word = flow_.graph[i].Word(i);
      if (word == i) continue;
      single[i] = false;
      if (word < single.size()) single[word] = false;
    }
  }

  void WritePermutation(Id block, std::size_t site,
                        LanePermutation permutation) {
    const auto& op = *flow_.graph[site].operation;
    std::array<Id, 2> results{zero, zero};
    for (unsigned half = 0; half < op.bits / 64; ++half) {
      if (!tracked_.Has(detail::Half(op.dst, half))) continue;
      const detail::PermutedHalf view{op, permutation, half};
      const auto [first, last] = view.Sources();
      const auto a = ReadValue(block, first);
      const auto b = first == last ? a : ReadValue(block, last);
      if (uses_.size() > absent - 1 - (a != b))
        throw std::length_error("register use overflow");
      const auto result = Define({}, site, false, true);
      values_[result].upper = half != 0;
      values_[result].input_count = 1 + (a != b);
      uses_.push_back({a, result});
      if (a != b) uses_.push_back({b, result});
      results[half] = result;
    }
    // Both definitions must see the original inputs, including the low
    // half of an overlapping destination. Narrow writes clear the high half.
    for (unsigned half = 0; half < 2; ++half) {
      const auto dest = detail::Half(op.dst, half);
      if (tracked_.Has(dest)) Slot(block, dest) = results[half];
    }
  }

  void WriteVector(Id block, std::size_t site) {
    const auto& op = *flow_.graph[site].operation;
    if (const auto permutation = op.Permutation())
      return WritePermutation(block, site, permutation);
    if (const auto count = detail::VectorWordArity(op)) {
      for (unsigned half = 0; half < 2; ++half) {
        const auto dest = detail::Half(op.dst, half);
        if (!tracked_.Has(dest)) continue;
        if (half && op.bits == 64) {
          Slot(block, dest) = zero;
          continue;
        }
        auto inputs = detail::VectorWordSources(op, half);
        for (unsigned i = 0; i < count; ++i)
          inputs[i] = ReadValue(block, inputs[i]);
        if (uses_.size() > absent - count)
          throw std::length_error("register use overflow");
        const auto result = Define({}, site, false, true);
        values_[result].input_count = static_cast<std::uint8_t>(count);
        for (unsigned i = 0; i < count; ++i)
          uses_.push_back({inputs[i], result});
        Slot(block, dest) = result;
      }
      return;
    }
    const bool move = detail::TransfersBits(op.op);
    const bool lane =
        op.op == Op::kInsertLane || op.memory.layout == StructureLayout::kLane;
    // Read first. The old source may alias the destination or its other half.
    const auto source = move && !op.immediate
                            ? ReadValue(block, detail::SourceLocation(op))
                            : unknown;
    auto project = [&](unsigned dest) {
      const auto prior = lane ? ReadValue(block, dest) : absent;
      if (op.immediate)
        return Define(
            TransferBits(op, {op.value, Kind::kExact}, {0, Kind::kUnknown}),
            SIZE_MAX, false, true);
      if (uses_.size() > absent - 1 - lane)
        throw std::length_error("register use overflow");
      const auto result = Define({}, site, false, !op.GeneralData());
      uses_.push_back({source, result});
      if (lane) uses_.push_back({prior, result});
      return result;
    };
    if (op.GeneralData()) {
      if (op.dst < roles_.size && tracked_.Has(op.dst))
        Slot(block, op.dst) = project(op.dst);
      return;
    }
    const auto access = VectorDataAccess(op);
    VisitVectorDestinations(op, [&](unsigned reg) {
      Id broadcast = absent;
      for (unsigned half = 0; half < 2; ++half) {
        const auto dest = detail::Half(reg, half);
        if (!tracked_.Has(dest) || !access.Touches(half)) continue;
        auto& slot = Slot(block, dest);
        if (!move && !lane)
          slot = unknown;
        else if (half && !lane && op.data_view != RegisterView::kVectorHigh &&
                 op.bits <= 64)
          slot = zero;
        else if (broadcast != absent)
          slot = broadcast;
        else
          slot = broadcast = project(dest);
      }
    });
  }

  Id AddressValue(std::size_t site, Id source, Id block) {
    const auto& op = *flow_.graph[site].operation;
    const bool indexed = op.StackRegisterOffset();
    if (uses_.size() >= absent - static_cast<Id>(indexed))
      throw std::length_error("register use overflow");
    const auto result = Define({}, site);
    values_[result].address_delta = true;
    uses_.push_back({source, result});
    if (indexed) uses_.push_back({ReadValue(block, op.right), result});
    return result;
  }

  void Write(Id block, std::size_t site, std::size_t resumed, std::pmr::vector<Id>& pending) {
    const auto& op = *flow_.graph[site].operation;
    const auto forget = [&](unsigned reg) {
      if (tracked_.Has(reg)) Slot(block, reg) = unknown;
    };
    if (op.op == Op::kCall || op.EnvironmentTransfer()) {
      auto killed = tracked_;
      while (!killed.Empty()) {
        const auto reg = killed.Pop();
        // Normal callees and resuming environments must restore SP and preserved GPRs.
        // A preserved GPR keeps its SSA definition, including code provenance.
        // Do not manufacture a call definition for an unchanged value.
        if (reg == stack_pointer || (reg >= roles_.first_preserved &&
                                     reg <= roles_.last_preserved))
          continue;
        forget(reg);
      }
      return;
    }
    if (tracked_.Has(stack_pointer)) {
      if (op.DerivesFrameAddress() && tracked_.Has(op.dst)) {
        // A frame-relative offset proves the result address, not NZCV.
        // The absolute stack pointer at method entry is unknown.
        if (op.flags) forget(flags);
        Slot(block, op.dst) =
            AddressValue(site, ReadValue(block, stack_pointer), block);
        return;
      }
      if (op.TruncatesStack() || (op.destination_stack && !op.LogicalStackWrite())) {
        Slot(block, stack_pointer) = unknown;
        return;
      }
      if (op.ReplacesStackBase()) {
        // Rebase on the source's incoming definition, never on the old SP.
        Slot(block, stack_pointer) =
            AddressValue(site, ReadValue(block, op.left), block);
        return;
      }
      if (op.op == Op::kAdjustStack ||
          (op.memory.stack && op.memory.Writeback())) {
        // A register post-index is not the immediate displacement.
        Slot(block, stack_pointer) =
            op.memory.Indexed() || op.memory.Authenticated()
                ? unknown
                : AddressValue(site, ReadValue(block, stack_pointer), block);
      }
    }
    if (op.Bulk()) {
      op.ProgressRegisters(forget);
      if (op.flags) forget(flags);
      return;
    }
    if (op.PreservesRegisterFile() || op.AdjustsStack()) return;
    if (op.memory.Writeback() && !op.memory.stack && tracked_.Has(op.left)) {
      // The access observes the old base. Publish the translated definition
      // only on the normal continuation. Register post-index remains opaque.
      Slot(block, op.left) =
          flow_.TrackExpressions() && !op.memory.Indexed() && !op.memory.Authenticated()
              ? AddressValue(site, ReadValue(block, op.left), block)
              : unknown;
    }
    if (op.AtomicBlock()) {
      op.BlockResults(roles_.zero, forget);
      return;
    }
    if (op.ConditionalStore()) forget(op.memory.status);
    if (op.HasFixedDataResult() &&
        (!op.GeneralData() || detail::TransfersBits(op.op))) {
      if (tracked_.vectors || (op.GeneralData() && tracked_.Has(op.dst)))
        WriteVector(block, site);
      if (op.flags) forget(flags);
      return;
    }
    const bool writes_flags = op.flags && tracked_.Has(flags);
    const bool writes_data = op.GeneralData() && op.HasFixedDataResult();
    if (writes_data && op.HasPairedResult()) forget(op.SecondResult());
    const bool writes_dst =
        writes_data && op.dst < roles_.size && tracked_.Has(op.dst);
    if (!writes_dst && !writes_flags) return;
    const auto transfer = Describe(op, roles_);
    if (!transfer) {
      if (writes_flags) forget(flags);
      if (writes_dst) forget(op.dst);
      return;
    }
    // Snapshot all old operands before publishing either result, even
    // when a carry-consuming instruction overwrites both Rd and flags.
    std::array<Id, ScalarTransfer::max_inputs> operands;
    for (unsigned i = 0; i < transfer->count; ++i)
      operands[i] = ReadValue(block, transfer->inputs[i]);
    const auto prior = ReadsFlags(op.op) ? ReadValue(block, flags) : absent;
    auto bind = [&](bool flag_set) {
      if (uses_.size() > absent - transfer->count - (prior != absent))
        throw std::length_error("register use overflow");
      const auto result = Define({}, site, flag_set);
      values_[result].input_count = static_cast<std::uint8_t>(transfer->count);
      auto& node = values_[result];
      // The explicit input list is complete only without an implicit
      // flag read. Never transfer this proof to a reload or vector result.
      node.scalar_expression = calls_ && !flag_set && prior == absent;
      for (unsigned i = 0; i < transfer->count; ++i) {
        uses_.push_back({operands[i], result});
        // A read of NZCV can name a Phi outside the GPR proof domain.
        const auto reg = transfer->inputs[i];
        if (node.scalar_expression && reg != roles_.zero &&
            (reg >= roles_.size || !IndependentInput(operands[i], resumed)))
          node.needs_preservation_check = true;
      }
      if (node.needs_preservation_check) pending.push_back(result);
      if (prior != absent) uses_.push_back({prior, result});
      return result;
    };
    if (writes_flags)
      Slot(block, flags) =
          (transfer->count || prior != absent) ? bind(true) : unknown;
    if (writes_dst) {
      auto& dst = Slot(block, op.dst);
      if (!transfer->count)
        dst = Define({ScalarTransfer::Evaluate(op, 0, 0), Kind::kExact});
      else if (ScalarTransfer::Copy(op, roles_))
        dst = operands[1];
      else
        dst = bind(false);
    }
  }

  // Phi inputs contribute independently. A scalar operation instead reads
  // all operands on either notification, including loss of precision.
  Fact Evaluate(const Definition& node, std::span<const std::uint64_t> masks,
                std::uint64_t& output_mask) {
    const auto& op = *flow_.graph[node.site].operation;
    if (node.reload) {
      const auto source = values_[uses_[node.first_use].definition].fact;
      if (source.kind == Kind::kPending) return {};
      // The slot solver already proved exact byte identity, including
      // predecessor coverage and write barriers. For a possible code address
      // also require a complete private slot on every incoming path.
      const bool address = (target_spills_ && (source.kind == Kind::kExact || source.kind == Kind::kRelative)) ||
                           (flow_.entry_targets && source.kind == Kind::kAnchored);
      if (node.input_count > 1 && address) {
        const auto stack = values_[uses_[node.first_use + 1].definition].fact;
        const auto base = values_[uses_[node.first_use + node.input_count - 1].definition].fact;
        if (stack.kind == Kind::kPending || base.kind == Kind::kPending) return {};
        if (stack.kind != Kind::kFrame || base.kind != Kind::kFrame) return {0, Kind::kUnknown};
        const auto bytes = SpillRange(op, std::bit_cast<std::int64_t>(base.bits));
        const ir::MemoryRange frame{std::bit_cast<std::int64_t>(stack.bits), 0};
        return bytes && frame.Contains(*bytes) ? source : Fact{0, Kind::kUnknown};
      }
      // Never reconstruct a frame proof or full pointer from a partial register.
      if (!source.InputExpression()) return {0, Kind::kUnknown};
      if (op.memory.bits == 64) return source;
      return ScaleIndex(source, 32, op.memory.sign && op.bits == 64, 1);
    }
    if (op.op == Op::kConditional) {
      // Only flag Phi inputs receive these transfers. An empty intersection
      // contributes nothing until a later predecessor widens the source.
      const auto prior = values_[uses_[node.first_use].definition].fact;
      if (prior.kind == Kind::kPending) return {};
      const auto possible = prior.kind == Kind::kExact ? prior.bits : UINT16_MAX;
      const auto feasible = possible & detail::BranchFlags(op.condition, node.taken);
      return feasible ? Fact{feasible, Kind::kExact} : Fact{};
    }
    if (node.address_delta) {
      auto source = values_[uses_[node.first_use].definition].fact;
      if (source.kind == Kind::kPending) return {};
      if (op.memory.Writeback() && !op.memory.stack) {
        if (source.kind != Kind::kInput) return {0, Kind::kUnknown};
        source.bits += static_cast<std::uint64_t>(op.displacement);
        return source;
      }
      if (source.kind != Kind::kFrame) return {0, Kind::kUnknown};
      if (op.LogicalStackWrite()) {
        const auto offset = AddressProjection::MaskedStackOffset(op, roles_, source.bits);
        return offset ? Fact{*offset, Kind::kFrame} : Fact{0, Kind::kUnknown};
      }
      auto delta = op.displacement;
      if (op.StackRegisterOffset()) {
        const auto index = values_[uses_[node.first_use + 1].definition].fact;
        if (index.kind == Kind::kPending) return {};
        if (index.kind != Kind::kExact ||
            !AddressProjection::IndexOffset(op, roles_, index.bits, delta))
          return {0, Kind::kUnknown};
      }
      source.bits += static_cast<std::uint64_t>(delta);
      return source;
    }
    // Use the original facts before reducing symbolic addresses to
    // unknown integer bits. Both operands stay live for loop revocation.
    if (!node.vector && !node.flag_set && node.input_count == 2 && op.bits == 64) {
      const auto& a = values_[uses_[node.first_use].definition].fact;
      const auto& b = values_[uses_[node.first_use + 1].definition].fact;
      if (a.SymbolicAddress()) {
        if (b.Bytes() == 0xff) {
          if (ScalarTransfer::PreservesOperand(op, 0, b.bits)) return a;
        } else if (b.kind == Kind::kUnknown && !masks.empty() && !op.immediate) {
          // Only the effective right operand must be constant. Unknown
          // bits discarded by the operation may use zero locally. Never
          // publish this representative as a fact about the register.
          const auto right = Contribution{b, masks[uses_[node.first_use + 1].definition]}.Integer();
          const bool offset = (op.op == Op::kAdd || op.op == Op::kSub) && !op.left_extension.width;
          if ((offset || ScalarTransfer::PreservesOperand(op, 0, right.value)) &&
              right.Covers(ScalarTransfer::RequiredBits(op, 1, UINT64_MAX))) {
            auto result = a;
            if (offset) result.bits = ScalarTransfer::Evaluate(op, a.bits, right.value);
            return result;
          }
        }
      }
      if (b.SymbolicAddress() && a.Bytes() == 0xff && ScalarTransfer::PreservesOperand(op, 1, a.bits))
        return b;
    }
    // A zero product preserves the complete accumulator, including a
    // frame origin, an aligned PC or an indexed entry address. Evaluate
    // the delta with a zero addend, never with a symbolic operand's bits.
    if (!node.vector && !node.flag_set && op.bits == 64 && node.input_count == 3 &&
        (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub)) {
      const auto& sum = values_[uses_[node.first_use + 2].definition].fact;
      if (sum.SymbolicAddress()) {
        const auto& a = values_[uses_[node.first_use].definition].fact;
        const auto& b = values_[uses_[node.first_use + 1].definition].fact;
        if (a.kind == Kind::kPending || b.kind == Kind::kPending) return {};
        const unsigned missing = (a.Bytes() != 0xff) | ((b.Bytes() != 0xff) << 1);
        const ScalarTransfer inputs{{op.left, op.right, op.extra}, node.input_count};
        if (detail::ExactScalarValue(op, inputs, {a.bits, b.bits, 0}, missing) == 0)
          return sum;
      }
    }
    if (flow_.TrackExpressions() && op.bits == 64 && !node.flag_set &&
        node.input_count >= 2 &&
        (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub ||
         op.op == Op::kLsl)) {
      const auto a = values_[uses_[node.first_use].definition].fact;
      const auto b = values_[uses_[node.first_use + 1].definition].fact;
      if (op.op == Op::kLsl) {
        if (b.kind == Kind::kPending) return {};
        if (a.InputExpression() && b.kind == Kind::kExact)
          return ScaleIndex(a, 64, false, std::uint64_t{1} << (b.bits & 63));
      } else {
        const auto sum = node.input_count == 3
                             ? values_[uses_[node.first_use + 2].definition].fact
                             : Fact{0, Kind::kExact};
        if (a.kind != Kind::kRelative && b.kind != Kind::kRelative && sum.kind != Kind::kRelative &&
            (a.InputExpression() || b.InputExpression() || sum.InputExpression()))
          return ProductAddress(op, a, b, sum);
      }
    }
    // A word move zero-extends its input just like a word reload. Retain
    // only a subscript term, never a base pointer or a full-width copy.
    if (flow_.TrackExpressions() && op.bits == 32 && !node.flag_set &&
        !node.vector && node.input_count == 2 && op.RegisterMove(roles_.zero)) {
      const auto source = values_[uses_[node.first_use + 1].definition].fact;
      if (source.InputExpression()) return ScaleIndex(source, 32, false, 1);
    }
    // A low field reaching bit 63 is a full-width left shift, including
    // the signed alias. Other low fields extend before the shift.
    if (flow_.TrackExpressions() && op.bits == 64 && !node.flag_set &&
        (op.op == Op::kSignedField || op.op == Op::kUnsignedField) &&
        !op.field.source) {
      const auto value = values_[uses_[node.first_use].definition].fact;
      if (value.InputExpression()) {
        const auto shift = op.field.destination;
        const auto width = op.field.width + shift == 64 ? 64 : op.field.width;
        if (width == 64 && !shift) return value;
        if (width == 64 || width == 32 || width == 16 || width == 8)
          return ScaleIndex(value, width, op.op == Op::kSignedField,
                            std::uint64_t{1} << shift);
      }
    }
    // Distinct registers can carry the same symbolic address through a
    // join. Unknown or pending facts never establish operand identity.
    bool cancel = false;
    const bool identity = !node.flag_set && PreservesEqualWords(op);
    if (!node.vector && node.input_count == 2 && (identity || ScalarTransfer::CancelsEqualInputs(op))) {
      const auto& a = values_[uses_[node.first_use].definition].fact;
      const auto& b = values_[uses_[node.first_use + 1].definition].fact;
      const bool equal_address = a.SymbolicAddress() && a.SamePayload(b, terms_);
      if (identity) {
        if (equal_address) return a;
        // Wait for the other operand before dropping the address proof.
        if ((a.SymbolicAddress() && b.kind == Kind::kPending) ||
            (b.SymbolicAddress() && a.kind == Kind::kPending)) return {};
      } else {
        cancel = op.left == op.right || equal_address;
      }
    }
    if (!cancel && !node.vector && !node.flag_set && node.input_count >= 2 &&
        (op.op == Op::kAdd || op.op == Op::kSub || op.op == Op::kMultiplyAdd ||
         op.op == Op::kMultiplySub) && !op.immediate) {
      const auto& a = values_[uses_[node.first_use].definition].fact;
      const auto& b = values_[uses_[node.first_use + 1].definition].fact;
      const Fact zero{0, Kind::kExact};
      const auto& c = node.input_count == 3 ? values_[uses_[node.first_use + 2].definition].fact : zero;
      const Fact& base = a.TranslationBase() ? a : b.TranslationBase() ? b : c;
      if (base.TranslationBase()) {
        if (a.kind == Kind::kPending || b.kind == Kind::kPending || c.kind == Kind::kPending) return {};
        // A distinct anchor is unavailable, even when its displacement
        // matches. Keep the original uses so a join can revoke the proof.
        const unsigned bases = base.SameTranslation(a) | (base.SameTranslation(b) << 1) |
                               (base.SameTranslation(c) << 2);
        const unsigned missing = ~bases & ((a.Bytes() != 0xff) | ((b.Bytes() != 0xff) << 1) |
                                           ((c.Bytes() != 0xff) << 2));
        const auto result = ScalarTransfer::RegisterArithmetic(op, bases, missing, {a.bits, b.bits, c.bits});
        if (result != ScalarTransfer::Translation::kUnknown) {
          auto value = result == ScalarTransfer::Translation::kRelative ? base : zero;
          value.bits = ScalarTransfer::Evaluate(op, a.bits, b.bits, c.bits);
          return value;
        }
        // Keep ordinary dead-operand reasoning for narrow products.
        if (op.op == Op::kAdd || op.op == Op::kSub) return {0, Kind::kUnknown};
      }
    }
    if (!cancel && flow_.TrackExpressions() && !node.flag_set && op.bits == 64 &&
        !op.immediate && !op.left_extension.width &&
        (op.op == Op::kAdd || op.op == Op::kSub) &&
        node.input_count == 2) {
      auto base = values_[uses_[node.first_use].definition].fact;
      const auto index = values_[uses_[node.first_use + 1].definition].fact;
      if (base.InputExpression() || index.InputExpression()) {
        if (base.kind == Kind::kPending || index.kind == Kind::kPending) return {};
        // Apply the encoded extension and shift to a proven constant before
        // adjusting the offset. A dynamic index already on the base survives.
        if (base.InputExpression() && index.kind == Kind::kExact) {
          base.bits = ScalarTransfer::Evaluate(op, base.bits, index.bits);
          return base;
        }
        if ((base.kind == Kind::kExact || base.kind == Kind::kIndex) &&
            index.kind == Kind::kInput && op.op == Op::kAdd && !op.distance &&
            (!op.right_extension.width || op.right_extension.width == 64)) {
          auto result = index;
          if (base.kind == Kind::kIndex) {
            if (result.index) return {0, Kind::kUnknown};
            result.index = base.index;
          }
          result.bits += base.bits;
          return result;
        }
        if (op.shift != Shift::kLeft || base.kind != Kind::kInput || base.index)
          return {0, Kind::kUnknown};
        const auto ext = op.right_extension;
        const auto term = ScaleIndex(index, ext.width ? ext.width : 64, ext.sign,
                                     IndexScale(op));
        if (term.kind != Kind::kIndex) return {0, Kind::kUnknown};
        base.index = term.index;
        base.bits += term.bits;
        return base;
      }
    }
    const auto raw_input = [&](Id n) -> const Fact& {
      return values_[uses_[node.first_use + n].definition].fact;
    };
    // A complete word can retain its translation or PC anchor. Never
    // expose linked bits to the byte solver or infer a private frame.
    const auto address_word = [&](const Fact& value) {
      return value.kind == Kind::kRelative || value.kind == Kind::kAnchored ||
             (flow_.TrackExpressions() && value.InputExpression());
    };
    const auto input = [&](Id n) {
      auto value = raw_input(n);
      // Byte-level transfer never implies a constant address. Full-word
      // copies of an input are handled separately from integer facts.
      if (value.SymbolicAddress() &&
          (node.flag_set || !ScalarTransfer::PreservesBase(op, roles_)))
        return Fact{0, Kind::kUnknown};
      return value;
    };
    if (node.vector && detail::VectorWordArity(op)) {
      const auto& left = raw_input(0);
      if (PreservesMaskedLanes(op) && address_word(left)) return left;
      // Compare complete words before reducing symbolic values to bytes.
      // Unknown bits in a lane can affect even its known bytes via carries.
      if (PreservesEqualLanes(op)) {
        const auto& right = raw_input(1);
        if (left.kind == Kind::kPending || right.kind == Kind::kPending) return {};
        if ((address_word(left) || (left.Bytes() == 0xff && right.Bytes() == 0xff)) &&
            left.SamePayload(right, terms_))
          return left;
      }
      // The decoder already shifted the immediate within one lane.
      // Repeat that lane within each independently tracked half.
      const Fact exact_zero{0, Kind::kExact};
      if (op.immediate) {
        const auto repeat = op.element_bits == 16 ? 0x0001000100010001ull
                                                  : 0x0000000100000001ull;
        return VectorLogic(op, input(0), {op.value * repeat, Kind::kExact},
                           exact_zero);
      }
      return VectorLogic(op, input(0), input(1),
                         node.input_count == 3 ? input(2) : exact_zero);
    }
    if (const auto permutation = op.Permutation()) {
      // WritePermutation orders operands by the first and last lane.
      // A whole-word permutation reads only the first location.
      if (address_word(raw_input(0)) && PermutedWord(op, node.upper)) return raw_input(0);
      const auto a = input(0);
      const auto b = node.input_count == 1 ? a : input(1);
      if (a.kind == Kind::kPending || b.kind == Kind::kPending) return {};
      const detail::PermutedHalf view{op, permutation, node.upper};
      const auto [first, last] = view.Sources();
      const auto mask = UINT64_MAX >> (64 - op.element_bits);
      const auto bytes = (1u << (op.element_bits / 8)) - 1;
      Fact result{0, Kind::kExact, 0};
      for (unsigned i = 0; i < view.Count(); ++i) {
        const auto [location, shift] = view.At(i);
        if (location != first && location != last) return {0, Kind::kUnknown};
        const auto source = location == first ? a : b;
        const auto dest = i * op.element_bits;
        result.bits |= ((source.bits >> shift) & mask) << dest;
        result.known |= ((source.Bytes() >> (shift / 8)) & bytes) << (dest / 8);
      }
      if (!result.known) result.kind = Kind::kUnknown;
      return result;
    }
    if (detail::TransfersBits(op.op) || op.op == Op::kLoad) {
      // Read the selected half, never the old destination. A full lane
      // replacement cannot depend on any byte of that prior definition.
      if (op.CopiesAddressWord() && address_word(raw_input(0))) return raw_input(0);
      // Compare the entire symbolic value before the byte transfer
      // discards it. Equal base registers alone do not prove equality.
      if (AlignedPartialInsert(op) && address_word(raw_input(0)) &&
          raw_input(0).SamePayload(raw_input(1), terms_)) return raw_input(0);
      const bool lane = op.op == Op::kInsertLane || op.op == Op::kLoad;
      return TransferBits(op, input(0),
                          lane ? input(1) : Fact{0, Kind::kUnknown});
    }
    if (op.op == Op::kWriteFlags || op.op == Op::kReadFlags) {
      const auto source = input(0);
      if (source.kind == Kind::kPending) return {};
      if (source.kind != Kind::kExact) return {0, Kind::kUnknown};
      if (op.op == Op::kWriteFlags)
        return {detail::Tuple(static_cast<unsigned>(source.bits >> 28)),
                Kind::kExact};
      // A union of distinct flag tuples cannot prove one integer.
      if (!std::has_single_bit(source.bits)) return {0, Kind::kUnknown};
      return {static_cast<std::uint64_t>(std::countr_zero(source.bits)) << 28,
              Kind::kExact};
    }
    if (detail::UpdatesFlags(op.op)) {
      const bool source = detail::UsesFlagSource(op.op);
      const auto left = source ? input(0) : Fact{0, Kind::kUnknown};
      const auto prior = input(source ? 1 : 0);
      if (left.kind == Kind::kPending || prior.kind == Kind::kPending)
        return {};
      const detail::FlagSet possible =
          prior.kind == Kind::kUnknown ? UINT16_MAX : prior.bits;
      return {detail::UpdateFlags(op, possible,
                                  left.kind == Kind::kExact
                                      ? std::optional{left.bits}
                                      : std::nullopt),
              Kind::kExact};
    }
    // Use zero as the common representative, retaining the prior flags
    // and both original use edges for the normal register analysis.
    const Fact zero{0, Kind::kExact};
    const auto left = cancel ? zero : input(0);
    if (left.SymbolicAddress())
      return {ScalarTransfer::Evaluate(op, left.bits, 0), left.kind, 0xff,
              left.origin, left.index};
    const auto right =
        cancel ? zero : node.input_count >= 2 ? input(1) : Fact{op.value, Kind::kExact};
    const auto operand = [&](Fact fact, unsigned index) {
      const auto mask = masks.empty() || index >= node.input_count || cancel
                            ? 0 : masks[uses_[node.first_use + index].definition];
      return Contribution{fact, mask}.Integer();
    };
    const auto partial = [&] {
      return PartialResult(op, operand(left, 0), operand(right, 1));
    };
    if (op.op == Op::kAnd || op.op == Op::kAndNot) {
      if (left.kind == Kind::kPending || right.kind == Kind::kPending) return {};
      const auto bits = partial();
      if (node.flag_set)
        return {detail::LogicalFlags(op.bits, bits.value, bits.value | ~bits.known), Kind::kExact};
      if (bits.Covers(UINT64_MAX)) return {bits.value, Kind::kExact};
      output_mask = bits.known;
      return {bits.value, Kind::kUnknown};
    }
    const auto mask = op.bits == 32 ? std::uint64_t{UINT32_MAX} : UINT64_MAX;
    bool yes = true, no = false;
    if (ReadsFlags(op.op)) {
      const auto prior = input(node.input_count);
      if (prior.kind == Kind::kPending) return {};
      const auto possible =
          prior.kind == Kind::kUnknown ? UINT16_MAX : prior.bits;
      const auto test =
          detail::conditions[detail::UsesCarry(op.op) ? 2 : op.condition];
      yes = possible & test;
      no = possible & ~test;
      if (!node.flag_set && detail::UsesCarry(op.op)) {
        const auto& a = cancel ? zero : raw_input(0);
        const auto& b = cancel ? zero : raw_input(1);
        if (a.kind == Kind::kPending || b.kind == Kind::kPending) return {};
        const auto known = [](const Fact& value) {
          return value.kind == Kind::kExact || value.kind == Kind::kRelative;
        };
        if (known(a) && known(b)) {
          if (auto result = detail::CarryWord(op, static_cast<detail::FlagSet>(possible), a.bits, b.bits,
                                              a.kind == Kind::kRelative, b.kind == Kind::kRelative))
            return {result->value, result->relative ? Kind::kRelative : Kind::kExact};
        }
        return {0, Kind::kUnknown};
      }
      if (detail::Selects(op.op)) {
        // Frame offsets share the entry SP origin across paths. Merge the
        // full address facts after any increment, never just offsets from
        // different bases. Narrowing, negation and inversion lose the proof.
        if (op.bits == 64) {
          const auto a = values_[uses_[node.first_use].definition].fact;
          auto b = values_[uses_[node.first_use + 1].definition].fact;
          if ((yes && a.SymbolicAddress()) || (no && b.SymbolicAddress())) {
            if (no && b.SymbolicAddress()) {
              if (!detail::SelectPreservesBase(op)) return {0, Kind::kUnknown};
              b.bits = detail::SelectAlternative(op, b.bits);
            }
            if (!yes) return b;
            if (!no) return a;
            if (a.kind == Kind::kPending || b.kind == Kind::kPending) return {};
            b.Merge(a, false, false, terms_);
            return b;
          }
        }
        if ((!yes && !no) || (yes && left.kind == Kind::kPending) ||
            (no && right.kind == Kind::kPending)) return {};
        // The false arm transforms its operand before the join. Only
        // agreeing bits survive when the flag set admits both outcomes.
        auto bits = operand(left, 0);
        if (op.bits == 32) bits = bits.And(ir::KnownBits::Exact(mask));
        if (no) {
          const auto other = detail::SelectAlternative(op, operand(right, 1));
          if (yes) bits.Join(other);
          else bits = other;
        }
        if (bits.Covers(UINT64_MAX)) return {bits.value, Kind::kExact};
        output_mask = bits.known;
        return {bits.value, Kind::kUnknown};
      }
      if (detail::ConditionalCompare(op.op) && !yes)
        return {detail::Tuple(op.fallback_flags), Kind::kExact};
    }
    if (node.flag_set) {
      // Inspect original address facts before the integer projection forgets
      // their common load bias. A widened Phi removes this proof on replay.
      std::optional<std::uint64_t> difference;
      if (!node.vector && node.input_count == 2) {
        const auto& a = values_[uses_[node.first_use].definition].fact;
        const auto& b = values_[uses_[node.first_use + 1].definition].fact;
        if (a.kind == Kind::kRelative && b.kind == Kind::kRelative)
          difference = a.bits - b.bits;
      }
      return ArithmeticFlags(op, left, right, yes, no, difference);
    }
    if (left.kind != Kind::kExact || right.kind != Kind::kExact) {
      // An unknown first operand must not force the result to top while
      // the other definition could still supply an absorbing value.
      if (left.kind == Kind::kPending || right.kind == Kind::kPending) return {};
      if (node.vector || ReadsFlags(op.op)) return {0, Kind::kUnknown};
      if (node.input_count <= 2) {
        const auto bits = partial();
        if (bits.Covers(UINT64_MAX)) return {bits.value, Kind::kExact};
        if (bits.known & mask) {
          output_mask = bits.known;
          return {bits.value, Kind::kUnknown};
        }
      }
      if (left.kind != Kind::kExact && right.kind != Kind::kExact)
        return {0, Kind::kUnknown};
      const unsigned missing = left.kind == Kind::kExact ? 1 : 0;
      std::array<std::uint64_t, ScalarTransfer::max_inputs> values{left.bits, right.bits};
      values[missing] = 0;
      if (!IndependentOfOperand(op, missing, values)) return {0, Kind::kUnknown};
      if (node.input_count == 3) {
        const auto accumulator = input(2);
        if (accumulator.kind != Kind::kExact) return accumulator;
        values[2] = accumulator.bits;
      }
      return {ScalarTransfer::Evaluate(op, values[0], values[1], values[2]), Kind::kExact};
    }
    if (node.input_count == 3) {
      const auto accumulator = input(2);
      if (accumulator.kind != Kind::kExact) return accumulator;
      return {
          ScalarTransfer::Evaluate(op, left.bits, right.bits, accumulator.bits),
          Kind::kExact};
    }
    return {ScalarTransfer::Evaluate(op, left.bits, right.bits), Kind::kExact};
  }

  template <bool RecordRows = false, class ReadIncoming>
  void Seal(ReadIncoming read) {
    // Reading an untouched predecessor can append another phi, including
    // a loop header. Publish its ID before following any predecessor.
    for (std::size_t i = 0; i < phis_.size(); ++i) {
      const auto phi = phis_[i].pending;
      const Id consumer = phis_[i].value;
      const auto first = uses_.size();
      const auto bind = [&](std::optional<Id> edge) {
        if (uses_.size() >= absent)
          throw std::length_error("register use overflow");
        ir::PhiInput<Id, Id, Id> input{
            consumer, edge, static_cast<Id>(uses_.size())};
        // Project the edge-specific operand only after predecessor writes
        // have been sealed. Parallel edges retain separate use ordinals.
        Id source = unknown;
        if (input.edge) {
          const auto& arc = incoming_[*input.edge].edge;
          if constexpr (RecordRows) source = read(arc.source.value, phi.reg);
          else source = read(arc.source.value, phi.reg, consumer);
          if (phi.reg == flags && !branch_tests_.empty()) {
            if (const auto test = branch_tests_[arc.source.value]; test != SIZE_MAX) {
              // Keep both ordinals even when taken and fallthrough reach
              // the same block. A later write supersedes the entry flags.
              const auto filtered = Define({}, test, true);
              values_[filtered].taken = arc.ordinal == 0;
              uses_.push_back({source, filtered});
              if (uses_.size() >= absent)
                throw std::length_error("register use overflow");
              input.use = static_cast<Id>(uses_.size());
              source = filtered;
            }
          }
        } else if (phi.reg == stack_pointer) {
          source = entry_stack_;
        } else if ((flow_.TrackExpressions() || calls_) && phi.reg < roles_.size &&
                   (flow_.TrackExpressions() || phi.reg != roles_.frame)) {
          source = Define({0, Kind::kInput, 0xff,
                           static_cast<std::uint8_t>(phi.reg)});
        } else if (phi.reg == roles_.frame) {
          source = entry_frame_;
        }
        uses_.push_back({source, input.phi});
      };
      if (phi.block == 0) bind(std::nullopt);
      for (auto e = first_[phi.block]; e != absent; e = incoming_[e].next)
        bind(e);
      if constexpr (RecordRows) {
        // Reacquire by index after read() may have grown the queue.
        const auto row = ir::PhiRow::At(first, uses_.size() - first, uses_.size());
        std::construct_at(&phis_[i].row, row.value_or(ir::PhiRow{}));
      } else if (first < uses_.size()) {
        // Record the sealed start, not the operand cursor at Phi creation.
        values_[consumer].first_use = static_cast<Id>(first);
      }
    }
  }

  void Solve(std::pmr::vector<std::uint64_t>& masks, std::pmr::vector<Id> pending,
             std::span<const Id> changed = {}, std::span<const Read> requests = {}) {
    if (uses_.empty()) return;
    // Keep the former head-insertion order without following scattered links.
    const graph::ValueDependents<Id, Id, graph::OccurrenceOrder::kReverse>
        users(
            values_.size(), std::span<const Use>{uses_},
            [](const Use& use) { return use.definition; },
            [](const Use& use) { return use.consumer; }, memory_);
    // Propagate missing proof independently of numeric convergence. One
    // inherited input invalidates an entire Phi cycle, even if every bit
    // stays identical. Reuse the same reverse index and work storage.
    while (!pending.empty()) {
      const auto source = pending.back();
      pending.pop_back();
      for (auto id : users.Users(source)) {
        auto& node = values_[id];
        if (node.needs_preservation_check || !node.CarriesTargetProof()) continue;
        node.needs_preservation_check = true;
        pending.push_back(id);
      }
    }
    // Reset the entire downstream closure before replay. In particular, a
    // backedge cannot seed its own Phi with a fact from the previous premise.
    std::pmr::vector<std::uint8_t> dirty(&memory_);
    if (!changed.empty()) {
      dirty.resize(values_.size());
      const auto mark = [&](Id id) {
        if (!dirty[id]) {
          dirty[id] = 1;
          pending.push_back(id);
        }
      };
      for (auto id : changed) mark(id);
      for (std::size_t i = 0; i < pending.size(); ++i)
        for (auto consumer : users.Users(pending[i])) mark(consumer);
      if (std::ranges::none_of(requests, [&](const Read& read) { return dirty[read.value]; })) return;
      for (auto id : pending) {
        values_[id].fact = {};
        if (!masks.empty()) masks[id] = 0;
      }
      pending.clear();
    }
    std::pmr::vector<std::uint8_t> queued(values_.size(), 0, &memory_);
    auto current = [&](Id id) {
      return Contribution{values_[id].fact, masks.empty() ? 0 : masks[id]};
    };
    graph::PropagateDefinitions<graph::PropagationOrder::kDepthFirst>(
        users, pending, queued,
        [&](Id id) {
          if (values_[id].fact.kind == Kind::kPending) return false;
          return dirty.empty() || std::ranges::any_of(users.Users(id), [&](Id next) {
            return dirty[next] != 0;
          });
        },
        [&](Id id, Contribution input) {
          auto& node = values_[id];
          const auto old = current(id);
          if (input.fact.kind == Kind::kPending) return false;
          if (!node.vector && !node.flag_set &&
              (old.mask || input.mask ||
               (old.fact.kind == Kind::kExact && input.fact.kind == Kind::kExact &&
                old.fact.bits != input.fact.bits))) {
            auto bits = input.Integer();
            if (old.fact.kind != Kind::kPending) bits.Join(old.Integer());
            if (old.fact.kind == Kind::kUnknown && old.mask == bits.known) return false;
            if (bits.known && masks.empty()) masks.resize(values_.size());
            if (!masks.empty()) masks[id] = bits.known;
            node.fact = {bits.value, Kind::kUnknown};
            return true;
          }
          return node.fact.Merge(input.fact, node.flag_set, node.vector, terms_);
        },
        [&](Id source, std::span<const Id> row, const auto& offer) {
          // Operations read all operands. Phi filters are separate
          // definitions, so the consumer ID is the full notification key.
          graph::VisitIdempotentUsers(source, row, [](Id id) { return id; },
                                      [&](Id consumer) {
            if (!dirty.empty() && !dirty[consumer]) return;
            const auto& node = values_[consumer];
            if (node.fact.kind == Kind::kUnknown && (masks.empty() || !masks[consumer]))
              return;
            auto input = current(source);
            if (node.site != SIZE_MAX) {
              input.mask = 0;
              input.fact = Evaluate(node, masks, input.mask);
            }
            offer(consumer, input);
          });
        });
  }

  RegisterProjection flow_;
  const RegisterRoles& roles_;
  std::optional<CallDomain> calls_;
  RegisterSet tracked_;
  RegisterSet frame_candidates_;
  struct Update {
    Id value, site;
  };
  std::array<Update, 8> updates_{};
  Id entry_stack_ = unknown, entry_frame_ = unknown;
  unsigned width_ = 0;
  std::array<unsigned char, detail::location_count> columns_;
  // Sealed rows and propagation queues die with this projection. Returned
  // bindings and register facts own their storage independently.
  PhaseArena memory_;
  std::pmr::vector<Id> outgoing_{&memory_}, first_{&memory_};
  std::pmr::vector<Incoming> incoming_{&memory_};
  std::pmr::vector<std::size_t> branch_tests_{&memory_};
  std::pmr::vector<Definition> values_{&memory_};
  std::pmr::vector<Phi> phis_{&memory_};
  std::pmr::vector<Use> uses_{&memory_};
  std::pmr::vector<Read> reads_{&memory_};
  std::pmr::vector<artifact::AddressIndex> terms_{&memory_};
  bool cross_spills_ = false;
  bool target_spills_ = false;
  bool call_blocked_spills_ = false;
  // Conservative for the entire conditional spill replay, including joins.
  bool ignored_field_store_ = false;
  SpillState local_spills_{memory_};
  std::pmr::vector<bool> dependent_stores_;
  std::pmr::vector<SpillEvent> spill_events_{&memory_};
  std::pmr::vector<ReloadSite> frame_reloads_{&memory_};
  std::pmr::vector<ir::PhiRow> frame_joins_{&memory_};
  std::pmr::vector<Origin> frame_inputs_{&memory_};
};

// Only use after validating the summary against the target convention.
static std::uint32_t ReplacedRegisters(const ScalarCall& call) {
  return call.extra_outputs | (std::uint32_t{1} << call.scalar.result_register);
}

// Only the ABI encoder may round a demand to fit its packed payload.
// A proof derived from this interface still needs the exact bit count.
static void RecordPrecision(artifact::ScalarInterface& scalar,
                            std::span<const std::uint64_t> needs) {
  constexpr auto slots = (1u << artifact::ScalarInterface::detailed_slots) - 1;
  for (auto regs = scalar.inputs & slots; regs; regs &= regs - 1) {
    const auto reg = std::countr_zero(regs);
    scalar.input_widths[reg] = static_cast<std::uint8_t>(std::bit_width(needs[reg]));
  }
}

struct InputDemands {
  std::array<std::uint64_t, artifact::ScalarInterface::detailed_slots> needs{};
  void Observe(unsigned reg, std::uint64_t bits) {
    if (reg < needs.size()) needs[reg] |= bits;
  }
  void ObserveTail(const artifact::ScalarInterface& scalar, std::uint32_t defined) {
    for (auto regs = scalar.inputs & ~defined; regs; regs &= regs - 1) {
      const auto reg = std::countr_zero(regs);
      Observe(reg, UINT64_MAX >> (64 - scalar.DemandWidth(reg)));
    }
  }
};

// Read-modify-write arithmetic can hide the origin of an updated counter
// or cursor. Only nominate the old operand. The new state stays visible.
bool UpdatesLeftOperand(const Operation& op) {
  return (op.op == Op::kAdd || op.op == Op::kSub) && op.left == op.dst &&
         !op.left_stack && !op.destination_stack && op.GeneralData();
}

// Capture the physical operands before the write. The flags and both
// registers may have changed by the time the address is dereferenced.
std::optional<artifact::ReadingCall::BaseSource::Selection> AddressSelection(
    const Operation& op, const RegisterRoles& roles) {
  using Selection = artifact::ReadingCall::BaseSource::Selection;
  if (!detail::Selects(op.op) || op.bits != 64 || !op.GeneralData() ||
      op.condition >= detail::conditions.size() || op.left_stack || op.right_stack ||
      op.left >= roles.size || op.right >= roles.size) return {};
  const auto operand = [&](unsigned reg) -> std::optional<std::uint8_t> {
    if (reg == roles.zero) return {};
    return static_cast<std::uint8_t>(reg);
  };
  Selection::Action action;
  switch (op.op) {
    case Op::kSelect: action = Selection::Action::kIdentity; break;
    case Op::kSelectIncrement: action = Selection::Action::kIncrement; break;
    case Op::kSelectInvert: action = Selection::Action::kInvert; break;
    case Op::kSelectNegate: action = Selection::Action::kNegate; break;
    default: return {};
  }
  return Selection{detail::conditions[op.condition], operand(op.left), operand(op.right), action};
}

// A full-width scalar producer can seed a table cursor. Its value is
// captured where computed, never recomputed after an opaque call.
bool OffsetBase(const Operation& op) {
  return ImmediateAddressStep(op) && op.dst != op.left;
}

// Two adjacent fields can be proved by one transfer. This only nominates
// a layout. Keep the single memory event and validate both intervals in
// PlanReadingElements before exposing any field to the renderer.
bool PairedFields(const Operation& op) {
  return op.memory.pair && op.ReadingFieldAccess();
}

// An immediate update has a fixed footprint relative to the old base.
// This only describes the event, never the cursor after it advances.
bool WritebackField(const Operation& op) {
  return op.memory.Writeback() && !op.memory.stack && !op.memory.register_post_index &&
         !op.memory.discard_result &&
         (op.PlainFieldTransfer() || op.PlainFieldPair() || op.PlainVectorTransfer());
}

bool AddressSum(const Operation& op) {
  return op.op == Op::kAdd && op.bits == 64 && !op.immediate && !op.flags &&
         !op.left_stack && !op.destination_stack && op.GeneralData();
}

// This projection keeps the identity of each write, even a move or a
// constant. Only Phi inputs may join definitions of the same location.
std::vector<ScalarBinding> RegisterValues::BindJoins(
    std::span<const LocalRow> locals, std::uint32_t candidates, std::span<const ScalarCall> tails,
    ScalarConvention convention, ScalarPlan& projection,
    JoinMode mode, std::span<const ScalarCall> ordinary,
    std::span<const StateCall> state_calls,
    const ControlLayout* layout, MemoryLeaf transfer, std::uint32_t observations,
    std::uint32_t loop_seeds, std::uint32_t scalar_seeds, std::uint32_t join_candidates,
    bool observe_words, bool memory_loop_leaf) {
  auto* computation = mode == JoinMode::kComputation ? &projection : nullptr;
  // A bypass edge can carry the original register through a conditional
  // update. Preserve that entry identity separately from unknown state.
  // In a memory region the entry and a loop-carried definition can
  // share a local. Empty summaries alone do not exclude an opaque call.
  const bool region_leaf = mode == JoinMode::kStateRegions && memory_loop_leaf &&
                           layout && !layout->points.empty() && !layout->open_call_base &&
                           layout->reading_calls.empty() && state_calls.empty();
  const bool state_leaf = (computation || mode == JoinMode::kStateLeaf ||
                           region_leaf || transfer) &&
                          tails.empty() && ordinary.empty();
  tracked_.core = candidates;
  Initialize();
  // Reserve only identities for unknown and zero. This projection never
  // evaluates values or allocates a Definition payload per assignment.
  Id count = zero + 1;
  auto fresh = [&] {
    if (count == absent) throw std::length_error("register identity overflow");
    return count++;
  };
  // Record the distinct entry Phi identities before sealing merges their
  // external inputs into the common unknown root. A dead read adds no input.
  std::array<Id, 32> entry{};
  auto read = [&](Id block, unsigned reg) {
    const auto before = count;
    const auto id = ReadValue(block, reg, fresh);
    if (!block && count != before) entry[reg] = id;
    return id;
  };
  std::vector<ScalarBinding> plan(flow_.graph.size());
  // A returned value needs all bits and determines the signature. This
  // distinction survives Phi joins, but stops at the defining operation.
  enum class Demand : std::uint8_t { kDead, kObserved, kLive, kReturned };
  struct Observation {
    Id value;
    Demand demand;
    std::uint8_t width = 64;
  };
  std::pmr::vector<Observation> exposed(&memory_);
  std::pmr::vector<LocalArgument> arguments(&memory_);
  std::pmr::vector<LocalArgument> results(&memory_);
  auto direct = ordinary.begin();
  // Available names can outlive their publication to state. Only new
  // definitions need another observation at a subsequent fault site.
  RegisterSet available = tracked_;
  RegisterSet dirty = available;
  auto define = [&](unsigned reg) {
    available.Add(reg);
    dirty.Add(reg);
  };
  // A proven register-only helper takes values, not architectural state.
  // Read its arguments before installing any outputs. A read-only argument
  // retains its original width and identity beyond the call, even when the
  // helper only consumes its low bits. Later observations can still pin it.
  auto capture = [&](Id block, Id site, std::uint32_t inputs) {
    for (; inputs; inputs &= inputs - 1) {
      const unsigned reg = std::countr_zero(inputs);
      arguments.push_back({site, reg, read(block, reg)});
    }
  };
  using Role = ScalarBinding::IntegerRole;
  auto call_role = [](const detail::IntegerCallFacts* facts, unsigned width) {
    if (width != 64 || !facts || !facts->product) return Role::kUnknown;
    return facts->product->is_signed ? Role::kSignedHighProduct : Role::kUnsignedHighProduct;
  };
  auto bind_call = [&](Id block, Id site, const ScalarCall& call, bool terminal) {
    // Only a returning call updates the link before the helper runs.
    if (!terminal && available.Has(roles_.link)) {
      if (dirty.Has(roles_.link)) exposed.push_back({read(block, roles_.link), Demand::kLive});
      Slot(block, roles_.link) = unknown;
      available.core &= ~(std::uint64_t{1} << roles_.link);
      dirty.core &= available.core;
    }
    // At a terminal transfer, untouched registers are final state. Only
    // replaced registers can supply private arguments. No successor needs
    // result identities and the call itself publishes the new values.
    const auto arguments_mask = static_cast<std::uint32_t>(available.core) &
                                (terminal ? ReplacedRegisters(call) : UINT32_MAX);
    capture(block, site, call.scalar.inputs & arguments_mask);
    if (terminal) {
      available.core &= ~arguments_mask;
      dirty.core &= available.core;
      return;
    }
    if (tracked_.Has(convention.result)) {
      plan[site].call_result_bits = static_cast<std::uint8_t>(call.scalar.result_bits);
      plan[site].integer_role = call_role(call.integers, call.scalar.result_bits);
      plan[site].destination = Slot(block, convention.result) = fresh();
      define(convention.result);
    }
    auto extra = call.extra_outputs & static_cast<std::uint32_t>(tracked_.core);
    for (; extra; extra &= extra - 1) {
      const unsigned reg = std::countr_zero(extra);
      const auto id = Slot(block, reg) = fresh();
      results.push_back({site, reg, id});
      define(reg);
    }
  };
  auto tail = tails.begin();
  auto memory_call = state_calls.begin();
  auto* origins = layout && mode == JoinMode::kStateRegions ? layout->reading_origins : nullptr;
  // Only address projections may follow these state-only definitions.
  // They never identify a scalar result of the transfer.
  std::pmr::map<Id, Id> cursor_sites(&memory_);
  bool extra_writebacks = false;
  const bool track_pairs = mode == JoinMode::kStateRegions && layout &&
                           (ReadingPairs(layout) || (!layout->points.empty() && layout->reading_calls.empty())) &&
                           !transfer && ordinary.empty() &&
                           state_calls.empty() && tails.empty();
  std::pmr::vector<LocalArgument> pair_definitions(&memory_);
  std::uint32_t pair_mask = 0;
  auto pair_read = [&](Id site, unsigned reg, Id source) {
    if (source <= zero || reg >= roles_.size || !(pair_mask & (1u << reg))) return;
    // Keep the reaching SSA id until all backedges have been sealed.
    projection.pair_reads.push_back({site, source, static_cast<std::uint8_t>(reg), 0});
  };
  std::pmr::vector<LocalArgument> snapshots(&memory_);
  // Candidate pairs only. The prior definition never supplies the value
  // of the new observation, even for an ABI-preserved register.
  std::pmr::vector<std::pair<Id, Id>> response_inputs(&memory_);
  std::array<Id, 32> before_call;
  Lift([&](Id block, std::size_t i, const Operation& op) {
    if (flow_.graph[i].leader) dirty = available = tracked_;
    if (Branch(op.op)) {
      const auto inputs = PredicateInputs(op);
      if (inputs.count) plan[i].left = read(block, inputs.inputs[0]);
      if (inputs.count > 1) plan[i].right = read(block, inputs.inputs[1]);
      // A transparent epilogue folded into a conditional exit consumes
      // the value at the branch, before any fallthrough definitions.
      if (transfer.reads && layout && i < layout->points.size() &&
          layout->points[i].transfer == Transfer::kReturn)
        plan[i].accumulator = read(block, convention.result);
      return;
    }
    if (op.op == Op::kNop) return;
    // An immediate SP adjustment changes the base for future definitions,
    // but leaves all previously captured general-register values intact.
    if (op.op == Op::kAdjustStack && op.bits == 64 && op.immediate && !op.flags &&
        !op.StackRegisterOffset()) return;
    const auto& inputs = locals[i];
    if (!inputs) {
      if (direct != ordinary.end() && op.PlainDirectCall()) {
        while (direct != ordinary.end() && direct->site < i) ++direct;
        if (direct != ordinary.end() && direct->site == i) {
          const bool terminal = op.op == Op::kTailCall;
          bind_call(block, static_cast<Id>(i), *direct++, terminal);
          if (!terminal) return;
        }
      }
      // In a projected function, tail arguments also determine the
      // caller's signature. Retain their individual width demands.
      const ScalarCall* terminal = nullptr;
      std::uint32_t replaced = 0;
      if (tail != tails.end() && tail->site == i) {
        terminal = &*tail++;
        replaced = ReplacedRegisters(*terminal);
        available.core &= ~(replaced & ~terminal->scalar.inputs);
        dirty.core &= available.core;
      }
      const auto effect = mode == JoinMode::kStateRegions
                              ? inputs.Effect() : EffectOperands{};
      effect.Bind(plan[i], [&](unsigned reg) {
        return tracked_.Has(reg) ? read(block, reg) : Id{0};
      });
      if (pair_mask)
        effect.ObservePairInputs(op, plan[i], [&](unsigned reg, Id source) {
          pair_read(i, reg, source);
        });
      // Target acquisition precedes link publication and every post-call
      // observation, even when the same register carries the next result.
      if (op.register_target && layout && !layout->reading_calls.empty() &&
          !layout->open_call_base && mode == JoinMode::kStateRegions) {
        if (const auto call = ProjectCall(flow_.graph[i], i)) {
          const auto reg = call->inputs.TargetRegister();
          if (reg && *reg < roles_.size && *reg != roles_.zero && tracked_.Has(*reg))
            plan[i].left = read(block, *reg);
        }
      }
      // Entry and loop-carried bases need pairs even when no preserved
      // register is observed on a call's normal edge.
      if (plan[i].right) {
        if (effect.plain_memory || ((origins || observations) && op.PlainFieldPair())) {
          projection.local_base_sites.push_back(static_cast<Id>(i));
        } else if (origins && WritebackField(op)) {
          // Bind read the operand before the successful-edge kill below.
          projection.local_base_sites.push_back(static_cast<Id>(i));
          extra_writebacks = true;
        }
      }
      const StateCall* returning = nullptr;
      if (memory_call != state_calls.end() && op.PlainDirectCall()) {
        while (memory_call != state_calls.end() && memory_call->site < i) ++memory_call;
        if (memory_call != state_calls.end() && memory_call->site == i &&
            (memory_call->normal.bits || memory_call->load_result || memory_call->frame_store ||
             (memory_call->store_bits && op.op == Op::kTailCall))) {
          // Capture base, index and data by value. A fault can observe all
          // pre-call writes, even when the helper consumes only their low bits.
          const auto& effect = memory_call->normal;
          const auto snapshots = effect.bits ? effect.inputs & ~std::uint32_t{effect.references}
                                             : memory_call->OperandMask();
          capture(block, static_cast<Id>(i), snapshots & available.core);
          if (memory_call->load_result || effect.bits) returning = &*memory_call;
        }
      }
      // Bind every return independently so disjoint exit values do not
      // have to share a register name or a synthetic join.
      // State publication remains mandatory until the address proof succeeds.
      if (transfer.reads && op.PlainReturn())
        plan[i].left = read(block, convention.result);
      // Faults can observe all reaching writes, including overwritten
      // load destinations. Publication does not itself clobber a register.
      while (effect.observes_state && !dirty.Empty()) {
        const auto reg = dirty.Pop();
        auto demand = Demand::kLive;
        if (computation && op.op == Op::kReturn && reg == convention.result)
          demand = Demand::kReturned;
        // Untouched outputs remain visible in full even if read narrowly.
        const auto width = (replaced & (std::uint32_t{1} << reg))
                               ? terminal->scalar.DemandWidth(reg) : 64u;
        exposed.push_back({read(block, reg), demand, static_cast<std::uint8_t>(width)});
      }
      // Fault-state publication above can materialize a transparent
      // incoming Phi. Borrow it before the kill, never force a new read.
      if (origins && op.op == Op::kCall) {
        for (auto mask = observations; mask; mask &= mask - 1) {
          const auto reg = std::countr_zero(mask);
          before_call[reg] = Slot(block, reg);
        }
      }
      // State observation may have materialized incoming slots. Borrow
      // them before the call kill, without rooting any additional reads.
      if (origins && inputs.reading_call) {
        auto mask = convention.inputs & static_cast<std::uint32_t>(available.core);
        // The dynamic target is already a real SSA read. It need not be
        // an ABI argument slot. Do not force a read for a missing input.
        if (op.register_target && op.left < 32 && plan[i].left > zero)
          mask |= 1u << op.left;
        // Even a lone slot can carry a load made before an aliasing
        // write. Keep its definition until the reading projection can
        // distinguish that observation from a simple assignment.
        for (; mask; mask &= mask - 1) {
          const unsigned reg = std::countr_zero(mask);
          // Do not create a Phi solely to describe a possible argument.
          const auto id = Slot(block, reg);
          if (id == absent || id <= zero) continue;
          snapshots.emplace_back(static_cast<Id>(i), reg, id);
        }
      }
      if (effect.preserved != UINT32_MAX) {
        // Normal return preserves an immutable local only with proof the
        // complete call tree never wrote that saved register. Volatile
        // registers and even saved registers restored from memory expire.
        const auto keep = returning && op.op == Op::kCall
                              ? roles_.PreservedMask() & ~returning->preserved_writes
                              : effect.preserved;
        auto killed = available;
        available.core &= keep;
        killed.core &= ~available.core;
        while (!killed.Empty()) Slot(block, killed.Pop()) = unknown;
      }
      // A fault observes the old version above. On success the new value
      // follows the same Phi and observer rules as a scalar definition.
      auto bind_success = [&](unsigned reg) {
        plan[i].destination = Slot(block, reg) = fresh();
        define(reg);
      };
      if (effect.defines && tracked_.Has(op.dst)) bind_success(op.dst);
      if (origins && plan[i].right > zero && WritebackField(op)) {
        // The old base is already bound. A fault cannot reach this edge.
        // Keep the new version available for subsequent register kills.
        const auto cursor = Slot(block, op.left) = fresh();
        cursor_sites.emplace(cursor, static_cast<Id>(i));
        available.Add(op.left);
      }
      if (track_pairs && PairLoad(op, effect)) {
        // Both components are born only after a successful access. Their
        // register versions are independent even though the site is shared.
        for (auto reg : {op.dst, unsigned(op.memory.second)}) {
          if (reg == roles_.zero || !tracked_.Has(reg)) continue;
          const auto id = Slot(block, reg) = fresh();
          pair_definitions.emplace_back(static_cast<Id>(i), reg, id);
          pair_mask |= 1u << reg;
          available.Add(reg);
        }
      }
      // Result identities are born only on the normal edge.
      if (returning && op.op == Op::kCall && tracked_.Has(convention.result)) {
        plan[i].call_result_bits = returning->load_result ? returning->load_bits : returning->normal.bits;
        if (!returning->load_result)
          plan[i].integer_role = call_role(returning->integers, returning->normal.bits);
        bind_success(convention.result);
      } else if (mode == JoinMode::kStateRegions && layout && !layout->reading_calls.empty() &&
                 op.op == Op::kCall && layout->reading_register < roles_.size &&
                 tracked_.Has(layout->reading_register)) {
        // The call already supplied the entire new state. Capture only
        // its normal-edge observation. Never publish a second register
        // write or infer a scalar signature from this snapshot.
        plan[i].call_result_bits = 64;
        bind_success(layout->reading_register);
        exposed.push_back({plan[i].destination, Demand::kObserved});
      }
      // These are independent observations of the new state. Never
      // forward a pre-call address based on the ABI register class.
      if (observations && op.op == Op::kCall) {
        for (auto mask = observations; mask; mask &= mask - 1) {
          const unsigned reg = std::countr_zero(mask);
          const auto id = Slot(block, reg) = fresh();
          // Only a saved register can carry the optional ABI history.
          // The observation itself is fresh for either register class.
          if (origins && (roles_.PreservedMask() & (1u << reg)) &&
              before_call[reg] != absent && before_call[reg] > zero)
            response_inputs.emplace_back(id, before_call[reg]);
          results.push_back({static_cast<Id>(i), reg, id});
          define(reg);
        }
      }
      return;
    }
    auto& binding = plan[i];
    BindInputs(binding, inputs, [&](unsigned reg) {
      const auto source = read(block, reg);
      if (pair_mask) pair_read(i, reg, source);
      return source;
    });
    if (tracked_.Has(op.dst)) {
      binding.destination = Slot(block, op.dst) = fresh();
      define(op.dst);
    }
  });
  // The local-binding projection emits Phi uses only. Record rows while
  // sealing; the register-fact projection can interleave filter operands.
  // Each pending reachable join has at least one predecessor (including
  // the external entry). Sealing may still discover more rows and inputs.
  uses_.reserve(phis_.size());
  Seal<true>(read);
  // Trace only value dependencies of observable roots. An unobserved cycle
  // cannot constrain local names.
  enum class Storage : std::uint8_t { kLocal, kState, kMirrored };
  struct Value {
    Id first = absent, count = 0, name = 0;
    Demand demand = Demand::kDead;
    Storage storage = Storage::kLocal;
    bool queued : 1 = false;
    bool connected : 1 = false;
    bool entry_phi : 1 = false;
    // Publication belongs to the reaching definition, not its shared
    // variable. A loop's initial load and update may share only a name.
    bool observed : 1 = false;
    bool same_literal : 1 = true;
    bool multiple_definitions : 1 = false;
    bool consumed_once : 1 = false;
    bool base_read : 1 = false;
    bool repeated_base : 1 = false;
    bool overwritten_base : 1 = false;
    bool prior_copy : 1 = false;
    bool copy_lineage : 1 = false;
    bool value_lineage : 1 = false;
    bool read_once : 1 = false;
    bool repeated_read : 1 = false;
    bool forwarded : 1 = false;
    bool concrete_writer : 1 = false;
    bool scaled_word : 1 = false;
    bool stored_word : 1 = false;
    bool wide_read : 1 = false;
    bool paired_response : 1 = false;
    bool updated_reply : 1 = false;
    bool argument_join : 1 = false;
    bool result_input : 1 = false;
    bool joined_reply : 1 = false;
    bool update_input : 1 = false;
    bool joined_update : 1 = false;
    bool other_writer : 1 = false;
    bool loop_response : 1 = false;
    bool seed_writer : 1 = false;
    bool join_candidate : 1 = false;
    bool target_read : 1 = false;
    bool response_seen : 1 = false;
    Role role = Role::kUnknown;
    // A call can define several independent observations. Keep the
    // register on the original SSA value, never on its storage web.
    std::optional<std::uint8_t> auxiliary_response{};
    // An address update at the same site never owns a load result.
    std::optional<artifact::LoadPart> pointer_result{};
  };
  std::pmr::vector<Value> info(count, &memory_);
  // Syntactic uses still need bindings when their bit demand cancels.
  // Stateful callers only need liveness, so allocate masks for signatures only.
  std::pmr::vector<std::uint64_t> needed(computation ? count : 0, &memory_);
  std::pmr::vector<Id> work(&memory_);
  // Demand grows monotonically even on backedges. Coalesce upgrades
  // while a definition is waiting for its operands to be processed.
  InputDemands precision;
  std::uint32_t inputs = 0, wide = 0, referenced = 0;
  bool wide_return = false;
  auto mark = [&](Id id, Demand demand, std::uint64_t bits = UINT64_MAX) {
    if (id <= zero) {
      // An untouched entry reaching RET can still carry all high bits.
      if (id == unknown && demand == Demand::kReturned) wide_return = true;
      return;
    }
    auto& value = info[id];
    const bool newly_observed = demand == Demand::kObserved && !value.observed;
    if (!newly_observed && value.demand >= demand && (!computation || !(bits & ~needed[id]))) return;
    value.observed |= newly_observed;
    value.demand = std::max(value.demand, demand);
    if (computation) needed[id] |= bits;
    if (!value.queued) {
      value.queued = true;
      work.push_back(id);
    }
  };
  auto operands = [&](Id i, std::uint64_t output) {
    const auto& binding = plan[i];
    if (!computation) {
      mark(binding.left, Demand::kLive);
      mark(binding.right, Demand::kLive);
      mark(binding.accumulator, Demand::kLive);
      return;
    }
    const auto& op = *flow_.graph[i].operation;
    const bool branch = Branch(op.op);
    const auto sources = branch ? PredicateInputs(op) : *ScalarTransfer::Describe(op, roles_);
    if (!projection.integer_operands.empty() && !branch)
      RecordIntegerOperands(projection, plan.size(), i, op, roles_, output);
    const auto predicate = branch ? ScalarPredicate(op, roles_, true).edge.demand : 0;
    const Id ids[] = {binding.left, binding.right, binding.accumulator};
    for (unsigned j = 0; j < sources.count; ++j) {
      const auto reg = sources.inputs[j];
      if (reg == roles_.zero) continue;
      const auto bits = branch ? predicate : ScalarTransfer::RequiredBits(op, j, output);
      if (tracked_.Has(reg)) {
        mark(ids[j], Demand::kLive, bits);
      } else {
        const auto bit = std::uint32_t{1} << reg;
        referenced |= bit;
        precision.Observe(reg, bits);
        if (bits) inputs |= bit;
        if (bits > UINT32_MAX) wide |= bit;
      }
    }
  };
  for (const auto& observation : exposed)
    mark(observation.value, mode == JoinMode::kStateRegions ? Demand::kObserved : observation.demand,
         UINT64_MAX >> (64 - observation.width));
  for (const auto& argument : arguments) mark(argument.definition, Demand::kLive);
  for (const auto& result : results) {
    info[result.definition].first = result.site;
    if (observations) info[result.definition].auxiliary_response = result.reg;
    info[result.definition].loop_response = loop_seeds && (loop_seeds & (1u << result.reg));
    info[result.definition].join_candidate = join_candidates && (join_candidates & (1u << result.reg));
  }
  // An entry-block declaration dominates its consumers in physical
  // layout. A reordered region or loop needs independent storage.
  std::uint32_t from_result = 0, to_result = 0;
  graph::DisjointSets webs(count, &memory_);
  for (const auto& [id, site] : cursor_sites) webs.Connect(id, unknown);
  Id entry_end = track_pairs && layout->ranges.empty() && first_[0] == absent &&
                         (layout->points.empty() || layout->points.front().loop == LoopKind::kNone)
                     ? absent : 0;
  for (Id i = 0; i < plan.size(); ++i) {
    if (entry_end == absent && flow_.graph[i].leader) entry_end = i;
    if (origins && flow_.graph[i].operation) {
      const auto& op = *flow_.graph[i].operation;
      if (plan[i].right > zero && op.RegisterMove(roles_.zero)) {
        if (op.dst == layout->reading_register && op.right < roles_.size) {
          if (observations) info[plan[i].right].result_input = true;
          to_result |= 1u << op.right;
        } else if (op.right == layout->reading_register && op.dst < roles_.size) {
          from_result |= 1u << op.dst;
        }
      }
      if (observations && plan[i].left > zero && UpdatesLeftOperand(op)) info[plan[i].left].update_input = true;
    }
    if (plan[i].destination) {
      info[plan[i].destination].first = i;
      if (origins) {
        const auto& op = *flow_.graph[i].operation;
        info[plan[i].destination].pointer_result = detail::PointerResult(op, op.dst, roles_);
        // The primary result already has a definition on the normal
        // edge. It can meet another reply just like an auxiliary sample.
        if (op.op == Op::kCall && plan[i].call_result_bits == 64)
          info[plan[i].destination].join_candidate = true;
      }
      // PC writers emit directly to state. Pin their entire storage web,
      // but retain each SSA identity for unique-origin queries at calls.
      if (origins && flow_.graph[i].operation->op == Op::kRelativeAddress)
        webs.Connect(plan[i].destination, unknown);
      // A dead result does not suppress a faulting access or a flag
      // update. Calls already root their arguments separately.
      const auto& op = *flow_.graph[i].operation;
      if (op.op == Op::kLoad || op.flags || (!computation && op.op == Op::kCall && plan[i].left))
        operands(i, UINT64_MAX);
    } else if (!computation || (flow_.graph[i].operation && Branch(flow_.graph[i].operation->op)))
      operands(i, UINT64_MAX);  // All assignments in a computation are tracked.
  }
  for (const auto& phi : phis_) {
    if (!phi.row.count) continue;
    info[phi.value].first = phi.row.first;
    info[phi.value].count = phi.row.count;
  }
  // A register shuffled both ways can carry the next iteration's input.
  // Split just the external edge from unknown. A bypassed response copy,
  // pair writer or call kill still pins the entire web to machine state.
  const auto feedback = from_result & to_result & convention.inputs & ~observations;
  const auto entry_candidates = state_leaf ? candidates : candidates & feedback;
  if (entry_candidates) {
    for (auto regs = entry_candidates; regs; regs &= regs - 1) {
      const auto id = entry[std::countr_zero(regs)];
      if (id) info[id].entry_phi = true;
    }
  }
  for (const auto& pair : pair_definitions) {
    info[pair.definition].first = pair.site;
    if (origins)
      info[pair.definition].pointer_result =
          detail::PointerResult(*flow_.graph[pair.site].operation, pair.reg, roles_);
    // A component never owns scalar storage. Keep the old state barrier
    // for mixed joins, independently of individual read-site proofs.
    webs.Connect(pair.definition, unknown);
  }
  // Pair lanes and normal-return observations share the same sealed
  // definition identities. Storage grouping cannot change their origins.
  struct ComponentOrigins {
    std::span<const Value> values;
    std::span<const Use> uses;
    bool response_only = false;
    auto size() const { return values.size(); }
    ir::PhiOrigin Origin(Id id) const {
      if (id <= zero || values[id].first == absent) return {};
      if (values[id].count) return {absent, id};
      // One class marker for normal responses. This proves provenance
      // only, never equality of targets, addresses or returned states.
      if (response_only) return values[id].join_candidate ? ir::PhiOrigin{zero} : ir::PhiOrigin{};
      return {id};
    }
    ir::PhiRow Row(Id id) const { return {values[id].first, values[id].count}; }
    ir::PhiOrigin Input(Id offset) const { return Origin(uses[offset].definition); }
  };
  const ComponentOrigins components{info, uses_};
  graph::PhiOriginSearch unique(components, &memory_);
  graph::PhiOriginSearch responses(ComponentOrigins{info, uses_, true}, &memory_);
  // Pair lanes have distinct sealed definitions but no scalar destination
  // in the binding plan. The register selects the lane at that writer.
  const auto pair_lane = [&](Id site, unsigned reg) {
    const auto& load = *flow_.graph[site].operation;
    return load.op == Op::kLoad && load.memory.pair &&
           (reg == load.dst || reg == load.memory.second);
  };
  const auto prior_value = [&](Id prior, unsigned reg) {
    const auto site = info[prior].first;
    const auto& writer = *flow_.graph[site].operation;
    return (plan[site].destination == prior && writer.dst == reg &&
            (writer.PlainScalarRead() || origins->prepared_values.contains(site))) ||
           (track_pairs && pair_lane(site, reg));
  };
  if (!projection.pair_reads.empty()) {
    std::size_t valid = 0;
    for (auto read : projection.pair_reads) {
      const auto definition = unique(components.Origin(read.producer));
      if (definition == absent) continue;
      const auto site = info[definition].first;
      const auto& load = *flow_.graph[site].operation;
      if (!pair_lane(site, read.reg)) continue;
      read.producer = site;
      read.component = load.memory.second == read.reg;
      auto& producer = plan[site];
      producer.capture_pair = site >= entry_end;
      read.declare_snapshot = producer.capture_pair && !producer.named_pair;
      producer.named_pair = true;
      projection.pair_reads[valid++] = read;
    }
    projection.pair_reads.resize(valid);
  }
  while (!work.empty()) {
    const auto id = work.back();
    work.pop_back();
    auto& value = info[id];
    value.queued = false;
    if (value.first == absent) {
      if (cursor_sites.contains(id)) continue;  // Effect operands are already live.
      return {};  // Unsealed predecessor domain.
    }
    if (!value.count) {
      if (value.demand == Demand::kReturned && flow_.graph[value.first].operation->bits != 32)
        wide_return = true;
      operands(value.first, computation ? needed[id] : UINT64_MAX);
      continue;
    }
    const auto row = ir::PhiRow{value.first, value.count}.Inputs(std::span<const Use>(uses_));
    // Every actual response is a writer. A loop bypass can carry a
    // previous iteration through a Phi. Its roots are checked when the
    // storage web is sealed, including unknowns and late backedges.
    bool join = (value.result_input || value.update_input) && value.count > 1 &&
                !value.connected && value.demand != Demand::kObserved;
    if (join) {
      for (const auto& use : row) {
        const auto& input = info[use.definition];
        if (input.auxiliary_response || (input.count && value.update_input)) continue;
        if (input.count || input.first >= plan.size() ||
            flow_.graph[input.first].operation->op != Op::kConstant) {
          join = false;
          break;
        }
      }
    }
    for (const auto& use : row) {
      // Seal places the external edge first. Its unknown value determines
      // demand but must not merge distinct incoming registers into one web.
      // Actual predecessors, including backedges into block zero, still join.
      const bool external = value.entry_phi && &use == row.data() && use.definition == unknown;
      // Observations travel through Phi inputs even after a scalar use
      // joined their names. They stop at definitions, unlike liveness.
      if (value.observed && use.definition > zero && !info[use.definition].observed) {
        if (value.demand == Demand::kObserved)
          exposed.push_back({use.definition, Demand::kObserved});
        mark(use.definition, Demand::kObserved);
      }
      if (value.demand == Demand::kObserved) continue;
      if (!value.connected && !external) {
        auto storage = use.definition;
        if (observations && value.count > 1 && storage > zero) {
          const auto source = unique(components.Origin(storage));
          // An auxiliary response already exists in machine state. At a
          // conflicting join keep the consumer in state, without merging
          // unrelated uses of the response into that mutable storage.
          if (join && info[storage].auxiliary_response)
            info[storage].joined_reply = true;
          else if (source != absent && info[source].auxiliary_response &&
                   unique(components.Origin(id)) != source) {
            // Keep potential response joins connected until all live
            // writers and actual consumers of this web are known.
            if (!info[source].loop_response &&
                (!info[source].join_candidate || responses(components.Origin(id)) == absent))
              storage = unknown;
          }
        }
        webs.Connect(storage, id);
      }
      mark(use.definition, value.demand, computation ? needed[id] : UINT64_MAX);
    }
    value.connected = value.demand != Demand::kObserved;
  }
  // Only live Phi edges can constrain variable names or pin a group.
  auto definition_bits = [&](std::size_t site) {
    return plan[site].DefinitionBits(flow_.graph[site].operation->bits);
  };
  // All live Phi edges are sealed. Storage, naming and final projection
  // share this immutable index without changing individual SSA identities.
  const auto roots = std::move(webs).ReleaseRoots();
  auto web = [&](Id id) -> Value& { return info[roots[id]]; };
  for (const auto& observation : exposed) web(observation.value).storage = Storage::kState;
  if (computation || entry_candidates) {
    for (auto regs = computation ? candidates : entry_candidates; regs; regs &= regs - 1) {
      const auto reg = std::countr_zero(regs);
      if (!entry[reg] || info[entry[reg]].demand == Demand::kDead) continue;
      const auto bit = std::uint32_t{1} << reg;
      web(entry[reg]).storage = Storage::kState;
      // A mirrored entry remains a possible input after promotion.
      web(entry[reg]).same_literal = false;
      if (!computation) continue;
      referenced |= bit;
      precision.Observe(reg, needed[entry[reg]]);
      if (needed[entry[reg]]) inputs |= bit;
      if (needed[entry[reg]] > UINT32_MAX) wide |= bit;
    }
  }
  const bool mirror_leaf = state_leaf && (!computation || (inputs & ~convention.inputs));
  bool indexed_entry = false;
  std::uint32_t seen_fields = 0;
  std::array<Id, 32> fixed_sites;
  // The first external operand of a block-zero Phi is the entry
  // value. Every other unknown (including a call kill) is a veto.
  // Keep this distinction local to reading, after web construction.
  struct EntryOrigins {
    std::span<const Value> info;
    std::span<const Use> uses;
    const RegisterProjection& flow;
    std::span<const ScalarBinding> bindings;
    const RegisterRoles& roles;
    std::span<const LocalRow> locals;
    const decltype(cursor_sites)* address_updates = nullptr;
    // A constant records the instruction computing its final value.
    // It cannot stand for distinct adjustments at a join.
    bool AddressRoot(Id source, bool include_constants) const {
      const auto& value = info[source];
      if (value.count || value.first >= bindings.size()) return false;
      if (value.auxiliary_response || value.pointer_result) return true;
      if (bindings[value.first].destination != source) return false;
      const auto& point = flow.graph[value.first];
      const auto& op = *point.operation;
      if (!include_constants && op.op == Op::kConstant) return false;
      return AddressSelection(op, roles) || detail::DirectBaseSource(op, point.Word(value.first) * 4);
    }
    // BindInputs put the sole logical source in left, including an
    // insertion's old destination. Effect rows do not have a scalar count.
    bool UnaryStep(Id site) const {
      const auto& op = *flow.graph[site].operation;
      return locals[site].count == 1 && !ReadsFlags(op.op);
    }
    auto size() const { return info.size(); }
    ir::PhiRow Row(Id id) const {
      const auto site = info[id].first;
      if (info[id].count) return {site, info[id].count};
      // Virtual single-input rows keep copy/Phi cycles in the same SCC
      // search. Unknown writes and normal call observations have no row.
      if (site == absent || uses.size() >= absent - site) return {};
      const auto& op = *flow.graph[site].operation;
      if (op.bits != 64 || !op.RegisterMove(roles.zero)) return {};
      return {static_cast<Id>(uses.size() + site), 1};
    }
    ir::PhiOrigin Origin(Id source) const {
      if (source <= zero || source == absent) return {};
      const auto& value = info[source];
      if (!value.count && value.first < bindings.size()) {
        const auto& binding = bindings[value.first];
        if (address_updates) {
          if ((binding.destination == source &&
               (UnaryStep(value.first) || detail::LocalIndex(*flow.graph[value.first].operation, roles))) ||
              AddressRoot(source, true)) return {source};
        }
        if (binding.call_result_bits == 64 && binding.destination == source &&
            flow.graph[value.first].operation->op == Op::kCall) return {source};
      }
      if (address_updates && value.first == absent && address_updates->contains(source))
        return {source};
      return {absent, source};
    }
    ir::PhiOrigin Input(Id ordinal) const {
      if (ordinal >= uses.size())
        return Origin(bindings[ordinal - uses.size()].right);
      const auto [source, consumer] = uses[ordinal];
      if (source == unknown && info[consumer].entry_phi && ordinal == info[consumer].first)
        return {consumer};
      return Origin(source);
    }
  };
  const EntryOrigins sealed{info, uses_, flow_, plan, roles_, locals};
  std::optional<graph::PhiOriginSearch<EntryOrigins>> entry_search;
  if ((origins && !projection.local_base_sites.empty()) ||
      (layout && !layout->reading_calls.empty())) {
    auto& entries = entry_search.emplace(sealed, &memory_);
    for (auto mask = candidates & convention.inputs; mask; mask &= mask - 1) {
      const auto id = entry[std::countr_zero(mask)];
      if (id) info[id].entry_phi = true;
    }
    // Address producers and auxiliary observations are terminals only
    // for this query. Keep their SCC results separate from call snapshots.
    auto bases = sealed;
    bases.address_updates = &cursor_sites;
    std::optional<graph::PhiOriginSearch<EntryOrigins>> search;
    using Source = artifact::ReadingCall::BaseSource;
    // Different writers can still compute the same address.
    // Equal addresses require the same sealed root definition and
    // the same modular displacement. This query does
    // not merge the writers of scalar variables or target operands.
    using BaseAddress = std::pair<Id, std::uint64_t>;
    std::pmr::map<BaseAddress, Id> representatives(&memory_);
    std::pmr::vector<BaseAddress> addresses(&memory_);
    struct BaseAddresses {
      const EntryOrigins& origins;
      const decltype(cursor_sites)& cursors;
      decltype(representatives)& ids;
      std::pmr::vector<BaseAddress>& values;
      Id Canonical(BaseAddress address) const {
        auto [it, added] = ids.try_emplace(address, static_cast<Id>(values.size()));
        if (added) values.push_back(address);
        return it->second;
      }
      auto size() const { return origins.size(); }
      Id Site(Id id) const {
        const auto site = origins.info[id].first;
        return site == absent ? cursors.at(id) : site;
      }
      bool Transforms(Id id) const {
        const auto& value = origins.info[id];
        const auto site = value.first;
        if (site == absent) return cursors.contains(id);
        return !value.count && site < origins.bindings.size() &&
               origins.bindings[site].destination == id && origins.UnaryStep(site) &&
               ImmediateAddressStep(*origins.flow.graph[site].operation);
      }
      Id Transform(Id id, Id input) const {
        const auto& op = *origins.flow.graph[Site(id)].operation;
        const auto [root, delta] = values[input];
        if (op.memory.Writeback())
          return Canonical({root, delta + static_cast<std::uint64_t>(op.displacement)});
        return Canonical({root, ScalarTransfer::Evaluate(op, delta, 0)});
      }
      ir::PhiRow Row(Id id) const {
        if (!Transforms(id)) return origins.Row(id);
        const auto site = Site(id);
        if (origins.uses.size() >= absent - site) return {};
        return {static_cast<Id>(origins.uses.size() + site), 1};
      }
      ir::PhiOrigin Input(Id ordinal) const {
        ir::PhiOrigin input;
        if (ordinal >= origins.uses.size()) {
          const auto site = ordinal - origins.uses.size();
          const auto& binding = origins.bindings[site];
          input = origins.Origin(ImmediateAddressStep(*origins.flow.graph[site].operation)
                                     ? binding.left : binding.right);
        } else input = origins.Input(ordinal);
        // The sealed projection already exposes entry values and the
        // primary reply. Preserve the exact SSA identity of each load
        // lane and auxiliary response, even at a shared instruction.
        if (input.join != absent && origins.AddressRoot(input.join, false)) input = {input.join};
        if (input.definition != absent)
          input.definition = Canonical({input.definition, 0});
        return input;
      }
    };
    std::optional<graph::PhiOriginSearch<BaseAddresses>> address_search;
    // Phi/copy search stops at each adjustment. Follow only a unique
    // input definition and retain the original PC and alignment. A
    // pending entry is also a negative result on a loop backedge.
    // Keep the projection site separate from the exported byte offset.
    // Resolving a field use must not enqueue a new historical load.
    struct Adjustment {
      std::optional<Source> source;
      Id producer = absent;  // load, selection, PC or SP anchor in this projection
    };
    std::pmr::map<Id, Adjustment> adjusted(&memory_);
    std::pmr::vector<decltype(adjusted)::iterator> steps(&memory_);
    const auto adjusted_base = [&](Id operand) {
      steps.clear();
      Adjustment result;
      auto& base = result.source;
      if (!search) search.emplace(bases, &memory_);
      std::uint64_t displacement = 0;
      const auto resolve_base = [&](Id input) {
        const auto physical = bases.Origin(input);
        const auto origin = (*search)(physical);
        if (origin != absent || physical.join == absent) return origin;
        // Stop at a proven root. Its displacement belongs below any
        // pending adjustments, including a later live index sample.
        if (!address_search)
          address_search.emplace(BaseAddresses{sealed, cursor_sites, representatives, addresses}, &memory_);
        const auto address = (*address_search)(physical);
        if (address == absent) return absent;
        const auto [root, delta] = addresses[address];
        displacement = delta;
        return root;
      };
      auto id = resolve_base(operand);
      const auto follow = [&](Id input) {
        auto [it, inserted] = adjusted.try_emplace(id);
        if (!inserted) {
          result = it->second;
          return absent;
        }
        steps.push_back(it);
        return resolve_base(input);
      };
      while (id != absent) {
        const auto& value = info[id];
        if (value.count) {
          for (auto mask = candidates & convention.inputs; mask; mask &= mask - 1) {
            const auto reg = std::countr_zero(mask);
            if (entry[reg] == id) {
              base = Source{0, Source::Kind::kEntry, static_cast<std::uint8_t>(reg)};
              break;
            }
          }
          break;
        }
        if (value.first == absent) {
          // The successful-edge definition adjusts the pre-transfer
          // base, even when the same site also produced a data value.
          const auto cursor = cursor_sites.find(id);
          if (cursor == cursor_sites.end()) break;
          id = follow(plan[cursor->second].right);
          continue;
        }
        if (value.first >= plan.size()) break;
        const auto& point = flow_.graph[value.first];
        const auto& op = *point.operation;
        if (auto part = value.pointer_result) {
          result.producer = value.first;
          base = Source{point.Word(value.first) * 4, Source::Kind::kLoad, 0, 0, 0, *part};
          break;
        }
        if (op.op == Op::kCall) {
          base = Source{point.Word(value.first) * 4, Source::Kind::kNormalResponse,
                        value.auxiliary_response.value_or(layout->reading_register)};
          break;
        }
        if (plan[value.first].destination != id) break;
        if (auto selection = AddressSelection(op, roles_)) {
          result.producer = value.first;
          base = Source{point.Word(value.first) * 4, Source::Kind::kSelection};
          base->selection = *selection;
          break;
        }
        if (!bases.UnaryStep(value.first) && !detail::LocalIndex(op, roles_)) {
          base = detail::DirectBaseSource(op, point.Word(value.first) * 4);
          if (base && (base->kind == Source::Kind::kPcRelative ||
                       base->kind == Source::Kind::kStackPointer)) result.producer = value.first;
          break;
        }
        id = follow(plan[value.first].left);
      }
      if (base) {
        base->value += displacement;
        for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
          const auto definition = (*it)->first;
          const bool cursor = info[definition].first == absent;
          const auto site = cursor ? cursor_sites.at(definition) : info[definition].first;
          const auto& point = flow_.graph[site];
          if (cursor) {
            base->value += static_cast<std::uint64_t>(point.operation->displacement);
            if (base->kind == Source::Kind::kConstant)
              base->offset = point.Word(site) * 4;
          } else if (auto index = detail::LocalIndex(*point.operation, roles_)) {
            // One evaluation site per term. Never combine two register
            // observations, even if the physical register is the same.
            if (base->computed_index) {
              result = {};
              break;
            }
            base->computed_index = artifact::EvaluatedIndex{*index, point.Word(site) * 4};
          } else {
            const bool exact = base->kind == Source::Kind::kConstant && !base->computed_index;
            if (!ScalarTransfer::ApplyUnaryStep(*point.operation, base->value, exact)) {
              result = {};
              break;
            }
            if (base->kind == Source::Kind::kConstant)
              base->offset = point.Word(site) * 4;
          }
          (*it)->second = result;
        }
      }
      return result;
    };
    if (origins && layout && !layout->reading_calls.empty()) {
      // A single load and the first lane are mutually exclusive at a site.
      // Both lanes can be demanded independently, in either order.
      using Part = artifact::LoadPart;
      std::pmr::vector<std::array<Id, 2>> load_index(&memory_);
      const auto index_of = [&](std::size_t site, Part part) -> Id& {
        return load_index[site][part == Part::kSecond];
      };
      auto& loads = origins->base_load_sites;
      std::pmr::vector<Id> selections(&memory_);
      std::pmr::vector<bool> queued(&memory_);
      const auto input_source = [&](std::size_t site, Id input, bool address) -> std::optional<Source> {
        if (input <= zero || input == absent) return {};
        const auto [source, producer] = adjusted_base(input);
        if (!source) {
          // The old base may disagree across paths. The unique update
          // still identifies a register sample before the transfer.
          const auto cursor = cursor_sites.find((*search)(bases.Origin(input)));
          if (cursor == cursor_sites.end() || cursor->second == site) return {};
          const auto& point = flow_.graph[cursor->second];
          return Source{point.Word(cursor->second) * 4, Source::Kind::kRegisterAtCalculation,
                        static_cast<std::uint8_t>(point.operation->left), 0,
                        static_cast<std::uint64_t>(point.operation->displacement)};
        }
        if (producer == absent || (source->kind != Source::Kind::kLoad &&
                                   source->kind != Source::Kind::kSelection)) return source;
        if (producer == site) return {};
        if (source->kind == Source::Kind::kSelection) {
          if (queued.empty()) queued.resize(plan.size());
          if (!queued[producer]) {
            queued[producer] = true;
            selections.push_back(producer);
          }
          return source;
        }
        const auto part = source->part;
        if (load_index.empty()) load_index.resize(plan.size(), {absent, absent});
        auto& index = index_of(producer, part);
        if (index == absent) {
          index = static_cast<Id>(loads.size());
          loads.push_back({producer, part});
        }
        loads[index].address |= address;
        return source;
      };
      // A merge before an adjustment can hide the root while all paths
      // still agree on the physical calculation. Unlike the base query,
      // the component query stops even at a full-width register copy.
      const auto observation = [&](std::size_t site, Id input, bool address) -> std::optional<Source> {
        if (auto source = input_source(site, input, address)) return source;
        if (input == absent || input <= zero) return {};
        const auto writer = unique(components.Origin(input));
        if (writer == absent) return {};
        const auto at = info[writer].first;
        if (at >= plan.size() || at == site || plan[at].destination != writer) return {};
        const auto& point = flow_.graph[at];
        const auto& op = *point.operation;
        const bool copy = ScalarTransfer::Copy(op, roles_);
        const auto reg = copy ? op.right : op.left;
        if (reg >= roles_.size || reg == roles_.zero) return {};
        Source result{point.Word(at) * 4, Source::Kind::kRegisterAtCalculation,
                      static_cast<std::uint8_t>(reg)};
        if (copy) return result;
        if (ImmediateAddressStep(op))
          result.value = ScalarTransfer::Evaluate(op, 0, 0);
        else if (auto index = detail::LocalIndex(op, roles_))
          result.computed_index = artifact::EvaluatedIndex{*index, result.offset};
        else return {};
        return result;
      };
      const auto base_source = [&](std::size_t site) -> std::optional<Source> {
        if (!flow_.graph[site].operation || flow_.graph[site].operation->memory.stack) return {};
        const auto input = plan[site].right;
        if (auto source = observation(site, input, true)) return source;
        // A physical register Phi has only same-register inputs. This
        // query stops at copies and arithmetic, so every path must read
        // this register from its most recent normal response. The calls
        // need not agree on a site or on the value returned there.
        if (input != absent && input > zero && info[input].count &&
            responses(components.Origin(input)) != absent)
          return Source{0, Source::Kind::kLatestResponse,
                        static_cast<std::uint8_t>(flow_.graph[site].operation->left)};
        return {};
      };
      for (std::size_t i = 0; i < layout->reading_calls.size(); ++i) {
        const auto& load = layout->reading_calls[i].HistoricalTargetLoad();
        if (!load || load->offset % 4) continue;
        const auto site = load->offset / 4;
        if (site >= plan.size() || flow_.graph[site].Word(site) != site) continue;
        // A conditional historical load does not prove a target on the
        // unconstrained normal-return projection.
        if (layout->reading_calls[i].target_load) plan[site].ObserveFieldAddress(load->part);
        if (auto source = base_source(site)) origins->target_bases.emplace_back(i, *source);
      }
      // Both queues can grow during either query. A selection operand
      // describes a pre-write value, not an unconditional pointer use.
      std::size_t next_load = 0, next_selection = 0;
      while (next_load < loads.size() || next_selection < selections.size()) {
        if (next_load < loads.size()) {
          const auto source = base_source(loads[next_load].site);
          loads[next_load++].source = source;
          continue;
        }
        const auto site = selections[next_selection++];
        const auto left = observation(site, plan[site].left, false);
        const auto right = observation(site, plan[site].right, false);
        // A flag writer may be identifiable even if neither data input is.
        origins->base_selections.push_back({flow_.graph[site].Word(site) * 4, left, right});
      }
      std::pmr::vector<bool> single_definitions(&memory_);
      const auto single = [&](std::size_t site) {
        if (single_definitions.empty()) MarkSingleDefinitions(single_definitions);
        return site < single_definitions.size() && single_definitions[site];
      };
      // A prepared slot can be a complete constant or rebased address
      // even when the writer reads mutable state. Resolve the physical
      // writer separately from its value. Do not enqueue historical
      // loads or turn an observed slot into a formal argument.
      const auto prepare = [&](Id writer, bool history) {
        if (writer == absent) return;
        const auto site = info[writer].first;
        if (site >= plan.size() || plan[site].destination != writer) return;
        const auto& op = *flow_.graph[site].operation;
        // Direct literals already have a renderer at argument sites.
        // History also needs them to nominate a normal-edge observation.
        if (!bases.UnaryStep(site) && !ScalarTransfer::Copy(op, roles_) &&
            !(history && (op.op == Op::kConstant || op.op == Op::kRelativeAddress ||
                          op.DerivesFrameAddress()))) return;
        const auto [source, producer] = adjusted_base(writer);
        if (source) ReadingOrigins::PrepareValue(origins->prepared_values, site, *source, producer, single);
      };
      for (const auto& slot : snapshots) {
        if (convention.inputs & (1u << slot.reg))
          prepare(unique(components.Origin(slot.definition)), false);
      }
      for (auto& [response, prior] : response_inputs) {
        // Resolve the pre-call writer once, before following copies to
        // compute its value. A join of distinct writers ends the chain.
        if (info[prior].count) {
          const auto writer = unique(components.Origin(prior));
          if (writer == absent || info[writer].first >= info[response].first) continue;
          prior = writer;
        }
        if (!info[prior].auxiliary_response && info[prior].first < info[response].first)
          prepare(prior, true);
      }
      // Follow only the published, unique load edges. Cache shared suffixes
      // and failures alike. A revisit during the walk sees a failed root.
      if (!origins->target_bases.empty() && !snapshots.empty()) {
        // Sources are stable after both discovery queues have drained.
        // An engaged null pointer caches a failed walk, including cycles.
        std::pmr::vector<std::optional<const Source*>> roots(loads.size(), &memory_);
        const auto load_of = [&](const Source& source) -> Id {
          if (source.kind != Source::Kind::kLoad) return absent;
          const auto site = source.offset / 4;
          if (site >= load_index.size() || flow_.graph[site].Word(site) != site) return absent;
          return index_of(site, source.part);
        };
        // Each published load has at most one base load. On this projection
        // postdominance is membership of the unique chain to a terminal.
        // Build the reverse index only for a nontrivial ancestry query.
        struct LoadParents {
          std::span<const ReadingOrigins::BaseLoad> nodes;
          const decltype(load_of)& lookup;
          auto Size() const { return nodes.size(); }
          bool Valid(Id) const { return true; }
          std::size_t Count(Id i) const {
            return nodes[i].source && lookup(*nodes[i].source) != absent;
          }
          graph::BlockId Target(Id i, std::size_t) const { return {lookup(*nodes[i].source)}; }
        };
        std::optional<graph::DominatorResult> ancestry;
        const auto on_chain = [&](Id pointer, Id base) {
          if (pointer == base) return true;
          if (!ancestry) ancestry = graph::BuildPostdominators(LoadParents{loads, load_of});
          const auto* tree = std::get_if<graph::DominatorTree>(&*ancestry);
          return tree && tree->Dominates({pointer}, {base});
        };
        std::pmr::vector<Id> path(&memory_);
        const auto root_of = [&](const Source* source) {
          path.clear();
          const Source* root = nullptr;
          while (source && source->kind == Source::Kind::kLoad) {
            const auto index = load_of(*source);
            if (index == absent) break;
            if (roots[index]) {
              root = *roots[index];
              break;
            }
            roots[index] = nullptr;
            path.push_back(index);
            source = loads[index].source ? &*loads[index].source : nullptr;
          }
          if (source && (source->kind == Source::Kind::kEntry || source->kind == Source::Kind::kNormalResponse))
            root = source;
          for (auto index : path) roots[index] = root;
          return root;
        };
        // Coalesce snapshots by instruction. Physical offsets may be
        // reordered in the projection. Never force an additional SSA read.
        auto& targets = origins->target_bases;
        for (auto rest = std::span(snapshots); !rest.empty();) {
          const auto site = rest.front().site;
          const auto offset = flow_.graph[site].Word(site) * 4;
          auto end = std::ranges::find_if(rest, [site](const auto& slot) { return slot.site != site; });
          const auto group = rest.first(end - rest.begin());
          rest = rest.subspan(group.size());
          auto position = [&](const auto& target) { return layout->reading_calls[target.call].offset; };
          auto target = std::ranges::lower_bound(targets, offset, {}, position);
          if (target == targets.end() || position(*target) != offset) continue;
          // A conditional load only supplies history. It cannot establish
          // a connection to the current pre-transfer register snapshot.
          if (!layout->reading_calls[target->call].target_load) continue;
          if (const auto base = load_of(target->source); base != absent) {
            for (const auto& slot : group) {
              const auto bit = std::uint32_t{1} << slot.reg;
              if (!(bit & convention.inputs)) continue;
              const auto id = (*search)(bases.Origin(slot.definition));
              if (id == absent || !info[id].pointer_result) continue;
              const std::size_t site = info[id].first;
              const auto part = *info[id].pointer_result;
              if (site >= load_index.size()) continue;
              const auto index = index_of(site, part);
              if (index == absent || !single(site) || !on_chain(index, base)) continue;
              // At most one observation per input register. Coalesce
              // copies, but never the two results of a paired read.
              auto& retained = target->retained;
              const auto prior = std::ranges::find_if(retained, [&](const auto& record) {
                return record.offset == site * 4 && record.part == part;
              });
              if (prior == retained.end()) retained.push_back({site * 4, part, bit});
              else prior->slots |= bit;
            }
          }
          const auto* root = root_of(&target->source);
          if (!root) continue;
          const auto reg = root->reg;
          artifact::ReadingCall::TargetRoot evidence{reg, 0};
          if (root->kind == Source::Kind::kNormalResponse) {
            const auto producer = root->offset / 4;
            if (!single(producer) || flow_.graph[producer].operation->op != Op::kCall) continue;
            evidence.response_offset = root->offset;
          } else if (reg >= entry.size() || !entry[reg]) continue;
          for (const auto& slot : group) {
            const auto bit = std::uint32_t{1} << slot.reg;
            if (!(bit & convention.inputs)) continue;
            if (evidence.response_offset) {
              // The address may be adjusted. The observed input must
              // still be the original full-width response register.
              const auto id = (*search)(bases.Origin(slot.definition));
              if (id == absent || info[id].count || info[id].first != root->offset / 4 ||
                  info[id].auxiliary_response.value_or(layout->reading_register) != reg) continue;
            } else if (entries(sealed.Origin(slot.definition)) != entry[reg]) continue;
            evidence.slots |= bit;
          }
          if (evidence.slots) target->root = evidence;
        }
      }
      // Resolve uses while the sealed SSA names still distinguish loads
      // from copies, merged storage and post-call register observations.
      if (!loads.empty()) {
        for (const auto site : projection.local_base_sites) {
          const auto& op = *flow_.graph[site].operation;
          if (!op.ReadingFieldAccess() && !WritebackField(op)) continue;
          const auto [source, producer] = adjusted_base(plan[site].right);
          if (producer >= load_index.size() || source->kind != Source::Kind::kLoad ||
              index_of(producer, source->part) == absent) continue;
          auto& load = loads[index_of(producer, source->part)];
          auto index = detail::PhysicalIndex(op, roles_);
          if (!index) continue;
          std::optional<std::size_t> index_offset;
          if (const auto& term = source->computed_index) {
            if (index->width) continue;
            index = term->index;
            index_offset = term->offset;
          }
          const auto definition = flow_.graph[producer].Word(producer) * 4;
          const auto offset = flow_.graph[site].Word(site) * 4;
          // Keep each event independently of fixed-field coalescing. The
          // same register at different sites need not hold the same index.
          const auto& demand = load_index[site];
          const auto address = [&](Id id) { return id != absent && loads[id].address; };
          const bool valid = detail::VisitReadingMembers(op, {address(demand[0]), address(demand[1])},
              [&](const artifact::AddressMember& field) {
                load.accesses.push_back({definition, offset, field, *index, index_offset});
                if (!index->width) load.pointee.push_back(field);
              }, std::bit_cast<std::int64_t>(source->value));
          if (!valid && !index->width) load.valid = false;
        }
        for (auto& load : loads)
          if (!load.valid || !detail::CoalesceDirect(load.pointee, detail::MemberAnchor::kInterior))
            load.pointee.clear();
      }
    }
    // A physical base is an address even if the cursor advances or the
    // subscript stride does not justify an array. A computed register
    // sum, however, does not distinguish its addends' roles.
    const auto observe_base = [&](Id id) {
      const auto [base, producer] = adjusted_base(id);
      if (base && base->kind == Source::Kind::kLoad && !base->computed_index &&
          producer < plan.size())
        plan[producer].ObserveFieldAddress(base->part);
      return base;
    };
    auto from_entry = [&](Id id, unsigned reg) {
      return reg < entry.size() && entry[reg] && info[entry[reg]].entry_phi &&
             id > zero && entries({absent, id}) == entry[reg];
    };
    for (const auto& [response, prior] : response_inputs) {
      const auto& value = info[prior];
      if (value.auxiliary_response) {
        info[response].value_lineage = value.value_lineage;
        if (value.copy_lineage) {
          info[response].copy_lineage = true;
          web(response).prior_copy = true;
        }
        continue;
      }
      // Even one use can benefit from a conditional origin. Carry
      // this hint on the response itself, never across a storage web.
      if (value.count || value.first >= plan.size()) continue;
      if (value.first < info[response].first)
        info[response].value_lineage = prior_value(prior, *info[response].auxiliary_response);
      if (value.demand == Demand::kDead) continue;
      const auto& move = *flow_.graph[value.first].operation;
      if (!move.RegisterMove(roles_.zero) || move.dst == move.right) continue;
      info[response].copy_lineage = true;
      web(response).prior_copy = true;
      auto& binding = plan[value.first];
      if (move.bits == 64 && from_entry(binding.right, move.right))
        binding.entry_object = move.right + 1;
    }
    // A dereference identifies the loaded value as an address. This
    // applies equally to a register-relative field and an SP slot.
    // Use the reaching definition at the base read, never the last store
    // to this displacement. Opaque calls have already killed old values.
    for (const auto site : projection.local_base_sites) {
      // A joined base can still have a unique index. Validate each
      // operand independently before resolving the base's storage.
      const auto& access = *flow_.graph[site].operation;
      const bool indexed = access.DynamicMemoryOffset(roles_.zero);
      if (origins && indexed) {
        plan[site].entry_subscript = from_entry(plan[site].accumulator, access.right);
        if (access.op == Op::kStore && access.GeneralData())
          plan[site].entry_store_data = from_entry(plan[site].left, access.dst);
      }
      const auto id = plan[site].right;
      // The pre-transfer SSA input owns the access. AccessDisplacement
      // includes the update for pre-index only, independently of the
      // successful-edge definition used by subsequent operations.
      if (origins && id > zero && (access.ReadingFieldAccess() || WritebackField(access))) {
        auto origin = entries({absent, id});
        if (origin == absent) {
          auto base = observe_base(id);
          if (base && base->kind == Source::Kind::kEntry && !base->computed_index) {
            const auto delta = std::bit_cast<std::int64_t>(base->value);
            const auto offset = ir::MemoryRange::Shift(access.AccessDisplacement(), delta);
            // Indexed accesses retain their live subscript. Only the
            // constant part of their base belongs to the entry view.
            if (indexed || (offset && ir::MemoryRange::Project(*offset, access.TransferSequence()))) {
              origin = entry[base->reg];
              // A byte index still consumes the entry address. Only a
              // representable field or array needs a layout displacement.
              if (delta && (!indexed || detail::ReadingIndexStride(access, roles_)))
                origins->entry_deltas.emplace(site, delta);
            }
          }
        }
        if (origin != absent) {
          for (auto mask = candidates & convention.inputs; mask; mask &= mask - 1) {
            const auto reg = std::countr_zero(mask);
            if (entry[reg] != origin) continue;
            plan[site].entry_object = reg + 1;
            const auto bit = std::uint32_t{1} << reg;
            // Capture the original SSA base before presentation selects
            // a record or an array. No shape or alias promise is implied.
            if (access.ReadsMemory()) origins->entry_bases.reads |= bit;
            if (access.WritesMemory()) origins->entry_bases.writes |= bit;
            if (indexed) {
              origins->entry_bases.indexed |= bit;
              indexed_entry = true;
              break;
            }
            origins->record_bases |= access.memory.pair ? bit : (seen_fields & bit);
            fixed_sites[reg] = site;
            seen_fields |= bit;
            break;
          }
        }
      }
      if (access.memory.Writeback() && !access.PlainFieldPair()) continue;
      if (observations && id > zero) {
        auto& group = web(id);
        // The two fields are uses of this SSA base, not a forwarding
        // relationship. A later response in the same register is distinct.
        group.repeated_base |= group.base_read || (origins && PairedFields(access));
        // A cursor load consumes the response address before replacing
        // the same register. Keep the new value and the base distinct.
        group.overwritten_base |= info[id].auxiliary_response && access.ScalarOffsetRead() &&
                                  access.memory.bits == 64 && access.left == access.dst;
        group.base_read = true;
      }
      if (id <= zero || info[id].count || info[id].first == absent) continue;
      const auto source = info[id].first;
      const auto& load = *flow_.graph[source].operation;
      // Follow the actual address use back to its addends. A load and
      // an independent response can both be single-use. Name their
      // definitions without assigning either operand a pointer type.
      if (origins && observations && AddressSum(load) && plan[source].destination == id) {
        auto expose = [&](Id read, Id response) {
          if (read <= zero || response <= zero || !info[response].auxiliary_response ||
              info[read].count || info[read].first >= plan.size()) return;
          const auto site = info[read].first;
          const auto& producer = *flow_.graph[site].operation;
          if (plan[site].destination != read || !producer.ScalarOffsetRead() ||
              producer.memory.bits != 64) return;
          web(response).forwarded = true;
          const auto base = plan[site].right;
          if (base > zero && info[base].auxiliary_response) web(base).forwarded = true;
          web(read).storage = Storage::kMirrored;
          web(id).storage = Storage::kMirrored;
        };
        expose(plan[source].left, plan[source].right);
        expose(plan[source].right, plan[source].left);
      }
      if (!load.ScalarOffsetRead() || load.memory.bits != 64 ||
          !(access.PlainScalarTransfer() || (origins && access.ReadingFieldAccess())))
        continue;
      auto& group = web(id);
      if (group.storage == Storage::kState) group.storage = Storage::kMirrored;
      plan[source].repeated_address |= plan[source].loaded_address;
      plan[source].loaded_address = true;
    }
    // Keep proven entry fields for layout validation. Other cursor
    // observations cannot contribute to local or response naming.
    if (extra_writebacks)
      std::erase_if(projection.local_base_sites, [&](Id site) {
        const auto& op = *flow_.graph[site].operation;
        return op.memory.Writeback() && !op.PlainFieldPair() && !plan[site].entry_object;
      });
  }
  if (mirror_leaf || mode == JoinMode::kStateRegions) {
    // A single consumer can reuse an existing local through a copy, or a
    // literal factor through a multiply. This only nominates the value.
    // PlanValueReuse checks immutable storage after all Phi writers join.
    std::optional<bool> permits_initializer;
    auto can_initialize = [&] {
      // A jump past a declaration forces prologue storage. In that
      // layout neither a single-writer substitution nor a local response
      // name is guaranteed. Do not promote a single use on that basis.
      if (!permits_initializer)
        permits_initializer = std::ranges::none_of(layout->points,
            [](const auto& point) { return point.label; });
      return *permits_initializer;
    };
    auto reuse_input = [&](Id id, bool factor) {
      const auto& value = info[id];
      if (value.count || value.first == absent) return false;
      const auto& op = *flow_.graph[value.first].operation;
      if (op.op == Op::kConstant) {
        if (!factor || op.symbolic_pc) return false;
        return can_initialize();
      }
      if (!op.RegisterMove(roles_.zero)) return false;
      const auto input = plan[value.first].right;
      return input > zero && web(input).storage != Storage::kState &&
             !info[input].count && info[input].first != absent &&
             definition_bits(info[input].first) == op.bits;
    };
    // Reuse the drained demand queue for shared arithmetic slices. A
    // memory observation can be named, but is never traversed or replayed.
    auto name_input = [&](Id id, bool arithmetic_only = false) {
      if (id <= zero) return;
      auto& value = info[id];
      // A secondary observation belongs to the call's normal edge. Its
      // producer has no scalar destination for this register. Nominate the
      // observation itself, never a pre-call definition or a Phi input.
      if (arithmetic_only && value.auxiliary_response && !value.count) {
        web(id).forwarded = true;
        return;
      }
      if (value.count || value.queued || value.first == absent || value.demand == Demand::kDead ||
          plan[value.first].destination != id) return;
      const auto& source = *flow_.graph[value.first].operation;
      if (arithmetic_only && (source.op == Op::kLoad || source.op == Op::kConstant ||
                              source.RegisterMove(roles_.zero))) return;
      if (!source.GeneralData() || source.symbolic_pc) return;
      // Only FlagOperands can have bound a live integer destination for
      // this flag writer. Name that result at its original instruction,
      // including intermediate definitions in a shared arithmetic slice.
      if (source.flags) {
        if (!origins || layout->open_call_base || !can_initialize()) return;
      } else if (source.op == Op::kLoad ? !source.PlainScalarTransfer() : !locals[value.first]) {
        return;
      }
      auto& group = web(id);
      if (group.storage == Storage::kState) group.storage = Storage::kMirrored;
      value.queued = true;
      work.push_back(id);
    };
    auto name_operands = [&](const ScalarBinding& binding) {
      name_input(binding.left, true);
      name_input(binding.right, true);
      name_input(binding.accumulator, true);
    };
    // Mirror only live internal uses, never an observation or Phi edge alone.
    auto consume = [&](Id id, bool require_name = false, bool factor = false,
                       const Operation* left = nullptr) {
      if (id <= zero) return;
      auto& group = web(id);
      // Count real operand occurrences, never state exposure or Phi edges.
      // A response join can also feed repeated scalar operands.
      if (observations) {
        group.repeated_read |= group.read_once;
        group.read_once = true;
      }
      // Reuse the sealed group lookup, including after it was promoted.
      // Any unclassified reader, index or address can observe the high half.
      if (observe_words && !group.wide_read) {
        if (left && left->op == Op::kUnsignedField && left->bits == 64 &&
            !left->field.source && left->field.destination &&
            ScalarTransfer::RequiredBits(*left, 0, UINT64_MAX) == UINT32_MAX)
          group.scaled_word = true;
        else if (left && left->op == Op::kStore && left->memory.bits == 32 &&
                 left->PlainScalarTransfer())
          group.stored_word = true;
        else group.wide_read = true;
      }
      if (group.storage != Storage::kState) return;
      // A single use of an already observable register would introduce a
      // redundant declaration plus a second assignment in a reading view.
      if (layout && !layout->reading_calls.empty() && !group.consumed_once && !require_name &&
          !reuse_input(id, factor)) {
        group.consumed_once = true;
        return;
      }
      group.storage = Storage::kMirrored;
    };
    for (std::size_t i = 0; i < plan.size(); ++i) {
      const auto& binding = plan[i];
      if (binding.destination && info[binding.destination].demand == Demand::kDead) {
        const auto& op = *flow_.graph[i].operation;
        if (op.op != Op::kLoad && !op.flags) continue;
      }
      // A destructive compare has another reader: the following condition
      // needs the input before Rd was replaced. Name that reaching value
      // through the same web. PredicateCursor still checks its lifetime.
      if (!flow_.graph[i].operation) continue;
      const auto& op = *flow_.graph[i].operation;
      if (observations && binding.destination) {
        auto& group = web(binding.destination);
        group.concrete_writer = true;
        const bool update = UpdatesLeftOperand(op);
        const auto bit = op.dst < 32 ? 1u << op.dst : 0u;
        const bool scalar = (scalar_seeds & bit) && (op.bits == 32 || op.bits == 64);
        const bool seed = (loop_seeds & bit) &&
            (((op.bits == 64 || scalar) && op.RegisterMove(roles_.zero)) ||
             (scalar && op.op == Op::kConstant && !op.symbolic_pc) ||
             (scalar && op.op == Op::kUnsignedField && op.bits == 64 &&
              !op.field.source && op.field.destination) ||
             OffsetBase(op) || (update && !op.flags));
        group.seed_writer |= seed;
        group.other_writer |= !seed && op.op != Op::kConstant && !update;
      }
      const auto direct_definition = [&](Id id) -> const ScalarBinding* {
        const auto& value = info[id];
        if (value.count || value.first >= plan.size() || plan[value.first].destination != id)
          return nullptr;
        return &plan[value.first];
      };
      // A scalar copy out of the current frame is a use of the loaded
      // bytes, not of the slot. Name the exact SSA input even across a
      // label. Placement handles its scope and state publication. Never
      // coalesce separate reads by offset or assume a stable SP at calls.
      if (origins && !layout->open_call_base && op.op == Op::kStore &&
          op.PlainFieldTransfer() && binding.left > zero && direct_definition(binding.left)) {
        const auto& load = *flow_.graph[info[binding.left].first].operation;
        if (load.StackOffsetRead() && load.memory.bits == op.memory.bits) {
          name_input(binding.left);
        }
      }
      // Combine two loads or a load and the primary normal-edge observation.
      // Naming both inputs and their result preserves each effect point,
      // even if the computation overwrites one input before a writeback.
      bool response_pair = false;
      if (origins && binding.left > zero && binding.right > zero &&
          binding.left != binding.right && !op.immediate && !op.flags &&
          op.GeneralData() && !op.AccessesMemory()) {
        const auto* left = direct_definition(binding.left);
        const auto* right = direct_definition(binding.right);
        if (left && right) {
          const bool a = flow_.graph[info[binding.left].first].operation->ScalarOffsetRead();
          const bool b = flow_.graph[info[binding.right].first].operation->ScalarOffsetRead();
          const bool reply = !layout->open_call_base &&
              ((a && right->call_result_bits) || (b && left->call_result_bits));
          if (((a && b) || reply) && can_initialize() && locals[i]) {
            response_pair = reply;
            name_input(binding.left);
            name_input(binding.right);
            name_input(binding.destination);
          }
        }
      }
      // Unrolling can leave just one arithmetic use between normal
      // returns. Keep the response full-width even for a word consumer.
      // A mixed Phi or a local overwrite is not a unique response.
      if (scalar_seeds && !op.immediate &&
          ((op.bits == 64 && ((op.flags && op.op == Op::kSub) || AddressSum(op))) ||
           (op.bits == 32 && op.GeneralData() && (op.op == Op::kAdd || op.op == Op::kSub)))) {
        for (const auto input : {binding.left, binding.right}) {
          if (input <= zero) continue;
          const auto source = unique(components.Origin(input));
          if (source != absent && info[source].loop_response)
            web(input).forwarded = true;
        }
      }
      // The condition and the flag effect can share both snapshots even
      // when SUBS overwrites only one operand, or CMP has no destination.
      // Do not guess a consumer here. PredicateProof verifies the actual
      // reader, intervening writes and visibility after storage placement.
      if (origins && !layout->open_call_base && detail::HasPredicateOperands(op, true)) {
        for (const Id input : {binding.left, binding.right}) {
          if (input > zero && direct_definition(input) &&
              flow_.graph[info[input].first].operation->ScalarOffsetRead() && can_initialize())
            name_input(input);
        }
      }
      // A shift published directly to state may have no local destination.
      // Its input definitions are still independently reusable.
      if (origins && !op.immediate && op.GeneralData() &&
          (op.op == Op::kLsl || op.op == Op::kLsr || op.op == Op::kAsr || op.op == Op::kRor) &&
          (binding.left > zero || binding.right > zero) && can_initialize()) {
        name_input(binding.destination);
        name_input(binding.left);
        name_input(binding.right);
      }
      const bool compare = layout && !layout->reading_calls.empty() && op.flags &&
          op.op == Op::kSub && op.dst != roles_.zero && !op.distance &&
          !op.left_extension.width && !op.right_extension.width &&
          i + 1 < plan.size() && !flow_.graph[i + 1].leader && flow_.graph[i + 1].operation &&
          flow_.graph[i + 1].operation->op == Op::kConditional;
      const bool multiply = op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub;
      // A scaled operand can be a fresh observation of the same slot on
      // each use. Preserve its SSA identity, never forward by displacement.
      if (origins && !op.immediate && !op.flags && op.GeneralData() &&
          (multiply || ((op.op == Op::kAdd || op.op == Op::kSub) && op.distance))) {
        const auto stack_input = [&](Id id) {
          if (id <= zero) return false;
          const auto& value = info[id];
          return !value.count && value.first < plan.size() &&
                 plan[value.first].destination == id &&
                 flow_.graph[value.first].operation->StackOffsetRead();
        };
        if ((stack_input(binding.right) || (multiply && stack_input(binding.left))) &&
            can_initialize()) {
          name_input(binding.left);
          name_input(binding.right);
          name_input(binding.accumulator);
          name_input(binding.destination);
        }
      }
      const bool scale = op.op == Op::kUnsignedField && op.bits == 64 &&
                         !op.field.source && op.field.destination;
      // Expose the word boundary before a wide scale. Keep arithmetic
      // wraparound and faulting loads at their original evaluation sites.
      bool scaled_input = false;
      if (scale && layout && !layout->reading_calls.empty() && binding.left > zero) {
        const auto& input = info[binding.left];
        if (!input.count && input.first != absent) {
          const auto& source = *flow_.graph[input.first].operation;
          const bool word_load = source.op == Op::kLoad && source.PlainScalarTransfer() &&
                                 source.memory.bits == 32;
          const bool arithmetic = op.field.width >= 32 && !source.AccessesMemory() &&
                                  source.GeneralData() && source.op != Op::kConstant &&
                                  !source.RegisterMove(roles_.zero);
          scaled_input = source.bits == 32 && (word_load || arithmetic);
        }
      }
      // A loop counter can have just one syntactic use. Its prior value
      // drives the flags, while the updated value feeds the next iteration.
      // Only a live, sealed Phi sharing storage with the write proves the
      // recurrence. Unknown roots are pinned to machine state below.
      if (origins && op.flags && op.immediate && UpdatesLeftOperand(op) &&
          binding.left > zero && binding.destination > zero &&
          info[binding.left].count && info[binding.left].connected &&
          roots[binding.left] == roots[binding.destination]) {
        auto& counter = web(binding.left);
        if (counter.storage == Storage::kState) counter.storage = Storage::kMirrored;
      }
      // A transparent Phi can separate a guarded update from its call.
      // Follow the sealed origin, never the register number. A label may
      // require prologue storage, but the observation stays on the normal
      // edge. Mixed writers and unknown inputs cannot supply this proof.
      if (origins && observations && binding.left > zero && UpdatesLeftOperand(op)) {
        const auto source = unique(components.Origin(binding.left));
        // Distinct calls can meet before a guard or a loop header.
        // Prove the class of every incoming definition, not equality
        // of the returned values. Each normal edge writes its own value.
        const bool joined = source == absent && info[binding.left].count &&
                            responses(components.Origin(binding.left)) != absent;
        if (joined || (source != absent && info[source].auxiliary_response)) {
          web(binding.left).joined_update |= joined;
          web(binding.left).forwarded = true;
          // Join the *updated* value with its initializer, never the reply.
          // The consuming move can precede this update in a loop header.
          if (binding.destination) {
            auto& result = web(binding.destination);
            result.updated_reply = true;
            if (result.argument_join) result.storage = Storage::kMirrored;
          }
        }
      }
      bool target = false;
      if (op.register_target && binding.left > zero &&
          (op.op == Op::kCall || op.op == Op::kTailCall) && layout &&
          !layout->reading_calls.empty() && !layout->open_call_base) {
        // Nominate the sealed web, including transparent Phi edges.
        // An immutable target requires a single writer. A loop-carried
        // target must be assigned again on each normal return.
        if (observations) {
          auto& target = web(binding.left);
          target.target_read = target.forwarded = true;
        }
        const auto& input = info[binding.left];
        if (!input.count && input.first != absent && can_initialize()) {
          const auto& source = *flow_.graph[input.first].operation;
          target = source.op == Op::kLoad && source.PlainScalarTransfer() &&
                   source.memory.bits == 64 && !source.memory.discard_result;
          if (target && source.ScalarOffsetRead())
            plan[input.first].loaded_address = true;
          target |= plan[input.first].call_result_bits == 64;
        }
      }
      // A calculation combining a normal-edge register snapshot and a
      // stack read needs both origins. Keep the read at its effect point.
      if (!response_pair && layout && !layout->reading_calls.empty() && !layout->open_call_base &&
          binding.left > zero && binding.right > zero && !op.AccessesMemory() &&
          (op.left == layout->reading_register || op.right == layout->reading_register)) {
        const auto& a = info[binding.left];
        const auto& b = info[binding.right];
        if (!a.count && !b.count && a.first != absent && b.first != absent) {
          // Two independent reads of the same normal-edge state. An
          // intervening definition or a Phi cannot supply this witness.
          if (a.first == b.first && plan[a.first].call_result_bits &&
              a.auxiliary_response.has_value() != b.auxiliary_response.has_value() && can_initialize()) {
            web(a.auxiliary_response ? binding.left : binding.right).paired_response = true;
            response_pair = true;
          }
          response_pair |=
              ((plan[a.first].call_result_bits && flow_.graph[b.first].operation->StackOffsetRead()) ||
               (plan[b.first].call_result_bits && flow_.graph[a.first].operation->StackOffsetRead())) &&
              can_initialize();
        }
      }
      // A store publishes its reaching value, including an observation
      // narrowed or transformed before the write. Match the definition,
      // never the register number or a snapshot from another return.
      bool response_store = false;
      if (origins && op.op == Op::kStore && op.PlainScalarTransfer() &&
          binding.left > zero && !layout->open_call_base) {
        if (const auto* source = direct_definition(binding.left)) {
          const auto& producer = *flow_.graph[info[binding.left].first].operation;
          if (source->call_result_bits) {
            response_store = can_initialize();
          } else if (producer.op == Op::kConstant && op.memory.Indexed()) {
            // Keep the fill value next to its subscript. PlanValueReuse
            // still requires an immutable, non-symbolic literal.
            if (can_initialize()) name_input(binding.left);
          } else if (producer.ScalarOffsetRead()) {
            // SSA identifies the value, independent of either address
            // class. Even identical offsets can straddle an aliasing write.
            if (can_initialize()) name_input(binding.left);
          } else if (producer.flags) {
            name_input(binding.left);
          } else if (producer.GeneralData() && !producer.AccessesMemory()) {
            // Trace the stored calculation to each actual read, including
            // a register overwritten by the calculation. No equality of
            // addresses or continuity of memory across calls is required.
            for (const Id input : {source->left, source->right, source->accumulator}) {
              if (input <= zero) continue;
              const auto* definition = direct_definition(input);
              if (!definition) continue;
              const auto& operand = *flow_.graph[info[input].first].operation;
              if (!(operand.ScalarOffsetRead() || operand.flags || definition->call_result_bits) ||
                  !can_initialize()) continue;
              if (definition->call_result_bits) {
                // The normal edge already supplied the register. Give its
                // value a name without publishing a new architectural write.
                auto& result = web(input);
                if (result.storage == Storage::kState) result.storage = Storage::kMirrored;
              } else {
                name_input(input);
              }
              name_input(binding.left);
              if (!producer.immediate && source->right > zero && direct_definition(source->right) &&
                  flow_.graph[info[source->right].first].operation->op == Op::kConstant)
                name_input(source->right);
            }
          }
        }
      }
      consume(binding.left, target || scaled_input || response_pair || response_store ||
              (compare && op.dst == op.left), multiply, &op);
      // A shuffle can overwrite the response register before the next
      // call. Tie the copy to its actual normal-edge producer even when
      // it is the only use. Never carry an observation across a Phi.
      bool response_copy = false;
      // The visible write to an ABI input slot is meaningful even when
      // the next callback has no known prototype. Do not publish a
      // parameter fact or substitute the value from before the call.
      if (observations && binding.right > zero && op.RegisterMove(roles_.zero) &&
          op.dst != op.right && op.dst < roles_.size && (convention.inputs & (1u << op.dst))) {
        auto& source = web(binding.right);
        if (source.prior_copy) source.forwarded = true;
        // A response moved into the result slot must be distinguished
        // from values saved before cleanup. The move is not ABI proof.
        if (origins && op.dst == layout->reading_register) {
          const auto writer = unique(components.Origin(binding.right));
          if (writer != absent && info[writer].auxiliary_response) source.forwarded = true;
        }
        if (origins && info[binding.right].count) {
          source.argument_join = true;
          if (source.updated_reply) source.storage = Storage::kMirrored;
        }
      }
      if (layout && !layout->reading_calls.empty() && binding.right > zero &&
          op.RegisterMove(roles_.zero) && op.right == layout->reading_register &&
          op.dst != op.right) {
        const auto& input = info[binding.right];
        response_copy = !input.count && input.first != absent && plan[input.first].call_result_bits &&
                        can_initialize();
      }
      if (origins && binding.right > zero && PairedFields(op)) {
        const auto* base = direct_definition(binding.right);
        response_pair |= base && base->call_result_bits == 64;
      }
      consume(binding.right, response_copy || response_pair ||
              (compare && !op.immediate && op.dst == op.right),
              multiply);
      // Keep a subscript distinct from later reuse of the same register.
      if (origins && binding.accumulator > zero && op.memory.Indexed() &&
          op.PlainScalarTransfer() && can_initialize())
        name_input(binding.accumulator);
      consume(binding.accumulator);
    }
    // The snapshot proves what reaches a possible input slot, not that
    // the callee consumes it. Keep the final assignment at its original site.
    for (const auto& slot : snapshots) {
      if (!(convention.inputs & (1u << slot.reg))) continue;
      const auto& value = info[slot.definition];
      if (value.count || value.first >= plan.size() || value.demand == Demand::kDead) continue;
      const auto& producer = *flow_.graph[value.first].operation;
      const auto& binding = plan[value.first];
      if (binding.destination != slot.definition) continue;
      if (producer.flags) {
        name_input(slot.definition);
        continue;
      }
      if (!locals[value.first]) continue;
      const bool move = producer.RegisterMove(roles_.zero);
      // A direct normal-edge observation already supports prologue
      // storage across labels. Do not require an inline initializer.
      if (!can_initialize()) {
        if (move && binding.right > zero && info[binding.right].auxiliary_response)
          name_operands(binding);
        continue;
      }
      name_operands(binding);
      if (move) continue;
      // Neither the flags nor the loaded bytes need survive until the
      // transfer. Capture the result once at the actual operation.
      bool capture_result = detail::Selects(producer.op) || detail::UsesCarry(producer.op);
      for (const Id operand : {binding.left, binding.right, binding.accumulator}) {
        if (operand <= zero) continue;
        const auto& input = info[operand];
        if (input.count || input.first >= plan.size() ||
            plan[input.first].destination != operand ||
            !flow_.graph[input.first].operation->ScalarOffsetRead()) continue;
        name_input(operand);
        capture_result = true;
      }
      if (capture_result) name_input(slot.definition);
    }
    while (!work.empty()) {
      const auto site = info[work.back()].first;
      work.pop_back();
      const auto& producer = *flow_.graph[site].operation;
      const auto kind = producer.op;
      if (kind == Op::kLoad) continue;
      if (producer.flags || kind == Op::kAnd || kind == Op::kAndNot || kind == Op::kOr ||
          kind == Op::kOrNot || kind == Op::kXor || kind == Op::kXorNot) {
        name_input(plan[site].left);
        name_input(plan[site].right);
      } else {
        name_operands(plan[site]);
      }
    }
    // Pass the reaching value by copy. A read-only parameter can still
    // require its original full-width architectural write.
    for (const auto& argument : arguments) consume(argument.definition);
    // A primary return can be published from its local after the call.
    // Reference outputs instead require their architectural lvalue.
    for (const auto& output : results) {
      auto& group = web(output.definition);
      if (observations) {
        // A branch or loop can choose between several normal responses
        // without a pre-call copy. Every response already writes its
        // slot. Upgrade the whole web only at the second distinct writer.
        // Unknown and pair roots remain pinned below.
        const bool previous = group.response_seen;
        group.response_seen = true;
        if (previous && info[output.definition].join_candidate && !group.concrete_writer &&
            (group.target_read || group.base_read || group.repeated_read || group.joined_update)) {
          group.storage = Storage::kMirrored;
          continue;
        }
        // Each contributing call must have an explicit assignment. Do
        // not upgrade an unrelated snapshot to a mutable result slot.
        if (info[output.definition].joined_reply ||
            (info[output.definition].loop_response && group.seed_writer)) {
          group.storage = group.other_writer ? Storage::kState : Storage::kMirrored;
          continue;
        }
        group.other_writer = true;
        const bool word = group.scaled_word && group.stored_word && !group.wide_read;
        const bool boundary = group.prior_copy && (group.base_read || group.stored_word);
        const bool useful = boundary || group.repeated_base || group.overwritten_base || word || group.forwarded ||
                            group.repeated_read || group.paired_response ||
                            (info[output.definition].value_lineage && group.read_once);
        group.storage = useful && !group.concrete_writer && !previous ? Storage::kLocal : Storage::kState;
      } else if (group.storage == Storage::kMirrored) group.storage = Storage::kState;
    }
  }
  // Unknown internal values and zero have no register-specific initializer.
  web(unknown).storage = web(zero).storage = Storage::kState;
  bool changed = false;
  std::uint32_t outputs = 0, wide_outputs = 0, entry_constants = 0;
  std::array<Role, 32> output_roles{};
  bool in_entry = computation && first_[0] == absent;
  for (std::size_t i = 0; i < plan.size(); ++i) {
    if (flow_.graph[i].leader) in_entry = false;
    auto& binding = plan[i];
    // Collect only after sealing succeeds. These are addressing recipes,
    // independent of whether the register result itself needs a local.
    if (origins && !layout->open_call_base && flow_.graph[i].operation) {
      const auto& op = *flow_.graph[i].operation;
      if (op.memory.mode == AddressMode::kOffset && (op.memory.stack || op.left == roles_.frame) &&
          op.PlainScalarTransfer() && !op.memory.discard_result &&
          ir::MemoryRange::Project(op.AccessDisplacement(), op.TransferSequence())) {
        // A displacement can recur across distinct frame definitions.
        // Keep the SSA operand at each site, including normal responses.
        if (op.memory.stack || (!binding.entry_object && !projection.PairOperand(i, roles_.frame)))
          origins->loaded_fields.push_back({0, static_cast<Id>(i), false, !op.memory.stack});
      }
    }
    if (!binding.destination) continue;
    if (info[binding.destination].demand == Demand::kDead) {
      const auto& op = *flow_.graph[i].operation;
      if (binding.call_result_bits || op.op == Op::kLoad || op.flags) {
        binding.destination = 0;
        binding.discard_result = true;
      } else {
        binding = {};
        binding.dead = true;
      }
      changed = true;
      continue;
    }
    auto& group = web(binding.destination);
    if (group.storage == Storage::kState) {
      if (computation) {
        const auto& op = *flow_.graph[i].operation;
        const auto bit = std::uint32_t{1} << op.dst;
        // Private SSA definitions have independent names. Only another
        // write to this same visible storage invalidates its initializer.
        const auto role = IntegerResultRole(op);
        auto& shared = output_roles[op.dst];
        shared = !(outputs & bit) || shared == role ? role : Role::kUnknown;
        if (in_entry && !(outputs & bit))
          entry_constants |= bit;
        else
          entry_constants &= ~bit;
        outputs |= bit;
        if (op.bits == 64) wide_outputs |= bit;
      }
      continue;
    }
    binding.write_state = group.storage == Storage::kMirrored &&
                          (mode != JoinMode::kStateRegions || info[binding.destination].observed);
    const auto& op = *flow_.graph[i].operation;
    // All live Phi edges have already been connected. Meet over every
    // writer, including backedges, before exposing any proof to a use.
    group.multiple_definitions |= group.name != 0;
    // Compare before replacing the representative with a wider writer.
    // A word write zero-extends. Equal low words alone do not suffice.
    if (group.same_literal)
      group.same_literal = op.op == Op::kConstant && !op.symbolic_pc && op.GeneralData() &&
                           (op.bits == 64 || (op.bits == 32 && op.value <= UINT32_MAX)) &&
                           (!group.name || flow_.graph[group.name - 1].operation->value == op.value);
    if (!projection.has_reusable_values)
      projection.has_reusable_values = op.op == Op::kConstant || op.RegisterMove(roles_.zero);
    // Only a role shared by every live definition can name the SSA web.
    const auto role = binding.integer_role == Role::kUnknown
                          ? IntegerResultRole(*flow_.graph[i].operation)
                          : binding.integer_role;
    group.role = !group.name || group.role == role ? role : Role::kUnknown;
    if (!group.name || definition_bits(group.name - 1) < definition_bits(i))
      group.name = static_cast<Id>(i + 1);
  }
  if (mirror_leaf || feedback) {
    for (auto regs = entry_candidates; regs; regs &= regs - 1) {
      const auto id = entry[std::countr_zero(regs)];
      if (!id) continue;
      const auto& group = web(id);
      if (group.storage == Storage::kMirrored && group.name)
        plan[group.name - 1].entry_value = true;
    }
  }
  auto resolve = [&](Id id) -> Id {
    const auto& group = web(id);
    return group.storage == Storage::kState ? 0 : group.name;
  };
  // Output references require full-width lvalues, even when every scalar
  // definition reaching the same Phi is narrow. Name each live web once.
  // Match the two append-only streams before discarding dead intermediate
  // responses. A different SSA input (including a Phi) ends the chain.
  auto edge = response_inputs.begin();
  struct History {
    Id response = 0;
    ReadingOrigins::PriorObservation prior{};
  };
  std::array<History, 32> history{};
  for (auto result : results) {
    auto& chain = history[result.reg];
    if (edge != response_inputs.end() && edge->first == result.definition) {
      const auto prior = (edge++)->second;
      if (chain.response != prior) {
        chain.prior = {};
        const auto& value = info[prior];
        if (!value.count && value.first < result.site && !value.auxiliary_response) {
          const auto& writer = *flow_.graph[value.first].operation;
          // Pairs have separate reaching definitions, neither of which
          // occupies the scalar destination. Only the matching lane can
          // explain this reply, conditional on register preservation.
          const bool move = plan[value.first].destination == prior && writer.dst == result.reg &&
              writer.RegisterMove(roles_.zero) && writer.right != roles_.zero && writer.right != result.reg;
          if (move || prior_value(prior, result.reg))
            chain.prior = {value.first + 1, result.site + 1};
        }
      }
      chain.response = result.definition;
    } else chain = {};
    if (info[result.definition].demand == Demand::kDead) continue;
    auto& group = web(result.definition);
    if (group.storage == Storage::kState) continue;
    if (observations || group.name <= plan.size()) {
      if (plan.size() >= absent - projection.output_names - 1)
        throw std::length_error("register name overflow");
      const auto name = static_cast<Id>(plan.size()) + ++projection.output_names;
      if (group.name <= plan.size()) group.name = name;
    }
    result.joined_reply = observations && group.storage == Storage::kMirrored;
    result.definition = group.name;
    result.repeated_base = group.repeated_base;
    if (result.joined_reply) {
      result.repeated_base = false;
      result.scalar_observation = true;
    } else if (observations && !group.repeated_base && !group.overwritten_base &&
        !(group.prior_copy && group.base_read)) {
      if (!group.forwarded && group.scaled_word && group.stored_word && !group.wide_read)
        result.bits = 32;
      else result.scalar_observation = true;
    }
    if (origins && chain.prior.writer && !result.joined_reply && result.definition > plan.size()) {
      const auto index = result.definition - plan.size() - 1;
      auto& prior = origins->prior_observations;
      if (prior.size() <= index) prior.resize(index + 1);
      prior[index] = chain.prior;
      // Later responses retain independent values. Explain a single
      // uninterrupted origin only once, even in an unrolled loop.
      chain.prior = {};
    }
    projection.call_outputs.push_back(result);
    changed = true;
  }
  for (auto argument : arguments) {
    argument.definition = resolve(argument.definition);
    if (argument.definition) projection.call_arguments.push_back(argument);
  }
  if (origins && !snapshots.empty()) {
    // Compact into the consumed prefix of the arena storage. Only the
    // sealed rows outlive this solve, in the same site and operand order.
    auto next = snapshots.begin();
    const auto bases = origins->entry_bases.reads | origins->entry_bases.writes;
    for (auto input : snapshots) {
      const auto reaching = input.definition;
      const auto& consumer = *flow_.graph[input.site].operation;
      if (entry_search && consumer.register_target && consumer.left == input.reg &&
          plan[input.site].left == reaching && reaching > zero) {
        // Terminal identities are either entry Phis or the primary
        // normal response. The sealed edges, not byte order, prove reach.
        const auto origin = (*entry_search)(sealed.Origin(reaching));
        if (origin != absent && !info[origin].count && info[origin].first != input.site) {
          input.definition = info[origin].first + 1;
          *next++ = input;
          continue;
        }
      }
      if (!(convention.inputs & (1u << input.reg))) continue;
      // Only a single concrete writer across all sealed incoming edges
      // identifies an evaluation point. A shared web name is insufficient.
      if (info[input.definition].count) {
        const auto writer = unique(components.Origin(input.definition));
        if (writer == absent) {
          // Borrow only a fully connected scalar web. Unknowns and pair
          // lanes pin storage to state. Call replies have separate writers.
          const auto& group = web(input.definition);
          if (!info[input.definition].connected || group.storage != Storage::kMirrored ||
              !group.multiple_definitions || group.response_seen || !group.name ||
              group.name > plan.size() || plan[group.name - 1].entry_value) continue;
          input.joined_input = true;
          input.definition = group.name;
          *next++ = input;
          continue;
        }
        if (info[writer].first >= input.site) continue;
        input.definition = writer;
      }
      const auto& value = info[input.definition];
      if (value.count || value.first >= plan.size()) continue;
      if (track_pairs && pair_lane(value.first, input.reg)) {
        input.definition = value.first + 1;
        *next++ = input;
        continue;
      }
      if (value.demand == Demand::kDead || plan[value.first].destination != input.definition) continue;
      // Only a surviving full-width copy can publish an entry base.
      // Skip its virtual unary row, but keep the complete incoming Phi
      // when a writer was selected through a join. Storage names below
      // are not valid SSA identities.
      if (bases && entry_search && flow_.graph[input.site].operation->register_target) {
        const auto& op = *flow_.graph[value.first].operation;
        const auto source = reaching == input.definition ? plan[value.first].right : reaching;
        if (op.bits == 64 && op.RegisterMove(roles_.zero) && source > zero) {
          const auto origin = (*entry_search)({absent, source});
          for (auto mask = bases; origin != absent && mask; mask &= mask - 1) {
            const auto reg = std::countr_zero(mask);
            if (entry[reg] != origin) continue;
            input.caller_base = reg + 1;
            break;
          }
        }
      }
      input.definition = value.first + 1;
      *next++ = input;
    }
    origins->producers.assign(snapshots.begin(), next);
  }
  // A cut jump has no SSA consumer. Only the entry proof can identify
  // its full-width reaching read, including through register copies.
  if (origins && seen_fields) {
    for (const auto& stop : origins->entry_stops) {
      const auto* target = std::get_if<artifact::RegisterDestination>(&stop.destination);
      if (!target || !target->load || target->load->offset % 4) continue;
      const auto site = target->load->offset / 4;
      if (site >= plan.size() || !plan[site].entry_object) continue;
      const auto& point = flow_.graph[site];
      if (point.Word(site) != site) continue;
      const auto& op = *point.operation;
      const auto part = target->load->part;
      const auto reg = part == artifact::LoadPart::kSecond ? op.memory.second : op.dst;
      if (detail::PointerResult(op, reg, roles_) != part) continue;
      // A physical result can supply the jump even when writeback
      // prevents naming its scalar storage as a fixed-offset local.
      if (op.ScalarOffsetRead())
        plan[site].loaded_address = true;
      else
        plan[site].ObserveFieldAddress(part);
    }
  }
  for (auto& binding : plan) {
    binding.left = resolve(binding.left);
    binding.right = resolve(binding.right);
    if (binding.accumulator) binding.accumulator = resolve(binding.accumulator);
    const auto& destination = web(binding.destination);
    // A mutable join cannot borrow one writer's stack origin.
    if (destination.multiple_definitions) {
      binding.loaded_address = false;
      // Paired results have no scalar destination. Their independent
      // reaching reads never belong to this mutable storage group.
      if (binding.destination) binding.first_address = false;
    }
    binding.destination = destination.storage == Storage::kState ? 0 : destination.name;
    binding.single_writer = binding.destination && !destination.multiple_definitions &&
                            !destination.response_seen && !binding.entry_value;
    binding.constant_web = destination.multiple_definitions && destination.same_literal &&
                           binding.destination && binding.destination <= plan.size();
    binding.integer_role = binding.destination ? destination.role : Role::kUnknown;
    changed |= binding.destination != 0;
  }
  // Publish only after call-target discovery and mutable-web revocation.
  // Keep exactly one plain fixed observation independently of indexed
  // accesses. Never salvage one lane of a pair or a rejected record.
  if (seen_fields) {
    auto single = seen_fields & ~origins->record_bases;
    origins->fixed_accesses.reserve(std::popcount(single));
    for (; single; single &= single - 1) {
      const auto reg = static_cast<unsigned>(std::countr_zero(single));
      const auto site = fixed_sites[reg];
      const auto& op = *flow_.graph[site].operation;
      auto member = detail::ReadingMember(op);
      const auto delta = origins->EntryDelta(site);
      member.displacement = op.AccessDisplacement(delta);
      member.uses.address = plan[site].FieldAddresses(false)[0];
      const bool rebased = op.left != reg || delta != 0;
      origins->fixed_accesses.push_back({reg, member, 1, rebased});
      changed |= origins->fixed_accesses.back().NamedField();
    }
  }
  if (computation) {
    const auto result = std::uint32_t{1} << convention.result;
    std::uint32_t tail_outputs = 0;
    for (const auto& call : tails) {
      tail_outputs |= call.extra_outputs | result;
      precision.ObserveTail(call.scalar, candidates);
      inputs |= call.scalar.inputs & ~candidates;
      wide |= call.scalar.wide_inputs & ~candidates;
      wide_return |= call.scalar.result_bits == 64;
    }
    if ((outputs | tail_outputs) == candidates && !(inputs & ~convention.inputs)) {
      // Only pinned writes need mutable storage. An unchanged primary
      // register remains an input even if other outputs require locals.
      const auto wide_storage = wide_outputs | wide;
      computation->ignored_inputs = referenced & ~inputs;
      computation->extra_outputs = candidates & ~result;
      computation->local_outputs = outputs & ~result;
      for (auto regs = computation->local_outputs & ~inputs; regs; regs &= regs - 1) {
        const auto id = std::countr_zero(regs);
        computation->output_roles[id] = output_roles[id];
      }
      computation->entry_constants = entry_constants;
      computation->computation = {inputs, wide, convention.result, wide_return ? 64u : 32u};
      RecordPrecision(computation->computation, precision.needs);
      computation->wide_local_outputs = computation->local_outputs & wide_storage;
      if (outputs & result)
        computation->result_storage_bits = (wide_storage & result) ? 64 : 32;
    }
  }
  if (!changed && !indexed_entry && projection.pair_reads.empty() && !(origins && origins->record_bases)) {
    // A store and one later load can already share an SP-relative name.
    if (!origins) return {};
    if (origins->loaded_fields.size() < 2) {
      origins->loaded_fields.clear();
      // A single indexed read can explain a prepared slot even when
      // every register remains in state and no local needs a declaration.
      if (std::ranges::none_of(origins->producers, [&](const LocalArgument& input) {
            if (input.joined_input) return false;
            const auto& op = *flow_.graph[input.definition - 1].operation;
            return op.op == Op::kLoad && detail::ReadingIndexStride(op, roles_);
          })) return {};
    }
  }
  // Use the sealed SSA predecessor lists before the method workspace
  // expires. The public plan owns only the proven interface and bindings.
  if (transfer && layout)
    PlanMemoryTransfer(projection, plan, *layout, convention, transfer, work);
  return plan;
}

// Only the result register is mutable in a proven scalar interface.
// Union the bits demanded by all continuations. A syntactic read still
// needs a binding even when the consumer masks away every bit.
struct ResultWidths : InputDemands {
  unsigned input = 0, output = 0, storage = 0;
  std::uint32_t inputs = 0, wide_inputs = 0, demanded = 0;
  std::optional<std::uint64_t> constant;
};

// Only the result register can change in this projection. A later overwrite
// can establish a new exact value after a join of incompatible definitions.
Fact ExactScalarResultAfter(const Operation& op, const ScalarTransfer& inputs,
                       const RegisterRoles& roles, unsigned result, Fact prior) {
  std::array<std::uint64_t, ScalarTransfer::max_inputs> values{};
  unsigned missing = 0;
  for (unsigned j = 0; j < inputs.count; ++j) {
    const auto reg = inputs.inputs[j];
    if (reg == roles.zero) continue;
    if (reg == result && prior.kind == Kind::kExact) {
      values[j] = prior.bits;
    } else {
      missing |= 1u << j;
    }
  }
  if (const auto exact = detail::ExactScalarValue(op, inputs, values, missing))
    return {*exact, Kind::kExact};
  return {0, Kind::kUnknown};
}

// Refine an otherwise unknown write using the same operand selection and
// bit routing as exact evaluation. Never infer a carry or variable shift
// from two representative executions.
ir::KnownBits ScalarResultAfter(const Operation& op, const ScalarTransfer& inputs,
                                const RegisterRoles& roles, unsigned result,
                                ir::KnownBits prior) {
  using ir::KnownBits;
  const Fact before{prior.value, prior.Covers(UINT64_MAX) ? Kind::kExact : Kind::kUnknown};
  const auto exact = ExactScalarResultAfter(op, inputs, roles, result, before);
  if (exact.kind == Kind::kExact) return KnownBits::Exact(exact.bits);

  const auto read = [&](unsigned index) {
    if (index >= inputs.count || inputs.inputs[index] == roles.zero) return KnownBits::Exact(0);
    return inputs.inputs[index] == result ? prior : KnownBits{};
  };
  const auto left = read(0);
  const auto right = read(1);
  return PartialResult(op, left, right);
}

// A variable shift of the result register needs its count only if some
// observable data bit can be one. Straight-line code has one continuation.
// At a split each count needs its own data mask across the incoming edges.
struct ShiftCounts {
  std::uint32_t pending = 0;

  bool Defer(const Operation& op, unsigned index, unsigned result,
             std::uint32_t source) {
    if (index != 1 || op.left != result ||
        (op.op != Op::kLsl && op.op != Op::kLsr && op.op != Op::kAsr &&
         op.op != Op::kRor))
      return false;
    pending |= source;
    return true;
  }

  void Resolve(const Operation& op, std::uint64_t output, std::uint64_t input,
               bool external, std::uint32_t& demanded) {
    if (!pending) return;
    // Inverse dependencies tell us which inputs can change a bit, not
    // whether it is a constant one. Check the all-zero image as well.
    if (external || (ScalarTransfer::Evaluate(op, 0, 0) & output)) {
      demanded |= pending;
      pending = 0;
    } else if (!input) {
      pending = 0;
    }
  }
};

// Allocate only for live (block, count register) pairs. One scratch row
// suffices: PropagateValues merges each offer before the next expansion.
class ShiftPaths {
 public:
  struct Entry {
    std::uint64_t bits;
    unsigned reg;
    Entry* next;
  };

  explicit ShiftPaths(std::pmr::memory_resource* memory) : arena_(memory) {}

  ShiftCounts Load(const Entry* head) {
    ShiftCounts counts;
    for (; head; head = head->next) {
      counts.pending |= std::uint32_t{1} << head->reg;
      masks_[head->reg] = head->bits;
    }
    return counts;
  }

  bool Merge(Entry*& head, ShiftCounts incoming) {
    bool changed = false;
    auto** cursor = &head;
    for (auto bits = incoming.pending; bits; bits &= bits - 1) {
      const auto reg = static_cast<unsigned>(std::countr_zero(bits));
      while (*cursor && (*cursor)->reg < reg) cursor = &(*cursor)->next;
      auto* entry = *cursor;
      if (!entry || entry->reg != reg) {
        *cursor = std::construct_at(arena_.allocate(1), Entry{masks_[reg], reg, entry});
        changed = true;
      } else if (masks_[reg] & ~entry->bits) {
        entry->bits |= masks_[reg];
        changed = true;
      }
    }
    return changed;
  }

  ShiftCounts Transfer(const Operation& op, const ScalarTransfer& inputs,
                       const RegisterRoles& roles, unsigned result,
                       ShiftCounts existing, ShiftCounts added,
                       std::uint64_t output, std::uint64_t input,
                       bool external, std::uint32_t& demanded) {
    ShiftCounts live;
    for (auto bits = existing.pending | added.pending; bits; bits &= bits - 1) {
      const auto reg = std::countr_zero(bits);
      const auto source = std::uint32_t{1} << reg;
      // A new shift reads all demanded output bits. Otherwise use only
      // those that can reach the shift on this continuation.
      const auto observed = (added.pending & source) ? output : masks_[reg];
      auto required = input;
      bool other = external;
      if (observed != output) {
        required = 0;
        other = false;
        for (unsigned j = 0; j < inputs.count; ++j) {
          const auto operand = inputs.inputs[j];
          if (operand == roles.zero || (j == 1 && added.pending)) continue;
          const auto mask = ScalarTransfer::RequiredBits(op, j, observed);
          if (operand == result) required |= mask;
          else other |= mask != 0;
        }
      }
      ShiftCounts count{source};
      count.Resolve(op, observed, required, other, demanded);
      live.pending |= count.pending;
      masks_[reg] = required;
    }
    return live;
  }

 private:
  std::pmr::polymorphic_allocator<Entry> arena_;
  std::array<std::uint64_t, 32> masks_;  // Only active registers are read.
};

ResultWidths TraceResult(const Flow& flow, unsigned result,
                         const RegisterRoles& roles,
                         std::span<const ScalarCall> tails,
                         ScalarPlan& plan, bool check_constant) {
  const std::span<const ScalarBinding> bindings(plan.bindings);
  const auto& graph = flow.graph;
  struct Demand {
    std::uint64_t bits = 0;
    bool read = false;
    bool returned = false;
    ShiftCounts counts{};
  };
  struct State {
    std::uint64_t bits = 0;
    Id first = absent, next = absent, fallthrough = absent, last = absent;
    // Backward shift paths expire before the forward constant proof.
    union {
      ShiftPaths::Entry* paths = nullptr;
      std::uint64_t known;
    };
    Id begin = absent;
    bool reachable = false;
    bool read = false, returned = false, queued = false;
  };
  std::array<std::byte, 1024> storage;
  std::pmr::monotonic_buffer_resource memory(storage.data(), storage.size());
  std::pmr::vector<State> states(flow.leaders, &memory);
  // Only the optional forward proof needs entry masks. Keep the ordinary
  // backward state compact and record the final transfer of each block.
  std::pmr::vector<std::uint64_t> entry_masks(check_constant ? flow.leaders : 0, &memory);
  std::pmr::vector<Id> pending(&memory);
  ResultWidths widths;
  ShiftPaths paths(&memory);
  const auto initial = std::uint32_t{1} << result;
  // Non-result inputs flow unchanged into each tail. Merge all such uses
  // with local reads, including when different exits require different bits.
  for (const auto& call : tails) widths.ObserveTail(call.scalar, initial);
  auto merge = [&](Id i, Demand incoming) {
    auto& state = states[i];
    // A backedge may add a new count without changing the observed bits.
    if (!paths.Merge(state.paths, incoming.counts) &&
        !(incoming.bits & ~state.bits) &&
        (!incoming.read || state.read) && (!incoming.returned || state.returned))
      return false;
    state.bits |= incoming.bits;
    state.read |= incoming.read;
    state.returned |= incoming.returned;
    return true;
  };
  // Keep one fact per sealed block. A block has at most one taken exit
  // and one physical predecessor, so no separate edge storage is needed.
  Id block = 0;
  for (Id i = 0; i < graph.size(); ++i) {
    const auto& point = graph[i];
    if (!point.operation) continue;
    // Only live reads of flags or SP require the state interface.
    if ((ReadsFlags(point.operation->op) || point.operation->DerivesFrameAddress()) &&
        (bindings.empty() || !bindings[i].dead))
      return {};
    if (point.leader || !i) {
      const auto previous = block;
      block = static_cast<Id>(point.leader);
      states[block].begin = i;
      if (i && graph[i - 1].operation &&
          ir::HasNext(graph[i - 1].NormalControl()))
        states[block].fallthrough = previous;
    }
    states[block].last = i;
    if (Branch(point.operation->op)) {
      auto& head = states[graph[point.target].leader].first;
      states[block].next = head;
      head = block;
    }
  }
  auto roots = [&](auto schedule, auto) {
    // Include control reads in loops with no path to a return.
    pending.reserve(flow.leaders);
    for (Id id = 0; id < states.size(); ++id)
      if (states[id].last != absent) schedule(id);
  };
  auto transfer = [&](Id i, Demand after) {
    if (!bindings.empty() && bindings[i].dead) return after;
    const auto& op = *graph[i].operation;
    auto before = after;
    if (op.op == Op::kTailCall) {
      const auto& callee =
          std::ranges::lower_bound(tails, i, {}, &ScalarCall::site)->scalar;
      widths.output = std::max(widths.output, unsigned(callee.result_bits));
      widths.wide_inputs |= callee.wide_inputs & ~initial;
      if (callee.inputs & initial)
        before = {UINT64_MAX >> (64 - callee.DemandWidth(result)), true};
    } else if (op.op == Op::kReturn) {
      before = {UINT64_MAX, true, true};
    } else if (op.op != Op::kBranch && op.op != Op::kNop) {
      const bool branch = Branch(op.op);
      const auto inputs = branch ? PredicateInputs(op) : *ScalarTransfer::Describe(op, roles);
      if (!branch) {
        if (!plan.integer_operands.empty())
          RecordIntegerOperands(plan, graph.size(), i, op, roles, after.bits);
        // A private definition has its own storage. Only writes to the
        // shared result determine its width, independently of return width.
        if (bindings.empty() || !bindings[i].destination)
          widths.storage = std::max(widths.storage, unsigned(op.bits));
        if (after.returned) widths.output = std::max(widths.output, unsigned(op.bits));
        before = {};
      }
      const auto predicate = branch ? ScalarPredicate(op, roles, true).edge.demand : 0;
      bool external = false;
      for (unsigned j = 0; j < inputs.count; ++j) {
        const auto reg = inputs.inputs[j];
        if (reg == roles.zero) continue;
        const auto bits = branch ? predicate : ScalarTransfer::RequiredBits(op, j, after.bits);
        if (reg == result) {
          before.read = true;
          before.bits |= bits;
        } else {
          const auto source = std::uint32_t{1} << reg;
          widths.inputs |= source;
          widths.Observe(reg, bits);
          if (bits && !before.counts.Defer(op, j, result, source)) {
            widths.demanded |= source;
            external = true;
          }
          if (bits > UINT32_MAX) widths.wide_inputs |= source;
        }
      }
      if (!branch && (after.counts.pending || before.counts.pending))
        before.counts = paths.Transfer(op, inputs, roles, result, after.counts, before.counts,
                                       after.bits, before.bits, external, widths.demanded);
    }
    return before;
  };
  auto expand = [&](Id block, const auto& offer) {
    const auto& state = states[block];
    Demand before{state.bits, state.read, state.returned, paths.Load(state.paths)};
    for (Id i = state.last;; --i) {
      before = transfer(i, before);
      if (!i || graph[i].leader) break;
    }
    if (check_constant) entry_masks[block] = before.bits;
    if (!block) {
      // At function entry the incoming register is unconstrained, even
      // when another path (including a backedge) supplies a proven zero.
      widths.demanded |= before.counts.pending;
      if (before.returned) widths.output = 64;
      if (before.read) widths.input = before.bits > UINT32_MAX ? 64 : 32;
      widths.Observe(result, before.bits);
      if (before.bits) widths.demanded |= initial;
      if (before.bits > UINT32_MAX) widths.wide_inputs |= initial;
    }
    if (state.fallthrough != absent) offer(state.fallthrough, before);
    for (auto pred = state.first; pred != absent; pred = states[pred].next)
      offer(pred, before);
  };
  graph::PropagateValues(pending, merge, roots, expand,
                         [&](Id i) -> bool& { return states[i].queued; });
  if (!check_constant || !widths.output) return widths;

  // Reuse the sealed incoming edges and the now empty worklist. Only
  // process a block after every predecessor has contributed. A cycle
  // prevents completion even if all reachable returns agree.
  std::size_t blocks = 0;
  for (Id id = 0; id < states.size(); ++id) {
    auto& state = states[id];
    if (state.last == absent) continue;
    ++blocks;
    state.bits = state.known = 0;
    Id degree = state.fallthrough != absent;
    for (auto pred = state.first; pred != absent; pred = states[pred].next) ++degree;
    // The list head is no longer needed. Its links belong to other lists.
    state.first = degree;
    if (!degree) pending.push_back(id);
  }
  if (pending.size() != 1 || pending.front() != 0) return widths;
  states[0].reachable = true;
  Fact returned;
  for (std::size_t cursor = 0; cursor < pending.size(); ++cursor) {
    const auto& state = states[pending[cursor]];
    ir::KnownBits value{state.known, state.bits};
    // Choose a representative only once every observable bit is fixed.
    // Until then keep partial facts across branches and joins.
    const auto demand = entry_masks[pending[cursor]];
    if (value.Covers(demand)) value = ir::KnownBits::Exact(value.value & demand);
    // An infeasible predecessor still discharges its structural edge.
    // Never let a constant assignment resurrect an unreachable block.
    const bool reachable = state.reachable;
    for (Id i = state.begin; reachable && i <= state.last; ++i) {
      const auto& op = *graph[i].operation;
      if (Branch(op.op) || op.op == Op::kReturn || op.op == Op::kNop ||
          (!bindings.empty() && bindings[i].dead))
        continue;
      const auto inputs = ScalarTransfer::Describe(op, roles);
      if (!inputs) return widths;
      value = ScalarResultAfter(op, *inputs, roles, result, value);
    }
    const auto& end = graph[state.last];
    const auto& terminator = *end.operation;
    const auto path = end.NormalControl();
    const auto decision = reachable && ir::HasTaken(path) && ir::HasNext(path)
                              ? ScalarDecision(terminator, roles, result, value)
                              : std::nullopt;
    auto contribute = [&](Id id, bool taken) {
      auto& successor = states[id];
      if (!--successor.first) pending.push_back(id);
      if (!reachable || (decision && *decision != taken)) return;
      auto projected = value;
      if (!decision && ir::HasTaken(path) && ir::HasNext(path)) {
        const auto [variable, edge] = ScalarPredicate(terminator, roles, taken);
        if (variable == result && !projected.Assume(edge)) return;
      }
      if (successor.reachable) projected.Join({successor.known, successor.bits});
      successor.known = projected.known;
      successor.bits = projected.value;
      successor.reachable = true;
    };
    if (ir::HasTaken(path)) contribute(graph[end.target].leader, true);
    if (ir::HasNext(path)) {
      if (state.last + 1 >= graph.size() || !graph[state.last + 1].operation)
        return widths;
      contribute(graph[state.last + 1].leader, false);
    }
    if (reachable && terminator.op == Op::kReturn) {
      if (!value.Covers(UINT64_MAX)) return widths;
      returned.Merge({value.value, Kind::kExact}, false, false, {});
      if (returned.kind != Kind::kExact) return widths;
    }
  }
  if (pending.size() == blocks && returned.kind == Kind::kExact)
    widths.constant = returned.bits;
  return widths;
}

}  // namespace

namespace {
using IntegerParameterUses = std::array<ir::IntegerUses, artifact::ScalarInterface::detailed_slots>;

struct ForwardedIntegerUses {
  IntegerParameterUses uses{};
  artifact::HighProductInputs factors{};
  void Include(const auto& other) {
    for (unsigned slot = 0; slot < uses.size(); ++slot) uses[slot].Include(other.uses[slot]);
    factors.Include(other.factors);
  }
};

// Operation width and incoming register width differ for operands
// extended before arithmetic. Use the same rule on both memory paths
// and for the general scalar-read description.
bool ReadsUpperWord(const Operation& op, unsigned operand) {
  const auto bits = operand == 1 ? op.RightRegisterBits() : op.bits;
  const auto extension = operand == 0 ? op.left_extension.width
                       : operand == 1 ? op.right_extension.width : 0;
  return bits == 64 && (!extension || extension > 32);
}

// Keep the identity of the low bits, not the width of the storage location.
// Joins can narrow a surviving input, but never restore lost upper bits.
template <bool Products>
struct IntegerOrigins {
  using Origin = std::conditional_t<Products, detail::ProductOrigin, detail::ParameterOrigin>;
  std::array<Origin, 32> registers{};
  detail::FrameValues<Origin> frame;

  static JoinResult Join(IntegerOrigins& prior, const IntegerOrigins& next) {
    bool changed = prior.frame.Merge(next.frame);
    for (unsigned i = 0; i < prior.registers.size(); ++i)
      changed |= prior.registers[i].Merge(next.registers[i]);
    return {changed};
  }

  Origin Read(unsigned reg, const RegisterRoles& roles) const {
    if (reg == roles.zero) return Origin::Zero();
    return reg < roles.size ? registers[reg] : Origin{};
  }

  detail::ParameterOrigin Parameter(unsigned reg, const RegisterRoles& roles) const {
    if constexpr (Products) return Read(reg, roles).parameter;
    else return Read(reg, roles);
  }

  void Kill(unsigned reg) {
    if (reg < registers.size()) registers[reg] = {};
  }

  // Bind every argument before any return, reference or link write. A
  // tail edge consumes the same normal result without installing a local.
  Origin Call(std::size_t site, const Operation& op, const RegisterRoles& roles,
              const ControlLayout& layout, ForwardedIntegerUses* forwarded) {
    const auto scalar = std::ranges::lower_bound(layout.scalar_calls, site, {}, &ScalarCall::site);
    const bool explicit_scalar = scalar != layout.scalar_calls.end() && scalar->site == site;
    Origin returned;
    unsigned destination = roles.zero;
    auto project = [&](const artifact::ScalarInterface& signature, const detail::IntegerCallFacts& facts) {
      const auto mapped = detail::MapIntegerCall(signature, facts, [&](unsigned reg) {
        return Parameter(reg, roles);
      });
      forwarded->Include(mapped);
      if constexpr (Products) {
        if (const auto& product = mapped.product) {
          using Expression = ir::HighProductExpression;
          returned.expression = Expression::Input(product->first).High(
              Expression::Input(product->second), product->is_signed);
          destination = signature.result_register;
        }
      }
    };
    bool preserves_frame = false;
    if ((forwarded || !frame.Empty()) && op.PlainDirectCall()) {
      if (explicit_scalar) {
        preserves_frame = scalar->preserves_caller_frame;
        if (forwarded && scalar->integers) project(scalar->scalar, *scalar->integers);
      } else {
        const auto effect = std::ranges::lower_bound(layout.state_calls, site, {}, &StateCall::site);
        if (effect != layout.state_calls.end() && effect->site == site) {
          preserves_frame = effect->preserves_caller_frame;
          if (forwarded && effect->normal.bits && effect->integers)
            project(effect->normal.Signature(), *effect->integers);
        }
      }
    }
    if (op.op == Op::kTailCall) return returned;
    frame.AfterCall(preserves_frame, layout.frame, site);
    if (explicit_scalar) {
      for (auto mask = ReplacedRegisters(*scalar); mask; mask &= mask - 1)
        Kill(std::countr_zero(mask));
      Kill(roles.link);
    } else {
      // The frame footprint cannot prove any register survived.
      registers = {};
    }
    if constexpr (Products) {
      if (destination < roles.size && destination != roles.zero)
        registers[destination] = returned;
    }
    return returned;
  }

  void Define(const Operation& op, const RegisterRoles& roles) {
    if (op.dst >= roles.size || op.dst == roles.zero || !op.GeneralData()) return;
    if (op.RegisterMove(roles.zero)) {
      registers[op.dst] = Read(op.right, roles).LowBits(op.bits);
      return;
    }
    if (const auto copy = ScalarTransfer::PreservedPrefix(op); copy.bits) {
      const auto input = Read(copy.reg, roles);
      // Zero denotes a complete zero, never just a zero low word. A
      // high-bit insertion can make a zero divisor nonzero.
      registers[op.dst] = !copy.preserves_zero && Parameter(copy.reg, roles).IsZero()
                              ? Origin{} : input.LowBits(copy.bits);
      return;
    }
    const bool zero = !op.symbolic_pc && ((op.op == Op::kConstant && !op.value) ||
        (ScalarTransfer::CancelsInputs(op) && ScalarTransfer::Describe(op, roles) &&
         !ScalarTransfer::Evaluate(op, 0, 0)));
    Origin value = zero ? Origin::Zero() : Origin{};
    if constexpr (Products) {
      if (!zero)
        value.expression = Origin::Evaluate(op, roles, [&](unsigned reg) {
          return Read(reg, roles).expression;
        });
    }
    registers[op.dst] = value;
  }

  void Memory(std::size_t site, const Operation& op, const RegisterRoles& roles,
              const FramePlan& plan) {
    // Only a successful exact transfer contributes to the normal edge.
    // A change to SP can retire a slot even if a later address is identical.
    const auto* access = op.memory.Writeback() ? nullptr : plan.At(site);
    if (op.op == Op::kStore) {
      if (access) {
        frame.Store(*access, Read(op.dst, roles).LowBits(op.memory.bits));
      } else frame.UntrackedStore(plan, site);
      if (op.ConditionalStore()) Kill(op.memory.status);
    } else if (op.GeneralData()) {
      if (op.dst < roles.size && op.dst != roles.zero)
        registers[op.dst] = access ? frame.Load(*access).LowBits(op.memory.bits) : Origin{};
      if (op.memory.pair) Kill(op.memory.second);
    }
    if (op.memory.Writeback()) {
      frame.Forget();
      if (!op.memory.stack) Kill(op.left);
    }
  }

  void Observe(const Operation& op, const RegisterRoles& roles,
               const std::array<ir::IntegerUses, 2>& operands,
               IntegerParameterUses& uses) const {
    for (unsigned j = 0; j < operands.size(); ++j) {
      if (operands[j].Empty()) continue;
      const auto input = Parameter(j ? op.right : op.left, roles);
      if (!input.Known() || input.IsZero()) continue;
      if (op.op != Op::kCompareBranch &&
          (op.immediate || Parameter(j ? op.left : op.right, roles).IsZero()) &&
          IndependentOfOperand(op, j, {})) continue;
      uses[input.Slot()].Include(operands[j].LowBits(input.Bits()));
    }
  }
};

struct IntegerUseRow {
  IntegerParameterUses uses{};
};
struct ProductUseRow : IntegerUseRow {
  detail::ProductExit exit{};
};

struct IntegerProjection {
  IntegerParameterUses local{};
  ForwardedIntegerUses forwarded{};
  std::optional<artifact::HighProductResult> product;
};

template <bool Products>
IntegerProjection ProjectIntegerUses(const Flow& flow, const ControlLayout& layout,
                                     const RegisterRoles& roles, std::uint32_t inputs,
                                     unsigned result_register, bool has_forwarding) {
  using State = IntegerOrigins<Products>;
  using Row = std::conditional_t<Products, ProductUseRow, IntegerUseRow>;
  const auto& plan = layout.scalars;
  // Reuse the sealed execution projection, including entry backedges. A
  // mutable local can represent different definitions on different paths.
  // Replacing the whole row on replay retracts provisional observations.
  Row result;
  State entry;
  for (unsigned i = 0; i < result.uses.size(); ++i)
    if (inputs & (1u << i)) entry.registers[i] = State::Origin::Entry(i);
  const bool linear = flow.leaders == 1 && layout.points.empty();
  std::vector<Row> rows(linear ? 0 : flow.leaders);
  IntegerProjection projection;
  std::vector<ForwardedIntegerUses> forwarding(has_forwarding ? rows.size() : 0);
  auto* forwarded = has_forwarding ? &projection.forwarded : nullptr;
  auto* row = &result;
  auto transfer = [&](std::size_t site, const Operation& op, State& state) -> std::string_view {
    if (!linear && (!site || flow.graph[site].leader)) {
      row = &rows[flow.graph[site].leader];
      *row = {};
      if (has_forwarding) {
        forwarded = &forwarding[flow.graph[site].leader];
        *forwarded = {};
      }
    }
    if (op.op == Op::kCall || op.op == Op::kTailCall) {
      if (plan.Elided(site, op)) {
        if constexpr (Products) {
          if (op.op == Op::kTailCall) row->exit.Record({});
        }
        return {};
      }
      const auto returned = state.Call(site, op, roles, layout, forwarded);
      if constexpr (Products) {
        if (op.op == Op::kTailCall) row->exit.Record(returned);
      }
      return {};
    }
    if constexpr (Products) {
      if (LocalPath(op.op) == ir::NormalPath::kTerminal) {
        row->exit.Record(op.PlainReturn() ? state.Read(result_register, roles)
                                         : detail::ProductOrigin{});
        return {};
      }
    }
    if (plan.Elided(site, op)) return {};
    if (op.EnvironmentTransfer()) {
      state = {};
      return {};
    }
    if (op.op == Op::kLoad || op.op == Op::kStore) {
      state.Memory(site, op, roles, layout.frame);
      // Only an exact, successful frame reload can retain a parameter
      // origin. The memory base and general pointer loads never qualify.
      if (op.op == Op::kLoad && op.memory.sign && op.GeneralData() &&
          !op.memory.pair && op.memory.bits < op.bits) {
        const auto input = state.Parameter(op.dst, roles);
        if (input.Known() && !input.IsZero() && input.Bits() >= op.memory.bits)
          row->uses[input.Slot()].Observe(op.memory.bits, ir::IntegerInterpretation::kSigned);
      }
      return {};
    }
    if (op.AdjustsStack() || op.WritesMemory() || op.UnknownStorageEffect()) state.frame.Forget();
    if (op.AdjustsStack() || op.PlainReturn()) return {};
    if (!plan.integer_operands.empty())
      state.Observe(op, roles, plan.integer_operands[site], row->uses);
    if (!Branch(op.op)) state.Define(op, roles);
    return {};
  };
  if (linear) {
    for (std::size_t i = 0; i < flow.graph.size(); ++i)
      if (flow.graph[i].operation) transfer(i, *flow.graph[i].operation, entry);
  } else {
    if (detail::Propagate(flow, entry, State::Join, transfer, artifact::Stage::kCallingConvention))
      return {};
    for (const auto& block : rows) {
      for (unsigned slot = 0; slot < result.uses.size(); ++slot)
        result.uses[slot].Include(block.uses[slot]);
      if constexpr (Products) result.exit.Include(block.exit);
    }
    for (const auto& block : forwarding) projection.forwarded.Include(block);
  }
  if constexpr (Products) projection.product = result.exit.result;
  projection.local = result.uses;
  return projection;
}

void ExportIntegerUses(const IntegerParameterUses& entries, std::vector<artifact::IntegerParameterUse>& rows) {
  using Interpretation = ir::IntegerInterpretation;
  for (std::uint8_t slot = 0; slot < entries.size(); ++slot) {
    const auto& uses = entries[slot];
    if (uses.Empty()) continue;
    for (unsigned bits : {8u, 16u, 32u, 64u}) {
      const bool signed_use = uses.Has(bits, Interpretation::kSigned);
      const bool unsigned_use = uses.Has(bits, Interpretation::kUnsigned);
      if (signed_use || unsigned_use)
        rows.push_back({slot, static_cast<std::uint8_t>(bits), signed_use, unsigned_use});
    }
  }
}
}  // namespace

void PublishIntegerUses(const Flow& flow, const ControlLayout& layout,
                        const RegisterRoles& roles, artifact::Source& source) {
  const auto& plan = layout.scalars;
  if (plan.constant_result) return;
  const auto& signature = detail::IntegerInterface(source);
  const auto inputs = signature.result_bits ? signature.inputs :
                      source.load_result || source.store_bits ? source.memory_parameters.scalar_inputs : 0u;
  if (!inputs) return;
  bool forwarding = false, product = plan.has_high_product;
  auto observe = [&](const detail::IntegerCallFacts* facts) {
    if (!facts) return;
    forwarding = true;
    product |= facts->product.has_value();
  };
  for (const auto& call : layout.scalar_calls) observe(call.integers);
  for (const auto& call : layout.state_calls)
    if (call.normal.bits) observe(call.integers);
  if (!forwarding && plan.integer_operands.empty() && !layout.frame.signed_reload) return;
  const auto projection = product && signature.result_bits == 64
      ? ProjectIntegerUses<true>(flow, layout, roles, inputs, signature.result_register, forwarding)
      : ProjectIntegerUses<false>(flow, layout, roles, inputs, signature.result_register, forwarding);
  source.high_product_result = projection.product;
  ExportIntegerUses(projection.local, source.integer_parameter_uses);
  ExportIntegerUses(projection.forwarded.uses, source.forwarded_integer_uses);
  source.forwarded_product_inputs = projection.forwarded.factors;
}

static bool ValidCallShape(const ScalarCall& call, const RegisterRoles& roles,
                           ScalarConvention convention) {
  const auto& callee = call.scalar;
  const auto outputs = call.extra_outputs;
  return convention.result < roles.size && callee.result_register == convention.result &&
         (callee.result_bits == 32 || callee.result_bits == 64) &&
         !(callee.wide_inputs & ~callee.inputs) && !(callee.inputs & ~convention.inputs) &&
         !(outputs & (std::uint32_t{1} << convention.result)) &&
         !(outputs & (std::uint32_t{1} << roles.zero)) &&
         (roles.size == 32 || !(outputs >> roles.size));
}

// A named store needs a reaching definition on every path. Calls refresh the
// observation from the actual normal response, never from ABI assumptions.
// Meet all candidates together using the sealed block graph.
static std::uint32_t ReadingVectorWords(const Flow& flow, const ControlLayout& layout,
                                        RegisterView view, ReadingOrigins::VectorObservations& values,
                                        std::uint32_t candidates) {
  struct State {
    // A store may use a narrower part of the observed value. Each mask
    // holds the registers with at least that width on every incoming path.
    std::array<std::uint32_t, 4> available{};  // 8, 16, 32, 64 bits
    bool operator==(const State&) const = default;
  };
  const auto calls = layout.reading_calls;
  auto& stores = values.sites;
  stores.clear();
  values.refresh.assign(calls.size(), 0);
  auto join = [](State& prior, State incoming) -> JoinResult {
    const auto old = prior;
    for (std::size_t i = 0; i < prior.available.size(); ++i)
      prior.available[i] &= incoming.available[i];
    return {old != prior};
  };
  auto visit = [&](std::size_t site, const Operation& op, State& state) -> std::string_view {
    if (op.op == Op::kCall) {
      // A call before the first definition cannot supply that observation.
      // A store still requires a definition on every incoming path.
      const auto offset = flow.graph[site].Word(site) * 4;
      const auto it = std::ranges::lower_bound(calls, offset, {}, &artifact::ReadingCall::offset);
      if (it == calls.end() || it->offset != offset) {
        candidates = 0;
        return {};
      }
    } else if (op.EnvironmentTransfer() || op.SystemAccess()) {
      state = {};
    } else if (!op.GeneralData()) {
      if (const auto word = ReadingOrigins::VectorWords(op, view)) {
        // Full vectors have one width. A projection into a scalar can
        // supply at most the low 64 bits, independent of byte order.
        const std::size_t width_index = view == RegisterView::kVectorFull
                                            ? 0 : std::countr_zero(std::min<unsigned>(op.bits, 64) / 8);
        if (op.op != Op::kStore) {
          for (std::size_t i = 0; i < state.available.size(); ++i) {
            if (i <= width_index) state.available[i] |= word;
            else state.available[i] &= ~word;
          }
        } else {
          if (!(candidates & word)) return {};
          // Only remove unsupported operands at this use. Revisiting a
          // join can withdraw either lane independently of the other.
          auto& named = stores.try_emplace(site, candidates & word).first->second;
          named &= state.available[width_index];
        }
      } else if (op.ReadsScalableLength()) {
        state = {};
      } else if (op.HasFixedDataResult()) {
        const auto written = VectorDataAccess(op);
        if (!written.Touches(0) && !(view == RegisterView::kVectorFull && written.Touches(1)))
          return {};
        VisitVectorDestinations(op, [&](unsigned reg) {
          // Scalar stores consume a prefix of the register. An insert
          // above that prefix leaves its reaching observation intact.
          for (std::size_t i = 0; i < state.available.size(); ++i)
            if (view == RegisterView::kVectorFull || written.first < (1u << i))
              state.available[i] &= ~(1u << reg);
        });
      }
    }
    return {};
  };
  if (detail::Propagate(flow, State{}, join, visit, artifact::Stage::kControl)) return 0;
  std::uint32_t used = 0;
  for (const auto& [site, mask] : stores) used |= mask;
  return candidates & used;
}

// Forward intersection already proved every named store's width on
// every path. Walk only that final demand back to its nearest definitions.
// A partial write cannot overlap a demanded prefix: the forward proof
// would have rejected that operand. A normal response replaces all names.
void RegisterValues::SelectVectorDefinitions(const ControlLayout& layout, RegisterView view,
                                             ReadingOrigins::VectorObservations& values) {
  if (!values.registers) return;
  if (first_.empty()) {
    // No scalar candidates. Use the same edge projection as BindJoins.
    first_.assign(flow_.leaders, absent);
    Lift([](Id, std::size_t, const Operation&) {});
  }
  struct Block {
    std::uint32_t before = 0, after = 0, killed = 0;
    std::size_t end = 0;
    bool queued = false;
  };
  std::pmr::vector<Block> blocks(flow_.leaders, &memory_);
  const auto points = flow_.graph;
  Id id = 0;
  for (std::size_t i = 0; i < points.size(); ++i) {
    if (!points[i].operation) continue;
    if (points[i].leader) id = static_cast<Id>(points[i].leader);
    auto& block = blocks[id];
    block.end = i + 1;
    const auto& op = *points[i].operation;
    if (op.op == Op::kStore) block.before |= values.At(i) & ~block.killed;
    else if (op.op == Op::kCall) block.killed = UINT32_MAX;
    else if (!op.GeneralData()) block.killed |= ReadingOrigins::VectorWords(op, view);
  }
  std::pmr::vector<Id> pending(&memory_);
  graph::PropagateValues(pending, [&](Id source, std::uint32_t live) {
    auto& block = blocks[source];
    block.after |= live;
    const auto extra = live & ~block.killed & ~block.before;
    block.before |= extra;
    return extra != 0;
  }, [&](auto schedule, auto) {
    for (Id block = 0; block < blocks.size(); ++block)
      if (blocks[block].before) schedule(block);
  }, [&](Id block, const auto& offer) {
    for (auto e = first_[block]; e != absent; e = incoming_[e].next)
      offer(incoming_[e].edge.source.value, blocks[block].before);
  }, [&](Id block) -> bool& { return blocks[block].queued; });

  const auto calls = layout.reading_calls;
  for (const auto& block : blocks) {
    auto live = block.after;
    for (auto i = block.end; i;) {
      const auto& point = points[--i];
      if (!point.operation) continue;
      const auto& op = *point.operation;
      if (op.op == Op::kStore) {
        live |= values.At(i);
      } else if (live && op.op == Op::kCall) {
        const auto offset = point.Word(i) * 4;
        const auto it = std::ranges::lower_bound(calls, offset, {}, &artifact::ReadingCall::offset);
        if (it == calls.end() || it->offset != offset) {
          values.registers = 0;
          return;
        }
        values.refresh[it - calls.begin()] |= live;
        live = 0;
      } else if (live && !op.GeneralData()) {
        if (const auto needed = live & ReadingOrigins::VectorWords(op, view)) {
          values.sites.emplace(i, needed);
          live &= ~needed;
        }
      }
      if (point.leader) break;
    }
  }
}

ScalarPlan PlanScalarJoins(const Flow& flow, const RegisterRoles& roles,
                           ScalarConvention convention,
                           std::span<const ScalarCall> tails,
                           std::span<const StateCall> state_calls,
                           const ControlLayout* layout) {
  if (!roles.Valid() || roles.size > 32 || flow.graph.empty() ||
      flow.graph.size() > UINT32_MAX || !flow.leaders ||
      flow.leaders > flow.graph.size() || flow.has_register_jumps ||
      (flow.leaders < 2 && flow.calls.empty() && !(layout && layout->reading_origins)))
    return {};
  EffectOperandCursor<> cursor(layout);
  std::uint32_t written = 0, repeated = 0, consumed = 0;
  bool local_inputs = false;
  if (layout && !layout->open_call_base) {
    for (const auto& call : layout->reading_calls) {
      if (layout->reading_origins && call.function) local_inputs = true;
      if (call.target_register && *call.target_register < roles.size && *call.target_register != roles.zero)
        consumed |= std::uint32_t{1} << *call.target_register;
    }
  }
  const auto target_registers = consumed;
  const auto indirect_targets = flow.calls.size() > 1 ? consumed : 0u;
  if (local_inputs) consumed |= convention.inputs;
  std::uint32_t seen_bases = 0, observed_bases = 0, fixed_bases = 0, forwarded = 0;
  std::uint32_t repeated_reads = 0, response_operands = 0, updates = 0;
  std::uint32_t wide_loads = 0;
  std::uint32_t slot_loads = 0, prepared_candidates = 0, values_before_call = 0;
  std::uint32_t address_candidates = 0;
  std::uint32_t literal_writers = 0, result_copies = 0;
  std::uint32_t copied_inputs = 0, adjustment_inputs = 0;
  std::uint32_t copied_registers = 0;
  std::uint32_t full_copies = 0, argument_sources = 0;
  struct VectorCandidates {
    std::uint32_t definitions = 0, stores = 0;
  } low_words, full_vectors;
  std::uint32_t word_operands = 0, wide_operands = 0, stored_scalars = 0, scalar_seeds = 0;
  std::uint32_t compared = 0, scaled_offsets = 0;
  std::uint32_t offset_bases = 0, indexed_bases = 0;
  std::size_t last_normal_end = 0;
  bool spans_call = false;
  std::uint32_t scaled_words = 0, stored_words = 0;
  artifact::ScalarInterface facts{};
  // A reading projection has no proven scalar return or memory interface.
  // Preserve observable writes even when no invocation appears in the body.
  const bool state_reading = layout && layout->reading_origins;
  bool pure = !state_reading && convention.result < roles.size && tails.size() == flow.calls.size();
  bool returns = false;
  bool register_only = pure;
  std::uint32_t tail_outputs = 0, common_outputs = UINT32_MAX;
  auto tail = tails.begin();
  bool replaces_result = false, identity_result = false;
  MemoryLeaf transfer;
  if (layout && !state_reading && flow.calls.empty() && convention.result < roles.size &&
      flow.graph.size() >= 3 && flow.graph.back().operation && flow.graph.back().operation->PlainReturn()) {
    const auto& first = flow.graph.front().operation;
    const auto& last = flow.graph[flow.graph.size() - 2].operation;
    if (first && first->op == Op::kLoad) transfer = EntryReads(flow.graph, roles, layout);
    else if (last && last->op == Op::kStore) transfer.store = true;
  }
  ScalarPlan plan;
  bool has_integer_seed = false;
  bool has_backedge = false, has_guest_memory = false;
  CallSiteCursor requests(state_reading ? layout->reading_calls : std::span<const artifact::ReadingCall>{});
  // Borrowed only by the binding pass below. No rows escape this sealed
  // operation sequence or survive a different register convention.
  PhaseArena scratch;
  std::pmr::vector<LocalRow> locals(flow.graph.size(), &scratch);
  for (std::size_t i = 0; i < flow.graph.size(); ++i) {
    const auto& point = flow.graph[i];
    if (!point.operation) continue;
    if (point.leader >= flow.leaders) return {};
    const auto& op = *point.operation;
    if (Branch(op.op) && (point.target >= flow.graph.size() ||
                          !flow.graph[point.target].operation ||
                          (point.target && !flow.graph[point.target].leader)))
      return {};
    if (Branch(op.op) && point.target <= i) {
      has_backedge = true;
      spans_call |= point.target < last_normal_end;
    }
    if (op.op == Op::kCall) last_normal_end = i + 1;
    // Target resolution is independent of caller-side state. Nominate
    // only registers already written, leaving actual kills and joins to SSA.
    if (state_reading && (op.op == Op::kCall || op.op == Op::kTailCall)) {
      // A single later read can use a conditional origin. Nominate
      // only earlier writers. The sealed input must still reach the call.
      if (op.op == Op::kCall) values_before_call |= slot_loads | prepared_candidates;
      // Match once even when all ABI inputs are already nominated. A
      // reordered projection can visit a lower physical offset next.
      const auto* request = requests.Consume(point.Word(i) * 4);
      locals[i].reading_call = request != nullptr;
      const auto prepared = written & convention.inputs;
      // A lone full-width copy may carry a base observed by this caller.
      // Only the sealed origin search can establish that identity.
      // A declaration or a proven target read anchors the observation
      // of one slot. Its definition still needs the sealed SSA proof.
      const bool anchored = request && (request->HasUnboundDeclaration() ||
          (request->target_load && !request->function && !request->requires_preservation));
      // A PC or SP sample can explain one slot even with no target
      // declaration. Only the sealed value can establish its address.
      if (!local_inputs && (anchored || (prepared & (slot_loads | address_candidates)) ||
          std::popcount(prepared) > 1 || (op.register_target && seen_bases && (prepared & full_copies))))
        consumed |= prepared;
    }
    has_integer_seed |= SeedsIntegerFacts(op);
    RecordIntegerOperands(plan, flow.graph.size(), i, op, roles, UINT64_MAX);
    if (op.op == Op::kTailCall) {
      if ((!pure && !register_only) || tail == tails.end() || tail->site != i ||
          !op.PlainDirectCall()) {
        register_only = pure = false;
        continue;
      }
      const auto outputs = tail->extra_outputs;
      if (!ValidCallShape(*tail, roles, convention)) {
        register_only = pure = false;
        continue;
      }
      const auto& callee = (tail++)->scalar;
      tail_outputs |= outputs;
      common_outputs &= outputs;
      const auto result_bit = std::uint32_t{1} << convention.result;
      replaces_result |= !(callee.inputs & result_bit);
      facts.inputs |= callee.inputs & ~result_bit;
      returns = true;
      continue;
    }
    if (op.op == Op::kReturn) {
      if (!op.PlainReturn()) return {};
      if (op.left != roles.link || (transfer.store && i + 1 != flow.graph.size()))
        transfer = {};
      common_outputs = 0;
      returns = true;
      continue;
    }
    if (op.op == Op::kNop) {
      identity_result |= op.identity_write && op.dst == convention.result;
      continue;
    }
    if (op.op == Op::kBranch) continue;
    if (Branch(op.op)) {
      const auto inputs = PredicateInputs(op);
      if (!inputs.count) {
        register_only = false;
        // Flags and cleanup state remain external to the scalar interface.
        if (op.op != Op::kConditional && op.op != Op::kLandingIs) return {};
        pure = false;
        continue;
      }
      if (op.left_view != RegisterView::kGeneral ||
          (op.bits != 32 && op.bits != 64 &&
           !(op.op == Op::kCompareBranch && (op.bits == 8 || op.bits == 16))))
        return {};
      for (unsigned j = 0; j < inputs.count; ++j) {
        const auto reg = inputs.inputs[j];
        if (reg >= roles.size) return {};
        const auto input = std::uint32_t{1} << reg;
        repeated_reads |= consumed & input;
        consumed |= input;
      }
      continue;
    }
    const auto inputs = LocalInputs(op, roles);
    register_only &= inputs && !inputs->reads_state;
    if (!inputs) {
      const auto effect = cursor.At(i, op, roles);
      locals[i].SetEffect(effect);
      has_guest_memory |= effect.plain_memory && !op.memory.stack;
      const bool on_boundary = (effect.defines && i < transfer.ReadCount()) ||
          (i + 2 == flow.graph.size() && effect.left < roles.size && transfer.store);
      if (!effect.plain_memory || !on_boundary) transfer = {};
      const auto reads = effect.Mask();
      if (layout && layout->reading_origins) {
        if (!op.GeneralData()) {
          auto collect = [&](RegisterView view, VectorCandidates& values) {
            const auto word = ReadingOrigins::VectorWords(op, view);
            if (op.op != Op::kStore) values.definitions |= word;
            else values.stores |= word;
          };
          collect(RegisterView::kVectorLow, low_words);
          collect(RegisterView::kVectorFull, full_vectors);
        }
        if (op.flags && op.bits == 64) {
          wide_operands |= reads;
          if (op.op == Op::kSub && !op.immediate) compared |= reads;
        }
        if (op.op == Op::kStore && op.PlainFieldTransfer() && effect.left < roles.size)
          stored_scalars |= 1u << effect.left;
      }
      repeated_reads |= consumed & reads;
      consumed |= reads;
      if (op.op == Op::kStore && op.memory.bits == 32 && effect.left < roles.size)
        stored_words |= std::uint32_t{1} << effect.left;
      if (layout && (state_reading || !layout->reading_calls.empty()) && effect.right < roles.size &&
          (op.op == Op::kLoad || op.op == Op::kStore)) {
        const auto bit = std::uint32_t{1} << effect.right;
        observed_bases |= (layout->reading_origins && PairedFields(op)) ? bit : (seen_bases & bit);
        if (op.ScalarOffsetRead() && op.memory.bits == 64 && op.left == op.dst)
          observed_bases |= bit;
        seen_bases |= bit;
        if (op.ReadingFieldAccess() || (layout->reading_origins && WritebackField(op))) {
          if (op.memory.Indexed()) indexed_bases |= bit;
          else fixed_bases |= bit;
        }
        if (op.ScalarOffsetRead() && op.memory.bits == 64 && op.dst < roles.size)
          wide_loads |= 1u << op.dst;
      }
      if ((flow.calls.empty() || ReadingPairs(layout)) && PairLoad(op, effect)) {
        for (auto reg : {op.dst, unsigned(op.memory.second)}) {
          if (reg == roles.zero) continue;
          written |= 1u << reg;
          if (state_reading) slot_loads |= 1u << reg;
        }
      }
      if (effect.defines) {
        const auto bit = std::uint32_t{1} << op.dst;
        if (layout && layout->reading_origins) {
          if (op.PlainScalarRead()) slot_loads |= bit;
          if (op.op == Op::kRelativeAddress) {
            address_candidates |= bit;
            prepared_candidates |= bit;
          }
          // Flag-setting arithmetic travels through the effect view, but
          // reads the same old counter as its non-flag-setting counterpart.
          if (op.flags && UpdatesLeftOperand(op)) updates |= bit & reads;
        }
        repeated |= written & bit;
        written |= bit;
      }
      pure = false;
      continue;
    }
    std::uint32_t operands = 0;
    auto& row = locals[i];
    row.count = static_cast<std::uint8_t>(inputs->count);
    for (unsigned j = 0; j < inputs->count; ++j) {
      const auto reg = inputs->inputs[j];
      if (reg >= roles.size) return {};
      row.inputs[j] = static_cast<std::uint8_t>(reg);
      const auto input = std::uint32_t{1} << reg;
      repeated_reads |= operands & input;
      operands |= input;
    }
    repeated_reads |= consumed & operands;
    consumed |= operands;
    if (layout && layout->reading_origins && inputs->count >= 2) {
      if (op.bits == 32) word_operands |= operands;
      if (op.bits == 64 && (op.op == Op::kAdd || op.op == Op::kSub)) wide_operands |= operands;
      if ((wide_loads & operands) && AddressSum(op)) response_operands |= operands;
      const auto a = inputs->inputs[0], b = inputs->inputs[1];
      if (a == layout->reading_register || b == layout->reading_register)
        response_operands |= (1u << a) | (1u << b);
    }
    if (op.op == Op::kUnsignedField && op.bits == 64 && !op.field.source &&
        op.field.destination && op.field.width == 32 && op.left < roles.size)
      scaled_words |= std::uint32_t{1} << op.left;
    pure &= op.dst == convention.result;
    const auto bit = std::uint32_t{1} << op.dst;
    // Reuse the validated operand mask. Only a reaching SSA definition
    // can later nominate an observation for a particular call slot.
    if (layout && layout->reading_origins) {
      const bool copy = ScalarTransfer::Copy(op, roles);
      if (op.DerivesFrameAddress() ||
          ((ImmediateAddressStep(op) || copy) && (address_candidates & operands)))
        address_candidates |= bit;
      // Post-call observations also include unary integer transforms.
      // Keep their nomination independent of the address-only filter.
      if (op.op == Op::kConstant || op.DerivesFrameAddress() ||
          ((inputs->count == 1 || copy) && (prepared_candidates & operands)))
        prepared_candidates |= bit;
      if (UpdatesLeftOperand(op)) updates |= bit & operands;
      if (ImmediateAddressStep(op) || AddressSelection(op, roles)) adjustment_inputs |= operands;
      else if (detail::LocalIndex(op, roles)) adjustment_inputs |= std::uint32_t{1} << op.left;
      if (OffsetBase(op)) offset_bases |= bit;
      if (op.op == Op::kUnsignedField && op.bits == 64 && !op.field.source && op.field.destination)
        scaled_offsets |= bit;
    }
    if (op.op == Op::kConstant) literal_writers |= bit;
    if (local_inputs && !op.flags && (bit & convention.inputs)) forwarded |= operands;
    if ((indirect_targets || (layout && layout->reading_origins)) &&
        op.RegisterMove(roles.zero) && op.right < roles.size) {
      if (indirect_targets && (bit & convention.inputs)) forwarded |= std::uint32_t{1} << op.right;
      if (layout && layout->reading_origins) {
        copied_registers |= bit;
        if (op.dst == layout->reading_register) result_copies |= 1u << op.right;
        if (op.bits == 64) {
          copied_inputs |= std::uint32_t{1} << op.right;
          full_copies |= bit;
          if (bit & convention.inputs) argument_sources |= 1u << op.right;
        }
      }
    }
    repeated |= written & bit;
    written |= bit;
  }
  // Even a single definition can die at a tail. Only use callee kills
  // after checking every site and excluding state-dependent transfers.
  pure &= tail == tails.end();
  const bool trace_tails = pure && replaces_result;
  const bool multi = register_only && returns && !pure && tail == tails.end() &&
                     (!tails.empty() || (written & (std::uint32_t{1} << convention.result)));
  // A stateful caller can still consume proven scalar summaries. The
  // list can be partial. Missing sites retain the full effect barrier.
  std::uint32_t replaced = 0, repeated_outputs = 0, produced = 0, arguments = 0;
  if (!pure && !multi && (written || consumed || tails.size() > 1)) {
    std::size_t next = 0;
    for (const auto& call : tails) {
      if (call.site < next || call.site >= flow.graph.size() ||
          !ValidCallShape(call, roles, convention)) {
        replaced = 0;
        break;
      }
      next = call.site + 1;
      const auto& op = flow.graph[call.site].operation;
      if (op && op->PlainDirectCall()) {
        const auto mask = ReplacedRegisters(call);
        if (op->op == Op::kCall) {
          produced |= mask;
          arguments |= call.scalar.inputs;
        }
        repeated_outputs |= replaced & mask;
        replaced |= mask;
      }
    }
  }
  // Only concrete helper signatures supply operands. Forwarded address
  // evidence by itself does not describe a call's data or result registers.
  std::uint32_t loaded = 0;
  std::size_t next_memory = 0;
  auto scalar_site = tails.begin();
  for (const auto& call : state_calls) {
    if (call.site < next_memory || call.site >= flow.graph.size()) return {};
    next_memory = call.site + 1;
    if (!call.normal.bits && !call.load_result && !call.store_bits && !call.store_input) continue;
    while (scalar_site != tails.end() && scalar_site->site < call.site) ++scalar_site;
    if (scalar_site != tails.end() && scalar_site->site == call.site) return {};
    if (call.normal.bits ? !call.ValidStateful(roles, convention)
                         : !call.ValidSignature(roles, convention)) return {};
    const auto operands = call.normal.bits ? call.normal.inputs : call.OperandMask();
    const auto& op = flow.graph[call.site].operation;
    if (!op || !op->PlainDirectCall() || (call.store_bits && !call.frame_store && op->op != Op::kTailCall)) continue;
    consumed |= operands;
    if ((call.load_result || call.normal.bits) && op->op == Op::kCall)
      loaded |= std::uint32_t{1} << convention.result;
  }
  // Consecutive calls can replace the same result without a scalar write.
  // Two terminal sites alone cannot feed one another.
  if (replaced) {
    consumed |= arguments;
    repeated |= repeated_outputs & produced;
    // A returning helper may be the only writer before a predicate or
    // store. A terminal transfer never supplies such a reaching value.
    written |= produced & consumed & (std::uint32_t{1} << convention.result);
  }
  // A later write can kill an unused call result even without a scalar
  // read. The call's fault edge and other outputs remain observable.
  repeated |= loaded & written;
  written |= loaded & consumed;
  std::uint32_t observations = 0, loop_seeds = 0;
  // Loads and calculations define vector values. A normal response can
  // refresh one, but neither a call nor a scalar result register is
  // required to prove that a definition reaches a store.
  if (state_reading && !layout->open_call_base && tails.empty() && state_calls.empty()) {
    auto observe = [&](RegisterView view, VectorCandidates input, ReadingOrigins::VectorObservations& output) {
      if (const auto candidates = input.definitions & input.stores)
        output.registers = ReadingVectorWords(flow, *layout, view, output, candidates);
    };
    observe(RegisterView::kVectorLow, low_words, layout->reading_origins->low_words);
    observe(RegisterView::kVectorFull, full_vectors, layout->reading_origins->full_vectors);
  }
  if (layout && !layout->reading_calls.empty() && layout->reading_register < roles.size &&
      layout->reading_register != roles.zero && tails.empty() && state_calls.empty()) {
    const auto primary = std::uint32_t{1} << layout->reading_register;
    const auto boundary = (copied_registers & (seen_bases | stored_words)) | indirect_targets;
    // An unrelated loop after the last call cannot carry a response.
    // A W copy also cannot initialize a full-width object or target.
    // A mask only nominates storage. The sealed web must include both
    // an actual local writer and a normal response for this register.
    if (spans_call) {
      // A word move defines a zero-extended scalar. Keep the shared slot
      // full-width: the next normal return can replace all of its bits.
      // A loop limit, offset or stored value may have one static read.
      // Never treat a scalar initializer as evidence of an object or target.
      const auto scalar_reads = (word_operands & repeated_reads) | wide_operands | result_copies;
      // An exit comparison can be the only read between two calls.
      // Nomination supplies a normal-edge observation, not a claim that
      // the pre-call cursor or scaled offset survived.
      scalar_seeds = ((copied_registers & scalar_reads) | (literal_writers & stored_scalars) |
                      (scaled_offsets & wide_operands) | (compared & written)) &
                     ~(target_registers | seen_bases);
      loop_seeds = full_copies | scalar_seeds | (offset_bases & indexed_bases) | (updates & repeated_reads);
    }
    const auto carried = scalar_seeds | (loop_seeds & (target_registers | argument_sources | indexed_bases));
    // Each extra observed register costs a definition at every call.
    // A second call can provide the alternate value instead of a literal.
    observations = (observed_bases | forwarded | repeated_reads | response_operands | updates |
                    (flow.calls.size() > 1 && flow.leaders > 1 ? result_copies : literal_writers & result_copies) |
                    boundary | carried | (scaled_words & stored_words) | (values_before_call & consumed)) &
                   roles.PreservedMask() & ~primary;
    if (layout->reading_origins) {
      // A single dereference is enough to describe an entry access.
      // Nominate it for SSA origin checks, not post-call preservation.
      // A single indexed load or store may be the only use of an input
      // or its full-width copy. The index is not the address base.
      std::uint32_t target_bases = 0;
      for (const auto& call : layout->reading_calls) {
        const auto& load = call.HistoricalTargetLoad();
        if (load && !load->stack && load->base < roles.size && load->base != roles.zero)
          target_bases |= std::uint32_t{1} << load->base;
      }
      // Every normal reply supplies a fresh machine state. A volatile
      // base can be read there without claiming it survived the call.
      // The primary register already has its own normal-edge definition.
      observations |= target_bases & ~primary;
      const auto address_bases = observed_bases | fixed_bases | indexed_bases | target_bases;
      written |= address_bases & convention.inputs;
      // The only read of an entry register may be the first adjustment
      // or a copy feeding it. Nomination never implies preservation.
      if ((target_bases || ((fixed_bases | indexed_bases) & (offset_bases | updates | full_copies))) &&
          adjustment_inputs)
        written |= (adjustment_inputs | copied_inputs) & convention.inputs;
      if (observed_bases || std::popcount(seen_bases) > 1 || (full_copies & address_bases))
        written |= copied_inputs & convention.inputs;
    }
    written |= consumed & (primary | observations);
  }
  // A reading with no calls still observes memory relative to entry.
  // Only nominate input identities. The sealed origin search must prove
  // them independently of any mutable storage or preserved call state.
  if (state_reading && flow.calls.empty() && seen_bases) {
    written |= (fixed_bases | indexed_bases | observed_bases | copied_inputs) & convention.inputs;
    if ((fixed_bases | indexed_bases) & (offset_bases | updates | full_copies))
      written |= adjustment_inputs & convention.inputs;
  }
  // Without a result definition, only read-after-write candidates and
  // potentially dead repeated definitions need SSA. Calls keep their barriers.
  const bool state_leaf = register_only && returns && !multi && !pure && flow.calls.empty();
  const auto mode = multi ? JoinMode::kComputation :
                    state_leaf ? JoinMode::kStateLeaf :
                    pure ? JoinMode::kBindings : JoinMode::kStateRegions;
  if (transfer.reads) consumed |= std::uint32_t{1} << convention.result;
  const auto candidates = multi ? written | tail_outputs |
                                      (std::uint32_t{1} << convention.result)
                                : trace_tails ? written
                                : repeated | (written & (replaced | (pure ? 0u : consumed)));
  // A nominated base may have no scalar read in this projection. Only
  // tracked registers own a slot for their normal-edge observation.
  observations &= candidates;
  auto* origins = state_reading ? layout->reading_origins : nullptr;
  const bool vector_uses = origins && (origins->low_words.registers || origins->full_vectors.registers);
  if (candidates || vector_uses) {
    RegisterValues values({flow.graph, flow.leaders, 0, {}, false, false}, roles, std::nullopt);
    if (candidates)
      plan.bindings = values.BindJoins(locals, candidates, trace_tails || multi ? tails : tails.first(0),
                                   convention, plan, mode, replaced ? tails : tails.first(0),
                                   state_calls, layout, transfer, observations,
                                   loop_seeds & observations, scalar_seeds,
                                   observations & (target_registers | seen_bases | repeated_reads | updates),
                                   (observations & (scaled_words | copied_registers) & stored_words) != 0,
                                   flow.calls.empty() && has_backedge && has_guest_memory);
    if (vector_uses) {
      values.SelectVectorDefinitions(*layout, RegisterView::kVectorLow, origins->low_words);
      values.SelectVectorDefinitions(*layout, RegisterView::kVectorFull, origins->full_vectors);
    }
  }
  // With only the primary result mutable, untouched outputs on bypass
  // paths must retain every entry bit, independent of callee input width.
  const auto preserved = tail_outputs & ~common_outputs;
  facts.inputs |= preserved;
  if (pure && (written || identity_result || !tails.empty()) && returns &&
      !(facts.inputs & ~convention.inputs)) {
    facts.result_register = convention.result;
    const auto widths = TraceResult(flow, convention.result, roles, tails, plan,
                                    tails.empty() && has_integer_seed);
    if (widths.output && widths.constant) {
      facts.result_bits = widths.output;
      plan.interface_facts = facts;
      plan.constant_result = widths.constant;
      return plan;
    }
    // Tail arguments other than the result are already in facts.inputs.
    // A syntactic read may precede the first nonzero demand on a backedge.
    // Decide only after all control and return paths have converged.
    facts.inputs |= widths.demanded;
    const auto bit = std::uint32_t{1} << convention.result;
    facts.wide_inputs = widths.wide_inputs | preserved;
    if (widths.output && !(facts.inputs & ~convention.inputs)) {
      const auto referenced = widths.inputs | (widths.input ? bit : 0);
      plan.ignored_inputs = referenced & ~facts.inputs;
      if (widths.storage || !tail_outputs)
        plan.result_storage_bits = std::max(widths.storage, widths.input);
      facts.result_bits = widths.output;
      RecordPrecision(facts, widths.needs);
      if (tail_outputs) {
        plan.computation = facts;
        plan.extra_outputs = tail_outputs;
      } else {
        plan.interface_facts = facts;
      }
    }
  }
  return plan;
}

// Only ordinary binary operands can replace a named value without a
// conversion, implicit input, helper call or duplicated evaluation.
bool ScalarBinding::PlainBinary(const Operation& op, const RegisterRoles& roles) {
  if (op.flags || op.dst == roles.zero || op.distance || op.left_extension.width ||
      op.right_extension.width || op.left_stack || op.right_stack || op.left == roles.zero ||
      (!op.immediate && op.right == roles.zero))
    return false;
  switch (op.op) {
    case Op::kAdd:
    case Op::kSub:
    case Op::kAnd:
    case Op::kOr:
    case Op::kXor: return true;
    case Op::kLsl:
    case Op::kLsr:
    case Op::kAsr:
    case Op::kRor:
      return !op.immediate && (op.bits == 32 || op.bits == 64) && op.GeneralData();
    case Op::kMultiplyAdd: return op.extra == roles.zero;
    default: return false;
  }
}

bool ScalarBinding::CanChain(const Operation& op, const Operation& next,
                             const RegisterRoles& roles, bool continues) {
  if (op.bits != next.bits || !PlainBinary(op, roles) || !PlainBinary(next, roles))
    return false;
  // Interior links must append to the existing prefix without regrouping.
  const bool left = next.left == op.dst;
  const bool right = !next.immediate && next.right == op.dst;
  if (left == right) return false;
  if (!continues) return true;
  // These lower to nested helper calls, not an appendable infix chain.
  if (next.op == Op::kAsr || next.op == Op::kRor) return false;
  return (left || CanCommuteBinary(next.op)) && !NeedsGrouping(op.op, next.op, false);
}

void RegisterValues::PlanMemoryTransfer(ScalarPlan& plan, std::span<const ScalarBinding> bindings,
                                         const ControlLayout& layout, ScalarConvention convention,
                                         MemoryLeaf transfer, std::pmr::vector<Id>& pending) {
  const auto graph = flow_.graph;
  const auto& roles = roles_;
  // Scheduled ranges only change lexical visitation. Bindings, transfer
  // sites and sealed predecessors still use physical instruction IDs.
  if (layout.points.size() != graph.size() || graph.size() < 3 ||
      graph.size() != bindings.size() || !graph.back().operation || !graph.back().operation->PlainReturn())
    return;
  const bool reader = transfer.reads != 0;
  const auto read_count = transfer.ReadCount();
  // A backedge to the load repeats a possibly faulting effect. A writer
  // may loop to the first instruction, but must not bypass the store.
  if (reader && first_[0] != absent) return;
  const auto site = reader ? 0 : graph.size() - 2;
  const auto sink = reader ? graph.size() - 1 : site;
  if (!graph[site].operation) return;
  const auto& op = *graph[site].operation;
  const auto memory = EffectOperandCursor<>(&layout).At(site, op, roles);
  if (!memory.plain_memory || op.left >= 32 || (op.memory.Indexed() && op.right >= 32))
    return;
  const auto result = reader ? convention.result : memory.left;
  if (result >= roles.size) return;
  std::uint32_t address = 0;
  if (reader) {
    for (const auto& load : bindings.first(read_count))
      if (!load.destination) return;
  } else {
    if (!bindings[sink].left || bindings[sink].left > graph.size()) return;
    // Only a writer must preserve the address through the computation.
    address = std::uint32_t{1} << op.left;
    if (op.memory.Indexed()) address |= std::uint32_t{1} << op.right;
  }

  // Each arm inherits the same suffix, then kills its own versions before
  // the union. An unbound read may name an ABI input only if no definition
  // precedes it on that path. Never replace an architectural reload with
  // a stale argument just because another use needs the entry version.
  struct Demand {
    std::uint32_t live, wide, unbound;
    void Read(const Operation& op, const ScalarTransfer& inputs,
              const ScalarBinding& binding, unsigned zero) {
      const std::uint32_t names[] = {binding.left, binding.right, binding.accumulator};
      for (unsigned j = 0; j < inputs.count; ++j) {
        const auto reg = inputs.inputs[j];
        if (reg == zero) continue;
        const auto bit = std::uint32_t{1} << reg;
        live |= bit;
        if (!names[j]) unbound |= bit;
        if (ReadsUpperWord(op, j)) wide |= bit;
      }
    }
  };
  // Compose each block once. A final write not read within the block
  // requires a downstream use, which may arrive through a loop backedge.
  struct Block {
    Demand before{};
    std::uint32_t killed = 0, required = 0;
    bool reaches_sink = false, queued = false;
  };
  std::pmr::vector<Block> blocks(flow_.leaders, &memory_);
  Block current;
  unsigned return_bits = 0;
  auto observe_return = [&](Id name) {
    if (!name || name > graph.size()) return false;
    const auto& definition = graph[name - 1].operation;
    if (!definition || definition->dst != result) return false;
    const unsigned bits = bindings[name - 1].entry_value ? 64 : definition->bits;
    if (bits != 32 && bits != 64) return false;
    return_bits = std::max(return_bits, bits);
    return true;
  };
  std::uint32_t entry_values = 0;
  for (auto i = sink + 1; i;) {
    const auto& point = graph[--i];
    // Explicit targets keep their original edges. PlaceLocals hoists
    // declarations for this layout, so a jump cannot bypass an initializer.
    if (!point.operation) return;
    const auto& instruction = *point.operation;
    const auto& binding = bindings[i];
    auto& demand = current.before;
    if (instruction.PlainReturn() || (!reader && i == sink)) {
      if (reader && !observe_return(binding.left)) return;
      current.reaches_sink = true;
      demand.live |= std::uint32_t{1} << result;
    } else if (Branch(instruction.op)) {
      if (reader && layout.points[i].transfer == Transfer::kReturn &&
          !observe_return(binding.accumulator))
        return;
      if (point.target > sink || instruction.register_target || instruction.AuthenticatesTarget())
        return;
      if (instruction.op == Op::kBranch) {
        if (!instruction.PlainJump()) return;
      } else {
        const auto inputs = PredicateInputs(instruction);
        if (!inputs.count) return;
        demand.Read(instruction, inputs, binding, roles.zero);
      }
    } else if (i >= read_count && !binding.dead && instruction.op != Op::kNop) {
      const auto inputs = LocalInputs(instruction, roles);
      if (!inputs || inputs->reads_state) return;
      const auto bit = std::uint32_t{1} << instruction.dst;
      if ((address | demand.unbound) & bit) return;
      if (!(demand.live & bit)) {
        if (current.killed & bit) return;
        current.required |= bit;
      }
      current.killed |= bit;
      if (binding.entry_value) entry_values |= bit;
      demand.live &= ~bit;
      demand.wide &= ~bit;
      demand.Read(instruction, *inputs, binding, roles.zero);
    }
    if (point.leader || !i) {
      blocks[point.leader] = current;
      current = {};
    }
  }
  // A transfer only adds bits to the predecessor's entry demand. Kills
  // stay fixed and duplicate offers are coalesced by the shared worklist.
  bool stale_read = false;
  auto merge = [&](Id id, const Block& successor) {
    auto& block = blocks[id];
    const auto& after = successor.before;
    stale_read |= (block.killed & after.unbound) != 0;
    block.required &= ~after.live;
    auto& before = block.before;
    const auto keep = ~block.killed;
    const auto extra = ((after.live & ~before.live) | (after.wide & ~before.wide) |
                        (after.unbound & ~before.unbound)) & keep;
    const bool changed = extra || (successor.reaches_sink && !block.reaches_sink);
    block.reaches_sink |= successor.reaches_sink;
    before.live |= after.live & keep;
    before.wide |= after.wide & keep;
    before.unbound |= after.unbound & keep;
    return changed;
  };
  graph::PropagateValues(pending, merge, [&](auto schedule, auto) {
    for (Id id = 0; id < blocks.size(); ++id)
      if (blocks[id].before.live || blocks[id].reaches_sink) schedule(id);
  }, [&](Id id, const auto& offer) {
    for (auto edge = first_[id]; edge != absent; edge = incoming_[edge].next)
      offer(incoming_[edge].edge.source.value, blocks[id]);
  }, [&](Id id) -> bool& { return blocks[id].queued; });
  if (stale_read) return;
  for (const auto& block : blocks)
    if (!block.reaches_sink || block.required) return;
  auto demand = blocks[0].before;
  if (reader) {
    // Every version must reach a real consumer. Read faults observe the
    // prefix, while only the success edge supplies values to the suffix.
    if ((demand.live & transfer.reads) != transfer.reads || (demand.unbound & transfer.reads)) return;
    demand.live &= ~transfer.reads;
    demand.wide &= ~transfer.reads;
  }
  // A Phi with an entry edge needs the entire old register on the bypass
  // path even if every instruction writing the other edge is narrow.
  if (demand.live != (demand.unbound | entry_values) ||
      (demand.live & ~convention.inputs) || demand.live > UINT8_MAX)
    return;
  if (reader) {
    plan.read_transform_bits = static_cast<std::uint8_t>(return_bits);
    plan.read_count = static_cast<std::uint8_t>(read_count);
    plan.publish_last_read = graph[read_count - 1].operation->dst != result &&
                             bindings[read_count - 1].write_state;
  } else {
    plan.computed_store = true;
  }
  plan.memory_inputs = static_cast<std::uint8_t>(demand.live);
  plan.wide_memory_inputs = static_cast<std::uint8_t>(demand.wide | entry_values);
}

ScalarPlan PlanScalarLocals(std::span<const Point> graph,
                            const RegisterRoles& roles,
                            ScalarConvention convention,
                            const ControlLayout* layout) {
  // In a single straight-line block the instruction ordinal already is the
  // definition identity. Reuse the SSA transfer contract without allocating
  // a second graph. All architectural registers are live at the return.
  if (graph.size() < 2 || graph.size() > UINT32_MAX || !roles.Valid() ||
      roles.size > 32 || !graph.back().operation ||
      !graph.back().operation->PlainReturn())
    return {};
  ScalarPlan result;
  auto& plan = result.bindings;
  std::uint32_t overwritten = 0, read = 0, repeated = 0, demanded = 0, wide = 0;
  // Compute demand backwards, then bind the live suffix once in execution
  // order. Effects stop dead-write elimination even when identities survive.
  std::size_t end = graph.size() - 1, first_local = end, first_visible_use = end;
  bool has_integer_seed = false;
  const Operation* result_op = nullptr;
  // A private version can connect two output registers even when the
  // final write to its register has no consumers. Track uses per version.
  std::uint32_t cross_reads = 0;
  bool register_only = true, connected_outputs = false;
  unsigned return_width = 0;
  auto return_only = end;
  std::uint32_t wide_reads = 0;
  std::uint32_t store_target = 0;
  std::uint32_t store_address = 0;
  // Follow the use chain from the final store or return. A separate
  // observable definition outside this slice needs the general layout.
  bool memory_chain = true;
  const auto entry = EntryReads(graph, roles, layout);
  const auto read_count = entry.ReadCount();
  EffectOperandCursor<true> cursor(layout);
  auto bind_run = [&](bool pure_result, bool state_locals) {
    if (state_locals && first_visible_use < end) {
      if (plan.empty()) plan.resize(graph.size());
      first_local = std::min(first_local, first_visible_use);
    }
    const bool fold_result = pure_result && !demanded;
    ir::KnownBits partial;
    if (first_local == end) {
      // One live definition needs no local binding, but the same backward
      // independence proof still allows a constant result.
      if (fold_result) result.constant_result = ScalarTransfer::Evaluate(*result_op, 0, 0);
      return;
    }
    std::uint64_t value = 0;
    std::array<std::uint32_t, 32> current{};
    EffectOperandCursor<> forward(layout);
    std::uint32_t pair_mask = 0;
    auto observe_pair = [&](std::size_t site, unsigned reg) {
      if (reg >= roles.size || !(pair_mask & (1u << reg))) return;
      const auto source = current[reg] - 1;
      plan[source].named_pair = true;
      result.pair_reads.push_back({static_cast<Id>(site), source, static_cast<std::uint8_t>(reg),
          static_cast<std::uint8_t>(graph[source].operation->memory.second == reg)});
    };
    auto consume = [&](unsigned reg) {
      const auto definition = current[reg];
      if (pair_mask & (1u << reg)) return 0u;
      if (state_locals && definition) {
        auto& producer = plan[definition - 1];
        if (!producer.local) {
          producer.local = true;
          producer.write_state = true;
          // The first use materializes this definition after the forward
          // walk has already passed its original computation.
          producer.integer_role = IntegerResultRole(*graph[definition - 1].operation);
        }
      }
      return definition;
    };
    auto previous = end;
    for (auto i = first_local; i < end; ++i) {
      const auto& op = *graph[i].operation;
      if (op.op == Op::kNop || plan[i].dead) continue;
      const auto transfer = LocalInputs(op, roles);
      if (!transfer) {
        const auto effect = forward.At(i, op, roles);
        effect.Bind(plan[i], consume);
        if (pair_mask)
          effect.ObservePairInputs(op, plan[i], [&](unsigned reg, Id) { observe_pair(i, reg); });
        if (effect.plain_memory && plan[i].right)
          result.local_base_sites.push_back(static_cast<std::uint32_t>(i));
        if (!effect.preserved) {
          current.fill(0);
        } else {
          for (auto killed = ~effect.preserved; killed; killed &= killed - 1)
            current[std::countr_zero(killed)] = 0;
        }
        pair_mask &= effect.preserved;
        if (effect.defines) {
          pair_mask &= ~(1u << op.dst);
          current[op.dst] = static_cast<std::uint32_t>(i + 1);
        }
        if (state_locals && PairLoad(op, effect)) {
          for (auto reg : {op.dst, unsigned(op.memory.second)}) {
            if (reg == roles.zero) continue;
            current[reg] = static_cast<std::uint32_t>(i + 1);
            pair_mask |= 1u << reg;
          }
        }
        previous = end;
        continue;
      }
      const auto& inputs = *transfer;
      if (state_locals && !result.has_reusable_values)
        result.has_reusable_values = op.op == Op::kConstant || op.RegisterMove(roles.zero);
      if (result.extra_outputs) {
        // The backward walk marked private definitions. The remaining
        // definitions must be committed even if the ABI permits clobbering.
        plan[i].publish = !plan[i].local;
        plan[i].local = true;
      }
      if (plan[i].local) plan[i].integer_role = IntegerResultRole(op);
      if (pair_mask)
        for (unsigned j = 0; j < inputs.count; ++j) observe_pair(i, inputs.inputs[j]);
      BindInputs(plan[i], inputs, consume);
      pair_mask &= ~(1u << op.dst);
      if (previous != end && plan[previous].inline_next) {
        // A private definition can feed a state write as well as a
        // helper result. Use the physical ID even across elided sites.
        auto& producer = plan[previous];
        producer.inline_next = producer.CanSubstitute(static_cast<std::uint32_t>(previous + 1),
                                                      plan[i]);
      }
      previous = i;
      current[op.dst] = (plan[i].local || state_locals) ? static_cast<std::uint32_t>(i + 1) : 0;
      if (fold_result) {
        // The backward proof excludes all external inputs. Evaluate one
        // representative execution while binding the same logical operands.
        auto operand = [&](unsigned j) -> std::uint64_t {
          return j < inputs.count && inputs.inputs[j] == convention.result ? value : 0;
        };
        value = ScalarTransfer::Evaluate(op, operand(0), operand(1), operand(2));
      } else if (pure_result && has_integer_seed) {
        partial = ScalarResultAfter(op, inputs, roles, convention.result, partial);
      }
    }
    if (fold_result) result.constant_result = value;
    if (partial.Covers(UINT64_MAX)) {
      result.constant_result = partial.value;
      demanded = wide = 0;
    }
  };
  bool pure = true, identity_result = false;
  // A set read bit owns the demand for the current register version.
  // Final definitions are observable in full, private ones only through
  // their consumers. Reuse the same backward walk for both projections.
  std::array<std::uint64_t, 32> needs;
  ShiftCounts counts;
  auto next_live = end;
  for (auto i = graph.size() - 1; i-- > 0;) {
    if (!graph[i].operation || graph[i].leader) return {};
    const auto& op = *graph[i].operation;
    if (op.op == Op::kNop) {
      identity_result |= op.identity_write && op.dst == convention.result;
      continue;
    }
    const auto inputs = LocalInputs(op, roles);
    if (!inputs) {
      if (Branch(op.op) || op.op == Op::kReturn) return {};
      const auto effect = cursor.At(i, op, roles);
      // The flag write observes the full arithmetic result even when
      // the destination register is overwritten before its next read.
      if (op.flags && ScalarTransfer::ArithmeticRightOperand(op))
        RecordIntegerOperands(result, graph.size(), i, op, roles, UINT64_MAX);
      if (i + 1 == end && effect.plain_memory && effect.left < 32 && op.left < 32 &&
          (!op.memory.Indexed() || op.right < 32)) {
        store_target = 1u << effect.left;
        store_address = 1u << op.left;
        if (op.memory.Indexed()) store_address |= 1u << op.right;
      } else {
        store_target = 0;
      }
      if (PairLoad(op, effect) && (read & ~effect.preserved)) first_visible_use = i;
      // Reads of the old operands precede the successful definition.
      if (effect.defines) {
        const auto dst = std::uint32_t{1} << op.dst;
        // The suffix consumes the successful reads, not the incoming
        // registers they replace. Keep the usual per-site walk below for
        // local identities and fault-visible writes, including fallback.
        if (effect.plain_memory && i + 1 == read_count && register_only && memory_chain && return_width) {
          const auto external = read & ~entry.reads;
          if (((read & entry.reads) == entry.reads || (i == 0 && op.dst == convention.result)) &&
              !(external & ~convention.inputs) && external <= UINT8_MAX) {
            result.read_transform_bits = static_cast<std::uint8_t>(return_width);
            result.read_count = static_cast<std::uint8_t>(read_count);
            result.publish_last_read = op.dst != convention.result && !(overwritten & dst);
            result.memory_inputs = static_cast<std::uint8_t>(external);
            result.wide_memory_inputs = static_cast<std::uint8_t>(external & wide_reads);
          }
        }
        // The backward overwrite mask stops at every possible observer.
        // A surviving use needs only a local until that overwrite. With
        // no use, keep the access or flag update at the original site.
        if (overwritten & dst) {
          if (plan.empty()) plan.resize(graph.size());
          plan[i].local = (read & dst) != 0;
          plan[i].discard_result = !plan[i].local;
        }
        if (read & dst) first_visible_use = i;
        read &= ~dst;
      }
      register_only = false;
      read &= effect.preserved;
      read |= effect.Mask();
      next_live = end;
      if (effect.observes_state) {
        overwritten = 0;
      } else {
        // NZCV is still observable. Preserve its operand reads but allow
        // an intervening GPR overwrite to retire the old state write.
        if (effect.defines) overwritten |= std::uint32_t{1} << op.dst;
        memory_chain = false;
      }
      repeated = demanded = wide = cross_reads = 0;
      pure = false;
      continue;
    }
    const auto bit = std::uint32_t{1} << op.dst;
    if (overwritten & bit) {
      if (plan.empty()) plan.resize(graph.size());
      // No intervening read or effect observes this definition. Do not
      // make its operands live just because they occur in the encoding.
      if (!(read & bit)) {
        plan[i].dead = true;
        continue;
      }
      first_local = i;
      plan[i].local = true;
      if (!(repeated & bit) && next_live < end)
        plan[i].inline_next = ScalarBinding::CanChain(
            op, *graph[next_live].operation, roles, plan[next_live].inline_next);
      connected_outputs |= (cross_reads & bit) != 0;
    } else {
      if (read & bit) {
        connected_outputs = true;
        first_visible_use = i;
      }
      if (op.dst == convention.result) {
        return_width = op.bits;
        if (!(read & bit)) return_only = i;
      }
    }
    // Every live producer must be consumed by a later definition or
    // be the root of a return expression. Test before killing this version.
    memory_chain &= !inputs->reads_state &&
                    ((read & bit) || (register_only && !overwritten && op.dst == convention.result));
    next_live = i;
    cross_reads &= ~bit;
    register_only &= !inputs->reads_state;
    if (inputs->reads_state || op.dst != convention.result) pure = false;
    has_integer_seed |= SeedsIntegerFacts(op);
    if (!result_op) result_op = &op;
    const auto output = register_only && (overwritten & bit) ? needs[op.dst] : UINT64_MAX;
    RecordIntegerOperands(result, graph.size(), i, op, roles, output);
    bool external = false;
    overwritten |= bit;
    read &= ~bit;
    repeated &= ~bit;
    demanded &= ~bit;
    wide &= ~bit;
    wide_reads &= ~bit;
    for (unsigned j = 0; j < inputs->count; ++j) {
      const auto reg = inputs->inputs[j];
      if (reg == roles.zero) continue;
      const auto source = std::uint32_t{1} << reg;
      if (!(read & source)) needs[reg] = 0;
      repeated |= read & source;
      read |= source;
      if (memory_chain && ReadsUpperWord(op, j))
        wide_reads |= source;
      if (!register_only) continue;
      const auto required = ScalarTransfer::RequiredBits(op, j, output);
      if (required) cross_reads |= source & ~bit;
      needs[reg] |= required;
      if (required > UINT32_MAX) wide |= source;
      if (!pure) continue;
      if (reg == convention.result) {
        if (required) demanded |= source;
      } else if (required && !counts.Defer(op, j, convention.result, source)) {
        demanded |= source;
        external = true;
      }
    }
    if (pure) counts.Resolve(op, output, (read & bit) ? needs[op.dst] : 0, external, demanded);
  }
  demanded |= counts.pending;
  if (memory_chain && (overwritten & store_target) && !(overwritten & store_address) &&
      !(read & ~convention.inputs) && read <= UINT8_MAX) {
    result.computed_store = true;
    result.memory_inputs = static_cast<std::uint8_t>(read);
    result.wide_memory_inputs = static_cast<std::uint8_t>(read & wide_reads);
  }
  const unsigned result_bits = result_op ? result_op->bits : 0;
  const bool connected_leaf = register_only && connected_outputs && !pure;
  if (connected_leaf && return_width) {
    // ShiftCounts is specific to the single-result chain. In a computation
    // every output can independently observe a shift count.
    std::uint32_t inputs = read;
    for (auto regs = read; regs; regs &= regs - 1) {
      const auto reg = std::countr_zero(regs);
      if (!needs[reg]) inputs &= ~(std::uint32_t{1} << reg);
    }
    if (!(inputs & ~convention.inputs)) {
      result.extra_outputs = overwritten & ~(std::uint32_t{1} << convention.result);
      result.ignored_inputs = read & ~inputs;
      result.computation = {inputs, wide, convention.result, return_width};
      RecordPrecision(result.computation, needs);
    }
  }
  if (connected_leaf) {
    if (plan.empty()) plan.resize(graph.size());
    first_local = 0;
  }
  bind_run(pure && result_bits, !pure && !result.extra_outputs);
  // A connected register-only leaf reads immutable arguments and
  // definitions. Publishing reference outputs cannot change either.
  // Keep the result local if a later operation still consumes it.
  if (result.extra_outputs && return_only != end)
    plan[return_only].direct_return = true;
  // Preserve explicit pass-through evidence without inferring a return
  // value from a bare RET or from a discarded computation.
  if (pure && !result_bits && identity_result && convention.result < roles.size) {
    const auto bit = std::uint32_t{1} << convention.result;
    if (convention.inputs & bit) {
      result.result_storage_bits = 64;
      result.interface_facts = {bit, bit, convention.result, 64};
    }
  }
  if (pure && result_bits && !(demanded & ~convention.inputs)) {
    result.ignored_inputs = read & ~demanded;
    result.interface_facts = {demanded, wide, convention.result, result_bits};
    RecordPrecision(result.interface_facts, needs);
  }
  return result;
}

RegisterFacts ProveRegisterReads(const Flow& flow, const RegisterRoles& roles,
                                 std::optional<CallDomain> calls,
                                 std::uint32_t address_arguments, FrameCallProofs frame_calls,
                                 std::uint32_t environment_registers, bool entry_targets) {
  if (roles.Valid() && roles.size <= 32)
    address_arguments &= (UINT32_MAX >> (32 - roles.size)) & ~(std::uint32_t{1} << roles.zero);
  if (!roles.Valid() || roles.size > 32) return {};
  return RegisterValues({flow.graph, flow.leaders, flow.stack_indices,
                         flow.calls, flow.unwind_frame,
                         flow.TrackBases() || (address_arguments && flow.derives_stack), {},
                         flow.TrackAddressUses(), flow.link_modifiers, address_arguments,
                         calls ? FrameCallProofs{} : frame_calls,
                         environment_registers & (UINT32_MAX >> (32 - roles.size)) &
                             ~(std::uint32_t{1} << roles.zero), flow.stop_selector, entry_targets},
                        roles, calls)
      .Run();
}

RegisterFacts ProveCleanupReads(const CleanupPath& path,
                                const RegisterRoles& roles, FrameEntry entry) {
  if ((!path.stack_indices && !path.address_bases) || !roles.Valid() ||
      roles.size > 32)
    return {};
  const RegisterProjection projection{
      path.graph,           path.leaders, path.stack_indices, {}, false,
      path.address_bases != 0, entry};
  return RegisterValues(projection, roles, {}).Run();
}

bool FlagDependentScalarWriter(const Operation& op, const RegisterRoles& roles) {
  return ((detail::Selects(op.op) && !op.flags) || detail::UsesCarry(op.op)) && op.GeneralData() &&
         !op.left_stack && !op.right_stack && !op.destination_stack &&
         op.left_view == RegisterView::kGeneral && (op.bits == 32 || op.bits == 64) &&
         op.left < roles.size && op.right < roles.size && op.dst < roles.size && op.dst != roles.zero;
}

bool ScalarIntegerResult(const Operation& op, const RegisterRoles& roles) {
  return op.dst < roles.size && op.dst != roles.zero &&
         !op.destination_stack && !op.element_bits &&
         detail::ScalarTransfer::Describe(op, roles).has_value();
}

bool PureScalarWriter(const Operation& op, const RegisterRoles& roles) {
  return !op.flags && ScalarIntegerResult(op, roles);
}

std::optional<unsigned> ScalarIdentity(const Operation& op, const RegisterRoles& roles,
                                       std::uint32_t known_zero) {
  if (op.destination_stack || op.element_bits || op.dst >= roles.size ||
      op.dst == roles.zero || roles.size > 32) return {};
  const auto inputs = ScalarTransfer::Describe(op, roles);
  if (!inputs) return {};
  unsigned missing = 0;
  for (unsigned i = 0; i < inputs->count; ++i) {
    const auto reg = inputs->inputs[i];
    if (reg != roles.zero && !(known_zero & (1u << reg))) missing |= 1u << i;
  }
  if (detail::ExactScalarValue(op, *inputs, {}, missing) == 0) return roles.zero;
  if (op.bits != 64 || op.immediate) return {};
  if (inputs->count == 3 && (op.op == Op::kMultiplyAdd || op.op == Op::kMultiplySub)) {
    // Prove the delta independently of the accumulator. Long forms
    // extend both factors, but never truncate the accumulator.
    if (detail::ExactScalarValue(op, *inputs, {}, missing & 3u) == 0) return op.extra;
  }
  if (inputs->count != 2 || op.left_extension.width) return {};
  if (missing == 1 && (op.PreservesLeftPrefix() || ScalarTransfer::PreservesOperand(op, 0, 0)))
    return op.left;
  if (missing == 2 && !op.distance && !op.right_extension.width &&
      (op.op == Op::kAdd || ScalarTransfer::PreservesOperand(op, 1, 0)))
    return op.right;
  return {};
}

std::optional<ScalarReads> DescribeScalarReads(const Operation& op,
                                               const RegisterRoles& roles) {
  // P-only operations (including PTEST) and counts consume no GPRs.
  // WHILE and scalable memory addresses have independent scalar inputs.
  if (op.op == Op::kScalableElementCount || op.op == Op::kScalablePredicateInit ||
      op.ReadsScalablePredicates())
    return ScalarReads{};
  if (op.op == Op::kScalableBroadcast && !op.left_stack) {
    if (op.left >= roles.size || op.left >= 32 || op.left == roles.zero) return {};
    const auto input = std::uint32_t{1} << op.left;
    return ScalarReads{input, false, op.element_bits == 64 ? input : 0u};
  }
  if (op.op == Op::kScalableLengthAdd && !op.left_stack && !op.destination_stack) {
    if (op.left == roles.zero) return ScalarReads{};
    if (op.left >= roles.size || op.left >= 32) return {};
    const auto input = std::uint32_t{1} << op.left;
    return ScalarReads{input, false, input};
  }
  if (op.ScalableWhile()) {
    ScalarReads reads{0, false};
    for (auto reg : {op.left, op.right}) {
      if (reg == roles.zero) continue;
      if (reg >= roles.size || reg >= 32) return {};
      reads.registers |= std::uint32_t{1} << reg;
    }
    if (op.bits == 64) reads.wide = reads.registers;
    return reads;
  }
  const auto transfer = Describe(op, roles);
  if (!transfer) return {};
  ScalarReads reads{0, ReadsFlags(op.op)};
  for (unsigned i = 0; i < transfer->count; ++i) {
    const auto reg = transfer->inputs[i];
    if (reg == flags) {
      reads.flags = true;
    } else if (reg >= roles.size || reg >= 32) {
      return {};
    } else if (reg != roles.zero) {
      reads.registers |= std::uint32_t{1} << reg;
      if (ReadsUpperWord(op, i))
        reads.wide |= std::uint32_t{1} << reg;
    }
  }
  return reads;
}

const RegisterFacts::Read* RegisterFacts::Find(std::size_t instruction,
                                               Purpose purpose, unsigned argument) const {
  const auto found = std::lower_bound(reads.begin(), reads.end(), instruction,
                                      [](const Read& read, std::size_t index) {
                                        return read.instruction < index;
                                      });
  for (auto it = found; it != reads.end() && it->instruction == instruction;
       ++it)
    if (it->purpose == purpose &&
        ((purpose != Purpose::kFrameArgument && purpose != Purpose::kPossibleFrameMinimum &&
          purpose != Purpose::kPossibleFrameMaximum &&
          purpose != Purpose::kFrameMinimum && purpose != Purpose::kFrameMaximum &&
          purpose != Purpose::kFrameInteriorMinimum && purpose != Purpose::kFrameInteriorMaximum &&
          purpose != Purpose::kFrameOffsetMask &&
          purpose != Purpose::kForwardedAddress &&
          purpose != Purpose::kDerivedArgument && purpose != Purpose::kForwardedWord &&
          purpose != Purpose::kAddressUpdate && purpose != Purpose::kEnvironmentConstant &&
          purpose != Purpose::kEnvironmentInput && purpose != Purpose::kStopConstant &&
          purpose != Purpose::kForwardedConstant && purpose != Purpose::kPartialIndex) ||
         it->argument == argument))
      return &*it;
  return nullptr;
}
}  // namespace abcd::native
