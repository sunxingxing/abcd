# Shared key inside and after a nested optional argument

`source.js` is an independent evaluation oracle, never an engine input. The
manifest pins default/O0 ABCs, source and compiler hashes, and compiler commands.
Default must emit complete source; O0 retains its exact typed refusal until the
copied-phi/nullish consumer gap is recovered.

The compiler retains one numeric key for both an optional argument and a property
read after the call. Selection dependencies must be considered together: the
inner read belongs to the candidate expression, while the later read needs the
saved binding. A later read is admissible only with the common completion proof;
early reads and exception bypasses are not made safe by shared identity alone.

The independent sequenced model checks 896 combinations of nullish intermediate
values, falsy results, getter/call faults, receiver identity and late callee
mutation. It observes the final property read only after successful invocation.
Mutants read that property too early or substitute truthiness for nullishness.
Passing the O0 refusal is not recovery; the Node observations are not Ark/device
execution. This fixture mirrors the semantic issue in big method 4047196 without
using its name, offsets, instruction layout or register choices as engine rules.
