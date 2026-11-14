# Overwritten class own definitions

The pinned TypeScript compiler emits own data-property writes for method overload
signatures before installing the real method. This fixture includes ordinary and
try/catch-contained classes. Default and O0 must both decompile completely.
The compiler input is source.ts; the Node oracle strips TypeScript-only syntax
with Node's stripTypeScriptTypes and compares the runtime class with an independent
model. No source or stripped text is passed to the decompiler.

The oracle checks 152 cases across the two classes: separate static/prototype key order, method
and accessor descriptors, function names/length, receiver and argument identity,
negative zero/NaN, shared method identity, nonconstructability and absence of
instance fields. Four source mutants change key order, prototype/static enumerability or method values.

Production recovery does not recognize overload spellings or instruction shapes.
ProjectClassDefinitions proves an earlier own data definition on the same fresh
constructor or prototype is overwritten by a later real method before observation. It compares
complete first-definition key order before and after removal, joining different
prototype reads by the actual class owner. Common effect/catch/escape obligations
remain required. The movement proof is conditional: DefinedMemberContext independently rejects
static prototype/name/length and constructor keys before source publication.
Class-accessor context tests cover each forbidden key and a valid renamed control.
Static and prototype key streams are indexed separately even with identical keys.

Native class_overwrite_test covers copies, register changes, split blocks,
1/200/201/400/800 properties, exact and one-below budgets, existing-key
interleaving and different reads of the same prototype. Premature reads/escape,
wrong keys and changed insertion order refuse on both homes.
The key-order proof conservatively preserves pool-key first-definition order;
it does not exploit numeric-key enumeration or distinct pool entries containing
the same spelling to admit additional reorderings.

The bounded real-bytecode regression requires WindowManager (4387579) to emit
complete source. Its ArkTS output is not counted as Node syntax validation.
