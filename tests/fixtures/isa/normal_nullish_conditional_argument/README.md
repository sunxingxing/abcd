# Nullish selection in a conditional call argument

The independent source oracle combines a nullish value, an effectful comparison
operand, and an outer conditional inside a native member-call argument. Default
compilation currently fails CallReference::kNotInline for the saved callee; O0
must fully decompile. The simpler nullish argument and nullish comparison
argument both recover in diagnostic controls. This reproduces the normal-flow
boundary encountered by big method 4212753; it is distinct from the phased
optional-chain and literal-field fixes.

The manifest pins source/compiler/ABC hashes, commands and the exact default
refusal. A refusal match is not decompilation success. Future successful default
output must pass the same syntax/runtime differential as O0. The source oracle
is never an engine input.

The sequenced model has 896 observations of nullish/falsy values, strict equality,
getter and invocation faults, receiver identity and getter-time callee mutation.
Negative models read the callee after the argument or substitute truthiness for
nullishness. Node evidence does not prove Ark/device execution.

Recovery must preserve the callee Reference across both selection domains and
order the comparison operand between the nullish join and the final choice.
No fixed branch count, opcode layout or sample-dependent condition is a valid
replacement for the common ownership/effect proof.
