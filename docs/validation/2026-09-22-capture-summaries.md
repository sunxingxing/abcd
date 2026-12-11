# Capture Summary Corpus Validation

## Paired Files

| ABC | Unique Slots | Access Sites |
| --- | ---: | ---: |
| Immersive/modules.abc | 208 | 382 |
| MultiCommunityApplication/modules.abc | 384 | 689 |
| pasteboard/modules.abc | 61 | 127 |
| push-kit clientdemo modules.abc | 42 | 74 |
| push-kit clientdemo widgets.abc | 6 | 8 |

No paired source text was read or copied into engine outputs.

## Verification and Remaining Work

Full Debug CTest passed 59/59; the new summary unit test passed ASan/UBSan.
Independent read-only review found no correctness, complexity or accounting
defects. Its CLI duplicate-counting gap was filled with an ABC fixture that
reads two captured slots at three sites. Move-assignment coverage was also
added and rerun.

The tool builds and releases one summary at a time. It does not yet publish a
bounded cache or query cross-function mappings across the whole corpus. Cache
identity/lifetime, lazy asynchronous execution and creation-context handling
remain required. Summary membership also does not prove value/TDZ behavior,
exception/sendable/class semantics or source equivalence. Full record recovery
and full-decompiler memory verification remain outstanding.
