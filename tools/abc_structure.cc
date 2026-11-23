#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>
#include <type_traits>
#include <unordered_map>

#include "abcd/source/source_contract.h"

#include "abcd/corpus/detect.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/record_program.h"
#include "abcd/source/record_source.h"
#include "abcd/source/global_reference.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/source/source_route.h"
#include "abcd/structure/record_path.h"
#include "abcd/structure/record_writer.h"
#include "process_limit.h"
#include "source_cli_options.h"
#include "record_failure_json.h"
#include "../src/source/method_performance.h"

namespace {
using namespace abcd;
enum class ExportError {
  kOpen,
  kHash,
  kKind,
  kHeader,
  kIndex,
  kPackaging,
  kPath,
  kRecord,
  kOutput,
  kChanged,
  kDestination,
  kRoles,
  kRead,
  kArguments,  // Appended: preserve existing diagnostic values.
};
enum class SourceStatus : unsigned {
  kWritten = 0,
  kModuleContext = 1,
  kNoModule = 2,
  kProgram = 3,
  kIncomplete = 4,
};
enum class SourceMode { kNone, kValueTree };
int Fail(ExportError kind, std::uint32_t entity = 0) {
  std::cerr << nlohmann::json{{"error", static_cast<unsigned>(kind)},
                              {"entity", entity}}
            << '\n';
  return EXIT_FAILURE;
}
class StagedTree {
 public:
  explicit StagedTree(const std::filesystem::path& destination) {
    auto pattern = destination.string() + ".partial.XXXXXX";
    if (mkdtemp(pattern.data())) path = pattern;
  }
  ~StagedTree() {
    if (!path.empty()) {
      std::error_code ignored;
      std::filesystem::remove_all(path, ignored);
    }
  }
  bool Publish(const std::filesystem::path& destination) {
    // Host no-replace rename: a racing pre-existing destination, including a
    // symlink, cannot be overwritten. All children were made in our fresh tree.
#if defined(__APPLE__)
    if (renamex_np(path.c_str(), destination.c_str(), RENAME_EXCL) != 0)
#else
    if (renameat2(AT_FDCWD, path.c_str(), AT_FDCWD, destination.c_str(),
                  RENAME_NOREPLACE) != 0)
#endif
      return false;
    path.clear();
    return true;
  }
  std::filesystem::path path;
};
std::string Hex(const corpus::Sha256& hash) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string result;
  result.reserve(hash.bytes.size() * 2);
  for (const auto byte : hash.bytes) {
    result += digits[byte >> 4];
    result += digits[byte & 0xf];
  }
  return result;
}
std::string_view PhaseName(source::MethodPhase phase) {
  switch (phase) {
    case source::MethodPhase::kMethod: return "method";
    case source::MethodPhase::kRead: return "read";
    case source::MethodPhase::kPrepare: return "prepare";
    case source::MethodPhase::kEvaluation: return "evaluation";
    case source::MethodPhase::kTree: return "tree";
    case source::MethodPhase::kTreeValidation: return "tree_validation";
    case source::MethodPhase::kControl: return "control";
    case source::MethodPhase::kControlValidation: return "control_validation";
    case source::MethodPhase::kCloseSolve: return "close_solve";
    case source::MethodPhase::kPortSolve: return "port_solve";
    case source::MethodPhase::kCloseReuse: return "close_reuse";
  }
  std::terminate();
}
struct MethodPerformanceReport {
  std::vector<source::MethodPerformanceSample> samples;
  bool dropped = false;
  static void Collect(void* state, const source::MethodPerformanceSample& sample) noexcept {
    auto& report = *static_cast<MethodPerformanceReport*>(state);
    if (report.dropped) return;
    try { report.samples.push_back(sample); }
    catch (...) { report.dropped = true; }
  }
  void Write(const source::RouteInputIdentity& identity, abc::EntityOffset record,
      abc::EntityOffset method, const source::RecordSourceResult& result) const {
    auto rows = nlohmann::json::array();
    std::unordered_map<const void*, std::size_t> flows, operations;
    const auto optional = [](const auto& value) -> nlohmann::json {
      if (value) return *value;
      return nullptr;
    };
    for (const auto& event : samples) {
      nlohmann::json row = {{"phase", PhaseName(event.phase)},
        {"caller", event.caller ? nlohmann::json(PhaseName(*event.caller)) : nlohmann::json(nullptr)},
        {"wall_ns", event.wall_ns}, {"exclusive_wall_ns", event.exclusive_wall_ns},
        {"cpu_ns", optional(event.cpu_ns)}, {"exclusive_cpu_ns", optional(event.exclusive_cpu_ns)},
        {"accounted_peak_bytes", optional(event.scratch_peak)}, {"retained_bytes", optional(event.retained_bytes)},
        {"charged_work", optional(event.work)}};
      if (const auto& input = event.input) {
        row["verification"] = event.verification;
        row["input"] = {{"flow", flows.try_emplace(input->flow, flows.size()).first->second},
          {"operations", operations.try_emplace(input->operations, operations.size()).first->second},
          {"ir_revision", input->ir}, {"cfg_revision", input->cfg},
          {"nodes", input->nodes}, {"edges", input->edges}, {"values", input->values},
          {"replay", input->replay}, {"guarded", input->guarded}, {"region", optional(input->region)},
          {"first_exit", optional(input->first_exit)}, {"second_exit", optional(input->second_exit)}};
      }
      rows.push_back(std::move(row));
    }
    const auto* printed = std::get_if<source::PrintedSource>(&result);
    const auto* refused = std::get_if<source::RouteRefusal>(&result);
    const auto outcome = printed ? (printed->incomplete ? "incomplete" : "complete") :
        refused && refused->failure.method_timeout ? "timeout" : "refused";
    std::cerr << nlohmann::json{{"method_performance", method.value}, {"record", record.value},
        {"source_status", outcome}, {"sha256", Hex(identity.file_hash)},
        {"profile", static_cast<unsigned>(identity.profile)}, {"contract", static_cast<unsigned>(identity.contract)},
        {"workers", 1}, {"dropped", dropped}, {"samples", rows}} << '\n';
  }
};
// `--shard K/N`: export only records whose index is K modulo N, so N
// processes can share one corpus file. Every record is still indexed.
// `--entities FILE`: export only the listed record entities (decimal, one
// per line), for quick re-checks of a known subset.
struct Shard { std::size_t index = 0, count = 1; std::vector<std::uint32_t> entities; };
int Export(const std::filesystem::path& input,
           const std::filesystem::path& output, SourceMode mode, source::SourceContract contract,
           const tools::ProcessLimit& limit, Shard shard, std::optional<abc::EntityOffset> performance_method,
           const source::HostOperationBindings* host) {
  // The value-tree route is the only source route; without it only record
  // structure and declarations are exported.
  const bool emit_source = mode == SourceMode::kValueTree;
  if (output.filename().empty() ||
      std::filesystem::exists(std::filesystem::symlink_status(output)))
    return Fail(ExportError::kDestination);
  auto opened = corpus::AbcFile::Open(input);
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) return Fail(ExportError::kOpen);
  const auto& file = **owned;
  const auto fingerprint = file.Fingerprint();
  const auto* hash = std::get_if<corpus::FileFingerprint>(&fingerprint);
  if (!hash) return Fail(ExportError::kHash);
  const auto detected = corpus::DetectAbc(file, *hash);
  const auto* detection = std::get_if<corpus::Detection>(&detected);
  if (!detection || detection->kind != corpus::SampleKind::kDynamic)
    return Fail(ExportError::kKind);
  const auto parsed = abc::ParseHeader(
      std::span(hash->prefix).first(hash->prefix_size), hash->size);
  const auto* header = std::get_if<abc::Header>(&parsed);
  if (!header || header->checksum != hash->adler32)
    return Fail(ExportError::kHeader);
  // Bind each record invocation to this input. The entry reports its actual
  // recovery result; the batch layer does not fabricate route refusals.
  auto identity = source::MakeRouteInputIdentity(*hash, *header);
  identity.contract = contract;
  constexpr std::size_t kIndexBytes = 256 * 1024 * 1024;
  const auto indexed = abc::BuildMetadataIndex(file, *header, {kIndexBytes});
  const auto* index = std::get_if<abc::MetadataIndex>(&indexed);
  if (!index) return Fail(ExportError::kIndex);
  const auto looked_up = abc::MethodLookup::Build(index->methods);
  const auto* lookup = std::get_if<abc::MethodLookup>(&looked_up);
  if (!lookup) return Fail(ExportError::kIndex);
  std::optional<abc::EntityOffset> performance_record;
  if (performance_method) {
    const auto method = lookup->Find(*performance_method);
    if (!method) return Fail(ExportError::kArguments, performance_method->value);
    performance_record = index->methods[method->value].owner_offset;
  }
  const auto packed = abc::DetectFilePackaging(file, *header, *index);
  const auto* packaging = std::get_if<abc::FilePackaging>(&packed);
  if (!packaging) return Fail(ExportError::kPackaging);
  // Process-level faults are observed out of band, never inferred from how a
  // stage folded its typed error (S3): a sticky real allocation failure, a
  // sticky input read failure, or an input change. They are rechecked around
  // every record and whole-file index, including early-ending branches.
  const auto process_failed = [&](std::uint32_t entity) -> std::optional<int> {
    if (tools::AllocationFailureObserved()) {
      std::cerr << nlohmann::json{{"allocation_failure", true}, {"entity", entity}} << '\n';
      return Fail(ExportError::kRecord, entity);
    }
    if (file.ReadFailed()) return Fail(ExportError::kRead, entity);
    if (file.CheckUnchanged()) return Fail(ExportError::kChanged, entity);
    return std::nullopt;
  };
  // Whole-file source indexes. Their failure is reported per record with
  // typed causes (kFileIndex) unless a process-level fault was observed.
  std::optional<source::RecordProgramFailure> file_failure;
  if (emit_source && !source::SupportsRecordProgramProfile(header->profile))
    file_failure = source::RecordProgramFailure{source::RecordProgramError::kProfile, {}};
  const auto index_failure = [&](const auto& error) -> std::optional<int> {
    if (const auto code = process_failed(0)) return code;
    source::RecordProgramFailure failure{source::RecordProgramError::kFileIndex, {}};
    std::visit([&](const auto& cause) {
      using T = std::decay_t<decltype(cause)>;
      if constexpr (std::is_enum_v<T>) source::AppendFailureCause(failure.causes, cause);
      else if constexpr (requires { cause.kind; }) source::AppendFailureCause(failure.causes, cause.kind);
    }, error);
    file_failure = failure;
    return std::nullopt;
  };
  std::optional<analysis::MethodRoleIndex> roles;
  std::optional<analysis::FunctionCreationSites> functions;
  std::optional<analysis::ClassMethodSites> classes;
  if (emit_source && !file_failure) {
    auto built = analysis::MethodRoleIndex::Build(file, *header, *index, *lookup);
    if (auto* ready = std::get_if<analysis::MethodRoleIndex>(&built)) {
      roles.emplace(std::move(*ready));
    } else if (const auto code = index_failure(std::get<analysis::MethodRoleFailure>(built).error)) {
      return *code;
    }
  }
  if (emit_source && !file_failure) {
    auto indexed_functions = analysis::FunctionCreationSites::Build(file, *header, *index, *lookup);
    if (auto* ready = std::get_if<analysis::FunctionCreationSites>(&indexed_functions)) {
      functions = std::move(*ready);
    } else if (const auto code = index_failure(std::get<analysis::FunctionSiteFailure>(indexed_functions).error)) {
      return *code;
    }
  }
  if (emit_source && !file_failure) {
    auto indexed_classes = analysis::ClassMethodSites::Build(file, *header, *index, *lookup);
    if (auto* ready = std::get_if<analysis::ClassMethodSites>(&indexed_classes)) {
      classes = std::move(*ready);
    } else if (const auto code = index_failure(std::get<analysis::ClassSiteFailure>(indexed_classes).error)) {
      return *code;
    }
  }
  // Source paths are planned per record: a record with unusable identity
  // evidence, an encoding limit or a case-folded collision gets its own typed
  // failure; only the planning budget is file-wide (S3).
  std::vector<structure::RecordSourcePath> source_paths;
  if (emit_source) {
    auto planned = structure::PlanRecordSourcePathSet(file, *header, *index);
    if (const auto code = process_failed(0)) return *code;
    if (const auto* error = std::get_if<structure::PathError>(&planned)) {
      if (!file_failure) {
        file_failure = source::RecordProgramFailure{source::RecordProgramError::kFileIndex, {}};
        source::AppendFailureCause(file_failure->causes, *error);
      }
    } else {
      source_paths = std::get<std::vector<structure::RecordSourcePath>>(std::move(planned));
    }
  }
  const auto parent = output.parent_path();
  if (!parent.empty()) std::filesystem::create_directories(parent);
  StagedTree tree(output);
  if (tree.path.empty()) return Fail(ExportError::kOutput);
  std::ofstream manifest(tree.path / "manifest.json", std::ios::binary);
  // Schema 2: single value-tree route; failures carry an explicit
  // source_failure_domain instead of a result-variant index.
  manifest << "{\"schema\":2,\"view\":\""
           << (emit_source ? "declarations_with_value_source" : "declarations_only")
           << "\",\"sha256\":\"" << Hex(hash->sha256)
           << "\",\"packaging\":" << static_cast<unsigned>(*packaging)
           << ",\"source_contract\":\""
           << source::SourceContractName(identity.contract)
           << "\",\"source_route\":\""
           << (emit_source ? source::SourceRouteName(source::SourceRoute::kValueTree) : "none")
           << "\",\"abc_version\":"
           << nlohmann::json(std::vector<unsigned>(header->version.bytes.begin(),
                                                   header->version.bytes.end()))
           << ",\"records\":[";
  structure::RecordCounts totals;
  bool comma = false;
  std::size_t record_index = 0;
  for (const auto& record : index->records) {
    if (const auto code = process_failed(record.offset.value)) return *code;
    if (record_index % shard.count != shard.index ||
        (!shard.entities.empty() && !std::binary_search(shard.entities.begin(), shard.entities.end(),
                                                        record.offset.value))) {
      ++record_index;
      continue;
    }
    const auto planned = structure::PlanRecordPath(record);
    const auto* path = std::get_if<structure::RecordPath>(&planned);
    if (!path) {
      // No per-record files can be named: list the record with its typed
      // path failure and continue with the others (S3).
      nlohmann::json failed{{"entity", record.offset.value},
          {"structure_failure", {{"domain", source::FailureDomain<structure::PathError>()},
                                 {"value", static_cast<unsigned>(std::get<structure::PathError>(planned))}}}};
      if (comma) manifest << ',';
      comma = true;
      manifest << failed;
      ++record_index;
      continue;
    }
    const auto stem = std::filesystem::path("records") / path->stem;
    std::filesystem::create_directories((tree.path / stem).parent_path());
    const auto metadata_path = stem.string() + ".record.json";
    const auto declaration_path = stem.string() + ".d.ts";
    std::ofstream metadata(tree.path / metadata_path, std::ios::binary);
    std::ofstream declarations(tree.path / declaration_path, std::ios::binary);
    if (!metadata || !declarations)
      return Fail(ExportError::kOutput, record.offset.value);
    const auto result =
        structure::WriteRecordStructure(file, *header, *index, *lookup, record,
                                        *packaging, metadata, declarations);
    const auto* counts = std::get_if<structure::RecordCounts>(&result);
    if (!counts) {
      const auto& failure = std::get<structure::StructureFailure>(result);
      // Process-level faults and output write failures stop the export; any
      // other structural fault (including budgets) is this record's (S3).
      if (const auto code = process_failed(record.offset.value)) return *code;
      bool output_fault = false;
      nlohmann::json typed;
      std::visit([&](const auto& error) {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_enum_v<T>) {
          typed = {{"domain", source::FailureDomain<T>()}, {"value", static_cast<unsigned>(error)}};
        } else {
          typed = {{"domain", source::FailureDomain<std::decay_t<decltype(error.kind)>>()},
                   {"value", static_cast<unsigned>(error.kind)}};
        }
        if constexpr (std::is_same_v<T, structure::StructureFault>)
          output_fault = error == structure::StructureFault::kWrite;
        if constexpr (std::is_same_v<T, source::EmitError>)
          output_fault = error == source::EmitError::kWrite;
      }, failure.error);
      metadata.close();
      declarations.close();
      // A write that only failed while flushing is an output fault too.
      output_fault |= !metadata || !declarations;
      // The partial record is withdrawn; a failed removal would publish it.
      std::error_code removed_metadata, removed_declarations;
      std::filesystem::remove(tree.path / metadata_path, removed_metadata);
      std::filesystem::remove(tree.path / declaration_path, removed_declarations);
      if (output_fault || removed_metadata || removed_declarations) {
        std::cerr << nlohmann::json{{"structure_failure", typed}, {"entity", failure.entity.value}} << '\n';
        return Fail(ExportError::kOutput, record.offset.value);
      }
      typed["entity"] = failure.entity.value;
      nlohmann::json failed{{"entity", record.offset.value}, {"structure_failure", typed}};
      if (comma) manifest << ',';
      comma = true;
      manifest << failed;
      ++record_index;
      continue;
    }
    metadata.close();
    declarations.close();
    if (!metadata || !declarations)
      return Fail(ExportError::kOutput, record.offset.value);
    totals.methods += counts->methods;
    totals.fields += counts->fields;
    totals.requests += counts->requests;
    totals.imports += counts->imports;
    totals.exports += counts->exports;
    nlohmann::json record_manifest{{"entity", record.offset.value},
                                   {"metadata", metadata_path},
                                   {"declarations", declaration_path}};
    if (emit_source) {
      record_manifest["source_complete"] = false;
      record_manifest["executable"] = false;
      record_manifest["source_route"] =
          std::string(source::SourceRouteName(source::SourceRoute::kValueTree));
      const auto* source_record_path =
          source_paths.empty() ? nullptr : std::get_if<structure::RecordPath>(&source_paths[record_index]);
      if (!source_record_path) {
        // Whole-file planning failed (file_failure is set), or this record
        // has its own typed path failure.
        auto failure = file_failure.value_or(
            source::RecordProgramFailure{source::RecordProgramError::kSourcePath, {}});
        if (!file_failure)
          source::AppendFailureCause(failure.causes,
                                     std::get<structure::PathError>(source_paths[record_index]));
        record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kProgram);
        tools::DescribeRecordFailure(failure, record_manifest);
        if (comma) manifest << ',';
        comma = true;
        manifest << record_manifest;
        ++record_index;
        if (const auto code = process_failed(record.offset.value)) return *code;
        continue;
      }
      const auto source_stem = std::filesystem::path("sources") / source_record_path->stem;
      auto source_path = source_stem.string() + ".mjs";
      record_manifest["planned_source"] = source_path;
      record_manifest["source_path_origin"] =
          static_cast<unsigned>(source_record_path->origin);
      if (file_failure) {
        record_manifest["source_status"] =
            static_cast<unsigned>(SourceStatus::kProgram);
        tools::DescribeRecordFailure(*file_failure, record_manifest);
      } else {
        const auto context = source::ReadRecordModuleContext(
            file, *header, *index, record, *packaging);
        if (const auto* ready =
                std::get_if<source::RecordModuleContext>(&context)) {
          const auto module = ready->ForOwner(file, record.offset);
          const auto* attributes = ready->Attributes(file, record.offset);
          const bool common_js = attributes && attributes->common_js.value_or(false);
          const bool script_entry = !module && !common_js && source::GlobalScripts(identity.contract) &&
              record.first_method <= index->methods.size() && record.method_count <= index->methods.size()-record.first_method &&
              std::any_of(index->methods.begin()+record.first_method,index->methods.begin()+record.first_method+record.method_count,
                  [](const auto& method){return method.name=="func_main_0";});
          if (!module && !script_entry && !common_js) {
            record_manifest["source_status"] =
                static_cast<unsigned>(SourceStatus::kNoModule);
          } else {
            if (common_js || script_entry) {
              source_path = source_stem.string() + (common_js ? ".cjs" : ".js");
              record_manifest["planned_source"] = source_path;
              record_manifest["source_language"] = common_js ? "javascript-commonjs" : "javascript-script";
            }
            const bool arkts = module && std::find(module->request_phases.begin(), module->request_phases.end(),
                abc::ModuleRequestPhase::kLazy) != module->request_phases.end();
            if (arkts) {
              source_path = source_stem.string() + ".ets";
              record_manifest["planned_source"] = source_path;
              record_manifest["source_language"] = "arkts";
            }
            MethodPerformanceReport performance;
            const auto built = [&] {
              std::optional<source::MethodPerformanceSession> session;
              if (performance_record == record.offset)
                session.emplace(*performance_method, MethodPerformanceReport::Collect, &performance);
              return source::BuildRecordSource(file, *header, *index, *lookup, record, *ready, *roles, {}, identity,
                  functions ? &*functions : nullptr, classes ? &*classes : nullptr,
                  nullptr, tools::ReportSlowMethod, host);
            }();
            if (performance_record == record.offset) performance.Write(identity, record.offset, *performance_method, built);
            // Out-of-band process faults stop the export; folded error codes
            // and budgets do not.
            const bool process_fault = tools::AllocationFailureObserved() ||
                                       file.ReadFailed() || file.CheckUnchanged().has_value();
            if (tools::RecordFailureIsFatal(built, process_fault)) {
              // Typed diagnostic for the fatal record failure (S2).
              nlohmann::json failure;
              tools::DescribeRecordFailure(built, failure);
              std::cerr << nlohmann::json{{"record_failure", failure},
                                          {"entity", record.offset.value}} << '\n';
              return Fail(ExportError::kRecord, record.offset.value);
            }
            record_manifest["source_complete"] = false;
            record_manifest["executable"] = false;
            if (const auto* artifact = std::get_if<source::PrintedSource>(&built)) {
              if(artifact->arkts) {
                source_path=source_stem.string()+".ets";
                record_manifest["planned_source"]=source_path;
                record_manifest["source_language"]="arkts";
              }
              tools::DescribeRecordFailure(built, record_manifest);
              std::filesystem::create_directories(
                  (tree.path / source_stem).parent_path());
              std::ofstream program(tree.path / source_path, std::ios::binary);
              program << artifact->text;
              program.close();
              if (!program) return Fail(ExportError::kOutput, record.offset.value);
              const auto positions_path = source_stem.string() + ".entry-positions.json";
              std::ofstream positions(tree.path / positions_path, std::ios::binary);
              // Stream spans directly; do not copy the source or build a second
              // body-sized JSON tree. These are entry-only, not descendant maps.
              positions << "{\"record\":" << record.offset.value
                        << ",\"scope\":\"entry_only\",\"positions\":[";
              bool span_comma = false;
              for (const auto& span : artifact->spans) {
                if (span_comma) positions << ',';
                span_comma = true;
                positions << nlohmann::json{{"pc", span.pc.value},
                    {"origin_kind", source::SpanOriginName(span.origin)},
                    {"begin", {span.begin.byte, span.begin.line, span.begin.column}},
                    {"end", {span.end.byte, span.end.line, span.end.column}}};
              }
              positions << "],\"environment_cleanup\":[";
              bool cleanup_comma = false;
              for (const auto& site : artifact->environment_cleanup) {
                if (cleanup_comma) positions << ',';
                cleanup_comma = true;
                nlohmann::json cleanup{{"pc",site.pc.value},{"range",nullptr}};
                switch (site.kind) {
                  case source::CleanupInstructionKind::kPop: cleanup["kind"] = "pop"; break;
                  case source::CleanupInstructionKind::kRethrow: cleanup["kind"] = "rethrow"; break;
                  case source::CleanupInstructionKind::kMove: cleanup["kind"] = "move"; break;
                }
                cleanup["allocation_pc"] = site.allocation ? nlohmann::json(site.allocation->value) : nlohmann::json(nullptr);
                positions << cleanup;
              }
              positions << "]}\n";
              positions.close();
              if (!positions) return Fail(ExportError::kOutput, record.offset.value);
              const bool complete = !artifact->incomplete;
              record_manifest["source_status"] = static_cast<unsigned>(complete ? SourceStatus::kWritten : SourceStatus::kIncomplete);
              record_manifest["source_complete"] = complete;
              record_manifest[complete ? "source" : "incomplete_source"] = source_path;
              record_manifest["entry_positions"] = positions_path;
              const auto methods_path = source_stem.string() + ".method-positions.json";
              std::ofstream method_positions(tree.path / methods_path, std::ios::binary);
              method_positions << "{\"record\":" << record.offset.value
                               << ",\"scope\":\"partial_methods\",\"complete\":false,\"positions\":[";
              bool method_comma = false;
              for (const auto& mapped : artifact->method_spans) {
                if (method_comma) method_positions << ',';
                method_comma = true;
                const auto& span = mapped.span;
                method_positions << nlohmann::json{{"method", mapped.method.value},
                    {"pc", span.pc.value},
                    {"origin_kind", source::SpanOriginName(span.origin)},
                    {"begin", {span.begin.byte, span.begin.line, span.begin.column}},
                    {"end", {span.end.byte, span.end.line, span.end.column}}};
              }
              method_positions << "]}\n";
              method_positions.close();
              if (!method_positions) return Fail(ExportError::kOutput, record.offset.value);
              record_manifest["method_positions"] = methods_path;
              record_manifest["source_contract"] = source::SourceContractName(artifact->contract);
              if (artifact->host_realm)
                record_manifest["host_realm_binding"] = artifact->host_realm->binding;
              if (const auto& operations = artifact->host_operations) {
                nlohmann::json bindings = nlohmann::json::object();
                if (!operations->acquire_iterator.empty()) bindings["acquire_iterator"] = operations->acquire_iterator;
                if (!operations->check_object.empty()) bindings["check_object"] = operations->check_object;
                if (!operations->call_receiver.empty()) bindings["call_receiver"] = operations->call_receiver;
                if (!operations->construct_apply.empty()) bindings["construct_apply"] = operations->construct_apply;
                record_manifest["host_operations"] = std::move(bindings);
              }
            } else {
              record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kProgram);
              tools::DescribeRecordFailure(built, record_manifest);
            }
          }
        } else {
          const auto& failure = std::get<source::RecordModuleFailure>(context);
          // Module context failures are this record's; process faults are
          // rechecked out of band below.
          record_manifest["source_status"] =
              static_cast<unsigned>(SourceStatus::kModuleContext);
          tools::DescribeModuleContextFailure(failure, record_manifest);
        }
      }
    }
    if (const auto code = process_failed(record.offset.value)) return *code;
    if (comma) manifest << ',';
    comma = true;
    manifest << record_manifest;
    if (!manifest) return Fail(ExportError::kOutput);
    ++record_index;
  }
  if (const auto code = process_failed(0)) return *code;
  const nlohmann::json counts{
      {"records", index->records.size()}, {"methods", totals.methods},
      {"record_fields", totals.fields},   {"module_requests", totals.requests},
      {"module_imports", totals.imports}, {"module_exports", totals.exports}};
  manifest << "],\"counts\":" << counts << "}\n";
  manifest.close();
  if (!manifest) return Fail(ExportError::kOutput);
  if (file.CheckUnchanged()) return Fail(ExportError::kChanged);
  // Validate all report text before publishing; a non-UTF-8 Linux path must
  // not turn a successfully published tree into a reported serialization error.
  auto report_fields = nlohmann::json{
      {"output", output.string()},
      {"counts", counts}};
  tools::ReportProcessMemory(report_fields, limit);
  const auto report = report_fields.dump();
  if (!tree.Publish(output)) return Fail(ExportError::kDestination);
  std::cout << report << '\n';
  return EXIT_SUCCESS;
}
}  // namespace
int main(int argc, char** argv) {
  SourceMode mode = SourceMode::kNone;
  unsigned modes = 0, source = 0;
  const auto removed = tools::FindRemovedSourceOption(argc, argv);
  bool valid = argc >= 3 && argc <= 13 && !removed;
  Shard shard;
  std::optional<abc::EntityOffset> performance_method;
  std::optional<std::u16string> construct_apply;
  unsigned shards = 0;
  for (int i = 3; valid && i < argc; ++i) {
    const std::string_view option{argv[i]};
    if (option == "--language-source") { ++source; continue; }
    if (option == "--shard" && i + 1 < argc) {
      const std::string_view value{argv[++i]};
      const auto slash = value.find('/');
      std::size_t k = 0, n = 0;
      const auto parse = [](std::string_view text, std::size_t& out) {
        const auto end = text.data() + text.size();
        return !text.empty() && std::from_chars(text.data(), end, out).ptr == end;
      };
      valid = slash != std::string_view::npos && parse(value.substr(0, slash), k) &&
              parse(value.substr(slash + 1), n) && n != 0 && k < n;
      shard.index = k; shard.count = n; ++shards; continue;
    }
    if (option == "--entities" && i + 1 < argc && shard.entities.empty()) {
      std::ifstream list(argv[++i]);
      for (std::uint64_t entity = 0; list >> entity;)
        if (entity <= UINT32_MAX) shard.entities.push_back(static_cast<std::uint32_t>(entity));
      valid = list.eof() && !shard.entities.empty();
      std::sort(shard.entities.begin(), shard.entities.end());
      continue;
    }
    if (option == "--performance-method" && i + 1 < argc && !performance_method) {
      const std::string_view value = argv[++i];
      std::uint32_t method = 0;
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, method);
      valid = parsed.ec == std::errc{} && parsed.ptr == end;
      if (valid) performance_method = abc::EntityOffset{method};
      continue;
    }
    if (option == "--host-construct-apply" && i + 1 < argc && !construct_apply) {
      const std::string_view name{argv[++i]};
      construct_apply.emplace(name.begin(), name.end());
      continue;
    }
    ++modes;
    if (option == "--value-source") mode = SourceMode::kValueTree;
    else valid = false;
  }
  const source::HostOperationBindings host{
      .construct_apply = {construct_apply ? std::u16string_view{*construct_apply} : std::u16string_view{}}};
  source::GlobalScope host_scope{};
  host_scope.construct_apply_binding = &host.construct_apply;
  if (!valid || modes > 1 || source > 1 || shards > 1 ||
      ((source || performance_method || construct_apply) && mode != SourceMode::kValueTree) ||
      (construct_apply && !source::ResolveHostOperation(&host_scope, source::HostOperation::kConstructApply))) {
    std::cerr << "usage: abc_structure INPUT.abc OUTPUT_DIR [--value-source [--language-source]] [--shard K/N] "
                 "[--entities FILE] [--performance-method ID] [--host-construct-apply NAME]\n"
                 "  source recovery defaults to language-source; --language-source is an alias\n"
                 "  NAME must be an immutable NEWOBJAPPLY binding supplied by the destination Ark realm\n";
    if (removed) tools::ReportRemovedSourceOption(std::cerr, *removed);
    return Fail(ExportError::kArguments);
  }
  const auto contract = source::kSourceContract;
  tools::InstallAllocationFailureMonitor();
  const auto limit = tools::EstablishProcessLimit();
  if (!tools::ProcessLimitAcceptable(limit)) {
    tools::ReportLimitFailure(std::cerr, limit);
    return EXIT_FAILURE;
  }
  try {
    return Export(argv[1], argv[2], mode, contract, limit, shard, performance_method,
                  construct_apply ? &host : nullptr);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
