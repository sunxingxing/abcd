# Conditional construction with a numeric nullish fallback

An optional property decides whether to construct an object whose field has a
numeric nullish fallback, inside a member-call argument. Default compilation
saves the numeric fallback before allocation and uses it across the nullish
selection. Both default and O0 now completely recover the saved callee Reference.
The manifest pins compiler/source/ABC hashes, commands and the exact historical
default refusal. Both variants must fully decompile.

The independent sequenced model checks 3072 observations of absent sources,
truthy/falsy flags, nullish/falsy field values, getters and injected faults,
callee mutation, receiver identity, own field spelling and signed zero/NaN.
Negative models delay callee lookup or replace nullishness with truthiness.
Both variants must pass syntax and the same runtime differential. Source is not
an engine input; Node execution is not Ark/device validation.

Before the fix, controls with a string fallback or no nullish field recovered;
a direct predicate instead of optional access still failed with integer
fallbacks 0 and 7. Negative zero, false, null and a parameter fallback recovered
in the controls. This isolated saved fallback ownership in conditional construction,
not optional-chain syntax or a particular property/constant spelling. Recovery must account for value availability, scope and original effect/exception
order; it cannot dispatch on zero or copy a source sidecar.

The simplifier now rematerializes immutable language literals on their original
phi edges. Each edge has an independent ValueId; exact literal bits, origin and
all redirected phi occurrences are checked. Shared inputs remain shared until
this explicit transformation, rather than being declared single-use. New
transfer origins inherit the location but not a tombstoned operation's elision.
