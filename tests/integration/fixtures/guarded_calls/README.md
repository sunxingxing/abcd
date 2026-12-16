# Checked capture call arguments

Independent JS source oracle and real DevEco es2abc fixture, ABC 24.0.0.0.
The engine consumes only `calls.abc`. Paired `calls.js` is used by the Node oracle.

Compiler: `/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc`.
From the repository root:

```sh
/Applications/DevEco-Studio.app/Contents/sdk/default/openharmony/ets/build-tools/ets-loader/bin/ark/build-mac/bin/es2abc \
  --module --merge-abc --opt-level=0 --record-name=calls --source-file=calls.js \
  --output tests/integration/fixtures/guarded_calls/calls.abc \
  tests/integration/fixtures/guarded_calls/calls.js
```

Verified with `abc_semantic calls.abc 420 --instructions`: captured `ldlexvar`
PC 57, named `throw.undefinedifholewithname` PC 59, `callthis3` PC 85.
Both the guard and member call dispatch to handler PC 128. The method has a
user catch and finally; catch reads the local `saved` value loaded before try.

`guarded_calls_cli_test` exports with both contracts and checks the engine's
native member-call syntax. Fourteen Node differential runs cover early TDZ and
initialized reads, callee getter, earlier/later arguments, call throws, callee
replacement and receiver replacement. Five mutations per contract exercise
receiver detachment, repeated getter, removed checked read, argument reordering,
and premature declaration. The IR test additionally rejects duplicated guard
membership, an incorrect success Commit, changed exception mapping, fake
composition roots, multiple consumers and unsupported catch staging.

The exception oracle compares constructors and control/value/log traces, never
message or stack spelling. es2abc lowers native lexical TDZ to the named hole
check; this test does not claim to execute ABC under Node or to compare Ark and
Node error messages.

SHA-256:

```
673e5a4dc94067d1da9ffa31b62d8736d7a9d8180d686c2fc5f3042ebcb508bf  calls.abc
```

`selection.ts` exercises a checked lexical read inside an optional member
call after `await`. The result becomes an argument of another member call.
Its synchronous counterpart exercises a checked-arm repair with another
selection already sealed around the same result. The Node oracle adapts the
lazy declaration to a regular import and checks 19 scenarios per ABC,
including an escaping closure whose capture never initializes, nullish
short-circuiting, receiver identity, and exceptions from both call levels.

Using the same compiler from the repository root:

```sh
for opt in 0 1 2; do
  "$ES2ABC" --module --merge-abc --target-api-version=18 --opt-level="$opt" \
    --record-name=selection --source-file=selection.ts \
    --output="tests/integration/fixtures/guarded_calls/selection-O${opt}.abc" \
    tests/integration/fixtures/guarded_calls/selection.ts
done
```

```text
59f26254f3015454091bf138c13d24d9170d552bd4ffa0a22701e49c2e39d641  selection-O0.abc
7cb88b916dd5d87e154fad2ea60262e23ff1769443d5d3ade413ac6139f4829e  selection-O1.abc
7cb88b916dd5d87e154fad2ea60262e23ff1769443d5d3ade413ac6139f4829e  selection-O2.abc
```

`argument-prefix.js` exercises a discarded checked lexical read between
member lookup and the rest of the argument. The same callback runs before
and after initialization. The Node comparison checks receiver and return
identity, the getter's precedence over TDZ, and that a throw prevents the
remaining argument or invocation from executing.

```sh
for opt in 0 1 2; do
  "$ES2ABC" --module --merge-abc --extension=js --target-api-version=18 --opt-level="$opt" \
    --record-name=argument-prefix --source-file=argument-prefix.js \
    --output="tests/integration/fixtures/guarded_calls/argument-prefix-O${opt}.abc" \
    tests/integration/fixtures/guarded_calls/argument-prefix.js
done
```

```text
7d5ab40972fcee41a09a3d6fc62c4ed70027b9f096413625420c0fc0b77a60ba  argument-prefix-O0.abc
e0a56c10058af885d8adfdd7048bcfe16cbad2d34837ed35da874ae73c42d86b  argument-prefix-O1.abc
e0a56c10058af885d8adfdd7048bcfe16cbad2d34837ed35da874ae73c42d86b  argument-prefix-O2.abc
```
