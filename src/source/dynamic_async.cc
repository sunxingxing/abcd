// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "dynamic_async.h"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include "../analysis/dynamic_async_owner.h"
#include "abcd/abc/call_type.h"
#include "abcd/abc/string_entity.h"
#include "abcd/analysis/exception_dispatch.h"
#include "abcd/analysis/semantic_ir.h"
#include "module_binding_name.h"

namespace abcd::source {
namespace {
using namespace analysis;
using std::string;
using std::to_string;
using Id = std::size_t;
using Slot = std::uint32_t;
constexpr Slot acc = UINT32_MAX;
struct Unsupported {};
void require(bool ok) {
  if (!ok) throw Unsupported{};
}
template <class T, class... E>
T take(std::variant<T, E...> input) {
  if (auto* value = std::get_if<T>(&input)) return std::move(*value);
  throw Unsupported{};
}
string Key(std::u16string_view input) {
  constexpr char hex[] = "0123456789abcdef";
  string value = "\"";
  for (auto c : input) {
    if (c >= 32 && c <= 126 && c != 34 && c != 92)
      value += char(c);
    else {
      value += "\\u";
      for (int bit = 12; bit >= 0; bit -= 4) value += hex[(c >> bit) & 15];
    }
  }
  return value + "\"";
}
Slot slot(ScalarSlot s) {
  if (auto* r = std::get_if<abc::RegisterId>(&s)) return r->value;
  return acc;
}
struct Step {
  std::optional<SemanticInstruction> op;
  std::optional<ResumeTransfer> wait;
  std::vector<Id> next;
  std::optional<Id> catcher;
  std::set<Slot> live, inputs, outputs;
  bool pure = false;
};
struct Lower {
  const abc::MethodBody& body;
  const abc::FrameLayout& frame;
  const std::map<abc::PoolIndex, string>& keys;
  std::map<Slot, string> imports;
  std::vector<string> parameters;
  std::set<string> reserved;
  std::map<Id, Step> graph;
  std::map<Id, unsigned> incoming;
  std::map<Slot, string> vars;
  std::set<Slot> used;
  std::set<Id> heads, handlers;
  std::map<Id, string> titles;
  std::map<string, unsigned> counts;
  string unique(string stem) {
    for (;;) {
      auto n = ++counts[stem];
      auto value = stem + (n > 1 ? to_string(n) : "");
      if (reserved.insert(value).second) return value;
    }
  }
  Id locate(abc::CodeOffset pc) {
    auto& v = body.instructions;
    auto it =
        std::ranges::lower_bound(v, pc, {}, &abc::BodyInstruction::offset);
    require(it != v.end() && it->offset == pc);
    return it - v.begin();
  }
  void build(abc::ProfileId profile,
             const std::vector<ResumeTransfer>& transfers,
             const ExceptionDispatch& routes) {
    std::map<Id, ResumeTransfer> waits;
    for (auto t : transfers) {
      waits[locate(t.await)] = t;
      vars[t.state.value] = "activation";
      vars[t.result.value] = "payload";
      vars[t.resume_mode.value] = "mode";
    }
    std::vector<Id> pending{0};
    while (!pending.empty()) {
      Id i = pending.back();
      pending.pop_back();
      if (graph.contains(i)) continue;
      const auto& site = body.instructions.at(i);
      auto& s = graph[i];
      auto edge = [&](Id id) {
        s.next.push_back(id);
        pending.push_back(id);
        ++incoming[id];
      };
      if (auto c = routes.Find(site.offset)) s.catcher = locate(c->handler_pc);
      if (waits.contains(i)) {
        const auto& w = waits.at(i);
        s.wait = w;
        s.inputs = {w.state.value, acc};
        s.outputs = {acc, w.resume_mode.value, w.result.value};
        edge(locate(w.next));
      } else {
        auto lifted =
            LiftSemanticInstruction(site, profile, frame.registers, &frame);
        if (!std::holds_alternative<SemanticInstruction>(lifted)) {
          throw Unsupported{};
        }
        s.op = std::get<SemanticInstruction>(std::move(lifted));
        auto& op = s.op->operation;
        const auto& effects = s.op->effects;
        const auto& e = effects.normal_registers;
        require(!e.range);
        for (unsigned k = 0; k < e.read_count; ++k)
          s.inputs.insert(slot(e.reads[k]));
        if (e.write) s.outputs.insert(slot(*e.write));
        if (auto* a = std::get_if<ScalarAssignment>(&op))
          s.pure = a->completion == CompletionEffect::kNormal;
        if (auto* b = std::get_if<BranchOperation>(&op)) {
          edge(locate(b->target));
          edge(i + 1);
        } else if (auto* j = std::get_if<JumpOperation>(&op))
          edge(locate(j->target));
        else if (!std::holds_alternative<ReturnOperation>(op) &&
                 !std::holds_alternative<ThrowOperation>(op))
          edge(i + 1);
        if (auto* a = std::get_if<AsyncSettle>(&op))
          vars[slot(a->state)] = "activation";
        if (auto* call = std::get_if<ReceiverCall>(&op))
          vars.try_emplace(call->receiver.value, "receiver");
        if (auto* a = std::get_if<ScalarAssignment>(&op))
          if (auto* b = std::get_if<BinaryExpression>(&a->expression))
            if (auto* key = std::get_if<abc::RegisterId>(&b->left))
              vars.try_emplace(key->value, "selector");
      }
      if (s.catcher) {
        handlers.insert(*s.catcher);
        pending.push_back(*s.catcher);
        heads.insert(*s.catcher);
      }
    }
    // A copy is live only if some successor demands its result. Exceptions
    // skip the write and replace only the accumulator at the handler.
    for (bool changed = true; changed;) {
      changed = false;
      for (auto it = graph.rbegin(); it != graph.rend(); ++it) {
        auto& [i, s] = *it;
        std::set<Slot> out;
        for (auto n : s.next)
          out.insert(graph.at(n).live.begin(), graph.at(n).live.end());
        bool demanded = !s.pure;
        for (auto w : s.outputs)
          if (out.erase(w)) demanded = true;
        if (demanded) out.insert(s.inputs.begin(), s.inputs.end());
        if (s.catcher)
          for (auto r : graph.at(*s.catcher).live)
            if (r != acc) out.insert(r);
        if (s.live != out) {
          changed = true;
          s.live = std::move(out);
        }
      }
    }
    heads.insert(0);
    for (auto& [i, s] : graph)
      for (auto n : s.next)
        if (n <= i || incoming[n] != 1 || s.wait ||
            graph.at(n).catcher != s.catcher)
          heads.insert(n);
    for (auto& [i, s] : graph)
      if (s.next.size() == 2)
        for (auto n : s.next) heads.insert(n);
    for (auto i : heads) {
      string stem = "dispatch";
      for (auto n = i;;) {
        auto& s = graph.at(n);
        if (s.wait) {
          stem = "suspend";
          break;
        }
        auto& op = s.op->operation;
        if (std::holds_alternative<AsyncEnter>(op)) {
          stem = "enter";
          break;
        }
        if (auto* a = std::get_if<AsyncSettle>(&op)) {
          stem = a->kind == AsyncSettlement::kResolve ? "resolve" : "reject";
          break;
        }
        if (std::holds_alternative<ReturnOperation>(op)) {
          stem = "finish";
          break;
        }
        if (std::holds_alternative<ThrowOperation>(op)) {
          stem = "raise";
          break;
        }
        if (std::holds_alternative<ReceiverCall>(op)) {
          stem = "invoke";
          break;
        }
        if (std::holds_alternative<ModuleLoad>(op)) stem = "imports";
        if (s.next.size() != 1 || heads.contains(s.next[0])) break;
        n = s.next[0];
      }
      titles[i] = unique(i == 0 ? "start" : stem);
    }
    for (auto& [r, v] : vars) v = unique(v);
    vars[acc] = "pendingValue";
    for (unsigned p = 0; p < frame.parameters; ++p)
      vars[frame.first_parameter.value + p] = parameters.at(p);
  }
  string var(Slot r) {
    if (!vars.contains(r)) vars[r] = unique("value");
    used.insert(r);
    return vars.at(r);
  }
  struct Test {
    Slot key;
    int literal;
    Id equal, other;
  };
  std::optional<Test> pureTest(Id first) {
    using V = std::variant<abc::RegisterId, analysis::IntegerLiteral>;
    std::optional<V> current;
    std::optional<Test> t;
    auto value = [&](const analysis::ScalarValue& v) -> std::optional<V> {
      if (auto* c = std::get_if<analysis::IntegerLiteral>(&v)) return *c;
      if (auto* r = std::get_if<abc::RegisterId>(&v)) return *r;
      if (std::holds_alternative<Accumulator>(v)) return current;
      return {};
    };
    for (auto i = first;;) {
      auto& s = graph.at(i);
      if (!s.op) return {};
      auto& op = s.op->operation;
      if (auto* b = std::get_if<BranchOperation>(&op)) {
        if (!t || b->predicate.op != UnaryOperator::kFalseOrZero ||
            !std::holds_alternative<Accumulator>(b->predicate.input))
          return {};
        for (auto n : s.next)
          if (graph.at(n).live.contains(acc)) return {};
        t->equal = s.next[0];
        t->other = s.next[1];
        return t;
      }
      if (auto* a = std::get_if<ScalarAssignment>(&op)) {
        if (!s.pure || slot(a->destination) != acc) return {};
        t.reset();
        if (auto* copy = std::get_if<analysis::ScalarValue>(&a->expression))
          current = value(*copy);
        else if (auto* e = std::get_if<BinaryExpression>(&a->expression)) {
          auto x = value(e->left), y = value(e->right);
          if (!x || !y || e->op != BinaryOperator::kStrictNotEqual) return {};
          if (x->index() == 1) std::swap(x, y);
          if (x->index() != 0 || y->index() != 1) return {};
          t = Test{std::get<0>(*x).value, std::get<1>(*y).value};
          current.reset();
        } else
          return {};
      } else if (!std::holds_alternative<NoOperation>(op) &&
                 !std::holds_alternative<JumpOperation>(op))
        return {};
      if (s.next.size() != 1 || heads.contains(s.next[0])) return {};
      i = s.next[0];
    }
  }
  string render() {
    std::ostringstream out;
    std::set<Id> folded;
    auto title = [&](Id id) { return "'" + titles.at(id) + "'"; };
    for (auto first : heads) {
      if (folded.contains(first)) continue;
      if (auto start = pureTest(first); start && !graph.at(first).catcher) {
        auto t = *start;
        out << "      case " << title(first) << ": {\n        switch ("
            << var(t.key) << ") {\n";
        for (;;) {
          out << "          case " << t.literal
              << ": stage = " << title(t.equal) << "; break;\n";
          auto next = pureTest(t.other);
          if (!next || handlers.contains(t.other) ||
              graph.at(t.other).catcher || next->key != t.key ||
              incoming[t.other] != 1 || t.other <= first ||
              folded.contains(t.other) ||
              graph.at(t.other).catcher != graph.at(first).catcher)
            break;
          folded.insert(t.other);
          t = *next;
        }
        out << "          default: stage = " << title(t.other)
            << ";\n        }\n        continue;\n      }\n";
        continue;
      }
      std::ostringstream lines;
      auto line = [&](string text) { lines << "        " << text << "\n"; };
      auto go = [&](Id id) { line("stage = " + title(id) + "; continue;"); };
      string a;
      auto read = [&](Slot r) {
        if (r == acc && !a.empty()) return a;
        return var(r);
      };
      auto val = [&](analysis::ScalarValue v) -> string {
        if (auto* id = std::get_if<abc::RegisterId>(&v)) return var(id->value);
        if (std::holds_alternative<Accumulator>(v)) return read(acc);
        if (auto* k = std::get_if<analysis::IntegerLiteral>(&v))
          return to_string(k->value);
        require(std::get<SpecialValue>(v) == SpecialValue::kUndefined);
        return "(void 0)";
      };
      auto emit = [&](string stem, string text) {
        a = unique(stem);
        line("const " + a + " = " + text + ";");
      };
      auto save = [&](Id id) {
        if (graph.at(id).live.contains(acc) && !a.empty() && a != var(acc))
          line(var(acc) + " = " + a + ";");
      };
      for (auto i = first;;) {
        auto& s = graph.at(i);
        if (s.wait) {
          auto& t = *s.wait;
          auto n = s.next[0];
          line("return runtime.suspend(" + var(t.state.value) + ", " +
               read(acc) + ", (resumed, outcome) => {");
          line("  " + var(t.result.value) + " = resumed;");
          line("  " + var(t.resume_mode.value) + " = outcome;");
          if (graph.at(n).live.contains(acc))
            line("  " + var(acc) + " = outcome;");
          line("  run(" + title(n) + ");");
          line("});");
          break;
        }
        auto& op = s.op->operation;
        auto call = [&](auto& c, string recv) {
          string args;
          for (unsigned k = 0; k < c.Count(); k++)
            args += (k ? ", " : "") + var(c.At(k)->value);
          emit("result", "globalThis.Reflect.apply(" + read(slot(c.callee)) +
                             ", " + recv + ", [" + args + "])");
        };
        if (auto* ret = std::get_if<ReturnOperation>(&op)) {
          line("return " + val(ret->value) + ";");
          break;
        } else if (auto* t = std::get_if<ThrowOperation>(&op)) {
          require(t->kind == ThrowKind::kValue);
          line("throw " + val(t->value) + ";");
          break;
        } else if (auto* b = std::get_if<BranchOperation>(&op)) {
          require(std::holds_alternative<Accumulator>(b->predicate.input));
          require(b->predicate.op == UnaryOperator::kFalseOrZero);
          auto x = read(acc);
          if (graph.at(s.next[0]).live.contains(acc) ||
              graph.at(s.next[1]).live.contains(acc)) {
            if (x != var(acc)) line(var(acc) + " = " + x + ";");
            x = var(acc);
          }
          line("stage = (" + x + " === false || " + x + " === 0) ? " +
               title(s.next[0]) + " : " + title(s.next[1]) + "; continue;");
          break;
        } else if (auto* q = std::get_if<ScalarAssignment>(&op)) {
          Slot dst = slot(q->destination);
          bool live = graph.at(s.next.at(0)).live.contains(dst);
          if (!s.pure || live) {
            string rhs;
            if (auto* v = std::get_if<analysis::ScalarValue>(&q->expression))
              rhs = val(*v);
            else {
              auto& cmp = std::get<BinaryExpression>(q->expression);
              require(cmp.op == BinaryOperator::kStrictNotEqual ||
                      cmp.op == BinaryOperator::kEqual);
              rhs = val(cmp.left) +
                    (cmp.op == BinaryOperator::kStrictNotEqual ? " !== "
                                                               : " == ") +
                    val(cmp.right);
            }
            if (dst == acc) {
              if (!s.pure || std::holds_alternative<analysis::BinaryExpression>(
                                 q->expression))
                emit("comparison", rhs);
              else
                a = rhs;
            } else {
              if (a == var(dst) && rhs != a) emit("saved", a);
              line(var(dst) + " = " + rhs + ";");
            }
          }
        } else if (auto* load = std::get_if<ModuleLoad>(&op)) {
          require(load->space == ModuleSpace::kExternal &&
                  load->domain == ModuleDomain::kOrdinary &&
                  load->loading == ModuleLoading::kOrdinary &&
                  !load->request_namespace);
          emit("binding", imports.at(load->slot.value));
        } else if (std::holds_alternative<HoleGuard>(op)) {
          // Original name and eager import checked before construction.
          // Native binding access performs the TDZ check on the read.
        } else if (auto* n = std::get_if<NamedRead>(&op)) {
          require(n->lookup == PropertyLookup::kObject && !n->receiver);
          emit("property", read(acc) + "[" + keys.at(n->name) + "]");
        } else if (auto* c = std::get_if<OrdinaryCall>(&op))
          call(*c, "void 0");
        else if (auto* c = std::get_if<ReceiverCall>(&op)) {
          require(c->form == CallArgumentForm::kRegisters);
          call(*c, var(c->receiver.value));
        } else if (std::holds_alternative<AsyncEnter>(op))
          emit("fresh", "runtime.enter()");
        else if (auto* t = std::get_if<AsyncSettle>(&op))
          emit("promise",
               string("runtime.") +
                   (t->kind == AsyncSettlement::kResolve ? "resolve"
                                                         : "reject") +
                   "(" + read(slot(t->state)) + ", " + read(slot(t->value)) +
                   ")");
        else
          require(std::holds_alternative<JumpOperation>(op) ||
                  std::holds_alternative<NoOperation>(op));
        auto n = s.next.at(0);
        if (heads.contains(n)) {
          save(n);
          go(n);
          break;
        }
        i = n;
      }
      auto handler = graph.at(first).catcher;
      out << "      case " << title(first) << ": " << (handler ? "try " : "")
          << "{\n"
          << lines.str() << "      }";
      if (handler)
        out << " catch (reason) { " << var(acc)
            << " = reason; stage = " << title(*handler) << "; continue; }";
      out << "\n";
    }
    std::ostringstream result;
    result << R"js({
  /* APPROXIMATE: synchronous entry and dynamic returns retained.
     Assumes initialized imports, undefined spare locals, standard globalThis, WeakMap, Promise
     and Reflect intrinsics, and no observation of async brands, auxiliary
     jobs or token prototypes. Repeated settlement requests reach the same
     Promise. JS may suppress later then lookups and rejection notifications. */
  const runtime = (() => {
    const states = new globalThis.WeakMap();
    return {
      enter() {
        const token = {};
        let resolve, reject;
        const promise = new globalThis.Promise((yes, no) => { resolve = yes; reject = no; });
        states.set(token, {promise, resolve, reject});
        return token;
      },
      resolve(token, value) {
        const state = states.get(token);
        state.resolve(value);
        return state.promise;
      },
      reject(token, reason) {
        const state = states.get(token);
        state.reject(reason);
        return state.promise;
      },
      suspend(token, value, resume) {
        let registering = true, failed = false, failure;
        (async () => {
          let payload, mode;
          try { payload = await value; mode = 2; }
          catch (reason) {
            if (registering) { failed = true; failure = reason; return; }
            payload = reason;
            mode = 1;
          }
          try { resume(payload, mode); }
          catch { /* Escapes from a resumed job do not settle the active promise. */ }
        })();
        registering = false;
        if (failed) throw failure;
        return states.get(token).promise;
      }
    };
  })();
)js";
    for (auto r : used)
      if (r == acc || r < frame.locals) result << "  let " << var(r) << ";\n";
    result << "  function run(stage) {\n    while (true) switch (stage) {\n"
           << out.str() << "    }\n  }\n  return run('start');\n}";
    return result.str();
  }
};
}  // namespace
struct DynamicAsync::Data {
  RouteInputIdentity identity;
  abc::EntityOffset method, record;
  FunctionOccurrence occurrence;
  ModuleOwnerId module;
  abc::MethodBody body;
  analysis::DynamicAsyncOwner activation;
  analysis::ExceptionDispatch dispatch;
  std::map<abc::PoolIndex, string> keys;
  std::map<Slot, std::pair<std::u16string, NameEvidence>> imports;
  std::map<Slot, std::uint64_t> reads;
  std::set<Id> reachable;
};
const RouteInputIdentity& DynamicAsync::Identity() const {
  return data_->identity;
}
abc::EntityOffset DynamicAsync::Method() const { return data_->method; }
abc::EntityOffset DynamicAsync::Record() const { return data_->record; }
const abc::MethodBody& DynamicAsync::Body() const { return data_->body; }
bool DynamicAsync::MatchesOwner(const FunctionContext& owner) const {
  return owner.Target() == Method() && owner.Identity() == Identity() &&
         owner.Occurrence() == data_->occurrence;
}
// Immutable, unedited graph scoped to this method and occurrence.
analysis::IrRevision DynamicAsync::Revision() const { return {}; }
analysis::CfgRevision DynamicAsync::Cfg() const { return {}; }
std::shared_ptr<const DynamicAsync> DynamicAsync::Read(
    const corpus::AbcFile& file, const abc::Header& header,
    const abc::MetadataIndex& index, const FunctionContext& owner,
    const RecordModuleContext& context, ModuleOwnerId module) {
  try {
    const auto& frame = owner.Frame();
    const auto& identity = owner.Identity();
    const auto& method = index.methods.at(owner.Position().value);
    require(owner.Callable() == CallableKind::kAsyncArrow &&
            owner.Mode() == Strictness::kStrict &&
            owner.Length() == frame.parameters && owner.CreationSite() &&
            !owner.Concurrent() && !owner.IsSendableFunction() &&
            !owner.PrivateFieldOwner() && !owner.ObjectDefinition() &&
            owner.ModuleDomain() == analysis::ModuleDomain::kOrdinary &&
            method.offset == owner.Target() && method.code &&
            method.owner_offset == context.record() &&
            identity.contract == SourceContract::kLanguageSourceV10 &&
            identity.profile == header.profile &&
            identity.file_size == file.Size() &&
            identity.abc_version == header.version);
    const auto call = take<abc::CallType>(
        abc::ReadCallType(file, header, index, method.annotations));
    require(frame == take<abc::FrameLayout>(abc::BuildFrameLayout(
                         method.code->registers, method.code->arguments,
                         abc::DecodeCallFlags(call.value))));
    auto body = take<abc::MethodBody>(
        abc::DecodeMethodBody(file, header.profile, *method.code));
    auto proof = take<analysis::DynamicAsyncOwner>(
        analysis::ProveDynamicAsyncOwner(body, header.profile, frame));
    auto dispatch = take<analysis::ExceptionDispatch>(
        analysis::BuildExceptionDispatch(body, header.profile));
    auto data = std::make_shared<Data>(
        Data{identity, method.offset, method.owner_offset, owner.Occurrence(),
             module, std::move(body), std::move(proof), std::move(dispatch)});
    auto table = context.ForOwner(file, method.owner_offset);
    require(table && data->body.instructions.size() < UINT32_MAX);
    auto inventory =
        take<SharedBindingNames>(RecordModuleNames::Get(context, file, header));
    auto text = [&](abc::PoolIndex slot) {
      const auto ref = take<abc::PoolReference>(
          abc::ResolvePoolReference(file, header, index, method.offset, slot,
                                    abc::PoolEntityKind::kString));
      return take<std::u16string>(
          abc::ReadStringEntity(file, header, ref.offset));
    };
    Lower plan{data->body, frame, data->keys};
    for (unsigned i = 0; i < frame.parameters; ++i)
      plan.parameters.push_back("arg" + to_string(i));
    plan.build(header.profile, data->activation.transfers, data->dispatch);
    std::optional<Slot> pending;
    for (const auto& [i, step] : plan.graph) {
      data->reachable.insert(i);
      if (step.wait) {
        require(!pending);
        for (auto j = i + 1; j < step.next.front(); ++j)
          data->reachable.insert(j);
        continue;
      }
      const auto& op = step.op->operation;
      for (auto input : step.inputs)
        if (input != acc && input >= frame.locals) {
          require(input >= frame.first_parameter.value &&
                  input < frame.registers);
          ++data->reads[input];
        }
      if (pending) {
        require(plan.incoming[i] == 1 && !plan.heads.contains(i));
        if (auto* guard = std::get_if<analysis::HoleGuard>(&op)) {
          const auto* name = std::get_if<analysis::HoleNameSlot>(&guard->name);
          require(name && slot(guard->value) == acc &&
                  text(name->slot) ==
                      take<std::u16string>(abc::ReadStringEntity(
                          file, header, table->imports.at(*pending).local)));
          pending.reset();
        } else {
          auto* copy = std::get_if<analysis::ScalarAssignment>(&op);
          auto* source =
              copy ? std::get_if<analysis::ScalarValue>(&copy->expression)
                   : nullptr;
          require(source &&
                  std::holds_alternative<analysis::Accumulator>(*source) &&
                  slot(copy->destination) < frame.locals);
        }
      } else if (const auto* load = std::get_if<analysis::ModuleLoad>(&op)) {
        const auto s = load->slot.value;
        require(analysis::IsEagerExternalValue(*load) &&
                s < table->imports.size());
        const auto request = table->imports[s].request.value;
        require(request < table->requests.size() &&
                (table->request_phases.empty() ||
                 table->request_phases.at(request) ==
                     abc::ModuleRequestPhase::kEager));
        data->imports.emplace(s, std::pair{inventory->imports.at(s),
                                           inventory->import_evidence.at(s)});
        plan.imports.emplace(s, "imported" + to_string(s));
        pending = s;
      } else if (const auto* property = std::get_if<analysis::NamedRead>(&op)) {
        data->keys.try_emplace(property->name, Key(text(property->name)));
      } else
        require(!std::holds_alternative<analysis::HoleGuard>(op));
    }
    require(!pending && !data->imports.empty() && !file.CheckReadConsistency());
    // Reject unsupported live computations before adding a family member.
    (void)plan.render();
    return std::shared_ptr<const DynamicAsync>(
        new DynamicAsync(std::move(data)));
  } catch (Unsupported) {
    return {};
  } catch (const std::out_of_range&) {
    return {};
  } catch (const std::bad_variant_access&) {
    return {};
  }
}
std::optional<FamilyMember> DynamicAsync::BuildMember(
    const FunctionContext& context, FunctionOwnerId owner,
    const CaptureCells& cells, std::shared_ptr<const DynamicAsync> self) const {
  if (self.get() != this || !MatchesOwner(context) ||
      cells.identity != Identity() || cells.child != Method() ||
      !cells.targets.empty() || cells.child_revision != Revision() ||
      cells.child_cfg != Cfg())
    return {};
  FamilyMember member{};
  member.dynamic = std::move(self);
  member.record = Record();
  member.incoming = cells;
  auto& tree = member.tree;
  auto& abi = member.abi.emplace();
  tree.identity = Identity();
  tree.method = Method();
  tree.owner = owner;
  tree.value_revision = member.flow.value_revision = Revision();
  tree.cfg_revision = member.flow.cfg_revision = Cfg();
  tree.callable = context.Callable();
  tree.strictness = context.Mode();
  tree.inferred_name = NameId{0};
  tree.names.emplace_back(context.Name());
  tree.module_scope = ScopeId{0};
  tree.scopes.push_back({ScopeKind::kModule, {}});
  tree.parameter_scope = {1};
  tree.scopes.push_back({ScopeKind::kParameters, tree.module_scope});
  tree.body_scope = {2};
  tree.scopes.push_back({ScopeKind::kFunctionBody, tree.parameter_scope});
  const auto add = [&](std::u16string name, ScopeId scope, BindingKind kind,
                       DeclarationKind decl, NameEvidence evidence) {
    NameId id{static_cast<unsigned>(tree.names.size())};
    SymbolId sym{static_cast<unsigned>(tree.symbols.size())};
    tree.names.push_back(std::move(name));
    tree.symbols.push_back({scope, id, kind, decl, evidence, {}});
    return sym;
  };
  std::set<std::u16string> names;
  for (auto& [slot, entry] : data_->imports) {
    names.insert(entry.first);
    auto sym = add(entry.first, *tree.module_scope, BindingKind::kModule,
                   DeclarationKind::kConst, entry.second);
    tree.modules.push_back(
        {sym, {data_->module, {slot}}, ModuleAccess::kReadOnly, false});
  }
  abi.length = context.Length();
  for (unsigned p = 0; p < context.Frame().parameters; ++p) {
    auto text = to_string(p + 1);
    auto name = u"arg" + std::u16string(text.begin(), text.end());
    while (!names.insert(name).second) name += u"_";
    auto sym =
        add(std::move(name), tree.parameter_scope, BindingKind::kParameter,
            DeclarationKind::kParameter, NameEvidence::kSynthesized);
    tree.parameters.push_back({sym, {}, false});
    auto found = data_->reads.find(context.Frame().first_parameter.value + p);
    auto count = found == data_->reads.end() ? 0 : found->second;
    abi.parameters.push_back({sym, {count, count}, 0});
  }
  // The explicit continuation owns all reachable sites. Positions are
  // block-granular, including the transfer's saved result and mode.
  tree.body = {0};
  tree.origins.push_back(EntryOrigin{});
  tree.statements.push_back({BlockStmt{tree.body_scope, 0, 0, {}}, {0}});
  auto& sources = member.sources.emplace();
  sources.input_sites = Body().instructions.size();
  for (unsigned i = 0; i < sources.input_sites; ++i) {
    tree.origins.push_back(OriginalSite{{i}, Body().instructions[i].offset});
    sources.occurrences.push_back(
        {{i},
         {i + 1},
         data_->reachable.contains(i)
             ? InstructionTarget{tree.body}
             : InstructionTarget{UnreachableInstruction{}}});
  }
  return member;
}
bool DynamicAsync::Covers(const FunctionTree& tree) const {
  if (tree.modules.size() != data_->imports.size() ||
      tree.parameters.size() != data_->occurrence.length ||
      tree.symbols.size() != tree.modules.size() + tree.parameters.size() ||
      tree.origins.size() != Body().instructions.size() + 1 ||
      tree.statements.size() != 1 || !tree.inferred_name ||
      tree.inferred_name->value >= tree.names.size())
    return false;
  const auto* block =
      std::get_if<BlockStmt>(&tree.statements.front().statement);
  if (!block || block->child_count || block->scope != tree.body_scope ||
      block->label || !tree.children.empty())
    return false;
  std::size_t n = 0;
  for (const auto& [slot, entry] : data_->imports) {
    const auto& m = tree.modules[n];
    const auto& symbol = tree.symbols[n];
    if (m.symbol.value != n || m.target.owner != data_->module ||
        m.target.symbol.value != slot || m.local ||
        m.access != ModuleAccess::kReadOnly ||
        symbol.name.value >= tree.names.size() ||
        symbol.kind != BindingKind::kModule ||
        tree.names[symbol.name.value] != entry.first)
      return false;
    ++n;
  }
  for (const auto& p : tree.parameters) {
    if (p.symbol.value != n || p.rest || p.initializer ||
        tree.symbols[n].kind != BindingKind::kParameter ||
        tree.symbols[n].name.value >= tree.names.size())
      return false;
    ++n;
  }
  for (std::size_t i = 0; i < Body().instructions.size(); ++i) {
    auto* site = std::get_if<OriginalSite>(&tree.origins[i + 1]);
    if (!site || site->site.value != i ||
        site->pc != Body().instructions[i].offset || site->original)
      return false;
  }
  return tree.identity == Identity() && tree.method == Method() &&
         tree.callable == CallableKind::kAsyncArrow &&
         tree.value_revision == Revision() && tree.cfg_revision == Cfg() &&
         tree.captures.empty() && tree.strictness == Strictness::kStrict &&
         tree.body.value == 0 && tree.expressions.empty();
}
std::optional<string> DynamicAsync::Render(
    const FunctionTree& tree, std::span<const string> names) const {
  if (!Covers(tree) || names.size() != tree.symbols.size()) return {};
  try {
    Lower plan{Body(), data_->occurrence.frame, data_->keys};
    plan.reserved = {"globalThis",   "runtime", "stage",   "run",
                     "pendingValue", "resumed", "outcome", "reason"};
    for (const auto& name : names) require(plan.reserved.insert(name).second);
    for (auto& p : tree.parameters)
      plan.parameters.push_back(names[p.symbol.value]);
    for (auto& m : tree.modules) {
      require(m.target.owner == data_->module &&
              data_->imports.contains(m.target.symbol.value) && !m.local);
      plan.imports.emplace(m.target.symbol.value, names[m.symbol.value]);
    }
    plan.build(Identity().profile, data_->activation.transfers,
               data_->dispatch);
    return plan.render();
  } catch (Unsupported) {
    return {};
  } catch (const std::out_of_range&) {
    return {};
  } catch (const std::bad_variant_access&) {
    return {};
  }
}
}  // namespace abcd::source
