# Binding Liveness for Phi Pruning

Extend the owned `IdfIndex` with a compact predecessor index and a backward
live-in query. This is the classical sparse worklist solution of
`LiveIn[b] = UpwardUse[b] || (!Def[b] && any LiveIn[successor])`, restricted to
normal-entry-reachable blocks. The existing graph snapshot excludes resumes;
missing exception edges are still not invented.

The reference ordering rule is also used by LLVM 19.1.7
[ComputeLiveInBlocks](https://github.com/llvm/llvm-project/blob/llvmorg-19.1.7/llvm/lib/Transforms/Utils/PromoteMemoryToRegister.cpp):
reads before a block's first store seed backward propagation, while definitions
stop incoming propagation. Here the caller supplies those summaries; no LLVM
code or dependency is imported by this independently implemented query.

The caller supplies defining blocks and blocks with a read BEFORE any local
definition for one binding. A block present in both sets must be live on entry:
its early read cannot be killed by a later write. An ordinary read after the
first definition is not an upward use. Deduplicate IDs; ignore unreachable
blocks, reject invalid IDs. Seed all upward-use blocks, then visit each live
block once, admitting a predecessor only when it does not define the binding.
This handles loops without repeated whole-graph fixed-point rounds.

Build predecessors once with counts/prefix offsets and a flat array, owned by
the same snapshot used for phi placement. The standalone query uses ordered
marks for supplied or touched IDs and a FIFO of live blocks, then publishes a
sorted owned result. Its cost is O((D+U+L+E_L) log(2+D+U+L)); L/E_L count live
blocks and their incoming edges, D/U count supplied input IDs.

Register SSA runs the same backward traversal with Phi placement's marks.
Pruned placement uses the live bits directly. The first nonempty SSA
query allocates a four-byte generation mark per block. All bindings in this
builder share those rows. Advancing the generation invalidates old definition,
frontier and liveness bits. Wraparound clears the rows. If allocation fails,
the builder can retire the table and retry with sparse marks. No query can
publish a partial result.

The builder reuses a vector of unsorted sites and sorts the combined sites by
block and binding before renaming. Standalone queries retain sorted, owned
results. The method-local workspace ends before renaming. Several variables
can have large overlapping live regions, so the total work still depends on
the distinct queries and their reached edges.

This calculates block liveness, not instruction def/use or memory aliasing.
Lexical cells mutated through closures/calls need sound memory effects before
they can use this query. It does not infer that an unknown lexical load is a
language value, lower Hole/TDZ, rename SSA values or publish source records.

## Verification

Compare the live-in and placement queries with independent fixed-point and
dominance-frontier oracles. Include defining joins with and without an
upward use, duplicate edges, loops, unreachable predecessors, invalid IDs,
and repeated bindings on one index. Check both complete and pruned SSA,
including sorted sites and rename results.
