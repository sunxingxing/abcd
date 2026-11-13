# Values after optional evaluation

These independent source/ABC pairs cover common assignments after optional
calls, zero arguments, constant results, enclosing optional guards, later
calls, and callbacks that change or observe local bindings. Compiler identity,
exact commands and input/output hashes are pinned. Sources are runtime oracles;
the decompiler receives only ABC.

The positive manifest has 24 ABCs. Eight optimized/default-profile cases failed
before this change; 16 already passed and protect independent compositions.
Each runs 1,680 scenarios with two mutations, comparing receiver identity,
getter/call counts, noncallables, throwing objects/undefined, argument callbacks,
post-completion captured reads and returned identities. Node comparison is not
Ark execution or application acceptance.

Eight O0 variants in `control-boundaries.json` fail with the same upstream
ControlOwnershipError in the accepted baseline and this candidate. Their test
accepts only that explicit refusal without source, or future complete output
passing syntax and the same runtime oracle. They remain unfinished coverage and
are not included among the 24 positive cases.
