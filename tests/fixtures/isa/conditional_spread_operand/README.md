# Conditional spread operand

Targeted regression for LazyArray record 4380458, method 4381330 in big.abc.
The engine receives only ABC. The paired source and independent Node model are
validation inputs, never engine recovery hints.

`optional` has an array allocation followed by a conditional join, then spread.
`chosen` additionally has selected callbacks, a prefix and a suffix callback.
Default/O0 and API 12 default/O0 all currently refuse with
ArrayInitializationError::kOperand. The manifest pins exact compiler, input and
source hashes and each typed failure. Successful recovery automatically requires
an emitted-source differential; the current refusal is not completion.

The model explicitly drives the iterator protocol instead of using a spread
literal. It checks 528 scenarios: undefined-only fallback, null/noniterables,
arrays with holes, Unicode strings, getter/iterator/next/done/value effects,
receiver identity, selected callbacks, suffix order and thrown-value identity.
Four mutants detect nullish fallback, reversed selection, eager evaluation of
both arms, and early suffix evaluation. This is Node/source-oracle evidence,
not execution of the ABC in Ark.

The current production gap is at ArrayInitialization::Operands: a late phi is
not an OpResult and has no eager RHS tree. The raw private array proof runs
before BuildPhaseSelectionOperands/ComposePhaseExpressions. Recovering this
requires composition with common conditional-region and value-availability
proofs; treating a late phi as available at allocation, inventing an eager arm,
or ignoring its effects/exception edges would be incorrect.
