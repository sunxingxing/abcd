# Conditional iterable in an array spread

`collect(value)` returns `[...(value ?? [])]`. Both pinned compiler modes refuse
with ArrayInitializationError::kOperand; the exact failure and compiler/source/ABC
identities are recorded in manifest.json. This is an independent reproduction of
the operand category now blocking big.abc record 4380458 / method 4381330.

The Node oracle uses a nullish test and for-of accumulation independently of spread
syntax. Its 129 cases cover undefined/null, other falsy noniterables, strings,
arrays, object and negative-zero identity, fresh allocation, iterator/next getter
and receiver behavior, done/value reads, injected exceptions and iterator return
observations. Three mutants use truthy defaulting, return the iterable directly,
or use Array.from's array-like fallback. This currently proves the source model
and precise refusal only; it does not claim decompiled runtime acceptance.

ArrayInitialization::Operands requires unavailable operands to have OpResult
origins. The selected iterable has a phi origin, so it fails before ordinary
selection recovery. This pass runs before literal planning whenever a spread is
present; the existing array-element selection fixtures do not cover this route.
Consume/Event also require a linear original effect chain. Admitting a phi alone
would leave conditional allocation, effect and exception ownership unproved.
Recovery needs a shared selection/construction proof or a separately justified
private-allocation scheduling projection, with original control, effect order,
iterator exceptions and result freshness retained. No source/name/layout dispatch
or unconditional removal of the operand check is justified by this fixture.
