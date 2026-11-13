# Deferred declarations in ordinary control scopes

Three independent oracles cover a function declaration, an arrow and nested
conditional control. The bytecode allocates an environment before the branch,
while the closure and its deferred first store belong to a private descendant
scope. Both the closure and its observers can run before initialization and
must observe TDZ. Initialization may throw after the closure escapes.

Four SDK/API12 default/O0 configurations pin compiler/source/ABC identities.
Each executes 24,000 differential cases over branch values, initialization
values, arbitrary thrown values and fault positions. Retained closures are
observed after two independent invocations. Seven syntax-valid mutations detect
missing TDZ, wrong values, early/repeated initialization, missing observers,
receiver loss and inverted branches. Source is only an external oracle.

Normal functions now use the same private-lifetime proof as phased functions:
all accesses and capture demands must stay inside the chosen scope, and narrowing
must not add loop activations. Original allocation events and deferred-store
validation remain intact. Native tests reject an outside capture and a loop
crossing, and exercise exact/short budgets and 200/201/400/800 scaling. An early
return with a closure created outside the narrowed scope remains unsupported;
this change does not hoist that declaration or drop the enclosure proof.
