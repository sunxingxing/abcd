// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "address_expression.h"
#include "contract.h"
#include "instance_evidence.h"
#include "joined_address.h"
#include "member_uses.h"
#include "read_pair_expression.h"
#include "subobjects.h"
#include "cli_fixture.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace quality {
namespace {
using abcd::artifact::AddressIndex;
using abcd::artifact::AddressMembers;
using abcd::artifact::Source;
using std::string_view;

struct Score {
  std::size_t matched = 0, total = 0;
  void Observe(bool match) {
    matched += match;
    ++total;
  }
  Json Report() const { return {{"matched", matched}, {"total", total}}; }
};

unsigned Bits(Type type) {
  return type == Type::kI32 || type == Type::kU32 ? 32 : 64;
}

string_view ExpectedType(Type type) {
  constexpr string_view types[]{"u32", "u64", "i32", "i64", "pointer"};
  return types[static_cast<unsigned>(type)];
}

struct Signature {
  string_view kind = "state";
  std::array<unsigned, 32> parameters{};
  unsigned result = 0, result_bits = 0;
  abcd::artifact::AddressInputs addresses{};

  void Input(unsigned slot, unsigned bits) {
    if (slot < parameters.size()) parameters[slot] = std::max(parameters[slot], bits);
  }

  void Registers(string_view interface_kind, const abcd::artifact::ScalarInterface& facts) {
    kind = interface_kind;
    result = facts.result_register;
    result_bits = facts.result_bits;
    for (auto mask = facts.inputs; mask; mask &= mask - 1) {
      const unsigned slot = std::countr_zero(mask);
      Input(slot, facts.ParameterBits(slot));
    }
  }
};

// Mirror the helper boundary, including shared physical operands. Reference
// outputs and the state adapter are not additional incoming ABI arguments.
Signature Interface(const Source& source) {
  Signature signature;
  signature.addresses = source.addresses;
  signature.addresses.Include(source.forwarded_addresses, UINT32_MAX);
  for (const auto& arg : source.address_arguments) {
    if (arg.base >= 32) continue;
    if (arg.read) signature.addresses.reads |= 1u << arg.base;
    if (arg.write) signature.addresses.writes |= 1u << arg.base;
  }
  if (source.load_result || source.store_bits) {
    const auto& memory = source.memory_parameters;
    signature.kind = source.store_bits ? "writer" : "reader";
    signature.Input(memory.base, 64);
    if (memory.index_width) signature.Input(memory.index, memory.index_width);
    if (source.store_input) signature.Input(*source.store_input, source.store_bits);
    for (unsigned mask = memory.scalar_inputs; mask; mask &= mask - 1) {
      const unsigned slot = std::countr_zero(mask);
      signature.Input(slot, (memory.wide_inputs & (1u << slot)) ? 64 : 32);
    }
    if (source.load_result) {
      signature.result = *source.load_result;
      signature.result_bits = source.load_bits;
    }
  } else if (source.stateful.inputs || source.stateful.result_bits) {
    // Entry arguments can be explicit even when no normal return is proven.
    signature.Registers("stateful", source.stateful);
  } else {
    const auto& scalar = source.extra_outputs ? source.computation : source.scalar;
    if (scalar.result_bits)
      signature.Registers(source.extra_outputs ? "computation" : "scalar", scalar);
  }
  return signature;
}

void AssessSignature(Json& report, const Example& example, const Source& source,
                     const Signature& signature, SignatureBasis basis) {
  const auto& addresses = signature.addresses;
  Score slots, widths, address_uses;
  Json inputs = Json::array();
  bool exact = signature.kind != "state";
  bool machine = exact && basis != SignatureBasis::kUnverified;
  for (std::size_t slot = 0; slot < signature.parameters.size(); ++slot) {
    const auto bit = std::uint32_t{1} << slot;
    const bool expected = slot < example.inputs.size();
    const unsigned parameter = signature.parameters[slot];
    const bool address = (addresses.Registers() & bit) != 0;
    if (!expected && !parameter && !address) continue;
    // A narrowed helper still consumes a W slot. Report the narrowing
    // separately so that it never implies recovery of the source type.
    const unsigned width = parameter ? std::max(32u, parameter) : 0;
    const unsigned wanted = expected ? Bits(example.inputs[slot]) : 0;
    const bool pointer = expected && example.inputs[slot] == Type::kPointer;
    if (expected) {
      slots.Observe(parameter != 0);
      widths.Observe(width == wanted);
      if (pointer) address_uses.Observe(address);
    }
    const bool match = expected && width == wanted && pointer == address;
    exact &= match;
    const bool eliminated = basis == SignatureBasis::kEliminatedSelector && slot + 1 == example.inputs.size();
    // The linked index uses all 32 bits. A byte-sized parameter shares
    // its ABI slot but cannot represent every proven argument.
    const bool wrong_width = width != wanted || (basis == SignatureBasis::kEliminatedSelector &&
                                                 !eliminated && parameter != wanted);
    machine &= eliminated ? !parameter && !address : match && !wrong_width;
    const auto status = basis == SignatureBasis::kUnverified ? "unverified"
                      : eliminated ? (parameter || address ? "unexpected" : "eliminated")
                      : !expected ? "unexpected" : !parameter ? "missing"
                      : wrong_width ? "wrong_width" : pointer != address ? "wrong_role" : "matched";
    inputs.push_back({{"slot", slot}, {"expected_bits", wanted}, {"abi_bits", width},
                      {"machine_status", status},
                      {"expected_type", expected ? ExpectedType(example.inputs[slot]) : "absent"},
                      {"parameter_bits", parameter}, {"expected_address", pointer},
                      {"aliases_state_slot", bool(source.stateful_references & bit)},
                      {"direct_address", bool(source.addresses.Registers() & bit)},
                      {"forwarded_address", bool(source.forwarded_addresses.Registers() & bit)},
                      {"read", bool(addresses.reads & bit)}, {"write", bool(addresses.writes & bit)},
                      {"indexed", bool(addresses.indexed & bit)}});
  }
  const bool result_slot = signature.result_bits != 0 && signature.result == 0;
  const bool result = result_slot && signature.result_bits == Bits(example.result);
  exact &= result && example.inputs.size() <= signature.parameters.size();
  machine &= result && example.inputs.size() <= signature.parameters.size();
  if (basis == SignatureBasis::kDynamicTail) {
    // A memory-selected pointer has a direct read role, but no unique
    // entry-relative call argument. A register-only fallback cannot pass.
    machine &= (signature.kind == "stateful" || signature.kind == "reader") &&
               source.addresses.reads == 1 && !addresses.writes;
  }
  auto& metrics = report["metrics"];
  // Count interface incidence across all assessments. Only stateful bodies
  // contribute to the denominators of the corresponding coverage metrics.
  const bool stateful = signature.kind == "stateful";
  metrics["stateful_interfaces"] = Score{stateful, 1}.Report();
  auto record = [&](const string& name, Score score) {
    metrics[name] = score.Report();
    metrics["stateful_" + name] = (stateful ? score : Score{}).Report();
  };
  record("abi_signature", {exact, 1});
  metrics["machine_abi_signature"] = Score{machine, 1}.Report();
  record("input_slots", slots);
  record("input_widths", widths);
  record("result_slot", {result_slot, 1});
  record("result_width", {result, 1});
  metrics["address_inputs"] = address_uses.Report();
  report["interface"] = signature.kind;
  report["inputs"] = std::move(inputs);
  report["extra_outputs"] = source.extra_outputs;
  report["result"] = {{"expected_bits", Bits(example.result)}, {"bits", signature.result_bits},
                      {"expected_type", ExpectedType(example.result)},
                      {"slot", signature.result_bits ? Json(signature.result) : Json(nullptr)}};
  report["signedness"] = nullptr;
  report["pointer_type"] = nullptr;
}

// A field aggregates static sites, whereas an indexed observation describes
// one physical instruction and carries no load/store direction.
using Coordinate = std::tuple<unsigned, std::int64_t, std::uint64_t>;
using Range = std::pair<Coordinate, unsigned>;
struct Counts {
  std::size_t reads = 0, writes = 0;
};
bool ValidIndex(const AddressIndex& index) {
  // All source subscripts are zero-extended 32-bit values. Using the
  // unspecified high half or a signed extension changes the address.
  return index.input == 1 && index.width == 32 && !index.sign &&
         index.coefficient && !index.Subtract();
}

bool Consume(std::size_t& remaining, Score& score) {
  const bool match = remaining != 0;
  if (match) --remaining;
  score.Observe(match);
  return match;
}

// Both the machine evidence and its rendered view are measured against
// the source. Neither can remove a missing access from the other's score.
bool ExpectedField(const Example& example, const Access& access) {
  // Several reads or writes to one interval alone do not justify a record.
  if (example.Combined()) return example.combined_members.size() > 1;
  if (example.mutation != FieldMutation::kNone)
    return std::ranges::any_of(example.accesses, [&](const auto& other) {
      return other.base == access.base && other.displacement != access.displacement;
    });
  if (example.join == AddressJoin::kLocal || example.category == "fields" || example.category == "nested")
    return true;
  if (!access.stride) return false;
  return example.nested || access.displacement != 0 ||
         std::ranges::any_of(example.accesses, [&](const Access& other) {
           return other.base == access.base && other.stride == access.stride &&
                  other.displacement != access.displacement;
         });
}

void AssessAccesses(Json& report, const Example& example, const Source& source,
                    const abcd::artifact::AddressInputs& addresses) {
  std::map<Range, Counts> fields;
  std::set<Coordinate> offsets;
  for (const auto& field : source.address_fields) {
    if (field.index.width && !ValidIndex(field.index)) continue;
    const Coordinate key{field.base, field.displacement, field.index.width ? field.index.Stride() : 0};
    offsets.insert(key);
    auto& sites = fields[{key, field.bits}];
    sites.reads += field.loads;
    sites.writes += field.stores;
  }
  std::map<Range, std::size_t> indexed, indices;
  std::map<std::pair<unsigned, std::uint64_t>, std::size_t> strides;
  for (const auto& access : source.indexed_accesses) {
    if (!ValidIndex(access.index)) continue;
    ++indices[{{access.base, access.displacement, 0}, access.element_bits}];
    ++strides[{access.base, access.index.Stride()}];
    ++indexed[{{access.base, access.displacement, access.index.Stride()}, access.element_bits}];
  }
  Score directions, field_offsets, field_accesses, array_indices, array_strides, array_accesses;
  std::set<Coordinate> seen;
  std::set<std::pair<unsigned, bool>> roles;
  auto details = Json::array();
  for (const auto& access : example.accesses) {
    const auto mask = access.write ? addresses.writes : addresses.reads;
    const bool direction = access.base < 32 && ((mask >> access.base) & 1u);
    // Address masks prove a role per slot, not the number of accesses.
    if (roles.emplace(access.base, access.write).second) directions.Observe(direction);
    const Coordinate key{access.base, access.displacement, access.stride};
    const Range range{key, access.bits};
    Json row{{"base", access.base}, {"bits", access.bits}, {"offset", access.displacement},
             {"stride", access.stride}, {"write", access.write}, {"address_use", direction}};
    if (access.stride) {
      row["index_match"] = Consume(indices[{{access.base, access.displacement, 0}, access.bits}],
                                   array_indices);
      row["stride_match"] = Consume(strides[{access.base, access.stride}], array_strides);
      row["indexed_match"] = Consume(indexed[range], array_accesses);
    }
    if (ExpectedField(example, access)) {
      if (seen.insert(key).second) field_offsets.Observe(offsets.contains(key));
      auto& sites = fields[range];
      auto& count = access.write ? sites.writes : sites.reads;
      const bool match = Consume(count, field_accesses);
      row["offset_match"] = offsets.contains(key);
      row["field_match"] = match;
    }
    details.push_back(std::move(row));
  }
  auto& metrics = report["metrics"];
  metrics["address_directions"] = directions.Report();
  metrics["field_offsets"] = field_offsets.Report();
  metrics["field_accesses"] = field_accesses.Report();
  metrics["array_indices"] = array_indices.Report();
  metrics["array_strides"] = array_strides.Report();
  metrics["indexed_accesses"] = array_accesses.Report();
  Score arguments;
  if (example.read_argument) {
    const auto& wanted = *example.read_argument;
    const auto& actual = source.address_arguments;
    bool match = false;
    if (actual.size() == 1) {
      const auto& arg = actual.front();
      match = arg.read && arg.write == wanted.write && arg.indexed == (wanted.callee_stride != 0) &&
              arg.base == wanted.base &&
              arg.argument == wanted.slot && arg.displacement == wanted.displacement &&
              (wanted.stride ? ValidIndex(arg.index) && arg.index.Stride() == wanted.stride
                             : !arg.index.width);
      report["argument"] = {{"slot", arg.argument}, {"base", arg.base}, {"offset", arg.displacement},
                            {"stride", arg.index.Stride()}, {"index_width", arg.index.width},
                            {"index_slot", arg.index.input}, {"sign_extend", arg.index.sign},
                            {"subtract", arg.index.Subtract()}, {"call_offset", arg.offset},
                            {"callee_indexed", arg.indexed}};
    }
    report["expected_argument"] = {{"slot", wanted.slot}, {"base", wanted.base},
                                   {"offset", wanted.displacement}, {"stride", wanted.stride},
                                   {"callee_indexed", wanted.callee_stride != 0}};
    arguments.Observe(match);
  }
  metrics["address_arguments"] = arguments.Report();
  report["accesses"] = std::move(details);
}

void AssessStatefulCalls(Json& report, const Example& example, const Source& source,
                         std::optional<CallTarget> target) {
  const auto& calls = source.stateful_calls;
  auto actual = Json::array();
  for (const auto& call : calls) {
    const auto& signature = call.signature;
    actual.push_back({{"offset", call.offset}, {"target", call.target},
                      {"inputs", signature.inputs}, {"wide_inputs", signature.wide_inputs},
                      {"result_register", signature.result_register}, {"result_bits", signature.result_bits},
                      {"references", call.references}, {"adapter_commits_result", call.adapter_commits_result},
                      {"tail", call.tail}});
  }
  report["actual_stateful_calls"] = std::move(actual);
  Score score;
  if (example.stateful_call) {
    const auto& wanted = *example.stateful_call;
    // Use the byte offset of the instruction, not the displacement of the
    // passed subobject. Address provenance has its own independent score.
    const auto& arguments = source.address_arguments;
    std::optional<std::size_t> offset;
    if (arguments.size() == 1 &&
        ((example.read_argument && arguments.front().argument == example.read_argument->slot) ||
         (example.element_forward && arguments.front().argument == example.element_forward->slot)))
      offset = arguments.front().offset;
    report["expected_stateful_call"] = {
        {"symbol", wanted.symbol}, {"offset", target ? Json(target->offset) : Json(nullptr)},
        {"target", target ? Json(target->index) : Json(nullptr)},
        {"inputs", wanted.inputs}, {"wide_inputs", wanted.wide_inputs},
        {"result_register", wanted.result_register}, {"result_bits", wanted.result_bits},
        {"references", wanted.references}, {"tail", target ? Json(target->tail) : Json(nullptr)},
        {"adapter_commits_result", target ? Json(target->adapter_commits_result) : Json(nullptr)}};
    bool match = false;
    if (target && offset && calls.size() == 1) {
      const auto& call = calls.front();
      const auto& signature = call.signature;
      match = call.offset == *offset && call.offset == target->offset && call.target == target->index &&
              signature.inputs == wanted.inputs && signature.wide_inputs == wanted.wide_inputs &&
              signature.result_register == wanted.result_register &&
              signature.result_bits == wanted.result_bits &&
              call.references == wanted.references && call.tail == target->tail &&
              call.adapter_commits_result == target->adapter_commits_result;
    }
    score.Observe(match);
  }
  report["metrics"]["stateful_calls"] = score.Report();
}

void CheckStatefulCallScoring() {
  using cli_fixture::Require;
  Example example{"", "", "", {Type::kPointer}, Type::kU64};
  example.read_argument = ReadArgument{0, 0, 8, 0, {{0, 64, true, false}}};
  Source source{};
  source.address_arguments.push_back({12, 0, 0, 8, {}, true, false, false});
  const abcd::artifact::StatefulCall valid{12, 7, {1, 1, 0, 64}, 0, false, false};
  source.stateful_calls.push_back(valid);
  std::optional<CallTarget> target = CallTarget{7, false, 12, false};
  auto check = [&](Score expected, const string& reason) {
    const auto report = Assess(example, source, target);
    Require(report.at("metrics").at("stateful_calls") == expected.Report(), reason);
    Require(report.at("actual_stateful_calls").size() == source.stateful_calls.size(),
            "incomplete stateful call evidence");
  };
  check({0, 0}, "unrequested call changed the denominator");
  example.stateful_call = ExpectedStatefulCall{"callee", 1, 1, 0, 64, 0};
  check({1, 1}, "missed direct stateful call");
  target.reset();
  check({0, 1}, "unresolved target credited");
  target = CallTarget{7, true, 12, false};
  check({0, 1}, "incorrect result commit credited");
  auto& call = source.stateful_calls.front();
  call.adapter_commits_result = true;
  check({1, 1}, "missed adapter commit");
  target->adapter_commits_result = false;

  auto reject = [&](auto change, const string& reason) {
    call = valid;
    change(call);
    check({0, 1}, reason);
  };
  reject([](auto& c) { c.offset = 8; }, "subobject displacement credited as call offset");
  reject([](auto& c) { ++c.target; }, "wrong target credited");
  reject([](auto& c) { c.signature.inputs |= 2; }, "extra argument credited");
  reject([](auto& c) { c.signature.wide_inputs = 0; }, "narrow pointer credited");
  reject([](auto& c) { c.signature.result_register = 1; }, "wrong return slot credited");
  reject([](auto& c) { c.signature.result_bits = 32; }, "wrong return width credited");
  reject([](auto& c) { c.references = 1; }, "unexpected reference credited");
  reject([](auto& c) { c.tail = true; }, "tail transfer credited as ordinary call");
  call = valid;
  source.stateful_calls.push_back(valid);
  check({0, 1}, "duplicate stateful call credited");
  source.stateful_calls.clear();
  check({0, 1}, "address argument alone credited as a call");
  source.stateful_calls.push_back(valid);
  source.address_arguments.front().argument = 1;
  check({0, 1}, "wrong address argument slot credited");
  source.address_arguments.clear();
  check({0, 1}, "unverified call offset credited");
  source.address_arguments.push_back({0, 0, 0, 8, {}, true, false, false});
  source.stateful_calls.front().offset = 0;
  source.stateful_calls.front().target = 0;
  target->index = 0;
  check({0, 1}, "call and address agreed on an incorrect machine offset");
  target->offset = 0;
  check({1, 1}, "zero call offset or target treated as absent");
}

Json DescribeMembers(const AddressMembers* members) {
  Json summary;
  if (members) {
    summary = Json::array();
    for (const auto& member : *members) {
      Json item{{"offset", member.displacement}, {"bits", member.bits},
                {"read", member.read}, {"write", member.write}};
      auto uses = member_uses::Describe(member.uses);
      if (!uses.empty()) item["uses"] = std::move(uses);
      summary.push_back(std::move(item));
    }
  }
  return summary;
}

Json DescribeLayout(unsigned base, std::int64_t displacement, const AddressIndex& index,
                    const AddressMembers* members, bool through_call, bool combined) {
  return {{"base", base}, {"offset", displacement}, {"index_slot", index.input},
          {"index_width", index.width}, {"sign_extend", index.sign}, {"subtract", index.Subtract()},
          {"stride", index.Stride()}, {"through_call", through_call}, {"combined", combined},
          {"members", DescribeMembers(members)}};
}

bool MatchesElementLayout(const Source& source, unsigned base, std::uint64_t stride,
                          const AddressMembers& members, unsigned anchor = 0) {
  const auto& layouts = source.element_layouts;
  return layouts.size() == 1 && layouts.front().base == base && layouts.front().stride == stride &&
         layouts.front().displacement == anchor && (!layouts.front().prefix || layouts.front().prefix->empty()) &&
         layouts.front().members && *layouts.front().members == members;
}

void AssessElementLayouts(Json& report, const ReadPair* pair, const Source& source,
                          const ElementForward* forward = nullptr, unsigned anchor = 0) {
  const bool local = pair && pair->IndependentElements();
  const bool expected = local || forward;
  const auto& layouts = source.element_layouts;
  bool match = false;
  if (local) {
    const auto& [left, right] = pair->calls;
    cli_fixture::Require(pair->Conflict() && left.base == right.base && left.stride &&
                         left.stride == right.stride && left.index_slot != right.index_slot &&
                         !left.callee_stride && !right.callee_stride, "invalid independent element expectation");
    report["expected_element_layout"] = {{"base", left.base}, {"stride", left.stride},
                                         {"members", DescribeMembers(&pair->element_members)}};
    match = MatchesElementLayout(source, left.base, left.stride, pair->element_members, anchor);
    report["local_element_view"] = {{"uses_local_address_array", source.uses_local_address_array},
                                    {"address_arrays", source.address_arrays}};
  } else if (forward) {
    report["expected_element_layout"] = {{"base", forward->base}, {"stride", forward->stride},
                                         {"members", DescribeMembers(&forward->members)}};
    match = MatchesElementLayout(source, forward->base, forward->stride, forward->members, anchor);
  }
  if (expected) report["expected_element_layout"]["displacement"] = anchor;
  if (expected || !layouts.empty()) {
    auto& actual = report["actual_element_layouts"];
    actual = Json::array();
    for (const auto& layout : layouts)
      actual.push_back({{"base", layout.base}, {"stride", layout.stride},
                        {"displacement", layout.displacement}, {"prefix", DescribeMembers(layout.prefix.get())},
                        {"forward_word_indices", layout.forward_word_indices},
                        {"members", DescribeMembers(layout.members.get())}});
  }
  auto& metrics = report["metrics"];
  metrics["element_layouts"] = Score{match, expected}.Report();
  metrics["published_element_layouts"] = Score{match, layouts.size()}.Report();
  metrics["local_element_views"] = Score{
      local && source.uses_local_address_array && !source.address_arrays, local}.Report();
}

string_view NextToken(string_view& text);

void AssessElementForward(Json& report, const ElementForward& forward, const Source& source,
                          std::optional<CallTarget> target, const std::vector<string_view>& calls,
                          ElementProjection projection) {
  // An indexed role on the callee is independent of the affine term on
  // this hop. A static prefix moves the base without selecting an element.
  const auto& arguments = source.address_arguments;
  const bool argument = target && arguments.size() == 1 && arguments.front() ==
      abcd::artifact::AddressArgument{target->offset, forward.slot, forward.base, projection.hop,
                                      {}, true, false, true};
  const auto bit = std::uint32_t{1} << forward.base;
  const auto identity = projection.hop ? 0u : bit;
  const auto roles = source.forwarded_addresses;
  const bool indexed = roles.reads == identity && !roles.writes && roles.indexed == identity &&
                       source.stateful_roles.addresses == bit;
  const auto& body = report.at("lexical").at("body");
  const bool array_origin = projection.hop && projection.hop == projection.anchor;
  const bool translated = projection.hop && projection.anchor >= projection.hop;
  const bool no_position = source.parameter_layouts.empty() && source.address_steps.empty() &&
      !source.addresses.Registers() && !source.addresses.indexed && source.address_fields.empty() &&
      source.indexed_accesses.empty() && !source.stateful_roles.indices &&
      !source.address_arrays && source.uses_local_address_array == translated &&
      body.at("address_views") == (translated ? 1 : 0) &&
      body.at("field_references") == 0 && body.at("array_subscripts") == 0;
  auto& evidence = report["element_forward"];
  evidence = {{"slot", forward.slot}, {"base", forward.base}, {"calls", calls},
              {"reads", roles.reads}, {"writes", roles.writes}, {"indexed", roles.indexed},
              {"address_slots", source.stateful_roles.addresses}, {"index_slots", source.stateful_roles.indices},
              {"parameter_layouts", source.parameter_layouts.size()}, {"steps", source.address_steps.size()},
              {"local_addresses", source.addresses.Registers()}, {"arrays", source.address_arrays},
              {"local_array", source.uses_local_address_array}, {"arguments", Json::array()}};
  for (const auto& arg : arguments)
    evidence["arguments"].push_back({{"offset", arg.offset}, {"slot", arg.argument}, {"base", arg.base},
        {"displacement", arg.displacement}, {"index_width", arg.index.width}, {"index_slot", arg.index.input},
        {"coefficient", arg.index.coefficient}, {"sign", arg.index.sign}, {"indexed", arg.indexed},
        {"read", arg.read}, {"write", arg.write}});
  auto& metrics = report["metrics"];
  metrics["address_arguments"] = Score{argument, 1}.Report();
  metrics["published_address_arguments"] = Score{argument, arguments.size()}.Report();
  metrics["forwarded_indexed_roles"] = Score{indexed, 1}.Report();
  // Both independent source indices are u32, including swapped wrappers.
  // A pointer role or a guessed local array cannot satisfy this check.
  constexpr unsigned expected_indices = (1u << 1) | (1u << 2);
  const bool index_inputs = source.element_layouts.size() == 1 &&
      source.element_layouts.front().base == forward.base &&
      source.element_layouts.front().index_uses.word == expected_indices &&
      !source.element_layouts.front().index_uses.wide &&
      source.stateful_roles.forwarded_indices == expected_indices;
  evidence["forwarded_index_slots"] = source.stateful_roles.forwarded_indices;
  metrics["forwarded_index_inputs"] = Score{index_inputs, 1}.Report();
  metrics["no_invented_positions"] = Score{no_position, 1}.Report();
  const bool downstream = target && target->callee && projection.anchor >= projection.hop &&
      MatchesElementLayout(*target->callee, forward.slot, forward.stride, forward.members,
                           projection.anchor - projection.hop);
  metrics["callee_element_layouts"] = Score{downstream, 1}.Report();
  const auto matches_children = [&](const Source& owner) {
    if (owner.element_layouts.size() != 1) return false;
    const auto& children = owner.element_layouts.front().subobjects;
    return children ? *children == forward.children : forward.children.empty();
  };
  const bool inherited = downstream && matches_children(*target->callee) &&
      MatchesElementLayout(source, forward.base, forward.stride, forward.members, projection.anchor) &&
      matches_children(source) && source.subobjects.empty() && source.subobject_instances.empty();
  evidence["expected_children"] = forward.children.size();
  metrics["forwarded_element_structure"] = Score{inherited, 1}.Report();
  const string helper = target ? "effect_" + std::to_string(target->index) : string{};
  const bool invoked = target && calls.size() == 1 && calls.front() == helper;
  metrics["element_call_rendering"] = Score{invoked, 1}.Report();
  if (projection.hop) {
    const ReadArgument wanted{forward.slot, forward.base, projection.hop, 0};
    ReadPairExpression use(wanted);
    if (invoked && target->callee && !target->callee->stateful_references) {
      std::vector<string_view> tokens;
      string_view text = source.text;
      while (!text.empty()) tokens.push_back(NextToken(text));
      use.Inspect(tokens, helper, false, source.frame_slots, 2, forward.stride,
                  translated ? projection.anchor - projection.hop : 0);
    } else {
      use.failure = "no_value_call";
    }
    evidence["member"] = {{"hop", projection.hop}, {"anchor", projection.anchor},
                          {"definition", use.member}, {"actual", use.argument},
                          {"reload", use.consumes_reload}, {"failure", use.failure}};
    const bool consumed = argument && downstream && use.Matched() && use.named_member;
    metrics["projected_member_arguments"] = Score{consumed, 1}.Report();
    metrics[array_origin ? "typed_array_origins" : "typed_array_containers"] =
        Score{translated && consumed && use.array_base && no_position, 1}.Report();
  }
}

void AssessLayouts(Json& report, const Example& example, const Source& source) {
  const auto& layouts = source.parameter_layouts;
  auto actual = Json::array();
  for (const auto& layout : layouts)
    actual.push_back(DescribeLayout(layout.base, layout.displacement, layout.index,
                                    layout.members.get(), layout.through_call, layout.combined));
  report["actual_parameter_layouts"] = std::move(actual);
  Score score;
  if (example.join == AddressJoin::kLocal ||
      (!example.read_argument && !example.read_pair &&
       (example.mutation != FieldMutation::kNone || example.MemberProbe()))) {
    AddressMembers expected;
    if (example.join == AddressJoin::kLocal) {
      for (const auto& access : example.accesses)
        expected.push_back({access.displacement, access.bits, !access.write, access.write});
    } else {
      expected = member_uses::Local(example);
    }
    const auto base = example.accesses.front().base;
    report["expected_parameter_layout"] = DescribeLayout(base, 0, {}, &expected, false, false);
    score.Observe(layouts.size() == 1 && layouts.front().base == base &&
                  layouts.front().displacement == 0 && layouts.front().index == AddressIndex{} &&
                  !layouts.front().through_call && !layouts.front().combined &&
                  layouts.front().members && *layouts.front().members == expected);
  } else if (example.read_argument) {
    const auto& wanted = *example.read_argument;
    const auto stride = wanted.stride ? wanted.stride : wanted.callee_stride;
    const auto index = stride ? AddressIndex{1, 32, false, stride} : AddressIndex{};
    const auto anchor = example.Combined() ? 0 : wanted.displacement + wanted.callee_displacement;
    const auto& members = example.Combined() ? example.combined_members : wanted.members;
    report["expected_parameter_layout"] =
        DescribeLayout(wanted.base, anchor, index, &members, true, example.Combined());
    // Keep the argument origin separate from its members. Equal absolute
    // addresses alone cannot prove which subobject crossed the call.
    bool match = false;
    if (layouts.size() == 1) {
      const auto& layout = layouts.front();
      match = layout.through_call && layout.combined == example.Combined() && layout.base == wanted.base &&
              layout.displacement == anchor && layout.index == index &&
              layout.members && !members.empty() && *layout.members == members;
    }
    score.Observe(match);
  }
  report["metrics"]["parameter_layouts"] = score.Report();
  Score published;
  for (const auto& layout : layouts)
    if (layout.combined) published.Observe(example.Combined() && score.matched);
  report["metrics"]["published_combined_layouts"] = published.Report();
  if (example.Combined()) report["metrics"]["combined_layouts"] = score.Report();
}

void CheckLayoutScoring() {
  using cli_fixture::Require;
  Example example{"", "", "", {Type::kPointer, Type::kU32}, Type::kU64};
  Source source{};
  const AddressIndex index{1, 32, false, 16};
  const auto member = std::make_shared<const AddressMembers>(AddressMembers{{0, 64, true, false}});
  source.parameter_layouts.push_back({0, 8, index, member, true});
  auto check = [&](Score expected, const string& reason) {
    const auto report = Assess(example, source);
    Require(report.at("metrics").at("parameter_layouts") == expected.Report(), reason);
    if (expected.matched)
      Require(report.at("expected_parameter_layout") == report.at("actual_parameter_layouts").at(0),
              "inconsistent parameter layout summaries");
  };
  check({0, 0}, "unrequested layout changed the denominator");
  example.read_argument = ReadArgument{0, 0, 8, 16, {{0, 64, true, false}}};
  check({1, 1}, "missed indexed subobject");
  auto& layout = source.parameter_layouts.front();
  layout.combined = true;
  check({0, 1}, "pure forwarding credited as a combined layout");
  layout.combined = false;
  layout.through_call = false;
  check({0, 1}, "local access credited as forwarding");
  layout.through_call = true;
  layout.base = 1;
  check({0, 1}, "wrong entry base credited");
  layout.base = 0;
  layout.index.sign = true;
  check({0, 1}, "signed subscript credited");
  layout.index = {1, 64, false, 16};
  check({0, 1}, "wide subscript credited");
  layout.index = {2, 32, false, 16};
  check({0, 1}, "wrong index register credited");
  layout.index = {1, 32, false, 32};
  check({0, 1}, "wrong layout stride credited");
  layout.index = {1, 32, false, 0ull - 16};
  check({0, 1}, "negative layout stride credited");
  layout.index = index;
  layout.displacement = 0;
  check({0, 1}, "wrong anchor credited");
  auto replace = [&](AddressMembers members) {
    layout.members = std::make_shared<const AddressMembers>(std::move(members));
  };
  replace({{8, 64, true, false}});
  check({0, 1}, "member offset substituted for anchor");
  layout.displacement = 8;
  replace({{0, 32, true, false}});
  check({0, 1}, "wrong member width credited");
  replace({{0, 64, true, true}});
  check({0, 1}, "unexpected member write credited");
  replace({{0, 64, true, false}, {8, 32, true, false}});
  check({0, 1}, "extra member credited");
  layout.members.reset();
  check({0, 1}, "absent members credited");

  example.read_argument = ReadArgument{0, 0, 0, 16, {{0, 32, true, false}, {8, 64, true, false}}};
  layout.displacement = 0;
  replace({{0, 32, true, false}});
  check({0, 1}, "incomplete member list credited");
  replace({{4, 32, true, false}, {8, 64, true, false}});
  check({0, 1}, "wrong member displacement credited");
  replace({{0, 32, true, false}, {8, 64, true, false}});
  check({1, 1}, "missed forwarded element");
  example.read_argument->stride = 0;
  example.read_argument->displacement = 8;
  layout.displacement = 8;
  layout.index = {};
  check({1, 1}, "missed static subobject");
  source.parameter_layouts.push_back({1, 0, {}, member, false});
  check({0, 1}, "extra parameter layout credited");
  source.parameter_layouts.clear();
  source.address_arguments.push_back({12, 0, 0, 8, {}, true, false, false});
  check({0, 1}, "argument origin alone credited as a layout");
}

// The backend emits one function body, followed by an adapter only for
// projected interfaces. Count declarations inside braces, never parameters.
struct LexicalCounts {
  std::size_t jumps = 0, registers = 0, register_writes = 0, aliases = 0, declarations = 0;
  std::size_t views = 0, fields = 0, subscripts = 0;
  std::size_t adapters = 0, effects = 0;
  Json Report() const {
    return {{"goto", jumps}, {"state_registers", registers},
            {"state_register_reads", registers - register_writes},
            {"state_register_writes", register_writes}, {"state_aliases", aliases},
            {"local_declarations", declarations}, {"address_views", views},
            {"field_references", fields}, {"array_subscripts", subscripts},
            {"adapter_calls", adapters}, {"effect_calls", effects}};
  }
};

bool Identifier(char c) {
  return c == '_' || std::isalnum(static_cast<unsigned char>(c));
}

string_view NextToken(string_view& text) {
  while (!text.empty()) {
    if (std::isspace(static_cast<unsigned char>(text.front()))) {
      text.remove_prefix(1);
    } else if (text.starts_with("//")) {
      text.remove_prefix(std::min(text.size(), text.find('\n')));
    } else if (text.starts_with("/*")) {
      const auto end = text.find("*/", 2);
      text.remove_prefix(end == text.npos ? text.size() : end + 2);
    } else if (text.front() == '"' || text.front() == '\'') {
      const char quote = text.front();
      text.remove_prefix(1);
      while (!text.empty()) {
        const char c = text.front();
        text.remove_prefix(1);
        if (c == quote) break;
        if (c == '\\' && !text.empty()) text.remove_prefix(1);
      }
      return "literal";
    } else {
      std::size_t length = 1;
      if (Identifier(text.front()))
        while (length < text.size() && Identifier(text[length])) ++length;
      const auto token = text.substr(0, length);
      text.remove_prefix(length);
      return token;
    }
  }
  return {};
}

// Repeated operations on one field need only one declaration.
struct GuestMember {
  unsigned bits = 0, stride = 0;
  std::size_t loads = 0, stores = 0;
};
using GuestRecords = std::map<unsigned, std::map<std::int64_t, GuestMember>>;

GuestRecords ExpectedRecords(const Example& example) {
  GuestRecords records;
  for (const auto& access : example.accesses) {
    if (!ExpectedField(example, access)) continue;
    auto& field = records[access.base][access.displacement];
    field.bits = access.bits;
    field.stride = access.stride;
    if (access.write) ++field.stores;
    else ++field.loads;
  }
  return records;
}

struct GuestView {
  std::vector<string> types, origins;
  std::size_t start = 0, end = 0;
  bool nested = false, indexed = false, shared = false;
};

// Both arrays and shared flat records have a named type. Check the
// declaration and each instance's binding independently.
GuestView ParseNamedView(AddressExpression::Tokens tokens, std::size_t name, const ChildView& child,
                         bool shared) {
  if (shared && (name < 2 || tokens[name - 2] != "const")) return {};
  const string type = shared ? string(tokens[name - 1])
      : "InputElement" + string(tokens[name].substr(string_view("record").size()));
  const std::array<string_view, 6> opening{"struct", type, "{", "u64", "address", ";"};
  const auto before = tokens.first(name);
  const auto found = std::ranges::search(before, opening);
  if (found.empty()) return {};
  auto at = static_cast<std::size_t>(found.end() - before.begin());
  const auto begin = at - opening.size();
  unsigned depth = 1;
  while (at < name && depth) {
    if (tokens[at] == "{") ++depth;
    if (tokens[at] == "}") --depth;
    ++at;
  }
  if (depth || at == name || tokens[at] != ";") return {};
  GuestView view;
  view.indexed = !shared;
  view.shared = shared;
  view.start = shared ? name - 2 : at + 1;
  view.end = name + 1;
  while (view.end < tokens.size() && tokens[view.end] != ";") ++view.end;
  if (view.end == tokens.size()) return {};
  ++view.end;
  if (!shared && !child.indexed_type.empty() &&
      AddressExpression::Join(tokens.subspan(begin, at - begin)) == child.indexed_type) {
    view.nested = true;
    return view;
  }
  // A flat record may still be valid when a reloaded argument prevents
  // rendering a child. Keep width and origin diagnostics independent.
  auto pos = begin + opening.size();
  while (pos < at - 1) {
    const auto field = pos;
    while (pos < at - 1 && tokens[pos] != "{") ++pos;
    if (pos == at - 1) return {};
    view.types.push_back(AddressExpression::Join(tokens.subspan(field, pos - field)));
    const auto origin = ++pos;
    while (pos < at - 1 && tokens[pos] != "}") ++pos;
    if (pos + 1 >= at - 1 || tokens[pos + 1] != ";") return {};
    view.origins.push_back(AddressExpression::Join(tokens.subspan(origin, pos - origin)));
    pos += 2;
  }
  return view;
}

// Parse only the emitted aggregate grammar. Nested initializer braces
// keep each guest address separate from the field's scalar width.
GuestView ParseGuestView(AddressExpression::Tokens tokens, std::size_t name, const ChildView& child) {
  GuestView view;
  if (name < 4 || tokens[name - 1] != "}") return {};
  auto first = name - 1;
  unsigned depth = 1;
  while (first && depth) {
    --first;
    if (tokens[first] == "}") ++depth;
    if (tokens[first] == "{") --depth;
  }
  if (first < 2 || tokens[first - 1] != "struct" || tokens[first - 2] != "const") return {};
  view.start = first - 2;
  if (!child.declaration.empty()) {
    auto end = name + 1;
    while (end < tokens.size() && tokens[end] != ";") ++end;
    if (end < tokens.size() &&
        AddressExpression::Join(tokens.subspan(view.start, end - view.start)) == child.declaration) {
      view.nested = true;
      view.end = end + 1;
      return view;
    }
  }
  auto begin = first + 1;
  for (auto i = begin; i < name - 1; ++i) {
    if (tokens[i] != ";") continue;
    view.types.push_back(AddressExpression::Join(tokens.subspan(begin, i - begin)));
    begin = i + 1;
  }
  if (begin != name - 1 || view.types.empty()) return {};
  auto at = name + 2;
  for (std::size_t i = 0; i < view.types.size(); ++i) {
    if (i && (at >= tokens.size() || tokens[at++] != ",")) return {};
    if (at >= tokens.size() || tokens[at++] != "{") return {};
    begin = at;
    while (at < tokens.size() && tokens[at] != "}") ++at;
    if (at == tokens.size()) return {};
    view.origins.push_back(AddressExpression::Join(tokens.subspan(begin, at - begin)));
    ++at;
  }
  if (at + 1 >= tokens.size() || tokens[at] != "}" || tokens[at + 1] != ";") return {};
  view.end = at + 2;
  return view;
}

bool GuestStore(AddressExpression::Tokens tokens) {
  if (tokens.size() < 6 || tokens[0] != "store_le" || tokens[1] != "(" ||
      tokens[2] != "s" || tokens[3] != ",") return false;
  unsigned depth = 0;
  for (std::size_t i = 4; i < tokens.size(); ++i) {
    if (tokens[i] == ";" || (!depth && tokens[i] == ",")) return false;
    if (tokens[i] == "(") ++depth;
    if (tokens[i] == ")") {
      if (!depth) return i > 4;
      --depth;
    }
  }
  return false;
}

struct ChildDeclarations {
  std::size_t published = 0;
  std::set<string> verified;
  instances::Syntax syntax;
};

// Entry records are scored against Example::accesses. A pointer used only
// as a call argument owns a separate declaration, even with the same fields.
std::size_t ArgumentFields(const Source& source, AddressExpression::Tokens tokens) {
  for (const auto& layout : source.call_pointee_layouts) {
    if (layout.definitions.empty() || layout.arguments.empty() || !layout.members ||
        layout.members->size() < 2) continue;
    const auto type = "CallRecord" + std::to_string(layout.definitions.front() / 4 + 1);
    if (tokens[1] != type) continue;
    std::set<std::size_t> definitions;
    for (auto index : layout.arguments) {
      if (index >= source.local_address_uses.size()) return 0;
      const auto& use = source.local_address_uses[index];
      const auto* parameter = std::get_if<abcd::artifact::ParameterLayout>(&use.layout);
      if (!parameter || !parameter->members || parameter->index != AddressIndex{} ||
          use.index_offset || use.index != AddressIndex{}) return 0;
      definitions.insert(use.definition);
    }
    if (!std::ranges::equal(definitions, layout.definitions)) return 0;
    for (const auto& access : source.local_dereferences)
      if (definitions.contains(access.definition)) return 0;

    string declaration = "struct " + type + " { u64 address;";
    for (const auto& member : *layout.members) {
      const auto offset = std::to_string(member.displacement);
      declaration += "abcd::native::GuestField<" + std::to_string(member.bits) + "> field_" +
                     offset + "{address" + (member.displacement ? "+" + offset + "ull" : "") + "};";
    }
    declaration += "};";
    string_view rest(declaration);
    while (!rest.empty()) {
      if (tokens.empty() || tokens.front() != NextToken(rest)) return 0;
      tokens = tokens.subspan(1);
    }
    for (auto pc : definitions) {
      const auto id = std::to_string(pc / 4 + 1);
      const string name = "pointee" + id, address = "loaded_address" + id;
      const std::array<string_view, 7> binding{"const", type, name, "{", address, "}", ";"};
      const auto found = std::ranges::search(tokens, binding);
      if (found.empty()) return 0;
      const std::array<string_view, 4> argument{",", name, ".", "address"};
      if (std::ranges::search(found.end(), tokens.end(), argument.begin(), argument.end()).empty())
        return 0;
    }
    return layout.members->size();
  }
  return 0;
}

bool MatchesTokens(AddressExpression::Tokens input, string_view expected) {
  while (!expected.empty()) {
    if (input.empty() || input.front() != NextToken(expected)) return false;
    input = input.subspan(1);
  }
  return true;
}

// A callee read can complete a member's direction mask, but cannot supply
// the missing local read of a write-only parameter (or vice versa).
bool ExpectedScalarField(std::span<const Access> accesses) {
  if (accesses.empty() || accesses.front().displacement < 0) return false;
  const auto& first = accesses.front();
  bool read = false, write = false;
  for (const auto& access : accesses) {
    if (access.base != first.base || access.bits != first.bits || access.stride ||
        access.displacement != first.displacement) return false;
    if (access.write) write = true;
    else read = true;
  }
  return read && write;
}

bool ScalarFieldAccess(AddressExpression::Tokens tokens, std::span<const Access> accesses,
                       const Source& source) {
  const auto& first = accesses.front();
  if (first.base >= 32 || source.scalar_fields != (1u << first.base) ||
      !source.address_fields.empty() || !source.field_updates.empty() ||
      !source.field_extensions.empty()) return false;
  const auto slot = 1u << first.base;
  if (!(source.addresses.reads & source.addresses.writes & slot) ||
      ((source.addresses.indexed | source.address_arrays) & slot)) return false;
  const auto& layouts = source.parameter_layouts;
  if (std::ranges::count(layouts, first.base, &abcd::artifact::ParameterLayout::base) != 1) return false;
  const auto layout = std::ranges::find(layouts, first.base, &abcd::artifact::ParameterLayout::base);
  if (layout->index.width || layout->displacement ||
      !layout->members || layout->members->size() != 1) return false;
  const auto& member = layout->members->front();
  if (member.bits != first.bits || member.displacement != first.displacement ||
      !member.read || !member.write) return false;

  const auto id = std::to_string(first.base);
  const auto name = "field" + id;
  const auto base = "address" + id;
  const auto delta = first.displacement ? " + " + std::to_string(first.displacement) + "ull" : "";
  const auto declaration = "const abcd::native::GuestField<" + std::to_string(first.bits) +
                           "> " + name + "{" + base + delta + "};";
  // The checked adapter wraps its actual body in a local execute lambda.
  const auto checked = std::ranges::find_if(tokens, [](string_view token) {
    return token.starts_with("checked_function_");
  });
  if (checked != tokens.end()) {
    constexpr std::array<string_view, 7> lambda{"const", "auto", "execute", "=", "[", "]", "("};
    const auto body = std::ranges::search(checked, tokens.end(), lambda.begin(), lambda.end());
    if (body.empty()) return false;
    tokens = tokens.subspan(static_cast<std::size_t>(body.end() - tokens.begin()));
  }
  bool pointer = false, declared = false;
  unsigned depth = 0;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto token = tokens[i];
    if (token == "{") ++depth;
    if (token == "}" && depth && --depth == 0) break;
    if (i && token == base && tokens[i - 1] == "u64")
      pointer = !depth || MatchesTokens(tokens.subspan(i), base + " = s.x" + id + ";");
    if (depth == 1 && token == "const" && MatchesTokens(tokens.subspan(i), declaration)) {
      if (!pointer || declared) return false;
      declared = true;
    }
    if (token != name || (i && tokens[i - 1] == ">")) continue;
    if (!declared || accesses.empty() || !depth || i + 1 >= tokens.size() || tokens[i + 1] != ".")
      return false;
    const auto& access = accesses.front();
    const auto call = tokens.subspan(i + 2);
    const string load = access.signed_result
        ? "load_signed_le<" + std::to_string(access.signed_result) + ">(s)" : "load_le(s)";
    if (access.write ? !GuestStore(call) : !MatchesTokens(call, load)) return false;
    accesses = accesses.subspan(1);
  }
  return declared && accesses.empty();
}

// A scalar subscript is not a record field. Verify its entry coordinates
// and its actual transfer before attributing the shared header to this view.
bool GuestArrayAccess(AddressExpression::Tokens tokens, const Access& access, const Source& source) {
  if (access.base >= 32 || source.scalar_arrays != (1u << access.base) ||
      source.address_arrays != source.scalar_arrays || source.indexed_accesses.size() != 1 ||
      !source.address_fields.empty()) return false;
  const auto& site = source.indexed_accesses.front();
  if (site.base != access.base || site.displacement || site.element_bits != access.bits ||
      !ValidIndex(site.index) || site.index.Stride() != access.stride) return false;
  const auto slot = std::to_string(access.base);
  const auto name = "array" + slot;
  const auto base = "address" + slot;
  const auto declaration = "const abcd::native::GuestArray<" + std::to_string(access.bits) +
                           "> " + name + "{" + base + "};";
  const string method = access.signed_result
      ? "load_signed_le<" + std::to_string(access.signed_result) + ">(s)" : "load_le(s)";
  unsigned depth = 0;
  bool declared = false, used = false, narrow = false, pointer = false, index_input = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto token = tokens[i];
    if (token == "{") ++depth;
    if (token == "}" && depth && --depth == 0) break;  // Never credit the adapter.
    if (i && token == "index1" && !depth) {
      narrow = tokens[i - 1] == "u32";
      index_input = narrow || tokens[i - 1] == "u64";
    }
    if (depth == 1 && token == "const" && MatchesTokens(tokens.subspan(i), "const u64 index1 = s.x1;"))
      index_input = true;
    if (i && token == base && tokens[i - 1] == "u64")
      pointer = !depth || MatchesTokens(tokens.subspan(i), base + " = s.x" + slot + ";");
    if (depth == 1 && token == "const" && MatchesTokens(tokens.subspan(i), declaration)) {
      if (!pointer || declared) return false;
      declared = true;
    }
    if (token != name || (i && tokens[i - 1] == ">")) continue;
    if (!declared || used || !index_input || depth != 1 || i + 1 >= tokens.size() || tokens[i + 1] != "[")
      return false;
    auto end = i + 2;
    while (end < tokens.size() && tokens[end] != "]") ++end;
    if (end + 2 >= tokens.size() || tokens[end + 1] != ".") return false;
    const auto index = AddressExpression::Join(tokens.subspan(i + 2, end - i - 2));
    if (index != "u64(u32(index1))" && !(narrow && index == "index1")) return false;
    const auto call = tokens.subspan(end + 2);
    if (access.write ? !GuestStore(call) : !MatchesTokens(call, method)) return false;
    used = true;
    i = end;
  }
  return used;
}

ChildDeclarations InspectGuestFields(Json& row, const Example& example, string_view source,
                                     const subobjects::Forest& forest = {}, const Source* facts = nullptr,
                                     std::span<const Access> stable = {}) {
  const auto expected = ExpectedRecords(example);
  ChildDeclarations declarations_seen;
  std::map<string, ChildView> children;
  for (const auto& [base, members] : expected)
    children.emplace("record" + std::to_string(base), subobjects::ExpectedView(example, forest, base));
  constexpr string_view header = "#include \"abcd/native/guest_field.h\"";
  constexpr string_view array_header = "#include \"abcd/native/address_array.h\"";
  // Each translation must supply its own include, even when compilation
  // in a batch would inherit it from an earlier definition.
  std::vector<string_view> words;
  std::size_t includes = 0, array_includes = 0, types = 0;
  auto text = source;
  while (!text.empty()) {
    const auto token = NextToken(text);
    if (token.empty()) break;
    if (token == "#" && text.starts_with(header.substr(1))) ++includes;
    if (token == "#" && text.starts_with(array_header.substr(1))) ++array_includes;
    if (token == "#" && text.starts_with(instances::Syntax::header.substr(1))) ++declarations_seen.syntax.headers;
    if (token == "GuestSubobject") ++declarations_seen.syntax.declarations;
    if (token == "ElementField") ++declarations_seen.syntax.element_fields;
    if (token == "FieldBase") ++declarations_seen.syntax.field_bases;
    types += token == "GuestField";
    words.push_back(token);
  }
  declarations_seen.syntax.CheckPrefix(source, array_includes, includes);
  const AddressExpression::Tokens tokens = words;
  auto prefix = source;
  const bool array_first = prefix.starts_with(array_header);
  if (array_first) prefix.remove_prefix(array_header.size());
  prefix.remove_prefix(std::min(prefix.size(), prefix.find_first_not_of(" \r\n\t")));
  const bool indexed = std::ranges::any_of(example.accesses, &Access::stride);
  const bool header_ok = !expected.empty() && includes == 1 && prefix.starts_with(header) &&
                         array_includes == std::size_t(array_first) && (!indexed || array_first);
  std::map<string, GuestView> views;
  std::map<string, Counts> methods;
  std::map<string, string> signed_loads;
  for (const auto& access : example.accesses)
    if (access.signed_result)
      signed_loads.emplace("record" + std::to_string(access.base) + ".field_" +
          std::to_string(access.displacement), "load_signed_le<" + std::to_string(access.signed_result) + ">");
  std::set<string_view> arguments, instantiated_records;
  std::size_t records = 0, accesses = 0, standalone = 0;
  unsigned depth = 0;
  bool adapter = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i] == "{") ++depth;
    if (tokens[i] == "}" && depth && --depth == 0) adapter = true;
    if (facts && !adapter && depth == 1 && tokens[i] == "struct" && i + 1 < tokens.size() &&
        AddressExpression::Numbered(tokens[i + 1], "CallRecord")) {
      const auto count = ArgumentFields(*facts, tokens.subspan(i));
      if (count && arguments.insert(tokens[i + 1]).second) types -= count;
    }
    if (!adapter && depth && !forest.empty()) {
      const auto token = tokens[i];
      auto& order = declarations_seen.syntax.operations;
      if (i && tokens[i - 1] == "." && (token.starts_with("load_") || token.starts_with("store_")))
        order.emplace_back(token);
      if (i + 1 < tokens.size() && tokens[i + 1] == "{" && AddressExpression::Numbered(token, "child"))
        order.emplace_back(token);
      if (i + 2 < tokens.size() && tokens[i + 1] == "(" && tokens[i + 2] == "s" &&
          (token.starts_with("read_") || token.starts_with("effect_") || token.starts_with("function_")))
        order.emplace_back("call");
    }
    if (i && i + 1 < tokens.size() && tokens[i - 1] == "}" && tokens[i].starts_with("child_") &&
        (tokens[i + 1] == ";" || tokens[i + 1] == "{")) ++declarations_seen.published;
    if (i && i + 1 < tokens.size() && tokens[i - 1] == ">" && tokens[i + 1] == "{" &&
        tokens[i].starts_with("field") && tokens[i].size() > 5 &&
        tokens[i].find_first_not_of("0123456789", 5) == string_view::npos) ++standalone;
    if (i + 1 >= tokens.size() || !tokens[i].starts_with("record")) continue;
    const string name(tokens[i]);
    const bool selected = i && tokens[i - 1] == "auto" && tokens[i + 1] == "=";
    if (tokens[i + 1] == "{" || selected) {
      ++records;
      if (depth == 1 && !adapter) {
        // ABI slots start at zero, unlike one-based instruction names.
        const bool shared = i && (tokens[i - 1] == "InputRecord0" ||
                                  AddressExpression::Numbered(tokens[i - 1], "InputRecord"));
        auto view = selected || shared ? ParseNamedView(tokens, i, children[name], shared)
                                       : ParseGuestView(tokens, i, children[name]);
        // The token scan counted the declaration once. Each additional
        // instance publishes another set of field coordinates.
        if (view.shared && !instantiated_records.insert(tokens[i - 1]).second)
          types += view.types.size();
        if (!views.emplace(name, std::move(view)).second) views[name] = {};
      }
      continue;
    }
    auto at = i + 1;
    while (at + 1 < tokens.size() && tokens[at] == "." && tokens[at + 1].starts_with("child_")) at += 2;
    if (at + 3 >= tokens.size() || tokens[at] != "." || !tokens[at + 1].starts_with("field_") ||
        tokens[at + 2] != "." || tokens[at + 3] == "address") continue;
    ++accesses;
    const auto found = views.find(name);
    if (adapter || !depth || found == views.end() || !found->second.end || i < found->second.end) continue;
    const auto path = AddressExpression::Join(tokens.subspan(i, at + 2 - i));
    auto& count = methods[path];
    const auto call = tokens.subspan(at + 3);
    const auto width = call[0] == "load_signed_le" ? 4u : 1u;
    if (call.size() < width) continue;
    const auto method = AddressExpression::Join(call.first(width));
    const auto args = call.subspan(width);
    if (args.size() >= 3 && args[0] == "(" && args[1] == "s" && args[2] == ")" &&
        (signed_loads.contains(path) ? method == signed_loads.at(path) : method == "load_le"))
      ++count.reads;
    else if (GuestStore(call))
      ++count.writes;
    else
      continue;
    if (example.mutation != FieldMutation::kNone) row["field_operations"].push_back(path + "." + method);
  }
  Score declarations, widths, bases, loads, stores, fields;
  for (const auto& [base, members] : expected) {
    const auto slot = std::to_string(base);
    const auto name = "record" + slot;
    const auto& view = views[name];
    const auto stride = members.begin()->second.stride;
    string origin = "address" + slot;
    bool coordinate = true;
    if (view.shared) {
      const auto binding = tokens.subspan(view.start, view.end - view.start);
      coordinate = !stride && binding.size() == 7 && binding[3] == "{" && binding[4] == origin &&
                   binding[5] == "}" && binding[6] == ";";
      origin = "address";
    } else if (view.indexed) {
      origin = "address";
      const auto binding = AddressExpression::Join(tokens.subspan(view.start, view.end - view.start));
      const auto array = "constabcd::native::AddressArray<" + std::to_string(stride) + ",InputElement" +
                         slot + ">array" + slot + "{address" + slot + "};constauto" + name + "=array" + slot;
      constexpr std::array<string_view, 2> word{"u32", "index1"};
      const bool narrow = !std::ranges::search(tokens.first(view.start), word).empty();
      coordinate = stride && ((narrow && binding == array + "[index1];") ||
                              binding == array + "[u64(u32(index1))];");
    } else if (stride) {
      origin = "element" + slot + "_address";
      const auto prologue = AddressExpression::Join(tokens.first(view.start));
      const auto array = "constabcd::native::AddressArray<" + std::to_string(stride) + ">array" +
                         slot + "{address" + slot + "};constu64" + origin + "=array" + slot;
      coordinate = prologue.ends_with(array + "[index1];") ||
                   prologue.ends_with(array + "[u64(u32(index1))];");
    }
    const auto& child = children.at(name);
    bool exact = coordinate && (view.nested || view.types.size() == members.size());
    if (view.nested && coordinate)
      for (const auto& [offset, path] : child.addresses) declarations_seen.verified.insert(path);
    std::size_t i = 0;
    for (const auto& [offset, field] : members) {
      const auto suffix = std::to_string(offset);
      const auto member = "field_" + suffix;
      const auto address = origin + (offset ? "+" + suffix + "ull" : "");
      const auto type = "abcd::native::GuestField<" + std::to_string(field.bits) + ">" + member;
      // A nested witness matched every type, relative name and initializer
      // as one declaration. Keep per-field diagnostics on flat records.
      const bool width = view.nested || (i < view.types.size() && view.types[i] == type);
      const bool location = coordinate && (view.nested || (i < view.origins.size() && view.origins[i] == address));
      widths.Observe(width);
      bases.Observe(location);
      fields.Observe(width && location);
      exact &= width && location;
      const auto path = view.nested ? child.fields.at(offset) : name + "." + member;
      const auto& count = methods[path];
      loads.total += field.loads;
      stores.total += field.stores;
      if (width && location) {
        if (count.reads == field.loads) loads.matched += field.loads;
        if (count.writes == field.stores) stores.matched += field.stores;
      }
      row["guest_fields"].push_back({{"base", base}, {"offset", offset}, {"bits", field.bits},
          {"stride", stride}, {"path", path}, {"width_match", width}, {"origin_match", location},
          {"expected_loads", field.loads}, {"expected_stores", field.stores},
          {"loads", count.reads}, {"stores", count.writes}});
      ++i;
    }
    declarations.Observe(exact);
  }
  const auto arrays = static_cast<std::size_t>(std::ranges::count(tokens, string_view("GuestArray")));
  const bool scalar = expected.empty() && example.accesses.size() == 1 &&
      example.accesses.front().stride && !example.accesses.front().displacement &&
      example.accesses.front().stride * 8ull == example.accesses.front().bits;
  const bool exact_array = scalar && arrays == 1 && facts && !types && !records && !accesses &&
      includes == 1 && prefix.starts_with(header) && array_first && array_includes == 1 &&
      GuestArrayAccess(tokens, example.accesses.front(), *facts);
  row["metrics"]["guest_arrays"] = Score{exact_array, scalar}.Report();
  const auto slots = facts ? static_cast<std::size_t>(std::popcount(facts->scalar_arrays)) : 0;
  row["metrics"]["published_guest_arrays"] = Score{exact_array, arrays}.Report();
  row["metrics"]["published_scalar_array_slots"] = Score{exact_array, slots}.Report();
  if (exact_array) includes = 0;
  // Keep the full record denominator even if only a subset has a proven base.
  if (expected.empty()) stable = example.accesses;
  const bool single = ExpectedScalarField(stable);
  const auto field_slots = facts ? static_cast<std::size_t>(std::popcount(facts->scalar_fields)) : 0;
  const bool argument_view = facts && facts->uses_field_base && !facts->local_address_uses.empty() &&
                             std::ranges::find(tokens, "PointeeField") != tokens.end();
  const bool exact_field = single && facts && standalone == 1 && types == 1 && !records && !accesses &&
      includes == 1 && prefix.starts_with(header) && array_first == argument_view &&
      array_includes == std::size_t(argument_view) &&
      ScalarFieldAccess(tokens, stable, *facts);
  row["metrics"]["guest_scalar_fields"] = Score{exact_field, single}.Report();
  row["metrics"]["published_guest_scalar_fields"] = Score{exact_field, standalone}.Report();
  row["metrics"]["published_scalar_field_slots"] = Score{exact_field, field_slots}.Report();
  // Only a fully verified standalone view may leave the record counters.
  if (exact_field) {
    --types;
    if (expected.empty()) --includes;
  }
  const bool frame_header = facts && std::ranges::any_of(facts->frame_slots, [](const auto& slot) {
    return slot.stack_view;
  }) && std::ranges::find(tokens, "GuestFrameSlot") != tokens.end();
  if ((frame_header || !arguments.empty()) && expected.empty() && !types && !records && !accesses &&
      includes == 1 && prefix.starts_with(header) && array_includes == std::size_t(array_first))
    includes = 0;
  if (!expected.empty() || includes || types || records || accesses)
    row["guest_field_view"] = {{"expected_records", expected.size()}, {"records", records},
        {"declarations", types}, {"method_calls", accesses}, {"headers", includes},
        {"array_headers", array_includes}, {"header_match", header_ok}};
  auto& metrics = row["metrics"];
  metrics["guest_field_headers"] = Score{header_ok, !expected.empty()}.Report();
  metrics["published_guest_field_headers"] = Score{header_ok, includes}.Report();
  metrics["guest_field_records"] = declarations.Report();
  metrics["published_guest_field_records"] = Score{declarations.matched, records}.Report();
  metrics["guest_field_widths"] = widths.Report();
  metrics["guest_field_origins"] = bases.Report();
  metrics["published_guest_fields"] = Score{fields.matched, types}.Report();
  metrics["guest_field_loads"] = loads.Report();
  metrics["guest_field_stores"] = stores.Report();
  metrics["published_guest_field_methods"] = Score{loads.matched + stores.matched, accesses}.Report();
  return declarations_seen;
}

// Compare the forest in publication order. Never follow an untrusted
// parent or member index into the source expectation.
void ScoreSubobjects(Json& row, const Example& example, const Source* source,
                     const subobjects::Forest& forest, const ChildDeclarations& declarations) {
  auto& metrics = row.at("metrics");
  const auto published = source ? source->subobjects.size() : 0;
  if (published) {
    for (const auto& node : source->subobjects)
      row["actual_subobjects"].push_back({{"base", node.base}, {"displacement", node.displacement},
          {"first_member", node.first_member}, {"member_count", node.member_count},
          {"parent", node.parent ? Json(*node.parent) : Json(nullptr)}, {"rendered", node.rendered},
          {"element_relative", node.element_relative}});
  }
  const auto proven = [&](const char* key) {
    return metrics.contains(key) && metrics.at(key).at("total") != 0 &&
           metrics.at(key).at("matched") == metrics.at(key).at("total");
  };
  // Independent element positions must prove both actual subscripts.
  // They cannot provide a single address step for the enclosing array.
  const bool independent = example.read_pair && example.read_pair->IndependentElements();
  const bool linked = proven("argument_layouts") &&
      (independent ? source && source->address_steps.empty() && proven("element_layouts") &&
                         proven("element_parents") && proven("independent_array_pairs")
                   : proven("address_steps"));
  Score layouts, parents, flags, views, arguments, reloads, metadata;
  for (std::size_t i = 0; i < forest.size(); ++i) {
    const auto& node = forest[i];
    const auto* actual = i < published ? &source->subobjects[i] : nullptr;
    const bool matches = linked && actual && actual->base == node.base &&
        actual->displacement == node.begin && actual->first_member == node.first &&
        actual->member_count == node.count && actual->parent == node.parent &&
        actual->element_relative == independent;
    layouts.Observe(matches);
    if (node.parent) parents.Observe(matches);
    const auto view = subobjects::ExpectedView(example, forest, node.base);
    const bool local = view.addresses.contains(node.begin);
    // As for the existing pair benchmarks, reserve the unoptimized
    // builds for actual stack transfers, independent of backend success.
    const bool render = local && row.at("optimization") != "-O0";
    const bool flag = matches && actual->rendered == render;
    flags.Observe(flag);
    if (!local) metadata.Observe(flag && declarations.published == 0 && source &&
        !source->addresses.Registers() && !source->addresses.indexed &&
        source->address_fields.empty() && source->indexed_accesses.empty());
    const string path = local ? view.addresses.at(node.begin) : "";
    const bool declared = declarations.verified.contains(path);
    bool consumed = false, reload = false;
    if (local && row.contains("assessment") && row.at("assessment").contains("address_expression")) {
      const auto& use = row.at("assessment").at("address_expression");
      consumed = use.at("consumed") == true && use.at("child_address") == path;
      reload = use.at("consumed") == true && use.at("child_address") == "" &&
               use.at("member_from_reload") == true;
    }
    if (render) {
      views.Observe(declared);
      arguments.Observe(flag && declared && consumed);
    } else if (local) {
      reloads.Observe(flag && !declarations.published && reload);
    }
    row["expected_subobjects"].push_back({{"base", node.base}, {"displacement", node.begin},
        {"element_relative", independent},
        {"end", node.end}, {"first_member", node.first}, {"member_count", node.count},
        {"parent", node.parent ? Json(*node.parent) : Json(nullptr)}, {"rendered", render},
        {"layout_match", matches}, {"flag_match", flag}, {"path", path}, {"declared", declared},
        {"argument", consumed}, {"reload", reload}});
  }
  metrics["subobject_layouts"] = layouts.Report();
  metrics["published_subobjects"] = Score{layouts.matched, published}.Report();
  metrics["subobject_parents"] = parents.Report();
  metrics["subobject_render_flags"] = flags.Report();
  metrics["subobject_metadata_only"] = metadata.Report();
  metrics["subobject_declarations"] = views.Report();
  metrics["published_subobject_declarations"] = Score{views.matched, declarations.published}.Report();
  metrics["subobject_arguments"] = arguments.Report();
  metrics["subobject_reloads"] = reloads.Report();
}

// The catalog supplies width, offset and index. The linked code supplies
// the definition site. The emitted address must reach that exact call.
void ScoreElementFields(Json& row, const Example& example, const Source* source,
                        const instances::Syntax& syntax) {
  Score fields, bases;
  auto score = [&](const ReadArgument& argument, std::size_t position) {
    auto type = subobjects::ElementFieldType(argument);
    const bool indirect = type.empty();
    if (indirect) type = subobjects::FieldBaseType(argument);
    if (type.empty()) return;
    auto& metric = indirect ? bases : fields;
    ++metric.total;
    if (!source || !source->text.starts_with("#include \"abcd/native/address_array.h\"") ||
        !row.contains("expected_argument_layouts") || !row.contains("linked_words") ||
        !row.contains("assessment")) return;
    const auto& edge = row.at("expected_argument_layouts").at(position);
    if (edge.at("matched") != true || edge.at("site").is_null()) return;
    const auto site = instances::Definition(row.at("linked_words"), edge.at("site").get<std::size_t>(), argument);
    if (!site) return;
    const auto& evaluation = row.at("assessment");
    const auto& use = example.read_pair ? evaluation.at("read_arguments").at(position)
                                        : evaluation.at("address_expression");
    const auto& field = use.at("instance");
    const auto prefix = indirect ? "field_base" : "element_field";
    if (field.at("type") == type && field.at("name") == prefix + std::to_string(*site / 4 + 1) &&
        field.at("verified") == true && use.at(example.read_pair ? "verified" : "consumed") == true &&
        use.at(example.read_pair ? "consumes_reload" : "member_from_reload") == (row.at("optimization") == "-O0"))
      ++metric.matched;
  };
  if (example.read_argument) score(*example.read_argument, 0);
  if (example.read_pair)
    for (std::size_t i = 0; i < example.read_pair->calls.size(); ++i)
      score(example.read_pair->calls[i], i);
  row["metrics"]["element_field_arguments"] = fields.Report();
  row["metrics"]["published_element_fields"] = Score{fields.matched, syntax.element_fields}.Report();
  row["metrics"]["field_base_arguments"] = bases.Report();
  row["metrics"]["published_field_bases"] = Score{bases.matched, syntax.field_bases}.Report();
}

// A proved frame join passes a complete address reloaded after two ADDs.
// The join checks own both stores and the reload. Reapplying the offset
// to that reload would be wrong. Still verify layout and callback order.
void ScoreInstances(Json& row, const Example& example, const Source* source,
                    const subobjects::Forest& forest, const instances::Syntax& syntax) {
  const auto count = source ? source->subobject_instances.size() : 0;
  bool ordered = true;
  for (std::size_t i = 0; i < count; ++i) {
    const auto& item = source->subobject_instances[i];
    if (i && source->subobject_instances[i - 1].offset >= item.offset) ordered = false;
    row["actual_instances"].push_back({{"offset", item.offset}, {"view", item.view}, {"reloaded", item.reloaded}});
  }
  Score sites, metadata, declarations, inputs, mirrors, calls, reloads;
  std::vector<std::size_t> offsets;
  const auto words = row.find("linked_words");
  const bool joined = example.join == AddressJoin::kForwarded && row.contains("join_evidence") &&
                      row.at("join_evidence").at("kind") == "cross_block";
  for (std::size_t i = 0; i < forest.size(); ++i) {
    const auto& node = forest[i];
    const auto& layout = row.at("expected_subobjects").at(i);
    if (layout.at("rendered") == true || joined) continue;
    const auto args = example.read_pair ? std::span<const ReadArgument>(example.read_pair->calls)
                                        : std::span<const ReadArgument>(&example.read_argument.value(), 1);
    const auto arg = std::ranges::find_if(args, [&](const ReadArgument& candidate) {
      return candidate.base == node.base && candidate.displacement == node.begin;
    });
    cli_fixture::Require(arg != args.end(), "source window has no call");
    const auto position = static_cast<std::size_t>(arg - args.begin());
    const auto edges = row.find("expected_argument_layouts");
    const auto* edge = edges == row.end() ? nullptr : &edges->at(position);
    const Json site = edge ? edge->at("site") : Json(nullptr);
    const auto offset = words != row.end() && !site.is_null()
        ? instances::Definition(*words, site.get<std::size_t>(), *arg) : std::nullopt;
    const bool reloaded = row.at("optimization") == "-O0";
    const auto type = subobjects::InstanceType(forest, *arg);
    const auto name = offset ? "child" + std::to_string(*offset / 4 + 1) : "";
    sites.Observe(offset.has_value());
    if (offset) offsets.push_back(*offset);
    const bool published = offset && ordered && layout.at("flag_match") == true &&
        edge && edge->at("matched") == true && source && std::ranges::count(source->subobject_instances,
            abcd::artifact::SubobjectInstance{*offset, i, reloaded}) == 1;
    metadata.Observe(published);
    bool declared = false, input = false, state = false, consumed = false;
    if (row.contains("assessment")) {
      const auto& assessment = row.at("assessment");
      const auto& use = example.read_pair ? assessment.at("read_arguments").at(position)
                                          : assessment.at("address_expression");
      const auto& instance = use.at("instance");
      const bool from_stack = use.at(example.read_pair ? "consumes_reload" : "member_from_reload") == true;
      declared = offset && instance.at("name") == name && instance.at("type") == type;
      input = declared && instance.at("origin") == true && from_stack == reloaded;
      state = input && instance.at("mirrored") == true;
      consumed = state && published && instance.at("verified") == true &&
                 use.at(example.read_pair ? "verified" : "consumed") == true;
    }
    declarations.Observe(declared);
    inputs.Observe(input);
    mirrors.Observe(state);
    calls.Observe(consumed);
    if (reloaded) reloads.Observe(consumed);
    row["expected_instances"].push_back({{"view", i}, {"site", site}, {"type", type}, {"name", name},
        {"offset", offset ? Json(*offset) : Json(nullptr)}, {"reloaded", reloaded}, {"metadata", published},
        {"declared", declared}, {"origin", input}, {"mirrored", state}, {"consumed", consumed}});
  }
  const bool required = sites.total != 0;
  const bool header = required && syntax.ordered;
  bool memory = false;
  if (!forest.empty()) {
    const auto expected = words == row.end() ? std::vector<string>{} : instances::EvaluationOrder(*words, offsets);
    memory = source && words != row.end() && expected == syntax.operations;
    if (!memory) row["instance_memory"] = {{"expected", expected}, {"actual", syntax.operations}};
  }
  auto& metrics = row.at("metrics");
  metrics["instance_sites"] = sites.Report();
  metrics["instance_headers"] = Score{header, required}.Report();
  metrics["published_instance_headers"] = Score{header, syntax.headers}.Report();
  metrics["subobject_instances"] = metadata.Report();
  metrics["published_subobject_instances"] = Score{metadata.matched, count}.Report();
  metrics["instance_declarations"] = declarations.Report();
  metrics["published_instance_declarations"] = Score{declarations.matched, syntax.declarations}.Report();
  metrics["instance_origins"] = inputs.Report();
  metrics["instance_mirrors"] = mirrors.Report();
  metrics["instance_calls"] = calls.Report();
  metrics["instance_reloads"] = reloads.Report();
  metrics["instance_memory_order"] = Score{memory, !forest.empty()}.Report();
}

// Check the two uses independently. A field declaration or an assignment
// to the architectural register is not proof that the sum uses the load.
// Only immutable, full-width definitions in the caller's outer scope can
// carry values to the call and addition in these straight-line functions.
Json WritebackUses(std::span<const AddressExpression::Tokens> statements,
                   const AddressExpression& expression, const string& helper) {
  using Tokens = AddressExpression::Tokens;
  constexpr auto join = AddressExpression::Join;
  const auto load = expression.field_path + ".load_le(s)";
  const auto invoke = helper + "(s," + expression.member + ")";
  enum class Value { kUnknown, kField, kCall, kSum };
  using enum Value;
  std::map<string_view, Value> locals;
  auto lookup = [&](string_view name) {
    const auto it = locals.find(name);
    return it == locals.end() ? kUnknown : it->second;
  };
  string loaded, returned, mirror, writeback;
  bool read = false, member = false, called = false, added = false, published = false, reaches_return = false;
  auto reject = [](const char* why) {
    return Json{{"argument", false}, {"addition", false}, {"failure", why}};
  };
  for (const auto line : statements) {
    if (line.front() == "if" || line.front() == "goto") return reject("unexpected_control");
    if (line.front() == "return") {
      const auto result = line.subspan(1);
      reaches_return = published && (join(result) == "s.x0" ||
                       (result.size() == 1 && lookup(result.front()) == kSum));
      break;
    }
    const bool local = line.size() > 4 && line[0] == "const" && line[1] == "u64" && line[3] == "=";
    const bool state = line.size() > 4 && line[0] == "s" && line[1] == "." && line[3] == "=";
    if (!local && !state) continue;
    const auto name = line[2];
    const Tokens rhs = line.subspan(4);
    const auto text = join(rhs);
    auto value = kUnknown;
    if (text == load) {
      if (read || called) return reject("unexpected_field_load");
      read = true;
      if (local) {
        loaded = name;
        value = kField;
      }
    } else if (state && !expression.child_address.empty() && expression.member == expression.child_address &&
               text == expression.child_address) {
      member = read && !called;
      if (member) writeback = name;
    } else if (local && name == expression.member) {
      member = read && !called;
    } else if (text == invoke) {
      if (called || !read) return reject("unexpected_helper");
      called = true;
      if (local) {
        returned = name;
        value = kCall;
      }
    } else if (rhs.size() == 1) {
      value = lookup(rhs.front());
      if (state && !called && value == kField && !member) mirror = name;
      if (state && !called && member && rhs.front() == expression.member) writeback = name;
    } else if (called && rhs.size() == 3 && rhs[1] == "+") {
      const auto a = lookup(rhs[0]), b = lookup(rhs[2]);
      if ((a == kField && b == kCall) || (b == kField && a == kCall)) {
        if (added) return reject("ambiguous_addition");
        added = true;
        value = kSum;
      }
    }
    if (local && !locals.emplace(name, value).second) return reject("duplicate_definition");
    if (state && !called && ((name == mirror && value != kField) ||
                             (name == writeback && text != expression.member)))
      return reject("overwritten_before_call");
    if (state && called && name == "x0") published = value == kSum;
  }
  const bool field_read = expression.field_consumed && expression.field_loads == 1;
  return {{"argument", field_read && called && member && expression.consumed && !writeback.empty()},
          {"addition", field_read && added && reaches_return && !mirror.empty()},
          {"loaded", loaded}, {"returned", returned}, {"load_register", mirror}, {"base_register", writeback}};
}

void AssessCombinedField(Json& report, const Access& local, const Source& source,
                         const AddressExpression& expression) {
  // The callee contributes layout members only. Its fields, indices and
  // access counts must never appear as additional local observations.
  const auto index = local.stride ? AddressIndex{1, 32, false, local.stride} : AddressIndex{};
  auto actual = Json::array();
  bool exact = source.address_fields.size() == 1 &&
               source.indexed_accesses.size() == std::size_t(local.stride != 0);
  for (const auto& field : source.address_fields) {
    exact &= field.base == local.base && field.bits == local.bits &&
             field.displacement == local.displacement && field.index == index &&
             field.loads == 1 && !field.stores;
    actual.push_back({{"base", field.base}, {"offset", field.displacement}, {"bits", field.bits},
                      {"loads", field.loads}, {"stores", field.stores}, {"index_slot", field.index.input},
                      {"index_bits", field.index.width}, {"coefficient", field.index.coefficient},
                      {"signed_index", field.index.sign}});
  }
  auto& metrics = report["metrics"];
  metrics["combined_local_fields"] = Score{exact, 1}.Report();
  metrics["combined_field_views"] = Score{expression.local_field && expression.record_declarations == 1, 1}.Report();
  metrics["combined_field_loads"] = Score{expression.field_consumed && expression.field_loads == 1, 1}.Report();
  metrics["combined_array_views"] = Score{expression.array_declarations == unsigned(local.stride != 0), 1}.Report();
  report["combined_field"] = {{"actual", std::move(actual)}, {"records", expression.record_declarations},
                              {"arrays", expression.array_declarations}, {"loads", expression.field_loads},
                              {"load_before_call", expression.field_consumed}};
}

bool MatchesReadLayout(const ReadArgument& wanted, const Source* callee) {
  if (!callee || callee->parameter_layouts.size() != 1) return false;
  const auto& layout = callee->parameter_layouts.front();
  const auto index = wanted.callee_stride ? AddressIndex{1, 32, false, wanted.callee_stride}
                                          : AddressIndex{};
  return !layout.combined && layout.base == wanted.slot && layout.displacement == wanted.callee_displacement &&
         layout.index == index && layout.members && *layout.members == wanted.members &&
         layout.through_call == bool(wanted.callee_displacement || wanted.callee_stride);
}

void AssessReadPair(Json& report, const ReadPair& pair, const Source& source, const ReadTargets& targets,
                    const subobjects::Forest& forest = {}) {
  const auto& arguments = source.address_arguments;
  const auto& steps = source.address_steps;
  const auto& layouts = source.parameter_layouts;
  const auto& first = pair.calls.front();
  const bool conflict = pair.Conflict();
  const bool no_local = !source.addresses.Registers() && !source.addresses.indexed &&
                        source.address_fields.empty() && source.indexed_accesses.empty();
  const bool layout = !conflict && layouts.size() == 1 && layouts.front().through_call &&
      !layouts.front().combined && layouts.front().base == first.base && !layouts.front().displacement &&
      layouts.front().index == first.Index() && layouts.front().members &&
      *layouts.front().members == pair.members;
  if (!conflict)
    report["expected_parameter_layout"] = DescribeLayout(first.base, 0, first.Index(), &pair.members, true, false);
  report["actual_arguments"] = Json::array();
  report["address_steps"] = Json::array();
  for (const auto& arg : arguments)
    report["actual_arguments"].push_back({{"offset", arg.offset}, {"slot", arg.argument}, {"base", arg.base},
        {"displacement", arg.displacement}, {"index_slot", arg.index.input}, {"index_width", arg.index.width},
        {"sign_extend", arg.index.sign}, {"coefficient", arg.index.coefficient},
        {"read", arg.read}, {"write", arg.write}, {"callee_indexed", arg.indexed}});
  for (const auto& step : steps)
    report["address_steps"].push_back({{"argument_index", step.argument_index}, {"target", step.target}});

  Score operands, hops, callees;
  for (std::size_t i = 0; i < pair.calls.size(); ++i) {
    const auto& wanted = pair.calls[i];
    const auto& target = targets[i];
    const bool downstream = target && MatchesReadLayout(wanted, target->callee);
    callees.Observe(downstream);
    // Match by byte site and physical argument, independent of publication
    // order. Two different projections at one site are not two calls.
    std::optional<std::size_t> position;
    if (target && !target->tail) {
      for (std::size_t j = 0; j < arguments.size(); ++j) {
        if (arguments[j].offset != target->offset || arguments[j].argument != wanted.slot) continue;
        if (position) {
          position.reset();
          break;
        }
        position = j;
      }
    }
    const bool argument = position && arguments[*position] == abcd::artifact::AddressArgument{
        target->offset, wanted.slot, wanted.base, wanted.displacement, wanted.Index(), true, false, false};
    operands.Observe(argument);
    const bool hop = layout && argument && downstream &&
        std::ranges::count(steps, abcd::artifact::AddressStep{*position, target->index}) == 1;
    if (!conflict) hops.Observe(hop);
    report["expected_calls"].push_back({{"symbol", wanted.target}, {"slot", wanted.slot},
        {"base", wanted.base}, {"displacement", wanted.displacement}, {"stride", wanted.stride},
        {"index_slot", wanted.Index().input}, {"index_width", wanted.Index().width},
        {"argument_match", argument}, {"callee_layout_match", downstream}, {"step_match", hop}});
  }
  const bool complete = no_local && operands.matched == pair.calls.size() && arguments.size() == operands.total &&
                        callees.matched == callees.total && steps.size() == hops.total && hops.matched == hops.total;
  auto& metrics = report["metrics"];
  metrics["address_arguments"] = operands.Report();
  metrics["published_address_arguments"] = Score{operands.matched, arguments.size()}.Report();
  metrics["callee_layouts"] = callees.Report();
  metrics["parameter_layouts"] = Score{layout, !conflict}.Report();
  metrics["address_steps"] = hops.Report();
  metrics["published_address_steps"] = Score{hops.matched, steps.size()}.Report();
  metrics["no_local_accesses"] = Score{no_local, 1}.Report();
  metrics["multiple_call_layouts"] = Score{complete && layout, !conflict}.Report();
  metrics["multiple_call_conflicts"] = Score{complete && conflict && layouts.empty(), conflict}.Report();

  // Keep provenance, physical reloads and readable syntax as separate
  // evidence. Resolve each actual against its linked target, not lexically
  // against the first call or the last declaration in the function.
  std::vector<string_view> tokens;
  string_view text = source.text;
  while (!text.empty()) tokens.push_back(NextToken(text));
  auto& expressions = report["read_arguments"];
  expressions = Json::array();
  for (std::size_t i = 0; i < pair.calls.size(); ++i) {
    const auto& wanted = pair.calls[i];
    const auto& target = targets[i];
    ReadPairExpression use(wanted);
    use.instance.type = subobjects::InstanceType(forest, wanted);
    const auto* callee = target ? target->callee : nullptr;
    if (callee && (callee->load_result || (callee->stateful.result_bits &&
                                           !(callee->stateful_references & (1u << wanted.slot))))) {
      const string helper = (callee->load_result ? "read_" : "effect_") + std::to_string(target->index);
      use.Inspect(tokens, helper, conflict, source.frame_slots);
    } else {
      use.failure = "no_value_parameter";
    }
    const auto& evidence = report.at("expected_calls").at(i);
    const bool verified = use.Matched() && evidence.at("argument_match").get<bool>() &&
                          (conflict || evidence.at("step_match").get<bool>());
    expressions.push_back({{"target", wanted.target}, {"argument", use.argument}, {"member", use.member},
                           {"element", use.element}, {"verified", verified}, {"failure", use.failure},
                           {"local_array", use.local_array}, {"entry_array", use.entry_array},
                           {"named_member", use.named_member},
                           {"instance", use.instance.Report()},
                           {"callee_layout_match", evidence.at("callee_layout_match")},
                           {"base_reload", use.loaded_base}, {"index_reload", use.loaded_index},
                           {"consumes_reload", use.consumes_reload}});
  }
}

void CheckReadExpressions() {
  const string entry = "u64 f(RegisterState& s, const u64 address0, const u32 index1, const u32 index2){";
  const string base = "const u64 value1=address0; s.x19=value1;";
  const string array = "const abcd::native::AddressArray<16> array0{address0};";
  const string element = "const u32 value2=index1; const u64 element4_address=array0[u64(value2)];";
  const string first = "const u64 member_4_address5=element4_address+4ull;"
                       "s.x0=member_4_address5; const u64 value6=read_9(s,member_4_address5);";
  const string invoke = "s.x0=member_8_address8; const u64 value9=effect_3(s,member_8_address8);";
  const string member = "const u64 member_8_address8=element4_address+8ull;";
  const string restore = "{const auto pair=s.load_pair_le<64>(s.sp,true,false);}";
  const string prefix = entry + array + element + first;
  ReadArgument wanted{0, 0, 8, 16};
  auto check = [&](const string& body, bool valid, bool arithmetic = false) {
    std::vector<string_view> tokens;
    string_view text = body;
    while (!text.empty()) tokens.push_back(NextToken(text));
    ReadPairExpression use(wanted);
    use.Inspect(tokens, "effect_3", arithmetic);
    cli_fixture::Require(use.Matched() == valid, "incorrect read operand credit: " + body);
  };
  check(prefix + member + invoke + restore + restore + "}", true);
  check(entry + array + "const u64 element4_address=array0[u64(index1)];" +
        first + member + invoke + "}", true);
  check(entry + array + "const u64 element4_address=array0[index1];" +
        first + member + invoke + "}", true);
  check(prefix + "const u64 value7=element4_address;const u64 member_8_address8=value7+8ull;" + invoke + "}", true);
  check(prefix + member + "/* effect_3(s,member_8_address8); */ return effect_3(s,s.x0);}", false);
  check(prefix + member + "const u64 value9=s.x0; return effect_3(s,value9);}", false);
  check(prefix + "const u64 member_8_address8=s.x20+8ull;" + invoke + "}", false);
  check(prefix + "const u64 member_8_address8=element4_address+4ull;" + invoke + "}", false);
  check(prefix + "{" + member + "}" + invoke + "}", false);
  check(prefix + member + "}void adapter(RegisterState& s){" + invoke + "}", false);
  check(prefix + member + invoke + invoke + "}", false);
  check(entry + "const abcd::native::AddressArray<32> array0{address0};" + element + member + invoke + "}", false);
  check(entry + array + "const u64 element4_address=array0[index2];" + member + invoke + "}", false);
  check(entry + array + "const u64 element4_address=array0[u32(s.x1)];" + member + invoke + "}", false);
  wanted.stride = 0;
  const string direct = entry + "const u64 value6=read_9(s,address0);";
  check(direct + "const u64 member_8_address8=address0+8ull;" + invoke + "}", true);
  check(direct + "const u64 value7=u64(address0);const u64 member_8_address8=value7+8ull;" +
        invoke + "}", true);
  check(direct + "const u64 value7=u32(address0);const u64 member_8_address8=value7+8ull;" +
        invoke + "}", false);
  check(entry + base + "const u64 value6=read_9(s,address0);const u64 member_8_address8=value1+8ull;" +
        invoke + "}", true);
  check(entry + base + "const u64 member_8_address8=s.x19+8ull;" + invoke + "}", false);
  wanted.stride = 16;
  wanted.index_slot = 2;
  const string second = "const u64 value7=value1+lsl(u64(index2),4); const u64 value8=value7+8ull;"
                        "return effect_3(s,value8);}";
  check(prefix + base + second, true, true);
  check(prefix + "const u64 value7=address0+lsl(u64(index2),4);const u64 value8=value7+8ull;"
        "return effect_3(s,value8);}", true, true);
  check(prefix + "const u64 value7=address0+lsl(u64(index1),4);const u64 value8=value7+8ull;"
        "return effect_3(s,value8);}", false, true);
  check(prefix + "const u64 value7=address0+index2*16ull;const u64 value8=value7+8ull;"
        "return effect_3(s,value8);}", true, true);
  check(prefix + "const u64 value7=address0+index2*8ull;const u64 value8=value7+8ull;"
        "return effect_3(s,value8);}", false, true);
  check(prefix + base + second, false);  // Scalar arithmetic is not a named element.
  check(prefix + member + invoke + "}", false, true);  // First index reused for the second call.

  const string subscript = "const u64 element7_address=abcd::native::AddressArray<16>{address0}[u64(index2)];";
  const string offset = "const u64 member_8_address8=element7_address+8ull;";
  check(prefix + subscript + offset + invoke + "}", true, true);
  check(prefix + "const u64 element7_address=abcd::native::AddressArray<16>{address0}[index1];" +
        offset + invoke + "}", false, true);
  check(prefix + "const u64 element7_address=abcd::native::AddressArray<16>{address0}[std::int32_t(index2)];" +
        offset + invoke + "}", false, true);
  check(prefix + "const u64 element7_address=abcd::native::AddressArray<32>{address0}[index2];" +
        offset + invoke + "}", false, true);
  check(prefix + subscript + "const u64 member_8_address8=element7_address+4ull;" + invoke + "}", false, true);
  wanted.displacement = 0;
  check(prefix + subscript + "return effect_3(s,element7_address);}", true, true);
  check(prefix + subscript + "return effect_3(s,address0);}", false, true);
  check(prefix + subscript + "return effect_3(s,element4_address);}", false, true);
  wanted.displacement = 8;

  const abcd::artifact::FrameSlot slots[]{{-16, 64, 2, 1}, {-20, 32, 1, 1}};
  const string save = entry + "const auto stack_16_address=s.sp-16ull;"
      "const auto stack_20_address=s.sp-20ull;"
      "s.store_le<64>(stack_16_address,address0,true,false);"
      "s.store_le<32>(stack_20_address,u32(index2),false,true);";
  const string load_base = "const u64 stack_16_value9=s.load_le<64>(stack_16_address,true,false);";
  const string load_index = "const u32 stack_20_value10=u32(s.load_le<32>(stack_20_address,false,true));";
  const string previous = "s.x0=s.load_le<64>(stack_16_address,true,false);s.x0=read_9(s,s.x0);";
  auto reload = [&](const string& body, bool pointer, bool index, bool consumed = false) {
    std::vector<string_view> tokens;
    string_view text = body;
    while (!text.empty()) tokens.push_back(NextToken(text));
    ReadPairExpression use(wanted);
    use.Inspect(tokens, "effect_3", true, slots);
    cli_fixture::Require(use.loaded_base == pointer && use.loaded_index == index, "wrong reload credit: " + body);
    cli_fixture::Require(use.consumes_reload == consumed, "wrong reload consumer: " + body);
  };
  const string end = "return effect_3(s,s.x0);}";
  reload(save + previous + load_base + load_index + end, true, true);
  auto forward = [&](string pointer, string index) {
    return "const u64 value7=" + pointer + "+lsl(u64(" + index + "),4);"
           "const u64 value8=value7+8ull;return effect_3(s,value8);}";
  };
  const auto loads = save + previous + load_base + load_index;
  reload(loads + forward("stack_16_value9", "stack_20_value10"), true, true, true);
  auto view = [&](string pointer, string index) {
    return "const u64 element7_address=abcd::native::AddressArray<16>{" + pointer + "}[u64(" +
           index + ")];" + offset + invoke + "}";
  };
  reload(loads + view("stack_16_value9", "stack_20_value10"), true, true, true);
  reload(loads + view("address0", "stack_20_value10"), true, true);
  reload(loads + view("stack_16_value9", "index2"), true, true);
  reload(save + load_base + load_index + previous + view("stack_16_value9", "stack_20_value10"), false, false);
  reload(loads + forward("address0", "stack_20_value10"), true, true);
  reload(loads + forward("stack_16_value9", "index2"), true, true);
  const string pass = forward("stack_16_value9", "stack_20_value10");
  reload(loads + "const u64 value11=s.load_le<64>(stack_16_address,true,false);" + pass, false, true);
  reload(save + previous + "s.store_le<32>(stack_16_address,index2,true,false);" +
         load_base + load_index + pass, false, true);
  reload(save + previous + "s.store_le<64>(stack_20_address,address0,true,false);" +
         load_base + load_index + pass, false, false);
  reload(save + load_base + load_index + previous + forward("stack_16_value9", "stack_20_value10"),
         false, false);
  reload(save + previous + load_index + end, false, true);
  reload(save + load_index + previous + load_base + end, true, false);
  reload(save + previous + "s.store_le<64>(stack_16_address,s.x0,true,false);" +
         load_base + load_index + end, false, true);
  reload(save + previous + load_base + "s.x2=s.load_le<64>(stack_20_address,false,true);" + end, true, false);
  const string instance = "const abcd::native::GuestSubobject<8> child12{element11_address};"
      "s.x0=child12.address;return effect_3(s,child12.address);}";
  auto reloaded = [&](const string& setup, const string& pointer, const string& index, bool expected) {
    const string body = setup + "const u64 element11_address=abcd::native::AddressArray<16>{" +
                        pointer + "}[u64(" + index + ")];" + instance;
    string_view text = body;
    std::vector<string_view> tokens;
    while (!text.empty()) tokens.push_back(NextToken(text));
    ReadPairExpression use(wanted);
    use.instance.type = "abcd::native::GuestSubobject<8>";
    use.Inspect(tokens, "effect_3", false, slots);
    cli_fixture::Require((use.Matched() && use.consumes_reload) == expected, "wrong instance reload: " + body);
  };
  reloaded(loads, "stack_16_value9", "stack_20_value10", true);
  reloaded(loads, "address0", "stack_20_value10", false);
  reloaded(loads, "stack_16_value9", "index2", false);
  reloaded(save + load_base + load_index + previous, "stack_16_value9", "stack_20_value10", false);
}

void CheckReadPairScoring() {
  const AddressMembers word{{0, 32, true, false}}, wide{{0, 64, true, false}};
  ReadPair pair{{ReadArgument{0, 0, 4, 16, word, 0, 0, "word"},
                 ReadArgument{0, 0, 8, 16, wide, 0, 0, "wide"}},
                {{4, 32, true, false}, {8, 64, true, false}}};
  Source caller{}, left{}, right{};
  left.parameter_layouts.push_back({0, 0, {}, std::make_shared<const AddressMembers>(word), false});
  right.parameter_layouts.push_back({0, 0, {}, std::make_shared<const AddressMembers>(wide), false});
  const ReadTargets targets{CallTarget{7, false, 24, false, &left}, CallTarget{3, false, 8, false, &right}};
  const auto index = pair.calls.front().Index();
  caller.parameter_layouts.push_back({0, 0, index, std::make_shared<const AddressMembers>(pair.members), true});
  caller.address_arguments = {{8, 0, 0, 8, index, true, false, false}, {24, 0, 0, 4, index, true, false, false}};
  caller.address_steps = {{0, 3}, {1, 7}};
  auto check = [&](unsigned arguments, bool complete) {
    Json report;
    AssessReadPair(report, pair, caller, targets);
    const auto& metrics = report.at("metrics");
    const auto* key = pair.Conflict() ? "multiple_call_conflicts" : "multiple_call_layouts";
    cli_fixture::Require(metrics.at("address_arguments") == Score{arguments, 2}.Report() &&
                         metrics.at(key) == Score{complete, 1}.Report(), report.dump());
  };
  check(2, true);
  caller.address_steps.front().target = 7;
  check(2, false);
  caller.address_steps.front().target = 3;
  caller.address_arguments.front().offset = 24;
  check(0, false);
  caller.address_arguments.front().offset = 8;
  caller.parameter_layouts.front().combined = true;
  check(2, false);
  caller.parameter_layouts.front().combined = false;
  caller.addresses.reads = 1;
  check(2, false);
  caller.addresses = {};
  pair.calls.back().index_slot = 2;
  pair.members.clear();
  caller.address_arguments.front().index.input = 2;
  check(2, false);  // A conflicting projection must retract both hops.
  caller.parameter_layouts.clear();
  check(2, false);
  caller.address_steps.clear();
  check(2, true);
  // Two different index slots still share one source element shape.
  // The call at byte 8 is the second source target, not the first.
  pair.element_members = {{4, 32, true, false}, {8, 64, true, false}};
  left.load_result = 0;
  right.stateful.result_bits = 64;
  const string entry = "u64 f(RegisterState& s,const u64 address0,const u32 index1,const u32 index2){";
  const string second = "const u64 element2_address=abcd::native::AddressArray<16>{address0}[index2];"
                        "const u64 member_8_address3=element2_address+8ull;"
                        "const u64 value4=effect_3(s,member_8_address3);";
  const string first = "const u64 element5_address=abcd::native::AddressArray<16>{address0}[index1];"
                       "const u64 member_4_address6=element5_address+4ull;";
  auto operand = [&](const string& body, bool verified, bool local_array, bool named) {
    caller.text = entry + second + body + "}";
    Json report;
    AssessReadPair(report, pair, caller, targets);
    const auto& uses = report.at("read_arguments");
    cli_fixture::Require(uses.at(1).at("verified") == true && uses.at(1).at("local_array") == true &&
                         uses.at(1).at("named_member") == true && uses.at(0).at("verified") == verified &&
                         uses.at(0).at("local_array") == local_array && uses.at(0).at("named_member") == named,
                         uses.dump());
  };
  operand(first + "const u64 value7=member_4_address6;return read_7(s,value7);", true, true, true);
  operand(first + "return read_7(s,member_8_address3);", false, false, false);
  operand(first + "const u64 value7=address0+index1*16ull;const u64 value8=value7+4ull;"
                  "return read_7(s,value8);", true, false, false);
  operand(first + "const u64 value7=element5_address+4ull;return read_7(s,value7);", true, true, false);
  operand("const u64 value5=address0+index1*16ull;const u64 element6_address=value5;"
          "const u64 member_4_address7=element6_address+4ull;return read_7(s,member_4_address7);",
          true, false, true);
  caller.address_arguments.front().index.sign = true;
  check(1, false);
  caller.address_arguments.front().index = pair.calls.back().Index();
  caller.address_arguments.front().index.coefficient = 0ull - pair.calls.back().stride;
  check(1, false);
  caller.address_arguments.front().index = pair.calls.front().Index();
  caller.address_arguments.back().index = pair.calls.back().Index();
  check(0, false);
  caller.address_arguments.clear();
  check(0, false);
}

void CheckElementLayouts() {
  ReadPair pair{{ReadArgument{0, 0, 4, 16}, ReadArgument{0, 0, 8, 16, {}, 0, 0, "other", 2}},
                {}, {{4, 32, true, false}, {8, 64, true, false}}};
  Source source{};
  auto check = [&](bool match, bool view) {
    Json report;
    AssessElementLayouts(report, &pair, source);
    const auto& metrics = report.at("metrics");
    const Score precision{match, source.element_layouts.size()};
    cli_fixture::Require(metrics.at("element_layouts") == Score{match, 1}.Report() &&
                         metrics.at("published_element_layouts") == precision.Report() &&
                         metrics.at("local_element_views") == Score{view, 1}.Report(), report.dump());
  };
  check(false, false);
  const auto members = std::make_shared<const AddressMembers>(pair.element_members);
  source.element_layouts.push_back({0, 16, members});
  check(true, false);
  source.uses_local_address_array = true;
  check(true, true);
  source.address_arrays = 1;
  check(true, false);
  source.address_arrays = 0;
  source.element_layouts.push_back({0, 16, members});
  check(false, true);
  source.element_layouts.pop_back();
  auto& layout = source.element_layouts.front();
  layout.base = 1;
  check(false, true);
  layout.base = 0;
  layout.stride = 32;
  check(false, true);
  layout.stride = 16;
  layout.members.reset();
  check(false, true);
  auto reject = [&](AddressMembers changed) {
    layout.members = std::make_shared<const AddressMembers>(std::move(changed));
    check(false, true);
  };
  reject({{4, 32, true, false}});
  reject({{-4, 32, true, false}, {8, 64, true, false}});
  reject({{8, 64, true, false}, {4, 32, true, false}});
  reject({{4, 64, true, false}, {8, 64, true, false}});
  reject({{4, 32, true, false}, {12, 64, true, false}});
  reject({{4, 32, true, true}, {8, 64, true, false}});
  layout.members = members;
  Json unexpected;
  AssessElementLayouts(unexpected, nullptr, source);
  cli_fixture::Require(unexpected.at("metrics").at("published_element_layouts") == Score{0, 1}.Report(),
                       "unexpected element publication was ignored");
}

void AssessAddressSteps(Json& report, const Example& example, const Source& source,
                        std::optional<CallTarget> target, std::optional<JoinedSlot> joined_slot) {
  const auto& steps = source.address_steps;
  const auto* wanted = example.read_argument ? &*example.read_argument : nullptr;
  const auto* callee = target ? target->callee : nullptr;
  auto& metrics = report["metrics"];
  const bool downstream = wanted && MatchesReadLayout(*wanted, callee);
  string helper;
  if (wanted && callee) {
    if (callee->load_result) helper = "read_" + std::to_string(target->index);
    else if (callee->stateful.result_bits) helper = "effect_" + std::to_string(target->index);
  }
  // Each source example has one direct address edge. Verify the immediate
  // displacement separately from the composed anchor and the target layout.
  const bool match = downstream && steps.size() == 1 && steps.front().argument_index == 0 &&
      steps.front().target == target->index && source.address_arguments.size() == 1 &&
      source.address_arguments.front().offset == target->offset &&
      metrics.at("address_arguments").at("matched") == 1 && metrics.at("parameter_layouts").at("matched") == 1;
  metrics["address_steps"] = Score{match, wanted != nullptr}.Report();
  metrics["published_address_steps"] = Score{match, steps.size()}.Report();
  if (wanted || !steps.empty()) {
    auto actual = Json::array();
    for (const auto& step : steps)
      actual.push_back({{"argument_index", step.argument_index}, {"target", step.target}});
    report["address_steps"] = std::move(actual);
  }
  if (!wanted) return;
  report["expected_address_step"] = {
      {"symbol", wanted->target}, {"argument_index", 0}, {"callee_layout_match", downstream},
      {"target", target ? Json(target->index) : Json(nullptr)},
      {"call_offset", target ? Json(target->offset) : Json(nullptr)},
      {"tail", target ? Json(target->tail) : Json(nullptr)}};

  std::vector<string_view> tokens;
  string_view text = source.text;
  while (!text.empty()) tokens.push_back(NextToken(text));
  AddressExpression expression;
  const auto* local = example.combined_members.size() > 1 ? &example.accesses.at(0) : nullptr;
  std::vector<AddressExpression::Tokens> statements;
  const auto forest = subobjects::Expected(example);
  const auto view = local ? subobjects::ExpectedView(example, forest, local->base) : ChildView{};
  expression.instance.type = subobjects::InstanceType(forest, *wanted);
  expression.Inspect(tokens, *wanted, helper, local, false, local ? &statements : nullptr, &view);
  if (local) AssessCombinedField(report, *local, source, expression);
  if (local && local->bits == 64 && wanted->displacement) {
    auto& use = report["writeback_use"];
    use = WritebackUses(statements, expression, helper);
    if (source.indexed_accesses.size() == 1) use["indexed_offset"] = source.indexed_accesses.front().offset;
  }
  const bool consumed = !helper.empty() && expression.consumed;
  const bool member = wanted->displacement != 0, element = wanted->stride != 0;
  const bool pass = !member && !element;
  if (!example.Joined()) {
    metrics["address_call_arguments"] = Score{consumed, 1}.Report();
    metrics["member_definitions"] = Score{!expression.member.empty() && expression.members == 1, member}.Report();
    metrics["element_definitions"] = Score{!expression.element.empty() && expression.elements == 1, element}.Report();
    metrics["member_arguments"] = Score{member && consumed, member}.Report();
    metrics["element_arguments"] = Score{element && consumed, element}.Report();
    metrics["address_passthrough"] = Score{pass && consumed, pass}.Report();
  } else {
    // A real reload need not have a single immutable member definition.
    // Keep spelling diagnostic only, independent of the linked step.
    metrics["join_named_arguments"] = Score{consumed, 1}.Report();
    if (joined_slot) {
      JoinedAddress joined;
      if (!match || helper.empty()) {
        joined.failure = "unverified_address_step";
      } else if (!callee->load_result &&
                 (source.stateful_calls.size() != 1 ||
                  source.stateful_calls.front().target != target->index ||
                  source.stateful_calls.front().offset != target->offset ||
                  wanted->slot >= 32 ||
                  (source.stateful_calls.front().references & (1u << wanted->slot)) ||
                  !(source.stateful_calls.front().signature.inputs & (1u << wanted->slot)) ||
                  source.stateful_calls.front().signature.ParameterBits(wanted->slot) != 64)) {
        joined.failure = "unverified_value_parameter";
      } else {
        joined.Inspect(tokens, *wanted, helper, *joined_slot, source.frame_slots);
      }
      report["joined_address"] = joined.Report();
      metrics["join_address_stores"] = Score{joined.stores, 2}.Report();
      metrics["join_address_reloads"] = Score{joined.loaded, 1}.Report();
      metrics["join_address_arguments"] = Score{joined.consumed, 1}.Report();
    }
  }
  report["address_expression"] = {
      {"helper", helper}, {"calls", expression.calls}, {"base", expression.base}, {"index", expression.index},
      {"element", expression.element}, {"member", expression.member}, {"arguments", expression.argument},
      {"members", expression.members}, {"elements", expression.elements},
      {"child_address", expression.child_address}, {"member_from_reload", expression.member_from_reload},
      {"instance", expression.instance.Report()},
      {"reloads_valid", expression.reloads_valid}, {"consumed", consumed}};
}

void AssessJoin(Json& report, const Example& example, const Source& source) {
  auto& metrics = report["metrics"];
  if (example.join == AddressJoin::kDifferent) {
    // A field used to choose a pointer can still have a local layout.
    // Neither that load nor a register role proves a fixed call argument.
    const bool forwarded = std::ranges::any_of(source.parameter_layouts, [](const auto& layout) {
      return layout.through_call || layout.combined;
    });
    report["unexpected_arguments"] = source.address_arguments.size();
    metrics["join_conflict_rejected"] = Score{source.address_arguments.empty() &&
        source.address_steps.empty() && !forwarded, 1}.Report();
  } else {
    const bool local = example.join == AddressJoin::kLocal;
    const auto exact = [&](const char* name, std::size_t count) {
      return metrics.at(name) == Score{count, count}.Report();
    };
    const bool evidence = local
        ? exact("field_accesses", example.accesses.size()) && exact("address_directions", 1) &&
          source.address_fields.size() == example.accesses.size() &&
          std::ranges::all_of(source.address_fields, [](const auto& field) {
            return !field.index.width && field.loads == 1 && !field.stores;
          })
        : exact("address_arguments", 1) && exact("address_steps", 1);
    metrics["join_layouts"] = Score{exact("parameter_layouts", 1) && evidence, 1}.Report();
  }
}

Json Lexical(string_view text, bool helper, std::vector<string_view>* read_calls = nullptr) {
  LexicalCounts body, wrapper;
  auto numbered = [](string_view name, string_view prefix) {
    return name.starts_with(prefix) && name.size() > prefix.size() &&
           name.find_first_not_of("0123456789", prefix.size()) == name.npos;
  };
  bool adapter = false;
  bool previous_register = false;
  unsigned temporary_array_depth = 0;
  unsigned record_depth = 0;
  unsigned depth = 0;
  string_view older, previous;
  while (!text.empty()) {
    const auto token = NextToken(text);
    const bool state_register = depth && older == "s" && previous == "." && numbered(token, "x");
    if (token == "{") {
      if (depth && (numbered(previous, "array") || numbered(previous, "record") ||
                    (older == ">" && numbered(previous, "field")) ||
                    numbered(previous, "elements") || numbered(previous, "pointee") ||
                    (older == ">" && (numbered(previous, "entries") || numbered(previous, "container"))) ||
                    (numbered(older, "Element") && numbered(previous, "item"))))
        ++(adapter ? wrapper : body).views;
      // A child declaration replaces an existing scalar local, even
      // though the guest address is initialized with braces.
      if (depth && older == ">" && (numbered(previous, "child") || numbered(previous, "stack_")))
        ++(adapter ? wrapper : body).declarations;
      // Named and anonymous record fields are never scalar locals. A
      // declaration of an instance has its type and variable before '{'.
      if (!record_depth && (previous == "struct" || older == "struct"))
        record_depth = depth + 1;
      ++depth;
    } else if (token == "}") {
      if (depth == record_depth) record_depth = 0;
      if (temporary_array_depth && depth == temporary_array_depth) {
        auto suffix = text;
        (adapter ? wrapper : body).subscripts += NextToken(suffix) == "[";
        temporary_array_depth = 0;
      }
      if (depth && --depth == 0) adapter = helper;
    } else if (depth) {
      auto& counts = adapter ? wrapper : body;
      // An inline AddressArray<stride>{local}[index] has neither a
      // declaration nor an arrayN identifier. Count only its own braces.
      if (token == "AddressArray") {
        auto suffix = text;
        if (NextToken(suffix) == "<" && !NextToken(suffix).empty() && NextToken(suffix) == ">" &&
            NextToken(suffix) == "{") {
          ++counts.views;
          temporary_array_depth = depth + 1;
        }
      }
      counts.jumps += token == "goto";
      counts.registers += state_register;
      // The backend writes directly with '='. NextToken consumes one
      // punctuation character, so exclude the first half of '=='. Even a
      // reference argument is a lexical read here, regardless of the callee.
      counts.register_writes += previous_register && token == "=" && !text.starts_with('=');
      counts.aliases += numbered(token, "inout");
      counts.fields += previous == "." && numbered(token, "field_") &&
                       (numbered(older, "record") || numbered(older, "child_") ||
                        numbered(older, "pointee") || numbered(older, "item"));
      counts.subscripts += token == "[" && (numbered(previous, "array") || numbered(previous, "elements"));
      // A declaration starts with the state type. Only an invocation
      // passes the live state as the first actual argument.
      if (token == "s" && previous == "(") {
        counts.adapters += numbered(older, "function_");
        counts.effects += numbered(older, "effect_");
        if (!adapter && read_calls && (numbered(older, "read_") || numbered(older, "effect_") ||
                                       numbered(older, "function_")))
          read_calls->push_back(older);
      }
      const bool type = older == "u32" || older == "u64" || older == "auto" || older == "bool" ||
                        older == "int32_t" || older == "int64_t" || older == "uint32_t" ||
                        older == "uint64_t" || older == "uint8_t" || older == "uint16_t";
      if (!record_depth && type && !previous.empty() && Identifier(previous.front()) &&
          (token == "=" || token == ";")) {
        // A saved subscript remains an address view when the element
        // type moves from the local declaration to the array itself.
        auto rhs = text;
        if (older == "auto" && token == "=" &&
            ((numbered(previous, "item") && numbered(NextToken(rhs), "elements")) ||
             (numbered(previous, "record") && numbered(NextToken(rhs), "array"))) &&
            NextToken(rhs) == "[")
          ++counts.views;
        else
          ++counts.declarations;
      }
    }
    previous_register = state_register;
    older = previous;
    previous = token;
  }
  return {{"body", body.Report()}, {"wrapper", wrapper.Report()}};
}

void ScoreIntegerUses(Json& report, const string& key, const string& precision_key,
                      std::span<const IntegerUse> expected, std::span<const IntegerUse> observed) {
  Score coverage, published;
  auto entries = Json::array();
  auto record = [&](const IntegerUse& use, bool wanted, bool actual) {
    entries.push_back({{"slot", use.slot}, {"bits", use.bits}, {"signed", use.is_signed},
                       {"expected", wanted}, {"observed", actual}});
  };
  for (const auto& use : observed) {
    const bool wanted = std::ranges::find(expected, use) != expected.end();
    published.Observe(wanted && std::ranges::count(observed, use) == 1);
    record(use, wanted, true);
  }
  for (const auto& use : expected) {
    const bool actual = std::ranges::find(observed, use) != observed.end();
    coverage.Observe(actual);
    if (!actual) record(use, true, false);
  }
  report[key] = std::move(entries);
  report["metrics"][key] = coverage.Report();
  report["metrics"][precision_key] = published.Report();
}

std::vector<IntegerUse> Interpretations(std::span<const abcd::artifact::IntegerParameterUse> rows) {
  std::vector<IntegerUse> observed;
  for (const auto& row : rows) {
    cli_fixture::Require(row.signed_use || row.unsigned_use, "empty integer use");
    if (row.signed_use) observed.push_back({row.slot, row.bits, true});
    if (row.unsigned_use) observed.push_back({row.slot, row.bits, false});
  }
  return observed;
}

void AssessIntegerUses(Json& report, const Example& example, const Source& source,
                       std::span<const IntegerUse> machine_uses,
                       std::span<const IntegerUse> forwarded_machine_uses = {}) {
  const auto observed = Interpretations(source.integer_parameter_uses);
  ScoreIntegerUses(report, "integer_uses", "published_integer_uses", example.integer_uses, observed);
  ScoreIntegerUses(report, "machine_integer_uses", "machine_published_integer_uses", machine_uses, observed);
  cli_fixture::Require(std::ranges::is_sorted(source.forwarded_integer_uses, {}, [](const auto& row) {
    return std::pair{row.slot, row.bits};
  }), "unsorted forwarded integer uses");
  const auto forwarded = Interpretations(source.forwarded_integer_uses);
  const auto expected = example.product_call ? example.product_call->Uses() : std::vector<IntegerUse>{};
  std::vector<IntegerUse> factors;
  const auto roles = source.forwarded_product_inputs;
  for (auto mask = roles.Slots(); mask; mask &= mask - 1) {
    const auto slot = static_cast<unsigned>(std::countr_zero(mask));
    if (roles.signed_inputs & (1u << slot)) factors.push_back({slot, 64, true});
    if (roles.unsigned_inputs & (1u << slot)) factors.push_back({slot, 64, false});
  }
  ScoreIntegerUses(report, "forwarded_product_inputs", "published_forwarded_product_inputs", expected, factors);
  ScoreIntegerUses(report, "forwarded_integer_uses", "published_forwarded_integer_uses", expected, forwarded);
  ScoreIntegerUses(report, "machine_forwarded_integer_uses", "machine_published_forwarded_integer_uses",
                   forwarded_machine_uses, forwarded);
}

void AssessHighProductResult(Json& report, const Example& example, const Source& source) {
  const auto& expected = example.high_product_result;
  const auto& observed = source.high_product_result;
  // Compare the published order as well as the pair. Sorting here would
  // hide a noncanonical publication when the machine operands are reversed.
  const bool match = expected && observed && expected->first == observed->first &&
                     expected->second == observed->second && expected->is_signed == observed->is_signed;
  Score coverage, published;
  if (expected) coverage.Observe(match);
  if (observed) published.Observe(match);
  const string key = example.product_call ? "forwarded_high_product_results" : "high_product_results";
  report["metrics"][key] = coverage.Report();
  report["metrics"]["published_" + key] = published.Report();
  if (!expected && !observed) return;
  auto describe = [](const auto& product) -> Json {
    if (!product) return nullptr;
    return {{"first", product->first}, {"second", product->second}, {"signed", product->is_signed}};
  };
  report["high_product_result"] = {{"expected", describe(expected)}, {"observed", describe(observed)}};
}

void CheckAddressStepScoring() {
  using cli_fixture::Require;
  Example caller{"caller", "member_call", "", {Type::kPointer, Type::kU32}, Type::kU64};
  caller.read_argument = ReadArgument{0, 0, 8, 16, {{0, 64, true, false}}, 0, 0, "callee"};
  const auto members = std::make_shared<const AddressMembers>(caller.read_argument->members);
  Source callee{}, source{};
  callee.load_result = 0;
  callee.load_bits = 64;
  callee.parameter_layouts.push_back({0, 0, {}, members, false});
  const CallTarget target{7, false, 20, false, &callee};
  const AddressIndex index{1, 32, false, 16};
  source.address_arguments.push_back({20, 0, 0, 8, index, true, false, false});
  source.address_steps.push_back({0, 7});
  source.parameter_layouts.push_back({0, 8, index, members, true});
  const string entry = "u64 f(RegisterState& s, u64 address0, u32 index1) {";
  const string element = "const abcd::native::AddressArray<16> array0{address0};"
                         "const u64 element4_address = array0[index1];";
  const string member = "const u64 member_8_address5 = element4_address + 8ull;";
  const string invoke = "return read_7(s, member_8_address5);}";
  auto check = [&](string_view key, Score expected) {
    const auto report = Assess(caller, source, target);
    Require(report.at("metrics").at(key) == expected.Report(), string(key) + ": " + report.dump());
  };
  source.text = entry + element + member + invoke;
  check("address_steps", {1, 1});
  check("element_arguments", {1, 1});
  check("member_arguments", {1, 1});
  source.address_steps.front().target = 8;
  check("published_address_steps", {0, 1});
  source.address_steps.front() = {1, 7};
  check("address_steps", {0, 1});
  source.address_steps.front() = {0, 7};
  source.address_arguments.front().offset = 16;
  check("address_steps", {0, 1});
  source.address_arguments.front().offset = 20;
  callee.parameter_layouts.front().displacement = 8;
  check("address_steps", {0, 1});
  callee.parameter_layouts.front().displacement = 0;
  source.address_steps.push_back({0, 7});
  check("published_address_steps", {0, 2});
  source.address_steps.pop_back();
  source.text = entry + element + member + "s.x0 = member_8_address5; u64 read_7(RegisterState&,u64);"
                "/* read_7(s, member_8_address5); */ return read_7(s, s.x0);}";
  check("member_definitions", {1, 1});
  check("member_arguments", {0, 1});
  source.text = entry + element + member + "return read_8(s, member_8_address5);}";
  check("address_call_arguments", {0, 1});
  source.text = entry + element + "const u64 member_8_address5 = element4_address + 16ull;" + invoke;
  check("member_definitions", {0, 1});
  source.text = entry + "const u64 element4_address = abcd::native::AddressArray<32>{address0}[index1];" +
                member + invoke;
  check("element_definitions", {0, 1});

  const string reloads = entry +
      "s.store_le<64>(stack_24_address,address0,true,false);"
      "s.store_le<32>(stack_28_address,index1,true,false);"
      "const u64 stack_24_value6 = s.load_le<64>(stack_24_address,true,false);"
      "const u32 stack_28_value7 = u32(s.load_le<32>(stack_28_address,true,false));";
  source.text = reloads +
      "const u64 element8_address = abcd::native::AddressArray<16>{stack_24_value6}[u64(stack_28_value7)];"
      "const u64 member_8_address9 = element8_address + 8ull; return read_7(s, member_8_address9);}";
  check("element_arguments", {1, 1});
  const auto consume = source.text.substr(reloads.size());
  const auto cells = entry +
      "const abcd::native::GuestFrameSlot<64> stack_24{s.sp-24ull};"
      "const abcd::native::GuestFrameSlot<32> stack_28{s.sp-28ull};"
      "stack_24.store_le(s,address0);stack_28.store_le(s,u32(index1));"
      "const u64 stack_24_value6=stack_24.load_le(s);";
  source.text = cells + "const u32 stack_28_value7=u32(stack_28.load_le(s));" + consume;
  check("element_arguments", {1, 1});
  source.text = cells + "const u32 stack_28_value7=u32(stack_24.load_le(s));" + consume;
  check("element_arguments", {0, 1});
  source.text = reloads + element + member + invoke;
  check("element_arguments", {0, 1});
  source.text = entry + "const abcd::native::AddressArray<16> array0{address0};"
                       "const u32 value2 = index1; const u64 element4_address = array0[u64(value2)];" +
                member + invoke;
  check("element_arguments", {1, 1});

  // The same ultimate layout can belong entirely to the next call.
  caller.read_argument = ReadArgument{0, 0, 0, 0, *members, 8, 16, "callee"};
  source.address_arguments.front() = {20, 0, 0, 0, {}, true, false, true};
  callee.parameter_layouts = source.parameter_layouts;
  callee.load_result.reset();
  callee.stateful.result_bits = 64;
  source.text = entry + "{u64 effect_7(RegisterState&, u64, u32); return effect_7(s, address0, index1);}}";
  check("address_steps", {1, 1});
  check("address_passthrough", {1, 1});
  source.text = entry + element + member + "return effect_7(s, address0, index1);}";
  check("address_passthrough", {0, 1});
}

void CheckGuestArrayScoring() {
  Example example{"probe", "array", "", {Type::kPointer, Type::kU32}, Type::kU32, 0, {{0, 32, 0, 4}}};
  Source source{};
  source.address_arrays = source.scalar_arrays = 1;
  source.indexed_accesses.push_back({0, 0, 0, 32, {1, 32, false, 4}});
  const string headers = "#include \"abcd/native/address_array.h\"\n#include \"abcd/native/guest_field.h\"\n";
  const string entry = headers + "u32 read_2(RegisterState& s, const u64 address0, const u32 index1) {";
  const string view = "const abcd::native::GuestArray<32> array0{address0};";
  const string load = "return u32(array0[index1].load_le(s));}";
  const string body = entry + view + load;
  auto check = [&](const string& text, bool expected) {
    Json row;
    InspectGuestFields(row, example, text, {}, &source);
    const auto& metrics = row.at("metrics");
    cli_fixture::Require(metrics.at("guest_arrays") == Score{expected, 1}.Report() &&
        (!expected || (metrics.at("published_guest_arrays") == Score{1, 1}.Report() &&
                       metrics.at("published_scalar_array_slots") == Score{1, 1}.Report() &&
                       metrics.at("published_guest_field_headers") == Score{0, 0}.Report())),
        text + row.dump());
  };
  check(body, true);
  check(headers + "void f(RegisterState& s) {const u64 address0 = s.x0; const u64 index1 = s.x1;" +
        view + "s.x0 = array0[u64(u32(index1))].load_le(s);}", true);
  auto reject = [&](string_view from, string_view to) {
    auto changed = body;
    changed.replace(changed.find(from), from.size(), to);
    check(changed, false);
  };
  reject(headers, "");
  reject(headers, "#include \"abcd/native/guest_field.h\"\n#include \"abcd/native/address_array.h\"\n");
  reject(headers, headers + headers);
  reject("GuestArray<32>", "GuestArray<64>");
  reject("{address0}", "{address1}");
  reject("[index1]", "[index2]");
  reject("u32 index1", "u64 index1");
  reject("load_le(s)", "address");
  reject("load_le(s)", "load_be(s)");
  reject("load_le(s)", "load_le(other)");
  reject("load_le(s)", "load_signed_le<64>(s)");
  check(entry + view + "array0[index1].load_le(s);" + load, false);
  check(entry + view + "return 0;} void adapter() {" + load, false);
  source.address_arrays = 0;
  check(body, false);
  source.address_arrays = 1;
  source.scalar_arrays = 0;
  check(body, false);
  source.scalar_arrays = 2;
  check(body, false);
  source.scalar_arrays = 1;
  source.indexed_accesses.front().index.sign = true;
  check(body, false);
  source.indexed_accesses.front().index.sign = false;
  source.indexed_accesses.front().index.coefficient = 8;
  check(body, false);
  source.indexed_accesses.front().index.coefficient = 4;
  example.accesses.front().signed_result = 64;
  check(body, false);
  check(entry + view + "return array0[index1].load_signed_le<64>(s);}", true);
  example.accesses.front().signed_result = 0;
  example.accesses.front().write = true;
  check(body, false);
  check(entry + view + "array0[index1].store_le(s, 1u); return 0;}", true);
  const auto counts = Lexical(body, true).at("body");
  cli_fixture::Require(counts.at("address_views") == 1 && counts.at("array_subscripts") == 1 &&
                       counts.at("field_references") == 0 && counts.at("local_declarations") == 0,
                       "scalar array counted as a record or scalar local");
}

void CheckScalarFieldScoring() {
  using cli_fixture::Require;
  Example example{"probe", "member_uses", "", {Type::kPointer, Type::kU32}, Type::kU32, 0,
                  {{0, 8, 4}, {0, 8, 4, 0, true}}};
  example.mutation = FieldMutation::kXor;
  Source source{};
  source.addresses = {1, 1, 0};
  source.scalar_fields = 1;
  auto layout = [&] {
    source.parameter_layouts = {{0, 0, {}, std::make_shared<const AddressMembers>(
        member_uses::Expected(example)), example.Combined(), example.Combined()}};
  };
  layout();
  const string header = "#include \"abcd/native/guest_field.h\"\n";
  const string entry = header + "u32 f(RegisterState& s, const u64 address0, const u32 input1) {";
  const string view = "const abcd::native::GuestField<8> field0{address0 + 4ull};";
  const string load = "const u32 value = u32(field0.load_le(s));";
  const string store = "field0.store_le(s, value ^ input1);";
  const string body = entry + view + load + store + "return value;}";
  auto check = [&](const string& text, Score wanted) {
    Json row;
    InspectGuestFields(row, example, text, {}, &source);
    const auto& metrics = row.at("metrics");
    Require(metrics.at("guest_scalar_fields") == wanted.Report(), text + row.dump());
    if (wanted.matched) {
      for (const auto* key : {"published_guest_scalar_fields", "published_scalar_field_slots"})
        Require(metrics.at(key) == wanted.Report(), row.dump());
      Require(!row.contains("guest_field_view") && !row.contains("field_operations"), row.dump());
      for (const auto* key : {"published_guest_field_headers", "published_guest_fields",
                              "guest_field_records", "published_guest_field_records",
                              "guest_field_loads", "guest_field_stores", "published_guest_field_methods"})
        Require(metrics.at(key) == Score{}.Report(), row.dump());
    }
  };
  check(body, {1, 1});
  const auto counts = Lexical(body, true).at("body");
  Require(counts.at("address_views") == 1 && counts.at("field_references") == 0 &&
          counts.at("local_declarations") == 1, "standalone scalar field counted as a record member");
  auto reject = [&](string_view from, string_view to) {
    auto changed = body;
    changed.replace(changed.find(from), from.size(), to);
    check(changed, {0, 1});
  };
  reject(header, "");
  reject("GuestField<8>", "GuestField<16>");
  reject("address0 + 4ull", "address1 + 4ull");
  reject("4ull", "5ull");
  reject("load_le(s)", "load_signed_le<32>(s)");
  reject("store_le(s,", "store_le(other,");
  reject(store, "");
  reject(store, store + store);
  reject(view, view + view);
  reject(load + store, store + load);
  reject(load, "/* field0.load_le(s) */ const u32 value = 0;");
  check(entry + "const struct { abcd::native::GuestField<8> field_4; } record0{{address0 + 4ull}};"
        "const u32 value = record0.field_4.load_le(s);record0.field_4.store_le(s, value);return value;}",
        {0, 1});
  check(entry + view + load + "return value;} void adapter() {" + store + "}", {0, 1});
  source.scalar_fields = 2;
  check(body, {0, 1});
  source.scalar_fields = 1;
  source.parameter_layouts.front().displacement = 4;
  check(body, {0, 1});
  source.parameter_layouts.clear();
  check(body, {0, 1});

  // A checked body's address snapshot is local to execute, not the outer wrapper.
  example.combined_members = member_uses::Local(example);
  layout();
  const string checked = header + "bool checked_function_1(RegisterState& s) {"
      "const auto execute = [](RegisterState& s) {const u64 address0 = s.x0;";
  check(checked + view + load + "field0.store_le(s, value ^ s.x1);};execute(s);return true;}", {1, 1});
  check(checked + view + load + "};execute(s);" + store + "return true;}", {0, 1});
  example.accesses.erase(example.accesses.begin());
  check(body, {0, 0});  // Only the callee reads the byte.
  example.combined_members.clear();
  example.accesses = {{0, 16, 0, 0, false, 32}, {0, 16, 0, 0, true}};
  layout();
  check(entry + "const abcd::native::GuestField<16> field0{address0};"
        "const u32 value = field0.load_signed_le<32>(s);" + store + "return value;}", {1, 1});
}

void CheckGuestFieldScoring() {
  Example example{"probe", "fields", "", {Type::kPointer}, Type::kU64, 0,
                  {{0, 32, 0}, {0, 64, 8}}};
  const string header = "#include \"abcd/native/guest_field.h\"\n";
  const string entry = "u64 f(RegisterState& s, const u64 address0) {";
  const string fields = "const struct { abcd::native::GuestField<32> field_0;"
                        "abcd::native::GuestField<64> field_8; } record0";
  const string view = fields + "{{address0}, {address0 + 8ull}};";
  const string first = "const u32 value1 = record0.field_0.load_le(s);";
  const string second = "return value1 + record0.field_8.load_le(s);}";
  const string body = entry + view + first + second;
  {
    Example pair{"pair", "fields", "", {Type::kPointer, Type::kPointer}, Type::kU64, 0,
                 {{0, 32, 0}, {0, 64, 8}, {1, 32, 0}, {1, 64, 8}}};
    const string shared = header + "u64 f(RegisterState& s, const u64 address0, const u64 address1) {"
        "struct InputRecord0 { u64 address; abcd::native::GuestField<32> field_0{address};"
        "abcd::native::GuestField<64> field_8{address + 8ull}; };"
        "const InputRecord0 record0{address0}; const InputRecord0 record1{";
    for (bool correct : {true, false}) {
      Json result;
      InspectGuestFields(result, pair, shared + (correct ? "address1" : "address0") + "};}", {});
      const auto& metrics = result.at("metrics");
      cli_fixture::Require(metrics.at("guest_field_records") == Score{correct ? 2u : 1u, 2}.Report() &&
          metrics.at("published_guest_fields") == Score{correct ? 4u : 2u, 4}.Report(), result.dump());
    }
  }
  auto check = [&](const string& text, const char* key, Score expected, const Source* facts = nullptr) {
    Json row;
    InspectGuestFields(row, example, text, {}, facts);
    cli_fixture::Require(row.at("metrics").at(key) == expected.Report(), string(key) + ": " + row.dump());
  };
  for (const auto* key : {"guest_field_headers", "published_guest_field_headers",
                          "guest_field_records", "published_guest_field_records"})
    check(header + body, key, {1, 1});
  for (const auto* key : {"guest_field_widths", "guest_field_origins", "published_guest_fields",
                          "guest_field_loads", "published_guest_field_methods"})
    check(header + body, key, {2, 2});
  Source calls{};
  const auto members = std::make_shared<const AddressMembers>(
      AddressMembers{{0, 32, true, false}, {8, 64, true, false}});
  calls.local_address_uses = {{16, 24, 3, abcd::artifact::ParameterLayout{0, 0, {}, members, false}}};
  calls.call_pointee_layouts = {{{16}, {0}, members, {}}};
  const string argument = "struct CallRecord5 { u64 address;"
      "abcd::native::GuestField<32> field_0{address};"
      "abcd::native::GuestField<64> field_8{address + 8ull}; };"
      "const u64 loaded_address5 = s.load_le<64>(address0, false, true);"
      "const CallRecord5 pointee5{loaded_address5}; s.x0 = effect_3(s, pointee5.address);";
  const string mixed = header + entry + argument + view + first + second;
  check(mixed, "published_guest_fields", {2, 2}, &calls);
  check(mixed, "published_guest_field_headers", {1, 1}, &calls);
  check(entry + argument + view + first + second, "guest_field_headers", {0, 1}, &calls);
  auto damaged = mixed;
  damaged.replace(damaged.rfind("<32>"), 4, "<64>");
  check(damaged, "published_guest_fields", {1, 2}, &calls);
  check("", "guest_field_loads", {0, 2});
  check("//" + header + body, "guest_field_headers", {0, 1});
  check(header + header + body, "published_guest_field_headers", {0, 2});
  check(header + entry + "const struct { u64 field_0, field_8; } record0{address0,address0+8ull};" +
        first + second, "guest_field_records", {0, 1});
  example.accesses.front().bits = 64;
  check(header + entry + "const struct {abcd::native::GuestField<64> field_0, field_8;}"
        "record0{{address0},{address0+8ull}};" + first + second, "guest_field_records", {0, 1});
  example.accesses.front().bits = 32;
  auto wrong = body;
  wrong.replace(wrong.find("<32>"), 4, "<64>");
  check(header + wrong, "guest_field_widths", {1, 2});
  check(header + entry + fields + "{{address0},{address1+8ull}};" + first + second,
        "guest_field_origins", {1, 2});
  check(header + entry + fields + "{{address0},{address0+4ull}};" + first + second,
        "guest_field_loads", {1, 2});
  check(header + entry + fields + "{{address0},{address0+8ull}};" + first +
        "return record0.field_8.load_le(s) + record0.field_0.address;", "guest_field_loads", {2, 2});
  const string before = header + entry + view + first;
  for (const auto* use : {"address /* record0.field_8.load_le(s) */", "load_be(s)",
                          "load_le(other)", "load_le(s,false,true)"})
    check(before + "return record0.field_8." + use + ";}", "guest_field_loads", {1, 2});
  check(before + "record0.field_0.load_le(s);" + second, "published_guest_field_methods", {1, 3});
  check(before + "return value1;} void adapter(){record0.field_8.load_le(s);}",
        "guest_field_loads", {1, 2});
  example.accesses.back().write = true;
  check(before + "record0.field_8.store_le(s,u64(value1));return value1;}", "guest_field_stores", {1, 1});
  check(before + "record0.field_8.store_le(s,value1,false,true);return value1;}", "guest_field_stores", {0, 1});
  check(before + second, "guest_field_stores", {0, 1});

  example.accesses.front().signed_result = 64;
  auto signed_read = [&](const string& method, std::size_t matched) {
    check(header + entry + view + "return record0.field_0." + method + ";}",
          "guest_field_loads", {matched, 1});
  };
  signed_read("load_signed_le<64>(s)", 1);
  for (const auto* bad : {"load_le(s)", "load_signed_le<32>(s)", "load_signed_be<64>(s)",
                          "load_signed_le<64>(other)", "load_signed_le<64>(s,true)"})
    signed_read(bad, 0);
  example.accesses.front().signed_result = 0;

  example.accesses.back().write = false;
  example.inputs.push_back(Type::kU32);
  for (auto& access : example.accesses) access.stride = 16;
  const string array_header = "#include \"abcd/native/address_array.h\"\n";
  const string indexed = "u64 f(RegisterState& s, const u64 address0, const u32 index1) {"
                         "const abcd::native::AddressArray<16> array0{address0};"
                         "const u64 element0_address = array0[index1];" +
                         fields + "{{element0_address},{element0_address+8ull}};" + first + second;
  check(array_header + header + indexed, "guest_field_headers", {1, 1});
  check(header + array_header + indexed, "guest_field_headers", {0, 1});
  check(array_header + header + indexed, "guest_field_origins", {2, 2});
  wrong = indexed;
  wrong.replace(wrong.find("[index1]"), 8, "[index2]");
  check(array_header + header + wrong, "guest_field_origins", {0, 2});
  wrong.replace(wrong.find("[index2]"), 8, "[u64(u32(index1))]");
  check(array_header + header + wrong, "guest_field_origins", {2, 2});
  wrong = indexed;
  wrong.replace(wrong.find("<16>"), 4, "<32>");
  check(array_header + header + wrong, "guest_field_origins", {0, 2});

  const string typed_entry = array_header + header +
      "u64 f(RegisterState& s, const u64 address0, const u32 index1) {";
  const string element = "struct InputElement0 {u64 address;"
      "abcd::native::GuestField<32> field_0{address};"
      "abcd::native::GuestField<64> field_8{address + 8ull};};";
  const string array = "const abcd::native::AddressArray<16, InputElement0> array0{address0};";
  const string selection = "const auto record0 = array0[index1];";
  const string typed = typed_entry + element + array + selection + first + second;
  check(typed, "published_guest_field_records", {1, 1});
  check(typed, "published_guest_fields", {2, 2});
  check(typed, "published_guest_field_methods", {2, 2});
  auto changed = [&](string_view old, string_view replacement) {
    string text = typed;
    return text.replace(text.find(old), old.size(), replacement);
  };
  check(changed("[index1]", "[u64(u32(index1))]"), "guest_field_loads", {2, 2});
  check(changed("u32 index1", "u64 index1"), "guest_field_origins", {0, 2});
  check(changed("<32>", "<64>"), "guest_field_widths", {1, 2});
  check(changed("address + 8ull", "address0 + 8ull"), "guest_field_origins", {1, 2});
  check(changed("struct InputElement0", "struct InputElement1"), "guest_field_records", {0, 1});
  check(changed("<16, InputElement0>", "<16, InputElement1>"), "guest_field_origins", {0, 2});
  check(changed("<16,", "<32,"), "guest_field_origins", {0, 2});
  check(changed("{address0}", "{address1}"), "guest_field_origins", {0, 2});
  check(changed("array0[index1]", "array1[index1]"), "guest_field_origins", {0, 2});
  check(changed("[index1]", "[index2]"), "guest_field_origins", {0, 2});
  check(typed_entry + array + element + selection + first + second, "guest_field_records", {0, 1});
  check(typed_entry + first + element + array + selection + second, "guest_field_loads", {1, 2});
  check(typed_entry + "{" + element + array + selection + "}" + first + second, "guest_field_loads", {0, 2});

  example.accesses = {{0, 32, 0}};
  check(header + entry + "const struct {abcd::native::GuestField<32> field_0;}"
        "record0{{address0}};" + first + "return value1;}", "guest_field_records", {1, 1});
  example.accesses.clear();
  check(header + body, "published_guest_field_headers", {0, 1});
  check(header + body, "published_guest_field_records", {0, 1});
  check(header + body, "published_guest_fields", {0, 2});
  check(header + body, "published_guest_field_methods", {0, 2});
  const string isolated = header + entry + argument + "return s.x0;}";
  check(isolated, "published_guest_fields", {0, 0}, &calls);
  check(isolated, "published_guest_field_headers", {0, 0}, &calls);
  check(isolated, "published_guest_fields", {0, 2});
  check(isolated, "published_guest_field_headers", {0, 1});
  check(header + isolated, "published_guest_field_headers", {0, 2}, &calls);
  check(isolated + "GuestField<32> extra;", "published_guest_fields", {0, 1}, &calls);
  damaged = isolated;
  damaged.replace(damaged.find("8ull"), 4, "4ull");
  check(damaged, "published_guest_fields", {0, 2}, &calls);
  damaged = isolated;
  damaged.replace(damaged.find("pointee5.address"), 16, "loaded_address5");
  check(damaged, "published_guest_field_headers", {0, 1}, &calls);
  calls.call_pointee_layouts.front().arguments = {1};
  check(isolated, "published_guest_fields", {0, 2}, &calls);
  calls.call_pointee_layouts.front().arguments = {0};
  calls.local_dereferences.push_back({16, 20, {0, 32, true, false}});
  check(isolated, "published_guest_fields", {0, 2}, &calls);
}

void CheckSubobjectScoring() {
  using cli_fixture::Require;
  using subobjects::Nest;
  const auto nested = Nest({{0, 16, 32, 1, 3}, {0, 8, 32, 0, 4}, {0, 8, 32, 0, 4}});
  Require(nested.size() == 2 && !nested.front().parent && nested.back().parent == 0,
          "equal ends must nest, identical windows must merge");
  Require(Nest({{0, 8, 24, 0, 2}, {0, 8, 32, 0, 3}}).empty(), "ambiguous start retained");
  const auto crossed = Nest({{0, 8, 32, 0, 5}, {0, 12, 24, 1, 2}, {0, 16, 28, 2, 2},
                             {0, 32, 48, 5, 2}, {1, 8, 32, 0, 2}});
  Require(crossed.size() == 3 && crossed[0].begin == 8 && crossed[1].begin == 32 &&
          crossed[2].base == 1, "crossing children must preserve an independent enclosing call");
  Require(Nest({{0, 8, 32, 0, 5}, {0, 12, 24, 1, 2}, {0, 16, 28, 2, 2},
                {0, 24, 36, 4, 2}}).empty(), "extended conflict must revoke the enclosing view");

  Example example{"probe", "combined_layout", "", {Type::kPointer}, Type::kU64, 1,
                  {{0, 64, 0}, {0, 32, 8}, {0, 32, 12}}};
  example.combined_members = {{0, 64, true, false}, {8, 32, true, false},
                              {12, 32, true, false}, {16, 64, true, false}};
  example.read_argument = ReadArgument{0, 0, 8, 0, {{0, 32, true, false}, {8, 64, true, false}}};
  const auto forest = subobjects::Expected(example);
  Require(forest.size() == 1 && forest[0].first == 1 && forest[0].count == 3, "lost sparse window");
  example.read_argument->stride = 32;
  Require(subobjects::Expected(example).empty(), "different element positions merged");
  example.read_argument->stride = 0;
  const string header = "#include \"abcd/native/guest_field.h\"\n";
  const string entry = "u64 f(RegisterState& s, const u64 address0){";
  const string view = "const struct {abcd::native::GuestField<64> field_0;"
      "struct {u64 address;abcd::native::GuestField<32> field_0;} child_8;"
      "abcd::native::GuestField<32> field_12;} record0{{address0},"
      "{address0+8ull,{address0+8ull}},{address0+12ull}};";
  const string loads = "return record0.field_0.load_le(s) + record0.child_8.field_0.load_le(s)"
                       " + record0.field_12.load_le(s);}";
  Json row{{"optimization", "-O2"}};
  auto declarations = InspectGuestFields(row, example, header + entry + view + loads, forest);
  Require(declarations.published == 1 && declarations.verified.contains("record0.child_8.address") &&
          row.at("metrics").at("guest_field_loads") == Score{3, 3}.Report(), row.dump());
  const auto lexical = Lexical(entry + view + loads, false).at("body");
  Require(lexical.at("field_references") == 3 && lexical.at("local_declarations") == 0 &&
          lexical.at("address_views") == 1, "nested view changed lexical counts");
  Json wrong;
  InspectGuestFields(wrong, example, header + entry + view +
      "return record0.field_0.load_le(s)+record0.field_8.load_le(s)+record0.child_8.field_4.load_le(s);}",
      forest);
  Require(wrong.at("metrics").at("guest_field_loads") == Score{1, 3}.Report(),
          "flat alias or unobserved child field credited");
  auto bad = view;
  bad.replace(bad.find("address0+8ull"), 13, "address0+4ull");
  Require(InspectGuestFields(wrong, example, header + entry + bad + loads, forest).verified.empty(),
          "wrong child initializer credited");

  auto indexed = example;
  indexed.inputs.push_back(Type::kU32);
  indexed.read_argument->stride = 32;
  for (auto& access : indexed.accesses) access.stride = 32;
  const auto windows = subobjects::Expected(indexed);
  const string typed = "#include \"abcd/native/address_array.h\"\n" + header +
      "u64 f(RegisterState& s, const u64 address0, const u32 index1){"
      "struct InputElement0 {u64 address;abcd::native::GuestField<64> field_0{address};"
      "struct {u64 address;abcd::native::GuestField<32> field_0{address};} child_8{address+8ull};"
      "abcd::native::GuestField<32> field_12{address+12ull};};"
      "const abcd::native::AddressArray<32, InputElement0> array0{address0};"
      "const auto record0=array0[index1];" + loads;
  Json report;
  const auto selected = InspectGuestFields(report, indexed, typed, windows);
  Require(selected.published == 1 && selected.verified.contains("record0.child_8.address") &&
          report.at("metrics").at("guest_field_loads") == Score{3, 3}.Report(), report.dump());
  const auto counts = Lexical(typed, false).at("body");
  Require(counts.at("address_views") == 2 && counts.at("field_references") == 3 &&
          counts.at("array_subscripts") == 1 && counts.at("local_declarations") == 0,
          "indexed record must count the array and its selection only");
  auto reject = [&](string_view from, string_view to) {
    string text = typed;
    text.replace(text.find(from), from.size(), to);
    Json failed;
    Require(InspectGuestFields(failed, indexed, text, windows).verified.empty(), text);
  };
  reject("field_0{address};} child_8", "field_0{address+8ull};} child_8");
  reject("child_8{address+8ull}", "child_8{address+4ull}");
  reject("array0[index1]", "array0[index2]");

  Source source{};
  source.subobjects.push_back({0, 8, 1, 3, std::nullopt, true});
  row["metrics"]["argument_layouts"] = row["metrics"]["address_steps"] = Score{1, 1}.Report();
  auto check = [&](const char* key, Score expected) {
    ScoreSubobjects(row, example, &source, forest, declarations);
    Require(row.at("metrics").at(key) == expected.Report(), string(key) + ": " + row.dump());
  };
  check("subobject_layouts", {1, 1});
  check("subobject_declarations", {1, 1});
  check("subobject_arguments", {0, 1});
  source.subobjects.front().parent = 0;
  check("subobject_layouts", {0, 1});
  source.subobjects.front().parent.reset();
  source.subobjects.front().rendered = false;
  check("subobject_render_flags", {0, 1});
  source.subobjects.front().member_count = 2;
  check("published_subobjects", {0, 1});
  source.subobjects.clear();
  check("subobject_layouts", {0, 1});

  // Preserve the exact same source member coordinates while moving the
  // argument into an existing field or ahead of an unrelated member.
  example.read_argument->displacement = 4;
  example.read_argument->callee_displacement = 4;
  Require(subobjects::Expected(example).empty(), "argument cuts a parent field");
  example.combined_members[0] = {4, 32, true, false};
  Require(subobjects::Expected(example).empty(), "unobserved leading field included");
  example.read_argument->displacement = 12;
  example.read_argument->callee_displacement = -4;
  Require(subobjects::Expected(example).empty(), "first child field precedes the argument");
  const auto high = std::numeric_limits<std::int64_t>::max() - 3;
  example.combined_members.back().displacement = high;
  example.read_argument->displacement = 8;
  example.read_argument->callee_displacement = 0;
  example.read_argument->members.back().displacement = high - 8;
  Require(subobjects::Expected(example).empty(), "overflowing field end credited");
}

void CheckInstanceScoring() {
  using cli_fixture::Require;
  {
    ReadArgument arg{3, 0, -8, 0};
    arg.members.push_back({12, 32, true, false});
    const Json subtract = Json::array({0xd1002003u, 0x14000000u});
    const Json add = Json::array({0x91002003u, 0x14000000u});
    Require(instances::Definition(subtract, 4, arg) == 0 && !instances::Definition(add, 4, arg) &&
                subobjects::FieldBaseType(arg) == "abcd::native::FieldBase<-8,12,32>",
            "negative caller displacement lost its sign");
    arg.displacement = 8;
    arg.callee_displacement = -16;
    Require(instances::Definition(add, 4, arg) == 0 && !instances::Definition(subtract, 4, arg) &&
                subobjects::FieldBaseType(arg) == "abcd::native::FieldBase<8,-4,32>",
            "negative downstream coordinate folded into caller address");
  }
  // A tail call may pass an unchanged scalar alongside the child address.
  // Neither a missing scalar nor another slot proves this source call.
  auto writer = [](const string& arguments) {
    ReadArgument arg{0, 0, 8, 0};
    arg.write = true;
    arg.trailing_input = 1;
    const string body = "u32 f(RegisterState& s,const u64 address0,const u32 input1){"
                        "const abcd::native::GuestSubobject<8> child1{address0};"
                        "s.x0=child1.address;return effect_4(s," + arguments + ");}";
    std::vector<string_view> tokens;
    string_view text = body;
    while (!text.empty()) tokens.push_back(NextToken(text));
    AddressExpression expression;
    expression.instance.type = "abcd::native::GuestSubobject<8>";
    expression.Inspect(tokens, arg, "effect_4");
    return expression.consumed;
  };
  Require(writer("child1.address,input1") && !writer("child1.address") &&
          !writer("child1.address,input2") && !writer("input1,child1.address"),
          "wrong forwarding of a scalar after a child address");
  Example example{"pair", "multiple_calls", "", {Type::kPointer, Type::kU32}, Type::kU64};
  const AddressMembers outer{{0, 64, true, false}, {16, 64, true, false}};
  const AddressMembers inner{{0, 32, true, false}, {8, 64, true, false}};
  example.read_pair = ReadPair{{
      ReadArgument{0, 0, 8, 32, outer, 0, 0, "outer"},
      ReadArgument{0, 0, 16, 32, inner, 0, 0, "inner"}},
      {{8, 64, true, false}, {16, 32, true, false}, {24, 64, true, false}}};
  const auto forest = subobjects::Expected(example);
  const string array = "#include \"abcd/native/address_array.h\"\n";
  const string header = "#include \"abcd/native/guest_subobject.h\"\n";
  const string entry = "u64 f(RegisterState& s,const u64 address0,const u32 index1){"
      "const abcd::native::AddressArray<32> array0{address0};"
      "const u64 element2_address=array0[index1];";
  const string first = "const abcd::native::GuestSubobject<8> child3{element2_address};"
      "s.x0=child3.address;const u64 value4=read_7(s,child3.address);";
  const string second = "const abcd::native::GuestSubobject<8,8> child5{element2_address};";
  const string mirror = "s.x0=child5.address;";
  const string call = "return effect_6(s,child5.address);}";
  const string before = array + header + entry + first;
  const string valid = before + second + mirror + call;
  const auto lexical = Lexical(valid, false).at("body");
  Require(lexical.at("address_views") == 1 && lexical.at("local_declarations") == 4 &&
          lexical.at("field_references") == 0, "address instances changed scalar local counts");

  Source source{};
  source.subobject_instances = {{8, 0, false}, {16, 1, false}};
  // MOV W8,W1; ADD X20,X0,X8,LSL #5; ADD X0,X20,#8; BL; ADD X0,X20,#16; BL.
  Json words = {0x2a0103e8u, 0x8b081414u, 0x91002280u, 0x94000010u, 0x91004280u, 0x94000020u};
  auto check = [&](const string& body, const char* key, Score score) {
    Json row{{"optimization", "-O2"}, {"linked_words", words}};
    string_view text = body;
    std::vector<string_view> tokens;
    while (!text.empty()) tokens.push_back(NextToken(text));
    for (std::size_t i = 0; i < 2; ++i) {
      row["expected_subobjects"].push_back({{"flag_match", true}, {"rendered", false}});
      row["expected_argument_layouts"].push_back({{"matched", true}, {"site", i ? 20 : 12}});
      const auto& arg = example.read_pair->calls[i];
      ReadPairExpression use(arg);
      use.instance.type = subobjects::InstanceType(forest, arg);
      use.Inspect(tokens, i ? "effect_6" : "read_7", false);
      row["assessment"]["read_arguments"].push_back({{"verified", use.Matched()},
          {"consumes_reload", use.consumes_reload}, {"instance", use.instance.Report()}});
    }
    const auto declarations = InspectGuestFields(row, example, body, forest);
    ScoreInstances(row, example, &source, forest, declarations.syntax);
    Require(row.at("metrics").at(key) == score.Report(), string(key) + ": " + row.dump());
  };
  for (const auto* key : {"instance_sites", "subobject_instances", "published_subobject_instances",
                          "instance_declarations", "published_instance_declarations", "instance_origins",
                          "instance_mirrors", "instance_calls"})
    check(valid, key, {2, 2});
  check(valid, "instance_headers", {1, 1});
  check(valid, "instance_memory_order", {1, 1});
  check(array + entry + first + second + mirror + call, "instance_headers", {0, 1});
  check(header + array + entry + first + second + mirror + call, "instance_headers", {0, 1});
  check(header + valid, "published_instance_headers", {0, 2});
  check(before + "s.x8=s.load_le<64>(s.sp,true,false);" + second + mirror + call,
        "instance_memory_order", {0, 1});
  check(array + header + entry + second + first + mirror + call, "instance_memory_order", {0, 1});
  check(before + "const abcd::native::GuestSubobject<16> child5{element2_address};" + mirror + call,
        "instance_calls", {1, 2});
  check(before + "const abcd::native::GuestSubobject<8,8> child5{address0};" + mirror + call,
        "instance_origins", {1, 2});
  check(before + "{" + second + "}" + mirror + call, "instance_calls", {1, 2});
  check(before + second + second + mirror + call, "instance_calls", {0, 2});
  check(before + second + call, "instance_calls", {1, 2});
  check(before + second + "s.x8=s.load_le<64>(s.sp,true,false);" + mirror + call, "instance_calls", {1, 2});
  check(before + second + mirror + "s.x0=address0;" + call, "instance_calls", {1, 2});
  check(before + second + mirror + "return effect_6(s,s.x0);}", "instance_calls", {1, 2});
  check(before + second + mirror + "return effect_6(s,child3.address);}", "instance_calls", {1, 2});
  check(before + second + mirror + "return effect_6(s,child5);}", "instance_calls", {1, 2});
  source.subobject_instances.back().view = 0;
  check(valid, "subobject_instances", {1, 2});
  source.subobject_instances.back() = {16, 1, true};
  check(valid, "subobject_instances", {1, 2});
  source.subobject_instances.back() = {12, 1, false};
  check(valid, "subobject_instances", {1, 2});
  source.subobject_instances.back() = {16, 1, false};
  std::ranges::reverse(source.subobject_instances);
  check(valid, "published_subobject_instances", {0, 2});
  words[4] = 0x11004280u;  // ADD W0,W20,#16 truncates the address.
  check(valid, "instance_sites", {1, 2});
  words[4] = 0x91002280u;
  check(valid, "instance_sites", {1, 2});
}

void CheckCombinedScoring() {
  Example caller{"caller", "combined_layout", "", {Type::kPointer, Type::kU32}, Type::kU64,
                 1, {{0, 64, 0, 32}}, true};
  caller.read_argument = ReadArgument{0, 0, 8, 32, {{0, 64, true, false}}, 8, 0, "callee"};
  caller.combined_members = {{0, 64, true, false}, {16, 64, true, false}};
  const AddressIndex index{1, 32, false, 32};
  Source callee{}, source{};
  callee.stateful.result_bits = 64;
  callee.parameter_layouts.push_back(
      {0, 8, {}, std::make_shared<const AddressMembers>(caller.read_argument->members), true});
  const CallTarget target{7, false, 20, false, &callee};
  source.addresses = {1, 0, 1};
  source.address_fields.push_back({0, 64, 0, 1, 0, index});
  source.indexed_accesses.push_back({4, 0, 0, 64, index});
  source.address_arguments.push_back({20, 0, 0, 8, index, true, false, false});
  source.address_steps.push_back({0, 7});
  source.parameter_layouts.push_back(
      {0, 0, index, std::make_shared<const AddressMembers>(caller.combined_members), true, true});
  const string entry = "u64 f(RegisterState& s, u64 address0, u32 index1) {";
  const string array = "const abcd::native::AddressArray<32> array0{address0};";
  const string view = "const u64 element0_address = array0[index1];"
                      "const struct {abcd::native::GuestField<64> field_0;} record0{{element0_address}};";
  const string load = "const u64 value2 = record0.field_0.load_le(s);";
  const string invoke = "const u64 member_8_address5 = element0_address + 8ull;"
                        "const u64 value6 = effect_7(s, member_8_address5); return value6 + value2;}";
  auto check = [&](string_view key, bool match) {
    const auto report = Assess(caller, source, target);
    cli_fixture::Require(report.at("metrics").at(key) == Score{match, 1}.Report(),
                         string(key) + ": " + report.dump());
  };
  source.text = entry + array + view + load + invoke;
  for (const auto* key : {"combined_layouts", "published_combined_layouts", "combined_local_fields",
                          "combined_field_views", "combined_field_loads", "combined_array_views",
                          "address_steps", "element_arguments", "member_arguments"})
    check(key, true);
  const string before = entry + array + view + load + "s.x21=value2;";
  const string update = "const u64 member_8_address5=element0_address+8ull;s.x0=member_8_address5;";
  const string call = "const u64 value6=effect_7(s,member_8_address5);";
  const string sum = "s.x0=value6+value2;return s.x0;}";
  auto operands = [&](const string& text, bool argument, bool addition) {
    source.text = text;
    const auto use = Assess(caller, source, target).at("writeback_use");
    cli_fixture::Require(use.at("argument") == argument && use.at("addition") == addition, use.dump());
  };
  operands(before + update + call + sum, true, true);
  const string input = entry + "struct InputElement0 {u64 address;"
      "abcd::native::GuestField<64> field_0{address};";
  const string selection = "};const abcd::native::AddressArray<32, InputElement0> array0{address0};"
      "const auto record0=array0[index1];" + load + "s.x21=value2;";
  const string selected = input + selection;
  operands(selected + "const u64 member_8_address5=record0.address+8ull;s.x0=member_8_address5;" +
           call + sum, true, true);
  check("combined_field_views", true);
  check("element_arguments", true);
  source.text = selected + update + call + sum;
  check("member_arguments", false);
  const string named = before + update + call + "const u64 result=value6+value2;";
  operands(named + "s.x0=result;return result;}", true, true);
  operands(named + "return result;}", true, false);
  operands(named + "s.x0=value6;return result;}", true, false);
  operands(named + "s.x0=result;s.x0=value6;return result;}", true, false);
  operands(before + update + call + "const u64 value8=value2;s.x0=value8+value6;return s.x0;}", true, true);
  operands(before + update + call + "s.x0=value6+s.x21;return s.x0;}", true, false);
  operands(before + update + call + "s.x0=s.x0+value2;return s.x0;}", true, false);
  operands(before + update + call + "s.x0=value6+u32(value2);return s.x0;}", true, false);
  operands(before + update + call + "s.x0=value6+value2;s.x0=value6;return s.x0;}", true, false);
  operands(before + update + "const u64 value6=effect_7(s,s.x0);" + sum, false, false);
  operands(before + update + "s.x0=address0;" + call + sum, false, false);
  operands(entry + array + view + update + load + "s.x21=value2;" + call + sum, false, true);
  operands(entry + array + view + "s.x21=record0.field_0.load_le(s);"
           "const u64 value2=s.x21;" + update + call + sum, true, false);
  operands(before + update + call + "const u64 value7=value6+value2;return value6;}", true, false);
  source.text = entry + array + view + load + invoke;
  auto& layout = source.parameter_layouts.front();
  layout.combined = false;
  check("combined_layouts", false);
  layout.combined = true;
  layout.displacement = 8;
  check("published_combined_layouts", false);
  layout.displacement = 0;
  const auto members = layout.members;
  layout.members = callee.parameter_layouts.front().members;
  check("combined_layouts", false);
  layout.members = members;
  source.address_fields.push_back({0, 64, 16, 1, 0, index});
  check("combined_local_fields", false);
  source.address_fields.pop_back();
  source.address_fields.front().loads = 2;
  check("combined_local_fields", false);
  source.address_fields.front().loads = 1;
  source.text = entry + array + array + view + load + invoke;
  check("combined_array_views", false);
  source.text = entry + array + "const u64 element0_address = array0[index1];"
                "const struct {abcd::native::GuestField<64> field_0;} record0{{element0_address + 8ull}};" + load + invoke;
  check("combined_field_views", false);
  source.text = entry + array + view + "const u64 value2 = s.load_le<64>(address0,false,true);" + invoke;
  check("combined_field_loads", false);
  source.text = entry + array + view + load + "return effect_7(s, address0);}";
  check("address_call_arguments", false);
  source.text = entry + array + view + "const u32 value1 = index1;" + load + invoke;
  check("element_arguments", true);
  const string index_reload = entry + array + view +
      "s.store_le<32>(stack_28_address,u32(index1),false,true);"
      "const u32 stack_28_value3 = u32(s.load_le<32>(stack_28_address,false,true));";
  source.text = index_reload + load + invoke;
  check("element_arguments", false);
  source.text = index_reload + load +
      "const u64 element5_address = array0[u64(stack_28_value3)];"
      "const u64 member_8_address6 = element5_address + 8ull;"
      "const u64 value7 = effect_7(s, member_8_address6); return value7 + value2;}";
  check("element_arguments", true);

  // A spill of the local data is not a new base. Conversely, a real reload
  // of the entry pointer must feed the invocation even with an entry view.
  const string spilled = entry + array + view +
      "s.store_le<64>(stack_8_address,address0,true,false);" + load +
      "s.store_le<64>(stack_16_address,value2,true,false);"
      "const u64 stack_16_value3 = s.load_le<64>(stack_16_address,true,false);"
      "const u64 stack_8_value4 = s.load_le<64>(stack_8_address,true,false);";
  source.text = spilled + invoke;
  check("member_arguments", false);
  source.text = spilled +
      "const u64 element5_address = abcd::native::AddressArray<32>{stack_8_value4}[index1];"
      "const u64 member_8_address6 = element5_address + 8ull;"
      "const u64 value7 = effect_7(s, member_8_address6); return value7 + stack_16_value3;}";
  check("element_arguments", true);

  // The same consumers with an unindexed field and a typed reader.
  caller.inputs.pop_back();
  caller.accesses.front().stride = caller.read_argument->stride = 0;
  caller.read_argument->callee_displacement = 0;
  caller.combined_members.back().displacement = 8;
  source.addresses.indexed = 0;
  source.address_fields.front().index = {};
  source.indexed_accesses.clear();
  source.address_arguments.front().index = {};
  layout.index = {};
  layout.members = std::make_shared<const AddressMembers>(caller.combined_members);
  callee.parameter_layouts.front().displacement = 0;
  callee.parameter_layouts.front().through_call = false;
  callee.load_result = 0;
  callee.load_bits = 64;
  callee.stateful = {};
  const string direct = "u64 f(RegisterState& s, const u64 address0){"
      "const struct {abcd::native::GuestField<64> field_0;} record0{{address0}};" + load +
      "s.x19=value2;const u64 member_8_address5=address0+8ull;s.x0=member_8_address5;"
      "u64 read_7(RegisterState&,u64);s.x30=64ull;const u64 value6=read_7(s,member_8_address5);";
  operands(direct + sum, true, true);
  check("address_steps", true);
  operands(direct + "s.x0=value2+value6;{const auto pair=s.load_pair_le<64>(s.sp,true,true);"
           "s.x19=pair[0];s.x30=pair[1];}return s.x0;}", true, true);

  // Only a view with the same source coordinates may supply the address.
  // A real pointer reload takes precedence even when its bits are unchanged.
  const Access field{0, 64, 8};
  const string shared = "u64 f(RegisterState& s, const u64 address0){"
      "const struct {abcd::native::GuestField<64> field_8;} record0{{address0+8ull}};"
      "const u64 value1=record0.field_8.load_le(s);";
  auto consumed = [&](string_view text) {
    std::vector<string_view> tokens;
    while (!text.empty()) tokens.push_back(NextToken(text));
    AddressExpression expression;
    expression.Inspect(tokens, *caller.read_argument, "read_7", &field);
    return expression.consumed && expression.field_consumed && expression.field_loads == 1;
  };
  const string member = "const u64 member_8_address5=record0.field_8.address;";
  const string transfer = "const u64 value6=read_7(s,member_8_address5);return value6+value1;}";
  cli_fixture::Require(consumed(shared + member + transfer), "matching guest field address lost");
  cli_fixture::Require(!consumed(shared + "const u64 member_8_address5=record0.field_0.address;" + transfer),
                       "wrong guest field address accepted");
  cli_fixture::Require(!consumed(shared + "s.store_le<64>(stack_8_address,address0,true,false);"
      "const u64 stack_8_value4=s.load_le<64>(stack_8_address,true,false);" + member + transfer),
      "entry guest field replaced a real pointer reload");

  // The child has no locally observed field. Its address must feed
  // the actual helper, either directly or through its immutable copy.
  caller.read_argument->members = {{0, 32, true, false}, {8, 64, true, false}};
  caller.combined_members = {{0, 64, true, false}, {8, 32, true, false}, {16, 64, true, false}};
  layout.members = std::make_shared<const AddressMembers>(caller.combined_members);
  callee.parameter_layouts.front().members =
      std::make_shared<const AddressMembers>(caller.read_argument->members);
  const string child = "u64 f(RegisterState& s, const u64 address0){"
      "const struct {abcd::native::GuestField<64> field_0;struct {u64 address;} child_8;}"
      "record0{{address0},{address0+8ull}};" + load + "s.x19=value2;";
  const string address = "const u64 member_8_address5=record0.child_8.address;";
  const string use = "s.x0=member_8_address5;const u64 value6=read_7(s,member_8_address5);" + sum;
  operands(child + address + use, true, true);
  check("combined_field_views", true);
  check("member_arguments", true);
  operands(child + "s.x0=record0.child_8.address;"
           "const u64 value6=read_7(s,record0.child_8.address);" + sum, true, true);
  source.text = child + address + "return read_7(s,s.x0);}";
  check("member_arguments", false);
  source.text = child + "const u64 member_8_address5=record0.child_4.address;" + use;
  check("member_arguments", false);
  const string reload = "s.store_le<64>(stack_8_address,address0,true,false);"
                        "const u64 stack_8_value4=s.load_le<64>(stack_8_address,true,false);";
  source.text = child + reload + address + use;
  check("member_arguments", false);
  source.text = child + reload + "const u64 member_8_address5=stack_8_value4+8ull;" + use;
  check("member_arguments", true);
  auto origin = [&](const string& text, bool from_child, bool from_reload) {
    source.text = text;
    const auto result = Assess(caller, source, target).at("address_expression");
    cli_fixture::Require((result.at("child_address") == "record0.child_8.address") == from_child &&
                         result.at("member_from_reload") == from_reload, result.dump());
  };
  origin(source.text, false, true);
  origin(child + "const u64 member_8_address5=address0+8ull;" + reload + use, false, false);

  const string flat = "u64 f(RegisterState& s, const u64 address0){"
      "const struct {abcd::native::GuestField<64> field_0;} record0{{address0}};" + load;
  const string instance = "const abcd::native::GuestSubobject<8> child6{stack_8_value4};";
  const string consume = "s.x0=child6.address;return read_7(s,child6.address);}";
  origin(flat + reload + instance + consume, false, true);
  check("member_arguments", true);
  source.text = flat + reload + "const abcd::native::GuestSubobject<8> child6{address0};" + consume;
  check("member_arguments", false);
  source.text = flat + instance + reload + consume;
  check("member_arguments", false);
  source.text = flat + reload + instance + "s.x0=child6.address;return read_7(s,s.x0);}";
  check("member_arguments", false);
  source.text = flat + reload + instance + "return read_7(s,child6.address);}";
  check("member_arguments", false);

  caller.inputs.push_back(Type::kU32);
  caller.accesses.front().stride = caller.read_argument->stride = 32;
  caller.read_argument->callee_displacement = 8;
  caller.combined_members = {{0, 64, true, false}, {16, 32, true, false}, {24, 64, true, false}};
  layout.members = std::make_shared<const AddressMembers>(caller.combined_members);
  layout.index = source.address_fields.front().index = source.address_arguments.front().index = index;
  source.indexed_accesses.push_back({4, 0, 0, 64, index});
  source.addresses.indexed = 1;
  callee.parameter_layouts.front().displacement = 8;
  callee.parameter_layouts.front().through_call = true;
  const string indexed_child = entry + array + "const u64 element0_address=array0[index1];"
      "const struct {abcd::native::GuestField<64> field_0;struct {u64 address;} child_8;}"
      "record0{{element0_address},{element0_address+8ull}};" + load + "s.x19=value2;";
  origin(indexed_child + address + use, true, false);
  check("element_arguments", true);
  const string typed_child = input + "struct {u64 address;} child_8{address+8ull};" + selection;
  origin(typed_child + address + use, true, false);
  check("combined_field_views", true);
  check("element_arguments", true);
  const string from_stack = index_reload + reload + load +
      "const u64 element5_address=abcd::native::AddressArray<32>{stack_8_value4}[u64(stack_28_value3)];"
      "const u64 member_8_address5=element5_address+8ull;" + use;
  origin(from_stack, false, true);
  check("element_arguments", true);
  const string computed = index_reload + reload + load +
      "const u64 element5_address=abcd::native::AddressArray<32>{stack_8_value4}[u64(stack_28_value3)];";
  origin(computed + "const abcd::native::GuestSubobject<8> child6{element5_address};" + consume, false, true);
  check("element_arguments", true);
  source.text = computed + "const abcd::native::GuestSubobject<8> child6{element0_address};" + consume;
  check("element_arguments", false);
}

void CheckJoinScoring() {
  Example caller{"caller", "address_join", "", {Type::kPointer}, Type::kU64, 1, {{0, 32, 4}, {0, 64, 8}}};
  caller.join = AddressJoin::kLocal;
  Source source{};
  source.addresses.reads = 1;
  source.address_fields = {{0, 32, 4, 1, 0}, {0, 64, 8, 1, 0}};
  const auto fields = std::make_shared<const AddressMembers>(
      AddressMembers{{4, 32, true, false}, {8, 64, true, false}});
  source.parameter_layouts.push_back({0, 0, {}, fields, false});
  auto check = [&](bool match) {
    const auto report = Assess(caller, source);
    const auto key = caller.join == AddressJoin::kDifferent ? "join_conflict_rejected" : "join_layouts";
    cli_fixture::Require(report.at("metrics").at(key) == Score{match, 1}.Report(), report.dump());
  };
  check(true);
  source.address_fields.front().loads = 2;
  check(false);
  source.address_fields.front().loads = 1;
  source.parameter_layouts.front().through_call = true;
  check(false);
  caller.join = AddressJoin::kDifferent;
  check(false);
  source.parameter_layouts.front().through_call = false;
  check(true);
  source.address_arguments.push_back({16, 0, 0, 0, {}, true, false, false});
  check(false);
  source.address_arguments.clear();
  source.address_steps.push_back({0, 2});
  check(false);

  // No single named definition reaches both arms. The linked call and
  // its address facts must suffice even when the printer shows a reload.
  caller.inputs = {Type::kPointer, Type::kU32};
  caller.accesses.clear();
  caller.join = AddressJoin::kForwarded;
  caller.read_argument = ReadArgument{0, 0, 8, 32, *fields, 8, 0, "callee"};
  Source callee{};
  callee.stateful.result_bits = 64;
  callee.parameter_layouts.push_back({0, 8, {}, fields, true});
  const CallTarget target{2, false, 16, false, &callee};
  const AddressIndex index{1, 32, false, 32};
  source.addresses = {};
  source.address_fields.clear();
  source.address_arguments.push_back({16, 0, 0, 8, index, true, false, false});
  source.parameter_layouts.front() = {0, 16, index, fields, true};
  source.text = "u64 f(RegisterState& s){return effect_2(s,s.x0);}";
  const auto metrics = Assess(caller, source, target).at("metrics");
  cli_fixture::Require(metrics.at("join_layouts") == Score{1, 1}.Report() &&
                       metrics.at("join_named_arguments") == Score{0, 1}.Report(), metrics.dump());
  source.address_arguments.front().index.sign = true;
  cli_fixture::Require(Assess(caller, source, target).at("metrics").at("join_layouts") ==
                       Score{0, 1}.Report(), "wrong extension credited at a stack join");

  source.address_arguments.front().index = index;
  source.frame_slots = {{-24, 64, 2, 1}, {-28, 32, 2, 1}, {-40, 64, 1, 2}};
  source.stateful_calls.push_back({16, 2, {1, 1, 0, 64}, 0, false, false});
  const string prefix =
      "u64 f(RegisterState& s, const u64 address0, const u32 index1, const u32 input2) {"
      "const auto stack_24_address = s.sp - 24ull;"
      "const auto stack_28_address = s.sp - 28ull;"
      "const auto stack_40_address = s.sp - 40ull;"
      "s.store_le<64>(stack_24_address,address0,false,true);"
      "s.store_le<32>(stack_28_address,u32(index1),true,false);"
      "if (input2) {";
  auto arm = [](const string& id) {
    return "const u64 stack_24_value" + id + " = s.load_le<64>(stack_24_address,false,true);"
           "const u32 stack_28_value" + id + " = u32(s.load_le<32>(stack_28_address,true,false));"
           "const u64 element" + id + "_address = abcd::native::AddressArray<32>{stack_24_value" +
           id + "}[u64(stack_28_value" + id + ")];"
           "const u64 member_8_address" + id + " = element" + id + "_address + 8ull;"
           "s.store_le<64>(stack_40_address,member_8_address" + id + ",true,false);";
  };
  const string arms = prefix + arm("7") + "} else {" + arm("15") + "}";
  const string reload = "const u64 member_8_address21 = s.load_le<64>(stack_40_address,true,false);";
  const string invoke = "{u64 effect_2(RegisterState&,u64);s.x30 = 64ull;"
                        "s.x0 = effect_2(s, member_8_address21);} return s.x0;}";
  const string valid = arms + reload + invoke;
  auto inspect = [&](const string& body, bool accepted) {
    source.text = body;
    const auto report = Assess(caller, source, target, {}, {}, JoinedSlot{-40, true});
    const auto& scores = report.at("metrics");
    cli_fixture::Require(scores.at("join_address_arguments") == Score{accepted, 1}.Report() &&
        (!accepted || (scores.at("join_address_stores") == Score{2, 2}.Report() &&
                       scores.at("join_address_reloads") == Score{1, 1}.Report())), report.dump());
  };
  inspect(valid, true);
  inspect(arms + reload + "const u64 member_8_address22 = member_8_address21;"
          "return effect_2(s,member_8_address22);}", true);
  inspect(arms + "{" + reload + "}" + invoke, false);
  inspect(arms + reload + "{const u64 member_8_address21 = address0;" + invoke + "}", false);
  inspect(arms + reload + "return effect_2(s,member_8_address7);}", false);
  inspect(arms + "const u64 member_8_address21 = address0 + 8ull;" + invoke, false);
  inspect(arms + reload + "return effect_2(s,address0 + 8ull);}", false);
  inspect(arms + reload + "s.store_le<32>(stack_40_address,0u,true,false);" + invoke, false);
  inspect(arms + "s.store_le<64>(stack_40_address,address0,true,false);" + reload + invoke, false);
  inspect(arms + reload + "const u64 member_8_address22 = s.load_le<64>(stack_40_address,true,false);" +
          invoke, false);
  inspect(arms + reload + "const u64 member_8_address22 = u32(member_8_address21);"
          "return effect_2(s,member_8_address22);}", false);
  auto change = [&](string_view from, string_view to) {
    string body = valid;
    body.replace(body.find(from), from.size(), to);
    inspect(body, false);
  };
  change("stack_40_address,member_8_address15", "stack_40_address,member_8_address7");
  change("stack_40_address,member_8_address7", "stack_24_address,member_8_address7");
  change("element15_address + 8ull", "element15_address + 16ull");
  change("AddressArray<32>", "AddressArray<16>");
  change("{stack_24_value7}", "{address0}");
  change("s.sp - 40ull", "s.sp - 32ull");
  change("load_le<64>(stack_40_address", "load_le<32>(stack_40_address");
  change("load_le<64>(stack_40_address", "load_le<64>(stack_24_address");
  change("s.x0 = effect_2", "s.x0 = effect_3");
  auto copied = valid;
  const auto point = copied.find("s.store_le<64>(stack_40_address,member_8_address7");
  copied.replace(point, string_view("s.store_le<64>(stack_40_address,member_8_address7").size(),
                 "const u64 member_8_address8 = member_8_address7;"
                 "s.store_le<64>(stack_40_address,member_8_address8");
  inspect(copied, true);
  source.frame_slots.push_back({-36, 32, 1, 1});
  inspect(valid, false);
  source.frame_slots.pop_back();
  source.stateful_calls.front().references = 1;
  inspect(valid, false);
  source.stateful_calls.front().references = 0;

  // Forwarding an entire element has no local member displacement.
  caller.read_argument->displacement = 0;
  source.address_arguments.front().displacement = 0;
  source.parameter_layouts.front().displacement = 8;
  auto element_arm = [](const string& id) {
    return "const u64 element" + id + "_address = array0[index1];"
           "s.store_le<64>(stack_40_address,element" + id + "_address,true,false);";
  };
  const string elements =
      "u64 f(RegisterState& s, const u64 address0, const u32 index1, const u32 input2) {"
      "const auto stack_40_address = s.sp - 40ull;"
      "const abcd::native::AddressArray<32> array0{address0};"
      "if (input2) {" + element_arm("5") + "} else {" + element_arm("8") + "}"
      "const u64 element10_address = s.load_le<64>(stack_40_address,true,false);";
  inspect(elements + "return effect_2(s,element10_address);}", true);
  inspect(elements + "return effect_2(s,element5_address);}", false);
}

void CheckSignatureScoring() {
  using enum SignatureBasis;
  Example example{"", "", "", {Type::kPointer, Type::kU32, Type::kU32}, Type::kU64};
  example.join = AddressJoin::kForwarded;
  Source source{};
  source.addresses.reads = 1;
  auto check = [&](SignatureBasis basis, bool declared, bool machine) {
    Json report;
    AssessSignature(report, example, source, Interface(source), basis);
    const auto& metrics = report.at("metrics");
    cli_fixture::Require(metrics.at("abi_signature") == Score{declared, 1}.Report() &&
                         metrics.at("machine_abi_signature") == Score{machine, 1}.Report(), report.dump());
  };
  source.stateful = {3, 1, 0, 64};
  check(kEliminatedSelector, false, true);
  check(kSource, false, false);
  source.stateful.input_widths[1] = 8;
  check(kEliminatedSelector, false, false);
  source.stateful.inputs = 1;  // Index also missing.
  check(kEliminatedSelector, false, false);
  source.stateful = {3, 3, 0, 64};  // Wide index.
  check(kEliminatedSelector, false, false);
  source.stateful = {3, 1, 0, 32};
  check(kEliminatedSelector, false, false);
  source.stateful = {7, 1, 0, 64};  // A fabricated selector must not get machine credit.
  check(kEliminatedSelector, true, false);
  check(kUnverified, true, false);

  example.inputs = {Type::kPointer};
  example.join = AddressJoin::kDifferent;
  source.stateful = {1, 1, 0, 64};
  check(kDynamicTail, true, true);
  source.stateful = {};
  check(kDynamicTail, false, false);
  source.load_result = 0;
  source.load_bits = 64;
  check(kDynamicTail, true, true);
  source.addresses = {};
  source.forwarded_addresses.reads = 1;
  check(kDynamicTail, true, false);  // A forwarded role cannot prove the local flag read.
}

void CheckRegisterCounts() {
  std::vector<string_view> calls;
  Lexical(R"cpp(
    u64 effect_0(RegisterState& s, u64 address0) {
      u64 read_3(RegisterState&, u64);
      const u64 first = read_3(s, address0);
      return first + effect_7(s, address0 + 8ull);
    }
    void function_0(RegisterState& s) { s.x0 = effect_0(s, s.x0); }
  )cpp", true, &calls);
  cli_fixture::Require(calls == std::vector<string_view>{"read_3", "effect_7"},
                       "missing read call or declaration counted as a call");
  const auto counts = Lexical(R"cpp(
    u64 effect_0(RegisterState& s, u64 input0, u64& inout1) {
      u64 compute_1(u64, u64&);
      if (s.x0==s.x10 && s.x1 != 0) {
        s . x2 /* s.x3 = */ = s.x2 + s.x30;
      }
      s.x4=compute_1(s.x5, s.x6); // s.x7 = s.x8;
      (void)"s.x9 = s.x10;";
      return s.x4 == 1;
    }
    void function_0(RegisterState& s) {
      s.x0 = effect_0(s, s.x0, s.x1);
    }
  )cpp", true);
  auto check = [](const Json& part, std::size_t reads, std::size_t writes) {
    cli_fixture::Require(part.at("state_register_reads") == reads &&
                         part.at("state_register_writes") == writes &&
                         part.at("state_registers") == reads + writes,
                         "incorrect register occurrence counts: " + part.dump());
  };
  check(counts.at("body"), 8, 2);
  check(counts.at("wrapper"), 2, 1);
  const auto state = Lexical("void f(RegisterState& s, u64& inout0) {"
                             "s.x12 = s.x13 = s.x14; inout0 = s.x2; }", false);
  check(state.at("body"), 2, 2);
  check(state.at("wrapper"), 0, 0);
}

void CheckIntegerScoring() {
  using cli_fixture::Require;
  Example mixed{"probe", "integer_use", "", {Type::kI64}, Type::kU64};
  mixed.integer_uses = {{0, 32, true}, {0, 32, false}};
  Source observed{};
  observed.integer_parameter_uses = {{0, 32, false, true}, {0, 64, true, false}};
  Json evidence;
  AssessIntegerUses(evidence, mixed, observed, mixed.integer_uses);
  Require(evidence.at("metrics").at("integer_uses") == Score{1, 2}.Report() &&
          evidence.at("metrics").at("published_integer_uses") == Score{1, 2}.Report() &&
          evidence.at("integer_uses").size() == 3, "misses and spurious uses must not cancel");
  Example widened{"probe", "integer_use", "", {Type::kI64, Type::kI64}, Type::kU64};
  widened.integer_uses = {{0, 64, true}, {1, 64, true}};
  constexpr IntegerUse unsigned_product[] = {{0, 64, false}, {1, 64, false}};
  auto score = [&](Score recall, Score precision, Score source_recall, Score source_precision) {
    Json row;
    AssessIntegerUses(row, widened, observed, unsigned_product);
    const auto& metrics = row.at("metrics");
    Require(metrics.at("machine_integer_uses") == recall.Report() &&
            metrics.at("machine_published_integer_uses") == precision.Report() &&
            metrics.at("integer_uses") == source_recall.Report() &&
            metrics.at("published_integer_uses") == source_precision.Report(), row.dump());
  };
  observed.integer_parameter_uses = {{0, 64, false, true}, {1, 64, false, true}};
  score({2, 2}, {2, 2}, {0, 2}, {0, 2});
  observed.integer_parameter_uses = {{0, 64, true, false}, {1, 64, true, false}};
  score({0, 2}, {0, 2}, {2, 2}, {2, 2});
  observed.integer_parameter_uses = {{0, 64, true, true}, {1, 64, false, true}};
  score({2, 2}, {2, 3}, {1, 2}, {1, 3});
  observed.integer_parameter_uses = {{0, 64, false, true}, {0, 64, false, true}};
  score({1, 2}, {0, 2}, {0, 2}, {0, 2});
  observed.integer_parameter_uses.clear();
  score({0, 2}, {0, 0}, {0, 2}, {0, 0});
}

void CheckHighProductScoring() {
  using abcd::artifact::HighProductResult;
  using cli_fixture::Require;
  Example example{"probe", "integer_use", "", {Type::kI64, Type::kI64}, Type::kU64};
  Source source{};
  auto check = [&](std::optional<HighProductResult> result, Score recall, Score precision) {
    source.high_product_result = result;
    Json report;
    AssessHighProductResult(report, example, source);
    const auto& metrics = report.at("metrics");
    Require(metrics.at("high_product_results") == recall.Report() &&
            metrics.at("published_high_product_results") == precision.Report(), report.dump());
  };
  check(std::nullopt, {0, 0}, {0, 0});
  check(HighProductResult{0, 1, true}, {0, 0}, {0, 1});
  example.high_product_result = ExpectedHighProductResult{0, 1, true};
  check(std::nullopt, {0, 1}, {0, 0});
  check(HighProductResult{0, 1, false}, {0, 1}, {0, 1});
  check(HighProductResult{1, 0, true}, {0, 1}, {0, 1});
  check(HighProductResult{0, 0, true}, {0, 1}, {0, 1});
  check(HighProductResult{1, 1, true}, {0, 1}, {0, 1});

  // A corrected unsigned multiply can return a signed high half without
  // supplying any signed machine uses.
  example.integer_uses = {{0, 64, true}, {1, 64, true}};
  source.high_product_result = HighProductResult{0, 1, true};
  source.integer_parameter_uses = {{0, 64, false, true}, {1, 64, false, true}};
  constexpr IntegerUse machine[] = {{0, 64, false}, {1, 64, false}};
  const auto report = Assess(example, source, std::nullopt, machine);
  const auto& metrics = report.at("metrics");
  Require(metrics.at("high_product_results") == Score{1, 1}.Report() &&
          metrics.at("published_high_product_results") == Score{1, 1}.Report() &&
          metrics.at("integer_uses") == Score{0, 2}.Report() &&
          metrics.at("published_integer_uses") == Score{0, 2}.Report() &&
          metrics.at("machine_integer_uses") == Score{2, 2}.Report() &&
          metrics.at("machine_published_integer_uses") == Score{2, 2}.Report(), report.dump());
  example.high_product_result = ExpectedHighProductResult{1, 1, false};
  check(HighProductResult{1, 1, false}, {1, 1}, {1, 1});
}

void CheckElementForwardScoring() {
  Example example{"wrapper", "element_forward", "", {Type::kPointer, Type::kU32, Type::kU32}, Type::kU64};
  example.stateful_call = ExpectedStatefulCall{"target", 7, 1, 0, 64, 0};
  example.element_forward = ElementForward{0, 0, 16, {{4, 32, true, false}}, false, 0};
  Source source{}, callee{};
  source.stateful = callee.stateful = {7, 1, 0, 64};
  source.stateful_roles = {1, 0};
  source.element_layouts.push_back({0, 16, std::make_shared<const AddressMembers>(
      example.element_forward->members)});
  callee.element_layouts = source.element_layouts;
  source.forwarded_addresses = {1, 0, 1};
  source.address_arguments.push_back({12, 0, 0, 0, {}, true, false, true});
  source.stateful_calls.push_back({12, 7, callee.stateful, 0, false, true});
  source.text = "u64 effect_9(RegisterState& s, u64 a, u32 i, u32 j) { return effect_7(s, a, i, j); }";
  const CallTarget target{7, false, 12, true, &callee};
  auto check = [&](const char* key, bool expected) {
    const auto report = Assess(example, source, target);
    cli_fixture::Require(report.at("metrics").at(key) == Score{expected, 1}.Report(), report.dump());
  };
  for (const auto* key : {"stateful_calls", "address_arguments", "element_layouts", "callee_element_layouts",
                          "forwarded_indexed_roles", "element_call_rendering", "no_invented_positions"})
    check(key, true);
  check("forwarded_element_structure", true);
  source.element_layouts.front().subobjects = std::make_shared<const abcd::artifact::ElementSubobjects>(
      abcd::artifact::ElementSubobjects{{4, 0, 1}});
  check("forwarded_element_structure", false);
  source.element_layouts.front().subobjects.reset();
  check("forwarded_index_inputs", false);
  source.stateful_roles.forwarded_indices = 6;
  auto& uses = source.element_layouts.front().index_uses;
  uses.word = 6;
  check("forwarded_index_inputs", true);
  uses.wide = 2;
  check("forwarded_index_inputs", false);
  uses.wide = 0;
  source.stateful_roles.forwarded_indices = 2;
  check("forwarded_index_inputs", false);
  source.stateful_roles.forwarded_indices = 6;
  auto& argument = source.address_arguments.front();
  argument.index = {1, 32, false, 16};
  check("address_arguments", false);
  argument.index = {};
  argument.displacement = 4;
  check("address_arguments", false);
  argument.displacement = 0;
  argument.indexed = false;
  check("address_arguments", false);
  argument.indexed = true;
  source.parameter_layouts.push_back({0, 0, {1, 32, false, 16}, source.element_layouts.front().members, true});
  check("no_invented_positions", false);
  source.parameter_layouts.clear();
  source.stateful_roles.indices = 2;
  check("no_invented_positions", false);
  source.stateful_roles.indices = 0;
  source.address_steps.push_back({0, 7});
  check("no_invented_positions", false);
  source.address_steps.clear();
  source.address_arrays = 1;
  check("no_invented_positions", false);
  source.address_arrays = 0;
  source.forwarded_addresses.indexed = 0;
  check("forwarded_indexed_roles", false);
  callee.element_layouts.front().stride = 32;
  check("callee_element_layouts", false);
  check("element_layouts", true);
  source.text = "u64 effect_9(RegisterState& s, u64 a, u32 i, u32 j) { return effect_6(s, a, i, j); }";
  check("element_call_rendering", false);

  // Two eight-byte prefixes compose to a full stride. The instruction
  // still advances only eight bytes, and neither prefix was read.
  example.projection = ElementProjection{16, 8};
  source.forwarded_addresses = {};
  argument.displacement = 8;
  auto& shape = source.element_layouts.front();
  shape.displacement = 16;
  auto& downstream = callee.element_layouts.front();
  downstream.stride = 16;
  downstream.displacement = 8;
  const string header = "u64 effect_9(RegisterState& s, const u64 address0, u32 i, u32 j) {";
  const string member = "const abcd::native::RecordArray<16, u64, 8> container3{{address0 + 8ull}};"
                        "s.x0 = container3.address;";
  const string invoke = "return effect_7(s, container3.address, j, i);}";
  source.uses_local_address_array = true;
  source.text = header + member + invoke;
  for (const auto* key : {"element_layouts", "callee_element_layouts", "address_arguments",
                          "forwarded_indexed_roles", "no_invented_positions", "projected_member_arguments",
                          "typed_array_containers"})
    check(key, true);
  shape.displacement = 0;
  check("element_layouts", false);
  shape.displacement = 24;
  check("element_layouts", false);
  shape.displacement = 16;
  shape.prefix = shape.members;
  check("element_layouts", false);
  shape.prefix.reset();
  downstream.displacement = 0;
  check("callee_element_layouts", false);
  downstream.displacement = 8;
  argument.displacement = 16;
  check("address_arguments", false);
  check("projected_member_arguments", false);
  argument.displacement = 8;
  source.text = header + member + "return effect_7(s, s.x0, j, i);}";
  check("projected_member_arguments", false);
  source.text = header + member + "return effect_7(s, address0, container3.address, i);}";
  check("projected_member_arguments", false);
  source.text = header + "const abcd::native::RecordArray<16,u64,8> container3{{address0 + 16ull}};" + invoke;
  check("projected_member_arguments", false);
  source.text = header + "const abcd::native::RecordArray<16,u64,16> container3{{address0 + 8ull}};" + invoke;
  check("typed_array_containers", false);
  source.text = header + member + "return effect_7(s, container3.base, j, i);}";
  check("typed_array_containers", false);
  const string view = "const abcd::native::AddressArray<16> entries3{address0 + 8ull};";
  const string forward_call = "return effect_7(s, entries3.base, j, i);}";
  source.text = header + view + forward_call;
  check("typed_array_containers", false);
  example.projection = ElementProjection{8, 8};
  shape.displacement = 8;
  downstream.displacement = 0;
  check("typed_array_origins", true);
  source.text = header + view + "return effect_7(s, entries3, j, i);}";
  check("typed_array_origins", false);
  source.text = header + "const abcd::native::AddressArray<32> entries3{address0 + 8ull};" + forward_call;
  check("typed_array_origins", false);
  source.text = header + "const abcd::native::AddressArray<16> entries3{address0 + 16ull};" + forward_call;
  check("typed_array_origins", false);
}

void CheckForwardedScoring() {
  using cli_fixture::Require;
  Example caller{"caller", "product_call", "", {Type::kI64, Type::kI64}, Type::kU64};
  caller.product_call = ExpectedProductCall{"callee", false, {0, 1}, true};
  caller.high_product_result = ExpectedHighProductResult{0, 1, true};
  constexpr IntegerUse machine[] = {{0, 64, false}, {1, 64, false}};
  Source source{};
  source.high_product_result = abcd::artifact::HighProductResult{0, 1, true};
  source.forwarded_integer_uses = {{0, 64, false, true}, {1, 64, false, true}};
  auto scores = [&] { return Assess(caller, source, std::nullopt, {}, machine).at("metrics"); };
  auto metrics = scores();
  Require(metrics.at("machine_forwarded_integer_uses") == Score{2, 2}.Report() &&
          metrics.at("machine_published_forwarded_integer_uses") == Score{2, 2}.Report() &&
          metrics.at("forwarded_integer_uses") == Score{0, 2}.Report() &&
          metrics.at("forwarded_high_product_results") == Score{1, 1}.Report() &&
          metrics.at("machine_published_integer_uses") == Score{0, 0}.Report(), metrics.dump());
  // A changed return vetoes the result even if all forwarded uses match.
  caller.high_product_result.reset();
  metrics = scores();
  Require(metrics.at("published_forwarded_high_product_results") == Score{0, 1}.Report() &&
          metrics.at("machine_forwarded_integer_uses") == Score{2, 2}.Report(), metrics.dump());
  source.integer_parameter_uses.swap(source.forwarded_integer_uses);
  metrics = scores();
  Require(metrics.at("machine_forwarded_integer_uses") == Score{0, 2}.Report() &&
          metrics.at("machine_published_integer_uses") == Score{0, 2}.Report(), metrics.dump());
}
}  // namespace

void AssessBodySignature(Json& report, const Example& example, const Source& source) {
  AssessSignature(report, example, source, Interface(source), SignatureBasis::kSource);
}

void AssessGuestFields(Json& row, const Example& example, const Source* source,
                       std::span<const Access> stable) {
  const auto forest = subobjects::Expected(example);
  const auto text = source ? string_view(source->text) : string_view{};
  const auto declarations = InspectGuestFields(row, example, text, forest, source, stable);
  ScoreSubobjects(row, example, source, forest, declarations);
  ScoreElementFields(row, example, source, declarations.syntax);
  ScoreInstances(row, example, source, forest, declarations.syntax);
}

Json Assess(const Example& example, const abcd::artifact::Source& recovered,
            std::optional<CallTarget> target, std::span<const IntegerUse> machine_uses,
            std::span<const IntegerUse> forwarded_machine_uses, std::optional<JoinedSlot> joined_slot,
            SignatureBasis basis, const ReadTargets& targets) {
  Json report;
  const auto signature = Interface(recovered);
  AssessSignature(report, example, recovered, signature, basis);
  AssessIntegerUses(report, example, recovered, machine_uses, forwarded_machine_uses);
  AssessHighProductResult(report, example, recovered);
  AssessAccesses(report, example, recovered, example.Combined() || example.Joined() || example.read_pair
      ? recovered.addresses : signature.addresses);
  AssessLayouts(report, example, recovered);
  const auto projection = example.projection.value_or(ElementProjection{});
  AssessElementLayouts(report, example.read_pair ? &*example.read_pair : nullptr, recovered,
                       example.element_forward ? &*example.element_forward : nullptr, projection.anchor);
  if (example.read_pair) AssessReadPair(report, *example.read_pair, recovered, targets, subobjects::Expected(example));
  else AssessAddressSteps(report, example, recovered, target, joined_slot);
  if (example.Joined()) AssessJoin(report, example, recovered);
  AssessStatefulCalls(report, example, recovered, target);
  report["source_locals"] = example.source_locals;
  report["nested_expected"] = example.nested;
  report["nested_type"] = nullptr;
  report["source_local_identity"] = nullptr;
  std::vector<string_view> calls;
  report["lexical"] = Lexical(recovered.text, signature.kind != "state",
                              example.read_pair || example.element_forward ? &calls : nullptr);
  if (example.element_forward)
    AssessElementForward(report, *example.element_forward, recovered, target, calls, projection);
  if (example.read_pair) {
    Score rendered;
    for (const auto& linked : targets) {
      const auto suffix = linked ? std::to_string(linked->index) : string{};
      rendered.Observe(linked && std::ranges::count_if(calls, [&](string_view call) {
        return call.substr(call.find('_') + 1) == suffix;
      }) == 1);
    }
    report["rendered_read_calls"] = calls;
    report["metrics"]["rendered_read_calls"] = rendered.Report();
  }
  return report;
}

void CheckScoring() {
  using cli_fixture::Require;
  CheckSignatureScoring();
  CheckRegisterCounts();
  CheckLayoutScoring();
  CheckReadPairScoring();
  CheckElementLayouts();
  CheckElementForwardScoring();
  CheckReadExpressions();
  CheckAddressStepScoring();
  CheckGuestArrayScoring();
  CheckScalarFieldScoring();
  CheckGuestFieldScoring();
  CheckSubobjectScoring();
  CheckInstanceScoring();
  CheckCombinedScoring();
  CheckJoinScoring();
  CheckStatefulCallScoring();
  CheckIntegerScoring();
  CheckHighProductScoring();
  CheckForwardedScoring();
  const Example input{"probe", "struct_array", "", {Type::kPointer, Type::kU32},
                      Type::kU64, 0, {{0, 64, 8, 16}}};
  Source result{};
  result.text = "u64 body(u64& inout2) { /* goto s.x0 inout1 */ const auto v = s.x1; return v + inout2; }"
                "void wrapper() { s.x0 = body(); }";
  result.addresses = {1, 0, 1};
  result.load_result = 0;
  result.load_bits = 64;
  result.memory_parameters = {0, 1, 32};
  const AddressIndex index{1, 32, false, 16};
  result.indexed_accesses.push_back({4, 8, 0, 64, index});
  result.address_fields.push_back({0, 64, 8, 1, 0, index});
  auto matched = [&](string_view name) {
    return Assess(input, result).at("metrics").at(name).at("matched") == 1;
  };
  const auto counts = Assess(input, result).at("lexical");
  const auto calls = Lexical("u64 effect_1(RegisterState& s) { void function_2(RegisterState&);"
                             "function_2(s); /* effect_2(s) */ return effect_3(s, input0); }"
                             "void function_1(RegisterState& s) { effect_1(s); }", true);
  Require(calls.at("body").at("adapter_calls") == 1 && calls.at("body").at("effect_calls") == 1 &&
          calls.at("wrapper").at("effect_calls") == 1 && calls.at("wrapper").at("adapter_calls") == 0,
          "call declarations or adapter bodies counted as direct invocations");
  const auto views = Lexical("u64 f() { const AddressArray<8> array0{a};"
                             "const struct { abcd::native::GuestField<32> field_0;"
                             "abcd::native::GuestField<32> field_4; } record0{{a},{b}};"
                             "/* record0.field_0 array0[x] */ return array0[i] + record0.field_4.load_le(s); }"
                             "void adapter() { s.x0 = f(); }", true);
  Require(views.at("body").at("address_views") == 2 && views.at("body").at("field_references") == 1 &&
          views.at("body").at("array_subscripts") == 1 && views.at("body").at("local_declarations") == 0 &&
          views.at("wrapper").at("state_registers") == 1, "address view counted as a source local");
  const auto legacy_view = Lexical("u64 f() { const struct {u64 field_4;} record0{a + 4ull};"
                                   "const u64 value1 = record0.field_4; return value1; }", false).at("body");
  Require(legacy_view.at("local_declarations") == 1 && legacy_view.at("field_references") == 1,
          "a legacy address field counted as a local or hid the following declaration");
  const auto inline_view = Lexical("u64 f() { const u64 p = abcd::native::AddressArray<16>{a}[u64(i)];"
                                   "return Other<8>{p}[i]; }", false).at("body");
  Require(inline_view.at("address_views") == 1 && inline_view.at("array_subscripts") == 1 &&
          inline_view.at("local_declarations") == 1, "incorrect inline array counts");
  const auto indirect = Lexical("u64 f() { const AddressArray<16> elements1{base};"
                                "struct Element1 { u64 address; GuestField<32> field_0{address}; };"
                                "const Element1 item2{elements1[i]}; const struct { u64 field_8; } pointee4{a};"
                                "/* item2.field_8 elements1[i] */"
                                "return item2.field_0.load_le(s) + pointee4.field_8; }", false).at("body");
  Require(indirect.at("address_views") == 3 && indirect.at("field_references") == 2 &&
          indirect.at("array_subscripts") == 1 && indirect.at("local_declarations") == 0,
          "incorrect pointer field or subscript counts");
  const auto selected = Lexical("u64 f() { struct Element1 { u64 address; GuestField<32> field_0{address}; };"
                                "const AddressArray<16, Element1> elements1{base};"
                                "const auto item2 = elements1[i]; const auto item3 = item2.field_0.load_le(s);"
                                "return item3; }", false).at("body");
  Require(selected.at("address_views") == 2 && selected.at("array_subscripts") == 1 &&
          selected.at("field_references") == 1 && selected.at("local_declarations") == 1,
          "typed subscript must count as one view, not an extra scalar");
  const auto reloaded = Lexical("u64 f() { struct StoredRecord3 { u64 address;"
                                "GuestField<32> field_0{address}; GuestField<64> field_8{address + 8}; };"
                                "const u64 x = first(); const StoredRecord3 pointee4{x};"
                                "const StoredRecord3 pointee7{second()};"
                                "return pointee4.field_0.load_le(s) + pointee7.field_8.load_le(s); }",
                                false).at("body");
  Require(reloaded.at("local_declarations") == 1 && reloaded.at("address_views") == 2 &&
          reloaded.at("field_references") == 2, "shared type counted as a scalar declaration");
  Require(matched("abi_signature") && matched("field_accesses") && matched("indexed_accesses") &&
          counts.at("body").at("goto") == 0 && counts.at("body").at("state_registers") == 1 &&
          counts.at("body").at("state_aliases") == 1 && counts.at("wrapper").at("state_aliases") == 0 &&
          counts.at("wrapper").at("state_registers") == 1, "incorrect quality scoring");
  result.memory_parameters.index_width = 64;
  result.address_fields.front().bits = 32;
  auto& term = result.indexed_accesses.front().index;
  term.sign = true;
  Require(!matched("abi_signature") && !matched("field_accesses") && !matched("indexed_accesses"),
          "incorrect type or field credited");
  term.sign = false;
  term.coefficient = 0ull - 16;
  Require(!matched("indexed_accesses"), "negative stride credited");
  Example caller{"caller", "member_call", "", {Type::kPointer, Type::kU32}, Type::kU64};
  caller.read_argument = ReadArgument{0, 0, 8, 16, {{0, 64, true, false}}};
  Source call{};
  call.address_arguments.push_back({12, 0, 0, 8, index, true, false, false});
  auto argument = [&] { return Assess(caller, call).at("metrics").at("address_arguments").at("matched") == 1; };
  Require(argument(), "missed valid argument");
  call.address_arguments.front().index.sign = true;
  Require(!argument(), "wrong index extension credited");
  call.address_arguments.front().index = index;
  call.address_arguments.front().displacement = 0;
  Require(!argument(), "wrong subobject offset credited");

  const Example arguments{"", "", "", {Type::kPointer, Type::kI32, Type::kU64}, Type::kI64};
  Source body{};
  body.forwarded_addresses.reads = 1;
  auto& facts = body.stateful;
  facts.inputs = 0b111;
  facts.wide_inputs = 0b101;
  facts.result_bits = 64;
  auto assessment = Assess(arguments, body);
  auto score = [&](string_view name, std::size_t hits, std::size_t total) {
    Require(assessment.at("metrics").at(name) == Score{hits, total}.Report(),
            "incorrect ABI coverage for " + string(name));
  };
  Require(assessment.at("interface") == "stateful" && assessment.at("signedness").is_null() &&
          assessment.at("pointer_type").is_null(), "stateful evidence misclassified");
  score("abi_signature", 1, 1);
  score("stateful_interfaces", 1, 1);
  score("stateful_abi_signature", 1, 1);
  score("stateful_input_slots", 3, 3);
  score("stateful_input_widths", 3, 3);
  score("stateful_result_slot", 1, 1);
  score("stateful_result_width", 1, 1);

  // Equal argument counts do not make different physical slots equivalent.
  facts.inputs = 0b1101;
  assessment = Assess(arguments, body);
  score("stateful_input_slots", 2, 3);
  score("stateful_input_widths", 2, 3);
  score("stateful_abi_signature", 0, 1);
  facts.inputs = 0b1111;
  assessment = Assess(arguments, body);
  score("input_slots", 3, 3);
  score("abi_signature", 0, 1);

  facts.inputs = 0b111;
  facts.wide_inputs = 0b111;
  facts.result_bits = 32;
  assessment = Assess(arguments, body);
  score("stateful_input_slots", 3, 3);
  score("stateful_input_widths", 2, 3);
  score("result_slot", 1, 1);
  score("stateful_result_width", 0, 1);
  facts.wide_inputs = 0b101;
  facts.result_bits = 64;
  facts.result_register = 1;
  assessment = Assess(arguments, body);
  score("stateful_result_slot", 0, 1);
  score("result_width", 0, 1);
  score("abi_signature", 0, 1);
  facts.result_register = 0;
  facts.result_bits = 0;
  assessment = Assess(arguments, body);
  score("stateful_input_slots", 3, 3);
  score("stateful_result_slot", 0, 1);
  Require(assessment.at("result").at("slot").is_null(), "unproven X0 return");

  // A reusable scalar contract must not enter the stateful population.
  body.scalar = facts;
  body.scalar.result_bits = 64;
  facts = {};
  body.forwarded_addresses = {};
  const Example integers{"", "", "", {Type::kU64, Type::kI32, Type::kU64}, Type::kI64};
  assessment = Assess(integers, body);
  Require(assessment.at("interface") == "scalar", "scalar interface misclassified");
  score("abi_signature", 1, 1);
  score("stateful_interfaces", 0, 1);
  score("stateful_input_slots", 0, 0);
  score("stateful_result_width", 0, 0);

  body.scalar = {};
  body.addresses.reads = 1;
  body.text = "u64 body(u64 address0, u32 input1, u64 input2) { return input2; }";
  assessment = Assess(arguments, body);
  Require(assessment.at("interface") == "state", "inferred parameters from text or address use");
  score("address_inputs", 1, 1);
  score("input_slots", 0, 3);
  score("result_slot", 0, 1);
  score("stateful_interfaces", 0, 1);

  facts.result_bits = 64;
  assessment = Assess(arguments, body);
  score("stateful_input_slots", 0, 3);
  score("stateful_result_width", 1, 1);
  score("stateful_abi_signature", 0, 1);
}
}  // namespace quality
