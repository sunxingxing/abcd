// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/stable_frame_children.h"
#include "abcd/source/method_context.h"
#include "analysis/ssa_fixture.h"

#include <unistd.h>
#include <algorithm>

namespace {
using namespace abcd;
using test::Check;
using Op = abc::Opcode;
using Bytes = std::vector<std::uint8_t>;
constexpr auto B(Op op) { return static_cast<std::uint8_t>(op); }
const Bytes kCreate{B(Op::kDEFINEFUNC_IMM8_ID16_IMM8), 0, 0, 0, 0};
const Bytes kRead{B(Op::kLDLEXVAR_IMM4_IMM4), 0};
const Bytes kObject{B(Op::kCREATEOBJECTWITHBUFFER_IMM8_ID16), 0, 1, 0};
const Bytes kClass{B(Op::kDEFINECLASSWITHBUFFER_IMM8_ID16_ID16_IMM16_V8), 0, 0, 0, 0, 0, 0, 0, 0};
const Bytes kEval{B(Op::kTRYLDGLOBALBYNAME_IMM8_ID16), 0, 2, 0};

enum class Case { kOrdinary, kPrefix, kMethodLiteral, kOtherRecord, kSendable, kMissingPool, kBadCode, kChanged };

// Synthetic regional slots and real, file-backed child Code. Parent
// initialization path and immutable receiver proofs belong to the caller.
auto Verify(Bytes child, const Bytes& extra = {}, Case test_case = Case::kOrdinary) {
  Bytes parent;
  const auto append = [&](const Bytes& b) { parent.insert(parent.end(), b.begin(), b.end()); };
  if (test_case == Case::kPrefix) append(extra);
  append({B(Op::kJMP_IMM8), 2, B(Op::kNEWLEXENV_IMM8), 1, B(Op::kLDA_V8), 3,
          B(Op::kSTLEXVAR_IMM4_IMM4), 0});
  if (test_case != Case::kPrefix) append(extra);
  append(kCreate);
  append({B(Op::kRETURNUNDEFINED)});
  child.push_back(B(Op::kRETURNUNDEFINED));
  constexpr unsigned pool = 64, caller = 256, target = 300, literal = 320, name = 350;
  Bytes bytes(400);
  const auto word = [&](unsigned at, unsigned value) {
    for (unsigned i = 0; i < 4; ++i) bytes.at(at + i) = static_cast<std::uint8_t>(value >> (8 * i));
  };
  word(pool, target);
  word(pool + 4, literal);
  word(pool + 8, name);
  bytes[name] = 9;
  std::copy_n("eval", 4, bytes.begin() + name + 1);
  const bool hidden = test_case == Case::kMethodLiteral;
  word(literal, hidden ? 6 : 4);
  bytes[literal + 4] = static_cast<std::uint8_t>(abc::LiteralTag::kString);
  word(literal + 5, name);
  bytes[literal + 9] = static_cast<std::uint8_t>(hidden ? abc::LiteralTag::kMethod : abc::LiteralTag::kInteger);
  word(literal + 10, hidden ? target : 42);
  if (hidden) bytes[literal + 14] = static_cast<std::uint8_t>(abc::LiteralTag::kMethodAffiliate);
  const auto code = [&](const Bytes& body) {
    Check(body.size() < 128);
    const auto pc = static_cast<unsigned>(bytes.size());
    const auto n = static_cast<std::uint8_t>(body.size());
    bytes.insert(bytes.end(), {1, 3, n, 0});
    bytes.insert(bytes.end(), body.begin(), body.end());
    return abc::CodeInfo{{pc}, {pc + 4}, 1, 3, n, 0};
  };
  abc::MetadataIndex index;
  index.regions.push_back({caller, literal, {}, {test_case == Case::kMissingPool ? 0U : 3U, pool}, {}, {}});
  index.methods.resize(2);
  index.methods[0].offset = {caller};
  index.methods[0].owner_offset = {128};
  index.methods[0].code = code(parent);
  index.methods[1].offset = {target};
  index.methods[1].owner_offset = {test_case == Case::kOtherRecord ? 129U : 128U};
  index.methods[1].code = code(child);
  if (test_case == Case::kSendable) index.methods[1].access_flags = 8U << 8;
  if (test_case == Case::kBadCode) ++index.methods[1].code->registers;
  abc::Header header;
  header.kind = abc::AbcKind::kDynamic;
  header.layout = abc::DynamicLayout{};
  header.profile = abc::ProfileId::kDynamic1206;
  header.file_size = bytes.size();
  if (test_case == Case::kChanged) ++header.file_size;
  char path[] = "/tmp/abcd-frame-child-XXXXXX";
  const int fd = mkstemp(path);
  Check(fd >= 0 && write(fd, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()));
  Check(close(fd) == 0);
  auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const source::MethodConstants context(*file, header, index, {caller});
  const auto result = source::VerifyStableFrameChildren(context, lookup, test::Body(parent));
  Check(unlink(path) == 0);
  return result;
}
}  // namespace

int main() {
  Check(std::get<bool>(Verify({})));
  Check(std::get<bool>(Verify(kRead, kCreate)));
  Check(std::get<bool>(Verify(kRead, kObject)));
  Check(std::get<bool>(Verify(kObject)));
  Check(!std::get<bool>(Verify(kRead, kObject, Case::kMethodLiteral)));
  Check(!std::get<bool>(Verify(kObject, {}, Case::kMethodLiteral)));
  for (const auto& forbidden : {kClass, kEval, Bytes{B(Op::kDEBUGGER)},
      Bytes{B(Op::kNEWLEXENV_IMM8), 1}, Bytes{B(Op::kSTLEXVAR_IMM4_IMM4), 0},
      Bytes{B(Op::kLDLEXVAR_IMM4_IMM4), 1}, Bytes{B(Op::kLDLEXVAR_IMM4_IMM4), 16}}) {
    Check(!std::get<bool>(Verify(forbidden)));
    Check(!std::get<bool>(Verify(kRead, forbidden)));
  }
  Check(!std::get<bool>(Verify(kCreate)));
  Check(!std::get<bool>(Verify(kRead, kCreate, Case::kPrefix)));
  Check(!std::get<bool>(Verify(kRead, kRead, Case::kPrefix)));
  Check(!std::get<bool>(Verify(kRead, {}, Case::kOtherRecord)));
  Check(!std::get<bool>(Verify(kRead, {}, Case::kSendable)));
  Check(std::get<abc::MetadataError>(Verify(kRead, {}, Case::kMissingPool)) == abc::MetadataError::kIndexRange);
  Check(std::get<abc::MetadataError>(Verify(kRead, {}, Case::kChanged)) == abc::MetadataError::kFileChanged);
  Check(std::get<abc::BodyFailure>(Verify(kRead, {}, Case::kBadCode)).kind == abc::BodyError::kMetadataMismatch);
}
