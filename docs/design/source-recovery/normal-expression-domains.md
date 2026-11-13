# Normal expression domains inside selected arms

Status: diagnosis and unaccepted implementation in progress. Last accepted
big.abc engine is c8f479b3; its complete count remains 12,313.

## Evidence

Record3916677/method3917087 saves a member Reference before evaluating two
arguments. The first selects between a call consuming a freshly initialized
array, a captured value and a concatenation; the second calls a conversion
function. The array definitions already have original LiteralPlan ownership.
The old closed-arm scan rejects their initializer placements even though they
belong to the selected call's operand forest.

Using SelectionArmCoverage for the complete forest makes the actual record and
a compiler-produced fixture complete in an initial prototype. The generated
fixture passes 5,824 controlled runtime cases and four destructive mutants; the
actual callback passes 3,724 cases against original instruction order. These
results are not full-corpus acceptance and do not describe the later WIP build.

Strict native tests then split the normal edge between literal initialization
and its call consumer. The call remains a phi-input expression, but the literal
allocation remains a root. This is a representation gap, not a language or VM
restriction. Copy/rename and 200/201/400/800 variants remain required; the split
case must not be weakened into an accepted refusal to claim completion.

Review evidence is under `build/review/codex-big-next-reference/`, including
`values.log`, compiler fixture before/after output, runtime oracles and native
failure logs. Source oracles are not engine inputs.

## Boundary exposed by the rejected prototypes

Broad candidate discovery can retain the original expression output, phi UseId,
entry and exit instead of requiring an allocation as the output. Original
operand/phi ancestry can also connect the inner construction to its enclosing
call. Neither action publishes a valid expression by itself.

Construction readiness must distinguish representability from placement. A
pending literal must appear in the exact allocation set approved by the ordered
expression proof. Otherwise the outer conditional can be published while the
literal remains a separate root: independent SelectionArmCoverage correctly
rejects that missing subtree. The WIP indexed projection-set check detects this.

The final diagnostic establishes the remaining boundary:

- The plain reference route exists and proves the outer conditional interval,
  but does not own the pending literal; projection-set checking rejects it.
- The literal route now finds the group and all seven relevant operation owners.
  Its Domain proof fails because Domain visits the selection header/join while
  treating its arm as an already proved atomic expression. Definitions inside
  that arm do not belong to this outer linear interval.

Do not enlarge the outer interval to execute arm effects unconditionally, weaken
its definition census, or publish a root literal merely because it is printable.
Do not add a special case for this method, call shape, register or block count.

## Required continuation

Prove the inner ordinary expression domain before using it as a selected arm.
Reuse the existing reverse interval construction and independent forward check:
ordered definitions, sole observation, receiver/key formation, original phi exit,
exceptions and all intervening effects remain obligations. An empty selection
route needs an explicit expression-domain input rather than a fabricated branch.
Its published certificate must be reconstructed by independent evaluation/tree
verification, including complete ownership of every cross-block inline operation.

Discovery must batch original def-use/literal groups and use CFG execution
corridors and containment indexes. Do not repeatedly scan each arm or retry one
literal at a time; multiple groups connected by calls must be processed together.
A future extension to nested selections must compose their original domains,
not count their events twice. Missing output, foreign effects, external entries,
loops/divergence and exceptional paths need explicit refusal or a separate proved
representation. Successful current paths and the accepted big output remain the
regression baseline.

Before accepting this work, pass the strict native variants and independent
mutations, both compiler modes and source runtime oracles, fixed regression,
then a new full big export/syntax/comparison/RSS run. No new complete count is
accepted yet, and paused broad corpus runs remain paused.
