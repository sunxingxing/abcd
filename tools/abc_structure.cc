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
#include "record_source_cache.h"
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
enum class ResultFormat { kText, kJson, kLegacyJson };
constexpr int kIncompleteExport = 3;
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
std::string PathText(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return {reinterpret_cast<const char*>(text.data()), text.size()};
}
std::ostream& WritePath(std::ostream& out, const std::filesystem::path& path) {
#if defined(_WIN32)
  const auto console = GetStdHandle(&out == &std::cout ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
  DWORD mode = 0;
  if (GetConsoleMode(console, &mode)) {
    // Console paths are UTF-16. Redirected output keeps the UTF-8 CLI format.
    out.flush();
    const auto& text = path.native();
    DWORD written = 0;
    if (WriteConsoleW(console, text.data(), static_cast<DWORD>(text.size()), &written, nullptr))
      return out;
  }
#endif
  return out << PathText(path);
}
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
using tools::SourceLanguage;
struct RecoveredProgram {
  SourceLanguage language;
  source::RecordSourceResult result;
  MethodPerformanceReport performance;
  std::unique_ptr<PhaseTotals> phases;
  bool from_cache = false;
  std::int64_t recovery_ns = 0;
  std::int64_t admission_wait_ns = 0;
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

std::string_view AdmissionName(RecordAdmission admission) {
  switch (admission) {
    case RecordAdmission::kOrdinary: return "ordinary";
    case RecordAdmission::kStaggered: return "staggered";
    case RecordAdmission::kExclusive: return "exclusive";
  }
  std::terminate();
}

struct RecordTiming {
  abc::EntityOffset entity;
  std::string_view source_stem;
  std::uint32_t methods = 0;
  RecordAdmission admission = RecordAdmission::kOrdinary;
  std::int64_t recovery_ns = 0;
  std::int64_t admission_wait_ns = 0;
};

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
           abc::BundleDescriptor bundle_descriptor, const source::HostOperationBindings* host,
           ResultFormat format, bool require_complete) {
  const auto started = ExportClock::now();
  // The value-tree route is the only source route; without it only record
  // structure and declarations are exported.
  const bool emit_source = mode == SourceMode::kValueTree;
  if (output.filename().empty() ||
      std::filesystem::exists(std::filesystem::symlink_status(output))) {
    if (format == ResultFormat::kText)
      WritePath(std::cerr << "abcd: choose a new output directory with -o (requested ", output) << ")\n";
    return Fail(ExportError::kDestination);
  }
  auto opened = corpus::AbcFile::Open(input);
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) {
    if (format == ResultFormat::kText)
      WritePath(std::cerr << "abcd: cannot open input ", input) << '\n';
    return Fail(ExportError::kOpen);
  }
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
  if (!detection || detection->kind != corpus::SampleKind::kDynamic) {
    if (format == ResultFormat::kText)
      std::cerr << "abcd: expected a supported dynamic ABC; check the file with 'abcd inspect'\n";
    return Fail(ExportError::kKind);
  }
  const auto parsed = abc::ParseHeader(
      std::span(hash->prefix).first(hash->prefix_size), hash->size);
  const auto* header = std::get_if<abc::Header>(&parsed);
  if (!header || header->checksum != hash->adler32)
    return Fail(ExportError::kHeader);
  // Bind each record invocation to this input. The entry reports its actual
  // recovery result; the batch layer does not fabricate route refusals.
  auto identity = source::MakeRouteInputIdentity(*hash, *header);
  identity.contract = contract;
  // Debug maps and profiler samples are products of a live recovery. Host
  // bindings and bundle overrides require their own cache recipe.
  const auto source_cache = emit_source && format != ResultFormat::kLegacyJson && !debug_artifacts &&
      !performance_summary && !performance_method && !host && std::holds_alternative<std::monostate>(bundle_descriptor)
      ? tools::RecordSourceCache::Open(hash->sha256) : std::nullopt;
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
    // Discover roles, functions and classes in one instruction traversal.
    // The consumers own target/literal checks and fall back to their existing
    // scans when a complete census could not be retained.
    const auto scanned = analysis::CreationSiteInstructions::Collect(file, *header, *index);
    const auto* instructions = scanned ? &*scanned : nullptr;
    auto built = analysis::MethodRoleIndex::Build(file, *header, *index, *lookup, {}, instructions);
    if (auto* ready = std::get_if<analysis::MethodRoleIndex>(&built)) {
      roles.emplace(std::move(*ready));
    } else if (const auto code = index_failure(std::get<analysis::MethodRoleFailure>(built).error)) {
      return *code;
    }
    if (!file_failure) {
      auto indexed_functions = analysis::FunctionCreationSites::Build(file, *header, *index, *lookup, {}, instructions);
      if (auto* ready = std::get_if<analysis::FunctionCreationSites>(&indexed_functions)) {
        functions = std::move(*ready);
      } else if (const auto code = index_failure(std::get<analysis::FunctionSiteFailure>(indexed_functions).error)) {
        return *code;
      }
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
    if (source_cache) {
      if (auto cached = source_cache->Load(record.offset)) {
        source::PrintedSource printed;
        printed.text = source::SourceText(std::move(cached->text));
        return RecoveredProgram{cached->language, std::move(printed), {}, nullptr, true};
      }
    }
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
    std::int64_t recovery_ns = 0, admission_wait_ns = 0;
    auto result = [&] {
      const auto waiting = performance_summary ? ExportClock::now() : ExportClock::time_point{};
      std::unique_lock lock(large_record_gate, std::defer_lock);
      if (admission == RecordAdmission::kStaggered) lock.lock();
      const auto recovering = performance_summary ? ExportClock::now() : ExportClock::time_point{};
      auto recovered = source::BuildRecordSource(file, *header, *index, *lookup, record, ready, *roles, identity,
          functions ? &*functions : nullptr, classes ? &*classes : nullptr, nullptr, tools::ReportSlowMethod,
          host, source::RecordSourceMode::kVerified, positions);
      if (performance_summary) {
        recovery_ns = ElapsedNs(recovering);
        if (admission == RecordAdmission::kStaggered)
          admission_wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(recovering - waiting).count();
      }
      return recovered;
    }();
    session.reset();
    if (auto* printed = std::get_if<source::PrintedSource>(&result)) {
      if (printed->arkts) language = SourceLanguage::kArkTs;
      if (source_cache && !printed->incomplete && !printed->approximate &&
          !tools::AllocationFailureObserved() && !file.ReadFailed() && !file.CheckUnchanged())
        source_cache->Store(record.offset, language, printed->text.View());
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
    return RecoveredProgram{language, std::move(result), std::move(performance), std::move(record_phases),
                            false, recovery_ns, admission_wait_ns};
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
  std::size_t written = 0, incomplete = 0, approximate = 0, structural_only = 0;
  std::size_t record_cache_hits = 0;
  constexpr std::size_t kSlowRecordCount = 12;
  std::array<RecordTiming, kSlowRecordCount> slow_records{};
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
    bool wrote_source = false;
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
        if (performance_summary) {
          const auto fastest = std::ranges::min_element(slow_records, {}, &RecordTiming::recovery_ns);
          if (program->recovery_ns > fastest->recovery_ns)
            *fastest = {record.offset, source_record_path->stem, record.method_count,
                        selected[ordinal].admission, program->recovery_ns, program->admission_wait_ns};
        }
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
          std::ofstream source_file(tree.path / source_path, std::ios::binary);
          source_file << artifact->text;
          source_file.close();
          if (!source_file) return Fail(ExportError::kOutput, record.offset.value);
          source_bytes += artifact->text.size();
          const auto status = artifact->incomplete ? SourceStatus::kIncomplete :
              artifact->approximate ? SourceStatus::kApproximate : SourceStatus::kWritten;
          wrote_source = true;
          if (status == SourceStatus::kIncomplete) ++incomplete;
          else if (status == SourceStatus::kApproximate) ++approximate;
          else {
            ++written;
            if (program->from_cache) ++record_cache_hits;
          }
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
        // A record without methods or a source owner is structure-only.
        // File, path, module and recovery failures take their own routes.
        if (!record.method_count) ++structural_only;
      }
    }
    if (const auto code = process_failed(record.offset.value)) return *code;
    if (debug_artifacts) {
      if (!rows.Append(ordinal, record_manifest)) return Fail(ExportError::kOutput, record.offset.value);
    } else if (!wrote_source && format != ResultFormat::kText && record.method_count) {
      tools::WriteExportDiagnostic(record_manifest);
    }
    return EXIT_SUCCESS;
  };
  tools::RecordPipelineMetrics pipeline;
  const auto write_order = debug_artifacts && !reorder ? tools::RecordWriteOrder::kInput
                                           : tools::RecordWriteOrder::kCompletion;
  if (const auto status = tools::ExportRecordsWithExclusive(selected.size(), workers, exclusive,
          prepare, charge, write, performance_summary ? &pipeline : nullptr, write_order)) return status;
  if (const auto code = process_failed(0)) return *code;
  const auto skipped = selected.size() - written - incomplete - approximate;
  const auto without_source = skipped - structural_only;
  // The named source command reports an empty recovery even when the caller
  // requested diagnostics. Preserve the existing positional export protocol.
  const bool empty_export = !written && !incomplete && !approximate && format != ResultFormat::kLegacyJson;
  const bool strict_failure = require_complete && (!written || incomplete || approximate || without_source);
  const bool publish = !empty_export || debug_artifacts;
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
      {"output", publish ? nlohmann::json(PathText(output)) : nlohmann::json(nullptr)},
      {"counts", counts}, {"workers", workers}};
  if (format == ResultFormat::kJson) {
    report_fields["recovery"] = {{"selected", selected.size()}, {"complete", written},
        {"incomplete", incomplete}, {"approximate", approximate},
        {"structural_only", structural_only}, {"without_source", without_source}};
    if (source_cache) report_fields["record_cache_hits"] = record_cache_hits;
  }
  if (performance_summary) {
    std::ranges::sort(slow_records, std::greater<>(), &RecordTiming::recovery_ns);
    auto timings = nlohmann::json::array();
    for (const auto& record : slow_records) {
      if (!record.recovery_ns) break;
      timings.push_back({{"entity", record.entity.value}, {"source_stem", record.source_stem},
          {"methods", record.methods}, {"admission", AdmissionName(record.admission)},
          {"recovery_wall_ns", record.recovery_ns}, {"admission_wait_ns", record.admission_wait_ns}});
    }
    report_fields["performance"] = {{"sha256", Hex(hash->sha256)},
        {"workers", workers}, {"setup_wall_ns", setup_ns}, {"export_wall_ns", ElapsedNs(started)},
        {"source_bytes", source_bytes}, {"phases", phases.Report()}, {"slow_records", std::move(timings)},
        {"exclusive_records", exclusive.size()},
        {"worker_window_wait_ns", pipeline.worker_window_wait_ns},
        {"worker_output_wait_ns", pipeline.worker_output_wait_ns},
        {"writer_input_wait_ns", pipeline.writer_input_wait_ns}, {"writer_work_ns", pipeline.writer_work_ns},
        {"peak_output_bytes", pipeline.peak_output_bytes}};
  }
  tools::ReportProcessMemory(report_fields, limit);
  const auto report = report_fields.dump();
  CheckProcessMemory();
  if (publish && !tree.Publish(output)) return Fail(ExportError::kDestination);
  if (format != ResultFormat::kText) {
    std::cout << report << '\n';
  } else {
    if (publish) WritePath(std::cout << "Output: ", output) << '\n';
    std::cout << "Records: " << written << " complete, " << incomplete << " incomplete, "
              << approximate << " approximate, " << structural_only << " structure-only, "
              << without_source << " without source (" << workers << " workers)\n";
    if (record_cache_hits) std::cout << "Reused " << record_cache_hits << " cached records.\n";
  }
  if (strict_failure || empty_export) {
    std::cerr << (strict_failure ? "abcd: --require-complete: " : "abcd: ");
    if (empty_export)
      std::cerr << (selected.empty() ? "no records were selected" : "no source files were recovered");
    else
      std::cerr << (!written ? "no complete source files were recovered" :
          "selected records include incomplete, approximate, or missing source");
    if (publish) WritePath(std::cerr << ". Output directory: ", output) << '\n';
    else std::cerr << ". No output directory was created.\n";
  }
  if (!debug_artifacts && (empty_export || (format == ResultFormat::kText &&
                                            (incomplete || approximate || without_source))))
    std::cerr << "For record details, export to a new directory with --debug-artifacts.\n";
  return strict_failure || empty_export ? kIncompleteExport : EXIT_SUCCESS;
}
enum class Command { kDecompile, kInspect };

std::optional<Command> ParseCommand(std::string_view name) {
  if (name == "d" || name == "decompile") return Command::kDecompile;
  if (name == "inspect") return Command::kInspect;
  return std::nullopt;
}

void PrintHelp(std::ostream& out, Command command) {
  if (command == Command::kInspect) {
    out << "usage: abcd inspect [--json] [--] <input.abc>\n\n"
           "Report the ABC kind, bytecode version, and file size.\n"
           "  --json      Print a machine-readable result\n"
           "  -h, --help  Show this help\n";
    return;
  }
  out << "usage: abcd decompile [options] <input.abc>\n\n"
         "Alias: abcd d\n"
         "Export recovered source. If no source is recovered, exit 3.\n"
         "Use --debug-artifacts to retain per-record diagnostics.\n\n"
         "Options\n"
         "  -o, --output <dir>   New output directory (default: <input-stem>.decompiled beside input)\n"
         "  -j, --workers <n>   Compute workers, 1 to 8 (default: auto, up to 8)\n"
         "      --json          Print a machine-readable result\n"
         "      --require-complete  Exit 3 if source recovery is incomplete or empty\n"
         "      --debug-artifacts   Also write a manifest, structure, and source maps\n"
         "  -h, --help          Show this help\n"
         "  --                  End option parsing\n\n"
         "Examples\n"
         "  abcd d app.abc\n"
         "  abcd d app.abc -o app-debug --debug-artifacts\n"
         "  abcd d app.abc -o app-source --json --require-complete\n\n"
         "Record selection and diagnostics\n"
         "  --entities <file>   Select record IDs, one decimal ID per line\n"
         "  --shard <k/n>       Export shard k of n, numbered from 0\n"
         "  --performance-summary       Include phase timings in the JSON result\n"
         "  --performance-method <id>   Trace one method and select its record\n\n"
         "Ark host context\n"
         "  --bundle-descriptor <name>   Set a bundle's module descriptor\n"
         "  --bundle-anonymous-buffer    Use the anonymous bundle module descriptor\n"
         "  --host-iterator-bindings <acquire> <check-object> <call-receiver>\n"
         "                                  Use immutable Ark host iterator bindings\n";
}

void PrintHelp(std::ostream& out) {
  out << "abcd - decompile HarmonyOS ABC bytecode\n\n"
         "usage: abcd <command> [options]\n\n"
         "Commands\n"
         "  d, decompile    Export recovered source files\n"
         "  inspect         Identify an ABC file and report its version\n"
         "  help [command]  Show help for abcd or a command\n\n"
         "Options\n"
         "  -h, --help      Show this help\n"
         "  -V, --version   Show the build revision\n\n"
         "Decompile command\n";
  PrintHelp(out, Command::kDecompile);
  out << "\nInspect command\n";
  PrintHelp(out, Command::kInspect);
}

template<class Integer>
bool ParseUnsigned(std::string_view value, Integer& result) {
  if (value.empty()) return false;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, result);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

std::filesystem::path ArgPath(std::string_view value) {
#if defined(_WIN32)
  return std::filesystem::path(std::u8string(value.begin(), value.end()));
#else
  return std::filesystem::path(value);
#endif
}

int Inspect(const std::filesystem::path& input, ResultFormat format, const tools::ProcessLimit& limit) {
  const auto opened = corpus::AbcFile::Open(input);
  const auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) {
    WritePath(std::cerr << "abcd: cannot open input ", input) << '\n';
    return Fail(ExportError::kOpen);
  }
  const auto fingerprint = (*owned)->Fingerprint();
  const auto* hash = std::get_if<corpus::FileFingerprint>(&fingerprint);
  if (!hash) return Fail(ExportError::kHash);
  const auto detected = corpus::DetectAbc(**owned, *hash);
  const auto* detection = std::get_if<corpus::Detection>(&detected);
  if (!detection) return Fail(ExportError::kRead);
  if ((*owned)->CheckUnchanged()) return Fail(ExportError::kChanged);
  std::string_view kind;
  switch (detection->kind) {
    case corpus::SampleKind::kDynamic: kind = "dynamic"; break;
    case corpus::SampleKind::kStatic: kind = "static"; break;
    case corpus::SampleKind::kUnknown: kind = "unknown"; break;
    case corpus::SampleKind::kInvalid: kind = "invalid"; break;
  }
  std::string version;
  if (detection->version) {
    for (const auto byte : detection->version->bytes) {
      if (!version.empty()) version += '.';
      version += std::to_string(byte);
    }
  }
  CheckProcessMemory();
  if (format == ResultFormat::kJson) {
    nlohmann::json report{{"input", PathText(input)}, {"kind", kind}, {"size_bytes", hash->size},
        {"abc_version", version.empty() ? nlohmann::json(nullptr) : nlohmann::json(version)}};
    tools::ReportProcessMemory(report, limit);
    std::cout << report.dump() << '\n';
  } else {
    WritePath(std::cout << "Input: ", input) << '\n' << "Kind: " << kind << '\n'
              << "ABC version: " << (version.empty() ? "unknown" : version) << '\n'
              << "Size: " << hash->size << " bytes\n";
  }
  return detection->kind == corpus::SampleKind::kInvalid ? EXIT_FAILURE : EXIT_SUCCESS;
}

int Run(std::span<const std::string_view> args) {
  if (args.empty() || args.front() == "--help" || args.front() == "-h" ||
      (args.front() == "help" && args.size() == 1)) {
    PrintHelp(std::cout);
    return EXIT_SUCCESS;
  }
  if (args.size() == 1 && (args.front() == "--version" || args.front() == "-V")) {
    std::cout << "abcd " ABCD_BUILD_REVISION "\n";
    return EXIT_SUCCESS;
  }
  const auto cli_error = [&](std::string_view message, bool legacy = false,
      std::optional<Command> command = {},
      std::optional<tools::RemovedSourceOption> removed = {}) {
    std::cerr << "abcd: " << message << '\n';
    if (removed) tools::ReportRemovedSourceOption(std::cerr, *removed);
    if (legacy) {
      PrintHelp(std::cerr, Command::kDecompile);
      return Fail(ExportError::kArguments);
    }
    if (command == Command::kDecompile) std::cerr << "See 'abcd decompile --help'.\n";
    else if (command == Command::kInspect) std::cerr << "See 'abcd inspect --help'.\n";
    else std::cerr << "See 'abcd --help'.\n";
    return 2;
  };
  if (args.front() == "help") {
    const auto command = args.size() == 2 ? ParseCommand(args[1]) : std::nullopt;
    if (!command) return cli_error("expected 'help', 'help d', 'help decompile', or 'help inspect'");
    PrintHelp(std::cout, *command);
    return EXIT_SUCCESS;
  }
  const auto named_command = ParseCommand(args.front());
  const bool legacy = !named_command;
  const auto command = named_command.value_or(Command::kDecompile);
  const bool inspect = command == Command::kInspect;
  if (!legacy) args = args.subspan(1);

  const auto json_format = legacy ? ResultFormat::kLegacyJson : ResultFormat::kJson;
  auto format = legacy ? json_format : ResultFormat::kText;
  const auto* debug_env = std::getenv("ABCD_DEBUG_ARTIFACTS");
  bool debug_artifacts = debug_env && std::string_view(debug_env) == "1";
  auto mode = legacy && debug_artifacts ? SourceMode::kNone : SourceMode::kValueTree;
  std::optional<std::filesystem::path> input, output;
  std::optional<unsigned> requested_workers;
  std::optional<IteratorBindingNames> iterator_binding_names;
  std::optional<abc::EntityOffset> performance_method;
  bool performance_summary = false, paths_only = false, shard_set = false;
  bool require_complete = false;
  bool value_source = false, language_source = false;
  Shard shard;
  abc::BundleDescriptor bundle_descriptor;
  const auto error = [&](std::string_view message) { return cli_error(message, legacy, command); };
  for (std::size_t i = 0; i < args.size(); ++i) {
    const auto token = args[i];
    if (!paths_only && token == "--") { paths_only = true; continue; }
    if (paths_only || !token.starts_with('-')) {
      if (!input && !token.empty()) input = ArgPath(token);
      else if (legacy && !output && !token.empty()) output = ArgPath(token);
      else return error("unexpected path '" + std::string(token) + "'");
      continue;
    }

    const auto equals = token.starts_with("--") ? token.find('=') : std::string_view::npos;
    const bool short_value = token.size() > 2 && (token.starts_with("-o") || token.starts_with("-j"));
    const auto option = token.substr(0, short_value ? 2 : equals);
    const auto value = [&]() -> std::string_view {
      if (short_value) return token.substr(2);
      if (equals != std::string_view::npos) return token.substr(equals + 1);
      if (i + 1 == args.size() || args[i + 1].starts_with('-')) return {};
      return args[++i];
    };
    const bool takes_no_value = !short_value && equals == std::string_view::npos;
    if (takes_no_value && (option == "--help" || option == "-h")) {
      PrintHelp(std::cout, command);
      return EXIT_SUCCESS;
    }
    if (takes_no_value && option == "--json") { format = json_format; continue; }
    if (const auto removed = tools::ClassifyRemovedSourceOption(option))
      return cli_error("option '" + std::string(option) + "' has been removed", legacy, command, removed);
    if (inspect) return error("unknown option '" + std::string(token) + "'");
    if (option == "--output" || option == "-o") {
      if (output) return error("output directory was specified twice");
      const auto name = value();
      if (name.empty()) return error("--output requires a directory");
      output = ArgPath(name);
      if (output->filename().empty() && output->has_relative_path())
        *output = output->parent_path();
    } else if (option == "--workers" || option == "-j") {
      unsigned count = 0;
      if (requested_workers) return error("worker count was specified twice");
      if (!ParseUnsigned(value(), count) || !count || count > tools::kMaxRecordWorkers)
        return error("--workers requires an integer from 1 to 8");
      requested_workers = count;
    } else if (takes_no_value && option == "--debug-artifacts") {
      debug_artifacts = true;
      mode = SourceMode::kValueTree;
    } else if (takes_no_value && option == "--require-complete") {
      require_complete = true;
    } else if (takes_no_value && option == "--value-source") {
      if (value_source) return error("--value-source was specified twice");
      value_source = true;
      mode = SourceMode::kValueTree;
    } else if (takes_no_value && option == "--language-source") {
      if (language_source) return error("--language-source was specified twice");
      language_source = true;
    } else if (option == "--shard") {
      if (shard_set) return error("--shard was specified twice");
      const auto slice = value();
      const auto slash = slice.find('/');
      if (slash == std::string_view::npos ||
          !ParseUnsigned(slice.substr(0, slash), shard.index) ||
          !ParseUnsigned(slice.substr(slash + 1), shard.count) || !shard.count || shard.index >= shard.count)
        return error("--shard requires k/n with 0 <= k < n");
      shard_set = true;
    } else if (option == "--entities") {
      if (!shard.entities.empty()) return error("--entities was specified twice");
      const auto filename = value();
      if (filename.empty()) return error("--entities requires a record ID file");
      std::ifstream list{ArgPath(filename)};
      if (!list) return error("cannot read entity list '" + std::string(filename) + "'");
      for (std::string token; list >> token;) {
        std::uint32_t id = 0;
        if (!ParseUnsigned(token, id)) return error("invalid record ID '" + token + "' in --entities");
        shard.entities.push_back(id);
      }
      if (list.bad() || shard.entities.empty()) return error("--entities requires at least one record ID");
      std::sort(shard.entities.begin(), shard.entities.end());
    } else if (takes_no_value && option == "--performance-summary") {
      if (performance_summary || performance_method) return error("choose one performance option");
      performance_summary = true;
      format = json_format;
    } else if (option == "--performance-method") {
      if (performance_summary || performance_method) return error("choose one performance option");
      std::uint32_t id = 0;
      if (!ParseUnsigned(value(), id)) return error("--performance-method requires a decimal method ID");
      performance_method = abc::EntityOffset{id};
    } else if (takes_no_value && option == "--host-iterator-bindings") {
      if (iterator_binding_names || args.size() - i <= 3)
        return error("--host-iterator-bindings requires three names and may be given once");
      const auto name = [](std::string_view text) { return std::u16string(text.begin(), text.end()); };
      iterator_binding_names = IteratorBindingNames{name(args[i + 1]), name(args[i + 2]), name(args[i + 3])};
      i += 3;
      const auto bindings = iterator_binding_names->Bindings();
      source::GlobalScope scope{.iterator_bindings = &bindings.iterator,
                               .receiver_call_binding = &bindings.receiver_call};
      const auto available = source::AvailableHostOperations(&scope);
      if (!available.Contains(source::HostOperation::kAcquireIterator) ||
          !available.Contains(source::HostOperation::kCheckObject) ||
          !available.Contains(source::HostOperation::kCallReceiver))
        return error("--host-iterator-bindings requires valid binding names");
    } else if (option == "--bundle-descriptor" || (takes_no_value && option == "--bundle-anonymous-buffer")) {
      if (!std::holds_alternative<std::monostate>(bundle_descriptor))
        return error("choose one bundle descriptor option");
      if (option == "--bundle-anonymous-buffer") bundle_descriptor = abc::AnonymousBundleBuffer{};
      else {
        const auto descriptor = value();
        if (descriptor.empty()) return error("--bundle-descriptor requires a name");
        bundle_descriptor = descriptor;
      }
    } else {
      return error("unknown option '" + std::string(token) + "'");
    }
  }
  if (!input) return error("an input ABC file is required");
  if (!inspect && !output) {
    if (legacy) return error("an output directory is required");
    auto name = input->stem();
    name += ".decompiled";
    output = input->parent_path() / name;
  }
  if ((language_source || performance_method || performance_summary) && mode != SourceMode::kValueTree)
    return error("this option requires source export; add --value-source");

  tools::InstallAllocationFailureMonitor();
  const auto limit = tools::EstablishProcessLimit();
  if (!tools::ProcessLimitAcceptable(limit)) {
    tools::ReportLimitFailure(std::cerr, limit);
    return EXIT_FAILURE;
  }
  try {
    if (inspect) return Inspect(*input, format, limit);
    const auto workers = requested_workers.value_or(std::clamp(std::thread::hardware_concurrency(),
                                                               1u, tools::kMaxRecordWorkers));
    const auto host = iterator_binding_names ? std::optional{iterator_binding_names->Bindings()}
                                             : std::nullopt;
    return Export(*input, *output, mode, source::kSourceContract, limit, debug_artifacts, std::move(shard),
        performance_method, workers, performance_summary, bundle_descriptor, host ? &*host : nullptr,
        format, require_complete);
  } catch (const abcd::ProcessMemoryFailure& error) {
    tools::WriteExportDiagnostic({{"process_memory_bytes", error.peak.value_or(0)},
                                  {"limit_bytes", tools::kProcessMemoryBytes}});
    return Fail(ExportError::kProcessMemory);
  }
}
}  // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
  try {
    std::vector<std::string_view> args;
    args.reserve(argc);
#if defined(_WIN32)
    std::vector<std::string> storage;
    storage.reserve(argc);
    for (int i = 1; i < argc; ++i) {
      const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, nullptr, 0, nullptr, nullptr);
      if (!needed) {
        std::cerr << "abcd: invalid Unicode command-line argument\n";
        return 2;
      }
      std::string text(static_cast<std::size_t>(needed), '\0');
      if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1,
          text.data(), needed, nullptr, nullptr)) return 2;
      text.pop_back();
      storage.push_back(std::move(text));
      args.emplace_back(storage.back());
    }
#else
    for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
#endif
    return Run(args);
  } catch (const std::exception& error) {
    std::cerr << "abcd: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
}
