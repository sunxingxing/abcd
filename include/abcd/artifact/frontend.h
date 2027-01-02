// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "abcd/artifact/image.h"

namespace abcd::artifact {
enum class Stage {
  kFormat,
  kRange,
  kDecode,
  kControl,
  kCallingConvention,
  kRender
};
// Conditional data-flow evidence at a refused call. Preceding transfers
// must return normally and respect the register preservation convention.
struct IndirectCallOrigin {
  std::uint8_t target_register;
  std::uint8_t entry_register;
};
// A hypothesis for one refused request. It cannot authorize a transfer.
struct FrameCallbackCandidate {
  std::size_t offset;
  IndirectCallOrigin origin;
  bool requires_disjoint_field_stores;
};
struct Failure {
  std::size_t offset;
  std::string_view reason;  // Static diagnostic key.
  Stage stage = Stage::kDecode;
  std::optional<IndirectCallOrigin> call_origin{};
  // A decoder may identify a feature gate without accepting the encoding.
  // Only a reading projection may stop *before* this word.
  bool feature_disabled = false;
  // The instruction family is recognized, but an operand is not modeled.
  // This establishes a stop location, not validity or execution semantics.
  bool unmodeled_operand = false;
  // A closed writer could not be attached to the root's ordinary
  // continuation. Its effects still require an independent return check.
  bool rejected_external_writer = false;
  // A possible clobber may surface on the write or only at a normal
  // exit when another path faults. Both require an independent proof.
  bool RejectedRegisterRestore() const {
    return reason == "preserved_register_modified" || reason == "link_register_modified" ||
           reason == "unrestored_register";
  }
  static Failure Disabled(std::size_t offset, std::string_view reason) {
    return {offset, reason, Stage::kDecode, {}, true};
  }
};
// A proven register-to-result computation, not a source-language prototype.
// Sparse input numbers are ABI slots. Unobserved arguments remain unknown.
struct ScalarInterface {
  std::uint32_t inputs = 0, wide_inputs = 0;
  unsigned result_register = 0, result_bits = 0;
  // Low-bit dependency, independent of the ABI storage type. Zero or a
  // conflicting proof keeps the full storage width.
  static constexpr unsigned detailed_slots = 8;
  std::array<std::uint8_t, detailed_slots> input_widths{};
  unsigned DemandWidth(unsigned slot) const {
    if (slot >= 32) return 64;
    const bool wide = wide_inputs & (std::uint32_t{1} << slot);
    if (slot < detailed_slots) {
      const auto width = input_widths[slot];
      if (width && width <= 64 && (width > 32) == wide) return width;
    }
    return wide ? 64 : 32;
  }
  unsigned RequiredWidth(unsigned slot) const {
    const auto width = DemandWidth(slot);
    return width == 1 ? 1 : width <= 8 ? 8 : width <= 16 ? 16 : width <= 32 ? 32 : 64;
  }
  // Unsigned helper boundary only. A low-bit dependency does not prove
  // Boolean semantics, signedness, or a change to the machine ABI.
  unsigned ParameterBits(unsigned slot) const {
    const auto width = RequiredWidth(slot);
    return width == 1 ? 8 : width;
  }
};
// Shared storage relative to entry SP. Counts are static sites, not executions.
struct FrameSlot {
  std::int64_t offset;
  unsigned bits;
  std::size_t loads, stores;
  bool stack_view = false;
};
// A use as an address at every observed memory-base read of the ABI slot.
// This does not prove an object type, disjointness or a host pointer.
struct AddressInputs {
  std::uint32_t reads = 0, writes = 0, indexed = 0;
  std::uint32_t Registers() const { return reads | writes; }
  void Include(AddressInputs other, std::uint32_t mask) {
    reads |= other.reads & mask;
    writes |= other.writes & mask;
    indexed |= other.indexed & other.Registers() & mask;
  }
};
// Interface of a single memory helper. A tail wrapper can forward these
// parameters without performing an indexed access of its own.
struct MemoryParameters {
  std::uint8_t base = 0, index = 0, index_width = 0;
  bool signed_index = false;
  // Entry slots read by the scalar computation, including reused address
  // operands. Each physical slot is passed once, at its widest use.
  std::uint8_t scalar_inputs = 0, wide_inputs = 0;
  // Only a single indexed store with a proven zero displacement.
  // Zero is an unscaled byte index. Absence cannot prove a footprint.
  std::optional<std::uint8_t> store_index_shift{};
};
// Observed address = base + displacement + extend(index) * coefficient.
// Width zero denotes no dynamic term. All arithmetic is machine-width.
struct AddressIndex {
  std::uint8_t input = 0, width = 0;
  bool sign = false;
  std::uint64_t coefficient = 0;
  bool operator==(const AddressIndex&) const = default;
  // The high bit alone is its own additive inverse. Prefer positive there.
  constexpr bool Subtract() const { return coefficient > (std::uint64_t{1} << 63); }
  constexpr bool ForwardWord() const { return width == 32 && !sign && coefficient && !Subtract(); }
  constexpr std::uint64_t Stride() const {
    return Subtract() ? 0 - coefficient : coefficient;
  }
};
// Register value relative to function entry, before any access-specific
// displacement or index. Both register numbers refer to the entry state.
struct EntryAddress {
  unsigned base;
  std::int64_t displacement;
  AddressIndex index{};
  bool operator==(const EntryAddress&) const = default;
};
// Possible uses of a storage interval. No observation assigns a source
// language type. In particular, sign and zero extensions may coexist.
struct MemberUses {
  bool sign_to_32 : 1 = false;
  bool sign_to_64 : 1 = false;
  bool zero_to_32 : 1 = false;
  bool zero_to_64 : 1 = false;
  bool update : 1 = false;
  // A full-width read supplied a direct or callee address operand. The pointee
  // belongs to that use, never to this enclosing record's byte ranges.
  bool address : 1 = false;

  bool operator==(const MemberUses&) const = default;
  constexpr void Include(MemberUses other) {
    sign_to_32 |= other.sign_to_32;
    sign_to_64 |= other.sign_to_64;
    zero_to_32 |= other.zero_to_32;
    zero_to_64 |= other.zero_to_64;
    update |= other.update;
    address |= other.address;
  }
  static constexpr MemberUses Read(unsigned bits, unsigned result_bits, bool sign) {
    if (bits >= result_bits) return {};
    return {sign && result_bits == 32, sign && result_bits == 64,
            !sign && result_bits == 32, !sign && result_bits == 64};
  }
};
// Distinct stable byte ranges relative to one entry value. These are
// observations, not a declaration of object bounds or alias freedom.
struct AddressField {
  unsigned base, bits;
  std::int64_t displacement;
  std::size_t loads, stores;
  AddressIndex index{};
  MemberUses uses{};
};
// Per-instruction interpretations of a field. The same bytes can be
// read both ways. No signedness is implied for the stored representation.
struct FieldExtension {
  std::size_t offset;
  unsigned bits, result_bits;
  bool sign;
  // One instruction can extend several adjacent fields of the same width.
  unsigned elements = 1;
};
// Offsets identify two separate, faulting operations in the same block.
// Only the value dependency is proven. No atomicity is implied.
struct FieldUpdate {
  std::size_t load_offset, store_offset;
};
struct IndexedAccess {
  std::size_t offset;
  std::int64_t displacement;
  unsigned base, element_bits;
  AddressIndex index;
};
// The value passed to a callee, relative to this function's entry. The
// displacement and dynamic term describe the argument, not a dereference.
// The callee may index the argument again or read several different fields.
struct AddressArgument {
  std::size_t offset;  // Call site in bytes.
  unsigned argument, base;
  std::int64_t displacement;
  AddressIndex index{};
  bool read, write, indexed;
  bool Derived() const { return displacement != 0 || index.width != 0; }
  // Only the base carries the address role. The index can be a scalar
  // even when the callee subsequently performs an indexed access.
  void IncludeBase(AddressInputs& uses) const {
    if (base >= 32) return;
    const auto bit = std::uint32_t{1} << base;
    if (read) uses.reads |= bit;
    if (write) uses.writes |= bit;
    if (indexed || index.width) uses.indexed |= bit;
  }
  bool operator==(const AddressArgument&) const = default;
};
// One verified hop toward a parameter layout. The argument index refers
// to this Source, the target to the same artifact's function directory.
// The target slot and the *local* offset are in the referenced argument.
struct AddressStep {
  std::size_t argument_index, target;
  bool operator==(const AddressStep&) const = default;
};
// A type constraint scoped to one argument of a closed call. The slice
// indexes the caller's member list for AddressArgument::base. It can
// contain fields between the callee's observations, never extra accesses.
// Both displacements and the layout kind belong to the receiving slot.
struct ArgumentLayout {
  std::size_t argument_index, target;
  std::int64_t displacement;
  std::size_t first_member, member_count, observed_members;
  bool elements;
  // First observed field relative to the receiving layout's anchor.
  std::int64_t first_displacement = 0;
  bool operator==(const ArgumentLayout&) const = default;
};
// A named view of a closed call's observed span, not an object bound.
// Coordinates stay relative to the root layout even below another view.
// An element-relative view indexes ElementLayout::members, with a
// separate selecting operand per instance. Otherwise use ParameterLayout.
struct SubobjectLayout {
  unsigned base;
  std::int64_t displacement;
  std::size_t first_member, member_count;
  std::optional<std::size_t> parent{};
  bool rendered = false;
  bool element_relative = false;
  bool operator==(const SubobjectLayout&) const = default;
};
// A local address value materialized from the operands at this byte
// offset. Several SSA definitions may refer to the same layout index.
struct SubobjectInstance {
  std::size_t offset, view;
  bool reloaded;
  bool operator==(const SubobjectInstance&) const = default;
};
// Observations inside a subobject, relative to its anchor. No object size,
// access count, alias or host pointer semantics can be inferred from these.
struct AddressMember {
  std::int64_t displacement;
  unsigned bits;
  bool read, write;
  MemberUses uses{};
  // Both intervals must already have been translated and proven equal.
  void Include(const AddressMember& other) {
    read |= other.read;
    write |= other.write;
    uses.Include(other.uses);
  }
  bool operator==(const AddressMember&) const = default;
};
using AddressMembers = std::vector<AddressMember>;

// Observation views only. Adjacent offsets need not share an allocation.
// One fixed interval relative to an entry value. Sites count static
// observations, not dynamic executions or an ordered read/write pair.
struct ReadingAccess {
  unsigned reg;
  AddressMember member;
  std::size_t sites = 1;
  // A single access through a different register or an adjusted base
  // would otherwise hide its proven entry coordinate in the reading.
  bool rebased = false;
  bool NamedField() const { return sites > 1 || member.uses.address || rebased; }
};
struct ReadingRecord {
  unsigned reg;
  AddressMembers members;
};
using ReadingStrides = std::array<std::uint32_t, 5>;  // log2 byte stride, through 128-bit transfers
// Local normal-path observations from one decode, never a callable contract.
struct ReadingAddresses {
  AddressInputs bases{};
  std::vector<ReadingRecord> records{};
  std::vector<ReadingAccess> accesses{};
  ReadingStrides strides{};
};
struct ParameterLayout {
  unsigned base;
  std::int64_t displacement;
  AddressIndex index;
  std::shared_ptr<const AddressMembers> members;
  bool through_call;
  // This function contributed local accesses as well as a callee layout.
  // A pure forwarding hop does not inherit this bit.
  bool combined = false;
};
// Entry slots consumed as subscripts. A role does not identify any one
// element or prove that two uses have the same index or extension.
struct ElementIndexUses {
  std::uint32_t word = 0, wide = 0;
  std::uint32_t Inputs() const { return word | wide; }
};
// Relative to one element, with parent indices local to this forest.
// No register, evaluation site or rendering decision crosses a call.
struct ElementSubobject {
  std::int64_t displacement;
  std::size_t first_member, member_count;
  std::optional<std::size_t> parent{};
  bool operator==(const ElementSubobject&) const = default;
};
using ElementSubobjects = std::vector<ElementSubobject>;
// Member observations shared by several independently indexed elements.
// Only the local AddressArgument owns a concrete subscript, extension
// and sign. The entry uses below are not part of the shared member type.
struct ElementLayout {
  unsigned base;
  std::uint64_t stride;
  std::shared_ptr<const AddressMembers> members;
  // Element zero relative to this function's entry, never reduced modulo
  // the stride. Fixed fields use entry coordinates, unlike members above.
  std::int64_t displacement = 0;
  std::shared_ptr<const AddressMembers> prefix{};
  // All selecting operations consume a zero-extended word and add the
  // scaled value. This is not an array length or an alias guarantee.
  bool forward_word_indices = false;
  ElementIndexUses index_uses{};
  std::shared_ptr<const ElementSubobjects> subobjects{};
};
// An address use on the normal continuation of this particular call.
// The target may have other consumers that interpret the result as bits.
struct ReturnedAddress {
  std::size_t definition, target;
  unsigned result_register;
};
// Preserve the physical reload and its fault boundary. Only the observed
// address uses are attributed to reaching calls in this same function.
// Sorted by (reload, call). Equal reloads are alternatives, not copies.
struct ReloadedResult {
  std::size_t reload, call;
};
// Each normal exit preserves a full-width result from the same producer
// or applies the same physical selection chain to that result.
// Each physical call appears once. This does not establish a pointer type.
struct ForwardedResult {
  std::size_t definition, target;
  unsigned result_register;
  bool tail;
};
// The physical register is sampled at the arithmetic instruction, which
// need not be the memory access or the transfer consuming the address.
struct EvaluatedIndex {
  AddressIndex index;
  std::size_t offset;
};
// Shared by all reaching calls, in evaluation order, not byte order.
using ReturnSelection = EvaluatedIndex;
// The pointer was loaded or returned at definition and passed by value at
// offset. Both are instruction byte offsets in this body. The shape is in
// target argument coordinates, including any independent array index.
struct LocalAddressUse {
  std::size_t definition, offset, target;
  std::variant<ParameterLayout, ElementLayout> layout;
  // Physical subscript in the caller, independent of any target-side index.
  AddressIndex index{};
  std::optional<std::size_t> index_offset{};
};
// Offsets are byte positions in this function. The physical index is read
// at index_offset if the address was formed earlier, else at the transfer.
struct LocalDereference {
  std::size_t definition, offset;
  AddressMember member;
  AddressIndex index{};
  std::optional<std::size_t> index_offset{};
};
// Calls identify possible origins. A slice may also have one producer.
// Each access uses the live base at its own site.
struct JoinedPointee {
  struct Access {
    std::size_t offset;
    AddressMember member;
    AddressIndex index;
    std::optional<std::size_t> index_offset{};
    bool through_copy = false;
  };
  std::vector<std::size_t> calls;
  std::vector<Access> accesses;
  AddressMembers members;
  // Zero for a fixed record or an unproven layout. A nonzero step
  // separates guest elements and does not establish array length.
  std::uint64_t stride = 0;
  std::vector<ReturnSelection> slices{};
  bool LeadingField() const {
    return stride && members.size() == 1 && !members.front().displacement;
  }
};
// A fixed record has at least two disjoint fields. A nonzero stride
// describes one element observed at independently evaluated subscripts.
struct PointeeLayout {
  std::size_t definition;
  std::uint64_t stride;
  AddressMembers members;

  // One fixed cell proves a reusable address, never a record or array.
  bool ScalarCell() const {
    if (stride || members.size() != 1) return false;
    const auto& field = members.front();
    return field.read && (field.write || (field.bits == 64 && field.uses.address));
  }

  // Only a field at offset zero can also supply the original element
  // address to register writeback and to a forwarded pointer argument.
  unsigned LeadingFieldBits() const {
    if (!stride || members.size() != 1 || members.front().displacement) return 0;
    const auto bits = members.front().bits;
    return (bits == 8 || bits == 16 || bits == 32 || bits == 64) && bits / 8 <= stride ? bits : 0;
  }

  // A single partial observation does not prove a scalar element.
  unsigned ScalarElementBits() const {
    const auto bits = LeadingFieldBits();
    return bits / 8 == stride ? bits : 0;
  }
};
// A record type observed through multiple distinct loads of one frame
// definition. Store and definitions are physical byte offsets in the body.
// Displacement is relative to entry SP. No two runtime values are equated.
struct ReloadedPointeeLayout {
  std::size_t store;
  std::int64_t displacement;
  std::vector<std::size_t> definitions;
  AddressMembers members;
  // Nonzero for a shared element type. Per-load layouts retain the
  // individual observations and their own subscript evaluation sites.
  std::uint64_t stride = 0;
  // Indexed call operands contributing fields, in local_address_uses order.
  std::vector<std::size_t> arguments{};
};
// By-value calls and any direct accesses observe a common pointer
// shape. Arguments index Source::local_address_uses. A shared
// frame write is required only for multiple physical load definitions.
struct CallPointeeLayout {
  std::vector<std::size_t> definitions;
  std::vector<std::size_t> arguments;
  std::shared_ptr<const AddressMembers> members;
  std::optional<std::size_t> store;
};
// Names of entry operands in the emitted interface, independent of the
// proof that allows a particular memory operation to use one of them.
struct ParameterRoles {
  std::uint32_t addresses = 0, indices = 0;
  // Naming evidence only. Never authorizes an indexed access.
  std::uint32_t forwarded_indices = 0;
  std::uint32_t NamedIndices() const { return indices | forwarded_indices; }
};
// A direct call to a proved stateful body. Inputs still name physical ABI
// slots. A reference must alias that slot, and a deferred result is committed
// by the caller only on the normal return edge.
struct StatefulCall {
  std::size_t offset, target;
  ScalarInterface signature;
  std::uint32_t references;
  bool adapter_commits_result, tail;
};
// One row per observed entry slot and operand width, in ascending order.
struct IntegerParameterUse {
  std::uint8_t slot, bits;
  bool signed_use, unsigned_use;
};

// The complete 64-bit normal result is the high half of a 128-bit
// product of two entry words. This says nothing about parameter types.
struct HighProductResult {
  std::uint8_t first, second;
  bool is_signed;
  bool operator==(const HighProductResult&) const = default;
};

// Full-width factors of proven callee products, even if the caller later
// transforms the result. Both roles may hold for a single entry slot.
struct HighProductInputs {
  static_assert(ScalarInterface::detailed_slots <= 8);
  std::uint8_t signed_inputs = 0, unsigned_inputs = 0;
  constexpr unsigned Slots() const { return signed_inputs | unsigned_inputs; }
  constexpr void Include(HighProductInputs other) {
    signed_inputs |= other.signed_inputs;
    unsigned_inputs |= other.unsigned_inputs;
  }
};

// A request is not an ownership proof. Outcomes describe the last execution
// of this site on paths reaching an ordinary return, never a live interval.
struct MappingRequest {
  enum class Action { kMap, kUnmap };
  enum class ReturnOutcome { kUnknown, kSucceeded, kFailed };
  struct Operand {
    std::optional<std::uint64_t> constant;
    std::optional<unsigned> entry_register;
  };
  std::size_t offset;
  Action action;
  Operand address{}, length{}, protection{}, flags{}, descriptor{}, file_offset{};
  ReturnOutcome on_normal_return = ReturnOutcome::kUnknown;
  // For a forwarded request, offset is the local transfer. The actual
  // supervisor instruction belongs to this original leaf, even across chains.
  struct Origin { std::size_t function, offset; };
  std::optional<Origin> origin{};
  // Full-width relation to this dynamic mapping response, conditional on
  // normal return. No claim of allocation success, ownership or freshness.
  struct ReturnedValue {
    enum class Transform { kIdentity, kNegativeToZero };
    unsigned reg;
    Transform transform;
  };
  std::optional<ReturnedValue> result_on_normal_return{};
};
// A typed computation still observes the full machine state. Slots share
// only their field declaration. Neither a closed prototype nor a return ABI.
struct RecordInterface {
  struct Input { unsigned slot, type_slot; };
  std::vector<Input> inputs;
};
struct Source {
  std::string text;
  std::size_t instructions;
  std::size_t cleanup_calls = 0;
  ScalarInterface scalar{};
  std::vector<FrameSlot> frame_slots{};
  AddressInputs addresses{};
  std::vector<IndexedAccess> indexed_accesses{};
  std::vector<AddressField> address_fields{};
  std::vector<FieldExtension> field_extensions{};
  std::vector<FieldUpdate> field_updates{};
  // Internal computation signature. The adapter also commits these outputs,
  // so this is never a single-result scalar call contract.
  ScalarInterface computation{};
  std::uint32_t extra_outputs = 0;
  // Evidence from callees does not authorize rewriting local memory operands.
  AddressInputs forwarded_addresses{};
  // A reader returns one value. Its body owns the ordered fault sites and
  // earlier state publications. The adapter commits the final value only.
  std::optional<unsigned> load_result{};
  // A single transfer or a proven forwarding tail. The caller must still
  // establish the write footprint in its own frame.
  // A store with neither a direct input nor a computed output writes zero. A shared
  // base or index slot is one parameter with the widest required input.
  std::optional<unsigned> store_input{};
  // A computed store commits this register before attempting the write.
  std::optional<unsigned> store_output{};
  unsigned store_bits = 0;
  // Signed byte displacement of a proven, unindexed single store.
  std::int64_t store_displacement = 0;
  // Final register width after extension and any proven scalar operations.
  // The memory transfer itself retains its original width.
  unsigned load_bits = 0;
  MemoryParameters memory_parameters{};
  // Physical destination of the initial access, before scalar operations
  // produce load_result. This is not an additional ABI return value.
  std::optional<unsigned> load_destination{};
  // Explicit entry operands and normal return of a stateful body. The
  // function still needs the original state for observable writes, memory,
  // flags and calls. Never use this as a pure scalar or memory summary.
  ScalarInterface stateful{};
  // A helper parameter bound by reference to the corresponding physical
  // slot, not a pointer argument of the original function.
  std::uint32_t stateful_references = 0;
  // Only a terminal, unobservable write can move to the state adapter.
  bool adapter_commits_result = false;
  std::vector<AddressArgument> address_arguments{};
  ParameterRoles stateful_roles{};
  // Entry bases with an emitted guest address array, including arrays of records.
  std::uint32_t address_arrays = 0;
  std::vector<ParameterLayout> parameter_layouts{};
  std::vector<StatefulCall> stateful_calls{};
  // Local operand interpretations, never a declaration or a caller contract.
  std::vector<IntegerParameterUse> integer_parameter_uses{};
  std::optional<HighProductResult> high_product_result{};
  HighProductInputs forwarded_product_inputs{};
  // Callee uses projected back to this function's entry slots. Do not
  // conflate these observations with instructions in this function.
  std::vector<IntegerParameterUse> forwarded_integer_uses{};
  std::vector<AddressStep> address_steps{};
  // An array view built at the instruction from live local values does
  // not imply a named array at the function's entry.
  bool uses_local_address_array = false;
  bool uses_field_base = false;
  // Subset of address_arrays with a proven natural-width scalar view.
  // Address-only forwarding and indexed records do not establish this.
  std::uint32_t scalar_arrays = 0;
  // A consistent field within a larger step. No element size is inferred.
  std::uint32_t strided_fields = 0;
  // Fixed scalar views reuse the sole member of the parameter layout.
  std::uint32_t scalar_fields = 0;
  // Distinct elements never publish a single concrete parameter layout.
  std::vector<ElementLayout> element_layouts{};
  std::vector<ArgumentLayout> argument_layouts{};
  std::vector<SubobjectLayout> subobjects{};
  std::vector<SubobjectInstance> subobject_instances{};
  std::vector<ReturnedAddress> returned_addresses{};
  std::vector<ReloadedResult> reloaded_results{};
  // Other known full-width direct results. Lack of an address observation
  // does not establish integer use, even for a discarded return.
  std::vector<ReturnedAddress> unclassified_returns{};
  std::vector<ForwardedResult> forwarded_results{};
  std::vector<ReturnSelection> return_selections{};
  std::vector<LocalAddressUse> local_address_uses{};
  std::vector<LocalDereference> local_dereferences{};
  std::vector<JoinedPointee> joined_pointees{};
  std::vector<PointeeLayout> pointee_layouts{};
  std::vector<ReloadedPointeeLayout> reloaded_pointee_layouts{};
  std::vector<CallPointeeLayout> call_pointee_layouts{};
  std::vector<MappingRequest> mapping_requests{};
  std::shared_ptr<const RecordInterface> record_interface{};
};
using Result = std::variant<Source, Failure>;

// Separate the live saves from the possible writes. Their product is not
// materialized. Empty writes means the footprint could not be resolved.
struct CheckedWrite {
  struct Save {
    unsigned reg;
    std::int64_t begin, end;
    bool vector_low64 = false;
  };
  struct Write {
    unsigned input;
    std::int64_t begin, end;
  };
  std::size_t offset;
  bool through_call;
  std::vector<Save> saves{};
  std::vector<Write> writes{};
  // Argument bases in local storage, not a bound on the callee's writes.
  std::uint32_t local_frame_arguments = 0;
  // Only some paths have a known local base. The full alias barrier applies.
  std::uint32_t possible_frame_arguments = 0;
};

struct DispatchStop {
  std::size_t begin, end;  // Half-open failure expression in the original fragment.
};

// Before an ordinary call reachable from an environment reply, verify
// the actual SP relative to entry and the reserved platform register.
struct CallFrameCheck {
  std::size_t byte_offset;
  std::int64_t stack_offset;
  std::optional<unsigned> platform_register;
};

// A separate machine-state entry point. Its boolean result says whether
// the final state satisfies the return contract. On false the caller must
// consume the actual state, never resume the ordinary continuation.
struct CheckedSource {
  Source body;
  std::uint32_t checked_registers;
  std::vector<CheckedWrite> checked_writes{};
  std::vector<std::size_t> dependencies{};
  std::uint32_t checked_vector_low64 = 0;
  bool delegates_to_body = false;
  std::optional<std::size_t> incomplete_before{};
  bool guarded_dispatch = false;
  // The body may stop before a closed tail even without a checked child.
  bool checks_closed_tail = false;
  std::vector<CallFrameCheck> call_frame_checks{};
};
// An encoded operand, never evidence that the target is callable or bound.
struct RelativeDestination {
  std::int64_t displacement;
  std::optional<VirtualAddress> address;
};
enum class LoadPart : std::uint8_t { kSingle, kFirst, kSecond };
// A reaching definition at a particular guest read. These are physical
// registers before the load, not function arguments or current values.
struct TargetLoadOperand {
  std::size_t offset;
  std::int64_t displacement;
  std::uint8_t base;
  std::uint8_t index = 0, index_width = 0, scale = 0;
  bool index_signed = false;
  // For pairs the displacement already includes the selected element.
  LoadPart part = LoadPart::kSingle;
  bool stack = false;
  bool operator==(const TargetLoadOperand&) const = default;
};
// Entry-only facts extend the physical operand. They cannot be reused
// after a response, even at the same instruction address.
struct TargetLoad : TargetLoadOperand {
  // The base register before indexing. An anchored value is relative to
  // the aligned runtime PC at a particular word, never a fixed address.
  struct TableBase {
    std::uint64_t value;  // Absolute, or modular addend for an anchored base.
    std::optional<std::size_t> pc_offset{};
    unsigned alignment_shift = 0;
    bool operator==(const TableBase&) const = default;
  };
  std::optional<TableBase> table_base{};
  // Inclusive bound on the extended index, not an array length.
  std::optional<std::uint64_t> index_upper{};
  // Alternative to a known table base. Never a linked coordinate.
  std::optional<EntryAddress> entry_base{};
  // Index in the owning entry projection's prior_loads. Identifies a
  // historical read of the base, never a reusable value at that address.
  std::optional<std::size_t> base_read{};
  // Computation or choice of bases at the load. References the owning
  // region's target_sources, without making any input a destination.
  std::optional<std::uint32_t> base_source{};
  bool operator==(const TargetLoad&) const = default;
};
// Entry-prefix evidence before a register jump, independent of destination
// resolution. Not a return guarantee or a classification as a tail call.
enum class ExitFrame : std::uint8_t {
  kUnchecked, kRestored, kSignedLink, kStackOffset, kDirtyRegister
};
// Base +/- (extended memory element << shift), modulo the address width.
// The load supplies an offset, never an independently callable pointer.
struct RelativeTableTarget {
  TargetLoad load;
  TargetLoad::TableBase base;
  std::size_t operation_offset;
  unsigned bits, shift;
  bool sign;
  bool subtract = false;
};
// Fixed-width bit operations. Right shifts are logical unless explicitly
// arithmetic. Rotation is to the right within the operation width.
enum class Shift { kLeft, kRight, kArithmetic, kRotate };
// Entry-only expressions. Operand indices refer to nodes in the same
// region, never to destinations or to a set of callable functions.
struct TargetSources {
  struct Input { unsigned reg; };
  struct Read { std::size_t prior_load; };
  // A narrow integer result never denotes a pointer slot. Extend the
  // memory value to result_bits, then zero the high word of a W write.
  struct ScalarRead {
    TargetLoad operand;
    unsigned bits, result_bits;
    bool sign;
  };
  struct Merge { std::vector<std::uint32_t> inputs; };
  // Extend the low operand bits before computing modulo 2^bits.
  // A word result is zero-extended before its next use.
  struct Binary {
    enum class Kind { kAdd, kSubtract, kAnd, kOr, kXor, kMultiply };
    struct Extension { unsigned width; bool sign; };
    Kind kind;
    std::uint32_t left, right;
    unsigned bits;
    Extension left_extension, right_extension;
    // Applied after extension and before the binary operation.
    Shift right_shift = Shift::kLeft;
    unsigned distance = 0;
  };
  using Node = std::variant<Input, EntryAddress, Read, ScalarRead, TargetLoad::TableBase, Merge, Binary>;
  std::vector<Node> nodes;
};
struct RegisterDestination {
  unsigned number;
  bool authenticated;
  ExitFrame frame = ExitFrame::kUnchecked;
  // Full-width identity at the stop, not an address or a callable proof.
  std::optional<unsigned> entry_register{};
  std::optional<TargetLoad> load{};
  std::optional<RelativeTableTarget> relative_target{};
  // At this stop on every normal entry path, before any transfer.
  // No implication about the address, mapping or callable identity.
  bool proven_nonzero = false;
  // Unique full-width read supplying the base of load or relative_target->load.
  // Its address identifies the slot, never the runtime pointer stored in it.
  std::optional<TargetLoad> base_load{};
  // Value before transfer on the entry paths. No mapping or binding proof.
  std::optional<TargetLoad::TableBase> address_expression{};
  std::optional<std::uint32_t> target_source{};
};
struct SupervisorDestination {
  std::uint64_t immediate;
  // Only the requested service at this boundary. The transfer has not run.
  std::optional<std::uint64_t> service{};
};
struct EntryStop {
  enum class Kind { kCall, kJump, kSupervisor };
  std::size_t offset;
  Kind kind;
  std::variant<RelativeDestination, RegisterDestination, SupervisorDestination> destination;
};
// A verified body fragment. Execution stops before the listed operations.
// It has no callable interface and cannot be published as a callee proof.
struct EntryRegion {
  std::string text;
  std::size_t instructions;
  std::vector<EntryStop> stops;
  std::vector<MappingRequest> mapping_requests{};
  // Each reachable terminal is a stop or a synchronous fault.
  // Does not imply termination or exclude other dynamic faults.
  bool stops_or_faults_only = false;
  // Renderer-owned range for one pre-transfer stop in a returnable region.
  struct StopStatement {
    std::size_t begin = 0, end = 0;
  };
  StopStatement stop_statement{};
  // Shared by all stops beyond their immediate base_load.
  std::vector<TargetLoad> prior_loads{};
  TargetSources target_sources{};
};
struct Description {
  std::string_view format, machine, coverage, profile;
  unsigned bits, type;
  ByteOrder order;
  std::uint64_t entry;
  const ModuleInfo* module = nullptr;  // Borrowed for the duration of Visit.
  std::string_view profile_origin{};
};
struct ReturnUseSummary;
// Site-specific evidence only. A file slot is never a runtime constant.
struct ForwardedInput {
  unsigned slot;
  bool requires_frame_preservation;
};
struct FunctionArgument {
  std::size_t caller, offset, callee;
  // Function index, base of an indexed pointer table, or caller input.
  std::variant<std::size_t, VirtualAddress, ForwardedInput> candidate;
  unsigned slot;
  std::optional<std::uint64_t> file_slot;
};
// Reading evidence has no callable contract. Names borrow the current image.
struct ReadingCall {
  std::size_t offset;
  bool tail;
  std::optional<unsigned> target_register{};
  std::optional<VirtualAddress> address{};
  std::optional<std::size_t> function{};
  std::string_view symbol{};
  // Mutually exclusive with a virtual address. The relocation is borrowed
  // from the pinned image. A preemptible definition is not a bound callee.
  std::optional<SectionOffset> section_target{};
  const DirectCallFixup* relocation = nullptr;
  const ImportWrite* imported = nullptr;  // Loader binding, never a runtime provider.
  bool preemptible = false;
  bool image_relative = false;
  // A sealed register value can depend on preceding calls preserving the
  // ABI state. Never bind this observation to a local entry or an import.
  bool requires_preservation = false;
  // Identity of the incoming value, never an address or a target set.
  std::optional<std::uint8_t> target_input{};
  bool input_requires_preservation = false;
  // Physical definition only. Neither an immutable value nor a bound address.
  std::optional<TargetLoadOperand> target_load{};
  // Historical load under normal-return ABI preservation only. Never
  // participate in entry matching, slot binding or operand substitution.
  std::optional<TargetLoadOperand> conditional_target_load{};
  // Both projections can describe the address at the original read.
  // Only target_load can describe an unconditional transfer operand.
  const std::optional<TargetLoadOperand>& HistoricalTargetLoad() const {
    return target_load ? target_load : conditional_target_load;
  }
  // Historical value used as the base at the load, before indexing.
  struct BaseSource {
    enum class Kind : std::uint8_t {
      kEntry, kLoad, kNormalResponse, kPcRelative, kConstant, kLanding, kLatestResponse, kLandingOrResponse,
      kSelection, kStackPointer,  // SP sampled at offset, before any later adjustments.
      // Only the final address calculation is known. Read reg at offset,
      // never from entry, a call response or the later memory operation.
      kRegisterAtCalculation,
      // SP sampled on a normal reply, before subsequent adjustments.
      // Only the first kind identifies the request by byte offset.
      kResponseStackPointer, kLatestResponseStackPointer
    };
    // Bit i selects the first operand for the pre-write NZCV tuple i.
    // An absent operand denotes the architectural zero, never an unknown.
    struct Selection {
      enum class Action : std::uint8_t { kIdentity, kIncrement, kInvert, kNegate };
      std::uint16_t true_flags;
      std::optional<std::uint8_t> when_true, when_false;
      Action action;  // Applied only to the false operand, modulo 2^64.
    };
    std::size_t offset;  // producer byte offset only for a specific instruction
    Kind kind;
    std::uint8_t reg = 0;  // observed register for entry or response
    std::uint8_t alignment_shift = 0;  // align the producer PC before adding value
    std::uint64_t value = 0;  // Absolute constant or modular addend to the sampled base.
    LoadPart part = LoadPart::kSingle;  // kLoad only
    std::optional<EvaluatedIndex> computed_index{};
    std::optional<Selection> selection{};  // kSelection only, sampled at offset
  };
  std::optional<BaseSource> target_base_source{};
  const ProcedureDefinition* procedure_definition = nullptr;  // Borrowed from the pinned image.
  // The address chain starts at this register on entry or immediately
  // after a specific normal response. The indicated input slots still
  // contain that value before transfer. No callee use is implied.
  struct TargetRoot {
    std::uint8_t reg;
    std::uint32_t slots;
    std::optional<std::size_t> response_offset{};
  };
  std::optional<TargetRoot> target_root{};
  const ProcedureResolver* procedure_resolver = nullptr;  // Borrowed from the pinned image.
  // A particular intermediate address-chain read still held in input
  // registers. Its contents and its use by the callee remain unknown.
  struct RetainedLoad {
    std::size_t offset;
    LoadPart part;
    std::uint32_t slots;
  };
  std::vector<RetainedLoad> retained_base_loads{};

  // The declaration explains why we show caller-side observations. It
  // cannot prove that the runtime provider reads any particular slot.
  bool HasUnboundDeclaration() const {
    return !function && !requires_preservation &&
           (imported || procedure_definition || procedure_resolver || (preemptible && !symbol.empty()));
  }

  // Compare independent projections of the same function in this visit.
  // Matching the memory event does not bind its contents.
  bool MatchesEntryLoad(const EntryStop& stop) const {
    if (!target_load || !target_register || tail || offset != stop.offset ||
        stop.kind != EntryStop::Kind::kCall) return false;
    const auto* reg = std::get_if<RegisterDestination>(&stop.destination);
    return reg && !reg->authenticated && reg->number == *target_register &&
           reg->load && *target_load == *reg->load;
  }
};
// Positive guarantees for the specified implementation on entry. Missing
// bits mean unknown. This projection never resolves a call to that entry.
struct EntryGuarantees {
  bool return_convention : 1 = false;
  bool preserves_caller_frame : 1 = false;
  bool no_memory_read : 1 = false;
  bool no_memory_write : 1 = false;
  bool no_throw : 1 = false;
  bool no_fault : 1 = false;
  bool no_normal_return : 1 = false;
  bool terminates : 1 = false;
  bool operator==(const EntryGuarantees&) const = default;
};

// Indexed by the defining instruction's byte offset within one projection.
// Each link identifies a historical read, never a reusable memory value.
struct TargetBaseLoad {
  TargetLoadOperand operand;
  std::optional<ReadingCall::BaseSource> base_source;
  // Observed fixed accesses through this definition, relative to its value.
  // A repeated instruction need not produce the same address on each visit.
  AddressMembers pointee{};
  // Individual observations survive an incompatible fixed layout. Register
  // indices refer to the instruction at offset, not the earlier definition.
  std::vector<LocalDereference> accesses{};
  // A selection can transform this word or choose its other operand.
  bool selection_input_only = false;
};

// One record per selection instruction, shared by all address uses.
// These are the input values before any false-arm transformation.
struct TargetBaseSelection {
  std::size_t offset;
  std::optional<ReadingCall::BaseSource> when_true, when_false;
  std::optional<std::size_t> flags_offset{};
  std::optional<bool> condition_holds{};
};

// Index in one decode's ordered calls only. The static label describes
// the missing implementation proof, never a runtime binding.
struct UnboundCallSite {
  std::size_t call_index;
  std::string_view binding;
};

// Local observations of decoded normal control, independent of a callee
// contract. Unknown calls do not imply that any register or memory survives.
struct CallSummary {
  bool decoded = false;
  bool reads_memory = false, writes_memory = false;
  bool abrupt_possible = false, has_return_site = false;
  bool open_control = false;
  // A normal-flow description does not prove the machine return protocol.
  bool reading_control_available : 1 = false;
  // Normal edges alone can describe a fragment. Neither handler dispatch
  // nor resumption after an unwind is part of this reading projection.
  bool reading_omits_handlers : 1 = false;
  // Only sequential resumption with an unconstrained machine state is shown.
  bool reading_environment_boundary : 1 = false;
  // The sequential successor lies beyond the known function range.
  bool incomplete_continuation : 1 = false;
  // Physical normal edges only. These facts never close a call contract.
  bool reading_no_local_exit : 1 = false;
  bool reading_explicit_return : 1 = false;
  // May facts for decoded sites, including opaque invocations. Neither
  // an escaping exception nor a successful memory transfer is implied.
  bool language_throw_possible : 1 = false;
  bool machine_fault_possible : 1 = false;
  bool read_before_abrupt : 1 = false;
  bool write_before_abrupt : 1 = false;
  // Closed invocation contract, distinct from may-effects of local sites.
  EntryGuarantees entry_guarantees{};
  std::vector<ReadingCall> calls;
  std::vector<TargetBaseLoad> target_base_loads{};
  std::vector<TargetBaseSelection> target_base_selections{};
};
// Normal, sequential execution from a common entry. No ABI guarantees.
struct OpenEntryEvidence {
  std::size_t words = 0;
  std::size_t requests = 0;
  bool terminal = false;
};
// Counts of distinct physical steps, after all normal predecessors settle.
struct OpenPathEvidence {
  std::size_t fragmented_instructions = 0;
  std::size_t reachable = 0;
  std::size_t matched = 0;
  std::size_t requests = 0;
  std::size_t tails = 0;
  std::size_t returns = 0;
  std::size_t memory_steps = 0;
  // Subset with matching normal and interrupted memory requests. Other
  // possible local exits are counted separately from opaque call outcomes.
  std::size_t ordered_fault_steps = 0;
  std::size_t store_prefixes = 0;
  std::size_t unresolved_local_exits = 0;
  // Execution permission must be checked on every dynamic visit.
  std::size_t vector_access_sites = 0;
  std::size_t floating_sites = 0;
  std::size_t packed_floating_sites = 0;
  std::size_t landing_checks = 0;
  std::size_t system_register_sites = 0;
  std::size_t system_instruction_sites = 0;
  std::size_t link_operations = 0;
  std::size_t pointer_operations = 0;
  std::size_t prefetch_sites = 0;
  std::size_t terminal_traps = 0;
  std::size_t ordered_accesses = 0;
  std::size_t data_barriers = 0;
  std::size_t execution_hints = 0;
  std::size_t system_hints = 0;
  std::size_t wait_sites = 0;
  std::size_t scalable_count_sites = 0;
  std::size_t scalable_vector_sites = 0;
  // Dynamic masked requests, excluded from the fixed memory step count.
  std::size_t predicated_memory_sites = 0;
  std::size_t other_barriers = 0;
  std::size_t monitor_steps = 0;
  std::size_t atomic_updates = 0;
  std::size_t compare_exchanges = 0;
  // Every reachable boundary was paired with an emitted primitive.
  // This depends on the current lowering, not just the decoded graph.
  bool interaction_closed = false;
  // A service may return through an explicit destination, including one
  // outside this leaf. Its proof never closes an ordinary call module.
  bool leaf_interactions_closed = false;
  bool terminal_supervisor = false;
  // Physical extent ending at a verified call or supervisor request. The synthetic
  // handoff has no instruction slot and contributes no matched step.
  std::size_t range_bytes = 0;
  std::size_t register_exits = 0;
  std::size_t instruction_exits = 0;
  // Edges leave after evaluating a real predicate. The synthetic targets
  // consume neither physical instruction slots nor extra matched steps.
  std::size_t taken_exits = 0;
  std::size_t explicit_returns = 0;
  bool no_local_exit = false;
  bool fallthrough_exit = false;
  std::size_t supervisor_sites = 0;
  // A loop need not have any local return. Do not infer termination.
  bool Covers(std::size_t sites) const {
    return reachable && matched == reachable && sites && requests == sites &&
           tails <= requests && requests <= matched && returns <= matched - requests &&
           supervisor_sites <= matched - requests - returns &&
           register_exits <= matched - requests - returns - supervisor_sites &&
           instruction_exits <= matched - requests - returns - supervisor_sites - register_exits &&
           taken_exits <= matched - requests - returns - supervisor_sites - register_exits - instruction_exits;
  }
  // A call-free cut must have actual work before an unexecuted boundary.
  bool CoversStoppedPrefix() const {
    return (register_exits || instruction_exits || taken_exits || fallthrough_exit) && !requests && !tails &&
           bool(range_bytes) == fallthrough_exit && !terminal_supervisor &&
           interaction_closed && matched == reachable && register_exits < matched &&
           instruction_exits < matched - register_exits &&
           returns <= matched - register_exits - instruction_exits &&
           supervisor_sites <= matched - register_exits - instruction_exits - returns &&
           taken_exits <= matched - register_exits - instruction_exits - returns - supervisor_sites &&
           !unresolved_local_exits && ordered_fault_steps == memory_steps;
  }
  bool CoversJumpPrefix() const { return register_exits && CoversStoppedPrefix(); }
  bool CoversStatePrefix() const {
    return !requests && !tails && !range_bytes && !terminal_supervisor &&
           !register_exits && !instruction_exits && !taken_exits &&
           reachable && matched == reachable && interaction_closed &&
           !unresolved_local_exits && ordered_fault_steps == memory_steps &&
           returns <= matched && supervisor_sites <= matched - returns &&
           (no_local_exit ? !returns && !terminal_traps : explicit_returns && explicit_returns <= returns);
  }
  bool CoversLeafSteps() const {
    return !explicit_returns && !no_local_exit && !register_exits && !instruction_exits && !taken_exits && !fallthrough_exit &&
           leaf_interactions_closed && reachable && matched == reachable &&
           !requests && !tails &&
           returns <= matched && supervisor_sites <= matched - returns &&
           terminal_traps <= matched - returns - supervisor_sites &&
           (!terminal_supervisor || supervisor_sites) &&
           !unresolved_local_exits && ordered_fault_steps == memory_steps;
  }
  // Fixed tail destinations still require a return or a supervisor handoff.
  bool CoversLeaf() const {
    return (returns || terminal_supervisor) && CoversLeafSteps();
  }
  // An exact physical entry can also finish solely through terminal traps.
  // This witnesses a local exit, not termination of every path.
  bool CoversLoadedLeaf() const {
    return (!fragmented_instructions || fragmented_instructions == reachable) &&
           !range_bytes && !terminal_supervisor && (returns || terminal_traps) && CoversLeafSteps();
  }
  bool CoversReturningLeaf() const {
    return returns && CoversLoadedLeaf();
  }
};
// One emission's verified continuation protocol. Missing evidence cannot
// stand in for a body whose every transfer was witnessed as a tail.
enum class OpenResumeProof : std::uint8_t { kUnverified, kTailOnly, kExplicitDestination, kNoCalls };
enum class ResumeScope { kLocal, kRangeEnd };
// Physical extent and address model of one emission. These arithmetic
// premises establish neither loader identity nor dispatch rights.
struct OpenImageBinding {
  std::uint64_t entry, bytes;
  // A fixed instruction stride also constrains the minimum bias alignment.
  unsigned stride;
  enum class Model { kFixed, kRebased };
  Model model = Model::kRebased;
  constexpr bool Contains(std::size_t offset) const {
    return stride && offset < bytes && offset % stride == 0;
  }
  constexpr bool Valid() const {
    return stride && !(stride & (stride - 1)) && bytes &&
           !(entry % stride) && !(bytes % stride) && bytes <= UINT64_MAX - entry;
  }
  // After Valid(), keep the one-past-end PC representable as well.
  constexpr std::uint64_t ExtentBiasLimit() const { return UINT64_MAX - entry - bytes; }
  constexpr bool Include(const ReadingCall& call, std::uint64_t& maximum_bias,
                         ResumeScope scope = ResumeScope::kLocal) const {
    if (call.image_relative != (model == Model::kRebased) || call.relocation || call.section_target ||
        !Contains(call.offset) ||
        (scope == ResumeScope::kRangeEnd ? call.tail || bytes - call.offset != stride
                                         : !call.tail && bytes - call.offset <= stride)) return false;
    // A register is already a runtime address. A linked hint attached
    // to it never participates in the runtime target computation.
    if (call.target_register) return true;
    if (!call.address || call.address->value % stride) return false;
    if (model == Model::kFixed) return true;
    const auto limit = UINT64_MAX - call.address->value;
    if (limit < maximum_bias) maximum_bias = limit;
    return true;
  }
};
struct SemanticVerification {
  // A complete state body with only plain returns can be wrapped at its
  // actual exit. This is never an unconditional interprocedural contract.
  bool environment_return_candidate = false;
  bool local_abi_verified = false;
  bool closed = false;
  std::optional<Failure> refusal;
  bool open_control_verified = false;
  bool open_requests_verified = false;
  bool open_image_relative = false;
  bool open_completions_verified = false;
  // The normal projection ends before unwinding. Never publish this
  // evidence as a handler, full completion contract or dispatch entry.
  bool open_unwind_prefix = false;
  OpenResumeProof open_resume = OpenResumeProof::kUnverified;
  // Ownership in the complete linked image, including refused ranges.
  bool unique_open_entry = false;
  // Fixed and rebased bodies share physical coordinates. Only a rebased
  // binding witnesses the entry-time load bias capture.
  std::optional<OpenImageBinding> open_binding{};
  OpenEntryEvidence open_entry{};
  OpenPathEvidence open_paths{};
  // A dependency failed before any calling convention could affect it.
  // This rules out a platform register retry, never establishes a call contract.
  bool dependency_blocked_before_abi = false;
  // A transitive proof stopped at a preemptible definition in this image.
  bool preemptible_dependency = false;
};
// A pre-transfer value observed at its producer, not a signature fact.
// A joined local is read at call_offset and has no single writer.
// Other expressions refer to state at EvaluationOffset(), never a second read.
struct ReadingInput {
  std::size_t call_offset, definition_offset;
  unsigned reg, bits;
  std::string expression;
  enum class Evaluation : std::uint8_t { kAtDefinition, kAfterReturn, kImmutable, kMemoryRead, kRegisterRead, kJoined,
                          kStackAddress };
  Evaluation evaluation = Evaluation::kAtDefinition;
  // One plus the caller's entry register observed in an address role.
  // This is independent of the target's input and memory effects.
  std::uint8_t caller_base = 0;
  // One plus the observed slot for a copied target or immutable move.
  // reg remains the physical slot read by this transfer.
  std::uint8_t reply_source = 0;
  union Detail {
    // kStackAddress only. Relative to SP at EvaluationOffset().
    std::int32_t stack_displacement;
    // kImmutable with reply_source only. Never a callee signature fact.
    std::uint32_t reply_offset;
  } detail{};
  // Immutable address in this projection. The anchor may precede the writer.
  std::optional<TargetLoad::TableBase> pc_address{};
  // A derived stack address can sample SP before the final register write.
  std::optional<std::uint32_t> stack_pointer_offset{};
  std::size_t EvaluationOffset() const {
    return stack_pointer_offset ? *stack_pointer_offset : definition_offset;
  }
};
// A complete direct SP-derived register assignment in the same straight-line
// region as its consuming transfer. Half-open offsets include indentation
// and newline. The input index belongs to this reading projection only.
struct ReadingStackWrite {
  std::size_t input, begin, end;
};
// Byte positions within this reading body only. The statement starts
// before indentation, position follows the target, end follows the call.
struct ReadingCallPosition {
  std::size_t call_offset, position, end, call_index, inputs_end;
  std::size_t statement, indentation;
  // Verified against this immutable image and the physical request.
  // No entry means the transfer stays opaque, even if its first hop is known.
  std::size_t local_entry = SIZE_MAX;
};
struct OpenTailLeaf;
struct RecoveryEvidence {
  // Unexecuted transfers in the reading projection, never call sites.
  struct JumpBoundary {
    std::size_t offset;
    unsigned target_register;
    // Only the executable projection binds these fields. The reading
    // alone cannot authorize a jump or identify a callee.
    unsigned witnessed_register = ~0u;
    std::size_t witnessed_offset = ~std::size_t{};
  };
  struct InstructionBoundary {
    std::size_t offset;
    std::string_view reason;
    // When present only the taken edge stops, after testing the condition.
    // Otherwise stop before executing the instruction at offset.
    std::optional<std::int64_t> taken_displacement{};
    std::size_t witnessed_offset = ~std::size_t{};
    std::optional<std::int64_t> witnessed_displacement{};
  };
  // Presentation only. These observations never enter callable summaries.
  struct ConditionalBody {
    // Gates observed while recovering this body, not a platform profile.
    std::vector<std::string_view> extensions;
    std::string text;
    bool fragment;
    bool unverified_linkage = false;
    bool inferred_ranges = false;
    // This reading alone assumes the platform register is caller-saved.
    // No alternate call proof is exported to the selected ABI.
    std::optional<unsigned> caller_saved_platform_register{};
    struct Calls {
      std::string profile;
      std::vector<std::size_t> targets;
    };
    // Ordinary definitions await independent replay of the root and its callees.
    std::optional<Calls> candidate_calls{};
    // Normal continuation also requires the wrapper's SP and register
    // comparisons to pass. This does not publish a callable adapter.
    struct ReturnGuard {
      std::uint32_t general, vector_low64;
      // This profile proves only a checked entry. False never resumes.
      std::optional<std::string> verified_leaf_profile{};
      // Bound sites from the replay, still awaiting transitive definitions.
      std::optional<Calls> replayed_calls{};
    };
    std::optional<ReturnGuard> return_guard{};
    bool requires_local_definitions = false;
    // Belongs to this decode, even when the primary decode failed earlier.
    bool omits_handlers = false;
    bool environment_boundary = false;
    bool incomplete_continuation = false;
    bool no_local_exit = false;
    // A normal reply at this site violates the reading assumption.
    // A definition borrows the image's version record. For imports
    // the exact declaration is already carried by the last call.
    struct NonreturningCall {
      std::size_t offset;
      const VersionedSymbol* definition = nullptr;
      // The endpoint symbol belongs to this module. No runtime binding.
      struct LocalChain {
        std::size_t hops, endpoint_function, endpoint_offset;
        using Symbol = std::variant<std::reference_wrapper<const UndefinedSymbol>,
                                    std::reference_wrapper<const VersionedSymbol>>;
        // A branch group must cover every normal exit. Its local edges
        // refer only to previously settled, immutable suffixes.
        enum class Binding { kLocalEntry, kPreemptible, kProcedureDefinition };
        struct Branch {
          struct Target {
            Binding binding;
            std::reference_wrapper<const LocalChain> suffix;
          };
          std::size_t offset;
          bool tail;
          std::variant<Symbol, Target> destination;
        };
        using Branches = std::span<const Branch>;
        std::variant<Symbol, Branches> declaration;
        std::size_t local_tail_hops = 0;
        bool endpoint_tail = false;
        // Includes the edge into the first local body, never the declaration.
        std::size_t assumed_local_bindings = 0;
        Binding entry_binding = Binding::kLocalEntry;
        // Only settled suffixes, borrowed from this backend during Visit.
        // A declaration ends the chain without another local transfer.
        struct Step {
          std::size_t function, offset;
          bool tail;
          Binding binding;
          std::reference_wrapper<const LocalChain> suffix;
        };
        std::optional<Step> step{};
        // If present, the first endpoint above and these other sites
        // together cover normal exits. Borrowed from the settled backend.
        struct Alternative {
          std::size_t offset;
          bool tail;
          Symbol symbol;
        };
        std::span<const Alternative> alternatives{};
        // Count physical bodies where the witness stops on throw or fault.
        // A step contributes one exactly when its suffix has a smaller count.
        std::size_t exception_boundaries = 0;
        bool endpoint_omits_handlers = false;
        std::size_t EntryFunction() const { return step ? step->function : endpoint_function; }
      };
      std::optional<LocalChain> local_chain{};
      // The historical read must supply this import at runtime. The
      // declaration is borrowed from the same pinned module as the call.
      struct LoadedImport {
        std::reference_wrapper<const UndefinedSymbol> declaration;
        std::uint64_t address, bias_alignment;
      };
      std::optional<LoadedImport> loaded_import{};
    };
    std::optional<NonreturningCall> nonreturning_call{};
    std::vector<TargetBaseLoad> target_base_loads{};
    std::vector<TargetBaseSelection> target_base_selections{};
    ReadingAddresses addresses{};
    std::vector<ReadingCall> calls{};
    std::optional<UnboundCallSite> call_blocker{};
    std::vector<ReadingInput> inputs{};
    std::vector<ReadingCallPosition> positions{};
    std::vector<JumpBoundary> jumps{};
    std::vector<InstructionBoundary> stops{};
    // An independent, call-free solve with this explicit ISA and ABI profile
    // reproduced the complete definition. No host feature claim.
    std::optional<std::string> verified_leaf_profile{};
    // A separate physical replay under exactly that profile. Copies of
    // the conditional view share the immutable emission, never the decoder.
    std::shared_ptr<const OpenTailLeaf> profile_machine_leaf{};
    // Accepted by the target parser for a new solve. No recovery or host guarantee.
    std::optional<std::string> suggested_profile{};
  };
  std::optional<ConditionalBody> conditional_body;
  // The alternate convention reached a writer. Give the selected
  // convention's independent checked root first chance to handle it.
  bool platform_writer_candidate = false;
  // Independent outcome of the reading decoder, even when no displayable
  // body survived. Never replaces the selected profile's refusal.
  std::optional<Failure> extension_refusal{};
  // A separate, hypothetical projection. Neither a proven call origin
  // nor an address. Valid only for the refused transfer in this recovery.
  std::optional<FrameCallbackCandidate> frame_callback_candidate;
  // Additional SSA observations, never unconditional callee facts.
  struct CallbackInput {
    std::size_t offset;
    IndirectCallOrigin origin;
    bool requires_frame_preservation = false;
  };
  std::vector<CallbackInput> additional_callbacks{};
  CallSummary summary;
  SemanticVerification verification;
  std::string reading;
  // A bounded observation, never a function or a call-summary dependency.
  struct WindowReading {
    std::size_t bytes;
    bool image_relative;
    std::optional<VirtualAddress> jump{};
    bool environment_boundary = false;
  };
  std::optional<WindowReading> reading_window;
  bool HasReading() const { return !reading.empty() || reading_window.has_value(); }
  // Executable only with a matching external event environment. Never a
  // closed Source or an input to ABI inference. VisitCalls distinguishes
  // an unwind prefix from an adapter with terminal completion evidence.
  std::string open_body;
  std::vector<ReadingInput> reading_inputs;
  std::vector<ReadingCallPosition> reading_positions;
  EntryRegion::StopStatement resume_stop{};
  std::vector<ReadingStackWrite> reading_stack_writes;
  ReadingAddresses reading_addresses{};
  std::vector<JumpBoundary> reading_jumps;
  std::vector<InstructionBoundary> reading_stops;
  // A distinct projection from unverified exception metadata. All offsets
  // are relative to the original function. No normal-entry facts survive.
  struct LandingReading {
    std::vector<std::size_t> entries;
    // Half-open physical byte ranges also reachable from ordinary entry.
    // Only the instruction locations are shared, never incoming values.
    std::vector<DataRange> shared_code{};
    std::vector<InstructionBoundary> stops;
    std::vector<ReadingCall> calls;
    // Positions and pre-transfer definitions belong only to this projection.
    std::vector<ReadingInput> origins;
    std::vector<ReadingCallPosition> positions;
    std::vector<ReadingStackWrite> stack_writes;
    std::string text;
    std::size_t instructions = 0;
  };
  std::shared_ptr<const LandingReading> candidate_handlers{};
  // A call-free bounded graph has exactly the ordinary entry projection.
  // Forward its verified fragment instead of decoding it a second time.
  std::optional<EntryRegion> prepared_entry;
  // Ephemeral projection of one immutable emission. Never cache across
  // re-lifting, a changed binding environment or a replacement adapter.
  struct OpenRelation {
    bool ordinary = false;
    bool normal = false;
    bool ordered_memory = false;
    bool terminal_faults = false;
    bool unwind_prefix = false;
    bool range_prefix = false;
    bool jump_prefix = false;
    bool instruction_prefix = false;
    bool state_prefix = false;
    // Machine-state return only. No caller preservation or call signature.
    bool state_leaf = false;
    bool dispatch = false;
    // Relative to equal entry states, common local primitives and a
    // shared environment. Never an unconditional ABI guarantee.
    bool modular = false;
    // Set only for the instance-scoped relation. The caller must also
    // supply matching executable bytes and an unchanged mapping.
    std::optional<std::uint64_t> maximum_bias{};
    OpenResumeProof resume = OpenResumeProof::kUnverified;

    bool HasPrefix() const {
      return range_prefix || unwind_prefix || jump_prefix || instruction_prefix || state_prefix;
    }

    bool CanChain() const {
      return dispatch && (resume == OpenResumeProof::kTailOnly || resume == OpenResumeProof::kExplicitDestination);
    }
  };

  // Validate the physical call sequence during the consumer's existing
  // walk. Target and per-site transfer identity are checked at lowering.
  template<class Visitor>
  OpenRelation VisitCalls(Visitor&& visit) const {
    OpenRelation result;
    if (!summary.decoded) return result;
    std::size_t tails = 0;
    const auto& binding = verification.open_binding;
    const auto& paths = verification.open_paths;
    // Every reachable physical point needs a distinct instruction slot.
    // This also bounds service PCs, which aren't stored in the call list.
    const bool relative = verification.open_image_relative;
    bool located = binding && binding->Valid() &&
                   (binding->model == OpenImageBinding::Model::kRebased) == relative &&
                   paths.reachable <= binding->bytes / binding->stride;
    auto limit = located && relative ? binding->ExtentBiasLimit() : std::uint64_t{};
    const ReadingCall* previous = nullptr;
    bool ordered = true;
    for (const auto& call : summary.calls) {
      if ((previous && call.offset <= previous->offset) ||
          call.image_relative != verification.open_image_relative) ordered = false;
      if (located) {
        // A final supervisor request owns the last slot. Earlier calls
        // still need a local successor, including the last listed call.
        const auto scope = paths.range_bytes && !paths.terminal_supervisor && !paths.fallthrough_exit &&
                           &call == &summary.calls.back()
                               ? ResumeScope::kRangeEnd : ResumeScope::kLocal;
        located = binding->Include(call, limit, scope) &&
                  (!(paths.terminal_supervisor || paths.fallthrough_exit) ||
                   call.offset != binding->bytes - binding->stride);
      }
      previous = &call;
      tails += call.tail;
      visit(call);
    }
    result.ordinary = tails < summary.calls.size();
    // A supervisor request has its own reply protocol. It cannot close
    // the physical summary or participate in ordinary call dispatch.
    const bool services = paths.supervisor_sites != 0;
    // A relative projection can still describe local transitions without
    // bias evidence. Fixed dispatch always requires the actual code extent.
    if (!relative && !located) return result;
    const bool fixed = !relative && located;
    const bool bound = relative && located;
    const bool prefix = verification.open_unwind_prefix;
    const bool range = paths.range_bytes != 0;
    const bool jumps = paths.register_exits != 0;
    const bool stops = paths.instruction_exits || paths.taken_exits;
    const bool state = paths.explicit_returns || paths.no_local_exit;
    if (bool(paths.explicit_returns) != summary.reading_explicit_return ||
        paths.explicit_returns > paths.returns || (paths.explicit_returns && !summary.has_return_site) ||
        paths.no_local_exit != (summary.reading_no_local_exit && summary.open_control) ||
        (paths.no_local_exit && (summary.has_return_site || paths.returns || paths.tails ||
                                 paths.terminal_traps || jumps || stops || range))) return result;
    const bool cut = jumps || stops;
    const bool restricted = services || prefix || range || cut || state;
    if (paths.taken_exits > reading_stops.size() ||
        paths.instruction_exits != reading_stops.size() - paths.taken_exits) return result;
    auto transfer = summary.calls.begin();
    auto branch = reading_jumps.begin();
    std::optional<std::size_t> prior_stop;
    std::size_t taken = 0;
    for (const auto& stop : reading_stops) {
      if (!located || !binding->Contains(stop.offset) || (prior_stop && stop.offset <= *prior_stop) ||
          stop.offset != stop.witnessed_offset || stop.taken_displacement != stop.witnessed_displacement ||
          (!stop.offset && !stop.taken_displacement) ||
          (paths.terminal_supervisor && stop.offset == binding->bytes - binding->stride)) return result;
      taken += stop.taken_displacement.has_value();
      while (transfer != summary.calls.end() && transfer->offset < stop.offset) ++transfer;
      while (branch != reading_jumps.end() && branch->offset < stop.offset) ++branch;
      if ((transfer != summary.calls.end() && transfer->offset == stop.offset) ||
          (branch != reading_jumps.end() && branch->offset == stop.offset)) return result;
      prior_stop = stop.offset;
    }
    if (taken != paths.taken_exits ||
        (paths.fallthrough_exit && (!range || paths.terminal_supervisor ||
                                    (!stops && summary.calls.empty())))) return result;
    if (paths.fragmented_instructions && (restricted || !summary.calls.empty())) return result;
    if (paths.register_exits != reading_jumps.size()) return result;
    const JumpBoundary* prior_jump = nullptr;
    auto call = summary.calls.begin();
    for (const auto& jump : reading_jumps) {
      // Both streams are in physical order. One instruction cannot be
      // both a request and an unexecuted handoff.
      while (call != summary.calls.end() && call->offset < jump.offset) ++call;
      if ((call != summary.calls.end() && call->offset == jump.offset) ||
          (prior_jump && prior_jump->offset >= jump.offset) ||
          !located || !binding->Contains(jump.offset) ||
          (paths.terminal_supervisor && jump.offset == binding->bytes - binding->stride) ||
          jump.offset != jump.witnessed_offset || jump.target_register != jump.witnessed_register)
        return result;
      prior_jump = &jump;
    }
    if (range != summary.incomplete_continuation) return result;
    if (summary.calls.empty() && !cut && !state) {
      // A supervisor request in a leaf has its own continuation protocol.
      // Never reuse this evidence for a tail transfer or a dispatch hit.
      if (!located || !paths.CoversReturningLeaf() || !summary.has_return_site ||
          summary.reading_explicit_return || summary.reading_no_local_exit ||
          !summary.reading_control_available || reading_window || !reading_stops.empty() ||
          prefix != summary.reading_omits_handlers || services != summary.reading_environment_boundary ||
          (services || prefix || paths.fragmented_instructions) != summary.open_control || open_body.empty() ||
          verification.closed || !verification.unique_open_entry || !verification.open_control_verified ||
          !verification.open_requests_verified || prefix == verification.open_completions_verified ||
          verification.open_resume != OpenResumeProof::kNoCalls) return result;
      result.state_leaf = !prefix;
      result.unwind_prefix = prefix;
      if (bound) result.maximum_bias = limit;
      return result;
    }
    if (paths.terminal_supervisor && (!range || !services)) return result;
    if (range && ((summary.calls.empty() && !paths.fallthrough_exit) || !located ||
                  binding->bytes != paths.range_bytes)) return result;
    // Exactly one scope must be witnessed by the lowering.
    if ((prefix || range || cut || state) == verification.open_completions_verified) return result;
    if (prefix != summary.reading_omits_handlers ||
        services != summary.reading_environment_boundary || restricted != summary.open_control ||
        (restricted && (!summary.reading_control_available ||
                      reading_window ||
                      (!fixed && !bound) ||
                      !paths.interaction_closed))) return result;
    const bool no_calls = summary.calls.empty();
    if (!ordered || tails != paths.tails || open_body.empty() ||
        !verification.open_control_verified || !verification.open_requests_verified ||
        !(no_calls ? (cut ? paths.CoversStoppedPrefix() : paths.CoversStatePrefix())
                   : paths.Covers(summary.calls.size()))) return result;
    const auto expected = no_calls ? OpenResumeProof::kNoCalls :
                          result.ordinary ? OpenResumeProof::kExplicitDestination : OpenResumeProof::kTailOnly;
    if (prefix || range || cut || state) {
      if (!verification.unique_open_entry || verification.closed || verification.open_resume != expected ||
          paths.ordered_fault_steps != paths.memory_steps || paths.unresolved_local_exits) return result;
      result.unwind_prefix = prefix && !range && !cut;
      result.state_prefix = state && !prefix && !range && !cut;
      result.instruction_prefix = stops;
      result.jump_prefix = jumps;
      result.range_prefix = range;
      if (bound) result.maximum_bias = limit;
      return result;
    }
    result.normal = true;
    const bool ordered_memory = paths.ordered_fault_steps == paths.memory_steps;
    result.ordered_memory = ordered_memory && paths.memory_steps;
    if (!ordered_memory || paths.unresolved_local_exits) return result;
    result.terminal_faults = true;
    result.dispatch = !services && verification.unique_open_entry && fixed;
    if (verification.open_resume == expected) {
      result.resume = expected;
      if (bound && verification.unique_open_entry && paths.interaction_closed)
        result.maximum_bias = limit;
      result.modular = paths.interaction_closed &&
          (result.maximum_bias.has_value() || (fixed && verification.unique_open_entry));
    }
    return result;
  }
};

// These apply only to the selected callee after a successful target guard.
using MatchedTargetGuarantees = EntryGuarantees;

struct DispatchTarget {
  std::size_t function;
  std::uint64_t address;
  // Scoped to equality with this address, never to the fallback.
  MatchedTargetGuarantees on_match{};
  // Equality alone cannot discharge a checked callee's return obligation.
  bool checked_return = false;
};

// Independent observations for another physical request in the same
// function. A register number alone never identifies a callback.
struct DispatchProposal {
  std::size_t offset;
  unsigned target_register;
  std::span<const std::size_t> candidates;
};
struct DispatchGroup {
  std::size_t offset;
  unsigned target_register;
  // Zero denotes the ordinary primary, n + 1 an earlier owning group.
  // Indices, not spans, survive copying or moving the enclosing dispatch.
  std::variant<std::vector<DispatchTarget>, std::size_t> arms;
  MatchedTargetGuarantees on_match{};
};

struct GuardedDispatch {
  std::string text;
  std::size_t offset;
  unsigned target_register;
  std::vector<DispatchTarget> targets;
  std::uint32_t checked_registers = 0;
  std::vector<std::size_t> checked_dependencies;
  bool exhaustive = false;
  // Intersection across all accepted arms, excluding unknown targets.
  MatchedTargetGuarantees on_match{};
  std::vector<DispatchGroup> additional_sites{};
  bool tail = false;
  std::uint32_t checked_vector_low64 = 0;
  std::size_t instructions = 0;
  std::vector<DispatchStop> stops{};

  // Borrowed only for publication within the originating immutable image.
  // The table's extent defines the ID domain, including direct dependencies.
  std::span<const Function> image{};
  std::size_t caller = SIZE_MAX;

  std::span<const DispatchTarget> AdditionalTargets(std::size_t i) const & {
    if (i >= additional_sites.size()) return {};
    const auto& arms = additional_sites[i].arms;
    if (const auto* own = std::get_if<std::vector<DispatchTarget>>(&arms)) return *own;
    const auto owner = std::get<std::size_t>(arms);
    if (!owner && !tail) return targets;
    if (!owner || owner > i) return {};
    const auto* prior = std::get_if<std::vector<DispatchTarget>>(&additional_sites[owner - 1].arms);
    return prior ? std::span<const DispatchTarget>(*prior) : std::span<const DispatchTarget>{};
  }
  std::span<const DispatchTarget> AdditionalTargets(std::size_t) const && = delete;
};

// Physical state at a local jump destination, without callable-entry facts.
// Like ordinary readings, requests borrow names and linkage evidence from
// this image visit. They confer no callable contract on a destination.
struct JumpRegion {
  std::string text;
  std::size_t instructions;
  std::vector<std::size_t> stops;
  std::vector<ReadingCall> requests;
  // The last ordinary request writes a link just outside the decoded range.
  bool resume_outside = false;
  // Guarded jumps remain stops when the actual target cannot be entered.
  std::vector<RecoveryEvidence::JumpBoundary> register_jumps{};
  std::vector<RecoveryEvidence::InstructionBoundary> decode_stops{};
  // Unique physical writers across all guarded landings, ordered by
  // transfer offset and register. No ordinary-entry values are imported.
  std::vector<ReadingInput> inputs{};
  // Historical pointer reads supplying indirect call bases in this region.
  std::vector<TargetBaseLoad> target_base_loads{};
  // The most recent landing or normal resumption supplies a register.
  // Paths may agree on its slot without identifying a particular call.
  struct TargetState {
    std::size_t call_offset;
    ReadingCall::BaseSource source;
  };
  std::vector<TargetState> target_states{};
  // A path-specific explanation of a load base. Never a binding or a
  // table anchor. References are indices in this region and can cycle.
  struct BaseJoin {
    struct Reference { std::size_t index; };
    // Arithmetic on the loaded word is distinct from the addressing
    // mode of the read itself. Both index samples retain their own PC.
    struct Load {
      TargetLoadOperand operand;
      std::uint64_t addend;
      std::optional<EvaluatedIndex> index;
    };
    struct Incoming {
      enum class Edge { kLanding, kTaken, kFallthrough, kResume };
      Edge edge;
      std::size_t offset;  // landing itself, or the predecessor instruction
      std::variant<std::monostate, ReadingCall::BaseSource, Load, Reference> value;
    };
    std::size_t offset;
    unsigned reg;
    std::vector<std::size_t> loads;
    std::vector<Incoming> incoming;
  };
  std::vector<BaseJoin> target_base_joins{};
};

// A physical destination or range end with no verified function extent. Offsets
// belong to this prefix alone, never to the enclosing caller's index.
struct CalledPrefix {
  std::string body;
  OpenImageBinding binding;
  std::vector<EntryStop> stops;
  // Physical order within this prefix. Ordinary requests require explicit
  // resume destinations. Any declaration borrows the enclosing image.
  std::vector<ReadingCall> requests;
  OpenPathEvidence paths;
  std::optional<std::uint64_t> maximum_bias;
  std::vector<TargetLoad> prior_loads{};
  std::vector<RecoveryEvidence::InstructionBoundary> instruction_stops{};
  // Physical containment only. The suffix has no independent ABI identity.
  std::optional<CodeLocation> interior{};
  TargetSources target_sources{};
};
using VisitCalledPrefix = std::function<void(CalledPrefix&&)>;
// Range ends alone cannot authorize a new entry inside an indexed range.
using IsDirectDestination = std::function<bool(VirtualAddress)>;
// Never dispatch a conditional destination through the selected profile.
using VisitProfilePrefix = std::function<void(const std::string&, CalledPrefix&&)>;
// All instructions in this interval preserve machine state on normal
// execution. This is neither a function nor permission to skip a fetch.
using VisitInertSpan = std::function<void(const OpenImageBinding&)>;

struct ProcedurePrefix {
  std::string body;
  VirtualAddress slot;
  std::size_t bytes;
  RecoveryEvidence::JumpBoundary jump;
  OpenPathEvidence paths;
  std::optional<std::uint64_t> maximum_bias;
  unsigned bias_alignment;
};

struct OpenTailLeaf {
  std::string body;
  bool requires_supervisor = false;
  OpenPathEvidence paths;
  // Only rebased, independently verified machine leaves have a binding.
  std::optional<OpenImageBinding> binding{};
};

struct DispatchSite;

enum class DefinitionBinding { kSelected, kAssumeLocal };
struct ProfileDefinition {
  std::string text;
  std::vector<std::size_t> targets;
};

class Backend {
 public:
  Backend() = default;
  Backend(const Backend&) = delete;
  Backend& operator=(const Backend&) = delete;
  virtual ~Backend() = default;
  virtual Description Describe() const = 0;
  virtual std::span<const Function> Functions() const = 0;
  virtual Result Recover(std::size_t index, std::vector<FunctionArgument>* arguments = nullptr,
                         RecoveryEvidence* evidence = nullptr) const = 0;
  virtual std::optional<ProfileDefinition> RecoverProfileDefinition(
      std::string_view, std::size_t, DefinitionBinding, RecoveryEvidence* = nullptr) const { return {}; }
  virtual std::vector<std::size_t> InitialFunctionTable(VirtualAddress) const { return {}; }
  virtual std::optional<CodeLocation> LocateCode(VirtualAddress) const { return {}; }
  // Borrowed until Visit returns. Initial bytes in one readable, non-writable
  // mapping, ending before any fixup or unbacked byte. Never a live read.
  virtual Bytes ReadOnlyData(VirtualAddress) const { return {}; }
  // Initial linked address of a byte in readable non-code memory.
  // Neither the pointer value at runtime nor the extent of an object is known.
  virtual std::optional<VirtualAddress> InitialDataPointer(VirtualAddress) const { return {}; }
  // Sparse, non-exhaustive file observations up to an inclusive index.
  virtual std::vector<RelativeCodeSlot> InitialCodeSlots(
      VirtualAddress, unsigned /*stride*/, std::uint64_t /*upper*/) const { return {}; }
  // Optional companion for a strict definition. Only pass the finished
  // observation for that target from this backend's current module.
  virtual std::string RenderReturnView(const ReturnUseSummary&) const { return {}; }
  // Sorted checked callees from this image. A false return stops every
  // enclosing adapter without restoring or otherwise changing guest state.
  // For an independent root, the caller may append reading-only evidence
  // to the result of Recover on the same function and image.
  virtual std::optional<CheckedSource> RecoverChecked(
      std::size_t, std::span<const std::size_t> = {}, RecoveryEvidence* = nullptr) const { return {}; }
  // Rendering only. The export scheduler owns the eligibility proof and
  // the corresponding already emitted state body in the same image.
  // Optional image-wide observer for one actual return, never a callable summary.
  virtual std::string RenderOpenReturnObserver() const { return {}; }
  virtual std::optional<CheckedSource> RenderEnvironmentReturn(
      std::size_t, std::size_t) const { return {}; }
  virtual std::optional<CheckedSource> RenderRegionReturn(
      std::size_t, EntryRegion&&) const { return {}; }
  virtual std::optional<CheckedSource> RenderDispatchReturn(
      std::size_t, GuardedDispatch&&) const { return {}; }
  virtual std::optional<EntryRegion> RecoverEntry(std::size_t index) const = 0;
  virtual std::optional<JumpRegion> RecoverJumpRegion(
      std::size_t, std::span<const std::size_t>) const { return {}; }
  // Independent physical state proof for an exact entry. The
  // ordinary ABI projection may omit observable register writes.
  virtual std::optional<OpenTailLeaf> RecoverOpenLeaf(
      std::size_t, OpenImageBinding::Model = OpenImageBinding::Model::kFixed) const { return {}; }
  // A verified direct first hop, ending before the runtime register transfer.
  virtual std::optional<ProcedurePrefix> RecoverProcedurePrefix(VirtualAddress) const { return {}; }
  // Distinct observed destinations in increasing order. Synchronous visit.
  virtual void RecoverCalledPrefixes(std::span<const VirtualAddress>, const VisitCalledPrefix&,
                                     const VisitInertSpan& = {}, const VisitProfilePrefix& = {},
                                     const IsDirectDestination& = {}) const {}
  // Checked entries are in ascending directory order from this backend.
  // Additional groups must be ordered by strictly increasing byte offset.
  // Only one indirect site may remain for the primary candidates. Match its
  // returned offset and register to the originating request before export.
  virtual std::optional<GuardedDispatch> RecoverDispatch(
      std::size_t, std::span<const std::size_t>, std::span<const std::size_t> = {},
      std::span<const DispatchProposal> = {},
      std::optional<RecoveryEvidence::JumpBoundary> = {}) const { return {}; }
  // Publication requires the originating backend's live, closed contracts.
  // Missing evidence must never be supplied by the body under review.
  virtual bool ValidateDispatch(const DispatchSite&, const GuardedDispatch&, std::size_t,
                                std::span<const std::size_t>, std::span<const std::size_t>,
                                std::span<const DispatchProposal> = {}) const { return false; }
};
using Visitor = std::function<int(const Backend&)>;
using VisitResult = std::variant<int, Failure>;
class FrontendFactory {
 public:
  virtual ~FrontendFactory() = default;
  virtual std::string_view Format() const = 0;
  // Caller pins immutable bytes until return. Backend and views cannot escape
  // the synchronous callback. Concurrent readers must join before it returns.
  virtual VisitResult Visit(Bytes input, const Visitor& visitor,
                            std::string_view profile = {}) const = 0;
};
// Static lifetime. nullptr delegates to the existing validating ABC reader.
const FrontendFactory* SelectFrontend(Bytes input);
}  // namespace abcd::artifact
