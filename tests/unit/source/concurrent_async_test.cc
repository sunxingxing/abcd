// Copyright 2026 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "../../../src/source/concurrent_async.h"
#include "../../../src/source/concurrent_tree.h"
#include "../../../src/source/family_file.h"
#include "../../../src/source/module_aliases.h"
#include "../../../src/source/original_flow.h"
#include "../../support/analysis/ssa_fixture.h"
#include "abcd/analysis/value_import.h"
#include "abcd/source/concurrent_directive.h"
using namespace abcd;
using namespace source;
using test::Check;
namespace {
void ReadConcurrentMethods(const char* path, std::size_t grant) {
  using namespace analysis;
  const auto file = std::get<std::unique_ptr<corpus::AbcFile>>(corpus::AbcFile::Open(path));
  const auto hash = std::get<corpus::FileFingerprint>(file->Fingerprint());
  const auto header = std::get<abc::Header>(abc::ParseHeader(
      std::span(hash.prefix).first(hash.prefix_size), hash.size));
  const auto index = std::get<abc::MetadataIndex>(abc::BuildMetadataIndex(*file, header));
  const auto lookup = std::get<abc::MethodLookup>(abc::MethodLookup::Build(index.methods));
  const auto roles = std::get<MethodRoleIndex>(MethodRoleIndex::Build(*file, header, index, lookup));
  const auto sites = std::get<FunctionCreationSites>(FunctionCreationSites::Build(*file, header, index, lookup));
  const auto identity = MakeRouteInputIdentity(hash, header);
  std::size_t checked = 0;
  std::size_t reused = 0;
  std::optional<FunctionContext> other_owner;
  for (const auto& method : index.methods) {
    const auto attrs = std::get<abc::MethodAttributes>(abc::DecodeMethodAttributes(method.access_flags, header.profile));
    if (attrs.kind != abc::FunctionKind::kConcurrent) continue;
    const auto site = sites.Find(method.offset);
    Check(site.count == 1);
    FunctionContext context{std::get<CreationTreeContext>(CreationTreeContext::Resolve(
        *file, header, index, lookup, roles, sites, site.first, identity))};
    Check(context.Concurrent() && context.Concurrent()->asynchronous);
    const auto record = std::ranges::find(index.records, method.owner_offset, &abc::RecordInfo::offset);
    Check(record != index.records.end());
    const auto descriptor = std::get<RecordModuleContext>(ReadRecordModuleContext(
        *file, header, index, *record, abc::FilePackaging::kMerged));
    const PhasedModuleBinding module{*file, header, index, descriptor, {}};
    const auto read = [&](SemanticBudget budget) {
      return FilePhasedFunction::Read(*file, header, index, context, budget, &module);
    };
    const auto full = std::get<FilePhasedFunction>(read({}));
    auto bounded = read({grant, kDefaultSemanticWork});
    Check(std::holds_alternative<FilePhasedFunction>(bounded));
    const auto& prepared = std::get<FilePhasedFunction>(bounded);
    Check(prepared.Work() == full.Work() && prepared.AllocatedBytes() == full.AllocatedBytes());
    const auto& original = prepared.OriginalBody();
    const auto& graph = prepared.Phases().Graph();
    const auto directive = std::get<ConcurrentDirective>(ProveConcurrentDirective(context, graph, {}, &original));
    const auto* evidence = directive.Async();
    Check(evidence != nullptr);
    const auto verify = [&](std::size_t bytes) {
      return VerifyConcurrentAsync(*evidence, graph, {bytes, directive.Work()});
    };
    const auto work = std::get<std::uint64_t>(verify(SemanticBudget{}.bytes));
    std::size_t low = 0;
    std::size_t high = SemanticBudget{}.bytes;
    while (low < high) {
      const auto middle = low + (high - low) / 2;
      if (std::holds_alternative<std::uint64_t>(verify(middle))) high = middle;
      else low = middle + 1;
    }
    // Independent replay and the durable original need grants at disjoint
    // times. Old copy-first admission needed replay plus its snapshot.
    const auto tight = std::max(low, directive.AllocatedBytes());
    Check(tight - low < evidence->allocated_bytes);
    Check(std::holds_alternative<ConcurrentFailure>(verify(tight - evidence->allocated_bytes)));
    const auto result = ProveConcurrentDirective(context, graph, {tight, directive.Work()}, &original);
    Check(std::holds_alternative<ConcurrentDirective>(result));
    const auto& bounded_directive = std::get<ConcurrentDirective>(result);
    Check(bounded_directive.Work() == directive.Work());
    Check(bounded_directive.AllocatedBytes() == directive.AllocatedBytes());
    Check(std::get<std::uint64_t>(VerifyConcurrentAsync(*bounded_directive.Async(), graph, {low, work})) == work);
    auto wrong = graph;
    wrong.origins.front().original.reset();
    const auto rejected = ProveConcurrentDirective(context, wrong, {tight, directive.Work()}, &original);
    Check(std::get<ConcurrentFailure>(rejected).kind == ConcurrentError::kCorrespondence);
    if (!prepared.ConcurrentProjection().empty()) {
      const auto compact = std::get<ConcurrentDirective>(ProveConcurrentDirective(context, graph, {}, &original, &prepared));
      Check(compact.AllocatedBytes() < directive.AllocatedBytes());
      Check(compact.Work() < directive.Work());
      Check(compact.Identity() == context.Identity() && compact.Method() == context.Target());
      Check(compact.Revision() == graph.revision && compact.CfgRevision() == graph.cfg_revision);
      const auto check_sites = [&](const ConcurrentAsyncEvidence& sites, const ValueProgram& input) {
        return VerifyConcurrentAsync(sites, input, {0, input.ops.size()});
      };
      const auto* sealed = compact.Async();
      Check(sealed != nullptr);
      Check(std::get<std::uint64_t>(check_sites(*sealed, graph)) == graph.ops.size());
      Check(std::get<ConcurrentFailure>(check_sites(*sealed, wrong)).kind == ConcurrentError::kCorrespondence);
      wrong = graph;
      wrong.origins.front().pc.value++;
      Check(std::get<ConcurrentFailure>(check_sites(*sealed, wrong)).kind == ConcurrentError::kCorrespondence);
      wrong = graph;
      wrong.ops.front().operation = ValueConcurrentNotification{};
      Check(std::get<ConcurrentFailure>(check_sites(*sealed, wrong)).kind == ConcurrentError::kCorrespondence);
      wrong = graph;
      wrong.revision.value++;
      Check(std::get<ConcurrentFailure>(ProveConcurrentDirective(context, wrong, {}, &original, &prepared)).kind ==
            ConcurrentError::kCorrespondence);
      const auto other_original = original;
      Check(std::get<ConcurrentFailure>(ProveConcurrentDirective(context, graph, {}, &other_original, &prepared)).kind ==
            ConcurrentError::kCorrespondence);
      if (other_owner)
        Check(std::get<ConcurrentFailure>(
            ProveConcurrentDirective(*other_owner, graph, {}, &original, &prepared)).kind ==
              ConcurrentError::kCorrespondence);
      auto corrupt = *sealed;
      auto& sites = std::get<std::vector<ConcurrentAsyncSite>>(corrupt.input);
      const auto live = std::ranges::find(graph.ops, ValueLife::kLive, &ValueOp::life);
      Check(live != graph.ops.end());
      auto& site = sites[live - graph.ops.begin()];
      site.returned = !site.returned;
      Check(std::get<ConcurrentFailure>(check_sites(corrupt, graph)).kind == ConcurrentError::kCorrespondence);
      wrong = graph;
      auto& operation = wrong.ops[live - graph.ops.begin()].operation;
      operation = site.returned ? ValueOperation{ValueReturn{}} : ValueOperation{ValueCopy{}};
      Check(std::get<ConcurrentFailure>(check_sites(*sealed, wrong)).kind == ConcurrentError::kCorrespondence);
      Check(std::get<ConcurrentFailure>(VerifyConcurrentAsync(*evidence, wrong)).kind ==
            ConcurrentError::kCorrespondence);

      FunctionTree tree;
      tree.method = context.Target();
      tree.identity = context.Identity();
      tree.callable = CallableKind::kAsyncFunction;
      tree.strictness = Strictness::kStrict;
      tree.concurrent = compact;
      TreeFlow flow;
      flow.expressions.resize(graph.ops.size());
      flow.statements.resize(graph.ops.size());
      TreeCheckBudget retain(SemanticBudget{});
      const auto original_flow = RetainOriginalFlow(graph, tree, flow, retain);
      Check(original_flow->concurrent_async && original_flow->concurrent_operations.empty());
      const auto verify_original = [](const FunctionTree& target, const OriginalFlow& flow, SemanticBudget grant) {
        TreeCheckBudget budget(grant);
        try {
          VerifyOriginalConcurrent(target, flow, budget);
        } catch (TreeStructureError error) { return std::optional{error}; }
        return std::optional<TreeStructureError>{};
      };
      const SemanticBudget correspondence{0, graph.ops.size()};
      Check(!verify_original(tree, *original_flow, correspondence));
      auto raw_tree = tree;
      raw_tree.concurrent = directive;
      Check(!verify_original(raw_tree, *original_flow, {low, work}));
      auto corrupted_flow = *original_flow;
      corrupted_flow.operations.front().block = {static_cast<std::uint32_t>(graph.blocks.size())};
      Check(verify_original(tree, corrupted_flow, correspondence) == TreeStructureError::kOwnership);
      corrupted_flow = *original_flow;
      corrupted_flow.operations[live - graph.ops.begin()].concurrent_async =
          site.returned ? ConcurrentAsyncOperation::kReturn : ConcurrentAsyncOperation::kOther;
      Check(verify_original(tree, corrupted_flow, correspondence) == TreeStructureError::kOwnership);
      Check(verify_original(raw_tree, corrupted_flow, {low, work}) == TreeStructureError::kOwnership);
      corrupted_flow = *original_flow;
      corrupted_flow.cfg_revision.value++;
      Check(verify_original(tree, corrupted_flow, correspondence) == TreeStructureError::kOwnership);
      ++reused;
    }
    other_owner.emplace(std::move(context));
    ++checked;
  }
  Check(checked > 0);
  Check(reused > 0);
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 3) {
    ReadConcurrentMethods(argv[1], std::stoul(argv[2]));
    return 0;
  }
  Check(argc == 1);
  const auto frame = std::get<abc::FrameLayout>(abc::BuildFrameLayout(2, 0, {}));
  const auto profile = abc::ProfileId::kDynamic1206;
  // These raw tails deliberately have no implicit catch: notification proof
  // alone is not permission to normalize/publish an async function.
  auto body = test::Body({0x00, 0xcd,0, 0xfb,0, 0x64, 0x61,1, 0xce,0, 0xfb,0, 0x64});
  auto proof = std::get<AsyncNotifications>(ProveAsyncNotifications(body,frame,profile));
  Check(proof.ports.size()==2);
  Check(proof.ports[0].kind==analysis::AsyncSettlement::kResolve);
  Check(proof.ports[1].kind==analysis::AsyncSettlement::kReject);
  Check(std::holds_alternative<std::uint64_t>(VerifyAsyncNotifications(body,frame,profile,proof)));
  auto wrong=proof;wrong.ports[1].notification=wrong.ports[0].notification;
  Check(std::holds_alternative<ConcurrentFailure>(VerifyAsyncNotifications(body,frame,profile,wrong)));
  wrong=proof;wrong.members[proof.ports[0].notification.value].reset();
  Check(std::holds_alternative<ConcurrentFailure>(VerifyAsyncNotifications(body,frame,profile,wrong)));
  Check(std::holds_alternative<AsyncCompletionFailure>(NormalizeConcurrentAsync(body,frame,profile)));
  auto reject=[&](std::initializer_list<std::uint8_t> bytes) {
    Check(std::holds_alternative<ConcurrentFailure>(ProveAsyncNotifications(test::Body(bytes),frame,profile)));
  };
  reject({0x00,0xcd,0,0x64}); // missing success notification
  reject({0x00,0xce,0,0x64}); // missing rejection notification
  reject({0x00,0xcd,0,0xfb,0,0xfb,0,0x64});
  reject({0x00,0xce,0,0xfb,0,0xfb,0,0x64});
  reject({0x00,0xfb,0,0xcd,0,0x64}); // before settlement
  reject({0x00,0xfb,0,0xce,0,0x64});
  reject({0x00,0xcd,0,0x00,0xfb,0,0x64}); // wrong Promise value
  reject({0x00,0xce,0,0x00,0xfb,0,0x64});
  reject({0x00,0xcd,0,0xfb,0,0x00,0x64}); // return differs from notify
  reject({0x00,0xcd,0,0xfb,0,0x42,0,0,0,0x64}); // getter after notify
  // Copy/register variants: data-flow proves the identity, not adjacency.
  auto copies=test::Body({0x00,0xcd,0,0x61,1,0x60,1,0xfb,0,0x61,1,0x60,1,0x64});
  Check(std::holds_alternative<AsyncNotifications>(ProveAsyncNotifications(copies,frame,profile)));
  // Jump/block split preserving the same promise-valued completion port.
  auto jump=test::Body({0x00,0xcd,0,0x4d,2,0xfb,0,0x64});
  Check(std::holds_alternative<AsyncNotifications>(ProveAsyncNotifications(jump,frame,profile)));
  auto complete=[](unsigned copies) {
    std::vector<std::uint8_t> bytes{0xae,0x61,0,0x00,0xcd,0};
    for(unsigned i=0;i<copies;++i)bytes.insert(bytes.end(),{0x61,1,0x60,1});
    bytes.insert(bytes.end(),{0xfb,0,0x64});
    const auto handler=static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(),{0x61,1,0xce,0,0xfb,0,0x64});
    auto raw=test::Body(bytes);raw.tries={{{3},handler-3,0,1}};raw.handlers={{{},{handler},7}};return raw;
  };
  auto full=complete(0);
  auto normalized=std::get<ConcurrentAsyncBody>(NormalizeConcurrentAsync(full,frame,profile));
  Check(normalized.body.instructions.size()==2 && normalized.origins.size()==2);
  Check(normalized.origins[1]==abc::CodeOffset{8});
  const auto input=std::get<analysis::SemanticMethod>(analysis::BuildSemanticMethod(normalized.body,profile,frame.registers));
  const auto semantic=std::get<analysis::SemanticProof>(analysis::VerifySemanticSource(normalized.body,input,frame.registers,frame.locals));
  auto graph=std::get<analysis::ValueProgram>(analysis::ImportNormalValues(normalized.body,input,semantic,frame));
  for(std::size_t i=0;i<graph.origins.size();++i)graph.origins[i].original=normalized.origins[i];
  ConcurrentAsyncEvidence evidence{full,frame,profile};
  Check(std::holds_alternative<std::uint64_t>(VerifyConcurrentAsync(evidence,graph)));
  auto changed=graph;changed.origins[1].original=abc::CodeOffset{0};
  Check(std::holds_alternative<ConcurrentFailure>(VerifyConcurrentAsync(evidence,changed)));
  auto bad_state=full;bad_state.instructions[7].decoded.operands[0].raw_bits=1;
  Check(std::holds_alternative<AsyncCompletionFailure>(NormalizeConcurrentAsync(bad_state,frame,profile)));
  auto bad_promise=full;bad_promise.instructions[1].decoded.operands[0].raw_bits=1;
  Check(std::holds_alternative<AsyncCompletionFailure>(NormalizeConcurrentAsync(bad_promise,frame,profile)));
  for (unsigned n : {200u,201u,400u,800u}) {
    std::vector<std::uint8_t> bytes{0x00,0xcd,0};
    for(unsigned i=0;i<n;++i)bytes.insert(bytes.end(),{0x61,1,0x60,1});
    bytes.insert(bytes.end(),{0xfb,0,0x64});
    auto large=test::Body(bytes);
    auto p=std::get<AsyncNotifications>(ProveAsyncNotifications(large,frame,profile));
    Check(p.work<50*large.instructions.size());
    Check(std::holds_alternative<AsyncNotifications>(ProveAsyncNotifications(large,frame,profile,{p.allocated_bytes,p.work})));
    Check(std::get<ConcurrentFailure>(ProveAsyncNotifications(large,frame,profile,{p.allocated_bytes-1,p.work})).kind==ConcurrentError::kResourceLimit);
    Check(std::get<ConcurrentFailure>(ProveAsyncNotifications(large,frame,profile,{p.allocated_bytes,p.work-1})).kind==ConcurrentError::kWorkLimit);
    auto raw=complete(n);
    const auto normalized=std::get<ConcurrentAsyncBody>(NormalizeConcurrentAsync(raw,frame,profile));
    Check(normalized.body.instructions.size()==2);
    // Exact delegated-normalizer boundary: locate its minimum byte allowance,
    // then check that one fewer byte refuses before any uncharged allocation.
    std::size_t low=0,high=normalized.allocated_bytes;
    while(low<high) {
      const auto middle=low+(high-low)/2;
      auto attempt=NormalizeConcurrentAsync(raw,frame,profile,{middle,normalized.work});
      if(std::holds_alternative<ConcurrentAsyncBody>(attempt))high=middle;else low=middle+1;
    }
    Check(std::holds_alternative<ConcurrentAsyncBody>(NormalizeConcurrentAsync(raw,frame,profile,{low,normalized.work})));
    Check(!std::holds_alternative<ConcurrentAsyncBody>(NormalizeConcurrentAsync(raw,frame,profile,{low-1,normalized.work})));
    Check(std::get<ConcurrentFailure>(NormalizeConcurrentAsync(raw,frame,profile,{normalized.allocated_bytes,normalized.work-1})).kind==ConcurrentError::kWorkLimit);
  }
}
