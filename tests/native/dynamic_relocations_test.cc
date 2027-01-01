// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <cstdlib>
#include <iostream>

#include "abcd/artifact/dispatch_table.h"
#include "abcd/artifact/frontend.h"
#include "abcd/elf/image.h"

static_assert(!abcd::artifact::RelativeTarget(UINT64_MAX, 1));
static_assert(!abcd::artifact::RelativeTarget(3, -4));
static_assert(abcd::artifact::RelativeTarget(1ULL << 63, INT64_MIN) == 0);
static_assert(abcd::artifact::RelativeTarget(UINT64_MAX - 4, 4) == UINT64_MAX);

namespace {
using namespace abcd::artifact;
using U64 = std::uint64_t;

// One exported add operation in a read/execute load, plus a read/write
// load containing PT_DYNAMIC and space for runtime slots.
struct SharedObject {
  bool big, sections, jump;
  std::vector<std::uint8_t> bytes = std::vector<std::uint8_t>(1536);
  static constexpr unsigned code = 256, symbols = 272, strings = 320,
                            hash = 328, rela = 352, relr = 376, dynamic = 512,
                            slots = 800, end = 896, sh = 960;
  void Put(unsigned at, unsigned width, U64 value) {
    for (unsigned i = 0; i < width; ++i)
      bytes.at(at + (big ? width - 1 - i : i)) = value >> (8 * i);
  }
  void Program(unsigned index, unsigned type, unsigned flags, unsigned at,
               unsigned size) {
    const auto p = 64 + 56 * index;
    Put(p, 4, type);
    Put(p + 4, 4, flags);
    Put(p + 8, 8, at);
    Put(p + 16, 8, at);
    Put(p + 32, 8, size);
    Put(p + 40, 8, size);
    Put(p + 48, 8, 8);
  }
  void Section(unsigned index, unsigned type, unsigned flags, unsigned at,
               unsigned size, unsigned stride, unsigned link = 0,
               unsigned info = 0) {
    const auto p = sh + 64 * index;
    Put(p + 4, 4, type);
    Put(p + 8, 8, flags);
    Put(p + 16, 8, at);
    Put(p + 24, 8, at);
    Put(p + 32, 8, size);
    Put(p + 40, 4, link);
    Put(p + 44, 4, info);
    Put(p + 56, 8, stride);
  }
  void Tag(unsigned index, unsigned tag, unsigned value) {
    Put(dynamic + index * 16, 8, tag);
    Put(dynamic + index * 16 + 8, 8, value);
  }
  void Initialize() {
    constexpr std::uint8_t ident[] = {127, 'E', 'L', 'F', 2, 1, 1};
    std::ranges::copy(ident, bytes.begin());
    bytes[5] = big ? 2 : 1;
    Put(16, 2, 3);
    Put(18, 2, 183);
    Put(20, 4, 1);
    Put(32, 8, 64);
    Put(52, 2, 64);
    Put(54, 2, 56);
    Put(56, 2, 3);
    Program(0, 1, 5, 0, dynamic);
    Program(1, 1, 6, dynamic, end - dynamic);
    Program(2, 2, 6, dynamic, 224);
    constexpr std::uint8_t body[] = {0, 4, 0, 0x11, 0xc0, 3, 0x5f, 0xd6};
    std::ranges::copy(body, bytes.begin() + code);
    Put(symbols + 24, 4, 1);
    bytes[symbols + 28] = 0x12;
    Put(symbols + 30, 2, 1);
    Put(symbols + 32, 8, code);
    Put(symbols + 40, 8, 8);
    bytes[strings + 1] = 'f';
    Put(hash, 4, 1);
    Put(hash + 4, 4, 2);
    Put(hash + 8, 4, 1);
    Tag(0, 4, hash);
    Tag(1, 5, strings);
    Tag(2, 10, 3);
    Tag(3, 6, symbols);
    Tag(4, 11, 24);
    Tag(5, jump ? 23 : 7, rela);
    Tag(6, jump ? 2 : 8, 24);
    Tag(7, jump ? 20 : 9, jump ? 7 : 24);
    Tag(8, 36, relr);
    Tag(9, 35, 8);
    Tag(10, 37, 8);
    Put(relr, 8, slots + 32);
    if (!sections) return;
    Put(40, 8, sh);
    Put(58, 2, 64);
    Put(60, 2, 7);
    Section(1, 1, 6, code, 8, 0);
    Section(2, 3, 2, strings, 3, 0);
    Section(3, 11, 2, symbols, 48, 24, 2, 1);
    Section(4, 4, 2, rela, 24, 24, 3);
    Section(5, 19, 2, relr, 8, 8);
    Section(6, 6, 3, dynamic, 224, 16, 2);
  }
  void Expect(U64 info, U64 at, std::string_view refusal, int line) {
    Put(rela, 8, at);
    Put(rela + 8, 8, info);
    const auto* factory = SelectFrontend(bytes);
    if (!factory) std::abort();
    auto visit = factory->Visit(bytes, [&](const Backend& backend) {
      if (backend.Functions().size() != 1) return 1;
      auto result = backend.Recover(0);
      if (auto* failure = std::get_if<Failure>(&result))
        return int(refusal.empty() || failure->reason != refusal);
      const auto& source = std::get<Source>(result);
      return int(!refusal.empty() || source.instructions != 2 ||
                 source.text.empty());
    });
    if (visit.index() != 0 || std::get<int>(visit)) {
      std::cerr << "line " << line << " big=" << big << " sections=" << sections
                << " jump=" << jump << " info=" << info << " target=" << at
                << '\n';
      std::exit(1);
    }
  }
};
#define CHECK(x)                                     \
  do {                                               \
    if (!(x)) {                                      \
      std::cerr << "assertion " << __LINE__ << "\n"; \
      std::exit(1);                                  \
    }                                                \
  } while (false)
void CheckTransferCoordinates() {
  using Base = TargetLoad::TableBase;
  const auto page = LoadCoordinate::LinkedTarget(VirtualAddress{0x1ffc}, Base{8, 4, 12});
  CHECK(page && page->address == 0x2008 && page->bias_alignment == 4096);
  CHECK(!LoadCoordinate::LinkedTarget(VirtualAddress{0}, Base{12}));
  CHECK(!LoadCoordinate::LinkedTarget(SectionOffset{}, Base{12, 0}));
  CHECK(!LoadCoordinate::LinkedTarget(VirtualAddress{0}, Base{UINT64_MAX, 0}));
  CHECK(!LoadCoordinate::LinkedTarget(VirtualAddress{UINT64_MAX}, Base{1, 0}));
  CHECK(!LoadCoordinate::LinkedTarget(VirtualAddress{UINT64_MAX}, Base{0, 1}));
  CHECK(!LoadCoordinate::LinkedTarget(VirtualAddress{0}, Base{0, 0, 64}));
  for (unsigned count : {200, 201, 402, 804}) {
    TargetSources sources;
    sources.nodes.emplace_back(Base{0, 0});
    sources.nodes.emplace_back(Base{4, 0});
    sources.nodes.emplace_back(TargetSources::Binary{TargetSources::Binary::Kind::kAdd, 0, 1, 64, {}, {}});
    for (unsigned i = 3; i <= count; ++i)
      sources.nodes.emplace_back(TargetSources::Merge{{i - 1, 1}});
    RegisterDestination reg{8, false};
    reg.target_source = count;
    std::vector<EntryStop> stops(count, {0, EntryStop::Kind::kJump, reg});
    reg.target_source = 0;
    reg.authenticated = true;
    stops.push_back({4, EntryStop::Kind::kCall, reg});
    const auto direct = DirectTargetSources(sources, stops);
    CHECK(!direct[0] && std::ranges::count(direct, true) == count);
    reg.authenticated = false;
    stops.push_back({8, EntryStop::Kind::kCall, reg});
    CHECK(DirectTargetSources(sources, stops)[0]);
  }
}

void CheckInitialTable() {
  TargetLoad load{{0, 0, 5, 3, 32, 8}};
  const LoadCoordinate start{UINT64_MAX - 15, 4096};
  CHECK(!DispatchTableObservation::From(start, load));
  for (auto bytes : {0u, 7u, 17u})
    CHECK(!DispatchTableObservation::From(start, load, bytes));
  const auto object = DispatchTableObservation::From(start, load, 15);
  CHECK(object && object->upper == 0 && !load.index_upper);
  for (U64 count : {200u, 201u, 400u, 800u}) {
    const auto observed = DispatchTableObservation::From({8, 1}, load, count * 8 + 7);
    CHECK(observed && observed->upper == count - 1);
  }
  load.index_upper = 1;
  const auto view = DispatchTableObservation::From(start, load);
  CHECK(view && view->key.address == start.address && view->key.bias_alignment == 4096 &&
        view->key.stride == 8 && view->upper == 1);
  CHECK(!DispatchTableKey::From(VirtualAddress{0}, load));
  CHECK(!DispatchTableObservation::From({8, 0}, load));
  CHECK(!DispatchTableObservation::From({9, 1}, load));
  load.index_upper = 2;
  CHECK(!DispatchTableObservation::From(start, load));
  load.index_upper = 0;
  CHECK(DispatchTableObservation::From(start, load));
  load.scale = 4;
  CHECK(!DispatchTableObservation::From(start, load));
  load.scale = 8;
  load.table_base.emplace();
  CHECK(!DispatchTableObservation::From(start, load));
}

void CheckSparseDeclarations() {
  using Kind = DispatchTableKey::Declaration;
  for (unsigned count : {200u, 201u, 400u, 800u}) {
    ModuleInfo module{};
    auto& writes = module.import_writes.emplace();
    constexpr U64 step = U64{1} << 32;
    for (unsigned i = 0; i < count; ++i) {
      module.pointer_definitions.push_back({i + 1, {i * step}, {16}, "local"});
      writes.push_back({i + 1, {(count - 1 - i) * step + 8}, 1025, 8, 0});
      module.function_slots.push_back(count - 1 - i);
    }
    const DispatchTableKey key{step, 4096, 8};
    const auto upper = (count - 2) * (step / 8);
    unsigned definitions = 0, imports = 0;
    key.VisitDeclarations(module, upper, [&](U64 index, Kind kind, std::size_t id) {
      if (kind == Kind::kDefinition) {
        CHECK(id == ++definitions && index == (id - 1) * (step / 8));
      } else {
        CHECK(id == count - 2 - imports && index == imports * (step / 8) + 1);
        ++imports;
      }
    });
    CHECK(definitions == count - 1 && imports == count - 2);
    const auto reject = [](U64, Kind, std::size_t) { std::abort(); };
    key.VisitDeclarations(module, UINT64_MAX, reject);
    DispatchTableKey{0, 0, 8}.VisitDeclarations(module, upper, reject);
    DispatchTableKey{1, 1, 8}.VisitDeclarations(module, upper, reject);
    DispatchTableKey{0, 1, 4}.VisitDeclarations(module, upper, reject);
    module.incomplete = true;
    key.VisitDeclarations(module, upper, reject);
  }
}

void CheckOffsetTable(SharedObject image) {
  image.Initialize();
  const auto at = SharedObject::dynamic - 8;
  image.Put(at, 4, 0xfffffffe);
  image.Put(at + 4, 4, 1);
  const auto result = SelectFrontend(image.bytes)->Visit(image.bytes, [&](const Backend& backend) {
    CHECK(backend.ReadOnlyData({at}).size() == 8);
    CHECK(backend.ReadOnlyData({SharedObject::dynamic}).empty());
    CHECK(backend.ReadOnlyData({UINT64_MAX}).empty());
    RelativeTableTarget t{};
    t.bits = 32;
    t.shift = 2;
    t.sign = true;
    t.load.index_width = 32;
    t.load.scale = 4;
    t.load.index_upper = 1;
    t.load.table_base = TargetLoad::TableBase{at, 0, 12};
    t.base = {0, 0, 0};
    const Address start = VirtualAddress{SharedObject::code};
    const auto view = RelativeTableView::From(backend, start, t);
    CHECK(view && view->key.bias_alignment == 4096 && view->Element(0) == 0xfffffffe &&
          view->Element(1) == 1 && !view->Element(2) && !view->Element(UINT64_MAX));
    auto key = view->key;
    auto reverse_target = t;
    reverse_target.subtract = true;
    const auto reverse = RelativeTableView::From(backend, start, reverse_target);
    CHECK(reverse && reverse->key != key && reverse->key.subtract);
    CHECK(reverse->key.Destination(0xfffffffe)->value == SharedObject::code + 8);
    CHECK(reverse->key.Destination(1)->value == SharedObject::code - 4);
    auto backward_key = reverse->key;
    backward_key.sign = false;
    CHECK(!backward_key.Destination(0xfffffffe));
    backward_key.destination_base = 3;
    CHECK(!backward_key.Destination(1) && backward_key.Destination(0)->value == 3);
    CHECK(key.Destination(0xfffffffe)->value == SharedObject::code - 8);
    CHECK(key.Destination(1)->value == SharedObject::code + 4);
    CHECK(!key.Destination(0x80000000) && !key.Destination(1ull << 32));
    key.sign = false;
    CHECK(key.Destination(0xfffffffe)->value == SharedObject::code + (0xfffffffeull << 2));
    key.destination_base = UINT64_MAX - 3;
    CHECK(!key.Destination(1));
    key.bits = 64;
    key.sign = true;
    key.shift = 0;
    constexpr auto high = std::uint64_t{1} << 63;
    backward_key.bits = 64;
    backward_key.sign = true;
    backward_key.shift = 0;
    backward_key.destination_base = high - 1;
    CHECK(backward_key.Destination(high)->value == UINT64_MAX);
    CHECK(backward_key.Destination(high - 1)->value == 0);
    ++backward_key.destination_base;
    CHECK(!backward_key.Destination(high));
    key.destination_base = high;
    const auto lowest = key.Destination(high);
    const auto highest = key.Destination(high - 1);
    CHECK(lowest && lowest->value == 0 && highest && highest->value == UINT64_MAX);
    --key.destination_base;
    CHECK(!key.Destination(high));
    key.shift = 1;
    CHECK(!key.Destination(high) && !key.Destination(high - 1));
    key.destination_base = 2;
    const auto backward = key.Destination(UINT64_MAX);
    CHECK(backward && backward->value == 0);
    key.sign = false;
    CHECK(!key.Destination(UINT64_MAX));
    key.shift = 64;
    CHECK(!key.Destination(0));
    t.load.index_upper = 2;
    CHECK(!RelativeTableView::From(backend, start, t));
    t.load.index_upper = UINT64_MAX;
    CHECK(!RelativeTableView::From(backend, start, t));
    t.load.index_upper = 0;
    CHECK(RelativeTableView::From(backend, start, t));
    t.base.pc_offset.reset();
    CHECK(!RelativeTableView::From(backend, start, t));
    return 0;
  });
  CHECK(result.index() == 0 && !std::get<int>(result));
  if (!image.sections) return;
  // A section-only two-byte fixup cuts across the two table elements.
  // Neither partial element can supply the complete observed value.
  constexpr unsigned fix = 416;
  image.Put(60, 2, 8);
  image.Section(7, 4, 0, fix, 24, 24, 3);
  image.Put(fix, 8, at + 3);
  image.Put(fix + 8, 8, 259);  // R_AARCH64_ABS16
  const auto parsed = abcd::elf::Parse(image.bytes);
  const auto* object = std::get_if<abcd::elf::Object>(&parsed);
  CHECK(object && object->ReadOnlyData({at}).size() == 3);
  CHECK(object->ReadOnlyData({at + 3}).empty() && object->ReadOnlyData({at + 4}).empty());
  CHECK(object->ReadOnlyData({at + 5}).size() == 3);
}
void CheckProperties(SharedObject image) {
  image.Initialize();
  constexpr unsigned table = 1536, header = table + 3 * 56, note = 400;
  image.bytes.resize(table + 5 * 56);
  std::copy_n(image.bytes.begin() + 64, 3 * 56, image.bytes.begin() + table);
  image.Put(32, 8, table);
  image.Put(56, 2, 4);
  image.Put(header, 4, 0x6474e553);
  image.Put(header + 4, 4, 4);
  image.Put(header + 8, 8, note);
  image.Put(header + 16, 8, note);
  image.Put(header + 32, 8, 32);
  image.Put(header + 40, 8, 32);
  image.Put(header + 48, 8, 8);
  image.Put(note, 4, 4);
  image.Put(note + 4, 4, 16);
  image.Put(note + 8, 4, 5);
  std::copy_n("GNU", 4, image.bytes.begin() + note + 12);
  image.Put(note + 16, 4, 0xc0000000);
  image.Put(note + 20, 4, 4);
  image.Put(note + 24, 4, 1);
  image.Put(image.rela, 8, image.slots);
  image.Put(image.rela + 8, 8, 1027);
  constexpr std::uint8_t bti[] = {0x5f, 0x24, 3, 0xd5};
  std::ranges::copy(bti, image.bytes.begin() + image.code);
  auto check = [](const SharedObject& sample, std::string_view expected = "arm64",
                  std::string_view requested = {}) {
    auto result = SelectFrontend(sample.bytes)->Visit(sample.bytes, [&](const Backend& backend) {
      const auto description = backend.Describe();
      CHECK(description.profile == expected);
      CHECK(description.profile_origin == (!requested.empty() ? "explicit" :
            expected == "arm64" ? "default" : "elf_gnu_property"));
      CHECK(backend.Functions().size() == 1);
      RecoveryEvidence evidence;
      const auto body = backend.Recover(0, nullptr, &evidence);
      if (expected.find("+bti") != expected.npos) {
        CHECK(!evidence.conditional_body);
        CHECK(std::holds_alternative<Source>(body));
        CHECK(std::get<Source>(body).text.find("branch_target_identification") != expected.npos);
      } else {
        CHECK(std::holds_alternative<Failure>(body));
        CHECK(std::get<Failure>(body).reason == "requires_bti");
        CHECK(!evidence.HasReading() && !evidence.verification.closed && evidence.open_body.empty());
        CHECK(evidence.conditional_body.has_value() == requested.empty());
        if (requested.empty()) {
          CHECK(std::ranges::find(evidence.conditional_body->extensions, "bti") !=
                evidence.conditional_body->extensions.end());
          CHECK(!evidence.conditional_body->fragment);
          CHECK(!evidence.conditional_body->nonreturning_call);
          CHECK(evidence.conditional_body->text.find("branch_target_identification") != expected.npos);
        }
        CHECK(std::holds_alternative<Failure>(backend.Recover(0, nullptr, &evidence)));
      }
      return 0;
    }, requested);
    CHECK(result.index() == 0);
  };
  check(image, "arm64+bti");
  check(image, "arm64", "arm64");
  check(image, "arm64+pauth", "arm64+pauth");
  for (auto [at, value] : {std::pair{header, 4u}, {header + 16, note + 8},
                           {header + 48, 4}, {table + 4, 1}, {note + 4, 15},
                           {note + 8, 4}, {note + 12, 0}, {note + 20, 0xffffffffu},
                           {note + 20, 8}, {note + 24, 4}}) {
    auto invalid = image;
    invalid.Put(at, at == header + 16 || at == header + 48 ? 8 : 4, value);
    check(invalid);
  }
  image.Put(note + 24, 4, 2);
  check(image, "arm64+pauth");
  image.Put(note + 24, 4, 7);
  check(image, "arm64+bti+pauth");
  image.Put(header + 32, 8, 48);
  image.Put(header + 40, 8, 48);
  image.Put(note + 4, 4, 32);
  image.Put(note + 32, 4, 0xc0000001);
  image.Put(note + 36, 4, 8);
  check(image, "arm64+bti+pauth");
  image.Put(note + 32, 4, 0xc0000000);
  image.Put(note + 36, 4, 4);
  check(image);
  image.Put(note + 32, 4, 0xc0000001);
  image.Put(56, 2, 5);
  std::copy_n(image.bytes.begin() + header, 56, image.bytes.begin() + header + 56);
  check(image);
}

void CheckAliases(SharedObject image) {
  image.Initialize();
  // Relocate the dynamic symbol table to leave room for another entry.
  constexpr unsigned symbols = 400;
  image.Tag(3, 6, symbols);
  image.Tag(2, 10, 5);
  image.bytes[SharedObject::strings + 3] = 'g';
  image.Put(SharedObject::hash + 4, 4, 3);
  if (image.sections) {
    image.Section(2, 3, 2, SharedObject::strings, 5, 0);
    image.Section(3, 11, 2, symbols, 72, 24, 2, 1);
  }
  image.Put(SharedObject::rela, 8, SharedObject::slots);
  image.Put(SharedObject::rela + 8, 8, 1027);
  for (bool first : {false, true}) {
    const auto primary = symbols + (first ? 48 : 24);
    const auto alias = symbols + (first ? 24 : 48);
    for (unsigned at : {primary, alias}) {
      image.Put(at, 4, at == primary ? 1 : 3);
      image.bytes[at + 4] = 0x12;
      image.Put(at + 6, 2, 1);
      image.Put(at + 8, 8, SharedObject::code);
      image.Put(at + 16, 8, at == primary ? 8 : 0);
    }
    image.bytes[primary + 5] = 2;  // STV_HIDDEN
    for (bool visible : {true, false}) {
      image.bytes[alias + 5] = visible ? 0 : 2;
      auto result =
          SelectFrontend(image.bytes)
              ->Visit(image.bytes, [&](const Backend& backend) {
                CHECK(backend.Functions().size() == 1);
                const auto& fn = backend.Functions().front();
                CHECK(fn.name == "f");
                CHECK(fn.aliases.size() == 1 && fn.aliases.front() == "g");
                CHECK(fn.preemptible == visible);
                CHECK(std::holds_alternative<Source>(backend.Recover(0)));
                return 0;
              });
      CHECK(std::get<int>(result) == 0);
    }
  }
}
void CheckProcedureSlot(SharedObject image) {
  image.Initialize();
  constexpr auto slot = SharedObject::slots, rela = SharedObject::rela;
  constexpr auto symbol = SharedObject::symbols + 24;
  // Turn the single definition into an undefined function. This test
  // inspects the loader declaration without relying on a particular stub.
  image.Put(symbol + 6, 2, 0);
  image.Put(symbol + 8, 8, 0);
  image.Put(symbol + 16, 8, 0);
  image.Put(rela, 8, slot);
  image.Put(rela + 8, 8, (U64{1} << 32) | 1026);
  auto check = [&](bool accepted) {
    auto parsed = abcd::elf::Parse(image.bytes);
    const auto* object = std::get_if<abcd::elf::Object>(&parsed);
    CHECK(object);
    const auto* write = object->ProcedureSlot(slot);
    CHECK(bool(write) == accepted);
    if (write) CHECK(write->symbol_index == 1 && write->destination.value == slot);
    CHECK(!object->ProcedureSlot(slot + 1));
  };
  check(image.jump);
  image.Put(rela + 16, 8, 1);
  check(false);
  image.Put(rela + 16, 8, 0);
  image.bytes[symbol + 4] = 0x11;  // Object rather than function.
  check(false);
  image.bytes[symbol + 4] = 0x12;
  check(image.jump);
  if (image.sections || !image.jump) return;

  // No packed stream. Check all writes, including those without imports,
  // independent of which table owns the overlapping destination.
  constexpr unsigned other = 400;
  image.Tag(8, 7, other);
  image.Tag(9, 8, 24);
  image.Tag(10, 9, 24);
  image.Put(other + 8, 8, 1027);
  for (int delta : {-8, -7, 0, 7, 8}) {
    image.Put(other, 8, int(slot) + delta);
    check(delta == -8 || delta == 8);
  }
  image.Put(other, 8, slot - 8);
  image.Put(other + 8, 8, 1031);  // The second descriptor word overlaps.
  check(false);
  image.Put(other, 8, slot - 16);
  check(true);
  image.Tag(8, 0, 0);
  check(true);
}

void CheckModule(SharedObject image) {
  image.Initialize();
  constexpr auto strings = SharedObject::strings;
  image.Tag(2, 10, 7);
  image.bytes[strings + 3] = 'd';
  image.bytes[strings + 5] = 'u';
  constexpr unsigned symbols = 400;
  image.Tag(3, 6, symbols);
  image.Put(SharedObject::hash + 4, 4, 3);
  std::copy_n(image.bytes.begin() + SharedObject::symbols, 48,
              image.bytes.begin() + symbols);
  image.Put(symbols + 48, 4, 5);
  image.bytes[symbols + 52] = 0x26;  // STB_WEAK | STT_TLS
  if (image.sections) {
    image.Section(2, 3, 2, strings, 7, 0);
    image.Section(3, 11, 2, symbols, 72, 24, 2, 1);
  }
  image.Tag(11, 14, 1);
  image.Tag(12, 1, 3);
  image.Put(SharedObject::rela, 8, SharedObject::slots);
  image.Put(SharedObject::rela + 8, 8, (U64{2} << 32) | 1031);
  image.Put(SharedObject::rela + 16, 8, U64{0} - 17);
  auto verify = [&](bool named, bool dependency, bool symbol) {
    auto result =
        SelectFrontend(image.bytes)
            ->Visit(image.bytes, [&](const Backend& backend) {
              const auto* module = backend.Describe().module;
              CHECK(module &&
                    module->incomplete == !(named && dependency && symbol));
              CHECK(module->name == (named ? "f" : ""));
              CHECK(module->needed.size() == unsigned(dependency));
              if (dependency) CHECK(module->needed.front() == "d");
              CHECK(module->undefined_symbols.size() == unsigned(symbol));
              CHECK(module->import_writes.has_value() == !module->incomplete);
              if (module->import_writes) {
                CHECK(module->import_writes->size() == 1);
                const auto& write = module->import_writes->front();
                CHECK(write.symbol_index == 2 && write.bytes == 16);
                CHECK(write.destination.value == SharedObject::slots);
                CHECK(write.relocation_type == 1031 && write.addend == -17);
              }
              if (symbol) {
                const auto& item = module->undefined_symbols.front();
                CHECK(item.name == "u" && item.index == 2 && item.weak);
                CHECK(item.kind == SymbolKind::kThreadLocal);
              }
              CHECK(std::holds_alternative<Source>(backend.Recover(0)));
              return 0;
            });
    CHECK(std::get<int>(result) == 0);
  };
  verify(true, true, true);
  if (!image.jump) {
    const auto original = image;
    // The packed equivalent must publish the same signed TLS write.
    constexpr std::uint8_t packed[] = {
        'A', 'P', 'S', '2', 1, 0, 1, 8, 0xa0, 6, 0x87, 0x88, 0x80, 0x80, 32, 0x6f};
    image.Tag(5, 0x60000011, SharedObject::rela);
    image.Tag(6, 0x60000012, sizeof(packed));
    if (image.sections)
      image.Section(4, 0x60000002, 2, SharedObject::rela, sizeof(packed), 1, 3);
    std::ranges::copy(packed, image.bytes.begin() + SharedObject::rela);
    verify(true, true, true);
    image = original;
  }
  image.Tag(12, 1, 7);
  verify(true, false, true);
  image.Tag(12, 14, 3);
  verify(false, false, true);
  image.Tag(12, 1, 3);
  image.Put(symbols + 48, 4, 7);
  verify(true, true, false);
  image.Put(symbols + 48, 4, 5);
  verify(true, true, true);
  auto published = [&](bool valid, unsigned count) {
    auto result = SelectFrontend(image.bytes)->Visit(
        image.bytes, [&](const Backend& backend) {
          const auto& writes = backend.Describe().module->import_writes;
          CHECK(writes.has_value() == valid);
          if (valid) CHECK(writes->size() == count);
          return 0;
        });
    CHECK(std::get<int>(result) == 0);
  };
  // A later packed relocation overlaps the second word. No partial
  // ordinary relocation evidence may escape the rejected loader view.
  image.Put(SharedObject::relr, 8, SharedObject::slots + 8);
  published(false, 0);
  image.Put(SharedObject::relr, 8, SharedObject::slots + 32);
  published(true, 1);
  image.Put(SharedObject::rela + 8, 8, (U64{1} << 32) | 1025);
  published(true, 0);
  if (image.sections) {
    // Equal symbol indices in a separate static table do not identify
    // entries of the loader's dynamic table.
    constexpr unsigned copy = SharedObject::sh + 8 * 64;
    image.bytes.resize(copy + 72);
    std::copy_n(image.bytes.begin() + symbols, 72, image.bytes.begin() + copy);
    image.Put(60, 2, 8);
    image.Section(7, 2, 0, copy, 72, 24, 2, 1);
    image.Put(SharedObject::rela + 8, 8, (U64{2} << 32) | 1031);
    image.Section(4, 4, 2, SharedObject::rela, 24, 24, 7);
    published(false, 0);
    image.Section(4, 4, 2, SharedObject::rela, 24, 24, 3);
    published(true, 1);
  }
}
void CheckPacked(SharedObject image) {
  image.Initialize();
  constexpr unsigned stream = 400;
  auto check = [&](std::initializer_list<std::uint8_t> data, bool valid, int line) {
    const unsigned length = 4 + data.size();
    image.Tag(5, 0x60000011, stream);
    image.Tag(6, 0x60000012, length);
    if (image.sections) image.Section(4, 0x60000002, 2, stream, length, 1, 3);
    constexpr std::uint8_t header[] = {'A', 'P', 'S', '2'};
    std::ranges::copy(header, image.bytes.begin() + stream);
    std::ranges::copy(data, image.bytes.begin() + stream + 4);
    image.Expect(0, 0, valid ? "" : "dynamic_binding_unverified", line);
    if (image.sections) {
      auto missing = image;
      missing.Section(4, 0x60000002, 2, stream, length, 1, 0);
      missing.Expect(0, 0, valid ? "" : "dynamic_binding_unverified", line);
      auto wrong = missing;
      wrong.Section(4, 0x60000002, 2, stream, length, 1, 2);
      wrong.Expect(0, 0, "dynamic_binding_unverified", line);
      missing.Tag(3, 6, SharedObject::symbols + 8);
      missing.Expect(0, 0, "dynamic_binding_unverified", line);
    }
  };
  // Start at 800. Two relative writes with shared type and stride,
  // followed by a negative delta to the first slot and an explicit addend.
  check({3, 0xa0, 6, 2, 3, 8, 0x83, 8, 1, 8, 0x70, 0x83, 8, 1}, true, __LINE__);
  check({2, 0xa0, 6, 2, 15, 8, 0x83, 8, 0x7f}, true, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x81, 0x88, 0x80, 0x80, 16}, true, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x81, 0x88, 0x80, 0x80, 32}, false, __LINE__);
  check({1, 0, 0, 0}, false, __LINE__);  // No progress.
  check({1, 0, 2, 0}, false, __LINE__);
  check({1, 0, 1, 8, 0xa0, 6, 0x83, 8}, false, __LINE__);  // Missing addend.
  check({1, 0, 1, 4, 0xa0, 6, 0x83, 8}, false, __LINE__);
  check({1, 0, 1, 0, 0x80, 2, 0x83, 8}, false, __LINE__);  // Executable load.
  check({1, 0, 1, 0, 0xc0, 6, 0x83, 8}, false, __LINE__);  // RELR overlap.
  check({2, 0xa0, 6, 2, 1, 0x83, 8, 0, 4}, false, __LINE__);
  check({2, 0xa0, 6, 2, 3, 0, 0x83, 8}, false, __LINE__);
  check({1, 0, 1, 0, 0x7f, 0x83, 8}, false, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x83, 8, 0}, true, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x83, 8, 0, 0, 0}, true, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x83, 8, 0, 1, 0}, false, __LINE__);
  check({0, 0, 0}, false, __LINE__);
  check({0, 0, 1}, false, __LINE__);
  check({0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 2, 0}, false, __LINE__);
  if (!image.sections) {
    check({1, 0, 1, 0, 0xa0, 6, 0x83, 8}, true, __LINE__);
    auto both = image;
    both.Tag(11, 23, SharedObject::rela);
    both.Tag(12, 2, 24);
    both.Tag(7, 20, 7);
    both.Expect(1026, SharedObject::slots, "dynamic_binding_unverified", __LINE__);
    both.Expect(1026, SharedObject::slots + 8, {}, __LINE__);
    both.Expect(1026, SharedObject::slots + 4, "dynamic_binding_unverified", __LINE__);
  }
  image.Tag(11, 0x6ffffff9, 1);
  check({2, 0xa0, 6, 1, 3, 8, 0x83, 8, 1, 0, 8, 0x81, 8}, true, __LINE__);
  check({1, 0, 1, 0, 0xa0, 6, 0x81, 8}, false, __LINE__);
  image.Tag(11, 0x6ffffff9, 2);
  check({1, 0, 1, 0, 0xa0, 6, 0x83, 8}, false, __LINE__);
  image.Tag(11, 7, SharedObject::rela);  // Ambiguous ordinary and packed tables.
  check({1, 0, 1, 0, 0xa0, 6, 0x83, 8}, false, __LINE__);
}

void CheckRelativeStreams(SharedObject image) {
  image.Initialize();
  constexpr auto rejected = "dynamic_binding_unverified";
  constexpr auto slots = SharedObject::slots;
  constexpr auto relr = SharedObject::relr;
  image.Tag(11, 0x70000001, 0);  // BTI-enabled linkage is not a write stream.
  image.Expect(0x244, slots, {}, __LINE__);
  image.Expect(0x411, slots, {}, __LINE__);
  image.Expect((U64{1} << 32) | 0x411, slots, rejected, __LINE__);
  image.Expect(0x411, SharedObject::end - 7, rejected, __LINE__);
  image.Tag(12, 0x70000003, 0);  // PAC and BTI linkage markings may coexist.
  image.Expect(1027, slots, {}, __LINE__);
  image.Tag(11, 0x70000003, 0);
  image.Expect(1027, slots, rejected, __LINE__);
  image.Tag(12, 0, 0);
  image.Tag(11, 0x70000003, 1);
  image.Expect(1027, slots, rejected, __LINE__);
  image.Tag(11, 0x70000001, 0);
  image.Tag(12, 0x70000001, 0);
  image.Expect(1027, slots, rejected, __LINE__);
  image.Tag(12, 0, 0);
  image.Tag(11, 0x70000001, 1);
  image.Expect(1027, slots, rejected, __LINE__);
  image.Tag(11, 0, 0);

  auto tls = image;
  tls.Program(2, 2, 6, SharedObject::dynamic, 240);
  if (tls.sections) tls.Section(6, 6, 3, SharedObject::dynamic, 240, 16, 2);
  tls.Tag(11, 0x6ffffef6, SharedObject::code);
  tls.Tag(12, 0x6ffffef7, slots + 15);
  tls.Expect(1031, slots, rejected, __LINE__);  // No eager-binding evidence.
  tls.Tag(13, 24, 0);
  tls.Expect(1031, slots, {}, __LINE__);
  tls.Tag(13, 30, 8);
  tls.Expect(1031, slots, {}, __LINE__);
  tls.Tag(13, 0x6ffffffb, 1);
  tls.Expect(1031, slots, {}, __LINE__);
  tls.Expect(1031, SharedObject::end - 8, rejected, __LINE__);
  tls.Tag(12, 0x6ffffef7, SharedObject::dynamic);
  tls.Expect(1031, slots, rejected, __LINE__);
  tls.Tag(12, 0x6ffffef7, slots + 48);
  tls.Tag(11, 0x6ffffef6, slots);
  tls.Expect(1031, slots, rejected, __LINE__);
  tls.Tag(11, 24, 0);
  tls.Expect(1031, slots, rejected, __LINE__);

  auto legacy = image;
  legacy.Tag(8, 0x6fffe000, relr);
  legacy.Tag(9, 0x6fffe001, 8);
  legacy.Expect(1027, slots, rejected, __LINE__);  // Mixed tag families.
  legacy.Tag(10, 0x6fffe003, 8);
  if (legacy.sections) {
    legacy.Expect(1027, slots, rejected, __LINE__);
    legacy.Section(5, 0x6fffff00, 2, relr, 8, 8);
  }
  legacy.Expect(1027, slots, {}, __LINE__);
  legacy.Expect(1027, slots + 32, rejected, __LINE__);

  // Alternate writes between two streams, including bitmap entries.
  constexpr unsigned auth = 408;
  image.Program(2, 2, 6, SharedObject::dynamic, 240);
  image.Tag(9, 35, 16);
  image.Tag(11, 0x70000011, 16);
  image.Tag(12, 0x70000012, auth);
  image.Tag(13, 0x70000013, 8);
  if (image.sections) {
    image.Put(60, 2, 8);
    image.Section(5, 19, 2, relr, 16, 8);
    image.Section(6, 6, 3, SharedObject::dynamic, 240, 16, 2);
    image.Section(7, 0x70000004, 2, auth, 16, 8);
  }
  image.Put(relr + 8, 8, 5);  // +32, +48
  image.Put(auth, 8, slots + 24);
  image.Put(auth + 8, 8, 5);  // +24, +40
  for (unsigned i = 3; i <= 7; ++i) image.Put(slots + i * 8, 8, SharedObject::code);
  image.Expect(1027, slots, {}, __LINE__);
  const auto check_slots = [&](bool valid) {
    const auto result = SelectFrontend(image.bytes)->Visit(image.bytes, [&](const Backend& backend) {
      const auto all = backend.InitialCodeSlots({slots}, 8, 7);
      if (!valid) return int(!all.empty());
      // Neither authenticated writes nor unrelocated executable-looking
      // values belong to the sparse ordinary pointer view.
      if (all.size() != 2 || all[0].index != 4 || all[1].index != 6 ||
          all[0].target.value != SharedObject::code || all[1].target.value != SharedObject::code)
        return 1;
      return int(backend.InitialCodeSlots({slots + 32}, 8, 0).size() != 1 ||
                 !backend.InitialCodeSlots({slots + 1}, 8, 7).empty() ||
                 !backend.InitialCodeSlots({slots}, 4, 7).empty() ||
                 !backend.InitialCodeSlots({slots}, 8, UINT64_MAX).empty());
    });
    if (result.index() != 0 || std::get<int>(result)) std::abort();
  };
  check_slots(true);
  {
    auto data = image;
    // Only the ordinary RELR direct and bitmap entries own these words.
    // Identical literals in the authenticated stream and holes are not evidence.
    for (unsigned i = 3; i <= 7; ++i) data.Put(slots + i * 8, 8, slots + 1);
    data.Put(slots + 48, 8, SharedObject::end - 1);
    data.Put(slots, 8, SharedObject::code);
    data.Put(SharedObject::rela + 16, 8, slots + 3);
    data.Expect(1027, slots, {}, __LINE__);
    const auto verify = [&](bool valid) {
      const auto result = SelectFrontend(data.bytes)->Visit(data.bytes, [&](const Backend& backend) {
        for (unsigned i = 0; i <= 7; ++i) {
          const auto pointer = backend.InitialDataPointer({slots + i * 8});
          CHECK(bool(pointer) == (valid && (i == 4 || i == 6 || (!data.jump && !i))));
          if (pointer)
            CHECK(pointer->value == (i == 6 ? SharedObject::end - 1 : i == 4 ? slots + 1 : slots + 3));
        }
        CHECK(!backend.InitialDataPointer({slots + 33}));
        CHECK(backend.InitialCodeSlots({slots}, 8, 7).empty());
        return 0;
      });
      CHECK(result.index() == 0 && !std::get<int>(result));
    };
    verify(true);
    data.Put(auth + 8, 8, 3);
    verify(false);
  }
  if (!image.jump) {
    // The RELA addend, not the old word, supplies the linked target.
    for (unsigned position : {1u, 7u}) {
      auto mixed = image;
      mixed.Put(slots + position * 8, 8, slots);
      mixed.Put(SharedObject::rela + 16, 8, SharedObject::code + 4);
      mixed.Expect(1027, slots + position * 8, {}, __LINE__);
      const auto result = SelectFrontend(mixed.bytes)->Visit(mixed.bytes, [&](const Backend& backend) {
        const auto all = backend.InitialCodeSlots({slots}, 8, 7);
        CHECK(all.size() == 3);
        CHECK(all[0].index == std::min(4u, position) && all[1].index == (position == 1 ? 4 : 6) &&
              all[2].index == std::max(6u, position));
        const auto single = backend.InitialCodeSlots({slots + position * 8}, 8, 0);
        CHECK(single.size() == 1 && single.front().index == 0 &&
              single.front().target.value == SharedObject::code + 4);
        CHECK(backend.InitialCodeSlots({slots}, 8, position - 1).size() == (position == 1 ? 0 : 2));
        return 0;
      });
      CHECK(result.index() == 0 && !std::get<int>(result));
    }
  }
  image.Expect(1031, slots + 16, rejected, __LINE__);
  image.Put(auth + 8, 8, 3);  // aliases +32
  image.Expect(1027, slots, rejected, __LINE__);
  check_slots(false);
  image.Put(auth, 8, 3);  // bitmap without base
  image.Expect(1027, slots, rejected, __LINE__);
  image.Put(auth, 8, slots + 26);  // partial overlap
  image.Expect(1027, slots, rejected, __LINE__);
  image.Put(auth, 8, slots + 24);
  image.Put(auth + 8, 8, 5);
  image.Tag(13, 0x70000013, 4);
  image.Expect(1027, slots, rejected, __LINE__);
}

void CheckDataMetadata(SharedObject image) {
  image.Initialize();
  auto check = [](const SharedObject& object, std::string_view error, bool detached = false) {
    const auto result = SelectFrontend(object.bytes)->Visit(object.bytes, [&](const Backend& backend) {
      CHECK(error.empty() && backend.Functions().size() == 1);
      CHECK(std::holds_alternative<Source>(backend.Recover(0)));
      const auto* module = backend.Describe().module;
      CHECK(module && module->detached_objects == unsigned(detached));
      CHECK(module->verified_data_writes == unsigned(!detached));
      return 0;
    });
    if (error.empty()) CHECK(result.index() == 0);
    else CHECK(std::holds_alternative<Failure>(result) && std::get<Failure>(result).reason == error);
  };
  image.Put(image.rela, 8, image.slots);
  image.Put(image.rela + 8, 8, image.jump ? 1026 : 1027);
  if (!image.jump) {
    auto indexed = image;
    indexed.Section(0, 0x6ffffff6, 2, 400, 32, 0, 3);
    indexed.Put(400, 4, 1);
    indexed.Put(404, 4, 1);
    indexed.Put(408, 4, 1);
    indexed.Put(412, 4, 6);
    indexed.Put(424, 4, 1);
    indexed.Put(428, 4, 1);
    indexed.Tag(0, 0x6ffffef5, 400);
    indexed.Expect(1027, image.slots, {}, __LINE__);
    auto invalid = indexed;
    invalid.Put(60, 2, 0);
    check(invalid, "section_zero");
    invalid = indexed;
    invalid.Put(image.sh + 8, 8, 3);
    check(invalid, "section_zero");
    invalid = indexed;
    invalid.Put(image.sh + 24, 8, 408);
    check(invalid, "section_zero");
    invalid = indexed;
    invalid.Tag(0, 4, image.hash);
    check(invalid, "section_zero");
    indexed.Put(424, 4, 2);
    check(indexed, "section_zero");
    // A stale section prefix does not change the actual symbol binding.
    // Confirm the same locations independently through the loader.
    auto local = image;
    local.bytes[image.symbols + 28] = 2;
    auto inspect = [&](const SharedObject& object, unsigned late) {
      return SelectFrontend(object.bytes)->Visit(object.bytes, [&](const Backend& backend) {
        const auto description = backend.Describe();
        CHECK(description.module && description.module->late_local_symbols == late);
        CHECK(backend.Functions().size() == 1);
        CHECK(std::holds_alternative<Source>(backend.Recover(0)));
        return 0;
      });
    };
    CHECK(std::get<int>(inspect(local, 1)) == 0);
    auto ordered = local;
    ordered.Put(image.sh + 3 * 64 + 44, 4, 2);
    CHECK(std::get<int>(inspect(ordered, 0)) == 0);
    auto conflict = local;
    conflict.Tag(3, 6, image.symbols + 8);
    check(conflict, "symbol_binding");
    auto misplaced = image;
    misplaced.Put(image.sh + 3 * 64 + 44, 4, 2);
    check(misplaced, "symbol_binding");
    auto note = image;
    note.Put(60, 2, 8);
    constexpr auto note_header = SharedObject::sh + 7 * 64;
    note.Section(7, 7, 2, 401, 12, 0);
    for (auto alignment : {2, 8}) {
      note.Put(note_header + 48, 8, alignment);
      auto result = SelectFrontend(note.bytes)->Visit(note.bytes, [](const Backend& backend) {
        CHECK(backend.Describe().module->misaligned_notes == 1);
        CHECK(std::holds_alternative<Source>(backend.Recover(0)));
        return 0;
      });
      CHECK(std::get<int>(result) == 0);
    }
    auto malformed = note;
    malformed.Put(note_header + 48, 8, 3);
    check(malformed, "section_alignment");
    malformed = note;
    malformed.Put(note_header + 24, 8, 402);
    check(malformed, "section_alignment");
    malformed = note;
    malformed.Put(note_header + 8, 8, 6);
    check(malformed, "section_alignment");
    auto orphan = image;
    constexpr unsigned moved = 400;
    orphan.Tag(3, 6, moved);
    orphan.Put(image.hash + 4, 4, 3);
    std::copy_n(image.bytes.begin() + image.symbols, 48, orphan.bytes.begin() + moved);
    orphan.Section(3, 11, 2, moved, 72, 24, 2, 1);
    auto absolute = orphan;
    absolute.Put(moved + 54, 2, 0xfff1);
    CHECK(std::get<int>(inspect(absolute, 1)) == 0);
    orphan.bytes[moved + 52] = 0x11;
    orphan.Put(moved + 54, 2, 23);
    orphan.Put(moved + 48, 4, 1);
    check(orphan, {}, true);
    auto consumed = orphan;
    consumed.Put(image.rela + 8, 8, (U64{2} << 32) | 1025);
    check(consumed, "symbol_section");
    for (unsigned width : {1u, 8u}) {
      auto bounded = consumed;
      // A stale function index can also name non-code storage. The VA
      // and size must come from the independently matched loader table.
      if (width == 8) bounded.Put(moved + 30, 2, 2);
      bounded.Put(moved + 56, 8, image.slots + 16);
      bounded.Put(moved + 64, 8, width);
      const auto visit = SelectFrontend(bounded.bytes)->Visit(bounded.bytes, [&](const Backend& backend) {
        RecoveryEvidence evidence;
        const auto result = backend.Recover(0, nullptr, &evidence);
        CHECK(std::get<Failure>(result).reason == "symbol_section");
        CHECK(evidence.conditional_body && evidence.conditional_body->unverified_linkage);
        CHECK(!evidence.conditional_body->fragment && !evidence.conditional_body->text.empty());
        CHECK(backend.Describe().module->incomplete);
        return 0;
      });
      CHECK(std::get<int>(visit) == 0);
      auto invalid = bounded;
      invalid.Put(moved + 56, 8, image.code);
      check(invalid, "symbol_section");
      invalid = bounded;
      invalid.Put(moved + 56, 8, image.end);
      check(invalid, "symbol_section");
      invalid = bounded;
      invalid.Put(image.rela + 8, 8, (U64{2} << 32) | 1026);
      check(invalid, "symbol_section");
      invalid = bounded;
      invalid.Tag(5, 7, image.rela + 8);
      check(invalid, "symbol_section");
    }
    orphan.bytes[moved + 52] = 0x12;
    check(orphan, "symbol_section");
    orphan.bytes[moved + 52] = 0x11;
    orphan.Put(moved + 54, 2, 0xffff);
    check(orphan, "symbol_section");
    image.Put(60, 2, 8);
    image.Section(7, 1, 3, image.slots + 16, 8, 0);
  }
  image.Section(4, 4, image.jump ? 0x42 : 2, image.rela, 24, 24, 3, image.jump ? 1 : 7);
  check(image, {});
  auto corrupt = image;
  corrupt.Tag(6, image.jump ? 2 : 8, 23);
  check(corrupt, "relocation_target");
  image.Put(image.rela, 8, image.slots + 1);
  check(image, "relocation_target");
  image.Put(image.rela, 8, image.code + 8);
  check(image, "relocation_target");
}
void CheckUnboundReading(SharedObject image) {
  image.Initialize();
  image.Tag(11, 0x70000001, 1);  // Invalid BTI stub declaration, independent of writes.
  image.Put(image.rela, 8, image.slots);
  image.Put(image.rela + 8, 8, 1027);
  auto read = [](const SharedObject& sample) {
    RecoveryEvidence observation;
    const auto result = SelectFrontend(sample.bytes)->Visit(sample.bytes, [&](const Backend& backend) {
      CHECK(backend.Functions().size() == 1 && backend.Functions().front().code.empty());
      CHECK(std::holds_alternative<Failure>(backend.Recover(0, nullptr, &observation)));
      CHECK(!observation.verification.closed && observation.open_body.empty());
      CHECK(!observation.HasReading() && observation.summary.calls.empty());
      CHECK(!backend.RecoverEntry(0) && !backend.RecoverChecked(0));
      return 0;
    });
    CHECK(result.index() == 0);
    return observation.conditional_body;
  };
  const auto leaf = read(image);
  CHECK(leaf && leaf->unverified_linkage && leaf->extensions.empty() &&
        !leaf->fragment && leaf->text.find(" + ") != std::string::npos);
  auto gated = image;
  const std::uint8_t bti[]{0x5f, 0x24, 3, 0xd5};
  std::ranges::copy(bti, gated.bytes.begin() + image.code);
  const auto mixed = read(gated);
  CHECK(mixed && mixed->unverified_linkage && mixed->extensions.size() == 1 &&
        mixed->extensions.front() == "bti" && mixed->text.find("branch_target_identification") != std::string::npos);
  auto caller = image;
  caller.Put(image.symbols + 40, 8, 16);
  if (image.sections) caller.Section(1, 1, 6, image.code, 16, 0);
  // Opaque BLR, then consume a fresh response. Both adds must remain in order.
  const std::uint8_t code[]{0, 4, 0, 0x11, 0x60, 0, 0x3f, 0xd6,
                            0, 8, 0, 0x11, 0xc0, 3, 0x5f, 0xd6};
  std::ranges::copy(code, caller.bytes.begin() + image.code);
  const auto body = read(caller);
  CHECK(body && !body->fragment);
  const auto transfer = body->text.find("normal_return_of(");
  CHECK(body->text.find(" + 1u") < transfer && transfer < body->text.find(" + 2u") &&
        body->text.find(" + 2u") != std::string::npos);
  caller.Put(image.rela, 8, image.code + 4);
  CHECK(!read(caller));
  caller.Put(image.rela, 8, image.slots);
  caller.Tag(6, image.jump ? 2 : 8, 23);
  CHECK(!read(caller));
}
void Check(SharedObject image) {
  constexpr auto rejected = "dynamic_binding_unverified";
  constexpr auto overlap = "unresolved_relocation";
  image.Initialize();
  constexpr auto slots = SharedObject::slots, end = SharedObject::end;
  image.Expect(1027, end - 8, {}, __LINE__);
  for (unsigned type : {1028, 1029, 1030, 1031, 1032}) {
    unsigned width = type == 1031 ? 16 : 8;
    image.Expect(type, end - width, {}, __LINE__);
    image.Expect(type, end - width + 1, rejected, __LINE__);
    image.Expect(type, SharedObject::code, overlap, __LINE__);
    image.Expect(type, SharedObject::dynamic, rejected, __LINE__);
    image.Expect(type, slots + 32 - width, {}, __LINE__);
    image.Expect(type, slots + 32, rejected, __LINE__);
  }
  image.Expect(1031, slots + 24, rejected, __LINE__);
  image.Expect(1031, SharedObject::code - 15, overlap, __LINE__);
  image.Expect(1031, SharedObject::code - 16, rejected, __LINE__);
  image.Expect(1031, slots + 40, {}, __LINE__);
  image.Expect((U64{1} << 32) | 1032, slots, rejected, __LINE__);
  image.Expect(1024, slots, rejected, __LINE__);
  image.Expect(0xffff, slots, rejected, __LINE__);
  image.Expect(1031, slots, {}, __LINE__);
  if (!image.jump) {
    image.Tag(11, 0x6ffffff9, 1);  // DT_RELACOUNT
    image.Expect(1031, slots, rejected, __LINE__);
    image.Expect(1032, slots, rejected, __LINE__);
    image.Expect(1027, slots, {}, __LINE__);
  }
}
}  // namespace
int main() {
  CheckTransferCoordinates();
  CheckInitialTable();
  CheckSparseDeclarations();
  // Aggregate construction must also work with Clang and libstdc++ when
  // the nested type cannot be default-emplaced by std::optional.
  RecoveryEvidence evidence{};
  auto& first = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
  CHECK(!first.fragment && !first.nonreturning_call && first.calls.empty());
  first.nonreturning_call.emplace(0);
  first.caller_saved_platform_register = 18;
  first.omits_handlers = true;
  first.text = "previous";
  const auto& fresh = evidence.conditional_body.emplace(RecoveryEvidence::ConditionalBody{});
  CHECK(!fresh.nonreturning_call && !fresh.omits_handlers && fresh.text.empty() && fresh.positions.empty());
  CHECK(!fresh.caller_saved_platform_register);
  for (bool big : {false, true})
    for (bool sections : {false, true})
      for (bool jump : {false, true}) {
        if (!jump) CheckOffsetTable({big, sections, false});
        if (!jump) CheckProperties({big, sections, false});
        if (!jump) CheckPacked({big, sections, false});
        CheckRelativeStreams({big, sections, jump});
        CheckUnboundReading({big, sections, jump});
        if (sections) CheckDataMetadata({big, sections, jump});
        Check({big, sections, jump});
        CheckAliases({big, sections, jump});
        CheckModule({big, sections, jump});
        CheckProcedureSlot({big, sections, jump});
      }
}
