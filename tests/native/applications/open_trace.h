// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

#include "../quality/contract.h"
#include "cli_fixture.h"

namespace open_trace {
using cli_fixture::Require;
using cli_fixture::RunChecked;
using quality::Json;
using std::string;
using Address = std::uint64_t;
struct Entry {
  string name;
  Address bytes;
};
using Entries = std::map<Address, Entry>;
constexpr Address text = 0x400000;

// Only for our own statically linked, single-.text test applications.
// Obtain the instruction extent independently of the recovery manifest.
inline Entries Symbols(const string& image) {
  std::istringstream symbols(RunChecked({"aarch64-linux-gnu-nm", "-S", "--defined-only", image}));
  Entries entries;
  string line;
  while (std::getline(symbols, line)) {
    std::istringstream row(line);
    Address address, bytes;
    string kind, name;
    if (row >> std::hex >> address >> bytes >> kind >> name && kind == "T" && bytes)
      Require(entries.emplace(address, Entry{name, bytes}).second, "ambiguous fixture entry");
  }
  return entries;
}

inline unsigned Instruction(const string& image, Address pc) {
  Require(pc >= text && !(pc & 3) && pc - text + 4 <= image.size(), "bad instruction address");
  unsigned word = 0;
  for (unsigned i = 0; i < 4; ++i)
    word |= unsigned(static_cast<unsigned char>(image[pc - text + i])) << (8 * i);
  return word;
}

// Independent oracle for the linked, code-only function extents of these
// fixtures. No inline data, jump tables, authenticated branches or veneers.
// Reject unexpected BR instead of guessing whether it is an indirect tail.
inline void CheckTransfers(const Entries& symbols, const string& image, const string& name,
                           const Json& row) {
  const auto entry = row.at("va").get<Address>();
  const auto& function = symbols.at(entry);
  Require(function.name == name && row.at("size") == function.bytes && !(function.bytes & 3),
          name + ": unexpected symbol extent");
  const auto& summary = row.at("call_summary").at("calls");
  const auto* reading = row.contains("reading") ? &row.at("reading").at("calls") : nullptr;
  std::size_t ordinal = 0;
  for (Address offset = 0; offset < function.bytes; offset += 4) {
    const auto pc = entry + offset;
    const auto word = Instruction(image, pc);
    const bool indirect = (word & 0xfffffc1fu) == 0xd63f0000u;  // BLR
    const bool tail = (word >> 26) == 5;  // B
    Require((word & 0xfffffc1fu) != 0xd61f0000u, name + ": unsupported BR in fixture");
    if (!indirect && !tail && (word >> 26) != 37) continue;  // BL
    const auto displacement = static_cast<std::int64_t>((word & 0x03ffffffu) ^ 0x02000000u)
                            - 0x02000000;
    const auto target = pc + 4 * displacement;
    if (tail && target >= entry && target - entry < function.bytes) continue;
    const auto site = name + " at +" + std::to_string(offset);
    if (!indirect) Require(symbols.contains(target), site + ": not a fixture entry");
    auto check = [&](const Json& calls) {
      Require(ordinal < calls.size(), site + ": missing transfer");
      const auto& edge = calls.at(ordinal);
      Require(edge.at("byte_offset") == offset && edge.at("tail") == tail &&
              edge.at("target_source") == (indirect ? "indirect" : "direct") &&
              (indirect ? edge.at("target_register") == ((word >> 5) & 31)
                        : edge.at("target_va") == target), site + ": transfer differs from instruction");
    };
    check(summary);
    if (reading) check(*reading);
    ++ordinal;
  }
  Require(summary.size() == ordinal && (!reading || reading->size() == ordinal),
          name + ": extra transfer");
}

// Each probe retains one complete original body at its linked address.
// Every other entry transfers without linking to a distinct observation
// point. No call sites, conditional branches or return instructions change.
inline void Inputs(std::ostream& out, const string& name) {
  out << R"(
  mov x0,#0x10000
  add x0,x0,#8192
  add x1,x0,#256
  add x2,x0,#512
  add x3,x0,#768
  add sp,x0,#4096
  mov x4,#2
  mov x5,#11
  mov x6,#17
  mov x7,#23
)";
  if (name == "scan") {
    out << "  str x2,[x0]\n  add x4,x2,#24\n  str x4,[x2,#16]\n  adr x1,visitor\n";
  } else if (name == "post" || name == "relax") {
    if (name == "post") out << "  str x2,[x0,#248]\n  str w4,[x0,#260]\n  mov x1,#3\n";
    else out << "  stp x2,x1,[x0]\n  str x3,[x0,#16]\n  str w5,[x3]\n";
    out << "  mov x2,#7\n  adr x3,visitor\n";
  } else if (name == "shortest_paths") {
    // One queued city with one road and a terminal link.
    out << "  stp x2,x3,[x0]\n  str x2,[x1,#16]\n  mov w4,#1\n  str w4,[x1,#24]\n"
           "  mov w4,#-1\n  str w4,[x3,#12]\n  mov x2,#0\n  adr x3,visitor\n";
  } else if (name == "summarize") {
    out << "  str x2,[x0,#16]\n  str w4,[x0,#28]\n  stp w5,w6,[x2]\n  adr x2,visitor\n";
  } else if (name == "rise" || name == "sink" || name == "improve" || name == "take_nearest") {
    // Two children exercise both heap comparisons before the swap.
    if (name == "sink") out << "  mov w4,#3\n";
    out << "  stp x1,x2,[x0]\n  str x3,[x0,#16]\n  str w4,[x0,#24]\n"
           "  str w5,[x3]\n  mov x2,#3\n  mov x1,#" << (name == "rise") << '\n';
  } else if (name == "build_region" || name == "process") {
    if (name == "build_region")
      out << "  stp x2,x3,[x0]\n  str w5,[x0,#16]\n  str w7,[x0,#24]\n";
    out << "  mov x1,#1\n  mov x2,#2\n";
  } else if (name == "open_ledger" || name == "network_open" || name == "frontier_open") {
    out << "  mov x1,#4\n";
  } else if (name == "network_close" || name == "frontier_close") {
    // A separate page of the guest arena, outside both the observation
    // stack and visible data. The terminal release can complete normally.
    out << "  add x1,x0,#8192\n  stp x1,x2,[x0]\n  str w4,[x0,#16]\n"
           "  str w4,[x0,#24]\n  str w4,[x0,#28]\n";
  } else if (name == "populate") {
    // The second region must have space for roads after the tail handoff.
    out << "  stp x2,x3,[x0]\n  str w4,[x0,#16]\n  str w7,[x0,#24]\n";
  } else if (name == "plan_routes") {
    out << "  str w4,[x0,#16]\n";
  }
}

inline void Capture(std::ostream& out, const Entries& entries, Address subject) {
  // Private observation stack below the test's entire visible memory.
  // X0 and X1 have already been saved before materializing the destination.
  out << "capture:\n";
  for (unsigned i = 2; i < 30; i += 2)
    out << "  stp x" << i << ",x" << i + 1 << ",[sp,#" << i * 8 << "]\n";
  out << R"(
  add x1,sp,#8192
  stp x30,x1,[sp,#240]
  mrs x1,nzcv
  stp x1,x0,[sp,#256]
)";
  for (unsigned i = 0; i < 32; i += 2)
    out << "  stp q" << i << ",q" << i + 1 << ",[sp,#" << 272 + i * 16 << "]\n";
  out << R"(
  mov x0,#1
  mov x1,sp
  mov x2,#784
  mov x8,#64
  svc #0
  cmp x0,#784
  b.ne failed
  mov x0,#1
  mov x1,#0x10000
  add x1,x1,#8192
  mov x2,#4096
  mov x8,#64
  svc #0
  cmp x0,#4096
  b.ne failed
  adr x0,finished
  ldr x1,[sp,#264]
  cmp x1,x0
  b.eq exit_ok
  adr x2,subject
  cmp x1,x2
  b.eq start_body
  cmp x30,x0
  b.eq exit_ok
  // Ordinary external completion. Leave a visible write, destroy
  // volatile registers, flags and V0, then resume at the actual link.
  mov x0,#0x10000
  add x0,x0,#8192
  ldr x2,[x0,#3072]
  str x30,[x0,#3072]
)";
  for (const auto& [address, entry] : entries) {
    if (address == subject) continue;
    const auto& name = entry.name;
    if (name == "lookup" || name == "allocate_pages" || name == "take_nearest" || name == "populate")
      out << "  adr x8,target" << address << "\n  cmp x1,x8\n  b.eq reply_" << name << '\n';
  }
  out << R"(
  mov x0,#1
  b resume
reply_populate:
  // Success followed by failure exercises both normal and cleanup paths.
  ldr x2,[x0,#3080]
  str x30,[x0,#3080]
  cmp x2,#0
  cset x0,eq
  b resume
reply_take_nearest:
  str wzr,[x0,#280]
  mov x0,#0
  b resume
reply_allocate_pages:
  cbz x2,reply_lookup
  mov x0,#0
  b resume
reply_lookup:
  add x0,x0,#512
resume:
  // The next local memory prefix starts from the guest callback's writes.
  // Scratch space is private to capture. Restore the result before resume.
  str x0,[sp]
  mov x0,#1
  mov x1,#0x10000
  add x1,x1,#8192
  mov x2,#4096
  mov x8,#64
  svc #0
  cmp x0,#4096
  b.ne failed
  ldr x0,[sp]
  mov x1,#41
  mov x2,#42
  mov x8,#48
  mov x9,#0x90000000
  msr nzcv,x9
  movi v0.16b,#0x5a
  add sp,sp,#8192
  ret
start_body:
  ldr x0,[sp,#256]
  msr nzcv,x0
  ldp x0,x1,[sp]
  ldr x2,[sp,#16]
  ldr x8,[sp,#64]
  add sp,sp,#8192
  b subject
failed:
  mov x0,#1
  b stop
exit_ok:
  mov x0,#0
stop:
  mov x8,#93
  svc #0
)";
}

// QEMU prints high lanes first. With SVE enabled Q aliases the low 128
// bits of Z. Never borrow lanes from the next instruction's CPU dump.
inline auto VectorState(std::istream& log) {
  std::array<std::array<Address, 2>, 32> vectors;
  string token;
  while (log >> token && !token.starts_with("Q00=") && !token.starts_with("Z00="))
    Require(token != "Trace" && !token.starts_with("PC="), "missing vector state");
  Require(bool(log), "truncated vector state");
  const char kind = token.front();
  for (unsigned i = 0; i < vectors.size(); ++i) {
    if (i) Require(bool(log >> token), "truncated vector register");
    const auto name = string(1, kind) + (i < 10 ? "0" : "") + std::to_string(i) + "=";
    Require(token.starts_with(name) && token.size() >= name.size() + 33 &&
            token[token.size() - 17] == ':', "bad vector field " + name);
    for (unsigned lane = 0; lane < 2; ++lane) {
      const auto end = token.data() + token.size() - lane * 17;
      auto parsed = std::from_chars(end - 16, end, vectors[i][lane], 16);
      Require(parsed.ec == std::errc{} && parsed.ptr == end, "bad vector lane " + name);
    }
  }
  return vectors;
}

// Independent oracle for the plain load/store encodings exercised here.
// Consume the guest CPU dump before the instruction, never the decoded IR.
inline void Access(std::istream& log, std::ostream& out, Address pc, unsigned word, unsigned calls,
                   bool observe_vectors = false) {
  const bool pair = (word & 0x3a000000u) == 0x28000000u;
  const bool memory = pair || (word & 0x3a000000u) == 0x38000000u;
  // Top-level SIMD/FP encoding space, independent of the supported
  // instruction list in the renderer. V selects the vector memory bank.
  const bool guard = observe_vectors && ((word & 0x0e000000u) == 0x0e000000u ||
                                         (memory && (word & (1u << 26))));
  const bool supervisor = (word & 0xffe0001fu) == 0xd4000001u;
  if (!memory && !guard && !supervisor) return;
  auto field = [&](const string& name) {
    string token;
    Require(bool(log >> token) && token.starts_with(name), "missing CPU field " + name);
    Address value;
    const auto end = token.data() + token.size();
    auto result = std::from_chars(token.data() + name.size(), end, value, 16);
    Require(result.ec == std::errc{} && result.ptr == end, "invalid CPU field " + name);
    return value;
  };
  Require(field("PC=") == pc, "CPU dump at wrong instruction");
  std::array<Address, 32> regs;
  for (unsigned i = 0; i < 31; ++i)
    regs[i] = field(string(i < 10 ? "X0" : "X") + std::to_string(i) + "=");
  regs[31] = field("SP=");
  const auto flags = field("PSTATE=") & 0xf0000000;
  const auto vectors = VectorState(log);
  if (guard || supervisor) {
    // Zero width identifies a non-memory event. A supervisor request
    // carries immediate + 1, distinct from a vector permission check.
    out << pc << ' ' << calls << ' ' << (supervisor ? 1 + ((word >> 5) & 65535) : 0)
        << " 0 0 0 " << flags;
    for (auto reg : regs) out << ' ' << reg;
    for (const auto& lanes : vectors) out << ' ' << lanes[0] << ' ' << lanes[1];
    out << '\n';
    if (!memory) return;
  }
  const auto base = (word >> 5) & 31;
  const bool vector = word & (1u << 26);
  const auto size = word >> 30;
  const auto scale = pair ? (vector ? 2 + size : 2 + (size >> 1))
                           : (vector && (word & (1u << 23)) ? 4 : size);
  const auto bytes = 1u << scale;
  Address address = regs[base];
  if (pair) {
    if (((word >> 23) & 3) != 1)
      address += Address(int(((word >> 15) & 127) ^ 64) - 64) * bytes;
  } else if (word & (1u << 24)) {
    address += ((word >> 10) & 4095) * bytes;
  } else if (word & (1u << 21)) {
    const auto index = (word >> 16) & 31;
    Address offset = index == 31 ? 0 : regs[index];
    if (!(word & (1u << 13))) {
      offset &= 0xffffffff;
      if ((word & (1u << 15)) && (offset >> 31)) offset |= 0xffffffff00000000ull;
    }
    address += offset << ((word & (1u << 12)) ? scale : 0);
  } else if (((word >> 10) & 3) != 1) {
    address += Address(int(((word >> 12) & 511) ^ 256) - 256);
  }
  // Integer sign-extending loads select the destination width with bit
  // 22. Vector transfers and pairs still use that bit as the direction.
  const auto kind = (word >> 22) & 3;
  const bool write = (pair || vector) ? !(kind & 1) : kind == 0;
  for (unsigned half = 0; half <= unsigned(pair); ++half) {
    out << pc << ' ' << calls << ' ' << address + half * bytes << ' ' << bytes << ' '
        << write << ' ' << half << ' ' << flags;
    for (auto reg : regs) out << ' ' << reg;
    for (const auto& lanes : vectors) out << ' ' << lanes[0] << ' ' << lanes[1];
    if (write) {
      const auto source = (word >> (half ? 10 : 0)) & 31;
      out << ' ' << (vector ? vectors[source][0] : source == 31 ? 0 : regs[source])
          << ' ' << (vector ? vectors[source][1] : 0);
    }
    out << '\n';
  }
}

// Read the guest PC (second field inside brackets), never the host code pointer.
// One instruction per block with chaining disabled exposes both ends of each
// crossing, including B/BR tail transfers which leave no link in X30.
inline void Crossings(std::istream& log, std::ostream& edges, Address entry, Address size,
                      std::ostream& accesses, const string& image) {
  string line;
  unsigned calls = 0;
  Address previous = 0, resume = entry;
  bool inside = false, entered = false;
  while (std::getline(log, line)) {
    if (!line.starts_with("Trace ")) continue;
    const auto first = line.find('/', line.find('['));
    Require(first != string::npos, "missing guest PC");
    const auto last = line.find('/', first + 1);
    Require(last != string::npos, "truncated guest PC");
    Address pc;
    const auto end = line.data() + last;
    const auto parsed = std::from_chars(line.data() + first + 1, end, pc, 16);
    Require(parsed.ec == std::errc{} && parsed.ptr == end, "invalid guest PC");
    const bool current = pc >= entry && pc - entry < size;
    if (current) {
      Access(log, accesses, pc, Instruction(image, pc), calls, true);
    }
    if (current && !inside) {
      Require(pc == resume, "unexpected guest entry or resume");
      entered = true;
    } else if (!current && inside) {
      edges << previous << ' ' << pc << '\n';
      ++calls;
      resume = previous + 4;
    }
    previous = pc;
    inside = current;
  }
  Require(log.eof() && entered && !inside, "incomplete guest execution trace");
}

// Re-enter another original function with the preceding guest's final
// Snapshot. The private restore code is outside the linked image. Preserve
// the original locations of visitor and finished, including the link PC.
inline void RestoreTail(std::ostream& out, const string& previous, Address entry) {
  constexpr unsigned header = 784, snapshot = header + 4096;
  const auto trace = cli_fixture::Read(previous);
  Require(trace.size() >= snapshot, "missing tail snapshot");
  const auto start = trace.size() - snapshot;
  Address target = 0;
  for (unsigned i = 0; i < 8; ++i)
    target |= Address(static_cast<unsigned char>(trace[start + 264 + i])) << (8 * i);
  Require(target == entry, "tail snapshot destination mismatch");
  out << "  adr x30,prior_state\n  add x0,x30,#784\n  mov x1,#0x10000\n  add x1,x1,#8192\n"
         "  mov x2,#512\n1: ldr x3,[x0],#8\n  str x3,[x1],#8\n"
         "  subs x2,x2,#1\n  b.ne 1b\n"
         "  ldr x1,[x30,#248]\n  mov sp,x1\n"
         "  ldr x1,[x30,#256]\n  msr nzcv,x1\n";
  for (unsigned i = 0; i < 32; i += 2)
    out << "  ldp q" << i << ",q" << i + 1 << ",[x30,#" << 272 + i * 16 << "]\n";
  for (unsigned i = 0; i < 30; i += 2)
    out << "  ldp x" << i << ",x" << i + 1 << ",[x30,#" << i * 8 << "]\n";
  out << "  ldr x30,[x30,#240]\n  observe subject\n  .balign 16\n"
         "prior_state: .incbin \"" << previous << "\"," << start << "," << snapshot << "\n";
}

inline void Probe(const Entries& entries, const string& bytes, const Json& row, const string& path,
                  const string& previous = {}) {
  const auto at = row.at("va").get<Address>();
  const auto name = row.at("symbol").get<string>();
  const auto& entry = entries.at(at);
  Require(entry.name == name && entry.bytes == row.at("size") && at >= text &&
              at - text <= bytes.size() && entry.bytes <= bytes.size() - (at - text), name);
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("boundary.S");
  out << R"(
.section .arena,"aw",%nobits
.space 20480
.text
.macro observe destination
  sub sp,sp,#8192
  stp x0,x1,[sp]
  adr x0,\destination
  b capture
.endm
)";
  auto emit = [&](Address first, Address last) {
    Require(first <= last && last <= bytes.size(), "invalid trace image extent");
    for (Address i = first; i < last; ++i)
      out << ((i - first) % 16 ? "," : "\n.byte ") << unsigned(static_cast<unsigned char>(bytes[i]));
    out << '\n';
  };
  Address end = 0;
  for (const auto& [address, target] : entries) {
    end = address - text + target.bytes;
    out << ".org " << address - text << "\n";
    if (address != at) {
      out << "target" << address << ": b observe" << address << "\n";
      continue;
    }
    out << "subject:\n";
    emit(at - text, end);
  }
  // Preserve the linked literal pools and data tables, including alignment.
  out << ".org " << end << '\n';
  for (Address i = end; i < bytes.size();) {
    if (!bytes[i]) {
      ++i;
      continue;
    }
    out << ".org " << i << '\n';
    const auto last = std::min<Address>(i + 32, bytes.size());
    emit(i, last);
    i = last;
  }
  out << ".balign 16\nvisitor: observe visitor\nfinished: observe finished\n";
  for (const auto& [address, target] : entries)
    if (address != at) out << "observe" << address << ": observe target" << address << '\n';
  out << ".global begin_trial\nbegin_trial:\n";
  if (previous.empty()) {
    Inputs(out, name);
    out << "  adr x30,finished\n  observe subject\n";
  } else RestoreTail(out, previous, at);
  Capture(out, entries, at);
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-c", "boundary.S", "-o", "boundary.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "--section-start=.arena=0x10000",
              "-e", "begin_trial", "-o", "boundary", "boundary.o"});
  const auto run = [&] {
    try {
      static const auto step = RunChecked({"qemu-aarch64", "-help"}).find("-one-insn-per-tb") !=
          string::npos ? "-one-insn-per-tb" : "-singlestep";
      return cli_fixture::Run({"qemu-aarch64", step, "-d", "exec,cpu,fpu,nochain", "-D",
                               "boundary.log", "./boundary"});
    } catch (const std::exception& error) {
      throw std::runtime_error(name + " boundary execution: " + error.what());
    }
  }();
  Require(run.status == 0 && !run.output.empty(), "boundary execution: " + name);
  std::ifstream log("boundary.log");
  std::ofstream edges;
  edges.exceptions(std::ios::failbit | std::ios::badbit);
  edges.open(path + ".edges");
  std::ofstream accesses;
  accesses.exceptions(std::ios::failbit | std::ios::badbit);
  accesses.open(path + ".access");
  Crossings(log, edges, at, entry.bytes, accesses, bytes);
  std::ofstream trace;
  trace.exceptions(std::ios::failbit | std::ios::badbit);
  trace.open(path, std::ios::binary);
  trace.write(run.output.data(), run.output.size());
}
}  // namespace open_trace
