# Multiple await results visible to catch

The function saves two independently awaited results and then evaluates a lazy
member predicate and a selected member invocation. SDK/API12 default/O0 pairs
pin compiler commands and hashes. Sources are external differential oracles,
never engine inputs.

Each configuration runs 18,432 cases: independent first/second thenable rejection,
primitive and resolved await, arbitrary thrown values at observable boundaries,
falsy/truthy predicates, getters, receiver identity and both catch-visible values.
Seven syntax-valid mutations are detected: omitted awaits, either wrong snapshot,
wrong short-circuit operator, lost receiver and premature member evaluation.

Conservative source flow includes provisional TDZ exits between private saves.
Raw identity, source availability, reaching definitions and handler correspondence
must be checked before initialization/value solving. Execution-count obligations
are retained by point identity, then checked on that same projection's solved
completions. Real exception and suspension exits remain in the shared graph.
No opcode, register, block, slot-count or sample-name rule is involved.
