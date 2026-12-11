# Normal Dominator Corpus Validation

Debug and Release CTest passed 30/30; ASan/UBSan passed 22/22 with tools disabled.
The unit oracle independently removes vertices and checks reachability for all
343 permitted three-node graphs at every entry, plus 1,000 seeded 16-node graphs.
Deep-chain/backedge and exact-budget tests cover up to 65,536 blocks. Integration
checks distinguish ordinary reachability from exception-only handler entry.
