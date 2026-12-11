# NEWOBJRANGE source recovery

Reference: pinned `OpenHarmony-v7.0-Release` ISA `newobjrange` and
`wide.newobjrange` entries and `interpreter-inl.cpp` handlers. All three
encodings carry a contiguous register window whose first entry is the
constructor. The encoded count includes that entry. The handler passes the
same constructor as `newTarget`, forwards the remaining entries in order,
and writes the accumulator only on normal completion. A zero count would
underflow the handler's count-minus-one path and is refused.

`LiftConstructorCall` validates opcode-specific widths, operand types,
the nonempty window and frame bounds. The narrow inline-cache slot is retained
as format evidence, never emitted. The register-effect pass records one compact
range read and an accumulator write; normal-return SSA marks the result as a
language object. Source output uses `new (ctor)(arg0, ...)`, preserving
constructor and argument snapshots without mutable helpers, spread iteration
or an invented receiver. The writer's two-pass output budget still applies.

Tests cover decoded narrow and wide forms, malformed operands, zero and
crossing ranges, 200/201/257/400-register windows, SSA and accumulator flow,
preflight/output, a Node Proxy construct-trap oracle (arguments, newTarget,
throwing and nonconstructible targets), and actual Immersive record export.
The latter now admits `HomeViewModel` and `RecommendViewModel`; it is not proof
that all Immersive records or historical runtime profiles are sourceable.
The dynamic 12.0.2 record writer also admits the validated decoded forms; the
paired MultiCommunity `Logger` record uses the narrow form for its
default-export instance.
Dynamic 12.0.2 and 12.0.6 function bodies also use the same validated
`NEWOBJRANGE` lowering. The paired MultiCommunity `CardArray` record now
emits its captured arrow and nested `new CardItem(item, index)` call.
