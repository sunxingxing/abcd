# Named Write Source Probe

Paired acceptance rose from 277 to 323 of 2,111 method bodies. Sidecar source
was not read by the engine or copied into outputs. These counts remain
conditional on supplied ABI-correct names and bindings. The probe emits actual
body syntax into a discard sink, not named application files; it does not prove
wrappers, module placement, captured values, or complete record source.

The complete Debug suite passed 62/62 tests. Relevant C++ tests passed ASan/UBSan;
Node executed emitted named writes against strict/sloppy contexts, setters,
Proxies, primitive receivers, unusual UTF-16 names and hygiene collisions.
No crafted ABC was executed in Ark, so pinned path inspection plus JS fixtures
must not be described as full Ark/historical differential validation.
