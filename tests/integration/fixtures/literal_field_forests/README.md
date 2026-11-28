# Staged object fields under a saved member callee

`build.json` pins the compiler SHA-256, exact O0/O2 commands and source/ABC hashes.
Only ABC reaches the decompiler. `fields.js` is the independent Node oracle.

- `run`: a saved getter/callee and receiver, then four ordered own definitions;
  guarded capture/member read; a retained constructor followed by two selected
  arguments; a final selected value.
- `conditional`: guarded member calls in both arms of a field selection, with
  getter-traced siblings before/after that field. Existing checked Reference
  proofs must close each arm before the outer literal is composed.
- `shared_selection`: an optional read supplies the second predicate of a
  shared-arm test. The other arm includes an optional indexed access. Tests
  cover nested fields, a trailing argument and an awaited field. In O2 one
  immediate supplies both the length comparison and the selected index. The
  O0 and O2 oracles check 160 scenarios across the two source contracts,
  including repeated getters, coercion and throws, own definitions and
  the saved receiver.
- `tdz`: calling a closure before its captured `let` initializes remains
  refused at `FunctionTreeError::kSemantics > TreeSemanticError::kFlow >
  TreeFlowError::kStructure > TreeObligation::kSemantics`.

`literal_field_forests.mjs` compares engine output against the independent
source under both contracts (352 scenarios): callee/getter/constructor/branch
throws; receiver identity; replacement during field evaluation; property keys,
values and descriptors; inherited setters must not execute. Wrong field,
callee and selected-arm mutations must change the trace.

`staged_field_roundtrip.py` recompiles original and emitted sources at default
optimization and O0. It imports the assembly reader from grouping_bytecode.py,
retains all unnormalized per-method differences, and performs the documented
AST-based identifier export-alias adaptation independently on both sources.
Differences are evidence, never renamed/register-normalized into equality.
