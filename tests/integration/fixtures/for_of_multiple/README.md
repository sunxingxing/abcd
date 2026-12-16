# Multiple abrupt exits from a synchronous for-of

`build.json` records the pinned DevEco compiler SHA-256, every source/ABC hash
and the exact O0/default commands. The sources are independent evaluation
oracles. Only ABC paths go to the engine.

- `multi`: one activation, break / return payload / body throw / same-loop
  continue. The tail visit makes continue observably different from fallthrough.
  The engine must publish; `for_of_multiple.mjs` checks270 traces including
  return lookup/call failures, missing/null return, primitive results and body
  Throw priority. Source assignment-form binding is allowed because this
  iteration binding is noncaptured.
- `liveout`: retained last value after break and exhaustion. The source oracle
  checks that the published function uses the correct continuation and value.
- `several_breaks`: two break continuations and an exhaustion continuation.
  The copies transport different tuples and preserve loop-carried values.
  A captured parameter also exercises lexical-lifetime checks in the same method.
- `labelled`: outer continue/break and return from a single-pass body.
- `outer_exit`: a copied item, early return and distinct inner/outer breaks.
  The observable round count distinguishes the two landing sites.
- `nested`: return/throw crosses inner and outer close. The oracle checks
  close order and how failures from the inner close reach the outer iterator.
- `async`: await in the body with rejection and close priority checks.
- `catch`: a surrounding effectful user catch. Now publishes after sealed
  statement/ordinary-try composition;162 independent trace cases cover it.
- `saved_iterable` (O0, O1 and O2): the producer runs inside a try, the catch
  returns early, and iteration begins afterward. The oracle checks receiver
  identity, producer and acquisition failures, and successful exhaustion.

See
`docs/design/source-recovery/for-of-multiple-exits.md` for the boundaries.

`tests/tools/for_of_multiple_roundtrip.py` reuses the strict SDK assembly helpers
from `grouping_bytecode.py`. It preserves full method/assembly diffs, counts the
real acquisition/return-read/object-check/receiver-call instructions, and reports
recompiled protocol verification separately from compilation and Node evidence.
