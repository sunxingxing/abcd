# Optional member call receiver correspondence

Default/O0 compiler outputs are independently paired with calls.js; the source is
never an engine input. The oracle checks 123 observations per configuration,
including getters, missing/noncallable callees, throw order, selected/assigned
receivers, retained values and super/this calls. Three source mutants distinguish
wrong receivers, repeated member reads and detached calls. They calibrate the
runtime oracle, not mutation of the C++ verifier.

GuardedReceiver independently verifies the actual member-base subtree and uses
shared SSA identities for the suppressed receiver wire. logical_regions_test
also corrupts that subtree while retaining its origin and ownership, and requires
a semantic refusal. More complex try-contained optional continuations are not
claimed by this fixture.
