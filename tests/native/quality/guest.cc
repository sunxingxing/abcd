// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <fstream>

#include "cli_fixture.h"
#include "relocation.h"

namespace quality {
namespace {

// Keep the incoming SP independent of all registers checked after the call.
void EmitStart(std::ostream& out) {
  out << R"(
.data
.balign 8
.Linitial_sp:
  .quad 0
.text
.global _start
_start:
  mov x9,sp
  adrp x10,.Linitial_sp
  str x9,[x10,:lo12:.Linitial_sp]
)";
  for (unsigned reg = 19; reg <= 29; ++reg)
    out << "  mov x" << reg << ",#-" << reg << '\n';
  // AAPCS64 preserves only the low 64 bits of V8 through V15.
  for (unsigned reg = 8; reg <= 15; ++reg)
    out << "  mov x9,#-" << reg << "\n  fmov d" << reg << ",x9\n";
}

void EmitTrial(std::ostream& out, const auto& trial, std::size_t index) {
  relocation::Validate(trial);
  // Five argument slots and the result precede a private aligned buffer.
  // The result and buffer are contiguous, ready for a single write.
  const string row = ".Ltrial" + std::to_string(index);
  out << ".data\n.balign 16\n" << row << ":\n  .quad " << trial.arguments[0] << ','
      << trial.arguments[1] << ',' << trial.arguments[2] << ',' << trial.trailing[0]
      << ',' << trial.trailing[1] << ",0\n  .byte ";
  for (std::size_t i = 0; i < trial.memory.size(); ++i)
    out << (i ? "," : "") << static_cast<unsigned>(trial.memory[i]);
  out << "\n.text\n  adrp x9," << row << "\n  add x9,x9,:lo12:" << row << '\n';
  for (const auto& [slot, target] : trial.relocations)
    out << "  add x10,x9,#" << 48 + target << "\n  str x10,[x9,#" << 48 + slot << "]\n";
  out << (trial.pointer ? "  add x0,x9,#48\n" : "  ldr x0,[x9]\n")
      << "  ldp x1,x2,[x9,#8]\n  ldp x3,x4,[x9,#24]\n";
  for (unsigned i = 0; i < trial.buffer_offsets.size(); ++i)
    if (auto offset = trial.buffer_offsets[i])
      out << "  add x" << i + 1 << ",x0,#" << *offset << '\n';
  out << "  bl \"" << trial.symbol << "\"\n"
      << "  adrp x1," << row << "\n  add x1,x1,:lo12:" << row << '\n';
  // Recompute each expected address from the row label, never from the
  // callee's return registers. Validate the entire set before restoring it.
  auto writable = [&](unsigned slot) {
    return std::ranges::find(trial.pointer_writes, slot) != trial.pointer_writes.end();
  };
  for (const auto& [slot, target] : trial.relocations) {
    if (writable(slot)) continue;
    out << "  add x10,x1,#" << 48 + target << "\n  ldr x11,[x1,#" << 48 + slot
        << "]\n  cmp x11,x10\n  b.ne .Lfailed\n";
  }
  auto normalize = [&](const char* reg) {
    out << "  cbz " << reg << ",1f\n  add x10,x1,#48\n  sub " << reg << ',' << reg
        << ",x10\n  cmp " << reg << ",#" << trial.memory.size()
        << "\n  b.hs .Lfailed\n  add " << reg << ',' << reg << ",#1\n1:\n";
  };
  if (trial.pointer_result) normalize("x0");
  for (auto slot : trial.pointer_writes) {
    out << "  ldr x11,[x1,#" << 48 + slot << "]\n";
    normalize("x11");
    out << "  str x11,[x1,#" << 48 + slot << "]\n";
  }
  for (const auto& item : trial.relocations) {
    if (writable(item.slot)) continue;
    // Use the original bytes as immediates, outside guest-writable memory.
    for (unsigned i = 0; i < relocation::pointer_bytes; i += 2) {
      const auto half = trial.memory[item.slot + i] | (trial.memory[item.slot + i + 1] << 8);
      out << (i ? "  movk" : "  movz") << " x10,#" << half << ",lsl #" << i * 8 << '\n';
    }
    out << "  str x10,[x1,#" << 48 + item.slot << "]\n";
  }
  out << "  bl .Lrecord\n";
}

void EmitRecord(std::ostream& out, std::size_t bytes) {
  out << R"(
  mov x0,#0
  b .Lexit
.Lrecord:
  adrp x10,.Linitial_sp
  ldr x9,[x10,:lo12:.Linitial_sp]
  cmp sp,x9
  b.ne .Lfailed
)";
  for (unsigned reg = 19; reg <= 29; ++reg)
    out << "  cmn x" << reg << ",#" << reg << "\n  b.ne .Lfailed\n";
  for (unsigned reg = 8; reg <= 15; ++reg)
    out << "  fmov x9,d" << reg << "\n  cmn x9,#" << reg << "\n  b.ne .Lfailed\n";
  out << "  str x0,[x1,#40]!\n  mov x2,#" << bytes << R"(
  mov x0,#1
  mov x8,#64
  svc #0
  cmp x0,x2
  b.ne .Lfailed
  ret
.Lfailed:
  mov x0,#1
.Lexit:
  mov x8,#93
  svc #0
)";
}

}  // namespace

template<class T>
string RunGuest(std::span<const T> trials, const std::filesystem::path& object) {
  for (const auto* path : {"guest.S", "guest.o", "guest", "guest.records"}) {
    if (std::filesystem::exists(path))
      cli_fixture::Require(!std::filesystem::equivalent(path, object),
                           string("guest output aliases input object: ") + path);
  }
  std::ofstream out("guest.S");
  EmitStart(out);
  for (std::size_t i = 0; i < trials.size(); ++i) EmitTrial(out, trials[i], i);
  EmitRecord(out, T::record_bytes);
  out.close();
  cli_fixture::Require(out.good(), "could not write guest.S");

  cli_fixture::RunTo({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                      "-c", "guest.S", "-o", "guest.o"});
  // Keep the tested text at the same addresses as in the standalone image.
  cli_fixture::RunTo({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "_start",
                      "-o", "guest", object.string(), "guest.o"});
  cli_fixture::RunTo({"qemu-aarch64", "guest"}, "guest.records");
  auto records = cli_fixture::Read("guest.records");
  cli_fixture::Require(records.size() == trials.size() * T::record_bytes, "guest record size mismatch");
  return records;
}
string Guest(std::span<const Trial> trials, const std::filesystem::path& object) {
  return RunGuest(trials, object);
}
string Guest(std::span<const ContextTrial> trials, const std::filesystem::path& object) {
  return RunGuest(trials, object);
}
}  // namespace quality
