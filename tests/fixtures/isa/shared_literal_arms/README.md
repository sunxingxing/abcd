# Shared entry into a conditional literal

The two predicates in `source.js` can enter the same literal arm. The arm is
private to its original phi, and the merged value initializes an object field
inside an array passed to a member call. The other arm reads two live module
bindings. The async method also captures its initialized lexical binding.

Both API 18 profiles must emit executable source for `source.js`. The O2
variant of `three_paths.js` shares one literal arm across three predicates and
must also emit executable source. In O0, both literal arms pass their local
proof, but the decision and placement proofs cannot yet compose all of the
compiler's intermediate Boolean selections. The fixture records that refusal
and runs the same oracle as soon as the record can emit complete source.

The Node oracle checks callee and receiver identity, lazy arm selection, field
and numeric conversion order, lexical capture, live binding reads, and the
identity of exceptions at await, getter, conversion, and call sites. The
dependency bindings are already initialized during execution.
