// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <bit>
#include <compare>
#include <cstddef>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "abcd/graph/predicate_graph.h"
#include "abcd/ir/exception_routes.h"
#include "abcd/ir/integer_use.h"
#include "abcd/ir/memory_range.h"
#include "abcd/native/call_view.h"
#include "abcd/native/operation.h"

namespace abcd::native {
namespace detail {
struct IntegerCallFacts;
}
// Indexed by the original instruction, never by a copied or reordered graph.
enum class Transfer {
  kOriginal,
  kGuard,
  kElse,
  kRepeat,
  kExitTest,
  kLoopEnd,
  kWhile,
  kBreak,
  kContinue,
  kReturn,
  kFallthrough
};
enum class LoopKind { kNone, kPostTest, kPreTest, kUnconditional };
using PredicateJoin = graph::Junction;
struct LayoutPoint {
  std::size_t closes = 0;
  // A leaf can start or end nested groups, never both. Positive opens
  // parentheses and negative closes them. No expression tree is copied.
  std::ptrdiff_t grouping = 0;
  Transfer transfer = Transfer::kOriginal;
  LoopKind loop = LoopKind::kNone;
  bool negated = false;
  PredicateJoin after = PredicateJoin::kLeaf;
  bool label = false;
  // No branch enters this post-test directly. A continue to the test
  // would change meaning if the comparison moved inside the loop body.
  bool exclusive_latch = false;
  // Open C++ lowering must evaluate a local volatile access at this jump.
  bool open_progress = false;
};
// Physical instruction IDs remain stable when a structured traversal
// changes block order. Scope boundaries have no instruction of their own.
struct LayoutRange {
  enum class Kind {
    kBlock,
    kElse,
    kEnd,
    kLoop,
    kBreak,
    kContinue,
    kBeginScope,
    kEndScope,
    kLeave
  };
  Kind kind;
  std::size_t first = 0, end = 0;
};
// A nonzero operand names its defining instruction plus one. Width belongs
// to the definition. The consumer can read a different architectural view.
struct ScalarBinding {
  // In transfer order. A read-modify-write consumes the prior destination
  // as its first (insert) or second (merge) source, before defining a value.
  // For plain memory operations these hold store data, physical base
  // and physical index respectively, all before any result definition.
  // A plain return consumes left. A predicate has at most two inputs,
  // leaving accumulator for the value returned on a folded exit edge.
  std::uint32_t left = 0, right = 0, accumulator = 0;
  // A shared destination names the widest contributing definition.
  std::uint32_t destination = 0;
  bool local : 1 = false;
  // A non-observable write with no path to a live use or effect boundary.
  bool dead : 1 = false;
  // Only the normal register result is unused. Keep all operands, flags,
  // accesses, calls and fault edges at their original site.
  bool discard_result : 1 = false;
  // Final visible definition of a register in a multi-output computation.
  bool publish : 1 = false;
  // The sole consumer of this final, pure result is the typed return.
  bool direct_return : 1 = false;
  // A reused final definition without a helper still commits at its site.
  bool write_state : 1 = false;
  // The canonical name also receives the full incoming register at entry.
  bool entry_value : 1 = false;
  // The sole definition dominates every use in the final lexical layout.
  bool initialize : 1 = false;
  // Mutable storage has a separate identity from its first write. The
  // widest contributing definition owns the name. The first write may
  // be narrower. Neither fact licenses immutable substitution.
  bool declares_mutable : 1 = false;
  bool declared_in_body : 1 = false;
  // The shared declaration is emitted at its guard, not at either write.
  bool selected : 1 = false;
  // A private definition consumed once by the next live binary expression.
  bool inline_next : 1 = false;
  // Names describe a proved argument producer at its original definition.
  // They never substitute an entry snapshot for a local operand.
  bool member_address : 1 = false;
  bool reuse_field_address : 1 = false;
  bool element_address : 1 = false;
  bool carried_address : 1 = false;
  // The actual loaded value supplies a proved pointer operand. This is
  // a naming fact only, never a license to substitute its original base.
  bool loaded_address : 1 = false;
  // One physical writer in the sealed web, even if a label forces
  // declaration in the prologue. Never implies a single dynamic execution.
  bool single_writer : 1 = false;
  bool OwnsDefinition(std::size_t name) const {
    return !entry_value && !selected && !reuse_name && !dead && !discard_result &&
           (local || ((initialize || single_writer) && destination == name));
  }
  // Presentation anchor only. No proof that the store hit a frame slot.
  bool frame_write_anchor : 1 = false;
  bool repeated_address : 1 = false;
  // A mutable base and a primary call result both retain their scalar
  // name. Construct the record at the access from its current value.
  bool UsesLocalRecord() const { return !initialize || call_result_bits == 64; }
  bool loaded_field : 1 = false;
  bool relative_frame_field : 1 = false;
  bool reloaded_field : 1 = false;
  // Views belong to the loaded value. Each mask is indexed by log2
  // access bytes, from one byte through a 128-bit vector.
  std::uint8_t reading_elements : 5 = 0;
  std::uint8_t reading_byte_offsets : 5 = 0;
  bool HasReadingArrays() const { return reading_elements || reading_byte_offsets; }
  bool reading_subscript : 1 = false;
  bool dynamic_reading_base : 1 = false;
  bool entry_subscript : 1 = false;
  bool entry_store_data : 1 = false;
  // Candidate only. Conflicting intervals can withdraw the whole view.
  bool response_field : 1 = false;
  // One plus the proven entry register, independent of the access register.
  std::uint8_t entry_object : 6 = 0;
  // A later scalar operand refers to the immutable result of this pair.
  bool named_pair : 1 = false;
  bool capture_pair : 1 = false;
  // A physical read can feed an address through a copy or displacement.
  // This does not make its scalar storage an immutable pointer local.
  // A single result and the first lane are exclusive at any one site.
  bool first_address : 1 = false;
  bool second_address : 1 = false;
  void ObserveFieldAddress(artifact::LoadPart part) {
    first_address |= part == artifact::LoadPart::kSingle || part == artifact::LoadPart::kFirst;
    second_address |= part == artifact::LoadPart::kSecond;
  }
  std::array<bool, 2> FieldAddresses(bool pair) const {
    return {first_address || (!pair && loaded_address), second_address};
  }
  bool returned_address : 1 = false;
  // Destination points directly to a defining local, a literal producer
  // or the first copy of a by-value parameter. No intermediate storage.
  bool reuse_name : 1 = false;
  // All live writers agree on the full register literal. Read it from
  // the canonical definition. Publication remains a per-site decision.
  bool constant_web : 1 = false;
  // Value projection only. Operand bindings and observable writes remain
  // attached to their original instruction, even for a constant result.
  enum class Reduction : std::uint8_t { kNone, kZero, kLeft, kRight, kAccumulator, kLiteral };
  Reduction reduction : 3 = Reduction::kNone;
  bool ConstantResult() const {
    return reduction == Reduction::kZero || reduction == Reduction::kLiteral;
  }
  // Identifies the operation producing a local, not its storage type.
  enum class IntegerRole : std::uint8_t {
    kUnknown, kSignedHighProduct, kUnsignedHighProduct, kSignedQuotient, kUnsignedQuotient,
    kCountdown, kSignMask
  };
  IntegerRole integer_role : 3 = IntegerRole::kUnknown;
  // This site alone decrements the same-width mutable loop counter.
  bool decrement : 1 = false;
  // Per-access guest address arithmetic. Not an object or alias proof.
  bool local_subscript : 1 = false;
  // One-based index in the finalized element layouts (at most eight
  // entry slots). A positive remaining offset identifies the enclosing
  // record. Only zero denotes the actual array base.
  std::uint8_t array_view : 4 = 0;
  // One-based immutable ABI input shared by distinct subscript producers.
  // Only the base is common. Each site still evaluates its own index.
  std::uint8_t entry_array : 4 = 0;
  // One observed scalar at the exact address passed from an indexed ADD.
  std::uint8_t element_field_bits = 0;
  // The caller proves single use and adjacency. Substitution must not
  // suppress a state write, an output or a shared Phi initializer.
  bool CanSubstitute(std::uint32_t definition, const ScalarBinding& consumer) const {
    return (local || (initialize && destination == definition)) &&
           !write_state && !publish && !entry_value && !selected &&
           consumer.accumulator != definition &&
           ((consumer.left == definition) != (consumer.right == definition));
  }
  static bool PlainBinary(const Operation& op, const RegisterRoles& roles);
  // Two reads of one reaching value, with no conversion or observable
  // flags. Unsigned arithmetic preserves the operation's modular width.
  std::uint64_t SelfScale(const Operation& op) const {
    if (op.op != Op::kAdd || op.flags || op.immediate || !op.distance ||
        (op.bits != 32 && op.bits != 64) || op.distance >= op.bits ||
        op.shift != Shift::kLeft || op.left != op.right || left != right ||
        op.left_stack || op.right_stack || op.left_extension.width ||
        op.right_extension.width || !op.GeneralData() || op.symbolic_pc)
      return 0;
    return (std::uint64_t{1} << op.distance) + 1;
  }
  // Both operations must already satisfy PlainBinary. Only a pure, same-width
  // integer link may consume its right-hand prefix as a left operand.
  static constexpr bool CanCommuteBinary(Op op) {
    return op == Op::kAdd || op == Op::kAnd || op == Op::kOr || op == Op::kXor ||
           op == Op::kMultiplyAdd;
  }
  static bool CanChain(const Operation& producer, const Operation& consumer,
                       const RegisterRoles& roles, bool continues);
  // A call's instruction width does not describe its ABI result.
  std::uint8_t call_result_bits = 0;
  // For eligible binary links only. Keep mixed bitwise expressions explicit
  // and never reassociate the right operand of a left-associative operator.
  static constexpr bool NeedsGrouping(Op child, Op parent, bool right) {
    auto additive = [](Op op) { return op == Op::kAdd || op == Op::kSub; };
    if (child == parent || (additive(child) && additive(parent))) return right;
    return child != Op::kMultiplyAdd || !additive(parent);
  }
  unsigned DefinitionBits(unsigned operation_bits) const {
    return call_result_bits ? call_result_bits : operation_bits;
  }
};
struct LocalArgument {
  std::uint32_t site;
  std::uint8_t reg;
  // Reading snapshots only. One plus the caller's original base register.
  std::uint8_t caller_base = 0;
  // Width of a reading snapshot, never a callee signature constraint.
  std::uint8_t bits = 64;
  bool scalar_observation : 1 = false;
  // Multiple returning edges or a scalar bypass share mutable storage.
  bool joined_reply : 1 = false;
  // The representative is sampled once at the common use, not at each call.
  bool deferred_reply : 1 = false;
  // A pre-transfer read of a materialized web, or a one-based index
  // into ReadingOperands::joined_integers for a jump region.
  bool joined_input : 1 = false;
  bool inline_observation : 1 = false;
  // A necessary condition for a multi-field view, never a layout proof.
  bool repeated_base : 1 = false;
  std::uint32_t definition;
  constexpr LocalArgument(std::uint32_t site, unsigned reg, std::uint32_t definition)
      : site(site), reg(static_cast<std::uint8_t>(reg)), definition(definition) {}
};
struct ScalarPlan {
  // Secondary results share an instruction ordinal. Keep the component
  // separate from single-result IDs and helper output references.
  struct PairRead {
    std::uint32_t site, producer;
    std::uint8_t reg, component;
    // A structured path may jump past the load's lexical declaration.
    // Only the first validated use requests function-scope storage.
    bool declare_snapshot = false;
  };
  std::vector<PairRead> pair_reads;
  const PairRead* PairOperand(std::size_t site, unsigned reg) const;
  // Reading annotations may refer to a stable definition without
  // re-evaluating it. This says nothing about the callee's interface.
  bool ImmutableReadingOperand(std::uint32_t definition) const;
  // Only computed nonzero literals need storage. Physical site order is
  // preserved even when the final structured layout visits blocks out of order.
  struct FoldedLiteral {
    std::uint32_t site;
    std::uint64_t value;
  };
  std::vector<FoldedLiteral> folded_literals;
  std::uint64_t LiteralAt(std::size_t site) const;
  // Physical sites with a local base read. A candidate earns a use only
  // after join sealing, storage selection and lexical placement.
  std::vector<std::uint32_t> local_base_sites;
  // Local operands may also require publication before a faulting call.
  // Ordered by physical call site, then by argument register.
  std::vector<LocalArgument> call_arguments;
  std::span<const LocalArgument> ArgumentsAt(std::size_t site) const;
  // Per-site writes. In reading views the first writer's row identifies
  // the slot. Subsequent rows can reference that same mutable name.
  std::vector<LocalArgument> call_outputs;
  std::uint32_t output_names = 0;
  std::span<const LocalArgument> OutputsAt(std::size_t site) const;
  std::vector<ScalarBinding> bindings;
  bool Elided(std::size_t site, const Operation& op) const {
    return op.op == Op::kNop || (!bindings.empty() && bindings[site].dead);
  }
  // Each leading read supplies a distinct register. All but the last must
  // be visible to the next fault site, even for the eventual result slot.
  std::uint8_t read_transform_bits = 0, read_count = 0;
  bool publish_last_read = false;
  // Live moves and literals may have private names even without state writes.
  bool has_reusable_values = false;
  // The dual case computes a value before the final store.
  bool computed_store = false;
  std::uint8_t memory_inputs = 0, wide_memory_inputs = 0;
  // Optional, indexed by instruction before local storage coalescing.
  // Each logical operand retains its own demand, even for repeated reads.
  std::vector<std::array<ir::IntegerUses, 2>> integer_operands;
  // Select the richer transfer domain only for a potential high product.
  bool has_high_product = false;
  artifact::ScalarInterface interface_facts{};
  // A helper with extra writes cannot replace a call via interface_facts.
  artifact::ScalarInterface computation{};
  std::uint32_t extra_outputs = 0;
  // Only outputs assigned by this body need local storage. Other outputs
  // can be passed through to the terminal callee by reference.
  std::uint32_t local_outputs = 0;
  // Indexed by the same register IDs as local_outputs. Incoming values
  // and conflicting definitions preclude a specific operation name.
  std::array<ScalarBinding::IntegerRole, 32> output_roles{};
  // Mutable storage may be narrower than the architectural output slot.
  std::uint32_t wide_local_outputs = 0;
  // A single storage definition in the non-reentrant entry block. Its
  // initializer can still read the original input of the same register.
  std::uint32_t entry_constants = 0;

  const artifact::ScalarInterface& BodyInterface() const {
    return extra_outputs ? computation : interface_facts;
  }
  // Multi-block results can be read by predicates or returned on several paths.
  unsigned result_storage_bits = 0;
  // Half-open arms [predicate_count, fallthrough_end) and [target, join).
  // An empty arm supplies the proven incoming result argument.
  struct Selection {
    std::uint32_t predicate_count = 0;
    std::uint32_t fallthrough_end = 0;
    std::uint32_t target = 0;
    std::uint32_t join = 0;
    // The join owns a local only when a continuation consumes it. Both
    // explicit definitions and entry-connected values use this same view.
    std::uint32_t phi = 0;
    // The physical join can precede the first live use.
    std::uint32_t phi_use = 0;
    std::uint8_t phi_bits = 0, entry_bits = 0;
    bool fallthrough_entry = false;
    bool left = false, right = false;
    // A branch-private definition must remain under its original guard.
    bool scoped = false;
  } selection;
  // Referenced entry registers whose bits cannot affect any observation.
  // Only these inputs may be replaced by a typed zero in scalar syntax.
  std::uint32_t ignored_inputs = 0;
  // Pure straight-line result or a proven common value on all terminating paths.
  // This fact belongs to the return interface, not to intermediate registers.
  std::optional<std::uint64_t> constant_result;
};
struct ControlLayout;
void PlanValueReuse(ControlLayout& layout, std::span<const Point> graph, const RegisterRoles& roles);
ScalarPlan PlanScalarLocals(std::span<const Point> graph,
                            const RegisterRoles& roles,
                            ScalarConvention convention,
                            const ControlLayout* layout = nullptr);

// A call through register state may also have a memory parameter. Keep its
// normal return in the same entry as the address demand, without granting
// permission to substitute a typed reader for an arbitrary state adapter.
struct StateReturn {
  std::uint16_t inputs = 0;
  std::uint8_t result_register = 0, bits = 0;
  std::uint16_t narrow = 0, references = 0;
  bool commit = false;

  constexpr std::uint32_t Wide() const { return inputs & ~std::uint32_t{narrow}; }
  artifact::ScalarInterface Signature() const {
    return {inputs, Wide(), result_register, bits};
  }
};
struct ParameterWriteRanges {
  unsigned slot;
  std::vector<ir::MemoryRange> bytes;
};

struct StateCall {
  std::size_t site;
  artifact::AddressInputs inputs;
  std::optional<unsigned> load_result{};
  std::uint32_t retained = 0;
  bool observed = false;
  std::uint8_t index_input = 0, index_width = 0;
  std::uint8_t load_bits = 64;
  bool signed_index = false;
  // Sealed write footprint, independent of the callable interface. Applies
  // only to the normal continuation and never preserves volatile registers.
  bool preserves_caller_frame = false;
  // Includes transitive writes and restores. Unknown by default. A frame
  // footprint or an explicit signature alone cannot prove this mask.
  std::uint32_t preserved_writes = UINT32_MAX;

  // A nonzero width with no data register represents a zero store.
  std::optional<unsigned> store_input{};
  unsigned store_bits = 0;
  // Absence cannot establish a frame footprint, even at offset zero.
  std::optional<std::int32_t> store_displacement{};
  bool frame_store = false;  // Established by the caller's ABI transfer.
  std::uint8_t scalar_inputs = 0, wide_inputs = 0;
  std::optional<unsigned> store_output{};
  // Initial destination only. This calling interface never certifies how
  // many accesses occur or preserves any other register across the call.
  std::optional<unsigned> load_destination{};
  StateReturn normal{};
  // Immutable after the callee's proof closes. Owned by the call index.
  std::span<const artifact::ParameterLayout> parameter_layouts{};
  std::span<const artifact::ElementLayout> element_layouts{};
  const detail::IntegerCallFacts* integers = nullptr;
  // Complete may-write set grouped by callee input. Different inputs may
  // alias. Borrowed from the same published record as the signature.
  std::span<const ParameterWriteRanges> parameter_writes{};
  std::optional<std::uint8_t> store_index_shift{};

  // A single transfer is definite at its own call site. Across a
  // conditional tail it contributes only a possible write.
  std::optional<ir::MemoryRange> FixedStoreRange(std::optional<std::int64_t> indexed_offset = {}) const {
    if (index_width ? (!store_index_shift || !indexed_offset) : !store_displacement) return {};
    if (!std::has_single_bit(inputs.writes) ||
        !std::has_single_bit(store_bits) || store_bits < 8 || store_bits > 64)
      return {};
    const std::int64_t start = index_width ? *indexed_offset : *store_displacement;
    const auto end = ir::MemoryRange::Shift(start, store_bits / 8);
    if (!end) return {};
    return ir::MemoryRange{start, *end};
  }

  // The callee uses the architectural state even when it has an explicit
  // signature. Neither address demands alone nor a reader prove this shape.
  bool ValidStateful(const RegisterRoles& roles, ScalarConvention convention) const {
    return normal.inputs && !(normal.inputs & ~convention.inputs) &&
           !(normal.narrow & ~normal.inputs) && !(normal.references & ~normal.Wide()) &&
           normal.result_register == convention.result && normal.result_register < roles.size &&
           normal.result_register != roles.zero && (normal.bits == 32 || normal.bits == 64) &&
           !(inputs.Registers() & ~normal.Wide()) && !load_result && !store_bits &&
           !store_input && !store_output && !frame_store && !load_destination &&
           (roles.zero >= 16 || !(normal.inputs & (1u << roles.zero))) &&
           (roles.size >= 16 || !(normal.inputs >> roles.size));
  }

  artifact::MemoryParameters Parameters() const {
    return {static_cast<std::uint8_t>(std::countr_zero(inputs.Registers())),
            index_input, index_width, signed_index, scalar_inputs, wide_inputs, store_index_shift};
  }

  bool ValidSignature(const RegisterRoles& roles, ScalarConvention convention) const {
    if (normal.bits || (wide_inputs & ~scalar_inputs)) return false;
    if (load_result) {
      const auto loaded = load_destination.value_or(*load_result);
      if (store_bits || store_input || store_output || inputs.writes || frame_store ||
          *load_result != convention.result || *load_result >= roles.size || *load_result >= 32 ||
          loaded >= roles.size || loaded >= 32 || loaded == roles.zero ||
          (scalar_inputs & (std::uint32_t{1} << loaded)) ||
          (load_bits != 32 && load_bits != 64)) return false;
    } else {
      if (load_destination || inputs.reads || (!store_output && scalar_inputs) ||
          (store_input && *store_input >= roles.size) ||
          (store_bits != 8 && store_bits != 16 &&
           store_bits != 32 && store_bits != 64)) return false;
    }
    const auto base = inputs.Registers();
    if (store_output && (store_input || *store_output >= roles.size || *store_output >= 32 ||
                         *store_output == roles.zero || (base & (1u << *store_output)) ||
                         (index_width && index_input == *store_output))) return false;
    if (!std::has_single_bit(base) ||
        (index_width && index_width != 32 && index_width != 64) ||
        inputs.indexed != (index_width ? base : 0u) ||
        (signed_index && index_width != 32) ||
        (!index_width && index_input) || index_input >= roles.size || index_input >= 32) return false;
    const auto operands = OperandMask();
    return !(operands & ~convention.inputs) &&
           (roles.zero >= 32 || !(operands & (std::uint32_t{1} << roles.zero))) &&
           (roles.size >= 32 || !(operands >> roles.size));
  }

  // The indexed mask identifies base registers, not the offset operand.
  constexpr std::uint32_t OperandMask() const {
    return inputs.reads | inputs.writes | scalar_inputs |
           (index_width && index_input < 32 ? std::uint32_t{1} << index_input : 0u) |
           (store_input && *store_input < 32 ? std::uint32_t{1} << *store_input : 0u);
  }
};
struct ScalarCall {
  std::size_t site;
  artifact::ScalarInterface scalar;
  std::uint32_t extra_outputs = 0;
  bool preserves_caller_frame = false;
  // Borrowed from the same immutable record as the ABI signature.
  const detail::IntegerCallFacts* integers = nullptr;
};
struct FrameAccess {
  std::size_t site;
  ir::MemoryRange range;
  // The exact entry value stored at this site, never a slot-wide alias.
  std::optional<std::uint8_t> stored_input{};
  // One witness per sealed call, set only after all translated may-write
  // intervals have been submitted to this same frame plan.
  bool complete_call_footprint : 1 = false;
  // The ABI located this entire store in the active frame. Valid only
  // until SP changes, independently of the register used for addressing.
  bool active_frame_store : 1 = false;
  // One of several possible addresses. Only participates in overlap checks.
  bool possible_store : 1 = false;
  // Multiple loads of this exact, non-overlapping frame interval.
  bool repeated_load : 1 = false;
  // Presentation only. The storage identity survives a may-write, the value does not.
  bool stack_view : 1 = false;
  enum class Reload : std::uint8_t { kNone, kStoredLocal, kPriorRead, kPossibleWrite };
  Reload reload : 2 = Reload::kNone;
  // One-based site. A possible write identifies order only, never data.
  std::uint32_t reload_site = 0;
  std::uint32_t ReloadedLocal() const {
    return reload == Reload::kStoredLocal || reload == Reload::kPriorRead ? reload_site : 0;
  }
};
struct FramePlan {
  std::vector<artifact::FrameSlot> slots;
  std::vector<FrameAccess> accesses;
  // Stores and bounded calls outside every retained interval. Local to
  // this layout, never a guarantee about the caller's entire frame.
  std::vector<std::size_t> isolated_stores;
  // Only accepted intervals can supply an integer parameter origin.
  bool signed_reload = false;
  // The entry-relative offset identifies storage, never a cached value.
  const FrameAccess* At(std::size_t site) const {
    if (accesses.empty() || site < accesses.front().site || site > accesses.back().site)
      return nullptr;
    return FindAccess(site);
  }

 private:
  const FrameAccess* FindAccess(std::size_t site) const;
};
// One validated, nonempty footprint per site. Only intervals starting below
// entry SP can overlap local storage.
FramePlan PlanFrameSlots(std::span<const Point> graph, const RegisterRoles& roles,
                         std::vector<FrameAccess> accesses);
struct AddressUse {
  std::size_t site;
  unsigned input;
  std::uint64_t displacement;
  artifact::AddressIndex index{};
  // The physical index is already included in displacement, even when
  // its contribution is zero. An independent base index may still exist.
  bool folded_offset = false;
  // One-based physical definition from the sealed register projection.
  // An equal affine expression at a Phi does not identify a producer.
  std::uint32_t base_definition = 0;
  // A direct register-offset access can still use its physical index when
  // the origin is outside the ABI. A split calculation cannot drop a term.
  bool CanNameBase(const Operation& op, std::uint32_t inputs) const {
    if (op.memory.mode == AddressMode::kRuntimeScaled) return false;
    return !index.width || (inputs & (std::uint32_t{1} << index.input)) ||
           (!folded_offset && op.memory.mode == AddressMode::kRegisterOffset);
  }
};
// Scope zero denotes the prologue. Other IDs follow lexical openings
// in final layout order, independent of physical instruction indices.
struct LocalDeclaration {
  std::uint32_t scope, name;
};
struct SelectionValue {
  // Half-open instruction intervals, each yielding one pure expression.
  std::uint32_t name, fallthrough_begin, fallthrough_end, taken_begin, taken_end;
};
struct LocalSelection {
  std::uint32_t guard, last, target, join, name;
  // A zero name selects the observable output slot instead of a private Phi.
  std::uint32_t output = 0;
  // Single results use the arm boundaries above without a side table.
  std::uint32_t first_value = 0, value_count = 0;
};
// A wrapper still owns the original machine state. Only operand occurrences
// proven to read the entry version may use a parameter in the body.
struct StatefulPlan {
  artifact::ScalarInterface signature{};
  artifact::ParameterRoles roles{};
  std::vector<std::uint32_t> entry_reads;
  std::uint32_t references = 0;
  std::optional<std::size_t> named_result;
  // Every reaching scalar definition publishes the same-width result.
  bool joined_result = false;
  std::size_t joined_initializer = SIZE_MAX;
  bool Joins(unsigned reg) const {
    return joined_result && reg == signature.result_register;
  }
  // Later effects can fault and observe the completed definition.
  bool publish_at_definition = false;
  bool declare_at_definition = false;
  // Only a pure register expression may cross stack restoration.
  bool direct_return = false;
  // Every normal exit transfers its pending result to the same adapter.
  bool forward_tail_result = false;
  // Separate exits may call the same producer at distinct sites.
  std::vector<std::size_t> forwarded_calls;
  std::vector<artifact::ReturnSelection> return_selections;
  // One pair per proven reaching call. Neither index is a byte offset.
  struct ReloadOrigin { std::size_t load, call; };
  std::vector<ReloadOrigin> reload_origins;
  struct JoinedBase {
    struct Use { std::size_t site, selection; };
    std::vector<std::size_t> calls;
    std::vector<Use> uses;
    std::vector<std::size_t> slice_sites{};
  };
  std::vector<JoinedBase> joined_bases;
  bool AdapterCommitsResult() const {
    return (named_result && !publish_at_definition) || forward_tail_result;
  }
  bool Aliases(unsigned reg) const {
    return reg < 32 && (references & (1u << reg));
  }
  bool Reads(std::size_t site, unsigned reg) const {
    return Aliases(reg) || (site < entry_reads.size() && reg < 32 && (entry_reads[site] & (1u << reg)));
  }
};
// A memory operation can define a second, independent result on success.
// This binding names only the updated address, never the data result.
struct AddressUpdate {
  std::size_t definition, call;
  unsigned reg;
};
// A reload or identity copy carries an address. It does not recompute
// the displacement. The name follows this immutable local definition.
struct CarriedAddress {
  std::uint32_t definition;
  std::int64_t displacement;
};
// The ADD or SUB owns the argument address. This sparse proof describes a
// further scalar access in a callee, not a local transfer.
struct FieldBaseUse {
  std::uint32_t definition;
  unsigned bits;
  std::int64_t offset;
  bool operator==(const FieldBaseUse&) const = default;
};
// Only the immutable definition at this site can consume the view.
struct SubobjectUse {
  enum class Kind { kRecord, kLocal, kReload };
  std::size_t site, view;
  Kind kind;
  bool operator==(const SubobjectUse&) const = default;
};
// Owned by one reading recovery. SSA identities are replaced by one-based
// producer sites before the workspace expires. No contract flows back.
struct ReadingOrigins {
  std::vector<artifact::ReadingInput>& output;
  std::vector<artifact::ReadingCallPosition>& positions;
  std::uint64_t base;
  std::span<const artifact::Function> functions;
  bool image_relative = false;
  // Borrowed from the call-free entry proof for this reading only.
  std::span<const artifact::EntryStop> entry_stops{};
  bool MatchesCall(std::span<const Point> graph, std::size_t site,
                   const artifact::ReadingCall& call, const RegisterRoles& roles) const;
  std::vector<LocalArgument> producers{};
  // Indexed by the final writer in this projection. Retain the original
  // PC or stack address instruction for rebasing or sampling SP.
  struct PreparedValue {
    std::uint64_t value;
    std::optional<std::uint32_t> anchor_site;
  };
  using PreparedValues = std::map<std::uint32_t, PreparedValue>;
  // Only an unindexed value can replace the expression at a writer.
  // A stack sample additionally needs one dynamic occurrence per walk.
  static void PrepareValue(PreparedValues& values, std::uint32_t writer,
                           const artifact::ReadingCall::BaseSource& source,
                           std::uint32_t anchor, const auto& single) {
    using Kind = artifact::ReadingCall::BaseSource::Kind;
    if (source.computed_index) return;
    if (source.kind == Kind::kConstant)
      values.try_emplace(writer, source.value, std::nullopt);
    else if (source.kind == Kind::kPcRelative ||
             (source.kind == Kind::kStackPointer && anchor <= UINT32_MAX / 4 &&
              std::in_range<std::int32_t>(std::bit_cast<std::int64_t>(source.value)) && single(anchor)))
      values.try_emplace(writer, source.value, anchor);
  }
  PreparedValues prepared_values{};
  struct TargetBase {
    std::size_t call;
    artifact::ReadingCall::BaseSource source;
    std::optional<artifact::ReadingCall::TargetRoot> root{};
    std::vector<artifact::ReadingCall::RetainedLoad> retained{};
  };
  std::vector<TargetBase> target_bases{};
  struct BaseLoad {
    std::size_t site;
    artifact::LoadPart part;
    std::optional<artifact::ReadingCall::BaseSource> source{};
    artifact::AddressMembers pointee{};
    std::vector<artifact::LocalDereference> accesses{};
    bool valid = true;
    bool address = false;
  };
  std::vector<BaseLoad> base_load_sites{};
  std::vector<artifact::TargetBaseSelection> base_selections{};
  std::vector<artifact::ReadingStackWrite> stack_writes{};
  // Physical instruction order, valid only for the current lexical layout.
  std::vector<LocalArgument> join_reads{};
  // Low words and full vectors have distinct types and clobber rules.
  // Keep their proofs separate even when a register changes view.
  static std::uint32_t VectorWords(const Operation& op, RegisterView view) {
    if (op.dst >= 32) return 0;
    const auto first = 1u << op.dst;
    if (!op.AccessesMemory()) {
      // A fixed calculation supplies its result only after completion.
      // Lane inserts and high-half writes instead preserve part of the
      // old register and use the byte-range invalidation path.
      if ((op.data_view != RegisterView::kVectorLow && op.data_view != RegisterView::kVectorFull) ||
          !op.HasFixedDataResult() || op.op == Op::kInsertLane || op.ReadsScalableLength() ||
          op.SystemAccess() || op.EnvironmentTransfer()) return 0;
      if (view == RegisterView::kVectorFull)
        return op.data_view == view && op.bits == 128 ? first : 0;
      if (view != RegisterView::kVectorLow) return 0;
      return op.bits == 8 || op.bits == 16 || op.bits == 32 || op.bits == 64 || op.bits == 128
                 ? first : 0;
    }
    // Name only the vector data. Address evaluation and base writeback
    // stay on the original memory operation, including its fault boundary.
    const auto& access = op.memory;
    const bool low = op.data_view == RegisterView::kVectorLow &&
                     (op.bits == 8 || op.bits == 16 || op.bits == 32 || op.bits == 64);
    const bool full = op.data_view == RegisterView::kVectorFull && op.bits == 128;
    // A full load also defines the low word. The converse is not a
    // proof of a full-width source, and stores consume their own view.
    if (op.data_view != view && !(full && op.op == Op::kLoad && view == RegisterView::kVectorLow))
      return 0;
    if ((!low && !full) ||
        access.bits != op.bits || access.discard_result ||
        (!op.PlainVectorDataTransfer() && !op.PlainLiteralLoad())) return 0;
    if (!access.pair) return first;
    if (op.bits < 32 || access.Indexed() || access.second >= 32 ||
        (op.op == Op::kLoad && op.dst == access.second)) return 0;
    return first | (1u << access.second);
  }
  struct VectorObservations {
    std::uint32_t registers = 0;
    // Each physical store may have a different subset of named operands.
    std::map<std::size_t, std::uint32_t> stores{};
    std::vector<std::uint32_t> refresh{};  // parallel to reading_calls when needed
  };
  VectorObservations low_words{}, full_vectors{};
  std::uint32_t NamedVectorWords(std::size_t site, const Operation& op) const {
    const auto& values = op.data_view == RegisterView::kVectorFull ? full_vectors : low_words;
    if (!values.registers || op.GeneralData()) return 0;
    if (op.op == Op::kLoad) return values.registers & VectorWords(op, op.data_view);
    const auto found = values.stores.find(site);
    return found == values.stores.end() ? 0 : found->second;
  }
  std::uint32_t entry_indices = 0;
  // One address view per origin, width and stride. Different views may
  // alias, and equal origins do not imply equal index values.
  struct EntryArray {
    unsigned bytes, reg;
    std::int64_t delta;
    unsigned stride;
    auto operator<=>(const EntryArray&) const = default;
  };
  std::set<EntryArray> entry_arrays{};
  artifact::ReadingStrides EntryStrides() const {
    artifact::ReadingStrides strides{};
    for (const auto& array : entry_arrays)
      if (array.stride == array.bytes)
        strides[std::countr_zero(array.bytes)] |= std::uint32_t{1} << array.reg;
    return strides;
  }
  std::vector<artifact::ReadingRecord> records{};
  std::vector<artifact::ReadingAccess> fixed_accesses{};
  // Only adjusted entry-relative operands, keyed by projection site.
  // Never change the machine operand or a different projection's offset.
  std::map<std::size_t, std::int64_t> entry_deltas{};
  std::int64_t EntryDelta(std::size_t site) const {
    const auto it = entry_deltas.find(site);
    return it == entry_deltas.end() ? 0 : it->second;
  }
  std::uint32_t record_bases = 0;
  // Entry-relative memory uses survive layout conflicts. These describe
  // observed operands only, never a complete set of function parameters.
  artifact::AddressInputs entry_bases{};
  // Dense secondary SSA names, not architectural register numbers.
  // Materialized only when a normal-edge observation has field accesses.
  std::vector<artifact::AddressMembers> response_fields{};
  // Reading-only conditional relationships. Neither a use nor a preservation proof.
  struct PriorObservation {
    std::uint32_t writer = 0, first_call = 0;  // one-based sites
  };
  std::vector<PriorObservation> prior_observations{};
  // One representative access per named field, keyed by the physical
  // pointer definition. Zero denotes a register-relative addressing recipe,
  // never a captured pointer. Reloads never share a value definition.
  struct LoadedField {
    std::uint32_t definition, site;
    bool second = false;
    // Definition zero samples a live base. Keep SP and the frame
    // register in separate coordinate systems even at equal offsets.
    bool current_frame = false;
    // Union of proven address reads of this exact local interval.
    bool address = false;
    std::int64_t Offset(const Operation& op) const {
      return op.AccessDisplacement(second ? op.memory.bits / 8 : 0);
    }
  };
  std::vector<LoadedField> loaded_fields{};
  // A shared relative layout, never a shared value or object identity.
  struct ReloadLayout {
    std::uint32_t load;
    artifact::AddressMembers members;
  };
  std::vector<ReloadLayout> reload_layouts{};
  const artifact::AddressMembers* ResponseFields(std::size_t output) const {
    return output < response_fields.size() && !response_fields[output].empty()
               ? &response_fields[output] : nullptr;
  }
};
// Ordered projection of two independent 32-bit components in a low word.
// Input IDs are one-based producer sites. Zero denotes a memory input.
struct PackedWord {
  std::uint32_t site, left, right;
  bool required = false;
};
std::vector<PackedWord> PlanPackedWords(std::span<const Point> graph);

struct ControlLayout {
  std::span<const std::size_t> jump_entries{};
  bool jump_range_exit = false;
  bool jump_registers = false;
  std::vector<PackedWord> packed_words;
  std::span<const artifact::ReadingCall> reading_calls{};
  ReadingOrigins* reading_origins = nullptr;
  // Optional architectural observation on normal resume. No signature fact.
  unsigned reading_register = 32;
  // Resolve a single snapshot, excluding joins and mutable local names.
  std::optional<std::uint32_t> ReplySite(std::uint32_t definition, unsigned reg) const;
  std::optional<std::uint64_t> open_call_base{};
  // Present only while emitting a load-relative adapter. The base above
  // and all physical witnesses remain in the same linked image.
  std::optional<std::size_t> open_image_function{};
  std::span<const GuardedCall> dispatch{};
  // Guard restored state before a tail transfers control to another body.
  ReturnChecks transfer_checks{};
  std::span<const artifact::CallFrameCheck> call_frame_checks{};
  std::span<const std::size_t> checked_dependencies{};
  // Disjoint, in lexical order. Each consumes its predicate exactly once.
  std::vector<LocalSelection> local_selections;
  std::vector<SelectionValue> selection_values;
  // Empty when all mutable names can use the existing prologue.
  std::vector<LocalDeclaration> local_declarations;
  // In latch order. Only locals whose lifetime includes the normal exit.
  std::vector<LocalArgument> loop_publications;
  std::vector<LayoutPoint> points;
  std::vector<LayoutRange> ranges;
  ScalarPlan scalars;
  StatefulPlan stateful;
  FramePlan frame;
  // Only proven calls, ordered by instruction identity, not emission order.
  std::vector<ScalarCall> scalar_calls;
  std::span<const StateCall> state_calls{};
  std::optional<unsigned> load_result{};
  artifact::MemoryParameters memory_parameters{};
  // Physical source, including the target zero register when applicable.
  std::optional<unsigned> store_operand{};
  artifact::AddressInputs addresses{};
  std::vector<artifact::AddressField> address_fields;
  // Original sites in execution graph order. A load stores its own site,
  // a store the independent load on which it depends. Borrow no member
  // pointers across promotion or removal of a provisional field.
  struct FieldSite {
    std::size_t site, load;
    unsigned base;
  };
  std::vector<FieldSite> field_sites;
  // A local partial layout is printable but cannot describe the whole
  // observed parameter across a call.
  std::uint32_t complete_fields = 0;
  std::vector<artifact::ParameterLayout> parameter_layouts;
  std::vector<artifact::LocalDereference> local_dereferences;
  std::vector<artifact::ReturnedAddress> returned_addresses;
  std::vector<artifact::LocalAddressUse> local_address_uses;
  std::vector<artifact::PointeeLayout> pointee_layouts;
  // One row per materialized address, not per field access.
  struct PointeeSite {
    std::size_t offset, layout;
    bool operator==(const PointeeSite&) const = default;
  };
  std::vector<PointeeSite> pointee_elements;
  std::vector<artifact::JoinedPointee> joined_pointees;
  struct JoinedField {
    std::size_t offset, layout;
    std::optional<std::size_t> index_offset;
    bool through_copy;
  };
  std::vector<JoinedField> joined_fields;
  std::vector<PointeeSite> joined_elements;
  // One-based immutable definition, owning layout and dimension.
  struct JoinedSlice { std::size_t name, layout, level; };
  std::vector<JoinedSlice> joined_slices;
  std::vector<artifact::ReloadedPointeeLayout> reloaded_pointee_layouts;
  // Index by physical reload offset for declaration and use sites alike.
  std::vector<PointeeSite> reloaded_pointees;
  std::vector<artifact::CallPointeeLayout> call_pointee_layouts;
  // Indexed by physical definition. A scalar projection needs no record
  // declaration, member vector or second index of its own.
  struct CallView {
    struct Field {
      std::int64_t displacement;
      unsigned bits;
    };
    std::size_t offset;
    std::variant<std::size_t, Field> projection;  // Record index or sole field.
  };
  std::vector<CallView> call_pointees;
  std::vector<artifact::ElementLayout> element_layouts;
  std::vector<artifact::ArgumentLayout> argument_layouts;
  std::vector<artifact::SubobjectLayout> subobjects;
  std::vector<SubobjectUse> subobject_uses;
  // Allocated only for nested declarations. Indices parallel address_fields.
  std::vector<std::optional<std::size_t>> field_parents;
  std::vector<AddressUpdate> address_updates;
  std::vector<CarriedAddress> carried_addresses;
  std::vector<FieldBaseUse> field_bases;
  // One interval per entry base, with a common displacement and stride.
  // Groups of disjoint fields have their own proof in address_fields.
  std::uint32_t element_arrays = 0;
  std::uint32_t strided_fields = 0;
  // Subset of element_arrays whose consumers use one immutable entry
  // index, including its width, extension and signed coefficient.
  std::uint32_t shared_elements = 0;
  // For mixed subscripts keep only a representative indexed_accesses
  // slot for each repeated selection, ordered by base and full index.
  std::vector<std::size_t> repeated_elements;
  void PlanRepeatedElements(std::uint32_t mixed);
  std::size_t RepeatedElement(unsigned base, artifact::AddressIndex index) const;
  // One fixed local interval with repeated accesses or a pointer use. Its
  // coordinates belong to the final parameter layout, not a record.
  std::uint32_t scalar_fields = 0;
  std::uint32_t index_inputs = 0;
  std::vector<artifact::IndexedAccess> indexed_accesses;
  // Borrowed from the sealed register facts until rendering completes.
  std::span<const AddressUse> address_uses{};

  bool LoadedAddress(std::size_t site) const {
    return site < scalars.bindings.size() && scalars.bindings[site].loaded_address;
  }
  // Zero for independent views, otherwise one plus the first matching
  // entry slot. Only the declaration is shared, never its address or effects.
  std::array<std::uint8_t, 32> SharedRecordOwners() const;
  const artifact::AddressField* Field(unsigned base, std::int64_t displacement,
                                      artifact::AddressIndex index) const;
  const artifact::AddressField* TransferField(const Operation& op, const AddressUse* use) const;
  const SubobjectUse* SubobjectAt(std::size_t site) const;
  const FieldBaseUse* FieldBaseAt(std::size_t definition) const;

  // A named base can still consume a physical register index. Keep the
  // two choices consistent between local demand and source generation.
  bool NamedBase(const Operation& op, const AddressUse* use) const {
    const auto input = use ? use->input : op.left;
    return op.AccessesMemory() && op.ReadsAddressBase() && input < 32 &&
           (addresses.Registers() & (std::uint32_t{1} << input)) &&
           (use ? use->CanNameBase(op, index_inputs) : address_uses.empty());
  }
  bool NamedIndex(const AddressUse* use) const {
    return use && use->index.width && (index_inputs & (std::uint32_t{1} << use->index.input));
  }
};
void PlanLoopPublications(ControlLayout& layout, std::span<const Point> graph,
                          const RegisterRoles& roles);
void PlanLocalDeclarations(ControlLayout& layout, std::span<const Point> graph = {},
                           const RegisterRoles& roles = {});
// A repeated range can describe one parameter member. Its local record
// view remains provisional until a callee proves a disjoint sibling.
std::uint32_t PlanAddressFields(std::span<const Point> graph, ControlLayout& layout,
                                bool derived, std::uint32_t candidates, const RegisterRoles& roles);
// A protected call owns an exceptional edge, not another normal successor.
// Calls sharing a landing address borrow one decoded cleanup body.
struct CleanupPath {
  std::uint64_t landing, resume;
  // Keep selectors in linked coordinates. Only transfers into the host
  // need the address of the loaded instance of this caller.
  struct Rebase {
    std::size_t function;
    std::uint64_t linked_entry;
  };
  std::optional<Rebase> rebase;
  // Borrow the method's unwind index. Synthetic dispatch has no machine PC.
  std::span<const artifact::FrameRow> frames;
  std::size_t first_machine = 0;
  std::vector<Point> graph;
  std::size_t leaders, instructions;
  std::size_t entry_slot, entry_count;
  bool has_backward_edge;
  // Physical index operands only. A shared landing has its own SSA entry.
  std::uint32_t stack_indices = 0;
  std::uint32_t address_bases = 0;
  ControlLayout layout;

  auto FrameRows() const {
    return ir::ExceptionRouteCursor<artifact::FrameRow>(frames);
  }
};
struct CleanupEdge {
  const CleanupPath* path;
  std::uint64_t landing;
};
struct CleanupPlan {
  CleanupPlan() = default;
  CleanupPlan(const CleanupPlan&) = delete;
  CleanupPlan& operator=(const CleanupPlan&) = delete;
  std::map<std::size_t, CleanupPath> paths;
  bool reads_stack = false;
  // Stable references into paths. Only the owning method may mutate edges.
  std::map<std::size_t, CleanupEdge> edges;
};
// Borrowed for the duration of one backend emission. A backend cannot
// ask the analysis engine to choose a different layout while printing.
struct OpenLowering {
  artifact::Bytes code;
  bool requests_verified = false;
  bool completions_verified = false;
  artifact::OpenResumeProof resume = artifact::OpenResumeProof::kUnverified;
  artifact::OpenEntryEvidence entry{};
  artifact::OpenPathEvidence paths{};
  bool supervisor_events = false;  // One-shot input, never evidence.
  bool range_exit = false;
  std::size_t fragmented_instructions = 0;
  bool instruction_stops = false;
  bool no_local_exit = false;
  std::size_t taken_exits = 0;
  std::optional<artifact::OpenImageBinding> binding{};
};
// Borrowed for one render. Describing physical writers does not enable
// ordinary-entry substitutions or change executable state operations.
struct ReadingOperands {
  std::span<const LocalArgument> producers;
  std::vector<artifact::ReadingInput>& output;
  const ReadingOrigins::PreparedValues& prepared_values;
  std::span<const std::uint64_t> joined_integers{};
};

struct StructuredFunction {
  std::span<const Point> graph;
  const ControlLayout& layout;
  std::size_t instructions;
  artifact::ByteOrder data_order;
  const CleanupPlan* cleanups = nullptr;
  const CleanupPath* cleanup_body = nullptr;
  OpenLowering* open = nullptr;
  artifact::EntryRegion::StopStatement* stop_statement = nullptr;
  std::vector<artifact::DispatchStop>* dispatch_stops = nullptr;
  // Select one synthetic exit by graph identity. Without a selector,
  // the caller requires a single stop across the entire emission.
  std::optional<std::size_t> stop_point{};
  const ReadingOperands* jump_operands = nullptr;
  // Consecutive requests in one reading block. The address step can
  // differ from the transfer width, including overlapping stores.
  struct StoreRun {
    std::size_t end;
    std::uint64_t stride;
    bool descending;
  };
  std::optional<StoreRun> RepeatedStores(std::size_t first, std::size_t end) const;
};

// Bound to one finalized function and one traversal. Concurrent renders
// of the same layout never share mutable proof state.
class PredicateCursor {
 public:
  PredicateCursor(const StructuredFunction& owner, const RegisterRoles& registers)
      : function(owner), roles(registers) {}
  const StructuredFunction& function;
  // One-based identities. The result site supplies the flag writer's
  // width. A zero name at a proved site denotes its physical register.
  struct FlagInputs {
    std::uint32_t result_name = 0;
    std::uint32_t result_site = 0;
    std::uint32_t arithmetic_site = 0;
    // Physical register reads are valid only up to the first alias write.
    std::uint32_t state_inputs = 0;
  };
  FlagInputs Inputs(std::size_t site);

 private:
  const RegisterRoles roles;
  std::size_t last_flag_reader = SIZE_MAX;
  FlagInputs cached{};
};
// Empty for straight-line functions. Input has passed DecodeFlow and ABI
// checks.
// Folding a branch into a return loses the physical return operand.
// A machine-state reading may fold only the convention's link register.
ControlLayout PlanControl(std::span<const Point> graph,
                          std::optional<unsigned> implicit_return = {});
// Preserve divergence of cycles made entirely of transparent transfers.
void PlanOpenProgress(std::span<const Point> graph, ControlLayout& layout);
// Check the raw control projection before any signature or local-value rewrites.
bool VerifyOpenControl(std::span<const Point> graph, const ControlLayout& layout,
                       std::optional<unsigned> implicit_return = {});
// Every reachable block must have a route to a verified resume terminal.
bool PlanCleanupControl(CleanupPath& path);
}  // namespace abcd::native
