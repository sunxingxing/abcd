# Retained receiver copy after a catch merge

This independent source oracle merges a factory result and a fallback object
across try/catch, then invokes a method with four arguments. Default compilation
uses distinct pure reads of the merged value for the property base and the
explicit range-call receiver. The receiver copy is retained, while the property
base copy is inlined. Current CallPlan rejects their unequal source identities
with kReceiver. This reproduces the boundary reached by big method 4094543.

The manifest pins source, compiler and ABC hashes and exact commands. Default
retains its exact refusal; O0 must fully decompile, pass syntax and the runtime
oracle. A refusal match is evidence of an unresolved gap, not recovery. The
source is never an engine input. Future successful default output automatically
runs the same differential rather than bypassing the test.

The independent model separates factory selection, property access and native
receiver invocation. Its 96 observations cover fallback, getter and invocation
faults, getter-time mutation and falsy arguments. Negative models change the
receiver or swallow exceptions outside the original catch. Node evidence is not
Ark/device execution.

Repair must use common copy/value identity with source availability and mutable
phi lifetime proofs. Do not dispatch on argument count, call encoding, register
layout, sample identity or adjacency, and do not alias all phi reads to a source
binding merely because their SSA equations agree.
