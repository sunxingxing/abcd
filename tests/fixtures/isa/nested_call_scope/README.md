# Nested predicate prefix ownership under catch

The paired functions call a member with an earlier argument, an optional chain
with nested getter/call predicates, and a later argument. They exercise ordinary
functions, class methods and a closure capturing this. A saved earlier operand
must remain earlier; the nested prefix cannot acquire an enclosing input as its
own use. Try/catch selects the phased exception-flow pipeline; equivalent no-catch
probes already passed before this change.

The Node oracle compares order, getter counts, captured callee identity when an
earlier argument replaces the property, receiver/self identity, nullish and falsy
values, arbitrary thrown values, and exceptions thrown from the catch callback.
Manifest pins the four SDK/API12 default/O0 compilations and hashes. Source files
are independent evaluation oracles and never engine inputs.
