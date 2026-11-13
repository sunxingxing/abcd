# Exception correspondence demand

These independent source/ABC pairs exercise captured values in for-of bodies:
outer and iteration-local closures, discarded reads, captured writes, and a
closure called before its captured binding is initialized. The manifest pins
compiler identity, exact commands, input hashes and output hashes for default,
API 12, optimized and unoptimized compilation. Sources are runtime oracles only;
the engine receives only the compiled ABC.

The five initialized variants failed with TreePrintError before this fix in all
four configurations. Dead-definition cleanup removed reads still owned by the
iterator-close correspondence; a later inert-statement pass could do the same.
The TDZ variant already passed and is an adverse preservation case.

`tests/integration/exception_demand.mjs` compares 1,152 executions per ABC,
including iterable/result access, callback exceptions (objects and undefined),
iterator-return lookup/call exceptions, non-object close results, and closures
read again after completion. Two deliberately changed closure behaviors must be
detected per fixture. This is Node differential validation, not Ark execution.

`exception_demand_test` independently constructs flow graphs and checks original,
forwarded, iteration, excluded-guard and excluded-number exception dependencies;
both with and without explicit physical occurrence obligations. An exclusion
route alone does not demand evaluation. It checks reaching definitions,
statement ownership, parent/residual propagation, 200/201/400/800 scaling and
exact/short analysis budgets.

The implementation conservatively retains evaluations required by live
correspondence proofs, even if current effects are inert. This is a representation
limitation until explicit proof retirement is modeled; it is not a JavaScript
requirement that unused reads remain in generated source. It does not relax TDZ,
identity, lifetime or iterator-close verification.
