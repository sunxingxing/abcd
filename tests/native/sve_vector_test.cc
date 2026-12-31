// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "sve_predicate_guest.h"
#include "abcd/arm64/decode.h"

#include <sstream>

namespace {
using namespace sve_predicate_guest;
enum class Kind { Load, Store, Broadcast };
struct Probe {
  string name, instruction;
  unsigned word;
  Kind kind;
  int scale;
  unsigned shift;
  bool sign = false;
};

std::vector<Probe> Probes() {
  std::vector<Probe> probes;
  for (unsigned lane = 0; lane < 4; ++lane) {
    const auto suffix = string(".") + "bhsd"[lane];
    probes.push_back({"broadcast" + to_string(lane), "dup z6" + suffix + (lane == 3 ? ",x2" : ",w2"),
                      0x05203846u | (lane << 22), Kind::Broadcast, 0, 0});
    for (unsigned memory = 0; memory <= lane; ++memory) {
      for (int scale : {-8, -1, 0, 7}) {
        for (bool store : {false, true}) {
          const auto op = string(store ? "st1" : "ld1") + "bhwd"[memory];
          const auto address = scale ? "[x1,#" + to_string(scale) + ",mul vl]" : "[x1]";
          const auto word = (store ? 0xe400ec26u : 0xa400ac26u) | (memory << 23) |
                            (lane << 21) | ((unsigned(scale) & 15) << 16);
          probes.push_back({"transfer" + to_string(probes.size()),
                            op + " {z6" + suffix + "},p3" + (store ? "," : "/z,") + address,
                            word, store ? Kind::Store : Kind::Load, scale, lane - memory});
          if (!store && memory < lane) {
            const auto signed_op = string("ld1s") + "bhw"[memory];
            probes.push_back({"transfer" + to_string(probes.size()),
                              signed_op + " {z6" + suffix + "},p3/z," + address,
                              word ^ 0x01e00000u, Kind::Load, scale, lane - memory, true});
          }
        }
      }
    }
  }
  return probes;
}

string Guest(const std::vector<Probe>& probes) {
  std::ostringstream out;
  out << R"(
.text
.global _start
_start:
  adr x19,buffer
  rdvl x20,#1
  str x20,[x19],#8
  adr x21,data
  adr x22,mask
  ldr p3,[x22]
  ptrue p7.b
  mov x2,#0x1234
  movk x2,#0x9876,lsl #16
  movk x2,#0x5432,lsl #32
  movk x2,#0xfedc,lsl #48
)";
  for (const auto& p : probes) {
    const bool store = p.kind == Kind::Store;
    if (store) out << "dup z1.b,#101\nst1b {z1.b},p7,[x19]\nld1b {z6.b},p7/z,[x21]\n";
    out << "mov x4,#" << -p.scale << "\nlsr x5,x20,#" << p.shift
        << "\nmadd x1,x4,x5," << (store ? "x19" : "x21") << "\nbl " << p.name << "\n";
    if (!store) out << "st1b {z6.b},p7,[x19]\n";
    out << "add x19,x19,x20\n";
  }
  out << "adr x1,buffer\nsub x2,x19,x1\nmov x0,#1\nmov x8,#64\nsvc #0\ncmp x0,x2\n"
         "cset w0,ne\nmov x8,#93\nsvc #0\n.data\nmask:\n.rept 4\n.byte 0x93,0x55,0xaa,0x81,0,0xff,3,0x18\n.endr\ndata:\n";
  for (unsigned i = 0; i < 256; ++i) out << ".byte " << ((i * 37 + 251) & 255) << "\n";
  out << ".bss\n.balign 8\nbuffer: .skip " << 8 + probes.size() * 256 << "\n";
  return out.str();
}

string Host(const Target& target, const Json& rows, const std::vector<Probe>& probes) {
  std::ostringstream out;
  out << R"cpp(
#include "abcd/arm64/scalable_vector.h"
#include <cstdio>
#include <cstdlib>
using u64 = std::uint64_t;
using u32 = std::uint32_t;
using namespace abcd::arm64;
struct RegisterState {
  u64 x1 = 0, x2 = 0xfedc543298761234ull;
  unsigned vl, reads = 0, writes = 0, accesses = 0, fault = 0;
  ScalableBytes data{}, z{};
  std::array<std::uint8_t,32> mask{};
  explicit RegisterState(unsigned bits) : vl(bits) {
    constexpr unsigned pattern[]{0x93,0x55,0xaa,0x81,0,0xff,3,0x18};
    for (unsigned i=0;i<32;++i) mask[i]=pattern[i%8];
    for (unsigned i=0;i<256;++i) data[i]=z[i]=i*37+251;
  }
  unsigned sve_vector_bits() { ++reads; return vl; }
  std::span<const std::uint8_t> read_sve_predicate(unsigned reg,unsigned bits) {
    if(reg!=3||bits!=vl)std::abort();
    return {mask.data(),vl/64};
  }
  std::span<const std::uint8_t> read_sve_vector(unsigned reg,unsigned bits) {
    if(reg!=6||bits!=vl)std::abort();
    return {z.data(),vl/8};
  }
  void write_sve_vector(unsigned reg,std::span<const std::uint8_t> bytes) {
    if(reg!=6||bytes.size()!=vl/8)std::abort();
    ++writes;
    std::ranges::copy(bytes,z.begin());
  }
  ScalableVectorAddress begin_sve_vector_memory(ScalableVectorAddress a) {
    if(a.stack||!a.TagChecked()||a.base+a.byte_offset!=0)std::abort();
    return a;
  }
  u64 load_sve_element(ScalableVectorAddress a,unsigned at) {
    if(a.store||!a.any_active)std::abort();
    if(++accesses==fault)throw at;
    u64 value=0;
    for(unsigned i=0;i<a.element_bytes;++i)
      value=value*256+data.at(at+(a.big_endian?i:a.element_bytes-1-i));
    return value;
  }
  void store_sve_element(ScalableVectorAddress a,unsigned at,u64 value) {
    if(!a.store||!a.any_active)std::abort();
    if(++accesses==fault)throw at;
    for(unsigned i=0;i<a.element_bytes;++i){
      data.at(at+(a.big_endian?a.element_bytes-1-i:i))=value;
      value>>=8;
    }
    if(value)std::abort();
  }
};
)cpp";
  for (const auto& row : rows) out << target.Source(row) << '\n';
  out << "int main(int argc,char** argv){unsigned vl=std::atoi(argv[1]);\n";
  for (std::size_t i = 0; i < probes.size(); ++i) {
    const auto& p = probes[i];
    const bool store = p.kind == Kind::Store;
    out << "{ RegisterState s(vl); s.x1=u64(" << -p.scale << ")*(vl >> " << 3 + p.shift << ");\n";
    if (store) out << "s.data.fill(101);\n";
    out << rows.at(i).at("id").get<string>() << "(s); if(s.reads!=1||s.writes!=" << !store
        << ")std::abort(); std::fwrite(s." << (store ? "data" : "z") << ".data(),1,vl/8,stdout);}\n";
  }
  out << R"cpp(
  RegisterState s(vl);
  s.mask.fill(0);
  s.mask[0]=0x11;
  s.fault=2;
  auto old=s.z;
  try {LoadScalableVector(s,vl,6,3,32,16,0,0,false,false);std::abort();}
  catch(unsigned at){if(at!=2||s.writes||s.z!=old)std::abort();}
  s.accesses=0;
  try {LoadScalableVector<true>(s,vl,6,3,32,16,0,0,false,false);std::abort();}
  catch(unsigned at){if(at!=2||s.writes||s.z!=old)std::abort();}
  s.accesses=0;
  s.mask[0]=0x05;
  s.data.fill(0);
  try {StoreScalableVector(s,vl,6,3,8,8,0,0,false,false);std::abort();}
  catch(unsigned at){if(at!=2||s.data[0]!=old[0]||s.data[1]||s.data[2])std::abort();}
  s.accesses=0;
  s.mask.fill(0);
  StoreScalableVector(s,vl,6,3,8,8,0,0,false,false);
  LoadScalableVector(s,vl,6,3,8,8,0,0,false,false);
  if(s.accesses||s.writes!=1||!std::all_of(s.z.begin(),s.z.begin()+vl/8,[](auto b){return b==0;}))std::abort();
}
)cpp";
  return out.str();
}

void CheckEffects() {
  using namespace abcd;
  const auto decoder = arm64::SelectDecoder("arm64+sve");
  Require(decoder.has_value(), "missing SVE decoder");
  for (const auto& p : Probes()) {
    const auto decoded = (*decoder)(p.word, 0);
    Require(std::holds_alternative<native::Operation>(decoded), p.instruction);
    if (p.sign) {
      // The same dtype in the store space cannot be a signed ST1.
      const auto adjacent = (*decoder)(p.word | 0x40004000u, 0);
      const auto* other = std::get_if<native::Operation>(&adjacent);
      Require(!other || !other->ScalableVectorMemory(), p.instruction);
    }
    const auto& op = std::get<native::Operation>(decoded);
    const auto effect = native::ProjectEffects(op);
    const bool load = p.kind == Kind::Load, store = p.kind == Kind::Store;
    Require(op.HasFixedDataResult() == !store && !op.GeneralData() &&
            op.ReadsMemory() == load && op.WritesMemory() == store && op.memory.sign == p.sign &&
            effect.Normal().reads_execution_state, p.instruction);
    if (!load && !store) continue;
    for (const auto& phase : {effect.Normal(), effect.BeforeAbrupt()}) {
      const auto& m = phase.memory;
      Require(phase.reads_execution_state && m.conditional && m.Reads() == load &&
              m.Writes() == store && m.sequence.predicated && !m.sequence.BindCount(1) &&
              !effect.FaultAt(0), p.instruction);
    }
    const auto envelope = op.RuntimeAccessEnvelope();
    for (int bytes = 16; bytes <= 256; bytes += 16) {
      const int size = bytes >> p.shift;
      Require(envelope && envelope->Contains({p.scale * size, (p.scale + 1) * size}), p.instruction);
    }
  }
}

void CheckBoundaries(const Target& target) {
  Assemble("bounds", Function("clobber", "dup z8.d,x1\nret") +
                     Function("load_saved", "ld1w {z15.s},p0/z,[x0]\nret") +
                     Function("saved_input", "st1b {z8.b},p0,[x0]\nret") +
                     Function("stack_load", "ld1h {z4.s},p1/z,[sp]\nret") +
                     Function("stack_dup", "dup z5.s,wsp\nret") +
                     Function("reload", "str d8,[sp,#-16]!\ndup z8.b,w3\nldr d8,[sp],#16\nret") +
                     Function("nonfaulting", "ldnf1sb {z0.s},p1/z,[x1]\nret") +
                     Function("first_fault", "ldff1b {z0.b},p0/z,[x1]\nret") +
                     Function("distinct_banks", "dup z0.h,w0\nadd x0,x0,#1\nret") +
                     Function("signed_load", "ld1sb {z0.s},p1/z,[x1]\nret"), target.big);
  const auto directory = "bounds-" + target.order;
  const auto rows = Export(target.tools, "bounds.o", directory, 3, true);
  Require(rows.size() == 10, rows.dump());
  for (unsigned i : {0, 1})
    Require(rows[i].value("refused", "") == "preserved_register_modified", rows[i].dump());
  for (unsigned i : {2, 4, 5, 8, 9}) Require(rows[i].contains("source"), rows[i].dump());
  Require(rows[3].value("refused", "") == "unproven_dynamic_stack_access", rows[3].dump());
  for (unsigned i : {6, 7})
    Require(rows[i].value("refused", "") == "unknown_encoding", rows[i].dump());
  const auto stack = Read(fs::path(directory) / rows[4].at("source").get<string>());
  Require(stack.find("s.sp") != string::npos, stack);
}

void Check(const Target& target) {
  CheckBoundaries(target);
  const auto probes = Probes();
  const auto rows = target.Recover("lanes", probes);
  target.Compile(Host(target, rows, probes), Guest(probes), "lanes.o");
  target.Execute([&](const string& cpu, unsigned bits, string_view guest, string_view host) {
    const auto width = bits / 8;
    Require(guest.size() == probes.size() * width && host.size() == guest.size(), "wrong output size");
    for (std::size_t i = 0; i < probes.size(); ++i) {
      const auto a = guest.substr(i * width, width), b = host.substr(i * width, width);
      if (a != b) throw std::runtime_error(cpu + " " + target.order + " " + probes[i].instruction +
                                          " guest=" + Hex(a) + " host=" + Hex(b));
    }
  });
}
}  // namespace

int main(int argc, char** argv) try {
  CheckEffects();
  cli_fixture::Require(argc == 4, "expected abcd, compiler and include path");
  return sve_predicate_guest::RunSuite(argv[1], argv[2], argv[3], Check);
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
