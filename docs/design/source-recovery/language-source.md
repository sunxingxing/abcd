# 源语言契约：LanguageSourceV1–V10

2026-10-26：源码恢复只以 `language_source_v10` 为目标。省略语言选项与
`--language-source` 完全等价；制品和 receipt 仍发布精确版本名。
`--language-arithmetic`、`--language-numeric`、`--language-constructors`
已移除，任何组合/顺序均在文件访问前报 typed usage error。此变更选择既有 V10，
不新增语言前提；底层 pinned-runtime 分析事实保持原义。历史 Source V1–V10
身份与前提谓词保留，旧 receipt 不会被静默升级。

2026-10-27（增量 B）：引擎删除八个非 Source 契约和 `WithLanguageConstructors`。
V1–V10 保留原始数值 ID 8–17 和精确标签；写入、解析与身份验证共用显式 typed registry，
不再按连续整数强转。退休标签返回 typed identity refusal，不升级为 V10。
各 Source 版本一致的构造器、捕获 TDZ、rest/spread、lazy import、array spread、callable text
策略分支已消除，实际所有权、初始化、作用顺序与异常证明继续独立验证。
显式 host realm binding 以 `RealmBindingOrigin` 保留来源及 `explicit_host`/`stable_global_this`
序列化标签；`ResourceFailureScope::kObservable` 与原始 pinned-runtime 分析模式继续保留。

当前 CLI 选择 `kSourceContract = kLanguageSourceV10`。`abc_structure --value-source`
与 `abc_structure --value-source --language-source` 使用同一恢复路径；
`abc_semantic --function-source/--record-source` 同样默认 V10。类成员或创建函数的
独立输入无法完成相应准备时，方法入口也可使用所属记录的完整源码。此时结果包含
`source_form="record"`、`requested_method` 和该实体相对于整份源码的
`method_positions`。只有完整记录且目标方法具有实际输出范围时才返回成功。

已证明的普通计算类键可以使用 `.ets` 目标保留 Ark 的求值时序。动态继承检查或
静态键名冲突可能与普通 JavaScript 引擎的观察顺序不同。使用既有的 Ark 出口要求，
由 pinned 动态前端重编保持原顺序。普通 JS 足以表达时继续使用可移植类语法。
[证明及验证范围](shape-restrictions-audit.md#2026-12-04-ark-计算类键时序)。

下面保留各版本获批时的语义与证据；其中旧默认、opt-in 和旧命令组合仅为历史记录。
修改默认不重解释历史版本，不把旧数值/构造器合同的 oracle 证据改标为 V10。

**用户批准：2026-10-13**（会话中逐项列出影响面后，用户批准了全部四项）。代码中每项前提都有
各自的谓词，不得直接比较枚举值。新增或改变任何一项都需要新版本，并再次获得批准。

| 前提 | 谓词 | 影响（探索集，2026-10-13） | 状态 |
|---|---|---|---|
| 捕获访问（读取与写入）按源语言 TDZ 解释 | 所有 Source 版本共用 TDZ 前提 | 诊断涉及 24 个 record（不是当前新增完成数） | 无自身 handler 的访问及 Round A 转发已实现；Round B 待做 |
| 原帧转发显式投影为 rest/spread；实例属性赋值保持 `[[Set]]` | 所有 Source 版本共用 rest/spread 前提 | 16 个 record（`DerivedProjectionError`） | normal 路径显式 rest/spread 投影已实现；验证见 §2 |
| 惰性导入输出 ArkTS `import lazy`，保持首次访问初始化与 live binding | 所有 Source 版本共用 ArkTS lazy 前提 | 12 个 record（既有诊断，非新增完成数） | normal/phased 受保护读取已实现，见 §3 |
| 数组展开 `starrayspread` 按源语言 `[...x]` 输出 | 所有 Source 版本共用 iterator spread 前提 | 8 个 record（历史诊断） | Round 33 私有构造投影；验收见 §4 |

## 1. 捕获访问的源语言 TDZ（CaptureReads）

**范围变更（同日，经用户批准）。** 最初只批准了“读取”。Codex 第二十五轮（R2）指出，当时的实现
把写入也放宽了。改为只放宽读取后，实测语料收益为 0：这类页面里的提升函数都同时写入之后才声明的
绑定，例如 setter 中的 `globalLogUpdate = f`。用户随后批准把前提扩展到写入，差异同属提前调用一类：
声明执行之前调用 setter，运行时写入成功（随后被声明初始化覆盖），源码则抛 `ReferenceError`。

**现象。** 模块入口（以及函数体）会提前创建顶层函数声明：先执行 `definefunc`，再执行
`stlexvar`。这些函数读取一个之后才首次赋值的 `let`/`const` 绑定。es2panda 按**源码中的先后顺序**
判断是否需要 TDZ 检查：引用在声明之后出现时，就不生成 `throw.undefinedifholewithname`。因此子函数
里是一次不带守卫的捕获读取（Language 域）。而在函数对象创建与首次 store 之间，可能夹着用户调用，
固定运行时契约无法证明读取一定发生在初始化之后，于是父函数的 `Rebase` 报
`ScopeError::kInitialization`。

**前提。** 捕获读取或赋值按源程序中对该绑定的标识符访问解释。在**该次动态绑定的初始化完成之前**
执行捕获读取或赋值，输出遵守原生 TDZ：运行时可能读到 hole 或写入成功，输出则抛 `ReferenceError`。
已批准的差异包括同步异常、async 拒绝，以及 generator 恢复执行时的异常；不把某个静态 store 的存在
当作所有激活都已初始化的证据，也不承诺保留运行时的 hole 值或提前写入行为。

**实现。** 子函数侧为每个满足条件的访问记录义务 `CaptureDomain::kSourceAccess`：没有 hole 检查
的 load，或任意 store。当前实现以方法没有自身 handler 为保守条件（Codex 第二十五轮 R1）：
normal 路径要求 `body.tries.empty()`；phased 路径在 async/generator 规范化之后检查同一条件。
这样，提前访问引发的 TDZ 抛出只会离开子函数；父函数中对它的调用本来就按“可能抛出”建模，
所以不需要为这次访问新增子函数内部的 catch 快照。读取的值仍是 Language 值。规范化后没有 handler 的
phased 子函数也可记录 `kSourceAccess`；仍有 handler 的方法保持 `kLanguage`，包括其中不在 try 范围内的
访问。这是尚未实现逐访问异常投影的限制，并非语言不变量。父函数一侧：
- `NormalScopeFacts::Rebase` 在该前提下，对 `kSourceAccess` 需求采用与 Guarded 相同的延迟声明规则：
  跨块时，使用共享初始化索引识别覆盖该绑定所有写入的首次 store，并证明环境分配支配闭包创建和
  首次 store。owner 须证明源码保留相同的动态作用域和分配次数，并在首次 store 处声明绑定。
- `capture_cells.cc` 的 `Deferred()` 在该前提下接受 `kSourceAccess` 绑定。其余延迟机制（`CaptureBinding.deferred`、
  `VerifyDeferredCells`、树中声明位置的独立验证）原样复用，见 `guarded-captures.md`。
- 父 cell 在创建时已有 store（例如 `var` 先存入 `undefined`）的情形不受影响。异常路径的
  `ExceptionScopeFacts` 把 `kSourceAccess` 按 Language 处理，保持严格。
- 路由回执的契约名称使用显式 typed registry，保证每个能写出的 Source 契约都能读回
  （Codex 第二十五轮 R3）；`source_route_test` 对所有注册身份做往返验证，并检查退休 ID/标签拒绝。

**2026-10-21：有原始守卫的写入。** 上述“有 handler 则保持 Language”的实现限制有一项
逐访问例外：`guarded_stores` 独立重建并验证同一 incoming environment/slot 的 Hole 守卫与
store，绑定原始 RHS 的 UseId/ValueId、成功 Commit 支配关系、无可观察事件/重置的区间，以及
相同的原始 catch 目的地。只有这些已验证的 store 可在现有 SourceTdz 契约下记录 SourceAccess；
其他写入仍以 Language 加强整个家族需求。输出保留原始守卫的标识符读取，再执行原生赋值，声明
仍在原始首次初始化点。原生 PutValue 增加的 TDZ 检查在该区间内不能新失败，故没有新增的
handler 异常快照，也没有新的用户前提或契约版本。详见
[guarded-call-references.md](guarded-call-references.md#guarded-captured-putvalue-2026-10-21)。

**Round A：家族转发。** `JoinCaptureRequirement` 统一合并自身访问、后代和签名 entry 需求：
Guarded < SourceAccess < Language。Defined 是附加的严格义务，不能降为 Language 或 TDZ；不能表达其
加强关系的 owner 返回类型化拒绝。normal 与 phased 中间函数都使用已验证 working environment 的
`FindDemandCell` 映射，映射失败返回 `CaptureCellError::kCell`，不丢掉后代需求。entry 需求保持 Language；
零自身访问也转发完整义务。`CaptureStorage.uses` 是家族义务，原始逐指令访问证明不变。
Owner 只允许原样保留、Guarded→SourceAccess/Language、SourceAccess→Language。
汇总使用每 cell 一项的预先计费表和二分查找，沿家族反向 preorder 单次传播，不做每变量图遍历。

**测试。** `language_source_cli_test` 保留 `hoisted` 与 `earlywrite` 的 Node 源码差分（后者源码与输出
都抛 `ReferenceError`）。旧 `tryread` 停在 `PhasedMethodError::kImport`，不能证明 handler 门禁，已由
`family_cells_test` 替换：成功导入的 phased 孙函数在自身 handler 下读/写同一 cell，义务仍是 Language，
跨无 handler 的 phased 中间函数转发后，normal 父函数必须以
`CaptureCellError::kInput > CaptureError::kScope > ScopeError::kInitialization` 拒绝延迟声明。
单测还覆盖格组合、原始证明保留、纯转发、多创建点、签名 entry 及预算边界。
`language_source_corpus_test`（仅当探索样本存在时注册）按 cc 审查后采纳的实测结果断言：旧 flags 下
五页均以 `CaptureCellError=3 > CaptureError=1 > ScopeError=3` 拒绝；`--language-source` 下四页 complete，
仅 `InputDeviceRoutingSwitching` 保持相同原因链的拒绝。逐页预期为：

| 页面 | numeric + constructors | language-source |
|---|---|---|
| FindAndListenAudioInputDevice | 指定 ScopeError 链拒绝 | complete |
| FindAndListenAudioOutputDevice | 指定 ScopeError 链拒绝 | complete |
| InputDeviceRoutingSwitching | 指定 ScopeError 链拒绝 | 指定 ScopeError 链拒绝 |
| ListenDeviceByAudioSession | 指定 ScopeError 链拒绝 | complete |
| OutputDeviceChangePause | 指定 ScopeError 链拒绝 | complete |

async method 16458 属于 `InputDeviceRoutingSwitching`（record 14751）；规范化后仍有一个用户 try，
捕获需求仍为 Language，属于 Round B 的范围。本次重新导出确认，`--language-source` 下实际原因链是
`CaptureCellError::kInput (3) > CaptureError::kScope (1) > ScopeError::kInitialization (3)`，
回执为 `unproved/tree_stage`、pc 43。其余四页的变化来自本轮修复：phased 中间函数的纯转发 Guarded 需求原先因为未映射
而默认成为 Language，现在保留 Guarded。以 record 5467 的 method 6319 为例，后代对 slot 3 的
Guarded 需求得以转发，方法自身无 handler 的访问保持 SourceAccess。没有放宽用户 handler 门禁。
在 `/private/tmp` 中仅回退两项转发规则的诊断二进制重新得到五页全拒绝；生产文件未因诊断而改写。

**本轮验证（2026-10-13，未提交）。** `cmake --build build/regression -j 6 -- -k` 成功；新增
`family_cells_test` 1/1、固定集 `ctest --preset source-regression` 65/65。首轮指定六项定向测试 5/6，
当时唯一失败为 corpus 的旧预期，本次已按 cc 确认的四页 complete、一页拒绝修正。
补充复测 `ctest --test-dir build/regression -R '^language_source_(cli|corpus)_test$' --output-on-failure`
为 2/2 通过。
单独恢复“跳过 phased 映射”或“丢失 Guarded→SourceAccess 加强”
的临时变异均被新单测检出。没有运行全语料、全套测试或 RSS 基准；complete 是导出回执，不能代替
真实页面的平台执行差分。

**Round B 待做。** 在异常 CFG、SSA 和 catch 快照之前，将契约引入的捕获 TDZ 检查投影为类型化
可抛出事件，再让表达式/树/phase 组合的异常验证消费该证据。实现后才放宽仍有用户 handler 的访问，
再把尚被拒绝页面的 `--language-source` 预期翻转为 complete。Round A 不增加异常事件、不改 catch
快照或 finally/async/generator 的异常语义，也不扩展已有延迟声明的结构准入。

## 2. 原帧转发的显式构造器投影

**前提（用户批准：2026-10-13）。** 在经证明保持本次调用参数列表、构造器身份和
new.target 的派生构造器中，允许用私有 rest 参数及原生 `super(...rest)` 表示
invocation-frame forwarding。新增数组迭代过程引起的可观察差异属于批准范围；
其余正文仍须保持求值顺序、异常、receiver 和完成语义。实例属性赋值保留 `[[Set]]`。
不能改为原生类字段声明的 `[[DefineOwnProperty]]`：父类可能有 setter 或只读属性。
rest 数组分配的资源耗尽差异沿用本契约已有的资源前提，不增加其他可观察差异。

**实现边界。** 所有保留的 Source 版本共用 native-super 和 rest/spread 前提；
增量 B 删除已恒定的选择器。纯转发且已接受的隐式构造器保持原输出。显式投影依次通过
共同帧/协议证明、物理参数与源码 rest 签名分离、树构建、独立复验及普通语法打印。
第一增量不支持构造器自身 handler、arguments/new.target 的正文观察、需保留的形参或
默认参数、动态重复转发，以及未转发的正常返回。前后语句通过通用效果、CFG/SSA 和
树对应检查，不按字段名、opcode 序列或块形状准入。这里的 handler 指既有透明重抛规范化之后
仍保留的 handler；本轮不扩展重抛擦除。转发前后可保留普通语句、互斥路径上的转发，以及不经过
转发的循环；每条正常返回路径须恰好成功转发一次并返回该 receiver。异常退出不需要到达转发。
暂时改写再恢复物理参数/new.target 槽仍保守拒绝，属于首版帧保存证明的覆盖限制。

**实现。** `constructor_forwarding` 在原始寄存器 SSA 上传播入口身份与参数/new.target 观察位；
在 normal CFG 上传播 Before/After/Mixed 与帧改写位。单个状态有常数次增长，稀疏工作队列与
邻接表预先计费；不按参数逐个遍历 CFG。活跃工作图的转发操作、构造器身份、receiver guard、
返回与原始指令对应均重新检查。拒绝原因在 `DerivedProjectionError` 中分别记录 contract、frame、
frame changed、handlers、arguments、new.target、parameters、repeated、missing、return。

`ParameterForm::kInvocationRest` 与 `InvocationRestBinding` 将物理参数布局同源码签名分开：
原始 `ArgumentWindow`、extra_arguments 和 SSA 不改，不伪造 `ValueRestArguments`。源码只合成
一个由常规分配器命名的私有 rest 绑定；`SuperCallExpr` 仍保留 `kInvocationFrame` 来源，
其唯一新增实参是该绑定的 spread。`tree_operands` 重新计算投影，`tree_structure` 校验契约与
形状，`function_abi` 禁止原参数残留观察、rest 写入/逃逸和额外引用。字段写入仍走现有
`ValueNamedWrite`→`AssignmentExpr` 的 [[Set]] 对应。打印器只输出已经验证的普通语法。

**分相输入。** `SuperForward`、显式范围调用与显式 spread 共用分相接收者传播。
成功 Commit 建立接收者，异常边保留原状态。转发独立需要现有的物理实参窗口和
原调用构造器。普通和分相输入使用同一份 SSA 入口身份与槽改写分析；分相适配器
在 Before 查询读值，在 Commit 传播物理槽改写，并复用现有控制边。只有受证明
保护的调用才能消费源码 rest。`CallableEntry` 的纯传输在既有别名分析中消解，
生成源码的真实读取仍需要可见的绑定。读入阶段保留真实转发的物理签名，后续
由转发证明与 ABI 审核确认源码签名。`length` 与物理槽数的差异不再触发该路线的
默认形参重建。Sendable 读取、分相异常和字段写入继续使用各自的既有证明。

**测试。** `source_route_test` 穷尽全部契约。`binding_plan_test` 覆盖 0/1/200/201/4096 个物理槽
对应一个源码 rest 绑定及残留参数观察拒绝。`constructor_forwarding_test` 用提交的 es2abc fixture
解析真实类 owner，并先断言一项 SuperForward 和两项 [[Set]]；再构造协议、寄存器复制、块拆分、
互斥转发和循环变体，覆盖各项拒绝、伪造 proof/AST/owner、精确预算及 200/201/400/800 规模。
`constructor_forwarding_cli_test` 对 `fields.abc` 运行 480 个 Node 差分场景及六种变异检测，
旧的六种 CLI flags 组合保持拒绝；纯转发 `pure.abc` 的新旧输出逐字相同。fixture 来源、生成命令、
哈希和测试范围见 [README](../../../tests/integration/fixtures/constructor_forwarding/README.md)。
Node oracle 明确使用赋值而非原生类字段，不声称进行了 Ark VM 差分或平台验收。
探索集比较由 cc 执行；本轮不运行全语料或留出集，不推断新增 record 数量。

**Round 29 验证（2026-10-13，工作区未提交）。** 按 D1→D7 顺序推进，每阶段构建并运行相关测试。
最终 `cmake --build build/regression -j 6 -- -k` 成功；定向命令
`ctest --test-dir build/regression -R 'constructor|derived_projection|source_route_test|language_source_cli_test|binding_plan_test' --output-on-failure`
串行 19/19；固定集 `ctest --preset source-regression` 65/65。两个新增测试已包含在定向清单中，
单独运行也为 2/2。D6 的打印单测首次未提供全局对象读取所需的输出作用域，补齐测试的
`GlobalScope` 后通过，没有放宽生产门禁。未运行全语料、RSS、留出集或探索集；
旧 flags 的 467/620 和 `--language-source` 的不回退对照仍由 cc 完成。

## 3. 惰性导入（Round 31 用户裁决）

输出 ArkTS `import lazy`，不投影成普通静态 import。保持首次访问时初始化依赖、
模块请求顺序及 live binding；读取仍可能执行模块代码并抛出，不假设已初始化。
默认及其他契约不开放此源码准入，sendable 变体不在范围内。
Node 测试机械删除 `lazy` 后只能验证值与 live binding，不能证明惰性初始化时机。

**Round 31 实现。** `RecordModuleContext` 读取 request-phase 表，按请求索引记录 eager/lazy，
并校验数量和读取边界；缺表按锁定运行时的 eager 默认处理。imm8 和 wide lazy load 共用
`ModuleLoading::kLazy`，保留执行模块代码、读写堆和异常效果。异常路径先执行 Before，成功后
才提交累加器；不把 lazy 标成 initialized，也不因模块绑定已知而擦除它的效果。
normal/phased 的 guard 对应、slot→request→binding、加载方式及契约在绑定和树验证中复验。
没有受保护读取证明的 lazy load 仍拒绝。共享或 TLA owner、namespace lazy、lazy re-export
及无绑定 lazy 请求是首版输出覆盖限制；sendable 指令继续拒绝。

声明按原请求顺序输出 `import lazy`，读取使用 live 标识符。带 lazy 请求的 SourceV1 record
源码使用 `.ets`，manifest 增加 `source_language: "arkts"`；普通 record 保持 `.mjs`，结构
record.json 的格式不变。该标记不表示 Node 可执行。请求表畸形保留 `ModuleError::kRequestPhases`，
契约、绑定、读取证明、模块种类分别保留类型化原因，phased 的模块失败也保留叶子原因。

**测试。** `module_info_test`、`module_load_test`、`module_reads_test` 和 `lazy_module_test`
覆盖 phase 表边界、imm8/wide、效果及成功提交、normal/phased/handler、200/201/400/800 规模，
以及加载方式伪造、guard 删除、树标签伪造。`lazy_import_cli_test` 验证真实 es2abc 输出、
旧契约拒绝、元数据变异和 live binding 差分。来源、命令、哈希及 Node oracle 的局限见
[fixture README](../../../tests/integration/fixtures/lazy_import/README.md)。

**Round 31 验证（2026-10-13，工作区未提交）。** 各阶段相关单测先行通过；最终
`cmake --build build/regression -j 6 -- -k` 成功，
`ctest --test-dir build/regression -R 'module|language_source|source_route|lazy_' --output-on-failure -j 1`
为 51/51，`ctest --preset source-regression -j 1 --output-on-failure` 为 65/65。
新增元数据变异最初发现 phased 模块错误折叠，保留 `PhasedModuleFailure` 叶子原因后通过，
没有降低原因链断言。未运行探索集、留出集、全套测试或 RSS 基准；语料对照由 cc 执行。

## 4. 数组展开（LanguageSourceV1，Round 33–34）

用户批准输出标准 `[...x]`，并接受锁定运行时与标准展开的全部已列差异：数组
`.values`/直接迭代器到 `Symbol.iterator`、每步读取 next 到保存 next 方法、迭代结果
自有且可枚举的 value 描述符复制到普通取值、字符串专用遍历及 [[Set]] 到标准
迭代和自有数据属性定义，以及迭代期间 length 变化的行为。包括这些差异引起的
getter/setter 调用与异常。该前提不授权把任意已有数组修改改为新数组，或丢弃
可观察索引结果；仅 所有 Source 版本共用 iterator spread 前提 开放源码投影。

**cursor 范围裁决（2026-10-13，Round 33）。** 锁定 ets_runtime
`RuntimeStArraySpread` 通用迭代分支使用 `int tmp = indexHandle->GetInt(); tmp + 1`
推进（`runtime_stubs-inl.h:600–601`）。cc 转达的裁决：超过 2^31 个元素的构造会先遇到
内存资源耗尽，属于 V2 起 `ResourceFailures() == kExcluded` 的既有排除范围。
本实现据此不另证 iterable 的整数上界；它不是一份证明 C++ 有符号溢出按模回绕的结论。
构造中的已知覆盖、倒退、错误起点或独立可见 cursor 仍拒绝。

**D5。** 原始 `ArraySpread` / `ValueArraySpread` 的三个输入为 destination、index、source；
正常结果为下一写入 cursor，抛出前可有部分堆写入，异常 SSA 仅在成功 Commit 定义结果。
空迭代返回原 index，结果域由 index 的域与 Number 合并；未知 index 不被伪造为 Number。
新增 `ComputedOwnWrite` 适配混排元素的普通/wide `stownbyvalue`，保留原始效果与 acc。

`LiteralPlan::arrays` 保存类型化步骤：元素、spread、私有 length 读取、cursor 推进。
`array_initialization` 使用公共 SSA copy/phi identity、支配可用性和 all-path effect order，
一次建立 allocation/use/cursor 索引；执行锚点证明每个步骤与本次 allocation 的次数和次序。
cursor 表达式是“某个 spread 的正常结果加固定元素数”，length 只在同一私有目标上重建
当前 cursor。没有相邻 opcode、固定寄存器或同块准入。常量池密集前缀单独复核。
全部候选缓冲在分配前计费；复杂度为公共分析成本加线性索引/步骤检查，至多 O(n log n)，
n 包含图、uses 和输出前缀元素。资源计费不是实测 RSS 证明。

**D6。** 新增 `ArrayExpr` 和带原始 origin 的 `ArrayElement`（Value / Spread / Elision）。
当前构造器发射 Value / Spread，不把未证明的空位伪装成 undefined。未被展开构造
作为晚求值实参纳入的普通数组沿用原有表示。spread 在 recovery flow 中有自己的有序、可抛出 action，
不等同于 iterable 子表达式。cursor 计算由验证后的投影消去，并保留零宽来源边界。
独立 evaluation/tree 检查重算图证明和常量证据，检查输入、精确元素序列、origin、
原始作用域及 catch；phased 融合不能单独吸收这些初始化成员。

**Round 34：allocation 之后的 RHS。** 构造证明复用 `DescribeEvaluation` 的 eager
表达式能力、公共 copy/phi identity 与 `BuildEffectOrder` 的全路径顺序事实。
每个晚求值节点记录唯一的语法 consumer；module read 的既有 guard 证明保留为同一读取
的第二个事件。一次 use census 排除共享、逃逸和 catch/phi 观察；显式 receiver 经现有
成员引用身份检查，不作为第二次求值。迭代式后序遍历按源码操作数顺序逐一对照原图
must-reach 前驱/后继：前一元素提交 → RHS 全部事件 → 本元素提交。纯 RHS 节点也有执行
锚点。无归属效果、遗漏、重复或重排均不能穿过此方程，没有新增块形状/相邻指令准入。

晚 RHS 使用既有 `kNestedLiteral` 与 Kahn 构建队列；字面量打印器没有新语义判断。
独立数组验证器重算归属和事件方程；树操作数验证核对原始 use，tree flow 核对实际
catch 作用域，recovery flow 保留调用/getter/spread 各自的动作。后续 phased 融合不能
重新吸收数组成员或已登记的 RHS 边。phased 死拷贝仅在公共 liveness 验证通过后才不算
独立观察；catch 可见的拷贝不能这样消除。

有展开的数组可包含无展开的内层数组。先建立 fresh allocation 到元素定义的索引，
再由晚实参工作队列纳入其构造。自身元素写入是初始化成员，其他活用法继续进入
共享和逃逸普查。内层沿用同一连续 cursor、执行顺序和 catch 验证。孤立的普通数组
不进入这个构造计划。合成成本在原有排序外增加一次线性索引与遍历，不逐层重查全图。

**本增量边界。** 已有目标、提前逃逸、handler 观察部分数组、独立使用 cursor、
无法证明的写入/执行次序、错误 cursor 均拒绝。尚不能作为唯一 eager 子树组合的
选择/悬挂协议、共享 RHS，以及需 catch staging 的组合继续拒绝；不把这些实现缺口
描述成语言限制。错误枚举保留原有数值，新增 `kOperand`（10）、`kSharedOperand`（11）、
`kCatchStaging`（12）；`kOrder` 仍表示全路径事件顺序不成立，`kCatch` 表示抛出点
dispatch 不一致。最终树还独立复验实际 catch 作用域。

**D7 测试。** `array_initialization_test` 覆盖构造/树验证、copy、逐操作拆块、
200/201/400/800、目标/cursor/步骤/元数据/契约伪造、spread 删除和顺序变异、精确预算边界；
`array_phase_test` 检查异常 SSA、catch 不可观察性和错误 catch 位置。
`array_spread_test` 保留原始语义测试并增加普通/wide 混排写入检查。
`array_spread_cli_test` 用实际包含 starrayspread 的 es2abc fixture 做 Node 源语言差分、
事件轨迹与变异检测；覆盖范围和已批准差异见
[fixture README](../../../tests/integration/fixtures/array_spread/README.md)。
这不是与 Ark VM 的差分执行，也没有尝试探索集、留出集、全套测试或 RSS 基准。

七项既有 literal 失败保持原断言：`literal_construct_test`、`mixed_literal_test`、
`phased_literal_test`，以及 literal closure/derived receiver 的 guarded/unguarded 四项。
Round 32 已在隔离基线复现，cc 另确认会话起点 22e7423a 也失败。本轮最终构建、固定集
和串行定向集的实际结果随交付报告记录，不把原始 IR 单测代替端到端验收。

**Round 33 最终自检。** `cmake --build build/regression -j 6 -- -k` 成功；
`ctest --preset source-regression -j 1 --output-on-failure` 为 65/65。
`ctest --test-dir build/regression -R 'literal|array|object|language_source|source_route' -j 1 --output-on-failure`
为 48/55；上述七项仍失败，失败位置和四项 family/tree 诊断与 Round 32 保存的基线日志相同。
新增三个 CTest 目标和扩展的 `array_spread_test` 均通过。未执行探索集、留出集、全套 CTest 或 RSS。

**Round 34 定向诊断（基线 ecdf20cc）。** 仅导出用户指定的两个 ABC 文件，未运行探索集
或留出集。下列 record 的首个拒绝均来自“allocation 后的下一个效果必须是数组步骤”
旧方程，均为 normal 路径：

| record | method | allocation PC | 首个 RHS 效果 | spread PC |
|---|---|---:|---|---:|
| 34854 MonthViewItem | 35352 | 16 | pc 27 module read，随后 hole guard、属性读取和调用 | 58 |
| 41894 WeekViewItem | 42310 | 12 | pc 23 module read，随后 hole guard、属性读取和调用 | 49 |
| 14276 MusicVsGamePage | 14565、14621 | 12 | pc 23 captured lexical load，随后 pc 29 属性读取 | 33 |
| 18376 MusicVsMusicPage | 18666、18722 | 12 | pc 23 captured lexical load，随后 pc 29 属性读取 | 33 |
| 23033 MusicVsVideoPage | 23323、23379 | 12 | pc 23 captured lexical load，随后 pc 29 属性读取 | 33 |

临时诊断已撤回；实现后在 `--language-source` 下上述五个 record 均 complete。
这是定向导出结果，不是全探索集统计或配对应用执行验收。
新增 IR 检查覆盖晚 RHS 调用/异常、混排、copy/拆块、200/201/400/800、顺序/归属
变异、精确预算，以及正常/错误 catch 位置和必须 staging 的拒绝；Node fixture 增加
RHS 调用、getter、receiver、抛出、顺序及重复读取变异。结果以本轮交付日志为准。

**Round 34 最终自检。** `cmake --build build/regression -j 6 -- -k` 成功。
`ctest --preset source-regression -j 1 --output-on-failure` 为 65/65。
`ctest --test-dir build/regression -R 'literal|array|object|language_source' -j 1 --output-on-failure`
在修改前后均为 46/53：上述七项失败名单、断言位置和 family/tree 诊断相同。
扩展的 `array_initialization_test`、`array_phase_test`、`array_spread_cli_test` 全部通过。
未提交；未运行探索集、留出集、全套 CTest 或 RSS 基准。


## 5. 标准迭代获取（LanguageSourceV2，2026-10-14）

**用户批准的精确差异。** 在完整的同步 for-of 协议已经被证明时，允许输出原生
`for (... of ...)`。当 `@@iterator` 不可调用，或调用后返回非对象时，原生 for-of
较早抛出 `TypeError`；原 ABC 随后对 `next` 的读取、调用及其效果不再发生。这是
独立前提 `IterationAcquisition() == kStandardV1`，由 `kLanguageSourceV2` 及继承它的 V3 启用。
V1 的四项前提、各旧契约的枚举值和序列化名称不变；契约名称仍从枚举生成并做往返验证。

**不包含。** 每个循环仍须独立证明 next 缓存、done/value 的顺序、IteratorClose
覆盖及异常优先级、绑定与动态激活。此前 `[...x]` 的授权不能代替这些证明，此前提也
不授权 `apply` 投影为 `f(...args)`。异步迭代、捕获的逐迭代绑定、解构不是首批目标。

**当前工作区的实现边界。** 已加入谓词与同步 GETITERATOR imm8/imm16 的原始语义，
以及 `throw.ifnotobject` 的独立对象检查。获取仍返回运行时实际的语言值，不能凭契约
改成 Object 域；只有成功路径提交 acc。对象检查不写 acc，并保留独立异常出口。
`next`、`done`、`value`、`return` 仍是普通属性/调用事件。没有新增原始 CloseIterator
提升；既有拒绝不变。

**尚未完成增量 I。** 尚无 ForOfPlan/Events、IteratorCloseEvidence、共同求值入口接入、
独立协议验证或 `kForOfCorrespondence` 门禁，因此不能宣称已验证 for-of 或已有源码准入。
加入原始语义后，TimeUtils、ComponentFactory、DeepTypeUtils、configService 和 DataDriver
在进入共同求值入口前，遇到 `ExceptionControlError::kRegion`：保留的 try 没有可达的
Catch 节点/绑定，而 ExceptionTopology 要求每个保留 region 都有 CatchBinding。需要先明确
不可达异常区域的投影和独立来源对应，再接协议求值证明；不能用空 ControlPlan 绕过。
该阻碍不需要新增源语言前提，也不能放宽 effectful close 为透明转发。

原始语义单测 `iteration_semantics_test` 验证窄/宽编码、成功 Commit、独立异常出口、
伪造 Commit/删除异常出口变异，以及 200/201/400/800 的 importer 精确内存/工作边界。
这些是 raw IR 证据，不是协议层、IteratorClose 或 Node 差分验收。

**本次 raw/契约增量自检。** 完整 `cmake --build build/regression -j 6 -- -k` 成功；
新增 raw 测试的最终单目标重建成功；固定集串行 65/65，定向 21/21（含既有 for-in 11 项）。
DataDriver 的旧 CLI 断言随实际首拒绝从 unsupported@153 改为 kControl > kRegion，
严格检查 method 42717、没有虚构 PC，并补查 manifest 与 abc_semantic 一致。
对 `explore52c/explore52cs` 的逐 record 对比仍为 498/620、535/620，状态与 complete 源码
字节均无变化，assertContain 保持完整；仅指定 8 个候选 record 的首拒绝变化。
日志与比较 JSON 在 `/private/tmp/round53-{full-build,targeted-final,fixed,cohort}.log` 和
`/private/tmp/round53-cohort/comparison.json`。这些结果只验证当前 raw/契约增量；
不能代替尚未实现的 acquisition-semantics 门禁、close/completion 协议及独立求值验证。


## 2026-10-15：LanguageSourceV3 的 Ark 输出政策（Round 73）

用户批准 concurrent 函数、Sendable 类和 shared 模块的**保留语义输出**：分别使用
`"use concurrent"` 函数体 directive（或由 SDK 转换的 `@Concurrent`）、`@Sendable`/
构造器 `"use sendable"`、模块 `"use shared"`。这不是擦除授权；输出必须能由锁定的
动态前端重新编译为相同 kind/opcode 和元数据。Node 无法验证跨线程和共享语义。
`apply -> f(...args)` 没有获准，仍须走完整实参数组构造的无前提证明。

`--language-source` 从本增量起选择 `kLanguageSourceV3`，序列化为
`language_source_v3`。V1、V2 保持其原有含义；V3 继承它们已批准的独立前提，新增三个
穷尽枚举的输出政策谓词：

| 谓词 | V1/V2 及其他契约 | V3 当前值 | 发布状态 |
|---|---|---|---|
| `ConcurrentOutput()` | `kNotEnabled` | `kArkDirectiveV1` | 同步和 async 完成投影已接入；编译往返见增量 II/III 验收 |
| `SendableOutput()` | `kNotEnabled` | `kArkDirectiveV1` | 增量 II/III：primitive/union 与真实 import 支撑的 GENERIC 存储描述；独立证明和实际编译往返 |
| `SharedModuleOutput()` | `kNotEnabled` | `kArkDirectiveV1` | 增量 IV：独立 shared kind/模块表/入口恢复证明；实际编译往返 |

Round 73 增量 I 不修改 callable、创建时间、名字或任何打印动作。`CreationContextError::kKind`
保持外层枚举；附加 `ConcurrentFailure` 区分输出政策未启用、准备门禁、所属 record、模块表、
请求注解和资源失败。证据保存子方法、真实 creator occurrence/创建 PC、注解地址、是否存在、
元素数与出错元素；不存在子函数失败 PC 时不借用父创建 PC。固定大小错误对象不携带任意长列表。

`ReadConcurrentRequests` 独立读取方法注解，验证所属 record 与其请求表的映射；U32 元素类型
来自 OH7 `emitter.cpp::GenConcurrentModuleRequestsAnnotation`。保留编码顺序和重复请求。
缺失注解与存在的空注解不同：OH7 `MethodLiteral::GetConcurrentRequestedModules` 前者返回
`nullopt`，后者返回空集合，`SourceTextModule::ModuleEvaluation` 对应“遍历全部请求”与
“全部跳过”。未知元素名/类型、越界请求均拒绝，不猜测或丢弃。

读取器两次流式遍历注解，用第一次计数在分配前预留结果容量；名称边界比较不分配字符串。
时间为 O(A log R + E)，A 为注解引用数，R 为索引区域数，E 为展开后的元素数（也是输出维度），
空间 O(E)。模块表存活时，其容量从后续请求读取 allowance 中扣除。没有新增无界缓存。
record 属性读入沿用已有 reader；调用前按每字段四次文件长度上界加区域查找预扣工作量，
覆盖名称验证、转换和几何扩容复制，重复引用长名称及缺失模块也不能跳过扣款。
乘法前通过除法检查预算，拒绝时尚未解码名称。该保守扣款不改变既有 reader 的语义。

新增验证包括缺失/空注解、错误所属 record、请求越界、错误类型/名称、顺序和重复项，
200/201/400/800 元素以及精确 bytes/work 边界；固定大小错误的两条 JSON 路径往返；
真实 ABC 六个方法的请求和五个 record 的 CLI/manifest 一致性。同期元数据验收不是编译往返
或 taskpool 运行验收：后续增量必须证明通知是实际完成事件、同步/async 协议和导入使用，
再通过引擎输出→es2abc 的 kind/请求注解/相关 literal 身份比较，才能解除发布门禁。

**增量 I 自检（未提交）。** 完整 `cmake --build build/regression -j 6 -- -k` 成功；
`ctest --preset source-regression -j 1` 为 65/65；并发/契约/元数据及 CLI 定向 17/17
（含新增四项）；`cli|corpus|failure|_receipt|manifest` 串行扫描 66/67，唯一失败为
既有 `family_source_cli_test` 的 owner/origin arena 断言，未修改该断言。
预算补充回归先在旧实现 rc134，预扣修复后通过。相对 `explore71/explore71s`，
最终二进制的两组结果仍为 521/620、561/620，状态变化 0、源码字节变化 0。
旧 flags 仅 o14 的 10719/16446/18164/31477 新增并发原因；source flags 另含 25688。
source 的 40 个 manifest 顶层及 562 个 record 契约标签由 V2 更新为 V3；无其他字段变化。
完整命令、逐字段差异和六个方法的请求表在 `/private/tmp/abcd-r73/acceptance.json`、
`old-comparison.json`、`source-comparison.json`、`method-requests.txt`。

### Round 73 增量 II：同步 concurrent 完成投影

同步 concurrent 的 callable 仍为普通 Function；`ConcurrentDirective` 是独立的已验证输出
属性，仅 V3 启用，打印为函数体的第一条 `"use concurrent";`。创建表达式、名字推断和
创建时机不变。本增量当时遇到 AsyncEnter 以 `ConcurrentError::kAsync` 和真实子方法 PC 拒绝（后续增量 III 见下）；
没有把 concurrent 函数当作 async，也没有扩大 V1/V2 的输出政策。

`callruntime.notifyconcurrentresult` 的原始语义读取 acc 与当前调用帧的 function，不改写
acc、不提交新的结果。依据 OH7 interpreter-inl.cpp 的对应 handler、runtime_stubs-inl.h
及 functionBuilder.cpp，保留为不可擦除的有序宿主完成事件。异常抛出路径无需通知；
每条成功返回路径须恰有一次属于本函数的通知，值与返回值经 SSA/copy/phi 身份一致，
且通知之后不能有可抛出/有效果操作或不终止的后缀。该证明基于有限格数据流和 DAG 检查，
不是相邻指令模板。当前端口表示保守拒绝一个通知分流到不同物理 Return 的情况；后续若要
支持，须增加路径相关端口，不能靠近邻条件或静默复制通知。

共同求值入口在 temporary/phi 消费前接入该证明。通知保留专用 evaluation kind、Anchor
及通知/返回两个事件端口，不能走纯 anchor、初始化 guard 或普通表达式。TreeFlow 从
原始图重算；OriginalFlow 保留原始 typed operations，recovery 对每次投影重新推导，
在最终存活的 Return 完成上保留通知。待返回值先求值并保存，enclosing finally 先执行；
finally 改写/抛弃 pending return 时不能继续该通知。

捕获边界检查消费包含后代转发需求的真实 CellPlan：IncomingCell 不能跨越 concurrent
边界，即使 concurrent 自身没有访问。参数、自己的局部 cell、全局以及 external import
绑定不受此禁止；local module binding 和 module store 仍拒绝。ModuleCapturePrefix 对
concurrent 创建的排除保持不变，不能把普通 outer cell 冒充 import。

指令属性携带已验证的原始请求序列和 import-slot→request 映射。输出阶段的独立引用证明消费
最终 variable projection 实际发射的 typed ModuleSymbol，核对拥有者、slot 和不同请求的
集合一致性。OpenHarmony-v7.0-Release 的 `MethodLiteral::GetConcurrentRequestedModules`
将注解解码为集合，`SourceTextModule::ModuleEvaluation` 按原模块表索引升序加载集合中的模块。
前端 binder 记录每次引用，原始注解的顺序和重复项仍完整保留供检查。普通子函数将引用归到最近
的 concurrent 作用域，与 `Scope::Find` 一致。缺失注解拒绝，存在的空注解要求没有模块引用。
类的继承表达式和计算键由创建方打印，构造器、成员及静态或实例初始化由同步子打印器处理。
这些子打印器借用同一引用证明，实际发射导入时沿用所属记录与导入槽的校验。遇到嵌套 concurrent
函数才开启独立证明，结束后恢复外层。只有证明拥有者在完成时检查请求集合；类的普通成员无需
重建请求索引。堆中的证明对象在计算键重入造成外层打印栈扩展时仍保持地址稳定。

前端在清除不可达代码之前收集模块引用，原注解可能保留正文已经不读的请求。
已发射的导入仍须属于原集合。剩余原请求可以用实际模块前言中的正规具名或
默认绑定补证。在函数尾部发射 `if (false) { void binding; }`，让前端保留
加载请求，执行时分支不读取此绑定。别名借用同一模块作用域的原正规导入槽，
由既有家族命名清单排除可能遮蔽的拼写，存储随打印计划销毁。
没有安全别名时保留原类型化拒绝。Namespace 绑定不符合 pinned 前端的并发导入
限制，lazy 和仅副作用导入也没有此证明。现有索引在整个发射家族内保守排除
同名声明，尚未复用插入点的精确祖先区间来接纳不相交处的重名。

完成证明与索引为 O((V+E) log V) 以内，通知工作队列为有限格有界队列。对于 N 条原始
请求条目和 U 次输出引用，请求证明使用 O(N log(N+1) + U log(N+1) + U) 时间和
O(N) 临时存储。预算覆盖分配和查找，普通子函数借用外层索引。资源/工作外层枚举不变，
细节原因和原始/工作 PC 走两条 JSON 路径。
原始指令、完成证明、捕获边界和 JSON 的单测含伪造/删除/重复/错误 owner/值、实际
200/201/400/800 大小与精确 bytes/work 边界；真实 fixture 记录在
`tests/integration/fixtures/concurrent_functions/README.md`。Node 只验证普通调用值、异常
类型和轨迹；跨线程语义仍是明确的 Ark runtime 验证缺口。

**动态前端语法边界。** pinned es2panda 的 named-export parser 不接受带引号的导出别名。
实际发射了 verified concurrent directive 的新 record，以 IdentifierName 输出合法的导出名，
例如 `export { query as query }`；当前 formatter 需引用字符串拼写的 import/re-export/
export 名以 `kModuleSyntax` 拒绝（含尚未贯通 Unicode 标识符拼写的覆盖缺口，并非语言限制）。同步输出 scope
从 verified directive 取证，并跨 class/family printer 传递；这仅决定目标语法拼写，不能授予
恢复准入。没有发射 concurrent 的 record 保持原有别名拼写。往返测试直接编译真实输出，
没有机械改写输入文件；导出名、local alias 和模块表保持原值。

### Round 73 增量 III：async concurrent 的 Promise 完成端口

并发 kind 不蕴含同步性：动态前端先选择 CONCURRENT_FUNCTION，再选择 async kind。
创建上下文仅用原始 typed AsyncEnter 选择 async owner；能否输出仍由完整 async 协议证明
决定。输出保持原创建形式和名字，使用 `async function`，directive 仍是函数体第一条语句。
V1/V2、其他 flags 的 concurrent 输出政策不变。

`concurrent_async` 在原始普通 CFG 上反向求完成后缀摘要，以两个标量槽需求追踪通知和
返回的输入，透过复制进行替换；后继必须同意同一物理通知/返回端口。settlement 的正常
结果须同时满足两项需求。后缀不能包含其他效果、可抛出操作、外部入口、catch 入口或
不终止路径；所有通知及返回都必须被覆盖。每条 resolve/reject 路径恰好通知一次，且通知
属于当前 frame.function。这是值流与控制证明，不以相邻 opcode、寄存器号或同块为准。

Pinned interpreter-inl.cpp:6659–6698 对 settlement 先检查 abrupt completion，再将结果
提交到 acc；runtime_stubs-inl.h:396 的 RuntimeAsyncFunctionResolveOrReject 从同一个
JSAsyncFuncObject 取 Promise 并返回该 Promise。asyncFunctionBuilder.cpp:24–32、:54–65
在 resolve/reject 后通知并返回。故通知值是 **Promise**，不是源码 return 的解析值。
证明后只折叠这些封闭后缀，再复用既有 async owner：它继续证明状态对象唯一性、Promise
寄存器、await/resume、隐式 catch/reject、用户 handler 和来源映射，不准入新的 wrapper。

文件读取阶段拥有通知后缀、Promise 状态和 async 归一化的原始证明。如果原归一化指令流
被保留，directive 根据相同文件、方法、所属 record 和图身份借用该输入的
独立提升指令，逐项核对工作/原始 PC、原生返回分类及通知是否已经消除。
供 TreeFlow 和 recovery 使用的快照只保留已核对的原始/工作位置和返回分类。
这些消费者按 directive 的工作图修订独立复验各自的对应关系。Recovery 借用 OriginalFlow
中现有的原始位置、操作存活位和块边界，从操作记录读取 async 所需的三种分类。
原归一化指令流被数组
折叠、异常清理投影或参数投影替换时，仍由原始方法与 frame/profile 重新执行现有证明。
独立运行的 raw 入口保留同一路径。通知端口归属 native async 的 settlement 完成边界，
隐式拒绝由同一个 async owner 验证。同步通知的显式事件验证路径保持不变。

缓冲在分配前计费；反向摘要及成员归属为 O(V+E)，PC/范围重映射为 O(N log N)。请求
注解仍由真实 ModuleSymbol 引用流核对；仅在不可执行分支补足已证明的加载请求。普通调用 Node 差分与原始/重编译
ABC 的 kind、sendable、async protocol、请求及两种通知完成端口检查分别提供证据；它们
不替代 taskpool/跨线程的 Ark runtime 验证。

夹具与 oracle 边界见 `tests/integration/fixtures/concurrent_async/README.md`。成功、await
拒绝、前后抛出、返回 Promise 以及 catch-around-await 可走实际导出；finally-around-await
仍受已有 catch-input 活性证明约束，保留类型化拒绝。本增量不放宽该门禁或 m16784 的
环境合并证明。

### Round 74 增量 I：Sendable/shared 元数据与证据

增量 I 当时只建立元数据和诊断，不开放源码准入；两个 V3 谓词当时均为 `kNotEnabled`。
创建指令给出 `ClassKind`，据此选择 ordinary/sendable literal 格式；字段缓冲保留
字段顺序、运行时类型 mask 与实例/静态分界。GENERIC/NONE 不是可猜测的名义类型。
共享属性保留 absent/false/true，和真实所属 record 的模块表绑定，不能冒充
`OrdinarySynchronous`。固定大小失败证据在 receipt、两条 manifest 路径及
`abc_semantic --record-source` 中一致，原首因和资源分类保持不变。

后续闭合类增量才会采用无 initializer 的 TS 字段存储描述、构造器首条
`"use sendable"` 和原有 [[Set]] 写入；需要类型注解的 `.ets` 用 `--extension=ts`
重编译，并标记 `source_language: arkts`。GENERIC 使用可验证的导入类型，或由
同一模块的纯类型声明表示实际存储掩码。详见 [Sendable/shared 设计](sendable-shared.md)。


### Round 74 增量 II：闭合 Sendable 类

`SendableOutput(V3)` 现在启用 `kArkDirectiveV1`，其他契约保持 disabled；
`SharedModuleOutput` 仍 disabled。按原始创建种类选择 literal 格式，类准备复用
ClassTree/family。创建者使用已解码的不可变输入，文件级 literal 索引按实体共享
Sendable 字段/成员缓冲；字段名按字符串实体排序去重，避免别名长字符串重复读取。
索引是 O(N log N)，保存 O(N) 输入/唯一文本；输出的重复文本另按实际输出计费。
新增索引、共享控制块、字符串和所有 arena 都在分配前计费。

完整证据只允许无 heritage、无外部 capture/模块环境依赖、无待恢复 static initializer
或 defined member、无成员遗漏的闭合类；静态存储的初始化器对应仍为类型化门禁。每个构造器的 directive 属性绑定实际创建点、
constructor/literal 池和方法身份；发射器仅从该属性输出首条 `"use sendable"`。
字段保留顺序、实例/静态位置和 mask。number/string/boolean/bigint/null/undefined
及其 union 输出为**没有 initializer** 的 TS 存储描述，原构造器 [[Set]] 不变。
NONE、TYPE_REF、GENERIC(32) 没有获证的拼写，继续 `kTypeSpelling`；带环境/捕获/
heritage 或其他缺口的类继续类型化拒绝。没有把 shared 类当作普通类。

树、类准备结束及来源对应独立复核原始 kind、canonical literal、构造器属性和闭合
条件。字段描述是同一创建事件的存储元数据，不是额外的 [[Define]] 语句。
新发布且实际含此语法的 record 才使用 `.ets` / `source_language: arkts`；已有记录
不因契约选择而改扩展名。用 DevEco `--module --merge-abc --extension=ts --opt-level=0`
重编译输出，保持原 record 名；禁止 `--use-define-semantic`。

测试比较实际输出重编译后的 class kind、字段缓冲、成员、constructor length、
sendable env、模块/导出映射及有序 [[Set]]，并做 directive/mask/写入变异检测。
Node 只比较擦除存储描述后的普通调用值、异常类型和轨迹；共享堆、字段类型检查和
跨线程行为仍是 runtime 验证缺口。fixture 来源与命令见
[closed Sendable fixture](../../../tests/integration/fixtures/sendable_source/README.md)。

字段解码的 mask/split/key 失败缓存为所属类的拒绝，不能让新字段证明的失败影响
同文件无关记录；资源/work 失败仍归索引所有者。需要字符串 import/export 名而
锁定 TS 前端没有获证拼写时，返回记录级 `kBinding`，不发布无法重编译的 `.ets`，
且没有伪造指令 PC。


### Round 74 增量 III/IV：Sendable 模块读取、成员环境与 shared 发布

`ModuleDomain::{kOrdinary,kSendable}` 独立于 eager/lazy loading。imm8/wide 的
Sendable external load 保留函数对象→模块→import slot→binding→request 身份、原始
可能抛出事件和正常完成后的 acc 提交。所有实际 Sendable 读取必须有原始命名 hole guard；
不能借外部模块已初始化的前提消除它。normal/phased 输入、模块 guard、树操作数、模块
enclosure 和 recovery 分别复验域及来源。lazy-sendable/local-sendable 未获此支持。

Sendable 构造器/成员根使用原创建上下文的模块域；成员内普通箭头仍是普通闭包，可以捕获
该成员自己的 this/key/value。外层 lexical cell 跨 Sendable 根的捕获仍拒绝；
ModuleCapturePrefix 的普通同步模块条件没有删除。静态初始化器保留独立的环境模式和准备
门禁。本增量未支持在普通内层箭头中直接读取 Sendable import 的继承域证明。

GENERIC(32) 没有唯一原始类型。`SendableTypeSpelling` 只为已验证构造器中的
`this.field = new importBinding.member.path(...)` 选择一个真实 import 支撑的可重编译
类型拼写。该路径与原赋值/constructor ExprId、binding、字段 ordinal 绑定；独立验证器
重算，不增加 import、运行时读取或初始化，也不替换原 [[Set]]。无此证据的实例
GENERIC 使用模块级、无冲突的 `declare namespace` 类型绑定。限定类型引用重建
GENERIC 位，联合中的其他已知存储位逐项保留。类型声明在编译时擦除，原始名义类型
保持未知。NONE、TYPE_REF 与含 GENERIC 的静态字段继续类型化拒绝。

shared record 由 `SharedModuleProof` 独立验证所属文件/record/模块表、shared=true、
非 CommonJS/非 TLA/非 JSON 和当前 eager 请求范围；不调用 OrdinarySynchronous 冒充普通
模块。完整 record tree/recovery 仍核对入口效果与 export identity；shared 部分恢复不能
发布。模块级 `"use shared";` 来自该证明，作为首行输出并计入 import 前缀字节/位置。
新发布记录为 `.ets` / `source_language: arkts`，原 flags 的门禁不变。

真实 es2abc 往返和普通调用 Node oracle 见
[fixture](../../../tests/integration/fixtures/sendable_modules/README.md)。Node 对 shared
heap、锁、跨线程和运行时字段类型检查没有验证能力；这些保留为 runtime-verification gap。


## 2026-10-16：LanguageSourceV4 的外部异常非 Hole 前提（Slice A3f）

`--language-source` 现在选择 `kLanguageSourceV4`，名称为 `language_source_v4`。
V1–V3 的含义不变；V4 继承 V3，并仅由独立且穷尽枚举的谓词
`ExternalExceptionNoHole() == kNoHoleV1` 开启以下新前提：从调用、getter、
builtin/native 边界、rejection/resume 注入到 catch 的**外部异常 payload 不为内部 Hole**。
本方法自己的显式 throw 不受该前提覆盖，必须从原始 SSA 逐值证明；
`ldhole; throw` 始终保留 Hole-possible。

这是用户于 2026-10-16 批准的运行时前提，不是 runtime 保证。固定 runtime
`f04900cf951c66c2ea18b2bab5b591d5336c34b9` 的
[LDHOLE/THROW](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp#L2622)、
[RuntimeThrow](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/stubs/runtime_stubs-inl.h#L1701)
和 [SetException](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/js_thread.cpp#L335)
原样传递 tagged payload；[异常分派](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp#L3999)
可跨帧把 Hole 交给调用者的 catch。`HasPendingException()` 的 Hole 检查不是该无条件分派的过滤器。

**明确接受的差异：** 若手写 ABC 或 native 实现在 iterator 的 `return()` 中抛出原始 Hole，
原字节码把保存的 Hole 当作“没有 close error”；原生 `for...of` 无法表达这个行为。
该输入被上述新前提排除。此批准不改变 next 缓存、done/value 顺序、close 优先级、
绑定激活或本地显式 throw 的证明义务，也不批准 APPLY 的 spread-call 投影。

当前实现仍是独立分析，没有生产 close/topology hook。`CatchPayloadFact` 从原始
exception dispatch 的全部入口来源和 SSA 派生：已证明非 Hole 的本地 throw、明确构造
运行时错误的来源，以及仅在 V4 下受前提覆盖的外部来源。拷贝与 phi 通过最小不动点
传播；循环或未知来源不凭空获得证明；任何 Hole-possible 来源阻止该 catch 的非 Hole 结论。
close 的比较证据只在该结论成立时排除 sentinel 的 Hole 分支。独立 verifier 从不可变输入
重建事实，既不相信 supplied domain，也不把测试中的 Language 异常域当作原始证明。
所有索引与工作队列由预付 PMR arena 承担；时间 O((V+E) log(V+E))，空间 O(V+E)。


## Call spread on private argument constructions (LanguageSourceV5)

User approval, 2026-10-19: `--language-source` selects V5. V1–V4 retain their
meaning. `CallSpread() == kPrivateArgumentsV1` is separate from the shared array-spread premise:
it permits `obj.f(a, ...b, c)` / a value call only for a verified fresh argument
array consumed by exactly one APPLY. Arbitrary APPLY arrays remain refused.
The saved callee and exact receiver, allocation/use/cursor identities, element
order, non-escape, and exception correspondence remain proof obligations.
Inner STARRAYSPREAD uses the existing array-spread premise.

Pinned `ets_frontend/es2panda/ir/expressions/callExpression.cpp:54,188–203`
and `compiler/core/pandagen.cpp:1716` lower this source to a fresh argument
array, own element definitions / STARRAYSPREAD, and APPLY. Recompilation is the
Ark acceptance oracle; Node compares ordinary inputs only.

The accepted standard-JS difference is the absence of the **second** iterator
acquisition on the hidden argument array. Pinned
`ets_runtime/ecmascript/stubs/runtime_stubs-inl.h:2675,2857` checks callability,
then calls `JSIterator::GetIterator` before selecting stable-array copying.
`ecmascript/js_iterator.cpp:38` performs the Symbol.iterator lookup and call.
Consequently a modified Array.prototype[Symbol.iterator] can introduce effects,
exceptions, expose the hidden array or replace the extracted arguments in Ark;
standard argument spread omits that hidden-array acquisition. Such Node
mismatches are documented accepted differences, never passing runtime checks.
Freshness does not establish runtime stability (`js_tagged_value.cpp:390`).
This approval does not authorize changing the callee/receiver, evaluating either
again, arbitrary APPLY conversion, or an unconditional array-iteration premise.

Implementation uses an APPLY argument-form attribute on ValueInvoke, a prepaid
allocation/use candidate index, the existing array-initialization proof and the
saved member-reference proof. Tree calls retain a typed array argument carrier;
operand/recovery checks consume its ordered elements without inventing result
expressions. Arbitrary arrays and pre-V5 contracts remain refused. The existing
normal cross-block scheduler still retains effectful array roots (typed kOrder);
that publication limitation is not a semantic same-block prerequisite.

The real fixture's Node differential and adapted es2abc call-body round-trip are
in `tests/integration/fixtures/call_spread/README.md`. Unmodified full-file
recompilation is blocked by this SDK's rejection of string-named export aliases;
the test documents its identifier-alias-only compatibility adaptation.


## Native entry arguments (LanguageSourceV6, 2026-10-21)

**User approved 2026-10-21.** `--language-source` now selects
`kLanguageSourceV6` / `language_source_v6`. V6 inherits V5 and adds the independent
`NativeArguments()` predicate. V1–V5 and the previous numeric/constructor flags
keep their meanings. Receipt serialization and contract/cache identity include V6.

An own-frame GETUNMAPPEDARGS in a strict, non-arrow function may print native
`arguments` only after proving one snapshot per invocation, entry execution
before observable events, and unchanged incoming argument values. Escape is
allowed: `this.params = arguments` and ordinary `f.apply(this, arguments)` are
in scope. This does **not** authorize an arbitrary APPLY opcode array or widen
`CallSpread()`. The snapshot's declared inputs retain their conditional-presence
and original frame correspondence. Signature-initialized parameter entries are
not raw invocation slots and do not satisfy that correspondence.

The accepted difference is precise: pinned Ark installs an **own,
non-configurable throwing `caller` accessor**; standard strict arguments lacks
that own property. Therefore `args.caller`, its descriptor, `hasOwn` and own-key
reflection may differ. This is accepted even when the object escapes. `callee`,
indexed values, unmapped parameter behavior, brand, iterator and identity are
not additional accepted differences.

Pinned `ets_runtime` revision `f04900cf951c66c2ea18b2bab5b591d5336c34b9`:
`ecmascript/interpreter/interpreter-inl.cpp:1765–1775` dispatches snapshot creation;
`ecmascript/stubs/runtime_stubs-inl.h:2276–2286` copies current argument slots and
`:2957–2994` installs the object fields; `ecmascript/object_factory.cpp:972–980`
adds the own caller accessor; `ecmascript/compiler/new_object_stub_builder.cpp:1681–1711`
implements the same compiled layout. These citations are evidence for the
approved difference, not an assertion of standard-JS descriptor equivalence.

The source proof rejects arrows, non-entry/repeated snapshots, parameter-value
changes and missing entry correspondence; scope verification rejects any local,
parameter or capture named `arguments`. A descendant non-arrow never substitutes
its own carrier for an ancestor snapshot: named source storage/capture remains
explicit. Exact host-factory output remains available under its existing ABI.

## LanguageSourceV7: native Ark forms (user approval 2026-10-22)

`--language-source` selects `kLanguageSourceV7` / `language_source_v7`.
V1–V6 retain their original meanings and serialized names. V7 inherits V6 and
adds four **independent** predicates. The previous numeric/constructor options
enable none of them. This is explicit source-policy permission, not a statement
that all runtime paths implement standard ECMAScript semantics.

* `TaggedTemplates()`: a certified GETTEMPLATEOBJECT expression may print a
  native tagged template. Accepted differences on standard JS engines: Ark's
  cooked/raw indexed properties are non-enumerable, and its fresh-array lowering
  does not implement standard per-source-site identity caching. Pinned
  `ecmascript/template_string.cpp:22-59` caches by the supplied raw-array key;
  `ecmascript/template_map.h:26` compares key identity. The frontend's
  `compiler/base/literals.cpp:26` creates fresh arrays. Recovery must still prove
  the cooked/raw arrays, escaping (including undefined cooked entries), source
  order, substitution events and callee/receiver identity. **This round adds
  the predicate, but does not yet consume it in tagged-template recovery.**
* `ObjectSpreads()`: a certified COPYDATAPROPERTIES may print `{...source}`.
  Accepted difference: pinned `ecmascript/stubs/runtime_stubs-inl.h:453`
  copies descriptors; accessor getters are not called. Standard object spread
  reads values instead. Recovery still must prove the private construction,
  field ordering and null/undefined behavior. **Predicate only this round.**
* `ObjectRests()`: certified CREATEOBJECTWITHEXCLUDEDKEYS/WIDE may print object
  destructuring rest. Accepted difference: pinned
  `ecmascript/stubs/runtime_stubs-inl.h:2565` writes remaining keys with
  strict SetProperty rather than CreateDataProperty. The user extended this same
  V7 predicate on **2026-10-22** to accept the runtime's Proxy unwrapping:
  `runtime_stubs-inl.h:2642-2648` replaces a Proxy source with its source target
  before copying, so its traps are not called on Ark. This is an additional
  accepted difference, not a new contract version. Recovery must additionally
  prove excluded-key identity/order, once-only computed-key evaluation and the
  original separate null/undefined coercibility guard. Coverage round 5 consumes
  this predicate only through the independently verified object-rest construction
  and native-pattern surface; arbitrary excluded-key instructions stay refused.
* `NativeNewTarget()`: LDNEWTARGET and a verified ABI new-target entry may print
  `new.target` in the owning non-arrow function/constructor. Accepted difference:
  `ecmascript/interpreter/interpreter-inl.cpp:7047` is fatal;
  `ecmascript/interpreter/interpreter_assembly.cpp:7799` dispatches without an
  accumulator update, and `ecmascript/compiler/interpreter_stub.cpp:6164` is
  a NOP. `ecmascript/compiler/bytecode_circuit_builder.cpp:903` uses the actual
  AOT new target. Native syntax follows that AOT meaning. The independent
  verifier checks owner, origin (ABI entry versus explicit instruction), callable
  kind and contract. Module/arrow contexts remain refused. An unused explicit
  instruction remains an invocation-read event, so dead-value removal cannot
  bypass the premise gate. No Ark interpreter execution is claimed.

All cited paths are below the pinned
`references/openharmony/arkcompiler/ets_runtime/`, except the frontend path,
which is below `references/openharmony/arkcompiler/ets_frontend/es2panda/`.

## LanguageSourceV8 — wide range calls (user approval 2026-10-22)

`--language-source` now selects `kLanguageSourceV8` (`language_source_v8`). It
inherits V7 unchanged and adds the independent `WideRangeCalls()` predicate.
For WIDE_CALLRANGE, source calls follow isa.yaml, the C++ interpreter and AOT:
count is bytes 2–3 and the first argument register is byte 4. The pinned asm
stub incorrectly reads byte 3 as the starting register. The accepted difference
is execution on that defective asm path; this is not an unconditional call or
receiver equivalence. Saved callee/receiver, argument values and order, original
exception exits and result Commit still require the ordinary call proofs.

References: ets_runtime/ecmascript/interpreter/interpreter-inl.cpp:1483–1489;
compiler/interpreter_stub.cpp:5091–5108 (incorrect ReadInst8_2 at 5097);
compiler/bytecodes.cpp:1126–1132. The related receiver, named receiver,
constructor and super range variants agree on their layouts across these paths;
they need no new premise. Full per-variant audit: [isa-wide-range-calls.md](isa-wide-range-calls.md).

## LanguageSourceV9 — native global scripts (user approval 2026-10-22)

`--language-source` selects `kLanguageSourceV9` (`language_source_v9`). V9
inherits V8 unchanged and adds the independent `GlobalScripts()` predicate;
V1–V8 and the previous numeric/constructor flags keep their meanings. This is
restricted to verified non-module, non-CommonJS script entries and their
same-record functions. No module table or import/export binding is fabricated.

The approved native forms are top-level `var`/function/`let`/`const`/class
bindings and plain global reads/writes, recompiled by es2abc to the original
global-record / checked-global / global-var operations. Three differences are
accepted, not silently used as Node passes:

1. Ark creates a global lexical record entry when its record store executes;
   it has no pre-existing TDZ. `globalThis.x=9; typeof x; let x=1` can read 9 on
   Ark before initialization, while native JS observes the lexical TDZ.
2. An unresolved sloppy write throws ReferenceError on Ark, rather than
   creating a global property. The script printer's strict directive preserves
   checked-write and value-call semantics; it is not module syntax.
3. The entry STGLOBALVAR for a global var/function declaration uses [[Set]]
   and can invoke a pre-existing accessor's setter (including undefined
   initialization). Standard declaration instantiation does not; a function
   declaration can replace a configurable accessor. This extension was approved
   on 2026-10-22 in ISA round 11, under the same V9 predicate.

Pinned evidence: `ets_frontend/es2panda/compiler/core/pandagen.cpp:361–439,
587–595` chooses the global instructions; `compiler/base/hoisting.cpp:24–75`
initializes hoisted declarations. `ets_runtime/ecmascript/interpreter/
interpreter-inl.cpp:2876,3004,3209,6342–6391,6782` dispatches the global
operations. `ecmascript/stubs/runtime_stubs-inl.h:806–848` creates lexical
record entries at the store, `:1753–1793` reads/updates them and supplies the
const-update TypeError text **"const variable can not be modified"**. The
recovered const update remains a checked global assignment, never a fabricated
throw. See [the evidence audit](isa-globals-prototype-throws.md).

**Entry accessor difference, identified in round 10 and approved in round 11:**
`RuntimeStGlobalVar` (`runtime_stubs-inl.h:1819`) calls
`JSObject::GlobalSetProperty(..., true)` (`js_object.cpp:1044–1056`), which invokes
an existing global setter even for an entry undefined store. Native global
`var x;` does not invoke that setter, and native function declaration
instantiation can replace a configurable accessor instead of invoking it.
The fixture demonstrates the standard side using `vm.Script.runInThisContext`
(the contextified sandbox has separate interception behavior). No Ark runtime
execution is claimed. This observation is now explicitly covered by the third
clause above. The `kHostGlobalAccessor` gate is lifted; ownership, original event
correspondence, scope and order proofs remain required.

The separate script certificate, immutable input checks, completion semantics,
limits and tests are described in [isa-global-scripts.md](isa-global-scripts.md).

**2026-10-22 extension (ISA round 11, user approved).** The same V9
`GlobalScripts()` predicate additionally accepts entry `STGLOBALVAR` using
`[[Set]]` for hoisted global var/function declarations. It invokes a pre-existing
global accessor's setter, including for the initial undefined value; standard
var declaration instantiation does not invoke it, and a standard function
declaration can replace a configurable accessor instead. The runtime citations
above (`RuntimeStGlobalVar:1819`, `JSObject::GlobalSetProperty:1044–1056`) apply.
The temporary `kHostGlobalAccessor` publication refusal is now lifted under V9;
its enum value is retained for diagnostic compatibility. The independent entry,
order, private scope, value and exception checks remain unchanged. No contract
version is added, and previous flags still refuse executable script recovery.

## LanguageSourceV10 — approvals of 2026-10-23

`--language-source` selects V10. V1–V9 keep their historical meanings. Four
independent predicates add Ark-faithful native forms; none replaces the required
ownership, order, scope, completion or exception proof:

- `ComputedFunctionNames()`: a proven private own definition may use computed
  anonymous NamedEvaluation. The accepted difference is a numeric `.name` on
  Ark's fast path: `interpreter-inl.cpp:2929–2966,6860–6897` uses the original key
  with `JSFunction::SetFunctionNameNoPrefix` (`js_function.cpp:948–980`), whereas
  standard JS converts a numeric property key to a string. The slow runtime path
  (`runtime_stubs-inl.h:1291–1321`) converts it. Key evaluation, definition order,
  anonymous freshness and non-observation still require independent proof.
- `DynamicImports()`: native `import(x)` may move the specifier's ToString from
  Ark's queued job to the standard import evaluation. The accepted difference
  includes object coercion effects and rejection timing. The original specifier
  enters the promise job in `runtime_stubs-inl.h:1839–1884`; conversion is in
  `builtins_promise_job.cpp:206–228`; the interpreter entry is
  `interpreter-inl.cpp:7570`. Evaluation of `x`, single evaluation and the promise
  result/exception correspondence are not waived.
- `ModuleNamespaces()`: native namespace imports may replace raw native/CJS
  exports. `ModuleValueAccessor::GetModuleNamespace` in
  `module_value_accessor.cpp:343–376` selects the original module request, then
  returns an ESM namespace or raw native/CJS exports. Both encoding widths still
  require the original request/type and lexical-capture correspondence.
  Consumed (2026-10-23): GETMODULENAMESPACE imm8/WIDE lift as an external
  `ModuleLoad` with `request_namespace` (slot = request index). `module_reads`
  maps the request to its unique `namespace_imports` entry (absent or repeated
  entries refuse) and binds the appended external slot that
  `ModuleDataAccessor::EnumerateImportEntry` assigns. The read is unguarded with
  `ModuleReadProof::kNamespace` (never Hole), and its result domain is Language.
  The entry's lexical copy prints as an ordinary captured `let` initialized from
  the import binding at the original point, so the V1 captured-TDZ premise
  covers early calls. Older contracts refuse at `ModuleReadError::kContract`.
  Phased (exceptional) owners still refuse.
- `ArrayPatternAcquisition()`: array declarations, assignments and parameter
  patterns may use native acquisition. The accepted difference is the step of
  the TypeError for a non-callable `@@iterator`/`next`: `RuntimeGetIterator`
  (`runtime_stubs-inl.h:1594–1610`) returns a non-callable iterator value, and
  `ets_frontend/es2panda/compiler/base/iterators.cpp:25–42` observes `next`.
  V2's for-of predicate is unchanged; V10 separately authorizes patterns.
  Every element/rest/default/hole event, the pre-key coercibility obligation,
  normal not-done close and abrupt-close priority still require a whole pattern
  completion certificate. CLOSEITERATOR's pending-exception semantics are in
  `runtime_stubs-inl.h:231–252`.

All paths above are relative to the pinned
`references/openharmony/arkcompiler/ets_runtime/ecmascript` tree except the
explicit frontend path. These citations describe Ark; Node evidence never
claims execution of that runtime or compares the explicitly accepted differences.
