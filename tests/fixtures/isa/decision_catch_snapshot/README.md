# Shared catch saves inside short-circuit predicates

These compiler-paired functions retain an await result visible to catch, then
read a two-step member only on a selected RHS. An independently certified shared
save executes inside that RHS, before its first getter. Both && and || preserve
their selected execution domains; no source file is an engine input.

SDK/API12 default/O0 each run 46,080 differential cases: falsy/nullish/Symbol and
object predicates, primitive/thenable await, resolution/rejection, arbitrary
throws at every observable boundary, getter counts, receiver and catch values.
Seven syntax-valid mutants are detected, including late/missing saves, eager or
duplicate RHS evaluation, incorrect logical operator and lost receiver.

The mixed nested predicate in unresolved.js is now covered by the four-profile
selection_catch_snapshot suite. Its original probe bytes remain pinned here.
The additional multiple.js probe with two catch-visible await results is now
covered as a passing four-profile suite in ../multiple_catch_snapshot. Its original
probe bytes remain pinned here. Ordinary local catch saves without a shared expression-entry proof also remain
unresolved. The native phased_decision_prefix_test constructs evaluation proofs
directly to test TreeFlow, two-slot saves and scaling; full source-variable recovery for that
synthetic retained-cell schedule is not claimed by that test. End-to-end source
recovery is covered by these actual compiler fixtures.
