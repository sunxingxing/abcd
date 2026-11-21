# Computed Property Stores

Pinned reference: OpenHarmony-v7.0-Release, identities in the reference lock.
`interpreter-inl.cpp` STOBJBYVALUE_IMM8/IMM16 reads object/key registers and
accumulator RHS, saves/restores acc around the IC/fast/slow paths. The slow
`RuntimeStObjByValue` in `runtime_stubs-inl.h` checks object coercibility,
converts the key, then calls SetProperty with strict=true.

The existing semantic `ValueWrite` now imports as `ValuePropertyWrite` with
base/key/stored-value uses and no result. Effects and original-PC provenance
remain those of the original instruction. It is never a removable pure op.
Own definition, super/private access and indexed runtime operations are not
admitted by this mapping.

The common expression forest emits an AssignmentExpr with a ComputedKey.
The source must be strict; the independent operand checker rejects sloppy
trees. Simple assignment evaluates the base and key expressions before the
RHS, then converts the key during PutValue. The original store owns that
conversion and [[Set]]. The common evaluation schedule preserves the base,
key and value operands and their execution order. Standalone statements keep
the prior materialized RHS. When a consumer uses the assignment result,
the common schedule can inline its RHS after proving ordering, availability
and exception correspondence. See [ECMA-262, computed property access](https://tc39.es/ecma262/2025/multipage/ecmascript-language-expressions.html#sec-evaluate-property-access-with-expression-key).

Tests include narrow/wide import and acc preservation, independent rejection of
reordered key and RHS effects, swapped base/key and sloppy mode, and encoded creation/body
through PreparedFamily/FamilyEmission and an executable JS oracle. A store's
original PC maps directly to its generated expression interval. Integration
cases compare traces, exception identity/type, final state and receiver/value
identity. They do not compare engine-specific TypeError text and are not a
pinned Ark VM differential execution. No whole-corpus completion follows.
