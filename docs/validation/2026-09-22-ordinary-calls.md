# Ordinary Call Source Probe

These are actual statement-emission probes with hypothetical ABI-correct local
bindings, not complete functions or application source files. Sidecar source
was not read or copied. No complete record has been published. Lexical/module
bindings, explicit receiver calls, exceptions, loops and wrappers remain
separate work. This run proves the memory bound for this probe only, not the
unfinished whole decompilation pipeline.

Debug CTest passed 64/64. The two ordinary-call tests also passed with
ASan/UBSan instrumentation on the C++ fixture. C++ boundary tests cover zero
count, fixed register 255, range crossing v255, exact/short output budgets,
malformed operands and unsupported calls. Geometric source cases cover
200/201/4096/16384 calls; Node executes emitted calls with 200/201/255 arguments
and adversarial callables. Independent read-only review found no blocking
defect; its suggested cross-v255 case was added. No crafted ABC was executed
in Ark, so these checks do not constitute full runtime differential validation.
