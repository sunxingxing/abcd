# Catch before finally

The paired source tests normal completion, getter/argument/method exceptions,
catch observation of an uncommitted result, and a finally callback that throws.
The callback sees the original receiver; changing the module binding during an
argument getter must not change the already captured callee/reference.

The compiler identity and four SDK/API12 default/O0 commands are pinned in
manifest.json. The original sources are test oracles, never engine inputs.

An exploratory early-return variant was deliberately not accepted as a
source-equality oracle. For `try { return f(); } catch(e) { ... } finally { g(); }`,
this pinned compiler emits `g()` inside the first catchall's protected range.
Both default and O0 official assembly show that range; a throwing `g()` enters
that catch in the emitted ABC, whereas Node running the original JS propagates it
outside the catch. Both the previous accepted CLI and the candidate emit the same
source for that ABC. Do not change decompilation to reproduce the pre-compilation
JS behavior. The raw source, ABCs, failed differential and assembly are retained
in build/review/codex-big-catch-routing/early-return-source-mismatch/ and probes/.
This is assembly evidence of a source/bytecode mismatch, not an Ark runtime test.
