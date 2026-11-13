# Nested optional-chain argument under a retained member reference

The engine receives only the default/O0 ABC files. `source.js` is an independent
source oracle; the manifest pins its hash, ABC hashes, compiler hash and commands.

Both profiles currently refuse the outer member call. The fixture reproduces
the unresolved nested selection family in big.abc method 4046951 without using
its names, offsets or register allocation as production rules. One- and two-hop
optional member arguments recover; three-hop named and computed variants refuse.
This is an implementation gap, not a language limit. The final nullish fallback
is not necessary to reproduce the gap.

The boundary test pins the exact typed refusal until complete output is possible.
A refusal passing the test is not successful decompilation. Successful output must
pass Node syntax and the same independent, explicitly sequenced model in 784
cases: null/undefined at each hop, falsy final values, faults at every getter/call,
receiver identity, argument identity and mutation of the callee by a later getter.
Negative implementations move the callee getter or replace `??` with `||`.
These are source-level observations, not Ark/device execution.
