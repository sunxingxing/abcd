# Optional-call argument programs

These independent source oracles cover nullish fallbacks, constructors, ordinary
conditional and logical branches, multiple ordered arguments, nested optional
calls, value calls, captured inputs and exception handling. The engine consumes
only the pinned ABC files. `manifest.json` records compiler commands and hashes.

`arguments.js` has default/O0 and API12/default/O0 pairs. `guarded.js` has default
and API12 optimized pairs. Its O0 variants still fail earlier in call-reference
analysis (`CallPlanError:4 / CallReferenceError:1`); this printer recovery does
not claim to solve that admission gap. The focused investigation retained both
failed configurations under `build/review/codex-big-print-refusals/`.

The Node harness compares per-event traces, original receiver, argument values,
constructor identity, returns and throws (including thrown `undefined`) across
null, undefined, non-callable and callable targets. Mutations remove the optional
guard, destroy the receiver, or force fallback evaluation. Native tree tests
separately cover split blocks, 200/201/geometric sizes, precise budgets, callee
writes, zero-argument calls and abrupt-completion barriers.
