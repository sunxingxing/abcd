// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0
#include "derived_activation.h"

#include "semantic_operation.h"
#include "abcd/analysis/exception_flow.h"
#include "abcd/analysis/branch_condition.h"
#include "abcd/analysis/register_ssa.h"
#include <bit>
#include <map>
#include <stdexcept>

namespace abcd::analysis {
namespace {
using O = abc::Opcode;
struct Refuse {};
void Check(bool b) {
  if (!b) throw Refuse{};
}
enum class Kind { Unknown, Integer, Boolean, Entry, Constructor, Rest, Latest, Internal };
struct Value {
  Kind kind = Kind::Unknown;
  std::int32_t data = 0;
  bool operator==(const Value&) const = default;
  bool Number() const { return kind == Kind::Integer || kind == Kind::Boolean; }
};
enum class Phase { Initial, Fresh, Seeded, Constructed, Checked, Bound };
struct Point {
  const ExceptionNode* before = nullptr;
  const ExceptionNode* commit = nullptr;
  bool visited = false;
  bool binding = false;
  std::optional<BlockId> block;
};
struct Entry {
  Value acc;
  std::map<std::uint32_t, Value> locals;
  Value Read(std::uint32_t reg) const {
    const auto it = locals.find(reg);
    return it == locals.end() ? Value{} : it->second;
  }
  bool Latest(ScalarSlot slot) const {
    const auto* reg = std::get_if<abc::RegisterId>(&slot);
    return (reg ? Read(reg->value) : acc).kind == Kind::Latest;
  }
};

class Activation {
 public:
  Activation(const abc::MethodBody& body, const abc::FrameLayout& frame, const ExceptionFlow& flow)
      : body_(body), frame_(frame), flow_(flow), points_(body.instructions.size()) {
    Check(flow.instructions.size() == points_.size());
    for (const auto& node : flow.nodes) {
      auto& point = points_.at(node.instruction.value);
      if (node.phase == ExceptionPhase::kBefore) point.before = &node;
      if (node.phase == ExceptionPhase::kCommit) point.commit = &node;
    }
  }
  ActivationProof Prove() {
    const auto first = Bind();
    ProveBound(first);
    return std::move(proof_);
  }

 private:
  const abc::MethodBody& body_;
  const abc::FrameLayout& frame_;
  const ExceptionFlow& flow_;
  std::vector<Point> points_;
  Entry entry_;
  ActivationProof proof_{};

  // An exception that escapes this method terminates this execution. An
  // in-method exceptional continuation is permitted only for a guard whose
  // predicate is proved below. No other handler edge is silently discarded.
  void Validate(std::uint32_t i, bool binding) const {
    const auto& point = points_[i];
    const auto& ins = flow_.instructions[i];
    const auto op = body_.instructions[i].decoded.opcode;
    Check(point.before && point.commit);
    const auto& event = *point.before;
    Check(!event.exception || !event.exception->target || IsSemanticOperation<SuperCheck>(ins.operation));
    if (op != O::kTHROW_PREF_NONE) {
      Check(event.successor_count && event.successors[0].kind == ExceptionArcKind::kNormal &&
            &flow_.nodes.at(event.successors[0].target.value) == point.commit);
    }
    const auto& effect = ins.effects.normal_registers;
    Check(!effect.range);
    for (unsigned n = 0; n < effect.read_count; ++n) {
      if (const auto* reg = std::get_if<abc::RegisterId>(&effect.reads[n])) {
        Check(reg->value < frame_.registers);
        Check(reg->value < frame_.locals || (binding && op == O::kLDA_V8));
        if (binding && entry_.Read(reg->value).kind == Kind::Rest) Check(op == O::kSUPERCALLSPREAD_IMM8_V8);
      }
    }
    if (effect.write)
      if (const auto* reg = std::get_if<abc::RegisterId>(&*effect.write)) Check(reg->value < frame_.locals);
  }

  std::uint32_t Next(const ExceptionArc& arc) const {
    const auto& target = flow_.nodes.at(arc.target.value);
    Check(target.phase == ExceptionPhase::kBefore && target.instruction.value < points_.size());
    return target.instruction.value;
  }

  // Follow a unique normal trace to the first successful binding. It may
  // contain opaque calls, but no decision may rely on one of their results.
  // The binding corridor itself is branch-free, with no escaping creation.
  std::uint32_t Bind() {
    auto phase = Phase::Initial;
    auto& acc = entry_.acc;
    std::uint32_t i = 0;
    while (phase != Phase::Bound) {
      auto& point = points_.at(i);
      Check(!point.visited);
      point.visited = true;
      const bool open = phase != Phase::Initial;
      point.binding = open;
      Validate(i, open);
      const auto& ins = body_.instructions[i];
      const auto pc = ins.offset;
      const auto& d = ins.decoded;
      const auto op = d.opcode;
      const auto arg = [&](unsigned n) {
        Check(n < d.operand_count && d.operands[n].raw_bits <= UINT32_MAX);
        return static_cast<std::uint32_t>(d.operands[n].raw_bits);
      };
      const auto& semantic = flow_.instructions[i].operation;
      std::optional<bool> branch;
      if (const auto* push = std::get_if<PushEnvironment>(&semantic)) {
        Check(!open && push->slots == 1 && !push->scope);
        proof_.allocation = pc;
        // On EVERY execution, the only identities that may reach the commit
        // are those re-established after this point.
        entry_.locals.clear();
        acc = {Kind::Internal};
        phase = Phase::Fresh;
      } else if (auto* write = std::get_if<LexicalStore>(&semantic)) {
        Check(!write->address.depth.value && !write->address.slot.value &&
              std::holds_alternative<Accumulator>(write->value));
        if (phase == Phase::Fresh) {
          Check(acc.kind == Kind::Entry);
          phase = Phase::Seeded;
        } else {
          Check(phase == Phase::Checked && acc.kind == Kind::Latest);
          proof_.commit = pc;
          phase = Phase::Bound;
        }
      } else if (auto* read = std::get_if<LexicalLoad>(&semantic)) {
        Check(phase == Phase::Constructed && !read->address.depth.value && !read->address.slot.value);
        acc = {Kind::Entry};
      } else if (auto* guard = std::get_if<SuperCheck>(&semantic)) {
        Check(guard->kind == SuperCheckKind::kRequireUninitialized && phase == Phase::Constructed &&
              acc.kind == Kind::Entry);
        proof_.binding_check = pc;
        phase = Phase::Checked;
      } else
        switch (op) {
          case O::kNOP:
            break;
          case O::kLDA_V8:
            if (arg(0) == frame_.this_value->value && phase == Phase::Fresh)
              acc = {Kind::Entry};
            else if (arg(0) == frame_.function->value && phase == Phase::Seeded)
              acc = {Kind::Constructor};
            else {
              Check(arg(0) < frame_.locals);
              acc = entry_.Read(arg(0));
            }
            break;
          case O::kSTA_V8:
            Check(arg(0) < frame_.locals && acc.kind != Kind::Internal && acc.kind != Kind::Entry &&
                  acc.kind != Kind::Constructor);
            entry_.locals[arg(0)] = acc;
            break;
          case O::kCOPYRESTARGS_IMM8:
            Check(phase == Phase::Seeded && arg(0) == 0);
            acc = {Kind::Rest};
            break;
          case O::kSUPERCALLSPREAD_IMM8_V8:
            Check(phase == Phase::Seeded && acc.kind == Kind::Constructor && arg(1) < frame_.locals &&
                  entry_.Read(arg(1)).kind == Kind::Rest);
            proof_.call = pc;
            entry_.locals.clear();
            acc = {Kind::Latest};
            phase = Phase::Constructed;
            break;
          case O::kLDAI_IMM32:
            Check(!open);
            acc = {Kind::Integer, std::bit_cast<std::int32_t>(arg(0))};
            break;
          case O::kLDTRUE:
          case O::kLDFALSE:
            Check(!open);
            acc = {Kind::Boolean, op == O::kLDTRUE};
            break;
          case O::kSTRICTNOTEQ_IMM8_V8:
          case O::kSTRICTEQ_IMM8_V8: {
            Check(!open && arg(1) < frame_.locals);
            const auto left = entry_.Read(arg(1));
            acc = left.Number() && acc.Number()
                      ? Value{Kind::Boolean, (left == acc) == (op == O::kSTRICTEQ_IMM8_V8)}
                      : Value{};
            break;
          }
          case O::kJMP_IMM8:
          case O::kJMP_IMM16:
          case O::kJMP_IMM32:
            Check(!open);
            break;
          case O::kJEQZ_IMM8:
          case O::kJEQZ_IMM16:
          case O::kJEQZ_IMM32:
          case O::kJNEZ_IMM8:
          case O::kJNEZ_IMM16:
          case O::kJNEZ_IMM32: {
            Check(!open);
            const auto lifted = LiftBranchCondition(d);
            const auto* test = std::get_if<UnaryExpression>(&lifted);
            Check(test && acc.Number() && std::holds_alternative<Accumulator>(test->input));
            Check(test->op == UnaryOperator::kFalseOrZero || test->op == UnaryOperator::kTrueOrNonzeroNumber);
            branch = (acc.data == 0) == (test->op == UnaryOperator::kFalseOrZero);
            proof_.first_only.push_back({pc, *branch});
            break;
          }
          case O::kLDEXTERNALMODULEVAR_IMM8:
          case O::kLDOBJBYNAME_IMM8_ID16:
          case O::kCALLTHIS2_IMM8_V8_V8_V8:
          case O::kSTOBJBYNAME_IMM8_ID16_V8:
          case O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16:
            Check(!open);
            acc = {};
            break;
          default:
            throw Refuse{};
        }
      const auto& commit = *point.commit;
      std::optional<std::uint32_t> next;
      for (unsigned e = 0; e < commit.successor_count; ++e) {
        const auto& arc = commit.successors[e];
        if (branch && *branch != (arc.kind == ExceptionArcKind::kTaken)) continue;
        Check(!next);
        next = Next(arc);
      }
      Check(next.has_value());
      i = *next;
    }
    return i;
  }

  enum class Source { Unknown, Copy, Receiver, Required };

  // One iteration ends at the next allocation. The new activation is proved
  // from empty aliases by Bind, never by a Phi carrying the old receiver.
  // Instructions before the allocation are ordinary post-binding instructions
  // on later visits, so none of first_only applies here.
  void ProveBound(std::uint32_t first) {
    std::vector<std::uint32_t> order;
    const auto add = [&](std::uint32_t i) {
      auto& block = points_[i].block;
      if (!block) {
        block = BlockId{static_cast<std::uint32_t>(order.size())};
        order.push_back(i);
      }
      return *block;
    };
    add(first);
    NormalFlow graph;
    std::vector<RegisterSite> sites;
    std::vector<Source> sources;
    for (std::size_t position = 0; position < order.size(); ++position) {
      const auto i = order[position];
      const auto& point = points_[i];
      Check(!point.binding);
      const auto& ins = body_.instructions[i];
      const auto& operation = flow_.instructions[i].operation;
      const auto op = ins.decoded.opcode;
      const auto pc = ins.offset;
      auto& block = graph.blocks.emplace_back();
      block.begin = block.end = pc;
      block.first_instruction = static_cast<std::uint32_t>(position);
      block.instruction_count = 1;
      auto& effect = sites.emplace_back(RegisterSite{pc, {}}).effect;
      auto& source = sources.emplace_back(Source::Unknown);
      if (pc == proof_.allocation) {
        proof_.may_repeat = true;
        continue;
      }
      Validate(i, false);
      // Only the dependency slice for receiver identity is staged. Other
      // effects remain on the original graph; opaque values kill identity.
      if (const auto* load = std::get_if<LexicalLoad>(&operation)) {
        Check(!load->address.slot.value && !load->address.depth.value);
        effect.write = Accumulator{};
        source = Source::Receiver;
      } else if (const auto* guard = std::get_if<SuperCheck>(&operation)) {
        Check(guard->kind == SuperCheckKind::kRequireInitialized);
        proof_.initialized_checks.push_back(pc);
        source = Source::Required;
      } else
        switch (op) {
          case O::kRETURN:
          case O::kTHROW_PREF_NONE:
            (op == O::kRETURN ? proof_.returns : proof_.throws).push_back(pc);
            source = Source::Required;
            break;
          case O::kLDA_V8:
          case O::kSTA_V8:
            effect = flow_.instructions[i].effects.normal_registers;
            Check(effect.read_count == 1 && effect.write);
            source = Source::Copy;
            break;
          case O::kNOP:
          case O::kJMP_IMM8:
          case O::kJMP_IMM16:
          case O::kJMP_IMM32:
          case O::kJEQZ_IMM8:
          case O::kJEQZ_IMM16:
          case O::kJEQZ_IMM32:
          case O::kJNEZ_IMM8:
          case O::kJNEZ_IMM16:
          case O::kJNEZ_IMM32:
            break;
          case O::kDEFINEFUNC_IMM8_ID16_IMM8:
            proof_.requires_read_only_child.push_back(pc);
            [[fallthrough]];
          case O::kLDAI_IMM32:
          case O::kLDTRUE:
          case O::kLDFALSE:
          case O::kSTRICTNOTEQ_IMM8_V8:
          case O::kSTRICTEQ_IMM8_V8:
          case O::kLDEXTERNALMODULEVAR_IMM8:
          case O::kLDOBJBYNAME_IMM8_ID16:
          case O::kCALLTHIS2_IMM8_V8_V8_V8:
          case O::kSTOBJBYNAME_IMM8_ID16_V8:
          case O::kTHROW_UNDEFINEDIFHOLEWITHNAME_PREF_ID16:
            effect.write = Accumulator{};
            break;
          default:
            throw Refuse{};
        }
      if (source == Source::Required) effect.reads[effect.read_count++] = Accumulator{};
      if (op == O::kRETURN || op == O::kTHROW_PREF_NONE) continue;
      const auto& node = *point.commit;
      Check(node.successor_count > 0);
      for (unsigned e = 0; e < node.successor_count; ++e) {
        const auto& edge = node.successors[e];
        const auto kind =
            edge.kind == ExceptionArcKind::kTaken ? FlowEdgeKind::kTaken : FlowEdgeKind::kFallthrough;
        block.successors[block.successor_count++] = {add(Next(edge)), kind};
      }
    }
    Check(!proof_.returns.empty());
    const auto built = RegisterSsa::BuildSites(sites, graph, frame_.registers);
    const auto* ssa = std::get_if<RegisterSsa>(&built);
    Check(ssa != nullptr);
    VerifyInputs(*ssa, sources);
  }

  // Every finite execution of a demanded use ends at a reaching definition
  // or invocation of this region. Follow every Phi input, including the
  // entry edge of a loop-header Phi. No cyclic dependency can hide a bad
  // incoming value. Queue each SSA value once across ALL demands.
  void VerifyInputs(const RegisterSsa& ssa, std::span<const Source> sources) const {
    std::vector<bool> seen(ssa.ValueCount());
    std::vector<SsaValueId> work;
    const auto visit = [&](SsaValueId id) {
      Check(id.value < seen.size());
      if (!seen[id.value]) {
        seen[id.value] = true;
        work.push_back(id);
      }
    };
    const auto read = [&](InstructionId site) {
      const auto inputs = ssa.Reads(site);
      Check(inputs.size() == 1);
      visit(inputs.front().value);
    };
    for (std::size_t i = 0; i < sources.size(); ++i)
      if (sources[i] == Source::Required) read({static_cast<std::uint32_t>(i)});
    for (std::size_t n = 0; n < work.size(); ++n) {
      const auto id = work[n];
      const auto value = ssa.ValueAt(id.value);
      if (const auto* def = std::get_if<InstructionValue>(&value.origin)) {
        const auto site = def->instruction;
        Check(site.value < sources.size());
        if (sources[site.value] == Source::Copy)
          read(site);
        else
          Check(sources[site.value] == Source::Receiver);
      } else if (std::holds_alternative<PhiValue>(value.origin)) {
        const auto incoming = ssa.Inputs(id);
        Check(!incoming.empty());
        for (const auto& input : incoming) visit(input.value);
      } else {
        Check(entry_.Latest(value.slot));
      }
    }
  }
};
}  // namespace

std::optional<ActivationProof> AnalyzeActivations(const abc::MethodBody& body, const abc::FrameLayout& frame,
                                                  abc::ProfileId profile) {
  try {
    if (frame.locals > frame.registers || body.instructions.empty()) return {};
    const auto expected = abc::BuildFrameLayout(frame.locals, frame.registers - frame.locals,
                                                {true, true, frame.extra_arguments, true});
    if (!std::get_if<abc::FrameLayout>(&expected) || std::get<abc::FrameLayout>(expected) != frame) return {};
    const auto built = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
    const auto* flow = std::get_if<ExceptionFlow>(&built);
    if (!flow) return {};
    return Activation(body, frame, *flow).Prove();
  } catch (Refuse) {
    return {};
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  } catch (const std::out_of_range&) {
    return {};
  }
}
std::optional<ActivationReads> ReadOnlyActivationLeaf(const abc::MethodBody& body,
                                                      const abc::FrameLayout& frame, abc::ProfileId profile) {
  try {
    if (frame.locals > frame.registers) return {};
    const auto lifted = BuildExceptionFlow(body, profile, frame.registers, {}, &frame);
    const auto* flow = std::get_if<ExceptionFlow>(&lifted);
    if (!flow) return {};
    ActivationReads reads;
    for (const auto& ins : flow->instructions) {
      const auto& op = ins.operation;
      if (auto* read = std::get_if<LexicalLoad>(&op)) {
        if (read->address.depth.value > 1 || read->address.slot.value != 0) return {};
        (read->address.depth.value ? reads.previous : reads.local).push_back(ins.pc);
        continue;
      }
      if (const auto* global = std::get_if<GlobalAccess>(&op)) {
        if (global->operation != GlobalOp::kReadName) return {};
        reads.global_names.push_back(global->name);
        continue;
      }
      if (IsSemanticOperation<NoOperation>(op) || IsSemanticOperation<ScalarAssignment>(op) ||
          IsSemanticOperation<NamedRead>(op) || IsSemanticOperation<ModuleLoad>(op) ||
          IsSemanticOperation<HoleGuard>(op) ||
          IsSemanticOperation<BranchOperation>(op) || IsSemanticOperation<JumpOperation>(op) ||
          IsSemanticOperation<ReturnOperation>(op) || IsSemanticOperation<StringLoad>(op) ||
          IsSemanticOperation<OrdinaryCall>(op) || IsSemanticOperation<ReceiverCall>(op) ||
          IsSemanticOperation<ThrowOperation>(op))
        continue;
      return {};
    }
    return reads;
  } catch (const std::bad_alloc&) {
    return {};
  } catch (const std::length_error&) {
    return {};
  }
}
}  // namespace abcd::analysis
