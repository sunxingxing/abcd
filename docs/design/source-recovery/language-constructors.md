# Explicit language constructor semantics

**Historical / superseded CLI (2026-10-26).** The selector described below has
been removed. Source recovery defaults to `language_source_v10`;
`--language-source` is its optional alias. The remainder records the original
approved premise and evidence, not current CLI instructions. Pinned runtime
analysis facts remain valid. See [the current contract](language-source.md).

**Engine retirement (increment B, 2026-10-27).** The non-source target
identities and their selector plumbing are removed. Old serialized labels are
rejected with a typed identity error, never reinterpreted as SourceV10. The ten
historical SourceV1–V10 identities retain their IDs and labels. Pinned-runtime
numeric/private-value/call/exception facts remain independent analysis inputs;
constructor/capture/forwarding semantics are shared source premises.

User-approved on 2026-10-06. `--value-source --language-constructors` selects
native language `super` semantics for retained `ValueSuperSpread` operations.
It composes independently with `--language-arithmetic` or `--language-numeric`.
The three serialized profiles are `language_constructors_v1`,
`language_arithmetic_constructors_v1`, and `language_numeric_constructors_v1`.
Each inherits exactly its selected arithmetic premise and V3 host/resource/text
policies. Default V3 and the two existing numeric contracts retain their scopes.

This is an explicit source-equivalence declaration, not an inference that a
parent is always a direct JSFunction and not measured Ark-binary equivalence.
Pinned `RuntimeSuperCallSpread` reads the current parent, checks `IsJSFunction`,
then expands its VM array. Native `super(...iterable)` instead uses language
constructor and iterator rules. Proxy/bound parents, iterable observations and
abrupt completion at that instruction follow the native expression in this
mode. Current parent and `new.target` remain invocation identities; external
mutation is permitted. No trusted lifetime-brand premise is introduced.
Range super and implicit raw-frame forwarding retain their existing protocols.
Apply construction still requires its existing direct-function/private-array
proof; the new flag does not silently remove that independent obligation.

## Common implementation

`ConstructorSemantics` is a typed independent adapter. All six current profile
combinations retain distinct source identities and round-trip through existing
receipt/manifest boundaries. Selectors require the common value-tree route,
reject duplicate/detail/legacy/conflicting numeric forms before file access,
and never fall back to another writer.

`SuperArguments` contains an owned `ArgumentRange` or `SpreadArguments` child.
The same expression forest, iterative child/structure walk, operand checker,
function ABI, origins and printer handle both. The spread child is the original
array operand, not an invented rest parameter or a single argument. Constructor
identity stays VM-only; it cannot become an emitted source variable. The fresh
checker invokes the existing sparse `BuildDerivedValueStates` once for the same
original FileFunction/work graph, proving identity through copies, cells and
phis. Original class context, initialization/guards/captures and complete body
preparation remain owned by the existing derived projection and family pipeline.
There is no opcode sequence, PC/register layout, sample/name dispatch, producer
list or second body writer.

Existing effect/exception scheduling retains argument producer order through
native argument evaluation. Independent Node probes confirm that both range
and spread super obtain the current parent after argument evaluation; there is
no additional before-argument lookup snapshot/admission condition. Constructor
identity and receiver initialization remain distinct obligations.

The added scans and child processing are O(operations + uses). Constructor
identity reuses the existing bounded sparse solver and local SSA; its dimensions
and provenance are described in implicit-constructors.md. There is no per-variable
graph walk, new dependency or license. Memory/RSS benchmarks remain paused.

## Evidence and remaining boundaries

`language_constructors_test` decodes all three supported dynamic profiles,
three independent constructor/numeric combinations, rest and ordinary array
inputs, copies, block splitting and 200/201/402 scaling. All 198 positive trees must be
complete and pass fresh tree semantics/instruction origins. Old contracts,
missing owner input, foreign constructor and stale contract are refused. Getter
operands and their original effects use the unchanged common evaluation plan.

`language_constructors_paired_test` finishes all ten ABC-only record generations
before opening paired TypeScript. It compares constructor argument identities,
current Proxy/bound/arrow parents, alternate newTarget, returned objects,
ordinary field descriptors and original exceptions across 2,450 paired cases.
LocalStorage is an explicit
minimal test host, not a platform implementation. Independent explicit native
super cases check iterator getters/calls/next failures and replacement values;
120 such cases are separate from paired implicit-constructor equivalence.
All three argument/field mutations are detected.

These checks do not certify inherited field setters, iterator contamination
against a paired implicit constructor, all record methods or HarmonyOS behavior.
The explicit spread representation and receiver snapshots may still need source
style/implicit-constructor/field integration. Artifact source-completeness is not
whole-record acceptance and does not complete the phase-one Goal.

Provenance: pinned OH7 ets_runtime commit
`f04900cf951c66c2ea18b2bab5b591d5336c34b9`,
`runtime_stubs-inl.h::RuntimeSuperCallSpread` / `RuntimeSuperCall`, plus existing
language native-super rules and independent Node evaluation-order probes.
Current verification and fixed-five output evidence are recorded in status.md.


## Whole-record continuation (2026-10-06)

`push_ability_record_source_test` uses the explicit constructor selector for
ABC-only complete PushMessageAbility generation. It independently exercises
322 lifecycle and 1,860 delivery scenarios, including original constructor
argument identity, four registration kinds, cross-instance lexical receivers,
module replacement during argument evaluation, original exceptions and native
Promise settlement order. Three valid-JS mutations are detected. Eight further
scenarios link the actual recovered Ability and VoipCallService ESM records,
control concurrent resource requests, and compare raw/pixel/incoming rejection,
static state, async listener and close behavior against the paired module graph.
The test captures the actual async operation started by void `close`, then
awaits it; it never replaces that operation's body with a reference function.

The original default-mode partial-registration test remains registered with its
original restricted scope. Host doubles implement observable platform boundaries
only; these tests are neither HarmonyOS deployment nor fixed-Ark equivalence.
The CLI's executable flag is unchanged. Current evidence and fixture corrections
are recorded in status.md; stage-one whole-corpus acceptance remains open.

`backup_records_source_test` independently generates the three complete backup
Ability records before opening paired TypeScript. It constructs actual instances
and calls both original async methods, including module initialization and the
push record's Promise await expressions. The 1,224 constructor cases cover
dynamic parents, parameter identities, original exceptions, foreign new.target,
prototype-getter failures and fallback in two new.target realms. The 4,068 method
cases compare live import/callee replacement, JSON serialization, intrinsic async
promises, nested thenables, arbitrary rejection identities and concurrent
microtask ordering. Thirteen valid-JS mutations are detected. Native class,
constructor, async method, import/export and initializer representation is
accepted with conservative mutable bindings and local await temporaries.

The prior default-mode partial backup test remains independent. These controlled
whole-record checks use ordinary constructor iterators; they do not expand
paired implicit-constructor equivalence to contaminated iterators, recover type
or const metadata, or certify HarmonyOS/platform execution. Production selectors
and rules are unchanged; current regression evidence is recorded in status.md.

## 分支中的显式 `super`（2026-11-29）

外部动态样本 `f0927` 的 record `21712` 在派生构造器 `22647` 上报
`DerivedProjectionError::kProtocol`。原始 PC 35 和 PC 52 位于互斥分支，
分别执行 `SUPERCALLSPREAD` 和零参数 `SUPERCALLTHISRANGE`，汇合后返回
同一调用的已初始化接收者。另一个成员调用失败在独立 record 内。

固定 SDK 的 12.0.6.0 profile 上，O0/O2 均能恢复两个 range 分支和单次
spread。混合分支、对调 spread 的分支，以及两个 spread 分支均触发相同拒绝。
根因是普通投影的单 spread 证明只保留一个调用点。多调用点现在直接
借用原始语义方法的 CFG 和指令，并沿用多 range 已有的接收者、待提交构造
和 Phi 方程校验。该校验已有一份观察槽 SSA，用于表达原始寄存器 SSA 中
没有的接收者绑定和待提交构造。spread 的显式构造器和所有相关调用的
隐式 `new.target` 必须等于当前调用帧入口值。投影独立核对 spread 的两个
源操作数，再由原构造和绑定事件验证参数顺序以及抛出前后的状态。

原有单 spread 与只用 range 的成功路径保持原协议。共享绑定点的低层变体
覆盖混合与双 spread，替换当前构造器或 `new.target` 均被拒绝。
`tests/fixtures/isa/explicit_super_branches/` 的独立 O0/O2 夹具检查两个
分支上的参数、空值和非迭代输入、自定义迭代器及原异常传播，并核对不同
`new.target` 的实例原型。夹具在修复后共通过 72 项 Node 对照。

`f0927` 的 39 份既有完整源码逐字节一致。构造器通过后，原 record
`21712` 继续拒绝于方法 `22729` 的 PC 60。该方法在 PC 19 读取外层成员，
在空值选择后于 PC 49、53 读取并调用内层成员，再调用外层成员。
独立 O2 夹具 `owner.binding.setValue((input.value ?? 0).toString())` 在同一
PC 报相同的调用引用拒绝。它的 O0 编译、同步版本、直接传递选值和提前
求值的版本均成功。仍需定位内层引用与外层参数的证明交接。诊断在
`artifacts/decompile/derived-branches/`。

## 单次 spread 与提前返回（语料回路 第 1 轮 C04）

`f0793/17599` 的构造器 `17792` 首次失败于
`DerivedConstructorError::kReturn`。调用 `super(...values)` 的路径保存
新实例，另一条路径直接使用已保存的实例。原始 catch-all 仅重抛，已有的
透明异常区校验将它移出普通路径。两条返回路径在字节码里可以共用一个
返回指令，单点支配检查仍只看见有分支绕过了 `super`。

调用点仍由原始指令确定。单次 spread 的紧凑证明无法覆盖返回时，使用
`ProveExplicitConstructorProtocol`，借用已有的语义方法及 CFG。在它原有
的接收者、待提交构造和 Phi 分析里，已初始化路径保留原接收者，未初始化
路径需要证明返回值排除了 `undefined`，或保留实际抛错的接收者检查。
构造器和 `new.target` 仍须来自当前调用帧，投影仍要核对工作图的两个 spread
操作数。只有 `kReturn` 触发这一证明，原来成功的单次 spread 继续使用紧凑
路径。全量切换试验导致 `big.abc` 66 份源码无法输出、1,441 份文本变化，
也破坏了成对样本的旧守卫覆盖，说明两种路径的适用边界需要保留。

O0/O2 独立夹具在原构建均拒绝，修复后均完整。共 98 项 Node 对照包括
闭包缓存多次构造、正常 spread、提前返回对象、原始值产生的 `TypeError`、
未初始化时无值返回产生的 `ReferenceError`，以及迭代异常和 `new.target`。
四个代表文件全量加 `f1572` 的 40 条定向记录，共有 20 条 C04 记录恢复，
215 份既有完整源码逐字节一致。新恢复源码通过仓库语法检查。

余下 `f1572` 15 条仍拒绝。其中 12 条使用单 range，3 条使用单 spread。
同一输入的独立原始协议探针在显式构造器证明处均返回 `kGuard`，后续
需要定位具体失效的检查。此前已经越过构造器的 `f0927/21712` 仍在
`22729` 的调用引用拒绝。带实际处理效果的 catch、当前 C08 操作数拒绝及
全量 C04 恢复率仍待复验。定向数据位于 `artifacts/build/corpus-c04/`。

## 词法槽保存派生接收者（语料回路 第 1 轮 C04）

`f1572` 的两个代表方法 `5042495` 和 `7682760` 分别在 PC 77 和 49
拒绝第一次接收者检查。词法槽在进入构造器时保存接收者，`super` 后在成功
绑定时换成构造结果。守卫原来只沿寄存器复制和 Phi 追踪，因此会把实际的槽
读取当成无关值。上游局部 SSA 本来可以提供槽值，但它用缺少调用帧的入口
重复提升 `getunmappedargs`，提前退出。

局部 SSA 复用同一所有者已验证的语义指令和环境绑定。派生投影生成一份局部
SSA，原始守卫与工作图分别消费同一份读写事实。原始守卫继续使用已有的接收者
方程和路径求解。槽的 SSA 读通过受保护的定义追溯到实际写入操作的输入，
Phi 按同一 CFG 的前驱边匹配。闭包写入证明和局部槽保护仍是必要条件。
原始指令、词法地址、工作图操作数和效果的对应关系仍由原工作图检查负责。

构造结果到绑定检查之间允许经过已证明的非抛出局部读取。分支写入其它值、
绑定前的写入，以及缺少闭包写入证明的探针仍拒绝。原有普通、分阶段和
异常处理证明继续分别处理各自拥有的输入。仍需要实际处理捕获异常的路径、
循环词法分配和跨调用可写槽的独立证据，再扩展相同机制。

15 条原始接收者协议均通过。同一批快手记录新增 11 条完整源码，剩余
`5041082`、`9160024`、`11249592`、`18637830` 进入求值后因
`CallReferenceError::kNotInline` 和 `TemporaryReason::kEffectSnapshot`
拒绝。四条调用的最后一个实参都来自带初始化守卫的接收者属性读取。调用侧
需要分别核对被调属性读取、接收者检查、实参 getter 与最终调用的顺序。
五个抽查输入的 235 份既有完整源码逐字节一致，新增源码通过语法检查。
O0/O2 独立夹具的 44 项新增行为对照覆盖 range/spread、闭包保留的实例身份、
参数快照、提前返回、未初始化抛错和外部 `new.target`。定向数据位于
`artifacts/build/corpus-c04-guard/`。
