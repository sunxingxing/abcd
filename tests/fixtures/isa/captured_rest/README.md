# Captured rest parameter

`capture(head, ...items)` returns a closure reading the captured parameter cell.
Both pinned compiler modes first store the raw scalar argument in that cell,
then overwrite the same cell with COPYRESTARGS. The default build stores the
scalar at pc 8 and rest array at pc 12, using lexical depth 0 / slot 1 in both
cases. The live source route currently refuses the first store with
RestOwnershipError::kArgumentUse. This independently reproduces the category
encountered while exporting big.abc record 4380458 (LazyArray).

The source model uses an arguments slice independently of native rest syntax.
It checks 57 cases: empty and missing arguments; 1, 2, 200, 201, 400 and 800 rest
items; primitive and object identity; stable array identity across closure reads;
fresh arrays across calls; persistent array mutations; and function length.
Four mutants retain the scalar, copy the array on every read, share a cell across
calls, or include the leading parameter. Default/O0 refusal witnesses and all
compiler/source/ABC identities are recorded in the manifest. Until successful
output is produced, these are source-model and refusal checks, not decompiled
runtime acceptance.

The production proof already accepts private environment declaration stores
before rest allocation, but its raw-argument def-use traversal rejects all stores.
Allowing those stores unconditionally is unsound: a later read or escaping
closure could observe the scalar. A general repair needs actual environment/cell
identity and a proof that the same cell is overwritten with the rest array before
any observation, across normal and exceptional control flow. It must preserve
copies, register allocation changes and block splitting without new layout
patterns. The common CellInitialization witness proves initialization, not the
stored reaching value, and cannot substitute for this overwrite proof.
