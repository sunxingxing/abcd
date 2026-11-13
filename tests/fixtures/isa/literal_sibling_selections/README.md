# Sibling selections in one literal field

Two optional method results are nullish-coalesced, then used by one arithmetic
field initializer in a saved member call. The same expression used directly as
the call argument succeeds in the diagnostic control. The object-field form
currently refuses both default and O0; exact typed failures are in the manifest.

The Node oracle checks 3072 input/fault/coercion/callee-mutation combinations,
optional receiver identity, evaluation order and two deliberately wrong models.
This is source-oracle evidence, not successful decompiler differential evidence
while the expected refusals remain. The fixture source never enters the engine.

Removing the production `ambiguous_fields` admission check alone is insufficient:
the optional-call case reaches a failed `VerifyJointSelectionUses` reconstruction;
a simpler pair of nullish reads reaches a plan temporary-reason check. That
experiment was reverted. Recovery must compose and independently reconstruct the
whole field domain, preserving all value observations, effects and exceptions.
