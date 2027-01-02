// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"
#include "floating_guest.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace {
namespace fs = std::filesystem;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using floating_guest::Function;
using floating_guest::Tools;
using Json = nlohmann::json;
using std::string;
using std::string_view;

void Link(const string& name, const string& program, bool big = false) {
  floating_guest::Assemble(name, program, big);
  RunChecked({"aarch64-linux-gnu-ld", big ? "-EB" : "-EL", "-static",
              "-Ttext=0x400000", "-o", name, name + ".o"});
}

struct FrameCase {
  const char* name;
  const char* body;
  const char* refusal = nullptr;
  const char* assignment = nullptr;
};

constexpr FrameCase accepted[]{
    {"frame_delta", "mov x6,sp\nmov x8,#2\nadd x6,x6,x8,lsl #3\nstr x19,[x6]\n"
                    "mov x19,x0\nldr x19,[sp,#16]"},
    {"frame_product", "mov x6,sp\nmov x8,#-4\nmov x9,#4\nsmsubl x6,w8,w9,x6\n"
                      "str x19,[x6]\nmov x19,x0\nldr x19,[sp,#16]"},
    {"insert_byte", "dup v0.2d,x19\nins v0.b[7],v0.b[15]\nmov x19,x0\nfmov x19,d0"},
    {"insert_half", "fmov d1,x20\nins v2.d[1],x20\nins v2.h[6],v1.h[2]\nmov x20,x0\numov x20,v2.d[1]"},
    {"insert_word", "fmov d1,x21\nins v1.s[0],w21\nmov x21,x1\nfmov x21,d1"},
    {"insert_saved", "mov v0.8b,v8.8b\nins v8.s[1],v0.s[1]"},
    {"shuffle_low", "fmov d31,x19\nzip1 v31.2d,v31.2d,v1.2d\nmov x19,x0\nfmov x19,d31"},
    {"shuffle_high", "ins v1.d[1],x20\nuzp2 v1.2d,v2.2d,v1.2d\nmov x20,x0\numov x20,v1.d[1]"},
    {"shuffle_spill", "ins v3.d[1],x21\ntrn2 v3.2d,v3.2d,v0.2d\nstr d3,[sp,#16]\n"
                      "fmov d3,x0\nmov x21,x1\nldr x21,[sp,#16]"},
    {"shuffle_short", "fmov d2,x22\next v2.8b,v2.8b,v1.8b,#0\nmov x22,x0\nfmov x22,d2"},
    {"high_contiguous", "ins v0.d[1],x23\nsub sp,sp,#32\nst1 {v31.8h,v0.8h},[sp]\nfmov d0,x0\n"
                        "str x0,[sp,#16]\nmov x23,x1\nld1 {v1.8h,v2.8h},[sp],#32\numov x23,v2.d[1]"},
    {"high_lane_spill", "ins v1.d[1],x20\nadd x8,sp,#16\nst1 {v1.d}[1],[x8]\nfmov d1,x0\n"
                        "mov x20,x1\nld1 {v3.d}[1],[x8]\numov x20,v3.d[1]"},
    {"high_replicate", "str x24,[sp,#16]\nmov x24,x0\nadd x8,sp,#16\nld1r {v3.2d},[x8]\numov x24,v3.d[1]"},
    {"high_pair_spill", "ins v31.d[1],x21\nstp q0,q31,[sp,#-32]!\nbl leaf\nmov x21,x0\n"
                        "ldp q1,q2,[sp],#32\numov x21,v2.d[1]"},
    {"high_interleave", "ins v0.d[1],x22\nsub sp,sp,#32\nst2 {v31.16b,v0.16b},[sp]\nfmov d0,x0\n"
                        "strb w1,[sp,#30]\nmov x22,x1\nld2 {v1.16b,v2.16b},[sp],#32\numov x22,v2.d[1]"},
    {"identity_add", "add x8,x19,#0\nmov x19,x0\nsub x19,x8,xzr"},
    {"identity_zero", "eor x8,xzr,x20\nmov x20,x1\nbic x20,x8,xzr,lsl #5"},
    {"identity_flags", "adds x8,x21,#0\nmov x21,x1\norr x21,x8,xzr"},
    {"identity_meet", "mov x8,x22\nadd x9,x22,#0\nmov x22,x0\nand x22,x8,x9"},
    {"identity_select", "mov x8,x23\nmov x9,x23\nmov x23,x0\ncmp x1,#0\ncsel x23,x8,x9,eq"},
    {"identity_alias", "add x8,xzr,x24\nmov x24,x0\norr x8,x8,x8\neor x24,x8,xzr"},
    {"zero_product", "madd x8,xzr,x1,x19\nmov x19,x0\nmsub x19,x19,xzr,x8"},
    {"zero_wide_product", "smsubl x8,w0,wzr,x21\nmov x21,x1\numaddl x21,wzr,w21,x8"},
    {"extract_low", "extr x8,x1,x19,#0\nmov x19,x0\nextr x19,x19,x8,#0"},
    {"extract_link", "extr x8,xzr,x30,#0\nmov x30,x0\nextr x30,x1,x8,#0"},
    {"merge_equal", "mov x8,x20\nmov x9,x20\nbfxil x8,x9,#0,#23\nmov x9,x0\nmov x20,x1\nmov x20,x8"},
    {"merge_entry", "mov x8,x21\nbfxil x21,x8,#0,#63"},
    {"vector_copy", "fmov d0,x20\nmov x20,x1\nfmov d31,d0\nfmov x20,d31"},
    {"vector_origin", "fmov x9,d8\nfmov d8,x2\nfmov d8,x9"},
    {"vector_move", "mov v31.16b,v8.16b\nfmov d8,x2\nmov v8.8b,v31.8b"},
    {"vector_zero_mask", "orr v8.2s,#0,lsl #24\nbic v9.4h,#0,lsl #8"},
    {"vector_zero_halves", "fmov d2,x20\nins v2.d[1],x21\nbic v2.4s,#0\norr v2.8h,#0\n"
                           "mov x20,x0\nmov x21,x1\nfmov x20,d2\numov x21,v2.d[1]"},
    {"vector_meet", "fmov d1,x19\nfmov d2,x19\nmov x19,x0\nand v3.8b,v1.8b,v2.8b\nfmov x19,d3"},
    {"vector_select", "fmov d1,x21\nfmov d2,x21\nmov x21,x0\nbsl v0.16b,v1.16b,v2.16b\nfmov x21,d0"},
    {"vector_merge", "mov v0.8b,v9.8b\nbit v9.8b,v0.8b,v2.8b\nbif v9.8b,v0.8b,v3.8b"},
    {"vector_call", "str d15,[sp,#16]\nfmov d15,x23\nmov x23,#7\nbl leaf\nfmov x23,d15\nldr d15,[sp,#16]"},
    {"vector_reload", "str d8,[sp,#16]\nfmov d8,x1\nldr x9,[sp,#16]\nfmov d8,x9"},
    {"vector_spill", "fmov d5,x21\nstr d5,[sp,#16]\nfmov d5,x0\nmov x21,x1\nldr x21,[sp,#16]"},
    {"vector_join", "fmov d1,x22\ncbz x0,1f\nfmov d1,x22\n1: mov x22,x1\nfmov x22,d1"},
    {"vector_lanes", "dup v2.2d,x24\nins v3.d[0],v2.d[0]\nmov x24,x1\numov x24,v3.d[0]"},
    {"vector_insert", "ins v1.d[0],x22\nmov x22,x0\nins v1.d[1],x2\nfmov x22,d1"},
    {"upper_lane", "fmov v8.d[1],x22\nmov x22,x0\nfmov x22,v8.d[1]"},
    {"upper_chain", "ins v31.d[1],v9.d[0]\nfmov d9,x0\nins v9.d[0],v31.d[1]"},
    {"upper_join", "dup v3.2d,x21\ncbz x0,1f\nins v3.d[1],x21\n1: mov x21,x2\numov x21,v3.d[1]"},
    {"upper_same", "fmov v3.d[1],x24\nmov x24,x0\ndup d3,v3.d[1]\nfmov x24,d3"},
    {"upper_select", "fmov v1.d[1],x22\nfmov v2.d[1],x22\nmov x22,x0\n"
                     "bsl v3.16b,v1.16b,v2.16b\nshadd v3.4s,v3.4s,v2.4s\numov x22,v3.d[1]"},
    {"register_save", "mov x8,x19\nmov x19,x0\nadd x0,x19,#1\nmov x19,x8"},
    {"register_chain", "mov x9,x24\nmov x24,x1\nmov x10,x9\nmov x9,x0\nmov x24,x10"},
    {"register_join", "mov x8,x20\ncbz x0,1f\nmov x8,x20\n1: mov x20,x1\nmov x20,x8"},
    {"register_link", "mov x11,x30\nmov x30,x0\nmov x30,x11"},
    {"protected_chain", "mov x8,x22\nmov x22,x19\nmov x19,x1\nmov x19,x22\nmov x22,x8"},
    {"protected_call", "str x22,[sp,#16]\nmov x22,x19\nmov x19,x0\nbl leaf\nmov x19,x22\nldr x22,[sp,#16]"},
    {"protected_join", "str x21,[sp,#16]\nmov x21,x24\ncbz x1,1f\nmov x21,x24\n1: mov x24,x0\nmov x24,x21\nldr x21,[sp,#16]"},
    {"reload_pair", "stp x20,x23,[sp,#16]\nmov x20,x0\nmov x23,x1\nldp x9,x10,[sp,#16]\nmov x23,x10\nmov x20,x9"},
    {"spill_copy", "mov x9,x25\nstr x9,[sp,#16]\nmov x9,x0\nmov x25,x1\nldr x25,[sp,#16]"},
    {"spill_pair", "mov x9,x21\nmov x10,x24\nstp x10,x9,[sp,#16]\nbl leaf\nmov x21,x0\nmov x24,x1\nldp x12,x11,[sp,#16]\nmov x21,x11\nmov x24,x12"},
    {"spill_dirty", "str x22,[sp,#16]\nmov x22,x21\nstr x22,[sp,#24]\nldr x22,[sp,#16]\nmov x21,x0\nldr x21,[sp,#24]"},
    {"spill_same_low", "mov x9,x25\nstr x25,[sp,#16]\nmov x25,x0\nstrh w9,[sp,#16]\nmov x9,x0\nldr x25,[sp,#16]"},
    {"aligned_mask", "add x8,x29,#15\nand sp,x8,#-16", nullptr, "s.sp = s.x8 & "},
    {"negative_mask", "sub x8,x29,#1\nand sp,x8,#-16\nadd sp,sp,#16", nullptr, "s.sp = s.x8 & "},
    {"xor_low", "add x8,x29,#1\neor sp,x8,#1", nullptr, "s.sp = s.x8 ^ "},
    {"flag_address", "adds x8,sp,#16\nstr x0,[x8]"},
    {"flag_index_alias", "mov w8,#1\nadds x8,sp,w8,uxtb #4\nstr x0,[x8]"},
    {"flag_restore", "subs x8,sp,#16\nmov sp,x8\nmov sp,x29"},
    {"register_adjust", "mov x8,#2\nsub sp,x29,w8,uxtb #4\nadd sp,sp,x8,lsl #4"},
    {"register_zero", "sub sp,x29,xzr\nadd sp,sp,wzr,sxtw"},
    {"register_alias", "mov x8,#1\nadd x8,sp,w8,uxtw #4\nstr x0,[x8]"},
    {"register_phi", "mov x8,#2\ncbz x0,1f\nmov x8,#2\n1: sub sp,sp,x8,lsl #4\nmov sp,x29"},
    {"rebase_join", "mov x8,sp\ncbz x0,1f\nmov x8,x29\n1: sub sp,x8,#16\nadd sp,x8,#0"},
    {"rebase_after_call", "sub sp,x29,#16\nbl leaf\nmov sp,x29"},
    {"rebase_after_blr", "sub sp,x29,#16\nadr x8,leaf\nblr x8\nmov sp,x29"},
    {"new_origin", "sub sp,x29,#32\nmov x9,sp\nadd sp,x9,#32"},
    {"old_base", "add x8,sp,#16\nst1 {v0.16b},[x8],x1"},
    {"after_call", "bl leaf\nstr x0,[x29,#16]"},
    {"signed_index", "add x8,sp,#24\nmov w9,#-8\nstr x1,[x8,w9,sxtw]"},
    {"copied", "mov x8,x29\nmov x9,x8\nstr x1,[x9,#24]"}};

constexpr auto modified = "preserved_register_modified";
constexpr FrameCase unsafe_saves[]{
    {"frame_delta_revoked", "mov x8,#2\n1: mov x6,sp\nadd x6,x6,x8,lsl #3\nmov x8,#1\ncbnz x0,1b\n"
                            "str x19,[x6]\nmov x19,x0\nldr x19,[sp,#16]", modified},
    {"frame_product_overlap", "mov x6,sp\nmov x8,#3\nmov x9,#4\numaddl x6,w8,w9,x6\n"
                              "str x19,[x6]\nmov x19,x0\nldr x19,[sp,#16]", "link_register_modified"},
    {"frame_product_wrong", "mov x6,sp\nmov x8,#3\nmov x9,#8\numaddl x6,w8,w9,x6\n"
                            "str x19,[x6]\nmov x19,x0\nldr x19,[sp,#16]", "unrestored_register"},
    {"product_nonzero", "add x6,sp,#16\nmov x8,#1\nmadd x6,x8,x1,x6\nstr x19,[x6]\n"
                        "mov x19,x0\nldr x19,[sp,#16]", modified},
    {"product_revoked", "mov x8,#0\n1: add x6,sp,#16\nmsub x6,x1,x8,x6\nmov x8,#1\ncbnz x0,1b\n"
                         "str x19,[x6]\nmov x19,x0\nldr x19,[sp,#16]", modified},
    {"insert_shifted", "fmov d1,x19\nins v1.s[1],w19\nmov x19,x1\nfmov x19,d1", modified},
    {"insert_other", "fmov d1,x19\nins v1.b[0],w20\nmov x19,x1\nfmov x19,d1", modified},
    {"insert_wrong_half", "dup v0.2d,x20\nins v0.d[1],x1\nins v0.h[3],v0.h[7]\nmov x20,x0\nfmov x20,d0", modified},
    {"insert_loop", "fmov d1,x21\nfmov d2,x21\n1: ins v1.s[1],v2.s[1]\nfmov d2,x0\ncbnz x1,1b\nmov x21,x1\nfmov x21,d1", modified},
    {"shuffle_split", "fmov d1,x19\next v1.16b,v1.16b,v1.16b,#7\nmov x19,x0\nfmov x19,d1", modified},
    {"shuffle_repeat", "fmov d1,x19\nzip1 v1.4s,v1.4s,v1.4s\nmov x19,x0\nfmov x19,d1", modified},
    {"shuffle_clear", "ins v1.d[1],x20\next v1.8b,v1.8b,v1.8b,#0\nmov x20,x1\numov x20,v1.d[1]", modified},
    {"shuffle_wrong", "fmov d1,x19\nfmov d2,x20\ntrn1 v1.2d,v1.2d,v2.2d\nmov x19,x0\n"
                      "umov x19,v1.d[1]", "unrestored_register"},
    {"high_loop_lost", "ins v3.d[1],x23\nstr q3,[sp,#16]\nfmov d3,x0\n1: mov x23,x1\n"
                       "ldr q2,[sp,#16]\numov x23,v2.d[1]\nfmov d2,x1\nstrb w1,[sp,#31]\ncbnz x0,1b", modified},
    {"high_byte_lost", "ins v0.d[1],x22\nsub sp,sp,#32\nst2 {v31.16b,v0.16b},[sp]\nfmov d0,x0\n"
                       "strb w1,[sp,#31]\nmov x22,x1\nld2 {v1.16b,v2.16b},[sp],#32\numov x22,v2.d[1]", modified},
    {"high_wrong_layout", "ins v0.d[1],x22\nsub sp,sp,#32\nst2 {v31.16b,v0.16b},[sp]\nfmov d0,x0\n"
                          "mov x22,x1\nld2 {v1.8h,v2.8h},[sp]\numov x22,v2.d[1]\nadd sp,sp,#32", "unrestored_register"},
    {"high_short_load", "str x24,[sp,#16]\nmov x24,x0\nadd x8,sp,#16\nld1r {v3.1d},[x8]\n"
                        "umov x24,v3.d[1]", "unrestored_register"},
    {"high_join_lost", "ins v3.d[1],x23\nstr q3,[sp,#16]\nfmov d3,x0\ncbz x0,1f\nstrb w1,[sp,#25]\n"
                       "1: mov x23,x1\nldr q2,[sp,#16]\numov x23,v2.d[1]", modified},
    {"extract_high", "extr x8,x19,x0,#0\nmov x19,x1\nmov x19,x8", modified},
    {"extract_shifted", "extr x8,x1,x19,#1\nmov x19,x0\nmov x19,x8", modified},
    {"extract_narrow", "extr w8,w0,w20,#0\nmov x20,x1\nmov x20,x8", modified},
    {"merge_mixed", "mov x8,x20\nbfxil x8,x21,#0,#23\nmov x20,x1\nmov x20,x8", modified},
    {"merge_shifted", "mov x8,x20\nbfxil x8,x20,#1,#23\nmov x20,x1\nmov x20,x8", modified},
    {"merge_narrow", "mov x8,x20\nbfxil w8,w20,#0,#23\nmov x20,x1\nmov x20,x8", modified},
    {"merge_stale", "mov x8,x20\nmov x9,x20\n1: bfxil x8,x9,#0,#23\nmov x9,x1\ncbnz x0,1b\nmov x20,x1\nmov x20,x8", modified},
    {"identity_increment", "add x8,x19,#1\nmov x19,x1\nmov x19,x8", modified},
    {"unknown_product", "madd x8,x1,x2,x19\nmov x19,x0\nmov x19,x8", modified},
    {"narrow_product", "msub w8,wzr,w1,w20\nmov x20,x0\nmov x20,x8", modified},
    {"wrong_accumulator", "smaddl x8,w21,wzr,x0\nmov x21,x1\nmov x21,x8", modified},
    {"identity_narrow", "sub w8,w20,#0\nmov x20,x1\nmov x20,x8", modified},
    {"identity_shift", "eor x8,xzr,x21,lsl #1\nmov x21,x1\nmov x21,x8", modified},
    {"identity_extend", "add x8,x22,w1,sxtw\nmov x22,x1\nmov x22,x8", modified},
    {"identity_conflict", "mov x8,x23\nmov x9,x24\ncmp x1,#0\ncsel x8,x8,x9,ne\nmov x23,x0\nmov x23,x8", modified},
    {"identity_transform", "mov x8,x23\nmov x9,x23\ncmp x1,#0\ncsinc x8,x8,x9,ne\nmov x23,x0\nmov x23,x8", "unrestored_register"},
    {"identity_loop", "mov x8,x23\nmov x9,x23\n1: cmp x1,#0\ncsel x8,x8,x9,eq\nmov x9,x24\ncbnz x0,1b\nmov x23,x0\nmov x23,x8", modified},
    {"vector_narrow", "fmov d0,x19\nfmov s0,w2\nmov x19,x1\nfmov x19,d0", modified},
    {"vector_lane", "fmov d31,x19\nins v31.s[1],w2\nmov x19,x1\nfmov x19,d31", modified},
    {"vector_conflict", "fmov d6,x20\ncbz x0,1f\nfmov d6,x21\n1: mov x20,x1\nfmov x20,d6", modified},
    {"vector_volatile", "fmov d16,x19\nbl leaf\nmov x19,x1\nfmov x19,d16", modified},
    {"vector_high", "fmov d7,x19\nmov x19,x1\nfmov x19,v7.d[1]", "unrestored_register"},
    {"upper_call", "fmov v8.d[1],x21\nbl leaf\nmov x21,x1\nfmov x21,v8.d[1]", modified},
    {"upper_mask", "dup v1.2d,x19\ndup v2.2d,x19\nins v2.d[1],x20\nmov x19,x0\n"
                   "bsl v3.16b,v1.16b,v2.16b\numov x19,v3.d[1]", "unrestored_register"},
    {"upper_short", "ins v1.d[1],x22\nmov v1.8b,v1.8b\nmov x22,x0\numov x22,v1.d[1]", modified},
    {"upper_partial", "fmov v3.d[1],x19\nins v3.b[13],w1\nmov x19,x0\nfmov x19,v3.d[1]", modified},
    {"upper_scalar", "fmov v4.d[1],x21\nfmov d4,x0\nmov x21,x1\nfmov x21,v4.d[1]", modified},
    {"upper_pair", "ins v2.d[1],x19\nldp d1,d2,[sp]\nmov x19,x0\numov x19,v2.d[1]", modified},
    {"upper_structure", "fmov v0.d[1],x19\nld1 {v31.8b,v0.8b},[sp]\nmov x19,x1\nfmov x19,v0.d[1]", modified},
    {"upper_conflict", "fmov v6.d[1],x19\ncbz x0,1f\nins v6.d[1],x20\n1: mov x19,x2\nfmov x19,v6.d[1]", modified},
    {"upper_loop", "fmov v2.d[1],x20\n1: mov x20,x1\nfmov x20,v2.d[1]\nins v2.d[1],x1\ncbnz x0,1b", modified},
    {"vector_wrong", "fmov x8,d8\nfmov d8,x0\nfmov d8,x1", "unrestored_register"},
    {"vector_mask", "fmov d1,x19\nfmov d2,x20\nmov x19,x0\nbsl v0.8b,v1.8b,v2.8b\nfmov x19,d0", "unrestored_register"},
    {"vector_xor", "mov v0.16b,v8.16b\neor v8.16b,v0.16b,v0.16b", "unrestored_register"},
    {"vector_immediate", "mov v1.8b,v9.8b\norr v9.2s,#1", "unrestored_register"},
    {"vector_clear_mask", "mov v1.8b,v9.8b\nbic v9.8h,#1,lsl #8", "unrestored_register"},
    {"vector_zero_narrow", "ins v3.d[1],x19\norr v3.2s,#0\nmov x19,x0\numov x19,v3.d[1]", modified},
    {"vector_upper_copy", "fmov d7,x19\nins v3.d[0],v7.d[1]\nmov x19,x1\numov x19,v3.d[0]", "unrestored_register"},
    {"vector_loop", "fmov d2,x19\n1: mov x19,x1\nfmov x19,d2\nfmov d2,x1\ncbnz x0,1b", modified},
    {"vector_lane_loop", "fmov d2,x19\nfmov d3,x19\n1: umax v2.8b,v2.8b,v3.8b\n"
                         "fmov d3,x20\ncbnz x0,1b\nmov x19,x0\nfmov x19,d2", modified},
    {"vector_pair", "fmov d0,x20\nldp d31,d0,[sp]\nmov x20,x1\nfmov x20,d0", modified},
    {"register_partial", "cbz x0,1f\nmov x8,x19\n1: mov x19,x0\nmov x19,x8", modified},
    {"register_conflict", "mov x8,x19\ncbz x0,1f\nmov x8,x20\n1: mov x19,x0\nmov x19,x8", modified},
    {"register_narrow", "mov w8,w19\nmov x19,x0\nmov x19,x8", modified},
    {"register_overwrite", "mov x8,x19\nmov w8,w8\nmov x19,x0\nmov x19,x8", modified},
    {"register_call", "mov x8,x19\nbl leaf\nmov x19,x0\nmov x19,x8", modified},
    {"protected_narrow", "mov x8,x22\nmov x22,x19\nmov w22,w22\nmov x19,x0\nmov x19,x22\nmov x22,x8", modified},
    {"protected_partial", "mov x8,x22\nmov x22,x19\ncbz x0,1f\nmov x22,x21\n1: mov x19,x0\nmov x19,x22\nmov x22,x8", modified},
    {"protected_loop", "mov x8,x22\nmov x22,x19\n1: mov x19,x0\nmov x19,x22\nmov x22,x1\ncbnz x0,1b\nmov x22,x8", modified},
    {"reload_low", "str x25,[sp,#16]\nmov x25,x1\nldr w8,[sp,#16]\nmov x25,x8", "unrestored_register"},
    {"reload_wrong", "stp x25,x20,[sp,#16]\nmov x25,x1\nldr x8,[sp,#24]\nmov x25,x8", "unrestored_register"},
    {"reload_stale", "str x25,[sp,#16]\nmov x25,x1\nstrb w0,[sp,#19]\nldr x8,[sp,#16]\nmov x25,x8", modified},
    {"spill_wrong_low", "mov x9,x25\nstr x25,[sp,#16]\nmov x25,x0\nstrh w9,[sp,#17]\nmov x9,x0\nldr x25,[sp,#16]", modified},
    {"spill_unused_copy", "mov x9,x25\nstr x25,[sp,#16]\nmov x25,x0\nstrh w9,[sp,#17]\nldr x25,[sp,#16]", "unrestored_register"},
    {"spill_lost", "mov x9,x25\nbl leaf\nstr x9,[sp,#16]\nmov x25,x1\nldr x25,[sp,#16]", modified},
    {"spill_partial", "mov x9,x25\nstr w9,[sp,#16]\nmov x9,x0\nmov x25,x1\nldr x25,[sp,#16]", modified},
    {"spill_inconsistent", "mov x9,x25\ncbz x0,1f\nmov x9,x21\n1: str x9,[sp,#16]\nmov x9,x0\nmov x25,x1\nldr x25,[sp,#16]", modified},
    {"register_pair", "mov x8,x19\nldp x7,x8,[sp]\nmov x19,x0\nmov x19,x8", modified},
    {"register_status", "mov x8,x19\nstxr w8,x1,[x0]\nmov x19,x0\nmov x19,x8", modified},
    {"register_writeback", "mov x8,x19\nldr x1,[x8],#8\nmov x19,x0\nmov x19,x8", modified},
    {"register_wrong", "mov x8,x19\nmov x19,x0\nmov x19,x20", "unrestored_register"},
    {"register_loop", "mov x8,x19\n1: mov x19,x0\nmov x19,x8\nmov x8,x1\ncbnz x0,1b", modified},
    {"masked_overlap", "add x8,x29,#7\nand sp,x8,#-16\nmov x9,sp\nstr x0,[x9]", modified},
    {"released_save", "add sp,x29,#32\nmov sp,x29", modified},
    {"lost_writeback", "add x8,sp,#16\nst1 {v0.16b},[x8],x1\nstr x0,[x8]", modified},
    {"overlap", "strb w0,[x29,#7]", modified},
    {"partial", "stur w0,[x29,#6]", modified},
    {"unknown", "mov x8,sp\nstr x0,[x8,x1]", modified},
    {"different", "mov x8,sp\ncbz x0,1f\nadd x8,x8,#16\n1: str x1,[x8]", modified},
    {"loop", "add x8,sp,#16\n1: cbz x0,2f\nsub x8,x8,#16\nb 1b\n2: str x1,[x8]", modified},
    {"clobbered", "mov x8,sp\nbl leaf\nstr x0,[x8,#16]", modified},
    {"narrowed", "mov x8,sp\nmov w8,w8\nstr x0,[x8,#16]", modified},
    {"status", "mov x8,sp\nadd x9,sp,#16\nstxr w8,x0,[x9]\nstr x1,[x8,#16]", modified},
    // The pair destroys the frame address in X8 but also copies both
    // saved registers. The final reload is unproved, so RET must fail.
    {"pair", "mov x8,sp\nldp x7,x8,[sp]\nstr x1,[x8,#16]", "unrestored_register"},
    {"pair_lost", "mov x8,sp\nldp x7,x8,[sp]\nmov x7,x0\nstr x1,[x8,#16]", modified},
    {"rebased", "mov x8,sp\nstr x0,[x8,#16]!\nstur x1,[x8,#-16]", modified},
    {"outside", "str x1,[x29,#32]", modified},
    {"below", "stur x1,[x29,#-8]", modified}};

constexpr auto unknown_base = "unproven_stack_base";
constexpr auto unknown_index = "unproven_stack_index";
constexpr auto unaligned = "unaligned_stack_adjustment";
constexpr FrameCase rejected[]{
    {"narrow_stack_value", "add w8,wsp,#0\nmov sp,x8", unknown_base},
    {"narrow_mask", "and wsp,w29,#-16", "stack_pointer_operand"},
    {"unknown_mask", "and sp,x29,#-32", "unproven_stack_mask"},
    {"or_misaligned", "orr sp,x29,#1", unaligned},
    {"mask_zero", "orr sp,xzr,#0xff", unknown_base},
    {"narrow_stack_base", "mov wsp,w29", "stack_pointer_operand"},
    {"narrow_stack_index", "add wsp,wsp,wzr,uxtw", "stack_pointer_operand"},
    {"narrow_stack_dest", "add wsp,wsp,#0", "stack_pointer_operand"},
    {"stale_stack_flags", "cmp xzr,xzr\nmov x10,#16\nadds x8,sp,#16\nstr x0,[x8]\n"
                          "csel x9,xzr,x10,eq\nsub sp,sp,x9\nmov sp,x29", unknown_index},
    {"unknown_adjust", "sub sp,sp,x0", unknown_index},
    {"unknown_address", "add x8,sp,x1\nmov sp,x8", unknown_base},
    {"unknown_pair", "sub sp,x29,x0", unknown_index},
    {"unaligned_adjust", "mov w8,#1\nsub sp,sp,w8,uxtb #3", unaligned},
    {"above_adjust", "mov x8,#-3\nsub sp,sp,w8,sxth #4", "stack_above_entry"},
    {"changed_index", "mov x8,#0\n1: add x9,sp,x8\nmov sp,x9\nmov x8,#16\ncbnz x0,1b", unknown_base},
    {"missing_origin", "mov sp,x0", unknown_base},
    {"literal_origin", "mov x8,#0\nmov sp,x8", unknown_base},
    {"w_origin", "mov x8,sp\nmov w8,w8\nmov sp,x8", unknown_base},
    {"lost_origin", "mov x8,sp\nbl leaf\nmov sp,x8", unknown_base},
    {"mixed_origin", "mov x8,sp\ncbz x0,1f\nadd x8,sp,#16\n1: mov sp,x8", unknown_base},
    {"loop_loss", "mov x8,sp\n1: mov sp,x8\nmov x8,x0\ncbnz x0,1b", unknown_base},
    {"misaligned", "add sp,x29,#1", unaligned},
    {"above_entry", "add sp,x29,#48", "stack_above_entry"}};

void FrameAliases(const Tools& tools) {
  // Dirty X29 so that a lost stack origin or an overlapping store invalidates
  // the restore. Keep the original symbol order across the linked calls.
  const string prefix = "stp x29,x30,[sp,#-32]!\nmov x29,sp\n";
  const string suffix = "\nldp x29,x30,[sp],#32\nret";
  string program = Function("leaf", "ret");
  std::map<string, FrameCase> pending;
  auto append = [&](const FrameCase& test, const string& body) {
    Require(pending.emplace(test.name, test).second, string("duplicate case ") + test.name);
    program += Function(test.name, body);
  };
  auto framed = [&](const auto& cases) {
    for (const auto& test : cases) append(test, prefix + test.body + suffix);
  };
  framed(rejected);
  framed(accepted);
  framed(unsafe_saves);
  constexpr FrameCase caller{"caller", "str x30,[sp,#-16]!\nbl after_call\nldr x30,[sp],#16\nret"};
  append(caller, caller.body);
  Link("frame_aliases", program);
  const auto rows = floating_guest::Export(tools, "frame_aliases", "frame-out", 3);
  for (const auto& row : rows) {
    const auto name = row.at("symbol").get<string>();
    if (name == "leaf") continue;
    Require(pending.contains(name), row.dump());
    const auto& test = pending.at(name);
    if (test.refusal) {
      Require(row.at("refused") == test.refusal, row.dump());
    } else {
      Require(row.contains("source"), row.dump());
      if (test.assignment) {
        const auto source = floating_guest::Source("frame-out", row);
        Require(source.find(test.assignment) != string::npos, name + "\n" + source);
      }
    }
    pending.erase(name);
  }
  if (!pending.empty()) throw std::runtime_error("missing frame case " + pending.begin()->first);
  std::cout << "Frame aliases: " << std::size(accepted) + 1 << " accepted, "
            << std::size(unsafe_saves) + std::size(rejected) << " rejected\n";
}

constexpr auto entry = R"asm(.text
.global _start
_start:
    bl probe
    sub sp,sp,#32
    stp x0,x1,[sp]
    stp x2,x3,[sp,#16]
    mov x1,sp
    mov x0,#1
    mov x2,#32
    mov x8,#64
    svc #0
    mov x0,#0
    mov x8,#93
    svc #0
)asm";

// Compare stack-relative values so the guest and host can have different SPs.
constexpr auto probe = R"asm(mov x9,sp
sub x8,sp,#1
and sp,x8,#-16
sub x0,sp,x9
add x8,sp,#7
eor sp,x8,#7
sub x1,sp,x9
add x8,sp,#31
and sp,x8,#-16
sub x2,sp,x9
sub x3,x8,x9
ret)asm";

constexpr auto state = R"cpp(
#include <cstdio>
using u64 = unsigned long long;
struct RegisterState {
  u64 sp=0x1111222233334440ull, x0=0, x1=0, x2=0, x3=0, x8=0, x9=0;
};
)cpp";

constexpr auto check = R"cpp(
int main() {
  RegisterState s;
  const auto entry = s.sp;
  function_0(s);
  if (s.sp != entry) return 1;
  u64 values[]{s.x0, s.x1, s.x2, s.x3};
  return std::fwrite(values, 8, 4, stdout) != 4;
}
)cpp";

using Snapshot = std::array<std::int64_t, 4>;

Snapshot Decode(string_view bytes, bool big) {
  Require(bytes.size() == 32, "expected 32 snapshot bytes, got " + std::to_string(bytes.size()));
  Snapshot values{};
  for (std::size_t i = 0; i < values.size(); ++i) {
    std::uint64_t raw = 0;
    for (unsigned j = 0; j < 8; ++j)
      raw = (raw << 8) | static_cast<unsigned char>(bytes[8 * i + (big ? j : 7 - j)]);
    values[i] = std::bit_cast<std::int64_t>(raw);
  }
  return values;
}

Snapshot CompareFrame(const Tools& tools, bool big, const string& name, const string& code) {
  floating_guest::Write("frame.cc", code);
  RunChecked({"ccache", tools.compiler, "-std=c++20", "-O2", "-I", tools.include,
              "-c", "frame.cc", "-o", "frame.o"});
  RunChecked({tools.compiler, "frame.o", "-o", "frame-host"});
  const auto host = Decode(RunChecked({"./frame-host"}), std::endian::native == std::endian::big);
  for (const auto* cpu : {"cortex-a53", "max"}) {
    const auto guest = Decode(RunChecked({floating_guest::Emulator(big), "-cpu", cpu, name}), big);
    Require(guest == host, name + " " + cpu + " guest=" + Json(guest).dump() + " host=" + Json(host).dump());
  }
  return host;
}

void RegisterSaves(const Tools& tools, bool big) {
  const string name = big ? "register-be" : "register-le";
  const auto folder = name + "-out";
  string start = entry;
  start.insert(start.find("bl probe"), "mov x19,#1\nlsl x19,x19,#48\n");
  Link(name, start + Function("probe",
      "mov x8,x19\nmov x9,x30\nmov x19,#7\nmov x30,#11\n"
      "add x0,x19,x30\nmov x1,x19\nmov x2,x30\nmov x19,x8\nmov x30,x9\nmov x3,x19\nret"), big);
  const auto rows = floating_guest::Export(tools, name, folder, 0);
  Require(rows.size() == 1 && rows.front().contains("source"), rows.dump());
  const auto compare = [&](const string& image, const string& definition, int second = 7) {
    const auto host = CompareFrame(tools, big, image, R"cpp(
#include "abcd/native/vector.h"
#include <cstdio>
using u32 = unsigned;
using u64 = unsigned long long;
struct RegisterState {
  u64 x0=0, x1=0, x2=0, x3=0, x8=0, x9=0, x19=1ull<<48, x30=0x123456789ull;
  std::array<u64,2> vectors[32]{};
};
)cpp" + definition + R"cpp(
int main() {
  RegisterState s;
  const auto before = s;
  function_0(s);
  if (s.x19 != before.x19 || s.x30 != before.x30) return 1;
  u64 values[]{s.x0, s.x1, s.x2, s.x3};
  return std::fwrite(values, 8, 4, stdout) != 4;
}
)cpp");
    Require(host == Snapshot{18, second, 11, 1ll << 48}, image + " host=" + Json(host).dump());
  };
  compare(name, floating_guest::Source(folder, rows.front()));
  const auto upper = name + "-upper";
  Link(upper, start + Function("probe",
      "fmov v31.d[1],x19\ndup v2.2d,x30\nmov x19,#7\nmov x30,#11\n"
      "ins v31.d[0],x19\nins v2.d[0],x30\nadd x0,x19,x30\nmov x1,x19\nmov x2,x30\n"
      "ins v2.d[0],v31.d[1]\numov x19,v2.d[0]\nfmov x30,v2.d[1]\nmov x3,x19\nret"), big);
  const auto upper_rows = floating_guest::Export(tools, upper, upper + "-out", 0);
  Require(upper_rows.size() == 1 && upper_rows.front().contains("source"), upper_rows.dump());
  compare(upper, floating_guest::Source(upper + "-out", upper_rows.front()));
  const auto immediate = name + "-immediate";
  Link(immediate, start + Function("probe",
      "fmov d4,x19\nins v4.d[1],x30\nmov x19,#7\nmov x30,#11\n"
      "orr v4.4s,#0,lsl #24\nbic v4.8h,#0,lsl #8\n"
      "add x0,x19,x30\nmov x1,x19\nmov x2,x30\n"
      "umov x30,v4.d[1]\nbic v4.2s,#0\nfmov x19,d4\nmov x3,x19\nret"), big);
  const auto immediate_rows = floating_guest::Export(tools, immediate, immediate + "-out", 0);
  Require(immediate_rows.size() == 1 && immediate_rows.front().contains("source"), immediate_rows.dump());
  compare(immediate, floating_guest::Source(immediate + "-out", immediate_rows.front()));
  const auto shuffle = name + "-shuffle";
  Link(shuffle, start + Function("probe",
      "fmov d0,x19\nfmov d31,x30\nzip1 v0.2d,v0.2d,v31.2d\nfmov d31,xzr\n"
      "mov x19,#7\nmov x30,#11\nadd x0,x19,x30\nmov x1,x19\nmov x2,x30\n"
      "ext v0.16b,v0.16b,v0.16b,#8\numov x19,v0.d[1]\nfmov x30,d0\nmov x3,x19\nret"), big);
  const auto shuffled = floating_guest::Export(tools, shuffle, shuffle + "-out", 0);
  Require(shuffled.size() == 1 && shuffled.front().contains("source"), shuffled.dump());
  compare(shuffle, floating_guest::Source(shuffle + "-out", shuffled.front()));
  const auto masked = name + "-masked";
  Link(masked, start + Function("probe",
      "fmov d0,x19\nmov v1.16b,v0.16b\nmov v31.8b,v1.8b\nfmov d0,x30\n"
      "mov x19,#7\nmov x30,#11\nins v1.d[1],x19\nins v31.d[1],x30\n"
      "movi v2.16b,#0x55\nbsl v2.16b,v1.16b,v31.16b\n"
      "add x0,x19,x30\numov x1,v2.d[1]\nmov x2,x30\n"
      "and v3.8b,v1.8b,v2.8b\nfmov x19,d3\nfmov x30,d0\nmov x3,x19\nret"), big);
  const auto masked_rows = floating_guest::Export(tools, masked, masked + "-out", 0);
  Require(masked_rows.size() == 1 && masked_rows.front().contains("source"), masked_rows.dump());
  compare(masked, floating_guest::Source(masked + "-out", masked_rows.front()), 15);
  const auto lanes = name + "-lanes";
  Link(lanes, start + Function("probe",
      "fmov d0,x19\nfmov d1,x19\nfmov d2,x30\nfmov d3,x30\n"
      "mov x19,#7\nmov x30,#11\nins v0.d[1],x19\nins v1.d[1],x30\n"
      "smax v4.16b,v0.16b,v1.16b\numin v5.8h,v4.8h,v0.8h\n"
      "umax v5.2s,v5.2s,v1.2s\nsmin v5.8b,v5.8b,v4.8b\n"
      "shadd v6.4s,v2.4s,v3.4s\nurhadd v6.4h,v6.4h,v3.4h\n"
      "add x0,x19,x30\numov x1,v4.d[1]\nmov x2,x30\n"
      "fmov x19,d5\nfmov x30,d6\nmov x3,x19\nret"), big);
  const auto lane_rows = floating_guest::Export(tools, lanes, lanes + "-out", 0);
  Require(lane_rows.size() == 1 && lane_rows.front().contains("source"), lane_rows.dump());
  compare(lanes, floating_guest::Source(lanes + "-out", lane_rows.front()), 11);
  const auto changed = name + "-changed";
  const auto restore_lane = [](const string& operation) {
    return "fmov d0,x19\nfmov d1,x19\n" + operation + "\nfmov x19,d0\nret";
  };
  Link(changed, Function("pairs", restore_lane("smaxp v0.8b,v0.8b,v1.8b")) +
                Function("across", restore_lane("uminv b0,v1.8b")) +
                Function("subtract", restore_lane("uhsub v0.2s,v0.2s,v1.2s")) +
                Function("different", restore_lane("fmov d1,x20\nsmin v0.4h,v0.4h,v1.4h")) +
                Function("overwritten", restore_lane("ins v1.b[3],w0\nsrhadd v0.8b,v0.8b,v1.8b")), big);
  const auto rejected = floating_guest::Export(tools, changed, changed + "-out", 3);
  Require(rejected.size() == 5, rejected.dump());
  // The first three still have an unused save in D1 at the return.
  // The last two destroy that save before overwriting X19.
  for (std::size_t i = 0; i < rejected.size(); ++i) {
    const auto& row = rejected.at(i);
    Require(row.at("refused") == (i < 3 ? "unrestored_register" : "preserved_register_modified") &&
            !row.contains("source"), row.dump());
  }
  const auto identity = name + "-identity";
  Link(identity, start + Function("probe",
      "add x8,x19,#0\neor x9,xzr,x30\nmov x19,#7\nmov x30,#11\n"
      "add x0,x19,x30\nmov x1,x19\nmov x2,x30\nsub x19,x8,xzr\n"
      "bic x30,x9,xzr,lsl #13\nmov x3,x19\nret"), big);
  const auto repeated = floating_guest::Export(tools, identity, identity + "-out", 0);
  Require(repeated.size() == 1 && repeated.front().contains("source"), repeated.dump());
  compare(identity, floating_guest::Source(identity + "-out", repeated.front()));
  const auto fields = name + "-fields";
  Link(fields, start + Function("probe",
      "extr x8,x1,x19,#0\nextr x9,xzr,x30,#0\nbfxil x8,x19,#0,#51\n"
      "mov x19,#7\nmov x30,#11\nadd x0,x19,x30\nmov x1,x19\nmov x2,x30\n"
      "extr x19,x19,x8,#0\nextr x30,x0,x9,#0\nmov x3,x19\nret"), big);
  const auto extracted = floating_guest::Export(tools, fields, fields + "-out", 0);
  Require(extracted.size() == 1 && extracted.front().contains("source"), extracted.dump());
  compare(fields, floating_guest::Source(fields + "-out", extracted.front()));
  const auto insertion = name + "-insertion";
  Link(insertion, start + Function("probe",
      "dup v0.2d,x19\nins v1.d[1],x30\nins v0.b[7],v0.b[15]\nins v1.h[4],w30\n"
      "mov x19,#7\nmov x30,#11\nadd x0,x19,x30\nmov x1,x19\nmov x2,x30\n"
      "fmov x19,d0\numov x30,v1.d[1]\nmov x3,x19\nret"), big);
  const auto inserted = floating_guest::Export(tools, insertion, insertion + "-out", 0);
  Require(inserted.size() == 1 && inserted.front().contains("source"), inserted.dump());
  compare(insertion, floating_guest::Source(insertion + "-out", inserted.front()));
  const auto mixed = name + "-mixed";
  Link(mixed, start + Function("probe",
      "fmov x8,d8\nfmov d8,x19\nfmov d31,x30\nmov x19,#31\nmov x30,#13\n"
      "fmov v31.d[1],x19\nadd x0,x19,x30\nfmov x1,v31.d[1]\n"
      "fmov x19,d8\nfmov d8,x8\nfmov x30,d31\nmov x2,x19\nmov x3,#9\nret"), big);
  const auto mixed_rows = floating_guest::Export(tools, mixed, mixed + "-out", 0);
  Require(mixed_rows.size() == 1 && mixed_rows.front().contains("source"), mixed_rows.dump());
  const auto result = CompareFrame(tools, big, mixed, R"cpp(
#include <array>
#include <cstdio>
using u64 = unsigned long long;
struct RegisterState {
  u64 x0=0, x1=0, x2=0, x3=0, x8=0, x19=1ull<<48, x30=0x123456789ull;
  std::array<u64,2> vectors[32]{};
};
)cpp" + floating_guest::Source(mixed + "-out", mixed_rows.front()) + R"cpp(
int main() {
  RegisterState s;
  s.vectors[8] = {0x7ff8000000001234ull, 42};
  const auto before = s;
  function_0(s);
  if (s.x19 != before.x19 || s.x30 != before.x30 ||
      s.vectors[8][0] != before.vectors[8][0] || s.vectors[8][1]) return 1;
  u64 values[]{s.x0, s.x1, s.x2, s.x3};
  return std::fwrite(values, 8, 4, stdout) != 4;
}
)cpp");
  Require(result == Snapshot{44, 31, 1ll << 48, 9}, mixed + " host=" + Json(result).dump());
  const auto spills = name + "-spills";
  const auto restore = [](unsigned offset) {
    return "fmov d31,x21\nstr q31,[sp,#-16]!\nfmov d31,x0\nmov x21,x0\nldr x21,[sp,#" +
           std::to_string(offset) + "]\nadd sp,sp,#16\nret";
  };
  Link(spills, Function("low", restore(big ? 8 : 0)) + Function("high", restore(big ? 0 : 8)), big);
  const auto spill_rows = floating_guest::Export(tools, spills, spills + "-out", 3);
  Require(spill_rows.size() == 2 && spill_rows[0].contains("source") &&
          spill_rows[1].at("refused") == "unrestored_register", spill_rows.dump());
  const auto high = name + "-high-spills";
  const string high_offset = big ? "0" : "8";
  Link(high, start + Function("probe",
      "ins v31.d[1],x19\nstr q31,[sp,#-16]!\nfmov d31,x0\nmov x19,#7\n"
      "ldr x1,[sp,#" + high_offset + "]\nldr q2,[sp],#16\numov x19,v2.d[1]\n"
      "ins v0.d[1],x19\nsub sp,sp,#32\nst2 {v31.2d,v0.2d},[sp]\nfmov d0,x0\nmov x19,#11\n"
      "ldr x2,[sp,#24]\nld2 {v1.2d,v2.2d},[sp],#32\numov x19,v2.d[1]\nmov x3,x19\nmov x0,#18\nret"), big);
  const auto high_rows = floating_guest::Export(tools, high, high + "-out", 0);
  Require(high_rows.size() == 1 && high_rows.front().contains("source"), high_rows.dump());
  const auto runtime = cli_fixture::Read(fs::path(tools.include).parent_path() / "tests/native/memory_state.inc");
  const auto compare_save = [&](const string& image, const Json& row) {
    return CompareFrame(tools, big, image, runtime + "\n#include \"abcd/native/vector.h\"\n" +
      floating_guest::Source(image + "-out", row) + R"cpp(
int main() {
  RegisterState s;
  s.x19 = 1ull << 48;
  const auto before = s;
  function_0(s);
  if (s.sp != before.sp || s.x19 != before.x19 || s.x30 != before.x30) return 1;
  u64 values[]{s.x0, s.x1, s.x2, s.x3};
  return std::fwrite(values, 8, 4, stdout) != 4;
}
)cpp");
  };
  const auto high_result = compare_save(high, high_rows.front());
  Require(high_result == Snapshot{18, 1ll << 48, 1ll << 48, 1ll << 48}, high + Json(high_result).dump());
  const auto product = name + "-product";
  Link(product, start + Function("probe",
      "sub sp,sp,#16\nmov x6,sp\nmov x8,#0\nmadd x6,x8,x1,x6\nstr x19,[x6]\n"
      "mov x19,#17\nmov x0,x19\nmov x8,#0x100000000\nsmsubl x6,w19,w8,x6\n"
      "ldr x19,[x6]\nmov x1,x8\nmov x2,x19\nldr x3,[sp],#16\nret"), big);
  const auto products = floating_guest::Export(tools, product, product + "-out", 0);
  Require(products.size() == 1 && products.front().contains("source"), products.dump());
  const auto restored = compare_save(product, products.front());
  Require(restored == Snapshot{17, 1ll << 32, 1ll << 48, 1ll << 48}, product + Json(restored).dump());
  const auto delta = name + "-delta";
  Link(delta, start + Function("probe",
      "sub sp,sp,#32\nmov x6,sp\nmov x8,#2\nadd x7,x6,x8,lsl #3\nstr x19,[x7]\n"
      "mov x19,#23\nmov x0,x19\nmov x9,#-8\nsmsubl x6,w8,w9,x6\nldr x19,[x6]\n"
      "sub x1,x6,x7\nmov x2,x19\nldr x3,[sp,#16]\nadd sp,sp,#32\nret"), big);
  const auto deltas = floating_guest::Export(tools, delta, delta + "-out", 0);
  Require(deltas.size() == 1 && deltas.front().contains("source"), deltas.dump());
  const auto saved = compare_save(delta, deltas.front());
  Require(saved == Snapshot{23, 0, 1ll << 48, 1ll << 48}, delta + Json(saved).dump());
  const auto links = name + "-links";
  Link(links, Function("stale", "mov x8,x30\npaciasp\nmov x30,x8\nret") +
              Function("signed_copy", "paciasp\nmov x8,x30\nmov x30,x0\nmov x30,x8\nret") +
              Function("plain", "paciasp\nautiasp\nmov x8,x30\nmov x30,x0\nmov x30,x8\nret") +
              Function("signed_slot", "paciasp\nstr x30,[sp,#-16]!\nldr x8,[sp],#16\nmov x30,x8\nret") +
              Function("stale_carrier", "mov x8,x19\nmov x19,x30\npaciasp\nmov x30,x19\nmov x19,x8\nret") +
              Function("stale_vector", "fmov d0,x30\npaciasp\nfmov x30,d0\nret") +
              Function("signed_vector", "paciasp\nfmov d0,x30\nmov x30,x0\nfmov x30,d0\nret"), big);
  const auto auth = floating_guest::Export(tools, links, links + "-out", 3, "arm64+pauth");
  Require(auth.size() == 7 && auth.at(2).contains("source"), auth.dump());
  for (unsigned id : {0u, 1u, 3u, 4u, 5u, 6u})
    Require(auth.at(id).at("refused") == "link_register_modified", auth.at(id).dump());
}

void MaskedStack(const Tools& tools, bool big) {
  const string name = big ? "stack-be" : "stack-le";
  const auto folder = name + "-out";
  Link(name, entry + Function("probe", probe), big);
  const auto rows = floating_guest::Export(tools, name, folder, 0);
  Require(rows.size() == 1, rows.dump());
  auto host = CompareFrame(tools, big, name, state + floating_guest::Source(folder, rows.at(0)) + check);
  Require(host == Snapshot{-16, -16, 0, 15}, name + " host=" + Json(host).dump());
}

enum class Spill { kDirect, kCopy, kByteOffset };

void ProtectedLink(const Tools& tools, bool big, Spill spill) {
  const bool through_copy = spill != Spill::kDirect;
  const bool displaced = spill == Spill::kByteOffset;
  const string name = string(big ? "protected-link-be" : "protected-link-le") +
                      (displaced ? "-displaced" : through_copy ? "-copy" : "");
  const auto folder = name + "-out";
  string start = entry;
  start.insert(start.find("bl probe"), "mov x23,#13\nlsl x23,x23,#44\n");
  string save = "str x23,[sp,#-16]!\nmov x23,x30\n";
  if (through_copy) {
    save = "mov x10,x23\n";
    save += displaced ? "sub sp,sp,#16\nstur x10,[sp,#3]\n" : "str x10,[sp,#-16]!\n";
    save += "mov x23,x30\n";
    save += displaced ? "sturh w10,[sp,#" : "strh w10,[sp,#";
    save += std::to_string((displaced ? 3 : 0) + (big ? 6 : 0)) + "]\nmov x10,xzr\n";
  }
  const string load = displaced ? "ldur x8,[sp,#3]\nadd sp,sp,#16\n" : "ldr x8,[sp],#16\n";
  Link(name, start + Function("helper", "add x0,x0,#7\nmov x8,#0\nret") +
      Function("probe", save + "mov x0,#5\nbl helper\n"
                        "mov x30,x23\n" + load + "mov x23,x8\nmov x1,x23\n"
                        "mov x2,x0\nmov x3,x8\nret"), big);
  const auto rows = floating_guest::Export(tools, name, folder, 0);
  Require(rows.size() == 2 && rows[1].at("symbol") == "probe", rows.dump());
  const auto runtime = cli_fixture::Read(fs::path(tools.include).parent_path() / "tests/native/memory_state.inc");
  const auto host = CompareFrame(tools, big, name, runtime + "\n" +
      floating_guest::Source(folder, rows[0]) + "\n" + floating_guest::Source(folder, rows[1]) +
      "\nconstexpr bool displaced = " + (displaced ? "true" : "false") +
      ";\nconstexpr int accesses = " + (through_copy ? "3" : "2") + R"cpp(;
int main() {
  for (int fault = 0; fault <= accesses; ++fault) {
    RegisterState s;
    s.x23 = 13ull << 44;
    const auto before = s;
    s.fault = fault;
    try { function_1(s); }
    catch (int error) {
      if (error != 1 || fault == accesses || s.accesses != unsigned(fault + 1) ||
          s.x23 != (fault ? before.x30 : before.x23) ||
          s.sp != (fault || displaced ? before.sp - 16 : before.sp) || s.x30 != before.x30) return 1;
      continue;
    }
    if (fault != accesses || s.sp != before.sp || s.x23 != before.x23 ||
        s.x30 != before.x30 || s.accesses != accesses) return 2;
    u64 values[]{s.x0, s.x1, s.x2, s.x3};
    return std::fwrite(values, 8, 4, stdout) != 4;
  }
  return 3;
}
)cpp");
  Require(host == Snapshot{12, 13ll << 44, 12, 13ll << 44}, name + Json(host).dump());
}

void SpilledTarget(const Tools& tools, bool big) {
  const string name = big ? "callback-be" : "callback-le";
  const auto folder = name + "-out";
  Link(name, entry + Function("callback", "add x0,x0,#37\nmov x3,x30\nret") +
                 Function("probe", "str x30,[sp,#-16]!\nmov x0,#5\nadr x1,callback\n"
                                   "str x1,[sp,#8]\nldr x2,[sp,#8]\nblr x2\n"
                                   "ldr x30,[sp],#16\nret"), big);
  const auto rows = floating_guest::Export(tools, name, folder, 0);
  Require(rows.size() == 2 && rows.at(0).at("symbol") == "callback", rows.dump());
  const auto runtime = cli_fixture::Read(fs::path(tools.include).parent_path() / "tests/native/memory_state.inc");
  const auto host = CompareFrame(tools, big, name, runtime + "\n" +
      floating_guest::Source(folder, rows.at(0)) + "\n" + floating_guest::Source(folder, rows.at(1)) + R"cpp(
int main() {
  for (int fault = 0; fault < 4; ++fault) {
    RegisterState s;
    const auto before = s;
    s.fault = fault;
    try { function_1(s); return 1; }
    catch (int error) {
      if (error != 1 || s.accesses != unsigned(fault + 1) ||
          s.x0 != (fault == 0 ? before.x0 : fault == 3 ? 42ull : 5ull) ||
          s.x2 != (fault == 3 ? s.x1 : before.x2) ||
          s.x30 != (fault == 3 ? s.x3 : before.x30)) return 2;
    }
  }
  RegisterState s;
  const auto sp = s.sp, link = s.x30;
  function_1(s);
  if (s.sp != sp || s.x30 != link || s.accesses != 4) return 3;
  u64 result[]{s.x0, s.x1, s.x2, s.x3};
  return std::fwrite(result, 8, 4, stdout) != 4;
}
)cpp");
  const auto address = rows.at(0).at("va").get<std::int64_t>();
  const auto link = rows.at(1).at("va").get<std::int64_t>() + 24;
  Require(host == Snapshot{42, address, address, link}, name + " host=" + Json(host).dump());
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: native_call_frame_test abcd host_cxx include_dir");
  const fs::path compiler = argv[2];
  const auto* evidence = std::getenv("ABCD_ARM64_EVIDENCE");
  const Tools tools{fs::absolute(argv[1]).string(),
                    compiler.has_parent_path() ? fs::absolute(compiler).string() : compiler.string(),
                    fs::absolute(argv[3]).string(), evidence && *evidence ? fs::absolute(evidence) : fs::path{}};
  for (const auto* tool : {"ccache", "aarch64-linux-gnu-gcc", "aarch64-linux-gnu-ld",
                           "qemu-aarch64", tools.compiler.c_str(), tools.engine.c_str()}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  cli_fixture::Workspace workspace;
  FrameAliases(tools);
  RegisterSaves(tools, false);
  for (auto spill : {Spill::kDirect, Spill::kCopy, Spill::kByteOffset}) ProtectedLink(tools, false, spill);
  MaskedStack(tools, false);
  SpilledTarget(tools, false);
  if (cli_fixture::Available("qemu-aarch64_be") || !tools.evidence.empty()) {
    MaskedStack(tools, true);
    RegisterSaves(tools, true);
    for (auto spill : {Spill::kDirect, Spill::kCopy, Spill::kByteOffset}) ProtectedLink(tools, true, spill);
    SpilledTarget(tools, true);
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
