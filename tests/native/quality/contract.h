// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "abcd/artifact/frontend.h"

namespace quality {
using Json = nlohmann::json;
using std::string;

string HostRuntime(const std::filesystem::path& state);

// Source expectations are private to the evaluator. Only the stripped image
// and its anonymous function boundaries go to the artifact frontend.
enum class Type { kU32, kU64, kI32, kI64, kPointer };
struct Access {
  unsigned base, bits;  // ABI slot and observed width
  std::int64_t displacement;
  unsigned stride = 0;  // Nonzero for a positive dynamic index in slot 1
  bool write = false;
  unsigned signed_result = 0;  // Required signed load result width, if any.
};
// Expected argument of one callee reading memory. A stride denotes a
// zero-extended word index, normally in slot 1.
struct ReadArgument {
  unsigned slot, base;
  std::int64_t displacement;
  unsigned stride;
  // Member coordinates belong to the innermost object. Callers may pass
  // an enclosing object whose callee advances further before the read.
  abcd::artifact::AddressMembers members{};
  std::int64_t callee_displacement = 0;
  unsigned callee_stride = 0;
  string target{};  // Direct source callee, including plain reader calls.
  std::uint8_t index_slot = 1;
  bool write = false;  // A reader may also write through this argument.
  // An unchanged scalar input after the address, independent of indexing.
  std::optional<unsigned> trailing_input{};
  abcd::artifact::AddressIndex Index() const {
    return stride ? abcd::artifact::AddressIndex{index_slot, 32, false, stride}
                  : abcd::artifact::AddressIndex{};
  }
};
struct ReadPair {
  std::array<ReadArgument, 2> calls;
  // Independent source expectation in caller coordinates. An empty union
  // rejects a unique position, never either argument.
  abcd::artifact::AddressMembers members{};
  // An element shape describes possible fields, not one shared location.
  // Keep its source expectation independent of the single-position union.
  abcd::artifact::AddressMembers element_members{};
  bool Conflict() const { return members.empty(); }
  bool IndependentElements() const { return !element_members.empty(); }
};
// Type evidence on a pass-through pointer is independent of the scalar
// argument order and result adjustment exercised by the execution oracle.
struct ElementForward {
  unsigned base, slot;
  std::uint64_t stride;
  abcd::artifact::AddressMembers members;
  bool swap_indices;
  std::uint64_t increment;
  abcd::artifact::ElementSubobjects children{};
};
// Source coordinates of a two-element subarray. Only the hop belongs
// to the actual argument. The anchor includes all downstream prefixes.
struct ElementProjection {
  unsigned anchor, hop;
};
struct ExpectedStatefulCall {
  string symbol;
  std::uint32_t inputs, wide_inputs;
  unsigned result_register, result_bits;
  std::uint32_t references;
};
// Resolve the expected symbol in this image. Neither the backend index nor
// the location of the result commit is fixed across optimization levels.
struct CallTarget {
  std::size_t index;
  bool adapter_commits_result;
  std::size_t offset;
  bool tail;
  const abcd::artifact::Source* callee = nullptr;  // Borrowed for this assessment.
};
using ReadTargets = std::array<std::optional<CallTarget>, 2>;
// One arithmetic interpretation, independent of the parameter declaration.
// Source and linked-instruction expectations are collected separately.
struct IntegerUse {
  unsigned slot, bits;
  bool is_signed;
  bool operator==(const IntegerUse&) const = default;
};
// The returned high half can have a different interpretation from the
// multiply instruction. Record its source operands in canonical slot order.
struct ExpectedHighProductResult {
  unsigned first, second;
  bool is_signed;
};
struct ExpectedProductCall {
  string symbol;
  bool tail;
  std::array<unsigned, 2> arguments;  // Caller slots passed to X0 and X1.
  bool is_signed;  // Source multiplication, independent of the linked instruction.

  std::vector<IntegerUse> Uses() const {
    std::vector<IntegerUse> uses{{arguments[0], 64, is_signed}};
    if (arguments[1] != arguments[0]) uses.push_back({arguments[1], 64, is_signed});
    return uses;
  }
};
// A joined pointer is either used locally, forwarded, or chosen from
// different origins by a bit in guest memory. Only the last lacks a
// representable entry-relative call argument.
enum class AddressJoin { kNone, kLocal, kForwarded, kDifferent };
enum class FieldMutation { kNone, kWrite, kReplace, kAdd, kSubtract, kXor };
struct Example {
  string symbol, category, source;
  std::vector<Type> inputs;
  Type result;
  unsigned source_locals = 0;
  std::vector<Access> accesses{};
  bool nested = false;
  std::optional<ReadArgument> read_argument{};
  std::optional<ExpectedStatefulCall> stateful_call{};
  std::vector<IntegerUse> integer_uses{};
  std::optional<ExpectedHighProductResult> high_product_result{};
  std::optional<ExpectedProductCall> product_call{};
  // Independent source coordinates for a local field plus a read-only call.
  // The call's own member list stays relative to its innermost anchor.
  abcd::artifact::AddressMembers combined_members{};
  bool Combined() const { return !combined_members.empty(); }
  AddressJoin join = AddressJoin::kNone;
  string unproven_target{};
  unsigned choice_stride = 0;  // Bytes between alternatives selected by a loaded low bit.
  bool Joined() const { return join != AddressJoin::kNone; }
  std::optional<ReadPair> read_pair{};
  std::optional<ElementForward> element_forward{};
  std::optional<ElementProjection> projection{};
  FieldMutation mutation = FieldMutation::kNone;
  bool MemberProbe() const { return category == "member_uses"; }
  bool PointeeCall() const { return category == "pointee_calls"; }
  bool PointeeProbe() const { return category == "pointees" || PointeeCall(); }
};
struct Catalog {
  string preamble;
  std::vector<Example> examples;
};
Catalog Examples(bool cpp);

// Positions inside one external buffer. Pointer bytes must be restored
// to their original sentinels only after checking the relocated values.
struct Relocation {
  unsigned slot, target;
};
// Registers use small virtual offsets in the host memory model. The guest
// harness relocates pointer argument 0 to the corresponding real address.
template <std::size_t Bytes>
struct ExecutionTrial {
  static constexpr std::size_t record_bytes = 8 + Bytes;
  string symbol;
  std::array<std::uint64_t, 3> arguments{};
  bool pointer = false;
  std::array<std::uint8_t, Bytes> memory{};
  std::vector<Relocation> relocations{};
  // When present, X1 and X2 address the same observable buffer as X0.
  // Offset zero aliases X0. An absent offset preserves the scalar argument.
  std::array<std::optional<unsigned>, 2> buffer_offsets{};
  std::array<std::uint64_t, 2> trailing{};  // X3 and X4
  // On return these slots may contain new interior pointers. Compare their
  // actual offsets plus one, preserving zero as the null pointer.
  std::vector<unsigned> pointer_writes{};
  bool pointer_result = false;
};
using Trial = ExecutionTrial<64>;
using ContextTrial = ExecutionTrial<384>;
struct Translation {
  string symbol;
  unsigned index;  // Physical backend index, independent of source order
  string text;
};
struct Execution {
  bool compiled = false, ran = false;
  string records, error;
};
inline constexpr std::size_t record_size = Trial::record_bytes;

// Return tightly packed little-endian records in trial order. All captures
// live in the caller's private CLI workspace. Do not modify the input object.
string Guest(std::span<const Trial> trials, const std::filesystem::path& object);
string Guest(std::span<const ContextTrial> trials, const std::filesystem::path& object);
std::vector<Execution> Host(std::span<const ContextTrial> trials, std::span<const Translation> translations,
                            const string& compiler, const std::filesystem::path& include_dir,
                            const std::filesystem::path& state);
std::vector<Execution> Host(std::span<const Trial> trials, std::span<const Translation> translations,
                            const string& compiler, const std::filesystem::path& include_dir,
                            const std::filesystem::path& state);

// Pure assessment of a single function. Missing proof must remain visible.
struct JoinedSlot {
  std::int64_t offset;  // Relative to the entry SP, from linked instructions.
  bool stack_base;
};
enum class SignatureBasis { kSource, kEliminatedSelector, kDynamicTail, kUnverified };
void AssessBodySignature(Json& report, const Example& example, const abcd::artifact::Source& source);
void AssessGuestFields(Json& row, const Example& example, const abcd::artifact::Source* source,
                       std::span<const Access> stable = {});
Json Assess(const Example& example, const abcd::artifact::Source& recovered,
            std::optional<CallTarget> target = std::nullopt,
            std::span<const IntegerUse> machine_uses = {},
            std::span<const IntegerUse> forwarded_machine_uses = {},
            std::optional<JoinedSlot> joined_slot = std::nullopt,
            SignatureBasis basis = SignatureBasis::kSource, const ReadTargets& targets = {});
void CheckScoring();
}  // namespace quality
