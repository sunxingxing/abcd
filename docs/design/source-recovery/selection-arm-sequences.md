# Ordinary selection arms with retained effects

Status: multi-root event coverage implemented; ordered native arm construction
and end-to-end source recovery remain incomplete.
Evidence baseline: `544c1033`, big.abc SHA256
`d22cdea75382a934a3c6a8b80ba5c6d9910dc4d7814e55d305902d28721bb242`.

## Observed boundary

The accepted manifest contains 281 CallPlanError::kReference records: 271 have
kNotInline/kRoot/kCrossRegionValue, eight kNotInline/kRoot/kMultipleUses, and two
lack a property-result callee. These are placement categories, not 271 instances
of the same semantic problem. No general relaxation follows from these counts.

Record 14779240, method 14779665, first failing call PC 92 exposes one ordinary
(non-phased) case. Its original instructions and final ValueIR agree:

- Op2 reads the member function before the argument computation.
- Op6 reads a captured object's field. The null/undefined tests choose between
  retaining this value and evaluating the fallback.
- In the fallback, Op30 invokes a member with two arguments; Op32 writes the
  result to the original object. That same result reaches phi8 through edge4.
  The other phi input retains Op6's result through edge2.
- Op34 calls the original function with its original receiver and phi8.

Op30 is already a predicate-snapshot placement at its write-value occurrence;
Op32 remains a root statement. `SelectionArmCoverage` correctly cannot prove
that the phi-input expression owns this write. `FindSelectionExpressions`
therefore cannot publish a closed argument selection, and `MemberReferenceInline`
correctly refuses to move or reread Op2. This is an expression-ownership gap,
not a VM prohibition on assignments in selected arguments.

A native assignment yields its RHS after the write completes. Therefore a
selected assignment expression, or an ordered sequence retaining the RHS slot,
can represent this execution. The original getter, receiver, write target,
execution count, exceptional completion and phi edge remain obligations.
Merely admitting the root write into a closed-arm predicate would lose it.

## Required common representation

The next implementation should provide typed arm-expression ownership for
ordered effects plus a retained output value. It must connect to ordinary
EvaluationPlan, expression construction, FunctionTree and independent TreeFlow
verification; a discovery-only certificate does not establish recovery.

Discovery should consume original control containment, def-use/alias identity,
availability and effect order. Build indexes once, summarize arm containment
bottom-up and account for each represented original event once. A sequence
may contain only expressions whose existing builders preserve their semantics;
abrupt statements, unrepresented loops and exception boundaries need their own
representation. No opcode sequence, same-block, adjacency, fixed selection count
or sample identity may determine admission. Checked ownership must include the
original output edge and its phi inputs, not just event totals.

A retained snapshot used by both the write and phi must be evaluated once.
A proposed assignment-result projection must prove RHS identity and target
formation/evaluation order; otherwise use an explicitly saved value followed
by the write and final read. Do not duplicate an RHS, move the member getter
past argument effects, or lower a saved receiver call through mutable `.call`.
The existing reference verifier and exception/event checks remain authoritative.

Before acceptance, exercise copied values, independently composed RHSs, split
blocks and 200/201/geometric arm sizes, with negative cases for extra reads,
changed write targets, RHS reuse, setter exceptions, different phi values and
external entries. Measure total indexed work and memory; do not repeatedly walk
an arm for each producer or enumerate paths. Exact complexity depends on the
chosen common representation and is not yet measured.

## Current evidence and limits

`build/review/codex-big-call-reference/` retains original instruction JSON,
review-only alternate-object diagnostics (`probe.py`, `values.log`) and
`arm-sequence-oracle.mjs`. The oracle compares an independent original-CFG model
through the first call with a candidate native expression in 1,428 scenarios:
nullish/non-nullish inputs, fallback values, exceptions at each modeled event,
and mutation of the member property by the setter. All agree. Four mutations
(late callee lookup, omitted write, repeated getter, wrong receiver) are detected.

This establishes representation feasibility for the modeled prefix only. It is
not decompiler-output validation, an Ark/device run, a whole-method oracle, or
proof that all 271 cross-region records have this cause. Production code and
accepted counts remain unchanged: 12,312 complete / 1,607 refused / 55
nonexecuting records. No broad corpus/RSS run was resumed for this diagnosis.

## Implemented coverage component

`SelectionArmCoverage::CoversSequence` checks a proposed set of original
expression subtrees against the dominated event census. The same ownership
forest includes operation and phi nodes. A DFS Euler interval index makes
ancestor overlap explicit; sorting candidate intervals rejects duplicates and
nested subtrees before summing event counts. Each subtree's original-block
range must stay inside the requested region. Omitting one event cannot be
compensated by counting a descendant twice. Existing single-expression coverage
uses this common check and retains an allocation-free single-root query.

This is deliberately a set proof. Candidate order can be reversed without
changing coverage, and multiple incoming edges do not invalidate the set fact.
Callers must separately prove execution count, original exit/phi identity,
representability, effect/exception order and retained output value. In particular,
a module guard in the candidate set is not itself a printable expression.

The additional ownership indexing is O(operations + values) time and storage,
on top of the existing availability/dominator and evaluation-ownership census.
A k-root query is O(k log k) time and O(k) temporary storage; a single-root query
is O(1) with no allocation. Scratch is charged before allocation and released
after destruction. Total discovery complexity must include all proposed roots;
repeatedly materializing nested candidates could still be quadratic and is not
authorized by this component. This uses standard DFS intervals and interval
sorting in project-owned code, under the repository license, with no dependency.

`selection_sequence_coverage_test` uses decoded and verified normal ValueIR.
Its 36 variants cover copies, split blocks, reversed block layout, phi-output
subtrees, retained-result writes and 200/201/400/800 repeated call/write pairs.
Negative queries omit effects, duplicate roots, overlap ancestors with descendants
while preserving total counts, add foreign roots or use invalid IDs. Exact and
one-short work/memory budgets are exercised. A join query explicitly demonstrates
that coverage alone is not a single-entry or expression certificate.

The actual failing method's fallback is covered by its original module guard
and write subtrees (Op16 and Op32), through either original entry edge (0 or 3).
This is a review-only diagnostic, not an engine dispatch rule or published arm.
Next connect candidate discovery, ordered expression construction and independent
TreeFlow consumption; the coverage result cannot replace these obligations.

Final targeted acceptance: 10/10 tests passed in 24.21 seconds, including native
logical/literal/reference regressions and two Node source differential suites.
The previously failing instruction-position oracle now explicitly handles the
existing OptionalContinuationSyntax; it verifies prefix/base/continuation ranges
rather than casting that alternative to NullishFallbackSyntax. A logical-region
assertion now reads the selected native truth projection when one exists.
The old coverage algorithm reproduced the original oracle crash at the same
site; final reruns pass without exempting that test.

## Original phi occurrence as an assignment result

The first production integration reuses assignment-value recovery rather than
introducing a new sequence representation. A store and one consumer can observe
the same original RHS. That consumer may now be an original normal-edge phi use,
not only a call argument. The proposal changes neither ValueIR nor the phi value;
it maps the exact UseId to the original store. Additional observations still
require separate materialization and are not admitted by this representation.

IndexPhiExpressionInputs resolves this occurrence to the store, then applies the
existing PhiTails all-path exit/effect proof. Evaluation verification independently
rebuilds that proof. SelectionAssignment retains the original input UseId, and
expression/copy construction and TreeFlow verify the matching store expression,
its original receiver/reference and RHS. An intervening call, extra observation,
or different phi output cannot become an assignment expression. The proposal's
old numerical OpId ordering filter was removed: execution proof owns ordering.

This adds linear census/storage and constant-time indexed occurrence lookups to
the existing analyses. There is no per-variable CFG walk or new dependency. The
single-expression copy bundle restriction remains a representation limit; this
does not implement arbitrary multi-output assignment sequences or remove the
existing normal-expression placement limits across producer blocks. Multi-root
coverage remains available for later sequence composition, but is unnecessary
for the verified store-result case.

Native tests exercise 16 accepted copy/tail-split/call-or-parameter variants and
48 adverse variants, including the 200/201 boundary. Tree mutation removes the
write and must fail independent semantics verification. The generated-source
oracle checks 9,408 cases and rejects four mutations of write/callee/receiver/
getter behavior. Actual method14779665 is tested from the emitted full callback,
including width/height effects, against original instruction order in 3,200
controlled cases; neither test claims Ark or whole-application execution.

The first full export exposed one work-budget regression: rejected assignment
proposals consumed half the remaining family allowance on each small method.
Before full verification, an unplaced proposal now returns the measured cost of
successful preceding passes plus its placement census. Fallback charges that
exact cost only when certified; failures inside unmeasured subpasses retain the
conservative full-allowance charge. Work/memory exhaustion still propagates.
Adverse tests require identical reported work under different sufficient budgets.
This is accounting of completed work, not a raised budget or suppressed failure.
