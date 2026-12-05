# Private declarations before native rest

The native-rest proof's former whole-prefix effect check rejected MockKit
(o32/53454) `findProperties` m54264: PC0 creates a lexical environment, PC14
creates helper m54291 `getProperty`, PC23 stores that helper in the fresh local
cell, and PC25 executes COPYRESTARGS(1). The metadata's length is 1; the failure
was `RestOwnershipError::kOrder`, collapsed to `SyntaxResolutionError::kParameters`.

The old pure-transport proof remains the first path. Only when it fails the
order condition does the new proof classify private declaration events. It
borrows the input owner's verified `ValueEnvironments`. An admitted lexical
access must resolve to an allocation in this prefix and read or store a Language
value. The source keeps the order of both loads and stores. An earlier read of
the raw rest scalar's cell blocks the separate overwrite proof. The phased
route can also cross a proved lexical read and its uncaught TDZ check as
described below. A strict frame can also admit evaluation that has no access
to its new rest array or synthetic parameter storage. Unproved guards and
frame-observing evaluation fail the prefix proof. The closed reverse CFG cut
rules out outgoing side
paths before rest, including early return or escape. The proof also checks
repeated allocation, physical writes to the argument window and all uses of
the original scalar entry.

The pinned allocation semantics are:

- [interpreter DEFINEFUNC](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp#L5080)
  calls [SlowRuntimeStub::DefineFunc](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/slow_runtime_stub.cpp#L951),
  then [RuntimeDefinefunc](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/stubs/runtime_stubs-inl.h#L2485):
  immutable pool lookup, function allocation, module/environment/home-object
  attachment and length initialization. It never invokes the function body or
  performs a source property lookup. Actual target kind and captures still
  require the existing file/family proofs. Method definitions with an acc home
  object are not declaration instantiation.
- NEWLEXENV has the existing typed resource-exhaustion cause and successful
  environment transition. It installs private Hole-filled storage, not a
  language value. Rest syntax remains subject to the existing resource-failure
  exclusion, so only allocation/resource timing is crossed.
- [COPYRESTARGS](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp#L6039)
  reads the actual invocation window. Its original index, scalar entries,
  physical writes, one-allocation-per-invocation and fresh-array identity are
  not inferred from declaration layout.

`RestDeclarationEvent` records the environment, function and cell access
roles. `VerifyRestOwnership` re-derives membership, storage, effects, frame and
argument uses from the immutable graph/body/environment owner and compares
those events with separately charged comparison work. Syntax resolution calls
it before marking the rest parameter. Residual operations and capture targets
retain their original order; the ordinary tree/ABI/recovery checks remain
mandatory. `SyntaxRestFailure` retains the real lower cause and available PC.
No async normalization/prelude admission changed.

Indexes and event buffers are admitted before allocation. Traversals are
linear, with bounded uint32 ancestry resolution per lexical store; original
SSA def-use transport is visited once. No per-helper whole-CFG walk or
fixed-length/opcode-adjacency template is used. Unit tests exercise copy/register
and block-split variants, early invocation/escape/read/return, physical window
mutation, forged event role/coverage, wrong depth, and exact planner/verifier
byte/work boundaries at 200/201/400/800.

## Evidence and remaining boundaries

The positive real es2abc fixture exports private helpers, helpers capturing an
ordinary parameter, and a recursive helper. Engine-output Node checks compare
48 ordinary-call scenarios, `.length === 1`, missing versus explicit undefined,
fresh arrays, per-call isolation and getter/exception traces. Recompiling all
three emitted functions preserves COPYRESTARGS index 1 and two formal slots.
Compiler identity/options/hashes and the exact export-alias adaptation are
recorded with `tests/integration/fixtures/rest_declarations`.

The exact requested captured-rest example is a separate negative fixture. Its
prefix stores the physical last-argument scalar in a captured cell, then later
replaces it with the array. Existing `kArgumentUse` remains: proving that first
cell value dead is not a consequence of private declaration instantiation.
This fixture is not claimed as a successful engine-source differential.

MockKit's rest refusal is gone. Under --language-source the next published leaf
is `FamilyEnclosureError::kStructure` with no published method/PC; a read-only
scratch probe locates `TreeStructureError::kBinding` in m53795 (`f`), family
member 1. Under previous flags the next leaf is
`ArrayInitializationError::kContract` in m54291 (`getProperty`), with no PC.
Neither downstream obligation is changed in this slice.

The existing `for_in_evaluation_cli_test` now asserts MockKit's exact next
leaf per contract (array contract in the helper versus enclosure structure),
rather than the old syntax/rest-order refusal. Both paths still require
manifest/`abc_semantic --record-source` equality; no source or status assertion
was relaxed.

## Guarded lexical defaults before rest

The phased file input already proves a raw lexical load and named TDZ guard
with `ProveGuardedReads`. The proof covers their shared value, effect order,
guard success dominance over later observations, and actual exception
dispatch. Syntax resolution and ABI verification borrow that certificate with
the graph and CFG revisions checked. Rest ownership admits both events only
inside the reverse prefix cut and with the guard failure escaping the current
method. A synchronous caller sees the original throw, and the async route
keeps the original rejection. The actual default body and native binding
still pass the existing capture, parameter, exception and tree verifiers.

The array reads the original invocation window once. Neither the raw read nor
the uncaught guard can access the array, run application code, or reach a
handler that observes the private parameter cells. Guard failure can therefore
cross the same allocation-only timing boundary as the existing rest proof,
with resource failure subject to the existing policy. The requirement for
an unobserved scalar overwrite remains. Sorting the guarded prefix events
takes `O(G log G)` comparisons for `G` events and uses the existing rest
certificate arena. The rest check does not rebuild the guarded-read solve,
dominators or CFG to verify the pair.

`rest_guarded_prefix_test` checks an uncaught guard with and without register
copies and a block split, an actual user handler, and a stale proof revision.
`captured_defaults_with_rest_source_test` covers sync and async closures, a
module-level captured binding, caller-visible throw versus rejection, explicit
argument bypass and promise scheduling. Phased non-lexical guards and user
handlers before rest remain outside the guarded-read rule.

## Frame isolation during callbacks before rest

Calling a getter or another function during a default can change heap state
and throw. The generated body keeps that evaluation at its original position.
Only the creation of the fresh rest array moves to parameter binding. This
commutes with the callback when the array and the staged parameter cells are
inaccessible to it, and the source and VM rest operations copy the same raw
invocation slots. Even an object shared with the getter retains its identity
in the copied argument list. Pinned `RuntimeCopyRestArgs` builds a fresh array
using `CreateArrayFromList` and writes the elements from the argument window.
It has no property access or species lookup.

The existing prefix census checks the strict callable premise and the
absence of local function creation before rest. The accepted evaluation
effects are heap, global and allocation effects that can call user code.
Frame access, suspension and debugger effects need their existing independent
proofs. Stores still target only the newly allocated private cells. Raw
reads of enclosing lexical slots keep the binding proof and require a Language
value. Family and call verification still check binding identity and
indirect invocation. No admitted operation passes a current frame handle to
the callback. Source and ABI checks retain the original argument-window,
scalar-overwrite, and exception obligations. The existing rest resource
failure policy covers the change in allocation timing.

The absence of an early closure is conservative while this proof lacks an
early publication analysis. A callback receiving a closure that reads the
later rest parameter can observe TDZ before allocation. O0/O2 fixtures for
that case still fail. Narrowing the closure restriction requires either a
proof that the callback cannot reach the closure or a native initializer
projection that preserves TDZ. Strictness is also required for callback
isolation, and the unit test rejects a physical rest-argument write even
with the strict premise.

No graph or solve is added for callback isolation. The ownership verifier
reuses its existing prefix census and event storage. The scalar-overwrite
proof borrows the syntax or ABI owner's same-revision cell plan when
available. Its direct callers retain the existing fallback when they have
no plan.
