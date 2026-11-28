# 跨选择区域的成员调用引用

2026-10-14 Round 65：未满足的 normal 成员引用现可组合已保留 fallback 的选择参数；
实现、逐方法证据与边界见 [round-65-retained-call-selections.md](round-65-retained-call-selections.md)。

状态：设计共识（Claude 与 Codex gpt-6-astra/xhigh，2026-10-12）。第 1 步（原因链）已实施；
第 2 步的 normal 路径第一个增量（融合域沿内联消费链延伸）已实施，见 §4。phased 路径共用证据和
没有唯一消费者的嵌套选择尚未实施。

## 1. 问题

探索集帕累托第二位是 `FunctionTreeError::kExpression`（23 个 record）。诊断（临时插桩，已回退）
显示，全部 40 次拒绝都来自 `call_plan.cc` 的 `CallPlanError::kReference`：

- `MemberCall` 的 callee 属性读取被判为 `kRoot`、`TemporaryReason::kCrossRegionValue`。
- 原因是 callee 读取所在的块早于调用：调用自身某个参数里的可选链、`??` 或条件表达式把区域
  拆开了，调用落在汇合块。

典型源码为 `obj.f(G(x.g?.h))`。被单独保存的 callee 会丢失 receiver，所以 CallPlan 拒绝本身是
正确的。

原生 `obj.f(args)` 会先求值成员引用，取得函数值和 receiver，再从左到右求值参数。因此按原样
输出，与字节码的执行顺序一致。参数改写 `obj.f` 后，仍应调用旧函数；getter 抛出时参数不执行；
callee 不可调用的检查发生在参数求值之后（ECMAScript EvaluateCall）。

phased 路径已有 `PhaseSelectionOperand`/`PhaseCallReference` 的 ancestor 链
（phased-call-references.md），但它仍要求已有 inline argument 链和 explicit receiver。normal 路径的
logical fusion 以选择值的直接消费者作为融合域的终点，所以外层成员调用的 callee 落在融合域
之外。

## 2. 共识方案

1. **原因链（已实施）**：
   - `ExpressionFailure{ExpressionError, CallPlanError}` 和
     `FunctionTreeFailure{FunctionTreeError, ExpressionFailure}` 沿用 S4 的封装方式，与各自的 kind
     枚举比较相等。
   - `expression_forest` 在 CallPlan 失败处携带原因；`function_tree` 在 expression 失败处携带原因。
   - `FamilyTreeFailure` 和 `ClassTreeFailure` 的 cause variant 改为持有 `FunctionTreeFailure`。
   - resource/work 分类和 partial recovery 的范围都不变。
   - 现在的原因链为 `FunctionTreeError::kExpression → ExpressionError::kUnsupportedOperation →
     CallPlanError::kReference`。
2. **共同的成员引用与求值区间证明（EvaluationPlan 层，normal 与 phased 共用）**。需证明的义务：
   - **引用身份**：callee 就是原属性读取的结果，receiver 与该读取的 base 是同一规范化值；base、
     computed key 和属性读取各执行原定次数。
   - **所有权闭包**：从选择值出发，沿规范化 def-use 和 eager ownership 边建立完整的消费树，每个
     可观察的求值都有唯一的语法 owner。
   - **执行域与次数**：不能把无条件执行的 getter 移进条件调用，也不能改变循环中的执行次数。
   - **求值顺序**：每条可执行路径上都是“引用 → 参数 0 → 参数 1 … → 调用”，各子区间之间没有遗漏、
     重叠或无法解释的效果。
   - **异常与完成顺序**：保持不变。phased 路径还要保留 handler 和 catch scope。

   实现方式：
   - 复用 normal 路径中逆序 Build、正序 Verify 的效果区间组合；抽出共同的成员引用证据。
   - 所有选择参数联合证明之后，才提交 placement。
   - 输出仍用现有的 `MemberExpr` 和 `CallExpr{kMember}`；CallPlan 与 TreeOperands 的身份检查保留。
   - 不增加“参数不能改写 callee”这一条件。
3. **端到端验收**：
   - 用构造的 fixture 在 Node 下做差分，覆盖：
     - getter 与 callee 改写、computed key 的副作用；
     - 各步骤抛出同一个哨兵对象，以及不可调用的 callee；
     - 多个选择参数和嵌套选择。
   - 用输出变异确认测试能检出错误：把 getter 推迟到参数之后、重复读取、交换参数、丢失 receiver。
   - 必须拒绝的情形：
     - 重复读取 getter；
     - receiver 不同；
     - 存在无法解释的效果；
     - getter 无条件执行，而调用是条件执行；
     - 回边改变执行次数。
   - 伪造的证据必须被独立 verifier 拒绝。
   - 预算按 200/201 和几何规模测试。

   之后用探索集复评。留出集按冻结制度另行评估。

## 3. 第 1 步的证据

- `call_references_cli_test` 使用随测试提交的 es2abc fixture `optarg`（`o.f(G(x.g?.h))`），断言当前
  拒绝带有完整的三级原因链。第 2 步实施后，它将改为差分验收。
- 准入结果不变，见 status.md 的验证记录。

## 4. normal 路径第一个增量：融合域沿内联消费链延伸

`logical_evaluation.cc` 的融合域原以选择值的直接消费者作为终点（`last_owner_`）。若这个消费者
本身是汇合块中更大表达式的 inline 操作数，例如 `o.f(G(x?.y))` 中的 `G(...)`，那么外层调用
较早读取的 callee 就落在融合域之外，只能被单独保存，CallPlan 也就只能拒绝。

现在由 `InlineAncestors` 沿实际的 inline consumer 边，在同一块内向后走到最外层表达式，并把它作为
最终消费者，链上每个 op 都标记为 owner。链在 root 或其他 placement 处终止，对象字面量路线不
延伸。汇合块已消费前缀的终点（`prefix_end`）也同步使用这个最终消费者，后续的融合域因此不会
重叠。

是否真的能够融合，仍然由已有机制判定：
- 逆序 Build、正序 Verify 的效果区间组合；
- `Candidate` 条件：receiver 角色和需要快照的形态都不放行；
- 独立的 Verify。

callee 读取若与选择之间夹着未归属的效果，区间就不连续，于是仍然保留快照，CallPlan 拒绝。
输出继续使用原生 `MemberExpr`/`CallExpr{kMember}`；CallPlan 和 TreeOperands 的身份检查不变。

**证据**：
- `call_references_cli_test` 使用 6 个 es2abc fixture，在带日志的 harness 下与原始源码差分执行，
  执行轨迹完全一致：
  - `single`：单个参数；
  - `twoargs`：选择参数之前还有一个 eager 参数；
  - `computed`：computed key 带副作用；
  - `rewrite`：参数替换了 `obj.f`，仍调用旧函数；
  - `throwing`：参数 getter 抛出哨兵对象，调用不发生；
  - `noncallable`：callee 不可调用，参数求值之后才抛出 `TypeError`。
- 输出变异必须被检出：
  - 解绑 receiver，即 `(0, obj.f)(…)`；在 `throwing` 中调用不发生、receiver 无从观察，因此该项
    除外；
  - 重复读取 getter。
- `optarg` 中嵌套的 `??` 选择没有唯一消费者，仍以完整的三级原因链拒绝。
- 固定 65 项全部通过。定向 221 项中失败的仅为 14 个基线原有失败。
- 探索集 448 → **455/620**，`CallPlanError::kReference` 从 23 个 record 降到 16 个，无回退。新完整
  的 7 个 record 全部通过 `node --check`；原本已完整的 record，输出文本逐字节不变。

**仍待实施**：
- phased 路径消费抽出的共同引用证据；
- 没有唯一消费者的嵌套或多选择参数；
- 共识 §2 中其余的反例与预算测试：执行次数和回边的迁移、伪造证据、200/201 规模。

## 5. phased 路径的诊断与第二轮共识（2026-10-13）

探索集剩余 17 个 `CallPlanError::kReference` 都出现在带异常处理器的方法中，走 phased 路径。
临时插桩已回退。逐项定位如下：
- phased 普通参数的融合本身已经存在：`BuildPhaseExpressions` 按逆语法顺序组合效果区间。callee
  读取和函数创建参数的 `CanFuse`、`SameCatch` 在这些样本中都成立。
- 失败的直接判据是：在 `Schedule` 中，callee 的效果区间与调用期望的后缀不衔接
  （`child.end != expected`）。
- 统计不衔接的情形：在 o12、o24 中，callee 读取与调用之间都夹着 branch/jump，即参数里含有选择
  区域（共 22 处）；o36 中有 2 处没有控制流的情形，待单独定位。

所以，主要剩余形态是 **phased 路径上带选择参数的成员调用**。现有 `PhaseSelectionCall` 的前提
（已有 inline argument 链、explicit receiver 等）没有覆盖它。

Codex 的共识方案（第二轮）：
1. 先补齐失败定位，不改变准入。区分以下几类，并保留类型化原因：引用多用、区间不闭合、
   Commit 不可用、快照差异、作用域差异、表示限制。
2. 把 `PhaseCallReference` 抽成与选择无关的独立成员引用证据和 verifier，先让现有的选择调用
   改用它，并证明准入没有扩大。
3. 接入普通参数与选择参数的跨 phase 组合。
4. 处理各抛出点需要不同快照的情形，这涉及发射和 AST 的独立验证。
5. normal 与 phased 逐步共用同一份证据契约。

同时必须让 `ExpressionScopes()` 在普通跨 phase inline 时也启动。测试矩阵见共识原文：各位置
抛出、callee/receiver 改写、catch 快照、环境与控制反例、伪造证据，以及 es2abc 与底层 IR 两类
fixture。

### 5.1 定位结论（Codex 只读追踪与插桩复核）

在方法 6084 中核对了失败的调用（原始 PC 373→470，归一化后为 370→467），它的形态是：

```text
obj.f('…' + (c1 ? a : b) + … + (c2 ? x : y))
```

也就是“选择 → Binary 串接 → 成员调用的参数”。逐层核对的结果：
- 范围内的 7 个选择区域，`Operand()` 和 `Check()` 都接受，分组也完整，owner 是普通的 Binary
  消费者。
- 沿 inline 边向上爬，经过若干 Binary 后，到达的是**被判为 root 的顶层 Binary**，而不是调用的
  inline 参数。

原因是 `Schedule` 在选择融合之前就决定了参数和 callee 的放置。那时选择区域的分支使区间不连续，
所以参数表达式和 callee 都保留了快照；选择被提交为 inline 之后，没有任何一步重新考虑这些决定。
此外，`.then` 链上看到的 `role != kArgument` 只说明后续调用没有拿到证据，不会撤销已有引用；
它不是这些失败的原因。

**所需修复**（共识第 2–3 步）：以调用为中心，在选择提交之后，把每个已提交的选择当作一个原子
事件，对整棵调用表达式（callee 加上各参数子树）重新做效果区间组合与 catch 状态证明，然后联合
提交 callee 和参数的 placement。成员引用证据需要独立登记，并由独立 verifier 接管
`phase_references`。这是 phased evaluation 的算法改动，不能靠放宽 `Ancestors` 的条件来实现：
已试过“沿 eager 表达式上爬”，在顶层 root 处就终止了，因此未提交。

### 5.2 调用级二次组合的设计共识（Codex，基于 `5438e829`）

在选择提交之后、`BuildIntegerNaNs` 之前，新增 `ComposePhaseExpressions`：以包含已提交选择的成员
调用为入口，复用 normal 路径中“选择原子化、逆序组合、正序验证”的方法，不重跑 `Schedule`（它的
retry 分区不能合并原本分开的 root）。

1. **受影响的森林**：从选择结果沿规范化 def-use 的 eager 消费边向上，可以穿过当前为 root 的
   Binary。逐条边检查：唯一消费（包括快照、phi 用法）、`DescribeEvaluation` 允许内联、Commit 可用性
   与存储作用域、base 与 receiver 相同。
2. **选择作为原子事件**：使用类型化节点 `OpId | SelectionId`。摘要包含：
   - 结果与消费 `UseId`；
   - 入口和正常完成出口；
   - prefix、arm、嵌套的所有权；
   - 内部异常出口；
   - 外部输入。

   join 只收缩到结果汇合的边界，不吞并 join 块里的后续操作。phased 的 `Producer()` 要能解析选择
   产生的 phi。
3. **收缩后的事件顺序**：扩展 `EffectOrder`。普通 op 和 Binary 都是事件，选择是一个事件；回边、
   额外入口和绕过路径要参与执行次数证明。
4. **后序加逆序消费**：区间带事件域身份 `{chain, begin, end}`，联合提交 callee 与参数的 placement；
   失败时整体撤销这棵组合树的变更。

**验证职责**：
- 选择验证器只验证内部路径，并拆分出“结构证明”与随最终所有权重算的 `execution`。
- `VerifyPhaseExpressions` 用带域的正序串接方程，把选择事件区间计入父节点，不再豁免
  `CrossLogicalInline`。
- 独立的引用验证器负责 `phase_references` 的身份和完整性。

**catch**：每个被移动的抛出点（getter、key、各 Binary、predicate、各 arm、调用）都要与最终求值上下文
兼容。第一个增量不新增表达式内部的 staging 能力。

**落地顺序**：
1. 拆分验证器（准入不变）；
2. 选择事件索引与带域区间验证；
3. 组合 builder；
4. 差分、变异和 IR 反例测试，然后看探索集。

### 5.3 phased 路径的两处语义修正（2026-10-13）

用 es2abc 构建的最小复现（`--opt-level=0`，见下文）把 phased 路径上的失败拆成了三层。其中两层
不是选择组合问题，而是通用语义分类缺口：

1. **封闭纯值被类型列表挡在融合之外。** `ldglobal`（`ValueGlobalObject`）读取当前 realm 的全局
   对象：无输入、无效果、不会抛出，整个活动期内身份不变。但 `PhaseCorridors::Expression` 的类型
   列表里没有它，所以 phased 路径上 `globalThis` 永远是独立的 root。只要它夹在 callee 读取与参数链
   之间，调用的效果区间就不衔接（`child.end != expected`），callee 只能保留快照，最终报
   `CallPlanError::kReference`。连不含选择的 `globalThis.obj.f(globalThis.x.g.h)` 也会因此失败。
   修正：`CanFuse` 先用共享求值形状计算“纯”（eager 表达式、无效果、不抛出、语言域结果），再把
   其中无任何输入者视为封闭值，让它越过类型列表，进入原有的“无绑定输入纯表达式”快速通道。
   这是按语义判定，不是 opcode 列表；原有表达式的判定条件不变。
   **撤回的第一版**（84cbdc24）是在 `DescribeEvaluation` 中把 `ValueGlobalObject` 标为
   `SourceEvaluation::kPure`。Codex 第十九轮指出（R1，已复现）：`literal_plan` 对 `kPure` 额外要求
   `CanErasePureOp`，而分析层的可擦除谓词仍排除它，导致 `{g: globalThis}` 从可恢复退化为
   `EvaluationError::kUnsupportedOperation`。扩大 `CanErasePureOp` 会牵动 IR 化简的死代码删除，
   超出本修复的范围。因此恢复原分类，只修改 `CanFuse` 的门禁。回归 fixture 为 `realmlit`。
2. **phi 输入消费者未被当作执行根。** `r = o.f(c ? a : b)` 中，调用结果是 phi 的唯一输入，放置为
   `EvaluationKind::kPhiInput`。按 `evaluation_plan.h` 的契约，它在原始边上拥有唯一可执行的
   incoming-copy 右值，其可用性、效果与异常 staging 已经独立证明；`IndexPhaseInlineRoots` 也把它
   当作自身的根。`OperandSelections::Check` 原先只接受 root 或 inline 消费者，现在同样接受
   kPhiInput。其余证明（callee 前缀、catch 一致性、作用域、Inert 区间）不变，验证器重跑同一个
   `CheckAll`。
3. **剩余：Binary 串接中的选择**（`o.f('a' + (c ? x : y) + 'b')`，fixture `phconcat`）仍需 §5.2 的
   调用级二次组合，保持拒绝，原因链不变。

测试：`call_references_cli_test` 新增 `phplain`、`phtrue`、`phfalse`、`phthrow`、`phrewrite`、
`phnoncall` 六个完整类（在 harness 下与原始源码的 getter、调用、接收者日志逐条相等，并做 detach、
reread 变异检测），以及 `phconcat` 拒绝类。

**旁路发现：catch `code_size` 为 0。** 这个 es2abc 默认的字节码优化器（opt-level 2）输出的 catch
条目 `code_size=0`。固定版本运行时 `Method::FindCatchBlock`（ets_runtime/ecmascript/method.cpp:98）
只使用 try 范围和 `handler_pc`，所以这是合法输入。但 `BuildExceptionRegions` 要求处理器长度大于
0，报 `CatchRegionError::kHandlerShape`，导致整个方法以 `PhasedMethodError::kRegion` 失败。
需要改为由 CFG 推导处理器范围，尚未实施。抽查的两个 24.0.0.0 语料文件（共 60 个处理器）长度都
不为 0，影响面待评估。

### 5.4 跨已提交选择的组合（第一增量，2026-10-13）

按 Codex 第二十一轮共识实施，实现位于 `src/source/phase_composition.{h,cc}`。

**模型。** 已提交的顶层选择（`plan.logical_values` 指向的 `kLogicalValue` 分支，非
`PhaseSelectionArm`）在外层树中是**一个原子事件**。它的前缀、谓词、各 arm 与嵌套子选择，
仍由原有的选择证明在原始视图中验证。外层不使用整数坐标桥接，而是用一个共享的有序事件证明
`Composition::Prove(root)`：

1. **展开预期序列。** 对执行根 C 的最终所有权树做后序展开，操作数按源语言求值顺序处理。
   接收者（`IsMemberReceiver`）、需要快照的操作数和外部 root 不属于该树。已提交选择记为
   `Sel(branch)`；其余有序操作（`PhaseCorridors::Event`）记为自身。字面量区间、受保护模块对、
   phased 对象操作数以及已有 `phase_references` 的树，不在第一增量范围内。
2. **沿实际正常路径反向匹配。** 从 C 开始，每个有序事件必须恰好是预期序列中的下一项。
   遇到预期中选择的 join 块时：该 join 的正常入边必须恰好是此选择的 `keep_input` 与
   `evaluate_input`；然后跳到 header，并吞掉恰好 `owned_count` 个由该选择拥有的事件（前缀
   root 及谓词链）。其他每一步都要求目标块只有一个正常入口、入边上没有 phi 拷贝、源块只有
   一个正常后继。纯的非事件操作不参与匹配。
3. **catch 普查。** 树中所有被移动的可抛出事件，以及每个选择区域内（header 到 join 之间）
   的全部可抛出操作，都必须满足 `SameCatch(op, C)` 且没有 catch 拷贝。第一增量不新增表达式
   内部的 staging。

**第二版（Codex 第二十二轮 R1–R3 之后）：自底向上逐边证明。** 第一版“对每个候选根整体试探、
失败整棵撤销”有三个问题：伪造计划可绕过单一用途（R1）；失败的链会被重复展开，形成二次
复杂度（R2）；新增缓冲没有计入预算（R3）。第二版改为按操作递增顺序，对每个节点调用一次
`Compose`：

- **顺序。** 游标从消费者 C 向前扫描（只走单入口、无拷贝、源块单后继的正常步）。操作数按源语言
  逆序逐个消费：
  - 已有子节点：下一个停点必须正好是该子树的最后事件，然后游标跳到它记录的跨度起点；
  - 已提交选择：停点必须是该选择 join 的入口，且 join 的正常入边恰为它的两条 arm；然后从
    header 吞掉恰好 `owned_count` 个由它拥有的事件；
  - 可吸收的 root（仅 builder）：能接上就内联，接不上就保留快照。

  每段间隙只扫描一次，因此总代价线性。
- **catch，逐边局部判定。** 子树或选择区域内若有可抛出点，只能被同样可能抛出、handler 相同的
  消费者吸收，且被移动的抛出点都不能有 catch 拷贝。不变量为：已组合节点内吸收的抛出点都与该
  节点同 handler、无拷贝；不可抛出的节点不吸收任何可抛出子树。因此只需检查子节点本身，传递性
  即覆盖整棵子树。外层某个消费者不合适，只会让它不再吸收，不会推翻内层已经成立的组合。
- **语义复核（R1）。** 每条成员边，无论是已有边还是新边，都要重验 `Fusable`：规范单一用途、
  操作数角色与快照规则，以及 `CanFuse` 中与坐标无关的部分 `PhaseCorridors::FuseSemantics`
  （含 `ValueCopy` 的保存期规则）。transport 边由选择证明负责。
- **根的决定。** 没有被任何节点吸收的节点为根，不论它自身是否组合成功。根有效、含新边且含选择，
  就登记为组合。否则沿已有边遍历整棵树，撤回遇到的每条新边，被切断的子节点重新成为根
  （OpId 更小，会在递减循环中再被判定）。最后检查闭包：每条保留的新边都必须可从某个已登记的
  根到达，否则撤回（Codex 第二十三轮 R1）。失败节点的清理与 `Withdraw` 一样，使用规范化的
  `Edge()`（经过 alias 解析）。
- **停点索引（Codex 第二十三轮 R2）。** 事件属性是静态的（组合只会把 root 改为 inline）。按块
  预先索引“当前位置及之前最近的事件”，并对块入口停点做记忆化（一串直通块共用同一个停点）。
  因此 `Next` 均摊 O(1)，连续的纯 Unary 或 alias 链不会被反复扫描。
- **预算（R3）。** 所有工作区在构造时按上界一次性计费、复用，不再扩容；选择刷新改为逐字段
  比较，不复制容器。
- **Verifier。** 对每个登记的根，沿实际边展开，并以强制模式按后序对每个成员运行同一个
  `Compose`：每个已有子节点和选择都必须接上，否则拒绝；根的树必须含选择；各树成员互不重叠。

**参数选择与后续参数的交界。** 组合器逆序消费已验证的后续参数，在实际较早参数的使用处
记录停点。恢复早期选择时，选择自己的原始 join 必须与这个停点一致。前缀仍由选择验证负责，
独立复查引用、作用域和异常状态。组合验证重新匹配后续参数与 join，并依照输入次序跳过已由
前缀证明拥有的操作数。后续参数里已有内联边时仍可重建区间。线性字面量复用 LiteralPlan
的原始拥有者和事件清单，沿同一逆序扫描核对分配到最后定义的全部事件及 catch 状态。

**选择前缀中的嵌套调用。** 一个调用已验证自己的方法引用、参数和异常范围时，
可以作为另一个选择的有序前缀。原目标属性读取的 Before 锚点与调用的 Commit
锚点确定区间，外层复核结果可用性、catch 状态和前缀结果的实际使用范围。按支配
顺序检查独立调用组，可在同一遍组合多层调用。作用域验证失败沿调用与选择的实际
依赖传播，每条依赖边处理一次。调用调度的额外排序为 O(G log G)，G 为选择消费组数。
  仍会在最终计划上重算选择记录并逐项比较。

**测试。**
- `phase_composition_test`：手工组装的 IR，三个 profile。
  - 第二版补充：被调用值在调用后另有观察时，builder 拒绝组合，伪造的内联加组合登记被
    verifier 拒绝（R1）；由外部 getter 隔开的 Binary 链在 200/201/400/800 规模下工作量线性
    （R2）；连续纯 `typeof` 链同样线性（第二十三轮 R2）；以二分法求出最小字节预算，少一字节时必须得到 `kResourceLimit`（R3）。
  - 基本情形会组合并通过验证，且会核对工作量预算的精确上限。
  - 选择之前插入的外部事件、调用移出 try：拒绝组合。
  - join 之后插入外部事件、span 内有 catch 拷贝：选择本身就不会被提交。
  - 伪造计划一律被拒绝：删除、重复或插入非根的组合登记，陈旧的 `execution`，把快照声称为组合。
- `call_references_cli_test`：新增 8 个完整类，日志逐条相等，并做变异检测：`phconcat`、
  `phtwo`、`phsiblings`、`phprim`、`phprimthrow`、`phrewritearm`、`phassign`、`phthrowarm`。
  新增 3 个拒绝类：`phnested`（选择嵌套在另一选择的 arm 中）、`phcomma`（逗号副作用是 span
  内的外部事件）、`phorphan`（一个调用在纯 `typeof` 包装处失败，而同一方法内另一个调用组合
  成功；若遗留孤立的新边，会报 `EvaluationError::kOrder`，已用旧逻辑验证过这一点）。

**后续。** 按共识拆分选择验证器；支持嵌套选择、literal、模块与对象操作数；补充等价变体，
以及深度与数量为 200、201 的规模检查。

### 5.5 Complete phased argument subtrees (2026-10-26)

The expanded `IndexPhasePredicatePrefixes` proof takes the original selection
regions when checking operand selections. Its reverse-use equations previously treated a
retained input's predicate observations, selected-arm observations and phi-edge
observations as competing destinations. That left the input getter materialized
before the argument, so composition could not move the earlier member Reference
to its call without reversing getter/argument order.

The index maps condition and arm roots to their selection enclosure and maps
each original phi edge together with its merged value to the same enclosure.
This is a candidate ownership equation, not movement permission. The existing
`PredicatePrefix` effect-order proof must still place every proposed prefix
before the header in its original order/catch scope; `Scope` checks every
canonical observation against that region's predicates, arms and exact phi
occurrences. Competing observations, external effects, unavailable inputs and
catch changes still refuse. Retained inputs become argument-local assignment
prefixes, evaluated once. No optional-chain, template, opcode-layout or name
dispatch was added.

**Stable scheduling (review fix).** `BuildPhasedEvaluationPlan` first runs the
complete original pipeline with the predicate-only prefix domain, including
checked-read, member-update and literal composition. If every member Reference
is already inline at its invocation, retain that plan unchanged. Only an unmet
Reference requests one fresh build with the selection-enclosure domain. The
choice uses the shared CallPlan `NeedsMemberReference` classification and typed
`MemberProperty` / `MemberReferenceInline` facts, never names,
source text or diagnostics. This preserves previously complete source bytes;
the richer index is recovery, not a mandatory rescheduling of completed trees.

`PhasePrefixDomain` records which dependency equations own the selection
certificate. Builder, refresh, original-site binding and independent selection
verification all reconstruct that domain; the normal route admits only the
predicate domain. Mutating the domain without its prefix evidence is rejected.
The successful original attempt reports its work, which is charged together
with the O(N) Reference census before retry. Its arenas are destroyed before
the second attempt, so the byte allowance is reused without overlapping plans.
Failed attempts do not receive a fresh work allowance. There are at most two
domain builds; the existing complexity bound is unchanged.

The current final-tree certificate retains the base assignment and its binding
when forming native optional syntax. Removing that storage needs additional
binding-use/lifetime and origin coverage evidence. This fix takes the stable
scheduling option instead of claiming that storage-elimination proof.

The existing `Composition` proof then covers the complete argument tree,
including coercive binaries before/after its selections, before consuming the
callee Reference. Builder, selection refresh, original-site bindings and fresh
selection verification all recompute the same enclosure index. Existing
composition, call binding, tree operand/order, exception correspondence and
recovery checks remain authoritative; no throwing anchors are ignored. Added
storage is prepaid O(N+E); indexing is O(N+E+U+K) before the existing effect-order
and prefix sorts, within O((N+E+U+K) log(N+K)). Here K counts region/condition/arm
occurrences, not copied CFGs. No source-language premise changes.

Tests: `phase_composition_test` adds a getter shared between predicate and arm,
equivalent register copies, escaped observations, an unrelated intervening
getter, omitted-prefix and per-throw-handler mutations, exact/exhausted budgets
and 200/201/400/800 pure-wrapper scaling with a retained selection input.
`isa_phased_member_calls_source_test` supplies pinned O0 ABCs, a 114-case Node
differential, and a separate typed refusal for a live return value requiring
pre-throw catch staging. The differential covers both nullish arms, optional
calls nested in member-call arguments, independent conditional subtrees,
receiver identity, callee replacement, throwing getters/arguments/coercions and
async fulfillment/rejection before/after await.

**Remaining representation limit: nonempty catch staging.** Matching handler
and copy sources do not themselves prove where to emit those copies inside an
expression. `FindPhasedPhiSelections` refuses staged arms; `Composition` also
requires moved events to have no catch copies. `CopyExpressions::Stage` and
`TreeBuilder::EmitBlock` still emit staging as statements at each original Before port,
and `TreeBuilder::EmitDecisionBlock` retains `kCatchStaging`. Do not remove those
checks to gain a Reference. A future projection needs a checked placement and
coverage certificate for every original exceptional copy, source availability
at the chosen staging point, and fresh emitter/operand/flow/recovery verification.
Uniform snapshots may permit coalescing into a private stage before the earliest
throw, but equal bundles alone do not authorize that placement. This requires
additional exception-copy emission work, not a new language premise.

## 6. Round 37：赋值表达式作为调用实参（2026-10-13）

基线 `c7e4fc1f`。原始 Value IR 的 `ValueNamedWrite` / `ValuePropertyWrite`
没有结果，不能直接把其后调用的 RHS 用法当作写入结果，也不能跳过该写入。
本增量新增独立的 assignment occurrence 证据，不改原始操作、SSA 定义或抛出效果。

### 6.1 定位证据

`CallPlanFailure` 包装 `CallPlanError`，将 `kReference` 细分为
`CallReferenceError::kNotPropertyResult` 和 `kNotInline`。证据保留 call/property
OpId、callee 的最终 placement、temporary reason 和 consumer，以及失败方法与原始/工作 PC。
它沿 Expression/FunctionTree/Family 封装进入回执；record 入口失败同样保留证据。
manifest 的 route refusal 使用 `source_failure.call_reference`，record-program 失败
使用 `source_call_reference` / `source_method` / `source_working_pc`，原 `source_pc`
为叶子原始 PC。资源类错误的分类不变。

第 1 步的单文件导出（仅 o13/o36）确认全部是 `kNotInline`，不是非属性 callee：

| record | 方法 | call / property OpId | 原始 / 工作 PC | placement / temporary |
|---|---:|---:|---:|---|
| o13 MultitonAbility 5312 | 5545 | 43 / 33 | 113 / 113 | Root / EffectSnapshot |
| o13 SingletonAbility 15218 | 15453 | 30 / 20 | 75 / 75 | Root / EffectSnapshot |
| o13 SpecifiedAbility 16255 | 16490 | 44 / 34 | 118 / 118 | Root / EffectSnapshot |
| o13 SpecifiedFirstAbility 17005 | 17245 | 44 / 34 | 118 / 118 | Root / EffectSnapshot |
| o13 SpecifiedSecondAbility 17762 | 18003 | 44 / 34 | 118 / 118 | Root / EffectSnapshot |
| o36 ModeComponent 36985 | 37638 | 137 / 123 | 378 / 352 | Root / CrossRegionValue |

五个 Ability 都是 definefunc 的同一 SSA 值先被 `[[Set]]` 写入、随后作为参数使用；
ModeComponent 是属性读取、递增、写入后的同一值作为参数。该结论来自原始指令及
类型化导出证据，不以应用名或 PC 作为生产准入。

### 6.2 证明、发射与边界

- `EvaluationShape::assignment_result` 只说明成功写入后可返回 stored-value；
  原始 store 的 `result` 仍为空、`expression` 仍为 false。
- `assignment_values` 以 alias-resolved SSA identity 建一次 use census，要求该值
  有且只有一次 stored-value 观察和一次调用 argument 观察。常量已折叠为 immediate operand、没有可索引的 SSA ValueId 的情况暂不提议该投影。额外观察暂需保留快照，
  不复制表达式。证据将这个 argument occurrence 指向原始 store，而不是改写 SSA。
- normal 和 phased 共享该依赖边：逆序效果后缀消费及正序独立验证同时纳入
  target/key、RHS、`[[Set]]`、参数结果。成员 receiver 规则、未知 computed key 的
  RHS 快照、环境屏障、异常副本与最终执行根的 SameCatch 均保留。
- 发射复用现有 AssignmentExpr；tree_operands 要求参数精确引用原 store 的表达式，
  再分别核验 store 的 target/key/RHS。不增加打印期语义恢复，也不伪造 acc 提交。
- 可选投影不成立时至多退回原计划一次。两个尝试预留互不重叠的工作额度，失败尝试
  的整个额度计费，存储只在失败计划释放后复用。成功尝试按双倍实际工作计入预留；
  这是保守资源策略，不是对失败工作量的测量。所有新索引预先计费；扫描/索引均线性，
  总复杂度仍受原有 CFG/支配分析约束。
- 已支持跨 fallthrough phase 的写入/调用及 copy 变体；现有 PhaseCorridors 不连接
  taken jump，新增测试保留这一拒绝边界。本轮没有扩展此既有走廊限制。
- computed key 若可能运行用户代码，现有 reference-before-RHS 检查仍要求 RHS 快照；
  不以“都是赋值”放宽转换顺序。未知 catch staging 同样继续拒绝。

### 6.3 结果与测试边界

o13 五个 record 都已 complete，均通过 Node 语法检查。ModeComponent 的赋值结果
投影已成功，但 Op127 的目标读取被属性读取和写入共同使用，仍需快照；它作为独立事件
留在 callee 与参数之间。callee 区间 end=41，调用消费参数后 expected=42，因此仍以
上述 `kNotInline` 拒绝。这需要后续共享引用/快照组合证明，不能在此跳过事件。

`assignment_values_test` 覆盖生成、删除/替换证据、伪造 placement、替换 RHS identity、
外部事件屏障、多实参写入顺序反例、phased catch 快照、copy、taken-jump 边界，以及 200/201/400/800 工作量
和精确 work/byte 预算边界。`assignment_arguments_cli_test` 使用四个 es2abc fixture，
逐次确认 `STOBJBYNAME`/`STOBJBYVALUE`，然后在两种 flags 下比较 Node 源码 oracle：
setter、RHS、只读属性、callee 与 key 抛出，receiver、多个赋值实参、callee 改写与
计算 key 的顺序；另保留行内 computed key + literal RHS 的类型化拒绝测试。替换 RHS 和解绑 receiver 的变异都必须被检出。
编译命令、编译器和 SHA256 见 fixtures/assignment_arguments/README.md。

本轮验证：keep-going 全目标构建成功；固定集 `ctest --preset source-regression -j 1`
65/65；call/member/assignment/property 加求值/phase/回执定向组 42/42。
未运行探索集、留出集、全套测试或 RSS 基准。

## 7. Checked capture arguments

Round 44 adds an obligation-driven entry to the common phased composition proof.
It only repairs unmet member references using a verified read + named HoleGuard
atom; already-valid reference plans keep their placements. See
[guarded-captures.md §11](guarded-captures.md#11-checked-capture-arguments-round-44)
for event identity, catch-state limits, independent verification and tests.


### 5.6 Uniform exception snapshots for composed phased expressions (2026-10-26)

`ExceptionCopies` remains the authoritative original per-throw snapshot/commit
plan. `ExceptionCopyEmission` adds a source scheduling certificate: each
`StageGroup` names an execution root, its earliest dominating member Before
port, handler and flat `(CatchSlotId, resolved operand)` assignments;
`StageCoverage` maps each original exceptional edge/operation/copy to exactly
one physical assignment. No throwing operation or exceptional edge disappears.
The typed uniform domain carries pending obligations through selection discovery;
final evaluation verification independently reconstructs the complete certificate.

Exact snapshot signatures are interned once, including slot identity and resolved
operands. Every covered throw must agree. Retained SSA operands must already be
available at entry after their establishing Commit; no producer or mutable cell
read is replayed. Whole-expression order/control proofs still own single
evaluation, receiver identity, coercions and selected-arm execution. Module
read/guard regions and initialized cell guards use their existing checked native
GetValue correspondence, including the original catch snapshots. Raw guard uses
may conservatively mark a load as multiply used; only this final fallback can
revisit that scheduling reason, and the common canonical-use proof remains
mandatory. No fixed opcode sequence, layout, name or number of selections admits
movement. Suspension and conflicting snapshots/handlers remain typed refusals.

The forest owns each prefix assignment once. Tree flow consumes it at its
certified entry, records relation coverage separately from owned expression
roots, and preserves catch commits. Operands recheck every covered original RHS;
origins retain the representative edge and independently checked coverage.
Recovery checks current physical definitions (including declaration projection),
full-completion dominance and bidirectional universal boundary histories (one
stage execution per expression, including loops), canonical private slot identity, absence of competing
writes in the current expression owner, and the exact native catch context for
every original port. It consumes existing module/capture guard correspondences;
a lexical/control anchor does not supply a throwing action. Shared stage storage
is retained by ordinary copy/storage cleanup: removing it would require the
separately deferred catch-entry/bypass certificate. Inline comma staging is also
deferred.

Both existing scheduling domains have first refusal. Only an unmet native
member Reference with nonempty staging requests the uniform retry. Original
successful schedules are returned unchanged. A retained refusal plan and trial
arenas are admitted together. Trial and downstream work allowances are disjoint;
successful/fully measured proof cost is doubled for exact-grant reproducibility,
and an unreported failed subpass consumes its reserved allowance. A failed proof
retains the original CallReferenceError rather than exhausting the downstream
refusal machinery. Resource/work failures remain typed and terminal.

For N operations/values, E edges, U uses and K exceptional-copy occurrences,
new indexes, canonical snapshots and coverage use O((N+E+U+K) log(N+K)) work
and linear storage. Equal-sized snapshot rows bound lexicographic comparisons
by total copy volume; signatures avoid comparing whole bundles at each ancestor.
Recovery uses one shared dominator/write index, not a graph traversal per slot.
All allocations and sorting/comparison work are charged. No new source premise.

Tests promote `phased_member_calls/staged.js` to a 52-case Node differential,
retain the existing 114 cases, and keep an unproved captured-read/guard fixture
as an explicit typed Reference refusal. Composition mutations cover source,
slot, entry and missing coverage, physical RHS/target/placement, and recovery
entry/handler correspondence; exact/exhausted grants and 200/201/400/800 wrapper
scales remain exercised. CameraService whole-record emission and the two supplied
already-complete source baselines are separate acceptance evidence.

## Conditional operands of one member call (2026-11-03)

Two shapes used to leave the callee read as a cross-region snapshot, which
unbinds the receiver, so the whole record was refused:

- **Sibling selections** (`o.m(a ? 1 : 2, b?.y)`, normal and phased flow).
  The earlier selection's only consumer, the call, lies in a later block, past
  the second selection. A single-region proof must fail. `IndexSelections` now
  marks a cross-block sole argument use of a member call whose callee read is
  still a `kCrossRegionValue` root as `reference_only`. Single-region domains
  and continuation chains skip it. The call's joint reference route admits it
  as a member and commits it, after the Domain proves the whole interval from
  the callee read through every sibling selection to the call. The marker
  depends only on the pre-fusion plan (`BeforeLogicalFusion`), so verification
  rebuilds the same index and the same route.
- **Later operands after a phased selection** (`async f(){ o.m(c ? 1 : 2, a.v) }`).
  The suffix from the last selected join to the call may now contain effects
  that belong to the consumer's later operands only: each one is wholly inline
  in a later operand (use index greater than the selected input), not a local
  stage, and dispatches to the consumer's catch. That is source left-to-right
  order. Earlier operands, root snapshots, merges and catch splits still refuse.

Evidence: `tests/fixtures/isa/phased_operands` (72-case Node differential,
default and `-O0`) and `retained_call_selection/twice.abc`, which was a negative
test and is now a differential with reorder, receiver and repeated-getter
mutants.

Phased earlier operands (also 2026-11-03): between the callee read and the
first selected header, a phased graph splits blocks at every throwing event,
so an earlier argument (`o.m(o.p, g() || 2)`) is a cross-region root. When it
is wholly inline in an argument before the selected input, in the same catch
and without a local stage, it is recorded in `PhaseSelectionOperand::operands`
and committed inline through `phase_references`, exactly like the callee read.
The verifier recomputes the selections and checks each operand placement.

## Lexical assignment values and proof observations (2026-11-13)

A native lexical assignment returns its stored RHS, just as a property assignment
returns its RHS after the write succeeds. `EvaluationShape::assignment_result`
and the existing assignment-use census therefore cover `ValueLexicalStore`.
The census still requires the original RHS identity and exactly the store and
consumer observations. It does not reload the cell: a later argument/getter may
change that cell before invocation. Common scheduling, effect order, receiver,
exception state and operand correspondence remain independent obligations.

A deferred first store is a native lexical declaration, whose TDZ may be observed
by a child created before initialization. Family/class preparation now supplies
those declaration requests to evaluation planning, including every phased retry.
The common activation proof runs before assignment proposals, and independent
verification rechecks the table. Such stores cannot supply an assignment-result
edge. Budget exhaustion is reported as resource/work exhaustion, not an invalid
initialization. Capture publication and source scope verification remain required.

The existing backwards liveness worklist also admits initialized, nonthrowing
lexical reads with no remaining observations. The proof uses the shared cell
initialization facts, exact read effects, language-value domain and live use
closure. Discharged guards do not observe their operands; retained read/check
pairs keep their combined throwing-event ownership. The normal selection clock
also excludes these certified omissions. The independent
checker verifies each omitted operation and every outgoing use; it does not trust
the builder's worklist. Incoming initialization remains conditional on the
complete enclosing capture proof.

Some consumers observe proof provenance even when no JS expression uses the
value. Native iterator-close recovery currently requires a physical read for its
excluded TDZ edge and close context. `GuardRecoveryReads` indexes the sealed close
entry ports and original Before phases, includes sealed transparent cleanup
handlers, and retains those reads as liveness roots. This is a downstream proof representation requirement, not a language
rule or loop-shape test. The existing exception-demand cases protect it. Replacing
this physical-read requirement needs a new independently checked provenance
representation; suppressing the demand would be unsound for the current recovery
pipeline.

Phased expression composition now admits an unmet member Reference without
requiring an unrelated selection or object literal. The same source-order forest
and original-path traversal prove execution count, all effects and the final
root's exception state, including a throwing RHS inside a nonthrowing assignment.
A proposed tree is committed only when the member Reference is actually restored;
the verifier reconstructs its complete event tree. Existing selection proofs,
when present, are rechecked. No opcode sequence, register layout, sample identity
or fixed number of operands defines admission.

The assignment census and backwards liveness are O(operations + uses) with linear
storage. Close proof observations use a bounded sorted phase index:
O(phases log(phases + 1) + ports log(phases + 1)), linear storage. Declaration
activation reuses the existing indexed access/dominance proof. All added storage
and work are charged. Native tests cover copy transport, 1/200/201/400/800 cells,
observed versus unobserved reads, altered evidence and exact budgets; the paired
`cell_assignment_values` fixtures exercise normal/try calls, callback/getter
mutation, receiver and RHS identity, abrupt completion and deferred TDZ.

## Shared phased argument and changing catch state (2026-11-13)

At74997b03, bytebuffer record3956114 fails next at method3958840/PC385.
The retained callee read is op145; op150 supplies an earlier argument, and op153
produces a later argument also used after invocation and in an exceptional phi.
These IDs identify diagnostics only, never production admission conditions.
The common phase-corridor probe reports uniform staging, catch copies at all
four throw points145/150/153/157, and unequal snapshots for each earlier point
versus the outer invocation157. `FuseSemantics` additionally rejects153's multiple
canonical observations. Merely allowing a shared use or relaxing SameCatch
would not establish the required saved-state semantics.

An independent small compiler fixture reproduces the failure under default/O0:
`target.m(first(), saved = make())` inside try, with catch and later return both
reading saved. The callee getter, first argument and producer exceptions observe
the old saved state; only the producer's successful completion installs the new
state before the outer invocation. Source/ABC identities and current typed
refusals are pinned in`tests/fixtures/isa/phased_shared_call_results/manifest.json`.
The Node oracle has360 scenarios and3 negative implementations; the boundary
runner counts a refusal as an open gap and requires the full oracle on any
future successful output. Evaluation source stays outside engine inputs.

Existing same-block shared snapshots and guarded-callee corridors do not cover
this phased result assignment. Uniform ExceptionCopyEmission currently groups
one exact saved snapshot per expression root. Recovery needs a common
normal-completion assignment/availability proof plus per-throw reaching saved
state; it must preserve callee/receiver and operand order. Reuse shared sparse
flow definitions, dominance/liveness and exception-stage verification, not a
per-variable CFG walk, opcode sequence or a special two-call pattern. A changed
snapshot cannot be admitted simply because the handler identity is equal.

Diagnostic evidence:`build/review/codex-big-call-after-loop/` contains the original
instructions, typed operation/use/placement trace, corridor snapshot results,
paired minimal reproduction and boundary-test log. No production change or
new complete record is claimed by this investigation.


### 可查询的异常快照索引（2026-11-13）

`BuildExceptionSnapshotIndex` 与既有 `IndexExceptionSnapshots` 共用同一精确
驻留算法。新索引使用 `ExceptionSnapshotId`，保留每个操作的快照编号，以及每个
不同快照按 CatchSlotId 排序的规范操作数。空快照有编号；没有异常出口的操作没有
编号。别名解析、未 staging 的副本排除和操作数类型区分均保持原有契约。
重复快照只保留一份内容；内容存储先计数再分配，结果和临时空间都计入预算。
只比较编号的现有调用者不分配内容表，保持原有预算计费和比较行为。

这是原始异常状态的公共查询表示，不是移动赋值的证明，也没有放宽 SameCatch。
下一步可用它建立“正常完成后更新保存槽”的候选，再由原始可用性、源表达式
执行顺序、逐 throw 到达定义及执行次数证明验证；不得把结果产生位置本身当成
赋值可移动的充分条件。

live big.abc 方法3958840中，op145/150/153的快照均为slot0 <- value16
（producer6），op157为slot0 <- value44（producer153）。这确认差异是同一个
槽的正常完成更新，不是缺失 handler 或额外槽。诊断工具的ID过滤仅存在于
`build/review/codex-big-catch-snapshot-index/probe.py`，没有进入生产恢复逻辑。
该记录仍拒绝；不是新增完整恢复。

原生测试覆盖副本顺序置换、槽排序、别名、未 staging 副本、同位但不同类型的
整数/浮点常量、空快照与无出口、无异常副本计划、重复驻留、精确工作/内存预算
及短一个单位的拒绝；规模为0/1/200/201/400/800。独立小型两两测试 oracle
检验等价类，生产没有两两快照比较。定向 exception_copies、phase_composition
和编译共享调用边界测试通过，日志见上述 review 目录的 tests.json。


### 正常结果保存规划与原始图证明（2026-11-13）

`BuildExceptionResultStages` 消费已验证的 phased SSA、异常副本和别名，以及调用者
提供的真实 invocation entry。对每个规范 OpResult/保存槽组合提出私有写入，放在
该结果的真实 Commit；随后把全部槽的 throw 查询同时交给公共稀疏活跃性与到达
定义分析。入口未初始化、缺失观察或任何竞争值使该槽标记 Unproven；只发布
所有 throw 查询均相符的槽的写入。不是逐槽遍历CFG，也不按样例、PC、操作编号
或寄存器顺序恢复。只依赖原始 Before/Commit 的语义身份。

当前候选覆盖有正常 Commit 的 OpResult。直接字面量、入口值、phi 等其他来源
没有初始化/写入放置方案时明确 Unproven，这是规划表示缺口，不能称为语言限制。
结果仅证明原始图中的私有槽状态；没有证明表达式搬移、共享结果的所有后续使用、
源语句执行次数或可见绑定生命周期。尚未接入 EvaluationPlan/源码生成，不能据此
放宽 SameCatch 或多个 use 的融合条件。

`FlowDefinitionIndex` 为公共活跃性/到达定义分析提供显式批量定义模式。同一点的
不同绑定在 outgoing edges 一起可用；该点的查询仍读 incoming state。一个点上
同一绑定的重复定义拒绝，因为没有可解释的提交顺序。旧入口继续使用单 event
定义，签名和行为保持；索引必须与求解的不可变 flow 一致。

初版把多个槽写入展开为控制节点链，200/400规模测试揭示人为的二次活跃性增长，
已移除这种表示。现在原始B个块仍是B个流节点，所有定义以(point,binding)索引。
1/200/201/400/800正常顺序工作量为264/120379/121572/264684/577481；反向编号和
竞争值变体亦通过小于三倍的倍增检查。循环重初始化可证明，绕过初始化造成的旧
状态需求拒绝；精确预算及少一个单位、字面量缺口、正常/异常分叉和同点incoming
查询都有原生测试。见exception_result_stages_test。

最终本地诊断：big.abc方法3958840的slot0为Proven，两个写入分别为
value16/producer6/Commit13及value44/producer153/Commit307；分析预算91,554字节、
14,415工作单位（不是进程RSS）。默认优化最小样例亦证明slot0，两写入在Commit3
和Commit23。6项定向原生回归18.68秒通过，默认/O0编译边界0.725秒通过；记录
仍拒绝完整输出。证据见`build/review/codex-big-result-stages/`，该诊断不是源码执行
差分或Ark/device验收，没有增加完整记录数。


### 给定正常提交方案的独立校验（2026-11-14）

`VerifyExceptionResultStages` 在当前图/CFG revision及真实entry下检查调用者给定的
writes；它不会重新生成缺失候选。每条写入必须引用规范结果及其真实Commit，
同一点同槽只能有一个物理定义。共享求解器使用给定写入重新计算所有原始throw
查询。只有实际证明的槽可标记Proven；保守撤回为Unproven可以，但必须同时撤回
该槽的发布写入。NoDemand不能冒充一个仍有throw需求的槽。

原生覆盖图/CFG/entry身份错误、删除全部或一条写入、重复定义、错误值、提前到
Before、越界槽、撤证但保留写入及合法撤证；写入列表重排可通过，块和操作ID同时
反向仍通过。构建和校验各自都有exact及少一个单位的工作/内存测试。200/201/400/
800校验工作量121379/122577/266684/581481，构建预算保持原值。

实际big.abc方法3958840的方案校验通过（91,554预算字节、14,420工作单位），删除
新值写入正确拒绝；默认优化最小样例亦通过并拒绝同一变异。以上均为原图证明，
不是源码生成成功。3项定向原生回归6.682秒通过，默认/O0编译边界3.929秒通过。
证据见`build/review/codex-big-result-stage-verification/`。

后续源树衔接仍需独立完成：当前OriginalSavedDefinition的OpId表示Before保存，
不能借用它冒充正常完成；ExpressionForest/TreeEdgeFlow需要表示正常结果赋值，
源流再证明其输入身份、每次正常完成的写入次数和各throw到达状态。尤其不能把
保持成员Reference的callee位置直接包成普通赋值表达式而丢失receiver。该规划和
校验仍未接入默认源码恢复，不增加完整记录数。


### 正常结果保存的源流验证（2026-11-14）

`VerifyExceptionStageRecovery` 现在识别已有的 `OriginalResultDefinition`，
通过当前结果对应关系核实真实Commit、规范值、输入表达式和私有绑定。正常完成
须支配保存，保存须支配观察它的throw；公共稀疏活跃性/到达定义再次证明每个
throw读取准确的保存定义及原handler。原有Before保存仍走独立的前缀检查。

正常结果保存使用公共双向边界历史证明写入次数；正常完成和写入可以是同一个
流节点，单个结果亦可包裹多层私有赋值。重复覆盖的边界先按点/结果去重，一次
公共分析处理所有保存，没有逐槽图遍历。当前计数表示要求同一结果的保存组成
连续的边界链；其他结果边界穿插其间仍是实现缺口，不是语言限制，也不是允许
任意表达式移动的证明。普通操作数可用性、效果顺序和成员Reference仍由原有证明
负责。声明化后的写入按原始输入/绑定查找，定义消除必须保留这些异常状态写入。

新增原生测试覆盖同点/分点、多槽、声明化、循环、物理流节点编号反向、200/201/
400/800及exact/少一预算；拒绝缺失对应、缺少Commit、错误值/handler、可观察绑定、
跳过写入、只重复写入、完成后无限绕过写入和中途覆盖。分点无循环正序的工作量
111459/112041/230100/474761，预算字节251942/253160/503734/1007318；这不是RSS。

源码生成尚未发出这种正常结果保存。下一步仍须接入ExpressionForest/TreeEdgeFlow
及共享结果的求值归属，再做实际输出差分；本次没有新增完整big记录。

8/8定向原生回归20.12秒、4/4固定编译源码回归50.64秒通过；证据见
`build/review/codex-big-result-source-flow/`。没有全量构建、全量big导出或RSS复测。


### 正常保存的物理写入与copy对应（2026-11-14）

`IndexExceptionResultStages` 先运行独立的给定方案校验，再建立按producer/slot排序的
物理写入数组、每个producer的连续范围、原始ParallelCopy到物理写入的类型化ID。
这使表达式构建和原始流校验可以独立重建同一关系，不依靠源文本或每次扫描全部
写入。规范值身份决定copy引用；未证明的槽和没有staging目的的copy保持原路径。
方案写入重排不改变索引；别名只通过已有规范值接口解析。该索引不放宽表达式
移动、成员Reference、普通结果使用或源流计数条件。

测试覆盖混合已证明/未证明、循环、反向ID、方案重排、别名、无需求槽、精确预算
及少一单位；无效方案必须在索引发布前拒绝。200/201/400/800含方案验证的工作量
129823/131067/284760/620021，预算字节264441/265631/527017/1052169。
实际big方法3958840的copy4至8映射到producer6/Commit13，copy9映射到producer153/
Commit307；默认优化最小样例copy0至2映射到producer1/Commit3、copy3到producer11/
Commit23。两者索引含验证的预算字节/工作分别94722/14647、12750/1399，非RSS。
证据在`build/review/codex-big-result-stage-index/`。生成器仍未消费此索引，无完整数增益。

重新编译、重建静态库和链接后，3/3定向原生回归0.880秒、默认/O0编译边界
0.724秒通过；未作全量构建、全量big导出或RSS复测。


### 正常结果的赋值节点构造（2026-11-14）

内部`ResultStageExpressions`消费已验证索引和已准入容量，按producer建立
`slotN = (... slot0 = originalResult)`。原始RHS保持唯一节点；保存表达式通过独立
数组对应物理写入，不冒充原始操作结果。多次throw覆盖共享该数组中的物理节点。
只允许值消费位置；Reference消费包装会丢失成员receiver，必须拒绝并由外围
Reference lowering处理。无保存时保留原表达式。catch绑定必须具有对应的
CatchSlotBinding身份，不能借用普通结果、参数或cell。重复生产者、遗漏生产者、
错误绑定和容量不足都有构造期拒绝；失败后的部分forest不能发布。

该组件尚未接入默认ForestBuilder、TreeEdgeFlow及原始copy覆盖生成。后续须保留
原始结果节点的正常完成对应、在值消费处使用外层赋值并取消被覆盖的旧前缀保存，
再由源流独立证明每次完成次数、异常状态和正常结果使用；组件成功不是最终恢复。

原生测试复用真实规划/索引的正反编号、多槽、未证明槽和循环变体；验证原始调用
RHS未复制、保存映射唯一，以及重复/遗漏/Reference/错绑定/容量反例。200/201/400/
800的构造工作2006/2016/4006/8006，额外对应表预算4800/4824/9600/19200字节
（调用方已有forest和节点容量不计入这组额外数值）；exact/少一预算通过。3/3
定向原生回归1.289秒通过，证据见`build/review/codex-big-result-stage-expressions/`。


### 正常保存表达式森林草稿（2026-11-14）

`BuildResultStagedExpressionForest`显式接收给定方案和真实entry，调用原有binding/
call验证及独立结果方案验证，然后使用同一个ForestBuilder构造。各种专用lowering
通过局部返回汇合到统一结果保存点，避免某类操作提前continue漏掉保存。返回的
独立草稿包含森林和物理保存ExprId表；默认接口不启用该模式，未声称最终源码验证。

普通异常copy按copy索引过滤，共享前缀组按CatchSlotId所有权过滤。保守未证明槽
继续走旧保存；全被替代的组只保留空placement，不产生孤立EdgeOrigin。索引新增
按槽的所有权表，空间/构建额外O(S)；无结果模式不执行这次扫描。正常保存构造器
改为每次接受当前预算，ForestBuilder立即合并成本，避免持有过期剩余额度。
当前MemberCall绑定指出真正需要Reference的property；这些生产者不能被值赋值
包装。已有callee/receiver证据不因正常保存而放宽。

1202/1206/1301三种profile各有getter/call真实导入测试，第一结果来自保护区外调用，
第二结果来自受保护的getter/call。两条正常保存发出，旧throw前赋值清空，catch
提交保留。撤回方案恢复旧赋值，缺少写入拒绝，整体森林exact/少一工作和字节通过。
混合未证明槽和完全被替代前缀组单独检查，避免两种保存共同拥有同一槽。

尚缺最终TreeEdgeFlow、原始操作数、来源与异常覆盖的对应适配。草稿operations
指向外层赋值，而原始结果必须对应内层RHS；后续不得以外层赋值冒充原始调用。
当前big的共享调用Reference/多用值归属问题也仍存在，不能以草稿成功增加完整数。

修改单元和原生测试重新编译、静态库重建并重新链接后，5/5定向原生回归7.893秒、
4/4固定编译源码回归50.241秒通过，git diff --check通过。证据见
`build/review/codex-big-result-stage-forest/`；没有全量big导出、全量构建或RSS复测。


### 正常保存的完整树对应（2026-11-14）

ExceptionTreeInput借用显式ResultStageTreeInput（给定方案及实际entry）；构造/校验
调用结束后不保留该借用，fresh TreeFlow拥有重证得到的索引。构造从正常保存森林
取实际syntax；校验从tree.operations的placement反向剥开每个producer的赋值链，
恢复内层原始结果，独立建立物理赋值表，完全不使用构造器返回的对应表。

声明检查之后，正常保存目标通过现有Bind约束核实body私有let和ExceptionSnapshot
身份；同槽多个producer允许复用同一绑定，不同槽/普通结果/参数不能借用它。
每条保存登记OriginalResultDefinition，嵌套保存和普通结果临时赋值通过已验证的
staged_values对应回同一原始结果。原有成员callee仍须以MemberExpr证明Reference。

TreeEdgeFlow只消费剩余旧前缀；TreeOperands为每个原始throw建立正常覆盖并消费
剩余旧copy，来源校验跳过已被正常保存替代的共享赋值。真正的结果定义身份仍由
原始操作校验负责，正常状态、支配关系、handler、值及执行次数仍由公共源流证明。
无效方案报告Snapshot错误，资源/工作预算失败保持各自类型。

新增三种profile的getter/call完整构造、fresh flow/semantics检查，并打印真实函数
供Node执行。1,440场景覆盖初始化/两处读取或调用的异常、undefined异常值、对象/
Symbol返回身份和求值trace；三种负实现分别被168/288/720场景检出。实际树目标改
成参数、两个保存的RHS交换、方案缺失写入均被拒绝。Node属于生成源码差分，不是
Ark或设备验收。证据及生成的result-saves.mjs位于`build/review/codex-big-result-stage-tree/`。

默认求值规划尚未选择此显式路径。big方法3958840的共享调用结果及成员Reference
仍需要共同可用性/次数/效果顺序证明后再融合，不能仅删除SameCatch或单用值检查。

CMake重建相关生产依赖、8项原生测试及abc_structure目标通过；8/8原生回归
20.441秒、4/4固定编译源码回归51.126秒、Node差分和生成模块语法检查通过，新增
CTest已注册。未作全量big导出或RSS复测；没有新增完整记录计数。


### 正常保存下的前缀兼容性（2026-11-14）

完整catch状态与仍须在throw前执行的保存不是同一概念。新增
ExceptionPrefixSnapshots显式区分后者：先VerifyExceptionResultStages，再复用
规范快照索引实现，仅移除Proven正常槽。原有完整快照查询入口保持原义和工作
预算；不以残余快照相等冒充完整槽值相等。

PhaseCorridors的显式正常保存构造入口重证方案，保存残余快照ID及每个操作的
前缀数量。SameCatch仍先检查真实handler，HasCatchCopies和NeedsLocalStage在
此模式报告残余前缀；普通构造入口不启用该语义。该改变不准许复制共享结果、
丢失receiver或越过效果/异常边界；FuseSemantics的单用值等其余证明保持不变。
新增重证的dense reaching facts和快照排序均计入预算，失败时也合并已消费成本。

原生覆盖原始快照不同但全部正常槽已证明、部分未证明仍不兼容、不同handler仍
拒绝、反向编号、循环、预算exact/少一与200/201/400/800几何增长。实际big方法
3958840的ops145/150/153/157在新模式中均无本地前缀并兼容；145/150的融合语义
结果表示仍需顺序证明，153/use151仍拒绝。默认优化样例11/use17同样被拒绝，
handler不同的op19不兼容。这将剩余问题定位到共享结果首次用值保存的共同证明，
不是允许删掉多个use条件。默认规划尚未传入该模式，无新增完整记录。

200/201/400/800前缀索引（含正常保存重证）的工作量121997/123198/267902/583899，
预算字节262853/264035/523829/1045781；倍增小于三倍。CMake相关目标构建通过，
3/3定向原生回归4.546秒、默认/O0边界0.768秒、1,440场景Node差分通过。实际big
与最小样例诊断在`build/review/codex-big-result-prefixes/`；没有全量导出或RSS复测。

### 共享结果候选的原始读取可用性（2026-11-14）

PhaseSnapshotReads在包含全部异常边的原始CFG上复用LT支配分析。规范结果的
所有live需求一次汇总为支配DFS区间极值；操作内还记录最早operand位置，phi
输入位于其incoming边源块出口。候选保存的consumer必须由结果Commit支配，
且其子树覆盖需求极值；同块不得晚于最早需求。别名copy本身不构成语言读取，
其后续实际需求按规范结果归并。索引O(B+E+V+U)，加共同LT成本，查询O(1)。

此索引只检查原始读取的候选可用性，不声称投影后全部读取仍可用；尤其嵌套
子树可能改变语法读取顺序，循环可重复候选而不重复producer。组合规划必须
证明原始效果/次数与输入顺序，最终TreeFlow必须重证真实赋值及所有读取。
未把候选证明当作删除单用值检查的依据，默认路径暂未启用它。

big的153/use151与最小样例11/use17通过；big的receiver143/use149存在更早需求
而拒绝。反向编号、真实copy、两类绕过、phi边、循环和几何预算回归通过。
证据见`build/review/codex-big-snapshot-reads/`；这不是新增完整记录验收。

### 正常保存与共享结果的组合方案（2026-11-14）

PlanResultSavedExpressions现在在原有Composition中使用显式正常保存方案及
PhaseSnapshotReads。普通FuseSemantics仍要求单次规范消费；SavedSemantics仅
在同一graph/plan的读取可用性证明通过时允许共享结果，并要求该边以
kPredicateSnapshot表示。其余观察保留绑定读取，不能再次吸收该producer。

组合仍按原始事件逆序匹配、必须到达路径、真实handler及剩余异常前缀证明。
纯粹的正常控制跳转没有语言效果，显式模式沿用checked模式的共有操作语义
分类。FuseSemantics移除了数值OpId比较；原有CanFuse坐标及Composition事件
顺序才是次序证明。Build仍有既存的编号遍历实现限制，本轮未声称所有编号
重排均能生成方案；新verifier按提议树后序独立验证，不把编号当语言条件。

结果是只读原计划的ResultSavedComposition（roots及typed operand placements）。
VerifyResultSavedExpressions从同一原图重证正常槽与读取可用性，加载给定边而
不重新生成遗漏边，再检查完整树及每条提议边覆盖。根删除、边重复、共享值改
成普通inline、遗漏保存边均拒绝。它尚未替代最终投影后的源码读取/次数验证，
也尚未接入默认恢复；不能将规划证书当作可发布源码。

三种profile的实际字节码导入覆盖基础、copy与纯跳转拆块；额外getter以及不同
handler仍无可用修复。big方法3958840现在形成145/use148、150/use150的inline边，
153/use151的保存边，1个根、3条边并通过独立方案复核。最小默认样例5/8/11
得到对应方案。证据：`build/review/codex-big-saved-composition/`。

## 外部动态语料的异常路径与 Phi 复制（2026-11-29）

`f0892` 方法 `25236` 在原始 PC 410 读取被调用成员，在 PC 503 执行
`CALLTHIS2`。参数内从 PC 433 开始的第一个可选属性读取已可进入现有
相位组合证明。从 PC 467 开始的第二个选择在每条到达边均有两项保留复制。
`v33` 合并选值，其中一个分支在 PC 484 读取可能抛出的属性。
`v34` 的两个输入均通过原始纯复制读取较早的 Phi `v44`。现有选择发现
拒绝有副作用且带多项复制的分支，后续组合被未归属的汇合点挡住。
越过汇合点重读成员会改变 getter 的执行顺序及观察结果。

独立编译的 ES 模块在 `try` 中把两个可选属性连接成成员调用参数，O0/O2
均能由 Claude 基线恢复。给两个可选读取加 `??` 后，两档都报同一种最终
成员引用诊断。仍需核对该夹具最早失败的证明条件。`f0927` 的最终诊断
相同，其参数与复制路径待独立核对。

`v44` 在 catch 入口定义。只允许它作为普通汇合点 `v34`、`v35` 的
身份根时，最终仍在 PC 503 拒绝。`v45` 在下一 catch 入口也携带同一个
值，加入同一份证明后，record `24582` 从拒绝变为完整。可选选值 `v33`
的实际入边及可能抛出的属性读取继续参与原有验证。独立字面量校验使用
已建好的相位支配树和已核验的身份方程检查新增别名。Phi 复制构建使用
已求出的身份和可用性证明校验边复制布局。独立入口仍重新核验提交的计划。

直接投影 catch 别名的初版改变了 5 份已有完整源码。最终顺序优先保留原来
的求值计划，包括已有的异常快照试案。原试案仍无法表达成员调用且在已有
Phi 输入扫描中发现候选时，才使用同一构建器试一次复用 catch 绑定。Phi
复制位置改变后，选择、异常暂存和作用域仍须重新核验。额外试案借用同一
控制流、已核验的支配树和迭代器证明，在原工量内扣除上一试案已用资源。
支配树沿已有 DFS 记录入口能否到达环，无环方法可直接复用这个结论。
`f0892` 目标 record 的 99 次 Phi 可用性检查中有 94 次直接借用支配树，
环求解从直接投影版的 20 次降到 0。保留原试案优先增加了 6 次 Phi 可用性
检查和 6 次身份求解，均发生在本来无法完成的记录上。相关计数见同目录下
的 `catch-count-{before,after,scoped-final}.log`。

单 worker 交错各三次后，`f0724` 的进程 CPU 中位数均约 0.125 秒。
`f0892` 从 0.967 秒变为 1.077 秒，并新增 1 份完整源码。记录见
`bench-phi-focused.log`。

现有相位 Phi 检查同时覆盖普通目标与嵌套 catch 目标。复用需要活跃语言
绑定、共同身份根和支配关系。锚点所在环可再次执行时，每个输入还必须
证明它携带当前激活。绕过锚点、循环重入时缺少输入证明，以及没有源码
存储位置的迭代器临时量均保留其原有处理。已有异常复制单测验证这两类目标、
绕过及异常重入。链式用例验证有当前激活证明时的循环传播。

Release 定向对照覆盖 `f0724`、`f0892`、`f0927` 与 26 份编译夹具，
130 份既有源码逐字节一致。6 项模拟依赖的 `initCache` 检查覆盖 getter
顺序、接收者、属性读取或调用抛出和后续清理。独立编译的 12 份 O0/O2
夹具包括普通 catch、嵌套 catch、循环重新进入、`await` 与 `finally`，
均已通过 8 项逐行为比较。它们是临近形态的行为回归，新增 Phi 投影由
低层变体与 `f0892` 验证。尚无独立源码夹具重现该 record 的完整字节码
结构。清单、对照和行为脚本见 `artifacts/decompile/dynamic-call-reference/`。

## 派生接收者与成员实参（语料回路 第 1 轮 · C04/C13）

1. **共因。** `f1572` 四条先前的 C04 记录通过局部绑定校验后，在成员调用
   报 `kNotInline`、`kRoot`、`kEffectSnapshot`。方法 `5042495` 在原始 PC
   561 检查词法接收者，566 读取实参属性，574 发起调用。旧计划给已初始化
   的接收者读安排了独立求值位置，隔开被调成员读取与实参求值。独立编译的
   O0/O2 提前返回夹具都复现这个拒绝，诊断指向调用 PC 115 / 102。
2. **邻近形态。** O0/O2 都覆盖显式 range、spread、闭包捕获、可能提前返回
   对象和可能抛出的实参 getter。普通异常效果和真正能抛错的接收者读继续参加
   求值顺序验证。`f0927` 方法 `22729` 的 `kCrossRegionValue` 需要另行证明
   跨区域实参。编号 C13 下的自增、计算字段等真实副作用也仍需要各自的证明。
3. **适用条件。** 原始协议已经证明读取值等于接收者，且每条进入守卫的路径
   都已完成绑定时，才允许省略该独立读取。单测同时覆盖已初始化和混合路径，
   验证混合路径保留守卫。O0/O2 行为夹具对照属性、实参和调用顺序、接收者、
   提前返回、原样抛出实参异常、不可调用值以及实参替换成员后的旧调用目标。
4. **共用机制。** 构造器协议直接发布已求出的接收者状态。源码投影沿原工作图
   倒序查找直接成员值的读取到调用区间，区间外保留既有输出。工作操作编号只
   选择哪些已证明不会抛错的读取可省略。调用规划和独立校验仍核对实际值、
   接收者、执行路径和效果顺序。选择只扫描一次操作列表并保留少量守卫编号，
   无需复制邻接关系、重建图或再次求接收者状态。间接被调值和其他未归属的
   实参效果仍使用原有拒绝与诊断。

五个输入的定向对照验证了 4 条原拒绝恢复、235 份既有源码逐字节一致。新恢复
的 4 份源码通过语法检查。基线拒绝和逐记录结果见
`artifacts/build/corpus-c03/`，永久行为回归见 `tests/fixtures/isa/explicit_super_branches/`。

## 多条短路边直达同一 Phi（语料回路 第 1 轮 · C03）

1. **共因。** `f0927` 的 record `21712` 在方法 `22729` 的 PC 19 读取外层成员，
   PC 37、43 各有一个直接进入同一 Phi 的短路结果，另一路在 PC 45 传入正常值。
   PC 49、53 的内层成员调用以该选择值作接收者，PC 60 才调用外层成员。
   旧发现能够识别两个输出值，却只登记两条入边。完整性检查发现三条输入后
   留下未归属的汇合点，最终报外层成员引用跨区域。独立编译的 O2 `async`
   和 `try` 夹具均在相同的 `2/3` 输入证明缺口失败。现有路径中，直接传入
   `??` 的值、同步变体和单层条件实参是已通过的对照。
2. **邻近形态。** O0/O2 行为夹具覆盖等待后返回、显式 catch、计算属性、三个
   谓词组合和不同的回退值。Node 对照覆盖兄弟 getter 顺序、两层接收者、
   计算键、空值、被调目标改写、不可调用以及异常身份。`f0927` 的下一处失败
   `26687` PC 140 中，两个给出相同回退值的路径先进入各自的复制块；这轮仍由
   原控制处理。`f0696` 属于普通求值路径，O0 可选链组合仍报原跨区域拒绝。
3. **适用条件。** 每条共享边都须正好供应一次正常 Phi 复制，读取同一个已核验的
   SSA 绑定并写入同一目标。副本汇合前有独立执行步骤、不同输入值或其他写入时，
   各边的既有执行保持原样。构建与独立验证各自核对现有控制所有者、实际入边及
   复制归属。两个回退值可区分的夹具逐行为检查对应结果，现有拒绝的实参独立
   根效果也继续参与调用引用回归。
4. **共用机制。** 相位选择在现有谓词行中保留共享入边。源码绑定借用原控制计划
   已验的嵌套臂和条件通路。表达式复用同一个已证明的 consequent，逐边在原
   `TreeEdgeFlow` 结算各自的 Phi 复制。异常捕获、调用引用和最后源码校验沿用
   原入口。既有扩展阶段用原实参归属索引确认该值参与尚未闭合的成员引用。
   沿现有谓词链线性走查，无需额外构图、复制邻接表或增加试案。

定向矩阵共 44 份 O0/O2 编译结果，8 份从拒绝变为完整，34 份既有源码不变，
2 份 O0 可选链组合仍拒绝。永久夹具 `phireceiver` 两档各 45 项 Node 行为
对照通过。真实语料对照中 `21712` 越过旧方法，随后在 `26687` 拒绝；五个旧
样本的 250 份完整源码逐字节一致。另一批 30 条 C03 定向复扫状态保持一致。
逐样本和诊断见 `artifacts/build/corpus-cross-region/`。

初版在所有扩展阶段候选上启用，`big.abc` 中 5 份既有源码发生变化，另有
1 条在求值校验拒绝。沿原实参归属收窄接入后，6 条定向重放的状态和源码均与
基线一致。扩展阶段仍恢复同一批 8 份拒绝夹具。

### 分支复制后的成员接收者

1. **共因。** `f0927` 方法 `26687` 在 PC 113、119 派发回退，两个回退经过
   不同的纯复制，另一个分支直接进入汇合点。阶段轨迹显示直接边 95 和复制边
   100、102 均写入 Phi `v11`。原嵌套发现把 PC 127 的属性基值复制和 PC 133
   的 VM 接收者算作两个源码观察，因此排除了直接边。外层 PC 140 的引用从
   此处失去实参所有者。同一份脉络适用于异步和 `try` 中的嵌套成员调用。
2. **邻近形态。** O0/O2 矩阵覆盖不同回退值、不同分支的可抛调用、计算属性、
   空值及 `for…of` 中的调用。三个 O2 分支夹具和一个 O2 循环夹具独立复现
   原跨区域错误，修复后均完整输出。普通直接实参仍覆盖上一轮机制。
3. **适用条件。** 两次 VM 读取须属于同一个待恢复外层实参，内层属性基值与
   VM 接收者须经已有纯复制追根确认为同一 SSA 值。其余实际观察保持可见，
   额外效果仍由原作用域、引用和 Catch 证明核对。Node 对照覆盖两个不同回退、
   getter 及计算键顺序、真正抛出的回退异常、接收者身份和迭代器关闭。
4. **共用机制。** 嵌套选择继续逐边归属原 Phi 输入。接收者判定复用同一个
   `IsMemberReceiver`，扩展阶段在必要时借用纯复制追根，普通路径保留原检查。
   每个 Phi 的观察结论记录在已有输入计数项，多个入口只核对一次。无需构图、
   复制邻接、求新的身份图或增加求值试案。生成的嵌套条件仍走原控制及实参
   校验，保留各枝真实回退值。

`DownloadManage` record `21712` 已完整输出并通过语法检查。五个动态输入的
250 份既有源码逐字节一致，另抽查 30 条 C03 状态稳定。24 份编译矩阵中
4 份从拒绝变为完整，其余 20 份源码一致。永久夹具两档各通过 80 项行为对照。
证据见 `artifacts/build/corpus-copy-arms/`。

## 带内部选择的短路谓词（语料回路 第 1 轮 · C03）

1. **共因。** `f0927` 的 `TreeNodeResource` record `45346` 在方法
   `45867` 的 PC 33 读取成员，PC 756 才调用。实参中嵌套对象的
   `path` 字段在 PC 333 接收三路 Phi。两条短路边去同一个回退块，
   其中第二个测试在运算之前先结束一个独立的可选链。旧发现只在
   已内联的谓词树查这个选择值的唯一消费者，漏掉已索引的保留前缀。
   即使识别两个测试共享回退，使用平面臂证明仍漏掉正常臂中的部分
   选择。首次失败因此发生在相位选择发现，字段效果序列无法穿过
   该汇合点，最终报告调用引用跨区域。独立 O0 夹具复现同一拒绝，
   移去复合谓词后的对象字段在基线已可恢复。
2. **邻近形态。** 34 份独立 O0/O2 编译结果中，单层对象、嵌套对象
   加等待字段、嵌套对象加尾随实参的三个 O0 变体恢复。基础字面量、
   计算成员及相邻实参成功样本作为对照。对应 O2、取反后交换臂的编译
   变体，以及带独立逗号效果的嵌套臂仍有拒绝。需先识别这些结果中
   的实际选择和效果所有者，再决定能否复用本修复。
3. **适用条件。** 内部选择完整覆盖自己的 Phi，输出只有一个已证明
   的谓词消费者。后续测试须在原路径上消费这个值，且另一条边实际
   到达同一个回退。正常臂中的选择仍须在原入边上证明覆盖、执行次序
   和异常去向。永久夹具将 getter 返回值在不同访问间改写，分别从
   callee、三个 getter、长度读取、所选值、前后字段、尾随实参及调用
   抛出，并检查接收者、callee 被替换时的原调用目标、继承 setter 与
   own 属性描述符。原 TDZ 反例继续完整拒绝。
4. **共用机制。** 两个发现入口均查询同一个谓词消费者索引。
   当共享回退的平面证明无法接纳另一臂时，立即对同一候选使用已存在
   的嵌套证明，复用现有快照、控制和 Phi 数据。只在已有复合谓词候选
   的平面形态未闭合时进行这次检查。后续仍由原字段森林、调用计划
   和独立校验核对顺序，不新建图、保存图副本或引入求值试案。

五个动态输入复验共 295 条记录，包括 `f1572` 的 40 条切片。
`TreeNodeResource` 是唯一状态变化，251 份已有完整源码同路径、逐字节
一致。新源码通过模块语法检查。可复现 O0 夹具和 Node 对照在
`tests/integration/fixtures/literal_field_forests/`，阶段证据和编译矩阵
在 `artifacts/build/corpus-tree-node/`。

### O2 共用立即数的短路谓词

1. **共因。** O2 将同一个数字 `0` 置于第二个短路测试的执行路径，
   同时让该测试的比较和后续的所选臂使用这个 SSA 值。旧逻辑把这一
   纯值作为必须独立排程的多用快照。第一次失败发生在复合谓词沿
   原始正常边查找续接测试时。O2 还会把布尔值先汇入 Phi 再测试，
   该链仍由原选择发现处理。跳过快照做候选实验能识别完整区域，
   但如果保持原值绑定，字段和调用的独立效果校验仍会拒绝发布。
2. **邻近形态。** 对照 34 份独立 O0/O2 编译结果。四份已知拒绝的
   O2 变体恢复，分别覆盖单层对象、嵌套对象和等待字段、反向谓词
   极性以及尾随实参。16 份既有完整输出逐字节一致。O0 的反向
   极性及带独立逗号效果的变体仍有拒绝。反向 O0 的正常臂完整汇入
   `v30` 后经纯跳转向字段 Phi `v31` 转发，需要核对现有选择证书
   在独立汇合点之间的交接。
3. **适用条件。** 使用 `ImmediateCopyOperand` 核对无效果、无异常、
   有语言值的立即数复制，且现有归属还不能消费该多用快照。旧的
   字面量证明和独立校验在每次观察位置使用原值。布尔测试、
   属性读取、接收者调用及转换都留在原来执行的路径内。Node 对照
   覆盖重复 getter、长度转换的 `valueOf`、转换或 getter 抛出、
   短路跳过后续动作、替换被调属性，以及 own 写入避开继承 setter。
4. **共用机制。** 复合谓词发现只在已有归属无法跨过立即数时提出
   复用。先沿已有的相位边识别共享回退及完整选择，成功后才把
   成员实参候选写进已有的 `LiteralPlan::repeated_immediates`。表达式和
   独立 verifier 使用同一个立即数证明。草案状态最多占线性空间，
   只在确有阻塞的候选中分配，无需建图或再次发现同一候选。

初版对扩展域中的所有多用立即数生效，`f0927` 和 `f0936` 各有一条
已完成记录退回拒绝，`big.abc` 有 13 条退回拒绝和 8 份源码变化。
改为登记实际阻塞复合谓词的立即数后，五个
动态输入的 295 条记录状态不变，252 份完整源码逐字节一致。单层
夹具中值流、求值排程和恢复证据位于 `artifacts/build/corpus-selection-o2/`。
