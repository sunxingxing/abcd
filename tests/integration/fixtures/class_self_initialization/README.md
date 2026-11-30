# Class-self initialization evidence fixtures

These are real dynamic es2abc outputs. Adjacent JS is an independent test
oracle and is never an engine input. The Closed initializer reader still
refuses them. Certified consumption now builds an unpublished initializer tree
with a real class-inner scope and immutable self references. Every fixture
asserts `kRecoveryGate`: `outer` now binds through the real creator CaptureTree
and first requires class-initialization event ports in joint recovery. The new
`outer_tdz` fixture retains the capture-enclosure refusal because the creator
does not yet prove native declaration-at-store placement for its late binding.
The other fixtures also first require class-initialization event ports.
No published engine-output differential is claimed.

Compiler: DevEco Studio es2abc, SHA-256
`4d921b123d050309231436be967860a2facb79cd2c241b5b37f3b08f74b54bca`.
From the repository root (NAME = outer / outer_tdz / throwing / reentry / branches / copies / accessors):

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc \
  --module --merge-abc --opt-level=0 --record-name=class_self_NAME \
  --output tests/integration/fixtures/class_self_initialization/NAME.abc \
  tests/integration/fixtures/class_self_initialization/NAME.js
```

For `self`, use `--record-name=class_self_initialization` instead. The unit test
checks actual creation/store/call identities, every literal/defined member root,
transitive capture edges, original guard sites, exception exits, and the original
cleanup dispatch. It does not recognize any fixture by name, register or PC.
`outer` has distinct self and outer cells, `reentry` includes a method's self
read, `throwing` includes a descendant closure, and `branches`/`copies` exercise
conditional paths and argument copies. Missing descendants and extra roots are
negative tests, alongside storage/guard/cleanup/ordering mutations.

The increment-2 scope-view tests additionally check real incoming addresses,
complete relative owner ranges, self-vs-outer requirements, separate internal and
public commit ports, and the private accessor-installation corridor. `accessors`
contains instance getter/setter, a static getter, and self-reading static-field
initialization. Consumption checks the original Closed refusal as a negative
control, then independently verifies the conditional initializer tree, real
owner ranges, separate commit ports and cleanup correspondence. Ordinary tree
verification must reject the draft. Missing cleanup, a forged public port,
wrong incoming storage, a writable inner binding, a wrong scope and a lost
read/guard origin all reject; recovery-gate receipts and both JSON paths round
trip. The gate is not a claim that the unresolved outer cells are initialized.

The enclosure test constructs the creator with the ordinary evaluation/tree
builders, then binds ordinary initializer requirements using the same production
CaptureTree path. It checks storage/environment, aliases, domains and names,
including wrong-target/slot/domain, inner-name shadowing, cleanup and port
mutations. `outer_tdz` must fail before alias installation: no initialized value
or copied default is invented. The eight production exporter cases assert the
actual gate and `bound_outer` evidence. Scale tests also generate an outer capture
at each width and check its independent verifier's exact admission boundaries.

`class_self_initialization_scale_test` generates 200/201/400/800 fields under the
build directory. Each size checks exact work and the minimum admitted byte
boundary plus one-byte-below refusal. Nested passes' peak scratch can exceed
the retained proof's conservative byte charge; the test measures the actual
admission boundary rather than mistaking retained size for peak memory.

The retained cleanup semantics are pinned at
`references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp`:
`POPLEXENV` (4648–4653) changes the frame environment to its parent, without
clearing the captured environment object; `STLEXVAR` (6118–6134) writes the
specified ancestor's slot; `THROW_UNDEFINEDIFHOLEWITHNAME` (4107 onward) retains
the Hole test. EnvironmentCleanup independently reconstructs original dispatch,
Catch input and unchanged-payload rethrow; it is not exception forwarding.

SHA-256 (ABC):

```
b0da4004a63e7238b7d11ea41eb6b5f08546886e08592f640c84f5d081cb6402  branches.abc
6c984d98b30f6dc86c576dc92d0e5a3600db7056e0e7428b633edd52d05a54ca  copies.abc
1d7cd40c0ab9453b3fa344727be2d616d5f5055277069e0f982425de7daec0a5  outer.abc
f4569c1ae90785a99def173d50bc45e46a5b1ae787e2290435ed4cdadeb6da34  reentry.abc
860b2d1d0c6131d015b815fbba7fae061c785475b54d6fadb0388f9794753bda  self.abc
b8e5b7a6cf1454882bbc4e03a774d5e2b0a3d913d53505359e7364c3800f1f68  throwing.abc
f5deb7625c27493f4b4b83539487f1adf071dce5517b06b19c12a5f3156e2777  accessors.abc
4f5454a5ee9ab76c0d1f49ac3b66f0caa4d675f8b50b0f4e8f00e1bdede55138  outer_tdz.abc
```

Increment 5: self/outer/branches and constructor_throw publish through sealed
inner-scope and joint creator ports. The other fixtures retain explicit family
or capture gates (notably re-entry through a method still requires its own
inner binding projection). constructor_throw was compiled with the command
above and record-name=class_self_constructor_throw. Its constructor logs once
and throws RangeError during static initialization; public publication cannot
complete. The production test compares engine output with original source in
Node, tests inherited Function.prototype setters, and checks recompilation at
default and O0. Exact bytecode differences and unverified optimized-cleanup
proofs are retained rather than normalized or counted as equality.

New fixture SHA-256 (`constructor_throw.abc`):
`309a479096b06988f6ff06d511e9612b8095cdc56307a86269a4de13308cb377`.


Completed-class continuation fixtures (2026-10-20): `completed` keeps a private
class and exports only its method result; `completed_throw` traces a failure of
that method after static initialization. Both publish and have engine-output
Node differentials. `completed_self` is the requested exported `S.inst` variant;
it retains the precise member-enclosure gate, not a claim that member capture
resolution is finished. `completed_early` exposes the class during initialization
and retains the typed syntax/name-resolution gate. The two later class operand
ports keep the property base and the call receiver as the same evaluated
Reference, with their real uses and exception exits. All four use the compiler
command above with `--record-name=NAME` and `--opt-level=0`.

New ABC SHA-256:

```
713ba294f9827206dde68f3f27b81d5e8b8e74ff51cbd2f4233bb70149da7c0b  completed.abc
dcacfcbc4b5ab54f734e70f378a3e1455fdd4f89d805c920be61a1e2f8465abc  completed_throw.abc
57903f0093944600c9e85c26ea77c114e49cc6e8a3beaba6099097c49285af5b  completed_self.abc
a54ac83e79e2b587f8a8b809aa0da96bcda71e4800d9c1a433438aedc678bd1c  completed_early.abc
```


Member class-inner consumption checkpoint (2026-10-20): `reentry`, `accessors`,
and `completed_self` now publish. `member_nested` includes a forwarding function
and an arrow resolving the same inner class; `member_throwing` invokes a
closure-bearing member from static initialization and throws. Both publish and
have engine-output Node differentials. `copies` and `throwing` still create
closures directly inside the static initializer and assert the precise
`kInitializerFamily` gate (projection10). `outer_tdz` and `completed_early`
retain their existing gates. The earlier chronological checkpoints above are
historical. The new fixtures use the compiler and options above, with record
names `member_nested` / `member_throwing` (without the class_self prefix).

New fixture SHA-256:

```
927accde72dc8d60463b9d3f66829348ba44d185dae277e0e68eddc075e72a78  member_nested.abc
51b8dcdab61b9e0abc2e4cadcae296bf62aedabcf2a26acfc26f857a5690b872  member_throwing.abc
```

Initializer family checkpoint (2026-11-14): `copies` and `throwing` now
publish. `initializer_nested` checks an initializer that creates an arrow
returning a second arrow. The returned arrow compares the native class-inner
binding with the first arrow's captured argument. The exporter output is run
alongside the original in four configurations, including an inherited setter.
Compile with the command above and NAME=`initializer_nested`.

```
6eea2a531292115115c3eca86487922785ab8ed734966e63478996e321a4c00e  initializer_nested.abc
7ac7e72243ebf898956611f763a17e83a56ed4c25c36945d5797056939fa9ad0  initializer_nested.js
```

`initializer_defaults` covers parameter defaults on functions created by
native static fields. One function observes the class binding both in its
default and in its body, and the other observes it only in the default.
The source differential checks arity, callback captures, getter and exception
order, omitted and explicit arguments, and exception identity. Compile with
the same command using `NAME=initializer_defaults`.

```
ce641898762d68a923fa9a5e6afaaddd94388047664e34c3ef9c3e3c54f0385e  initializer_defaults.abc
2d4e4f0590df99547a00e3e1217d415addb19ac3ad8d72ef93c38b47be6b5ad9  initializer_defaults.js
```
