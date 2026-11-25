# Strict super stores (2026-10-22)

The four STSUPERBYNAME/STSUPERBYVALUE variants now retain
`PropertyLookup::kSuper` in the existing named/computed write IR. Receiver,
key, stored value, strict Set effects, normal completion and exception exits
remain original occurrences. Neither an own definition nor a normal object
assignment is substituted. The source AssignmentExpr carries the lookup mode;
MemberMutationExpr remains within its previous arena width.

Pinned evidence, relative to `references/openharmony/arkcompiler/ets_runtime/ecmascript`:

- interpreter/interpreter-inl.cpp:2773–2790 and 6763–6780 load the receiver/key
  registers and accumulator value and invoke StSuperByValue with GetFunction(sp).
- The named variants at 3183–3207 and 6835–6858 resolve the string-pool key and
  invoke the same runtime with the explicit receiver and current function.
- stubs/runtime_stubs-inl.h:725–743 gets the current function's HomeObject,
  resolves GetSuperBase, requires coercibility, applies ToPropertyKey, and calls
  SetProperty(superBase,key,value,receiver,true). The final true is strict
  failure behavior. Interpreter SAVE_ACC/RESTORE_ACC preserves the original
  value; only successful source assignment produces its value.

## Reference and order obligations

The existing class home-object certificate and receiver SSA correspondence are
rechecked in TreeFlow. The target prints `super.name`/`super[key]`, never
`this.name` or a dynamic prototype property. Class structure independently
requires a method/constructor owner and strict context. RecoveryFlow carries
the super lookup through its receiver/key/access phases on every projection.

Ark resolves the super base during the store, after RHS evaluation. Native
source acquires the base before evaluating the RHS. `super.x = mutateHomePrototype()`
can therefore observe different prototypes. ECMAScript 2025 converts an unresolved
computed key during PutValue. See [SuperProperty evaluation](https://tc39.es/ecma262/2025/multipage/ecmascript-language-expressions.html#sec-super-keyword-runtime-semantics-evaluation)
and [PutValue](https://tc39.es/ecma262/2025/multipage/ecmascript-data-types-and-values.html#sec-putvalue).

Named and computed super stores use the same materialized RHS placement. A
prepaid linear syntax check rules out an intrinsically effectful RHS. The actual
read still needs the shared source initialization proof. Source flow places
super base lookup before the RHS and key conversion at PutValue. This exposes
the ordering boundary to ordinary snapshot motion, including speculative binding
moves. The committed projection must prove that the effective RHS is inert,
using the same initialization and effects facts as other binding reads.

The immutable graph's lookup, receiver, key and stored value are matched
independently. The separate primitive-key-domain, home-object, receiver and
exception proofs remain required. Node and Ark VM checks include a right-hand
call that changes the super base, failure before the setter and propagation of
a setter exception with its original receiver.

Object-literal methods remain a typed home-object/creation-context refusal;
the current class home-object proof is not extended by assuming object identity.
