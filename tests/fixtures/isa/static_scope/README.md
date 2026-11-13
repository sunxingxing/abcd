# Static initialization scope

Independent source oracles cover shared locals, loops, nested shadowing and
`this` receivers between native static fields. The manifest pins the compiler,
commands and input/output hashes for default, O0, API12 and API12/O0 profiles.
The engine receives only ABC; source is used by the runtime comparison.

Each of the 16 positive ABCs runs 432 scenarios and two mutation checks. The
oracle compares effects, thrown objects/undefined, field descriptors, inherited
setters, shared value identity and Set contents. These are Node comparisons,
not Ark execution or application acceptance.

`scope-boundaries.json` separately pins four compilations of `cross.js`: a
private value is consumed by a native field initializer. The test accepts an
explicit refusal with no published source, or a successful result that passes
syntax and all 14 runtime cases. It does not freeze the current representation
gap as a required failure.
