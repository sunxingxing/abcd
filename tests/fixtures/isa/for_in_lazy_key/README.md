# for-in keys in lazy decisions

`select` combines a for-in key with a short-circuit predicate and an else write.
The conditional path may carry a pure copy of the native enumeration key.
That occurrence belongs to the loop statement, not a standalone expression.
Four fixed ABC/source pairs cover default/O0 and API12 default/O0. All must emit
complete source, with no allowed refusal. The engine receives only ABC.

The frozen pre-change binary refuses all four with a missing expression for
kForInEvent inside a decision. Merely adding a builder mapping reaches a later
flow-placement refusal. The independent flow verifier must also confirm that
the original occurrence is pure and maps to its already verified native loop;
acquisition/advance effects are not admitted into the lazy expression.

The independent model enumerates a known key list rather than using for-in. Its
2,340 cases exercise six flag values, six target getter behaviors, five source
values, and thirteen fault positions. It compares inherited and own keys,
non-enumerable exclusion, getter/setter order, repeated source reads on fallback,
stored identity, and thrown-value identity. Three mutants invert the flag,
eagerly read the source, and incorrectly reuse a source read for the else write.
This is source/Node evidence, not Ark execution.
