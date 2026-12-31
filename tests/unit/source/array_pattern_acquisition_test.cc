// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/array_pattern_normalize.h"
#include "../../../src/source/array_pattern_surface.h"
#include "../../../src/source/array_pattern_flow.h"
#include "../../../src/source/array_pattern_regions.h"
#include "../../../src/source/module_aliases.h"
#include "../../../src/source/phased_method.h"
#include "../../../src/source/record_host.h"
#include "../../../src/source/syntax_resolution.h"
#include "../../../src/source/tree_checks.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/abc/call_type.h"
#include "abcd/source/async_completion.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/tree_printer.h"

#include <algorithm>
#include <iostream>
#include <ranges>
#include <sstream>

using namespace abcd;
using test::Check;

void CheckExplicitRestStore(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodInfo& method,
    const abc::MethodBody& body, const source::ArrayRestStoreGap& gap,
    const source::ArrayPatternBody& projected) {
  using namespace source;
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<analysis::MethodRoleIndex>(
      analysis::MethodRoleIndex::Build(file, header, index, lookup));
  const auto sites = std::get<analysis::FunctionCreationSites>(
      analysis::FunctionCreationSites::Build(file, header, index, lookup));
  const auto occurrence = sites.Find(method.offset);
  Check(occurrence.count == 1);
  const auto hash = std::get<corpus::FileFingerprint>(file.Fingerprint());
  const auto owner = FunctionContext(std::get<CreationTreeContext>(CreationTreeContext::Resolve(
      file, header, index, lookup, roles, sites, occurrence.first, MakeRouteInputIdentity(hash, header))));
  const auto record = std::ranges::find(index.records, method.owner_offset, &abc::RecordInfo::offset);
  Check(record != index.records.end());
  const auto module = std::get<RecordModuleContext>(ReadRecordModuleContext(
      file, header, index, *record, abc::FilePackaging::kMerged));
  const PhasedModuleBinding binding{file, header, index, module, {}};
  const auto prepare = [&](auto route, const auto* rest) {
    return PhasedBody::Build(owner, body, &binding, analysis::CapturedValues::kReject,
        analysis::ClosureWrites::kUnknown, {}, {}, {}, {}, nullptr, {},
        analysis::EnvironmentCarryMode::kReject, route, LexicalBindingMode::kStrict,
        {}, {}, {}, {}, false, false, nullptr, rest);
  };
  const auto native = std::get<PhasedControlFailure>(prepare(IteratorSurface::kNative, &gap));
  Check(native.rest_store_gap && native.pc == gap.store && native.working_pc == gap.store);
  Check(IsOmittablePhasedControl(native));
  // The failure's enclosing region can start before the verified collector.
  // Changing its span cannot move the actual failed close to another region.
  auto enclosed = native;
  auto& region = std::get<ExceptionControlRegionFailure>(enclosed.cause);
  Check(region.exception_region && gap.begin.value > 0);
  region.exception_region->body_pc = abc::CodeOffset{0};
  Check(IsOmittablePhasedControl(enclosed));
  enclosed.completion_ports_failure->location->pc = gap.end;
  Check(!IsOmittablePhasedControl(enclosed));
  const auto unproved = std::get<PhasedControlFailure>(
      prepare(IteratorSurface::kNative, static_cast<const ArrayRestStoreGap*>(nullptr)));
  Check(!unproved.rest_store_gap && !IsOmittablePhasedControl(unproved));
  Check(std::holds_alternative<PhasedControlFailure>(
      prepare(IteratorSurface::kAllowHost, static_cast<const ArrayRestStoreGap*>(nullptr))));
  // A projection request for one method must not enable raw iterator
  // lowering in another method sharing the same family and host.
  const std::uint32_t requested[] = {method.offset.value};
  const IteratorSurface scoped{IteratorSurface::kAllowHost, requested};
  Check(scoped.ForMethod(method.offset) == IteratorSurface::kReplay);
  Check(scoped.ForMethod(abc::EntityOffset{method.offset.value ^ 1u}) == IteratorSurface::kNative);
  const auto replayed = prepare(scoped, static_cast<const ArrayRestStoreGap*>(nullptr));
  Check(std::holds_alternative<PhasedBody>(replayed) && !std::get<PhasedBody>(replayed).ForOfInput());
  auto analyzed = std::get<PhasedBody>(prepare(IteratorSurface::kAllowHost, &gap));
  Check(!analyzed.ForOfInput());
  const auto phased = std::get<PhasedMethod>(PhasedMethod::Evaluate(std::move(analyzed)));
  auto syntax = std::get<ResolvedSyntax>(ResolveFunctionSyntax(
      file, header, index, owner, body, phased.Graph(), {1}));
  const HostOperationBindings host{{u"fixtureAcquire", u"fixtureCheck"}, {u"fixtureCall"}};
  const auto scope = RecordHostScope(&host);
  auto constants = syntax.View();
  constants.host_operations = AvailableHostOperations(&scope);
  const auto draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
      phased.Graph(), phased.TreeInput(body), phased.Evaluation(), std::move(syntax.syntax), constants));
  std::ostringstream output;
  const auto printed = std::get<PrintedFunction>(
      PrintFunctionTree(draft.tree, output, &scope));
  for (const auto op : {HostOperation::kAcquireIterator, HostOperation::kCheckObject, HostOperation::kCallReceiver})
    Check(printed.host_operations.Contains(op));
  std::ostringstream unbound;
  Check(std::holds_alternative<TreePrintFailure>(PrintFunctionTree(draft.tree, unbound)));
  Check(!printed.approximate);
  auto folded = std::get<PhasedBody>(PhasedBody::Build(owner, projected.body, &binding,
      analysis::CapturedValues::kReject, analysis::ClosureWrites::kUnknown, {},
      projected.source_pcs, {}, {}, nullptr, projected.sites));
  const auto native_method = std::get<PhasedMethod>(PhasedMethod::Evaluate(std::move(folded)));
  auto native_syntax = std::get<ResolvedSyntax>(ResolveFunctionSyntax(
      file, header, index, owner, projected.body, native_method.Graph(), {1}));
  auto input = native_method.TreeInput(projected.body);
  input.approximate_rest_close = projected.approximate_rest_close;
  const auto native_constants = native_syntax.View();
  const auto native_draft = std::get<ExceptionFunctionDraft>(BuildExceptionFunctionDraft(
      native_method.Graph(), input, native_method.Evaluation(), std::move(native_syntax.syntax), native_constants));
  std::ostringstream approximation;
  const auto recovered = std::get<PrintedFunction>(PrintFunctionTree(native_draft.tree, approximation));
  Check(recovered.approximate && approximation.str().find("APPROXIMATE") != std::string::npos);
  std::cout << output.str() << '\0' << approximation.str();
}

void SplitCloseContinuation(abc::MethodBody& body, abc::CodeOffset end,
                            std::uint8_t destination, std::uint8_t retained_source) {
  const auto position = [&](abc::CodeOffset pc) {
    const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
        [](const auto& site, auto offset) { return site.offset < offset; });
    Check(at != body.instructions.end() && at->offset == pc);
    return at;
  };
  const auto handler = std::find_if(body.handlers.begin(), body.handlers.end(),
      [&](const auto& candidate) { return candidate.offset.value + candidate.length == end.value; });
  Check(handler != body.handlers.end());
  const auto abrupt = position(handler->offset);
  Check(abrupt - body.instructions.begin() >= 2);
  const auto bypass = abrupt - 1;
  Check(bypass->branch_target == end && (bypass - 1)->decoded.opcode == abc::Opcode::kLDA_V8);
  const auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4);
  const auto move = [&](std::uint8_t source) {
    const auto operands = static_cast<std::uint8_t>(destination | (source << 4));
    return test::Body({mov, operands}).instructions.front();
  };
  constexpr std::uint8_t kFirst = 4;
  const auto copy = move(kFirst).decoded;
  auto canonical = move(retained_source);
  Check(copy.size == (bypass - 1)->decoded.size);
  (bypass - 1)->decoded = copy;
  canonical.offset = end;
  const auto shift_target = [&](abc::CodeOffset pc) -> abc::CodeOffset {
    return {pc.value + (pc > end ? canonical.decoded.size : 0)};
  };
  for (auto& site : body.instructions) {
    if (site.offset >= end) site.offset.value += canonical.decoded.size;
    if (!site.branch_target) continue;
    site.branch_target = &site == &*bypass ? abc::CodeOffset{end.value + canonical.decoded.size}
                                          : shift_target(*site.branch_target);
    site.decoded.branch_delta = static_cast<std::int64_t>(site.branch_target->value) - site.offset.value;
  }
  const auto shift_range = [&](auto& range) {
    const auto last = shift_target({range.offset.value + range.length});
    range.offset = shift_target(range.offset);
    range.length = last.value - range.offset.value;
  };
  for (auto& region : body.tries) shift_range(region);
  for (auto& entry : body.handlers) shift_range(entry);
  body.instructions.insert(position({end.value + canonical.decoded.size}), canonical);
}

void AppendNestedRethrow(abc::MethodBody& body, std::uint8_t observed,
                         std::uint8_t restored, std::uint8_t incoming) {
  const auto start = body.instructions.front().offset;
  const auto& tail = body.instructions.back();
  const abc::CodeOffset inner{tail.offset.value + tail.decoded.size};
  constexpr auto kThrow = static_cast<std::uint16_t>(abc::Opcode::kTHROW_PREF_NONE);
  const auto handlers = test::Body({static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8),
      restored, incoming, static_cast<std::uint8_t>(kThrow & 0xff), static_cast<std::uint8_t>(kThrow >> 8),
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), observed,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)});
  Check(handlers.instructions.size() == 4);
  const abc::CodeOffset outer{inner.value + handlers.instructions[2].offset.value};
  for (auto site : handlers.instructions) {
    site.offset.value += inner.value;
    body.instructions.push_back(site);
  }
  const auto first = static_cast<std::uint32_t>(body.handlers.size());
  const auto& last = body.instructions.back();
  body.tries.push_back({start, inner.value - start.value, first, 1});
  body.tries.push_back({start, outer.value - start.value, first + 1, 1});
  body.handlers.push_back({{}, inner, outer.value - inner.value});
  body.handlers.push_back({{}, outer, last.offset.value + last.decoded.size - outer.value});
}

void InsertStepJoin(abc::MethodBody& body, abc::CodeOffset entry, abc::MethodBody prefix,
                    bool inside_region = true) {
  const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), entry,
      [](const auto& site, auto pc) { return site.offset < pc; });
  Check(at != body.instructions.end() && at->offset == entry);
  const auto& last = prefix.instructions.back();
  const auto size = last.offset.value + last.decoded.size;
  const auto relocate = [&](abc::CodeOffset pc) -> abc::CodeOffset {
    return {pc.value + (pc > entry || (!inside_region && pc == entry) ? size : 0)};
  };
  for (auto& site : body.instructions) {
    if (site.offset >= entry) site.offset.value += size;
    if (!site.branch_target) continue;
    site.branch_target = relocate(*site.branch_target);
    site.decoded.branch_delta = static_cast<std::int64_t>(site.branch_target->value) - site.offset.value;
  }
  const auto relocate_range = [&](auto& range) {
    const auto end = relocate({range.offset.value + range.length});
    range.offset = relocate(range.offset);
    range.length = end.value - range.offset.value;
  };
  for (auto& region : body.tries) relocate_range(region);
  for (auto& handler : body.handlers) relocate_range(handler);
  for (auto& site : prefix.instructions) site.offset.value += entry.value;
  body.instructions.insert(at, prefix.instructions.begin(), prefix.instructions.end());
}

std::size_t SplitPatternEntry(abc::MethodBody& body, std::vector<abc::CodeOffset>& origins,
                              abc::CodeOffset entry, std::uint8_t slot, std::uint8_t source) {
  const auto at = std::lower_bound(body.instructions.begin(), body.instructions.end(), entry,
      [](const auto& site, auto pc) { return site.offset < pc; });
  Check(at != body.instructions.end() && at->offset == entry);
  const auto index = static_cast<std::size_t>(at - body.instructions.begin());
  // A common save and a self-copy in one path leave both values unchanged
  // at the join. The caller can change just the self-copy's source.
  constexpr std::uint8_t kJoin = 5, kBytes = 8;
  constexpr auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
  auto prefix = test::Body({mov, slot, source,
      static_cast<std::uint8_t>(abc::Opcode::kJEQZ_IMM8), kJoin, mov, slot, slot});
  const auto relocate = [&](abc::CodeOffset pc) -> abc::CodeOffset {
    return {pc.value + (pc >= entry ? kBytes : 0)};
  };
  for (auto& site : body.instructions) {
    site.offset = relocate(site.offset);
    if (!site.branch_target) continue;
    site.branch_target = relocate(*site.branch_target);
    site.decoded.branch_delta = static_cast<std::int64_t>(site.branch_target->value) - site.offset.value;
  }
  const auto relocate_range = [&](auto& range) {
    const auto last = relocate({range.offset.value + range.length});
    range.offset = relocate(range.offset);
    range.length = last.value - range.offset.value;
  };
  for (auto& region : body.tries) relocate_range(region);
  for (auto& handler : body.handlers) relocate_range(handler);
  for (auto& site : prefix.instructions) {
    site.offset.value += entry.value;
    if (site.branch_target) site.branch_target->value += entry.value;
  }
  body.instructions.insert(body.instructions.begin() + index,
      prefix.instructions.begin(), prefix.instructions.end());
  const auto origin = origins[index];
  origins.insert(origins.begin() + index, prefix.instructions.size(), origin);
  return index + prefix.instructions.size() - 1;
}

// Reserve independent scratch slots without changing the source argument mapping.
void AddLocals(abc::MethodBody& body, abc::FrameLayout& expanded, std::uint32_t copies) {
  const auto locals = expanded.locals;
  expanded.locals += copies;
  expanded.registers += copies;
  expanded.first_parameter.value += copies;
  for (auto* slot : {&expanded.function, &expanded.new_target, &expanded.this_value})
    if (*slot) (*slot)->value += copies;
  Check(expanded.registers <= UINT8_MAX);
  for (auto& site : body.instructions) for (std::size_t i = 0; i < site.decoded.operand_count; ++i) {
    auto& operand = site.decoded.operands[i];
    if (operand.kind == abc::OperandKind::kRegister && operand.raw_bits >= locals)
      operand.raw_bits += copies;
  }
}

void WideProtocol(abc::MethodBody body, const source::GeneratorNames& names,
                  abc::CodeOffset begin, abc::CodeOffset end) {
  // Expand the O0 pair's protocol registers into v256+ locals. Keep the
  // binding destinations live after the join through one shared scratch.
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(300, 0, {}));
  constexpr auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V16_V16);
  constexpr std::uint8_t scratch = 0;
  for (std::size_t i = body.instructions.size(); i-- > 0;) {
    auto& site = body.instructions[i];
    if (site.offset < begin || site.offset >= end) continue;
    const bool save = site.decoded.opcode == abc::Opcode::kSTA_V8;
    for (auto& operand : std::span(site.decoded.operands).first(site.decoded.operand_count)) {
      if (operand.kind != abc::OperandKind::kRegister) continue;
      const auto slot = static_cast<std::uint8_t>(operand.raw_bits);
      const bool binding = save && (slot == 4 || slot == 5);
      if (!binding && (slot < 8 || slot > 13)) continue;
      operand.raw_bits = scratch;
      if (save) {
        const auto high = static_cast<std::uint8_t>(!binding);
        InsertStepJoin(body, body.instructions[i + 1].offset, test::Body({mov, slot, high, scratch, 0}), false);
      } else {
        InsertStepJoin(body, site.offset, test::Body({mov, scratch, 0, slot, 1}));
      }
      break;
    }
  }
  const auto fold = [&] { return source::NormalizeArrayPatterns(body, {}, frame, names); };
  const auto result = fold();
  const auto* pattern = std::get_if<source::ArrayPatternBody>(&result);
  Check(pattern && pattern->sites.size() == 4 && !pattern->approximate_rest_close);
  for (const auto& site : pattern->sites) Check(site.record.value == 266);
  const auto original = body;
  auto acquire = std::ranges::find(body.instructions, begin, &abc::BodyInstruction::offset);
  Check((acquire + 2)->decoded.opcode == abc::Opcode::kMOV_V16_V16);
  (acquire + 2)->decoded.operands[1].raw_bits = 1;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = original;
  InsertStepJoin(body, pattern->folds.front().end, test::Body({
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), scratch,
      static_cast<std::uint8_t>(abc::Opcode::kRETURN)}));
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
}

void WideAcquisition(const abc::MethodBody& original, abc::FrameLayout frame,
                     const source::GeneratorNames& names, abc::CodeOffset acquisition,
                     std::size_t expected_sites) {
  const auto locals = frame.locals;
  for (const std::uint32_t copies : {33, 65, 200, 201}) {
    auto body = original;
    auto expanded = frame;
    AddLocals(body, expanded, copies);
    const auto acquire = std::ranges::find(body.instructions, acquisition, &abc::BodyInstruction::offset);
    Check(body.instructions.end() - acquire >= 3 && (acquire + 1)->decoded.opcode == abc::Opcode::kSTA_V8);
    const auto iterator = static_cast<std::uint8_t>((acquire + 1)->decoded.operands[0].raw_bits);
    constexpr auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
    std::vector<std::uint8_t> aliases;
    for (auto reg = locals; reg < expanded.locals; ++reg)
      aliases.insert(aliases.end(), {mov, static_cast<std::uint8_t>(reg), iterator});
    InsertStepJoin(body, (acquire + 2)->offset, test::Body(aliases));
    const auto fold = [&] {
      return source::NormalizeArrayPatterns(body, {}, expanded, names);
    };
    const auto result = fold();
    const auto* replayed = std::get_if<source::ArrayPatternBody>(&result);
    Check(replayed && replayed->folds.size() == 1 && replayed->sites.size() == expected_sites);
    const auto with_aliases = body;
    const auto last_alias = static_cast<std::uint8_t>(expanded.locals - 1);
    const auto lda = static_cast<std::uint8_t>(abc::Opcode::kLDA_V8);
    const auto ret = static_cast<std::uint8_t>(abc::Opcode::kRETURN);
    InsertStepJoin(body, replayed->folds.front().end, test::Body({lda, last_alias, ret}));
    Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
    body = with_aliases;
    AppendNestedRethrow(body, last_alias, iterator,
        static_cast<std::uint8_t>(expanded.first_parameter.value));
    Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  }
}

void CheckExitBridges(abc::MethodBody body, abc::FrameLayout frame,
                      const source::GeneratorNames& names, abc::CodeOffset end) {
  const auto base = frame.locals;
  AddLocals(body, frame, 3);
  const std::uint8_t kFirst = base, kSecond = base + 1, kUnused = base + 2;
  const auto unmodified = body;
  const auto copy = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
  const auto fold = [&] { return source::NormalizeArrayPatterns(body, {}, frame, names); };
  // Place two normal exit bridges before acquisition. Their local copies
  // must agree at the shared return precisely when the destination is live.
  for (const auto from : {kFirst, kSecond}) for (const auto observed : {kUnused, kFirst}) {
    constexpr auto jump = static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM8);
    const auto prefix = test::Body({jump, 15, copy, kUnused, kFirst, jump, 7,
        copy, kUnused, from, jump, 2, static_cast<std::uint8_t>(abc::Opcode::kLDA_V8),
        observed, static_cast<std::uint8_t>(abc::Opcode::kRETURN),
        static_cast<std::uint8_t>(abc::Opcode::kNOP)});
    InsertStepJoin(body, {0}, prefix, false);
    const auto shifted = end.value + prefix.instructions.back().offset.value + prefix.instructions.back().decoded.size;
    bool first = true;
    for (auto& site : body.instructions) {
      if (!site.branch_target || site.branch_target->value != shifted) continue;
      site.branch_target = prefix.instructions[first ? 1 : 3].offset;
      site.decoded.branch_delta = std::int64_t{site.branch_target->value} - site.offset.value;
      first = false;
    }
    const auto result = fold();
    Check(!first && std::holds_alternative<source::ArrayPatternBody>(result) ==
        (from == kFirst || observed != kUnused));
    if (const auto* normalized = std::get_if<source::ArrayPatternBody>(&result)) {
      const auto& sites = normalized->body.instructions;
      const auto folded_close = std::ranges::find(sites, normalized->sites.back().pc, &abc::BodyInstruction::offset);
      Check(folded_close != sites.end() && std::next(folded_close) != sites.end());
      Check(std::next(folded_close)->branch_target == prefix.instructions[1].offset);
    }
    body = unmodified;
  }
}

enum class AcquisitionLayout { kWithReload, kWithoutReload };

void Acquisition(const char* path, AcquisitionLayout layout) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::find_if(index.methods.begin(), index.methods.end(),
      [](const auto& candidate) { return candidate.name.ends_with("pair"); });
  Check(method != index.methods.end() && method->code.has_value());
  const auto type = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(type.value)));
  auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));
  const source::GeneratorNames names{*file, header, index, method->offset};
  const auto fold = [&] {
    return source::NormalizeArrayPatterns(body, {}, frame, names);
  };
  const auto original = std::get<source::ArrayPatternBody>(fold());
  Check(original.folds.size() == 1 && original.sites.size() == 4);
  const auto unmodified = body;
  const auto begin = original.folds.front().begin;
  const auto acquisition = std::ranges::find(body.instructions, begin, &abc::BodyInstruction::offset);
  Check(acquisition != body.instructions.end() && std::next(acquisition) != body.instructions.end());
  Check(body.instructions.end() - acquisition > 2);
  const bool reload = (acquisition + 2)->decoded.opcode == abc::Opcode::kLDA_V8;
  Check(reload == (layout == AcquisitionLayout::kWithReload));
  const auto interior = std::next(acquisition)->offset;
  for (const auto target : {begin, interior, original.folds.front().end}) {
    auto jump = test::Body({static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32), 0, 0, 0, 0}).instructions.front();
    const auto& last = body.instructions.back();
    jump.offset = {last.offset.value + last.decoded.size};
    jump.branch_target = target;
    jump.decoded.branch_delta = std::int64_t{target.value} - jump.offset.value;
    body.instructions.push_back(jump);
    const auto result = fold();
    if (target == interior) Check(std::holds_alternative<source::NoArrayPatternFold>(result));
    else Check(std::holds_alternative<source::ArrayPatternBody>(result));
    body = unmodified;
  }
  WideAcquisition(unmodified, frame, names, original.folds.front().begin, original.sites.size());
  const auto end = original.folds.front().end;
  CheckExitBridges(body, frame, names, end);
  // The remaining edits use the original spill slots and replace the
  // redundant iterator reload in the unoptimized fixture.
  if (!reload) return;
  WideProtocol(unmodified, names, begin, end);
  constexpr std::uint8_t kFirst = 4, kSecond = 5, kUnused = 6, kOther = 7;
  const auto anchor = std::ranges::find(original.body.instructions,
      original.sites.back().pc, &abc::BodyInstruction::offset);
  Check(anchor != original.body.instructions.end() && original.sites.back().action == analysis::PatternAction::kClose);
  const auto close = original.source_pcs.at(anchor - original.body.instructions.begin());
  // The guard and store must address the same local export. Both paths
  // through Step must publish the yielded value, never an earlier element.
  constexpr auto guard = static_cast<std::uint16_t>(abc::Opcode::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16);
  for (const std::uint8_t slot : {0, 1}) for (const auto value : {kFirst, kSecond}) {
    const auto setup = test::Body({static_cast<std::uint8_t>(abc::Opcode::kLDLOCALMODULEVAR_IMM8), 0,
        static_cast<std::uint8_t>(guard), static_cast<std::uint8_t>(guard >> 8), 0, 0,
        static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), value,
        static_cast<std::uint8_t>(abc::Opcode::kSTMODULEVAR_IMM8), slot});
    InsertStepJoin(body, close, setup, false);
    const auto normalized = fold();
    if (!slot && value == kSecond) {
      const auto* result = std::get_if<source::ArrayPatternBody>(&normalized);
      Check(result && result->sites.size() == original.sites.size());
      for (const auto& site : setup.instructions) {
        const abc::CodeOffset pc{close.value + site.offset.value};
        const auto pos = std::ranges::find(result->source_pcs, pc);
        Check(pos != result->source_pcs.end());
        const auto& kept = result->body.instructions.at(pos - result->source_pcs.begin());
        Check(kept.decoded.opcode == site.decoded.opcode && kept.offset < result->sites.back().pc);
      }
    } else Check(std::holds_alternative<source::NoArrayPatternFold>(normalized));
    body = unmodified;
  }
  // One normal route copies the numeric setup inside Close. The other
  // consumes it in the retained continuation. Both must see the same value.
  const auto number = static_cast<std::uint8_t>(abc::Opcode::kLDAI_IMM32);
  const auto save = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
  const auto copy = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
  for (const auto split : {false, true}) {
    for (const auto indirect : {false, true}) {
      if (split) SplitCloseContinuation(body, end, kSecond, kFirst);
      const auto setup = indirect ? test::Body({number, 17, 0, 0, 0, save, kUnused, copy, kFirst, kUnused})
                                  : test::Body({number, 17, 0, 0, 0, save, kFirst});
      InsertStepJoin(body, close, setup);
      const auto normalized = fold();
      const auto* result = std::get_if<source::ArrayPatternBody>(&normalized);
      Check(result && result->sites.size() == original.sites.size());
      for (const auto& site : setup.instructions) {
        const abc::CodeOffset pc{close.value + site.offset.value};
        const auto pos = std::ranges::find(result->source_pcs, pc);
        Check(pos != result->source_pcs.end());
        const auto& kept = result->body.instructions.at(pos - result->source_pcs.begin());
        Check(kept.decoded.opcode == site.decoded.opcode && kept.offset < result->sites.back().pc);
        for (std::size_t i = 0; i < site.decoded.operand_count; ++i)
          Check(kept.decoded.operands[i].raw_bits == site.decoded.operands[i].raw_bits);
      }
      body = unmodified;
    }
  }
  SplitCloseContinuation(body, end, kSecond, kOther);
  InsertStepJoin(body, close, test::Body({number, 17, 0, 0, 0, save, kFirst}));
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  // Equal numbers have interchangeable transports. Object.is distinguishes
  // negative zero from the positive zero loaded on the other path.
  constexpr auto floating = static_cast<std::uint8_t>(abc::Opcode::kFLDAI_IMM64);
  for (const std::uint8_t sign : {0x00, 0x80}) {
    SplitCloseContinuation(body, end, kSecond, kSecond);
    InsertStepJoin(body, close, test::Body({number, 0, 0, 0, 0, save, kFirst,
        floating, 0, 0, 0, 0, 0, 0, 0, sign, save, kSecond}));
    Check(std::holds_alternative<source::ArrayPatternBody>(fold()) == (sign == 0));
    body = unmodified;
  }
  const auto same_join = [&] {
    const auto joined = fold();
    const auto* joined_body = std::get_if<source::ArrayPatternBody>(&joined);
    Check(joined_body && joined_body->folds.size() == 1 && joined_body->folds.front().end == end);
    Check(std::find(joined_body->source_pcs.begin(), joined_body->source_pcs.end(), end) != joined_body->source_pcs.end());
  };
  // A separately entered arm between the abrupt handler and the shared
  // exit keeps its own try/handler. A handler in the fold cannot survive.
  for (const bool crossing : {false, true}) {
    SplitCloseContinuation(body, end, kSecond, kFirst);
    const auto terminal = static_cast<std::uint8_t>(abc::Opcode::kRETURNUNDEFINED);
    InsertStepJoin(body, end, test::Body({terminal, terminal}), false);
    const auto handler = static_cast<std::uint32_t>(body.handlers.size());
    body.tries.push_back({end, 1, handler, 1});
    body.handlers.push_back({{}, crossing ? close : abc::CodeOffset{end.value + 1}, 1});
    auto jump = test::Body({static_cast<std::uint8_t>(abc::Opcode::kJMP_IMM32), 0, 0, 0, 0}).instructions.front();
    const auto& last = body.instructions.back();
    jump.offset = {last.offset.value + last.decoded.size};
    jump.branch_target = end;
    jump.decoded.branch_delta = std::int64_t{end.value} - jump.offset.value;
    body.instructions.push_back(jump);
    const auto result = fold();
    if (crossing) {
      Check(std::holds_alternative<source::NoArrayPatternFold>(result));
    } else {
      const auto* folded = std::get_if<source::ArrayPatternBody>(&result);
      Check(folded && folded->folds.size() == 1 && folded->folds.front().end == end);
      Check(folded->body.tries.size() == 1 && folded->body.handlers.size() == 1);
      const auto target = folded->body.tries.front().offset;
      Check(folded->body.instructions.back().branch_target == target);
      Check(folded->body.handlers.front().offset.value == target.value + 1);
    }
    body = unmodified;
  }
  // Both routes may write the same live value or different dead values.
  SplitCloseContinuation(body, end, kSecond, kFirst);
  same_join();
  body = unmodified;
  SplitCloseContinuation(body, end, kUnused, kOther);
  same_join();
  body = unmodified;
  // The dead difference between normal close continuations is not a write
  // observed by the outer catch. Lookup and close failures see the old slot.
  SplitCloseContinuation(body, end, kUnused, kOther);
  const auto retained_copy = std::lower_bound(body.instructions.begin(), body.instructions.end(), end,
      [](const auto& site, auto pc) { return site.offset < pc; });
  Check(retained_copy != body.instructions.end() && retained_copy->offset == end);
  auto terminal = test::Body({static_cast<std::uint8_t>(abc::Opcode::kRETURNUNDEFINED)}).instructions.front();
  terminal.offset = {end.value + retained_copy->decoded.size};
  body.instructions.erase(retained_copy + 1, body.instructions.end());
  body.instructions.push_back(terminal);
  AppendNestedRethrow(body, kUnused, kUnused, kUnused);
  same_join();
  const auto rethrow = std::find_if(body.instructions.rbegin(), body.instructions.rend(),
      [&](const auto& site) { return site.offset < end && site.decoded.opcode == abc::Opcode::kTHROW_PREF_NONE; });
  Check(rethrow != body.instructions.rend());
  const auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4);
  InsertStepJoin(body, rethrow->offset, test::Body({mov, static_cast<std::uint8_t>(kUnused | (kOther << 4))}));
  const auto store = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
  InsertStepJoin(body, body.instructions.front().offset,
      test::Body({static_cast<std::uint8_t>(abc::Opcode::kLDFALSE), store, kUnused,
                  static_cast<std::uint8_t>(abc::Opcode::kLDTRUE), store, kOther}), false);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  SplitCloseContinuation(body, end, kSecond, kOther);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  const auto acquire = std::find_if(body.instructions.begin(), body.instructions.end(), [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kGETITERATOR_IMM8;
  });
  Check(body.instructions.end() - acquire >= 3);
  const auto wire = (acquire + 1)->decoded.operands[0].raw_bits;
  auto& load = (acquire + 2)->decoded;
  Check((acquire + 1)->decoded.opcode == abc::Opcode::kSTA_V8 && wire < 16 &&
      load.opcode == abc::Opcode::kLDA_V8 && load.operands[0].raw_bits == wire);
  const auto old_load = load;
  // A register store leaves the iterator in the accumulator. Replacing the
  // redundant reload with a self-copy of the same wire changes no state.
  const std::uint8_t op = static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4);
  const std::uint8_t operands = static_cast<std::uint8_t>(wire | (wire << 4));
  load = test::Body({op, operands}).instructions.front().decoded;
  Check(load.size == old_load.size);
  const auto retained = std::get<source::ArrayPatternBody>(fold());
  Check(retained.folds.size() == 1 && retained.folds[0].begin == original.folds[0].begin &&
      retained.folds[0].end == original.folds[0].end && retained.source_pcs == original.source_pcs);
  // An unrelated receiver must never be treated as the acquired iterator.
  load = old_load;
  load.operands[0].raw_bits = wire == 0 ? 1 : 0;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  load = old_load;

  const auto checked = std::find_if(acquire, body.instructions.end(), [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kTHROW_IFNOTOBJECT_PREF_V8;
  });
  Check(body.instructions.end() - checked >= 2);
  auto& result_load = (checked + 1)->decoded;
  const auto result = checked->decoded.operands[0].raw_bits;
  Check(result_load.opcode == abc::Opcode::kLDA_V8 && result_load.operands[0].raw_bits == result && result < 16);
  const auto old_result = result_load;
  const auto result_copy = static_cast<std::uint8_t>(result | (result << 4));
  // The object check leaves acc untouched. Keep an equivalent copy that the
  // semantic step proof must accept even without the original reload.
  result_load = test::Body({op, result_copy}).instructions.front().decoded;
  const auto stepped = std::get<source::ArrayPatternBody>(fold());
  Check(stepped.folds.size() == original.folds.size() && stepped.source_pcs == original.source_pcs);
  const auto with_replayed_step = body;
  const auto protected_pc = checked->offset;
  result_load = old_result;
  result_load.operands[0].raw_bits = wire;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));

  Check(frame.parameters && frame.first_parameter.value <= UINT8_MAX);
  const auto observed = static_cast<std::uint8_t>(result);
  const auto incoming = static_cast<std::uint8_t>(frame.first_parameter.value);
  body = with_replayed_step;
  // The selected catch restores the register before rethrowing it to the
  // enclosing observer. A restore to another slot leaves the write live.
  AppendNestedRethrow(body, observed, observed, incoming);
  const auto restored = fold();
  const auto* restored_body = std::get_if<source::ArrayPatternBody>(&restored);
  Check(restored_body && restored_body->folds.size() == 1 && restored_body->folds.front().end == end);
  body = with_replayed_step;
  AppendNestedRethrow(body, observed, static_cast<std::uint8_t>(wire), incoming);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));

  body = with_replayed_step;
  const auto first_step = std::find_if(body.tries.begin(), body.tries.end(), [&](const auto& region) {
    return region.offset <= protected_pc && protected_pc.value < region.offset.value + region.length;
  });
  Check(first_step != body.tries.end());
  const auto first_step_index = static_cast<std::size_t>(first_step - body.tries.begin());
  const auto bypass = std::lower_bound(body.instructions.begin(), body.instructions.end(),
      abc::CodeOffset{first_step->offset.value + first_step->length},
      [](const auto& site, auto pc) { return site.offset < pc; });
  Check(bypass != body.instructions.end() && bypass->branch_target);
  const auto join = *bypass->branch_target;
  const auto slot_pair = [](std::uint8_t destination, std::uint8_t source) {
    return static_cast<std::uint8_t>(destination | (source << 4));
  };
  // Both the yielded-element and exhausted routes must still deliver their
  // original accumulator after a normal join with arbitrary pure copies.
  InsertStepJoin(body, join, test::Body({op, slot_pair(kUnused, kUnused), op, slot_pair(kOther, kOther)}));
  const auto copied = std::get<source::ArrayPatternBody>(fold());
  Check(copied.sites.size() == original.sites.size() && copied.folds.front().end.value == end.value + 4);
  body = with_replayed_step;
  InsertStepJoin(body, join, test::Body({op, slot_pair(kUnused, kUnused),
      static_cast<std::uint8_t>(abc::Opcode::kLDA_V8), kOther}));
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));

  body = with_replayed_step;
  const auto at = [&](abc::CodeOffset pc) {
    const auto pos = std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
        [](const auto& site, auto key) { return site.offset < key; });
    Check(pos != body.instructions.end() && pos->offset == pc);
    return pos;
  };
  // Split the incoming flag from the result of the first advance. Both
  // the next advance and close must observe the new allocation.
  constexpr std::uint8_t kDeadInputCopy = 3;
  for (const auto flag : {kUnused, kDeadInputCopy, kOther}) {
    body = with_replayed_step;
    auto start = at(body.tries[first_step_index].offset);
    Check(start->decoded.opcode == abc::Opcode::kLDA_V8);
    const auto prior = start->decoded.operands[0].raw_bits;
    for (auto it = start + 1; it != body.instructions.end(); ++it) {
      auto& ins = it->decoded;
      if ((ins.opcode == abc::Opcode::kLDA_V8 || ins.opcode == abc::Opcode::kSTA_V8) &&
          ins.operands[0].raw_bits == prior) ins.operands[0].raw_bits = flag;
    }
    if (flag == kOther) {
      // The expression result still reads this register after the close.
      Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
      continue;
    }
    same_join();
    // A captured target stores the accumulator without overwriting the
    // register carrying done. Exercise that contract at the decoded boundary.
    auto captured = body;
    auto store = captured.instructions.begin() + (at(join) - body.instructions.begin());
    Check(store != captured.instructions.end());
    store->decoded = test::Body({static_cast<std::uint8_t>(abc::Opcode::kSTLEXVAR_IMM4_IMM4), 0})
                         .instructions.front().decoded;
    Check(std::holds_alternative<source::ArrayPatternBody>(source::NormalizeArrayPatterns(captured, {}, frame, names)));
    auto next_read = at(join) + 1;
    Check(next_read->decoded.opcode == abc::Opcode::kLDA_V8);
    next_read->decoded.operands[0].raw_bits = prior;
    Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  }
  body = with_replayed_step;
  // The exhausted route may materialize undefined outside the try.
  --body.tries[first_step_index].length;
  same_join();
  body = with_replayed_step;
  const auto& first = body.tries[first_step_index];
  const auto end_first_step = at({first.offset.value + first.length});
  const auto filled = std::find_if(at(first.offset), end_first_step, [&](const auto& site) {
    return !site.decoded.conditional && site.branch_target == join;
  });
  Check(filled != end_first_step && (filled - 1)->decoded.opcode == abc::Opcode::kSTA_V8);
  Check((end_first_step - 1)->decoded.opcode == abc::Opcode::kLDUNDEFINED);
  const auto filled_jump = filled->offset;
  const auto exhausted = (end_first_step - 1)->offset;
  const auto next_step_offset = (at(join) + 1)->offset;
  const auto sta = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
  const auto undefined = static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED);
  (filled - 1)->decoded.operands[0].raw_bits = kUnused;
  InsertStepJoin(body, exhausted, test::Body({undefined, sta, kUnused}));
  InsertStepJoin(body, filled_jump, test::Body({op, slot_pair(kFirst, kUnused)}));
  const auto& jump = at(filled_jump)->decoded;
  auto& branch = *(at(filled_jump) + 1);
  Check(branch.branch_target && branch.decoded.opcode == abc::Opcode::kJMP_IMM8);
  const auto exhausted_join = at(*branch.branch_target);
  Check(exhausted_join->decoded.opcode == abc::Opcode::kSTA_V8);
  exhausted_join->decoded = jump;
  // Both routes carry the same yielded value or undefined, but only one
  // route executes the copy at the canonical join before the next Step.
  const auto added_size = exhausted_join->offset.value - join.value;
  const auto shifted_next = abc::CodeOffset{next_step_offset.value + added_size};
  Check(std::ranges::find(body.tries, shifted_next, &abc::TryRegion::offset) != body.tries.end());
  branch.branch_target = shifted_next;
  branch.decoded.branch_delta = static_cast<std::int64_t>(shifted_next.value) - branch.offset.value;
  const auto split = std::get<source::ArrayPatternBody>(fold());
  Check(split.sites.size() == original.sites.size() && split.folds.front().end.value == end.value + added_size);
  Check(std::ranges::find(split.source_pcs, filled_jump) != split.source_pcs.end());
  exhausted_join->decoded.operands[1].raw_bits = kOther;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
}

void AsyncSnapshot(const char* path) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::find_if(index.methods.begin(), index.methods.end(),
      [](const auto& candidate) { return candidate.name.ends_with("read"); });
  Check(method != index.methods.end() && method->code.has_value());
  const auto type = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(type.value)));
  const auto decoded = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));

  std::vector<abc::CodeOffset> origins;
  std::vector<analysis::AwaitSite> awaits;
  auto body = std::get<abc::MethodBody>(source::ProveAsyncCompletion(decoded, frame,
      &origins, &awaits, header.profile, source::ResourceFailureScope::kExcluded));
  const source::GeneratorNames names{*file, header, index, method->offset};
  const auto fold = [&] { return source::NormalizeArrayPatterns(body, origins, frame, names); };
  const auto original = std::get<source::ArrayPatternBody>(fold());
  Check(original.folds.size() == 1 && original.sites.size() == 4);
  const auto original_body = body;
  const auto original_origins = origins;
  const auto find = [&](abc::CodeOffset pc) {
    return std::lower_bound(body.instructions.begin(), body.instructions.end(), pc,
        [](const auto& site, auto key) { return site.offset < key; });
  };
  constexpr std::uint8_t kRestored = 22, kSaved = 37, kOther = 36;
  const auto continuation = find(original.folds.front().end);
  Check(body.instructions.end() - continuation > 2);
  auto& observed = (continuation + 2)->decoded;
  Check(observed.opcode == abc::Opcode::kLDA_V8 && observed.operands[0].raw_bits == kSaved);
  observed.operands[0].raw_bits = kRestored;
  // The close replay writes v37 into v22 on some routes. Put both values
  // equal at acquisition, across the two incoming paths, and observe v22
  // in the retained continuation. Existing saves for other slots still run.
  const auto acquire = find(original.folds.front().begin);
  Check(acquire - body.instructions.begin() >= 3);
  const auto fallthrough = SplitPatternEntry(body, origins, (acquire - 3)->offset, kRestored, kSaved);
  const auto joined = fold();
  const auto* joined_body = std::get_if<source::ArrayPatternBody>(&joined);
  Check(joined_body && joined_body->folds.size() == 1 && joined_body->sites.size() == 4);
  body.instructions[fallthrough].decoded.operands[1].raw_bits = kOther;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = original_body;
  origins = original_origins;

  // At the rethrow from IteratorClose, v9 must still hold its saved value.
  // Substituting the other snapshot changes the outer catch frame.
  constexpr abc::CodeOffset kRestore{1798};
  const auto at = std::lower_bound(origins.begin(), origins.end(), kRestore);
  Check(at != origins.end() && *at == kRestore);
  auto& copy = body.instructions[static_cast<std::size_t>(at - origins.begin())].decoded;
  Check(copy.opcode == abc::Opcode::kMOV_V8_V8 && copy.operands[0].raw_bits == 9 &&
      copy.operands[1].raw_bits == 16);
  copy.operands[1].raw_bits = 17;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
}

void CallSnapshot(const char* path) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::find_if(index.methods.begin(), index.methods.end(),
      [](const auto& candidate) { return candidate.name.ends_with("choose"); });
  Check(method != index.methods.end() && method->code.has_value());
  const auto type = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(type.value)));
  auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));
  const source::GeneratorNames names{*file, header, index, method->offset};
  const auto fold = [&] {
    return source::NormalizeArrayPatterns(body, {}, frame, names);
  };
  const auto original = std::get<source::ArrayPatternBody>(fold());
  Check(original.folds.size() == 1 && original.sites.size() == 4);
  const auto unmodified = body;

  const auto step = std::ranges::find_if(original.body.instructions,
      [&](const auto& site) { return site.offset == original.sites[1].pc; });
  Check(step != original.body.instructions.end());
  const auto step_pc = original.source_pcs[step - original.body.instructions.begin()];
  constexpr auto mov = static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4);
  constexpr auto undefined = static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED);
  // The existing snapshot saved v0 in v4 before acquiring the inner iterator.
  // Extra copies before the protected step only refresh the saved version.
  for (const std::size_t copies : {1, 2, 200, 201, 400}) {
    std::vector<std::uint8_t> prelude;
    for (std::size_t i = 0; i < copies; ++i) prelude.insert(prelude.end(), {mov, 0x04});
    if (copies != 1) prelude.push_back(undefined);
    body = unmodified;
    InsertStepJoin(body, step_pc, test::Body(prelude), false);
    const auto shifted = std::get<source::ArrayPatternBody>(fold());
    Check(shifted.sites.size() == original.sites.size() && shifted.folds.size() == 1);
  }
  body = unmodified;
  InsertStepJoin(body, step_pc, test::Body({mov, 0x04, mov, 0x24, undefined}), false);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  // A copy at the actual protected entry belongs to the replayed step.
  InsertStepJoin(body, step_pc, test::Body({mov, 0x04}));
  const auto protected_copy = std::get<source::ArrayPatternBody>(fold());
  const auto anchor = std::ranges::find_if(protected_copy.body.instructions,
      [&](const auto& site) { return site.offset == protected_copy.sites[1].pc; });
  Check(anchor != protected_copy.body.instructions.end());
  Check(protected_copy.source_pcs[anchor - protected_copy.body.instructions.begin()] == step_pc);
  body = unmodified;

  const auto save = std::find_if(body.instructions.begin(), body.instructions.end(), [](const auto& site) {
    const auto& op = site.decoded;
    return op.opcode == abc::Opcode::kMOV_V4_V4 && op.operands[0].raw_bits == 4 && op.operands[1].raw_bits == 0;
  });
  Check(body.instructions.end() - save > 2);
  // The following member call preserves v0 but cannot make v4 equal to it
  // if the original save copied another live value.
  save->decoded.operands[1].raw_bits = 2;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  save->decoded.operands[1].raw_bits = 0;

  // An overwrite of v0 after the save invalidates the version in v4. The
  // replaced reload took its value from acc's unchanged v3 copy.
  auto& reload = (save + 2)->decoded;
  Check(reload.opcode == abc::Opcode::kLDA_V8 && reload.operands[0].raw_bits == 3);
  const auto overwrite = test::Body({static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4), 0x20});
  Check(reload.size == overwrite.instructions.front().decoded.size);
  reload = overwrite.instructions.front().decoded;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
}

void ParameterBinding(const char* path) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::find_if(index.methods.begin(), index.methods.end(),
      [](const auto& candidate) { return candidate.name.ends_with("swap"); });
  Check(method != index.methods.end() && method->code.has_value());
  const auto type = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(type.value)));
  auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));
  const source::GeneratorNames names{*file, header, index, method->offset};
  const auto fold = [&] {
    return source::NormalizeArrayPatterns(body, {}, frame, names);
  };
  const auto original = std::get<source::ArrayPatternBody>(fold());
  Check(original.folds.size() == 1 && original.sites.size() == 4);
  const auto unmodified = body;
  const auto continuation = original.folds.front().end;
  const auto add_close_copies = [&](abc::RegisterId target, abc::RegisterId restored) {
    const auto source = frame.first_parameter;
    Check(target.value < 16 && source.value < 16 && restored.value < 16);
    const auto move = [&](abc::RegisterId input) {
      const auto operands = static_cast<std::uint8_t>(target.value | (input.value << 4));
      return test::Body({static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4), operands});
    };
    const auto bypass = std::find_if(body.instructions.begin() + 1, body.instructions.end(),
        [&](const auto& site) { return !site.decoded.conditional && site.branch_target == continuation &&
            (&site - 1)->decoded.opcode == abc::Opcode::kTHROW_IFNOTOBJECT_PREF_V8; });
    Check(bypass != body.instructions.end());
    const auto index = static_cast<std::size_t>(bypass - body.instructions.begin());
    auto copy = move(source);
    const auto width = copy.instructions.front().decoded.size;
    InsertStepJoin(body, continuation, std::move(copy));
    InsertStepJoin(body, body.instructions[index].offset, move(restored));
    auto& jump = body.instructions[index + 1];
    Check(jump.branch_target.has_value());
    jump.branch_target->value += width;
    jump.decoded.branch_delta = static_cast<std::int64_t>(jump.branch_target->value) - jump.offset.value;
  };
  Check(frame.parameters >= 3 && frame.function.has_value());
  const abc::RegisterId other{frame.first_parameter.value + 1};
  const abc::RegisterId observer{frame.first_parameter.value + 2};
  // The native pattern keeps one continuation. Another close route can
  // carry an equivalent copy into a live declared parameter before joining.
  add_close_copies(other, frame.first_parameter);
  Check(std::holds_alternative<source::ArrayPatternBody>(fold()));
  body = unmodified;
  add_close_copies(other, observer);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  add_close_copies(*frame.function, frame.first_parameter);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  body = unmodified;
  std::vector<abc::DecodedInstruction*> writes;
  for (auto& site : body.instructions)
    if (site.offset >= original.folds.front().begin && site.offset < original.folds.front().end &&
        site.decoded.opcode == abc::Opcode::kSTA_V8 &&
        site.decoded.operands[0].raw_bits == frame.first_parameter.value)
      writes.push_back(&site.decoded);
  Check(writes.size() == 2 && frame.parameters >= 2 && frame.function.has_value());

  // The exhausted route must still assign to the same declared parameter.
  writes.back()->operands[0].raw_bits = frame.first_parameter.value + 1;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  // Matching writes on both routes do not make a hidden slot declarable.
  for (auto* write : writes) write->operands[0].raw_bits = frame.function->value;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));

  body = unmodified;
  const auto seed_site = std::ranges::find(original.sites, analysis::PatternAction::kStep,
      &analysis::PatternSite::action);
  Check(seed_site != original.sites.end());
  const auto step = std::ranges::find(original.body.instructions, seed_site->pc,
      &abc::BodyInstruction::offset);
  Check(step != original.body.instructions.end());
  const auto entry = original.source_pcs.at(step - original.body.instructions.begin());
  const auto absent = std::find_if(body.instructions.rbegin(), body.instructions.rend(),
      [&](const auto& site) {
        return site.offset >= entry && site.offset < continuation &&
            site.decoded.opcode == abc::Opcode::kSTA_V8 &&
            site.decoded.operands[0].raw_bits == frame.first_parameter.value;
      });
  Check(absent != body.instructions.rend());
  // The exhausted arm can use a value initialized before Step. Removing
  // that definition would instead expose the incoming argument.
  constexpr auto self_copy = static_cast<std::uint8_t>(abc::Opcode::kMOV_V4_V4);
  absent->decoded = test::Body({self_copy, 0}).instructions.front().decoded;
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
  const auto waits_for_seed = body;
  constexpr auto undefined = static_cast<std::uint8_t>(abc::Opcode::kLDUNDEFINED);
  constexpr auto null = static_cast<std::uint8_t>(abc::Opcode::kLDNULL);
  constexpr auto save = static_cast<std::uint8_t>(abc::Opcode::kSTA_V8);
  const auto parameter = static_cast<std::uint8_t>(frame.first_parameter.value);
  InsertStepJoin(body, entry, test::Body({undefined, save, parameter}), false);
  const auto recovered = fold();
  const auto* seeded = std::get_if<source::ArrayPatternBody>(&recovered);
  Check(seeded && seeded->folds.size() == 1 && seeded->sites.size() == original.sites.size());
  body = waits_for_seed;
  InsertStepJoin(body, entry, test::Body({null, save, parameter}), false);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()));
}

void MixedBindingSurface() {
  using namespace source;
  using analysis::PatternAction;
  const SymbolId input{0}, record{1}, temporary{2}, assigned{3};
  const StmtId block{0}, acquire{1}, initialize{2}, write{3}, close{4};
  const ExprId iterable{0}, iterator{1}, acquisition{2}, first_step{3}, second_step{4}, finish{5};
  const ExprId acquire_record{6}, initialize_temporary{7}, write_existing{8};
  FunctionTree tree;
  tree.symbols.resize(4);
  tree.expressions = {{SymbolExpr{input}, {}}, {SymbolExpr{record}, {}},
      {ArrayPatternExpr{PatternAction::kAcquire, iterable}, {}},
      {ArrayPatternExpr{PatternAction::kStep, iterator}, {}},
      {ArrayPatternExpr{PatternAction::kStep, iterator}, {}},
      {ArrayPatternExpr{PatternAction::kClose, iterator}, {}},
      {AssignmentExpr{SymbolTarget{record}, acquisition}, {}},
      {AssignmentExpr{SymbolTarget{temporary}, first_step}, {}},
      {AssignmentExpr{SymbolTarget{assigned}, second_step}, {}}};
  tree.body = block;
  tree.children = {acquire, initialize, write, close};
  tree.statements = {{BlockStmt{{}, 0, 4, {}}, {}}, {ExpressionStmt{acquire_record}, {}},
      {ExpressionStmt{initialize_temporary}, {}}, {ExpressionStmt{write_existing}, {}},
      {ExpressionStmt{finish}, {}}};
  BindingInitializers bindings;
  bindings.statements.resize(tree.statements.size());
  bindings.statements[initialize.value] = BindingInitializer{
      temporary, initialize_temporary, DeclarationKind::kConst};
  bindings.scope_uses.resize(tree.symbols.size());
  auto& use = bindings.scope_uses[temporary.value];
  use.private_temporary = true;
  use.first = initialize;
  const auto project = [&] {
    return PlanArrayPatternSurfaces(tree, bindings, {}, {});
  };
  const auto mixed = project();
  Check(mixed.patterns.size() == 1 && mixed.patterns.front().initialize_private_targets);
  Check(mixed.targets[0].declaration && !mixed.targets[1].declaration);

  // A direct read during acquisition or a use through a closure could
  // observe the earlier declaration. Visible storage has no such permission.
  use.first = acquire;
  Check(project().patterns.empty());
  use.first = initialize;
  use.unlocated = true;
  Check(project().patterns.empty());
  use.unlocated = false;
  use.private_temporary = false;
  Check(project().patterns.empty());
}

void CopiedStepBindingSurface() {
  using namespace source;
  using analysis::PatternAction;
  const SymbolId input{0}, record{1}, temporary{2}, captured{3};
  const StmtId acquire{1}, discard{2}, advance{3}, publish{4}, close{5}, debug{6};
  FunctionTree tree;
  tree.symbols.resize(4);
  tree.symbols[temporary.value].kind = BindingKind::kCompilerTemporary;
  tree.symbols[captured.value].kind = BindingKind::kLocal;
  const auto expression = [&](TreeExpression node) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(node), {}});
    return id;
  };
  const auto read = [&](SymbolId symbol) { return expression(SymbolExpr{symbol}); };
  const auto store = [&](SymbolId target, ExprId value) { return expression(AssignmentExpr{SymbolTarget{target}, value}); };
  const auto pattern = [&](PatternAction action, SymbolId operand) {
    return expression(ArrayPatternExpr{action, read(operand)});
  };
  const auto acquisition = store(record, pattern(PatternAction::kAcquire, input));
  const auto dropped = pattern(PatternAction::kStep, record);
  const auto stepped = store(temporary, pattern(PatternAction::kStep, record));
  const auto carrier = read(temporary);
  const auto write = store(captured, carrier);
  const auto closing = pattern(PatternAction::kClose, record);
  tree.children = {acquire, discard, advance, publish, close};
  tree.statements = {{BlockStmt{{}, 0, 5, {}}, {}}, {ExpressionStmt{acquisition}, {}},
      {ExpressionStmt{dropped}, {}}, {ExpressionStmt{stepped}, {}}, {ExpressionStmt{write}, {}},
      {ExpressionStmt{closing}, {}}, {DebuggerStmt{}, {}}};
  BindingInitializers bindings;
  bindings.scope_uses.resize(tree.symbols.size());
  bindings.normal_stores.resize(tree.expressions.size());
  bindings.normal_stores[write.value] = 1;
  auto& use = bindings.scope_uses[temporary.value];
  use.first = advance;
  use.last = publish;
  use.private_temporary = true;
  use.references = BindingScopeUse::kDefinitionReadReferences;
  const auto project = [&] {
    return PlanArrayPatternSurfaces(tree, bindings, {}, {});
  };
  const auto recovered = project();
  Check(recovered.patterns.size() == 1 && recovered.patterns.front().close == close);
  Check(recovered.targets.size() == 2 && !recovered.targets[0].symbol);
  Check(recovered.targets[1].statement == publish && recovered.targets[1].symbol == captured &&
        recovered.targets[1].step_statement == advance);
  Check(std::get<ExprId>(recovered.members[publish.value]) == write);
  Check(std::holds_alternative<FoldedArrayPatternMember>(recovered.members[advance.value]));

  bindings.normal_stores[write.value] = 0;
  Check(project().patterns.empty());
  bindings.normal_stores[write.value] = 1;
  ++use.references;
  Check(project().patterns.empty());
  --use.references;
  for (const auto marker : {advance, publish}) {
    bindings.frame_markers = {marker};
    Check(project().patterns.empty());
  }
  bindings.frame_markers.clear();
  tree.expressions[carrier.value].expression = SymbolExpr{input};
  Check(project().patterns.empty());
  tree.expressions[carrier.value].expression = SymbolExpr{temporary};
  tree.children.insert(tree.children.begin() + 3, debug);
  ++std::get<BlockStmt>(tree.statements[tree.body.value].statement).child_count;
  Check(project().patterns.empty());

  // The binding plan transferred the original Step to a local module
  // assignment across its omitted, same-cell check.
  tree.symbols[captured.value].kind = BindingKind::kModule;
  tree.modules.push_back({captured, {}, ModuleAccess::kMutable, true});
  const auto guard = read(captured);
  tree.statements[debug.value].statement = ExpressionStmt{guard};
  bindings.evaluations.resize(tree.expressions.size(), ExpressionEvaluation::kRequired);
  bindings.omitted.resize(tree.statements.size());
  bindings.omitted[advance.value] = bindings.omitted[debug.value] = 1;
  bindings.replacements.resize(tree.expressions.size());
  bindings.replacements[carrier.value] =
      std::get<AssignmentExpr>(tree.expressions[stepped.value].expression).value;
  const auto transferred = project();
  Check(transferred.patterns.size() == 1 && transferred.targets.size() == 2 &&
        transferred.targets[1].symbol == captured && transferred.targets[1].statement == publish);
  tree.symbols[input.value].kind = BindingKind::kModule;
  tree.expressions[guard.value].expression = SymbolExpr{input};
  Check(project().patterns.empty());
  tree.expressions[guard.value].expression = SymbolExpr{captured, analysis::ModuleLoading::kLazy};
  Check(project().patterns.empty());
  tree.expressions[guard.value].expression = SymbolExpr{captured};
  bindings.omitted[debug.value] = 0;
  Check(project().patterns.empty());
}

void StepSnapshotPublicationSurface() {
  using namespace source;
  using analysis::PatternAction;
  const SymbolId input{0}, record{1}, element{2}, snapshot{3}, observed{4};
  const StmtId acquire{1}, first{2}, save{3}, copy{4}, second{5}, close{6};
  FunctionTree tree;
  tree.symbols.resize(5);
  tree.symbols[snapshot.value].temporary = TemporaryReason::kExceptionSnapshot;
  const auto expression = [&](TreeExpression node) {
    const ExprId id{static_cast<std::uint32_t>(tree.expressions.size())};
    tree.expressions.push_back({std::move(node), {}});
    return id;
  };
  const auto read = [&](SymbolId symbol) { return expression(SymbolExpr{symbol}); };
  const auto store = [&](SymbolId target, ExprId value) {
    return expression(AssignmentExpr{SymbolTarget{target}, value});
  };
  const auto pattern = [&](PatternAction action, SymbolId operand) {
    return expression(ArrayPatternExpr{action, read(operand)});
  };
  const auto acquisition = store(record, pattern(PatternAction::kAcquire, input));
  const auto stepped = store(element, pattern(PatternAction::kStep, record));
  const auto saved_value = read(element);
  const auto saved = store(snapshot, saved_value);
  const auto copied = store(observed, saved_value);
  const auto next = pattern(PatternAction::kStep, record);
  const auto closing = pattern(PatternAction::kClose, record);
  tree.children = {acquire, first, save, copy, second, close};
  tree.statements = {{BlockStmt{{}, 0, 6, {}}, {}}, {ExpressionStmt{acquisition}, {}},
      {ExpressionStmt{stepped}, {}}, {ExpressionStmt{saved}, {}}, {ExpressionStmt{copied}, {}},
      {ExpressionStmt{next}, {}}, {ExpressionStmt{closing}, {}}};
  BindingInitializers bindings;
  bindings.normal_stores.resize(tree.expressions.size());
  bindings.normal_stores[saved.value] = bindings.normal_stores[copied.value] = 1;
  bindings.evaluations.resize(tree.expressions.size(), ExpressionEvaluation::kRequired);
  bindings.evaluations[saved_value.value] = ExpressionEvaluation::kInert;
  const auto project = [&] { return PlanArrayPatternSurfaces(tree, bindings, {}, {}); };
  const auto recovered = project();
  Check(recovered.patterns.size() == 1 && recovered.targets.size() == 2);
  Check(recovered.targets[0].statement == first && recovered.targets[0].store_count == 2);
  Check(recovered.targets[1].statement == second && recovered.targets[1].store_count == 0);
  Check(recovered.stores.size() == 2 && recovered.stores[0].statement == save &&
        recovered.stores[1].statement == copy);
  Check(std::get<ExprId>(recovered.members[save.value]) == saved &&
        std::get<ExprId>(recovered.members[copy.value]) == copied);

  // Both writes precede the second Step. A missing normal-store proof or
  // a frame update at either site keeps the original effect boundary.
  bindings.normal_stores[copied.value] = 0;
  Check(project().patterns.empty());
  bindings.normal_stores[copied.value] = 1;
  bindings.frame_markers = {save};
  Check(project().patterns.empty());
}

void WriteFailureIterator(const char* path) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::ranges::find_if(index.methods,
      [](const auto& candidate) { return candidate.name.ends_with("run"); });
  Check(method != index.methods.end() && method->code.has_value());
  const auto type = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(type.value)));
  auto original = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));
  const source::GeneratorNames names{*file, header, index, method->offset};
  const auto fold = [&](const abc::MethodBody& body) {
    return source::NormalizeArrayPatterns(body, {}, frame, names);
  };
  const auto baseline = std::get<source::ArrayPatternBody>(fold(original));
  Check(baseline.folds.size() == 1 && baseline.sites.size() == 4);

  const auto first_free = frame.locals;
  AddLocals(original, frame, 2);
  const auto alias_slot = static_cast<std::uint8_t>(first_free);
  const auto temporary = static_cast<std::uint8_t>(first_free + 1);
  const auto acquire = std::ranges::find_if(original.instructions, [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kGETITERATOR_IMM8;
  });
  Check(original.instructions.end() - acquire >= 2 && (acquire + 1)->decoded.opcode == abc::Opcode::kSTA_V8);
  const auto iterator = static_cast<std::uint8_t>((acquire + 1)->decoded.operands[0].raw_bits);
  constexpr auto kMove = static_cast<std::uint8_t>(abc::Opcode::kMOV_V8_V8);
  std::vector<abc::CodeOffset> setters;
  for (const auto& site : original.instructions)
    if (site.decoded.opcode == abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8) setters.push_back(site.offset);
  Check(setters.size() == 2);

  // The first advance can replace its input flag with a different
  // register. Both the following step and a throwing setter need the
  // flag produced by the advance, never its initially false input.
  for (const auto incoming : {alias_slot, temporary}) {
    auto body = original;
    auto init = std::ranges::find_if(body.instructions, [](const auto& site) {
      return site.decoded.opcode == abc::Opcode::kLDFALSE;
    });
    Check(init != body.instructions.end());
    init = std::find_if(init + 1, body.instructions.end(), [](const auto& site) {
      return site.decoded.opcode == abc::Opcode::kLDFALSE;
    });
    Check(init != body.instructions.end() && (init + 1)->decoded.opcode == abc::Opcode::kSTA_V8);
    const auto output = (init + 1)->decoded.operands[0].raw_bits;
    (init + 1)->decoded.operands[0].raw_bits = incoming;
    const auto reads_flag = [output](const auto& site) {
      return site.decoded.opcode == abc::Opcode::kLDA_V8 && site.decoded.operands[0].raw_bits == output;
    };
    auto first = std::find_if(init + 2, body.instructions.end(), reads_flag);
    Check(first != body.instructions.end());
    // Optimized bytecode also snapshots the input on exceptional paths.
    for (auto copy = init + 2; copy != first; ++copy) {
      if (copy->decoded.opcode == abc::Opcode::kMOV_V8_V8 && copy->decoded.operands[1].raw_bits == output)
        copy->decoded.operands[1].raw_bits = incoming;
    }
    first->decoded.operands[0].raw_bits = incoming;
    Check(std::holds_alternative<source::ArrayPatternBody>(fold(body)));
    auto next = std::find_if(first + 1, body.instructions.end(), reads_flag);
    Check(next != body.instructions.end());
    next->decoded.operands[0].raw_bits = incoming;
    Check(std::holds_alternative<source::NoArrayPatternFold>(fold(body)));
  }

  for (const bool copy_chain : {false, true}) {
    auto body = original;
    const auto alias = copy_chain ? test::Body({kMove, temporary, iterator, kMove, alias_slot, temporary})
                                  : test::Body({kMove, alias_slot, iterator});
    for (auto setter = setters.rbegin(); setter != setters.rend(); ++setter)
      InsertStepJoin(body, *setter, alias);

    // Keep the normal close on the canonical register. The last call and
    // named read belong to the shared handler for the two retained setters.
    const auto last = [&](abc::Opcode opcode) {
      const auto at = std::ranges::find_if(body.instructions | std::views::reverse,
          [&](const auto& site) { return site.decoded.opcode == opcode; });
      Check(at != body.instructions.rend());
      return at.base() - 1;
    };
    const auto lookup = last(abc::Opcode::kLDOBJBYNAME_IMM8_ID16);
    const auto call = last(abc::Opcode::kCALLTHIS0_IMM8_V8);
    Check(lookup > body.instructions.begin() && call > lookup);
    auto& load = (lookup - 1)->decoded;
    Check(load.opcode == abc::Opcode::kLDA_V8 && load.operands[0].raw_bits == iterator);
    Check(call->decoded.operands[1].raw_bits == iterator);
    load.operands[0].raw_bits = alias_slot;
    call->decoded.operands[1].raw_bits = alias_slot;
    const auto replayed = fold(body);
    const auto* result = std::get_if<source::ArrayPatternBody>(&replayed);
    Check(result && result->folds.size() == 1 && result->sites.size() == 4);

    // One successful predecessor must never establish the handler's receiver.
    for (auto setter = body.instructions.begin() + 1; setter != body.instructions.end(); ++setter) {
      if (setter->decoded.opcode != abc::Opcode::kSTOBJBYNAME_IMM8_ID16_V8) continue;
      auto& save = (setter - 1)->decoded;
      Check(save.opcode == abc::Opcode::kMOV_V8_V8 && save.operands[0].raw_bits == alias_slot);
      const auto original_source = save.operands[1].raw_bits;
      save.operands[1].raw_bits = setter->decoded.operands[2].raw_bits;
      Check(std::holds_alternative<source::NoArrayPatternFold>(fold(body)));
      save.operands[1].raw_bits = original_source;
    }
  }
}

void RestStoreInStep(const char* path, bool has_prefix) {
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto method = std::ranges::find_if(index.methods, [](const auto& candidate) { return candidate.name.ends_with("run"); });
  Check(method != index.methods.end() && method->code);
  const auto call = std::get<abc::CallType>(abc::ReadCallType(*file, header, index, method->annotations));
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(method->code->registers,
      method->code->arguments, abc::DecodeCallFlags(call.value)));
  auto body = std::get<abc::MethodBody>(abc::DecodeMethodBody(*file, header.profile, *method->code));
  const source::GeneratorNames names{*file, header, index, method->offset};
  std::optional<source::ArrayRestStoreGap> gap;
  const auto fold = [&] { return source::NormalizeArrayPatterns(body, {}, frame, names, &gap); };
  Check(std::holds_alternative<source::ArrayPatternBody>(fold()) && !gap);

  // Split the first advance's output flag from the input. The collector
  // reads the new slot while exception snapshots use separate copies.
  if (has_prefix) {
    const auto first = std::ranges::find_if(body.instructions, [](const auto& s) {
      return s.decoded.opcode == abc::Opcode::kCALLTHIS0_IMM8_V8;
    });
    const auto read = std::find_if(first, body.instructions.end(), [](const auto& s) {
      return s.decoded.opcode == abc::Opcode::kLDOBJBYNAME_IMM8_ID16;
    });
    Check(read != body.instructions.end() && std::next(read) != body.instructions.end());
    const auto start = std::next(read) - body.instructions.begin();
    Check(body.instructions[start].decoded.opcode == abc::Opcode::kSTA_V8);
    const auto old = body.instructions[start].decoded.operands[0].raw_bits;
    for (const auto extra : {1U, 3U}) {
      auto split = body;
      auto expanded = frame;
      AddLocals(split, expanded, extra);
      const auto replacement = expanded.locals - 1;
      for (auto& site : std::span(split.instructions).subspan(start)) {
        auto& ins = site.decoded;
        for (std::size_t i = 0; i < ins.operand_count; ++i) {
          auto& operand = ins.operands[i];
          if (operand.kind == abc::OperandKind::kRegister && operand.raw_bits == old)
            operand.raw_bits = replacement;
        }
      }
      const auto check = [&] { return source::NormalizeArrayPatterns(split, {}, expanded, names); };
      Check(std::holds_alternative<source::ArrayPatternBody>(check()));
      split.instructions[start].decoded.operands[0].raw_bits = old;
      Check(std::holds_alternative<source::NoArrayPatternFold>(check()));
    }
  }

  // Move the existing Set and its backedge before the rest step's try end.
  // Preserve all branch destinations and handler bodies. Only dispatch from
  // the collector's active iteration changes.
  const auto store = std::ranges::find_if(body.instructions, [](const auto& site) {
    return site.decoded.opcode == abc::Opcode::kSTOBJBYVALUE_IMM8_V8_V8;
  });
  Check(store != body.instructions.end());
  const auto backedge = std::find_if(store, body.instructions.end(), [&](const auto& site) {
    return site.branch_target && *site.branch_target < store->offset;
  });
  Check(backedge != body.instructions.end() && std::next(backedge) != body.instructions.end());
  const auto step = std::ranges::find(body.tries, *backedge->branch_target, &abc::TryRegion::offset);
  Check(step != body.tries.end());
  const abc::CodeOffset old_step_end{step->offset.value + step->length};
  const auto step_end = std::ranges::find(body.instructions, old_step_end, &abc::BodyInstruction::offset);
  Check(step_end < store && step->handler_count == 1);
  auto& handler = body.handlers.at(step->first_handler);
  const auto old_store = store->offset, old_exit = std::next(backedge)->offset;
  const auto old_body_end = body.instructions.back().offset.value + body.instructions.back().decoded.size;
  const auto old_handler = handler.offset;
  std::rotate(step_end, store, std::next(backedge));
  std::vector<std::optional<abc::CodeOffset>> offsets(old_body_end + 1);
  abc::CodeOffset cursor{};
  for (auto& site : body.instructions) {
    offsets[site.offset.value] = cursor;
    site.offset = cursor;
    cursor.value += site.decoded.size;
  }
  offsets[old_body_end] = cursor;
  const auto map = [&](abc::CodeOffset pc) { return offsets.at(pc.value).value(); };
  for (auto& site : body.instructions) if (site.branch_target) {
    site.branch_target = map(*site.branch_target);
    site.decoded.branch_delta = static_cast<std::int64_t>(site.branch_target->value) - site.offset.value;
  }
  const auto rebase = [&](auto& range, bool moved_store_boundary = false) {
    auto end = abc::CodeOffset{range.offset.value + range.length};
    if (moved_store_boundary && end == old_store) end = old_exit;
    range.offset = map(range.offset);
    range.length = map(end).value - range.offset.value;
  };
  for (auto& region : body.tries) rebase(region);
  for (auto& candidate : body.handlers) rebase(candidate, &candidate == &handler);
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()) && gap && gap->store == map(old_store));
  const auto project = [&] {
    return source::NormalizeArrayPatterns(body, {}, frame, names, nullptr,
        source::RestClosePolicy::kAllowApproximate);
  };
  const auto projected = std::get<source::ArrayPatternBody>(project());
  Check(projected.approximate_rest_close);
  CheckExplicitRestStore(*file, header, index, *method, body, *gap, projected);

  // Failing Step must really leave the close guard in the exhausted state.
  const auto mark_done = std::ranges::find_if(body.instructions, [&](const auto& site) {
    return site.offset >= map(old_handler) && site.offset < map(old_exit) && site.decoded.opcode == abc::Opcode::kLDTRUE;
  });
  Check(mark_done != body.instructions.end());
  mark_done->decoded = test::Body({static_cast<std::uint8_t>(abc::Opcode::kLDFALSE)}).instructions.front().decoded;
  gap.reset();
  Check(std::holds_alternative<source::NoArrayPatternFold>(fold()) && !gap);
  Check(std::holds_alternative<source::NoArrayPatternFold>(project()));
}

void CheckIndexedPatternFlow() {
  using Op = abc::Opcode;
  const auto op = [](Op code) { return static_cast<std::uint8_t>(code); };
  // v1 is killed before the back edge. v2 is needed only by the handler.
  auto body = test::Body({op(Op::kLDA_V8), 0, op(Op::kSTA_V8), 1,
      op(Op::kJEQZ_IMM8), 0xfc, op(Op::kLDA_V8), 1, op(Op::kRETURN),
      op(Op::kLDA_V8), 2, op(Op::kRETURN)});
  body.tries.push_back({{0}, 4, 0, 1});
  body.handlers.push_back({{}, body.instructions[5].offset, 3});
  source::ArrayPatternFlow flow(body, std::pmr::new_delete_resource());
  Check(!flow.ExternalEntry(0, 2));
  const std::array<abc::RegisterId, 3> slots{{{0}, {1}, {2}}};
  const auto check = [&] {
    const auto live = flow.Live(slots);
    Check(live[0] == 5 && live[1] == 5 && live[2] == 7 && live[3] == 2);
    Check(!live[4] && live[5] == 4 && !live[6]);
  };
  check();
  const std::array<abc::RegisterId, 1> unused{{{3}}};
  Check(std::ranges::all_of(flow.Live(unused), [](auto word) { return word == 0; }));
  check();
  auto external = body;
  external.instructions[2].branch_target = external.instructions[1].offset;
  source::ArrayPatternFlow other(external, std::pmr::new_delete_resource());
  Check(other.ExternalEntry(0, 2) == external.instructions[1].offset);
  Check(!other.ExternalEntry(0, 3));
}

void CheckPatternRegions() {
  abc::MethodBody body;
  body.tries = {{{20}, 3, 0, 1}, {{10}, 10, 1, 1}, {{0}, 10, 2, 1},
                {{10}, 10, 3, 1}, {{12}, 2, 4, 1}, {{1}, 25, 5, 1}};
  for (auto pc : {10u, 20u, 30u, 40u, 15u, 50u}) body.handlers.push_back({{}, {pc}, 1});
  source::ArrayPatternRegions regions(body);
  std::vector<std::size_t> equal;
  for (const auto& entry : regions.StartingAt({10})) equal.push_back(entry.region);
  Check(equal == std::vector<std::size_t>{1, 3});
  std::vector<bool> folded(body.tries.size());
  const std::size_t outside[] = {0};
  Check(!regions.Closed({10}, {20}, outside, folded));
  folded[4] = true;
  Check(!regions.Closed({10}, {20}, {}, folded));
  folded[1] = true;
  Check(regions.Closed({10}, {20}, outside, folded));
  Check(std::ranges::is_permutation(regions.Enclosing(), std::vector<std::size_t>{1, 3, 5}));
  const std::size_t skip[] = {0, 1, 3, 5};
  Check(regions.Closed({10}, {20}, skip, folded) && regions.Enclosing().empty());
  Check(!regions.Closed({10}, {20}, {}, folded));
}

int main(int argc, char** argv) {
  CheckPatternRegions();
  CheckIndexedPatternFlow();
  if ((argc == 3 || argc == 4) && std::string_view(argv[1]) == "--protected-rest") {
    RestStoreInStep(argv[2], argc == 4 && std::string_view(argv[3]) == "--prefix");
    return 0;
  }
  if (argc == 2) {
    WriteFailureIterator(argv[1]);
    return 0;
  }
  const bool no_reload = argc == 6 && std::string_view(argv[5]) == "--no-reload";
  Check(argc == 5 || no_reload);
  Acquisition(argv[1], no_reload ? AcquisitionLayout::kWithoutReload : AcquisitionLayout::kWithReload);
  AsyncSnapshot(argv[2]);
  CallSnapshot(argv[3]);
  ParameterBinding(argv[4]);
  MixedBindingSurface();
  CopiedStepBindingSurface();
  StepSnapshotPublicationSurface();
}
