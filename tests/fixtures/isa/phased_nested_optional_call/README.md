# Nested optional-chain argument under a retained member reference

The engine receives only the default/O0 ABC files. `source.js` is an independent
source oracle; the manifest pins its hash, ABC hashes, compiler hash and commands.

The default profile now requires complete generated source; its former refusal
is retained as `prior_refusal`. O0 still pins an exact `expected_refusal`: its
selection family is discovered, but the copied phi feeding the nullish selection
is not yet publishable. A passing refusal is not successful recovery. This fixture reproduces the nested
selection family in big.abc method 4046951 without using its names, offsets or
register allocation as production rules. The missing ownership join previously
limited these arguments to two optional accesses; selection-scope LCA now joins
nested consumers. Existing discovery admission limits remain implementation gaps.

Successful output must
pass Node syntax and the same independent, explicitly sequenced model in 784
cases: null/undefined at each hop, falsy final values, faults at every getter/call,
receiver identity, argument identity and mutation of the callee by a later getter.
Negative implementations move the callee getter or replace `??` with `||`.
These are source-level observations, not Ark/device execution.
