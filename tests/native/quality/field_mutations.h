// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "contract.h"
#include "high_product.h"  // Word

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace quality::mutations {
inline bool Updates(FieldMutation kind) {
  return kind == FieldMutation::kAdd || kind == FieldMutation::kSubtract || kind == FieldMutation::kXor;
}

// Independent witness for straight-line scalar operations on a buffer and a
// replacement/operand in the second ABI slot. The compiler may reorder loads,
// copy the pointer or spill the inputs. Unknown shapes never become negatives.
inline Json Inspect(const Example& example, std::string_view code,
                    std::vector<Access>* stable = nullptr) {
  enum class Origin { kUnknown, kBuffer, kOperand, kRead, kChanged };
  struct Value {
    Origin origin = Origin::kUnknown;
    unsigned bits = 0;
    std::size_t site = 0;
    unsigned displacement = 0;
    FieldMutation operation = FieldMutation::kNone;
    bool possibly_clobbered = false;
  };
  std::array<Value, 32> registers{};
  registers[0] = {Origin::kBuffer, 64};
  if (example.inputs.size() > 1)
    registers[1] = {Origin::kOperand, example.inputs[1] == Type::kU64 ? 64u : 32u};
  std::map<unsigned, Value> stack;
  unsigned frame = 0;
  auto remaining = example.accesses;
  auto methods = Json::array(), extensions = Json::array(), updates = Json::array();
  std::size_t pc = 0, barrier = 0;
  bool reload_after_write = false;
  auto reject = [&](const char* reason) {
    Json failure{{"verified", false}, {"reason", reason}, {"offset", pc}};
    if (pc + 4 <= code.size()) failure["word"] = Word(code, pc);
    return failure;
  };
  if (code.size() % 4) return reject("partial_instruction");
  for (; pc < code.size(); pc += 4) {
    const auto word = Word(code, pc);
    if (word == 0xd503201fu) continue;  // NOP
    if (word == 0xd65f03c0u) {  // RET
      if (frame || !remaining.empty()) return reject("missing_access_or_unbalanced_frame");
      return {{"verified", true}, {"methods", methods}, {"extensions", extensions}, {"updates", updates},
              {"base_reloaded_after_write", reload_after_write}};
    }
    const unsigned dst = word & 31u, left = (word >> 5) & 31u, right = (word >> 16) & 31u;
    const unsigned width = (word >> 31) ? 64 : 32;
    const unsigned immediate = (word >> 10) & 4095u;
    if ((word & 0xbfc003ffu) == 0x910003ffu) {  // SUB/ADD SP,SP,#bytes
      if ((word & (1u << 30)) ? frame != 0 : frame != immediate) return reject("unsupported_frame");
      frame = frame ? 0 : immediate;
      stack.clear();
      continue;
    }
    if (dst == 31) return reject("unexpected_zero_or_sp");
    if ((word & 0x7fe0ffe0u) == 0x2a0003e0u) {  // MOV W/X
      const auto source = registers[right];
      registers[dst] = source.bits <= width ? source : Value{};
      continue;
    }
    auto opcode = word & 0x7fe0fc00u;
    // ADDS/SUBS produce the same stored bits. Do not mask the flag
    // bit on logical instructions, where it selects a different opcode.
    if (opcode == 0x2b000000u || opcode == 0x6b000000u) opcode &= ~(1u << 29);
    if (opcode == 0x0b000000u || opcode == 0x4b000000u || opcode == 0x4a000000u) {
      const auto operation = opcode == 0x0b000000u ? FieldMutation::kAdd :
                             opcode == 0x4b000000u ? FieldMutation::kSubtract : FieldMutation::kXor;
      auto value = registers[left], operand = registers[right];
      if (operation != FieldMutation::kSubtract && value.origin == Origin::kOperand)
        std::swap(value, operand);
      if (value.origin == Origin::kRead && operand.origin == Origin::kOperand &&
          value.bits <= width && value.bits <= operand.bits) {
        value.origin = Origin::kChanged;
        value.operation = operation;
        registers[dst] = value;
      } else {
        registers[dst] = {};
      }
      continue;
    }
    // Integer unsigned-offset STR/LDR, including LDRSB/LDRSH/LDRSW.
    if ((word & 0x3f000000u) != 0x39000000u) return reject("unsupported_instruction");
    const unsigned bits = 8u << (word >> 30);
    const unsigned offset = immediate * (bits / 8);
    const unsigned kind = (word >> 22) & 3u;
    const bool store = kind == 0, sign = kind >= 2;
    const unsigned result = (bits == 64 || kind == 2) ? 64 : 32;
    if (sign && bits >= result) return reject("invalid_signed_load");
    if (left == 31) {
      if (offset + bits / 8 > frame || bits < 32 || sign) return reject("unsupported_spill");
      if (store) {
        barrier = pc + 4;
        const auto value = registers[dst];
        std::erase_if(stack, [&](const auto& entry) {
          return entry.first < offset + bits / 8 && offset < entry.first + entry.second.bits / 8;
        });
        if (value.bits == bits) stack[offset] = value;
      } else {
        const auto slot = stack.find(offset);
        registers[dst] = slot != stack.end() && slot->second.bits == bits ? slot->second : Value{};
      }
      continue;
    }
    if (registers[left].origin != Origin::kBuffer) return reject("unknown_base");
    reload_after_write |= registers[left].possibly_clobbered;
    const auto field = std::ranges::find_if(remaining, [&](const Access& access) {
      return !access.base && !access.stride && access.displacement == offset &&
             access.bits == bits && access.write == store;
    });
    if (field == remaining.end()) return reject("unexpected_field_access");
    if (field->signed_result != (sign ? result : 0)) return reject("unexpected_read_extension");
    if (stable && !registers[left].possibly_clobbered) stable->push_back(*field);
    remaining.erase(field);
    const auto path = "record0.field_" + std::to_string(offset) + ".";
    if (!store) {
      registers[dst] = {Origin::kRead, bits, pc, offset};
      if (bits < result)
        extensions.push_back({{"offset", pc}, {"bits", bits}, {"result_bits", result}, {"sign", sign}});
      methods.push_back(path + (sign ? "load_signed_le<" + std::to_string(result) + ">" : "load_le"));
      continue;
    }
    const auto& value = registers[dst];
    if (Updates(example.mutation)) {
      if (value.origin != Origin::kChanged || value.operation != example.mutation ||
          value.site < barrier || value.displacement != offset || value.bits != bits)
        return reject("unproven_update");
      updates.push_back({{"load_offset", value.site}, {"store_offset", pc}});
    } else {
      if (value.origin != Origin::kOperand || value.bits < bits) return reject("unproven_replacement");
      if (example.mutation == FieldMutation::kReplace && std::ranges::any_of(remaining,
          [&](const Access& access) { return !access.write && access.displacement == offset; }))
        return reject("replacement_before_read");
    }
    methods.push_back(path + "store_le");
    // The benchmark's external buffer is separate from the guest stack.
    // A binary-only analysis cannot assume this for all callers. Mark
    // only saved copies, never the pointer still live in a register.
    for (auto& [position, saved] : stack)
      if (saved.origin == Origin::kBuffer) saved.possibly_clobbered = true;
    barrier = pc + 4;
  }
  return reject("missing_return");
}

// Keep requested evidence in the denominator on a missing unit, unsupported
// instruction, or refused translation. Publication counts include duplicates.
inline void Score(Json& row, const Example& example, std::string_view code,
                  const abcd::artifact::Source* source, Json evidence) {
  auto& proof = row["mutation_evidence"];
  proof = std::move(evidence);
  const bool verified = proof.at("verified").get<bool>();
  auto& metrics = row["metrics"];
  auto ratio = [&](const string& name, std::size_t matched, std::size_t total) {
    metrics[name] = {{"matched", matched}, {"total", total}};
  };
  auto extensions = Json::array(), updates = Json::array();
  std::size_t published_accesses = 0;
  if (source) {
    for (const auto& item : source->field_extensions)
      extensions.push_back({{"offset", item.offset}, {"bits", item.bits},
                            {"result_bits", item.result_bits}, {"sign", item.sign}});
    for (const auto& item : source->field_updates)
      updates.push_back({{"load_offset", item.load_offset}, {"store_offset", item.store_offset}});
    for (const auto& field : source->address_fields)
      published_accesses += field.loads + field.stores;
  }
  std::size_t signed_reads = 0, unsigned_reads = 0;
  for (const auto& access : example.accesses) {
    if (access.signed_result) ++signed_reads;
    else if (!access.write && access.bits < 32) ++unsigned_reads;
  }
  const auto expected = signed_reads + unsigned_reads;
  const bool update = Updates(example.mutation);
  const bool extended = verified && extensions == proof.at("extensions");
  std::size_t matched_signed = 0, matched_unsigned = 0;
  if (verified) {
    const auto& required = proof.at("extensions");
    for (std::size_t i = 0; i < std::min(required.size(), extensions.size()); ++i) {
      if (extensions[i] != required[i]) continue;
      if (required[i].at("sign").get<bool>()) ++matched_signed;
      else ++matched_unsigned;
    }
  }
  const bool paired = verified && updates == proof.at("updates");
  const bool ordered = verified && row.contains("field_operations") &&
                       row.at("field_operations") == proof.at("methods");
  ratio("verified_mutations", verified, 1);
  const bool uncertain = verified && proof.at("base_reloaded_after_write").get<bool>();
  ratio("uncertain_base_reloads", uncertain, 1);
  ratio("preserved_uncertain_bases",
        uncertain && source && source->address_fields.empty() && extensions.empty() && updates.empty() &&
            !row.contains("field_operations"), uncertain);
  ratio("field_extensions", matched_signed + matched_unsigned, expected);
  ratio("published_field_extensions", matched_signed + matched_unsigned, extensions.size());
  ratio("signed_extensions", matched_signed, signed_reads);
  ratio("zero_extensions", matched_unsigned, unsigned_reads);
  ratio("signed_field_methods", ordered ? signed_reads : 0, signed_reads);
  ratio("field_method_sequences", ordered, 1);
  ratio("field_updates", paired && update, update);
  ratio("published_field_updates", paired ? updates.size() : 0, updates.size());
  ratio("non_updates", paired && source && !update, !update);
  const bool replacement = example.mutation == FieldMutation::kReplace;
  ratio("independent_replacements", paired && source && replacement, replacement);
  if (!source) {
    std::set<std::pair<unsigned, std::int64_t>> offsets;
    std::set<std::pair<unsigned, bool>> directions;
    for (const auto& access : example.accesses) {
      offsets.emplace(access.base, access.displacement);
      directions.emplace(access.base, access.write);
    }
    ratio("field_accesses", 0, example.accesses.size());
    ratio("field_offsets", 0, offsets.size());
    ratio("address_directions", 0, directions.size());
    ratio("parameter_layouts", 0, 1);
  }
  ratio("published_field_accesses", metrics.at("field_accesses").at("matched").get<std::size_t>(),
        published_accesses);
  const bool complete = source && ordered && paired && extended;
  ratio("mutation_sites", complete, 1);
  row["field_extensions"] = std::move(extensions);
  row["field_updates"] = std::move(updates);
  if (!complete)
    for (std::size_t at = 0; at + 4 <= code.size(); at += 4) row["linked_words"].push_back(Word(code, at));
}

// Check the guest against the source write independently of the host.
// Arithmetic modulo 2^64 followed by a narrow store keeps the low bits.
inline bool ExpectedBuffer(const Example& example, const Trial& trial, std::string_view record) {
  const auto store = std::ranges::find_if(example.accesses, &Access::write);
  if (store == example.accesses.end() || record.size() != record_size) return false;
  auto memory = trial.memory;
  std::uint64_t old = 0;
  for (unsigned i = 0; i < store->bits / 8; ++i)
    old |= std::uint64_t(memory.at(store->displacement + i)) << (8 * i);
  const auto input = trial.arguments[1];
  const auto value = example.mutation == FieldMutation::kAdd ? old + input :
                     example.mutation == FieldMutation::kSubtract ? old - input :
                     example.mutation == FieldMutation::kXor ? old ^ input : input;
  for (unsigned i = 0; i < store->bits / 8; ++i)
    memory.at(store->displacement + i) = static_cast<std::uint8_t>(value >> (8 * i));
  return std::ranges::equal(memory, record.substr(8), {}, {}, [](char c) { return std::uint8_t(c); });
}
}  // namespace quality::mutations
