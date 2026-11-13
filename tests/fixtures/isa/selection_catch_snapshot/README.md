# Catch saves inside selected expression values

The four source oracles combine await with nested &&/||, independently
composed arithmetic operands and optional invocation with a later observer. Catch observes the pre-await or resolved value.
SDK/API12 default/O0 compiler commands, sources and ABC hashes are pinned.
Sources are external runtime oracles only, never engine inputs.

Each configuration runs 414,720 differential cases over falsy/truthy flags,
primitive/Symbol/coercing-object operands, ordinary and thenable await,
resolution/rejection, arbitrary thrown values, getter/coercion order and receiver
identity. Nine syntax-valid mutations must differ from the source oracle.

Shared catch saves belong to their certified expression entry. They must stay
inside the actual selected operand, including through arithmetic composition.
The generator rewrites expression ownership edges and preserves original action
identities; independent verification recovers each comma prefix, original copy
origin, private binding and forwarded value. The existing source-flow verifier
checks handler, snapshot availability, reaching definitions and execution count.
A save hoisted ahead of the lazy selection is not accepted by skipping a statement.

The prior nested probe remains pinned under decision_catch_snapshot; this suite
supplies four passing compiler profiles and a runtime harness for that gap.

`unresolved-call.js` remains pinned as the historical member-callee/selected-
argument probe. It is now covered by `call_catch_snapshot` in four compiler
configurations. Its original ABC is unchanged. The fix joins already-certified
Reference ownership before forming shared snapshots; it does not relax reaching
definitions or wrap a callee in a comma that would lose its receiver.
