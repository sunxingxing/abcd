// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "native_export.h"
#include "file_identity.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <span>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <variant>
#include <vector>

#include "abcd/artifact/callback_projection.h"
#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/dispatch_table.h"
#include "abcd/artifact/initial_text.h"
#include "abcd/artifact/frontend.h"
#include "abcd/artifact/itanium_name.h"
#include "abcd/artifact/record_view.h"
#include "abcd/artifact/return_uses.h"
#include "abcd/artifact/stack_aliases.h"

namespace abcd::tools {
namespace {
using Json = nlohmann::json;

using RequiredChain = artifact::RecoveryEvidence::ConditionalBody::NonreturningCall::LocalChain;

Json ExceptionBoundary();

const char* RequiredBinding(RequiredChain::Binding binding) {
  using Binding = RequiredChain::Binding;
  switch (binding) {
    case Binding::kLocalEntry: return "local_entry";
    case Binding::kPreemptible: return "preemptible";
    case Binding::kProcedureDefinition: return "procedure_definition";
  }
  throw std::logic_error("invalid required call binding");
}

// One selected suffix per physical implementation in this image. Stop at
// the first published step so long chains with many callers stay compact.
void DescribeRequiredPath(Json& steps, Json& endpoint, const RequiredChain& chain) {
  endpoint["entry_function"] = "function_" + std::to_string(chain.EntryFunction());
  endpoint["entry_binding"] = RequiredBinding(chain.entry_binding);
  if (chain.exception_boundaries) endpoint["exception_boundaries"] = chain.exception_boundaries;
  if (chain.endpoint_omits_handlers) endpoint["endpoint_exception_boundary"] = ExceptionBoundary();
  for (auto* path = &chain; path->step;) {
    const auto& step = *path->step;
    const auto owner = "function_" + std::to_string(step.function);
    if (steps.contains(owner)) break;
    const bool omits_handlers = path->exception_boundaries > step.suffix.get().exception_boundaries;
    path = &step.suffix.get();
    steps[owner] = {{"byte_offset", step.offset}, {"tail", step.tail},
                    {"target_function", "function_" + std::to_string(path->EntryFunction())},
                    {"binding", RequiredBinding(step.binding)}};
    if (omits_handlers) steps[owner]["exception_boundary"] = ExceptionBoundary();
  }
}

void DescribeEventSites(Json& record, const artifact::OpenPathEvidence& paths) {
  if (paths.data_barriers) record["data_barriers"] = paths.data_barriers;
  if (paths.other_barriers) record["other_barriers"] = paths.other_barriers;
  if (paths.execution_hints) record["execution_hints"] = paths.execution_hints;
  if (paths.system_hints) record["system_hints"] = paths.system_hints;
  if (paths.wait_sites) record["wait_sites"] = paths.wait_sites;
  if (paths.scalable_count_sites) record["scalable_count_sites"] = paths.scalable_count_sites;
  if (paths.scalable_vector_sites) record["scalable_vector_sites"] = paths.scalable_vector_sites;
  if (paths.predicated_memory_sites) record["predicated_memory_sites"] = paths.predicated_memory_sites;
}

void DescribeEventRequirements(Json& relation, const artifact::OpenPathEvidence& paths) {
  if (paths.data_barriers)
    relation["requires"].push_back("same_data_barrier_domain_access_and_interleaving");
  if (paths.other_barriers)
    relation["requires"].push_back("same_barrier_effects_completion_and_interleaving");
  if (paths.execution_hints)
    relation["requires"].push_back("same_scheduling_and_event_delivery_each_visit");
  if (paths.system_hints)
    relation["requires"].push_back("same_system_hint_effects_each_visit");
  if (paths.wait_sites)
    relation["requires"].push_back("same_wait_state_deadline_block_wakeup_or_trap_each_visit");
  if (paths.scalable_count_sites || paths.scalable_vector_sites)
    relation["requires"].push_back("same_scalable_length_or_access_trap_each_visit");
  if (paths.predicated_memory_sites)
    relation["requires"].push_back("same_active_lanes_in_address_order_store_prefix_and_load_commit_after_success");
}

void DescribeSystemRequirements(Json& relation, const artifact::OpenPathEvidence& paths) {
  if (paths.system_register_sites)
    relation["requires"].push_back("same_system_register_access_at_pc_including_permissions_and_faults");
  if (paths.system_instruction_sites)
    relation["requires"].push_back("same_system_instruction_at_pc_including_storage_effects_permissions_and_faults");
}

void DescribeVectorRequirements(Json& relation, const artifact::OpenPathEvidence& paths) {
  if (paths.vector_access_sites)
    relation["requires"].push_back("same_vector_access_check_each_visit_or_always_enabled");
  if (paths.floating_sites) {
    relation["requires"].push_back("same_effective_fpcr_fpsr_standard_scalar_mode_each_visit");
    relation["requires"].push_back("same_terminal_fp_trap_at_vector_access_pc");
    if (paths.packed_floating_sites)
      relation["requires"].push_back("same_low_to_high_fp_lane_traps_before_vector_commit");
  }
}

void DescribeFloatingSites(Json& record, const artifact::OpenPathEvidence& paths) {
  if (paths.floating_sites) record["floating_sites"] = paths.floating_sites;
  if (paths.packed_floating_sites) record["packed_floating_sites"] = paths.packed_floating_sites;
}

// Match the event environment per occurrence, including
// monitor interference across a call or loop backedge.
void DescribeMemoryRequirements(Json& relation, const artifact::OpenPathEvidence& paths) {
  DescribeEventRequirements(relation, paths);
  if (paths.ordered_accesses)
    relation["requires"].push_back("same_memory_order_and_external_interleaving");
  if (paths.atomic_updates)
    relation["requires"].push_back("same_indivisible_update_order_interleaving_and_fault_before_commit");
  if (paths.compare_exchanges)
    relation["requires"].push_back("compare_at_access_width_write_only_on_match_return_old_value");
  if (paths.monitor_steps)
    relation["requires"].push_back("same_monitor_state_interference_and_exclusive_outcomes");
}

void DescribeAccessRequirements(Json& relation, const artifact::OpenPathEvidence& paths) {
  DescribeMemoryRequirements(relation, paths);
  if (paths.prefetch_sites)
    relation["requires"].push_back("same_nonfaulting_prefetch_hints_without_data_transfer");
  if (paths.pointer_operations)
    relation["requires"].push_back("same_pointer_operations_at_pc_including_mode_and_faults");
  if (paths.link_operations)
    relation["requires"].push_back("same_link_operations_at_pc_including_authentication_and_faults");
  if (paths.terminal_traps)
    relation["requires"].push_back("same_terminal_trap_at_runtime_pc");
  if (paths.landing_checks)
    relation["requires"].push_back("same_landing_policy_and_branch_state_each_visit");
  DescribeVectorRequirements(relation, paths);
  DescribeSystemRequirements(relation, paths);
}

void DescribeAccessSites(Json& record, const artifact::OpenPathEvidence& paths) {
  DescribeFloatingSites(record, paths);
  if (paths.system_register_sites)
    record["system_register_sites"] = paths.system_register_sites;
  if (paths.system_instruction_sites)
    record["system_instruction_sites"] = paths.system_instruction_sites;
  DescribeEventSites(record, paths);
  if (paths.ordered_accesses)
    record["ordered_accesses"] = paths.ordered_accesses;
  if (paths.atomic_updates)
    record["atomic_updates"] = paths.atomic_updates;
  if (paths.compare_exchanges)
    record["compare_exchanges"] = paths.compare_exchanges;
  if (paths.monitor_steps)
    record["monitor_steps"] = paths.monitor_steps;
  if (paths.landing_checks)
    record["landing_checks"] = paths.landing_checks;
  if (paths.prefetch_sites)
    record["prefetch_sites"] = paths.prefetch_sites;
  if (paths.pointer_operations)
    record["pointer_operations"] = paths.pointer_operations;
  if (paths.link_operations)
    record["link_operations"] = paths.link_operations;
  if (paths.terminal_traps)
    record["terminal_traps"] = paths.terminal_traps;
}

// Physical containment supplies no callable binding.
void DescribeLanding(Json& view, const char* field, artifact::CodeLocation location,
                     artifact::VirtualAddress target) {
  view[field] = {{"linked_target_va", target.value}, {"function", "function_" + std::to_string(location.function)},
                 {"byte_offset", location.offset}, {"scope", "physical_only"}};
}

void DescribeLanding(Json& view, const char* field, const artifact::Backend& backend,
                     artifact::VirtualAddress target) {
  if (const auto location = backend.LocateCode(target))
    DescribeLanding(view, field, *location, target);
}

void DescribeLanding(Json& view, const char* field, const artifact::Backend& backend,
                     const artifact::Address& start, std::size_t offset, std::int64_t displacement) {
  const auto* base = std::get_if<artifact::VirtualAddress>(&start);
  if (!base || offset > UINT64_MAX - base->value) return;
  const auto target = artifact::RelativeTarget(base->value + offset, displacement);
  if (target) DescribeLanding(view, field, backend, artifact::VirtualAddress{*target});
}

void DescribeBoundaries(Json& view, const artifact::Backend& backend, const artifact::Address& start,
                        std::span<const artifact::RecoveryEvidence::InstructionBoundary> stops,
                        std::span<const artifact::RecoveryEvidence::JumpBoundary> jumps) {
  if (!stops.empty() || !jumps.empty()) view["continuation"] = "bounded_paths";
  for (const auto& stop : stops) {
    Json boundary{{"byte_offset", stop.offset}, {"reason", stop.reason}};
    if (stop.taken_displacement) {
      boundary["taken_displacement"] = *stop.taken_displacement;
      DescribeLanding(boundary, "taken_location", backend, start, stop.offset, *stop.taken_displacement);
    }
    view["instruction_boundaries"].push_back(std::move(boundary));
  }
  for (const auto& jump : jumps)
    view["jump_boundaries"].push_back({{"byte_offset", jump.offset}, {"target_register", jump.target_register}});
}

std::string Dump(const Json& value) {
  return value.dump(-1, ' ', false, Json::error_handler_t::replace);
}

void DescribeLoadPart(Json& node, artifact::LoadPart part) {
  if (part != artifact::LoadPart::kSingle)
    node["pair_element"] = part == artifact::LoadPart::kFirst ? 0 : 1;
}

Json DescribeTargetLoad(const artifact::TargetLoadOperand& load, unsigned bits = 64) {
  Json origin{{"byte_offset", load.offset}, {"displacement", load.displacement}, {"bits", bits}};
  if (load.stack) origin["stack_base"] = true;
  else origin["base_register"] = load.base;
  DescribeLoadPart(origin, load.part);
  if (load.index_width)
    origin["index"] = {{"register", load.index}, {"width", load.index_width},
                       {"signed", load.index_signed}, {"scale", load.scale}};
  return origin;
}

std::string LoadAddressText(const Json& load) {
  auto text = load.contains("stack_base") ? std::string("[sp") : "[reg" + load.at("base_register").dump();
  const auto displacement = load.at("displacement").get<std::int64_t>();
  if (displacement) text += (displacement > 0 ? " + " : " ") + std::to_string(displacement);
  if (const auto index = load.find("index"); index != load.end())
    text += std::string(index->at("signed").get<bool>() ? " + i" : " + u") +
            index->at("width").dump() + "(reg" + index->at("register").dump() +
            ") * " + index->at("scale").dump();
  return text + "]";
}

Json DescribePcBase(std::size_t offset, unsigned shift, std::uint64_t value) {
  return {{"pc_offset", offset}, {"alignment", std::uint64_t{1} << shift},
          {"addend", std::bit_cast<std::int64_t>(value)}};
}

std::string PcBaseText(const Json& base) {
  const auto pc = "pc(+" + base.at("pc_offset").dump() + ")";
  const auto& alignment = base.at("alignment");
  auto text = alignment == 1 ? pc : "align_down(" + pc + ", " + alignment.dump() + ")";
  const auto delta = base.at("addend").get<std::int64_t>();
  if (delta) text += (delta > 0 ? " + " : " ") + std::to_string(delta);
  return text;
}

Json DescribeAddressExpression(const artifact::TargetLoad::TableBase& base) {
  if (base.pc_offset) return DescribePcBase(*base.pc_offset, base.alignment_shift, base.value);
  return {{"absolute", base.value}};
}

std::string AddressExpressionText(const Json& expression) {
  return expression.contains("absolute") ? expression.at("absolute").dump() : PcBaseText(expression);
}

Json DescribeEntryAddress(const artifact::EntryAddress& base);
void DescribeIndex(Json& item, const artifact::AddressIndex& index);

Json DescribeBaseOrigin(const artifact::ReadingCall::BaseSource& base) {
  using enum artifact::ReadingCall::BaseSource::Kind;
  switch (base.kind) {
    case kPcRelative: {
      auto source = DescribePcBase(base.offset, base.alignment_shift, base.value);
      source["kind"] = "pc_relative";
      return source;
    }
    case kConstant:
      if (base.computed_index)
        return {{"kind", "constant_term"}, {"byte_offset", base.offset}, {"value", base.value}};
      return {{"kind", "constant"}, {"byte_offset", base.offset}, {"absolute", base.value}};
    case kEntry: return DescribeEntryAddress({base.reg, std::bit_cast<std::int64_t>(base.value)});
    case kRegisterAtCalculation: {
      Json node{{"register", base.reg}, {"byte_offset", base.offset}};
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
    case kStackPointer:
    case kResponseStackPointer:
    case kLatestResponseStackPointer: {
      Json node{{"kind", base.kind == kStackPointer ? "stack_pointer" :
                         base.kind == kResponseStackPointer ? "response_stack_pointer" :
                                                             "latest_response_stack_pointer"}};
      if (base.kind != kLatestResponseStackPointer) node["byte_offset"] = base.offset;
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
    case kLanding:
    case kLatestResponse:
    case kLandingOrResponse: {
      const auto* kind = base.kind == kLanding ? "landing" :
                         base.kind == kLatestResponse ? "latest_normal_return" : "landing_or_normal_return";
      Json node{{"kind", kind}, {"register", base.reg}};
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
    case kSelection: {
      const auto& pick = base.selection.value();
      Json node{{"kind", "selection"}, {"byte_offset", base.offset}, {"nzcv_mask", pick.true_flags}};
      if (pick.when_true) node["true_register"] = *pick.when_true;
      else node["true_constant"] = 0;
      if (pick.when_false) node["false_register"] = *pick.when_false;
      else node["false_constant"] = 0;
      using enum artifact::ReadingCall::BaseSource::Selection::Action;
      switch (pick.action) {
        case kIdentity: node["false_action"] = "identity"; break;
        case kIncrement: node["false_action"] = "increment"; break;
        case kInvert: node["false_action"] = "invert"; break;
        case kNegate: node["false_action"] = "negate"; break;
      }
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
    case kLoad: {
      Json node{{"kind", "load"}, {"byte_offset", base.offset}};
      DescribeLoadPart(node, base.part);
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
    case kNormalResponse: {
      Json node{{"kind", "normal_response"}, {"byte_offset", base.offset}, {"register", base.reg}};
      if (base.value) node["addend"] = std::bit_cast<std::int64_t>(base.value);
      return node;
    }
  }
  throw std::logic_error("unknown address source");
}

void DescribeComputedIndex(Json& node, const std::optional<artifact::EvaluatedIndex>& term) {
  if (term) {
    auto& index = node["computed_index"];
    DescribeIndex(index, term->index);
    index["index_offset"] = term->offset;
  }
}

Json DescribeBaseSource(const artifact::ReadingCall::BaseSource& base) {
  auto node = DescribeBaseOrigin(base);
  DescribeComputedIndex(node, base.computed_index);
  return node;
}

void DescribeBaseObservation(Json& node, const artifact::ReadingCall::BaseSource& source,
                             const char* origin_key, const char* calculation_key) {
  const bool calculation = source.kind == artifact::ReadingCall::BaseSource::Kind::kRegisterAtCalculation;
  node[calculation ? calculation_key : origin_key] = DescribeBaseSource(source);
}

void WritePhysicalIndex(std::ostream& out, const Json& index) {
  out << (index.at("subtract") ? " - " : " + ") << (index.at("sign_extend") ? "i" : "u")
      << index.at("index_bits") << "(reg" << index.at("index_register") << ") * "
      << index.at("stride_bytes");
  if (index.contains("index_offset")) out << " (index at +" << index.at("index_offset") << ")";
  else out << " (index at access)";
}

void WriteAddressAddend(std::ostream& out, const Json& base) {
  if (base.contains("addend")) {
    const auto delta = base.at("addend").get<std::int64_t>();
    out << (delta > 0 ? " + " : " ") << delta;
  }
}

void WriteEntryAddress(std::ostream& out, const Json& base) {
  out << "entry reg" << base.at("register");
  WriteAddressAddend(out, base);
  if (base.contains("index_bits"))
    out << (base.at("subtract") ? " - " : " + ") << (base.at("sign_extend") ? "i" : "u")
        << base.at("index_bits") << "(entry reg" << base.at("index_register") << ") * "
        << base.at("stride_bytes");
}

void WriteBaseSource(std::ostream& out, const Json& base, std::string_view role = "base") {
  out << ", " << role << " from ";
  if (base.at("kind") == "entry") WriteEntryAddress(out, base);
  else if (base.at("kind") == "stack_pointer") {
    out << "sp at +" << base.at("byte_offset");
    WriteAddressAddend(out, base);
  }
  else if (base.at("kind") == "response_stack_pointer" || base.at("kind") == "latest_response_stack_pointer") {
    if (base.contains("byte_offset")) out << "sp after normal response at +" << base.at("byte_offset");
    else out << "sp after latest normal response";
    WriteAddressAddend(out, base);
  }
  else if (base.at("kind") == "selection") {
    const auto& action = base.at("false_action");
    out << "selection at +" << base.at("byte_offset") << " (NZCV mask " << base.at("nzcv_mask") << " ? ";
    if (base.contains("true_register")) out << "reg" << base.at("true_register");
    else out << '0';
    out << " : ";
    if (action == "invert") out << '~';
    if (action == "negate") out << '-';
    if (base.contains("false_register")) out << "reg" << base.at("false_register");
    else out << '0';
    if (action == "increment") out << " + 1";
    out << ')';
    WriteAddressAddend(out, base);
  }
  else if (base.at("kind") == "landing") {
    out << "landing reg" << base.at("register");
    WriteAddressAddend(out, base);
  } else if (base.at("kind") == "latest_normal_return") {
    out << "reg" << base.at("register") << " after latest normal response";
    WriteAddressAddend(out, base);
  } else if (base.at("kind") == "landing_or_normal_return") {
    out << "reg" << base.at("register") << " at latest landing or normal response";
    WriteAddressAddend(out, base);
  } else if (base.at("kind") == "load") {
    out << "load at +" << base.at("byte_offset");
    if (base.contains("pair_element")) out << " element " << base.at("pair_element");
    WriteAddressAddend(out, base);
  }
  else if (base.at("kind") == "pc_relative") out << PcBaseText(base);
  else if (base.at("kind") == "constant")
    out << "constant " << base.at("absolute") << " at +" << base.at("byte_offset");
  else if (base.at("kind") == "constant_term")
    out << "constant term " << base.at("value") << " at +" << base.at("byte_offset");
  else {
    out << "reg" << base.at("register") << " after normal response at +" << base.at("byte_offset");
    WriteAddressAddend(out, base);
  }
  if (auto index = base.find("computed_index"); index != base.end()) WritePhysicalIndex(out, *index);
}

void WriteObservedFields(std::ostream& out, const Json& members, const artifact::ReadingInput* stack,
                         bool single = false);

std::string CandidateCondition(const Json& candidate) {
  const auto origin = candidate.at("requires_base") == "object_definition" ? "object definition" : "initial data";
  return std::string("candidate if loaded base equals ") + origin + " at " + candidate.at("base_va").dump();
}

void WriteBaseSlot(std::ostream& out, const Json& load) {
  if (const auto address = load.find("linked_address"); address != load.end()) {
    out << ", linked address " << address->at("va") << " if load bias is a multiple of "
        << address->at("requires_bias_multiple_of");
    if (const auto slot = load.find("slot_import"); slot != load.end()) {
      out << ", declared " << (slot->at("weak").get<bool>() ? "weak " : "")
          << slot->at("kind").get_ref<const std::string&>() << " import "
          << slot->at("name").dump(-1, ' ', true, Json::error_handler_t::replace);
    } else if (const auto object = load.find("object_definition"); object != load.end()) {
      out << ", declared " << (object->at("weak").get<bool>() ? "weak " : "")
          << "object definition "
          << object->at("name").dump(-1, ' ', true, Json::error_handler_t::replace)
          << " at linked address " << object->at("definition_va")
          << " (" << object->at("bytes") << " bytes)";
    } else if (const auto initial = load.find("initial_data_va"); initial != load.end()) {
      out << ", initial linked data address " << *initial;
    }
  }
}

void WriteBaseCalculation(std::ostream& out, const Json& base, std::string_view role = "base") {
  out << ", " << role << " calculated at +" << base.at("byte_offset") << " using reg" << base.at("register");
  WriteAddressAddend(out, base);
  if (auto index = base.find("computed_index"); index != base.end()) WritePhysicalIndex(out, *index);
}

void WriteBaseJoins(std::ostream& out, Json& view, std::span<const artifact::JumpRegion::BaseJoin> joins) {
  using Join = artifact::JumpRegion::BaseJoin;
  using Edge = Join::Incoming::Edge;
  for (std::size_t id = 0; id < joins.size(); ++id) {
    const auto& join = joins[id];
    Json node{{"byte_offset", join.offset}, {"register", join.reg}, {"loads", join.loads}};
    out << "// Base join at +" << join.offset << " reg" << join.reg << " (#" << id << ")";
    for (auto offset : join.loads) out << ", load at +" << offset;
    out << '\n';
    for (const auto& input : join.incoming) {
      const auto* edge = input.edge == Edge::kLanding ? "landing" : input.edge == Edge::kTaken ? "taken" :
                         input.edge == Edge::kResume ? "resume" : "fallthrough";
      Json row{{"edge", edge}, {"byte_offset", input.offset}};
      out << "//   " << edge << " at +" << input.offset;
      if (const auto* source = std::get_if<artifact::ReadingCall::BaseSource>(&input.value)) {
        DescribeBaseObservation(row, *source, "source", "calculation");
        if (row.contains("calculation")) WriteBaseCalculation(out, row.at("calculation"));
        else WriteBaseSource(out, row.at("source"));
      } else if (const auto* load = std::get_if<Join::Load>(&input.value)) {
        auto& read = row["load"] = DescribeTargetLoad(load->operand);
        read["value_known"] = false;
        out << ", load at +" << load->operand.offset << " from " << LoadAddressText(read);
        if (read.contains("pair_element")) out << " element " << read.at("pair_element");
        if (load->addend || load->index) {
          if (load->addend) row["addend"] = std::bit_cast<std::int64_t>(load->addend);
          DescribeComputedIndex(row, load->index);
          out << ", loaded value";
          WriteAddressAddend(out, row);
          if (load->index) WritePhysicalIndex(out, row.at("computed_index"));
        }
      } else if (const auto* prior = std::get_if<Join::Reference>(&input.value)) {
        row["join"] = prior->index;
        out << ", join #" << prior->index;
      } else {
        row["unknown"] = true;
        out << ", unknown";
      }
      out << '\n';
      node["incoming"].push_back(std::move(row));
    }
    view["target_base_joins"].push_back(std::move(node));
  }
}

void WriteBaseLoads(std::ostream& out, const Json& view) {
  if (const auto selections = view.find("target_base_selections"); selections != view.end()) {
    for (const auto& selection : *selections) {
      out << "// Selection at +" << selection.at("byte_offset");
      if (selection.contains("flags_offset")) out << ", flags last written at +" << selection.at("flags_offset");
      if (selection.contains("condition_holds"))
        out << (selection.at("condition_holds").get<bool>() ? ", condition always true" : ", condition always false");
      if (selection.contains("true_source")) WriteBaseSource(out, selection.at("true_source"), "true input");
      if (const auto step = selection.find("true_calculation"); step != selection.end())
        WriteBaseCalculation(out, *step, "true input");
      if (selection.contains("false_source")) WriteBaseSource(out, selection.at("false_source"), "false input");
      if (const auto step = selection.find("false_calculation"); step != selection.end())
        WriteBaseCalculation(out, *step, "false input");
      out << ". Inputs before selection.\n";
    }
  }
  if (const auto loads = view.find("target_base_loads"); loads != view.end()) {
    for (const auto& load : *loads) {
      out << (load.contains("selection_input_only") ? "// Selection input load at +" : "// Pointer load at +")
          << load.at("byte_offset") << " from " << LoadAddressText(load)
          << " (registers at load)";
      if (load.contains("pair_element")) out << ", element " << load.at("pair_element");
      if (const auto base = load.find("base_source"); base != load.end()) WriteBaseSource(out, *base);
      if (const auto step = load.find("base_calculation"); step != load.end()) WriteBaseCalculation(out, *step);
      WriteBaseSlot(out, load);
      if (const auto candidate = load.find("base_candidate"); candidate != load.end()) {
        out << ", " << CandidateCondition(*candidate);
        WriteBaseSlot(out, *candidate);
      }
      if (const auto fields = load.find("pointee_accesses"); fields != load.end()) {
        out << ", observed accesses through loaded pointer";
        WriteObservedFields(out, *fields, nullptr);
      }
      out << ". Loaded value unknown.\n";
      if (const auto sites = load.find("pointee_sites"); sites != load.end()) {
        for (const auto& site : *sites) {
          const bool indexed = site.contains("index_register");
          if (!indexed && load.contains("pointee_accesses")) continue;
          out << "// +" << site.at("offset") << " through pointer loaded at +" << load.at("byte_offset");
          if (load.contains("pair_element")) out << " element " << load.at("pair_element");
          if (indexed) {
            WritePhysicalIndex(out, site);
          } else {
            out << " (unmerged fixed access)";
          }
          WriteObservedFields(out, site, nullptr, true);
          out << '\n';
        }
      }
    }
  }
}

Json DescribeEntryAddress(const artifact::EntryAddress& base) {
  Json source{{"kind", "entry"}, {"register", base.base}};
  if (base.displacement) source["addend"] = base.displacement;
  DescribeIndex(source, base.index);
  return source;
}

// Describe the operands at the original load, without rereading memory
// or implying the observed index domain covers an array of that length.
void DescribeLoad(Json& origin, std::string& header, const artifact::TargetLoad& load) {
  if (load.base_source) {
    origin["base_source_index"] = *load.base_source;
    header += ", base from source #" + std::to_string(*load.base_source);
  }
  if (load.base_read) {
    origin["base_read"] = *load.base_read;
    header += ", base from prior load #" + std::to_string(*load.base_read);
  }
  if (load.table_base) {
    const auto& base = *load.table_base;
    auto& operand = origin[load.index_width ? "table_base" : "address_base"];
    header += ", reg" + std::to_string(load.base) + " = ";
    operand = DescribeAddressExpression(base);
    header += AddressExpressionText(operand);
  }
  if (load.entry_base) {
    auto& source = origin["base_source"] = DescribeEntryAddress(*load.entry_base);
    std::ostringstream note;
    WriteBaseSource(note, source);
    header += note.str();
  }
  if (load.index_upper) {
    origin["index"]["upper_inclusive"] = *load.index_upper;
    header += ", index in [0, " + std::to_string(*load.index_upper) + "]";
  }
}

std::string_view DescribeFrame(artifact::ExitFrame frame) {
  using enum artifact::ExitFrame;
  switch (frame) {
    case kRestored: return "restored";
    case kSignedLink: return "signed_link_exit";
    case kStackOffset: return "unbalanced_stack";
    case kDirtyRegister: return "unrestored_register";
    case kUnchecked: return "unchecked";
  }
  return "unchecked";
}

// The machine entry actually published for this image. Profile-specific
// adapters require independent host confirmation and cannot be substituted.
enum class LoadedEntry : std::uint8_t { kNone, kBody, kPrefix, kLeaf, kProfileOnly };

struct JumpSource {
  std::size_t function, offset;
  unsigned reg;
  std::uint64_t upper;
};

struct LocalJumps {
  std::set<std::size_t> offsets;
  std::map<std::size_t, std::size_t> site_tables;

  std::string Guard(std::size_t function) const {
    const auto id = std::to_string(function) + "ull";
    std::string text =
        "// Continue from an actual entry stop with the same physical state.\n"
        "  const auto lookup_landing = [&](unsigned long long at, auto&& read,\n"
        "                                  unsigned long long fallback) -> unsigned long long {\n"
        "    switch (at) {\n";
    for (const auto& [site, table] : site_tables) {
      text += "      case " + std::to_string(site) + "ull: {\n"
              "        const auto target = relative_jump_table_" + std::to_string(table) +
              "_at(" + id + ", at, bias, read);\n"
              "        if (target.known && target.function == " + id + ") return target.byte_offset;\n"
              "        return ~0ull;\n"
              "      }\n";
    }
    return text + "    }\n    return fallback;\n  };\n"
                  "  const auto landing_offset = lookup_landing(jump_offset, read_register, ~0ull);\n";
  }
};

// One address may occur in multiple slots. Its lowest index suffices
// for the site's inclusive upper bound. Never read the table a second
// time or infer a tail call from an exact physical entry.
class JumpLandings {
 public:
  bool Include(const artifact::Backend& backend, const artifact::RelativeCodeSlot& slot) {
    auto [it, fresh] = first_.try_emplace(slot.target.value, Landing{slot.index, {}});
    auto& [first, location] = it->second;
    if (fresh) location = backend.LocateCode(slot.target);
    else first = std::min(first, slot.index);
    return location.has_value();
  }
  bool Empty() const { return first_.empty(); }

  // A source excludes only its own entry. The two lowest indices for
  // distinct entry owners therefore suffice for every site's domain.
  // Keep source order for the generated binary search.
  void FilterHandoffs(std::vector<JumpSource>& sites) const {
    if (sites.empty()) return;
    using Entry = std::pair<std::uint64_t, std::size_t>;
    std::optional<Entry> first, second;
    for (const auto& [address, landing] : first_) {
      if (!landing.location || landing.location->offset) continue;
      const Entry entry{landing.first, landing.location->function};
      if (!first || entry < *first) {
        if (first && first->second != entry.second) second = first;
        first = entry;
      } else if (entry.second != first->second && (!second || entry < *second)) {
        second = entry;
      }
    }
    std::erase_if(sites, [&](const JumpSource& site) {
      const auto& target = first && first->second == site.function ? second : first;
      return !target || target->first > site.upper;
    });
  }

  void CollectLocal(std::size_t table, std::span<const JumpSource> sites,
                    std::map<std::size_t, LocalJumps>& local) const {
    std::map<std::size_t, std::uint64_t> upper;
    for (const auto& site : sites)
      upper[site.function] = std::max(upper[site.function], site.upper);
    for (const auto& [address, landing] : first_) {
      if (!landing.location) continue;
      const auto& [function, offset] = *landing.location;
      const auto it = upper.find(function);
      if (it != upper.end() && landing.first <= it->second)
        local[function].offsets.insert(offset);
    }
    for (const auto& site : sites)
      local[site.function].site_tables.emplace(site.offset, table);
  }

  // Source sites are in function and byte-offset order. Share one target
  // lookup across all sites, with no edge expansion and no guest calls.
  static std::string SiteLookup(const std::string& name, std::span<const JumpSource> sites) {
    std::string text =
        "\n// Observe the target register at the verified stop. No guest transfer.\n"
        "template<class ReadRegister>\ninline " + name + "_location " + name +
        "_at(unsigned long long source, unsigned long long at,\n"
        "    unsigned long long bias, ReadRegister&& read_register) {\n"
        "  struct Site { unsigned long long function, offset, reg, upper; };\n"
        "  static constexpr Site sites[] = {\n";
    for (const auto& s : sites)
      text += "    {" + std::to_string(s.function) + ", " + std::to_string(s.offset) + ", " +
              std::to_string(s.reg) + ", " + std::to_string(s.upper) + "ull},\n";
    return text +
        "  };\n"
        "  unsigned long long lo = 0, hi = sizeof(sites) / sizeof(Site);\n"
        "  while (lo < hi) {\n"
        "    auto mid = lo + (hi - lo) / 2;\n"
        "    const auto& site = sites[mid];\n"
        "    if (source == site.function && at == site.offset) {\n"
        "      return " + name + "(read_register(site.reg), bias, site.upper);\n"
        "    }\n"
        "    if (source < site.function || (source == site.function && at < site.offset)) hi = mid;\n"
        "    else lo = mid + 1;\n"
        "  }\n"
        "  return {};\n"
        "}\n";
  }

  static std::string Handoff(std::size_t group, std::span<const JumpSource> sites) {
    const auto name = "jump_table_" + std::to_string(group);
    return SiteLookup(name, sites) +
        "\n// Only a restored frame and another physical entry qualify for handoff.\n"
        "template<class ReadRegister>\ninline " + name + "_location " + name +
        "_handoff(unsigned long long source, unsigned long long at,\n"
        "    unsigned long long bias, ReadRegister&& read_register) {\n"
        "  const auto target = " + name + "_at(source, at, bias, read_register);\n"
        "  if (target.known && target.function != source && !target.byte_offset) return target;\n"
        "  return {};\n"
        "}\n" + Follow(name);
  }

  // Bind a matched physical destination to its machine adapter, never
  // to a source signature. The host commits only after both lookups.
  std::string LoadedHandoff(std::size_t group, std::span<const JumpSource> sites,
                            std::span<const LoadedEntry> entries, Json& table) const {
    if (sites.empty()) return {};
    const auto widest = std::ranges::max_element(sites, {}, &JumpSource::upper);
    std::optional<std::uint64_t> other;
    for (const auto& site : sites)
      if (site.function != widest->function && (!other || site.upper > *other)) other = site.upper;
    std::map<LoadedEntry, std::vector<std::size_t>> routes;
    for (const auto& [address, landing] : first_) {
      const auto& target = landing.location;
      if (!target || target->offset || target->function >= entries.size()) continue;
      const auto id = target->function;
      // The widest source can reach every other entry in its domain.
      // Its own entry requires a second source with sufficient reach.
      if (id == widest->function ? !other || landing.first > *other : landing.first > widest->upper)
        continue;
      const auto kind = entries[id];
      if (kind == LoadedEntry::kLeaf || kind == LoadedEntry::kBody || kind == LoadedEntry::kPrefix)
        routes[kind].push_back(id);
    }
    return LoadedRoutes("jump_table_" + std::to_string(group), routes, table);
  }

  static std::string LoadedRoutes(const std::string& name,
                                  const std::map<LoadedEntry, std::vector<std::size_t>>& routes,
                                  Json& table) {
    if (routes.empty()) return {};
    auto& proof = table["loaded_handoff"];
    proof = {{"entry", name + "_try_loaded"}, {"automatic", false},
             {"requires", {"same_loaded_instance", "verified_entry_stop", "host_branch_confirmation"}},
             {"hit", "one_machine_adapter"}, {"miss", "unchanged_state"}};
    std::string text =
        "\n// One original jump. A hit delegates completion to the selected machine adapter.\n"
        "template<class State, class Instance, class ReadRegister, class Enter>\n"
        "[[nodiscard]] inline " + name + "_step " + name + "_try_loaded(" + name + "_stop from,\n"
        "    State& s, Instance& env, ReadRegister&& read_register, Enter&& enter) {\n"
        "  using Step = " + name + "_step;\n"
        "  unsigned long long loaded = 0;\n"
        "  const auto next = " + name + "_handoff(from.function, from.byte_offset, env.image_load_bias(),\n"
        "      [&](unsigned reg) { return loaded = read_register(reg); });\n"
        "  if (!next.known) return Step::stopped;\n"
        "  auto commit = [&] { return enter(from, loaded, next.function); };\n"
        "  switch (next.function) {\n";
    for (const auto& [kind, ids] : routes) {
      const bool leaf = kind == LoadedEntry::kLeaf, prefix = kind == LoadedEntry::kPrefix;
      proof[leaf ? "loaded_leaves" : prefix ? "loaded_prefixes" : "loaded_dispatch"] = ids.size();
      const std::string method = leaf ? "try_leaf_if" : prefix ? "try_prefix_if" : "try_entry_if";
      const auto invoke = "env." + method + "(s, loaded, commit)";
      for (const auto id : ids) text += "    case " + std::to_string(id) + "ull:\n";
      text += "      if constexpr (requires { " + invoke + "; })\n"
              "        if (" + invoke + ") return Step::departed;\n"
              "      return Step::declined;\n";
    }
    return text + "    default: return Step::declined;\n  }\n}\n";
  }

  // Include each body once. Separate lambda scopes isolate function-local
  // labels. The host commits a branch only after selecting an eligible body.
  std::string Prefixes(std::span<const JumpSource> sites,
                       std::span<const std::uint8_t> eligible) const {
    std::set<std::size_t> functions;
    std::uint64_t upper = 0;
    for (const auto& site : sites) {
      upper = std::max(upper, site.upper);
      if (eligible[site.function]) functions.insert(site.function);
    }
    // Every source is already included if eligible. A different entry
    // need only occur in the union of the restored sites' index domains.
    // SiteLookup still checks the particular source before any transfer.
    for (const auto& [address, landing] : first_) {
      const auto& target = landing.location;
      if (target && !target->offset && landing.first <= upper &&
          target->function < eligible.size() && eligible[target->function])
        functions.insert(target->function);
    }
    std::string text;
    for (const auto function : functions) {
      const auto id = std::to_string(function);
      text += "case " + id + "ull: {\n"
              "  if (!enter()) return Step::declined;\n"
              "  const auto result = [&]() {\n"
              "#include \"function_" + id + ".entry.inc\"\n"
              "  }();\n"
              "  if (!result.stopped) return Step::departed;\n"
              "  offset = result.byte_offset;\n"
              "  return Step::stopped;\n"
              "}\n";
    }
    return text;
  }

  // Start at an actual stop, never replay a prefix. The environment owns
  // both the original branch and execution of the next entry. A non-local
  // completion cannot be represented as a new stop at the old site.
  static std::string Follow(const std::string& name) {
    return "\nstruct " + name + "_stop { unsigned long long function, byte_offset; };\n"
        "enum class " + name + "_step { declined, stopped, departed };\n"
        "template<class ReadRegister, class Advance>\n"
        "inline " + name + "_step " + name + "_follow(" + name + "_stop& current,\n"
        "    unsigned long long bias, ReadRegister&& read_register, Advance&& advance) {\n"
        "  for (;;) {\n"
        "    unsigned long long loaded = 0;\n"
        "    const auto next = " + name + "_handoff(current.function, current.byte_offset, bias,\n"
        "        [&](unsigned reg) { return loaded = read_register(reg); });\n"
        "    if (!next.known) return " + name + "_step::stopped;\n"
        "    unsigned long long offset = ~0ull;\n"
        "    const auto outcome = advance(" + name + "_stop{current}, loaded, next.function, offset);\n"
        "    if (outcome != " + name + "_step::stopped) return outcome;\n"
        "    if (offset == ~0ull) return " + name + "_step::departed;\n"
        "    current = {next.function, offset};\n"
        "  }\n"
        "}\n";
  }

  std::string Render(const std::string& name,
                     std::uint64_t alignment, Json& table) const {
    std::string cases;
    auto owners = Json::array();
    for (const auto& [address, landing] : first_) {
      const auto& [first, location] = landing;
      if (!location) continue;
      const auto function = std::to_string(location->function);
      const auto offset = std::to_string(location->offset);
      owners.push_back({{"linked_target_va", address}, {"first_index", first},
                        {"function", "function_" + function}, {"byte_offset", location->offset}});
      cases += "    case " + std::to_string(address) + "ull: // function_" + function +
               (location->offset ? " + " + offset : "") + "\n";
      if (first) cases += "      if (upper < " + std::to_string(first) + "ull) return {};\n";
      cases += "      return {true, " + function + ", " + offset + "ull};\n";
    }
    if (owners.empty()) return {};
    table["jump_landings"] = std::move(owners);
    return "// Physical location only. Use the target register at the jump, the image load bias\n"
           "// and this site's object_index_upper_examined if present, otherwise upper_inclusive.\n"
           "// On a miss keep the original unresolved jump.\n"
           "struct " + name + "_location { bool known; unsigned long long function, byte_offset; };\n"
           "inline " + name + "_location " + name + "(unsigned long long loaded_target,\n"
           "    unsigned long long bias, unsigned long long upper) {\n"
           "  if (bias % " + std::to_string(alignment) + "ull || loaded_target < bias) return {};\n"
           "  switch (loaded_target - bias) {\n" + cases +
           "    default: return {};\n  }\n}\n";
  }

 private:
  struct Landing {
    std::uint64_t first;
    std::optional<artifact::CodeLocation> location;
  };
  std::map<std::uint64_t, Landing> first_;
};

void DescribeIndex(Json& item, const artifact::AddressIndex& index) {
  if (!index.width) return;
  item["index_register"] = index.input;
  item["index_bits"] = index.width;
  item["sign_extend"] = index.sign;
  item["subtract"] = index.Subtract();
  item["stride_bytes"] = index.Stride();
}

Json DescribeGuarantees(const artifact::EntryGuarantees& facts) {
  Json guarantees = Json::array();
  if (facts.return_convention) guarantees.push_back("return_convention");
  if (facts.preserves_caller_frame) guarantees.push_back("preserves_caller_frame");
  if (facts.no_memory_read) guarantees.push_back("no_memory_read");
  if (facts.no_memory_write) guarantees.push_back("no_memory_write");
  if (facts.no_throw) guarantees.push_back("no_throw");
  if (facts.no_fault) guarantees.push_back("no_fault");
  if (facts.no_normal_return) guarantees.push_back("no_normal_return");
  if (facts.terminates) guarantees.push_back("terminates");
  return guarantees;
}

Json DescribeMember(const artifact::AddressMember& member) {
  Json item{{"displacement", member.displacement}, {"bits", member.bits},
            {"read", member.read}, {"write", member.write}};
  const auto& uses = member.uses;
  if (uses.sign_to_32) item["uses"]["sign_to_32"] = true;
  if (uses.sign_to_64) item["uses"]["sign_to_64"] = true;
  if (uses.zero_to_32) item["uses"]["zero_to_32"] = true;
  if (uses.zero_to_64) item["uses"]["zero_to_64"] = true;
  if (uses.update) item["uses"]["update"] = true;
  if (uses.address) item["uses"]["address"] = true;
  return item;
}

Json DescribeMembers(const artifact::AddressMembers& fields) {
  auto members = Json::array();
  for (const auto& member : fields) members.push_back(DescribeMember(member));
  return members;
}

Json DescribeReturnUses(const artifact::ReturnUseSummary& result) {
  auto sites = Json::array();
  for (const auto& site : result.sites) {
    Json item{{"caller", site.caller}, {"definition", site.definition},
              {"result_register", site.result_register}};
    if (site.forwarded) item["forwarded"] = true;
    if (site.tail) item["tail"] = true;
    sites.push_back(std::move(item));
  }
  Json observation{{"sites", std::move(sites)}, {"unclassified", result.unclassified}};
  using Layout = artifact::ReturnLayout;
  switch (result.layout) {
    case Layout::kFixed:
    case Layout::kArray: {
      observation["layout"] = result.layout == Layout::kArray ? "array" : "fixed";
      observation["stride_bytes"] = result.stride;
      const auto describe = [](Json& out, const auto& layout) {
        out["members"] = DescribeMembers(layout.members);
        if (layout.slice_strides.size() == 1) out["outer_stride_bytes"] = layout.slice_strides.front();
        if (layout.slice_strides.size() > 1) out["slice_strides_bytes"] = layout.slice_strides;
        if (layout.displacement) out["displacement"] = layout.displacement;
        if (!layout.prefix.empty()) out["prefix"] = DescribeMembers(layout.prefix);
      };
      describe(observation, result);
      for (const auto& child : result.pointees) {
        Json link{{"parent", child.parent}, {"offset", child.offset}};
        describe(link, child);
        if (child.in_header) link["in_header"] = true;
        if (child.stride) link["stride_bytes"] = child.stride;
        observation["pointees"].push_back(std::move(link));
      }
      break;
    }
    case Layout::kIncompatible: observation["layout"] = "incompatible"; break;
    case Layout::kIncomplete: observation["layout"] = "incomplete"; break;
  }
  return observation;
}

Json DescribeDereference(const artifact::LocalDereference& use) {
  auto item = DescribeMember(use.member);
  item["definition"] = use.definition;
  item["offset"] = use.offset;
  // A computed subscript belongs to the address instruction. Its
  // register can hold an unrelated value by the time memory is read.
  DescribeIndex(item, use.index);
  if (use.index_offset) item["index_offset"] = *use.index_offset;
  if (use.index.width) item["index_role"] = "physical";
  return item;
}

void DescribeLocalAddressUses(Json& row, const artifact::Source& source) {
  if (!source.forwarded_results.empty() && !source.return_selections.empty()) {
    const auto& first = source.forwarded_results.front();
    auto& selection = row["return_selection"];
    for (const auto& step : source.return_selections) {
      auto& item = source.return_selections.size() == 1 ? selection : selection["steps"].emplace_back();
      DescribeIndex(item, step.index);
      item["offset"] = step.offset;
    }
    selection["target"] = first.target;
    for (const auto& site : source.forwarded_results)
      selection["calls"].push_back(site.definition);
  }
  const auto& links = source.reloaded_results;
  for (std::size_t i = 0; i < links.size();) {
    const auto first = i++;
    const auto reload = links[first].reload;
    while (i < links.size() && links[i].reload == reload) ++i;
    if (i == first + 1) {
      row["reloaded_results"].push_back({{"reload", reload}, {"call", links[first].call}});
    } else {
      auto calls = Json::array();
      for (auto j = first; j < i; ++j) calls.push_back(links[j].call);
      row["joined_reloaded_results"].push_back({{"reload", reload}, {"calls", std::move(calls)}});
    }
  }
  for (const auto& result : source.returned_addresses)
    row["returned_addresses"].push_back({{"definition", result.definition}, {"target", result.target},
                                         {"result_register", result.result_register}});
  // A closed target has at most one layout per base in each table. Refer
  // to its existing manifest entry so even large member lists are emitted
  // only there. Both the base and any index name the target's input slots.
  for (const auto& use : source.local_address_uses) {
    const auto slot = std::visit([](const auto& layout) { return layout.base; }, use.layout);
    row["local_address_uses"].push_back({
        {"definition", use.definition}, {"offset", use.offset}, {"target", use.target},
        {"argument_register", slot}, {"elements", std::holds_alternative<artifact::ElementLayout>(use.layout)}});
    if (use.index_offset) {
      auto& item = row["local_address_uses"].back();
      DescribeIndex(item, use.index);
      item["index_offset"] = *use.index_offset;
      item["index_role"] = "physical";
    }
  }
  for (const auto& use : source.local_dereferences)
    row["local_dereferences"].push_back(DescribeDereference(use));
  for (const auto& view : source.joined_pointees) {
    Json item{{"calls", view.calls}};
    for (const auto& step : view.slices) {
      auto& slice = item["slices"].emplace_back();
      DescribeIndex(slice, step.index);
      slice["offset"] = step.offset;
    }
    if (view.stride) item["stride_bytes"] = view.stride;
    for (const auto& use : view.accesses) {
      auto access = DescribeMember(use.member);
      access["offset"] = use.offset;
      if (use.index_offset) access["index_offset"] = *use.index_offset;
      if (use.through_copy) access["through_copy"] = true;
      DescribeIndex(access, use.index);
      if (use.index.width) access["index_role"] = "physical";
      item["accesses"].push_back(std::move(access));
    }
    if (!view.members.empty()) item["members"] = DescribeMembers(view.members);
    row["joined_pointees"].push_back(std::move(item));
  }
  for (const auto& layout : source.pointee_layouts) {
    Json item{{"definition", layout.definition}, {"stride_bytes", layout.stride}};
    item["members"] = DescribeMembers(layout.members);
    row["pointee_layouts"].push_back(std::move(item));
  }
  for (const auto& layout : source.reloaded_pointee_layouts) {
    Json item{{"store", layout.store}, {"displacement", layout.displacement},
              {"definitions", layout.definitions}, {"members", DescribeMembers(layout.members)}};
    if (layout.stride) item["stride_bytes"] = layout.stride;
    if (!layout.arguments.empty()) item["arguments"] = layout.arguments;
    row["reloaded_pointee_layouts"].push_back(std::move(item));
  }
  for (const auto& layout : source.call_pointee_layouts) {
    Json item{{"definitions", layout.definitions}, {"arguments", layout.arguments},
              {"members", DescribeMembers(*layout.members)}};
    if (layout.store) item["store"] = *layout.store;
    row["call_pointee_layouts"].push_back(std::move(item));
  }
}

void DescribeMappings(Json& row, std::span<const artifact::MappingRequest> requests) {
  for (const auto& request : requests) {
    const bool map = request.action == artifact::MappingRequest::Action::kMap;
    Json item{{"offset", request.offset}, {"action", map ? "map" : "unmap"}};
    if (request.origin)
      item["forwarded_from"] = {{"function", "function_" + std::to_string(request.origin->function)},
                                {"offset", request.origin->offset}};
    if (const auto& result = request.result_on_normal_return) {
      using Transform = artifact::MappingRequest::ReturnedValue::Transform;
      item["result_on_normal_return"] = {{"register", result->reg}, {"bits", 64},
          {"transform", result->transform == Transform::kIdentity ? "identity" : "negative_to_zero"}};
    }
    using Outcome = artifact::MappingRequest::ReturnOutcome;
    if (request.on_normal_return != Outcome::kUnknown)
      item["on_normal_return"] = request.on_normal_return == Outcome::kSucceeded ? "succeeded" : "failed";
    const auto operand = [&](const char* name, const auto& value) {
      if (value.constant) item[name]["constant"] = *value.constant;
      if (value.entry_register) item[name]["entry_register"] = *value.entry_register;
    };
    operand("address", request.address);
    operand("length", request.length);
    if (map) {
      operand("protection", request.protection);
      operand("flags", request.flags);
      operand("descriptor", request.descriptor);
      operand("file_offset", request.file_offset);
    }
    row["mapping_requests"].push_back(std::move(item));
  }
}

void DescribeStackAliases(Json& observations, const artifact::CheckedSource& checked) {
  for (const auto& site : checked.checked_writes) {
    Json item{{"offset", site.offset}, {"through_call", site.through_call},
              {"known_footprint", !site.writes.empty()}};
    for (auto mask = site.local_frame_arguments; mask; mask &= mask - 1)
      item["local_frame_arguments"].push_back(std::countr_zero(mask));
    for (auto mask = site.possible_frame_arguments; mask; mask &= mask - 1)
      item["possible_frame_arguments"].push_back(std::countr_zero(mask));
    for (const auto& save : site.saves) {
      item["saves"].push_back({{save.vector_low64 ? "vector_low64" : "register", save.reg},
                               {"begin", save.begin}, {"end", save.end}});
    }
    for (const auto& write : site.writes) {
      Json bytes{{"input", write.input}, {"begin", write.begin}, {"end", write.end}};
      item["writes"].push_back(std::move(bytes));
    }
    artifact::VisitStackConflicts(site, [&](std::size_t index, auto begin, auto end) {
      item.at("writes").at(index)["conflicting_input_minus_sp"].push_back({begin, end});
    });
    observations["stack_aliases"].push_back(std::move(item));
  }
}

void DescribeAddressInputs(Json& row, const char* key, const artifact::AddressInputs& addresses,
                           const artifact::ReadingAddresses* reading = nullptr) {
  if (!addresses.Registers()) return;
  auto inputs = Json::array();
  std::size_t next_record = 0, next_access = 0;
  for (unsigned id = 0; id < 32; ++id) {
    const auto bit = std::uint32_t{1} << id;
    if (!(addresses.Registers() & bit)) continue;
    inputs.push_back({{"register", id},
                      {"read", bool(addresses.reads & bit)},
                      {"write", bool(addresses.writes & bit)},
                      {"indexed", bool(addresses.indexed & bit)}});
    if (!reading) continue;
    // Both lists follow the register mask in increasing order.
    const auto& accesses = reading->accesses;
    if (next_access < accesses.size() && accesses[next_access].reg == id) {
      const auto& access = accesses[next_access++];
      auto& field = inputs.back()[access.sites == 1 ? "fixed_access" : "repeated_access"];
      field = DescribeMember(access.member);
      if (access.sites > 1) field["sites"] = access.sites;
    }
    const auto& records = reading->records;
    if (next_record < records.size() && records[next_record].reg == id)
      inputs.back()["members"] = DescribeMembers(records[next_record++].members);
    for (unsigned shift = 0; shift < reading->strides.size(); ++shift)
      if (reading->strides[shift] & bit)
        inputs.back()["strides_bytes"].push_back(1u << shift);
  }
  row[key] = std::move(inputs);
}

void DescribeMemoryEvidence(Json& row, const artifact::Source& source) {
  DescribeAddressInputs(row, "address_inputs", source.addresses);
  DescribeAddressInputs(row, "forwarded_address_inputs", source.forwarded_addresses);
  auto address = [](const auto& use) {
    Json item = {{"base_register", use.base},
                 {"displacement", use.displacement}};
    DescribeIndex(item, use.index);
    return item;
  };
  if (!source.address_arguments.empty()) {
    auto arguments = Json::array();
    artifact::AddressInputs derived;
    for (const auto& argument : source.address_arguments) {
      if (argument.Derived()) argument.IncludeBase(derived);
      auto item = address(argument);
      item["offset"] = argument.offset;
      item["argument_register"] = argument.argument;
      item["callee_read"] = argument.read;
      item["callee_write"] = argument.write;
      item["callee_indexed"] = argument.indexed;
      arguments.push_back(std::move(item));
    }
    row["address_arguments"] = std::move(arguments);
    DescribeAddressInputs(row, "derived_address_inputs", derived);
  }
  for (const auto& step : source.address_steps)
    row["address_steps"].push_back({{"argument_index", step.argument_index}, {"target", step.target}});
  for (const auto& view : source.argument_layouts)
    row["argument_layouts"].push_back({{"argument_index", view.argument_index},
                                       {"target", view.target},
                                       {"displacement", view.displacement},
                                       {"first_member", view.first_member},
                                       {"first_displacement", view.first_displacement},
                                       {"member_count", view.member_count},
                                       {"observed_members", view.observed_members},
                                       {"elements", view.elements}});
  for (const auto& view : source.subobjects) {
    Json item{{"base", view.base}, {"displacement", view.displacement},
              {"first_member", view.first_member}, {"member_count", view.member_count},
              {"rendered", view.rendered}};
    if (view.parent) item["parent"] = *view.parent;
    if (view.element_relative) item["element_relative"] = true;
    row["subobjects"].push_back(std::move(item));
  }
  for (const auto& value : source.subobject_instances)
    row["subobject_instances"].push_back({{"offset", value.offset}, {"view", value.view},
                                          {"reloaded", value.reloaded}});
  for (const auto& layout : source.parameter_layouts) {
    if (!layout.members || layout.members->empty()) continue;
    auto item = address(layout);
    item["through_call"] = layout.through_call;
    if (layout.combined) item["combined"] = true;
    item["members"] = DescribeMembers(*layout.members);
    row["parameter_layouts"].push_back(std::move(item));
  }
  for (const auto& element : source.element_layouts) {
    if (!element.members || element.members->empty()) continue;
    Json item{{"base_register", element.base}, {"stride_bytes", element.stride},
              {"members", DescribeMembers(*element.members)}};
    if (element.displacement) item["displacement"] = element.displacement;
    if (element.prefix) item["prefix"] = DescribeMembers(*element.prefix);
    if (element.subobjects) {
      for (const auto& child : *element.subobjects) {
        Json node{{"displacement", child.displacement}, {"first_member", child.first_member},
                  {"member_count", child.member_count}};
        if (child.parent) node["parent"] = *child.parent;
        item["subobjects"].push_back(std::move(node));
      }
    }
    row["element_layouts"].push_back(std::move(item));
  }
  DescribeMappings(row, source.mapping_requests);
  if (!source.address_fields.empty()) {
    auto fields = Json::array();
    for (const auto& field : source.address_fields) {
      auto item = address(field);
      item["bits"] = field.bits;
      item["loads"] = field.loads;
      item["stores"] = field.stores;
      if (field.uses.address) item["uses"]["address"] = true;
      fields.push_back(std::move(item));
    }
    row["address_fields"] = std::move(fields);
    for (const auto& use : source.field_extensions) {
      Json item{{"offset", use.offset}, {"bits", use.bits},
                {"result_bits", use.result_bits}, {"sign", use.sign}};
      if (use.elements > 1) item["elements"] = use.elements;
      row["field_extensions"].push_back(std::move(item));
    }
    for (const auto& update : source.field_updates)
      row["field_updates"].push_back({
          {"load_offset", update.load_offset}, {"store_offset", update.store_offset}});
  }
  if (!source.indexed_accesses.empty()) {
    auto sites = Json::array();
    for (const auto& use : source.indexed_accesses) {
      auto item = address(use);
      item["offset"] = use.offset;
      item["element_bits"] = use.element_bits;
      sites.push_back(std::move(item));
    }
    row["indexed_accesses"] = std::move(sites);
  }
  if (!source.frame_slots.empty()) {
    auto slots = Json::array();
    for (const auto& slot : source.frame_slots)
      slots.push_back({{"entry_sp_offset", slot.offset},
                       {"bits", slot.bits},
                       {"loads", slot.loads},
                       {"stores", slot.stores}});
    row["frame_slots"] = std::move(slots);
  }
}

// Only the register layout is shared. Purity and effects belong to the
// enclosing contract, not to the integer widths.
Json DescribeIntegerInterface(const artifact::ScalarInterface& signature,
                              std::optional<std::uint32_t> references = std::nullopt) {
  auto inputs = Json::array();
  for (auto mask = signature.inputs; mask; mask &= mask - 1) {
    const unsigned id = std::countr_zero(mask);
    const auto bit = std::uint32_t{1} << id;
    Json input{{"register", id}, {"bits", signature.wide_inputs & bit ? 64 : 32}};
    if (references) input["aliases_state_slot"] = (*references & bit) != 0;
    inputs.push_back(std::move(input));
  }
  return {{"inputs", std::move(inputs)},
          {"result_register", signature.result_register},
          {"result_bits", signature.result_bits}};
}
Json DescribeRegisterProjection(const artifact::ScalarInterface& signature, std::uint32_t extra_outputs) {
  auto projection = DescribeIntegerInterface(signature);
  if (extra_outputs) {
    auto& writes = projection["additional_writes"] = Json::array();
    for (auto mask = extra_outputs; mask; mask &= mask - 1)
      writes.push_back({{"register", std::countr_zero(mask)}, {"bits", 64}});
    projection["requires_register_state"] = true;
    projection["result_on_normal_return"] = true;
  }
  return projection;
}

void DescribeCallbackProjection(Json& item, const artifact::CallbackProjections::Summary& summary) {
  item["observed_targets"] = summary.targets;
  item["projected_targets"] = summary.projected;
  item["status"] = summary.conflict ? "conflict" : summary.Agrees() ? "consistent" : "incomplete";
  item["diagnostic_only"] = true;
  item["exhaustive"] = false;
  for (auto mask = summary.addresses; mask; mask &= mask - 1) {
    const auto slot = std::countr_zero(mask);
    const auto bit = 1u << slot;
    item["common_address_uses"].push_back({{"register", slot},
        {"all_read", bool(summary.reads & bit)}, {"all_write", bool(summary.writes & bit)}});
  }
  if (summary.Agrees()) {
    auto shape = DescribeRegisterProjection(summary.signature, summary.extra_outputs);
    for (auto& operand : shape.at("inputs"))
      if (summary.addresses & summary.signature.wide_inputs & (1u << operand.at("register").get<unsigned>()))
        operand["guest_address"] = true;
    item["register_projection"] = std::move(shape);
  }
}

void DescribeCallbackFrame(Json& evidence, artifact::CallbackSite::Scope scope) {
  using Scope = artifact::CallbackSite::Scope;
  if (scope == Scope::kIsolatedFrame) evidence["requires_disjoint_field_stores"] = true;
  if (scope == Scope::kPreservedFrame || scope == Scope::kIsolatedFrame)
    evidence["requires_frame_preservation"] = true;
}

// Describe physical entry slots, not the helper's C++ parameter order.
// The reader owns any earlier publications and faulting memory accesses.
Json DescribeReader(const artifact::Source& source) {
  const auto& memory = source.memory_parameters;
  const auto index_bits = memory.index_width;
  if (!source.load_result || *source.load_result >= 32 || memory.base >= 32 ||
      (source.load_bits != 32 && source.load_bits != 64) ||
      (index_bits && (memory.index >= 32 || (index_bits != 32 && index_bits != 64))) ||
      (memory.wide_inputs & ~memory.scalar_inputs)) return nullptr;
  const auto base = std::uint32_t{1} << memory.base;
  const auto index = index_bits ? std::uint32_t{1} << memory.index : 0u;
  artifact::ScalarInterface slots;
  slots.inputs = base | index | memory.scalar_inputs;
  slots.wide_inputs = base | (index_bits == 64 ? index : 0u) | memory.wide_inputs;
  slots.result_register = *source.load_result;
  slots.result_bits = source.load_bits;
  auto shape = DescribeIntegerInterface(slots);
  shape["base_register"] = memory.base;
  shape["requires_register_state"] = true;
  shape["result_on_normal_return"] = true;
  if (index_bits) {
    shape["index_register"] = memory.index;
    shape["index_bits"] = index_bits;
    shape["signed_index"] = memory.signed_index;
  }
  return shape;
}

// Join only completed, image-local report rows. This is a cross-reference
// to the callee's projection, never an executable contract for the caller.
// Indices refer to the exported target row, after empty layouts have been
// filtered out. Keep offsets, index operands and forwarding in its frame.
void VisitAddressLayouts(const Json& callee, std::uint32_t slots, auto visit) {
  if (!slots) return;
  for (const auto* key : {"parameter_layouts", "element_layouts"}) {
    const auto layouts = callee.find(key);
    if (layouts == callee.end()) continue;
    for (std::size_t i = 0; i < layouts->size(); ++i) {
      const auto& layout = layouts->at(i);
      const auto reg = layout.at("base_register").get<unsigned>();
      if (reg < 32 && (slots & (1u << reg))) visit(key, i, reg, layout);
    }
  }
}

// The renderer seals one sorted producer slice per transfer. A base
// denotes the old SP even if the caller moved SP before passing it.
struct TransferOrigins {
  std::span<const artifact::ReadingInput> inputs;
  std::size_t site;

  const artifact::ReadingInput* Find64(unsigned reg, artifact::ReadingInput::Evaluation kind) const {
    const auto it = std::ranges::lower_bound(inputs, reg, {}, &artifact::ReadingInput::reg);
    if (it == inputs.end() || it->reg != reg || it->call_offset != site || it->bits != 64 ||
        it->evaluation != kind) return nullptr;
    return &*it;
  }
  const artifact::ReadingInput* StackBase(unsigned reg) const {
    return Find64(reg, artifact::ReadingInput::Evaluation::kStackAddress);
  }
};

void WriteObservedFields(std::ostream& out, const Json& members, const artifact::ReadingInput* stack,
                         bool single) {
  if (stack) out << " at SP(+" << stack->EvaluationOffset() << ')';
  out << " {";
  auto write = [&](const Json& member) {
    auto offset = member.at("displacement").get<std::int64_t>();
    // Guest address arithmetic is modulo 2^64. No host pointer or
    // allocation extent is inferred from the signed presentation.
    if (stack)
      offset = std::bit_cast<std::int64_t>(static_cast<std::uint64_t>(offset) +
                                          static_cast<std::uint64_t>(stack->detail.stack_displacement));
    if (offset >= 0) out << '+';
    out << offset << ':' << member.at("bits").get<unsigned>();
    if (member.at("read").get<bool>()) out << 'R';
    if (member.at("write").get<bool>()) out << 'W';
    if (const auto uses = member.find("uses"); uses != member.end()) {
      bool first = true;
      const auto extension = [&](const char* key, const char* label) {
        if (!uses->value(key, false)) return;
        out << (first ? " (" : ", ") << label;
        first = false;
      };
      extension("sign_to_32", "sign-extend to 32");
      extension("sign_to_64", "sign-extend to 64");
      extension("zero_to_32", "zero-extend to 32");
      extension("zero_to_64", "zero-extend to 64");
      if (!first) out << ')';
    }
  };
  if (single) {
    write(members);
  } else {
    bool first = true;
    for (const auto& member : members) {
      if (!first) out << ", ";
      first = false;
      write(member);
    }
  }
  out << '}';
}

// Offsets below are relative to an unshifted guest base. Do not flatten
// an indexed or translated layout, or turn observed uses into a prototype.
void DescribeBaseLayouts(std::ostream& out, Json& notes, const Json& callee, std::uint32_t slots,
                         TransferOrigins origins) {
  VisitAddressLayouts(callee, slots, [&](const char* key, std::size_t index,
                                         unsigned reg, const Json& layout) {
    notes["base_layouts"][key].push_back(index);
    if (layout.contains("stride_bytes") || layout.value("displacement", std::int64_t{}) != 0) return;
    const auto* stack = origins.StackBase(reg);
    if (!stack && callee.contains("record_interface")) return;
    out << "; reg[" << reg << "] observed fields";
    WriteObservedFields(out, layout.at("members"), stack);
  });
}

// Borrow the three independent address roles for this exact destination.
// Their register masks name entry values, never dereference permissions.
struct EntryAddressUses {
  struct Group {
    const char* path;
    const char* reference;
    const char* prefix;
    const Json* values = nullptr;
    std::uint32_t mask = 0;
  };
  Group local{"address_inputs", "callee_base_evidence", ""};
  Group forwarded{"forwarded_address_inputs", "callee_forwarded_evidence", "forwarded "};
  Group derived{"derived_address_inputs", "callee_derived_evidence", "derived "};

  explicit EntryAddressUses(const Json* target) {
    if (!target) return;
    for (auto* group : {&local, &forwarded, &derived}) {
      if (const auto it = target->find(group->path); it != target->end()) {
        group->values = &*it;
      } else if (group == &local && target->contains("reading") &&
                 target->at("reading").contains("entry_bases")) {
        group->path = "reading.entry_bases";
        group->values = &target->at("reading").at("entry_bases");
      } else continue;
      for (const auto& use : *group->values) {
        const auto slot = use.at("register").get<unsigned>();
        if (slot < 32 && (use.at("read").get<bool>() || use.at("write").get<bool>()))
          group->mask |= std::uint32_t{1} << slot;
      }
    }
  }

  std::uint32_t Registers() const { return local.mask | forwarded.mask | derived.mask; }
};

void DescribeReplyCopy(Json& value, const artifact::ReadingInput& input) {
  if (input.evaluation == artifact::ReadingInput::Evaluation::kImmutable && input.reply_source)
    value["normal_reply"] = {{"byte_offset", input.detail.reply_offset},
                             {"register", input.reply_source - 1}};
}

const char* ReadingInterface(const Json& callee) {
  return callee.contains("stateful_interface") ? "stateful_interface" :
         callee.contains("reader_interface") ? "reader_interface" :
         callee.contains("register_projection") ? "register_projection" : "scalar_projection";
}

std::string PhysicalLocation(Json& item, const char* field, artifact::VirtualAddress target,
                             artifact::ProcedureEntries& entries,
                             std::optional<std::uint64_t> alignment = {}) {
  const auto location = entries.Locate(target);
  if (!location) return {};
  DescribeLanding(item, field, *location, target);
  auto text = "physical location function_" + std::to_string(location->function) +
              " +" + std::to_string(location->offset);
  if (alignment) {
    item[field]["requires_bias_multiple_of"] = *alignment;
    text += " if load bias is a multiple of " + std::to_string(*alignment);
  }
  return text + " (binding unknown)";
}

struct ReadingImage {
  artifact::InitialTextIndex& texts;
  const artifact::Address& start;
  artifact::ProcedureEntries& locations;
  // Borrowed only during projection, before ProcedurePrefixes::Publish.
  const Json* procedures = nullptr;

  // Keep the file observation outside the operand expression. It makes
  // no claim about runtime bytes or how the callee interprets them.
  void AppendObservation(Json& value, const artifact::ReadingInput& input, std::string& text,
                         bool identify_slot, bool allow_text) const {
    const auto key = artifact::LoadCoordinate::ReadingValue(start, input);
    if (!key) return;
    const auto initial = allow_text ? texts.Observe(*key) : std::nullopt;
    if (!initial) {
      const auto location = PhysicalLocation(value, "code_location", artifact::VirtualAddress{key->address},
                                             locations, key->bias_alignment);
      if (location.empty()) return;
      if (identify_slot) text += "; reg[" + std::to_string(input.reg) + "]";
      text += " [" + location + "]";
      return;
    }
    const auto alignment = initial->coordinate.bias_alignment;
    const Json literal = std::string(initial->text);
    value[initial->ascii ? "initial_ascii" : "initial_utf8"] = {
        {"linked_va", initial->coordinate.address}, {"requires_bias_multiple_of", alignment}, {"text", literal}};
    if (identify_slot) text += "; reg[" + std::to_string(input.reg) + "]";
    text += (initial->ascii ? " [initial ASCII " : " [initial UTF-8 ") + literal.dump();
    if (alignment > 1) text += " if load bias is a multiple of " + std::to_string(alignment);
    text += "]";
  }
};

std::string ReadingArguments(ReadingImage image, const Json& edge, Json& notes, const Json& callee,
                             const EntryAddressUses& uses,
                             std::span<const artifact::ReadingInput> origins, std::string& observations) {
  const auto key = ReadingInterface(callee);
  if (!callee.contains(key)) return {};
  notes["entry_interface"] = key;
  // Helper widths describe the local computation, never the ABI slot or
  // an unknown implementation. Convert only after reading the original value.
  std::array<unsigned, artifact::ScalarInterface::detailed_slots> narrow{};
  if (std::string_view(key) == "scalar_projection" || std::string_view(key) == "register_projection") {
    if (const auto widths = callee.find("narrow_parameters"); widths != callee.end())
      for (const auto& value : *widths)
        narrow.at(value.at("register").get<unsigned>()) = value.at("bits").get<unsigned>();
  }
  const auto local = uses.local.mask;
  const auto forwarded = uses.forwarded.mask;
  const auto derived = uses.derived.mask;
  const auto offset = edge.at("byte_offset").get<std::size_t>();
  auto origin = std::ranges::lower_bound(origins, offset, {}, &artifact::ReadingInput::call_offset);
  std::string args = "(";
  std::uint32_t address_slots = 0;
  for (const auto& input : callee.at(key).at("inputs")) {
    if (args.size() > 1) args += ", ";
    const auto reg = input.at("register").get<unsigned>();
    const auto width = input.at("bits").get<unsigned>();
    const bool alias = input.value("aliases_state_slot", false);
    const auto bits = reg < narrow.size() ? narrow[reg] : 0;
    if (bits) {
      args += "u" + std::to_string(bits) + "(";
      notes["helper_parameters"].push_back({{"register", reg}, {"bits", bits}, {"storage_bits", width}});
    }
    if (!alias && width == 64 && reg < 32) {
      const auto bit = std::uint32_t{1} << reg;
      if ((local | forwarded | derived) & bit) {
        args += "/* guest address */ ";
        Json operand{{"register", reg}, {"local", bool(local & bit)},
                     {"forwarded", bool(forwarded & bit)}};
        if (derived & bit) operand["derived"] = true;
        address_slots |= bit;
        notes["address_operands"].push_back(std::move(operand));
      }
    }
    while (origin != origins.end() && origin->call_offset == offset && origin->reg < reg) ++origin;
    if (alias || origin == origins.end() || origin->call_offset != offset || origin->reg != reg) {
      if (alias) args += '&';
      args += "reg[" + std::to_string(reg) + "]:" + std::to_string(width);
      if (bits) args += ')';
      continue;
    }
    Json source{{"register", reg}, {"definition_bits", origin->bits}};
    const bool joined = origin->evaluation == artifact::ReadingInput::Evaluation::kJoined;
    if (!joined) source["definition_offset"] = origin->definition_offset;
    if (origin->stack_pointer_offset) source["stack_pointer_offset"] = *origin->stack_pointer_offset;
    if (width != origin->bits) {
      const auto conversion = width < origin->bits ? "low32" : "zero_extend64";
      source["conversion"] = conversion;
      args += conversion;
      args += '(';
    }
    using Evaluation = artifact::ReadingInput::Evaluation;
    if (origin->evaluation == Evaluation::kStackAddress && width == 64 && reg < 32 &&
        (address_slots & (1u << reg)))
      source["stack_displacement"] = origin->detail.stack_displacement;
    const bool immutable = origin->evaluation == Evaluation::kImmutable && !origin->expression.empty();
    if (joined) source["evaluation"] = "joined";
    else if (!immutable) {
      const bool reply = origin->evaluation == Evaluation::kAfterReturn;
      args += reply ? "after_return(+" : "at(+";
      args += std::to_string(origin->EvaluationOffset());
      if (!origin->expression.empty()) args += ", ";
      source["evaluation"] = reply ? "normal_return" :
                             origin->stack_pointer_offset ? "stack_pointer" : "definition";
    } else source["evaluation"] = "immutable";
    if (!origin->expression.empty()) {
      source["expression"] = origin->expression;
      args += origin->expression;
    }
    if (!immutable && !joined) args += ')';
    if (width != origin->bits) args += ')';
    if (bits) args += ')';
    DescribeReplyCopy(source, *origin);
    if (!bits && width == 64 && reg < 32)
      image.AppendObservation(source, *origin, observations, true, address_slots & (1u << reg));
    notes["input_origins"].push_back(std::move(source));
  }
  // Both physical interfaces emit one operand per slot in register order.
  // Rank selects its compact index without rescanning layouts per operand.
  VisitAddressLayouts(callee, address_slots, [&](const char* field, std::size_t index,
                                                unsigned reg, const Json&) {
    const auto rank = std::popcount(address_slots & ((1u << reg) - 1u));
    notes.at("address_operands").at(rank)[field].push_back(index);
  });
  args += ')';
  return args;
}

// One ordinary body or one landing projection. Only types can be shared:
// the immutable address snapshots are separate even across identical calls.
class StackViews {
  struct Projection {
    artifact::record_view::Field operator()(const Json& member) const {
      return {member.at("displacement").get<std::int64_t>(), member.at("bits").get<unsigned>(),
              member.contains("uses") && member.at("uses").value("address", false)};
    }
  };
  // A projected use borrows an observed, smaller declaration. The
  // callee's own observations and effects always remain independent.
  struct Type {
    unsigned id = 0;
    bool projected = false;
  };
  struct Use {
    const artifact::ReadingInput* input;
    const Type* type;
    bool written = false;
  };
  std::optional<std::map<const Json*, Type, artifact::record_view::Less<Projection>>> types_;
  std::vector<Use> uses_;
  std::size_t next_ = 0;

  void ShareCommonFields(unsigned& id) {
    if (!types_ || types_->size() < 2) return;
    using Field = artifact::record_view::Field;
    struct Group {
      const Json* members;
      Type* owner;
      bool compatible = true;
    };
    // Less visits shorter declarations first. Equal boundary fields
    // partition the search without comparing every pair of callees.
    std::map<std::pair<Field, Field>, Group> groups;
    auto boundary = [](const auto& fields) {
      return std::pair{Projection{}(fields.front()), Projection{}(fields.back())};
    };
    for (auto& [fields, type] : *types_) {
      if (fields->size() < 2) continue;
      auto [it, fresh] = groups.try_emplace(boundary(*fields), fields, &type);
      auto& group = it->second;
      if (!fresh && group.compatible &&
          !artifact::record_view::ContainsView<Projection>(*fields, *group.members))
        group.compatible = false;
    }
    for (auto& [fields, type] : *types_) {
      if (type.id || fields->size() < 2) continue;
      auto& group = groups.at(boundary(*fields));
      if (!group.compatible || group.owner == &type) continue;
      if (!group.owner->id) group.owner->id = ++id;
      type.id = group.owner->id;
      type.projected = true;
    }
  }

 public:
  void Plan(const Json& entries,
            std::span<const artifact::ReadingInput> inputs,
            std::span<const artifact::ReadingCallPosition> positions) {
    if (inputs.size() < 2) return;
    std::size_t pos = 0;
    unsigned id = 0;
    for (std::size_t i = 0; i < inputs.size(); ++i) {
      const auto& input = inputs[i];
      if (input.evaluation != artifact::ReadingInput::Evaluation::kStackAddress || input.bits != 64) continue;
      while (pos < positions.size() && positions[pos].inputs_end <= i) ++pos;
      if (pos == positions.size()) return;
      const auto& site = positions[pos];
      if (site.call_offset != input.call_offset || site.local_entry >= entries.size()) continue;
      const auto& entry = entries.at(site.local_entry);
      if (!entry.contains("reading")) continue;
      const auto& reading = entry.at("reading");
      if (!reading.contains("entry_bases")) continue;
      for (const auto& base : reading.at("entry_bases")) {
        if (base.at("register") != input.reg || !base.contains("members")) continue;
        const auto& fields = base.at("members");
        if (!types_) types_.emplace();
        auto [owner, fresh] = types_->try_emplace(&fields);
        auto& type = owner->second;
        if (!fresh && !type.id) type.id = ++id;
        uses_.push_back({&input, &type});
        break;
      }
    }
    ShareCommonFields(id);
  }

  void Declare(std::ostream& out) const {
    if (!types_) return;
    for (const auto& [fields, type] : *types_) {
      if (!type.id || type.projected) continue;
      out << "  struct StackRecord" << type.id << " {\n    u64 address;\n";
      std::string body;
      for (const auto& member : *fields) {
        const auto field = Projection{}(member);
        body += "    ";
        artifact::record_view::AppendField(body, field.bits, field.offset, true, field.address);
      }
      out << body << "  };\n";
    }
  }

  static std::string Name(const artifact::ReadingInput& input) {
    return "stack_at_" + std::to_string(input.call_offset) + "_x" + std::to_string(input.reg);
  }

  // Walk writes in emission order, independent of the argument register
  // order. Only replace whole direct assignments certified by the backend.
  bool WriteDefinitions(std::ostream& out, std::string_view text, std::size_t& cursor,
                        const artifact::ReadingCallPosition& site,
                        std::span<const artifact::ReadingInput> inputs,
                        std::span<const artifact::ReadingStackWrite> writes) {
    if (uses_.empty()) return true;
    for (const auto& write : writes) {
      if (write.input >= inputs.size()) return false;
      const auto& input = inputs[write.input];
      const auto use = std::ranges::lower_bound(uses_, &input, {}, &Use::input);
      if (use == uses_.end() || use->input != &input || !use->type->id) continue;
      if (use->written || input.call_offset != site.call_offset || write.begin < cursor ||
          write.end <= write.begin || write.end > site.statement || site.statement > site.position ||
          site.indentation > write.end - write.begin) return false;
      const auto name = Name(input);
      const std::string indent(site.indentation, ' ');
      out << text.substr(cursor, write.begin - cursor) << indent << "const StackRecord"
          << use->type->id << ' ' << name << '{' << input.expression << "};\n"
          << indent << "s.x" << input.reg << " = " << name << ".address;\n";
      cursor = write.end;
      use->written = true;
    }
    return true;
  }

  // All inputs belong to one borrowed span in rendering order.
  struct Binding {
    unsigned id;
    bool written, projected;
  };
  Binding Consume(const artifact::ReadingInput& input) {
    while (next_ < uses_.size() && uses_[next_].input < &input) ++next_;
    if (next_ == uses_.size() || uses_[next_].input != &input) return {};
    const auto& use = uses_[next_++];
    return {use.type->id, use.written, use.type->projected};
  }
};

// A caller can establish a group of slot values without a callable
// interface. A load denotes the observed result at its original site.
// Never attribute a read, return type or preservation guarantee to the target.
std::string ReadingState(ReadingImage image, const Json& edge, Json& notes, std::span<const artifact::ReadingInput> inputs,
                         std::uint32_t base_mask, bool declared, StackViews& views, std::size_t indentation,
                         std::string& declarations) {
  using Evaluation = artifact::ReadingInput::Evaluation;
  const auto offset = edge.at("byte_offset").get<std::size_t>();
  auto available = [&](const auto& input) {
    return input.call_offset == offset &&
           (input.evaluation == Evaluation::kStackAddress || input.evaluation == Evaluation::kImmutable ||
            input.evaluation == Evaluation::kMemoryRead ||
            input.evaluation == Evaluation::kRegisterRead || input.evaluation == Evaluation::kJoined) &&
           !input.expression.empty();
  };
  // Match the sealed producer to a local use, not to a guessed formal.
  // A narrow writer needs an explicit extension proof before linking.
  auto base_value = [&](const auto& input) {
    return input.bits == 64 && input.reg < 32 && (base_mask & (std::uint32_t{1} << input.reg));
  };
  const bool unresolved = edge.contains("target_register") && edge.at("transfer_resolution") == "unknown";
  auto caller_base = [&](const auto& input) {
    return unresolved && input.caller_base && input.bits == 64 &&
           edge.at("target_register") != input.reg;
  };
  // One observed load can be separated from the transfer by an aliasing
  // write. Keep its evaluation site. A lone target is already explicit.
  const auto first = std::ranges::find_if(inputs, available);
  if (first == inputs.end()) return {};
  if (std::find_if(first + 1, inputs.end(), available) == inputs.end()) {
    if (edge.contains("target_register") && edge.at("target_register") == first->reg) return {};
    // A target read provides context for a separate slot observation
    // without supplying a declaration or a callee interface.
    const bool address = first->bits == 64 &&
                         (first->evaluation == Evaluation::kStackAddress || first->pc_address);
    if (!declared && !address && !(unresolved && edge.contains("target_load")) &&
        !base_value(*first) && !caller_base(*first) &&
        first->evaluation != Evaluation::kMemoryRead && first->evaluation != Evaluation::kJoined)
      return {};
  }
  std::string text;
  for (const auto& input : inputs) {
    if (!available(input)) continue;
    if (!text.empty()) text += ", ";
    if (base_value(input)) text += "base ";
    text += "reg[" + std::to_string(input.reg) + "]:" + std::to_string(input.bits) + "=";
    const auto begin = text.size();
    const bool joined = input.evaluation == Evaluation::kJoined;
    const bool at_definition = !joined && !caller_base(input) && input.evaluation != Evaluation::kImmutable;
    if (caller_base(input))
      text += "entry_base(x" + std::to_string(input.caller_base - 1) + ")";
    else if (at_definition)
      text += "at(+" + std::to_string(input.EvaluationOffset()) + ", " + input.expression + ")";
    else text += input.expression;
    notes["pre_transfer_values"].push_back({{"register", input.reg},
        {"definition_bits", input.bits},
        {"expression", text.substr(begin)}});
    auto& value = notes["pre_transfer_values"].back();
    DescribeReplyCopy(value, input);
    if (caller_base(input)) {
      value["caller_entry_base"] = input.caller_base - 1;
      value["evaluation"] = "entry";
    }
    if (input.evaluation == Evaluation::kStackAddress)
      value["stack_displacement"] = input.detail.stack_displacement;
    if (base_value(input)) {
      value["callee_base"] = true;
      if (input.evaluation == Evaluation::kStackAddress) {
        if (const auto [type, written, projected] = views.Consume(input); type) {
          if (projected) value["stack_common_fields"] = true;
          const auto name = StackViews::Name(input);
          if (written) value["stack_at_definition"] = true;
          else {
            declarations.append(indentation, ' ');
            declarations += "const StackRecord" + std::to_string(type) + " " + name +
                            "{s.x" + std::to_string(input.reg) + "}; // " + text.substr(begin) + "\n";
          }
          text.resize(begin);
          text += name + ".address";
          value["stack_view"] = name;
          value["stack_record"] = type;
        }
      }
    }
    if (joined) value["evaluation"] = "joined";
    else value["definition_offset"] = input.definition_offset;
    if (input.stack_pointer_offset) value["stack_pointer_offset"] = *input.stack_pointer_offset;
    if (at_definition) value["evaluation"] = input.stack_pointer_offset ? "stack_pointer" : "definition";
    image.AppendObservation(value, input, text, false, true);
  }
  return text;
}

// Populate while describing the physical transfer. Positions may later
// render in a different order. Never retain a pointer into the JSON tree.
using ImageReferences = std::vector<std::size_t>;
struct ImageSite {
  ImageReferences* entries = nullptr;
  std::size_t call_index = 0;
  void Observe(std::size_t function) const {
    if (!entries) return;
    if (entries->size() <= call_index) entries->resize(call_index + 1, SIZE_MAX);
    entries->at(call_index) = function;
  }
};

// Hold only forward references until the last required entry has arrived.
struct ReadingBody {
  std::size_t caller;
  std::string text;
  std::vector<artifact::ReadingInput> origins;
  std::vector<artifact::ReadingCallPosition> positions;
  std::vector<artifact::ReadingStackWrite> stack_writes;
  std::shared_ptr<const artifact::RecoveryEvidence::LandingReading> handlers;
  ImageReferences definitions, handler_definitions;
};

void WriteRegisterResult(std::ostream& out, const Json& shape) {
  out << "reg[" << shape.at("result_register") << "]:" << shape.at("result_bits");
  if (const auto writes = shape.find("additional_writes"); writes != shape.end()) {
    out << "; writes";
    for (const auto& slot : *writes) out << " reg[" << slot.at("register") << "]:" << slot.at("bits");
  }
}

// Candidate observations never supply arguments to the actual transfer.
void WriteCallbackObservation(std::ostream& out, const Json& group, bool forwarded,
                              std::size_t indentation) {
  const auto count = group.at("observed_targets").get<std::size_t>();
  out << std::string(indentation, ' ') << "// " << count << (forwarded ? " forwarded" : " directly supplied")
      << (count == 1 ? " candidate" : " candidates") << ", not exhaustive";
  const auto& scope = group.at("origin_scope");
  if (scope == "entry_prefix") out << ", entry prefix only";
  if (scope == "isolated_caller_frame") out << ", assuming disjoint stores";
  if (scope == "isolated_caller_frame" || scope == "preserved_caller_frame" || forwarded)
    out << ", subject to frame preservation";
  out << ", assuming ABI returns: ";
  if (const auto shape = group.find("register_projection"); shape != group.end()) {
    out << '(';
    bool first = true;
    for (const auto& input : shape->at("inputs")) {
      if (!first) out << ", ";
      first = false;
      out << "reg[" << input.at("register") << "]:" << input.at("bits");
      if (input.value("guest_address", false)) out << " address";
    }
    out << ") on normal return -> ";
    WriteRegisterResult(out, *shape);
  } else {
    out << (group.at("status") == "conflict" ? "conflicting" : "incomplete") << " register interfaces";
  }
  if (const auto bases = group.find("common_address_uses"); bases != group.end()) {
    for (const auto& base : *bases) {
      const bool read = base.at("all_read"), write = base.at("all_write");
      out << "; all " << (read ? (write ? "read/write" : "read") : write ? "write" : "access")
          << " via reg[" << base.at("register") << ']';
    }
  }
  out << '\n';
}

void DescribeSpelling(Json& record, std::string_view symbol) {
  if (auto spelling = artifact::ItaniumFunctionSpelling(symbol))
    record["itanium_spelling"] = std::move(*spelling);
}

std::string SpellingNote(const Json& record) {
  const auto it = record.find("itanium_spelling");
  return it == record.end() ? std::string{} : " (Itanium " + it->dump(-1, ' ', true) + ")";
}

std::string SlotNote(const Json& slot) {
  if (slot.contains("linked_target_va"))
    return "initial code address " + slot.at("linked_target_va").dump() + " from slot " +
           slot.at("slot_va").dump() + " if load bias is a multiple of " +
           slot.at("requires_bias_multiple_of").dump() + " (runtime value unknown)";
  const auto label = slot.contains("definition_va") ? "declared slot definition " : slot.contains("untyped")
      ? (slot.at("weak").get<bool>() ? "weak untyped pointer import " : "untyped pointer import ")
      : "declared slot import ";
  return label + slot.at("name").dump(-1, ' ', true, Json::error_handler_t::replace) + SpellingNote(slot) +
         " if load bias is a multiple of " + slot.at("requires_bias_multiple_of").dump() +
         " (runtime value unknown)";
}

std::string SlotCandidateNote(const Json& candidate) {
  for (const auto key : {"slot_import", "untyped_import", "slot_definition", "initial_code_slot"})
    if (const auto slot = candidate.find(key); slot != candidate.end())
      return CandidateCondition(candidate) + ", " + SlotNote(*slot);
  return {};
}

void WriteTargetLoad(std::ostream& out, const Json& edge, const Json& load) {
  out << "target loaded at +" << load.at("byte_offset")
      << " from " << LoadAddressText(load) << " (registers at load)";
  if (load.contains("pair_element")) out << ", element " << load.at("pair_element");
  if (const auto base = edge.find("target_base_source"); base != edge.end()) WriteBaseSource(out, *base);
  if (const auto step = edge.find("target_base_calculation"); step != edge.end())
    WriteBaseCalculation(out, *step);
  if (const auto root = edge.find("target_root"); root != edge.end()) {
    out << ", address chain from ";
    if (root->contains("response_offset"))
      out << "reg" << root->at("response_register") << " after normal response at +" << root->at("response_offset");
    else
      out << "entry reg" << root->at("entry_register");
    out << " still in";
    for (const auto& reg : root->at("pre_transfer_registers")) out << " reg" << reg;
    out << " before transfer";
  }
  if (const auto retained = edge.find("retained_base_loads"); retained != edge.end()) {
    for (const auto& pointer : *retained) {
      out << ", address chain pointer loaded at +" << pointer.at("byte_offset");
      if (pointer.contains("pair_element")) out << " element " << pointer.at("pair_element");
      out << " still in";
      for (const auto& reg : pointer.at("pre_transfer_registers")) out << " reg" << reg;
      out << " before transfer";
    }
  }
  if (const auto slot = edge.find("target_slot_import"); slot != edge.end())
    out << ", " << SlotNote(*slot);
  else if (const auto pointer = load.find("untyped_import"); pointer != load.end())
    out << ", " << SlotNote(*pointer);
  else if (const auto definition = load.find("slot_definition"); definition != load.end())
    out << ", " << SlotNote(*definition);
  else if (const auto initial = load.find("initial_code_slot"); initial != load.end())
    out << ", " << SlotNote(*initial);
  if (const auto candidate = load.find("slot_candidate"); candidate != load.end())
    out << ", " << SlotCandidateNote(*candidate);
}

enum class DeclarationKind { kNone, kUnnamedImport, kImport, kDefinition, kResolver, kPreemptible };

DeclarationKind DeclarationOf(const Json& edge) {
  if (edge.contains("function")) return DeclarationKind::kNone;
  if (const auto link = edge.find("link_symbol"); link != edge.end() &&
      link->contains("linkage") && link->at("linkage") == "external")
    return link->contains("name") ? DeclarationKind::kImport : DeclarationKind::kUnnamedImport;
  if (edge.contains("procedure_definition")) return DeclarationKind::kDefinition;
  if (edge.contains("procedure_resolver")) return DeclarationKind::kResolver;
  if (edge.contains("entry_symbol") && edge.at("implementation") == "preemptible")
    return DeclarationKind::kPreemptible;
  return DeclarationKind::kNone;
}

// Attach a verified stub path to the original operand. This is a description
// of the first hop, not a second load or a replacement for the runtime target.
bool WriteProcedureOperand(std::ostream& out, const Json& records, const Json& edge,
                           DeclarationKind kind) {
  const auto& proof = records.at(edge.at("procedure_prefix").get_ref<const std::string&>());
  if (edge.contains("target_register") || proof.at("linked_entry") != edge.at("target_va"))
    return false;
  const auto& slot = proof.at("slot_va");
  if (kind == DeclarationKind::kResolver) {
    const auto& resolver = edge.at("procedure_resolver");
    if (slot != resolver.at("slot_va")) return false;
    out << "[plt_resolver_va=" << resolver.at("resolver_va");
  } else {
    const bool definition = kind == DeclarationKind::kDefinition;
    if (!definition && kind != DeclarationKind::kImport && kind != DeclarationKind::kUnnamedImport) return false;
    const auto& declaration = edge.at(definition ? "procedure_definition" : "link_symbol");
    if (slot != declaration.at("slot_va")) return false;
    if (kind == DeclarationKind::kUnnamedImport)
      out << "[plt_import_index=" << declaration.at("index");
    else
      out << (definition ? "[plt_definition=" : "[plt_import=")
          << declaration.at("name").dump(-1, ' ', true, Json::error_handler_t::replace);
  }
  out << ", slot_va=" << slot << ", jump=reg[" << proof.at("target_register")
      << "]@+" << proof.at("jump_offset");
  if (proof.contains("pointer_operations")) out << ", pointer_ops=" << proof.at("pointer_operations");
  out << ']';
  return true;
}

void WriteDeclaration(std::ostream& out, const Json& edge, DeclarationKind kind) {
  // Quote untrusted symbol bytes, including line separators. Keep the
  // actual transfer operand and never infer a signature from a name.
  if (kind == DeclarationKind::kImport) {
    const auto link_symbol = edge.find("link_symbol");
    out << "declared import "
        << link_symbol->at("name").dump(-1, ' ', true, Json::error_handler_t::replace)
        << SpellingNote(*link_symbol);
    if (auto version = link_symbol->find("required_version"); version != link_symbol->end()) {
      out << (version->at("weak").get<bool>() ? " weak version " : " version ")
          << version->at("name").dump(-1, ' ', true, Json::error_handler_t::replace)
          << " requested from "
          << version->at("dependency").dump(-1, ' ', true, Json::error_handler_t::replace);
    }
  } else if (kind == DeclarationKind::kDefinition) {
    out << "PLT definition "
        << edge.at("procedure_definition").at("name").dump(-1, ' ', true, Json::error_handler_t::replace)
        << SpellingNote(edge.at("procedure_definition"));
  } else if (kind == DeclarationKind::kResolver) {
    const auto& resolver = edge.at("procedure_resolver");
    out << "PLT slot " << resolver.at("slot_va") << " receives result of resolver at "
        << resolver.at("resolver_va");
  } else if (kind == DeclarationKind::kPreemptible) {
    out << "preemptible entry "
        << edge.at("entry_symbol").dump(-1, ' ', true, Json::error_handler_t::replace) << SpellingNote(edge);
  }
  out << " (runtime implementation unknown)";
  if (kind == DeclarationKind::kImport) {
    const auto& symbol = edge.at("link_symbol");
    if (symbol.value("weak", false)) out << ", weak symbol";
    if (symbol.value("untyped", false)) out << ", untyped symbol";
    else if (symbol.contains("kind"))
      out << (symbol.at("kind") == "function" ? ", function symbol" : ", unknown symbol type");
  }
  if (kind == DeclarationKind::kDefinition) {
    const auto& definition = edge.at("procedure_definition");
    if (definition.at("weak").get<bool>()) out << ", weak definition";
    if (definition.value("non_default", false)) out << ", non-default";
    if (const auto version = definition.find("version"); version != definition.end())
      out << " version " << version->dump(-1, ' ', true, Json::error_handler_t::replace);
    if (const auto entry = definition.find("image_entry"); entry != definition.end())
      out << ", image entry " << entry->get_ref<const std::string&>();
  }
}

void WriteAddressUses(std::ostream& out, Json& notes, const EntryAddressUses& uses,
                      TransferOrigins producers) {
  bool first = true;
  for (const auto* group : {&uses.local, &uses.forwarded, &uses.derived}) {
    if (!group->mask) continue;
    notes[group->reference] = group->path;
    for (const auto& base : *group->values) {
      if (!first) out << ", ";
      first = false;
      out << group->prefix << "reg[" << base.at("register").get<unsigned>() << "] (";
      if (base.at("indexed").get<bool>()) out << "indexed ";
      out << (base.at("read").get<bool>() ? (base.at("write").get<bool>() ? "read/write" : "read")
                                          : "write") << ")";
      if (group == &uses.local && base.contains("record_type_slot")) {
        notes["callee_record_interface"] = "record_interface";
        out << " as InputRecord" << base.at("record_type_slot").get<unsigned>();
      }
      if (const auto access = base.find("fixed_access"); access != base.end()) {
        out << " fixed access";
        WriteObservedFields(out, *access, producers.StackBase(base.at("register").get<unsigned>()), true);
      } else if (const auto repeated = base.find("repeated_access"); repeated != base.end()) {
        out << " " << repeated->at("sites") << " sites";
        WriteObservedFields(out, *repeated, producers.StackBase(base.at("register").get<unsigned>()), true);
      }
      if (base.contains("members")) {
        const auto& members = base.at("members");
        out << " " << members.size() << " fields";
        // ReadingRecord excludes register-offset accesses. The same
        // base may independently carry a dynamic stride below.
        if (const auto* stack = producers.StackBase(base.at("register").get<unsigned>()))
          WriteObservedFields(out, members, stack);
      }
      if (base.contains("strides_bytes"))
        for (const auto& stride : base.at("strides_bytes"))
          out << " stride " << stride.get<unsigned>() << "B";
    }
  }
}

// Interposition, stub effects and mutable slots can change the transfer.
// Describe the image's own slots without substituting caller expressions.
void WriteImageInterface(std::ostream& out, Json& notes, const Json& implementation) {
  const EntryAddressUses uses(&implementation);
  if (uses.Registers()) {
    auto& bases = notes["image_address_uses"];
    bases = {{"entry", implementation.at("id")}, {"binding_verified", false}};
    // A stub may alter any observed input. In particular, never rebase
    // an image field onto a stack address sampled before the transfer.
    out << ", image implementation bases only (" << implementation.at("id").get_ref<const std::string&>() << "): ";
    WriteAddressUses(out, bases, uses, {});
  }
  const auto key = ReadingInterface(implementation);
  if (!implementation.contains(key)) return;
  const auto& shape = implementation.at(key);
  notes["image_interface"] = {{"entry", implementation.at("id")}, {"projection", key},
                              {"binding_verified", false}};
  out << ", image implementation only (";
  bool first = true;
  for (const auto& input : shape.at("inputs")) {
    if (!first) out << ", ";
    first = false;
    if (input.value("aliases_state_slot", false)) out << '&';
    out << "reg[" << input.at("register") << "]:" << input.at("bits");
  }
  out << ") -> ";
  WriteRegisterResult(out, shape);
}

// A normal reading borrows transfer facts from its summary. The nested
// exception projection has a distinct incoming state and owns its own facts.
bool WriteProjection(ReadingImage image, std::ostream& out, const Json& entries, Json& view,
                     const artifact::MappingEffects& mappings,
                     const Json& transfers, std::string_view text,
                     std::span<const artifact::ReadingInput> origins,
                     std::span<const artifact::ReadingCallPosition> positions,
                     std::span<const artifact::ReadingStackWrite> writes, const Json* caller = nullptr,
                     std::span<const std::size_t> images = {}) {
  std::size_t cursor = 0, first_input = 0;
  StackViews views;
  // Conditional projections have no corresponding primary callee facts.
  const bool isolated = entries.is_null();
  if (!isolated) views.Plan(entries, origins, positions);
  mappings.Visit(positions, [&](const auto& site, const auto& effects) {
    const bool prefix = effects.scope == artifact::MappingEffects::Scope::kEntryRegion;
    auto& note = view.at("calls").at(site.call_index)["callee_mapping"];
    note = {{"scope", prefix ? "entry_region" : "function"}, {"diagnostic_only", true}};
    if (effects.map) note["requests"].push_back("map");
    if (effects.unmap) note["requests"].push_back("unmap");
    out << "// Call +" << site.call_offset << " may request "
        << (effects.map ? (effects.unmap ? "map or unmap" : "map") : "unmap")
        << (prefix ? " in callee entry region.\n" : " in callee.\n");
  });
  if (view.contains("jump_boundaries"))
    out << "// Incomplete. Each unresolved jump stops before the transfer. Its target is not a callee.\n";
  auto header = [&](bool projected) {
    if (projected)
      out << "// Arguments describe local entry inputs. State s carries all effects.\n"
             "// at and after_return denote earlier values at byte offsets. Never repeat a read.\n"
             "// & denotes a register slot. Calls without a projection have unknown signatures.\n"
             "// Targets are read before setting LR.\n";
    else
      out << "// Calls have unknown signatures and effects. Targets are read before setting LR.\n";
    out << "// Only a normal return reaches the next statement. A call may throw or never return.\n"
           "// return_to and tail_transfer end this path without proving an ABI return.\n";
    views.Declare(out);
  };
  // The source layout may differ from address order. Borrow the original
  // edge and its slice of definitions without sorting either collection.
  auto& calls = view.at("calls");
  for (const auto& site : positions) {
    if (site.call_index >= calls.size() || site.inputs_end < first_input ||
        site.inputs_end > origins.size()) return false;
    const auto& edge = transfers.at(site.call_index);
    auto& notes = calls.at(site.call_index);
    // The report may confirm the position, never authorize a binding.
    const bool local = site.local_entry != SIZE_MAX;
    if (local != edge.contains("function") ||
        (local && ((!isolated && site.local_entry >= entries.size()) || edge.at("function") != site.local_entry)))
      return false;
    const auto* target = local && !isolated ? &entries.at(site.local_entry) : nullptr;
    if (target && target->contains("refused")) notes["target_refusal"] = target->at("refused");
    if (site.call_offset != edge.at("byte_offset") || site.position <= cursor ||
        site.end <= site.position || site.end > text.size()) return false;
    const auto inputs = origins.subspan(first_input, site.inputs_end - first_input);
    std::size_t count = 0;
    while (count < writes.size() && writes[count].input < site.inputs_end) {
      if (writes[count].input < first_input) return false;
      ++count;
    }
    const auto definitions = writes.first(count);
    writes = writes.subspan(count);
    first_input = site.inputs_end;
    const EntryAddressUses uses(target);
    std::string observations;
    const auto arguments = target ? ReadingArguments(image, edge, notes, *target, uses, inputs, observations)
                                  : std::string{};
    if (arguments.empty()) {
      const TransferOrigins producers{inputs, site.call_offset};
      if (!local && !inputs.empty() && edge.contains("target_register") &&
          edge.at("transfer_resolution") == "unknown" && !edge.contains("target_input")) {
        const auto reg = edge.at("target_register").get<unsigned>();
        if (const auto* prior = producers.Find64(reg, artifact::ReadingInput::Evaluation::kAfterReturn)) {
          auto& observation = notes["target_observation"];
          observation = {{"evaluation", "normal_return"}, {"register", reg},
                         {"definition_offset", prior->definition_offset}};
          if (prior->reply_source) observation["source_register"] = prior->reply_source - 1;
        }
      }
      const bool bind = uses.Registers() && !definitions.empty();
      if (bind) {
        if (!cursor) header(true);
        if (!views.WriteDefinitions(out, text, cursor, site, origins, definitions)) return false;
      }
      std::string declarations;
      const auto declaration = DeclarationOf(edge);
      const bool named = declaration != DeclarationKind::kNone && declaration != DeclarationKind::kUnnamedImport;
      const bool procedure = image.procedures && edge.contains("procedure_prefix");
      // A known first hop can land inside a range without identifying a
      // callable entry. Conditional addresses stay under their own guard.
      std::string landing;
      if (!local && edge.contains("target_va") && edge.at("transfer_owner") == "unknown" &&
          edge.at("transfer_resolution") == "exact")
        landing = PhysicalLocation(notes, "target_location",
                                   artifact::VirtualAddress{edge.at("target_va").get<std::uint64_t>()},
                                   image.locations);
      const bool observed = caller && !local &&
          (edge.contains("candidate_group") || edge.contains("forwarded_group"));
      const auto state = ReadingState(image, edge, notes, inputs, uses.Registers(),
                                      declaration != DeclarationKind::kNone,
                                      views, site.indentation, declarations);
      const auto load = edge.find("target_load");
      const auto historical = edge.find("conditional_target_load");
      const bool show_history = historical != edge.end() &&
          (historical->contains("base_source") || historical->contains("base_calculation"));
      if (state.empty() && landing.empty() && !uses.Registers() && !observed && !named && !procedure &&
          load == edge.end() && !show_history) continue;
      if (!cursor && !bind) header(true);
      if (observed || !declarations.empty()) {
        if (site.statement < cursor || site.statement > site.position ||
            site.indentation > site.position - site.statement) return false;
        out << text.substr(cursor, site.statement - cursor);
        if (observed) {
          for (const auto* name : {"candidate_group", "forwarded_group"}) {
            const auto link = edge.find(name);
            if (link == edge.end()) continue;
            const auto& group = caller->at(link->get_ref<const std::string&>());
            if (group.at("byte_offset") != site.call_offset) return false;
            WriteCallbackObservation(out, group, name == std::string_view("forwarded_group"), site.indentation);
          }
        }
        out << declarations;
        cursor = site.statement;
      }
      if (procedure) {
        out << text.substr(cursor, site.position - cursor);
        if (!WriteProcedureOperand(out, *image.procedures, edge, declaration)) return false;
        cursor = site.position;
      }
      out << text.substr(cursor, site.end - cursor);
      if (named) {
        out << " // ";
        WriteDeclaration(out, edge, declaration);
      }
      if (load != edge.end()) {
        out << (named ? "; " : " // ");
        WriteTargetLoad(out, edge, *load);
      } else if (show_history) {
        out << (named ? "; " : " // ") << "historical load at +" << historical->at("byte_offset")
            << " from " << LoadAddressText(*historical) << " (registers at load)";
        if (historical->contains("base_calculation"))
          WriteBaseCalculation(out, historical->at("base_calculation"));
        else WriteBaseSource(out, historical->at("base_source"));
      }
      if (site.call_index < images.size() && images[site.call_index] != SIZE_MAX) {
        const auto function = images[site.call_index];
        if (local || function >= entries.size()) return false;
        const auto& implementation = entries.at(function);
        const auto& id = implementation.at("id");
        if (declaration == DeclarationKind::kDefinition) {
          if (edge.at("procedure_definition").at("image_entry") != id) return false;
        } else if (declaration == DeclarationKind::kPreemptible) {
          if (edge.at("target_va") != implementation.at("va")) return false;
        } else if (load == edge.end()) {
          return false;
        } else if (load->contains("slot_definition")) {
          if (load->at("slot_definition").at("image_entry") != id) return false;
        } else {
          const auto& slot = load->at("initial_code_slot");
          if (slot.at("image_range") != id || slot.at("byte_offset") != 0) return false;
        }
        WriteImageInterface(out, notes, implementation);
      }
      if (!landing.empty()) out << (named || load != edge.end() || show_history ? "; " : " // ") << landing;
      if (!state.empty()) out << (named || load != edge.end() || show_history || !landing.empty() ? "; " : " // ")
                              << "pre-transfer state only: " << state;
      if (target && uses.Registers()) {
        out << (state.empty() ? " // " : "; ") << "observed callee bases: ";
        WriteAddressUses(out, notes, uses, producers);
        DescribeBaseLayouts(out, notes, *target, uses.Registers(), producers);
      }
      cursor = site.end;
      continue;
    }
    if (!cursor) header(true);
    const auto& shape = target->at(notes.at("entry_interface").get_ref<const std::string&>());
    out << text.substr(cursor, site.position - cursor) << arguments
        << text.substr(site.position, site.end - site.position)
        << " // on normal return -> ";
    WriteRegisterResult(out, shape);
    out << observations;
    cursor = site.end;
  }
  if (first_input != origins.size() || !writes.empty()) return false;
  if (calls.empty())
    out << "// Machine-state view. The return target and preserved registers are not ABI guarantees.\n";
  else if (!cursor) header(false);
  out << text.substr(cursor);
  return true;
}

void WriteReadingRoutes(std::ostream& out, const Json& transfers, const Json& calls, bool verified) {
  for (std::size_t i = 0; i < calls.size(); ++i) {
    const auto& notes = calls.at(i);
    const auto route = notes.find(verified ? "table_exception_route" : "candidate_exception_route");
    if (route == notes.end()) continue;
    if (route->contains("frame_begin"))
      out << "// Call +" << transfers.at(i).at("byte_offset") << " uses frame rule +"
          << route->at("frame_begin") << ".\n";
    if (verified && !route->contains("landing_offset")) {
      out << "// Call +" << transfers.at(i).at("byte_offset")
          << (route->contains("no_local_landing") ? " has no local landing in the table.\n"
                                                  : " has no covering exception entry.\n");
    } else if (route->contains("landing_offset"))
      out << "// Call +" << transfers.at(i).at("byte_offset")
          << (verified ? " has table landing +" : " has candidate landing +")
          << route->at("landing_offset")
          << (verified ? " (verified table, " : " (unverified table, ") << "function-relative bytes, "
          << "first action " << route->at("first_action").get_ref<const std::string&>() << ")"
          << (route->contains("action_head") ? " starting at #" + route->at("action_head").dump() : "")
          << (route->contains("action_scope") && route->at("action_scope") == "handler_chain"
                  ? " with handler selection pending" : "")
          << (route->contains("exception_specification")
                  ? " with an unverified exception specification.\n" : ".\n");
  }
}

bool WriteLandingReading(ReadingImage image, std::ostream& out, const Json& entries, Json& reading,
                         const artifact::MappingEffects& mappings,
                         const artifact::RecoveryEvidence::LandingReading* handlers, bool verified_routes,
                         std::span<const std::size_t> images = {}) {
  if (handlers) {
    out << (verified_routes
            ? "\n// Separate landing paths. Table offsets verified, unwind state and handler execution unverified.\n"
            : "\n// Separate candidate exception paths. No verified edge from the body above.\n") <<
           "// landing is a function-relative byte offset. State s is supplied after unwinding.\n"
           "// Calls continue only on normal return. Stop on any further throw or fault.\n"
           "// Entry offsets:";
    for (auto entry : handlers->entries) out << " +" << entry;
    out << "\n";
    if (!handlers->shared_code.empty()) {
      out << "// Also reachable from ordinary entry, with independent input state:";
      for (const auto& range : handlers->shared_code)
        out << " [+" << range.begin << ", +" << range.end << ")";
      out << "\n";
    }
    for (const auto& stop : handlers->stops) {
      if (stop.taken_displacement)
        out << "// Stop on taken edge at +" << stop.offset << " (displacement "
            << *stop.taken_displacement << ")\n";
      else
        out << "// Stop before +" << stop.offset << " (" << stop.reason << ")\n";
    }
    const auto* name = verified_routes ? "landing_paths" : "candidate_handlers";
    auto& region = reading.at("exception_boundary").at(name);
    WriteReadingRoutes(out, region.at("calls"), region.at("calls"), verified_routes);
    out << name << "(landing, s) {\n";
    if (!WriteProjection(image, out, entries, region, mappings, region.at("calls"), handlers->text,
                         handlers->origins, handlers->positions, handlers->stack_writes, nullptr, images)) return false;
    out << "}\n";
  }
  return true;
}

void WriteExceptionType(std::ostream& out, const Json& node) {
  if (node.contains("type_va")) out << " at " << node.at("type_va");
  if (node.contains("slot_va")) out << " at slot " << node.at("slot_va");
  for (const auto* key : {"slot_import", "object_definition"}) {
    if (const auto ref = node.find(key); ref != node.end())
      out << " " << key << " " << ref->at("name").dump(-1, ' ', true, Json::error_handler_t::replace);
  }
  if (node.contains("initial_data_va")) out << " initially " << node.at("initial_data_va");
}

void WriteExceptionMetadata(std::ostream& out, const Json& boundary) {
  if (const auto rows = boundary.find("frame_rows"); rows != boundary.end()) {
    out << "// Declared frame rules only. Canonical frame address (CFA) and saved state are unverified.\n";
    for (const auto& row : *rows) {
      out << "// Frame [+" << row.at("begin") << ", +" << row.at("end") << "): CFA = column "
          << row.at("base_column") << " + " << row.at("displacement");
      for (const auto& save : row.at("saves"))
        out << ", column " << save.at("column") << " at CFA"
            << (save.at("offset") < 0 ? "" : "+") << save.at("offset");
      out << "\n";
    }
  }
  if (const auto actions = boundary.find("actions"); actions != boundary.end()) {
    out << (boundary.contains("candidate_layout") ? "// Candidate actions" : "// Table actions")
        << " in linked image coordinates. Runtime types and handler execution are unverified.\n";
    for (const auto& node : *actions) {
      out << "// #" << node.at("id") << " " << node.at("kind").get_ref<const std::string&>();
      if (node.contains("list_offset")) out << " list offset " << node.at("list_offset");
      else out << " selector " << node.at("selector");
      WriteExceptionType(out, node);
      if (node.contains("next")) out << ", next #" << node.at("next");
      out << "\n";
    }
  }
  if (const auto entries = boundary.find("specification_entries"); entries != boundary.end()) {
    out << "// Candidate exception specifications. List positions count bytes from 1.\n";
    for (const auto& node : *entries) {
      out << "// Specification +" << node.at("offset");
      if (node.contains("end")) {
        out << " end of list\n";
        continue;
      }
      out << " type index " << node.at("type_index");
      WriteExceptionType(out, node);
      out << ", next +" << node.at("next_offset") << "\n";
    }
  }
  const auto layout = boundary.find("candidate_layout");
  if (layout == boundary.end()) return;
  for (const auto* key : {"slot_import", "untyped_import", "slot_definition", "initial_code_slot"}) {
    if (const auto slot = layout->find(key); slot != layout->end()) {
      out << "// Personality pointer, " << SlotNote(*slot) << ".\n";
      return;
    }
  }
}

bool WriteReading(artifact::InitialTextIndex& texts, artifact::ProcedureEntries& locations,
                  std::span<const artifact::Function> functions,
                  const std::filesystem::path& directory, Json& entries, const ReadingBody& body,
                  const artifact::MappingEffects& mappings, const Json& procedures) {
  auto& caller = entries.at(body.caller);
  const ReadingImage image{texts, functions[body.caller].start, locations, &procedures};
  auto& reading = caller.at("reading");
  const auto& transfers = caller.contains("call_summary")
      ? caller.at("call_summary").at("calls") : reading.at("calls");
  std::ofstream out(directory / reading.at("path").get<std::string>(), std::ios::binary);
  if (!out) return false;
  out << "// Reading only. State s includes registers, flags and memory.\n";
  if (caller.contains("call_summary")) WriteBaseLoads(out, caller.at("call_summary"));
  // The prefix ends at the first transfer. A later visit to that same
  // instruction after a call may use a different address or value.
  if (const auto region = caller.find("entry_region"); region != caller.end()) {
    for (const auto& stop : region->at("transfers")) {
      const auto load = stop.find("target_load");
      if (load == stop.end()) continue;
      auto slot = load->find("slot_import");
      if (slot == load->end()) slot = load->find("untyped_import");
      if (slot == load->end()) slot = load->find("slot_definition");
      if (slot == load->end()) slot = load->find("initial_code_slot");
      if (slot == load->end()) continue;
      out << "// Entry path before any call, +" << stop.at("byte_offset")
          << " via load at +" << load->at("byte_offset") << ", " << SlotNote(*slot) << '\n';
    }
  }
  if (reading.contains("entry_window")) {
    out << "// Partial entry only. Overlapping ranges prevent function attribution.\n";
    const auto& window = reading.at("entry_window");
    if (!window.contains("target_va"))
      out << "// function_address refers only to the loaded start of this range.\n";
    if (window.contains("target_va")) {
      const bool relative = window.at("address_domain") == "image";
      out << "// Jump only. Destination code is not followed.\n  transfer_to("
          << (relative ? "image_address(" : "") << window.at("target_va")
          << (relative ? ")" : "") << ", s);\n";
    }
  }
  if (reading.contains("environment_boundary"))
    out << "// Partial paths only. After an environment request, continue only on resumption\n"
           "// at the next instruction. Registers, flags and memory come from the new state.\n";
  if (reading.at("continuation") == "no_local_exit")
    out << "// Normal edges stay inside this range. Faults and abnormal transfers remain possible.\n";
  if (reading.contains("exception_boundary"))
    out << "// Partial normal paths only. Stop on a throw or fault.\n"
           "// Handler selection, cleanup and resumption are not shown.\n";
  if (reading.contains("exception_boundary")) WriteExceptionMetadata(out, reading.at("exception_boundary"));
  const bool verified_routes = reading.contains("exception_boundary") &&
      reading.at("exception_boundary").contains("verified_layout");
  if (verified_routes || (reading.contains("exception_boundary") &&
                          reading.at("exception_boundary").contains("candidate_layout"))) {
    WriteReadingRoutes(out, transfers, reading.at("calls"), verified_routes);
  }
  if (reading.contains("instruction_boundaries")) {
    for (const auto& stop : reading.at("instruction_boundaries")) {
      out << "// +" << stop.at("byte_offset") << (stop.contains("taken_displacement")
          ? " taken edge leaves the known range, displacement " + stop.at("taken_displacement").dump()
          : " stopped before instruction, " + stop.at("reason").get<std::string>()) << "\n";
    }
  }
  if (!WriteProjection(image, out, entries, reading, mappings, transfers, body.text, body.origins, body.positions,
                       body.stack_writes, &caller, body.definitions)) return false;
  if (!WriteLandingReading(image, out, entries, reading, mappings, body.handlers.get(), verified_routes,
                           body.handler_definitions)) return false;
  out.close();
  return !out.fail();
}

void DescribeVersion(Json& target, const artifact::UndefinedSymbol& symbol) {
  if (symbol.version) {
    const auto& version = *symbol.version;
    target["required_version"] = {{"name", version.name}, {"dependency", version.dependency},
                                  {"weak", version.weak}};
  }
}

// A procedure slot proves a use, not a type. Keep the existing broad
// category while distinguishing an explicit lack of type from other kinds.
void DescribeSymbolKind(Json& item, artifact::SymbolKind kind) {
  using enum artifact::SymbolKind;
  item["kind"] = kind == kData ? "data" : kind == kFunction ? "function"
                 : kind == kThreadLocal ? "thread_local" : "unknown";
  if (kind == kUntyped) item["untyped"] = true;
}

Json DescribeUndefined(const artifact::UndefinedSymbol& symbol) {
  Json item{{"index", symbol.index}, {"name", symbol.name}, {"weak", symbol.weak}};
  DescribeSymbolKind(item, symbol.kind);
  if (symbol.kind == artifact::SymbolKind::kFunction || symbol.kind == artifact::SymbolKind::kUntyped)
    DescribeSpelling(item, symbol.name);
  DescribeVersion(item, symbol);
  return item;
}

Json DescribeObjectSlot(const artifact::ObjectDefinition& object) {
  return {{"table", "dynamic"}, {"index", object.symbol_index}, {"name", object.name},
          {"weak", object.weak}, {"slot_va", object.destination.value},
          {"definition_va", object.definition.value}, {"bytes", object.bytes}, {"value_known", false}};
}

using artifact::BaseSlotObservation;

enum class DataSlotRole { kLoadBase, kExceptionType };

std::optional<BaseSlotObservation> DescribeLinkedData(
    Json& node, artifact::LoadCoordinate base, const artifact::Backend& backend,
    const artifact::ModuleInfo* module, DataSlotRole role) {
  if (!module) return {};
  const auto* write = module->FindPointerSlot({base.address});
  if (const auto* symbol = write ? module->FindUndefined(write->symbol_index) : nullptr) {
    if (role == DataSlotRole::kExceptionType && symbol->kind != artifact::SymbolKind::kData &&
        symbol->kind != artifact::SymbolKind::kUntyped) return {};
    node["slot_import"] = DescribeUndefined(*symbol);
    node["slot_import"]["table"] = "dynamic";
  } else if (const auto* object = module->FindObjectSlot({base.address})) {
    node["object_definition"] = DescribeObjectSlot(*object);
    return BaseSlotObservation{{object->definition.value, base.bias_alignment}, object->bytes};
  } else if (!write) {
    if (const auto initial = backend.InitialDataPointer({base.address})) {
      node["initial_data_va"] = initial->value;
      return BaseSlotObservation{{initial->value, base.bias_alignment}};
    }
  }
  return {};
}

std::optional<BaseSlotObservation> DescribeBaseSlot(
    Json& node, const artifact::Address& start, const artifact::TargetLoadOperand& load,
    const artifact::TargetLoad::TableBase& address, const artifact::Backend& backend,
    const artifact::ModuleInfo* module) {
  const auto base = artifact::LoadCoordinate::LinkedSlot(start, load, address);
  if (!base) return {};
  node["linked_address"] = {{"va", base->address}, {"requires_bias_multiple_of", base->bias_alignment}};
  return DescribeLinkedData(node, *base, backend, module, DataSlotRole::kLoadBase);
}

using artifact::BaseSlotIndex;

Json DescribeBaseCondition(const BaseSlotObservation& base) {
  return {{"requires_base", base.object_bytes ? "object_definition" : "initial_data"},
          {"base_va", base.coordinate.address}};
}

std::optional<BaseSlotObservation> DescribeBaseCandidate(
    Json& node, const BaseSlotObservation& base, artifact::LoadCoordinate address,
    const artifact::Backend& backend, const artifact::ModuleInfo* module) {
  auto& candidate = node["base_candidate"] = DescribeBaseCondition(base);
  candidate["linked_address"] = {{"va", address.address}, {"requires_bias_multiple_of", address.bias_alignment}};
  return DescribeLinkedData(candidate, address, backend, module, DataSlotRole::kLoadBase);
}

BaseSlotIndex DescribeBaseLoads(Json& view, std::span<const artifact::TargetBaseLoad> loads,
                                const artifact::Address& start, const artifact::Backend& backend,
                                const artifact::ModuleInfo* module,
                                std::span<const artifact::TargetBaseSelection> selections = {}) {
  BaseSlotIndex result;
  for (const auto& selection : selections) {
    Json node{{"byte_offset", selection.offset}};
    if (selection.flags_offset) node["flags_offset"] = *selection.flags_offset;
    if (selection.condition_holds) node["condition_holds"] = *selection.condition_holds;
    if (selection.when_true) DescribeBaseObservation(node, *selection.when_true, "true_source", "true_calculation");
    if (selection.when_false) DescribeBaseObservation(node, *selection.when_false, "false_source", "false_calculation");
    view["target_base_selections"].push_back(std::move(node));
  }
  if (loads.empty()) return result;
  auto& table = view["target_base_loads"] = Json::array();
  for (const auto& load : loads) {
    auto node = DescribeTargetLoad(load.operand);
    node["value_known"] = false;
    if (load.selection_input_only) node["selection_input_only"] = true;
    if (!load.pointee.empty()) node["pointee_accesses"] = DescribeMembers(load.pointee);
    for (const auto& use : load.accesses) node["pointee_sites"].push_back(DescribeDereference(use));
    if (const auto& source = load.base_source) {
      DescribeBaseObservation(node, *source, "base_source", "base_calculation");
      if (!load.selection_input_only && source->kind == artifact::ReadingCall::BaseSource::Kind::kPcRelative &&
          !source->computed_index) {
        const artifact::TargetLoad::TableBase address{source->value, source->offset, source->alignment_shift};
        if (auto base = DescribeBaseSlot(node, start, load.operand, address, backend, module))
          result.emplace(std::pair{load.operand.offset, load.operand.part}, *base);
      }
    }
    table.push_back(std::move(node));
  }
  artifact::FollowBaseSlots(loads, result, [&](std::size_t index, const BaseSlotObservation& base,
                                               artifact::LoadCoordinate address) {
    return DescribeBaseCandidate(table.at(index), base, address, backend, module);
  });
  return result;
}

// Keep the two sides of a many-to-many relation separate. Reference
// coordinates point into provider_references, never into another image's
// function table. Physical prefixes have their own consumer coordinates.
class ProviderLinks {
 public:
  enum class Transfer { kCall, kTail, kJump };
  // Borrowed only during synchronous description. Observe copies the keys.
  struct Prefix {
    std::string_view group, name;
  };
  struct LandingPath {
    std::size_t function;
  };
  // A shared source can reach many stops. Keep its graph coordinate
  // separate from observed transfer sites, without expanding those paths.
  struct Source {
    ProviderLinks* links;
    std::variant<std::size_t, Prefix> owner;
    std::size_t node;

    void Observe(const artifact::ImportWrite& write, std::uint64_t alignment) const {
      if (!links) return;
      const auto it = links->groups_.find(write.symbol_index);
      if (it == links->groups_.end()) return;
      Json origin{{"target_source", node}, {"slot_va", write.destination.value},
                  {"requires_bias_multiple_of", alignment}};
      if (const auto* prefix = std::get_if<Prefix>(&owner)) {
        origin["group"] = prefix->group;
        origin["prefix"] = prefix->name;
      } else {
        origin["function"] = std::get<std::size_t>(owner);
      }
      it->second["source_candidates"].push_back(std::move(origin));
    }
  };
  struct Site {
    ProviderLinks* links;
    std::variant<std::size_t, Prefix, LandingPath> owner;
    std::size_t offset;
    Transfer transfer;

    void Observe(const artifact::ImportWrite& write, std::optional<std::uint64_t> alignment = {}) const {
      if (!links) return;
      const auto it = links->groups_.find(write.symbol_index);
      if (it == links->groups_.end()) return;
      Json site{{"byte_offset", offset}, {"slot_va", write.destination.value},
                {"kind", transfer == Transfer::kJump ? "jump" : transfer == Transfer::kTail ? "tail" : "call"},
                {"evidence", alignment ? "pointer_load" : "procedure_linkage_table"}};
      if (alignment) site["requires_bias_multiple_of"] = *alignment;
      if (const auto* prefix = std::get_if<Prefix>(&owner)) {
        site["group"] = prefix->group;
        site["prefix"] = prefix->name;
        it->second["prefix_sites"].push_back(std::move(site));
      } else if (const auto* landing = std::get_if<LandingPath>(&owner)) {
        site["function"] = landing->function;
        it->second["landing_sites"].push_back(std::move(site));
      } else {
        site["function"] = std::get<std::size_t>(owner);
        it->second["sites"].push_back(std::move(site));
      }
    }
  };

  struct ExceptionUses {
    ProviderLinks* links;
    std::size_t function;

    // A personality pointer belongs to the frame, without a call PC.
    void Observe(const artifact::ImportWrite& write, std::uint64_t alignment) const {
      if (!links) return;
      const auto it = links->groups_.find(write.symbol_index);
      if (it == links->groups_.end()) return;
      it->second["personality_uses"].push_back({{"function", function}, {"slot_va", write.destination.value},
                                                {"requires_bias_multiple_of", alignment}});
    }

    Site Landing(const artifact::ReadingCall& call) const {
      return {links, LandingPath{function}, call.offset, call.tail ? Transfer::kTail : Transfer::kCall};
    }
  };

  void Reference(std::uint64_t symbol, std::size_t provider, const char* group, std::size_t index) {
    groups_[symbol]["references"].push_back({{"provider_index", provider}, {"group", group}, {"index", index}});
  }

  Json Release() && {
    auto rows = Json::array();
    for (auto& [symbol, group] : groups_) {
      if (!group.contains("sites")) {
        if (!group.contains("prefix_sites") && !group.contains("landing_sites") &&
            !group.contains("personality_uses") && !group.contains("source_candidates")) continue;
        group["sites"] = Json::array();
      }
      group["import_index"] = symbol;
      group["binding_verified"] = false;
      rows.push_back(std::move(group));
    }
    return rows;
  }

 private:
  std::map<std::uint64_t, Json> groups_;
};

Json DescribeSlotDefinition(const artifact::ProcedureDefinition& definition, artifact::ProcedureEntries& entries,
                            ImageSite image = {}) {
  Json declaration{{"table", "dynamic"}, {"index", definition.symbol_index},
                   {"slot_va", definition.destination.value}, {"name", definition.name},
                   {"definition_va", definition.definition.value}, {"weak", definition.weak}};
  DescribeSpelling(declaration, definition.name);
  if (const auto entry = entries.Find(definition)) {
    image.Observe(entry->function);
    declaration["image_entry"] = "function_" + std::to_string(entry->function);
    if (const auto* version = entry->version) {
      declaration["non_default"] = version->non_default;
      if (version->version) declaration["version"] = *version->version;
    }
  }
  return declaration;
}

struct TargetSlot {
  enum class Kind { kImport, kUntyped, kDefinition, kInitial };
  Kind kind;
  Json declaration;
  const char* Key() const {
    if (kind == Kind::kInitial) return "initial_code_slot";
    if (kind == Kind::kDefinition) return "slot_definition";
    return kind == Kind::kUntyped ? "untyped_import" : "slot_import";
  }
};

Json DescribeSlotImport(const artifact::UndefinedSymbol& declaration, artifact::LoadCoordinate base) {
  Json slot{{"table", "dynamic"}, {"index", declaration.index}, {"name", declaration.name},
            {"slot_va", base.address}, {"requires_bias_multiple_of", base.bias_alignment}};
  slot["weak"] = declaration.weak;
  slot["value_known"] = false;
  DescribeSymbolKind(slot, declaration.kind);
  DescribeSpelling(slot, declaration.name);
  DescribeVersion(slot, declaration);
  return slot;
}

std::optional<TargetSlot> DescribeLinkedSlot(const artifact::ModuleInfo* module, artifact::LoadCoordinate base,
                                             artifact::ProcedureEntries& entries, const auto& site,
                                             ImageSite image = {})
    requires requires(const artifact::ImportWrite& write) { site.Observe(write, base.bias_alignment); }
{
  if (const auto* definition = module ? module->FindPointerDefinition({base.address}) : nullptr) {
    auto slot = DescribeSlotDefinition(*definition, entries, image);
    slot["requires_bias_multiple_of"] = base.bias_alignment;
    slot["value_known"] = false;
    return TargetSlot{TargetSlot::Kind::kDefinition, std::move(slot)};
  }
  const auto* write = module ? module->FindPointerSlot({base.address}) : nullptr;
  if (!write) {
    const auto initial = entries.FindInitialPointer({base.address});
    if (!initial) return {};
    Json slot{{"slot_va", base.address}, {"requires_bias_multiple_of", base.bias_alignment},
              {"linked_target_va", initial->target.value}, {"value_known", false}};
    if (const auto& location = initial->location) {
      if (!location->offset) image.Observe(location->function);
      slot["image_range"] = "function_" + std::to_string(location->function);
      slot["byte_offset"] = location->offset;
    }
    return TargetSlot{TargetSlot::Kind::kInitial, std::move(slot)};
  }
  const auto* declaration = module->FindUndefined(write->symbol_index);
  using enum artifact::SymbolKind;
  if (!declaration || (declaration->kind != kFunction && declaration->kind != kUntyped)) return {};
  // This read cannot create a provider candidate. An untyped declaration
  // can join an existing group only through an independent procedure slot.
  site.Observe(*write, base.bias_alignment);
  auto slot = DescribeSlotImport(*declaration, base);
  return TargetSlot{declaration->kind == kUntyped ? TargetSlot::Kind::kUntyped : TargetSlot::Kind::kImport,
                    std::move(slot)};
}

void DescribeSlotCandidate(Json& node, const artifact::TargetLoadOperand& load, const BaseSlotObservation& base,
                           std::uint64_t addend, const artifact::ModuleInfo* module, artifact::ProcedureEntries& entries) {
  if (!module) return;
  const auto coordinate = base.FixedSlot(load, addend);
  if (!coordinate) return;
  // Neither a provider use nor an image reference follows from a hypothetical base.
  if (auto slot = DescribeLinkedSlot(module, *coordinate, entries, ProviderLinks::Site{})) {
    auto& candidate = node["slot_candidate"];
    candidate = DescribeBaseCondition(base);
    candidate[slot->Key()] = std::move(slot->declaration);
  }
}

std::optional<TargetSlot> DescribeTargetSlot(const artifact::ModuleInfo& module, const artifact::Address& start,
                                             const artifact::TargetLoadOperand& load,
                                             const artifact::TargetLoad::TableBase& address,
                                             artifact::ProcedureEntries& entries, const auto& site,
                                             ImageSite image = {}) {
  const auto base = artifact::LoadCoordinate::LinkedSlot(start, load, address);
  if (!base) return {};
  return DescribeLinkedSlot(&module, *base, entries, site, image);
}

Json DescribeSymbol(const artifact::VersionedSymbol& symbol) {
  Json entry = {{"index", symbol.index}, {"name", symbol.name},
                {"non_default", symbol.non_default}, {"weak", symbol.weak}};
  DescribeSpelling(entry, symbol.name);
  if (symbol.version) entry["version"] = *symbol.version;
  return entry;
}

void DescribeRequiredSymbol(Json& site, const RequiredChain::Symbol& declaration, std::string_view soname) {
  if (const auto* imported = std::get_if<std::reference_wrapper<const artifact::UndefinedSymbol>>(&declaration)) {
    const auto& symbol = imported->get();
    auto& entry = site["import"];
    entry = {{"index", symbol.index}, {"name", symbol.name}, {"weak", symbol.weak}};
    DescribeSymbolKind(entry, symbol.kind);
    DescribeVersion(entry, symbol);
  } else {
    site["definition"] = DescribeSymbol(
        std::get<std::reference_wrapper<const artifact::VersionedSymbol>>(declaration));
    site["soname"] = soname;
  }
}

// Publish each settled implementation once, even with nested fan-out.
// A path ends at a declaration or continues to another physical body.
void DescribeRequiredBranches(Json& nodes, Json& endpoint, const RequiredChain& root, std::string_view soname) {
  const auto name = [](const RequiredChain& chain) { return "function_" + std::to_string(chain.EntryFunction()); };
  endpoint = {{"branch_root", name(root)}, {"entry_binding", RequiredBinding(root.entry_binding)},
              {"normal_paths_only", true}, {"maximum_hops", root.hops},
              {"maximum_assumed_local_bindings", root.assumed_local_bindings},
              {"maximum_local_tail_hops", root.local_tail_hops},
              {"maximum_exception_boundaries", root.exception_boundaries}};
  std::vector<const RequiredChain*> work{&root};
  while (!work.empty()) {
    const auto& chain = *work.back();
    work.pop_back();
    const auto id = name(chain);
    if (nodes.contains(id)) continue;
    auto& node = nodes[id];
    auto& sites = node["calls"] = Json::array();
    const auto append = [&](std::size_t offset, bool tail) -> Json& {
      sites.push_back({{"byte_offset", offset}, {"tail", tail}});
      return sites.back();
    };
    const auto follow = [&](Json& site, RequiredChain::Binding binding, const RequiredChain& suffix) {
      site["target_function"] = name(suffix);
      site["binding"] = RequiredBinding(binding);
      work.push_back(&suffix);
    };
    if (const auto& step = chain.step) {
      const auto& next = step->suffix.get();
      if (chain.exception_boundaries > next.exception_boundaries) node["exception_boundary"] = ExceptionBoundary();
      follow(append(step->offset, step->tail), step->binding, next);
      continue;
    }
    if (chain.endpoint_omits_handlers) node["exception_boundary"] = ExceptionBoundary();
    if (const auto* branches = std::get_if<RequiredChain::Branches>(&chain.declaration)) {
      for (const auto& branch : *branches) {
        auto& site = append(branch.offset, branch.tail);
        if (const auto* target = std::get_if<RequiredChain::Branch::Target>(&branch.destination))
          follow(site, target->binding, target->suffix.get());
        else DescribeRequiredSymbol(site, std::get<RequiredChain::Symbol>(branch.destination), soname);
      }
    } else {
      DescribeRequiredSymbol(append(chain.endpoint_offset, chain.endpoint_tail),
                             std::get<RequiredChain::Symbol>(chain.declaration), soname);
      for (const auto& other : chain.alternatives)
        DescribeRequiredSymbol(append(other.offset, other.tail), other.symbol, soname);
    }
  }
}

void DescribeLoaderReferences(Json& row, const artifact::ModuleInfo& module, artifact::VirtualAddress entry) {
  const auto refs = std::ranges::equal_range(module.resolvers, entry.value, {},
      [](const artifact::ResolverReference& ref) { return ref.entry.value; });
  for (const auto& ref : refs) {
    if (const auto* symbol = std::get_if<artifact::VersionedSymbol>(&ref.origin))
      row["resolver_symbols"].push_back(DescribeSymbol(*symbol));
    else
      row["resolver_slots"].push_back(std::get<artifact::VirtualAddress>(ref.origin).value);
  }
  using Slot = artifact::LifecycleSlot;
  const auto slots = std::ranges::equal_range(module.lifecycle_slots, entry.value, {},
                                               [](const Slot& slot) { return slot.target.value; });
  for (const auto& slot : slots) {
    Json item{{"index", slot.index}, {"slot_va", slot.location.value}};
    switch (slot.array) {
      case Slot::Array::kPreinit: item["array"] = "preinit"; break;
      case Slot::Array::kInit: item["array"] = "init"; break;
      case Slot::Array::kFini: item["array"] = "fini"; break;
    }
    switch (slot.encoding) {
      case Slot::Encoding::kFixed: item["encoding"] = "fixed"; break;
      case Slot::Encoding::kRela: item["encoding"] = "rela"; break;
      case Slot::Encoding::kRelr: item["encoding"] = "relr"; break;
    }
    row["lifecycle_slots"].push_back(std::move(item));
  }
}

struct ProviderSources {
  Json manifest;
  std::map<std::size_t, artifact::ProfileDefinition> definitions;

  std::map<std::size_t, std::string> readings;
  std::map<std::string, std::string> machine_files;

  bool Recover(const artifact::Backend& provider, const std::set<std::size_t>& roots, std::size_t index);
  bool Publish(const std::filesystem::path& output, std::size_t index);
};

std::string_view DescribeProvider(const artifact::FunctionImports& requests,
                                  const std::filesystem::path& path, Json& item,
                                  std::string_view profile, ProviderSources* sources,
                                  ProviderLinks& links, std::size_t provider_index) {
  auto opened = corpus::AbcFile::Open(path);
  auto* file = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!file) return "provider_open_failed";
  if ((*file)->PrepareSnapshot() || (*file)->Snapshot().empty()) return "provider_read_failed";
  const auto bytes = (*file)->Snapshot();
  const auto* factory = artifact::SelectFrontend(bytes);
  if (!factory) return "provider_requires_native_input";
  const auto result = factory->Visit(bytes, [&](const artifact::Backend& provider) {
    const auto description = provider.Describe();
    if (description.module) item["soname"] = description.module->name;
    std::set<std::size_t> roots;
    using Requirement = artifact::FunctionImports::Requirement;
    const auto describe = [&](Requirement requirement, const char* functions, const char* indirect) {
      auto& matches = item[functions] = Json::array();
      for (const auto& ref : requests.Match(provider, requirement)) {
        if (sources) {
          roots.insert(ref.function);
          links.Reference(ref.import_index, provider_index, functions, matches.size());
        }
        Json row{{"import_index", ref.import_index}, {"definition_index", ref.definition_index},
                 {"provider_function", ref.function}, {"provider_va", ref.address.value},
                 {"weak", ref.weak}, {"non_default", ref.non_default}};
        if (ref.via_procedure_slot) row["via_procedure_slot"] = true;
        matches.push_back(std::move(row));
      }
      auto& resolvers = item[indirect] = Json::array();
      for (const auto& ref : requests.MatchResolvers(provider, requirement)) {
        if (sources) {
          if (ref.resolver_function) roots.insert(*ref.resolver_function);
          links.Reference(ref.import_index, provider_index, indirect, resolvers.size());
        }
        Json row{{"import_index", ref.import_index}, {"definition_index", ref.definition_index},
                 {"resolver_va", ref.resolver.value}, {"weak", ref.weak}, {"non_default", ref.non_default}};
        if (ref.resolver_function) row["resolver_function"] = *ref.resolver_function;
        if (ref.via_procedure_slot) row["via_procedure_slot"] = true;
        resolvers.push_back(std::move(row));
      }
    };
    describe(Requirement::kVersioned, "matches", "resolver_declarations");
    describe(Requirement::kUnversioned, "unversioned_matches", "unversioned_resolver_declarations");
    describe(Requirement::kOutsideDependencies, "other_named_functions", "other_named_resolvers");
    if (sources && !sources->Recover(provider, roots, provider_index)) return 1;
    return 0;
  }, profile);
  if (std::holds_alternative<artifact::Failure>(result)) return "invalid_provider";
  if (std::get<int>(result)) return "invalid_provider_adapter";
  const auto fingerprint = (*file)->Fingerprint();
  const auto* identity = std::get_if<corpus::FileFingerprint>(&fingerprint);
  if (!identity || (*file)->CheckUnchanged()) return "provider_identity_failed";
  item["sha256"] = Hex(identity->sha256);
  return {};
}

Json DescribeModule(const artifact::ModuleInfo& module, artifact::ProcedureEntries& entries) {
  Json symbols = Json::array();
  for (const auto& symbol : module.undefined_symbols) symbols.push_back(DescribeUndefined(symbol));
  Json result = {{"needed", module.needed},
                 {"undefined_symbols", std::move(symbols)},
                 {"incomplete", module.incomplete}};
  if (!module.name.empty()) result["name"] = module.name;
  if (module.symbolic_lookup) result["symbolic_lookup"] = true;
  if (module.incomplete_versions) result["diagnostics"]["incomplete_versions"] = true;
  if (module.misaligned_notes)
    result["diagnostics"]["section_alignment"]["misaligned_notes"] = module.misaligned_notes;
  if (module.late_local_symbols)
    result["diagnostics"]["symbol_binding"]["late_local_symbols"] = module.late_local_symbols;
  if (module.detached_objects)
    result["diagnostics"]["symbol_section"]["discarded_objects"] = module.detached_objects;
  if (module.verified_data_writes)
    result["diagnostics"]["relocation_target"]["verified_data_slots"] = module.verified_data_writes;
  if (module.import_writes) {
    auto writes = Json::array();
    for (const auto& write : *module.import_writes)
      writes.push_back({{"symbol_index", write.symbol_index},
                        {"va", write.destination.value},
                        {"relocation_type", write.relocation_type},
                        {"bytes", write.bytes},
                        {"addend", write.addend}});
    result["import_writes"] = std::move(writes);
    for (const auto& object : module.object_slots)
      result["object_slots"].push_back(DescribeObjectSlot(object));
    for (const auto& definition : module.pointer_definitions) {
      auto slot = DescribeSlotDefinition(definition, entries);
      slot["value_known"] = false;
      result["pointer_definitions"].push_back(std::move(slot));
    }
  }
  return result;
}
std::string_view ActionName(artifact::HandlerKind kind) {
  using enum artifact::HandlerKind;
  switch (kind) {
    case kCleanup: return "cleanup";
    case kCatchAll: return "catch_all";
    case kDirect: return "type";
    case kIndirect: return "type_slot";
    case kSpecification: return "exception_specification";
  }
  return "unknown";
}

Json DescribeAction(const artifact::ExceptionAction& item) {
  using enum artifact::HandlerKind;
  Json action{{"kind", ActionName(item.kind)}};
  action[item.kind == kSpecification ? "list_offset" : "selector"] = item.selector;
  if (item.kind == kDirect) action["type_va"] = item.address;
  if (item.kind == kIndirect) action["slot_va"] = item.address;
  return action;
}

// Serialize only the site-to-action bindings. The runtime and the engine
// share the action interpreter, including its unknown and forced outcomes.
struct SelectionProgram {
  std::string normal, landing;
  std::size_t sites = 0;
  bool image_relative = false;
  bool conflicting = false;

  void Include(const artifact::ReadingCall& call, const artifact::ExceptionRoute* route,
               bool from_landing) {
    if (!route) return;
    if (sites && image_relative != call.image_relative) conflicting = true;
    image_relative = call.image_relative;
    auto& cases = from_landing ? landing : normal;
    cases += "    case " + std::to_string(call.offset) + "ull: return ExceptionTable::SelectVerified(actions, " +
             std::to_string(route->target) + "ull, " + std::to_string(route->action) + ", match, forced);\n";
    ++sites;
  }

  std::string Render(std::span<const artifact::ExceptionAction> actions) const {
    std::string body =
        "// Include abcd/artifact/image.h before this function.\n"
        "// Body returning abcd::artifact::ExceptionSelection for a language unwind.\n"
        "// Inputs: uint64_t call_offset, bool from_landing, bool forced, match(action) -> optional<bool>.\n"
        "// Use ExceptionTypeBinding::Resolve with the same load instance and a target slot reader.\n"
        "// Selection only. Do not enter a handler without a separate frame and execution proof.\n"
        "  using namespace abcd::artifact;\n";
    if (actions.empty()) {
      body += "  constexpr std::span<const ExceptionAction> actions{};\n";
    } else {
      body += "  static constexpr ExceptionAction actions[] = {\n";
      for (const auto& item : actions) {
        using enum artifact::HandlerKind;
        const char* kind = nullptr;
        switch (item.kind) {
          case kCleanup: kind = "kCleanup"; break;
          case kCatchAll: kind = "kCatchAll"; break;
          case kDirect: kind = "kDirect"; break;
          case kIndirect: kind = "kIndirect"; break;
          case kSpecification: return {};
        }
        body += "    {" + std::to_string(item.selector) + "ull, " + std::to_string(item.next) +
                ", HandlerKind::" + kind + ", " + std::to_string(item.address) + "ull, " +
                (item.requires_matching ? "true" : "false") + "},\n";
      }
      body += "  };\n";
    }
    body += "  if (from_landing) {\n    switch (call_offset) {\n" + landing +
            "    default: return {ExceptionDecision::kUnknown};\n    }\n  }\n"
            "  switch (call_offset) {\n" + normal +
            "    default: return {ExceptionDecision::kUnknown};\n  }\n";
    return body;
  }
};

// Describe the rejected call alone. Never look up RTTI through a target
// address in the host, or infer a match from an address alone.
void DescribeHandler(Json& row, const artifact::ExceptionTable& table,
                     std::size_t offset) {
  using enum artifact::HandlerKind;
  const auto layout = artifact::ReadingRoutes::From(&table);
  if (!layout || layout->candidate) return;
  if (const auto* found = layout->Find(offset)) {
    const auto& route = *found;
    Json chain = Json::array();
    for (auto id = route.action; id;) {
      const auto& item = table.actions[id - 1];
      if (item.kind == kSpecification) return;  // Reading only.
      chain.push_back(DescribeAction(item));
      id = item.next;
    }
    auto selected =
        table.Select(route, [](const auto&) { return std::optional<bool>{}; });
    row["landing_offset"] = route.target;
    row["exception_actions"] = std::move(chain);
    if (selected.decision == artifact::ExceptionDecision::kCatch)
      row["unconditional_selector"] = selected.selector;
    return;
  }
}
bool Write(const std::filesystem::path& path, const std::string& value,
           std::ios::openmode mode = std::ios::trunc) {
  std::ofstream stream(path, std::ios::binary | mode);
  stream << value;
  stream.close();
  return !stream.fail();
}

// Non-indexed origins share one lookup per image. Keep the stop's own
// root even when different branches share part of an expression.
class EntryJumps {
 public:
  void Observe(std::size_t owner, const artifact::EntryRegion& region,
               const artifact::EntryJumpPlan& plan, Json& transfers) {
    if (plan.sites.empty()) return;
    const auto name = [](auto id) { return "choice_" + std::to_string(id); };
    const auto match = [&](const artifact::EntryJumpPlan::Target& target) {
      targets_.insert(target.function);
      return "match(" + std::to_string(target.address) + "ull, " +
             std::to_string(target.alignment) + "ull, " + std::to_string(target.function) + "ull)";
    };
    cases_ += "    case " + std::to_string(owner) + "ull: {\n"
              "      unsigned reg;\n      switch (at) {\n";
    std::string results;
    for (const auto& site : plan.sites) {
      const auto& stop = region.stops[site.stop];
      const auto& reg = std::get<artifact::RegisterDestination>(stop.destination);
      transfers.at(site.stop)["entry_jump_lookup"] = "entry_jump_handoff";
      const auto label = "        case " + std::to_string(stop.offset) + "ull: ";
      cases_ += label + "reg = " + std::to_string(reg.number) + "; break;\n";
      const auto* id = std::get_if<std::uint32_t>(&site.destination);
      results += label + "return " + (id ? name(*id) :
          match(std::get<artifact::EntryJumpPlan::Target>(site.destination))) + ";\n";
    }
    sites_ += plan.sites.size();
    cases_ += "        default: return {};\n      }\n"
              "      const unsigned long long loaded = read_register(reg);\n"
              "      if (loaded < bias) return {};\n"
              "      const auto match = [&](unsigned long long address, unsigned long long alignment,\n"
              "                             unsigned long long function) -> entry_jump_location {\n"
              "        if (bias % alignment || loaded - bias != address) return {};\n"
              "        return {true, function};\n      };\n";
    std::vector<bool> emitted(region.target_sources.nodes.size());
    for (const auto& choice : plan.order) {
      const auto var = name(choice.source);
      if (choice.target) {
        cases_ += "      const auto " + var + " = " + match(*choice.target) + ";\n";
      } else {
        cases_ += "      entry_jump_location " + var + "{};\n";
        const auto& merge = std::get<artifact::TargetSources::Merge>(region.target_sources.nodes[choice.source]);
        for (auto input : merge.inputs)
          if (input < emitted.size() && emitted[input])
            cases_ += "      if (!" + var + ".known) " + var + " = " + name(input) + ";\n";
      }
      emitted[choice.source] = true;
    }
    cases_ += "      switch (at) {\n" + results + "        default: return {};\n      }\n    }\n";
  }

  bool Publish(const std::filesystem::path& output, std::span<const LoadedEntry> entries, Json& manifest) const {
    if (!sites_) return true;
    std::map<LoadedEntry, std::vector<std::size_t>> routes;
    for (auto id : targets_) {
      const auto kind = entries[id];
      if (kind == LoadedEntry::kBody || kind == LoadedEntry::kLeaf || kind == LoadedEntry::kPrefix)
        routes[kind].push_back(id);
    }
    auto& proof = manifest["entry_jump_lookup"];
    proof = {{"path", "entry_jump.inc"}, {"entry", "entry_jump_handoff"}, {"sources", sites_},
             {"physical_entries", targets_.size()}, {"automatic", false}, {"miss", "unknown"},
             {"requires", {"same_loaded_instance", "verified_entry_stop"}},
             {"follow", "entry_jump_follow"}, {"termination", "unproved"}};
    const auto text =
        "// Match a register at an actual prefix stop. Do not repeat the original load.\n"
        "struct entry_jump_location { bool known; unsigned long long function; };\n"
        "template<class ReadRegister>\n"
        "inline entry_jump_location entry_jump_handoff(unsigned long long source, unsigned long long at,\n"
        "    unsigned long long bias, ReadRegister&& read_register) {\n"
        "  switch (source) {\n" + cases_ + "    default: return {};\n  }\n}\n" +
        JumpLandings::Follow("entry_jump") + JumpLandings::LoadedRoutes("entry_jump", routes, proof);
    return Write(output / "entry_jump.inc", text);
  }

 private:
  std::size_t sites_ = 0;
  std::string cases_;
  std::set<std::size_t> targets_;
};

bool ProviderSources::Publish(const std::filesystem::path& output, std::size_t index) {
  manifest["provider_index"] = index;
  if (definitions.empty() && readings.empty() && machine_files.empty()) return true;
  const auto directory = "provider_" + std::to_string(index);
  std::error_code ec;
  if (!std::filesystem::create_directory(output / directory, ec) || ec) return false;
  std::size_t row = 0;
  for (const auto& [id, definition] : definitions) {
    const auto path = directory + "/function_" + std::to_string(id) + ".pseudo.c";
    if (!Write(output / path, definition.text)) return false;
    manifest["definitions"].at(row++)["source"] = path;
  }
  definitions.clear();
  for (auto& view : manifest.at("readings")) {
    const auto id = view.at("function").get<std::size_t>();
    const auto path = directory + "/function_" + std::to_string(id) + ".reading.txt";
    if (!Write(output / path, readings.at(id))) return false;
    view["path"] = path;
  }
  readings.clear();
  for (const auto& [file, text] : machine_files)
    if (!Write(output / directory / file, text)) return false;
  machine_files.clear();
  return true;
}

// The main image already owns a fresh directory. Provider visits must finish
// and validate all snapshots before any file is created. Includes stay local
// to one image, while manifest paths are relative to the export root.
class MachineOutput {
 public:
  MachineOutput(const std::filesystem::path& directory) : target_(&directory) {}
  MachineOutput(std::size_t index, std::map<std::string, std::string>& files)
      : target_(Pending{"provider_" + std::to_string(index) + "/", files}) {}

  std::string Path(const std::string& file) const {
    if (const auto* pending = std::get_if<Pending>(&target_)) return pending->prefix + file;
    return file;
  }
  bool Store(const std::string& file, std::string text) const {
    if (const auto* pending = std::get_if<Pending>(&target_))
      return pending->files.try_emplace(file, std::move(text)).second;
    return Write(*std::get<const std::filesystem::path*>(target_) / file, text);
  }

 private:
  struct Pending {
    std::string prefix;
    std::map<std::string, std::string>& files;
  };
  std::variant<const std::filesystem::path*, Pending> target_;
};

// Both tables are ordered by linked entry. The owner provides the bound
// environment and checks for underflow before consulting the table.
constexpr auto entry_lookup_search = R"cpp(  };
  const u64 linked = pc - bias;
  u64 first = 0, last = sizeof(entries) / sizeof(entries[0]);
  while (first < last) {
    const u64 mid = first + (last - first) / 2;
    const auto& entry = entries[mid];
    if (linked < entry.address) last = mid;
    else if (linked > entry.address) first = mid + 1;
    else {
      if (bias > entry.limit || bias % entry.alignment) return false;
)cpp";
constexpr auto entry_lookup_invoke = R"cpp(      entry.invoke(s, context);
      return true;
    }
  }
  return false;
}
)cpp";

void DescribeLoadedLeaf(Json& proof, const artifact::OpenTailLeaf& leaf, const std::string& file) {
  const auto& binding = *leaf.binding;
  const auto& paths = leaf.paths;
  proof = {{"path", file}, {"scope", "leaf_machine_state"}, {"global_dispatch", false},
           {"steps", paths.matched}, {"return_sites", paths.returns},
           {"ordered_memory_steps", paths.ordered_fault_steps},
           {"requires", {"same_loaded_instance_and_valid_bias", "equal_entry_state",
                         "faithful_local_primitives", "same_ordered_memory_replies",
                         "synchronous_fault_before_step_commit", "nonmutating_observer"}},
           {"binding", {{"linked_entry", binding.entry}, {"extent_bytes", binding.bytes},
                        {"bias_alignment", binding.stride},
                        {"maximum_bias", binding.ExtentBiasLimit()}}}};
  if (paths.returns) proof["requires"].push_back("return_to");
  if (leaf.requires_supervisor) {
    proof["supervisor_sites"] = paths.supervisor_sites;
    proof["requires"].push_back("supervisor_with_resume");
  }
  if (paths.vector_access_sites) proof["vector_access_sites"] = paths.vector_access_sites;
  DescribeAccessSites(proof, paths);
  DescribeAccessRequirements(proof, paths);
}

// Partition function ranges by the machine entry actually exported. A
// strict source may also have a body adapter. A conditional profile can
// supply a leaf even when the selected profile already has an entry.
struct LoadedEntryCounts {
  std::size_t bodies = 0, prefixes = 0, leaves = 0, profile_only = 0, missing = 0;

  void Observe(LoadedEntry entry) {
    switch (entry) {
      case LoadedEntry::kBody: ++bodies; break;
      case LoadedEntry::kPrefix: ++prefixes; break;
      case LoadedEntry::kLeaf: ++leaves; break;
      case LoadedEntry::kProfileOnly: ++profile_only; break;
      case LoadedEntry::kNone: ++missing; break;
    }
  }

  Json Describe() const {
    return {{"loaded_dispatch", bodies}, {"loaded_prefixes", prefixes}, {"loaded_leaves", leaves},
            {"profile_only", profile_only}, {"none", missing}};
  }
};

// Keep the three physical entry tables separate. A prefix cannot replace
// a body, and a strict ABI definition alone cannot serve as a state leaf.
class LoadedDispatch {
 public:
  enum class Scope { kBody, kPrefix, kLeaf, kStateLeaf, kHandoff, kCallHandoff, kProfileExtent };
  struct Entry {
    std::uint64_t maximum_bias;
    unsigned alignment;
    std::string path;
    bool ordinary = false;
    std::optional<std::uint64_t> destination{};
    std::optional<std::uint64_t> after_span{};
    bool tail = false;
  };
  explicit LoadedDispatch(Scope scope) : scope_(scope) {}

  const Entry* Find(std::uint64_t address) const {
    const auto it = entries_.find(address);
    return it == entries_.end() ? nullptr : &it->second;
  }

  // Extent handoffs use the original prefix entry. Direct transfers use
  // the instruction PC and may go backwards. Both bindings use power-of-two alignment.
  bool IncludeHandoff(std::uint64_t from, const Entry& source, std::uint64_t to, const Entry& target,
                      const artifact::OpenImageBinding* span = nullptr, bool tail = false) {
    if (scope_ == Scope::kCallHandoff ? span != nullptr :
        (scope_ != Scope::kHandoff && scope_ != Scope::kProfileExtent) || from >= to || tail)
      return false;
    if (source.destination || target.destination) return false;
    auto limit = std::min(source.maximum_bias, target.maximum_bias);
    auto alignment = std::max(source.alignment, target.alignment);
    std::optional<std::uint64_t> after;
    if (span) {
      if (!span->Valid() || span->entry != to || span->model != artifact::OpenImageBinding::Model::kRebased)
        return false;
      limit = std::min(limit, span->ExtentBiasLimit());
      alignment = std::max(alignment, span->stride);
      after = span->entry + span->bytes;
    }
    if (!entries_.try_emplace(from, limit, alignment, target.path, target.ordinary, to, after, tail).second)
      return false;
    ordinary_ |= target.ordinary;
    spans_ += after.has_value();
    return true;
  }

  bool Include(const artifact::RecoveryEvidence::OpenRelation& relation,
               const artifact::OpenImageBinding& binding, const std::string& path) {
    const bool body = relation.modular || relation.state_leaf;
    const bool prefix = relation.HasPrefix();
    const bool matches = scope_ == Scope::kStateLeaf ? relation.state_leaf :
                         scope_ == (prefix ? Scope::kPrefix : Scope::kBody);
    if (!matches || body == prefix ||
        !relation.maximum_bias || !binding.Valid() ||
        binding.model != artifact::OpenImageBinding::Model::kRebased) return false;
    if (!entries_.try_emplace(binding.entry, *relation.maximum_bias, binding.stride, path, relation.ordinary).second)
      return false;
    ordinary_ |= relation.ordinary;
    leaves_ += relation.state_leaf;
    return true;
  }

  bool IncludeLeaf(const artifact::OpenTailLeaf& leaf, const std::string& path) {
    if (scope_ != Scope::kLeaf || !leaf.binding || !leaf.binding->Valid() ||
        leaf.binding->model != artifact::OpenImageBinding::Model::kRebased ||
        !leaf.paths.CoversLoadedLeaf()) return false;
    const auto& binding = *leaf.binding;
    return entries_.try_emplace(binding.entry, binding.ExtentBiasLimit(),
                                binding.stride, path).second;
  }

  bool Publish(const MachineOutput& output, Json& manifest,
               const std::string& profile = {}, std::size_t ordinal = 0) const {
    if (entries_.empty()) return true;
    const bool prefix = scope_ == Scope::kPrefix;
    const bool state_leaf = scope_ == Scope::kStateLeaf;
    const bool call = scope_ == Scope::kCallHandoff;
    const bool extent = scope_ == Scope::kProfileExtent;
    if ((state_leaf && !profile.empty()) || (extent && profile.empty())) return false;
    const bool leaf = state_leaf || scope_ == Scope::kLeaf;
    const bool handoff = call || extent || scope_ == Scope::kHandoff;
    const auto profile_type = call ? "LoadedProfileCallHandoffs" : extent ? "LoadedProfileExtentHandoffs" :
                              handoff ? "LoadedProfileHandoffs" : prefix ? "LoadedProfilePrefixes" :
                              leaf ? "LoadedProfileLeaves" : "LoadedProfileBodies";
    const std::string type = !profile.empty() ? profile_type + std::to_string(ordinal) :
                             call ? "LoadedCallHandoffs" : handoff ? "LoadedExtentHandoffs" :
                             state_leaf ? "LoadedStateLeaves" :
                             leaf ? "LoadedLeaves" : prefix ? "LoadedPrefixes" : "LoadedInstance";
    const auto method = call ? "try_call_handoff" : handoff ? "try_handoff" :
                        leaf ? "try_leaf" : prefix ? "try_prefix" : "try_entry";
    std::ostringstream source;
    source << "// One immutable loaded image. The host selects the instance before entry.\n";
    if (prefix) source << "// Prefix only. Stop before local unwinding. A hit does not prove a return.\n";
    if (call) source << "// Pass the actual request PC, destination and tail status. A hit need not return.\n";
    else if (handoff) source << "// After handoff only. Pass the original prefix entry and the actual destination.\n";
    source << "template<class Host>\nstruct " << type << R"cpp( : Host {
  using Host::Host;
  const u64 instance_bias_ = Host::image_load_bias();
  u64 image_load_bias() const { return instance_bias_; }
  [[nodiscard]] bool )cpp" << method << "(RegisterState& s, const u64 pc"
        << (handoff ? ", const u64 destination" : "") << (call ? ", bool tail" : "") << ") {\n";
    const bool guarded = !handoff && profile.empty();
    if (guarded) source << "  return " << method << R"cpp(_if(s, pc, [] { return true; });
}
template<class Enter>
[[nodiscard]] bool )cpp" << method << R"cpp(_if(RegisterState& s, const u64 pc, Enter enter) {
)cpp";
    source << R"cpp(  const u64 bias = instance_bias_;
  if (pc < bias) return false;
  auto& context = *this;
)cpp";
    if (!profile.empty())
      source << "  if (!context.supports_target_profile(" << Json(profile).dump() << ")) return false;\n";
    if (ordinary_)
      source << "  static_assert(requires { context.call_with_resume(s, pc, pc); });\n";
    source << "  struct Entry {\n    u64 address, limit, alignment" << (handoff ? ", destination" : "")
           << (spans_ ? ", after_span" : "") << ";\n" << (call ? "    bool tail;\n" : "");
    source << R"cpp(    void (*invoke)(RegisterState&, )cpp" << type << R"cpp(&);
  };
  static constexpr Entry entries[] = {
)cpp";
    std::map<std::uint64_t, const std::string*> destinations;
    for (const auto& [address, entry] : entries_) {
      source << "    {" << address << "ull, " << entry.maximum_bias << "ull, " << entry.alignment << "u, ";
      if (handoff) source << *entry.destination << "ull, ";
      if (call) {
        // One definition per physical prefix even when many callers share it.
        destinations.try_emplace(*entry.destination, &entry.path);
        source << (entry.tail ? "true" : "false") << ", transfer_" << *entry.destination << "},\n";
        continue;
      }
      if (spans_) source << entry.after_span.value_or(*entry.destination) << "ull, ";
      source << "[](RegisterState& s, " << type << "& env) -> void {\n#include \"" << entry.path
             << "\"\n    }},\n";
    }
    source << entry_lookup_search;
    if (guarded) source << "      if (!enter()) return false;\n";
    if (handoff)
      source << "      if (destination < bias || destination - bias != entry.destination) return false;\n";
    if (call) source << R"cpp(      if (tail != entry.tail ||
          !Host::confirm_call_handoff(static_cast<const RegisterState&>(s), pc, destination, tail)) return false;
)cpp";
    else if (handoff) source << R"cpp(      if (!Host::confirm_extent_handoff(static_cast<const RegisterState&>(s), pc, destination)) return false;
)cpp";
    if (spans_) source << R"cpp(      if (entry.after_span != entry.destination) {
        const auto& state = static_cast<const RegisterState&>(s);
        const u64 next = bias + entry.after_span;
        if constexpr (requires { context.confirm_inert_span(state, destination, next); }) {
          if (!context.confirm_inert_span(state, destination, next)) return false;
        } else return false;
      }
)cpp";
    source << entry_lookup_invoke;
    if (call) source << "private:\n";
    for (const auto& [destination, path] : destinations)
      source << "  static void transfer_" << destination << "(RegisterState& s, " << type
             << "& env) {\n#include \"" << *path << "\"\n  }\n";
    source << "};\n";
    const auto profile_file = call ? "loaded-profile-call-handoffs-" : extent ? "loaded-profile-extent-handoffs-" :
                              handoff ? "loaded-profile-handoffs-" : prefix ? "loaded-profile-prefixes-" :
                              leaf ? "loaded-profile-leaves-" : "loaded-profile-bodies-";
    const std::string file = !profile.empty() ? profile_file + std::to_string(ordinal) + ".inc" :
                             call ? "loaded-call-handoffs.inc" : handoff ? "loaded-extent-handoffs.inc" :
                             state_leaf ? "loaded-state-leaves.inc" :
                             leaf ? "loaded-leaves.inc" : prefix ? "loaded-prefixes.inc" : "loaded-dispatch.inc";
    if (!output.Store(file, std::move(source).str())) return false;
    const auto profile_table = call ? "loaded_profile_call_handoffs" : extent ? "loaded_profile_extent_handoffs" :
                               handoff ? "loaded_profile_handoffs" : prefix ? "loaded_profile_prefixes" :
                               leaf ? "loaded_profile_leaves" : "loaded_profile_bodies";
    auto& table = !profile.empty() ? manifest[profile_table][profile] :
                  manifest[call ? "loaded_call_handoffs" : handoff ? "loaded_extent_handoffs" :
                           state_leaf ? "loaded_state_leaves" :
                           leaf ? "loaded_leaves" : prefix ? "loaded_prefixes" : "loaded_dispatch"];
    table = {{"path", output.Path(file)}, {"entries", entries_.size()},
        {"type", type}, {"method", method}, {"scope", "one_loaded_image"},
        {"global_dispatch", false}, {"binding_verified", false},
        {"miss", "unchanged_state"}, {"requires_explicit_resume", ordinary_}};
    if (leaf) {
      table["hit"] = "one_verified_leaf_state";
      if (state_leaf) table["abi_verified"] = false;
    } else if (call) {
      table["destinations"] = destinations.size();
      table["hit"] = "one_confirmed_prefix";
      table["automatic"] = false;
      table["handlers_verified"] = false;
      table["requires"] = {"actual_request_pc", "actual_destination", "tail_status", "confirm_call_handoff",
                           "same_loaded_instance", "unchanged_state_on_decline", "stop_before_local_unwind"};
    } else if (handoff) {
      table["hit"] = "one_confirmed_destination";
      table["automatic"] = false;
      table["requires"] = {"original_prefix_entry", "actual_destination", "confirm_extent_handoff",
                           "same_loaded_instance", "unchanged_state_on_decline"};
      if (spans_) {
        table["inert_spans"] = spans_;
        table["span_confirmation"] = "confirm_inert_span";
      }
    } else if (prefix) {
      table["hit"] = "until_first_abrupt_completion_or_handoff";
      table["handlers_verified"] = false;
    } else {
      table["open_adapters"] = entries_.size() - leaves_;
      table["state_leaves"] = leaves_;
      table["hit"] = leaves_ ? "one_machine_body" : "one_open_adapter";
    }
    if (!profile.empty()) {
      table["target_profile"] = profile;
      table["requires"].push_back("supports_target_profile");
    }
    return true;
  }

 private:
  const Scope scope_;
  std::map<std::uint64_t, Entry> entries_;
  std::size_t leaves_ = 0;
  std::size_t spans_ = 0;
  bool ordinary_ = false;
};

// Only the actual runtime destination can select an entry. The host owns
// the transfer itself, including any runtime branch checks. A rejected
// handoff has not executed the branch and can use the original callback.
bool PublishLoadedRelays(const std::filesystem::path& directory, Json& manifest) {
  const bool strict = manifest.contains("loaded_leaves");
  const bool state = manifest.contains("loaded_state_leaves");
  const bool procedures = manifest.contains("procedure_prefixes");
  const bool bodies = manifest.contains("loaded_dispatch") && manifest.at("loaded_dispatch").at("open_adapters") != 0;
  if (!strict && !state && !bodies) return true;
  std::ostringstream source;
  source << R"cpp(#pragma once
template<class Host>
struct LoadedRelayContext : Host {
  using Host::Host;
  const u64 relay_bias_ = Host::image_load_bias();
  u64 image_load_bias() const { return relay_bias_; }

  // Return capture belongs to this invocation, including on reentry.
  struct Frame {
    LoadedRelayContext& owner;
    bool returned = false;
    u64 address = 0;
    explicit Frame(LoadedRelayContext& host) : owner(host) {}
    u64 image_load_bias() const { return owner.relay_bias_; }
    void return_to(RegisterState&, u64 target) { returned = true; address = target; }
    // An open body may call itself. Hand subsequent transfers to the
    // underlying host instead of recursively entering the same relay.
    decltype(auto) call_with_resume(RegisterState& s, u64 pc, u64 target) {
      return owner.call_with_resume(s, pc, target);
    }
    void tail(RegisterState& s, u64 pc, u64 target) { owner.tail(s, pc, target); }
    decltype(auto) supervisor_with_resume(RegisterState& s, u64 pc, unsigned immediate) {
      return owner.supervisor_with_resume(s, pc, immediate);
    }
    void redirect(RegisterState& s, u64 pc, u64 destination) { owner.redirect(s, pc, destination); }
    void check_vector_access(const RegisterState& s, u64 pc) {
      if constexpr (requires { owner.check_vector_access(s, pc); }) owner.check_vector_access(s, pc);
    }
)cpp";
  for (const auto* hook : {"memory_site", "system_site", "wait_site", "scalable_vector_site", "scalable_count_site"})
    source << "    void observe_" << hook << "(u64 pc, unsigned value) {\n"
           << "      if constexpr (requires { owner.observe_" << hook << "(pc, value); }) owner.observe_"
           << hook << "(pc, value);\n    }\n";
  source << R"cpp(  };
};
template<class Host, template<class> class Table, bool Body = false>
struct LoadedRelayImpl : LoadedRelayContext<Host> {
  using LoadedRelayContext<Host>::LoadedRelayContext;
  using Frame = typename LoadedRelayContext<Host>::Frame;
  bool follow(Table<Frame>& frame, RegisterState& s, u64 pc, u64 target, bool tail) {
    if constexpr (Body)
      return frame.try_entry_if(s, target, [&] { return Host::enter_loaded_body(s, pc, target, tail); });
    else
      return frame.try_leaf_if(s, target, [&] { return Host::enter_loaded_leaf(s, pc, target, tail); });
  }
  auto call_with_resume(RegisterState& s, u64 pc, u64 target) {
    Table<Frame> frame{*this};
    if (!follow(frame, s, pc, target, false)) return Host::call_with_resume(s, pc, target);
    using Reply = decltype(Host::call_with_resume(s, pc, target));
    if (!frame.returned) return Reply{false, 0};
    if constexpr (Body) return Host::resume_loaded_body(s, pc, frame.address);
    else return Host::resume_loaded_leaf(s, pc, frame.address);
  }
  void tail(RegisterState& s, u64 pc, u64 target) {
    Table<Frame> frame{*this};
    if (!follow(frame, s, pc, target, true)) return Host::tail(s, pc, target);
    if (frame.returned) Host::return_to(s, frame.address);
  }
};
template<class Host, template<class> class Table, bool Body = false, class Context = LoadedRelayContext<Host>>
struct ProcedureHostImpl : Context {
  using Context::Context;
  using Frame = typename LoadedRelayContext<Host>::Frame;
  bool follow(Table<Frame>& frame, RegisterState& s, u64 pc, u64 entry,
              u64 branch, u64 target, bool tail) {
    if constexpr (Body)
      return frame.try_entry_if(s, target, [&] {
        return Host::enter_procedure_body(s, pc, entry, branch, target, tail);
      });
    else
      return frame.try_leaf_if(s, target, [&] {
        return Host::enter_procedure_leaf(s, pc, entry, branch, target, tail);
      });
  }
  auto procedure_call_with_resume(RegisterState& s, u64 pc, u64 entry, u64 branch, u64 target) {
    Table<Frame> frame{*this};
    if (!follow(frame, s, pc, entry, branch, target, false))
      return Host::procedure_call_with_resume(s, pc, entry, branch, target);
    using Reply = decltype(Host::procedure_call_with_resume(s, pc, entry, branch, target));
    if (!frame.returned) return Reply{false, 0};
    if constexpr (Body) return Host::resume_procedure_body(s, pc, frame.address);
    else return Host::resume_procedure_leaf(s, pc, frame.address);
  }
  void procedure_tail(RegisterState& s, u64 pc, u64 entry, u64 branch, u64 target) {
    Table<Frame> frame{*this};
    if (!follow(frame, s, pc, entry, branch, target, true))
      return Host::procedure_tail(s, pc, entry, branch, target);
    if (frame.returned) Host::return_to(s, frame.address);
  }
};
)cpp";
  if (!Write(directory / "loaded-relay-support.inc", std::move(source).str())) return false;
  source.str({});
  if (bodies) {
    constexpr auto file = "loaded-body-relay.inc";
    if (!Write(directory / file, R"cpp(#include "loaded-relay-support.inc"
#include "loaded-dispatch.inc"
template<class Host>
using LoadedBodyRelay = LoadedRelayImpl<Host, LoadedInstance, true>;

// Only a terminal tail can schedule the next entry. Ordinary calls keep
// their own continuation and still delegate to the original host.
template<class Frame>
struct LoadedTailFrame : Frame {
  using Frame::Frame;
  struct Transfer {
    u64 pc, target;
    bool procedure = false;
    u64 entry = 0, branch = 0;
  } next{};
  bool pending = false;
  void tail(RegisterState&, u64 pc, u64 target) {
    next = {pc, target};
    pending = true;
  }
};

template<class Frame, bool Procedures, template<class> class Lookup = LoadedInstance>
struct LoadedTailTable : Lookup<Frame> {
  using Base = Lookup<Frame>;
  using Base::Base;
  template<class Enter>
  bool try_entry_if(RegisterState& s, u64 target, Enter enter) {
    if (!Base::try_entry_if(s, target, enter)) return false;
    while (this->pending) {
      // Capture the old request before the next body can replace it.
      const auto step = this->next;
      this->pending = false;
      auto& host = this->owner;
      if constexpr (Procedures) {
        if (step.procedure) {
          if (!Base::try_entry_if(s, step.target, [&] {
                return host.enter_procedure_body(s, step.pc, step.entry, step.branch, step.target, true);
              }))
            host.procedure_tail(s, step.pc, step.entry, step.branch, step.target);
          continue;
        }
      }
      if (!Base::try_entry_if(s, step.target, [&] {
            return host.enter_loaded_body(s, step.pc, step.target, true);
          }))
        host.tail(s, step.pc, step.target);
    }
    // A later miss has already transferred control to the host. Never
    // replay the original request or resume it without a captured return.
    return true;
  }
};
template<class Frame>
using LoadedBodySteps = LoadedTailTable<LoadedTailFrame<Frame>, false>;
template<class Host>
using LoadedBodyChain = LoadedRelayImpl<Host, LoadedBodySteps, true>;
)cpp")) return false;
    auto& relay = manifest["loaded_body_relay"];
    relay = {{"path", file}, {"type", "LoadedBodyRelay"}, {"scope", "one_loaded_image"},
             {"lookup", "loaded_dispatch"}, {"nested_requests", "host"}, {"abi_verified", false},
             {"global_dispatch", false}, {"binding_verified", false}, {"target", "runtime_call_destination"},
             {"miss", "original_call_or_tail_callback"},
             {"requires", {"enter_loaded_body", "resume_loaded_body", "same_loaded_instance",
                           "unchanged_state_on_decline", "explicit_resume_after_return"}}};
    relay["tail_chain"] = {{"type", "LoadedBodyChain"}, {"ordinary_requests", "host"},
                           {"tail_requests", "confirm_each_entry"}, {"recursive_dispatch", false}};
    if (procedures) {
      constexpr auto stub = "procedure-body-relay.inc";
      if (!Write(directory / stub, R"cpp(#include "procedure-prefixes.inc"
#include "loaded-body-relay.inc"
template<class Host>
using ProcedureBodyRelay = ProcedureRelay<ProcedureHostImpl<Host, LoadedInstance, true>>;

template<class Frame>
struct ProcedureTailCapture : LoadedTailFrame<Frame> {
  using LoadedTailFrame<Frame>::LoadedTailFrame;
  void observe_procedure_request(const RegisterState& s, u64 pc, u64 entry, bool tail) {
    if constexpr (requires { this->owner.observe_procedure_request(s, pc, entry, tail); })
      this->owner.observe_procedure_request(s, pc, entry, tail);
  }
  void procedure_tail(RegisterState&, u64 pc, u64 entry, u64 branch, u64 target) {
    this->next = {pc, target, true, entry, branch};
    this->pending = true;
  }
};
template<class Frame>
struct ProcedureTailFrame : ProcedureRelay<ProcedureTailCapture<Frame>> {
  using ProcedureRelay<ProcedureTailCapture<Frame>>::ProcedureRelay;
  // Only tails consult the procedure prefix table after the first entry.
  using Frame::call_with_resume;
};
template<class Frame>
using ProcedureBodySteps = LoadedTailTable<ProcedureTailFrame<Frame>, true>;
template<class Host>
using ProcedureBodyChain = ProcedureRelay<ProcedureHostImpl<Host, ProcedureBodySteps, true>>;
)cpp")) return false;
      auto& procedure = manifest["procedure_body_relay"];
      procedure = relay;
      procedure["path"] = stub;
      procedure["type"] = "ProcedureBodyRelay";
      procedure["tail_chain"]["type"] = "ProcedureBodyChain";
      procedure["tail_chain"]["requires"] = {"enter_loaded_body", "enter_procedure_body",
                                              "fresh_procedure_slot_read", "host_owns_unmatched_tail"};
      procedure["target"] = "runtime_branch_destination";
      procedure["miss"] = "original_procedure_callback";
      procedure["requires"] = {"enter_procedure_body", "resume_procedure_body", "same_loaded_instance",
                               "unchanged_state_on_decline", "explicit_resume_after_return"};
    }
    if (strict) {
      // Keep the larger register-state contract opt-in. Both tables share
      // one frame, so a return from either table completes the same request.
      source << (procedures ? "#include \"procedure-body-relay.inc\"\n" : "#include \"loaded-body-relay.inc\"\n")
             << R"cpp(#include "loaded-leaves.inc"
template<class Frame>
struct LoadedMixedEntries : LoadedInstance<LoadedLeaves<Frame>> {
  using Base = LoadedInstance<LoadedLeaves<Frame>>;
  using Base::Base;
  template<class Enter>
  bool try_entry_if(RegisterState& s, u64 target, Enter enter) {
    bool matched = false;
    if (Base::try_entry_if(s, target, [&] { matched = true; return enter(); })) return true;
    return !matched && this->try_leaf_if(s, target, enter);
  }
};
template<class Frame>
using LoadedMixedSteps = LoadedTailTable<LoadedTailFrame<Frame>, false, LoadedMixedEntries>;
template<class Host>
using LoadedMixedChain = LoadedRelayImpl<Host, LoadedMixedSteps, true>;
)cpp";
      constexpr auto mixed = "loaded-mixed-chain.inc";
      auto& chain = manifest["loaded_mixed_chain"];
      chain = relay;
      chain.erase("tail_chain");
      chain["path"] = mixed;
      chain["type"] = "LoadedMixedChain";
      chain["lookup"] = {"loaded_dispatch", "loaded_leaves"};
      chain["tail_requests"] = "confirm_each_entry";
      chain["recursive_dispatch"] = false;
      if (procedures) {
        source << R"cpp(template<class Frame>
using ProcedureMixedSteps = LoadedTailTable<ProcedureTailFrame<Frame>, true, LoadedMixedEntries>;
template<class Host>
using ProcedureMixedChain = ProcedureRelay<ProcedureHostImpl<Host, ProcedureMixedSteps, true,
    LoadedRelayImpl<Host, ProcedureMixedSteps, true>>>;
)cpp";
        chain["procedure_type"] = "ProcedureMixedChain";
        chain["procedure_hooks"] = {"enter_procedure_body", "resume_procedure_body"};
        chain["procedure_miss"] = "original_procedure_callback";
      }
      if (!Write(directory / mixed, source.str())) return false;
      source.str({});
    }
  }
  source << "#include \"loaded-relay-support.inc\"\n";
  // Each selection includes the shared implementation exactly once. Closed and
  // open leaves are disjoint, so a decline cannot confirm the same entry twice.
  if (strict) {
    source << R"cpp(#include "loaded-leaves.inc"
template<class Host>
using LoadedLeafRelay = LoadedRelayImpl<Host, LoadedLeaves>;
)cpp";
    constexpr auto relay = "loaded-leaf-relay.inc";
    if (!Write(directory / relay, source.str())) return false;
    source.str({});
    manifest["loaded_leaf_relay"] = {
        {"path", relay}, {"type", "LoadedLeafRelay"}, {"scope", "one_loaded_image"},
        {"global_dispatch", false}, {"binding_verified", false}, {"target", "runtime_call_destination"},
        {"lookup", "loaded_leaves"}, {"miss", "original_call_or_tail_callback"},
        {"requires", {"enter_loaded_leaf", "resume_loaded_leaf", "same_loaded_instance",
                      "unchanged_state_on_decline", "explicit_resume_after_return"}}};
    if (procedures) {
      constexpr auto file = "procedure-leaf-relay.inc";
      constexpr auto procedure = R"cpp(#include "procedure-prefixes.inc"
#include "loaded-leaf-relay.inc"
template<class Host>
using ProcedureLeafHost = ProcedureHostImpl<Host, LoadedLeaves>;
template<class Host>
using ProcedureLeafRelay = ProcedureRelay<ProcedureLeafHost<Host>>;
)cpp";
      if (!Write(directory / file, procedure)) return false;
      manifest["procedure_leaf_relay"] = {
          {"path", file}, {"type", "ProcedureLeafRelay"}, {"scope", "one_loaded_image"},
          {"global_dispatch", false}, {"binding_verified", false}, {"target", "runtime_branch_destination"},
          {"lookup", "loaded_leaves"}, {"miss", "original_procedure_callback"},
          {"requires", {"enter_procedure_leaf", "resume_procedure_leaf", "same_loaded_instance",
                        "unchanged_state_on_decline", "explicit_resume_after_return"}}};
    }
  }
  if (!state) return true;
  if (strict)
    source << (procedures ? "#include \"procedure-leaf-relay.inc\"\n" : "#include \"loaded-leaf-relay.inc\"\n");
  else if (procedures)
    source << "#include \"procedure-prefixes.inc\"\n";
  source << "#include \"loaded-state-leaves.inc\"\n"
         << "template<class Host>\nusing LoadedStateLeafRelay = LoadedRelayImpl<"
         << (strict ? "LoadedLeafRelay<Host>" : "Host") << ", LoadedStateLeaves>;\n";
  if (procedures)
    source << "template<class Host>\nusing ProcedureStateLeafRelay = ProcedureRelay<ProcedureHostImpl<"
           << (strict ? "ProcedureLeafHost<Host>" : "Host") << ", LoadedStateLeaves>>;\n";
  constexpr auto file = "loaded-state-leaf-relay.inc";
  if (!Write(directory / file, std::move(source).str())) return false;
  auto& relay = manifest["loaded_state_leaf_relay"];
  relay = {{"path", file}, {"type", "LoadedStateLeafRelay"}, {"scope", "one_loaded_image"},
           {"abi_verified", false}, {"binding_verified", false}, {"global_dispatch", false},
           {"lookup", "loaded_state_leaves"}, {"includes_strict_leaves", strict},
           {"requires", {"enter_loaded_leaf", "resume_loaded_leaf", "same_loaded_instance",
                         "unchanged_state_on_decline", "explicit_resume_after_return"}}};
  if (procedures) {
    relay["procedure_type"] = "ProcedureStateLeafRelay";
    relay["procedure_hooks"] = {"enter_procedure_leaf", "resume_procedure_leaf"};
  }
  return true;
}

struct MachineStateFile {
  const char* suffix;
  const char* key;
};

MachineStateFile StateFile(const artifact::RecoveryEvidence::OpenRelation& open) {
  if (open.instruction_prefix) return {".instruction-prefix.inc", "instruction_prefix"};
  if (open.state_prefix) return {".state-prefix.inc", "state_prefix"};
  if (open.state_leaf) return {".state-leaf.inc", "state_leaf"};
  if (open.range_prefix) return {".range-prefix.inc", "range_prefix"};
  if (open.jump_prefix) return {".jump-prefix.inc", "jump_prefix"};
  return {".unwind-prefix.inc", "unwind_prefix"};
}

void DescribeInstructionExits(Json& prefix, const artifact::OpenPathEvidence& paths) {
  if (paths.instruction_exits) prefix["requires"].push_back("stop_before_instruction");
  if (paths.taken_exits) {
    prefix["requires"].push_back("taken_edge");
    prefix["taken_exits"] = paths.taken_exits;
  }
  prefix["instruction_exits"] = paths.instruction_exits;
  prefix["executable_sites"] = paths.matched - paths.instruction_exits - paths.register_exits;
}

const char* WriteMachineState(const MachineOutput& output, const std::string& path,
                              const artifact::Backend& backend, const artifact::Address& start,
                              const artifact::RecoveryEvidence& facts,
                              const artifact::RecoveryEvidence::OpenRelation& open,
                              LoadedDispatch& table, Json& prefix) {
  const char* header = open.state_leaf
      ? "// void leaf(RegisterState& s, Environment& env), shared state.\n"
        "// Return transfers the current target to env.return_to. No ABI preservation assumed.\n"
      : "// Normal prefix only. Stop on throw or fault before local unwinding.\n"
        "// void prefix(RegisterState& s, Environment& env), shared state.\n"
        "// Explicit destinations required. Redirect hands off and exits.\n";
  if (!output.Store(path, header + facts.open_body))
    return open.state_leaf ? "write_state_leaf" : "write_unwind_prefix";
  const auto& paths = facts.verification.open_paths;
  prefix = {{"path", output.Path(path)}, {"scope", open.state_leaf ? "leaf_machine_state" :
                                                         "until_first_abrupt_completion_or_handoff"},
            {"requires", {"equal_entry_state", "faithful_local_primitives",
                          "same_dynamic_replies_and_effects",
                          open.state_leaf ? "no_local_handlers" : "stop_before_local_unwind"}},
            {"steps", paths.matched}, {"requests", paths.requests}, {"tails", paths.tails},
            {"ordered_memory_steps", paths.ordered_fault_steps},
            {"handlers_verified", false}, {"global_dispatch", false},
            {"address_model", open.maximum_bias ? "rebased" : "fixed"}};
  if (paths.vector_access_sites) prefix["vector_access_sites"] = paths.vector_access_sites;
  DescribeAccessSites(prefix, paths);
  DescribeAccessRequirements(prefix, paths);
  if (paths.explicit_returns) {
    prefix["return_sites"] = paths.returns;
    prefix["explicit_return_sites"] = paths.explicit_returns;
    prefix["requires"].push_back("return_to");
  }
  if (paths.no_local_exit) prefix["continuation"] = "no_local_exit";
  if (open.state_leaf) {
    prefix["return_sites"] = paths.returns;
    prefix["nonempty_store_prefixes"] = paths.store_prefixes;
    prefix["requires"].push_back("return_to");
    prefix["requires"].push_back("same_ordered_memory_replies");
    prefix["requires"].push_back("synchronous_fault_before_step_commit");
    prefix["requires"].push_back("nonmutating_observer");
  }
  if (open.jump_prefix) {
    prefix["requires"].push_back("stop_before_register_jump");
    prefix["register_exits"] = paths.register_exits;
  }
  if (open.instruction_prefix) DescribeInstructionExits(prefix, paths);
  if (open.jump_prefix || open.instruction_prefix)
    DescribeBoundaries(prefix, backend, start, facts.reading_stops, facts.reading_jumps);
  if (open.range_prefix) {
    prefix["resume_offset"] = paths.range_bytes;
    prefix["requires"].push_back(paths.fallthrough_exit ? "fallthrough" : "redirect_on_extent_end");
  }
  if (open.ordinary) prefix["requires"].push_back("call_with_resume");
  if (paths.supervisor_sites) {
    prefix["requires"].push_back("supervisor_with_resume");
    prefix["supervisor_sites"] = paths.supervisor_sites;
    if (paths.terminal_supervisor) prefix["terminal_supervisor"] = true;
  }
  if (open.maximum_bias) {
    const auto& binding = *facts.verification.open_binding;
    if (!table.Include(open, binding, path)) return "invalid_loaded_entry";
    prefix["binding"] = {{"linked_entry", binding.entry}, {"extent_bytes", binding.bytes},
                         {"bias_alignment", binding.stride}, {"maximum_bias", *open.maximum_bias}};
    prefix["requires"].push_back("same_loaded_instance_and_valid_bias");
  }
  return nullptr;
}

const char* WriteOpenAdapter(const MachineOutput& output, const std::string& path,
                             const artifact::RecoveryEvidence& facts,
                             const artifact::RecoveryEvidence::OpenRelation& open,
                             LoadedDispatch& loaded_dispatch, Json& row) {
  const auto& summary = facts.summary;
  const bool rebased = facts.verification.open_image_relative;
  const auto image_contract = rebased ? "same_image_and_valid_load_bias" : "fixed_image";
  if (!output.Store(path,
             "// Body for void adapter(RegisterState& s, Environment& env).\n"
             "// call resumes only at PC+4 on true. All state is shared by reference.\n"
             "// Optional call_with_resume(s, pc, target) returns {bool resumed, u64 destination}.\n"
             "// A different destination invokes env.redirect(s, pc, destination) and exits this adapter.\n"
             "// tail and return_to are terminal. No ABI or normal return assumed.\n"
             "// env.check_vector_access(const state, pc) returns void or throws before use. Absent means always enabled.\n"
             "// s.synchronous_trap_at(pc, word) must propagate a terminal trap without returning.\n"
             "// BTI requires s.branch_target_identification_at(pc, option) on every visit or propagates a fault.\n"
             "// Optional env.observe_memory_site(pc, count) observes memory requests without changing state.\n" +
             facts.open_body)) return "write_open_body";
  row["open_adapter"] = {{"path", output.Path(path)}, {"state", "shared_machine_state"},
                         {"resume", "normal_pc_plus_4"}, {"address_model", rebased ? "rebased" : "fixed"}};
  if (rebased) {
    row["open_adapter"]["binding"] = "env.image_load_bias_once_at_entry";
    row["open_adapter"]["requires"] = {"matching_loaded_image", "stable_executable_bytes",
                                       "valid_aligned_mapping", "nonmutating_bias_query"};
  }
  const bool has_ordinary_call = open.ordinary;
  if (has_ordinary_call)
    row["open_adapter"]["resume_protocol"] = {
        {"call", "assumed_link_on_true"}, {"call_with_resume", "check_destination_each_visit"},
        {"mismatch", "redirect_and_exit"}};
  const auto& prefix = facts.verification.open_entry;
  const auto& paths = facts.verification.open_paths;
  if (paths.supervisor_sites)
    row["open_adapter"]["supervisor_protocol"] = {
        {"method", "supervisor_with_resume"}, {"sites", paths.supervisor_sites},
        {"link", "unchanged_by_request"}, {"mismatch", "redirect_and_exit"},
        {"global_dispatch", false}};
  const bool related = open.normal;
  row["semantic_verification"]["call_boundary"] = {
      {"normal_paths", {{"reachable_steps", paths.reachable}, {"matched_steps", paths.matched},
                        {"requests", paths.requests},
                        {"tail_requests", paths.tails}, {"return_sites", paths.returns},
                        {"memory_steps", paths.memory_steps},
                        {"requires", "equal_entry_and_matching_normal_completions"}}},
      {"entry_prefix", {{"bytes", prefix.words * 4}, {"requests", prefix.requests},
                        {"terminal", prefix.terminal},
                        {"requires", "equal_entry_and_matching_normal_completions"}}},
      {"sites", summary.calls.size()}, {"site_coverage", "one_per_static_transfer"},
      {"request_relation", facts.verification.open_requests_verified
                               ? "verified_transfer_from_equal_state" : "unverified"},
      {"control_relation", facts.verification.open_control_verified
                               ? "verified_normal_edges" : "unverified"},
      {"environment", "same_dynamic_events_and_completions"},
      {"resume_proof", open.resume != artifact::OpenResumeProof::kUnverified
          ? (has_ordinary_call ? "explicit_destination" : "tail_only") : "unverified"},
      {"completion_relation", related
          ? "conditional_shared_state_no_local_handlers" : "unverified"},
      {"equivalence", "unverified"}};
  if (related) {
    auto& boundary = row["semantic_verification"]["call_boundary"];
    boundary["local_exits"] = {{"ordered_fault_steps", paths.ordered_fault_steps},
                               {"vector_access_sites", paths.vector_access_sites},
                               {"nonempty_store_prefixes", paths.store_prefixes},
                               {"unresolved_instructions", paths.unresolved_local_exits}};
    DescribeAccessSites(boundary["local_exits"], paths);
    if (open.terminal_faults) {
      // Conditional on the same dynamic environment and ordered
      // memory primitives. No successful-access premise here.
      const auto trace = [&](const char* kind, const char* resume) {
        Json relation = {
          {"scope", "open_adapter_only"}, {"kind", kind},
          {"requires", {"equal_entry_state", image_contract, "faithful_local_primitives",
                        "same_dynamic_replies_and_effects", resume,
                        "same_ordered_memory_replies", "synchronous_fault_before_step_commit",
                        "nonmutating_observer", "no_local_handlers"}},
          {"observes", {"ordered_requests", "shared_state", "return_target", "tail_transfer",
                        "propagated_completion", "fault_pc_and_ordinal", "completed_store_prefix"}}};
        DescribeAccessRequirements(relation, paths);
        if (paths.supervisor_sites) {
          relation["requires"].push_back("explicit_supervisor_destination_on_each_resume");
          relation["requires"].push_back("faithful_supervisor_redirect_handoff");
          relation["observes"].push_back("supervisor_pc_immediate_and_shared_state");
          relation["observes"].push_back("supervisor_redirect_destination");
        }
        if (paths.vector_access_sites)
          relation["observes"].push_back("vector_denial_before_effects");
        if (paths.floating_sites)
          relation["observes"].push_back("fpsr_and_fp_trap_before_destination_or_flags");
        if (paths.landing_checks)
          relation["observes"].push_back("landing_pc_option_and_denial_before_successor");
        if (paths.wait_sites)
          relation["observes"].push_back("wait_pc_word_and_completion_before_successor");
        if (paths.scalable_count_sites)
          relation["observes"].push_back("scalable_count_pc_word_and_access_before_destination");
        if (paths.scalable_vector_sites)
          relation["observes"].push_back("scalable_vector_pc_word_and_access_before_effects");
        if (paths.system_register_sites)
          relation["observes"].push_back("system_register_pc_selector_rt_and_fault_before_commit");
        if (paths.system_instruction_sites)
          relation["observes"].push_back("system_instruction_pc_selector_rt_and_effects_before_successor");
        if (paths.atomic_updates)
          relation["observes"].push_back("atomic_address_action_input_and_old_value_before_register_commit");
        if (paths.monitor_steps)
          relation["observes"].push_back("monitor_effects_and_conditional_store_status");
        if (paths.prefetch_sites)
          relation["observes"].push_back("ordered_prefetch_address_hint_and_range_metadata");
        if (paths.pointer_operations)
          relation["observes"].push_back("pointer_pc_word_inputs_and_completion_before_commit");
        if (paths.link_operations)
          relation["observes"].push_back("link_pc_word_lr_sp_and_completion_before_commit");
        if (paths.terminal_traps)
          relation["observes"].push_back("trap_pc_word_and_shared_state");
        return relation;
      };
      boundary["terminal_fault_relation"] =
          trace("conditional_trace_with_terminal_faults", "normal_resume_at_link");
      if (open.resume == artifact::OpenResumeProof::kExplicitDestination) {
        // This is a property of the destination-aware request
        // program. It cannot be used as a callee effect summary.
        boundary["reply_relation"] = {
            {"scope", "call_with_resume_only"},
            {"sites", paths.requests - paths.tails},
            {"normal", "read_status_and_destination_once"},
            {"elsewhere", "redirect_once_and_exit"},
            {"host_stop", "read_status_only_and_exit"},
            {"throw_fault_or_no_return", "no_reply_read"}};
        // Same local obligations, but an explicit reply determines
        // whether the trace resumes or ends at the handoff.
        auto& prefix_relation = boundary["redirect_prefix_relation"];
        prefix_relation = trace("conditional_trace_to_redirect", "explicit_destination_on_each_resume");
        prefix_relation["requires"].push_back("faithful_redirect_handoff");
        prefix_relation["observes"].push_back("redirect_pc_destination_and_shared_state");
        prefix_relation["ends_before"] = "execution_at_redirect_destination";
      }
      if (open.modular) {
        // Refer to the existing primitive obligations instead of
        // duplicating their potentially large per-function lists.
        boundary["modular_relation"] = {
            {"kind", "conditional_open_trace_equivalence"},
            {"scope", open.maximum_bias ? "loaded_instance_adapter_until_handoff"
                                        : "fixed_image_adapter_until_handoff"},
            {"environment", "shared_history_dependent_transition_relation"},
            {"coupling", "fresh_choice_per_equal_request_and_state"},
            {"coverage", "all_finite_prefixes"},
            {"steps", paths.matched}, {"requests", paths.requests},
            {"premises_and_observations", open.ordinary ? "redirect_prefix_relation"
                                                        : "terminal_fault_relation"}};
        if (paths.supervisor_sites) {
          boundary["modular_relation"]["supervisor_sites"] = paths.supervisor_sites;
          boundary["modular_relation"]["global_dispatch"] = false;
        }
        if (open.maximum_bias) {
          const auto& binding = *facts.verification.open_binding;
          if (!loaded_dispatch.Include(open, binding, path)) return "invalid_loaded_entry";
          boundary["modular_relation"]["binding"] = {
              {"linked_entry", binding.entry}, {"extent_bytes", binding.bytes},
              {"bias_alignment", binding.stride}, {"maximum_bias", *open.maximum_bias},
              {"requires", {"open_adapter.binding", "open_adapter.requires",
                            "same_loaded_instance_until_handoff",
                            "entry_pc_equals_linked_entry_plus_bias"}},
              {"global_dispatch", false}};
        }
      }
    }
    if (open.ordered_memory) {
      row["semantic_verification"]["call_boundary"]["local_fault_relation"] = {
          {"scope", "open_adapter_only"}, {"kind", "conditional_memory_prefix"},
          {"fault_points", paths.memory_steps},
          {"requires", {"equal_pre_access_state", "same_ordered_memory_primitive",
                        "same_fault_ordinal_and_effects", "terminal_fault_no_local_handler"}},
          {"observes", {"instruction_pc", "access_ordinal", "completed_store_prefix",
                        "no_load_commit", "no_base_update"}}};
      DescribeMemoryRequirements(boundary["local_fault_relation"], paths);
      if (paths.monitor_steps)
        boundary["local_fault_relation"]["observes"].push_back("no_faulting_status_commit");
    }
    auto& normal = boundary["adapter_relation"];
    normal = {
        {"scope", "open_adapter_only"}, {"kind", "conditional_trace_equivalence"},
        {"requires", {"equal_entry_state", image_contract, "faithful_local_primitives",
                      "successful_local_memory", "same_dynamic_replies_and_effects",
                      "normal_resume_at_link", "no_local_handlers"}},
        {"observes", {"ordered_requests", "shared_state", "return_target",
                      "tail_transfer", "propagated_completion"}}};
    DescribeAccessRequirements(normal, paths);
    if (paths.unresolved_local_exits)
      normal["requires"].push_back("no_unresolved_local_exit_taken");
  }
  return nullptr;
}

void DescribeInertSpan(Json& edge, const artifact::OpenImageBinding& span) {
  edge["inert_span"] = {{"linked_start", span.entry}, {"linked_successor", span.entry + span.bytes},
                        {"instructions", span.bytes / span.stride}, {"stride", span.stride},
                        {"requires", {"confirm_inert_span", "unchanged_executable_bytes",
                                      "normal_sequential_fetch_and_completion", "no_intervening_events"}}};
  edge["requires"].push_back("confirm_inert_span");
}

// Group by profile to pay for discovery and the new call index once per
// configuration. Discovery may reorder ranges, so join on physical entries.
class ProfileEntries {
 public:
  // One independently replayed machine projection per original function.
  // Copy only its dispatch metadata. The replay tables die before the
  // selected image publishes its range ends.
  struct Destination {
    std::size_t function;
    std::string profile;
    const char* table;
    LoadedDispatch::Entry entry;
  };

  bool Record(std::uint64_t address, std::size_t index, const std::string& profile,
              const char* table, const LoadedDispatch& dispatch) {
    const auto* entry = dispatch.Find(address);
    return entry && destinations_.try_emplace(address, index, profile, table, *entry).second;
  }

  const Destination* Find(const artifact::Backend& backend, std::uint64_t address) const {
    const auto found = destinations_.find(address);
    if (found == destinations_.end()) return nullptr;
    const auto location = backend.LocateCode({address});
    if (!location || location->offset || location->function != found->second.function) return nullptr;
    return &found->second;
  }

  void Observe(const artifact::Backend& primary, const artifact::Failure& failure,
               const artifact::RecoveryEvidence::OpenRelation& open,
               const artifact::RecoveryEvidence::ConditionalBody& view,
               const artifact::Function& function, std::size_t index) {
    if (!view.suggested_profile || view.profile_machine_leaf) return;
    const auto* address = std::get_if<artifact::VirtualAddress>(&function.start);
    if (!address) return;
    if (!open.instruction_prefix || !open.maximum_bias) {
      // A disabled first instruction leaves no executable prefix. Establish
      // ownership here and require a fresh binding from the exact decoder.
      if (!failure.feature_disabled || failure.offset != 0) return;
      const auto root = primary.LocateCode(*address);
      if (!root || root->offset || root->function != index) return;
    }
    candidates_[*view.suggested_profile].emplace(address->value, index);
  }

  const char* Publish(const artifact::FrontendFactory& factory, artifact::Bytes bytes,
                      const artifact::Backend& primary, const std::filesystem::path& directory,
                      Json& entries, Json& manifest, std::span<LoadedEntry> loaded) {
    const auto original = primary.Functions();
    std::size_t ordinal = 0;
    for (const auto& [profile, candidates] : candidates_) {
      LoadedDispatch table(LoadedDispatch::Scope::kBody);
      LoadedDispatch prefixes(LoadedDispatch::Scope::kPrefix);
      LoadedDispatch handoffs(LoadedDispatch::Scope::kHandoff);
      std::vector<std::pair<std::size_t, artifact::OpenImageBinding>> ends;
      const char* error = nullptr;
      // A failed optional profile parse leaves the selected prefix intact.
      factory.Visit(bytes, [&](const artifact::Backend& exact) {
        const auto description = exact.Describe();
        if (description.profile_origin != "explicit" || description.profile != profile) return 0;
        const auto functions = exact.Functions();
        for (std::size_t i = 0; i < functions.size(); ++i) {
          const auto& function = functions[i];
          const auto* address = std::get_if<artifact::VirtualAddress>(&function.start);
          if (!address) continue;
          const auto it = candidates.find(address->value);
          if (it == candidates.end()) continue;
          const auto index = it->second;
          if (!std::ranges::equal(function.code, original[index].code)) continue;
          artifact::RecoveryEvidence facts;
          exact.Recover(i, nullptr, &facts);
          const auto open = facts.VisitCalls([](const auto&) {});
          if (!open.maximum_bias || facts.open_body.empty()) continue;
          const auto& binding = *facts.verification.open_binding;
          if (binding.entry != address->value || binding.bytes != function.code.size()) continue;
          const auto id = "function_" + std::to_string(index);
          auto& proof = entries.at(index)["semantic_verification"];
          if (open.HasPrefix()) {
            // Locations in the manifest refer to the primary numbering.
            auto& result = proof["profile_prefix"];
            error = WriteMachineState(directory, id + ".profile-prefix.inc", primary, function.start,
                                      facts, open, prefixes, result);
            if (error) return 1;
            result["target_profile"] = profile;
            result["requires"].push_back("supports_target_profile");
            if (open.range_prefix) ends.emplace_back(index, binding);
          } else if (open.modular || open.state_leaf) {
            auto& result = proof["profile_body"];
            // Replay may establish a machine return without ABI preservation.
            // Keep this body in the profile's dispatch, outside callable leaves.
            if (open.state_leaf)
              error = WriteMachineState(directory, id + ".profile-state-leaf.inc", primary, function.start,
                                        facts, open, table, result["state_leaf"]);
            else
              error = WriteOpenAdapter(directory, id + ".profile-open.inc", facts, open, table, result);
            if (error) return 1;
            result["target_profile"] = profile;
            result["global_dispatch"] = false;
            result[open.state_leaf ? "state_leaf" : "open_adapter"]["requires"].push_back("supports_target_profile");
          } else continue;
          if (!Record(binding.entry, index, profile,
                      open.HasPrefix() ? "loaded_profile_prefixes" : "loaded_profile_bodies",
                      open.HasPrefix() ? prefixes : table)) {
            error = "invalid_profile_destination";
            return 1;
          }
          if (loaded[index] == LoadedEntry::kNone) loaded[index] = LoadedEntry::kProfileOnly;
        }
        std::vector<artifact::VirtualAddress> gaps;
        for (const auto& [index, binding] : ends) {
          const artifact::VirtualAddress resume{binding.entry + binding.bytes};
          if (!exact.LocateCode(resume)) gaps.push_back(resume);
        }
        std::ranges::sort(gaps, {}, &artifact::VirtualAddress::value);
        std::map<std::uint64_t, artifact::OpenImageBinding> spans;
        if (!gaps.empty())
          exact.RecoverCalledPrefixes(gaps, {}, [&](const auto& span) { spans.emplace(span.entry, span); });
        for (const auto& [index, binding] : ends) {
          const auto resume = binding.entry + binding.bytes;
          const auto it = spans.find(resume);
          const auto* span = it == spans.end() ? nullptr : &it->second;
          const auto to = span ? span->entry + span->bytes : resume;
          const auto* source = prefixes.Find(binding.entry);
          const auto* target = table.Find(to);
          if (!target) target = prefixes.Find(to);
          auto& prefix = entries.at(index)["semantic_verification"]["profile_prefix"];
          Json edge;
          // One destination per disjoint extent. Validate it with the same
          // table contract, but never register it as an independent root.
          std::optional<LoadedDispatch> destination;
          if (!target) {
            const auto location = exact.LocateCode({to});
            if (!location || location->offset) continue;
            const auto& function = functions[location->function];
            const auto file = "function_" + std::to_string(index) + ".profile-end.inc";
            artifact::RecoveryEvidence facts;
            const auto recovered = exact.Recover(location->function, nullptr, &facts);
            const auto open = facts.VisitCalls([](const auto&) {});
            if (open.maximum_bias && facts.verification.open_binding->entry == to &&
                facts.verification.open_binding->bytes == function.code.size()) {
              if (open.modular) {
                error = WriteOpenAdapter(directory, file, facts, open,
                                         destination.emplace(LoadedDispatch::Scope::kBody), edge);
              } else if (open.HasPrefix() || open.state_leaf) {
                const auto scope = open.state_leaf ? LoadedDispatch::Scope::kBody : LoadedDispatch::Scope::kPrefix;
                auto& dispatch = destination.emplace(scope);
                error = WriteMachineState(directory, file, primary, function.start, facts, open, dispatch,
                                          edge[open.state_leaf ? "state_leaf" : "prefix"]);
              }
            } else if (std::holds_alternative<artifact::Source>(recovered) && facts.summary.calls.empty()) {
              auto leaf = exact.RecoverOpenLeaf(location->function, artifact::OpenImageBinding::Model::kRebased);
              if (!leaf || !leaf->binding || leaf->binding->entry != to ||
                  !destination.emplace(LoadedDispatch::Scope::kLeaf).IncludeLeaf(*leaf, file)) continue;
              if (!Write(directory / file, leaf->body)) error = "write_profile_destination";
              DescribeLoadedLeaf(edge["leaf"], *leaf, file);
            }
            if (error) return 1;
            if (destination) target = destination->Find(to);
          }
          if (!target) continue;
          if (!source || !handoffs.IncludeHandoff(binding.entry, *source, resume, *target, span)) {
            error = "invalid_profile_handoff";
            return 1;
          }
          edge["linked_destination"] = resume;
          edge["path"] = target->path;
          edge["automatic"] = false;
          edge["binding_verified"] = false;
          edge["target_profile"] = profile;
          const auto* combined = handoffs.Find(binding.entry);
          edge["maximum_bias"] = combined->maximum_bias;
          edge["bias_alignment"] = combined->alignment;
          edge["requires"] = {"supports_target_profile", "confirm_extent_handoff",
                              "same_loaded_instance_and_valid_bias", "exact_runtime_pc"};
          if (span) DescribeInertSpan(edge, *span);
          prefix["extent_handoff"] = std::move(edge);
        }
        return 0;
      }, profile);
      if (error) return error;
      if (!table.Publish(directory, manifest, profile, ordinal)) return "write_profile_bodies";
      if (!prefixes.Publish(directory, manifest, profile, ordinal)) return "write_profile_prefixes";
      if (!handoffs.Publish(directory, manifest, profile, ordinal)) return "write_profile_handoffs";
      ++ordinal;
    }
    return nullptr;
  }

 private:
  std::map<std::string, std::map<std::uint64_t, std::size_t>> candidates_;
  std::map<std::uint64_t, Destination> destinations_;
};

// One fixed image per export. A hit executes a single adapter, never a
// recursive chain. The environment owns any subsequent transfer.
class OpenDispatch {
 public:
  void Include(const artifact::RecoveryEvidence::OpenRelation& relation, const artifact::Function& function,
               const std::string& path, std::size_t sites) {
    ++adapters_;
    sites_ += sites;
    if (relation.modular) {
      ++modules_;
      modular_sites_ += sites;
    }
    const auto* address = std::get_if<artifact::VirtualAddress>(&function.start);
    if (!address || !composition_.Include(relation, sites)) return;
    if (composition_.Entries() == 1)
      body_ = "// Body for bool dispatch(RegisterState& s, Environment& env, u64 destination).\n"
              "// True means one adapter ran. False leaves state untouched.\n"
              "switch (destination) {\n";
    // Separate function scopes isolate labels and terminal returns.
    body_ += "case " + std::to_string(address->value) + "ull:\n"
             "  [&]() -> void {\n#include \"" + path + "\"\n  }();\n  return true;\n";
  }
  const artifact::RedirectComposition& Composition() const { return composition_; }
  void DescribeCoverage(Json& manifest) const {
    if (adapters_)
      manifest["open_verification"] = {{"scope", "emitted_open_adapters"},
          {"adapters", adapters_}, {"static_sites", sites_},
          {"conditional_modules", modules_}, {"conditional_sites", modular_sites_}};
  }
  std::string Finish() && {
    body_ += "default: return false;\n}\n";
    return std::move(body_);
  }
 private:
  std::string body_;
  artifact::RedirectComposition composition_;
  std::size_t adapters_ = 0, sites_ = 0, modules_ = 0, modular_sites_ = 0;
};

// One dispatcher per fixed image. The relay borrows the same machine and
// environment on every visit and owns only the pending redirect.
constexpr auto open_chain_begin = R"cpp(// Include at namespace scope with u64 and RegisterState defined, once per image.
// Host.redirect observes a transfer without scheduling it or changing state.
// Terminal targets are captured before the host may mutate the machine.
enum class OpenChainEnd { Miss, Stopped, Returned, Tail };
struct OpenChainResult {
  bool missed;
  u64 destination;
  OpenChainEnd completion;
  u64 terminal_target;
};
struct IgnoreOpenReturn {
  void operator()(const RegisterState&, u64) const {}
};
template<class Machine, class Host, bool FollowTails, class Observer>
struct OpenChainRelay {
  Host& host;
  const Observer& observe_return;
  u64 next = 0;
  bool pending = false;
  OpenChainEnd completion = OpenChainEnd::Stopped;
  decltype(auto) call_with_resume(Machine& state, const u64 pc, const u64 target) {
    return host.call_with_resume(state, pc, target);
  }
  decltype(auto) supervisor_with_resume(Machine& state, const u64 pc, const unsigned immediate) {
    return host.supervisor_with_resume(state, pc, immediate);
  }
  void redirect(Machine& state, const u64 pc, const u64 address) {
    host.redirect(state, pc, address);
    next = address;
    pending = true;
  }
  void tail(Machine& state, const u64 pc, const u64 target) {
    if constexpr (FollowTails) {
      // Observe the outgoing edge exactly once, including on a miss.
      // The host must not run the target or manufacture a reply here.
      host.observe_tail_transfer(static_cast<const Machine&>(state), pc, target);
      next = target;
      completion = OpenChainEnd::Tail;
      pending = true;
    } else {
      host.tail(state, pc, target);
      next = target;
      completion = OpenChainEnd::Tail;
    }
  }
  void return_to(Machine& state, const u64 target) {
    observe_return(state, target);
    host.return_to(state, target);
    next = target;
    completion = OpenChainEnd::Returned;
  }
  void check_vector_access(const Machine& state, u64 pc) {
    if constexpr (requires { host.check_vector_access(state, pc); })
      host.check_vector_access(state, pc);
  }
  void observe_memory_site(u64 pc, unsigned count) {
    if constexpr (requires { host.observe_memory_site(pc, count); })
      host.observe_memory_site(pc, count);
  }
};
template<bool FollowTails, class Host, class Observer = IgnoreOpenReturn>
OpenChainResult run_open_chain(RegisterState& s, Host& host, u64 entry, const Observer& observer = {}) {
  OpenChainRelay<RegisterState, Host, FollowTails, Observer> env{host, observer};
  const auto dispatch_one = [&](u64 destination) -> bool {
    if constexpr (FollowTails) {
      if (env.completion == OpenChainEnd::Tail) {
        env.completion = OpenChainEnd::Stopped;
        switch (destination) {
)cpp";
constexpr auto open_chain_end = R"cpp(          default: break;
        }
      }
    }
#include "open_dispatch.inc"
  };
  for (;;) {
    env.pending = false;
    if (!dispatch_one(entry)) return {true, entry, OpenChainEnd::Miss, 0};
    if (!env.pending)
      return {false, 0, env.completion, env.completion == OpenChainEnd::Stopped ? 0 : env.next};
    entry = env.next;
  }
}
template<class Host>
OpenChainResult open_chain(RegisterState& s, Host& host, u64 entry) {
  return run_open_chain<false>(s, host, entry);
}
// Requires observer-only tail notifications and the same fixed image.
// An unmatched tail destination is handed back before target execution.
template<class Host>
OpenChainResult open_tail_chain(RegisterState& s, Host& host, u64 entry) {
  return run_open_chain<true>(s, host, entry);
}
)cpp";

constexpr auto open_resume_trace = R"cpp(
// Counts dynamic ordinary requests, including repeated visits to one PC.
// Only a verified sequential reply contributes to resumed and mismatches.
struct OpenResumeObservations {
  u64 requests = 0, resumed = 0, mismatches = 0;
  u64 first_request = 0, first_pc = 0, first_target = 0;
  OpenResumeChanges first_changes, all_changes;

  void record(u64 request, u64 pc, u64 target, OpenResumeChanges changed) {
    ++resumed;
    if (!changed.any()) return;
    all_changes.include(changed);
    if (++mismatches == 1) {
      first_changes = changed;
      first_request = request;
      first_pc = pc;
      first_target = target;
    }
  }
};
template<class Machine>
auto observe_open_resume(OpenResumeObservations* trace, const Machine& s, u64 pc, u64 target) {
  const auto request = trace ? ++trace->requests : 0;
  return [trace, request, pc, target, compare = capture_open_resume(s)](const Machine& after) {
    if (trace) trace->record(request, pc, target, compare(after));
  };
}
)cpp";

constexpr auto loaded_return_check = R"cpp(
struct Observation {
  bool hit = false, returned = false, matches_entry = false;
  u64 target = 0;
  OpenResumeObservations resumes;
};

// Use LoadedInstance<ObservedHost<Host>>. Frames belong to synchronous
// invocations, including when a host callback re-enters this image.
template<class Host>
struct ObservedHost : Host {
  using Host::Host;
  struct Frame {
    ObservedHost& host;
    Frame* outer;
    const RegisterState& state;
    Observation result;
    decltype(observe_open_return(state, result.matches_entry)) compare;
    Frame(ObservedHost& env, const RegisterState& s)
        : host(env), outer(env.observe_return.active), state(s), compare(observe_open_return(s, result.matches_entry)) {
      host.observe_return.active = this;
    }
    Frame(const Frame&) = delete;
    ~Frame() { host.observe_return.active = outer; }
  };
  struct Recorder {
    Frame* active = nullptr;
    Recorder() = default;
    Recorder(const Recorder&) = delete;
    auto before_resume(const RegisterState& s, u64 pc, u64 target) const {
      auto* trace = active && &active->state == &s ? &active->result.resumes : nullptr;
      return observe_open_resume(trace, s, pc, target);
    }
  } observe_return;
  void return_to(RegisterState& s, u64 target) {
    auto* active = observe_return.active;
    if (active && &active->state == &s) {
      active->result.returned = true;
      active->result.target = target;
      active->compare(s, target);
    }
    Host::return_to(s, target);
  }
};
template<class Image>
[[nodiscard]] Observation observe_entry(Image& image, RegisterState& s, u64 pc) {
  typename Image::Frame frame(image, s);
  frame.result.hit = image.try_entry(s, pc);
  return frame.result;
}
} // namespace loaded_observation
)cpp";

constexpr auto open_return_check = R"cpp(
template<class Return>
struct OpenCallObserver {
  const Return& returned;
  OpenResumeObservations& trace;

  template<class Machine>
  void operator()(const Machine& s, u64 target) const { returned(s, target); }

  template<class Machine>
  auto before_resume(const Machine& s, u64 pc, u64 target) const {
    return observe_open_resume(&trace, s, pc, target);
  }
};

// Pass the same RegisterState object used by the dispatch. A match describes
// the state before return_to, not any subsequent mutation by the host.
struct ObservedOpenChain {
  OpenChainResult chain;
  bool matches_entry;
};
template<bool FollowTails, class Machine, class Host>
[[nodiscard]] ObservedOpenChain observe_open_chain(Machine& s, Host& host, u64 entry) {
  bool matched = false;
  const auto returned = observe_open_return(s, matched);
  const auto result = run_open_chain<FollowTails>(s, host, entry, returned);
  return {result, result.completion == OpenChainEnd::Returned && matched};
}
template<bool FollowTails, class Machine, class Host>
[[nodiscard]] ObservedOpenChain observe_open_chain(Machine& s, Host& host, u64 entry,
                                                  OpenResumeObservations& trace) {
  trace = {};
  bool matched = false;
  const auto returned = observe_open_return(s, matched);
  const OpenCallObserver observer{returned, trace};
  const auto result = run_open_chain<FollowTails>(s, host, entry, observer);
  return {result, result.completion == OpenChainEnd::Returned && matched};
}
)cpp";

// Keep only the two static labels while aggregating the CLI report. The
// corresponding JSON objects are needed for one function at a time.
// One refusal names one site. Follow only that site, never all outgoing
// calls. This explains a diagnostic, not the complete call graph or an ABI
// proof. Reasons are static keys and survive streaming destruction of rows.
struct CallBlocker {
  enum class State : std::uint8_t { kNew, kVisiting, kResolved };
  std::string_view reason;
  std::size_t next = SIZE_MAX;
  std::size_t endpoint = SIZE_MAX;
  std::optional<artifact::UnboundCallSite> site;
  State state = State::kNew;

  void Observe(const artifact::Failure& failure, const artifact::CallSummary& summary) {
    reason = failure.reason;
    if (reason != "unproven_callee") {
      site = artifact::DescribeUnboundCall(failure, summary);
      return;
    }
    for (const auto& call : summary.calls) {
      if (call.offset != failure.offset) continue;
      if (!call.function || call.preemptible || call.requires_preservation || next != SIZE_MAX) {
        next = SIZE_MAX;
        return;
      }
      next = *call.function;
    }
  }
};

void ResolveBlockers(std::span<CallBlocker> blockers) {
  using State = CallBlocker::State;
  std::vector<std::size_t> path;
  for (std::size_t i = 0; i < blockers.size(); ++i) {
    if (blockers[i].state != State::kNew || blockers[i].next == SIZE_MAX) continue;
    auto id = i;
    while (blockers[id].state == State::kNew && blockers[id].next < blockers.size()) {
      path.push_back(id);
      blockers[id].state = State::kVisiting;
      id = blockers[id].next;
    }
    const auto& end = blockers[id];
    const auto endpoint = end.state == State::kNew ? id : end.endpoint;
    for (auto step : path) {
      blockers[step].endpoint = endpoint;
      blockers[step].state = State::kResolved;
    }
    path.clear();
  }
}

Json DescribeCallSite(const artifact::UnboundCallSite& site) {
  return Json{{"call_index", site.call_index}, {"binding", site.binding}};
}

void DescribeBlocker(Json& entry, std::span<const CallBlocker> blockers, std::size_t id) {
  const auto& edge = blockers[id];
  if (edge.site) entry["call_blocker"] = DescribeCallSite(*edge.site);
  if (edge.next >= blockers.size()) return;
  auto& out = entry["callee_dependency"];
  out["function"] = edge.next;
  if (edge.endpoint == SIZE_MAX) {
    out["status"] = "dependency_cycle";
    return;
  }
  out["endpoint"] = edge.endpoint;
  const auto reason = blockers[edge.endpoint].reason;
  if (reason.empty()) {
    out["status"] = "source_without_applicable_contract";
  } else {
    out["status"] = "refused";
    out["reason"] = reason;
    if (const auto& site = blockers[edge.endpoint].site) out["endpoint_call"] = DescribeCallSite(*site);
  }
}

struct RecoveryLabels {
  const char* level;
  const char* representation;
};

// The public schema repeats the transfer fields. Materialize that second
// copy only for the row being written, after callback groups have settled.
// Never allow a reading annotation to replace an analysis fact.
bool MaterializeReadingCalls(Json& entry) {
  if (!entry.contains("reading") || !entry.contains("call_summary")) return true;
  auto& calls = entry.at("reading").at("calls");
  const auto& transfers = entry.at("call_summary").at("calls");
  if (calls.size() != transfers.size()) return false;
  for (std::size_t i = 0; i < calls.size(); ++i) {
    auto& notes = calls.at(i);
    const auto& transfer = transfers.at(i);
    if (notes.is_null()) {
      notes = transfer;
      continue;
    }
    for (const auto& [key, value] : transfer.items())
      if (!notes.emplace(key, value).second) return false;
  }
  return true;
}

// All cross-function consumers have finished. Consume rows in index order
// and discard each tree before serializing its successor. Dump still owns
// all escaping, number formatting and invalid UTF-8 replacement.
bool WriteManifest(const std::filesystem::path& path, Json manifest,
                   std::span<const RecoveryLabels> labels,
                   std::span<const CallBlocker> blockers) {
  std::ofstream out(path, std::ios::binary);
  if (!out || manifest.at("entries").size() != labels.size()) return false;
  out.put('{');
  for (auto it = manifest.begin(); it != manifest.end(); ++it) {
    if (it != manifest.begin()) out.put(',');
    out << Dump(it.key()) << ':';
    if (it.key() != "entries") {
      out << Dump(it.value());
      continue;
    }
    out.put('[');
    std::size_t index = 0;
    for (auto& entry : it.value()) {
      if (index) out.put(',');
      DescribeBlocker(entry, blockers, index);
      const auto& label = labels[index++];
      entry["recovery_level"] = label.level;
      entry["source_recovery"] = {{"representation", label.representation},
                                  {"readability", "unassessed"}};
      auto& verification = entry.at("semantic_verification");
      verification["checked_return"] = entry.contains("checked_return");
      verification["guarded_dispatch"] = entry.contains("guarded_dispatch");
      verification["recompilation"] = "unassessed";
      if (!MaterializeReadingCalls(entry)) return false;
      out << Dump(entry);
      if (!out) return false;
      entry = nullptr;
    }
    out.put(']');
  }
  out << "}\n";
  out.close();
  return !out.fail();
}

// One immutable backend per export. Share both successful prefixes and
// refusals by the physical stub address, never by a symbol name or slot.
class ProcedurePrefixes {
 public:
  explicit ProcedurePrefixes(const artifact::Backend& backend) : backend_(backend) {}

  const Json& Records() const { return records_; }

  void Describe(const artifact::ReadingCall& call, Json& edge) {
    if (!call.address || call.target_register || call.requires_preservation ||
        (!call.imported && !call.procedure_definition && !call.procedure_resolver)) return;
    const auto slot = call.imported ? call.imported->destination :
        call.procedure_definition ? call.procedure_definition->destination : call.procedure_resolver->destination;
    const auto address = call.address->value;
    auto [it, fresh] = slots_.try_emplace(address);
    const auto name = "procedure_" + std::to_string(address);
    if (fresh) {
      const auto prefix = backend_.RecoverProcedurePrefix(*call.address);
      if (!prefix || prefix->slot.value != slot.value || prefix->maximum_bias.has_value() != call.image_relative)
        return;
      it->second = Entry{slot.value, prefix->maximum_bias, prefix->bias_alignment};
      const auto& paths = prefix->paths;
      auto& proof = records_[name];
      proof = {{"linked_entry", address}, {"extent_bytes", prefix->bytes}, {"slot_va", slot.value},
               {"address_model", call.image_relative ? "rebased" : "fixed"},
               {"steps", paths.matched}, {"ordered_memory_steps", paths.ordered_fault_steps},
               {"jump_offset", prefix->jump.offset}, {"target_register", prefix->jump.target_register},
               {"requires", {"equal_entry_state", "faithful_local_primitives", "same_ordered_memory_replies",
                             "stop_before_register_jump", "synchronous_fault_before_step_commit"}}};
      DescribeAccessSites(proof, paths);
      DescribeAccessRequirements(proof, paths);
      if (prefix->maximum_bias) {
        proof["maximum_bias"] = *prefix->maximum_bias;
        proof["bias_alignment"] = prefix->bias_alignment;
        proof["requires"].push_back("same_loaded_instance_and_page_aligned_bias");
      }
      source_ << "template<class Environment>\nvoid " << name << "(RegisterState& s, Environment& env) {\n"
              << prefix->body << "}\n";
    }
    if (it->second && it->second->slot == slot.value) edge["procedure_prefix"] = name;
  }

  bool Publish(const std::filesystem::path& directory, Json& manifest) {
    if (records_.empty()) return true;
    constexpr auto file = "procedure-prefixes.inc";
    EmitLookup();
    if (!Write(directory / file, std::move(source_).str())) return false;
    auto& module = manifest["procedure_prefixes"];
    module = {{"path", file}, {"global_dispatch", false}, {"binding_verified", false},
              {"scope", "until_first_fault_or_register_jump"}};
    module["dispatch"] = "try_procedure_prefix";
    module["relay"] = {{"type", "ProcedureRelay"}, {"scope", "one_loaded_image"},
                       {"ordinary", "procedure_call_with_resume"}, {"tail", "procedure_tail"},
                       {"miss", "original_host_request"}, {"jump", "before_register_branch"}};
    module["entries"] = std::move(records_);
    return true;
  }

 private:
  const artifact::Backend& backend_;
  struct Entry {
    std::uint64_t slot;
    std::optional<std::uint64_t> maximum_bias;
    unsigned alignment;
  };
  std::map<std::uint64_t, std::optional<Entry>> slots_;

  void EmitLookup() {
    // The image address model is shared. Each proof bounds its own code and slot.
    const bool rebased = std::ranges::any_of(slots_, [](const auto& row) {
      return row.second && row.second->maximum_bias.has_value();
    });
    source_ << R"cpp(
template<class Environment>
[[nodiscard]] bool try_procedure_prefix(RegisterState& s, Environment& env, u64 pc) {
)cpp";
    if (rebased) {
      source_ << R"cpp(  const u64 bias = env.image_load_bias();
  if (pc < bias) return false;
  struct Bound {
    Environment& inner;
    u64 base;
    u64 image_load_bias() const { return base; }
    void observe_memory_site(u64 site, unsigned count) {
      if constexpr (requires { inner.observe_memory_site(site, count); })
        inner.observe_memory_site(site, count);
    }
    void before_jump(RegisterState& state, u64 site, u64 target) {
      inner.before_jump(state, site, target);
    }
  };
  Bound context{env, bias};
)cpp";
    } else {
      source_ << "  constexpr u64 bias = 0;\n  using Bound = Environment;\n  auto& context = env;\n";
    }
    source_ << R"cpp(  struct Entry {
    u64 address, limit, alignment;
    void (*invoke)(RegisterState&, Bound&);
  };
  static constexpr Entry entries[] = {
)cpp";
    for (const auto& [address, entry] : slots_) {
      if (!entry) continue;
      source_ << "    {" << address << "ull, " << entry->maximum_bias.value_or(0) << "ull, "
              << (rebased ? entry->alignment : 1) << "u, &procedure_" << address << "<Bound>},\n";
    }
    source_ << entry_lookup_search << entry_lookup_invoke;
    // Keep all unrelated host hooks (including optional observers) visible
    // to the caller. A handoff belongs to one request, even on reentry.
    source_ << R"cpp(
template<class Host>
struct ProcedureRelay : Host {
  using Host::Host;
)cpp";
    if (rebased) {
      source_ << R"cpp(  const u64 load_bias = Host::image_load_bias();
  u64 image_load_bias() const { return load_bias; }
)cpp";
    }
    source_ << R"cpp(  struct Handoff {
    ProcedureRelay& owner;
    u64 branch = 0, destination = 0;
    u64 image_load_bias() const { return owner.image_load_bias(); }
    void observe_memory_site(u64 pc, unsigned count) {
      if constexpr (requires { owner.observe_memory_site(pc, count); })
        owner.observe_memory_site(pc, count);
    }
    void before_jump(RegisterState&, u64 pc, u64 target) {
      branch = pc;
      destination = target;
    }
  };
  bool enter(RegisterState& s, u64 pc, u64 target, bool tail, Handoff& jump) {
    const RegisterState& state = s;
    if constexpr (requires { this->observe_procedure_request(state, pc, target, tail); })
      this->observe_procedure_request(state, pc, target, tail);
    return try_procedure_prefix(s, jump, target);
  }
  decltype(auto) call_with_resume(RegisterState& s, u64 pc, u64 target) {
    Handoff jump{*this};
    if (!enter(s, pc, target, false, jump)) return Host::call_with_resume(s, pc, target);
    return Host::procedure_call_with_resume(s, pc, target, jump.branch, jump.destination);
  }
  void tail(RegisterState& s, u64 pc, u64 target) {
    Handoff jump{*this};
    if (!enter(s, pc, target, true, jump)) return Host::tail(s, pc, target);
    return Host::procedure_tail(s, pc, target, jump.branch, jump.destination);
  }
};
)cpp";
  }
  Json records_ = Json::object();
  std::ostringstream source_{"// Execute only at the actual stub entry. Stop at env.before_jump.\n",
                             std::ios::out | std::ios::ate};
};

Json DescribeTransfer(const artifact::Address& start, const artifact::ReadingCall& call,
                      const artifact::Description& description, artifact::ProcedureEntries& procedure_entries,
                      ProcedurePrefixes* prefixes = nullptr, ProviderLinks::Site site = {},
                      ImageSite image = {}, const BaseSlotIndex* base_slots = nullptr) {
  const auto describe_definition = [&](const artifact::ProcedureDefinition& definition) {
    auto declaration = DescribeSlotDefinition(definition, procedure_entries, image);
    declaration["evidence"] = "procedure_linkage_table";
    if (description.module && description.module->signed_procedure_slots)
      declaration["signed_slot"] = true;
    return declaration;
  };
  Json edge{{"byte_offset", call.offset}, {"tail", call.tail}};
  // Only describe the first transfer here. A local veneer
  // does not establish the identity of its final implementation.
  const auto binding = artifact::DescribeBinding(call);
  edge["target_source"] = binding.source;
  edge["transfer_owner"] = binding.owner;
  edge["transfer_resolution"] = binding.resolution;
  edge["target_evidence"] = binding.evidence;
  edge["implementation"] = binding.implementation;
  if (binding.conflicting) {
    return edge;
  }
  if (!call.symbol.empty()) {
    edge["entry_symbol"] = call.symbol;
    DescribeSpelling(edge, call.symbol);
  }
  if (image.entries && call.preemptible) {
    if (const auto entry = procedure_entries.FindPreemptible(call)) image.Observe(*entry);
  }
  if (prefixes) prefixes->Describe(call, edge);
  if (call.procedure_definition)
    edge["procedure_definition"] = describe_definition(*call.procedure_definition);
  if (const auto* resolver = call.procedure_resolver)
    edge["procedure_resolver"] = {{"slot_va", resolver->destination.value},
                                  {"resolver_va", resolver->resolver.value}};
  if (call.imported) {
    site.Observe(*call.imported);
    edge["link_symbol"] = {{"table", "dynamic"}, {"index", call.imported->symbol_index},
                           {"slot_va", call.imported->destination.value},
                           {"linkage", binding.linkage}, {"evidence", "procedure_linkage_table"}};
    if (description.module) {
      const auto* declaration = description.module->FindUndefined(call.imported->symbol_index);
      if (declaration) {
        edge["link_symbol"]["weak"] = declaration->weak;
        DescribeSymbolKind(edge["link_symbol"], declaration->kind);
      }
      if (declaration && !declaration->name.empty()) {
        edge["link_symbol"]["name"] = declaration->name;
        DescribeSpelling(edge["link_symbol"], declaration->name);
        DescribeVersion(edge["link_symbol"], *declaration);
      }
      if (description.module->signed_procedure_slots)
        edge["link_symbol"]["signed_slot"] = true;
    }
  }
  if (call.relocation && call.relocation->symbol_table)
    edge["link_symbol"] = {{"table", call.relocation->symbol_table},
                           {"index", call.relocation->symbol_index}};
  if (call.target_register) edge["target_register"] = *call.target_register;
  if (call.target_load) {
    auto& load = edge["target_load"] = DescribeTargetLoad(*call.target_load);
    load["value_known"] = false;
    if (const auto& base = call.target_base_source) {
      using Kind = artifact::ReadingCall::BaseSource::Kind;
      DescribeBaseObservation(edge, *base, "target_base_source", "target_base_calculation");
      if (const auto& root = call.target_root) {
        auto& record = edge["target_root"];
        if (root->response_offset) {
          record["response_register"] = root->reg;
          record["response_offset"] = *root->response_offset;
        } else {
          record["entry_register"] = root->reg;
        }
        for (auto mask = root->slots; mask; mask &= mask - 1)
          record["pre_transfer_registers"].push_back(std::countr_zero(mask));
      }
      for (const auto& pointer : call.retained_base_loads) {
        Json record{{"byte_offset", pointer.offset}};
        DescribeLoadPart(record, pointer.part);
        for (auto mask = pointer.slots; mask; mask &= mask - 1)
          record["pre_transfer_registers"].push_back(std::countr_zero(mask));
        edge["retained_base_loads"].push_back(std::move(record));
      }
      // Keep loader metadata separate from transfer binding.
      if (base_slots && base->kind == Kind::kLoad && !base->computed_index && call.target_register &&
          !call.requires_preservation && !call.address && !call.section_target && !call.function) {
        const auto it = base_slots->find({base->offset, base->part});
        if (it != base_slots->end())
          DescribeSlotCandidate(load, *call.target_load, it->second, base->value, description.module, procedure_entries);
      }
      if (base->kind == Kind::kPcRelative && !base->computed_index && description.module) {
        const artifact::TargetLoad::TableBase address{base->value, base->offset, base->alignment_shift};
        // An exact or conditional address already describes the transfer.
        // Historical slot contents must never override that observation.
        const bool unresolved = call.target_register && !call.address && !call.section_target;
        if (auto slot = DescribeTargetSlot(*description.module, start, *call.target_load, address,
                                           procedure_entries, site, unresolved ? image : ImageSite{})) {
          if (slot->kind != TargetSlot::Kind::kImport)
            load[slot->Key()] = std::move(slot->declaration);
          else
            edge["target_slot_import"] = std::move(slot->declaration);
        }
      }
    }
  }
  if (call.conditional_target_load) {
    auto& load = edge["conditional_target_load"] = DescribeTargetLoad(*call.conditional_target_load);
    if (const auto& base = call.target_base_source) {
      DescribeBaseObservation(load, *base, "base_source", "base_calculation");
    }
    load["requires"] = "preceding_normal_returns_preserve_abi_state";
    load["value_known"] = false;
  }
  if (call.target_input) {
    auto& origin = edge["target_input"];
    origin["entry_register"] = *call.target_input;
    if (call.input_requires_preservation)
      origin["requires"] = "preceding_normal_returns_preserve_abi_state";
  }
  auto& transfer = call.requires_preservation ? edge["conditional_transfer"] : edge;
  if (call.requires_preservation)
    transfer["requires"] = "preceding_normal_returns_preserve_abi_state";
  if (call.address) {
    transfer["target_va"] = call.address->value;
    transfer["address_domain"] = call.image_relative ? "image" : "fixed";
  } else if (call.section_target) {
    transfer["address_domain"] = "section";
    transfer["target_section"] = call.section_target->section;
    transfer["target_offset"] = call.section_target->offset;
  }
  if (call.function) edge["function"] = *call.function;
  return edge;
}

Json ExceptionBoundary() {
  return Json{{"scope", "normal_paths_only"}, {"on_throw_or_fault", "stop"},
              {"handlers", "not_projected"}};
}

// Only expose lists reachable from the projected actions. A shared suffix
// is already complete when another head reaches its first operand.
void IncludeSpecification(std::map<std::size_t, Json>& nodes, const artifact::ExceptionLayout& layout,
                          std::uint64_t head, const artifact::Backend& backend,
                          const artifact::ModuleInfo* module) {
  const auto& entries = layout.specifications;
  auto it = std::ranges::lower_bound(entries, head, {}, &artifact::SpecificationEntry::offset);
  while (it != entries.end() && it->offset == head) {
    auto [where, fresh] = nodes.try_emplace(it->offset);
    if (!fresh) return;
    auto& node = where->second;
    node["offset"] = it->offset;
    if (!it->type) {
      node["end"] = true;
      return;
    }
    const auto& type = *it->type;
    node["type_index"] = type.index;
    node[type.indirect ? "slot_va" : "type_va"] = type.address.value;
    if (type.indirect)
      DescribeLinkedData(node, {type.address.value, 1}, backend, module, DataSlotRole::kExceptionType);
    node["next_offset"] = type.next_offset;
    head = type.next_offset;
    ++it;
  }
}

bool DescribeReadingExceptions(Json& view, const artifact::Function& f,
                               const artifact::RecoveryEvidence& facts, const std::string& id,
                               const MachineOutput& output, const artifact::Backend& backend,
                               artifact::ProcedureEntries& entries, ProcedurePrefixes* prefixes = nullptr,
                               ProviderLinks::ExceptionUses uses = {}, ImageReferences* images = nullptr) {
  const auto description = backend.Describe();
  auto& boundary = view["exception_boundary"];
  boundary = ExceptionBoundary();
  if (const auto layout = artifact::ReadingRoutes::From(f.exceptions.get())) {
    if (const auto* candidate = layout->candidate) {
      boundary["candidate_layout"] = {
          {"verified", false},
          {candidate->indirect ? "personality_slot_va" : "personality_va",
           candidate->personality_address}};
      // The unwind encoding already gives a linked slot, independent of PC
      // page rounding. Metadata is not a call site or a binding proof.
      if (candidate->indirect) {
        if (auto slot = DescribeLinkedSlot(description.module, {candidate->personality_address, 1}, entries, uses))
          boundary["candidate_layout"][slot->Key()] = std::move(slot->declaration);
      }
    } else {
      boundary["verified_layout"] = {{"scope", "table_only"}, {"handlers_verified", false}};
    }
    // Keep the frontend's one-based IDs. Visit only chains reached by a
    // projected call, sharing suffixes across normal and landing paths.
    std::map<std::size_t, Json> actions;
    std::map<std::size_t, Json> specifications;
    std::map<std::uint64_t, const artifact::FrameRow*> frames;
    auto describe = [&](Json& edge, const artifact::ExceptionRoute* route, const artifact::FrameRow* frame) {
      if (frame) frames.try_emplace(frame->begin, frame);
      auto& hint = edge[layout->candidate ? "candidate_exception_route" : "table_exception_route"];
      if (frame) hint["frame_begin"] = frame->begin;
      if (!route) {
        hint["coverage"] = "gap";
        return;
      }
      hint["coverage"] = "covered";
      hint["begin"] = route->begin;
      hint["end"] = route->end;
      if (!route->target) {
        hint["no_local_landing"] = true;
        return;
      }
      hint["landing_offset"] = route->target;
      if (route->action > layout->actions.size()) {
        hint["first_action"] = "unknown";
        return;
      }
      if (!layout->candidate)
        hint["action_scope"] = f.exceptions->RequiresMatching(*route)
            ? "handler_chain" : "cleanup_only";
      if (!route->action) {
        hint["first_action"] = "implicit_cleanup";
        return;
      }
      hint["action_head"] = route->action;
      for (auto index = route->action; index;) {
        auto [it, fresh] = actions.try_emplace(index);
        if (!fresh) break;
        const auto& item = layout->actions[index - 1];
        auto& node = it->second;
        node = DescribeAction(item);
        node["id"] = index;
        if (item.next) node["next"] = item.next;
        if (item.kind == artifact::HandlerKind::kIndirect)
          DescribeLinkedData(node, {item.address, 1}, backend, description.module, DataSlotRole::kExceptionType);
        if (item.kind == artifact::HandlerKind::kSpecification && layout->candidate)
          IncludeSpecification(specifications, *layout->candidate, item.selector, backend, description.module);
        index = item.next;
      }
      const auto& first = layout->actions[route->action - 1];
      hint["first_action"] = ActionName(first.kind);
      if (first.has_specification) hint["exception_specification"] = "unverified";
    };
    SelectionProgram selection;
    layout->VisitWithFrames(facts.summary.calls, [&](auto index, const auto* route, const auto* frame) {
      if (!layout->candidate) selection.Include(facts.summary.calls[index], route, false);
      describe(view.at("calls").at(index), route, frame);
    });
    if (const auto& handlers = facts.candidate_handlers) {
      if (!layout->candidate) boundary["handlers"] = "separate_reading";
      auto& region = boundary[layout->candidate ? "candidate_handlers" : "landing_paths"];
      region = {{"verified", false}, {"executable", false},
                {"entry_offsets", handlers->entries},
                {"instructions", handlers->instructions},
                {"calls", Json::array()}, {"stops", Json::array()}};
      for (const auto& range : handlers->shared_code)
        region["shared_code"].push_back({{"begin", range.begin}, {"end", range.end}});
      for (const auto& stop : handlers->stops) {
        Json item{{"byte_offset", stop.offset}, {"reason", stop.reason}};
        if (stop.taken_displacement) item["taken_displacement"] = *stop.taken_displacement;
        region["stops"].push_back(std::move(item));
      }
      auto& nested = region.at("calls");
      for (const auto& call : handlers->calls)
        nested.push_back(DescribeTransfer(f.start, call, description, entries, prefixes, uses.Landing(call),
                                          {images, nested.size()}));
      layout->VisitWithFrames(handlers->calls, [&](auto index, const auto* route, const auto* frame) {
        if (!layout->candidate) selection.Include(handlers->calls[index], route, true);
        describe(nested.at(index), route, frame);
      });
    }
    for (const auto& [begin, frame] : frames) {
      Json row{{"begin", begin}, {"end", frame->end}, {"state_verified", false},
               {"base_column", frame->base}, {"displacement", frame->displacement}, {"saves", Json::array()}};
      for (const auto& save : frame->saves)
        row["saves"].push_back({{"column", save.column}, {"offset", save.offset}});
      boundary["frame_rows"].push_back(std::move(row));
    }
    for (auto& [index, action] : actions) boundary["actions"].push_back(std::move(action));
    for (auto& [offset, entry] : specifications)
      boundary["specification_entries"].push_back(std::move(entry));
    if (selection.sites && !selection.conflicting) {
      auto program = selection.Render(layout->actions);
      const auto path = id + ".exception-selection.inc";
      if (program.empty() || !output.Store(path, std::move(program))) return false;
      boundary["selection"] = {
          {"path", output.Path(path)}, {"scope", "language_unwind_table_only"},
          {"header", "abcd/artifact/image.h"}, {"sites_by_projection", selection.sites},
          {"offset", "function_relative_call_instruction"}, {"type_addresses", "linked_image"},
          {"address_model", selection.image_relative ? "rebased" : "fixed"},
          {"type_resolver", "abcd::artifact::ExceptionTypeBinding::Resolve"},
          {"requires", {"same_image", "runtime_type_match", "runtime_slot_resolution"}},
          {"unknown_type", "stop_selection"}, {"executes_handler", false}};
    }
  }
  return true;
}

Json EnvironmentBoundary() {
  return Json{{"resume", "next_instruction_only"}, {"state", "unconstrained"},
              {"on_other_completion", "stop"}};
}

// Describe the physical stop in its own image. Dispatch tables and call
// binding belong to the enclosing export, never to a borrowed fragment.
std::optional<BaseSlotObservation> DescribeEntryRead(
    Json& read, std::string& header, const artifact::TargetLoad& base,
    const artifact::Address& start, const artifact::Backend& backend,
    const artifact::ModuleInfo* module) {
  DescribeLoad(read, header, base);
  read["value_known"] = false;
  if (!base.table_base) return {};
  auto observation = DescribeBaseSlot(read, start, base, *base.table_base, backend, module);
  std::ostringstream note;
  WriteBaseSlot(note, read);
  header += note.str();
  return observation;
}

std::string_view TargetOperator(artifact::TargetSources::Binary::Kind kind) {
  using enum artifact::TargetSources::Binary::Kind;
  switch (kind) {
    case kAdd: return "+";
    case kSubtract: return "-";
    case kAnd: return "&";
    case kOr: return "|";
    case kXor: return "^";
    case kMultiply: return "*";
  }
  throw std::logic_error("unknown target operator");
}

std::string_view TargetShift(artifact::Shift shift) {
  using enum artifact::Shift;
  switch (shift) {
    case kLeft: return "shl";
    case kRight: return "lshr";
    case kArithmetic: return "ashr";
    case kRotate: return "rotr";
  }
  throw std::logic_error("unknown target shift");
}

void DescribeEntrySlot(Json& item, std::string& header, const artifact::Address& start,
                       const artifact::TargetLoad& load, const artifact::ModuleInfo* module,
                       artifact::ProcedureEntries& entries, const auto& site) {
  if (!module || !load.table_base) return;
  if (auto slot = DescribeTargetSlot(*module, start, load, *load.table_base, entries, site)) {
    header += ", " + SlotNote(slot->declaration);
    item[slot->Key()] = std::move(slot->declaration);
  }
}

void DescribeTargetLocation(Json& item, std::string& header, const artifact::Address& start,
                            const artifact::TargetLoad::TableBase& expression,
                            artifact::ProcedureEntries& entries) {
  const auto linked = artifact::LoadCoordinate::LinkedTarget(start, expression);
  if (!linked) return;
  const auto location = PhysicalLocation(item, "target_location", artifact::VirtualAddress{linked->address},
                                         entries, linked->bias_alignment);
  if (!location.empty()) header += ", " + location;
}

struct EntryBaseSlots {
  std::span<const artifact::TargetLoad> loads;
  BaseSlotIndex slots;

  const BaseSlotObservation* BaseOf(const artifact::TargetLoad& load) const {
    const auto* prior = artifact::PriorBase(loads, load);
    if (!prior) return nullptr;
    const auto found = slots.find({prior->offset, prior->part});
    return found == slots.end() ? nullptr : &found->second;
  }
};

std::optional<BaseSlotObservation> EntryBaseCandidate(
    Json& read, std::string& header, const BaseSlotObservation& base, artifact::LoadCoordinate address,
    const artifact::Backend& backend, const artifact::ModuleInfo* module) {
  auto result = DescribeBaseCandidate(read, base, address, backend, module);
  const auto& candidate = read.at("base_candidate");
  std::ostringstream note;
  note << ", " << CandidateCondition(candidate);
  WriteBaseSlot(note, candidate);
  header += note.str();
  return result;
}

EntryBaseSlots DescribeEntrySources(Json& view, std::string& header, const artifact::TargetSources& sources,
                          std::span<const artifact::TargetLoad> loads, const artifact::Address& start,
                          const artifact::Backend& backend, const artifact::ModuleInfo* module,
                          std::span<const artifact::EntryStop> stops, artifact::ProcedureEntries& entries,
                          ProviderLinks::Source origin = {}, bool window = false) {
  if (!sources.nodes.empty()) {
    const auto direct = artifact::DirectTargetSources(sources, stops);
    auto& nodes = view["target_sources"] = Json::array();
    header += "// Possible origins at entry stops. No target binding or path feasibility is implied.\n";
    for (const auto& node : sources.nodes) {
      const bool candidate = direct[nodes.size()];
      header += "// source #" + std::to_string(nodes.size()) + " = ";
      std::visit([&](const auto& source) {
        using T = std::decay_t<decltype(source)>;
        if constexpr (std::is_same_v<T, artifact::TargetSources::Read>) {
          nodes.push_back({{"prior_load", source.prior_load}});
          header += "prior load #" + std::to_string(source.prior_load);
          // A choice cannot register an observed call to any individual provider.
          if (candidate && source.prior_load < loads.size()) {
            origin.node = nodes.size() - 1;
            DescribeEntrySlot(nodes.back(), header, start, loads[source.prior_load], module, entries, origin);
          }
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::ScalarRead>) {
          auto read = DescribeTargetLoad(source.operand, source.bits);
          read["result_bits"] = source.result_bits;
          read["sign_extend"] = source.sign;
          read["value_known"] = false;
          header += "u" + std::to_string(source.result_bits) + "(" + (source.sign ? "i" : "u") +
                    std::to_string(source.bits) + " read at +" + std::to_string(source.operand.offset) +
                    " from " + LoadAddressText(read) + ")";
          DescribeLoad(read, header, source.operand);
          nodes.push_back({{"scalar_read", std::move(read)}});
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::Input>) {
          nodes.push_back({{"entry_register", source.reg}});
          header += "entry reg" + std::to_string(source.reg);
        } else if constexpr (std::is_same_v<T, artifact::EntryAddress>) {
          auto address = DescribeEntryAddress(source);
          std::ostringstream note;
          WriteEntryAddress(note, address);
          header += note.str();
          nodes.push_back({{"entry_address", std::move(address)}});
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::Binary>) {
          const auto op = TargetOperator(source.kind);
          Json binary{{"operator", op}, {"bits", source.bits}, {"left", source.left}, {"right", source.right}};
          const auto operand = [&](const char* key, unsigned id, artifact::TargetSources::Binary::Extension ext) {
            auto text = "#" + std::to_string(id);
            if (!ext.width) return text;
            binary[key] = {{"bits", ext.width}, {"signed", ext.sign}};
            return (ext.sign ? "i" : "u") + std::to_string(ext.width) + "(" + text + ")";
          };
          const auto left = operand("left_extension", source.left, source.left_extension);
          auto right = operand("right_extension", source.right, source.right_extension);
          if (source.distance) {
            const auto shift = TargetShift(source.right_shift);
            binary["right_shift"] = {{"kind", shift}, {"distance", source.distance}};
            right = std::string(shift) + std::to_string(source.bits) + "(" + right + ", " +
                    std::to_string(source.distance) + ")";
          }
          nodes.push_back(std::move(binary));
          header += "u" + std::to_string(source.bits) + "(" + left + " " + std::string(op) + " " + right + ")";
        } else if constexpr (std::is_same_v<T, artifact::TargetSources::Merge>) {
          nodes.push_back({{"alternatives", source.inputs}});
          header += "one of";
          for (auto id : source.inputs) header += " #" + std::to_string(id);
        } else {
          auto expression = DescribeAddressExpression(source);
          header += AddressExpressionText(expression);
          nodes.push_back({{"expression", std::move(expression)}});
          if (candidate) DescribeTargetLocation(nodes.back(), header, start, source, entries);
        }
      }, node);
      header += "\n";
    }
  }
  EntryBaseSlots history{loads, {}};
  if (loads.empty()) return history;
  auto& rows = view["prior_loads"] = Json::array();
  for (const auto& load : loads) {
    auto read = DescribeTargetLoad(load);
    header += "// prior load #" + std::to_string(rows.size()) + " at +" +
              std::to_string(load.offset) + " from " + LoadAddressText(read);
    if (auto seed = DescribeEntryRead(read, header, load, start, backend, module))
      history.slots.emplace(std::pair{load.offset, load.part}, *seed);
    header += ", value unknown\n";
    rows.push_back(std::move(read));
  }
  if (!window)
    artifact::FollowBaseSlots(loads, history.slots, [&](std::size_t index, const BaseSlotObservation& base,
                                                        artifact::LoadCoordinate address) {
      header += "// prior load #" + std::to_string(index);
      auto next = EntryBaseCandidate(rows.at(index), header, base, address, backend, module);
      header += ", value unknown\n";
      return next;
    });
  return history;
}

std::optional<BaseSlotObservation> DescribeRegisterStop(
    const artifact::Backend& backend, Json& item, std::string& header, const artifact::EntryStop& stop,
    const artifact::RegisterDestination& reg, const artifact::Address& start,
    const artifact::Description& description, artifact::ProcedureEntries& entries, bool window,
    const EntryBaseSlots& history, ProviderLinks::Site site = {}) {
  const bool call = stop.kind == artifact::EntryStop::Kind::kCall;
  item["target_register"] = reg.number;
  if (reg.proven_nonzero) {
    item["target_nonzero"] = true;
    if (!window)
      header += "// Entry paths reaching +" + std::to_string(stop.offset) + " require reg" +
                std::to_string(reg.number) + " != 0. Target validity unknown.\n";
  }
  if (reg.entry_register) item["target_entry_register"] = *reg.entry_register;
  item["requires_authentication"] = reg.authenticated;
  if (!call && !window && reg.frame != artifact::ExitFrame::kUnchecked)
    item["exit_frame"] = DescribeFrame(reg.frame);
  if (window) header += " via register " + std::to_string(reg.number);
  if (reg.target_source) {
    item["target_source_index"] = *reg.target_source;
    if (!window)
      header += "// +" + std::to_string(stop.offset) + (call ? " call" : " jump") +
                " via register " + std::to_string(reg.number);
    header += " from source #" + std::to_string(*reg.target_source);
    if (!window) header += "\n";
  }
  if (reg.address_expression) {
    auto& expression = item["target_expression"] = DescribeAddressExpression(*reg.address_expression);
    if (!window)
      header += "// +" + std::to_string(stop.offset) + (call ? " call" : " jump") +
                " via register " + std::to_string(reg.number);
    header += " = " + AddressExpressionText(expression) + " (target validity unknown)";
    if (!reg.authenticated) DescribeTargetLocation(item, header, start, *reg.address_expression, entries);
    if (!window) header += "\n";
  }
  std::optional<BaseSlotObservation> observation;
  const auto describe = [&](Json& origin, const artifact::TargetLoad& load) {
    DescribeLoad(origin, header, load);
    if (!reg.base_load) return;
    const auto& base = *reg.base_load;
    auto& read = origin["base_load"] = DescribeTargetLoad(base);
    header += ", reg" + std::to_string(load.base) + " loaded at +" +
              std::to_string(base.offset) + " from " + LoadAddressText(read);
    observation = DescribeEntryRead(read, header, base, start, backend, description.module);
    if (!window && !reg.authenticated && !load.table_base) {
      if (const auto* prior = history.BaseOf(base))
        if (auto address = prior->FixedSlot(base, 0))
          observation = EntryBaseCandidate(read, header, *prior, *address, backend, description.module);
    }
    if (load.table_base) {
      read["value_source"] = "frame_reload";
      header += ", base recovered from frame on normal load";
    } else {
      header += ", loaded base value unknown";
    }
  };
  if (reg.relative_target) {
    const auto& target = *reg.relative_target;
    const auto& base = target.base;
    auto load = DescribeTargetLoad(target.load, target.bits);
    const auto destination = DescribeAddressExpression(base);
    if (!window)
      header += "// +" + std::to_string(stop.offset) + " jump via register " +
                std::to_string(reg.number);
    header += " uses " + AddressExpressionText(destination) +
              (target.subtract ? " - (" : " + (") + (target.sign ? "i" : "u") + std::to_string(target.bits) +
              " loaded at +" + std::to_string(target.load.offset) + " from " +
              LoadAddressText(load) + " << " + std::to_string(target.shift) + ")";
    describe(load, target.load);
    if (!window) header += "\n";
    auto& relative = item["relative_target"];
    relative = {{"load", std::move(load)}, {"base", destination},
        {target.subtract ? "subtract_offset" : "add_offset", target.operation_offset},
        {"signed", target.sign}, {"shift", target.shift}};
  } else if (reg.load) {
    const auto& load = *reg.load;
    auto& origin = item["target_load"] = DescribeTargetLoad(load);
    if (!window)
      header += "// +" + std::to_string(stop.offset) + (call ? " call" : " jump") +
                " via register " + std::to_string(reg.number);
    header += " uses the value loaded at +" + std::to_string(load.offset) +
              " from " + LoadAddressText(origin);
    describe(origin, load);
    DescribeEntrySlot(origin, header, start, load, description.module, entries, site);
    if (observation && !load.table_base && !reg.authenticated && !window) {
      DescribeSlotCandidate(origin, load, *observation, 0, description.module, entries);
      if (const auto candidate = origin.find("slot_candidate"); candidate != origin.end())
        header += ", " + SlotCandidateNote(*candidate);
    }
  }
  return observation;
}

// Collect physical sites before decoding so every observed destination
// bounds its predecessor. One prefix per address, no dispatch registration.
class CalledPrefixes {
 public:
  void Observe(const artifact::ReadingCall& call, std::size_t function, std::size_t position) {
    if (!call.address || call.target_register || call.requires_preservation ||
        call.preemptible || call.imported || call.procedure_definition || call.procedure_resolver ||
        call.relocation || call.section_target) return;
    const Transfer site{function, position, call.offset, call.tail};
    if (call.function) {
      // Indexed entries already delimit physical windows. Never treat a
      // known callee as an unbound prefix or change discovery boundaries.
      if (call.image_relative) indexed_calls_[{call.address->value, *call.function}].push_back(site);
      return;
    }
    sites_[call.address->value].calls.push_back(site);
  }

  void ObserveEnd(const artifact::OpenImageBinding& binding, std::size_t function) {
    sites_[binding.entry + binding.bytes].ends.emplace_back(function, binding.entry);
  }

  bool Publish(const artifact::Backend& backend, const std::filesystem::path& directory,
               Json& manifest, Json& entries, artifact::ProcedureEntries& procedures,
               ProcedurePrefixes& stubs, ProviderLinks& links, std::span<const LoadedEntry> loaded,
               const LoadedDispatch& bodies,
               const LoadedDispatch& prefixes, const LoadedDispatch& leaves,
               const ProfileEntries& alternatives) const {
    if (sites_.empty() && indexed_calls_.empty()) return true;
    std::vector<artifact::VirtualAddress> targets;
    targets.reserve(sites_.size());
    LoadedDispatch handoffs(LoadedDispatch::Scope::kHandoff);
    LoadedDispatch transfers(LoadedDispatch::Scope::kCallHandoff);
    struct ProfileTables {
      LoadedDispatch ends{LoadedDispatch::Scope::kProfileExtent};
      LoadedDispatch calls{LoadedDispatch::Scope::kCallHandoff};
      std::size_t indexed_requests = 0;
    };
    std::map<std::string, ProfileTables> profiles;
    const auto describe_end = [&](std::uint64_t address, const auto& sites,
                                  const LoadedDispatch::Entry& target, Json destination,
                                  const artifact::OpenImageBinding* span = nullptr,
                                  const std::string& profile = {}) {
      destination["maximum_bias"] = target.maximum_bias;
      destination["bias_alignment"] = target.alignment;
      destination["linked_destination"] = address;
      destination["automatic"] = false;
      destination["binding_verified"] = false;
      destination["requires"] = {"host_confirmed_extent_handoff", "exact_runtime_pc",
                                 "same_loaded_instance_and_valid_bias"};
      if (span) DescribeInertSpan(destination, *span);
      auto& table = profile.empty() ? handoffs : profiles[profile].ends;
      if (!profile.empty()) {
        destination["target_profile"] = profile;
        destination["requires"].push_back("supports_target_profile");
      }
      for (const auto& [function, from] : sites.ends) {
        const auto* source = prefixes.Find(from);
        if (!source || !table.IncludeHandoff(from, *source, address, target, span)) return false;
        const auto* combined = table.Find(from);
        destination["maximum_bias"] = combined->maximum_bias;
        destination["bias_alignment"] = combined->alignment;
        auto& row = entries.at(function);
        if (!profile.empty() && row.contains("profile_extent_handoff"))
          row["additional_profile_extent_handoffs"][profile] = destination;
        else
          row[profile.empty() ? "extent_handoff" : "profile_extent_handoff"] = destination;
      }
      return true;
    };
    bool ok = true;
    const auto indexed = [&](std::uint64_t address, const auto& sites,
                             const artifact::OpenImageBinding* span) {
      if (sites.ends.empty()) return false;
      const auto to = span ? span->entry + span->bytes : address;
      const auto* body = bodies.Find(to);
      const auto* prefix = prefixes.Find(to);
      const auto* leaf = leaves.Find(to);
      if (int(bool(body)) + int(bool(prefix)) + int(bool(leaf)) > 1) {
        ok = false;
        return false;
      }
      const auto* target = body ? body : prefix ? prefix : leaf;
      if (target) {
        const auto table = body ? "loaded_dispatch" : prefix ? "loaded_prefixes" : "loaded_leaves";
        ok = describe_end(address, sites, *target, {{"table", table}}, span);
        if (!ok) return false;
      }
      // The selected prefix (including any confirmed inert span) ends
      // exactly at the alternate entry. Never infer a binding from an
      // interior address, a profile name or an ABI-only definition.
      const auto* alternate = alternatives.Find(backend, to);
      if (!alternate) return target != nullptr;
      ok = describe_end(address, sites, alternate->entry,
                        {{"table", alternate->table}, {"function", alternate->function}},
                        span, alternate->profile);
      return ok;
    };
    for (const auto& [address, sites] : sites_) {
      if (!indexed(address, sites, nullptr)) targets.push_back({address});
      if (!ok) return false;
    }
    const auto describe_calls = [&](std::span<const Transfer> calls, std::uint64_t address,
                                    const LoadedDispatch::Entry& target, const std::string& profile,
                                    auto record) {
      for (const auto& site : calls) {
        // Only the caller's own published adapter proves the physical
        // sequence, including the PC, transfer kind and rebased destination.
        const auto kind = loaded[site.function];
        if (kind != LoadedEntry::kBody && kind != LoadedEntry::kPrefix) continue;
        const auto& fn = backend.Functions()[site.function];
        const auto* start = std::get_if<artifact::VirtualAddress>(&fn.start);
        if (!start || site.offset >= fn.code.size() || site.offset > UINT64_MAX - start->value) continue;
        const auto* source = (kind == LoadedEntry::kBody ? bodies : prefixes).Find(start->value);
        auto& table = profile.empty() ? transfers : profiles[profile].calls;
        if (!source || !table.IncludeHandoff(start->value + site.offset, *source, address,
                                             target, nullptr, site.tail)) return false;
        auto& edge = entries.at(site.function).at("call_summary").at("calls").at(site.position);
        record(edge);
      }
      return true;
    };
    for (const auto& [key, calls] : indexed_calls_) {
      const auto [address, index] = key;
      const auto* alternate = alternatives.Find(backend, address);
      if (!alternate || alternate->function != index) continue;
      const auto record = [&](Json& edge) {
        edge["profile_call_handoff"] = alternate->profile;
        edge["profile_call_table"] = alternate->table;
        ++profiles[alternate->profile].indexed_requests;
      };
      if (!describe_calls(calls, address, alternate->entry, alternate->profile, record)) return false;
    }
    const auto description = backend.Describe();
    const auto publish = [&](const std::string& profile, artifact::CalledPrefix&& prefix) {
      if (!ok) return;
      const auto& binding = prefix.binding;
      const auto& paths = prefix.paths;
      const auto& sites = sites_.at(binding.entry);
      const auto base_name = (sites.calls.empty() ? "extent_" : "called_") + std::to_string(binding.entry);
      const auto group = profile.empty() ? (sites.calls.empty() ? "extent_prefixes" : "called_prefixes") :
                         (sites.calls.empty() ? "profile_extent_prefixes" : "profile_called_prefixes");
      // A stronger profile is optional. Keep the original references and
      // dispatch tables usable on hosts that can execute only the first.
      const bool additional = !profile.empty() && manifest.contains(group) && manifest.at(group).contains(base_name);
      const auto name = additional ? base_name + "_combined" : base_name;
      const ProviderLinks::Prefix owner{group, name};
      const auto file = name + (profile.empty() ? ".prefix.inc" : ".profile.prefix.inc");
      Json proof{{"path", file}, {"scope", "until_first_abrupt_completion_or_handoff"},
                 {"linked_entry", binding.entry}, {"extent_bytes", binding.bytes},
                 {"address_model", prefix.maximum_bias ? "rebased" : "fixed"},
                 {"steps", paths.matched}, {"ordered_memory_steps", paths.ordered_fault_steps},
                 {"register_exits", paths.register_exits}, {"return_sites", paths.returns},
                 {"global_dispatch", false}, {"binding_verified", false},
                 {"requires", {"equal_entry_state", "faithful_local_primitives", "same_dynamic_replies_and_effects",
                               "stop_before_local_unwind", "stable_executable_bytes"}}};
      if (prefix.interior)
        DescribeLanding(proof, "interior_landing", *prefix.interior, artifact::VirtualAddress{binding.entry});
      if (paths.returns) proof["requires"].push_back("return_to");
      if (paths.CoversLoadedLeaf()) {
        proof["scope"] = "leaf_machine_state";
        proof["requires"].push_back("same_ordered_memory_replies");
        proof["requires"].push_back("synchronous_fault_before_step_commit");
        proof["requires"].push_back("nonmutating_observer");
      }
      if (paths.fragmented_instructions)
        proof["fragmented_instructions"] = paths.fragmented_instructions - paths.instruction_exits;
      if (paths.vector_access_sites) proof["vector_access_sites"] = paths.vector_access_sites;
      if (!prefix.instruction_stops.empty()) {
        DescribeInstructionExits(proof, paths);
        DescribeBoundaries(proof, backend, artifact::VirtualAddress{binding.entry}, prefix.instruction_stops, {});
      }
      if (!prefix.stops.empty()) proof["requires"].push_back("stop_before_register_jump");
      if (paths.tails) proof["requires"].push_back("tail_handoff");
      if (paths.requests > paths.tails) {
        proof["requires"].push_back("call_with_resume");
        proof["resume_protocol"] = {{"normal", "pc_plus_4"}, {"mismatch", "redirect_once_and_exit"},
                                    {"host_stop", "exit_without_reading_destination"}};
        if (paths.range_bytes && !paths.fallthrough_exit) proof["requires"].push_back("redirect_on_extent_end");
      }
      if (paths.fallthrough_exit) {
        proof["requires"].push_back("fallthrough");
        proof["resume_offset"] = paths.range_bytes;
      }
      std::ostringstream notes;
      for (const auto& call : prefix.requests) {
        using enum ProviderLinks::Transfer;
        const ProviderLinks::Site site{&links, owner, call.offset, call.tail ? kTail : kCall};
        auto edge = DescribeTransfer(artifact::VirtualAddress{binding.entry}, call, description, procedures, &stubs, site);
        const auto declaration = DeclarationOf(edge);
        if (declaration != DeclarationKind::kNone && declaration != DeclarationKind::kUnnamedImport) {
          notes << "// +" << call.offset << (call.tail ? " tail " : " call ");
          WriteDeclaration(notes, edge, declaration);
          notes << '\n';
        }
        if (const auto load = edge.find("target_load"); load != edge.end()) {
          notes << "// +" << call.offset << (call.tail ? " tail " : " call ");
          WriteTargetLoad(notes, edge, *load);
          notes << '\n';
        }
        if (!call.tail) {
          const auto resume = call.offset + binding.stride;
          edge["resume_offset"] = resume;
          if (resume == paths.range_bytes) edge["resume_scope"] = "redirect_only";
        }
        proof[call.tail ? "tail_requests" : "call_requests"].push_back(std::move(edge));
      }
      if (prefix.maximum_bias) {
        proof["bias_alignment"] = binding.stride;
        proof["maximum_bias"] = *prefix.maximum_bias;
        proof["requires"].push_back("same_loaded_instance_and_valid_bias");
      }
      DescribeAccessSites(proof, paths);
      DescribeAccessRequirements(proof, paths);
      std::string header = "// Physical destination only. No callable contract. Hand off at external transfers.\n";
      if (!profile.empty()) {
        proof["target_profile"] = profile;
        proof["requires"].push_back("supports_target_profile");
        header += "// Requires target profile " + profile + ".\n";
      }
      if (paths.requests > paths.tails)
        header += "// Requires call_with_resume and redirect. Only the exact link resumes locally.\n";
      if (paths.fallthrough_exit)
        header += "// Hand off sequential execution at the next physical destination via env.fallthrough.\n";
      else if (paths.range_bytes)
        header += "// At the extent end redirect every resumed call, including the exact link.\n";
      const auto history = DescribeEntrySources(proof, header, prefix.target_sources, prefix.prior_loads,
                           artifact::VirtualAddress{binding.entry}, backend, description.module,
                           prefix.stops, procedures, {&links, owner, 0});
      for (const auto& stop : prefix.stops) {
        const auto* reg = std::get_if<artifact::RegisterDestination>(&stop.destination);
        if (!reg || stop.kind != artifact::EntryStop::Kind::kJump) {
          ok = false;
          return;
        }
        Json item{{"byte_offset", stop.offset}};
        const ProviderLinks::Site site{&links, owner, stop.offset, ProviderLinks::Transfer::kJump};
        DescribeRegisterStop(backend, item, header, stop, *reg, artifact::VirtualAddress{binding.entry},
                             description, procedures, false, history, site);
        if (reg->load) header += "\n";
        proof["jump_boundaries"].push_back(std::move(item));
      }
      ok = Write(directory / file, header + std::move(notes).str() + prefix.body);
      if (!ok) return;
      manifest[group][name] = std::move(proof);
      if (additional) {
        manifest.at(group).at(base_name)["additional_profiles"][profile] = name;
      } else {
        for (const auto& site : sites.calls)
          entries.at(site.function).at("call_summary").at("calls").at(site.position)
              [profile.empty() ? "called_prefix" : "profile_called_prefix"] = name;
      }
      if (!prefix.maximum_bias) return;
      const LoadedDispatch::Entry target{*prefix.maximum_bias, binding.stride, file, paths.requests > paths.tails};
      if (!prefix.interior && !sites.ends.empty() &&
          !describe_end(binding.entry, sites, target, {{"table", group}, {"prefix", name}}, nullptr, profile)) {
        ok = false;
        return;
      }
      ok = describe_calls(sites.calls, binding.entry, target, profile, [&](Json& edge) {
        if (profile.empty()) edge["call_handoff"] = true;
        else if (additional) edge["additional_profile_call_handoffs"][profile] = name;
        else edge["profile_call_handoff"] = profile;
      });
    };
    backend.RecoverCalledPrefixes(targets, [&](artifact::CalledPrefix&& prefix) {
      publish({}, std::move(prefix));
    }, [&](const artifact::OpenImageBinding& span) {
      if (ok) indexed(span.entry, sites_.at(span.entry), &span);
    }, publish, [&](artifact::VirtualAddress address) { return !sites_.at(address.value).calls.empty(); });
    std::size_t ordinal = 0;
    for (const auto& [profile, tables] : profiles) {
      if (!ok || !tables.calls.Publish(directory, manifest, profile, ordinal) ||
          !tables.ends.Publish(directory, manifest, profile, ordinal)) return false;
      if (tables.indexed_requests) {
        auto& table = manifest.at("loaded_profile_call_handoffs").at(profile);
        table["indexed_requests"] = tables.indexed_requests;
        table["hit"] = "one_confirmed_destination";
      }
      ++ordinal;
    }
    return ok && handoffs.Publish(directory, manifest) && transfers.Publish(directory, manifest);
  }

 private:
  struct Transfer {
    std::size_t function, position, offset;
    bool tail;
  };
  struct Sites {
    std::vector<Transfer> calls;
    std::vector<std::pair<std::size_t, std::uint64_t>> ends;
  };
  std::map<std::uint64_t, Sites> sites_;
  std::map<std::pair<std::uint64_t, std::size_t>, std::vector<Transfer>> indexed_calls_;
};

// A call-free reading can be identical to the already solved entry
// region. Its stops own the jump facts even when no open adapter exists.
bool WriteEntryReading(const artifact::Backend& backend, std::ostream& out, Json& view, const artifact::EntryRegion& region,
                       const artifact::Function& f, const artifact::Description& description,
                       artifact::ProcedureEntries& entries) {
  if (region.text.empty() || region.stops.empty()) return false;
  std::string header;
  const auto history = DescribeEntrySources(view, header, region.target_sources, region.prior_loads, f.start, backend,
                       description.module, region.stops, entries);
  for (const auto& stop : region.stops) {
    const auto* reg = std::get_if<artifact::RegisterDestination>(&stop.destination);
    if (!reg || stop.kind != artifact::EntryStop::Kind::kJump) return false;
    Json boundary{{"byte_offset", stop.offset}};
    DescribeRegisterStop(backend, boundary, header, stop, *reg, f.start, description, entries, false, history);
    if (reg->load) header += "\n";
    view["jump_boundaries"].push_back(std::move(boundary));
  }
  view["scope"] = "entry_region";
  view["instructions"] = region.instructions;
  view["continuation"] = "bounded_paths";
  DescribeMappings(view, region.mapping_requests);
  out << "// Incomplete entry region. Stop before each unresolved jump. Offsets are function-relative.\n"
      << header << region.text;
  return true;
}

bool ProviderSources::Recover(const artifact::Backend& provider, const std::set<std::size_t>& roots,
                              std::size_t index) {
  const auto description = provider.Describe();
  manifest = {{"profile", description.profile}, {"profile_origin", description.profile_origin},
              {"roots", roots}, {"unavailable", Json::array()}, {"definitions", Json::array()},
              {"readings", Json::array()}};
  const auto functions = provider.Functions();
  artifact::InitialTextIndex texts(provider);
  artifact::ProcedureEntries entries(provider);
  MachineOutput output(index, machine_files);
  LoadedDispatch bodies(LoadedDispatch::Scope::kBody);
  LoadedDispatch prefixes(LoadedDispatch::Scope::kPrefix);
  bool valid = true;
  const auto refused = [&](std::size_t id, const artifact::RecoveryEvidence& facts) {
    if (!valid || !roots.contains(id)) return;
    const auto& f = functions[id];
    const auto& failure = *facts.verification.refusal;
    const auto& summary = facts.summary;
    const bool reading = !facts.reading_window && (!facts.reading.empty() || facts.prepared_entry);
    Json view{{"function", id}, {"executable", false}, {"strict", false}, {"effects", "unknown"},
              {"refused", failure.reason}, {"byte_offset", failure.offset},
              {"stage", static_cast<unsigned>(failure.stage)},
              {"continuation", summary.calls.empty() ? "machine_return" : "normal_return_only"}};
    BaseSlotIndex slots;
    if (reading)
      slots = DescribeBaseLoads(view, summary.target_base_loads, f.start, provider, description.module,
                                summary.target_base_selections);
    auto& calls = view["calls"] = Json::array();
    const auto open = facts.VisitCalls([&](const artifact::ReadingCall& call) {
      if (reading) calls.push_back(DescribeTransfer(f.start, call, description, entries, nullptr, {}, {}, &slots));
    });
    // Only a directly refused root can contribute its own open proof. Never
    // bind a consumer call to it or expose a dependency as a provider entry.
    const auto stem = "function_" + std::to_string(id);
    if (open.maximum_bias && (open.modular || open.state_leaf || open.HasPrefix())) {
      const auto& binding = *facts.verification.open_binding;
      Json row{{"function", id}, {"va", binding.entry}, {"strict", false}, {"binding_verified", false}};
      if (open.modular) {
        valid = !WriteOpenAdapter(output, stem + ".open.inc", facts, open, bodies, row);
      } else {
        const auto file = StateFile(open);
        valid = !WriteMachineState(output, stem + file.suffix, provider, f.start, facts, open,
                                   open.state_leaf ? bodies : prefixes, row["semantic_verification"][file.key]);
      }
      if (!valid) return;
      manifest["machine_entries"].push_back(std::move(row));
    }
    if (!reading) return;
    if (const auto* address = std::get_if<artifact::VirtualAddress>(&f.start))
      view["va"] = address->value;
    DescribeAddressInputs(view, "entry_bases", facts.reading_addresses.bases, &facts.reading_addresses);

    std::ostringstream out;
    out << "// Reading only. Effects unknown. Strict recovery refused at +" << failure.offset
        << " (" << failure.reason << ").\n";
    if (summary.reading_omits_handlers) {
      if (!DescribeReadingExceptions(view, f, facts, stem, output, provider, entries)) {
        valid = false;
        return;
      }
      const auto& boundary = view.at("exception_boundary");
      out << "// Stop on throw or fault. Handler execution is unverified.\n";
      WriteExceptionMetadata(out, boundary);
      WriteReadingRoutes(out, calls, calls, boundary.contains("verified_layout"));
    }
    if (summary.reading_environment_boundary) {
      view["environment_boundary"] = EnvironmentBoundary();
      out << "// Environment transfers may resume only at the next instruction with unknown state.\n";
    }
    if (summary.incomplete_continuation) {
      view["incomplete_before"] = f.code.size();
      view["continuation"] = "bounded_paths";
      DescribeLanding(view, "resume_location", provider, f.start, f.code.size(), 0);
      out << "// Incomplete before +" << f.code.size() << ".\n";
    }
    if (summary.reading_no_local_exit) view["continuation"] = "no_local_exit";
    bool written;
    if (facts.reading.empty()) {
      written = calls.empty() && WriteEntryReading(provider, out, view, *facts.prepared_entry, f, description, entries);
    } else {
      DescribeBoundaries(view, provider, f.start, facts.reading_stops, facts.reading_jumps);
      WriteBaseLoads(out, view);
      written = WriteProjection({texts, f.start, entries}, out, nullptr, view, {}, calls, facts.reading, facts.reading_inputs,
                                facts.reading_positions, facts.reading_stack_writes);
    }
    if (written && facts.candidate_handlers)
      written = WriteLandingReading({texts, f.start, entries}, out, nullptr, view, {}, facts.candidate_handlers.get(),
                                    view.at("exception_boundary").contains("verified_layout"));
    if (!written) {
      machine_files.erase(stem + ".exception-selection.inc");
      manifest["projection_failed"].push_back(id);
      return;
    }
    readings.emplace(id, std::move(out).str());
    manifest["readings"].push_back(std::move(view));
  };
  artifact::ProfileDependencies closure(provider, artifact::DefinitionBinding::kSelected, refused);
  for (auto root : roots)
    if (!closure.Add(description.profile, {&root, 1}))
      manifest["unavailable"].push_back(root);
  definitions = std::move(closure).ReleaseUsed();
  for (auto& [id, definition] : definitions) {
    Json row{{"function", id}, {"targets", std::move(definition.targets)}};
    if (const auto* address = std::get_if<artifact::VirtualAddress>(&functions[id].start))
      row["va"] = address->value;
    manifest["definitions"].push_back(std::move(row));
  }
  return valid && bodies.Publish(output, manifest) && prefixes.Publish(output, manifest);
}
}  // namespace

DispatchResult DispatchInput(const corpus::AbcFile& file,
                             const std::filesystem::path* output, bool json,
                             bool strict, std::string_view profile,
                             std::string_view record_option,
                             std::span<const std::filesystem::path> providers) {
  const auto bytes = file.Snapshot();
  std::array<std::uint8_t, abc::kMaxHeaderSize> prefix;
  auto probe = bytes;
  if (bytes.empty() && file.Size()) {
    auto header = std::span(prefix).first(std::min<std::uint64_t>(prefix.size(), file.Size()));
    if (file.ReadAt(0, header) || file.CheckUnchanged()) {
      if (json) std::cout << Dump({{"error", "input_read_failed"}}) << '\n';
      else std::cerr << "abcd: cannot read input header\n";
      return 1;
    }
    probe = header;
  }
  const auto* factory = artifact::SelectFrontend(probe);
  if (!factory) {
    if (!providers.empty()) {
      if (json) std::cout << Dump({{"error", "provider_requires_native_input"}}) << '\n';
      else std::cerr << "abcd: --elf-provider requires native input\n";
      return 2;
    }
    if (profile.empty()) return AbcInput{};
    if (json)
      std::cout << Dump({{"error", "profile_requires_native_input"}}) << '\n';
    else
      std::cerr << "abcd: --target-profile requires native input\n";
    return 2;
  }
  auto fail = [&](const std::string_view reason) {
    if (json)
      std::cout << Dump({{"format", factory->Format()}, {"error", reason}})
                << '\n';
    else
      std::cerr << "abcd: " << factory->Format() << ": " << reason << '\n';
    return 1;
  };
  if (!record_option.empty()) {
    if (json)
      std::cout << Dump({{"error", "option_requires_abc_input"}, {"option", record_option}}) << '\n';
    else
      std::cerr << "abcd: " << record_option << " requires ABC input\n";
    return 2;
  }
  if (bytes.empty()) return fail("snapshot_required");
  auto visit = factory->Visit(
      bytes,
      [&](const artifact::Backend& backend) {
        const auto description = backend.Describe();
        const auto functions = backend.Functions();
        artifact::InitialTextIndex texts(backend);
        Json report = {
            {"format", factory->Format()},
            {"machine", description.machine},
            {"profile", description.profile},
            {"profile_origin", description.profile_origin},
            {"class", description.bits},
            {"type", description.type},
            {"byte_order",
             description.order == artifact::ByteOrder::kBig ? "big" : "little"},
            {"entry", description.entry},
            {"functions", functions.size()}};
        artifact::ProcedureEntries procedure_entries(backend);
        if (description.module && (json || output))
          report["module"] = DescribeModule(*description.module, procedure_entries);
        std::size_t references = 0, resolver_declarations = 0, outside = 0;
        std::vector<ProviderSources> provider_sources;
        ProviderLinks links;
        if (!providers.empty()) {
          const artifact::FunctionImports requests(backend);
          auto& items = report["provider_references"] = Json::array();
          for (const auto& path : providers) {
            Json item{{"provider_index", items.size()}, {"binding_verified", false}};
            auto* sources = output ? &provider_sources.emplace_back() : nullptr;
            if (auto error = DescribeProvider(requests, path, item, profile, sources, links, items.size());
                !error.empty())
              return fail(error);
            references += item.at("matches").size() + item.at("unversioned_matches").size();
            resolver_declarations += item.at("resolver_declarations").size() +
                                     item.at("unversioned_resolver_declarations").size();
            outside += item.at("other_named_functions").size() + item.at("other_named_resolvers").size();
            items.push_back(std::move(item));
          }
        }
        if (file.CheckUnchanged()) return fail("input_changed");
        if (!output) {
          if (json)
            std::cout << Dump(report) << '\n';
          else {
            std::cout << description.format << " " << description.machine
                      << ", " << functions.size() << " function ranges";
            if (!providers.empty())
              std::cout << ", " << references << " function declaration matches, "
                        << resolver_declarations << " resolver declarations, "
                        << outside << " same-name declarations outside direct dependencies";
            std::cout << '\n';
          }
          return 0;
        }
        std::error_code ec;
        if (!std::filesystem::create_directories(*output, ec) || ec)
          return fail("new_output_required");
        for (std::size_t i = 0; i < provider_sources.size(); ++i)
          if (!provider_sources[i].Publish(*output, i)) return fail("write_provider_source");
        std::size_t emitted = 0, regions = 0, checked_returns = 0, conditional = 0;
        Json entries = Json::array();
        Json required_steps = Json::object();
        Json required_branches = Json::object();
        Json required_sets = Json::object();
        std::vector<CallBlocker> blockers(functions.size());
        entries.get_ref<Json::array_t&>().reserve(functions.size());
        artifact::ReturnUseIndex return_uses;
        artifact::CallbackProjections callbacks(functions.size());
        std::vector<artifact::FunctionArgument> function_arguments;
        std::multimap<std::size_t, ReadingBody> waiting;
        std::deque<ReadingBody> callback_bodies;
        std::map<std::size_t, artifact::CallbackSite> callback_inputs;
        std::map<std::size_t, std::vector<artifact::RecoveryEvidence::CallbackInput>> additional_inputs;
        artifact::CheckedContinuations continuations;
        artifact::ProfileDependencies profile_dependencies(backend);
        artifact::ProfileDependencies local_dependencies(backend, artifact::DefinitionBinding::kAssumeLocal);
        const auto module_path = [](bool local) {
          return local ? "local-dependencies.inc" : "profile-dependencies.inc";
        };
        artifact::MappingEffects mappings;
        const auto describe_return_guard = [](Json& view, std::uint32_t general, std::uint32_t vector_low64) {
          view["stack_pointer"] = true;
          auto& registers = view["registers"] = Json::array();
          for (; general; general &= general - 1)
            registers.push_back(std::countr_zero(general));
          for (; vector_low64; vector_low64 &= vector_low64 - 1)
            view["vector_low64"].push_back(std::countr_zero(vector_low64));
        };
        const auto write_checked = [&](std::size_t index, Json& row, const artifact::CheckedSource& checked) {
          const auto id = "function_" + std::to_string(index);
          const auto path = id + ".checked.inc";
          if (!Write(*output / path, checked.body.text)) return false;
          row["checked_return"] = {{"path", path}, {"entry", "checked_" + id},
                                   {"instructions", checked.body.instructions}};
          describe_return_guard(row["checked_return"], checked.checked_registers, checked.checked_vector_low64);
          for (const auto& frame : checked.call_frame_checks) {
            Json check{{"byte_offset", frame.byte_offset}, {"stack_offset", frame.stack_offset}};
            if (frame.platform_register) check["platform_register"] = *frame.platform_register;
            row["checked_return"]["call_frame_checks"].push_back(std::move(check));
          }
          if (checked.guarded_dispatch)
            row["checked_return"]["requires_target_match"] = true;
          if (checked.incomplete_before)
            row["checked_return"]["incomplete_before"] = *checked.incomplete_before;
          if (checked.delegates_to_body)
            row["checked_return"]["state_body"] = row.at("source");
          DescribeLocalAddressUses(row["checked_return"], checked.body);
          // These describe the body under the return guard. Never
          // publish them as callable facts on the refused function.
          auto& observations = row["checked_return"]["observations"];
          observations["diagnostic_only"] = true;
          DescribeStackAliases(observations, checked);
          if (checked.body.stateful.result_bits)
            observations["body_interface"] = DescribeIntegerInterface(
                checked.body.stateful, checked.body.stateful_references);
          DescribeMemoryEvidence(observations, checked.body);
          ++checked_returns;
          for (auto child : checked.dependencies)
            row["checked_return"]["checked_dependencies"].push_back(
                entries.at(child).at("checked_return").at("entry"));
          return true;
        };
        struct TableGroup {
          std::size_t id;
          std::optional<std::uint64_t> upper, jump_upper;
          std::vector<JumpSource> restored;
        };
        std::map<artifact::DispatchTableKey, TableGroup> dispatch_ids;
        EntryJumps entry_jumps;
        std::vector<std::uint8_t> prefix_eligible(functions.size());
        std::vector<LoadedEntry> loaded_entries(functions.size());
        auto dispatch_tables = Json::array();
        std::map<artifact::RelativeTableKey, std::size_t> relative_ids;
        struct RelativeGroup {
          artifact::RelativeTableView view;
          std::vector<JumpSource> sites;
        };
        std::vector<RelativeGroup> relative_tables;
        struct TableCall {
          std::size_t receiver, group;
          artifact::DispatchSite request;
          std::uint64_t address;
          std::optional<std::uint64_t> upper;
        };
        std::vector<TableCall> table_calls;
        OpenDispatch open_dispatch;
        LoadedDispatch loaded_dispatch(LoadedDispatch::Scope::kBody);
        LoadedDispatch state_leaves(LoadedDispatch::Scope::kStateLeaf);
        LoadedDispatch loaded_prefixes(LoadedDispatch::Scope::kPrefix);
        LoadedDispatch loaded_leaves(LoadedDispatch::Scope::kLeaf);
        LoadedEntryCounts strict_entries, refused_entries;
        std::map<std::string, LoadedDispatch> profile_leaves;
        ProfileEntries profile_entries;
        std::set<std::size_t> tail_destinations;
        CalledPrefixes called_prefixes;
        ProcedurePrefixes procedure_prefixes(backend);
        const auto describe_call = [&](const artifact::Function& f, const artifact::ReadingCall& call,
                                       const BaseSlotIndex& slots) {
          return DescribeTransfer(f.start, call, description, procedure_entries, &procedure_prefixes, {}, {}, &slots);
        };
        for (const auto& f : functions) {
          const auto id = "function_" + std::to_string(entries.size());
          Json row = {{"id", id}, {"symbol", f.name}, {"size", f.code.size()}};
          DescribeSpelling(row, f.name);
          if (!f.aliases.empty()) row["aliases"] = f.aliases;
          for (const auto& symbol : f.versioned_symbols)
            row["versioned_symbols"].push_back(DescribeSymbol(symbol));
          if (description.module && f.refusal.empty())
            if (const auto* start = std::get_if<artifact::VirtualAddress>(&f.start))
              DescribeLoaderReferences(row, *description.module, *start);
          switch (f.dynamic_entry) {
            case artifact::DynamicEntry::kNone: break;
            case artifact::DynamicEntry::kInit: row["dynamic_entry"] = "init"; break;
            case artifact::DynamicEntry::kFini: row["dynamic_entry"] = "fini"; break;
            case artifact::DynamicEntry::kInitFini: row["dynamic_entry"] = "init_fini"; break;
          }
          if (f.evidence == artifact::Evidence::kFrameRange)
            row["evidence"] = "frame_range";
          else if (artifact::IsDeclaredRange(f.evidence)) {
            using enum artifact::Evidence;
            if (f.evidence == kSymbolControlFlow) row["evidence"] = "symbol_control_flow";
            if (f.evidence == kDynamicControlFlow) row["evidence"] = "dynamic_control_flow";
            if (f.evidence == kArrayControlFlow) row["evidence"] = "array_control_flow";
            if (f.evidence == kResolverControlFlow) row["evidence"] = "resolver_control_flow";
          } else if (f.evidence == artifact::Evidence::kEntry)
            row["evidence"] = "entry";
          else if (f.evidence == artifact::Evidence::kDirectCall)
            row["evidence"] = "direct_call";
          else if (f.evidence == artifact::Evidence::kRegisterCall)
            row["evidence"] = "register_call";
          if (f.fragmented_instructions) row["reachable_instructions"] = f.fragmented_instructions;
          if (const auto* rel =
                  std::get_if<artifact::SectionOffset>(&f.start)) {
            row["section"] = rel->section;
            row["offset"] = rel->offset;
          } else
            row["va"] = std::get<artifact::VirtualAddress>(f.start).value;
          artifact::RecoveryEvidence facts;
          const auto recovered = backend.Recover(entries.size(), &function_arguments, &facts);
          LoadedEntry loaded_entry = LoadedEntry::kNone;
          const auto& summary = facts.summary;
          artifact::RecoveryEvidence::OpenRelation open;
          ImageReferences definitions, handler_definitions;
          if (summary.decoded) {
            auto& view = row["call_summary"] = {{"entry_guarantees", DescribeGuarantees(summary.entry_guarantees)},
                                   {"local_read", summary.reads_memory},
                                   {"local_write", summary.writes_memory},
                                   {"abrupt_possible", summary.abrupt_possible},
                                   {"language_throw_possible", bool(summary.language_throw_possible)},
                                   {"machine_fault_possible", bool(summary.machine_fault_possible)},
                                   {"read_before_abrupt", bool(summary.read_before_abrupt)},
                                   {"write_before_abrupt", bool(summary.write_before_abrupt)},
                                   {"has_return_site", summary.has_return_site},
                                   {"open_control", summary.open_control},
                                   {"calls", Json::array()}};
            const auto slots = DescribeBaseLoads(view, summary.target_base_loads, f.start, backend,
                                                  description.module, summary.target_base_selections);
            auto& calls = view["calls"];
            open = facts.VisitCalls([&](const artifact::ReadingCall& call) {
              using enum ProviderLinks::Transfer;
              const ProviderLinks::Site site{&links, entries.size(), call.offset, call.tail ? kTail : kCall};
              called_prefixes.Observe(call, entries.size(), calls.size());
              calls.push_back(DescribeTransfer(f.start, call, description, procedure_entries, &procedure_prefixes,
                                               site, {facts.HasReading() ? &definitions : nullptr, calls.size()}, &slots));
            });
            if (summary.incomplete_continuation)
              row["call_summary"]["incomplete_continuation"] = true;
            if (summary.open_control && summary.reading_control_available)
              row["call_summary"]["reading_control_available"] = true;
          }
          row["semantic_verification"] = {
              {"local_abi_verified", facts.verification.local_abi_verified},
              {"strict", facts.verification.closed}};
          if (facts.verification.refusal)
            row["semantic_verification"]["refusal"] = facts.verification.refusal->reason;
          if (open.state_leaf || open.HasPrefix()) {
            // Only a complete returning leaf can enter the body table.
            const auto file = StateFile(open);
            const auto path = id + file.suffix;
            auto& prefix = row["semantic_verification"][file.key];
            auto& table = open.state_leaf ? loaded_dispatch : loaded_prefixes;
            if (auto error = WriteMachineState(*output, path, backend, f.start, facts, open, table, prefix))
              return fail(error);
            if (open.maximum_bias) {
              if (open.state_leaf && !state_leaves.Include(open, *facts.verification.open_binding, path))
                return fail("invalid_loaded_state_leaf");
              loaded_entry = open.state_leaf ? LoadedEntry::kBody : LoadedEntry::kPrefix;
              if (open.range_prefix) called_prefixes.ObserveEnd(*facts.verification.open_binding, entries.size());
            }
          } else if (!summary.calls.empty() && !facts.open_body.empty() && !facts.verification.open_unwind_prefix &&
                     !summary.reading_explicit_return && !facts.verification.open_paths.no_local_exit &&
                     !summary.incomplete_continuation && !facts.verification.open_paths.register_exits &&
                     !facts.verification.open_paths.instruction_exits && !facts.verification.open_paths.taken_exits) {
            const auto path = id + ".open.inc";
            if (auto error = WriteOpenAdapter(*output, path, facts, open, loaded_dispatch, row))
              return fail(error);
            if (open.modular && open.maximum_bias) loaded_entry = LoadedEntry::kBody;
            open_dispatch.Include(open, f, path, summary.calls.size());
            if (open.CanChain() && facts.verification.open_paths.tails)
              for (const auto& call : summary.calls)
                // A resolved register only nominates an adapter. Every
                // dynamic transfer still dispatches on the actual address.
                if (call.tail && call.function)
                  tail_destinations.insert(*call.function);
          }
          if (const auto* source = std::get_if<artifact::Source>(&recovered)) {
            return_uses.Observe(entries.size(), *source);
            callbacks.Observe(entries.size(), *source);
            const auto path = id + ".pseudo.c";
            if (!Write(*output / path, source->text))
              return fail("write_source");
            row["source"] = path;
            row["instructions"] = source->instructions;
            if (facts.verification.closed && summary.calls.empty()) {
              if (auto leaf = backend.RecoverOpenLeaf(entries.size(), artifact::OpenImageBinding::Model::kRebased)) {
                const auto file = id + ".loaded-leaf.inc";
                if (loaded_entry != LoadedEntry::kNone || !loaded_leaves.IncludeLeaf(*leaf, file))
                  return fail("invalid_loaded_leaf");
                loaded_entry = LoadedEntry::kLeaf;
                if (!Write(*output / file, leaf->body)) return fail("write_loaded_leaf");
                DescribeLoadedLeaf(row["semantic_verification"]["loaded_leaf"], *leaf, file);
              }
            }
            const auto& scalar = source->scalar;
            if (scalar.result_bits)
              row["scalar_projection"] = DescribeIntegerInterface(scalar);
            else if (source->extra_outputs && source->computation.result_bits) {
              // Preserve ordered by-value inputs even when a slot is also
              // overwritten. Secondary outputs are whole machine slots.
              row["register_projection"] = DescribeRegisterProjection(source->computation, source->extra_outputs);
            }
            if (source->load_result && !scalar.result_bits && !source->stateful.result_bits) {
              auto reader = DescribeReader(*source);
              if (!reader.is_null()) row["reader_interface"] = std::move(reader);
            }
            if (source->stateful.result_bits) {
              auto evidence = DescribeIntegerInterface(source->stateful, source->stateful_references);
              evidence["requires_register_state"] = true;
              evidence["preserves_effects"] = true;
              evidence["result_on_normal_return"] = true;
              evidence["adapter_commits_result"] = source->adapter_commits_result;
              row["stateful_interface"] = std::move(evidence);
            }
            for (const auto& call : source->stateful_calls) {
              auto evidence = DescribeIntegerInterface(call.signature, call.references);
              evidence["offset"] = call.offset;
              evidence["target"] = call.target;
              evidence["tail"] = call.tail;
              evidence["adapter_commits_result"] = call.adapter_commits_result;
              row["stateful_calls"].push_back(std::move(evidence));
            }
            auto integer_uses = [&](const char* key, const auto& uses) {
              for (const auto& use : uses)
                row[key].push_back({{"register", use.slot}, {"bits", use.bits},
                                    {"signed", use.signed_use}, {"unsigned", use.unsigned_use}});
            };
            integer_uses("integer_parameter_uses", source->integer_parameter_uses);
            integer_uses("forwarded_integer_uses", source->forwarded_integer_uses);
            const auto factors = source->forwarded_product_inputs;
            for (auto mask = factors.Slots(); mask; mask &= mask - 1) {
              const auto slot = std::countr_zero(mask);
              const auto bit = 1u << slot;
              row["forwarded_high_product_inputs"].push_back({
                  {"register", slot}, {"bits", 64}, {"signed", bool(factors.signed_inputs & bit)},
                  {"unsigned", bool(factors.unsigned_inputs & bit)}});
            }
            if (const auto& product = source->high_product_result)
              row["high_product_result"] = {{"first", product->first}, {"second", product->second},
                                            {"bits", 64}, {"signed", product->is_signed}};
            // Keep scalar_projection's ABI storage contract separate from
            // the by-value parameters of the generated computation helper.
            const auto& helper = source->extra_outputs ? source->computation : scalar;
            if (helper.result_bits) {
              for (unsigned id = 0; id < artifact::ScalarInterface::detailed_slots; ++id) {
                if (!(helper.inputs & (1u << id))) continue;
                const auto bits = helper.ParameterBits(id);
                if (bits < 32)
                  row["narrow_parameters"].push_back({{"register", id}, {"bits", bits}});
              }
            }
            DescribeLocalAddressUses(row, *source);
            DescribeMemoryEvidence(row, *source);
            continuations.ObserveBody(entries.size(), facts.verification, *source);
            mappings.Observe(entries.size(), artifact::MappingEffects::Scope::kFunction,
                             source->mapping_requests);
            if (source->record_interface) {
              // Bind types to the existing ordered address evidence. The state
              // adapter remains mandatory, with no inferred return convention.
              auto& bases = row.at("address_inputs");
              const auto& inputs = source->record_interface->inputs;
              if (bases.size() != inputs.size()) throw std::logic_error("record input count");
              for (std::size_t i = 0; i < inputs.size(); ++i) {
                if (bases.at(i).at("register") != inputs[i].slot)
                  throw std::logic_error("record input order");
                bases.at(i)["record_type_slot"] = inputs[i].type_slot;
              }
              row["record_interface"] = {{"requires_register_state", true}, {"inputs", "address_inputs"}};
            }
            if (source->cleanup_calls) {
              row["cleanup_calls"] = source->cleanup_calls;
              row["unwind_contract"] = "phase2_resume_v1";
            }
            ++emitted;
          } else {
            auto failure = std::get<artifact::Failure>(recovered);
            blockers[entries.size()].Observe(failure, summary);
            row["refused"] = failure.reason;
            if (failure.feature_disabled)
              row["semantic_verification"]["feature_disabled"] = true;
            if (const auto& other = facts.extension_refusal) {
              row["semantic_verification"]["extension_retry"] = {
                  {"refused", other->reason}, {"byte_offset", other->offset},
                  {"stage", static_cast<unsigned>(other->stage)},
                  {"feature_disabled", other->feature_disabled}};
            }
            // The independent checked walk can expose a second refusal
            // that was hidden by the first failed register restoration.
            if (failure.RejectedRegisterRestore() || failure.reason == "unproven_callee") {
              if (auto checked = backend.RecoverChecked(entries.size(), {}, &facts)) {
                if (!write_checked(entries.size(), row, *checked)) return fail("write_checked_return");
                continuations.ObserveChecked(entries.size());
              } else if (failure.reason == "unproven_callee") {
                continuations.Observe(entries.size(), summary);
              }
            }
            if (auto& body = facts.conditional_body) {
              const auto path = id + ".conditional.txt";
              std::string header = "// Reading only. No unconditional ABI or platform guarantee.\n";
              if (body->unverified_linkage)
                header += "// Unverified dynamic linkage. External implementations are unknown.\n";
              if (body->inferred_ranges)
                header += "// Function discovery assumes instruction extensions.\n";
              if (!body->extensions.empty()) {
                header += "// Extensions observed during recovery (assumed available):";
                for (const auto name : body->extensions) header += " " + std::string(name);
                header += "\n";
              }
              header += "// Calls may throw or never return. Only normal continuations are shown.\n";
              if (body->fragment) header += "// Partial control flow. Unshown paths remain unknown.\n";
              auto& view = row["conditional_reading"];
              view = {{"path", path}, {"fragment", body->fragment}, {"executable", false}};
              const auto& guard = body->return_guard;
              const auto* calls = guard && guard->replayed_calls ? &*guard->replayed_calls : nullptr;
              const auto& leaf_profile = guard ? guard->verified_leaf_profile : body->verified_leaf_profile;
              const bool local = body->requires_local_definitions;
              auto& dependencies = local ? local_dependencies : profile_dependencies;
              if (!guard && body->candidate_calls) {
                const auto& candidate = *body->candidate_calls;
                if (dependencies.AddCall(entries.size(), candidate, body->text)) {
                  auto& proof = row["semantic_verification"][local ? "local_call" : "profile_call"];
                  proof = {{"path", module_path(local)}, {"entry", id},
                           {"target_profile", candidate.profile}, {"targets", candidate.targets},
                           {"scope", "closed_dependencies"}, {"global_dispatch", false}};
                  if (local) proof["requires_local_definitions"] = true;
                  if (const auto reg = body->caller_saved_platform_register)
                    proof["requires_caller_saved_platform_register"] = *reg;
                }
              } else if (calls ? dependencies.Add(calls->profile, calls->targets) : leaf_profile.has_value()) {
                const auto& profile = calls ? calls->profile : *leaf_profile;
                const auto path = id + (local ? ".local-checked-call.inc" : calls ? ".profile-checked-call.inc" :
                                        guard ? ".profile-checked-leaf.inc" : ".profile-leaf.inc");
                auto condition = "// Requires target profile " + profile +
                    (local ? " and local definitions throughout the call chain. No global dispatch.\n" :
                             ". Not verified for the selected profile or enrolled in dispatch.\n");
                if (const auto reg = body->caller_saved_platform_register)
                  condition += "// Requires caller-saved platform register " + std::to_string(*reg) + ".\n";
                if (guard) condition += "// Resume only on true. False leaves the actual state in s.\n";
                if (calls) condition += std::string("#include \"") + module_path(local) + "\"\n";
                if (!Write(*output / path, condition + body->text)) return fail("write_profile_definition");
                auto& proof = row["semantic_verification"][local ? "local_checked_call" : calls ? "profile_checked_call" :
                                                           guard ? "profile_checked_leaf" : "profile_leaf"];
                proof = {
                    {"path", path}, {"target_profile", profile},
                    {"scope", calls ? "closed_dependencies" : "independent_leaf"}, {"global_dispatch", false}};
                if (!guard && !local && body->profile_machine_leaf) {
                  const auto& machine = *body->profile_machine_leaf;
                  auto& table = profile_leaves.try_emplace(profile, LoadedDispatch::Scope::kLeaf).first->second;
                  // Share only the emitted text. The exact profile replay
                  // supplies its own binding, path proof and dispatch guard.
                  const bool shared = open.state_leaf && machine.body == facts.open_body;
                  const auto file = id + (shared ? StateFile(open).suffix : ".profile-machine.inc");
                  if (!table.IncludeLeaf(machine, file)) return fail("invalid_profile_machine_leaf");
                  if (!profile_entries.Record(machine.binding->entry, entries.size(), profile,
                                              "loaded_profile_leaves", table))
                    return fail("invalid_profile_destination");
                  if (loaded_entry == LoadedEntry::kNone) loaded_entry = LoadedEntry::kProfileOnly;
                  if (!shared && !Write(*output / file, machine.body)) return fail("write_profile_machine_leaf");
                  auto& state = proof["machine_state"];
                  DescribeLoadedLeaf(state, machine, file);
                  state["target_profile"] = profile;
                  state["requires"].push_back("supports_target_profile");
                  if (const auto reg = body->caller_saved_platform_register)
                    state["requires_caller_saved_platform_register"] = *reg;
                }
                if (calls) proof["targets"] = calls->targets;
                if (local) proof["requires_local_definitions"] = true;
                if (const auto reg = body->caller_saved_platform_register)
                  proof["requires_caller_saved_platform_register"] = *reg;
                if (guard) {
                  proof["entry"] = "checked_" + id;
                  proof["on_false"] = "stop_with_actual_state";
                  describe_return_guard(proof["requires_checked_return"], guard->general, guard->vector_low64);
                }
              }
              if (body->requires_local_definitions) {
                view["requires_local_definitions"] = true;
                header += "// Assumes all preemptible targets in the call chain use this image's definitions.\n";
              }
              if (const auto reg = body->caller_saved_platform_register) {
                view["requires_caller_saved_platform_register"] = *reg;
                header += "// Assumes register " + std::to_string(*reg) +
                          " is caller-saved throughout the call chain.\n";
              }
              if (guard) {
                describe_return_guard(view["requires_checked_return"], guard->general, guard->vector_low64);
                header += "// Continue only if the return check succeeds. Do not resume on false.\n";
              }
              DescribeBoundaries(view, backend, f.start, body->stops, body->jumps);
              if (body->environment_boundary) {
                view["environment_boundary"] = EnvironmentBoundary();
                header += "// Only sequential environment resumption continues, with unconstrained state.\n";
              }
              if (body->incomplete_continuation) {
                view["continuation"] = "bounded_paths";
                header += "// Sequential execution stops at the end of the decoded range.\n";
              }
              if (body->no_local_exit) {
                view["continuation"] = "no_local_exit";
                header += "// Normal edges stay inside this range. Faults and abnormal transfers remain possible.\n";
              }
              if (body->omits_handlers) {
                view["exception_boundary"] = ExceptionBoundary();
                header += "// Stop on throw or fault. Exception handlers are not projected.\n";
              }
              if (const auto& terminal = body->nonreturning_call) {
                auto& condition = view["requires_no_normal_return"];
                condition = {{"byte_offset", terminal->offset}, {"binding_verified", false}};
                const auto& chain = terminal->local_chain;
                if (chain && std::holds_alternative<RequiredChain::Branches>(chain->declaration)) {
                  DescribeRequiredBranches(required_branches, condition["local_chain"], *chain,
                                           description.module->name);
                  header += "// Normal paths only. Assumes no normal reply at every declaration in the branches of function_" +
                            std::to_string(chain->EntryFunction()) + ".\n";
                  if (chain->exception_boundaries)
                    header += "// Stop on throw or fault in the local chain. Handler continuations are unknown.\n";
                  header += "// Assumes the local call at +";
                } else if (chain) {
                  auto& endpoint = condition["local_chain"];
                  const auto function = "function_" + std::to_string(chain->endpoint_function);
                  endpoint = {{"hops", chain->hops}, {"endpoint_function", function},
                              {"normal_paths_only", true}};
                  DescribeRequiredPath(required_steps, endpoint, *chain);
                  if (chain->exception_boundaries)
                    header += "// Stop on throw or fault in the local chain. Handler continuations are unknown.\n";
                  if (chain->local_tail_hops) endpoint["local_tail_hops"] = chain->local_tail_hops;
                  if (chain->assumed_local_bindings)
                    endpoint["assumed_local_bindings"] = chain->assumed_local_bindings;
                  const auto& symbol = std::get<RequiredChain::Symbol>(chain->declaration);
                  header += "// Normal paths only. Assumes no normal reply at ";
                  if (chain->alternatives.empty()) {
                    endpoint["endpoint_offset"] = chain->endpoint_offset;
                    if (chain->endpoint_tail) endpoint["endpoint_tail"] = true;
                    DescribeRequiredSymbol(endpoint, symbol, description.module->name);
                    header += function + " +" + std::to_string(chain->endpoint_offset);
                  } else {
                    endpoint["endpoint_set"] = function;
                    if (!required_sets.contains(function)) {
                      auto& sites = required_sets[function] = Json::array();
                      const auto append = [&](std::size_t offset, bool tail, const auto& declaration) {
                        Json site{{"byte_offset", offset}, {"tail", tail}};
                        DescribeRequiredSymbol(site, declaration, description.module->name);
                        sites.push_back(std::move(site));
                      };
                      append(chain->endpoint_offset, chain->endpoint_tail, symbol);
                      for (const auto& other : chain->alternatives)
                        append(other.offset, other.tail, other.symbol);
                    }
                    header += "any of " + std::to_string(1 + chain->alternatives.size()) +
                              " alternative calls in " + function;
                  }
                  header += " after " + std::to_string(chain->hops) +
                            " local call(s).\n// Assumes the local call at +";
                } else if (const auto& slot = terminal->loaded_import) {
                  condition["requires_loaded_import"] = DescribeSlotImport(
                      slot->declaration.get(), {slot->address, slot->bias_alignment});
                  header += "// Assumes load bias is a multiple of " + std::to_string(slot->bias_alignment) +
                            " and the loaded word at linked slot " + std::to_string(slot->address) +
                            " selects the declared import. Slot contents are unknown.\n"
                            "// Assumes the indirect call at +";
                } else if (terminal->definition) {
                  condition["definition"] = DescribeSymbol(*terminal->definition);
                  condition["soname"] = description.module->name;
                  header += "// Assumes the call to the versioned definition at +";
                } else {
                  header += "// Assumes the imported call at +";
                }
                header += std::to_string(terminal->offset) +
                          " never returns normally. A normal reply violates this assumption.\n";
              }
              if (body->unverified_linkage) view["linkage"] = "unverified";
              if (body->inferred_ranges) view["inferred_ranges"] = true;
              if (!body->extensions.empty()) {
                view["observed_extensions"] = body->extensions;
                if (body->suggested_profile) view["suggested_target_profile"] = *body->suggested_profile;
                profile_entries.Observe(backend, failure, open, *body, f, entries.size());
                view["profile_origin"] = "reachable_instructions";
              }
              DescribeAddressInputs(view, "entry_bases", body->addresses.bases, &body->addresses);
              if (body->calls.empty()) {
                if (!Write(*output / path, header + body->text)) return fail("write_conditional_body");
              } else {
                const auto slots = DescribeBaseLoads(view, body->target_base_loads, f.start, backend,
                                                     body->unverified_linkage ? nullptr : description.module,
                                                     body->target_base_selections);
                auto& calls = view["calls"] = Json::array();
                for (const auto& call : body->calls) calls.push_back(describe_call(f, call, slots));
                if (body->call_blocker) view["call_blocker"] = DescribeCallSite(*body->call_blocker);
                std::ofstream out(*output / path, std::ios::binary);
                out << header;
                WriteBaseLoads(out, view);
                if (!WriteProjection({texts, f.start, procedure_entries, &procedure_prefixes.Records()}, out, nullptr, view, {}, calls, body->text, body->inputs,
                                     body->positions, {})) return fail("conditional_call_projection");
                out.close();
                if (!out) return fail("write_conditional_body");
              }
              ++conditional;
            }
            if (facts.HasReading()) {
              const auto path = id + ".reading.txt";
              row["reading"] = {{"path", path}, {"executable", false},
                                {"effects", "unknown"}, {"continuation", "normal_return_only"}};
              // Only annotations allocate objects. Preserve the original
              // occurrence index even for multiple calls to one target.
              row["reading"]["calls"] = Json(summary.decoded ? summary.calls.size() : 0, nullptr);
              DescribeAddressInputs(row["reading"], "entry_bases", facts.reading_addresses.bases,
                                    &facts.reading_addresses);
              if (summary.calls.empty())
                row["reading"]["continuation"] = summary.incomplete_continuation
                    ? "bounded_paths" : "machine_return";
              if (const auto& window = facts.reading_window) {
                auto& view = row["reading"];
                auto& extent = view["entry_window"];
                extent = {{"bytes", window->bytes}, {"scope", "entry_only"}};
                if (window->jump) {
                  view["continuation"] = "direct_jump";
                  extent["target_va"] = window->jump->value;
                  extent["address_domain"] = window->image_relative ? "image" : "fixed";
                }
              }
              if (summary.reading_environment_boundary ||
                  (facts.reading_window && facts.reading_window->environment_boundary))
                row["reading"]["environment_boundary"] = EnvironmentBoundary();
              if (summary.reading_no_local_exit)
                row["reading"]["continuation"] = "no_local_exit";
              else if (summary.reading_environment_boundary && summary.incomplete_continuation)
                row["reading"]["continuation"] = "bounded_paths";
              if (summary.reading_omits_handlers) {
                if (!DescribeReadingExceptions(row["reading"], f, facts, id, *output, backend,
                                               procedure_entries, &procedure_prefixes, {&links, entries.size()},
                                               &handler_definitions))
                  return fail("write_exception_selection");
              }
              if (summary.incomplete_continuation) {
                row["reading"]["incomplete_before"] = f.code.size();
                DescribeLanding(row["reading"], "resume_location", backend, f.start, f.code.size(), 0);
              }
              DescribeBoundaries(row["reading"], backend, f.start, facts.reading_stops, facts.reading_jumps);
            }
            if (failure.call_origin) {
              const auto& origin = *failure.call_origin;
              row["indirect_call_origin"] = {
                  {"target_register", origin.target_register},
                  {"target_entry_register", origin.entry_register},
                  {"requires_abi_normal_returns", true}};
            }
            if (failure.reason == "unmodeled_exception_handler" && f.exceptions)
              DescribeHandler(row, *f.exceptions, failure.offset);
            row["byte_offset"] = failure.offset;
            row["stage"] = static_cast<unsigned>(failure.stage);
            if (failure.reason == "unproven_register_target")
              continuations.AwaitDispatch(entries.size());
            // A failure beyond a transfer says nothing about its prefix.
            // A rejected range may have an independently validated entry
            // window. Only the backend can authorize that projection.
            if (failure.stage != artifact::Stage::kFormat &&
                (failure.stage != artifact::Stage::kRange || !f.refusal.empty())) {
              auto region = std::move(facts.prepared_entry);
              if (!region && !facts.reading_window &&
                  (facts.reading_jumps.empty() || !summary.calls.empty()))
                region = backend.RecoverEntry(entries.size());
              const std::span<const artifact::EntryStop> stops = region ? std::span(region->stops)
                                                                       : std::span<artifact::EntryStop>{};
              auto site = artifact::BindCallbackSite(summary, failure, stops, facts.frame_callback_candidate);
              if (!site && !f.exceptions && !facts.reading_window)
                site = artifact::BindJumpCallback(summary, failure, stops);
              if (site) {
                if (site->scope == artifact::CallbackSite::Scope::kBeforeResumption)
                  row.at("indirect_call_origin").at("requires_abi_normal_returns") = false;
                callback_inputs.emplace(entries.size(), *site);
                if (!facts.additional_callbacks.empty())
                  additional_inputs.emplace(entries.size(), std::move(facts.additional_callbacks));
                const bool isolated = site->scope == artifact::CallbackSite::Scope::kIsolatedFrame;
                if (isolated || site->scope == artifact::CallbackSite::Scope::kPreservedFrame)
                  row["frame_callback_candidate"] = {{"byte_offset", site->request.offset},
                      {"target_register", site->request.target_register}, {"argument", site->argument},
                      {"requires_frame_preservation", true}, {"requires_abi_normal_returns", true},
                      {"diagnostic_only", true}};
                if (isolated) row["frame_callback_candidate"]["requires_disjoint_field_stores"] = true;
              }
              if (region) {
                const auto path = id + ".entry.inc";
                std::string header =
                    "// Incomplete entry region. Stop offsets are relative to the function.\n";
                const bool window = failure.stage == artifact::Stage::kRange;
                header.reserve(header.size() + region->text.size());
                if (window) header += "// Overlapping extents. Transfers below are not executed.\n";
                auto offsets = Json::array();
                auto transfers = Json::array();
                auto& entry = row["entry_region"];
                entry = {{"path", path}, {"instructions", region->instructions}};
                std::string source_header;
                const auto history = DescribeEntrySources(
                    entry, source_header, region->target_sources, region->prior_loads, f.start, backend,
                    description.module, region->stops, procedure_entries,
                    {window ? nullptr : &links, entries.size(), 0}, window);
                // Both collections are in physical order. The reference
                // stays local to this entry and never enters call binding.
                std::size_t call_index = 0;
                for (const auto& stop : region->stops) {
                  offsets.push_back(stop.offset);
                  if (const auto* supervisor = std::get_if<artifact::SupervisorDestination>(&stop.destination)) {
                    Json item{{"byte_offset", stop.offset}, {"kind", "supervisor_call"},
                              {"immediate", supervisor->immediate}};
                    if (supervisor->service) item["service_number"] = *supervisor->service;
                    if (window)
                      header += "// +" + std::to_string(stop.offset) + " supervisor call " +
                                std::to_string(supervisor->immediate) + "\n";
                    transfers.push_back(std::move(item));
                    continue;
                  }
                  const bool call = stop.kind == artifact::EntryStop::Kind::kCall;
                  if (window)
                    header += "// +" + std::to_string(stop.offset) + (call ? " call" : " jump");
                  Json item{{"byte_offset", stop.offset}, {"kind", call ? "call" : "jump"}};
                  if (auto* direct = std::get_if<artifact::RelativeDestination>(&stop.destination)) {
                    item["displacement"] = direct->displacement;
                    if (direct->address) {
                      item["target_va"] = direct->address->value;
                      if (window) header += " to linked VA " + std::to_string(direct->address->value);
                    }
                  } else {
                    const auto& reg = std::get<artifact::RegisterDestination>(stop.destination);
                    // A call already owns its summary site. Entry jumps are
                    // stops, not evidence that a callee will be entered.
                    const ProviderLinks::Site site{call || window ? nullptr : &links, entries.size(),
                                                   stop.offset, ProviderLinks::Transfer::kJump};
                    const auto base_slot = DescribeRegisterStop(
                        backend, item, header, stop, reg, f.start, description, procedure_entries, window, history, site);
                    if (reg.relative_target) {
                      const auto& target = *reg.relative_target;
                      auto& relative = item.at("relative_target");
                      if (!window) {
                        if (auto view = artifact::RelativeTableView::From(backend, f.start, target)) {
                          const auto [it, fresh] = relative_ids.try_emplace(view->key, relative_tables.size());
                          if (fresh) relative_tables.push_back({*view, {}});
                          auto& group = relative_tables[it->second];
                          if (view->upper > group.view.upper) group.view = *view;
                          group.sites.push_back({entries.size(), stop.offset, reg.number, view->upper});
                          relative["table"] = it->second;
                        }
                      }
                    } else if (reg.load) {
                      const auto& load = *reg.load;
                      auto& origin = item.at("target_load");
                      if (call && !window && summary.decoded) {
                        while (call_index < summary.calls.size() && summary.calls[call_index].offset < stop.offset)
                          ++call_index;
                        if (call_index < summary.calls.size() && summary.calls[call_index].MatchesEntryLoad(stop))
                          row.at("call_summary").at("calls").at(call_index)["entry_transfer"] = transfers.size();
                      }
                      auto key = artifact::DispatchTableKey::From(f.start, load);
                      auto examined = load.index_upper;
                      if (!key && base_slot && !window) {
                        if (auto view = artifact::DispatchTableObservation::From(
                                base_slot->coordinate, load, base_slot->object_bytes)) {
                          key = view->key;
                          examined = view->upper;
                        }
                      }
                      if (key) {
                        const bool candidate = !load.table_base;
                        const auto [it, fresh] = dispatch_ids.try_emplace(
                            *key, TableGroup{dispatch_tables.size(), {}, {}, {}});
                        auto& [group, upper, jump_upper, restored] = it->second;
                        if (key->bias_alignment && examined && !window &&
                            *examined <= (UINT64_MAX - key->address) / key->stride) {
                          upper = std::max(upper, examined);
                          if (!call && !reg.authenticated) {
                            jump_upper = std::max(jump_upper, examined);
                            if (reg.frame == artifact::ExitFrame::kRestored && !f.exceptions)
                              restored.push_back({entries.size(), stop.offset, reg.number, *examined});
                          }
                        }
                        if (fresh) {
                          Json table{{"stride", key->stride}, {"exhaustive", false}};
                          if (key->bias_alignment) {
                            table["linked_base_va"] = key->address;
                            table["requires_bias_multiple_of"] = key->bias_alignment;
                          } else {
                            table["absolute_base"] = key->address;
                          }
                          dispatch_tables.push_back(std::move(table));
                        }
                        const bool tail = stop.kind == artifact::EntryStop::Kind::kJump &&
                            !reg.authenticated && reg.frame == artifact::ExitFrame::kRestored &&
                            // Other stops can be independent direct calls. The
                            // backend must bind every reachable transfer before export.
                            !f.exceptions && failure.offset == stop.offset &&
                            failure.reason == "unproven_register_target";
                        if (!window && !key->bias_alignment && key->stride == 8 &&
                            !callback_inputs.contains(entries.size()) &&
                            (tail || (call && artifact::IsOpenTableCall(summary, stop))))
                          table_calls.push_back({entries.size(), group, {stop.offset, reg.number, tail},
                                                 key->address, load.index_upper});
                        if (candidate && base_slot->object_bytes) {
                          origin["object_dispatch_table"] = group;
                          origin["object_index_upper_examined"] = *examined;
                          header += ", local object candidate through index " + std::to_string(*examined);
                        } else {
                          origin[candidate ? "initial_dispatch_table" : "dispatch_table"] = group;
                          if (candidate) header += ", candidate from initial data";
                        }
                        header += ", dispatch table #";
                        header += std::to_string(group);
                      }
                      if (!window) header += "\n";
                    }
                  }
                  if (window) header += "\n";
                  transfers.push_back(std::move(item));
                }
                if (!window) {
                  const auto plan = artifact::EntryJumpPlan::From(f, entries.size(), *region,
                                                                  description.module, procedure_entries);
                  entry_jumps.Observe(entries.size(), *region, plan, transfers);
                }
                entry["stop_offsets"] = std::move(offsets);
                entry["transfers"] = std::move(transfers);
                header += source_header;
                header += region->text;
                if (!Write(*output / path, header)) return fail("write_entry_region");
                prefix_eligible[entries.size()] = !window && !f.exceptions && region->stops_or_faults_only;
                if (window) row["entry_region"]["scope"] = "entry_window";
                DescribeMappings(row["entry_region"], region->mapping_requests);
                if (!window)
                  mappings.Observe(entries.size(), artifact::MappingEffects::Scope::kEntryRegion,
                                   region->mapping_requests);
                if (!window && region->stop_statement.end && !row.contains("checked_return")) {
                  if (auto guard = backend.RenderRegionReturn(entries.size(), std::move(*region))) {
                    if (!write_checked(entries.size(), row, *guard)) return fail("write_checked_return");
                    continuations.ObserveChecked(entries.size());
                  }
                }
                ++regions;
              }
            }
          }
          loaded_entries[entries.size()] = loaded_entry;
          const auto index = entries.size();
          entries.push_back(std::move(row));
          if (facts.HasReading()) {
            auto ready = index;
            ReadingBody body{index, std::move(facts.reading), std::move(facts.reading_inputs),
                             std::move(facts.reading_positions), std::move(facts.reading_stack_writes),
                             std::move(facts.candidate_handlers), std::move(definitions),
                             std::move(handler_definitions)};
            const auto wait_for_targets = [&](const auto& positions, const ImageReferences& images) {
              for (const auto& site : positions) {
                if (site.local_entry != SIZE_MAX) ready = std::max(ready, site.local_entry);
                if (site.call_index < images.size() && images[site.call_index] != SIZE_MAX)
                  ready = std::max(ready, images[site.call_index]);
              }
            };
            wait_for_targets(body.positions, body.definitions);
            if (body.handlers) wait_for_targets(body.handlers->positions, body.handler_definitions);
            if (ready >= functions.size()) return fail("invalid_reading_target");
            // Only these bodies depend on observations from later callers.
            if (callback_inputs.contains(index)) callback_bodies.push_back(std::move(body));
            else if (ready > index) waiting.emplace(ready, std::move(body));
            else if (!WriteReading(texts, procedure_entries, functions, *output, entries, body, mappings, procedure_prefixes.Records())) return fail("write_reading_body");
          }
          while (!waiting.empty() && waiting.begin()->first == index) {
            if (!WriteReading(texts, procedure_entries, functions, *output, entries, waiting.begin()->second, mappings, procedure_prefixes.Records())) return fail("write_reading_body");
            waiting.erase(waiting.begin());
          }
        }
        if (!waiting.empty()) return fail("invalid_reading_target");
        const artifact::CheckedContinuations::Emit emit_checked =
            [&](std::size_t index, const artifact::CheckedSource& checked) {
              return write_checked(index, entries.at(index), checked);
            };
        if (!continuations.Prepare(backend, emit_checked))
          return fail("write_checked_return");
        const auto checked_entries = continuations.DispatchEntries();
        std::vector<std::size_t> published_dispatch;
        std::map<std::uint64_t, std::vector<std::size_t>> observed_tables;
        auto callback_tables = Json::array();
        const auto observe_table = [&](artifact::VirtualAddress table) -> std::span<const std::size_t> {
          auto [it, fresh] = observed_tables.try_emplace(table.value);
          auto& targets = it->second;
          if (fresh) {
            targets = backend.InitialFunctionTable(table);
            if (!targets.empty()) {
              auto ids = Json::array();
              for (const auto target : targets) ids.push_back(entries.at(target).at("id"));
              callback_tables.push_back({{"base_va", table.value},
                  {"stride", 8}, {"initial_targets", std::move(ids)}});
            }
          }
          return targets;
        };
        const auto write_dispatch = [&](std::size_t receiver, artifact::GuardedDispatch& body) {
          const auto path = "function_" + std::to_string(receiver) + ".dispatch.inc";
          if (!Write(*output / path, "// Partial body. Unknown targets stop before the call.\n" +
                                         body.text))
            return false;
          const auto describe_site = [&](const auto& group, std::span<const artifact::DispatchTarget> arms) {
            Json targets = Json::array();
            for (const auto& target : arms) {
              targets.push_back({{"function", target.function}, {"address", target.address},
                                 {"on_match", DescribeGuarantees(target.on_match)}});
              if (target.checked_return)
                targets.back()["checked_entry"] = entries.at(target.function).at("checked_return").at("entry");
            }
            Json site = {{"offset", group.offset}, {"target_register", group.target_register},
                         {"targets", std::move(targets)}, {"exhaustive", body.exhaustive},
                         {"matched_target_guarantees", DescribeGuarantees(group.on_match)}};
            if (!body.exhaustive) site["unknown_target"] = "incomplete_before";
            return site;
          };
          auto& dispatch = entries.at(receiver)["guarded_dispatch"];
          dispatch = describe_site(body, body.targets);
          dispatch["path"] = path;
          if (body.tail) dispatch["tail"] = true;
          for (std::size_t i = 0; i < body.additional_sites.size(); ++i)
            dispatch["additional_sites"].push_back(describe_site(body.additional_sites[i], body.AdditionalTargets(i)));
          if (body.checked_registers) {
            dispatch["invalid_return"] = "incomplete_return";
            dispatch["check_sp"] = true;
            for (const auto id : body.checked_dependencies)
              dispatch["checked_dependencies"].push_back(entries.at(id).at("checked_return").at("entry"));
            for (auto mask = body.checked_registers; mask; mask &= mask - 1)
              dispatch["checked_registers"].push_back(std::countr_zero(mask));
            for (auto mask = body.checked_vector_low64; mask; mask &= mask - 1)
              dispatch["checked_vector_low64"].push_back(std::countr_zero(mask));
          }
          // Dispatch always binds against the frozen first-stage adapter set.
          // A newly guarded receiver cannot justify itself or a peer.
          auto& row = entries.at(receiver);
          if (row.value("refused", "") == "unproven_register_target" && !row.contains("checked_return")) {
            if (auto checked = backend.RenderDispatchReturn(receiver, std::move(body))) {
              if (!emit_checked(receiver, *checked)) return false;
              published_dispatch.push_back(receiver);
            }
          }
          return true;
        };
        // A file offset table never supplies a callable pointer. Resolve
        // physical locations with the same guarded lookup as pointer tables.
        std::map<std::size_t, LocalJumps> local_jumps;
        auto relative_groups = Json::array();
        for (std::size_t id = 0; id < relative_tables.size(); ++id) {
          const auto& [view, sites] = relative_tables[id];
          const auto& key = view.key;
          Json table{{"linked_base_va", key.address}, {"destination_base_va", key.destination_base},
                     {"requires_bias_multiple_of", key.bias_alignment}, {"stride", key.stride},
                     {"bits", key.bits}, {"signed", key.sign}, {"shift", key.shift},
                     {"index_upper_examined", view.upper}, {"exhaustive", false}};
          if (key.subtract) table["subtract"] = true;
          auto& slots = table["initial_code_slots"] = Json::array();
          JumpLandings landings;
          for (std::uint64_t i = 0; i <= view.upper; ++i) {
            const auto element = view.Element(i);
            if (!element) return fail("relative_table_extent");
            const auto destination = key.Destination(*element);
            if (!destination || !landings.Include(backend, {i, *destination})) continue;
            slots.push_back({{"index", i}, {"element", *element}, {"linked_target_va", destination->value}});
          }
          const auto name = "relative_jump_table_" + std::to_string(id);
          auto source = landings.Render(name, key.bias_alignment, table);
          if (!source.empty()) {
            const auto path = name + ".inc";
            source += JumpLandings::SiteLookup(name, sites);
            landings.CollectLocal(id, sites, local_jumps);
            if (!Write(*output / path, source)) return fail("write_relative_jump_table");
            table["jump_lookup"] = {{"path", path}, {"miss", "unknown"},
                                    {"site_entry", name + "_at"}, {"sources", sites.size()},
                                    {"input", "loaded_target"}, {"executes_transfer", false}};
          }
          relative_groups.push_back(std::move(table));
        }
        for (const auto& [function, jumps] : local_jumps) {
          if (jumps.offsets.empty()) continue;
          const std::vector<std::size_t> offsets(jumps.offsets.begin(), jumps.offsets.end());
          auto region = backend.RecoverJumpRegion(function, offsets);
          if (!region) continue;
          const auto path = "function_" + std::to_string(function) + ".jump.inc";
          std::ostringstream notes;
          entries.at(function)["relative_continuation"] = {
              {"path", path}, {"offsets", offsets}, {"instructions", region->instructions},
              {"stops", region->stops}, {"exhaustive", false}};
          DescribeBoundaries(entries.at(function)["relative_continuation"], backend,
                             functions[function].start, region->decode_stops, {});
          for (const auto& jump : region->register_jumps) {
            Json site{{"byte_offset", jump.offset}, {"target_register", jump.target_register}};
            if (auto it = jumps.site_tables.find(jump.offset); it != jumps.site_tables.end())
              site["table"] = it->second;
            entries.at(function)["relative_continuation"]["register_jumps"].push_back(std::move(site));
          }
          if (!region->requests.empty()) {
            auto& continuation = entries.at(function)["relative_continuation"];
            const auto slots = DescribeBaseLoads(continuation, region->target_base_loads, functions[function].start, backend,
                              description.module);
            WriteBaseJoins(notes, continuation, region->target_base_joins);
            WriteBaseLoads(notes, continuation);
            auto remaining = std::span<const artifact::ReadingInput>(region->inputs);
            auto states = std::span<const artifact::JumpRegion::TargetState>(region->target_states);
            for (const auto& call : region->requests) {
              std::size_t count = 0;
              while (count < remaining.size() && remaining[count].call_offset == call.offset) ++count;
              const auto inputs = remaining.first(count);
              remaining = remaining.subspan(count);
              auto request = describe_call(functions[function], call, slots);
              request["image_relative"] = call.image_relative;
              if (call.address) DescribeLanding(request, "target_location", backend, *call.address);
              // Preserve the actual call operand in the body. Even an exact
              // address can be a veneer with an unknown runtime provider.
              const auto declaration = DeclarationOf(request);
              const auto* target = call.function ? &entries.at(*call.function) : nullptr;
              const EntryAddressUses uses(target);
              if (call.function || declaration != DeclarationKind::kNone) {
                notes << "// +" << call.offset << (call.tail ? " jump " : " call ");
                if (call.function) {
                  notes << "function_" << *call.function;
                  if (const auto name = request.find("entry_symbol"); name != request.end())
                    notes << ' ' << name->dump(-1, ' ', true, Json::error_handler_t::replace) << SpellingNote(request);
                  // Only the destination owns this interface. The region
                  // proves its own writers independently of the ordinary entry.
                  Json projection;
                  std::string observations;
                  const auto arguments = ReadingArguments({texts, functions[function].start, procedure_entries}, request, projection,
                                                          *target, uses, inputs, observations);
                  if (!arguments.empty()) {
                    notes << arguments << " on normal return -> ";
                    const auto& key = projection.at("entry_interface").get_ref<const std::string&>();
                    WriteRegisterResult(notes, target->at(key));
                    notes << observations;
                    request["projection"] = std::move(projection);
                  }
                } else if (declaration == DeclarationKind::kUnnamedImport) {
                  notes << "unnamed import (runtime implementation unknown)";
                } else {
                  WriteDeclaration(notes, request, declaration);
                }
                notes << '\n';
              }
              if (const auto load = request.find("target_load"); load != request.end()) {
                notes << "// +" << call.offset << " call via reg" << request.at("target_register") << ", ";
                WriteTargetLoad(notes, request, *load);
                notes << '\n';
              } else if (!states.empty() && states.front().call_offset == call.offset) {
                const auto& state = states.front().source;
                using Kind = artifact::ReadingCall::BaseSource::Kind;
                if (!call.target_register) return fail("inconsistent_jump_target_state");
                auto& observation = request["target_observation"];
                observation["register"] = *call.target_register;
                if (state.reg != *call.target_register) observation["source_register"] = state.reg;
                notes << "// +" << call.offset << " call via reg" << *call.target_register
                      << ", target from reg" << static_cast<unsigned>(state.reg);
                if (state.kind == Kind::kNormalResponse) {
                  observation["evaluation"] = "normal_return";
                  observation["definition_offset"] = state.offset;
                  notes << " after normal response at +" << state.offset;
                } else if (state.kind == Kind::kLanding) {
                  observation["evaluation"] = "landing";
                  notes << " at latest landing";
                } else if (state.kind == Kind::kLatestResponse) {
                  observation["evaluation"] = "latest_normal_return";
                  notes << " after latest normal response";
                } else if (state.kind == Kind::kLandingOrResponse) {
                  observation["evaluation"] = "landing_or_normal_return";
                  notes << " at latest landing or normal response";
                } else {
                  return fail("inconsistent_jump_target_state");
                }
                notes << " (runtime value unknown)\n";
                states = states.subspan(1);
              }
              if (!inputs.empty() && !request.contains("projection")) {
                // No shared stack snapshot is established across landings.
                StackViews views;
                std::string declarations;
                Json observation;
                const auto state = ReadingState({texts, functions[function].start, procedure_entries}, request, observation, inputs, uses.Registers(),
                                                declaration != DeclarationKind::kNone,
                                                views, 0, declarations);
                if (!state.empty()) {
                  notes << "// +" << call.offset << " pre-transfer state only: " << state << '\n';
                  request["pre_transfer_values"] = std::move(observation.at("pre_transfer_values"));
                }
              }
              if (call.tail) {
                continuation["jumps"].push_back(std::move(request));
              } else {
                request["resume_offset"] = call.offset + 4;
                if (region->resume_outside && &call == &region->requests.back())
                  request["resume_outside"] = true;
                continuation["calls"].push_back(std::move(request));
              }
            }
            if (!remaining.empty() || !states.empty()) return fail("inconsistent_jump_inputs");
          }
          if (!Write(*output / path, std::move(notes).str() + jumps.Guard(function) + region->text))
            return fail("write_relative_continuation");
        }
        // Function IDs are now available. Reuse callback observations,
        // including negative lookups. Never publish them as proven calls.
        for (auto& [key, demand] : dispatch_ids) {
          const auto group = demand.id;
          if (key.bias_alignment) {
            if (!demand.upper) continue;
            auto& table = dispatch_tables[group];
            JumpLandings landings;
            if (const auto* module = description.module) {
              using Declaration = artifact::DispatchTableKey::Declaration;
              key.VisitDeclarations(*module, *demand.upper, [&](std::uint64_t index, Declaration kind, std::size_t id) {
                if (kind == Declaration::kDefinition) {
                  table["definition_slots"].push_back({{"index", index}, {"pointer_definition", id}});
                  // A local definition is a candidate physical location.
                  // Interposition prevents treating it as initial contents.
                  if (demand.jump_upper && index <= *demand.jump_upper)
                    landings.Include(backend, {index, module->pointer_definitions[id].definition});
                } else {
                  table["import_slots"].push_back({{"index", index}, {"import_write", id}});
                }
              });
            }
            const auto slots = backend.InitialCodeSlots({key.address}, key.stride, *demand.upper);
            if (slots.empty() && !table.contains("definition_slots") && !table.contains("import_slots")) continue;
            table["index_upper_examined"] = *demand.upper;
            if (!slots.empty()) {
              auto& observations = table["initial_code_slots"];
              for (const auto& slot : slots) {
                observations.push_back({{"index", slot.index}, {"linked_target_va", slot.target.value}});
                if (demand.jump_upper && slot.index <= *demand.jump_upper)
                  landings.Include(backend, slot);
              }
            }
            if (!landings.Empty()) {
              const auto path = "jump_table_" + std::to_string(group) + ".inc";
              auto source = landings.Render("jump_table_" + std::to_string(group),
                                            key.bias_alignment, table);
              if (!source.empty()) {
                landings.FilterHandoffs(demand.restored);
                if (!demand.restored.empty()) {
                  source += JumpLandings::Handoff(group, demand.restored);
                  source += landings.LoadedHandoff(group, demand.restored, loaded_entries, table);
                  table["entry_handoff"] = {{"sources", demand.restored.size()},
                      {"requires", "verified_entry_prefix"}, {"executes_transfer", false},
                      {"match", "other_physical_entry"}, {"miss", "unknown"}};
                  table["entry_follow"] = {{"entry", "jump_table_" + std::to_string(group) + "_follow"},
                      {"start", "verified_entry_stop"}, {"advance", "host_branch_and_prefix"},
                      {"scope", "same_image_and_table"}, {"termination", "unproved"}};
                  const auto prefixes = landings.Prefixes(demand.restored, prefix_eligible);
                  if (!prefixes.empty()) {
                    const auto include = "jump_table_" + std::to_string(group) + ".prefixes.inc";
                    if (!Write(*output / include, prefixes)) return fail("write_jump_prefixes");
                    table["entry_follow"]["prefix_cases"] = include;
                  }
                }
                if (!Write(*output / path, source)) return fail("write_jump_table");
                table["jump_lookup"] = {{"path", path}, {"miss", "unknown"},
                                        {"input", "loaded_target"}, {"executes_transfer", false}};
              }
            }
            continue;
          }
          if (key.stride != 8) continue;
          if (!observe_table({key.address}).empty())
            dispatch_tables[group]["initial_callback_table_va"] = key.address;
        }
        for (const auto& site : table_calls) {
          auto targets = observe_table({site.address});
          // Restrict file observations to this site's index domain. Do not
          // enumerate the domain or use its size to read past the object.
          if (site.upper && *site.upper < targets.size())
            targets = targets.first(static_cast<std::size_t>(*site.upper) + 1);
          if (targets.empty()) continue;
          auto body = backend.RecoverDispatch(site.receiver, targets, checked_entries, {},
                                              site.request.TailBoundary());
          if (!body || !site.request.Accepts(*body)) continue;
          if (!backend.ValidateDispatch(site.request, *body, site.receiver, targets, checked_entries))
            return fail("invalid_table_dispatch");
          if (!write_dispatch(site.receiver, *body)) return fail("write_guarded_dispatch");
          entries.at(site.receiver)["guarded_dispatch"]["dispatch_table"] = site.group;
        }
        if (callback_inputs.empty()) function_arguments.clear();
        const artifact::CallbackForwarding forwarding(function_arguments);
        for (const auto& argument : function_arguments) {
          if (std::holds_alternative<artifact::ForwardedInput>(argument.candidate)) continue;
          const auto input = callback_inputs.find(argument.callee);
          if (input == callback_inputs.end() || input->second.argument != argument.slot) continue;
          Json evidence{{"caller", entries.at(argument.caller).at("id")},
                        {"byte_offset", argument.offset}, {"argument", argument.slot},
                        {"requires_abi_normal_returns", true},
                        {"basis", argument.file_slot ? "file_initial_value" : "register_value"}};
          DescribeCallbackFrame(evidence, input->second.scope);
          if (const auto* table = std::get_if<artifact::VirtualAddress>(&argument.candidate)) {
            const auto targets = observe_table(*table);
            if (targets.empty()) continue;
            callbacks.IncludeTable(argument.callee, *table, targets);
            evidence["basis"] = "indexed_file_table";
            evidence["table_va"] = table->value;
            entries.at(argument.callee)["callback_table_uses"].push_back(std::move(evidence));
            continue;
          }
          const auto target = std::get<std::size_t>(argument.candidate);
          callbacks.Include(argument.callee, target);
          evidence["candidate"] = entries.at(target).at("id");
          if (argument.file_slot) evidence["slot_va"] = *argument.file_slot;
          entries.at(argument.callee)["callback_candidates"].push_back(std::move(evidence));
        }
        for (const auto& [receiver, site] : callback_inputs) {
          auto& row = entries.at(receiver);
          auto candidates = callbacks.Take(receiver);
          const auto summary = callbacks.For(candidates);
          artifact::CallbackCandidates forwarded;
          forwarding.Trace(receiver, site.argument, [&](const auto& seed, const auto& chain) {
            Json path = Json::array();
            for (const auto* hop : chain) {
              const auto input = std::get<artifact::ForwardedInput>(hop->candidate);
              path.push_back({{"caller", entries.at(hop->caller).at("id")},
                              {"byte_offset", hop->offset}, {"input", input.slot},
                              {"argument", hop->slot}, {"requires_frame_preservation", input.requires_frame_preservation}});
            }
            Json witness{{"caller", entries.at(seed.caller).at("id")}, {"byte_offset", seed.offset},
                         {"argument", seed.slot}, {"via", std::move(path)}};
            if (const auto* table = std::get_if<artifact::VirtualAddress>(&seed.candidate)) {
              const auto targets = observe_table(*table);
              if (targets.empty()) return;
              forwarded.IncludeTable(*table, targets);
              witness["table_va"] = table->value;
            } else {
              const auto target = std::get<std::size_t>(seed.candidate);
              forwarded.Include(target);
              witness["candidate"] = entries.at(target).at("id");
              if (seed.file_slot) witness["slot_va"] = *seed.file_slot;
            }
            auto& group = row["forwarded_callbacks"];
            if (group.is_null()) {
              group = {{"byte_offset", site.request.offset}, {"argument", site.argument},
                       {"origin_scope", site.OriginScope()},
                       {"requires_abi_normal_returns", true}};
              DescribeCallbackFrame(group, site.scope);
              if (site.index)
                row.at("call_summary").at("calls").at(*site.index)["forwarded_group"] = "forwarded_callbacks";
              else group["jump_candidate"] = true;
            }
            group["witnesses"].push_back(std::move(witness));
          });
          if (!forwarded.Functions().empty()) {
            DescribeCallbackProjection(row.at("forwarded_callbacks"), callbacks.For(forwarded));
            candidates.MergeGuardTargets(std::move(forwarded));
          }
          if (summary.targets) {
            Json item{{"argument", site.argument}, {"byte_offset", site.request.offset},
                      {"origin_scope", site.OriginScope()}};
            if (site.index)
              row.at("call_summary").at("calls").at(*site.index)["candidate_group"] = "callback_projection";
            else item["jump_candidate"] = true;
            DescribeCallbackProjection(item, summary);
            entries.at(receiver)["callback_projection"] = std::move(item);
          }
          // Both sequences follow function index order. A receiver without
          // a guard still owns a reading, so drain before the empty-set exit.
          if (!callback_bodies.empty() && callback_bodies.front().caller == receiver) {
            if (!WriteReading(texts, procedure_entries, functions, *output, entries, callback_bodies.front(), mappings, procedure_prefixes.Records()))
              return fail("write_reading_body");
            callback_bodies.pop_front();
          }
          // Forwarding and prefix evidence only nominate addresses. Recover
          // and check the body independently, even without a direct group.
          const auto& ids = candidates.Functions();
          if (ids.empty()) continue;
          const std::vector<std::size_t> targets(ids.begin(), ids.end());
          // Trace each distinct argument once. Sharing the same candidate
          // pool is permitted only for the same input, never just because
          // the decoder observed the same physical register twice.
          std::map<unsigned, std::vector<std::size_t>> pools;
          std::vector<artifact::DispatchProposal> proposals;
          const auto extra = additional_inputs.find(receiver);
          if (extra != additional_inputs.end()) {
            proposals.reserve(extra->second.size());
            for (const auto& input : extra->second) {
              const auto slot = input.origin.entry_register;
              std::span<const std::size_t> ids_for_site = targets;
              if (slot != site.argument) {
                auto [pool, fresh] = pools.try_emplace(slot);
                if (fresh) {
                  artifact::CallbackCandidates observed;
                  forwarding.Trace(receiver, slot, [&](const auto& seed, const auto&) {
                    if (const auto* table = std::get_if<artifact::VirtualAddress>(&seed.candidate))
                      observed.IncludeTable(*table, observe_table(*table));
                    else
                      observed.Include(std::get<std::size_t>(seed.candidate));
                  }, true);
                  const auto& functions = observed.Functions();
                  pool->second.assign(functions.begin(), functions.end());
                }
                ids_for_site = pool->second;
              }
              proposals.push_back({input.offset, input.origin.target_register, ids_for_site});
            }
          }
          auto body = backend.RecoverDispatch(receiver, targets, checked_entries, proposals,
                                              site.request.TailBoundary());
          if (body && site.request.Accepts(*body)) {
            if (!backend.ValidateDispatch(site.request, *body, receiver, targets, checked_entries, proposals))
              return fail("invalid_callback_dispatch");
            if (!write_dispatch(receiver, *body)) return fail("write_guarded_dispatch");
            for (std::size_t i = 0; i < proposals.size(); ++i) {
              const auto& input = extra->second[i];
              auto& emitted_site = row.at("guarded_dispatch").at("additional_sites").at(i);
              emitted_site["argument"] = input.origin.entry_register;
              emitted_site["origin_scope"] = input.requires_frame_preservation
                  ? "preserved_caller_frame" : "abi_normal_paths";
              if (input.requires_frame_preservation) {
                emitted_site["requires_frame_preservation"] = true;
                emitted_site["requires_abi_normal_returns"] = true;
              }
            }
          }
        }
        if (!callback_bodies.empty()) return fail("invalid_reading_target");
        if (!std::move(continuations).Finish(emit_checked, published_dispatch))
          return fail("write_checked_return");
        for (const auto& summary : std::move(return_uses).Finish()) {
          if (summary.target >= entries.size()) return fail("invalid_return_target");
          auto& entry = entries[summary.target];
          if (!entry.contains("source")) continue;
          entry["return_address_uses"] = DescribeReturnUses(summary);
          const auto view = backend.RenderReturnView(summary);
          if (!view.empty() &&
              !Write(*output / entry.at("source").get<std::string>(), view, std::ios::app))
            return fail("write_return_view");
        }
        Json profile_tables = Json::object();
        if (auto error = profile_entries.Publish(*factory, bytes, backend, *output, entries,
                                                 profile_tables, loaded_entries))
          return fail(error);
        // Evidence levels describe the strongest available representation.
        // Human readability and differential execution are separate metrics.
        Json levels = {{"strict", 0}, {"interface", 0}, {"conservative", 0},
                       {"partial", 0}, {"none", 0}};
        std::vector<RecoveryLabels> labels;
        labels.reserve(entries.size());
        for (std::size_t index = 0; index < entries.size(); ++index) {
          const auto& entry = entries.at(index);
          auto& counts = entry.contains("source") ? strict_entries : refused_entries;
          counts.Observe(loaded_entries[index]);
          const bool incomplete = entry.contains("reading") &&
              (entry.at("reading").contains("entry_window") ||
               entry.at("reading").contains("environment_boundary") ||
               entry.at("reading").contains("exception_boundary") ||
               entry.at("reading").contains("incomplete_before") ||
               entry.at("reading").contains("instruction_boundaries") ||
               entry.at("reading").contains("jump_boundaries"));
          const bool inferred = entry.contains("conditional_reading") &&
              !entry.at("conditional_reading").at("fragment").get<bool>();
          const auto level = entry.contains("source") ? "strict"
              : inferred ? "conservative"
              : entry.contains("checked_return") &&
                entry.at("checked_return").contains("incomplete_before") ? "partial"
              : entry.contains("checked_return") ? "interface"
              : incomplete ? "partial"
              : entry.contains("reading") ? "conservative"
              : entry.contains("conditional_reading") ?
                  (entry.at("conditional_reading").at("fragment").get<bool>() ? "partial" : "conservative")
              : entry.contains("entry_region") || entry.contains("guarded_dispatch") ? "partial" : "none";
          // A checked adapter may coexist with an opaque reading body.
          // Neither the adapter nor a strict proof certifies readability.
          const auto representation = entry.contains("source") ? "translated_body"
                  : inferred ? "conditional_body"
                  : incomplete ? "fragment"
                  : entry.contains("reading") && entry.at("reading").at("calls").empty() ? "machine_state"
                  : entry.contains("reading") ? "opaque_calls"
                  : entry.contains("checked_return") ? "checked_body"
                  : entry.contains("conditional_reading") ? "conditional_body"
                  : entry.contains("entry_region") || entry.contains("guarded_dispatch")
                      ? "fragment" : "none";
          labels.push_back({level, representation});
          levels.at(level) = levels.at(level).get<std::size_t>() + 1;
        }
        report["recovery_levels"] = std::move(levels);
        report["written"] = emitted;
        if (conditional) {
          report["conditional_readings"] = conditional;
          report["strict_written"] = emitted;
        }
        if (checked_returns) report["checked_returns"] = checked_returns;
        if (regions) report["entry_regions"] = regions;
        report["refused"] = functions.size() - emitted;
        if (strict_entries.missing + refused_entries.missing != functions.size())
          report["loaded_entry_coverage"] = {{"strict", strict_entries.Describe()},
                                             {"refused", refused_entries.Describe()}};
        report["coverage"] = description.coverage;
        if (file.CheckUnchanged()) return fail("input_changed");
        const auto summary_text = json ? Dump(report) : std::string{};
        auto manifest = std::move(report);
        for (auto& sources : provider_sources)
          manifest["provider_sources"].push_back(std::move(sources.manifest));
        if (!called_prefixes.Publish(backend, *output, manifest, entries, procedure_entries, procedure_prefixes,
                                     links, loaded_entries, loaded_dispatch, loaded_prefixes, loaded_leaves,
                                     profile_entries))
          return fail("write_called_prefixes");
        if (!provider_sources.empty()) manifest["provider_links"] = std::move(links).Release();
        if (!procedure_prefixes.Publish(*output, manifest)) return fail("write_procedure_prefixes");
        for (bool local : {false, true}) {
          const auto& dependencies = local ? local_dependencies : profile_dependencies;
          if (dependencies.Used().empty()) continue;
          std::ofstream definitions(*output / module_path(local), std::ios::binary);
          definitions << "#pragma once\n// Requires target profile " << dependencies.Profile()
                      << ". Keep separate from the selected profile.\n";
          auto& module = manifest[local ? "local_dependencies" : "profile_dependencies"];
          module = {{"path", module_path(local)}, {"target_profile", dependencies.Profile()},
                    {"global_dispatch", false}, {"definitions", Json::array()}};
          if (local) {
            definitions << "// Requires local definitions throughout the call chain.\n";
            module["requires_local_definitions"] = true;
          }
          for (auto id : dependencies.Used()) {
            const auto& definition = dependencies.Definition(id);
            definitions << definition.text << '\n';
            module["definitions"].push_back({{"function", id}, {"targets", definition.targets}});
          }
          definitions.close();
          if (!definitions) return fail("write_profile_dependencies");
        }
        open_dispatch.DescribeCoverage(manifest);
        if (!loaded_dispatch.Publish(*output, manifest)) return fail("write_loaded_dispatch");
        if (manifest.contains("loaded_dispatch")) {
          const auto observer = backend.RenderOpenReturnObserver();
          if (!observer.empty()) {
            if (!Write(*output / "loaded-observer.inc", "namespace loaded_observation {\n" +
                       observer + open_resume_trace + loaded_return_check)) return fail("write_loaded_observer");
            manifest["loaded_dispatch"]["return_observation"] = {
                {"path", "loaded-observer.inc"}, {"host", "loaded_observation::ObservedHost"},
                {"entry", "loaded_observation::observe_entry"}, {"scope", "single_loaded_entry"},
                {"sample", "before_host_return_to"}, {"strict_proof", false},
                {"resume_observation", "sequential_ordinary_replies"}};
          }
        }
        if (!loaded_prefixes.Publish(*output, manifest)) return fail("write_loaded_prefixes");
        if (!loaded_leaves.Publish(*output, manifest)) return fail("write_loaded_leaves");
        if (!state_leaves.Publish(*output, manifest)) return fail("write_loaded_state_leaves");
        if (!PublishLoadedRelays(*output, manifest)) return fail("write_loaded_relay");
        for (auto& [key, tables] : profile_tables.items()) manifest[key] = std::move(tables);
        std::size_t profile_ordinal = 0;
        for (const auto& [profile, table] : profile_leaves)
          if (!table.Publish(*output, manifest, profile, profile_ordinal++)) return fail("write_profile_leaves");
        auto composition = open_dispatch.Composition();
        if (const auto count = composition.Entries()) {
          const bool chainable = composition.Chainable();
          if (!Write(*output / "open_dispatch.inc", std::move(open_dispatch).Finish()))
            return fail("write_open_dispatch");
          manifest["open_dispatch"] = {{"path", "open_dispatch.inc"}, {"entries", count},
                                       {"scope", "fixed_image_exact_entry"}, {"miss", "unchanged_state"},
                                       {"hit", "one_open_adapter"}};
          if (chainable) {
            std::string chain = open_chain_begin;
            Json leaves = Json::array();
            Json leaf_proofs = Json::array();
            Json services = Json::array();
            for (auto id : tail_destinations) {
              const auto& row = entries.at(id);
              if (!row.contains("va")) continue;
              // A lone service request has no preceding entry region.
              // Existing open adapters already have their own dispatch.
              if (row.contains("open_adapter")) continue;
              auto leaf = backend.RecoverOpenLeaf(id);
              if (!leaf) continue;
              const auto address = row.at("va").get<std::uint64_t>();
              const auto& paths = leaf->paths;
              composition.IncludeTailLeaf(*leaf);
              leaf_proofs.push_back({{"va", address}, {"scope", "tail_entry_machine_state"},
                  {"reachable_steps", paths.reachable}, {"matched_steps", paths.matched},
                  {"return_sites", paths.returns}, {"memory_steps", paths.memory_steps},
                  {"ordered_fault_steps", paths.ordered_fault_steps},
                  {"vector_access_sites", paths.vector_access_sites},
                  {"requires_supervisor", leaf->requires_supervisor}});
              if (paths.supervisor_sites) {
                leaf_proofs.back()["supervisor_sites"] = paths.supervisor_sites;
                leaf_proofs.back()["terminal_supervisor"] = paths.terminal_supervisor;
              }
              DescribeAccessSites(leaf_proofs.back(), paths);
              DescribeSystemRequirements(leaf_proofs.back(), paths);
              DescribeEventRequirements(leaf_proofs.back(), paths);
              (leaf->requires_supervisor ? services : leaves).push_back(address);
              chain += "          case " + std::to_string(address) + "ull:\n";
              if (leaf->requires_supervisor)
                chain += "            if constexpr (requires (const u64 pc, const unsigned number) { host.supervisor_with_resume(s, pc, number); }) {\n";
              chain += "            [&]() -> void {\n";
              chain += leaf->body;
              chain += "\n            }();\n            return true;\n";
              if (leaf->requires_supervisor) chain += "            } else return false;\n";
            }
            chain += open_chain_end;
            const auto observer = backend.RenderOpenReturnObserver();
            if (!observer.empty()) {
              chain += observer;
              chain += open_resume_trace;
              chain += open_return_check;
            }
            if (!Write(*output / "open_chain.inc", chain)) return fail("write_open_chain");
            manifest["open_dispatch"]["chain"] = {
                {"path", "open_chain.inc"}, {"kind", "conditional_redirect_chain"},
                {"requires", {"same_fixed_image", "same_dynamic_replies_and_effects",
                              "explicit_destination_on_each_resume", "observer_only_redirect",
                              "per_entry_terminal_fault_premises"}},
                {"continues", "redirect_to_verified_exact_entry"},
                {"tail_chain", {{"entry", "open_tail_chain"},
                                {"verified_leaf_entries", std::move(leaves)},
                                {"leaf_proofs", std::move(leaf_proofs)},
                                {"supervisor_entries", std::move(services)},
                                {"supervisor_protocol", "explicit_resume_or_miss_before_entry"},
                                {"requires", "observer_only_tail_transfer"},
                                {"continues", "redirect_or_tail_to_verified_exact_entry"},
                                {"miss", "after_notification_before_target"},
                                {"link", "unchanged_on_tail"}}},
                {"miss", "handoff_before_unmatched_entry"}, {"termination", "unproved"},
                {"completion", {"miss", "stopped", "returned", "tail"}},
                {"terminal_target", "return_or_tail_only"}, {"abrupt", "propagate"}};
            if (!observer.empty())
              manifest["open_dispatch"]["chain"]["return_observation"] = {
                  {"entry", "observe_open_chain"}, {"scope", "single_execution"},
                  {"sample", "before_host_return_to"}, {"requires", "returned_to_entry_link"},
                  {"compares", "entry_stack_pointer_and_environment_preserved_registers"},
                  {"other_completions", "no_match"}, {"strict_proof", false},
                  {"resume_observation", {{"argument", "OpenResumeObservations&"},
                      {"scope", "dynamic_ordinary_calls"}, {"match", "sequential_reply_only"},
                      {"link_register", "excluded"}, {"first_request", "one_based_or_zero"},
                      {"first_changes", "first_mismatching_reply"}, {"all_changes", "union_of_sequential_replies"},
                      {"change_fields", {{"general", "register_bitmask"}, {"vector_low64", "register_bitmask"},
                                         {"stack_pointer", "changed"}}}}}};
            // Only open_chain re-enters solely through this dispatch set.
            // open_tail_chain also runs leaf/service adapters with other premises.
            if (composition.CoversRedirects())
              manifest["open_dispatch"]["chain"]["modular_relation"] = {
                  {"scope", "open_chain_only"}, {"kind", "conditional_redirect_composition"},
                  {"entries", count}, {"static_sites", composition.Requests()},
                  {"coverage", "all_finite_prefixes"},
                  {"requires", {"each_entry_modular_relation", "same_fixed_image_and_shared_state",
                                "same_history_dependent_environment", "nonmutating_redirect_observer",
                                "explicit_destination_on_each_resume"}},
                  {"reentry", "exact_destination_after_redirect_only"},
                  {"ends_at", {"miss_before_entry", "return", "tail_handoff", "host_stop", "abrupt"}},
                  {"termination", "unproved"}};
            if (composition.CoversTails()) {
              auto& tail = manifest["open_dispatch"]["chain"]["tail_chain"];
              tail["modular_relation"] = {
                  {"scope", "open_tail_chain_only"}, {"kind", "conditional_tail_composition"},
                  {"coverage", "all_finite_prefixes"}, {"entries", count},
                  {"tail_only_entries", tail.at("leaf_proofs").size()},
                  {"supervisor_sites", composition.SupervisorSites()},
                  {"requires", {"redirect_composition_premises", "each_leaf_local_primitive_premises",
                                "matching_supervisor_interface_availability",
                                "same_fresh_service_reply_and_effects_per_request",
                                "observer_only_tail_transfer"}},
                  {"redirect", "exact_dispatch_entry_only"},
                  {"tail", "exact_dispatch_or_tail_leaf_entry"},
                  {"terminal_service_resume", "redirect_even_if_sequential"},
                  {"unsupported_service", "miss_before_leaf"},
                  {"ends_at", {"miss_before_entry", "return", "host_stop", "abrupt"}},
                  {"termination", "unproved"}};
            }
          }
        }
        if (!entry_jumps.Publish(*output, loaded_entries, manifest)) return fail("write_entry_jump_lookup");
        if (!dispatch_tables.empty()) manifest["dispatch_tables"] = std::move(dispatch_tables);
        if (!relative_groups.empty()) manifest["relative_jump_tables"] = std::move(relative_groups);
        if (!callback_tables.empty()) manifest["callback_tables"] = std::move(callback_tables);
        if (!required_steps.empty()) manifest["required_call_steps"] = std::move(required_steps);
        if (!required_branches.empty()) manifest["required_call_branches"] = std::move(required_branches);
        if (!required_sets.empty()) manifest["required_call_sets"] = std::move(required_sets);
        manifest["entries"] = std::move(entries);
        ResolveBlockers(blockers);
        if (!WriteManifest(*output / "manifest.json", std::move(manifest), labels, blockers))
          return fail("write_manifest");
        if (json)
          std::cout << summary_text << '\n';
        else {
          std::cout << description.format << " " << description.machine << ": "
                    << emitted << " of " << functions.size()
                    << " function ranges recovered";
          if (regions)
            std::cout << ", " << regions << " incomplete entry regions";
          if (conditional)
            std::cout << ", " << conditional << " conditional readings";
          if (checked_returns)
            std::cout << ", " << checked_returns << " separate checked returns";
          std::cout << '\n';
        }
        return (!emitted && !conditional) || (strict && (!emitted || emitted != functions.size())) ? 3 : 0;
      },
      profile);
  if (auto* error = std::get_if<artifact::Failure>(&visit))
    return fail(error->reason);
  return std::get<int>(visit);
}
}  // namespace abcd::tools
