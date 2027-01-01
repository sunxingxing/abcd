// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/frontend.h"
#include "abcd/artifact/initial_text.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <future>
#include <iostream>

namespace {
using namespace abcd::artifact;
void Check(bool value, int line) {
  if (!value) {
    std::cerr << "failed at " << line << '\n';
    std::exit(1);
  }
}
#define CHECK(test) Check((test), __LINE__)

// Hand-built relocatable image: null, code, string table, symbol table.
std::vector<std::uint8_t> Object(bool big, bool with_call = false) {
  std::vector<std::uint8_t> bytes(384);
  auto store = [&](unsigned offset, unsigned width, std::uint64_t value) {
    for (unsigned i = 0; i < width; ++i)
      bytes[offset + (big ? width - 1 - i : i)] =
          static_cast<std::uint8_t>(value >> (8 * i));
  };
  bytes[0] = 127;
  bytes[1] = 'E';
  bytes[2] = 'L';
  bytes[3] = 'F';
  bytes[4] = 2;
  bytes[5] = big ? 2 : 1;
  bytes[6] = 1;
  store(16, 2, 1);
  store(18, 2, 183);
  store(20, 4, 1);
  store(40, 8, 64);
  store(52, 2, 64);
  store(58, 2, 64);
  store(60, 2, 4);
  store(132, 4, 1);
  store(136, 8, 6);
  store(152, 8, 320);
  store(160, 8, 8);
  store(176, 8, 4);
  store(196, 4, 3);
  store(216, 8, 328);
  store(224, 8, 3);
  store(260, 4, 2);
  store(280, 8, 336);
  store(288, 8, 48);
  store(296, 4, 2);
  store(300, 4, 1);
  store(304, 8, 8);
  store(312, 8, 24);
  // Code words always little-endian, even with big-endian metadata.
  std::array<std::uint8_t, 8> code{0x00, 0x04, 0x00, 0x11,
                                   0xc0, 0x03, 0x5f, 0xd6};
  for (unsigned i = 0; i < code.size(); ++i) bytes[320 + i] = code[i];
  bytes[329] = 'f';
  store(360, 4, 1);
  bytes[364] = 0x12;
  store(366, 2, 1);
  store(376, 8, 8);
  if (with_call) {
    // Insert a SHT_RELA header, then append a CALL26 targeting symbol 1.
    bytes.insert(bytes.begin() + 320, 64, 0);
    bytes.resize(472);
    store(60, 2, 5);
    store(152, 8, 384);
    store(216, 8, 392);
    store(280, 8, 400);
    store(324, 4, 4);
    store(344, 8, 448);
    store(352, 8, 24);
    store(360, 4, 3);
    store(364, 4, 1);
    store(368, 8, 8);
    store(376, 8, 24);
    store(384, 4, 0);
    bytes[387] = 0x94;  // BL, little-endian instruction in both images.
    store(456, 8, (std::uint64_t{1} << 32) | 283);
  }
  return bytes;
}
void CheckFunctionAliases(bool big, unsigned count) {
  auto bytes = Object(big);
  const auto put = [&](unsigned at, unsigned width, std::uint64_t value) {
    for (unsigned i = 0; i < width; ++i)
      bytes.at(at + (big ? width - i - 1 : i)) = value >> (8 * i);
  };
  // Keep the primary symbol last, with two copies of every other name
  // sharing the same address. A separate zero-sized definition is not a range.
  std::string names(1, '\0');
  std::vector<std::string> expected;
  const unsigned entries = 2 * count + 3;
  const unsigned table = 336, strings = table + 24 * entries;
  bytes.resize(strings);
  auto symbol = [&](unsigned i, const std::string& name, unsigned value,
                    unsigned size) {
    const auto p = table + i * 24;
    put(p, 4, names.size());
    names += name;
    names.push_back('\0');
    bytes[p + 4] = 0x12;
    put(p + 6, 2, 1);
    put(p + 8, 8, value);
    put(p + 16, 8, size);
  };
  for (unsigned i = 0; i < count; ++i) {
    expected.push_back("alias_" + std::to_string(count - i));
    symbol(1 + i, expected.back(), 0, 0);
    symbol(1 + i + count, expected.back(), 0, 0);
  }
  symbol(entries - 2, "other", 4, 0);
  symbol(entries - 1, "primary", 0, 8);
  put(216, 8, strings);
  put(224, 8, names.size());
  put(288, 8, 24 * entries);
  bytes.insert(bytes.end(), names.begin(), names.end());
  std::ranges::sort(expected);
  const auto result =
      SelectFrontend(bytes)->Visit(bytes, [&](const Backend& backend) {
        CHECK(backend.Functions().size() == 1);
        const auto& fn = backend.Functions().front();
        CHECK(fn.name == "primary");
        CHECK(std::ranges::equal(fn.aliases, expected));
        CHECK(std::holds_alternative<Source>(backend.Recover(0)));
        return 0;
      });
  CHECK(std::get<int>(result) == 0);
}
void CheckLocalSymbolBoundary(bool big, std::uint8_t table_type) {
  auto bytes = Object(big);
  bytes[big ? 263 : 260] = table_type;
  bytes[364] = 0x02;  // STB_LOCAL | STT_FUNC
  const auto local_count_byte = big ? 303 : 300;  // Low byte of sh_info.
  bytes[local_count_byte] = 2;
  const auto* factory = SelectFrontend(bytes);
  CHECK(factory);
  auto visit = [&] {
    return factory->Visit(bytes, [](const Backend& backend) {
      CHECK(backend.Functions().size() == 1);
      return 0;
    });
  };
  CHECK(std::get<int>(visit()) == 0);
  bytes[local_count_byte] = 3;
  const auto failure = std::get<Failure>(visit());
  CHECK(failure.stage == Stage::kFormat && failure.reason == "symbol_table");

  // Even an undefined symbol skipped by code discovery must belong to
  // the correct partition. Keep its global binding and vary only sh_info.
  bytes[364] = 0x12;
  bytes[big ? 367 : 366] = 0;
  bytes[big ? 383 : 376] = 0;
  bytes[local_count_byte] = 1;
  auto undefined = [&] {
    return factory->Visit(bytes, [](const Backend& backend) {
      CHECK(backend.Functions().empty());
      return 0;
    });
  };
  CHECK(std::get<int>(undefined()) == 0);
  bytes[local_count_byte] = 2;
  const auto misplaced = std::get<Failure>(undefined());
  CHECK(misplaced.stage == Stage::kFormat &&
        misplaced.reason == "symbol_binding");
}
void CheckCallBinding(bool big) {
  auto bytes = Object(big, true);
  const auto* factory = SelectFrontend(bytes);
  CHECK(factory);
  auto visit = [&](std::uint8_t info, std::uint8_t local_count) {
    bytes[428] = info;  // Symbol 1, st_info
    bytes[big ? 303 : 300] = local_count;
    return factory->Visit(bytes, [](const Backend& backend) {
      CHECK(backend.Functions().size() == 1);
      const auto& function = backend.Functions().front();
      if (function.refusal == "unresolved_relocation") {
        CHECK(function.calls.empty());
        return 0;
      }
      CHECK(function.refusal.empty() && function.calls.size() == 1);
      const auto& call = function.calls.front();
      CHECK(call.offset == 0 && !call.tail);
      CHECK(call.target.section == 1 && call.target.offset == 0);
      return 1;
    });
  };
  CHECK(std::get<int>(visit(0x02, 2)) == 1);  // Local function
  CHECK(std::get<int>(visit(0x12, 1)) == 0);  // Global function
  CHECK(std::get<int>(visit(0x22, 1)) == 0);  // Weak function
  for (auto failure : {std::get<Failure>(visit(0x12, 2)),
                       std::get<Failure>(visit(0x02, 1))}) {
    CHECK(failure.stage == Stage::kFormat && failure.reason == "symbol_binding");
  }
}
void CheckSymbolStrings(bool big, std::uint8_t table_type) {
  auto bytes = Object(big);
  bytes[big ? 263 : 260] = table_type;
  const auto* factory = SelectFrontend(bytes);
  CHECK(factory);
  auto visit = [&] {
    return factory->Visit(bytes, [](const Backend& backend) {
      CHECK(backend.Functions().size() == 1);
      return 0;
    });
  };
  // The name at index 1 stays intact when only the leading NUL is lost.
  CHECK(std::get<int>(visit()) == 0);
  for (auto boundary : {328, 330}) {
    bytes[boundary] = 'x';
    const auto failure = std::get<Failure>(visit());
    CHECK(failure.stage == Stage::kFormat && failure.reason == "symbol_strings");
    bytes[boundary] = 0;
  }
  // A single NUL serves both boundaries for an unnamed symbol.
  bytes[big ? 231 : 224] = 1;  // sh_size
  bytes[big ? 363 : 360] = 0;  // st_name
  CHECK(std::get<int>(visit()) == 0);
}
std::string Run(bool big) {
  auto bytes = Object(big);
  const auto* factory = SelectFrontend(bytes);
  CHECK(factory);
  std::string text;
  auto visited = factory->Visit(bytes, [&](const Backend& backend) {
    CHECK(backend.Describe().order ==
          (big ? ByteOrder::kBig : ByteOrder::kLittle));
    CHECK(backend.Functions().size() == 1);
    CHECK(backend.Functions()[0].code.data() == bytes.data() + 320);
    CHECK(backend.Functions()[0].name == "f");
    CHECK(std::get<Failure>(backend.Recover(1)).stage == Stage::kRange);
    auto run = [&] { return std::get<Source>(backend.Recover(0)).text; };
    auto parallel = std::async(std::launch::async, run);
    text = run();
    CHECK(parallel.get() == text);
    return 7;
  });
  CHECK(std::get<int>(visited) == 7);
  return text;
}
void CheckInitialText() {
  struct Image final : Backend {
    std::vector<std::uint8_t> data;
    Description Describe() const override { return {}; }
    std::span<const Function> Functions() const override { return {}; }
    Result Recover(std::size_t, std::vector<FunctionArgument>*, RecoveryEvidence*) const override {
      std::abort();
    }
    std::optional<EntryRegion> RecoverEntry(std::size_t) const override { return {}; }
    Bytes ReadOnlyData(VirtualAddress address) const override {
      return address.value < data.size() ? Bytes(data).subspan(address.value) : Bytes{};
    }
  };
  ReadingInput input{0, 0, 0, 64, {}, ReadingInput::Evaluation::kImmutable};
  for (const std::string_view bad : {"\x80", "\xc0\x80", "\xc1\xbf", "\xc2\x85",
                                     "\xe0\x80\x80", "\xed\xa0\x80", "\xf0\x80\x80\x80",
                                     "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\xff",
                                     "\xd8\x9c", "\xe2\x80\x8e", "\xe2\x80\xa8",
                                     "\xe2\x80\xae", "\xe2\x81\xa6", "\xe2\x82", "\xf0\x90"}) {
    Image image;
    image.data.assign(bad.begin(), bad.end());
    input.pc_address = TargetLoad::TableBase{0, 0, 0};
    CHECK(!InitialTextIndex(image).Observe(VirtualAddress{0}, input));
    image.data.insert(image.data.end(), {'z', 0});
    InitialTextIndex index(image);
    CHECK(!index.Observe(VirtualAddress{0}, input));
    input.pc_address = TargetLoad::TableBase{bad.size(), 0, 0};
    const auto tail = index.Observe(VirtualAddress{0}, input);
    CHECK(tail && tail->ascii && tail->text == "z");
  }
  for (unsigned n : {200, 201, 402, 804, 1608}) {
    // Cache a suffix before the lead byte, or query inside a cached scalar.
    Image mixed;
    for (unsigned i = 0; i < n; ++i)
      mixed.data.insert(mixed.data.end(), {0xe4, 0xb8, 0xad, 'a'});
    mixed.data.push_back(0);
    for (bool reverse : {false, true}) {
      InitialTextIndex index(mixed);
      for (unsigned i = 0; i < 4 * n; ++i) {
        const unsigned offset = reverse ? 4 * n - 1 - i : i;
        input.pc_address = TargetLoad::TableBase{offset, 0, 0};
        const auto result = index.Observe(VirtualAddress{0}, input);
        CHECK(bool(result) == (offset % 4 == 0 || offset % 4 == 3));
        if (result) {
          CHECK(result->ascii == (offset == 4 * n - 1));
          CHECK(result->text.size() == 4 * n - offset);
        }
      }
    }
    for (int stop : {-1, 1, 0}) {
      Image image;
      image.data.assign(n, 'x');
      if (stop >= 0) image.data.push_back(stop);
      image.data.push_back('z');
      if (stop >= 0) image.data.push_back(0);
      for (bool reverse : {false, true}) {
        InitialTextIndex index(image);
        for (unsigned i = 0; i <= n; ++i) {
          const auto offset = reverse ? n - i : i;
          input.pc_address = TargetLoad::TableBase{offset, 0, 0};
          auto text = index.Observe(VirtualAddress{0}, input);
          CHECK(bool(text) == (stop == 0 && offset < n));
          if (text) CHECK(text->text.size() == n - offset && text->coordinate.address == offset);
        }
        input.pc_address = TargetLoad::TableBase{n + 1, 0, 0};
        auto tail = index.Observe(VirtualAddress{0}, input);
        CHECK(bool(tail) == (stop >= 0));
        if (tail) CHECK(tail->text == "z");
        input.pc_address = TargetLoad::TableBase{0, 0, 12};
        auto page = index.Observe(VirtualAddress{1}, input);
        CHECK(bool(page) == (stop == 0));
        if (page) CHECK(page->coordinate.bias_alignment == 4096 && page->text.size() == n);
        input.pc_address = TargetLoad::TableBase{0};
        CHECK(!index.Observe(VirtualAddress{0}, input));
      }
    }
  }
}

void CheckProcedureEntries() {
  struct Image final : Backend {
    Function body{VirtualAddress{32}, Evidence::kDefinedFunction, "primary", {}, {}};
    mutable unsigned queries = 0;
    mutable unsigned reads = 0;
    std::uint64_t target = 32;
    std::vector<RelativeCodeSlot> InitialCodeSlots(VirtualAddress slot, unsigned stride,
                                                   std::uint64_t upper) const override {
      CHECK(stride == 8 && !upper);
      ++reads;
      if (slot.value == 512) return {{0, {target}}};
      if (slot.value == 520) return {{0, {36}}};
      if (slot.value == 528) return {{0, {40}}};
      if (slot.value == 536) return {{1, {32}}};
      if (slot.value == 544) return {{0, {32}}, {0, {36}}};
      return {};
    }
    Description Describe() const override { return {}; }
    std::span<const Function> Functions() const override { return {&body, 1}; }
    Result Recover(std::size_t, std::vector<FunctionArgument>*, RecoveryEvidence*) const override {
      std::abort();
    }
    std::optional<EntryRegion> RecoverEntry(std::size_t) const override { return {}; }
    std::optional<CodeLocation> LocateCode(VirtualAddress address) const override {
      ++queries;
      if (address.value == 32 || address.value == 36) return CodeLocation{0, address.value - 32};
      return {};
    }
  } image;
  image.body.aliases = {"alternate"};
  image.body.preemptible = true;
  image.body.versioned_symbols = {{3, "alternate", "V1", true, true},
                                  {5, "alternate", "V2", false, true}};
  ProcedureEntries entries(image);
  ProcedureDefinition slot{5, {512}, {32}, "alternate", true};
  const auto newer = entries.Find(slot);
  CHECK(newer && newer->function == 0 && newer->version == &image.body.versioned_symbols[1]);
  slot.symbol_index = 3;
  const auto older = entries.Find(slot);
  CHECK(older && older->version == &image.body.versioned_symbols[0]);
  slot.weak = false;
  const auto mismatch = entries.Find(slot);
  CHECK(mismatch && !mismatch->version);
  slot.name = "unknown";
  CHECK(!entries.Find(slot));
  slot.name = "primary";
  const auto primary = entries.Find(slot);
  CHECK(primary && !primary->version && image.queries == 1);
  for (auto at : {36u, 40u, 36u, 40u}) {
    slot.definition = {at};
    CHECK(!entries.Find(slot));
  }
  CHECK(image.queries == 3);
  for (unsigned i = 0; i < 2; ++i) {
    const auto initial = entries.FindInitialPointer({512});
    const auto interior = entries.FindInitialPointer({520});
    const auto unknown = entries.FindInitialPointer({528});
    CHECK(initial && initial->target.value == 32 && initial->location && !initial->location->offset);
    CHECK(interior && interior->location && interior->location->offset == 4);
    CHECK(unknown && unknown->target.value == 40 && !unknown->location);
    for (auto at : {513u, 536u, 544u, 552u}) CHECK(!entries.FindInitialPointer({at}));
  }
  CHECK(image.queries == 3 && image.reads == 6);
  for (unsigned count : {200, 201, 402, 804}) {
    Function source{VirtualAddress{16}, Evidence::kDefinedFunction, "sender", {}, {}};
    EntryRegion region{};
    auto& nodes = region.target_sources.nodes;
    nodes.emplace_back(TargetLoad::TableBase{16, 0});
    nodes.emplace_back(TargetLoad::TableBase{20, 0});  // interior
    for (unsigned i = 2; i < count; ++i)
      nodes.emplace_back(TargetSources::Merge{{i - 2, i - 1}});
    RegisterDestination reg{9, false, ExitFrame::kRestored};
    reg.target_source = count - 1;
    for (unsigned i = 0; i < count; ++i)
      region.stops.push_back({4 * i, EntryStop::Kind::kJump, reg});
    const auto plan = [&] { return EntryJumpPlan::From(source, 1, region, nullptr, entries); };
    const auto full = plan();
    CHECK(full.sites.size() == count && full.order.size() == count - 1);
    CHECK(full.order.front().target && full.order.front().target->function == 0 &&
          full.order.front().target->address == 32 && full.order.back().source == count - 1);
    CHECK(EntryJumpPlan::From(source, 0, region, nullptr, entries).sites.empty());
    nodes[0] = TargetSources::Merge{{count - 1, 1}};
    CHECK(plan().sites.empty());
    nodes[0] = TargetLoad::TableBase{16, 0};
    auto& only = region.stops.front();
    region.stops.resize(1);
    only.kind = EntryStop::Kind::kCall;
    CHECK(plan().sites.empty());
    only.kind = EntryStop::Kind::kJump;
    auto& jump = std::get<RegisterDestination>(only.destination);
    jump.authenticated = true;
    CHECK(plan().sites.empty());
    jump.authenticated = false;
    CHECK(plan().sites.size() == 1);
    source.exceptions = std::make_shared<ExceptionTable>();
    CHECK(plan().sites.empty());
    CHECK(image.queries == 3 && image.reads == 6);
  }
  ReadingCall direct{0, false};
  direct.address = VirtualAddress{32};
  direct.symbol = "primary";
  CHECK(!entries.FindPreemptible(direct));
  direct.preemptible = true;
  CHECK(entries.FindPreemptible(direct) == 0);
  direct.symbol = "alternate";
  CHECK(!entries.FindPreemptible(direct));
  direct.symbol = "primary";
  direct.address = VirtualAddress{36};
  CHECK(!entries.FindPreemptible(direct));
  direct.address = VirtualAddress{32};
  direct.function = 0;
  CHECK(!entries.FindPreemptible(direct));
  direct.function.reset();
  direct.requires_preservation = true;
  CHECK(!entries.FindPreemptible(direct));
  direct.requires_preservation = false;
  CHECK(entries.FindPreemptible(direct) == 0 && image.queries == 3);
  Image other;
  CHECK(!ProcedureEntries(other).FindPreemptible(direct));
  other.queries = 0;
  other.body.name = "different";
  slot.definition = {32};
  CHECK(!ProcedureEntries(other).Find(slot) && other.queries == 1);
  other.target = 36;
  const auto changed = ProcedureEntries(other).FindInitialPointer({512});
  CHECK(changed && changed->target.value == 36 && other.reads == 1 && other.queries == 2);

  for (unsigned count : {200u, 201u, 402u, 804u}) {
    Image many;
    std::vector<std::string> names;
    for (unsigned i = 0; i < count; ++i) names.push_back("alias_" + std::to_string(1000 + i));
    for (unsigned i = 0; i < count; ++i) {
      many.body.aliases.push_back(names[i]);
      many.body.versioned_symbols.push_back({2 * i + 1, names[i], "PUBLIC", false, false});
    }
    ProcedureEntries references(many);
    for (auto i = count; i-- > 0;) {
      ProcedureDefinition alias{2 * i + 1, {512 + 8 * i}, {32}, names[i]};
      const auto match = references.Find(alias);
      CHECK(match && match->version == &many.body.versioned_symbols[i]);
      ++alias.symbol_index;
      const auto gap = references.Find(alias);
      CHECK(gap && !gap->version);
    }
    CHECK(many.queries == 1);
  }
}

// A caller can use only the last pre-publication observation of a callee.
struct ContinuationBackend final : Backend {
  Description Describe() const override { return {}; }
  std::vector<Function> functions;
  std::vector<ProfileDefinition> definitions;
  mutable std::vector<unsigned> visits;
  std::span<const Function> Functions() const override { return functions; }
  std::optional<ProfileDefinition> RecoverProfileDefinition(
      std::string_view profile, std::size_t id, DefinitionBinding binding,
      RecoveryEvidence* evidence) const override {
    if (binding == DefinitionBinding::kAssumeLocal) return {};
    CHECK(profile == "test" && ++visits.at(id) == 1);
    if (definitions.at(id).text.empty()) {
      if (evidence) evidence->verification.refusal = Failure{4, "missing"};
      return {};
    }
    return definitions.at(id);
  }
  Result Recover(std::size_t, std::vector<FunctionArgument>*, RecoveryEvidence*) const override {
    std::abort();
  }
  std::optional<EntryRegion> RecoverEntry(std::size_t) const override { return {}; }
  std::optional<CheckedSource> RecoverChecked(
      std::size_t id, std::span<const std::size_t> children, RecoveryEvidence*) const override {
    CHECK(children.size() == 1 && (!chain || children.front() == id + 1));
    CheckedSource result{};
    result.dependencies.push_back(substitute ? children.front() + 1 : children.front());
    return result;
  }
  bool chain = true;
  bool substitute = false;
  std::optional<CheckedSource> RenderEnvironmentReturn(
      std::size_t, std::size_t instructions) const override {
    CheckedSource result{};
    result.body.instructions = instructions;
    return result;
  }
};

void CheckProfileDependencies() {
  for (unsigned n : {200u, 201u, 400u, 800u}) {
    ContinuationBackend backend;
    backend.functions.resize(n + 4);
    backend.definitions.resize(n + 4);
    backend.visits.resize(n + 4);
    for (unsigned i = 0; i < n; ++i)
      backend.definitions[i] = {"body", {(i + 1) % n, (i + 1) % n}};
    backend.definitions[n] = {"bad", {0, n + 1}};
    backend.definitions[n + 1] = {"cycle", {n, n + 2}};
    backend.definitions[n + 3] = {"wrapper", {0, 1}};
    std::vector<std::size_t> refused;
    ProfileDependencies module(backend, DefinitionBinding::kSelected,
        [&](std::size_t id, const RecoveryEvidence& evidence) {
          CHECK(evidence.verification.refusal->offset == 4);
          refused.push_back(id);
        });
    CHECK(!module.Add("test", std::array<std::size_t, 1>{n}));
    CHECK(!module.Add("test", std::array<std::size_t, 1>{n + 1}));
    CHECK(!module.Add("test", std::array<std::size_t, 2>{0, n + 4}));
    CHECK(!module.Add("other", std::array<std::size_t, 1>{0}));
    using Calls = RecoveryEvidence::ConditionalBody::Calls;
    CHECK(!module.AddCall(n, Calls{"test", {0, n + 1}}, "bad"));
    CHECK(!module.AddCall(n + 3, Calls{"other", {0, 1}}, "wrapper"));
    CHECK(!module.AddCall(n + 3, Calls{"test", {1, 0}}, "wrapper"));
    CHECK(!module.AddCall(n + 3, Calls{"test", {0, 1}}, "stale"));
    CHECK(module.Used().empty());
    CHECK(module.AddCall(n + 3, Calls{"test", {0, 1}}, "wrapper"));
    CHECK(module.Used().size() == n + 1);
    CHECK(module.AddCall(0, Calls{"test", {1, 1}}, "body"));
    ProfileDependencies local(backend, DefinitionBinding::kAssumeLocal);
    CHECK(!local.AddCall(0, Calls{"test", {1, 1}}, "body") && local.Used().empty());
    CHECK(!module.AddCall(0, Calls{"test", {1}}, "body"));
    CHECK(module.Add("test", std::array<std::size_t, 2>{n + 3, 1}));
    CHECK(module.Add("test", std::array<std::size_t, 2>{0, 0}));
    CHECK(module.Used().size() == n + 1 && module.Used().front() == n + 3);
    CHECK(!module.Add("test", std::array<std::size_t, 1>{n + 2}));
    CHECK(refused == std::vector<std::size_t>{n + 2});
    for (auto count : backend.visits) CHECK(count == 1);
    for (auto id : module.Used()) CHECK(id < n || id == n + 3);
    const auto owned = std::move(module).ReleaseUsed();
    CHECK(owned.size() == n + 1 && owned.at(n + 3).text == "wrapper");
    CHECK(owned.at(0).targets == backend.definitions[0].targets);
    CHECK(!owned.contains(n) && !owned.contains(n + 1) && !owned.contains(n + 2));
  }
}

// Compare the incremental queue with a fresh closure for all four-entry
// schedules. Each entry is absent, checked, waiting for dispatch, a
// published dispatch, an environment guard or a caller of another entry.
void CheckContinuationClosure() {
  ContinuationBackend backend;
  backend.chain = false;
  SemanticVerification proof{};
  proof.closed = proof.environment_return_candidate = true;
  Source body{};
  body.instructions = 1;
  constexpr unsigned count = 4;
  using Set = std::array<bool, count>;
  for (unsigned pattern = 0; pattern < (1u << (3 * count)); ++pattern) {
    auto role = [pattern](unsigned id) { return (pattern >> (3 * id)) & 7u; };
    auto target = [&](unsigned id) { return (id + role(id) - 4) % count; };
    auto closure = [&](bool dispatched) {
      Set available{}, used{};
      for (unsigned id = 0; id < count; ++id)
        available[id] = role(id) == 1 || (dispatched && role(id) == 3);
      for (unsigned pass = 0; pass < count; ++pass) {
        for (unsigned id = 0; id < count; ++id) {
          if (role(id) < 5) continue;
          const auto child = target(id);
          if (role(child) == 4) used[child] = true;
          available[id] = available[child] || used[child];
        }
      }
      for (unsigned id = 0; id < count; ++id) available[id] |= used[id];
      return available;
    };
    CheckedContinuations queue;
    Set actual{};
    std::vector<std::size_t> published;
    for (unsigned id = 0; id < count; ++id) queue.ObserveChecked(id);
    for (unsigned id = count; id-- > 0;) {
      CallSummary edge{};
      switch (role(id)) {
        case 0: CHECK(!queue.Observe(id, edge)); break;
        case 1: queue.ObserveChecked(id); actual[id] = true; break;
        case 2: queue.AwaitDispatch(id); break;
        case 3: queue.AwaitDispatch(id); published.push_back(id); break;
        case 4: queue.ObserveBody(id, proof, body); break;
        default:
          edge.decoded = true;
          edge.calls = {{0, false, {}, VirtualAddress{512}, target(id)}};
          CHECK(queue.Observe(id, edge));
      }
    }
    auto emit = [&](std::size_t id, const CheckedSource& source) {
      CHECK(!actual.at(id));
      if (role(id) >= 5) {
        CHECK(source.dependencies.size() == 1 && source.dependencies.front() == target(id));
        CHECK(actual[target(id)]);
      } else CHECK(role(id) == 4);
      actual[id] = true;
      return true;
    };
    CHECK(queue.Prepare(backend, emit));
    CHECK(actual == closure(false));
    const auto frozen = queue.DispatchEntries();
    CHECK(std::ranges::is_sorted(frozen) && frozen.size() == static_cast<std::size_t>(std::ranges::count(actual, true)));
    for (unsigned id = 0; id < count; ++id)
      CHECK(std::ranges::binary_search(frozen, id) == actual[id]);
    for (auto id : published) actual[id] = true;
    CHECK(std::move(queue).Finish(emit, published));
    CHECK(actual == closure(true));
  }
}

void CheckSummaryRefresh() {
  ContinuationBackend backend;
  SemanticVerification proof{};
  proof.closed = proof.environment_return_candidate = true;
  Source body{};
  body.instructions = 7;
  CallSummary edge{};
  edge.decoded = true;
  edge.calls = {{0, false, {}, VirtualAddress{512}, 1}};
  const auto emit = [](std::size_t id, const CheckedSource& source) {
    return id == 0 || source.body.instructions == 7;
  };
  const auto refresh = [&](auto change, bool available = false) {
    CheckedContinuations queue;
    CHECK(queue.Observe(0, edge));
    queue.ObserveBody(1, proof, body);
    change(queue);
    CHECK(queue.Prepare(backend, emit));
    if (available) CHECK(std::ranges::equal(queue.DispatchEntries(), std::array{0u, 1u}));
    else CHECK(queue.DispatchEntries().empty());
  };
  refresh([&](auto& queue) {
    auto latest = proof;
    latest.closed = false;
    queue.ObserveBody(1, latest, body);
  });
  refresh([&](auto& queue) {
    auto latest = proof;
    latest.environment_return_candidate = false;
    queue.ObserveBody(1, latest, body);
  });
  refresh([&](auto& queue) { queue.ObserveBody(1, proof, Source{}); });
  refresh([&](auto& queue) {
    auto other = body;
    other.instructions = 9;
    queue.ObserveBody(1, proof, other);
    queue.ObserveBody(1, proof, body);
  }, true);
  refresh([](auto& queue) { CHECK(!queue.Observe(1, CallSummary{})); });
  refresh([](auto& queue) { queue.AwaitDispatch(1); });

  // A later independent guard supersedes a pending dispatch or an
  // exact request. Neither can hide the guard from its callers.
  for (bool pending_dispatch : {false, true}) {
    CheckedContinuations queue;
    auto back = edge;
    back.calls.front().function = 0;
    CHECK(queue.Observe(0, edge));
    if (pending_dispatch) queue.AwaitDispatch(1);
    else CHECK(queue.Observe(1, back));
    queue.ObserveChecked(3);
    queue.ObserveChecked(1);
    queue.ObserveChecked(1);
    CHECK(queue.DispatchEntries().empty());
    CHECK(queue.Prepare(backend, emit));
    CHECK(std::ranges::equal(queue.DispatchEntries(), std::array{0u, 1u, 3u}));
  }
  {
    CheckedContinuations queue;
    CHECK(queue.Observe(0, edge));
    queue.ObserveChecked(1);
    queue.AwaitDispatch(1);
    std::vector<std::size_t> emitted;
    auto collect = [&](auto id, const auto&) { emitted.push_back(id); return true; };
    CHECK(queue.Prepare(backend, collect));
    CHECK(queue.DispatchEntries().empty() && emitted.empty());
    const std::size_t published[]{1, 1};
    CHECK(std::move(queue).Finish(collect, published));
    CHECK(emitted == std::vector<std::size_t>{0});
    CHECK(queue.DispatchEntries().empty());
  }
  {
    CheckedContinuations queue;
    CHECK(queue.Observe(0, edge));
    queue.ObserveChecked(1);
    queue.ObserveChecked(2);
    backend.substitute = true;
    CHECK(!queue.Prepare(backend, [](auto, const auto&) { std::abort(); return true; }));
    CHECK(queue.DispatchEntries().empty());
    backend.substitute = false;
  }

  // A dispatch placeholder and an exact dependency must not coexist.
  for (bool dispatch : {false, true}) {
    CheckedContinuations queue;
    queue.ObserveBody(1, proof, body);
    queue.AwaitDispatch(0);
    CHECK(queue.Observe(0, edge));
    if (dispatch) queue.AwaitDispatch(0);
    CHECK(queue.Prepare(backend, emit));
    if (dispatch) CHECK(queue.DispatchEntries().empty());
    else CHECK(std::ranges::equal(queue.DispatchEntries(), std::array{0u, 1u}));
    const std::size_t published = 0;
    CHECK(std::move(queue).Finish(emit, {&published, 1}));
    CHECK(queue.DispatchEntries().empty());
    CHECK(!std::move(queue).Finish(emit, {}));
  }
  for (bool repeat : {false, true}) {
    CheckedContinuations queue;
    queue.AwaitDispatch(1);
    CHECK(queue.Observe(0, edge));
    CHECK(queue.Prepare(backend, emit));
    if (repeat) CHECK(!queue.Prepare(backend, emit));
    else queue.ObserveBody(1, proof, body);
    const std::size_t published = 1;
    CHECK(!std::move(queue).Finish(emit, {&published, 1}));
    CHECK(queue.DispatchEntries().empty());
  }

  // No cycle can publish itself. Replacing one member with a verified
  // body before freeze breaks the cycle without retaining the back edge.
  for (bool replace : {false, true}) {
    CheckedContinuations queue;
    auto back = edge;
    back.calls.front().function = 0;
    CHECK(queue.Observe(0, edge));
    CHECK(queue.Observe(1, back));
    queue.ObserveBody(2, proof, body);
    if (replace) queue.ObserveBody(1, proof, body);
    CHECK(queue.Prepare(backend, emit));
    if (replace) CHECK(std::ranges::equal(queue.DispatchEntries(), std::array{0u, 1u}));
    else CHECK(queue.DispatchEntries().empty());
  }
  {
    CheckedContinuations queue;
    CHECK(queue.Observe(0, edge));
    queue.ObserveBody(1, proof, body);
    CHECK(!queue.Prepare(backend, [&](auto id, const auto&) {
      CHECK(id == 1);
      queue.ObserveBody(1, SemanticVerification{}, body);
      return true;
    }));
    CHECK(queue.DispatchEntries().empty());
  }

  MappingEffects effects;
  ReadingCallPosition site{};
  site.local_entry = 1;
  const auto present = [&] {
    bool found = false;
    effects.Visit({&site, 1}, [&](const auto&, const auto& actions) {
      CHECK(actions.map && !actions.unmap);
      found = true;
    });
    return found;
  };
  MappingRequest request{};
  request.action = MappingRequest::Action::kMap;
  effects.Observe(1, MappingEffects::Scope::kFunction, {&request, 1});
  CHECK(present());
  effects.Observe(1, MappingEffects::Scope::kEntryRegion, {});
  CHECK(!present());
}
}  // namespace
int main() {
  CheckInitialText();
  CheckSummaryRefresh();
  CheckContinuationClosure();
  CheckProfileDependencies();
  CheckProcedureEntries();
  {
    using enum ExceptionDecision;
    ExceptionTable table;
    table.verified = true;
    table.actions = {{2, 0, HandlerKind::kCatchAll, 0, true},
                     {1, 1, HandlerKind::kDirect, 128, true},
                     {0, 2, HandlerKind::kCleanup, 0, true},
                     {3, 0, HandlerKind::kIndirect, 256, true}};
    ExceptionRoute route{4, 8, 16, 3};
    unsigned queries = 0;
    std::optional<bool> answer;
    auto match = [&](const ExceptionAction& item) {
      ++queries;
      CHECK(item.address == (item.kind == HandlerKind::kDirect ? 128u : 256u));
      return answer;
    };
    const auto unresolved = table.Select(route, match);
    CHECK(unresolved.decision == kUnknown && !unresolved.landing_offset && unresolved.selector == 1);
    answer = true;
    const auto caught = table.Select(route, match);
    CHECK(caught.decision == kCatch && caught.selector == 1 && caught.landing_offset == 16);
    answer = false;
    CHECK(table.Select(route, match).selector == 2);
    const auto cleanup = table.Select(route, match, true);
    CHECK(cleanup.decision == kCleanup && cleanup.landing_offset == 16 && !cleanup.selector);
    CHECK(queries == 3);
    route.action = 4;
    CHECK(table.Select(route, match).decision == kPropagate);
    answer = true;
    CHECK(table.Select(route, match).selector == 3);
    CHECK(table.Select(route, match, true).decision == kPropagate);
    table.verified = false;
    CHECK(table.Select(route, match).decision == kUnknown);
    table.verified = true;
    CHECK(table.Select({4, 8, 0, 4}, match).decision == kUnknown);
    CHECK(table.Select({4, 8, 0, 0}, match).decision == kPropagate);
    table.actions.back().next = 4;
    CHECK(table.Select(route, match).decision == kUnknown);
    CHECK(queries == 5);
    const auto& direct = table.actions[1];
    const auto& slot = table.actions.back();
    unsigned reads = 0;
    std::optional<std::uint64_t> pointer;
    auto read = [&](std::uint64_t address) {
      CHECK(address == 4352);
      ++reads;
      return pointer;
    };
    ExceptionTypeBinding binding{true, 4096};
    CHECK(binding.Resolve(direct, read) == 4224);
    CHECK(!binding.Resolve(table.actions.front(), read));
    CHECK(!binding.Resolve(slot, read));
    pointer = 0;
    CHECK(!binding.Resolve(slot, read));
    pointer = 64;
    CHECK(binding.Resolve(slot, read) == 64);
    pointer = 96;
    CHECK(binding.Resolve(slot, read) == 96);
    binding.load_bias = UINT64_MAX - 255;
    CHECK(!binding.Resolve(slot, read));
    binding.load_bias.reset();
    CHECK(!binding.Resolve(slot, read));
    binding = {false, 4096};
    CHECK(!binding.Resolve(slot, read));
    binding.load_bias = 0;
    CHECK(binding.Resolve(direct, read) == 128);
    CHECK(reads == 4);
  }
  auto bytes = Object(false);
  CHECK(!SelectFrontend({}));
  for (unsigned n = 1; n < 64; ++n) {
    auto prefix = Bytes(bytes).first(n);
    auto* factory = SelectFrontend(prefix);
    CHECK(factory);
    CHECK(std::get<Failure>(factory->Visit(prefix, [](const Backend&) {
            return 0;
          })).stage == Stage::kFormat);
  }
  bytes[2] = 'X';
  CHECK(!SelectFrontend(bytes));
  const auto source = Run(false);
  CHECK(source.find("u32 scalar_0(u32 input0)") != std::string::npos);
  CHECK(source.find("return input0 + 1u;") != std::string::npos);
  CHECK(source.find("s.x0 = scalar_0(u32(s.x0));") != std::string::npos);
  CHECK(source == Run(true));
  for (bool big : {false, true}) {
    for (std::uint8_t type : std::array<std::uint8_t, 2>{2, 11}) {
      // SHT_SYMTAB and SHT_DYNSYM share the same string table contract.
      CheckLocalSymbolBoundary(big, type);
      CheckSymbolStrings(big, type);
    }
    CheckCallBinding(big);
    for (unsigned n : {200, 201, 402, 804}) CheckFunctionAliases(big, n);
    auto memory = Object(big);
    // LDR X0,[X1]. Decode the same instruction but request different data
    // order.
    memory[320] = 0x20;
    memory[321] = 0;
    memory[322] = 0x40;
    memory[323] = 0xf9;
    auto result =
        SelectFrontend(memory)->Visit(memory, [&](const Backend& backend) {
          const auto text = std::get<Source>(backend.Recover(0)).text;
          CHECK(text.find(big ? "s.load_be<64>" : "s.load_le<64>") !=
                std::string::npos);
          return 0;
        });
    CHECK(std::get<int>(result) == 0);
  }
}
