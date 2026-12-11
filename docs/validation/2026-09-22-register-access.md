# Register Window Corpus Validation

Debug and Release CTest: 28/28 passed. ASan/UBSan CTest: 21/21 passed (tools are
disabled in that build). Focused tests cover all 17 implicit range encodings and
200/201/1024/65535 counts, including receiver/callee additions and the zero-read
argument range. A method fixture demonstrates rejection when only the base is
in bounds and acceptance when arguments extend the frame sufficiently.

This evidence validates bounded register ranges under pinned rules. It does not
prove historical runtime equivalence, complete instruction effects, SSA, source
semantics, or generated per-record files. Accumulator effects still come from
ISA declarations; hidden runtime state and abrupt-exit effects need explicit
semantic modeling before source expressions can be recovered safely.
