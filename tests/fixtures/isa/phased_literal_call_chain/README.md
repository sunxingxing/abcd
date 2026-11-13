# Staged object argument inside a chained invocation

The independent oracle evaluates a member call with an object argument whose
second field is optional, then calls members on the result. Before the fix the
single call succeeded, but adding `.then(done)` left its original callee saved
and failed CallReference recovery. Default and O0 now must both emit complete
source and pass syntax and the independent runtime model.

The field forest keeps its consuming invocation as an order boundary even when
that invocation belongs to an outer expression. Verification rederives the
recorded allocation, callee, argument and full field order; the consuming call
need not itself be a top-level composition. This is an ownership projection,
not permission to move effects or skip exception-state checks.

The manifest pins compiler/source/ABC hashes and exact compiler commands. Source
is an evaluation oracle only, never an engine input. The 384 runtime cases
observe callee lookup before field evaluation, optional/falsy values, late
callee mutation, all getter/call faults, field ordering and each chained
receiver. Two negative models look up the callee late or change its receiver.
Node differential evidence is not Ark/device execution.
