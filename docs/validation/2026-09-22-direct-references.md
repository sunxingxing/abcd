# Direct Reference Validation

Debug and Release CTest each passed 24/24. The new integration fixture contains
a string operand and array-literal operand; the failure fixture uses an
out-of-range pool index. Both reuse classification and check static exclusion.
Existing tests continue to cover file confinement, lower inherited memory
limits and earlier-stage failures. No production-library implementation changed
in this integration; its preceding ASan/UBSan result was 18/18, not rerun here.

## Limits

The stage resolves all supported reference operands and parses directly
referenced strings/literal arrays. Method targets are range-checked only, not
matched to the method catalog. Nested literal references are not recursively
loaded; opcode-specific literal interpretation, module bindings and semantic
effects remain unfinished. This evidence is not source equivalence, historical
runtime certification, or completed per-record JS/TS/ArkTS decompilation.
