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

`unresolved-call.js` is a separate pinned failing probe, not one of the four
passing fixtures. A member callee is evaluated before a logical argument. The
current draft emits two catch saves before that call statement; the argument's
save then reaches a callee exception that expects the earlier save. Fresh
`VerifyExceptionStageRecovery` rejects the definition mismatch, reported by the
outer route as `TreePrintError::kUnsupportedContext`. The original saved operand
is the same in this probe, but that fact alone is not a dynamic value-equivalence
or effect-motion proof. Wrapping the whole callee in a comma can lose its member
receiver; wrapping the whole call moves the argument save before the callee.
A fix must model the actual evaluation entry and independently prove the saved
value, lifetime, exception coverage and execution count. The probe is listed in
`unresolved_probes` and does not increase the accepted fixture count.
