# Optional result transport

Independent source fixtures exercise a guarded call followed by optional field,
computed-key and nested access, including discarded results inside try/catch.
The engine receives only ABC. The manifest pins source, compiler and ABC hashes
and all four compilation commands.

Default and API12 outputs each pass 76 native Node observations against an
independent imperative model; three source mutants lose the receiver, repeat a
getter or remove a nullish guard. The observations include exceptions, callable
and nullish boundaries, argument identity and later property evaluation order.

Both O0 configurations remain explicitly refused by CallReferenceError:kNotInline
before projection. Their exact typed refusals are recorded in the manifest;
passing the fixture test does not mean those configurations were decompiled.
This is Node source differential evidence, not Ark or real application execution.
