# Number identities and live catch-save certificates

These functions retain an await result visible to catch, then perform a proved
Number increment and a member invocation. The loop also exercises comparison
coercions and repeated snapshots. Sources are external runtime oracles only.

SDK/API12 default/O0 builds have pinned commands and hashes. Each configuration
runs 23,040 differential cases: primitive/thenable await, resolve/reject, arbitrary
thrown values, callback/getter order, receiver, catch values, postfix increments,
zero/negative/one/two/200/201 iteration limits and observable limit coercion.
Seven syntax-valid semantic mutations are detected by the runtime harness.

A Number identity has no physical conversion action. Ordinary catch routing must
retain its typed input-provenance exclusion, as forwarded cleanup already does.
Private saves still referenced by immutable shared coverage must survive ordinary
dead-store cleanup until an explicit certificate-retirement transformation exists.
The output can therefore contain redundant private assignments; they are faithful
and preserve the verification contract, not user-observable writes.

The separate observed-postfix invocation in unresolved.js is still refused by
member-reference planning and is excluded from passing configuration counts.
