# Object accessor construction

Reference: the repository lock pins ets_runtime commit
`f04900cf951c66c2ea18b2bab5b591d5336c34b9`. The local checkout was a different
commit when inspected; the evidence below was read from the pinned Git objects
through the raw GitHub endpoint, not inferred from that checkout.

- [LiteralDataExtractor::ExtractObjectDatas](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/jspandafile/literal_data_extractor.cpp)
  allocates AccessorData for an ACCESSOR entry. The entry is not a JavaScript
  primitive and does not itself identify either function body. Its byte payload
  must not be treated as a source data-property value.
- [RuntimeStubs::RuntimeDefineGetterSetterByValue](https://github.com/openharmony/arkcompiler_ets_runtime/blob/f04900cf951c66c2ea18b2bab5b591d5336c34b9/ecmascript/stubs/runtime_stubs-inl.h)
  first converts the key with ToPropertyKey. The name flag controls function-name
  setting with the get/set prefix. The descriptor is configurable and enumerable
  for an ordinary object; class constructor/prototype receivers instead use a
  non-enumerable descriptor. A provided getter/setter has its runtime method kind
  updated before DefineOwnProperty. The instruction returns the object.

An undefined getter or setter does **not** call SetGetter or SetSetter on the
partial descriptor. Consequently a previously installed component survives an
update of only the other component. It is incorrect to replace the entire
accessor pair each time an instruction installs one component. First insertion
order and subsequent overwrites also need independent accounting.

## Recovery obligations and existing integration points

ReadObjectBuffer currently refuses ACCESSOR. Object constants and DataProperty
cannot represent its descriptor state. Relaxing that read alone is unsafe:
primitive fallback output would change observable descriptors and invocation.

FindClassDefinitions already checks method identity, home-object input, arity,
undefined components and function uses, but admits only class owners. Its
non-enumerable class projection is not an object-literal projection.
CreationTreeContext::kMethodBody supports accumulator-home method analysis;
there is no need to invent an ordinary-function context for accessor bodies.
The family still must bind the actual object occurrence, captures and home
identity and prove that the function is consumed by the matching definition.

An object implementation must keep a typed descriptor state per canonical
object/key and process definitions in proven execution order. Preserve each
component's last definition, first property insertion, and any earlier
observable operations. Key conversion, name setting, escaping function values,
exception behavior and object observation cannot disappear behind final-value
selection. Only a proved private construction can move these installations into
native getter/setter syntax. Private corridor and source correspondence proofs
must cover the accessor installations and function creations together.

The default/O0 buffered_object_accessors fixtures pin the current refusal and
require emitted-source runtime differential checks automatically when complete.
Their independent model covers 80 cases, including replacement of a getter while
retaining an existing setter, and four semantic mutants. This is not a claim
that object accessor recovery is implemented or that the full big.abc passes.
