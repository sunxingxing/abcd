# Normal expression domains inside selected arms

## Original ownership and execution coordinates

A selected call can own a literal operand, including all original definitions.
Its phi UseId, entry and exit remain the output contract. Candidate discovery
retains that original expression producer, rather than requiring the output to
be the allocation itself. New ordinary outputs must already pass full native
arm coverage. Existing LiteralPlan outputs retain their separate deferred
staging contract; deferred compound calls over uncommitted selections remain
an implementation gap. Unproved proposals must not displace an existing
conditional/logical recovery path. ConstructionDependencies requires a fully native
operand forest; SelectionArmCoverage independently checks the entire arm's
original dominated event set. Neither candidate discovery nor set equality
proves evaluation order.

EvaluationSequence supplies ordinary expression coordinates. It reuses the
existing SelectionCorridors index of single-entry, single-successor ordinary
CFG chains, splitting at retained phi-copy schedules. Closed cycles, external
entries and nonordinary transfers cannot be absorbed into another domain.
Operations are flattened in execution order, independently of physical block
or operation IDs. Phased evaluation retains its existing per-block sequence.

The existing reverse operand scheduler consumes an exact suffix of original
ordered events. Sole observations, input snapshots, initialized cells, literal
ownership and receiver obligations remain unchanged. The independent forward
forest traversal concatenates the actual operand evaluations and checks every
original ordered event once. Cross-block occurrences have an explicit original
UseId in normal_expressions; deleting or forging that relation is rejected.
These occurrences are distinct from later conditional-expression fusion and
are not skipped by the ordinary event verifier. ExpressionForest builds syntax
in the same execution order, including producers stored after their consumers.
This is construction scheduling; original effects are never replayed.

Operand-free normal control with no language effect and no abrupt completion
has no language observation. Its execution boundary is already represented by
the verified CFG domains. EvaluationShape's ControlEvaluation contract owns
this distinction; no opcode-sequence or sample-name check selects the rule.
Conditions with operands, debugger, calls, stores, environment transitions and
all other real effects retain their ordering obligations. A control boundary
outside a corridor still separates domains even when it has no language effect.

LiteralPlan separately proves the native construction interval and definitions;
ordinary expression fusion does not invent or drop initializer events. Final
source-tree checks still own operand/reference, scope and control correspondence.
The outer conditional only consumes an already-proved inner operand forest.
A structured same-phi child has no separate value-map entry: its construction
census is retained with its active parent. Independent discovery reconstructs
that parent/value identity and rechecks each original arm, so registering a
child does not make an unproved arm native.
The abandoned pending-literal/outer-Domain projection prototype is removed.

## Cost and provenance

The algorithm extends this repository's existing backward suffix scheduler and
independent forward forest verifier with its existing CFG-chain index. No new
upstream dependency or license is introduced. For B blocks, E edges, O operations,
U operand occurrences and P copy bundles, coordinate construction costs
O(B+E+O+P) time and space; scheduling/traversal remain O(O+U), in addition to their
existing prerequisite proofs. Arrays and work are charged to the semantic budget.
There are no per-literal graph walks or retry-to-fixed-point loops.

## Evidence and remaining acceptance

The original strict split counterexample remains required. Focused native
checks cover 40 field/copy/register/split/foreign-effect variants, including
200/201/400/800 scaling. Coordinate tests cover reversed physical order,
external entries, phi copies, closed cycles and exact budget boundaries.
Certificate mutations remove the relation or change its original UseId.

Default and O0 compiler fixtures each pass 5,824 controlled runtime cases and
four destructive mutants. These source oracles do not establish Ark execution.
