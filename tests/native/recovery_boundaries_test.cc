// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <variant>
#include <vector>

#include "abcd/abi/aapcs64.h"
#include "abcd/arm64/decode.h"
#include "abcd/native/recover.h"

namespace {
using namespace abcd;
using artifact::Stage;
using artifact::VirtualAddress;
using native::Op;
constexpr unsigned kNop = 0xd503201f;
constexpr unsigned kRet = 0xd65f03c0;
const native::Target target{*arm64::SelectDecoder("arm64"), arm64::kRegisters, arm64::Render};

void Require(bool valid, unsigned word, int line) {
  if (!valid) {
    std::cerr << "recovery boundary at " << line << ", word 0x" << std::hex << word << '\n';
    std::exit(1);
  }
}
#define CHECK(expr) Require((expr), word, __LINE__)

std::vector<std::uint8_t> Code(std::initializer_list<unsigned> words) {
  std::vector<std::uint8_t> bytes;
  for (auto word : words)
    for (unsigned i = 0; i < 32; i += 8) bytes.push_back(static_cast<std::uint8_t>(word >> i));
  return bytes;
}

// The instruction must decode before its surrounding context can be rejected.
void Rejected(unsigned word, const artifact::Failure* failure, Stage stage,
              std::string_view reason, std::size_t offset = 4) {
  CHECK(std::holds_alternative<native::Operation>(arm64::Baseline(word, offset)));
  if (failure && failure->reason != reason) std::cerr << failure->reason << '\n';
  CHECK(failure && failure->stage == stage && failure->reason == reason);
  CHECK(failure->offset == offset);
}

void Record(unsigned word, std::string_view reason) {
  if (const auto* dir = std::getenv("ABCD_ARM64_EVIDENCE")) {
    static std::ofstream out(std::filesystem::path(dir) / "recovery_boundaries.txt");
    out << word << ' ' << reason << std::endl;
    CHECK(out.good());
  }
}

void RegisterPreservation() {
  for (unsigned prefix = 0; prefix < 8; ++prefix) {
    // ADD(S)/SUB(S) W19 or X19, W0 or X0, #1. Narrow writes also clobber X19.
    const unsigned word = 0x11000413 | (prefix << 29);
    auto recover = [&](unsigned before, unsigned after) {
      return native::Recover<abi::Aapcs64>(Code({before, word, after, kRet}), target);
    };
    const auto missing = recover(kNop, kNop);
    Rejected(word, std::get_if<artifact::Failure>(&missing), Stage::kCallingConvention,
             "preserved_register_modified");
    // STR X19,[SP,#-16]! and LDR X19,[SP],#16 bracket the same operation.
    const auto saved = recover(0xf81f0ff3, 0xf84107f3);
    CHECK(std::holds_alternative<artifact::Source>(saved));
    Record(word, "preserved_register_modified");
  }
}

void ZeroOperandPreservation() {
  // Independent A64 encodings. None of the multiplicands or shift
  // counts below use the architectural zero register directly.
  constexpr unsigned zero9 = 0xd2800009;  // MOVZ X9,#0
  constexpr unsigned one9 = 0xd2800029;
  constexpr unsigned zeroW9 = 0x52800009;
  for (unsigned saved : {19u, 23u, 29u}) {
    auto check = [&](unsigned word) {
      for (unsigned clear : {zero9, zeroW9}) {
        const auto valid = native::Recover<abi::Aapcs64>(Code({clear, word, kRet}), target);
        CHECK(std::holds_alternative<artifact::Source>(valid));
      }
      const auto unknown = native::Recover<abi::Aapcs64>(Code({kNop, word, kRet}), target);
      Rejected(word, std::get_if<artifact::Failure>(&unknown), Stage::kCallingConvention,
               "preserved_register_modified");
      const auto replaced = native::Recover<abi::Aapcs64>(Code({zero9, one9, word, kRet}), target);
      Rejected(word, std::get_if<artifact::Failure>(&replaced), Stage::kCallingConvention,
               "preserved_register_modified", 8);
    };
    for (unsigned form : {0x9b000000u, 0x9b200000u, 0x9ba00000u})
      for (unsigned subtract : {0u, 1u << 15})
        for (unsigned factor : {9u << 5, 9u << 16})
          check(form | subtract | factor | (saved << 10) | saved);
    for (unsigned opcode : {8u, 9u, 10u, 11u})
      check(0x9ac00000u | (9u << 16) | (opcode << 10) | (saved << 5) | saved);
  }
  const unsigned word = 0x9b094c13;  // MADD X19,X0,X9,X19
  auto recover = [&](std::initializer_list<unsigned> words) {
    return native::Recover<abi::Aapcs64>(Code(words), target);
  };
  // CBZ X1 skips a competing definition. Both paths must establish zero.
  CHECK(std::holds_alternative<artifact::Source>(recover({zero9, 0xb4000041, zeroW9, word, kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, 0xb4000041, one9, word, kRet})));
  // The backedge invalidates a proof that held on the first visit.
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, word, one9, 0xb5ffffc1, kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, word & 0x7fffffffu, kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, word ^ (1u << 10), kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, 0xf9400009, word, kRet})));
  // AND with an unknown argument preserves zero. An OR with the same
  // argument does not. ADDS must still execute even for a zero addend.
  CHECK(std::holds_alternative<artifact::Source>(recover({zero9, 0x8a020129, 0xab090273, kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, 0xaa020129, 0xab090273, kRet})));
  CHECK(std::holds_alternative<artifact::Source>(recover({zero9, 0x8b130133, kRet})));
  CHECK(std::holds_alternative<artifact::Failure>(recover({zero9, 0x8b130533, kRet})));
  CHECK(std::holds_alternative<artifact::Source>(recover({zero9, 0x9b094c08, 0xaa0003f3, 0xaa0803f3, kRet})));

  // Calls preserve a zero held in a saved register, but may overwrite X9.
  using abi::Aapcs64;
  auto step = [&](Aapcs64::State& state, unsigned instruction) {
    const auto decoded = arm64::Baseline(instruction, 0);
    CHECK(std::holds_alternative<native::Operation>(decoded));
    return Aapcs64::Transfer(std::get<native::Operation>(decoded), arm64::kRegisters, state);
  };
  auto state = Aapcs64::Entry();
  CHECK(step(state, 0xf81f0ffe).empty());  // Save X30.
  CHECK(step(state, 0xf81f0ff4).empty());  // Save X20.
  CHECK(step(state, 0xd2800014).empty());  // MOVZ X20,#0
  CHECK(step(state, zero9).empty());
  native::Operation call{Op::kCall, 64};
  call.value = 4;
  CHECK(Aapcs64::Transfer(call, arm64::kRegisters, state).empty());
  auto volatile_zero = state;
  CHECK(step(volatile_zero, word) == "preserved_register_modified");
  CHECK(step(state, 0x9b144c13).empty());  // MADD X19,X0,X20,X19
  CHECK(step(state, 0xf84107f4).empty());
  CHECK(step(state, 0xf84107fe).empty());
  CHECK(step(state, kRet).empty());
}

void DuplicateSaveJoin() {
  using abi::Aapcs64;
  using artifact::ByteOrder;
  // STRB, STRH and STR W19 at either end of the older X19 save.
  for (unsigned word : {0x390003f3u, 0x790003f3u, 0xb90003f3u}) {
    const unsigned bytes = 1u << (word >> 30);
    for (auto order : {ByteOrder::kLittle, ByteOrder::kBig}) {
      auto step = [&](Aapcs64::State& state, unsigned instruction) {
        auto decoded = arm64::Baseline(instruction, 0);
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op);
        return Aapcs64::Transfer(*op, arm64::kRegisters, state, nullptr, order);
      };
      auto saved = Aapcs64::Entry();
      CHECK(step(saved, 0xf81f0ff3).empty());  // STR X19,[SP,#-16]!
      CHECK(step(saved, 0xf81f0ff3).empty());
      auto intact = saved;
      CHECK(step(intact, 0x910043ff).empty());  // ADD SP,SP,#16
      for (unsigned offset : {0u, 8u - bytes}) {
        const auto store = word | ((offset / bytes) << 10);
        auto branch = saved;
        CHECK(step(branch, 0xf90003e0).empty());  // STR X0,[SP] kills only the newer copy
        CHECK(step(branch, 0x910043ff).empty());
        CHECK(step(branch, store).empty());
        auto joined = intact;
        CHECK(Aapcs64::Join(joined, branch).failure.empty());
        const auto change = step(joined, 0xaa0003f3);  // MOV X19,X0
        if (offset != (order == ByteOrder::kLittle ? 0u : 8u - bytes)) {
          CHECK(change == "preserved_register_modified");
          continue;
        }
        CHECK(change.empty());
        CHECK(step(joined, 0xf84107f3).empty());  // LDR X19,[SP],#16
        CHECK(step(joined, kRet).empty());

        auto dirty = intact;
        CHECK(step(dirty, 0xaa0003f3).empty());
        CHECK(step(dirty, store).empty());
        CHECK(step(dirty, 0xf84107f3) == "preserved_register_modified");
      }
    }
  }
}

void InterleavedSaveJoin() {
  using abi::Aapcs64;
  for (auto order : {artifact::ByteOrder::kLittle, artifact::ByteOrder::kBig}) {
    auto step = [&](Aapcs64::State& state, unsigned word) {
      const auto decoded = arm64::Baseline(word, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      CHECK(op);
      CHECK(Aapcs64::Transfer(*op, arm64::kRegisters, state, nullptr, order).empty());
    };
    auto saved = Aapcs64::Entry();
    step(saved, 0xd10083ff);  // SUB SP,SP,#32
    step(saved, 0x0c0003e7);  // ST4 {V7.8B-V10.8B},[SP]
    for (int byte = 0; byte < 32; ++byte) {
      const unsigned word = 0x390003e0u | (unsigned(byte) << 10);  // STRB W0,[SP,#byte]
      const int field = byte % 4;
      auto branch = saved;
      const ir::MemoryRange range{byte - 32, byte - 31};
      CHECK(Aapcs64::ApplyFrameStore(branch, range) == (field == 0));
      step(branch, word);
      auto joined = saved;
      const auto result = Aapcs64::Join(joined, branch);
      CHECK(result.failure.empty() && result.changed == (field != 0));
      CHECK(!Aapcs64::Join(joined, saved).changed);
      artifact::CheckedWrite site{};
      Aapcs64::DescribeSaves(joined, site);
      CHECK(site.saves.size() == (field ? 16u : 24u));
      for (const auto& piece : site.saves) {
        CHECK(piece.vector_low64 && piece.end == piece.begin + 1);
        CHECK(piece.reg == 7 + (piece.begin + 32) % 4 && piece.reg != unsigned(7 + field));
      }
      for (int i = 0; i < 32; ++i) {
        const ir::MemoryRange part{i - 32, i - 31};
        CHECK(Aapcs64::AllowsFrameWrites(saved, part) == (i % 4 == 0));
        CHECK(Aapcs64::AllowsFrameWrites(joined, part) == (i % 4 == 0 || i % 4 == field));
      }
      step(joined, 0x0c0003e7);  // A fresh store can establish the lost identity again.
      CHECK(Aapcs64::AllowsFrameWrites(joined, range) == (field == 0));
      step(joined, 0x910083ff);  // ADD SP,SP,#32
      step(joined, 0xd10083ff);
      CHECK(Aapcs64::AllowsFrameWrites(joined, {-32, 0}));
    }
  }
}

void ExclusiveSaveJoin() {
  using abi::Aapcs64;
  // STXR W0,X19,[SP], STXP W0,X19,X1,[SP] and STXR W0,X1,[SP].
  for (unsigned word : {0xc8007ff3u, 0xc82007f3u, 0xc8007fe1u}) {
    auto step = [&](Aapcs64::State& state, unsigned instruction) {
      auto decoded = arm64::Baseline(instruction, 0);
      const auto* op = std::get_if<native::Operation>(&decoded);
      CHECK(op);
      return Aapcs64::Transfer(*op, arm64::kRegisters, state);
    };
    auto saved = Aapcs64::Entry();
    CHECK(step(saved, 0xa9bf53f3).empty());  // STP X19,X20,[SP,#-16]!
    for (bool release : {false, true}) {
      auto branch = saved;
      if (release) {
        CHECK(step(branch, 0x910043ff).empty());  // ADD SP,SP,#16
        CHECK(step(branch, 0xd10043ff).empty());  // SUB SP,SP,#16
      }
      CHECK(step(branch, word).empty());
      auto joined = saved;
      CHECK(Aapcs64::Join(joined, branch).failure.empty());
      auto second = joined;
      const auto change20 = step(second, 0xaa0103f4);  // MOV X20,X1
      if (release || word == 0xc82007f3u)
        CHECK(change20 == "preserved_register_modified");
      else
        CHECK(change20.empty());
      const auto change19 = step(joined, 0xaa0103f3);  // MOV X19,X1
      if (release || word == 0xc8007fe1u) {
        CHECK(change19 == "preserved_register_modified");
        continue;
      }
      CHECK(change19.empty());
      CHECK(step(joined, 0xf84107f3).empty());  // LDR X19,[SP],#16
      CHECK(step(joined, kRet).empty());
    }
    // Same register number, different value: success can destroy the save.
    auto dirty = saved;
    CHECK(step(dirty, 0xaa0103f3).empty());
    CHECK(step(dirty, word).empty());
    CHECK(step(dirty, 0xf84107f3) == "preserved_register_modified");
  }
}

void VectorSaveJoin() {
  using abi::Aapcs64;
  using artifact::ByteOrder;
  // One predecessor saves D8 at SP+16. The other stores V7 and V8.
  // The shared epilogue must be able to use either equivalent spelling.
  for (unsigned word : {0x4c00a3e7u, 0x4c00a7e7u, 0x4c00abe7u, 0x4c008be7u}) {
    for (auto order : {ByteOrder::kLittle, ByteOrder::kBig}) {
      auto step = [&](Aapcs64::State& state, unsigned instruction) {
        auto decoded = arm64::Baseline(instruction, 0);
        const auto* op = std::get_if<native::Operation>(&decoded);
        CHECK(op);
        return Aapcs64::Transfer(*op, arm64::kRegisters, state, nullptr, order);
      };
      auto scalar = Aapcs64::Entry();
      CHECK(step(scalar, 0xd10083ff).empty());  // SUB SP,SP,#32
      auto vector = scalar;
      CHECK(step(scalar, 0xfd000be8).empty());  // STR D8,[SP,#16]
      CHECK(step(vector, word).empty());        // ST1 .16B/.8H/.4S or ST2 .4S
      const bool equivalent = order == ByteOrder::kLittle && word != 0x4c008be7u;
      for (bool reverse : {false, true}) {
        auto joined = reverse ? vector : scalar;
        CHECK(Aapcs64::Join(joined, reverse ? scalar : vector).failure.empty());
        const auto clobber = step(joined, 0xfd400008);  // LDR D8,[X0]
        if (!equivalent) {
          CHECK(clobber == "preserved_register_modified");
          continue;
        }
        CHECK(clobber.empty());
        CHECK(step(joined, reverse ? word | 0x00400000u : 0xfd400be8u).empty());
        CHECK(step(joined, 0x910083ff).empty());  // ADD SP,SP,#32
        CHECK(step(joined, kRet).empty());
      }
    }
  }
}

void RelativeOperands() {
  for (unsigned word : {0x10000020u, 0xb0000000u, 0x18000040u, 0x58000040u, 0x98000040u}) {
    const auto code = Code({kNop, word, kRet});
    native::Flow missing, overflow, fixed, symbolic;
    const auto absent = native::DecodeFlow(code, target.decode, missing);
    Rejected(word, absent ? &*absent : nullptr, Stage::kControl, "unverified_pc_address");
    const auto wrapped = native::DecodeFlow(code, target.decode, overflow,
                                            VirtualAddress{UINT64_MAX - 3});
    Rejected(word, wrapped ? &*wrapped : nullptr, Stage::kControl, "invalid_pc_address");
    // Entry is in the previous page. The operand is relative to the second word.
    CHECK(!native::DecodeFlow(code, target.decode, fixed, VirtualAddress{0x1ffc}));
    CHECK(!native::DecodeFlow(code, target.decode, symbolic, native::FunctionBase{7}));
    CHECK(fixed.graph[1].operation && symbolic.graph[1].operation);
    const auto& absolute = *fixed.graph[1].operation;
    const auto& relative = *symbolic.graph[1].operation;
    const bool literal = (word & 0x3f000000) == 0x18000000;
    const bool page = word == 0xb0000000;
    CHECK(absolute.op == (literal ? Op::kLoad : Op::kConstant));
    CHECK(!absolute.symbolic_pc && absolute.value == (page ? 0x3000 : literal ? 0x2008 : 0x2004));
    CHECK(relative.symbolic_pc && relative.value == 7);
    CHECK(relative.op == (literal ? Op::kLoad : Op::kRelativeAddress));
    CHECK(relative.distance == (page ? 12u : 0u));
    CHECK(relative.displacement == (page ? 4096 : literal ? 8 : 4));
    Record(word, "unverified_pc_address");
    Record(word, "invalid_pc_address");
  }
}

void LocalBranches() {
  for (unsigned base : {0x14000000u, 0x54000000u, 0x34000000u, 0xb4000000u,
                        0x35000000u, 0xb5000000u, 0x36000000u, 0x37000000u}) {
    const unsigned word = base | (base == 0x14000000 ? 2u : 2u << 5);
    const auto code = Code({kNop, word, kRet, kRet});
    native::Flow valid, truncated, data;
    CHECK(!native::DecodeFlow(code, target.decode, valid));
    CHECK(valid.graph[1].target == 3 && valid.graph[3].operation &&
          valid.graph[3].operation->op == Op::kReturn);
    CHECK(valid.graph[2].operation.has_value() == (base != 0x14000000));
    const auto outside = native::DecodeFlow(artifact::Bytes(code).first(12), target.decode, truncated);
    Rejected(word, outside ? &*outside : nullptr, Stage::kControl, "external_target");
    const artifact::DataRange ranges[]{{15, 16}};
    const auto overlap = native::DecodeFlow(code, target.decode, data, {}, {}, ranges);
    Rejected(word, overlap ? &*overlap : nullptr, Stage::kControl, "control_enters_data", 12);
    Record(word, "external_target");
    Record(word, "control_enters_data");
  }
}

void MaskedCallTargets() {
  constexpr unsigned word = 0xd63f0000;  // BLR X0
  for (unsigned bits : {32u, 64u}) {
    native::Flow flow;
    flow.leaders = 4;
    flow.calls = {5};
    auto& p = flow.graph;
    p.resize(7);
    p[0].operation.emplace(Op::kZero, 64, 0, 2);
    p[0].target = 3;
    p[1].leader = 1;
    p[1].operation.emplace(Op::kConstant, bits, 1).value = 0x11;
    p[2].operation.emplace(Op::kBranch, 64);
    p[2].target = 4;
    p[3].leader = 2;
    p[3].operation.emplace(Op::kConstant, bits, 1).value = 0x31;
    p[4].leader = 3;
    auto& mask = p[4].operation.emplace(Op::kAnd, bits, 0, 1);
    mask.immediate = true;
    mask.value = 0xf;
    p[5].operation.emplace(Op::kCall, 64, 0, 0).register_target = true;
    p[6].operation.emplace(Op::kReturn, 64);
    auto call_target = [&] {
      return native::ProveRegisterReads(flow, arm64::kRegisters, native::CallDomain{0, true})
          .At(5, native::RegisterFacts::Purpose::kCallTarget);
    };
    CHECK(call_target() == 1);
    p[3].operation->value = 0x32;
    CHECK(!call_target());

    // The loop reads the current value before clearing bits for the next
    // iteration. The call can observe either the first or a later pass.
    flow.leaders = 3;
    p[0].operation.emplace(Op::kConstant, bits, 1).value = 0x11;
    p[0].target = 0;
    p[1].operation = mask;
    auto& update = p[2].operation.emplace(Op::kAnd, bits, 1, 1);
    update.immediate = true;
    update.value = 0xf;  // Only the discarded high bits change.
    p[2].target = 0;
    p[3].leader = 0;
    auto& decrement = p[3].operation.emplace(Op::kSub, 64, 2, 2);
    decrement.immediate = true;
    decrement.value = 1;
    p[4].leader = 0;
    p[4].operation.emplace(Op::kNonzero, 64, 0, 2);
    p[4].target = 1;
    p[5].leader = 2;
    CHECK(call_target() == 1);
    update.value = 0x10;  // The next pass produces zero instead of one.
    CHECK(!call_target());
  }
}

void PhysicalLocations() {
  using namespace artifact;
  const unsigned word = kRet;
  const auto body = Code({kNop, kNop, kRet});
  auto fn = [&](std::uint64_t address) {
    return Function{VirtualAddress{address}, Evidence::kDefinedFunction, {}, body, {}};
  };
  Function entries[] = {fn(0x2000), fn(0x1000), fn(0x2010), fn(0x1004), fn(0x3000),
                        fn(0x4000), fn(0x5000), fn(0x6000), fn(0x6000), fn(0x7000)};
  entries[0].preemptible = true;  // Still has a physical location.
  entries[2].embedded_data.push_back({5, 7});
  entries[4].fragmented_instructions = 2;
  entries[5].refusal = "load_mismatch";
  entries[6].code = entries[6].code.first(6);
  entries[9].start = SectionOffset{1, 0x7000};
  const native::CallIndex index(entries, native::AddressModel::kRebased, target,
                                native::detail::Solve<abi::Aapcs64>);
  const auto entry = index.LocateCode({0x2000});
  const auto inside = index.LocateCode({0x2008});
  CHECK(entry && entry->function == 0 && entry->offset == 0);
  CHECK(inside && inside->function == 0 && inside->offset == 8);
  const auto after = index.LocateCode({0x2018});
  CHECK(after && after->function == 2);
  for (const auto address : {0u, 0x1000u, 0x1008u, 0x2002u, 0x200cu, 0x2014u,
                             0x3004u, 0x4000u, 0x5004u, 0x6000u, 0x7000u})
    CHECK(!index.LocateCode({address}));
  for (unsigned count : {200u, 201u, 400u, 800u}) {
    std::vector<std::uint8_t> bytes(count * 8);
    auto mixed = fn(0x8000);
    mixed.code = bytes;
    for (unsigned i = 0; i < count; ++i)
      mixed.embedded_data.push_back({8 * i + 4, 8 * i + 8});
    const auto verify = [&](bool valid) {
      const native::CallIndex ranges(std::span(&mixed, 1), native::AddressModel::kRebased, target,
                                     native::detail::Solve<abi::Aapcs64>);
      for (unsigned i = 0; i < count; ++i) {
        CHECK(ranges.LocateCode({0x8000 + 8 * i}).has_value() == valid);
        CHECK(!ranges.LocateCode({0x8004 + 8 * i}));
      }
    };
    verify(true);
    std::swap(mixed.embedded_data.front(), mixed.embedded_data.back());
    verify(false);
  }
}

void LoadAcrossResponses() {
  using namespace artifact;
  constexpr unsigned word = 0xd63f0260;  // BLR X19
  constexpr unsigned load = 0xf9400073;  // LDR X19,[X3]
  constexpr unsigned call = 0xd63f0020;  // BLR X1
  constexpr unsigned replace = 0xaa0203f3;  // MOV X19,X2
  constexpr unsigned choose = 0xb4000060;  // CBZ X0,+12
  constexpr unsigned skip = 0x14000002;  // B +8
  constexpr std::array actions{kNop, load, call, replace};
  // Enumerate each path independently. An opaque response discards
  // the old register, even for a normally preserved X19.
  auto step = [](std::optional<unsigned> prior, unsigned action, unsigned offset, bool preserves) {
    if (action == kNop || (preserves && action == call)) return prior;
    if (action == load) return std::optional{offset};
    return std::optional<unsigned>{};
  };
  constexpr unsigned jump = 0xd61f00e0;  // BR X7
  constexpr unsigned disabled = 0x0420e3e0;  // CNTB X0, ALL
  for (const std::optional<unsigned> end : std::array<std::optional<unsigned>, 4>{kRet, {}, jump, disabled})
    for (auto a : actions) for (auto b : actions)
    for (auto c : actions) for (auto d : actions) {
      auto bytes = Code({call, load, choose, a, skip, b, choose | 4u, c, skip, d, word, end.value_or(kRet)});
      if (!end) bytes.resize(bytes.size() - 4);
      const auto reference = [&](bool preserves) -> std::optional<unsigned> {
        std::optional<unsigned> expected;
        bool first = true;
        for (bool left : {false, true}) for (bool right : {false, true}) {
          auto value = step(4, left ? a : b, left ? 12 : 20, preserves);
          value = step(value, right ? c : d, right ? 28 : 36, preserves);
          if (first) expected = value;
          else if (value != expected) return {};
          first = false;
        }
        return expected;
      };
      Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
      const native::CallIndex index(std::span(&fn, 1), native::AddressModel::kRebased, target,
                                    native::detail::Solve<abi::Aapcs64>, abi::Aapcs64::scalar);
      const auto strict = index.Recover(0);
      CHECK(std::holds_alternative<Failure>(strict));
      RecoveryEvidence facts;
      const auto view = index.Recover(0, nullptr, 0, {}, &facts);
      CHECK(std::holds_alternative<Failure>(view));
      CHECK(std::get<Failure>(strict).reason == std::get<Failure>(view).reason);
      CHECK(!facts.summary.calls.empty() && facts.summary.calls.back().offset == 40);
      CHECK(facts.summary.incomplete_continuation == !end);
      CHECK(!facts.reading_jumps.empty() == (end == jump));
      CHECK(!facts.reading_stops.empty() == (end == disabled));
      CHECK(std::get<Failure>(strict).offset == std::get<Failure>(view).offset);
      if (!end) {
        CHECK(std::get<Failure>(view).reason == "fallthrough_outside");
        CHECK(std::get<Failure>(view).offset == 40);
        CHECK(facts.summary.open_control && !facts.verification.closed);
      }
      const auto& source = facts.summary.calls.back().target_load;
      const auto expected = reference(false);
      CHECK(source.has_value() == expected.has_value());
      if (source) CHECK(source->offset == *expected && source->base == 3);
      const auto& conditional = facts.summary.calls.back().conditional_target_load;
      const auto preserved = reference(true);
      CHECK(conditional.has_value() == (!expected && preserved.has_value()));
      if (conditional) CHECK(conditional->offset == *preserved && conditional->base == 3);
    }
}

void EntryLoadIdentity() {
  using namespace artifact;
  const unsigned word = 0xd63f0120;  // BLR X9
  ReadingCall call{24, false};
  call.target_register = 9;
  call.target_load = TargetLoadOperand{8, 0, 7, 3, 32, 8, true};
  RegisterDestination target{9, false};
  target.load = TargetLoad{*call.target_load};
  target.load->index_upper = 15;  // Entry-only evidence.
  EntryStop stop{24, EntryStop::Kind::kCall, target};
  CHECK(call.MatchesEntryLoad(stop));
  auto differs = [&](auto alter) {
    auto other = stop;
    alter(std::get<RegisterDestination>(other.destination));
    CHECK(!call.MatchesEntryLoad(other));
  };
  differs([](auto& reg) { reg.authenticated = true; });
  differs([](auto& reg) { ++reg.number; });
  differs([](auto& reg) { reg.load.reset(); });
  differs([](auto& reg) { reg.load->offset += 4; });
  differs([](auto& reg) { ++reg.load->base; });
  differs([](auto& reg) { reg.load->displacement = 8; });
  differs([](auto& reg) { ++reg.load->index; });
  differs([](auto& reg) { reg.load->index_width = 64; });
  differs([](auto& reg) { reg.load->index_signed = false; });
  differs([](auto& reg) { reg.load->scale = 4; });
  call.tail = true;
  CHECK(!call.MatchesEntryLoad(stop));
  call.tail = false;
  stop.offset += 4;
  CHECK(!call.MatchesEntryLoad(stop));
  stop.offset -= 4;
  stop.kind = EntryStop::Kind::kJump;
  CHECK(!call.MatchesEntryLoad(stop));
}

void SparsePhysicalCalls() {
  constexpr unsigned word = 0x94000800;  // BL to PC + 8192
  constexpr unsigned tail = 0x14000800;
  constexpr unsigned indirect = 0xd63f0060;
  constexpr unsigned stop = 0xd503233f;
  for (unsigned gap : {1u, 200u, 201u, 402u, 804u}) {
    const auto check = [&](std::initializer_list<unsigned> end, bool expected) {
      auto bytes = Code({0x14000000u | (gap + 1)});
      bytes.resize((gap + 1) * 4, 0xff);
      const auto suffix = Code(end);
      bytes.insert(bytes.end(), suffix.begin(), suffix.end());
      const artifact::CodeWindow windows[]{{0x1000, bytes}};
      const VirtualAddress targets[]{{0x1000}};
      const native::CallIndex physical({}, native::AddressModel::kRebased, target,
                                       native::detail::Solve<abi::Aapcs64>);
      unsigned visits = 0;
      physical.RecoverCalledPrefixes(windows, targets, [&](artifact::CalledPrefix&& prefix) {
        ++visits;
        CHECK(expected && prefix.binding.bytes == bytes.size() && prefix.requests.size() == 2);
        CHECK(!prefix.paths.CoversLoadedLeaf() && prefix.paths.Covers(2));
        const auto& first = prefix.requests.front();
        const auto& last = prefix.requests.back();
        const auto offset = (gap + 1) * 4;
        CHECK(first.offset == offset && !first.tail && !first.function);
        CHECK(first.address && first.address->value == 0x3000 + offset);
        CHECK(last.offset == offset + 4 && !last.function);
        if (last.tail) {
          CHECK(last.address && last.address->value == 0x3000 + offset + 4);
          CHECK(prefix.paths.tails == 1 && prefix.instruction_stops.empty());
        } else {
          CHECK(last.target_register == 3 && !last.address && !prefix.paths.tails);
          CHECK(prefix.instruction_stops.size() == 1 &&
                prefix.instruction_stops.front().witnessed_offset == offset + 8);
        }
      });
      CHECK(visits == unsigned(expected));
    };
    check({word, tail}, true);
    check({word, indirect, stop}, true);
    check({word, indirect}, false);  // No physical continuation.
    check({word, 0xffffffff}, false);
    check({word, 0xd61f0060}, false);  // Unresolved register jump.
    check({0x97ffffffu - gap, kRet}, false);  // No isolated function-zero binding.
  }
}

void InteriorTargetWindows() {
  constexpr unsigned word = kRet;
  using artifact::Evidence;
  const auto bytes = Code({kNop, kNop, kRet});
  artifact::Function owner{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
  const VirtualAddress targets[]{{0x1000}, {0x1004}, {0x1008}};
  const auto recover = [&](std::span<const artifact::Function> functions,
                           std::span<const VirtualAddress> addresses,
                           const artifact::IsDirectDestination& direct) {
    const native::CallIndex physical(functions, native::AddressModel::kRebased, target,
                                     native::detail::Solve<abi::Aapcs64>);
    std::vector<std::uint64_t> offsets;
    physical.RecoverCalledPrefixes({}, addresses, [&](artifact::CalledPrefix&& prefix) {
      CHECK(prefix.interior && !prefix.interior->function);
      if (prefix.paths.fallthrough_exit) {
        CHECK(prefix.paths.CoversStoppedPrefix() && !prefix.paths.CoversLoadedLeaf());
        CHECK(prefix.paths.range_bytes == 4 && prefix.binding.bytes == 4);
        CHECK(prefix.body.find("env.fallthrough(s, ") != std::string::npos);
        auto altered = prefix.paths;
        altered.range_bytes = 0;
        CHECK(!altered.CoversStoppedPrefix());
      } else CHECK(prefix.paths.CoversLoadedLeaf());
      CHECK(prefix.binding.entry == 0x1000 + prefix.interior->offset);
      offsets.push_back(prefix.interior->offset);
    }, [&](const auto&) { CHECK(false); }, {}, {}, direct);
    return offsets;
  };
  const auto direct = [](VirtualAddress) { return true; };
  const auto single = std::span(&owner, 1);
  CHECK(recover(single, targets, {}).empty());
  CHECK((recover(single, targets, direct) == std::vector<std::uint64_t>{4, 8}));
  CHECK(recover(single, targets, [](VirtualAddress a) { return a.value == 0x1004; }).empty());
  CHECK(recover(single, std::span(targets).first(2), direct) == std::vector<std::uint64_t>{4});
  const artifact::Function overlapping[]{owner, owner};
  CHECK(recover(overlapping, targets, direct).empty());
  const auto reject = [&](auto change) {
    auto invalid = owner;
    change(invalid);
    CHECK(recover({&invalid, 1}, targets, direct).empty());
  };
  reject([](auto& fn) { fn.fragmented_instructions = 2; });
  reject([](auto& fn) { fn.refusal = "invalid"; });
  reject([](auto& fn) { fn.calls.emplace_back(); });
  reject([](auto& fn) { fn.exceptions = std::make_shared<artifact::ExceptionTable>(); });
  reject([](auto& fn) { fn.embedded_data.push_back({8, 12}); });
  reject([](auto& fn) { fn.evidence = Evidence::kEntry; });
  const auto short_body = Code({kNop, kNop});
  reject([&](auto& fn) { fn.code = short_body; });
  reject([&](auto& fn) { fn.code = artifact::Bytes{bytes}.first(11); });
  const auto unknown = Code({kNop, 0xffffffff, kRet});
  auto invalid = owner;
  invalid.code = unknown;
  CHECK(recover({&invalid, 1}, targets, direct) == std::vector<std::uint64_t>{8});
  // A nonterminal call must keep its local link. The farther target
  // also constrains the bias independently of the physical window end.
  const auto with_call = Code({kNop, 0x94000800, 0x91000400, kRet});
  const artifact::Function caller{VirtualAddress{0x1000}, Evidence::kFrameRange, {}, with_call, {}};
  const VirtualAddress split[]{{0x1004}, {0x100c}};
  const native::CallIndex physical({&caller, 1}, native::AddressModel::kRebased, target,
                                   native::detail::Solve<abi::Aapcs64>);
  unsigned visits = 0;
  physical.RecoverCalledPrefixes({}, split, [&](artifact::CalledPrefix&& prefix) {
    ++visits;
    if (prefix.binding.entry == 0x100c) {
      CHECK(prefix.paths.CoversLoadedLeaf());
      return;
    }
    CHECK(prefix.paths.fallthrough_exit && prefix.paths.range_bytes == 8 && prefix.paths.Covers(1));
    CHECK(prefix.requests.size() == 1 && !prefix.requests[0].tail && !prefix.requests[0].offset);
    CHECK(prefix.maximum_bias == UINT64_MAX - 0x3004);
  }, {}, {}, {}, direct);
  CHECK(visits == 2);
  for (unsigned count : {200u, 201u, 402u, 804u}) {
    auto body = Code({kNop});
    const auto nop = Code({kNop});
    const auto ret = Code({kRet});
    std::vector<VirtualAddress> addresses;
    for (unsigned i = 0; i < count; ++i) {
      addresses.push_back({0x1000 + body.size()});
      const auto& instruction = i + 1 == count ? ret : nop;
      body.insert(body.end(), instruction.begin(), instruction.end());
    }
    const auto check = [&] {
      const artifact::Function frame{VirtualAddress{0x1000}, Evidence::kFrameRange, {}, body, {}};
      const auto offsets = recover({&frame, 1}, addresses, direct);
      CHECK(offsets.size() == count);
      for (unsigned i = 0; i < count; ++i) CHECK(offsets[i] == (i + 1) * 4);
    };
    check();
    for (unsigned i = 1; i < count; ++i) std::ranges::copy(ret, body.begin() + i * 4);
    check();
  }
}

void ProfileTargetWindows() {
  constexpr unsigned word = 0xd503245f;  // BTI C
  const auto bytes = Code({word, kRet, word, 0xffffffff, word, kRet});
  const artifact::CodeWindow windows[]{{0x1000, bytes}};
  const VirtualAddress all[]{{0x1000}, {0x1004}, {0x1008}, {0x1010}};
  const VirtualAddress joined[]{{0x1000}, {0x1008}, {0x1010}};
  const native::CallIndex physical({}, native::AddressModel::kRebased, target,
                                   native::detail::Solve<abi::Aapcs64>);
  const auto verify = [&](std::span<const VirtualAddress> addresses, bool enabled) {
    std::vector<std::uint64_t> selected, conditional;
    unsigned probes = 0;
    physical.RecoverCalledPrefixes(windows, addresses, [&](artifact::CalledPrefix&& prefix) {
      selected.push_back(prefix.binding.entry);
    }, {}, [&](const std::string& profile, artifact::CalledPrefix&& prefix) {
      CHECK(profile == "arm64+bti" && prefix.binding.bytes == 8 && prefix.paths.CoversLoadedLeaf());
      conditional.push_back(prefix.binding.entry);
    }, [&](artifact::Bytes first) {
      ++probes;
      CHECK(first.size() == 4 && std::ranges::equal(first, windows[0].bytes.first(4)));
      const std::string profile = enabled ? "arm64+bti" : "arm64";
      return std::pair{profile, *arm64::SelectDecoder(profile)};
    });
    CHECK(probes == 3);
    // A rejected neighbour still bounds the first target. Neither a
    // disabled replay nor an unknown successor can publish a body.
    const bool split = addresses.size() == std::size(all);
    CHECK(selected.size() == unsigned(split) && (!split || selected.front() == 0x1004));
    CHECK(conditional.size() == (enabled ? (split ? 1u : 2u) : 0u));
    if (enabled) CHECK(conditional.front() == (split ? 0x1010 : 0x1000) && conditional.back() == 0x1010);
  };
  verify(all, true);
  verify(joined, true);
  verify(joined, false);
  verify(all, true);
  // A gate in the interior has two independent outcomes. The selected
  // decoder must still stop even when the alternate can reach a return.
  const auto delayed = [&](unsigned padding, unsigned last, bool enabled, bool inert = false) {
    auto body = Code({inert ? kNop : 0x91000400u});  // ADD X0, X0, #1
    const auto nop = Code({kNop});
    for (unsigned i = 1; i < padding; ++i) body.insert(body.end(), nop.begin(), nop.end());
    const auto suffix = Code({word, last});
    body.insert(body.end(), suffix.begin(), suffix.end());
    const artifact::CodeWindow window[]{{0x1000, body}};
    const VirtualAddress start[]{{0x1000}};
    unsigned primary = 0, alternate = 0, probes = 0;
    physical.RecoverCalledPrefixes(window, start, [&](artifact::CalledPrefix&& prefix) {
      ++primary;
      CHECK(prefix.instruction_stops.size() == 1 && prefix.instruction_stops.front().offset == padding * 4 &&
            prefix.binding.bytes == (padding + 1) * 4);
    }, {}, [&](const std::string& profile, artifact::CalledPrefix&& prefix) {
      ++alternate;
      CHECK(profile == "arm64+bti" && prefix.paths.CoversLoadedLeaf() &&
            prefix.instruction_stops.empty() && prefix.binding.bytes == body.size());
    }, [&](artifact::Bytes gate) {
      ++probes;
      CHECK(std::ranges::equal(gate, windows[0].bytes.first(4)));
      const std::string profile = enabled ? "arm64+bti" : "arm64";
      return std::pair{profile, *arm64::SelectDecoder(profile)};
    });
    CHECK(primary == unsigned(!inert) && probes == 1 && alternate == unsigned(enabled && last == kRet));
  };
  for (unsigned count : {1u, 200u, 201u, 400u, 800u}) {
    delayed(count, kRet, true);
    delayed(count, kRet, true, true);
  }
  delayed(2, kRet, false);
  delayed(2, 0xffffffff, true);
  // The alternate configuration only enables BTI. The other reachable
  // gate remains a pre-instruction stop, with no further profile retry.
  const auto split = Code({0xb4000060, 0x91000400, word, 0xd503233f, kRet});
  const artifact::CodeWindow window[]{{0x1000, split}};
  const VirtualAddress start[]{{0x1000}};
  unsigned primary = 0, alternate = 0, probes = 0;
  physical.RecoverCalledPrefixes(window, start, [&](artifact::CalledPrefix&& prefix) {
    ++primary;
    CHECK(prefix.instruction_stops.size() == 2 && prefix.instruction_stops[0].offset == 8 &&
          prefix.instruction_stops[1].offset == 12);
  }, {}, [&](const std::string& profile, artifact::CalledPrefix&& prefix) {
    ++alternate;
    CHECK(profile == "arm64+bti" && prefix.instruction_stops.size() == 1 &&
          prefix.instruction_stops.front().offset == 12 &&
          prefix.instruction_stops.front().reason == "requires_pauth");
  }, [&](artifact::Bytes gate) {
    ++probes;
    CHECK(std::ranges::equal(gate, windows[0].bytes.first(4)));
    return std::pair{std::string("arm64+bti"), *arm64::SelectDecoder("arm64+bti")};
  });
  CHECK(primary == 1 && alternate == 1 && probes == 1);
  // A sparse observation sees only reachable words. Changing the exact
  // decoder must not reuse the exploratory graph as execution evidence.
  for (unsigned count : {1u, 200u, 201u, 400u, 800u}) {
    auto program = Code({word, 0x14000000u | (count + 1)});
    const auto skipped = Code({0xd503233f});  // PACIASP, unreachable
    for (unsigned i = 0; i < count; ++i) program.insert(program.end(), skipped.begin(), skipped.end());
    const auto suffix = Code({0xd50322df, kRet});  // CLRBHB
    program.insert(program.end(), suffix.begin(), suffix.end());
    const artifact::CodeWindow windows[]{{0x1000, program}};
    for (bool exact : {true, false, true}) {
      unsigned attempts = 0, words = 0, published = 0;
      physical.RecoverCalledPrefixes(windows, start, [&](artifact::CalledPrefix&&) {
        CHECK(false);
      }, {}, [&](const std::string& profile, artifact::CalledPrefix&& prefix) {
        if (!published++) {
          CHECK(profile == "arm64+bti" && prefix.instruction_stops.size() == 1 &&
                prefix.instruction_stops.front().offset == (count + 2) * 4);
        } else {
          CHECK(profile == "arm64+bti+clrbhb" && prefix.paths.CoversLoadedLeaf() &&
                prefix.instruction_stops.empty() && prefix.binding.bytes == program.size());
        }
      }, [&](artifact::Bytes gate) {
        CHECK(gate.size() == 4);
        return std::pair{std::string("arm64+bti"), *arm64::SelectDecoder("arm64+bti")};
      }, {}, [&](artifact::Bytes bounded) {
        ++attempts;
        std::vector<std::string_view> observed;
        const auto read = arm64::ReadingDecoder(observed);
        CHECK(native::ObserveEntryWindow(bounded, [&](unsigned bits, std::size_t at) {
          ++words;
          return read(bits, at);
        }));
        auto result = arm64::ReplayDecoder("arm64", observed);
        CHECK(result && result->first == "arm64+bti+clrbhb");
        if (!exact) result->second = *arm64::SelectDecoder("arm64+bti");
        return result;
      });
      CHECK(attempts == 1 && words == 4 && published == (exact ? 2u : 1u));
    }
  }
}

void DirectCalls() {
  using namespace artifact;
  const unsigned word = 0x94000003;
  const auto caller = Code({0xf81f0ffe, word, 0xf84107fe, kRet});
  const auto callee = Code({kRet});
  Function functions[] = {{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, caller, {}},
                          {VirtualAddress{0x1010}, Evidence::kDefinedFunction, {}, callee, {}}};
  auto recover = [&](std::span<const Function> entries) {
    const native::CallIndex index(entries, native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    return index.Recover(0);
  };
  const auto missing = recover(std::span(functions).first(1));
  Rejected(word, std::get_if<Failure>(&missing), Stage::kControl, "unresolved_call_target");
  CHECK(std::holds_alternative<Source>(recover(functions)));
  Record(word, "unresolved_call_target");

  // The unknown store can overwrite the saved link. Only a checked
  // continuation is available, regardless of earlier indexed solves.
  const auto guarded = Code({0xf81f0ffe, 0xf9000001, 0xf84107fe, kRet});
  const auto indirect_writer = Code({0xf81f0ffe, 0xf9000001, 0xd63f0060, 0xf84107fe, kRet});
  const auto split_writer = Code({0xf81f0ffe, 0x14000003, 0xd63f0060, 0xffffffff,
                                  0xf9000001, 0xf84107fe, kRet});
  const auto direct = Code({0xf81f0ffe, 0xf9000001, 0x97fffff6, 0xf84107fe, kRet});
  for (auto model : {native::AddressModel::kFixed, native::AddressModel::kRebased}) {
    Function entries[] = {{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, callee, {}},
                          {VirtualAddress{0x1020}, Evidence::kDefinedFunction, {}, direct, {}},
                          {VirtualAddress{0x1040}, Evidence::kDefinedFunction, {}, guarded, {}},
                          {VirtualAddress{0x1060}, Evidence::kDefinedFunction, {}, indirect_writer, {}}};
    const native::CallIndex index(entries, model, target, native::detail::Solve<abi::Aapcs64>);
    CHECK(!index.RecoverCheckedLeaf(0) && !index.RecoverCheckedLeaf(4));
    const auto cold = index.RecoverCheckedLeaf(2);
    CHECK(cold && cold->checked_registers == (1u << arm64::kRegisters.link));
    CHECK(std::holds_alternative<Failure>(index.Recover(2)));
    const auto indexed = index.RecoverChecked(2);
    CHECK(indexed && indexed->body.text == cold->body.text);
    std::vector<std::size_t> bound{7, 8};
    CHECK(index.RecoverChecked(1, {}, nullptr, &bound).has_value());
    CHECK(bound.size() == 1 && bound.front() == 0);
    CHECK(!index.RecoverChecked(3, {}, nullptr, &bound) && bound.empty());
    CHECK(index.RecoverChecked(1, {}, nullptr, &bound) && bound.size() == 1 && bound.front() == 0);
    const auto reused = index.RecoverChecked(1, bound, nullptr, &bound);
    CHECK(reused && reused->dependencies == bound && bound.size() == 1 && bound.front() == 0);
    CHECK(!index.RecoverChecked(4, {}, nullptr, &bound) && bound.empty());
    CHECK(!index.RecoverCheckedLeaf(1) && !index.RecoverCheckedLeaf(3));
    const auto warm = index.RecoverCheckedLeaf(2);
    CHECK(warm && warm->body.text == cold->body.text && warm->checked_registers == cold->checked_registers);
    CHECK(std::holds_alternative<Failure>(index.Recover(2)));
    for (unsigned count : {4u, 5u, 6u}) {
      Function split{VirtualAddress{0x1080}, Evidence::kDefinedFunction, {}, split_writer, {}};
      split.fragmented_instructions = count;
      const native::CallIndex sparse(std::span(&split, 1), model, target, native::detail::Solve<abi::Aapcs64>);
      const auto leaf = sparse.RecoverCheckedLeaf(0);
      const auto complete = sparse.RecoverChecked(0);
      CHECK(leaf.has_value() == (count == 5) && leaf.has_value() == complete.has_value());
      if (leaf) CHECK(leaf->body.text == complete->body.text && leaf->body.instructions == count);
    }
  }

  // A final call still has a normal successor, outside this range.
  // Cold and warm strict requests must report the same first error.
  auto boundary = [&](std::initializer_list<unsigned> words, std::size_t sites,
                      std::string_view reason = "fallthrough_outside") {
    const auto bytes = Code(words);
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
    const native::CallIndex index(std::span(&fn, 1), native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>);
    const auto strict = index.Recover(0);
    CHECK(std::holds_alternative<Failure>(strict) && std::get<Failure>(strict).reason == reason);
    RecoveryEvidence evidence;
    const auto observed = index.Recover(0, nullptr, 0, {}, &evidence);
    CHECK(std::holds_alternative<Failure>(observed) && std::get<Failure>(observed).reason == reason);
    CHECK(std::get<Failure>(observed).offset == std::get<Failure>(strict).offset);
    CHECK(!evidence.verification.closed);
    const bool range = sites != 0;
    const auto relation = evidence.VisitCalls([](const auto&) {});
    CHECK(relation.range_prefix == range && !relation.modular && !relation.normal && !relation.CanChain());
    CHECK(evidence.open_body.empty() != range);
    if (range) {
      const auto& paths = evidence.verification.open_paths;
      CHECK(paths.range_bytes == bytes.size() && paths.matched == words.size());
      CHECK(evidence.open_body.find("env.redirect(s, ") != std::string::npos);
      auto altered = evidence;
      altered.summary.calls.back().offset += 4;
      CHECK(!altered.VisitCalls([](const auto&) {}).range_prefix);
      altered = evidence;
      altered.summary.incomplete_continuation = false;
      CHECK(!altered.VisitCalls([](const auto&) {}).modular);
    }
    if (!sites) {
      CHECK(evidence.reading.empty() && !evidence.summary.incomplete_continuation);
      return;
    }
    CHECK(evidence.summary.open_control && evidence.summary.incomplete_continuation);
    CHECK(evidence.summary.calls.size() == sites && !evidence.summary.calls.back().tail);
    CHECK(evidence.summary.calls.back().offset == bytes.size() - 4);
    const auto stop = "s.incomplete_before(" + std::to_string(bytes.size()) + ")";
    CHECK(evidence.reading.find("normal_return_of(") < evidence.reading.find(stop));
    CHECK(evidence.reading.find(stop) != std::string::npos);
    CHECK(evidence.reading.find("tail_transfer(") == std::string::npos);
  };
  boundary({word}, 1);
  boundary({0xd63f0060, word}, 2);                // BLR then BL
  boundary({0xb4000040, kNop, 0xd63f0080}, 1);   // two inputs to BLR
  boundary({kNop, kNop}, 0);
  boundary({0xb4000040, word}, 1, "external_target");  // separate taken and resume exits
  boundary({0xb4000040, 0x14000002, 0xffffffff, word}, 0);  // invalid sibling
  for (unsigned gap : {1u, 200u, 201u, 400u, 800u}) {
    auto scratch = target;
    scratch.roles.platform_use = native::PlatformRegisterUse::kCallerSaved;
    const auto replay = [&](unsigned count, unsigned first, bool trailing = false) {
      auto bytes = Code({0x14000000u | (gap + 1)});
      bytes.resize((gap + 1) * 4, 0xff);
      const auto tail = Code({first, 0xaa1203e0, kRet});  // MOV X0, X18
      bytes.insert(bytes.end(), tail.begin(), tail.end());
      if (trailing) bytes.resize(bytes.size() + 4);
      Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
      fn.fragmented_instructions = count;
      native::CallIndex index(std::span(&fn, 1), native::AddressModel::kRebased, target,
                              native::detail::Solve<abi::Aapcs64>);
      auto source = index.RecoverIndependentLeaf(0, scratch);
      CHECK(!index.RecoverIndependentLeaf(0, target));
      CHECK(!index.RecoverIndependentLeaf(1, scratch));
      auto again = index.RecoverIndependentLeaf(0, scratch);
      CHECK(bool(again) == bool(source));
      if (source) CHECK(again->text == source->text && source->instructions == count);
      return bool(source);
    };
    constexpr unsigned write_platform = 0xaa0003f2;  // MOV X18, X0
    CHECK(replay(4, write_platform));
    CHECK(!replay(3, write_platform));
    CHECK(!replay(5, write_platform));
    CHECK(!replay(4, write_platform, true));
    CHECK(!replay(4, 0x94000001));  // BL
    CHECK(!replay(4, 0xd61f0060));  // BR X3
    CHECK(!replay(4, 0xffffffff));
  }
  for (unsigned gap : {1u, 200u, 201u, 400u, 800u}) {
    auto bytes = Code({0x14000000u | (gap + 1)});
    bytes.resize((gap + 1) * 4, 0xff);
    const auto tail = Code({0xf9400013, kRet});  // LDR X19, [X0] clobbers a preserved register.
    bytes.insert(bytes.end(), tail.begin(), tail.end());
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
    const auto recover = [&](unsigned count) {
      fn.fragmented_instructions = count;
      native::CallIndex index(std::span(&fn, 1), native::AddressModel::kRebased, target,
                              native::detail::Solve<abi::Aapcs64>);
      RecoveryEvidence facts;
      CHECK(std::holds_alternative<Failure>(index.Recover(0, nullptr, 0, {}, &facts)));
      return facts;
    };
    auto facts = recover(3);
    const auto proof = facts.VisitCalls([](const auto&) {});
    CHECK(proof.state_leaf && !proof.dispatch && !proof.CanChain());
    CHECK(facts.verification.open_paths.fragmented_instructions == 3);
    CHECK(facts.verification.open_paths.memory_steps == 1);
    CHECK(facts.open_body.find("memory_site(env, image_bias + " +
          std::to_string(0x1000 + (gap + 1) * 4) + "ull, 1)") != std::string::npos);
    bytes[4] = 0;
    CHECK(recover(3).open_body == facts.open_body);
    CHECK(recover(4).open_body.empty());
    --facts.verification.open_paths.fragmented_instructions;
    CHECK(!facts.VisitCalls([](const auto&) {}).state_leaf);

    // The last word is a physical cut, even when its compact index is
    // unrelated to the instruction address. Never project it as a return.
    constexpr unsigned sign_link = 0xd503233f;
    const auto stop = Code({sign_link});
    std::copy(stop.begin(), stop.end(), bytes.end() - 4);
    const artifact::CodeWindow windows[]{{0x1000, bytes}};
    const VirtualAddress targets[]{{0x1000}};
    for (bool changed : {false, true}) {
      unsigned visits = 0, decodes = 0;
      auto machine = target;
      machine.decode = [&](unsigned bits, std::size_t offset) {
        if (bits == sign_link && ++decodes == 2 && changed) bits = kRet;
        return target.decode(bits, offset);
      };
      native::CallIndex physical({}, native::AddressModel::kRebased, machine,
                                 native::detail::Solve<abi::Aapcs64>);
      physical.RecoverCalledPrefixes(windows, targets, [&](artifact::CalledPrefix&& result) {
        ++visits;
        CHECK(result.paths.CoversStoppedPrefix() && !result.paths.CoversLoadedLeaf());
        CHECK(result.paths.matched == 3 && result.paths.memory_steps == 1);
        CHECK(result.instruction_stops.size() == 1 && result.binding.bytes == bytes.size());
        const auto& cut = result.instruction_stops.front();
        CHECK(cut.witnessed_offset == bytes.size() - 4 && cut.offset == cut.witnessed_offset);
        CHECK(result.body.find("env.before_instruction(s, (image_bias + " +
              std::to_string(0x1000 + cut.offset) + "ull))") != std::string::npos);
      });
      CHECK(decodes == 2 && visits == unsigned(!changed));
    }
  }
  enum class Scope { kNone, kUnwindPrefix, kServiceAdapter, kJumpPrefix, kRangePrefix, kStateLeaf,
                     kInstructionPrefix, kStatePrefix };
  auto prefix = [&](std::initializer_list<unsigned> words, bool handlers = false,
                    Scope expected = Scope::kNone, native::ScalarConvention reading = {0, 32}) {
    const auto bytes = Code(words);
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
    if (handlers) fn.exceptions = std::make_shared<ExceptionTable>();
    const native::CallIndex index(std::span(&fn, 1), native::AddressModel::kFixed, target,
                                  native::detail::Solve<abi::Aapcs64>, reading);
    RecoveryEvidence facts;
    const auto strict = index.Recover(0);
    const auto view = index.Recover(0, nullptr, 0, {}, &facts);
    CHECK(std::holds_alternative<Failure>(strict) && std::holds_alternative<Failure>(view));
    CHECK(std::get<Failure>(strict).reason == std::get<Failure>(view).reason);
    CHECK(std::get<Failure>(strict).offset == std::get<Failure>(view).offset);
    CHECK(!facts.verification.closed && facts.open_body.empty() == (expected == Scope::kNone));
    const auto relation = facts.VisitCalls([](const auto&) {});
    CHECK(!relation.dispatch && !relation.CanChain());
    CHECK(relation.state_leaf == (expected == Scope::kStateLeaf));
    CHECK(relation.state_prefix == (expected == Scope::kStatePrefix));
    CHECK(relation.instruction_prefix == (expected == Scope::kInstructionPrefix));
    if (relation.instruction_prefix) {
      CHECK(facts.open_body.find(facts.verification.open_paths.taken_exits ? "env.taken_edge(s, " :
                                 "env.before_instruction(s, ") != std::string::npos);
      CHECK(!facts.reading_stops.empty() && !facts.verification.open_completions_verified);
      CHECK(!facts.verification.open_paths.CoversLeaf());
      auto changed = facts;
      changed.reading_stops.front().offset += 4;
      CHECK(!changed.VisitCalls([](const auto&) {}).instruction_prefix);
      changed = facts;
      changed.reading_stops.front().taken_displacement = 0;
      CHECK(!changed.VisitCalls([](const auto&) {}).instruction_prefix);
      changed = facts;
      changed.reading_stops.clear();
      CHECK(!changed.VisitCalls([](const auto&) {}).instruction_prefix);
    }
    CHECK(relation.unwind_prefix == (expected == Scope::kUnwindPrefix));
    CHECK(relation.jump_prefix == (expected == Scope::kJumpPrefix));
    CHECK(relation.range_prefix == (expected == Scope::kRangePrefix ||
                                    ((relation.jump_prefix || relation.instruction_prefix) &&
                                     facts.summary.incomplete_continuation)));
    if (relation.jump_prefix) {
      CHECK(facts.open_body.find("env.before_jump(s, ") != std::string::npos);
      if (facts.summary.calls.empty()) {
        CHECK(!relation.ordinary && !relation.normal && !relation.modular);
        CHECK(facts.verification.open_paths.CoversJumpPrefix());
        CHECK(!facts.verification.open_paths.Covers(0) && !facts.verification.open_paths.CoversLeaf());
        CHECK(facts.verification.open_resume == OpenResumeProof::kNoCalls);
        CHECK(facts.open_body.find("call_with_resume") == std::string::npos);
        CHECK(facts.open_body.find("env.tail(") == std::string::npos);
      }
      CHECK(relation.range_prefix == facts.summary.incomplete_continuation);
      CHECK(!facts.verification.open_completions_verified);
      auto changed = facts;
      ++changed.reading_jumps.front().target_register;
      CHECK(!changed.VisitCalls([](const auto&) {}).jump_prefix);
      changed = facts;
      changed.reading_jumps.clear();
      CHECK(!changed.VisitCalls([](const auto&) {}).jump_prefix);
    }
    CHECK(relation.normal == (expected == Scope::kServiceAdapter));
    CHECK(relation.modular == (expected == Scope::kServiceAdapter));
    CHECK(relation.terminal_faults == (expected == Scope::kServiceAdapter));
    return facts;
  };
  // Only a unique linked entry may carry an instance-local proof.
  // Exercise the path that rejects BLR before normal address resolution.
  const auto range_call = Code({0xd63f03c0});  // BLR X30 reads the old link.
  {
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, range_call, {}};
    const native::CallIndex image(std::span(&fn, 1), native::AddressModel::kRebased, target,
                                  native::detail::Solve<abi::Aapcs64>);
    RecoveryEvidence facts;
    CHECK(std::holds_alternative<Failure>(image.Recover(0, nullptr, 0, {}, &facts)));
    const auto relation = facts.VisitCalls([](const auto&) {});
    CHECK(relation.range_prefix && !relation.modular && !relation.CanChain());
    CHECK(relation.maximum_bias == UINT64_MAX - 0x1004);
    facts.verification.open_binding->bytes += 4;
    CHECK(!facts.VisitCalls([](const auto&) {}).range_prefix);
  }
  const auto indirect = Code({0xd63f0060, kRet});
  for (unsigned other : {0x1000u, 0x1004u, 0x1008u}) {
    Function entries[] = {
        {VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, indirect, {}},
        {VirtualAddress{other}, Evidence::kDefinedFunction, {}, indirect, {}}};
    const native::CallIndex image(entries, native::AddressModel::kRebased, target,
                                  native::detail::Solve<abi::Aapcs64>);
    for (unsigned selected : {1u, 0u, 1u}) {
      RecoveryEvidence observed;
      const auto refused = image.Recover(selected, nullptr, 0, {}, &observed);
      CHECK(std::holds_alternative<Failure>(refused) && !observed.verification.closed);
      const auto relation = observed.VisitCalls([](const auto&) {});
      CHECK(relation.normal && !relation.dispatch && !relation.CanChain());
      CHECK(relation.modular == (other == 0x1008));
      CHECK(relation.maximum_bias.has_value() == relation.modular);
    }
  }
  constexpr unsigned service = 0xd4000001, call_zero = 0xd63f03e0;
  for (auto write : {0xaa0003f2u, 0xaa0003f3u, 0xaa0003feu}) {
    const auto state = prefix({write, kRet}, false, Scope::kStateLeaf);
    CHECK(state.summary.calls.empty() && state.verification.open_paths.CoversReturningLeaf());
    CHECK(state.open_body.find("env.return_to(s, u64(s.x30))") != std::string::npos);
    auto reject = [&](auto mutate) {
      auto changed = state;
      mutate(changed);
      const auto proof = changed.VisitCalls([](const auto&) {});
      CHECK(!proof.state_leaf && !proof.normal && !proof.modular && !proof.CanChain());
      CHECK(!proof.range_prefix && !proof.jump_prefix && !proof.unwind_prefix);
    };
    reject([](auto& e) { e.verification.open_paths.returns = 0; });
    reject([](auto& e) { e.verification.open_paths.requests = 1; });
    reject([](auto& e) { e.verification.open_paths.memory_steps = 1; });
    reject([](auto& e) { e.verification.open_paths.terminal_supervisor = true; });
    reject([](auto& e) { e.verification.open_paths.leaf_interactions_closed = false; });
    reject([](auto& e) { e.verification.open_completions_verified = false; });
    reject([](auto& e) { e.verification.unique_open_entry = false; });
    reject([](auto& e) { e.verification.open_binding->bytes = 4; });
    reject([](auto& e) { e.verification.open_resume = OpenResumeProof::kTailOnly; });
    reject([](auto& e) { e.summary.reading_explicit_return = true; });
    reject([](auto& e) { e.summary.reading_omits_handlers = true; });
    reject([](auto& e) { e.summary.has_return_site = false; });
  }
  for (unsigned reg = 0; reg < 32; ++reg) {
    if (reg == arm64::kRegisters.link) continue;
    const auto ret = 0xd65f0000u | (reg << 5);
    auto state = prefix({0xb4000041, kRet, ret}, false, Scope::kStatePrefix);
    CHECK(state.verification.open_paths.explicit_returns == 1);
    CHECK(state.verification.open_paths.returns == 2 && !state.verification.open_paths.CoversLeaf());
    const auto target = reg == arm64::kRegisters.zero ? "0ull" : "s.x" + std::to_string(reg);
    CHECK(state.open_body.find("env.return_to(s, u64(" + target + "))") != std::string::npos);
    state.verification.open_paths.explicit_returns = 0;
    CHECK(!state.VisitCalls([](const auto&) {}).state_prefix);
  }
  auto spin = prefix({0x91000400, 0x17ffffff}, false, Scope::kStatePrefix);
  CHECK(spin.verification.open_paths.no_local_exit && !spin.verification.open_paths.returns);
  CHECK(spin.open_body.find("volatile unsigned progress") != std::string::npos);
  spin.summary.has_return_site = true;
  CHECK(!spin.VisitCalls([](const auto&) {}).state_prefix);
  const auto state_service = prefix({0xaa0003f3, service, kRet}, false, Scope::kStateLeaf);
  CHECK(state_service.verification.open_paths.supervisor_sites == 1);
  CHECK(!state_service.verification.open_paths.interaction_closed);
  prefix({0xaa0003f3, 0xd4000022, kRet});
  prefix({0xaa0003f3, kRet}, true, Scope::kUnwindPrefix);
  const auto requests = [&](std::initializer_list<unsigned> words, bool present, bool selector) {
    native::Flow flow;
    const auto bytes = Code(words);
    CHECK(!native::DecodeFlow(bytes, target.decode, flow));
    CHECK(flow.boundaries.return_site);
    CHECK(flow.boundaries.environment_transfer == present);
    CHECK(flow.boundaries.needs_selector == selector);
    CHECK(flow.calls.empty());
  };
  for (unsigned instruction : {0xd40004a1u, 0xd4000022u, 0xd4000043u, 0xd45fffe0u}) {
    requests({instruction, kRet}, true, false);
    requests({service, instruction, kRet}, true, true);
    requests({instruction, service, kRet}, true, true);
    requests({0x14000002, instruction, kRet}, false, false);
  }
  requests({0x14000002, service, kRet}, false, false);
  native::Flow tail_only;
  const auto tail_words = Code({0x14000004, service, kRet});
  CHECK(!native::DecodeFlow(tail_words, target.decode, tail_only, VirtualAddress{0x1000}));
  CHECK(tail_only.calls.size() == 1 && !tail_only.boundaries.return_site &&
        !tail_only.boundaries.environment_transfer);
  requests({0xb4000040, service, kRet}, true, true);
  const auto resumed = prefix({0xaa0003f3, service, 0xaa1303e0, service, word, kRet}, true, Scope::kUnwindPrefix);
  CHECK(resumed.summary.reading_environment_boundary && resumed.summary.reading_omits_handlers);
  CHECK(resumed.summary.open_control && resumed.verification.open_control_verified);
  CHECK(!resumed.verification.open_completions_verified && resumed.verification.open_paths.supervisor_sites == 2);
  CHECK(resumed.reading_inputs.empty() && resumed.summary.calls.size() == 1);
  const auto request = resumed.reading.find("normal_resume_of(supervisor_call, s, immediate=0, pc=+4)");
  const auto repeat = resumed.reading.find("normal_resume_of(supervisor_call, s, immediate=0, pc=+12)");
  const auto use = resumed.reading.find("s.x19", request);
  CHECK(request < use && use < repeat);
  CHECK(repeat < resumed.reading.find("normal_return_of(") &&
        resumed.reading.find("site=+16") != std::string::npos);
  // A request is a state boundary regardless of its immediate or the
  // environment responsible for resumption. It is never a BL event.
  const auto check_resume = [&](unsigned instruction, std::string_view event) {
    const bool supported = instruction == 0xd40004a1;
    const auto facts = prefix({0xaa0003f3, instruction, 0xaa1303e0, word, kRet}, false,
                              supported ? Scope::kServiceAdapter : Scope::kNone);
    CHECK(facts.summary.reading_environment_boundary && facts.summary.open_control);
    CHECK(facts.verification.open_requests_verified == supported && facts.reading_inputs.empty());
    CHECK(facts.summary.calls.size() == 1 && facts.summary.calls.front().offset == 12);
    const auto marker = facts.reading.find(event);
    const auto reload = facts.reading.find("s.x19", marker);
    const auto next = facts.reading.find("normal_return_of(");
    CHECK(marker < reload && reload < next && next != std::string::npos);
  };
  check_resume(0xd40004a1, "normal_resume_of(supervisor_call, s, immediate=37, pc=+4)");
  check_resume(0xd4000022, "normal_resume_of(hypervisor_call, s, immediate=1, pc=+4)");
  check_resume(0xd4000043, "normal_resume_of(monitor_call, s, immediate=2, pc=+4)");
  check_resume(0xd45fffe0, "normal_resume_of(debug_halt, s, immediate=65535, pc=+4)");
  // XZR supplies a request value, not the address of a known function.
  // Relocating the caller must not relocate this value or erase the call.
  for (auto model : {native::AddressModel::kFixed, native::AddressModel::kRebased}) {
    const auto bytes = Code({call_zero, call_zero, kRet});
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
    const native::CallIndex index(std::span(&fn, 1), model, target,
                                  native::detail::Solve<abi::Aapcs64>);
    RecoveryEvidence facts;
    const auto view = index.Recover(0, nullptr, 0, {}, &facts);
    const auto strict = index.Recover(0);
    CHECK(std::holds_alternative<Failure>(view) && std::holds_alternative<Failure>(strict));
    CHECK(std::get<Failure>(view).reason == std::get<Failure>(strict).reason);
    CHECK(!facts.verification.closed && !facts.summary.open_control);
    CHECK(facts.summary.calls.size() == 2 && facts.verification.open_requests_verified);
    for (const auto& call : facts.summary.calls)
      CHECK(call.target_register == 31 && !call.address && !call.function && !call.tail);
    const auto relation = facts.VisitCalls([](const auto&) {});
    CHECK(relation.modular && facts.verification.open_paths.Covers(2));
    const auto first = facts.open_body.find("const u64 target = 0ull;");
    CHECK(first != std::string::npos);
    CHECK(facts.open_body.find("const u64 target = 0ull;", first + 1) != std::string::npos);
    CHECK(facts.open_body.find("s.x31") == std::string::npos);
  }
  const auto zero = prefix({call_zero, kRet}, true, Scope::kUnwindPrefix);
  CHECK(zero.summary.open_control && zero.verification.open_requests_verified);
  CHECK(!zero.verification.open_completions_verified);
  CHECK(zero.summary.calls.size() == 1 && zero.summary.calls[0].target_register == 31);
  CHECK(!zero.summary.calls[0].address && !zero.summary.calls[0].function);
  CHECK(zero.reading.find("normal_return_of(0ull, s, site=+0)") != std::string::npos);
  CHECK(prefix({service, word, 0xffffffff}).reading.empty());
  for (bool handlers : {false, true}) {
    for (bool last_service : {false, true}) {
      constexpr unsigned invoke = 0xd63f0060;
      auto facts = prefix({last_service ? invoke : service, last_service ? service : invoke},
                          handlers, Scope::kRangePrefix);
      const auto& paths = facts.verification.open_paths;
      CHECK(paths.supervisor_sites == 1 && paths.requests == 1 && paths.range_bytes == 8 &&
            paths.terminal_supervisor == last_service && paths.reachable == 2 && paths.matched == 2);
      CHECK(facts.summary.reading_omits_handlers == handlers && facts.summary.reading_environment_boundary);
      CHECK(facts.resume_stop.begin == facts.resume_stop.end);
      const auto reject = [](const RecoveryEvidence& changed) {
        const auto proof = changed.VisitCalls([](const auto&) {});
        CHECK(!proof.range_prefix && !proof.modular && !proof.dispatch && !proof.normal);
      };
      auto changed = facts;
      changed.verification.open_paths.terminal_supervisor = !last_service;
      reject(changed);
      changed = facts;
      changed.verification.open_paths.supervisor_sites = 0;
      reject(changed);
      changed = facts;
      changed.verification.open_paths.range_bytes = 4;
      reject(changed);
      changed = facts;
      changed.verification.open_paths.interaction_closed = false;
      reject(changed);
    }
  }
  const auto resumed_end = prefix({service, word, kNop}, false, Scope::kRangePrefix);
  CHECK(resumed_end.verification.open_paths.fallthrough_exit &&
        !resumed_end.verification.open_paths.terminal_supervisor &&
        resumed_end.open_body.find("env.fallthrough(s, ") != std::string::npos);
  CHECK(prefix({0xd4000022, word}).open_body.empty());
  CHECK(prefix({word, 0xd4000043}).open_body.empty());
  const auto outside = prefix({0xb4000040, word}, false, Scope::kInstructionPrefix);
  CHECK(outside.reading_stops.size() == 1 && outside.reading_stops[0].taken_displacement == 8);
  CHECK(outside.reading.find("s.incomplete_taken_edge(0, 8)") != std::string::npos);
  CHECK(outside.reading.find("s.incomplete_before(8)") != std::string::npos);
  CHECK(outside.resume_stop.begin < outside.resume_stop.end &&
        outside.resume_stop.end <= outside.reading.size());
  CHECK(outside.reading.substr(outside.resume_stop.begin, outside.resume_stop.end - outside.resume_stop.begin)
            .find("s.incomplete_before(8)") != std::string::npos);
  // At the last word the explicit edge can be local, or alias the implicit
  // successor address. Neither case permits dropping the predicate.
  const auto end_loop = prefix({word, 0xb4ffffe0}, false, Scope::kRangePrefix);
  CHECK(end_loop.verification.open_paths.fallthrough_exit &&
        end_loop.open_body.find("env.fallthrough(s, ") != std::string::npos);
  auto wrong_end = end_loop;
  wrong_end.verification.open_paths.fallthrough_exit = false;
  CHECK(!wrong_end.VisitCalls([](const auto&) {}).range_prefix);
  wrong_end = end_loop;
  wrong_end.summary.calls.front().offset = 4;
  CHECK(!wrong_end.VisitCalls([](const auto&) {}).range_prefix);
  CHECK(end_loop.summary.incomplete_continuation && end_loop.reading_stops.empty());
  CHECK(end_loop.summary.calls.size() == 1 && end_loop.summary.calls[0].offset == 0);
  const auto call_in_loop = end_loop.reading.find("normal_return_of(");
  const auto loop_condition = end_loop.reading.find("while (s.x0 == 0)");
  const auto boundary_after_loop = end_loop.reading.find("s.incomplete_before(8)");
  CHECK(end_loop.reading.find("do {") < call_in_loop && call_in_loop < loop_condition &&
        loop_condition < boundary_after_loop && boundary_after_loop != std::string::npos);
  const auto same_pc = prefix({0xb4000020}, false, Scope::kInstructionPrefix);
  CHECK(same_pc.verification.open_paths.taken_exits == 1 &&
        same_pc.verification.open_paths.matched == 1 && same_pc.verification.open_paths.fallthrough_exit);
  CHECK(same_pc.open_body.find("env.fallthrough(s, ") != std::string::npos);
  auto altered_edge = same_pc;
  altered_edge.verification.open_paths.taken_exits = 0;
  CHECK(!altered_edge.VisitCalls([](const auto&) {}).instruction_prefix);
  altered_edge = same_pc;
  altered_edge.verification.open_paths.fallthrough_exit = false;
  CHECK(!altered_edge.VisitCalls([](const auto&) {}).instruction_prefix);
  CHECK(same_pc.summary.incomplete_continuation && same_pc.summary.calls.empty());
  CHECK(same_pc.reading_stops.size() == 1 && same_pc.reading_stops[0].taken_displacement == 4);
  CHECK(same_pc.reading.find("s.incomplete_taken_edge(0, 4)") != std::string::npos);
  CHECK(same_pc.reading.find("s.incomplete_before(4)") != std::string::npos);
  // An invalid instruction discovered only via the final taken edge still
  // prevents publishing a prefix. The original refusal remains unchanged.
  CHECK(prefix({0x14000002, 0xffffffff, 0xb4ffffe0}).reading.empty());
  const auto backward = prefix({0xb4ffffe0, 0x91000400, kRet}, false, Scope::kInstructionPrefix);
  CHECK(backward.summary.calls.empty() && backward.summary.open_control);
  CHECK(backward.reading.find("s.incomplete_taken_edge(0, -4)") != std::string::npos);
  CHECK(prefix({0xb4000040, 0xffffffff}).reading.empty());
  constexpr unsigned count = 0x0420e3e0;  // CNTB X0, ALL, unavailable in baseline
  // Either discovery order must retain the original strict failure. A
  // disabled instruction is not a NOP and cannot reach the word after it.
  constexpr auto cut = Scope::kInstructionPrefix;
  const auto mixed_cut = prefix({0xb4ffffe0, count}, false, cut);
  CHECK(mixed_cut.verification.open_paths.instruction_exits == 1 &&
        mixed_cut.verification.open_paths.taken_exits == 1);
  CHECK(mixed_cut.open_body.find("env.before_instruction(s, ") != std::string::npos);
  for (const auto& facts : {prefix({0xb4000040, count, word}, false, cut),
                            prefix({0xb4000040, 0x14000002, count, word}, false, cut)}) {
    CHECK(facts.summary.open_control && facts.summary.incomplete_continuation);
    CHECK(facts.reading_stops.size() == 1 && facts.reading_stops[0].reason == "requires_sve");
    CHECK(facts.summary.calls.size() == 1 && !facts.summary.calls.front().tail);
    CHECK(facts.reading.find("s.incomplete_before(" + std::to_string(facts.reading_stops[0].offset) +
                             ")") != std::string::npos);
    const auto end = facts.summary.calls.front().offset + 4;
    CHECK(facts.reading.find("s.incomplete_before(" + std::to_string(end) + ")") != std::string::npos);
  }
  const auto leaf = prefix({0x91000400, count, word}, false, cut);
  CHECK(leaf.verification.open_entry.words == 1 && leaf.verification.open_paths.instruction_exits == 1);
  auto split_cut = prefix({0xb4000040, count, count}, false, cut);
  CHECK(split_cut.verification.open_paths.instruction_exits == 2);
  split_cut.reading_stops.back() = split_cut.reading_stops.front();
  CHECK(!split_cut.VisitCalls([](const auto&) {}).instruction_prefix);
  for (unsigned exits : {200u, 201u, 400u, 800u}) {
    std::vector<std::uint8_t> bytes;
    const auto pair = Code({0xb4000040, count});
    for (unsigned i = 1; i < exits; ++i) bytes.insert(bytes.end(), pair.begin(), pair.end());
    const auto last = Code({count});
    bytes.insert(bytes.end(), last.begin(), last.end());
    Function fn{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, bytes, {}};
    native::CallIndex index(std::span(&fn, 1), native::AddressModel::kFixed, target,
                            native::detail::Solve<abi::Aapcs64>);
    RecoveryEvidence facts;
    CHECK(std::holds_alternative<Failure>(index.Recover(0, nullptr, 0, {}, &facts)));
    CHECK(facts.VisitCalls([](const auto&) {}).instruction_prefix);
    CHECK(facts.verification.open_paths.instruction_exits == exits);
    CHECK(facts.verification.open_paths.matched == 2 * exits - 1);
    // Every taken edge leaves at the same end address, while the last
    // fallthrough returns. Each predicate still owns a separate event.
    std::vector<std::uint8_t> branches;
    for (unsigned i = 0; i < exits; ++i) {
      const auto branch = Code({0xb4000000u | ((exits + 1 - i) << 5) | (i % 31)});
      branches.insert(branches.end(), branch.begin(), branch.end());
    }
    const auto ret = Code({kRet});
    branches.insert(branches.end(), ret.begin(), ret.end());
    Function edges{VirtualAddress{0x4000}, Evidence::kDefinedFunction, {}, branches, {}};
    native::CallIndex edge_index(std::span(&edges, 1), native::AddressModel::kRebased, target,
                                 native::detail::Solve<abi::Aapcs64>);
    RecoveryEvidence edge_facts;
    CHECK(std::holds_alternative<Failure>(edge_index.Recover(0, nullptr, 0, {}, &edge_facts)));
    CHECK(edge_facts.VisitCalls([](const auto&) {}).instruction_prefix);
    CHECK(edge_facts.verification.open_paths.matched == exits + 1);
    CHECK(edge_facts.verification.open_paths.taken_exits == exits);
    CHECK(edge_facts.verification.open_paths.returns == 1);
  }
  // Two independent definitions feed an addition before a feature gate.
  // The rejected suffix must not consume either reaching value.
  const auto arithmetic = prefix({0x91000408, 0x91000829, 0x8b090102, count, word}, false, cut);
  CHECK(arithmetic.reading.find("s.incomplete_before(12)") != std::string::npos);
  CHECK(arithmetic.reading.find("s.x8 + s.x9") == std::string::npos);
  CHECK(arithmetic.reading.find("s.x0 + 1ull") != std::string::npos);
  CHECK(arithmetic.reading.find("s.x1 + 2ull") != std::string::npos);
  CHECK(arithmetic.summary.calls.empty() && arithmetic.reading_stops.size() == 1);
  CHECK(!leaf.summary.incomplete_continuation && leaf.summary.calls.empty());
  CHECK(leaf.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(prefix({count, word}).reading.empty());
  CHECK(prefix({kNop, count}).reading.empty());
  const auto invalid = prefix({0xb4000040, count, 0xffffffff});
  CHECK(invalid.reading.empty() && invalid.reading_stops.empty());
  constexpr unsigned jump7 = 0xd61f00e0, jump8 = 0xd61f0100;
  constexpr unsigned load9 = 0xf9400069, invoke9 = 0xd63f0120;
  for (bool handlers : {false, true}) {
    const auto range = prefix({load9, invoke9}, handlers, Scope::kRangePrefix);
    CHECK(range.summary.reading_omits_handlers == handlers);
    CHECK(range.summary.calls.front().target_load && range.summary.calls.front().target_load->offset == 0);
    CHECK(!range.summary.calls.front().function && !range.summary.calls.front().target_input);
    const auto split = prefix({0xb4000040, load9, invoke9}, handlers, Scope::kRangePrefix);
    CHECK(!split.summary.calls.front().target_load);
  }
  const auto stale = prefix({load9, invoke9, 0x17ffffff}, true, Scope::kUnwindPrefix);
  CHECK(stale.summary.reading_no_local_exit && !stale.summary.calls.front().target_load);
  for (const auto& result : {prefix({load9, invoke9, jump7}, false, Scope::kJumpPrefix),
                             prefix({load9, invoke9, count, invoke9}, false, cut),
                             prefix({0xb4ffffe0, load9, invoke9}, false, cut)}) {
    CHECK(result.summary.calls.size() == 1);
    const auto& call = result.summary.calls.front();
    CHECK(call.target_load && call.target_load->offset + 4 == call.offset && call.target_load->base == 3);
    CHECK(!call.address && !call.function && !call.target_input);
  }
  // A stop cannot supply a predecessor. An in-prefix bypass or reply can.
  for (const auto& result : {prefix({0xb4000040, load9, invoke9, jump7}, false, Scope::kJumpPrefix),
                             prefix({load9, invoke9, invoke9, count}, false, cut),
                             prefix({load9, invoke9, 0xb5ffffe0, jump7}, false, Scope::kJumpPrefix)})
    CHECK(!result.summary.calls.back().target_load);
  const auto service_jump = prefix({service, 0xd63f0060, jump7}, false, Scope::kJumpPrefix);
  CHECK(service_jump.verification.open_paths.supervisor_sites == 1);
  const auto combined = prefix({service, 0xb4000040, jump7, word}, false, Scope::kJumpPrefix);
  CHECK(combined.verification.open_paths.range_bytes == 16);
  const auto straight = prefix({0x91000400, 0x91000821});
  CHECK(straight.summary.incomplete_continuation && straight.summary.calls.empty());
  CHECK(straight.reading.find("s.incomplete_before(8)") != std::string::npos);
  const auto stops = prefix({0xb4000040, jump7, 0x91000400});
  CHECK(!stops.prepared_entry && stops.reading_jumps.size() == 1);
  CHECK(stops.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(stops.reading.find("s.incomplete_before(12)") != std::string::npos);
  for (auto unsupported : {0xd53fffffu, 0xd51fffe1u}) {
    const auto stopped = prefix({0x91000400, unsupported, word}, false, cut);
    CHECK(stopped.reading_stops.size() == 1 && stopped.summary.calls.empty());
    CHECK(stopped.reading.find("s.incomplete_before(4)") != std::string::npos);
    CHECK(prefix({unsupported, word}).reading.empty());
    CHECK(prefix({0x91000400, unsupported, word}, true, cut).summary.reading_omits_handlers);
  }
  const auto ready = prefix({0xb4000040, jump7, jump8}, false, Scope::kJumpPrefix);
  CHECK(ready.prepared_entry && ready.prepared_entry->stops.size() == 2);
  CHECK(ready.reading.empty() && ready.reading_jumps.size() == 2);
  CHECK(ready.verification.open_paths.register_exits == 2);
  for (auto proof : {OpenResumeProof::kUnverified, OpenResumeProof::kTailOnly,
                     OpenResumeProof::kExplicitDestination}) {
    auto changed = ready;
    changed.verification.open_resume = proof;
    CHECK(!changed.VisitCalls([](const auto&) {}).jump_prefix);
  }
  auto invalid_jump = ready;
  invalid_jump.verification.open_paths.reachable = invalid_jump.verification.open_paths.matched = 2;
  CHECK(!invalid_jump.VisitCalls([](const auto&) {}).jump_prefix);
  invalid_jump = ready;
  invalid_jump.verification.unique_open_entry = false;
  CHECK(!invalid_jump.VisitCalls([](const auto&) {}).jump_prefix);
  const auto before_service_jump = prefix({service, jump7}, false, Scope::kJumpPrefix);
  CHECK(before_service_jump.verification.open_paths.supervisor_sites == 1);
  const auto inspect = [&](std::initializer_list<unsigned> code) {
    return prefix(code, false, Scope::kJumpPrefix, abi::Aapcs64::scalar);
  };
  // An unresolved jump ends the prefix. Its source register is not a
  // call, but ordinary memory reads can still have proven entry bases.
  constexpr unsigned load_pointer = 0xf9400447;  // LDR X7,[X2,#8]
  constexpr unsigned pair_load = 0xa9402047;  // LDP X7,X8,[X2]
  const auto check_pair = [&](const RecoveryEvidence& evidence, bool first, bool second) {
    CHECK(evidence.prepared_entry && evidence.summary.calls.empty());
    CHECK(evidence.reading_addresses.records.size() == 1);
    const auto& record = evidence.reading_addresses.records.front();
    CHECK(record.reg == 2 && record.members.size() == 2);
    CHECK(record.members[0].uses.address == first && record.members[1].uses.address == second);
    // A single pair operation has two ordered fault positions.
    const auto access = evidence.reading.find("s.load_pair_le<");
    CHECK(access != std::string::npos && access == evidence.reading.rfind("s.load_pair_le<"));
    CHECK(evidence.verification.open_paths.ordered_fault_steps == 2);
  };
  check_pair(inspect({pair_load, jump7}), true, false);
  check_pair(inspect({pair_load, 0xaa0803e7, jump7}), false, true);
  check_pair(inspect({pair_load, 0xb4000040, jump7, jump8}), true, true);
  check_pair(inspect({pair_load, 0xaa0103e7, jump7}), false, false);
  check_pair(inspect({0x29402047, jump8}), false, false);  // LDP W7,W8,[X2]
  for (const auto& target : {inspect({load_pointer, jump7}),
                             inspect({load_pointer, 0xaa0703e8, jump8})}) {
    CHECK(target.prepared_entry && target.summary.calls.empty());
    CHECK(target.reading_addresses.accesses.size() == 1);
    const auto& field = target.reading_addresses.accesses.front();
    CHECK(field.reg == 2 && field.sites == 1 && field.member.uses.address);
    CHECK(target.reading.find("GuestAddressField entry2_field_8{s.x2 + 8ull}") != std::string::npos);
    CHECK(target.reading.find("entry2_field_8.load_le(s)") != std::string::npos);
    CHECK(target.verification.open_paths.ordered_fault_steps == 1);
  }
  for (const auto& other : {inspect({load_pointer, jump8}),
                            inspect({0xb9400447, jump7}),  // W7, no full-width identity
                            inspect({load_pointer, 0xb4000040, 0xaa0103e7, jump7}),
                            inspect({load_pointer, 0xaa0103e7, jump7})})
    CHECK(other.reading.find("entry2_field_8") == std::string::npos);
  // X7 also supplies an address when the transfer uses an unrelated register.
  const auto dereference = inspect({load_pointer, 0xb94000e3, jump8});  // LDR W3,[X7]
  CHECK(dereference.reading.find("GuestAddressField entry2_field_8{") != std::string::npos);
  CHECK(dereference.reading.find("entry2_field_8.load_le(s)") != std::string::npos);
  CHECK(dereference.verification.open_paths.ordered_fault_steps == 2);
  constexpr unsigned indexed = 0xf8617807;  // LDR X7,[X0,X1,LSL #3]
  const auto array = inspect({indexed, jump7});
  CHECK(array.prepared_entry && array.reading_jumps.size() == 1);
  CHECK(array.reading_addresses.strides[3] == 1 && array.reading_addresses.bases.indexed == 1);
  CHECK(array.reading.find("entry0_elements64[") != std::string::npos);
  CHECK(array.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(array.summary.calls.empty() && array.verification.open_paths.ordered_fault_steps == 1);
  invalid_jump = array;
  invalid_jump.verification.open_paths.ordered_fault_steps = 0;
  CHECK(!invalid_jump.VisitCalls([](const auto&) {}).jump_prefix);
  const auto fields = inspect({0xf9400043, 0xf9400447, jump7});
  CHECK(fields.reading_addresses.records.size() == 1 && fields.reading_addresses.records[0].reg == 2);
  CHECK(fields.reading_addresses.records[0].members.size() == 2);
  CHECK(fields.reading.find("EntryRecord2") != std::string::npos);
  // A shifted halfword overlaps the first word. Withdraw the layout,
  // keeping the entry provenance and all three memory events.
  const auto overlap = inspect({0xf9400043, 0xf9400447, 0x91000849, 0x79000123, jump7});
  CHECK(overlap.prepared_entry && !overlap.reading.empty());
  CHECK(overlap.reading_addresses.records.empty() && overlap.reading_addresses.accesses.empty());
  CHECK(overlap.reading_addresses.bases.reads == 4 && overlap.reading_addresses.bases.writes == 4);
  CHECK(overlap.reading.find("EntryRecord2") == std::string::npos);
  CHECK(overlap.verification.open_paths.ordered_fault_steps == 3);
  const auto repeated_field = inspect({0xf9400043, 0xf9400047, jump7});
  CHECK(repeated_field.prepared_entry && repeated_field.reading_addresses.accesses.size() == 1);
  CHECK(repeated_field.reading_addresses.accesses.front().sites == 2);
  CHECK(repeated_field.reading.find("entry2_field_0.load_le(s)") != std::string::npos);
  // Only one path replaces the base before the indexed load.
  const auto joined = inspect({0xb4000043, 0xaa0203e0, indexed, jump7});
  CHECK(!joined.reading_addresses.bases.Registers() && !joined.reading_addresses.strides[3]);
  CHECK(joined.reading.find("entry0_elements64") == std::string::npos);
  CHECK(inspect({0xb4000040, jump7, jump8}).reading.empty());
  CHECK(!prefix({indexed, jump7}, false, Scope::kJumpPrefix).reading_addresses.bases.Registers());
  const auto truncated = inspect({0x2a0203e0, indexed, jump7});  // MOV W0,W2
  CHECK(!truncated.reading_addresses.bases.Registers() && !truncated.reading_addresses.strides[3]);
  for (unsigned count : {200u, 201u, 400u, 800u}) {
    // Each distinct load can fault. All fields belong to the original X3
    // even though the loaded register is replaced at every step.
    std::vector<std::uint8_t> bytes;
    auto append = [&](unsigned instruction) {
      for (unsigned byte = 0; byte < 4; ++byte)
        bytes.push_back(static_cast<std::uint8_t>(instruction >> (byte * 8)));
    };
    for (unsigned i = 0; i < count; ++i) append(0xf9400067 | (i << 10));
    append(jump7);
    Function fn{VirtualAddress{0x4000}, Evidence::kDefinedFunction, {}, bytes, {}};
    const native::CallIndex index(std::span(&fn, 1), native::AddressModel::kRebased, target,
                                  native::detail::Solve<abi::Aapcs64>, abi::Aapcs64::scalar);
    RecoveryEvidence facts;
    CHECK(std::holds_alternative<Failure>(index.Recover(0, nullptr, 0, {}, &facts)));
    CHECK(facts.prepared_entry && facts.reading_addresses.records.size() == 1);
    const auto& record = facts.reading_addresses.records.front();
    CHECK(record.reg == 3 && record.members.size() == count);
    for (unsigned i = 0; i < count; ++i) CHECK(record.members[i].displacement == i * 8);
    CHECK(facts.reading_jumps.size() == 1 && facts.reading_jumps.front().offset == count * 4);
    CHECK(facts.VisitCalls([](const auto&) {}).jump_prefix);
    CHECK(facts.verification.open_paths.ordered_fault_steps == count);
  }
  const auto computed = prefix({0x91000408, 0x91000829, 0x8b090102, jump7}, false, Scope::kJumpPrefix);
  CHECK(computed.prepared_entry && computed.prepared_entry->stops.size() == 1);
  CHECK(computed.reading_jumps.size() == 1 && computed.reading_jumps.front().target_register == 7);
  CHECK(computed.reading.find("s.incomplete_before(12)") != std::string::npos);
  CHECK(computed.reading.find("s.x8 + s.x9") == std::string::npos);
  CHECK(computed.summary.calls.empty() && computed.verification.open_paths.matched == 4);
  const auto split = prefix({0xb4000040, jump7, 0xaa0103f3, jump8}, false, Scope::kJumpPrefix);
  CHECK(split.summary.open_control && split.summary.calls.empty());
  CHECK(split.reading_jumps.size() == 2);
  CHECK(split.reading_jumps[0].offset == 4 && split.reading_jumps[0].target_register == 7);
  CHECK(split.reading_jumps[1].offset == 12 && split.reading_jumps[1].target_register == 8);
  CHECK(split.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(split.reading.find("s.incomplete_before(12)") != std::string::npos);
  const auto mixed = prefix({0xb4000040, jump7, word}, false, Scope::kJumpPrefix);
  CHECK(mixed.reading_jumps.size() == 1 && mixed.summary.incomplete_continuation);
  CHECK(mixed.summary.calls.size() == 1 && !mixed.summary.calls.front().tail);
  CHECK(mixed.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(mixed.reading.find("s.incomplete_before(12)") != std::string::npos);
  CHECK(mixed.resume_stop.begin < mixed.resume_stop.end && mixed.resume_stop.end <= mixed.reading.size());
  CHECK(mixed.reading.substr(mixed.resume_stop.begin, mixed.resume_stop.end - mixed.resume_stop.begin)
            .find("s.incomplete_before(12)") != std::string::npos);
  CHECK(!split.resume_stop.end && !end_loop.resume_stop.end);
  CHECK(prefix({jump7}).reading.empty());  // A stop alone is not a body.
  // The ordinary path is independently readable. No proof can escape
  // through a local response or a guessed landing pad.
  CHECK(!mixed.summary.reading_omits_handlers);
  const auto protected_mixed = prefix({0xb4000040, jump7, word}, true, Scope::kJumpPrefix);
  CHECK(protected_mixed.summary.reading_omits_handlers && protected_mixed.summary.open_control);
  CHECK(protected_mixed.reading == mixed.reading && !protected_mixed.reading.empty());
  CHECK(protected_mixed.verification.open_control_verified &&
        protected_mixed.verification.open_requests_verified &&
        !protected_mixed.verification.open_completions_verified);
  const auto protected_jump = prefix({0xd63f0060, jump7}, true, Scope::kJumpPrefix);
  const auto split_jump = prefix({0xd63f0060, 0xb4000040, jump7, jump8}, false, Scope::kJumpPrefix);
  CHECK(split_jump.verification.open_paths.register_exits == 2);
  CHECK(split_jump.verification.open_paths.requests == 1);
  // Preserve counts and sorted order while corrupting only the call slot.
  for (const auto offset : {8u, 2u, 16u, 12u}) {
    auto changed = split_jump;
    changed.summary.calls.front().offset = offset;
    unsigned visits = 0;
    const auto rejected = changed.VisitCalls([&](const auto&) { ++visits; });
    CHECK(visits == 1 && !rejected.jump_prefix && !rejected.modular);
  }
  auto duplicate = split_jump;
  duplicate.reading_jumps.back() = duplicate.reading_jumps.front();
  CHECK(!duplicate.VisitCalls([](const auto&) {}).jump_prefix);
  CHECK(protected_jump.summary.reading_omits_handlers && protected_jump.summary.open_control);
  CHECK(protected_jump.reading_jumps.size() == 1 && protected_jump.summary.calls.size() == 1);
  CHECK(protected_jump.reading.find("normal_return_of(") <
        protected_jump.reading.find("s.incomplete_before(4)"));
  CHECK(protected_jump.reading.find("s.incomplete_before(4)") != std::string::npos);
  CHECK(prefix({jump7}, true).reading.empty());
  CHECK(prefix({0x10000048, jump8, jump7}, true).reading.empty());
  // ADR X8, +8 opens a speculative successor. Neither a failed decode nor
  // an unknown target there can validate the already expanded graph.
  for (const auto last : {jump7, 0xffffffffu}) {
    const auto grown = prefix({0x10000048, jump8, last});
    CHECK(grown.reading.empty() && grown.reading_jumps.empty());
  }
  const auto unused = Code({kRet, word});
  Function dead{VirtualAddress{0x1000}, Evidence::kDefinedFunction, {}, unused, {}};
  CHECK(std::holds_alternative<Source>(recover(std::span(&dead, 1))));

  // Keep an out-of-domain displacement without wrapping the linked address.
  for (bool negative : {false, true}) {
    const auto jump = Code({0x91000400, negative ? 0x17fffffcu : 0x14000004u});
    for (bool wraps : {false, true}) {
      const std::uint64_t base = wraps ? (negative ? 0 : UINT64_MAX - 15) : 0x2000;
      Function entry{VirtualAddress{base}, Evidence::kDefinedFunction, {}, jump, {}};
      const native::CallIndex index(std::span(&entry, 1), native::AddressModel::kFixed, target,
                                    native::detail::Solve<abi::Aapcs64>);
      const auto region = index.RecoverEntry(0);
      CHECK(region && region->stops.size() == 1);
      const auto& stop = region->stops.front();
      CHECK(stop.kind == EntryStop::Kind::kJump && stop.offset == 4);
      const auto& dest = std::get<RelativeDestination>(stop.destination);
      CHECK(dest.displacement == (negative ? -16 : 16));
      CHECK(dest.address.has_value() == !wraps);
      if (!wraps) CHECK(dest.address->value == (negative ? 0x1ff4 : 0x2014));
    }
  }

  const auto code = Code({kNop, word, word, kRet});
  const DirectCallFixup first{4, {1, 64}}, second{8, {1, 128}};
  const DirectCallFixup conflict{4, {1, 256}};
  const auto decode = [&](DirectCallFixup a, DirectCallFixup b) {
    native::Flow flow;
    const DirectCallFixup fixups[]{a, b};
    return native::DecodeFlow(code, target.decode, flow, native::FunctionBase{0}, fixups);
  };
  CHECK(!decode(first, second));
  for (auto a : {first, conflict, second}) {
    const auto invalid = decode(a, first);
    Rejected(word, invalid ? &*invalid : nullptr, Stage::kControl, "invalid_call_fixup");
  }
  Record(word, "invalid_call_fixup");
}
}  // namespace

int main() {
  RegisterPreservation();
  ZeroOperandPreservation();
  DuplicateSaveJoin();
  InterleavedSaveJoin();
  ExclusiveSaveJoin();
  VectorSaveJoin();
  RelativeOperands();
  LocalBranches();
  MaskedCallTargets();
  PhysicalLocations();
  EntryLoadIdentity();
  LoadAcrossResponses();
  InteriorTargetWindows();
  ProfileTargetWindows();
  SparsePhysicalCalls();
  DirectCalls();
}
