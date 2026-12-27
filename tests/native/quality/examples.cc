// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <utility>

namespace quality {
namespace {
string Preamble(bool cpp) {
  string source = cpp ? R"(using u32 = unsigned int;
using i32 = int;
using u64 = unsigned long long;
using i64 = long long;

template<unsigned Shift>
static inline __attribute__((always_inline)) constexpr u64 rotate_left(u64 word) {
  static_assert(Shift > 0 && Shift < 64);
  return (word << Shift) | (word >> (64 - Shift));
}
)" : R"(typedef unsigned int u32;
typedef int i32;
typedef unsigned long long u64;
typedef long long i64;

static inline __attribute__((always_inline)) u64 rotate_left_11(u64 word) {
  return (word << 11) | (word >> 53);
}
)";

  source += R"(
struct Packet {
  u32 code;
  u32 flags;
  u64 total;
};

struct Window {
  u64 sequence;
  struct Packet current;
};

struct Envelope {
  u64 epoch;
  struct Window window;
};

struct PacketPair {
  u64 epoch;
  struct Packet entries[2];
};

struct PacketBatch {
  u64 sequence;
  struct PacketPair pair;
};

struct Counters {
  u32 stamp;
  signed char delta;
  unsigned char flags;
  short adjustment;
  u64 total;
  unsigned short count;
};

struct Snapshot {
  u64 sequence;
  struct Counters counters;
};

struct PacketLink {
  u64 tag;
  volatile struct Packet* packet;
};

struct PacketSources {
  const volatile struct Packet* first;
  u64 tag;
  const volatile struct Packet* second;
};

)";
  // Check the target compiler against the hand-computed ARM64 layout below.
  const string check = cpp ? "static_assert(" : "_Static_assert(";
  source += check + R"(sizeof(u32) == 4 && sizeof(i32) == 4 && sizeof(u64) == 8 && sizeof(i64) == 8, "integer widths");
)";
  source += check + R"(sizeof(struct Packet) == 16 && __builtin_offsetof(struct Packet, code) == 0 &&
    __builtin_offsetof(struct Packet, flags) == 4 && __builtin_offsetof(struct Packet, total) == 8, "packet layout");
)";
  source += check + R"(sizeof(struct Window) == 24 && __builtin_offsetof(struct Window, sequence) == 0 &&
    __builtin_offsetof(struct Window, current) == 8, "window layout");
)";
  source += check + R"(sizeof(struct Envelope) == 32 && __builtin_offsetof(struct Envelope, window) == 8,
    "envelope layout");
)";
  source += check + R"(sizeof(struct PacketPair) == 40 && __builtin_offsetof(struct PacketPair, entries) == 8 &&
    sizeof(struct PacketBatch) == 48 && __builtin_offsetof(struct PacketBatch, pair) == 8, "array prefixes");
)";
  source += check + R"(sizeof(short) == 2 && sizeof(struct Counters) == 24 &&
    __builtin_offsetof(struct Counters, stamp) == 0 && __builtin_offsetof(struct Counters, delta) == 4 &&
    __builtin_offsetof(struct Counters, flags) == 5 && __builtin_offsetof(struct Counters, adjustment) == 6 &&
    __builtin_offsetof(struct Counters, total) == 8 && __builtin_offsetof(struct Counters, count) == 16,
    "counter layout");
)";
  source += check + R"(sizeof(struct Snapshot) == 32 && __builtin_offsetof(struct Snapshot, counters) == 8,
    "snapshot layout");
)";
  source += check + R"(sizeof(void*) == 8 && sizeof(struct PacketLink) == 16 &&
    __builtin_offsetof(struct PacketLink, packet) == 8 && sizeof(struct PacketSources) == 24 &&
    __builtin_offsetof(struct PacketSources, first) == 0 && __builtin_offsetof(struct PacketSources, second) == 16,
    "pointer slots");
)";
  return source;
}
}  // namespace

Catalog Examples(bool cpp) {
  using enum Type;
  Catalog catalog{Preamble(cpp), {}};
  // Count explicit local declarations, including the loop counter, but not
  // parameters. Accesses describe the caller's buffer, excluding stack spills.
  auto add = [&](string symbol, string category, string signature, string body, std::vector<Type> inputs,
                 Type result, unsigned locals, std::vector<Access> accesses = {}, bool nested = false) {
    string source = cpp ? "extern \"C\" " : "";
    source += "__attribute__((visibility(\"default\"), noinline)) ";
    source += signature + " {\n" + body + "}";
    catalog.examples.push_back({std::move(symbol), std::move(category), std::move(source), std::move(inputs),
                                result, locals, std::move(accesses), nested});
  };

  add("q00", "scalar", "u64 q00(u64 word, u64 salt)", R"(  const u64 low = word + salt;
  const u64 high = word >> 17;
  return low ^ high;
)", {kU64, kU64}, kU64, 2);

  // Widen before subtraction. Even the largest signed 32-bit difference
  // multiplied by three fits in the signed 64-bit result.
  add("q01", "scalar", "i64 q01(i32 left, i32 right)", R"(  const i64 wide = left;
  return (wide - right) * 3;
)", {kI32, kI32}, kI64, 1);
  catalog.examples.back().integer_uses = {{0, 32, true}, {1, 32, true}};

  // Keep a value live across a real call and use the result after it returns.
  add("q02", "call", "u64 q02(u64 word, u64 salt, u64 bias)", R"(  const u64 adjusted = word ^ bias;
  const u64 mixed = q00(adjusted, salt);
  return mixed + bias;
)", {kU64, kU64, kU64}, kU64, 2);

  add("q03", "branch", "u64 q03(u64 word, u32 route, u64 mask)", R"(  const u64 selected = word & mask;
  if (route == 0) return selected;
  if (route == 1) return (selected << 3) ^ (word >> 5);
  return (word - selected) + route;
)", {kU64, kU32, kU64}, kU64, 1);

  add("q04", "loop", "u64 q04(u64 seed, u32 rounds, u64 step)", R"(  u64 state = seed;
  for (u32 i = 0; i < (rounds & 31u); ++i) {
    state = (state ^ (state >> 7)) + step + i;
  }
  return state;
)", {kU64, kU32, kU64}, kU64, 2);

  add("q05", "pointer", "u64 q05(const u64* value)", R"(  return *value;
)", {kPointer}, kU64, 0, {{0, 64, 0}});

  add("q06", "fields", "u64 q06(const struct Packet* packet)", R"(  const u32 code = packet->code;
  const u64 total = packet->total;
  return total + code;
)", {kPointer}, kU64, 2, {{0, 32, 0}, {0, 64, 8}});

  // Window.current starts at 8. Its flags and total are at 8 + 4 and 8 + 8.
  add("q07", "nested", "u64 q07(const struct Window* window)", R"(  const u64 sequence = window->sequence;
  const u32 flags = window->current.flags;
  const u64 total = window->current.total;
  return (sequence ^ total) + flags;
)", {kPointer}, kU64, 3, {{0, 64, 0}, {0, 32, 12}, {0, 64, 16}}, true);

  add("q08", "array", "u32 q08(const u32* words, u32 index)", R"(  return words[index];
)", {kPointer, kU32}, kU32, 0, {{0, 32, 0, 4}});

  // For index 3 the last read spans [3 * 16 + 8, 64).
  add("q09", "struct_array", "u64 q09(const struct Packet* packets, u32 index)", R"(  const u32 code = packets[index].code;
  const u64 total = packets[index].total;
  return total ^ code;
)", {kPointer, kU32}, kU64, 2, {{0, 32, 0, 16}, {0, 64, 8, 16}});

  add("q10", "pointer_store", "u64 q10(u64* cell, u64 delta)", R"(  const u64 previous = *cell;
  const u64 updated = previous + delta + 1;
  *cell = updated;
  return previous ^ updated;
)", {kPointer, kU64}, kU64, 2, {{0, 64, 0}, {0, 64, 0, 0, true}});

  // The helper is deliberately inline, in contrast to the q02 -> q00 call.
  const string rotate = cpp ? "rotate_left<11>" : "rotate_left_11";
  add("q11", "scalar", "u64 q11(u64 word, u64 salt)",
      "  const u64 rotated = " + rotate + "(word);\n  return rotated + salt;\n",
      {kU64, kU64}, kU64, 1);
  // Unlike a direct access, these callees own the fault sites. Handing
  // over a subobject does not prove that the caller read its fields.
  add("q12", "nested_call", "u64 q12(const struct Window* window)",
      "  return q06(&window->current) + 1;", {kPointer}, kU64, 0, {}, true);
  const abcd::artifact::AddressMembers packet_reads{{0, 32, true, false}, {8, 64, true, false}};
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 0, packet_reads, 0, 0, "q06"};
  add("q13", "element_call", "u64 q13(const struct Packet* packets, u32 index)",
      "  return q06(&packets[index]) ^ 3;", {kPointer, kU32}, kU64, 0);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 16, packet_reads, 0, 0, "q06"};
  add("q14", "member_call", "u64 q14(const struct Packet* packets, u32 index)",
      "  return q05(&packets[index].total) + 7;", {kPointer, kU32}, kU64, 0);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 16, {{0, 64, true, false}}, 0, 0, "q05"};
  // A second call transfers Window.current. The first edge carries +8,
  // while the inner Packet is reached at +16 from the selected Envelope.
  add("q15", "nested_chain", "u64 q15(const struct Envelope* entry)",
      "  return q12(&entry->window) + 13;", {kPointer}, kU64, 0, {}, true);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 0, packet_reads, 8, 0, "q12"};
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q12", 1u, 1u, 0, 64, 0};
  add("q16", "indexed_chain", "u64 q16(const struct Envelope* entries, u32 index)",
      "  return q12(&entries[index].window) ^ 11;", {kPointer, kU32}, kU64, 0, {}, true);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 32, packet_reads, 8, 0, "q12"};
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q12", 1u, 1u, 0, 64, 0};
  // Pass the base and index separately. Optimizers can turn the whole
  // wrapper into a tail branch. At -O0 both arguments can be spilled.
  add("q17", "forwarded_chain", "u64 q17(const struct Envelope* entries, u32 index)",
      "  return q16(entries, index);", {kPointer, kU32}, kU64, 0, {}, true);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, packet_reads, 16, 32, "q16"};
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q16", 3u, 1u, 0, 64, 0};
  // Both products fit in their widened type. Shift the unsigned bit
  // representation so negative products do not rely on signed right shift.
  add("q18", "integer_use", "u64 q18(i64 left, i64 right)",
      "  return (u64)((unsigned __int128)((__int128)left * right) >> 64);",
      {kI64, kI64}, kU64, 0);
  catalog.examples.back().integer_uses = {{0, 64, true}, {1, 64, true}};
  catalog.examples.back().high_product_result = ExpectedHighProductResult{0, 1, true};
  // Same declarations, different interpretations due to explicit casts.
  add("q19", "integer_use", "u64 q19(i64 left, i64 right)",
      "  return (u64)(((unsigned __int128)(u64)left * (u64)right) >> 64);",
      {kI64, kI64}, kU64, 0);
  catalog.examples.back().integer_uses = {{0, 64, false}, {1, 64, false}};
  catalog.examples.back().high_product_result = ExpectedHighProductResult{0, 1, false};

  // Keep both call kinds observable in every build, including unoptimized
  // code where argument copies can pass through the stack.
  add("q20", "product_call", "__attribute__((disable_tail_calls)) u64 q20(i64 left, i64 right)",
      "  return q18(left, right);", {kI64, kI64}, kU64, 0);
  catalog.examples.back().product_call = ExpectedProductCall{"q18", false, {0, 1}, true};
  catalog.examples.back().high_product_result = ExpectedHighProductResult{0, 1, true};
  add("q21", "product_call", "u64 q21(i64 left, i64 right)",
      "  __attribute__((musttail)) return q19(left, right);", {kI64, kI64}, kU64, 0);
  catalog.examples.back().product_call = ExpectedProductCall{"q19", true, {0, 1}, false};
  catalog.examples.back().high_product_result = ExpectedHighProductResult{0, 1, false};
  // The addition preserves the forwarded uses but changes the returned bits.
  add("q22", "product_call", "u64 q22(i64 left, i64 right)",
      "  return q19(right, left) + 1;", {kI64, kI64}, kU64, 0);
  catalog.examples.back().product_call = ExpectedProductCall{"q19", false, {1, 0}, false};
  // Only the second input is a factor. Copying the callee's slot numbers
  // would attach a spurious interpretation to the first input.
  add("q23", "product_call", "u64 q23(i64 left, i64 right)",
      "  return q19(right, right) + (u64)left;", {kI64, kI64}, kU64, 0);
  catalog.examples.back().product_call = ExpectedProductCall{"q19", false, {1, 1}, false};

  // Carry the loaded scalar across the call. The caller never needs to
  // recover the original pointer from a volatile argument after the call.
  add("q24", "combined_layout", "u64 q24(const struct Window* window)", R"(  const u64 sequence = window->sequence;
  return sequence + q06(&window->current);
)", {kPointer}, kU64, 1, {{0, 64, 0}}, true);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 0, packet_reads, 0, 0, "q06"};
  catalog.examples.back().combined_members = {
      {0, 64, true, false}, {8, 32, true, false}, {16, 64, true, false}};

  add("q25", "combined_layout", "u64 q25(const struct Packet* packet)", R"(  const u32 flags = packet->flags;
  return flags + q06(packet);
)", {kPointer}, kU64, 1, {{0, 32, 4}});
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, packet_reads, 0, 0, "q06"};
  catalog.examples.back().combined_members = {
      {0, 32, true, false}, {4, 32, true, false}, {8, 64, true, false}};

  // Two 32-byte elements fit the trial buffer. Both reads in the leaf
  // belong to the same element as the local epoch, via two +8 hops.
  add("q26", "combined_layout", "u64 q26(const struct Envelope* entries, u32 index)",
      R"(  const u64 epoch = entries[index].epoch;
  return epoch + q12(&entries[index].window);
)", {kPointer, kU32}, kU64, 1, {{0, 64, 0, 32}}, true);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 32, packet_reads, 8, 0, "q12"};
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q12", 1u, 1u, 0, 64, 0};
  catalog.examples.back().combined_members = {
      {0, 64, true, false}, {16, 32, true, false}, {24, 64, true, false}};

  // Leave pointer selection ordinary. An optimizer may remove either
  // redundant branch, so count actual stack joins from linked code.
  add("q27", "address_join", "u64 q27(const struct Window* window, u32 choose)",
      R"(  const struct Packet* packet;
  if (choose) packet = &window->current;
  else packet = &window->current;
  return packet->total + packet->code;
)", {kPointer, kU32}, kU64, 1, {{0, 32, 8}, {0, 64, 16}}, true);
  catalog.examples.back().join = AddressJoin::kLocal;

  add("q28", "address_join", "u64 q28(const struct Envelope* entries, u32 index, u32 choose)",
      R"(  const struct Window* window;
  if (choose) window = &entries[index].window;
  else window = &entries[index].window;
  return q12(window);
)", {kPointer, kU32, kU32}, kU64, 1, {}, true);
  catalog.examples.back().join = AddressJoin::kForwarded;
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 32, packet_reads, 8, 0, "q12"};

  // The selector is loaded, never an entry integer slot. A conditional
  // select or a computed index still cannot give a unique argument origin.
  add("q29", "address_join", "u64 q29(const struct Packet* packets)",
      R"(  const struct Packet* packet;
  if (packets[2].flags & 1u) packet = &packets[1];
  else packet = &packets[0];
  return q06(packet);
)", {kPointer}, kU64, 1, {{0, 32, 36}});
  catalog.examples.back().join = AddressJoin::kDifferent;
  catalog.examples.back().unproven_target = "q06";
  catalog.examples.back().choice_stride = 16;  // sizeof(Packet), checked in the preamble.

  // Both calls read current.total. Their other fields are disjoint.
  // Keep both results live and sequence the calls in C as well as C++.
  const abcd::artifact::AddressMembers window_reads{
      {0, 64, true, false}, {12, 32, true, false}, {16, 64, true, false}};
  add("q30", "multiple_calls", "u64 q30(const struct Window* window)",
      R"(  const u64 first = q07(window);
  return first + q06(&window->current);
)", {kPointer}, kU64, 1, {}, true);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 0, 0, window_reads, 0, 0, "q07"},
      ReadArgument{0, 0, 8, 0, packet_reads, 0, 0, "q06"}},
      {{0, 64, true, false}, {8, 32, true, false}, {12, 32, true, false}, {16, 64, true, false}}};

  add("q31", "multiple_calls", "u64 q31(const struct Envelope* entries, u32 index)",
      R"(  const u64 first = q07(&entries[index].window);
  return first + q06(&entries[index].window.current);
)", {kPointer, kU32}, kU64, 1, {}, true);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 8, 32, window_reads, 0, 0, "q07"},
      ReadArgument{0, 0, 16, 32, packet_reads, 0, 0, "q06"}},
      {{8, 64, true, false}, {16, 32, true, false}, {20, 32, true, false}, {24, 64, true, false}}};

  add("q32", "multiple_calls", "u64 q32(const struct Envelope* entries, u32 left, u32 right)",
      R"(  const u64 first = q07(&entries[left].window);
  return first + q06(&entries[right].window.current);
)", {kPointer, kU32, kU32}, kU64, 1, {}, true);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 8, 32, window_reads, 0, 0, "q07"},
      ReadArgument{0, 0, 16, 32, packet_reads, 0, 0, "q06", 2}},
      {}, {{8, 64, true, false}, {16, 32, true, false}, {20, 32, true, false}, {24, 64, true, false}}};
  // Both wrappers pass the base unchanged. The second reverses the two
  // scalar arguments and keeps the call result live in a continuation.
  const abcd::artifact::AddressMembers envelope_reads{
      {8, 64, true, false}, {16, 32, true, false}, {20, 32, true, false}, {24, 64, true, false}};
  add("q33", "element_forward", "u64 q33(const struct Envelope* entries, u32 left, u32 right)",
      "  return q32(entries, left, right);\n", {kPointer, kU32, kU32}, kU64, 0);
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q32", 7, 1, 0, 64, 0};
  const abcd::artifact::ElementSubobjects envelope_children{{8, 0, 4}, {16, 1, 3, 0}};
  catalog.examples.back().element_forward =
      ElementForward{0, 0, 32, envelope_reads, false, 0, envelope_children};
  add("q34", "element_forward", "u64 q34(const struct Envelope* entries, u32 left, u32 right)",
      "  return q33(entries, right, left) + 1;\n", {kPointer, kU32, kU32}, kU64, 0);
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q33", 7, 1, 0, 64, 0};
  catalog.examples.back().element_forward =
      ElementForward{0, 0, 32, envelope_reads, true, 1, envelope_children};

  // An array of two packets fits even behind both headers. Neither
  // header is read. Their combined size is exactly one array stride.
  add("q35", "element_projection", "u64 q35(const struct Packet* entries, u32 left, u32 right)",
      R"(  const u64 first = q06(&entries[left]);
  return first + q05(&entries[right].total);
)", {kPointer, kU32, kU32}, kU64, 1, {}, true);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 0, 16, packet_reads, 0, 0, "q06"},
      ReadArgument{0, 0, 8, 16, {{0, 64, true, false}}, 0, 0, "q05", 2}},
      {}, packet_reads};
  catalog.examples.back().projection = ElementProjection{0, 0};

  add("q36", "element_projection", "u64 q36(const struct PacketPair* pair, u32 left, u32 right)",
      "  return q35(pair->entries, left, right);", {kPointer, kU32, kU32}, kU64, 0, {}, true);
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q35", 7, 1, 0, 64, 0};
  catalog.examples.back().element_forward = ElementForward{0, 0, 16, packet_reads, false, 0};
  catalog.examples.back().projection = ElementProjection{8, 8};

  add("q37", "element_projection", "u64 q37(const struct PacketBatch* batch, u32 left, u32 right)",
      "  return q36(&batch->pair, right, left) + 1;", {kPointer, kU32, kU32}, kU64, 0, {}, true);
  catalog.examples.back().stateful_call = ExpectedStatefulCall{"q36", 7, 1, 0, 64, 0};
  catalog.examples.back().element_forward = ElementForward{0, 0, 16, packet_reads, true, 1};
  catalog.examples.back().projection = ElementProjection{16, 8};

  // All arithmetic is unsigned. The signed reads are separately observable
  // in the return value, even when only a narrow write modifies the buffer.
  add("q38", "field_mutations", "i32 q38(struct Counters* counters, u32 stamp)",
      R"(  counters->stamp = stamp;
  return counters->delta;
)", {kPointer, kU32}, kI32, 0, {{0, 32, 0, 0, true}, {0, 8, 4, 0, false, 32}});
  catalog.examples.back().mutation = FieldMutation::kWrite;

  add("q39", "field_mutations", "i64 q39(struct Counters* counters, u64 step)",
      R"(  counters->total += step;
  return counters->adjustment;
)", {kPointer, kU64}, kI64, 0, {{0, 64, 8}, {0, 64, 8, 0, true}, {0, 16, 6, 0, false, 64}});
  catalog.examples.back().mutation = FieldMutation::kAdd;

  add("q40", "field_mutations", "u32 q40(struct Counters* counters, u32 mask)",
      R"(  counters->flags ^= mask;
  return counters->stamp;
)", {kPointer, kU32}, kU32, 0, {{0, 8, 5}, {0, 8, 5, 0, true}, {0, 32, 0}});
  catalog.examples.back().mutation = FieldMutation::kXor;

  // Preserve a real read of the replaced field without feeding it to the store.
  add("q41", "field_mutations", "u64 q41(struct Counters* counters, u64 replacement)",
      R"(  const u64 old = counters->total;
  counters->total = replacement;
  return old ^ counters->stamp;
)", {kPointer, kU64}, kU64, 1, {{0, 64, 8}, {0, 64, 8, 0, true}, {0, 32, 0}});
  catalog.examples.back().mutation = FieldMutation::kReplace;

  // Two narrow loads. Instruction order can differ from field-offset order.
  add("q42", "field_mutations", "u32 q42(struct Counters* counters, u32 step)",
      R"(  counters->count -= step;
  return counters->flags;
)", {kPointer, kU32}, kU32, 0, {{0, 16, 16}, {0, 16, 16, 0, true}, {0, 8, 5}});
  catalog.examples.back().mutation = FieldMutation::kSubtract;

  // Observe the other field before the store. In an unoptimized build
  // this keeps the field observations ahead of any potentially aliasing
  // external write. The linked order is checked independently.
  add("q43", "field_mutations", "i32 q43(struct Counters* counters, u32 stamp)",
      R"(  const i32 delta = counters->delta;
  counters->stamp = stamp;
  return delta;
)", {kPointer, kU32}, kI32, 1, {{0, 8, 4, 0, false, 32}, {0, 32, 0, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kWrite;

  add("q44", "field_mutations", "i64 q44(struct Counters* counters, u64 step)",
      R"(  const i64 adjustment = counters->adjustment;
  counters->total += step;
  return adjustment;
)", {kPointer, kU64}, kI64, 1, {{0, 16, 6, 0, false, 64}, {0, 64, 8}, {0, 64, 8, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kAdd;

  add("q45", "field_mutations", "u32 q45(struct Counters* counters, u32 mask)",
      R"(  const u32 stamp = counters->stamp;
  counters->flags ^= mask;
  return stamp;
)", {kPointer, kU32}, kU32, 1, {{0, 32, 0}, {0, 8, 5}, {0, 8, 5, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kXor;

  add("q46", "field_mutations", "u64 q46(struct Counters* counters, u64 replacement)",
      R"(  const u64 result = counters->total ^ counters->stamp;
  counters->total = replacement;
  return result;
)", {kPointer, kU64}, kU64, 1, {{0, 64, 8}, {0, 32, 0}, {0, 64, 8, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kReplace;

  add("q47", "field_mutations", "u32 q47(struct Counters* counters, u32 step)",
      R"(  const u32 flags = counters->flags;
  counters->count -= step;
  return flags;
)", {kPointer, kU32}, kU32, 1, {{0, 8, 5}, {0, 16, 16}, {0, 16, 16, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kSubtract;
  // Observe the same byte through a signed lvalue and an unsigned char
  // view of its representation. Neither interpretation excludes the other.
  using abcd::artifact::AddressMembers;
  const AddressMembers signed_byte{{4, 8, true, false, {.sign_to_32 = true}}};
  const AddressMembers raw_byte{{4, 8, true, false, {.zero_to_32 = true}}};
  const AddressMembers adjustment{{6, 16, true, false, {.sign_to_64 = true}}};
  add("q48", "member_uses", "i32 q48(const struct Counters* counters)",
      "  return counters->delta;\n", {kPointer}, kI32, 0, {{0, 8, 4, 0, false, 32}});
  add("q49", "member_uses", "u32 q49(const struct Counters* counters)",
      "  return *(const unsigned char*)&counters->delta;\n", {kPointer}, kU32, 0, {{0, 8, 4}});
  add("q50", "member_uses", "i64 q50(const struct Counters* counters)",
      "  return counters->adjustment;\n", {kPointer}, kI64, 0, {{0, 16, 6, 0, false, 64}});

  add("q51", "member_uses", "i64 q51(const struct Snapshot* snapshot)",
      "  return q50(&snapshot->counters);\n", {kPointer}, kI64, 0);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 0, adjustment, 0, 0, "q50"};
  add("q52", "member_uses", "u32 q52(const struct Snapshot* snapshots, u32 index)",
      "  return q49(&snapshots[index].counters);\n", {kPointer, kU32}, kU32, 0);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 32, raw_byte, 0, 0, "q49"};

  add("q53", "member_uses", "u32 q53(const struct Counters* counters)",
      R"(  const i32 delta = q48(counters);
  return (u32)delta + q49(counters);
)", {kPointer}, kU32, 1);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 0, 0, signed_byte, 0, 0, "q48"},
      ReadArgument{0, 0, 0, 0, raw_byte, 0, 0, "q49"}},
      {{4, 8, true, false, {.sign_to_32 = true, .zero_to_32 = true}}}};

  // An actual local dependence and a separate write have identical
  // aggregate directions. The earlier call supplies only a signed read.
  add("q54", "member_uses", "i32 q54(struct Counters* counters, u32 mask)",
      R"(  const i32 delta = q48(counters);
  *(unsigned char*)&counters->delta ^= mask;
  return delta;
)", {kPointer, kU32}, kI32, 1, {{0, 8, 4}, {0, 8, 4, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kXor;
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, signed_byte, 0, 0, "q48"};
  catalog.examples.back().combined_members = {
      {4, 8, true, true, {.sign_to_32 = true, .zero_to_32 = true, .update = true}}};
  add("q55", "member_uses", "i32 q55(struct Counters* counters, u32 replacement)",
      R"(  const i32 delta = q48(counters);
  *(unsigned char*)&counters->delta = (unsigned char)replacement;
  return delta;
)", {kPointer, kU32}, kI32, 1, {{0, 8, 4, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kWrite;
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, signed_byte, 0, 0, "q48"};
  catalog.examples.back().combined_members = {{4, 8, true, true, {.sign_to_32 = true}}};

  add("q56", "member_uses", "u32 q56(struct Counters* counters, u32 mask)",
      R"(  counters->flags ^= mask;
  return mask;
)", {kPointer, kU32}, kU32, 0, {{0, 8, 5}, {0, 8, 5, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kXor;

  // The external write may alias a caller's saved return address. Keep
  // this edge separate from the readers even when it becomes a tail call.
  add("q57", "member_uses", "u32 q57(struct Snapshot* snapshot, u32 mask)",
      "  return q45(&snapshot->counters, mask);\n", {kPointer, kU32}, kU32, 0);
  catalog.examples.back().read_argument = ReadArgument{0, 0, 8, 0,
      {{0, 32, true, false}, {5, 8, true, true, {.zero_to_32 = true, .update = true}}},
      0, 0, "q45", 1, true, 1};

  add("q58", "member_uses", "u32 q58(const struct Snapshot* snapshots, u32 left, u32 right)",
      R"(  const i32 delta = q48(&snapshots[left].counters);
  return (u32)delta + q49(&snapshots[right].counters);
)", {kPointer, kU32, kU32}, kU32, 1);
  catalog.examples.back().read_pair = ReadPair{{
      ReadArgument{0, 0, 8, 32, signed_byte, 0, 0, "q48"},
      ReadArgument{0, 0, 8, 32, raw_byte, 0, 0, "q49", 2}},
      {}, {{12, 8, true, false, {.sign_to_32 = true, .zero_to_32 = true}}}};

  // Reverse the order of the local mutation and the reader. Optimizing
  // compilers can now end the function with a direct tail transfer.
  add("q59", "member_uses", "i32 q59(struct Counters* counters, u32 mask)",
      R"(  *(unsigned char*)&counters->delta ^= mask;
  return q48(counters);
)", {kPointer, kU32}, kI32, 0, {{0, 8, 4}, {0, 8, 4, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kXor;
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, signed_byte, 0, 0, "q48"};
  catalog.examples.back().combined_members = {
      {4, 8, true, true, {.sign_to_32 = true, .zero_to_32 = true, .update = true}}};
  add("q60", "member_uses", "i32 q60(struct Counters* counters, u32 replacement)",
      R"(  *(unsigned char*)&counters->delta = (unsigned char)replacement;
  return q48(counters);
)", {kPointer, kU32}, kI32, 0, {{0, 8, 4, 0, true}});
  catalog.examples.back().mutation = FieldMutation::kWrite;
  catalog.examples.back().read_argument = ReadArgument{0, 0, 0, 0, signed_byte, 0, 0, "q48"};
  catalog.examples.back().combined_members = {{4, 8, true, true, {.sign_to_32 = true}}};

  // Only the pointer slots belong to the entry object. Keep the reads
  // through each loaded pointer observable as separate scalar accesses.
  add("q61", "pointees", "u64 q61(const volatile struct PacketLink* link)",
      R"(  const volatile struct Packet* packet = link->packet;
  const u32 code = packet->code;
  const u64 total = packet->total;
  return total + code;
)", {kPointer}, kU64, 3, {{0, 64, 8}});

  add("q62", "pointees", "i64 q62(const volatile short* const volatile* source, u32 index)",
      R"(  const volatile short* samples = *source;
  return samples[index];
)", {kPointer, kU32}, kI64, 1, {{0, 64, 0}});

  add("q63", "pointees", "u64 q63(const volatile struct PacketLink* const volatile* source)",
      R"(  const volatile struct PacketLink* link = *source;
  const volatile struct Packet* packet = link->packet;
  const u32 code = packet->code;
  const u64 total = packet->total;
  return total ^ code;
)", {kPointer}, kU64, 4, {{0, 64, 0}});

  add("q64", "pointees", "u64 q64(const volatile struct PacketLink* link, u32 increment, u64 mask)",
      R"(  volatile struct Packet* packet = link->packet;
  const u32 code = packet->code;
  const u64 total = packet->total;
  packet->code = code + increment;
  packet->total = total ^ mask;
  const u32 current_code = packet->code;
  const u64 current_total = packet->total;
  return current_total + current_code;
)", {kPointer, kU32, kU64}, kU64, 5, {{0, 64, 8}});

  add("q65", "pointees", "u64 q65(const volatile struct PacketLink* link, u32 index)",
      R"(  const volatile struct Packet* packet = &link->packet[index];
  const u32 code = packet->code;
  const u64 total = packet->total;
  return total - code;
)", {kPointer, kU32}, kU64, 3, {{0, 64, 8}});

  // Match q61's field widths and arithmetic, but never share a base.
  add("q66", "pointees", "u64 q66(const volatile struct PacketSources* sources)",
      R"(  const volatile struct Packet* first = sources->first;
  const volatile struct Packet* second = sources->second;
  const u32 code = first->code;
  const u64 total = second->total;
  return total + code;
)", {kPointer}, kU64, 4, {{0, 64, 0}, {0, 64, 16}});
  // Keep the two observations in different functions. The reader's
  // scalar operand forces the local read to precede the transfer.
  add("q67", "pointee_calls", "u64 q67(const volatile struct Packet* packet, u32 code)",
      R"(  return packet->total + code;
)", {kPointer, kU32}, kU64, 0, {{0, 64, 8}});
  add("q68", "pointee_calls", "u64 q68(const volatile struct PacketLink* link)",
      R"(  const volatile struct Packet* packet = link->packet;
  const u32 code = packet->code;
  return q67(packet, code);
)", {kPointer}, kU64, 2, {{0, 64, 8}});
  add("q69", "pointee_calls", "u64 q69(const volatile struct PacketSources* sources)",
      R"(  const volatile struct Packet* first = sources->first;
  const volatile struct Packet* second = sources->second;
  const u32 code = first->code;
  return q67(second, code);
)", {kPointer}, kU64, 3, {{0, 64, 0}, {0, 64, 16}});
  add("q70", "pointee_calls", "u64 q70(const volatile struct PacketLink* link)",
      R"(  const volatile struct Packet* packet = link->packet;
  const u32 code = packet->code;
  return q67(packet, code) ^ 3ull;
)", {kPointer}, kU64, 2, {{0, 64, 8}});
  // The byte is part of the callee's 64-bit member. Treating both
  // observations as disjoint fields would invent a layout.
  add("q71", "pointee_calls", "u64 q71(const volatile struct PacketLink* link)",
      R"(  const volatile struct Packet* packet = link->packet;
  const u32 code = *((const volatile unsigned char*)packet + 9);
  return q67(packet, code);
)", {kPointer}, kU64, 2, {{0, 64, 8}});
  return catalog;
}
}  // namespace quality
