// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "quality/contract.h"

#include <algorithm>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <span>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "cli_fixture.h"

namespace {
namespace artifact = abcd::artifact;
namespace fs = std::filesystem;
using cli_fixture::Require;
using std::string;

struct Example {
  const char* symbol;
  const char* body;
  bool pointer;
};

constexpr Example examples[] = {
    // Put the caller first to exercise a cold discovery and a later cached
    // call. Both arguments are prepared before entering the state adapter.
    {"prepared", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  eor x1,x1,x2
  bl stack_x
  ldr x30,[sp],#16
  ret
)", false},
    {"stack_x", R"(
  sub sp,sp,#16
  str x1,[sp,#8]
  ldr x8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    {"stack_w", R"(
  sub sp,sp,#16
  str w1,[sp,#8]
  ldr w8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    // Each iteration must sample the new base. W4 selects the preceding
    // word via SXTW and W5 selects a following word via UXTW.
    {"moving_base", R"(
  add x3,x0,#8
  mov w4,#-1
  and w5,w1,#1
  mov w6,#3
1:
  ldr w7,[x3,w4,sxtw #2]
  add w7,w7,w1
  str w7,[x3,w5,uxtw #2]
  add x3,x3,#12
  subs w6,w6,#1
  b.ne 1b
  mov w0,w7
  ret
)", true},
    {"update", R"(
  ldr x8,[x0]
  add x9,x8,x1
  str x9,[x0]
  eor x0,x9,x8
  ret
)", true},
    // Separate offsets leave the original eight bytes untouched.
    {"displaced", R"(
  ldr x8,[x0,#8]
  add x9,x8,x1
  str x9,[x0,#24]
  eor x0,x9,x8
  ret
)", true},
    // A nonzero X2 redirects both accesses. Reusing the entry pointer
    // after the join would update a different part of the caller's buffer.
    {"redirect", R"(
  cbz x2,1f
  add x0,x0,#16
1:
  ldr x8,[x0]
  add x9,x8,x1
  str x9,[x0]
  eor x0,x9,x8
  ret
)", true},
    // One path replaces X1 with a zero-extended word. The bypass must
    // still pass all 64 bits of the original X1 to the stack store.
    {"replace", R"(
  sub sp,sp,#16
  cbz x2,1f
  add w1,w1,#1
1:
  str x1,[sp,#8]
  ldr x8,[sp,#8]
  add x0,x8,x0
  add sp,sp,#16
  ret
)", false},
    {"clobbered", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  eor x1,x1,x2
  bl stack_x
  add x0,x0,x8
  ldr x30,[sp],#16
  ret
)", false},
    {"unprepared", R"(
  str x30,[sp,#-16]!
  add x0,x0,x2
  bl stack_x
  ldr x30,[sp],#16
  ret
)", false},
    {"result_scalar", R"(
  str x30,[sp,#-16]!
  bl result_increment
  ldr x30,[sp],#16
  ret
)", false},
    {"result_increment", R"(
  add w0,w0,#1
  ret
)", false},
    {"result_effect", R"(
  str x30,[sp,#-16]!
  bl stack_w
  ldr x30,[sp],#16
  ret
)", false},
    {"call_low_word", R"(
  str x30,[sp,#-16]!
  bl stack_w
  ldr x30,[sp],#16
  add x0,x0,#7
  ret
)", false},
    {"call_loop", R"(
  str x30,[sp,#-16]!
  bl loop_value
  ldr x30,[sp],#16
  ret
)", false},
    {"tail_loop", R"(
  b loop_value
)", false},
    {"tail_word", R"(
  b stack_w
)", false},
    {"branch_tail", R"(
  cbz x2,1f
  b stack_w
1:
  add x0,x0,#11
  ret
)", false},
    {"loop_value", R"(
  ands x8,x1,#7
  b.eq 2f
1:
  add x0,x0,x2
  add x2,x2,#5
  subs x8,x8,#1
  b.ne 1b
2:
  ret
)", false},
    // The next load must see both the updated base and the zero-extended
    // W result. CSEL reads the overflow from the old W8 operands.
    {"flags_pre", R"(
  add x9,x0,#8
  ldr x8,[x9,#8]!
  adds w8,w8,w1
  ldr x10,[x9,#8]
  csel x0,x8,x10,vs
  ret
)", true},
    // The first fault sees the ANDS flags, later ones the preceding SUBS.
    {"flags_post_loop", R"(
  mov x9,x0
  ands w8,w1,#3
  b.eq 2f
1:
  ldr w10,[x9],#4
  add w2,w2,w10
  subs w8,w8,#1
  b.ne 1b
2:
  mov w0,w2
  ret
)", true},
    // The arithmetic result dies before the store, but NZCV is observable
    // both on the fault edge and on the normal path through CSEL.
    {"flags_only", R"(
  adds x8,x1,#1
  mov x8,#41
  str x8,[x0]
  csel x0,x1,x2,cs
  ret
)", true},
    // The second update consumes both results of the first. The compare
    // either reads the new X8 or installs its fallback NZCV.
    {"flags_carry", R"(
  adds x8,x1,#1
  adcs x8,x8,x2
  ccmp x8,#0,#0,cs
  str x8,[x0]
  csel x0,x8,x1,eq
  ret
)", true},
    {"outer_exit", R"(
  ands x1,x1,#3
1:
  cbz x1,4f
  adds x0,x1,#1
2:
  cbz x0,3f
  cbnz x2,4f
  subs x0,x0,#1
  b 2b
3:
  subs x1,x1,#1
  adds x0,x0,#5
  b 1b
4:
  adds x0,x1,x2
  ret
)", false},
    {"two_returns", R"(
  cbz x2,1f
  ldr w0,[x0]
  ret
1:
  ldr x0,[x0,#8]
  ret
)", true},
    {"before_store", R"(
  mov x8,x0
  ldr x9,[x8]
  add x0,x9,x1
  str x0,[x8]
  ret
)", true},
    // The store observes X8 on a fault, even though its payload is X1.
    {"load_replace", R"(
  ldr x8,[x0]
  add x8,x8,x1
  str x1,[x0,#8]
  mov x0,x8
  ret
)", true},
    {"load_discard", R"(
  ldr x8,[x0]
  mov x8,#41
  str x1,[x0,#8]
  mov x0,x8
  ret
)", true},
    {"load_loop", R"(
  ldr x8,[x0]
  mov x2,#2
1:
  add x8,x8,x1
  sub x2,x2,#1
  cbnz x2,1b
  str x1,[x0,#8]
  mov x0,x8
  ret
)", true},
    {"load_visible", R"(
  ldr x8,[x0]
  str x1,[x0,#8]
  add x8,x8,x1
  mov x0,x8
  ret
)", true},
    {"load_signed", R"(
  ldrsb x8,[x0]
  strh w1,[x0,#8]
  add x8,x8,x1
  mov x0,x8
  ret
)", true},
    {"optional_link_outer", R"(
  b optional_link
)", true},
    {"optional_link", R"(
  str x1,[x0]
  str x2,[x0,#16]
  str x30,[sp,#-16]!
  bl private_spill
  ldr x30,[sp],#16
  ret
)", true},
    {"optional_outer", R"(
  b optional_scatter
)", true},
    {"optional_scatter", R"(
  cbz x2,1f
  b scatter
1:
  b private_spill
)", true},
    {"private_spill", R"(
  str x1,[sp,#-16]!
  ldr x1,[sp],#16
  ret
)", true},
    {"frame_single", R"(
  sub sp,sp,#32
  str x30,[sp,#8]
  str xzr,[sp]
  str xzr,[sp,#16]
  mov x3,sp
  bl packet_choice
  ldr x8,[sp]
  ldr x9,[sp,#16]
  sub x0,x8,x9
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
)", false},
    {"packet_choice", R"(
  mov x0,x1
  cbz x2,1f
  mov x2,x3
  b packet_writer
1:
  add x2,x3,#16
  b packet_writer
)", false},
    {"frame_selection", R"(
  sub sp,sp,#32
  str x30,[sp,#8]
  str xzr,[sp]
  str xzr,[sp,#16]
  mov x0,sp
  bl select_outer
  ldr x8,[sp]
  ldr x9,[sp,#16]
  add x0,x8,x9
  ldr x30,[sp,#8]
  add sp,sp,#32
  ret
)", false},
    {"select_outer", R"(
  b select_stores
)", true},
    {"select_stores", R"(
  cbz x2,1f
  b scatter
1:
  b scatter_tail
)", true},
    {"scatter_outer", R"(
  b scatter_tail
)", true},
    {"scatter_tail", R"(
  add x1,x1,#3
  b scatter
)", true},
    {"scatter", R"(
  str x1,[x0]
  str x2,[x0,#16]
  ret
)", true},
    {"fill_outer", R"(
  b fill_tail
)", true},
    {"fill_tail", R"(
  b fill_cursor
)", true},
    {"fill_cursor", R"(
  and x8,x2,#3
  add x8,x8,#1
1:
  str x1,[x0],#8
  subs x8,x8,#1
  b.ne 1b
  ret
)", true},
    {"advance_tail", R"(
  b advance_cursor
)", true},
    {"advance_cursor", R"(
  str x1,[x0],#8
  ldr x8,[x0]
  ret
)", true},
    {"swap_mixed_outer", R"(
  b swap_mixed
)", true},
    {"swap_mixed", R"(
  str x1,[x0,#16]
  b swap_fields
)", true},
    {"swap_stack_outer", R"(
  b swap_stack
)", true},
    {"swap_stack", R"(
  str x1,[sp,#-16]!
  ldr x1,[sp],#16
  b swap_fields
)", true},
    {"swap_tail", R"(
  b swap_fields
)", true},
    {"swap_fields", R"(
  ldp x8,x9,[x0]
  add x8,x8,x1
  stp x9,x8,[x0]
  add x0,x8,x9
  ret
)", true},
    {"update_outer", R"(
  b update_relay
)", true},
    {"update_relay", R"(
  b signed_update
)", true},
    {"reset_relay", R"(
  b signed_reset
)", true},
    // Both programs must perform the signed load even though only the
    // first store depends on its result. The last read observes the store.
    {"signed_update", R"(
  ldrsh w8,[x0]
  add w8,w8,#3
  strh w8,[x0]
  ldr x9,[x0,#8]
  add x0,x9,x8
  ret
)", true},
    {"signed_reset", R"(
  ldrsh w8,[x0]
  eor w8,w8,w8
  strh w8,[x0]
  ldr x9,[x0,#8]
  add x0,x9,x8
  ret
)", true},
    {"load_diamond", R"(
  ldr x8,[x0]
  cbz x2,1f
  add x8,x8,x1
  b 2f
1:
  sub x8,x8,x1
2:
  str x1,[x0,#8]
  mov x0,x8
  ret
)", true},
    {"load_bypass", R"(
  ldr x8,[x0]
  cbz x2,1f
  add x8,x8,x1
1:
  str x1,[x0,#8]
  mov x0,x8
  ret
)", true},
    // Keep both callees after their first caller to exercise cold reader discovery.
    {"call_word", R"(
  str x30,[sp,#-16]!
  bl word_leaf
  ldr x30,[sp],#16
  ret
)", true},
    {"restore_word", R"(
  str x30,[sp,#-16]!
  bl word_leaf
  ldr x30,[sp],#16
  add x0,x0,#7
  ret
)", true},
    {"discard_word", R"(
  str x30,[sp,#-16]!
  bl word_leaf
  mov x0,#41
  ldr x30,[sp],#16
  ret
)", true},
    {"call_index", R"(
  str x30,[sp,#-16]!
  bl indexed_leaf
  eor x0,x0,#1
  ldr x30,[sp],#16
  ret
)", true},
    {"offset_word", R"(
  str x30,[sp,#-16]!
  add x0,x0,#8
  bl word_leaf
  add x0,x0,#7
  ldr x30,[sp],#16
  ret
)", true},
    {"fixed_index", R"(
  str x30,[sp,#-16]!
  mov x1,#7
  bl indexed_leaf
  ldr x30,[sp],#16
  ret
)", true},
    {"prepared_index", R"(
  str x30,[sp,#-16]!
  add w1,w2,#1
  bl indexed_leaf
  sub x0,x0,#3
  ldr x30,[sp],#16
  ret
)", true},
    // W8 supplies a zero-extended subscript. The first copy is private:
    // X8 is replaced before the first fault or exit can observe it.
    {"private_index", R"(
  mov w8,w1
  add x0,x0,x8,lsl #4
  add x8,x2,#1
  b word_leaf
)", true},
    {"visible_index", R"(
  mov w8,w1
  add x0,x0,x8,lsl #4
  b word_leaf
)", true},
    // Reading X1 again at full width makes the W copy a real truncation.
    {"narrow_index", R"(
  mov w8,w1
  add x0,x0,x8,lsl #4
  add x8,x1,#1
  b word_leaf
)", true},
    // Both readers use the same entry expression. Only the second must
    // consume the values actually returned by the two post-call loads.
    {"reload_pair", R"(
  str x30,[sp,#-32]!
  str x0,[sp,#8]
  str w1,[sp,#16]
  add x0,x0,w1,uxtw #4
  bl word_leaf
  ldr w1,[sp,#16]
  ldr x0,[sp,#8]
  add x0,x0,w1,uxtw #4
  bl upper_leaf
  ldr x30,[sp],#32
  ret
)", true},
    // Discover the element shape from the outer BL first. The relay
    // reuses the base register for a copy of the single incoming index.
    {"pair_outer", R"(
  str x30,[sp,#-16]!
  mov x2,x0
  bl pair_relay
  ldr x30,[sp],#16
  ret
)", true},
    {"pair_relay", R"(
  mov x0,x2
  mov w2,w1
  b independent_pair
)", false},
    // An arithmetic index loses its entry identity, not the base type.
    {"pair_computed", R"(
  eor w2,w1,w2
  and w2,w2,#3
  b independent_pair
)", true},
    // Each tail advances by eight. Only the two callers that actually
    // read a header contribute fields, relative to their own entry.
    {"pair_header", R"(
  ldr x9,[x0]
  add x0,x0,#8
  b pair_prefix
)", true},
    {"pair_prefix", R"(
  ldr w8,[x0]
  add x0,x0,#8
  b pair_shifted
)", true},
    {"pair_shifted", R"(
  add x0,x0,#8
  b independent_pair
)", true},
    // Reuse W1 for the second subscript, but reload it from the W2 spill.
    // Equal runtime subscripts still describe two independent entry slots.
    {"independent_pair", R"(
  str x30,[sp,#-32]!
  str x0,[sp,#8]
  str w2,[sp,#16]
  add x0,x0,w1,uxtw #4
  bl word_leaf
  ldr w1,[sp,#16]
  ldr x0,[sp,#8]
  add x0,x0,w1,uxtw #4
  add x0,x0,#8
  bl member_leaf
  ldr x30,[sp],#32
  ret
)", true},
    {"member_leaf", R"(
  ldr x0,[x0]
  ret
)", true},
    // The second STP must observe both writes without killing the X20
    // definition. The callee writes W19 and then restores X19 from memory.
    {"saved_pair", R"(
  stp x19,x20,[sp,#-48]!
  str x30,[sp,#16]
  mov x19,x0
  and x20,x1,#3
  stp x19,x20,[sp,#24]
  bl touch_saved
  mov x0,x19
  mov x1,x20
  bl indexed_leaf
  ldr x30,[sp,#16]
  ldp x19,x20,[sp],#48
  ret
)", true},
    {"touch_saved", R"(
  str x19,[sp,#-16]!
  add w19,w1,#7
  add x0,x19,#1
  ldr x19,[sp],#16
  ret
)", false},
    {"upper_leaf", R"(
  ldr x0,[x0,#8]
  ret
)", true},
    {"word_leaf", R"(
  ldr w0,[x0]
  ret
)", true},
    {"indexed_leaf", R"(
  ldr x0,[x0,x1,lsl #3]
  ret
)", true},
    // The word reader and the wide effect both leave X0 for the adapter.
    {"forward_tails", R"(
  cbz x1,1f
  add x0,x0,#8
  b word_leaf
1:
  b dynamic_read_tail
)", true},
    // Identical reader arm, but address_target commits before restoring LR.
    {"committed_tail", R"(
  cbz x1,1f
  add x0,x0,#8
  b word_leaf
1:
  b address_target
)", true},
    // The selector comes from memory, not an ABI index. Neither selected
    // record is a unique static argument of the tail call.
    {"dynamic_read_tail", R"(
  ldr w8,[x0,#36]
  and x8,x8,#1
  add x0,x0,x8,lsl #4
  b packet_reader
)", true},
    // packet_reader observes offsets 0 and 8. The intervening word
    // belongs to the caller, as do the siblings outside the packet.
    {"field_direct", R"(
  ldr x8,[x0]
  ldr w9,[x0,#8]
  ldr w10,[x0,#12]
  ldr x12,[x0,#24]
  add x0,x0,#8
  b packet_reader
)", true},
    // The second read of the first field can fault before the pointer
    // becomes the child argument. Never publish it at declaration time.
    {"field_post", R"(
  ldr x8,[x0]
  ldr w9,[x0,#8]
  ldr w10,[x0,#12]
  ldr x12,[x0],#8
  b packet_reader
)", true},
    {"field_reload", R"(
  ldr x8,[x0]
  ldr w9,[x0,#8]
  ldr w10,[x0,#12]
  ldr x12,[x0,#24]
  sub sp,sp,#16
  str x0,[sp,#8]
  ldr x11,[sp,#8]
  add sp,sp,#16
  add x0,x11,#8
  b packet_reader
)", true},
    {"field_other", R"(
  ldr x8,[x0]
  ldr w9,[x0,#8]
  ldr w10,[x0,#12]
  ldr x12,[x0,#24]
  add x0,x1,#8
  b packet_reader
)", false},
    // Pass the inner window first in ABI order. Its +24 entry offset
    // becomes +16 within the enclosing [8,48) window.
    {"field_nested", R"(
  ldr x8,[x0]
  ldr x9,[x0,#8]
  ldr w10,[x0,#24]
  ldr x12,[x0,#32]
  add x1,x0,#8
  add x0,x0,#24
  b nested_reader
)", true},
    // Same child windows, but no caller field reads to justify a record.
    {"forward_nested", R"(
  add x1,x0,#8
  add x0,x0,#24
  b nested_reader
)", true},
    // Equal static origins do not make the two actual reloads interchangeable.
    {"reload_nested", R"(
  sub sp,sp,#16
  str x0,[sp,#8]
  ldr x8,[sp,#8]
  add x1,x8,#8
  ldr x9,[sp,#8]
  add x0,x9,#24
  add sp,sp,#16
  b nested_reader
)", true},
    {"nested_reader", R"(
  ldr x2,[x1]
  ldr x3,[x1,#32]
  ldr w4,[x0]
  ldr x5,[x0,#8]
  add x0,x4,x5
  ret
)", false},
    {"packet_reader", R"(
  ldr w2,[x0]
  ldr x3,[x0,#8]
  add x0,x3,x2
  ret
)", true},
    {"dynamic_write_tail", R"(
  ldr w8,[x0,#36]
  and x8,x8,#1
  add x2,x0,x8,lsl #4
  mov x0,x1
  b packet_writer
)", true},
    {"packet_writer", R"(
  str x0,[x2]
  ret
)", true},
    // Both calls pass the same derived address. Only the first also prepares X1.
    {"prepared_address", R"(
  str x30,[sp,#-16]!
  add x0,x0,#8
  add x1,x1,#7
  bl address_target
  ldr x30,[sp],#16
  ret
)", true},
    {"unprepared_address", R"(
  str x30,[sp,#-16]!
  add x0,x0,#8
  bl address_target
  ldr x30,[sp],#16
  ret
)", true},
    // Distinct producers reach the same slot. The call must consume the
    // actual load through the full-width copy, even with a proven origin.
    {"reloaded_address", R"(
  str x30,[sp,#-32]!
  cbz x1,1f
  add x8,x0,#8
  str x8,[sp,#8]
  b 2f
1:
  add x9,x0,#8
  str x9,[sp,#8]
2:
  ldr x10,[sp,#8]
  mov x0,x10
  bl address_target
  ldr x30,[sp],#32
  ret
)", true},
    {"result_field_word", R"(
  mov x8,x0
  ldr w0,[x8]
  str w1,[x8,#8]
  ldr x9,[x8,#16]
  ret
)", true},
    {"result_field_sum", R"(
  mov x8,x0
  ldr x10,[x8]
  add x0,x10,x1
  str x1,[x8,#8]
  ldr x9,[x8,#16]
  ret
)", true},
    {"result_single", R"(
  sub sp,sp,#16
  str x30,[sp,#8]
  add x0,x1,x2
  nop
  ldr x30,[sp,#8]
  add sp,sp,#16
  ret
)", false},
    {"result_pair", R"(
  stp x19,x30,[sp,#-16]!
  mov x19,x1
  ldr w0,[x0,#4]
  ldp x19,x30,[sp],#16
  ret
)", true},
    {"result_adds", R"(
  adds x0,x0,x1
  ret
)", false},
    {"result_subs", R"(
  subs w0,w0,w1
  ret
)", false},
    // Both arms feed one definition before the faultable restore.
    {"result_after_join", R"(
  str x30,[sp,#-16]!
  mov x8,x1
  cbz x2,1f
  add x8,x1,#2
1:
  add x0,x8,#1
  ldr x30,[sp],#16
  ret
)", false},
    // The branch bypasses the final ADD and enters the restore directly.
    {"result_join", R"(
  str x30,[sp,#-16]!
  add x0,x1,#1
  cbz x2,1f
  add x0,x1,#3
1:
  ldr x30,[sp],#16
  ret
)", false},
    {"result_mixed_join", R"(
  str x30,[sp,#-16]!
  add x0,x1,#1
  cbz x2,1f
  add w0,w1,#3
1:
  ldr x30,[sp],#16
  ret
)", false},
    // The nested frame makes this a state adapter with observable effects.
    {"address_target", R"(
  str x30,[sp,#-16]!
  ldr x8,[x0]
  add x0,x8,x1
  ldr x30,[sp],#16
  ret
)", true},
};

bool AddressCaller(std::string_view symbol) {
  return symbol == "prepared_address" || symbol == "unprepared_address" ||
         symbol == "reloaded_address";
}

bool DynamicTail(std::string_view symbol) {
  return symbol == "dynamic_read_tail" || symbol == "dynamic_write_tail";
}

// X8 has no defined value at the call boundary. Check recovery only.
constexpr Example volatile_read{"volatile_read", R"(
  str x30,[sp,#-16]!
  bl word_leaf
  add x0,x0,x8
  ldr x30,[sp],#16
  ret
)", true};

// Recovery-only controls. A saved link does not authorize an external
// write through BL, and a release store cannot use the plain writer proof.
constexpr Example writer_controls[] = {
    {"optional_dirty_link", R"(
  mov x30,x1
  b optional_scatter
)", true},
    {"optional_dirty_saved", R"(
  mov x19,x2
  b optional_scatter
)", true},
    {"call_optional", R"(
  str x30,[sp,#-16]!
  bl optional_outer
  ldr x30,[sp],#16
  ret
)", true},
    {"call_scatter", R"(
  str x30,[sp,#-16]!
  bl scatter_outer
  ldr x30,[sp],#16
  ret
)", true},
    {"scatter_unrestored", R"(
  sub sp,sp,#16
  b scatter
)", true},
    {"call_fill", R"(
  str x30,[sp,#-16]!
  bl fill_tail
  ldr x30,[sp],#16
  ret
)", true},
    {"call_fill_frame", R"(
  str x30,[sp,#-16]!
  mov x0,sp
  bl fill_tail
  ldr x30,[sp],#16
  ret
)", true},
    {"call_update_outer", R"(
  str x30,[sp,#-16]!
  bl update_outer
  ldr x30,[sp],#16
  ret
)", true},
    {"release_outer", R"(
  str x30,[sp,#-16]!
  ldr x30,[sp],#16
  b tail_release
)", true},
    {"call_release", R"(
  str x30,[sp,#-16]!
  bl release_outer
  ldr x30,[sp],#16
  ret
)", true},
    {"call_release_frame", R"(
  str x30,[sp,#-16]!
  mov x0,sp
  bl tail_release
  ldr x30,[sp],#16
  ret
)", true},
    {"release_unrestored", R"(
  sub sp,sp,#16
  b release_update
)", true},
    {"tail_release", R"(
  b release_update
)", true},
    {"release_update", R"(
  ldrsh w8,[x0]
  add w8,w8,#3
  stlrh w8,[x0]
  ldr x9,[x0,#8]
  add x0,x9,x8
  ret
)", true},
};

struct ReaderCall {
  std::string_view caller, target;
  unsigned inputs, wide_inputs, result_bits;
};

constexpr ReaderCall reader_calls[] = {
    {"call_word", "word_leaf", 1, 1, 32},
    {"restore_word", "word_leaf", 1, 1, 64},
    {"discard_word", "word_leaf", 1, 1, 64},
    {"call_index", "indexed_leaf", 3, 3, 64},
    {"offset_word", "word_leaf", 1, 1, 64},
    {"fixed_index", "indexed_leaf", 1, 1, 64},
    {"prepared_index", "indexed_leaf", 5, 1, 64},
};

const ReaderCall* ReaderFor(std::string_view symbol) {
  for (const auto& call : reader_calls)
    if (symbol == call.caller) return &call;
  return nullptr;
}

struct EffectCall {
  std::string_view caller, target;
  std::size_t offset;
  bool tail = false;
};

constexpr EffectCall effect_calls[] = {
    {"fill_outer", "fill_tail", 0, true},
    {"fill_tail", "fill_cursor", 0, true},
    {"advance_tail", "advance_cursor", 0, true},
    {"swap_mixed_outer", "swap_mixed", 0, true},
    {"swap_mixed", "swap_fields", 4, true},
    {"swap_stack_outer", "swap_stack", 0, true},
    {"swap_stack", "swap_fields", 8, true},
    {"swap_tail", "swap_fields", 0, true},
    {"forward_tails", "dynamic_read_tail", 12, true},
    {"committed_tail", "address_target", 12, true},
    {"update_outer", "update_relay", 0, true},
    {"update_relay", "signed_update", 0, true},
    {"reset_relay", "signed_reset", 0, true},
    {"prepared", "stack_x", 12},
    {"clobbered", "stack_x", 12},
    {"unprepared", "stack_x", 8},
    {"result_effect", "stack_w", 4},
    {"call_low_word", "stack_w", 4},
    {"call_loop", "loop_value", 4},
    {"tail_loop", "loop_value", 0, true},
    {"tail_word", "stack_w", 0, true},
    {"branch_tail", "stack_w", 4, true},
    {"prepared_address", "address_target", 12},
    {"unprepared_address", "address_target", 8},
    {"reloaded_address", "address_target", 36},
    {"pair_outer", "pair_relay", 8},
    {"pair_relay", "independent_pair", 8, true},
    {"pair_computed", "independent_pair", 8, true},
    {"pair_header", "pair_prefix", 8, true},
    {"pair_prefix", "pair_shifted", 8, true},
    {"pair_shifted", "independent_pair", 4, true},
    {"field_nested", "nested_reader", 24, true},
    {"forward_nested", "nested_reader", 8, true},
    {"reload_nested", "nested_reader", 28, true},
};

const EffectCall* EffectFor(std::string_view symbol) {
  for (const auto& call : effect_calls)
    if (symbol == call.caller) return &call;
  return nullptr;
}

void CheckEffect(const string& symbol, const artifact::Source& source,
                 const artifact::Backend& backend) {
  // The mixed stateful/reader pair is checked together in CheckInterface.
  if (symbol == "saved_pair") return;
  const auto* expected = EffectFor(symbol);
  if (!expected) {
    Require(source.stateful_calls.empty(), symbol + ": spurious stateful call");
    return;
  }
  const auto functions = backend.Functions();
  const auto target = std::ranges::find(functions, expected->target, &artifact::Function::name);
  Require(target != functions.end(), symbol + ": missing stateful target");
  const auto index = static_cast<std::size_t>(target - functions.begin());
  const bool reader_arm = symbol == "forward_tails" || symbol == "committed_tail";
  Require(source.stateful_calls.size() == 1 && !source.load_result &&
              (source.text.find("read_") != string::npos) == reader_arm,
          symbol + ": expected one direct stateful call\n" + source.text);
  const auto& call = source.stateful_calls.front();
  const auto callee = std::get<artifact::Source>(backend.Recover(index));
  const auto& signature = callee.stateful;
  Require(call.offset == expected->offset && call.target == index && call.tail == expected->tail &&
              call.references == callee.stateful_references &&
              call.adapter_commits_result == callee.adapter_commits_result &&
              call.signature.inputs == signature.inputs &&
              call.signature.wide_inputs == signature.wide_inputs &&
              call.signature.result_register == signature.result_register &&
              call.signature.result_bits == signature.result_bits && signature.result_bits == 64,
          symbol + ": mismatched stateful call evidence");
  for (auto mask = signature.inputs; mask; mask &= mask - 1) {
    const unsigned slot = std::countr_zero(mask);
    Require(call.signature.ParameterBits(slot) == signature.ParameterBits(slot),
            symbol + ": mismatched effect parameter width");
  }
  const auto suffix = std::to_string(index);
  const auto invoke = source.text.find("effect_" + suffix + "(s, ");
  const auto link = source.text.find("s.x30 = ");
  Require(invoke != string::npos && (expected->tail ? link == string::npos : link < invoke) &&
              source.text.find("function_" + suffix + "(s);") == string::npos,
          symbol + ": wrong direct call or link update\n" + source.text);
  if (reader_arm) {
    const bool forward = symbol == "forward_tails";
    const auto reader = std::ranges::find(functions, std::string_view("word_leaf"), &artifact::Function::name);
    Require(reader != functions.end(), symbol + ": missing reader arm");
    const auto read = "read_" + std::to_string(reader - functions.begin()) + "(s, ";
    const auto& text = source.text;
    Require(source.stateful.result_bits == 64 && source.stateful.result_register == 0 &&
                source.stateful.inputs == 3 && source.stateful.wide_inputs == 3 &&
                call.adapter_commits_result == forward && source.adapter_commits_result == forward &&
                text.find((forward ? "return " : "s.x0 = ") + read) != string::npos &&
                text.find(read) == text.rfind(read) &&
                text.find("effect_" + suffix + "(s, ") == text.rfind("effect_" + suffix + "(s, ") &&
                // The committed callee already wrote X0. Its helper value
                // can be returned directly, with no second publication.
                text.find("return effect_" + suffix + "(s, ") != string::npos &&
                (text.find("return s.x0;") != string::npos) == !forward &&
                (text.find("return read_") != string::npos) == forward,
            symbol + ": inconsistent publication across tail exits\n" + text);
  }
  if (symbol == "pair_header" || symbol == "pair_prefix" || symbol == "pair_shifted") {
    const bool reads = symbol != "pair_shifted";
    const string member = reads ? "container2.address" : "entries1.base";
    string text = source.text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    const string remaining = symbol == "pair_header" ? "16" : "8";
    const auto definition = text.find(reads ? "constabcd::native::RecordArray<16,u64," + remaining +
                                                ">container2{{address0+8ull}};"
                                            : "constabcd::native::AddressArray<16>entries1{address0+8ull};");
    const auto publish = text.find("s.x0=" + member + ";");
    const auto consume = text.find("effect_" + suffix + "(s," + member + ",");
    Require((!reads || text.find("record0.field_0.load_le(s)") < definition) &&
                definition < publish && publish < consume && consume != string::npos,
            symbol + ": expected the actual one-hop member address\n" + source.text);
  }
  if (symbol == "call_loop" || symbol == "tail_loop") {
    const auto args = source.text.substr(invoke, source.text.find(';', invoke) - invoke);
    Require(call.references == 5 && callee.text.find("u64& inout0") != string::npos &&
                callee.text.find("u64& inout2") != string::npos &&
                source.stateful_references == 5 &&
                args.ends_with("(s, inout0, input1, inout2)") &&
                source.text.find("(s, s.x0, s.x1, s.x2);") != string::npos,
            symbol + ": lost register aliases\n" + source.text);
  }
  if (symbol == "reloaded_address") {
    Require(!call.references && source.address_steps.size() == 1 &&
                source.address_steps.front().argument_index == 0 &&
                source.address_steps.front().target == index,
            symbol + ": missing by-value address step");
    string text = source.text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    for (auto id : {3, 6}) {
      const string name = "member_8_address" + std::to_string(id);
      const auto definition = text.find("constu64" + name + "=address0+8ull;");
      const auto store = text.find("s.store_le<64>(stack_24_address," + name + ",true,false);");
      Require(definition < store && store != string::npos,
              symbol + ": lost branch-local member store\n" + source.text);
    }
    const auto load = text.find(
        "constu64member_8_address8=s.load_le<64>(stack_24_address,true,false);");
    const auto copy = text.find("constu64member_8_address9=member_8_address8;");
    const bool retained = copy != string::npos;
    const string argument = retained ? "member_8_address9" : "member_8_address8";
    const auto publish = text.find("s.x0=" + argument + ";");
    const auto invoke_copy = text.find("effect_" + suffix + "(s," + argument + ",");
    Require(load < publish && publish < invoke_copy && invoke_copy != string::npos &&
                (retained ? load < copy && copy < publish : text.find("value9=") == string::npos) &&
                text.find("stack_24_value") == string::npos,
            symbol + ": lost reloaded member argument\n" + source.text);
  }
}

void Assemble() {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("stateful.S");
  out << ".text\n";
  auto emit = [&](const Example& item) {
    out << ".global " << item.symbol << "\n.type " << item.symbol << ",%function\n"
        << item.symbol << ':' << item.body << ".size " << item.symbol << ",.-" << item.symbol << '\n';
  };
  for (const auto& item : examples) emit(item);
  emit(volatile_read);
  for (const auto& item : writer_controls) emit(item);
  out.close();
  cli_fixture::RunChecked({"ccache", "clang", "--target=aarch64-linux-gnu", "-march=armv8-a",
                           "-c", "stateful.S", "-o", "stateful.o"});
  cli_fixture::RunChecked({"aarch64-linux-gnu-ld", "-static", "-Ttext=0x400000", "-e", "stack_x",
                           "-o", "sample", "stateful.o"});
}

// Count architectural writes only between the producer and the next fault.
// A branch can publish either once at the join or once per arm.
void CheckLoadWrites(const string& symbol, const artifact::Source& source) {
  const auto& text = source.text;
  const bool narrow = symbol == "load_signed";
  const string method = narrow ? "record0.field_0.load_signed_le<64>(s)" : "record0.field_0.load_le(s)";
  const auto load = text.find(method);
  const auto store = text.find("record0.field_8.store_le(s,");
  Require(source.field_updates.empty() && source.field_extensions.size() == (narrow ? 1u : 0u),
          symbol + ": unrelated store reported as an update or wrong extension count");
  if (narrow) {
    const auto& extension = source.field_extensions.front();
    Require(extension.offset == 0 && extension.bits == 8 && extension.result_bits == 64 &&
                extension.sign, symbol + ": expected signed byte to X register");
    const artifact::AddressMembers members{{0, 8, true, false, {.sign_to_64 = true}},
                                            {8, 16, false, true}};
    Require(source.parameter_layouts.size() == 1 && source.parameter_layouts.front().members &&
                *source.parameter_layouts.front().members == members,
            symbol + ": extension belongs only to the byte read");
  }
  Require(text.find(narrow ? "GuestField<8> field_0;" : "GuestField<64> field_0;") < load &&
              text.find(narrow ? "GuestField<16> field_8;" : "GuestField<64> field_8;") < load,
          symbol + ": expected transfer widths, not register widths\n" + text);
  const auto first = text.find("s.x8 = ");
  Require(load < store && store != string::npos && load == text.rfind(method) &&
              text.find("s.load_le<") == string::npos && text.find("s.store_le<") == string::npos &&
              first < store, symbol + ": missing load or visible X8\n" + text);
  if (symbol == "load_replace" || symbol == "load_loop" || symbol == "load_discard") {
    Require(load < first && text.find("s.x8 = ", first + 1) > store,
            symbol + ": redundant load publication\n" + text);
    if (symbol == "load_discard")
      Require(text.find("= record0.field_0.load_le(s)") == string::npos,
              symbol + ": unused data\n" + text);
  } else if (symbol == "load_diamond") {
    const auto guard = text.find("if (", load);
    const auto second = text.find("s.x8 = ", first + 1);
    Require(load < first && (guard < store ? guard < first : store < second),
            symbol + ": load published before both overwriting arms\n" + text);
  }
}

void CheckForwardedInstances(const artifact::Source& source, bool reload) {
  const std::size_t site = reload ? 28 : 8;
  const std::vector<artifact::AddressArgument> arguments{
      {site, 0, 0, 24, {}, true, false, false}, {site, 1, 0, 8, {}, true, false, false}};
  const std::vector<artifact::SubobjectLayout> windows{
      {0, 8, 0, 4, {}, false}, {0, 24, 1, 2, 0, false}};
  const std::vector<artifact::SubobjectInstance> instances{
      {reload ? 12u : 0u, 0, reload}, {reload ? 20u : 4u, 1, reload}};
  Require(source.address_arguments == arguments && source.subobjects == windows &&
              source.subobject_instances == instances && source.address_fields.empty() &&
              !source.addresses.Registers() && source.stateful_calls.size() == 1,
          "wrong forwarding instances\n" + source.text);
  const auto target = source.stateful_calls.front().target;
  Require(source.address_steps == std::vector<artifact::AddressStep>{{0, target}, {1, target}} &&
              source.argument_layouts == std::vector<artifact::ArgumentLayout>{
              {0, target, 0, 1, 2, 2, false}, {1, target, 0, 0, 4, 2, false}},
          "wrong forwarded child slices");
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  const string outer = reload ? "child4" : "child1";
  const string inner = reload ? "child6" : "child2";
  const auto first = text.find("constabcd::native::GuestSubobject<8>" + outer +
                               (reload ? "{stack_8_value3};" : "{address0};"));
  const auto publish_outer = text.find("s.x1=" + outer + ".address;");
  const auto second = text.find("constabcd::native::GuestSubobject<8,16>" + inner +
                                (reload ? "{stack_8_value3_reread5};" : "{address0};"));
  const auto publish_inner = text.find("s.x0=" + inner + ".address;");
  const auto call = text.find("effect_" + std::to_string(target) + "(s," + inner +
                              ".address," + outer + ".address)");
  Require(first < publish_outer && publish_outer < second && second < publish_inner &&
              publish_inner < call && call != string::npos && text.find("record0") == string::npos &&
              text.find("member_") == string::npos, "wrong child instance use\n" + source.text);
  if (reload) {
    const auto load = text.find("stack_8_value3=stack_8.load_le(s);");
    const auto next = text.find("stack_8_value3_reread5=stack_8.load_le(s);");
    Require(load < first && publish_outer < next && next < second,
            "child address moved across a stack read\n" + source.text);
  }
}

void CheckNestedFields(const artifact::Source& source) {
  const std::vector<artifact::AddressArgument> arguments{
      {24, 0, 0, 24, {}, true, false, false}, {24, 1, 0, 8, {}, true, false, false}};
  const std::vector<artifact::SubobjectLayout> windows{
      {0, 8, 1, 4, {}, true}, {0, 24, 2, 2, 0, true}};
  Require(source.address_arguments == arguments && source.subobjects == windows &&
              source.address_fields.size() == 4 &&
              source.stateful_calls.size() == 1, "wrong nested field projection\n" + source.text);
  const auto target = source.stateful_calls.front().target;
  Require(source.address_steps == std::vector<artifact::AddressStep>{{0, target}, {1, target}},
          "nested arguments lost a call edge");
  Require(source.argument_layouts == std::vector<artifact::ArgumentLayout>{
              {0, target, 0, 2, 2, 2, false}, {1, target, 0, 1, 4, 2, false}},
          "mixed up nested argument slices");
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  const auto declaration = text.find(
      "conststruct{abcd::native::GuestField<64>field_0;"
      "struct{u64address;abcd::native::GuestField<64>field_0;"
      "struct{u64address;abcd::native::GuestField<32>field_0;"
      "abcd::native::GuestField<64>field_8;}child_16;}child_8;}record0");
  const auto outer = text.find("record0.child_8.field_0.load_le(s)");
  const auto inner = text.find("record0.child_8.child_16.field_0.load_le(s)");
  const auto last = text.find("record0.child_8.child_16.field_8.load_le(s)");
  const auto first = text.find("constu64member_8_address5=record0.child_8.address;");
  const auto publish_outer = text.find("s.x1=member_8_address5;");
  const auto second = text.find("constu64member_24_address6=record0.child_8.child_16.address;");
  const auto publish_inner = text.find("s.x0=member_24_address6;");
  const auto call = text.find("effect_" + std::to_string(target) +
                              "(s,member_24_address6,member_8_address5)");
  Require(declaration < outer && outer < inner && inner < last && last < first &&
              first < publish_outer && publish_outer < second && second < publish_inner &&
              publish_inner < call && call != string::npos,
          "wrong nested access order or argument path\n" + source.text);
}

void CheckFieldArgument(const string& symbol, const artifact::Source& source,
                        std::span<const artifact::Function> functions) {
  const auto target = std::ranges::find(functions, std::string_view("packet_reader"), &artifact::Function::name);
  Require(target != functions.end(), symbol + ": missing packet reader");
  const auto slot = static_cast<std::size_t>(target - functions.begin());
  const bool reload = symbol == "field_reload";
  const bool other = symbol == "field_other";
  const std::vector<artifact::AddressArgument> arguments{
      {reload ? 36u : 20u, 0, other ? 1u : 0u, 8, {}, true, false, false}};
  Require(source.address_arguments == arguments &&
              source.address_steps == std::vector<artifact::AddressStep>{{0, slot}} &&
              source.argument_layouts.size() == 1 && source.address_fields.size() == 4,
          symbol + ": missing argument or invented local field");
  const auto& view = source.argument_layouts.front();
  Require(view.argument_index == 0 && view.target == slot && !view.elements &&
              view.displacement == 0 && view.first_member == (other ? 0u : 1u) &&
              view.member_count == (other ? 2u : 3u) && view.observed_members == 2,
          symbol + ": incorrect child interval or observed member count");
  Require(source.parameter_layouts.size() == (other ? 2u : 1u),
          symbol + ": wrong number of entry bases");
  const auto& parent = source.parameter_layouts.back();
  const artifact::AddressMembers packet{{0, 32, true, false}, {8, 64, true, false}};
  const artifact::AddressMembers record{{0, 64, true, false}, {8, 32, true, false},
                                        {12, 32, true, false}, {16, 64, true, false},
                                        {24, 64, true, false}};
  Require(parent.base == arguments.front().base && parent.through_call &&
              parent.combined == !other && parent.displacement == (other ? 8 : 0) &&
              parent.members && *parent.members == (other ? packet : record),
          symbol + ": unexpected parent coordinates");
  for (const auto& field : source.address_fields)
    Require(!field.base && field.loads == 1 && !field.stores && field.displacement != 16,
            symbol + ": callee read attributed to caller");

  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
  const string member = reload ? "child9.address" : other ? "child5.address" : "member_8_address5";
  const string definition = reload ? "constabcd::native::GuestSubobject<8>child9{stack_8_value7};"
                                   : other ? "constabcd::native::GuestSubobject<8>child5{address1};"
                                   : "constu64" + member + "=";
  const bool rendered = !other && !reload;
  std::vector<artifact::SubobjectLayout> windows;
  if (!other) windows.push_back({0, 8, 1, 3, {}, rendered});
  else {
    windows.push_back({1, 8, 0, 2});
    Require(source.subobject_instances == std::vector<artifact::SubobjectInstance>{{16, 0, false}},
            symbol + ": wrong independent base definition");
  }
  Require(source.subobjects == windows, symbol + ": incorrect subobject proof");
  if (reload)
    Require(source.subobject_instances == std::vector<artifact::SubobjectInstance>{{32, 0, true}} &&
                text.find("member_8_address9") == string::npos,
            symbol + ": missing reloaded instance or redundant copy\n" + source.text);
  if (rendered) {
    Require(text.find("conststruct{abcd::native::GuestField<64>field_0;"
                      "struct{u64address;abcd::native::GuestField<32>field_0;}child_8;"
                      "abcd::native::GuestField<32>field_12;abcd::native::GuestField<64>field_24;}"
                      "record0") != string::npos, symbol + ": incorrect sparse window\n" + source.text);
  } else {
    Require(text.find("child_") == string::npos, symbol + ": invented a child address");
  }
  const auto load = text.find(rendered ? "record0.child_8.field_0.load_le(s)"
                                       : "record0.field_8.load_le(s)");
  const auto gap = text.find("record0.field_12.load_le(s)");
  const auto sibling = text.find("record0.field_24.load_le(s)");
  const auto add = text.find(definition);
  const auto publish = text.find("s.x0=" + member + ";");
  const auto invoke = text.find("read_" + std::to_string(slot) + "(s," + member + ")");
  Require(load < gap && gap < sibling && sibling < add && add < publish && publish < invoke &&
              invoke != string::npos, symbol + ": incorrect address evaluation order\n" + source.text);
  Require(rendered ? text.find(definition + "record0.child_8.address;") == add
                   : text.find("record0.field_8.address") == string::npos,
          symbol + ": wrong field address reuse\n" + source.text);
  if (reload) {
    const auto spill = text.find("s.store_le<64>(", sibling);
    const auto restore = text.find("s.load_le<64>(", spill);
    Require(sibling < spill && spill < restore && restore < add,
            symbol + ": missing stack reload before address calculation\n" + source.text);
  }
}

bool CopyIndex(std::string_view symbol) {
  return symbol == "private_index" || symbol == "visible_index" || symbol == "narrow_index";
}

void CheckIndexCopy(const string& symbol, const artifact::Source& source) {
  const bool visible = symbol == "visible_index";
  const bool narrow = symbol == "narrow_index";
  const auto& entry = source.stateful;
  const artifact::AddressIndex index{1, 32, false, 16};
  Require(entry.result_bits == 32 && entry.ParameterBits(1) == (narrow ? 64u : 32u) &&
              !source.stateful_references && source.address_arguments.size() == 1 &&
              source.address_arguments.front().index == index && source.address_arrays == 1,
          symbol + ": missing word index or reader interface\n" + source.text);
  string text = source.text;
  std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; });
  const auto copy = text.find("constu32value1=u32(index1);");
  const string operand = narrow ? "value1" : "index1";
  const auto element = text.find("array0[" + operand + "]");
  const auto write = text.find("s.x8=");
  const auto invoke = text.find("returnread_");
  Require(source.address_fields.empty() && text.find("InputElement") == string::npos &&
              text.find("AddressArray<16>array0{address0};") < element &&
              source.adapter_commits_result && text.find("s.x0=read_") == string::npos &&
              element < invoke && write < invoke && invoke != string::npos &&
              write == text.rfind("s.x8=") && (narrow ? copy < element : text.find("value1=") == string::npos),
          symbol + ": wrong subscript copy or publication count\n" + source.text);
  Require(visible ? write < element && text.find("s.x8=index1;") == write : element < write,
          symbol + ": X8 publication moved across the address computation\n" + source.text);
}

void CheckPublishedResult(const string& symbol, const artifact::Source& source) {
  const bool pair = symbol == "result_pair";
  const auto& text = source.text;
  const auto produce = text.find("result = ");
  const auto publish = text.find("s.x0 = result;");
  const auto restore = text.find(pair ? "s.load_pair_le<64>(" : "s.load_le<64>(", publish);
  const auto finish = text.find("return result;");
  Require(source.stateful.result_register == 0 && source.stateful.result_bits == (pair ? 32u : 64u) &&
              !source.adapter_commits_result && produce < publish && publish < restore &&
              restore < finish && finish != string::npos && produce == text.rfind("result = ") &&
              publish == text.rfind("s.x0 = ") && text.find("s.x0 = ", produce) == publish,
          symbol + ": expected one result publication before the faultable restore\n" + text);
  if (pair) {
    const auto load = text.find("s.load_le<32>(");
    Require(produce < load && load < publish && load == text.rfind("s.load_le<32>("),
            symbol + ": result load must execute exactly once\n" + text);
  }
}

void CheckCallResult(const string& symbol, const artifact::Source& source, const string& helper,
                     unsigned bits, bool publish) {
  const auto& text = source.text;
  const string type = bits == 32 ? "u32 " : "u64 ";
  const auto prototype = text.find(type + helper + "(");
  const auto link = text.find("s.x30 = ");
  const auto assignment = text.find("result = " + helper + "(");
  const auto declaration = text.find("const " + type + "result = ");
  const auto restore = text.find("s.load_le<64>(", assignment);
  const auto finish = text.find("return result;");
  Require(source.stateful.result_register == 0 && source.stateful.result_bits == bits &&
              !source.adapter_commits_result && prototype < link && link < assignment &&
              link < declaration && declaration < assignment &&
              assignment < restore && restore < finish && finish != string::npos &&
              text.find(helper + "(", prototype + type.size() + helper.size()) ==
                  text.rfind(helper + "("),
          symbol + ": expected one linked call and a result surviving the restore\n" + text);
  const auto write = text.find("s.x0 = ", link);
  Require(publish ? assignment < write && write < restore &&
                        write == text.find("s.x0 = result;") && write == text.rfind("s.x0 = ")
                  : write == string::npos,
          symbol + ": incorrect caller publication of BL result\n" + text);
}

void CheckInterface(const string& symbol, const artifact::Source& source,
                    std::span<const artifact::Function> functions) {
  const auto& entry = source.stateful;
  if (symbol == "packet_choice") {
    Require(!entry.result_bits && !source.store_bits && source.stateful_calls.empty() &&
                source.address_arguments == std::vector<artifact::AddressArgument>{
                    {12, 2, 3, 0, {}, false, true, false}, {20, 2, 3, 16, {}, false, true, false}},
            symbol + ": merged mutually exclusive stores");
    return;
  }
  if (symbol == "frame_selection" || symbol == "frame_single") {
    const auto target = std::ranges::find(functions,
        symbol == "frame_single" ? "packet_choice" : "select_outer", &artifact::Function::name);
    const auto call = "function_" + std::to_string(target - functions.begin()) + "(s);";
    Require(target != functions.end() && source.stateful_calls.empty() && !source.store_bits &&
                !entry.result_bits && source.text.find("s.x30 =") < source.text.find(call) &&
                source.text.find(call) != string::npos,
            symbol + ": lost raw call or link write");
    return;
  }
  if (symbol.starts_with("scatter")) {
    Require(!entry.result_bits && !source.scalar.result_bits && !source.store_bits &&
                source.stateful_calls.empty() && source.forwarded_results.empty(),
            symbol + ": invented a return or single-store contract");
    if (symbol != "scatter") {
      const auto target = std::ranges::find(functions,
          symbol == "scatter_outer" ? "scatter_tail" : "scatter", &artifact::Function::name);
      const auto call = "return function_" + std::to_string(target - functions.begin()) + "(s);";
      Require(target != functions.end() && source.text.find(call) != string::npos &&
                  source.text.find("s.x30 =") == string::npos,
              symbol + ": incorrect state transfer\n" + source.text);
    }
    return;
  }
  if (symbol == "select_outer" || symbol == "select_stores" ||
      symbol.starts_with("optional_") || symbol == "private_spill") {
    Require(!entry.result_bits && source.stateful_calls.empty() && !source.store_bits &&
                source.forwarded_results.empty() &&
                (source.text.find("s.x30 =") != string::npos) == (symbol == "optional_link"),
            symbol + ": invented a typed return or changed link writes");
    return;
  }
  if (symbol == "fill_cursor" || symbol == "fill_tail" || symbol == "fill_outer") {
    Require(entry.result_bits == 64 && entry.inputs == 7 && entry.wide_inputs == 7 &&
                source.stateful_references == 1 && !source.addresses.writes &&
                !source.forwarded_addresses.writes && source.parameter_layouts.empty(),
            symbol + ": lost cursor alias or invented a fixed destination\n" + source.text);
    return;
  }
  if (symbol == "result_effect" || symbol == "call_loop" || symbol == "tail_loop") {
    Require(source.forwarded_results.size() == 1, symbol + ": ambiguous return");
    const auto* origin = &source.forwarded_results.front();
    const bool tail = symbol == "tail_loop";
    Require(origin->definition == (tail ? 0 : 4) && origin->tail == tail &&
                origin->result_register == 0 && source.stateful_calls.size() == 1 &&
                origin->target == source.stateful_calls.front().target,
            symbol + ": missing full-width return origin");
  }
  if (symbol == "result_scalar" || symbol == "call_low_word" || symbol == "branch_tail")
    Require(source.forwarded_results.empty(), symbol + ": unproven forwarded result");
  if (symbol == "result_increment") {
    Require(source.scalar.result_bits == 32 && source.scalar.inputs == 1 && !entry.result_bits,
            symbol + ": expected scalar word callee");
    return;
  }
  Require(!source.scalar.result_bits && !source.computation.result_bits,
          symbol + ": effects exposed as pure computation");
  if (symbol == "result_scalar") {
    const auto target = std::ranges::find(functions, std::string_view("result_increment"),
                                          &artifact::Function::name);
    Require(target != functions.end(), symbol + ": missing scalar callee");
    CheckCallResult(symbol, source, "scalar_" + std::to_string(target - functions.begin()), 32, true);
  }
  if (symbol == "result_effect" || AddressCaller(symbol)) {
    const bool publish = symbol == "result_effect";
    Require(source.stateful_calls.size() == 1 &&
                source.stateful_calls.front().adapter_commits_result == publish,
            symbol + ": incorrect callee commit contract");
    CheckCallResult(symbol, source, "effect_" + std::to_string(source.stateful_calls.front().target),
                    64, publish);
  }
  if (symbol == "call_loop")
    Require(source.text.find("result = effect_") == string::npos,
            symbol + ": reference call cannot snapshot the result");
  if (symbol == "result_single" || symbol == "result_pair" || symbol == "address_target" ||
      symbol == "call_index" || symbol == "offset_word" || symbol == "prepared_index")
    CheckPublishedResult(symbol, source);
  if (symbol == "result_field_word" || symbol == "result_field_sum") {
    const bool word = symbol == "result_field_word";
    const auto& text = source.text;
    const auto produce = text.find(word ? "const u32 result = " : "const u64 result = ");
    const auto load = text.find("record0.field_0.load_le(s)");
    const auto publish = text.find("s.x0 = result;");
    const auto store = text.find("record0.field_8.store_le(s, ");
    const auto next = text.find("record0.field_16.load_le(s)");
    const auto finish = text.find("return result;");
    Require(entry.result_register == 0 && entry.result_bits == (word ? 32u : 64u) &&
                !source.adapter_commits_result && (word ? produce < load : load < produce) &&
                load < publish && produce < publish && publish < store && store < next &&
                next < finish && finish != string::npos && text.find("s.x0 = ") == publish &&
                text.rfind("s.x0 = ") == publish,
            symbol + ": expected result publication before both later field accesses\n" + text);
  }
  if (symbol == "result_after_join") {
    CheckPublishedResult(symbol, source);
    Require(source.text.find("const u64 result = ") != string::npos &&
                source.text.find("u64 result;") == string::npos,
            symbol + ": expected immutable result after the join\n" + source.text);
  }
  if (symbol == "result_join") {
    const auto& text = source.text;
    const auto declaration = text.find("u64 result = ");
    const auto first = text.find("result = ");
    const auto publish = text.find("s.x0 = result;");
    const auto guard = text.find("if (");
    const auto second = text.rfind("result = ");
    const auto overwrite = text.rfind("s.x0 = result;");
    const auto restore = text.find("s.load_le<64>(");
    const auto finish = text.find("return result;");
    Require(entry.result_bits == 64 && entry.result_register == 0 && !source.adapter_commits_result &&
                declaration != string::npos && declaration + 4 == first && text.find("u64 result;") == string::npos &&
                first < publish && publish < guard && guard < second &&
                second < overwrite && overwrite < restore && restore < finish && finish != string::npos &&
                text.find("s.x0 = ") == publish && text.find("s.x0 = ", publish + 1) == overwrite &&
                text.rfind("s.x0 = ") == overwrite,
            symbol + ": expected both definitions to publish before the common restore\n" + text);
  }
  if (symbol == "result_mixed_join")
    Require(entry.result_bits == 64 && !source.adapter_commits_result &&
                source.text.find("return result;") == string::npos,
            symbol + ": merged W0 and X0 definitions into a named result\n" + source.text);
  if (symbol == "result_adds" || symbol == "result_subs") {
    const bool add = symbol == "result_adds";
    const auto& text = source.text;
    const auto flags = text.find(add ? "add_flags(s, " : "sub_flags(s, ");
    const auto produce = text.find(add ? "const u64 result = " : "const u32 result = ");
    const auto publish = text.find("s.x0 = result;");
    const auto finish = text.find("return result;");
    Require(entry.inputs == 3 && entry.result_bits == (add ? 64u : 32u) && entry.result_register == 0 &&
                !source.adapter_commits_result && flags < produce && produce < publish &&
                publish < finish && finish != string::npos && text.find("s.x0 = ") == publish &&
                text.rfind("s.x0 = ") == publish,
            symbol + ": expected flags from old inputs before result publication\n" + text);
  }
  if (CopyIndex(symbol) || symbol == "dynamic_read_tail" || symbol == "forward_tails" ||
      symbol == "committed_tail") {
    const auto self = std::ranges::find(functions, symbol, &artifact::Function::name);
    Require(self != functions.end(), symbol + ": missing tail caller");
    const auto id = std::to_string(self - functions.begin());
    const auto adapter = source.text.find("void function_" + id + "(RegisterState& s)");
    const auto invoke = "effect_" + id + "(s, ";
    const auto commit = source.text.find("s.x0 = " + invoke);
    Require(adapter < source.text.find(invoke) && source.text.find(invoke) != string::npos &&
                source.text.find(invoke) == source.text.rfind(invoke) &&
                (commit != string::npos) == (symbol != "committed_tail"),
            symbol + ": wrong tail adapter publication\n" + source.text);
  }
  constexpr std::string_view instance_header = "#include \"abcd/native/guest_subobject.h\"";
  const auto instance = source.text.find(instance_header);
  const bool forwarding = symbol == "forward_nested" || symbol == "reload_nested";
  if (forwarding || symbol == "field_reload" || symbol == "field_other") {
    const auto fields = source.text.find("#include \"abcd/native/guest_field.h\"");
    Require(instance != string::npos && instance == source.text.rfind(instance_header) &&
                (symbol == "forward_nested" ? fields == string::npos : fields < instance) &&
                instance < source.text.find("abcd::native::GuestSubobject<"),
            symbol + ": wrong guest subobject header order");
    if (forwarding) return CheckForwardedInstances(source, symbol == "reload_nested");
  } else {
    Require(source.subobject_instances.empty() && instance == string::npos &&
                source.text.find("GuestSubobject<") == string::npos,
            symbol + ": unexpected independent address instance");
  }
  if (symbol.starts_with("field_"))
    Require(!source.address_fields.empty(), symbol + ": missing local field view");
  if (!source.address_fields.empty()) {
    constexpr std::string_view include = "#include \"abcd/native/guest_field.h\"";
    const auto header = source.text.find(include);
    const auto array = source.text.find("#include \"abcd/native/address_array.h\"");
    Require(header != string::npos && header == source.text.rfind(include) &&
                (array == string::npos || array < header),
            symbol + ": missing or misplaced guest field header");
    // Nested records use relative names. Check their full declarations separately.
    if (symbol == "field_nested") return CheckNestedFields(source);
    if (symbol == "field_post") {
      const auto& text = source.text;
      const auto first = text.find("record0.field_0.load_le(s)");
      const auto second = text.rfind("record0.field_0.load_le(s)");
      const auto value = text.find("const u64 member_8_address4 = record0.child_8.address;");
      const auto publish = text.find("s.x0 = member_8_address4;");
      const auto invoke = text.find("(s, member_8_address4)");
      Require(source.subobjects == std::vector<artifact::SubobjectLayout>{{0, 8, 1, 3, {}, true}} &&
                  first < second && second < value && value < publish && publish < invoke &&
                  invoke != string::npos, "wrong post-index argument order\n" + text);
      return;
    }
    if (symbol == "field_direct") return CheckFieldArgument(symbol, source, functions);
    auto position = header;
    for (const auto& field : source.address_fields) {
      position = source.text.find("abcd::native::GuestField<" + std::to_string(field.bits) +
                                  "> field_" + std::to_string(field.displacement) + ";", position);
      Require(position != string::npos, symbol + ": wrong field width or order\n" + source.text);
      ++position;
    }
  }
  if (symbol.starts_with("load_")) CheckLoadWrites(symbol, source);
  if (symbol == "moving_base") {
    const auto read = source.text.find("s.load_le<32>(abcd::native::AddressArray<4>{");
    const auto write = source.text.find("s.store_le<32>(abcd::native::AddressArray<4>{");
    Require(source.uses_local_address_array && read < write && write != string::npos,
            "lost changing base or signed subscript\n" + source.text);
  }
  if (symbol == "update") {
    // One physical interval is a parameter observation, not a record view.
    const artifact::AddressMembers members{{0, 64, true, true, {.update = true}}};
    Require(source.parameter_layouts.size() == 1 && source.parameter_layouts.front().members &&
                *source.parameter_layouts.front().members == members &&
                source.address_fields.empty() && source.field_extensions.empty() &&
                source.field_updates.empty() && source.scalar_fields == 1 &&
                source.text.find("GuestField<64> field0{address0};") < source.text.find("field0.load_le(s)") &&
                source.text.find("field0.load_le(s)") < source.text.find("field0.store_le(s, ") &&
                source.text.find("field0.store_le(s, ") != string::npos,
            symbol + ": wrong single-member update or invented record\n" + source.text);
  }
  if (symbol == "update_outer" || symbol == "update_relay" || symbol == "reset_relay") {
    const artifact::AddressMembers members{
        {0, 16, true, true, {.sign_to_32 = true, .update = symbol != "reset_relay"}},
        {8, 64, true, false}};
    Require(entry.inputs == 1 && entry.wide_inputs == 1 && entry.result_bits == 64 &&
                entry.result_register == 0 && source.parameter_layouts.size() == 1 &&
                source.parameter_layouts.front().base == 0 &&
                source.parameter_layouts.front().through_call &&
                source.parameter_layouts.front().members &&
                *source.parameter_layouts.front().members == members &&
                source.address_fields.empty() && source.field_extensions.empty() &&
                source.field_updates.empty(),
            symbol + ": wrong writer signature, inherited uses or invented local access");
  }
  if (symbol == "signed_update" || symbol == "signed_reset") {
    const bool update = symbol == "signed_update";
    const artifact::AddressMembers members{
        {0, 16, true, true, {.sign_to_32 = true, .update = update}}, {8, 64, true, false}};
    Require(source.parameter_layouts.size() == 1 && source.parameter_layouts.front().members &&
                *source.parameter_layouts.front().members == members,
            symbol + ": member evidence disagrees with the stored value");
    Require(source.field_extensions.size() == 1 && source.field_updates.size() == (update ? 1u : 0u),
            symbol + ": wrong field evidence");
    const auto& extension = source.field_extensions.front();
    Require(extension.offset == 0 && extension.bits == 16 && extension.result_bits == 32 &&
                extension.sign, symbol + ": expected signed halfword to W register");
    if (update) {
      const auto& evidence = source.field_updates.front();
      Require(evidence.load_offset == 0 && evidence.store_offset == 8,
              symbol + ": wrong update sites");
    }
    const auto& text = source.text;
    const auto load = text.find("record0.field_0.load_signed_le<32>(s)");
    const auto store = text.find("record0.field_0.store_le(s, ");
    const auto next = text.find("record0.field_8.load_le(s)");
    Require(load < store && store < next && next != string::npos, symbol + ": wrong order\n" + text);
  }
  if (DynamicTail(symbol)) {
    const bool read = symbol == "dynamic_read_tail";
    const std::string_view leaf = read ? "packet_reader" : "packet_writer";
    const auto target = std::ranges::find(functions, leaf, &artifact::Function::name);
    Require(target != functions.end(), symbol + ": missing memory tail target");
    const string name = (read ? "read_" : "write_") + std::to_string(target - functions.begin());
    const auto invoke = source.text.find(name + "(s, ");
    Require(invoke != string::npos && source.text.find("s.x30 = ") == string::npos &&
                !source.load_result && !source.store_bits && source.address_arguments.empty() &&
                source.address_steps.empty() && source.adapter_commits_result == read,
            symbol + ": invalid memory tail or invented static argument\n" + source.text);
    if (read) {
      Require(entry.inputs == 1 && entry.wide_inputs == 1 && entry.ParameterBits(0) == 64 &&
                  entry.result_register == 0 && entry.result_bits == 64 &&
                  !source.stateful_references &&
                  source.text.find("return " + name + "(s, ") != string::npos &&
                  source.text.find("s.x0 = " + name + "(s, ") == string::npos,
              symbol + ": missing dynamic read interface or result publication\n" + source.text);
    } else {
      Require(!entry.inputs && !entry.result_bits && !source.stateful_references,
              symbol + ": writer tail invented a return interface\n" + source.text);
    }
    return;
  }
  if (symbol.starts_with("field_")) return CheckFieldArgument(symbol, source, functions);
  if (symbol == "packet_reader" || symbol == "packet_writer") {
    const bool read = symbol == "packet_reader";
    if (read) {
      const artifact::AddressMembers members{{0, 32, true, false}, {8, 64, true, false}};
      Require(source.argument_layouts.empty() && source.parameter_layouts.size() == 1 &&
                  source.parameter_layouts.front().members &&
                  *source.parameter_layouts.front().members == members,
              symbol + ": imported caller fields into the shared leaf");
    }
    Require(!entry.result_bits && source.memory_parameters.base == (read ? 0 : 2) &&
                (read ? source.load_result == 0 && source.load_bits == 64 && !source.store_bits
                      : !source.load_result && source.store_input == 0 && source.store_bits == 64),
            symbol + ": invalid memory leaf\n" + source.text);
    return;
  }
  if (AddressCaller(symbol) || symbol == "address_target") {
    Require(!source.load_result && source.text.find("read_") == string::npos,
            symbol + ": stateful call replaced by a reader\n" + source.text);
    if (AddressCaller(symbol)) {
      const auto* effect = EffectFor(symbol);
      Require(source.address_arguments.size() == 1, symbol + ": missing or duplicate address argument");
      const auto& argument = source.address_arguments.front();
      Require(effect && argument.offset == effect->offset && argument.argument == 0 &&
                  argument.base == 0 && argument.displacement == 8 && !argument.index.width &&
                  argument.read && !argument.write && !argument.indexed &&
                  !(source.forwarded_addresses.Registers() & 1u),
              symbol + ": misclassified X0 + 8 address argument");
    } else {
      Require(source.addresses.reads == 1 && !source.addresses.writes && !source.addresses.indexed,
              symbol + ": lost read-only X0 dependency");
    }
    Require(entry.inputs == 3 && entry.wide_inputs == 3 && entry.result_register == 0 &&
                entry.result_bits == 64 && !source.adapter_commits_result,
            symbol + ": lost stateful return or inputs\n" + source.text);
    return;
  }
  if (symbol == "saved_pair") {
    const auto target = [&](std::string_view name) {
      const auto it = std::ranges::find(functions, name, &artifact::Function::name);
      Require(it != functions.end(), symbol + ": missing " + string(name));
      return static_cast<std::size_t>(it - functions.begin());
    };
    const auto first = target("touch_saved");
    const auto second = target("indexed_leaf");
    Require(source.stateful_calls.size() == 1 && source.stateful_calls.front().target == first &&
                source.stateful_calls.front().offset == 20 && !source.stateful_calls.front().tail,
            symbol + ": missing ordinary stateful call");
    const auto& text = source.text;
    const auto invoke = text.find("effect_" + std::to_string(first) + "(s, ");
    const auto read = text.find("read_" + std::to_string(second) + "(s, ");
    const auto end = text.find(';', read);
    Require(invoke < read && end != string::npos && text.find("s.x19", invoke) < end &&
                text.find("s.x20", invoke) > end,
            symbol + ": expected fresh X19 and surviving X20 definition\n" + text);
    return;
  }
  if (symbol == "pair_outer" || symbol == "pair_relay" ||
      symbol == "pair_computed" || symbol == "pair_shifted" ||
      symbol == "pair_prefix" || symbol == "pair_header") {
    const bool header = symbol == "pair_header";
    const bool reads = header || symbol == "pair_prefix";
    const bool shifted = reads || symbol == "pair_shifted";
    const unsigned base = symbol == "pair_relay" ? 2 : 0;
    const unsigned slot = symbol == "pair_outer" ? 2 : 0;
    const unsigned inputs = symbol == "pair_outer" ? 3 : symbol == "pair_relay" ? 6 : 7;
    const std::vector<artifact::AddressArgument> arguments{
        {symbol == "pair_shifted" ? 4u : 8u, slot, base, shifted ? 8 : 0, {}, true, false, true}};
    Require(source.address_arguments == arguments && source.parameter_layouts.empty() &&
                source.address_steps.empty() && !source.address_arrays &&
                source.uses_local_address_array == shifted &&
                !source.stateful_roles.indices && source.indexed_accesses.empty() &&
                source.text.find("entries1[") == string::npos,
            symbol + ": invented an element location or index\n" + source.text);
    if (reads) {
      Require(source.addresses.reads == 1 && !source.addresses.writes && !source.addresses.indexed &&
                  source.address_fields.size() == 1, symbol + ": incorrect local prefix reads");
      const auto& field = source.address_fields.front();
      Require(source.text.find("record0{{address0}};") != string::npos &&
                  !field.base && !field.displacement && !field.index.width &&
                  field.bits == (header ? 64u : 32u) && field.loads == 1 && !field.stores,
              symbol + ": inherited fields counted as local reads");
    } else {
      Require(!source.addresses.Registers() && source.address_fields.empty(),
              symbol + ": invented a local access");
    }
    const auto forwarded = shifted ? 0u : (1u << base);
    Require(source.forwarded_addresses.reads == forwarded &&
                source.forwarded_addresses.indexed == forwarded && !source.forwarded_addresses.writes,
            symbol + ": incorrect forwarded address role");
    Require(entry.inputs == inputs && entry.wide_inputs == (1u << base) &&
                entry.result_register == 0 && entry.result_bits == 64,
            symbol + ": unexpected forwarding signature\n" + source.text);
    Require(source.element_layouts.size() == 1, symbol + ": missing forwarded element type");
    const auto& element = source.element_layouts.front();
    // The relay copies one argument into both index slots. The computed
    // case only retains W1, since W2 is no longer its entry value.
    const unsigned indices = shifted ? 6u : 2u;
    Require(element.index_uses.word == indices && !element.index_uses.wide &&
                source.stateful_roles.forwarded_indices == indices &&
                source.text.find("const u32 index1") != string::npos &&
                (source.text.find("const u32 index2") != string::npos) == shifted,
            symbol + ": wrong forwarded subscript identities\n" + source.text);
    const artifact::AddressMembers fields{{0, 32, true, false}, {8, 64, true, false}};
    const int anchor = header ? 24 : reads ? 16 : shifted ? 8 : 0;
    Require(source.argument_layouts.size() == 1 && source.stateful_calls.size() == 1,
            symbol + ": missing element context");
    const auto& view = source.argument_layouts.front();
    Require(view.argument_index == 0 && view.target == source.stateful_calls.front().target &&
                view.elements && view.displacement == anchor - arguments.front().displacement &&
                view.first_member == 0 && view.member_count == 2 && view.observed_members == 2,
            symbol + ": prefix or caller anchor leaked into child context");
    Require(element.base == base && element.stride == 16 && element.members &&
                *element.members == fields && element.displacement == anchor &&
                element.forward_word_indices, symbol + ": changed forwarded element shape");
    if (reads) {
      artifact::AddressMembers prefix;
      if (header) prefix.push_back({0, 64, true, false});
      prefix.push_back({header ? 8 : 0, 32, true, false});
      Require(element.prefix && *element.prefix == prefix, symbol + ": incorrect prefix coordinates");
    } else {
      Require(!element.prefix, symbol + ": inferred a prefix without a read");
    }
    return;
  }
  if (symbol == "independent_pair") {
    const std::vector<artifact::AddressArgument> arguments{
        {16, 0, 0, 0, {1, 32, false, 16}, true, false, false},
        {36, 0, 0, 8, {2, 32, false, 16}, true, false, false}};
    Require(source.address_arguments == arguments && source.parameter_layouts.empty() &&
                source.address_steps.empty() && source.element_layouts.size() == 1,
            symbol + ": conflated independent element addresses\n" + source.text);
    Require(source.argument_layouts.size() == 2, symbol + ": missing leaf contexts");
    for (std::size_t i = 0; i < 2; ++i) {
      const auto& view = source.argument_layouts[i];
      Require(view.argument_index == i && view.target < functions.size() &&
                  functions[view.target].name == (i ? "member_leaf" : "word_leaf") &&
                  !view.elements && !view.displacement && view.first_member == i &&
                  view.member_count == 1 && view.observed_members == 1,
              symbol + ": expected a single field in each non-element child");
    }
    const auto& layout = source.element_layouts.front();
    const artifact::AddressMembers fields{{0, 32, true, false}, {8, 64, true, false}};
    Require(layout.base == 0 && layout.stride == 16 && layout.members && *layout.members == fields &&
                layout.index_uses.word == 6 && !layout.index_uses.wide &&
                !layout.displacement && !layout.prefix && layout.forward_word_indices &&
                source.uses_local_address_array && !source.address_arrays,
            symbol + ": expected one shared element shape with local subscripts");
    string text = source.text;
    std::erase_if(text, [](char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; });
    const auto first = text.find("element4_address=abcd::native::AddressArray<16>{");
    const auto first_call = text.find("(s,element4_address)", first);
    const auto index = text.find("s.load_le<32>(", first_call);
    const auto base = text.find("s.load_le<64>(", index);
    const auto second = text.find("element8_address=abcd::native::AddressArray<16>{", base);
    const auto member = text.find("ElementField<8,64>element_field9{element8_address};", second);
    Require(first < first_call && first_call < index && index < base &&
                base < second && second < member &&
                text.find("(s,element_field9.address)", member) != string::npos,
            symbol + ": missing ordered element and member computations\n" + source.text);
    return;
  }
  if (CopyIndex(symbol)) return CheckIndexCopy(symbol, source);
  if (symbol == "reload_pair") {
    Require(source.element_layouts.empty(), symbol + ": one index is not a multi-index layout");
    const artifact::AddressIndex index{1, 32, false, 16};
    const std::vector<artifact::AddressArgument> arguments{
        {16, 0, 0, 0, index, true, false, false}, {32, 0, 0, 0, index, true, false, false}};
    Require(source.address_arguments == arguments && source.address_steps.size() == 2,
            symbol + ": lost base or word index across the first reader\n" + source.text);
    const artifact::AddressMembers fields{{0, 32, true, false}, {8, 64, true, false}};
    Require(source.parameter_layouts.size() == 1, symbol + ": missing shared layout");
    const auto& layout = source.parameter_layouts.front();
    Require(layout.base == 0 && layout.displacement == 0 && layout.index == index &&
                layout.through_call && !layout.combined && layout.members && *layout.members == fields,
            symbol + ": inconsistent reader fields");
    return;
  }
  if (symbol == "word_leaf" || symbol == "indexed_leaf") {
    const bool indexed = symbol == "indexed_leaf";
    const auto& memory = source.memory_parameters;
    Require(source.load_result == 0 && source.load_bits == (indexed ? 64u : 32u) &&
                memory.base == 0 && memory.index_width == (indexed ? 64u : 0u) &&
                (!indexed || memory.index == 1),
            symbol + ": lost typed reader\n" + source.text);
    return;
  }
  if (const auto* call = ReaderFor(symbol)) {
    const auto target = std::ranges::find(functions, call->target, &artifact::Function::name);
    Require(target != functions.end(), symbol + ": missing reader");
    const auto name = "read_" + std::to_string(target - functions.begin());
    const auto invoke = source.text.find(name + "(s, ");
    if (symbol == "call_word" || symbol == "fixed_index")
      CheckCallResult(symbol, source, name, call->result_bits, true);
    else
      Require(source.text.find("result = " + name + "(") == string::npos,
              symbol + ": reader does not define the final X0");
    Require(entry.inputs == call->inputs && entry.wide_inputs == call->wide_inputs &&
                entry.result_register == 0 && entry.result_bits == call->result_bits &&
                source.text.find("s.x30 = ") < invoke && invoke != string::npos,
            symbol + ": wrong reader call or stateful interface\n" + source.text);
    // Exclude argument preparation and the caller adapter. Only the final
    // X0 value at the faulting restore needs publication in this interval.
    const auto link = source.text.find("s.x30 = ");
    const auto restore = source.text.find("s.load_le<64>(", invoke);
    const auto publish = source.text.find("s.x0 = ", link);
    if (symbol == "discard_word")
      Require(invoke < publish && source.text.find("= " + name + "(s, ") == string::npos,
              symbol + ": unused reader result\n" + source.text);
    Require(publish < restore && restore != string::npos &&
                source.text.find("s.x0 = ", publish + 1) > restore,
            symbol + ": expected one X0 write before link restore\n" + source.text);
    for (auto mask = call->inputs; mask; mask &= mask - 1) {
      const unsigned slot = std::countr_zero(mask);
      Require(entry.ParameterBits(slot) == (call->wide_inputs & (1u << slot) ? 64u : 32u),
              symbol + ": wrong reader parameter width");
    }
    return;
  }
  if (symbol == "clobbered" || symbol == volatile_read.symbol) {
    Require(!entry.result_bits && !entry.inputs, symbol + ": unproven call state");
    return;
  }
  if (symbol == "prepared" || symbol == "unprepared" || symbol == "call_loop" || symbol == "tail_loop") {
    Require(entry.result_bits == 64 && entry.result_register == 0 && entry.inputs == 7 &&
                entry.wide_inputs == 7 && !source.adapter_commits_result,
            symbol + ": lost private call or signature\n" + source.text);
    return;
  }
  if (symbol == "loop_value") {
    Require(entry.result_bits == 64 && entry.wide_inputs == 7 && source.stateful_references == 5 &&
                !source.adapter_commits_result, symbol + ": loop feedback not preserved\n" + source.text);
    return;
  }
  if (symbol == "outer_exit") {
    Require(entry.result_bits == 64 && entry.wide_inputs == 6 &&
                source.text.find("[&] {") < source.text.find("if (input2") &&
                source.text.find("if (input2") != string::npos,
            symbol + ": missing parameter for nested control flow\n" + source.text);
    return;
  }
  if (symbol == "two_returns") {
    Require(!source.adapter_commits_result && entry.result_bits == 64 &&
                source.text.find("return result;") == string::npos,
            symbol + ": cannot defer one arm of a two-return function\n" + source.text);
    return;
  }
  if (symbol == "before_store") {
    const auto store = source.text.find("field0.store_le(s, ");
    Require(entry.result_bits == 64 && !source.adapter_commits_result &&
                source.scalar_fields == 1 && store != string::npos && source.text.find("s.x0 = ") < store,
            symbol + ": post-write fault would see old result");
    return;
  }
  if (symbol == "branch_tail") {
    Require(entry.inputs == 7 && entry.wide_inputs == 5 && entry.result_bits == 64 &&
                !source.adapter_commits_result, symbol + ": lost conditional result\n" + source.text);
    return;
  }
  if (symbol != "stack_x" && symbol != "stack_w" && symbol != "call_low_word" &&
      symbol != "tail_word") return;
  const bool word = symbol != "stack_x";
  Require(entry.result_bits == 64 && entry.result_register == 0, symbol + ": expected X0 result");
  Require(entry.inputs == 3 && entry.wide_inputs == (word ? 1u : 3u),
          symbol + ": wrong stateful input slots");
  Require(entry.ParameterBits(0) == 64 && entry.ParameterBits(1) == (word ? 32u : 64u),
          symbol + ": wrong parameter widths");
}

using Code = std::pair<std::uint64_t, string>;
std::map<string, Code> Inspect(const string& image, std::vector<quality::Translation>* translations,
                               string* checked_fill = nullptr) {
  const artifact::Bytes bytes{reinterpret_cast<const std::uint8_t*>(image.data()), image.size()};
  const auto* frontend = artifact::SelectFrontend(bytes);
  Require(frontend && frontend->Format() == "elf", "expected ELF frontend");
  std::map<string, Code> code;
  const auto status = frontend->Visit(bytes, [&](const artifact::Backend& backend) {
    Require(backend.Describe().machine == "arm64", "expected ARM64 target");
    auto check_writers = [&] {
      const auto functions = backend.Functions();
      auto slot = [&](std::string_view name) {
        const auto found = std::ranges::find(functions, name, &artifact::Function::name);
        Require(found != functions.end(), "missing writer control " + string(name));
        return static_cast<std::size_t>(found - functions.begin());
      };
      auto recover = [&](std::string_view name) { return backend.Recover(slot(name)); };
      const auto active_frame = recover("scatter_unrestored");
      const auto* refusal = std::get_if<artifact::Failure>(&active_frame);
      Require(refusal && refusal->reason == "unbalanced_stack" && refusal->offset == 4,
              "tail call did not validate the outgoing frame");
      for (const auto& [name, reason] : {std::pair{"optional_dirty_link", "link_register_modified"},
                                         std::pair{"optional_dirty_saved", "preserved_register_modified"}}) {
        const auto dirty = recover(name);
        const auto* failure = std::get_if<artifact::Failure>(&dirty);
        Require(failure && failure->reason == reason,
                string(name) + ": expected " + reason + ", got " +
                    (failure ? string(failure->reason) : "source"));
      }
      for (const auto& [name, child] : {std::pair{"release_outer", "tail_release"},
                                        std::pair{"tail_release", "release_update"}}) {
        artifact::RecoveryEvidence evidence;
        const auto result = backend.Recover(slot(name), nullptr, &evidence);
        const auto* source = std::get_if<artifact::Source>(&result);
        const auto& facts = evidence.summary.entry_guarantees;
        Require(source && source->stateful_calls.empty() && !source->stateful.result_bits &&
                source->text.find("return function_" + std::to_string(slot(child)) + "(s);") != string::npos &&
                facts.return_convention && !facts.preserves_caller_frame && !facts.no_memory_write &&
                !facts.no_fault, string(name) + ": expected a full-state tail with external writes");
        Require(std::get<artifact::Source>(recover(name)).text == source->text, "cached release tail");
      }
      const auto invalid = recover("release_unrestored");
      Require(std::get<artifact::Failure>(invalid).reason == "unbalanced_stack", "unrestored release tail");
      for (const auto name : {"call_update_outer", "call_release", "call_release_frame", "call_fill", "call_fill_frame",
                              "call_scatter", "call_optional"}) {
        auto rejected = recover(name);
        const auto* failure = std::get_if<artifact::Failure>(&rejected);
        Require(failure && failure->reason == "unproven_callee",
                string(name) + ": invalid writer edge was not rejected");
      }
      const auto caller = slot("call_fill");
      const auto release = backend.RecoverChecked(slot("call_release"));
      Require(release && release->checked_registers == (1u << 30) &&
              release->checked_writes.size() == 1 && release->checked_writes[0].writes.empty() &&
              !backend.RecoverChecked(slot("call_release_frame")), "release tail lost its external barrier");
      const auto scatter = backend.RecoverChecked(slot("call_scatter"));
      Require(scatter && scatter->checked_registers == (1u << 30) &&
                  scatter->checked_writes.size() == 1 && scatter->checked_writes.front().through_call &&
                  scatter->checked_writes.front().offset == 4 &&
                  scatter->checked_writes.front().saves.size() == 1 &&
                  scatter->checked_writes.front().saves.front().reg == 30,
              "state-only tail chain lost its external write barrier");
      // The tail changes the value in X1, not the destination in X0.
      const auto& ranges = scatter->checked_writes.front().writes;
      Require(ranges.size() == 2 && ranges[0].input == 0 && ranges[0].begin == 0 && ranges[0].end == 8 &&
                  ranges[1].input == 0 && ranges[1].begin == 16 && ranges[1].end == 24,
              "state-only tail chain lost its disjoint writes");
      for (const auto name : {"scatter", "scatter_tail", "scatter_outer", "optional_scatter",
                              "optional_outer", "optional_link", "optional_link_outer"}) {
        artifact::RecoveryEvidence evidence;
        const auto result = backend.Recover(slot(name), nullptr, &evidence);
        const auto facts = evidence.summary.entry_guarantees;
        Require(std::holds_alternative<artifact::Source>(result) && facts.return_convention &&
                    !facts.preserves_caller_frame && !facts.no_memory_write && !facts.no_fault &&
                    !facts.no_normal_return, string(name) + ": incorrect writer guarantees");
      }
      const auto fill = backend.RecoverChecked(caller);
      Require(fill && fill->checked_registers == (1u << 30) && fill->checked_writes.size() == 1 &&
                  fill->checked_writes.front().through_call && fill->checked_writes.front().offset == 4 &&
                  fill->checked_writes.front().writes.empty() && !backend.RecoverChecked(slot("call_fill_frame")),
              "unknown cursor footprint must guard the link and reject a local frame argument");
      if (checked_fill)
        *checked_fill = fill->body.text + "\nauto checked_fill = checked_function_" +
                        std::to_string(caller) + ";\n";
      Require(std::holds_alternative<artifact::Source>(recover("release_update")),
              "release control must be recoverable on its own");
      auto accepted = recover("update_outer");
      const auto* source = std::get_if<artifact::Source>(&accepted);
      Require(source != nullptr, "BL rejection poisoned the tail writer chain");
      CheckInterface("update_outer", *source, functions);
      CheckEffect("update_outer", *source, backend);
    };
    // Discover the invalid BL first on the guest, last on the sample.
    if (!translations) check_writers();
    unsigned index = 0;
    for (const auto& function : backend.Functions()) {
      const string symbol(function.name);
      const auto address = std::get<artifact::VirtualAddress>(function.start).value;
      code.emplace(symbol, Code{address, string(function.code.begin(), function.code.end())});
      // The sample discovers address_target via prepared_address. On the
      // independent guest image, let unprepared_address discover it first.
      const bool control = std::ranges::any_of(writer_controls, [&](const Example& item) {
        return symbol == item.symbol;
      });
      if (!control && (translations || symbol == "unprepared_address")) {
        auto result = backend.Recover(index);
        if (const auto* failure = std::get_if<artifact::Failure>(&result))
          throw std::runtime_error(symbol + ": " + string(failure->reason));
        auto& source = std::get<artifact::Source>(result);
        CheckInterface(symbol, source, backend.Functions());
        CheckEffect(symbol, source, backend);
        if (symbol.starts_with("scatter") || symbol.starts_with("optional_") ||
            EffectFor(symbol) || ReaderFor(symbol) ||
            DynamicTail(symbol) || CopyIndex(symbol) ||
            symbol == "reload_pair" || symbol.starts_with("result_") ||
            symbol == "independent_pair" || symbol == "saved_pair" || symbol.starts_with("field_") ||
            symbol == volatile_read.symbol || symbol == "address_target") {
          const auto cached = std::get<artifact::Source>(backend.Recover(index));
          CheckInterface(symbol, cached, backend.Functions());
          CheckEffect(symbol, cached, backend);
          Require(source.text == cached.text, "cold and cached signatures disagree");
        }
        if (translations && symbol != volatile_read.symbol)
          translations->push_back({symbol, index, std::move(source.text)});
      }
      ++index;
    }
    if (translations) check_writers();
    return 0;
  });
  if (const auto* failure = std::get_if<artifact::Failure>(&status))
    throw std::runtime_error("ELF rejected: " + string(failure->reason));
  Require(std::get<int>(status) == 0, "ELF visit failed");
  return code;
}

// Instantiate the same caller and callee with an instrumented state. The
// ordinary guest/host comparison below still uses the original runtime.
void EmitReloadProbe(std::ostream& out, const std::vector<quality::Translation>& functions,
                     const std::map<string, Code>& sample) {
  out << R"cpp(
#include <iterator>
namespace reload_probe {
constexpr u64 redirected = 48;
struct RegisterState : ::RegisterState {
  // Ordered access trace, including the attempt that raises a fault.
  struct Access { u64 address; bool store, stack, tag; };
  static constexpr Access trace[]{
      {96, true, true, true}, {104, true, true, false}, {104, false, true, false},
      {80, true, true, true}, {redirected, false, false, true},
      {80, false, true, true}, {96, false, true, true}};
  void observe(u64 address, bool store, bool stack, bool tag) const {
    if (accesses >= std::size(trace)) std::abort();
    const auto& expected = trace[accesses];
    if (address != expected.address || store != expected.store ||
        stack != expected.stack || tag != expected.tag) std::abort();
  }
  template<unsigned bits>
  u64 load_le(u64 address, bool stack, bool tag) {
    static_assert(bits == 64);
    observe(address, false, stack, tag);
    const auto value = read<bits, false>(address, stack, tag);
    // Inject only after the checked slot read succeeds. The stack bytes
    // remain the original pointer, different from the value delivered.
    if (address != 104) return value;
    if (value != 24) std::abort();
    return redirected;
  }
  template<unsigned bits>
  void store_le(u64 address, u64 value, bool stack, bool tag) {
    static_assert(bits == 64);
    observe(address, true, stack, tag);
    write<bits, false>(address, value, stack, tag);
  }
};
)cpp";
  for (const auto& fn : functions) {
    if (fn.symbol == "address_target" || fn.symbol == "reloaded_address") {
      out << fn.text << '\n';
      if (fn.symbol == "reloaded_address")
        out << "auto run = function_" << fn.index << ";\n";
    }
  }
  out << "constexpr u64 link = " << sample.at("reloaded_address").first + 40 << "ull;\n";
  out << R"cpp(
bool check(u64 guard) {
  RegisterState initial;
  initial.sp = 128;
  initial.x0 = 16;
  initial.x1 = guard;
  initial.x8 = 81;
  initial.x9 = 91;
  initial.x10 = 101;
  initial.x30 = 0x12345678abcdef00ull;
  constexpr u64 payload = 0xfeed000000000017ull;
  initial.write<64, false>(24, 7, false, true);
  initial.write<64, false>(redirected, payload, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x0 == expected.x0 && s.x1 == expected.x1 && s.x8 == expected.x8 &&
           s.x9 == expected.x9 && s.x10 == expected.x10;
  };
  auto fault = [&](int site) {
    auto s = initial;
    s.fault = site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == unsigned(site + 1) && matches(s);
    }
  };
  if (!fault(0)) return false;
  expected.sp = 96;
  expected.write<64, false>(96, initial.x30, true, true);
  (guard ? expected.x8 : expected.x9) = 24;
  if (!fault(1)) return false;
  expected.write<64, false>(104, 24, true, false);
  if (!fault(2)) return false;
  expected.x10 = expected.x0 = redirected;
  expected.x30 = link;
  if (!fault(3)) return false;
  expected.sp = 80;
  expected.write<64, false>(80, link, true, true);
  if (!fault(4)) return false;
  expected.x8 = payload;
  expected.x0 = payload + guard;
  if (!fault(5)) return false;
  expected.sp = 96;
  if (!fault(6)) return false;
  expected.sp = initial.sp;
  expected.x30 = initial.x30;
  auto s = initial;
  run(s);
  return s.accesses == std::size(RegisterState::trace) && matches(s);
}
}  // namespace reload_probe
)cpp";
}

// Distinguish reusing a field address from reusing a memory value. The
// callee sees a new word even when its first read revisits the same byte.
void EmitFieldProbe(std::ostream& out, const std::vector<quality::Translation>& functions) {
  out << R"cpp(
namespace field_probe {
struct RegisterState : ::RegisterState {
  bool spill = false;
  bool nested = false;
  bool post = false;
  bool forwarding = false;
  u64 window = 0;
  u64 packet = 0;
  void observe(u64 address, unsigned bits, bool store, bool stack, bool tag) const {
    if (forwarding) {
      const u64 addresses[]{120, 120, 120, window, window + 32, packet, packet + 8};
      const unsigned widths[]{64, 64, 64, 64, 64, 32, 64};
      const auto site = accesses + (spill ? 0 : 3);
      if (site >= std::size(addresses) || address != addresses[site] || bits != widths[site] ||
          store != (site == 0) || stack != (site < 3) || tag == stack) std::abort();
      return;
    }
    if (nested) {
      const u64 addresses[]{8, 16, 32, 40, 16, 48, 32, 40};
      const unsigned widths[]{64, 64, 32, 64, 64, 64, 32, 64};
      if (accesses >= std::size(addresses) || address != addresses[accesses] ||
          bits != widths[accesses] || store || stack || !tag) std::abort();
      return;
    }
    const u64 addresses[]{8, 16, 20, post ? 8ull : 32ull, 120, 120, packet, packet + 8};
    const unsigned widths[]{64, 32, 32, 64, 64, 64, 32, 64};
    const auto site = accesses + (!spill && accesses >= 4 ? 2 : 0);
    if (site >= std::size(addresses) || address != addresses[site] || bits != widths[site] ||
        store != (site == 4) || stack != (address == 120) || tag == stack) std::abort();
  }
  template<unsigned bits>
  u64 load_le(u64 address, bool stack, bool tag) {
    observe(address, bits, false, stack, tag);
    const auto value = read<bits, false>(address, stack, tag);
    if (address == 120) {
      if (value != 8) std::abort();
      if (forwarding) return accesses == 2 ? window - 8 : packet - 24;
      return packet - 8;
    }
    // The callee must issue a fresh read even for a field read by the caller.
    if (!forwarding && bits == 32 && accesses == (spill || nested ? 7u : 5u)) return value + 1;
    return value;
  }
  template<unsigned bits>
  void store_le(u64 address, u64 value, bool stack, bool tag) {
    observe(address, bits, true, stack, tag);
    write<bits, false>(address, value, stack, tag);
  }
};
)cpp";
  for (const auto& fn : functions) {
    const bool caller = fn.symbol.starts_with("field_") || fn.symbol == "forward_nested" ||
                        fn.symbol == "reload_nested";
    if (fn.symbol == "packet_reader" || fn.symbol == "nested_reader" || caller) {
      out << fn.text << '\n';
      if (caller)
        out << "auto " << fn.symbol << " = function_" << fn.index << ";\n";
    }
  }
  out << R"cpp(
bool check(void (*run)(RegisterState&), u64 packet, u64 window = 16) {
  RegisterState initial;
  initial.spill = run == field_reload || run == reload_nested;
  initial.forwarding = run == forward_nested || run == reload_nested;
  initial.window = window;
  initial.nested = run == field_nested;
  initial.post = run == field_post;
  initial.packet = packet;
  initial.x0 = 8;
  initial.x1 = initial.nested ? 56 : 32;
  initial.x11 = 111;
  initial.write<64, false>(8, 101, false, true);
  initial.write<32, false>(16, 0x80000003u, false, true);
  initial.write<32, false>(20, 103, false, true);
  initial.write<64, false>(24, 104, false, true);
  initial.write<64, false>(32, 105, false, true);
  initial.write<64, false>(40, initial.nested ? 0x10000006aull : 106, false, true);
  initial.write<64, false>(48, 207, false, true);
  initial.write<64, false>(56, 308, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == initial.x30 &&
           s.x0 == expected.x0 && s.x1 == expected.x1 && s.x2 == expected.x2 &&
           s.x3 == expected.x3 && s.x4 == expected.x4 && s.x5 == expected.x5 &&
           s.x8 == expected.x8 && s.x9 == expected.x9 &&
           s.x10 == expected.x10 && s.x11 == expected.x11 && s.x12 == expected.x12;
  };
  unsigned site = 0;
  auto fault = [&] {
    auto s = initial;
    s.fault = site++;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == site && matches(s);
    }
  };
  if (initial.forwarding) {
    if (initial.spill) {
      expected.sp = 112;
      if (!fault()) return false;
      expected.write<64, false>(120, 8, true, false);
      if (!fault()) return false;
      expected.x8 = window - 8;
      expected.x1 = window;
      if (!fault()) return false;
      expected.x9 = packet - 24;
      expected.sp = 128;
    }
    expected.x1 = window;
    expected.x0 = packet;
    if (!fault()) return false;
    expected.x2 = expected.read<64, false>(window, false, true);
    if (!fault()) return false;
    expected.x3 = expected.read<64, false>(window + 32, false, true);
    if (!fault()) return false;
    expected.x4 = expected.read<32, false>(packet, false, true);
    if (!fault()) return false;
    expected.x5 = expected.read<64, false>(packet + 8, false, true);
    expected.x0 = expected.x4 + expected.x5;
    auto s = initial;
    run(s);
    return s.accesses == site && matches(s);
  }
  if (!fault()) return false;
  expected.x8 = 101;
  if (!fault()) return false;
  expected.x9 = initial.nested ? (103ull << 32) | 0x80000003u : 0x80000003u;
  if (!fault()) return false;
  expected.x10 = initial.nested ? 105 : 103;
  if (!fault()) return false;
  expected.x12 = initial.nested ? 0x10000006aull : initial.post ? 101 : 105;
  if (initial.spill) {
    expected.sp = 112;
    if (!fault()) return false;
    expected.write<64, false>(120, 8, true, false);
    if (!fault()) return false;
    expected.x11 = packet - 8;
    expected.sp = 128;
  }
  expected.x0 = packet;
  if (initial.nested) {
    expected.x1 = 16;
    if (!fault()) return false;
    expected.x2 = expected.x9;
    if (!fault()) return false;
    expected.x3 = 207;
    if (!fault()) return false;
    expected.x4 = expected.x10 + 1;
    if (!fault()) return false;
    expected.x5 = expected.x12;
    expected.x0 = expected.x4 + expected.x5;
  } else {
    if (!fault()) return false;
    expected.x2 = packet == 16 ? 0x80000004u : 107;
    if (!fault()) return false;
    expected.x3 = packet == 16 ? 104 : 207;
    expected.x0 = expected.x2 + expected.x3;
  }
  auto s = initial;
  run(s);
  return s.accesses == site && matches(s);
}
}  // namespace field_probe
)cpp";
}

// Change the load results independently, never the saved bytes. Even a
// correct static origin cannot justify recomputing the second argument.
void EmitPairProbe(std::ostream& out, const std::vector<quality::Translation>& functions,
                   const std::map<string, Code>& sample) {
  out << R"cpp(
#include "abcd/native/address_array.h"
namespace pair_probe {
struct RegisterState : ::RegisterState {
  bool outer = false, header = false;
  u64 frame() const { return outer ? 80 : 96; }
  u64 first_address() const { return header ? 48 : 24; }
  u64 base = 0, index = 0;
  u64 second() const { return base + 16 * index + 8; }

  void observe(u64 address, unsigned bits, bool store, bool stack, bool tag) const {
    if (outer && (accesses == 0 || accesses == 9)) {
      if (address != 112 || bits != 64 || store != (accesses == 0) || !stack || !tag)
        std::abort();
      return;
    }
    if (header && accesses < 2) {
      if (address != (accesses ? 16u : 8u) || bits != (accesses ? 32u : 64u) ||
          store || stack || !tag) std::abort();
      return;
    }
    const unsigned site = accesses - unsigned(outer) - (header ? 2u : 0u);
    const auto start = frame();
    const u64 addresses[]{start, start + 8, start + 16, first_address(),
                          start + 16, start + 8, second(), start};
    const unsigned widths[]{64, 64, 32, 32, 32, 64, 64, 64};
    if (site >= std::size(addresses) || address != addresses[site] ||
        bits != widths[site] || store != (site < 3) ||
        stack != (address >= start) || tag != (address <= start)) std::abort();
  }
  template<unsigned bits>
  u64 load_le(u64 address, bool stack, bool tag) {
    observe(address, bits, false, stack, tag);
    const auto value = read<bits, false>(address, stack, tag);
    if (address == frame() + 8) return base;
    if (address == frame() + 16) return index;
    return value;
  }
  template<unsigned bits>
  void store_le(u64 address, u64 value, bool stack, bool tag) {
    observe(address, bits, true, stack, tag);
    write<bits, false>(address, value, stack, tag);
  }
};
)cpp";
  for (const auto& fn : functions) {
    if (fn.symbol == "reload_pair" || fn.symbol == "independent_pair" ||
        fn.symbol == "pair_outer" || fn.symbol == "pair_header") {
      out << fn.text << "\nauto " << fn.symbol << " = function_" << fn.index << ";\n"
          << "constexpr u64 " << fn.symbol << "_pc = " << sample.at(fn.symbol).first << "ull;\n";
    } else if (fn.symbol == "word_leaf" || fn.symbol == "upper_leaf" ||
               fn.symbol == "member_leaf" || fn.symbol == "pair_relay" ||
               fn.symbol == "pair_prefix" || fn.symbol == "pair_shifted") {
      out << fn.text << '\n';
    }
  }
  out << R"cpp(
enum class Path { Shared, Independent, Outer, Header };
bool check(u64 base, u64 index, Path path = Path::Shared) {
  const bool outer = path == Path::Outer;
  const bool header = path == Path::Header;
  const bool independent = path != Path::Shared;
  const auto run = header ? pair_header : outer ? pair_outer : independent ? independent_pair : reload_pair;
  const u64 pc = independent ? independent_pair_pc : reload_pair_pc;
  RegisterState initial;
  initial.outer = outer;
  initial.header = header;
  // The stored pointer already includes every hop. Inject a replacement
  // in the same coordinates: the consumer must not add the prefix again.
  initial.base = base + (header ? 24 : 0);
  initial.index = index;
  initial.x0 = 8;
  initial.x1 = 0x100000001ull;
  // With distinct sources, the saved low word equals W1. Replacing it
  // alone must still redirect the second read without changing X2.
  if (independent) initial.x2 = 0x200000001ull;
  initial.x30 = 0x12345678abcdef00ull;
  constexpr u64 first = 0x80000003ull;
  const u64 last = 0xfeed000000000000ull + initial.second();
  constexpr u64 outer_field = 0x1122334455667788ull;
  constexpr u32 inner_field = 0x80000017u;
  if (header) {
    initial.x8 = initial.x9 = ~0ull;
    initial.write<64, false>(8, outer_field, false, true);
    initial.write<32, false>(16, inner_field, false, true);
  }
  initial.write<32, false>(initial.first_address(), first, false, true);
  initial.write<64, false>(initial.second(), last, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x0 == expected.x0 && s.x1 == expected.x1 && s.x2 == expected.x2 &&
           s.x8 == expected.x8 && s.x9 == expected.x9;
  };
  auto fault = [&](int site) {
    auto s = initial;
    s.fault = site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == unsigned(site + 1) && matches(s);
    }
  };
  int site = 0;
  if (outer) {
    if (!fault(site++)) return false;
    expected.write<64, false>(112, initial.x30, true, true);
    expected.sp = 112;
    expected.x30 = pair_outer_pc + 12;
    // The relay consumes X2 as the pointer, then replaces it with W1.
    // Its tail branch must preserve the link written by the outer BL.
    expected.x2 = u32(initial.x1);
  }
  if (header) {
    if (!fault(site++)) return false;
    expected.x9 = outer_field;
    expected.x0 = 16;
    if (!fault(site++)) return false;
    expected.x8 = inner_field;
    // Two further tail hops commit +8 each, without touching LR.
    expected.x0 = 32;
  }
  const auto link = expected.x30;
  const auto caller_sp = expected.sp;
  if (!fault(site++)) return false;
  expected.sp = initial.frame();
  expected.write<64, false>(expected.sp, link, true, true);
  if (!fault(site++)) return false;
  expected.write<64, false>(expected.sp + 8, expected.x0, true, false);
  if (!fault(site++)) return false;
  expected.write<32, false>(expected.sp + 16, independent ? expected.x2 : initial.x1, true, false);
  expected.x0 = initial.first_address();
  expected.x30 = pc + 20;
  if (!fault(site++)) return false;
  expected.x0 = first;
  if (!fault(site++)) return false;
  expected.x1 = index;
  if (!fault(site++)) return false;
  // The independent caller computes the member offset itself. The
  // original caller leaves that displacement to upper_leaf.
  expected.x0 = initial.base + 16 * index + (independent ? 8 : 0);
  expected.x30 = pc + (independent ? 40 : 36);
  if (!fault(site++)) return false;
  expected.x0 = last;
  if (!fault(site++)) return false;
  expected.x30 = link;
  expected.sp = caller_sp;
  if (outer) {
    if (!fault(site++)) return false;
    expected.x30 = initial.x30;
    expected.sp = initial.sp;
  }
  auto s = initial;
  run(s);
  return s.accesses == (outer || header ? 10u : 8u) && matches(s);
}
}  // namespace pair_probe
)cpp";
}

// Only the callee's successful X19 reload can redirect the second call.
void EmitSavedProbe(std::ostream& out, const std::vector<quality::Translation>& functions,
                    const std::map<string, Code>& sample) {
  out << R"cpp(
namespace saved_probe {
struct RegisterState : ::RegisterState {
  u64 restored = 0;
  void observe(u64 address, bool store, bool stack, bool tag) const {
    const u64 trace[]{80, 88, 96, 104, 112, 64, 64, restored + 16, 96, 80, 88};
    if (accesses >= std::size(trace) || address != trace[accesses] ||
        store != (accesses < 6) || stack != (accesses != 7) ||
        tag != (accesses < 2 || (accesses >= 5 && accesses != 8))) std::abort();
  }
  template<unsigned bits>
  u64 load_le(u64 address, bool stack, bool tag) {
    static_assert(bits == 64);
    observe(address, false, stack, tag);
    const auto value = read<bits, false>(address, stack, tag);
    if (address != 64) return value;
    if (value != 8) std::abort();
    return restored == 8 ? value : restored;
  }
  template<unsigned bits>
  void store_le(u64 address, u64 value, bool stack, bool tag) {
    static_assert(bits == 64);
    observe(address, true, stack, tag);
    write<bits, false>(address, value, stack, tag);
  }
  // Route both lanes through the instrumented methods, as the base
  // runtime's nonvirtual pair helpers would otherwise bypass them.
  template<unsigned bits>
  void store_pair_le(u64 address, u64 a, u64 b, bool stack, bool tag) {
    store_le<bits>(address, a, stack, tag);
    store_le<bits>(address + 8, b, stack, tag);
  }
  template<unsigned bits>
  std::array<u64, 2> load_pair_le(u64 address, bool stack, bool tag) {
    return {load_le<bits>(address, stack, tag), load_le<bits>(address + 8, stack, tag)};
  }
};
)cpp";
  for (const auto& fn : functions) {
    if (fn.symbol == "saved_pair" || fn.symbol == "touch_saved" || fn.symbol == "indexed_leaf") {
      out << fn.text << '\n';
      if (fn.symbol == "saved_pair") out << "auto run = function_" << fn.index << ";\n";
    }
  }
  out << "constexpr u64 pc = " << sample.at("saved_pair").first << "ull;\n";
  out << R"cpp(
bool check(u64 restored) {
  RegisterState initial;
  initial.restored = restored;
  initial.x0 = 8;
  initial.x1 = 0x100000002ull;
  initial.x19 = 0x1900000019ull;
  initial.x20 = 0x2000000020ull;
  initial.x30 = 0x3000000030ull;
  initial.write<64, false>(24, 0x1111222233334444ull, false, true);
  initial.write<64, false>(48, 0x5555666677778888ull, false, true);
  const auto result = initial.read<64, false>(restored + 16, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x19 == expected.x19 && s.x20 == expected.x20 &&
           s.x0 == expected.x0 && s.x1 == expected.x1;
  };
  auto fault = [&](int site) {
    auto s = initial;
    s.fault = site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == unsigned(site + 1) && matches(s);
    }
  };
  if (!fault(0)) return false;
  expected.write<64, false>(80, initial.x19, true, true);
  if (!fault(1)) return false;
  expected.write<64, false>(88, initial.x20, true, true);
  expected.sp = 80;
  if (!fault(2)) return false;
  expected.write<64, false>(96, initial.x30, true, false);
  expected.x19 = initial.x0;
  expected.x20 = 2;
  if (!fault(3)) return false;
  expected.write<64, false>(104, expected.x19, true, false);
  if (!fault(4)) return false;
  expected.write<64, false>(112, expected.x20, true, false);
  expected.x30 = pc + 24;
  if (!fault(5)) return false;
  expected.write<64, false>(64, expected.x19, true, true);
  expected.sp = 64;
  expected.x19 = 9;
  expected.x0 = 10;
  if (!fault(6)) return false;
  expected.sp = 80;
  expected.x0 = expected.x19 = restored;
  expected.x1 = expected.x20;
  expected.x30 = pc + 36;
  if (!fault(7)) return false;
  expected.x0 = result;
  if (!fault(8)) return false;
  expected.x30 = initial.x30;
  // Neither LDP destination nor its writeback commits on a failed lane.
  if (!fault(9) || !fault(10)) return false;
  expected.x19 = initial.x19;
  expected.x20 = initial.x20;
  expected.sp = initial.sp;
  auto s = initial;
  run(s);
  return s.accesses == 11 && matches(s);
}
}  // namespace saved_probe
)cpp";
}

// A failure on the second access must distinguish a result already
// published before a store from a result computed only after the store.
void CheckFaults(const std::vector<quality::Translation>& functions,
                 const std::map<string, Code>& sample, const string& checked_fill, const string& compiler,
                 const fs::path& state, const fs::path& include) {
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("faults.cc");
  // Instantiate generated functions inside probe namespaces, but define the view globally.
  out << quality::HostRuntime(state) << "\n#include \"abcd/native/guest_field.h\"\n"
                                       "#include \"abcd/native/guest_subobject.h\"\n";
  EmitReloadProbe(out, functions, sample);
  EmitFieldProbe(out, functions);
  EmitPairProbe(out, functions, sample);
  EmitSavedProbe(out, functions, sample);
  for (const auto& fn : functions) {
    if (fn.symbol == "reloaded_address") continue;
    const bool caller = ReaderFor(fn.symbol) || AddressCaller(fn.symbol) ||
                        fn.symbol == "call_low_word" || fn.symbol == "call_loop" ||
                        fn.symbol == "result_scalar" || fn.symbol == "result_effect";
    if (!caller && !DynamicTail(fn.symbol) && !CopyIndex(fn.symbol) && !fn.symbol.starts_with("flags_") &&
        fn.symbol != "forward_tails" && fn.symbol != "committed_tail" && !fn.symbol.starts_with("result_") &&
        fn.symbol != "packet_reader" &&
        fn.symbol != "packet_writer" && !fn.symbol.starts_with("load_") &&
        fn.symbol != "update_outer" && fn.symbol != "update_relay" && fn.symbol != "reset_relay" &&
        fn.symbol != "signed_update" && fn.symbol != "signed_reset" &&
        !fn.symbol.starts_with("scatter") && !fn.symbol.starts_with("fill_") &&
        fn.symbol != "advance_tail" && fn.symbol != "advance_cursor" &&
        fn.symbol != "swap_mixed_outer" && fn.symbol != "swap_mixed" &&
        fn.symbol != "swap_stack_outer" && fn.symbol != "swap_stack" &&
        fn.symbol != "swap_tail" && fn.symbol != "swap_fields" &&
        fn.symbol != "stack_w" && fn.symbol != "loop_value" &&
        fn.symbol != "word_leaf" && fn.symbol != "indexed_leaf" &&
        fn.symbol != "address_target" && fn.symbol != "update" && fn.symbol != "before_store") continue;
    out << fn.text << "\nauto " << fn.symbol << " = function_" << fn.index << ";\n";
    if (fn.symbol == "dynamic_read_tail")
      out << "u64 (*read_tail_effect)(RegisterState&, u64) = effect_" << fn.index << ";\n";
    if (fn.symbol == "forward_tails")
      out << "u64 (*forward_effect)(RegisterState&, u64, u64) = effect_" << fn.index << ";\n";
    if (caller)
      out << "constexpr u64 " << fn.symbol << "_pc = " << sample.at(fn.symbol).first << "ull;\n";
  }
  out << checked_fill << R"cpp(
// Keep the expected NZCV independent of the translated arithmetic helpers.
bool matches_flags(const RegisterState& s, const RegisterState& expected, unsigned nzcv) {
  const unsigned actual = (s.n << 3) | (s.z << 2) | (s.c << 1) | s.v;
  return actual == nzcv && s.memory == expected.memory && s.sp == expected.sp &&
         s.x0 == expected.x0 && s.x1 == expected.x1 && s.x2 == expected.x2 &&
         s.x8 == expected.x8 && s.x9 == expected.x9 && s.x10 == expected.x10;
}

bool flags_fault(Procedure run, RegisterState s, int site,
                 const RegisterState& expected, unsigned nzcv) {
  s.fault = site;
  try {
    run(s);
    return false;
  } catch (int error) {
    return error == 1 && s.accesses == unsigned(site + 1) && !s.last_stack &&
           s.last_tag_check && matches_flags(s, expected, nzcv);
  }
}

bool check_pre(u32 left, u32 right, u32 sum, unsigned nzcv) {
  RegisterState s;
  s.x0 = 16;
  s.x1 = 0x100000000ull | right;
  s.x8 = 81;
  s.x10 = 101;
  s.n = s.c = true;
  constexpr u64 other = 0x1122334455667788ull;
  s.write<64, false>(32, 0xabc0000000000000ull | left, false, true);
  s.write<64, false>(40, other, false, true);
  s.accesses = 0;
  auto expected = s;
  expected.x9 = 24;
  if (!flags_fault(flags_pre, s, 0, expected, 10)) return false;
  expected.x9 = 32;
  expected.x8 = sum;
  if (!flags_fault(flags_pre, s, 1, expected, nzcv)) return false;
  expected.x10 = other;
  expected.x0 = (nzcv & 1) ? sum : other;
  flags_pre(s);
  return s.accesses == 2 && matches_flags(s, expected, nzcv);
}

bool check_post_loop(unsigned count) {
  RegisterState s;
  s.x0 = 16;
  s.x1 = 0x100000000ull | count;
  s.x2 = 0x100000003ull;
  s.x10 = ~0ull;
  s.n = s.z = s.c = s.v = true;
  constexpr u32 words[]{0xffffffffu, 0x80000000u, 7};
  for (unsigned i = 0; i < count; ++i)
    s.write<32, false>(16 + 4 * i, words[i], false, true);
  s.accesses = 0;
  auto expected = s;
  expected.x9 = s.x0;
  expected.x8 = count;
  for (unsigned i = 0; i < count; ++i) {
    if (!flags_fault(flags_post_loop, s, i, expected, i ? 2 : 0)) return false;
    expected.x10 = words[i];
    expected.x9 += 4;
    expected.x2 = u32(expected.x2 + words[i]);
    --expected.x8;
  }
  expected.x0 = u32(expected.x2);
  flags_post_loop(s);
  return s.accesses == count && matches_flags(s, expected, count ? 6 : 4);
}

bool check_carry(u64 input, u64 addend, u64 sum, unsigned nzcv) {
  RegisterState s;
  s.x0 = 16;
  s.x1 = input;
  s.x2 = addend;
  s.n = s.z = s.c = s.v = true;
  auto expected = s;
  expected.x8 = sum;
  if (!flags_fault(flags_carry, s, 0, expected, nzcv)) return false;
  expected.write<64, false>(16, sum, false, true);
  expected.x0 = (nzcv & 4) ? sum : input;
  flags_carry(s);
  return s.accesses == 1 && matches_flags(s, expected, nzcv);
}

bool check_flag_result(Procedure run, u64 left, u64 right, u64 result, unsigned nzcv) {
  RegisterState s;
  s.x0 = left;
  s.x1 = right;
  s.n = s.z = s.c = s.v = true;
  auto expected = s;
  expected.x0 = result;
  run(s);
  return !s.accesses && matches_flags(s, expected, nzcv);
}

bool check_flags_only(u64 input, unsigned nzcv) {
  RegisterState s;
  s.x0 = 16;
  s.x1 = input;
  s.x2 = 23;
  s.n = s.z = s.c = s.v = true;
  auto expected = s;
  expected.x8 = 41;
  if (!flags_fault(flags_only, s, 0, expected, nzcv)) return false;
  expected.write<64, false>(16, 41, false, true);
  expected.x0 = (nzcv & 2) ? input : s.x2;
  flags_only(s);
  return s.accesses == 1 && matches_flags(s, expected, nzcv);
}

bool check_load(Procedure run, u64 guard, u64 at_store, u64 result) {
  const bool narrow = run == load_signed;
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = narrow ? 0x12345 : 5;
  initial.x2 = guard;
  initial.x8 = 0xabcdef01;
  initial.write<64, false>(16, narrow ? 0x2180 : 17, false, true);
  initial.write<64, false>(24, narrow ? 0xabcdef99 : 99, false, true);
  for (int site : {0, 1}) {
    auto s = initial;
    s.fault = initial.accesses + site;
    try {
      run(s);
      return false;
    } catch (int error) {
      if (error != 1 || s.accesses != initial.accesses + site + 1 ||
          s.last_stack || !s.last_tag_check || s.memory != initial.memory ||
          s.x0 != initial.x0 || s.x8 != (site ? at_store : initial.x8))
        return false;
    }
  }
  auto s = initial;
  run(s);
  auto expected = initial;
  if (narrow) expected.write<16, false>(24, initial.x1, false, true);
  else expected.write<64, false>(24, initial.x1, false, true);
  return s.accesses == initial.accesses + 2 && s.memory == expected.memory &&
         s.x8 == result && s.x0 == result;
}

bool check_scatter() {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = ~u64{1};
  initial.x2 = 7;
  initial.x30 = 0x12345678;
  for (int fault : {0, 1, -1}) {
    auto s = initial;
    auto expected = initial;
    if (fault != 0) expected.write<64, false>(16, 1, false, true);
    if (fault == -1) expected.write<64, false>(32, 7, false, true);
    s.fault = fault;
    try {
      scatter_outer(s);
      if (fault != -1) return false;
    } catch (int error) {
      if (fault == -1 || error != 1) return false;
    }
    if (s.memory != expected.memory || s.accesses != (fault == 0 ? 1u : 2u) ||
        s.x1 != 1 || s.x2 != initial.x2 || s.x0 != initial.x0 ||
        s.sp != initial.sp || s.x30 != initial.x30) return false;
  }
  return true;
}

bool check_fill() {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = 0x123456789ull;
  initial.x2 = 3;
  initial.x30 = 0xabcdefu;
  initial.sp = 128;
  for (int fault = 0; fault < 4; ++fault) {
    auto s = initial;
    auto expected = initial;
    for (int i = 0; i < fault; ++i)
      expected.write<64, false>(initial.x0 + i * 8, initial.x1, false, true);
    s.fault = fault;
    try {
      fill_outer(s);
      return false;
    } catch (int error) {
      if (error != 1 || s.accesses != unsigned(fault + 1) || s.memory != expected.memory ||
          s.x0 != initial.x0 + 8 * fault || s.x8 != u64(4 - fault) ||
          s.x30 != initial.x30 || s.sp != initial.sp) return false;
    }
  }
  // A caller-supplied address may alias its saved link. The second store
  // hits that save. Only the actual reloaded value can authorize return.
  for (bool same : {false, true}) {
    auto s = initial;
    s.x0 = 104;
    s.x2 = 1;
    if (same) s.x1 = initial.x30;
    auto expected = s;
    expected.write<64, false>(104, s.x1, false, true);
    expected.write<64, false>(112, s.x1, false, true);
    if (checked_fill(s) != same || s.x30 != s.x1 || s.x0 != 120 ||
        s.memory != expected.memory || s.sp != initial.sp || s.accesses != 4) return false;
  }
  return true;
}

bool check_cursor(Procedure run) {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = 7;
  initial.x8 = 91;
  initial.x30 = 0x123456789abcull;
  initial.write<64, false>(24, 13, false, true);
  initial.accesses = 0;
  for (int fault : {0, 1, -1}) {
    auto s = initial;
    auto expected = initial;
    if (fault != 0) {
      expected.write<64, false>(16, initial.x1, false, true);
      expected.x0 = 24;
    }
    if (fault == -1) expected.x8 = 13;
    s.fault = fault;
    try {
      run(s);
      if (fault != -1) return false;
    } catch (int error) {
      if (fault == -1 || error != 1) return false;
    }
    if (s.accesses != (fault == 0 ? 1u : 2u) || s.last_stack || !s.last_tag_check ||
        s.memory != expected.memory || s.x0 != expected.x0 || s.x8 != expected.x8 ||
        s.x1 != initial.x1 || s.x30 != initial.x30 || s.sp != initial.sp) return false;
  }
  return true;
}

enum class Preparation { none, spill, store };
bool check_swap(Procedure run, Preparation preparation = Preparation::none) {
  RegisterState initial;
  initial.sp = 128;
  initial.x0 = 16;
  initial.x1 = 7;
  initial.x8 = 91;
  initial.x9 = 92;
  initial.x30 = 0x123456789abcull;
  initial.write<64, false>(16, ~u64{1}, false, true);
  initial.write<64, false>(24, 13, false, true);
  initial.accesses = 0;
  const bool stack = preparation == Preparation::spill;
  const bool store = preparation == Preparation::store;
  const int prefix = stack ? 2 : store ? 1 : 0;
  for (int fault = -1; fault < prefix + 4; ++fault) {
    auto s = initial;
    auto expected = initial;
    if (stack && fault != 0) expected.write<64, false>(112, initial.x1, true, true);
    if (stack && fault == 1) expected.sp = 112;
    if (store && fault != 0) expected.write<64, false>(32, initial.x1, false, true);
    const int site = fault == -1 ? -1 : fault - prefix;
    // The pair read commits together. A fault on the second write
    // leaves the first field changed and the result unpublished.
    if (site >= 2 || fault == -1) {
      expected.x8 = 5;
      expected.x9 = 13;
    }
    if (site == 3 || fault == -1) expected.write<64, false>(16, 13, false, true);
    if (fault == -1) {
      expected.write<64, false>(24, 5, false, true);
      expected.x0 = 18;
    }
    s.fault = fault;
    try {
      run(s);
      if (fault != -1) return false;
    } catch (int error) {
      if (fault == -1 || error != 1) return false;
    }
    if (s.accesses != unsigned(fault == -1 ? prefix + 4 : fault + 1) ||
        s.last_stack != (stack && fault >= 0 && fault < prefix) || !s.last_tag_check ||
        s.memory != expected.memory || s.x0 != expected.x0 || s.x8 != expected.x8 ||
        s.x1 != initial.x1 || s.x9 != expected.x9 || s.x30 != initial.x30 ||
        s.sp != expected.sp) return false;
  }
  return true;
}

bool check_signed_update(Procedure run, u64 updated) {
  RegisterState initial;
  initial.x0 = 16;
  initial.x8 = 0xabcdef0123456789ull;
  initial.x9 = 91;
  initial.write<64, false>(16, 0x123456789abc8001ull, false, true);
  initial.write<64, false>(24, 0x100000005ull, false, true);
  initial.accesses = 0;
  for (int site : {0, 1, 2, -1}) {
    auto s = initial;
    auto expected = initial;
    if (site != 0) expected.x8 = updated;
    if (site == 2 || site == -1) expected.write<16, false>(16, updated, false, true);
    if (site == -1) {
      expected.x9 = 0x100000005ull;
      expected.x0 = expected.x9 + updated;
    }
    s.fault = site;
    try {
      run(s);
      if (site != -1) return false;
    } catch (int error) {
      if (site == -1 || error != 1) return false;
    }
    if (s.accesses != (site == -1 ? 3u : unsigned(site + 1)) || s.last_stack || !s.last_tag_check ||
        s.memory != expected.memory || s.x0 != expected.x0 || s.x8 != expected.x8 ||
        s.x9 != expected.x9 || s.sp != initial.sp || s.x30 != initial.x30) return false;
  }
  return true;
}

// No link or frame update is permitted, including on the callee fault paths.
bool check_memory_tail(Procedure run, bool read, u64 selector) {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = run == forward_tails ? 0 : 0xabcdef0123456789ull;
  initial.x2 = 0x100000002ull;
  initial.x3 = 0x7777777777777777ull;
  initial.x8 = 81;
  initial.x30 = 0x12345678abcdef00ull;
  initial.write<32, false>(52, 0xfffffffeu | selector, false, true);
  initial.write<64, false>(16, 0xaaaaaaaa80000001ull, false, true);
  initial.write<64, false>(24, 0x1111111100000003ull, false, true);
  initial.write<64, false>(32, 0xbbbbbbbbffffffffull, false, true);
  initial.write<64, false>(40, 0xfffffffffffffff0ull, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s, unsigned count) {
    return s.accesses == count && !s.last_stack && s.last_tag_check &&
           s.sp == initial.sp && s.x30 == initial.x30 && s.memory == expected.memory &&
           s.x0 == expected.x0 && s.x1 == initial.x1 && s.x2 == expected.x2 &&
           s.x3 == expected.x3 && s.x8 == expected.x8;
  };
  auto fault = [&](int site) {
    auto s = initial;
    s.fault = site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && matches(s, unsigned(site + 1));
    }
  };
  if (!fault(0)) return false;  // Selector load has not published W8.
  const u64 address = initial.x0 + 16 * selector;
  expected.x8 = selector;
  expected.x0 = read ? address : initial.x1;
  if (!read) expected.x2 = address;
  if (!fault(1)) return false;  // Callee sees the prepared physical arguments.
  if (read) {
    expected.x2 = selector ? 0xffffffffull : 0x80000001ull;
    if (!fault(2)) return false;  // W2 is visible, X3 and the result are not.
    expected.x3 = selector ? 0xfffffffffffffff0ull : 0x1111111100000003ull;
    expected.x0 = expected.x3 + expected.x2;
  } else {
    expected.write<64, false>(address, initial.x1, false, true);
  }
  auto s = initial;
  run(s);
  if (!matches(s, read ? 3 : 2)) return false;
  // Calling just the helper leaves the prepared address visible in X0.
  // Only the adapter commits the successful result, even through two tails.
  if (!read) return true;
  auto direct = initial;
  const auto result = run == forward_tails ? forward_effect(direct, initial.x0, initial.x1)
                                           : read_tail_effect(direct, initial.x0);
  if (result != expected.x0) return false;
  expected.x0 = address;
  return matches(direct, 3);
}

bool check_word_tail(Procedure run) {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = 1ull << 32;  // Only the full X1 selects the word reader.
  initial.write<64, false>(24, 0xdeadbeef80000001ull, false, true);
  initial.accesses = 0;
  for (int fault : {0, -1}) {
    auto s = initial;
    s.fault = fault;
    try {
      run(s);
      if (fault == 0 || s.x0 != 0x80000001ull) return false;
    } catch (int error) {
      if (fault != 0 || error != 1 || s.x0 != 24) return false;
    }
    if (s.accesses != 1 || s.last_stack || !s.last_tag_check || s.memory != initial.memory ||
        s.sp != initial.sp || s.x30 != initial.x30 || s.x1 != initial.x1) return false;
  }
  if (run != forward_tails) return true;
  auto direct = initial;
  return forward_effect(direct, initial.x0, initial.x1) == 0x80000001ull &&
         direct.x0 == 24 && direct.accesses == 1 && direct.x30 == initial.x30;
}

bool check_reader(Procedure run, u64 link, u64 base, u64 index, u64 result, u64 after_restore = 0,
                  u64 initial_index = 5) {
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = initial_index;
  initial.x2 = 0x100000002ull;
  initial.x30 = 0x12345678abcdef00ull;
  initial.sp = 128;
  initial.write<64, false>(16, 0xaaaaaaaa80000001ull, false, true);
  initial.write<64, false>(24, 0xbbbbbbbbffffffffull, false, true);
  initial.write<64, false>(40, 0x100000002ull, false, true);
  initial.write<64, false>(56, 0x8000000000000000ull, false, true);
  initial.write<64, false>(72, 0xfffffff000000007ull, false, true);
  auto saved = initial.memory;
  for (unsigned i = 0; i < 8; ++i) saved[112 + i] = initial.x30 >> (8 * i);

  // A failing restore observes exactly the result before the LDR post-index.
  for (int site : {0, 1, 2}) {
    auto s = initial;
    s.fault = initial.accesses + site;
    try {
      run(s);
      return false;
    } catch (int error) {
      if (error != 1 || s.accesses != initial.accesses + site + 1 ||
          s.last_stack != (site != 1) || !s.last_tag_check ||
          s.memory != (site ? saved : initial.memory) || s.sp != (site ? 112 : initial.sp) ||
          s.x30 != (site ? link : initial.x30) || s.x1 != (site ? index : initial.x1) ||
          s.x2 != initial.x2 || s.x0 != (site == 2 ? result : site ? base : initial.x0))
        return false;
    }
  }
  auto s = initial;
  run(s);
  return s.accesses == initial.accesses + 3 && s.memory == saved && s.sp == initial.sp &&
         s.x30 == initial.x30 && s.x0 == result + after_restore &&
         s.x1 == index && s.x2 == initial.x2;
}

bool check_field_result(Procedure run) {
  const bool word = run == result_field_word;
  RegisterState initial;
  initial.x0 = 16;
  initial.x1 = 7;
  initial.x8 = 81;
  initial.x9 = 91;
  initial.x10 = 101;
  initial.write<64, false>(16, 0xfffffffffffffffeull, false, true);
  initial.write<64, false>(24, 0x1122334455667788ull, false, true);
  initial.write<64, false>(32, 0x8877665544332211ull, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.x0 == expected.x0 && s.x1 == initial.x1 &&
           s.x8 == expected.x8 && s.x9 == expected.x9 && s.x10 == expected.x10 &&
           s.sp == initial.sp && s.x30 == initial.x30 && !s.last_stack && s.last_tag_check;
  };
  auto fault = [&] {
    auto s = initial;
    s.fault = expected.accesses;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == expected.accesses + 1 && matches(s);
    }
  };
  expected.x8 = initial.x0;
  if (!fault()) return false;
  if (word) {
    expected.x0 = expected.read<32, false>(16, false, true);
  } else {
    expected.x10 = expected.read<64, false>(16, false, true);
    expected.x0 = expected.x10 + initial.x1;
  }
  // The store sees the published result, but leaves its destination intact on fault.
  if (!fault()) return false;
  if (word) expected.write<32, false>(24, initial.x1, false, true);
  else expected.write<64, false>(24, initial.x1, false, true);
  if (!fault()) return false;
  expected.x9 = expected.read<64, false>(32, false, true);
  auto s = initial;
  run(s);
  return s.accesses == 3 && matches(s);
}

bool check_result_restore(Procedure run, u64 selector) {
  const bool pair = run == result_pair;
  const bool join = run == result_join || run == result_mixed_join || run == result_after_join;
  RegisterState initial;
  initial.x0 = pair ? 16 : 0x1111222233334444ull;
  initial.x1 = run == result_mixed_join ? 0x12345678fffffffeull : 0xfffffffffffffffeull;
  initial.x2 = selector;
  initial.x19 = 0x123456789abcdef0ull;
  initial.x30 = 0x76543210abcdef00ull;
  initial.write<32, false>(20, 0x80000001u, false, true);
  initial.accesses = 0;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x19 == expected.x19 && s.x0 == expected.x0 && s.x1 == initial.x1 &&
           s.x2 == selector && s.x8 == expected.x8;
  };
  auto fault = [&](bool stack, bool tag) {
    auto s = initial;
    s.fault = expected.accesses;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == expected.accesses + 1 && s.last_stack == stack &&
             s.last_tag_check == tag && matches(s);
    }
  };
  const u64 frame = initial.sp - 16;
  if (pair) {
    if (!fault(true, true)) return false;
    expected.write<64, false>(frame, initial.x19, true, true);
    if (!fault(true, true)) return false;
    expected.write<64, false>(frame + 8, initial.x30, true, true);
    expected.sp = frame;
    expected.x19 = initial.x1;
    if (!fault(false, true)) return false;
    expected.x0 = expected.read<32, false>(initial.x0 + 4, false, true);
    if (expected.x0 != 0x80000001ull) return false;
    // Either lane can fault. The W0 result is already zero-extended,
    // while neither X19 nor SP may be restored until both lanes succeed.
    if (!fault(true, true)) return false;
    expected.read<64, false>(frame, true, true);
    if (!fault(true, true)) return false;
    expected.x19 = initial.x19;
  } else {
    if (!join) expected.sp = frame;
    if (!fault(true, join)) return false;
    expected.write<64, false>(join ? frame : frame + 8, initial.x30, true, join);
    expected.sp = frame;
    expected.x0 = initial.x1 + (join ? (selector ? 3 : 1) : selector);
    if (run == result_after_join) expected.x8 = initial.x1 + (selector ? 2 : 0);
    if (run == result_mixed_join && selector) expected.x0 = u32(expected.x0);
    if (!fault(true, join)) return false;
  }
  expected.sp = initial.sp;
  auto s = initial;
  run(s);
  return s.accesses == expected.accesses + 1 && matches(s);
}

bool check_address_call(Procedure run, u64 link, u64 argument) {
  RegisterState initial;
  initial.sp = 128;
  initial.x0 = 16;
  initial.x1 = 5;
  initial.x8 = 0xabcdef01;
  initial.x30 = 0x12345678abcdef00ull;
  const u64 word = 0xfffffffffffffffaull;
  initial.write<64, false>(24, word, false, true);
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x0 == expected.x0 && s.x1 == expected.x1 && s.x8 == expected.x8;
  };
  auto fault = [&](int site, bool stack) {
    auto s = initial;
    s.fault = initial.accesses + site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == initial.accesses + site + 1 &&
             s.last_stack == stack && s.last_tag_check && matches(s);
    }
  };

  // Compare each fault against exactly the writes preceding that access.
  if (!fault(0, true)) return false;
  expected.sp -= 16;
  expected.write<64, false>(expected.sp, expected.x30, true, true);
  expected.x0 += 8;
  expected.x1 = argument;
  expected.x30 = link;
  if (!fault(1, true)) return false;
  expected.sp -= 16;
  expected.write<64, false>(expected.sp, link, true, true);
  if (!fault(2, false)) return false;
  expected.x8 = word;
  expected.x0 = word + argument;
  if (!fault(3, true)) return false;
  expected.sp += 16;
  if (!fault(4, true)) return false;
  expected.sp += 16;
  expected.x30 = initial.x30;
  auto s = initial;
  run(s);
  return s.accesses == initial.accesses + 5 && matches(s);
}

bool check_stack_call(Procedure run, u64 link) {
  const bool loop = run == call_loop;
  const bool scalar = run == result_scalar;
  RegisterState initial;
  initial.sp = 128;
  initial.x0 = 0x100000003ull;
  initial.x1 = 0xaaaaaaaafffffffaull;  // Two loop iterations, or a zero-extended word.
  initial.x2 = 9;
  initial.x8 = 0xabcdef01;
  initial.x30 = 0x12345678abcdef00ull;
  auto expected = initial;
  auto matches = [&](const RegisterState& s) {
    return s.memory == expected.memory && s.sp == expected.sp && s.x30 == expected.x30 &&
           s.x0 == expected.x0 && s.x1 == initial.x1 && s.x2 == expected.x2 && s.x8 == expected.x8;
  };
  auto fault = [&](int site) {
    auto s = initial;
    s.fault = site;
    try {
      run(s);
      return false;
    } catch (int error) {
      return error == 1 && s.accesses == unsigned(site + 1) && s.last_stack && matches(s);
    }
  };
  if (!fault(0)) return false;
  expected.sp -= 16;
  expected.write<64, false>(expected.sp, initial.x30, true, true);
  expected.x30 = link;
  if (scalar) {
    expected.x0 = u32(initial.x0 + 1);
  } else if (loop) {
    expected.x0 += initial.x2 * 2 + 5;
    expected.x2 += 10;
    expected.x8 = 0;
  } else {
    expected.sp -= 16;
    if (!fault(1)) return false;
    expected.write<32, false>(expected.sp + 8, u32(initial.x1), true, false);
    if (!fault(2)) return false;
    expected.x8 = u32(initial.x1);
    expected.x0 += expected.x8;
    expected.sp += 16;
  }
  // The callee has returned, but the caller has not restored X30 or added seven.
  if (!fault(loop || scalar ? 1 : 3)) return false;
  expected.sp += 16;
  expected.x30 = initial.x30;
  if (run == call_low_word) expected.x0 += 7;
  auto s = initial;
  run(s);
  return s.accesses == (loop || scalar ? 2u : 4u) && matches(s);
}

int main() {
  for (u64 selector : {0ull, 0x100000003ull}) {
    if (!check_result_restore(result_single, selector) ||
        !check_result_restore(result_after_join, selector) ||
        !check_result_restore(result_join, selector) ||
        !check_result_restore(result_mixed_join, selector)) return 44;
  }
  // Independent NZCV vectors. The W operands deliberately disagree in their high halves.
  if (!check_flag_result(result_adds, ~0ull, 1, 0, 6) ||
      !check_flag_result(result_adds, 0x7fffffffffffffffull, 1, 0x8000000000000000ull, 9) ||
      !check_flag_result(result_adds, 3, 4, 7, 0)) return 49;
  if (!check_flag_result(result_subs, 0x100000000ull, 0x200000001ull, 0xffffffffull, 8) ||
      !check_flag_result(result_subs, 0x180000000ull, 1, 0x7fffffffull, 3) ||
      !check_flag_result(result_subs, 0x100000007ull, 7, 0, 6)) return 50;
  if (!check_result_restore(result_pair, 0)) return 45;
  if (!check_field_result(result_field_word) || !check_field_result(result_field_sum)) return 46;
  for (auto run : {private_index, visible_index, narrow_index}) {
    RegisterState s;
    s.x0 = 16;
    s.x1 = 0x100000002ull;
    s.x2 = 41;
    s.fault = 0;
    try {
      run(s);
      return 39;
    } catch (int error) {
      const u64 expected = run == visible_index ? 2 : run == private_index ? 42 : s.x1 + 1;
      if (error != 1 || s.accesses != 1 || s.x0 != 48 || s.x8 != expected ||
          s.x1 != 0x100000002ull || s.x2 != 41 || s.x30 != 30) return 40;
    }
  }
  for (auto run : {before_store, update}) {
    for (int fault : {0, 1}) {
      RegisterState s;
      s.x0 = 16;
      s.x1 = 5;
      s.memory[16] = 7;
      s.fault = fault;
      const auto original = s.memory;
      try {
        run(s);
        return 1;
      } catch (int error) {
        if (error != 1 || s.accesses != unsigned(fault + 1) || s.memory != original) return 2;
        if (s.x0 != ((fault == 1 && run == before_store) ? 12u : 16u)) return 3;
      }
    }
  }
  if (!check_reader(call_word, call_word_pc + 8, 16, 5, 0x80000001ull)) return 4;
  if (!check_reader(call_index, call_index_pc + 8, 16, 5, 0x8000000000000001ull)) return 5;
  if (!check_reader(offset_word, offset_word_pc + 12, 24, 5, 0x100000006ull)) return 6;
  if (!check_reader(fixed_index, fixed_index_pc + 12, 16, 7, 0xfffffff000000007ull)) return 7;
  if (!check_reader(prepared_index, prepared_index_pc + 12, 16, 3, 0xffffffffull)) return 8;
  if (!check_address_call(prepared_address, prepared_address_pc + 16, 12)) return 9;
  if (!check_address_call(unprepared_address, unprepared_address_pc + 12, 5)) return 10;
  if (!check_stack_call(call_low_word, call_low_word_pc + 8)) return 11;
  if (!check_stack_call(call_loop, call_loop_pc + 8)) return 12;
  if (!check_stack_call(result_scalar, result_scalar_pc + 8)) return 47;
  if (!check_stack_call(result_effect, result_effect_pc + 8)) return 48;
  if (!check_reader(restore_word, restore_word_pc + 8, 16, 5, 0x80000001ull, 7)) return 13;
  if (!check_load(load_replace, 0, 22, 22)) return 14;
  if (!check_load(load_visible, 0, 17, 22)) return 15;
  if (!check_load(load_diamond, 0, 12, 12) || !check_load(load_diamond, 1, 22, 22)) return 16;
  if (!check_load(load_bypass, 0, 17, 17) || !check_load(load_bypass, 1, 22, 22)) return 17;
  if (!check_load(load_discard, 0, 41, 41)) return 18;
  if (!check_load(load_loop, 0, 27, 27)) return 19;
  if (!check_load(load_signed, 0, 0ull - 128, 0x12345 - 128)) return 34;
  if (!check_swap(swap_fields) || !check_swap(swap_tail)) return 83;
  if (!check_cursor(advance_cursor) || !check_cursor(advance_tail)) return 86;
  if (!check_fill()) return 87;
  if (!check_scatter()) return 88;
  if (!check_swap(swap_stack, Preparation::spill) ||
      !check_swap(swap_stack_outer, Preparation::spill)) return 84;
  if (!check_swap(swap_mixed, Preparation::store) ||
      !check_swap(swap_mixed_outer, Preparation::store)) return 85;
  for (auto run : {update_outer, update_relay})
    if (!check_signed_update(run, 0xffff8004ull)) return 37;
  if (!check_signed_update(reset_relay, 0)) return 38;
  if (!check_signed_update(signed_update, 0xffff8004ull) ||
      !check_signed_update(signed_reset, 0)) return 36;
  if (!check_reader(discard_word, discard_word_pc + 8, 16, 5, 41)) return 20;
  if (!reload_probe::check(0) || !reload_probe::check(0x100000000ull)) return 21;
  for (u64 base : {8ull, 32ull})
    for (u64 index : {0ull, 1ull}) {
      if (!pair_probe::check(base, index)) return 24;
      if (!pair_probe::check(base, index, pair_probe::Path::Independent)) return 30;
      if (!pair_probe::check(base, index, pair_probe::Path::Outer)) return 31;
      if (!pair_probe::check(base, index, pair_probe::Path::Header)) return 32;
    }
  if (!field_probe::check(field_probe::field_direct, 16) ||
      !field_probe::check(field_probe::field_post, 16) ||
      !field_probe::check(field_probe::field_nested, 32) ||
      !field_probe::check(field_probe::field_other, 40) ||
      !field_probe::check(field_probe::field_reload, 16) ||
      !field_probe::check(field_probe::field_reload, 40)) return 33;
  // The stored base is always 8. Return (8,8), (16,24), and (8,16)
  // from the same two stack reads without mutating the saved bytes.
  if (!field_probe::check(field_probe::forward_nested, 32) ||
      !field_probe::check(field_probe::reload_nested, 32, 16) ||
      !field_probe::check(field_probe::reload_nested, 48, 24) ||
      !field_probe::check(field_probe::reload_nested, 40, 16)) return 35;
  if (!saved_probe::check(8) || !saved_probe::check(32)) return 25;
  if (!check_pre(0x7fffffffu, 1, 0x80000000u, 9) ||
      !check_pre(0xffffffffu, 1, 0, 6) ||
      !check_pre(0x80000000u, 0x80000000u, 0, 7)) return 26;
  for (unsigned count = 0; count <= 3; ++count)
    if (!check_post_loop(count)) return 27;
  if (!check_flags_only(~0ull, 6) || !check_flags_only(0x7fffffffffffffffull, 9) ||
      !check_flags_only(0, 0)) return 28;
  if (!check_carry(~0ull, ~0ull, 0, 6) || !check_carry(1, ~0ull, 1, 2) ||
      !check_carry(0, 0, 1, 0)) return 29;
  for (u64 selector : {0ull, 1ull}) {
    if (!check_memory_tail(dynamic_read_tail, true, selector)) return 22;
    if (!check_memory_tail(forward_tails, true, selector)) return 41;
    if (!check_memory_tail(dynamic_write_tail, false, selector)) return 23;
  }
  if (!check_word_tail(forward_tails) || !check_word_tail(committed_tail)) return 42;
  // X1 == 0 selects address_target. Its own X0 write precedes the
  // faultable link restore, and the incoming link survives the tail.
  if (!check_reader(committed_tail, 0x12345678abcdef00ull, 16, 0, 0xaaaaaaaa80000001ull, 0, 0))
    return 43;
}
)cpp";
  out.close();
  cli_fixture::RunChecked({"ccache", compiler, "-std=c++20", "-I", include.string(),
                           "-c", "faults.cc", "-o", "faults.o"});
  cli_fixture::RunChecked({compiler, "faults.o", "-o", "faults"});
  cli_fixture::RunChecked({"./faults"});
}

std::vector<quality::Trial> Inputs() {
  // Equal low words with different high halves distinguish W and X reads.
  constexpr std::uint64_t values[]{0, 0xffffffffu, 0x80000000ffffffffull,
                                   0x100000000ull, 0xffffffffffffffffull};
  std::vector<quality::Trial> trials;
  unsigned row = 0;
  for (auto value : values) {
    for (auto guard : {0ull, 0x100000000ull}) {
      for (const auto& item : examples) {
        // Only X0 can be relocated by the guest driver. Exercise other
        // pointer slots through callers or the two-base host probe.
        if (std::string_view(item.symbol) == "packet_writer" ||
            std::string_view(item.symbol) == "packet_choice" ||
            std::string_view(item.symbol) == "nested_reader" ||
            std::string_view(item.symbol) == "pair_relay" ||
            std::string_view(item.symbol) == "field_other") continue;
        quality::Trial trial;
        trial.symbol = item.symbol;
        trial.pointer = item.pointer;
        trial.pointer_result = trial.symbol.starts_with("scatter") ||
                               trial.symbol.starts_with("optional_") || trial.symbol == "private_spill" ||
                               trial.symbol == "select_outer" || trial.symbol == "select_stores" ||
                               trial.symbol == "advance_cursor" || trial.symbol == "advance_tail";
        trial.arguments = {item.pointer ? 0ull : 0x12345678fffffff0ull, value, guard};
        if (trial.symbol.starts_with("fill_")) {
          trial.pointer_result = true;
          trial.arguments[2] = guard | (row % 4);
        }
        // Each indexed load must fit wholly inside the 64-byte buffer.
        if (trial.symbol == "reload_pair" || CopyIndex(trial.symbol))
          trial.arguments[1] = guard | ((row / 2) % 4);  // Four 16-byte elements, upper word ignored.
        if (trial.symbol == "pair_outer" || trial.symbol == "pair_computed") {
          trial.arguments[1] = guard | (row % 4);
          trial.arguments[2] = value;
        }
        if (trial.symbol == "pair_shifted" || trial.symbol == "pair_prefix" ||
            trial.symbol == "pair_header") {
          // Each trial must leave room for the final eight-byte field.
          const unsigned count = trial.symbol == "pair_header" ? 2 : 3;
          trial.arguments[1] = row % count;
          trial.arguments[2] = (row + 1) % count;
        }
        if (trial.symbol == "independent_pair") {
          const auto left = (row / 2) % 4;
          trial.arguments[1] = 0x100000000ull | left;
          trial.arguments[2] = guard ? left : (left + 1) % 4;
        }
        if (trial.symbol == "call_index" || trial.symbol == "indexed_leaf")
          trial.arguments[1] = row % 8;
        if (trial.symbol == "fixed_index" || trial.symbol == "prepared_index")
          trial.arguments[1] = 0;  // The caller must replace this before the load.
        if (trial.symbol == "prepared_index")
          trial.arguments[2] = guard | (row % 7);  // W2 + 1 selects slots 1 through 7.
        const bool reader = CopyIndex(trial.symbol) || trial.symbol == "saved_pair" ||
                            trial.symbol == "reload_pair" ||
                            trial.symbol == "upper_leaf" || trial.symbol == "independent_pair" ||
                            trial.symbol == "member_leaf" || trial.symbol.starts_with("pair_") ||
                            ReaderFor(trial.symbol) || trial.symbol == "word_leaf" ||
                            trial.symbol == "indexed_leaf" || AddressCaller(trial.symbol) ||
                            trial.symbol == "address_target";
        for (std::size_t i = 0; i < trial.memory.size(); ++i)
          trial.memory[i] = static_cast<std::uint8_t>(37 * i + 11 + (reader ? 29 * row : 0));
        if (trial.symbol == "flags_pre") {
          // Force both CSEL arms with identical low operands apart from W1.
          for (unsigned i = 16; i < 19; ++i) trial.memory[i] = 0xff;
          trial.memory[19] = 0x7f;
          trial.arguments[1] = guard | (row / 2);
        }
        if (trial.symbol == "flags_post_loop") trial.arguments[1] = guard | (row % 4);
        if (trial.symbol == "flags_carry" && guard) trial.arguments[2] = ~0ull;
        if (DynamicTail(trial.symbol)) trial.memory[36] = guard ? 0xff : 0xfe;
        trials.push_back(trial);
      }
      ++row;
    }
  }
  return trials;
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc == 4, "usage: stateful_interface_test host_cxx include_dir memory_state.inc");
  if constexpr (std::endian::native != std::endian::little) return 77;
  for (const auto* tool : {"ccache", "clang", "aarch64-linux-gnu-ld", "qemu-aarch64"}) {
    if (!cli_fixture::Available(tool)) {
      std::cerr << "missing " << tool << '\n';
      return 77;
    }
  }
  const fs::path host(argv[1]);
  const auto compiler = host.has_parent_path() ? fs::absolute(host).string() : host.string();
  const auto include_dir = fs::absolute(argv[2]);
  const auto state = fs::absolute(argv[3]);
  cli_fixture::Workspace workspace;
  Assemble();
  const auto trials = Inputs();
  const auto expected = quality::Guest(trials, "stateful.o");
  std::vector<quality::Translation> translations;
  string checked_fill;
  const auto sample = Inspect(cli_fixture::Read("sample"), &translations, &checked_fill);
  const auto guest = Inspect(cli_fixture::Read("guest"), nullptr);
  Require(sample.contains(volatile_read.symbol), "missing volatile reader negative");
  Require(translations.size() == std::size(examples), "incomplete translation batch");
  for (const auto& item : examples) {
    Require(sample.contains(item.symbol) && guest.contains(item.symbol) &&
                sample.at(item.symbol) == guest.at(item.symbol),
            string(item.symbol) + ": guest address or code mismatch");
  }

  CheckFaults(translations, sample, checked_fill, compiler, state, include_dir);
  const auto runs = quality::Host(trials, translations, compiler, include_dir, state);
  Require(runs.size() == translations.size(), "incomplete host batch");
  for (std::size_t i = 0; i < runs.size(); ++i) {
    const auto& symbol = translations[i].symbol;
    const auto& run = runs[i];
    Require(run.compiled && run.ran, symbol + ": " + run.error);
    std::size_t offset = 0;
    for (std::size_t j = 0; j < trials.size(); ++j) {
      if (trials[j].symbol != symbol) continue;
      const auto actual = std::string_view(run.records).substr(offset, quality::record_size);
      const auto reference =
          std::string_view(expected).substr(j * quality::record_size, quality::record_size);
      const auto context = symbol + " trial " + std::to_string(j);
      Require(actual.size() == quality::record_size, context + ": missing record");
      Require(actual.substr(0, 8) == reference.substr(0, 8), context + ": X0 mismatch");
      Require(actual.substr(8) == reference.substr(8), context + ": external memory mismatch");
      offset += quality::record_size;
    }
    Require(offset == run.records.size(), symbol + ": extra records");
  }
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
