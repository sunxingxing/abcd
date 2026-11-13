# Shared argument result across catch snapshots

`shared.js` is evaluation-only source. The engine receives only its paired ABC.
The manifest pins the es2abc binary, source/ABC hashes, and exact default/O0
commands. Both variants currently refuse the outer member call with
`CallReferenceError::kNotInline`; this fixture is an explicit recovery gap.
The boundary test accepts future complete output only after syntax checking and
the same runtime oracle. A passing refusal test does not count as recovery.

The inner `make()` result is the second call argument and the later return value.
The catch sees `undefined` if the callee getter, `first()` or `make()` throws,
but sees the produced value if the outer method throws. The assignment occurs
only on `make()`'s normal completion, before invocation of the retained callee.
A shared handler alone therefore does not prove equal exceptional snapshots.

The Node harness compares the source with an independently sequenced model in
360 scenarios, including receiver identity, callback changes to the getter's
returned callee, value/error identity, undefined exceptions and handler throws.
Three negative implementations delay the saved assignment, read the callee too
late, or repeat the producer. When generated output is supplied it must match
all observations. This is source-level evidence, not Ark/device execution.
