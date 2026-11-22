#include "commonjs_tree.h"

#include <algorithm>
#include <array>

#include "abcd/abc/call_type.h"
#include "abcd/source/counting_sink.h"
#include "family_print.h"
#include "family_route_failure.h"
#include "family_tree.h"
#include "method_timing.h"
#include "record_print_sink.h"
#include "record_host.h"

namespace abcd::source {
namespace {
// OpenHarmony-v7.0-Release EcmaVM::CJSExecution and ParseCommonjs agree on
// the ordered loader parameters. The recovered outer body still owns the
// actual Reflect.apply lookup, arguments, and call into its nested wrapper.
constexpr std::array<std::string_view, 5> kHostArguments{
    "exports", "require", "module", "__filename", "__dirname"};
constexpr auto kHostBindings = [] {
  std::array<std::string_view, kHostArguments.size() + 1> names{};
  std::copy(kHostArguments.begin(), kHostArguments.end(), names.begin());
  names.back() = "arguments";
  std::sort(names.begin(), names.end());
  return names;
}();
constexpr std::string_view kPrefix = "\"use strict\";\n(";
constexpr std::size_t kEnvelopeBytes = [] {
  std::size_t bytes = kPrefix.size() + std::string_view{")();\n"}.size();
  for (std::size_t i = 0; i < kHostArguments.size(); ++i)
    bytes += kHostArguments[i].size() + (i ? std::string_view{", "}.size() : 0);
  return bytes;
}();

bool ObservesLoaderFrame(const analysis::ValueProgram& graph) {
  // The direct emitted call has the same actual arguments and new.target as
  // the VM entry. Its receiver and function object may differ. Check live
  // explicit uses and implicit frame reads, independent of register layout.
  for (const auto& use : graph.uses) {
    MethodTiming::Checkpoint();
    if (use.life != analysis::ValueLife::kLive) continue;
    const auto* value = std::get_if<analysis::ValueId>(&use.operand);
    if (!value) continue;
    const auto* entry = std::get_if<analysis::EntryDefinition>(
        &graph.values[value->value].origin);
    if (entry && (std::holds_alternative<analysis::ReceiverEntry>(*entry) ||
                  std::holds_alternative<analysis::CallableEntry>(*entry)))
      return true;
  }
  return std::any_of(graph.ops.begin(), graph.ops.end(), [](const auto& op) {
    MethodTiming::Checkpoint();
    return op.life == analysis::ValueLife::kLive &&
           (std::holds_alternative<analysis::ValueFrameThis>(op.operation) ||
            std::holds_alternative<analysis::ValueThisProperty>(op.operation) ||
            std::holds_alternative<analysis::ValueFrameFunction>(op.operation));
  });
}
}  // namespace

RecordSourceResult BuildCommonJsTree(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const abc::RecordInfo& record,
    const RecordModuleContext& context, abc::MethodPosition entry,
    RouteInputIdentity identity, RecordProgramBudget budget,
    const abc::MethodLookup& lookup, const analysis::MethodRoleIndex& roles,
    const analysis::FunctionCreationSites* functions,
    const analysis::ClassMethodSites* classes, const HostOperationBindings* host) {
  using Error = RecordProgramError;
  const auto& method = index.methods[entry.value];
  const auto fail = [&](Error error) {
    RecordProgramFailure failure{error, {}};
    failure.method = method.offset;
    return failure;
  };
  const auto retain = [&](std::size_t bytes) {
    if (bytes > budget.bytes) throw fail(Error::kResourceLimit);
    budget.bytes -= bytes;
  };
  try {
    if (!functions) return fail(Error::kFunction);
    const auto call = abc::ReadCallType(file, header, index, method.annotations,
                                       {budget.bytes});
    if (const auto* error = std::get_if<abc::MetadataError>(&call)) {
      auto failure = fail(*error == abc::MetadataError::kResourceLimit
                              ? Error::kResourceLimit : Error::kRead);
      AppendFailureCause(failure.causes, *error);
      return failure;
    }
    const auto framed = abc::BuildFrameLayout(method.code->registers,
        method.code->arguments, abc::DecodeCallFlags(std::get<abc::CallType>(call).value));
    const auto* frame = std::get_if<abc::FrameLayout>(&framed);
    if (!frame || frame->parameters != kHostArguments.size()) return fail(Error::kFrame);
    const FunctionContext root(EntryTreeContext{
        identity, entry, method.offset, *frame, RecordEntryKind::kCommonJs});
    const ModuleOwnerId owner{record.offset.value};
    auto globals = RecordHostScope(host);
    globals.enclosing_bindings = kHostBindings;
    auto read = ReadFunctionFamily(file, header, index, lookup, roles, *functions,
        entry, identity, {budget.bytes}, &context, &root, owner,
        FamilyClassMode::kRetainDescendants, nullptr, {}, nullptr, classes, nullptr,
        ClassRootBinding::kBind, FamilySourceDestination::kUnspecified, SelectIteratorSurface(&globals));
    if (const auto* error = std::get_if<FamilyFileFailure>(&read))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    auto family = std::get<FileFamily>(std::move(read));
    retain(family.allocated_bytes);
    auto& function = family.members.front().function;
    {
      MethodTiming timing(method.offset, function.Elapsed());
      if (ObservesLoaderFrame(function.Graph())) return fail(Error::kFrame);
      timing.Finish();
    }
    auto built = BuildFileFamilyTrees(file, header, index, std::move(family),
        root, {budget.bytes}, &context, owner, &lookup,
        RecoveryMode::kCompleteOnly, nullptr, &globals);
    if (const auto* error = std::get_if<FamilyTreeFailure>(&built))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    const auto& tree = std::get<ConstructedFamily>(built);
    retain(tree.allocated_bytes);
    auto destination = VerifyFamilyDestination(tree, &globals, {budget.bytes});
    if (const auto* error = std::get_if<FamilyEnclosureFailure>(&destination))
      return RouteRefusal{FamilyRouteFailure(FamilyPrepareFailure{*error})};
    if (kEnvelopeBytes > budget.output.bytes) return fail(Error::kOutputLimit);
    struct PrintPass {
      bool incomplete;
      HostOperationSet host_operations;
      bool operator==(const PrintPass&) const = default;
    };
    const auto emit = [&](std::ostream& output, std::size_t scratch) {
      output << kPrefix;
      auto result = PrintFamilyDraft(tree, output,
          {budget.output.bytes - kEnvelopeBytes}, {scratch}, &globals);
      if (const auto* error = std::get_if<TreePrintFailure>(&result)) throw *error;
      auto& printed = std::get<PrintedFamilyDraft>(result);
      for (const auto& member : printed.members) {
        if (member.arkts) throw TreePrintFailure{TreePrintError::kUnsupportedContext};
      }
      output << ")(";
      for (std::size_t i = 0; i < kHostArguments.size(); ++i) {
        if (i) output << ", ";
        output << kHostArguments[i];
      }
      output << ");\n";
      if (!output) throw TreePrintFailure{TreePrintError::kWrite};
      return PrintPass{std::any_of(printed.members.begin(), printed.members.end(),
                         [](const auto& member) { return member.incomplete; }), printed.host_operations};
    };
    CountingSink count;
    std::ostream counting(&count);
    const auto measure = emit(counting, budget.bytes);
    PrintMemory memory(budget.bytes);
    RecordPrintSink sink(memory, count.Bytes());
    std::ostream output(&sink);
    const auto printed = emit(output, memory.Remaining());
    if (printed != measure) return fail(Error::kValue);
    if (file.CheckUnchanged()) return fail(Error::kFileChanged);
    PrintedSource source;
    source.contract = identity.contract;
    source.host_operations = RecordHostRequirements(printed.host_operations, globals, memory.Remaining());
    source.text = sink.Finish();
    source.incomplete = printed.incomplete;
    return source;
  } catch (const RecordProgramFailure& failure) {
    return failure;
  } catch (const TreePrintFailure& error) {
    auto failure = fail(error.kind == TreePrintError::kOutputLimit ? Error::kOutputLimit :
        error.kind == TreePrintError::kResourceLimit ? Error::kResourceLimit :
        error.kind == TreePrintError::kWrite ? Error::kWrite : Error::kValue);
    AppendFailureCause(failure.causes, error.kind);
    failure.printing = error;
    return failure;
  }
}
}  // namespace abcd::source
