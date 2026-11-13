# Overwritten class prototype definitions

The pinned TypeScript compiler emits own data-property writes for method overload
signatures before installing the real method. This fixture includes ordinary and
try/catch-contained classes. Default and O0 must both decompile completely.
The compiler input is source.ts; the Node oracle strips TypeScript-only syntax
with Node's stripTypeScriptTypes and compares the runtime class with an independent
model. No source or stripped text is passed to the decompiler.

The oracle checks 76 cases across the two classes: prototype key order, method
and accessor descriptors, function names/length, receiver and argument identity,
negative zero/NaN, shared method identity, nonconstructability and absence of
instance fields. Three mutants change key order, enumerability or method values.

Production recovery does not recognize overload spellings or instruction shapes.
ProjectClassDefinitions proves an earlier own data definition on the same fresh
prototype is overwritten by a later real method before observation. It compares
complete first-definition key order before and after removal, joining different
prototype reads by the actual class owner. Common effect/catch/escape obligations
remain required. Constructor objects with nonconfigurable builtins are excluded;
this is a scope limitation of the current prototype descriptor proof.

Native class_overwrite_test covers copies, register changes, split blocks,
1/200/201/400/800 properties, exact and one-below budgets, existing-key
interleaving and different reads of the same prototype. Premature reads/escape,
wrong keys, changed insertion order and unsupported constructor writes refuse.
The key-order proof conservatively preserves pool-key first-definition order;
it does not exploit numeric-key enumeration or distinct pool entries containing
the same spelling to admit additional reorderings.

big.abc record 4375799 (ThemeManager) advances beyond ClassInitializerError::kFlow.
It remains incomplete at method 4377434 pc 9, BodyEmitError / ObjectBufferError.
