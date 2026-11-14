# Abrupt decision continuations beside a member call

A member callee is read before an optional argument. Later, an independent
short-circuit decision shares a body with an early return and a continuing arm.
Requiring the continuation to postdominate the early return forced the entire
method into forward regions, hiding the earlier argument selection from reference
recovery. The fixture reproduces this interaction without application identities.

All four pinned configurations (default, O0, API12, API12-O0) emitted
CallReferenceError:kNotInline with the frozen 6687c873 CLI. The repaired CLI emits
complete source for all four. The source stays outside decompiler inputs.

The independent imperative Node oracle checks 864 observations per configuration:
all guards, both chosen return paths, null/undefined/object optional bases, getter
and call order, receiver identity, and faults at every event. Three source mutants
remove an early return, reorder the getter and argument, or lose the receiver.
This is source differential evidence, not Ark/device or whole-application execution.
