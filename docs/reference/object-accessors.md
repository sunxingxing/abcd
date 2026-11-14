# Object accessor construction

Reference: the repository lock pins ets_runtime commit
`f04900cf951c66c2ea18b2bab5b591d5336c34b9`. The local checkout was a different
commit when inspected; the evidence below was read from the pinned Git objects
through the raw GitHub endpoint, not inferred from that checkout.

- [LiteralDataExtractor::ExtractObjectDatas](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/jspandafile/literal_data_extractor.cpp)
  allocates AccessorData for an ACCESSOR entry. The entry is not a JavaScript
  primitive and does not itself identify either function body. Its byte payload
  must not be treated as a source data-property value.
- [RuntimeStubs::RuntimeDefineGetterSetterByValue](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/stubs/runtime_stubs-inl.h)
  first converts the key with ToPropertyKey. The name flag controls function-name
  setting with the get/set prefix. The descriptor is configurable and enumerable
  for an ordinary object; class constructor/prototype receivers instead use a
  non-enumerable descriptor. A provided getter/setter has its runtime method kind
  updated before DefineOwnProperty. The instruction returns the object.

An undefined getter or setter does **not** call SetGetter or SetSetter on the
partial descriptor. Consequently a previously installed component survives an
update of only the other component. It is incorrect to replace the entire
accessor pair each time an instruction installs one component. First insertion
order and subsequent overwrites also need independent accounting.

## Empty accessor seed and closure write-domain census

The pinned [ObjectFactory::NewAccessorData and CloneObjectLiteral](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/object_factory.cpp)
initialize an accessor seed with undefined getter/setter slots; cloning recreates
that empty seed. It carries no hidden function or captured lexical environment.
FamilyWrites can therefore discharge this allocation's closure census under the
pinned semantic profile. It records descriptor_objects separately from primitive
objects. METHOD entries still require exact child capture edges, including in a
buffer that also contains accessor seeds; explicit installations retain their
separate function creations. Missing method edges still fail coverage.

This is only a transitive Language-write proof. It neither proves the actual
installations nor authorizes source publication, removes the allocation, or
changes its exception semantics. Native barrier tests isolate this distinction
with deliberately changed borrowed buffer evidence that is never printed; the
normal descriptor source route remains gated on installation correspondence.

## Recovery obligations and existing integration points

ReadObjectBuffer data/method modes refuse ACCESSOR. Object constants and DataProperty
cannot represent its descriptor state. Relaxing that read alone is unsafe:
primitive fallback output would change observable descriptors and invocation.

FindClassDefinitions already checks method identity, home-object input, arity,
undefined components and function uses, but admits only class owners. Its
non-enumerable class projection is not an object-literal projection.
CreationTreeContext::kMethodBody supports accumulator-home method analysis;
there is no need to invent an ordinary-function context for accessor bodies.
The family still must bind the actual object occurrence, captures and home
identity and prove that the function is consumed by the matching definition.

An object implementation must keep a typed descriptor state per canonical
object/key and process definitions in proven execution order. Preserve each
component's last definition, first property insertion, and any earlier
observable operations. Key conversion, name setting, escaping function values,
exception behavior and object observation cannot disappear behind final-value
selection. Only a proved private construction can move these installations into
native getter/setter syntax. Private corridor and source correspondence proofs
must cover the accessor installations and function creations together.

The default/O0 buffered_object_accessors fixtures now require complete source
and emitted-source runtime differential checks; prior refusals are historical.
Their independent model covers 80 cases, including replacement of a getter while
retaining an existing setter, and four semantic mutants. This is not a claim
that object accessor recovery is implemented or that the full big.abc passes.

## Shared occurrence discovery

FindMemberDefinitions now selects a typed class or fresh-object receiver domain.
The class wrapper continues to select only classes. Object candidates reuse the
same actual function/home/consumer checks and do not inherit the class instance
initializer home-use exception. The candidate result is deliberately not a
construction projection; observations and barriers may still exist around it.
ProjectClassDefinitions freshly discovers only class candidates, preventing an
object candidate from acquiring class descriptor semantics through this API.

The initial shared discovery retains existing limitations: constant string keys,
false name flag, direct/copy-root owners and getter/setter runtime lengths 0/1.
These are admission gaps, not JavaScript invariants: in particular a setter with
a defaulted parameter can have length zero. Full object recovery must connect
signature proof and general identity/key/name analysis before broadening those
cases. No production output acceptance is changed by discovery alone.

## Shared private installation corridor

ProjectObjectDefinitions rederives requested object sites and reuses the common
member effect/dominance corridor and observer census. Every claimed method and
installation must occur after its allocation and before its defining commit;
each ordered effect has a unique claimed predecessor, and all external object
uses must follow completion. Unproved uses of an installation result refuse.
This route does not accept class private stores, prototype-read exceptions or
instance-initializer home consumers. Class projection retains its prior route.

Native tests cover empty and buffered object allocations, transparent branches
and loops, split installations, and later observation. Conditional/repeated
installations, intervening effects, early escape and a still-used installation
result refuse. Exact/one-below budgets and 200/201/400/800 scaling are checked.
These are graph-level normal-flow tests, not emitted-source acceptance or a new
phased object acceptance claim.

The result only owns the installation corridor. It does not validate an object's
buffer descriptors or choose merged getter/setter values or property order.
Other late data definitions need composition with the ordinary literal proof;
they cannot be skipped to connect the accessor effect chain. Buffered accessor
parsing, descriptor state, prepared method families and source correspondence
remain required before this projection can participate in source publication.

## Typed buffer descriptor read

ObjectBufferMode replaces the former method-enabling boolean. Data and method
modes keep their existing contracts. The explicit descriptors mode additionally
retains ACCESSOR entries, with IsBufferAccessor distinguishing them from data and
method entries. The original literal tag and byte payload remain available;
pinned ExtractObjectDatas ignores that payload and allocates AccessorData, so no
payload value is treated as a function identity or used as an admission pattern.

WriteObjectBuffer refuses an accessor buffer before writing text, and object
constants still use method mode. Family preparation now retains descriptor-mode
buffers only with the matching object installation plan. Descriptor parsing therefore cannot silently
publish fabricated data properties or getter/setter bodies. It supplies the
validated keys and typed entries needed for the pending descriptor merge proof.

Native object_buffer_test covers 1/200/201/400/800 accessor properties, original
primitive buffers, nonzero ignored payload, strict-mode rejection, empty output
on rejection, and exact/one-below work and byte budgets. Duplicate-key and
non-string-key limitations of the existing buffer reader remain unchanged.

## Descriptor value reduction

FoldObjectDescriptors reduces a batch of typed buffer seeds and installation
updates. It compares decoded key spelling, groups by actual allocation, orders
updates by the supplied buffer ordinal/effect position, and retains each key's
first-definition position. A getter update preserves the existing setter and
vice versa. A data or ordinary-method definition replaces the accessor pair;
a subsequent accessor starts with the other component absent. Input enumeration
order and constant-string storage identity do not determine the result.

The reducer is not a proof object. Its caller must validate buffer identity,
actual property descriptors/attributes, complete installation events, execution
order and the private corridor before using the resulting values. Empty accessor
seeds retain an unresolved placeholder; no fake body is synthesized. An install
with both components absent is outside this reducer's update contract and
refuses (the existing member discovery also requires an actual component).
Such an instruction must not be casually interpreted as a no-op accessor update.

Duplicate definition positions on the same allocation refuse. The batch uses
bounded sorts/indexes rather than a per-property graph walk, with O(N log N)
comparisons plus key-comparison work and O(N + retained key bytes) storage.
Native tests cover duplicate positions, reversed input order, distinct storage
for equal keys, multiple allocations, data/method/accessor transitions, first
insertion order, 200/201/400/800 scaling and exact/one-below work/byte budgets.
The graph/file adapter is described below; source publication remains pending.

## File/value-graph adapter

ReadObjectDescriptors now batches discovered object member sites, freshly proves
their private installation corridor, resolves unique pool keys once, reads each
selected object's real buffer in descriptor mode, and folds the typed updates.
Equal decoded key spelling merges even across different pool indices. It keeps
the graph revision, original buffers, sites and projection for later method-family
preparation. A remaining empty accessor seed refuses; unsupported runtime profiles
also refuse. Objects without discovered member installations are outside this
plan and are not silently declared recovered.

The adapter is method-local. Its graph and MethodConstants must refer to the same
method; a family integration should retain one result per member, not rerun the
whole graph for each buffer. Prepared child identities, captures, descriptor
attributes and source correspondence remain publication obligations. Synthetic
unit method bodies exercise the adapter but do not claim child-method resolution.

Native tests cover buffer data-to-accessor conversion, alternating getter/setter
replacement, distinct pool indices sharing a spelling, wrong-key unresolved
placeholders, early escape, unsupported profile and exact/one-below budgets.
One isolated family-reader probe also exercised the actual compiled default/O0
fixture and big.abc ThemeManager. It only called this adapter for diagnostics;
it retained the normal buffer refusal and did not replace the production binary.
The ThemeManager method 4377434 yielded six sites, two objects and 69 properties.
After family integration, production export remains incomplete at the source
source-expression stage (ExpressionError::kUnsupportedOperation).

## Family preparation and capture correspondence

The family reader now creates one method-local descriptor plan on demand and
checks its graph revision on reuse. An accessor buffer must match a selected
allocation; a normal-flow accumulator-home method uses kMethodBody only when the
object projection owns its creation. The original occurrence and capture-cell
binding paths remain in place. Object-method super lookups retain the existing
unresolved-home refusal. This has not added source accessor publication.

BindCaptureEvaluation now confines itself to its stated lexical-cell mapping
contract after VerifyCaptureCells matches the real creation/home metadata.
DescribeEvaluation no longer gates this cell mapping. A native regression binds
a method's cells while proving that a forged home still fails and an escaping
method remains inadmissible as an ordinary evaluation expression. This does not
relax expression placement, callable-kind, body, or home-object source proofs.

Family write accounting explicitly refuses accessor buffers until a source and
barrier witness is available, rather than counting them as primitive objects.
Diagnostic family inspection reports their separate counts and descriptor-plan
size. Default/O0 fixtures verify complete family preparation for both functions;
their exported source remains refused at descriptor-backed source construction.
The current ThemeManager batch failure is ExpressionError::kUnsupportedOperation
at method 4377434. Connecting descriptor-backed source properties and
method expressions is the next required stage.

Object constants now carry a variant of TreeLiteral, BufferedMethodConstant and
BufferedAccessorConstant. Buffer-cache reuse contains no allocation-specific
method identity. The forest, operand verifier and staged-name checks reject
accessor markers where a primitive/data property is required; method markers
retain their existing verified-child path. Native accessor cases at 200/201/400/800
resolve typed constants but refuse source trees, with positive primitive/method
controls for staged names. This is representation support, not an accessor
publication proof.


## Native accessor syntax representation

ObjectPropertyKind distinguishes data, method, getter and setter entries. Each
accessor component owns a FunctionExpr occurrence; combining descriptor updates
into this ordered syntax remains an upstream proof obligation. The printer
requires a synchronous non-generator method, zero getter parameters, exactly one
non-rest setter parameter, and a creation-proven runtime name matching `get ` or
`set ` plus the key. Setter defaults are legal and preserve native length zero;
this does not remove the separate member-discovery admission gap.

Structure checks reject accessors on arrays, spreads, prototype setters or
computed-key/data-name-setting forms that this representation does not support.
These are explicit representation gaps, not restrictions of JavaScript.
Data-write operand correspondence requires kData, while existing buffer methods
require kMethod. Adding syntax does not grant accessor bytecode correspondence.
The static definition's own effect remains allocation/definition: defining a
getter does not execute its body, and the fresh object's inherited setters do
not run.

object_accessor_syntax_test constructs syntax-only families; it is not an ABC
or capture certificate. Its Node companion checks 20 emitted cases (ten keys,
ordinary/default setter), including names, arity, descriptor flags, fresh
function identities, nonconstructibility and `__proto__` prototype preservation.
Invalid names, arity, rest, async/generator and property forms refuse. Existing
object-method and fixed compiled-source regressions remain separate evidence.
The real default/O0 accessor fixtures now pass evaluation planning and refuse
at descriptor-backed source construction.


## Member evaluation scheduling

EvaluationKind::kMemberProjection replaces the class-specific name at the same
serialized ordinal. Class and object inventories remain separate. The builder
and independent verifier each rerun their respective proofs, merge disjoint
owner indexes and reject a collision even when it names the same owner. Empty
object inventories reuse the existing class index without a second allocation.
The common visible-use, literal, logical and scheduling passes consume this
combined index. Neither receiver domain inherits the other's private-cell or
prototype exceptions.

Object method FunctionBindings remain at their original creation IDs, including
captures and methods later overwritten by other definitions. They are counted
and checked even though their installation events use enclosing-member placement;
they are not admitted as ordinary function expressions. Original effect/scope
and exception corridor obligations remain in ProjectObjectDefinitions. Budgeted
merging is linear after the existing discovery/projection proofs, and retained
owner/site vector capacity is included in the evaluation plan's byte count.

Normal and phased family calls carry the actual per-method object sites. The
expression forest and operand correspondence explicitly refuse nonempty object
inventories until descriptor-backed syntax and event correspondence are connected.
This is a publication gap, not a claim that the projected events are ignorable.
Native tests check isolated and mixed class/object plans, missing bindings,
changed sites/owners/placements, domain collisions, exact/one-below verifier work,
200/201/400/800 scaling and the existing adverse effect/escape cases. Actual
compiled default/O0 captured accessors reach the explicit source-stage refusal.


## Descriptor update occurrences

ObjectDescriptorState now retains both final properties and ObjectDescriptorEvent
entries. Every input buffer/update has an event, sorted by allocation and typed
buffer/install position, including getter/setter methods replaced later. Strong
ObjectDescriptorId values index the insertion-ordered final property arena, so
keys are owned once rather than copied into each event. A pair installation
retains both actual method IDs in its AccessorDefinition. This is a descriptor
update trace, not a replacement for the graph's method-creation/effect history.

The reducer reuses its sort index, constructs a bounded property permutation,
remaps event IDs once and sorts events. Complexity remains O(U log U plus key
comparisons), with O(U + P + owned key bytes) peak storage; both old/new property
arenas and event/index capacities are admitted before allocation. Exact and
one-below resource/work tests cover the changed representation. Native cases
check explicit overwritten-method events, input permutations, key aliases,
multiple allocations, empty input and 200/201/400/800 growth.

The file adapter already owns the reduced state, so its actual family plans now
retain these events. Corrected default/O0 create/replace checks require seven events each, alongside
three child methods and their captures. The compiler removes the overwritten
first getter in replace; this fixture does not exercise a retained overwritten
creation. Earlier assertions were misplaced in another test and did not run. Their source remains
refused. Final descriptor equality alone cannot authorize dropping an overwritten
method, relocating a creation, replacing a seed with a primitive, or changing
its runtime name. Source property mapping must additionally account for every
original creation, capture and installation, including the accessor kind/name
established by installation rather than creation metadata alone.

## Installed member contexts

CreationTreeContext::ResolveObjectMembers rederives the shared object projection
once, resolves unique pool keys once, then checks every actual method occurrence
against its original instruction and metadata/frame context. It retains a typed
ObjectDefinedMember (revision, allocation, creation, definition, key, kind).
Family preparation consumes each context once by creation ID; captures and super
home requirements still use their original proofs. The batch includes temporary
and retained capacities and work, with sorted indexes rather than per-child graph
walks. It does not authorize source relocation or descriptor publication.

For the currently supported false name-setting flag, the pinned runtime changes
GETTER/SETTER kind at installation. JSFunction::NameGetter returns an empty parsed
metadata name immediately; otherwise it prepends `get ` or `set `. See
[js_function.cpp at the pinned runtime revision](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/js_function.cpp#L361).
The context verifies the parsed base name against the resolved key and getter
zero/setter one frame parameter, and records the resulting runtime name. It does
not inherit class-only key restrictions or require setter length beyond existing
candidate discovery. Empty-name native source equivalence remains a gap: native
JavaScript syntax would produce a prefixed name, so no output is authorized by
this context alone. Non-ASCII metadata parsing and true name-setting flags remain
existing representation gaps.

## Source property event order

ObjectPropertyOrder is a descriptor-level candidate consumed by the actual file
adapter. It references original event IDs, without cloning method identities or
turning an empty accessor into a primitive. A linear first-concrete-event index
lets an empty seed retain its first-key position by using that key's first real
definition there; the original occurrence is then consumed once. All remaining
concrete events, including overwritten getter/setter definitions, are retained.

VerifyObjectPropertyOrder independently replays original and proposed streams.
It checks canonical original event/first-key order, every concrete event exactly
once, unchanged per-key event order, allocation grouping, first-key order and
final descriptors. An empty seed after data can reset the descriptor; deleting
that reset is refused if replay differs. Different valid inter-key orders are
accepted, rather than requiring the builder's precise permutation. Complexity
is O(E + P) time/storage after the existing descriptor reducer; scratch and result
capacities are admitted, and the builder includes verifier scratch in its budget.

This is not yet native syntax or execution correspondence. Getter/setter pairs
still need separate native property nodes; buffered prefix mapping, method
creation/capture scopes, original/recovered effects, exception order, names and
FamilyWrites must consume and independently check the event mapping. In
particular descriptor equality plus occurrence conservation does not alone
prove moving a function allocation across another operation is safe. Existing
forest/operand publication refusals remain until those obligations are closed.

## Expression forest nodes

ResolvedSyntax owns name IDs for descriptor keys and borrows the same-revision
ObjectDescriptorPlan only through synchronous construction/verification. The
forest rechecks the event order and actual key spellings, matches installation
positions to the evaluation inventory, and lowers each concrete method creation
through the existing FunctionBinding/capture path. Native getter/setter nodes
reference those original child identities; a paired installation produces two
property nodes, and the installation's initializer anchor names the first.
Buffered values and buffered methods retain their existing constant/binding
lowering. Empty accessor seeds never become literal values.

Object allocation nodes consume the verified descriptor event permutation;
method operation mappings retain their actual FunctionExpr IDs even when that
method is overwritten later. Names are resolved in a batch, and site lookup uses
one sorted index, with no per-member scan of the graph. Additional property/node
storage and name capacities are admitted before construction.

These are mutable draft nodes. The former forest-level blanket refusal is
replaced by descriptor-backed construction, while operand correspondence still
explicitly refuses object installations. The draft's buffered prefix is zero:
all proposed property actions are explicit and the old primitive-prefix proof
cannot certify them. Independent TreeFlow/original operand/barrier mapping must
prove native home, capture/scope placement, installation actions and execution
order before any source is published. Producing these nodes is not a complete
function or record recovery result.

## Native member placement correspondence

TreeFlow now reconstructs object member placements from actual FunctionExpr
child identities, original creation origins and installation-property origins.
A sorted child-binding index and a method-to-installation index avoid repeated
graph scans and do not assume unique installation origins. Every installed
getter/setter/method must occur once with the expected kind, allocation owner,
child binding and lexical-cell symbols. Missing/duplicate methods, wrong kind,
wrong origins or captures are rejected. A paired installation may have separate,
nonadjacent properties; its first property is only a representative anchor.

Original projected PC anchors remain checked at their control boundaries.
TreeFlow additionally records each native method expression and installation
property, and counts the explicit descriptor object properties separately from
the old primitive-buffer prefix. It does not trust the forest's initializer map
or descriptor permutation. Buffer-owned properties remain subject to subsequent
constant/ordinal checks. The operand publication gate remains: these placement
facts alone do not prove descriptor key/value correspondence, scope relocation,
exception timing, or equivalence of reordered allocation/installation effects.

## Installation completion correspondence

Operand verification retains every source property for each freshly rederived
private original installation. RecoveryFlow projects its Before to the first
property action and its normal Commit to the last property's normal completion,
not to the getter's completion for a paired getter/setter. All component actions
must belong to the same original allocation and native exception context.
These are candidate ports until the common effect/exception refinement finishes:
VerifyObjectInstallationActions then requires the freshly computed inevitable
property order and exact retained endpoints/context. A missing member, changed
context, observable intermediate action or stale completion rejects the proposal.
The pre-refinement conservative throw edges cannot prove completion.

The original projection separately proves private object/function identity,
non-observation and effect order; constants and descriptor-event replay prove
key content, property order and overwrites. Existing phased discovery still
requires caller/forwarded exception exits for projected creations/installations.
This integration does not broaden that admission domain or infer arbitrary key
conversion/name-setting safety. Publication no longer has the blanket operand
refusal: it must pass these combined fresh proofs.

Default/O0 each pass 80 independent source differential cases and four mutants;
ThemeManager (record 4375799) now emits complete source in the targeted big.abc
batch. That record's Ark/device behavior is not independently executed here.
