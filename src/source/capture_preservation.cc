// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "abcd/source/capture_preservation.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>
#include <new>
#include <set>
#include <stdexcept>
#include <tuple>
#include <type_traits>

#include "abcd/abc/call_type.h"
#include "abcd/abc/class_buffer.h"
#include "abcd/abc/literal_array.h"
#include "abcd/abc/method_target.h"
#include "abcd/analysis/detail/register_identities.h"
#include "abcd/analysis/detail/register_transport.h"
#include "abcd/analysis/environment_frames.h"
#include "abcd/analysis/exception_ssa.h"
#include "abcd/analysis/non_executable.h"
#include "abcd/source/source_contract.h"
#include "../analysis/capture_flow.h"
#include "../analysis/skipped_branches.h"
#include "object_buffer.h"
#include "instance_initialization.h"
#include "tree_checks.h"

namespace abcd::source {
namespace {
// A brand check produces an unused accumulator value. A later template
// load can reuse that evaluation point only if all arrivals carry this
// exact result and no use can observe its replacement. Reuse capture SSA
// and the original graph, including exceptions, without a second solve.
struct TemplateRead {
  analysis::CapturedDepth depth;
  analysis::PrivateMethodLoad load;
  std::uint32_t binding_site;
};
template<class Flow, class Ssa, class Environments, class OriginalSite>
std::vector<std::optional<TemplateRead>> TemplateReads(const Flow& flow, const Ssa& ssa,
    const Environments& environments, std::span<const analysis::SemanticInstruction> instructions,
    OriginalSite original_site) {
  using namespace analysis;
  using Value = std::optional<SsaValueId>;
  constexpr bool normal = std::is_same_v<Flow, NormalFlow>;
  const auto& nodes = [&]() -> const auto& {
    if constexpr (normal) return flow.blocks;
    else return flow.nodes;
  }();
  struct Arrival { bool seen = false; Value value; };
  std::vector<Arrival> entries(nodes.size());
  std::vector<Value> before(environments.before.size());
  std::vector<std::uint32_t> pending;
  const auto join = [&](std::uint32_t id, Value value) {
    auto& entry = entries[id];
    if (entry.seen && (!entry.value || entry.value == value)) return;
    entry.value = entry.seen ? Value{} : value;
    entry.seen = true;
    pending.push_back(id);
  };
  if (!nodes.empty()) join(0,{});
  for (std::size_t n = 0; n < pending.size(); ++n) {
    const auto id = pending[n];
    const auto& node = nodes[id];
    auto value = entries[id].value;
    const auto transfer = [&](std::uint32_t site) {
      before[site] = value;
      if (const auto write = ssa.Write({site});
          write && std::holds_alternative<Accumulator>(ssa.Values()[write->value].slot))
        value = write;
    };
    if constexpr (normal) {
      for (std::uint32_t j = 0; j < node.instruction_count; ++j) transfer(node.first_instruction + j);
    } else {
      transfer(id);
    }
    for (const auto& edge : std::span(node.successors).first(node.successor_count)) {
      if constexpr (normal) join(edge.target.value, edge.kind == FlowEdgeKind::kResume ? Value{} : value);
      else join(edge.target.value, edge.kind == ExceptionArcKind::kException ? Value{} : value);
    }
  }
  std::vector<bool> observed(ssa.Values().size());
  for (const auto& read : ssa.AllReads()) observed[read.value.value] = true;
  for (std::uint32_t i = 0; i < ssa.Values().size(); ++i)
    if (std::holds_alternative<PhiValue>(ssa.Values()[i].origin))
      for (const auto& input : ssa.Inputs({i})) observed[input.value.value] = true;
  std::vector<std::optional<TemplateRead>> result(ssa.Values().size());
  for (const auto& binding : environments.bindings) {
    const auto at = binding.instruction;
    const auto value = before[at];
    if (!value || observed[value->value]) continue;
    const auto site = original_site(InstructionId{at});
    if (!site) continue;
    const auto& instruction = instructions[site->value];
    const auto* load = std::get_if<LexicalLoad>(&instruction.operation);
    const auto* depth = std::get_if<CapturedDepth>(&binding.binding.environment);
    if (!load || !depth) continue;
    auto& selected = result[value->value];
    if (selected) {
      observed[value->value] = true;
      selected.reset();
    } else selected = TemplateRead{*depth,{instruction.pc,load->address},at};
  }
  return result;
}

enum class State : std::uint8_t { kQueued, kQueuedConstructor, kKnown, kUnknown };
struct Dependency {
  abc::MethodPosition parent, child;
  analysis::CaptureChain chain;
};
enum class CellAccessKind { kWrite, kRead };
struct CellAccess {
  abc::MethodPosition method;
  CellAccessKind kind;
  analysis::CapturedSlot cell;
  std::optional<std::uint16_t> private_key = {};
};
auto Key(analysis::CapturedSlot cell) {
  return std::tuple(cell.depth.value, cell.slot.value);
}
struct Root {
  abc::CodeOffset pc;
  std::size_t begin;
  std::size_t end;
};
SourceFailure Resource() { return {SourceError::kResourceLimit, {}}; }
bool Exhausted(const analysis::SemanticFailure& failure) {
  if (failure.kind == analysis::SemanticError::kResourceLimit) return true;
  return std::visit([](const auto& cause) {
    using T = std::decay_t<decltype(cause)>;
    if constexpr (std::is_same_v<T, analysis::RegisterUseFailure>)
      return cause.kind == analysis::RegisterUseError::kWorkLimit;
    else if constexpr (requires { T::kWorkLimit; })
      return cause == T::kWorkLimit;
    else return false;
  }, failure.ssa_cause);
}

struct CellAccessOrder {
  bool operator()(const CellAccess& left, const CellAccess& right) const {
    return std::tuple(left.method, left.kind, Key(left.cell), left.private_key) <
           std::tuple(right.method, right.kind, Key(right.cell), right.private_key);
  }
};

class CaptureProof {
 public:
  CaptureProof(const MethodConstants& constants, const abc::MethodLookup* methods,
               CaptureDetail detail,
               std::vector<CapturedBaseInitializer>* initializers)
      : constants_(constants), methods_(methods), detail_(detail), initializers_(initializers) {}

  CapturePreservations Build(const abc::MethodBody& body) {
    roots_.reserve(body.instructions.size());
    for (const auto& instruction : body.instructions) {
      const auto begin = root_targets_.size();
      const auto creation = analysis::LiftFunctionCreation(instruction.decoded);
      if (const auto* function = std::get_if<analysis::FunctionCreation>(&creation)) {
        if (const auto target = Target(constants_.method, *function)) {
          RootTarget(*target);
          roots_.push_back({instruction.offset, begin, root_targets_.size()});
        }
      } else if (const auto lifted = analysis::LiftClassCreation(instruction.decoded);
                 std::holds_alternative<analysis::ClassCreation>(lifted)) {
        const auto first_member = buffered_members_.size();
        std::optional<abc::MethodPosition> constructor;
        if (ClassTargets(constants_.method, std::get<analysis::ClassCreation>(lifted),
                         [&](auto target, std::optional<std::uint32_t> property) {
                           RootTarget(target);
                           if (detail_ != CaptureDetail::kPrivateAccesses) return;
                           if (property)
                             buffered_members_.push_back(BufferedMemberOccurrence{instruction.offset, target, *property});
                           else if (initializers_)
                             constructor = target;
                         })) {
          if (constructor) states_.at(*constructor) = State::kQueuedConstructor;
          roots_.push_back({instruction.offset, begin, root_targets_.size()});
        } else {
          root_targets_.resize(begin);
          buffered_members_.resize(first_member);
        }
      } else if (const auto lifted = analysis::LiftPrivateProperty(instruction.decoded, 0);
                 std::holds_alternative<analysis::CreatePrivateNames>(lifted)) {
        if (PrivateTargets(constants_.method, std::get<analysis::CreatePrivateNames>(lifted),
                           [&](auto target) { RootTarget(target); }))
          roots_.push_back({instruction.offset, begin, root_targets_.size()});
        else
          root_targets_.resize(begin);
      } else if (const auto lifted = analysis::LiftObjectCreation(instruction.decoded);
                 std::holds_alternative<analysis::BufferedObjectCreation>(lifted)) {
        if (ObjectTargets(constants_.method, instruction.offset,
                          std::get<analysis::BufferedObjectCreation>(lifted),
                          [&](auto target) { RootTarget(target); }))
          roots_.push_back({instruction.offset, begin, root_targets_.size()});
        else
          root_targets_.resize(begin);
      } else if (const auto lifted = analysis::LiftArrayCreation(instruction.decoded);
                 std::holds_alternative<analysis::BufferedArrayCreation>(lifted)) {
        if (PrimitiveBuffer(constants_.method,
                            std::get<analysis::BufferedArrayCreation>(lifted).literal))
          roots_.push_back({instruction.offset, begin, begin});
      }
    }
    for (std::size_t cursor = 0; cursor < pending_.size(); ++cursor) {
      const auto target = pending_[cursor];
      auto& state = states_.at(target);
      state = Inspect(target, state == State::kQueuedConstructor) ? State::kKnown : State::kUnknown;
    }
    const auto edge_key = [](const Dependency& edge) {
      return std::tuple(edge.child, edge.parent, edge.chain.locals, edge.chain.outer.value);
    };
    std::sort(edges_.begin(), edges_.end(), [&](const auto& a, const auto& b) {
      return edge_key(a) < edge_key(b);
    });
    edges_.erase(std::unique(edges_.begin(), edges_.end(), [&](const auto& a, const auto& b) {
      return edge_key(a) == edge_key(b);
    }), edges_.end());
    pending_.clear();
    for (const auto& [target, state] : states_) {
      if (state == State::kUnknown) pending_.push_back(target);
    }
    PropagateUnknown();
    // Each (method, access, depth, slot) is propagated once. A child access landing
    // in its creator's private invocation does not escape to that
    // creator's caller. An unknown child still invalidates the summary.
    const bool can_grow = std::ranges::any_of(edges_, [](const Dependency& edge) {
      return edge.chain.outer.value > edge.chain.locals;
    });
    std::vector<std::size_t> predecessors;
    if (can_grow) predecessors.resize(access_queue_.size(), SIZE_MAX);
    for (std::size_t cursor = 0; cursor < access_queue_.size(); ++cursor) {
      const auto access = access_queue_[cursor];
      if (states_.at(access.method) == State::kUnknown) continue;
      for (auto edge = Parents(access.method);
           edge != edges_.end() && edge->child == access.method; ++edge) {
        if (states_.at(edge->parent) == State::kUnknown ||
            access.cell.depth.value < edge->chain.locals) continue;
        const auto remaining = access.cell.depth.value - edge->chain.locals;
        if (remaining > UINT32_MAX - edge->chain.outer.value) {
          states_.at(edge->parent) = State::kUnknown;
          pending_.push_back(edge->parent);
          continue;
        }
        const auto depth = remaining + edge->chain.outer.value;
        const CellAccess next{edge->parent, access.kind, {{depth}, access.cell.slot}, access.private_key};
        const auto [position, added] = accesses_.insert(next);
        if (!added) continue;
        if (can_grow) {
          const bool seen = position != accesses_.begin() && std::prev(position)->method == next.method;
          for (auto at = seen ? cursor : SIZE_MAX; at != SIZE_MAX; at = predecessors[at]) {
            const auto& prior = access_queue_[at];
            if (prior.method == next.method && prior.cell.depth.value < depth) {
              states_.at(next.method) = State::kUnknown;
              pending_.push_back(next.method);
              break;
            }
          }
          if (states_.at(next.method) == State::kUnknown) continue;
          predecessors.push_back(cursor);
        }
        access_queue_.push_back(next);
      }
    }
    PropagateUnknown();
    CapturePreservations result;
    std::erase_if(private_accesses_, [&](const auto& access) {
      return states_.at(access.method) != State::kKnown;
    });
    std::ranges::sort(private_accesses_, [&](const auto& a, const auto& b) {
      return std::pair(a.method,a.pc) < std::pair(b.method,b.pc);
    });
    result.private_accesses = std::move(private_accesses_);
    result.sites.reserve(roots_.size());
    for (const auto& root : roots_) {
      bool known = true;
      for (auto i = root.begin; i < root.end; ++i) {
        known &= states_.at(root_targets_[i]) == State::kKnown;
      }
      if (!known) continue;
      analysis::CapturePreservation effect{root.pc, {}};
      for (auto i = root.begin; i < root.end; ++i) {
        const auto target = root_targets_[i];
        if (!result.private_accesses.empty()) {
          const auto found = std::ranges::lower_bound(result.private_accesses,target,
              [&](auto a, auto b) { return a < b; }, &CapturedPrivateAccess::method);
          if (found != result.private_accesses.end() && found->method == target)
            result.private_targets.push_back(PrivateCaptureTarget{root.pc,target});
        }
        for (auto at = accesses_.lower_bound({target, CellAccessKind::kWrite, {}});
             at != accesses_.end() && at->method == target; ++at) {
          if (at->kind == CellAccessKind::kWrite) effect.writes.push_back(at->cell);
          else result.lexical_reads.push_back(CapturedLexicalRead{root.pc,at->cell,at->private_key});
        }
      }
      std::sort(effect.writes.begin(), effect.writes.end(), [&](auto a, auto b) {
        return Key(a) < Key(b);
      });
      effect.writes.erase(std::unique(effect.writes.begin(), effect.writes.end(),
          [&](auto a, auto b) { return Key(a) == Key(b); }), effect.writes.end());
      result.sites.push_back(std::move(effect));
    }
    const auto target_key = [](const auto& site) { return std::pair(site.creation,site.method); };
    std::ranges::sort(result.private_targets,[&](auto a, auto b) { return a < b; },target_key);
    const auto duplicates = std::ranges::unique(result.private_targets,
        [&](auto a, auto b) { return a == b; },target_key);
    result.private_targets.erase(duplicates.begin(),duplicates.end());
    const auto read_key = [](const auto& read) { return std::tuple(read.creation,Key(read.cell),read.private_key); };
    std::ranges::sort(result.lexical_reads,[&](auto a, auto b) { return a < b; },read_key);
    const auto repeated = std::ranges::unique(result.lexical_reads,
        [&](auto a, auto b) { return a == b; },read_key);
    result.lexical_reads.erase(repeated.begin(),repeated.end());
    // Raw instructions and the decoded buffer provide occurrence order.
    result.buffered_members = std::move(buffered_members_);
    if (initializers_ && !base_initializers_.empty()) {
      std::erase_if(base_initializers_, [&](const auto& item) {
        return states_.at(item.constructor) != State::kKnown;
      });
      std::ranges::sort(base_initializers_, [&](auto a, auto b) { return a < b; },
                        &CapturedBaseInitializer::constructor);
      *initializers_ = std::move(base_initializers_);
    }
    return result;
  }

 private:
  std::vector<Dependency>::iterator Parents(abc::MethodPosition child) {
    return std::lower_bound(edges_.begin(), edges_.end(), child,
        [&](auto item, auto key) { return item.child < key; });
  }
  void PropagateUnknown() {
    for (std::size_t cursor = 0; cursor < pending_.size(); ++cursor) {
      const auto child = pending_[cursor];
      for (auto edge = Parents(child); edge != edges_.end() && edge->child == child; ++edge) {
        auto& state = states_.at(edge->parent);
        if (state == State::kUnknown) continue;
        state = State::kUnknown;
        pending_.push_back(edge->parent);
      }
    }
    pending_.clear();
  }
  void RecordAccess(CellAccess access) {
    if (accesses_.insert(access).second) access_queue_.push_back(access);
  }
  void Edge(abc::MethodPosition parent, abc::MethodPosition child,
            analysis::CaptureChain chain) {
    edges_.push_back(Dependency{parent, child, chain});
  }
  std::optional<abc::MethodPosition> Target(
      abc::EntityOffset caller, const analysis::FunctionCreation& creation) {
    // Both pinned DEFINEFUNC and DEFINEMETHOD capture the current lexical
    // environment. Their different home-object inputs do not grant read-only
    // status; every reachable body is still checked for captured stores.
    switch (creation.kind) {
      case analysis::CreationKind::kFunction:
        if (creation.home_object != analysis::HomeObjectInput::kCurrentFunction) return {};
        break;
      case analysis::CreationKind::kMethod:
        if (creation.home_object != analysis::HomeObjectInput::kAccumulator) return {};
        break;
    }
    return Target(caller, creation.method);
  }
  std::optional<abc::MethodPosition> Target(abc::EntityOffset caller, abc::PoolIndex slot) {
    if (!methods_) return {};
    const auto resolved = abc::ResolveMethodTarget(constants_.file, constants_.header,
        constants_.index, *methods_, caller, slot);
    const auto* target = std::get_if<abc::MethodTarget>(&resolved);
    if (const auto* error = std::get_if<abc::MetadataError>(&resolved);
        error && *error == abc::MetadataError::kResourceLimit) throw Resource();
    if (!target || target->attributes.sendable) return {};
    return Queue(target->position);
  }
  std::optional<abc::MethodPosition> Queue(abc::MethodPosition position) {
    if (position.value >= constants_.index.methods.size()) return {};
    const auto [at, inserted] = states_.try_emplace(position, State::kQueued);
    if (inserted) pending_.push_back(position);
    return position;
  }
  void RootTarget(abc::MethodPosition target) {
    root_targets_.push_back(target);
  }
  std::optional<abc::MethodPosition> IndexedTarget(abc::EntityOffset target) {
    if (!methods_) return {};
    const auto position = methods_->Find(target);
    if (!position || position->value >= constants_.index.methods.size()) return {};
    const auto& info = constants_.index.methods[position->value];
    if (info.offset != target) return {};
    const auto attributes = abc::DecodeMethodAttributes(info.access_flags,
                                                        constants_.header.profile);
    const auto* flags = std::get_if<abc::MethodAttributes>(&attributes);
    return flags && !flags->sendable ? Queue(*position) : std::nullopt;
  }
  std::optional<abc::LiteralArray> ClassLiteral(abc::EntityOffset caller, abc::PoolIndex slot) {
    const auto reference = abc::ResolvePoolReference(constants_.file, constants_.header,
        constants_.index, caller, slot, abc::PoolEntityKind::kLiteralArray);
    const auto* entity = std::get_if<abc::PoolReference>(&reference);
    if (const auto* error = std::get_if<abc::MetadataError>(&reference);
        error && *error == abc::MetadataError::kResourceLimit) throw Resource();
    if (!entity) return {};
    auto decoded = abc::ReadLiteralArray(constants_.file, constants_.header,
                                         entity->offset);
    auto* literal = std::get_if<abc::LiteralArray>(&decoded);
    if (!literal) {
      if (std::get<abc::LiteralFailure>(decoded).kind == abc::LiteralError::kResourceLimit)
        throw Resource();
      return {};
    }
    return std::move(*literal);
  }
  template <typename Accept>
  bool ClassTargets(abc::EntityOffset caller, const analysis::ClassCreation& creation,
                    Accept accept) {
    const auto constructor = Target(caller, creation.constructor);
    if (!constructor) return false;
    accept(*constructor, std::nullopt);
    const auto literal = ClassLiteral(caller, creation.literal);
    if (!literal) return false;
    const auto parsed = abc::DecodeClassLiteral(*literal, creation.kind);
    const auto* members = std::get_if<abc::ClassBuffer>(&parsed);
    if (!members) {
      if (std::get<abc::ClassBufferError>(parsed) == abc::ClassBufferError::kResourceLimit)
        throw Resource();
      return false;
    }
    for (std::uint32_t p = 0; p < members->properties.size(); ++p) {
      const auto* member = std::get_if<abc::ClassMethod>(&members->properties[p].value);
      if (!member) continue;
      const auto queued = IndexedTarget(member->target);
      if (!queued) return false;
      accept(*queued, p);
    }
    return true;
  }
  template <typename Accept>
  bool PrivateTargets(abc::EntityOffset caller, const analysis::CreatePrivateNames& creation,
                      Accept accept) {
    const auto literal = ClassLiteral(caller, creation.methods);
    if (!literal) return false;
    const auto parsed = abc::DecodePrivateClassBuffer(*literal);
    const auto* members = std::get_if<abc::PrivateClassBuffer>(&parsed);
    if (!members) {
      if (std::get<abc::ClassBufferError>(parsed) == abc::ClassBufferError::kResourceLimit)
        throw Resource();
      return false;
    }
    // RuntimeCreatePrivateProperty attaches the current ordinary lexical
    // environment to each materialized method template.
    for (const auto& method : members->methods) {
      const auto target = IndexedTarget(method.target);
      if (!target) return false;
      accept(*target);
    }
    return true;
  }
  template <typename Accept>
  bool ObjectTargets(abc::EntityOffset caller, abc::CodeOffset pc,
                     const analysis::BufferedObjectCreation& creation, Accept accept) {
    const MethodConstants constants(constants_.file, constants_.header,
        constants_.index, caller);
    const auto parsed = ReadObjectBuffer(creation, pc, constants, ObjectBufferMode::kDescriptors);
    if (const auto* failure = std::get_if<BodyEmitFailure>(&parsed)) {
      if (failure->kind == BodyEmitError::kResourceLimit ||
          failure->kind == BodyEmitError::kWorkLimit) throw Resource();
      return false;
    }
    const auto& buffer = std::get<ObjectBuffer>(parsed);
    // CloneObjectLiteral attaches the current environment to buffered method
    // templates. ACCESSOR itself allocates empty descriptor data. Any later
    // getter/setter body is covered by its own creation, not by the marker.
    for (std::size_t key = 0; key < buffer.values.size(); ++key) {
      if (!IsBufferMethod(buffer, key)) continue;
      const auto& method = buffer.literal.entries[buffer.values[key] - 1];
      const auto target = IndexedTarget(std::get<abc::EntityOffset>(method.value));
      if (!target) return false;
      accept(*target);
    }
    return true;
  }
  bool PrimitiveBuffer(abc::EntityOffset caller, abc::PoolIndex slot) {
    const auto reference = abc::ResolvePoolReference(constants_.file, constants_.header,
        constants_.index, caller, slot, abc::PoolEntityKind::kLiteralArray);
    const auto* entity = std::get_if<abc::PoolReference>(&reference);
    if (const auto* error = std::get_if<abc::MetadataError>(&reference);
        error && *error == abc::MetadataError::kResourceLimit) throw Resource();
    if (!entity) return false;
    const auto decoded = abc::ReadLiteralArray(constants_.file, constants_.header,
                                               entity->offset);
    const auto* literal = std::get_if<abc::LiteralArray>(&decoded);
    if (!literal) {
      if (std::get<abc::LiteralFailure>(decoded).kind == abc::LiteralError::kResourceLimit)
        throw Resource();
      return false;
    }
    for (const auto& entry : literal->entries) {
      switch (entry.tag) {
        case abc::LiteralTag::kBoolean:
        case abc::LiteralTag::kInteger:
        case abc::LiteralTag::kDouble:
        case abc::LiteralTag::kString:
        case abc::LiteralTag::kNull:
          break;
        default: return false;
      }
    }
    return true;
  }
  bool Inspect(abc::MethodPosition target, bool prove_initializer) {
    const auto& info = constants_.index.methods[target.value];
    if (!info.code) return false;
    const auto frame = std::uint64_t(info.code->registers) + info.code->arguments;
    const auto decoded = abc::BorrowMethodBody(constants_.file, constants_.header.profile,
                                               *info.code);
    const auto* shared = std::get_if<std::shared_ptr<const abc::MethodBody>>(&decoded);
    const auto* body = shared ? shared->get() : nullptr;
    if (!body) {
      if (std::get<abc::BodyFailure>(decoded).kind == abc::BodyError::kResourceLimit)
        throw Resource();
      return false;
    }
    if (!body->tries.empty()) return InspectException(target, *body, frame);
    bool candidate = false;
    for (const auto& site : body->instructions) {
      if (!site.decoded.conditional || !site.branch_target) continue;
      if (*site.branch_target < site.offset || analysis::NonExecutable(site.decoded.opcode)) {
        candidate = true;
        break;
      }
    }
    // Use the same dead-region proof as the source route. The shared decoded
    // body must remain available to consumers that require the raw bytecode.
    const auto projected = candidate ? analysis::CopyWithSkippedBranches(*body, info.code->registers, frame) : std::nullopt;
    if (projected) body = &*projected;
    // Select the ABI/exception route only from the projected body.
    // Unreachable arguments snapshots do not observe this activation.
    for (const auto& site : body->instructions) {
      if (site.decoded.opcode == abc::Opcode::kGETUNMAPPEDARGS) {
        // An arguments snapshot reads the declared parameter window. Use
        // the exact ABI frame in the observation graph so a captured write
        // or an exposed environment cannot disappear from this summary.
        const auto call = abc::ReadCallType(constants_.file, constants_.header, constants_.index, info.annotations);
        if (const auto* error = std::get_if<abc::MetadataError>(&call);
            error && *error == abc::MetadataError::kResourceLimit) throw Resource();
        const auto* flags = std::get_if<abc::CallType>(&call);
        if (!flags) return false;
        const auto framed = abc::BuildFrameLayout(info.code->registers, info.code->arguments,
            abc::DecodeCallFlags(flags->value));
        const auto* layout = std::get_if<abc::FrameLayout>(&framed);
        return layout && InspectException(target, *body, frame, layout);
      }
      if (abc::GetControlTransfer(site.decoded.opcode) == abc::ControlTransfer::kSuspend)
        return InspectException(target, *body, frame);
    }
    const auto lifted = analysis::BuildCaptureSemanticMethod(*body, constants_.header.profile,
                                                             frame);
    const auto* method = std::get_if<analysis::SemanticMethod>(&lifted);
    if (!method) {
      if (Exhausted(std::get<analysis::SemanticFailure>(lifted)))
        throw Resource();
      return false;
    }
    const auto environments = analysis::AnalyzeEnvironments(*body, method->flow, frame);
    const auto* bound = std::get_if<analysis::EnvironmentFlow>(&environments);
    if (!bound) {
      if (std::get<analysis::EnvironmentFlowFailure>(environments).kind ==
          analysis::EnvironmentFlowError::kResourceLimit) throw Resource();
      return false;
    }
    const auto identity = [](analysis::InstructionId site) { return std::optional{site}; };
    std::optional<abc::FrameLayout> constructor_frame;
    const auto base_initializer = [&] {
      if (!prove_initializer || bound->allocations.empty()) return false;
      const auto attributes = abc::DecodeMethodAttributes(info.access_flags, constants_.header.profile);
      const auto* flags = std::get_if<abc::MethodAttributes>(&attributes);
      return flags && !flags->sendable &&
          (flags->kind == abc::FunctionKind::kBaseConstructor || flags->kind == abc::FunctionKind::kNone);
    }();
    const auto known = InspectCaptures(target, method->flow, method->instructions, *bound, method->ssa,
        identity, identity, [&](auto site) { return method->ssa.Reads(site); },
        [&](auto site) { return method->ssa.Write(site); }, base_initializer ? &constructor_frame : nullptr);
    if (known && constructor_frame && constructor_frame->this_value) {
      const auto initializer = ProveCapturedBaseInitializer(*body, *constructor_frame,
          constants_.header.profile, BaseInitializationPrefix::kUnobservedReceiver,
          *bound, method->instructions);
      if (const auto* proved = std::get_if<BaseInitializationCall>(&initializer))
        base_initializers_.push_back(CapturedBaseInitializer{target, *constructor_frame, *proved});
    }
    return known;
  }
  bool InspectException(abc::MethodPosition target, const abc::MethodBody& body,
                        std::uint64_t frame, const abc::FrameLayout* layout = nullptr) {
    constexpr auto lexical_allocations = kSourceResourceFailures == ResourceFailureScope::kExcluded
        ? analysis::LexicalAllocationFailures::kExcluded : analysis::LexicalAllocationFailures::kObservable;
    const auto built = analysis::BuildCaptureFlow(body, constants_.header.profile,
        frame, layout, nullptr, analysis::PrivateNameUse::kObserve, nullptr, lexical_allocations);
    const auto* flow = std::get_if<analysis::ExceptionFlow>(&built);
    if (!flow) {
      std::visit([](const auto& error) {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_same_v<T, analysis::SemanticFailure>) {
          if (Exhausted(error)) throw Resource();
        } else if constexpr (std::is_same_v<T, analysis::FlowFailure>) {
          if (error.kind == analysis::FlowError::kResourceLimit) throw Resource();
        } else if constexpr (std::is_same_v<T, analysis::DispatchFailure>) {
          if (error.kind == analysis::DispatchError::kResourceLimit) throw Resource();
        }
      }, built);
      return false;
    }
    const auto renamed = analysis::ExceptionSsa::Build(*flow, frame);
    const auto* ssa = std::get_if<analysis::ExceptionSsa>(&renamed);
    if (!ssa) {
      std::visit([](const auto& error) {
        using T = std::decay_t<decltype(error)>;
        if constexpr (std::is_same_v<T, analysis::RegisterUseFailure>) {
          if (error.kind == analysis::RegisterUseError::kResourceLimit ||
              error.kind == analysis::RegisterUseError::kWorkLimit) throw Resource();
        } else if constexpr (!std::is_same_v<T, analysis::ExceptionSsa>) {
          if (error == T::kResourceLimit) throw Resource();
          if constexpr (requires { T::kWorkLimit; })
            if (error == T::kWorkLimit) throw Resource();
        }
      }, renamed);
      return false;
    }
    const auto analyzed = analysis::AnalyzeCaptureEnvironmentBindings(*flow);
    const auto* environments = std::get_if<analysis::CaptureEnvironmentBindings>(&analyzed);
    if (!environments) {
      if (std::get<analysis::EnvironmentFlowFailure>(analyzed).kind ==
          analysis::EnvironmentFlowError::kResourceLimit) throw Resource();
      return false;
    }
    // SSA/environment indices belong to phase nodes, not ABC instructions.
    // Catch defines a pending exception, never a NEWLEXENV result; bindings
    // occur at Before and allocation results at Commit. Keep every catch edge.
    return InspectCaptures(target, *flow, flow->instructions, *environments, *ssa,
        [&](analysis::InstructionId site) -> std::optional<analysis::InstructionId> {
          const auto& node = flow->nodes.at(site.value);
          if (node.phase == analysis::ExceptionPhase::kCatch) return {};
          return node.instruction;
        }, [&](analysis::InstructionId site) -> std::optional<analysis::InstructionId> {
          const auto& node = flow->nodes.at(site.value);
          if (node.phase != analysis::ExceptionPhase::kBefore) return {};
          return node.instruction;
        }, [&](auto site) { return ssa->Reads(analysis::ExceptionNodeId{site.value}); },
        [&](analysis::InstructionId site) -> std::optional<analysis::SsaValueId> {
          const auto& node = flow->nodes[site.value];
          for (const auto& edge : std::span(node.successors).first(node.successor_count))
            if (edge.kind == analysis::ExceptionArcKind::kNormal) return ssa->Write(edge.target);
          return {};
        });
  }
  template <typename Flow, typename Ssa, typename Environments, typename OriginalSite, typename BeforeSite,
      typename ReadAt, typename WriteAfter>
  bool InspectCaptures(abc::MethodPosition target, const Flow& flow,
      std::span<const analysis::SemanticInstruction> instructions,
      const Environments& environments, const Ssa& ssa,
      OriginalSite original_site, BeforeSite before_site, ReadAt read_at, WriteAfter write_after,
      std::optional<abc::FrameLayout>* constructor_frame = nullptr) {
    const auto& info = constants_.index.methods[target.value];
    std::optional<abc::FrameLayout> frame;
    std::vector<std::optional<analysis::SsaValueId>> roots;
    std::optional<std::vector<std::optional<TemplateRead>>> templates;
    bool read_abi = false;
    bool attempted_identities = false;
    const auto frame_layout = [&]() -> const std::optional<abc::FrameLayout>& {
      if (!read_abi) {
        read_abi = true;
        const auto call = abc::ReadCallType(constants_.file,constants_.header,constants_.index,
            info.annotations);
        if (const auto* flags = std::get_if<abc::CallType>(&call)) {
          const auto framed = abc::BuildFrameLayout(info.code->registers,info.code->arguments,
              abc::DecodeCallFlags(flags->value));
          if (const auto* layout = std::get_if<abc::FrameLayout>(&framed)) frame = *layout;
        }
      }
      return frame;
    };
    const auto observes_receiver = [&](analysis::InstructionId phase) {
      using namespace analysis;
      const auto& layout = frame_layout();
      if (!layout || !layout->this_value) return PrivateReceiver::kUnproved;
      const auto this_slot = *layout->this_value;
      const auto operands = read_at(phase);
      // Private access effects all make the receiver their first SSA read.
      if (operands.empty() || operands.front().ordinal != 0) return PrivateReceiver::kUnproved;
      const auto input = operands.front().value;
      const auto& value = ssa.Values()[input.value];
      if (detail::IsEntryRegister(value,this_slot)) return PrivateReceiver::kEntryThis;
      const auto* definition = std::get_if<InstructionValue>(&value.origin);
      const auto source = definition ? original_site(definition->instruction) : std::nullopt;
      if (!std::holds_alternative<PhiValue>(value.origin) &&
          (!source || !detail::RegisterTransport(instructions[source->value].operation)))
        return PrivateReceiver::kUnproved;
      if (!attempted_identities) {
        attempted_identities = true;
        try {
          auto identities = detail::IndexRegisterIdentities(ssa, [&](const auto& add) {
            for (const auto& read : ssa.AllReads()) {
              const auto site = before_site(read.instruction);
              if (read.ordinal || !site || !detail::RegisterTransport(instructions[site->value].operation)) continue;
              if (const auto write = write_after(read.instruction)) add(read.value,*write);
            }
          });
          roots = std::move(identities.roots);
        } catch (TreeStructureError) {
          // An optional receiver result is independent from the write summary.
        }
      }
      const auto root = roots.empty() ? std::nullopt : roots[input.value];
      return root && detail::IsEntryRegister(ssa.Values()[root->value],this_slot)
          ? PrivateReceiver::kEntryThis : PrivateReceiver::kUnproved;
    };
    std::vector<std::optional<std::uint16_t>> private_keys;
    const auto exposed = [&](analysis::SsaValueId id) {
      if (id.value >= ssa.Values().size()) return true;
      const auto* origin = std::get_if<analysis::InstructionValue>(&ssa.Values()[id.value].origin);
      if (!origin) return false;
      const auto site = original_site(origin->instruction);
      return site && std::holds_alternative<analysis::PushEnvironment>(
          instructions[site->value].operation);
    };
    for (const auto& read : ssa.AllReads()) {
      if (exposed(read.value)) return false;
    }
    for (std::size_t i = 0; i < ssa.Values().size(); ++i) {
      if (!std::holds_alternative<analysis::PhiValue>(ssa.Values()[i].origin)) continue;
      for (const auto& input : ssa.Inputs({static_cast<std::uint32_t>(i)})) {
        if (exposed(input.value)) return false;
      }
    }
    for (std::uint32_t i = 0; i < environments.before.size(); ++i) {
      const auto pc = before_site({i});
      if (!pc || !environments.before[i]) continue;
      const auto& site = instructions[pc->value];
      if (std::holds_alternative<analysis::CurrentEnvironment>(site.operation)) return false;
      const auto chain = environments.environments.Chain(*environments.before[i]);
      if (!chain) return false;
      const auto bind = [&](abc::MethodPosition child) {
        Edge(target, child, *chain);
      };
      if (const auto* private_name = std::get_if<analysis::PrivateNameOperation>(&site.operation)) {
        if (const auto* creation = std::get_if<analysis::CreatePrivateNames>(private_name)) {
          // The runtime writes to the current frame starting at its first
          // Hole. An entry-relative frame has no proven write interval here.
          if (!chain->locals || !PrivateTargets(info.offset, *creation, bind)) return false;
        } else if (detail_ == CaptureDetail::kPrivateAccesses) {
          const auto observation = analysis::EnvironmentFrames::Observe(site.operation);
          const auto& use = std::get<analysis::EnvironmentFrameCellAccess>(*observation);
          using analysis::PrivateFieldAction;
          std::optional<PrivateFieldAction> action;
          if (std::holds_alternative<analysis::PrivateLoad>(*private_name)) action = PrivateFieldAction::kRead;
          else if (std::holds_alternative<analysis::PrivateStore>(*private_name)) action = PrivateFieldAction::kWrite;
          else if (std::holds_alternative<analysis::PrivateHas>(*private_name)) action = PrivateFieldAction::kHas;
          const auto resolved = environments.environments.Resolve(*environments.before[i],use.address);
          if (const auto* binding = std::get_if<analysis::LexicalBinding>(&resolved))
            if (const auto* depth = std::get_if<analysis::CapturedDepth>(&binding->environment)) {
              std::optional<analysis::PrivateMethodLoad> load;
              if (action == PrivateFieldAction::kRead && !environments.bindings.empty()) {
                if (!templates) templates.emplace(TemplateReads(flow,ssa,environments,instructions,original_site));
                if (const auto write = write_after(analysis::InstructionId{i})) {
                  const auto& candidate = (*templates)[write->value];
                  if (candidate && candidate->depth == *depth) {
                    load = candidate->load;
                    if (private_keys.empty()) private_keys.resize(environments.before.size());
                    private_keys[candidate->binding_site] = binding->slot.value;
                  }
                }
              }
              private_accesses_.push_back(CapturedPrivateAccess{target,site.pc,{*depth,binding->slot},
                  observes_receiver({i}),use.address,action,load});
            }
        }
        // Other private operations use a lexical key but mutate only heap
        // state. Ordinary lexical stores were accounted for above.
      }
      if (const auto* creation = std::get_if<analysis::ClassCreation>(&site.operation)) {
        if (!ClassTargets(info.offset, *creation, [&](auto member, auto) { bind(member); })) return false;
      }
      if (const auto* child = std::get_if<analysis::FunctionCreation>(&site.operation)) {
        const auto resolved = Target(info.offset, *child);
        if (!resolved) return false;
        bind(*resolved);
      } else if (const auto* buffer = std::get_if<analysis::BufferedObjectCreation>(&site.operation)) {
        if (!ObjectTargets(info.offset, site.pc, *buffer, bind)) return false;
      } else if (const auto* buffer = std::get_if<analysis::BufferedArrayCreation>(&site.operation)) {
        if (!PrimitiveBuffer(info.offset, buffer->literal)) return false;
      }
    }
    // Publish reads only after checking every candidate. A raw load of the
    // same slot must remain distinct all the way through closure propagation.
    for (const auto& binding : environments.bindings) {
      const auto site = original_site(analysis::InstructionId{binding.instruction});
      if (!site) return false;
      const auto* depth = std::get_if<analysis::CapturedDepth>(&binding.binding.environment);
      if (!depth) continue;
      const auto& operation = instructions[site->value].operation;
      if (std::holds_alternative<analysis::LexicalStore>(operation))
        RecordAccess({target,CellAccessKind::kWrite,{*depth,binding.binding.slot}});
      else if (detail_ == CaptureDetail::kPrivateAccesses && std::holds_alternative<analysis::LexicalLoad>(operation))
        RecordAccess({target,CellAccessKind::kRead,{*depth,binding.binding.slot},
            private_keys.empty() ? std::nullopt : private_keys[binding.instruction]});
    }
    if (constructor_frame) *constructor_frame = frame_layout();
    return true;
  }
  const MethodConstants& constants_;
  const abc::MethodLookup* methods_;
  CaptureDetail detail_;
  std::vector<CapturedBaseInitializer>* initializers_;
  std::map<abc::MethodPosition, State> states_;
  std::set<CellAccess, CellAccessOrder> accesses_;
  std::vector<abc::MethodPosition> pending_;
  std::vector<CellAccess> access_queue_;
  std::vector<Dependency> edges_;
  std::vector<Root> roots_;
  std::vector<abc::MethodPosition> root_targets_;
  std::vector<CapturedPrivateAccess> private_accesses_;
  std::vector<BufferedMemberOccurrence> buffered_members_;
  std::vector<CapturedBaseInitializer> base_initializers_;
};
}  // namespace

static std::variant<CapturePreservations, SourceFailure> ProveCaptures(
    const abc::MethodBody& body, const MethodConstants& constants,
    const abc::MethodLookup* methods, CaptureDetail detail,
    std::vector<CapturedBaseInitializer>* initializers) {
  try {
    if (constants.index.methods.size() > UINT32_MAX) return Resource();
    return CaptureProof(constants, methods, detail, initializers).Build(body);
  } catch (const SourceFailure& failure) {
    return failure;
  } catch (const std::bad_alloc&) {
    return Resource();
  } catch (const std::length_error&) {
    return Resource();
  }
}
std::variant<CapturePreservations, SourceFailure> ProveCapturePreservation(
    const abc::MethodBody& body, const MethodConstants& constants,
    const abc::MethodLookup* methods, CaptureDetail detail) {
  return ProveCaptures(body, constants, methods, detail, nullptr);
}

std::variant<CapturePreservations, SourceFailure> ProveCapturePreservation(
    const abc::MethodBody& body, const MethodConstants& constants,
    const abc::MethodLookup* methods, CaptureDetail detail,
    std::vector<CapturedBaseInitializer>& initializers) {
  return ProveCaptures(body, constants, methods, detail, &initializers);
}
}  // namespace abcd::source
