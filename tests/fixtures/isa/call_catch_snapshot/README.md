# Catch snapshots across selected call arguments

Five independent source oracles cover member callees with || and && arguments,
earlier argument effects, nested member calls and arithmetic composition.
Each awaits a value that catch must observe after resolution, then invokes a
later observer. All SDK/API12 default/O0 commands and identities are pinned.
Source files are external oracles only and are never decompiler inputs.

Each configuration runs 21,600 differential cases over ten argument values,
ordinary/thenable resolution and rejection, 24 fault positions and six arbitrary
thrown values. Getters, coercion, receiver identity, nested/earlier argument order,
short-circuit effects and catch snapshots are observed. Eight syntax-valid
mutations verify that receiver loss, argument reordering, extra/early/repeated
getters, incorrect Boolean selection, wrong snapshots and omitted await fail.

Before the fix all four ABCs were refused. The pre-fusion inline forest omitted
certified callee and earlier-operand ownership; two snapshot groups then emitted
competing saves before a single call. Shared-stage ownership now includes those
typed consumer edges before resolving its forest. Snapshot equality, source
availability, dominance, handler, reaching-definition and execution-count checks
remain mandatory. A changed catch state cannot be merged merely because the
expressions compose. The historical minimal probe remains under
`selection_catch_snapshot/unresolved-call.js` with its original ABC unchanged.
