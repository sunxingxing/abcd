# Iterator and Private-Property Contract Validation

Pinned reference: OpenHarmony-v7.0-Release `runtime_core/isa/isa.yaml`
`iterator instructions` group and matching
`ets_runtime/ecmascript/interpreter/interpreter-inl.cpp` handlers. This change
adds typed lifts and normal-completion register effects for seven iterator
encodings and three private-property encodings. The two named-field DEFINE
encodings in that ISA group already use existing reviewed paths. It does not
admit any new function or record source.

- Full default-build CTest after the final change: 153/153 passed. Targeted
  iterator, private-property, register-effect, SSA, value-flow and source
  refusal tests passed. Invalid widths/kinds/counts and frame boundaries are
  covered by negative tests.

The optimized probe used `build/decode-release` with `-Wall -Wextra` but not
`-Werror`. The existing Release build fails under `-Werror` on unrelated
`linear_body.cc` aggregate-initializer / `maybe-uninitialized` diagnostics and
`static_fields.cc` signedness diagnostics. The default build retains its normal
flags and full CTest passed. No production source was changed to suppress those
warnings. Generated probe JSON and timing remain untracked under `build/`.
