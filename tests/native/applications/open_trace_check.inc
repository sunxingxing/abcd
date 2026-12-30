// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include <algorithm>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <vector>

struct Snapshot {
  std::array<u64, 31> registers;
  u64 sp, flags, destination;
  std::array<std::array<u64, 2>, 32> vectors;
  std::array<unsigned char, 4096> memory;
};
static_assert(sizeof(Snapshot) == 784 + 4096);
constexpr unsigned visible = 0x12000;
constexpr unsigned image = 0x400000;
const auto linked = [] {
  std::vector<unsigned char> bytes(ABCD_TEST_MEMORY_BYTES - image);
  auto* file = std::fopen("linked.bin", "rb");
  if (!file || std::fread(bytes.data(), 1, bytes.size(), file) != bytes.size()) std::abort();
  std::fclose(file);
  return bytes;
}();
constexpr u64 RegisterState::* registers[] = {
    &RegisterState::x0, &RegisterState::x1, &RegisterState::x2, &RegisterState::x3,
    &RegisterState::x4, &RegisterState::x5, &RegisterState::x6, &RegisterState::x7,
    &RegisterState::x8, &RegisterState::x9, &RegisterState::x10, &RegisterState::x11,
    &RegisterState::x12, &RegisterState::x13, &RegisterState::x14, &RegisterState::x15,
    &RegisterState::x16, &RegisterState::x17, &RegisterState::x18, &RegisterState::x19,
    &RegisterState::x20, &RegisterState::x21, &RegisterState::x22, &RegisterState::x23,
    &RegisterState::x24, &RegisterState::x25, &RegisterState::x26, &RegisterState::x27,
    &RegisterState::x28, &RegisterState::x29, &RegisterState::x30};

Snapshot Observe(const RegisterState& s, u64 destination) {
  Snapshot result;
  for (unsigned i = 0; i < 31; ++i) result.registers[i] = s.*registers[i];
  result.sp = s.sp;
  result.flags = u64(8 * s.n + 4 * s.z + 2 * s.c + s.v) << 28;
  result.destination = destination;
  result.vectors = s.vectors;
  std::copy_n(s.memory.begin() + visible, result.memory.size(), result.memory.begin());
  return result;
}
void Match(const Snapshot& expected, const Snapshot& actual) {
  if (actual.destination != expected.destination) throw "destination";
  for (unsigned i = 0; i < 31; ++i)
    if (actual.registers[i] != expected.registers[i]) {
      std::fprintf(stderr, "X%u expected %llx actual %llx ", i, expected.registers[i], actual.registers[i]);
      throw "integer register";
    }
  if (actual.flags != expected.flags) throw "NZCV";
  if (actual.sp != expected.sp) throw "SP";
  if (actual.vectors != expected.vectors) throw "SIMD";
  if (actual.memory != expected.memory) throw "visible memory";
}
struct MemoryFault { u64 pc; unsigned half; };
struct VectorDenied { u64 pc; };
struct AccessTrace final : RegisterState::AccessObserver {
  struct Access {
    u64 pc, address;
    unsigned calls, bytes;
    bool write;
    unsigned half;
    u64 flags;
    std::array<u64, 32> regs;
    decltype(Snapshot::vectors) vectors;
    std::array<u64, 2> data{};
  };
  std::vector<Access> events;
  unsigned current = 0, fail = 0;
  unsigned calls = 0;
  Snapshot before{};
  u64 actual_pc = 0;
  unsigned issued = 0, expected = 0;
  void Boundary() const {
    if (issued != expected) throw "unfinished memory instruction";
  }
  void Start(u64 pc, unsigned count) {
    Boundary();
    if (!count || count > 2) throw "invalid access count";
    actual_pc = pc;
    issued = 0;
    expected = count;
  }
  explicit AccessTrace(const std::string& path) {
    std::ifstream input(path + ".access");
    if (!input) throw "missing access trace";
    while (!(input >> std::ws).eof()) {
      Access row;
      if (!(input >> row.pc >> row.calls >> row.address >> row.bytes >> row.write >> row.half >> row.flags))
        throw "bad access trace";
      for (auto& value : row.regs)
        if (!(input >> value)) throw "truncated register file";
      for (auto& lanes : row.vectors)
        if (!(input >> lanes[0] >> lanes[1])) throw "truncated vector state";
      if (row.write && !(input >> row.data[0] >> row.data[1])) throw "missing store value";
      if ((!row.bytes && (row.address > 65536 || row.write || row.half)) || row.bytes > 16 || row.half > 1)
        throw "invalid transfer";
      events.push_back(row);
    }
  }
  void MatchState(const RegisterState& s, const Access& event, u64 pc) {
    std::copy_n(event.regs.begin(), 31, before.registers.begin());
    before.sp = event.regs[31];
    before.flags = event.flags;
    before.vectors = event.vectors;
    before.destination = event.pc;
    Match(before, Observe(s, pc));
  }
  void VectorAccess(const RegisterState& s, u64 pc) {
    Boundary();
    if (current >= events.size()) throw "extra vector access";
    const auto& event = events[current++];
    if (event.bytes || event.address || event.pc != pc || calls != event.calls) throw "wrong vector access";
    MatchState(s, event, pc);
    if (fail == current) throw VectorDenied{pc};
  }
  void Before(const RegisterState& s, u64 address, unsigned bytes, bool write,
              std::array<u64, 2> data) override {
    if (current >= events.size()) throw "extra memory access";
    const auto& event = events[current++];
    const auto half = issued++;
    if (actual_pc != event.pc || half >= expected || half != event.half)
      throw "wrong instruction or memory ordinal";
    if (write)
      for (unsigned i = 0; i < event.bytes; ++i)
        if (((data[i / 8] ^ event.data[i / 8]) >> (8 * (i % 8))) & 255)
          throw "wrong store request";
    if (calls != event.calls) throw "access crossed an external call";
    if (event.address != address || event.bytes != bytes || event.write != write)
      throw "wrong memory transfer";
    // The expected state never comes from the adapter. Replay only stores
    // that precede the interruption, including the first half of a pair.
    if (!fail || fail == current) {
      MatchState(s, event, actual_pc);
      if (fail) throw MemoryFault{actual_pc, half};
    }
    if (write) {
      const auto offset = address - visible;
      if (offset > before.memory.size() - bytes) throw "guest write outside visible window";
      for (unsigned i = 0; i < bytes; ++i)
        before.memory[offset + i] = event.data[i / 8] >> (8 * (i % 8));
    }
  }
};
enum class Trial { kNormal, kStop, kThrow, kFault, kMemory, kRedirect, kReenter };
struct Exception { unsigned event; u64 pc; };
struct Fault { unsigned event; u64 target; };
struct Environment {
  std::FILE* input;
  std::ifstream& edges;
  AccessTrace& trace;
  unsigned stop;
  Trial mode;
  unsigned calls = 0;
  bool ended = false;
  Snapshot interrupted{};
  std::set<u64> sites;
  u64 finish = 0, tail_site = 0;
  u64 entry_sp = 0;
  std::array<u64, 13> saved{};
  std::array<u64, 8> saved_low{};
  bool return_matches = false;
  // Unlike the fixture's per-segment counter, these span redirects and tails.
  unsigned requested = 0, sequential = 0;
  void CheckResumes(const auto& trace) const {
    if (trace.requests != requested || trace.resumed != sequential ||
        trace.mismatches || trace.first_request || trace.first_pc || trace.first_target ||
        trace.first_changes.any() || trace.all_changes.any())
      throw "wrong dynamic callback observation";
  }
  std::optional<u64> tail_target;
  const char* continuation = nullptr;
  u64 handoff_target = 0;
  std::unique_ptr<std::FILE, decltype(&std::fclose)> successor{nullptr, std::fclose};
  u64 interrupted_pc = 0, interrupted_target = 0;
  void check_vector_access(const RegisterState& s, u64 pc) {
    if (ended) throw "vector access after terminal event";
    trace.VectorAccess(s, pc);
  }
  void observe_memory_site(u64 pc, unsigned count) {
    if (ended) throw "memory after terminal event";
    trace.Start(pc, count);
  }
  void Interrupt(RegisterState& s, u64 pc, u64 target) {
    interrupted_pc = pc;
    interrupted_target = target;
    s.x30 = target;
    s.sp -= 16;
    s.z = !s.z;
    auto* observer = s.observer;
    s.observer = nullptr;
    s.store_le<64>(visible + 3072, pc ^ stop, false, true);
    s.observer = observer;
    interrupted = Observe(s, 0);
    ended = true;
    if (mode == Trial::kThrow) throw Exception{stop, pc};
    if (mode == Trial::kFault) throw Fault{stop, target};
  }
  Snapshot Read() {
    Snapshot row;
    if (ended || std::fread(&row, sizeof(row), 1, input) != 1) throw "unexpected event";
    return row;
  }
  u64 origin = 0;
  bool redirected = false;
  void Start(RegisterState& s, u64 entry) {
    origin = entry;
    std::rewind(input);
    edges.clear();
    edges.seekg(0);
    calls = trace.calls = trace.current = 0;
    trace.issued = trace.expected = 0;
    const auto row = Read();
    if (row.destination != entry) throw "wrong function";
    finish = row.registers[30];
    entry_sp = row.sp;
    std::copy_n(row.registers.begin() + 18, saved.size(), saved.begin());
    for (unsigned i = 0; i < saved_low.size(); ++i) saved_low[i] = row.vectors[i + 8][0];
    for (unsigned i = 0; i < 31; ++i) s.*registers[i] = row.registers[i];
    s.sp = row.sp;
    s.n = row.flags & (1ull << 31);
    s.z = row.flags & (1ull << 30);
    s.c = row.flags & (1ull << 29);
    s.v = row.flags & (1ull << 28);
    s.vectors = row.vectors;
    trace.before.memory = row.memory;
    std::copy(row.memory.begin(), row.memory.end(), s.memory.begin() + visible);
  }
  void Crossing(std::optional<u64> pc, u64 target) {
    trace.Boundary();
    if (trace.current < trace.events.size() && trace.events[trace.current].calls <= calls)
      throw "missing memory before transfer";
    u64 source, destination;
    if (!(edges >> source >> destination) || (pc && *pc != source) || target != destination)
      throw "guest control transfer";
  }
  // The same storage is reused by successive, possibly identical calls.
  // Each reply must be consumed once before another event can replace it.
  struct Reply {
    Reply() = default;
    Reply(const Reply&) = delete;
    struct Status {
      bool value = false;
      mutable bool read = true;
      bool operator!() const = delete;
      explicit operator bool() const {
        if (read) throw "repeated resume check";
        read = true;
        return value;
      }
    } resumed;
    struct Address {
      const Status& status;
      u64 value = 0;
      mutable bool read = false;
      operator u64() const {
        if (!status.read || !status.value || read) throw "invalid destination read";
        read = true;
        return value;
      }
    } destination{resumed};
    void Check() const {
      if (!resumed.read || resumed.value != destination.read) throw "incomplete reply";
    }
    const Reply& Publish(bool resume, u64 address) {
      Check();
      resumed = {resume, false};
      destination.value = address;
      destination.read = false;
      return *this;
    }
  } reply;
  unsigned supervisors = 0;
  const Reply& supervisor_with_resume(RegisterState& s, u64 pc, unsigned immediate) {
    trace.Boundary();
    if (!successor || ended || trace.current >= trace.events.size()) throw "extra supervisor";
    const auto& event = trace.events[trace.current++];
    if (event.pc != pc || event.bytes || event.address != immediate + 1 || event.calls != calls)
      throw "wrong supervisor event";
    trace.MatchState(s, event, pc);
    // The only supported guest response here unmaps a separate fixture
    // page. No host syscall and no write to the visible state window.
    if (immediate || s.x8 != 215 || s.x0 != visible + 8192 || !s.x1 || s.x1 > 4096)
      throw "unsupported test service";
    ++supervisors;
    s.x0 = 0;
    return reply.Publish(true, pc + 4);
  }
  const Reply& call_with_resume(RegisterState& s, u64 pc, u64 target) {
    ++requested;
    Crossing(pc, target);
    if (s.x30 != pc + 4 || s.x30 == finish) throw "invalid resume";
    Match(Read(), Observe(s, target));
    if (!stop) sites.insert(pc);
    // Environment accesses belong to the opaque callback, not the subject.
    auto* observer = s.observer;
    s.observer = nullptr;
    if (target == populate_entry) {
      s.x0 = s.load_le<64>(visible + 3080, false, true) == 0;
      s.store_le<64>(visible + 3080, s.x30, false, true);
    } else if (target == take_nearest_entry) {
      s.store_le<32>(visible + 280, 0, false, true);
      s.x0 = 0;
    } else if (target == allocate_pages_entry) {
      s.x0 = calls == 0 ? visible + 512 : 0;
    } else s.x0 = target == lookup_entry ? visible + 512 : 1;
    s.store_le<64>(visible + 3072, s.x30, false, true);
    s.x1 = 41;
    s.x2 = 42;
    s.x8 = 48;
    s.x9 = 0x90000000;
    s.n = s.v = true;
    s.c = s.z = false;
    s.vectors[0].fill(0x5a5a5a5a5a5a5a5aull);
    auto& memory = trace.before.memory;
    if (std::fread(memory.data(), 1, memory.size(), input) != memory.size() ||
        !std::equal(memory.begin(), memory.end(), s.memory.begin() + visible))
      throw "callback memory mismatch";
    s.observer = observer;
    ++trace.calls;
    if (++calls != stop) {
      ++sequential;
      return reply.Publish(true, pc + 4);
    }
    if (mode == Trial::kReenter && !redirected) {
      // The callback can restore the original entry state. Reuse the same
      // guest prefix as an independent oracle for the second visit. Only
      // the environment remembers that the next identical request stops.
      if (origin == pc + 4) throw "not a redirect";
      interrupted_pc = pc;
      Start(s, origin);
      interrupted = Observe(s, 0);
      return reply.Publish(true, origin);
    }
    Interrupt(s, pc, target);
    if (mode == Trial::kRedirect) {
      // Link still looks normal. Only the actual reply reveals diversion.
      s.x30 = pc + 4;
      interrupted = Observe(s, 0);
      ended = false;
      return reply.Publish(true, pc + 8);
    }
    return reply.Publish(false, pc + 4);
  }
  void redirect(RegisterState& s, u64 pc, u64 destination) {
    if (mode == Trial::kReenter) {
      if (ended || redirected || calls || pc != interrupted_pc || destination != origin)
        throw "wrong reentry";
      Match(interrupted, Observe(s, 0));
      redirected = true;
      return;
    }
    if (mode != Trial::kRedirect || ended || calls != stop || pc != interrupted_pc ||
        destination != pc + 8) throw "wrong redirect";
    Match(interrupted, Observe(s, 0));
    ended = true;
  }
  void observe_tail_transfer(const RegisterState& s, u64 pc, u64 target) {
    if (!continuation || successor || s.x30 != finish) throw "unexpected tail handoff";
    Crossing(pc, target);
    const auto at_tail = Observe(s, target);
    tail_site = pc;
    handoff_target = target;
    Match(Read(), at_tail);
    if (trace.current != trace.events.size() || std::fgetc(input) != EOF || std::ferror(input) ||
        !(edges >> std::ws).eof() || edges.bad()) throw "unfinished first segment";
    // Switch only the oracle. No guest value may repair the host machine.
    successor.reset(std::fopen(continuation, "rb"));
    if (!successor) throw "missing next segment";
    input = successor.get();
    edges = std::ifstream(std::string(continuation) + ".edges");
    trace = AccessTrace(continuation);
    Match(Read(), at_tail);
    trace.before.memory = at_tail.memory;
    calls = 0;
  }
  void tail(RegisterState& s, u64 pc, u64 target) {
    Crossing(pc, target);
    if (target == finish || s.x30 != finish) throw "invalid tail";
    tail_site = pc;
    tail_target = target;
    Match(Read(), Observe(s, target));
    if (calls + 1 == stop) Interrupt(s, pc, target);
    ended = true;
  }
  void return_to(RegisterState& s, u64 target) {
    Crossing(std::nullopt, target);
    if (target != finish) throw "wrong return";
    const auto returned = Read();
    Match(returned, Observe(s, target));
    return_matches = returned.sp == entry_sp &&
                     std::equal(saved.begin(), saved.end(), returned.registers.begin() + 18);
    for (unsigned i = 0; i < saved_low.size(); ++i)
      return_matches &= saved_low[i] == returned.vectors[i + 8][0];
    ended = true;
  }
};
using Adapter = void (*)(RegisterState&, Environment&);
void Replay(const char* name, const char* path, u64 entry, Adapter adapter,
            const char* continuation = nullptr) {
  std::FILE* input = std::fopen(path, "rb");
  if (!input) std::abort();
  unsigned total = 0, ordinary = 0;
  auto storage = std::make_unique<RegisterState>();
  auto& s = *storage;
  std::copy(linked.begin(), linked.end(), s.memory.begin() + image);
  std::ifstream edges(std::string(path) + ".edges");
  AccessTrace trace(path);
  auto run = [&](unsigned stop, Trial mode) {
    const bool memory = mode == Trial::kMemory;
    Environment env{input, edges, trace, memory ? 0 : stop, mode};
    env.continuation = continuation;
    trace.fail = memory ? stop : 0;
    s.observer = &trace;
    try {
      env.Start(s, entry);
      try {
        adapter(s, env);
        trace.Boundary();
        if (memory || (!stop && trace.current != trace.events.size())) throw "missing memory event";
        if (mode == Trial::kThrow || mode == Trial::kFault) throw "lost abrupt completion";
      } catch (VectorDenied denial) {
        env.reply.Check();
        if (!memory || trace.current != stop || env.ended || trace.events.at(stop - 1).bytes ||
            denial.pc != trace.events.at(stop - 1).pc) throw "wrong vector denial";
        Match(trace.before, Observe(s, denial.pc));
        if (!std::equal(linked.begin(), linked.end(), s.memory.begin() + image)) throw "image write";
        return;
      } catch (MemoryFault fault) {
        env.reply.Check();
        if (!memory || trace.current != stop || env.ended ||
            fault.pc != trace.events.at(stop - 1).pc || fault.half != trace.events.at(stop - 1).half)
          throw "wrong memory interruption";
        Match(trace.before, Observe(s, fault.pc));
        if (!std::equal(linked.begin(), linked.end(), s.memory.begin() + image)) throw "image write";
        return;
      } catch (Exception e) {
        if (mode != Trial::kThrow || e.event != stop || e.pc != env.interrupted_pc)
          throw "wrong exception";
      } catch (Fault e) {
        if (mode != Trial::kFault || e.event != stop || e.target != env.interrupted_target)
          throw "wrong fault";
      }
      env.reply.Check();
      if (!env.ended) throw "missing completion";
      if (mode == Trial::kReenter && !env.redirected) throw "missing reentry";
      if (!std::equal(linked.begin(), linked.end(), s.memory.begin() + image)) throw "image write";
      if (stop) {
        if (env.calls + env.tail_target.has_value() != stop) throw "wrong event";
        Match(env.interrupted, Observe(s, 0));
      } else {
        if (std::fgetc(env.input) != EOF || std::ferror(env.input)) throw "unconsumed events";
        if (!(edges >> std::ws).eof() || edges.bad()) throw "unconsumed guest transfer";
        if (continuation) {
          if (!env.successor) throw "missing tail handoff";
          const auto writes = std::count_if(trace.events.begin(), trace.events.end(),
                                            [](const auto& event) { return event.write; });
          std::printf("handoff %s %llu %llu %u %u %zu %u %u\n", name, env.tail_site,
                      env.handoff_target, env.calls, trace.current - env.supervisors,
                      static_cast<std::size_t>(writes), env.supervisors, unsigned(env.return_matches));
          return;
        }
        ordinary = env.calls;
        total = ordinary + env.tail_target.has_value();
        std::printf("%s %u %llu %zu", name, env.calls, env.tail_target ? env.tail_site - entry + 1 : 0,
                    env.sites.size());
        for (auto site : env.sites) std::printf(" %llu", site - entry);
        std::printf(" %u", unsigned(env.return_matches));
      }
    } catch (const char* why) {
      std::fprintf(stderr, "%s after %u calls: %s\n", name, env.calls, why);
      std::exit(1);
    }
  };
  run(0, Trial::kNormal);
  if (continuation) {
    std::fclose(input);
    return;
  }
  unsigned completed = 0, redirects = 0;
  for (unsigned i = 1; i <= total; ++i) {
    run(i, Trial::kStop);
    run(i, Trial::kThrow);
    run(i, Trial::kFault);
    if (i <= ordinary) {
      run(i, Trial::kRedirect);
      run(i, Trial::kReenter);
      ++redirects;
    }
    ++completed;
  }
  unsigned writes = 0, seconds = 0, faults = 0, denials = 0;
  for (const auto& event : trace.events) {
    run(faults + denials + 1, Trial::kMemory);
    if (!event.bytes) {
      ++denials;
      continue;
    }
    ++faults;
    writes += event.write;
    seconds += event.half;
  }
  std::printf(" %u %u %u %u %u %u\n", completed, faults, writes, seconds, denials, redirects);
  std::fclose(input);
}
