# Captured parameter initialized by a closure

This reproduces Decorators method 4373794: its fourth formal is stored in a
local environment, tested for undefined, and initialized by a genuine function
creation. The original default closure 4372964 returns false. CellParameterDefaultProof now distinguishes the actual function creation from
an incoming lexical load followed by a TDZ guard. Its certificate proves only
the raw private initialization relation, not a source signature or family binding.
The fixture does not ask the engine to use the paired source.

`bind` tests a closed default closure, with its parameter also read and updated
by a returned closure. `captured` adds a default closure that captures an earlier
formal, then checks that a later body assignment is visible to that closure. Four pinned compiler modes all retain the exact current refusal. A
future successful output automatically must pass the same source differential;
refusal is not decompilation success.

The independent model uses explicit body initialization and rest arguments,
not native default syntax. Seventy-six observations cover function length, omitted
versus undefined/null/false/zero input, fresh default closure identity per call,
provided callback identity, argument and receiver binding, thrown identity,
mutable parameter sharing and capture of earlier values. Five mutants substitute
a nullish default, share one closure across calls, lose parameter updates, lose
the earlier-formal capture, or disconnect it from a later body assignment.
Current decompiled=false means source-oracle coverage only, not ABC execution
or recovered-source acceptance.

## Current integration boundary

Closed defaults and defaults capturing an enclosing function now pass full family
publication and runtime comparison in `../closed_function_default`. Signature
creation occurrences are indexed separately from removed body operations, and
capture aliases, capture verification and family ownership consume that index.

This combined record remains refused at `captured`: its default callback captures
an earlier parameter of the same invocation. The body-local copy is not visible
in the parameter scope, and cannot replace the shared native mutable parameter.
The manifests pin that scope refusal; no source-success claim is made for it.
