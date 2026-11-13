# Arithmetic spanning a nested conditional argument

The outer conditional arm evaluates a left arithmetic operand before an inner
conditional, then combines both values after the inner join. The member callee
is read before the entire argument. This independent source reproduces the
ownership gap exposed by big method 4212641 without using its names or constants.
Single-selection arithmetic and nested selections without the spanning operand
recover in diagnostic controls.

Both default and O0 currently refuse the saved callee Reference. The manifest
pins hashes, compiler commands and exact typed refusals; these refusals are not
successful decompilation. Source is used only as an external oracle.

The sequenced Node model checks 3072 observations: primitive and boxed operands,
getter and Symbol.toPrimitive order, injected faults, receiver identity, signed
zero/NaN and callee mutation. Negative models delay callee lookup or evaluate the
inner selection before the left operand. A future complete output must pass the
same differential. Node evidence does not establish Ark/device execution.

The current discovery path rejects a retained prefix in the child header, while
its fallback arm coverage has no nested selection ownership. Arithmetic may
invoke user conversions and throw: permitting an extra placement kind alone is
not a proof. Recovery requires common ownership and effect/exception-order
analysis across the nested region, with indexed rather than per-branch scans.
