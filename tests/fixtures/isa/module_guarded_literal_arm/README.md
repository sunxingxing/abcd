# Checked module read with a nested literal in a selected arm

An outer member-call argument contains a conditional field. One arm performs a
nested conditional; the other calls an imported object's method with a fresh
object argument. This independently reproduces the missing outer selection
encountered in big method 4292605. Removing the nested object argument or using
a parameter in place of the imported binding recovers in the old controls.

The common module index proves the original read/guard pair. Arm coverage now
keeps the guard as an event owned by the read, instead of leaving an unrelated
root or discarding the guard. The final domain and source-flow checks retain
the pair's exception/order obligations. No operation layout, branch count,
property spelling or module path participates in production recovery.

Default and O0 must completely decompile and pass syntax plus 3072 sequenced
observations each. The oracle checks getter/call order, conditional execution,
faults, both receivers, callee mutation, imported live-binding replacement and
an initialized binding whose value is undefined. That last case exercises a
TypeError, not an uninitialized-module TDZ claim. Two negative models delay the
outer callee or reread the imported binding after evaluating its argument.

The hashed dependency is an external Node oracle module. The test loader maps
its explicit specifier to one shared module URL for original and generated
code; no dependency source is passed to the engine. Node evidence does not
prove Ark/device execution or behavior of a particular application module.
