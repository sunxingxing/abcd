# Conditional construction with a numeric nullish fallback

An optional property decides whether to construct an object whose field has a
numeric nullish fallback, inside a member-call argument. Default compilation
saves the numeric fallback before allocation and uses it across the nullish
selection. It currently refuses the saved callee Reference; O0 completely
recovers. The manifest pins compiler/source/ABC hashes, commands and the exact
default refusal. A refusal is evidence of a gap, not successful decompilation.

The independent sequenced model checks 3072 observations of absent sources,
truthy/falsy flags, nullish/falsy field values, getters and injected faults,
callee mutation, receiver identity, own field spelling and signed zero/NaN.
Negative models delay callee lookup or replace nullishness with truthiness.
O0 must pass syntax and the same runtime differential. Source is not an engine
input; Node execution is not Ark/device validation.

Diagnostic controls with a string fallback or no nullish field fully recover;
a direct predicate instead of optional access still fails with integer
fallbacks 0 and 7. Negative zero, false, null and a parameter fallback recover
in the controls. This isolates saved fallback ownership in conditional construction,
not optional-chain syntax or a particular property/constant spelling. A general
fix must account for value availability, scope and original effect/exception
order; it cannot dispatch on zero or copy a source sidecar.
