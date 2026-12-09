#if defined(_WIN32)
#include "../src/corpus/windows_file.h"
#else
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>

#include "abcd/source/source_contract.h"

#include "abcd/analysis/creation_site_instructions.h"
#include "abcd/corpus/detect.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/record_program.h"
#include "abcd/source/record_source.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/source/source_route.h"
#include "abcd/structure/record_path.h"
#include "abcd/structure/record_writer.h"
#include "process_limit.h"
#include "record_manifest.h"
#include "record_pipeline.h"
#include "source_cli_options.h"
#include "record_failure_json.h"
#include "../src/source/method_performance.h"
#include "../src/abc/metadata_cursor.h"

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
  kProcessMemory,
};
enum class SourceStatus : unsigned {
  kWritten = 0,
  kModuleContext = 1,
  kNoModule = 2,
  kProgram = 3,
  kIncomplete = 4,
  kApproximate = 5,
};
enum class SourceMode { kNone, kValueTree };
struct IteratorBindingNames {
  std::u16string acquire;
  std::u16string check_object;
  std::u16string call_receiver;

  source::HostOperationBindings Bindings() const {
    return {{acquire, check_object}, {call_receiver}};
  }
};

int Fail(ExportError kind, std::uint32_t entity = 0) {
  tools::WriteExportDiagnostic({{"error", static_cast<unsigned>(kind)},
                              {"entity", entity}});
  return EXIT_FAILURE;
}
class StagedTree {
 public:
  explicit StagedTree(const std::filesystem::path& destination) {
#if defined(_WIN32)
    auto candidate = corpus::detail::WindowsTemporarySibling(destination);
    std::error_code error;
    if (std::filesystem::create_directory(candidate, error)) path = std::move(candidate);
#else
    auto pattern = destination.string() + ".partial.XXXXXX";
    if (mkdtemp(pattern.data())) path = pattern;
#endif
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
#if defined(_WIN32)
    if (!MoveFileExW(path.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH))
#elif defined(__APPLE__)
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
    case source::MethodPhase::kCloseEntries: return "close_entries";
    case source::MethodPhase::kPrint: return "print";
    case source::MethodPhase::kSourceVariables: return "source_variables";
    case source::MethodPhase::kRecoveryProjection: return "recovery_projection";
    case source::MethodPhase::kFlowValueStates: return "flow_value_states";
    case source::MethodPhase::kLiveness: return "liveness";
    case source::MethodPhase::kEffectOrder: return "effect_order";
    case source::MethodPhase::kProjectionExpressions: return "projection_expressions";
    case source::MethodPhase::kProjectionGraph: return "projection_graph";
    case source::MethodPhase::kFlowInitialization: return "flow_initialization";
    case source::MethodPhase::kFlowNormalKinds: return "flow_normal_kinds";
    case source::MethodPhase::kFlowRefinement: return "flow_refinement";
    case source::MethodPhase::kCount: break;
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
      abc::EntityOffset method, const source::RecordSourceResult& result, unsigned workers) const {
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
    const auto outcome = printed ? (printed->incomplete ? "incomplete" :
        printed->approximate ? "approximate" : "complete") :
        refused && refused->failure.method_timeout ? "timeout" : "refused";
    tools::WriteExportDiagnostic({{"method_performance", method.value}, {"record", record.value},
        {"source_status", outcome}, {"sha256", Hex(identity.file_hash)},
        {"profile", static_cast<unsigned>(identity.profile)}, {"contract", static_cast<unsigned>(identity.contract)},
        {"workers", workers}, {"dropped", dropped}, {"samples", rows}});
  }
};
struct PhaseTotals {
  struct Totals {
    std::uint64_t calls = 0, validation = 0, wall_ns = 0, cpu_ns = 0;
    bool has_cpu = true;
  };
  std::array<Totals, static_cast<std::size_t>(source::MethodPhase::kCount)> phases{};
  static void Collect(void* state, const source::MethodPerformanceSample& sample) noexcept {
    auto& phase = static_cast<PhaseTotals*>(state)->phases[static_cast<std::size_t>(sample.phase)];
    ++phase.calls;
    phase.validation += sample.verification;
    phase.wall_ns += sample.exclusive_wall_ns;
    phase.cpu_ns += sample.exclusive_cpu_ns.value_or(0);
    phase.has_cpu &= sample.exclusive_cpu_ns.has_value();
  }
  void Merge(const PhaseTotals& other) {
    for (std::size_t i = 0; i < phases.size(); ++i) {
      auto& total = phases[i];
      const auto& record = other.phases[i];
      total.calls += record.calls;
      total.validation += record.validation;
      total.wall_ns += record.wall_ns;
      total.cpu_ns += record.cpu_ns;
      total.has_cpu &= record.has_cpu;
    }
  }
  nlohmann::json Report() const {
    nlohmann::json result = nlohmann::json::object();
    for (std::size_t i = 0; i < phases.size(); ++i) {
      const auto& phase = phases[i];
      result[PhaseName(static_cast<source::MethodPhase>(i))] = {
          {"calls", phase.calls}, {"validation_calls", phase.validation},
          {"exclusive_wall_ns", phase.wall_ns},
          {"exclusive_cpu_ns", phase.has_cpu ? nlohmann::json(phase.cpu_ns) : nlohmann::json(nullptr)}};
    }
    return result;
  }
};
using ExportClock = std::chrono::steady_clock;
auto ElapsedNs(ExportClock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(ExportClock::now() - start).count();
}
enum class SourceLanguage { kModule, kScript, kCommonJs, kArkTs };
struct RecoveredProgram {
  SourceLanguage language;
  source::RecordSourceResult result;
  MethodPerformanceReport performance;
  std::unique_ptr<PhaseTotals> phases;
};
using PreparedRecord = std::variant<std::monostate, source::RecordModuleFailure, RecoveredProgram>;

bool WritePositionMaps(const std::filesystem::path& root, const std::filesystem::path& map_stem,
                       abc::EntityOffset entity, const source::PrintedSource& artifact,
                       nlohmann::json& record_manifest) {
  std::filesystem::create_directories((root / map_stem).parent_path());
  const auto positions_path = map_stem.string() + ".entry-positions.json";
  std::ofstream positions(root / positions_path, std::ios::binary);
  // Stream spans directly; do not copy the source or build a second
  // body-sized JSON tree. These are entry-only, not descendant maps.
  positions << "{\"record\":" << entity.value
            << ",\"scope\":\"entry_only\",\"positions\":[";
  bool span_comma = false;
  for (const auto& span : artifact.spans) {
    if (span_comma) positions << ',';
    span_comma = true;
    tools::WriteRecordSpan(positions, span);
  }
  positions << "],\"environment_cleanup\":[";
  bool cleanup_comma = false;
  for (const auto& site : artifact.environment_cleanup) {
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
  if (!positions) return false;
  const auto methods_path = map_stem.string() + ".method-positions.json";
  std::ofstream method_positions(root / methods_path, std::ios::binary);
  method_positions << "{\"record\":" << entity.value
                   << ",\"scope\":\"partial_methods\",\"complete\":false,\"positions\":";
  tools::WriteRecordMethodSpans(method_positions, artifact.method_spans);
  method_positions << "}\n";
  method_positions.close();
  if (!method_positions) return false;
  record_manifest["entry_positions"] = positions_path;
  record_manifest["method_positions"] = methods_path;
  return true;
}
// `--shard K/N`: export only records whose index is K modulo N, so N
// processes can share one corpus file. Every record is still indexed.
// `--entities FILE`: export only the listed record entities (decimal, one
// per line), for quick re-checks of a known subset.
struct Shard { std::size_t index = 0, count = 1; std::vector<std::uint32_t> entities; };
enum class RecordAdmission : std::uint8_t { kOrdinary, kStaggered, kExclusive };

// Large families retain prepared inputs while their trees are assembled.
// A single oversized method also needs an uncontended turn within its wall
// deadline. These metadata thresholds only schedule work in the shared process.
RecordAdmission ClassifyRecordAdmission(const abc::MetadataIndex& index,
                                        const abc::RecordInfo& record) {
  constexpr std::size_t kLargeRecordMethods = 512;
  constexpr std::uint64_t kLargeRecordCodeBytes = 64 * 1024;
  constexpr std::uint32_t kExclusiveMethodCodeBytes = 128 * 1024;
  std::uint64_t code_bytes = 0;
  for (const auto& method : std::span(index.methods).subspan(record.first_method, record.method_count)) {
    if (!method.code) continue;
    const auto bytes = method.code->instruction_bytes;
    if (bytes >= kExclusiveMethodCodeBytes) return RecordAdmission::kExclusive;
    code_bytes += bytes;
  }
  return record.method_count >= kLargeRecordMethods || code_bytes >= kLargeRecordCodeBytes ?
      RecordAdmission::kStaggered : RecordAdmission::kOrdinary;
}
int Export(const std::filesystem::path& input,
           const std::filesystem::path& output, SourceMode mode, source::SourceContract contract,
           const tools::ProcessLimit& limit, bool debug_artifacts, Shard shard,
           std::optional<abc::EntityOffset> performance_method, unsigned requested_workers, bool performance_summary,
           abc::BundleDescriptor bundle_descriptor, const source::HostOperationBindings* host) {
  const auto started = ExportClock::now();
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
  // The measured shared-input configuration in big-abc-time-audit.md.
  // This bounds an optional cache once per file. Larger inputs still stream.
  constexpr std::size_t kSharedInputBytes = 128 * 1024 * 1024;
  if (const auto error = (*owned)->PrepareSnapshot(kSharedInputBytes))
    return Fail(*error == corpus::FileError::kChanged ? ExportError::kChanged : ExportError::kRead);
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
  const auto indexed = abc::BuildMetadataIndex(file, *header, {});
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
  const auto bundle_entry = (emit_source || debug_artifacts) && *packaging == abc::FilePackaging::kBundle ?
      std::optional{source::BundleSourceEntry::Find(*index)} : std::nullopt;
  // Process-level faults are observed out of band, never inferred from how a
  // stage folded its typed error (S3): a sticky real allocation failure, a
  // sticky input read failure, or an input change. They are rechecked around
  // every record and whole-file index, including early-ending branches.
  const auto process_failed = [&](std::uint32_t entity) -> std::optional<int> {
    PollProcessMemory(std::chrono::steady_clock::now());
    if (tools::AllocationFailureObserved()) {
      tools::WriteExportDiagnostic({{"allocation_failure", true}, {"entity", entity}});
      return Fail(ExportError::kRecord, entity);
    }
    if (file.ReadFailed()) return Fail(ExportError::kRead, entity);
    if (file.CheckUnchanged()) return Fail(ExportError::kChanged, entity);
    return std::nullopt;
  };
  const auto bundle_owner = bundle_entry ? bundle_entry->owner() : std::nullopt;
  std::optional<source::RecordModuleResult> bundle_context;
  if (bundle_owner) {
    const auto record = std::lower_bound(index->records.begin(), index->records.end(), *bundle_owner,
        [](const auto& record, auto offset) { return record.offset < offset; });
    if (record != index->records.end() && record->offset == *bundle_owner)
      bundle_context = source::ReadRecordModuleContext(file, *header, *index, *record, *packaging,
          {}, &*bundle_entry, bundle_descriptor);
    if (const auto code = process_failed(bundle_owner->value)) return *code;
  }
  const abc::RecordAttributes auxiliary_bundle_attributes{};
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
    // Discovery is shared only during setup. Each owner still expands its
    // literals, resolves targets and publishes independently. An unavailable
    // census leaves the owners' existing typed diagnostics in charge.
    const auto scanned = analysis::CreationSiteInstructions::Collect(file, *header, *index);
    const auto* instructions = scanned ? &*scanned : nullptr;
    auto indexed_functions = analysis::FunctionCreationSites::Build(file, *header, *index, *lookup, {}, instructions);
    if (auto* ready = std::get_if<analysis::FunctionCreationSites>(&indexed_functions)) {
      functions = std::move(*ready);
    } else if (const auto code = index_failure(std::get<analysis::FunctionSiteFailure>(indexed_functions).error)) {
      return *code;
    }
    if (!file_failure) {
      auto indexed_classes = analysis::ClassMethodSites::Build(file, *header, *index, *lookup, {}, instructions);
      if (auto* ready = std::get_if<analysis::ClassMethodSites>(&indexed_classes)) {
        classes = std::move(*ready);
      } else if (const auto code = index_failure(std::get<analysis::ClassSiteFailure>(indexed_classes).error)) {
        return *code;
      }
    }
  }
  // Source paths are planned per record: a record with unusable identity
  // evidence, an encoding limit or a case-folded collision gets its own typed
  // failure; allocation failure is file-wide (S3).
  std::vector<structure::RecordSourcePath> source_paths;
  if (emit_source) {
    // Plan the shared file namespace once, before starting record workers.
    auto planned = structure::PlanRecordSourcePathSet(file, *header, *index, bundle_owner);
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
  std::ofstream manifest;
  if (debug_artifacts) {
    manifest.open(tree.path / "manifest.json", std::ios::binary);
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
  }
  const auto setup_ns = ElapsedNs(started);
  PhaseTotals phases;
  std::size_t source_bytes = 0;
  struct SelectedRecord {
    std::size_t index;
    RecordAdmission admission = RecordAdmission::kOrdinary;
  };
  std::vector<SelectedRecord> selected;
  for (std::size_t i = shard.index; i < index->records.size();) {
    if (shard.entities.empty() || std::binary_search(shard.entities.begin(), shard.entities.end(),
                                                     index->records[i].offset.value))
      selected.push_back({i});
    if (index->records.size() - i <= shard.count) break;
    i += shard.count;
  }
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(requested_workers, selected.size()));
  std::vector<std::size_t> exclusive;
  if (workers > 1 && emit_source && !file_failure && !source_paths.empty()) {
    for (std::size_t ordinal = 0; ordinal < selected.size(); ++ordinal) {
      auto& selection = selected[ordinal];
      const auto& record = index->records[selection.index];
      if (!std::holds_alternative<structure::RecordPath>(source_paths[selection.index]) ||
          (bundle_context && bundle_owner != record.offset)) continue;
      selection.admission = ClassifyRecordAdmission(*index, record);
      if (selection.admission == RecordAdmission::kExclusive) exclusive.push_back(ordinal);
    }
  }
  std::mutex large_record_gate;
  auto prepare = [&](std::size_t ordinal) -> PreparedRecord {
    const auto [i, admission] = selected[ordinal];
    const auto& record = index->records[i];
    if (!emit_source || file_failure || source_paths.empty() ||
        !std::holds_alternative<structure::RecordPath>(source_paths[i])) return std::monostate{};
    if (bundle_context && bundle_owner != record.offset) return std::monostate{};
    abc::MetadataReadWindow metadata(file);
    const auto local = bundle_context ? std::nullopt : std::optional{
        source::ReadRecordModuleContext(file, *header, *index, record, *packaging, {},
            bundle_entry ? &*bundle_entry : nullptr)};
    const auto& context = bundle_context ? *bundle_context : *local;
    if (const auto* failure = std::get_if<source::RecordModuleFailure>(&context)) return *failure;
    const auto& ready = std::get<source::RecordModuleContext>(context);
    const auto module = ready.ForOwner(file, record.offset);
    const auto* attributes = ready.Attributes(file, record.offset);
    const bool common_js = attributes && attributes->common_js.value_or(false);
    SourceLanguage language = common_js ? SourceLanguage::kCommonJs : SourceLanguage::kModule;
    if (!module && !common_js) {
      const bool script = source::GlobalScripts(identity.contract) &&
          record.first_method <= index->methods.size() &&
          record.method_count <= index->methods.size() - record.first_method &&
          std::any_of(index->methods.begin() + record.first_method,
                      index->methods.begin() + record.first_method + record.method_count,
                      [](const auto& method) { return method.name == abc::kDefaultEntryMethod; });
      if (!script) return std::monostate{};
      language = SourceLanguage::kScript;
    }
    if (module && std::find(module->request_phases.begin(), module->request_phases.end(),
                            abc::ModuleRequestPhase::kLazy) != module->request_phases.end())
      language = SourceLanguage::kArkTs;
    MethodPerformanceReport performance;
    std::unique_ptr<PhaseTotals> record_phases;
    std::optional<source::MethodPerformanceSession> session;
    if (performance_record == record.offset)
      session.emplace(*performance_method, MethodPerformanceReport::Collect, &performance);
    else if (performance_summary) {
      record_phases = std::make_unique<PhaseTotals>();
      session.emplace(std::nullopt, PhaseTotals::Collect, record_phases.get());
    }
    const auto positions = debug_artifacts ? source::RecordPositionOutput::kInclude
                                           : source::RecordPositionOutput::kOmit;
    auto result = [&] {
      std::unique_lock lock(large_record_gate, std::defer_lock);
      if (admission == RecordAdmission::kStaggered) lock.lock();
      return source::BuildRecordSource(file, *header, *index, *lookup, record, ready, *roles, identity,
          functions ? &*functions : nullptr, classes ? &*classes : nullptr, nullptr, tools::ReportSlowMethod,
          host, source::RecordSourceMode::kVerified, positions);
    }();
    session.reset();
    if (auto* printed = std::get_if<source::PrintedSource>(&result)) {
      if (printed->arkts) language = SourceLanguage::kArkTs;
      if (!debug_artifacts) {
        // The production writer owns only the payload and its completion status.
        // Position maps and recovery evidence have no consumer in this mode.
        source::PrintedSource output_only;
        output_only.text = std::move(printed->text);
        output_only.incomplete = printed->incomplete;
        output_only.approximate = printed->approximate;
        *printed = std::move(output_only);
      }
    }
    return RecoveredProgram{language, std::move(result), std::move(performance), std::move(record_phases)};
  };
  auto charge = [&](const PreparedRecord& prepared) -> std::size_t {
    const auto* program = std::get_if<RecoveredProgram>(&prepared);
    if (!program) return 0;
    const auto* printed = std::get_if<source::PrintedSource>(&program->result);
    // Diagnostic maps, refusal evidence and traces transfer directly at their
    // turn. Their nested allocations never enter speculative read-ahead.
    if (debug_artifacts || !printed || !program->performance.samples.empty())
      return tools::kQueuedSourceBytes + 1;
    return printed->text.AllocatedBytes();
  };
  structure::RecordCounts totals;
  std::size_t written = 0, incomplete = 0, approximate = 0, skipped = 0;
  tools::ManifestRows rows(manifest);
  // Archive paths include the entity ID. Source paths already passed file-wide
  // collision checks. Only the manifest needs to preserve input order.
  const bool reorder = debug_artifacts && emit_source && workers > 1;
  if (reorder && !rows.Reorder(tree.path, selected.size())) return Fail(ExportError::kOutput);
  auto write = [&](std::size_t ordinal, const PreparedRecord& prepared) {
    const auto record_index = selected[ordinal].index;
    const auto& record = index->records[record_index];
    if (const auto code = process_failed(record.offset.value)) return *code;
    nlohmann::json record_manifest{{"entity", record.offset.value}};
    if (debug_artifacts) {
      const auto planned = structure::PlanRecordPath(record);
      const auto* path = std::get_if<structure::RecordPath>(&planned);
      if (!path) {
        // No per-record files can be named: list the record with its typed
        // path failure and continue with the others (S3).
        nlohmann::json failed{{"entity", record.offset.value},
            {"structure_failure", {{"domain", source::FailureDomain<structure::PathError>()},
                                   {"value", static_cast<unsigned>(std::get<structure::PathError>(planned))}}}};
        return rows.Append(ordinal, failed) ? EXIT_SUCCESS : Fail(ExportError::kOutput, record.offset.value);
      }
      const auto stem = std::filesystem::path("records") / path->stem;
      std::filesystem::create_directories((tree.path / stem).parent_path());
      const auto metadata_path = stem.string() + ".record.json";
      const auto declaration_path = stem.string() + ".d.ts";
      std::ofstream metadata(tree.path / metadata_path, std::ios::binary);
      std::ofstream declarations(tree.path / declaration_path, std::ios::binary);
      if (!metadata || !declarations)
        return Fail(ExportError::kOutput, record.offset.value);
      std::optional<structure::RecordModuleStructure> resolved_module;
      if (bundle_context) {
        if (bundle_owner != record.offset) {
          resolved_module.emplace(auxiliary_bundle_attributes);
        } else if (const auto* context = std::get_if<source::RecordModuleContext>(&*bundle_context)) {
          resolved_module.emplace(*context->Attributes(file, record.offset),
              context->ForOwner(file, record.offset).get());
        }
      }
      const auto result =
          structure::WriteRecordStructure(file, *header, *index, *lookup, record,
              *packaging, metadata, declarations, resolved_module ? &*resolved_module : nullptr);
      const auto* counts = std::get_if<structure::RecordCounts>(&result);
      if (!counts) {
        const auto& failure = std::get<structure::StructureFailure>(result);
        // Process-level faults and output write failures stop the export; any
        // other structural fault is this record's (S3).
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
          tools::WriteExportDiagnostic({{"structure_failure", typed}, {"entity", failure.entity.value}});
          return Fail(ExportError::kOutput, record.offset.value);
        }
        typed["entity"] = failure.entity.value;
        nlohmann::json failed{{"entity", record.offset.value}, {"structure_failure", typed}};
        return rows.Append(ordinal, failed) ? EXIT_SUCCESS : Fail(ExportError::kOutput, record.offset.value);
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
      record_manifest["metadata"] = metadata_path;
      record_manifest["declarations"] = declaration_path;
    }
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
        if (debug_artifacts) {
          if (!rows.Append(ordinal, record_manifest)) return Fail(ExportError::kOutput, record.offset.value);
        } else {
          ++skipped;
          tools::WriteExportDiagnostic(record_manifest);
        }
        if (const auto code = process_failed(record.offset.value)) return *code;
        return EXIT_SUCCESS;
      }
      const auto source_stem = std::filesystem::path(debug_artifacts ? "sources" : "") / source_record_path->stem;
      auto source_path = source_stem.string() + ".mjs";
      record_manifest["planned_source"] = source_path;
      record_manifest["source_path_origin"] =
          static_cast<unsigned>(source_record_path->origin);
      if (file_failure) {
        record_manifest["source_status"] =
            static_cast<unsigned>(SourceStatus::kProgram);
        tools::DescribeRecordFailure(*file_failure, record_manifest);
      } else if (const auto* program = std::get_if<RecoveredProgram>(&prepared)) {
        const auto& built = program->result;
        if (program->phases) phases.Merge(*program->phases);
        switch (program->language) {
          case SourceLanguage::kModule: break;
          case SourceLanguage::kCommonJs:
            source_path = source_stem.string() + ".cjs";
            record_manifest["source_language"] = "javascript-commonjs";
            break;
          case SourceLanguage::kScript:
            source_path = source_stem.string() + ".js";
            record_manifest["source_language"] = "javascript-script";
            break;
          case SourceLanguage::kArkTs:
            source_path = source_stem.string() + ".ets";
            record_manifest["source_language"] = "arkts";
            break;
        }
        record_manifest["planned_source"] = source_path;
        if (performance_record == record.offset)
          program->performance.Write(identity, record.offset, *performance_method, built, workers);
        // Out-of-band process faults stop the export; folded error codes
        // and budgets do not.
        const bool process_fault = tools::AllocationFailureObserved() ||
                                   file.ReadFailed() || file.CheckUnchanged().has_value();
        if (tools::RecordFailureIsFatal(built, process_fault)) {
          // Typed diagnostic for the fatal record failure (S2).
          nlohmann::json failure;
          tools::DescribeRecordFailure(built, failure);
          tools::WriteExportDiagnostic({{"record_failure", failure},
                                      {"entity", record.offset.value}});
          return Fail(ExportError::kRecord, record.offset.value);
        }
        record_manifest["source_complete"] = false;
        record_manifest["executable"] = false;
        if (const auto* artifact = std::get_if<source::PrintedSource>(&built)) {
          if (debug_artifacts) tools::DescribeRecordFailure(built, record_manifest);
          std::filesystem::create_directories(
              (tree.path / source_stem).parent_path());
          std::ofstream program(tree.path / source_path, std::ios::binary);
          program << artifact->text;
          program.close();
          if (!program) return Fail(ExportError::kOutput, record.offset.value);
          source_bytes += artifact->text.size();
          const auto status = artifact->incomplete ? SourceStatus::kIncomplete :
              artifact->approximate ? SourceStatus::kApproximate : SourceStatus::kWritten;
          record_manifest["source_status"] = static_cast<unsigned>(status);
          record_manifest["source_complete"] = status == SourceStatus::kWritten;
          if (artifact->approximate) record_manifest["source_approximate"] = true;
          const auto* key = status == SourceStatus::kWritten ? "source" :
              status == SourceStatus::kApproximate ? "approximate_source" : "incomplete_source";
          record_manifest[key] = source_path;
          if (debug_artifacts) {
            const auto map_stem = std::filesystem::path("positions") / source_record_path->stem;
            if (!WritePositionMaps(tree.path, map_stem, record.offset, *artifact, record_manifest))
              return Fail(ExportError::kOutput, record.offset.value);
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
          }
        } else {
          record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kProgram);
          tools::DescribeRecordFailure(built, record_manifest);
        }
      } else if (const auto* failure = std::get_if<source::RecordModuleFailure>(&prepared)) {
        record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kModuleContext);
        tools::DescribeModuleContextFailure(*failure, record_manifest);
      } else {
        record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kNoModule);
      }
    }
    if (const auto code = process_failed(record.offset.value)) return *code;
    if (debug_artifacts) {
      if (!rows.Append(ordinal, record_manifest)) return Fail(ExportError::kOutput, record.offset.value);
    } else if (record_manifest.contains("source")) {
      ++written;
    } else if (record_manifest.contains("incomplete_source")) {
      ++incomplete;
    } else if (record_manifest.contains("approximate_source")) {
      ++approximate;
    } else {
      ++skipped;
      if (record.method_count) tools::WriteExportDiagnostic(record_manifest);
    }
    return EXIT_SUCCESS;
  };
  tools::RecordPipelineMetrics pipeline;
  const auto write_order = debug_artifacts && !reorder ? tools::RecordWriteOrder::kInput
                                           : tools::RecordWriteOrder::kCompletion;
  if (const auto status = tools::ExportRecordsWithExclusive(selected.size(), workers, exclusive,
          prepare, charge, write, performance_summary ? &pipeline : nullptr, write_order)) return status;
  if (const auto code = process_failed(0)) return *code;
  nlohmann::json counts{
      {"records", index->records.size()}, {"methods", totals.methods},
      {"record_fields", totals.fields},   {"module_requests", totals.requests},
      {"module_imports", totals.imports}, {"module_exports", totals.exports}};
  if (debug_artifacts) {
    if (!rows.Finish()) return Fail(ExportError::kOutput);
    manifest << "],\"counts\":" << counts << "}\n";
    manifest.close();
    if (!manifest) return Fail(ExportError::kOutput);
  } else {
    counts = {{"written", written}, {"incomplete", incomplete}, {"skipped", skipped}};
    if (approximate) counts["approximate"] = approximate;
  }
  if (file.CheckUnchanged()) return Fail(ExportError::kChanged);
  // Validate all report text before publishing; a non-UTF-8 Linux path must
  // not turn a successfully published tree into a reported serialization error.
  auto report_fields = nlohmann::json{
      {"output", output.string()},
      {"counts", counts}, {"workers", workers}};
  if (performance_summary) {
    report_fields["performance"] = {{"sha256", Hex(hash->sha256)},
        {"workers", workers}, {"setup_wall_ns", setup_ns}, {"export_wall_ns", ElapsedNs(started)},
        {"source_bytes", source_bytes}, {"phases", phases.Report()},
        {"worker_window_wait_ns", pipeline.worker_window_wait_ns},
        {"worker_output_wait_ns", pipeline.worker_output_wait_ns},
        {"writer_input_wait_ns", pipeline.writer_input_wait_ns}, {"writer_work_ns", pipeline.writer_work_ns},
        {"peak_output_bytes", pipeline.peak_output_bytes}};
  }
  tools::ReportProcessMemory(report_fields, limit);
  const auto report = report_fields.dump();
  CheckProcessMemory();
  if (!tree.Publish(output)) return Fail(ExportError::kDestination);
  std::cout << report << '\n';
  return EXIT_SUCCESS;
}
}  // namespace
int main(int argc, char** argv) {
  const auto* debug_env = std::getenv("ABCD_DEBUG_ARTIFACTS");
  bool debug_artifacts = debug_env && std::string_view(debug_env) == "1";
  SourceMode mode = SourceMode::kNone;
  unsigned modes = 0, source = 0;
  const auto removed = tools::FindRemovedSourceOption(argc, argv);
  bool valid = argc >= 3 && !removed;
  std::optional<unsigned> requested_workers;
  std::optional<IteratorBindingNames> iterator_binding_names;
  Shard shard;
  abc::BundleDescriptor bundle_descriptor;
  std::optional<abc::EntityOffset> performance_method;
  unsigned shards = 0;
  bool performance_summary = false;
  for (int i = 3; valid && i < argc; ++i) {
    const std::string_view option{argv[i]};
    if (option == "--workers" && i + 1 < argc && !requested_workers) {
      const std::string_view value{argv[++i]};
      unsigned count = 0;
      const auto end = value.data() + value.size();
      const auto parsed = std::from_chars(value.data(), end, count);
      valid = parsed.ec == std::errc{} && parsed.ptr == end && count && count <= tools::kMaxRecordWorkers;
      if (valid) requested_workers = count;
      continue;
    }
    if (option == "--debug-artifacts") {
      debug_artifacts = true;
      mode = SourceMode::kValueTree;
      continue;
    }
    if (option == "--language-source") { ++source; continue; }
    if (option == "--host-iterator-bindings" && argc - i > 3 && !iterator_binding_names) {
      const auto name = [](std::string_view text) {
        return std::u16string(text.begin(), text.end());
      };
      iterator_binding_names = IteratorBindingNames{
          name(argv[++i]), name(argv[++i]), name(argv[++i])};
      // The caller certifies the destination's immutable Ark operations.
      // Validate spellings here and leave scope checks to source recovery.
      const auto bindings = iterator_binding_names->Bindings();
      source::GlobalScope scope{.iterator_bindings = &bindings.iterator,
                               .receiver_call_binding = &bindings.receiver_call};
      const auto available = source::AvailableHostOperations(&scope);
      valid = available.Contains(source::HostOperation::kAcquireIterator) &&
              available.Contains(source::HostOperation::kCheckObject) &&
              available.Contains(source::HostOperation::kCallReceiver);
      continue;
    }
    if (std::holds_alternative<std::monostate>(bundle_descriptor)) {
      if (option == "--bundle-anonymous-buffer") {
        bundle_descriptor = abc::AnonymousBundleBuffer{};
        continue;
      }
      if (option == "--bundle-descriptor" && i + 1 < argc) {
        const std::string_view descriptor{argv[++i]};
        valid = !descriptor.empty();
        bundle_descriptor = descriptor;
        continue;
      }
    }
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
    if (option == "--performance-summary" && !performance_summary) {
      performance_summary = true;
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
    ++modes;
    if (option == "--value-source") mode = SourceMode::kValueTree;
    else valid = false;
  }
  if (!debug_artifacts) mode = SourceMode::kValueTree;
  if (!valid || modes > 1 || source > 1 || shards > 1 ||
      (performance_summary && performance_method) ||
      ((source || performance_method || performance_summary) && mode != SourceMode::kValueTree)) {
    std::cerr << "usage: abcd INPUT.abc OUTPUT_DIR [--debug-artifacts] [--value-source [--language-source]] [--workers 1..8] [--shard K/N] [--entities FILE] [--performance-method ID | --performance-summary] [--bundle-descriptor VALUE | --bundle-anonymous-buffer] [--host-iterator-bindings ACQUIRE CHECK_OBJECT CALL_RECEIVER]\n"
                 "  default export writes source files only; --debug-artifacts enables structure, manifest and maps; --language-source is an alias\n";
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
    const auto workers = requested_workers.value_or(std::clamp(std::thread::hardware_concurrency(),
                                                               1u, tools::kMaxRecordWorkers));
    const auto host = iterator_binding_names ? std::optional{iterator_binding_names->Bindings()}
                                             : std::nullopt;
    return Export(argv[1], argv[2], mode, contract, limit, debug_artifacts, shard, performance_method, workers,
        performance_summary, bundle_descriptor, host ? &*host : nullptr);
  } catch (const abcd::ProcessMemoryFailure& error) {
    tools::WriteExportDiagnostic({{"process_memory_bytes", error.peak.value_or(0)},
                                  {"limit_bytes", tools::kProcessMemoryBytes}});
    return Fail(ExportError::kProcessMemory);
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
