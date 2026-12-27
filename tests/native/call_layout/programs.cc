// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace call_layout {
namespace {
using std::string;

// The top-level link is 0x400004. Each inner link depends on the call's
// physical position, including the backwards call to worker.
constexpr char kStart[] = R"(.text
.global _start
_start:
    b setup
finished:
    mov x9,sp
    cmp x9,x21
    b.ne fail
    adr x9,finished
    cmp x30,x9
    b.ne fail
    adr x9,results
    stp x0,x1,[x9]
    stp x2,x19,[x9,#16]
    stp x29,x30,[x9,#32]
    mov x0,#1
    mov x1,x9
    mov x2,#176
    mov x8,#64
    svc #0
    mov x0,#0
    b exit
fail:
    mov x0,#1
exit:
    mov x8,#93
    svc #0
setup:
    adr x21,stack_top
    mov sp,x21
    mov x0,#41
    mov x1,#1
    mov x2,#0
    mov x19,#19
    mov x29,#29
    adr x30,finished
    b outer
.bss
.balign 16
results:
    .skip 176
stack_top:
)";

struct Bodies {
  string outer, worker;
  string middle{};  // Empty for direct outer-to-worker layouts.
};

constexpr char kWorkerBody[] =
    "str x19,[sp,#-16]!\nmov x19,x30\nadd x2,x2,x19\nadd x0,x0,x1\n"
    "cmp x0,#42\nldr x19,[sp],#16\n";
constexpr char kMiddle[] =
    "str x30,[sp,#-16]!\nbl worker\ncsel x1,x0,x1,eq\nldr x30,[sp],#16\nret";

string SavedLink(const string& body) {
  return "str x30,[sp,#-16]!\n" + body + "\nldr x30,[sp],#16\nret";
}

// The two paths agree on the first indirect target. The second BLR reads
// its target from X30 before writing the new link. Both BRs skip invalid words.
Bodies IndirectCalls() {
  return {R"(adr x8,5f
fmov d18,x8
fmov v8.d[1],x8
br x8
.inst 0xffffffff
5: adr x9,6f
br x9
.inst 0xffffffff
6:
stp x29,x30,[sp,#-16]!
str d8,[sp,#-16]!
fmov d8,x0
mov x29,sp
cbz x1,2f
adr x8,middle
mov x9,x8
b 3f
2:
adrp x9,middle
add x9,x9,:lo12:middle
3:
blr x9
cbz x0,1f
adr x30,middle
blr x30
1:
fmov x1,d8
ldr d8,[sp],#16
ldp x29,x30,[sp],#16
ret)",
          string("stp d8,d9,[sp,#-16]!\nfmov d8,x2\n") + kWorkerBody + "ldp d8,d9,[sp],#16\nret",
          SavedLink("adr x10,worker+4\nsub x10,x10,#4\nmov x4,#3\n4: sub x4,x4,#1\n"
                    "cbnz x4,4b\nblr x10\ncsel x1,x0,x1,eq")};
}

Bodies RecursiveCalls(unsigned i) {
  const string call = i < 8 ? "bl middle" : "adr x8,middle\nblr x8";
  const string target = i >= 6 && i < 8 ? "middle" : "worker";
  return {SavedLink("mov x0,#3\nbl middle"),
          i < 10 ? SavedLink(call + "\nadd x1,x1,#1") : "add x1,x1,#1\nb middle",
          "cbz x0,1f\nstr x30,[sp,#-16]!\nsub x0,x0,#1\nbl " + target +
              "\nadd x2,x2,#3\nldr x30,[sp],#16\n1: ret"};
}

string FrameCaller(unsigned i) {
  string setup, cleanup;
  if (i >= 12) {
    // The callee clobbers temporary addresses. Recompute the SP alias after
    // restoring the allocation through the frame base or the extended offset.
    string allocate, restore;
    if (i < 14) {
      allocate = "sub x8,sp,#32\nmov sp,x8";
      restore = "mov sp,x29";
    } else if (i < 16) {
      allocate = "sub sp,x29,#32";
      restore = "sub x9,x29,#16\nadd sp,x9,#16";
    } else {
      constexpr const char* extensions[]{"uxtb", "uxth", "uxtw", "uxtx",
                                         "sxtb", "sxth", "sxtw", "sxtx"};
      const string extension = extensions[i - 16];
      const bool sign = extension.starts_with('s');
      const string operand = (extension.ends_with('x') ? "x8," : "w8,") + extension + " #4";
      // UXTB discards bit 8. Every form allocates exactly 32 bytes.
      const int value = sign ? -2 : extension == "uxtb" ? 258 : 2;
      const string load = "mov x8,#" + std::to_string(value) + "\n";
      allocate = load + (sign ? "add" : "sub") + " x8,sp," + operand + "\nmov sp,x8";
      restore = load + (sign ? "sub" : "add") + " sp,sp," + operand;
    }
    setup = allocate + "\nstr x0,[sp]\n";
    cleanup = "ldr x1,[sp]\n" + restore + "\nsub sp,x29,#16\nadd x8,sp,#16\nmov sp,x8\n";
  }
  return "stp x29,x30,[sp,#-16]!\nmov x29,sp\n" + setup +
         "bl middle\ncbz x0,1f\nbl middle\n1:\n" + cleanup + "ldp x29,x30,[sp],#16\nret";
}

// The worker consumes the old X1 and publishes its new value through middle.
Bodies TailOutputs(unsigned i) {
  string setup;
  string middle = "b worker";
  string worker = "add x1,x0,x1\neor x0,x1,x0\nret";
  const bool reverse = i % 2 != 0;
  switch (i - i % 2) {
    case 36:  // Bare tail wrapper.
      break;
    case 38:
    case 40: {
      const string reg = i < 40 ? "x0" : "x1";
      middle = "add " + reg + "," + reg + ",#1\nb worker";
      break;
    }
    case 42:
    case 44:
      middle = i < 44 ? "add x1,x1,#1\n" : "";
      middle += reverse ? "cbnz" : "cbz";
      middle += " x0,1f\nb worker\n1: ret";
      break;
    case 46:
    case 52:
      // Both callers set bit 32. The reverse order also wraps W1.
      setup = reverse ? "orr x1,x1,#0x1ffffffff\n" : "orr x1,x1,#0x100000000\n";
      middle = i < 52 ? "add w1,w1,#1\nb worker" : "add x0,x0,x1\nadd w1,w1,#1\nb worker";
      break;
    case 48:
      setup = "orr x0,x0,#" + std::to_string(std::uint64_t{1} << (reverse ? 40 : 41)) + "\n";
      worker = "tbnz x0,#40,1f\nadd x1,x1,#5\nadd w0,w0,w1\nret\n"
               "1: sub x1,x1,#3\nsub w0,w1,w0\nret";
      break;
    case 50:
      middle = "add x1,x1,x0\nadd x0,x0,x1\nb worker";
      break;
  }
  return {SavedLink(setup + "bl middle"), std::move(worker), std::move(middle)};
}

Bodies AllArguments() {
  string caller, worker;
  for (int reg = 7; reg >= 0; --reg)
    caller += "mov x" + std::to_string(reg) + ",#" + std::to_string(reg + 1) + "\n";
  for (int reg = 1; reg <= 7; ++reg) {
    const string name = "x" + std::to_string(reg);
    worker += "add " + name + "," + name + ",#1\n";
  }
  for (int reg = 1; reg <= 7; ++reg) worker += "add x0,x0,x" + std::to_string(reg) + "\n";
  return {SavedLink(caller + "bl worker"), worker + "ret"};
}

Bodies Calls(unsigned i) {
  if (i < 2 || (i >= 12 && i < 24))
    return {FrameCaller(i), string(kWorkerBody) + "ret", kMiddle};
  if (i < 4) return IndirectCalls();
  if (i < 12) return RecursiveCalls(i);
  if (i < 32) {
    const string site = i < 26 ? "bl middle" : "adr x8,middle\nblr x8";
    return {i < 28 ? SavedLink(site) : "b middle",
            i < 30 ? "add w0,w0,w1\nret" : "smaddl x0,w0,w1,x0\nret", "b worker"};
  }
  if (i < 36) {
    // Keep worker in both orders even when middle no longer calls it.
    const string branch = i % 2 ? "cbz" : "cbnz";
    return {SavedLink(branch + " x1,1f\nadd x0,x0,#1\nb 2f\n1: sub x0,x0,#1\n"
                               "2: add x0,x0,#2\nbl middle\nadd x0,x0,#7\nsub x0,x0,x1"),
            string(kWorkerBody) + "ret", i < 34 ? kMiddle : "add x0,x0,x1\nret"};
  }
  if (i < 54) return TailOutputs(i);
  // Underflow distinguishes a W write from a full-width X write at the next call.
  if (i < 56)
    return {SavedLink("sub w0,w0,#42\nsub w1,w1,#3\nbl worker"),
            "add x1,x0,x1\neor x0,x1,x0\nret"};
  if (i < 58)
    return {SavedLink("sub x0,x0,#42\nsub x1,x1,#3\nbl worker"),
            "add w1,w0,w1\neor w0,w1,w0\nret"};
  if (i < 60) return AllArguments();
  if (i < 64)
    return {SavedLink("bl middle\nbl worker"),
            i < 62 ? "add x0,x0,#2\nret" : "add w0,w0,#2\nret",
            i < 62 ? "sub w0,w0,#42\nret" : "sub x0,x0,#42\nret"};
  if (i < 72) {
    const string worker = "orr x1,x1,#0x100000000\nadd x0,x0,x1\nret";
    if (i < 68) {
      const string sum = i < 66 ? "add x0,x0,x1" : "add w0,w0,w1";
      return {SavedLink("bl worker\n" + sum + "\nmovz x1,#17"), worker};
    }
    const string branch = i < 70 ? "cbz" : "cbnz";
    return {SavedLink(branch + " x0,1f\nbl worker\nb 2f\n1: movz w1,#9\n"
                               "2: add x0,x0,x1\nmovz x1,#17"), worker};
  }
  if (i < 74)
    return {SavedLink("orr x1,x1,#0x180000000\nbl worker\nadd x0,x0,x1\nmovz x1,#17"),
            "add w0,w0,w1\nret"};
  if (i >= 76)
    return {SavedLink("bl worker\nadd x2,x0,x1"),
            i < 78 ? "add w0,w0,w1\nret" : "add x0,x0,x1\nret"};
  return {SavedLink("orr x1,x1,#0x180000000\nmovz x2,#7\nbl middle\nbl worker\n"
                    "add x0,x0,x2\nmovz x1,#17\nmovz x2,#19"),
          "add x0,x0,x1\nret", "add w0,w0,w1\nret"};
}

void Append(Layout& layout, const string& name, const string& body) {
  if (body.empty()) return;
  layout.order.push_back(name);
  layout.program += ".text\n.global " + name + "\n.type " + name + ", %function\n" +
                    name + ":\n" + body + "\n.size " + name + ", .-" + name + "\n";
}
}  // namespace

std::vector<Layout> Programs() {
  std::vector<Layout> layouts;
  constexpr unsigned count = 80;
  layouts.reserve(count);
  for (unsigned i = 0; i < count; ++i) {
    const auto bodies = Calls(i);
    Layout layout{"calls" + std::to_string(i), {}, kStart};
    if (i % 2 == 0) {
      Append(layout, "outer", bodies.outer);
      Append(layout, "worker", bodies.worker);
      Append(layout, "middle", bodies.middle);
    } else {
      Append(layout, "middle", bodies.middle);
      Append(layout, "worker", bodies.worker);
      Append(layout, "outer", bodies.outer);
    }
    layouts.push_back(std::move(layout));
  }
  return layouts;
}
}  // namespace call_layout
