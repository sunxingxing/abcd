# Captured lexical assignment results

`cells.js` is evaluation-only source; the decompiler receives only the paired
ABC. `manifest.json` pins the compiler, source and ABC hashes and exact default/O0
commands. `tests/integration/cell_assignment_values.mjs` compares both generated
modules with the original under Node (408 scenarios and three negative oracles
per module). This is a source differential oracle, not Ark/device execution.

The factory covers `o.m(saved = make(), o.tail)` in ordinary and try/catch bodies.
The callee getter, RHS callback and later getter may observe or replace `saved`.
The argument must retain the RHS value even if the later getter changes the cell.
Tests preserve receiver, value/error identities, effect order and the last store
when an operation throws. `deferred` and `deferredGuarded` exercise a closure that
observes the cell's TDZ before its first store: that store must remain a native
lexical declaration. The oracle rejects delayed writes, reloading the argument
from the cell, and hoisting the TDZ declaration as `var`.

The selected-result store checks that omitted reads are absent from normal
selection effect intervals. `optionalFactory` retains paired read/TDZ-check
ownership across optional invocation and a subsequent captured-cell reset.
