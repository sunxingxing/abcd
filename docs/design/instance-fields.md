# Instance Field Recovery Gate

Finish instance fields, globals, source signatures and function-body integration
before returning to broader corpus completion. This gate is not satisfied by
more metadata alone.

Start with precise property-write semantics. STOWNBYNAME has a UseOwn fast path
and StOwnByName fallback; DEFINEFIELDBYNAME calls DefineField. Keep these distinct
from STOBJBYNAME/STTHISBYNAME assignments, which can call inherited setters.
Own writes preserve accumulator and explicit receiver on normal completion,
but may throw and are not pure operations. Strings require regional resolution.

First add a reviewed typed lift for own stores/field definitions and expose its
sites alongside class creation evidence using the existing one-method decode.
Then prove receiver identity against constructor this, including copies, joins,
super initialization and exceptional paths. Only proven instance definitions
may populate class fields. Conditional writes retain guards/order; getter/setter
assignments are not declaration evidence. No source field initializer may move
across super calls or observable operations.

Tests first for supported encodings, operand roles/widths/frame bounds and
ordinary assignment exclusion. Record output keeps receiver and write-kind
evidence explicit. This first primitive does not complete field recovery.

Entry-receiver proof uses copy propagation over the normal-entry straight-line
prefix, stopping before the earliest incoming branch/handler target and at any
non-fallthrough or unsupported operation. Scalar slot copies preserve identity;
reviewed register definitions kill it. Own writes preserve receiver and acc.
No shared register-effect coverage is widened, so heap-escape analyses retain
their previous rejection boundaries. Time is O(instructions + registers), space
O(registers + own-write sites), capped by a byte budget. This is a prerequisite,
not a replacement for CFG/SSA joins, derived-this initialization or class-owner
proof. `entry_this` does not imply a non-Hole instance or a field declaration.

The optional ABI this register and the frame's thisObj are distinct storage.
Pinned EcmaInterpreter and InterpreterAssembly GetThis both read thisObj.
LDTHIS therefore recovers entry-frame identity even without an ABI this slot,
or after that register copy is overwritten. Unknown super/resume effects still
stop propagation; no post-super identity is inferred from this rule.

Actual paired constructors use STOBJBYNAME assignments, not the own-store and
define-field subset: all 101 class-site constructor targets have zero own-write
sites. BreakpointType (Immersive entity 7586) has four STOBJBYNAME writes, while
WindowInfo (8371) has eight, including module-derived values. The unified
PropertyWrite entry now includes ordinary assignments and retains setter-capable
semantics. Constructor ownership is correlated during paired validation;
source integration still needs the corresponding typed class-instance proof.
These assignments must remain in constructor bodies; they cannot be rewritten
as field declarations/initializers merely because their receiver is this.

Fixed receiver calls reuse LiftReceiverCall and preserve private caller register
identity while killing accumulator identity on normal return. No heap property
fact survives by implication, and this does not authorize source .call rewriting.

Local/external module loads now carry typed ModuleSpace and ModuleSlot. These
are module value slots, not string pool entries or module request IDs. Their
normal-completion register effect replaces acc but preserves caller registers
and frame.thisObj, allowing receiver aliases to survive. Loaded values remain
unknown and may be Hole; initialization guards are not removed. Modern narrow
and wide encodings are lifted separately from deprecated name-based accesses.

## Base Constructor Source

WriteBaseConstructor emits a native constructor method with simple parameters,
canonical ABI register initialization and the existing local lexical body
writer. It shares the ordinary function writer's bounded two-pass preflight;
semantic and budget rejection publish no bytes. Assignment statements stay in
execution order, preserving inherited setters and abrupt completion instead of
being hoisted into field initializers.

This is a source component, not a class/record exporter. The caller must prove
the ordinary creation site, matching target/ABI, actual no-extends runtime
heritage, and a stable private enclosing class name. An initial method-kind
attribute does not establish runtime heritage. Derived constructors, unresolved
outer captures, non-simple signatures and unsupported bodies remain rejected
or outside the contract. Record integration must establish these prerequisites
before invoking the writer; metadata-only receiver evidence is insufficient.

Native syntax supplies new-only calls, constructor return substitution,
new.target and prototype descriptor behavior. Tests execute generated methods
in Node, including alternate new.target and inherited setter/throw cases.
Constructor and ordinary-function emission share register/name allocation and
body budgets; no additional whole-output buffer or unbounded cache is added.

## Class Heritage Proof

ProveClassHeritage tracks only Hole (absent parent), null and unknown across
scalar copies inside straight-line regions. The pinned runtime's
RuntimeSetClassInheritanceRelationship in ecmascript/stubs/runtime_stubs-inl.h
sets CLASS_CONSTRUCTOR for Hole, DERIVED_CONSTRUCTOR for null, and validates
other values as constructors. No-extends is therefore not an inference from
the target's initial method kind, and not the enum BASE_CONSTRUCTOR.

All branch and exception-handler entries discard incoming facts. Unknown
instructions and non-fallthrough transfers also discard them; later explicit
definitions may establish fresh facts. Known register effects kill their
destination, while ordinary class creation reads its parent then kills acc.
Private caller-register values survive class creation even when runtime code
executes getters. This does not preserve heap facts or prove class identity.

Sorted incoming targets cost O(E log E); scanning and epoch-tagged registers
cost O(N + R). Resetting an epoch is constant time, avoiding O(N R) clearing.
Register cells, edge targets and output sites share an explicit byte budget.
Class-site serialization matches evidence by PC, including around failed,
deprecated and sendable sites. Failure leaves heritage unknown and reports a
typed scan error at the serialization boundary.

This proof discharges only the inheritance premise of constructor source
integration. Binding identity, member descriptors, constructor target/ABI,
captures, full signature shape and body admission remain separate obligations.


## Current independent initialization acceptance

At rules 131, the HomeModel record test exports ABC-only with `--value-source`,
requires complete value-tree coverage and no legacy writer, then reads its paired
TS. It executes the actual record, constructor, methods, closure and imported
constants in isolated Node module contexts. The 138 paired cases cover retained
callee/receiver identity across list replacement, live imports, original abrupt
completion, repeated initialization, fresh arrays and own property descriptors.
Native constructor/map/push representation is checked separately from behavior.

Node's TS stripper retains native field declarations. Those declarations bypass
inherited setters, unlike the pinned STOBJBYNAME assignment. Therefore paired
checks alone do not certify that instruction's field rules. Four additional
cases assert explicit assignment behavior: inherited setter invocation before
initializer calls, throwing setters preventing calls, alternate new.target
receiver/prototype, and fresh initializer values. A mutation to own-definition
syntax must fail these expectations; deletion of initialization and an altered
object property must fail independent behavior checks. Mutations parse as valid
JS before testing, so syntax rejection cannot count as detection.

This is evidence for the tested complete record and the assignment obligation,
not acceptance of every class, metadata field, platform host or phase-one input.
The production recovery model and instruction distinctions remain unchanged.

At rules 144, complete Immersive Index (record 9572) executes with its actual
generated ROUTES dependency after both ABC-only exports finish. Its independent
reference has two uninitialized private typed declarations. Node's type stripper
would materialize empty JS fields for these declarations; the pinned producer
erases them. Reference preparation marks only these type-only declarations as
`declare` before stripping. Every initializer, constructor assignment and method
body stays intact. This test-only preparation is never an engine input.

The complete module verifies native constructor/defaults, all methods/accessors,
member order/descriptors and actual render/navigation closures. Thirty-six
additional assignment cases cover the three constructor properties, inherited
setters, alternate new.target, arbitrary original throws, receiver identity and
partial write order. A valid-JS mutation replacing the observed-cell assignment
with Object.defineProperty must fail this independent contract. This accepts the
tested record's constructor/body integration, without turning its setter-capable
assignments into declarations or closing every class's structural gate.

## Stored instance initializers → native fields (2026-10-24)

es2panda compiles instance fields into a zero-length `instance_initializer`
method: the creator DEFINEMETHODs it with the class prototype (or, after
member installation, another member function left in acc) as home object and
STLEXVARs it into a private slot of the class-creation environment; the base
constructor loads that slot at entry and runs `callruntime.callinit` on its
instance (es2panda `function.cpp:219-233`; v7 `interpreter-inl.cpp:1499`,
CALLTHIS0 semantics). The initializer body DEFINEs each field on `this`.

- `FindClassInitializerCalls` also records `ClassInstanceInitializer`
  (creation, prototype read, method, single lexical store, slot). The home is
  traced through accessor definitions (v7 `RuntimeDefineGetterSetterByValue`
  returns its object) and member method creations; a non-prototype home is
  admitted only for an initializer body without super lookups.
- `ProjectClassMembers` projects the method, store and an otherwise unused
  prototype read into the class's private effect corridor (no observable
  effect between creation and the store, so no construction can precede it).
  Member definitions accept exactly that extra home use of an accessor
  result or member function.
- `ResolveConstructor` certifies the slot when the store's environment is the
  one before class creation; `ProjectInstanceInitialization` then requires the
  base constructor's entry prefix to be register moves (and rest-parameter
  copies, which allocate from the frame's own arguments without user code;
  default-parameter expressions are refused because native [[Construct]]
  runs fields before them), `LDLEXVAR 0, slot;
  CALLINIT imm, vThis`, an accumulator-free successor, no branch/handler at or
  before the call and no other load of the slot, and replaces both by NOPs:
  native field initialization occurs at exactly this point of [[Construct]].
- Capture binding refuses any class member capturing the private slot.
- The class tree reads the body (Closed captures) like a static initializer
  and prints it as native fields; a class whose creation owns an initializer
  is refused rather than printed without it.

- Derived constructors: es2panda emits CALLINIT right after every direct
  super call. `ProjectDerivedInstanceInitialization` requires each
  SUPERCALLTHISRANGE/wide/SUPERCALLSPREAD/SUPERCALLFORWARDALLARGS to be
  followed only by register moves of its result, at most one
  `THROW.IFSUPERNOTCORRECTCALL 1`, then `LDLEXVAR 0, slot; CALLINIT imm, vR`
  on that result; no branch target, try boundary or handler inside the
  window; and no other load of the slot. Native `super()` binds this and
  then initializes fields (ECMA-262 SuperCall steps 9-10), so each pair
  becomes NOPs. Super calls inside arrows (CALLINIT in another method) and
  windows split by try regions stay refused.
- Family write coverage: the instance initializer's DEFINEMETHOD is owned by
  its class creation, like the static initializer. Its environment store is
  consumed by the native field syntax, not printed. `VerifyLexicalStores`
  takes these consumed stores as a sorted input and checks each one by
  binary search. Before this, any record whose family had a second member
  (for example, an exported function next to a class with fields) was
  refused.

Capturing initializers and private names remain refused. Evidence: fixture
`instance_fields` (Node 8; a dropped-field mutant fails), o32 ArgumentMatchers
complete; `derived_fields` (arguments, spread, implicit constructor, super in
both branches; default and O0) and `api12_forms` through
`isa_compiled_sources_test`; `class_initializer_composition` now publishes
`instance_derived` through its eight scenarios.
