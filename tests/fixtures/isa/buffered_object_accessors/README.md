# Buffered object accessors

Default and O0 compiler outputs retain accessor placeholders in the object
constant pool and install getter/setter functions through subsequent instructions.
The manifest pins compiler, source and ABC hashes and exact current refusals.
Both now pass buffer/family, typed-constant and member-evaluation preparation
and fail at descriptor-backed source construction; this fixture is a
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

The manifest retains the earlier buffer refusal and now checks the source
constant/evaluation-stage refusals as history and checks the source-expression refusal. It also invokes conditional family inspection for both
`create` and `replace` in each compiler mode: four/five family members,
three/four installation sites, four final properties and the expected capture
counts. Constants distinguish literal values, methods and accessor placeholders;
none of the latter can enter a primitive fallback. Preparation is not source
publication; descriptor-backed properties and source/barrier correspondence remain incomplete.


Family checks now require seven/eight original descriptor events for
`create`/`replace`. The overwritten getter is retained in the update trace even
though the final descriptor points to its replacement. Event IDs refer to owned
property names; they do not authorize source emission or discard child bodies.
