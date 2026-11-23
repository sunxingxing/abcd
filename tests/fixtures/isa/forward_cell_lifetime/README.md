# Captured locals in forward control layout

This loop gives each populated row a fresh captured list. The early
`continue` and the abrupt paths execute `finally`. The original lexical
initialization and its uses stay on one execution path. Interleaving ready
paths in the topological order used to insert labelled blocks between them
and hide the captured list from a later read or creation.

O0 and O2 must both emit complete source. The Node oracle exercises getter
and callback order, original receivers, fresh allocation for each closure,
object identity, throwing callbacks, and cleanup counts after return or
throw. The cleanup only updates a private numeric counter, so the oracle
also covers body exceptions without depending on the SDK's emitted handler
rules for a cleanup that can itself throw.
