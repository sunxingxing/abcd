# Optional selection consumed by a member Reference

A parenthesized optional call/access is used as a member call's base inside an
earlier captured member invocation. The VM's base and explicit receiver are one
native Reference observation, provided the callee identity and receiver match.
Unlike a continued optional chain, `(x.a?.f()).g()` must throw when a is nullish.
The ordinary earlier-value and continued-chain forms are independent controls.

The differential oracle observes getter/call order and counts, all three receiver
identities, callee replacement during argument evaluation, computed keys, skipped
arguments and arbitrary exceptions at each event. Four compiler commands and all
source/ABC hashes are pinned in the manifest. Sources are evaluation oracles and
are never decompiler inputs.

The same proof is exercised with truthy fallback, nullish fallback and ternary
selection results used as member bases. Falsy primitives distinguish `||` from
`??`; receiver checks include both chosen objects. Seven semantic mutations test
receiver loss, optional boundary, callee/getter/argument order and truth domains.
