# Shared normal exits beside abrupt fallbacks

A short-circuit decision shares a try-body arm that completes normally. Its other
arm returns after another decision or a loop. Without a common continuation the
normal arm must remain mutually exclusive with that returning fallback.

The manifest pins the compiler, exact commands and source/ABC hashes for default,
O0, API12 and API12-O0. All four were refused by the frozen pre-fix tool with
ExceptionControlError:kCrossEntry and now emit complete source.

The Node oracle models the decisions independently and checks 1,056 observations
per configuration: guard combinations, both returns, finite loop counts, property
getters, receiver identity, catch routing and exceptions at every observation.
Two source mutants execute the fallback after the shared arm or return too early.
These are source differential tests, not Ark or real application execution.
