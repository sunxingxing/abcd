# Buffered object accessors

Default and O0 compiler outputs retain accessor placeholders in the object
constant pool and install getter/setter functions through subsequent instructions.
The manifest pins compiler, source and ABC hashes and exact current refusals.
Both currently fail with BodyEmitError / ObjectBufferError; this fixture is a
recovery boundary, not evidence of successful decompilation.

The independent descriptor model checks 80 scenarios and four mutants. It
checks construction without getter execution, getter/setter descriptors and
arity, property order, receiver identity, returned values, callback exceptions,
and fresh object/accessor identities. Source stays outside engine inputs. If
export becomes complete, the same test automatically requires Node syntax and
runtime differential checks on the emitted source.

Recovery needs a typed accessor descriptor representation, indexed getter/setter
creation occurrences with home-object and capture proofs, and source accessor
syntax. The buffer placeholder cannot be printed as a data property or replaced
with a fabricated function. Installation order, repeated keys, observation and
exception order must be proved through the common construction model.

`replace` also installs a setter between two getter definitions. The final getter
must retain that setter, the dead getter must never execute, and replacing a
property must not move its first insertion position. A fourth mutant explicitly
clears the setter. See docs/reference/object-accessors.md for the pinned VM
partial-descriptor update semantics that make this distinction necessary.
