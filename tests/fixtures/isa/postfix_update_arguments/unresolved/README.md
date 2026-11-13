# Unresolved phased postfix arguments

These four pinned SDK/API12 default/O0 ABCs are deliberately **not** passing
fixtures. The current engine refuses each at CallPlanError::kReference /
CallReferenceError::kNotInline, with the member property retained as a
kCrossRegionValue. The ordinary postfix fixture remains unchanged.

The independent source covers a direct postfix argument and two indexed postfix
arguments, inside catch-visible control and after suspension. The differential
harness is `tests/integration/phased_postfix_arguments.mjs`. Its 11,934-case
self-run checks harness execution, not decompiler correctness. Seven syntax-valid
mutants are detected: prefix substitution, missing update, wrong catch state,
receiver loss, repeated coercion, Number-only conversion and missing second
index. Inputs include BigInt, strings, Symbol and effectful/throwing valueOf;
getters, receiver, argument values and catch-visible state are observed.

The engine must not fix this by disabling the Reference check, replacing member
calls with `.call`, or blindly extending normal same-block postfix matching.
A shared value/event proof must preserve ToNumeric's old value, the increment's
new value, exact conversion count, effect order and exception-visible snapshots
across phase splits. The current normal-only rule is an implementation gap.
Compiler commands and source/ABC/engine hashes are in `manifest.json`, under
`unresolved_probes`; `fixtures` is empty until actual engine acceptance exists.
