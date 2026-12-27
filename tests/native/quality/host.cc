// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "contract.h"

#include <charconv>
#include <exception>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "cli_fixture.h"
#include "relocation.h"

namespace quality {
namespace {
using std::size_t;
using std::to_string;
constexpr std::size_t stack_bytes = 4096;

// Supplement the memory oracle with the integer operations emitted for
// shifted operands and condition-code producers. Never replace a translation.
constexpr char arithmetic[] = R"cpp(
#include <bit>
#include "abcd/native/product.h"
#include "abcd/native/vector.h"
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
u64 signed_multiply_high(u64 left, u64 right) {
  return abcd::native::ProductHigh(left, right, true);
}
u64 unsigned_multiply_high(u64 left, u64 right) {
  return abcd::native::ProductHigh(left, right, false);
}
template<class T> T lsl(T x, unsigned n) { return x << n; }
template<class T> T lsr(T x, unsigned n) { return x >> n; }
template<class T> T asr(T x, unsigned n) {
  return std::bit_cast<std::make_signed_t<T>>(x) >> n;
}
template<class T> T ror(T x, unsigned n) { return std::rotr(x, int(n)); }
template<class T> T asr_masked(T x, T n) { return asr(x, n % (8 * sizeof(T))); }
template<class T> T ror_masked(T x, T n) { return ror(x, n % (8 * sizeof(T))); }
template<class T> T add_carry_flags(RegisterState& s, T a, T b, bool carry) {
  const T sum = a + b, value = sum + T(carry);
  constexpr unsigned sign = 8 * sizeof(T) - 1;
  s.n = value >> sign;
  s.z = value == 0;
  s.c = sum < a || value < sum;
  s.v = (~(a ^ b) & (a ^ value)) >> sign;
  return value;
}
template<class T> void add_flags(RegisterState& s, T a, T b) {
  add_carry_flags(s, a, b, false);
}
template<class T> void sub_flags(RegisterState& s, T a, T b) {
  add_carry_flags(s, a, T(~b), true);
}
template<class T> void logical_flags(RegisterState& s, T value) {
  s.n = value >> (8 * sizeof(T) - 1);
  s.z = value == 0;
  s.c = s.v = false;
}
void set_nzcv(RegisterState& s, unsigned value) {
  s.n = value & 8; s.z = value & 4; s.c = value & 2; s.v = value & 1;
}
)cpp";

// The caller supplies a binary stream of (batch slot, x0, x1, x2, buffer).
// Keep trial data out of the compilation unit so ccache can reuse the driver.
constexpr char driver[] = R"cpp(
u64 unpack(const unsigned char* bytes) {
  u64 value = 0;
  for (unsigned i = 0; i < 8; ++i) value |= u64(bytes[i]) << (8 * i);
  return value;
}
template<class State>
bool preserved(const State& s, const State& initial) {
#define CHECK_SAVED(reg) if constexpr (requires { s.reg; }) if (s.reg != initial.reg) { \
  std::fprintf(stderr, "changed " #reg); return false; }
  CHECK_SAVED(x19)
  CHECK_SAVED(x20)
  CHECK_SAVED(x21)
  CHECK_SAVED(x22)
  CHECK_SAVED(x23)
  CHECK_SAVED(x24)
  CHECK_SAVED(x25)
  CHECK_SAVED(x26)
  CHECK_SAVED(x27)
  CHECK_SAVED(x28)
  CHECK_SAVED(x29)
#undef CHECK_SAVED
  for (unsigned i = 8; i <= 15; ++i)
    if (s.vectors[i][0] != initial.vectors[i][0]) {
      std::fprintf(stderr, "changed d%u", i);
      return false;
    }
  return true;
}
int main() {
#ifdef _WIN32
  if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 10;
#endif
  auto* input = std::fopen("quality-host.bin", "rb");
  if (!input) return 11;
  unsigned char row[48 + buffer_bytes];
  while (auto count = std::fread(row, 1, sizeof(row), input)) {
    if (count != sizeof(row)) return 12;
    const auto slot = unpack(row);
    if (slot >= sizeof(entries) / sizeof(entries[0])) return 12;
    RegisterState s{};
    s.x0 = unpack(row + 8);
    s.x1 = unpack(row + 16);
    s.x2 = unpack(row + 24);
    s.x3 = unpack(row + 32);
    s.x4 = unpack(row + 40);
    // Nested frames grow down below the caller's observable buffer.
    s.sp = s.memory.size() - buffer_bytes;
    auto* buffer = s.memory.data() + s.sp;
    for (unsigned i = 0; i < buffer_bytes; ++i) buffer[i] = row[48 + i];
    for (unsigned i = 8; i <= 15; ++i) s.vectors[i][0] = i;
    const auto initial = s;
    try {
      entries[slot](s);
    } catch (...) {
      std::fputs("translated function threw", stderr);
      return 13;
    }
    if (s.sp != initial.sp) { std::fputs("changed sp", stderr); return 14; }
    if (!preserved(s, initial)) return 15;
    unsigned char result[8];
    for (unsigned i = 0; i < 8; ++i) result[i] = static_cast<unsigned char>(s.x0 >> (8 * i));
    if (std::fwrite(result, 1, 8, stdout) != 8 ||
        std::fwrite(buffer, 1, buffer_bytes, stdout) != buffer_bytes) return 16;
  }
  return std::ferror(input) || std::fflush(stdout) ? 17 : 0;
}
)cpp";

using Batch = std::span<const Translation>;

// Failed batches may split a caller from its callee. Keep the transitive
// closure of actual backend definitions, without running the dependencies'
// own trials or substituting an implementation for a missing function.
void WriteSource(const string& runtime, Batch all, Batch batch, size_t bytes) {
  std::vector<const Translation*> definitions;
  for (const auto& item : batch) definitions.push_back(&item);
  if (batch.size() != all.size()) {
    std::unordered_map<unsigned, const Translation*> remaining;
    for (const auto& item : all) remaining.emplace(item.index, &item);
    for (const auto& item : batch) remaining.erase(item.index);
    for (size_t i = 0; i < definitions.size(); ++i) {
      const auto& text = definitions[i]->text;
      for (std::string_view prefix : {"function_", "scalar_", "compute_", "read_", "write_", "effect_"}) {
        size_t pos = 0;
        while ((pos = text.find(prefix, pos)) != string::npos) {
          pos += prefix.size();
          unsigned index;
          const auto end = text.data() + text.size();
          const auto [next, error] = std::from_chars(text.data() + pos, end, index);
          if (error != std::errc{} || next == end || *next != '(') continue;
          if (auto found = remaining.find(index); found != remaining.end()) {
            definitions.push_back(found->second);
            remaining.erase(found);
          }
        }
      }
    }
  }
  std::ofstream out;
  out.exceptions(std::ios::failbit | std::ios::badbit);
  out.open("quality-host.cc", std::ios::binary);
  out << "#define ABCD_TEST_MEMORY_BYTES " << stack_bytes + bytes
      << "\nconstexpr unsigned buffer_bytes = " << bytes << ";\n" << runtime;
  for (auto* item : definitions)
    out << "void function_" << item->index << "(RegisterState&);\n";
  for (auto* item : definitions)
    out << "#line 1 \"function_" << item->index << ".cc\"\n" << item->text << '\n';
  out << "#line 1 \"driver.cc\"\nProcedure entries[] = {\n";
  for (const auto& item : batch) out << "function_" << item.index << ",\n";
  out << "};\n" << driver;
  out.close();
}

string Run(const std::vector<string>& command) {
  auto result = cli_fixture::RunSeparate(command, "quality-host");
  if (result.status) {
    // Executable stdout may already contain binary records, never diagnostics.
    const auto& detail = result.error.empty() && command.size() > 1 ? result.output : result.error;
    throw std::runtime_error("status " + to_string(result.status) + ": " + detail.substr(0, 768));
  }
  return std::move(result.output);
}
}  // namespace

string HostRuntime(const std::filesystem::path& state) {
  return cli_fixture::Read(state) + '\n' + arithmetic;
}

template<class T>
std::vector<Execution> RunHost(std::span<const T> trials, Batch translations,
                            const string& compiler, const std::filesystem::path& include_dir,
                            const std::filesystem::path& state) {
  std::vector<Execution> results(translations.size());
  if (translations.empty()) return results;
  const auto runtime = HostRuntime(state);
  const auto path = include_dir.u8string();
  const string include(path.begin(), path.end());
  constexpr auto record_size = T::record_bytes;
  std::unordered_map<string, std::vector<const T*>> rows;
  for (const auto& trial : trials) rows[trial.symbol].push_back(&trial);

  // On a runtime failure reuse the linked image. A compile or link failure
  // instead needs smaller source sets, including their real callees.
  auto evaluate = [&](auto&& self, size_t first, size_t count, size_t image_start) -> void {
    const auto batch = translations.subspan(first, count);
    bool linked = image_start != std::dynamic_extent;
    string stage = "source";
    try {
      if (!linked) {
        WriteSource(runtime, translations, batch, std::tuple_size_v<decltype(T::memory)>);
        stage = "compile";
        Run({"ccache", compiler, "-std=c++20", "-I", include, "-c", "quality-host.cc",
             "-o", "quality-host.o"});
        stage = "link";
        Run({compiler, "quality-host.o", "-o", "quality-host.exe"});
        image_start = first;
        linked = true;
      }
      stage = "input";
      std::ofstream input;
      input.exceptions(std::ios::failbit | std::ios::badbit);
      input.open("quality-host.bin", std::ios::binary);
      size_t expected = 0;
      auto write_word = [&](std::uint64_t word) {
        for (unsigned shift = 0; shift < 64; shift += 8)
          input.put(static_cast<char>(word >> shift));
      };
      for (size_t i = first; i < first + count; ++i) {
        for (const auto* trial : rows[translations[i].symbol]) {
          write_word(i - image_start);
          auto arguments = trial->arguments;
          if (trial->pointer) arguments[0] = stack_bytes;
          if (trial->buffer_offsets[0] || trial->buffer_offsets[1]) {
            relocation::Validate(*trial);
            for (unsigned j = 0; j < trial->buffer_offsets.size(); ++j)
              if (auto offset = trial->buffer_offsets[j]) arguments[j + 1] = stack_bytes + *offset;
          }
          for (auto argument : arguments) write_word(argument);
          for (auto argument : trial->trailing) write_word(argument);
          if (trial->relocations.empty()) {
            input.write(reinterpret_cast<const char*>(trial->memory.data()), trial->memory.size());
          } else {
            const auto memory = relocation::HostMemory(*trial, stack_bytes);
            input.write(reinterpret_cast<const char*>(memory.data()), memory.size());
          }
          expected += record_size;
        }
      }
      input.close();
      stage = "execute";
      const auto output = Run({"./quality-host.exe"});
      if (output.size() != expected)
        throw std::runtime_error("expected " + to_string(expected) + " bytes, got " +
                                 to_string(output.size()));
      size_t offset = 0;
      for (size_t i = first; i < first + count; ++i) {
        const auto& selected = rows.at(translations[i].symbol);
        const auto bytes = selected.size() * record_size;
        results[i] = relocation::HostResult(selected, output.substr(offset, bytes), stack_bytes);
        offset += bytes;
      }
    } catch (const std::exception& error) {
      if (count == 1) {
        results[first] = {linked, false, {}, stage + ": " + error.what()};
        return;
      }
      const auto left = count / 2;
      self(self, first, left, image_start);
      self(self, first + left, count - left, image_start);
    }
  };
  evaluate(evaluate, 0, translations.size(), std::dynamic_extent);
  return results;
}
std::vector<Execution> Host(std::span<const Trial> trials, Batch translations,
                            const string& compiler, const std::filesystem::path& include,
                            const std::filesystem::path& state) {
  return RunHost(trials, translations, compiler, include, state);
}
std::vector<Execution> Host(std::span<const ContextTrial> trials, Batch translations,
                            const string& compiler, const std::filesystem::path& include,
                            const std::filesystem::path& state) {
  return RunHost(trials, translations, compiler, include, state);
}
}  // namespace quality
