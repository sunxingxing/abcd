#include "concurrent_print.h"
#include "member_key.h"
#include "tree_print_trace.h"
#include "tree_print_tokens.h"
#include "borrowed_print_trees.h"
#include "record_print_sink.h"
#include "record_positions.h"
#include "prefix_capture.h"
#include "record_close_frames.h"
#include "record_host.h"
#include "abcd/analysis/detail/prepaid_shared.h"
#include "abcd/analysis/exception_binding_view.h"
#include "abcd/source/counting_sink.h"
#include "cell_names.h"
#include "deferred_failure.h"
#include "record_tree.h"
#include "method_performance.h"
#include "family_route_failure.h"
#include "runtime_name.h"
#include "sendable_module_binding.h"
#include "sendable_metadata.h"
#include "abcd/source/module_exports.h"

#include <algorithm>
#include <numeric>
#include <limits>
#include <sstream>
#include <type_traits>
#include "function_file.h"
#include "environment_cleanup.h"
#include "family_tree.h"
#include "function_context.h"
#include "abcd/analysis/transparent_rethrow.h"
#include "class_tree.h"
#include "class_self_deferred.h"
#include "class_prototype.h"
#include "creation_tree_context.h"
#include "creator_classes.h"
#include "descendant_classes.h"
#include "family_route_failure.h"
#include "family_print.h"
#include "function_tree.h"
#include "module_aliases.h"
#include "module_default_export.h"
#include "module_binding_name.h"
#include "../analysis/value_flow.h"
#include "abcd/source/module_enclosure.h"
#include "tree_constants.h"
#include "tree_globals.h"
#include "tree_semantics.h"
#include "abcd/source/scalar_expression.h"
#include "abcd/source/string_literal.h"
#include "abcd/source/tree_printer.h"

namespace abcd::source {
namespace {
void AppendSourceComment(std::string& output, std::string_view source, std::size_t limit,
                         std::string_view heading) {
  if (source.empty()) return;
  const auto start = output.size();
  if (!start) output.append(heading);
  for (std::size_t first = 0, at = 0; at < source.size();) {
    const auto rest = source.substr(at);
    const std::size_t ending = rest.starts_with("\r\n") ? 2 : rest.starts_with('\n') || rest.starts_with('\r') ? 1 :
        rest.starts_with("\xe2\x80\xa8") || rest.starts_with("\xe2\x80\xa9") ? 3 : 0;
    if (!ending && at + 1 < source.size()) { ++at; continue; }
    const auto end = at + std::max<std::size_t>(1, ending);
    const auto line = source.substr(first, end - first);
    constexpr std::string_view prefix = "// ";
    if (output.size() > limit || prefix.size() > limit - output.size() ||
        line.size() > limit - output.size() - prefix.size()) {
      output.resize(start);
      return;
    }
    output.append(prefix).append(line);
    first = at = end;
  }
}

// One prefix ends at the first retained conversion. A later key may observe
// that conversion's user effects, so it cannot reuse the first prefix value.
void AppendPrivateKeyInput(std::string& output, const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::MethodPosition entry, RouteInputIdentity identity,
    const FileFunction& parent, const GlobalScope& scope, MethodElapsed& elapsed,
    std::size_t limit, std::size_t scratch_bytes) {
  if (!limit || !scratch_bytes || !parent.cleanup || !parent.record_prefix_gap ||
      !parent.record_prefix_gap->class_signature) return;
  const auto& gap = *parent.record_prefix_gap;
  const auto members = parent.cleanup->Proof().PrivateMemberCreationsAt(gap.class_signature->ClassSite());
  const PrivateMemberCreation* first = nullptr;
  std::optional<abc::CodeOffset> conversion;
  for (const auto& member : members) {
    const auto* key = std::get_if<ComputedPrivateMemberKey>(&member.key);
    if (key && key->conversion && (!conversion || *key->conversion < *conversion)) {
      first = &member;
      conversion = key->conversion;
    }
  }
  if (!first) return;
  MethodTiming timer(index.methods[entry.value].offset, elapsed);
  MethodTiming::Checkpoint();
  const auto budget = analysis::SemanticBudget{std::min(scratch_bytes, analysis::SemanticBudget{}.bytes)};
  const auto ordinal = static_cast<std::size_t>(first - members.data());
  auto prepared = VerifiedFunction::PreparePrivateKeyInput(file,header,index,entry,identity,parent,ordinal,&scope,budget);
  const auto* verified = std::get_if<VerifiedFunction>(&prepared);
  if (!verified || verified->AllocatedBytes() >= budget.bytes) return;
  const auto room = budget.bytes - verified->AllocatedBytes();
  std::ostringstream text;
  const auto emitted = PrintFunctionTree(verified->Tree(),text,{std::min(limit,room/2)},
      {room/2,budget.work},&scope,verified->Flow().original.get());
  const auto* printed = std::get_if<PrintedFunction>(&emitted);
  timer.Finish();
  if (printed && !printed->incomplete) {
    const auto heading = "// Recovered input for " + UnresolvedMemberKeyName(first->installation) +
        " before ToPropertyKey at PC " + std::to_string(conversion->value) + "\n";
    AppendSourceComment(output,text.view(),limit,heading);
  }
}

// Follow the original store through the checked working operation and cell
// to the parent AST's actual declaration. A coincident slot number or name
// carries no identity across the projection boundary.
std::optional<PrefixCaptureBinding> BindPrefixCapture(const FileFunction& parent, const RecordPrefixGap& gap,
    const ConstructedFunction& result, const CellPlan& cells, const CaptureInitialization& capture) {
  if (capture.allocation >= gap.begin || capture.store >= gap.begin) return {};
  const auto& graph = parent.values.graph;
  const auto& instructions = parent.input.Input().instructions;
  const auto store = std::ranges::lower_bound(instructions,capture.store,{},&analysis::SemanticInstruction::pc);
  if (store == instructions.end() || store->pc != capture.store) return {};
  const auto site = static_cast<std::size_t>(store - instructions.begin());
  if (site >= graph.input.sites.size() || !graph.input.sites[site]) return {};
  const auto op = graph.input.sites[site]->value;
  if (op >= cells.operations.size() || !cells.operations[op] ||
      op >= graph.ops.size() || !std::holds_alternative<analysis::ValueLexicalStore>(graph.ops[op].operation))
    return {};
  const auto cell = cells.operations[op]->value;
  const auto& original = *result.flow->original;
  if (cell >= cells.cells.size() || cell >= original.cells->bindings.size() ||
      op >= original.operations.size() || !original.operations[op].write) return {};
  const auto* local = std::get_if<AllocatedCell>(&cells.cells[cell].storage);
  const auto& source = original.cells->bindings[cell];
  const auto wrote_source = std::visit([&](auto site) {
    const auto& definitions = [&]() -> const std::vector<std::optional<OriginalSourceDefinition>>& {
      if constexpr (std::is_same_v<decltype(site),ExprId>) return original.definitions;
      else return original.declarations;
    }();
    return site.value < definitions.size() && definitions[site.value] &&
        definitions[site.value]->binding == source.binding;
  }, *original.operations[op].write);
  if (!wrote_source) return {};
  if (!local || local->slot.value != capture.address.slot.value || local->allocation.value >= graph.ops.size() ||
      !source.activation || source.activation->operation != local->allocation || !source.declaration ||
      source.binding.value >= result.tree.symbols.size()) return {};
  const auto& origin = graph.origins[graph.ops[local->allocation.value].origin.value];
  if (origin.original.value_or(origin.pc) != capture.allocation) return {};
  const auto& symbol = result.tree.symbols[source.binding.value];
  if (symbol.kind != BindingKind::kLocal || symbol.name.value >= result.tree.names.size()) return {};
  return PrefixCaptureBinding{&result.tree,capture.creation,capture.store,capture.address,
      {result.tree.owner,source.binding},result.tree.names[symbol.name.value]};
}

void AppendPrefixCaptureBindings(std::string& output, std::vector<PrefixCaptureBinding>& bindings,
    const FileFunction& parent, const RecordPrefixGap& gap,
    const ConstructedFunction& result, const CellPlan& cells, std::size_t limit) {
  if (!limit || !parent.cleanup || !gap.class_signature || !result.flow ||
      !result.flow->original || !result.flow->original->cells) return;
  const auto& cleanup = parent.cleanup->Proof();
  const auto klass = gap.class_signature->ClassSite();
  const auto members = cleanup.PrivateMemberCreationsAt(klass);
  if (members.size() >= limit / sizeof(abc::CodeOffset)) return;
  std::vector<abc::CodeOffset> creations;
  creations.reserve(members.size()+1);
  creations.push_back(klass);
  for (const auto& member : members) creations.push_back(member.creation);
  std::ranges::sort(creations);
  const auto duplicate = std::ranges::unique(creations);
  creations.erase(duplicate.begin(),duplicate.end());
  for (const auto creation : creations) {
    for (const auto& capture : cleanup.CaptureInitializationsAt(creation)) {
      MethodTiming::Poll();
      const auto binding = BindPrefixCapture(parent,gap,result,cells,capture);
      if (!binding || !IsSourceIdentifier(binding->name)) continue;
      const auto name = binding->name;
      if (bindings.size() >= limit/sizeof(PrefixCaptureBinding)) return;
      const auto heading = "// Outer capture at PC " + std::to_string(creation.value) +
          ", depth " + std::to_string(capture.address.depth.value) +
          ", slot " + std::to_string(capture.address.slot.value) +
          " uses prefix store PC " + std::to_string(capture.store.value) + " (source binding ";
      constexpr std::string_view ending = ")\n";
      auto room = limit - output.size();
      if (heading.size()+ending.size() > room || name.size() > room-heading.size()-ending.size()) return;
      output.append(heading);
      for (const auto unit : name) output.push_back(static_cast<char>(unit));
      output.append(ending);
      bindings.push_back(*binding);
    }
  }
}

void AppendPrivateClassSignatures(std::string& output, std::string& bodies, const RecordPrefixGap& gap,
    const EnvironmentCleanup& cleanup, const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& sites, const analysis::FunctionCreationSites& functions,
    abc::EntityOffset creator, RouteInputIdentity identity,
    FamilySourceDestination destination, std::size_t limit, std::size_t scratch_bytes,
    bool fields_published, std::span<const PrefixCaptureBinding> captures) {
  const auto& signature = *gap.class_signature;
  if (signature.Constructor().value >= index.methods.size() ||
      roles.At(signature.Constructor()) != analysis::MethodRole::kConstructor || output.size() >= limit) return;
  const auto& constructor = index.methods[signature.Constructor().value];
  const auto name = RuntimeName(constructor);
  if (!name || !IsSourceIdentifier(*name)) return;
  const auto append = [&](std::string_view text) {
    if (text.size() > limit-output.size()-bodies.size()) return false;
    output.append(text);
    return true;
  };
  const auto parameters = [&](std::uint32_t count) {
    if (!append("(")) return false;
    for (std::uint32_t i = 0; i < count; ++i)
      if ((i && !append(", ")) || !append("$arg") || !append(std::to_string(i))) return false;
    return append(");\n");
  };
  const auto begin = output.size();
  if (!append("\nRecovered class signatures for ") || !append(*name) ||
      !append(" (bodies omitted, parameter names synthesized)\n  constructor") || !parameters(signature.Frame().parameters)) {
    output.resize(begin);
    return;
  }
  const auto append_member = [&](std::u16string_view key, abc::ClassPlacement placement,
                                 abc::ClassMethodKind kind, CallableKind callable, std::uint32_t count,
                                 const PrivateMemberCreation* installation = nullptr) {
    const auto line = output.size();
    const auto* computed = installation ? std::get_if<ComputedPrivateMemberKey>(&installation->key) : nullptr;
    const auto print_key = [&] {
      if (computed) return append("[") && append(UnresolvedMemberKeyName(installation->installation)) && append("]");
      if (IsSourceIdentifier(key)) {
        for (const auto unit : key) {
          const char ascii = static_cast<char>(unit);
          if (!append({&ascii,1})) return false;
        }
        return true;
      }
      std::ostringstream quoted;
      if (!std::holds_alternative<std::size_t>(WriteStringLiteral(key,quoted,{limit-output.size()}))) return false;
      const auto text = std::move(quoted).str();
      // Preserve the exact property key without closing the enclosing comment.
      for (std::size_t i=0; i<text.size(); ++i) {
        const auto ch = text[i];
        if (!append(ch == '/' && i && text[i-1] == '*' ? std::string_view{"\\u002f"} : std::string_view{&ch,1}))
          return false;
      }
      return true;
    };
    bool complete = append("  ") &&
        (placement != abc::ClassPlacement::kStatic || append("static ")) &&
        (!IsAsyncCallable(callable) || append("async ")) &&
        (!IsGeneratorCallable(callable) || append("*")) &&
        (kind != abc::ClassMethodKind::kGetter || append("get ")) &&
        (kind != abc::ClassMethodKind::kSetter || append("set ")) &&
        print_key() && parameters(count);
    if (complete && computed) {
      complete = append("    ") && append(UnresolvedMemberKeyName(installation->installation)) &&
          append(": unresolved property key operand at installation PC ") &&
          append(std::to_string(installation->installation.value)) &&
          (!computed->conversion || (append(", ToPropertyKey at PC ") &&
              append(std::to_string(computed->conversion->value)))) && append("\n");
    }
    if (!complete) output.resize(line);
    return complete;
  };
  analysis::SemanticBudget remaining{limit-output.size()};
  std::vector<std::uint16_t> declared;
  const auto append_body = [&](abc::CodeOffset creation, const abc::MethodInfo& method,
                              ClassTreeContext* context) {
    if (!fields_published || (context && context->Callable() != CallableKind::kMethod &&
        context->Callable() != CallableKind::kGeneratorMethod)) return;
    const auto uses = std::ranges::equal_range(gap.private_field_uses, std::pair{creation, method.offset}, {},
        [](const auto& use) { return std::pair{use.creation, use.method}; });
    if (uses.empty() && context) return;
    if (declared.empty()) {
      // The declarations retain initializer order, so keep a separate small
      // membership index only when a member body actually needs it.
      if (gap.private_field_declarations.size() > scratch_bytes / sizeof(std::uint16_t)) return;
      declared.reserve(gap.private_field_declarations.size());
      if (declared.capacity() > scratch_bytes / sizeof(std::uint16_t)) return;
      scratch_bytes -= declared.capacity()*sizeof(std::uint16_t);
      for (const auto& field : gap.private_field_declarations) declared.push_back(field.ordinal);
      std::ranges::sort(declared);
    }
    const auto room = limit-output.size()-bodies.size();
    if (bodies.capacity() >= scratch_bytes || output.capacity() >= scratch_bytes-bodies.capacity()) return;
    const auto available = scratch_bytes-bodies.capacity()-output.capacity();
    if (static_cast<std::size_t>(uses.size()) > available / sizeof(analysis::PrivateFieldSite)) return;
    std::vector<analysis::PrivateFieldSite> fields;
    fields.reserve(uses.size());
    if (fields.capacity() > available / sizeof(analysis::PrivateFieldSite)) return;
    for (const auto& use : uses) if (use.action)
      fields.push_back({use.pc, use.address, {creator, signature.ClassSite(), use.field}, *use.action});
    if (fields.empty() && context) return;
    try {
      MethodElapsed elapsed;
      MethodTiming timer(method.offset,elapsed);
      const analysis::SemanticBudget method_budget{
          std::min(analysis::SemanticBudget{}.bytes,available-fields.capacity()*sizeof(analysis::PrivateFieldSite)),
          remaining.work};
      const auto at = std::ranges::equal_range(captures,creation,{},&PrefixCaptureBinding::creation);
      auto prepared = context
          ? VerifiedFunction::PreparePrivateClassMember(file,header,index,std::move(*context),fields,method_budget,
                std::span<const PrefixCaptureBinding>(at.begin(),at.end()))
          : VerifiedFunction::PreparePrivateClassConstructor(file,header,index,signature,identity,creator,fields,method_budget);
      const auto* verified = std::get_if<VerifiedFunction>(&prepared);
      if (!verified || verified->AllocatedBytes() >= method_budget.bytes) return;
      const auto print_room = method_budget.bytes - verified->AllocatedBytes();
      std::ostringstream text;
      const auto printed = PrintPrivateClassMember(*verified,declared,text,
          {std::min(room,print_room/2)},{print_room/2,remaining.work});
      timer.Finish();
      if (std::holds_alternative<PrintedFunction>(printed))
        AppendSourceComment(bodies,text.view(),limit-output.size(),"// Recovered Ark class member bodies\n");
    } catch (const MethodTimeout&) {
      // A recoverable member gap cannot discard the verified module prefix.
    }
  };
  append_body(signature.ClassSite(),constructor,nullptr);
  for (const auto& member : cleanup.BufferedMembersAt(signature.ClassSite())) {
    if (remaining.work == 0 || output.size()+bodies.size() >= limit) return;
    --remaining.work;
    if (member.method.value >= index.methods.size()) continue;
    const auto& method = index.methods[member.method.value];
    if (method.owner_offset != constructor.owner_offset) continue;
    const auto occurrence = sites.FindOccurrence(method.offset,creator,signature.ClassSite(),member.property);
    if (!occurrence) continue;
    remaining.bytes = limit-output.size()-bodies.size();
    auto selected = ClassTreeContext::Resolve(file,header,index,lookup,roles,sites,*occurrence,
        identity,remaining,destination);
    auto* context = std::get_if<ClassTreeContext>(&selected);
    if (!context) continue;
    remaining.work -= context->Work();
    // Metadata without the default/rest proof cannot recover a shorter
    // runtime length as a source parameter list.
    if (context->Frame().parameters != context->Length()) continue;
    if (!append_member(context->Name(),context->Placement(),context->MemberKind(),context->Callable(),
                       context->Frame().parameters)) return;
    append_body(signature.ClassSite(),method,context);
  }
  std::optional<abc::PoolIndex> checked_prototype;
  bool is_prototype = false;
  for (const auto& member : cleanup.PrivateMemberCreationsAt(signature.ClassSite())) {
    if (remaining.work == 0 || output.size()+bodies.size() >= limit) return;
    --remaining.work;
    if (std::holds_alternative<std::monostate>(member.key)) continue;
    remaining.bytes = limit-output.size()-bodies.size();
    if (checked_prototype != member.prototype_key) {
      checked_prototype = member.prototype_key;
      is_prototype = CheckPrototypeKey(file,header,index,creator,*checked_prototype,remaining);
    }
    if (!is_prototype) continue;
    const auto targets = cleanup.PrivateTargetsAt(member.creation);
    if (targets.size() != 1 || targets.front().method.value >= index.methods.size()) continue;
    const auto& method = index.methods[targets.front().method.value];
    const auto occurrence = functions.FindOccurrence(method.offset,creator,member.creation);
    if (!occurrence) continue;
    std::optional<ClassTreeContext> selected_member;
    {
      const auto selected = CreationTreeContext::Resolve(file,header,index,lookup,roles,functions,*occurrence,
          identity,remaining,CreationContextMode::kMethodBody);
      const auto* context = std::get_if<CreationTreeContext>(&selected);
      if (!context) continue;
      remaining.work -= context->Work();
      if (context->Frame().parameters != context->Site().creation.length.value ||
          context->AllocatedBytes() > remaining.bytes) continue;
      remaining.bytes -= context->AllocatedBytes();
      std::optional<std::u16string> name;
      if (const auto* constant = std::get_if<abc::PoolIndex>(&member.key)) {
        auto decoded = ReadClassMemberKey(file,header,index,creator,*constant,remaining);
        auto* key = std::get_if<std::u16string>(&decoded);
        if (!key) continue;
        name.emplace(std::move(*key));
      }
      selected_member = ClassTreeContext::ResolvePrivateMember(*context,member,std::move(name));
    }
    if (!selected_member) continue;
    if (!append_member(selected_member->Name(),selected_member->Placement(),selected_member->MemberKind(),
        selected_member->Callable(),selected_member->Frame().parameters,&member)) return;
    append_body(member.creation,method,&*selected_member);
  }
}
}  // namespace

static RecordSourceResult BuildRecordTreeAttempt(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, RecordProgramBudget budget, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, bool metadata_names, bool& proposed_names,
    RecordPrintDiagnostics* diagnostics, const HostOperationBindings* host, RecordSourceMode mode,
    RecordPositionOutput position_output, PrivateEntryAttempt* private_entry) {
  const auto record_limit=budget.bytes;
  const auto lexical_bindings = mode == RecordSourceMode::kBindingDraft
      ? LexicalBindingMode::kDraft : LexicalBindingMode::kStrict;
  using Error = RecordProgramError;
  const auto fail = [](Error kind) { return RecordProgramFailure{kind, {}}; };
  // Record failure with the typed inner cause that produced it (S2).
  const auto fail_with = [&]<class E>(Error kind, const E& cause) {
    auto failure = fail(kind);
    CollectFailureCauses(cause, failure.causes);
    if constexpr (std::is_same_v<E, FunctionInputFailure>) {
      const auto detail = FamilyRouteFailure(FamilyPrepareFailure{FamilyFileFailure{FunctionFileFailure{cause}}});
      failure.internal_value = detail.internal_value;
      failure.non_executable = detail.non_executable;
      failure.method = detail.method; failure.pc = detail.pc; failure.working_pc = detail.working_pc;
    }
    if constexpr(std::is_same_v<E,TreePrintFailure>) { failure.concurrent=cause.concurrent; failure.printing=cause;failure.method=cause.location.method;failure.pc=cause.location.pc;failure.working_pc=cause.location.working_pc; }
    return failure;
  };
  // Record failure carrying the typed error alternative of a stage result.
  const auto fail_from = [&](Error kind, const auto& result) {
    auto failure = fail(kind);
    std::visit([&](const auto& alternative) {
      using T = std::decay_t<decltype(alternative)>;
      if constexpr (std::is_enum_v<T>) AppendFailureCause(failure.causes, alternative);
      else if constexpr (requires { alternative.kind; })
        if constexpr (std::is_enum_v<std::decay_t<decltype(alternative.kind)>>)
          CollectFailureCauses(alternative, failure.causes);
      if constexpr ((std::is_same_v<T, FunctionTreeFailure> || std::is_same_v<T, EvaluationFailure>)) {
        const auto detail = FamilyRouteFailure(alternative);
        failure.cell_parameter_default = detail.cell_parameter_default;
        failure.family_creation = detail.family_creation;
        failure.concurrent = detail.concurrent;
        failure.call_reference = detail.call_reference;
        failure.exception_region = detail.exception_region;
        failure.async = detail.async;
        failure.evaluation = detail.evaluation;
        failure.internal_value = detail.internal_value;
        failure.non_executable = detail.non_executable;
        failure.tree = detail.tree; failure.deferred = detail.deferred;
        failure.method = detail.method.value_or(index.methods[entry.value].offset);
        if (failure.evaluation && !failure.evaluation->location.method)
          failure.evaluation->location.method = failure.method;
        failure.working_pc = detail.working_pc;
        if (detail.pc) failure.pc = *detail.pc;
      }
    }, result);
    return failure;
  };
  try {
    const auto retain = [&](std::size_t bytes) {
      if (bytes > budget.bytes) throw fail(Error::kRecordBudget);
      budget.bytes -= bytes;
    };
    const auto module = context.ForOwner(file, record.offset);
    if (!module) return fail_with(Error::kModule, RecordModuleProofError::kOwner);
    const ModuleOwnerId owner{record.offset.value};
    ModuleBindingNames local_names;
    auto enclosed = ModuleEnclosure::Build(file, header, context, identity, owner, {budget.bytes}, &local_names);
    auto* enclosure = std::get_if<ModuleEnclosure>(&enclosed);
    if (!enclosure) {
      const auto error = std::get<ModuleEnclosureError>(enclosed);
      if (error == ModuleEnclosureError::kResourceLimit) return fail_with(Error::kResourceLimit, error);
      if (error == ModuleEnclosureError::kFileChanged) return fail_with(Error::kFileChanged, error);
      if (error == ModuleEnclosureError::kWorkLimit)
        return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
      return fail_with(Error::kModule, error);
    }
    retain(enclosure->AllocatedBytes());
    const auto external = enclosure->Names().size();
    // Reuse the wire slot grouping and duplicate-export validation. Source names
    // below are metadata-derived (including anonymous binding synthesis),
    // never names obtained from a paired source file.
    const auto exports = BuildModuleExports(file, header, *module,
        {std::min(budget.export_bytes, budget.bytes), budget.strings});
    const auto* slots = std::get_if<ModuleExports>(&exports);
    if (!slots) return fail_from(Error::kExport, exports);
    retain(slots->RetainedBytes());
    if (local_names.locals.size() != slots->slot_count() ||
        local_names.rows.size() != slots->Aliases().size()) return fail(Error::kExport);
    for (std::size_t row = 0; row < local_names.rows.size(); ++row)
      if (local_names.rows[row] != slots->Aliases()[row].slot.value) return fail(Error::kExport);
    // The phased root owns real handler arrivals and the successful Commit
    // of a Sendable module environment allocation. The class index limits
    // the latter census to actual Sendable class creators.
    std::optional<FunctionContext> entry_context;
    const auto& entry_method = index.methods[entry.value];
    const bool sendable_creator = classes && classes->CreatesSendableClass(entry_method.offset);
    if (functions && entry_method.code && (entry_method.code->try_count || sendable_creator)) {
      const auto& method = entry_method;
      auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code, {budget.bytes});
      auto* body = std::get_if<abc::MethodBody>(&decoded);
      if (!body) return fail_with(Error::kBody, std::get<abc::BodyFailure>(decoded));
      analysis::EraseTransparentRethrowRegions(*body);
      const std::uint64_t frame_size = std::uint64_t{method.code->registers} + method.code->arguments;
      const bool sendable_storage = sendable_creator && std::ranges::any_of(body->instructions, [&](const auto& instruction) {
        return std::holds_alternative<analysis::PushSendableEnvironment>(
            analysis::LiftLexicalInstruction(instruction.decoded, frame_size));
      });
      if (sendable_storage || (!body->tries.empty() && !OnlyEnvironmentCleanupHandlers(*body))) {
        const auto call = abc::ReadCallType(file, header, index, method.annotations, {budget.bytes});
        const auto* type = std::get_if<abc::CallType>(&call);
        if (!type) return fail_with(Error::kRead, std::get<abc::MetadataError>(call));
        const auto framed = abc::BuildFrameLayout(method.code->registers, method.code->arguments,
            abc::DecodeCallFlags(type->value));
        const auto* frame = std::get_if<abc::FrameLayout>(&framed);
        if (!frame) return fail(Error::kFrame);
        entry_context.emplace(EntryTreeContext{identity, entry, method.offset, *frame});
      }
    }
    std::optional<ConstructedFunction> entry_result;
    ConstructedFunction* result = nullptr;
    auto class_scope = RecordHostScope(host);
    bool needs_arkts = enclosure->Shared() || enclosure->HasLazy();
    const RecordPrefixGap* record_gap = nullptr;
    std::vector<std::uint8_t> uninitialized;
    std::size_t uninitialized_count = 0;
    const auto retain_uninitialized = [&](std::size_t slot) {
      if (!record_gap && identity.contract != SourceContract::kLanguageSourceV10)
        throw fail(Error::kInitializer);
      if (uninitialized.empty()) {
        retain(slots->slot_count());
        uninitialized.resize(slots->slot_count());
        retain(uninitialized.capacity() - uninitialized.size());
      }
      uninitialized[slot] = 1;
      ++uninitialized_count;
      if (!record_gap) needs_arkts = true;
    };
    const auto is_uninitialized = [&](std::size_t slot) {
      return slot >= external && slot - external < uninitialized.size() && uninitialized[slot - external];
    };
    if (identity.contract == SourceContract::kLanguageSourceV10)
      class_scope.family_destination = needs_arkts ? FamilySourceDestination::kArkTsModule :
          FamilySourceDestination::kJavaScriptModule;
    std::optional<ConstructedFamily> module_family;
    // class_scope.record_bindings borrows these until printing completes.
    std::vector<std::string> lexical_names;
    std::vector<std::string_view> lexical_views;
    std::optional<FileFunction> standalone;
    std::optional<FileFamily> family;
    MethodElapsed standalone_elapsed;
    FileFunction* function = nullptr;
    if (functions) {
      auto read = ReadFunctionFamily(file, header, index, lookup, roles, *functions, entry, identity,
          {budget.bytes}, &context, entry_context ? &*entry_context : nullptr, owner,
          FamilyClassMode::kRetainRoot, nullptr, {}, nullptr, classes, nullptr, {},
          class_scope.family_destination, SelectIteratorSurface(&class_scope), lexical_bindings,
          nullptr, nullptr, private_entry);
      if (const auto* error = std::get_if<FamilyFileFailure>(&read))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      family.emplace(std::get<FileFamily>(std::move(read)));
      retain(family->allocated_bytes);
      if (family->members.empty() || (family->members.front().function.Phase() != nullptr) != entry_context.has_value())
        return fail(Error::kBody);
      if (!entry_context) function = &family->members.front().function.Normal();
    } else {
      MethodTiming timing(index.methods[entry.value].offset, standalone_elapsed);
      auto loaded = ReadFunctionValues(file, header, index, entry, identity,
          InputCaptureMode::kClosed, {budget.bytes}, &context);
      timing.Finish();
      function = std::get_if<FileFunction>(&loaded);
      if (!function) {
        const auto& error = std::get<FunctionFileFailure>(loaded);
        if (const auto* values = std::get_if<FunctionValueFailure>(&error))
          return RouteRefusal{values->cause};
        return std::visit([&](const auto& failure) -> RecordSourceResult {
          using T = std::decay_t<decltype(failure)>;
          if constexpr (std::is_same_v<T, FunctionFileError>) {
            if (failure == FunctionFileError::kResourceLimit) return fail_with(Error::kResourceLimit, failure);
            if (failure == FunctionFileError::kChanged) return fail_with(Error::kFileChanged, failure);
          } else if constexpr (std::is_same_v<T, abc::MetadataError>) {
            if (failure == abc::MetadataError::kResourceLimit) return fail_with(Error::kResourceLimit, failure);
            if (failure == abc::MetadataError::kFileChanged) return fail_with(Error::kFileChanged, failure);
            if (failure == abc::MetadataError::kRead) return fail_with(Error::kRead, failure);
          }
          return fail_with(Error::kBody, failure);
        }, error);
      }
      standalone.emplace(std::move(*function)); function = &*standalone;
      retain(function->allocated_bytes);
    }
    if (function) record_gap = function->record_prefix_gap.get();
    std::string gap_notice, capture_notice;
    std::vector<EnvironmentCleanupSite> cleanup_sites;
    std::vector<std::u16string> names;
    std::vector<std::u16string> class_local_names;
    std::vector<NameEvidence> class_local_evidence;
    std::vector<SendableModuleBinding> class_slots;
    const auto aliases = slots->Aliases();
    // Reserve vector arenas and their possible growth allocation together;
    // payloads are charged separately. Name uniqueness uses sorted indices.
    constexpr std::size_t kEntryStorage = 2 * (3 * sizeof(std::u16string) +
        sizeof(ModuleSyntax) + 2 * sizeof(std::size_t));
    const auto entries = external + aliases.size() + module->indirect_exports.size();
    if (entries > budget.bytes / kEntryStorage) return fail(Error::kRecordBudget);
    retain(entries * kEntryStorage);
    names.reserve(external + slots->slot_count());
    for (const auto& name : enclosure->Names()) {
      retain(4 * (name.size() + 1) * sizeof(char16_t));
      names.emplace_back(name.begin(), name.end());
    }
    for (std::size_t slot = 0; slot < local_names.locals.size(); ++slot) {
      const auto& name = local_names.locals[slot];
      retain(4 * (name.size() + 1) * sizeof(char16_t));
      names.push_back(name);
    }
    if (names.size() != external + slots->slot_count()) return fail(Error::kExport);
    std::vector<std::size_t> order(names.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](auto a, auto b) { return names[a] < names[b]; });
    for (std::size_t i = 1; i < order.size(); ++i)
      if (names[order[i - 1]] == names[order[i]]) return fail(Error::kExport);
    // Direct reexports and local aliases share one public export namespace.
    // Star ambiguity is intentionally resolved by native ESM linking instead.
    std::vector<std::u16string> indirect_names;
    indirect_names.reserve(module->indirect_exports.size());
    std::vector<std::u16string_view> export_order;
    export_order.reserve(aliases.size() + module->indirect_exports.size());
    for (const auto& alias : aliases) export_order.push_back(alias.exported);
    for (const auto& item : module->indirect_exports) {
      auto read = abc::ReadStringEntity(file, header, item.exported, budget.strings);
      auto* name = std::get_if<std::u16string>(&read);
      if (!name) return fail(Error::kRead);
      retain((name->capacity() + 1) * sizeof(char16_t));
      indirect_names.push_back(std::move(*name));
      export_order.push_back(indirect_names.back());
    }
    std::sort(export_order.begin(), export_order.end());
    if (std::adjacent_find(export_order.begin(), export_order.end()) != export_order.end())
      return fail(Error::kExport);
    if (!entry_context) {
    MethodTiming timing(index.methods[entry.value].offset,
        family ? family->members.front().function.Elapsed() : standalone_elapsed);
    MethodTiming::Checkpoint();
    const auto& graph = function->values.graph;
    if (function->frame.parameters) return fail(Error::kFrame);
    if (function->cleanup) {
      auto sites = function->cleanup->Sites(budget.bytes, record_gap ? std::optional{record_gap->begin} : std::nullopt);
      if (std::holds_alternative<CleanupError>(sites)) return fail(Error::kRecordBudget);
      cleanup_sites = std::get<std::vector<EnvironmentCleanupSite>>(std::move(sites));
      retain(cleanup_sites.capacity() * sizeof(EnvironmentCleanupSite));
    }
    auto controlled = BuildControlPlan(graph, {budget.bytes});
    auto* control = std::get_if<ControlPlan>(&controlled);
    if (!control) return fail_from(Error::kBody, controlled);
    retain(control->allocated_bytes);
    // The normal module entry is rendered separately from its child family.
    // Its object installations still belong to the same creator graph.
    const auto* object_descriptors = family && family->members.front().object_descriptors
        ? &*family->members.front().object_descriptors : nullptr;
    const auto object_definitions = object_descriptors
        ? std::span<const MemberDefinitionSite>(object_descriptors->sites)
        : std::span<const MemberDefinitionSite>{};
    auto resolved = ResolveTreeConstants(file, header, index, index.methods[entry.value].offset,
        graph, {budget.bytes}, {}, {}, object_descriptors);
    auto* constants = std::get_if<TreeConstants>(&resolved);
    if (!constants) return fail_from(Error::kValue, resolved);
    retain(constants->allocated_bytes);
    auto found_prototypes = FindClassPrototypeReads(graph, {budget.bytes});
    auto* prototype_reads = std::get_if<ClassPrototypeReads>(&found_prototypes);
    if (!prototype_reads) {
      const auto error = std::get<ClassPrototypeError>(found_prototypes);
      if (error == ClassPrototypeError::kResourceLimit) return fail_with(Error::kResourceLimit, error);
      if (error == ClassPrototypeError::kWorkLimit)
        return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
      return fail_with(Error::kValue, error);
    }
    retain(prototype_reads->allocated_bytes);
    std::erase_if(prototype_reads->reads, [&](const auto& site) {
      return !HasClassPrototypeKey(site, constants->View(), constants->names, constants->texts);
    });
    // The evaluation plan owns class member placement. Its tree operand
    // check verifies the spelling of every projected prototype read.
    class_scope.module_enclosure = enclosure;
    FunctionSyntax syntax{};
    syntax.identity = identity; syntax.method = index.methods[entry.value].offset; syntax.owner = {family ? 0U : 1U};
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
    if (metadata_names) {
      auto named = ResolveCellNames(file, header, index, index.methods[entry.value].offset,
          graph, constants->names, syntax.locals, {budget.bytes});
      if (const auto* storage = std::get_if<CellNameStorage>(&named)) retain(storage->bytes);
      else if (const auto* error = std::get_if<abc::MetadataError>(&named)) {
        if (*error == abc::MetadataError::kFileChanged) return fail_with(Error::kFileChanged, *error);
        if (*error == abc::MetadataError::kResourceLimit) return fail_with(Error::kResourceLimit, *error);
        return fail_with(Error::kRead, *error);
      } else {
        const auto constant_error = std::get<TreeConstantError>(named);
        if (constant_error == TreeConstantError::kResourceLimit) return fail_with(Error::kResourceLimit, constant_error);
        if (constant_error == TreeConstantError::kWorkLimit)
          return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
        return fail_with(Error::kValue, constant_error);
      }
      proposed_names = !syntax.locals.empty();
    }
    // The entry tree's module symbol table: imports read-only, locals mutable,
    // in the shared metadata order above.
    syntax.modules.reserve(names.size());
    const auto name_count = constants->names.size() + names.size();
    if (name_count < constants->names.size()) return fail(Error::kRecordBudget);
    if (name_count > constants->names.capacity()) {
      if (name_count > budget.bytes / sizeof(std::u16string)) return fail(Error::kRecordBudget);
      retain(name_count * sizeof(std::u16string));
      constants->names.reserve(name_count);
      retain((constants->names.capacity() - name_count) * sizeof(std::u16string));
    }
    for (std::size_t symbol = 0; symbol < names.size(); ++symbol) {
      const bool local = symbol >= external;
      syntax.modules.push_back({{owner, {static_cast<std::uint32_t>(symbol)}},
          {static_cast<std::uint32_t>(constants->names.size())},
          local ? ModuleAccess::kMutable : ModuleAccess::kReadOnly,
          local ? local_names.evidence[symbol - external] : enclosure->Evidence()[symbol], local});
      constants->names.push_back(names[symbol]);
    }
    auto bound = BindModuleAliases(file, header, index, function->input, function->values,
        context, owner, {}, {budget.bytes});
    auto* bindings = std::get_if<ModuleAliases>(&bound);
    if (!bindings) {
      const auto classify = [&](const auto& error) -> RecordSourceResult {
        using T = std::decay_t<decltype(error)>;
        if (error == T::kResourceLimit) return fail_with(Error::kResourceLimit, error);
        if constexpr (std::is_same_v<T, abc::MetadataError>) {
          if (error == T::kFileChanged) return fail_with(Error::kFileChanged, error);
          if (error == T::kRead) return fail_with(Error::kRead, error);
        } else if (error == T::kWorkLimit) {
          return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
        }
        return fail_with(Error::kModule, error);
      };
      return std::visit([&](const auto& error) -> RecordSourceResult {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_same_v<T, ModuleReadFailure>)
          return std::visit(classify, error.reason);
        else return classify(error);
      }, std::get<ModuleAliasFailure>(bound).cause);
    }
    retain(bindings->allocated_bytes);
    // The full destination inventory includes unused imports and local stores.
    // Match each freshly proved read to that same slot/name; never turn an
    // import into a copied value or a local read into an external declaration.
    for (const auto& alias : bindings->aliases) {
      const auto slot = alias.target.symbol.value;
      if (alias.target.owner != owner || slot >= names.size() ||
          alias.name.value >= bindings->names.size() ||
          names[slot] != bindings->names[alias.name.value]) return fail_with(Error::kModule, RecordModuleProofError::kAliasBinding);
    }
    if (slots->slot_count() > budget.bytes / sizeof(std::optional<analysis::OpId>))
      return fail(Error::kRecordBudget);
    retain(slots->slot_count() * sizeof(std::optional<analysis::OpId>));
    std::vector<std::optional<analysis::OpId>> initializers(slots->slot_count());
    retain((initializers.capacity() - initializers.size()) * sizeof(initializers.front()));
    std::size_t stores = 0, placed = 0;
    for (const auto& op : graph.ops)
      if (op.life == analysis::ValueLife::kLive &&
          std::holds_alternative<analysis::ValueModuleWrite>(op.operation)) ++stores;
    // Only the root control sequence owns native record declarations. Branch
    // joins may precede them. Subsequent arm/loop writes remain assignments,
    // never new declarations or hoisted stores.
    // Traverse source order, not physical SSA block numbering, for first-store
    // identity. Existing tree-flow checks revalidate root declaration placement.
    for (std::optional<ControlId> at = control->entry; at; at = control->nodes[at->value].next) {
      const auto& node = control->nodes[at->value];
      if (!std::holds_alternative<std::monostate>(node.synthetic)) continue;
      const auto& block = graph.blocks[node.block.value];
      for (std::size_t i = block.first_op.value; i < block.first_op.value + block.op_count; ++i) {
        const auto& op = graph.ops[i];
        if (op.life != analysis::ValueLife::kLive) continue;
        if (const auto* store = std::get_if<analysis::ValueModuleWrite>(&op.operation)) {
          if (store->slot.value >= initializers.size()) return fail(Error::kExport);
          constants->operations[i] = ModuleStoreConstant{store->slot,
              {owner, {static_cast<std::uint32_t>(external + store->slot.value)}}, !initializers[store->slot.value]};
          if (!initializers[store->slot.value]) initializers[store->slot.value] = analysis::OpId{static_cast<std::uint32_t>(i)};
          ++placed;
        }
      }
    }
    // A native declaration must have completed on every normal path to an
    // assignment. Use one fresh shared dominance proof, then O(1) queries per
    // write; physical entry/same-block placement is not an admission rule.
    // This normal-only route does not authorize catch or conditional first
    // initialization. Root declaration placement is checked by tree flow.
    std::optional<analysis::ValueFlowProof> initialization_flow;
    if (placed != stores) {
      auto checked = analysis::VerifyValueFlow(graph, {budget.bytes});
      if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&checked)) {
        if (*error == analysis::ValueAvailabilityError::kResourceLimit) return fail_with(Error::kResourceLimit, *error);
        if (*error == analysis::ValueAvailabilityError::kWorkLimit)
          return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
        return fail_with(Error::kValue, *error);
      }
      initialization_flow.emplace(std::get<analysis::ValueFlowProof>(std::move(checked)));
      retain(initialization_flow->allocated_bytes);
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto* store = std::get_if<analysis::ValueModuleWrite>(&op.operation);
      if (!store || std::holds_alternative<ModuleStoreConstant>(constants->operations[i])) continue;
      if (store->slot.value >= initializers.size()) return fail(Error::kExport);
      const auto initialized = initializers[store->slot.value];
      if (!initialized || !initialization_flow) return fail(Error::kInitializer);
      const auto& declaration = graph.ops[initialized->value];
      if (declaration.block == op.block ? declaration.order >= op.order :
          !initialization_flow->dominators.Dominates({declaration.block.value}, {op.block.value}))
        return fail(Error::kInitializer);
      constants->operations[i] = ModuleStoreConstant{store->slot,
          {owner, {static_cast<std::uint32_t>(external + store->slot.value)}}, false};
      ++placed;
    }
    if (placed != stores) return fail(Error::kInitializer);
    // A metadata slot with no store has no executable declaration. Preserve
    // the export in ArkTS only when no verified code uses the uninitialized
    // slot. A failed placement or a conditional first write remains a refusal.
    for (std::size_t slot = 0; slot < initializers.size(); ++slot)
      if (!initializers[slot]) retain_uninitialized(slot);
    if (uninitialized_count) {
      for (const auto& alias : bindings->aliases)
        if (is_uninitialized(alias.target.symbol.value)) return fail(Error::kInitializer);
      std::erase_if(syntax.modules, [&](const auto& alias) { return is_uninitialized(alias.target.symbol.value); });
    }
    // Class bodies are prepared against this parent's native cells below, just
    // as function families discharge conditional closure writes after building
    // their parent. This fact is provisional: every class body/store/capture must
    // pass preparation and final verification before any record text is emitted.
    const auto closure_writes = function->values.classes.classes.empty()
        ? analysis::ClosureWrites::kUnknown : analysis::ClosureWrites::kLanguage;
    // First-store declarations and slot/name correspondence above establish
    // the enclosing native record bindings before preparing class descendants.
    class_scope.module_local_names = std::span<const std::u16string>(names).subspan(external);
    class_scope.module_local_evidence = local_names.evidence;
    // File-level occurrence indexes are borrowed across records. Never rescan
    // the whole ABC for every class or use a detached class as a body fallback.
    const auto class_failure = [&](const ClassTreeFailure& failure, std::optional<analysis::OpId> creation) -> RecordSourceResult {
      const auto classify = [&](auto&& self, const auto& error) -> RecordSourceResult {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_same_v<T, SendableFailure>) {
          if(error.kind==SendableError::kResourceLimit || error.kind==SendableError::kWorkLimit) {
            RouteFailure failure{error.kind==SendableError::kResourceLimit?RouteFailureClass::kMemoryLimit:RouteFailureClass::kWorkLimit,ValueRouteError::kTreeStage,error.pc};
            failure.sendable=error;failure.sendable->record=record.offset;failure.method=error.method;failure.working_pc=error.working_pc;
            AppendFailureCause(failure.causes,error.kind);return RouteRefusal{failure};
          }
          RecordProgramFailure failure{Error::kClass,error.pc};failure.sendable=error;
          failure.sendable->record=record.offset;failure.method=error.method;failure.working_pc=error.working_pc;
          AppendFailureCause(failure.causes,error.kind);
          std::visit([&](auto cause){if constexpr(!std::is_same_v<decltype(cause),std::monostate>)AppendFailureCause(failure.causes,cause);},error.cause);
          return failure;
        } else if constexpr (std::is_same_v<T, FamilyPrepareFailure>)
          return RouteRefusal{FamilyRouteFailure(error)};
        else if constexpr (std::is_same_v<T, ClassContextFailure> || std::is_same_v<T, CreationContextFailure>)
          return std::visit([&](const auto& nested) { return self(self, nested); }, error.error);
        else if constexpr (std::is_same_v<T, ClassInitializerReadFailure> || std::is_same_v<T, SyntaxResolutionFailure> || std::is_same_v<T, FunctionFileFailure>)
          return std::visit([&](const auto& nested) { return self(self, nested); }, error);
        else if constexpr (std::is_same_v<T, ModuleAliasFailure>)
          return std::visit([&](const auto& nested) { return self(self, nested); }, error.cause);
        else if constexpr (std::is_same_v<T, ModuleReadFailure>)
          return std::visit([&](const auto& nested) { return self(self, nested); }, error.reason);
        else if constexpr (std::is_same_v<T, FunctionInputFailure>) {
          // The initializer's input proof owns the inner method and PC.
          // A creator PC is only a fallback when neither coordinate is known.
          auto rejected = fail_with(Error::kClass, error);
          if (!rejected.method && !rejected.pc && creation) {
            rejected.method = index.methods[entry.value].offset;
            rejected.pc = graph.origins[graph.ops[creation->value].origin.value].pc;
          }
          return rejected;
        } else if constexpr (std::is_same_v<T, FunctionValueFailure>) return RouteRefusal{error.cause};
        else if constexpr (requires { error.kind; }) return self(self, error.kind);
        else {
          if constexpr (requires { T::kResourceLimit; })
            if (error == T::kResourceLimit) return fail(Error::kResourceLimit);
          if constexpr (requires { T::kWorkLimit; })
            if (error == T::kWorkLimit)
              return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
          if constexpr (requires { T::kFileChanged; })
            if (error == T::kFileChanged) return fail(Error::kFileChanged);
          if constexpr (requires { T::kRead; })
            if (error == T::kRead) return fail(Error::kRead);
          RecordProgramFailure rejected{Error::kClass, creation ?
              std::optional<abc::CodeOffset>{graph.origins[graph.ops[creation->value].origin.value].pc} : std::nullopt};
          if constexpr (std::is_enum_v<T>)
            AppendFailureCause(rejected.causes, error);
          return rejected;
        }
      };
      return std::visit([&](const auto& error) { return classify(classify, error); }, failure);
    };
    EvaluationClassInput evaluation_classes{ClassCreator{*function}.InitializerFacts()};
    if (function->cleanup && !record_gap && !function->cleanup->Proof().PrivateNames().empty()) {
      if (!private_entry || !private_entry->installations)
        return fail_with(Error::kInitializer, ClassInitializerError::kInput);
      evaluation_classes.private_installations = private_entry->installations;
    }
    std::optional<CreatorClassInput> class_input;
    CreatorClasses creator_classes;
    std::size_t class_preparation_bytes = 0;
    const bool has_children = family && family->members.size() > 1;
    if (!function->values.classes.classes.empty()) {
      if (!functions || !classes) return fail(Error::kClass);
      class_input.emplace(CreatorClassInput{file,header,index,lookup,roles,*functions,*classes,*function,identity,
          {index.methods[entry.value].offset,family?family->first_owner:syntax.owner,{0}},
          nullptr, evaluation_classes.private_installations.get()});
      auto discovered=DiscoverCreatorClasses(*class_input,{budget.bytes});
      if(const auto* failure=std::get_if<CreatorClassFailure>(&discovered))
        return class_failure(failure->cause,failure->operation);
      creator_classes=std::get<CreatorClasses>(std::move(discovered));
      retain(creator_classes.allocated_bytes);
      for(const auto& task:creator_classes.tasks) constants->operations[task.operation.value]=task.tree;
      const auto first=std::uint64_t{syntax.owner.value}+(family? family->members.size():1);
      if(first>UINT32_MAX)return fail(Error::kResourceLimit);
      auto prepared=PrepareCreatorClasses(*class_input,creator_classes,&class_scope,
          {static_cast<std::uint32_t>(first)},RecoveryMode::kAllowPartial,{budget.bytes},
          has_children ? ClassRootBinding::kRequirements : ClassRootBinding::kBind,
          {.lexical_bindings = lexical_bindings});
      if(const auto* failure=std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(failure->cause,failure->operation);
      class_preparation_bytes = std::get<CreatorClassCost>(prepared).allocated_bytes;
      retain(class_preparation_bytes);
    }
    std::optional<PreparedRecordFamily> prepared_family;
    std::optional<MethodTiming> entry_tree_timing;
    if (has_children) {
      timing.Finish();
      auto prepared = PrepareRecordFamilyTrees(file, header, index, *family, {budget.bytes}, lookup,
          &class_scope, class_input ? &*class_input : nullptr, class_input ? &creator_classes : nullptr);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&prepared))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      if (const auto* error = std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(error->cause, error->operation);
      prepared_family.emplace(std::get<PreparedRecordFamily>(std::move(prepared)));
      retain(prepared_family->cost.allocated_bytes);
      class_preparation_bytes += prepared_family->entry_class_bytes;
      entry_tree_timing.emplace(function->input.Method(), family->members.front().function.Elapsed());
    }
    const auto children = family ? std::span<const FunctionBinding>(family->members.front().children) : std::span<const FunctionBinding>{};
    const auto* cells = family ? family->members.front().function.Cells() : nullptr;
    const auto demands = cells ? std::span<const CellDemand>(cells->demands) : std::span<const CellDemand>{};
    auto& pending_classes=creator_classes.tasks;
    auto requests = CollectRecordEntryDeferredCells(family ? &*family : nullptr, creator_classes, {budget.bytes});
    if (const auto* error = std::get_if<FamilyTreeError>(&requests)) {
      if (*error == FamilyTreeError::kResourceLimit) return fail(Error::kRecordBudget);
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyTreeFailure{FileFamily::kRoot, *error}})};
    }
    auto deferred = std::get<std::vector<DeferredCellInitialization>>(std::move(requests));
    retain(deferred.capacity() * sizeof(DeferredCellInitialization));
    const auto host_operations = AvailableHostOperations(&class_scope);
    auto evaluated = BuildEvaluationPlan(graph, {budget.bytes}, IncomingCells::kReject, children, bindings->evaluations, demands,
        function->values.initializers.calls, closure_writes, function->values.definitions.sites, {}, {}, function->self_order ? &*function->self_order : nullptr, prototype_reads->reads,
        {identity.contract, constants->View(), constants->names}, nullptr, deferred, object_definitions,
        {}, EvaluationPlan::CellCoverage::kAccesses, SelectReceiverUses(host_operations), evaluation_classes);
    auto* evaluation = std::get_if<EvaluationPlan>(&evaluated);
    if (!evaluation) return fail_from(Error::kValue, evaluated);
    retain(evaluation->allocated_bytes);
    if (!deferred.empty()) {
      const auto count = deferred.size();
      const auto deferred_failure = [&](DeferredCellError reason, const DeferredCellInitialization* selected) {
        auto failure = fail_with(Error::kFunction, FamilyTreeError::kDeferredCell);
        failure.deferred = DeferredCellEvidence{reason}; failure.deferred->creator = function->input.Method();
        // The merged storage list may contain equal cells for distinct child
        // occurrences. Locate the request by ordinal, never by cell equality.
        std::size_t ordinal = selected ? static_cast<std::size_t>(selected - deferred.data()) : count;
        const auto locate = [&](const CaptureCells& captures, std::span<const CaptureUse> uses) {
          if (failure.deferred->child) return;
          if (ordinal < captures.deferred.size()) {
            failure.deferred = DescribeDeferredFailure(reason, graph, function->values.cells ? &*function->values.cells : nullptr,
                captures, &captures.deferred[ordinal], uses);
          } else ordinal -= captures.deferred.size();
        };
        if (family) for (const auto& member : family->members)
          if (member.incoming && member.incoming->parent == FileFamily::kRoot)
            locate(member.incoming->cells, member.function.Capture().Input().Captures());
        for (const auto& pending : pending_classes) {
          if (const auto* shared = pending.preparation->shared_members)
            if (const auto& capture = shared->initializer_family.root_capture) {
              const auto& root = shared->initializer_family.members.front().function;
              locate(*capture, root.Capture().Input().Captures());
            }
          for (const auto& body : pending.preparation->MemberBodies())
            if (const auto* prepared = std::get_if<FamilyPreparation>(&body))
              if (const auto* captures = prepared->RootCapture()) locate(*captures, prepared->RootUses());
        }
        AppendFailureCause(failure.causes, reason);
        failure.method = failure.deferred->creator;
        return failure;
      };
      if (!evaluation->cells) return deferred_failure(DeferredCellError::kBinding, &deferred.front());
      for (const auto& declaration : deferred)
        if (declaration.cell.value >= evaluation->cells->deferred.size() ||
            evaluation->cells->deferred[declaration.cell.value] != declaration.store)
          return deferred_failure(DeferredCellError::kPlacement, &declaration);
      if (!VerifyDeferredCells(graph, *evaluation->cells, {budget.bytes}))
        return deferred_failure(DeferredCellError::kPlacement, &deferred.front());
    }
    auto view = constants->View();
    view.host_operations = host_operations;
    view.destination = class_scope.family_destination;
    syntax.names = std::move(constants->names); syntax.texts = std::move(constants->texts);
    auto constructed = BuildFunctionTree(graph, *control, *evaluation, std::move(syntax), view, {budget.bytes});
    auto* built = std::get_if<ConstructedFunction>(&constructed);
    if (!built) return fail_from(Error::kValue, constructed);
    entry_result.emplace(std::move(*built)); result = &*entry_result;
    retain(result->RetainedBytes());
    // Recheck the actual emitted tree against the complete metadata inventory.
    // Entry-body locals and imports occupy the same native ESM scope even
    // though the shared function tree models their ownership separately.
    if (result->tree.modules.size() != names.size() - uninitialized_count)
      return fail_with(Error::kModule, RecordModuleProofError::kReadInventory);
    retain(names.size());
    std::vector<bool> seen(names.size());
    for (const auto& alias : result->tree.modules) {
      const auto slot = alias.target.symbol.value;
      if (alias.target.owner != owner || slot >= names.size() || is_uninitialized(slot) || seen[slot] ||
          alias.symbol.value >= result->tree.symbols.size()) return fail_with(Error::kModule, RecordModuleProofError::kSymbolRange);
      seen[slot] = true;
      const bool local = slot >= external;
      const auto& symbol = result->tree.symbols[alias.symbol.value];
      if (alias.local != local || alias.access != (local ? ModuleAccess::kMutable : ModuleAccess::kReadOnly) ||
          symbol.kind != (local ? BindingKind::kLocal : BindingKind::kModule) ||
          symbol.evidence != (local ? local_names.evidence[slot - external] : enclosure->Evidence()[slot]) ||
          symbol.name.value >= result->tree.names.size() ||
          result->tree.names[symbol.name.value] != names[slot]) return fail_with(Error::kModule, RecordModuleProofError::kSymbolBinding);
    }
    retain(result->tree.symbols.size() * (sizeof(std::string) + sizeof(std::string_view)));
    lexical_names.reserve(result->tree.symbols.size()); lexical_views.reserve(result->tree.symbols.size());
    retain((lexical_names.capacity() - result->tree.symbols.size()) * sizeof(std::string));
    retain((lexical_views.capacity() - result->tree.symbols.size()) * sizeof(std::string_view));
    for (const auto& symbol : result->tree.symbols) {
      if (symbol.kind == BindingKind::kModule) continue;
      const auto& name = result->tree.names[symbol.name.value];
      // All admitted module/global identifiers are ASCII; non-ASCII locals
      // cannot shadow them. Generated wrappers introduce no named class scope.
      if (std::any_of(name.begin(), name.end(), [](char16_t c) { return c > u'\x7f'; })) continue;
      retain(name.size() + 1);
      lexical_names.emplace_back(name.begin(), name.end());
      retain(lexical_names.back().capacity() - name.size());
    }
    for (const auto& name : lexical_names) lexical_views.push_back(name);
    std::sort(lexical_views.begin(), lexical_views.end());
    class_scope.record_bindings = lexical_views;
    // Parent symbols/scopes now exist. Resolve bodies in this actual native
    // enclosure, keeping the ClassExpr pointer stable. This is single-owner
    // construction: a failed preparation discards the entire unprinted tree.
    // Reserve the complete record-family namespace, not just root owner zero.
    // Every later class/initializer consumes its actual number of occurrences.
    std::uint64_t next_class_owner = result->tree.owner.value +
        static_cast<std::uint64_t>(family ? family->members.size() : 1);
    if (class_input) {
      // Nothing between BuildFunctionTree and this handoff changes the entry
      // tree or its storage bindings. Class preparation checks the capture
      // destination against this exact retained correspondence.
      if (!pending_classes.empty() && !result->flow) return fail(Error::kValue);
      const auto class_parent = pending_classes.empty() ? std::nullopt : std::optional<CaptureTree>{{
          result->tree, *result->flow, {}, {}, result->tree.method == entry_method.offset}};
      if(next_class_owner>UINT32_MAX)return fail(Error::kResourceLimit);
      auto finished=FinishCreatorClasses(*class_input,creator_classes,&class_scope,
          {static_cast<std::uint32_t>(next_class_owner)},class_parent ? &*class_parent : nullptr,
          RecoveryMode::kAllowPartial,{budget.bytes});
      if(const auto* failure=std::get_if<CreatorClassFailure>(&finished))
        return class_failure(failure->cause,failure->operation);
      const auto& cost = std::get<CreatorClassCost>(finished);
      if (cost.released_input_bytes > class_preparation_bytes) return fail(Error::kRecordBudget);
      budget.bytes += cost.released_input_bytes;
      retain(cost.allocated_bytes);
    }
    if (!pending_classes.empty()) {
      // The provisional parent check cannot certify bodies. Recheck actual
      // final constants/constructor kinds before family assembly or printing.
      auto checked = VerifyTreeSemantics(graph, *control, *evaluation, result->tree, view, {budget.bytes});
      if (!std::holds_alternative<TreeSemantics>(checked)) return fail(Error::kValue);
      retain(std::get<TreeSemantics>(checked).allocated_bytes);
      result->flow=std::move(std::get<TreeSemantics>(checked).flow);
    }
    // The emitted ESM shares this complete import/local enclosure with its
    // classes and nested functions. Check free names against it as well;
    // missing realm/intrinsic bindings still fail their existing checks.
    const auto globals = VerifyTreeGlobals(result->tree, &class_scope, {budget.bytes});
    if (!std::holds_alternative<TreeGlobals>(globals)) return fail(Error::kValue);
    std::vector<PrefixCaptureBinding> prefix_bindings;
    if (record_gap && evaluation->cells) {
      AppendPrefixCaptureBindings(capture_notice,prefix_bindings,*function,*record_gap,
          *result,evaluation->cells->cells,std::min(budget.bytes/4,budget.output.bytes));
      if (!capture_notice.empty()) retain(capture_notice.capacity()+1);
    }
    if (entry_tree_timing) entry_tree_timing->Finish();
    else timing.Finish();
    if (record_gap) {
      gap_notice = "/* INCOMPLETE record: omitted initializer PC " + std::to_string(record_gap->begin.value) +
          ".." + std::to_string(record_gap->end.value) + ". Unproved private name at PC " +
          std::to_string(record_gap->failed_pc.value);
      if (record_gap->verified_private_fields)
        gap_notice += ". Verified receiver and slot order for " +
            std::to_string(*record_gap->verified_private_fields) + " private fields";
      if (record_gap->verified_private_initializer_call)
        gap_notice += ". Verified constructor initializer call at PC " +
            std::to_string(record_gap->verified_private_initializer_call->value);
      if (record_gap->private_slots_preserved_by_captures)
        gap_notice += ". Verified no captured writes to private name slots";
      if (record_gap->private_slots_preserved_by_entry)
        gap_notice += ". Verified private slots are preserved by the entry";
      if (!record_gap->private_field_uses.empty()) {
        gap_notice += ". Bound " + std::to_string(record_gap->private_field_uses.size()) + " private field references";
        const auto on_this = std::ranges::count(record_gap->private_field_uses,PrivateReceiver::kEntryThis,
            &BoundPrivateFieldUse::receiver);
        if (on_this) gap_notice += ", " + std::to_string(on_this) + " on the entry receiver";
      }
      const auto available = budget.bytes -
          std::min(budget.bytes,prefix_bindings.capacity()*sizeof(PrefixCaptureBinding));
      const auto limit = std::min(available,budget.output.bytes);
      const auto fields_begin = gap_notice.size();
      AppendPrivateFieldFragment(gap_notice,record_gap->private_field_declarations,limit);
      const bool fields_published = gap_notice.size() != fields_begin;
      std::string key_inputs;
      if (fields_published && gap_notice.size() < limit) {
        auto key_scope = class_scope;
        key_scope.module_enclosure = enclosure;
        auto& elapsed = family ? family->members.front().function.Elapsed() : standalone_elapsed;
        AppendPrivateKeyInput(key_inputs,file,header,index,entry,identity,*function,key_scope,elapsed,
            limit-gap_notice.size(),available-std::min(available,gap_notice.capacity()));
      }
      std::string bodies;
      if (record_gap->class_signature && classes && functions && function->cleanup)
        AppendPrivateClassSignatures(gap_notice,bodies,*record_gap,function->cleanup->Proof(),
            file,header,index,lookup,roles,*classes,*functions,entry_method.offset,identity,class_scope.family_destination,
            limit-key_inputs.size(),available-std::min(available,key_inputs.capacity()),fields_published,prefix_bindings);
      gap_notice += " */\n";
      gap_notice += key_inputs;
      gap_notice += bodies;
      retain(gap_notice.capacity()+1);
    }
    std::vector<PrefixCaptureBinding>().swap(prefix_bindings);
    if (prepared_family) {
      // Final construction/default/class correspondence already owns the
      // original facts. Do not replay verification or retain a second copy.
      if(!result->flow)return fail(Error::kValue);
      auto* flow=&*result->flow;
      FamilyMember entry_tree{std::move(result->tree), std::move(*flow), {}, {}, {}, record.offset};
      auto assembled = BuildRecordFamilyTrees(file, header, index, std::move(*family), std::move(entry_tree),
          prepared_family->classes, {budget.bytes}, &context, owner, &lookup, &class_scope);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&assembled))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      module_family.emplace(std::get<ConstructedFamily>(std::move(assembled)));
      retain(module_family->allocated_bytes);
      // The by-value reader input has died after assembly. Shared proofs and
      // moved captures are excluded from its private-arena report.
      budget.bytes += family->released_bytes;
    }
    } else {
      // Same module scope as the record route: descendant classes read the
      // module enclosure while the family is built.
      class_scope.module_enclosure = enclosure;
      class_scope.module_local_names = std::span<const std::u16string>(names).subspan(external);
      class_scope.module_local_evidence = local_names.evidence;
      if (family->sendable_slots && family->sendable_slots->readers &&
          std::ranges::any_of(family->sendable_slots->readers->slots, [](auto read) { return read != 0; })) {
        const auto& module_slots = *family->sendable_slots;
        const auto& member = family->members.front();
        if (!member.class_projection || !member.class_projection->sendable_allocation ||
            module_slots.record != record.offset || module_slots.identity != identity ||
            module_slots.readers->slots.size() != module_slots.count) return fail(Error::kInitializer);
        const auto& stores = member.class_projection->sendable_stores;
        const auto& graph = member.function.Graph();
        const auto count = module_slots.count;
        const auto base = class_scope.module_local_names.size();
        if (names.size() > UINT32_MAX - count) return fail(Error::kRecordBudget);
        std::vector<std::u16string_view> used;
        for (const auto& store : stores) {
          if (store.slot.value >= count) return fail(Error::kInitializer);
          if (!module_slots.readers->slots[store.slot.value]) continue;
          const auto& creation = std::get<analysis::ValueClassCreation>(graph.ops[store.creation.value].operation);
          const auto resolved = abc::ResolvePoolReference(file, header, index, member.function.Method(),
              creation.constructor, abc::PoolEntityKind::kMethod);
          const auto* reference = std::get_if<abc::PoolReference>(&resolved);
          const auto position = reference ? lookup.Find(reference->offset) : std::nullopt;
          const auto runtime = position ? RuntimeName(index.methods[position->value]) : std::nullopt;
          if (!runtime || index.methods[position->value].owner_offset != record.offset) return fail(Error::kInitializer);
          const auto name_bytes = (runtime->size() + 1) * sizeof(char16_t);
          retain(name_bytes);
          std::u16string name(runtime->begin(), runtime->end());
          if (!IsSourceIdentifier(name)) return fail(Error::kInitializer);
          const auto found = std::lower_bound(order.begin(), order.end(), name,
              [&](auto i, const auto& key) { return names[i] < key; });
          // An exported binding may use distinct storage and have other writes.
          // Leave this slot unbound. Only an independently proved initializer
          // receiver can still publish its own load as `this`.
          if (found != order.end() && names[*found] == name) {
            budget.bytes += name_bytes;
            continue;
          }
          if (class_slots.empty()) {
            retain(count * (sizeof(SendableModuleBinding) + sizeof(std::u16string_view)) +
                (base + count) * (sizeof(std::u16string) + sizeof(NameEvidence)));
            class_slots.resize(count);
            class_local_names.reserve(base + count);
            class_local_evidence.reserve(base + count);
            for (const auto& local : class_scope.module_local_names) {
              retain((local.size() + 1) * sizeof(char16_t));
              class_local_names.push_back(local);
            }
            class_local_evidence.assign(local_names.evidence.begin(), local_names.evidence.end());
            used.reserve(count);
          }
          const auto slot = external + class_local_names.size();
          class_local_names.push_back(std::move(name));
          class_local_evidence.push_back(NameEvidence::kMetadata);
          const auto& spelling = class_local_names.back();
          auto& binding = class_slots[store.slot.value];
          if (binding.target) return fail(Error::kInitializer);
          binding = {store.creation, store.store, ModuleSymbol{owner, {static_cast<std::uint32_t>(slot)}}, spelling};
          used.push_back(spelling);
        }
        if (!class_slots.empty()) {
          std::sort(used.begin(), used.end());
          if (std::adjacent_find(used.begin(), used.end()) != used.end()) return fail(Error::kInitializer);
          class_scope.module_local_names = class_local_names;
          class_scope.module_local_evidence = class_local_evidence;
          class_scope.sendable_module_bindings = class_slots;
        }
      }
      if (!class_slots.empty()) {
        retain(class_slots.size() * (sizeof(std::string) + sizeof(std::string_view)));
        lexical_names.reserve(class_slots.size());
        lexical_views.reserve(class_slots.size());
        for (const auto& slot : class_slots) if (slot.target) {
          retain(slot.name.size() + 1);
          lexical_names.emplace_back(slot.name.begin(), slot.name.end());
        }
        for (const auto& name : lexical_names) lexical_views.push_back(name);
        std::sort(lexical_views.begin(), lexical_views.end());
        class_scope.record_bindings = lexical_views;
      }
      auto built = BuildFileFamilyTrees(file, header, index, std::move(*family), *entry_context,
          {budget.bytes}, &context, owner, &lookup, RecoveryMode::kAllowPartial, nullptr, &class_scope);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&built))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      module_family.emplace(std::get<ConstructedFamily>(std::move(built)));
      retain(module_family->allocated_bytes);
      budget.bytes += family->released_bytes;
      // Same inventory obligation as the record route: every local slot is an
      // entry-owned binding with its metadata spelling, declared exactly once.
      {
        const auto& root = module_family->members[module_family->root.value].tree;
        const auto locals = names.size() - external;
        enum class Declaration : std::uint8_t { kAbsent, kBinding, kDeclared };
        retain(locals * sizeof(Declaration));
        std::vector<Declaration> declarations(locals);
        retain(root.symbols.size() * sizeof(std::optional<std::size_t>));
        std::vector<std::optional<std::size_t>> symbol_slots(root.symbols.size());
        for (const auto& alias : root.modules) {
          const auto slot = alias.target.symbol.value;
          if (alias.target.owner != owner || slot >= names.size() || alias.symbol.value >= root.symbols.size())
            return fail_with(Error::kModule, RecordModuleProofError::kSymbolRange);
          if (slot < external) continue;
          const auto& symbol = root.symbols[alias.symbol.value];
          const auto local = slot - external;
          if (!alias.local || alias.access != ModuleAccess::kMutable || symbol.kind != BindingKind::kLocal ||
              symbol.evidence != local_names.evidence[local] || declarations[local] != Declaration::kAbsent ||
              symbol_slots[alias.symbol.value] ||
              symbol.name.value >= root.names.size() || root.names[symbol.name.value] != names[slot])
            return fail_with(Error::kModule, RecordModuleProofError::kSymbolBinding);
          declarations[local] = Declaration::kBinding;
          symbol_slots[alias.symbol.value] = local;
        }
        for (const auto& statement : root.statements) {
          const auto* declaration = std::get_if<DeclarationStmt>(&statement.statement);
          if (!declaration) continue;
          const auto slot = symbol_slots[declaration->symbol.value];
          if (!slot) continue;
          if (declarations[*slot] != Declaration::kBinding) return fail(Error::kInitializer);
          declarations[*slot] = Declaration::kDeclared;
        }
        for (std::size_t slot = 0; slot < locals; ++slot) {
          if (declarations[slot] == Declaration::kBinding) return fail(Error::kInitializer);
          if (declarations[slot] == Declaration::kAbsent) retain_uninitialized(slot);
        }
      }
      {
        // Record lexical names for the same destination checks as the record route.
        const auto& root = module_family->members[module_family->root.value].tree;
        retain(root.symbols.size() * (sizeof(std::string) + sizeof(std::string_view)));
        lexical_views.clear();
        lexical_names.reserve(lexical_names.size() + root.symbols.size());
        lexical_views.reserve(lexical_names.size() + root.symbols.size());
        for (const auto& symbol : root.symbols) {
          if (symbol.kind == BindingKind::kModule) continue;
          const auto& name = root.names[symbol.name.value];
          if (std::any_of(name.begin(), name.end(), [](char16_t c) { return c > u'\x7f'; })) continue;
          retain(name.size() + 1);
          lexical_names.emplace_back(name.begin(), name.end());
        }
        for (const auto& name : lexical_names) lexical_views.push_back(name);
        std::sort(lexical_views.begin(), lexical_views.end());
        class_scope.record_bindings = lexical_views;
      }
      const auto globals = VerifyTreeGlobals(module_family->members[module_family->root.value].tree, &class_scope, {budget.bytes});
      if (!std::holds_alternative<TreeGlobals>(globals)) return fail(Error::kValue);
    }
    std::optional<ModuleDefaultExport> default_export;
    // Metadata owns alias selection; the syntax check never dispatches on a
    // printed name. Keep live/read/shared bindings and incomplete trees intact.
    const auto* default_alias = slots->Find(u"default");
    if (default_alias) {
      const auto local = default_alias->slot;
      const auto slot = external + local.value;
      const auto users = std::count_if(aliases.begin(), aliases.end(),
          [&](const auto& alias) { return alias.slot == local; });
      if (local_names.evidence[local.value] == NameEvidence::kSynthesized && users == 1) {
        const auto& root = module_family ? module_family->members[module_family->root.value].tree : result->tree;
        const ModuleSymbol target{owner, {static_cast<std::uint32_t>(slot)}};
        std::optional<SymbolId> symbol;
        for (const auto& alias : root.modules) if (alias.target == target) symbol = alias.symbol;
        if (symbol) for (std::size_t i = 0; i < root.statements.size(); ++i) {
          const auto* declaration = std::get_if<DeclarationStmt>(&root.statements[i].statement);
          if (!declaration || declaration->symbol != *symbol) continue;
          const ModuleDefaultExport candidate{{static_cast<std::uint32_t>(i)}, target};
          auto checked = CheckModuleDefaultExport(root, module_family ? &*module_family : nullptr, candidate, {budget.bytes});
          if (const auto* error = std::get_if<TreePrintFailure>(&checked)) {
            if (*error == TreePrintError::kWorkLimit)
              return RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{*error})};
            return fail_with(Error::kResourceLimit, *error);
          }
          const auto& check = std::get<DefaultExportCheck>(checked);
          retain(check.allocated_bytes);
          if (check.eligible) default_export = candidate;
          break;
        }
      }
    }
    // Walk owned syntax once, before printing. Class gaps are diagnostics, not
    // functions to recover or print. Every queue/output growth is admitted
    // before allocation; nested families keep their original occurrence order.
    std::uint64_t omission_work = 0;
    const auto omission_step = [&]() {
      if (omission_work == analysis::kDefaultSemanticWork)
        throw RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyPrepareError::kWorkLimit})};
      ++omission_work;
    };
    PrintedSource source;
    std::vector<OmittedClassMember> omitted_members;
    std::vector<std::shared_ptr<const FailureCauseChain>> omission_causes;
    std::vector<RecordPositionOwner> print_owners;
    const auto grow_omissions = [&](auto& items) {
      if (items.size() < items.capacity()) return;
      const auto old = items.capacity();
      const auto capacity = old ? old * 2 : 1;
      if (capacity < old) throw fail(Error::kRecordBudget);
      using Item = typename std::decay_t<decltype(items)>::value_type;
      // Old and replacement buffers can coexist during vector relocation.
      if (capacity > budget.bytes / sizeof(Item)) throw fail(Error::kRecordBudget);
      retain(capacity * sizeof(Item));
      items.reserve(capacity);
      if (items.capacity() > capacity) retain((items.capacity() - capacity) * sizeof(Item));
    };
    const auto queue_tree = [&](const FunctionTree& tree, const OriginalFlow* original) {
      omission_step(); grow_omissions(print_owners); print_owners.push_back({&tree, original});
    };
    const auto queue_family = [&](const ConstructedFamily& family) {
      for (const auto& member : family.members) queue_tree(member.tree, member.flow.original.get());
    };
    if (module_family) queue_family(*module_family);
    else queue_tree(result->tree, result->flow ? result->flow->original.get() : nullptr);
    for (std::size_t cursor = 0; cursor < print_owners.size(); ++cursor) {
      const auto& tree = *print_owners[cursor].tree;
      if (tree.conditional_binding_join) {
        grow_omissions(source.conditional_bindings);
        source.conditional_bindings.push_back({tree.conditional_binding_join, tree.close_frame_entry_access});
      }
      needs_arkts |= tree.sendable.has_value();
      if (uninitialized_count) for (const auto& alias : tree.modules) {
        omission_step();
        if (alias.target.owner == owner && is_uninitialized(alias.target.symbol.value))
          return fail(Error::kInitializer);
      }
      for (const auto& expression : tree.expressions) {
        omission_step();
        const auto* cls = std::get_if<ClassExpr>(&expression.expression);
        if (!cls || !cls->definition) continue;
        const auto& definition = *cls->definition;
        needs_arkts |= bool(definition.sendable);
        const auto append = [&](const ClassMemberOmission& gap) {
          omission_step(); grow_omissions(omitted_members);
          OmittedClassMember item{definition.creation.target, gap.root, gap.method,
              std::visit([](const auto& proof) -> decltype(OmittedClassMember::cause) {
                if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedControlFailure>) {
                  if (proof.input_gap) return proof.input_gap->cause.kind;
                  return std::get<ExceptionControlRegionFailure>(proof.cause).kind;
                }
                else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedFlowFailure>)
                  return std::get<analysis::EnvironmentFlowFailure>(proof.cause).kind;
                else return proof.kind;
              }, gap.failure),
              gap.Pc(), gap.working_pc, gap.parent, gap.creation_pc, {}, {}};
          if (const auto* timeout = std::get_if<MethodTimeout>(&gap.failure))
            item.elapsed = timeout->elapsed;
          if (const auto* proof = std::get_if<analysis::SemanticProofFailure>(&gap.failure))
            item.internal_value = proof->internal_value;
          if (const auto* proof = std::get_if<analysis::ExceptionInputFailure>(&gap.failure)) {
            item.node = proof->node; item.value = proof->value;
            item.internal_value = proof->internal_value;
          }
          const auto append_causes = [&](const auto& reason) {
            retain((kMaxFailureCauses + 1) * kMaxFailureDomainBytes);
            analysis::detail::IdfScratch memory{budget.bytes};std::size_t charged=0;
            auto causes = std::allocate_shared<FailureCauseChain>(
                analysis::detail::PrepaidSharedAllocator<FailureCauseChain>{memory,charged});
            retain(charged);
            CollectFailureCauses(reason, *causes);
            if(omission_causes.size()>=UINT32_MAX)throw fail(Error::kRecordBudget);
            grow_omissions(omission_causes);
            item.additional_causes=OmissionCauseId{static_cast<std::uint32_t>(omission_causes.size())};
            omission_causes.push_back(std::move(causes));
          };
          if (const auto* proof = std::get_if<PhasedFlowFailure>(&gap.failure)) {
            item.node = proof->renewal->frame_join->phase;
            item.frame_slot_range = proof->frame_slot_range;
            retain(proof->frame_close_arrivals.size() * sizeof(FrameCloseArrival));
            item.frame_close_arrivals = proof->frame_close_arrivals;
            retain((item.frame_close_arrivals.capacity() - item.frame_close_arrivals.size()) * sizeof(FrameCloseArrival));
            if (proof->frame_bindings) {
              item.frame_binding_candidates = proof->frame_bindings->Bindings().size();
              item.frame_capture_ancestry_required = proof->frame_bindings->CaptureAncestry() ==
                  analysis::EnvironmentCaptureAncestry::kPreserveChain;
            }
            append_causes(*proof->renewal);
          }
          if (const auto* proof = std::get_if<PhasedControlFailure>(&gap.failure)) {
            const auto& region = std::get<ExceptionControlRegionFailure>(proof->cause);
            item.control = region.kind; item.exception_region = region.exception_region;
            if (proof->completion_ports_failure) {
              item.protocol_location=proof->completion_ports_failure->location;
              append_causes(*proof->completion_ports_failure);
            }
          }
          if(gap.later_body && !item.elapsed) {
            // The published gap stays stable. A failed refinement is separate
            // diagnostic evidence, not a replacement for verified partial text.
            // Reserve both the projection scratch and retained domain strings
            // before projection; borrow the failure rather than copying it.
            retain(2*(kMaxFailureCauses+1)*kMaxFailureDomainBytes);
            const auto later=FamilyRouteFailure(*gap.later_body);
            analysis::detail::IdfScratch memory{budget.bytes};std::size_t charged=0;
            auto causes=std::allocate_shared<FailureCauseChain>(
                analysis::detail::PrepaidSharedAllocator<FailureCauseChain>{memory,charged});
            retain(charged);causes->Extend(later.causes);
            if(omission_causes.size()>=UINT32_MAX)throw fail(Error::kRecordBudget);
            grow_omissions(omission_causes);item.later_causes=OmissionCauseId{static_cast<std::uint32_t>(omission_causes.size())};
            omission_causes.push_back(std::move(causes));
            item.later_location=TreeLocation{.method=later.method,.pc=later.pc,.working_pc=later.working_pc};
            item.later_reference=later.call_reference;
          }
          omitted_members.push_back(std::move(item));
        };
        for (const auto& gap : definition.omissions) append(gap);
        if (definition.constructor) queue_family(definition.constructor->Family());
        for (const auto& member : definition.members) if (member) queue_family(member->Family());
        for (const auto& site : definition.definitions) {
          for (const auto& gap : site.omissions) if (gap) append(*gap);
          for (const auto& member : site.bodies) if (member) queue_family(member->Family());
        }
        if (definition.initializer) {
          if (const auto* family = definition.initializer->Family()) queue_family(*family);
          else queue_tree(definition.initializer->Tree(), definition.initializer->Flow().original.get());
        }
        if (definition.instance_fields) {
          if (const auto* family = definition.instance_fields->Family()) queue_family(*family);
          else queue_tree(definition.instance_fields->Tree(), definition.instance_fields->Flow().original.get());
        }
      }
    }
    if (needs_arkts && IsModuleFamilyDestination(class_scope.family_destination))
      class_scope.family_destination = FamilySourceDestination::kArkTsModule;
    std::sort(print_owners.begin(), print_owners.end(), [&](const auto& a, const auto& b) {
      omission_step();
      return a.tree->owner < b.tree->owner;
    });
    const auto original_destination = class_scope.family_destination;
    std::optional<RecordCloseFrames> close_frames;
    if (!source.conditional_bindings.empty() && omitted_members.empty() && mode == RecordSourceMode::kVerified &&
        IsModuleFamilyDestination(class_scope.family_destination)) {
      TreeCheckBudget proof_budget({budget.bytes, analysis::kDefaultSemanticWork - omission_work});
      try {
        close_frames = RecordCloseFrames::Prove(print_owners, class_scope, proof_budget);
      } catch (TreeStructureError error) {
        if (error != TreeStructureError::kResourceLimit && error != TreeStructureError::kWorkLimit) throw;
      }
      omission_work += proof_budget.Work();
      if (close_frames) {
        retain(close_frames->RetainedBytes());
        class_scope.close_frames = &*close_frames;
        if (close_frames->NeedsNativeSlots()) class_scope.family_destination = FamilySourceDestination::kArkTsModule;
      }
    }
    // The immutable root/family and class owners were retained above. This
    // mirror never grants more bytes: the original record ledger keeps that
    // charge until its owners die. Reuse the census of exact trees, including
    // nested class bodies; their input arenas are already held by this record.
    TreePrintTrace print_trace;
    print_trace.failure.site=TreePrintSite::kPublication;
    const auto& printed_root=module_family?module_family->members[module_family->root.value].tree:result->tree;
    print_trace.failure.location.method=printed_root.method;print_trace.failure.owner=printed_root.owner;
    PrintMemory held_record(record_limit);
    auto held=held_record.Reserve(record_limit-budget.bytes);
    PrintMemory memory(budget.bytes);
    BorrowedPrintTrees borrowed(print_owners.size(), [&](std::size_t i) {
      return print_owners[i].tree;
    }, held, memory, {budget.bytes});
    if (omission_work > analysis::kDefaultSemanticWork - borrowed.Work())
      throw RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyPrepareError::kWorkLimit})};
    std::uint64_t remaining_work=analysis::kDefaultSemanticWork-borrowed.Work()-omission_work;
    if (module_family) {
      // Validate the actual destination against the same charged tree
      // identities used by counting and printing. Only the checker needs
      // additional scratch while this record still holds the family.
      auto destination = VerifyFamilyDestination(*module_family, &class_scope,
          {memory.Remaining(), remaining_work}, ModuleRole::kInitializer);
      if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      const auto& proof = std::get<FamilyEnclosure>(destination);
      memory.Observe(proof.allocated_bytes);
      remaining_work -= proof.work;
    }
    struct PrintPass {std::size_t bytes,peak;bool incomplete,approximate,arkts;HostOperationSet host_operations;};
    RecordPositions provenance;
    const auto write=[&](std::ostream& output, const RecordPrintSink* sink = nullptr)->PrintPass {
    // Reserve the nested phase allowance before it can allocate. Its own
    // ledgers enforce that allowance. The lease ends only after every returned
    // position table and checker has been destroyed; output lives outside it.
    auto scratch=memory.Reserve(memory.Remaining());
      const MethodPerformanceScope performance(MethodPhase::kPrint, true);
      ConcurrentPrint output_syntax;
      auto prelude = enclosure->WriteImports(file, header, output, budget.output,
          {std::min(budget.strings.bytes, scratch.Bytes())});
      auto* prelude_bytes = std::get_if<std::size_t>(&prelude);
      if (!prelude_bytes) {
        const auto import_error = std::get<ModuleImportFailure>(prelude).kind;
        switch (import_error) {
          case ModuleImportError::kOutputLimit: throw fail_with(Error::kOutputLimit, import_error);
          case ModuleImportError::kResourceLimit: throw fail_with(Error::kResourceLimit, import_error);
          case ModuleImportError::kWrite: throw fail_with(Error::kWrite, import_error);
          case ModuleImportError::kContract:
          case ModuleImportError::kRequestPhases:
          case ModuleImportError::kBinding:
          case ModuleImportError::kModuleKind:
          case ModuleImportError::kRequestIndex:
          case ModuleImportError::kString: throw fail_with(Error::kModule, import_error);
        }
      }
      if (record_gap) {
        if (gap_notice.size()>budget.output.bytes-*prelude_bytes) throw fail(Error::kOutputLimit);
        if (capture_notice.size() <= budget.output.bytes-*prelude_bytes-gap_notice.size()) {
          output << capture_notice;
          *prelude_bytes += capture_notice.size();
        }
        output << gap_notice;
        *prelude_bytes += gap_notice.size();
      }
      // Lazy module declarations also require the ArkTS frontend. Choose its
      // module-name grammar before emitting exports, not only the file suffix.
      bool incomplete = false;
      bool approximate = false;
      bool arkts = needs_arkts;
      bool javascript_only = false;
      HostOperationSet host_operations;
      std::size_t peak=0;std::uint64_t work=0;
      const auto collect_positions = [&](std::span<const PrintedFunction> fragments) {
        if (class_scope.close_frames && !incomplete && peak <= scratch.Bytes() && work <= remaining_work) {
          TreeCheckBudget check({scratch.Bytes() - peak, remaining_work - work});
          try {
            incomplete = !class_scope.close_frames->AllEmitted(fragments, check);
          } catch (TreeStructureError error) {
            if (error != TreeStructureError::kResourceLimit && error != TreeStructureError::kWorkLimit) throw;
            incomplete = true;
          }
          peak += check.Bytes();
          work += check.Work();
        }
        if (position_output == RecordPositionOutput::kOmit || !sink ||
            peak > scratch.Bytes() || work > remaining_work) return;
        provenance = BuildRecordPositions(print_owners, fragments, printed_root.owner,
            sink->View(), *prelude_bytes, {scratch.Bytes() - peak, remaining_work - work});
      };
      auto printed = [&]() -> std::variant<std::size_t, TreePrintFailure> {
        if (!module_family) {
          auto emitted = PrintModuleTree(result->tree, output,
              {budget.output.bytes - *prelude_bytes}, {scratch.Bytes(),remaining_work}, &class_scope, default_export,result->flow?result->flow->original.get():nullptr);
          if (const auto* error = std::get_if<TreePrintFailure>(&emitted)) return *error;
          const auto& positions = std::get<PrintedFunction>(emitted);
          incomplete = record_gap || positions.incomplete;
          approximate = positions.approximate;
          arkts |= positions.arkts;
          javascript_only |= positions.javascript_only;
          host_operations = positions.host_operations;
          peak = positions.allocated_bytes; work = positions.work;
          collect_positions(std::span(&positions, 1));
          return positions.bytes;
        }
        auto emitted = PrintModuleFamilyDraft(*module_family, output,
            {budget.output.bytes - *prelude_bytes}, {scratch.Bytes(),remaining_work}, &class_scope, default_export);
        if (const auto* error = std::get_if<TreePrintFailure>(&emitted)) return *error;
        const auto& positions = std::get<PrintedFamilyDraft>(emitted);
        host_operations = positions.host_operations;
        incomplete = record_gap || positions.members[module_family->root.value].incomplete;
        for (const auto& member : positions.members) {
          approximate |= member.approximate;
          arkts |= member.arkts;
          javascript_only |= member.javascript_only;
        }
        peak = positions.allocated_bytes; work = positions.work;
        collect_positions(positions.members);
        return positions.bytes;
      }();
      const auto* body = std::get_if<std::size_t>(&printed);
      if (!body) {
        const auto print_error = std::get<TreePrintFailure>(printed);
        switch (print_error.kind) {
          case TreePrintError::kResourceLimit: throw fail_with(Error::kResourceLimit, print_error);
          case TreePrintError::kOutputLimit: throw fail_with(Error::kOutputLimit, print_error);
          case TreePrintError::kWrite: throw fail_with(Error::kWrite, print_error);
          case TreePrintError::kUnsupportedContext:
          case TreePrintError::kInvalidLiteral: throw fail_with(Error::kValue, print_error);
          case TreePrintError::kWorkLimit:
            throw RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{print_error})};
        }
      }
      if (record_gap && !*body) throw fail(Error::kInitializer);
      if (arkts && javascript_only)
        throw fail_with(Error::kValue, TreePrintFailure{TreePrintError::kUnsupportedContext});
      if(enclosure->Shared()&&incomplete) {
        RecordProgramFailure failure{Error::kModule,{}};
        failure.shared_module=InspectSharedModule(context,file,record.offset,identity.contract);
        failure.shared_module->kind=SharedModuleError::kCorrespondence;
        AppendFailureCause(failure.causes,SharedModuleError::kCorrespondence);throw failure;
      }
      const auto arkts_binding_failure=[&] {
        RecordProgramFailure failure{Error::kModule,{}};
        failure.method=index.methods[entry.value].offset;
        SendableFailure detail;detail.kind=SendableError::kBinding;detail.record=record.offset;detail.method=*failure.method;
        failure.sendable=detail;AppendFailureCause(failure.causes,detail.kind);return failure;
      };
      // .ets uses the pinned dynamic TS parser, which cannot spell quoted
      // ModuleExportName imports. Refuse metadata syntax, never fake a read or
      // publish a file the required frontend cannot parse.
      if(arkts && output_syntax.HasQuotedModuleName())throw arkts_binding_failure();
      if(output_syntax.Method()&&output_syntax.HasQuotedModuleName()) {
        ConcurrentFailure failure;failure.kind=ConcurrentError::kModuleSyntax;
        failure.method=*output_syntax.Method();failure.record=record.offset;
        TreePrintFailure error{TreePrintError::kUnsupportedContext};error.concurrent=failure;
        throw RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{error})};
      }
      std::size_t remaining = budget.output.bytes - *prelude_bytes - *body;
      const auto append = [&](std::string_view text) {
        if (text.size() > remaining) throw fail(Error::kOutputLimit);
        output << text; remaining -= text.size();
      };
      // The pinned Ark frontend retains an exported ambient binding in the
      // module table without emitting a store. The VM slot remains Hole.
      for (std::size_t slot = 0; slot < uninitialized.size(); ++slot) {
        if (record_gap || !uninitialized[slot]) continue;
        append("declare let ");
        for (const auto unit : names[external + slot]) {
          const char byte = static_cast<char>(unit);
          append({&byte, 1});
        }
        append(": unknown;\n");
      }
      const bool require_identifier_exports = output_syntax.Method().has_value() || arkts;
      const bool prefer_identifier_exports = require_identifier_exports || !host_operations.Empty();
      for (const auto& alias : aliases) {
        if ((default_export && &alias == default_alias) ||
            (record_gap && is_uninitialized(external+alias.slot.value))) continue;
        append("export { ");
        for (const auto unit : names[external + alias.slot.value]) append(std::string(1, static_cast<char>(unit)));
        append(" as ");
        // Hosted source can be recompiled by the dynamic Ark frontend when
        // the original public names have an IdentifierName spelling.
        if (prefer_identifier_exports && ClassifyMemberKey(alias.exported) == MemberKeySyntax::kIdentifier) {
          for (const auto unit : alias.exported) {
            const char byte = static_cast<char>(unit);
            append({&byte, 1});
          }
        } else {
          if (require_identifier_exports) {
            if(arkts)throw arkts_binding_failure();
            ConcurrentFailure failure;failure.kind=ConcurrentError::kModuleSyntax;
            failure.method=*output_syntax.Method();failure.record=record.offset;
            TreePrintFailure error{TreePrintError::kUnsupportedContext};error.concurrent=failure;
            throw RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{error})};
          }
          const auto literal = WriteStringLiteral(alias.exported, output, {remaining});
          if (!std::holds_alternative<std::size_t>(literal)) throw fail(Error::kOutputLimit);
          remaining -= std::get<std::size_t>(literal);
        }
        append(" };\n");
      }
      if(!output)throw fail(Error::kWrite);
      const auto bytes=budget.output.bytes-remaining;
      const auto framing=bytes-*body;
      if(work>remaining_work||framing>remaining_work-work)
        throw RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{TreePrintFailure{TreePrintError::kWorkLimit}})};
      remaining_work-=work+framing;
      return PrintPass{bytes,peak,incomplete,approximate,arkts,host_operations};
    };
    TreePrintCensus census;
    if(diagnostics) {
      *diagnostics={};diagnostics->reached_print=true;
      diagnostics->available=budget.bytes;diagnostics->printer_scratch=memory.Remaining();
    }
    const auto census_result=[&](const CountingSink& counter) {
      if(!diagnostics)return;
      diagnostics->counted_bytes=counter.Bytes();diagnostics->methods=census.methods;
      diagnostics->expressions=census.expressions;diagnostics->statements=census.statements;
      diagnostics->operations=census.operations;diagnostics->anchors=census.anchors;
    };
    const auto measure_pass=[&](){
      CountingSink counter;
      std::ostream counted(&counter);
      TreePrintCensusScope scope(census);
      try {
        const auto pass = write(counted);
        census_result(counter);
        if (counter.Bytes() != pass.bytes) throw fail(Error::kValue);
        return pass;
      }
      catch(const RecordProgramFailure& failure){census_result(counter);if(diagnostics)diagnostics->count_failure=failure.printing;throw;}
      catch(const RouteRefusal& failure){census_result(counter);if(diagnostics)diagnostics->count_failure=failure.failure.printing;throw;}
      catch(const TreePrintFailure& failure){census_result(counter);if(diagnostics)diagnostics->count_failure=failure;throw;}
    };
    std::optional<RecordPrintSink> sink;
    std::optional<PrintPass> direct;
    if (!diagnostics && mode == RecordSourceMode::kVerified) {
      // A bounded reservation avoids repeating analysis to count medium and
      // large exports. Only written bytes are touched. If scratch or output
      // exceeds the direct route, retry with the exact-size writer.
      constexpr std::size_t kDirectPrintBytes = 1024 * 1024;
      constexpr std::size_t kDirectMappedPrintBytes = 64 * 1024;
      const auto direct_bytes = position_output == RecordPositionOutput::kOmit ?
          kDirectPrintBytes : kDirectMappedPrintBytes;
      const auto capacity =
          std::min({direct_bytes, budget.output.bytes, memory.Remaining()});
      const auto saved_work = remaining_work;
      if (capacity) {
        try {
          sink.emplace(memory, capacity);
          std::ostream output(&*sink);
          auto pass = write(output, &*sink);
          if (pass.bytes == sink->Written() && (!class_scope.close_frames || !pass.incomplete))
            direct = std::move(pass);
        } catch (const RecordProgramFailure&) {
          // Reproduce the failure, if any, with the original admission order.
        } catch (const RouteRefusal&) {
        } catch (const TreePrintFailure&) {
        }
        if (!direct) {
          sink.reset();
          provenance = {};
          remaining_work = saved_work;
        }
      }
    }
    const auto printed = [&] {
      if (direct) return *direct;
      auto measure = measure_pass();
      if (class_scope.close_frames && measure.incomplete) {
        // The printer may elide an otherwise certified lexical access.
        class_scope.close_frames = nullptr;
        class_scope.family_destination = original_destination;
        census = {};
        measure = measure_pass();
      }
      if (diagnostics) {
        diagnostics->count_complete=true;diagnostics->reservation=measure.bytes;
        diagnostics->printer_scratch=memory.Remaining()-std::min(memory.Remaining(),measure.bytes);
        diagnostics->counted_peak=measure.peak;
      }
      sink.emplace(memory, measure.bytes);
      std::ostream output(&*sink);
      auto pass = write(output, &*sink);
      if (pass.bytes!=measure.bytes||pass.incomplete!=measure.incomplete||
          pass.approximate!=measure.approximate||pass.arkts!=measure.arkts||
          pass.host_operations!=measure.host_operations)throw fail(Error::kValue);
      return pass;
    }();
    if (class_scope.close_frames) source.conditional_bindings.clear();
    if (file.CheckUnchanged()) return fail(Error::kFileChanged);
    // The selected contract owns the entire recovered family, including partial
    // output. Do not relabel language-mode code with PrintedSource's legacy
    // default when transferring it across the common record boundary.
    source.contract = identity.contract;
    try {
      const auto map_charge = memory.Reserve(provenance.Bytes());
      source.host_operations = RecordHostRequirements(printed.host_operations, class_scope, memory.Remaining());
    } catch (const TreePrintFailure& error) {
      if (error.kind != TreePrintError::kResourceLimit || !provenance.Bytes()) throw;
      provenance = {};
      source.host_operations = RecordHostRequirements(printed.host_operations, class_scope, memory.Remaining());
    }
    source.text = sink->Finish(!direct);
    source.spans = std::move(provenance.entry);
    source.method_spans = std::move(provenance.methods);
    source.incomplete = printed.incomplete || mode == RecordSourceMode::kBindingDraft;
    source.approximate = printed.approximate;
    source.arkts=printed.arkts;
    source.omitted_members = std::move(omitted_members);
    source.omission_causes=std::move(omission_causes);
    source.environment_cleanup = std::move(cleanup_sites);
    return source;
  } catch (const RecordProgramFailure& failure) { return failure; }
    catch (const RouteRefusal& failure) {return failure;}
    catch (const TreePrintFailure& failure) {
      switch(failure.kind) {
        case TreePrintError::kResourceLimit:return fail_with(Error::kResourceLimit,failure);
        case TreePrintError::kOutputLimit:return fail_with(Error::kOutputLimit,failure);
        case TreePrintError::kWrite:return fail_with(Error::kWrite,failure);
        case TreePrintError::kWorkLimit:return RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{failure})};
        case TreePrintError::kUnsupportedContext:
        case TreePrintError::kInvalidLiteral:return fail_with(Error::kValue,failure);
      }
    }
    catch (const std::bad_alloc&) { return fail(Error::kAllocationFailure); }
    catch (const std::length_error&) { return fail(Error::kAllocationFailure); }
}
RecordSourceResult BuildRecordTree(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, RecordProgramBudget budget, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, RecordPrintDiagnostics* diagnostics,
    const HostOperationBindings* host, RecordSourceMode mode, RecordPositionOutput position_output) {
  bool proposed = false;
  PrivateEntryAttempt private_entry;
  auto result = BuildRecordTreeAttempt(file, header, index, record, context, entry, identity,
      budget, lookup, roles, functions, classes, true, proposed, diagnostics, host, mode, position_output,
      mode == RecordSourceMode::kVerified && classes ? &private_entry : nullptr);
  if (private_entry.selected && !std::holds_alternative<PrintedSource>(result)) {
    const auto* refused = std::get_if<RouteRefusal>(&result);
    const auto* failed = std::get_if<RecordProgramFailure>(&result);
    if ((refused && refused->failure.method_timeout) ||
        (failed && (failed->kind == RecordProgramError::kFileChanged || failed->kind == RecordProgramError::kRead)))
      return result;
    private_entry.installations.reset();
    std::vector<PrivateEntryInput>().swap(private_entry.input);
    // The entry graph covered the entire original method. An independently
    // verified prefix has a different boundary and cannot borrow its flow.
    // The failed attempt has already released its graph before this retry.
    proposed = false;
    result = BuildRecordTreeAttempt(file, header, index, record, context, entry, identity,
        budget, lookup, roles, functions, classes, true, proposed, diagnostics, host, mode, position_output, nullptr);
  }
  if (!proposed || std::holds_alternative<PrintedSource>(result)) return result;
  // Metadata is a naming hint, not authority to capture a descendant's global.
  // A failed name-bearing tree is destroyed before this one bounded retry with
  // generated names. Both attempts use identical semantic/publication gates.
  bool retry = false;
  if (const auto* failure = std::get_if<RecordProgramFailure>(&result))
    retry = failure->kind == RecordProgramError::kValue || failure->kind == RecordProgramError::kClass ||
        failure->kind == RecordProgramError::kFunction;
  if (const auto* failure = std::get_if<RouteRefusal>(&result))
    retry = failure->failure.failure_class == RouteFailureClass::kUnproved ||
        failure->failure.failure_class == RouteFailureClass::kUnsupported;
  if (!retry) return result;
  bool unused = false;
  return BuildRecordTreeAttempt(file, header, index, record, context, entry, identity,
      budget, lookup, roles, functions, classes, false, unused, diagnostics, host, mode, position_output, nullptr);
}

}
