# ABC Decompiler Rules

Applies to code, tests, tools, documentation, and agents. Implementation is
authorized. Linked specialist contracts remain binding.

## 0. Goal and Reference
- Current priority: recover record paths/file names, module imports/exports,
  class layouts/fields, globals/locals, function names (including async) and
  signatures before expanding function-body decompilation. Publish structural
  artifacts as explicitly incomplete; never fake executable bodies or confuse
  record metadata fields/register slots with source class fields/variables.
- Current gate: finish instance fields, global variables, complete source
  signatures and function-body integration before resuming broader corpus
  completion work. Evidence-only metadata is not completion of this gate.
- C++20; semantically faithful, analyzable JS/TS/ArkTS, one file per record.
  Assembly, fake bodies, and copying sidecar source are not successful
  decompilation. Keep evaluation source outside engine inputs.
- Reference official `OpenHarmony-v7.0-Release` and identities pinned in
  `docs/reference/openharmony-v7.0-release.lock.json`; retain historical ABC
  support through explicit container, ISA, and semantic profiles.
- Prefer proven industry algorithms and implementations. Document provenance,
  prerequisites, complexity, licensing, maintenance, and measured tradeoffs;
  pin dependencies. Never trade correctness for speed or apparent coverage.

## 1. Names and Types
- Use short, meaningful, consistent domain names; avoid vague catch-all names
  (Manager, Helper, Utils, Common, Data, Process) and invented abbreviations.
- Use enums, strong IDs, class fields, typed records, and variants for semantics;
  handle alternatives exhaustively. No semantic string tags, string-keyed bags,
  or dispatch on opcode names, diagnostic text, printed IR, or source fragments.
- Strings are restricted to logs and necessary textual data/boundaries: generated
  source, names, literals, module specifiers, paths, serialized labels. Validate
  explicit boundary mappings; internal semantics remain typed.
- No magic numbers: name/type constants or generate specification tables for
  widths, opcodes, flags, versions, ABI slots, sentinels, and limits; cite their
  source. Prefer typed absence. `kPairwiseLimit = 200` does not justify
  selecting a quadratic production algorithm.

## 1a. General Recovery, No Sample or Shape Patches
- Never dispatch recovery using sample paths, application/record/function names,
  sidecar source, printed text, or diagnostic strings. Derive the violated
  semantic obligation from a reported failure and reproduce it independently
  under the fixture rules in §4.
- Do not add a local opcode sequence, fixed register/PC layout, exact graph
  shape, operation whitelist, fixed number of selections, or same-block rule to
  make one case pass. Model instruction meaning through pinned ISA/profile
  adapters and recover structure through common value/reference, def-use,
  dominance, control dependence, effect order, and exception analyses.
- Distinguish language/VM invariants from implementation admission limits.
  Keep real identity, receiver, side-effect, scope, exception and resource
  requirements. Prove them with the general model; do not treat one recognized
  compiler layout as their definition or remove correctness checks blindly.
- Existing structural fast paths may remain temporarily while their common
  replacement is implemented. They must have explicit prerequisites and a
  documented coverage gap; do not expand them by adding more local patterns.
  Equivalent register allocation, copies, block splitting and independent
  expression composition must not require new production match branches.
- Recovery checks must state the semantic obligation they prove and use the
  common analysis that owns it. Once availability, identity, execution count,
  effect and exception order are proved, do not add a block-layout, adjacency,
  producer-list or selection-count check as a second admission condition.
  A representation limitation must be documented as an implementation gap,
  never described as a language invariant. Review new recovery conditions
  against docs/design/source-recovery/shape-restrictions-audit.md; exercise
  equivalent register/copy/block variations and adverse semantic cases.

### Required generality review for every large-input decompilation issue

- **Review the recovery rule as well as the failing record.** Before selecting
  a fix, identify the potential shared cause, the conditions under which the
  solution can extend, and the closest other ways to trigger the issue.
  Validate whether one shared mechanism handles those cases. If the repair
  only restores the original record, document which part of the generality
  review is still open and what evidence would resolve it.
- Apply this review to every decompilation issue found in a large input, including
  wrong or partial output, explicit refusals, timeouts, and memory exhaustion.
  This includes regressions in previously recovered records and each distinct
  failing obligation within the same record. Reuse the review evidence across
  records once their shared cause is verified.
  Run the four checks below before choosing a fix and confirm the answers with
  evidence before closing the issue. Identify the first failing stage and the
  semantic, ownership, or resource obligation it violates. Trace that
  obligation from the analysis that establishes it to the recovery paths that
  consume it, even when their diagnostics differ. Compare their proof conditions
  before deciding whether to extend the shared mechanism. A newly exposed
  failure after a fix is subject to the same review.
- Consider other language constructs, combinations of control paths, and
  equivalent compiler lowerings that could expose the same cause. Use targeted
  variants that change one relevant condition at a time to establish where the
  shared proof applies. Compare the earliest failing obligation across those
  variants, including cases with the same diagnostic. Identify the semantic or
  resource conditions under which an additional case can reuse the solution as
  written and which cases require a different language or VM rule.
  If an earlier fix addressed the same obligation, explain why this case
  escaped its coverage and check whether that gap can recur at another
  consumer. Recheck a representative earlier case alongside the new one and
  verify which proof each uses. If both depend on the same obligation, make
  them use the shared proof or record the remaining gap. Look for stages that
  still derive the fact independently or lose it at a handoff. When multiple
  stages need that fact, assign its proof to one analysis and have downstream
  stages consume the same result across the handoff.
- Reuse or extend the shared mechanism that owns the obligation. Verify the
  fix on representative cases with the same cause and on similar-looking
  cases that require different behavior. Use an independently compiled case
  where available to show that satisfying the same conditions needs no new
  recovery branch. When the same obligation can arise from interacting features
  or control paths, include a representative combination after checking the
  relevant conditions individually. Include size or lifetime variants when they
  can expose the same resource issue. For each representative case, assert the
  repaired invariant or check the relevant observable behavior. Successful source
  generation alone does not establish semantic coverage. Recheck previously
  verified cases affected by changes to the shared mechanism.
  When changing a shared mechanism, keep an equivalent case and a semantic
  counterexample in the existing regression suites. Reuse cases that already
  check the relevant obligation. If a case cannot reach end-to-end verification,
  keep a regression at the first stage that can test the obligation and record
  the remaining integration gap.
  When a fix changes a shared proof or its consumers, compare a relevant set of
  previously verified records with the last verified baseline. Investigate any
  loss of coverage or unexplained artifact change before closing the issue. Use
  targeted checks or an agreed batch for this comparison.
- Before closing each issue, answer these questions in the existing
  verification notes, with links to the analysis and regression evidence for
  each answer. A record's `complete` status does not close this review.

  1. **Is the cause shared?** Identify the first violated obligation and the
     other paths that depend on it. For cases attributed to a shared cause,
     use the pre-fix implementation to check that representative variants
     fail the same proof condition or omit the same fact at a handoff. Reuse
     existing baseline evidence where it establishes this. Before calling
     the cause isolated, check the closest equivalent lowering or recovery
     path and record what rules out the same cause there.
  2. **Where else could it occur?** Start from the violated obligation to
     identify unreported cases in other language constructs, combinations of
     features, control paths, compiler lowerings, or resource conditions.
     Probe the closest plausible case outside the original record and state
     which related cases remain unverified.
  3. **What can reuse the fix as written?** State the applicability conditions
     and cite the variants and counterexamples that establish those conditions.
     Distinguish verification at the repaired stage from end-to-end source
     verification.
  4. **Does one mechanism cover the shared cause?** Name the owning analysis
     and how its consumers use the same result. A new case that satisfies the
     same proved conditions must be handled without another recovery branch.
     If the common mechanism cannot cover a related case yet, record the
     missing proof or representation and a representative case for future
     verification. Keep that gap tracked after the record is fixed.
- Keep the agreed record order. Do the review within the current repair, and
  use targeted fixtures to exercise related cases together. Carry forward any
  open questions with the evidence needed to resolve them. When handing off an
  unresolved issue, record the current answer to each of the four questions and
  name the specific variant or recovery consumer still to verify. Reuse that
  record when work resumes or the same obligation fails in another record.

## 2. Performance
- Never calculate resource budgets in the decompiler. This applies to every
  build, including diagnostic builds. Do not assign, reserve, debit, refund or
  propagate estimated work units, elapsed time or memory allowances for a
  function, record, stage or operation. Do not walk containers to price a pass.
- Optional diagnostics may report elapsed time per method and peak RSS for the
  whole process. Crossing a diagnostic threshold must never stop a method,
  change recovery or alter output. Preserve actual allocation error handling,
  checked arithmetic, input validation, convergence and explicit cancellation.
- Test output, semantics, real failures and scaling. Never add synthetic
  exhaustion tests or require internal work counters to measure performance.
- Entire decompiler process peak memory must not exceed 1,500,000,000 bytes
  (1.5 GB), including all workers, file mappings,
  caches, IR, dependencies, and output buffers. Bound concurrency and memory,
  stream or spill when needed, report typed resource exhaustion rather than
  silently changing semantics. Verify peak RSS on full-corpus runs; allocator
  counters alone do not prove compliance. Aggregate child processes if used.
- Prioritize performance within correctness; define input/output dimensions and
  measure latency, allocations, and peak memory. Above 200 items, avoid O(n^2)
  or worse, including hidden repeated scans, copying, and per-variable graph walks.
- Prefer indexes, sorting, adjacency lists, sparse data flow, bounded worklists.
  Account honestly for dense inputs/output; use compact representations and
  resource limits, never discarded semantics. Small slow test oracles are OK.
- Test 200/201 and geometric scaling; follow `docs/design/algorithms.md`.
- At an analysis handoff, release temporary allocations when their last
  consumer finishes and transfer only the retained result. For performance
  diagnostics, measure memory at process level. Reuse a single immutable
  input image when available. Verify the backing descriptor at file and record
  boundaries and before publication. Keep streaming reads for uncached inputs.
- Assign each reusable topology, immutable index, and proof to one analysis
  owner. Borrow existing incoming and outgoing edges and pass checked results
  to later stages. Key reuse by the graph and plan revisions and by any edge,
  scope, exception, or evaluation assumptions the result depends on. Retain
  validation of each consumer's independent obligations.
- Give graph events and edges stable identities across incremental edits when
  their meaning survives. Keep structural membership separate from execution
  enabled by a proof. Propagate both additions and removals to dependent facts,
  including reopened exception paths and invalidated initialization. Stage
  tentative changes before publication and compare incremental results against
  a fresh construction on representative edits. Use fresh construction while
  an edit lacks a complete incremental publication path.
- Match the input, executable configuration, selection, and worker count when
  measuring an optimization. Record the production source revision, local
  overlays and digest for each frozen executable. Confirm that the baseline
  contains the intended production changes before comparing results.
  Measure calls versus actual builds or solves,
  exclusive thread CPU, wall time, and waiting separately. Check output bytes
  and report measured peak RSS on authorized full-corpus runs. State the sample
  or full-run scope of each result and preserve the matched evidence.
- For decompiled source parity, run exports with `--workers 8` only. Compare
  byte for byte with the retained eight-worker baseline for the same inputs,
  selection, and output options. Reuse that baseline when it matches.

### Performance review for recovery changes
- Before adding a fallback, identify the missing proof, the changed premise
  and a finite progress condition. Skip equivalent attempts on the same input.
  Reuse an unchanged search result, including a miss. Invalidate it when a
  dependency changes. Keep the best verified fallback and its failure details.
- Prefer repairing the affected operation or region. If a fresh plan is
  required, explain which dependencies invalidate the previous plan and reuse
  the independent checked inputs. Do not bypass a verifier with builder state.
- Keep uncommon syntax off the common path. Gate graph-sized scratch space
  and indexes on real candidates. Avoid clearing a full table for each
  candidate or traversing the same operand subtree for each consumer.
- In the change notes, identify affected paths, worst-case growth, and
  unchanged callers. Test both applicability and rejection, including stale
  data after edits. For a performance claim, compare matched large inputs,
  actual rebuilds versus requests, output digests and recovery categories.
  Use test-side or temporary instrumentation. Do not add production budgets
  or use a time or memory threshold to change recovery.
- For cross-machine comparisons, verify the loaded executable and libraries
  against each build manifest. Report local overlays and any unmeasured paths.
  A local microbenchmark alone cannot establish an end-to-end improvement.

## 3. Function Tasks
- Default asynchronous, parallel, lazy function decompilation: proven bounded
  executor, bounded worker count, cancellation, backpressure. No thread or
  unbounded std::async per method, or blocking on same-pool queued dependencies.
- Deduplicate in-flight work, isolate mutable method state, publish immutable
  results, preserve file lifetime, schedule dependencies and handle cycles.
  Confine unsafe upstream readers without eagerly loading every method body.
- Keys include file identity, profile, stage, rules/engine revisions, and options.
  Follow `docs/design/method-tasks.md` for cancellation, eviction, failure and
  ownership contracts. Sync/single-worker modes wrap this system; engine
  concurrency is distinct from recovered JS async semantics.
- Use the common in-process limits and cancellation points for method recovery.
  Warn at 1 second and flag the baseline after 2 seconds. Neither threshold
  interrupts a method or changes its output. Observe whole-process memory
  under §2. Remove local estimates and cumulative work allowances from recovery
  decisions. Do not introduce per-record, per-method or per-stage quotas.
  Preserve checked arithmetic, input bounds, stack safety, queue backpressure,
  real allocation failures and semantic validation. Keep optional measurements
  out of production admission. Report any remaining legacy accounting explicitly.

## 4. Maintainability and Tests
- Use only independently authored test cases. Compile minimal, project-owned
  source or generate synthetic ABCs with a test builder. Keep the source or
  generator and reproducible build instructions with any compiled fixture.
- Never use real application ABCs, public example binaries, external corpus
  files, or extracts of them as test inputs, expected output, or goldens. This
  includes local, optional, and CI tests. Renaming or anonymizing an extracted
  record does not make it an independently authored fixture.
- For a recovery fix, reproduce the semantic condition with a small original
  case, an equivalent variant, and a counterexample. Assert the relevant
  behavior or invariant. Replace legacy corpus-dependent cases with self-built
  equivalents before running or extending them, preserving their assertions.
- Use concise Prompt-in-Code comments at semantic, algorithm, version, ownership
  and concurrency boundaries: intent, invariants, forbidden changes, provenance,
  regression tests. Keep comments current; no trivial narration or boilerplate.
- Split files by coherent responsibility, not arbitrary line counts. Small public
  headers; isolated upstream adapters; generated files in build directories.
- Production in include/, src/, tools/; tests, fixtures, goldens, mocks, fuzzing,
  benchmarks in tests/, separated by domain/type with CMake/CTest targets.
  No production dependencies on test helpers or test-only public APIs.
  Keep build/test outputs untracked. Verify before claiming success.

## 5. Corpus Validation

- Keep real applications and private corpus details out of all tracked text,
  including source comments, tests, documentation, reports and configuration.
  Keep private evidence outside the checkout. Use real ABCs only for authorized
  direct diagnosis and focused verification of the reported issue, subject to
  the pauses below. Keep corpus inputs out of test registration and test
  dependencies. Record general verification results without identifying inputs.
- Pause regression and benchmark runs using the designated large input, including
  direct invocations of its record-level tests, until all ABC inputs in the
  active recovery scope decompile completely. Keep `ABCD_BIG_ABC_REGRESSION`
  off during the pause.
- While corpus regression scans are paused, use existing artifacts and limit
  new runs to direct reproductions and minimal checks of the current repair.
  Hold whole-package comparisons, batch exports for regression, and benchmarks
  until corpus regression scans resume.
- Include paired, batch and external corpora from local configuration.
  Keep confirmed dynamic and static
  inputs in their respective `dynamic/` and `static/` trees, preserving relative
  paths. Prioritize dynamic ABC recovery. Check readers before changing paths
  and retain paths still used by concurrent validation.
- Static ABC is temporarily unsupported. Persist classification, content hash,
  detector revision and evidence in `tests/corpus/abc-index.json`; reuse valid
  static classifications without repeated detection. Never modify input ABCs.
- Unknown versions, malformed files and decode failures are not static evidence.
  Separate classification from support; use typed skip reasons; invalidate by
  content/relevant rule changes, not path alone. Follow `tests/corpus/README.md`
  for bounded hashing, atomic persistence, concurrent access and reporting.

## 6. Agents and Git
- Build each pushed branch commit on GitHub-hosted runners. Keep manual
  dispatch available for targeted builds and releases. Skip tag pushes and
  branch deletion. Do not cancel earlier commits when new ones arrive.
- For a requested new release without an explicit version, increment the
  patch number of the latest published stable version by one (X.Y.Z to
  X.Y.(Z+1)). Honor an explicitly requested version. Set the CMake project
  version before building. Reuse that version on retries of the same release.
  After verifying the packages and their version output, create the matching
  vX.Y.Z tag on the verified build commit and publish the versioned packages
  and SHA256SUMS. Never move an existing release tag. Ordinary builds do not
  bump the version or create a tag.
- Continue development in the primary checkout on `feat/abc-foundation`.
  After verifying each integration, push this branch to
  `origin/feat/abc-foundation`. Preserve unrelated local edits and keep them
  out of integration commits.
- Before comparing or publishing a benchmark, identify the actual build inputs.
  Record the mainline commit, any included or excluded source edits, executable
  hash, input hash, worker count and output/telemetry flags. Label experiments
  with uncommitted dependencies. Before treating an optimization as delivered,
  verify that the tested source matches the pushed mainline, including changes
  inherited from earlier work. Resolve discrepancies without staging unrelated
  edits. Report source-only and debug exports separately.
- After each coherent task commit, refresh `docs/design/source-recovery/status.md`
  with implementation, build, verification and remaining-gate evidence.
  Periodic design audits are cancelled at the user's request. Report concrete
  architecture risks when encountered; do not schedule audits by commit count.
  Component completion never substitutes for end-to-end acceptance. Respect
  paused tests/RSS; reporting does not authorize resuming them.
- Choose agent models by difficulty: economical for bounded mechanical work,
  standard coding models for integration, stronger models for complex semantics
  and review. Give bounded ownership and sufficient context.
- Promptly commit coherent, verified changes; do not accumulate uncommitted code.
  Preserve unrelated user changes; never invent verification results.
- At most eight worktrees including the primary checkout. Reuse isolation;
  promptly clean finished worktrees only after checking cleanliness and preserving
  commits. Never force-delete unfinished work.

### Review recovery fixes from other worktrees

- Apply this review to fixes proposed by GLM5.4 through Claude Code and to
  other worktree contributions. Review the actual patch against the current
  integration baseline. Trace its production entry points, retries, fallbacks,
  and validation. Identify the existing graph, storage, and proof owners and
  check that previously verified reuse and invalidation still work.
- Reuse or extend the existing recovery path and its typed data structures
  when they can meet the obligation. Reuse topology, adjacency, indexes, and
  checked facts when their identity and prerequisites still match. Continue
  to verify each independent semantic obligation. The same review applies to
  an alternate route, a graph copy, a second solve, or a rebuild hidden in
  retries or verification.
- A new graph, data structure, rebuild, or recovery path is justified when
  the existing mechanisms cannot meet a demonstrated semantic, ownership,
  lifetime, or resource requirement. Before merging, show that gap on a
  reproducer, explain why reusing or extending the existing owner is
  insufficient, and bound the new work and storage. State when the new
  mechanism runs and which existing facts it still reuses.
- Require matched before/after evidence for affected paths. Verify the
  repaired case, an equivalent case, a semantic counterexample, and existing
  outputs touched by the patch. Compare actual graph construction, copying,
  and solving counts and relevant CPU or memory costs. Explain any increase
  against the demonstrated requirement. Use the agreed validation scope
  and record what broader verification remains. A recovery success alone
  does not establish performance acceptance.

## 7. Local Artifact Storage
- Write local builds and compiled test artifacts to
  `artifacts/build/` and decompiled sources, diagnostics, and export batches to
  `artifacts/decompile/` under the primary checkout. All linked worktrees share
  these roots. The limits after each command are 5,000,000,000 and
  100,000,000,000 allocated bytes respectively.
- Use `python3 tools/artifacts.py build` or `decompile` for local builds and
  exports. Check the corresponding directory once after each command exits.
  When above its limit, delete idle artifacts oldest first until it fits.
  Prefer retaining the new result. Keep inputs, permanent archives, Git
  worktrees, and dependencies outside these directories.
- Place each independent build or frozen before/after pair directly under
  `artifacts/build/` in its own named directory. Cleanup evicts top-level
  entries and can retire unrelated validation batches independently.
- Concurrent agents should give each validation batch its own decompilation
  scope. Use `python3 tools/artifacts.py decompile INPUT NAME --scope SCOPE`
  for `artifacts/decompile/SCOPE/NAME`. Standalone batch runners can hold
  `decompile_scope` while using their scope and call `trim_decompile` before
  releasing it. Keep all writes, including temporary outputs, inside the
  held scope. Scope exports run independently and serialize only their quota
  checks. Cleanup skips active scopes and rechecks the shared limit as
  each export finishes.
- Release the build lease when the decompiler exits. Keep the output scope
  leased through its quota check. For a standalone batch, finish using the
  binary before one quota check for the batch's scope.
- Use `python3 tools/artifacts.py clean` after standalone tooling writes to
  the managed directories and to apply the same policy on demand.
