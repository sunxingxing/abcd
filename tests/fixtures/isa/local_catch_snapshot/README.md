# Local catch snapshots inside selected expressions

Four independent source oracles exercise optional reads, optional member reads,
conditional reads and logical-or reads after await. An independently composed
member call follows each selection. Four SDK/API12 default/O0 configurations
pin compiler, source and ABC identities; source is never an engine input.
All four ABCs are refused by the preceding engine and complete after this fix.

Each configuration runs 165,888 differential cases over primitive and object
conditions/arguments, ordinary and thenable resolution/rejection, absent member
bases, 24 fault positions and six arbitrary thrown values. Getter order,
receiver identity, selected values and the catch-visible await result are checked.
Nine syntax-valid mutations detect receiver loss, inverted selection, wrong
logical operator, missing/late/incorrect snapshots, missing await, repeated
reads and broken null handling. Native tests additionally reject hoisting a save
outside its lazy operand, reversed comma order and wrong saved operands, with
register/copy/block variants and 200/201/400/800 scaling and budget boundaries.

A local save remains local: its original throw port is not promoted to a shared
snapshot group. Native comma prefixes preserve the original operation expression
and are recovered independently from tree provenance. Publication still checks
availability, exact reaching definitions, handler and execution counts.
