# Captured prefix updates in call arguments

## Original refusal evidence

ThemeManager record 4375799 in `samples/big.abc` originally refused method
4377434, PC 324: CallPlanError4 / CallReferenceError::kNotInline, property Op92,
call Op113, root placement with TemporaryReason::kEffectSnapshot. Its original
instructions show the member read at PC272 followed by a lexical-cell load and
hole guard, INC at PC293, another guarded cell load before STLEXVAR at PC305,
argument additions and the explicit-receiver call at PC324. These observations
locate the issue; no production rule may dispatch on those PCs or names.

Standalone conditional-values/family inspection of this method fails earlier
at PC202 because it lacks the actual enclosing occurrence context. Those probe
failures are not evidence that record-context preparation regressed. The
record route is authoritative; the original refusal below has since advanced. Evidence is retained under
`build/review/codex-big-object-accessors/call324-*` and `flow-batch/`.

A small independent program now reproduces the same typed receiver refusal:
`tests/fixtures/isa/captured_prefix_arguments/source.js`. It returns closures
that invoke a member with a string argument containing `++value` or `--value`,
and closures to read/reset the captured lexical binding. No accessors or class
initializers are needed to reproduce the call-planning gap.

The manifest pins compiler SHA, commands, source/ABC hashes and exact refusal
for default/O0 ABC24 and API12/default/O0 ABC12.0.2. They are distinct explicit
profiles, not a claim of byte-for-byte equivalence to big.abc's 12.0.6 profile.
The original four refusals are archived as prior_refusal. Current regressions
require successful emitted source for all four profiles.

## Required semantic proof

The native prefix result is the updated numeric value. Its source expression
must preserve:

1. Callee/property lookup and the original receiver before argument evaluation.
2. Actual lexical-cell identity and a successful read before numeric conversion.
3. One ToNumeric conversion, including valueOf callbacks and Number/BigInt rules.
4. Commit of the computed value to the same cell after conversion succeeds,
   even when conversion mutates that cell through another closure.
5. Correct initialized-binding/guard, scope and exceptional-state obligations.
6. The updated value flowing through independent argument composition, with
   no second conversion or substituted post-conversion cell read.
7. Store visibility when the callee throws, and no store if lookup/conversion
   throws before the commit.

The existing captured-cell evaluation path is `CellPostfixAt` and handles a
ToNumeric old-value result consumed by `x++`. Do not add a local INC/load/store
sequence recognizer for the new sample. A common cell-reference/def-use/effect
model must own prefix and postfix identities, guards and commit ordering, and
feed fresh evaluation/source verification. The property-read inline check must
not be relaxed merely because its intervening operations resemble this input.

## Oracle boundary

`tests/integration/captured_prefix_arguments.mjs` independently models the
ordered read/convert/compute/store/invoke steps for its enumerated values.
It checks 108 scenarios, including getter mutation, conversion mutation,
getter/conversion/callee throws, Number/BigInt objects, symbols, NaN and receiver
identity. Eight direction/mutation combinations distinguish early cell reads,
late commits, postfix results and lost receivers. Source-only execution reports
`decompiled: false` and `abc_equivalence: false`; future emitted source is checked
against the same oracle. This is not Ark/device execution or full-record proof.

## Assignment composition step

AssignmentValues now admits ordinary expression operands through the common
EvaluationShape validator rather than requiring an invocation Argument role.
The native arithmetic consumer succeeds; an intervening external call still
prevents moving the store, and independently forged mappings are rejected.
The existing single-store/single-consumer representation and fresh scheduling
proof remain in force. Work remains linear in graph uses; existing geometric
and budget tests pass. No new prefix opcode sequence was introduced.

All four paired prefix fixtures now emit source and pass the independent
108-case/8-mutation oracle with decompiled:true. The earlier claim that the
23/23 suite proved unchanged refusals was incorrect: its shared helper accepts
either the exact known refusal or successful source plus differential execution.
The manifest now archives prior_refusal, removing the allowed refusal branch,
so any future refusal fails the regression. Explicit retained outputs and oracle
results are in prefix-success-{default,O0,api12,api12-O0}/ and prefix-success.json.

The emitted update uses a private temporary for ToNumeric and prefix update,
then assigns its result back to the captured binding within the call argument.
This preserves getter-before-read, conversion callbacks, commit visibility and
Number/BigInt behavior in the oracle. It does not assert Ark execution equivalence.

The targeted big record now advances past PC324 to FunctionTreeError9 /
TreeSemanticError5 / obligation10: the explicit descriptor-object operand gate.
The second twelve records remain 7 complete, with those seven sources byte equal
to flow-batch and the other four refusals unchanged. Full big/RSS remains paused.
