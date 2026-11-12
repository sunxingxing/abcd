# Sealed predicate selections inside composed arguments

The functions combine optional access, logical selections, addition and a member
call inside catch. A selection consumed by another predicate is part of that
predicate's source interval even when it needs no saved source temporary.
The oracle checks captured callee/receiver, getter counts, falsy versus nullish
values, Symbol conversion, observable ToPrimitive, exceptions at each event,
catch callback effects and an independently evaluated earlier selection.

The manifest pins SDK and API12 default compilations used by the compiled-source
suite. `unresolved_probes` pins the corresponding O0 ABCs, which currently refuse:
the inner selection is not sealed by the earlier multiple-use/copy proof, before
the interval composer can use it. They are not passing runtime fixtures. An
expanded two-independent-selection predicate also remains refused; its evidence
is under build/review/codex-big-predicate-spans/individual and expanded-probes.js.
These are implementation gaps, not language restrictions. Source oracles never
enter the decompiler engine.
