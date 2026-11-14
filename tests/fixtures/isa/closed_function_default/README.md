# Function defaults with complete family publication

Four pinned compiler modes cover a closed default callback stored in a mutable
parameter cell, and a default callback capturing mutable storage from an enclosing
factory. The independent model uses explicit body initialization. Each recovered
record must execute all 76 observations and reject four semantic mutants: nullish
fallback, shared closure identity, lost parameter updates, and lost outer updates.
Checks include missing/undefined/null/false/zero, callback identity, caller receiver,
argument order, thrown identity, function length and per-factory capture isolation.
No expected refusal is accepted for these fixtures. Sources are evaluation inputs
only and are never supplied to the decompiler.

A default capturing an earlier parameter of the same invocation remains a separate
unsupported scope-unification case in `cell_closure_default`; these fixtures do not
claim that case is recovered.
