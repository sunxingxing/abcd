// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/artifact/call_binding.h"
#include "abcd/artifact/frontend.h"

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
// A caller can use only the last pre-publication observation of a callee.
struct ContinuationBackend final : Backend {
  Description Describe() const override { return {}; }
  std::span<const Function> Functions() const override { return {}; }
  Result Recover(std::size_t, std::vector<FunctionArgument>*, RecoveryEvidence*) const override {
    std::abort();
  }
  std::optional<EntryRegion> RecoverEntry(std::size_t) const override { return {}; }
  std::optional<CheckedSource> RecoverChecked(
      std::size_t id, std::span<const std::size_t> children) const override {
    CHECK(children.size() == 1 && children.front() == id + 1);
    CheckedSource result{};
    result.dependencies.push_back(children.front());
    return result;
  }
  std::optional<CheckedSource> RenderEnvironmentReturn(
      std::size_t, std::size_t instructions) const override {
    CheckedSource result{};
    result.body.instructions = instructions;
    return result;
  }
};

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
    std::vector<std::size_t> checked;
    CHECK(queue.Observe(0, edge));
    queue.ObserveBody(1, proof, body);
    change(queue);
    CHECK(queue.Prepare(backend, checked, emit));
    if (available) CHECK((checked == std::vector<std::size_t>{0, 1}));
    else CHECK(checked.empty());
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

  // A dispatch placeholder and an exact dependency must not coexist.
  for (bool dispatch : {false, true}) {
    CheckedContinuations queue;
    std::vector<std::size_t> checked;
    queue.ObserveBody(1, proof, body);
    queue.AwaitDispatch(0);
    CHECK(queue.Observe(0, edge));
    if (dispatch) queue.AwaitDispatch(0);
    CHECK(queue.Prepare(backend, checked, emit));
    if (dispatch) CHECK(checked.empty());
    else CHECK((checked == std::vector<std::size_t>{0, 1}));
    const std::size_t published = 0;
    CHECK(std::move(queue).Finish(backend, checked, emit, {&published, 1}));
    if (dispatch) CHECK(checked == std::vector<std::size_t>{0});
    else CHECK((checked == std::vector<std::size_t>{0, 1}));
    CHECK(!std::move(queue).Finish(backend, checked, emit, {}));
  }
  for (bool repeat : {false, true}) {
    CheckedContinuations queue;
    std::vector<std::size_t> checked;
    queue.AwaitDispatch(1);
    CHECK(queue.Observe(0, edge));
    CHECK(queue.Prepare(backend, checked, emit));
    if (repeat) CHECK(!queue.Prepare(backend, checked, emit));
    else queue.ObserveBody(1, proof, body);
    const std::size_t published = 1;
    CHECK(!std::move(queue).Finish(backend, checked, emit, {&published, 1}));
    CHECK(checked.empty());
  }

  // No cycle can publish itself. Replacing one member with a verified
  // body before freeze breaks the cycle without retaining the back edge.
  for (bool replace : {false, true}) {
    CheckedContinuations queue;
    std::vector<std::size_t> checked;
    auto back = edge;
    back.calls.front().function = 0;
    CHECK(queue.Observe(0, edge));
    CHECK(queue.Observe(1, back));
    queue.ObserveBody(2, proof, body);
    if (replace) queue.ObserveBody(1, proof, body);
    CHECK(queue.Prepare(backend, checked, emit));
    if (replace) CHECK((checked == std::vector<std::size_t>{0, 1}));
    else CHECK(checked.empty());
  }
  {
    CheckedContinuations queue;
    std::vector<std::size_t> checked;
    CHECK(queue.Observe(0, edge));
    queue.ObserveBody(1, proof, body);
    CHECK(!queue.Prepare(backend, checked, [&](auto id, const auto&) {
      CHECK(id == 1);
      queue.ObserveBody(1, SemanticVerification{}, body);
      return true;
    }));
    CHECK(checked.empty());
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
  CheckSummaryRefresh();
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
