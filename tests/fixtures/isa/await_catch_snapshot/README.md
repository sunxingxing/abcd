# Catch snapshots across native await

The pure-operand case requires uniform exception staging around a retained await
root, followed by a member call. Forwarding snapshots can put sequential writes
in one source statement; the exact reaching definition at each throwing event,
not a per-statement write count, determines the catch value.

SDK and API12 default/O0 builds have pinned commands and content hashes. The
source is an external oracle only. Each configuration runs 3,240 differential
cases: primitive and thenable await operands, then-getter/callback failures,
resolution and rejection, arbitrary thrown values, receiver identity, mutation
while suspended, and zero/one/two/200/201 iterations. Six syntax-valid mutations
are rejected by the harness. Generator envelope support is not asserted here.
