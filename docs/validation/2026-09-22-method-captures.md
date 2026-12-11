# Method Capture Construction Corpus Validation

The CLI test first failed because the new fields did not exist. After integration
it checks result/failure partitioning, missing-target category/count, successful
nonempty payloads, unreachable sites, environment refusals and static exclusions.
The full Debug suite passed 59/59 tests. Independent read-only review found no
correctness issue; suggested histogram/peak assertions were added and passed.

This validates owned-result construction and bounded sequential lifetime on
real ABCs. It does not validate all-corpus cross-method Resolve queries,
transitive capture propagation, runtime cell identity, async cache behavior,
value/TDZ semantics, complete generated records or whole-pipeline memory.
Exception-bearing methods and unhandled class/sendable semantics remain work,
not successful decompilation.
