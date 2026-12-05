# Function Creation Inputs

`LiftFunctionCreation` models the four current DEFINEFUNC/DEFINEMETHOD encodings
with 8/16-bit inline-cache operands. This is typed creation IR, not source
closure emission. Each result records the operation kind, caller-regional
method slot, observable function length, home-object input and encoded cache
slot. Cache operands are retained for format evidence, not language semantics.

Pinned reference evidence:

- `interpreter/interpreter-inl.cpp` near 5080-5176 passes current lexical
  environment and module to both operations and writes the created function
  into the accumulator. DEFINEFUNC supplies the current function's home object;
  DEFINEMETHOD reads the pre-instruction accumulator as its home object.
- `stubs/runtime_stubs-inl.h`, `RuntimeDefinefunc` near 2485-2531, allocates a
  normal or sendable function depending on the referenced method. The normal
  path installs the supplied module, lexical environment and home object. The
  sendable path generates a sendable module, propagates its sendable environment
  when applicable and installs the runtime's empty shared-function environment;
  it does not perform the normal lexical-environment/home-object assignments.
- `RuntimeDefineMethod` near 2651-2661 calls the method factory, sets length,
  lexical environment and module. `ObjectFactory::NewJSFunctionForDefineMethod`
  near 5663-5692 selects async/generator/async-generator classes specially and
  otherwise uses a function class without a prototype, then sets home object.

A dynamically installed native generator method carries its serialized generator
kind into the existing method-body context and generator validation. That
context still requires the accumulator-derived home object and a proved
installation. Accessors separately require a synchronous non-generator callable.
Dynamically installed async generator methods still need a member representation.

A method on a fresh ordinary object may be installed by either an own store
or a named field definition. In the pinned interpreter both
`DEFINEFIELDBYNAME` and `DEFINEPROPERTYBYNAME` call `RuntimeDefineField`,
which creates a writable, enumerable, configurable data property. Class
method installation keeps its own non-enumerable descriptor proof. In an
ordinary literal, a preceding spread shares the existing installation effect
chain and keeps its exact order with concrete property events because its
runtime keys may overlap any method name.

Both runtime stubs explicitly set length from the instruction. That byte must
not be replaced with `FrameLayout::parameters`: source default/rest parameters
and observable function length require separate recovery. This IR does not
claim that the encoded length alone reconstructs the original formal syntax.

Consumers must resolve method slots using the creating method's pool, confirm
method membership, combine target attributes with creation kind and reconstruct
lexical state. A function method can be reused by multiple dynamic closure
instances; caching analysis by method must not deduplicate runtime function
objects or merge distinct captured environments. Home-object links must remain
distinct from lexical this and an ordinary enumerable object property.

The lifting operation is constant time and allocation-free. Tests decode all
four encodings, cover method slots 0/200/201/65535 and lengths 0/1/200/201/255,
and reject operand count/kind/range errors and unsupported opcodes. Historical
creation encodings, class-buffer construction, exception/effect
analysis and generated closure semantics remain pending. No corpus-wide source
or runtime differential validation is implied by these structural tests.

[Creation binding](creation-binding.md) now connects the modern operations to
validated target methods and incoming ordinary/sendable capture categories.
Captured values, cross-function binding substitution and source wrappers remain
unresolved.
