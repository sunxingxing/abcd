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

## Integration obligations still open

- CellParameterSource now distinguishes CellParameterCapture from
  CellParameterFunction, retaining the actual creation OpId. The diagnostic
  reports creation rather than a fictitious outer cell/read/guard. Connect this
  occurrence to the verified family binding; never infer a lambda from the child body.
- Preserve raw entry, initialized formal and body cell identities. A closure may
  capture an earlier formal and a returned closure may mutate the defaulted
  formal. Moving the default cannot create a second independent mutable cell.
- Residualization now separates signature captures and signature creations,
  keeps original creation/site/parameter identities, and retains each real
  exception event (including the absence of an event for a nonthrowing creation).
  Independent source correspondence checks the original input map, retained
  origin, removed body event and initialized-formal store. Rebind the child using
  this original creation environment: the residual input map intentionally has
  no live entry for an operation owned by the signature. Direct capture binding
  now uses the retained original environment and allocation OpIds, while the
  original CapturePlan still independently checks initialization and identity.
  Family-level descendant demand aggregation remains to be connected.
- Build and independently verify the signature's real function expression using
  the existing family binding. default_signature and parameter_recovery currently
  require a captured SymbolExpr; ParameterExpressionTree also lacks function
  creation. Merely accepting the producer in discovery is insufficient.
- Keep missing-only evaluation, per-invocation identity, initializer order,
  parameter scope, capture lifetime, ABI length and body/source flow checks.
  No guard fabrication, fake callback body, shared hoisted closure, or dummy
  `= undefined` signature may stand in for the real initializer.
