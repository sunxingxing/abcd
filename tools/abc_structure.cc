// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#if defined(_WIN32)
#include "../src/corpus/windows_file.h"
#else
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#endif

#include "file_identity.h"
#include "native_export.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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
#include "abcd/abc/byte_reader.h"
#include "abcd/source/global_reference.h"
#include "abcd/source/record_module_context.h"
#include "abcd/source/record_program.h"
#include "abcd/source/record_source.h"
#include "abcd/analysis/method_roles.h"
#include "abcd/source/source_route.h"
#include "abcd/structure/record_path.h"
#include "abcd/structure/record_writer.h"
#include "abcd/structure/source_details.h"
#include "process_limit.h"
#include "record_manifest.h"
#include "record_pipeline.h"
#include "source_writer.h"
#include "record_source_cache.h"
#include "source_cli_options.h"
#include "export_directory.h"
#include "record_failure_json.h"
#include "source_header.h"
#include "../src/source/method_performance.h"
#include "../src/source/record_context.h"
#include "../src/source/patch_module.h"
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
constexpr std::string_view kBundleModuleNote =
    "\n/* 近似恢复 (APPROXIMATE): Bundle source assumes the loader selects the module. "
    "The runtime descriptor is unknown. */\n";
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
using tools::Hex;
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
    std::uint64_t method_wall_ns = 0;
    for (const auto& event : samples) {
      if (event.phase == source::MethodPhase::kMethod) method_wall_ns += event.wall_ns;
      nlohmann::json row = {{"phase", PhaseName(event.phase)},
        {"caller", event.caller ? nlohmann::json(PhaseName(*event.caller)) : nlohmann::json(nullptr)},
        {"wall_ns", event.wall_ns}, {"exclusive_wall_ns", event.exclusive_wall_ns},
        {"cpu_ns", optional(event.cpu_ns)}, {"exclusive_cpu_ns", optional(event.exclusive_cpu_ns)}};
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
    const auto outcome = printed ? (printed->incomplete ? "incomplete" :
        printed->approximate ? "approximate" : "complete") :
        "refused";
    tools::WriteExportDiagnostic({{"method_performance", method.value}, {"record", record.value},
        {"source_status", outcome}, {"sha256", Hex(identity.file_hash)},
        {"profile", static_cast<unsigned>(identity.profile)}, {"contract", static_cast<unsigned>(identity.contract)},
        {"workers", workers}, {"method_wall_ns", method_wall_ns}, {"dropped", dropped}, {"samples", rows}});
  }
};
// One per export, created before workers start. AbcFile already owns the
// mapped snapshot, constant pool and decoded bodies. Never clone those caches
// into a record or a worker. The lookup uses the same immutable method table.
struct ABCContext {
  const std::unique_ptr<corpus::AbcFile> input;
  const abc::Header header;
  abc::AnnotationIndex annotations;
  const abc::MetadataResult metadata;
  using Lookup = std::variant<abc::MethodLookup, abc::MethodLookupError>;
  const std::optional<Lookup> methods;
  std::optional<analysis::MethodRoleIndex> roles;
  std::optional<analysis::FunctionCreationSites> functions;
  std::optional<analysis::ClassMethodSites> classes;

  ABCContext(std::unique_ptr<corpus::AbcFile> owner, const abc::Header& parsed, bool debug)
      : input(std::move(owner)), header(parsed),
        metadata(abc::BuildMetadataIndex(*input, header, debug ? &annotations : nullptr)),
        methods(std::holds_alternative<abc::MetadataIndex>(metadata)
            ? std::optional{abc::MethodLookup::Build(std::get<abc::MetadataIndex>(metadata).methods)}
            : std::nullopt) {}
  source::RecordContext Bind(std::size_t ordinal, const source::RecordModuleContext& symbols) const {
    const auto& index = std::get<abc::MetadataIndex>(metadata);
    return {*input, header, index, std::get<abc::MethodLookup>(*methods), index.records[ordinal], symbols};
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
  std::string prefix;
  bool allocation_failed = false;
};
using PreparedRecord = std::variant<std::monostate, source::RecordModuleFailure, RecoveredProgram>;

bool WritePositionMaps(const std::filesystem::path& root, const std::filesystem::path& map_stem,
                       abc::EntityOffset entity, const source::PrintedSource& artifact,
                       nlohmann::json& record_manifest, const structure::SourceDetails& details) {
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
    tools::WriteRecordSpan(positions, span, {}, &details);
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
  tools::WriteRecordMethodSpans(method_positions, artifact.method_spans, {}, &details);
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
struct Shard {
  std::vector<std::size_t> indices{0};
  std::size_t count = 1;
  std::vector<std::uint32_t> entities;
};
struct RecordTiming {
  abc::EntityOffset entity;
  std::string_view source_stem;
  std::uint32_t methods = 0;
  std::int64_t recovery_ns = 0;
};

// A capture can continue beyond one complete ABC. Never scan for embedded
// magic. Select only an offset-zero dynamic header with its own extent.
// DetectAbc still validates the checksum of precisely those bytes.
void SelectAbcPayload(corpus::AbcFile& file) {
  const auto bytes = file.Snapshot();
  if (bytes.size() < 20) return;
  abc::ByteReader reader(bytes.subspan(16, 4));
  const auto length = std::get<std::uint32_t>(reader.ReadU32Le());
  if (length >= bytes.size()) return;
  const auto parsed = abc::ParseHeader(bytes.first(length), length);
  const auto* header = std::get_if<abc::Header>(&parsed);
  if (header && header->kind == abc::AbcKind::kDynamic)
    (void)file.SelectSnapshotPrefix(length);
}

int ExportAbc(std::unique_ptr<corpus::AbcFile> owned, ExportClock::time_point started,
           std::filesystem::path output, SourceMode mode, source::SourceContract contract,
           const tools::ProcessLimit& limit, bool debug_artifacts, Shard shard,
           std::optional<abc::EntityOffset> performance_method, unsigned requested_workers, bool performance_summary,
           const tools::CpuPlan& cpu,
           abc::BundleDescriptor bundle_descriptor, const source::HostOperationBindings* host,
           ResultFormat format, bool require_complete) {
  const bool emit_source = mode == SourceMode::kValueTree;
  const auto input_size = owned->Size();
  if (!require_complete) SelectAbcPayload(*owned);
  const auto trailing = input_size - owned->Size();
  const auto& file = *owned;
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
  if (trailing && format == ResultFormat::kText)
    std::cerr << "abcd: excluded " << trailing << " bytes after the declared ABC payload\n";
  // Bind each record invocation to this input. The entry reports its actual
  // recovery result; the batch layer does not fabricate route refusals.
  auto identity = source::MakeRouteInputIdentity(*hash, *header);
  identity.contract = contract;
  ABCContext abc_input(std::move(owned), *header, debug_artifacts);
  header = &abc_input.header;
  const auto& annotations = abc_input.annotations;
  const auto* index = std::get_if<abc::MetadataIndex>(&abc_input.metadata);
  if (!index) return Fail(ExportError::kIndex);
  std::vector<std::size_t> selected;
  // The union of shards shares one fingerprint, metadata table, method
  // lookup and creation-site census. Preserve original record order.
  for (std::size_t i = 0; i < index->records.size(); ++i) {
    if (shard.count != 1 && !std::ranges::binary_search(shard.indices, i % shard.count)) continue;
    if (shard.entities.empty() || std::binary_search(shard.entities.begin(), shard.entities.end(),
                                                     index->records[i].offset.value))
      selected.push_back(i);
  }
  const bool default_descriptor = std::holds_alternative<std::monostate>(bundle_descriptor);
  const auto* lookup = std::get_if<abc::MethodLookup>(&*abc_input.methods);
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
  const auto process_failed = [&](std::uint32_t entity) -> std::optional<int> {
    if (file.ReadFailed()) return Fail(ExportError::kRead, entity);
    if (file.CheckReadConsistency()) return Fail(ExportError::kChanged, entity);
    return std::nullopt;
  };
  const auto bundle_owner = bundle_entry ? bundle_entry->owner() : std::nullopt;
  std::optional<source::RecordModuleResult> bundle_context;
  bool conditional_module = false;
  if (bundle_owner) {
    const auto record = std::lower_bound(index->records.begin(), index->records.end(), *bundle_owner,
        [](const auto& record, auto offset) { return record.offset < offset; });
    if (record != index->records.end() && record->offset == *bundle_owner) {
      const bool infer = emit_source && std::holds_alternative<std::monostate>(bundle_descriptor);
      if (infer) bundle_descriptor = abc::ConditionalBundleModule{};
      bundle_context = source::ReadRecordModuleContext(file, *header, *index, *record, *packaging,
          &*bundle_entry, bundle_descriptor);
      const auto* ready = std::get_if<source::RecordModuleContext>(&*bundle_context);
      conditional_module = infer && ready && ready->ForOwner(file, *bundle_owner);
    }
    if (const auto code = process_failed(bundle_owner->value)) return *code;
  }
  const abc::RecordAttributes auxiliary_bundle_attributes{};
  // Whole-file source indexes. Their failure is reported per record with
  // typed causes (kFileIndex) unless a process-level fault was observed.
  std::optional<source::RecordProgramFailure> file_failure;
  if (emit_source && !source::SupportsRecordProgramProfile(header->profile))
    file_failure = source::RecordProgramFailure{source::RecordProgramError::kProfile, {}};
  bool missing_target = false;
  const auto index_failure = [&](const auto& error) -> std::optional<int> {
    if (const auto code = process_failed(0)) return code;
    source::RecordProgramFailure failure{source::RecordProgramError::kFileIndex, {}};
    std::visit([&](const auto& cause) {
      using T = std::decay_t<decltype(cause)>;
      if constexpr (std::is_same_v<T, abc::MethodTargetError>)
        missing_target = cause == abc::MethodTargetError::kTargetMissing;
      if constexpr (std::is_enum_v<T>) source::AppendFailureCause(failure.causes, cause);
      else if constexpr (requires { cause.kind; }) source::AppendFailureCause(failure.causes, cause.kind);
    }, error);
    file_failure = failure;
    return std::nullopt;
  };
  auto& roles = abc_input.roles;
  auto& functions = abc_input.functions;
  auto& classes = abc_input.classes;
  const auto cache_start = performance_summary ? ExportClock::now() : ExportClock::time_point{};
  const auto source_cache = emit_source && !file_failure && !selected.empty() && !conditional_module &&
      format != ResultFormat::kLegacyJson && !debug_artifacts && !performance_method && !host && default_descriptor
      ? tools::RecordSourceCache::Open(hash->sha256) : std::nullopt;
  tools::RecordCacheSlots slots;
  if (source_cache && index->records.size() > tools::RecordCacheSlots::kCount) {
    for (const auto selection : selected) {
      if (!bundle_context || bundle_owner == index->records[selection].offset)
        slots.Consider(selection, index->records);
    }
  }
  const auto cache_open_ns = source_cache && performance_summary ? ElapsedNs(cache_start) : 0;
  const auto read_context = [&](const abc::RecordInfo& record) {
    return source::ReadRecordModuleContext(file, *header, *index, record, *packaging,
        bundle_entry ? &*bundle_entry : nullptr);
  };
  // Method index failures do not affect independently established
  // structure-only records. Preserve failures for unknown module contexts.
  const auto metadata_only = [&](const abc::RecordInfo& record) {
    abc::MetadataReadWindow metadata(file);
    const auto context = read_context(record);
    const auto* ready = std::get_if<source::RecordModuleContext>(&context);
    if (!ready || ready->ForOwner(file, record.offset)) return false;
    const auto* attributes = ready->Attributes(file, record.offset);
    return attributes && !attributes->common_js.value_or(false);
  };
  const auto probe_start = performance_summary ? ExportClock::now() : ExportClock::time_point{};
  std::vector<std::optional<tools::CachedRecordSource>> prefetched;
  std::optional<std::size_t> cache_miss;
  // Stop based on retained source capacity, not worst-case file sizes.
  const bool probe_cache = source_cache.has_value();
  std::size_t retained_cache_bytes = 0;
  std::size_t prefetched_bytes = 0;
  bool verified_hit = false;
  if (probe_cache) {
    prefetched.reserve(std::min<std::size_t>(selected.size(), 64));
    for (const auto selection : selected) {
      if (retained_cache_bytes > tools::kQueuedSourceBytes - tools::RecordSourceCache::kMaxSourceBytes) break;
      const auto& record = index->records[selection];
      if (bundle_context && bundle_owner != record.offset) {
        prefetched.emplace_back();
      } else if (!record.method_count && !bundle_context) {
        if (!metadata_only(record)) break;
        prefetched.emplace_back();
      } else {
        if (!slots.Owns(selection)) break;
        auto cached = source_cache->Load(selection, record.offset);
        if (!cached) {
          cache_miss = prefetched.size();
          break;
        }
        verified_hit = true;
        retained_cache_bytes += cached->text.capacity() + 1;
        prefetched_bytes += cached->text.size();
        prefetched.push_back(std::move(cached));
      }
    }
    if (const auto code = process_failed(0)) return *code;
  }
  const bool cache_complete = verified_hit && prefetched.size() == selected.size();
  const auto probe_ns = performance_summary && probe_cache ? ElapsedNs(probe_start) : 0;
  const auto workers = static_cast<unsigned>(std::min<std::size_t>(requested_workers, selected.size()));
  const bool build_indexes = emit_source && !file_failure && !selected.empty() && !cache_complete;
  const auto index_start = performance_summary ? ExportClock::now() : ExportClock::time_point{};
  std::int64_t census_ns = 0;
  bool reused_sites = false;
  if (build_indexes) {
    // Discover roles, functions and classes in one instruction traversal.
    // The consumers own target/literal checks and fall back to their existing
    // scans when a complete census could not be retained.
    const auto scanned = [&]() -> std::optional<analysis::CreationSiteInstructions> {
      using Sites = analysis::CreationSiteInstructions;
      if (!source_cache || file.Snapshot().empty())
        return Sites::CollectIndexed(file, *header, *index, {}, nullptr, workers);
      try {
        {
          const auto saved = source_cache->LoadSites(file.Size());
          if (!saved.empty()) {
            auto restored = Sites::CollectIndexed(file, *header, *index, saved, nullptr);
            if (restored) {
              reused_sites = true;
              return restored;
            }
          }
        }
        std::string data;
        auto fresh = Sites::CollectIndexed(file, *header, *index, {}, &data, workers);
        if (fresh && data.size() <= file.Size() && !file.CheckReadConsistency())
          source_cache->StoreSites(data);
        return fresh;
      } catch (const std::bad_alloc&) {
        return Sites::Collect(file, *header, *index);
      }
    }();
    if (performance_summary) census_ns = ElapsedNs(index_start);
    const auto* instructions = scanned ? &*scanned : nullptr;
    auto built = analysis::MethodRoleIndex::Build(file, *header, *index, *lookup, instructions);
    if (auto* ready = std::get_if<analysis::MethodRoleIndex>(&built)) {
      roles.emplace(std::move(*ready));
    } else if (const auto code = index_failure(std::get<analysis::MethodRoleFailure>(built).error)) {
      return *code;
    }
    if (!file_failure) {
      auto indexed_functions = analysis::FunctionCreationSites::Build(file, *header, *index, *lookup, instructions);
      if (auto* ready = std::get_if<analysis::FunctionCreationSites>(&indexed_functions)) {
        functions = std::move(*ready);
      } else if (const auto code = index_failure(std::get<analysis::FunctionSiteFailure>(indexed_functions).error)) {
        return *code;
      }
    }
    if (!file_failure) {
      auto indexed_classes = analysis::ClassMethodSites::Build(file, *header, *index, *lookup, instructions);
      if (auto* ready = std::get_if<analysis::ClassMethodSites>(&indexed_classes)) {
        classes = std::move(*ready);
      } else if (const auto code = index_failure(std::get<analysis::ClassSiteFailure>(indexed_classes).error)) {
        return *code;
      }
    }
  }
  const auto source_index_ns = performance_summary && build_indexes ? ElapsedNs(index_start) : 0;
  // Source paths are planned per record: a record with unusable identity
  // evidence, an encoding limit or a case-folded collision gets its own typed
  // failure; allocation failure is file-wide (S3).
  std::vector<structure::RecordSourcePath> source_paths;
  if (emit_source) {
    // Plan the shared file namespace once, before starting record workers.
    auto planned = structure::PlanRecordSourcePathSet(file, *header, *index, bundle_owner, workers);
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
  // Validate report encoding before creating any output. Files become visible
  // immediately and remain available after a failed or interrupted export.
  static_cast<void>(nlohmann::json(PathText(output)).dump());
  std::error_code output_error;
  auto directory = tools::CreateExportDirectory(output, output_error);
  if (directory.empty()) {
    tools::WriteExportDiagnostic({{"requested_output", PathText(output)},
        {"system_error", output_error.value()}});
    return Fail(ExportError::kOutput);
  }
  output = std::move(directory);
  if (format == ResultFormat::kText)
    WritePath(std::cout << "Output: ", output) << std::endl;
  else
    tools::WriteExportDiagnostic({{"event", "export_started"}, {"output", PathText(output)}});
  std::ofstream manifest, dependencies;
  tools::ManifestRows requests(dependencies, tools::ManifestRows::Table::kDependencies);
  if (debug_artifacts) {
    dependencies.open(output / "dependencies.json", std::ios::binary);
    dependencies << "{\"schema\":1,\"records\":[";
    manifest.open(output / "manifest.json", std::ios::binary);
    // Schema 2: single value-tree route; failures carry an explicit
    // source_failure_domain instead of a result-variant index.
    manifest << "{\"schema\":2,\"view\":\""
             << (emit_source ? "declarations_with_value_source" : "declarations_only")
             << "\",\"sha256\":\"" << Hex(hash->sha256) << "\"";
    if (trailing) manifest << ",\"trailing_bytes\":" << trailing;
    manifest << ",\"packaging\":" << static_cast<unsigned>(*packaging)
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
  auto prepare = [&](std::size_t ordinal) -> PreparedRecord {
    const auto i = selected[ordinal];
    const auto& record = index->records[i];
    if (!emit_source || (file_failure && !missing_target) || source_paths.empty() ||
        !std::holds_alternative<structure::RecordPath>(source_paths[i])) return std::monostate{};
    if (bundle_context && bundle_owner != record.offset) return std::monostate{};
    if (!file_failure && source_cache && slots.Owns(i) && ordinal != cache_miss) {
      if (ordinal < prefetched.size() && !prefetched[ordinal]) return std::monostate{};
      if (auto cached = ordinal < prefetched.size() ? std::move(prefetched[ordinal])
                                                   : source_cache->Load(i, record.offset)) {
        source::PrintedSource printed;
        printed.text = source::SourceText(std::move(cached->text));
        return RecoveredProgram{cached->language, std::move(printed), {}, nullptr, true, 0, {}};
      }
    }
    abc::MetadataReadWindow metadata(file);
    const auto local = bundle_context ? std::nullopt : std::optional{read_context(record)};
    const auto& context = bundle_context ? *bundle_context : *local;
    if (const auto* failure = std::get_if<source::RecordModuleFailure>(&context)) return *failure;
    const auto& ready = std::get<source::RecordModuleContext>(context);
    const auto bound = abc_input.Bind(i, ready);
    const auto& module = bound.module;
    const auto* attributes = bound.attributes;
    const bool common_js = attributes && attributes->common_js.value_or(false);
    SourceLanguage language = common_js ? SourceLanguage::kCommonJs : SourceLanguage::kModule;
    if (!module && !common_js) {
      const bool script = source::GlobalScripts(identity.contract) && bound.HasEntry();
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
    const auto recovering = performance_summary ? ExportClock::now() : ExportClock::time_point{};
    tools::TakeThreadAllocationFailure();
    std::optional<source::PrintedSource> patch;
    if (missing_target) {
      patch = source::RecoverPatchModule(bound, identity);
      if (!patch) return std::monostate{};
    }
    auto result = patch ? source::RecordSourceResult{std::move(*patch)} : source::RecoverRecord(bound, *roles, identity,
        functions ? &*functions : nullptr, classes ? &*classes : nullptr, tools::ReportSlowMethod,
        host, source::RecordSourceMode::kVerified, positions);
    const bool allocation_failed = tools::TakeThreadAllocationFailure();
    const auto recovery_ns = performance_summary ? ElapsedNs(recovering) : 0;
    session.reset();
    std::string prefix;
    if (auto* printed = std::get_if<source::PrintedSource>(&result)) {
      if (conditional_module) printed->approximate = true;
      if (printed->arkts) language = SourceLanguage::kArkTs;
      const auto provenance = structure::SourceProvenance(
          file, *header, record, std::get<structure::RecordPath>(source_paths[i]),
          attributes ? std::u16string_view{attributes->package_name} : std::u16string_view{});
      // Only maps need a contiguous file and shifted positions. On the
      // source-only path move the body unchanged through both queues.
      if (debug_artifacts) tools::PrependSourceHeader(*printed, header->version, provenance);
      else prefix = tools::FormatSourceHeader(header->version, provenance);
      if (source_cache && slots.Owns(i) && !printed->incomplete && !printed->approximate &&
          !tools::AllocationFailureObserved() && !file.ReadFailed() && !file.CheckReadConsistency())
        source_cache->Store(i, record.offset, language, prefix, printed->text.View());
      if (!debug_artifacts) {
        // Keep only evidence consumed by the JSON diagnostic. Position
        // maps are still released before queueing the source.
        source::PrintedSource output_only;
        output_only.text = std::move(printed->text);
        output_only.incomplete = printed->incomplete;
        output_only.approximate = printed->approximate;
        if (format == ResultFormat::kJson && printed->incomplete) {
          output_only.arkts = printed->arkts;
          output_only.omitted_members = std::move(printed->omitted_members);
          output_only.omission_causes = std::move(printed->omission_causes);
          output_only.conditional_bindings = std::move(printed->conditional_bindings);
          output_only.capture_slot_gaps = std::move(printed->capture_slot_gaps);
        }
        *printed = std::move(output_only);
      }
    }
    return RecoveredProgram{language, std::move(result), std::move(performance), std::move(record_phases),
                            false, recovery_ns, std::move(prefix), allocation_failed};
  };
  auto charge = [&](const PreparedRecord& prepared) -> tools::RecordCharge {
    const auto* program = std::get_if<RecoveredProgram>(&prepared);
    if (!program) return {};
    const auto* printed = std::get_if<source::PrintedSource>(&program->result);
    const auto capacity = printed ? printed->text.AllocatedBytes() +
        (program->prefix.empty() ? 0 : program->prefix.capacity() + 1) : 0;
#if defined(__GLIBC__)
    // The record tree is gone. Return unused arena pages at an oversized
    // source handoff, before taking the pipeline mutex. Diagnostic charges
    // also bypass the queue but do not imply a large allocation.
    if (workers > 1 && capacity > tools::kQueuedSourceBytes) malloc_trim(0);
#endif
    // Diagnostic maps, refusal evidence and traces transfer directly at their
    // turn. Their nested allocations never enter speculative read-ahead.
    if (debug_artifacts || !printed || (format == ResultFormat::kJson && printed->incomplete) ||
        !program->performance.samples.empty())
      return {tools::kQueuedSourceBytes + 1, capacity};
    return {capacity, capacity};
  };
  structure::RecordCounts totals;
  std::size_t written = 0, incomplete = 0, approximate = 0, structural_only = 0;
  std::size_t record_cache_hits = 0;
  constexpr std::size_t kSlowRecordCount = 12;
  std::array<RecordTiming, kSlowRecordCount> slow_records{};
  tools::ManifestRows rows(manifest);
  // Archive paths include the entity ID. Source paths already passed file-wide
  // collision checks. Both JSON tables preserve input order.
  const bool reorder = debug_artifacts && emit_source && workers > 1;
  if (reorder && (!rows.Reorder(output, selected.size()) || !requests.Reorder(output, selected.size())))
    return Fail(ExportError::kOutput);
  const bool write_sources = emit_source && !selected.empty();
  tools::SourceWriter writer(write_sources, performance_summary);
  auto write = [&](std::size_t ordinal, PreparedRecord& prepared) {
    const auto record_index = selected[ordinal];
    const auto& record = index->records[record_index];
    if (const auto code = process_failed(record.offset.value)) return *code;
    auto* program = std::get_if<RecoveredProgram>(&prepared);
    const auto* printed = program ? std::get_if<source::PrintedSource>(&program->result) : nullptr;
    // Ordinary JSON exports need the record identity and member evidence
    // even when a partial file was written. Leave complete and approximate
    // records on the summary-only path outside debug mode.
    const bool report_incomplete = format == ResultFormat::kJson && printed && printed->incomplete;
    const bool describe = debug_artifacts || !printed || report_incomplete;
    nlohmann::json record_manifest;
    if (describe) record_manifest["entity"] = record.offset.value;
    structure::SourceDetails details{annotations, {}, {}, {}};
    const auto describe_module_failure = [&](nlohmann::json& row) {
      const auto* failure = std::get_if<source::RecordModuleFailure>(&prepared);
      if (!emit_source || !failure) return false;
      row["source_complete"] = false;
      row["executable"] = false;
      row["source_status"] = static_cast<unsigned>(SourceStatus::kModuleContext);
      tools::DescribeModuleContextFailure(*failure, row);
      return true;
    };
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
        describe_module_failure(failed);
        return rows.Append(ordinal, failed) ? EXIT_SUCCESS : Fail(ExportError::kOutput, record.offset.value);
      }
      const auto stem = std::filesystem::path("records") / path->stem;
      std::filesystem::create_directories((output / stem).parent_path());
      const auto metadata_path = stem.string() + ".record.json";
      const auto declaration_path = stem.string() + ".d.ts";
      std::ofstream metadata(output / metadata_path, std::ios::binary);
      std::ofstream declarations(output / declaration_path, std::ios::binary);
      if (!metadata || !declarations)
        return Fail(ExportError::kOutput, record.offset.value);
      std::optional<structure::RecordModuleStructure> resolved_module;
      if (bundle_context) {
        if (bundle_owner != record.offset) {
          resolved_module.emplace(auxiliary_bundle_attributes);
        } else if (const auto* context = std::get_if<source::RecordModuleContext>(&*bundle_context);
                   context && !conditional_module) {
          resolved_module.emplace(*context->Attributes(file, record.offset),
              context->ForOwner(file, record.offset).get());
        }
      }
      const auto result =
          structure::WriteRecordStructure(file, *header, *index, *lookup, record,
              *packaging, metadata, declarations, resolved_module ? &*resolved_module : nullptr, &details);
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
        // Live files may already be open in another program. Keep partial
        // diagnostics and describe them as failed, never as complete records.
        if (output_fault) {
          tools::WriteExportDiagnostic({{"structure_failure", typed}, {"entity", failure.entity.value}});
          return Fail(ExportError::kOutput, record.offset.value);
        }
        typed["entity"] = failure.entity.value;
        nlohmann::json failed{{"entity", record.offset.value}, {"structure_failure", typed},
            {"partial_metadata", metadata_path}, {"partial_declarations", declaration_path}};
        describe_module_failure(failed);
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
      // A bundle without a loader descriptor has a real request table but
      // only conditional module ownership. Preserve that distinction here
      // and leave the structural module status unresolved.
      const bool conditional_requests = conditional_module && bundle_owner == record.offset;
      if (conditional_requests) {
        const auto& context = std::get<source::RecordModuleContext>(*bundle_context);
        const auto module = context.ForOwner(file, record.offset);
        details.requests.emplace(*module);
      }
      if (details.requests) {
        std::optional<structure::StructureFailure> failure;
        if (!requests.AppendWith(ordinal, [&](std::ostream& out) {
              failure = structure::WriteDependencies(out, file, *header,
                  record.offset, *details.requests, conditional_requests);
            })) return Fail(ExportError::kOutput, record.offset.value);
        if (failure) {
          if (const auto code = process_failed(record.offset.value)) return *code;
          return Fail(ExportError::kRecord, failure->entity.value);
        }
      }
      record_manifest["metadata"] = metadata_path;
      record_manifest["declarations"] = declaration_path;
    }
    if (emit_source) {
      if (describe) {
        record_manifest["source_complete"] = false;
        record_manifest["executable"] = false;
        record_manifest["source_route"] =
            std::string(source::SourceRouteName(source::SourceRoute::kValueTree));
      }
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
      std::filesystem::path source_path;
      if (debug_artifacts) source_path = "sources";
      source_path /= source_record_path->stem;
      if (program && (!file_failure || missing_target)) {
        switch (program->language) {
          case SourceLanguage::kModule: source_path += ".mjs"; break;
          case SourceLanguage::kCommonJs:
            source_path += ".cjs";
            if (describe) record_manifest["source_language"] = "javascript-commonjs";
            break;
          case SourceLanguage::kScript:
            source_path += ".js";
            if (describe) record_manifest["source_language"] = "javascript-script";
            break;
          case SourceLanguage::kArkTs:
            source_path += ".ets";
            if (describe) record_manifest["source_language"] = "arkts";
            break;
        }
      } else {
        source_path += ".mjs";
      }
      if (describe) {
        record_manifest["planned_source"] = source_path.string();
        record_manifest["source_path_origin"] = static_cast<unsigned>(source_record_path->origin);
      }
      if (file_failure && file_failure->kind == source::RecordProgramError::kFileIndex &&
          !record.method_count && !bundle_context && metadata_only(record)) {
        record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kNoModule);
        ++structural_only;
      } else if (file_failure && !program) {
        record_manifest["source_status"] =
            static_cast<unsigned>(SourceStatus::kProgram);
        tools::DescribeRecordFailure(*file_failure, record_manifest);
      } else if (program) {
        auto& built = program->result;
        if (program->phases) phases.Merge(*program->phases);
        if (performance_summary) {
          const auto fastest = std::ranges::min_element(slow_records, {}, &RecordTiming::recovery_ns);
          if (program->recovery_ns > fastest->recovery_ns)
            *fastest = {record.offset, source_record_path->stem, record.method_count,
                        program->recovery_ns};
        }
        if (performance_record == record.offset)
          program->performance.Write(identity, record.offset, *performance_method, built, workers);
        // Out-of-band process faults stop the export.
        // Snapshot readers check the backing file at final publication.
        const bool process_fault = file.ReadFailed() || (debug_artifacts && file.CheckReadConsistency().has_value());
        if (tools::RecordFailureIsFatal(built, process_fault)) {
          // Typed diagnostic for the fatal record failure (S2).
          nlohmann::json failure;
          tools::DescribeRecordFailure(built, failure);
          tools::WriteExportDiagnostic({{"record_failure", failure},
                                      {"entity", record.offset.value}});
          return Fail(ExportError::kRecord, record.offset.value);
        }
        if (auto* artifact = std::get_if<source::PrintedSource>(&built)) {
          const auto suffix = conditional_module ? kBundleModuleNote : std::string_view{};
          source_bytes += program->prefix.size() + artifact->text.size() + suffix.size();
          if (debug_artifacts && conditional_module) record_manifest["bundle_descriptor_required"] = true;
          const auto status = artifact->incomplete ? SourceStatus::kIncomplete :
              artifact->approximate ? SourceStatus::kApproximate : SourceStatus::kWritten;
          wrote_source = true;
          if (status == SourceStatus::kIncomplete) ++incomplete;
          else if (status == SourceStatus::kApproximate) ++approximate;
          else {
            ++written;
            if (program->from_cache) ++record_cache_hits;
          }
          if (describe) {
            tools::DescribeRecordFailure(built, record_manifest);
            record_manifest["source_status"] = static_cast<unsigned>(status);
            record_manifest["source_complete"] = status == SourceStatus::kWritten;
            if (artifact->approximate) record_manifest["source_approximate"] = true;
            const auto* key = status == SourceStatus::kWritten ? "source" :
                status == SourceStatus::kApproximate ? "approximate_source" : "incomplete_source";
            record_manifest[key] = source_path.string();
          }
          if (debug_artifacts) {
            const auto map_stem = std::filesystem::path("positions") / source_record_path->stem;
            if (!WritePositionMaps(output, map_stem, record.offset, *artifact, record_manifest, details))
              return Fail(ExportError::kOutput, record.offset.value);
            record_manifest["source_contract"] = source::SourceContractName(artifact->contract);
            if (artifact->host_realm)
              record_manifest["host_realm_binding"] = artifact->host_realm->binding;
            if (artifact->module_entry_binding)
              record_manifest["host_module_entry_binding"] = *artifact->module_entry_binding;
            if (const auto& operations = artifact->host_operations) {
              nlohmann::json bindings = nlohmann::json::object();
              if (!operations->acquire_iterator.empty()) bindings["acquire_iterator"] = operations->acquire_iterator;
              if (!operations->check_object.empty()) bindings["check_object"] = operations->check_object;
              if (!operations->call_receiver.empty()) bindings["call_receiver"] = operations->call_receiver;
              if (!operations->construct_apply.empty()) bindings["construct_apply"] = operations->construct_apply;
              record_manifest["host_operations"] = std::move(bindings);
            }
          }
          // Maps borrow the text. Transfer ownership once their last read completes.
          if (const auto failed = writer.Submit(record.offset.value, output / source_path,
                                                std::move(artifact->text), suffix, std::move(program->prefix)))
            return Fail(ExportError::kOutput, *failed);
        } else {
          record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kProgram);
          tools::DescribeRecordFailure(built, record_manifest);
        }
      } else if (!describe_module_failure(record_manifest)) {
        record_manifest["source_status"] = static_cast<unsigned>(SourceStatus::kNoModule);
        // A record without methods or a source owner is structure-only.
        // File, path, module and recovery failures take their own routes.
        if (!record.method_count) ++structural_only;
      }
    }
    if (const auto code = process_failed(record.offset.value)) return *code;
    if (debug_artifacts) {
      if (!rows.Append(ordinal, record_manifest)) return Fail(ExportError::kOutput, record.offset.value);
    } else if (report_incomplete || (!wrote_source && format != ResultFormat::kText && record.method_count)) {
      tools::WriteExportDiagnostic(record_manifest);
    }
    return EXIT_SUCCESS;
  };
  tools::RecordPipelineMetrics pipeline;
  const auto write_order = debug_artifacts && !reorder ? tools::RecordWriteOrder::kInput
                                           : tools::RecordWriteOrder::kCompletion;
  const auto schedule_start = performance_summary ? ExportClock::now() : ExportClock::time_point{};
  const bool bucket_records = workers > 1 && build_indexes && !bundle_context && !file_failure &&
                              write_order == tools::RecordWriteOrder::kCompletion;
  const auto schedule = bucket_records
      ? tools::RecordSchedule(index->records, selected, prefetched.size()) : tools::RecordSchedule{};
  const auto schedule_ns = performance_summary && bucket_records ? ElapsedNs(schedule_start) : 0;
  const auto pipeline_start = performance_summary ? ExportClock::now() : ExportClock::time_point{};
  const auto retry = [&](const PreparedRecord& prepared) {
    const auto* program = std::get_if<RecoveredProgram>(&prepared);
    return program && program->allocation_failed &&
        !std::holds_alternative<source::PrintedSource>(program->result) && !file.ReadFailed();
  };
  if (const auto status = tools::ExportWithSerialRetry(selected.size(), workers,
          prepare, charge, write, retry, performance_summary ? &pipeline : nullptr, write_order, cpu, schedule)) return status;
  if (const auto failed = writer.Finish()) return Fail(ExportError::kOutput, *failed);
  const auto pipeline_ns = performance_summary ? ElapsedNs(pipeline_start) : 0;
  if (const auto code = process_failed(0)) return *code;
  const auto skipped = selected.size() - written - incomplete - approximate;
  const auto without_source = skipped - structural_only;
  // The named source command reports an empty recovery even when the caller
  // requested diagnostics. Preserve the existing positional export protocol.
  const bool empty_export = !written && !incomplete && !approximate && format != ResultFormat::kLegacyJson;
  const bool strict_failure = require_complete && (!written || incomplete || approximate || without_source);
  nlohmann::json counts{
      {"records", index->records.size()}, {"methods", totals.methods},
      {"record_fields", totals.fields},   {"module_requests", totals.requests},
      {"module_imports", totals.imports}, {"module_exports", totals.exports}};
  if (debug_artifacts) {
    if (!requests.Finish()) return Fail(ExportError::kOutput);
    dependencies << "]}\n";
    dependencies.close();
    if (!dependencies) return Fail(ExportError::kOutput);
    if (!rows.Finish()) return Fail(ExportError::kOutput);
    manifest << "],\"counts\":" << counts << "}\n";
    manifest.close();
    if (!manifest) return Fail(ExportError::kOutput);
  } else {
    counts = {{"written", written}, {"incomplete", incomplete}, {"skipped", skipped}};
    if (approximate) counts["approximate"] = approximate;
  }
  if (file.CheckUnchanged()) return Fail(ExportError::kChanged);
  auto report_fields = nlohmann::json{
      {"output", PathText(output)},
      {"counts", counts}, {"workers", workers}};
  if (trailing) report_fields["trailing_bytes"] = trailing;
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
          {"methods", record.methods}, {"recovery_wall_ns", record.recovery_ns}});
    }
    report_fields["performance"] = {{"sha256", Hex(hash->sha256)},
        {"cpu", {{"policy", tools::PolicyName(cpu.policy)},
                 {"mechanism", cpu.RequestsPlacement() &&
                                    (pipeline.performance_workers || pipeline.efficiency_workers)
                                   ? tools::CpuMechanism() : std::string_view{"system"}},
                 {"coordinator_efficiency_applied", false},
                 {"writer_efficiency_applied", false},
                 {"available_threads", cpu.allowed_threads ? cpu.allowed_threads : tools::LogicalWorkers()},
                 {"performance_cores", cpu.performance}, {"efficiency_cores", cpu.efficiency},
                 {"performance_workers", pipeline.performance_workers},
                 {"efficiency_workers", pipeline.efficiency_workers},
                 {"system_workers", workers - pipeline.performance_workers - pipeline.efficiency_workers},
                 {"performance_claims", pipeline.performance_claims},
                 {"efficiency_claims", pipeline.efficiency_claims},
                 {"system_claims", selected.size() - pipeline.performance_claims - pipeline.efficiency_claims},
                 {"priority_deferrals", 0}}},
        {"workers", workers}, {"coordinator_threads", workers ? 1 : 0},
        {"io_workers", write_sources ? 1 : 0}, {"input_mapped", file.IsMapped()},
        {"setup_wall_ns", setup_ns}, {"export_wall_ns", ElapsedNs(started)},
        {"cache_open_wall_ns", cache_open_ns}, {"source_index_wall_ns", source_index_ns},
        {"cache_probe_wall_ns", probe_ns}, {"source_index_builds", build_indexes ? 1 : 0},
        {"census_wall_ns", census_ns}, {"census_cache_hit", reused_sites},
        {"cache_prefetched_bytes", prefetched_bytes},
        {"pipeline_wall_ns", pipeline_ns},
        {"record_cache_enabled", source_cache.has_value()},
        {"source_bytes", source_bytes}, {"phases", phases.Report()}, {"slow_records", std::move(timings)},
        {"record_schedule", schedule.Ordinals().empty() ? "input_order" : "bytecode_buckets"},
        {"record_schedule_wall_ns", schedule_ns},
        {"source_submit_wait_ns", writer.SubmitWaitNs()},
        {"source_blocked_submissions", writer.BlockedSubmissions()},
        {"worker_window_wait_ns", pipeline.worker_window_wait_ns},
        {"worker_output_wait_ns", pipeline.worker_output_wait_ns},
        {"writer_input_wait_ns", pipeline.writer_input_wait_ns}, {"writer_work_ns", pipeline.writer_work_ns},
        {"peak_output_bytes", pipeline.peak_output_bytes},
        {"peak_prepared_source_capacity_bytes", pipeline.peak_prepared_source_capacity}};
  }
  tools::ReportProcessMemory(report_fields, limit);
  const auto report = report_fields.dump();
  if (format != ResultFormat::kText) {
    std::cout << report << '\n';
  } else {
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
    WritePath(std::cerr << ". Output directory: ", output) << '\n';
  }
  if (!debug_artifacts && (empty_export || (format == ResultFormat::kText &&
                                            (incomplete || approximate || without_source))))
    std::cerr << "For record details, export to a new directory with --debug-artifacts.\n";
  return strict_failure || empty_export ? kIncompleteExport : EXIT_SUCCESS;
}
enum class Command { kDecompile, kInspect };

std::optional<Command> ParseCommand(std::string_view name) {
  if (name == "d" || name == "decompile") return Command::kDecompile;
  if (name == "i" || name == "inspect") return Command::kInspect;
  return std::nullopt;
}

void PrintHelp(std::ostream& out, Command command) {
  if (command == Command::kInspect) {
    out << "usage: abcd inspect [--json] [--target-profile <name>] [--] <input.abc|input.elf>\n\n"
           "Alias: abcd i\n"
           "Report ABC metadata or ARM64 ELF function ranges.\n"
           "  --elf-provider <file>  Compare versioned declarations (repeatable)\n"
           "  --json      Print a machine-readable result\n"
           "  -h, --help  Show this help\n";
    return;
  }
  out << "usage: abcd decompile [options] <input.abc|input.elf>\n\n"
         "Alias: abcd d\n"
         "ARM64 ELF: recover register-state pseudocode for supported sized functions.\n"
         "Export recovered source. If no source is recovered, exit 3.\n"
         "Use --debug-artifacts to retain per-record diagnostics.\n\n"
         "Options\n"
         "  -o, --output <dir>   Output directory (default: <filename>_YYYYMMDD_HHMMSS_ffffff beside input)\n"
         "  -j, --workers <n>   Positive compute worker count"
      << " (default: " << tools::AutomaticWorkers(tools::DetectCpuPlan(tools::CpuPolicy::kAuto))
      << ", available logical processors, minimum 1)\n"
         "      --cpu-policy <mode>  auto (default), performance, efficiency, balanced\n"
         "                       Auto uses system scheduling. Other modes request compute placement only.\n"
         "      --json          Print a machine-readable result\n"
         "      --elf-provider <file>    Compare versioned declarations (repeatable)\n"
         "      --target-profile <name>  ELF profile arm64[+crc][+rdm][+dotprod][+i8mm][+fp16][+frintts][+fprcvt][+hbc][+sb][+lse|+lse128][+lsui][+lsfe][+lut][+faminmax][+fp8][+fp8dot2][+fp8dot4][+fp8fma][+f8f16mm][+f8f32mm][+bf16][+cssc][+flagm|+flagm2][+lor][+rcpc|+rcpc2|+rcpc3][+sve]\n"
         "      --require-complete  Exit 3 if source recovery is incomplete or empty\n"
         "                         ARM64 also accepts +bti and +pauth. Explicit profiles disable ISA inference.\n"
         "                         Append +x18-scratch only when the ABI permits caller-saved X18.\n"
         "                         Automatic ISA readings are conditional and never satisfy --require-complete.\n"
         "      --debug-artifacts   ABC only. Also write a manifest, structure, and source maps\n"
         "  -h, --help          Show this help\n"
         "  --                  End option parsing\n\n"
         "Examples\n"
         "  abcd d app.abc\n"
         "  abcd d app.abc -o app-debug --debug-artifacts\n"
         "  abcd d app.abc -o app-source --json --require-complete\n\n"
         "Source file extensions\n"
         "  .mjs   JavaScript ES module (import/export)\n"
         "  .cjs   CommonJS module (require/module.exports)\n"
         "  .js    JavaScript script with global scope\n"
         "  .ets   ArkTS source, e.g. a module with lazy imports\n"
         "  Extensions describe the output format, not the original filename\n"
         "  or whether recovery is complete.\n"
         "  Source headers identify the abcd build and ABC format version.\n"
         "  They preserve known package names, versions and module paths.\n"
         "  Version collisions use a ~r record offset instead of version directories.\n\n"
         "With --debug-artifacts, source files go under sources/\n"
         "  manifest.json                       Record status, paths and failures\n"
         "  dependencies.json                   Module requests and encoded versions by record\n"
         "  records/*.record.json               Record metadata, fields and methods\n"
         "  records/*.d.ts                      Structural declarations without bodies\n"
         "  positions/*.entry-positions.json    Bytecode to source positions for the entry\n"
         "  positions/*.method-positions.json   Partial method position mappings\n"
         "  When available, original line/column are included in position maps.\n"
         "  Check source, approximate_source or incomplete_source in manifest.json.\n"
         "  ~r0000007b is a record offset in hex. %26 encodes '&' and %25 encodes '%'.\n\n"
         "Record selection and diagnostics\n"
         "  --entities <file>   Select record IDs, one decimal ID per line\n"
         "  --shard <k/n>       Export shard k of n, numbered from 0 (or 0,2/n)\n"
         "  --performance-summary       Include timings, cache use and CPU scheduling in JSON\n"
         "  --performance-method <id>   Trace one method and select its record\n\n"
         "Ark host context\n"
         "  --bundle-descriptor <name>   Set a bundle's module descriptor\n"
         "  --bundle-anonymous-buffer    Use the anonymous bundle module descriptor\n"
         "  --host-iterator-bindings <acquire> <check-object> <call-receiver>\n"
         "                                  Use immutable Ark host iterator bindings\n";
}

void PrintHelp(std::ostream& out) {
  out << "abcd - decompile HarmonyOS ABC bytecode and ARM64 ELF\n\n"
         "usage: abcd <command> [options]\n\n"
         "Commands\n"
         "  d, decompile    Export recovered source files\n"
         "  i, inspect      Report ABC metadata or ARM64 ELF function ranges\n"
         "  help [command]  Show help for abcd or a command\n\n"
         "Options\n"
         "  -h, --help      Show this help\n"
         "  -V, --version   Show the version and build revision\n\n"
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

int InspectAbc(corpus::AbcFile& file, const std::filesystem::path& input,
               ResultFormat format, const tools::ProcessLimit& limit) {
  const auto input_size = file.Size();
  SelectAbcPayload(file);
  const auto fingerprint = file.Fingerprint();
  const auto* hash = std::get_if<corpus::FileFingerprint>(&fingerprint);
  if (!hash) return Fail(ExportError::kHash);
  const auto detected = corpus::DetectAbc(file, *hash);
  const auto* detection = std::get_if<corpus::Detection>(&detected);
  if (!detection) return Fail(ExportError::kRead);
  if (file.CheckUnchanged()) return Fail(ExportError::kChanged);
  std::string_view kind;
  switch (detection->kind) {
    case corpus::SampleKind::kDynamic: kind = "dynamic"; break;
    case corpus::SampleKind::kStatic: kind = "static"; break;
    case corpus::SampleKind::kUnknown: kind = "unknown"; break;
    case corpus::SampleKind::kInvalid: kind = "invalid"; break;
  }
  const auto version = detection->version ? tools::FormatAbcVersion(*detection->version) : std::string{};
  if (format == ResultFormat::kJson) {
    nlohmann::json report{{"input", PathText(input)}, {"kind", kind}, {"size_bytes", input_size},
        {"abc_version", version.empty() ? nlohmann::json(nullptr) : nlohmann::json(version)}};
    if (input_size != hash->size) report["trailing_bytes"] = input_size - hash->size;
    tools::ReportProcessMemory(report, limit);
    std::cout << report.dump() << '\n';
  } else {
    WritePath(std::cout << "Input: ", input) << '\n' << "Kind: " << kind << '\n'
              << "ABC version: " << (version.empty() ? "unknown" : version) << '\n'
              << "Size: " << input_size << " bytes\n";
    if (input_size != hash->size)
      std::cout << "Trailing bytes: " << input_size - hash->size << '\n';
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
    std::cout << tools::kToolVersion << '\n';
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
    if (!command) return cli_error("expected 'help', 'help d', 'help decompile', 'help i', or 'help inspect'");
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
  std::optional<tools::CpuPolicy> cpu_policy;
  std::optional<IteratorBindingNames> iterator_binding_names;
  std::optional<abc::EntityOffset> performance_method;
  bool performance_summary = false, paths_only = false, shard_set = false;
  bool require_complete = false;
  std::string_view target_profile, record_option;
  std::vector<std::filesystem::path> providers;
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
    if (option == "--elf-provider") {
      const auto path = value();
      if (path.empty()) return error("--elf-provider requires a file");
      providers.push_back(ArgPath(path));
      continue;
    }
    if (option == "--target-profile") {
      if (!target_profile.empty()) return error("target profile was specified twice");
      target_profile = value();
      if (target_profile.empty()) return error("--target-profile requires a name");
      continue;
    }
    if (inspect) return error("unknown option '" + std::string(token) + "'");
    // Remember only explicit ABC options, not defaults or environment settings.
    if (record_option.empty() && option != "--output" && option != "-o" &&
        option != "--require-complete") record_option = option;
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
      if (!ParseUnsigned(value(), count) || !count)
        return error("--workers requires a positive integer");
      requested_workers = count;
    } else if (option == "--cpu-policy") {
      if (cpu_policy) return error("--cpu-policy was specified twice");
      cpu_policy = tools::ParseCpuPolicy(value());
      if (!cpu_policy) return error("--cpu-policy requires auto, performance, efficiency or balanced");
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
          !ParseUnsigned(slice.substr(slash + 1), shard.count) || !shard.count)
        return error("--shard requires k/n with 0 <= k < n");
      auto list = slice.substr(0, slash);
      shard.indices.clear();
      for (;;) {
        const auto comma = list.find(',');
        std::size_t part = 0;
        if (!ParseUnsigned(list.substr(0, comma), part) || part >= shard.count)
          return error("--shard requires k/n with 0 <= k < n");
        shard.indices.push_back(part);
        if (comma == std::string_view::npos) break;
        list.remove_prefix(comma + 1);
      }
      std::ranges::sort(shard.indices);
      if (std::ranges::adjacent_find(shard.indices) != shard.indices.end())
        return error("duplicate shard index");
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
  if (!input) return error("an ABC or ELF input file is required");
  if (!inspect && !output) {
    if (legacy) return error("an output directory is required");
    output = tools::DefaultExportPath(*input);
  }
  if ((language_source || performance_method || performance_summary) && mode != SourceMode::kValueTree)
    return error("this option requires source export; add --value-source");

  tools::InstallAllocationFailureMonitor();
  const auto limit = tools::EstablishProcessLimit();
  if (!tools::ProcessLimitAcceptable(limit)) {
    tools::ReportLimitFailure(std::cerr, limit);
    return EXIT_FAILURE;
  }
  if (output && output->filename().empty()) {
    if (format == ResultFormat::kText)
      WritePath(std::cerr << "abcd: choose a new output directory with -o (requested ", *output) << ")\n";
    return Fail(ExportError::kDestination);
  }
  const auto policy = cpu_policy.value_or(tools::CpuPolicy::kAuto);
  const auto cpu = inspect ? tools::CpuPlan{} : tools::DetectCpuPlan(policy);
  // Export timing includes file opening, snapshot and format selection.
  const auto started = ExportClock::now();
  auto opened = corpus::AbcFile::Open(*input);
  auto* owned = std::get_if<std::unique_ptr<corpus::AbcFile>>(&opened);
  if (!owned) {
    if (inspect || format == ResultFormat::kText)
      WritePath(std::cerr << "abcd: cannot open input ", *input) << '\n';
    return Fail(ExportError::kOpen);
  }
  if (const auto failure = (*owned)->PrepareSnapshot())
    return Fail(*failure == corpus::FileError::kChanged ? ExportError::kChanged : ExportError::kRead);
  const auto route = tools::DispatchInput(**owned, output ? &*output : nullptr,
      format != ResultFormat::kText, require_complete, target_profile, record_option, providers);
  if (const auto* status = std::get_if<int>(&route)) return *status;
  if (inspect) return InspectAbc(**owned, *input, format, limit);
  const auto workers = requested_workers.value_or(tools::AutomaticWorkers(cpu));
  const auto host = iterator_binding_names ? std::optional{iterator_binding_names->Bindings()}
                                           : std::nullopt;
  return ExportAbc(std::move(*owned), started, *output, mode, source::kSourceContract, limit,
      debug_artifacts, std::move(shard), performance_method, workers, performance_summary,
      cpu, bundle_descriptor, host ? &*host : nullptr, format, require_complete);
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
