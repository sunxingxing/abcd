// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <nlohmann/json.hpp>
#include <string>

namespace {
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

struct Example {
  const char* name;
  const char* body;
};

constexpr Example examples[] = {
    // A forward reference, two sites with the same physical definition and
    // different callee coordinates, and a backward reference below.
    {"field_tail", "ldr x3,[x6,#8]\nb signed_byte"},
    {"two_sites", "stp x19,x30,[sp,#-16]!\nldr x19,[x6]\nmov x3,x19\nbl signed_byte\n"
                  "mov x1,x19\nbl unsigned_half\nldp x19,x30,[sp],#16\nret"},
    {"signed_byte", "ldrsb x0,[x3,#4]\nret"},
    {"unsigned_half", "ldrh w0,[x1,#6]\nret"},
    {"indexed", "ldrsh x0,[x3,w2,sxtw #1]\nret"},
    {"index_caller", "ldr x8,[x6]\nmov x3,x8\nmov w2,w5\nb indexed"},
    // Independent indices give an element type, not a single selected index.
    {"elements", "cbz x5,1f\nadd x1,x6,w2,uxtw #4\nb unsigned_half\n"
                 "1: add x1,x6,w4,sxtw #4\nb signed_half"},
    {"signed_half", "ldrsh x0,[x1,#6]\nret"},
    {"element_caller", "ldr x6,[x7]\nb elements"},

    // The container holds a pointer at +8. Its pointee's signed byte at
    // +4 belongs only to signed_byte, including through both forwarding hops.
    {"container", "ldr x3,[x6]\nldr x3,[x6,#8]\nb signed_byte"},
    {"inner_container", "add x6,x4,#16\nb container"},
    {"outer_container", "add x4,x0,#8\nb inner_container"},
    {"local_observer", "ldr x8,[x6,#8]\nb container"},
    {"repeated", "ldr x8,[x6,#8]\nldr x3,[x6,#8]\nb signed_byte"},
    {"pointer_table", "ldr x3,[x6,w4,sxtw #3]\nb signed_byte"},
    {"container_array", "cbz x5,1f\nadd x6,x0,w2,uxtw #4\nb container\n"
                        "1: add x6,x0,w4,sxtw #4\nb container"},
    // Two loads consumed through state references do not prove addresses.
    {"by_reference", "ldr x0,[x6]\nldr x2,[x6,#8]\nb accumulate"},
    {"accumulate", "ands x8,x1,#7\nb.eq 2f\n1: add x0,x0,x2\nadd x2,x2,#5\n"
                   "subs x8,x8,#1\nb.ne 1b\n2: ret"},

    // The external write may change both the saved link and the spilled
    // pointer. Only the reloaded value can carry the reader's local use.
    {"checked_spill", "str x30,[sp,#-16]!\nstr x3,[sp,#8]\nstrb w1,[x3,#4]\n"
                      "ldr x3,[sp,#8]\nbl signed_byte\nldr x30,[sp],#16\nret"},
    {"known_spill", "str x30,[sp,#-16]!\nstr x3,[sp,#8]\nldr x3,[sp,#8]\n"
                    "bl signed_byte\nldr x30,[sp],#16\nret"},
    {"checked_word", "str x30,[sp,#-16]!\nstr w1,[x6]\nldr w3,[x6]\n"
                     "bl signed_byte\nldr x30,[sp],#16\nret"},
    {"extended", "ldrsw x3,[x6]\nb signed_byte"},
    {"truncated", "ldr x8,[x6]\nmov w3,w8\nb signed_byte"},
    {"writeback", "ldr x3,[x6],#8\nb signed_byte"},
    {"different_paths", "cbz x1,1f\nldr x3,[x6]\nb 2f\n1: ldr x3,[x7]\n2: b signed_byte"},

    // Only the second load supplies the record. Its +4 and +8 fields
    // are observations in the leaf, not accesses through the first pointer.
    {"nested_pointer", "ldr x8,[x7]\nldr x3,[x8,#8]\nb record_reader"},
    {"record_reader", "ldr w8,[x3,#4]\nldr x0,[x3,#8]\nadd x0,x0,x8\nret"},
    // The callee forwards +16 to container. Keep the pointer use on
    // the translated +24 member, without importing its pointee's byte.
    {"loaded_container", "ldr x4,[x7]\nb inner_container"},
    {"pair_reader", "ldr w8,[x1]\nldr x0,[x3,#8]\nadd x0,x0,x8\nret"},
    {"two_slots", "ldr x1,[x6]\nmov x3,x1\nb pair_reader"},
    {"split_slots", "ldr x1,[x6]\nldr x3,[x6]\nb pair_reader"},
    {"two_reloads", "sub sp,sp,#16\nldr x8,[x6]\nstr x8,[sp]\nldr x1,[sp]\n"
                    "ldr x3,[sp]\nadd sp,sp,#16\nb pair_reader"},
    {"rewritten_slot", "sub sp,sp,#16\nldr x8,[x6]\nstr x8,[sp]\nldr x1,[sp]\n"
                       "str x8,[sp]\nldr x3,[sp]\nadd sp,sp,#16\nb pair_reader"},
    // A third use invalidates an otherwise compatible pair. All three
    // original argument facts must remain available in the manifest.
    {"overlapping_sites", "stp x19,x30,[sp,#-16]!\nldr x19,[x6]\nmov x3,x19\nbl signed_byte\n"
                          "mov x1,x19\nbl unsigned_half\nmov x3,x19\nbl record_reader\n"
                          "ldp x19,x30,[sp],#16\nret"},
    {"mixed_sites", "stp x19,x30,[sp,#-16]!\nldr x19,[x6]\nmov x3,x19\nbl signed_byte\n"
                    "mov x1,x19\nbl unsigned_half\nmov x3,x19\nmov w2,#1\nbl indexed\n"
                    "ldp x19,x30,[sp],#16\nret"},

    {"fetch_pointer", "ldr x0,[x0]\nret"},
    {"advance_pointer", "add x0,x0,#16\nret"},
    {"advance_word", "add w0,w0,#16\nret"},
    {"returned_fields", "str x30,[sp,#-16]!\nbl fetch_pointer\nldr w8,[x0]\n"
                        "ldr x0,[x0,#8]\nldr x30,[sp],#16\nret"},
    {"returned_index", "str x30,[sp,#-16]!\nbl advance_pointer\nmov w2,#-1\n"
                       "ldr w0,[x0,w2,sxtw #2]\nldr x30,[sp],#16\nret"},
    {"returned_forward", "str x30,[sp,#-16]!\nbl fetch_pointer\nmov x3,x0\n"
                         "bl record_reader\nldr x30,[sp],#16\nret"},
    // The second BL consumes and replaces X0. Only its own result is
    // the base of the final load, even though both calls return addresses.
    {"returned_twice", "str x30,[sp,#-16]!\nbl advance_pointer\nbl fetch_pointer\n"
                       "ldr w0,[x0]\nldr x30,[sp],#16\nret"},
    {"result_arithmetic", "str x30,[sp,#-16]!\nbl fetch_pointer\nadd x0,x0,#1\nldr x30,[sp],#16\nret"},
    {"result_narrow", "str x30,[sp,#-16]!\nbl advance_word\nldr w0,[x0]\nldr x30,[sp],#16\nret"},
    {"result_join", "str x30,[sp,#-16]!\ncbz x1,1f\nbl fetch_pointer\nb 2f\n"
                    "1: bl advance_pointer\n2: ldr w0,[x0]\nldr x30,[sp],#16\nret"},

    // Project inner_container's +16 anchor onto the returned pointer.
    // Jumping directly to a producer contributes no normal call site.
    {"returned_shifted", "str x30,[sp,#-16]!\nbl fetch_pointer\nmov x4,x0\n"
                         "ldr x30,[sp],#16\nb inner_container"},
    {"tail_fetch", "b fetch_pointer"},
    {"relay", "str x30,[sp,#-16]!\nbl tail_fetch\nmov x9,x0\nstr x9,[sp,#8]\n"
              "mov x0,#0\nmov x9,#1\nldr x10,[sp,#8]\nmov x0,x10\nldr x30,[sp],#16\nret"},
    {"relay_overwritten", "str x30,[sp,#-16]!\nbl tail_fetch\nstr x0,[sp,#8]\n"
                          "mov x9,#1\nstr x9,[sp,#8]\nldr x0,[sp,#8]\nldr x30,[sp],#16\nret"},
    {"use_relay", "str x30,[sp,#-16]!\nbl relay\nldr w0,[x0,#40]\nldr x30,[sp],#16\nret"},
    {"use_overwritten", "str x30,[sp,#-16]!\nbl relay_overwritten\nldr w0,[x0,#56]\nldr x30,[sp],#16\nret"},
    {"use_adjusted", "str x30,[sp,#-16]!\nbl result_arithmetic\nldr w0,[x0,#48]\nldr x30,[sp],#16\nret"},
    {"returned_nested", "str x30,[sp,#-16]!\nbl fetch_pointer\nldr x8,[x0,#24]\n"
                        "ldr w0,[x8,#4]\nldr x30,[sp],#16\nret"},
    {"returned_vector", "str x30,[sp,#-16]!\nbl fetch_pointer\nldr x8,[x0,#32]\n"
                        "mov w2,#-1\nldr w0,[x8,w2,sxtw #2]\nldr x30,[sp],#16\nret"},
    // Two independent consumers read a four-byte element. Only one
    // sign-extends the word, and both accesses have a signed W index.
    {"array_base", "add x0,x0,#32\nret"},
    {"array_word", "str x30,[sp,#-16]!\nbl array_base\nmov w2,#-1\n"
                   "ldr w0,[x0,w2,sxtw #2]\nldr x30,[sp],#16\nret"},
    {"array_signed", "str x30,[sp,#-16]!\nbl array_base\nmov w2,#1\n"
                     "ldrsw x0,[x0,w2,sxtw #2]\nldr x30,[sp],#16\nret"},
    {"array_arithmetic", "str x30,[sp,#-16]!\nbl array_base\nsub x0,x0,#1\nldr x30,[sp],#16\nret"},
    // The downstream element type has no unique fixed parameter position.
    {"table_base", "add x0,x0,#64\nret"},
    {"returned_table", "str x30,[sp,#-16]!\nbl table_base\nmov x6,x0\nmov w2,#0\n"
                       "mov w4,#1\nmov x5,#0\nldr x30,[sp],#16\nb elements"},
    // A single target index translates the halfword to byte 8 + 6 within
    // each element. It does not move the origin of the returned array.
    {"member_base", "add x0,x0,#80\nret"},
    {"returned_member", "str x30,[sp,#-16]!\nbl member_base\nmov x3,x0\nmov w2,#1\n"
                        "ldr x30,[sp],#16\nb indexed_member"},
    {"indexed_member", "add x1,x3,w2,uxtw #4\nadd x1,x1,#8\nb unsigned_half"},
    // A translated array with no observed header needs only the displacement.
    {"offset_base", "add x0,x0,#88\nret"},
    {"returned_offset", "str x30,[sp,#-16]!\nbl offset_base\nmov x7,x0\nmov w2,#0\n"
                        "mov w4,#1\nldr x30,[sp],#16\nb offset_elements"},
    {"offset_elements", "add x6,x7,#24\nb forward_elements"},
    // Independent forward indices leave room for an actual header read.
    {"header_base", "add x0,x0,#96\nret"},
    {"returned_header", "str x30,[sp,#-16]!\nbl header_base\nmov x7,x0\nmov w2,#0\n"
                        "mov w4,#1\nldr x30,[sp],#16\nb header_elements"},
    // A separate caller reads only the first word. Its evidence belongs
    // to the result header, never to the independently indexed element.
    {"header_count", "str x30,[sp,#-16]!\nbl header_base\nldr w0,[x0]\nldr x30,[sp],#16\nret"},
    {"header_elements", "ldr w8,[x7,#4]\nadd x6,x7,#8\nb forward_elements"},
    {"forward_elements", "stp x19,x20,[sp,#-32]!\nstr x30,[sp,#16]\nmov x19,x6\nmov w20,w4\n"
                         "add x1,x19,w2,uxtw #4\nbl unsigned_half\nadd x1,x19,w20,uxtw #4\n"
                         "bl signed_half\nldr x30,[sp,#16]\nldp x19,x20,[sp],#32\nret"},
    // The caller selects a slice before the callee indexes a halfword.
    {"double_base", "add x0,x0,#112\nret"},
    {"returned_double", "str x30,[sp,#-16]!\nbl double_base\nmov w4,#1\nadd x3,x0,w4,uxtw #4\n"
                        "mov w2,#1\nldr x30,[sp],#16\nb indexed"},
    // Equal strides still represent two independent inputs. W4 is overwritten
    // after selecting the slice, whose own header precedes element zero.
    {"slice_base", "add x0,x0,#128\nret"},
    {"returned_slices", "str x30,[sp,#-16]!\nbl slice_base\nmov w4,#1\nadd x7,x0,w4,uxtw #4\n"
                        "mov w2,#1\nmov w4,#0\nldr x30,[sp],#16\nb header_elements"},
    // This caller only reads a word at the selected slice origin.
    {"slice_count", "str x30,[sp,#-16]!\nbl slice_base\nmov w4,#2\nadd x7,x0,w4,uxtw #4\n"
                    "ldr w0,[x7]\nldr x30,[sp],#16\nret"},
    // The same inner use cannot reconcile callers with and without a slice.
    {"mixed_base", "add x0,x0,#144\nret"},
    {"mixed_single", "str x30,[sp,#-16]!\nbl mixed_base\nmov x3,x0\nmov w2,#1\n"
                     "ldr x30,[sp],#16\nb indexed"},
    {"mixed_double", "str x30,[sp,#-16]!\nbl mixed_base\nmov w4,#1\nadd x3,x0,w4,uxtw #4\n"
                     "mov w2,#1\nldr x30,[sp],#16\nb indexed"},
};

void LinkSample(const char* entry) {
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
              "-c", "local.S", "-o", "local.o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", entry,
              "-o", "sample", "local.o"});
}

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("local.S");
  out << ".text\n";
  for (const auto& [name, body] : examples)
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  out.close();
  LinkSample("field_tail");
}

void CheckRegisterJoins(const string& cli, const string& compiler) {
  std::ofstream assembly("local.S");
  assembly << ".text\n";
  auto emit = [&](const string& name, const string& body) {
    assembly << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
             << body << "\n.size " << name << ",.-" << name << '\n';
  };
  emit("make", "ldr x0,[x0]\nret");
  emit("other", "ldr x0,[x0,#8]\nret");
  const string split = "str x30,[sp,#-32]!\ncbz x1,1f\nbl make\nb 2f\n1: add x0,x0,#8\nbl ";
  const string end = "\nldr x30,[sp],#32\nret";
  const string fields = "ldr w2,[x0,#12]\nstr w2,[x0,#16]\nldr w0,[x0,#20]";
  emit("consume", split + "make\n2: ldr x30,[sp],#32\n" + fields + "\nret");
  emit("mixed", split + "other\n2: ldr x30,[sp],#32\n" + fields + "\nret");
  emit("narrow", split + "make\nmov w0,w0\n2: ldr x30,[sp],#32\n" + fields + "\nret");
  emit("overlap", split + "make\n2: ldr x2,[x0,#8]\nldr w0,[x0,#12]" + end);
  emit("loop_kill", split + "make\n2: mov w9,#2\n3: ldr w2,[x0,#24]\n"
       "mov x0,#128\nsubs w9,w9,#1\nb.ne 3b" + end);
  emit("checked", split + "make\n2: " + fields + end);
  emit("table", "ldr x0,[x0,#16]\nret");
  emit("indexed", "str x30,[sp,#-32]!\ncbz x1,1f\nbl table\nb 2f\n1: bl table\n"
       "2: mov x3,#4\nldr w0,[x0,x3,lsl #2]" + end);
  const string indexed = "str x30,[sp,#-32]!\ncbz x1,1f\nbl table\nb 2f\n"
                         "1: add x0,x0,#8\nbl table\n2: ldr x30,[sp],#32\n";
  emit("indexed_update", indexed + "mov x3,#-1\nldr w2,[x0,w3,sxtw #2]\n"
       "mov x3,#2\nmovk x3,#1,lsl #32\nstr w2,[x0,w3,uxtw #2]\n"
       "mov x3,#3\nldrsw x0,[x0,x3,lsl #2]\nret");
  // Different step, fixed plus dynamic, and a transfer wider than its step.
  const string incompatible = "str x30,[sp,#-32]!\ncbz x1,1f\nbl other\nb 2f\n"
                              "1: bl other\n2: mov x3,#2\n";
  emit("mixed_steps", incompatible + "ldrb w2,[x0,x3]\nldr w0,[x0,x3,lsl #2]" + end);
  emit("mixed_fixed", incompatible + "ldr w2,[x0,#8]\nldr w0,[x0,x3,lsl #2]" + end);
  emit("short_step", incompatible + "ldr w0,[x0,x3]" + end);
  emit("records", "ldr x0,[x0,#24]\nret");
  emit("record_update", "str x30,[sp,#-32]!\ncbz x1,1f\nbl records\nb 2f\n"
       "1: add x0,x0,#8\nbl records\n2: ldr x30,[sp],#32\n"
       "mov x3,#2\nadd x4,x0,x3,lsl #4\nmov x3,#7\n"
       "ldr w2,[x4,#4]\nstr w2,[x4,#8]\nldrsw x0,[x4,#12]\nret");
  emit("past_element", incompatible + "add x4,x0,x3,lsl #4\nldr w2,[x4,#4]\nldr x0,[x4,#16]" + end);
  emit("two_indices", incompatible + "add x4,x0,x3,lsl #4\nldr w0,[x4,x3,lsl #2]" + end);
  emit("shift_right", incompatible + "add x4,x0,x3,lsr #4\nldr w2,[x4,#4]\nldr x0,[x4,#8]" + end);
  const string selected = "str x30,[sp,#-32]!\ncbz x1,1f\nbl records\nb 2f\n"
      "1: add x0,x0,#8\nbl records\n2: ldr x30,[sp],#32\nmov x3,#2\nadd x4,x0,x3,lsl #4\n";
  const string access_copy = "mov x3,#7\nmov x4,#0\nldr w2,[x5,#4]\n"
                             "str w2,[x5,#8]\nldrsw x0,[x5,#12]\nret";
  emit("copy_join", selected + "tbz x0,#7,3f\nmov x5,x4\nb 4f\n"
       "3: mov x6,x4\nmov x5,x6\n4: " + access_copy);
  emit("narrow_element", selected + "mov w5,w4\n" + access_copy);
  emit("different_element", selected + "tbz x0,#7,3f\nmov x5,x4\nb 4f\n"
       "3: mov x3,#1\nadd x5,x0,x3,lsl #4\n4: " + access_copy);
  emit("element_backedge", selected + "mov x5,x4\nmov w6,#2\n3: ldr w2,[x5,#4]\n"
       "mov x5,#128\nsubs w6,w6,#1\nb.ne 3b\nmov x0,x2\nret");
  emit("return_element", selected + "mov x0,x4\nret");
  emit("read_returned_element", "str x30,[sp,#-32]!\nbl return_element\nldr w0,[x0,#28]" + end);
  emit("copied_result", selected + "mov x5,x4\nmov x3,#7\nmov x0,x5\nret");
  emit("read_copy", "str x30,[sp,#-32]!\nbl copied_result\nldr w0,[x0,#4]" + end);
  emit("mixed_result", selected + "tbz x0,#7,3f\nmov x0,x4\n3: ret");
  emit("single_result", "str x30,[sp,#-32]!\nbl records\nmov w3,#1\nsub x0,x0,w3,sxtw #4" + end);
  emit("matrix", "ldr x0,[x0,#32]\nret");
  emit("select_row", "str x30,[sp,#-32]!\nbl matrix\nmov x3,#2\nadd x0,x0,x3,lsl #6" + end);
  emit("read_cell", "str x30,[sp,#-32]!\ncbz x1,1f\nbl select_row\nb 2f\n1: bl select_row\n"
       "2: mov x3,#3\nldr w0,[x0,x3,lsl #2]" + end);
  emit("volume", "ldr x0,[x0,#40]\nret");
  const auto select = [&](string name, string base, unsigned shift) {
    emit(name, "str x30,[sp,#-32]!\nbl " + base + "\nmov x3,#1\nadd x0,x0,x3,lsl #" +
               std::to_string(shift) + end);
  };
  select("cube", "volume", 14);
  select("plane", "cube", 10);
  select("line", "plane", 6);
  emit("read_line", "str x30,[sp,#-32]!\ncbz x1,1f\nbl line\nb 2f\n1: bl line\n"
       "2: mov x3,#3\nldr w0,[x0,x3,lsl #2]" + end);
  const string select_base = "str x30,[sp,#-32]!\nbl matrix\nmov x3,#2\nadd x4,x0,x3,lsl #6\n";
  emit("select_cell", select_base + "mov x5,x4\nmov w3,#3\nadd x0,x5,w3,uxtw #2\nmov w3,#7" + end);
  emit("read_selected_cell", "str x30,[sp,#-32]!\nbl select_cell\nldr w0,[x0]" + end);
  emit("select_line", "str x30,[sp,#-32]!\nbl volume\nmov x3,#1\nadd x0,x0,x3,lsl #14\n"
       "mov x3,#2\nsub x0,x0,x3,lsl #10\nmov x3,#3\nadd x0,x0,x3,lsl #6" + end);
  emit("read_selected_line", "str x30,[sp,#-32]!\ncbz x1,1f\nbl select_line\nb 2f\n1: bl select_line\n"
       "2: mov x3,#3\nldr w0,[x0,x3,lsl #2]" + end);
  emit("loop_selection", select_base + "mov w6,#2\n1: add x4,x4,x3,lsl #2\n"
       "subs w6,w6,#1\nb.ne 1b\nmov x0,x4" + end);
  emit("alternative_selection", select_base + "tbz x0,#7,1f\nadd x0,x4,x3,lsl #2\nb 2f\n"
       "1: add x0,x4,x3,lsl #2\n2: nop" + end);
  emit("direct_cell", select_base + "ldr x30,[sp],#32\nmov x3,#3\nldr w0,[x4,x3,lsl #2]\nret");
  emit("grid_records", "ldr x0,[x0,#48]\nret");
  const string grid = "str x30,[sp,#-32]!\nbl grid_records\nldr x30,[sp],#32\n"
                      "mov x3,#2\nadd x4,x0,x3,lsl #7\nmov x3,#3\n";
  emit("update_grid", grid + "add x5,x4,x3,lsl #4\nmov x3,#7\nldr w2,[x5,#4]\n"
       "str w2,[x5,#8]\nldrsw x0,[x5,#12]\nret");
  emit("lost_grid", grid + "mov w4,w4\nadd x5,x4,x3,lsl #4\nldr w0,[x5,#4]\nret");
  emit("direct_volume", "str x30,[sp,#-32]!\nbl volume\nldr x30,[sp],#32\n"
       "mov x3,#1\nadd x4,x0,x3,lsl #14\nmov x3,#2\nsub x5,x4,x3,lsl #10\n"
       "mov x3,#3\nadd x6,x5,x3,lsl #6\nmov w3,#4\nldr w0,[x6,w3,uxtw #2]\nret");
  // One row address has both a direct consumer and a deeper selection.
  // Neither interpretation may take over the shared definition.
  emit("shared_slice", "str x30,[sp,#-32]!\nbl other\nldr x30,[sp],#32\n"
       "mov x3,#2\nadd x4,x0,x3,lsl #7\nmov x3,#3\nldr w2,[x4,x3,lsl #2]\n"
       "add x5,x4,x3,lsl #5\nmov x3,#1\nldr x0,[x5,x3,lsl #3]\nret");
  assembly.close();
  LinkSample("make");
  RunChecked({cli, "d", "--json", "sample", "-o", "registers"});
  const auto rows = Json::parse(Read("registers/manifest.json")).at("entries");
  Require(rows.size() == 49, rows.dump());
  const auto& grid_layout = rows[44].at("return_address_uses");
  Require(grid_layout.at("outer_stride_bytes") == 128 && grid_layout.at("stride_bytes") == 16 &&
          grid_layout.at("members").size() == 3 && grid_layout.at("sites").size() == 1 &&
          grid_layout.at("unclassified") == 1, grid_layout.dump());
  const auto& fields_view = rows[45].at("joined_pointees").front();
  Require(fields_view.at("slices").size() == 1 && fields_view.at("slices")[0].at("offset") == 16 &&
          fields_view.at("members") == grid_layout.at("members") && fields_view.at("accesses").size() == 3,
          fields_view.dump());
  Require(rows[46].contains("source") && !rows[46].contains("joined_pointees"), rows[46].dump());
  const auto& steps = rows[37].at("return_selection").at("steps");
  Require(steps.size() == 2 && steps[0].at("offset") == 12 && steps[0].at("stride_bytes") == 64 &&
          steps[1].at("offset") == 24 && steps[1].at("stride_bytes") == 4 &&
          steps[1].at("index_bits") == 32, steps.dump());
  const auto& line = rows[39].at("return_selection").at("steps");
  Require(line.size() == 3 && line[1].at("subtract") == true && line[1].at("stride_bytes") == 1024,
          line.dump());
  for (auto i : {41, 42})
    Require(rows[i].contains("source") && !rows[i].contains("return_selection"), rows[i].dump());
  const auto& volume = rows[32].at("return_address_uses");
  Require(volume.at("slice_strides_bytes") == Json::array({16384, 1024, 64}) &&
          volume.at("stride_bytes") == 4 && !volume.contains("outer_stride_bytes") &&
          volume.at("sites").size() == 3 && volume.at("unclassified") == 0, volume.dump());
  const auto& matrix = rows[29].at("return_address_uses");
  Require(matrix.value("outer_stride_bytes", 0) == 64 && matrix.at("stride_bytes") == 4 &&
          matrix.at("unclassified") == 2 && matrix.at("sites").size() == 3 &&
          matrix.at("members") == rows[30].at("return_address_uses").at("members"), matrix.dump());
  const auto& result = rows[25].at("return_selection");
  Require(result.at("offset") == 32 && result.at("index_register") == 3 &&
          result.at("stride_bytes") == 16 && result.at("calls") == Json::array({8, 20}), result.dump());
  Require(rows[27].contains("source") && !rows[27].contains("return_selection"), rows[27].dump());
  const auto& single = rows[28].at("return_selection");
  Require(single.at("subtract") == true && single.at("index_bits") == 32 &&
          single.at("sign_extend") == true && single.at("calls") == Json::array({4}), single.dump());
  // The caller observes a displaced result, not the producer's array base.
  Require(rows[23].at("return_address_uses").at("members").front().at("displacement") == 28 &&
          rows[14].at("return_address_uses").at("sites").size() == 6, rows[14].dump());
  for (const auto& site : rows[14].at("return_address_uses").at("sites"))
    Require(site.at("caller") == 15 || site.at("caller") == 19 || site.at("caller") == 25, site.dump());
  const auto& table = rows[8];
  Require(table.contains("return_address_uses") &&
          table["return_address_uses"]["layout"] == "array" &&
          table["return_address_uses"]["stride_bytes"] == 4 &&
          table["return_address_uses"]["sites"].size() == 4 &&
          table["return_address_uses"]["unclassified"] == 0, table.dump() + rows[9].dump());
  Require(rows[7].value("refused", "") == "link_register_modified" &&
          rows[7].at("checked_return").contains("joined_pointees") &&
          !rows[7].contains("joined_pointees"), rows[7].dump());
  const auto& good = rows[2];
  Require(good.contains("joined_pointees") && good.at("joined_pointees").size() == 1, good.dump());
  const auto& view = good.at("joined_pointees").front();
  Require(view.at("calls") == Json::array({8, 20}) && view.at("members").size() == 3 &&
          view.at("accesses").size() == 3 && view.at("accesses")[1].at("write") == true &&
          good.at("returned_addresses").size() == 2, good.dump());
  for (auto i : {3, 4, 6})
    Require(rows[i].contains("source") && !rows[i].contains("joined_pointees"), rows[i].dump());
  Require(!rows[5].at("joined_pointees").front().contains("members"), rows[5].dump());
  const auto code = [&](const Json& row) {
    return Read(std::filesystem::path("registers") / row.at("source").get<string>());
  };
  const auto body = code(good);
  const auto record = code(rows[15]);
  const auto& layout = rows[15].at("joined_pointees").front();
  Require(layout.at("stride_bytes") == 16 && layout.at("members").size() == 3 &&
          layout.at("calls") == Json::array({8, 20}) && layout.at("accesses").size() == 3 &&
          rows[14].at("return_address_uses").at("members") == layout.at("members") &&
          rows[14].at("return_address_uses").at("stride_bytes") == 16, layout.dump());
  for (std::size_t i = 0; i < 3; ++i) {
    const auto& access = layout.at("accesses")[i];
    Require(access.at("index_offset") == 32 && access.at("offset") == 40 + i * 4 &&
            access.at("displacement") == 4 + i * 4, access.dump());
  }
  const auto selection = record.find("AddressArray<16, JoinedRecord");
  Require(selection < record.find("s.x4 = item9.address;") &&
          selection == record.rfind("AddressArray<16, JoinedRecord") &&
          record.find("item9.field_4.load_le(s)") != string::npos &&
          record.find("item9.field_8.store_le(s,") != string::npos &&
          record.find("item9.field_12.load_signed_le<64>(s)") != string::npos, record);
  Require(!rows[16].at("joined_pointees").front().contains("members"), rows[16].dump());
  for (auto i : {17, 43}) {
    const auto& direct = rows[i].at("joined_pointees").front();
    Require(direct.at("calls").size() == (i == 17 ? 2 : 1) && direct.at("stride_bytes") == 4 &&
            direct.at("slices").front().at("stride_bytes") == (i == 17 ? 16 : 64) &&
            code(rows[i]).find("GuestArray<32>") != string::npos, direct.dump());
  }
  const auto grid_code = code(rows[45]);
  Require(grid_code.find("AddressArray<128, abcd::native::AddressArray<16, JoinedRecord") != string::npos &&
          grid_code.find("const auto item7 = slice5[") != string::npos &&
          grid_code.find("s.x4 = slice5.base;") != string::npos, grid_code);
  const auto volume_code = code(rows[47]);
  const auto shared_code = code(rows[48]);
  Require(rows[48].at("joined_pointees").size() == 2 &&
          shared_code.find("const auto slice5") == string::npos &&
          shared_code.find("const auto slice8") != string::npos &&
          shared_code.find("slice8[") != string::npos, shared_code);
  Require(volume_code.find("const auto slice7 = slice5[0ull - ") != string::npos &&
          volume_code.find("const auto slice9 = slice7[") != string::npos &&
          volume_code.find("slice9[") != string::npos, volume_code);
  Require(rows[18].contains("source") && !rows[18].contains("joined_pointees"), rows[18].dump());
  const auto copy = code(rows[19]);
  Require(rows[19].contains("joined_pointees"), copy);
  const auto& copied = rows[19].at("joined_pointees").front();
  Require(copied.at("members") == layout.at("members") && copied.at("accesses").size() == 3 &&
          copy.find("AddressArray<16, JoinedRecord") != string::npos &&
          copy.find("}.field_4.load_le(s)") != string::npos, copy);
  for (const auto& access : copied.at("accesses"))
    Require(access.value("through_copy", false) && access.at("index_offset") == 32, access.dump());
  for (auto i : {20, 21, 22})
    Require(rows[i].contains("source") && !rows[i].contains("joined_pointees"), rows[i].dump());
  const auto update = code(rows[10]);
  Require(update.find("].load_signed_le<64>(s)") != string::npos &&
          update.find("].store_le(s,") != string::npos, update);
  for (auto i : {9, 10}) {
    const auto& array = rows[i].at("joined_pointees").front();
    Require(array.value("stride_bytes", 0) == 4 && array.at("members").size() == 1 &&
            code(rows[i]).find("abcd::native::GuestArray<32>{") != string::npos &&
            code(rows[i]).find("JoinedRecord") == string::npos, code(rows[i]));
  }
  for (auto i : {11, 12, 13}) {
    const auto& rejected = rows[i].at("joined_pointees").front();
    Require(!rejected.contains("stride_bytes") && !rejected.contains("members") &&
            code(rows[i]).find("GuestArray<") == string::npos, rows[i].dump());
  }
  Require(body.find(".field_12.load_le(s)") != string::npos &&
          body.find(".field_16.store_le(s,") != string::npos &&
          body.find(".field_20.load_le(s)") != string::npos &&
          code(rows[5]).find("JoinedRecord") == string::npos, body);
  const auto include = std::filesystem::canonical(__FILE__).parent_path().parent_path().parent_path() / "include";
  std::ofstream host("joined.cc");
  host << R"cpp(
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
using u64 = std::uint64_t;
using u32 = std::uint32_t;
struct RegisterState {
  u64 x0 = 8, x1 = 0, x2 = 0, x3 = 0, x4 = 0, x5 = 0, x6 = 0, x30 = 71, sp = 256;
  bool indexed = false, records = false, selected = false, grid = false, volume = false;
  bool shared = false;
  unsigned step = 0, fault = 0;
  u64 base() const { return x1 ? 128 : 512; }
  template<unsigned Bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (shared && !stack && tagged) {
      if (++step == 2 && Bits == 64 && address == 16) return 1024;
      if (step == 4 && Bits == 32 && address == 1292) return 42;
      if (step == 5 && Bits == 64 && address == 1384) return 99;
      std::abort();
    }
    if (Bits == 64 && (grid ? address == 56 : address == 40 || address == 48) && !stack && tagged &&
        step == (selected ? 1u : 0u)) {
      ++step;
      return 1024;
    }
    if (selected && step == 3 && !stack && tagged && Bits == 32 &&
        address == (grid ? 1332 : volume ? 1024 + 16384 - 2048 + 192 + 16 : 1164)) {
      ++step;
      return 42;
    }
    if (grid && step == 5 && !stack && tagged && Bits == 32 && address == 1340) {
      if (++step == fault) throw step;
      return 99;
    }
    switch (++step) {
      case 2: if (!stack && tagged && Bits == 64 &&
                  address == (x1 ? 8 : 16) + (records ? 24 : indexed ? 16 : 0)) return base(); break;
      case 3: if (stack && tagged && Bits == 64 && address == 224) return 71; break;
      case 4: if (!stack && tagged && Bits == 32 &&
                  address == (records ? base() + 36 : indexed ? base() - 4 : base() + 12))
                return 42;
              break;
      case 6: if (!stack && tagged && Bits == 32 && address == base() + (records ? 44 : indexed ? 12 : 20)) {
        if (fault == 6) throw step;
        return indexed ? 0x80000063u : 99u;
      } break;
    }
    std::abort();
  }
  template<unsigned Bits> void store_le(u64 address, u64 value, bool stack, bool tagged) {
    if (++step == 1 && stack && tagged && Bits == 64 && address == 224 && value == 71) return;
    if (grid && step == 5 && !stack && tagged && Bits == 32 && value == 42 && address == 1336) {
      if (step == fault) throw step;
      return;
    }
    if (step == 5 && !stack && tagged && Bits == 32 && address == base() + (records ? 40 : indexed ? 8 : 16) &&
        value == 42) {
      if (fault == 5) throw step;
      return;
    }
    std::abort();
  }
};
)cpp" << code(rows[0]) << '\n' << body << '\n' << code(table) << '\n' << update
      << '\n' << code(rows[14]) << '\n' << record << '\n' << copy << '\n' << code(rows[29])
      << '\n' << code(rows[32]) << '\n' << code(rows[37]) << '\n' << code(rows[39])
      << '\n' << code(rows[43]) << '\n' << code(rows[44]) << '\n' << grid_code << '\n' << volume_code
      << '\n' << code(rows[1]) << '\n' << shared_code << R"cpp(
int main() {
  RegisterState shared;
  shared.shared = true;
  function_48(shared);
  if (shared.step != 5 || shared.x0 != 99 || shared.x2 != 42 ||
      shared.x4 != 1280 || shared.x5 != 1376) return 15;
  RegisterState direct;
  direct.selected = true;
  function_43(direct);
  if (direct.x0 != 42 || direct.step != 4 || direct.x4 != 1152) return 10;
  for (unsigned fault : {0u, 5u, 6u}) {
    RegisterState grid;
    grid.grid = grid.selected = true;
    grid.fault = fault;
    try {
      function_45(grid);
      if (fault || grid.step != 6 || grid.x0 != 99) return 11;
    } catch (unsigned step) {
      if (step != fault || grid.x0 != 1024) return 12;
    }
    if (grid.x3 != 7 || grid.x4 != 1280 || grid.x5 != 1328 || grid.x2 != 42 ||
        grid.sp != 256 || grid.x30 != 71) return 13;
  }
  RegisterState volume;
  const auto data = function_32_view(volume);
  RegisterState sample;
  sample.selected = sample.volume = true;
  function_47(sample);
  if (sample.step != 4 || sample.x0 != 42 || sample.x3 != 4 || sample.x4 != data[1].base ||
      sample.x5 != data[1][u64(0) - 2].base || sample.x6 != data[1][u64(0) - 2][3].address ||
      sample.sp != 256 || sample.x30 != 71) return 14;
  if (data[1][2][3][4].field_0.address != 1024 + 16384 + 2048 + 192 + 16 ||
      data[0][0][1][2].address != 1096 || volume.step != 1 || volume.x0 != 1024) return 7;
  RegisterState matrix;
  const auto rows = function_29_view(matrix);
  if (rows[2][3].field_0.address != 1164 || rows[0][1].address != 1028 ||
      matrix.step != 1 || matrix.x0 != 1024) return 6;
  RegisterState cell, line;
  cell.selected = line.selected = true;
  function_37(cell);
  function_39(line);
  if (cell.x0 != rows[2][3].address || cell.x3 != 7 || cell.x5 != rows[2].address ||
      cell.step != 3 || cell.sp != 256 || cell.x30 != 71) return 8;
  if (line.x0 != data[1][u64(0) - 2][3].address || line.x0 != 1024 + 16384 - 2048 + 192 ||
      line.step != 3 || line.sp != 256 || line.x30 != 71) return 9;
  for (unsigned kind : {0u, 1u, 2u, 3u})
  for (unsigned arm = 0; arm < 2; ++arm) for (unsigned fault : {0u, 5u, 6u}) {
    RegisterState s;
    s.indexed = kind != 0;
    s.records = kind >= 2;
    s.x1 = arm;
    s.fault = fault;
    try {
      if (kind == 3) function_19(s);
      else if (s.records) function_15(s);
      else if (s.indexed) function_10(s);
      else function_2(s);
      if (fault || s.step != 6 || s.x0 != (s.indexed ? 0xffffffff80000063ull : 99ull) ||
          s.x2 != 42 || s.x30 != 71 || s.sp != 256) return 1;
    } catch (unsigned step) {
      if (step != fault || s.x0 != s.base() || s.x2 != 42 || s.x30 != 71 || s.sp != 256) return 2;
    }
    if (kind == 1 && s.x3 != (fault == 5 ? 0x100000002ull : 3ull)) return 3;
    if (kind == 2 && (s.x4 != s.base() + 32 || s.x3 != 7)) return 4;
    if (kind == 3 && (s.x3 != 7 || s.x4 != 0 || s.x5 != s.base() + 32 ||
                      s.x6 != (arm ? 0 : s.x5))) return 5;
  }
}
)cpp";
  host.close();
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include.string(), "-c", "joined.cc", "-o", "joined.o"});
  RunChecked({compiler, "joined.o", "-o", "joined"});
  RunChecked({"./joined"});
}

void CheckReloadOrigins(const string& cli) {
  // Every consumer reads a distinct displacement. A wrong reaching
  // definition therefore changes the producer's published field set.
  struct Path {
    const char* name;
    const char* body;
    bool forwarded;
  };
  constexpr Path paths[] = {
      {"copy", "mov x8,x0\nmov x0,#1\nmov x0,x8", true},
      {"narrow", "mov w8,w0\nmov x0,x8", false},
      {"same_join", "mov x8,x0\ncbz x0,1f\nmov x8,x0\n1: mov x0,x8", true},
      {"mixed_join", "mov x8,x0\ncbz x0,1f\nmov x8,#2\n1: mov x0,x8", false},
      {"disjoint", "str x0,[sp,#8]\nstr xzr,[sp,#16]\nldr x0,[sp,#8]", true},
      {"overlap", "str x0,[sp,#8]\nstr wzr,[sp,#12]\nldr x0,[sp,#8]", false},
      {"lost_slot", "str x0,[sp,#8]\ncbz x0,1f\nstr xzr,[sp,#8]\n1: ldr x0,[sp,#8]", false},
      {"same_slot", "str x0,[sp,#8]\ncbz x0,1f\nstr x0,[sp,#8]\n1: ldr x0,[sp,#8]", true},
      {"loop_copy", "mov x8,x0\nmov w9,#2\n1: mov x0,x8\nsubs w9,w9,#1\nb.ne 1b", true},
      {"loop_kill", "mov x8,x0\nmov w9,#2\n1: mov x0,x8\nmov x8,#7\nsubs w9,w9,#1\nb.ne 1b", false},
  };
  std::ofstream out("local.S");
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out << ".text\n";
  auto emit = [&](const string& name, const string& body) {
    out << ".global " << name << "\n.type " << name << ",%function\n" << name << ":\n"
        << body << "\n.size " << name << ",.-" << name << '\n';
  };
  emit("producer", "ldr x0,[x0]\nret");
  const string save = "str x30,[sp,#-32]!\nbl ";
  const string restore = "\nldr x30,[sp],#32\nret";
  Json expected = Json::array();
  for (std::size_t i = 0; i < std::size(paths); ++i) {
    const auto& path = paths[i];
    emit(path.name, save + "producer\n" + path.body + restore);
    emit(string("read_") + path.name,
         save + path.name + "\nldr w0,[x0,#" + std::to_string(i * 4) + "]" + restore);
    if (path.forwarded) expected.push_back(i * 4);
  }
  const auto forwarded = expected.size();
  emit("other_producer", "ldr x0,[x0,#8]\nret");
  emit("two_tails", "cbz x1,1f\nb producer\n1: add x0,x0,#8\nb producer");
  emit("mixed_tails", "cbz x1,1f\nb producer\n1: b other_producer");
  emit("two_returns", "cbz x1,1f\n" + save + "producer" + restore +
                      "\n1: " + save + "producer" + restore);
  emit("read_tails", save + "two_tails\nldr w0,[x0,#48]" + restore);
  emit("read_mixed", save + "mixed_tails\nldr w0,[x0,#52]" + restore);
  emit("read_returns", save + "two_returns\nldr w0,[x0,#56]" + restore);
  const string split = "str x30,[sp,#-32]!\ncbz x1,1f\nbl producer\n";
  emit("joined", split + "b 2f\n1: bl producer\n2: mov x8,x0\nmov x0,x8" + restore);
  emit("joined_slot", split + "str x0,[sp,#8]\nb 2f\n1: bl producer\nstr x0,[sp,#8]\n"
                       "2: ldr x0,[sp,#8]" + restore);
  emit("joined_bad", split + "b 2f\n1: bl other_producer\n2: mov x8,x0\nmov x0,x8" + restore);
  emit("read_joined", save + "joined\nldr w0,[x0,#72]" + restore);
  emit("read_joined_slot", save + "joined_slot\nldr w0,[x0,#76]" + restore);
  emit("read_joined_bad", save + "joined_bad\nldr w0,[x0,#80]" + restore);
  const string backedge = split + "b 2f\n1: bl producer\n2: mov x8,x0\nmov w9,#2\n3: mov x0,x8\n";
  emit("joined_loop", backedge + "subs w9,w9,#1\nb.ne 3b" + restore);
  emit("revoked_loop", backedge + "mov x8,#5\nsubs w9,w9,#1\nb.ne 3b" + restore);
  emit("read_loop", save + "joined_loop\nldr w0,[x0,#84]" + restore);
  emit("read_revoked", save + "revoked_loop\nldr w0,[x0,#88]" + restore);
  expected.push_back(48);
  expected.push_back(56);
  emit("twice", save + "producer\nstr x0,[sp,#8]\nldr x8,[sp,#8]\nldr w2,[x8,#64]\n"
                "ldr x9,[sp,#8]\nldr w0,[x9,#68]" + restore);
  expected.push_back(64);
  expected.push_back(68);
  expected.push_back(72);
  expected.push_back(76);
  expected.push_back(84);
  const string spilled = split + "str x0,[sp,#8]\nb 2f\n1: bl ";
  emit("joined_reads", spilled + "producer\nstr x0,[sp,#8]\n2: ldr x8,[sp,#8]\n"
       "ldr w2,[x8,#92]\nldr x9,[sp,#8]\nldr w0,[x9,#96]" + restore);
  emit("mixed_reads", spilled + "other_producer\nstr x0,[sp,#8]\n2: ldr x8,[sp,#8]\n"
       "ldr w0,[x8,#100]" + restore);
  emit("partial_reads", spilled + "producer\nstr w0,[sp,#8]\n2: ldr x8,[sp,#8]\n"
       "ldr w0,[x8,#104]" + restore);
  expected.push_back(92);
  expected.push_back(96);
  emit("object_source", "ldr x0,[x0,#16]\nret");
  emit("private_step", "add x0,x0,#8\nret");
  const auto spill_result = save + "object_source\nadd x8,sp,#24\nstur x0,[x8,#-16]\nbl private_step\n";
  const auto consume = "ldr x8,[sp,#8]\nldr w0,[x8,#24]" + restore;
  emit("derived_result", spill_result + consume);
  emit("replaced_result", spill_result + "str xzr,[sp,#8]\n" + consume);
  out.close();
  LinkSample("producer");
  RunChecked({cli, "d", "--json", "sample", "-o", "origins"});
  const auto entries = Json::parse(Read("origins/manifest.json")).at("entries");
  std::map<string, std::size_t> ids;
  for (const auto& row : entries) {
    Require(row.contains("source"), row.dump());
    ids.emplace(row.at("symbol").get<string>(), ids.size());
  }
  const auto& twice = entries.at(ids.at("twice"));
  const auto& derived = entries.at(ids.at("derived_result"));
  Require(derived.value("reloaded_results", Json::array()) ==
              Json::array({{{"reload", 20}, {"call", 4}}}), derived.dump());
  const auto& replaced = entries.at(ids.at("replaced_result"));
  Require(!replaced.contains("reloaded_results"), replaced.dump());
  Require(twice.value("reloaded_results", Json::array()) ==
              Json::array({{{"reload", 12}, {"call", 4}}, {{"reload", 20}, {"call", 4}}}) &&
              twice.at("returned_addresses").size() == 1 &&
              twice.at("local_dereferences")[0].at("definition") == 12 &&
              twice.at("local_dereferences")[1].at("definition") == 20, twice.dump());
  const auto& producer = entries.at(ids.at("producer")).at("return_address_uses");
  Json fields = Json::array();
  for (const auto& member : producer.at("members")) fields.push_back(member.at("displacement"));
  const auto& joined = entries.at(ids.at("joined_reads"));
  Require(!joined.contains("reloaded_results") &&
          joined.value("joined_reloaded_results", Json::array()) ==
              Json::array({{{"reload", 28}, {"calls", Json::array({8, 20})}},
                           {{"reload", 36}, {"calls", Json::array({8, 20})}}}) &&
          joined.at("returned_addresses").size() == 2 &&
          joined.at("local_dereferences")[0].at("definition") == 28 &&
          joined.at("local_dereferences")[1].at("definition") == 36, joined.dump());
  for (const auto* name : {"mixed_reads", "partial_reads"}) {
    const auto& rejected = entries.at(ids.at(name));
    Require(!rejected.contains("reloaded_results") && !rejected.contains("joined_reloaded_results"),
            rejected.dump());
  }
  // Two mixed arms, two revoked loop inputs and two partial-slot paths.
  Require(fields == expected && producer.at("unclassified") == std::size(paths) - forwarded + 6 &&
              producer.at("sites").size() == forwarded + 13, producer.dump());
  Require(!entries.at(ids.at("joined_slot")).contains("reloaded_results"), producer.dump());
  Json tails = Json::array(), returns = Json::array();
  for (const auto& site : producer.at("sites")) {
    if (site.at("caller") == ids.at("two_tails") && site.value("tail", false))
      tails.push_back(site.at("definition"));
    if (site.at("caller") == ids.at("two_returns") && !site.value("tail", false) &&
        site.value("forwarded", false)) returns.push_back(site.at("definition"));
  }
  Require(tails == Json::array({4, 12}) && returns == Json::array({8, 24}) &&
              !entries.at(ids.at("other_producer")).contains("return_address_uses"), producer.dump());
  for (const auto& path : paths) {
    const auto& row = entries.at(ids.at(path.name));
    Require(row.contains("return_address_uses"), row.dump());
    bool found = false;
    for (const auto& site : producer.at("sites"))
      if (site.at("caller") == ids.at(path.name)) found = site.value("forwarded", false);
    Require(found == path.forwarded, row.dump());
  }
}

void CheckSourceLayouts(const Json& entries, const std::map<string, std::size_t>& targets) {
  auto row = [&](const char* name) -> const Json& { return entries.at(targets.at(name)); };
  auto member = [](unsigned offset, bool address) {
    Json item{{"displacement", offset}, {"bits", 64}, {"read", true}, {"write", false}};
    if (address) item["uses"]["address"] = true;
    return item;
  };
  auto field = [](unsigned offset, bool address) {
    Json item{{"base_register", 6}, {"displacement", offset}, {"bits", 64}, {"loads", 1}, {"stores", 0}};
    if (address) item["uses"]["address"] = true;
    return item;
  };
  auto check = [&](const char* name, unsigned base, unsigned displacement, const Json& members) {
    const auto& source = row(name);
    Json layout{{"base_register", base}, {"displacement", displacement},
                {"through_call", displacement != 0}, {"members", members}};
    Require(source.at("parameter_layouts") == Json::array({layout}) &&
                !source.contains("element_layouts"), source.dump());
  };

  const auto one = Json::array({member(0, true)});
  const auto pair = Json::array({member(0, false), member(8, true)});
  check("field_tail", 6, 0, Json::array({member(8, true)}));
  check("repeated", 6, 0, Json::array({member(8, true)}));
  check("two_sites", 6, 0, one);
  check("two_slots", 6, 0, one);
  check("nested_pointer", 7, 0, one);
  check("loaded_container", 7, 0, one);
  check("index_caller", 6, 0, one);
  check("element_caller", 7, 0, one);
  check("container", 6, 0, pair);
  check("inner_container", 4, 16, pair);
  check("outer_container", 0, 24, pair);
  const auto& container = row("container");
  Require(container.at("address_fields") == Json::array({field(0, false), field(8, true)}),
          container.dump());
  // A callee uses the same field as a pointer. That evidence belongs to
  // the merged layout, never to the caller's independent physical read.
  const auto& observer = row("local_observer");
  Require(observer.at("parameter_layouts") == Json::array({
              {{"base_register", 6}, {"displacement", 0}, {"through_call", true},
               {"combined", true}, {"members", pair}}}) &&
              observer.at("address_fields") == Json::array({field(8, false)}), observer.dump());
  const auto& array = row("container_array");
  Require(array.at("element_layouts") == Json::array({
              {{"base_register", 0}, {"stride_bytes", 16}, {"members", pair}}}) &&
              !array.contains("parameter_layouts"), array.dump());
  const auto& table = row("pointer_table");
  Require(table.at("parameter_layouts") == Json::array({
              {{"base_register", 6}, {"displacement", 0}, {"through_call", false},
               {"index_register", 4}, {"index_bits", 32}, {"sign_extend", true},
               {"subtract", false}, {"stride_bytes", 8}, {"members", one}}}), table.dump());

  // Local record events are never inherited, or invented for one interval.
  for (const auto* name : {"field_tail", "repeated", "two_sites", "index_caller", "element_caller",
                           "inner_container", "outer_container", "pointer_table", "container_array",
                           "known_spill", "checked_spill", "two_slots", "two_reloads", "nested_pointer",
                           "loaded_container", "split_slots", "rewritten_slot", "overlapping_sites",
                           "mixed_sites"}) {
    const auto& source = row(name);
    Require(!source.contains("address_fields") && !source.contains("field_extensions") &&
                !source.contains("field_updates"), source.dump());
  }
  const auto& checked = row("checked_spill");
  Require(!checked.contains("parameter_layouts") && !checked.contains("element_layouts") &&
              !checked.at("checked_return").contains("parameter_layouts") &&
              !checked.at("checked_return").contains("address_fields"), checked.dump());
  // The external byte store can replace the spilled pointer. The reader's
  // signed load at the same offset belongs only to the reloaded value.
  // A W reload through X6 likewise cannot forward the reader's X3 base.
  auto check_observations = [&](const Json& entry, unsigned base, unsigned offset,
                                unsigned bits, bool read) {
    const auto& body = entry.at("checked_return");
    const auto& observations = body.at("observations");
    Require(observations.at("diagnostic_only") == true &&
                !observations.contains("forwarded_address_inputs") &&
                !observations.contains("address_arguments") && !observations.contains("address_steps") &&
                !observations.contains("element_layouts") && !observations.contains("address_fields") &&
                !observations.contains("local_address_uses") && !observations.contains("local_dereferences"),
            entry.dump());
    const Json address{{"register", base}, {"read", read}, {"write", true}, {"indexed", false}};
    const Json access{{"displacement", offset}, {"bits", bits}, {"read", read}, {"write", true}};
    const Json layout{{"base_register", base}, {"displacement", 0}, {"through_call", false},
                      {"members", Json::array({access})}};
    Require(observations.at("address_inputs") == Json::array({address}) &&
                observations.at("parameter_layouts") == Json::array({layout}), entry.dump());
    const Json inputs = Json::array({{{"register", 1}, {"bits", 32}, {"aliases_state_slot", false}},
                                     {{"register", base}, {"bits", 64}, {"aliases_state_slot", false}}});
    const Json signature{{"inputs", inputs}, {"result_register", 0}, {"result_bits", 64}};
    Require(observations.at("body_interface") == signature, entry.dump());
    Require(!entry.contains("observations"), entry.dump());
    for (const auto* key : {"address_inputs", "forwarded_address_inputs",
                            "parameter_layouts", "element_layouts", "address_fields", "body_interface",
                            "stateful_interface", "scalar_projection", "address_arguments", "address_steps"})
      Require(!entry.contains(key) && !body.contains(key), entry.dump());
  };
  check_observations(checked, 3, 4, 8, false);
  check_observations(row("checked_word"), 6, 0, 32, true);
  const auto& known = row("known_spill");
  Require(known.at("parameter_layouts") == Json::array({
              {{"base_register", 3}, {"displacement", 0}, {"through_call", true},
               {"members", row("signed_byte").at("parameter_layouts").at(0).at("members")}}}),
          known.dump());

  check("truncated", 6, 0, Json::array({member(0, false)}));
  check("by_reference", 6, 0, Json::array({member(0, false), member(8, false)}));
  const auto& reference = row("by_reference");
  const auto& calls = reference.at("stateful_calls");
  Require(reference.at("address_fields") == Json::array({field(0, false), field(8, false)}) &&
              calls.size() == 1 && calls.at(0).at("target") == targets.at("accumulate") &&
              calls.at(0).at("inputs") == Json::array({
                  {{"register", 0}, {"bits", 64}, {"aliases_state_slot", true}},
                  {{"register", 1}, {"bits", 64}, {"aliases_state_slot", false}},
                  {{"register", 2}, {"bits", 64}, {"aliases_state_slot", true}}}), reference.dump());
  for (const auto* name : {"extended", "writeback", "different_paths"}) {
    const auto& source = row(name);
    for (const auto& layout : source.value("parameter_layouts", Json::array()))
      for (const auto& item : layout.at("members"))
        Require(!item.contains("uses") || !item.at("uses").contains("address"), source.dump());
  }
}

string AddressName(unsigned definition, const Json& returns) {
  const auto number = std::to_string(definition / 4 + 1);
  for (const auto& result : returns)
    if (result.at("definition") == definition) return "returned_address" + number;
  return "loaded_address" + number;
}

// All the record consumers in this fixture take only address arguments.
// Group operands by instruction so two slots cannot pass as two calls.
string FieldType(const Json& member) {
  return member.contains("uses") && member.at("uses").value("address", false)
             ? "GuestAddressField" : "GuestField<" + member.at("bits").dump() + ">";
}

void CheckConsumption(const Json& layout, const Json& uses, const Json& returns, string code,
                      const string& load_expression) {
  std::erase_if(code, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
  auto id = [](const Json& offset) { return std::to_string(offset.get<unsigned>() / 4 + 1); };
  const auto& definitions = layout.at("definitions");
  const string type = "CallRecord" + id(definitions.at(0));
  const string declaration = "struct" + type + "{";
  auto pos = code.find(declaration);
  Require(pos != string::npos && pos == code.rfind(declaration), code);
  const auto first_view = code.find("const" + type + "pointee", pos);
  for (const auto& member : layout.at("members")) {
    const auto field = FieldType(member) + "field_" +
                       member.at("displacement").dump() + "{";
    pos = code.find(field, pos);
    Require(pos < first_view && first_view != string::npos, code);
  }
  for (const auto& definition : definitions) {
    const auto number = id(definition);
    const auto address = AddressName(definition.get<unsigned>(), returns);
    const auto load = code.find("constu64" + address + "=" + load_expression, pos);
    const string view = "const" + type + "pointee" + number + "{" + address + "};";
    pos = code.find(view, load);
    Require(load < pos && pos != string::npos && pos == code.rfind(view), code);
  }
  const auto& arguments = layout.at("arguments");
  for (std::size_t i = 0; i < arguments.size();) {
    const auto& first = uses.at(arguments.at(i).get<std::size_t>());
    string call = std::to_string(first.at("target").get<std::size_t>()) + "(s";
    while (i < arguments.size()) {
      const auto& use = uses.at(arguments.at(i).get<std::size_t>());
      if (use.at("offset") != first.at("offset")) break;
      call += ",pointee" + id(use.at("definition")) + ".address";
      ++i;
    }
    call += ")";
    auto invoke = code.find("read_" + call, pos);
    if (invoke == string::npos) invoke = code.find("effect_" + call, pos);
    Require(invoke != string::npos, code);
    pos = invoke + call.size();
  }
}

void CheckReturnView(std::size_t target, const Json* summary, string code) {
  // Slice documentation can precede the alias. Compare the declarations themselves.
  for (auto at = code.find("//"); at != string::npos; at = code.find("//", at))
    code.erase(at, code.find('\n', at) - at);
  std::erase_if(code, [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; });
  const auto id = std::to_string(target);
  const auto entry = "function_" + id;
  const auto original = "void" + entry + "(RegisterState&s){";
  const auto adapter = code.find(original);
  if (summary)
    Require(adapter != string::npos && adapter == code.rfind(original), code);
  if (!summary || !summary->contains("members")) {
    Require(code.find("ReturnView") == string::npos && code.find("ReturnArray") == string::npos &&
                code.find("ReturnSlices") == string::npos && code.find("ReturnHeader") == string::npos &&
                code.find("_view(RegisterState&") == string::npos, code);
    return;
  }

  // Use the independent expected members, including translated callee offsets.
  const bool array = summary->at("layout") == "array";
  const auto view = "ReturnView" + id;
  const bool sliced = summary->contains("outer_stride_bytes");
  const auto inner = "ReturnArray" + id;
  const auto result = sliced ? "ReturnSlices" + id : (array ? inner : view);
  const auto record = code.find("struct" + view + "{");
  const auto wrapper = "[[nodiscard]]" + result + entry + "_view(RegisterState&s){";
  const auto start = code.find(wrapper);
  Require(adapter < record && record < start && start != string::npos &&
              record == code.rfind("struct" + view + "{") &&
              code.find("abcd/native/guest_field.h") < record, code);
  auto declaration = [](const string& type, const Json& members) {
    string text = "struct" + type + "{u64address;";
    for (const auto& member : members) {
      const auto offset = member.at("displacement").dump();
      text += "abcd::native::" + FieldType(member) + "field_" + offset +
              "{address" + (offset == "0" ? "" : "+" + offset + "ull") + "};";
    }
    return text + "};";
  };
  auto stride = [&](const char* key) {
    const auto bytes = summary->at(key).get<std::uint64_t>();
    return std::to_string(bytes) + (bytes > INT64_MAX ? "ull" : "");
  };
  string expected = declaration(view, summary->at("members"));
  auto first_record = record;
  if (summary->contains("pointees")) {
    unsigned id = 0;
    for (const auto& link : summary->at("pointees")) {
      const auto child = view + "Child" + std::to_string(++id);
      const auto field = expected.find("GuestAddressFieldfield_" + link.at("offset").dump() + "{");
      Require(field != string::npos && link.at("parent") == 0, code);
      expected.replace(field, string("GuestAddressField").size(), "GuestPointerField<" + child + ">");
      const bool indexed = link.contains("stride_bytes");
      const auto element = indexed ? child + "Element" : child;
      if (indexed)
        expected = "using" + child + "=abcd::native::RecordArray<" + link.at("stride_bytes").dump() +
                   "," + element + ">;" + expected;
      expected = declaration(element, link.at("members")) + expected;
      first_record = code.find("struct" + element + "{");
    }
  }
  Require(adapter < first_record && first_record == code.find("structReturnView"), code);
  const auto header = "ReturnHeader" + id;
  if (array) {
    Require(code.find("abcd/native/address_array.h") < record, code);
    const bool prefix = summary->contains("prefix");
    if (prefix) expected += declaration(header, summary->at("prefix"));
    expected += "using" + inner + "=abcd::native::RecordArray<" + stride("stride_bytes") + "," + view;
    if (prefix || summary->contains("displacement"))
      expected += "," + std::to_string(summary->value("displacement", 0LL));
    if (prefix) expected += "," + header;
    expected += ">;";
  }
  if (sliced)
    expected += "using" + result + "=abcd::native::AddressArray<" +
                stride("outer_stride_bytes") + "," + inner + ">;";

  // Exact suffix excludes per-function subscript bodies, extra members and
  // memory requests. The wrapper must invoke the original adapter just once.
  expected += wrapper + entry + "(s);return{s.x0};}";
  Require(code.compare(first_record, string::npos, expected) == 0, code);
}

void ExecuteNestedView(const string& compiler, const string& code, std::size_t target) {
  const auto include = std::filesystem::canonical(__FILE__).parent_path().parent_path().parent_path() / "include";
  std::ofstream out("nested.cc");
  out << R"cpp(
#include <cstdint>
#include <cstdlib>
using u64 = std::uint64_t;
struct RegisterState {
  u64 x0 = 8;
  unsigned reads = 0;
  template<unsigned Bits> u64 load_le(u64 address, bool stack, bool tagged) {
    if (stack || !tagged) std::abort();
    switch (++reads) {
      case 1: if (Bits == 64 && address == 8) return 128; break;
      case 2: if (Bits == 64 && address == 152) return 256; break;
      case 3: if (Bits == 32 && address == 260) return 42; break;
      case 4: if (Bits == 64 && address == 160) return 512; break;
      case 5: if (Bits == 32 && address == 508) return 71; break;
    }
    std::abort();
  }
};
)cpp" << code << "\nint main() {\n  RegisterState s;\n  const auto root = function_" << target << R"cpp(_view(s);
  if (s.reads != 1 || s.x0 != 128) return 1;
  const auto child = root.field_24.load_view_le(s);
  if (s.reads != 2 || child.address != 256) return 2;
  if (child.field_4.load_le(s) != 42 || s.reads != 3) return 3;
  const auto array = root.field_32.load_view_le(s);
  const auto item = array[UINT64_MAX];
  if (s.reads != 4 || item.address != 508) return 4;
  return item.field_0.load_le(s) == 71 && s.reads == 5 ? 0 : 5;
}
)cpp";
  out.close();
  Require(out.good(), "writing nested view probe");
  RunChecked({"ccache", compiler, "-std=c++20", "-I", include.string(), "-c", "nested.cc", "-o", "nested.o"});
  RunChecked({compiler, "nested.o", "-o", "nested"});
  RunChecked({"./nested"});
}

void CheckExport(const string& cli, const string& compiler) {
  const auto report = Json::parse(RunChecked({cli, "d", "--json", "sample", "-o", "out"}));
  const auto entries = Json::parse(Read("out/manifest.json")).at("entries");
  Require(entries.size() == std::size(examples) && report.at("written") == entries.size() - 2 &&
              report.at("refused") == 2 && report.at("checked_returns") == 2, report.dump());
  std::map<string, std::size_t> targets;
  for (const auto& row : entries)
    Require(targets.emplace(row.at("symbol").get<string>(), targets.size()).second, row.dump());
  CheckSourceLayouts(entries, targets);

  auto result = [&](unsigned definition, const char* producer) -> Json {
    return {{"definition", definition}, {"target", targets.at(producer)}, {"result_register", 0}};
  };
  const std::map<string, Json> returned{
      {"use_relay", Json::array({result(4, "relay")})},
      {"use_overwritten", Json::array({result(4, "relay_overwritten")})},
      {"use_adjusted", Json::array({result(4, "result_arithmetic")})},
      {"returned_nested", Json::array({result(4, "fetch_pointer")})},
      {"returned_vector", Json::array({result(4, "fetch_pointer")})},
      {"returned_fields", Json::array({result(4, "fetch_pointer")})},
      {"returned_index", Json::array({result(4, "advance_pointer")})},
      {"returned_forward", Json::array({result(4, "fetch_pointer")})},
      {"returned_twice", Json::array({result(4, "advance_pointer"), result(8, "fetch_pointer")})},
      {"returned_shifted", Json::array({result(4, "fetch_pointer")})},
      {"array_word", Json::array({result(4, "array_base")})},
      {"array_signed", Json::array({result(4, "array_base")})},
      {"returned_table", Json::array({result(4, "table_base")})},
      {"returned_member", Json::array({result(4, "member_base")})},
      {"returned_offset", Json::array({result(4, "offset_base")})},
      {"returned_header", Json::array({result(4, "header_base")})},
      {"header_count", Json::array({result(4, "header_base")})},
      {"returned_double", Json::array({result(4, "double_base")})},
      {"returned_slices", Json::array({result(4, "slice_base")})},
      {"slice_count", Json::array({result(4, "slice_base")})},
      {"mixed_single", Json::array({result(4, "mixed_base")})},
      {"mixed_double", Json::array({result(4, "mixed_base")})},
  };
  auto use = [&](unsigned definition, unsigned offset, const char* target, unsigned slot,
                 bool elements = false) -> Json {
    return {{"definition", definition}, {"offset", offset}, {"target", targets.at(target)},
            {"argument_register", slot}, {"elements", elements}};
  };
  auto slice = [](Json argument) {
    argument.update({{"index_offset", 12}, {"index_register", 4}, {"index_bits", 32},
                     {"index_role", "physical"}, {"sign_extend", false}, {"subtract", false},
                     {"stride_bytes", 16}});
    return argument;
  };
  const auto double_index = slice(use(4, 24, "indexed", 3));
  const std::map<string, Json> expected{
      {"returned_forward", Json::array({use(4, 12, "record_reader", 3)})},
      {"returned_twice", Json::array({use(4, 8, "fetch_pointer", 0)})},
      {"returned_shifted", Json::array({use(4, 16, "inner_container", 4)})},
      {"returned_table", Json::array({use(4, 28, "elements", 6, true)})},
      {"returned_member", Json::array({use(4, 20, "indexed_member", 3)})},
      {"returned_offset", Json::array({use(4, 24, "offset_elements", 7, true)})},
      {"returned_header", Json::array({use(4, 24, "header_elements", 7, true)})},
      {"returned_double", Json::array({double_index})},
      {"returned_slices", Json::array({slice(use(4, 28, "header_elements", 7, true))})},
      {"mixed_single", Json::array({use(4, 20, "indexed", 3)})},
      {"mixed_double", Json::array({double_index})},
      {"field_tail", Json::array({use(0, 4, "signed_byte", 3)})},
      {"two_sites", Json::array({use(4, 12, "signed_byte", 3), use(4, 20, "unsigned_half", 1)})},
      {"nested_pointer", Json::array({use(4, 8, "record_reader", 3)})},
      {"loaded_container", Json::array({use(0, 4, "inner_container", 4)})},
      {"two_slots", Json::array({use(0, 8, "pair_reader", 1), use(0, 8, "pair_reader", 3)})},
      {"split_slots", Json::array({use(0, 8, "pair_reader", 1), use(4, 8, "pair_reader", 3)})},
      {"two_reloads", Json::array({use(12, 24, "pair_reader", 1), use(16, 24, "pair_reader", 3)})},
      {"rewritten_slot", Json::array({use(12, 28, "pair_reader", 1), use(20, 28, "pair_reader", 3)})},
      {"overlapping_sites", Json::array({use(4, 12, "signed_byte", 3), use(4, 20, "unsigned_half", 1),
                                         use(4, 28, "record_reader", 3)})},
      {"mixed_sites", Json::array({use(4, 12, "signed_byte", 3), use(4, 20, "unsigned_half", 1),
                                   use(4, 32, "indexed", 3)})},
      {"index_caller", Json::array({use(0, 12, "indexed", 3)})},
      {"element_caller", Json::array({use(0, 4, "elements", 6, true)})},
      {"container", Json::array({use(4, 8, "signed_byte", 3)})},
      {"repeated", Json::array({use(4, 8, "signed_byte", 3)})},
      {"pointer_table", Json::array({use(0, 4, "signed_byte", 3)})},
      {"checked_spill", Json::array({use(12, 16, "signed_byte", 3)})},
  };
  auto field = [](unsigned offset, unsigned bits, const char* use = nullptr) {
    Json member{{"displacement", offset}, {"bits", bits}, {"read", true}, {"write", false}};
    if (use) member["uses"][use] = true;
    return member;
  };
  const auto narrow = Json::array({field(4, 8, "sign_to_64"), field(6, 16, "zero_to_32")});
  const auto record = Json::array({field(4, 32), field(8, 64)});
  const auto pair = Json::array({field(0, 32), field(8, 64)});
  auto site = [](unsigned definition, unsigned offset, Json member) {
    member["definition"] = definition;
    member["offset"] = offset;
    return member;
  };
  auto indexed_word = site(4, 12, field(0, 32));
  indexed_word.update({{"index_register", 2}, {"index_bits", 32}, {"index_role", "physical"},
                       {"sign_extend", true}, {"subtract", false}, {"stride_bytes", 4}});
  auto signed_word = indexed_word;
  auto vector_item = indexed_word;
  vector_item["definition"] = 8;
  vector_item["offset"] = 16;
  signed_word["uses"]["sign_to_64"] = true;
  const std::map<string, Json> sites{
      {"use_relay", Json::array({site(4, 8, field(40, 32))})},
      {"use_overwritten", Json::array({site(4, 8, field(56, 32))})},
      {"use_adjusted", Json::array({site(4, 8, field(48, 32))})},
      {"returned_nested", Json::array({site(4, 8, field(24, 64, "address")), site(8, 12, field(4, 32))})},
      {"returned_vector", Json::array({site(4, 8, field(32, 64, "address")), vector_item})},
      {"nested_pointer", Json::array({site(0, 4, field(8, 64, "address"))})},
      {"returned_fields", Json::array({site(4, 8, field(0, 32)), site(4, 12, field(8, 64))})},
      {"header_count", Json::array({site(4, 8, field(0, 32))})},
      {"slice_count", Json::array({slice(site(4, 16, field(0, 32)))})},
      {"returned_index", Json::array({indexed_word})},
      {"array_word", Json::array({indexed_word})},
      {"array_signed", Json::array({signed_word})},
      {"returned_twice", Json::array({site(8, 12, field(0, 32))})},
  };
  const auto translated = Json::array({field(16, 64), field(24, 64, "address")});
  const std::map<string, Json> records{
      {"returned_forward", {{"definitions", {4}}, {"arguments", {0}}, {"members", record}}},
      {"returned_shifted", {{"definitions", {4}}, {"arguments", {0}}, {"members", translated}}},
      {"two_sites", {{"definitions", {4}}, {"arguments", {0, 1}}, {"members", narrow}}},
      {"nested_pointer", {{"definitions", {4}}, {"arguments", {0}}, {"members", record}}},
      {"loaded_container", {{"definitions", {0}}, {"arguments", {0}}, {"members", translated}}},
      {"two_slots", {{"definitions", {0}}, {"arguments", {0, 1}}, {"members", pair}}},
      {"two_reloads", {{"definitions", {12, 16}}, {"arguments", {0, 1}}, {"members", pair}, {"store", 8}}},
  };

  // Count BL sites from the assembly above, independently of the exported
  // caller facts. Neither branch of result_join proves an address origin.
  auto observation = [&](const char* caller, unsigned definition) -> Json {
    return {{"caller", targets.at(caller)}, {"definition", definition}, {"result_register", 0}};
  };
  const auto fixed = Json::array({field(0, 32), field(4, 32), field(8, 64), field(16, 64),
                                  field(24, 64, "address"), field(32, 64, "address"), field(40, 32)});
  auto tail_site = observation("tail_fetch", 0);
  tail_site["tail"] = tail_site["forwarded"] = true;
  auto relay_site = observation("relay", 4);
  relay_site["forwarded"] = true;
  auto half = field(6, 16, "zero_to_32");
  half["uses"]["sign_to_64"] = true;
  const auto prefix = Json::array({field(4, 32)});
  const std::map<string, Json> summaries{
      {"relay", {{"sites", Json::array({observation("use_relay", 4)})}, {"unclassified", 0},
                 {"layout", "fixed"}, {"stride_bytes", 0}, {"members", Json::array({field(40, 32)})}}},
      {"relay_overwritten", {{"sites", Json::array({observation("use_overwritten", 4)})}, {"unclassified", 0},
                             {"layout", "fixed"}, {"stride_bytes", 0}, {"members", Json::array({field(56, 32)})}}},
      {"tail_fetch", {{"sites", Json::array({relay_site})}, {"unclassified", 1},
                      {"layout", "fixed"}, {"stride_bytes", 0}, {"members", Json::array({field(40, 32)})}}},
      {"result_arithmetic", {{"sites", Json::array({observation("use_adjusted", 4)})}, {"unclassified", 0},
                             {"layout", "fixed"}, {"stride_bytes", 0}, {"members", Json::array({field(48, 32)})}}},
      // The adjusted result's +48 access must not reach fetch_pointer.
      {"fetch_pointer",
       {{"sites", Json::array({observation("returned_fields", 4), observation("returned_forward", 4),
                               observation("returned_twice", 8), observation("returned_shifted", 4),
                               tail_site, observation("returned_nested", 4), observation("returned_vector", 4)})},
        {"pointees", Json::array({{{"parent", 0}, {"offset", 24}, {"members", Json::array({field(4, 32)})}},
                                  {{"parent", 0}, {"offset", 32}, {"stride_bytes", 4},
                                   {"members", Json::array({field(0, 32)})}}})},
        {"unclassified", 2}, {"layout", "fixed"}, {"stride_bytes", 0}, {"members", fixed}}},
      // An indexed word and a fixed pointer load cannot share a layout.
      {"advance_pointer",
       {{"sites", Json::array({observation("returned_index", 4), observation("returned_twice", 4)})},
        {"unclassified", 1}, {"layout", "incompatible"}}},
      {"array_base",
       {{"sites", Json::array({observation("array_word", 4), observation("array_signed", 4)})},
        {"unclassified", 1}, {"layout", "array"}, {"stride_bytes", 4},
        {"members", Json::array({field(0, 32, "sign_to_64")})}}},
      {"table_base",
       {{"sites", Json::array({observation("returned_table", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"stride_bytes", 16},
        {"members", Json::array({half})}}},
      {"member_base",
       {{"sites", Json::array({observation("returned_member", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"stride_bytes", 16},
        {"members", Json::array({field(14, 16, "zero_to_32")})}}},
      {"offset_base",
       {{"sites", Json::array({observation("returned_offset", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"stride_bytes", 16},
        {"displacement", 24}, {"members", Json::array({half})}}},
      {"header_base",
       {{"sites", Json::array({observation("returned_header", 4), observation("header_count", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"stride_bytes", 16},
        {"displacement", 8}, {"prefix", Json::array({field(0, 32), field(4, 32)})},
        {"members", Json::array({half})}}},
      {"double_base",
       {{"sites", Json::array({observation("returned_double", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"outer_stride_bytes", 16}, {"stride_bytes", 2},
        {"members", Json::array({field(0, 16, "sign_to_64")})}}},
      {"slice_base",
       {{"sites", Json::array({observation("returned_slices", 4), observation("slice_count", 4)})},
        {"unclassified", 0}, {"layout", "array"}, {"outer_stride_bytes", 16}, {"stride_bytes", 16},
        {"displacement", 8}, {"prefix", Json::array({field(0, 32), field(4, 32)})},
        {"members", Json::array({half})}}},
      {"mixed_base",
       {{"sites", Json::array({observation("mixed_single", 4), observation("mixed_double", 4)})},
        {"unclassified", 0}, {"layout", "incompatible"}}},
  };
  const Json no_returns = Json::array();
  for (const auto& example : examples) {
    const string name = example.name;
    const auto& row = entries.at(targets.at(name));
    const auto summary = summaries.find(name);
    if (summary != summaries.end())
      Require(row.value("return_address_uses", Json::object()) == summary->second, row.dump());
    else
      Require(!row.contains("return_address_uses"), row.dump());
    const bool checked = name == "checked_spill" || name == "checked_word";
    Require(row.contains("checked_return") == checked && row.contains("source") != checked, row.dump());
    if (checked)
      Require(row.at("refused") == "link_register_modified" && !row.contains("local_address_uses"),
              row.dump());
    const auto& body = checked ? row.at("checked_return") : row;
    const auto path = body.at(checked ? "path" : "source").get<string>();
    const auto text = Read(std::filesystem::path("out") / path);
    CheckReturnView(targets.at(name), summary == summaries.end() ? nullptr : &summary->second, text);
    if (name == "fetch_pointer") ExecuteNestedView(compiler, text, targets.at(name));
    const auto producer = returned.find(name);
    const auto& returns = producer == returned.end() ? no_returns : producer->second;
    if (returns.empty()) {
      Require(!body.contains("returned_addresses") && text.find("returned_address") == string::npos,
              body.dump() + text);
    } else {
      Require(body.value("returned_addresses", Json::array()) == returns &&
                  (name == "returned_nested" || name == "returned_vector" ||
                   text.find("loaded_address") == string::npos), body.dump() + text);
      std::size_t pos = 0;
      for (const auto& item : returns) {
        const auto target = item.at("target").get<std::size_t>();
        const auto local = AddressName(item.at("definition").get<unsigned>(), returns);
        const auto declaration = "const u64 " + local + " = ";
        const string helper = target == targets.at("fetch_pointer") ? "read_" :
                              name == "use_relay" || name == "use_adjusted" || name == "use_overwritten"
                                  ? "effect_" : "scalar_";
        pos = text.find(declaration + helper + std::to_string(target) + "(", pos);
        Require(pos != string::npos && pos == text.rfind(declaration) &&
                    text.find(local, pos + declaration.size()) != string::npos, text);
      }
    }
    if (const auto it = sites.find(name); it != sites.end())
      Require(body.at("local_dereferences") == it->second, body.dump());
    else
      Require(!body.contains("local_dereferences"), body.dump());
    if (name == "returned_vector") {
      const Json slot{{"definition", 4}, {"stride_bytes", 0},
                      {"members", Json::array({field(32, 64, "address")})}};
      const Json items{{"definition", 8}, {"stride_bytes", 4},
                       {"members", Json::array({field(0, 32)})}};
      Require(body.at("pointee_layouts") == Json::array({slot, items}), body.dump());
      const auto view = text.find("GuestAddressField cell2{returned_address2 + 32ull};");
      const auto load = text.find("loaded_address3 = cell2.load_le(s);");
      const auto array = text.find("GuestArray<32> elements3{loaded_address3};");
      Require(view < load && load < array && array < text.find("elements3[") &&
                  text.find("elements3[") != string::npos, text);
    } else if (name == "returned_nested") {
      const Json layout{{"definition", 4}, {"stride_bytes", 0},
                        {"members", Json::array({field(24, 64, "address")})}};
      Require(body.at("pointee_layouts") == Json::array({layout}), body.dump());
      const auto view = text.find("GuestAddressField cell2{returned_address2 + 24ull};");
      const auto load = text.find("loaded_address3 = cell2.load_le(s);");
      Require(view < load && load != string::npos, text);
    } else if (name == "nested_pointer") {
      const Json layout{{"definition", 0}, {"stride_bytes", 0},
                        {"members", Json::array({field(8, 64, "address")})}};
      Require(body.at("pointee_layouts") == Json::array({layout}), body.dump());
      const auto view = text.find("GuestAddressField cell1{loaded_address1 + 8ull};");
      const auto load = text.find("loaded_address2 = cell1.load_le(s);");
      Require(view < load && load != string::npos, text);
    } else if (name == "slice_count") {
      const Json layout{{"definition", 4}, {"stride_bytes", 16},
                        {"members", Json::array({field(0, 32)})}};
      Require(body.at("pointee_layouts") == Json::array({layout}), body.dump());
      const auto view = text.find("AddressArray<16, abcd::native::GuestField<32>> elements2{returned_address2};");
      const auto select = text.find("const auto item4 = elements2[");
      const auto read = text.find("item4.load_le(s)");
      Require(view < select && select < read && read != string::npos &&
                  text.find("GuestArray<") == string::npos, text);
    } else if (name == "returned_fields" || name == "returned_index" || name == "array_word" ||
        name == "array_signed") {
      const bool array = name != "returned_fields";
      const auto member = field(0, 32, name == "array_signed" ? "sign_to_64" : nullptr);
      const Json layout{{"definition", 4}, {"stride_bytes", array ? 4 : 0},
                        {"members", array ? Json::array({member}) : pair}};
      Require(body.at("pointee_layouts") == Json::array({layout}), body.dump());
      if (array) {
        const auto view = text.find("GuestArray<32> elements2{returned_address2};");
        const auto index = text.find("elements2[");
        const auto load = text.find(name == "array_signed" ? "].load_signed_le<64>(s)" : "].load_le(s)");
        Require(view < index && index < load && load != string::npos &&
                    index == text.rfind("elements2["), text);
      } else {
        const auto view = text.find("pointee2{{returned_address2}, {returned_address2 + 8ull}};");
        const auto first = text.find("pointee2.field_0.load_le(s)");
        const auto last = text.find("pointee2.field_8.load_le(s)");
        Require(view < first && first < last && last != string::npos, text);
      }
    } else {
      Require(!body.contains("pointee_layouts"), body.dump());
    }
    Require(!body.contains("reloaded_pointee_layouts"), body.dump());
    if (const auto it = records.find(name); it != records.end()) {
      Require(body.value("call_pointee_layouts", Json::array()) == Json::array({it->second}), body.dump());
      const string load = name == "two_reloads" ? "stack_16.load_le(s);" :
                          name == "nested_pointer" ? "cell1.load_le(s);" :
                          name == "loaded_container" ? "field7.load_le(s);" :
                          name == "two_slots" || name == "two_sites" ? "field6.load_le(s);" : "";
      CheckConsumption(it->second, expected.at(name), returns, text, load);
    } else {
      Require(!body.contains("call_pointee_layouts") && text.find("CallRecord") == string::npos,
              body.dump() + text);
    }
    const auto found = expected.find(name);
    if (found == expected.end()) {
      if (name == "returned_vector") {
        Require(!body.contains("local_address_uses") && text.find("].load_le(s)") != string::npos, text);
        continue;
      }
      const bool nested = name == "returned_nested";
      Require(!body.contains("local_address_uses") &&
                  (nested ? text.find("s.load_le<32>(loaded_address3 + 4ull, false, true)") != string::npos
                          : text.find("loaded_address") == string::npos),
              row.dump() + text);
      continue;
    }
    Require(body.at("local_address_uses") == found->second, row.dump());
    if (name == "returned_forward" || name == "returned_shifted") {
      // X0 at the first call still denotes the entry pointer. Its result
      // supplies the next call's address, never a second entry projection.
      const auto& args = body.at("address_arguments");
      const auto& steps = body.at("address_steps");
      const auto& layouts = body.at("argument_layouts");
      Require(args.size() == 1 && args[0].at("offset") == 4 &&
              args[0].at("argument_register") == 0 && args[0].at("base_register") == 0 &&
              args[0].at("displacement") == 0 && steps.size() == 1 && layouts.size() == 1 &&
              steps[0].at("argument_index") == 0 && layouts[0].at("argument_index") == 0 &&
              steps[0].at("target") == targets.at("fetch_pointer") &&
              layouts[0].at("target") == targets.at("fetch_pointer"), row.dump());
    } else {
      Require(!body.contains("address_arguments") && !body.contains("argument_layouts") &&
              !body.contains("address_steps"), row.dump());
    }
    for (const auto& item : body.at("local_address_uses")) {
      const auto definition = item.at("definition").get<unsigned>();
      const auto local = AddressName(definition, returns);
      const auto declaration = "const u64 " + local + " = ";
      const auto where = text.find(declaration);
      Require(where != string::npos && where == text.rfind(declaration) &&
                  text.find(local, where + declaration.size()) != string::npos, text);

      // Resolve the compact reference exactly as a manifest consumer would.
      const auto id = item.at("target").get<std::size_t>();
      if (name == "container") {
        const auto first = text.find("record6.field_0.load_le(s)");
        const auto second = text.find(declaration + "record6.field_8.load_le(s);");
        Require(first < second && second == where && text.find("loaded_address1") == string::npos, text);
      }
      if (checked || name == "field_tail" || name == "container" || name == "pointer_table" ||
          name == "repeated") {
        const auto view = "pointee" + std::to_string(definition / 4 + 1);
        const auto construct = text.find("PointeeField<4, 8> " + view + "{" + local + "};", where);
        const auto call = text.find("read_" + std::to_string(id) + "(s, " + view + ".address)", where);
        Require(construct < call && call != string::npos, text);
      }
      const auto& target = entries.at(id);
      const auto table = item.at("elements").get<bool>() ? "element_layouts" : "parameter_layouts";
      const auto& layouts = target.at(table);
      if (target.at("symbol") == "pair_reader") {
        const auto index = item.at("argument_register") == 1 ? 0 : 1;
        Require(layouts.size() == 2 && layouts.at(index).at("base_register") == item.at("argument_register") &&
                    layouts.at(index).at("members") == Json::array({pair.at(index)}), target.dump());
        continue;
      }
      Require(layouts.size() == 1 && layouts.at(0).at("base_register") == item.at("argument_register"),
              target.dump());
      const auto& layout = layouts.at(0);
      if (target.at("symbol") == "fetch_pointer") {
        const auto invoke = "const u64 returned_address3 = read_" + std::to_string(id) +
                            "(s, pointee2.address);";
        Require(text.find("PointeeField<0, 64> pointee2{returned_address2};") < text.find(invoke), text);
        const auto load = text.find("s.load_le<32>(returned_address3,");
        Require(text.find(invoke) < load && load != string::npos, text);
        Require(layout.at("members") == Json::array({field(0, 64)}) &&
                    layout.at("displacement") == 0, layout.dump());
        continue;
      }
      if (target.at("symbol") == "record_reader") {
        Require(layout.at("members") == record && layout.at("displacement") == 0, layout.dump());
        continue;
      }
      if (target.at("symbol") == "inner_container") {
        // CheckSourceLayouts separately checks the unshifted child members.
        Require(layout.at("displacement") == 16, layout.dump());
        continue;
      }
      if (target.at("symbol") == "indexed_member") {
        Require(layout.at("displacement") == 8 && layout.at("index_register") == 2 &&
                    layout.at("index_bits") == 32 && !layout.at("sign_extend").get<bool>() &&
                    !layout.at("subtract").get<bool>() && layout.at("stride_bytes") == 16 &&
                    layout.at("members") == Json::array({field(6, 16, "zero_to_32")}), layout.dump());
        continue;
      }
      if (target.at("symbol") == "header_elements" || target.at("symbol") == "offset_elements") {
        const bool header = target.at("symbol") == "header_elements";
        Require(layout.at("displacement") == (header ? 8 : 24) &&
                    (header ? layout.at("prefix") == prefix : !layout.contains("prefix")) &&
                    layout.at("stride_bytes") == 16 && layout.at("members") == Json::array({half}),
                layout.dump());
        continue;
      }
      const bool byte = target.at("symbol") == "signed_byte";
      const bool indexed = target.at("symbol") == "indexed";
      const bool elements = target.at("symbol") == "elements";
      Json uses = Json::object();
      if (byte || indexed || elements) uses["sign_to_64"] = true;
      if (!byte && !indexed) uses["zero_to_32"] = true;
      const Json member{{"displacement", byte ? 4 : indexed ? 0 : 6}, {"bits", byte ? 8 : 16},
                        {"read", true}, {"write", false}, {"uses", uses}};
      Require(layout.at("members") == Json::array({member}), layout.dump());
      if (indexed)
        Require(layout.at("index_register") == 2 && layout.at("index_bits") == 32 &&
                    layout.at("sign_extend") == true && layout.at("subtract") == false &&
                    layout.at("stride_bytes") == 2, layout.dump());
      if (elements)
        Require(!layout.contains("index_register") && layout.at("stride_bytes") == 16, layout.dump());
    }
  }
  const auto& known = entries.at(targets.at("known_spill"));
  const auto& arguments = known.at("address_arguments");
  Require(arguments.size() == 1 && arguments.at(0).at("argument_register") == 3 &&
              arguments.at(0).at("base_register") == 3 && arguments.at(0).at("offset") == 12, known.dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 3, "usage: local_address_export_test abcd compiler");
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = std::filesystem::absolute(argv[1]).string();
  cli_fixture::Workspace workspace;
  Assemble();
  CheckExport(cli, argv[2]);
  CheckReloadOrigins(cli);
  CheckRegisterJoins(cli, argv[2]);
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
