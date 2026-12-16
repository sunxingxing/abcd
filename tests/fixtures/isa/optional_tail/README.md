# Values after optional evaluation

These independent source/ABC pairs cover common assignments after optional
calls, zero arguments, constant results, enclosing optional guards, later
calls, and callbacks that change or observe local bindings. Compiler identity,
exact commands and input/output hashes are pinned. Sources are runtime oracles;
the decompiler receives only ABC.

The positive manifest includes O1 builds for the default API and API 12.
Each runs 1,680 scenarios with two mutations, comparing receiver identity,
getter/call counts, noncallables, throwing objects/undefined, argument callbacks,
post-completion captured reads and returned identities. Node comparison is not
Ark execution or application acceptance.

`control-boundaries.json` covers O0 and O1. The two nested O0 variants
require the original Reflect.apply to invoke a saved method with its receiver.
The test checks the approximation marker and compares both variants with the
same Node oracle. All other entries require complete recovery.
