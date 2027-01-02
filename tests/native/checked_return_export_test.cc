// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <nlohmann/json.hpp>
#include <set>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using Json = nlohmann::json;
using std::string;

struct Example {
  string name, body;
  string refusal{};
  std::vector<unsigned> registers{};
  string stop_target{};
  unsigned stop_offset = 0;
  std::optional<unsigned> target_register{};
};

using Examples = std::vector<Example>;
const string save_link = "str x30,[sp,#-16]!\n";
const string restore_link = "ldr x30,[sp],#16\nret";
const string external = save_link + "str w1,[x3]\n" + restore_link;
constexpr auto link_modified = "link_register_modified";
constexpr auto saved_modified = "preserved_register_modified";
constexpr auto unproven = "unproven_callee";

Examples Mixed() {
  const string gap = "sub sp,sp,#32\nstr x30,[sp,#8]\n";
  const string restore_gap = "ldr x30,[sp,#8]\nadd sp,sp,#32\nret";
  // The extra candidate is strictly inside the four retained boundaries.
  // Translate the full set after the join, including the hidden candidate.
  const auto offsets = [](unsigned extra, unsigned last) {
    return "sub sp,sp,#80\nstr x30,[sp,#8]\nadd x3,sp,#4\ncbz x2,1f\nadd x3,sp,#6\n"
           "1: cbz x0,2f\nadd x3,sp,#" + std::to_string(extra + 4) +
           "\n2: cbz x5,3f\nadd x3,sp,#20\n3: cbz x6,4f\nadd x3,sp,#" +
           std::to_string(last + 4) +
           "\n4: sub x3,x3,#4\nbl byte_writer\nldr x30,[sp,#8]\nadd sp,sp,#80\nret";
  };
  return {
      {"mask_top", offsets(7, 63)},
      {"mask_hit", offsets(8, 63), unproven, {}, "byte_writer", 48},
      {"mask_wrap_hit", offsets(15, 64), unproven, {}, "byte_writer", 48},
      {"mask_slots", gap + "mov x3,sp\nmov x4,sp\ncbz x2,1f\nadd x3,sp,#9\nadd x4,sp,#6\n"
                           "1: cbz x0,2f\nadd x3,sp,#16\nadd x4,sp,#15\n"
                           "2: cbz x5,3f\nadd x3,sp,#24\nadd x4,sp,#24\n3: bl two_origins\n" + restore_gap},
      {"mask_slot_hit", gap + "mov x3,sp\nmov x4,sp\ncbz x2,1f\nadd x3,sp,#9\nadd x4,sp,#7\n"
                              "1: cbz x0,2f\nadd x3,sp,#16\nadd x4,sp,#15\n"
                              "2: cbz x5,3f\nadd x3,sp,#24\nadd x4,sp,#24\n3: bl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 52},
      // The two writes surround a live link save. Neither a wide envelope
      // nor checking only the first interval is sufficient.
      {"gap_local", gap + "mov x3,sp\nbl sparse_writer\n" + restore_gap},
      {"sparse_writer", "strb w1,[x3,#16]\nstrb w2,[x3,#7]\nmov w0,w1\nret"},
      {"gap_shift", "add x3,x3,#1\nb sparse_writer"},
      {"gap_tail", gap + "sub x3,sp,#1\nbl gap_shift\n" + restore_gap},
      {"gap_first_alias", gap + "mov x3,sp\nbl gap_shift\n" + restore_gap,
       unproven, {}, "gap_shift", 12},
      {"gap_last_alias", gap + "sub x3,sp,#1\nbl sparse_writer\n" + restore_gap,
       unproven, {}, "sparse_writer", 12},
      {"gap_past_frame", gap + "add x3,sp,#16\nbl sparse_writer\n" + restore_gap,
       unproven, {}, "sparse_writer", 12},
      {"two_origins", "strb w1,[x4,#1]\nstrb w2,[x3,#7]\nadd x0,x1,x2\nret"},
      {"different_slots", gap + "mov x3,sp\nadd x4,sp,#15\nbl two_origins\n" + restore_gap},
      {"equal_slots", gap + "mov x3,sp\nadd x4,sp,#6\nbl two_origins\n" + restore_gap},
      // Both arguments share the same extremes. The second interior
      // address must not borrow the first argument's disjointness.
      {"two_interiors", gap + "mov x3,sp\nmov x4,sp\ncbz x2,1f\nadd x3,sp,#16\nadd x4,sp,#15\n"
                              "1: cbz x0,2f\nadd x3,sp,#24\nadd x4,sp,#24\n2: bl two_origins\n" + restore_gap},
      {"second_interior_hit", gap + "mov x3,sp\nmov x4,sp\ncbz x2,1f\nadd x3,sp,#16\nadd x4,sp,#14\n"
                                   "1: cbz x0,2f\nadd x3,sp,#24\nadd x4,sp,#24\n2: bl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 40},
      {"first_slot_alias", gap + "add x3,sp,#1\nadd x4,sp,#15\nbl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 16},
      {"second_slot_alias", gap + "mov x3,sp\nadd x4,sp,#14\nbl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 16},
      {"missing_slot", gap + "mov x3,sp\nbl two_origins\n" + restore_gap,
       unproven, {30}, "two_origins", 12},
      {"split_local_register", gap + "mov x3,sp\nadr x30,two_origins\nblr x30\n" + restore_gap,
       unproven, {30}, "two_origins", 16, 30},
      {"split_register_hit", gap + "add x3,sp,#1\nadr x30,two_origins\nblr x30\n" + restore_gap,
       unproven, {}, "two_origins", 16, 30},
      {"split_local_hit", gap + "add x3,sp,#1\nbl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 12},
      {"split_local_join", gap + "add x4,sp,#15\ncbz x1,1f\nadd x4,sp,#16\n1: bl two_origins\n" + restore_gap,
       unproven, {30}, "two_origins", 20},
      {"split_local_past", gap + "add x4,sp,#15\ncbz x1,1f\nadd x4,sp,#31\n1: bl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 20},
      {"split_open_join", gap + "cbz x1,1f\nadd x4,sp,#16\n1: bl two_origins\n" + restore_gap,
       unproven, {}, "two_origins", 16},
      {"merge_slots", "add x4,x3,#15\nb two_origins"},
      {"merged_tail", gap + "mov x3,sp\nbl merge_slots\n" + restore_gap},
      {"dynamic_slots", "add x4,x3,x5\nb two_origins"},
      {"dynamic_slot_tail", gap + "mov x3,sp\nbl dynamic_slots\n" + restore_gap,
       unproven, {}, "dynamic_slots", 12},
      {"lost_origin", "mov x4,#0\nb two_origins"},
      {"partial_tail", gap + "mov x3,sp\nbl lost_origin\n" + restore_gap,
       unproven, {}, "lost_origin", 12},
      {"choice_slots", "cbz x1,1f\nstrb w1,[x4,#1]\nb 2f\n1: strb w2,[x3,#7]\n2: add x0,x1,x2\nret"},
      {"both_arms_safe", gap + "mov x3,sp\nadd x4,sp,#15\nbl choice_slots\n" + restore_gap},
      {"one_arm_alias", gap + "mov x3,sp\nadd x4,sp,#14\nbl choice_slots\n" + restore_gap,
       unproven, {}, "choice_slots", 16},
      // Neither recovery order may turn a conditional result into a callable summary.
      {"before", save_link + "bl guarded\n" + restore_link, unproven, {30}, "guarded", 4},
      {"guarded", external, link_modified, {30}},
      {"after", save_link + "bl guarded\n" + restore_link, unproven, {30}, "guarded", 4},
      // Even a typed body with a complete field layout cannot discharge a BL.
      {"before_fields", save_link + "bl guarded_fields\n" + restore_link, unproven, {30}, "guarded_fields", 4},
      {"guarded_fields", save_link + "ldr x0,[x3,#8]\nstr w1,[x3,#4]\n" + restore_link, link_modified, {30}},
      {"after_fields", save_link + "bl guarded_fields\n" + restore_link, unproven, {30}, "guarded_fields", 4},
      {"indirect_field", save_link + "ldr x8,[x3]\nstr w1,[x8,#8]\n" + restore_link, link_modified, {30}},
      // Both normal exits must check the values actually loaded on their path.
      {"split", "stp x19,x30,[sp,#-16]!\nmov x19,x3\nstrb w1,[x19]\ncbz x2,1f\n"
                "add x0,x0,#1\nldp x19,x30,[sp],#16\nret\n"
                "1: sub x0,x0,#1\nldp x19,x30,[sp],#16\nret",
       saved_modified, {19, 30}},
      // The clean predecessor cannot erase the obligation at the common exit.
      {"join", "stp x19,x20,[sp,#-16]!\ncbz x2,1f\nstrh w1,[x3]\n"
               "1: ldp x19,x20,[sp],#16\nret",
       saved_modified, {19, 20, 30}},
      {"read_then_store", "stp x19,x30,[sp,#-16]!\nmov x19,x1\nbl reader\n"
                          "str w0,[x19]\nldp x19,x30,[sp],#16\nret",
       saved_modified, {19, 30}, "reader", 8},
      {"reader", "ldr w0,[x3]\nret"},
      // An external write may replace the saved pointer. Only the actual
      // reload can supply the reader, independently of the entry layout.
      {"reload_call", save_link + "str x3,[sp,#8]\nstrb w1,[x3,#4]\nldr x3,[sp,#8]\n"
                                  "bl reader\n" + restore_link, link_modified, {30}, "reader", 16},
      {"write_call", save_link + "bl writer\n" + restore_link, unproven, {30}, "writer", 4},
      {"choice", gap + "add x3,sp,#12\ncbz x2,1f\nadd x3,sp,#20\n1: bl single\n" + restore_gap},
      {"single", "str w1,[x3,#4]\nret"},
      {"separated_choice", gap + "mov x3,sp\nadd x8,sp,#12\ncmp x2,#0\ncsel x3,x3,x8,eq\n"
                                  "adr x9,single\nblr x9\n" + restore_gap},
      {"separated_shift", gap + "add x3,sp,#4\ncbz x2,1f\nadd x3,sp,#16\n1: sub x3,x3,#4\n"
                                 "bl single\n" + restore_gap},
      {"separated_hit", gap + "add x3,sp,#1\ncbz x2,1f\nadd x3,sp,#12\n1: bl single\n" + restore_gap,
       unproven, {}, "single", 20},
      {"interior_hit", gap + "mov x3,sp\ncbz x2,1f\nadd x3,sp,#12\n1: cbz x0,2f\n"
                              "add x3,sp,#4\n2: bl single\n" + restore_gap,
       unproven, {}, "single", 28},
      {"interior_shift", gap + "add x3,sp,#24\ncbz x2,1f\nadd x3,sp,#4\n1: cbz x0,2f\n"
                                "add x3,sp,#16\n2: cbz x5,3f\nadd x3,sp,#20\n3: sub x3,x3,#4\n"
                                "adr x9,single\nblr x9\n" + restore_gap},
      {"interior_shift_hit", gap + "add x3,sp,#24\ncbz x2,1f\nadd x3,sp,#4\n1: cbz x0,2f\n"
                                    "add x3,sp,#15\n2: cbz x5,3f\nadd x3,sp,#20\n3: sub x3,x3,#4\n"
                                    "bl single\n" + restore_gap, unproven, {}, "single", 40},
      {"byte_writer", "strb w1,[x3]\nret"},
      {"upper_gap", gap + "add x3,sp,#7\ncbz x2,1f\nmov x3,sp\n1: cbz x0,2f\n"
                           "add x3,sp,#16\n2: bl byte_writer\n" + restore_gap},
      {"upper_gap_hit", gap + "add x3,sp,#8\ncbz x2,1f\nmov x3,sp\n1: cbz x0,2f\n"
                               "add x3,sp,#16\n2: bl byte_writer\n" + restore_gap,
       unproven, {}, "byte_writer", 28},
      {"single_call", save_link + "bl single\n" + restore_link, unproven, {30}, "single", 4},
      {"choice_select", gap + "add x3,sp,#12\nadd x8,sp,#20\ncmp x2,#0\ncsel x3,x3,x8,eq\n"
                              "bl single\n" + restore_gap},
      {"choice_register", gap + "add x3,sp,#12\ncbz x2,1f\nadd x3,sp,#20\n"
                                "1: adr x30,single\nblr x30\n" + restore_gap},
      {"choice_overlap", gap + "add x3,sp,#11\ncbz x2,1f\nadd x3,sp,#20\n1: bl single\n" + restore_gap,
       unproven, {}, "single", 20},
      {"choice_escape", gap + "add x3,sp,#12\ncbz x2,1f\nadd x3,sp,#25\n1: bl single\n" + restore_gap,
       unproven, {}, "single", 20},
      {"choice_external", gap + "cbz x2,1f\nadd x3,sp,#20\n1: bl single\n" + restore_gap,
       unproven, {}, "single", 16},
      {"single_register", save_link + "adr x30,single\nblr x30\n" + restore_link,
       unproven, {30}, "single", 8, 30},
      {"single_alias", save_link + "mov x3,sp\nbl single\n" + restore_link,
       unproven, {}, "single", 8},
      {"single_index", "str w1,[x3,x2,lsl #2]\nret"},
      {"single_signed", "str w1,[x3,w2,sxtw #2]\nret"},
      {"single_unsigned", "str w1,[x3,w2,uxtw #2]\nret"},
      {"single_bytes", "str w1,[x3,x2]\nret"},
      {"forward_signed", "b single_signed"},
      {"computed_index_value", "add w4,w1,#1\nstr w4,[x3,w2,sxtw #2]\nret"},
      {"constant_computed", save_link + "add x3,sp,#12\nmov w2,#-1\nbl computed_index_value\n" + restore_link},
      {"constant_register", save_link + "add x3,sp,#4\nmov x2,#1\nadr x30,single_index\nblr x30\n" + restore_link},
      {"constant_join", save_link + "add x3,sp,#4\nmov x2,#1\ncbz x0,1f\nmov w2,#1\n1: bl single_index\n" +
                        restore_link},
      {"constant_overflow", save_link + "add x3,sp,#8\nmov x2,#0x7fffffffffffffff\nbl single_bytes\n" +
                            restore_link, unproven, {}, "single_bytes", 12},
      {"constant_loop", save_link + "1: add x3,sp,#4\nmov x2,#1\n2: bl single_index\nadd x3,sp,#4\n"
                        "mov x2,#0\ncbnz x0,2b\n" + restore_link, unproven, {}, "single_index", 12},
      {"constant_scale", save_link + "add x3,sp,#4\nmov x2,#1\nbl single_index\n" + restore_link},
      {"split_index", gap + "mov x3,sp\nmov x2,#0\ncbz x0,1f\nmov x2,#4\n1: bl single_index\n" + restore_gap},
      {"masked_load", gap + "and x2,x0,#3\nldr x1,[sp,x2,lsl #3]\n" + restore_gap},
      {"signed_load", gap + "and w2,w0,#7\nldr w1,[sp,w2,sxtw #2]\n" + restore_gap},
      {"masked_quad", gap + "and x2,x0,#1\nldr q0,[sp,x2,lsl #4]\n" + restore_gap},
      {"quad_escape", gap + "and x2,x0,#3\nldr q0,[sp,x2,lsl #4]\n" + restore_gap,
                      "unproven_stack_index"},
      {"masked_link", gap + "and x2,x0,#3\nldr x30,[sp,x2,lsl #3]\n" + restore_gap},
      {"ambiguous_restore", gap + "and x2,x0,#1\nldr x30,[sp,x2,lsl #3]\nadd sp,sp,#32\nret",
                            "unrestored_register"},
      {"load_escape", gap + "and x2,x0,#7\nldr x1,[sp,x2,lsl #3]\n" + restore_gap,
                      "unproven_stack_index"},
      {"load_below", gap + "orr w2,w0,#0xfffffffe\nldr w1,[sp,w2,sxtw #2]\n" + restore_gap,
                     "unproven_stack_index"},
      {"direct_masked", gap + "mov x4,#5\nand x2,x0,x4\nstr w1,[sp,x2,lsl #2]\n" + restore_gap},
      {"derived_masked", gap + "mov x3,sp\nmov x4,#5\nand x2,x0,x4\nstr w1,[x3,x2,lsl #2]\n" + restore_gap},
      {"derived_negative", gap + "add x3,sp,#24\norr w2,w0,#0xfffffffe\nstr w1,[x3,w2,sxtw #2]\n" + restore_gap},
      {"direct_overlap", gap + "and x2,x0,#7\nstr w1,[sp,x2,lsl #2]\n" + restore_gap,
                         "unproven_stack_index"},
      {"direct_escape", gap + "and x2,x0,#8\nstr w1,[sp,x2,lsl #2]\n" + restore_gap,
                        "unproven_stack_index"},
      {"masked_index", gap + "mov x3,sp\nmov x4,#5\nand x2,x0,x4\nbl single_index\n" + restore_gap},
      {"masked_writer", "mov x4,#5\nand x2,x0,x4\nstr w1,[x3,x2,lsl #2]\nret"},
      {"callee_mask", gap + "mov x3,sp\nbl masked_writer\n" + restore_gap},
      {"callee_alias", gap + "add x3,sp,#4\nbl masked_writer\n" + restore_gap,
       unproven, {}, "masked_writer", 12},
      {"callee_escape", gap + "add x3,sp,#12\nbl masked_writer\n" + restore_gap,
       unproven, {}, "masked_writer", 12},
      {"signed_writer", "add x8,x3,#8\norr w2,w0,#0xfffffffe\nstr w1,[x8,w2,sxtw #2]\nret"},
      {"callee_negative", gap + "add x3,sp,#16\nbl signed_writer\n" + restore_gap},
      {"callee_negative_alias", gap + "add x3,sp,#12\nbl signed_writer\n" + restore_gap,
       unproven, {}, "signed_writer", 12},
      {"mixed_writer", "cbz x1,1f\nand x2,x0,#1\n1: str w1,[x3,x2,lsl #2]\nret"},
      {"callee_unknown", gap + "mov x3,sp\nbl mixed_writer\n" + restore_gap,
       unproven, {}, "mixed_writer", 12},
      {"vector_mask_writer", "and x2,x0,#1\nstr s0,[x3,x2,lsl #2]\nret"},
      {"callee_vector", gap + "mov x3,sp\nbl vector_mask_writer\n" + restore_gap},
      {"callee_vector_overlap", gap + "add x3,sp,#1\nbl vector_mask_writer\n" + restore_gap,
       unproven, {}, "vector_mask_writer", 12},
      {"extra_writer", "and x2,x0,#1\nstr w1,[x3,x2,lsl #2]\nstrb w1,[x3,#8]\nret"},
      {"callee_extra", gap + "mov x3,sp\nbl extra_writer\n" + restore_gap,
       unproven, {}, "extra_writer", 12},
      {"masked_external", save_link + "mov x4,#5\nand x2,x0,x4\nstr w1,[x3,x2,lsl #2]\n" +
                          restore_link, link_modified, {30}},
      {"masked_register", gap + "mov x3,sp\nmov x4,#5\nand x2,x0,x4\nadr x30,single_index\nblr x30\n" + restore_gap},
      {"negative_index", gap + "add x3,sp,#24\norr w2,w0,#0xfffffffe\nbl single_signed\n" + restore_gap},
      {"masked_overlap", gap + "mov x3,sp\nand x2,x0,#7\nbl single_index\n" + restore_gap,
       unproven, {}, "single_index", 16},
      {"masked_escape", gap + "add x3,sp,#17\nand x2,x0,#3\nbl single_index\n" + restore_gap,
       unproven, {}, "single_index", 16},
      {"masked_unknown", gap + "mov x3,sp\ncbz x0,1f\nand x2,x0,#1\n1: bl single_index\n" +
                         restore_gap, unproven, {}, "single_index", 20},
      {"constant_signed", save_link + "add x3,sp,#12\nmov w2,#-1\nbl forward_signed\n" + restore_link},
      {"constant_bytes", save_link + "add x3,sp,#7\nmov x2,#1\nbl single_bytes\n" + restore_link},
      {"constant_overlap", save_link + "add x3,sp,#4\nmov x2,#1\nbl single_bytes\n" + restore_link,
       unproven, {}, "single_bytes", 12},
      {"constant_unsigned", save_link + "add x3,sp,#12\nmov w2,#-1\nbl single_unsigned\n" + restore_link,
       unproven, {}, "single_unsigned", 12},
      {"constant_conflict", save_link + "add x3,sp,#4\nmov x2,#1\ncbz x0,1f\nmov x2,#0\n1: bl single_index\n" +
                            restore_link, unproven, {}, "single_index", 20},
      {"single_dynamic", save_link + "bl single_index\n" + restore_link,
       unproven, {30}, "single_index", 4},
      {"single_index_frame", save_link + "mov x2,sp\nbl single_index\n" + restore_link,
       unproven, {}, "single_index", 8},
      {"single_base_frame", save_link + "mov x3,sp\nbl single_index\n" + restore_link,
       unproven, {}, "single_index", 8},
      {"local_before", save_link + "add x3,sp,#8\nstr w1,[x3]\nbl writer\n" + restore_link},
      {"writer", "ldr w8,[x3]\nadd w0,w8,#1\nstr w0,[x3]\nret"},
      {"checked_local", save_link + "str w1,[x2]\nadd x3,sp,#8\nbl writer\n" + restore_link,
       link_modified, {30}, "writer", 12},
      {"checked_local_join", save_link + "str w1,[x2]\nadd x3,sp,#8\ncbz x1,1f\n"
                             "add x3,sp,#12\n1: adr x9,writer\nblr x9\n" + restore_link,
       link_modified, {30}, "writer", 24, 9},
      {"checked_local_overlap", save_link + "str w1,[x2]\nadd x3,sp,#7\nbl writer\n" + restore_link,
       link_modified, {}, "writer", 12},
      {"checked_local_partial", gap + "str w1,[x2]\nmov x3,sp\nbl two_origins\n" + restore_gap,
       link_modified, {30}, "two_origins", 16},
      {"checked_local_hit", gap + "str w1,[x2]\nadd x3,sp,#1\nbl two_origins\n" + restore_gap,
       link_modified, {}, "two_origins", 16},
      {"local_after", save_link + "add x3,sp,#12\nstr w1,[x3]\nbl writer\n" + restore_link},
      // The resolved target still reads X9. Only its frame footprint is
      // shared with BL, including at joins and across several call sites.
      {"register_fields", save_link + "add x3,sp,#8\nadr x9,two_fields\nblr x9\n" + restore_link},
      {"register_outside", save_link + "add x3,sp,#9\nadr x9,two_fields\nblr x9\n" + restore_link,
       unproven, {}, "two_fields", 12, 9},
      {"register_join", save_link + "add x3,sp,#12\ncbz x2,1f\nadd x3,sp,#12\n"
                                    "1: adr x9,writer\nblr x9\n" + restore_link},
      {"different_safe", save_link + "add x3,sp,#8\ncbz x2,1f\nadd x3,sp,#12\n1: bl writer\n" + restore_link},
      {"shifted_join", save_link + "mov x3,sp\ncbz x2,1f\nadd x3,sp,#4\n1: add x3,x3,#8\nbl writer\n" +
                       restore_link},
      {"shifted_choice", save_link + "add x5,sp,#16\nadd x4,sp,#20\ncsel x3,x5,x4,eq\n"
                         "sub x3,x3,#9\nadd x3,x3,#1\nadr x9,writer\nblr x9\n" + restore_link},
      {"shifted_hit", save_link + "mov x3,sp\ncbz x2,1f\nadd x3,sp,#4\n1: add x3,x3,#7\nbl writer\n" +
                      restore_link, unproven, {}, "writer", 20},
      {"shifted_escape", save_link + "mov x3,sp\ncbz x2,1f\nadd x3,sp,#4\n1: add x3,x3,#9\nbl writer\n" +
                         restore_link, unproven, {}, "writer", 20},
      {"shifted_cycle", save_link + "add x3,sp,#8\n1: add x3,x3,#1\ncbnz x2,1b\nbl writer\n" +
                        restore_link, unproven, {}, "writer", 16},
      {"shifted_open", save_link + "cbz x2,1f\nmov x3,sp\n1: add x3,x3,#8\nbl writer\n" +
                       restore_link, unproven, {}, "writer", 16},
      {"select_safe", save_link + "add x3,sp,#8\nadd x4,sp,#12\ncsel x3,x3,x4,eq\n"
                                  "adr x9,writer\nblr x9\n" + restore_link},
      {"select_alias", save_link + "add x3,sp,#7\nadd x4,sp,#12\ncsel x3,x3,x4,eq\n"
                                   "adr x9,writer\nblr x9\n" + restore_link, unproven, {}, "writer", 20, 9},
      {"one_alias", save_link + "add x3,sp,#8\ncbz x2,1f\nadd x3,sp,#7\n"
                                "1: adr x9,writer\nblr x9\n" + restore_link, unproven, {}, "writer", 20, 9},
      {"mixed_base", save_link + "cbz x2,1f\nadd x3,sp,#7\n1: bl writer\n" + restore_link,
       unproven, {}, "writer", 12},
      {"loop_safe", save_link + "add x3,sp,#8\n1: cbz x2,2f\nadd x3,sp,#12\nmov x2,xzr\nb 1b\n"
                                "2: bl writer\n" + restore_link},
      {"loop_alias", save_link + "add x3,sp,#8\n1: cbz x2,2f\nadd x3,sp,#7\nmov x2,xzr\nb 1b\n"
                                 "2: bl writer\n" + restore_link, unproven, {}, "writer", 24},
      {"register_repeat", save_link + "add x3,sp,#8\nadr x9,writer\nblr x9\n"
                                      "add x3,sp,#12\nadr x9,writer\nblr x9\n" + restore_link},
      {"register_external", save_link + "adr x9,writer\nblr x9\n" + restore_link,
       unproven, {30}, "writer", 8, 9},
      {"register_shift", save_link + "add x3,x4,#12\nadr x9,writer\nblr x9\n" + restore_link,
       unproven, {30}, "writer", 12, 9},
      {"register_unknown", save_link + "ldr x3,[x4]\nadr x9,writer\nblr x9\n" + restore_link,
       unproven, {30}, "writer", 12, 9},
      {"raw_external", save_link + "sub x3,x5,#4\nbl raw_pair\n" + restore_link,
       unproven, {30}, "raw_pair", 8},
      {"raw_pair", "stp w1,w2,[x3],#8\nret"},
      {"raw_partial", save_link + "ldr x4,[x5]\nbl raw_split\n" + restore_link,
       unproven, {30}, "raw_split", 8},
      {"raw_split", "stp w1,w2,[x3],#8\nstrb w1,[x4,#2]\nret"},
      {"raw_separated", gap + "mov x3,sp\ncbz x0,1f\nadd x3,sp,#16\n1: bl raw_split\n" + restore_gap,
       unproven, {30}, "raw_split", 20},
      {"raw_interior", gap + "mov x3,sp\ncbz x0,1f\nadd x3,sp,#16\n1: cbz x2,2f\n"
                             "add x3,sp,#24\n2: bl raw_split\n" + restore_gap,
       unproven, {30}, "raw_split", 28},
      {"raw_separated_hit", gap + "add x3,sp,#1\ncbz x0,1f\nadd x3,sp,#16\n1: bl raw_split\n" + restore_gap,
       unproven, {}, "raw_split", 20},
      {"raw_local", save_link + "add x3,sp,#8\nbl raw_split\n" + restore_link,
       unproven, {30}, "raw_split", 8},
      {"raw_mixed", save_link + "cbz x0,1f\nadd x3,sp,#8\n1: bl raw_split\n" + restore_link,
       unproven, {}, "raw_split", 12},
      {"raw_local_join", save_link + "add x4,sp,#8\ncbz x0,1f\nadd x4,sp,#13\n"
                                    "1: bl raw_split\n" + restore_link, unproven, {30}, "raw_split", 16},
      {"raw_local_overrun", save_link + "add x3,sp,#9\nbl raw_split\n" + restore_link,
       unproven, {}, "raw_split", 8},
      {"raw_join_overrun", save_link + "add x4,sp,#8\ncbz x0,1f\nadd x4,sp,#14\n"
                                      "1: bl raw_split\n" + restore_link, unproven, {}, "raw_split", 16},
      {"raw_backward", "stp w1,w2,[x3],#8\nsturb w1,[x4,#-1]\nret"},
      {"raw_hits_save", save_link + "add x4,sp,#8\nbl raw_backward\n" + restore_link,
       unproven, {}, "raw_backward", 8},
      {"raw_join", save_link + "add x4,x3,#10\nbl raw_split\n" + restore_link,
       unproven, {30}, "raw_split", 8},
      {"partial_save", save_link + "add x3,sp,#7\nbl writer\n" + restore_link,
       unproven, {}, "writer", 8},
      {"two_fields", "ldr w0,[x3]\nstrb w1,[x3,#1]\nstrh w0,[x3,#6]\nret"},
      {"both_local", save_link + "add x3,sp,#8\nbl two_fields\n" + restore_link},
      {"second_outside", save_link + "add x3,sp,#9\nbl two_fields\n" + restore_link,
       unproven, {}, "two_fields", 8},
      {"neg_field", "ldr w0,[x3]\nsturb w1,[x3,#-1]\nret"},
      {"negative_local", save_link + "add x3,sp,#9\nbl neg_field\n" + restore_link},
      {"negative_overlap", save_link + "add x3,sp,#8\nbl neg_field\n" + restore_link,
       unproven, {}, "neg_field", 8},
      {"branch_writer", "ldr w0,[x3]\ncbz w1,1f\nstrb w1,[x3]\nret\n1: strb w0,[x3,#7]\nret"},
      {"branch_local", save_link + "add x3,sp,#8\nbl branch_writer\n" + restore_link},
      {"branch_escape", save_link + "add x3,sp,#10\nbl branch_writer\n" + restore_link,
       unproven, {}, "branch_writer", 8},
      {"moved_writer", "ldr w0,[x3]\nsub x3,x3,#8\nstrb w0,[x3]\nret"},
      {"moved_overlap", save_link + "add x3,sp,#8\nbl moved_writer\n" + restore_link,
       unproven, {}, "moved_writer", 8},
      {"past_frame", save_link + "add x3,sp,#13\nbl writer\n" + restore_link,
       unproven, {}, "writer", 8},
      {"write_again", save_link + "bl writer\n" + restore_link, unproven, {30}, "writer", 4},
      {"spill_call", save_link + "bl spill_writer\n" + restore_link, unproven, {30}, "spill_writer", 4},
      {"spill_writer", "sub sp,sp,#16\nstr x3,[sp,#8]\nldr x8,[sp,#8]\nldr w0,[x8]\n"
                       "str w1,[x8]\nadd sp,sp,#16\nret"},
      {"local_spill", save_link + "add x3,sp,#12\nbl spill_writer\n" + restore_link},
      {"alias_spill", save_link + "add x3,sp,#7\nbl spill_writer\n" + restore_link,
       unproven, {}, "spill_writer", 8},
      {"copy_writer", "mov x8,x3\nldr w0,[x8]\nstrb w1,[x8,#3]\nret"},
      {"local_copy", save_link + "add x3,sp,#8\nbl copy_writer\n" + restore_link},
      {"indexed_writer", "mov x8,x3\nmov x9,#3\nldr w0,[x8]\nstrb w1,[x8,x9]\nret"},
      {"local_index", save_link + "add x3,sp,#5\nbl indexed_writer\n" + restore_link},
      {"index_overlap", save_link + "add x3,sp,#4\nbl indexed_writer\n" + restore_link,
       unproven, {}, "indexed_writer", 8},
      {"variable_writer", "mov x8,x3\nldr w0,[x8]\nstrb w1,[x8,x2]\nret"},
      {"unknown_index", save_link + "add x3,sp,#8\nbl variable_writer\n" + restore_link,
       unproven, {}, "variable_writer", 8},
      {"tail_shift", "add x3,x3,#2\nb copy_writer"},
      {"tail_forward", "b tail_shift"},
      {"local_tail", save_link + "add x3,sp,#4\nbl tail_forward\n" + restore_link},
      {"alias_tail", save_link + "add x3,sp,#2\nbl tail_forward\n" + restore_link,
       unproven, {}, "tail_forward", 8},
      {"tail_dynamic", "add x3,x3,x2\nb copy_writer"},
      {"unknown_tail", save_link + "add x3,sp,#8\nbl tail_dynamic\n" + restore_link,
       unproven, {}, "tail_dynamic", 8},
      {"phi_writer", "mov x8,x3\ncbz x1,1f\nadd x8,x3,#0\n1: ldr w0,[x8]\nstrb w1,[x8]\nret"},
      {"local_phi", save_link + "add x3,sp,#8\nbl phi_writer\n" + restore_link},
      // Cold and warm lookups of the same footprint-free leaf must both
      // reject a derived frame input. A genuine external pointer can use
      // the guarded return, without publishing that result to the next site.
      {"cold_frame", save_link + "add x3,sp,#8\nbl phi_conflict\n" + restore_link,
       unproven, {}, "phi_conflict", 8},
      {"phi_conflict", "mov x8,x3\ncbz x1,1f\nsub x8,x3,#1\n1: ldr w0,[x8]\nstrb w1,[x8]\nret"},
      {"external_phi", save_link + "bl phi_conflict\n" + restore_link,
       unproven, {30}, "phi_conflict", 4},
      {"unsafe_phi", save_link + "add x3,sp,#8\nbl phi_conflict\n" + restore_link,
       unproven, {}, "phi_conflict", 8},
      {"truncated_base", "ldr w0,[x3]\nmov w8,w3\nstrb w1,[x8]\nret"},
      {"unsafe_word", save_link + "add x3,sp,#8\nbl truncated_base\n" + restore_link,
       unproven, {}, "truncated_base", 8},
      {"outer_spill_call", save_link + "bl outer_spill\n" + restore_link, unproven, {}, "outer_spill", 4},
      {"outer_spill", "sub sp,sp,#16\nstr x3,[sp,#16]\nldr w0,[x3]\nstr w1,[x3]\nadd sp,sp,#16\nret"},

      // A known destructive write is not a conditional external alias.
      {"direct_alias", save_link + "str w1,[sp,#4]\n" + restore_link, link_modified},
      {"derived_alias", save_link + "add x9,sp,#4\nstr w1,[x9]\n" + restore_link, link_modified},
      {"crossing_alias", save_link + "add x9,sp,#4\nstr x1,[x9]\n" + restore_link, link_modified},
      {"across_entry", "stp x19,x30,[sp,#-16]!\nadd x9,sp,#12\nstr x1,[x9]\n"
                       "ldp x19,x30,[sp],#16\nret", saved_modified},
      {"write_to_save", save_link + "mov x3,sp\nbl writer\n" + restore_link,
       unproven, {}, "writer", 8},
      {"vector_save", "str d8,[sp,#-16]!\nstr w1,[x3]\nldr d8,[sp],#16\nret", saved_modified, {30}},
      {"vector_writer", "str d15,[sp,#-16]!\nstr d0,[x3]\nldr d15,[sp],#16\nret", saved_modified, {30}},
      {"vector_index", save_link + "str d0,[x3,x2,lsl #3]\n" + restore_link, link_modified, {30}},
      {"vector_signed", save_link + "str s0,[x3,w2,sxtw #2]\n" + restore_link, link_modified, {30}},
      {"vector_full", save_link + "str q0,[x3,x2]\n" + restore_link, link_modified, {30}},
      {"structure_list", save_link + "st1 {v0.2s},[x3]\n" + restore_link, link_modified, {30}},
      {"structure_interleave", save_link + "st2 {v0.2s,v1.2s},[x3],#16\n" + restore_link, link_modified, {30}},
      {"structure_lane", save_link + "st2 {v0.s,v1.s}[3],[x3],x2\n" + restore_link, link_modified, {30}},
      {"known_structure", save_link + "mov x3,sp\nst1 {v0.2s},[x3]\n" + restore_link, link_modified},
      {"vector_known_alias", save_link + "mov x9,sp\nmov x10,#0\nstr d0,[x9,x10]\n" + restore_link,
       link_modified},
      {"indexed_local", save_link + "add x3,sp,#8\nstr w1,[x3,w2,sxtw #2]\n" + restore_link,
       link_modified, {30}},
      {"indexed_vector", save_link + "add x3,sp,#8\nstr s0,[x3,x2,lsl #2]\n" + restore_link,
       link_modified, {30}},
      {"indexed_zero", save_link + "mov x3,sp\nstr w1,[x3,xzr]\n" + restore_link, link_modified},
      {"indexed_constant", save_link + "add x3,sp,#8\nmov w2,#-1\nstr w1,[x3,w2,sxtw #2]\n" +
                           restore_link, link_modified},
      {"indexed_past", save_link + "add x3,sp,#8\nmov w2,#2\nstr w1,[x3,w2,sxtw #2]\n" +
                       restore_link, link_modified},
      {"indexed_outside_base", save_link + "add x3,sp,#16\nstr w1,[x3,w2,sxtw #2]\n" +
                               restore_link, link_modified},
      {"vector_partial", "str d8,[sp,#-16]!\nstr w1,[x3]\nldr s8,[sp],#16\nret", saved_modified},
      {"release_store", save_link + "stlr w1,[x3]\n" + restore_link, link_modified, {30}},
      {"release_wide", save_link + "stlr x1,[x3]\n" + restore_link, link_modified, {30}},
      {"release_offset", save_link + "stlurh w1,[x3,#-2]\n" + restore_link, link_modified, {30}},
      {"limited_half", save_link + "stllrh w1,[x3]\n" + restore_link, link_modified, {30}},
      {"release_known", save_link + "mov x3,sp\nstlr w1,[x3]\n" + restore_link, link_modified},
      {"exclusive_store", save_link + "stlxr w4,w1,[x3]\n" + restore_link, link_modified},
      {"pair_store", save_link + "stp w1,w2,[x3]\n" + restore_link, link_modified, {30}},
      {"wide_pair", save_link + "stp x1,x2,[x3,#-8]\n" + restore_link, link_modified, {30}},
      {"pair_update", save_link + "stp x1,x2,[x3],#16\n" + restore_link, link_modified, {30}},
      {"pair_guard", save_link + "bl pair_store\n" + restore_link, unproven, {30}, "pair_store", 4},
      {"tail_exit", save_link + "str w1,[x3]\nldr x30,[sp],#16\nb reader", link_modified, {30}},
      {"tail_bypass", save_link + "str w1,[x3]\nldr x30,[sp],#16\ncbz x2,1f\nb reader\n1: ret",
       link_modified, {30}},
      {"indirect", save_link + "adr x9,reader\nblr x9\nstr w1,[x3]\n" + restore_link,
       link_modified, {30}, "reader", 8, 9},
      {"recursive", save_link + "bl recursive\nstr w1,[x3]\n" + restore_link,
       unproven, {}, "recursive", 4},
      {"authenticated", "paciaz\n" + save_link + "str w1,[x3]\nldr x30,[sp],#16\nautiaz\nret",
       link_modified},
      {"with_table", ".cfi_startproc\n.cfi_personality 0x1b,__gxx_personality_v0\n"
                     ".cfi_lsda 0x1b,.Ltable\n" + external + "\n.cfi_endproc\n"
                     ".pushsection .gcc_except_table,\"a\",%progbits\n.Ltable:\n"
                     ".byte 255,255,1,4,0,16,0,0\n.popsection", link_modified},
      {"__gxx_personality_v0", "ret"},
      // The write precedes every save. Strict recovery is sufficient.
      {"strict_store", "str w1,[x3]\n" + save_link + restore_link},
  };
}

void Assemble(const string& image, const Examples& examples) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open(image + ".S");
  out << ".text\n";
  for (const auto& test : examples)
    out << ".global " << test.name << "\n.type " << test.name << ",%function\n"
        << test.name << ":\n" << test.body << "\n.size " << test.name << ",.-" << test.name << '\n';
  out.close();
  RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8.4-a",
              "-c", image + ".S", "-o", image + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", examples.front().name,
              "-o", image, image + ".o"});
}

using Rows = std::map<string, Json>;

void CheckObservations(const Example& test, const Json& row) {
  const auto& facts = row.at("checked_return").at("observations");
  if (test.name == "masked_external") {
    const auto& writes = facts.at("stack_aliases").at(0).at("writes");
    Require(writes.size() == 2 && writes.at(0).at("input") == 3 && writes.at(1).at("input") == 3 &&
            writes.at(0).at("begin") == 0 && writes.at(0).at("end") == 8 &&
            writes.at(1).at("begin") == 16 && writes.at(1).at("end") == 24, writes.dump());
  }
  Require(facts.is_object() && facts.at("diagnostic_only") == true, row.dump());
  if (test.name.starts_with("checked_local")) {
    const auto& aliases = facts.at("stack_aliases");
    const bool split = test.name == "checked_local_partial";
    Require(aliases.size() == (split ? 2 : 1) && aliases.at(0).at("offset") == (split ? 8 : 4) &&
            aliases.at(0).at("through_call") == false &&
            aliases.at(0).at("writes").at(0).at("input") == 2, aliases.dump());
  }
  if (test.stop_target == "two_origins") {
    const auto& alias = facts.at("stack_aliases").back();
    Require(alias.at("through_call") == true && alias.at("offset") == test.stop_offset &&
            alias.at("local_frame_arguments") == Json::array({test.name == "split_local_join" ? 4 : 3}) &&
            alias.at("known_footprint") == false && !alias.contains("writes") &&
            alias.at("saves").at(0).at("register") == 30, alias.dump());
  }
  if (test.name.starts_with("single_")) {
    const auto& alias = facts.at("stack_aliases").at(0);
    Require(alias.at("through_call") == true && alias.at("offset") == test.stop_offset &&
            alias.at("saves").at(0).at("register") == 30, alias.dump());
    if (test.name == "single_dynamic") {
      Require(alias.at("known_footprint") == false && !alias.contains("writes"), alias.dump());
    } else {
      Require(alias.at("known_footprint") == true && alias.at("writes").size() == 1, alias.dump());
      const auto& write = alias.at("writes").at(0);
      Require(write.at("input") == 3 && write.at("begin") == 4 && write.at("end") == 8 &&
              write.at("conflicting_input_minus_sp").at(0) == Json::array({-23, -12}), alias.dump());
    }
  }
  if (test.name == "raw_local" || test.name == "raw_local_join") {
    const auto& alias = facts.at("stack_aliases").at(0);
    Require(alias.at("through_call") == true && alias.at("offset") == test.stop_offset &&
            alias.at("local_frame_arguments") == Json::array({test.name == "raw_local" ? 3 : 4}) &&
            alias.at("known_footprint") == false && !alias.contains("writes"), alias.dump());
  }
  if (test.name == "raw_partial" || test.name == "raw_join") {
    const auto& alias = facts.at("stack_aliases").at(0);
    Require(alias.at("through_call") == true && !facts.contains("address_arguments") &&
            !facts.contains("forwarded_address_inputs"), row.dump());
    if (test.name == "raw_partial") {
      Require(alias.at("known_footprint") == false && !alias.contains("writes"), alias.dump());
    } else {
      Require(alias.at("known_footprint") == true && alias.at("writes").size() == 2, alias.dump());
      const auto& writes = alias.at("writes");
      Require(writes[0].at("input") == 3 && writes[0].at("begin") == 0 && writes[0].at("end") == 8 &&
              writes[1].at("input") == 3 && writes[1].at("begin") == 12 && writes[1].at("end") == 13,
              alias.dump());
    }
  }
  if (test.name == "register_external" || test.name == "register_shift" ||
      test.name == "register_unknown" || test.name == "raw_external") {
    const auto& alias = facts.at("stack_aliases").at(0);
    Require(alias.at("through_call") == true && alias.at("offset") == test.stop_offset &&
            !facts.contains("forwarded_address_inputs") && !facts.contains("address_arguments"),
            row.dump());
    if (test.name == "register_unknown") {
      Require(alias.at("known_footprint") == false && !alias.contains("writes"), alias.dump());
    } else {
      const bool pair = test.name == "raw_external";
      const bool shift = test.name == "register_shift";
      const int begin = pair ? -4 : shift ? 12 : 0;
      const int end = begin + (pair ? 8 : 4);
      Require(alias.at("known_footprint") == true && alias.at("writes").size() == 1, alias.dump());
      const auto& range = alias.at("writes").at(0);
      Require(range.at("input") == (pair ? 5 : shift ? 4 : 3) &&
              range.at("begin") == begin && range.at("end") == end &&
              range.at("conflicting_input_minus_sp").at(0) == Json::array({-15 - end, -8 - begin}),
              alias.dump());
    }
  }
  if (test.name == "pair_store" || test.name == "wide_pair" || test.name == "pair_update" ||
      test.name.starts_with("structure_")) {
    const auto& alias = facts.at("stack_aliases").at(0);
    const auto& range = alias.at("writes").at(0);
    const int begin = test.name == "wide_pair" ? -8 : 0;
    const int end = test.name == "pair_update" || test.name == "structure_interleave" ? 16 : 8;
    Require(alias.at("offset") == 4 && alias.at("known_footprint") == true &&
            alias.at("saves").at(0).at("register") == 30 &&
            alias.at("writes").size() == 1 && range.at("input") == 3 &&
            range.at("begin") == begin && range.at("end") == end &&
            range.at("conflicting_input_minus_sp").at(0) == Json::array({-15 - end, -8 - begin}), alias.dump());
  }
  if (test.name == "guarded" || test.name == "guarded_fields" || test.name == "indirect_field") {
    const auto& alias = facts.at("stack_aliases").at(0);
    Require(alias.at("saves").at(0).at("register") == 30 && !alias.at("through_call").get<bool>(),
            alias.dump());
    if (test.name == "indirect_field") {
      Require(alias.at("known_footprint") == false && !alias.contains("writes"), alias.dump());
    } else {
      const auto delta = test.name == "guarded" ? 0 : 4;
      const auto& write = alias.at("writes").at(0);
      Require(write.at("input") == 3 && write.at("begin") == delta && write.at("end") == delta + 4 &&
              write.at("conflicting_input_minus_sp").at(0) == Json::array({-19 - delta, -8 - delta}),
              alias.dump());
    }
  }
  for (auto it = facts.begin(); it != facts.end(); ++it)
    Require(!row.contains(it.key()), row.dump());
  if (const auto it = facts.find("body_interface"); it != facts.end())
    Require(it->is_object() && it->size() == 3 && it->at("inputs").is_array() &&
                it->at("result_register") == 0 &&
                (it->at("result_bits") == 32 || it->at("result_bits") == 64), row.dump());
  for (const auto* key : {"stateful_interface", "scalar_projection", "local_address_uses",
                          "local_dereferences", "return_address_uses"})
    Require(!facts.contains(key), row.dump());

  auto address = [](bool read, bool write) {
    return Json::array({{{"register", 3}, {"read", read}, {"write", write}, {"indexed", false}}});
  };
  auto layout = [](bool forwarded, const Json& members) {
    return Json::array({{{"base_register", 3}, {"displacement", 0}, {"through_call", forwarded},
                         {"members", members}}});
  };
  auto input = [](unsigned reg, unsigned bits) -> Json {
    return {{"register", reg}, {"bits", bits}, {"aliases_state_slot", false}};
  };
  auto signature = [](const Json& inputs, unsigned bits) -> Json {
    return {{"inputs", inputs}, {"result_register", 0}, {"result_bits", bits}};
  };
  if (test.name == "guarded") {
    const Json store{{"displacement", 0}, {"bits", 32}, {"read", false}, {"write", true}};
    Require(facts.at("address_inputs") == address(false, true) &&
                facts.at("parameter_layouts") == layout(false, Json::array({store})) &&
                !facts.contains("address_fields") && !facts.contains("body_interface"), row.dump());
  } else if (test.name == "guarded_fields") {
    const auto members = Json::array({
        {{"displacement", 4}, {"bits", 32}, {"read", false}, {"write", true}},
        {{"displacement", 8}, {"bits", 64}, {"read", true}, {"write", false}}});
    const auto fields = Json::array({
        {{"base_register", 3}, {"displacement", 4}, {"bits", 32}, {"loads", 0}, {"stores", 1}},
        {{"base_register", 3}, {"displacement", 8}, {"bits", 64}, {"loads", 1}, {"stores", 0}}});
    Require(facts.at("address_inputs") == address(true, true) &&
                facts.at("parameter_layouts") == layout(false, members) &&
                facts.at("address_fields") == fields && !facts.contains("forwarded_address_inputs") &&
                facts.at("body_interface") == signature(Json::array({input(1, 32), input(3, 64)}), 64),
            row.dump());
  } else if (test.name == "indirect_field") {
    // The write belongs to the loaded pointer, not the entry record.
    const Json pointer{{"displacement", 0}, {"bits", 64}, {"read", true}, {"write", false},
                       {"uses", {{"address", true}}}};
    Require(facts.at("address_inputs") == address(true, false) &&
                facts.at("parameter_layouts") == layout(false, Json::array({pointer})) &&
                !facts.contains("address_fields"), row.dump());
  } else if (test.name == "write_call" || test.name == "write_again") {
    // The callee owns the physical read and store, even on a warm lookup.
    const Json update{{"displacement", 0}, {"bits", 32}, {"read", true}, {"write", true},
                      {"uses", {{"update", true}}}};
    Require(facts.at("forwarded_address_inputs") == address(true, true) &&
                facts.at("parameter_layouts") == layout(true, Json::array({update})) &&
                facts.at("body_interface") == signature(Json::array({input(3, 64)}), 32) &&
                !facts.contains("address_inputs") && !facts.contains("address_fields") &&
                !facts.contains("field_updates"), row.dump());
  } else if (test.name == "reload_call") {
    Require(!facts.contains("forwarded_address_inputs") && !facts.contains("address_arguments"),
            row.dump());
  }
}

void CheckBody(const Example& test, const Json& row, const Rows& rows, const fs::path& directory) {
  const auto id = row.at("id").get<string>();
  const string entry = "checked_" + id;
  const string path = id + ".checked.inc";
  // These bodies have one line per instruction and no padding or data.
  const auto instructions = 1 + std::ranges::count(test.body, '\n');
  CheckObservations(test, row);
  auto checked = row.at("checked_return");
  if (test.name == "indexed_local" || test.name == "indexed_vector" || test.name == "vector_index" ||
      test.name == "vector_signed" || test.name == "vector_full") {
    const auto& alias = checked.at("observations").at("stack_aliases").at(0);
    Require(!alias.at("known_footprint").get<bool>() && !alias.contains("writes") &&
            alias.at("saves").at(0).at("register") == 30, row.dump());
  }
  checked.erase("observations");
  Json expected{{"path", path}, {"entry", entry}, {"registers", test.registers},
                {"stack_pointer", true}, {"instructions", instructions}};
  if (test.stop_target == "guarded" || test.stop_target == "guarded_fields" || test.stop_target == "pair_store")
    expected["checked_dependencies"] = Json::array({rows.at(test.stop_target).at("checked_return").at("entry")});
  if (test.name == "vector_save" || test.name == "vector_writer") {
    const unsigned lane = test.name == "vector_save" ? 8 : 15;
    expected["vector_low64"] = Json::array({lane});
    const auto& alias = row.at("checked_return").at("observations").at("stack_aliases").at(0);
    const auto& save = alias.at("saves").at(0);
    Require(save.at("vector_low64") == lane && !save.contains("register") &&
                save.at("begin") == -16 && save.at("end") == -8 &&
                alias.at("writes").at(0).at("end") == (lane == 8 ? 4 : 8), alias.dump());
  }
  if (test.name == "indirect_field") {
    expected["local_dereferences"] = Json::array({
        {{"definition", 4}, {"offset", 8}, {"displacement", 8}, {"bits", 32},
         {"read", false}, {"write", true}}});
  } else if (test.name == "reload_call") {
    const auto target = rows.at(test.stop_target).at("id").get<string>();
    expected["local_address_uses"] = Json::array({
        {{"definition", 12}, {"offset", 16}, {"target", std::stoull(target.substr(string("function_").size()))},
         {"argument_register", 3}, {"elements", false}}});
  }
  Require(checked == expected && row.at("size") == instructions * 4, row.dump());
  auto text = Read(directory / path);
  std::erase_if(text, [](unsigned char c) { return std::isspace(c); });
  const auto definition = "bool" + entry + "(RegisterState&s){";
  const auto at = text.find(definition);
  Require(at != string::npos && at == text.rfind(definition) &&
              text.find("void" + id + "(") == string::npos &&
              text.find("effect_" + id.substr(string("function_").size()) + "(") == string::npos &&
              text.find("s.sp") != string::npos && text.find("return") != string::npos,
          test.name + ": invalid checked entry or unchecked adapter\n" + text);
  for (const auto reg : test.registers)
    Require(text.find("s.x" + std::to_string(reg)) != string::npos,
            test.name + ": missing register " + std::to_string(reg));
  Require(text.find("s.load_") != string::npos && text.find("s.store_") != string::npos,
          test.name + ": lost physical frame transfers");
  if (test.name == "limited_half")
    Require(text.find("s.store_limited_release_le<16>") != string::npos, text);
  if (test.name == "release_wide")
    Require(text.find("s.store_release_le<64>") != string::npos, text);
  if (test.name == "release_offset")
    Require(text.find("s.store_release_le<16>") != string::npos, text);
  if (!test.stop_target.empty()) {
    const auto target = rows.at(test.stop_target).at("id").get<string>();
    const auto suffix = target.substr(string("function_").size());
    Require(text.find("read_" + suffix + "(s,") != string::npos ||
                text.find("effect_" + suffix + "(s,") != string::npos ||
                text.find(target + "(s)") != string::npos,
            test.name + ": incomplete checked call body\n" + text);
  }
}

void CheckRegion(const Example& test, const Json& row, const Rows& rows,
                 const fs::path& directory) {
  const auto& region = row.at("entry_region");
  const string path = row.at("id").get<string>() + ".entry.inc";
  const auto site = test.stop_offset;
  Json transfer{{"byte_offset", site}, {"kind", "call"}};
  if (test.target_register) {
    transfer["target_register"] = *test.target_register;
    transfer["requires_authentication"] = false;
    transfer["target_expression"] = {{"absolute", rows.at(test.stop_target).at("va")}};
    if (rows.at(test.stop_target).at("va") != 0) transfer["target_nonzero"] = true;
  } else {
    const auto target = rows.at(test.stop_target).at("va").get<std::int64_t>();
    transfer["target_va"] = target;
    transfer["displacement"] = target - row.at("va").get<std::int64_t>() - site;
  }
  const auto text = Read(directory / path);
  Require(region.at("path") == path && region.at("instructions") == site / 4 &&
              region.at("stop_offsets") == Json::array({site}) &&
              region.at("transfers") == Json::array({transfer}) &&
              text.find("s.incomplete_before(" + std::to_string(site) + ")") != string::npos &&
              text.find("checked_function_") == string::npos, row.dump());
}

void Count(const Json& report, const char* key, std::size_t count) {
  Require(count ? report.at(key) == count : !report.contains(key), report.dump());
}

void ExecutePairStores(const fs::path& directory, const Rows& rows) {
  const auto include = fs::canonical(__FILE__).parent_path().parent_path().parent_path() / "include";
  std::ofstream source("pairs.cc");
  source << R"cpp(
#include <array>
#include <cstdint>
#include "abcd/native/vector.h"
using u32 = std::uint32_t;
using u64 = std::uint64_t;
struct Fault {};
struct RegisterState {
  static constexpr u64 link = 0x12345678abcdull;
  u64 sp = 96, x30 = link, x1 = 17, x2 = 23, x3 = 16;
  u64 x0 = 0, x4 = 0, x8 = 0;
  std::array<u64, 2> vectors[32]{};
  unsigned char bytes[128]{};
  bool fault = false;
  bool fault_choice = false;
  u64 fault_address = ~u64{0};
  u64 load_fault_address = ~u64{0};
  unsigned loads = 0;
  unsigned releases = 0;
  template<int Bits> void store_release_le(u64 p, u64 v, bool stack, bool tagged) {
    static_assert(Bits == 32);
    if (stack || !tagged || p != x3 || sp != 80 || bytes[80] != (link & 255) || loads) throw 1;
    ++releases;
    store_le<Bits>(p, v, stack, tagged);
  }
  template<int Bits> void store_le(u64 p, u64 v, bool, bool) {
    if (fault_choice && (p == 80 || p == 88)) throw Fault{};
    if ((fault && p == 40) || p == fault_address) throw Fault{};
    for (int i = 0; i < Bits / 8; ++i) bytes[p+i] = v >> (8*i);
  }
  template<int Bits> u64 load_le(u64 p, bool, bool) {
    ++loads;
    if (p == load_fault_address) throw Fault{};
    u64 v = 0;
    for (int i = 0; i < Bits / 8; ++i) v |= u64(bytes[p+i]) << (8*i);
    return v;
  }
  template<int Bits> void store_pair_le(u64 p, u64 a, u64 b, bool stack, bool tagged) {
    store_le<Bits>(p, a, stack, tagged);
    if (fault) throw Fault{};
    store_le<Bits>(p + Bits/8, b, stack, tagged);
  }
};
)cpp";
  for (const auto* name : {"single", "single_index", "single_signed", "single_bytes", "forward_signed",
                           "computed_index_value", "masked_writer", "signed_writer",
                           "writer", "reader", "raw_split", "two_origins"})
    source << Read(directory / rows.at(name).at("source").get<string>()) << '\n';
  for (const auto* name : {"choice", "choice_register", "constant_scale", "constant_signed", "constant_bytes",
                           "constant_computed", "constant_register", "constant_join", "split_index",
                           "masked_load", "signed_load", "masked_link", "shifted_join",
                           "direct_masked", "derived_masked", "derived_negative",
                           "masked_index", "masked_register", "negative_index", "callee_mask", "callee_negative"}) {
    const auto& row = rows.at(name);
    Require(row.contains("source"), row.dump());
    source << Read(directory / row.at("source").get<string>()) << '\n'
           << "constexpr auto " << name << " = &" << row.at("id").get<string>() << ";\n";
  }
  for (const auto* name : {"release_store", "checked_local", "single_call", "single_register", "single_dynamic",
                           "missing_slot", "checked_local_partial", "split_local_join", "split_local_register",
                           "pair_store", "wide_pair", "pair_update", "pair_guard", "vector_save", "vector_writer",
                           "vector_index", "vector_signed", "indexed_local", "indexed_vector",
                           "raw_local", "raw_local_join", "structure_list", "structure_interleave",
                           "structure_lane", "tail_exit", "tail_bypass"}) {
    const auto& checked = rows.at(name).at("checked_return");
    source << Read(directory / checked.at("path").get<string>()) << '\n'
           << "constexpr auto " << name << " = &" << checked.at("entry").get<string>() << ";\n";
  }
  source << R"cpp(
int main() {
  for (bool overlap : {false, true}) {
    for (auto run : {missing_slot, checked_local_partial, split_local_register}) {
      RegisterState s;
      s.x4 = overlap ? 71 : 39;
      if (run(s) == overlap || s.loads != 1 || s.sp != 96 || s.x0 != 40 ||
          s.bytes[71] != 23 || s.bytes[overlap ? 72 : 40] != 17 ||
          s.x30 != (overlap ? ((s.link & ~255ull) | 17) : s.link)) return 61;
    }
    for (auto value : {0u, 17u}) {
      RegisterState s;
      s.x1 = value;
      s.x3 = overlap ? 65 : 33;
      if (split_local_join(s) == overlap || s.loads != 1 || s.sp != 96 ||
          s.bytes[value ? 81 : 80] != value || s.bytes[overlap ? 72 : 40] != 23 ||
          s.x30 != (overlap ? ((s.link & ~255ull) | 23) : s.link)) return 62;
    }
  }
  for (auto address : {40u, 71u}) {
    RegisterState s;
    s.x4 = 39;
    s.fault_address = address;
    try { (void)missing_slot(s); return 63; }
    catch (const Fault&) {
      if (s.loads || s.sp != 64 || s.bytes[40] != (address == 71 ? 17 : 0) || s.bytes[71]) return 64;
    }
  }
  for (unsigned branch : {0u, 1u}) {
    RegisterState s;
    s.x2 = branch;
    const unsigned address = 88 + 4 * branch;
    s.bytes[address] = 41;
    shifted_join(s);
    if (s.sp != 96 || s.x30 != s.link || s.loads != 2 || s.bytes[address] != 42 ||
        s.bytes[address ^ 4] != 0) return 111;
    s.fault_address = address;
    try { shifted_join(s); return 112; }
    catch (const Fault&) {
      if (s.sp != 80 || s.x30 == s.link || s.loads != 3 || s.bytes[address] != 42) return 113;
    }
  }
  for (auto run : {constant_scale, constant_signed, constant_bytes, constant_register, constant_join, constant_computed}) {
    RegisterState s;
    run(s);
    if (s.sp != 96 || s.x30 != s.link || s.loads != 1 || s.bytes[88] != (run == constant_computed ? 18 : 17))
      return 87;
    s.fault_address = 88;
    s.bytes[88] = 5;
    try { run(s); return 88; }
    catch (const Fault&) {
      if (s.sp != 80 || s.x30 == s.link || s.loads != 1 || s.bytes[88] != 5) return 89;
    }
  }
  for (auto run : {masked_load, signed_load, masked_link}) {
    for (unsigned input = 0; input < 8; ++input) {
      const unsigned offset = run == signed_load ? 4 * input : 8 * (input & 3);
      RegisterState s;
      s.x0 = input;
      s.bytes[64 + offset] = 91;
      run(s);
      u64 expected = offset == 8 ? s.link : offset == 12 ? s.link >> 32 : 91;
      if (run == signed_load) expected = u32(expected);
      if (s.sp != 96 || s.x30 != s.link || s.loads != 2 ||
          s.x1 != (run == masked_link ? 17 : expected)) return 93;
      s.x1 = 42;
      s.load_fault_address = 64 + offset;
      try { run(s); return 94; }
      catch (const Fault&) {
        if (s.sp != 64 || s.x30 != s.link || s.loads != 3 || s.x1 != 42) return 95;
      }
    }
  }
  // The dynamic load clobbers the link before the fixed restore faults.
  {
    RegisterState s;
    s.bytes[64] = 91;
    s.load_fault_address = 72;
    try { masked_link(s); return 96; }
    catch (const Fault&) {
      if (s.sp != 64 || s.x30 != 91 || s.loads != 2) return 97;
    }
  }
  for (auto run : {split_index, masked_index, masked_register, negative_index, callee_mask, callee_negative,
                   direct_masked, derived_masked, derived_negative}) {
    const bool local = run == direct_masked || run == derived_masked || run == derived_negative;
    const bool negative = run == negative_index || run == derived_negative || run == callee_negative;
    for (unsigned input = 0; input < 8; ++input) {
      const unsigned expected = run == split_index ? (input ? 80 : 64) :
                                negative ? 80 + 4 * (input & 1) : 64 + 4 * (input & 5);
      RegisterState s;
      s.x0 = input;
      run(s);
      if (s.sp != 96 || s.x30 != s.link || s.loads != 1 || s.bytes[expected] != 17) return 90;
      s.fault_address = expected;
      s.bytes[expected] = 5;
      try { run(s); return 91; }
      catch (const Fault&) {
        if (s.sp != 64 || (s.x30 == s.link) != local || s.loads != 1 || s.bytes[expected] != 5) return 92;
      }
    }
  }
  for (auto run : {choice, choice_register}) {
    for (auto select : {0, 1}) {
      RegisterState s;
      s.x2 = select;
      s.bytes[80] = 3;
      s.bytes[88] = 5;
      run(s);
      if (s.sp != 96 || s.x30 != s.link || s.x3 != (select ? 84 : 76) ||
          s.bytes[80] != (select ? 3 : 17) || s.bytes[88] != (select ? 17 : 5)) return 23;
      s.fault_choice = true;
      s.bytes[80] = s.bytes[88] = 9;
      try {
        run(s);
        return 24;
      } catch (const Fault&) {
        if (s.sp != 64 || s.x30 == s.link || s.loads != 1 || s.bytes[80] != 9 || s.bytes[88] != 9) return 25;
      }
    }
  }
  for (auto run : {tail_exit, tail_bypass}) {
    RegisterState clean;
    if (!run(clean) || clean.loads != 2 || clean.x0 != 17 || clean.sp != 96 ||
        clean.x30 != clean.link) return 31;
    RegisterState damaged;
    damaged.x3 = 80;
    if (run(damaged) || damaged.loads != 1 || damaged.sp != 96 || damaged.x0 ||
        damaged.x30 != ((damaged.link >> 32) << 32 | 17)) return 32;
  }
  RegisterState bypassed;
  bypassed.x2 = 0;
  if (!tail_bypass(bypassed) || bypassed.loads != 1 || bypassed.x0) return 33;
  for (u64 address : {16, 40, 80}) {
    RegisterState s;
    s.x3 = address;
    s.fault = address == 40;
    try {
      const bool ok = release_store(s);
      if (s.fault || ok != (address != 80) || s.releases != 1 || s.loads != 1 ||
          s.bytes[address] != 17 || s.sp != 96 ||
          s.x30 != (address == 80 ? ((s.link >> 32) << 32 | 17) : s.link)) return 51;
    } catch (Fault&) {
      if (!s.fault || s.releases != 1 || s.loads || s.bytes[address] || s.sp != 80 ||
          s.x30 != s.link) return 52;
    }
  }
  for (u64 address : {40, 80, 88}) {
    RegisterState s;
    s.x2 = address;
    s.bytes[88] = 6;
    const bool ok = checked_local(s);
    const auto result = address == 88 ? 18 : 7;
    if (ok != (address != 80) || s.sp != 96 || s.loads != 2 ||
        s.x0 != result || s.bytes[88] != result ||
        s.x30 != (address == 80 ? ((s.link >> 32) << 32 | 17) : s.link)) return 22;
  }
  for (auto run : {single_call, single_register, single_dynamic}) {
    RegisterState s;
    s.x2 = 1;
    s.x3 = 36;
    s.fault = true;
    try {
      (void)run(s);
      return 18;
    } catch (const Fault&) {
      if (s.sp != 80 || s.loads || s.bytes[40] || s.x30 == s.link) return 19;
    }
    s = RegisterState{};
    s.x2 = 1;
    s.x3 = 36;
    if (!run(s) || s.sp != 96 || s.x30 != s.link || s.loads != 1 || s.bytes[40] != 17) return 20;
    s.x3 = 76;
    if (run(s) || s.sp != 96 || s.x30 != ((s.link >> 32) << 32 | 17) || s.loads != 2) return 21;
  }
  for (auto run : {structure_list, structure_interleave, structure_lane}) {
    RegisterState s;
    s.vectors[0] = {0x2200000011ull, 0x3300000000ull};
    s.vectors[1] = {0x4400000055ull, 0x6600000000ull};
    const u64 delta = run == structure_list ? 0 : run == structure_lane ? s.x2 : 16;
    const u64 words = run == structure_list ? 0x2200000011ull :
                      run == structure_lane ? 0x6600000033ull : 0x5500000011ull;
    s.x3 = 36;
    s.fault = true;
    try { (void)run(s); return 13; }
    catch (const Fault&) {
      if (s.sp != 80 || s.x3 != 36 || s.loads || s.bytes[36] != (words & 255) || s.bytes[40]) return 14;
    }
    s.sp = 96;
    s.fault = false;
    if (!run(s) || s.sp != 96 || s.x3 != 36 + delta || s.x30 != s.link || s.loads != 1 ||
        s.bytes[40] != (words >> 32)) return 15;
    if (run == structure_interleave && (s.bytes[44] != 0x22 || s.bytes[48] != 0x44)) return 16;
    s.x3 = 80;
    if (run(s) || s.x30 != words || s.x3 != 80 + delta || s.sp != 96 || s.loads != 2) return 17;
  }
  for (bool overlap : {false, true}) {
    RegisterState s;
    s.x4 = overlap ? 78 : 38;
    if (raw_local(s) == overlap || s.loads != 1 || s.bytes[88] != 17 || s.bytes[92] != 23 ||
        s.x30 != (overlap ? ((s.link & ~255ull) | 17) : s.link) || s.sp != 96) return 57;
    RegisterState joined;
    joined.x0 = overlap;
    joined.x3 = overlap ? 80 : 16;
    if (raw_local_join(joined) == overlap || joined.loads != 1 ||
        joined.bytes[overlap ? 95 : 90] != 17 || joined.sp != 96 ||
        joined.x30 != (overlap ? ((23ull << 32) | 17) : joined.link)) return 58;
  }
  for (u64 address : {92, 40}) {
    RegisterState raw_fault;
    raw_fault.x4 = 38;
    raw_fault.fault_address = address;
    try { (void)raw_local(raw_fault); return 59; }
    catch (const Fault&) {
      if (raw_fault.loads || raw_fault.sp != 80 || raw_fault.bytes[88] != 17 ||
          raw_fault.bytes[92] != (address == 92 ? 0 : 23) || raw_fault.bytes[40] ||
          raw_fault.x3 != (address == 92 ? 88 : 96)) return 60;
    }
  }
  for (auto run : {indexed_local, indexed_vector}) {
    for (int index : {-2, -1, 0, 1}) {
      RegisterState s;
      s.x2 = run == indexed_local ? u32(index) : u64(index);
      s.vectors[0][0] = 17;
      const auto expected = index == -2 ? ((s.link >> 32) << 32 | 17) :
                            index == -1 ? ((17ull << 32) | u32(s.link)) : s.link;
      if (run(s) != (index >= 0) || s.loads != 1 || s.sp != 96 || s.x30 != expected ||
          s.bytes[88 + 4 * index] != 17) return 53;
    }
    RegisterState same;
    same.x2 = u64(-2);
    same.x1 = same.vectors[0][0] = u32(same.link);
    if (!run(same) || same.x30 != same.link || same.loads != 1) return 54;
    RegisterState fault;
    fault.x2 = 0;
    fault.fault_address = 88;
    try { (void)run(fault); return 55; }
    catch (const Fault&) {
      if (fault.loads || fault.sp != 80 || fault.bytes[88] || fault.x30 != fault.link) return 56;
    }
  }
  for (auto run : {vector_index, vector_signed}) {
    RegisterState s;
    s.vectors[0][0] = 55;
    s.x2 = run == vector_index ? 3 : 0xffffffffu;
    s.x3 = run == vector_index ? 16 : 44;
    if (!run(s) || s.bytes[40] != 55 || s.sp != 96 || s.x30 != s.link || s.loads != 1) return 9;
    s.fault = true;
    try {
      (void)run(s);
      return 10;
    } catch (const Fault&) {
      if (s.loads != 1 || s.sp != 80) return 11;
    }
    s.sp = 96;
    s.fault = false;
    s.x3 += 40;
    const u64 changed = run == vector_index ? 55 : ((s.link >> 32) << 32) | 55;
    if (run(s) || s.sp != 96 || s.x30 != changed || s.loads != 2) return 12;
  }
  for (auto run : {vector_save, vector_writer}) {
    const unsigned id = run == vector_save ? 8 : 15;
    RegisterState s;
    s.vectors[id] = {1234, 5678};
    s.vectors[0][0] = 19;
    if (!run(s) || s.vectors[id][0] != 1234 || s.vectors[id][1] != 0 || s.sp != 96) return 7;
    s.x3 = 80;
    if (run(s) || s.vectors[id][0] != (id == 8 ? 17 : 19) || s.sp != 96) return 8;
  }
  RegisterState clean;
  if (!pair_guard(clean) || clean.sp != 96 || clean.x30 != clean.link ||
      clean.bytes[16] != 17 || clean.bytes[20] != 23 || clean.loads != 2) return 1;
  RegisterState child;
  child.x3 = 60;
  if (pair_guard(child) || child.sp != 80 || child.x30 != 23 || child.loads != 1) return 2;
  RegisterState parent;
  parent.x3 = 76;
  if (pair_guard(parent) || parent.sp != 96 || parent.x30 != ((parent.link >> 32) << 32 | 23) ||
      parent.loads != 2) return 3;
  RegisterState wide;
  wide.x3 = 80;
  if (wide_pair(wide) || wide.sp != 96 || wide.x30 != 23 || wide.bytes[72] != 17) return 4;
  RegisterState cursor;
  cursor.x3 = 64;
  if (!pair_update(cursor) || cursor.x3 != 80 || cursor.x30 != cursor.link || cursor.sp != 96) return 18;
  cursor.x3 = 72;
  if (pair_update(cursor) || cursor.x3 != 88 || cursor.x30 != 23 || cursor.sp != 96) return 19;
  RegisterState partial;
  partial.fault = true;
  try {
    (void)pair_update(partial);
    return 20;
  } catch (const Fault&) {
    if (partial.x3 != 16 || partial.sp != 80 || partial.loads ||
        partial.bytes[16] != 17 || partial.bytes[24] != 0) return 21;
  }
  RegisterState interrupted;
  interrupted.fault = true;
  try {
    (void)pair_guard(interrupted);
    return 5;
  } catch (const Fault&) {
    if (interrupted.loads || interrupted.sp != 64 || interrupted.bytes[16] != 17 ||
        interrupted.bytes[20] != 0) return 6;
  }
}
)cpp";
  source.close();
  Require(source.good(), "writing pair execution fixture");
  RunChecked({"ccache", "clang++", "-std=c++20", "-I", include.string(), "-c", "pairs.cc", "-o", "pairs.o"});
  RunChecked({"clang++", "pairs.o", "-o", "pairs"});
  RunChecked({"./pairs"});
}

using Files = std::map<string, string>;

Files Export(const string& cli, const string& image, const Examples& examples, bool strict) {
  std::size_t written = 0, checked = 0, regions = 0;
  for (const auto& test : examples) {
    written += test.refusal.empty();
    checked += !test.registers.empty();
    regions += !test.stop_target.empty();
  }
  const auto directory = image + (strict ? "-strict" : "-normal");
  std::vector<string> args{cli, "d", "--json", image, "-o", directory,
                           "--target-profile", "arm64+pauth+lor+rcpc2"};
  if (strict) args.push_back("--require-complete");
  const int code = !written || (strict && written != examples.size()) ? 3 : 0;
  const auto report = Json::parse(RunChecked(args, code));
  auto manifest = Json::parse(Read(fs::path(directory) / "manifest.json"));
  Rows rows;
  for (const auto& row : manifest.at("entries")) {
    const auto name = row.at("symbol").get<string>();
    Require(row.at("id") == "function_" + std::to_string(rows.size()) &&
                rows.emplace(name, row).second, row.dump());
  }
  if (!strict && rows.contains("pair_guard")) ExecutePairStores(directory, rows);
  manifest.erase("entries");
  std::set<string> paths{"manifest.json"};
  // The fixed-image fixtures have unique entries. Dispatch artifacts
  // belong to the directory manifest, not the CLI summary.
  std::size_t adapters = 0, sites = 0, modules = 0, module_sites = 0;
  bool chainable = true;
  for (const auto& [name, row] : rows) {
    if (!row.contains("open_adapter")) continue;
    ++adapters;
    const auto& boundary = row.at("semantic_verification").at("call_boundary");
    chainable &= boundary.at("resume_proof") != "unverified";
    const auto calls = row.at("call_summary").at("calls").size();
    Require(boundary.at("sites") == calls, boundary.dump());
    sites += calls;
    if (boundary.contains("modular_relation")) {
      Require(boundary.at("modular_relation").at("requests") == calls, boundary.dump());
      ++modules;
      module_sites += calls;
    }
  }
  if (adapters) {
    const auto& dispatch = manifest.at("open_dispatch");
    Require(dispatch.at("entries") == adapters && dispatch.at("path") == "open_dispatch.inc" &&
            dispatch.at("miss") == "unchanged_state" && dispatch.contains("chain") == chainable,
            dispatch.dump());
    paths.insert("open_dispatch.inc");
    if (chainable) {
      const auto& chain = dispatch.at("chain");
      Require(chain.at("path") == "open_chain.inc" && chain.at("termination") == "unproved" &&
              chain.at("abrupt") == "propagate", chain.dump());
      paths.insert("open_chain.inc");
    }
    const Json coverage{{"scope", "emitted_open_adapters"}, {"adapters", adapters},
                        {"static_sites", sites}, {"conditional_modules", modules},
                        {"conditional_sites", module_sites}};
    Require(manifest.at("open_verification") == coverage, manifest.at("open_verification").dump());
    manifest.erase("open_verification");
    manifest.erase("open_dispatch");
  }
  Require(manifest == report && rows.size() == examples.size() &&
              report.at("functions") == examples.size(), manifest.dump() + " vs " + report.dump());

  for (const auto& test : examples) {
    const auto& row = rows.at(test.name);
    const auto id = row.at("id").get<string>();
    if (row.contains("reading")) {
      Require(!test.refusal.empty() && row.at("reading").at("path") == id + ".reading.txt" &&
              row.at("reading").at("executable") == false, row.dump());
      paths.insert(id + ".reading.txt");
    }
    if (row.contains("open_adapter")) {
      Require(!test.refusal.empty() && row.at("open_adapter").at("path") == id + ".open.inc" &&
              row.at("semantic_verification").at("strict") == false, row.dump());
      paths.insert(id + ".open.inc");
    }
    const auto& verification = row.at("semantic_verification");
    if (test.name == "guarded") Require(verification.contains("state_leaf"), row.dump());
    if (test.name == "with_table") {
      const auto& prefix = verification.at("unwind_prefix");
      const auto path = id + ".unwind-prefix.inc";
      Require(!verification.contains("state_leaf") && !row.contains("open_adapter") &&
              prefix.at("requests") == 0 && prefix.at("handlers_verified") == false &&
              prefix.at("global_dispatch") == false && prefix.at("path") == path &&
              Read(fs::path(directory) / path).find("env.return_to(s,") != string::npos, row.dump());
      paths.insert(path);
    }
    if (verification.contains("state_leaf")) {
      const auto& leaf = verification.at("state_leaf");
      const auto path = id + ".state-leaf.inc";
      Require(!test.refusal.empty() && test.stop_target.empty() && !row.contains("open_adapter") &&
              verification.at("strict") == false && !verification.contains("call_boundary") &&
              leaf.at("path") == path && leaf.at("scope") == "leaf_machine_state" &&
              leaf.at("global_dispatch") == false && leaf.at("requests") == 0 &&
              leaf.at("tails") == 0 && leaf.at("return_sites").get<unsigned>() > 0 &&
              Read(fs::path(directory) / path).find("env.return_to(s,") != string::npos, row.dump());
      paths.insert(path);
    }
    Require(!row.contains("observations") && !row.contains("diagnostic_only") &&
                !row.contains("body_interface") &&
                row.contains("checked_return") == !test.registers.empty() &&
                row.contains("entry_region") == !test.stop_target.empty(), row.dump());
    if (test.refusal.empty()) {
      Require(!row.contains("refused") && row.at("source") == id + ".pseudo.c", row.dump());
      paths.insert(id + ".pseudo.c");
      continue;
    }
    Require(row.at("refused") == test.refusal && row.contains("byte_offset") &&
                row.contains("stage") && !row.contains("source") && !row.contains("instructions") &&
                !row.contains("stateful_interface"), row.dump());
    for (const auto* key : {"stateful_calls", "scalar_projection", "address_inputs",
                            "forwarded_address_inputs", "derived_address_inputs", "address_arguments", "address_steps",
                            "argument_layouts", "parameter_layouts", "element_layouts", "address_fields",
                            "field_extensions", "field_updates", "local_address_uses", "local_dereferences",
                            "returned_addresses", "return_address_uses"})
      Require(!row.contains(key), row.dump());
    if (test.refusal == unproven)
      Require(row.at("byte_offset") == test.stop_offset, row.dump());
    if (!test.registers.empty()) {
      CheckBody(test, row, rows, directory);
      paths.insert(id + ".checked.inc");
    }
    if (!test.stop_target.empty()) {
      CheckRegion(test, row, rows, directory);
      paths.insert(id + ".entry.inc");
    }
  }
  Require(report.at("written") == written && report.at("refused") == examples.size() - written,
          report.dump());
  Count(report, "checked_returns", checked);
  Count(report, "entry_regions", regions);
  Files files;
  for (const auto& file : fs::directory_iterator(directory)) {
    const auto path = file.path().filename().string();
    Require(file.is_regular_file() && paths.erase(path) == 1, "unexpected export: " + path);
    files.emplace(path, Read(file.path()));
  }
  Require(paths.empty(), "missing exported files");
  return files;
}

void ExecuteTails(const fs::path& directory, const Rows& rows) {
  std::ofstream source("tails.cc");
  source << R"cpp(
#include <array>
#include <cstdint>
#include <initializer_list>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
struct RegisterState {
  u64 sp = 96, x0 = 1, x1 = 17, x3 = 16, x9 = 0, x30 = 1234;
  std::array<u64, 2> vectors[32]{};
  u64 saved[2]{};
  unsigned writes = 0;
  bool fault_second = false;
  bool local_write = false;
  template<int Bits> void store_le(u64 address, u64 value, bool stack, bool) {
    if (stack) {
      if (Bits != 64 || (address != 80 && address != 64)) throw 1;
      saved[(address - 64) / 16] = value;
    } else {
      if (Bits != 32 || address != (local_write && !writes ? x0 : x3) || value != x1) throw 2;
      ++writes;
      if (fault_second && writes == 2) throw 4;
      if (address == 80 || address == 64) saved[(address - 64) / 16] = value;
    }
  }
  template<int Bits> u64 load_le(u64 address, bool stack, bool) {
    if (!stack || Bits != 64 || (address != 80 && address != 64)) throw 3;
    return saved[(address - 64) / 16];
  }
};
)cpp";
  source << Read(directory / rows.at("strict_child").at("source").get<string>()) << '\n';
  source << Read(directory / rows.at("write_child").at("source").get<string>()) << '\n';
  for (auto name : {"inner", "tail_direct", "tail_register", "tail_chain", "tail_loop", "tail_restore", "tail_twice",
                    "tail_after_checked", "write_tail", "call_write_tail",
                    "tail_vector"}) {
    const auto& checked = rows.at(name).at("checked_return");
    source << Read(directory / checked.at("path").get<string>()) << '\n'
           << "constexpr auto " << name << " = &" << checked.at("entry").get<string>() << ";\n";
  }
  source << R"cpp(
int main() {
  for (auto run : {tail_direct, tail_register, tail_chain, tail_loop, tail_restore, tail_twice}) {
    RegisterState clean;
    if (!run(clean) || clean.sp != 96 || clean.x30 != 1234 ||
        clean.writes != (run == tail_restore || run == tail_twice ? 2u : 1u)) return 1;
    RegisterState damaged;
    damaged.x3 = 80;
    // A damaged parent must stop before the child's second visible store.
    if (run(damaged) || damaged.sp != 96 || damaged.x30 != 17 || damaged.writes != 1) return 2;
  }
  RegisterState child;
  for (auto run : {write_tail, call_write_tail}) {
    RegisterState s;
    s.local_write = true;
    s.x0 = 40;
    if (!run(s) || s.writes != 2 || s.x30 != 1234 || s.sp != 96) return 8;
    RegisterState corrupt;
    corrupt.local_write = true;
    corrupt.x0 = run == write_tail ? 80 : 64;
    if (run(corrupt) || corrupt.writes != 1 || corrupt.x30 != 17 ||
        corrupt.sp != (run == write_tail ? 96 : 80)) return 9;
  }
  RegisterState enclosing;
  enclosing.local_write = true;
  enclosing.x0 = 40;
  enclosing.x3 = 80;
  if (call_write_tail(enclosing) || enclosing.writes != 2 || enclosing.x30 != 17 ||
      enclosing.sp != 96) return 10;
  RegisterState fault;
  fault.x0 = 40;
  fault.local_write = true;
  fault.fault_second = true;
  try { (void)write_tail(fault); return 11; }
  catch (int code) { if (code != 4 || fault.writes != 2 || fault.sp != 96 || fault.x30 != 1234) return 12; }
  RegisterState mixed;
  if (!tail_after_checked(mixed) || mixed.x0 != 8 || mixed.writes != 1) return 6;
  mixed.x3 = 80;
  if (tail_after_checked(mixed) || mixed.x0 != 8 || mixed.x30 != 17 || mixed.writes != 2) return 7;
  child.x3 = 64;
  if (tail_twice(child) || child.sp != 80 || child.x30 != 17 || child.writes != 1) return 3;
  RegisterState vector;
  vector.vectors[9] = {123, 456};
  if (!tail_vector(vector) || vector.writes != 2 || vector.vectors[9][1] != 0) return 4;
  vector.x3 = 80;
  if (tail_vector(vector) || vector.writes != 3 || vector.vectors[9][0] != 17 ||
      vector.sp != 96 || vector.x30 != 1234) return 5;
}
)cpp";
  source.close();
  Require(source.good(), "writing checked tail fixture");
  const auto include = fs::canonical(__FILE__).parent_path().parent_path().parent_path() / "include";
  RunChecked({"ccache", "clang++", "-std=c++20", "-I", include.string(), "-c", "tails.cc", "-o", "tails.o"});
  RunChecked({"clang++", "tails.o", "-o", "tails"});
  RunChecked({"./tails"});
}

void CheckFrameContinuation(const string& cli, bool reverse) {
  const string save = "sub sp,sp,#32\nstr x30,[sp,#24]\nstr x3,[sp]\n";
  const string reload = "ldr x0,[sp]\nldr x30,[sp,#24]\nadd sp,sp,#32\nret";
  Examples examples{
      {"write_index", save_link + "str x1,[x0,x2]\n" + restore_link},
      {"copy_pair", "ldr x8,[x1]\nstr x8,[x0]\nstr x2,[x0,#8]\nret"},
      {"read_local", save + "mov x1,sp\nbl copy_pair\n" + reload},
      {"write_save", save + "add x0,sp,#24\nbl copy_pair\n" + reload},
      {"local", save + "mov x0,sp\nbl write_index\n" + reload},
      {"joined", save + "mov x0,sp\ncbz x4,1f\nadd x0,sp,#8\n1: bl write_index\n" + reload},
      {"mixed", save + "cbz x4,1f\nmov x0,sp\n1: bl write_index\n" + reload},
      {"release_at", "add x0,x0,x2\nstlr x1,[x0]\nret"},
      {"combined", save + "cbz x4,1f\nmov x0,sp\n1: bl write_index\n"
                         "mov x0,sp\nbl release_at\n" + reload},
      {"combined_save", save + "bl write_index\nadd x0,sp,#24\nbl release_at\n" + reload},
      {"combined_open", save + "bl write_index\ncbz x4,1f\nmov x0,sp\n1: bl release_at\n" + reload},
      {"mixed_select", save + "add x5,sp,#8\ncsel x0,x0,x5,eq\nbl write_index\n" + reload},
      {"mixed_save", save + "cbz x4,1f\nadd x0,sp,#24\n1: bl write_index\n" + reload},
      {"mixed_past", save + "cbz x4,1f\nadd x0,sp,#32\n1: bl write_index\n" + reload},
      {"save_base", save + "add x0,sp,#24\nbl write_index\n" + reload},
      {"joined_save", save + "mov x0,sp\ncbz x4,1f\nadd x0,sp,#24\n1: bl write_index\n" + reload},
      {"past", save + "add x0,sp,#32\nbl write_index\n" + reload}};
  if (reverse) std::ranges::reverse(examples);
  const string image = reverse ? "local_reverse" : "local_forward";
  Assemble(image, examples);
  const auto directory = fs::path(image + "-out");
  RunChecked({cli, "d", "--json", image, "-o", directory.string(), "--require-complete"}, 3);
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  Rows rows;
  for (const auto& row : manifest.at("entries")) rows.emplace(row.at("symbol").get<string>(), row);
  Require(rows.at("read_local").contains("checked_return"), rows.at("read_local").dump());
  for (auto name : {"save_base", "joined_save", "past", "write_save", "mixed_save", "mixed_past",
                    "combined_save", "combined_open"})
    Require(!rows.at(name).contains("checked_return"), rows.at(name).dump());
  const auto& combined = rows.at("combined");
  Require(combined.at("refused") == unproven && combined.contains("checked_return"), combined.dump());
  const auto& sites = combined.at("checked_return").at("observations").at("stack_aliases");
  Require(sites.size() == 2 && sites.at(0).at("possible_frame_arguments") == Json::array({0}) &&
          sites.at(1).at("local_frame_arguments") == Json::array({0}) &&
          !sites.at(1).at("known_footprint").get<bool>(), sites.dump());
  for (auto name : {"mixed", "mixed_select"}) {
    const auto& row = rows.at(name);
    Require(row.at("refused") == unproven && row.contains("checked_return"), row.dump());
    const auto& alias = row.at("checked_return").at("observations").at("stack_aliases").at(0);
    const auto locals = name == string("mixed_select") ? Json::array({5}) : Json::array();
    Require(alias.at("possible_frame_arguments") == Json::array({0}) &&
            alias.value("local_frame_arguments", Json::array()) == locals &&
            !alias.at("known_footprint").get<bool>(), alias.dump());
  }
  for (auto name : {"local", "joined"}) {
    const auto& row = rows.at(name);
    Require(row.at("refused") == unproven && row.contains("checked_return"), row.dump());
    const auto& alias = row.at("checked_return").at("observations").at("stack_aliases").at(0);
    Require(alias.at("local_frame_arguments") == Json::array({0}) &&
            !alias.at("known_footprint").get<bool>(), alias.dump());
  }
  if (reverse) return;
  std::ofstream out("frame.cc");
  out << R"cpp(
#include <cstdint>
using u64 = std::uint64_t;
using u32 = std::uint32_t;
struct RegisterState {
  u64 x0 = 0, x1 = 91, x2 = 0, x3 = 17, x4 = 0, x30 = 123, sp = 96;
  u64 words[12]{};
  unsigned reads = 0, writes = 0;
  bool fault = false;
  template<int Bits> void store_release_le(u64 p, u64 v, bool stack, bool tagged) {
    if (stack || !tagged || writes != 4 || reads != 1 || sp != 64) throw 3;
    if (fault) throw 4;
    store_le<Bits>(p, v, stack, tagged);
  }
  template<int Bits> void store_le(u64 p, u64 v, bool, bool) {
    if (Bits != 64 || p >= 96 || p % 8) throw 1;
    words[p/8] = v;
    ++writes;
  }
  template<int Bits> u64 load_le(u64 p, bool, bool) {
    if (Bits != 64 || p >= 96 || p % 8) throw 2;
    ++reads;
    return words[p/8];
  }
};
)cpp";
  out << Read(directory / rows.at("release_at").at("source").get<string>()) << '\n';
  for (auto name : {"write_index", "local", "joined", "mixed", "combined"}) {
    const auto& checked = rows.at(name).at("checked_return");
    out << Read(directory / checked.at("path").get<string>()) << "\nconstexpr auto run_" << name
        << " = &" << checked.at("entry").get<string>() << ";\n";
  }
  out << R"cpp(
int main() {
  for (unsigned trial = 0; trial < 3; ++trial) {
    RegisterState s;
    s.x2 = trial == 1 ? 24 : 0;
    s.fault = trial == 2;
    try {
      if (run_combined(s) != (trial == 0) || s.fault || s.writes != 5 || s.reads != 3 ||
          s.sp != 96 || s.x30 != (trial == 1 ? 91 : 123) ||
          s.x0 != (trial == 1 ? 17 : 91)) return 6;
    } catch (int code) {
      if (!s.fault || code != 4 || s.sp != 64 || s.writes != 4 || s.reads != 1) return 7;
    }
  }
  for (unsigned trial = 0; trial < 5; ++trial) {
    RegisterState s;
    s.x4 = trial == 0;
    s.x0 = trial < 2 ? 16 : 88;
    if (trial == 3) s.x1 = s.x30;
    if (trial == 4) {
      s.x0 = 48;
      if (run_mixed(s) || s.writes != 4 || s.reads != 1 ||
          s.sp != 64 || s.x30 != 91 || s.x0 != 48) return 5;
      continue;
    }
    if (run_mixed(s) != (trial != 2) || s.writes != 4 || s.reads != 3 ||
        s.sp != 96 || s.x30 != (trial == 2 ? 91 : 123) ||
        s.x0 != (trial == 0 ? 91 : 17) || s.words[2] != (trial == 1 ? 91 : 0)) return 4;
  }
  for (unsigned trial = 0; trial < 5; ++trial) {
    RegisterState s;
    s.x4 = trial == 4;
    s.x2 = trial == 1 ? 24 : trial == 2 ? -16ull : 0;
    const bool ok = (trial < 3 ? run_local : run_joined)(s);
    if (ok != (trial != 1 && trial != 2) || s.writes != 4) return 1;
    if (trial == 2) {
      if (s.sp != 64 || s.x30 != 91 || s.reads != 1 || s.x0 != 64) return 2;
    } else if (s.sp != 96 || s.reads != 3 || s.x30 != (trial == 1 ? 91 : 123) ||
               s.x0 != (trial == 1 || trial == 4 ? 17 : 91)) return 3;
  }
}
)cpp";
  out.close();
  Require(out.good(), "writing local frame fixture");
  RunChecked({"ccache", "clang++", "-std=c++20", "-c", "frame.cc", "-o", "frame.o"});
  RunChecked({"clang++", "frame.o", "-o", "frame"});
  RunChecked({"./frame"});
}

void CheckDispatchContinuation(const string& cli, bool reverse) {
  Examples examples{
      {"leaf", "add x0,x0,#1\nret"},
      {"choose", save_link + "blr x1\nadd x0,x0,#2\n" + restore_link},
      {"seed", save_link + "adr x1,leaf\nbl choose\n" + restore_link},
      {"relay", save_link + "bl choose\nadd x0,x0,#4\n" + restore_link},
      {"outer", save_link + "bl relay\nadd x0,x0,#8\n" + restore_link},
      {"unknown", save_link + "blr x2\n" + restore_link},
      {"blocked", save_link + "bl unknown\n" + restore_link}};
  if (reverse) std::ranges::reverse(examples);
  const string image = reverse ? "dispatch_reverse" : "dispatch_forward";
  Assemble(image, examples);
  const auto directory = fs::path(image + "-out");
  RunChecked({cli, "d", "--json", image, "-o", directory.string(), "--require-complete"}, 3);
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  Rows rows;
  for (const auto& row : manifest.at("entries")) rows.emplace(row.at("symbol").get<string>(), row);
  const auto& choose = rows.at("choose");
  Require(choose.contains("checked_return") && choose.contains("guarded_dispatch") &&
          choose.at("checked_return").at("requires_target_match") &&
          choose.at("refused") == "unproven_register_target", choose.dump());
  for (auto name : {"unknown", "blocked"})
    Require(!rows.at(name).contains("checked_return"), rows.at(name).dump());
  for (auto name : {"relay", "outer"}) {
    const auto& row = rows.at(name);
    const auto& child = rows.at(row.at("symbol") == "outer" ? "relay" : "choose");
    Require(row.at("refused") == unproven && row.contains("checked_return") &&
            row.at("checked_return").at("checked_dependencies") ==
                Json::array({child.at("checked_return").at("entry")}), row.dump());
  }
  if (reverse) return;
  std::ofstream out("dispatch.cc");
  out << R"cpp(
#include <cstdint>
using u64 = std::uint64_t;
using u32 = std::uint32_t;
struct RegisterState {
  u64 sp = 64, x0 = 0, x1 = 0, x30 = 123, memory[4]{};
  unsigned loads = 0;
  template<int Bits> void store_le(u64 p, u64 v, bool, bool) {
    if (Bits != 64 || p >= 64 || p % 16) throw 1;
    memory[p/16] = v;
  }
  template<int Bits> u64 load_le(u64 p, bool, bool) {
    if (Bits != 64 || p >= 64 || p % 16) throw 2;
    ++loads;
    return memory[p/16];
  }
};
)cpp";
  out << Read(directory / rows.at("leaf").at("source").get<string>()) << '\n';
  for (auto name : {"choose", "relay", "outer"})
    out << Read(directory / rows.at(name).at("checked_return").at("path").get<string>()) << '\n';
  out << "constexpr auto run = &" << rows.at("outer").at("checked_return").at("entry").get<string>()
      << ";\nconstexpr u64 target = " << rows.at("leaf").at("va") << "ull;\n"
      << R"cpp(
int main() {
  RegisterState accepted;
  accepted.x1 = target;
  if (!run(accepted) || accepted.x0 != 15 || accepted.sp != 64 ||
      accepted.x30 != 123 || accepted.loads != 3) return 1;
  RegisterState rejected;
  rejected.x1 = target + 4;
  if (run(rejected) || rejected.x0 || rejected.sp != 16 ||
      rejected.x30 != rejected.memory[1] || rejected.loads) return 2;
}
)cpp";
  out.close();
  Require(out.good(), "writing nested dispatch fixture");
  RunChecked({"ccache", "clang++", "-std=c++20", "-c", "dispatch.cc", "-o", "dispatch.o"});
  RunChecked({"clang++", "dispatch.o", "-o", "dispatch"});
  RunChecked({"./dispatch"});
}

void CheckSharedEnvironment(const string& cli, bool big) {
  const string image = big ? "shared-be" : "shared-le";
  std::ofstream out(image + ".S");
  out << R"asm(
.text
.macro begin name
.global \name
.type \name,%function
\name:
.endm
.macro end name
.size \name,.-\name
.endm
begin outer
  add x0,x0,#3
  b inner
end outer
.hidden inner
begin inner
  b local_service
end inner
.hidden local_service
begin local_service
  svc #4
  add x0,x0,#5
  ret
end local_service
begin unbound
  b public_service
end unbound
begin public_service
  svc #4
  ret
end public_service
begin ordinary
  str x30,[sp,#-16]!
  bl inner
  ldr x30,[sp],#16
  ret
end ordinary
begin split_service
  cbz x0,1f
  svc #2
  ret
1: b local_service
end split_service
begin followed_service
  svc #2
  b local_service
end followed_service
)asm";
  out.close();
  Require(out.good(), "writing shared supervisor fixture");
  RunChecked({"ccache", "clang", big ? "--target=aarch64_be-linux-gnu" : "--target=aarch64-linux-gnu",
              "-c", image + ".S", "-o", image + ".o"});
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-shared", "-o", image, image + ".o"});
  const auto dir = fs::path(image + "-out");
  RunChecked({cli, "d", "--json", image, "-o", dir.string(), "--require-complete"}, 3);
  Rows rows;
  const auto manifest = Json::parse(Read(dir / "manifest.json"));
  for (const auto& row : manifest.at("entries")) rows.emplace(row.at("symbol").get<string>(), row);
  Require(!rows.at("followed_service").contains("source") &&
          rows.at("followed_service").contains("checked_return"), rows.at("followed_service").dump());
  for (const auto& [from, to] : {std::pair{"outer", "inner"}, {"inner", "local_service"},
                                {"split_service", "local_service"}}) {
    const auto& row = rows.at(from);
    const auto& summary = row.at("call_summary");
    Require(row.contains("source") && summary.at("entry_guarantees").empty() &&
            summary.at("calls").at(0).at("tail") &&
            Read(dir / row.at("source").get<string>()).find("return " + rows.at(to).at("id").get<string>() +
                                                           "(s);") != string::npos, row.dump());
  }
  Require(!rows.at("unbound").contains("source") && !rows.at("ordinary").contains("source") &&
          rows.at("ordinary").at("refused") == unproven && rows.at("ordinary").contains("checked_return"),
          manifest.dump());
}

void CheckEnvironment(const string& cli, bool reverse) {
  Examples examples{
      {"after_tail", save_link + "bl outer_service\nadd x0,x0,#9\n" + restore_link},
      {"outer_service", "mov x8,#221\nb prepare_service"},
      {"prepare_service", "add x8,x8,#1\nb raw_service"},
      {"raw_service", "svc #7\nret"},
      {"bad_service_frame", "sub sp,sp,#16\nb raw_service"},
      {"bad_service_link", "mov x30,x0\nb raw_service"},
      {"bypass_service", "cbz x0,1f\nmov x8,#222\nb raw_service\n1: ret"},
      {"bad_bypass", "cbz x0,1f\nb raw_service\n1: mov x19,x0\nret"},
      {"select_service", "cbz x0,1f\nb outer_service\n1: b raw_service"},
      {"mixed_service", "svc #2\nb raw_service"},
      {"separate_service", "cbz x0,1f\nsvc #2\nret\n1: b raw_service"},
      {"separate_many", "cbz x0,1f\ncbz x8,2f\nsvc #2\nret\n1: b raw_service\n2: b outer_service"},
      {"joined_service", "cbz x0,1f\nsvc #2\n1: b raw_service"},
      {"loop_service", "1: cbz x0,2f\nsvc #2\nb 1b\n2: b raw_service"},
      {"mixed_unbalanced", "sub sp,sp,#16\nsvc #2\nb raw_service"},
      {"mixed_wrong", "hvc #2\nb raw_service"},
      {"mixed_ordinary", "svc #2\nstr x30,[sp,#-16]!\nbl raw_service\nldr x30,[sp],#16\nb raw_service"},
      {"last_request", save_link + "bl service\nldr x30,[sp],#16\nsvc #3\nret"},
      {"live_request", save_link + "bl service\nsvc #4\n" + restore_link},
      {"select_number", "mov x8,#222\nret"},
      {"prepared_request", save_link + "bl select_number\nldr x30,[sp],#16\nsvc #0\nret"},
      {"invoke_prepared", save_link + "bl prepared_request\nadd x0,x0,#7\n" + restore_link},
      {"late_call", "svc #3\n" + save_link + "bl select_number\n" + restore_link},
      {"invoke_late", save_link + "bl late_call\n" + restore_link},
      {"write_first", "str x0,[x8]\nret"},
      {"writer_break", save_link + "bl write_first\ncbz x0,1f\nbrk #37\n1: " + restore_link},
      {"writer_undefined", save_link + "str x0,[x8]\ncbz x0,1f\nudf #42\n1: " + restore_link},
      {"writer_stop", save_link + "bl write_first\nbrk #37"},
      {"after_write", save_link + "bl write_first\nldr x30,[sp],#16\nsvc #3\nret"},
      {"alternate_request", "cbz x0,1f\nsvc #3\nret\n1: " + save_link + "bl service\n" + restore_link},
      {"reply_loop", "1: " + save_link + "bl service\nldr x30,[sp],#16\nsvc #3\ncbnz x0,1b\nret"},
      {"reply_join", "cbz x0,1f\nsvc #3\n1: " + save_link + "bl service\n" + restore_link},
      {"reply_writer", save_link + "svc #5\nbl write_first\n" + restore_link},
      {"reply_closed_tail", save_link + "svc #5\nldr x30,[sp],#16\nb write_first"},
      {"reply_closed_value", save_link + "cbz x0,1f\nsvc #5\n1: ldr x30,[sp],#16\nb select_number"},
      {"reply_bad_tail", save_link + "svc #5\nb write_first"},
      {"reply_other_tail", save_link + "hvc #5\nldr x30,[sp],#16\nb write_first"},
      {"reply_bad_frame", "str x30,[sp,#-8]!\nsvc #5\nbl service\nldr x30,[sp],#8\nret"},
      {"reply_other", save_link + "hvc #5\nbl service\n" + restore_link},
      {"reply_depths", save_link + "svc #5\nbl service\nsub sp,sp,#16\nbl service\n"
                       "add sp,sp,#16\n" + restore_link},
      {"last_hypervisor", save_link + "bl service\nldr x30,[sp],#16\nhvc #3\nret"},
      {"wrong_environment", "hvc #7\nret"},
      {"tail_wrong", "b wrong_environment"},
      {"tail_partial", "b only_stop"},
      {"invoke", save_link + "bl service\nadd x0,x0,#7\n" + restore_link},
      {"service", "mov x8,#222\nsvc #0\nret"},
      {"twice", save_link + "bl service\nbl service\n" + restore_link},
      {"unused", "svc #7\nret"},
      {"conditional", "mov x8,#222\nsvc #0\ncbnz x0,1f\nret\n1: mov x8,#87\nsvc #5"},
      {"resume", save_link + "bl conditional\nadd x0,x0,#9\n" + restore_link},
      {"only_stop", "mov x8,#42\nsvc #2"},
      {"advance_post", save_link + "str x0,[x8],#8\n" + restore_link},
      {"advance_pre", save_link + "str x0,[x8,#8]!\n" + restore_link},
      {"unbalanced", "sub sp,sp,#16\nbl service\nret"},
      {"other_exit", "svc #0\ncbnz x0,1f\nret\n1: udf #1"},
      {"ambiguous_exit", save_link + "bl other_exit\n" + restore_link}};
  if (reverse) std::ranges::reverse(examples);
  const string image = reverse ? "environment_reverse" : "environment";
  Assemble(image, examples);
  const auto directory = fs::path(image + "-out");
  RunChecked({cli, "d", "--json", image, "-o", directory.string(), "--require-complete"}, 3);
  const auto manifest = Json::parse(Read(directory / "manifest.json"));
  Rows rows;
  for (const auto& row : manifest.at("entries")) rows.emplace(row.at("symbol").get<string>(), row);
  const auto& service = rows.at("service");
  for (auto name : {"outer_service", "prepare_service", "bypass_service", "select_service",
                    "separate_service", "separate_many"}) {
    const auto& row = rows.at(name);
    Require(row.contains("source") && !row.contains("mapping_requests") &&
            row.at("call_summary").at("entry_guarantees").empty() &&
            row.at("call_summary").at("calls").at(0).at("tail"), row.dump());
  }
  const auto& outer = rows.at("outer_service");
  const auto& after = rows.at("after_tail");
  Require(outer.at("checked_return").at("state_body") == outer.at("source") &&
          after.at("refused") == unproven && !after.contains("source") &&
          after.at("checked_return").at("checked_dependencies") ==
              Json::array({outer.at("checked_return").at("entry")}), after.dump());
  for (auto name : {"bad_service_frame", "bad_service_link", "bad_bypass",
                    "mixed_service", "tail_wrong", "tail_partial"})
    Require(!rows.at(name).contains("source"), rows.at(name).dump());
  Require(service.contains("source") && service.contains("checked_return"), service.dump());
  const auto& guard = service.at("checked_return");
  for (auto name : {"writer_break", "writer_undefined"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && row.contains("checked_return") &&
            row.at("checked_return").at("registers") == Json::array({30}), row.dump());
  }
  Require(!rows.at("writer_stop").contains("checked_return"), rows.at("writer_stop").dump());
  const auto& prepared = rows.at("prepared_request");
  const auto& caller = rows.at("invoke_prepared");
  Require(prepared.contains("source") && prepared.contains("checked_return") &&
          prepared.at("checked_return").at("state_body") == prepared.at("source") &&
          !caller.contains("source") && caller.at("checked_return").at("checked_dependencies") ==
              Json::array({prepared.at("checked_return").at("entry")}), prepared.dump());
  Require(!rows.at("invoke_late").contains("checked_return") &&
          !rows.at("late_call").contains("checked_return"), rows.at("late_call").dump());
  for (auto name : {"mixed_service", "joined_service", "loop_service"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && row.at("refused") == unproven && row.contains("checked_return"),
            row.dump());
    const auto& checked = row.at("checked_return");
    Require(checked.at("registers") == guard.at("registers") &&
            checked.at("vector_low64") == guard.at("vector_low64") &&
            checked.at("checked_dependencies") == Json::array({rows.at("raw_service").at("checked_return").at("entry")}),
            checked.dump());
  }
  for (auto name : {"mixed_unbalanced", "mixed_wrong", "reply_bad_frame",
                    "reply_other", "last_hypervisor", "reply_bad_tail", "reply_other_tail"})
    Require(!rows.at(name).contains("source") && !rows.at(name).contains("checked_return"), rows.at(name).dump());
  for (auto name : {"reply_closed_tail", "reply_closed_value"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && row.contains("checked_return"), row.dump());
    const auto& checked = row.at("checked_return");
    Require(checked.at("registers") == guard.at("registers") &&
            checked.at("vector_low64") == guard.at("vector_low64") &&
            !checked.contains("call_frame_checks") && !checked.contains("checked_dependencies"), row.dump());
  }
  for (auto name : {"mixed_ordinary", "reply_loop", "reply_join", "reply_writer", "reply_depths"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && row.contains("checked_return"), row.dump());
    const auto& checked = row.at("checked_return");
    const string symbol = name;
    const int offset = symbol == "reply_loop" ? 4 : symbol == "reply_join" ? 12 : 8;
    auto frames = Json::array({{{"byte_offset", offset}, {"stack_offset", -16}, {"platform_register", 18}}});
    if (symbol == "reply_depths")
      frames.push_back({{"byte_offset", 16}, {"stack_offset", -32}, {"platform_register", 18}});
    Require(checked.at("call_frame_checks") == frames &&
            checked.contains("checked_dependencies") == (symbol != "reply_writer") &&
            checked.at("registers") == guard.at("registers"), row.dump());
  }
  Require(guard.at("state_body") == service.at("source") &&
          guard.at("registers") == Json::array({18,19,20,21,22,23,24,25,26,27,28,29,30}) &&
          guard.at("vector_low64") == Json::array({8,9,10,11,12,13,14,15}), guard.dump());
  for (auto name : {"last_request", "live_request", "alternate_request", "after_write"}) {
    const auto& row = rows.at(name);
    Require(!row.contains("source") && row.contains("checked_return"), row.dump());
    const auto& checked = row.at("checked_return");
    Require(checked.at("registers") == guard.at("registers") &&
            checked.at("vector_low64") == guard.at("vector_low64") &&
            !checked.contains("call_frame_checks") &&
            checked.contains("checked_dependencies") == (name != string("after_write")), row.dump());
  }
  for (auto name : {"invoke", "twice", "last_request", "live_request", "alternate_request"}) {
    const auto& row = rows.at(name);
    Require(row.at("refused") == unproven && row.at("recovery_level") == "interface" &&
            row.at("checked_return").at("checked_dependencies") == Json::array({guard.at("entry")}),
            row.dump());
  }
  const auto& region = rows.at("conditional");
  Require(region.at("recovery_level") == "partial" && region.at("refused") == "fallthrough_outside" &&
          region.at("checked_return").at("incomplete_before") == 20 &&
          rows.at("resume").at("checked_return").at("checked_dependencies") ==
              Json::array({region.at("checked_return").at("entry")}), region.dump());
  for (auto name : {"unused", "unbalanced", "other_exit", "ambiguous_exit", "only_stop"})
    Require(!rows.at(name).contains("checked_return"), rows.at(name).dump());
  if (reverse) return;
  const auto scratch = fs::path(image + "-scratch");
  RunChecked({cli, "d", "--json", image, "-o", scratch.string(), "--require-complete",
              "--target-profile", "arm64+x18-scratch"}, 3);
  const auto alternate = Json::parse(Read(scratch / "manifest.json"));
  const auto& entries = alternate.at("entries");
  const auto writer = std::ranges::find_if(entries, [](const auto& row) {
    return row.at("symbol") == "reply_writer";
  });
  Require(writer != entries.end(), "missing caller-saved platform variant");
  const auto& frame = writer->at("checked_return");
  const auto body = Read(scratch / frame.at("path").get<string>());
  Require(frame.at("call_frame_checks") ==
              Json::array({{{"byte_offset", 8}, {"stack_offset", -16}}}) &&
          body.find("entry_x18") == string::npos, frame.dump());
  std::ofstream out("environment.cc");
  out << R"cpp(
#include <array>
#include <cstdint>
using u64 = std::uint64_t;
using u32 = std::uint32_t;
struct RegisterState {
  u64 sp = 96, x0 = 0, x8 = 0, x18 = 0, x19 = 0, x20 = 0, x21 = 0, x22 = 0, x23 = 0,
      x24 = 0, x25 = 0, x26 = 0, x27 = 0, x28 = 0, x29 = 0, x30 = 123, saved = 0;
  std::array<u64, 2> vectors[32]{};
  unsigned mode = 0, requests = 0, loads = 0;
  u64 stored = 0;
  template<int Bits> void store_le(u64 p, u64 v, bool, bool) {
    if (Bits != 64) throw 1;
    if (p == 64) { nested = v; return; }
    if (p == 88) { stored = v; return; }
    if (p != 80) throw 1;
    saved = v;
  }
  template<int Bits> u64 load_le(u64 p, bool, bool) {
    if (p == 64 && Bits == 64) return nested;
    if (Bits != 64 || p != 80) throw 2;
    ++loads;
    return saved;
  }
  [[noreturn]] void software_breakpoint(u32 immediate) { throw int(immediate); }
  [[noreturn]] void undefined_instruction(u32 immediate) { throw -int(immediate); }
  void supervisor_call(u32 immediate) {
    if (immediate == 5) {
      if (sp != 80 || loads || requests++) throw 5;
      if (mode == 1) sp -= 16;
      if (mode == 2) ++sp;
      if (mode == 3) ++x18;
      if (mode == 4) ++x20;
      if (mode == 5) saved = 987;
      if (mode == 6) ++vectors[9][0];
      return;
    }
    if (immediate == 4) {
      if (sp != 80 || loads || requests != 1) throw 4;
      ++requests;
      if (mode == 15) saved = 999;
      if (mode == 16) ++x20;
      return;
    }
    if (immediate == 3) {
      if (sp != 96 || loads != 1) throw 4;
      ++requests;
      if (mode == 10) ++vectors[15][0];
      if (mode == 11) ++x18;
      if (mode == 12) ++sp;
      if (mode == 13) ++x30;
      if (mode == 14) throw 14;
      return;
    }
    if (immediate != (via_tail ? (local_request && !requests ? 2u : 7u) : 0u)) throw 3;
    if (x8 != 222 || sp != 80 || x30 == 123) throw 3;
    x0 = 10 + ++requests;
    if (mode == 8) x0 = 0;
    vectors[9][1] = 1;
    if (mode == 9 && requests == 2) ++x30;
    switch (mode) {
      case 1: ++x30; break;
      case 2: ++sp; break;
      case 3: ++x18; break;
      case 4: ++x29; break;
      case 5: ++vectors[8][0]; break;
      case 6: saved = 456; break;
      case 7: throw 7;
    }
  }
  bool via_tail = false;
  u64 nested = 0;
  bool local_request = false;
};
)cpp";
  for (auto name : {"service", "raw_service", "prepare_service", "outer_service", "bypass_service",
                    "separate_service", "write_first", "select_number", "prepared_request"})
    out << Read(directory / rows.at(name).at("source").get<string>()) << '\n';
  out << "constexpr auto bypass = &" << rows.at("bypass_service").at("id").get<string>() << ";\n";
  out << "constexpr auto separate = &" << rows.at("separate_service").at("id").get<string>() << ";\n";
  for (auto name : {"raw_service", "mixed_service", "joined_service", "loop_service",
                    "outer_service", "after_tail", "service", "invoke", "twice", "conditional", "resume",
                    "advance_post", "advance_pre", "last_request", "after_write",
                    "prepared_request", "invoke_prepared", "live_request",
                    "writer_break", "writer_undefined", "reply_writer", "reply_loop",
                    "reply_closed_tail", "reply_closed_value"}) {
    const auto& item = rows.at(name).at("checked_return");
    out << Read(directory / item.at("path").get<string>()) << "\nconstexpr auto run_" << name
        << " = &" << item.at("entry").get<string>() << ";\n";
  }
  out << R"cpp(
int main() {
  for (bool pre : {false, true}) {
    for (bool alias : {false, true}) {
      RegisterState state;
      state.x0 = 876;
      const u64 address = alias ? 80 : 88;
      state.x8 = address - (pre ? 8 : 0);
      if ((pre ? run_advance_pre : run_advance_post)(state) == alias ||
          state.x8 != address + (pre ? 0 : 8) || state.sp != 96 || state.loads != 1 ||
          state.x30 != (alias ? 876 : 123) || state.stored != (alias ? 0 : 876)) return 9;
    }
  }
  for (unsigned mode = 0; mode <= 5; ++mode) {
    RegisterState s;
    s.x8 = 88;
    s.x0 = 75;
    s.mode = mode;
    const bool stopped = mode >= 1 && mode <= 3;
    if (run_reply_writer(s) != !mode || s.requests != 1 || s.loads != !stopped ||
        s.stored != (stopped ? 0 : 75) || s.x30 != (mode == 5 ? 987 : 123) ||
        s.sp != (stopped ? (mode == 1 ? 64 : mode == 2 ? 81 : 80) : 96)) return 43;
  }
  for (unsigned mode : {0u, 1u, 3u, 4u, 5u, 6u}) {
    for (bool writer : {false, true}) {
      RegisterState s;
      s.mode = mode;
      s.nested = 123;
      s.x0 = 75;
      s.x8 = 88;
      if ((writer ? run_reply_closed_tail(s) : run_reply_closed_value(s)) != !mode ||
          s.requests != 1 || s.loads != (mode != 1) || s.sp != (mode == 1 ? 80 : 96) ||
          s.x30 != (mode == 5 ? 987 : 123) || s.stored != (writer && !mode ? 75 : 0) ||
          s.x8 != (!writer && !mode ? 222 : 88)) return 45;
    }
  }
  RegisterState bypass_reply;
  if (!run_reply_closed_value(bypass_reply) || bypass_reply.requests ||
      bypass_reply.loads != 1 || bypass_reply.x8 != 222) return 46;
  RegisterState loop;
  loop.mode = 11;
  if (run_reply_loop(loop) || loop.requests != 2 || loop.loads != 1 ||
      loop.x30 != 123 || loop.sp != 80 || loop.x18 != 1) return 44;
  for (auto run : {run_writer_break, run_writer_undefined}) {
    for (bool trap : {false, true}) {
      for (bool overlap : {false, true}) {
        RegisterState s;
        s.x8 = overlap ? 80 : 88;
        s.x0 = trap ? 31 : 0;
        try {
          if (run(s) == overlap || trap || s.sp != 96 || s.loads != 1 ||
              s.x30 != (overlap ? 0 : 123)) return 41;
        } catch (int code) {
          if (!trap || code != (run == run_writer_break ? 37 : -42) ||
              s.loads || s.sp != 80 || (overlap ? s.saved : s.stored) != 31) return 42;
        }
      }
    }
  }
  for (bool child : {false, true}) {
    for (unsigned mode : {0u, 10u, 11u, 12u, 13u, 14u}) {
      RegisterState s;
      s.mode = mode;
      s.x0 = 555;
      s.x8 = 88;
      try {
        if ((child ? run_last_request : run_after_write)(s) != !mode || mode == 14) return 35;
      } catch (int code) {
        if (mode != 14 || code != 14) return 36;
      }
      if (s.requests != (child ? 2u : 1u) || (!child && s.stored != 555)) return 37;
    }
  }
  RegisterState rejected;
  rejected.mode = 3;
  if (run_last_request(rejected) || rejected.requests != 1 || rejected.loads) return 38;
  for (unsigned mode : {0u, 15u, 16u}) {
    RegisterState s;
    s.mode = mode;
    if (run_live_request(s) != !mode || s.requests != 2 || s.loads != 1 ||
        s.sp != 96 || s.x30 != (mode == 15 ? 999 : 123)) return 40;
  }
  for (unsigned mode : {0u, 3u, 6u}) {
    RegisterState s;
    s.mode = mode;
    if (run_invoke_prepared(s) != !mode || s.requests != 1 || s.loads != (mode != 3) ||
        s.x0 != (mode == 3 ? 11 : 18) || (mode == 6 && s.x30 != 456)) return 39;
  }
  RegisterState branch;
  for (unsigned mode : {0u,1u,2u,3u,4u,5u,7u,9u}) {
    RegisterState s;
    s.local_request = true;
    s.via_tail = true;
    s.sp = 80;
    s.x30 = 888;
    s.x8 = 222;
    s.mode = mode;
    try {
      if (run_mixed_service(s) != !mode || mode == 7) return 15;
    } catch (int code) {
      if (mode != 7 || code != 7) return 16;
    }
    if (s.requests != (!mode || mode == 9 ? 2u : 1u)) return 17;
  }
  for (unsigned path : {0u, 1u}) {
    RegisterState s;
    s.local_request = path;
    s.via_tail = true;
    s.sp = 80;
    s.x30 = 888;
    s.x8 = 222;
    s.x0 = path;
    separate(s);
    if (s.requests != 1 || s.x0 != 11) return 18;
    s.x0 = path;
    s.requests = 0;
    s.mode = 8;
    if (!run_loop_service(s) || s.requests != 1 + path) return 19;
  }
  branch.via_tail = true;
  branch.x30 = 888;
  branch.sp = 80;
  bypass(branch);
  if (branch.requests || branch.x8 || branch.x30 != 888) return 13;
  branch.x0 = 1;
  bypass(branch);
  if (branch.requests != 1 || branch.x0 != 11 || branch.x30 != 888) return 14;
  for (unsigned mode = 0; mode <= 7; ++mode) {
    RegisterState s;
    s.via_tail = true;
    s.mode = mode;
    try {
      if (run_after_tail(s) != (mode == 0) || mode == 7) return 10;
    } catch (int code) {
      if (mode != 7 || code != 7) return 11;
    }
    const bool continued = !mode || mode == 6;
    if (s.requests != 1 || s.loads != continued || s.x0 != (continued ? 20 : 11) ||
        s.sp != (continued ? 96 : mode == 2 ? 81 : 80)) return 12;
  }
  RegisterState stopped;
  if (run_resume(stopped) || stopped.requests != 1 || stopped.x0 != 11 ||
      stopped.x8 != 87 || stopped.loads || stopped.sp != 80) return 7;
  RegisterState resumed;
  resumed.mode = 8;
  if (!run_resume(resumed) || resumed.requests != 1 || resumed.x0 != 9 ||
      resumed.loads != 1 || resumed.sp != 96 || resumed.x30 != 123) return 8;
  RegisterState initial;
  if (!run_invoke(initial) || initial.requests != 1 || initial.x0 != 18 ||
      initial.sp != 96 || initial.x30 != 123 || !initial.vectors[9][1]) return 1;
  RegisterState repeat;
  if (!run_twice(repeat) || repeat.requests != 2 || repeat.x0 != 12) return 2;
  for (unsigned mode = 1; mode <= 5; ++mode) {
    RegisterState s;
    s.mode = mode;
    if (run_twice(s) || s.loads || s.requests != 1 || s.x0 != 11 ||
        s.sp != (mode == 2 ? 81 : 80) || s.x18 != (mode == 3) ||
        s.x29 != (mode == 4) || s.vectors[8][0] != (mode == 5)) return 3;
  }
  RegisterState damaged;
  damaged.mode = 6;
  if (run_invoke(damaged) || damaged.x30 != 456 || damaged.x0 != 18 ||
      damaged.loads != 1 || damaged.sp != 96) return 4;
  RegisterState fault;
  fault.mode = 7;
  try { (void)run_invoke(fault); return 5; }
  catch (int code) { if (code != 7 || fault.loads || fault.requests != 1 || fault.sp != 80) return 6; }
}
)cpp";
  out.close();
  Require(out.good(), "writing supervisor fixture");
  RunChecked({"ccache", "clang++", "-std=c++20", "-c", "environment.cc", "-o", "environment.o"});
  RunChecked({"clang++", "environment.o", "-o", "run-environment"});
  RunChecked({"./run-environment"});
}

void CheckComposition(const string& cli, const string& image, bool reverse) {
  Examples examples{
      {"outer", save_link + "bl middle\nbl middle\n" + restore_link},
      {"middle", save_link + "bl inner\n" + restore_link},
      {"strict_child", "add x0,x0,#7\nret"},
      {"write_child", "str w1,[x3]\nret"},
      {"write_tail", save_link + "str w1,[x0]\nldr x30,[sp],#16\nb write_child"},
      {"call_write_tail", save_link + "bl write_tail\n" + restore_link},
      {"strict_first", save_link + "adr x9,strict_child\nblr x9\nbl middle\n" + restore_link},
      {"checked_first", save_link + "bl middle\nadr x9,strict_child\nblr x9\n" + restore_link},
      {"via_register", save_link + "adr x9,inner\nblr x9\n" + restore_link},
      {"via_link", save_link + "adr x30,middle\nblr x30\n" + restore_link},
      {"no_contract", "mov x19,x0\nret"},
      {"write_no_contract", save_link + "str w1,[x0]\nldr x30,[sp],#16\nb no_contract"},
      {"write_bad_frame", save_link + "str w1,[x0]\nb write_child"},
      {"missing_contract", save_link + "bl middle\nadr x9,no_contract\nblr x9\n" + restore_link},
      {"ambiguous", save_link + "adr x9,inner\ncbz x0,1f\nadr x9,middle\n1: blr x9\n" + restore_link},
      {"inner", external},
      {"tail_direct", "b inner"},
      {"tail_vector", "str d9,[sp,#-16]!\nstr w1,[x3]\nldr d9,[sp],#16\nb inner"},
      {"tail_twice", save_link + "bl inner\nldr x30,[sp],#16\nb inner"},
      {"tail_after_checked", save_link + "bl inner\nldr x30,[sp],#16\nb strict_child"},
      {"tail_restore", save_link + "str w1,[x3]\nldr x30,[sp],#16\nb inner"},
      {"tail_register", "adr x9,inner\nbr x9"},
      {"tail_chain", "b tail_direct"},
      {"tail_bad_frame", "sub sp,sp,#16\nb inner"},
      {"tail_dirty", save_link + "str w1,[x3]\nb strict_child"},
      {"tail_overlap", save_link + "str w1,[sp]\nldr x30,[sp],#16\nb strict_child"},
      {"tail_unknown", save_link + "bl inner\nldr x30,[sp],#16\nbr x9"},
      {"tail_loop", "cbz x0,1f\nb inner\n1: b tail_loop"},
      {"tail_cycle", "cbz x0,1f\nb inner\n1: b cycle_peer"},
      {"cycle_peer", "b tail_cycle"},
      {"cycle", save_link + "bl inner\nbl cycle\n" + restore_link},
      {"opaque", save_link + "bl inner\nblr x8\n" + restore_link}};
  if (reverse) std::ranges::reverse(examples);
  Assemble(image, examples);
  const auto directory = image + "-checked";
  const auto report = Json::parse(RunChecked({cli, "d", "--json", image, "-o", directory, "--require-complete"}, 3));
  const auto manifest = Json::parse(Read(fs::path(directory) / "manifest.json"));
  Rows rows;
  for (const auto& row : manifest.at("entries"))
    rows.emplace(row.at("symbol").get<string>(), row);
  Count(report, "written", 2);
  Count(report, "checked_returns", 17);
  Require(rows.at("write_child").contains("source") &&
          !rows.at("write_child").contains("checked_return") &&
          rows.at("write_tail").at("refused") == link_modified &&
          !rows.at("write_tail").at("checked_return").contains("checked_dependencies"), report.dump());
  Require(rows.at("strict_child").at("recovery_level") == "strict" &&
          !rows.at("strict_child").contains("checked_return"), report.dump());
  for (const auto& [name, child] : std::map<string, string>{{"outer", "middle"}, {"middle", "inner"},
          {"via_register", "inner"}, {"via_link", "middle"},
          {"tail_direct", "inner"}, {"tail_register", "inner"}, {"tail_chain", "tail_direct"}, {"tail_loop", "inner"},
          {"tail_restore", "inner"}, {"tail_twice", "inner"}, {"tail_vector", "inner"},
          {"tail_after_checked", "inner"},
          {"call_write_tail", "write_tail"},
          {"strict_first", "middle"}, {"checked_first", "middle"}}) {
    const auto& row = rows.at(name);
    const auto& checked = row.at("checked_return");
    const auto target = rows.at(child).at("checked_return").at("entry").get<string>();
    Require(row.at("refused") == unproven && !row.contains("source") &&
            row.at("recovery_level") == "interface" &&
            checked.at("checked_dependencies") == Json::array({target}), row.dump());
    const auto code = Read(fs::path(directory) / checked.at("path").get<string>());
    const auto call = "if (!" + target + "(s))";
    Require(code.find(call) != string::npos && (code.find(call) != code.rfind(call)) == (name == "outer" || name == "tail_twice"),
            "wrong dynamic check count: " + code);
  }
  if (!reverse) ExecuteTails(directory, rows);
  Require(rows.at("tail_dirty").at("refused") == "unbalanced_stack" &&
          rows.at("tail_dirty").at("entry_region").at("stop_offsets") == Json::array({8}) &&
          rows.at("tail_overlap").at("refused") == link_modified, report.dump());
  for (auto name : {"cycle", "opaque", "ambiguous", "no_contract", "missing_contract",
                    "tail_dirty", "tail_overlap", "write_no_contract", "write_bad_frame",
                    "tail_bad_frame", "tail_unknown", "tail_cycle", "cycle_peer"})
    Require(!rows.at(name).contains("checked_return"), rows.at(name).dump());
}

void Check(const string& cli, const string& image, const Examples& examples) {
  Assemble(image, examples);
  const auto first = Export(cli, image, examples, false);
  Require(Export(cli, image, examples, true) == first,
          image + ": completeness policy changed the exported files");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 2, "usage: checked_return_export_test abc_structure");
  for (const auto* tool : {"ccache", "clang", "clang++", "aarch64-linux-gnu-ld"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const auto cli = fs::absolute(argv[1]).string();
  cli_fixture::Workspace workspace;
  CheckFrameContinuation(cli, false);
  CheckFrameContinuation(cli, true);
  CheckDispatchContinuation(cli, false);
  CheckDispatchContinuation(cli, true);
  CheckEnvironment(cli, false);
  CheckEnvironment(cli, true);
  CheckSharedEnvironment(cli, false);
  CheckSharedEnvironment(cli, true);
  CheckComposition(cli, "forward", false);
  CheckComposition(cli, "reverse", true);
  Check(cli, "mixed", Mixed());
  Examples chains{{"writer", "ldr w8,[x3]\nadd w0,w8,#1\nstr w0,[x3]\nret"}};
  for (unsigned count : {200, 201, 400, 800}) {
    string body = save_link + "mov x3,sp\ncbz x2,1f\nadd x3,sp,#4\n1:\n";
    for (unsigned i = 0; i < count; ++i) body += "add x3,x3,#1\n";
    body += "sub x3,x3,#" + std::to_string(count - 8) + "\nbl writer\n" + restore_link;
    chains.push_back({"chain" + std::to_string(count), body});
    // Every new maximum moves the old maximum into the interior.
    // The first candidate is below the save, the others above it.
    string choices = "sub sp,sp,#1024\nstr x30,[sp,#8]\nmov x3,sp\n";
    for (unsigned i = 1; i < count; ++i)
      choices += "cmp x2,#" + std::to_string(i) + "\nadd x8,sp,#" +
                 std::to_string(15 + i) + "\ncsel x3,x8,x3,eq\n";
    choices += "bl writer\nldr x30,[sp,#8]\nadd sp,sp,#1024\nret";
    chains.push_back({"choices" + std::to_string(count), choices});
    // Repeated definitions on both sides of the save must keep its gap.
    // Adjacent bases also exercise a run ending at the top bit.
    string compact = "sub sp,sp,#80\nstr x30,[sp,#8]\nmov x3,sp\n";
    for (unsigned i = 1; i < count; ++i) {
      const auto offset = i % 53;
      compact += "cmp x2,#" + std::to_string(i) + "\nadd x8,sp,#" +
                 std::to_string(offset < 5 ? offset : offset + 11) + "\ncsel x3,x8,x3,eq\n";
    }
    compact += "bl writer\nldr x30,[sp,#8]\nadd sp,sp,#80\nret";
    chains.push_back({"compact" + std::to_string(count), compact});
  }
  Check(cli, "chains", chains);
  // Conditional bodies alone do not satisfy even the non-strict export.
  Check(cli, "conditional", {{"guarded", external, link_modified, {30}}});
  Check(cli, "ordinary", {{"identity", "ret"}, {"unsaved", "mov x19,x0\nret", saved_modified}});
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
