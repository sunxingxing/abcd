# Captured parameter with a function default

The default initializer creates a closure over an earlier parameter. A returned
closure captures the defaulted parameter, updates the earlier parameter, then
calls the stored function. Both default and O0 currently refuse with the typed
CellParameterDefaultError::kOuterBinding witness stored in the manifest.

The source oracle checks 1536 combinations, two mutants, strict undefined-only
defaulting, updated capture identity, exception timing, receiver semantics,
separate returned closure identity and function length. Until output succeeds,
this is source-model and refusal evidence, not decompiler differential success.

The independent diagnostic control that calls the defaulted parameter directly
instead of capturing it succeeds. An initializer returning a constant still
fails when its parameter is captured: the limitation is the destination cell,
not whether the initializer captures earlier formals.

Production CellParameterDefaultProof currently represents only an incoming
binding read plus guard. DefaultBody::BuildCellParameter and its verifier also
unconditionally interpret the initializer as ValueLexicalLoad and require one
SignatureCapture/guard exception per default. Removing the discovery rejection
alone cannot recover this case. A general expression alternative must carry its
owned original operations and function-family/parameter-environment bindings,
keep undefined-only initialization and initialized parameter commits, and verify
the residual body and signature against the original graph. The earlier
parameter cell must remain shared with the initializer closure; freezing its
entry value changes behavior, as the snapshot mutant demonstrates.
