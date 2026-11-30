# Qualified module capture initialization

A descriptive `module_prefix_initializations` entry is not a capture premise.
`ModuleCapturePrefix` qualifies it only for a same-file ordinary synchronous
record entry, under a contract excluding VM resource failures. Shared/TLA
contexts, V1 and sendable/concurrent entry kinds do not qualify.

The qualifier reuses the metadata local-slot resolver and checks every store
against its actual adjacent-name slot count. It resolves function targets in
the original caller pool and rejects sendable, concurrent, foreign-owner and
non-DEFINEFUNC creation paths. A prefix census separately rejects instructions
outside the allowed pure-copy/function-creation/lexical-store/module-store
window. The original allocation, matching cell store and single-block extent
are checked before a candidate is retained.

Pinned ModuleValueAccessor::StoreModuleValueInternal enters
SourceTextModule::StoreModuleValue directly. For a valid ordinary module slot,
this is internal array storage and possible allocation, not a user setter.
Shared-module non-shared exports can throw SyntaxError and are excluded here.
The ordinary record-entry restriction also avoids sendable-function module
resolution. Resource exclusion is required for allocation failure after a value
has been published. This is not a blanket permission to cross publications.

The owned proof is tied to immutable input identity/method and move-stable
instruction/cell arenas. Capture binding and its verifier receive the qualified
view; copied or different input arenas do not inherit it. Rebase still checks
the exact creation/allocation/store ordering and only discharges Language reads
under transitive Language-write validation. Defined-domain rules are unchanged. The normal qualifier alone does not
qualify phased captures; the separate phase implementation is described below. Parent and child source/capture checks remain mandatory.

Metadata resolution uses the existing indexed resolver. One instruction prefix
count and indexed store/block checks avoid per-cell instruction scans. Retained
proof storage, metadata scratch and work are bounded by the family budget.

Tests cover successful delayed capture, intervening user calls, V1, bad slots,
different input instances, work limits and three profiles. Independent module
execution verifies the eventual captured value and identity. Actual HotListItemView
now passes the former capture failure and reaches a separate FunctionAbiError
kLength at method 48015; neither that record nor stage one is complete.

## Phased module owners (2026-11-14)

`BuildPhasedModuleCaptures` now qualifies the actual `FilePhasedFunction` module
entry. It does not copy normal block intervals onto exception nodes. The original
`ExceptionLocals` allocation/initializing-Commit dominance facts and the complete
phase entry index are retained. A single multi-source reachability pass from all
local environment allocations identifies potential observations after storage can
exist, including loop returns and exceptional edges. Observations before allocation
cannot see these fresh cells. The initializer must dominate the whole remaining
observation frontier, checked by its minimum and maximum Euler entry numbers.

Ordinary module stores are qualified against actual metadata slots; ordinary
function allocation is qualified by the resolved target kind and record owner.
Local lexical stores use the original local-cell access index. Other effects,
possible exceptions and publication exits remain observations. Pure copies and
control branches require no opcode sequence, adjacency or single-block extent.
The existing VM-resource-failure exclusion is required for environment/function
allocation and module storage; shared/TLA/sendable/concurrent module contexts do
not gain this proof. The graph itself and its exception edges are never changed.

The private phase owner installs the qualified initialization vector before family
binding. `ExceptionScopeFacts` checks the exact cell, allocation, initializing store,
creation activation and transitive Language-write premise. Defined requirements
still refuse. Child reads, guards, writes and final source checks remain mandatory.

This is deliberately a whole-frontier analysis: an unrelated effect after any
local allocation can prevent a later cell from qualifying. More precise escape
analysis could admit it, but no current proof is silently weakened. Existing
normal-prefix shape restrictions are unchanged by this phase implementation.
## Empty module initialization state

The ordinary and phased readers need a creation snapshot only when an
incoming initialized module slot or a `ModuleStore` can contribute a fact.
The validated instruction visits already distinguish those stores. With an
empty entry and no stores, all creation queries yield the empty set on both
normal and exceptional exits. The readers omit the state solver and its
topology in that case. Creation identity, raw-load proof, and effect or
exception correspondence retain their existing checks. A nonempty entry or
a local store continues through the original all-path initialization solver.

Normal semantic validation reserves returned module and capture read ledgers
from its checked instruction and lexical binding censuses. Capacity scales
with possible observations. The transient language-input list is bounded by
the same censuses and the method length. Exact reads, encoded guards, and
reachability still determine each retained proof entry.
