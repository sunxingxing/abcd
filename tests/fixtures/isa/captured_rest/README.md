# Captured rest parameter

`capture(head, ...items)` returns a closure reading the captured parameter cell.
`captureTry` exercises the same binding in a try/catch body. The pinned compiler
first stores the raw scalar argument in that cell, then overwrites it with
COPYRESTARGS. Both default and O0 now produce complete source and pass the Node
differential oracle. The historical refusal is retained as `prior_refusal` in
the manifest; it describes the original single-function fixture, before adding
the try/catch variant, not the current ABC coordinates.

The source model uses an arguments slice independently of native rest syntax.
It checks 114 cases across the two exports: empty and missing arguments; 1, 2,
200, 201, 400 and 800 rest items; primitive and object identity; stable array
identity across closure reads; fresh arrays across calls; persistent array
mutations; and function length. Four mutants retain the scalar, copy the array
on every read, share a cell across calls, or include the leading parameter.

RestOwnership uses the common cell topology, copy/phi identities and normal or
phased value-flow dominance proof. A raw argument store is permitted only in the
already verified private declaration prefix and only if the same allocated cell
is overwritten with the rest array before all later potential observations.
The ABI census independently re-derives this proof from original frame inputs;
it retains the scalar-read count. No store is deleted and no executable body is
invented. Exact budget boundaries and copy/register/block variations are covered
by rest_ownership_test, including adverse read, escape, wrong-cell, wrong-value,
missing-store and bypass paths.

The observation frontier currently includes all later effects, possible throws
and publication exits; it does not yet distinguish unrelated private/heap effects.
This is a conservative implementation gap, not a language constraint. Dominator
Euler extrema index the frontier once, avoiding per-cell observer/CFG scans.

On big.abc record 4380458 (LazyArray), this removes the rest/ABI refusal. The
record remains incomplete at method 4381330, ArrayInitializationError::kOperand.
