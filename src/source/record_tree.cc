// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <cstddef>
#include "concurrent_print.h"
#include "member_key.h"
#include "class_identifier.h"
#include "tree_print_trace.h"
#include "tree_print_tokens.h"
#include <sstream>
#include "record_positions.h"
#include "prefix_capture.h"
#include "record_close_frames.h"
#include "close_entries.h"
#include "tree_flow.h"
#include "record_host.h"
#include "abcd/analysis/exception_binding_view.h"
#include "cell_names.h"
#include "debug_names.h"
#include "deferred_failure.h"
#include "record_tree.h"
#include "method_performance.h"
#include "family_route_failure.h"
#include "runtime_name.h"
#include "sendable_module_binding.h"
#include "sendable_metadata.h"
#include "abcd/source/module_exports.h"
#include "abcd/analysis/module_store.h"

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
#include "class_capture_flow.h"
#include "family_route_failure.h"
#include "family_print.h"
#include "prepared_family.h"
#include "function_tree.h"
#include "module_aliases.h"
#include "module_store_plan.h"
#include <set>
#include "module_default_export.h"
#include "module_binding_name.h"
#include "../analysis/method_analysis_context.h"
#include "abcd/source/module_enclosure.h"
#include "tree_constants.h"
#include "tree_globals.h"
#include "tree_semantics.h"
#include "abcd/source/scalar_expression.h"
#include "abcd/source/string_literal.h"
#include "abcd/source/tree_printer.h"

namespace abcd::source {
// Only the record publisher can select Ark ambient storage. Its lifetime
// covers descendant construction, never the input or creation-state caches.
class RecordStoreProjection {
 public:
  static RecordModuleContext Bind(RecordModuleContext context, std::size_t count) {
    context.ambient_count_ = count;
    return context;
  }

  // The final syntax census includes class bodies, defaults and captured
  // readers. Allocate collision-free names once across all lexical owners.
  [[nodiscard]] static bool Publish(ModuleEnclosure& enclosure, std::size_t count,
      std::span<const RecordPositionOwner> owners, std::span<const std::u16string> names) {
    const auto external = enclosure.Names().size();
    auto plan = std::make_shared<ModuleStorePlan>();
    plan->exports.resize(count);
    std::vector<bool> reads(count);
    std::set<std::u16string_view> used(names.begin(), names.end());
    std::vector<std::optional<std::size_t>> slots;
    for (const auto& owner : owners) {
      const auto& tree = *owner.tree;
      used.insert(tree.names.begin(), tree.names.end());
      if (tree.modules.empty()) continue;
      slots.assign(tree.symbols.size(), std::nullopt);
      for (const auto& alias : tree.modules) {
        const auto index = alias.target.symbol.value;
        if (alias.target.owner == enclosure.Owner() && index >= external && index - external < count)
          slots.at(alias.symbol.value) = index - external;
      }
      for (const auto& node : tree.expressions) {
        const auto* read = std::get_if<SymbolExpr>(&node.expression);
        if (read && slots.at(read->symbol.value)) reads[*slots[read->symbol.value]] = true;
      }
    }
    std::size_t next = 0;
    const auto fresh = [&] {
      for (;;) {
        auto candidate = "moduleSlot" + std::to_string(next++);
        if (!used.contains(std::u16string(candidate.begin(), candidate.end()))) return candidate;
      }
    };
    for (std::size_t i = 0; i < count; ++i) if (reads[i]) {
      // A private mirror and its export are two writes. Another shared
      // reader could observe the interval between them. Publish only direct
      // shared sinks until a single shared read/write binding is available.
      if (enclosure.Shared()) return false;
      if (plan->hole.empty()) plan->hole = fresh();
      plan->exports[i] = fresh();
    }
    enclosure.stores_ = std::move(plan);
    return true;
  }
};

namespace {
void AppendSourceComment(std::string& output, std::string_view source,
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
    output.append(prefix).append(line);
    first = at = end;
  }
}

// One prefix ends at the first retained conversion. A later key may observe
// that conversion's user effects, so it cannot reuse the first prefix value.
void AppendPrivateKeyInput(std::string& output, const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, abc::MethodPosition entry, RouteInputIdentity identity,
    const FileFunction& parent, const GlobalScope& scope, MethodElapsed& elapsed) {
  if (!parent.cleanup || !parent.record_prefix_gap ||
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
  const auto ordinal = static_cast<std::size_t>(first - members.data());
  auto prepared = VerifiedFunction::PreparePrivateKeyInput(file,header,index,entry,identity,parent,ordinal,&scope);
  const auto* verified = std::get_if<VerifiedFunction>(&prepared);
  if (!verified) return;
  std::ostringstream text;
  const auto emitted = PrintFunctionTree(verified->Tree(),text,&scope,verified->Flow().original.get());
  const auto* printed = std::get_if<PrintedFunction>(&emitted);
  timer.Finish();
  if (printed && !printed->incomplete) {
    const auto heading = "// Recovered input for " + UnresolvedMemberKeyName(first->installation) +
        " before ToPropertyKey at PC " + std::to_string(conversion->value) + "\n";
    AppendSourceComment(output,text.view(),heading);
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
    const auto* definition = [&] {
      if constexpr (std::is_same_v<decltype(site),ExprId>) return original.definitions.Find(site);
      else return original.declarations.Find(site);
    }();
    return definition && definition->binding == source.binding;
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
    const ConstructedFunction& result, const CellPlan& cells) {
  if (!parent.cleanup || !gap.class_signature || !result.flow ||
      !result.flow->original || !result.flow->original->cells) return;
  const auto& cleanup = parent.cleanup->Proof();
  const auto klass = gap.class_signature->ClassSite();
  const auto members = cleanup.PrivateMemberCreationsAt(klass);
  std::vector<abc::CodeOffset> creations;
  creations.reserve(members.size()+2);
  creations.push_back(klass);
  if (!gap.private_methods.empty()) creations.push_back(gap.failed_pc);
  for (const auto& member : members) creations.push_back(member.creation);
  std::ranges::sort(creations);
  const auto duplicate = std::ranges::unique(creations);
  creations.erase(duplicate.begin(),duplicate.end());
  for (const auto creation : creations) {
    for (const auto& capture : cleanup.CaptureInitializationsAt(creation)) {
      const auto binding = BindPrefixCapture(parent,gap,result,cells,capture);
      if (!binding || !IsSourceIdentifier(binding->name)) continue;
      const auto name = binding->name;
      const auto heading = "// Outer capture at PC " + std::to_string(creation.value) +
          ", depth " + std::to_string(capture.address.depth.value) +
          ", slot " + std::to_string(capture.address.slot.value) +
          " uses prefix store PC " + std::to_string(capture.store.value) + " (source binding ";
      constexpr std::string_view ending = ")\n";
      output.append(heading);
      for (const auto unit : name) output.push_back(static_cast<char>(unit));
      output.append(ending);
      bindings.push_back(*binding);
    }
  }
}

void AppendPrivateMethodSignatures(std::string& output, std::span<const PrivateMethodSignature> methods) {
  if (methods.empty()) return;
  const auto append = [&](std::string_view text) { output.append(text); };
  append("\nRecovered private method signatures (names synthesized from lexical slots)\n");
  for (const auto& member : methods) {
    append("  ");
    if (member.placement == abc::ClassPlacement::kStatic) append("static ");
    if (member.function == abc::FunctionKind::kAsync) append("async ");
    if (member.kind == abc::ClassMethodKind::kGenerator || member.function == abc::FunctionKind::kGenerator)
      append("*");
    if (member.kind == abc::ClassMethodKind::kGetter) append("get ");
    if (member.kind == abc::ClassMethodKind::kSetter) append("set ");
    append("#method");
    append(std::to_string(member.slot.value));
    append("(");
    for (std::uint32_t i = 0; i < member.frame.parameters; ++i) {
      if (i) append(", ");
      append("arg");
      append(std::to_string(i));
    }
    append(");\n");
  }
}

void AppendPrivateClassSignatures(std::string& output, std::string& bodies, const RecordPrefixGap& gap,
    const EnvironmentCleanup& cleanup, const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::ClassMethodSites& sites, const analysis::FunctionCreationSites& functions,
    abc::EntityOffset creator, RouteInputIdentity identity,
    const GlobalScope& record_scope,
    bool fields_published, std::span<const PrefixCaptureBinding> captures) {
  const auto* installation = cleanup.PrivateNamesAt(gap.failed_pc);
  if (!installation || installation->allocation_site != gap.begin ||
      (gap.class_signature && installation->class_site != gap.class_signature->ClassSite())) return;
  // Borrow the record inventory for both checks. A missing class name
  // cannot rule out shadowing, so leave free globals unsupported there.
  auto class_scope = record_scope;
  // The helper and the members remain commented fragments. Never install
  // a new global or alter the executable prefix to print a private body.
  if (!class_scope.receiver_call_binding) class_scope.receiver_call_binding = &kProjectedReceiver;
  bool projected_call = false;
  std::optional<std::string_view> class_name;
  if (gap.class_signature && gap.class_signature->Constructor().value < index.methods.size()) {
    class_name = RuntimeName(index.methods[gap.class_signature->Constructor().value]);
    if (class_name && IsSourceIdentifier(*class_name)) class_scope.class_binding = *class_name;
    else class_name.reset();
  }
  std::vector<std::uint16_t> field_names;
  if (fields_published) {
    for (const auto& field : gap.private_field_declarations) field_names.push_back(field.ordinal);
  } else if (!gap.private_methods.empty() && gap.verified_private_fields) {
    // A bound field reference in a commented template needs its lexical
    // identity, not a fabricated initializer or an executable declaration.
    for (const auto& use : gap.private_field_uses)
      if (use.creation == installation->installation && use.action) field_names.push_back(use.field);
  }
  for (const auto& method : gap.private_methods)
    if (method.placement == abc::ClassPlacement::kPrototype) field_names.push_back(method.slot.value);
  std::ranges::sort(field_names);
  const auto duplicates = std::ranges::unique(field_names);
  field_names.erase(duplicates.begin(), duplicates.end());
  const auto bodies_begin = bodies.size();
  const auto append_body = [&](abc::CodeOffset creation, const abc::MethodInfo& method,
                              ClassTreeContext* context) {
    const bool method_template = context && context->TemplateSite();
    if ((!fields_published && !method_template) || (context && context->Callable() != CallableKind::kMethod &&
        context->Callable() != CallableKind::kGeneratorMethod &&
        !(method_template && context->Callable() == CallableKind::kAsyncMethod))) return;
    const auto uses = std::ranges::equal_range(gap.private_field_uses, std::pair{creation, method.offset}, {},
        [](const auto& use) { return std::pair{use.creation, use.method}; });
    std::vector<analysis::PrivateFieldSite> fields;
    fields.reserve(uses.size());
    for (const auto& use : uses) if (use.action) {
      const auto kind = use.method_load ? analysis::PrivateMemberKind::kInstanceMethod
                                        : analysis::PrivateMemberKind::kField;
      fields.push_back({use.pc, use.address, {creator, installation->class_site, use.field, kind},
                        *use.action, use.method_load});
    }
    if (fields.empty() && context && !method_template &&
        (gap.private_methods.empty() || !functions.HasCreations(method.offset))) return;
    MethodElapsed elapsed;
    MethodTiming timer(method.offset,elapsed);
    const auto at = std::ranges::equal_range(captures,creation,{},&PrefixCaptureBinding::creation);
    const auto* scope = class_name ? &class_scope : nullptr;
    std::ostringstream text;
    const auto publish = [&](const auto& result) {
      timer.Finish();
      AppendSourceComment(bodies,text.view(),"// Recovered Ark class member bodies\n");
      if (!projected_call && scope && scope->receiver_call_binding == &kProjectedReceiver &&
          result.host_operations.Contains(HostOperation::kCallReceiver)) {
        projected_call = true;
        std::string helper;
        AppendSourceComment(helper, kReceiverDeclaration, {});
        bodies.insert(bodies_begin, helper);
      }
    };
    if (context && functions.HasCreations(method.offset)) {
      FamilyDestination destination{Strictness::kStrict, scope, FunctionFragment::kClassMember};
      ClassPrivateFieldSites evidence{std::move(fields), {}};
      if (gap.template_window)
        evidence.scope = ClassPrivateFieldScope{&cleanup, &*gap.template_window, creator,
            installation->class_site, {}, gap.private_methods};
      auto input = FamilyPreparation::Read(file, header, index, lookup, roles, functions,
          FunctionContext(std::move(*context)), destination, RecoveryMode::kCompleteOnly,
          nullptr, nullptr, nullptr, nullptr, ClassRootBinding::kBind, {}, FamilyClassMode::kReject,
          nullptr, &evidence);
      auto* preparation = std::get_if<FamilyPreparation>(&input);
      if (!preparation) return;
      auto finished = PreparedFamily::Finish(file, header, index, lookup,
          std::move(*preparation), destination, nullptr);
      const auto* family = std::get_if<PreparedFamily>(&finished);
      if (!family) return;
      const PrivateFieldPrintScope names{{creator, installation->class_site}, field_names};
      auto draft = family->PrintDraft(destination, text, 0, nullptr, nullptr, nullptr, &names);
      if (const auto* result = std::get_if<PrintedFamilyDraft>(&draft)) publish(*result);
      return;
    }
    auto prepared = context
        ? VerifiedFunction::PreparePrivateClassMember(file,header,index,std::move(*context),fields,
              std::span<const PrefixCaptureBinding>(at.begin(),at.end()),scope)
        : VerifiedFunction::PreparePrivateClassConstructor(file,header,index,*gap.class_signature,identity,creator,fields,scope);
    const auto* verified = std::get_if<VerifiedFunction>(&prepared);
    if (!verified) return;
    const auto printed = PrintPrivateClassMember(*verified,field_names,text,scope);
    if (const auto* result = std::get_if<PrintedFunction>(&printed)) publish(*result);
  };
  // A private template is installed by the private-name operation. Its
  // body can be verified without assuming an executable class initializer.
  for (const auto& method : gap.private_methods) {
    if (method.target.value >= index.methods.size()) continue;
    const auto& target = index.methods[method.target.value];
    auto context = ClassTreeContext::PrivateTemplate(identity,creator,target.offset,*installation,method);
    if (context) append_body(installation->installation,target,&*context);
  }
  if (!gap.class_signature) return;
  // Only commented fragments may use the checked template window. The
  // complete class still needs a separate installation and lifetime proof.
  fields_published = fields_published && (gap.private_installation || gap.template_window);
  const auto& signature = *gap.class_signature;
  if (signature.Constructor().value >= index.methods.size() ||
      roles.At(signature.Constructor()) != analysis::MethodRole::kConstructor) return;
  const auto& constructor = index.methods[signature.Constructor().value];
  if (!class_name) return;
  const auto append = [&](std::string_view text) {
    output.append(text);
    return true;
  };
  const auto parameters = [&](std::uint32_t count) {
    if (!append("(")) return false;
    for (std::uint32_t i = 0; i < count; ++i)
      if ((i && !append(", ")) || !append("arg") || !append(std::to_string(i))) return false;
    return append(");\n");
  };
  const auto begin = output.size();
  if (!append("\nRecovered class signatures for ") || !append(*class_name) ||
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
      if (!std::holds_alternative<std::size_t>(WriteStringLiteral(key,quoted))) return false;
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
  append_body(signature.ClassSite(),constructor,nullptr);
  for (const auto& member : cleanup.BufferedMembersAt(signature.ClassSite())) {
    if (member.method.value >= index.methods.size()) continue;
    const auto& method = index.methods[member.method.value];
    if (method.owner_offset != constructor.owner_offset) continue;
    const auto occurrence = sites.FindOccurrence(method.offset,creator,signature.ClassSite(),member.property);
    if (!occurrence) continue;
    auto selected = ClassTreeContext::Resolve(file,header,index,lookup,roles,sites,*occurrence,
        identity,record_scope.family_destination);
    auto* context = std::get_if<ClassTreeContext>(&selected);
    if (!context) continue;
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
    if (std::holds_alternative<std::monostate>(member.key)) continue;
    if (checked_prototype != member.prototype_key) {
      checked_prototype = member.prototype_key;

      is_prototype = CheckPrototypeKey(file,header,index,creator,*checked_prototype);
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
          identity,CreationContextMode::kMethodBody);
      const auto* context = std::get_if<CreationTreeContext>(&selected);
      if (!context) continue;
      if (context->Frame().parameters != context->Site().creation.length.value) continue;
      std::optional<std::u16string> name;
      if (const auto* constant = std::get_if<abc::PoolIndex>(&member.key)) {

        auto decoded = ReadClassMemberKey(file,header,index,creator,*constant);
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

bool RetryReceiverFlow(const FailureCauseChain& causes, std::optional<abc::EntityOffset> method,
                       std::span<const std::uint32_t> scheduled) {
  if (!method || !std::ranges::binary_search(scheduled, method->value)) return false;
  const auto path = causes.View();
  if (causes.truncated || path.size() != 3) return false;
  const auto is = [&](std::size_t index, auto error) {
    return path[index].domain == FailureDomain<decltype(error)>() &&
        path[index].value == static_cast<std::uint32_t>(error);
  };
  return is(0, FunctionTreeError::kSemantics) && is(1, TreeFlowError::kStructure) &&
      is(2, TreeObligation::kFlow);
}

std::optional<std::pair<std::uint32_t, std::uint32_t>> GuardedStoreRetry(
    std::optional<abc::EntityOffset> method, const std::optional<TreeFailureEvidence>& tree) {
  if (!method || !tree || !tree->expected_owner || !tree->expected_owner->working_pc) return {};
  const auto& owner = *tree->expected_owner;
  // A declaration covering the direct reads can still exclude a closure
  // creation. Request only that method's exact store. Replay must prove
  // activation, TDZ checks and lexical placement again.
  if (tree->obligation == TreeObligation::kDeferredDeclaration) {
    if (tree->location.method != method || owner.method != method ||
        !tree->location.operation || !owner.operation) return {};
  } else if (tree->obligation != TreeObligation::kBindings) return {};
  return std::pair{method->value, owner.working_pc->value};
}

// The normal plan found an exact array input, but no matching logical
// consumer. A physical replay can place that selection at its use site.
bool RetryArraySelection(const EvaluationEvidence& evidence) {
  const auto* array = std::get_if<ArrayInitializationError>(&evidence.plan_cause);
  return array && *array == ArrayInitializationError::kOperand &&
      evidence.obligation == EvaluationObligation::kLogicalInput &&
      evidence.value && evidence.use && evidence.use == evidence.expected_consumer;
}
// A receiver-only trial can replace a partial record only when every
// unrelated gap survives in publication order and every requested gap
// disappears. Keep the whole verified print, including its own diagnostics.
static bool RecoveredReceiverMembers(const PrintedSource& original, const PrintedSource& trial,
                              std::span<const std::uint32_t> receivers) {
  if (!original.incomplete || !trial.incomplete || trial.omitted_members.empty() ||
      trial.omitted_members.size() >= original.omitted_members.size() ||
      trial.module_entry_binding != original.module_entry_binding) return false;
  auto next = trial.omitted_members.begin();
  for (const auto& gap : original.omitted_members) {
    if (std::ranges::binary_search(receivers, gap.method.value)) {
      if (!gap.call_reference || !NeedsSavedReceiver(*gap.call_reference)) return false;
      continue;
    }
    if (next == trial.omitted_members.end() || next->constructor != gap.constructor ||
        next->member != gap.member || next->method != gap.method || next->cause != gap.cause ||
        next->pc != gap.pc || next->working_pc != gap.working_pc ||
        next->creation_method != gap.creation_method || next->creation_pc != gap.creation_pc)
      return false;
    ++next;
  }
  return next == trial.omitted_members.end();
}
struct ReceiverProjection {
  bool eligible = false;
  bool approximate_import = false;
  bool omitted_reference = false;
  bool blocked_conditional_export = false;
  std::vector<std::uint32_t> iterator_methods, receiver_methods;
  std::vector<std::pair<std::uint32_t, std::uint32_t>> guarded_stores;

  void ObserveIterator(const FailureCauseChain& causes, std::optional<abc::EntityOffset> method) {
    if (!method) return;
    for (const auto& cause : causes.View()) {
      const auto is = [&](auto error) {
        return cause.domain == FailureDomain<decltype(error)>() &&
            cause.value == static_cast<std::uint32_t>(error);
      };
      if (is(CloseEntryError::kLoop) || is(CloseEntryError::kAdvanceIdentity) ||
          is(CloseOwnershipGap::kBodyDispatch) || is(CompletionPortError::kActivation) ||
          is(CompletionError::kRetainedContinuation) || is(ExpressionError::kUnavailableValue) ||
          is(TreeCensusError::kOrphanExpression) || is(CompletionPortError::kTarget) ||
          is(ControlError::kCrossEntry) || is(TreeFlowError::kControl) ||
          is(TreeObligation::kForOfRecovery) ||
          is(TreeObligation::kForOfCorrespondence)) {
        iterator_methods.push_back(method->value);
        return;
      }
    }
  }

  // A retry is useful for a saved property value or a distinct receiver.
  // A region boundary alone does not justify changing the call destination.
  // The new plan still proves every explicit operand and its effect order.
  bool Retry(const std::optional<CallReferenceEvidence>& reference) const {
    return reference && (approximate_import || NeedsSavedReceiver(*reference));
  }
};

// One BuildRecordTree call fixes the file, entry, site indexes and module
// attributes. Neither name selection nor a receiver/prefix retry changes
// the entry ABI. Cache a successful ordinary decision as well as a frame.
struct RecordEntryRoute {
  explicit RecordEntryRoute(const RecordContext& bound) : record(bound) {}
  const RecordContext& record;
  std::optional<ModuleExportResult> exports;
  bool resolved = false;
  std::optional<FunctionContext> context;
};

static RecordSourceResult BuildRecordTreePlan(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, bool metadata_names, bool& proposed_names, const HostOperationBindings* host, RecordSourceMode mode,
    RecordPositionOutput position_output, PrivateEntryAttempt* private_entry,
    const ReceiverProjection* project_receiver, ReceiverProjection& receiver, RecordEntryRoute& route) {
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
    const auto& module = route.record.module;
    if (!module) return fail_with(Error::kModule, RecordModuleProofError::kOwner);
    const ModuleOwnerId owner{record.offset.value};
    ModuleBindingNames local_names;
    auto enclosed = ModuleEnclosure::Build(file, header, context, identity, owner, &local_names);
    auto* enclosure = std::get_if<ModuleEnclosure>(&enclosed);
    if (!enclosure) {
      const auto error = std::get<ModuleEnclosureError>(enclosed);
      if (error == ModuleEnclosureError::kResourceLimit) return fail_with(Error::kResourceLimit, error);
      if (error == ModuleEnclosureError::kFileChanged) return fail_with(Error::kFileChanged, error);
      if (error == ModuleEnclosureError::kWorkLimit)
        return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
      return fail_with(Error::kModule, error);
    }
    const auto external = enclosure->Names().size();
    // Reuse the wire slot grouping and duplicate-export validation. Source names
    // below are metadata-derived (including anonymous binding synthesis),
    // never names obtained from a paired source file.
    // Only immutable wire exports survive a naming/receiver retry.
    // A streaming source must still perform the original reads.
    if (!route.exports || file.Snapshot().empty())
      route.exports.emplace(BuildModuleExports(file, header, *module));
    const auto& exports = *route.exports;
    const auto* slots = std::get_if<ModuleExports>(&exports);
    if (!slots) return fail_from(Error::kExport, exports);
    if (local_names.locals.size() != slots->slot_count() ||
        local_names.rows.size() != slots->Aliases().size()) return fail(Error::kExport);
    for (std::size_t row = 0; row < local_names.rows.size(); ++row)
      if (local_names.rows[row] != slots->Aliases()[row].slot.value) return fail(Error::kExport);
    // The native enumeration proof consumes the original Before/Commit
    // ports, including entries whose handlers only pop their lexical frames.
    // Reuse the instruction census for route selection, then prove the loop
    // and its actual handlers in the phased family.
    const auto& entry_method = index.methods[entry.value];
    // A selected entry needs the same module ABI as a naturally phased
    // entry. Recompute this decision once when a normal entry is promoted.
    const bool physical_entry = functions && project_receiver &&
        std::ranges::binary_search(project_receiver->iterator_methods, entry_method.offset.value);
    if (!route.resolved || (physical_entry && !route.context)) {
      const bool sendable_class = classes && classes->CreatesSendableClass(entry_method.offset);
      const bool sendable_creator = sendable_class || (functions &&
          std::ranges::any_of(functions->FromCreator(entry_method.offset), [&](auto id) {
            const auto* site = functions->At(id);
            return site && site->creation.kind == analysis::CreationKind::kFunction &&
                site->resolved.attributes.sendable;
          }));
      // es2panda emits hasTopLevelAwait on the record. Preserve the module
      // ABI and prove suspension, resolution and rejection with the async
      // body normalizer before printing the entry directly at module scope.
      const auto* attributes = route.record.attributes;
      const bool async_entry = attributes && attributes->top_level_await.value_or(false);
      if (async_entry && !functions) return fail_with(Error::kModule, RecordModuleKindError::kTopLevelAwait);
      bool phased_entry = physical_entry || async_entry || (functions && functions->HasPropertyEnumeration(entry));
      if (!phased_entry && functions && entry_method.code && (entry_method.code->try_count || sendable_creator)) {
        const auto& method = entry_method;
        auto decoded = abc::DecodeMethodBody(file, header.profile, *method.code);
        auto* body = std::get_if<abc::MethodBody>(&decoded);
        if (!body) return fail_with(Error::kBody, std::get<abc::BodyFailure>(decoded));
        static_cast<void>(analysis::EraseTransparentRethrowRegions(*body));
        const std::uint64_t frame_size = std::uint64_t{method.code->registers} + method.code->arguments;
        const bool sendable_storage = sendable_creator && std::ranges::any_of(body->instructions, [&](const auto& instruction) {
          return std::holds_alternative<analysis::PushSendableEnvironment>(
              analysis::LiftLexicalInstruction(instruction.decoded, frame_size));
        });
        phased_entry = sendable_storage || (!body->tries.empty() && !OnlyEnvironmentCleanupHandlers(*body));
      }
      if (phased_entry) {
        if (!entry_method.code) return fail(Error::kBody);
        const auto call = abc::ReadCallType(file, header, index, entry_method.annotations);
        const auto* type = std::get_if<abc::CallType>(&call);
        if (!type) return fail_with(Error::kRead, std::get<abc::MetadataError>(call));
        const auto framed = abc::BuildFrameLayout(entry_method.code->registers, entry_method.code->arguments,
            abc::DecodeCallFlags(type->value));
        const auto* frame = std::get_if<abc::FrameLayout>(&framed);
        if (!frame) return fail(Error::kFrame);
        route.context.emplace(EntryTreeContext{identity, entry, entry_method.offset, *frame,
            async_entry ? RecordEntryKind::kAsyncModule : RecordEntryKind::kModule});
      }
      route.resolved = true;
    }
    const auto& entry_context = route.context;
    std::optional<ConstructedFunction> entry_result;
    ConstructedFunction* result = nullptr;
    auto class_scope = RecordHostScope(host);
    // Family import selects its iterator surface before the entry function
    // exists. Install all requested capabilities before that first read.
    receiver.eligible = mode == RecordSourceMode::kVerified && !host &&
        identity.contract == SourceContract::kLanguageSourceV10;
    const bool reflect = project_receiver && receiver.eligible;
    if (reflect) {
      if (!project_receiver->receiver_methods.empty() || project_receiver->guarded_stores.empty())
        class_scope.receiver_call_binding = &kProjectedReceiver;
      class_scope.saved_receiver_methods = project_receiver->receiver_methods;
      class_scope.guarded_stores = project_receiver->guarded_stores;
      if (!project_receiver->iterator_methods.empty()) {
        class_scope.iterator_bindings = &kProjectedIterator;
        class_scope.replay_iterator_methods = project_receiver->iterator_methods;
      }
    }
    bool needs_arkts = enclosure->Shared() || enclosure->HasLazy();
    const RecordPrefixGap* record_gap = nullptr;
    std::vector<std::uint8_t> uninitialized;
    std::size_t uninitialized_count = 0;
    bool conditional_export = false;
    std::optional<RecordModuleContext> projected_stores;
    const auto retain_uninitialized = [&](std::size_t slot) {
      if (!record_gap && identity.contract != SourceContract::kLanguageSourceV10)
        throw fail(Error::kInitializer);
      if (uninitialized.empty()) {
        uninitialized.resize(slots->slot_count());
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
    EntryFrameAttempt entry_frame;
    auto* frame_attempt = mode == RecordSourceMode::kVerified && !entry_context &&
        !enclosure->Shared() && !enclosure->HasLazy() ? &entry_frame : nullptr;
    FileFunction* function = nullptr;
    if (functions) {
      auto read = ReadFunctionFamily(file, header, index, lookup, roles, *functions, entry, identity, &context, entry_context ? &*entry_context : nullptr, owner,
          FamilyClassMode::kRetainRoot, nullptr, {}, nullptr, classes, nullptr, {},
          class_scope.family_destination, SelectIteratorSurface(&class_scope), lexical_bindings,
          nullptr, nullptr, private_entry, entry, nullptr, frame_attempt);
      if (const auto* error = std::get_if<FamilyFileFailure>(&read))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      family.emplace(std::get<FileFamily>(std::move(read)));
      if (family->members.empty() || (family->members.front().function.Phase() != nullptr) != entry_context.has_value())
        return fail(Error::kBody);
      if (!entry_context) function = &family->members.front().function.Normal();
    } else {
      MethodTiming timing(index.methods[entry.value].offset, standalone_elapsed);
      auto loaded = ReadFunctionValues(file, header, index, entry, identity,
          InputCaptureMode::kClosed, &context, nullptr, nullptr, FunctionBodyMode::kOriginal,
          nullptr, nullptr, 0, {}, nullptr, nullptr, frame_attempt);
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
    }
    if (function) record_gap = function->record_prefix_gap.get();
    // A saved function can outlive its property Reference. Only retry a
    // verified language export without an explicit host. The native attempt
    // must first establish a missing receiver proof, independently of imports.
    receiver.eligible = receiver.eligible && (function || entry_context);
    // Phased entries share the family host scope but have no normal
    // FileFunction. Require independent call evidence for their retry.
    receiver.approximate_import = receiver.eligible && function &&
        std::ranges::any_of(function->values.modules.pairs, &ModuleReadSite::approximate);
    std::string gap_notice, capture_notice;
    std::vector<EnvironmentCleanupSite> cleanup_sites;
    std::vector<std::u16string> names;
    std::vector<std::u16string> class_local_names;
    std::vector<NameEvidence> class_local_evidence;
    std::vector<SendableModuleBinding> class_slots;
    const auto aliases = slots->Aliases();
    names.reserve(external + slots->slot_count());
    for (const auto& name : enclosure->Names()) {
      names.emplace_back(name.begin(), name.end());
    }
    for (auto& name : local_names.locals) names.push_back(std::move(name));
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
      auto read = abc::ReadStringEntity(file, header, item.exported);
      auto* name = std::get_if<std::u16string>(&read);
      if (!name) return fail(Error::kRead);
      indirect_names.push_back(std::move(*name));
      export_order.push_back(indirect_names.back());
    }
    std::sort(export_order.begin(), export_order.end());
    if (std::adjacent_find(export_order.begin(), export_order.end()) != export_order.end())
      return fail(Error::kExport);
    const auto callable_entry = [](const FunctionTree& tree) {
      return tree.self_form == SelfForm::kModuleEntryInput && tree.self.has_value();
    };
    const auto can_project = [&] {
      // ModuleEnclosure already verified shared ESM and excluded top-level await.
      return !record_gap && slots->slot_count() &&
          (enclosure->Shared() || context.OrdinarySynchronous(file, record.offset)) &&
          identity.contract == SourceContract::kLanguageSourceV10;
    };
    const auto project_stores = [&] {
      if (!can_project()) return;
      projected_stores.emplace(RecordStoreProjection::Bind(context, slots->slot_count()));
      needs_arkts = true;
    };
    // Only reached for a previously refused first store outside the root
    // control sequence. A new outer let can be observed before its first
    // assignment. Exclude local readers, reentrant use of the entry, nested
    // writers and requests that may directly resolve back to this record.
    const auto conditional_sink = [&] {
      if (!can_project() || mode != RecordSourceMode::kVerified || enclosure->Shared() ||
          enclosure->HasLazy() || slots->slot_count() != 1 || aliases.size() != 1 ||
          context.Storage(file, record.offset) != ModuleStorage::kIsolated ||
          record.first_method > index.methods.size() || record.method_count > index.methods.size() - record.first_method)
        return false;
      const std::string_view descriptor = record.descriptor;
      if (!descriptor.starts_with("L&") || !descriptor.ends_with("&;") || descriptor.size() <= 4) return false;
      const auto own = descriptor.substr(2, descriptor.size() - 4);
      constexpr std::string_view prefix = "@normalized:N&";
      for (const auto request : module->requests) {
        const auto decoded = abc::ReadEncodedStringEntity(file, header, request);
        const auto* name = std::get_if<abc::EncodedStringView>(&decoded);
        if (!name) return false;
        auto fields = name->text;
        if (fields.starts_with("@ohos:") || fields.starts_with("@hms:")) continue;
        if (!fields.starts_with(prefix)) return false;
        fields.remove_prefix(prefix.size());
        for (int i = 0; i < 2; ++i) {
          const auto end = fields.find('&');
          if (end == fields.npos) return false;
          fields.remove_prefix(end + 1);
        }
        const auto end = fields.find('&');
        if (!end || end == fields.npos || fields.find('&', end + 1) != fields.npos) return false;
        const auto path = fields.substr(0, end);
        if (path == own || path.starts_with('/') || path.ends_with('/') ||
            path.find("//") != path.npos || path.find_first_of(".\\:#?") != path.npos) return false;
      }
      using Op = abc::Opcode;
      for (const auto& method : std::span(index.methods).subspan(record.first_method, record.method_count)) {
        if (!method.code || method.owner_offset != record.offset) return false;
        auto read = abc::BorrowMethodBody(file, header.profile, *method.code);
        if (const auto* error = std::get_if<abc::BodyFailure>(&read)) {
          if (error->kind == abc::BodyError::kResourceLimit) throw fail(Error::kResourceLimit);
          return false;
        }
        for (const auto& site : std::get<std::shared_ptr<const abc::MethodBody>>(read)->instructions) {
          const auto op = site.decoded.opcode;
          if (op == Op::kDYNAMICIMPORT || op == Op::kDEPRECATED_DYNAMICIMPORT_PREF_V8 ||
              op == Op::kDEPRECATED_LDMODULEVAR_PREF_ID32_IMM8 || op == Op::kDEPRECATED_STMODULEVAR_PREF_ID32 ||
              (op == Op::kLDFUNCTION && method.offset == entry_method.offset)) return false;
          const auto lifted = analysis::LiftModuleLoad(site.decoded);
          if (const auto* load = std::get_if<analysis::ModuleLoad>(&lifted);
              load && load->space == analysis::ModuleSpace::kLocal) return false;
          if (method.offset != entry_method.offset &&
              std::holds_alternative<analysis::ModuleStore>(analysis::LiftModuleStore(site.decoded))) return false;
        }
      }
      return true;
    };
    if (!entry_context) {
    MethodTiming timing(index.methods[entry.value].offset,
        family ? family->members.front().function.Elapsed() : standalone_elapsed);
    const auto& graph = function->values.graph;
    // The record entry is a separate occurrence from its family members.
    // Drop its verification state before transferring the family below.
    std::optional<analysis::MethodAnalysisContext> entry_analysis(std::in_place, graph);
    if (function->frame.parameters) return fail(Error::kFrame);
    if (function->cleanup) {
      auto sites = function->cleanup->Sites(record_gap ? std::optional{record_gap->begin} : std::nullopt);
      if (std::holds_alternative<CleanupError>(sites)) return fail(Error::kResourceLimit);
      cleanup_sites = std::get<std::vector<EnvironmentCleanupSite>>(std::move(sites));
    }
    auto controlled = BuildControlPlan(graph);
    auto* control = std::get_if<ControlPlan>(&controlled);
    if (!control) return fail_from(Error::kBody, controlled);
    // The normal module entry is rendered separately from its child family.
    // Its object installations still belong to the same creator graph.
    const auto* object_descriptors = family && family->members.front().object_descriptors
        ? &*family->members.front().object_descriptors : nullptr;
    const auto object_definitions = object_descriptors
        ? std::span<const MemberDefinitionSite>(object_descriptors->sites)
        : std::span<const MemberDefinitionSite>{};
    auto resolved = ResolveTreeConstants(file, header, index, index.methods[entry.value].offset,
        graph, {}, {}, object_descriptors);
    auto* constants = std::get_if<TreeConstants>(&resolved);
    if (!constants) return fail_from(Error::kValue, resolved);
    auto found_prototypes = FindClassPrototypeReads(graph);
    auto* prototype_reads = std::get_if<ClassPrototypeReads>(&found_prototypes);
    if (!prototype_reads) {
      const auto error = std::get<ClassPrototypeError>(found_prototypes);
      if (error == ClassPrototypeError::kResourceLimit) return fail_with(Error::kResourceLimit, error);
      if (error == ClassPrototypeError::kWorkLimit)
        return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
      return fail_with(Error::kValue, error);
    }
    std::erase_if(prototype_reads->reads, [&](const auto& site) {
      return !HasClassPrototypeKey(site, constants->View(), constants->names, constants->texts);
    });
    // The evaluation plan owns class member placement. Its tree operand
    // check verifies the spelling of every projected prototype read.
    class_scope.module_enclosure = enclosure;
    FunctionSyntax syntax{};
    syntax.identity = identity; syntax.method = index.methods[entry.value].offset; syntax.owner = {family ? 0U : 1U};
    syntax.callable = CallableKind::kFunction; syntax.strictness = Strictness::kStrict;
    syntax.module_entry = true;
    if (metadata_names) {
      auto named = ResolveCellNames(file, header, index, index.methods[entry.value].offset,
          graph, constants->names, syntax.locals);
      if (const auto* error = std::get_if<abc::MetadataError>(&named)) {
        if (*error == abc::MetadataError::kFileChanged) return fail_with(Error::kFileChanged, *error);
        if (*error == abc::MetadataError::kResourceLimit) return fail_with(Error::kResourceLimit, *error);
        return fail_with(Error::kRead, *error);
      } else if (std::holds_alternative<TreeConstantError>(named)) {
        const auto constant_error = std::get<TreeConstantError>(named);
        if (constant_error == TreeConstantError::kResourceLimit) return fail_with(Error::kResourceLimit, constant_error);
        if (constant_error == TreeConstantError::kWorkLimit)
          return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
        return fail_with(Error::kValue, constant_error);
      }
      const auto& method = index.methods[entry.value];
      if (method.debug_info) {
        abc::DebugScopes scopes;
        const auto decoded = RecoverParameterNames(file, header, method, function->frame,
            function->body, {}, ParameterNameDomain::kSourceTree, &scopes);
        if (const auto* error = std::get_if<abc::MetadataError>(&decoded))
          return fail_with(Error::kValue, *error);
        if (const auto* error = std::get_if<ParameterNameError>(&decoded);
            error && *error == ParameterNameError::kResourceLimit) return fail(Error::kResourceLimit);
        if (const auto error = ResolveDebugNames(file, header, function->frame, function->body,
                graph, scopes, constants->names, syntax.debug_names)) return fail_with(Error::kValue, *error);
      }
      proposed_names = !syntax.locals.empty() || !syntax.debug_names.empty();
    }
    // The entry tree's module symbol table: imports read-only, locals mutable,
    // in the shared metadata order above.
    syntax.modules.reserve(names.size());
    const auto name_count = constants->names.size() + names.size();
    if (name_count < constants->names.size()) return fail(Error::kResourceLimit);
    if (name_count > constants->names.capacity()) {
      constants->names.reserve(name_count);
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
        context, owner, {});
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
    // The full destination inventory includes unused imports and local stores.
    // Match each freshly proved read to that same slot/name; never turn an
    // import into a copied value or a local read into an external declaration.
    for (const auto& alias : bindings->aliases) {
      const auto slot = alias.target.symbol.value;
      if (alias.target.owner != owner || slot >= names.size() ||
          alias.name.value >= bindings->names.size() ||
          names[slot] != bindings->names[alias.name.value]) return fail_with(Error::kModule, RecordModuleProofError::kAliasBinding);
    }
    std::vector<std::optional<analysis::OpId>> initializers(slots->slot_count());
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
    std::optional<analysis::MethodOrder> initialization_flow;
    if (placed != stores) {
      if (!graph.phases.empty()) return fail_with(Error::kValue, analysis::ValueAvailabilityError::kInvalidGraph);
      auto checked = analysis::VerifyMethodOrder(graph);
      if (const auto* error = std::get_if<analysis::ValueAvailabilityError>(&checked)) {
        if (*error == analysis::ValueAvailabilityError::kResourceLimit) return fail_with(Error::kResourceLimit, *error);
        if (*error == analysis::ValueAvailabilityError::kWorkLimit)
          return RouteRefusal{{RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, {}}};
        return fail_with(Error::kValue, *error);
      }
      initialization_flow.emplace(std::get<analysis::MethodOrder>(std::move(checked)));
    }
    for (std::size_t i = 0; i < graph.ops.size(); ++i) {
      const auto& op = graph.ops[i];
      if (op.life != analysis::ValueLife::kLive) continue;
      const auto* store = std::get_if<analysis::ValueModuleWrite>(&op.operation);
      if (!store || std::holds_alternative<ModuleStoreConstant>(constants->operations[i])) continue;
      if (store->slot.value >= initializers.size()) return fail(Error::kExport);
      const auto initialized = initializers[store->slot.value];
      if (!initialized && stores == 1 && conditional_sink()) {
        conditional_export = true;
        syntax.modules[external].local = false;
        constants->operations[i] = ModuleStoreConstant{store->slot,
            {owner, {static_cast<std::uint32_t>(external)}}, false};
        ++placed;
        continue;
      }
      if (!initialized || !initialization_flow) return fail(Error::kInitializer);
      const auto& declaration = graph.ops[initialized->value];
      if (declaration.block == op.block ? declaration.order >= op.order :
          !initialization_flow->Tree().Dominates({declaration.block.value}, {op.block.value}))
        return fail(Error::kInitializer);
      constants->operations[i] = ModuleStoreConstant{store->slot,
          {owner, {static_cast<std::uint32_t>(external + store->slot.value)}}, false};
      ++placed;
    }
    if (placed != stores) return fail(Error::kInitializer);
    initialization_flow.reset();
    // A metadata slot with no store has no executable declaration. Preserve
    // the export in ArkTS only when no verified code uses the uninitialized
    // slot. The conditional export already owns a declaration outside the loop.
    for (std::size_t slot = 0; slot < initializers.size(); ++slot)
      if (!initializers[slot] && !conditional_export) retain_uninitialized(slot);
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
        } else if constexpr (std::is_same_v<T, ConcurrentFailure>) {
          if (error.kind == ConcurrentError::kResourceLimit || error.kind == ConcurrentError::kWorkLimit) {
            RouteFailure failure{error.kind == ConcurrentError::kResourceLimit ? RouteFailureClass::kMemoryLimit :
                RouteFailureClass::kWorkLimit, ValueRouteError::kContextStage, error.pc};
            failure.concurrent = error; failure.method = error.method; failure.working_pc = error.working_pc;
            CollectFailureCauses(error, failure.causes);
            return RouteRefusal{failure};
          }
          RecordProgramFailure failure{Error::kClass, error.pc};
          failure.concurrent = error; failure.method = error.method; failure.working_pc = error.working_pc;
          CollectFailureCauses(error, failure.causes);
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
      if (!function->private_installations)
        return fail_with(Error::kInitializer, ClassInitializerError::kInput);
      evaluation_classes.private_installations = function->private_installations;
    }
    std::optional<CreatorClassInput> class_input;
    CreatorClasses creator_classes;
    const bool has_children = family && family->members.size() > 1;
    if (!function->values.classes.classes.empty()) {
      if (!functions || !classes) return fail(Error::kClass);
      class_input.emplace(CreatorClassInput{file,header,index,lookup,roles,*functions,*classes,
          ClassCreator{*function}.AsModuleEntry(),identity,
          {index.methods[entry.value].offset,family?family->first_owner:syntax.owner,{0}}});
      auto discovered=DiscoverCreatorClasses(*class_input);
      if(const auto* failure=std::get_if<CreatorClassFailure>(&discovered))
        return class_failure(failure->cause,failure->operation);
      creator_classes=std::get<CreatorClasses>(std::move(discovered));
      for(const auto& task:creator_classes.tasks) constants->operations[task.operation.value]=task.tree;
      const auto first=std::uint64_t{syntax.owner.value}+(family? family->members.size():1);
      if(first>UINT32_MAX)return fail(Error::kResourceLimit);
      auto prepared=PrepareCreatorClasses(*class_input,creator_classes,&class_scope,
          {static_cast<std::uint32_t>(first)},RecoveryMode::kAllowPartial,
          has_children ? ClassRootBinding::kRequirements : ClassRootBinding::kBind,
          {.lexical_bindings = lexical_bindings});
      if(const auto* failure=std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(failure->cause,failure->operation);
    }
    std::optional<PreparedRecordFamily> prepared_family;
    std::optional<MethodTiming> entry_tree_timing;
    if (has_children) {
      timing.Finish();
      auto prepared = PrepareRecordFamilyTrees(file, header, index, *family, lookup,
          &class_scope, class_input ? &*class_input : nullptr, class_input ? &creator_classes : nullptr);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&prepared))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      if (const auto* error = std::get_if<CreatorClassFailure>(&prepared))
        return class_failure(error->cause, error->operation);
      prepared_family.emplace(std::get<PreparedRecordFamily>(std::move(prepared)));
      entry_tree_timing.emplace(function->input.Method(), family->members.front().function.Elapsed());
    }
    const auto children = family ? std::span<const FunctionBinding>(family->members.front().children) : std::span<const FunctionBinding>{};
    const auto* cells = family ? family->members.front().function.Cells() : nullptr;
    const auto demands = cells ? std::span<const CellDemand>(cells->demands) : std::span<const CellDemand>{};
    auto& pending_classes=creator_classes.tasks;
    auto requests = CollectRecordEntryDeferredCells(family ? &*family : nullptr, creator_classes);
    if (const auto* error = std::get_if<FamilyTreeError>(&requests)) {
      if (*error == FamilyTreeError::kResourceLimit) return fail(Error::kResourceLimit);
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{FamilyTreeFailure{FileFamily::kRoot, *error}})};
    }
    auto deferred = std::get<std::vector<DeferredCellInitialization>>(std::move(requests));
    const auto host_operations = MethodHostOperations(&class_scope, function->input.Method());
    auto evaluated = BuildEvaluationPlan(graph, IncomingCells::kReject, children, bindings->evaluations, demands,
        function->values.initializers.calls, closure_writes, function->values.definitions.sites, {}, {}, function->self_order ? &*function->self_order : nullptr, prototype_reads->reads,
        {identity.contract, constants->View(), constants->names}, nullptr, deferred, object_definitions,
        {}, EvaluationPlan::CellCoverage::kAccesses, SelectReceiverUses(host_operations), evaluation_classes);
    auto* evaluation = std::get_if<EvaluationPlan>(&evaluated);
    if (!evaluation) return fail_from(Error::kValue, evaluated);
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
      if (!VerifyDeferredCells(graph, *evaluation->cells))
        return deferred_failure(DeferredCellError::kPlacement, &deferred.front());
    }
    auto view = constants->View();
    view.host_operations = host_operations;
    view.destination = class_scope.family_destination;
    syntax.names = std::move(constants->names); syntax.texts = std::move(constants->texts);
    auto constructed = BuildFunctionTree(graph, *control, *evaluation, std::move(syntax), view);
    auto* built = std::get_if<ConstructedFunction>(&constructed);
    if (!built) return fail_from(Error::kValue, constructed);
    entry_result.emplace(std::move(*built)); result = &*entry_result;
    // Recheck the actual emitted tree against the complete metadata inventory.
    // Entry-body locals and imports occupy the same native ESM scope even
    // though the shared function tree models their ownership separately.
    if (result->tree.modules.size() != names.size() - uninitialized_count)
      return fail_with(Error::kModule, RecordModuleProofError::kReadInventory);
    std::vector<bool> seen(names.size());
    for (const auto& alias : result->tree.modules) {
      const auto slot = alias.target.symbol.value;
      if (alias.target.owner != owner || slot >= names.size() || is_uninitialized(slot) || seen[slot] ||
          alias.symbol.value >= result->tree.symbols.size()) return fail_with(Error::kModule, RecordModuleProofError::kSymbolRange);
      seen[slot] = true;
      const bool local = slot >= external;
      const auto& symbol = result->tree.symbols[alias.symbol.value];
      const bool declared_here = local && !conditional_export;
      if (alias.local != declared_here || alias.access != (local ? ModuleAccess::kMutable : ModuleAccess::kReadOnly) ||
          symbol.kind != (declared_here ? BindingKind::kLocal : BindingKind::kModule) ||
          symbol.evidence != (local ? local_names.evidence[slot - external] : enclosure->Evidence()[slot]) ||
          symbol.name.value >= result->tree.names.size() ||
          result->tree.names[symbol.name.value] != names[slot]) return fail_with(Error::kModule, RecordModuleProofError::kSymbolBinding);
    }
    lexical_names.reserve(result->tree.symbols.size()); lexical_views.reserve(result->tree.symbols.size());
    for (const auto& symbol : result->tree.symbols) {
      if (symbol.kind == BindingKind::kModule) continue;
      const auto& name = result->tree.names[symbol.name.value];
      // All admitted module/global identifiers are ASCII; non-ASCII locals
      // cannot shadow them. Generated wrappers introduce no named class scope.
      if (std::any_of(name.begin(), name.end(), [](char16_t c) { return c > u'\x7f'; })) continue;
      lexical_names.emplace_back(name.begin(), name.end());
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
      if (!pending_classes.empty()) RetainClassCaptureFlow(*result->flow);
      const auto class_parent = pending_classes.empty() ? std::nullopt : std::optional<CaptureTree>{{
          result->tree, *result->flow, {}, {}, result->tree.method == entry_method.offset}};
      if(next_class_owner>UINT32_MAX)return fail(Error::kResourceLimit);
      auto finished=FinishCreatorClasses(*class_input,creator_classes,&class_scope,
          {static_cast<std::uint32_t>(next_class_owner)},class_parent ? &*class_parent : nullptr,
          RecoveryMode::kAllowPartial);
      if(const auto* failure=std::get_if<CreatorClassFailure>(&finished))
        return class_failure(failure->cause,failure->operation);
    }
    if (!pending_classes.empty()) {
      // The provisional parent check cannot certify bodies. Recheck actual
      // final constants/constructor kinds before family assembly or printing.
      result->flow.reset();
      auto checked = VerifyTreeSemantics(graph, *control, *evaluation, result->tree, view);
      if (!std::holds_alternative<TreeSemantics>(checked)) return fail(Error::kValue);
      result->flow=std::move(std::get<TreeSemantics>(checked).flow);
    }
    // The emitted ESM shares this complete import/local enclosure with its
    // classes and nested functions. Check free names against it as well;
    // missing realm/intrinsic bindings still fail their existing checks.
    const auto globals = VerifyTreeGlobals(result->tree, &class_scope);
    if (!std::holds_alternative<TreeGlobals>(globals)) return fail(Error::kValue);
    std::vector<PrefixCaptureBinding> prefix_bindings;
    if (record_gap && evaluation->cells) {
      AppendPrefixCaptureBindings(capture_notice,prefix_bindings,*function,*record_gap,
          *result,evaluation->cells->cells);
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
        const bool methods = std::ranges::any_of(record_gap->private_field_uses,
            [](const auto& use) { return use.method_load.has_value(); });
        gap_notice += ". Bound " + std::to_string(record_gap->private_field_uses.size()) +
            (methods ? " private member references" : " private field references");
        const auto on_this = std::ranges::count(record_gap->private_field_uses,PrivateReceiver::kEntryThis,
            &BoundPrivateFieldUse::receiver);
        if (on_this) gap_notice += ", " + std::to_string(on_this) + " on the entry receiver";
      }
      const auto fields_begin = gap_notice.size();
      AppendPrivateFieldFragment(gap_notice,record_gap->private_field_declarations);
      const bool fields_published = gap_notice.size() != fields_begin;
      std::string key_inputs;
      if (fields_published && record_gap->private_installation) {
        auto key_scope = class_scope;
        key_scope.module_enclosure = enclosure;
        auto& elapsed = family ? family->members.front().function.Elapsed() : standalone_elapsed;
        AppendPrivateKeyInput(key_inputs,file,header,index,entry,identity,*function,key_scope,elapsed);
      }
      std::string bodies;
      if (!fields_published && !record_gap->private_methods.empty() && record_gap->verified_private_fields &&
          *record_gap->verified_private_fields)
        gap_notice += ". Field initializers omitted, private field names synthesized";
      AppendPrivateMethodSignatures(gap_notice,record_gap->private_methods);
      if ((record_gap->class_signature || !record_gap->private_methods.empty()) &&
          classes && functions && function->cleanup)
        AppendPrivateClassSignatures(gap_notice,bodies,*record_gap,function->cleanup->Proof(),
            file,header,index,lookup,roles,*classes,*functions,entry_method.offset,identity,class_scope,
            fields_published,prefix_bindings);
      gap_notice += " */\n";
      gap_notice += key_inputs;
      gap_notice += bodies;
    }
    std::vector<PrefixCaptureBinding>().swap(prefix_bindings);
    entry_analysis.reset();
    if (prepared_family) {
      // Final construction/default/class correspondence already owns the
      // original facts. Do not replay verification or retain a second copy.
      if(!result->flow)return fail(Error::kValue);
      auto* flow=&*result->flow;
      FamilyMember entry_tree{std::move(result->tree), std::move(*flow), {}, {}, {}, record.offset};
      // Keep module slots outside a reentrant initializer. No native let
      // declaration may move into the callable or execute before its store.
      if (callable_entry(entry_tree.tree)) project_stores();
      auto assembled = BuildRecordFamilyTrees(file, header, index, std::move(*family), std::move(entry_tree),
          prepared_family->classes, projected_stores ? &*projected_stores : &context, owner, &lookup, &class_scope);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&assembled))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      module_family.emplace(std::get<ConstructedFamily>(std::move(assembled)));
    }
    } else {
      // Same module scope as the record route: descendant classes read the
      // module enclosure while the family is built.
      class_scope.module_enclosure = enclosure;
      class_scope.module_local_names = std::span<const std::u16string>(names).subspan(external);
      class_scope.module_local_evidence = local_names.evidence;
      if (family->sendable_slots && family->sendable_slots->readers &&
          std::ranges::any_of(family->sendable_slots->readers->slots, [](const auto& read) { return read.observed; })) {
        const auto& module_slots = *family->sendable_slots;
        const auto& member = family->members.front();
        if (module_slots.record != record.offset || module_slots.identity != identity ||
            module_slots.readers->slots.size() != module_slots.count) return fail(Error::kInitializer);
        const auto& graph = member.function.Graph();
        const auto count = module_slots.count;
        const auto base = class_scope.module_local_names.size();
        if (names.size() > UINT32_MAX - count) return fail(Error::kResourceLimit);
        std::vector<std::u16string_view> used;
        const auto bind = [&](auto store, abc::MethodPosition position, SendableModuleBinding::Kind kind) {
          if (store.slot.value >= count || position.value >= index.methods.size() ||
              index.methods[position.value].owner_offset != record.offset) return false;
          const auto runtime = RuntimeName(index.methods[position.value]);
          if (!runtime) return false;
          std::u16string name(runtime->begin(), runtime->end());
          if (!IsSourceIdentifier(name)) return false;
          const auto found = std::lower_bound(order.begin(), order.end(), name,
              [&](auto i, const auto& key) { return names[i] < key; });
          // An exported binding may use distinct storage and have other writes.
          // Leave this slot unbound. Only an independently proved initializer
          // receiver can still publish its own load as `this`.
          if (found != order.end() && names[*found] == name) {
            return kind == SendableModuleBinding::Kind::kClass;
          }
          if (class_slots.empty()) {
            class_slots.resize(count);
            class_local_names.reserve(base + count);
            class_local_evidence.reserve(base + count);
            for (const auto& local : class_scope.module_local_names) {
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
          if (binding.target) return false;
          binding = {store.creation, store.store, ModuleSymbol{owner, {static_cast<std::uint32_t>(slot)}}, spelling, kind};
          used.push_back(spelling);
          return true;
        };
        if (module_slots.class_storage) {
          if (!member.class_projection || !member.class_projection->sendable_allocation) return fail(Error::kInitializer);
          // Prefer the published slot for a class also stored before its static
          // call. Family construction must prove the deferred reader is precisely
          // that call's receiver before accepting two observed slots.
          const auto& stores = member.class_projection->sendable_stores;
          std::vector<analysis::OpId> published;
          for (const auto& store : stores) {
            if (store.slot.value >= count) return fail(Error::kInitializer);
            if (!store.initializer_call && module_slots.readers->slots[store.slot.value].observed)
              published.push_back(store.creation);
          }
          std::sort(published.begin(), published.end());
          for (const auto& store : stores) {
            const auto& readers = module_slots.readers->slots[store.slot.value];
            if (!readers.observed || (store.initializer_call && readers.sole_reader &&
                std::binary_search(published.begin(), published.end(), store.creation))) continue;
            const auto& creation = std::get<analysis::ValueClassCreation>(graph.ops[store.creation.value].operation);
            const auto resolved = abc::ResolvePoolReference(file, header, index, member.function.Method(),
                creation.constructor, abc::PoolEntityKind::kMethod);
            const auto* reference = std::get_if<abc::PoolReference>(&resolved);
            const auto position = reference ? lookup.Find(reference->offset) : std::nullopt;
            if (!position || !bind(store, *position, SendableModuleBinding::Kind::kClass)) return fail(Error::kInitializer);
          }
        }
        if (!module_slots.class_storage || module_slots.readers->functions) {
          const auto& storage = module_slots.readers->functions;
          if (!storage || !storage->Matches(graph)) return fail(Error::kInitializer);
          for (const auto& store : storage->stores)
            if (!bind(store, store.method, SendableModuleBinding::Kind::kFunction)) return fail(Error::kInitializer);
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
        lexical_names.reserve(class_slots.size());
        lexical_views.reserve(class_slots.size());
        for (const auto& slot : class_slots) if (slot.target) {
          lexical_names.emplace_back(slot.name.begin(), slot.name.end());
        }
        for (const auto& name : lexical_names) lexical_views.push_back(name);
        std::sort(lexical_views.begin(), lexical_views.end());
        class_scope.record_bindings = lexical_views;
      }
      // Phased families bind descendants before constructing the entry.
      // FamilyTrees checks any dependent write against the final self binding.
      if (can_project() && family->members.size() > 1)
        projected_stores.emplace(RecordStoreProjection::Bind(context, slots->slot_count()));
      auto built = BuildFileFamilyTrees(file, header, index, std::move(*family), *entry_context,
          projected_stores ? &*projected_stores : &context, owner, &lookup, RecoveryMode::kAllowPartial, nullptr, &class_scope);
      if (const auto* error = std::get_if<FamilyTreeFailure>(&built))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      module_family.emplace(std::get<ConstructedFamily>(std::move(built)));
      // Same inventory obligation as the record route: every local slot is an
      // entry-owned binding with its metadata spelling, declared exactly once.
      {
        const auto& root = module_family->members[module_family->root.value].tree;
        if (!callable_entry(root)) projected_stores.reset();
        if (projected_stores) needs_arkts = true;
        const auto locals = names.size() - external;
        enum class Declaration : std::uint8_t { kAbsent, kClass, kBinding, kDeclared };
        std::vector<Declaration> declarations(class_scope.module_local_names.size());
        std::vector<std::optional<std::size_t>> symbol_slots(root.symbols.size());
        for (const auto& binding : class_slots) {
          if (!binding.target || binding.kind != SendableModuleBinding::Kind::kClass) continue;
          const auto slot = binding.target->symbol.value;
          if (binding.target->owner != owner || slot < names.size() || slot - external >= declarations.size())
            return fail_with(Error::kModule, RecordModuleProofError::kSymbolRange);
          declarations[slot - external] = Declaration::kClass;
        }
        for (const auto& alias : root.modules) {
          const auto slot = alias.target.symbol.value;
          if (alias.target.owner != owner || slot >= external + declarations.size() ||
              alias.symbol.value >= root.symbols.size())
            return fail_with(Error::kModule, RecordModuleProofError::kSymbolRange);
          if (slot < external) continue;
          const auto& symbol = root.symbols[alias.symbol.value];
          const auto local = slot - external;
          const bool class_read = declarations[local] == Declaration::kClass;
          if (alias.local == class_read ||
              (!class_read && alias.access != ModuleAccess::kMutable) ||
              symbol.kind != (class_read ? BindingKind::kModule : BindingKind::kLocal) ||
              symbol.evidence != class_scope.module_local_evidence[local] ||
              (!class_read && declarations[local] != Declaration::kAbsent) ||
              symbol_slots[alias.symbol.value] ||
              symbol.name.value >= root.names.size() || root.names[symbol.name.value] != class_scope.module_local_names[local])
            return fail_with(Error::kModule, RecordModuleProofError::kSymbolBinding);
          // BindSendableModuleDeclarations already verified the exact class
          // creation, name and top-level declaration owning this alias.
          declarations[local] = class_read ? Declaration::kDeclared : Declaration::kBinding;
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
        for (std::size_t slot = 0; slot < declarations.size(); ++slot) {
          if (declarations[slot] == Declaration::kBinding) return fail(Error::kInitializer);
          if (slot < locals && declarations[slot] == Declaration::kAbsent) retain_uninitialized(slot);
        }
      }
      {
        // Record lexical names for the same destination checks as the record route.
        const auto& root = module_family->members[module_family->root.value].tree;
        lexical_views.clear();
        lexical_names.reserve(lexical_names.size() + root.symbols.size());
        lexical_views.reserve(lexical_names.size() + root.symbols.size());
        for (const auto& symbol : root.symbols) {
          if (symbol.kind == BindingKind::kModule) continue;
          const auto& name = root.names[symbol.name.value];
          if (std::any_of(name.begin(), name.end(), [](char16_t c) { return c > u'\x7f'; })) continue;
          lexical_names.emplace_back(name.begin(), name.end());
        }
        for (const auto& name : lexical_names) lexical_views.push_back(name);
        std::sort(lexical_views.begin(), lexical_views.end());
        class_scope.record_bindings = lexical_views;
      }
      const auto globals = VerifyTreeGlobals(module_family->members[module_family->root.value].tree, &class_scope);
      if (!std::holds_alternative<TreeGlobals>(globals)) return fail(Error::kValue);
    }
    std::optional<ModuleDefaultExport> default_export;
    // Metadata owns alias selection; the syntax check never dispatches on a
    // printed name. Keep live/read/shared bindings and incomplete trees intact.
    const auto* default_alias = slots->Find(u"default");
    if (default_alias && !projected_stores) {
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
          auto checked = CheckModuleDefaultExport(root, module_family ? &*module_family : nullptr, candidate);
          if (const auto* error = std::get_if<TreePrintFailure>(&checked)) {
            if (*error == TreePrintError::kWorkLimit)
              return RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{*error})};
            return fail_with(Error::kResourceLimit, *error);
          }
          const auto& check = std::get<DefaultExportCheck>(checked);
          if (check.eligible) default_export = candidate;
          break;
        }
      }
    }
    // Walk owned syntax once, before printing. Class gaps are diagnostics, not
    // functions to recover or print. Every queue/output growth is admitted
    // before allocation; nested families keep their original occurrence order.
    PrintedSource source;
    std::vector<OmittedClassMember> omitted_members;
    std::vector<std::shared_ptr<const FailureCauseChain>> omission_causes;
    std::vector<RecordPositionOwner> print_owners;
    const auto queue_tree = [&](const FunctionTree& tree, const OriginalFlow* original) {
      print_owners.push_back({&tree, original});
    };
    const auto queue_family = [&](const ConstructedFamily& family) {
      for (const auto& member : family.members) queue_tree(member.tree, member.flow.original.get());
    };
    if (module_family) queue_family(*module_family);
    else queue_tree(result->tree, result->flow ? result->flow->original.get() : nullptr);
    for (std::size_t cursor = 0; cursor < print_owners.size(); ++cursor) {
      const auto& tree = *print_owners[cursor].tree;
      if (tree.conditional_binding_join) {
        const auto& selection = tree.close_frame_selection;
        const auto& binding = selection && selection->ordinary_fallback ?
            selection->ordinary_fallback : tree.conditional_binding_join;
        source.conditional_bindings.push_back({binding, tree.close_frame_entry_access});
      }
      for (const auto& issue : tree.recovery_issues) {
        if (issue.frame_slot_range) source.capture_slot_gaps.push_back(*issue.frame_slot_range);
      }
      needs_arkts |= tree.sendable.has_value();
      if (!needs_arkts) {
        // The verified property already owns Ark's after-value coercion.
        // Select the module destination before siblings choose spellings
        // such as the dialect-specific named TDZ expression.
        needs_arkts = std::ranges::any_of(tree.properties, [](const DataProperty& property) {
          return property.key_coercion == PropertyKeyCoercion::kAfterValue;
        });
      }
      const auto* original = print_owners[cursor].original;
      needs_arkts |= original && (original->requires_ark_super_keys || original->requires_ark_generator ||
          original->requires_ark_rest_keys);
      if (!needs_arkts && original && original->iterations) {
        // Control verification matched each lowering to its exact tree loop.
        // Set the module destination before other members choose spellings.
        needs_arkts = std::ranges::any_of(original->iterations->view.loops, [](const auto& loop) {
          return loop.lowering == ForOfLowering::kArkInlineClose;
        });
      }
      if (uninitialized_count) for (const auto& alias : tree.modules) {
        if (alias.target.owner != owner || !is_uninitialized(alias.target.symbol.value)) continue;
        if (!projected_stores || !projected_stores->AmbientStore(alias.target.symbol.value - external) ||
            alias.local) return fail(Error::kInitializer);
      }
      for (const auto& expression : tree.expressions) {
        const auto* cls = std::get_if<ClassExpr>(&expression.expression);
        if (!cls || !cls->definition) continue;
        const auto& definition = *cls->definition;
        // Select the private-name ABI before sibling generators and TDZ
        // expressions commit to a destination-specific spelling.
        needs_arkts |= bool(definition.sendable) || definition.installed_methods.has_value();
        const auto append = [&](const ClassMemberOmission& gap) {
          OmittedClassMember item{definition.creation.target, gap.root, gap.method,
              std::visit([](const auto& proof) -> decltype(OmittedClassMember::cause) {
                if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedControlFailure>) {
                  if (proof.input_gap) return proof.input_gap->cause.kind;
                  return std::get<ExceptionControlRegionFailure>(proof.cause).kind;
                }
                else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, PhasedFlowFailure>)
                  return std::get<analysis::EnvironmentFlowFailure>(proof.cause).kind;
                else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, CallPlanFailure>)
                  return std::get<CallReferenceError>(proof.cause);
                else if constexpr (std::is_same_v<std::decay_t<decltype(proof)>, CompletionError>)
                  return proof;
                else return proof.kind;
              }, gap.failure),
              gap.Pc(), gap.working_pc, gap.parent, gap.creation_pc, {}, {}};
          if (const auto* proof = std::get_if<analysis::SemanticProofFailure>(&gap.failure))
            item.internal_value = proof->internal_value;
          if (const auto* proof = std::get_if<analysis::ExceptionInputFailure>(&gap.failure)) {
            item.node = proof->node; item.value = proof->value;
            item.internal_value = proof->internal_value;
          }
          const auto append_causes = [&](const auto& reason) {
            auto causes = std::make_shared<FailureCauseChain>();
            CollectFailureCauses(reason, *causes);
            if(omission_causes.size()>=UINT32_MAX)throw fail(Error::kResourceLimit);
            item.additional_causes=OmissionCauseId{static_cast<std::uint32_t>(omission_causes.size())};
            receiver.ObserveIterator(*causes, item.method);
            omission_causes.push_back(std::move(causes));
          };
          if (const auto* proof = std::get_if<PhasedFlowFailure>(&gap.failure)) {
            item.node = proof->renewal->frame_join->phase;
            item.frame_slot_range = proof->frame_slot_range;
            item.frame_close_arrivals = proof->frame_close_arrivals;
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
            if (proof->rest_store_gap) {
              append_causes(ArrayPatternSurfaceError::kRestStorePropagatesWithoutClose);
            } else if (proof->completion_ports_failure) {
              item.protocol_location=proof->completion_ports_failure->location;
              append_causes(*proof->completion_ports_failure);
            }
          }
          const auto append_later = [&](auto collect) {
            auto causes = std::make_shared<FailureCauseChain>();
            collect(*causes);
            if (omission_causes.size() >= UINT32_MAX) throw fail(Error::kResourceLimit);
            item.later_causes = OmissionCauseId{static_cast<std::uint32_t>(omission_causes.size())};
            omission_causes.push_back(std::move(causes));
          };
          if (const auto* call = std::get_if<CallPlanFailure>(&gap.failure)) {
            item.call_reference = call->reference;
          } else if(gap.later_body) {
            // The published gap stays stable. A failed refinement is separate
            // diagnostic evidence, not a replacement for verified partial text.
            const auto later=FamilyRouteFailure(*gap.later_body);
            receiver.ObserveIterator(later.causes, later.method);
            // A partially recovered member can expose the same lexical
            // placement refusal as a top-level family. Keep its own PC.
            if (const auto store = GuardedStoreRetry(later.method, later.tree))
              receiver.guarded_stores.push_back(*store);
            append_later([&](auto& causes) { causes.Extend(later.causes); });
            item.later_location=TreeLocation{.method=later.method,.pc=later.pc,.working_pc=later.working_pc};
            item.later_reference=later.call_reference;
          } else if (const auto* frame = std::get_if<PhasedFlowFailure>(&gap.failure);
                     position_output == RecordPositionOutput::kInclude && frame) {
            if (frame->later_control_refusal) {
              append_later([&](auto& causes) {
                AppendFailureCause(causes, PhasedMethodError::kControl);
                AppendFailureCause(causes, *frame->later_control_refusal);
              });
              item.later_location = TreeLocation{.method = frame->method};
            } else if (const auto& later = frame->frame_binding_refusal) {
              append_later([&](auto& causes) { CollectFailureCauses(later->cause, causes); });
              item.later_location = TreeLocation{.method = frame->method, .pc = later->pc,
                  .working_pc = later->cause.offset};
            }
          }
          if (std::holds_alternative<CompletionError>(item.cause) &&
              std::get<CompletionError>(item.cause) == CompletionError::kRetainedContinuation)
            receiver.iterator_methods.push_back(item.method.value);
          // Missing bodies can invalidate the enclosing class cache before
          // the printer publishes omissions. Retain their typed evidence.
          if (receiver.Retry(item.call_reference) || receiver.Retry(item.later_reference)) {
            receiver.omitted_reference = true;
            const auto target = item.later_reference && item.later_location && item.later_location->method
                ? *item.later_location->method : item.method;
            receiver.receiver_methods.push_back(target.value);
            // A retained callee can still conflict with a native iterator
            // or a collapsed selection. After the receiver-only trial,
            // request the physical schedule for this member alone.
            if (project_receiver && std::ranges::binary_search(project_receiver->receiver_methods, target.value))
              receiver.iterator_methods.push_back(target.value);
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
      return a.tree->owner < b.tree->owner;
    });
    if (projected_stores &&
        !RecordStoreProjection::Publish(*enclosure, slots->slot_count(), print_owners, names))
      return fail(Error::kInitializer);
    const auto original_destination = class_scope.family_destination;
    if (conditional_export && (projected_stores || !omitted_members.empty())) {
      // A conditional export requires every member body. Keep this refusal
      // until the recorded receiver sites have passed a complete replay.
      receiver.blocked_conditional_export = !projected_stores && receiver.omitted_reference;
      return fail(Error::kInitializer);
    }
    std::optional<RecordCloseFrames> close_frames;
    if (!source.conditional_bindings.empty() && omitted_members.empty() && mode == RecordSourceMode::kVerified &&
        IsModuleFamilyDestination(class_scope.family_destination)) {
      try {
        close_frames = RecordCloseFrames::Prove(print_owners, class_scope);
      } catch (TreeStructureError error) {
        if (error != TreeStructureError::kResourceLimit && error != TreeStructureError::kWorkLimit) throw;
      }
      if (close_frames) {
        class_scope.close_frames = &*close_frames;
        if (close_frames->RequiresArkTs()) class_scope.family_destination = FamilySourceDestination::kArkTsModule;
      }
    }
    TreePrintTrace print_trace;
    print_trace.failure.site=TreePrintSite::kPublication;
    const auto& printed_root=module_family?module_family->members[module_family->root.value].tree:result->tree;
    print_trace.failure.location.method=printed_root.method;print_trace.failure.owner=printed_root.owner;
    if (module_family) {
      auto destination = VerifyFamilyDestination(*module_family, &class_scope, ModuleRole::kInitializer);
      if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
        return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
      module_family->ReleaseWorkingFlows();
      for (auto& member : module_family->members) member.sources.reset();
    }
    struct PrintPass {
      std::size_t bytes;
      bool incomplete, approximate, arkts;
      HostOperationSet host_operations;
      std::optional<std::string> module_entry_binding;
    };
    RecordPositions provenance;
    const auto write = [&](std::ostringstream& output) -> PrintPass {
      const MethodPerformanceScope performance(MethodPhase::kPrint, true);
      ConcurrentPrint output_syntax;
      auto prelude = enclosure->WriteImports(file, header, output);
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
      if (record_gap) output << capture_notice << gap_notice;
      if (entry_frame.allocation) {
        output << "/* APPROXIMATE: repeated entry frame allocation at PC " << entry_frame.allocation->value
               << " is modeled with a single allocation. Assumes allocation succeeds and closures "
                  "cannot distinguish iterations through mutation or parent environment access. */\n";
      }
      if (conditional_export) {
        output << "/* APPROXIMATE: Until the first conditional assignment, including when it never runs, "
                  "an external reader may see undefined instead of an uninitialized export (TDZ). */\nlet ";
        WriteIdentifier(names[external], [&](std::string_view text) { output << text; });
        output << ";\n";
      }
      if (!output) throw fail(Error::kWrite);
      const auto* stores = enclosure->Stores();
      if (stores && !stores->hole.empty()) {
        output << "const " << stores->hole << " = {};\n";
        for (std::size_t i = 0; i < stores->exports.size(); ++i) {
          if (stores->exports[i].empty()) continue;
          const auto& name = names[external + i];
          output << "let " << std::string(name.begin(), name.end()) << " = " << stores->hole << ";\n";
        }
      }
      const auto body_start = output.view().size();
      // Lazy module declarations also require the ArkTS frontend. Choose its
      // module-name grammar before emitting exports, not only the file suffix.
      bool incomplete = false;
      bool approximate = conditional_export || entry_frame.allocation.has_value();
      bool arkts = needs_arkts;
      bool javascript_only = false;
      HostOperationSet host_operations;
      std::optional<std::string> module_entry_binding;
      const auto collect_positions = [&](std::span<const PrintedFunction> fragments) {
        if (class_scope.close_frames && !incomplete) {
          try {
            incomplete = !class_scope.close_frames->AllEmitted(fragments);
          } catch (TreeStructureError error) {
            if (error != TreeStructureError::kResourceLimit && error != TreeStructureError::kWorkLimit) throw;
            incomplete = true;
          }

        }
        if (position_output == RecordPositionOutput::kOmit) return;
        provenance = BuildRecordPositions(print_owners, fragments, printed_root.owner,
            output.view(), body_start);
      };
      auto printed = [&]() -> std::variant<std::size_t, TreePrintFailure> {
        if (!module_family) {
          auto emitted = PrintModuleTree(result->tree, output, &class_scope, default_export,result->flow?result->flow->original.get():nullptr);
          if (const auto* error = std::get_if<TreePrintFailure>(&emitted)) return *error;
          const auto& positions = std::get<PrintedFunction>(emitted);
          incomplete = record_gap || positions.incomplete;
          approximate |= positions.approximate;
          arkts |= positions.arkts;
          javascript_only |= positions.javascript_only;
          host_operations = positions.host_operations;
          module_entry_binding = positions.module_entry_binding;
          collect_positions(std::span(&positions, 1));
          return positions.bytes;
        }
        auto emitted = PrintModuleFamilyDraft(*module_family, output, &class_scope, default_export);
        if (const auto* error = std::get_if<TreePrintFailure>(&emitted)) return *error;
        const auto& positions = std::get<PrintedFamilyDraft>(emitted);
        host_operations = positions.host_operations;
        module_entry_binding = positions.members[module_family->root.value].module_entry_binding;
        incomplete = record_gap || positions.members[module_family->root.value].incomplete;
        for (const auto& member : positions.members) {
          approximate |= member.approximate;
          arkts |= member.arkts;
          javascript_only |= member.javascript_only;
        }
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
      if (output.view().size() - body_start != *body) throw fail(Error::kValue);
      const auto append = [&](std::string_view text) { output << text; };
      // The pinned Ark frontend retains an exported ambient binding in the
      // module table without emitting a store. The VM slot remains Hole.
      for (std::size_t slot = 0; slot < slots->slot_count(); ++slot) {
        if (record_gap || (!projected_stores && !is_uninitialized(external + slot))) continue;
        if (stores && !stores->exports[slot].empty()) {
          output << "declare var " << stores->exports[slot] << ": unknown;\n";
          continue;
        }
        append(stores ? "declare var " : "declare let ");
        for (const auto unit : names[external + slot]) {
          const char byte = static_cast<char>(unit);
          append({&byte, 1});
        }
        append(": unknown;\n");
      }
      const bool require_identifier_exports = output_syntax.Method().has_value() || arkts;
      for (const auto& alias : aliases) {
        if ((default_export && &alias == default_alias) ||
            (record_gap && is_uninitialized(external+alias.slot.value))) continue;
        append("export { ");
        if (stores && !stores->exports[alias.slot.value].empty()) append(stores->exports[alias.slot.value]);
        else for (const auto unit : names[external + alias.slot.value]) output.put(static_cast<char>(unit));
        append(" as ");
        // IdentifierName preserves the public name and is accepted by the
        // dynamic Ark parser, including keywords such as default.
        if (ClassifyMemberKey(alias.exported) == MemberKeySyntax::kIdentifier || HanIdentifier(alias.exported)) {
          WriteIdentifier(alias.exported, append);
        } else {
          if (require_identifier_exports) {
            if(arkts)throw arkts_binding_failure();
            ConcurrentFailure failure;failure.kind=ConcurrentError::kModuleSyntax;
            failure.method=*output_syntax.Method();failure.record=record.offset;
            TreePrintFailure error{TreePrintError::kUnsupportedContext};error.concurrent=failure;
            throw RouteRefusal{FamilyRouteFailure(FamilyEmitFailure{error})};
          }
          const auto literal = WriteStringLiteral(alias.exported, output);
          if (!std::holds_alternative<std::size_t>(literal)) throw fail(Error::kWrite);
        }
        append(" };\n");
      }
      if (class_scope.iterator_bindings == &kProjectedIterator) {
        const auto shadows = [&](auto name) { return std::ranges::find(names, name) != names.end(); };
        if (host_operations.Contains(HostOperation::kAcquireIterator)) {
          if (shadows(u"Symbol") || shadows(u"Reflect")) throw fail(Error::kValue);
          append(kAcquireDeclaration);
          host_operations.Remove(HostOperation::kAcquireIterator);
          approximate = true;
        }
        if (host_operations.Contains(HostOperation::kCheckObject)) {
          if (shadows(u"TypeError")) throw fail(Error::kValue);
          append(kCheckDeclaration);
          host_operations.Remove(HostOperation::kCheckObject);
          approximate = true;
        }
      }
      if (reflect && host_operations.Contains(HostOperation::kCallReceiver)) {
        if (std::ranges::find(names, u"Reflect") != names.end()) throw fail(Error::kValue);
        append(kReceiverDeclaration);
        host_operations.Remove(HostOperation::kCallReceiver);
        approximate = true;
      }
      if(!output)throw fail(Error::kWrite);
      return PrintPass{output.view().size(),incomplete,approximate,arkts,host_operations,std::move(module_entry_binding)};
    };
    std::ostringstream output;
    auto printed = write(output);
    if (class_scope.close_frames && printed.incomplete) {
      // Elision can invalidate the closed-frame premise. Reprint only when
      // the semantic destination changes, discarding the old offsets too.
      class_scope.close_frames = nullptr;
      class_scope.family_destination = original_destination;
      provenance = {};
      output = std::ostringstream{};
      printed = write(output);
    }
    if (class_scope.close_frames) source.conditional_bindings.clear();
    if (file.CheckUnchanged()) return fail(Error::kFileChanged);
    // The selected contract owns the entire recovered family, including partial
    // output. Do not relabel language-mode code with PrintedSource's legacy
    // default when transferring it across the common record boundary.
    source.contract = identity.contract;
    source.host_operations = RecordHostRequirements(printed.host_operations, class_scope);
    source.module_entry_binding = std::move(printed.module_entry_binding);
    source.text = SourceText(std::move(output).str());
    source.spans = std::move(provenance.entry);
    source.method_spans = std::move(provenance.methods);
    source.incomplete = printed.incomplete || source.module_entry_binding.has_value() ||
        mode == RecordSourceMode::kBindingDraft;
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
static RecordSourceResult BuildRecordTreeAttempt(const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, const abc::MethodLookup& lookup,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, bool metadata_names, bool& proposed_names, const HostOperationBindings* host, RecordSourceMode mode,
    RecordPositionOutput position_output, PrivateEntryAttempt* private_entry, RecordEntryRoute& route) {
  ReceiverProjection candidate;
  auto native = BuildRecordTreePlan(file, header, index, record, context, entry, identity, lookup,
      roles, functions, classes, metadata_names, proposed_names, host, mode, position_output,
      private_entry, nullptr, candidate, route);
  if (!candidate.eligible) return native;
  // A saved-reference destination changes call planning, captures, statement
  // ordering and source positions throughout the family. Retry with the
  // same immutable record inputs only if native publication lacked that proof.
  ReceiverProjection schedule;
  const auto needs_receiver = [&](const auto& failure) {
    // Rebuild only the member whose saved receiver layout failed flow
    // verification. The physical replay also retains statement destinations
    // for its selections. All original tree and flow checks still apply.
    if (RetryReceiverFlow(failure.causes, failure.method, schedule.receiver_methods))
      candidate.iterator_methods.push_back(failure.method->value);
    // A static initializer can fail in a nested family. Its physical
    // protocol belongs to the failing child, not the enclosing class.
    const auto& self = failure.class_self_initialization;
    if (self && self->failure && self->failure->input_failure) {
      const auto& input = *self->failure->input_failure;
      candidate.ObserveIterator(input.causes, input.location.method);
    } else {
      candidate.ObserveIterator(failure.causes, failure.method);
    }
    if (const auto store = GuardedStoreRetry(failure.method, failure.tree)) {
      candidate.guarded_stores.push_back(*store);
      return true;
    }
    if (failure.method && failure.evaluation) {
      const auto* array = std::get_if<ArrayInitializationError>(&failure.evaluation->plan_cause);
      if ((array && *array == ArrayInitializationError::kOrder) ||
          RetryArraySelection(*failure.evaluation) ||
          (failure.evaluation->obligation == EvaluationObligation::kProjection &&
           failure.evaluation->input_check != EvaluationInputCheck::kLiteralStagedStorage))
        candidate.iterator_methods.push_back(failure.method->value);
    }
    if (candidate.Retry(failure.call_reference)) {
      if (failure.method) candidate.receiver_methods.push_back(failure.method->value);
      return true;
    }
    if (!candidate.iterator_methods.empty()) return true;
    if (candidate.blocked_conditional_export) return true;
    const auto& print = failure.printing;
    if (candidate.omitted_reference && print && print->obligation == TreeObligation::kBindings)
      return true;
    // A guarded member reached the ordinary call printer. Its optional
    // projection did not own the call, so the retained callee needs its
    // original receiver even when no import requires approximation.
    if (print && print->kind == TreePrintError::kUnsupportedContext &&
        (print->site == TreePrintSite::kGuardedMemberCall ||
         (print->site == TreePrintSite::kTokenOutput && print->owner && print->location.method))) {
      if (print->location.method) {
        candidate.receiver_methods.push_back(print->location.method->value);
        // Preserve native iteration on the first receiver-only attempt.
        if (print->site == TreePrintSite::kTokenOutput &&
            std::ranges::binary_search(schedule.receiver_methods, print->location.method->value))
          candidate.iterator_methods.push_back(print->location.method->value);
      }
      return true;
    }
    return candidate.approximate_import && print && print->kind == TreePrintError::kUnsupportedContext &&
        (print->site == TreePrintSite::kTokenOutput || print->obligation == TreeObligation::kBindings);
  };
  if (const auto* source = std::get_if<PrintedSource>(&native)) {
    if (source->omitted_members.empty() || (!candidate.omitted_reference && candidate.iterator_methods.empty() && candidate.guarded_stores.empty())) return native;
  } else if (const auto* failure = std::get_if<RecordProgramFailure>(&native)) {
    if (!needs_receiver(*failure)) return native;
  } else if (const auto* refusal = std::get_if<RouteRefusal>(&native)) {
    if (!needs_receiver(refusal->failure)) return native;
  } else return native;
  // Evidence collected during a trial must never mutate the spans borrowed
  // by its family. A subsequent refusal may identify a different child.
  // Each additional trial strictly grows the finite set of method requests.
  const auto merge = [](auto& methods, const auto& pending) {
    const auto size = methods.size();
    methods.insert(methods.end(), pending.begin(), pending.end());
    std::ranges::sort(methods);
    methods.erase(std::unique(methods.begin(), methods.end()), methods.end());
    return size != methods.size();
  };
  const auto replay = [&](const ReceiverProjection& request) {
    candidate = {};
    bool unused = false;
    PrivateEntryAttempt retry;
    return BuildRecordTreePlan(file, header, index, record, context, entry, identity, lookup,
        roles, functions, classes, metadata_names, unused, host, mode, position_output,
        private_entry && private_entry->selected ? &retry : nullptr, &request, candidate, route);
  };
  const auto retry_independent = [&](std::optional<abc::EntityOffset> refused) {
    return RetryIndependentReceivers(std::move(native), refused, schedule.iterator_methods,
        [&](const auto& methods) {
          ReceiverProjection isolated;
          isolated.receiver_methods = methods;
          return replay(isolated);
        });
  };
  bool initial = true;
  for (;;) {
    const bool iterators = merge(schedule.iterator_methods, candidate.iterator_methods);
    const bool receivers = merge(schedule.receiver_methods, candidate.receiver_methods);
    const bool explicit_calls = merge(schedule.receiver_methods, candidate.iterator_methods);
    const bool slots = merge(schedule.guarded_stores, candidate.guarded_stores);
    if (!initial && !iterators && !receivers && !explicit_calls && !slots) return native;
    initial = false;
    auto projected = replay(schedule);
    if (const auto* source = std::get_if<PrintedSource>(&projected)) {
      if (!source->incomplete && source->omitted_members.empty()) return projected;
    } else if (const auto* failure = std::get_if<RecordProgramFailure>(&projected)) {
      if (failure->kind == RecordProgramError::kFileChanged ||
          failure->kind == RecordProgramError::kRead) return projected;
      if (!needs_receiver(*failure)) return retry_independent(failure->method);
    } else if (const auto* refusal = std::get_if<RouteRefusal>(&projected)) {
      if (!needs_receiver(refusal->failure)) return retry_independent(refusal->failure.method);
    } else return native;
  }
}

RecordSourceResult RetryIndependentReceivers(RecordSourceResult native,
    std::optional<abc::EntityOffset> refused, std::span<const std::uint32_t> iterators,
    const ReceiverReplay& replay) {
  if (!refused || !std::ranges::binary_search(iterators, refused->value)) return native;
  // An unrelated physical iterator replay can reject the entire family.
  // Try direct saved references once without changing any iterator layout.
  const auto* original = std::get_if<PrintedSource>(&native);
  if (!original || !original->incomplete || original->contract != SourceContract::kLanguageSourceV10 ||
      original->omitted_members.size() < 2) return native;
  std::vector<std::uint32_t> receivers;
  for (const auto& gap : original->omitted_members) {
    if (gap.call_reference && NeedsSavedReceiver(*gap.call_reference) &&
        !std::ranges::binary_search(iterators, gap.method.value))
      receivers.push_back(gap.method.value);
  }
  if (receivers.empty()) return native;
  std::ranges::sort(receivers);
  receivers.erase(std::unique(receivers.begin(), receivers.end()), receivers.end());
  auto projected = replay(receivers);
  if (const auto* source = std::get_if<PrintedSource>(&projected)) {
    if (RecoveredReceiverMembers(*original, *source, receivers)) return projected;
  } else if (const auto* failure = std::get_if<RecordProgramFailure>(&projected)) {
    if (failure->kind == RecordProgramError::kFileChanged ||
        failure->kind == RecordProgramError::kRead) return projected;
  }
  return native;
}

RecordSourceResult BuildRecordTree(const RecordContext& bound, abc::MethodPosition entry,
    RouteInputIdentity identity,
    const analysis::MethodRoleIndex& roles, const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes,
    const HostOperationBindings* host, RecordSourceMode mode, RecordPositionOutput position_output) {
  bool proposed = false;
  const auto& file = bound.file;
  const auto& header = bound.header;
  const auto& index = bound.index;
  const auto& record = bound.record;
  const auto& context = bound.context;
  const auto& lookup = bound.lookup;
  RecordEntryRoute route(bound);
  PrivateEntryAttempt private_entry;
  auto result = BuildRecordTreeAttempt(file, header, index, record, context, entry, identity,
      lookup, roles, functions, classes, true, proposed, host, mode, position_output,
      mode == RecordSourceMode::kVerified && classes ? &private_entry : nullptr, route);
  if (private_entry.selected && !std::holds_alternative<PrintedSource>(result)) {
    const auto* failed = std::get_if<RecordProgramFailure>(&result);
    if (failed && (failed->kind == RecordProgramError::kFileChanged || failed->kind == RecordProgramError::kRead))
      return result;
    std::vector<PrivateEntryInput>().swap(private_entry.input);
    // The entry graph covered the entire original method. An independently
    // verified prefix has a different boundary and cannot borrow its flow.
    // The failed attempt has already released its graph before this retry.
    proposed = false;
    result = BuildRecordTreeAttempt(file, header, index, record, context, entry, identity,
        lookup, roles, functions, classes, true, proposed, host, mode, position_output, nullptr, route);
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
      lookup, roles, functions, classes, false, unused, host, mode, position_output, nullptr, route);
}

}
