// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/generator_completion.h"
#include "abcd/corpus/abc_file.h"
#include "abcd/source/source_contract.h"
#include "analysis/generator_delegate_fixture.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>

namespace {
using namespace abcd;
using abc::Opcode;
using test::Check;
using Bytes = std::vector<std::uint8_t>;
constexpr std::uint8_t Op(Opcode instruction) { return static_cast<std::uint8_t>(instruction); }
constexpr auto kThrow = static_cast<std::uint16_t>(Opcode::kTHROW_PREF_NONE);
constexpr auto kLocals = test::kDelegateLocals;
constexpr std::uint8_t kArgument = kLocals + 3;
constexpr std::uint8_t kPending = 16, kSaved = 17;
constexpr std::uint32_t kPool = 64, kMethod = 256, kSize = 320;

struct TemporaryPool {
  std::filesystem::path directory = std::filesystem::temp_directory_path() /
      ("abcd-generator-replay-" + std::to_string(std::random_device{}()));
  TemporaryPool() { Check(std::filesystem::create_directory(directory)); }
  ~TemporaryPool() {
    std::error_code ignored;
    std::filesystem::remove_all(directory, ignored);
  }
};

std::unique_ptr<corpus::AbcFile> IteratorNames(const TemporaryPool& pool) {
  Bytes bytes(kSize);
  std::uint32_t offset = 160, slot = 3;
  for (const std::string_view name : {"next", "throw", "return", "done", "value"}) {
    for (unsigned byte = 0; byte < sizeof(offset); ++byte)
      bytes[kPool + slot * sizeof(offset) + byte] = static_cast<std::uint8_t>(offset >> (byte * 8));
    ++slot;
    bytes[offset++] = static_cast<std::uint8_t>(name.size() * 2 + 1);
    for (const auto c : name) bytes[offset++] = c;
    bytes[offset++] = 0;
  }
  const auto path = pool.directory / "names.abc";
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  out.close();
  Check(out.good());
  auto opened = corpus::AbcFile::Open(path);
  return std::get<std::unique_ptr<corpus::AbcFile>>(std::move(opened));
}

struct Method {
  Bytes code{Op(Opcode::kCREATEGENERATOROBJ_V8), kLocals,
      Op(Opcode::kSTA_V8), 0, Op(Opcode::kLDUNDEFINED),
      Op(Opcode::kSUSPENDGENERATOR_V8), 0, Op(Opcode::kLDA_V8), 0,
      Op(Opcode::kRESUMEGENERATOR), Op(Opcode::kSTA_V8), 2, Op(Opcode::kLDA_V8), 0,
      Op(Opcode::kGETRESUMEMODE), Op(Opcode::kSTA_V8), 1,
      Op(Opcode::kLDAI_IMM32), static_cast<std::uint8_t>(analysis::CoroutineResumeMode::kReturn), 0, 0, 0,
      Op(Opcode::kEQ_IMM8_V8), 0, 1, Op(Opcode::kJEQZ_IMM8), 5, Op(Opcode::kLDA_V8), 2, Op(Opcode::kRETURN),
      Op(Opcode::kLDAI_IMM32), static_cast<std::uint8_t>(analysis::CoroutineResumeMode::kThrow), 0, 0, 0,
      Op(Opcode::kEQ_IMM8_V8), 0, 1, Op(Opcode::kJEQZ_IMM8), 6, Op(Opcode::kLDA_V8), 2,
      static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8), Op(Opcode::kLDA_V8), 2};
  std::vector<abc::TryRegion> tries;
  std::vector<abc::CatchHandler> handlers;
  std::uint32_t Pc() const { return static_cast<std::uint32_t>(code.size()); }
  void Catch(std::uint32_t begin, std::uint32_t end, std::uint32_t handler, std::uint32_t limit) {
    tries.push_back({{begin}, end - begin, static_cast<std::uint32_t>(handlers.size()), 1});
    handlers.push_back({{}, {handler}, limit - handler});
  }
  void Nested(bool wide) {
    code.insert(code.end(), {Op(Opcode::kSTA_V8), kPending});
    const auto child = test::AppendGeneratorDelegate(code, wide);
    Catch(child.close_begin, child.close_end, child.close_catch, child.close_catch_end);
    code.insert(code.end(), {Op(Opcode::kLDA_V8), kPending});
  }
  // Expand both RETURN ports with the same cleanup. Rebase all original
  // edges after insertion, including the back edge of the delegate loop.
  abc::CodeOffset Delegate(bool wide, bool nested, std::uint8_t source) {
    Bytes plain;
    const auto fixture = test::AppendGeneratorDelegate(plain, wide);
    const auto body = test::Body(plain);
    std::vector<std::uint32_t> relocated(plain.size() + 1);
    abc::CodeOffset copy{};
    for (const auto& site : body.instructions) {
      const auto pc = site.offset.value;
      if (nested && site.decoded.opcode == Opcode::kRETURN) Nested(wide);
      if (!nested && pc == fixture.next_copy) {
        copy = {Pc()};
        code.insert(code.end(), {Op(Opcode::kMOV_V8_V8), kSaved, source});
      }
      relocated[pc] = Pc();
      code.insert(code.end(), plain.begin() + pc, plain.begin() + pc + site.decoded.size);
    }
    relocated.back() = Pc();
    for (const auto& site : body.instructions) if (site.branch_target) {
      const auto from = relocated[site.offset.value];
      const auto delta = relocated[site.branch_target->value] - from;
      for (unsigned byte = 1; byte < site.decoded.size; ++byte)
        code[from + byte] = static_cast<std::uint8_t>(delta >> ((byte - 1) * 8));
    }
    Catch(relocated[fixture.close_begin], relocated[fixture.close_end],
          relocated[fixture.close_catch], relocated[fixture.close_catch_end]);
    return copy;
  }
  abc::MethodBody Finish() {
    code.push_back(Op(Opcode::kRETURN));
    const auto handler = Pc();
    code.insert(code.end(), {static_cast<std::uint8_t>(kThrow), static_cast<std::uint8_t>(kThrow >> 8)});
    Catch(0, handler, handler, Pc());
    auto body = test::Body(code);
    body.tries = tries;
    body.handlers = handlers;
    return body;
  }
};

enum class Carry { kNone, kArgument, kPrivateIterator };

void Run(const source::GeneratorNames& names, Carry kind, bool nested, bool wide) {
  Method method;
  const bool carry = kind != Carry::kNone;
  abc::CodeOffset copy{};
  if (carry) {
    // The iterator spill in AppendGeneratorDelegate is private. A demanded
    // copy of it must not be admitted just because an argument copy is safe.
    constexpr std::uint8_t kIterator = 5;
    copy = method.Delegate(wide, false, kind == Carry::kArgument ? kArgument : kIterator);
    method.code.insert(method.code.end(), {Op(Opcode::kLDA_V8), kSaved});
  }
  if (nested) method.Delegate(wide, true, 0);
  auto body = method.Finish();
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(kLocals, 4, abc::DecodeCallFlags({})));
  const auto result = source::NormalizeGenerator(body, frame, names.header.profile,
      source::kSourceResourceFailures, &names);
  if (kind == Carry::kPrivateIterator) {
    const auto* rejection = std::get_if<source::GeneratorCompletionFailure>(&result);
    Check(rejection && rejection->cause == source::GeneratorCompletionCheck::kErasedDefinition);
    return;
  }
  if (const auto* failure = std::get_if<source::GeneratorCompletionFailure>(&result))
    std::cerr << "carry=" << carry << " nested=" << nested << " cause=" << unsigned(failure->cause)
              << " pc=" << failure->pc.value_or(abc::CodeOffset{}).value << '\n';
  const auto* generator = std::get_if<source::GeneratorBody>(&result);
  Check(generator);
  Check(generator->yields.size() == unsigned(carry) + 2 * unsigned(nested));
  if (carry) Check(std::ranges::count(generator->source_pcs, copy) == 1);
  if (nested) {
    const auto& outer = generator->yields[unsigned(carry)].origin;
    const auto& child = generator->yields.back().origin;
    Check(outer.return_route && outer.return_route->cleanup < child.create &&
          child.create < outer.return_route->payload);
    Check(std::ranges::count(generator->source_pcs, child.create) == 1);
  }
}
}  // namespace

int main() {
  const TemporaryPool pool;
  const auto file = IteratorNames(pool);
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.layout = abc::DynamicLayout{};
  header.profile = abc::ProfileId::kDynamic1206;
  header.version = {12, 0, 6, 0};
  header.file_size = kSize;
  abc::MetadataIndex index;
  index.regions.push_back({kMethod, kSize, {}, {8, kPool}, {}, {}});
  const source::GeneratorNames names{*file, header, index, {kMethod}};
  for (bool wide : {false, true}) {
    Run(names, Carry::kArgument, false, wide);
    Run(names, Carry::kNone, true, wide);
    Run(names, Carry::kArgument, true, wide);
    Run(names, Carry::kPrivateIterator, true, wide);
  }
}
