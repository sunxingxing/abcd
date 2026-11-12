# Early pure values and catch snapshot entry

A pure `typeof` or strict comparison is computed before a try body. A getter in
the try updates a value read by its catch, then a member invocation consumes an
expression using the earlier pure value. An already-inlined pure operand's SSA
definition is not the execution point for saving the later catch value.

Four pinned SDK/API12 default/O0 profiles cover both conditions, selected calls
and a retained-value control. The differential harness observes getter/call and
coercion order, receiver identity, all catch-visible values, branch choice and
arbitrary thrown values. Six semantic mutants verify oracle sensitivity.

`unresolved.js` replaces the early pure computation with a getter. It remains a
separate unresolved probe, excluded from passing profile counts. Moving catch
staging before that effect is not justified; the current implementation does not
yet recover an alternative legal schedule. Sources are only external oracles.
