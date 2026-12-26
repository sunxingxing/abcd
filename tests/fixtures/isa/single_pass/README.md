# Single-pass iterator activations

Project-owned JavaScript compiled with the pinned SDK es2abc at O0 and O1. The manifest records
exact commands, compiler identity, and source/ABC hashes. Tests never rewrite ABCs.

`once.js` and `variants.js` cover synchronous and async single-pass bodies,
ordinary try/catch with an array pattern, terminal return/throw arms, a logical
iterator parent that also has no natural loop, and suspension before/inside/after
the scopes. The Node oracle compares original and emitted behavior for empty and
repeated outer activations; fresh iterator acquisition; getter/call order and
receiver identity; returned object identity; missing/noncallable/primitive close
results; pending-throw priority; thrown undefined/null; and rejection logs.
`completion_ports/single_iteration.js` is also promoted to differential coverage.
This is source/Node evidence, not a claim of Ark runtime execution.

`for_await.js` adds comparisons for a single iteration over synchronous
and asynchronous iterator sources. `nested_return_refused.js` adds
comparisons for the nested unconditional return, including independent inner
and outer close failures, original throw priority, and both receiver identities.
Unrelated multi-exit user tries have separate coverage in the completion-ports
fixture.

`exhaustion.js` covers O0, O1 and O2. When the inner iterator is empty,
one function closes the outer iterator directly. The other calls the visitor
first. Both throw from a nonempty inner body. The event log distinguishes a
skipped visitor, an extra close, and a change in exception priority.

Run `isa_single_pass_source_test`, `single_pass_test` and `single_pass_scale_test` with CTest.
The scale test invokes `single_pass_test --scale` and checks that graph size grows
while the covered scope stays fixed. It counts proof entries and retained vector
capacity in bytes. Legacy work and allocation counters can be zero when unmeasured.
These checks do not establish CPU cost or transient allocation volume.
The C++ test mutates entry, coverage,
repeat reachability, logical parent, protection context, removed exits and pending
payload/priority, and verifies coherent register/copy/block transformations.
Scaling uses 100/200/201/400/800 extra instructions at fixed protocol count; it
makes no unbounded dense-product claim.
