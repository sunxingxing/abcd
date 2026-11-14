# Conditional spread operand

Targeted regression for LazyArray record 4380458, method 4381330 in big.abc.
The engine receives only ABC. The paired source and independent Node model are
validation inputs, never engine recovery hints.

`optional` has an array allocation followed by a conditional join, then spread.
`chosen` additionally has selected callbacks, a prefix and a suffix callback.
The combined original record still refuses at `chosen` in default/O0 and
API 12 default/O0 with
ArrayInitializationError::kOperand. The manifest pins exact compiler, input and
source hashes and each typed failure. Successful recovery automatically requires
an emitted-source differential; the current refusal is not completion.

The model explicitly drives the iterator protocol instead of using a spread
literal. It checks 528 scenarios: undefined-only fallback, null/noniterables,
arrays with holes, Unicode strings, getter/iterator/next/done/value effects,
receiver identity, selected callbacks, suffix order and thrown-value identity.
Six mutants detect nullish fallback, reversed selection, eager evaluation of
both arms, early suffix evaluation, and reading either merged input before
its defining selection. This is Node/source-oracle evidence,
not execution of the ABC in Ark.

The remaining buffered-prefix gap is at ArrayInitialization::Operands: a late phi is
not an OpResult and has no eager RHS tree. The raw private array proof runs
before BuildPhaseSelectionOperands/ComposePhaseExpressions. Recovering this
requires composition with common conditional-region and value-availability
proofs; treating a late phi as available at allocation, inventing an eager arm,
or ignoring its effects/exception edges would be incorrect.

`early.js` provides the equivalent observable computation with selection before
allocation. Its four pinned compiler modes must emit complete source and pass
the same 528-case differential; they do not have an allowed-refusal entry.
This contrast separates conditional-value recovery from placement of a literal
whose allocation precedes its conditional operand.

A temporary diagnostic that admitted late phis and bypassed original effect
predecessors produced `[...void 0]` before the retained condition. The independent
oracle rejected that output. The diagnostic changes were reverted; this is
negative evidence, not a recovery strategy. Correct support must establish the
literal's source execution position as well as operand identity and effect order.

`late.js` now requires complete emitted source in all four compiler modes. It
retains the late conditional of `optional`, while `chosen` uses the already
supported selection-before-allocation form. Each output runs the full 528-case,
six-mutant oracle; none has an allowed-refusal entry. Allocation placement uses
normal SSA dominance, actual consumers, operand dependencies and cycle identity.
It moves only the fresh allocation; all callback and spread events stay ordered.
The original buffered-prefix `chosen` still observes its array cursor before the
join and cannot use this transformation. Its explicit refusal remains a gap.
