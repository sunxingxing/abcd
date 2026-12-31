// Copyright 2027 sunxingxing
// SPDX-License-Identifier: Apache-2.0

#include "analysis/dynamic_async_owner.h"

#include "analysis/ssa_fixture.h"

namespace {
using namespace abcd;
using namespace abcd::analysis;
using O = abc::Opcode;
using U = std::uint8_t;
using E = DynamicAsyncError;
using test::Body;
using test::Check;
constexpr auto Op(O op) { return static_cast<U>(op); }
constexpr U enter = Op(O::kASYNCFUNCTIONENTER), sta = Op(O::kSTA_V8),
            lda = Op(O::kLDA_V8), jump = Op(O::kJMP_IMM8), ret = Op(O::kRETURN),
            resolve = Op(O::kASYNCFUNCTIONRESOLVE_V8),
            reject = Op(O::kASYNCFUNCTIONREJECT_V8), branch = Op(O::kJEQZ_IMM8),
            imm = Op(O::kLDAI_IMM32);
constexpr auto profile = abc::ProfileId::kDynamic1206;
const auto frame = std::get<abc::FrameLayout>(
    abc::BuildFrameLayout(4, 4, {true, true, true, true}));

DynamicAsyncOwner Accept(const abc::MethodBody& body) {
  return std::get<DynamicAsyncOwner>(
      ProveDynamicAsyncOwner(body, profile, frame));
}

void Refuse(const abc::MethodBody& body, E reason, unsigned pc,
            const abc::FrameLayout& layout = frame) {
  auto error = std::get<DynamicAsyncFailure>(
      ProveDynamicAsyncOwner(body, profile, layout));
  Check(error.kind == reason && error.pc.value == pc);
}

void Entry() {
  for (unsigned count : {200, 201, 402, 804}) {
    std::vector<U> bytes(count, Op(O::kNOP));
    bytes.insert(bytes.end(), {enter, sta, 2, ret});
    Check(Accept(Body(bytes)).prelude.size() == count);
  }
  // Strict comparisons choose the enter edge only on the first pass.
  // Afterwards the argument controls dispatch. No path is globally removed.
  for (U state : {1, 3}) {
    auto owner = Accept(Body({imm,
                              23,
                              0,
                              0,
                              0,
                              sta,
                              0,
                              imm,
                              23,
                              0,
                              0,
                              0,
                              Op(O::kSTRICTNOTEQ_IMM8_V8),
                              0,
                              0,
                              branch,
                              5,
                              resolve,
                              state,
                              ret,
                              enter,
                              sta,
                              state,
                              lda,
                              7,
                              sta,
                              0,
                              jump,
                              static_cast<U>(7 - 27)}));
    Check(owner.state.value == state && owner.enter.value == 20 &&
          owner.state_store.value == 21);
    Check(owner.prelude.size() == 5 && owner.prelude.back().value == 15);
  }
  Refuse(Body({lda, 7, branch, 3, ret, enter, sta, 0, ret}), E::kPredicate, 2);
  Refuse(Body({imm, 23, 0, 0, 0, Op(O::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, branch,
               3, ret, enter, sta, 0, ret}),
         E::kPredicate, 9);
  Refuse(Body({Op(O::kLDTRUE), sta, 1, imm, 1, 0, 0, 0,
               Op(O::kSTRICTNOTEQ_IMM8_V8), 0, 1, branch, 3, ret, enter, sta, 0,
               ret}),
         E::kPrelude, 13);
  Refuse(Body({jump, 0, enter, sta, 1, ret}), E::kCycle, 0);
  Refuse(Body({resolve, 0, enter, sta, 0, ret}), E::kPrelude, 0);
  Refuse(Body({lda, 0, enter, sta, 0, ret}), E::kPrelude, 0);
  Refuse(Body({ret, enter, sta, 0, ret}), E::kPrelude, 0);
}

void Ownership() {
  // Same enter site may run repeatedly, also after settlement.
  Accept(
      Body({enter, sta, 0, resolve, 0, reject, 0, jump, static_cast<U>(-7)}));
  Refuse(Body({enter, sta, 0, enter, ret}), E::kEnter, 3);
  Refuse(Body({enter, sta, 0, jump, static_cast<U>(-2)}), E::kStore, 3);
  Refuse(Body({enter, sta, 0, reject, 1, ret}), E::kState, 3);
  Refuse(Body({enter, sta, 0, sta, 0, resolve, 0, ret}), E::kState, 3);
  Refuse(Body({enter, sta, 4, ret}), E::kStore, 1);
  Refuse(Body({enter, sta, 1, sta, 7, ret}), E::kFrame, 3);
  auto bad = frame;
  bad.first_parameter = {6};
  Refuse(Body({enter, sta, 0, ret}), E::kFrame, 0, bad);
  auto guarded = Body(
      {Op(O::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, enter, sta, 1, reject, 1, ret});
  Accept(guarded);
  guarded.tries = {{{0}, 4, 0, 1}};
  guarded.handlers = {{{}, {7}, 3}};
  Refuse(guarded, E::kPreludeCatch, 0);
  guarded.handlers[0].offset = {5};
  guarded.handlers[0].length = 5;
  Refuse(guarded, E::kStore, 5);
  auto after = Body({enter, sta, 1, Op(O::kLDOBJBYNAME_IMM8_ID16), 0, 0, 0, ret,
                     reject, 1, ret});
  after.tries = {{{3}, 4, 0, 1}};
  after.handlers = {{{}, {8}, 3}};
  Accept(after);
  after.tries[0].offset = {0};
  after.tries[0].length = 7;
  Refuse(after, E::kEnter, 0);
}

void Transfers() {
  auto resume = [](U state, U payload, U mode) {
    return Body({enter,
                 sta,
                 3,
                 Op(O::kASYNCFUNCTIONAWAITUNCAUGHT_V8),
                 state,
                 Op(O::kSUSPENDGENERATOR_V8),
                 state,
                 lda,
                 state,
                 Op(O::kRESUMEGENERATOR),
                 sta,
                 payload,
                 lda,
                 state,
                 Op(O::kGETRESUMEMODE),
                 sta,
                 mode,
                 resolve,
                 3,
                 ret});
  };
  const std::vector<U> sequence{Op(O::kASYNCFUNCTIONAWAITUNCAUGHT_V8),
                                3,
                                Op(O::kSUSPENDGENERATOR_V8),
                                3,
                                lda,
                                3,
                                Op(O::kRESUMEGENERATOR),
                                sta,
                                1,
                                lda,
                                3,
                                Op(O::kGETRESUMEMODE),
                                sta,
                                2};
  std::vector<U> bytes{enter, sta, 3};
  bytes.insert(bytes.end(), sequence.begin(), sequence.end());
  bytes.insert(bytes.end(), sequence.begin(), sequence.end());
  bytes.push_back(ret);
  Check(Accept(Body(bytes)).transfers.size() == 2);
  bytes.pop_back();
  const auto next = static_cast<unsigned>(bytes.size());
  bytes.insert(bytes.end(), {sta, 3, ret});
  Refuse(Body(bytes), E::kState, next);
  const auto owner = Accept(resume(3, 1, 2));
  Check(owner.transfers.size() == 1 &&
        owner.transfers.front().state == owner.state);
  Refuse(resume(0, 1, 2), E::kState, 3);
  Refuse(resume(3, 1, 3), E::kTransfer, 3);
  Refuse(resume(3, 4, 2), E::kFrame, 3);
  Refuse(Body({enter, sta, 3, Op(O::kRESUMEGENERATOR), ret}), E::kLift, 3);
}
}  // namespace

int main() {
  Entry();
  Ownership();
  Transfers();
}
