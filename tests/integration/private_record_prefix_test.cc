// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "cli_fixture.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <regex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace std::string_literals;
using cli_fixture::Read;
using cli_fixture::Require;
using cli_fixture::RunChecked;
using std::string;
using Json = nlohmann::json;
using Strings = std::vector<string>;
using Cases = std::vector<std::pair<string, string>>;

const string kPrefix = R"js(class Visible {
  value = 2;
  read(a) { return a + this.value; }
}
export const prior = new Visible().read(4);
)js";
const string kHidden = R"js(class Hidden {
  #secret = 7;
  read() { return this.#secret; }
}
)js";
const string kPartial = "\nexport class OtherScope { static #f() { return 1; } static call() { return this.#f(); } }\n";
const string kHeader = "// Recovered Ark class member bodies\n";
const string kSignatures = "Recovered private method signatures";
const string kFields = R"(^  #field.*;$)";
const string kHelper = R"(^// (function invokeWithReceiver.*)$)";
const string kMethod = R"(^(#method[0-9]+)\(arg0\))";
const string kPrivateRead("\xd8\0\0\0\0\0", 6);

string Replace(string text, const string& from, const string& to, size_t count = 1) {
  size_t found = 0;
  for (auto pos = text.find(from); pos != string::npos; pos = text.find(from, pos + to.size())) {
    text.replace(pos, from.size(), to);
    ++found;
  }
  Require(found == count, "unexpected replacement count for " + from);
  return text;
}

bool Has(const string& text, const string& token) {
  return text.find(token) != string::npos;
}

Strings Lines(const string& text) {
  Strings lines;
  std::istringstream input(text);
  for (string line; std::getline(input, line);) {
    if (line.ends_with('\r')) line.pop_back();
    lines.push_back(line);
  }
  return lines;
}

Strings Words(const string& line) {
  std::istringstream input(line);
  return {std::istream_iterator<string>(input), std::istream_iterator<string>()};
}

string Join(const Strings& lines, const string& separator = "\n") {
  string result;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (i) result += separator;
    result += lines[i];
  }
  return result;
}

string Only(const Strings& values) {
  Require(values.size() == 1, "expected exactly one item: " + Join(values));
  return values.front();
}

Strings Matches(const string& text, const string& pattern, int group = 1) {
  const std::regex re(pattern, std::regex_constants::ECMAScript | std::regex_constants::multiline);
  Strings result;
  for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it)
    result.push_back(it->str(group));
  return result;
}

string Body(const string& text, bool keep_plain = false, bool require_header = true) {
  auto pos = text.find(kHeader);
  Require(!require_header || pos != string::npos, text);
  Strings body;
  for (const auto& line : Lines(text.substr(pos == string::npos ? 0 : pos + kHeader.size()))) {
    if (line.starts_with("// ")) body.push_back(line.substr(3));
    else if (keep_plain) body.push_back(line);
  }
  return Join(body);
}

string Write(const string& path, const string& contents) {
  std::ofstream out(path, std::ios::binary);
  out << contents;
  out.close();
  Require(out.good(), "cannot write " + path);
  return fs::absolute(path).string();
}

string Image(const string& stem, string bytes) {
  Require(bytes.size() >= 12, stem);
  const auto checksum = adler32_z(1, reinterpret_cast<const Bytef*>(bytes.data() + 12), bytes.size() - 12);
  for (int i = 0; i < 4; ++i) bytes[8 + i] = static_cast<char>((checksum >> (8 * i)) & 255);
  return Write(stem + ".abc", bytes);
}

string LexicalLoad(int slot) {
  Require(slot >= 0 && slot < 16, "invalid lexical slot");
  return string{char(0x3c), char(slot << 4)} + string(4, char(0xd5));
}

struct Output {
  string path;
  Json records;

  Json One(const string& name = "", const Json& entity = nullptr) const {
    Json result;
    for (const auto& row : records) {
      if (!entity.is_null() ? row.at("entity") != entity :
          !name.empty() ? fs::path(row.value("planned_source", "")).stem() != name :
                          row.at("source_status") == 2) continue;
      Require(result.is_null(), "duplicate record in " + path);
      result = row;
    }
    Require(!result.is_null(), "missing record in " + path);
    return result;
  }

  string File(const Json& row, const string& key = "source") const {
    return (fs::path(path) / row.at(key).get<string>()).string();
  }

  string Fragment() const {
    Require(!records.empty(), path);
    return Join(Lines(Read(File(records.back(), "incomplete_source")))) + "\n";
  }

  string Restored(const Json& row, bool projected = false) const {
    return Write(path + "-restored.mjs", Read(File(row, projected ? "approximate_source" : "source")));
  }

  string Entry(const string& metadata = "", bool writer = false) const {
    Strings entries;
    auto scan = [&](const fs::path& file) {
      const auto data = Json::parse(Read(file));
      for (const auto& method : data.at("methods")) {
        const auto name = method.at("encoded_name").get<string>();
        if (writer ? name.ends_with("#writer") : name == "func_main_0")
          entries.push_back(method.at("entity").is_string() ? method.at("entity").get<string>() : method.at("entity").dump());
      }
    };
    if (!metadata.empty()) scan(metadata);
    else for (const auto& item : fs::directory_iterator(fs::path(path) / "records"))
      if (item.path().string().ends_with(".record.json")) scan(item.path());
    return Only(entries);
  }
};

enum class Format { Define, Api18, Capture };

struct Suite {
  string exporter, probe, compiler, node, disassembler;

  string Compile(const string& source, const string& stem, int level,
                 Format format = Format::Define, const string& record = "") const {
    const auto abc = fs::absolute(stem + ".abc").string();
    Strings args{compiler, "--merge-abc", "--module"};
    if (format == Format::Api18) args.insert(args.end(), {"--extension=js", "--target-api-version=18"});
    if (format == Format::Define) args.push_back("--use-define-semantic");
    args.push_back("--opt-level=" + std::to_string(level));
    if (!record.empty()) args.push_back("--record-name=" + record);
    args.insert(args.end(), {"--output=" + fs::relative(abc).generic_string(), fs::relative(source).generic_string()});
    RunChecked(args, 30s);
    return abc;
  }

  Output Export(const string& abc, bool allow_failure = false) const {
    const auto path = fs::path(abc).replace_extension().string();
    const Strings args{exporter, abc, path, "--debug-artifacts", "--workers", "8"};
    try {
      RunChecked(args, 30s);
    } catch (const std::runtime_error& error) {
      // The user-catch fixture permits a nonzero exit, never a launch failure or timeout.
      if (!allow_failure || !string(error.what()).starts_with(exporter + " unexpected process status ")) throw;
    }
    return {path, Json::parse(Read(fs::path(path) / "manifest.json")).at("records")};
  }

  string Probe(const string& abc, const string& entry, const string& mode) const {
    auto output = RunChecked({probe, abc, entry, mode}, 30s);
    std::erase(output, '\r');
    return output;
  }

  string Node(const string& script, const Strings& args = {}) const {
    Strings command{node, "--input-type=module", "-e", script};
    command.insert(command.end(), args.begin(), args.end());
    return RunChecked(command, args.empty() ? 10s : 20s);
  }

  Json Trace(const string& script, const Strings& args) const {
    return Json::parse(Node(script, args));
  }

  void Prefix(const string& file) const {
    const Json expected{{"prior", 6}, {"keys", Json::array({"prior"})}};
    Require(Trace(R"js(import {pathToFileURL} from 'node:url';
const module = await import(pathToFileURL(process.argv[1]));
console.log(JSON.stringify({prior: module.prior, keys: Object.keys(module)}));
)js", {file}) == expected, file);
  }

  template<class Check>
  void Fragments(const string& name, const string& source, Check check) const {
    const auto original = Write(name + ".js", source + kPartial);
    for (int level : {0, 1, 2}) {
      const auto abc = Compile(original, name + "-" + std::to_string(level), level, Format::Api18);
      check(Export(abc).Fragment(), abc, level);
    }
  }

  string Mutate(const string& abc, const string& suffix, const string& from,
                const string& to, size_t count = 1) const {
    const auto stem = fs::path(abc).stem().string() + "-" + suffix;
    return Export(Image(stem, Replace(Read(abc), from, to, count))).Fragment();
  }

  void Signatures() const;
  void Calls() const;
  void Modules() const;
  void Closures() const;
  void Installations() const;
  void Initializers() const;
  void Fields() const;
  void Arguments() const;
  void Constructors() const;
  void Creators() const;
  void Reused() const;
  void Classes() const;
  void Compare(const string& original, const string& restored, const string& name) const;
};

void Suite::Signatures() const {
  struct Case { string name, members, expression; };
  const Case cases[] = {
      {"transform", "#scale(n) { return n * 3; }", "this.#scale(x)"},
      {"forward", "#bias = 4; #add(n) { return this.#bias + n; }", "this.#add(x)"},
      {"global_read", "#magnitude(n) { return Math.abs(n); }", "this.#magnitude(x)"},
      {"global_field", "#limit = 3; #cap(n) { return Math.min(this.#limit, n); }", "this.#cap(x)"},
      {"computed", "#offset = Math.max(2, 7); #shift(n) { return n - this.#offset; }", "this.#shift(x)"},
      {"combine", "static #sum(a,b) { return a + b; } #next(n) { return n + 1; }",
       "Unit.#sum(x, this.#next(x))"},
  };
  for (const auto& [name, members, expression] : cases) {
    const auto source = "export class Unit { " + members + " apply(x) { return " + expression + "; } }";
    Fragments(name, source, [&](const string& text, const string& abc, int) {
      const bool combine = name == "combine";
      if (!combine)
        Require(Has(text, "Recovered class signatures for Unit") && Has(text, "apply(arg0);"), text);
      const string pattern = R"(  (static )?#method([0-9]+)\(([^)]*)\);)";
      const auto slots = Matches(text, pattern, 2);
      const auto args = Matches(text, pattern, 3);
      Require(args == (combine ? Strings{"arg0", "arg0, arg1"} : Strings{"arg0"}), text);
      Require(std::set<string>(slots.begin(), slots.end()).size() == args.size(), text);
      Require(Matches(text, pattern) == (combine ? Strings{"", "static "} : Strings{""}), text);
      const auto body = Body(text, true);
      const auto key = "#method" + slots.at(0);
      Require(Has(body, key + "(arg0)"), text);
      auto fields = Join(Matches(text, kFields, 0));
      if (name == "computed") {
        Require(fields.empty() && Has(body, "this.#field0"), text);
        fields = "#field0 = Math.max(2, 7);";
      }
      auto call = "this." + key + "(x)";
      if (combine) {
        const auto other = "#method" + slots.at(1);
        Require(Has(body, "static " + other + "(arg0, arg1)"), text);
        call = "Unit." + other + "(x, " + call + ")";
      }
      string shell = "class Unit { " + fields + "\n" + body;
      if (name == "forward" || name == "global_field") Require(Has(body, "apply(arg0) {"), text);
      else shell += "\napply(x) { return " + call + "; }";
      const string observe = "\nconsole.log(JSON.stringify([-5, 0, 6].map(x => new Unit().apply(x))))";
      Require(Node(source + kPartial + observe) == Node(shell + " }" + observe), text);
      if (name == "global_read") {
        const auto changed = Mutate(abc, "shadowed", "Math", "Unit");
        Require(Has(changed, kSignatures) && !Has(changed, kHeader), changed);
      }
      if (name == "forward") {
        const auto changed = Mutate(abc, "observed", kPrivateRead, LexicalLoad(0));
        Require(!Has(changed, "Recovered Ark class member bodies") && !Has(changed, kSignatures) &&
                !Has(changed, "Recovered class signatures"), changed);
      }
    });
  }
}

void Suite::Calls() const {
  const string observe = R"js(
const owner = new Unit();
const peer = new Unit();
peer.seed(8);
for (const receiver of [peer, {}]) {
  for (const fail of [false, true]) {
    const trace = [];
    Object.defineProperty(receiver, "value", {configurable: true, get() {
      trace.push("arg");
      if (fail) throw RangeError();
      return 5;
    }});
    try {
      const result = owner.run(receiver);
      trace.push(result instanceof Promise);
      trace.push(await result);
    } catch (e) { trace.push(e.name); }
    console.log(JSON.stringify(trace));
  }
}
)js";
  const Strings expressions{
      "this.#calc(x.value)", "x.#calc(x.value)", "this.#calc(x.value, x.value, x.value, x.value)",
      "(0, this.#calc)(x.value)", "this.#calc.call(x, x.value)", "await this.#calc(x.value)",
      "x.#calc(await x.value)", "await this.#calc(await x.value)", "this.#calc((() => x.value)())",
      "await this.#calc((() => x.value)())"};
  for (size_t i = 0; i < expressions.size(); ++i) {
    const auto& expr = expressions[i];
    auto source = Replace(R"js(export class Unit {
  #n = 1;
  seed(n) { this.#n = n; }
  #calc(n) { return this.#n + n; }
  {prefix}#read(x) { return {expression}; }
  run(x) { return this.#read(x); }
})js", "{prefix}", Has(expr, "await") ? "async " : "");
    source = Replace(source, "{expression}", expr);
    const auto expected = Node(source + observe);
    Fragments("private_call" + std::to_string(i), source, [&](const string& text, const string& abc, int) {
      const auto helper = Matches(text, kHelper);
      const auto body = Body(text);
      const auto keys = Matches(body, R"(^(?:async )?(#method[0-9]+)\(arg0\) \{)");
      Require(keys.size() == 2 && Has(body, "." + keys[0]), text);
      const auto shell = Replace(R"js(
class Unit {
  {declarations}
  {body}
})js", "{declarations}", Join(Matches(text, kFields, 0)));
      Require(Node(Join(helper, "") + Replace(shell, "{body}", body) + observe) == expected, text);
      Require(helper.empty(), text);
      if (!i) {
        const auto changed = Mutate(abc, "unchecked", "\xd8\0\0\0\3\0\x3c\x10"s,
                                    string(6, char(0xd5)) + "\x3c\x10");
        Require(Has(changed, "// " + keys[0] + "(arg0)") && !Has(changed, "// " + keys[1] + "(arg0)"), changed);
      }
    });
  }

  const string receiver = R"js(
for (const failure of ["none", "lookup", "call"]) {
  const log = [];
  const unit = new Unit();
  const sink = { get take() {
    log.push(["read", unit.count()]);
    if (failure === "lookup") throw Error(failure);
    return function(...args) {
      log.push(["call", this === sink, unit.count(), ...args]);
      if (failure === "call") throw Error(failure);
      return 23;
    };
  }};
  try { log.push(unit.run(sink, 9)); } catch (e) { log.push(e.message); }
  console.log(JSON.stringify([log, unit.count()]));
}
)js";
  const Strings args{"this.#index++", "x, this.#index++", "x"};
  for (size_t i = 0; i < args.size(); ++i) {
    const auto name = "receiver" + std::to_string(i);
    const auto source = Replace(R"js(export class Unit {
  #sink = null;
  #index = 1;
  #put(x) { return this.#sink.take({args}); }
  count() { return this.#index; }
  run(sink, x) { this.#sink = sink; return this.#put(x); }
})js", "{args}", args[i]);
    const auto original = Write(name + ".js", source);
    const auto expected = Node(source + receiver);
    const bool projected = args[i] != "x";
    Fragments("partial_" + name, source, [&](const string& text, const string&, int level) {
      const auto out = Export(Compile(original, name + "-" + std::to_string(level), level, Format::Api18));
      Require(!out.records.empty(), name);
      const auto& row = out.records.back();
      Require(row.at("source_status") == (projected ? 5 : 0), row.dump());
      const auto native = Read(out.File(row, projected ? "approximate_source" : "source"));
      Require(Has(native, "APPROXIMATE: saved receiver") == projected && Node(native + receiver) == expected, native);
      const auto helper = Matches(text, kHelper);
      Require(helper.size() == size_t(projected) && !helper.empty() == Has(text, "APPROXIMATE: saved receiver"), text);
      const auto body = Body(text, true);
      Only(Matches(body, kMethod));
      const auto shell = Replace(R"js(
class Unit {
  {declarations}
  {body}
})js", "{declarations}", Join(Matches(text, kFields, 0)));
      Require(Node(Join(helper, "") + Replace(shell, "{body}", body) + receiver) == expected, text);
    });
  }
}

void Suite::Modules() const {
  const string members = R"js(export class Meter {
  #base = 1;
  #convert(n) { return this.#base + scale * n; }
  run(x) { return this.#convert(x); }
}
)js";
  const string local = "export let scale = 3;\n";
  const string external = "import { size as scale } from \"./units\";\n";
  for (const auto& [name, source] : Cases{{"local_read", local + members}, {"late_read", members + local},
                                         {"import_read", external + members}}) {
    Fragments(name, source, [&](const string& text, const string& abc, int) {
      Require(Has(text, "return this.#field0 + scale * arg0;"), text);
      const auto body = Body(text);
      const auto key = Only(Matches(body, kMethod));
      if (name == "import_read") {
        Require(Has(text, external.substr(0, external.size() - 1)), text);
        const auto changed = Mutate(abc, "missing", "\x7e\0"s, "\x7e\1"s);
        Require(Has(changed, kSignatures) && !Has(changed, "// " + key + "(arg0) {") &&
                Has(changed, "// run(arg0) {"), changed);
      } else {
        const string observe = "const m = new Meter(); console.log(m.run(2)); scale = 5; console.log(m.run(2));";
        const auto shell = "class Meter { #field0 = 1; " + body + " }";
        const auto restored = name == "late_read" ? shell + local : local + shell;
        for (const auto& program : {source, restored})
          Require(Lines(Node(program + observe)) == Strings{"7", "11"}, text);
      }
    });
  }
  const string methods = R"js(export class Meter {
  #base = 1;
  constructor(x) { this.#base = x * scale; }
  #add(n) { return this.#base + n; }
  read(x) { return this.#add(scale * x); }
  make(x) { const n = this.#base; return () => n + x; }
}
)js";
  const string binding = "export let scale = 2;\n";
  for (const auto& [name, prefix] : Cases{{"local", binding}, {"external", "import { scale } from \"./other\";\n"}}) {
    Fragments("member_" + name, prefix + methods, [&](const string& text, const string& abc, int) {
      const auto body = Body(text);
      Require(Has(body, "constructor(arg0) {") && Has(body, "make(arg0) {") && Has(body, "read(arg0) {"), text);
      if (name == "external") {
        Require(Has(text, prefix.substr(0, prefix.size() - 1)), text);
        const auto changed = Mutate(abc, "missing", "\x7e\0"s, "\x7e\1"s, 2);
        Require(Has(changed, "// make(arg0) {") && !Has(changed, "// constructor(arg0) {") &&
                !Has(changed, "// read(arg0) {"), changed);
      }
      for (const auto& program : {methods, "class Meter { #field0 = 1; " + body + " }"})
        Require(Lines(Node(binding + program + R"js(
const m = new Meter(3);
const fn = m.make(1);
console.log(m.read(4));
scale = 3;
console.log(m.read(4), fn());
)js")) == Strings{"14", "18 7"}, text);
    });
  }
}

void Suite::Closures() const {
  const string scale = "const scale = globalThis.scale;";
  const Cases captures{
      {"outer_value", scale}, {"outer_namespace", "import * as scale from \"./ref\";"},
      {"async_outer", scale}, {"async_copy", scale}, {"async_write", "let scale = globalThis.scale;"},
      {"outer_join", "let scale; if (globalThis.flag) scale = globalThis.a; else scale = globalThis.b;"}};
  for (const auto& [name, prefix] : captures) {
    string method = "  #shift(n) { return n + scale.value; }";
    if (name == "async_outer") method = "  async #shift(n) { return await n + scale.value; }";
    if (name == "async_copy") method = "  async #shift(n) { const r = await n; const s = scale; return r + s.value; }";
    if (name == "async_write") method = "  async #shift(n) { scale = await n; return scale.value; }";
    const auto source = prefix + R"js(
export class Gauge {
)js" + method + R"js(
  run(x) { return this.#shift(x); }
}
)js";
    Fragments(name, source, [&](const string& text, const string&, int) {
      Require(Has(text, kSignatures), text);
      if (name == "outer_join" || name == "async_write") {
        Require(!Has(text, "Recovered Ark class member bodies"), text);
        return;
      }
      const auto binding = Only(Matches(text, R"(source binding (\w+)\))"));
      const auto declaration = "let " + binding + " = " + (name == "outer_namespace" ? "scale;" : "globalThis.scale;");
      Require(Has(text, declaration), text);
      if (name == "async_outer" || name == "async_copy") {
        const auto body = Body(text, false, false);
        const auto key = Only(Matches(body, R"(^async (#method[0-9]+)\()"));
        Require(Has(body, "await arg0") && Has(body, binding), text);
        const auto shell = declaration + " class Gauge { " + body + " run(n) { return this." + key + "(n); } }";
        for (const auto& program : {source + kPartial, shell})
          Require(Lines(Node("globalThis.scale = {value: 2};\n" + program + R"js(
const g = new Gauge();
const pending = g.run(3);
globalThis.scale.value = 8;
console.log(await pending);
try { await g.run(Promise.reject(new RangeError())); } catch (error) { console.log(error.name); }
)js")) == Strings{"11", "RangeError"}, text);
      } else {
        Require(Has(text, "return arg0 + " + binding + ".value;") &&
                std::regex_search(text, std::regex(R"(// #method[0-9]+\(arg0\) \{)")), text);
      }
    });
  }

  const Cases children{
      {"copy", "const n = this.#n; return () => n + x;"},
      {"alias", "const n = this.#n; const f = () => x + n; return f;"},
      {"write", "let n; const put = () => { n = x; }; put(); this.#n = n; return n;"},
      {"nested", "return () => this.#n + x;"},
      {"deeper", "return () => { const n = x + 1; return () => this.#n + n; };"}};
  for (const auto& [name, statements] : children) {
    const auto source = Replace(R"js(export class Box {
  #n = 4;
  #apply(x) { {statements} }
  run(x) { return this.#apply(x); }
  read() { return this.#n; }
})js", "{statements}", statements);
    Fragments("child_" + name, source, [&](const string& text, const string& abc, int level) {
      const auto body = Body(text);
      const auto key = Only(Matches(body, R"(^(#method[0-9]+)\()"));
      const string observe = R"js(
const box = new Box();
const first = box.run(5);
const second = box.run(8);
const read = v => typeof v === "function" ? read(v()) : v;
console.log(JSON.stringify([read(first), read(second), box.read()]));
)js";
      Require(Node(Replace(R"js(class Box {
  #field0 = 4;
  {body}
})js", "{body}", body) + observe) == Node(source + kPartial + observe), text);
      if (name == "nested" && !level) {
        const auto changed = Mutate(abc, "depth", "\xd8\0\1\0\0\0"s, "\xd8\0\2\0\0\0"s);
        Require(Has(changed, kSignatures) && !Has(changed, "// " + key + "(arg0) {") &&
                Has(changed, "// read() {"), changed);
      }
    });
  }

  const Strings values{"", "a\"b\\c\n\xe9\x9b\xaa\xf0\x9f\x93\x90*/end*/"};
  for (size_t i = 0; i < values.size(); ++i) {
    const auto source = Replace(R"js(export class Item {
  #pending;
  #label = {literal};
  #other = {literal};
  #pair() { return [this.#pending, this.#label, this.#other]; }
  read() { return this.#pair(); }
})js", "{literal}", Json(values[i]).dump(), 2);
    Fragments("field_text" + std::to_string(i), source, [&](const string& text, const string&, int) {
      const auto declarations = Matches(text, kFields, 0);
      Require(declarations.size() == 3 && declarations.front() == "  #field0;", text);
      for (const auto& line : declarations) Require(!Has(line, "*/"), text);
      RunChecked({node, "--check", Write("fragment.mjs", text)}, 10s);
      const auto shell = "class Item {\n" + Join(declarations) + R"js(
  read() { return [this.#field0, this.#field1, this.#field2]; }
})js";
      for (const auto& program : {source + kPartial, shell})
        Require(Json::parse(Node(program + "\nconsole.log(JSON.stringify(new Item().read()));")) ==
                Json::array({nullptr, values[i], values[i]}), text);
    });
  }
}

void Suite::Installations() const {
  const auto capture = Write("capture.mjs", R"js(export function writer() {
  let outer = 2;
  class Writer {
    #set() { outer = 3; return outer; }
    call() { return this.#set(); }
  }
  return new Writer();
}
)js");
  const auto two = Write("two_private_classes.mjs", kPrefix + kHidden + R"js(
class Other {
  #second = 11;
  read() { return this.#second; }
}
export { Hidden, Other };
)js");
  for (int level : {0, 1, 2}) {
    const auto suffix = "-" + std::to_string(level);
    const auto abc = Compile(capture, "capture" + suffix, level, Format::Capture, "capture");
    const auto writer = Export(abc).Entry("", true);
    auto slots = [&](const string& file) {
      auto words = Words(Only(Lines(Probe(file, writer, "private-captures"))));
      Require(!words.empty(), file);
      words.erase(words.begin());
      return words;
    };
    Require(slots(abc) == Strings{"0", "1", "2"}, abc);
    const auto changed = Image("capture-private-write" + suffix,
                               Replace(Read(abc), "\x3d\1\x3c\1"s, "\x3d\0\x3c\1"s));
    Require(slots(changed) == Strings{"1", "2"}, changed);
    const auto pair = Compile(two, "two-private-classes" + suffix, level, Format::Define, "two_private_classes");
    const auto witness = Probe(pair, Export(pair).Entry(), "private-installation-values");
    Require(witness.ends_with("; 2 private installations in the full entry\n"), witness);
  }
  const Strings calls{"this.#add(x)", "this.#add(x) + this.#add(x)", "() => this.#add(x)",
                      "() => () => this.#add(x)", "() => this.#add(this.#n)", "this.#add(x * 2)"};
  for (size_t i = 0; i < calls.size(); ++i) {
    const bool chained = i == 5;
    const auto members = chained ? "#inc(x) { return x + 1; } #add(x) { return this.#n + this.#inc(x); }"
                                 : "#add(x) { return this.#n + x; }";
    const auto source = Replace(Replace(R"js(export class Counter {
  #n = 2;
  {members}
  run(x) { return {call}; }
})js", "{members}", members), "{call}", calls[i]);
    const auto name = "method_install" + std::to_string(i);
    const auto original = Write(name + ".js", source);
    for (int level : {0, 1, 2}) {
      const auto stem = name + "-" + std::to_string(level);
      const auto abc = Compile(original, stem, level, Format::Api18);
      const auto out = Export(abc);
      const auto entry = out.Entry();
      const auto witness = Probe(abc, entry, "private-installation-values");
      Require(witness.ends_with("; 1 private installations in the full entry\n"), witness);
      Require(!out.records.empty(), abc);
      const auto& row = out.records.back();
      Require(row.at("source_status") == 0 && row.at("source_language") == "arkts", row.dump());
      const auto restored = Read(out.File(row));
      Require(Has(restored, "run(arg0) {") && Has(restored, "this.#method"), restored);
      const auto native = Probe(abc, entry, "private-field-class");
      const string observe = R"js(
const result = new Counter().run(5);
const read = value => typeof value === "function" ? [read(value()), read(value())] : value;
console.log(read(result));
)js";
      const auto expected = Node(source + observe);
      Require(Node(restored + observe) == expected, restored);
      Require(Node("const Counter = " + native + ";" + observe) == expected, native);
      if (level || chained) continue;
      const int depth = i >= 2;
      const string check{char(0xd8), 0, char(depth), 0, 2, 0, 0x3c, char(0x10 + depth)};
      for (const auto& [label, replacement] : Cases{{"raw", string(6, char(0xd5))},
                                                   {"field", check.substr(0, 4) + string(2, '\0')}}) {
        const auto bytes = Replace(Read(abc), check, replacement + check.substr(6));
        Probe(Image(stem + "-" + label, bytes), entry, "private-entry-refusal");
      }
    }
  }
}

void Suite::Initializers() const {
  const string publication = "export const result = Counter.create();";
  const string factory = "static #factory = new globalThis.Factory();";
  const string create = "this.#factory.create(Counter)";
  struct Case { string name, fields, call, publish; };
  const Case cases[] = {
      {"without_module_store", "", "new Counter()", "globalThis.result = Counter.create(); export {};"},
      {"construct_before_export", "", "new Counter()", "export const result = new Counter();"},
      {"call_before_export", "", "new Counter()", publication},
      {"public_static", "static factory = new globalThis.Factory();", "this.factory.create(Counter)", publication},
      {"private_static", factory, create, publication},
      {"private_static_export", factory, create, "export { Counter };"},
      {"private_static_getter", factory, create, publication},
      {"exposed_initializer", "static #factory = globalThis.expose(this);", create, publication},
  };
  const string observe = R"js(import {pathToFileURL} from 'node:url';
const [target, variant, throws] = process.argv.slice(1);
const trace = (globalThis.trace = []);
const marker = {};
globalThis.initialize = () => {
  trace.push("instance");
  if (throws === "instance") throw marker;
  return 7;
};
let exposed;
globalThis.expose = type => {
  trace.push("expose");
  if (throws === "expose") throw marker;
  exposed = type;
  try { type.create(); } catch (error) { trace.push(error.name); }
  return new globalThis.Factory();
};
globalThis.Factory = class {
  constructor() {
    trace.push("static");
    if (throws === "static") throw marker;
  }
  get create() {
    trace.push("lookup");
    if (throws === "lookup") throw marker;
    return function(type) {
      trace.push(this instanceof globalThis.Factory ? "receiver" : "lost receiver");
      if (exposed) trace.push(type === exposed);
      if (throws === "invoke") throw marker;
      return new type();
    };
  }
};
try {
  const api = await import(pathToFileURL(target));
  const value = variant === "private_static_export" ? api.Counter.create() : api.result ?? globalThis.result;
  trace.push(value.read());
  if (variant === "private_static_getter") trace.push(value.doubled);
  const method = value.read;
  try { method.call({}); } catch (e) { trace.push(e.name); }
  if (exposed) {
    trace.push(value.constructor === exposed);
    trace.push(exposed.create().read());
  }
} catch (e) {
  trace.push(e === marker ? "expected" : e.name + " " + e.message);
}
console.log(JSON.stringify(trace));
)js";
  for (const auto& [name, fields, call, publish] : cases) {
    auto text = Replace(Replace(Replace(R"js(globalThis.trace.push("module");
class Counter {
  #value = globalThis.initialize();
  STATIC_FIELDS
  static create() { return FACTORY; }
  read() { return this.#value; }
}
PUBLICATION
)js", "STATIC_FIELDS", fields), "FACTORY", call), "PUBLICATION", publish);
    const bool getter = name == "private_static_getter";
    if (getter) text = Replace(text, "  read()", "  get doubled() { return this.#value * 2; }\n  read()");
    const auto original = Write(name + ".mjs", text);
    const auto source = Write(name + ".js", text);
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(source, name + "-observe-O" + std::to_string(level), level));
      const auto row = out.One();
      const bool exposed = name == "exposed_initializer";
      Require(row.at("source_status") == 0 && row.at("source_complete") == true &&
              row.at("source_language") == "arkts", row.dump());
      const auto restored = out.Restored(row);
      for (const string mode : {"none", "expose", "static", "lookup", "invoke", "instance"}) {
        if (!exposed && mode == "expose") continue;
        if (fields.empty() && mode != "none" && mode != "instance") continue;
        Json expected = Json::array({"module"});
        for (const string event : {"expose", "static", "lookup", "receiver", "instance"}) {
          if ((!exposed && event == "expose") || (fields.empty() && event != "instance")) continue;
          expected.push_back(event);
          if (event == "expose" && mode != "expose") expected.push_back("TypeError");
          if (event == "receiver" && exposed) expected.push_back(true);
          if (mode == event || (event == "receiver" && mode == "invoke")) {
            expected.push_back("expected");
            break;
          }
        }
        if (mode == "none") {
          expected.push_back(7);
          if (getter) expected.push_back(14);
          expected.push_back("TypeError");
          if (exposed)
            for (const auto& value : Json::array({true, "lookup", "receiver", true, "instance", 7}))
              expected.push_back(value);
        }
        for (const auto& path : {original, restored}) {
          const auto actual = Trace(observe, {path, name, mode});
          Require(actual == expected, path + " " + mode + ": " + actual.dump() + " vs " + expected.dump());
        }
      }
    }
  }
}

void Suite::Fields() const {
  const string field_probe = R"js(import {pathToFileURL} from 'node:url';
const trace = [];
globalThis.makePrivateValue = () => {
  trace.push('private');
  if (process.argv[2] === 'throw') throw new Error('private initializer failed');
  return function expectedName() {};
};
globalThis.makePublicValue = () => { trace.push('public'); return 23; };
const {Hidden} = await import(pathToFileURL(process.argv[1]));
try {
  const value = new Hidden();
  trace.push(value.snapshot, value.native, Reflect.ownKeys(value));
} catch (error) {
  trace.push(error.message);
}
console.log(JSON.stringify(trace));
)js";
  const string member_probe = R"js(import {pathToFileURL} from 'node:url';
const {Hidden} = await import(pathToFileURL(process.argv[1]));
const left = new Hidden(17);
const right = new Hidden(29);
console.log(JSON.stringify([
  left.read(), left.has(left), left.has({}), left.guarded(right), left.guarded({})
]));
)js";
  for (bool family : {false, true}) {
    const string name = family ? "private_member_family" : "native_private_fields";
    const auto original = Write(name + ".mjs", family ? R"js(export class Hidden {
  #value = 7;
  constructor(value) { this.#value = value; }
  read() { return this.#value; }
  has(receiver) { return #value in receiver; }
  guarded(receiver) {
    try { return receiver.#value; }
    catch (error) { return error.name; }
  }
}
)js" : R"js(export class Hidden {
  #secret = 7;
  #unset;
  #fromCall = globalThis.makePrivateValue();
  snapshot = [this.#secret, this.#unset, #unset in this, this.#fromCall.name];
  native = globalThis.makePublicValue();
}
)js");
    for (int level : {0, 1, 2}) {
      const auto stem = name + "-" + std::to_string(level);
      const auto abc = Compile(original, stem, level, Format::Define, name);
      const auto entry = Export(abc).Entry();
      if (family) {
        const auto lines = Lines(Probe(abc, entry, "private-field-members"));
        Require(std::set<string>(lines.begin(), lines.end()) == std::set<string>{
            "constructor normal 0 1 0", "read normal 1 0 0", "has normal 0 0 1", "guarded phased 1 0 0"}, abc);
      }
      auto native = Probe(abc, entry, "private-field-class");
      native.erase(native.find_last_not_of(" \r\n\t") + 1);
      native.erase(0, native.find_first_not_of(" \r\n\t"));
      if (!family) {
        Require(std::regex_search(native, std::regex(R"(#field\d+;)")), native);
        Require(std::regex_search(native, std::regex(R"(this\.#field\d+)")), native);
      }
      const auto restored = Write(stem + "-out.mjs", "export const Hidden = " + native + ";\n");
      Compile(restored, stem + "-out", level, Format::Define, name);
      for (const auto& path : {original, restored}) {
        if (family) {
          Require(Trace(member_probe, {path}) == Json::array({17, true, false, 29, "TypeError"}), path);
        } else {
          Require(Trace(field_probe, {path, "normal"}) ==
                  Json::array({"private", "public", Json::array({7, nullptr, true, "expectedName"}),
                               23, Json::array({"snapshot", "native"})}), path);
          Require(Trace(field_probe, {path, "throw"}) == Json::array({"private", "private initializer failed"}), path);
        }
      }
    }
  }
  const auto original = Write("private_iteration.mjs", R"js(export class Counter {
  #value = 7;
  current() { return this.#value; }
  before(iterable, receiver) {
    const value = receiver.#value;
    for (const item of iterable) { if (item) return value; }
    return 0;
  }
  read(iterable, receiver) {
    for (const item of iterable) { if (item) return receiver.#value; }
    return 0;
  }
  after(iterable, receiver) {
    for (const item of iterable) { if (item) break; }
    return receiver.#value;
  }
  write(iterable, receiver) {
    for (const item of iterable) { if (item) { receiver.#value = item; break; } }
    return receiver.#value;
  }
  has(iterable) {
    for (const item of iterable) { if (#value in item) return true; }
    return false;
  }
  async resume(iterable, receiver, gate) {
    for (const item of iterable) { if (await gate(item)) return receiver.#value; }
    return 0;
  }
}
)js");
  const string observe = R"js(import {pathToFileURL} from 'node:url';
const {Counter} = await import(pathToFileURL(process.argv[1]));
const traces = [];
for (const method of ['before', 'read', 'after', 'write', 'has', 'resume']) {
  const modes = ['normal', 'exhausted', 'getter', 'call', 'primitive', 'unguarded', 'body-and-close'];
  if (method === 'resume') modes.push('rejected');
  for (const mode of modes) {
    const value = new Counter();
    const events = [];
    const closeError = {};
    const rejection = {};
    const unguarded = mode === 'unguarded' || mode === 'body-and-close';
    const first = method === 'has' ? {} : 0;
    const second = method === 'has' ? (unguarded ? 1 : value) : 29;
    let step = 0;
    const iterable = {
      [Symbol.iterator]() {
        events.push('acquire');
        return {
          next() {
            events.push('next');
            if (step === 0) { ++step; return {value:first, done:false}; }
            if (step++ === 1 && mode !== 'exhausted') return {value:second, done:false};
            return {done:true};
          },
          get return() {
            events.push('get return');
            if (mode === 'getter') throw closeError;
            return () => {
              events.push('call return');
              if (mode === 'call' || mode === 'body-and-close') throw closeError;
              return mode === 'primitive' ? 0 : {};
            };
          },
        };
      },
    };
    try {
      const result = await value[method](iterable, unguarded ? {} : value, async item => {
        events.push('await');
        if (mode === 'rejected') throw rejection;
        return item;
      });
      traces.push([method, mode, events, result, value.current()]);
    } catch (error) {
      const kind = error === closeError ? 'close error' : error === rejection ? 'await error' : error.name;
      traces.push([method, mode, events, kind, value.current()]);
    }
  }
}
console.log(JSON.stringify(traces));
)js";
  const auto expected = Trace(observe, {original});
  for (int level : {0, 1, 2}) {
    const auto out = Export(Compile(original, "private-iteration-" + std::to_string(level),
                                    level, Format::Define, "private_iteration"));
    const auto row = out.One();
    Require(row.at("source_complete") == true, row.dump());
    Require(Trace(observe, {out.Restored(row)}) == expected, out.path);
  }
  std::cout << "Private fields and iterator close: " << 3 * expected.size() << " behavior comparisons passed\n";
}

void Suite::Arguments() const {
  struct Default { string name, expression, field; bool supported; };
  const Default defaults[] = {
      {"earlier_default", "probe.fallback", "-7", true},
      {"computed_default", "probe[probe.key]", "-7", true},
      {"pure_default", "11", "globalThis.fixtureField", true},
      {"receiver_default", "this.fallback", "-7", false},
      {"mixed_receiver", "(probe.choose ? this : probe).fallback", "-7", false},
      {"effectful_field", "probe.fallback", "globalThis.fixtureField", false},
  };
  const string observe = R"js(import {pathToFileURL} from 'node:url';
const {default: Widget} = await import(pathToFileURL(process.argv[1]));
const events = [];
const defaultError = {};
const bodyError = {};
let fail = false;
const fallback = () => {
  events.push('default');
  if (fail) throw defaultError;
  return 11;
};
Object.defineProperty(globalThis, 'fixtureField', {get() { events.push('field'); return -7; }});
const probe = {get key() { events.push('key'); return 'fallback'; }, get fallback() { return fallback(); }};
function construct(args) {
  try {
    const value = Reflect.construct(Widget, [probe, ...args]);
    const result = value.read();
    return result === bodyError ? 'body' : result;
  } catch (error) { return error === defaultError ? 'default' : error.name; }
}
const cases = [[], [undefined], [19], [null],
  [{valueOf() { events.push('coerce'); throw bodyError; }}]];
const observed = cases.map(construct);
fail = true;
observed.push(construct([]), construct([undefined]), construct([19]));
console.log(JSON.stringify({observed, events, length: Widget.length}));
)js";
  for (const auto& [name, expression, field, supported] : defaults) {
    const auto stem = "default-order-" + name;
    const auto source = Replace(Replace(R"js(export default class Widget {
  #secret = {field};
  constructor(probe, value = {default}) {
    try { this.#secret += value; }
    catch (error) { this.#secret = error; }
  }
  read() { return this.#secret; }
}
)js", "{field}", field), "{default}", expression);
    const auto original = Write(stem + ".mjs", kPrefix + source);
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(original, stem + "-" + std::to_string(level), level, Format::Define, name));
      const auto row = out.One();
      if (!supported) {
        Require(row.at("source_status") == 4 && !row.contains("source"), row.dump());
        Prefix(out.File(row, "incomplete_source"));
        continue;
      }
      Require(row.at("source_status") == 0 && row.at("source_language") == "arkts", row.dump());
      const auto trace = Trace(observe, {original});
      Require(trace == Trace(observe, {out.Restored(row)}), out.path);
      Json expected = Json::array({4, 4, 12, -7, "body", "default", "default", 12});
      if (name == "pure_default") expected[5] = expected[6] = 4;
      Require(trace.at("observed") == expected && trace.at("length") == 1, trace.dump());
    }
  }
  const string write = "api.parse((this.#payload = api.source)?.data)";
  const Cases cases{
      {"single", "api.parse(this.#payload?.data)"},
      {"nested", "api.parse(api.parse(this.#payload?.data)?.hps?.msg?.body)"},
      {"computed", "api[key](api[key](this.#payload?.[key])?.hps?.msg?.body)"},
      {"global", "JSON.parse(JSON.parse(this.#payload?.data)?.hps?.msg?.body)"},
      {"brand", "api.parse((#payload in input) ? 11 : 19)"},
      {"linear-read", "api.parse(input.#payload)"}, {"linear-brand", "api.parse(#payload in input)"},
      {"write", write}, {"write-partial", write}};
  const string runner = R"js(import {pathToFileURL} from 'node:url';
const {default: Widget} = await import(pathToFileURL(process.argv[1]));
const previousJSON = globalThis.JSON;
const mode = process.argv[2];
const rows = [];
const privateReceiver = ['brand', 'linear-read', 'linear-brand'].includes(mode);
const owned = privateReceiver ? new Widget({}, {parse: value => value}) : null;
for (const payload of [0, 1, 2, 3, 4, 5]) for (const tail of [0, 1, 2, 3, 4])
for (let fail = 0; fail <= 13; ++fail) for (const mutate of [false, true]) {
  const events = [];
  const fault = {};
  const data = {};
  const output = {};
  let observed = 0, read = 0;
  const encode = value => value === fault ? 'fault' : value === data ? 'data' :
    value === output ? 'output' : value instanceof TypeError ? 'TypeError' :
    value === undefined ? 'undefined' : value;
  const hit = (...event) => { events.push(event); if (++observed === fail) throw fault; };
  const inner = tail === 0 ? null : tail === 1 ? undefined : {
    get hps() {
      hit('hps');
      return tail === 2 ? null : {get msg() {
        hit('msg');
        return tail === 3 ? undefined : {get body() { hit('body'); return data; }};
      }};
    }
  };
  const api = {get parse() {
    const ordinal = ++read;
    hit('get', ordinal);
    return function(value) {
      hit('call', ordinal, this === api, encode(value));
      return ordinal === 2 ? inner : output;
    };
  }};
  const select = () => {
    hit('payload');
    if (mutate) Object.defineProperty(api, 'parse', {value() { hit('replacement'); }});
    return data;
  };
  const object = {get data() { return select(); }, get parse() { return select(); }};
  const input = privateReceiver ? [null, undefined, owned, Object.create(owned), {}, new Proxy(owned, {})][payload]
    : [null, undefined, object, object, false, 0][payload];
  if (mode === 'write') Object.defineProperty(api, 'source', {get() { hit('source'); return input; }});
  const key = {[Symbol.toPrimitive]() { hit('key'); return 'parse'; }};
  if (mode === 'global') globalThis.JSON = api;
  try { rows.push([events, encode(new Widget(input, api, key).message())]); }
  finally { globalThis.JSON = previousJSON; }
}
console.log(JSON.stringify(rows));
)js";
  for (const auto& [name, expression] : cases) {
    const auto stem = "private-reference-" + name;
    const auto original = Write(stem + ".mjs", kPrefix + Replace(R"js(export default class Widget {
  #payload;
  #message;
  constructor(input, api, key) {
    this.#payload = input;
    try { this.#message = {expression}; }
    catch (error) { this.#message = error; }
  }
  message() { return this.#message; }
}
)js", "{expression}", expression) +
                                (name == "write-partial" ? kPartial : ""));
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(original, stem + "-" + std::to_string(level), level, Format::Define, name));
      const auto row = out.One();
      if (name == "write-partial") {
        Require(row.at("source_status") == 4 && !row.contains("source"), row.dump());
        Prefix(out.File(row, "incomplete_source"));
        continue;
      }
      const bool projected = name == "write";
      Require(row.at("source_status") == (projected ? 5 : 0) && row.at("source_language") == "arkts", row.dump());
      const auto expected = Node(runner, {original, name});
      Require(Node(runner, {out.Restored(row, projected), name}) == expected, out.path);
      Require(Json::parse(expected).size() == 6 * 5 * 14 * 2, out.path);
    }
  }
}

void Suite::Constructors() const {
  struct Capture { string name, body; Json expected; };
  const Capture captures[] = {
      {"read_write_has", R"js(const owner = this;
    this.readLater = () => owner.#value;
    this.writeLater = value => { owner.#value = value; };
    this.hasLater = candidate => #value in candidate;)js", Json::array({7, true, 7, true, false, "TypeError"})},
      {"nested", R"js(this.readLater = () => {
      const owner = this;
      return () => owner.#value;
    };)js", Json::array({7, 7})},
      {"catch", R"js(this.readLater = candidate => {
      try { return candidate.#value; }
      catch (error) { return error.name; }
    };
    this.identity = () => this;)js", Json::array({true, 7, "TypeError"})},
      {"observed_default", "this.identity = () => this;", nullptr},
  };
  for (const auto& [name, body, expected] : captures) {
    const auto parameter = name == "observed_default" ? "unused = globalThis.observe(this)" : "unused";
    const auto text = Replace(Replace(R"js(class Scope {
  #value = 7;
  constructor({parameter}) {
    {body}
  }
  read() { return this.#value; }
}
export default Scope;
)js", "{parameter}", parameter), "{body}", body);
    const auto original = Write(name + "-captured.mjs", text);
    const auto source = Write(name + "-captured.js", text);
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(source, name + "-captured-O" + std::to_string(level), level));
      const auto row = out.One();
      if (name == "observed_default") {
        Require(row.at("source_status") == 4, row.dump());
        continue;
      }
      Require(row.at("source_complete") == true && row.at("source_language") == "arkts", row.dump());
      const auto traces = Trace(R"js(import {pathToFileURL} from 'node:url';
const [name, ...files] = process.argv.slice(1);
const evaluate = async path => {
  const {default: Scope} = await import(pathToFileURL(path));
  const first = new Scope(true);
  const second = new Scope(false);
  if (name === 'nested') return [first.readLater()(), second.readLater()()];
  if (name === 'catch') return [first.identity() === first, first.readLater(second), first.readLater({})];
  const initial = first.readLater();
  const value = {};
  first.writeLater(value);
  let error;
  try { first.hasLater(1); } catch (failure) { error = failure.name; }
  return [initial, first.readLater() === value, second.read(), first.hasLater(second), first.hasLater({}), error];
};
console.log(JSON.stringify(await Promise.all(files.map(evaluate))));
)js", {name, original, out.Restored(row)});
      Require(traces == Json::array({expected, expected}), traces.dump());
    }
  }

  auto compare = [&](const string& stem, const string& source, const string& runner) {
    const auto original = Write(stem + ".mjs", source);
    const auto expected = Node(runner, {original});
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(original, stem + "-O" + std::to_string(level), level));
      const auto row = out.One();
      Require(row.at("source_complete") == true && row.at("source_language") == "arkts", row.dump());
      Require(Node(runner, {out.Restored(row)}) == expected, out.path);
    }
  };
  const string assignments = R"js(this.#limit = options.limit ?? Query.DefaultLimit;
    this.#order = options.order ?? 0;)js";
  for (const auto& [name, body] : Cases{{"plain", assignments}, {"catch", "try { " + assignments + " } catch (error) { throw error; }"}})
    compare("derived-" + name, Replace(R"js(class Query extends globalThis.QueryBase {
  static DefaultLimit = 500;
  #limit = globalThis.initializeLimit();
  #order;
  constructor(options) {
    super(options);
    ASSIGN
  }
  value() { return [this.host, this.#limit, this.#order]; }
}
export { Query as default };
)js", "ASSIGN", body), R"js(import {pathToFileURL} from 'node:url';
const trace = [];
const marker = {};
let failed, alternate, limit, order;
const record = (name, value) => {
  trace.push(name);
  if (failed === name) throw marker;
  return value;
};
globalThis.QueryBase = class {
  constructor(options) {
    this.host = record('super', options.host);
    if (alternate) return {host: 'substitute'};
  }
};
globalThis.initializeLimit = () => record('initializer', 17);
const {default: Query} = await import(pathToFileURL(process.argv[1]));
const results = [];
for (failed of ['', 'super', 'initializer', 'limit', 'order'])
  for (alternate of [false, true])
    for (limit of [undefined, null, 0, 3])
      for (order of [undefined, 0, 1]) {
        trace.length = 0;
        const options = {
          host: 'original',
          get limit() { return record('limit', limit); },
          get order() { return record('order', order); },
        };
        try {
          const value = new Query(options);
          trace.push(Query.prototype.value.call(value));
        } catch (error) {
          if (error !== marker) throw error;
          trace.push('expected');
        }
        results.push([...trace]);
      }
console.log(JSON.stringify(results));
)js");

  const Cases slots{
      {"capture", "globalThis.observe(left, right);"},
      {"reordered", "globalThis.observe(right, left);"},
      {"conditional", "if (first) globalThis.observe(left); else globalThis.observe(right);"},
      {"single", "globalThis.observe(left);"}};
  for (const auto& [name, body] : slots)
    compare("captured-initializer-slot-" + name, Replace(R"js(export function create(Parent, left, right) {
  class Gauge extends Parent {
    #value = globalThis.allocate();
    constructor(first) {
      super(first);
      OBSERVE
    }
    read() { return this.#value; }
  }
  return Gauge;
}
)js", "OBSERVE", body), R"js(import {pathToFileURL} from 'node:url';
const {create} = await import(pathToFileURL(process.argv[1]));
const trace = [];
const fault = {};
let raises;
function record(step, value) {
  trace.push([step, value]);
  if (step === raises) throw fault;
}
globalThis.allocate = () => { record('field', 13); return 13; };
globalThis.observe = (...values) => record('observe', values);
class Parent {
  constructor(first) {
    record('super', first);
    return {alternate: true};
  }
}
const Gauge = create(Parent, 'left', 'right');
for (const first of [false, true]) {
  for (raises of ['', 'super', 'field', 'observe']) {
    try {
      const object = new Gauge(first);
      trace.push([object.alternate, Gauge.prototype.read.call(object)]);
    } catch (error) {
      if (error !== fault) throw error;
      trace.push(['caught', raises]);
    }
  }
}
console.log(JSON.stringify(trace));
)js");
}

void Suite::Creators() const {
  const Cases variants{
      {"named", "get value() { return this.#value; } static action(x) { return this === Counter ? x + 1 : 0; }"},
      {"computed", "get value() { return this.#value; } static [key](x) { return this === Counter ? x + 1 : 0; }"},
      {"accessor", "get value() { return this.#value; } static get [key]() { return this === Counter ? 21 : 0; }"},
      {"prototype", "static [key](x) { return this === Counter ? x + 1 : 0; } get value() { return this.#value; }"}};
  const string runner = R"js(import {pathToFileURL} from 'node:url';
const trace = [];
const stop = {};
let fail = false;
const key = process.argv[2] === 'named' ? 'action' : Symbol('action');
globalThis.memberKey = () => { trace.push('key'); return key; };
globalThis.initialize = () => {
  trace.push('initialize');
  if (fail) throw stop;
  return 7;
};
const {Counter} = await import(pathToFileURL(process.argv[1]));
const own = new Counter();
const getter = Object.getOwnPropertyDescriptor(Counter.prototype, 'value').get;
trace.push(own.value);
try { getter.call({}); } catch (error) { trace.push(error.name); }
const staticMember = Object.getOwnPropertyDescriptor(Counter, key);
if (staticMember.get) trace.push(staticMember.get.call(Counter), staticMember.get.call({}));
else trace.push(staticMember.value.call(Counter, 20), staticMember.value.call({}, 20));
fail = true;
try { new Counter(); } catch (error) { trace.push(error === stop); }
console.log(JSON.stringify(trace));
)js";
  for (const auto& [name, members] : variants) {
    const auto stem = "derived-static-home-" + name;
    const auto original = Write(stem + ".mjs", Replace(R"js(class Parent {}
const key = globalThis.memberKey();
export class Counter extends Parent {
  #value = globalThis.initialize();
  {members}
}
)js", "{members}", members));
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(original, stem + "-O" + std::to_string(level), level));
      const auto row = out.One();
      Require(row.at("source_complete") == true && row.at("source_language") == "arkts", row.dump());
      for (const auto& path : {original, out.Restored(row)})
        Require(Trace(runner, {path, name}) == Json::array({"key", "initialize", 7, "TypeError", 21, 0, "initialize", true}), path);
    }
  }

  for (const auto& [name, extra] : Cases{{"instance", ""}, {"static", "static [globalThis.nameOfMember]() { return 1; }"}}) {
    const auto stem = "nested-private-" + name;
    const auto original = Write(stem + ".mjs", Replace(R"js(export function createCounter(Parent, seed) {
  CLASS
  return Counter;
}
)js", "CLASS", Replace(R"js(class Counter extends Parent {
    #value = globalThis.initialize(seed);
    read(receiver) { return receiver.#value; }
    has(receiver) { return #value in receiver; }
    EXTRA
  })js", "EXTRA", extra)));
    Json expected = Json::array({"super", 3, "super", 7, 4, 8, true, false, "TypeError", "super", 9, true});
    if (!extra.empty()) expected.insert(expected.begin(), 2, Json(1));
    for (int level : {0, 1, 2}) {
      const auto out = Export(Compile(original, stem + "-O" + std::to_string(level), level));
      const auto row = out.One();
      Require(row.at("source_complete") == true, row.dump());
      for (const auto& path : {original, out.Restored(row)})
        Require(Trace(R"js(import {pathToFileURL} from 'node:url';
const {createCounter} = await import(pathToFileURL(process.argv[1]));
const trace = [];
const fault = {};
const key = Symbol('member');
globalThis.nameOfMember = key;
globalThis.initialize = value => {
  trace.push(value);
  if (value === 9) throw fault;
  return value + 1;
};
class Parent { constructor() { trace.push('super'); } }
const First = createCounter(Parent, 3);
const Second = createCounter(Parent, 7);
if (Object.hasOwn(First, key)) trace.push(First[key](), Second[key]());
const first = new First(), second = new Second();
trace.push(first.read(first), second.read(second), first.has(first), first.has(second));
try { first.read(second); } catch (error) { trace.push(error.name); }
try { new (createCounter(Parent, 9))(); } catch (error) { trace.push(error === fault); }
console.log(JSON.stringify(trace));
)js", {path}) == expected, path);
    }
  }
  // The user's catch consumes subclass creation failure and cannot be detached as cleanup.
  const auto original = Write("nested-private-user-catch.mjs", R"js(export function createCounter(Parent) {
  try {
    class Counter extends Parent {
      #value = 1;
      read() { return this.#value; }
    }
    return Counter;
  } catch (fault) {
    return fault;
  }
}
)js");
  for (int level : {0, 1, 2}) {
    const auto out = Export(Compile(original, "nested-private-user-catch-O" + std::to_string(level), level), true);
    const auto row = out.One();
    Require(row.at("source_complete") == false, row.dump());
  }
}

Strings Instructions(const Strings& assembly, const string& method, const string& opcode) {
  auto it = std::find_if(assembly.begin(), assembly.end(), [&](const string& line) {
    return line.starts_with(".function") && Has(line, method + "(any");
  });
  Strings result;
  for (; it != assembly.end(); ++it) {
    if (it->starts_with("#   LINE_NUMBER_TABLE")) return result;
    const auto start = it->find_first_not_of(" \t");
    if (start != string::npos && it->substr(start).starts_with(opcode + " ")) result.push_back(*it);
  }
  throw std::runtime_error("missing method or line table: " + method);
}

std::pair<size_t, string> Encoded(const string& line, int opcode, size_t size) {
  const auto offset = std::stoull(Only(Matches(line, "offset: 0x([0-9a-f]+)")), nullptr, 16);
  string bytes;
  for (const auto& byte : Matches(line.substr(line.rfind('[') + 1), "0x([0-9a-f]{2})"))
    bytes.push_back(static_cast<char>(std::stoi(byte, nullptr, 16)));
  Require(bytes.size() == size && static_cast<unsigned char>(bytes.front()) == opcode, line);
  return {offset, bytes};
}

void Suite::Reused() const {
  const string access = "receiver === undefined ? this.#data : receiver.#data";
  const string before = "class First { #data = 7; constructor() { this.reader = receiver => ACCESS; } }";
  const Cases variants{
      {"shared_constructor", "constructor() { this.reader = receiver => ACCESS; }"},
      {"unrelated_ancestor", R"js(constructor(flag) {
          this.wrapper = () => {
            let marker = flag;
            return receiver => marker ? (ACCESS) : 0;
          };
        })js"}};
  const string observe = R"js(import {pathToFileURL} from 'node:url';
const {First, Second} = await import(pathToFileURL(process.argv[1]));
const first = new First(), second = new Second();
const trace = (value, other) => {
  let error;
  try { value.reader(other); } catch (failure) { error = failure.name; }
  return [value.reader(), value.reader(value), error];
};
console.log(JSON.stringify([trace(first, second), trace(second, first)]));
)js";
  for (const auto& [name, constructor] : variants) {
    const auto text = before + "\nclass Second { #data = 19; " + constructor + " }\nexport { First, Second };\n";
    const auto original = Write(name + ".js", Replace(text, "ACCESS", access, 2));
    const bool shared = name == "shared_constructor";
    for (int level : {0, 1, 2}) {
      const auto stem = name + "-O" + std::to_string(level);
      const auto abc = Compile(original, stem, level);
      const auto listing = fs::absolute(stem + ".pa");
      RunChecked({disassembler, "--verbose", fs::relative(abc).generic_string(),
                  fs::relative(listing).generic_string()}, 30s);
      const auto assembly = Lines(Read(listing));
      string first, second;
      if (shared) {
        const auto classes = Instructions(assembly, ".func_main_0", "defineclasswithbuffer");
        Require(classes.size() == 2, abc);
        first = classes[0];
        second = classes[1];
      } else {
        first = Only(Instructions(assembly, "=#First", "definefunc"));
        const auto wrapper = Only(Instructions(assembly, "=#Second", "definefunc"));
        const auto method = Only(Matches(wrapper, R"(definefunc [^,]+, (\S+):\()"));
        Require(!Instructions(assembly, method, "newlexenv").empty(), method);
        second = Only(Instructions(assembly, method, "definefunc"));
      }
      const int opcode = shared ? 0x35 : 0x33;
      const size_t size = shared ? 9 : 5;
      const auto first_wire = Encoded(first, opcode, size).second;
      const auto [offset, second_wire] = Encoded(second, opcode, size);
      auto bytes = Read(abc);
      // Share only the method pool operand. Both sites keep their own lexical environment.
      Require(first_wire.substr(2, 2) != second_wire.substr(2, 2) && bytes.substr(offset, size) == second_wire, abc);
      bytes.replace(offset + 2, 2, first_wire.substr(2, 2));
      const auto changed = Image(stem + "-shared", bytes);
      for (const auto& sample : {abc, changed}) {
        const auto out = Export(sample);
        const auto row = out.One();
        if (!shared && sample == changed) {
          Require(row.at("source_status") == 4 && !row.contains("source"), row.dump());
          continue;
        }
        Require(row.at("source_complete") == true, row.dump());
        if (shared)
          Require(Trace(observe, {out.Restored(row)}) ==
                  Json::array({Json::array({7, 7, "TypeError"}), Json::array({19, 19, "TypeError"})}), sample);
      }
    }
  }
}

void Suite::Compare(const string& original, const string& restored, const string& name) const {
  const string runner = R"js(import {pathToFileURL} from 'node:url';
const variant = process.argv[2];
const [form, choice] = process.argv.slice(3);
const computed = ['dynamic_key', 'branched_key', 'incoming_key', 'computed_outer'].includes(variant);
const captured = ['captured_outer', 'computed_outer', 'late_capture', 'joined_capture'].includes(variant);
const key = form === 'symbol' ? Symbol.for('chosen') : 'chosen';
const trace = [];
const operand = form === 'object' || form === 'throw' ? {
  [Symbol.toPrimitive](hint) {
    trace.push(hint);
    if (form === 'throw') throw new Error('key conversion failed');
    return key;
  }
} : key;
Object.defineProperties(globalThis, {
  memberKey: {get() { trace.push('left'); return captured ? 19 : operand; }},
  methodKey: {get() { trace.push('key'); return operand; }},
  fallbackKey: {get() { trace.push('right'); return operand; }},
  takeLeft: {get() { trace.push('select'); return choice === 'left'; }},
  makeSecret: {value: variant === 'crossing' && choice === 'right' ? undefined : () => {
    trace.push('initializer');
    return 13;
  }}
});
let Class, prior;
try {
  const module = await import(pathToFileURL(process.argv[1]));
  prior = module.prior;
  Class = module.default;
} catch (error) {
  console.log(JSON.stringify({trace:[...trace, error.message]}));
  process.exit(0);
}
if (variant === 'crossing' && choice === 'right') {
  console.log(JSON.stringify({prior, trace:[...trace, Class === undefined]}));
  process.exit(0);
}
const own = variant === 'constructor' ? new Class(21) : new Class();
const descriptor = Object.getOwnPropertyDescriptor(Class.prototype, computed ? key : 'secret');
const read = descriptor?.get ?? own.read;
trace.push(read.call(own, true, {}));
try { trace.push(read.call({}, true, own)); } catch (error) { trace.push(error.name); }
if (variant === 'same_receiver' || variant === 'mixed_receiver') {
  trace.push(read.call(own, false, own));
  try { trace.push(read.call(own, false, {})); } catch (error) { trace.push(error.name); }
}
if (variant === 'generator') {
  const iterator = own.items();
  trace.push(iterator.next(), iterator.return(21), iterator.next());
  const wrong = own.items.call({});
  try { wrong.next(); } catch (error) { trace.push(error.name); }
}
if (variant === 'accessors') {
  trace.push(descriptor.get.name, descriptor.set.name, descriptor.set.length);
  own.secret = 11;
  trace.push(own.secret);
  try { descriptor.set.call({}, 2); } catch (error) { trace.push(error.name); }
}
if (variant === 'field_actions') {
  trace.push(own.has(own), own.has({}));
  own.write('*/');
  trace.push(own.read(), own.suffix());
}
if (variant === 'signatures')
  trace.push(await Class.fetch(19), own.defaulted(), own.variadic(1, 2), own['name*/safe']());
if (variant === 'joined_capture') trace.push(globalThis.usedLeft, globalThis.usedRight);
console.log(JSON.stringify({prior, trace}));
)js";
  const bool computed = name == "dynamic_key" || name == "branched_key" ||
                        name == "incoming_key" || name == "computed_outer";
  const bool branched = name == "branched_key" || name == "joined_capture" || name == "crossing";
  for (const string choice : {"left", "right"}) {
    if (!branched && choice == "right") continue;
    for (const string form : {"string", "symbol", "object", "throw"}) {
      if (!computed && form != "string") continue;
      const auto before = Node(runner, {original, name, form, choice});
      const auto after = Node(runner, {restored, name, form, choice});
      const auto context = restored + " " + form + " " + choice + ": " + before + " vs " + after;
      Require(before == after, context);
      const auto result = Json::parse(before);
      if (form != "throw") Require(result.at("prior") == 6, context);
      const auto& trace = result.at("trace");
      if (name == "initializer_family")
        Require(trace == Json::array({"initializer", 13, "TypeError"}), context);
      if (!computed) continue;
      Json expected = Json::array();
      if (name == "branched_key") expected.push_back("select");
      if (name == "computed_outer") {
        expected.push_back("left");
        expected.push_back("key");
      } else {
        expected.push_back(choice);
      }
      if (form == "object" || form == "throw") expected.push_back("string");
      if (form == "throw") expected.push_back("key conversion failed");
      else {
        expected.push_back(name == "computed_outer" ? 26 : 7);
        expected.push_back("TypeError");
      }
      Require(trace == expected, context);
    }
  }
}

void Suite::Classes() const {
  const string outer = "const outer = globalThis.memberKey;\n";
  const auto captured = Replace(kHidden, "return this.#secret;", "return this.#secret + outer;");
  const string method = "read() { return this.#secret; }";
  const Cases cases{
      {"closed", kHidden},
      {"field_actions", Replace(kHidden, "  read()", R"js(  write(value) { this.#secret = value; }
  has(receiver) { return #secret in receiver; }
  suffix() { return this.#secret + "*/"; }
  read())js")},
      {"constructor", Replace(kHidden, "  read()", R"js(  constructor(input) { this.#secret = input; }
  read())js")},
      {"phase_member", Replace(kHidden, "return this.#secret;", R"js(try {
    return this.#secret;
  } catch (error) {
    return error.name;
  })js")},
      {"generator", Replace(kHidden, "  read()", R"js(  *items() { yield this.#secret; }
  read())js")},
      {"effectful_initializer", Replace(kHidden, "#secret = 7", "#secret = globalThis.makeSecret()")},
      {"initializer_family", Replace(kHidden, "#secret = 7", "#secret = (() => globalThis.makeSecret())()")},
      {"getter", Replace(kHidden, "  read()", "  get secret() { return this.#secret; }\n  read()")},
      {"getter_only", Replace(kHidden, "read()", "get secret()")},
      {"accessors", Replace(kHidden, "  read()", R"js(  get secret() { return this.#secret; }
  set secret(value) { this.#secret = value; }
  read())js")},
      {"dynamic_key", Replace(kHidden, "read()", "get [globalThis.memberKey]()")},
      {"branched_key", Replace(kHidden, "read()", "get [globalThis.takeLeft ? globalThis.memberKey : globalThis.fallbackKey]()")},
      {"incoming_key", "const incoming = globalThis.memberKey;\n" + Replace(kHidden, "read()", "get [incoming]()")},
      {"captured_outer", outer + captured},
      {"computed_outer", outer + Replace(kHidden, method, "get [globalThis.methodKey]() { return this.#secret + outer; }")},
      {"late_capture", captured + outer},
      {"joined_capture", R"js(let outer;
if (globalThis.takeLeft) {
  outer = globalThis.memberKey;
  globalThis.usedLeft = true;
} else {
  outer = globalThis.fallbackKey;
  globalThis.usedRight = true;
}
)js" + captured},
      {"signatures", Replace(kHidden, "  read()", R"js(  static async fetch(value) { return value; }
  defaulted(value = 7) { return value; }
  variadic(...values) { return values.length; }
  "name*/safe"() { return 7; }
  read())js")},
      {"same_receiver", Replace(kHidden, method, R"js(read(test) {
    let receiver;
    if (test) receiver = this; else receiver = this;
    return receiver.#secret;
  })js")},
      {"mixed_receiver", Replace(kHidden, method, R"js(read(test, other) {
    let receiver;
    if (test) receiver = this; else receiver = other;
    return receiver.#secret;
  })js")},
      {"crossing", "let hidden;\nif (globalThis.makeSecret) {\n" + kHidden + "hidden = Hidden;\n}\n"},
  };
  for (const auto& [name, body] : cases) {
    const string tail = name == "crossing" ? "export { hidden as default };\n" : "export { Hidden as default };\n";
    const auto original = Write(name + ".mjs", kPrefix + body + tail);
    for (int level : {0, 1, 2}) {
      const auto stem = name + "-" + std::to_string(level);
      const auto abc = Compile(original, stem, level, Format::Define, name);
      const auto out = Export(abc);
      const auto row = out.One(name);
      if (name == "closed" || name == "getter_only") {
        const auto entry = out.Entry(out.File(row, "metadata"));
        int slot = 0;
        if (name == "closed") {
          const auto witness = Probe(abc, entry, "private-installation-values");
          Require(std::regex_match(witness, std::regex(
              R"(installation PC \d+ after class PC \d+ before 1 verified module stores; 1 private installations in the full entry\r?\n)")), witness);
        } else {
          const auto retained = Only(Lines(Probe(abc, entry, "private-retained-member")));
          const auto token = Words(retained).at(4);
          size_t consumed = 0;
          slot = std::stoi(token, &consumed);
          Require(consumed == token.size(), retained);
        }
        const auto changed = Image(stem + "-lexical-observer", Replace(Read(abc), kPrivateRead, LexicalLoad(slot)));
        Probe(changed, entry, "private-entry-refusal");
        const auto target = Export(changed);
        const auto file = target.File(target.One("", row.at("entity")), "incomplete_source");
        const auto contents = Read(file);
        Require(!Has(contents, "Recovered instance field declarations") &&
                !Has(contents, "Recovered class signatures") &&
                !Has(contents, "Recovered Ark class member bodies"), contents);
        Prefix(file);
      }
      Require(row.at("source_status") == 0 && row.at("source_complete") == true &&
              row.at("source_language") == "arkts", row.dump());
      const auto file = out.File(row);
      Require(fs::path(file).extension() == ".ets" && !Has(Read(file), "INCOMPLETE record"), file);
      const auto restored = out.Restored(row);
      Compile(restored, stem + "-restored", level, Format::Define, name);
      Compare(original, restored, name);
    }
  }
}

string Executable(const fs::path& path) {
  Require(!path.empty(), "missing executable");
  return (path.has_parent_path() ? fs::absolute(path) : path).string();
}
}  // namespace

int main(int argc, char** argv) {
  try {
    Require(argc == 7 || argc == 8,
            "usage: private_record_prefix_test exporter capture_probe directory compiler node disassembler [group]");
    const Suite suite{Executable(argv[1]), Executable(argv[2]), Executable(argv[4]),
                      Executable(argv[5]), Executable(argv[6])};
    fs::create_directories(argv[3]);
    fs::current_path(argv[3]);
    cli_fixture::Workspace workspace;
    struct Group { const char* name; void (Suite::*run)() const; };
    constexpr Group groups[] = {
        {"Signatures", &Suite::Signatures},
        {"Calls", &Suite::Calls},
        {"Modules", &Suite::Modules},
        {"Closures", &Suite::Closures},
        {"Installations", &Suite::Installations},
        {"Initializers", &Suite::Initializers},
        {"Fields", &Suite::Fields},
        {"Arguments", &Suite::Arguments},
        {"Constructors", &Suite::Constructors},
        {"Creators", &Suite::Creators},
        {"Reused", &Suite::Reused},
        {"Classes", &Suite::Classes},
    };
    bool ran = false;
    for (const auto& group : groups) {
      if (argc == 8 && string(argv[7]) != group.name) continue;
      (suite.*group.run)();
      ran = true;
    }
    Require(ran, "unknown group");
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
