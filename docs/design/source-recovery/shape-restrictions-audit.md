# 按用户要求进行的恢复条件审计

## 已知容量的异常槽越界与闭包近似（2026-12-10）

1. **共因。** 两份 `CloneRecoverBase` 的辅助闭包在 PC 3972 合流后，于
   PC 4105 读取槽 1；异常来路选择 PC 411 创建的单槽帧。旧
   `SelectFrameReads` 已证明普通绑定并定位物理越界，却只交给前缀截断。
   独立 O0/O2 缺少异常弹帧的夹具也在同一槽范围证明上截断；新测试要求
   近似尾部时，旧实现明确失败 `source_status 4 != 5`。
2. **其他出现位置及先前覆盖缺口。** 与 `loadActivities` 共用“普通绑定假设”
   的输出表示，但第一义务不同：前者是异常链不唯一，当前是固定选择的已知
   槽越界。最初接通普通 view 后仍失败，是闭包 handoff 仅接纳已有 iterator
   close 来路，未消费已证明的槽范围事实。现让该 handoff 消费同一证据，
   不重新判断 PC 或错误文字。O0/O2 变体覆盖默认值、逐次循环捕获兄弟函数及
   二者组合；常规无异常改造输入继续完整恢复。
3. **可复用条件。** `RepresentativeBindings` 的普通绑定 view 成功，帧状态
   回放将读取定位到实际本地分配，`EnvironmentIndex` 给出确切容量且槽号越界。
   源码家族仍独立验证标量控制、捕获、写入、签名、接收者和求值次序。输出
   沿异常帧路径采用普通绑定，并非为越界读取定义语言行为。没有有效普通
   绑定或容量未证明时不授予近似。夹具保留八组未恢复前缀及两个交叉来路反例；
   152 组原有轨迹和 32 组近似尾部检查通过，包含正确接收者、返回和 `[0,1,2]`
   闭包值。见 [夹具](../../../tests/integration/captured_slot_prefix.mjs)。
4. **共享机制及未解决部分。** 槽位证明仍归现有帧回放/环境索引所有，
   `ConditionalFrameBinding` 同时携带首个读取 PC 和 `FrameSlotRangeEvidence`，
   使用与多状态近似相同的打印、状态与清单路径。`ProveCloseFrameSelection`
   不再尝试给近似假设签发精确帧选择，`RecordCloseFrames` 继续明确拒绝该假设。
   无新增拓扑、复制或求解。两条真实方法各 11 组 mock 行为通过；不是 Ark
   越界访问实测。其他成员源码逐字节不变；目标由保守前缀输出切回普通完整
   语句化，因此临时变量布局变化属于既有打印规则。精确的状态相关本地帧恢复
   仍未解决，不因近似尾部有源码而关闭。


## 多种异常帧读取的默认近似恢复（2026-12-10）

1. **共因及首个失败义务。** `loadActivities` 在 PC 92279 合流不同物理帧，
   `ProjectRenewedFrameReads` 于 PC 97901 发现普通链固定、异常链不唯一。
   更正此前“一次弹帧可正常读取”的判断：创建者 6754975 的模块帧只有五槽，
   一次弹帧却读取槽 6；两次弹帧读取 GlobalEnv 的内部值。固定版 Ark 的
   `LexicalEnv::GetProperties` 经 `TaggedArray::Get` 进行断言／原生读取，不能
   据此制造一个 JavaScript 返回值或异常。用户明确接受近似，并要求默认行为。
2. **其他触发方式和覆盖边界。** 旧完整草稿遗漏整段方法，旧正式结果在该读取
   处截断。新的完整方法回归在旧产物的 `UNRECOVERED` 上失败。除了原记录，
   O0/O2 独立数值循环捕获及数值循环/迭代器组合保持精确恢复，24 组 Node
   轨迹一致；嵌套捕获迭代器/await 的两档变体仍先失败于普通 renewal 义务，
   不进入近似分支。见 [边界夹具](../../../tests/integration/approximate_frames.mjs)。
   独立小夹具尚未复现“普通拓扑已证明、异常读取多状态”的正例，此项仍开放；
   后续应缩减原记录的双层关闭及跨处理器转发，不能把相似的 renewal 拒绝算成
   同一原因。近似不等于运行时原生故障验证，也不证明全部异常选择
   都越界。不能把本记录的五槽容量或 PC 写入生产判定。
3. **适用条件。** 默认类成员的部分恢复已经通过 `ProveEnvironmentRenewal`
   和 `EnvironmentRenewalEvidence` 的普通声明拓扑检查；帧回放必须给出类型化
   `kFrameSelection` 读取缺口。其他拒绝、写入义务、未知槽容量和资源故障不能
   仅凭“无法恢复”进入此分支。整个方法继续通过现有标量控制、求值、闭包、
   签名和源码树检查。近似假设是沿异常帧路径仍采用普通声明绑定，它可能改变
   这些路径的读取结果与后续行为，不声称等价模拟 Ark 原生故障。
4. **一个共享机制及保留问题。** 继续使用既有帧回放、续接分区和声明拓扑，
   不新增图、求解器或按 PC 分支。首个缺口 PC 随 `ConditionalFrameBinding`
   传入打印器和清单，公开标为 `APPROXIMATE`；严格完整验收仍失败。
   物理帧多状态的精确源码表示仍未解决，近似状态不清除此义务，也不把该假设
   转为 `RecordCloseFrames` 证明。正常路径与可恢复尾部的行为由
   [单记录回归](../../../tests/integration/recent_activity_prefix.py) 和
   [行为检查](../../../tests/integration/recent_activity_approximate.mjs) 验证。


## 多种异常帧选择的部分源码边界（2026-12-10）

1. **共因及首个失败义务。** `6755845/loadActivities` 的普通绑定推导在
   PC 92279 的异常帧合流失败。已有 `ProjectRenewedFrameReads` 沿同一原始
   相位图回放，到 PC 97901 时异常状态不再有唯一帧链，不能发布一个替代值。
   本次不改变这个值证明，而是把首个无法表示的读取交给已有的缺口恢复。
   缺口前的控制流、关闭续接、异常目标及源码树仍须重新验证。
2. **其他触发方式及旧覆盖缺口。** 默认形参和携带循环闭包的函数族原先在
   缺口发布前被直接拒绝。O0/O2 小夹具分别加入默认参数、带逐次迭代捕获的
   兄弟函数，以及两者组合。撤回函数族改动时，兄弟闭包变体返回
   `FamilyTreeError::kContext`；恢复后保留 `[0, 1, 2]` 三个独立捕获值。
   默认参数检查显式参数与 `undefined`、函数 length、正常完成和逐效果抛错。
   [夹具与反例](../../../tests/integration/captured_slot_prefix.mjs)。
3. **可复用条件。** 普通状态的帧链固定、异常状态存在但不唯一，观察必须是
   词法读取，并有已验证的普通声明拓扑。这里只确定部分恢复边界，不把某个
   见证当作所有路径的值。截断工作体必须独立通过原有恢复校验。默认签名须
   先通过已有分相签名及树语义验证；携带绑定的函数族须在替换缺口前通过
   `VerifyFamilyWrites`。已有交叉来边反例继续拒绝，缺口后的调用不能发布。
4. **共享所有者和未关闭问题。** 物理帧路径仍由
   `AnalyzeEnvironmentCaptureTransitions` 所有；文件阶段复用已有前缀构建，
   函数族复用原写入证明一次，不增加另一套拓扑或求解器。把验证用退出替换
   成缺口时清除 flow、ABI、source 和整个函数族的完整写入凭据。
   [实现](../../../src/source/phased_method.cc) ·
   [函数族证明](../../../src/source/family_tree.cc) ·
   [单记录回归](../../../tests/integration/recent_activity_prefix.py)。
   **完整恢复仍未解决：** PC 97901 的不同异常帧选择、单次和双次弹帧的后续
   值与效果，以及跨处理器的状态保持仍需统一表示。独立小夹具验证了前缀与
   默认参数/循环捕获组合；多种异常深度本身目前只有真实记录的直接复现，
   仍需一份可端到端验证的独立多深度夹具。没有将原生 VM 故障替换为 JS 返回。


## 多层条件选区中的内层调用依赖（2026-12-09）

1. **共因。** `GroupChatSettingsViewModel.mjs` 方法 `3483236` 的内层调用在 PC `706`，
   中间可选读取和外层空值回退分别在 PC `720` 和 `745`。统一异常快照后，三个局部
   证明均通过。依赖闭合只承认调用的直接父组，因而删除了具备同一执行根的整个家族。
   [原始依赖与闭合 trace](../../../artifacts/decompile/main-goal-group-chat-uniform-stage-probe/dependencies.log)
2. **等价形态与反例。** O0/O2 夹具覆盖多一层可选读取、同一调用的两个和三个实参，
   用真实捕获状态核对 await、读取、调用和抛错顺序。将状态写入内层参数的反例
   在属性读取与调用处具有不同的捕获状态，仍保留已有的调用引用拒绝。
   [行为回归](../../../tests/integration/phased_nested_predicate_scope.mjs)
3. **适用条件。** 已验证调用和被借用的成员读取必须是同一对确切操作；调用与依赖
   共享执行根，内层选择的范围包含于实际触发依赖的选区，并处于同一调用前缀范围。
   原始前缀区间与异常阶段继续分别证明原读取和调用的执行位置。
4. **所有者。** `OperandSelections::CloseDependencies` 借用 `ClosedScope` 已用的选区
   区间判定包含关系。每条依赖保留实际检查的选区，包含查询为常数时间，发现和回放
   共用此证明。 [实现](../../../src/source/phase_selection_operands.cc)

## 条件实参中较早求值的祖先操作数（2026-12-09）

1. **共因。** `CircuitSettingsPage.mjs` 方法 `3849685` 的成员查找在 PC `937`，
   较早的下标基值读取在 PC `963`，PC `1030` 在可选链之后完成该下标访问，
   PC `1048` 调用方法。引用前缀通过区间检查，该基值随后因被归入选区前缀
   而在选区作用域检查被拒。固定前端在 O0/O2 下也能复现带效果的基值及同一
   实参中的相关拒绝。 [首个作用域拒绝](../../../artifacts/decompile/main-goal-circuit-settings-candidate-trace/closed-scope.log)
2. **等价形态与反例。** 用动态键读取基值、具名属性读取、多层提前求值和
   首个实参中的写法验证顺序。行为对照检查选区的两个结果、方法只读取一次、
   接收者身份及每处抛错的传播。把基值保存移入下标会先读取尚未初始化的临时值，
   该反例与原始轨迹不同。 [行为回归](../../../tests/integration/phased_eager_argument_order.mjs)
3. **适用条件。** 选区的用点沿已验证的 eager 操作数到达该调用的同一实参；
   较早值只有一个可组合的用点，且在相应祖先处位于选区用点之前。原始区间依次
   验证前缀事件和异常阶段。跨调用、借用原生字面量内部或需要快照的祖先由各自的
   组合证明处理。
4. **所有者。** `OperandSelections::Prefix` 复用既有 inline 用点和求值语义，
   按祖先层次和各消费者的用点顺序登记原始操作数。按需查询每条实参路径，
   回放和树校验复核发布的准确用点。 [实现](../../../src/source/phase_selection_operands.cc)

## 内层调用与挂起执行根（2026-12-09）

1. **共因。** 条件值进入内层成员调用的实参，而整组执行根是挂起表达式。
   新加入的内层引用证明只核对至调用结束。选区发布后，独立流验证发现
   原分支跳转的语句锚点与挂起布局不一致。原有 O0/O2 嵌套 await 回归
   已覆盖后置实参、有条件的成员读取及其求值次序。
   [首次拒绝与边界追踪](../../../artifacts/decompile/main-goal-nested-await-sequence/trace.log)
2. **近邻与反例。** 同步链式调用、内层调用的结果先绑定、嵌套空值读取
   以及原来无法共享异常阶段的用例继续通过各自的行为或拒绝对照。
   `big.abc` 两条既有调用前缀回归和 await 选区回归通过。
   [定向结果](../../../artifacts/decompile/main-goal-nested-await-validation-debug/results.json)
3. **适用条件。** 执行根的共用求值分类为挂起时，内层引用发现保留原有的
   挂起选区路线，该路线仍独立检查阶段、异常状态和成功恢复后的顺序。
   需要在挂起执行根发布新内层前缀的形态仍缺少覆盖恢复边界的证明。
4. **所有者。** `OperandSelections::NestedReferenceArgument` 在发现和回放时
   都通过 `DescribeEvaluation` 判断同一个执行根，流验证保持独立。
   [实现](../../../src/source/phase_selection_operands.cc)

## 链式调用内层实参的条件值（2026-12-09）

1. **共因。** `DeCAuthVerifiableModel` 方法 `9069115` 先在 PC `548` 查找
   内层方法，再求条件实参，最后在 PC `628` 以原接收者调用。求值索引同时保留
   了内层实参的用点和后续调用的执行根。`OperandSelections` 原来要求两者的
   调用相同，使引用留成跨区域临时值。O0/O2 的链式调用和先给结果取名的写法
   都在首次发布检查以同一调用引用义务拒绝。
   [基线拒绝和位置对照](../../../artifacts/decompile/decauth-inner-call-checked/)
2. **近邻与反例。** 条件值直接用作实参、去掉后续调用和在两次调用之间加入
   独立效果，三种写法在 O0/O2 改动前已完整，72 份调试制品逐字节一致。
   行为回归比较 getter 替换已读取的方法、字符串转换抛错、接收者身份和后续
   调用的执行次序。原有 catch 状态改变的拒绝夹具继续覆盖独立异常阶段。
   `ApCustomSkinComponentProvider` 还有一条内层前缀无法独立证明的路线，
   放回原实参组合后，源码、声明、元数据和两份位置映射与基线逐字节相同。
   [行为回归](../../../tests/integration/phased_nested_call_scope.mjs)
   [两个真实记录的回归](../../../tests/integration/big_checked_call_prefix.mjs)
3. **适用条件。** 内层成员引用须仍待恢复，内层实参用点须属于同一已校验的
   执行根。从运算 Commit 到内层调用的区间还须满足现有效果所有权和异常状态
   检查。条件合流到运算的后续操作数由原有 `LaterOperands` 校验。不同异常阶段
   的链式嵌套及构造调用需要各自已有的证明，本次未扩展其覆盖。
   候选前缀拒绝时由原有操作数路线继续验证，已经证明的外层组合仍可发布。
4. **所有者。** `OperandSelections` 复用 `IndexPhaseInlineRoots` 的用点和
   执行根、`ReferenceInterval` 的区间事实及原 `CallPrefix`。发现与独立重放
   使用同一组前提，复验仍检查每个异常出口和操作数的所有权。新增的是对已有
   索引的查询，没有新建图或新增求解器。
   [调用引用和后缀检查](../../../src/source/phase_selection_operands.cc)

<a id="predicate-before-member-lookup-2026-12-08"></a>

## 先于成员查找的谓词读取（2026-12-08）

1. **共因。** `phireceiver-o2` 的 `loopReceiver` 在查找调用方法前
   获取可选接收者的输入。当调用组合吸收查找后，谓词效果序看不到该
   边界，导致首次发现保留读取而组合后复验重新领取它，最终在独立
   区间检查失败。
   [谓词发现与复验轨迹](../../../artifacts/build/main-recovery-focused/phireceiver/prefix-fail.log)
2. **近邻与反例。** 同源码的 O0 档已经通过。夹具还覆盖同步 catch、
   等待、计算成员键和不同回退。getter 改写调用目标、属性抛错、
   不可调用和迭代器清理的轨迹都与原源码作对照。独立逗号效果仍拒绝。
   无成员引用的可调用值及复合条件后续测试的跨边界路线未在本项扩展。
3. **适用条件。** 消费者的原始成员查找已知时，以现有 Commit 支配
   关系判断该读取是否必须完成在查找之前。原有保留绑定规则确认其值
   在查找和谓词处都可用。其他谓词输入继续按原有顺序和异常义务验证。
4. **所有者。** `OperandSelections::PredicatePrefix` 在发现和重放
   共用已验证的效果序、成员引用及保留绑定，不增加图或求解。最终
   `Composition` 仍独立核对回放区间。定向真实记录的构图和求解计数相同。
   [匹配夹具](../../../artifacts/decompile/main-phireceiver-matched/results.json) ·
   [真实记录对照](../../../artifacts/decompile/main-phireceiver-f0561-parity/results.json)

<a id="nested-later-predicate-2026-12-08"></a>

## 后续实参中的嵌套谓词选区（2026-12-08）

1. **共因。** 成员引用的后续实参回放可以跨越已验证的选区汇合点。
   真样本中，空值选择作为加法的操作数已绑定到后续实参，但其谓词
   里的可选读取尚未登记。回放在可选分支停下。API 24 SDK 的最小
   O2 夹具以同一 `kLaterEdge` 拒绝。原回归中的直接后续实参和只含
   并列选择的操作数已有独立登记，覆盖不到谓词子组。
   [真样本追踪](../../../artifacts/decompile/main-f0561-video-card-groups/trace.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0561-video-card-sdk-baseline/O2/manifest.json)
2. **近邻与反例。** 命名和计算属性两种可选读取均置于 `??` 和字符串
   加法中，覆盖 O0/O2、空接收者、getter 抛错、计算键、值强制转换、
   词法 catch 和 await 拒绝。后续 getter 替换外层方法时仍使用原成员
   引用。已验证的并列选择和直接实参路径参与定向回归。尚未验证其他
   控制路线中缺少已完成实参区间的选区。
   [集成行为对照](../../../tests/integration/later_literal_arguments.mjs)
3. **适用条件。** 子组须先通过自己的区间检查，并继承家族已证的实参
   用点和执行位置。回放仅在该用点晚于原实参、异常分派相容且从原分支
   进入时跳到其汇合点。分支和谓词操作仍接受顺序检查。子组失效时，
   现有双向家族依赖使引用回放的证明一同失效。
4. **所有者。** `OperandSelections::CheckAll` 用原工作队列处理家族，
   复用 `LaterSelections` 的实参槽登记各个已完成的决策。每个组和每条
   现有父子关联只入队一次。作用域校验与依赖闭包仍独立核对，发现和
   复验走同一套规则。无新图、邻接复制或重复求解。
   [实包及位置对照](../../../artifacts/decompile/main-f0561-video-card-final/results.json)

<a id="nested-later-field-argument-2026-12-08"></a>

## 后续实参内的嵌套对象（2026-12-08）

1. **共因。** 内层成员引用已经有外层表达式中的求值用点。旧字段发现只在
   该内层引用还保存为根时允许新建字段证明，外层后续实参回放也只认
   直接收到对象的调用。真实记录与 O0/O2 的 await 夹具都复现后续
   实参的效果拒绝。接上内层查找后，第一处未归属的效果从全局读取移到
   对象分配，确认两个阶段的证明要同时闭合。
   [真实记录追踪](../../../artifacts/decompile/main-f0561-experts-trace/trace.log) ·
   [直接重放的对照](../../../artifacts/decompile/main-f0561-experts-discovery-experiment/sdk.log)
2. **近邻与反例。** O0/O2 覆盖内置和参数上的成员查找、直接传对象、
   直线字段与分支字段、外层 await 及提前保存的值。getter 替换已取得
   的任一调用方法时，调用继续使用原引用。各字段读取、方法、外层
   Promise 拒绝分别注入异常，比较顺序、两级接收者和 catch 结果。
   [集成夹具](../../../tests/integration/later_literal_arguments.mjs)
3. **适用条件。** 新候选必须处在原成员查找的确切内联用点，并已有外层
   表达式中的原求值用点。字段范围须经独立检查并发布；外层回放只在原内联链
   指向较晚的确切实参时跳过该范围。其他事件和嵌套调用继续执行原
   顺序与异常核对。
4. **所有者。** 字段证明沿用 `IndexLiteralFieldCandidates` 和原重放；
   `CompletedFieldArgument` 消费已发布的字段边界，`InlineInput`
   沿用现有用点索引识别外层参数。后续实参回放和发布复验共用同一条
   路径。没有新增控制图、邻接复制或求解入口。
   [实包及位置对照](../../../artifacts/decompile/main-f0561-experts-verified/results.json)

<a id="checked-predicate-reference-2026-12-08"></a>

## 条件实参中的带守卫谓词调用（2026-12-08）

1. **共因。** 分相组合已证明谓词的成员读取、TDZ 实参和原调用，但
   发布后只为直接实参及 Phi 臂启动选择发现。外层调用的前缀也只借用
   普通组合及已保存结果，因而在原谓词成员读取处拒绝。真实记录和
   O0/O2 夹具在同一前缀义务拒绝。
   [真实记录与 SDK 追踪](../../../artifacts/decompile/main-f0555-n2-composition-trace/) ·
   [基线夹具拒绝](../../../artifacts/decompile/main-f0555-n2-publication/baseline-checked-argument.log)
2. **近邻与反例。** 永久夹具涵盖带守卫成员谓词、普通函数谓词、保留
   参数的条件臂和迟初始化的接收者。替换已取得的外层方法后仍调用原方法；
   接收者和实参分别处于 TDZ 时，内层 getter 是否执行由原先的求值
   顺序决定。原生无保护路线的已完整输出也参与定向对照。
   [行为对照](../../../tests/integration/nested_checked_argument.mjs)
3. **适用条件。** 谓词须通过现有内联用点消费已证明的成员调用，调用结果
   在条件入口可用，原始异常分派和局部阶段仍由前缀验证。独立结果或
   未通过顺序与快照验证的调用不能作为谓词前缀。
4. **所有者。** 普通与带守卫的 `Composition` 使用同一个
   `ExposesReferencePredicate`。选择前缀消费已验证的组合根，经同一个
   `ReferenceCommit` 验证提交再交给后续选择与树检查。沿用原图、已登记
   的组合根和现有异常状态，无新增控制图或求解器。
   [四个同模块副本的输出](../../../artifacts/decompile/main-f0555-n2-verified/results.json)

<a id="nested-checked-suffix-2026-12-08"></a>

## 条件操作数后的 TDZ 读取（2026-12-08）

1. **共因。** 分相组合已证明从选择合流到闭包读取、守卫、运算和成员
   调用的后缀，但只记录调用直接实参的合流。真实记录与 O0/O2 夹具的
   选择都落在运算操作数。O0 还使用了已在原消费者中内联的单值搬运。
   [真实记录追踪](../../../artifacts/decompile/main-f0536-home-guarded-trace/real.log) ·
   [O0 搬运追踪](../../../artifacts/decompile/main-f0536-home-o0-trace/o0.log)
2. **近邻与反例。** 集成测试对照已保存的独立选择、直接实参、守卫
   位于条件值前后的等价运算，以及替换已查得的成员、转换和属性异常。
   早期调用中，守卫在条件之后才执行时能先观察条件，次序相反时
   TDZ 路径不观察条件。接收者和原异常处理器均参与行为比较。
   [独立编译与行为对照](../../../tests/integration/nested_checked_argument.mjs)
3. **适用条件。** 后缀必须返回该用点的原合流，外层引用的参数槽由
   已有内联用点索引给出。原引用前缀与后缀继续各自证明求值次序及
   catch 状态。现有表示只支持每个外层引用一个组合接缝，多接缝候选
   保留原安排。
4. **所有者。** `Composition` 以反向事件区间确认接缝及其运算用点，
   `OperandSelections` 校验前缀及实际选择，发布检查用同一个合流和
   外层实参重新验证。共用原图、内联索引及异常状态，无额外图或求解器。
   [36 组 SDK 配置](../../../artifacts/decompile/main-f0536-home-sdk-cut-v2/results.json)

<a id="captured-postfix-across-conditional-operands-2026-12-08"></a>

## 带条件实参的构造器内后置更新（2026-12-08）

1. **共因。** 普通求值已找出捕获变量的原始加载、转换、更新和写回，
   但由于旧结果的消费者在后续实参的分支之后，就保留了单独的旧值保存和
   写回。外层成员引用无法把这组独立效果接入构造器的第一个实参。
   真实方法与 SDK O0/O2 的参数构造器、普通导入和懒导入版本都复现
   了这一断点。分相路线的 try/catch 对照已完整。
   [原区间和捕获证明](../../../artifacts/decompile/main-f0508-planet-area-numeric-trace/)
2. **近邻与反例。** 夹具覆盖具名调用、计算键、`++`、`--`、受保护
   的构造器，以及更新后绕过构造器的提前返回。数字转换替换已取得的
   调用方法时，原接收者和方法仍需保持。提前返回仍保留已经发生的
   更新，随后的调用能观察它。转换、可选读取、构造与调用均分别注入异常。
   [384 组行为对照](../../../tests/integration/postfix_assignment_retry.mjs)
3. **适用条件。** 局部更新已有相同词法槽及唯一旧值使用的证明，消费者
   才可以作为跨块候选。原更新区间必须仍能在原实参顺序下完整重放，
   拒绝后由已有的语法回退保留分开的更新。普通路线的更新自身跨块情况
   仍需现有局部构造义务或独立的跨块更新证明。
4. **所有者。** `CellPostfixAt` 提供局部捕获更新，`BuildEvaluationAttempt`
   借用既有读者链提出准确使用点，逻辑实参区间和恢复流独立校验发布。
   已有异常路线继续使用其成功提交与状态校验。没有复制控制图或新增求解。
   [定向制品与计数](../../../artifacts/decompile/main-f0508-planet-area-verified-target/results.json)

<a id="private-array-cursor-2026-12-08"></a>

## 展开接收者的私有数组游标（2026-12-08）

1. **共因。** 普通选择区间回放把已有数组证明的游标读取计为独立效果。
   这个额外效果让数组构造结束至成员读取之间出现空隙，阻断了原调用引用。
   `ThirdSelectPhotoGridBase.ets` 的 PC `294` 和独立 SDK 夹具都复现
   了相同的区间拒绝。相同实参使用普通外部接收者时区间已成立。
   [实际区间与 SDK 对照](../../../artifacts/decompile/main-f0508-grid-base-normal-trace/)
2. **近邻与反例。** API 18/24 的 O0/O2 行为测试覆盖展开后追加、计算
   成员键、条件或空值实参、迭代器异常和已取得方法的替换。外部显式读取
   `.length` 时，方法 getter 修改的长度必须能被随后的实参读取观察到。
   另一个对照在方法读取前观察长度，验证该调用仍在原位置。
   [648 组新增行为对照](../../../tests/integration/literal_member_receiver.mjs)
3. **适用条件。** 事件必须由数组构造证明发布为 `kArrayCursor`。数组
   的真实展开、构造和值读取仍保留原顺序。去除游标的独立计数后，原成员
   位置、真实操作之间的连续性和唯一消费仍由区间校验负责。
4. **所有者。** 数组初始化的用点普查区分私有游标和可观察的长度值，
   `VerifyArrayInitializationStructure` 重放构造。普通逻辑区间的构建
   与独立复验共用 `Events`，消费同一份类型化放置，沿用现有图、索引和
   求解入口。此前分相对象字段的数组用点证明由既有夹具复验。
   [定向回编、位置及计数](../../../artifacts/decompile/main-f0508-grid-base-verified-target/results.json)

<a id="selected-array-object-fields-2026-12-08"></a>

## 条件数组展开作为对象字段（2026-12-08）

1. **共因。** 分相选择已把合流值交给字段。先前对象效果投影只将数组步骤
   归给直接字段输入，遗漏了已经归属同一字段的数组 Phi 臂。展开仍作为独立
   事件，导致分配及每次定义之间的区间证明拒绝，调用最后缺少完整实参。
   真实记录与 O0/O2 夹具均在对象区间证明重现同一缺口。
   [旧对象区间](../../../artifacts/decompile/main-f0508-reminder-object-trace/real.log) ·
   [旧夹具区间](../../../artifacts/decompile/main-f0508-reminder-object-trace/O2.log)
2. **近邻与反例。** 夹具验证保护区、await 后的双数组臂、提前构造且被外部
   观察的数组。比较先取方法、数组迭代、字段读取、调用接收者以及相应的异常
   处理。独立生成的探针还覆盖赋值、对象元素和两条编译器 API 路线。
   展开内部的短路选择在 O2 只有内层选择，外层区间仍无证明。
   [行为对照](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [未闭合的嵌套形态](../../../artifacts/decompile/main-f0508-reminder-nested-contrast/nested-phased-24-O2.log)
3. **适用条件。** 数组初始化证明必须存在，分配值的放置必须对应已封闭选择的
   原始 Phi 用点。原字段前驱、确切消费、值可用性和原 catch 的验证仍须全部
   成立。提前构造并观察的数组保留原顺序，不把其构造复制进字段。
4. **所有者。** `Owners` 沿用现有的数组步骤与选区用点构造所有权投影，
   构建与发布复验均在 `Objects` 消费同一映射。独立数组回放仍核对展开、
   游标和写入。无需新增索引、控制图或求解入口。
   [匹配计数与位置](../../../artifacts/decompile/main-f0508-reminder-verified-pair/results.json)

<a id="ancestor-earlier-argument-2026-12-08"></a>

## 嵌套调用前的较早实参（2026-12-08）

1. **共因。** 内层普通调用已证明两层选择，其中选中的值只用于
   原实参。外层成员引用的旧快路径只认内层查找自身的效果，因而
   略过了原调用较早实参的有序读取。真实样本在 PC `186` 的查找
   与 PC `200` 的 `String` 读取之间有 PC `194` 的字段读取。
   SDK 类夹具在 O0 还会在后续实参分别暴露同一前缀缺口。
   [旧区间追踪](../../../artifacts/decompile/main-f0508-form-controller-ancestor-trace/trace.log) ·
   [旧引擎夹具](../../../artifacts/decompile/main-f0508-form-controller-fixture-tests/baseline.log)
2. **近邻与反例。** 夹具覆盖可选对象读取、计算属性、独立的早期
   实参、后续 await 和 finally。早期实参替换外层方法、可选读取
   替换内层函数时，已取得的两个调用引用都应保留，并保留各自的
   抛错顺序。已有实参改写异常状态的反例保持拒绝。
   [集成夹具](../../../tests/integration/phased_ancestor_call_prefix.mjs) ·
   [SDK 区间](../../../artifacts/decompile/main-f0508-form-controller-sdk-interval-proof/class.log)
3. **适用条件。** 已验证内层调用必须是外层确切的实参。读取、
   实参和调用仍须满足原异常阶段条件。较早实参必须在原位置有唯一
   的源码用点与有效快照。阶段分离仍执行原有前提和后缀检查。
   本次变化没有为跨 catch 的调用或未证明的前缀引入新路线。
4. **所有者。** 祖先成员引用复用 `AncestorPrefix`、原实参索引和
   `Prefix`。区间已有证明时直接消费；需要较早输入时沿候选的原
   前缀复核，不重建控制流。既有选区回放独立检查发布的引用及用点。
   [原记录区间](../../../artifacts/decompile/main-f0508-form-controller-interval-proof/record.log) ·
   [最终定向对照](../../../artifacts/decompile/main-f0508-form-controller-neighbors/comparison.json)

<a id="original-phi-arm-reference-2026-12-08"></a>

## 在原分支恢复成员调用实参（2026-12-08）

1. **共因。** 外层选择的纯消费者无法承接分支读取的异常暂存值，
   汇合与消费者之间还有独立调用。现有计划拒绝把外层选择移到消费者。
   旧的依赖队列因此也拒绝了原分支内具备独立求值位置的成员调用。
   真实记录及 SDK 夹具在候选前都复现父级选择拒绝。
   [父级及异常路径追踪](../../../artifacts/decompile/main-f0507-share-menu-catch-trace/trace.log) ·
   [旧引擎夹具](../../../artifacts/decompile/main-f0507-share-menu-tests/baseline.log)
2. **近邻与反例。** O0/O2 探针覆盖同步、跨 await、局部接收者、普通
   导入与懒导入。执行对照核对短路不进入分支、方法读取后替换 callee、
   汇合后独立效果和 catch 中保留的值。在取得方法后、调用前改写
   catch 可见值的反例仍需单独证明。
   [集成夹具](../../../tests/integration/phased_nested_call_scope.mjs) ·
   [SDK 对照](../../../artifacts/decompile/main-f0507-share-menu-state-candidate/results.json)
3. **适用条件。** 外层候选未得到执行位置时，内层可使用已有谓词
   索引证明的原 Phi 输入。索引要求确切的原始入边、值与用点。
   内层在该原址重新核对调用的先后顺序、接收者和异常状态。仅为
   外层谓词服务的前缀没有这个独立位置。外层已通过局部检查、后来
   才被依赖闭包拒绝的情形仍沿用现有队列。
4. **所有者。** `OperandSelections` 复用 `argument_arms` 索引，
   让尚未执行过的内层候选走原用点的既有检查。验证按明确发布的
   选区回放，原外层分支和异常副本仍由原证明拥有。没有新增图、
   路径枚举或求解入口。
   [最终产物对照](../../../artifacts/decompile/main-f0507-share-menu-verified/comparison.json)

<a id="enclosing-phased-value-regions-2026-12-08"></a>

## 分相前向布局的嵌套实参（2026-12-08）

1. **共因。** 分相 SSA 已找到完整的外层选择及其入边，但前向布局
   只保留内层条件，外层选择没有控制归属。求值回放回到普通汇合，
   无法把属性查找与 PC `4322` 的调用接起来。用 SDK O0 和 O2
   编译的 try/catch 转接到 switch 后续分支，复现同一调用引用拒绝。
   [前向布局追踪](../../../artifacts/decompile/main-f0507-live-photo-forward-trace/trace.log) ·
   [旧引擎夹具](../../../artifacts/decompile/main-f0507-live-photo-fixture-baseline/baseline.log)
2. **近邻与反例。** 集成夹具验证同步、异步、短路和空值谓词，覆盖
   前面实参替换方法、属性读取和调用抛错，以及 catch 转到后续分支。
   对照在取得方法前先保存选择值，要求原先保存时序保持不变。
   前向布局既有单测也核对转接到区域头和转接到内部的差别。
   [集成夹具](../../../tests/integration/forwarded_selection_argument.mjs) ·
   [控制单测](../../../tests/unit/source/forward_layout_test.cc)
3. **适用条件。** 原分相投影中，续接处有活跃 Phi，区域由其原入口
   和续接的支配及后支配关系闭合。内部另有落点、作用域端口或外来续接
   仍受旧边界检查。扩大区域只交给后续选择分析候选，完整 Phi、
   实参用点、求值顺序及异常路由仍各自复验。循环及迭代器协议投影
   使用各自的布局入口，本项未验证扩大其选择区间。
4. **所有者。** `BuildRegions` 复用原支配树和边界计数，按支配前序
   取互斥区域。每个块至多分给一个局部构建，沿用
   `VerifyScopedForwardControl` 的独立边归属验证和原有求值回放。
   试验中无条件采用较外层会改写 3 条已完整源码的分支布局，因此用
   已有活跃 Phi 事实界定外层值的需求。收紧后这些制品恢复逐字节一致。
   [试验对照](../../../artifacts/decompile/main-f0507-live-photo-maximal-verified/comparison.json) ·
   [最终对照](../../../artifacts/decompile/main-f0507-live-photo-live-join-verified/comparison.json)

<a id="projected-assignment-snapshot-2026-12-08"></a>

## 嵌入赋值目标的首次保存（2026-12-08）

1. **共因。** 原求值计划把保存放在 RHS 的属性读取上。合并条件选区和
   外层调用后，嵌入赋值的 LHS 先读取这个值。旧实现把保存退回独立
   定义，留下原调用实参的效果间隔，独立回放拒绝相邻区间。真实记录
   的 GetValue 和写入已可配对。普通赋值的 24 个 SDK 对照通过，14 个
   把条件放进复合赋值实参的 O0/O2 探针复现成员引用拒绝。
   [旧区间追踪](../../../artifacts/decompile/main-f0507-edge-trimer-logical-interval-trace/record.log) ·
   [基线夹具](../../../artifacts/decompile/main-f0507-edge-trimer-assignment-snapshot-tests/baseline-fixture.log)
2. **近邻与反例。** 同一机制覆盖命名和计算目标、`+=` 与 `-=`、可选
   与短路右侧、外层赋值、不同对象之间的赋值。先执行更新的对照要调用
   setter 安装的新方法，嵌入实参的版本要保持之前获得的 callee。夹具
   比较 getter 次数、对象/调用接收者、键与算术转换、写值和抛错位置。
   [夹具](../../../tests/integration/nested_member_update.mjs) ·
   [SDK 配置对照](../../../artifacts/decompile/main-f0507-edge-trimer-assignment-snapshot-sdk/results.json)
3. **适用条件。** 原保存仍须通过原 eager 用点的资格检查。新用点须是
   同一 SSA 值在已消费赋值目标中的首次读取，并能嵌入求值。最终原址
   效果区间要接续且有所有者。独立赋值的保存、分相异常路线和不属于
   嵌入赋值目标的其他投影继续使用已有规则。
4. **所有者。** 保存分析交出已有首次读取索引中的用点。`Domain::Verify`
   按原效果区间独立回放保存并核对其唯一所有权，`VerifyPredicateSnapshots`
   再检查首次读与原候选资格。打印仍使用原保存表达式及位置。没有
   拷贝拓扑或新增求解，成员更新的旧顺序校验不变。
   [实际记录的位置](../../../artifacts/decompile/main-f0507-edge-trimer-assignment-snapshot-verified/positions.json)

<a id="forwarded-parallel-phi-equations-2026-12-08"></a>

## 平行 Phi 合并后的副本与汇合（2026-12-08）

1. **共因。** `EditorPixelMapManager.mjs` 的两条上游 Phi 逐入边等价。
   旧实现合并两者后，未继续传播到原来输入不一致的下游 Phi。PC `989`、
   `999` 和 `1006` 的边因此还带有可消除的副本，第二段可选读取的
   原址选区无法证明，PC `1025` 的调用丢失成员引用的内联计划。
   [值与边追踪](../../../artifacts/decompile/main-f0507-editor-values-trace/record.log) ·
   [旧 SDK 夹具拒绝](../../../artifacts/decompile/main-f0507-equation-publication-evidence/baseline-integration.log)
2. **近邻与反例。** 分析层覆盖入边拆分、多个下游 join 和在原来两条
   入边交换值的反例。O2 的 SDK 夹具覆盖显式复制链，并比较两个
   getter、求值抛错点、调用接收者及 catch 中保留的值。把一条路径上的
   保存改成不同值时，身份仍不相等。该 SDK 的相同源码在 O0 仍有
   调用引用缺口。
   [分析单测](../../../tests/unit/analysis/value_phi_test.cc) ·
   [SDK 探针](../../../artifacts/decompile/main-f0507-equivalent-phi-sdk/results.json)
3. **适用条件。** 先满足逐边等价，再传播只剩同一个输入身份的方程。
   值域允许且代表值在原读点可用时，源码副本才可消除。异常阶段和
   循环激活的校验分别约束源码读取，原图的 SSA 用点和异常边保留。
   [正式输出与位置](../../../artifacts/decompile/main-f0507-equation-publication-evidence/verification.json)
4. **所有者。** `CoalesceValuePhis` 在已有逐边等价合并成功后，把更新过的
   身份表交给同一个一致输入求解器。求解器读取原有用点，原地更新身份表，
   复用小集合并入大集合的工作队列，无 SCC 重算或重复扫描整图。
   `BuildPhasedPhiCopies` 和复验共用所得身份事实。传播后新出现的
   非一致、但逐边等价的另一组 Phi 仍需额外的等价证明。200、201、402
   级下游 join 单测验证当前传播规模。
   [定向产物对照](../../../artifacts/decompile/main-f0507-equation-closure-published/comparison.json)

<a id="phased-imported-comparison-operand-2026-12-08"></a>

## 可选读取后参与比较的受守卫导入（2026-12-08）

1. **共因。** 两个 `ToastUtil.showToast` 调用各自需要在可选属性读取
   之后计算严格比较的右操作数。普通用途普查把该模块读取关联的
   TDZ 检查计为另一处值读取，后续操作数索引遗漏实际唯一用点。
   `LaterOperands` 分别在 PC `529` 和 `393` 拒绝。旧版在 SDK
   的普通导入、lazy 导入、对象条件臂和标量条件臂上复现同签名。
   [a30](../../../artifacts/decompile/main-f0501-a30-suffix-facts/record.log) ·
   [a34](../../../artifacts/decompile/main-f0501-a34-baseline-cause/record.log)
2. **近邻与反例。** O0/O2 测试覆盖循环模块引发的实际 TDZ、先读取
   比较右值的行为反例，以及本地 getter、导入先于可选链的对照。
   共 660 组 Node 行为对照，覆盖接收者替换和左侧 getter 抛错。
   显式保存可选链结果并在调用后再读取的两个形态仍停在更早的
   Reference 前缀义务。设备差分未运行。
   [夹具](../../../tests/integration/phased_imported_comparison_operand.mjs) ·
   [SDK 导出](../../../artifacts/decompile/main-f0501-a30-paired-suffix-probe/results.json)
3. **适用条件。** 模块值有现成的读取与检查配对，且在共享规范化
   普查中只有该操作数一个真实用途。后续操作数走原区间时仍验证
   每个效果的 catch、无额外阶段要求及消费次序。遇到检查完成后才
   登记读取为值生产者，保持原检查自身的所有权。
4. **所有者。** `PhaseCorridors` 的模块配对和唯一用途普查供
   `OperandSelections` 的后续操作数发现与独立重放共同使用。
   计数和重放对同一对事件使用相同读取身份。复用原索引和校验，
   无拓扑复制。 [原样本对照](../../../artifacts/decompile/main-f0501-toast-published/verification.json)

<a id="selected-nested-spread-arguments-2026-12-08"></a>

## 展开调用中的嵌套条件数组（2026-12-08）

1. **共因。** `AuxiliaryViewModel.mjs` 的成员读取 PC `134` 早于两组
   条件实参，原引用证明需要按原顺序拥有 PC `180` 和 `229` 的两个
   选区。索引只考虑普通求值操作数，漏掉数组计划已经证明的 PC `287`
   spread 值消费。接入该消费后，区间继续暴露同一交接缺口：`ArrayEvent`
   没有计入内层构造在这个用点之前完成的事件。两项都以原值消费和
   效果对应为义务。 [原轨迹](../../../artifacts/decompile/main-f0500-auxiliary-array-owners/record.log) ·
   [区间首坏点](../../../artifacts/decompile/main-f0500-auxiliary-domain/record.log)
2. **近邻与反例。** SDK O0/O2 覆盖可选访问、条件表达式、程序内
   成员及导入调用、三层展开。早于成员读取完成且另有观察的数组
   保留自己的执行位置。改变内外数组的求值顺序会改变测试记录的
   访问、接收者或迭代器动作。既有分相展开夹具做对照。目标实包
   尚无 Ark 真机差分。 [行为](../../../tests/integration/selected_nested_spread_arguments.mjs) ·
   [探针](../../../artifacts/decompile/main-f0500-auxiliary-composition-probe/results.json)
3. **适用条件。** 原字面量必须通过唯一用途检查，使用的正是数组
   初始化所有者证明的输入。内层构造的完整效果必须结束于其原始
   spread 开始之前，并与此前外层事件连续。条件臂保持原验证，
   两者之间存在无主效果或不连续的区间仍不能合并。
4. **所有者。** 原数组初始化持有精确消费和写入、展开等原始事件；
   `ObjectConsumer` 复用其消费，`Domain::ArrayEvent` 复用现有
   构造区间，由建造和独立复验分别检查。没有复制邻接或新增求解。
   [候选计数](../../../artifacts/decompile/main-f0500-auxiliary-verified/f0500-auxiliary.log) ·
   [基线计数](../../../artifacts/decompile/main-f0500-auxiliary-baseline-matched/auxiliary-baseline.log)

<a id="phased-argument-dispatch-2026-12-08"></a>

## 不抛错表达式中的实参异常派发（2026-12-08）

1. **共因。** `RedDotManager.ets` 的严格比较本身无异常派发。
   `Check` 已用外层 Reference 的调用位置证明 PC `606` 的 `??`
   选区，但依赖组没有收到该位置，以严格比较来核对 PC `596`
   的可选属性读取，未能证明原来的异常处理器。SDK 的成员调用、
   导入绑定和保留选择结果的各变体复现相同调用引用拒绝。
   [首坏点](../../../artifacts/decompile/main-f0500-red-dot-reference-groups/record.log) ·
   [SDK 前后对照](../../../artifacts/decompile/main-f0500-red-dot-sdk-branch-probes/results.json)
2. **近邻与反例。** O0/O2 覆盖同步和 `await`、本地成员与普通或
   lazy 导入、可选链嵌套、保存值后续读取和两层 `catch`。行为对照
   在各 getter、调用和后续事件抛错时核对接收者、位置和事件顺序；
   单独把比较右侧 getter 前移会改变轨迹。`AuxiliaryViewModel.mjs`
   的同签名拒绝仍在 PC `298`，当前证据不足以归为同一交接缺口。
   [测试](../../../tests/integration/phased_argument_dispatch.mjs) ·
   [相邻记录指令](../../../artifacts/decompile/main-f0500-auxiliary-view-model-first/instructions.log)
3. **适用条件。** 外层 Reference 已以原调用或分阶段成员读取位置
   成功完成实参证明，依赖选择可借用这个派发点。依赖自身的谓词、
   分支效果、异常快照和执行顺序仍须各自成立。带独立字面量所有权
   的 callee 沿用已有派发路径。实包设备行为尚未复验。
4. **所有者。** `OperandSelections::Check` 把本来就计算的派发
   交给 `CheckAll`。显式子选择和依赖组消费同一证据，最终源码流
   继续独立复验。复用现有 `prefix_dispatch`，无新图、索引或求解；
   136 条原有结果的图和相关求解计数在定向对照中一致。
   [目标计数](../../../artifacts/decompile/main-f0500-red-dot-verified/f0500.log) ·
   [基线计数](../../../artifacts/decompile/main-f0500-red-dot-baseline/real-profile.log)

<a id="class-capture-before-iteration-recovery-2026-12-08"></a>

## 类捕获准备与迭代器验证的顺序（2026-12-08）

1. **共因。** `HHFileUtil.mjs` 的 PC `1054` 词法守卫在迭代异常
   入口需要核验 PC `1016` 的源读取。其绑定有明确的作用域和分配
   点，但初始检查在类成员准备前运行，捕获普查不完整，
   `AnalyzeFlowUnits` 保守拒绝该绑定的动态分配对应关系。同一
   迭代验证器也供 `for…in` 使用。 [守卫](../../../artifacts/decompile/main-f0490-hhfileutil-guard-owner/record.log) ·
   [捕获普查](../../../artifacts/decompile/main-f0490-hhfileutil-capture-census/record.log)
2. **近邻与反例。** 在外部类捕获、跨迭代保留读取闭包、循环内类
   捕获、无关类与普通闭包共存四种形态，SDK O0/O2 均复现旧版
   拒绝并在本轮恢复。普通闭包与同形 `for…in` 的原输出逐字节
   一致。现有 `flow_units_test` 继续拒绝不完整的外部捕获普查与
   绕过分配的控制路径。 [基线](../../../artifacts/decompile/main-hhfileutil-class-iteration-fixtures/baseline.json) ·
   [夹具产物](../../../artifacts/decompile/main-hhfileutil-class-iteration-verified/comparison.json) ·
   [动态分配反例](../../../tests/unit/source/flow_units_test.cc)
3. **适用条件。** 分相方法已识别迭代协议，且现有家族准备计划负责
   填充它的类成员捕获。草稿提供已校验的树和原始流供类准备使用；
   后续通过统一迭代检查重新核对单元、读写、关闭和异常派发，之后
   才能继续发布。缺失捕获或迭代语义无法证明时仍按原条件拒绝。
4. **所有者。** `FamilyTrees` 在原有类成员准备和语义复验后调用
   共用的 `CheckInitialIterationRecovery`，沿用早期入口同一套
   检查与诊断。移动这一次检查没有增加图或求解入口。定向控制
   用例的构图和关闭计数持平。 [计数](../../../artifacts/decompile/main-hhfileutil-class-iteration-cost/counts.json) ·
   [正式产物对照](../../../artifacts/decompile/main-f0490-hhfileutil-final/comparison.json)

<a id="shared-immediate-in-published-predicate-2026-12-08"></a>

## 成员实参谓词的共享字面量（2026-12-08）

1. **共因。** `y15.mjs` 的分相计划把 PC `716` 的 `0` 保留为多处读取的
   临时变量。PC `708` 的备选臂无法用单个边拷贝表示该临时变量与
   PC `725` 的比较，外层成员引用也随之拒绝。此前的字面量重试从实参
   沿显式读值追溯，遗漏已发布选区的谓词到结果 phi 的控制依赖。
   只对原有字面量重试提供这次读取的探针恢复了三个选区和外层调用。
   [原始拒绝](../../../artifacts/decompile/main-f0468-y15-nullish-trace/record.log) ·
   [隔离探针](../../../artifacts/decompile/main-f0468-y15-immediate-probe/record.log)
2. **近邻与反例。** SDK 的同步和异步夹具中，直接比较字面量在 O2
   同样拒绝，使用中间寄存器复制的赋值写法在 O0/O2 均复现。候选的
   八种配置完整，通过 getter、成员取值替换和逐事件注入异常的
   552 组行为对照。同路径把共享值替换为 getter 返回值时，四种
   配置均保留原拒绝。取得值和比较产生的可观察行为需要各自的证明。
   [基线夹具结果](../../../artifacts/decompile/main-y15-published-predicate-fixtures/baseline.json) ·
   [候选夹具结果](../../../artifacts/decompile/main-y15-reference-ancestry-proved/results.json) ·
   [行为对照](../../../artifacts/decompile/main-y15-targeted/behavior.log)
3. **适用条件。** 该谓词已在当前计划中拥有对应的 phi，且重放的
   字面量有原始实参观察。无结果的控制子选区不提供该依赖。仍由
   `ImmediateCopyOperand` 和独立核验检查来源，原比较和属性读取
   保留原执行路径。其他多次读取位置仍需要原有的可用性与顺序证明。
4. **所有者。** `ReferenceArguments` 将已发布谓词接到其结果 phi，
   `ProposeRepeatedArgumentImmediates` 消费同一份实参祖先索引。
   已有重试和独立重放负责是否发布。复用现有图、支配结果和求解入口。
   去掉本次新完成记录后，其余八条的构图与求解次数一致。
   [制品对照](../../../artifacts/decompile/main-f0468-y15-verified/comparison.json) ·
   [构图计数](../../../artifacts/decompile/main-y15-matched/measurements.json)

<a id="dependent-predicate-catch-anchor-2026-12-08"></a>

## 依赖选区谓词的异常锚点（2026-12-08）

1. **共因。** `t50.mjs` 的外层短路 PC `49` 已为纯执行点 PC `119`
   建立异常锚点。右侧的 PC `94` 成员调用通过局部选区证明。左侧
   PC `34` 选区的谓词前缀仍按抛错端口比较 PC `27` 的属性读取与
   PC `119`，因此撤掉左侧选择。原双向依赖将这一失败传播给外层短路
   与右侧调用。与 `w37.mjs` 相同的异常归属事实曾只由选区臂消费。
   [基线依赖与锚点](../../../artifacts/decompile/main-f0468-t50-anchor/record.log)
2. **近邻。** O0/O2 覆盖外层开关、短路跳臂、真假值物化、跨异步和
   嵌套 `catch`。固定编译器的 60 个同形或近邻探针在基线与候选均
   完整，真实 ABC 提供旧版拒绝的复现。用该记录的已发布表达式独立
   对照 getter、成员取值、调用与抛错行为，提前读取 `Object.keys`
   会使短路跳臂产生原来没有的读取。现有作用域单测继续排除跨 `try`
   和需要异常暂存的操作。
   [行为夹具](../../../tests/integration/phased_shared_test_prefix.mjs) ·
   [真实表达式对照](../../../artifacts/decompile/main-t50-real-expression/verification.log)
3. **适用条件。** 已证明的异常锚点必须与当前谓词或选区臂的执行点
   完全相同。每个抛错事件仍独立检查原始异常域、派发和 Before 暂存。
   谓词前缀、后续条件和选区臂各自保持原有的出现位置、效果顺序和
   依赖闭合检查。没有锚点时继续使用原来的端口比较。
4. **所有者。** `OperandSelections` 沿既有组依赖携带锚点，谓词前缀、
   后续条件和选区臂统一通过 `PhaseCorridors` 检查。沿用原图、邻接、
   支配树和求解入口。去掉新完整的 `t50.mjs` 后，同包另外八条的
   构图与求解计数均相同。
   [制品对照](../../../artifacts/decompile/main-f0468-t50-verified/comparison.json) ·
   [构图计数](../../../artifacts/decompile/main-t50-matched/measurements.json)

<a id="eager-suffix-of-earlier-reference-argument-2026-12-08"></a>

## 成员调用中先求值实参的右侧操作数（2026-12-08）

1. **共因。** `j69.mjs` 的第一个实参由 PC `337` 的可选链和 PC `372`
   的严格比较组成，比较右侧在 PC `358` 读取导入、PC `362` 执行守卫、
   PC `368` 取成员。纯比较的选区已发现，但原有后续操作数索引只服务
   被另一选区直接消费的表达式。`LaterOperands` 拒绝了右侧导入，外层
   调用随后在前缀中拒绝 PC `337`。相邻的 `f9.mjs` 在 PC `272` 与
   PC `251` 依次触发相同拒绝。
   [j69 基线](../../../artifacts/decompile/main-f0468-j69-later-operands/record.log) ·
   [f9 基线](../../../artifacts/decompile/main-f0468-f9-suffix-trace/record.log)
2. **近邻。** API 12/24 的 O0/O2 探针在导入成员、普通 getter、
   嵌套 `try` 和寄存器复制四种形态复现并恢复。同步对照继续完整，
   改成展开实参的近邻仍在独立表达式义务拒绝。行为对照逐点抛错，
   检查左侧 getter 更换导入活绑定或接收者方法、空值跳过左读取、
   以及把右值提前求值的反例。
   [SDK 探针](../../../artifacts/decompile/main-j69-sdk-guard-probe/results.json) ·
   [行为回归](../../../tests/integration/phased_shared_test_prefix.mjs)
3. **适用条件。** 纯执行根须在仍待放置的成员引用上有唯一原始实参
   观察。右侧保存值按实际 `UseId` 归属于同一急切表达式，且位于
   最后一个选择值之后。现有区间检查验证每个事件的执行次序与次数，
   无抛错的比较借用原异常布局检查锚点。导入守卫与已校验的模块
   读取共用原执行跟踪，实际抛错点和异常暂存仍单独检查。
4. **所有者。** `OperandSelections` 扩展已有 `IndexEagerSuffixes`，
   `IndexEarlierSelection` 把已验证的后续操作数交给同一前缀重放。
   未改变值图、支配树、邻接和求解入口。100、200、201、400 个连续
   同形调用全部保留，仅新增每组的既有索引条目与区间检查。
   [规模](../../../artifacts/decompile/main-j69-scaling/measurements.json) ·
   [135 条定向对照](../../../artifacts/decompile/main-f0468-j69-verified/comparison.json)

<a id="phased-nonthrowing-catch-anchor-2026-12-08"></a>

## 分相条件臂中的异常归属（2026-12-08）

1. **共因。** `w37.mjs` 的 PC `855` 将内层调用的结果组合进外层 PC `924`
   的空值测试。条件臂中有 PC `899` 的成员调用和 PC `903` 的属性读取，
   外层测试没有抛错端口。旧检查以两边的真实抛错端口证明同一处理器，
   因此外层选区先被拒绝，内层两条有依赖的选择随后无法发布。
   [基线和候选](../../../artifacts/decompile/main-w37-catch-anchor) ·
   [同一锚点的两个子选择](../../../artifacts/decompile/main-f0468-w37-anchor-owners/record.log)
2. **近邻。** 编译夹具改变显式和嵌套 `try`、把测试放在 `try` 之外，
   并组合异步后续。O0/O2 对照覆盖短路是否执行两次 getter、`Object.keys`
   的调用接收者、第二次读取返回 `null`、以及在各次观察处抛错。固定
   编译器的这些近邻可走原有恢复路线，失败链由真实 ABC 复现。定向
   单测另验证同一保护域、不同处理器、离开 `try`、缺失布局和有异常
   暂存的候选。
   [行为夹具](../../../tests/integration/phased_shared_test_prefix.mjs) ·
   [作用域单测](../../../tests/unit/source/phase_composition_test.cc)
3. **适用条件。** 仅当条件臂含原来跨区且待放置的成员引用，并通过既有
   选区依赖把执行交给纯锚点时，才借用原始异常布局。每个依赖臂仍核对
   同一执行锚点、原始词法异常域和实际派发；转发到外层的保护尾及需要
   Before 暂存的情况不能使用此补证。调用原接收者、实参效果顺序、
   赋值、挂起及异常拷贝仍由各自的原有检查验证。
4. **所有者。** `ExceptionRegions` 持有原始指令的词法异常域，求值
   发现、重放和树构建都借用该方法的同一布局。`OperandSelections`
   将锚点沿已有选区依赖传递；`PhaseCorridors` 每个锚点只查询现有
   作用域和异常端口。沿用原图、邻接、支配和求解入口。
   [定向源码与位置](../../../artifacts/decompile/main-f0468-w37-group-final/positions.json) ·
   [135 条制品对照](../../../artifacts/decompile/main-f0468-w37-group-final/comparison.json)

<a id="phased-predicate-reference-prefix-2026-12-08"></a>

## 分相短路谓词中的嵌套成员调用（2026-12-08）

1. **共因。** 外层短路 PC `1127` 在内层可选链 PC `1156` 登记前
   检查右侧路径。失败的链接当时没有保留对该内层选区的依赖。内层
   登记后，待选值还要经 `??` 汇合才成为 `includes` 实参，最早的
   方法读取超出直接消费者查询的范围。O2 降级复现此前缀问题，O0
   还会用两个原始寄存器搬运分别供测试和保留边观察。
   [实包首次拒绝](../../../artifacts/decompile/main-f0468-x72-selection-gates-confirmed/x72.log) ·
   [重试抵达内层的证据](../../../artifacts/decompile/main-f0468-x72-candidate-gates/x72.log) ·
   [O0 原始观察](../../../artifacts/decompile/main-f0468-x72-o0-input/export.log)
2. **近邻。** O0/O2 在左右短路极性、同步与异步、去除相邻实参选区、
   只保留一侧内部可选链的矩阵中核对。行为回归在 `&&` 与 `||` 中逐点
   注入异常，并用 getter 替换已取到的外层或内层方法。短路跳过的右臂
   保持未执行，`false` 仍穿过 `??` 作为实参传递。嵌套三元的四个
   探针仍缺少外层条件的完整区间证明。
   [SDK 矩阵](../../../artifacts/decompile/main-f0468-x72-candidate-transports/results.json) ·
   [行为测试](../../../tests/integration/phased_shared_test_prefix.mjs)
3. **适用条件。** 暂存尚未登记的内层 Commit，等待原选区索引有相应
   条目再复查。允许借用的取方法必须是唯一源码观察中的确切 callee，
   且其调用结果通向原路径最后的测试。寄存器搬运继续要求纯复制、
   同一决策和原保存位置。异常暂存、调用顺序及接收者仍由已有发布
   与重放检查独立验证。
4. **所有者。** `DiscoverPhasedPhiSelections` 的选区臂与复合条件共用
   捕获搬运和实参祖先查询。待重试项借用既有选区索引和有界循环。
   新增的是候选的依赖位置，原图、邻接、支配和求解入口沿用。
   [制品对照](../../../artifacts/decompile/main-f0468-x72-verified/comparison.json) ·
   [规模探针](../../../artifacts/decompile/main-f0468-x72-scale/measurements.json)

<a id="checked-composition-predicate-order-2026-12-08"></a>

## 已校验组合中的谓词效果顺序（2026-12-08）

1. **共因。** 重放分相选区时，原来的效果顺序视图展开普通组合的外部
   操作，却把已验证的调用组合收缩到调用结束处。`x11.mjs` 因此丢失了
   三元判断前的接收者成员读取和捕获变量检查。首个拒绝出现在合并
   PC `499` 的加法时，独立区间检查看到这些旧效果仍在原位置。O0/O2
   的提前读取、捕获标签和 `try` 组合复现同一 `kOrder`。
   [实包求值证据](../../../artifacts/decompile/main-f0468-maps-prefix-owner/record.log) ·
   [编译夹具](../../../artifacts/decompile/main-f0468-maps-prefix-owner/sdk.log)
2. **近邻。** 选中臂含调用或可选访问、先保存值或先求第一个实参数的
   O0/O2 组合都经过同一效果顺序检查。同步参数、异步和未跨捕获检查的
   对照维持完整。行为夹具逐点注入异常，并让提前 getter 更换外层方法。
   捕获变量尚未初始化时，提前 getter 与取方法均先于 TDZ；此时选中臂
   不执行。现有的直接实参赋值用例继续要求在实参内部执行。
   [行为回归](../../../tests/integration/predicate_snapshot_order.mjs)
3. **适用条件。** 使用既有内联根以及普通和已校验组合的根清单。归属
   当前谓词的操作仍按其现有区间组合；外部的已组合操作按原出现位置
   分隔前缀。提前保存的值还要通过原有 Commit 可用性与存储检查，
   才能单独保留。原调用引用、接收者、异常和最终区间仍独立复验。
4. **所有者。** `IndexPhasePredicate` 将两种已组合根交给同一效果顺序
   构建，规划和重放共用这条规则。沿用线性根索引和既有图及邻接。
   135 条定向对照中，一条转完整，128 条原完整的源码字节一致。
   `f0330/7469153` 的 PC `107` 是 catch 入口的纯 `sta`，其原先指向
   后续否定表达式的额外映射消失；实际 `instanceof`、否定和三元的
   PC `142`、`145`、`148` 映射不变。
   [产物及状态对照](../../../artifacts/decompile/main-f0468-maps-order-verified/comparison.json)

<a id="member-update-receiver-result-2026-12-08"></a>

## 成员更新结果用作接收者（2026-12-08）

1. **共因。** 两份 ABC 都在外层取方法后运行 Get、ToNumeric、增量和
   Set，旧数值同时进入内层属性读取和 VM 显式接收者。SDK O0/O2 的
   命名及计算属性用例都把两个端口计成两次语言观察，更新证明缺少
   唯一结果读用。单独修正计数后，独立调用检查仍在原数值生产者查
   base 内联关系，报告接收者拒绝。
   [观察统计](../../../artifacts/decompile/main-f0455-clipboard-update-trace/f0455.log) ·
   [修正计数后的清单](../../../artifacts/decompile/main-f0455-clipboard-member-count/f0455/manifest.json) ·
   [SDK 基线](../../../artifacts/decompile/main-f0455-clipboard-ctest/sdk-baseline.log)
2. **近邻。** O0/O2 行为对照覆盖后置、前置、计算键和复合赋值，
   以及先独立更新并重复读取结果的对照。getter、转换、setter、内层
   查方法和调用各可抛错。setter 更换外层方法时，原取方法必须保留。
   丢弃更新结果再独立取属性的用例仍失败，需要原写入及后续读的
   完整区间。
   [行为用例](../../../tests/integration/nested_member_update.mjs) ·
   [SDK 形态矩阵](../../../artifacts/decompile/main-f0455-clipboard-verified/sdk.json)
3. **适用条件。** 只有 `IsMemberReceiver` 证明与同次属性读取的 base
   是同一值时，才忽略显式接收者线。更新证明继续要求唯一语言读用、
   相同的原 Get/Set 引用、效果顺序和异常处理。调用的 base 必须由
   已验证的结果读用精确拥有。独立树校验仍核对实际表达式及原 SSA。
4. **所有者。** 原成员更新分析拥有读改写及异常证明。调用计划通过
   `EvaluationProducer` 查询对应的源码操作，树复验也从同一
   `AssignmentProducer` 事实取得安放位置。无额外图或求解；
   100 至 400 次重复调用的计数保持稳定。
   [规模](../../../artifacts/decompile/main-f0455-clipboard-scale/scale.json) ·
   [产物及状态对照](../../../artifacts/decompile/main-f0455-clipboard-verified/comparison.json)

<a id="eager-literal-reference-operands-2026-12-08"></a>

## 急切运算中的完整字面量实参（2026-12-08）

1. **共因。** 实包在对象构造前已读取 `info`。外层加法使用对象的
   完整转换值，待定的成员调用必须接收该字面量的全区间。旧索引只
   接受直接实参、原有属性基对象或已有的内联字面量。对象自己的
   getter 创建和安装也在暂存对象的效果检查中被当作外部事件。
   O0/O2 的无 getter 数组和带 getter 对象均复现跨区成员引用拒绝；
   去掉拼接或异常区域的近邻已有完整输出。
   [首个拒绝](../../../artifacts/decompile/main-f0451-cast-selection-trace/run.log) ·
   [对象区间定位](../../../artifacts/decompile/main-f0451-cast-literal-trace/cast.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0451-cast-focused-validation/regression-baseline.log)
2. **近邻。** 回归覆盖数组、对象、普通数据字段、getter、可选链及
   抛出路径。把方法读取推迟到构造后的反例能观察到方法被替换。
   实包行为核对包括原接收者、日志、转换顺序、getter 和逐事件抛错。
   单独的 getter 对象缺少可借用的完整字面量区间。部分局部参数和
   计算字段的变体仍拒绝，其诊断保留供后续修复。
   [行为回归](../../../tests/integration/phased_nested_literal_interval.mjs) ·
   [实包对照脚本](../../../artifacts/decompile/main-f0451-cast-behavior/compare.mjs) ·
   [SDK 对照](../../../artifacts/decompile/main-f0451-cast-final/sdk.json)
3. **适用条件。** 字面量必须经独立构造证明，拥有唯一对外读用；
   新增的消费者为急切、可原生嵌入且不要求物化的表达式操作数。
   成员的 home/base 豁免要求已有安装归属；其他观察继续参与唯一性
   检查。区间的求值次数、转换、catch、原调用接收者和安放
   顺序由既有的作用域及效果复验检查。
4. **所有者。** `phased_object_operands` 将已有的 `EvaluationShape`
   与成功验证的成员归属用于自己的发现与复验；`Composition` 仍
   消费唯一的原始操作数及完整效果区间。新增代码没有独立构图或
   求解。相对上一版的 8 worker 定向对照和 100 至 400 次重复测量
   给出产物与构图计数。
   [定向对照](../../../artifacts/decompile/main-f0451-cast-final/comparison.json) ·
   [规模](../../../artifacts/decompile/main-f0451-cast-scale/scale.json)

<a id="closed-language-argument-prefix-2026-12-08"></a>

## 分相调用前缀中的无输入语言值（2026-12-08）

1. **共因。** 实包中的同步调用和带 `await`、`catch` 的调用，均在
   `ldglobal` 进入调用前缀时拒绝。相同的值已能进入表达式融合。SDK O0/O2
   的带导入异步用例复现原引用拒绝。
   [首个拒绝](../../../artifacts/decompile/main-f0438-window-prefix-trace/native.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0438-window-ctest/sdk-baseline.log)
2. **近邻。** SDK 夹具覆盖具名及计算属性、嵌套可选链和空值回退。
   行为对照覆盖接收者为空、属性 getter 更改方法、计算键、thenable
   拒绝及逐事件抛错。动态全局名称的近邻仍能触发原位置的 `ReferenceError`。
   [编译和行为回归](../../../tests/integration/conditional_argument_module_guard.mjs) ·
   [实包片段对照](../../../artifacts/decompile/main-f0438-window-behavior/result.json)
3. **适用条件。** 前缀事件须已有根结果；新增分支只接受没有操作数、
   无语言效果且不可抛的急切求值语言表达式。原顺序及临时值归属继续独立
   核验。表示为 `globalThis` 时，最终树仍验证源码名称解析和遮蔽。
4. **所有者。** `PhaseCorridors` 将已有的表达式形态、效果和抛出查询
   用于融合与前缀，未新增图、索引或求解。已发布的 121 条记录在匹配的
   8 worker 对照中逐字节一致；100 至 400 次重复探针的投影图构建
   次数保持两次。
   [定向对照](../../../artifacts/decompile/main-f0438-window-verified/comparison.json) ·
   [规模](../../../artifacts/decompile/main-f0438-window-scale/results.json)

<a id="enclosing-completed-field-references-2026-12-08"></a>

## 外层对象合并已验证的字段调用（2026-12-08）

1. **共因。** 先发现 `buttonText` 的两个可选实参及其调用；后续发现
   `buttonOpacity` 的短路选择时，已验证调用被当作独立边界。第二遍
   候选从对象中途开始，从而缺少取方法及早期字段的事件。最小夹具
   的 O0 先失败于求值归属，O2 先失败于跨区调用引用。
   [首个拒绝](../../../artifacts/decompile/main-f0416-travel-membership-trace/native.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0416-travel-sdk-first/results.json)
2. **近邻。** 夹具覆盖多层短路、对象和数字两种后续字段结果，以及
   内层方法先于外层方法读取的反例。实包对照包含条件效果、反复读取
   `enableState`、缺失可选对象、getter 更换方法和逐事件异常。
   [编译夹具](../../../tests/integration/nested_literal_call_reference.mjs) ·
   [实包行为](../../../artifacts/decompile/main-f0416-travel-behavior/result.json)
3. **适用条件。** 原用值树必须把调用结果归入外层调用的私有对象字段，
   外层取方法须支配内层取方法。完整的引用区间继续证明原效果顺序、
   唯一归属和精确的消费；只在原证书所有已归属的分支均被重新检查后
   才提交替换。不满足范围或顺序要求时保留原证书及原求值位置。
4. **所有者。** `ReferenceRouteIndex` 保留同一已验证实参树和完成
   顺序查询。区间复验沿原路径、复用已识别的选择，每个旧证书的
   归属按成功复验计入。最终验证按同一原图重新独立检查完整发布
   区间。未新增图或支配求解入口。
   [逐条定向对照](../../../artifacts/decompile/main-f0416-travel-verified/comparison.json) ·
   [规模](../../../artifacts/decompile/main-f0416-travel-scale/results.json)

<a id="completed-references-in-nullish-arguments-2026-12-08"></a>

## 空值实参中的已验证成员调用（2026-12-08）

1. **共因。** 实包主勋章和循环两处，Map 的值先保存供短路测试，再作为
   `get` 的接收者。取方法及其调用已有引用证明，但外层范围核对按
   取方法的实际操作查归属时未找到调用的记录。两处都低估了当前
   选择的范围并拒绝，O2 的 await、try 及类方法变体也报告作用域拒绝。
   [首个拒绝](../../../artifacts/decompile/main-f0400-medal-scope-trace/native.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0400-medal-sdk-first/results.json)
2. **近邻。** 回归覆盖 await 后、带 catch、可选接收者和索引键、多层
   可选方法及结果属性。直接 Map 读取、计算键取值与普通函数已有恢复
   路径。行为对照覆盖同步 getter 改写外层方法、内层方法改写、
   空 Map 时跳过实参、保留假值和原异常处理。
   [行为回归](../../../tests/integration/conditional_argument_keep_edges.mjs) ·
   [实包行为](../../../artifacts/decompile/main-f0400-medal-behavior/result.json)
3. **适用条件。** 已验证引用完成记录必须确认原取方法操作确实为同一
   调用的 callee，且当前选择范围拥有该调用的原发生点。匹配只用于
   保存值的读取归属。位于范围外的调用以及实际执行顺序仍由原支配、
   效果、catch 和依赖闭包证明约束，其他参数的使用顺序保持独立核验。
4. **所有者。** `OperandSelections` 的引用扫描已拥有取方法、
   实参、调用及其派发的验证；`ClosedScope` 通过
   `CompletedReference` 查询该事实，仍用原 `SelectionScopeTree`
   的索引核对发生点。无新图和重算。100、200、201、400 个重复引用
   的源码投影、控制和效果阶段的调用次数保持不变。
   [规模](../../../artifacts/decompile/main-f0400-medal-scale/scale.json) ·
   [定向对照](../../../artifacts/decompile/main-f0400-medal-verified/comparison.json)

<a id="lexical-guards-between-selections-2026-12-08"></a>

## 连续选择之间的词法守卫（2026-12-08）

1. **共因。** 两段可选取值已识别，后续真假条件读取另一个捕获绑定。
   连续选择的候选扫描把匹配的词法守卫算作独立效果，外层分支因此
   消失，成员调用收不到任何可用区间。O0/O2 的本地捕获和带模块导入
   变体都复现；将临时结果留在原语句的对照已经可完整输出。
   [首个拒绝](../../../artifacts/decompile/main-f0397-dot-line-suffix-trace/native.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0397-dot-line-ctest/sdk-baseline.log)
2. **近邻。** 两份真实记录分别包含有无额外日期分支的取值，保持
   接收者和派发次序。SDK 夹具覆盖正常读、跳过读取、嵌套可选链以及
   捕获绑定初始化前调用。初始化前的路径仍在原读取处抛
   `ReferenceError`，且保留之前的属性访问。
   [SDK 行为回归](../../../tests/integration/initialized_cell_reference.mjs) ·
   [实包片段对照](../../../artifacts/decompile/main-f0397-dot-line-behavior/result.json)
3. **适用条件。** 只有已有 `kCellGuard` 放置且
   `IsInitializedCellGuard` 核对了同图、同一词法读取的守卫，才从扫描
   的独立效果中排除。对捕获绑定，语言前提来自最终发布的词法绑定；
   提前读取的异常由该绑定的 TDZ 承担。模块守卫依旧走其独立证明。
4. **所有者。** `CellEvaluation` 拥有守卫与读取的对应；
   `SelectionArmCoverage` 和树操作数复验已消费同一事实。连续选择
   扫描现在也消费它，原词法读取、谓词值、调用范围和最终事件顺序
   仍由原分析校验。没有增加新的路径分析或覆盖证书。
   [逐条定向对照](../../../artifacts/decompile/main-f0397-dot-line-final/comparison.json)

<a id="discarded-prefixes-of-native-fields-2026-12-08"></a>

## 原生对象字段前的丢弃求值（2026-12-08）

1. **共因。** 成员引用跨越多段可选选择，其中一段为不保存值的比较，
   丢弃的结果没有到字段写入的 def-use 边。引用的事件区间因此缺一段，
   两条实包记录及同形的 O0/O2 夹具以 `kCrossRegionValue` 拒绝。
   已支持的普通短路、双臂与连续丢弃夹具保持行为一致。
   [实包证据](../../../artifacts/decompile/main-f0397-competition-domain-trace/native.log) ·
   [夹具](../../../tests/integration/discarded_field_selection.mjs)
2. **近邻。** 回归覆盖开头、字段之间、最后字段、同字段的多个丢弃
   选择，以及发生在方法读取之前的相似比较。最后一个反例允许 getter
   在取方法前替换方法，证实新的归属不会提早读取方法。空值、getter、
   数值转换和异常顺序均有行为对照。分相 async/try 在进入这项普通
   字段验证前仍有引用恢复缺口。
3. **适用条件。** 候选丢弃表达式沿原单入口路径到后续原生字段定义，
   或经完整选择在汇合处的确切丢弃消费者到同一字段。独立验证仍要求
   引用区间上的每个效果有原位和唯一归属，且读取、写入与接收者一致。
   原范围外的丢弃操作保持独立。100、200、201、400 个字段的探针均
   有两次丢弃选择并完整发布。
   [行为证据](../../../artifacts/decompile/main-f0397-competition-behavior-verified/result.json) ·
   [规模证据](../../../artifacts/decompile/main-f0397-competition-scale-merged/size-results.json)
4. **所有者。** `SelectionCorridors` 和已有选择消费者提供候选关系，
   `ReferenceRouteIndex` 仍使用同一归属树。引用范围分析和
   `VerifyLogicalValues` 独立复演字段及丢弃操作，并核对控制顺序。
   `IndexNormalLiteralPrefixes` 仍核对字段前缀的唯一归属与语法，
   对已由引用复验覆盖的范围去掉重复的原始线性路径要求。没有新图、
   邻接表或求解入口。
   [定向回归](../../../artifacts/decompile/main-f0397-competition-final/comparison.json)

## 成员调用作为外层实参取值的谓词（2026-12-08）

1. **共因。** 原始成员读取在内层可选链之前。发现外层短路时，臂扫描
   因尚未发布内层成员引用而无法给该读取确定归属。编译 O0 与 O2
   的同义夹具均在外层以 `kNotInline > kRoot > kCrossRegionValue`
   拒绝。只有单层可选实参或只有简单谓词时，旧证明已可用。
   [实包臂追踪](../../../artifacts/decompile/main-f0397-dm-arm-trace/app.log) ·
   [旧 SDK 诊断](../../../artifacts/decompile/main-f0397-dm-ctest/selected-predicate-baseline.log)
2. **近邻。** 同一规则处理 O0 搬运与 O2 直接值，异步返回、三元、
   `&&` 链、单层和多层可选链。行为夹具让 getter 替换内外两层方法，
   比对接收者、空值、原假值、短路、异常与 thenable。既有 `??` 输出
   的两处等价写法另做轨迹对照。计算对象字段的跨区调用仍有独立缺口。
   [行为回归](../../../tests/integration/selected_predicate_reference.mjs) ·
   [真实轨迹](../../../artifacts/decompile/main-f0397-dm-behavior/result.json)
3. **适用条件。** 完整内层选择的规范化值只有一个观察，该观察经
   原实参树找到尚未放置引用的成员调用，且调用结果确实归属于后续
   测试。候选只能借该读取原有的操作数树，发布仍由独立求值和引用
   检查核对每个观察、路径和效果。不能把多次独立读取当作唯一实参。
4. **所有者。** `ReferenceArguments` 已拥有寄存器搬运与实参的
   归属，`DiscoverPhasedPhiSelections` 借原索引连接内层谓词来源，
   `OperandSelections` 再核对两层执行与发布。保留原图和两处独立
   验证，未增加透传专用图或全量发现重试。
   [定向产物对照](../../../artifacts/decompile/main-f0397-dm-verified-final/comparison.json)

## 含条件选择的调用引用中的字段前缀（2026-12-08）

1. **共因。** `BaseConfiguration` 的 `baseURL` 选区已被识别，
   `Domain` 在更早 `items` 外层字段的接收者处出现事件区间缺口。
   O0/O2 近邻都有同样的调用引用拒绝。没有条件字段的同形记录由
   已有线性字段前缀证明恢复。
   [区间轨迹](../../../artifacts/decompile/main-f0391-base-route-trace/native.log)
2. **近邻。** SDK 夹具在选择之前和之后放置写入，覆盖 getter、继承
   setter、代理、符号键、键转换、短路及分支抛错。setter 可以替换已经
   读取的调用方法，独立运行仍必须调用原方法。实际记录用 `document`
   缺失、有无 `<base>`、setter 在字段求值中更改检测结果复核执行顺序。
   [SDK 行为夹具](../../../tests/integration/linear_member_argument.mjs) ·
   [原模块调用片段](../../../artifacts/decompile/main-f0391-base-behavior/result.json)
3. **适用条件。** 字段在已经证明归属的构造中。普通字段前缀的有效
   事件必须覆盖上一字段之后、该字段求值之前的连续区间，保持引用的
   原作用域，并与已经拥有的参数前缀和选择各自核销。不会把一个选择
   臂中的独有事件作为无条件前缀。异常路线仍使用其分相证明。
4. **所有者。** 原 `Domain` 及其事件时钟仍负责精确区间，线性与含
   选择的调用共用字段前缀发布。原 `LiteralFields` 记录已发布的归属，
   独立正向回放检查消费次序与唯一性。复用同一 scratch 向量处理初次
   和完成阶段，没有额外构图、求解或路径容器。
   [定向产物对照](../../../artifacts/decompile/main-f0391-base-verified/comparison.json)

## 线性引用中对象字段 RHS 的保存值与属性赋值（2026-12-08）

1. **共因。** `AmsConfiguration.cjs` 的旧 `Domain` 回放到
   `items` 之前时，遗漏已暂存的读取和普通属性写入，已有字段的
   连续事件区间无法闭合。固定 SDK 的 `nested-field-store` 在 O0
   复现同一 `kNotInline > kRoot > kEffectSnapshot`。
   [旧区间轨迹](../../../artifacts/decompile/main-f0391-ams-trace/native.log)
2. **近邻。** O0/O2 夹具覆盖新对象、由调用返回的代理、赋值后的
   活跃别名、计算字段定义、普通键与符号键。继承 setter 或代理
   会改写被调用方法，原先读取的引用仍被使用。计算字段定义不
   调用继承 setter。`BaseConfiguration.cjs` 还组合了跨控制分支
   的字段值，旧的跨区拒绝在本改动下保留。
   [回归夹具](../../../tests/integration/linear_member_argument.mjs)
3. **适用条件。** 作为字段前缀的表达式根必须还未被其他前缀拥有，
   且完整覆盖同一原线性引用内、上一字段之后和本 RHS 之前的
   连续事件。字段名称设置、计算键与独立作用域的限制沿用现有证明。
   写入按原 Set 表达式恢复，已保存值继续由原符号读取。
   [真实样本的隔离行为](../../../artifacts/decompile/main-f0391-ams-behavior/result.json)
4. **所有者。** `Domain` 用同一事件区间构建和重放字段前缀。
   `IndexNormalLiteralPrefixes` 复核每个根的语法能力、单一归属及
   顺序。表达式构建复用字段前缀和暂存赋值的发布方式。无需新增
   一个图或构造求解入口。
   [定向制品对照](../../../artifacts/decompile/main-f0391-ams-verified-final/comparison.json)

## 原控制汇合值作为嵌套调用的空值实参（2026-12-08）

1. **共因。** 原方法和固定 SDK 两项、三项 `??` 夹具在外层
   `ReferenceRoute` 已取得全部选区。首个失败是
   `closes_reference_joints` 仍要求在该区间内重新完成原控制汇合值，
   原值在读取外层成员前已可用。无包装的调用可由后续的引用完成路线
   恢复，单项及直接实参为基线对照。
2. **近邻。** 普通参数、早先 if 的一、二、三路控制汇合、数组与对象
   包装、无包装、空值回退产生副作用，以及保留值与调用内部选择混用，
   均已定向验证。回归比较两个接收者的读取与调用、空值与假值、
   原始异常位置和原调用值。实际 ABC 的方法可继续执行已有 `then`。
3. **适用条件。** 原测试和保留边的 Phi 在成员读取点可用，且真实值
   已由原来边定义。调用只读取此值，后续选择仍由原求值区间证明。
   成员读取之后才产生的 Phi 不满足此条件，行为夹具在读取后才执行
   该分支，并保留回退效果。端到端验证限于定向普通导出与隔离环境。
4. **所有者。** `LocalJointDomains` 复用原 `ValueFlowProof`
   分类调用的未完成依赖。引用校验 `Domain` 仍检查求值、可用性
   和顺序，原来边由流与树验证维护。无新增求解、索引或图副本。
   [基线关卡](../../../artifacts/decompile/main-f0328-favourite-joint-trace/app.log) ·
   [O0/O2 近邻](../../../artifacts/decompile/main-f0328-favourite-counterexamples/results.json) ·
   [行为回归](../../../tests/integration/nested_literal_call_reference.mjs) ·
   [定向位置映射](../../../artifacts/decompile/main-f0328-favourite-verified/positions.json)

## 普通条件臂中的对象成员安装（2026-12-08）

1. **共因。** `ConstructionDependencies` 对条件臂的初始事件统计
   拒绝了固定 SDK O0/O2 以及两条实包调用中的完整对象。夹具的
   四个漏计事件均已被成员投影标为对象成员安装。修复构建后，
   `SelectionArmCoverage` 的独立复验暴露了相同的缺口。两处现在
   都保留原事件并采用原分配归属。单独移除 getter 或内部选值均可
   绕开旧缺口，已用作对照。
2. **近邻。** 同一证明覆盖捕获与参数输入、全局与局部接收者、
   字符串或对象双臂、getter 和 setter、包含普通方法的对象、
   可选访问和 `??`。在条件 getter 改写被调用成员后，调用仍要
   使用原先读取的成员。访问器以实际资源对象为接收者，且在消费
   资源时才执行。带 try 或 await 的分相探针仍卡在原对象臂。
3. **适用条件。** 成员投影必须给出确切的对象分配。构建的对象
   候选保留所有安装事件，复验仍核对完整原臂控制范围、覆盖以及
   精确的 Phi 入边。独立的效果不得借用这一归属。真实记录的
   普通导出和隔离行为均已验证。分相路线须先证明对象的完整分相
   区间及 catch 状态，再接到原 Phi 入边。
4. **所有者。** 源码消费者通过 `ObjectInstallationOwner` 共用
   已证实的成员投影归属。构建与复验继续用各自已有的臂事件统计，
   `Domain` 校验事件先后。没有新增建图、边复制或求解入口。
   [首个漏计](../../../artifacts/decompile/main-f0322-feature-arm-census-trace/callback-O2.log) ·
   [SDK 回归](../../../tests/integration/nested_literal_call_reference.mjs) ·
   [分相及正常变体](../../../artifacts/decompile/main-f0322-feature-proof-candidate/results.json) ·
   [实包源位置与隔离对照](status.md#动态-abc-f0322--条件对象臂中的成员安装2026-12-08)

## 分相选臂内直接调用导入绑定（2026-12-08）

1. **共因。** 真实记录和 SDK O0/O2 在调用前缀中均把配对 TDZ
   守卫当作绑定值的第二次观察。修正观察后，原选臂仍只检查
   成员调用的属性归属，遗漏已确定内层调用的导入读。
   `CallPrefix` 与 `DiscoverPhasedPhiSelections` 分别修复这两处。
2. **近邻。** 直接导入函数可作为有无数组包装的选臂值，外层
   接收者可为参数或导入。await 和 try/catch 分别验证。仅导入
   外层接收者、拆开取值、普通属性实参等相近形态在基线可恢复。
   延迟取函数会观察到参数 getter 写入的新绑定。循环导入的参数
   getter 在 TDZ 抛出前不得执行。另有两个 spread 探针仍被拒绝。
3. **适用条件。** 无显式接收者的调用通过其确切 callee 使用获得
   模块读取生产者。候选选臂可借用它已有的归属。参数和 Phi
   使用、调用前缀、捕获分派及原来的读取和调用顺序仍各自验证。
   O0/O2 及定向真实记录已验证到源码发布。
4. **所有者。** `PhaseCorridors` 提供守卫配对后的有效语言观察。
   `EvaluationProducer` 从已有求值计划读取使用点的生产者。
   选区和调用验证沿用原始根、边和异常证明。没有复制拓扑、
   新建索引或另起求解。
   [原始拒绝](../../../artifacts/decompile/main-f0322-auth-new-fixture-check/baseline.log) ·
   [定向夹具](../../../tests/integration/phased_nested_array_selection.mjs) ·
   [候选轨迹](../../../artifacts/decompile/main-f0322-auth-new-fixture-check/candidate.log) ·
   [真实及近邻结果](../../../artifacts/decompile/main-f0322-auth-candidate-two/results.json)

## 分相短路臂中的嵌套调用实参（2026-12-08）

1. **共因。** `DiscoverPhasedPhiSelections` 能闭合各个实参的
   可选分支，却在闭合短路回退臂时拒绝把独立的内层谓词接到已经
   找到的实参生产者。真实方法与 SDK O2 停在同一检查。真实方法
   在首次发现还无法识别更早读取的内层成员。O0 先遇到寄存器复制
   分担测试和保留边的等价形式，原发现只接纳单独的复制观察。
2. **近邻。** 验证了命名成员、计算成员、导入成员、普通函数调用、
   `||` 和 `&&`、异步与普通控制。实参提前求值的反例必须观察到
   成员读取时不同的状态。回归检查 getter 次数、原接收者、假值、
   同步抛错和 await 拒绝。相邻共享谓词与保留前缀回归通过。
3. **适用条件。** 每个内层测试须依据原使用点接到确切的决策，
   并保留此前确定的实参生产者，直到原入边确认该生产者。跨越前缀
   的成员读取须与该生产者的 Reference 一致。允许同一决策经过
   纯寄存器保存读取同一值，原保留边仍须经已验证的别名对齐。
4. **所有者。** 选区发现沿用现有 `CanonicalUses`、表达式根、
   决策和 Phi 输入索引。`OperandSelections` 仍独立验证前缀、
   臂与后续实参，沿用已验证的异常区间和调用依赖。没有新增图、
   邻接表或整图求解入口。跨多个独立保存且各自保留来边的情况仍
   需要可表达的传递证明。
   [O0 寄存器与原入边](../../../artifacts/decompile/main-f0272-n6-forwarding-trace/async-O0.log) ·
   [SDK 回归](../../../tests/integration/later_argument_composition.mjs) ·
   [真实记录](status.md#外部动态-abc--分相短路臂中的嵌套调用实参2026-12-08)

## 条件赋值的结果作为调用实参（2026-12-08）

1. **共因。** 真实方法和 SDK O0/O2 普通函数都因调用前缀的
   成员引用未闭合而拒绝。`BuildAssignmentValues` 已登记原写入
   以及获取赋值结果的唯一使用点。选择发现和实参归属仍把该点
   算作右值的直接观察。O2 漏掉外层选择，O0 的分层保留边还需
   让 `DeriveJointSelectionUses` 沿原写入找到外层调用。
2. **近邻。** 测试覆盖命名和计算属性、闭包、空值和假值。分别在
   成员读取、键求值和转换、右值读取、setter 与最终调用注入
   异常。独立写入再读取属性的反例必须观察到新的成员和属性值。
   相邻分相回归已通过，尚缺保护区内同一复合赋值形态的实包验证。
3. **适用条件。** 仅采用赋值计划中已登记的精确边。右值由写入
   消费，赋值结果随后供原消费者使用。原 Phi 的入边和输入数
   保持完整。求值区间继续独立验证属性 Reference、接收者、键与
   右值的求值顺序、原写入和异常。真实记录与 SDK 夹具端到端通过。
4. **所有者。** `BuildAssignmentValues` 提供原写入和消费点的双向
   关系。`FindConditionalExpressions`、`ReferenceArguments` 及
   `DeriveJointSelectionUses` 在已有遍历中借用该关系，`Domain`
   用原求值区间复验，`VerifyAssignmentValues` 验证赋值归属。
   [SDK 回归](../../../tests/integration/assignment_store_input.mjs) ·
   [O0/O2 拒绝基线](../../../artifacts/decompile/main-f0272-assignment-baseline/baseline.json) ·
   [真实记录](status.md#外部动态-abc--条件赋值的结果作为调用实参2026-12-08)

## 构造分支内同一调用的条件前缀（2026-12-08）

1. **共因。** `ConstructionArmTrial` 已通过两个 `SafeArea` 的
   实参字段区间，内层可选值仍因前缀等待同一次调用的校验而被就绪索引
   计作缺失。SDK O0/O2 最小字段都重现同一个未完成的依赖，分别经
   转发子 Phi 和直接保留边进入外层条件。
2. **近邻。** 覆盖单字段、多字段、折叠条件和闭包。反例先在独立语句
   构造对象再获取成员，行为对照要求观察到替换后的成员。较短的单
   外层条件在 SDK O2 仍有独立的候选发现缺口。完整分相变体仍有
   独立的引用拒绝。
3. **适用条件。** 前缀必须属于同一调用必需验证的前缀集合。原普通
   保留边及其接收 Phi 必须在构造内同一选择的依赖子树中。允许该边
   经受验证的子选择转发，禁止仅凭共享原始寄存器或汇合位置获准。
   所有暂记依赖必须等到各自区间证明完成才随调用发布。
4. **所有者。** `ReferencePrefixIndex` 提供同一调用的必需前缀，
   `ConstructionDependencies` 借用原 SSA 依赖树查询包含关系。
   `ReferencePrefixIntervals` 与独立 `Domain` 验证仍按原始使用和
   效果顺序检查。复用原试验的就绪索引和撤销逻辑，没有额外建图。
   [定向回归](../../../tests/integration/conditional_argument_keep_edges.mjs) ·
   [O0/O2 最小追踪](../../../artifacts/decompile/main-f0265-readiness-trace/one-field-O0.log) ·
   [真实记录](status.md#外部动态-abc--构造分支内同一调用的条件前缀2026-12-08)

## 字面量分支中的迭代器搬运（2026-12-08）

1. **共因。** `LiteralArmIndex` 要求分支覆盖计数与原字面量成员
   对齐。真实方法的两个回退分支各有三个字面量事件和四次已登记的
   循环搬运，旧计数各为七。SDK O2 的短 `for…of` 同样在此检查
   拒绝，三个字面量事件被算成五个。O0 和无循环变体能直接通过。
2. **近邻。** 提前返回、继续迭代、嵌套循环、保护区和枚举用同一份
   覆盖规则。已验证这些交叉组合的行为。O2 的枚举护栏本身可恢复，
   本轮未发现枚举触发同样误计数的真实样本。
3. **适用条件。** 只有循环计划已认领、且经原操作纯性检查的搬运
   才能从字面量分支的额外事件中排除。所有字面量成员在窗口和成员
   两边都被计数。有可观察调用、未证实的控制边或异常状态时，仍要
   分别证明。SDK O2 的独立调用反例维持拒绝，O0 行为对照覆盖该调用。
4. **所有者。** 循环分析提供 `IsForOfTransport` 和
   `IsForInTransport`，字面量覆盖借用这两个查询。原支配范围、
   正常边、成功提交和异常检查沿用独立校验，不重复建图。
   [SDK 等价形态及反例](../../../tests/integration/selected_native_literal_arms.mjs) ·
   [前后形态矩阵](../../../artifacts/decompile/main-f0262-literal-arm-trial/comparison.json) ·
   [真实记录](status.md#外部动态-abc--字面量分支中的迭代器搬运2026-12-08)

## 内层构造完成后的多处读取（2026-12-08）

1. **共因。** 字段森林把内层构造的直接内联和保存后读取都限制为一个
   读者。两份 `genLlmText` 在内层最后一次字段写入后有多处读取，
   外层字段的区间重放于是无法覆盖这次构造。SDK O0/O2 的带空值判断
   对象字段、数组字段复现同一路由拒绝。
2. **近邻。** 定向夹具覆盖对象、数组、`try`、显式严格判断和真正
   执行的回退。反例在第二个字段写入之前观察对象，行为对照要求
   仍观察到旧值。把整个构造置于调用实参最外层的空值选择仍受
   原有成员调用前缀约束。
3. **适用条件。** 直接内联仍需要唯一输入。保留绑定的构造以最后
   一次成功写入作保存点。原操作读取与原合流边读取都需要通过
   该提交点的顺序证明。字段归属、执行次数、原接收者、异常时的
   快照及原效果区间仍由现有验证复核。
4. **所有者。** `literal_field_forest` 在已有字段证明中借用
   `EffectOrder` 的提交点和支配信息。同一套读取分类用于候选发现
   和独立重放。只在存在可保留的内层构造时线性核对原使用表，
   复用候选表的列。没有新增图、索引或求解入口。
   [O0/O2 回归](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [形态缩减](../../../artifacts/decompile/main-f0230-h5-sdk-reduction/baseline.json) ·
   [两份真实记录](status.md#外部动态-abc--内层构造完成后的多处读取2026-12-08)

## 实参前缀中的共享保存值（2026-12-08）

1. **共因。** `c4.mjs` 的成员读取在原始 PC `80`，随后先保存类，
   再读其 `prototype` 并构造实例。丢弃结果的读取可以放到实参前缀，
   旧计划只在已有其他语句写入证据时接纳它依赖的保存值。SDK O0/O2
   的匿名派生类实例作实参，以及 `try` 中的同一形态均复现。
2. **近邻。** 位于首个或后续实参、计算成员、带显式 `try` 及单独预建类
   均已验证。测试注入成员、继承链、构造和调用错误，并让 getter 替换
   自己以检出重读。第一实参观察保存值而后续实参再读的变体仍拒绝。
   自引用命名类仍需核对类绑定所属的环境；跨多个尚未归属的表达式
   的读者也缺少可复用的实参归属。
3. **适用条件。** 保存值必须由已经归属的后续前缀读取，并在原效果
   顺序上完成紧接的区间。移动到后续实参时，复制链上的每一处真实读取
   需要落在已知不会提前求值的实参。完整求值和树校验仍分别核对
   求值顺序、可用性、原接收者及异常暂存。没有类名、opcode 序列或
   原 CFG 块布局要求。
4. **所有者。** 普通和分相共用 `ArgumentPrefixSnapshot` 及
   `ArgumentSnapshotReadsFollow`，借用现有 `ArgumentPrefixes`、
   `EvaluationProducer` 和 SSA 使用链。分相独立校验在既有
   `PhaseCorridors` 上复核原路径和异常。没有新图或重新求解。
   [原始指令](../../../artifacts/decompile/main-f0230-c4-instructions/350566.pa) ·
   [SDK 回归](../../../tests/integration/argument_snapshot_prefix.mjs) ·
   [逐条对照](../../../artifacts/decompile/main-f0230-c4-final-parity/comparison.json)

## 括号外调用的普通 JavaScript 发布（2026-12-08）

1. **共因。** `z25.mjs` 和 SDK O0/O2 的调用需消费同一合流
   的函数值与接收者。直接引用检查丢失两者的关联。两类保存方法
   都成立：接收者独立保存，或非空分支沿用判空时的原局部绑定。
2. **近邻。** 夹具覆盖命名、计算属性、键上的嵌套可选链、异步
   结果和同一方法中的两次独立调用。普通可选链在空值路径结束，
   括号外调用仍抛错。非空路径交付不同接收者的单测拒绝，同一
   家族也可经 201 个纯拷贝传递。两次调用交织在一条更大的
   表达式、带独立实参求值时的部分编译形态仍未发表。
3. **适用条件。** 验证每条原始来边、三个空值分区、原始
   成员 `Reference`、严格局部接收者及所有被替换的私有拷贝。
   调用须在同一源码顺序的继续部分首先求值，且投影不能跨过
   外层语句改写、闭包观察或可见写入。未能把跨作用域和复杂
   求值前缀的形态归入这一证明时，保留为实现缺口。
4. **所有者。** `BuildCalls` 复用前一阶段的来边证明，
   `VerifyPhasedCallPlan` 独立核对引用。树仍携带原函数值和
   接收者及真实异常派发。`PlanNullishSyntax` 查询已存在的
   三类值、语句效果和读取范围，再移交给原生打印。原成员和
   调用记录各自的 PC 范围，被消去的纯拷贝记录边界。
   [行为回归](../../../tests/integration/joined_call_reference.mjs) ·
   [真实方法程序与逐条对照](../../../artifacts/decompile/main-f0222-z25-native-verified)

## 括号外调用的合流引用（2026-12-08）

1. **共因。** `z25.mjs` 的 `BuildCalls` 第一次拒绝发生在
   PC `652`。原函数值经分支结果传入，不能由单条 `OpResult`
   识别。接收者由同一合流的另一个值传入。SDK O0/O2 的命名、
   计算访问和含 `await` 的独立夹具在基线都于该检查拒绝。
2. **近邻。** 同一个接收者经纯拷贝传入，固定属性和嵌套可选键
   共用前提。括号外的调用在空对象路径仍抛 `TypeError`，
   同形的普通可选链跳过调用。还实测 SDK 的双实参编译可以
   生成不同的接收者，事件同形也不能作为引用同一性的证据。
3. **适用条件。** 诊断按每条原始来边核对准确的成员读取和
   接收者，仅当另一路确实传入两个 `undefined` 时细化原因。
   私有拷贝、验证过的别名和常量都由现有图识别。普通发布
   仍需判空、条件属主、无额外可观察写入，以及求值和异常
   顺序的独立证明。含副作用实参的等价字节码还有待验证。
4. **所有者。** `BuildCalls` 借用经验证的 `EvaluationPlan`
   和 `PhiCopies`；仅在一条直接引用拒绝时扫描来边，逐项检查
   线性，未复制图或引入额外求解。完整普通源码应由现有分相
   选择和空值打印的检查共同发布，并保留括号外调用。
   [旧版值流](../../../artifacts/decompile/main-f0222-z25-reference-phi/actual.log) ·
   [定向对照](../../../artifacts/decompile/main-f0222-z25-joined-reference-final/comparison.json) ·
   [SDK 行为验证](../../../tests/integration/joined_call_reference.mjs)

## 字段中的可选调用结果（2026-12-08）

1. **共因。** `l22.mjs` 与独立编译的 O0/O2 夹具已证明
   内层调用的条件实参，外层分支却查询后续判空的选区来
   认领先前的成员读取。O0 还经纯拷贝传入实参，重放时把
   既有的一条字段前缀同时算入已发布的选择。
2. **近邻。** 命名对象字段、带常量字段、连续对象实参、
   异常处理及 `await` 后路径都在 SDK 上复现。先保存
   对象再调用、直接返回对象及删除内层判空实参的对照
   已在旧版完整。没有字段的直接实参仍拒绝。
3. **适用条件。** 必须命中原选区中已验的调用或其精确
   传递操作，后续谓词使用该调用结果。旧字段前缀只能由
   同一字段的准确 RHS 按原顺序接管末段。验证器独立核对
   仍参与字段的事件、异常派发及每个值的使用位置。提前
   读外层成员或内层成员会改变 getter、实参及异常的次序。
4. **所有者。** `DiscoverPhasedPhiSelections` 复用
   `PhaseSelectionOperand` 的实参、传递和引用证明。
   `AdoptLiteralFieldSelections` 在原前缀表上提交经验证的
   所有权转移，已发布选区与字段森林独立复验。没有新增
   图、边副本或求解轮次。
   [首个失败跟踪](../../../artifacts/decompile/main-f0222-l22-first-arm-rejection/real.log) ·
   [O0 传递见证](../../../artifacts/decompile/main-f0222-l22-o0-reference-row/o0.log) ·
   [字段重复归属跟踪](../../../artifacts/decompile/main-f0222-l22-o0-fields-delta/real.log) ·
   [行为回归](../../../tests/integration/phased_nested_literal_fields.mjs)

## 可选调用结果进入后续谓词（2026-12-08）

1. **共因。** `RuleIdentifier.mjs` 的方法读取已有
   `kPredicateSnapshot`，但其守卫分支与调用结果所在的
   后续测试分支不同。旧索引在求解后一个用处前排除同一
   方法的调用用处，使外层实参前缀无法归属该属性读取。
   两份真实记录与 SDK O0/O2 的独立编译都复现。
2. **近邻。** 夹具覆盖命名方法、计算方法、先做可选索引、
   可选调用后读取可选成员及空值回退。单独的可选调用、
   或普通方法调用后判空在基线已能恢复。注入 getter 抛错、
   调用抛错、异步拒绝及非空假值，核对原接收者和回退次数。
3. **适用条件。** 必须已有同一守卫的唯一调用用处，后续
   目标须参加现有用处求解，且守卫须属于候选选区。求解
   需要证实调用和测试有共同归属，仍须独立复验可用性、
   源码位置、执行顺序和异常派发。独立的值观察与其他
   接收者不借用该证明。
4. **所有者。** `IndexPhasePredicate` 复用
   `PhasedGuardedCallee` 和本轮既有的 SSA 用处闭包与选区
   归属。仅延后过滤可参与该求解的调用用处，已有前缀
   校验依然以原事件和派发为准。
   [基线归属跟踪](../../../artifacts/decompile/main-f0211-selection-chain-trace/real.log) ·
   [独立编译回归](../../../tests/integration/retained_predicate_operands.mjs) ·
   [定向对照](../../../artifacts/decompile/main-f0211-guarded-final-parity/comparison.json)

## 合流后的异常快照与接收者复验（2026-12-08）

1. **共因。** `SerializeTaskSequence.ets` 的两个异常快照原先
   被当成不同值。先在异常暂存的普通 Phi 来边上检查原始拷贝，
   再复验调用。调用放入表达式后，原先只接受待恢复调用的嵌套
   路径查询遗漏了同一成员调用的接收者传递，致使已发布子分支
   从复验结果中消失。两个关卡均在各自的分析回归上复现。
2. **近邻。** 普通分支各自转发同一个异常保存结果，与每臂
   独立保存或直接读捕获绑定形成对照。嵌套路径测试覆盖调用
   内联前、已有选区的内联后，以及必须独立观察接收者的情况。
   独立编译的异常处理、可选读取、空值运算与对象字段用于行为
   对照。固定 SDK 的近邻未复现真实样本的完整失败链。
3. **适用条件。** 每条正常来边都须经纯拷贝指向同一个首次
   保存结果，合流处须满足可用性和值域要求。嵌套路径在发布
   后仍校验确切原始接收者及实参归属、分支和来边覆盖。原有值
   域、效果、异常派发和作用域条件继续由消费方独立核对。
4. **所有者。** 异常快照别名复用已有的 SSA 恒等、纯拷贝与
   支配证据。只有异常绑定复用路线检查合流来边，压缩被访问的
   拷贝链。嵌套路径继续消费同一实参索引及原始接收者检查，
   使用已发布的 Phi 所有者区分首次发现与复验。无新增控制图
   或数据流求解。
   [原始恒等证据](../../../artifacts/decompile/main-f0210-copy-identity/trace.log) ·
   [接收者归属跟踪](../../../artifacts/decompile/main-f0210-nested-argument-ancestry/real.log) ·
   [快照分析回归](../../../tests/unit/source/exception_copies_test.cc) ·
   [接收者复验回归](../../../tests/unit/source/phase_composition_test.cc)

## 私有异常快照的 Hole 传递（2026-12-08）

1. **共因。** `GSDebugUploadTaskPage.mjs` 中，属性读取与成员调用
   前的快照都拷贝自同一次 Phi 激活。原快照归并以语言值域作为
   存储条件，遗漏了已有的 `HoleProtocol`。同样的条件还挡住了
   迭代器关闭入口的赋值投影，留下一条没有源码所有者的异常边赋值。
2. **近邻。** 同一 Phi 的双拷贝单测覆盖纯语言值、混合 `Hole`、
   绕过第一次拷贝、换值及更窄值域。独立编译的 O0/O2 近邻组合
   普通调用、可选链和 `await`，覆盖多层 `try`、`catch`、`finally`
   及循环。固定 SDK 的这些近邻未产生与现场相同的快照对。
3. **适用条件。** 混合值必须处于已验证的 `Hole` Phi 传递协议，
   且确实存在可读的保留存储。复用仍取决于同一次激活、原始可用性、
   值域兼容和调用的异常派发。关闭与推进的投影须独立核对每条
   受影响的异常边、绑定和到达定义。普通表达式的存储检查仍只接纳
   语言值。删除 `Hole` 证明会使伪造的快照归并失败。
4. **所有者。** `HoleProtocol` 定义私有传递值域，保留存储判定
   由 `HasRetainedCatchSnapshotValue` 提供给快照归并、异常赋值、
   `for…of` 关闭和推进，以及 `for…in` 转发和推进。各阶段沿用
   已有的 Phi、支配与异常边索引，继续由独立验证检查原始路径。
   [原始快照](../../../artifacts/decompile/main-f0195-debug-upload-snapshots/trace.log) ·
   [关闭入口见证](../../../artifacts/decompile/main-f0195-debug-upload-close-hypothesis/trace.log) ·
   [分析回归](../../../tests/unit/source/exception_copies_test.cc)

## 后续实参的嵌套求值（2026-12-08）

1. **共因。** 后续实参区间只寻找保存值直接供给调用的用处。
   保存的属性值先进入已内联的比较时，属性读取的唯一用处和
   比较结果的实参用处是两个不同的原始观察。真实样本与构造的
   分相方法都因缺失这条归属而无法封闭外层引用。
2. **近邻。** 比较两种动态 ISA 配置下的寄存器拷贝和块拆分，
   并核查中间插入独立 getter 的拒绝。SDK 编译的命名和计算
   属性用例核对接收者、getter 顺序、取值及原异常。当前 SDK
   对这些简单近邻已能完整恢复，保存值的路径由分相单测重现。
3. **适用条件。** 保存根只有一个真实用处，消费方要求直接求值
   且允许内联，其已验证内联归属指向同一调用中的
   后续实参。接收者用处、需要独立快照或异常暂存的候选继续
   受原检查约束。独立验证拒绝把比较的操作数改接到外层调用。
4. **所有者。** `LaterOperands` 同前置实参证明共用
   `SavedEagerInput`，复用现有唯一用处索引、
   `argument_inputs_` 和异常区间。顺序判定读取外层实参用处，
   发布仍记录实际内层用处。原始效果与派发继续由独立过程复验，
   任何满足这些条件的表达式都使用同一路径，无新增构图或求解。
   [首个失败事实](../../../artifacts/decompile/main-f0190-normaldoc-later-occurrence/trace.log) ·
   [分相验证](../../../tests/unit/source/phase_composition_test.cc) ·
   [行为回归](../../../tests/integration/later_argument_composition.mjs)

## 共享分支的谓词归属更新（2026-12-08）

1. **共因。** 后序发现使用一轮稳定的谓词归属。它可以先闭合一个
   内层选区，再用该选区检查同一轮的父决策。如果父决策的一个臂
   还需要把保留的读取归属给刚发现的子选区，旧索引不会回答该查询。
   原来的嵌套重试处理原已接受的条件链接，没有重试这个被撤回的
   条件组合。真实方法和两个独立编译的 O2 变体都在调用处报
   `kLaterEdge`，真实样本的跟踪定位到旧索引中的保留属性读取。
2. **近邻。** 定向矩阵改变是否挂起、回退臂的结构、是否创建闭包
   和优化级别。行为回归使第一个实参替换方法，令第二次读取返回
   不同的值，并在回退臂提供 `null`、`undefined`、`0` 和普通值。
   重读 callee、改变短路、把零误作空值或挪动异常都会改变观察结果。
3. **适用条件。** 正常条件链接已经找到共同入口。它必须在索引
   之后发现新选区，并且恰因嵌套臂缺少归属而不能闭合，才进入待
   重试列表。重试仍须通过完整的边、值、顺序、作用域和派发检查。
   新索引没有所需归属的候选保留拒绝，O0 的独立前缀缺口仍待处理。
4. **所有者。** `DiscoverPhasedPhiSelections` 沿既有图做一次
   后序遍历。待重试列表最多保存每个仍待证明条件的一个原始块 ID，
   与既有有界轮次共享同一次索引更新，索引修订没有推进时即停止。
   首次拒绝时撤回临时条件链接及效果，原来的选区发布与独立校验
   保持生效。复用正常边、Phi 输入和谓词归属，没有构建新图或
   逐条件重算索引。
   [原始拒绝轨迹](../../../artifacts/decompile/main-f0190-printvm-event-diagnostic/trace.log) ·
   [基线复现](../../../artifacts/decompile/main-f0190-printvm-release-tests/baseline.log) ·
   [行为回归](../../../tests/integration/conditional_argument_keep_edges.mjs)

## 穿过已内联测试的实参归属（2026-12-08）

1. **共因。** 调用的实参归属只沿保留的谓词根传播。一个选择的
   直接消费者已内联到外层测试时，保留谓词索引不需要再给它一条
   记录。旧传播在跨层传播时漏掉实际的内联根，导致更早
   的选区无法进入同一实参。真实方法和 O0 的独立夹具在首个可选链
   处复现 `kPrefixEvent`。
2. **近邻。** 48 个探针对照两种链长、命名与计算属性、严格和
   宽松比较、普通与分相路由。行为夹具还覆盖 `catch` 内的调用。
   测试在首个实参替换外层方法，并使用可抛错的属性读取与
   ToPrimitive，验证查找的时机以及被短路的部分没有执行。
3. **适用条件。** 当前消费者的已有内联根必须对应一个可索引
   的选区。经过该选区的实参仍须通过区间、作用域和原派发证明。
   含异常观察的独立快照保留拒绝，原普通路线和上一轮的后续实参
   夹具保留既有语义。
4. **所有者。** `PropagateReferencePrefixes` 共用 `OperandOwner`
   已使用的内联根，以现有 `SelectionScopeIndex` 解析父级。
   通过同一个依赖闭包发布，独立复验重查所有原始用途。
   现有路径缓存和跨调用判定继续生效，无新图、索引或求解。
   [根与前缀证据](../../../artifacts/decompile/main-f0155-wantmgr-predicate-trace/trace.log) ·
   [SDK 复现](../../../artifacts/decompile/main-f0155-wantmgr-fixture-evidence/baseline.log) ·
   [行为回归](../../../tests/integration/retained_predicate_operands.mjs)

## 嵌套选择中的保持边（2026-12-08）

1. **共因。** 分相选区已发现多个测试和其中一个测试的子选区。
   保留值的前缀分析只沿标量条件归属和当前层 Phi 边找后续读值。
   同一 Phi 的子选择持有后续保持边时，外围选择无法封闭，调用
   的后续实参检查随即拒绝这条控制边。两个真实方法的指令布局
   相同，独立编译的 O2 `try` 和 async 近邻复现同一拒绝。
2. **近邻。** 可选调用、可选属性、不同空值回退和带挂起的实参
   复用共同条件。测试在首个实参中替换外层 callee，并在访问器、
   内层调用、外层调用和 await 前逐个注入异常。
   把保持误作空值回退会改变数值 0，重复读取会改变观测序列。
3. **适用条件。** 子选区必须已归属给同一原始 Phi 的父选择。
   每个被转发的读取仍须追到确切的原始 Phi 输入和正常边。
   竞争的标量归属和边归属保持拒绝。已有放置和独立复验继续证明
   执行顺序、异常和接收者。
4. **所有者。** `DiscoverPhasedPhiSelections` 借用已有选区的
   父子关系，把同 Phi 的归属查询压缩到当前祖先。只有直接边
   无法覆盖保持读取并且证据中已有子选区时，按原始边建立按需
   归属索引。后续仅检查该值的原始用途，无需遍历其他子树。
   调用放置复用选区证明，无新增图、邻接或求解。
   [首个拒绝](../../../artifacts/decompile/main-f0153-playback-later-edge-trace/trace.log) ·
   [子选区见证](../../../artifacts/decompile/main-f0153-playback-condition-owners/trace.log) ·
   [行为回归](../../../tests/integration/conditional_argument_keep_edges.mjs)

## 条件结果的同次寄存器快照（2026-12-08）

1. **共因。** 两个纯寄存器拷贝读取同一原始 Phi，却保留两个独立
   源码观察。内层选择无法作为外层测试的一次保存，外层调用前缀
   因此缺少完整选区。真实记录和 SDK O0 的分相可选调用复现同一
   引用拒绝。提交保存后，选区发现也须识别其保持边读取的绑定。
2. **近邻。** 命名与计算成员、两层与三层可选链、参数与调用结果、
   直接返回与再次测试覆盖同一机制。普通路线与 O2 提供相同语义的
   对照。循环试件改变首次快照支配关系、输入值或结果值域，检验
   不能共享的情况。`try` 与 `catch` 行为测试注入 getter 与
   调用异常，并验证外层成员查找早于第一个实参的副作用。
3. **适用条件。** 两个可擦除的纯拷贝必须读取同一语言 Phi，
   前一个成功完成点支配后一个读取，替代值仍须满足原值域。
   原选区另外证明首次测试保存和每个后续读取的可用性，包括
   Phi 来边。树操作数复验只在确切消费点接受赋值，其他观察核对
   同一个已保存的符号。异常暂存沿用原有条件。
4. **所有者。** `DominatingSnapshots` 共用阶段支配证明和原 SSA
   用途链，临时拷贝候选按原值和支配顺序成组。仅在成员引用仍缺
   证明且找到可复用快照时，现有实参重试协调一次重新放置。别名
   会改变可见用途及各执行根，已有计划不能原地更换该前提。
   重放借用同一方法图、支配、词法和迭代证明，独立复验仍检查
   引用、异常派发及操作数，没有新增控制图或支配求解。
   [基线失败轨迹](../../../artifacts/decompile/main-f0153-mirror-phase-first-trace/trace.log) ·
   [行为回归](../../../tests/integration/retained_predicate_operands.mjs) ·
   [支配反例](../../../tests/unit/source/exception_copies_test.cc) ·
   [记录对照](../../../artifacts/decompile/main-f0153-mirror-scoped-final-parity/comparison.json)

## 经内部调用供给的对象字段（2026-12-08）

1. **共因。** 保存结果复验可以闭合条件实参和其内部成员调用。
   旧字段重查只接受选择直接供给字段的情况。如果选择经一个或多个
   已有求值节点才写入字段，字段计划就继续使用先前未闭合的区间。
2. **近邻。** 独立编译用例覆盖命名与计算成员、捕获与参数、带守卫的
   导入读取，以及条件调用的结果经乘法和加法才写字段的情形。O0 和
   O2 在真实行为中分别核对选中与跳过的 getter、调用接收者、字段
   顺序及异常。把外层方法读取挪到字段求值之后会调用另一个方法。
3. **适用条件。** 选择供给确切的字段值操作数，字段属于待验证的
   构造，外层成员实参仍缺引用证明。新增调用须由选择或其谓词
   前缀的证明闭合。计算键、外部对象观察、异常及引用区间仍遵守
   原有字段、调用和树校验。
4. **所有者。** `OperandSelections` 复用现有操作到执行根及执行根
   输入的列。保存结果沿这份确切输入触发原有的一次字段重查，无
   新增图、索引、遍历或求解入口。扩展失败仍由同一事务回滚。
   [字段区间诊断](../../../artifacts/decompile/main-f0151-recharge-field-exposure-trial/trace.log) ·
   [行为用例](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [记录对照](../../../artifacts/decompile/main-f0151-recharge-final-parity/comparison.json)

## 扩展谓词前缀中的已保存调用（2026-12-08）

1. **共因。** 已经恢复的内层调用作为另一选择的谓词前缀执行。
   `ReferenceArguments` 的值链止于谓词，旧发布没有把新调用证明
   交给实参的外层引用。即使触发扩展，旧合并也会因已有树根和
   扩展树根相同而丢掉有效提案。实样本中两个相同根都观察到，SDK
   O2 的前缀变体复现调用引用拒绝。
2. **近邻。** 命名与计算成员、捕获与参数、带导入守卫及丢弃读取的
   O2 变体使用同一规则。原源码的成员查找早于实参副作用，移动查找
   能读到替换方法。逐事件行为对照还验证短路和异常。O0 及严格比较
   变体仍待其它求值归属证明。
3. **适用条件。** 前缀必须由已核验的选择行登记，且选择的实参消费点
   属于尚待处理的成员引用。仅合并同一个根的身份，新增操作数必须
   仍处于原放置，完整区间与异常证明独立复验，失败由事务回滚。
4. **所有者。** `TryResultSavedSelections` 复用现有选择行、谓词前缀和
   实参所有者。收集新调用时复用字段前缀检查的列表，并沿排序后的
   调用 ID 查询。后续仍调用原来至多一次的保存结果扩展，复用已
   验证的异常阶段。没有新增控制图、边或求解入口。
   [原始前缀和父调用](../../../artifacts/decompile/main-f0151-mainview-prefix-owner-trace/trace.log) ·
   [行为夹具](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [实包对照](../../../artifacts/decompile/main-f0151-mainview-final-parity/comparison.json)

## 共享测试入口和结果合流（2026-12-08）

1. **共因。** `SelectionDecisionJoin` 会返回从共享控制继承的边界。
   当它正是末端谓词的入口时，块入口 Phi 已经产生，包括该谓词所用
   调用的实参。将它视为该谓词的结果会在联合选择归属链中引入反向边。
   `f917c6fba` 保护了循环之前的引用种子，本例的种子落在误构的循环内。
2. **近邻。** 带拷贝及拆块的定向断言保持外层真正的前向结果合流，并
   拒绝把当前测试入口当成结果。现有 O0/O2 循环中的跨区成员引用行为
   对照继续覆盖 getter、接收者、短路及异常。专项编译探针未生成
   真实样本的同一控制布局，实包回放验证从归属到发布。
3. **适用条件。** 当前块的 Phi 在入口处取值，随后的谓词无法产生
   此次入口已选择的值。后续迭代的值仍由实际回边提供。不同块的
   合流仍只是候选，必须通过原始来边、保存点、求值范围及效果复验。
4. **所有者。** 联合选择发现和条件表达式的实参祖先查询共用
   `SelectionDecisionJoin`。只核对现成块身份，不建图、复制边或再求解。
   [失败链](../../../artifacts/decompile/main-f0151-invoice-joint-links/trace.log) ·
   [单元断言](../../../tests/unit/source/joint_selection_use_test.cc) ·
   [实包对照](../../../artifacts/decompile/main-f0151-invoice-final-parity/comparison.json)

## 嵌套严格比较的顺序前缀（2026-12-08）

1. **共因。** `DigitalPersonActivityPage` 的方法 `1928783` 在严格比较
   前执行 getter。`ArgumentPrefixes` 能给实际调用实参保留 getter，却无法
   证明这里的读取。SDK O0/O2 嵌套比较变体在同一成员引用关卡复现。
2. **近邻。** 定向测试覆盖命名与计算成员、多个丢弃读取、反转条件、
   短路路径及异常。左操作数本身有副作用的 48 个近邻保持原结果，受阻
   的形态需证明 getter 位于两个操作数之间。无额外条件读取的近邻保持
   原发布。增长探针核对到 800 个按序读取。
3. **适用条件。** 候选须来自已定位的成员实参。原控制臂入口由当前条件
   所有，所有有序事件必须按丢弃根的顺序完整执行，再执行原标量比较。
   有其它入口或在测试操作数中间穿插的效果时，当前逗号前缀无法表达。
   树流复验前缀中每个原始事件，操作数校验继续验证分支实际读取的值。
4. **所有者。** 正常路线复用 `SelectionArmCoverage`、已验证控制边及
   `SelectionRegion::original_prefix`。仅缺少归属的候选复查原臂至谓词
   的线性区间，借现有表达式所有者查询，延迟分配前缀记录，且保留原
   合流及 Phi。无新增图或单独的求解入口。
   [失败轨迹](../../../artifacts/decompile/main-f0151-digital-second-method-trace/trace.log) ·
   [测试日志](../../../artifacts/decompile/main-f0151-digital-scalar-final-tests/ctest.log) ·
   [定向对照](../../../artifacts/decompile/main-f0151-digital-scalar-prefix-parity/comparison.json)

## 嵌套谓词的调用实参前缀（2026-12-08）

1. **共因。** `FindConditionalExpressions` 已证明 PC `999` 属于比较
   调用的 eager 实参。但嵌套谓词的路径只看根的本地放置，漏掉其已验证的
   实参前缀。平铺谓词已通过原有所有者索引使用此事实。
2. **近邻。** O0/O2 夹具覆盖嵌套条件、反转分支、命名及计算成员，以及
   合流上三条来路传入两个值。省去丢弃 getter 会改变执行轨迹。严格
   比较前的独立 getter 尚无已验证调用实参前提，下一方法复现该缺口。
3. **适用条件。** 前缀须已绑定一个确切实参，且原表达式所有者为当前
   谓词。原始条件臂与 Phi 覆盖、求值区间、成员接收者均独立复验。
4. **所有者。** 正常求值的 `ArgumentPrefixes` 保留原事件与使用点；
   平铺和嵌套发现共享现有 `candidate_roots` 查询，无新增索引、图或求解。
   [真实轨迹](../../../artifacts/decompile/main-f0151-digital-nested-prefix-trial/trace.log) ·
   [定向夹具](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [逐条对照](../../../artifacts/decompile/main-f0151-digital-child-prefix-parity/comparison.json)

## 前一实参谓词中已内联的读取（2026-12-08）

1. **共因。** 复验 `MyAddressModifyActivityPage` 第一个实参时，已验证
   的比较调用是 PC `971` 前缀的根，PC `948` 读取是它的急切操作数。
   前缀检查只匹配根操作，误把读取当成另一个表达式的事件。独立编译
   的 O0/O2 命名和计算成员变体同样在该前缀关卡拒绝。
2. **近邻。** 定向变体包括命名与计算成员、普通调用及严格比较组合、
   前一实参有两个条件值、下一实参有独立条件。删除被执行的丢弃值读取
   会改变轨迹。SDK 捕获变量变体先遇到受守卫读取的调用义务，仍待恢复。
3. **适用条件。** 操作须已经内联到确切的前缀根，根属于正在复验的
   较早实参。原操作继续按同一异常派发和局部状态核对。该读取不跨越
   分支，分支的跳转和合流由原有条件证书负责。
4. **所有者。** `OperandSelections::Prefix` 复用内联根和更早实参步骤。
   只有原检查将拒绝的操作才查找其现有根，构建与复验走相同校验，无
   新增图、索引或求解入口。
   [真实拒绝轨迹](../../../artifacts/decompile/main-f0149-address-prefix-first-refusal/trace.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [定向报告](../../../artifacts/decompile/main-f0149-address-final-tests/ctest.log)

## 已发布谓词前缀中的首次保存（2026-12-08）

1. **共因。** `HomeMallFragmentPage` 的条件选择已经完整。PC `108` 的
   比较调用又通过首次保存的区间证明，拥有 PC `98` 的属性读取。复验的
   新保存根查询只检查主分支，丢失由同一选择前缀持有的比较调用。命名和
   计算成员的 O0/O2 变体在同一成员引用关卡复现。
2. **近邻。** 对照覆盖计算成员、命名成员、同一 `try` 中后续独立选择、
   空值与非空值、getter 抛错和调用接收者。提前保存的反例改变可观察
   求值顺序。显式取反加 `&&` 与在首次保存前增加短路条件的探针仍拒绝，
   这些形态的条件区域和后续执行归属尚待单独追踪。
3. **适用条件。** 已有选择必须在复验后保持原归属，且引用现有组合中已证明
   的根。首次保存须支配后续读取。接续的成员调用仍通过原始区间、实参
   使用点、接收者及异常派发的独立验证。
4. **所有者。** `TryResultSavedSelections` 对已发布和新行使用同一个保存根
   查询，复用有序的组合根及已有选择前缀。检查与前缀和操作数数目相关，
   无新增图或求解入口。保留原有发布事务、接续上限和独立复验。
   [旧版轨迹](../../../artifacts/decompile/main-f0146-home-mall-trace-snapshot-reads/trace.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [定向对照](../../../artifacts/decompile/main-f0146-home-mall-final-parity/comparison.json)

## 多层条件实参的谓词前缀（2026-12-08）

1. **共因。** `UnifiedCustomerServiceTextView` 最内层选择经捕获赋值供给后继
   谓词。`OperandSelections::OperandOwner` 只认可直接供给成员调用的谓词，
   所以内层分支在复验时缺少调用实参归属。旧引擎在独立编译的三层 `try`
   和生成器变体中同样拒绝跨区成员引用。两层以内的已恢复形态由直接所有者
   覆盖。
2. **近邻。** `try/catch` 与生成器分别覆盖捕获赋值、后续比较、三层和四层
   条件。行为对照覆盖成员在前置实参求值时被替换、不同位置提前停止，以及
   比较调用与 getter 抛错。去掉已执行的丢弃值 getter 会改变轨迹，夹具保留该
   反例。相近的 O0 变体仍可能先卡在成员取值或受守卫赋值。
3. **适用条件。** 内层选择须通过已有的急切操作数所有者链到达已识别的成员
   实参。调用和挂起边界仍有各自的验证，独立保存在成员读取之前的选择仍
   保留原绑定。发现归属后还须通过原有的实参前缀、作用域和依赖闭包检查。
4. **所有者。** `OperandSelections` 复用谓词所有者和已有 `SelectionScopeIndex`。
   临时状态按候选区域计量，只在已有成员实参且存在相关链接时申请。每条链接
   至多展开和回填一次。发现和复验共用同一过程，无新增图或重新求解。
   [首次拒绝](../../../artifacts/decompile/main-f0145-customer-operand-owners/real.log) ·
   [编译夹具](../../../tests/integration/phased_phi_argument_catch.mjs) ·
   [定向测试](../../../artifacts/decompile/main-f0145-customer-final-tests/ctest.log)

## 已放置外层调用中的待恢复实参（2026-12-08）

1. **共因。** `ClickRecordManager` 的条件合流值 33 供应调用 879 的
   实参。`ReferenceArguments` 把它归入外层调用 899 后，分相发现
   只检查外层的成员属性，返回无待放置调用。SDK API 24 的生成器和
   `try/catch` 夹具都复现相同拒绝，O0 还经过原有的寄存器拷贝。
2. **近邻。** O0/O2 对照捕获变量与参数、调用与严格空值测试、内层
   调用未执行和已执行、getter 副作用、接收者及逐事件注入异常。
   删去副作用的反例只在条件实参实际执行时改变观察。带真实 TDZ 的
   `try-incoming-call` 在两版仍保留受守卫读取拒绝，待其独立的前缀
   与异常义务通过后处理。
3. **适用条件。** 需求由已有用法索引中的精确实参产生，沿原祖先传播至
   原始拷贝。既有已完成引用边界限制传播，内层和外层分别保持自己的
   求值顺序，最终仍须独立核对异常和接收者。布尔发现与计算保存归属
   的消费者共用 `PendingArgumentCall`。
4. **所有者。** `ReferenceArguments` 在原归属遍历中按需记录被外层
   遮住的待放置调用，最坏增加每个操作或值一个整数。分相选择和组合
   复用同一索引与 `ReferenceCompletionOrder`，外层区间查找仍读取原
   归属。没有第二次祖先遍历或额外构图路径，增加的存储由索引所有者
   计入保留成本。
   [旧版回归](../../../artifacts/decompile/main-f0143-click-confirmed-baseline-test/base.log) ·
   [O0 拷贝见证](../../../artifacts/decompile/main-f0143-click-nested-o0-effects/real.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 循环前向出口的值区间入口（2026-12-08）

1. **共因。** `BuildRegions` 找到首块 55、尾部合流 59 的闭合区间，
   首块是循环前向出口的落点，因此被障碍计数拦下。SDK API 24 的
   O0/O2 变体在内层标签、共享落点和最终落点复现调用拒绝，普通
   循环及无额外落点的对照已完整。
2. **近邻。** 集成测试覆盖进入、跳过和迭代两次后从不同出口离开，
   核对普通和导入接收者、空值分支、读取次数、调用身份和逐事件异常。
   控制单测交换块编号、拆边，并将转移目标改为区间内部和合流，
   验证原区间不能用于这些入口。
3. **适用条件。** 原支配和后支配区间证明必须成立，前向转移只能
   从原首块进入完整区间。共有的合流除区间自身的来边外不能有独立
   来边。转移源和外层锚点需要留在外层投影。
4. **所有者。** 局部值区间发现将已有障碍标记区分为落点和排除点，
   继续在同一遍扫描中计数。外层投影和独立复验复用已有节点映射，
   只有首块既是局部成员也在外层有索引。新接纳的区间沿用按不相交
   块构建局部投影的路径，200/201/400/800 的定向规模测试通过。
   [控制回归](../../../tests/unit/source/forward_layout_test.cc) ·
   [行为回归](../../../tests/integration/loop_member_selection.mjs) ·
   [真实记录对照](../../../artifacts/decompile/main-f0143-service-final-parity/comparison.json)

## 嵌套分支的属性键通往原始合流（2026-12-08）

1. **共因。** 内层选择的结果由属性读取消费，属性读取已拥有外层
   分支的一条 Phi 输入。旧版定位实参范围时从表达式根只尝试找条件
   出口，因而拒绝带 getter 效果的键选择臂。调用形式和严格比较形式
   的键测试都在 SDK API 24 O0/O2 复现外层引用拒绝。
2. **近邻。** 覆盖带两级测试的合流、分支结果直接传给调用、属性键
   没有内部选择的对照。行为回归逐事件抛错并核对接收者。用直接键替换
   键选择会丢失正常路径中的观察，外层短路时的观察不变。
3. **适用条件。** 从现有的唯一源码观察到精确的 eager 表达式根，
   其消费者须已登记为原始 Phi 输入。后续查询沿原合流值继续定位
   实参。具有独立观察的值保留原有多读约束，所有区间与来边仍需复验。
4. **所有者。** 正常选择发现复用 `IndexSelectionRoots` 的表达式
   根及 `EvaluationKind::kPhiInput` 的准确使用点。实参范围仍在原
   `nested_argument` 备忘查询内传播，每个值处理常数次。构建和回放
   共用此入口，未新增图、索引或求解。
   [发现轨迹](../../../artifacts/decompile/main-f0143-cloud-discovery-trace/real.log) ·
   [O0/O2 等价形态](../../../artifacts/decompile/main-f0143-cloud-fixture-first-fix/) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 构造臂内的条件快照（2026-12-08）

1. **共因。** 构造就绪索引先根据唯一值使用建立父边。
   `FeedItemView.mjs` 构造臂里的捕获读取已由标量测试前缀保存，比较只读取
   保存值。旧索引用值使用父边挡住了此前缀的执行归属。直接数组和
   对象字段的 O0/O2 夹具在基线复现同一成员引用拒绝。
2. **近邻。** 同时覆盖两侧数组臂、父对象字段及同级字段、严格和
   宽松比较、交换 getter 与捕获读取顺序。对照执行检查 getter 改写
   捕获变量时测试所见的值，以及短路、异常、调用成员读取和接收者。
3. **适用条件。** 执行归属必须已在条件发现中检查过原标量测试的
   前缀区间。保留现有数组臂事件覆盖，分支发布、调用区间和树校验继续
   检查顺序及独立的读写义务。没有前缀证明的快照仍需原先的就绪检查。
4. **所有者。** `FindSelectionExpressions` 记录标量测试的原始前缀，
   `ConstructionDependencies`、表达式输出和树流复验消费该归属。
   变更只写已有的父边与角色，两者在原前缀扫描中更新，没有新增图、
   索引、求解或二次遍历。交换顺序的反例基线已完整，语义对照仍通过。
   [基线夹具](../../../artifacts/decompile/main-feed-item-condition-baseline-test/base.log) ·
   [前缀诊断](../../../artifacts/decompile/main-feed-item-f0143-condition-prefix-trace/real.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 对象字段内首次保存实参（2026-12-08）

1. **共因。** `PhaseSnapshotReads` 已证实 PC `389` 的正常完成支配
   PC `399` 的首次读取，而首次读取支配剩余观察。第一次所有权
   缺失在 `Composition::Eligible`，它拒绝同一对象构造的现有字段
   前缀。SDK API 24 O0/O2 的直接和嵌套字段复现此处的成员引用
   拒绝，不涉及控制图形状或采用哪种成员名。
2. **近邻。** 原始读取可以位于直接字段、嵌套字段和带后续字段的
   字面量中，成员查找可为名称或计算键。O0/O2 行为对照按事件注入
   异常，核对短路、未求值的后续字段、成员接收者和异常去向。
   计算字段的键在前缀外已可用、以及由值前缀提供两种情形分别验证。
3. **适用条件。** 前缀和消费点必须属于同一已验证对象区间，原有
   首次保存、原始求值顺序和异常快照检查全部成立。前缀只能在字段
   值处执行，计算键须已可用。由前缀定义计算键还需要独立的键前缀
   表示，`field-arguments-key-in-prefix` 持续覆盖该缺口。
4. **所有者。** 分相保存组合拥有实参的吸收证明，字段计划保留同
   一套事件归属，只按实际吸收结果更新前缀范围与反查。首次发布和
   延伸发布共用此更新，既有字段与调用独立复验仍检查修改后区间。
   不增建控制图或求解入口，回滚只保留被更新的三个前缀列。
   [组合轨迹](../../../artifacts/decompile/main-create-point-member-field-trial/real.log) ·
   [键值顺序对照](../../../artifacts/decompile/main-create-point-key-order/results.json) ·
   [行为用例](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 下游归属循环之前的成员引用（2026-12-08）

1. **共因。** `FindJointSelectionUses` 找到首次实参读取并证明它
   支配后续读取。在压缩归属路径时，下游测试与它的候选 Phi 形成
   循环，旧版清除了路径上已找到的早期成员引用。SDK O2 夹具的
   单守卫和多守卫变体复现同一成员引用拒绝。
2. **近邻。** 在循环中改变后续守卫数量、让调用结果经条件和 Phi
   转发，或先求值再查找成员，覆盖了早期引用需要保留、已独立保存
   的值需要保持顺序两种情况。执行对照逐事件检查 getter、成员
   接收者、短路、回调及异常传播。
3. **适用条件。** 归属种子必须来自已有的精确读取。首次保存仍需
   支配所有后续观察。循环中的节点无法从该循环取得外层引用。
   循环之前保留的候选仍须通过原调用区间和独立表达式复验。
4. **所有者。** 联合选择分析复用现有父链和访问状态标出回溯边界，
   每个节点仍只进入和退出压缩栈一次。未新增图、索引或求解。
   [真实样本轨迹](../../../artifacts/decompile/main-notification-joint-cycle-probe/real.log) ·
   [等价形态回放](../../../artifacts/decompile/main-notification-loop-cycle-search/results.json) ·
   [O0/O2 行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 保留已发布选择中的首次保存（2026-12-08）

1. **共因。** `Composition` 的前向组合已能证明 PC `526` 的
   读取由 PC `533` 的首次观察保存，但反向发布遗漏了所属选择
   PC `539`。后续求值区间将 PC `526` 视为独立事件，无法让
   PC `485` 的已完成调用和两个算术后继组成完整实参。新增 O0
   夹具在旧版复现外层成员引用拒绝。
2. **近邻。** O0/O2 夹具覆盖加法、减法、浅层与外层连续实参，
   逐事件注入异常并核对接收者、强制转换、空值短路和 catch。
   保留 `retainedCallBranch` 及 `nested-try` 的既有正确路径。
   这两类在候选扩展到无关谓词或抢占已有候选时分别回退。
3. **适用条件。** 选择必须已经发布且 Phi 完整，实际输入必须由
   正等待成员引用放置的实参持有。当前组合已能放置该引用时，
   保留已证的候选。新的保存仍使用相同的首次观察和后续读取
   可用性、原始顺序区间与异常快照检查。
4. **所有者。** 保存组合复用选择发现返回的 `ReferenceArguments`
   和既有区间记录。独立复验重新核对该谓词的实际操作数。复用
   此前的外层引用扩展与发布事务，沿用同一图和现有求值索引。
   [原始顺序阻塞](../../../artifacts/decompile/main-f0147-cdn-enclosing-order/real.log) ·
   [首次保存轨迹](../../../artifacts/decompile/main-f0147-cdn-predicate-snapshot-trace/real.log) ·
   [夹具基线](../../../artifacts/decompile/main-f0147-cdn-predicate-snapshot-final-red/ctest.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 早期实参中的选择前缀与引用复验（2026-12-08）

1. **共因。** `OperandSelections::Prefix` 检查内联实参尾部时，
   只沿内联表达式树追踪归属。PC `520` 的读取由 PC `554` 的
   选择前缀覆盖，选择的执行点为实参 PC `625`。恢复这项已有归属
   后，`Composition::Verify` 在 `kEarlierArgument` 下又拒绝了
   PC `513` 调用的已登记实参。PC `362` 的实际使用点与登记
   使用点均为 `181`，单独关闭局部引用复用便复现拒绝。
2. **近邻。** 24 个 SDK O0/O2 定向探针覆盖加、减、复合算术、后续
   谓词和保护区外的表达式。关闭局部复用时，直接比较的 18 个探针
   拒绝，另外 6 个使用辅助比较调用的探针已经完整。开启后 24 个
   都完整。集成用例逐事件抛错，核对原始处理器和实参求值顺序。
3. **适用条件。** 前缀必须由既有的早期实参索引映射到正在遍历的
   同一个执行点。局部引用必须绑定同一个使用点，仍需核对原来
   的成员读取、实参角色、事件连续性和异常状态。受前缀切口约束
   的后缀继续使用原有独立证明。
4. **所有者。** 前缀遍历消费原 `EarlierSelectionStep`，组合复验
   复用已建立的局部引用检查。没有新增图、索引或数据流求解，
   构建和回放使用同一个前缀归属规则。
   [独立证明关闭](../../../artifacts/decompile/main-f0145-cdn-earlier-replay-guard/real.log) ·
   [独立证明通过](../../../artifacts/decompile/main-f0145-cdn-earlier-replay-trial/real.log) ·
   [夹具基线](../../../artifacts/decompile/main-f0145-cdn-native-replay-final-red/ctest.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 早期实参中的已验证调用（2026-12-08）

1. **共因。** `OperandSelections::Prefix` 复用 PC `414` 成员读取至
   PC `606` 提交的已证区间。该调用通过加法供应外层第一个实参，
   但跳到提交点的分支跳过了直接遍历用于复用实参的检查。其独立
   前缀登记使 `ordered` 为假。新增 O0 夹具在主线复现拒绝，
   修复前后 trace 也确认第一个实参恢复原有位置。
2. **近邻。** 锁定 SDK 的直接输出、后续条件和紧随的 `try` 均有
   定向探针。加法、比较、复合算术和两个内层调用的 24 个 O0/O2
   探针由拒绝转完整。先计算条件选值、后执行内层调用的 6 个变体
   仍然拒绝，现有前缀证明还不足以恢复这类顺序。集成夹具对每个
   原始事件注入异常，核对接收者、强制转换、实参顺序和异常派发。
3. **适用条件。** 内层引用必须已通过提交可用性和异常去向检查。
   内层结果通过已有的唯一使用点属于同一个更早实参，路径中的
   求值可组合，且先前没有进入条件谓词。子谓词已拥有的前缀优先
   保留该所有权。最终实参仍需通过原始的顺序、守卫及区间复验。
4. **所有者。** `Prefix` 的两条遍历路径共用 `EarlierArgumentRoot`
   和既有的 `EarlierLinkInput`，提交点由 `ReferenceCommit` 提供。
   沿用原有图、异常视图和使用点索引。该修复采用同一项归属检查，
   供构建和独立复验使用。
   [顺序拒绝](../../../artifacts/decompile/main-f0144-cdn-order-baseline/real.log) ·
   [顺序恢复](../../../artifacts/decompile/main-f0144-cdn-order-fixed/real.log) ·
   [夹具基线](../../../artifacts/decompile/main-f0144-cdn-arithmetic-final-red/ctest.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 嵌套调用的保留结果（2026-12-07）

1. **共因。** `OperandSelections::PredicatePrefix` 必须找到已完成
   操作数的保留结果，才能在独立复验中确认前缀仍在原位置执行。
   `CDNDialog` 的内层实参经过多层调用后才有保留结果，旧查询只能
   跟到第一层。候选选择中的 PC `1383`、`1390` 在复验时同时丢失。
   SDK 保留结果分支夹具在旧版复现成员引用拒绝。
2. **近邻。** O0/O2 对照覆盖嵌套调用结果用于后续分支、用于后续
   调用实参以及无处理器的对应分支。每个正常执行事件都注入异常，
   核对成员读取、实参传递、短路、处理器及返回结果。五份实包记录
   转完整。另三份同名记录仍停在各自的引用证明。
3. **适用条件。** 每一步须由已校验组合记录同一操作数使用点及其
   执行归属，最终执行须有实际保留的值。原值和最终值在分支点的
   可用性、最终值在后续成员读取前的可用性及原有前缀异常检查
   继续生效。短路或抛错绕过最终调用时，不能借用该调用当作保留点。
4. **所有者。** 构建和独立复验共用 `OperandSelections` 的
   `CompletedOperand` 索引。在原索引上压缩已走过的链，后续组合
   可以继续从链尾追加证明。一层即可找到保留值的查询仍直接返回。
   现有求值图、控制流、支配和异常证明继续由原分析提供。
   [基线回放](../../../artifacts/decompile/main-f0142-cdn-lost-selection/real.log) ·
   [夹具基线](../../../artifacts/decompile/main-f0142-cdn-chain-final-red/ctest.log) ·
   [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 分相谓词内保存调用参数（2026-12-07）

1. **共因。** 原条件前缀持有 PC `402` 的属性读取。PC `413` 的
   调用虽能证明首次保存覆盖后续读取，却无法转交已有的前缀归属。
   后续读保存值曾被前缀索引误当作观察调用结果。进一步的 PC
   `629` 前缀回放可以越过已经验证的内层调用，但必须承接它所属
   的前一个实参。锁定 SDK 的带捕获与导入两个变体在 O0/O2
   复现首个成员引用拒绝。
2. **近邻。** O0/O2 行为夹具覆盖两个条件实参、在调用后观察两份
   保存值、条件两臂、左操作数强制转换与修改被调用成员。逐事件
   抛错和提前调用观察异常顺序与 TDZ。单个条件实参后跟普通
   常量、条件位于空值回退内的近邻仍需各自的外层引用证明。
3. **适用条件。** 调整的前缀和新使用点必须属于同一谓词。保存
   证明仍需覆盖每个后续读取和原来的异常状态。前缀复验只删除
   已由保存表达式消费的项，保留剩余项的顺序和其他选区字段。
   跳过已验证的内层调用时，外层继续用实际实参顺序和原派发复验。
4. **所有者。** `Composition` 消费既有谓词归属和
   `PhaseSnapshotReads`。选择复验共用实参树归属与完整 Reference 的
   执行点，查询已存在的索引来决定是否扩展到外层调用。未新增控制图
   或求解器。新选区的事务失败时，一次受限回退保留已复验的前缀
   转移，`f0143` 的原失败链保持稳定。
   [首次阻塞](../../../artifacts/decompile/main-f0151-popup-cdn-prefix-owner/real.log) ·
   [回放证据](../../../artifacts/decompile/main-f0151-cdn-execution-owner/real.log) ·
   [行为夹具](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 复用属性结果时保留词法守卫（2026-12-07）

1. **共因。** `startBigCarePopup` 的计算属性结果在首次传入调用后
   还被观察两次，PC `199` 的属性基值读取受原始 TDZ 守卫保护。
   原守卫组合能证明基值和键表达式的顺序，单独运行的结果保存组合
   无法消费这个已配对的读。SDK API 24 O0/O2 在 `try` 中复现
   同一调用拒绝。
2. **近邻。** 普通成员名、计算成员名及观察保存状态的处理器均进行
   O0/O2 行为对照。夹具比较提前调用闭包时的 TDZ、修改调用成员、
   getter 与键求值顺序、属性结果的后续读取和调用抛错时的保存值。
3. **适用条件。** 词法读及守卫必须已有配对，词法读须符合原有唯一
   使用约束。外层属性结果的所有读取仍需由首次保存覆盖，组合的
   原始异常去向和现场仍须一致。处理器观察到保存前后值的路径继续
   由既有异常状态证明处理。
4. **所有者。** `Composition` 复用现有 `PhaseCorridors`、
   `PhaseSnapshotReads` 和读守卫证书。结果保存的构建与复验使用
   同一套求值区间与字面量域规则，复验把原守卫计入同一个表达式覆盖。
   没有新增图、邻接副本或求解。已发布的条件前缀仍需自己的换归属
   证明，这一缺口在 `CDNDialog` 复现。
   [首次失败](../../../artifacts/decompile/main-f0151-popup-use-census/real.log) ·
   [行为夹具](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [前缀归属](../../../artifacts/decompile/main-f0151-popup-cdn-prefix-owner/real.log)

## 条件前缀里的受守卫导入读取（2026-12-08）

1. **共因。** 普通条件发现只让已内联、已迁到 Phi 输入或已作为
   赋值快照的模块读取认领守卫，遗漏了在条件内独立排序的读取前缀。
   真实记录与 O0/O2 夹具因此都丢弃外层条件并拒绝成员引用。
2. **近邻。** 探针分别使用具名和计算成员、全局接收者、捕获和参数。
   单条件及原生空值判断仍走已有路径。行为测试包括捕获初始化前的
   调用和 getter 替换导入活绑定。把导入读取移到 getter 后的两个
   反例都会改变结果或异常。
3. **适用条件。** 必须有原模块配对索引，且同一标量测试已拥有那个
   读取前缀。已有顺序及覆盖检查仍要求两个原始事件和相邻副作用
   符合原执行区间。没有原守卫配对的读取不能通过这个条件取得证明。
4. **所有者。** 模块索引仍负责配对，条件前缀清点只读取原索引及
   当前前缀。选区、求值区间和树复验各自沿用现有校验，无额外图、
   索引或求解。
   [真实拒绝轨迹](../../../artifacts/decompile/main-f0144-share-selection-rejection/real.log) ·
   [行为对照](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [定向逐条对照](../../../artifacts/decompile/main-f0144-share-final-parity/comparison.json)

## 准确使用条件保存值的首次赋值（2026-12-08）

1. **共因。** `FindConditionalExpressions` 调用的实参索引在首次
   发现时忽略 `kPredicateSnapshot` 的赋值出现点。若条件结果先
   成为较大表达式的一部分，再把该表达式的值作为实参保存，前缀和
   臂只能通过首次赋值抵达成员调用。已知条件的重放已有此关系。
2. **近邻。** SDK API 24 的 O0/O2 覆盖单测试、共享 fallback、
   宽松空值判断，以及前置调用、嵌套加法和字面量实参。没有后续
   读取的直接返回与测试是同一批探针中的对照。真实记录的下一个
   `ShareUsagePage.mjs` 缺少另一层条件证明，仍待单独归因。
3. **适用条件。** 已有 `kPredicateSnapshot` 必须带着准确的赋值
   输入。字面量自身定义仍按原分组处理。行为测试替换首次调用的成员，
   对比 getter、转换、接收者、两次条件读取及逐事件抛错；后续读取
   不能把原值的计算再调度一次。
4. **所有者。** `ReferenceArguments` 复用原有保存位置及实参
   归属遍历，赋值关系只提出候选。原来的闭合选区与调用区间
   继续独立证明所有路径、顺序及使用次数，无新增构图或查询索引。
   [首次拒绝](../../../artifacts/decompile/main-f0144-home-selection-rejection/real.log) ·
   [行为夹具](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [定向逐条对照](../../../artifacts/decompile/main-f0144-home-parity/comparison.json)

## 保存条件完成对象实参（2026-12-08）

1. **共因。** `TryResultSavedSelections` 能封闭字段条件中内层调用
   的原始参数区间。此前父调用的发现依赖普通的值使用链，多处读到的
   条件值无法提供通往字段的唯一值链，已有的条件前缀归属也未被消费。
   真实样本及三个独立编译的 O2 变体最终都拒绝外层成员引用。
2. **近邻。** 覆盖单测试、共享 fallback 和共享继续路径，使用普通和
   计算成员访问。行为对照在第一个参数和内层参数中替换被调用属性，
   在各可观察位置注入异常，区分提前读取、重复读取、接收者变化与
   异常路径变化。变体的 O0 输出仍可停在外层引用，尚无本次相同的
   已封闭前缀与字段证明。
3. **适用条件。** 新验证的成员引用必须在同次复验发现的字段条件前缀
   中出现，且该字段的原有实参归属指向待恢复的外层成员。字段证明
   仍要求新鲜对象、唯一外部观察、原定义顺序及兼容的异常现场。
   已发布的字段森林继续按原规则复验。
4. **所有者。** 原有字段森林求证负责定义次序，结果保存组合负责父调用
   区间。只在找到确切的新前缀时重查一次空缺的字段森林。临时成员
   调用集合只收录这次恢复的引用，无新增控制图、邻接副本或全流程重试。
   独立复验同时要求每个字段森林拥有已发布的对象终点，并使用相同的
   字面量实参判定。
   [真实字段区间](../../../artifacts/decompile/main-f0144-care-field-trial/real.log) ·
   [语义夹具](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [定向对照](../../../artifacts/decompile/main-f0144-care-field-inline-binding-parity/comparison.json)

## 谓词操作数的纯寄存器传递（2026-12-07）

1. **共因。** 分相的 `OperandSelections::Prefix` 遗漏了同一谓词
   已认领的传递，导致 `ApplyPhaseSelections` 拒绝把已处于内联位置
   的传递登记为独立根。原始夹具在 PC 78 保存第一个条件值，在
   PC 109 用作加法操作数，PC 115 测试该加法结果。
2. **近邻。** `try`、`catch` 均复现。交换两操作数，改用显式空值
   判断，或让两侧都使用可选链，O0 触发相同的放置冲突。O2、普通
   路线及不含外层调用或不含外层条件的对照在基线上已完整。
3. **适用条件。** 必须有已定位的选择传递，且其消费者属于正在
   校验的谓词。前缀仍要求该操作为纯传递，既有依赖闭包继续核对
   内外选择及使用点。现有可观察快照反例保留拒绝，行为对照继续
   核对 getter、接收者与抛错点。
4. **所有者。** `Prefix` 和 `PredicatePrefix` 共用
   `TransportOwner` 与 `PredicateOwns`。构建和复验复用同一调用
   前缀检查。新增查询在既有索引上完成，无新增图、索引或求解。
   [基线轨迹](../../../artifacts/decompile/main-sibling-phase-traced-prefix/sibling-try-O0.log) ·
   [行为回归](../../../tests/integration/retained_predicate_operands.mjs)

## 条件构造中的求值效果归属（2026-12-07）

1. **共因。** `ConstructionDependencies::CoversArm` 首先拒绝了
   `FeedItemView.mjs` 的构造臂。原有构造依赖只把结果值接到使用点，
   因此遗漏了分支丢弃值的读取、谓词前缀和实参前缀。普通构造发布和
   成员引用的后续重试都查询这项覆盖。SDK O0/O2 的直接数组和对象字段
   变体在基线上也落到成员引用拒绝。
2. **近邻。** 定向夹具覆盖直接数组实参、嵌套条件只出现于一臂或
   同时出现在两臂、条件数组作为对象字段及其前后的同级字段。
   行为对照检查 getter 顺序、接收者、动态替换成员和逐事件抛错。
   删除丢弃值读取的负面对照会改变行为。复用范围由条件构造的普通
   路线验证，分相构造沿用它自己的所有权证明。
3. **适用条件。** 实参前缀须已有确定的使用点归属，臂内效果与谓词
   前缀须已有确定的选区或分支归属。每个事件仍计入一次，构造臂的
   来边、区间及事件总数仍需吻合。包含这些效果的选择及操作数还需
   通过各自的放置要求，发布时保留独立的选区和效果顺序校验。
4. **所有者。** 两处普通构造入口复用 `ConstructionDependencies`。
   原有依赖索引消费 `ArgumentPrefixes` 和 `SelectionRegion` 已记录
   的事实，保留既有表达式归属。`SelectionArmCoverage` 独立复验这些
   效果在最终选区中的归属。额外工作是遍历现有前缀列表，无新增图、
   邻接副本、路径索引或支配求解。
   [真实记录基线](../../../artifacts/decompile/main-f0151-feed-item-arm-readiness/real.log) ·
   [接入全部归属的追踪](../../../artifacts/decompile/main-f0151-feed-item-complete-effects-trial/real.log) ·
   [行为夹具](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 作为分相条件臂结果的已验证调用（2026-12-07）

1. **共因。** `UnifiedCustomerServiceTextView.mjs` 的后续谓词读取
   赋值结果时，旧条件臂查找把原始写入输入当作独立观察，没接上已验证
   的内层选区。接上赋值后，谓词调用的已验证成员读取仍被当作另一项
   独立效果。两项证明齐备时，外层选区可以发现，但还需要重新提交
   给原有的实参区间校验。
2. **近邻。** 独立 SDK 夹具验证生成器、捕获一个外层赋值和
   `try/catch` 三种 O2 布局。逐项对照两个成员的接收者与读取次数、
   运行期间替换成员、被丢弃的属性读取、捕获值观察、抛错与正常完成。
   O0 回放和同时捕获两个赋值的夹具仍有缺口。它们的首个未证义务
   尚需分别验证。
3. **适用条件。** 赋值必须属于原已验证选区，成员读取须属于同一测试
   的已发布调用前缀。借用前缀仍需已知的实参或字段需求。出现尚未放置
   的成员调用且已验证的内层调用恰好供应其原始参数 Phi 时，才重放。
   多观察仍由既有保存值和赋值证明处理。
4. **所有者。** 选择发现查询原有 `PhaseSelectionOperand`、
   `AssignmentProducer`、`phase_references` 和 `phase_prefixes`。
   `RefreshPhaseSelectionExecutions` 在同一图上验证请求的外层
   成员引用与既有证书。没有新增控制图、路径索引或支配求解。
   [首个拒绝](../../../artifacts/decompile/main-f0151-customer-service-text-arm-trace/real.log) ·
   [已发布前缀](../../../artifacts/decompile/main-f0151-customer-service-checked-prefix/real.log) ·
   [行为夹具](../../../tests/integration/phased_phi_argument_catch.mjs)

## 共用分支的条件实参（2026-12-07）

1. **共因。** `FeedTabView.mjs` 的 PC `1393` 的条件结果供同一
   实参内 PC `1485` 的测试。局部节点没有后续，也没有独立的选区，
   因为 PC `1330` 的复合条件已持有共同分支。普通实参查找没有取得
   这条继承的合流，导致带副作用的前缀弃用。SDK O0/O2 夹具复现
   这一调用引用拒绝。
2. **近邻。** 验证共享假臂、共享真臂、反向比较操作数和带导入守卫的
   共享臂。局部合流对照仍走原有查找。夹具对照原成员读取、运行期间
   替换成员、丢弃的 getter 和逐事件抛错。另一个在比较右操作数中带
   独立逗号前缀的夹具仍拒绝，后续需验证它的操作数间效果顺序。
3. **适用条件。** 仅在已验证的复合条件明确给出后续测试与合流时，
   用原 Phi 提出实参归属。丢弃的 getter、导入守卫及原始来边仍由
   区间与树复验处理。没有独立区间证明的候选仍被拒绝。
4. **所有者。** `IndexSharedDecisionJoins` 统一读取既有
   `ControlDecision`，供普通选择和短路测试保留分析消费。普通路线
   用同一次控制节点扫描把原来的所属标记替换成合流位置。没有新增
   控制图、路径枚举或支配求解。
   [旧版诊断](../../../artifacts/decompile/main-f0151-feed-tab-route-trace/real.log) ·
   [候选诊断](../../../artifacts/decompile/main-f0151-feed-tab-shared-decision/real.log) ·
   [O0/O2 夹具](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 外层分支汇合的条件实参（2026-12-07）

1. **共因。** `CustomBottomPayAuthPopupView.mjs` 与 O0/O2 夹具在
   成员实参中先计算一个带副作用的条件值，再用它驱动下一个条件。
   后一个条件缺少局部后续，但它的候选选区已识别由外层持有的合流。
   实参查找丢掉这项结果，导致完整调用区间缺失。真实样本的 PC
   `1128` 及其后续测试 PC `1206` 可在旧版和候选日志中对照。
2. **近邻。** 两个外臂都有嵌套条件和仅一个外臂有嵌套条件均复现同一
   拒绝。把内部条件直接放在实参位置时，局部后续提供原有的结果证明。
   各版夹具保留 getter、抛错和实参求值期间的成员替换，省略丢弃的
   getter 会改变轨迹。有后续且含额外独立语句的分相路径由原有机制验证。
3. **适用条件。** 实参归属可沿已发现选区的确切 Phi 继续查询，完整
   区间仍须覆盖每条原始来边和受保护的事件。未发现选区、无确切结果
   或区间效果不完整时，沿用原拒绝。未拍平成单个选区的外层循环及
   分相控制保持各自的验证路径。
4. **所有者。** 普通选区分析已经维护测试与合流 Phi 的对应，实参查找
   在原有结果表上做常数时间查询。选择区间和树校验独立检查值、执行
   次数、效果和位置，未新增构图或支配求解。
   [旧版诊断](../../../artifacts/decompile/main-f0151-bottom-pay-auth-route-trace/real.log) ·
   [候选诊断](../../../artifacts/decompile/main-f0151-bottom-pay-auth-selected-output/real.log) ·
   [O0/O2 行为测试](../../../tests/integration/conditional_argument_arithmetic.mjs)

## 短路保留来边上的成员实参（2026-12-07）

1. **共因。** `AreaWideBenefitsView.mjs` 与 SDK O0/O2 夹具都有
   一段带副作用的条件表达式，随后有短路测试与保留来边。原选区发现对
   测试到 Phi 的衔接已有证明，但成员实参发现把 Phi 来边当成查找终点，
   因而无法证明完整的成员读取、实参与调用区间。
2. **近邻。** 夹具覆盖短路结果直接作为调用实参、作为另一个条件的输入，
   以及再嵌套一个带 getter 的条件。注入 getter、键计算和调用处的
   异常，并在实参求值期间替换成员，核对原接收者、方法读取次数和次序。
   在提前保存赋值并另有独立观察的近邻上，原调用引用拒绝仍可复现。
3. **适用条件。** 查找只沿已选的测试和保留来边证明继续。入口仍受原
   实参归属限制，保留来边必须由共同的短路证明给出。所选的路径还需要
   原有区间、顺序及树校验。保存到本地变量后另有观察的路径仍由自己的
   快照证明处理。O0/O2 行为对照显示删去丢弃的 getter 会改变轨迹。
4. **所有者。** `FindJointSelectionUses` 提供原始短路测试与保留来边，
   普通选择发现和发表复验沿用同一观察。查找延用现有的逐值记忆化，
   每次新增来边检查为常数开销。区间与树仍独立核对可用性、值等价、
   求值和异常。分相路线不经过此查找。
   [O0/O2 夹具](../../../tests/integration/conditional_argument_arithmetic.mjs) ·
   [旧版失败](../../../artifacts/decompile/main-f0151-area-wide-baseline-regression/ctest.log) ·
   [样本对照](../../../artifacts/decompile/main-f0151-area-wide-final-parity/comparison.json)

## 条件实参的赋值结果与无用词法读取（2026-12-07）

1. **共因。** `f0151/1718126` 原始 PC `1583` 的词法写入和 PC
   `1586` 的判断使用同一合流值。赋值计划已有对应，分相选择原先将判断
   视为第二个独立的值消费点，因而放弃外层成员引用。
2. **近邻。** O0/O2 夹具覆盖直接读取、经纯拷贝进入写入和捕获变量的
   后续读取，也覆盖选择臂中带 getter 的丢弃表达式。无用且已初始化的
   词法读取在 O0/O2 均可出现在调用区间。
3. **适用条件。** 写入与结果须已有同一赋值证明。选择的其余有效观察
   必须恰好供原写入的 RHS，纯拷贝沿现有唯一消费检查处理。
   只有已排除且无独立异常快照的读取可以从调用区间跳过。
4. **所有者。** `AssignmentProducer` 继续维护写入和值对应，
   `CanElideEvaluation` 继续维护活跃性和初始化前提。分相选择复用两项
   证明，保留原调用顺序、选择臂、作用域和异常验证。
   [定向对照](../../../artifacts/decompile/main-next-reference-assignment-parity/comparison.json)

## 所选实参与后续表达式共享的 SSA 立即数（2026-12-07）

1. **共因。** 千问实样和 SDK O0/O2 夹具都把常量置于条件实参的前缀。
   前缀作用域排斥后续外层实参的读取，旧重试又要求外部读取属于同一
   调用的更早实参，因此放弃已验证的成员引用区间。
2. **近邻。** 后续读取为另一次调用或直接外层实参，条件为真假选择或
   空值选择，均经过同一证明。夹具对照 getter、接收者替换、抛错及
   后续实参的原始执行次序。
3. **适用条件。** 候选须是已有类型证明的直接语言立即数，且选区明确
   拥有一次原始读取。getter、可变读取和会抛错的计算仍需各自证明。
   原始 CFG 来边上的 Phi 读取与普通操作数应用同一所有权检查。
4. **所有者。** `ProposeSharedImmediate` 使用已构建的选区所有权，
   将原始操作交给现有立即数重试。复验重新核对同一不可变图上每次读取
   的值、顺序、使用位置及异常语义。
   [O0/O2 夹具](../../../tests/integration/shared_argument_immediates.mjs) ·
   [定向结果](../../../artifacts/decompile/main-next-reference-immediate-cohort/comparison.json)

## 分相成员实参的赋值合流（2026-12-07）

1. **共因。** `q27.mjs` 和独立 SDK O0/O2 夹具均在受保护的调用中
   拒绝保存的成员引用。分支写入已有赋值结果证明，分相选择发现只从
   操作自身的 SSA 结果建立分支所有权，错过原始 Phi 来边上的赋值。
2. **近邻。** 同一赋值后接另一个实参仍经过同一证明。无写入的分相
   表达式与带写入的普通路线复验保持原样。带受守卫读取的调用和另外
   一个前缀事件拒绝分别记录为不同的失败事实。
3. **适用条件。** 赋值必须由求值计划归到确切的 Phi 输入。正常路径
   执行和异常复制仍逐一匹配。夹具比较 getter 的重复读取、setter
   影响成员绑定后的调用、每个效果处抛错和已保存的异常输入。
4. **所有者。** `AssignmentProducer` 继续持有值与写入的对应。
   `SelectionArmProducer` 将选中叶子的同一操作交给分相作用域、
   谓词前缀和异常合成，复用现有拓扑及其执行关系。
   [O0/O2 行为测试](../../../tests/integration/phased_phi_argument_catch.mjs) ·
   [产物对照](../../../artifacts/decompile/main-dynamic-call-reference-roundtrip/comparison.json)

## 计算属性 `super[key]` 的键转换（2026-12-07）

1. **共因。** 已有操作数验证以可移植的键域作为发表条件。直接参数和
   调用返回值都能触发同一拒绝。真实记录 `f0856/4269060` 与
   `f0149/580369` 分别验证了这两个来源。
2. **近邻。** 普通读取、调用、写入和 `try/catch` 都会观察基对象与
   键转换的顺序。Ark 在空基对象时跳过转换，转换替换原型时仍使用
   已取得的基对象。Previewer 正向行为与 Node 的两个反例验证了差异。
3. **适用条件。** 模块须有可发表的 Ark 目标。原始值键保持可移植，
   其他键须保留 SDK 的 `ldsuperbyvalue` 或 `stsuperbyvalue` 语义。
   接收者未初始化、作用域不匹配及独立写入顺序检查仍可拒绝。
   对象简写方法及无 Ark 模块目标的独立输出仍受现有准入约束。
4. **所有者。** 普通与分相操作数验证共用 `CheckSuperKey`，将方言要求
   写入 `OriginalFlow`。记录选定方言与打印复用同一事实，图构建、路径
   查询和求解入口没有新增。
   [O0/O2 夹具](../../../tests/integration/derived_super_property.mjs) ·
   [Ark 行为记录](../../../artifacts/decompile/main-super-computed/ark-preview-traces.json)

## 挂起后共享合流的末端测试（2026-12-07）

1. **共因。** `NotificationUtil.mjs/191756` 的嵌套可选读取和挂起
   已给出确切的后续测试。该测试是同一决策的末端，独立观察它会漏掉
   更早测试直接到达的原 Phi 边。旧版把它作为需完整的前置选区，最终
   丢掉原成员引用。独立 SDK O2 复现相同的跨区引用拒绝。
2. **近邻。** 真实和独立编译夹具覆盖共享合流、真假结果、可选成员读取
   和异步拒绝。附加探针核对三次条件和可选调用，O0 仍有原前缀拒绝。
   真实函数的并发调度和整个应用未复验。
3. **适用条件。** 需要已有前缀的实际消费关系，末端测试未被另一
   选区拥有。挂起成功后的原始控制流必须由普通区间验证接续。
   各原分支仍应提供对应的 Phi 来边，且调用顺序、异常派发、接收者身份
   必须通过独立复验。测试在挂起期间换掉方法，确认调用先前取得的成员。
4. **所有者。** `DiscoverPhasedPhiSelections` 复用已有的前缀消费索引、
   控制来边和独立的完整选区证明。末端测试可按确切谓词进入原
   `ConditionLink`，没有新图、复制或回退入口。
   [真实与编译回归](../../../tests/integration/notification_awaited_selection.mjs) ·
   [定向证据](../../../artifacts/decompile/main-repo-notification-final/)

## 选择臂的单次旧值传递（2026-12-07）

1. **共因。** `JsonUtil.mjs/201812` 的实参发生两次异常阶段相关的
   选区拒绝。前几处能从原保留拷贝恢复，PC 1457 的调用在相同快照下
   仍缺少已证实的完整成员引用区间。PC 1511 原来因分支只有一个
   保留拷贝且含丢弃结果的效果被排除。两处候选依赖同一合流的精确输入
   和顺序义务。逐位置轨迹已验证真实分支的旧值读及单传递。
2. **近邻。** 既有嵌套拷贝、带不同 catch 保存的数值更新、紧邻两个
   引用和模块守卫 O0/O2 回归继续通过。真实回归中的转换会更换原属性，
   并观察是否仍调用先前取出的函数。自增被跳过、转换抛错和已有接收者
   都分别验证。原 SDK 对该真实方法的完整编译输入不可用。
3. **适用条件。** 移到同一表达式的保留结果均有原拷贝组中的来源。
   仅供效果的根须已纳入连续有序的臂，并通过原异常快照与派发复核。
   同快照内嵌实参同样核对实参后一段、调用以及接收者。缺少某个后续
   引用时，备选暂存的事务撤回，原计划继续原有回退。
4. **所有者。** 分相选区事实来自 `DiscoverPhasedPhiSelections`，
   `OperandSelections` 消费同一图和现有成员引用区间。
   `PublishVerifiedSelections` 复用现有放置事务和独立求值复验。
   新的完整性检查只在原先会延后的一次事务里使用，复用已有引用查询，
   不复制图或增加求解入口。后续树仍验证原位置和覆盖。
   [真实回归](../../../tests/integration/json_util_postfix_argument.mjs) ·
   [定向对照](../../../artifacts/decompile/main-repo-jsonutil-final/comparison.json)

## 字面量操作数的迭代器关闭暂存（2026-12-07）

1. **共因。** 原 PC 919 的缓冲对象和 PC 943 的 getter 被归入构造表达式，
   但独立关闭保存按旧语句顺序落在构造之后。两个操作在旧版的原始异常
   来边均需保存，树层的支配要求失败。SDK O0/O2 的内层对象/外层数组
   近邻保留了同一早期值，旧版可通过支配证明，候选将相同的保存移到各
   原始操作。已有属性定义尾部的保存发生在值求完后，仍由其独立阶段证明。
2. **近邻。** 同一对象内验证属性读、成员调用和构造，测试异常、正常关闭、
   关闭 getter 或调用失败、返回与跳过写入。同步的 O0/O2 近邻同时核对
   先读调用属性、参数 getter 抛错和成员调用的接收者。真实程序未做 Ark
   执行对照。动态计算键调用中仍没有独立复现同一关闭暂存拒绝的证据。
3. **适用条件。** 操作必须持有原迭代器关闭入口对应的独立暂存，并且
   是已经核准的字面量操作数，消费关系须相同。直接赋名和方法字段仍
   有自己的语法义务。已有阶段核验从原边找到实际源动作，再验证写入
   的支配、私有槽和异常可见性。源码测试注入 getter 抛错检查后续
   实参不求值、关闭先于报告、异常对象和接收者保持原样。
4. **所有者。** `TreeBuilder::EmbedExpressionStages` 根据已有的
   `NestedLiteralUse` 和 `ForOfEmissionView` 在确切语法边插入保存。
   `TreeEdgeFlow` 核对保存的原始操作、边和入参，`VerifyExceptionStageRecovery`
   继续验证真正的 Before 点。没有新增图、邻接索引或分析回路。
   [原样本行为与位置回归](../../../tests/integration/audio_card_close_snapshot.mjs) ·
   [匹配制品与调用计数](../../../artifacts/decompile/main-repo-audio-card-final/comparison.json)

## 条件对象字段内的两个暂存发生点（2026-12-07）

1. **共因。** 把选择臂中的字段 RHS 调用与字段定义映射到同一值表达式，
   会让两次各自合法的异常保存争用前缀。直接成员引用将保存序列置于接收者
   内，整个引用的入口在保存之前，不能代替实际接收者表达式的入口。
   [构树证据](../../../artifacts/decompile/main-repo-951674-share-stage-roles/trace.log) ·
   [发布证据](../../../artifacts/decompile/main-repo-951674-share-base-probe/trace.log)
2. **近邻。** 两个连续具名字段分别验证各自成员读取和调用。现有实参及字段
   暂存用例复核条件短路、异常及已正常恢复的输出。没有在实际应用里运行。
   [实样行为](../../../tests/integration/share_field_staging.mjs) ·
   [既有异常暂存](../../../tests/integration/literal_catch_snapshots.mjs)
3. **适用条件。** 字段属于数据属性，没有名称安装效果。已有前置保存时，定义
   自身的局部保存放在字段 RHS 完成之后。共享保存维持原有单独验证。成员读取
   只使用由同一原操作、同一异常边配对的接收者暂存入口。提前或重复执行仍受
   原有支配与执行次数验证约束。
4. **所有者。** 构树复用现有字段尾保存形式，操作数适配器消费树流重放已经
   核对的暂存映射。效果、异常分派及到达定义由原发布校验继续验证。
   [构树](../../../src/source/function_tree.cc) · [接收者暂存](../../../src/source/tree_operands.cc)

## 分相对象用于已发布的字段右侧（2026-12-07）

1. **共因。** 分相组合发布了对象和储存值的精确用点。独立效果复验恢复该
   对象区间时，实参及属性读取路径会登记，数组元素的字段值遗漏在该索引之外。
   [实样的区间及用点](../../../artifacts/decompile/main-repo-17d183-g3-use/trace.log)
2. **近邻。** 独立夹具覆盖直接返回、属性读取、函数调用、await、try/catch
   和对象提前逃逸。已发布区间保持原状，两个 O0 实参仍拒绝。嵌套字段、数组
   展开与条件元素的已有行为回归通过。
   [嵌套字段对照](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [实样数组元素回归](../../../tests/integration/staged_file_entry.mjs)
3. **适用条件。** 原操作确实是已验证的分段定义，储存值用途与对象已有内联
   记录一致。复验必须重新确认该对象完整区间、单一观察、原始效果和异常状态。
   提前观察或存在额外读取时仍使用原验证。
4. **所有者。** 分相对象区间索引消费同一个已验证用点，`Objects` 继续提供区间
   及成员事实，组合再核对顺序和异常。首次出现可索引的字段值才会让原先为空的
   引用索引执行既有区间复验。
   [对象引用索引](../../../src/source/phased_object_operands.cc)

## 分相选择使用其实际所属谓词（2026-12-07）

1. **共因。** `DeviceDetailComponent.mjs` 的分相复验把另一支谓词当作前缀所属
   选择。真实样本的前缀证据指向 83，谓词索引指向 124。首错是复验执行点与已
   发布执行点不等，其他选择字段一致。相邻的实参臂检查已要求两者同一身份。
   [归属跟踪](../../../artifacts/decompile/main-repo-device-detail-parent/trace.log)
2. **近邻。** 实样的两条可选属性链、两处成员接收者和外层提前短路一起验证。
   SDK 独立近邻在两种 API 的 O2 都保持完整，O0 停在较早的调用引用关卡。
   [实样行为及位置对照](../../../tests/integration/device_detail_selection_owner.mjs) ·
   [合格的父选择引用](../../../tests/integration/phased_reference_selection.mjs)
3. **适用条件。** 只有精确相同的前缀归属和索引谓词可以借用同一执行点。
   另有已证成员引用区间时仍按该区间判断。父子组的可用性、次序和异常条件
   继续独立验证。
4. **所有者。** `OperandOwner` 在发现和复验共用既有前缀证据及谓词索引，按
   同一身份选择执行点。没有增加索引、重放或构图。
   [操作数归属](../../../src/source/phase_selection_operands.cc)

## 保留异常暂存依赖的读取（2026-12-07）

1. **共因。** `w18.mjs` 在首次投影有原读取的物理抛出点。清理删除该读取后，
   原异常暂存记录仍需要它，打印时拒绝。模块与捕获读取在同一边界测试中复现
   同一遗漏。单独的已初始化守卫路径已有读取保留测试。
   [原读取跟踪](../../../artifacts/decompile/main-w18-ports/baseline.log)
2. **近邻。** 模块和捕获动作区域使用同一暂存核对。缺物理动作或对应到另一个
   处理器持续拒绝。没有暂存需求的读取仍由既有活跃性检查决定可否清理。
   [阶段测试](../../../tests/unit/source/exception_result_recovery_test.cc)
3. **适用条件。** 原操作属于经验证的动作区域，且当前投影仍有该区域的物理动作。
   异常处理器及保存值仍须通过原有检查。真实样本已核对输出和位置映射，未在
   实际应用里执行。
   [定向导出及比对](../../../artifacts/decompile/main-samples-w18-verify/comparison.json)
4. **所有者。** `VerifyExceptionStageRecovery` 知道哪些动作支撑当前暂存校验，
   通过 `RetainOriginalEvaluation` 登记已有表达式，由投影和清理消费。没有
   新建拓扑或重算动作身份。
   [暂存校验](../../../src/source/exception_stage_recovery.cc)

## 复验已封闭选区的前缀（2026-12-07）

1. **共因。** `refreshCallLog` 的有守卫词法实参与日志成员已由调用组合证明。后一个
   实参含 `||` 和字符串拼接。复验在原前缀之前证明了一个此前无所有者的根，其他
   选区字段完全相同，发布仍要求发现模式才允许保留新前缀。SDK 复现具有同一差异。
   [实样和夹具的前缀跟踪](../../../artifacts/decompile/main-f9ba-refresh-call-log-exact-prefix)
2. **近邻。** 分别测试函数、类方法、同步、`await`、捕获单元的延迟初始化及外围
   `finally`。前置词法读取和后置属性回退分别抛错，成功调用继续使用最先读取的
   成员和原接收者。源码对照中的二次清理由原字节码异常范围解释并用 Ark 预览器复核。
   [调用行为](../../../tests/integration/checked_reference_root.mjs) ·
   [清理字节码](../../../artifacts/decompile/main-f9ba-refresh-finally-disassembly)
3. **适用条件。** 已封闭的旧前缀仍是新前缀的后缀。每个新增根都必须无现有所有者，
   且走同一遍已通过求值顺序、可用性和异常分派检查的选区复验。若交易要求发现新臂
   或新调用引用，仍维持既有的前缀约束。
4. **所有者。** `RefreshPhaseSelectionExecutions` 在现有复验中接纳已证明的前缀扩展。
   最终的选区归属复验仍逐操作核对前缀，没有另建图、索引或求解。
   [发布与所有权检查](../../../src/source/phase_selection_operands.cc)

## 调用实参更新前后的异常状态（2026-12-07）

1. **共因。** `QueryGroups/73723` 在读取成员和实参更新时需要旧索引，调用失败时需要
   更新后的索引。保存证明原先只接纳指令结果，整个槽位因含入口参数而保留原前置
   保存。独立编译的加减量、赋值、分支和 async 近邻均在该调用引用关卡复现。
   真实样本另有一条已在求值计划中消除的传送，被保存用点索引误计为实际读取。
   [真实槽位轨迹](../../../artifacts/decompile/main-f9ba-groups-all-index-states/trace.log) ·
   [传送用点](../../../artifacts/decompile/main-f9ba-groups-earlier-uses/trace.log)
2. **近邻。** O0/O2 的直接、分支、async、前置实参、减量与赋值近邻恢复。测试还覆盖
   参数保存一次后回跳到原首块的失效、纯传送与实际读的差别，以及两个实参连续更新
   时，后一个实参的保存不能为前一个实参提供值。循环 O0 和丢弃更新值后再调用的
   已测变体仍拒绝。
   [定向对照](../../../artifacts/decompile/main-f9ba-groups-final-catch-state/report.json) ·
   [源码反例](../../../tests/integration/invocation_catch_state.mjs)
3. **适用条件。** 首次保存来自已证明的语言参数，实际在调用入口执行一次。后续保存
   来自成功的结果提交，每条抛出边必须有与原输入相同的到达定义。源码中的实际读还
   必须位于保存之后。SDK 的 `set(++i, ++i)` 反例保留拒绝，直到能证明并表达两个实参
   各自的读取与写入顺序。
4. **所有者。** `ExceptionResultStages` 在既有到达定义求解内加入一个调用入口事件，
   语法构建借用其保存索引，独立复验每个来源和实际到达的异常状态。组合复验在既有
   操作数遍历内检查保存顺序。保存索引沿用原图支配关系的用点区间，无额外构图或求解。
   [入口与提交保存](../../../src/source/exception_result_stages.cc) ·
   [操作数复验](../../../src/source/phase_composition.cc)

## Shared catch prefixes in selected array operands (2026-12-07)

1. **共因。** 数组归属已证明私有存储及选区观察。异常规划也已把 `ContactAggregator/57542`
   四条数组异常边的相同快照归到 PC 380。选区候选和数组复验仍逐条要求原位保存。
   原版在同步及异步的 SDK O0/O2 上复现。
   [旧快照与归属](../../../artifacts/decompile/main-f9ba-contact-batch-shared-stage-trace/real.log) ·
   [候选拒绝点](../../../artifacts/decompile/main-f9ba-contact-batch-selection-proof-trace/nearby.log)
2. **近邻。** 同一证明覆盖直接返回、成员调用参数、展开后 getter、仅展开以及后续
   语句改写异常可见状态。对照包括迭代器调用、接收者和已读取的原方法、异常对象及
   catch 状态。数组内部出现不同快照的四个变体保持原 `kCatchStaging`。
   [行为夹具](../../../tests/integration/conditional_array_catch_state.mjs) ·
   [定向对照](../../../artifacts/decompile/main-f9ba-contact-batch-array-stage-production/report.json)
3. **适用条件。** 选区必须对应数组所有者验证的原 `UseId`。可共享的保存必须已覆盖
   对应原异常边，位于同一数组分配前，并通过独立的组内快照、值可用性及原异常目标
   检查。原路径执行次数、选择臂及初始化的顺序仍独立复验。捕获状态改变需独立保存。
4. **所有者。** `ExceptionCopyEmission` 拥有共享保存与原异常边的对应。求值复验传递刚
   核验的 emission，含暂待发布的替代计划。选区沿原有的 throw-bundle 索引读取该证明，
   其既有区间缓存保存入口要求。没有新增构图或求解，删除了只被区间缓存初始化调用
   一次的异常扫描结果缓存。
   [共享组查询](../../../src/source/phase_corridor.cc) ·
   [数组与选区复验](../../../src/source/phase_composition.cc)

## Retained state in forwarded catches (2026-12-07)

1. **共因。** `ContactAggregator/57762` 的弃置表达式属于 PC 620 的 `catch`
   保存。该入口的 Phi 经 PC 622 纯拷贝流向外层清理代码的合流。外层 `catch`
   只有一条异常来边，因而旧的外层 Phi 检查没有找到该保存。SDK 的普通 `catch`
   和 `finally` 变体在旧版同样出现无主表达式。
   [原输入用链](../../../artifacts/decompile/main-f9ba-contact-catch-value-uses/trace.log) ·
   [定向清单](../../../artifacts/decompile/main-f9ba-contact-forwarding-production/report.json)
2. **近邻。** 隔离对照覆盖 `await` 拒绝、外层 `catch` 与 `finally` 的清理、再多一层
   重抛和清理抛错遮盖原异常。只传递异常对象的变体仍走透明转发。额外重抛层的
   O2 变体仍遇到独立的操作数归属失败。
   [行为测试](../../../tests/integration/for_of_forwarded_catch_state.mjs)
3. **适用条件。** 已证明原异常对象和目的地不变的候选，仍需保留被词法处理器外
   的活跃读取依赖的入口 Phi。沿无副作用拷贝使用已有值身份，以原指令所属的处理器
   范围判断跨界。存在已验证原生关闭重叠的范围继续服从原有关闭所有权约束。
4. **所有者。** `AnalyzeProtocolForwarding` 借用已有值身份、用链和异常范围，复用
   其处理器索引和终点标记。保留范围沿原转发反向链传播，由既有分相控制构建和
   独立的异常存值校验消费。没有新增图、图复制或求解，附加工作上界为值使用数和
   处理器数的线性和。
   [实现](../../../src/source/exception_forwarding.cc) ·
   [保留输出对照](../../../artifacts/decompile/main-f9ba-contact-forwarding-production/report.json)

## 关闭异常按实际来边选择词法帧（2026-12-07）

1. **是否共因。** 关闭中的 getter 抛错、调用抛错和非对象结果会沿已经关闭
   的外层激活进入同一个 catch。按整条语句设置标志会把外层 `next` 的异常
   归给备用帧；未消费者协议的纯转发拷贝也曾被当作借用另一迭代器的状态。
   [实际关闭结果和后继](../../../artifacts/decompile/main-d16-mpd-transitive-close-frame-audit/mpd.log) ·
   [转发拷贝](../../../artifacts/decompile/main-d16-mpd-forwarded-copy-qualified/mpd.log)
2. **还会在哪里发生。** 同一迭代器通过不同 `break` 退出，可有独立的关闭
   入口和共享的异常处理器。端到端测试分别覆盖两个入口、三种关闭失败和
   外层迭代推进失败。Ark 对照还执行了缺失关闭、正常返回和多种调用实参。
   异步关闭或多个闭合后继的结果混合仍须给出可表达的源码选择。
   [实样回归](../../../tests/integration/mpd_close_frames.mjs) ·
   [Ark 对照](../../../artifacts/decompile/main-d16-mpd-frame-final-ark/report.json)
3. **什么可以复用。** 原始关闭入口必须能用同一个已验证的控制边对应到源码
   转移。能合并的异常来边必须选择同一个帧，且不能遗漏共享源码入口上的其他
   来边。未证明的创建者外层槽和混合帧结果继续保留缺口。`ActivityListController`
   覆盖了超出直接创建者帧的反例。`BatchOperation` 覆盖已有关闭路径。
   [定向制品对照](../../../artifacts/decompile/main-d16-mpd-frame-release-evidence/report.json)
4. **是否统一。** 关闭结果消费 `CompletionPorts` 的已验证拓扑顺序、边和
   结果。只给有多帧选择的候选建立原始边到异常出口的有序索引，并存储传递的
   帧可达状态。源码校验沿现有活动来边和出边验证每个实际读取。没有重建图，
   打印复核每个保留的标志位置确实出现一次。
   [关闭标志校验](../../../src/source/close_frame_selection.cc) ·
   [源码打印](../../../src/source/tree_printer.cc)

## 迭代绑定复用初始化和可写性证明（2026-12-07）

1. **是否共因。** `VerifyForOfRecovery` 已验证写入点的词法绑定已初始化，
   源码图仍为 PutValue 保留可能抛出的边。帧选择会把这条边当作真实的提前
   跳转，违反原异常来边的对应约束。独立阶段测试在原绑定校验上复现这个差异。
   [标志冲突](../../../artifacts/decompile/main-d16-mpd-close-lift-counterexample/trace.log) ·
   [阶段测试](../../../tests/unit/source/for_of_iteration_test.cc)
2. **还会在哪里发生。** 经过同一赋值和绑定证明的普通迭代、嵌套迭代和
   异常处理共享该条件。初始化状态不能代替可写性核对。阶段用例改变目标为常量，
   并核对迭代器关闭本身仍可能抛出。
   [正反例](../../../tests/unit/source/for_of_iteration_test.cc)
3. **什么可以复用。** 只有在原生迭代绑定的实际写入点已经初始化，并由现有
   源码绑定检查确认可写时才能收窄异常完成。修改声明后重新验证会撤回旧结论。
   用户调用、getter 和关闭继续独立检查。
   [绑定验证](../../../src/source/for_of_recovery.cc)
4. **是否统一。** 词法初始化分析和可写性校验继续各自证明原义务，迭代绑定
   事件保存异常完成结论。现有完成传播和边活动更新共同消费该事实。没有新增
   图、索引或求解。
   [完成传播](../../../src/source/flow_kinds.cc) ·
   [边活动更新](../../../src/source/recovery_flow.cc)

## 词法帧标志消费已排除的异常边（2026-12-07）

1. **是否共因。** `PlaceFrameMarkers` 曾为选中的原始来边要求一个源码抛出点。
   `JDMpdManager.updateMpd` 的隔离试验先在 PC 1071 的已证明数组读取处失败。
   后续 PC 1862、2236 是已映射的 Number 恒等转换，两个地方同样没有实际抛出点。
   关闭和异常阶段校验已消费这些有类型的排除证明，帧标志校验此前只处理资源
   和词法守卫两种情况。新增阶段用例在基线复现相同的拒绝。
   [原始指令](../../../artifacts/decompile/main-d16-mpd-close-trace/instructions.txt) ·
   [帧端口跟踪](../../../artifacts/decompile/main-d16-mpd-frame-final-diagnostic/trace.log)
2. **还会在哪里发生。** 源码删除了无效果转换、保留了数值输入的计算，或数组
   展开把已验证的自有长度读取并入源表达式，都可经过同一校验。测试覆盖消去的
   转换、仍执行的数值输入和数组读取。迭代器关闭后重抛仍可能执行，需要独立的
   源码端口证明。实样的该部分仍待验证。
   [阶段测试](../../../tests/unit/source/record_close_frames_test.cc)
3. **什么可以复用。** 直接消费已有无条件排除证明。Number 转换必须吻合原
   操作的值和最终求值位置。若输入仍执行，最终值域仍须为 Number。测试拒绝
   值域扩大、输入位置变化和原操作数不为 Number 的情况。已有实际抛出边、
   共用端口和词法守卫的检查继续执行。
   [旧版用例复现](../../../artifacts/decompile/main-d16-mpd-number-marker-baseline/record_close_frames_test.log)
4. **是否统一。** 相同的 `IsUnconditionalExceptionExclusion` 与
   `FindFlowOriginalNumberIdentity` 供帧标志校验和原异常阶段消费。每条入边
   只查询一次已发布的事实。沿用现有事件邻接和检测重叠端口的遍历。
   [共享消费点](../../../src/source/close_frame_selection.cc)

## 关闭重放消费同一份异常完成事实（2026-12-07）

1. **是否共因。** `JDMpdManager.mjs` 的工作相位图经 Number 事实删除四条
   不可执行的异常边。完成关系独立解码后，在 PC 1862 查找已删的异常边并拒绝。
   关闭边界也要把原始事件对应到同一份工作图，旧入口有同样的事实交接缺口。
   [失败位置](../../../artifacts/decompile/main-d16-mpd-close-trace/trace.log) ·
   [四处差异](../../../artifacts/decompile/main-d16-mpd-refined-effects-trial/trace.log)
2. **还会在哪里发生。** `ToNumeric` 和数值自增共享这个问题。命名 TDZ 守卫
   被证明必抛时排除成功边，也须在同一边界传递事实。定向单测同时重放两种
   完成方向。实样覆盖数值方向，命名 TDZ 本轮只做到了完成关系层验证。
   [单元测试](../../../tests/unit/analysis/completion_relation_test.cc)
3. **什么可以复用。** 只消费原相位分析在同一语义指令上记录的证明类型，
   并核对原字节码操作及完成类型。单测中的未知数值输入仍保留正常和异常
   两条路径，缺少证明标记的图与原始字节码仍无法对应。
   [保守路径与反例](../../../tests/unit/analysis/completion_relation_test.cc)
4. **是否统一。** `BuildCorrespondingRawEvents` 供完成关系求解、独立复验和
   关闭边界调用。原分析继续校验实际后继、原处理器及出口归属。重放只借
   用相位图的指令和已证明的完成类型。没有新增求解或复制拓扑。
   [共享入口](../../../src/analysis/normalized_raw_semantics.h) ·
   [定向对照](../../../artifacts/decompile/main-d16-mpd-refined-completion/report.json)

## 可选实参使用不同异常区间的既有值（2026-12-07）

1. **是否共因。** `RecommendGoodProductPage.mjs` 的外层成员调用在选择
   路线已通过前缀检查。子选区验证把 PC 18 的前置调用视为可移动前缀，
   因为它和 PC 38 的调用在原效果顺序上相邻。它们的异常归属不同，
   PC 18 不应移到后面的 `try`。两个独立编译的连续可选链 O2 变体
   在同一 `PredicatePrefix` 检查失败，关闭依赖时一同取消外层成员引用。
   [实样与变体跟踪](../../../artifacts/decompile/main-d16-good-product-page-trace3/real.log) ·
   [旧版夹具](../../../artifacts/decompile/main-d16-good-product-page-final/baseline-test.log)
2. **还会在哪里发生。** 已查证导入成员和参数成员、单层可选、分组可选、
   连续可选及不带回退的近邻。O0 有后续可选分支没有登记为父选区的输入，
   外层成员检查因此更早拒绝，当前修复不替代该连接证明。
   [变体结果](../../../artifacts/decompile/main-d16-good-product-page-final/fixtures.json) ·
   [O0 跟踪](../../../artifacts/decompile/main-d16-good-product-page-trace3/grouped-import-O0.log)
3. **什么可以复用。** 子选区必须已有原成员读取区间。使用现有存储与
   Commit 证明检验保留值在原成员读取和分支处可用。其定义保持原先的
   可见性和异常归属。需要移动的读仍匹配原异常边。行为用例分别改变
   前置调用、成员 getter、可选属性和写入的结果，检测异常吸收与查找换序。
   [行为用例](../../../tests/integration/phased_predicate_reference.mjs) ·
   [实样隔离验证](../../../artifacts/decompile/main-d16-good-product-page-oracle/oracle.log)
4. **是否统一。** `OperandSelections::CheckAll` 把已证明的外围成员读取
   交给 `PredicatePrefix`。发现和复验共用前缀检查，存储和支配证明
   沿用已有求值计划，独立的调用和臂校验仍执行。无新增求解。
   [实样映射及旧制品对照](../../../artifacts/decompile/main-d16-good-product-page-final/report.json)

## 多次调用共享的实参常量（2026-12-07）

1. **是否共因。** `RecommendProductListView.mjs/onRefresh` 在首个对象字段
   处理的 PC 98 定义整数 `0`，三个条件实参读取同一个值。第一次对象提交
   校验仍将它视为必须提前可用的快照。成员引用重试遇到其他调用读取时排除
   这项候选，导致 PC 132 的原引用无法发布。API 12/24 的 SDK O2 夹具用
   独立编译确认同一拒绝。旧版先通过其他夹具，再在新增的 API 12 用例拒绝。
   [首次失败](../../../artifacts/decompile/main-d16-recommend-product-publication-trace/trace.log) ·
   [重试跟踪](../../../artifacts/decompile/main-d16-recommend-product-immediate-retry-trace/trace.log) ·
   [修复前测试](../../../artifacts/decompile/main-d16-recommend-final/baseline-test.log)
2. **还会在哪里发生。** 验证包含独立方法、重复调用同一方法、前后保护区、
   显式条件回退及 SDK API 12/24。O2 中 10 个变体由拒绝转完整。近邻 O0
   把 `0` 物化在回退臂，首个对象字段的条件仍未进入已发布实参。
   [编译变体](../../../artifacts/decompile/main-d16-recommend-final-fixtures/report.json) ·
   [O0 计划跟踪](../../../artifacts/decompile/main-d16-recommend-product-o0-trace/trace.log)
3. **什么可以复用。** 现有 `RetainedImmediate` 必须先证明根值可重写。
   未恢复引用对应的原实参必须读取同一原值。读取不占有这个纯值的求值，
   其他调用读取它不会使证明失效。独立验证继续检查原接收者、属性查找、
   短路、对象写入、调用和异常的顺序。新行为用例包含每处 getter 或调用
   抛错、原异常对象身份，以及已有 `false`、`-0`、空字符串绕过回退。
   [行为用例](../../../tests/integration/phased_optional_literal_projection.mjs) ·
   [实样隔离对照](../../../artifacts/decompile/main-d16-recommend-final/oracle.log)
4. **是否统一。** `ProposeRepeatedArgumentImmediates` 直接使用现有
   `ArgumentCall` 及同一值图的读用途。现有重试仅在目标引用恢复时采用
   复验结果，成员引用和树继续校验各自的义务。没有新增图、索引或求解入口。
   [实样产物与位置](../../../artifacts/decompile/main-d16-recommend-final/report.json)

## 对象实参内的短路比较（2026-12-07）

1. **是否共因。** `LiveChatUtil.mjs/showXView` 的 `LaterOperands` 已将 PC 180
   的属性读取纳入 PC 184 比较的右操作数。PC 192 的短路测试又收录同一个前缀。
   两次登记在 `ApplyPhaseSelections` 冲突。已有清理只认求值根等于测试本身，
   这里求值根是归该测试持有的比较。独立 SDK 的单字段 O0 夹具复现同一投影拒绝。
   [冲突跟踪](../../../artifacts/decompile/main-d16-livechat-selection-conflict/trace.log) ·
   [修复前测试](../../../artifacts/decompile/main-d16-livechat-native-verified/baseline-test.log)
2. **还会在哪里发生。** 单字段、多字段、单层可选、连续可选与成员调用可组合。
   O0/O2 行为对照包含 `||` 与 `&&`。单比较、提前构造对象及普通函数消费原本
   完整，对照中 16 个变体的全部制品一致。带挂起的相邻分相测试通过，尚未用
   实样验证同类字段跨挂起的组合。
   [编译变体与产物](../../../artifacts/decompile/main-d16-livechat-native-verified/report.json)
3. **什么可以复用。** 只有已验证的后续操作数组可以消费该前缀。它的求值根
   必须是当前测试，或由当前测试明确持有。删除独立前缀时保留原组依赖，任何
   一组失去证明都不能发表该归属。行为对照核验原成员读取、两次动态属性读取、
   短路、异常传播及对象字段的可见顺序。
   [行为用例](../../../tests/integration/conditional_argument_module_guard.mjs) ·
   [现有及新增定向验证](../../../artifacts/decompile/main-d16-livechat-native-tests-final/ctest.log)
4. **是否统一。** `PredicateOwns` 让分相搬运与后续实参查同一份谓词 owner。
   选择发现与重新验证都通过 `CheckAll` 消费该判断，原异常及源码树检查仍独立。
   未新增图、索引或求解。
   [分相求值实现](../../../src/source/phase_selection_operands.cc)

## switch 回退旁的嵌套可选实参（2026-12-07）

1. **是否共因。** `JDPlayerCommonView.mjs` 的 `onCustomPageShow` 先取成员
   再计算两层可选实参。旧回退在后段真实分派的共享入口冲突发生时，也把实参
   的两次判空划为分派端口。外层匹配臂的私有搬运都进入原 Phi，末次未匹配臂
   内还有另一选择，旧直线路径证明在该入口停止。引用规划因此收不到实参选区。
   SDK O0/O2 的双层可选链与真实 switch 前后组合复现同一拒绝。
   [控制跟踪](../../../artifacts/decompile/main-d16-jdplayer-switch-trace/trace.log) ·
   [引用跟踪](../../../artifacts/decompile/main-d16-jdplayer-reference-trace/trace.log) ·
   [基线复现](../../../artifacts/decompile/main-d16-jdplayer-native-verified/baseline-test.log)
2. **还会在哪里发生。** 闭包、真实分派前后、已有早期实参及独立单层选择均
   已对照。库中已有按两个匹配条件返回不同值、真实 case 贯穿、默认边和循环
   退出反例。O0/O2 行为对照改变外层、内层各自的短路和异常，检查两次属性
   读取只在对应路径执行。带挂起的分相路线使用独立控制证明，未作改动。
   [行为夹具](../../../tests/integration/switch_suffix_reference.mjs) ·
   [定向测试](../../../artifacts/decompile/main-d16-jdplayer-native-verified/ctest.log)
3. **什么可以复用。** 已有证据继续证明各匹配臂的目的地及 Phi 用途。
   末次未匹配边必须支配其入口，原合流必须后支配该入口。拥有原回退冲突
   的分派继续由 switch 控制处理。此事实只保留已有边供普通规划，最终选区
   和调用区间仍独立复验边赋值、执行次序、短路效果和接收者。
   [位置与编译形态对照](../../../artifacts/decompile/main-d16-jdplayer-native-verified/report.json)
4. **是否统一。** `Derive` 的匹配臂与末端合流共用现有走廊、边支配和
   后支配树。同一选择不再要求末臂线性；既有普通控制与选区证明消费原图。
   回退和复验共用判定，无新增索引、图或求解。
   [回退实现](../../../src/source/switch_region.cc)

## 条件实参的词法守卫（2026-12-07）

1. **是否共因。** `parseObject` 的已验证组合包含原 PC 38 的词法读取和
   PC 42 的 TDZ 守卫，组合结果用于条件测试。调用前缀随后把同一守卫当作
   独立实参事件，在 `kPrefixEvent` 拒绝。O0/O2 的类自身读取和模块词法
   读取复现同一归属边界。
   [实样守卫现场](../../../artifacts/decompile/main-d16-tnc-prefix-site/trace.log) ·
   [修复前夹具](../../../artifacts/decompile/main-d16-tnc-guarded-test-baseline/before.log)
2. **还会在哪里发生。** 已对照静态方法、模块作用域类、短路条件、参数来源、
   无处理器和普通调用。六个 O0/O2 变体由拒绝转完整，六个本来完整的变体
   产物逐字节一致。挂起后读取与有额外异常快照的组合仍需单独验证。
   [等价编译变体](../../../artifacts/decompile/main-d16-tnc-predicate-comparison/report.json)
3. **什么可以复用。** 守卫必须属于已验证组合中的词法读取，且该读取的求值根
   由正在构造的同一分支持有。守卫事件仍通过原有暂存和 `catch` 分派验证。
   O0/O2 夹具在初始化前调用，断言原 `catch` 收到 `ReferenceError`。
   初始化后在条件内重新赋值，另一分支必须读到新绑定，最终调用仍使用测试前
   取出的成员。实样位置保留两条原读取和两条原守卫。
   [行为断言](../../../tests/integration/phased_predicate_reference.mjs) ·
   [定向位置复核](../../../artifacts/decompile/main-d16-tnc-native-verified/report.json)
4. **是否统一。** 词法读取计划持有已检查的读取和守卫配对。调用前缀通过
   `CheckedReadPlacement` 和谓词 owner 消费该配对，在同一条走廊复核原事件。
   词法初始化、组合的执行次序和调用的异常位置仍各自验证。未新增图、索引或求解。
   [调用前缀](../../../src/source/phase_selection_operands.cc) ·
   [定向回归](../../../artifacts/decompile/main-d16-tnc-native-verified/ctest.log)

## 可选链快照的实参归属（2026-12-07）

1. **是否共因。** `ShopHome.mjs` 的 `isChooseTopProductTab` 先在 PC 15
   读取成员，然后分别为计算属性选择基值与键，PC 72 读取属性，PC 123
   使用原成员引用调用。可选链把 PC 72 的结果保存到首次测试，早期实参
   索引没有沿该保存点找到调用 owner。调用区间索引已能找到同一个 owner，
   却只能消费早期索引留下的选区。独立 O0/O2 夹具的拒绝链相同。
   [首次拒绝](../../../artifacts/decompile/main-d16-shophome-computed-baseline/fixture.log) ·
   [归属跟踪](../../../artifacts/decompile/main-d16-shophome-sibling-owner/trace.log)
2. **还会在哪里发生。** 已对照基值三元、基值短路、独立的两个测试，以及
   先为计算属性显式保存值。24 个 SDK 变体中八个从拒绝转完整，原已完整的
   16 个变体共 192 份制品逐字节一致。对照包括普通调用、直接键和无后续
   可选链。带异常区域或挂起的方法使用各自的既有分相规则。
   [变体结果](../../../artifacts/decompile/main-d16-shophome-computed-comparison/report.json)
3. **什么可以复用。** 实参发现只追踪当前计划已指定的快照赋值用途。
   后续读取只观察保存的值。调用区域继续验证每个原始测试、基值与键的
   先后、键转换、成员读取、接收者和异常。测试逐点注入异常，也在读取
   基值期间替换方法，确认原先取出的成员仍是最终调用对象。
   [行为夹具](../../../tests/integration/conditional_argument_keep_edges.mjs) ·
   [实样方法和位置](../../../artifacts/decompile/main-d16-shophome-native-verified/report.json)
4. **是否统一。** 普通路线的前置实参索引与区间验证共享
   `EvaluationPlan` 中同一次快照赋值的用途。原操作与选区父关系的求解
   复用同一遍历，只为已有快照读取一个已记录的用途。无新增图、索引或
   求解，区域复验仍独立检查候选。
   [预索引实现](../../../src/source/reference_arguments.h) ·
   [定向验证](../../../artifacts/decompile/main-d16-shophome-native-verified/ctest.log)

## 保护区内的私有缓冲数组分配（2026-12-07）

1. **是否共因。** `ShopHome.mjs` 的 `pageDecorateClickReport` 在 PC 707
   构造有固定前缀的数组。后续索引值经多次合流才确定，需保留在原位置
   求值。已有延迟提交证明在读取这些值之前拒绝，原因是仅分配资源的
   缓冲区复制在 `try` 内带有原始异常边。SDK O0 的条件元素数组覆盖同一
   `kLiteralStagedStorage` 拒绝。
   [实样跟踪](../../../artifacts/decompile/main-d16-shophome-storage-trace/trace.log) ·
   [SDK 基线](../../../artifacts/decompile/main-d16-shophome-array-observations/baseline.log)
2. **还会在哪里发生。** 返回数组、调用数组成员、将结果放入对象字段
   的 O0 变体均复现。对照包括 O2、无保护区、纯条件和只在末尾增加
   方法调用。36 个已完整变体的全部制品逐字节一致，三个变体转完整。
   一个外层成员调用变体仍需独立证明调用引用。
   [定向变体对照](../../../artifacts/decompile/main-d16-shophome-array-compare/report.json)
3. **什么可以复用。** `BufferedArrayAllocationOnly` 证明已解析的内部缓冲区
   复制没有语言级异常。在排除资源失败的源码契约下，原异常边仍保留在
   分相图中。原先的私有身份、写入执行次数、值可用性和语言异常路由证明
   继续约束最终提交。测试覆盖读取抛错保留原异常对象，以及继承的索引
   setter 无法观察原本的自有属性定义。
   [源码夹具](../../../tests/integration/phased_retained_arrays.mjs) ·
   [定向验证](../../../artifacts/decompile/main-d16-shophome-storage-verified/ctest.log)
4. **是否统一。** 延迟提交沿用数组移动和实参区间已有的缓冲分配分类，
   借用同一份字面量计划、操作数与支配关系。无需新图或额外求解。
   [保留提交证明](../../../src/source/logical_evaluation.cc) ·
   [实样状态与制品对照](../../../artifacts/decompile/main-d16-shophome-storage-verified/report.json)

## 已链接谓词的嵌套操作数发现顺序（2026-12-07）

1. **是否共因。** `7923657` 的 `loga` 字段包含分支后求值的两级可选链。
   内层的空值测试已链接，但其非空值臂还需要后续子选区提供同一 Phi
   的两个输入。后序遍历跳过已有链接的候选，直到外层测试发现结束后
   才补齐内层。因此外层不能把共享的失败臂与第二个测试绑定，数组实参
   未能保留原成员 Reference。SDK O0/O2 在同一调用归属处复现。
   [原发现跟踪](../../../artifacts/decompile/main-d16-commodity-leaf-owner/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-commodity-verified/baseline-ctest-fixture.log)
2. **还会在哪里发生。** 条件字段前后的可选链、比较操作数逆序、预绑定
   比较值、带守卫导入和去掉外层前测都已对照。去掉异常保护、缩短条件
   链或去掉可选链的对照原本完整。异步挂起和具有不同异常区域的两臂
   尚未作为此次新增变体验证。
   [变体前后](../../../artifacts/decompile/main-d16-commodity-predicate-comparison/report.json)
3. **什么可以复用。** 扩展分相选区发现时，原来的标量测试链接可继续
   使用同一臂验证来补齐子结果。消费者只有在已知选区覆盖原始 Phi
   输入并通过操作数、异常路径和求值顺序校验后才能使用它。行为对照
   包括短路时跳过读取、每个读取抛错进入原 catch、比较转换，以及
   求值实参期间替换外层方法。
   [编译行为夹具](../../../tests/integration/phased_nested_literal_interval.mjs) ·
   [定向测试](../../../artifacts/decompile/main-d16-commodity-final-tests/ctest.log)
4. **是否统一。** `DiscoverPhasedPhiSelections` 在既有后序遍历里让
   已有链接但尚无已验证选区的候选先完成臂分析。外层继续借用同一个
   选区索引。纯标量发现及原图、原 Phi、异常边和 Reference 的检查不变，
   无需新增重排轮次、构图或求解。
   [发现顺序](../../../src/source/phased_selections.cc) ·
   [定向输出与位置](../../../artifacts/decompile/main-d16-commodity-verified/report.json)

## 解构目标重用已覆盖的协议槽（2026-12-06）

1. **是否共因。** `7326121` 和 SDK O2 的嵌套成员交换先在解构目标准备
   阶段拒绝，才落到普通关闭分析的 `kLoop`。真实指令把第一步的完成状态副本
   写入 `v12`，PC 231 覆盖它后通过该槽在 PC 308 写入第二个成员。旧判定
   将寄存器在整个解构历史中承担过的角色用作当前值的角色。
   [首个拒绝](../../../artifacts/decompile/main-d16-tls-target-prep/trace.log) ·
   [SDK 基线](../../../artifacts/decompile/main-d16-tls-swap-baseline/report.json)
2. **还会在哪里发生。** 循环内的交换、无循环的计算下标、外层 `try` 以及
   解构后的调用均可遇到该寄存器复用。嵌套交换在 O0/O2 完整。独立直线交换、
   参数目标和外层 catch 变体通过这次解构重放后仍遇到独立打印限制。
   [近邻复现](../../../artifacts/decompile/main-d16-tls-slot-hypothesis/) ·
   [循环行为用例](../../../tests/integration/array_pattern_loop.mjs)
3. **什么可以复用。** 目标准备只能使用正常路径上已有的源码值。成功提交的
   保留定义替换它自己的旧值，迭代器、缓存的 `next`、完成及关闭状态仍由
   协议持有。实际写入前要在正常、提前耗尽和异常路径上继续证明目标身份。
   修改数组迭代器的反例验证交换实际消费迭代结果，保留 `next`、`done`、
   `value`、`return` 的顺序和异常行为。
   [目标重放](../../../src/source/array_pattern_normalize.cc) ·
   [Ark 轨迹](../../../artifacts/decompile/main-d16-tls-swap-ark/report.json)
4. **是否统一。** 用有序集合维护原有正常路径写入事实，保留定义覆盖后从
   同一集合中移除旧事实。步进、关闭和活跃性消费该集合，原有异常路径的历史
   寄存器仍参与验证。运行期查询及更新为对数复杂度，复用原拓扑和原读写，
   无需新建或复制图。成员位置由解构表面直接保留原写入范围。
   [位置和既有记录对照](../../../artifacts/decompile/main-d16-tls-swap-verify/report.json)

## 循环返回路径上的当轮绑定（2026-12-06）

1. **是否共因。** `7321322` 的自然循环有四条退出边。原控制布局吸收了
   其中三条，把 PC 500 开始的分支和汇合当作循环后的延续。词法检查最先
   拒绝 PC 791 读取 PC 82 分配的单元。控制层的分支汇合用例在未提供
   作用域要求时同样保留该类延续。
   [控制归属前后](../../../artifacts/decompile/main-d16-http-exit-before-after/export.log) ·
   [旧版拒绝](../../../artifacts/decompile/main-d16-http-lexical-loop-check/before/manifest.json)
2. **还会在哪里发生。** 当轮变量可以在返回、抛出和多条分支合流后的
   尾部被访问，挂起与先前逃逸的回调仍观察各自的绑定。SDK 近邻覆盖
   `await`、`try/catch`、多次返回和不同回调写法，在旧版已完整。普通路线
   同类越界及仅由捕获需求暴露的循环越界仍缺失败复现。
   [近邻对照](../../../artifacts/decompile/main-d16-http-lexical-loop-parity/report.json) ·
   [真实回调验证](../../../artifacts/decompile/main-d16-http-lexical-loop-check/oracle.mjs)
3. **什么可以复用。** 词法单元身份已经验证，并且拒绝发生于绑定所属循环
   之外时，允许该循环重审可选择的续接。所有入边必须属于原循环，外部
   入口、原生耗尽出口、保留完成、关闭后的续接和普通保护区出口等边界仍
   按原有条件处理。单测覆盖私有汇合及这些反例。最终树继续独立验证
   实际声明、词法读写、捕获和异常归属。
   [控制层测试](../../../tests/unit/source/loop_exit_test.cc) ·
   [词法校验](../../../src/source/cell_lifetime.cc)
4. **是否统一。** `ExtendLoopExitCorridors` 在已有入边普查中消费循环要求，
   共用所有权和完成边界规则。首次布局沿用原路径。只有拒绝的方法进入
   一次已有的词法布局重试。候选重投影控制，原因是已发布的精简投影已经
   路由保护区出口并移除不用的汇总端口。重试借用原分相图、SSA、区域和
   单元证明，保留原边和词法分配。验证器按相同的控制要求独立复核原始
   边与已发布的归属。未新增图格式或邻接索引。
   [控制重试](../../../src/source/phased_method.cc) ·
   [退出归属](../../../src/source/loop_exit_corridors.cc)

## 嵌入调用和私有数组接收者（2026-12-06）

1. **是否共因。** `6911033` 与 O0/O2 夹具在提供显式调用绑定时，
   私有数组的晚接收者被成员读取和显式调用同时观察，原方案在
   `kArrayOperandNesting` 拒绝。普通调用的两个原始输入可以由
   同一成员 Reference 表达。
   [真实拒绝](../../../artifacts/decompile/main-d16-style-order-check/runtime-host.json) ·
   [基线变体](../../../artifacts/decompile/main-d16-hosted-array-baseline/)
2. **还会在哪里发生。** 正常方法的多个数组展开及异常方法的
   `try` 展开都能复现。提前保存接收者的近邻原本能够发布。
   需要原始迭代的两个样式方法和需要保存不同接收者的既有夹具
   继续消费嵌入绑定。记录或脚本入口的同类假设仍需单独复现。
   [SDK 夹具](../../../tests/integration/hosted_literal_receiver.mjs) ·
   [显式调用反例](../../../tests/integration/hosted_receiver_call.mjs)
3. **什么可以复用。** 只在嵌入方的显式调用选择与方法自身的
   接收者要求不同时检查数组归属失败。重试的成员读取、接收者
   身份、顺序及异常均走已有的独立验证；重试发射不可借用显式
   调用绑定。正常与嵌入的夹具源码逐字节一致。
   [记录发布校验](../../../tests/unit/source/record_function_test.cc)
4. **是否统一。** 家族方法的正常与分相求值共用一次有见证的
   原生重试。原始拓扑和输入保持同一份，只有失败方法重做求值
   放置，未引入图或新增路径索引。
   [家族方法入口](../../../src/source/family_tree.cc)

## 展开后数组元素的兄弟选区（2026-12-06）

1. **是否共因。** `6944632` 与独立 O0/O2 变体中，数组计划已记录
   展开之后的元素操作数。较早选区的合流块与最终读取之间还有另一
   选区，旧的单区间查找拒绝跨过该分支，后续校验找不到已承诺的
   读取。单选区、两选区分属不同元素及不含展开的近邻原本完整。
   [原始指令与拒绝](../../../artifacts/decompile/main-d16-taro-entry-generator/) ·
   [基线变体](../../../artifacts/decompile/main-d16-taro-array-variants/report.json)
2. **还会在哪里发生。** 条件结果可共同进入 eager 二元运算、成员
   调用的字面量实参或成员展开实参，均走同一候选入口。普通函数展开
   调用的四个变体通过数组阶段后仍缺调用前原始次序证明。
   [变体结果](../../../artifacts/decompile/main-d16-taro-array-verify/report.json)
3. **什么可以复用。** 数组计划必须记录同一个合流值和唯一原读取。
   整个构造仍须复验所有效果及读取的顺序。夹具比较展开、分支取值、
   转换和后续元素抛错，提前求和的反例可观察到不同顺序。
   [行为夹具](../../../tests/integration/phased_array_spread_selections.mjs)
4. **是否统一。** 选区索引消费数组构造计划的已有操作数归属；
   `SelectedArrayRoute` 与 `Domain` 同时用于候选发布和独立复验。
   继续用原有流程图、合流区间和数组事件表。新增查询查阅已有使用链，
   不建立额外索引、图或求解。
   [选区索引和区间验证](../../../src/source/logical_evaluation.cc)

## 对象字段的跨区常量（2026-12-06）

1. **是否共因。** `6828222` 原 PC 594 与两个 O2 变体中，立即数
   沿合流边进入字段，原计划只因跨区保存将它列为独立根。不同分支
   的效果前序因此无法合一，字段证明未接到被保存的成员引用。O0
   与先声明对象的同源变体通过原路径。
   [基线变体](../../../artifacts/decompile/main-d16-map-call-variants/report.json) ·
   [字段效果追踪](../../../artifacts/decompile/main-d16-map-order-trace/actual.log)
2. **还会在哪里发生。** 分支里的立即数可流入短路、后备参数或嵌套
   字段，并引发同一跨区保存。条件本身直接作为实参的 O2 变体通过
   了不同的输入形态，仍停在树流语义校验。含计算、抛错或可变读取
   的值不能沿用立即数证明。
   [变体对照](../../../artifacts/decompile/main-d16-map-call-verified/result.json)
3. **什么可以复用。** 现有重试须有未放置的成员引用，并能把原观察
   关联到该实参。`ImmediateCopyOperand` 独立确认语言立即数，无
   效果或可捕获异常。定向用例在 getter、数值转换和调用抛错时比较
   执行顺序及异常身份，并在实参求值期间替换属性验证原引用仍生效。
   [行为夹具](../../../tests/integration/phased_nested_literal_interval.mjs)
4. **是否统一。** 同一个立即数候选与独立校验消费多次读取和跨区保存。
   只有原成员引用仍缺失且找到合法候选时才使用已有的一次求值重试，
   沿用同一份图、实参归属和异常验证。没有添加第二个索引或候选重试。
   [重试入口](../../../src/source/evaluation_plan.cc) ·
   [候选证明](../../../src/source/phase_selection_operands.cc)

## 数组剩余项写入异常（2026-12-06）

1. **是否共因。** 两个回调在 PC 161 的严格数组写入和推进进入同一
   处理器，继而重抛并跳过关闭；定向夹具改变已有写入的处理器归属后
   触发同一份 `ArrayRestStoreGap`。旧分相布局试图用 `for…of` 组织
   异常路径，无法表达该写入。
   [真实指令](../../../artifacts/decompile/main-d16-native-package-rest-instructions/6792970.txt) ·
   [布局夹具](../../../tests/unit/source/array_pattern_acquisition_test.cc)
2. **还会在哪里发生。** 回放同时检查固定元素与剩余元素组合里的
   耗尽、抛错和关闭路径。继承 setter、只读索引和下一次推进都能区分
   路径。SDK API 12、18、24 的 O0/O2 对照里，普通解构的写入进入关闭
   处理器，因此仍用原有恢复。多个独立迭代器混在同一方法时，原始
   控制和发射仍要各自通过验证，未在实包上验证该组合。
   [SDK 对照](../../../artifacts/decompile/main-d16-native-package-sdk-lowering/report.json) ·
   [行为对照](../../../tests/integration/array_pattern_rest.mjs)
3. **什么可以复用。** 数组回放必须确认严格写入由推进处理器传播且
   不关闭，目的地须提供三个现有原语。完成标记不成立时，夹具不产生
   见证。缺少宿主绑定时，普通布局或最终打印继续拒绝危险替换。
   [阶段与打印对照](../../../tests/unit/source/array_pattern_acquisition_test.cc) ·
   [普通输出对照](../../../artifacts/decompile/main-d16-native-package-default-final/parity.json)
4. **是否统一。** `NormalizeArrayPatterns` 提供已有回放结果，
   `PhasedBody` 消费它以选择现有原始迭代布局，词法路径与已有混合
   推进恢复共用。继续验证原始树、异常和宿主能力。没有增加图、
   控制索引、第二次构图或求解。
   [回放](../../../src/source/array_pattern_normalize.cc) ·
   [布局选择](../../../src/source/phased_method.cc)

## 空数组分配与异常保护（2026-12-06）

1. **是否共因。** `6788387` 原 PC 22、SDK O0/O2 单层和嵌套 catch、
   合并到 switch 前的可选后备数组都因同一树校验拒绝。旧规则把分配
   的原保护归属等同于 `[0]` 读取的保护归属。只有后者在该局部组合中
   可能产生可捕获的语言异常。
   [旧版实样](../../../artifacts/decompile/main-d16-jdshare-ownership-trace/record.log) ·
   [前后对照](../../../artifacts/decompile/main-d16-jdshare-protection-variants/report.json)
2. **还会在哪里发生。** 同一义务可出现在分配结果进入短路表达式、
   异常区中的成员引用或后续控制分派时。含方法、转换、代理或一般调用
   的后备值需要保留真实异常派发，现有原始处理器证明适用。
   [行为夹具](../../../tests/integration/allocation_catch_scope.mjs)
3. **什么可以复用。** 输入语义须给出纯分配、无异常前效果且无异常完成，
   当前源码契约排除资源耗尽。原位置的执行次数、新对象身份和排序仍由
   求值及源码流检查。新测试保证回退调用抛错归外层、选中值的属性读取
   抛错归内层，并通过继承 getter 验证空数组身份和执行次数。
   [Node 和定向 CTest](../../../artifacts/decompile/main-d16-jdshare-allocation-delivery/ctest.log) ·
   [Ark 对照](../../../artifacts/decompile/main-d16-jdshare-allocation-ark/report.json)
4. **是否统一。** 源码树保护检查直接使用 ISA 适配器携带的操作效果，
   复用原有顺序和异常验证。该条件没有引入另一个图、处理器索引或
   分配折叠路径。
   [源码树检查](../../../src/source/tree_flow.cc) ·
   [输入效果](../../../src/analysis/semantic_ir.cc)

## 解构目标中的词法绑定检查（2026-12-06）

1. **是否共因。** `6744153` 原 PC 368 和 866，以及 O0/O2 闭包目标
   的提前调用和发布回调，在进入解构步进前保留具名 Hole 检查。旧目标准备
   要求寄存器写入，拒绝了有异常效果但无正常写入的词法检查。形参目标
   的同构读写可沿用原路线。
   [实样首个失败](../../../artifacts/decompile/main-d16-bundle-provider-pattern-target-trace/record.log) ·
   [基线变体](../../../artifacts/decompile/main-d16-bundle-provider-target-variants/report.json)
2. **还会在哪里发生。** 同一绑定检查可在闭包变量、间接调用捕获变量
   或具名读值准备时出现。异常可能发生在第一次推进之前、第二次推进
   之前或迭代器已耗尽之后。原来从寄存器提供异常名的动态检查涉及另一个
   可观察输入，仍需独立的名字证明。
   [闭包与参数夹具](../../../tests/integration/array_pattern_guarded_targets.mjs)
3. **什么可以复用。** 具名守卫必须读取当前目标准备所能提供的值，
   仍走原有处理器与状态证明，不得读取或修改私有的迭代器寄存器。
   源码校验还需将检查与绑定读取对应。提前读 TDZ、读取或写入属性时
   抛错、取步时抛错与关闭时抛错均核对原事件和异常身份。
   [Node 和已有解构回归](../../../artifacts/decompile/main-d16-guarded-array-target-delivery/ctest.log) ·
   [Ark 回编](../../../artifacts/decompile/main-d16-guarded-array-target-ark/report.json)
4. **是否统一。** 复用现有目标准备的指令效果、受保护步进和关闭回放。
   具名 Hole 检查保留为原语义事件，仍由既有绑定和源码流分析核对。
   不重建控制图、异常处理边或关闭事实。
   [目标准备](../../../src/source/array_pattern_normalize.cc)

## 分阶段初始化对象的数字键（2026-12-06）

1. **是否共因。** `6738371` 的入口，以及 SDK O0/O2 中包含条件求值
   的纯数字键和混合键对象，均在 `VerifyStaged` 的定义类别检查拒绝。
   对象的数字索引定义此前只被完整字面量路线识别。命名键的相同选区、
   按直线求值的数字键可由原证明恢复。
   [实样跟踪](../../../artifacts/decompile/main-d16-media-literal-storage-trace/record.log) ·
   [旧版正反对照](../../../artifacts/decompile/main-d16-media-numeric-key-variants/report.json)
2. **还会在哪里发生。** 同一对象可按不同顺序更新数字键、重复键和
   命名键。选区可来自可选链、空值回退或中间抛错的 getter/调用。
   动态键转换和数组长度更新仍有各自独立的定义规则。
   [O0/O2 夹具](../../../tests/integration/staged_indexed_object.mjs)
3. **什么可以复用。** 精确的常量索引须在该对象的缓冲区中对应既有
   自有可写数据属性，且构造期间的控制和使用点满足现有的私有存储证明。
   因而源码赋值更新原属性，保留键枚举次序和属性描述符。缺失键反例在
   两种优化级别均拒绝，避免调用继承的同名 setter。实际三条写入
   的位置沿原指令保留。
   [行为与反例](../../../artifacts/decompile/main-d16-staged-indexed-delivery/ctest.log) ·
   [真实位置](../../../artifacts/decompile/main-d16-staged-indexed-delivery/report.json)
4. **是否统一。** 命名和索引定义共用分阶段字面量及缓冲区键证明，
   共用赋值语法和源码操作数复验。索引源自同一条已解码的定义，
   复验比较十进制键及原来的两个输入。无额外图、副本或求解。
   [缓冲区属性证明](../../../src/source/staged_literal_names.h) ·
   [源码复验](../../../src/source/tree_operands.cc)

## 对象原型设置与成员安装（2026-12-06）

1. **是否共因。** 实样方法 `6706495` 的原 PC 3312 和固定 SDK
   O0 夹具在同一个对象定义顺序检查拒绝。原型设置产生的结果可不被读取，
   但原型变化仍属于同一新对象的构造效果。带成员的描述符路线此前只
   识别写字段与 spread，无法把这个已有字面量操作带到后续校验。
   [实样跟踪](../../../artifacts/decompile/main-d16-react-definition-use-chain/record.log) ·
   [基线夹具](../../../artifacts/decompile/main-d16-proto-member-red-confirmed/test.log)
2. **还会在哪里发生。** 同一失败可出现在固定 `null`、动态对象和
   原始值原型，与数据属性、getter 的不同相对次序。对同名
   `__proto__` 自有访问器的验证独立于原型设置。分相方法中尚未恢复的
   对象 `super` 表达式仍受子方法证明约束。
   [SDK 夹具](../../../tests/integration/object_proto_members.mjs) ·
   [顺序反例](../../../tests/unit/source/object_property_order_test.cc)
3. **什么可以复用。** 原操作必须属于同一个新对象的私有构造区间，
   效果、异常和对象逃逸仍由原有的字面量计划与源码流校验。描述符里
   原型设置按原位作为无自有键的事件保留。比较同名键只合并真实属性，
   源码结构仍检查一个字面量最多一个原型设置。两种优化级别核对继承
   getter、取值顺序、原型和自有键、输入抛错及源码范围。
   [定向验证](../../../artifacts/decompile/main-d16-proto-member-delivery/ctest.log) ·
   [源码范围](../../../artifacts/decompile/main-d16-proto-member-positions/)
4. **是否统一。** 成员定义沿同一效果前驱链交接原始操作和现有
   `ObjectMutationKind`，沿用描述符事件序列和字面量属性打印。常量与
   源码核验确认操作类型、属主和范围。原型与 spread 复用同一个
   无静态键事件，仍保留各自的操作含义。无需另建图、扫描新路径或
   对每个属性重新求值。
   [成员证明](../../../src/source/class_definition_projection.cc) ·
   [事件顺序](../../../src/source/object_property_order.cc) ·
   [源码对应](../../../src/source/object_property_constants.cc)

## 生成器成员调用与迭代器关闭（2026-12-06）

1. **是否共因。** `6663528` 与 SDK O0/O2 的命名、计算成员调用共享
   同一义务。跨 `yield` 的调用必须保留接收者、属性读取和之前的实参。
   旧版将编译器的 RETURN 分派算入普通求值次序，成员引用跨越了被截断的
   顺序区间。O0 另有已在生成器准备阶段验证的判定值保存，O2 直接转入
   同一类关闭端口。无循环的同形调用可以沿用原有的暂停次序证明。
   [旧版追踪](../../../artifacts/decompile/main-d16-6663528-expression-corridor/real.log) ·
   [等价形态和边界](../../../artifacts/decompile/main-d16-yield-close-candidate-o0/report.json)
2. **还会在哪里发生。** 命名键、计算键、嵌套实参、同一方法连续读取以及
   后续才读取方法的对照覆盖了暂停前后的不同求值顺序。嵌套循环的多级关闭、
   额外捕获或最终清理，以及 async 和委托协议仍由各自的完成规则处理。
   [行为夹具](../../../tests/integration/generator_yield_reference.mjs) ·
   [边界用例](../../../artifacts/decompile/main-d16-yield-close-candidate-o0/report.json)
3. **什么可以复用。** 已验证的 RETURN 臂必须把当前暂停结果交给原生
   迭代器关闭端口并返回调用者，NEXT 边必须到达该暂停点的续接位置。
   纯判定只能属于这条分派，可选的纯保存不得有普通源码读取。当前表示
   接纳直接终止的单循环关闭。两套行为对照覆盖暂停后替换被调用方法、
   属性和实参抛错、关闭方法缺失、非函数、返回原始值以及抛错。
   `6660773` 的独立打印义务只容许无初始化器且与解构绑定无别名的编译器
   临时变量留在体内，保留其原作用域和位置。
   [行为与形参测试](../../../artifacts/decompile/main-d16-yield-close-ctest/ctest.log) ·
   [Ark 对照](../../../artifacts/decompile/main-d16-yield-close-ark-final/report.json)
4. **是否统一。** 现有迭代器求值证明借用原图、值身份、控制布局和
   CompletionPorts，对这类暂停记录少量已验边。表达式调度和树投影沿
   同一 NEXT 边，原物理边仍参与原有复制校验，源码流在同一
   `YieldExpr` 处按 RETURN 进入已验关闭。源码流复用现有关闭路径和
   缓存，独立检查关闭归属、结果、目标和异常。无需另建输入图、运行
   新求解器或复制邻接表。
   [证明](../../../src/source/for_of_evaluation.cc) ·
   [源码流](../../../src/source/recovery_flow.cc) ·
   [关闭复验](../../../src/source/for_of_recovery.cc)

## 生成器 RETURN 清理的入口值（2026-12-06）

1. **是否共因。** O0 在进入循环的 RETURN 清理时保存已经成功的判定，
   丢弃 `yield` 的结果、在后续语句读取结果或把结果交给跨暂停的调用时
   均在清理入口遇到同一个累加器可用性检查。O2 近邻去除了入口保存，
   可直接走原有 RETURN 清理证明。
   [入口跟踪](../../../artifacts/decompile/main-d16-6663528-o0-cleanup-first/statement.log) ·
   [基线结果](../../../artifacts/decompile/main-d16-6663528-return-route-variants/report.json)
2. **还会在哪里发生。** 同步直接 `yield` 的原生 RETURN 清理可以包含这类
   纯寄存器复制，包括自身有内部 `catch` 的迭代器关闭。普通语句使用的
   两种循环输出完整。`yield` 作为成员调用实参仍需要保留被调用方法、
   接收者和前置实参。委托与 async 生成器的 RETURN 协议各有独立证明。
   [夹具和实样](../../../artifacts/decompile/main-d16-generator-return-capture-candidate/report.json)
3. **什么可以复用。** 已验证的返回判定成功后，清理入口的纯累加器复制
   可以读取确定的 `true`。原相位没有从内部分支或异常处理器重入该入口，
   其余累加器读取仍要有自己的定义。在第一个复制之后加入第二次直接读取，
   回归仍拒绝于 `kReturnCleanup`。将关闭条件改为读取保存的测试结果，
   原始关闭证明拒绝发布。返回值身份、调用接收者、提前退出和关闭异常由
   Node 与 Ark 轨迹核对。
   [行为与拒绝回归](../../../tests/integration/generator_return_capture.mjs) ·
   [两个反例](../../../artifacts/decompile/main-d16-generator-return-capture-delivery/counterexamples.json) ·
   [Ark 对照](../../../artifacts/decompile/main-d16-generator-return-capture-ark-final/report.json)
4. **是否统一。** 现有生成器解析拥有 RETURN 判断的成功边，并在现有
   `YieldSite` 里携带被证明的复制位置。重新定位只映射同一原始锚点，语义
   读入复核复制、目的寄存器和阶段，再发出普通布尔值写入。保持原有的
   关闭、异常和 SSA 分析，增加一次单调游标和每个暂停点一个可选位置。
   [入口证明](../../../src/source/generator_completion.cc) ·
   [语义读入](../../../src/analysis/semantic_ir.cc)

## 生成器调用阶段的对象形参（2026-12-06）

1. **是否共因。** `6660773` 和 SDK 的原生同步及异步生成器先准备默认值
   或读取对象字段，再创建或首次挂起生成器。旧版生成器入口要求这些指令
   没有可见效果，也拒绝写入形参的默认值路径。调用时抛出的 getter 异常
   属于形参求值的义务。普通函数和生成器函数体内的解构可以沿用原路线。
   [实样复现](../../../artifacts/decompile/main-d16-6660118-formal-entry/prelude.json) ·
   [旧版夹具](../../../artifacts/decompile/main-d16-6660773-generator-formal-oracle/report.json)
2. **还会在哪里发生。** O0/O2 及 SDK API 18/24 的必需解构、默认对象、多个
   形参、带引号的键和异步生成器共享调用边界。函数体内相同读取在 `.next()`
   才执行，测试逐阶段检查这一行为。动态计算键、带副作用的字段默认值、
   数组解构或剩余属性还需要另外证明其调用阶段效果。
   [行为与反例](../../../tests/integration/generator_formals.mjs)
3. **什么可以复用。** 读取必须在调用前缀的原始执行顺序中一对一对应已绑定
   的具名字段或纯字符串键，接收者必须是对应的原形参，整个原输入没有遗漏
   的读取，剩余形参写入必须已由现有默认值证明消除。未经证明的调用效果
   保留拒绝。验证覆盖抛错时停止后续字段、形参顺序、原型、默认对象身份与
   字节码 PC 的源码映射。真实记录当前只验证到下一个方法的拒绝。
   [源码投影](../../../src/source/source_variables.cc) ·
   [定向验证](../../../artifacts/decompile/main-d16-native-generator-formals-done/ctest.log)
4. **是否统一。** 生成器协议拥有调用结束的原始位置，分相树和绑定规划消费
   同一位置。形参默认值复用现有投影和剩余流，独立的源码检查使用已有语句
   归属、作用域与事件映射。普通 class 方法承载的生成器协议继续走原投影；
   原生生成器在同一边界保留形参语法。新增存储按实际形参与字段数分配，
   没有构建第二张图或复制邻接表。
   [协议边界](../../../src/source/generator_completion.cc) ·
   [分相携带](../../../src/source/phased_function_file.cc) ·
   [位置对照](../../../artifacts/decompile/main-d16-native-generator-formals-done/report.json)

## 分组可选链与调用引用（2026-12-06）

1. **是否共因。** `6625224` 和 SDK O2 的分组可选链夹具都先保存成员方法，
   再计算实参中的分组可选链。发现已经识别第一组的汇合，但只把后续测试
   当作消费者。第二个消费者实际位于同一决策的属性读取臂，属于该决策的
   一个 Phi 输入。发现阶段没有这条归属，调用引用前缀在之前的判空分支拒绝。
   [实样与夹具跟踪](../../../artifacts/decompile/main-d16-6625224-observation-trace) ·
   [基线复现](../../../artifacts/decompile/main-d16-6625224-grouped-chain/report.json)
2. **还会在哪里发生。** 具名和计算成员调用、处在 `try` 内的调用与先于
   `try` 的调用均可走这条分相路径。连续可选链和普通路线的对照完整。
   O0 分组版本的作用域还包含一次寄存器保存和不同的汇合值。后续修复沿
   同一保存到规范使用点，重新检查具名、计算成员和保护区内外的 O0/O2。
   [行为夹具](../../../tests/integration/short_circuit_reference_prefix.mjs) ·
   [O0 搬运边界](../../../artifacts/decompile/main-d16-6625224-o0-forwarding/fixture.log) ·
   [O0/O2 验证](../../../artifacts/decompile/main-d16-o0-canonical-final/report.json)
3. **什么可以复用。** 同一决策的测试和臂读取可共同使用已求得的汇合值。
   臂读取须指向该决策已有的确切入边输入，同一 Phi 上的其他边不供应这项
   证明。首测保存仍验证支配性、纯搬运和后续读取。计算属性、失败时跳过
   getter、方法替换、getter 抛错和非可调用值检查用户可见的顺序。
   [实样 Ark 与 Node 对照](../../../artifacts/decompile/main-d16-current-target-comparison/report.json) ·
   [定向测试](../../../artifacts/decompile/main-d16-grouped-reference-tests/ctest.log)
4. **是否统一。** 分相发现复用当前的选区、头部身份和 Phi 输入，只有
   实际存在臂读取时才逐个复核该值的使用点。分相操作数复用同一套首测
   保存与相互依赖检查。独立的调用引用区间和作用域验证继续判断事件与
   异常处理顺序。O0 的读取和 eager 祖先使用同一份规范使用点索引。原来的
   控制证明仍要求搬运发生在实际执行路径上。修复没有新建图、复制邻接或
   新增流求解。
   [分相发现](../../../src/source/phased_selections.cc) ·
   [分相操作数](../../../src/source/phase_selection_operands.cc)

## 计算方法名中的词法读取与检查（2026-12-06）

1. **是否共因。** `6601562` 的对象在 PC 876 分配，PC 889 读取词法
   绑定，PC 893 检查 TDZ，PC 899 创建计算名称的方法。对象成员投影
   沿效果前驱走到无结果的检查时拒绝，尽管分相读证明已确认 PC 889 和
   893 属于同一个读取。带本地 handler 和向调用方传播异常的 O0/O2
   夹具均在同一条件拒绝。
   [实样配对](../../../artifacts/decompile/main-d16-6601562-existing-certificate/original.log) ·
   [分相近邻](../../../artifacts/decompile/main-d16-6601562-phased-key-fixture) ·
   [夹具基线](../../../artifacts/decompile/main-d16-native-page-fixture-baseline/baseline.log)
2. **还会在哪里发生。** 任何需要在私有对象初始化中读取受检查绑定的
   计算方法名或字段表达式均可遇到，包括键转换抛出、字符串或 Symbol
   键、重名覆盖、寄存器复制和后续字段抛出。普通路线的捕获读取夹具也能到达
   此报错。该路线没有可借用的分相异常完成证明，仍待接通普通读取证明。
   [普通路线复现](../../../artifacts/decompile/main-d16-6601562-deferred-key-fixture/results.json) ·
   [源码行为测试](../../../tests/integration/computed_object_methods.mjs)
3. **什么可以复用。** 成员证明仅在既有的效果前驱链上接纳由分相输入证明
   配对的检查。读取仍应有实际的键或字段操作数消费者。未配对的检查、外部
   观察及多个独立使用继续由既有检查拒绝。源码验证仍分别核对异常和绑定
   行为，早读进入本地 `catch`、早读对调用方抛出、后续求值及键转换由
   行为测试验证。
   [成员投影](../../../src/source/class_definition_projection.cc) ·
   [源码行为测试](../../../tests/integration/computed_object_methods.mjs)
4. **是否统一。** 文件分相输入拥有读与检查的证书。描述符与创建上下文
   查询同一份结果，求值和源码复验通过已有的图可用性作用域借用证书。借用
   限于图身份和版本一致的范围。独立复验无上游证书时按原流程求证。新增
   成员条件在已访问的前驱上二分原证书，未新增图、索引或数据流求解。
   [借用范围](../../../src/analysis/phased_availability_scope.h) ·
   [独立复验](../../../src/source/evaluation_verify.cc)

## 一元数字指令的完成证明（2026-12-06）

1. **是否共因。** `6437112` 的方法 `6438843` 在 PC 18 读取成员，直到
   PC 115 才调用。PC 37 和 46 的数字取负各占用独立的效果位置，使已有
   成员区间无法串联两个参数。求值计划依赖的是操作会否抛出或进入用户代码，
   该事实在值导入时原先只来自指令的一般语义。
   [原拒绝跟踪](../../../artifacts/decompile/main-d16-6437112-interval-trace/trace.log)
2. **还会在哪里发生。** 数字转换和自增、自减也要区分直接算术和动态类型
   转换。`5659399` 的普通循环体确实用到了相同的数字自增证明。三个动态
   profile 的单测覆盖数字输入、经复制的带标签整数边界、NaN 和可转换的
   参数。现有分相数字异常检查使用同一数字判定，其异常边筛选范围保持原有
   `ToNumeric` 和更新指令，分相取负的异常边仍待独立验证。
   [值导入用例](../../../tests/unit/analysis/value_import_test.cc) ·
   [循环方法对照](../../../artifacts/decompile/main-d16-5659399-numeric-comparison/report.json)
3. **什么可以复用。** 固定运行时的现代取负处理带标签整数最小值和负零，
   已证明的非 NaN Number 不进入慢速转换。数字更新也用非 NaN 约束，
   `ToNumeric` 对 Number 原值返回。可用户转换的参数保留效果和外抛；
   单测还验证篡改这些效果后独立复验必须拒绝。旧取负的整数溢出条件由
   自身的值规则处理。运行时依据见锁定 `ets_runtime` 中
   `ecmascript/interpreter/interpreter-inl.cpp` 的 `NEG_IMM8`、
   `TONUMERIC_IMM8`、`INC_IMM8` 和 `DEC_IMM8`。
   [运行时锁定版本](../../reference/openharmony-v7.0-release.lock.json) ·
   [实样效果与接收者对照](../../../artifacts/decompile/main-d16-6437112-numeric-observation/report.json)
4. **是否统一。** 数字完成谓词消费寄存器值流已有的值域。普通导入和
   独立复验使用正在访问的 SSA 读取行，恒定时间检查每次候选，无额外
   索引、图或求解。原操作、输入、值与位置仍由对应校验检查，再交给
   原有成员引用及求值顺序证明。
   [共用判定](../../../src/analysis/numeric_completion.h) ·
   [近邻制品](../../../artifacts/decompile/main-d16-numeric-completion-parity/report.json)

## 成员实参内跨选区的条件操作数（2026-12-06）

1. **是否共因。** `6020717` 方法 `6062895` 的成员读取发生在 PC 125，
   调用发生在 PC 414。外层条件实参已经通过成员调用区间检查。前一个
   可选读取的结果必须跨过后一个可选读取，在 PC 382 参与同一次比较。
   检查每个前缀时只给它自己的线性区间，因此先在前一个读取处拒绝。
   [首次拒绝](../../../artifacts/decompile/main-d16-detail-next-prefix-gate/trace.log)
2. **还会在哪里发生。** 同一个条件臂内的不同操作数可各自有守卫或分支，
   包括计算属性、可选调用、条件表达式和三个以上的参数。正常路径也可先把
   值存入独立绑定，留到后续条件中读取。O0/O2 用例覆盖两个决策臂、保留值、
   getter、转换、替换成员和抛出。固定 SDK 的相邻变体已能完整恢复，未重现
   实样中一个前缀已独立布置而前一个尚待布置的证明状态。
   [行为用例](../../../tests/integration/logical_reference_ownership.mjs) ·
   [前后制品](../../../artifacts/decompile/main-d16-6062895-parity/parity.json)
3. **什么可以复用。** 当前前缀的原使用越过另一选区时，使用已有的同臂
   求值续接，把该链作为一个区间重放。若需把原本独立通过的后段并入同一证明，
   查验真实操作数和先后次序后才改变证明归属。已可独立完成且无其他前缀依赖的
   选区保持原证明。每次原始 getter 与调用仍只有一个执行位置。
   [前置条件跟踪](../../../artifacts/decompile/main-d16-6062895-scoped-prefix-trace/run.log) ·
   [实样行为](../../../artifacts/decompile/main-d16-6062895-release/verification.json)
4. **是否统一。** [普通求值计划](../../../src/source/logical_evaluation.cc)
   的构建和独立复验均按已有续接拼接区间。新增空间限于当前方法的选区标记
   和顺序列表，无新增图或求解。仍由 `Domain` 核对所有原始事件及两侧操作数。
   实样的两个可选读取、比较、调用和字段写入均保留源码位置。
   [定向检查](../../../artifacts/decompile/main-d16-6062895-focused-tests/ctest.log)

## 字段中作为调用实参的私有对象（2026-12-06）

1. **是否共因。** `6020717` 的方法 `6103481` 原 PC 1325 是一个
   私有子对象的字段写入。它的外部读在普通调用中，旧字段遍历只发现直接作为
   字段值的子对象，因而缺少该子对象的完整区间。外层成员的 getter 已先求值，
   无法单独移动到调用处。O0 的同级子对象夹具复现成员调用引用拒绝。
   [实样归属](../../../artifacts/decompile/main-d16-detail-field-child-chains/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-detail-prefix-verification/replayed-baseline.log)
2. **还会在哪里发生。** 一个字段可包含多层调用、多个同级私有对象及各自
   的条件字段。父字段与子对象的前缀在原执行顺序中交错。旧发布逻辑用每个
   字段的首位置和计数取连续区间，可能重复接入一个子字段的表达式。
   O0/O2 夹具覆盖同级对象、多层包装和去掉异常处理后的对照。
   [重复归属跟踪](../../../artifacts/decompile/main-d16-detail-nested-tree-owners/trace.log) ·
   [行为夹具](../../../tests/integration/phased_nested_literal_fields.mjs)
3. **什么可以复用。** 借用原有暂存字面量和唯一外部读的证明。子对象的
   最后写入必须先于外部读和外层字段写入，遍历必须经过全部原始写入，成员须
   保持相同的异常处理与保存状态。去掉空值臂、提前重读成员或替换接收者会
   改变行为对照。只有适用这些条件的对象才能用原有字段前缀。其他形态沿用
   当前求值计划。实样的完整记录还受另一个调用挡住。
   [定向行为检查](../../../artifacts/decompile/main-d16-detail-prefix-targeted-checks/ctest.log)
4. **是否统一。** [字段森林](../../../src/source/literal_field_forest.cc)
   沿同一份效果顺序深入私有对象，再按字段归并前缀，字段内部顺序稳定。复验
   重放同一组声明和绑定约束。重用外部读普查和已过期的遍历空间，未增加建图、
   求解或重试。邻近已恢复记录的制品逐字节一致。三个原可恢复的 O2 对照片段
   新增了局部保存，源码和位置映射变化，行为对照通过。
   [定向制品对照](../../../artifacts/decompile/main-d16-detail-prefix-parity/verification.json)

## 经复制写入数组的条件元素（2026-12-06）

1. **是否共因。** 旧版的分相保留写入拒绝从既有选区取出第一个数组元素。
   分配和前两阶段的控制、异常及私有数组校验已经成立。交付回退仅检查
   字段是否直接使用选择 Phi，遗漏已由同一选区授权的复制。两个读取形态的
   证明条件相同，都是该字段持有原条件结果的求值。
   [保留写入拒绝](../../../artifacts/decompile/main-d16-live-taro-retained-array-trace/trace.log) ·
   [原复制的消费](../../../artifacts/decompile/main-d16-live-taro-field-transport-trace/trace.log)
2. **还会在哪里发生。** 短路选择、嵌套条件、早期已保留的选择和尾部带副作用
   的选择都可落在私有索引写入。固定 SDK 的直接数组、捕获、构造器和尾部副作用
   变体通过已有路径，没有产生实样中同时需要声明式合流和早期选区退出的排程。
   O0/O2 组合夹具额外验证了不同读取和抛出次序，并用继承的索引 setter
   核对写入仍为自有属性。
   [夹具基线](../../../artifacts/decompile/main-d16-live-taro-leading-selection-fixtures/results.json) ·
   [行为夹具](../../../tests/integration/phased_mixed_literal_commits.mjs)
3. **什么可以复用。** 私有数组不能按原排程发布，且早期字段仍持有选择的
   求值时，允许已有回退重新选择原始 Phi 绑定。间接使用必须在已验证的
   复制索引中与字段的确切输入一致。无关的复制和只读已保存值的其他使用
   不触发该回退。原始值可用性、私有写入和最后提交仍由原有分析证明。
   [定向测试](../../../artifacts/decompile/main-d16-live-taro-retained-array-release/ctest.log)
4. **是否统一。** [求值计划](../../../src/source/evaluation_plan.cc) 扩展同一
   私有数组回退入口。它借用选区和复制所有权，无新图、索引或求解，也没有
   增加回退种类。选区闭包在原有的排程尝试中保留早期 Phi，尾部原表达式或
   保留值沿用已有复验。四条近邻及四个固定 SDK 对照保持原始制品。
   [源码位置和制品对照](../../../artifacts/decompile/main-d16-live-taro-retained-array-release/verification.json)

## 迭代器结果的异常保存（2026-12-06）

1. **是否共因。** `DeviceBase` 的普通 catch 保存引用 PC 1074 的常量，
   但这条指令已经属于原生迭代器关闭，不能再发布一个表达式保存。
   单测在 `59bc42e38` 上用同样的已验证协议所有权和经别名的异常读，
   复现正常结果保存错误接纳迭代器 Commit。
   [实样跟踪](../../../artifacts/decompile/main-d16-devicebase-stage-copy-trace/trace.log) ·
   [单测基线](../../../artifacts/decompile/main-d16-devicebase-protocol-unit-baseline/ctest.log)
2. **还会在哪里发生。** `for…of` RHS 表示被迭代对象，`for…in` RHS
   表示被枚举对象。两者都不产生原始获取过程的中间值。步进、关闭和纯
   搬运也由原生协议执行。单测分别覆盖这些边界。同一 catch 的普通结果
   仍保留经验证的正常保存，抛出前仍保留协议结果的真实读值。
   [边界测试](../../../tests/unit/source/exception_result_stages_test.cc)
3. **什么可以复用。** 已被迭代器持有的 Commit 不提出独立的正常结果保存。
   抛出前的保存仍由当前的异常计划检查来源、位置、可用性和处理器。
   现有 O0/O2 夹具验证了普通 catch 状态与迭代器关闭相互作用。固定 SDK 的
   相近源程序未复现实包的别名分配，首个失败条件由单测直接验证。
   [夹具对照](../../../artifacts/decompile/main-d16-devicebase-compiled-catch-comparison) ·
   [定向 CTest](../../../artifacts/decompile/main-d16-devicebase-protocol-release/ctest.log)
4. **是否统一。** [异常正常结果计划](../../../src/source/exception_result_stages.cc)
   在构建和独立复验中读取同一份迭代器所有权和原有的异常来边。每次查询
   为常数开销，无额外图、索引或求解。非迭代器原生操作与正常保存的组合
   未作本次放宽。若出现新的冲突，需定位其真实源码结果位置及可用性。
   [实样与近邻对照](../../../artifacts/decompile/main-d16-devicebase-protocol-release/verification.json)

## super 提交前回调的实参求值（2026-12-06）

1. **是否共因。** `CcfRequest` 的 async 箭头在 getter 之后实际检查捕获的
   `this`。旧版把捕获的值和检查放在调用之前的独立语句中，成员引用无法
   按原次序内联。同步箭头和 async 的 O0/O2 夹具在同一成员引用检查处拒绝。
   [实样跟踪](../../../artifacts/decompile/main-d16-ccf-reference-trace/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-ccf-receiver-fixture-baseline/summary.json)
2. **还会在哪里发生。** 已核对后接 await、嵌入外层调用、前后实参、重复
   读取和独立 catch 的变体。早调时仍先访问 getter，由原异常路径处理 getter
   或 `this` 的失败。晚调时确实把同一个派生对象传给 getter 取得的方法。
   中途替换方法的前置实参必须仍然调用已取得的成员。多实参的试验版曾把
   快照赋值放到后一个实参，造成第一个实参读到 `undefined`。
   [行为夹具](../../../tests/integration/initialized_receiver_argument.mjs) ·
   [试验版结果](../../../artifacts/decompile/main-d16-ccf-receiver-prefix-v2/early-trailing-O2/sources/early-trailing.mjs)
3. **什么可以复用。** 必须有家族对原始捕获及 `super` 提交的证明，实参前缀
   才能整体接纳原读取和显式检查。快照的可观察读取必须属于同一次调用，
   前缀放在最早读它的实参，依靠已有 def-use 链识别复制带来的等价读取。
   两条事件须通过原有的效果及异常次序验证。跨调用的快照迁移没有这份证明，
   后续若需要覆盖，应证明原保存仍支配迁移后的每个使用。已有的可选链负例
   继续保留其未证明的调用顺序诊断。
   [定向测试](../../../artifacts/decompile/main-d16-ccf-receiver-release/ctest.log)
4. **是否统一。** 普通和分相调度共享前缀资格和 def-use 核对，借用家族已有
   检查列表、求值位置、原图和异常边，不建新图、索引或求解。语法树和源码
   流独立核对调用实参、快照赋值和接收者观察。额外的 def-use 检查沿这个
   读取的复制子树进行，无额外分配，已有验证路径对同一前缀按原作用域复验。
   [实样输出和近邻对照](../../../artifacts/decompile/main-d16-ccf-receiver-release/verification.json)

## 计算键和命名 TDZ 的发布方言（2026-12-06）

1. **是否共因。** `4719330` 的计算属性使用已验证的 `kAfterValue`
   顺序。在打印该属性时才记录 ArkTS 要求，会晚于其他方法选择命名 TDZ
   拼写。组合夹具和实样都在最终方言冲突检查拒绝。先前迭代关闭与 TDZ
   的修复已经证明预发布阶段拥有这项选择。
   [实样方言跟踪](../../../artifacts/decompile/main-hoursearch-array-pattern-position-dialect/trace.log)
2. **还会在哪里发生。** 名称检查可以位于另一成员，也可以在构造计算属性
   值时调用嵌套函数。独立的属性、命名 TDZ、原始键、计算方法名和条件值
   的正反例覆盖了不同打印路径。
   [编译与行为夹具](../../../tests/integration/iterator_tdz_destination.mjs)
3. **什么可以复用。** 只由已验证的 `kAfterValue` 属性推出 ArkTS 目标。
   `kPortableAfterValue` 和普通计算键不触发。ArkTS 路线在两档 SDK
   回编中保留键查找、值求值及原生定义顺序。仅 Node 轨迹不证明 Ark 的
   运行时顺序，回编另行检查指令。
   [定向 CTest](../../../artifacts/decompile/main-hoursearch-key-dialect-release-tests/ctest.log)
4. **是否统一。** [记录预发布](../../../src/source/record_tree.cc) 和打印
   共用已验证的属性键时机。预发布在已有函数族遍历内借用属性向量，仅访问
   尚未要求 ArkTS 的树，首次命中即结束。没有新增图或第二次打印。原有
   JavaScript 专属语法检查仍拒绝不能混用的表示。
   [制品对照](../../../artifacts/decompile/main-hoursearch-key-dialect-release-parity/parity.json)

## 数组步进结果写入词法目标（2026-12-06）

1. **是否共因。** `4720899` 的临时槽从已验证的 Step 取值，唯一读点是紧接
   的词法写入。旧表面规划仅在该值交给属性目标时接管转写，因而未将原 Close
   认领到同一解构。等价的直接绑定已属于同一数组模式。
   [基线表面跟踪](../../../artifacts/decompile/main-hoursearch-array-pattern-copy-facts/trace.log)
2. **还会在哪里发生。** 任意元素的结果均可先落入私有寄存器再写入一个
   已初始化的词法绑定。空元素、默认值及后续步进仍由原协议证明。固定 SDK
   编译的相近捕获赋值可能先停在关闭入口，表面阶段的等价布局由已建树验证。
   [编译近邻](../../../artifacts/decompile/main-hoursearch-pattern-copy-fixture-baseline/summary.json)
3. **什么可以复用。** 现有作用域用点证明必须认定临时量只服务此次转写，
   写入必须已初始化、可写且不抛出。位于两者之间的独立语句及任一处的异常
   边界标记均保持拒绝。发出的目标在下一次步进和关闭之前写入。
   [正反例](../../../tests/unit/source/array_pattern_acquisition_test.cc) ·
   [实样位置](../../../artifacts/decompile/main-hoursearch-array-pattern-position-dialect/trace.log)
4. **是否统一。** [数组表面规划](../../../src/source/array_pattern_surface.cc)
   共用原步进结果的唯一所有者检查、目标转写和关闭消费。词法路径读取已发布的
   正常写入事实，属性路径保留接收者和键的独立验证。既有扫描只对匹配到的
   两个源位置查异常标记，未新增图、索引、回退或求解。

## 零参数可选调用的异常快照（2026-12-06）

1. **是否共因。** `4723045` 的首次拒绝发生在可选链打印。`try` 内的零参数
   成员调用没有实参可承载第二次私有保存。实样的第一次保存在取成员前，
   后两次在调用和取返回值属性前，均从同一绑定复制。独立编译的命名和
   计算成员、连续调用以及可选属性在旧版复现同一打印拒绝。
   [私有绑定跟踪](../../../artifacts/decompile/main-hoursearch-guarded-call-stage/trace.log) ·
   [编译基线](../../../artifacts/decompile/main-hoursearch-guarded-chain-fixture-trials/summary.json)
2. **还会在哪里发生。** 可选调用可以独立出现、把结果传给命名或计算属性，
   或在短路回退前运行。正常完成、成员缺失、返回 null 或 undefined、返回
   false、不可调用以及 getter 和调用抛错均有对照。带实参的路线仍在第一
   实参处执行不可省略的前缀。跨语句的保存继续使用既有语句证明。
   [行为夹具](../../../tests/integration/phased_optional_literal_projection.mjs)
3. **什么可以复用。** 仅省去同一个表达式内已由必经赋值完成的私有复制。
   源和目标需要相同，按赋值完成位置检查中间写入。单独的分支、捕获绑定
   及被外层赋值覆盖的源或目标都不能据此省略。原表达式的调用接收者、
   属性键、异常及最终源码位置仍由已有的核验负责。
   [正反例](../../../tests/unit/source/optional_statement_test.cc) ·
   [实际验证](../../../artifacts/decompile/main-hoursearch-guarded-chain-release-tests/ctest.log)
4. **是否统一。** [可选链规划](../../../src/source/nullish_syntax.cc) 在已有
   私有写入索引中记录完成位置和必经范围。表达式和语句共用同一复制与写入
   查询，各自独立验证前一次保存必经。索引复用原树遍历和排序，每个复制
   查询耗时为 O(log W)，其中 W 是写入数。发布阶段复用原省略位置传播。

## 保留数组写入后的原生字段恢复（2026-12-06）

1. **是否共因。** `4719855` 的原生字段批次已接受样式对象及其共享立即数，
   但拒绝更早的数组区间，故撤回整个批次。固定编译器 O2 的相邻、分支及
   嵌套组合复现同一暂存义务。O0 输出已成立。
   [批次跟踪](../../../artifacts/decompile/main-hoursearch-repeat-group/trace.log) ·
   [变体对照](../../../artifacts/decompile/main-hoursearch-retained-native-release/parity.json)
2. **还会在哪里发生。** 数组可以先独立观察、参与嵌套调用、位于另一分支
   或包含闭包及挂起。需要在原位置执行的属性 getter、调用和抛错都在
   [行为夹具](../../../tests/integration/phased_mixed_literal_commits.mjs) 中对照。
3. **哪些形式可复用。** 只有已经证明的保留索引写入能从原生字段批次中
   退出。最终数组身份、索引自有写入和原有异常分派由原证明保持。未通过
   剩余字段完整性或独立操作数校验的对象仍拒绝。
4. **是否统一。** [求值规划](../../../src/source/evaluation_plan.cc) 的最终
   存储筛选同时用于再试资格。其他原生对象继续走原区间和复验；该次尝试
   复用方法的值图和入口证明。保留旧路径优先级需要在旧路径确实失败后才
   运行一次额外求值。差异和次数见 [阶段计数](../../../artifacts/decompile/main-hoursearch-retained-native-release/profile.json)。

## 对象解构默认值写入捕获单元（2026-12-06）

1. **是否共因。** 实样和编译夹具在默认字段的真实目标为闭包单元时失败。
   O0 可以让条件赋值本身承载词法写入，O2 及实样由独占的选中值搬运给
   同一写入。未捕获的默认值及无默认值的捕获字段在基线已可恢复。
   [原始语句与写入](../../../artifacts/decompile/main-hoursearch-rest-store-proof)
2. **还会在哪里发生。** 字段可以是首项、中项、尾项，也可以有多个捕获
   目标。已有单元延迟证明只用于后续不可观察的存储。新夹具在后续 getter
   中通过已注册的闭包观察早先的写入，也检查 getter 抛错的顺序。
   [行为夹具](../../../tests/integration/object_rest_defaults.mjs)
3. **哪些形式可复用。** 真实写入必须是已验证的本地词法单元、无独立异常
   边，和字段的选中值同一求值顺序。搬运形态要求私有临时量仅供该写入读取。
   原始区间内若存在晚于新入口的计算键快照，仍拒绝提前发布。
   [位置验证](../../../artifacts/decompile/main-hoursearch-rest-verification/positions.json)
4. **是否统一。** [对象解构表面](../../../src/source/object_rest_surface.cc)
   直接消费已有来源定义、单元引用和作用域检查。直接写入与搬运使用同一个
   字段目标，未新增图或支配求解。普通解构和现有延迟存储验证保留原有路径。

## 条件字段的共享求值结果（2026-12-06）
1. **是否共因。** `d16ea822/4719330` 的 PC 499 分支未被条件发现认领。
   两个可选调用均只被 PC 574 的同一结果消费，但中间的拼接输入只可在
   原有数组元素路线上形成共享后缀。第一个可选调用前的保存也需要归到
   相同的字段结果。[旧版跟踪](../../../artifacts/decompile/main-hoursearch-style-path/trace.log)
2. **还会在哪里发生。** 普通名称、计算键、嵌套对象和展开前临时字段均可
   承载该结果。O0/O2 的单个、两个、三个可选操作覆盖前缀和多个相邻区间。
   直接调用中的普通早期快照仍可能有另一项区间证明缺口。
   [变体结果](../../../artifacts/decompile/main-hoursearch-field-fixtures/result.json)
3. **哪些形式可复用。** 后缀要是同一个原始 Phi 输入的独占结果，字段需
   有原生存储义务；分配前已独立求值的选择和无关的分支效果保留原位。
   [夹具](../../../tests/integration/staged_field_eager_arms.mjs) 检查原调用
   次数、抛错、属性覆盖、接收者和求值顺序，两个对照在两级优化下制品一致。
4. **是否统一。** [普通条件发现](../../../src/source/logical_regions.cc)
   共用已有的独占使用、后缀根与 Phi 输入查询，按需调用现有的字段可用性
   证明。区间规划与独立复验保持不变。未增加图、路径规划或索引；数组仍
   消费原有的精确元素位置。复验范围限于当前记录、邻近记录和定向夹具。

## for…in 重抛边的身份 Phi（2026-12-06）

1. **是否共因。** 实样边 53 和定向单测都保留一个来源对应项，实际
   暂存与正常执行调度为空。旧实现在最终转发复制检查拒绝。
   [原始束](../../../artifacts/decompile/main-hoursearch-for-in-probe/trace.log) ·
   [旧版单测](../../../artifacts/build/hoursearch-for-in-probe/baseline-copy-state.log)
2. **还会在哪里发生。** 已证明身份的 Phi 可以来自任意透明重抛，不依赖
   分支或指令邻接。协议已消费的观察也由同一存储解释处理。继续用
   现有夹具核对嵌套重抛、外层 catch、循环继续和耗尽导致的快照差异。
   [定向测试](../../../artifacts/decompile/main-hoursearch-for-in-verification/ctest.log)
3. **什么可以复用。** 仅当每个异常复制都已证明没有独立的暂存要求，
   且执行调度为空，透明 handler 才可沿此路径移除。仍存在的暂存须由
   既有的转发快照证明认领。单测分别增加真实暂存和残留并行写，均拒绝。
   [复制状态单测](../../../tests/unit/source/for_in_plan_test.cc)
4. **是否统一。** [异常复制计划](../../../src/source/exception_copies.h)
   继续管理身份和协议复制的执行要求。枚举的隐式事件和透明重抛共同消费
   这个计数，源码层继续检查有效 catch 目标、异常身份及状态可用性。
   本轮实样只验证越过枚举义务，后续样式对象仍需独立证明。

## 捕获参数的纯控制默认值（2026-12-06）

1. **是否共因。** 实样与 SDK O0/O2 的 `!0`、`!1` 编译形态将立即值
   经纯测试分支送入 Phi，随后写入捕获参数单元。旧版无法得到整个缺参
   路径的结果，进入外层捕获检查并报 `kOuterBinding`。直接布尔常量
   在基线已可恢复。
   [原始指令](../../../artifacts/decompile/main-d16-hoursearch-default/entry.txt) ·
   [旧版夹具](../../../artifacts/decompile/main-hoursearch-default-baseline/summary.json)
2. **还会在哪里发生。** 同一义务出现在简单闭包、可变单元和预先创建
   的多闭包，以及条件选择的立即数默认值。行为对照验证原参数符号和
   捕获值的关联。依赖传入值、属性读取或未获语义证明的运算仍无法用
   这条路径折叠。
   [行为夹具](../../../tests/integration/cell_parameter_defaults.mjs) ·
   [数据依赖与效果对照](../../../artifacts/decompile/main-hoursearch-default-final/verification.json)
3. **什么可以复用。** 缺参路径在已有原图上可确定，消费的 Phi 值来自
   实际入边。所有被移出的事件仍受原有的无效果、顺序、异常和逃逸检查。
   区分 Ark 布尔和数值跳转与 JavaScript 真值转换。结果用原写入位置
   锚定，签名复验同时核对字面值与原始语义。
4. **是否统一。** [捕获参数默认值证明](../../../src/source/cell_parameter_default.cc)
   用同一套规范化复制身份和共享 Phi 入边索引求解直接测试及分支，
   后续源码验证重放这份语义。仅需要折叠时建立索引和短期求值缓存，
   没有新的图或替代打印器。未确定的分支和动态默认值仍由通用参数
   表达式路线处理，本修复没有扩大其控制区间的支持范围。
   [定向测试](../../../artifacts/decompile/main-hoursearch-default-tests/ctest.log)

## 私有数组的早期条件元素（2026-12-06）

1. **是否共因。** 原 PC 2538 的数组在完整构造交易回滚后还能走最终
   写入，但早期索引的源表达式只由即将消失的写入持有。旧版跟踪证实值
   在最终提交处可用，缺失的是一个独立执行的源码绑定。SDK O0/O2 的
   捕获异常与嵌套调用夹具均复现暂存拒绝，普通路径的同形夹具已完整。
   [旧版跟踪](../../../artifacts/decompile/main-goodlist-second-literal-trace/trace.log) ·
   [O0/O2 旧版夹具](../../../artifacts/decompile/main-goodlist-nested-fixtures)
2. **还会在哪里发生。** 早期选择可位于数组的首项或中间项，也可与
   嵌套对象、普通调用和闭包组合。对照检查只有选中的臂执行一次，
   getter 和异常先后顺序保持，并核对继承的索引 setter 没有收到写入。
   [行为夹具](../../../tests/integration/phased_nested_literal_fields.mjs) ·
   [定向结果](../../../artifacts/decompile/main-goodlist-focused-tests/ctest.log)
3. **什么可以复用。** 原有私有存储证明必须仍成立。早期索引没有独立
   写入语句时，已有选择依赖表保留原 Phi。其他写入以及最后一个元素
   沿用原来的语义和验证。异常快照必须仍由独立检查证明。当前只为首次
   拒绝的数组调整一次，多个独立数组分别需要同一重试的情形未验证。
   [位置映射](../../../artifacts/decompile/main-goodlist-retained-phi-validation/verification.json) ·
   [真实数组对照](../../../artifacts/decompile/main-goodlist-extracted-oracle/result.log)
4. **是否统一。** [阶段选区依赖](../../../src/source/phase_selection_operands.cc)
   依照失败的数组及既有索引写入收敛其早期条件归属。
   [求值重试](../../../src/source/evaluation_plan.cc) 复用不可变方法图、
   支配可用性及已有迭代器证明，重建一次受影响方法的求值计划。原调度
   成功时没有新增求解。完整构造的批量事务仍会回滚，分离无依赖构造的
   发布属于另一项事务改进，需要证实两者的效应和调用归属独立。

## 展开对象后的短路字段（2026-12-06）

1. **是否共因。** 实样两个短路选择的求值臂在 Phi 入边拆分后存储在合流块
   之后。`Available` 拒绝选区，后续对象展开的基值才保留了快照归属。独立
   编译的全局调用、局部调用、成员调用、分支与重复展开变体在旧版 O2 同样
   到达对象展开的暂存失败。控制流已证明两个选区的入边，没有丢失到达路径。
   [首个拒绝跟踪](../../../artifacts/decompile/main-d16-goto-logical-availability/trace.log) ·
   [独立编译的旧结果](../../../artifacts/decompile/main-d16-goto-spread-sdk-baseline)
2. **还会在哪里发生。** 同一入边拆分可影响成员或局部调用的短路实参、
   分支内字段及一次以上的展开。无选择的版本和 try/catch 近邻在旧版已完整。
   SDK O2 的另一个例子混合 `&&` 与 `??`，其带副作用的右臂仍在展开暂存
   路径被拒，首个不同义务需单独跟踪。
   [行为夹具](../../../tests/integration/object_spread_selected_fields.mjs) ·
   [混合选择近邻](../../../artifacts/decompile/main-d16-goto-spread-sdk-trial/effect-2/manifest.json)
3. **什么可以复用。** 已验证的短路区域可让表达式树在合流点为精确的 Phi
   右值构造无效果的立即量。真实生产者和条件式依赖的就绪约束继续有效。
   O0/O2 对照观察 getter、代理描述符、属性顺序、`__proto__` 自有键、调用
   接收者、重复展开及异常。真实表达式按源码位置提取后与独立实现比较。
   [定向测试](../../../artifacts/decompile/main-d16-goto-join-availability/ctest.log) ·
   [真实表达式对照](../../../artifacts/decompile/main-d16-goto-oracles/actual-runtime.log)
4. **是否统一。** [选区可用性](../../../src/source/logical_evaluation.cc)
   复用控制分析选择的入边值及 `IsSelectionConstant`。表达式树的独立构建
   用同一条件按需产生立即值，其他读取和效果仍由原求值证明确认。新增工作
   是一次常数时间的 SSA 查询，没有新图、索引、求解或重复构建。

## 嵌套谓词的 Phi 入边归属（2026-12-06）

1. **是否共因。** 实样和 SDK O0/O2 的逐项空值测试均可组合成各自的实参，
   旧版在作用域封闭检查中将内层短路的 Phi 读判为外部读。跟踪确认实样
   中两个被拒的读各自有精确的原值、入边和已检查的子区间。
   [实样跟踪](../../../artifacts/decompile/main-d16-gpitem-scope-parents/trace.log) ·
   [夹具旧输出](../../../artifacts/decompile/main-d16-gpitem-sdk-expanded)
2. **还会在哪里发生。** 同一义务出现在两条同形参数、混合普通可选链和
   三个参数中。夹具也保留独立绑定在调用后的观察，核对 getter 次数、
   外层成员在参数求值中被替换以及异常进入 catch 的顺序。
   [行为夹具](../../../tests/integration/nested_phi_argument_scope.mjs)
3. **什么可以复用。** 归属只覆盖已验证选择中精确的 Phi 值与入边。其他
   选择、其他入边及调用之后的读取依赖原来的作用域和可用性检查。保留
   复制臂和已完成调用前缀继续沿用各自的检查。真实调用另验证两个参数
   的 getter 次数、接收者、短路分支及异常。
   [定向测试](../../../artifacts/decompile/main-d16-gpitem-phi-verify/ctest.log) ·
   [实际调用对照](../../../artifacts/decompile/main-d16-gpitem-phi-oracle/runtime.log)
4. **是否统一。** [选择作用域核对](../../../src/source/phase_selection_operands.cc)
   使用已有原始 Phi 边、选区父关系和作用域区间。不增加图、索引或求解，
   也不增加每条 Phi 观察的数据。独立验证继续检查源操作、边复制和求值顺序。

## 嵌套实参的 TDZ 检查（2026-12-06）

1. **是否共因。** `4475143` 以及 O0/O2 的普通、带中间调用、双层内嵌
   及双守卫成员夹具，旧版均在选定实参之后的 TDZ 读取处拒绝外层引用。
   内层已组合的检查没有向最终执行根传递重新发现外层选择的需求。
   [旧引擎跟踪](../../../artifacts/decompile/main-d16-code-utils-guarded-trace/trace.log) ·
   [夹具旧版复现](../../../artifacts/decompile/main-d16-code-utils-final/baseline-fixture.log)
2. **还会在哪里发生。** 守卫可以属于内层接收者，外层接收者也可独立受守卫。
   无 catch、直接读取及先执行内层调用的近邻已经能够恢复，定向对照输出一致。
   夹具覆盖 getter 替换外层成员、未初始化的绑定、同步抛出，
   以及未执行的分支。跨挂起或跨处理器的同类组合仍由各自的独立证明约束。
   [行为夹具](../../../tests/integration/nested_checked_argument.mjs) ·
   [近邻对照](../../../artifacts/decompile/main-d16-code-utils-final/verification.json)
3. **什么可以复用。** 已通过顺序检查的后续实参遇到一个尚待证明的外层
   成员引用及更早的汇合点，才传递重新发现的需求。选择规划仍核对原始
   实参、成员引用、分支、守卫及异常派发。行为反例覆盖 TDZ 前应执行的
   副作用和守卫后不能执行的成员读取。
   [候选测试](../../../artifacts/decompile/main-d16-code-utils-final/ctest.log)
4. **是否统一。** [分相表达式组合](../../../src/source/phase_composition.cc)
   沿已接受的操作数边传递需求。已有选择复验接收该需求，已有完整引用
   重放复核最终根。只有带需求的已接受根触发发现；没有新拓扑、邻接表或
   单独的遍历路径。

## 分相对象字段的寄存器后缀更新（2026-12-07）

1. **是否共因。** `getOldHmosInfo` 的字段调用需要在取得旧值后、调用前
   提交已配对的更新。跨阶段组合只记录转换事件，字段调用因此无法匹配
   前一个有序事件。对象证明也需要把更新归给同一个字段。同步 try/catch
   与带 await 的 SDK O0/O2 近邻可以复现原成员引用拒绝。
   [实样事件](../../../artifacts/decompile/main-f9ba-contacts-db-literal-trace/trace.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f9ba-contacts-db-postfix-baseline-audit/report.json)
2. **还会在哪里发生。** `i--` 和连续字段共用后缀证明，后续字段可以读取
   前一字段提交的新值。编译护栏覆盖 1、2、4、8 个字段和无后缀的实参。
   在 catch 中直接观察变化的计数器，以及需要独立 finally 布局的既有夹具，
   仍可拒绝。普通无异常路线及使用独立列号的实参保持原输出。
   [状态与字节对照](../../../artifacts/decompile/main-f9ba-contacts-db-postfix-verified/report.json)
3. **什么可以复用。** 必须具有原有的后缀配对和已验证的唯一旧值实参。
   有序更新前的事件必须由原转换拥有，其原始异常状态纳入同一顺序检查。
   对照让字段 getter 改写 `push`，验证调用仍使用原函数、原接收者和原异常。
   恢复条件与字段数、寄存器编号及 PC 布局无关。
   [编译行为回归](../../../tests/integration/postfix_literal_fields.mjs)
4. **是否统一。** [跨阶段组合](../../../src/source/phase_composition.cc)用已有
   有序事件区间校验尾部。[对象字段证明](../../../src/source/literal_field_forest.cc)、
   [字面量证明](../../../src/source/phased_object_operands.cc) 和选区复用同一个
   内联后缀归属。不另建图或索引。各消费者仍独立检查异常、顺序和绑定来源。

## 单次迭代的标签续接（2026-12-07）

1. **是否共因。** `ContactAggregator.doRawSplit` 的耗尽分支借用 forward
   标签的续接，迭代布局只沿原块及 try、close、loop 包装的续接切分，
   未沿 forward 标签的续接切分。原出口因此漏记，将其单独归到隐式耗尽
   后，恢复流进一步在原 PC 21422 和 21587 捕获到了额外关闭。
   [原耗尽边](../../../artifacts/decompile/main-f9ba-contact-raw-split-exhaustion-edge/trace.log) ·
   [边界外的原跳转](../../../artifacts/decompile/main-f9ba-contact-raw-split-break-edge-witness/trace.log)
2. **还会在哪里发生。** 单次迭代被放在条件、提前完成或嵌套异常处理内时，
   共享尾部可能由同类标签拥有。同步和异步、小循环与外层循环的 O0/O2
   近邻保持原产物。作用域外显式跳转到更外层标签且没有对应关闭证明的
   变体维持原拒绝。近邻未复现实样的 forward 标签拓扑。
   [近邻与反例](../../../artifacts/decompile/main-f9ba-contact-iterator-tail-comparison/report.json)
3. **什么可以复用。** forward 标签的入口必须在已验证的单次迭代覆盖内，
   续接必须是证明中的耗尽续接。若耗尽臂是标签转移，还须核对原始边、
   分支和实际落点。正常耗尽、显式关闭及二者之后的尾部各保留其原有执行顺序。
   [实样位置回归](../../../tests/integration/contact_iterator_tail.mjs) ·
   [片段行为对照](../../../artifacts/decompile/main-f9ba-contact-iterator-tail-oracle/oracle.mjs)
4. **是否统一。** [单次迭代布局](../../../src/source/for_of_scope_control.cc)
   用原覆盖索引为标签继承续接，原边消费、[树出口验证](../../../src/source/tree_flow.cc)
   和恢复流仍独立复验同一投影。复用已有索引和图，新增工作限于已有索引查询
   与匹配转移的常数次检查。没有引入新图或求解器。

## 单次迭代的成功分支（2026-12-06）

1. **是否共因。** `4280489` 和 SDK O0/O2 的外层计数循环内 `for…of`
   在成功分支终止函数。旧布局把成功分支当成外层循环的后续，源码树从
   后续读取迭代值时尚未访问获取步骤。带外层 catch 的双返回和普通路线
   的返回或抛出变体复现同一条树层拒绝。
   [旧布局](../../../artifacts/decompile/main-d16-4280998-control-layout/real.log) ·
   [旧夹具](../../../artifacts/decompile/main-d16-text-to-card-tests/old-fixture.log)
2. **还会在哪里发生。** 内层用完迭代器后，外层可能继续，或者因独立的
   `break` 抵达其后续。行为夹具覆盖两个外层候选、空迭代、跳过和退出，
   以及获取、推进、用户调用和关闭抛出。其他来源共用同一物理退出时保留
   原布局。多个成功入口共享后续的重排仍待证明。
   [行为夹具](../../../tests/integration/single_pass_continuations.mjs)
3. **什么可以复用。** 已核验的单次迭代成功边直接进入外层循环后续，且
   原布局中只有这条 `break` 到达该后续时，布局可以移交后续的源码所有权。
   边复制仍在原判定边执行。测试核对行为，真实样本另核对位置和已发布近邻。
   [定向测试](../../../artifacts/decompile/main-d16-text-to-card-tests/ctest.log) ·
   [真实输出与近邻](../../../artifacts/decompile/main-d16-text-to-card-single-pass/verification.json)
4. **是否统一。** [单次迭代布局](../../../src/source/for_of_scope_control.cc)
   消费原有作用域证明和控制布局，在发现候选时线性检查已有退出节点，
   无额外图、邻接表或求解。原控制弧、物理循环身份和独立源码流验证继续
   可用。寄存器、复制和块拆分由已有单测覆盖。

## 分相原生字段先于外层成员引用（2026-12-06）

1. **是否共因。** `3969523` 中 PC 614 的对象字段在调用之前需要完整的内层
   字面量。旧版尝试引用时仍把 PC 603 的私有定义留成独立事件，无法把外层
   字段接回原分配位置。内层字段后来在同一方法成功发布，证明缺口在阶段交接。
   提前发布后，真实方法与编译的两种分相数组变体都完整。
   [旧消费跟踪](../../../artifacts/decompile/main-d16-checkout-3969523-composition/real.log) ·
   [编译变体](../../../tests/integration/phased_nested_literal_fields.mjs)
2. **还会在哪里发生。** 内层原生字段可出现在单元素和多元素数组中，元素内
   可有选择、捕获读取、导入读和成员调用。已验证普通路线对应数组原已完整。
   不含数组的同签名变体仍有未证引用，尚无相同阶段缺口的证据。
   [旧版近邻](../../../artifacts/decompile/main-d16-checkout-3969523-nearby-fixtures/summary.json)
3. **什么可以复用。** 外层调用仅消费已验证完毕的字面量区间。内层原始字段、
   操作数的唯一归属、异常与求值顺序由原流程校验，真实引用仍检查原成员读取和
   接收者。夹具覆盖属性重新赋值、分支不读取未选中操作数，以及每个可观察事件
   引出的异常、捕获或传播。
   [行为对照和定向结果](../../../artifacts/decompile/main-d16-checkout-3938166-final-checks/ctest.log)
4. **是否统一。** [分相求值准备](../../../src/source/evaluation_plan.cc) 将原有
   原生字段证明放在消费它的引用复验之前。后续组合改变输入时，保留原有字段
   复核。两个阶段沿用同一份方法图，后续依据已经发布的字面量及成员归属重放。
   当前记录的完整输出在两个候选调度下逐字节一致。
   [额外重放试验](../../../artifacts/decompile/main-d16-checkout-3969523-literal-retry/real/manifest.json) ·
   [调整顺序试验](../../../artifacts/decompile/main-d16-checkout-3969523-literal-order/real/manifest.json)

## 嵌套构造臂复用并行保存证明（2026-12-06）

1. **是否共因。** `3983714` 的外层臂已找到完整的内层选择，却要求内层原先
   已就绪。先执行内层试探后，内层独立检查了 14 项并行保存。旧的外层查询
   只计入本层的边保存，因同一批 14 项拒绝。SDK 编译的嵌套对象在旧版
   也停在跨区域引用，原来已经覆盖的单层构造保留对照。
   [就绪跟踪](../../../artifacts/decompile/main-d16-checkout-3983714-arm-credits/real.log) ·
   [编译夹具](../../../tests/integration/phased_literal_predicates.mjs)
2. **还会在哪里发生。** 成员实参内条件对象、条件调用和兄弟字段能以任意
   深度组合。只要有原始包含关系并通过同一份臂的覆盖及求值证明，就不依赖
   对象字段数和外层分支数。已检查两层构造和不同的未选中路径，更多深度
   沿同一迭代过程处理。分相构造仍由该路线自己的证明校验。
   [O0/O2 行为对照](../../../artifacts/decompile/main-d16-checkout-3969523-input/after-construction-fixture.log)
3. **什么可以复用。** 只有内层原始进出边、完整事件区间及两边共同写入的
   实际绑定都经验证，才可供同一次外层试探复用。失败时还原保存证明与
   方法放置。夹具覆盖内层提前退出、属性读取抛错和对已读取成员的替换。
   [候选与相邻记录对照](../../../artifacts/decompile/main-d16-checkout-3983714-integrated/verified.json)
4. **是否统一。** [臂试探](../../../src/source/logical_evaluation.cc) 以原来
   已索引的包含关系先检查子臂，再检查父臂，保留父臂已发现的路径供恢复。
   [就绪索引](../../../src/source/construction_dependencies.cc) 通过原有树状数组
   暂记已证明的槽，每个状态更新为 `O(log n)`。额外存储只随当前嵌套路径和
   实际新增的证明增长。完成或撤回时从当前计划恢复该索引。最终复验仍按原来的
   子臂先于父臂的顺序重放独立证明。
   [定向验证](../../../artifacts/decompile/main-d16-checkout-3983714-integrated/ctest.log)

## 选择合流后的并行保存（2026-12-06）

1. **是否共因。** 方法 `3949880` 的 `slice` 查找先于内层选择，调用和空值测试
   在选择合流后发生。边上两条并行保存已经有原始来源。首次拒绝出在
   `CoversLinearSequenceFrom` 的事件覆盖，因完整的调用树横跨合流。测试把
   同一份所有权分别交给仅检查后缀和包含外层臂的查询，前者拒绝，后者通过。
   [旧证明跟踪](../../../artifacts/decompile/main-d16-checkout-3949880-copy-trace/real.log) ·
   [阶段测试](../../../tests/unit/source/selection_sequence_coverage_test.cc)
2. **还会在哪里发生。** 内层选择前的求值也可以是计算成员、参数转换或捕获值。
   相同问题由操作数求值是否跨越合流决定。SDK 的可选链组合没有重现该版
   字节码的两条并行保存形态，作为 O0/O2 行为对照。单元测试覆盖了正向和
   反向块布局两种形式。分相正常完成端口仍由原有检查处理。
   [SDK 组合基线](../../../artifacts/decompile/main-d16-checkout-3949880-fixture-shapes/summary.json) ·
   [既有行为夹具](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 调用方已经核对选择入口、内层合流、消费位置及原始
   边赋值。作为后缀根的表达式在后缀内运行，其操作数最多跨到当前外层臂。
   后缀的全部事件必须仍由互不重叠的根覆盖，效果仍须按原顺序到达原出口。
   反例覆盖较窄作用域、少一个根、重复根、反向效果顺序和错误出口。
   [阶段测试及反例](../../../tests/unit/source/selection_sequence_coverage_test.cc) ·
   [真实记录推进](../../../artifacts/decompile/main-d16-checkout-linear-suffix-validation/record-verification.json)
4. **是否统一。** [后缀覆盖](../../../src/source/selection_arm_coverage.cc)
   沿用已有所有权区间、支配间隔和原始边。只有操作数确实跨出后缀时，才对
   当前根的所有权区间排序并执行路径校验。时间为 `O(r log r + n log r)`，
   临时存储为 `O(r)`，其中 `r` 是当前根数，`n` 是当前后缀访问的事件和块数。
   源码复验独立重放相同范围和成员引用。没有新增图、分析路线或图遍历索引。
   [真实记录的引用区间](../../../artifacts/decompile/main-d16-checkout-3949880-corridor-trace/real.log)

## 成员实参回退臂中的暂存构造（2026-12-06）

1. **是否共因。** `3973380` 的回退臂已提供原始入口、出口和唯一
   Phi 输入。初次发现仍要求它预先成为闭合的表达式，导致本可验证该臂
   的成员引用试探拿不到它。API 18/24 的 O0/O2 在实参含相同构造的
   四种形式上复现同一拒绝。
   [发现阶段](../../../artifacts/decompile/main-d16-checkout-3973380-discovery-trace/real.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-checkout-3973380-fixture-shapes/summary.json)
2. **还会在哪里发生。** 成员实参可以内联或捕获左值，也可以由导入
   绑定取得成员接收者。回退臂中的数组可包含多个条件元素，并由后续
   成员调用读取。仅有数组和仅有标量回退的对照保持原输出。分相路线
   由独立消费校验处理，本次验证覆盖普通图。
   [等价变体和对照](../../../tests/integration/later_literal_arguments.mjs)
3. **什么可以复用。** 构造臂必须有原来的唯一结果和精确入口、出口，
   实参必须解析到实际成员调用。发现阶段可保留该候选。试探仍需完成
   臂的原始事件、逻辑边、私有数组定义、操作数、效果和异常证明。
   夹具核对真假回退、空接收者、读取、原调用接收者、类型转换和原异常。
   [候选发布与复验](../../../artifacts/decompile/main-d16-checkout-3973380-late-arm-coverage/real.log)
4. **是否统一。** [选择发现](../../../src/source/logical_regions.cc)
   将候选交给现有的 `ConstructionArmTrial` 和 `Domain`。
   初始发现沿用原路径。待定引用或已有发布证明才可沿此边界继续，
   下游按同一份原始输入重放。没有新增图、存储或求解入口。
   [正式定向制品](../../../artifacts/decompile/main-d16-checkout-3973380-arm-final/verification.json)

## 字段已发布时的同级选择复验（2026-12-06）

1. **是否共因。** 方法 `3951649` 的原生字段区间包含两个可选
   选择和末尾调用。候选发现时外层选择提供作用域。外层最终以语句
   发布，复验把第一个在汇合后立即使用的选择当成独立区间，
   于是丢掉它与第二个选择共用的字段边界。SDK 的条件数组和对象字段
   内的条件数组都在 O0/O2 复现同一未消费事件。
   [构建与旧复验区间](../../../artifacts/decompile/main-d16-checkout-3938166-index-trace/trace.log) ·
   [独立变体](../../../artifacts/decompile/main-d16-checkout-enclosing-field-fixtures/summary.json)
2. **还会在哪里发生。** 两个选择可分别驱动链式调用的实参，整个
   链式调用才是原生字段的值。外层可以是条件数组、数组字段中的条件
   分支，或已保持为独立语句的控制结构。普通数组对照仍完整。
   本次验证覆盖普通图，分相的字段与选择由原有复验路径负责。
   [行为对照](../../../tests/integration/later_literal_arguments.mjs)
3. **什么可以复用。** 两个选择都必须已发布，后一个消费者必须属于
   已发布原生构造的实际字段。延迟提交的字面量仍使用自己独立的保存位置。
   共同求值根、原始操作数、唯一消费和效果区间继续单独核对。夹具用
   自定义 `Symbol.replace`、第二次成员查找及异常验证先后关系。
   [复验中的字段和操作数](../../../artifacts/decompile/main-d16-checkout-3938166-field-replay/trace.log)
4. **是否统一。** [选择索引与求值域](../../../src/source/logical_evaluation.cc)
   从已有字段索引和已发布计划重建同一归属，复用原有祖先查询和域验证。
   附加查找限于已经发布、外层选择留作语句、此前会被当作独立区间的
   候选。无需新的图、字段存储、独立求解或额外重试。
   [定向制品对照](../../../artifacts/decompile/main-d16-checkout-field-continuation-final/verification.json)

## 内层对象的独立构造区间（2026-12-06）

1. **是否共因。** 字面量计划已经证明分类页内层对象的私有定义，六个
   条件值也能分别证明。旧的分组把内层的四个定义归给包含 13 个定义的
   外层候选区间，越过内层最后一个定义后遇到另一个控制出口，整个原生字面量
   因此未获归属。SDK O0/O2 的三个变体在旧引擎上同样停在字面量分配的
   `kLiteralStagedStorage`。
   [原候选区间](../../../artifacts/decompile/main-d16-cate-object-route/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-cate-fixture-shapes/summary.json)
2. **还会在哪里发生。** 只要外层后来仍有无法被同一求值区间拥有的观察，
   原生内层定义就可能随外层被拒。定向变体覆盖后续捕获的条件值、数组
   展开及属性 setter。完整父子区间仍优先使用。独立内层在异常区域中与
   分相布局交互的形态未由本次修复验证。
   [行为夹具](../../../tests/integration/literal_selection_order.mjs) ·
   [相邻用例](../../../artifacts/decompile/main-d16-cate-independent-literal-final/ctest.log)
3. **什么可以复用。** 内层必须有既有的私有字面量计划与原生定义需求。
   从其首个条件值到原始末尾定义复核所有原始效果。不能跨过别的效果，
   也不能提前发布尚未完成的对象。夹具对照 spread 的 getter、抛出时
   后续操作是否执行、`__proto__` 的自身属性描述符及外层观察顺序。
   [完整真样本及位置映射](../../../artifacts/decompile/main-d16-cate-independent-literal-final/verification.json)
4. **是否统一。** [求值域](../../../src/source/logical_evaluation.cc)
   用同一字段区间校验父子组合与内层独立完成。失败的组合只在确有原生
   定义的内层首个条件值处尝试一次，用已有的选择索引和原始定义切片，
   不添加拓扑、图复制或独立求解。独立复验从已发布的消费位置恢复边界，
   不把仍为独立根的内层重新合入外层。

## 对象剩余解构中的条件默认值（2026-12-06）

1. **是否共因。** 方法 `3892247` 的剩余复制见到的是正常效果汇合，
   旧的单一效果前驱检查因此拒绝。SDK O0/O2 的首项和尾项默认值在同步
   及异步路线复现同一拒绝，无默认值的对照原已完整。
   [真样本首个拒绝](../../../artifacts/decompile/main-d16-cate-3892247-rest-order/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-object-rest-default-baseline/verification.json)
2. **还会在哪里发生。** 只要原始字段 Get 的 undefined 分支拥有额外效果，
   成员读取和回调都能在剩余复制之前形成同一类正常汇合。已验证有一个
   或两个默认值的形态。O0 可投影为条件表达式，未折叠成表达式的同步 O2
   可复用双方赋给同一目标的已验证控制分支。可被捕获或在异常处理器中
   观察到的写入仍须由现有语义覆盖。
   [两种源码控制形态](../../../artifacts/decompile/main-object-rest-o2-statements) ·
   [行为夹具](../../../tests/integration/object_rest_defaults.mjs)
3. **什么可以复用。** 相同的非空源对象、排除键和 Get 由统一证明复核。
   合并前只在严格 undefined 域求值默认表达式，保留臂只能读同一个私有
   字段值。由已验证的源码语句顺序证明可以把这些字段和复制合并为同一次
   解构。普通形态和条件形态都保留 Get、默认值和复制的相对顺序。另一个
   观察原始字段值的用途或可见的中间写入仍会阻止合并。
   [夹具结果](../../../artifacts/decompile/main-object-rest-isa-verified/ctest.log) ·
   [现有语料的对照](../../../artifacts/decompile/main-d16-object-rest-default-final/verification.json)
4. **是否统一。** [ObjectRestPlan](../../../src/source/object_rest_plan.cc)
   保留已有的源对象、排除键和非空证明。[源码形态验证](../../../src/source/object_rest_surface.cc)
   复用树的条件和异常对应关系，只在需要延后证明的函数上索引语句和私有
   字段用途。纯字面量排除键存入只供剩余复制读取的私有临时量，可以保留
   在原先的语句中。改动没有新增拓扑、图拷贝或可用性求解。
   [真样本五个字段的验证](../../../artifacts/decompile/main-d16-object-rest-surface-trace/record.log)

## 数组解构的常量默认值（2026-12-06）

1. **是否共因。** `3883000` 两个数组解构的第二步在检查 undefined 后
   装入字符串。旧版在 Step 回放读到该常量时停止，后续通用关闭证明把
   第二次推进拒绝为 `kLoop`。SDK O0/O2 的固定长度字符串默认值
   同样在旧版被拒，去掉默认值的夹具原本就能完整发布。
   [实际失败](../../../artifacts/decompile/main-d16-cate-3883000-step-trace/trace.log) ·
   [编译夹具基线](../../../artifacts/decompile/main-array-default-baseline)
2. **还会在哪里发生。** 该证明不依赖目标名称、默认值所在位置或指令
   布局。已覆盖字符串、整数、布尔值、有无 rest、绑定和不同程度的耗尽，
   并对照了异常和关闭顺序。两个默认元素的 O2 变体仍有一项独立缺口。
   首项结果只经寄存器间复制写入最终绑定，现有结果保留机制需要一个能
   接收合成 Step 值的保留定义，该变体仍被拒绝。
   [行为验证](../../../artifacts/decompile/main-d16-array-default-final/fixture.log) ·
   [寄存器复制变体](../../../artifacts/decompile/main-array-default-equivalents/double2.log)
3. **什么可以复用。** 可观察的 Step 事件和异常离开已按旧证明核对。
   合成 Step 发布一个值，正常的非 undefined 路径保留元素，所有 undefined
   路径交付相同的纯常量，原始未保留的写仍须通过退出活跃性检查。
   默认值调用会执行用户代码，反例仍拒绝。带 rest 的打印保留原有索引
   setter 行为，在已取得的元素上判断 undefined，耗尽时则直接使用默认值。
   [证明边界](array-patterns.md#optimized-iteratorstep-and-iteratorclose) ·
   [反例与行为夹具](../../../tests/integration/array_pattern_default.mjs)
4. **是否统一。** `StepReplay` 持有默认值的证明，经已有 `PatternSite`
   传到语义和源码投影。解析字符串沿用常量表，树校验复核值与对应的 Step。
   默认值由所属的解构步骤承载源码位置。拓扑、异常分派、关闭回放和
   退出活跃性均沿用原分析。没有新增图或求解入口。
   [Step 回放](../../../src/source/array_pattern_step.cc) ·
   [树的独立校验](../../../src/source/tree_operands.cc) ·
   [已发布制品对照](../../../artifacts/decompile/main-d16-array-default-final/verification.json)

## 购物车记录的快照与循环初始化式（2026-12-06）

1. **是否共因。** 实参恢复的第一处失败是普通快照的消费者从原比较变为
   逻辑左操作数后，原赋值表达式被撤回，调用的原效果游离于实参之外。
   打印阶段另有语法上下文遗漏，普通 `for` 的初始化式允许表达式，读取
   到未分组的 `in` 会产生不同的语法解释。独立 SDK 夹具复现打印错误。
   [快照候选证据](../../../artifacts/decompile/main-d16-3865394-snapshot-trace/trace.log) ·
   [旧版打印形态](../../../artifacts/decompile/main-d16-loop-grammar-fixtures/baseline.json)
2. **还会在哪里发生。** 只要后续判断或属性读取依赖初次保存，这类快照
   就可能进入任何已有逻辑左值的求值区间。定向实包测试覆盖比较、空值、
   接收者和回调。语法夹具覆盖逻辑两侧、条件备用臂、相等比较、取反，
   也覆盖允许裸 `in` 的条件主臂、调用实参和计算键。
   [实际调用检查](../../../tests/integration/taro_cart_record.mjs) ·
   [语法边界夹具](../../../tests/integration/loop_in_initializer.mjs)
3. **什么可以复用。** 保留快照前仍需证明第一次读取的精确位置、已初始化
   的后续读取和完整效果顺序。语法限制只持续到已分组或重新允许 `in` 的
   位置，既有分组规则继续起效。真实样本对照了发布位置和调用行为。
   [位置与产物](../../../artifacts/decompile/main-d16-taro-cart-final/verification.json)
4. **是否统一。** 快照候选和独立验证共用相同的消费者规则，未加入专用恢复
   路线。循环打印从现有操作数上下文消费语法参数，沿用位置记录和表达式
   优先级，未扫描生成文本或重新构图。
   [快照实现](../../../src/source/predicate_snapshots.cc) ·
   [语法实现](../../../src/source/tree_print_tokens.cc) ·
   [定向检查](../../../artifacts/decompile/main-d16-taro-cart-tests-final/status.json)

## 经外层条件传递的实参需求（2026-12-06）

1. **是否共因。** `3848322` 中内层条件的 Phi 同时供后续判断与保值边读取。
   这个条件被发现时，外层条件已经拥有通向字段的完整路径。直接实参索引
   看不到跨条件的需求，先前计算的需求也缺少新加入的条件。旧版拒绝独立
   编译的 O2 外层条件实参和嵌套字段变体。
   [真实记录与发现过程](../../../artifacts/decompile/main-d16-phase-call-3848322-discovery/trace.log) ·
   [编译变体](../../../artifacts/decompile/main-d16-phase-call-nested-fixtures/result.json)
2. **还会在哪里发生。** 可选读取和布尔短路可同时产生供判断与保值边读取的
   值。对照覆盖 async 直接实参、try 内嵌套对象、getter 替换已取得的成员、
   短路不读取另一臂和原异常的传播或捕获。本轮的正向复现采用 O2，未扩大
   O0 的其他拒绝条件。
   [行为对照](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 只有已覆盖原始 Phi 输入的条件才会增加需求依赖。
   必须从真实字段或实参沿这些依赖到达当前值。之后仍独立核对值所属范围、
   边复制、接收者、查找时机和异常。直接实参的已有可用路径也经过同一对照。
   [真实记录对照](../../../artifacts/decompile/main-d16-phase-call-final/verification.json)
4. **是否统一。** 同一需求分析拥有两类需求的传播。它逐批接入同一份图
   上发现的条件，不重建原始边索引。每个值在每类需求下最多出队一次，
   新增依赖若已满足需求则直接传播。诊断构建对照了增量标记与完整求解。
   [实现](../../../src/source/phased_selections.cc) ·
   [求解对照](../../../artifacts/decompile/main-d16-phase-demand-equivalence/comparison.json)

## 延迟求值中的外层成员调用（2026-12-06）

1. **是否共因。** `3853484` 的内层成员调用和外层对象实参都需要三个
   已发现的条件区间。完成阶段先处理内层，发布后这三个区间已不可供外层
   提议，外层成员无法保持在对象实参之前取得。独立编译的成员调用在对象
   字段和嵌套对象字段中都有同一项拒绝。
   [原归属与就绪顺序](../../../artifacts/decompile/main-d16-taro-3853484-field-readiness/trace.log) ·
   [编译变体](../../../artifacts/decompile/main-d16-call-enclosure-fixtures/result.json)
2. **还会在哪里发生。** 一层和多层字段都可能把同一条件的普通消费者
   和对象消费者连接到不同调用。直接嵌套调用用作护栏。O0/O2 变体验证了
   原接收者、成员替换、缺失值、计算键转换、其他字段和每个已执行事件的
   抛错顺序。更深层的调用依赖组合尚未逐一复验。
   [行为对照](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 普通路径与对象字段路径确实指向不同调用，且两项
   提议同时就绪时，优先尝试包含对象的调用。真实前置依赖仍必须先完成。
   外层照常复验整个实际区间，失败即回滚，内层仍有机会发布。
   [候选排序和验证](../../../src/source/logical_evaluation.cc) ·
   [真实记录对照](../../../artifacts/decompile/main-d16-taro-call-enclosure-final/verification.json)
4. **是否统一。** 初始阶段和完成阶段共用候选归属检查。完成阶段复用
   既有依赖索引及填充结束后的游标存储，没有新增控制图、求解或重试。
   完整区间、原成员查找和实际消费者仍由各自的既有检查验证。
   [定向检查](../../../artifacts/decompile/main-d16-call-enclosure-tests-final/status.json)

## 嵌套选择后的并行边复制（2026-12-06）

1. **是否共因。** `3867076` 的一条条件臂先跨过三段子选择，再通过唯一
   原边传递两个 Phi 值。旧版在看见子选择时就拒绝使用这条边的复制证书。
   独立编译的嵌套计算键用在直接和包装实参中，O0/O2 均复现跨区成员引用拒绝。
   [原臂跟踪](../../../artifacts/decompile/main-d16-taro-3867076-copy-arm-trace/trace.log) ·
   [编译变体](../../../artifacts/decompile/main-d16-taro-copy-suffix-fixtures/result.json)
2. **还会在哪里发生。** 条件计算键、短路和可选链可以同时产生保存值与
   谓词。行为对照覆盖缺失值、getter、键转换、替换已经取得的成员及原异常
   顺序。独立护栏覆盖原生可选链。未验证子区间具有多个出口的组合。
   [行为对照](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 子选择须有完整 Phi 覆盖，后续区间须包含该结果的
   实际单一读取，并覆盖从汇合点到原出口的完整有序事件。边复制仍按原
   调度执行，前置选择保留各自归属。
   [独立区间校验](../../../src/source/selection_arm_coverage.cc) ·
   [真实记录对照](../../../artifacts/decompile/main-d16-taro-copy-suffix-final/verification.json)
4. **是否统一。** 直接臂和带嵌套前缀的臂共用线性区间核验及现有并行复制
   调度。嵌套前缀沿用控制树的原归属，求值和源码流复验仍消费原操作与边。
   [定向检查](../../../artifacts/decompile/main-d16-copy-suffix-tests-final/status.json)

## 子对象构造的独立复验（2026-12-06）

1. **是否共因。** `3836644` 先将子对象分配到外层字段的 RHS；复验从
   新连通的走廊推出不同根对象，跳过了该分配。两种独立编译的 O2
   成员调用实参触发同一个已登记但未消费的义务。
   [分组跟踪](../../../artifacts/decompile/main-d16-taro-field-coverage-route/trace.log) ·
   [编译变体](../../../artifacts/decompile/main-d16-taro-field-coverage-levels)
2. **还会在哪里发生。** 外层字面量可含先前完成的成员调用，后续字段可以
   包含条件、可选链或引发读取的多层调用。对照覆盖顺序、副作用、异常、
   接收者和运行中替换 getter 已取得的函数。可选链护栏在 O0/O2 通过；
   显式保存变体 O0 仍停在更早的调用引用义务。
   [行为对照](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 复验已有真实父字段的 RHS 归属和原生构造发布事实。
   只有外层也发布了原生构造时，连通走廊才可用于复验合组。独立的子对象
   仍须在原消费者处重放完所有定义。
   [发布边界](../../../src/source/logical_evaluation.cc) ·
   [真实记录对照](../../../artifacts/decompile/main-d16-taro-child-construction-final/verification.json)
4. **是否统一。** 原对象分组索引读取既有发布事实，求值重放继续核对每个
   原事件和实际消费者。没有新增图、求解或索引。本轮没有扩展分相恢复。
   [定向检查](../../../artifacts/decompile/main-d16-child-construction-tests-final/status.json)

## 嵌套调用前已保存的对象（2026-12-06）

1. **是否共因。** 方法 `3851599` 的构造候选将更早完成的实参也列为待融合
   字面量。字段的顺序游标在不执行的较早定义上等待，导致真正的区间内字段
   未被识别。独立编译的直接调用和嵌套成员调用在 O0/O2 同样报跨区域引用，
   定向实验确认都是先前构造的存储值进入了字面量候选。
   [真实区间](../../../artifacts/decompile/main-d16-taro-nested-call-order/trace.log) ·
   [编译形态对照](../../../artifacts/decompile/main-d16-taro-retained-object-guard-shapes)
2. **还会在哪里发生。** 已保存的实参可以带条件属性或其他读取，随后进入同一
   接收者的调用、嵌套调用或对象字段。行为对照覆盖条件无值、抛错、写入
   顺序、替换已读的方法，以及对象键的原始顺序。护栏保留了调用内构造的
   求值顺序；分跨成员查找的对象写入在 O0/O2 都保持原拒绝。
   [行为夹具](../../../tests/integration/phased_literal_predicates.mjs) ·
   [定向结果](../../../artifacts/decompile/main-d16-taro-retained-object-tests-final/status.json)
3. **什么可以复用。** 原分配已具备可读存储；构造组内的原分配和定义都不落
   在成员查找到调用之间需要融合的位置。原区间仍计入其经过的事件。
   只有完整的组可保留；仍与当前区间交叠的构造由原有字段和区间校验处理。
   [区间内构造组](../../../src/source/logical_evaluation.cc) ·
   [真实记录和产物对照](../../../artifacts/decompile/main-d16-taro-retained-object-final/verification.json)
4. **是否统一。** 已有 Domain 拥有原块与操作边界。同一构造组枚举用于
   正常调用选择的候选和独立重放。前缀沿用区间已有的一字节块状态，
   对象分组沿用原字段归属与存储证明，无额外拓扑、支配求解或重试。
   这项规则用于普通控制流中经过选择区间的成员调用。
   [候选和重放](../../../src/source/logical_evaluation.cc)

## 构造臂中的并行边复制（2026-12-06）

1. **是否共因。** 方法 `3873877` 的原区间能覆盖包含三个子选择的构造臂。
   试排后，逐操作分类仍将两条按边执行的求值和一个随并行复制写入的兄弟
   Phi 视为未安排。算术实参和对象实参的独立编译变体在 O0/O2 同样拒绝
   成员引用，经同一个构造依赖检查恢复。
   [区间和待满足依赖](../../../artifacts/decompile/main-d16-taro-final-call-bad-deps/trace.log) ·
   [编译变体](../../../artifacts/decompile/main-d16-taro-final-call-levels)
2. **还会在哪里发生。** 一个选中臂可为后续算术、对象字段或条件测试保存
   多个值。夹具覆盖选中与未选中的路径、缺失值、访问时抛错、数值转换，
   以及在实参内替换已取得的成员。可选链护栏在修复前后都完整，旧有分相
   夹具仍通过。共享额外来边或只在一侧写兄弟绑定的覆盖没有在本轮扩展。
   [行为对照](../../../tests/integration/phased_literal_predicates.mjs) ·
   [定向结果](../../../artifacts/decompile/main-d16-taro-arm-copy-tests-final/status.json)
3. **什么可以复用。** 只使用已通过本臂有序区间的选择和两条原边的完整
   复制计划。原边的根仍保留原保存位置，兄弟绑定需要两个原出口都实际写入。
   位于本臂依赖范围之外的事实不能抵消未覆盖事件；重复的事件只计一次。
   独立源码流复验仍核对原边与复制结果。
   [构造依赖复用](../../../src/source/construction_dependencies.cc) ·
   [真实记录对照](../../../artifacts/decompile/main-d16-taro-arm-copy-final/verification.json)
4. **是否统一。** 现有选择负责完整的边复制，原实参区间负责求值顺序。
   构造依赖只在通常的逐操作分类仍有未满足项时查询这些已验证事实。
   使用短生命周期的待核对项和原边计划，没有增加拓扑、支配求解或重试。
   [试排和回滚](../../../src/source/logical_evaluation.cc) ·
   [原边重放](../../../src/source/tree_flow.cc)

## 普通条件的并行边复制（2026-12-06）

1. **是否共因。** `3863248` 中以工作 PC 293 和 327 为首的条件各自汇合，
   对应原边均包含两个复制目的地。普通条件发现因合流处有多个 Phi 而拒绝该臂，后续调用只能
   保留跨区成员快照。与分相路线共享的义务是先保存沿原边得到的值，再执行原
   并行复制。独立 O2 夹具复现了原成员引用拒绝。
   [原边与用途](../../../artifacts/decompile/main-d16-taro-third-edge-census/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-d16-normal-parallel-tests/normal_parallel_phi_reference_source_test-before/test.log)
2. **还会在哪里发生。** 普通条件、连续的空值测试及条件内 getter 可以同时
   产生判断和保存的值。行为对照覆盖空属性、短路、抛出和替换已取得的调用成员，
   两种优化级别的可选链护栏仍完整。显式保存夹具 O0 仍停在原成员引用拒绝，
   多条直接来边各自携带复制的共享臂仍需各自的语法所有权证明。
   [编译变体](../../../artifacts/decompile/main-d16-taro-normal-compiled-verified) ·
   [行为夹具](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 原调用尚缺 Reference，且并行复制中有一个可由谓词
   识别的结果。每个需要执行的保存必须对应原复制源，既有线性臂覆盖校验要
   核对全部事件。语法先执行这些保存，再执行完整的边复制；复制 RHS 中只
   可延后已经证明纯的常量叶。先构造语法节点不改变赋值执行点。
   [普通选择分析](../../../src/source/logical_regions.cc) ·
   [语法构造](../../../src/source/expression_forest.cc)
4. **是否统一。** 普通和分相都将同一份已验证边复制计划交给现有的
   `SelectionRegion::copy_arms`、绑定、语法与流校验。普通路线只在引用完成
   阶段提出候选，并在发布复验中重得相同选择；未被选为表达式的区域保留
   其原有语句。没有添加图或第二次求解。
   [既有发布与复验](../../../src/source/logical_evaluation.cc) ·
   [真实记录对照](../../../artifacts/decompile/main-d16-normal-parallel-final/verification.json)

## 谓词与并行边复制（2026-12-06）

1. **是否共因。** 真实方法在条件边同时产生谓词和被保留的成员值。旧来边
   候选从外部调用的直接实参选出合流值，漏掉先被后续谓词使用的结果。固定
   SDK 比较变体的 O0/O2 同样在保存读取后跨区保留成员调用的 Reference。
   [原始读与来边](../../../artifacts/decompile/main-d16-taro-phi-census-final/record.log) ·
   [基线夹具拒绝](../../../artifacts/decompile/main-d16-taro-predicate-copies-final/before-phased_literal_predicates-saved.log)
2. **还会在哪里发生。** 该义务适用于随后由字段及实参使用的条件值。比较和
   显式保存覆盖两类谓词组合；空接收者、空属性值和未选臂验证短路。逐个
   执行边上的 getter 指定异常，并在 getter 内替换已取得的调用成员。
   显式保存的 O0 降级仍有独立缺口，另有多个不同测试观察同一值的布局未扩展。
   [行为夹具](../../../tests/integration/phased_literal_predicates.mjs) ·
   [编译变体](../../../artifacts/decompile/main-d16-taro-normal-copy-compiled-final)
3. **什么可以复用。** 原边须有唯一可辨认的谓词结果，其他值仍属于同一并行
   复制。已保留的表达式根必须对应原计划中的实际复制源；顺序、可用性和
   异常快照照常由作用域及实参证明检查。其他独立读取不构成同一个谓词。
   [候选与调度](../../../src/source/phased_selections.cc) ·
   [定向行为与已输出制品](../../../artifacts/decompile/main-d16-taro-predicate-copies-final)
4. **是否统一。** 原分相选择分析借用同一表达式归属索引，一次记下每个候选
   值的谓词归属。现有选择复验和输出继续处理同一并行复制计划，保持路径、
   分支内的保存位置和每个实际复制源。构造器、挂起和独立作用域的兼容性
   依然由原发布义务决定，本次仅核对了分相字段和定向近邻。
   [真实记录对照](../../../artifacts/decompile/main-d16-taro-predicate-copies-final/verification.json)

## 字面量的条件臂与边复制（2026-12-06）

1. **是否共因。** `5741838` 的可选实参重试已为条件臂和外层对象复验求值，
   共享覆盖只承认暂存字段根，未承认已经验证的条件臂。固定 SDK 的对象、
   数组 O0/O2 均复现同一覆盖检查。真实方法还通过并行边复制读取已证明可
   重复的立即数，旧复制构造仍要求源码变量。
   [原始覆盖冲突](../../../artifacts/decompile/main-dynamic-5741512-nested-ownership/trace.log) ·
   [复制拒绝](../../../artifacts/decompile/main-dynamic-5741512-selected-arm-forest/trace.log) ·
   [基线变体](../../../artifacts/decompile/main-dynamic-5741512-compiled-variants)
2. **还会在哪里发生。** 内层选择、成员调用、普通对象属性和数组元素共享
   此覆盖检查。变体涵盖未选臂、前后效果、getter、原接收者和抛错；异常
   暂存、循环转移的复制也通过共同的 `CopyExpressions::Operand` 构造，
   其时间点继续由相应校验约束，本轮只定向确认了当前记录和普通合流。
   [编译夹具](../../../tests/integration/phase_argument_immediate.mjs)
3. **什么可以复用。** 复用要求组合已经独立验证该条件臂、原 Phi 来边仍属于
   已提交选择、覆盖事件和语法根属于同一字面量。边复制只使用现有证明接受的
   立即数。行为对照逐点在实际 getter、数值转换和调用抛错，核对未选臂未执行。
   [定向测试](../../../artifacts/decompile/main-dynamic-5741512-targeted-tests/ctest.log)
4. **是否统一。** `VerifyPhaseCompositions` 继续拥有组合覆盖，
   `RepeatedEvaluationOperand` 同时供操作数和边复制构造使用，值对应校验
   继续独立核对字面量。保留原始边和例外位置，复用现有成员与覆盖列。
   [组合校验](../../../src/source/phase_composition.cc) ·
   [边复制构造](../../../src/source/expression_copies.cc) ·
   [真实记录](../../../artifacts/decompile/main-receiver-snapshot-selected-arm-final/qwen/manifest.json)

## 普通调用包装的成员实参（2026-12-06）

1. **是否共因。** 成员引用的实参可以由另一个调用返回。旧字段候选把
   字面量的直接消费者当作唯一成员调用，导致已属于外层实参的构造无法参加
   原顺序证明。真实方法与 SDK O0/O2 编译的分相夹具均复现外层引用拒绝。
   [真实求值](../../../artifacts/decompile/main-d16-taro-component-call-trace/trace.log) ·
   [基线夹具](../../../artifacts/decompile/main-d16-taro-frozen-tests/staged_literal_receiver.log)
2. **还会在哪里发生。** 多层普通实参包装、嵌套对象、条件数组和把数组用作
   成员基值均能触发。测试覆盖一次和两次普通调用、条件两臂、getter、接收者
   以及单独观察原数组。非实参包装和当前记录后续 13 字段调用仍需各自验证。
   [编译夹具](../../../tests/integration/staged_literal_receiver.mjs) ·
   [后续调用](../../../artifacts/decompile/main-d16-taro-second-call-trace/trace.log)
3. **什么可以复用。** 字面量须有唯一源码消费，包装边须为已发布的精确
   eager 实参，子对象须在父对象分配成功后构造。条件、getter 和嵌套调用在
   原始端口执行，实参期间替换同名成员仍应调用先前读取的原成员。数组提前
   被另一个调用观察时仍需保留同一个数组实例。
   [定向行为](../../../artifacts/decompile/main-d16-taro-final/ctest.log)
4. **是否统一。** [字段候选](../../../src/source/literal_field_forest.cc)
   复用已发布 eager 归属和子字段 `UseId`。只有直接消费者无成员引用且有已
   发布上级时才缓存祖先查询，每条已访问的归属边只解析一次。
   [分相合成](../../../src/source/phase_composition.cc) 与
   [字面量校验](../../../src/source/phased_object_operands.cc) 沿用独立
   的可用性、顺序、异常及绑定检查。没有新增控制流图或跳转路径重放。

## 多个关闭处理器的词法绑定（2026-12-06）

1. **是否共因。** 一个方法内的多个 catch 可各自收到普通异常帧和
   关闭迭代器后的帧。只为一个处理器选代表时，另一个处理器仍能让
   声明绑定求解拒绝。样本有两处读取词法槽的处理器。API 18 O0/O2
   编译的两个独立循环也从同一阶段报告合流失败并省略方法。
   [真实帧事实](../../../artifacts/decompile/main-d16-shop-cart-frame-choices/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-d16-shop-cart-baseline-tests/terminal_close_frame.log)
2. **还会在哪里发生。** 不同迭代器、同一迭代器的多个关闭点和
   清理后再次进入循环均可能保留不同帧。真实样本含同一处理器多个
   关闭来源，夹具覆盖两个独立处理器、作用域内闭包与正常抛错。
   关闭失败后重复弹栈、重新捕获或写入的路径仍需运行时帧证明。
   [编译夹具](../../../tests/integration/terminal_close_frame.mjs) ·
   [循环重入观察](../../../artifacts/decompile/main-d16-shop-cart-publish-trace/trace.log)
3. **什么可以复用。** 附加来边必须来自已验证的关闭区域，具有原始
   边身份且进入拥有自身帧 Phi 的处理器。代表绑定仍验证整个方法的
   可达性。追加来边不继承单处理器的终止证明，输出仍要经过独立选择
   检查。编译夹具保留超出模块词法链的反例及其确切访问位置。
   [候选清单与测试](../../../artifacts/decompile/main-d16-shop-cart-tests/ctest.log) ·
   [真实记录制品](../../../artifacts/decompile/main-d16-shop-cart-final/parity.json)
4. **是否统一。** [关闭完成分析](../../../src/source/close_completion.cc)
   复用同一份区域、异常边和端口结果，至多按来边排序一次。只有单一
   代表绑定因合流失败时，[分相读取](../../../src/source/phased_method.cc)
   才用合并后的边再求解一次。没有重建拓扑或再次求解关闭协议。
   [发表时的独立帧选择](../../../src/source/close_frame_selection.cc) 保留原始
   异常边，仍负责证明每个实际读取所选的绑定。

## 枚举键在循环体内的比较（2026-12-06）

1. **是否共因。** `parseObject` 的枚举终止分支和循环体内的空值
   比较都从同一个推进结果导出。旧计划按值域识别出两项测试，却把两项都
   算作协议事件。SDK O0/O2 都复现用户分支和普通实参消费引起的
   `ForInError::kDone`。
   [旧版真实记录](../../../artifacts/decompile/main-d16-ordered-first/record/manifest.json) ·
   [旧版夹具](../../../artifacts/decompile/main-d16-util-for-in-evidence)
2. **还会在哪里发生。** 已绑定键的严格或非严格空值比较、布尔反转与
   嵌套运算，均可出现在循环体的普通分支和实参。夹具覆盖这些消费位置、
   空字符串键和原型链键。真实方法还验证了键转换和属性读取的先后。
   [编译夹具](../../../tests/integration/for_in_source_tests.mjs) ·
   [真实方法行为](../../../artifacts/decompile/main-d16-util-real-behavior/behavior.log)
3. **什么可以复用。** 结束判断的原始依赖必须符合协议。其他使用必须由
   成功绑定键的分支支配。非布尔终止谓词、用原始键直接结束循环以及绑定前
   读取原始结果仍由已有反例拒绝。空字符串键的普通布尔判断保留。
   [原始协议反例](../../../tests/unit/source/for_in_plan_test.cc) ·
   [定向测试](../../../artifacts/decompile/main-d16-util-release-validation/ctest.log)
4. **是否统一。** [枚举计划](../../../src/source/for_in_plan.cc) 复用
   同一份值域、规范值和支配关系。只沿已验证分支的 def-use 标记协议
   依赖，单个事实至多标记一次。求值和源码流按原有成员与键使用表独立
   验证。没有新增图、邻接、副本、求解或重试。
   [原始位置](../../../artifacts/decompile/main-d16-util-release-validation/positions.json) ·
   [制品对照](../../../artifacts/decompile/main-d16-util-release-validation/parity.json)

## 关闭保护范围中的不活跃异常表项（2026-12-06）

1. **是否共因。** `decodeRow` 的异常计划在同一保护范围内识别出活跃
   表项 2 和不活跃表项 5。关闭范围重叠使后者被错误地登记为需要保留的
   普通处理器。转发证明接到没有 Catch 绑定的记录，拒绝于对应性检查。
   原始边界单测也把纯指令保护范围登记成了处理器，更新断言后在旧版复现。
   [真实方法跟踪](../../../artifacts/decompile/main-d16-upcean-inactive-check/trace.log) ·
   [旧版边界测试](../../../artifacts/decompile/main-d16-upcean-validation/boundary-baseline.log)
2. **还会在哪里发生。** 任意已证明无派发的表项都可能与关闭范围重叠，
   包括保护区内无可抛指令、异常派发给另一条表项、共享处理器的非所有者。
   同一边界遍历可处理这些证据。单测验证无派发保护区，真实方法验证与活跃
   表项重叠的情况，共享处理器的不活跃证明由既有异常计划测试覆盖。
   [边界单测](../../../tests/unit/source/close_boundary_test.cc) ·
   [共享处理器测试](../../../tests/unit/source/inactive_exception_test.cc)
3. **什么可以复用。** 仅经原始异常计划证明不活跃的表项退出关闭范围归属。
   即使活跃表项与关闭代码重叠，也仍需证明端口、寄存器和派发；活跃用户
   处理器的反例保留拒绝。真实方法的提前返回、迭代器关闭、处理器继续循环
   和错误传播通过 Node 行为对照。该对照不执行原始 ABC。
   [行为与反例](../../../artifacts/decompile/main-d16-upcean-behavior/behavior.log) ·
   [定向测试](../../../artifacts/decompile/main-d16-upcean-validation/ctest.log)
4. **是否统一。** [关闭边界构建](../../../src/source/close_boundary.cc)
   直接消费 [异常计划](../../../src/source/exception_plan.cc) 的同一份
   不活跃事实。原始异常表继续参与独立校验，转发校验仍要求每个活跃处理器
   具备对应绑定。没有新增图、索引、求解或重试。
   [原始位置对应](../../../artifacts/decompile/main-d16-upcean-validation/positions.json) ·
   [制品对照](../../../artifacts/decompile/main-d16-upcean-validation/parity.json)

## 暂存字面量作为成员基值（2026-12-06）

1. **是否共因。** `j1` 的条件值已经由选区绑定给三条原始数组定义。
   但随后的普通成员读取只得到保留的数组值，表达式合成拿不到已经证明的
   完整构造区间，无法把先读取的外层成员与调用绑定。SDK O0/O2 在异常
   处理内的命名和计算成员读取都复现同一条跨区成员引用拒绝。
   [失败求值计划](../../../artifacts/decompile/main-d16-j1-final-evaluation/real.log) ·
   [旧版夹具](../../../artifacts/decompile/main-d16-j1-release-validation/baseline-variants.log)
2. **还会在哪里发生。** 已暂存的对象或数组只要作为普通成员基值被读取，
   就可能需要把已验证的构造区间交给外层运算或调用。行为对照包含计算键、
   普通对象属性、带副作用的 getter 与转换及可能抛错的内外层成员访问。
   其他挂起及隐式 `super` 接收者由各自的阶段和快照证明约束，本轮验证
   集中于普通同步成员读取。
   [编译与行为夹具](../../../tests/integration/staged_literal_receiver.mjs)
3. **什么可以复用。** 构造区间已经发布，成员基值有唯一源码读取时，
   合成可以消费该构造。与成员读取配对的 VM 接收者由原有成员身份检查
   判定，其他观察继续阻止合成。夹具让旁观者先观察并修改数组，确认最终
   调用读取的是同一个对象，getter 和外层调用均保持原有异常次序。
   [行为验证](../../../artifacts/decompile/main-d16-j1-release-validation/fixture.log)
4. **是否统一。** [暂存字面量索引](../../../src/source/phased_object_operands.cc)
   将基值和实参登记为同一种已证明区间，复用 `IsMemberReceiver`、
   原有效应顺序和异常检查。新位置使用同一式合成和独立复验，保留
   已发布方法的输出。没有新增图、构建入口、求解或重试。
   [制品对照](../../../artifacts/decompile/main-d16-j1-release-validation/parity.json) ·
   [原方法构建计数](../../../artifacts/decompile/main-d16-j1-effect-order-counts)

## 短路分支内的独立 catch 快照（2026-12-06）

1. **是否共因。** `ChatView` 方法 `11022350` 原 PC 822 的分支被
   绑定为赋值表达式，但 PC 828 接收者检查对应的异常快照仍单独输出。
   放置校验在分支应出现的位置先看到保存语句。PC 864 的后续短路分支
   带有同样的保存。PC 789 的可选属性读取有可承载快照的表达式，原有
   异常及条件语义允许该布局保留。
   [首次拒绝与异常边](../../../artifacts/decompile/main-chat-view-stage-origins/trace.log)
2. **还会在哪里发生。** 任何被绑定到值的语句分支或追加条件，只要其中
   一个 VM 边界只有源码锚点，其异常赋值就可能仍需原始语句位置。
   原记录验证两个延迟执行的 getter 分支和可选属性对照。
   独立编译的接收者、短路及原生迭代器夹具通过，尚无固定 SDK
   夹具复现原记录的无表达式暂存。
   [行为夹具](../../../tests/integration/chat_view_catch_selection.mjs) ·
   [定向测试](../../../artifacts/decompile/main-chat-view-catch-selection-validation/ctest.log)
3. **什么可以复用。** 有独立异常赋值且没有表达式承载的锚点保留普通
   语句控制。共享组以其实际表达式所有者为准，身份复制、已由协议消费
   的复制及经验证的正常结果保存沿用现有归属。选区内其余表达式接受原有
   所有权和异常处理校验。
   [原始位置与恢复制品](../../../artifacts/decompile/main-chat-view-catch-selection-validation/11020785)
4. **是否统一。** [分相选区控制绑定](../../../src/source/phased_selections.cc)
   在接入语句臂及追加条件时借用同一份原异常边、已排序复制表和最终保存
   结果。只在遇到可能承载独立保存的锚点时查询，复用异常边与保存计划，
   无额外图、索引、求解或重试。源码流继续独立核对原始执行次序。
   [修复前证据](../../../artifacts/decompile/main-chat-view-catch-selection-validation/baseline.log) ·
   [修复后证据](../../../artifacts/decompile/main-chat-view-catch-selection-validation/candidate.log)

## 原生 super 接收者的快照回归（2026-12-06）

1. **是否共因。** 真实样本和固定 SDK 的 O0/O2 构造器把新的快照赋值
   放在 `super` 的隐式接收者位置，结构核对拒绝。实际失效的是源码
   求值位置，原有初始化证明仍适用。
   [实样跟踪](../../../artifacts/decompile/main-receiver-snapshot-ownership-trace/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-receiver-snapshot-direct-super/fixture-baseline.log)
2. **还会在哪里发生。** 命名和计算成员读取以及写入都没有显式接收者，
   原生调用继续使用其成员引用。变体保留 setter 和 getter 的接收者，
   覆盖原型替换及抛错。初始化前的读取和键类型未知的 `super[key]`
   继续受各自的检查约束。
   [行为夹具](../../../tests/integration/initialized_receiver_argument.mjs) ·
   [拒绝对照](../../../artifacts/decompile/main-receiver-snapshot-super-negative)
3. **什么可以复用。** 快照只可迁入能执行该表达式的源码操作数。接收者
   的原独立保存仍由求值与原始值对应检查验证，计算键和 RHS 继续按各自
   的角色和次序规划。
   [求值形态](../../../src/source/evaluation_shape.cc) ·
   [定向结果](../../../artifacts/decompile/main-receiver-snapshot-direct-super/ctest.log)
4. **是否统一。** 普通和分相快照的候选、操作数重归属和复验共享该角色
   约束，原检查、控制流和原始接收者证明继续独立。普通成员及此前修复
   的接收者可选链保持已发布制品。本轮代表性实样为四条，语料全量复验待恢复。
   [快照规划](../../../src/source/predicate_snapshots.cc) ·
   [制品对照](../../../artifacts/decompile/main-receiver-snapshot-checked-parity/parity.json)

## 短路条件中的循环快照刷新（2026-12-06）

1. **是否共因。** 真实方法的 PC 15512 回边有已登记的刷新写入。短路条件
   的表达式布局在 Boolean 合流后丢失到达路径，独立的暂存核对因而接受
   了绕过写入的路径作为可能路径。两个 O2 夹具在旧版均到达同一失败检查。
   [原边跟踪](../../../artifacts/decompile/main-index-refresh-repeat-edge-provenance/trace.log) ·
   [夹具复现](../../../artifacts/decompile/main-index-refresh-repeat-parity/and-O2-traced.log)
2. **还会在哪里发生。** `&&` 和 `||` 共用短路条件布局，组合条件可以
   在首段或后段跳过循环体，也可以先更新随后由 catch 观察的值。本轮对照
   包括嵌套条件、多个判断和不同更新位置。`for…in` 复用同一快照边检查，
   现有枚举行为对照通过，尚无同一失败的独立枚举夹具。
   [行为夹具](../../../tests/integration/for_of_caught_iteration.mjs) ·
   [对照结果](../../../artifacts/decompile/main-index-refresh-repeat-parity/verification.json)
3. **什么可以复用。** 短路条件有一条原始分支边已被迭代步骤证明指定
   刷新写入时，整条条件链使用语句布局，写入先于原转移。没有该写入的
   分支继续使用现有的布局和校验。回归分别在判断、推进与循环体抛错，
   核对捕获对象身份与 catch 所见的值。
   [定向测试](../../../artifacts/decompile/main-index-refresh-conditional-repeat-verified/ctest-final.log)
4. **是否统一。** `PlaceLoopStepStages` 保留放置所有权，树构建消费原来
   的边计划。已有语句布局和边副本校验保持每条到达路径，暂存校验继续
   对照实际的每一个到达写入。没有增加构图、图复制或求解。
   [树构建](../../../src/source/function_tree.cc) ·
   [边校验](../../../src/source/tree_flow.cc) ·
   [暂存校验](../../../src/source/exception_stage_recovery.cc)

## 数组实参内的条件调用（2026-12-06）

1. **是否共因。** 真实方法及 O2 夹具的字段值由条件合流提供。进入内层条件前的
   成员读取和实参可能已归属于该调用，原分相选择忽略已验证的引用，或遇到提前
   标注的同一结果生产者时中止。两种情况下都丢失了外层选择。O0 变体还包含
   合流处的纯搬运，分相发现目前没有把它和原条件读取统一识别。
   [分支拒绝跟踪](../../../artifacts/decompile/main-common-config-arm-prefix/trace.log) ·
   [O0 对照](../../../artifacts/decompile/main-common-config-o0-copy-evidence/trace.log)
2. **还会在哪里发生。** 数组元素和对象字段都可以在条件分支中保存一个成员引用，
   再计算含可选链或类型转换的实参。O2 夹具覆盖两种字段及 `try/catch`，并对照
   getter 替换前后的实际调用与接收者。数组直线调用、单独可选链和把同一条件
   移出实参的对照保持已发布制品。其他保存式 O0 低阶形态仍待验证。
   [行为夹具](../../../tests/integration/literal_field_values.mjs) ·
   [制品对照](../../../artifacts/decompile/main-common-config-final-validation/verification.json)
3. **什么可以复用。** 原分支必须能够沿确切的实参消费点走到同一个调用结果，
   两条分支分别覆盖原始合流输入。成员查找、实参及调用的求值次序和捕获状态必须
   有原位置的证明。字段末尾的前缀可以转为同一字段的精确存储操作数，前面
   的前缀继续保持原次序。测试在每个可抛出点对照异常身份，在类型转换和 getter
   替换调用方法时核对读取次序和接收者。
   [引用跟踪](../../../artifacts/decompile/main-common-config-callee-plan/trace.log) ·
   [原始指令](../../../artifacts/decompile/main-common-config-raw/instructions.log)
4. **是否统一。** 发现和复验共用 `PhaseCallReference` 及原始消费点，字段迁移
   复用已登记的前缀、字段和成员列。最初的试验只增加选择导致字段还把它当作
   前缀复验。采纳时现在删去旧登记，字段和调用复验仍各自重放其顺序证明。
   内层引用复用既有遍历先于字段登记，只在字段求值计划发生变化时再处理
   新暴露的引用。没有新增拓扑或复制邻接表。
   [选择发现](../../../src/source/phased_selections.cc) ·
   [引用规划和复验](../../../src/source/phase_selection_operands.cc) ·
   [旧字段登记跟踪](../../../artifacts/decompile/main-common-config-field-replay-sites/trace.log)

## 先于可选实参的受守卫读取（2026-12-06）

1. **是否共因。** 调用前缀的早先实参只登记读取，遗漏了同一已证明配对中的
   原守卫。真实 ABC 在守卫处拒绝。普通调用和固定 SDK 的可选实参近邻已能由
   原组合路径证明，未在近邻复现同一个失败点。
   [原前缀跟踪](../../../artifacts/decompile/main-util-call-order-trace/trace.log) ·
   [既有调用对照](../../../tests/integration/guarded_calls.mjs)
2. **还会在哪里发生。** 后续条件、短路表达式和可选链都可能跨越一条较早实参的
   词法读取。配对证明独立支持纯寄存器搬运和基本块拆分。O0/O2 近邻覆盖早先
   与稍后读取、成员接收者、异步和捕获处理。受守卫的 Sendable 槽可消费同一
   配对类型，尚无触发此失败的实样。
   [配对证明](../../../src/analysis/guarded_reads.cc) ·
   [近邻对照](../../../artifacts/decompile/main-util-guarded-reference-parity/verification.json)
3. **什么可以复用。** 同一精确实参最多拥有一对读取和守卫。前缀仍必须到达守卫
   并核对原捕获处理和异常暂存。实样的对照检查 TDZ 先于可选属性读取，成员 getter
   先于 TDZ，实参期间替换成员时仍调用原函数并保持接收者。错误异常区域和伪造
   归属仍拒绝。
   [行为护栏](../../../tests/integration/util_checked_argument.mjs) ·
   [独立复验反例](../../../tests/unit/source/guarded_call_test.cc)
4. **是否统一。** 分相选择发现与复验均沿相同的调用前缀借用 `GuardedRead`，
   使用已有原始指令和实参位置登记。引用复验与表达式组合复验继续独立。
   一份组合如果覆盖此读取，也必须覆盖同一守卫。其他捕获读取仍使用其原组合或
   字段归属。
   [调用前缀](../../../src/source/phase_selection_operands.cc) ·
   [组合检查](../../../src/source/phase_composition.cc)

## 异步迭代步骤的异常暂存（2026-12-06）

1. **是否共因。** 真实方法与 SDK O0 空循环都在异常保存组中检查隐式 await
   的值。原检查把组的获取操作当成消费点，获取发生在值的成功恢复之前。
   [实样跟踪](../../../artifacts/decompile/main-index-refresh-availability-trace/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-index-refresh-native-await-fixtures/baseline-test.log)
2. **还会在哪里发生。** 任何在分相迭代步骤中共享异常状态的原生异步循环
   都可能触发。更新 catch 状态的回边保留它自身的保存点，循环体的显式
   await 继续使用原有表达式消费点。空循环 O2 仍有上游 await 区域识别缺口。
   [变体对照](../../../artifacts/decompile/main-index-refresh-native-await-fixtures/parity.json)
3. **什么可以复用。** 保存组的根必须是同一原生迭代器的获取，待检查的 await
   和值由该迭代器的已验证步骤给出。源流继续复核成功恢复、拒绝、异常
   暂存和接收者。对照覆盖 then getter、拒绝、结果对象属性访问及回边更新。
   [行为测试](../../../tests/integration/for_of_native_snapshot.mjs)
4. **是否统一。** 消费点来自原有原生迭代身份和次序证明，异常发射沿用已有
   支配关系及快照比对。这个分支只核对已验证的隐式步骤，真实记录的后续树
   恢复所有权另行复核。
   [异常发射](../../../src/source/exception_copy_emission.cc) ·
   [迭代身份](../../../src/source/for_of_identity.cc)

## Switch 分支内的可选成员调用（2026-12-06）

1. **是否共因。** 真实方法和 SDK O0/O2 样本的空值与调用路径均有共同的
   switch 退出。旧续接计划只把循环体作为语句入口，导致原始 guarded
   call 直接到达打印拒绝。已有循环路径使用同一退出证明。
   [原始语句跟踪](../../../artifacts/decompile/main-app-control-task-guarded-tree/trace.log) ·
   [O0/O2 对照](../../../artifacts/decompile/main-app-control-task-switch-parity-final/parity.json)
2. **还会在哪里发生。** 嵌套判断、拆分块和重排语句编号也可形成独立的空值
   路径。每个 switch 分支独立进入，分支之间的落入及不同退出属于反例。
   [树测试](../../../tests/unit/source/optional_continuation_test.cc)
3. **什么可以复用。** 守卫必须支配被覆盖的语句，空、未定义和其余路径的
   退出种类与目标须相同。复用原始取值和调用位置，测试验证接收者、实参
   求值、异常、非当前分支和源位置顺序。
   [行为测试](../../../tests/integration/loop_optional_calls.mjs) ·
   [测试记录](../../../artifacts/decompile/main-app-control-task-switch-tests/ctest.log)
4. **是否统一。** 循环体和 switch 分支使用同一个语句续接分析。分支以原
   词法体为独立入口，停止于分支边界；同一语句程序保留原始 break 目标。
   现有标签前向分析保留它的独立边界，循环对照制品保持逐字节一致。
   [语句程序](../../../src/source/statement_program.cc) ·
   [续接证明](../../../src/source/nullish_syntax.cc)

## 分相字面量中的已验证子项（2026-12-06）

1. **是否共因。** 多层对象、数组和两个独立可选字段组成实参。旧索引只登记
   待物化子对象，丢掉了已经绑定到对应字段的子对象。真实方法和 O0/O2
   组合夹具均因此放弃外层成员调用引用。
   [实样跟踪](../../../artifacts/decompile/main-kit-model-literal-child-route/trace.log) ·
   [旧版复现](../../../artifacts/decompile/main-kit-model-nested-child-tests/baseline.log)
2. **还会在哪里发生。** 任意层级均可混有已验证子项、待验证子项和已在实参外
   完成的值。测试涵盖两个兄弟分支的对象数组、await、嵌套调用及调用前语句。
   稀疏和 spread 数组近邻仍需其各自的边界检查。
   [行为夹具](../../../tests/integration/nested_literal_call_reference.mjs)
3. **什么可以复用。** 已验证子项必须在父分配之后开始，恰好用于同一个字段
   的唯一 RHS，证书终点与原始最后定义一致。逐效果抛错、异步拒绝、取得
   方法后替换属性及原始接收者都经过调用对照。
   [运行结果](../../../artifacts/decompile/main-kit-model-nested-child-tests/ctest.log)
4. **是否统一。** 字面量字段归属复用现有子项、字段和原始效果顺序索引，
   父证书继续复核每层分配、消费与异常目标。比较原先已完整的 72 份制品时
   源码和位置映射保持逐字节一致。
   [字段归属](../../../src/source/literal_field_forest.cc) ·
   [对照](../../../artifacts/decompile/main-kit-model-nested-child-tests/parity.json)

## 对象剩余解构中的私有存储（2026-12-06）

1. **是否共因。** 剩余复制之前的最后一次效果是局部词法槽写入，旧版
   直接将该事件当成对应的属性 Get，触发没有位置的求值拒绝。同步及
   分相 O0/O2 上都复现，分相随后还会尝试把排除键内联到复制。
   [实样旧追踪](../../../artifacts/decompile/main-kit-model-object-rest-trace/trace.log) ·
   [旧夹具](../../../artifacts/decompile/main-kit-model-private-rest-tests/baseline.log)
2. **还会在哪里发生。** 捕获默认参数、多个字段以及 await 之前的局部写入
   都可能在同一段解构中出现。循环中存活的捕获可能来自较早执行，该情形
   需要额外的激活证明。
   [等价形态](../../../tests/integration/isa_object_rest.mjs)
3. **什么可以复用。** 延后的写入须是无异常的本地已分配槽，成功复制先于
   所有原始读和捕获。每一段前后效果必须精确相接，提前复制期间不能有本地
   catch 或观察旧槽的回调。正例比较默认值、getter、符号键及抛错顺序；反例
   在复制期间通过已逃逸闭包读取原值。
   [定向结果](../../../artifacts/decompile/main-kit-model-private-rest-rechecked/ctest.log)
4. **是否统一。** 剩余解构的普通和分相证明共用槽观察边界，延用原始
   效果顺序和支配树，并由求值验证器独立复算。分相求值消费已认证的目标
   和物化输入规则，打印继续复用早先的对象剩余表面。
   [求值证明](../../../src/source/object_rest_plan.cc) ·
   [分相求值](../../../src/source/phase_corridor.cc) ·
   [制品对照](../../../artifacts/decompile/main-kit-model-private-rest-parity/verification.json)

## 后续成员读取前完成的分相选区（2026-12-06）

1. **是否共因。** `AbilityRouter` 早一次调用在旧的独立选区规划中得到
   证明，启用实参祖先后，归属索引把这一组识别为后续选区的子组。
   解除父关系时没有继续验证子组。SDK O2 的直接与计算成员调用，
   以及接普通函数的近邻，在相同的第一个调用处拒绝。
   [原样本追踪](../../../artifacts/decompile/main-ability-router-enclosing-owner/trace.log) ·
   [目录内的旧版夹具](../../../artifacts/decompile/main-ability-router-continuation-replay)
2. **还会在哪里发生。** 已完成的执行可跨普通边、恢复边并进入后续成员
   或无接收者调用。组合夹具的 O0 已通过原调用仍在后续检查拒绝。
   [独立夹具](../../../tests/integration/phased_predicate_reference.mjs)
3. **什么可以复用。** 合并值的原绑定和本地执行根均须证明在后续 callee
   读取前可用。外层 callee 先读取、内层随后 await 的反例须保留读取顺序。
   行为测试覆盖可选值缺席、方法重新赋值、接收者、逐效果同步抛错及 await
   拒绝。简化形态的 48 份八 worker 制品字节一致。
   [运行结果](../../../artifacts/decompile/main-ability-router-independent-tests/ctest.log)
4. **是否统一。** 两个解除父关系的边界复用分相效果顺序的成功完成事实，
   独立组沿用现有前缀、catch、选区归属与发布复验。没有新增图与求解。
   [选区归属与完成顺序](../../../src/source/phase_selection_operands.cc)

## 成员读取之前完成的对象参数（2026-12-06）

1. **是否共因。** 调用区间原先从实参的唯一消费关系推得对象归属，
   `PhotoDetailPage` 的普通路线方法因把早已完成的对象也算进区间而拒绝，
   六次字段定义已对应，只有两个对象在区间内消费。独立 O0/O2 普通、嵌套
   及多个前置对象夹具均复现相同成员引用拒绝。
   [实包区间](../../../artifacts/decompile/main-photo-detail-normal-object-count/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-photo-detail-prior-literal-replay)
2. **还会在哪里发生。** 嵌套或兄弟对象可分别在调用前完成。前置属性
   内的可选链及跨块中的独立效果也仍按原顺序求值。分相路线用独立的
   Commit 证明，本次仅验证普通路线。
   [夹具与行为测试](../../../tests/integration/nested_literal_call_reference.mjs)
3. **什么可以复用。** 保留原绑定的对象组中，每条已有字面量证明的定义
   都须在原始成员读取前完成。反例中虽然字段值已算出，定义仍在成员读取
   之后。测试断言该效果仍在原位置，并复验成员读取后更换方法、原接收者
   和每个效果的抛出路径。
   [定向结果](../../../artifacts/decompile/main-photo-detail-retained-object-final-tests/ctest.log)
4. **是否统一。** 引用归属索引和独立复验共用同一截断规则。顺序查询
   复用该索引中已有的调用完成顺序对象，同块取原顺序，跨块按需查同一张
   支配树。其余对象仍经原区间验证，保留的对象分配与私有定义由已有字面量
   证明负责。对照中原来已完整的 48 份八 worker 制品逐字节一致。
   [区间归属实现](../../../src/source/logical_evaluation.cc) ·
   [完成顺序查询](../../../src/source/reference_arguments.h)

## 短路条件中的成员调用实参（2026-12-06）

1. **是否共因。** 外层短路条件的下一项测试要执行带可选实参的方法。
   可选实参属于内层预测，其前面的成员读取属于下一项测试的调用。
   旧发现要求测试之前的事件都能从已有谓词归属索引直接追到相应分支，
   因此丢失独立保留的成员引用。原样本与 O2 独立编译夹具均拒绝外层调用。
   [实包追踪](../../../artifacts/decompile/main-photo-detail-prefix-callee/trace.log) ·
   [旧夹具](../../../artifacts/decompile/main-photo-detail-predicate-reference-baseline/harness.log)
2. **还会在哪里发生。** 在短路决定与三元实参组合中，较早实参、副作用
   和较晚的嵌套成员调用都可能跨可选实参。同步和异步的 O2 已验证。
   O0 和两层可选实参的近邻仍有独立拒绝。普通路线的对象参数也可使同一
   最终签名拒绝，其对象消费义务另查。
   [编译近邻](../../../artifacts/decompile/main-photo-detail-operand-fixtures-proposed)
3. **什么可以复用。** 可选实参的唯一消费者须属于实际后续谓词，并能从
   原调用取得确切成员引用。测试在读取后替换方法，复验旧引用、真实
   接收者、短路、空值及两次调用与 catch 的顺序。
   [行为测试](../../../tests/integration/phased_predicate_reference.mjs)
4. **是否统一。** 条件发现复用原谓词消费者和 `MemberProperty`。
   相同的所有权与区间检查处理同步和跨 await 的形态。选区组沿用
   原有的调用、作用域及异常依赖验证。两类近邻与上一条已验证记录的
   字节对照保持一致。
   [谓词归属](../../../src/source/phased_selections.cc) ·
   [发布与依赖闭合](../../../src/source/phase_selection_operands.cc)

## 转抛时的迭代器关闭状态（2026-12-06）

1. **是否共因。** 同一个物理转抛的关闭位在较早的 catch 合流。旧
   端口只选择转抛到关闭处理器这一条边上的操作数。真实方法在 PC 4583
   的输入能证明已关闭，同一较早处理器也有多条输入取 false。旧源码
   验证按整个处理器共享的目的地强制再次关闭。
   [原始 SSA](../../../artifacts/decompile/main-journal-activity-closed-guard-trace/trace.log) ·
   [旧源码异常目的地](../../../artifacts/decompile/main-journal-activity-terminal-exits/trace.log)
2. **还会在哪里发生。** 提前返回与退出、普通异常和关闭后的清理可以
   共同进入转抛。O0/O2 夹具核对有两条转抛输出的同一异常分组。临时近邻
   还覆盖拷贝、双层转抛和嵌套迭代器的端口发现。含用户调用的处理器
   保留原语义，条件之间相互依赖的多个关闭位以及树覆盖仍需单独证明。
   [固定夹具](../../../tests/fixtures/isa/completion_ports/relay_closed_gate.js) ·
   [近邻端口证据](../../../artifacts/decompile/main-journal-activity-relay-gate-variants)
3. **什么可以复用。** 关闭守卫必须使用可核对到较早 catch 的 SSA 合流值，
   且来边被证明为 true。原异常负载、处理器归属和所有转抛目的地须独立一致。
   候选在多出口夹具的端口阶段通过，伪造较早的处理器或把其他来边标为
   已关闭均被独立复验拒绝。实际记录仍有跨到 `GlobalEnv` 的绑定缺口。
   [端口复验](../../../tests/unit/source/completion_ports_test.cc) ·
   [剩余缺口](../../../artifacts/decompile/main-journal-activity-relay-frame-final/record/manifest.json)
4. **是否统一。** 关闭入口分析借用原 SSA 的操作数和已有布尔真值证明，
   每个被查询的合流值只枚举一次来边。端口继续共用同一套关闭状态和
   后续状态，条件状态只在存在透明处理器时创建。已有投影与边索引均被
   继续使用。源码验证检查原始异常边及最终动作的实际目的地，复制覆盖
   保持由普通关闭根证明。
   [关闭入口](../../../src/source/close_entries.cc) ·
   [端口](../../../src/source/completion_ports.cc) ·
   [转抛核对](../../../src/source/protocol_forwarding_recovery.cc)

## catch 的代表词法环境（2026-12-06）

1. **是否共因。** 一个 catch 可接到不同词法深度的真实异常边。
   当它弹出一帧后重抛给也能独立到达的处理器，按较浅一侧建立的
   单一源码绑定可能在下游合流拒绝。真实记录和手写 ISA 单测都
   对照了两个代表方向。
   [原始帧入口](../../../artifacts/decompile/main-journal-activity-list-frame-trace/trace.log) ·
   [单测](../../../tests/unit/analysis/phased_environment_test.cc)
2. **还会在哪里发生。** 嵌套处理器、清理后重抛和分配成功后改变环境
   都可能产生这种合流。相同深度但不同声明、备用路径发生写入或闭包
   创建的情形仍需原有的独立证明。
3. **什么可以复用。** 两侧来自原始 catch SSA 的同一分组。只有旧
   源码绑定投影给出合流拒绝时才尝试另一侧。新的代表路径需要完整
   求解，备用路径上的每个读点仍需解析到实际声明与初始化位置。测试
   核对同一外层读点分别来自本调用的局部环境和入口捕获环境。
   [代表路径和读取核对](../../../src/source/phased_method.cc)
4. **是否统一。** 使用同一个环境求解器、原图的后继序号和原有读点
   转发验证。每种代表方向只有屏蔽边不同，环境求解和需求遍历共用
   同一个借用视图。只有真实拒绝可触发一次替代求解。迭代器关闭与
   原异常路径接续仍由独立阶段核对。
   [分相边视图](../../../src/analysis/phase_environment.h) ·
   [原有求解器](../../../src/analysis/environment_flow.cc)

## 条件臂内调用的实参（2026-12-06）

1. **是否共因。** 实参使用一个分相条件臂的结果。臂内的调用先取
   可调用值，再求一个可选实参。候选发现已知该读取属于可选实参
   完成后执行的谓词，却只接纳属于内部可选链自身的前缀。随后，
   子谓词的前缀验证也只接纳连续的隐式动作或先于外层引用的存值。
   [前缀追踪](../../../artifacts/decompile/main-journal-details-arm-owner/trace.log) ·
   [子谓词追踪](../../../artifacts/decompile/main-journal-details-child-events/trace.log)
2. **还会在哪里发生。** 条件臂、短路测试和嵌套调用都可能先取得
   可调用值，再执行它的条件实参。SDK O2 的独立夹具复现此组合。
   O0 候选的更早拒绝仍待处理。有独立观察、非原调用、不同 catch
   或原接收者改变的情况仍需分别证明。
   [独立编译复现](../../../artifacts/decompile/main-journal-details-reference-behavior/baseline.log) ·
   [O0/O2 近邻](../../../artifacts/decompile/main-journal-details-child-reference-fixtures)
3. **什么可以复用。** 前缀所有者必须是实际后续谓词，选区须到达
   它的消费点。子谓词只借用已有的引用区间，按原顺序验证读取和实
   参，调用 Commit 须覆盖谓词入口。夹具记录接收者、外层取值后被
   替换、内层取值与实参读取的次序，以及逐点抛出后的 catch。
   [行为对照](../../../tests/integration/phased_predicate_reference.mjs)
4. **是否统一。** 两种谓词前缀用同一个引用区间检查。分组闭合只
   接纳已有的引用组及真实调用，继续执行独立的效果、异常和作用域
   校验。候选和复验复用原图、前缀归属和调用索引。
   [候选发现](../../../src/source/phased_selections.cc) ·
   [引用核对](../../../src/source/phase_selection_operands.cc)

## 活跃事实的分块存储与发布（2026-12-06）

1. **是否共因。** 长方法的打印变量规划与表达式对照都使用同一个
   活跃事实容器。ECharts 的一个投影有 70,457 个点、6,104 个绑定
   和 10,804,255 条活跃事实。树节点、整张位表和逐事实重复的点
   编号曾在求解与发布之间增加同时占用。
   [活跃事实计数](../../../artifacts/decompile/main-echarts-packed-stage-trace/trace.log)
2. **还会在哪里发生。** 大控制区域内同时活跃的绑定多时，普通和
   分相方法都可能构造宽表。用例覆盖稠密块与稀疏块共存、空行、采样
   边界、超出压缩位宽及开放绑定编号。位置的临时保留沿用脚本打印
   路线已使用的生命周期。
   [表示和求解对照](../../../tests/unit/source/recovery_flow_test.cc) ·
   [打印位置](../../../src/source/tree_printer.cc)
3. **什么可以复用。** 每个点区间在其稀疏存储已达到位表大小时转
   为位表。发布按既有顺序交出精确的点和绑定，释放交出的区间。
   根据实际编号范围和存储大小选择字段编码或窄绑定行，超出范围
   时保留完整编号。行采样只定位编号，作用域和异常传递仍走原求解。
   常量查询密集时用位表标出本次选择的原事实，词法和可达性条件不变。
   [分块容器](../../../src/source/live_bindings.h) ·
   [发布表示](../../../src/source/flow_liveness.h) ·
   [常量查询](../../../src/source/flow_constants.cc)
4. **是否统一。** 活跃分析仍由同一个求解器发布，读取
   覆盖、到达定义、值查询与类型查询读取同一份结果。没有新增拓扑
   或重新求解。CommonJS 的文本发布按原顺序做全部检查，关闭的
   打印作用域可释放内部位置；记录的外部位置制品由原路径提供。
   [定义查询](../../../src/source/flow_definitions.cc) ·
   [CommonJS 发布](../../../src/source/commonjs_tree.cc)

## 打印求值的存储压缩（2026-12-06）

1. **是否共因。** ECharts 家族构建已通过，进程峰值在打印方法
   `5505537` 时从约 885 MB 升到 1.55 GB。变量规划中的主要峰值
   出现在常量和复制两次传播。两者此前都为各自的活跃点和值对
   保存依赖，且会尝试始终无法产生该类值的绑定。
   [分阶段记录](../../../artifacts/decompile/main-echarts-variable-plan-memory/trace.log) ·
   [传播阶段](../../../artifacts/decompile/main-echarts-binding-pass-memory/trace.log)
2. **还会在哪里发生。** 控制流长、同时活跃的临时值多的源码都会
   放大该乘积，与 CommonJS 包装或样本名无关。已有穷举测试覆盖重复
   分支、环、异常完成、不同顺序排列以及无已知初始值的环。
   [独立预期与规模测试](../../../tests/unit/source/recovery_flow_test.cc)
3. **什么可以复用。** 常量只合并惟一可达入边上保持同一绑定、
   且前驱没有该绑定定义的节点。复制必须在每条原始边上核对源
   与目标的生命周期、源写入和用户调用。稀疏集合只有在占用足以
   覆盖位表时才转化，已有事实仍按原来的顺序发布。
   [常量等式](../../../src/source/flow_constants.cc) ·
   [复制传递](../../../src/source/flow_copies.cc) ·
   [活跃集合](../../../src/source/live_bindings.h)
4. **是否统一。** 两种求解共用原 `RecoveryFlow` 的边、作用域
   传递和点绑定索引，各自保留值语义。CommonJS 打印仍借用已验
   的原始对应，已完成的家族和位置检查无需重复构造。单条峰值已
   降低，打印仍未达到 1 GB，需继续核对同时存活的求解数据。
   [候选峰值](../../../artifacts/decompile/main-echarts-sparse-values-packed/export.log)

## 实参前缀的快照归属（2026-12-06）

1. **是否共因。** 前缀保存了 PC 79 的数值转换，独立的首次读值
   优化仍从普通根提出快照，重写后与实参前缀归属冲突。命名和计算
   属性后缀自增在 O0/O2 都复现此顺序拒绝。
   [拒绝点](../../../artifacts/decompile/main-echarts-5574470-evaluation-trace/trace.log) ·
   [编译基线](../../../artifacts/decompile/main-echarts-snapshot-ownership-fixtures/results.log)
2. **还会在哪里发生。** 原始值被前缀和后续实参共同使用时，首次
   读取的快照和单次使用的重安排依赖同一归属。夹具覆盖条件臂、
   调用后观察、相邻实参、前置自增和先独立保存的近邻。
   [行为夹具](../../../tests/integration/argument_snapshot_owner.mjs)
3. **什么可以复用。** `ArgumentPrefixes` 已拥有实际求值根，
   树流会核对对应的存值和后续读取。原始计算键的两次转换、一次
   数值转换和同一成员调用的接收者仍须精确匹配。夹具用两次返回
   不同键、Proxy 拒绝写入及可抛数值转换检查这些区别。
   [行为对照](../../../artifacts/decompile/main-echarts-snapshot-ownership-proof/candidate.log)
4. **是否统一。** 快照提议、重安排与独立检查共用原有的前缀归属
   查询；没有为数值转换添加专门的匹配规则或建立新图。
   [快照计划](../../../src/source/predicate_snapshots.cc)

## CommonJS 已验证的子树输入释放（2026-12-06）

1. **是否共因。** CommonJS 的完整家族在提交成员树后仍保留所有原始
   输入，统一在末尾核对写入。跟踪显示读取准备峰值约 708 MB，
   同一输入在生成家族时超过 1 GB。已有增量写入检查能在原生输入仍有效
   时完成同样的义务并释放其所有者。
   [旧资源拒绝](../../../artifacts/decompile/main-echarts-conditional-arm-real/export.log) ·
   [增量路径轨迹](../../../artifacts/decompile/main-echarts-conditional-input-retirement/trace.log)
2. **还会在哪里发生。** 方法多、普通函数字节码体大，且子树能在
   前序遍历中陆续关闭的其他 CommonJS 家族可复用。O0/O2 夹具检验
   捕获写入跨两个子树的可观察状态、异常路径和包装器调用。
   [行为夹具](../../../tests/integration/commonjs.mjs)
3. **什么可以复用。** 仅为完整 CommonJS 家族启用已支持的增量路径。
   子调用仍可能读父输入，因此必须等子树关闭并通过屏障核对。现有
   退休策略继续保留分相输入与带默认值证明的输入。
   [同输入制品对照](../../../artifacts/decompile/main-commonjs-retirement-matched/parity.json)
4. **是否统一。** `FamilyWriteCheck` 仍是写入义务所有者；
   `RetirePrivateInput` 保留诊断和家族配对所需的原始方法身份。
   采用已有增量流程，保留独立的家族包围和覆盖核对。
   [家族流水线](../../../src/source/family_tree.cc) ·
   [写入复验](../../../src/source/family_writes.cc)

## 条件实参中的闭包写入（2026-12-06）

1. **是否共因。** 备用臂已经拥有原始 SSA 合流输入，旧臂覆盖只识别
   产生且丢弃结果的表达式根。闭包写入在字节码上没有结果，因此选区
   丢失，成员读取保持跨区快照。真实方法和去掉对象构建、只保留一个
   短路判断的 O0/O2 近邻均拒绝，去掉写入后保持完整。
   [编译基线](../../../artifacts/decompile/main-echarts-conditional-member-fixtures/results.log) ·
   [首个拒绝点](../../../artifacts/decompile/main-echarts-cond-lexical-trace/trace.log)
2. **还会在哪里发生。** 同一模型覆盖 `&&`、`||`、空值合并、条件
   表达式、嵌套短路及普通属性赋值。保留分支和工厂分支分别对照
   getter、原接收者和抛错位置。把写入提前是反例，保留臂观察到的
   闭包值随之改变。
   [夹具和反例](../../../tests/integration/selected_argument_write.mjs)
3. **什么可以复用。** 普通绑定赋值必须有已核对的词法槽，当次写入
   不承担声明。单臂覆盖检查每个原始事件、原出口与合流输入。
   跨异常处理器或缺少可打印存储的臂仍需自己的对应证明。
   [行为对照](../../../artifacts/decompile/main-echarts-conditional-arm-behavior/candidate.log)
4. **是否统一。** 选区与赋值结果计划共用 `IsLexicalAssignment`；
   源码生成和树流继续消费已有臂前缀。发现阶段已经证实完整臂事件序列
   时，成员引用复用该结果；它仍独立核对整体实参和调用顺序。未增加
   复制图、求解入口或重试。
   [选择发现](../../../src/source/logical_regions.cc) ·
   [赋值前提](../../../src/source/assignment_values.cc)

## 成员调用实参中的写入和存值（2026-12-06）

1. **是否共因。** 原始成员读取必须先于实参内的写入和工厂调用。普通
   顺序计划只能吸收结果被丢弃的表达式根，因此成员读取仍是独立快照，
   源码无法用成员引用执行此调用。真实方法及 O0/O2 的直接实参、读取
   外部对象后写入和嵌套工厂调用均在 `kNotInline > kEffectSnapshot`
   拒绝。
   [真实方法](../../../artifacts/decompile/main-echarts-array-nested-save-final/record/manifest.json) ·
   [编译夹具基线](../../../artifacts/decompile/main-echarts-linear-call-prefix-fixtures)
2. **还会在哪里发生。** 命名或动态键写入、普通调用或成员调用的嵌套、
   实参求值期间出现 getter、继承 setter 和 Proxy 的场景共用这一义务。
   夹具保留多个实参和调用后还读取保存值的路径，另有写入先于成员读取的
   反例。后续实参的存值还需证明左侧实参已经取得所需输入，分相路径仍
   需要各自的异常处理证明。
   [夹具和反例](../../../tests/integration/linear_member_argument.mjs)
3. **什么可以复用。** 原始成员读取、首个实参的前缀和调用必须处于
   同一条已证明的执行走廊。已有事件时钟必须连续覆盖写入和存值。
   写入保留普通 `[[Set]]`，因此不会跳过继承 setter 或重排计算键；
   两个写入来源和键转换抛错都由对照核对。前向复验检查每个原始事件
   和同一走廊内的快照先定义后使用。
   [行为证据](../../../artifacts/decompile/main-echarts-linear-member-proof/candidate.log)
4. **是否统一。** 普通调度把已有的 `ArgumentPrefixes` 和后缀终点
   索引延伸到前缀写入与保留的值。对象字段和实参共用原始位置的存值
   表达式。树流通过已有的原始结果定义表核对每次保存，操作数复验
   消费同一结果。没有新增拓扑、求解或重试。
   [调度](../../../src/source/evaluation_plan.cc) ·
   [独立复验](../../../src/source/evaluation_verify.cc) ·
   [树流](../../../src/source/tree_flow.cc)

## 数组读取嵌套表达式保存的值（2026-12-06）

1. **是否共因。** 数组最后定义处经过既有私有存储和生命周期证明。旧版用
   快照的直接消费者判断可用性，遗漏了在闭包写入里的自增表达式已经保存的值。
   O0/O2 的相同闭包自增在回退前都拒绝同一投影义务。
   [真实方法位置](../../../artifacts/decompile/main-echarts-array-postfix-trace/trace.log) ·
   [SDK 基线](../../../artifacts/decompile/main-echarts-array-snapshot-verification/baseline.log)
2. **还会在哪里发生。** 数组随即被读取或交给用户代码时可以复用同一证明。
   自增成为中间元素时，之后的调用仍须在原位置并可抛错。前置自增走已有的新值
   路线。带本地处理器的数组仍需证明原异常归属。
   [夹具](../../../tests/integration/retained_literal_snapshot.mjs)
3. **什么可以复用。** 快照的首次观测属于独立根，该根在最终定义前成功执行。
   其他聚合投影、字段前缀、选区或成员更新的内部根不能用原位置代替其实际
   拥有者。两次闭包调用、可抛的数值转换和数组外部观察分别核对。
   [行为证据](../../../artifacts/decompile/main-echarts-array-snapshot-verification/candidate.log)
4. **是否统一。** 数组和对象继续共用 `IndexRetainedLiteralCommits`。
   遇到嵌套首次消费时复用已有根索引，并在同一次检查中供其余候选复用。
   此索引读取原求值计划，原支配、生命周期、操作数和异常校验各自保留。
   [共享实现](../../../src/source/logical_evaluation.cc)

## 分相短路值跨 Phi 转送（2026-12-06）

1. **是否共因。** `5505342/5505537` 的成员调用前缀在 PC 84956
   遇到未归属分支。PC 84993 的子选区已覆盖内层 Phi，惟一读取是
   通往另一 Phi 的正常边，旧分相发现检查要求两臂直接合到同一个 Phi。
   固定 SDK 的 O0 `try/catch` 和 async 降级复现同一拒绝。
   [拒绝轨迹](../../../artifacts/decompile/main-echarts-region-proof/trace.log) ·
   [独立夹具的两张 Phi](../../../artifacts/decompile/main-echarts-distinct-phi-trace/trace.log)
2. **还会在哪里发生。** 普通路线已经证明独立 Phi 的转送。分相夹具对照
   了 O0/O2、直接调用、捕获和 async。独立读取消费者仍需保留原先的绑定，
   夹具用一次可观察调用和额外读取覆盖。边上有其他并行赋值或路径有有效果
   操作时仍需相应的所有权证明。
   [等价和反例](../../../tests/integration/forwarded_selection_argument.mjs)
3. **什么可以复用。** 子选区必须覆盖它自己的全部输入。子 Phi 的惟一
   活跃读取必须是父 Phi 的真实边输入。通过原图验证独占的惰性路径、唯一
   正常出口和该边单独转送的值。getter 改写成员和 getter 抛错仍须保留
   原成员调用和两臂效果。真实方法跨过此检查，树阶段仍有后续阻塞。
   [恢复结果](../../../artifacts/decompile/main-echarts-forwarded-phi-verified/record/manifest.json)
4. **是否统一。** 分相选区沿用普通路线已有的 `SelectionRegion::forwarded`
   和两层真实 Phi 的源树复验。候选缓存惟一读值点与原图路径的证明，
   复用转送路线而不新增拓扑或求解。完整的分相实参证明仍单独验证
   求值顺序、条件分支、作用域和异常。
   [分相发现](../../../src/source/phased_selections.cc) ·
   [发布与复验](../../../src/source/phase_selection_operands.cc)

### 决策内的 Phi 边输入

1. PC 72822 已有 `kPhiInput` 证明。线性树构建消费这个计划，分相共享
   决策的路径却尝试将它作为语句根。当前真实记录已跨过该构建阶段。
2. 任何已经把值交给边的操作都可能出现在短路决策的条件路径。用 SDK O0/O2
   编译的共享条件、前置分支、结果赋值、附加条件与带调用的条件，其输出字节均
   保持一致。这些近邻没有复现相同的边输入布局。
3. 两处树构建都使用已校验的 `kPhiInput` 归属。决策路径仍原样验证异常
   区域、阶段保存和条件边赋值。表达式验证仍检查边输入的实际值与所有者。
4. 求值计划和边调度继续各自负责归属与执行，树构建只提供操作的源码位置。
   [原拒绝](../../../artifacts/decompile/main-echarts-forwarded-phi-verified/record/manifest.json) ·
   [近邻对照](../../../artifacts/decompile/main-echarts-decision-phi-compare/) ·
   [真实记录进展](../../../artifacts/decompile/main-echarts-edge-owned-decision-candidate/record/manifest.json)

## 保留计算属性的求值点（2026-12-06）

1. **是否共因。** `5460468/5460813` 的 `LiteralPlan` 已证明对象在
   初始化完成前保持私有。求值计划随后因没有可发布的构造而拒绝。O0/O2
   的闭包更新、先计算其他字段、循环和独立调用均复现该义务。数组已有
   `BuildRetainedLiteralCommits` 的原型，之前只处理稠密索引写入。
   [真实抛出位置](../../../artifacts/decompile/main-nested-reverse-literal-trace/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-nested-reverse-verified/baseline.log)
2. **还会在哪里发生。** 循环中的新对象、前置纯键的独立计算、最后写入命名
   属性都可复用。前面的动态键仍可触发用户代码，缓冲对象可能在分配时生成
   方法，带异常处理器的布局还要验证处理器入口状态。这三类保持明确的暂未
   覆盖边界。
   [夹具和反例](../../../tests/integration/retained_computed_literal.mjs)
3. **什么可以复用。** 对象必须是私有普通对象。属性只能执行自有数据属性
   定义，来到最终定义前必须已取得原操作数。原先在最终定义前转换的键必须
   可证明没有可观察的转换效果。旧的属性存储与 `RuntimeDefineField` 在该接收者上
   都建立可写、可枚举、可配置的自有属性。最终键仍在原计算和更新之后转换。
   回归覆盖两路异常先后、键转换次数、符号、继承 setter、同名覆盖和每轮对象
   身份。
   [运行时定义](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/stubs/runtime_stubs-inl.h) ·
   [行为证据](../../../artifacts/decompile/main-nested-reverse-verified/candidate.log)
4. **是否统一。** 复用字面量的私有存储、既有值流支配、保留值绑定、
   最终定义登记以及独立树校验。普通数据对象和数组都只在出现候选时运行
   此机制已有的支配校验，再用各自的分配与属性效果检查决定是否发布。
   没有新增拓扑、邻接表或求解入口。
   分相对象的候选保持原准入。
   [共享发布及复验](../../../src/source/logical_evaluation.cc)

## 数组剩余项写入闭包绑定（2026-12-06）

1. **是否共因。** `5342645/5344074` 的剩余项回边已通过，重放拒绝了两条
   耗尽路径共有的词法写入。关掉折叠后暴露的是同一迭代器的多个推进点，
   所以外层报告关闭循环未证明。SDK O0/O2 的捕获剩余项复现相同的重放失败。
   [首个失败事件](../../../artifacts/decompile/main-client-match-rest-events/trace.log) ·
   [O0 临时寄存器](../../../artifacts/decompile/main-client-match-O0-iteration-trace/trace.log)
2. **还会在哪里发生。** 剩余项前可有零个固定项、省略项或有值的固定项，
   闭包可以先创建也可以等结果生成，外层 `try/catch` 可以观察异常。全部
   这些形态的捕获剩余项在 O0/O2 完整恢复。成员属性形式的剩余项需要保留其
   独立引用及写入异常，未在同一路线放宽。
   [形态结果](../../../artifacts/decompile/main-client-match-final-candidate/verification.json)
3. **什么可以复用。** 共享重放必须证明正常耗尽后写入的是本次收集的数组，
   所有耗尽路线写入同一原始词法单元，漏掉的临时寄存器写入无法被观察。
   调整词法写入的输入使它读取另一个值后保持拒绝。早期捕获在收集中仍看到
   TDZ，成功后读到同一数组。
   [行为测试](../../../tests/integration/array_pattern_captured_rest.mjs) ·
   [变异输入拒绝](../../../artifacts/decompile/main-client-match-collector-counterexample/wrong/manifest.json)
4. **是否统一。** 迭代器 Step 重放负责确立收集器身份与最终绑定，正常化仅
   保留原写入，原活跃性与关闭证明仍各自检查退出。源码绑定消费原来的词法位置，
   没有新增控制流图、邻接复制或求解。
   [解构设计](array-patterns.md#rest-element-collection)

## 短路实参中的属性写入（2026-12-06）

1. **是否共因。** `5291435/5293117` 的短路输入由成功的属性写入和保留
   谓词快照共同提供。原值选择已成立，成员引用区间缺少两者之间的写入
   所有权。SDK 的有无外层可选保护两种形态在 O0/O2 都复现同一跨区成员
   读取拒绝。EmailAddressChip 的丢弃调用实参已经由早期的线性参数计划
   登记，此处的写入仍缺少跨短路选择的归属。
   [原始归属](../../../artifacts/decompile/main-meeting-viewmodel-reference-consumers/trace.log) ·
   [精确区间缺口](../../../artifacts/decompile/main-meeting-viewmodel-domain-trace/trace.log)
2. **还会在哪里发生。** `||`、`&&`、`??`、计算键调用目标和连续
   两个实参都可使用同一闭合区间。移到成员读取之前的写入，以及普通
   本地变量赋值，沿已有路径。计算键写入和分相 `try/catch` 的近邻仍
   拒绝，分别保留其原有写入调度与异常区间义务。
   [前后形态](../../../artifacts/decompile/main-meeting-viewmodel-prefix-candidate/results.json)
3. **什么可以复用。** 原计划必须已证明谓词快照及其第一处存值读取，
   精确的短路结果必须是当前成员实参。反向试算和独立正向重放都必须能
   拼接完整事件。setter 替换方法、getter 抛错、不可调用值、空接收者
   和短路未求值的分支均由独立行为对照约束。
   [SDK 行为夹具](../../../tests/integration/short_circuit_argument_stores.mjs)
4. **是否统一。** 原 `ArgumentPrefixes` 负责根和精确 `UseId`，
   原 Reference 区间负责分支及求值次序。源码构造和对应校验沿用已有
   逗号表达式，普通局部验证仍检查写入在原位置的操作数。只在已有
   成员区间无法闭合且找到快照写入时重试同一局部区间，复用正常值图、
   区间索引和作用域。
   [候选和独立重放](../../../src/source/logical_evaluation.cc)

## 对象展开与简写方法（2026-12-05）

1. **是否共因。** `5288206/5288587` 的方法以对象作为 home object。
   `DEFINEPROPERTYBYNAME` 安装了同一个对象上的可枚举数据属性，旧方法
   查找只识别另一种 own store。SDK O0 和 O2 都能独立复现相同的创建
   上下文拒绝。恢复候选之后，原效果链仍缺少对象展开这个已存在的变化。
   [编译基线](../../../artifacts/decompile/main-reportconst-method-spread-fixtures/baseline.json) ·
   [安装发现](../../../src/source/class_definitions.cc)
2. **还会在哪里发生。** 展开可以在方法之前、之后或两个方法之间。展开
   的未知键可能覆盖方法，也可能由稍后的方法原位覆盖。普通函数值属性
   没有成员 home-object 义务，沿原路径打印，两种编译级别下输出不变。
   本轮没有扩展动态键安装、原型写入或简写方法里的 `super`。
   [夹具](../../../tests/integration/computed_object_methods.mjs)
3. **什么可以复用。** 目标必须是已证明的新鲜普通对象，方法的 home
   object、安装接收者和唯一安装用途必须吻合。展开使用原来已验证的
   展开操作、异常路径与展开源表达式。交换展开和方法的反例被发布
   校验拒绝，原型、代理 getter 及描述符行为由独立源码对照验证。
   [属性顺序测试](../../../tests/unit/source/object_property_order_test.cc)
4. **是否统一。** 展开沿现有属性效果链进入描述符事件流。属性排序器
   复用计算名的未知键顺序约束，常量/源码校验使用已有对象初始化计划
   核对具体展开操作。沿用现有图、索引与效果求解入口。
   [属性顺序](../../../src/source/object_property_order.cc) ·
   [源码对应](../../../src/source/object_property_constants.cc)

## 数组剩余项与闭包绑定（2026-12-05）

1. **是否共因。** `5125073/5125321` 的首次失败来自第二个固定项的
   绑定边界，候选没有越过独立的准备值，后续控制把第二次迭代推进送入
   循环关闭。SDK O2 的普通函数、`try/catch` 与 async 夹具复现该拒绝。
   保留准备值后，本记录和普通近邻还触发打印器的绑定可见性检查。
   [边界跟踪](../../../artifacts/decompile/main-transcribe-pattern-corridor/trace.log) ·
   [近邻](../../../artifacts/decompile/main-transcribe-pattern-nearby)
2. **还会在哪里发生。** 固定项和剩余项可共享存进寄存器的游标常量，
   解构后的展开表达式也可能读取该值。闭包可以在解构之后创建，也能在
   解构前创建并由迭代器调用。后者的绑定可能在两个迭代推进之间变为可读。
   O0 近邻的另一种固定项边界仍需要恢复。
   [原始期间的使用](../../../artifacts/decompile/main-transcribe-pattern-candidate-trace/trace.log)
3. **什么可以复用。** 原始边界重放必须证明元素在保存与重读前后相符，
   准备值的活跃寄存器必须在所有正常退出的原始路径上持有同一整数，
   并且不与保留的指令冲突。源码暂存要求首处可见绑定在同词法块的解构
   中，且此前没有能够观察它的捕获。提前捕获反例确认仍在打印阶段拒绝。
   [捕获与严格写入测试](../../../tests/integration/array_pattern_captured_rest.mjs)
4. **是否统一。** 解构重放、原前驱查询和退出活跃性分别验证协议、常量和
   保留需求。打印消费最终绑定规划已有的闭包位置及直接引用，不建第二张图。
   无法独立证明的准备值、异常读取和提早捕获保留原拒绝。
   [解构设计](array-patterns.md#rest-element-collection)

## 可选分支内调用的成员读取归属（2026-12-05）

1. **是否共因。** `5110284/5110477` 的第一次 `buffer` 读取同时供应
   空值检查、`slice` 查找和调用接收者。内层参数已经形成选区，外层却把
   同一成员查找当成跨区观察，导致包含该调用的外层选区不能证明完整。
   SDK 的独立普通函数与闭包在 O0/O2 复现同一外层用于调用的值拒绝。
   [作用域推导](../../../artifacts/decompile/main-imageutils-ownership-equations/trace.log) ·
   [源语言近邻](../../../artifacts/decompile/main-imageutils-optional-nearby)
2. **还会在哪里发生。** 可选成员链上调用另一个带可选参数的方法会出现
   同样的嵌套。只有成员链、没有内层可选参数、只有一层可选测试及直接取
   接收者的四个近邻分别保持完整，全部输出一致。计算键和分支间保存成员
   引用的更一般版本未通过本轮等价验证。
   [近邻对照](../../../artifacts/decompile/main-imageutils-arm-reference-acceptance/verification.json)
3. **什么可以复用。** 只沿调用的原始成员查找转交候选归属。查找在该
   分支的支配范围内，值在测试点尚不可用，因此查找本身不会作为前缀提早
   执行。重复读取、getter 改写外层方法、参数求值后才发现被调用值不可用，
   以及每个可抛错点的位置都进入行为对照。
   [行为夹具](../../../tests/integration/phased_predicate_reference.mjs)
4. **是否统一。** 发现和发布都由原来的逆用途方程推导归属，借用已有
   分相支配关系。后续操作数验证继续核对原调用、接收者、异常和执行顺序。
   本轮没有额外建图、索引或求解。
   [归属推导](../../../src/source/phase_predicate_prefix.cc)

## 默认参数里的非有限数值（2026-12-05）

1. **是否共因。** `3711041/3711204` 的默认值表达式已通过原始参数
   证明，源码构造器却拒绝 `LoadInfinity` 转成的特殊数值操作数。SDK
   方法和普通函数前缀在 O0/O2 复现同一拒绝。
   [原始失败点](../../../artifacts/decompile/main-d0de4fe4-math-initializer-trace/trace.log) ·
   [独立编译近邻](../../../artifacts/decompile/main-math-nonfinite-probes)
2. **还会在哪里发生。** 普通表达式已支持这类数值，普通函数的纯字面量
   默认值与组合表达式默认值都使用同一个值转换。分相 `try/catch` 近邻
   原先已经完整，沿用其对原始前缀的独立恢复条件。本轮没有放宽分相签名
   的前置限制。
   [字节对照](../../../artifacts/decompile/main-math-nonfinite-acceptance/verification.json)
3. **什么可以复用。** 参数回退必须是已证明的标量操作数，数值位式按同一
   规则保留，打印不引入 `Infinity` 或 `NaN` 的名字读取。夹具覆盖同名实参、
   `undefined` 与 `null` 的行为差异、负零及默认值后的参数，保持函数长度。
   [作用域与行为夹具](../../../tests/integration/nonfinite_parameter_defaults.mjs)
4. **是否统一。** 普通表达式和两路默认值构造调用同一个标量转换函数，
   纯字面量与参数表达式的独立复验检查原始位式。只复用原有操作数和位置，
   图、求值计划与初始化先后关系不变。
   [标量转换](../../../src/source/operand_literal.h)

## 循环保护区内的 BigInt 字面量（2026-12-05）

1. **是否共因。** `3093650/3093880` 的字面量保留了原始值，但操作的
   成功和抛错点未交给源码流。迭代器关闭验证拒绝第一条无法定位的抛错边。
   O0/O2 夹具在旧版重现同一 `kForOfRecovery` 检查拒绝。
   [原始操作追踪](../../../artifacts/decompile/main-d0de4fe4-simhash-expression-trace/trace.log) ·
   [SDK 近邻](../../../artifacts/decompile/main-simhash-literal-nearby)
2. **还会在哪里发生。** 原生正则创建也是带分配效果的字面量，现由同一个
   操作所有者发布结果与效果位置。SDK 把正则降为构造调用，因此其源码近邻
   旧版已完整。原生正则已有无保护区的独立 ISA 夹具对照，带关闭区的等价
   编译输入仍待覆盖。普通字符串读取沿用无分配的值对应。
   [类型化效果](../../../src/analysis/semantic_ir.cc) ·
   [原生正则夹具](../../../tests/fixtures/isa/regexp/manifest.json)
3. **什么可以复用。** 已经通过结构和原始常量校验的分配字面量可以给出
   原表达式的求值位置。保留原始异常边，既有检查仍要求该位置的异常后继
   抵达相同关闭入口。无效 BigInt 池文本继续在结构校验拒绝。
   [结构测试](../../../artifacts/decompile/main-simhash-literal-structure/ctest.log)
4. **是否统一。** 源码操作验证登记现有表达式，`RecoveryFlow` 从同一
   表达式生成对应关系，关闭验证复用它。没有复制图、创建额外索引或枚举
   新路径。夹具以 O0/O2 比较返回值和关闭顺序，真实源码通过 Node 对照。
   [操作验证](../../../src/source/tree_operands.cc) ·
   [行为夹具](../../../tests/integration/iterator_close_transport.mjs)

## 派生构造器的尾部 `super()`（2026-12-05）

1. **是否共因。** `2788091/2788755` 的构造器把直接位于函数体尾部的
   `super(...args)` 作为返回操作数。旧打印合法 ECMAScript，但 SDK
   对带字段初始值的派生类要求 `super()` 处在根语句位置。原始整份
   发布文本在 SDK O0/O2 都复现该语法错误。
   [旧版回编诊断](../../../artifacts/decompile/main-payment-return-census/sdk-O0.log)
2. **还会在哪里发生。** 返回显式 `super(value)` 和转发构造参数都走
   同一尾部打印；基类、先返回后有语句、以及 `try/finally` 内返回的
   近邻在原有构造器夹具中保留各自完成语义。嵌套 `super()` 在这些
   SDK 目标中的可打印性仍取决于其独立的函数体结构。
   [构造器夹具](../../../tests/integration/constructor_tail_syntax.cc)
3. **什么可以复用。** 仅对已验证的派生构造器函数体尾部直接 `SuperCallExpr`。
   `super()` 初始化并绑定接收者，随后自然完成会返回同一对象。对替换
   接收者的父类、父类或字段初始化抛错、不同 new.target 的行为进行对照。
   提前返回和受 `finally` 保护的返回仍有显式 `return`。
   [行为与映射断言](../../../tests/integration/constructor_tail_completion.mjs)
4. **是否统一。** 共享的尾部查询同时服务隐式返回和派生构造器的投影。
   打印器保留原 `super()` 表达式与语句的跨度，未做额外的分析或控制重写。
   真实记录的发布原文已通过 SDK O0/O2 回编。
   [尾部查询](../../../src/source/tail_completion.h) ·
   [编译证据](../../../artifacts/decompile/main-payment-derived-tail-acceptance/verification.json)

## 嵌套迭代器关闭的返回值交接（2026-12-05）

1. **是否共因。** `2788091/2788865` 的内层关闭记录了原入边选中的
   返回值，外层关闭在同一条交接边记录了该合流对应的 SSA 值。首次
   拒绝在 PC 542 → 544，比对返回值身份时没有保留入边关系。修复后
   求值的独立校验发现一个值同时被原始 Phi 输入和已证明的关闭返回读取，
   原 Phi 输入放置漏看后一个读取。真实方法和阶段追踪覆盖这两个义务。
   [原出口](../../../artifacts/decompile/main-d0de4fe4-payment-payload-origins/trace.log) ·
   [求值追踪](../../../artifacts/decompile/main-d0de4fe4-payment-verified-ports/trace.log)
2. **还会在哪里发生。** 多层同步关闭间传递分支返回值时可以出现同样的
   差异。SDK 的双层、三层、`catch` 和 `finally` 近邻在旧版已完整，
   其中 `catch` 和 `finally` 的 O0/O2 制品在候选中逐字节一致。当前
   两条真实记录 `2788091` 和 `2789193` 复现原合流交接，尚无异步的
   等价失败夹具。两条记录均通过独立端口复验。
   [编译近邻](../../../artifacts/decompile/main-payment-return-nearby) ·
   [制品对照](../../../artifacts/decompile/main-payment-return-acceptance/verification.json)
3. **什么可以复用。** 相同类型的 Return、相同目的地、原来边保留的值、
   同一个已证明的后继关闭，且关闭区内的原边不能重入合流。因两路值可以
   不同，逐边的区别在投影中保留。定向 `completion_ports_test` 选择此
   方法的 `selected-return` 模式，重放两路值并验证交换其中一路会得到
   `kPayload`。原 Throw 处理与已有关闭优先级检查继续有效。
   [事实复验](../../../tests/unit/source/completion_ports_test.cc) ·
   [关闭来源](../../../src/source/close_entries.cc) ·
   [端口验证](../../../src/source/completion_ports.cc)
4. **是否统一。** 关闭入口分析拥有入边上的值、原合流和精确继续点。
   端口投影借用已验证的成员边，只在确有身份差异时检查同区重入，
   每区至多扫描一次。求值构建与独立校验均使用已有的可观察用途索引。
   两处都复用原有图与已计算事实。目标方法单独回编和行为对照通过。
   [求值索引使用](../../../src/source/evaluation_plan.cc) ·
   [行为对照](../../../artifacts/decompile/main-payment-return-behavior/behavior.log)

## Sendable 类的连续别名槽（2026-12-05）

1. **是否共因。** `1404251/1404556` 的类在 PC 50 创建，PC 63/68
   把同一个类写进同一模块环境的两个槽。旧证明要求每个类只写一个槽，
   入口随后把 PC 1 的环境分配交给普通表达式打印并拒绝。独立字节码
   夹具验证两个写入顺序的类归属。
   [旧版表达式追踪](../../../artifacts/decompile/main-cd2489b7-sys-integrity-expression/trace.log) ·
   [归属测试](../../../tests/unit/source/class_initializers_test.cc)
2. **还会在哪里发生。** 任意 Sendable 类的多个私有槽可形成同一条连续
   初始化链，前提与槽编号和拷贝位置无关。SDK 编译的单槽和显式别名近邻
   原本完整。两个槽都有读者时仍缺可观察性证明，本轮未覆盖该形态的完整
   SDK 回编与运行。
   [SDK 近邻](../../../artifacts/decompile/main-sys-integrity-sendable-fixtures)
3. **什么可以复用。** 同一已证明的模块环境、不同的槽、同一类身份，
   且每个写入在所有正常路径上都是前一效果的直接后继。重复写一个槽
   或中间出现外部读取均在投影阶段拒绝。源码发布还要求完整的模块读取普查，
   同一个类的这组槽最多一个能被读取。
   [存储证明](../../../src/source/class_initializer_projection.cc) ·
   [发布验收](../../../src/source/family_tree.cc)
4. **是否统一。** 类存储证明归属每次原始写入，复用已有的模块环境、
   SSA 身份和效果顺序。模块家族复用已有的 Sendable 读取普查，并为该
   类保留一处经过独立验证的源码名称。零宽位置映射仍由已有成员投影发布。
   [真实记录核验](../../../artifacts/decompile/main-sys-integrity-sendable-release/verification.json)

## 并行合流读取已保存的条件值（2026-12-05）

1. **是否共因。** `1245936/1246300` 在 PC 349/373 形成嵌套可选读取，
   在 PC 395 的测试保存结果。PC 436 搬运该结果至循环退出的并行合流。
   首次求值把它认作稳定读取，保存计划发布后的独立回放却把融合后的整个值
   一律当成未求值表达式。独立 IR 用例复现同一保存状态下的索引差异。
   [原记录追踪](../../../artifacts/decompile/main-cd2489b7-page-info-selection/trace.log) ·
   [索引用例](../../../tests/unit/source/phi_copies_test.cc)
2. **还会在哪里发生。** 先保存条件结果，再在外层分支或循环退出中提交
   多个绑定时，会由同一索引检查。SDK 的提前返回、循环和后置 catch
   近邻原先已直接完整导出；等价的失败输入目前由 IR 夹具和真实记录覆盖。
   [编译近邻与核验](../../../artifacts/decompile/main-page-info-phi-acceptance/verification.json)
3. **什么可以复用。** 来源必须是可保留的 Phi 绑定，且目标合流不能
   覆盖该来源的槽。对已融合的条件值，仅允许已有存储的后续读取。
   保存赋值本身和未保存的条件仍不能成为这种并行复制的右侧。
   原始来边、存储寿命和同一并行组的覆盖检查继续生效。
   [索引条件](../../../src/source/phi_expression_inputs.cc)
4. **是否统一。** `IndexPhiExpressionInputs` 复用求值计划中已有的
   保存列表和确切保存用途。分相选择证明的 `ReadsAfterSave` 继续
   独立证明保存支配读边。打印沿用原绑定，不构建新图或索引。
   [选择证明](../../../src/source/phase_selection_operands.cc)

## 对象剩余解构中的默认值（2026-12-05）

1. **是否共因。** `1023900/1024411` 在 PC 21 读 `enabled`。PC 28
   判断是否为 `undefined`，默认值为 `true`，PC 40 复制剩余对象。
   旧证明要求属性值首次使用在复制之后，也未把 Phi 操作数定位到真实来边。
   独立编译的默认值、循环和解构后合流均复现拒绝。
   [真实记录追踪](../../../artifacts/decompile/main-cd2489b7-longpress-rest/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-longpress-rest-fixtures)
2. **还会在哪里发生。** 单个和多个命名字段、循环内解构，以及解构后的
   条件回读都能遇到这两项义务。计算字段的 SDK 近邻仍拒绝，需核对其
   排除键证据。局部异常处理器观察默认值的例子保留原拒绝。
   [边界探针](../../../artifacts/decompile/main-longpress-rest-boundaries) ·
   [行为夹具](../../../tests/integration/isa_object_rest.mjs)
3. **什么可以复用。** 直接使用检查消费点，Phi 使用检查其正常来边。
   需要提前发布时，从首个属性读到复制的每个相邻效果都须在所有正常
   路径上必达，中间只能跨越纯计算。查询基对象和计算键的可用性，
   核对目标绑定的词法解析；只有无本地处理器时才提前发布。逐点抛错
   检查顺序，另用可见调用和异常状态验证拒绝边界。
   [求值证明](../../../src/source/object_rest_plan.cc) ·
   [语法验证](../../../src/source/object_rest_surface.cc)
4. **是否统一。** 复用原有效果顺序中的相邻效果、可用性和支配树，
   空值前提也借用同一份支配树。对象剩余计划记录发布位置，独立回放
   核对证书，打印只消费该证书及既有源码位置。
   [定向行为验证](../../../artifacts/decompile/main-longpress-rest-acceptance/fixture.log) ·
   [位置与一致性核验](../../../artifacts/decompile/main-longpress-rest-parity/verification.json)

## 展开对象中的条件字段（2026-12-05）

1. **是否共因。** `1013862/1015353` 的最后一个命名字段消费汇合值，
   O2 的一条条件边直接抵达汇合。选择发现只把计算属性、展开和已识别的
   表达式根视为此类字段的消费者。独立编译的展开对象以同一条件拒绝，
   随后字面量发布报告 `kLiteralStagedStorage`。
   [真实记录追踪](../../../artifacts/decompile/main-gesture-literal-trace/record.log) ·
   [旧版夹具](../../../artifacts/decompile/main-gesture-literal-verify/baseline-fixture.log)
2. **还会在哪里发生。** 展开前后包含嵌套调用或多个字段时，选值仍可
   交给同一个字段。夹具覆盖最小展开对象、嵌套成员调用、先展开、独立
   选值和有实体分支块的回退。无展开的命名对象近邻在基线已通过。
   分相异常布局保留其原有证明，本次未扩大范围。
   [定向变体](../../../artifacts/decompile/main-gesture-literal-fix) ·
   [行为夹具](../../../tests/integration/selected_native_literal_arms.mjs)
3. **什么可以复用。** 命名自有定义须已暂存，对象的字面量证明须要求原生
   构造，且对象在原条件位置可用。提议只认领该字段的唯一存储操作数。
   两条原始来边、属性定义顺序及完整构造区间由原有校验独立验证。
   行为对照逐点注入异常；颠倒展开与命名字段会改变属性覆盖和属性顺序。
   [定向验证](../../../artifacts/decompile/main-gesture-literal-verify/candidate-fixture.log)
4. **是否统一。** 选择发现复用 `LiteralPlan` 已排序的对象条目及已有的
   SSA 可用性证明，原生构造仍由统一的字面量投影和区间校验发布。只在
   存在相应的暂存字段时查询归属，无新图或索引。
   [所有权查询](../../../src/source/logical_regions.cc) ·
   [位置与一致性核验](../../../artifacts/decompile/main-gesture-literal-parity/verification.json)

## 数组解构中的异常快照（2026-12-05）

1. **是否共因。** `174529/175288` 的数组获取、六次推进和关闭均已通过
   语义校验。推进与关闭之前用于异常处理的私有保存阻断了连续语句认领，
   第一个数组协议表达式因缺少原生解构表面而在打印时被拒绝。同步和异步
   O0/O2 独立夹具复现相同义务。夹具也复现了绑定清理已省略该写入时，
   语句扫描仍停在原位置的情况。
   [真实记录追踪](../../../artifacts/decompile/main-cd222b78-privacy-pattern-trace/trace.log) ·
   [夹具证据](../../../artifacts/decompile/main-cd222b78-fixture-final-projections)
2. **还会在哪里发生。** 任何以原生解构合并多个迭代动作、且共享外层处理器
   的语句都可能遇到这个交接问题。已覆盖异步前置值、迭代器耗尽、提前关闭、
   成员目标和真正改变 `catch` 可见状态的赋值。变值 O2 夹具仍缺关闭入口证明；
   该前置阶段未使用本次等值结论。
   [回归](../../../tests/isa/array_patterns_test.py) ·
   [定向报告](../../../artifacts/decompile/main-cd222b78-privacy-save-release-verify/verification.json)
3. **什么可以复用。** 写入须由原始异常暂存证明拥有，目标是调用内私有槽。
   如果语句仍执行，只有支配它的唯一到达写入可证明持有相同的运行时值，
   且当前右侧求值和写入均可正常完成时，才略过这条写入。已提交的整条省略
   须无求值转移或帧标记。保留获取之前的保存、异常值身份和已验证的目标
   写入顺序。
   [快照证明](../../../src/source/exception_stage_recovery.cc) ·
   [解构表面](../../../src/source/array_pattern_surface.cc)
4. **是否统一。** 现有异常阶段的到达定义与动态值版本分析统一回答重复保存
   查询。已有快照验证时把查询并入同一批；只有独立保存时，对现有求值图
   执行同一批求解。解构计划读取最终绑定投影中的结论。当前变化没有重建
   源码控制图，保留的上一个真实记录逐字节一致。
   [定向验证](../../../artifacts/decompile/main-cd222b78-privacy-save-release-verify/fixture-candidate.log)

## 循环绑定的私有搬运（2026-12-05）

1. **是否共因。** `229998/230259` 在 PC 231 初始化绑定。环境更新已证明
   PC 668 到 PC 677 的读、复制和恢复只服务于下一物理环境的私有搬运。旧
   导入以可能包含 `Hole` 为启用条件，普通值的搬运仍进入词法访问计划，
   让外层读取误触发内层 `try` 的作用域检查。三个独立编译的异常结构在
   O0/O2 均复现同一义务。
   [环境更新追踪](../../../artifacts/decompile/main-cb45f742-upload-file-renewal-trace/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-cb45f742-upload-reset-verified/fixture-baseline.log)
2. **还会在哪里发生。** 声明处于 `try`、循环更新处于外层容器时，正常续接、
   异步恢复和提前退出均会影响搬运是否跨过源码作用域。普通循环近邻在
   旧版已完整，其合成名称会随暂存项删除发生编号变化。早期捕获和有写入
   的逃逸闭包仍用可观察搬运的既有测试验证。外部语料覆盖未统计。
   [独立编译探针](../../../artifacts/decompile/main-cb45f742-upload-reset-probe) ·
   [行为夹具](../../../tests/isa/environment_renewal_test.py)
3. **什么可以复用。** 环境更新须证明每个世代的声明执行、源绑定恢复以及
   搬运的闭合用途，才能省略它标记的快照、恢复和标量复制。`undefined`
   及其它普通值适用同一规则。真实读取与捕获保留，已证可观察的跨迭代
   状态仍由既有搬运路径处理。行为对照包含捕获旧世代及用户异常身份。
   [闭合用途证明](../../../src/analysis/environment_renewal.cc) ·
   [行为对照](../../../artifacts/decompile/main-cb45f742-upload-reset-verified/fixture-candidate.log)
4. **是否统一。** 分相图导入和独立校验共用 `ResetProjection`，读取同一
   `EnvironmentRenewal` 的操作和 SSA 标记。移除用于选择导入路径的值域
   扫描，复用原有图、索引和证明，保持作用域及异常验收条件。
   [分相导入规则](../../../src/analysis/phased_value_rules.cc) ·
   [发布验证](../../../artifacts/decompile/main-cb45f742-upload-reset-verified/verification.json)

## 条件中的数组展开位置（2026-12-05）

1. **是否共因。** `1427770/1428180` 的 PC 1268 已被验证为私有数组展开的
   位置计算。表达式阶段按证明省略该表达式，旧的短路条件构建仍要求它拥有独立
   表达式，报 `kMissingExpression`。独立编译的析取、合取、带成员调用的条件和
   三次展开在 O0/O2 下复现同一义务。
   [旧版与位置证据](../../../artifacts/decompile/main-realname-cursor-release-verify/verification.json) ·
   [等价编译变体](../../../artifacts/decompile/main-realname-cursor-fixtures)
2. **还会在哪里发生。** 短路右侧的调用实参、长度比较和多次展开都可包含该
   计算。普通语句与短路取值的近邻原先已通过。夹具保留结果数组的可观察
   `.length` 及输入对象的 `length` getter，验证短路时不取迭代器，执行时
   逐步对照取值和异常顺序。具有动态作用域的组合未单独验证。
   [行为夹具](../../../tests/integration/phased_array_spread_selections.mjs) ·
   [近邻导出](../../../artifacts/decompile/main-realname-cursor-fixtures)
3. **什么可以复用。** 只有数组初始化已证明为私有位置计算，且求值校验核对
   了 `kArrayCursor` 的操作和归属时，条件树才按边界锚点接收。位置计算
   在真实记录中保留零宽映射，原本可观察的读取继续拥有可执行的源码映射。
   [求值校验](../../../src/source/evaluation_verify.cc) ·
   [行为对照](../../../artifacts/decompile/main-realname-cursor-release-verify/ctest.log)
4. **是否统一。** 数组初始化继续拥有位置证明。普通块与条件树使用同一张
   求值类别表，普通块的消费行为与修复前一致。没有增加图、索引或求解，
   上一份已恢复源码及配套制品逐字节一致。
   [求值类别表](../../../src/source/evaluation_disposition.h) ·
   [发布核验](../../../artifacts/decompile/main-realname-cursor-release-verify/verification.json)

## 嵌套调用的未捕获异常（2026-12-05）

1. **是否共因。** `1139083/1139487` 的可选属性读取 PC 117 与调用
   PC 125 都能抛出，且没有本地处理器或异常存储差异。外层 PC 145
   的严格相等比较自身无异常出口。旧实现只让有本地处理器的调用提供
   派发见证，导致选择臂的异常检查和非抛比较做了对照。独立异步和
   生成器夹具在 O0/O2 均复现 `kNotInline` 的作用域拒绝。
   [派发追踪](../../../artifacts/decompile/main-account-u21-dispatch-probe/before.log) ·
   [旧版夹具](../../../artifacts/decompile/main-account-u21-release-verify/fixture-base.log)
2. **还会在哪里发生。** 条件短路、三元选值或生成器恢复都能把调用
   结果交给一个自身不抛出的比较。近邻实验包含有本地 catch 的同形比较，
   其 O0/O2 源码逐字节一致。具有外部读取副作用的右操作数在实参
   与调用成功后才执行。异常快照不同的近邻保留原拒绝。
   [近邻实验](../../../artifacts/decompile/main-account-u21-dispatch-fixtures) ·
   [行为夹具](../../../tests/integration/phased_nested_call_scope.mjs)
3. **什么可以复用。** 不抛出的求值根可以使用已证明的调用引用的
   原调用作为派发对照，包含没有本地 Catch 的调用。检查仍独立比较
   每个臂的原异常出口、实际处理器及 Before 快照，已指定的外层派发
   和分阶段保存继续优先。夹具逐点注入异常，并在属性读取时替换已取得
   的方法，检查短路、接收者、异常身份及后续属性读取顺序。
   [行为核对](../../../artifacts/decompile/main-account-u21-release-verify/ctest.log)
4. **是否统一。** [分相操作数证明](../../../src/source/phase_selection_operands.cc)
   复用同一个调用引用和既有的 `SameCatch` 校验。已有的本地处理器和
   未捕获退出都走相同规则，不新增图、依赖索引或求解。
   [发布验证](../../../artifacts/decompile/main-account-u21-release-verify/verification.json)

## 单次迭代关闭接管循环跳转（2026-12-05）

1. **是否共因。** `1027359/1030893` 已证明单次迭代关闭，重排把
   关闭处的 `break` 发布为源码动作，并断开原物理循环跳转。词法寿命
   遍历随后仍要求访问被断开的节点。捕获绑定的 O0/O2 复现同一
   `kBinding > kBindings`；无捕获变体在更晚的源码来源对应检查拒绝
   同一个未认领的跳转。
   [真实控制追踪](../../../artifacts/decompile/main-accountbind-loop-transfer/trace.log) ·
   [相邻编译形态](../../../artifacts/decompile/main-accountbind-loop-neighbors)
2. **还会在哪里发生。** 任何已经接管同一退出的单次迭代关闭都可能留下
   物理自然循环的跳转，包括捕获绑定的 `while`、`for`，以及外层
   异常区域中的 `do … while`。独立夹具还覆盖内层正常结束及只退出
   内层循环后继续外层迭代。声明位于内层迭代作用域的探针在通过本检查后
   仍只发布部分源码，其后续绑定检查待单独处理。
   [行为夹具](../../../tests/integration/single_pass_continuations.mjs) ·
   [变体导出](../../../artifacts/decompile/main-accountbind-loop-fixtures)
3. **什么可以复用。** 只有关闭单元原有的合成继续边拥有该物理
   `break`，且其实际退出点与已经证明的原生退出点相同，才把旧节点
   登记为仅供溯源。实参及退出值的执行保持原样。夹具检查耗尽后无需
   关闭、提前退出时关闭一次、关闭异常的传播，以及内层退出时仍执行
   后续循环体并继续外层迭代。
   [定向行为核对](../../../artifacts/decompile/main-accountbind-fixture-verify/ctest.log)
4. **是否统一。** [单次迭代布局](../../../src/source/for_of_scope_control.cc)
   在现有切边处记录该事实。异常控制验证对照同一份仅溯源控制清单，
   词法寿命和源码来源对应分别消费它。节点编号、原边和关闭语义证明
   继续使用原有控制结构，无额外构图或求解。
   [发布验证](../../../artifacts/decompile/main-accountbind-release-verify/verification.json)

## 多级可选链中的实参字面量（2026-12-05）

1. **是否共因。** `688515/690835` 的 PC 576 可选分支原先没有发布
   选区，外层调用不能接管实参区间。分相选区发现已知字段初始化属于原字面量
   的求值根，但嵌套分支检查只查询字段操作自身。补齐这一处后，操作数证明
   仍未将中间属性读取（PC 592）纳入其子分支，因其谓词视图没有得到同一份
   字面量归属。独立编译的 O0/O2 夹具都以调用引用拒绝。
   [候选发现](../../../artifacts/decompile/main-account-n9-pending-trace/real.log) ·
   [作用域检查](../../../artifacts/decompile/main-account-n9-scope-owners-trace/real.log) ·
   [O0/O2 拒绝](../../../artifacts/decompile/main-account-n9-region-trace)
2. **还会在哪里发生。** 字面量可以是嵌套对象、包含对象的数组，或含有
   可抛异常的字段值。测试改变这些条件，另有读已求值参数的对照。外层
   成员调用和嵌套实参短路独立生效。本轮验证同一 try 域内的组合，跨不同
   异常目标的构造仍由既有对照检查。
   [独立行为夹具](../../../tests/integration/phased_literal_predicates.mjs)
3. **什么可以复用。** 已有字面量计划记录实际字段和嵌套操作，嵌套分支
   只在其谓词证明已经拥有相应求值根时接受这些操作。扩大后的谓词证明仍
   要核对分支覆盖、值的可用性和原异常目标。夹具逐点注入异常，并在
   实参求值时替换已经读出的属性，检查不会颠倒读取和调用顺序。
   [定向测试](../../../artifacts/decompile/main-account-n9-release-verify/ctest.log)
4. **是否统一。** [分相选区发现](../../../src/source/phased_selections.cc)
   把现有字面量归属索引交给
   [操作数证明与复核](../../../src/source/phase_selection_operands.cc)，
   两处借用同一索引。调用及实参的实际引用仍由现有引用证明核对。正常
   交接没有新增构图或索引重建；仅在已有重试确实改写纯立即值的归属时，
   从修改后的求值计划更新该索引。
   [发布验证](../../../artifacts/decompile/main-account-n9-release-verify/verification.json)

## 类体准备期间的迭代异常快照（2026-12-05）

1. **是否共因。** `78617/79984` 先通过迭代协议和接续检查，随后在
   异常暂存中拒绝。类体尚待绑定时，源码单元可见性分析把原本封闭的合成
   异常槽及其合流输入一并标为未知。只保住异常槽后，合流输入仍因被标为
   可改写而无法确认两次快照的版本。独立的有捕获与无捕获类夹具在 O0/O2
   复现同一拒绝。
   [首个拒绝](../../../artifacts/decompile/main-searchcaller-snapshot-exposure/trace.log) ·
   [合流输入证据](../../../artifacts/decompile/main-searchcaller-snapshot-source/trace.log)
2. **还会在哪里发生。** 任何依赖私有保存或合流绑定的源码校验都可能在
   绑定后代之前取得保守可见性。夹具覆盖同步、异步恢复及内外迭代叠加，
   并从逃出方法的类读取实际捕获。捕获每轮迭代变量的另一种编译结果仍在
   原树计数阶段拒绝。
   [夹具](../../../tests/integration/for_of_class_snapshot.mjs)
3. **什么可以复用。** 捕获对应关系只绑定原词法单元。合成临时绑定已知
   封闭时，待补类体本身不会给它增加捕获能力。普通词法绑定仍保留未知，
   显式暴露和共享存储合并仍可将绑定判为外部可改写。夹具检查迭代、关闭
   及捕获的异常值，现有单测独立覆盖显式暴露的反例。
   [可见性单测](../../../tests/unit/source/recovery_projection_test.cc) ·
   [发布验证](../../../artifacts/decompile/main-searchcaller-release-verify/verification.json)
4. **是否统一。** [源码单元可见性分析](../../../src/source/cell_access.cc)
   在原有降级遍历内区分合成绑定，初次恢复和后续源码投影继续消费同一
   结果。异常快照的写入、支配关系和到达定义验证仍独立执行。没有新增
   图、索引或求解。

## 多级可选链作为数组展开实参（2026-12-05）

1. **是否共因。** `882018/882755` 的数组计划已登记 PC 525 的展开
   源。该源的三条正常路径合流，但发现外层选值时缺少内层谓词对中间属性
   读取的归属，区间复核因此报 `kOrder`。API 17 的 O0/O2 对
   `[...data?.a?.b]` 复现同一失败。小夹具也验证了只有一个不完整
   子选区时需要在现有的嵌套遍历前取得归属。
   [真实合流追踪](../../../artifacts/decompile/main-r30-merge-trace/real.log) ·
   [小夹具的首个拒绝](../../../artifacts/decompile/main-r30-small-region-trace/trace.log)
2. **还会在哪里发生。** 数组元素的选值可直接形成独立数组，也可位于
   普通或可选成员调用的展开实参中。行为夹具各自覆盖这些入口以及 await
   后继续求值。现有条件展开和嵌套数组夹具同轮通过。具有不同异常处理
   目标的展开表达式仍由原校验处理，本轮覆盖的是同一 try 域中的展开。
   [编译与行为夹具](../../../tests/integration/phased_optional_array_spread.mjs) ·
   [定向验证](../../../artifacts/decompile/main-r30-release-verify/ctest.log)
3. **什么可以复用。** 数组计划给出原展开操作数后，发现和独立复核使用
   同一选值归属前提。仍须检查汇合边、取值、迭代及捕获异常的顺序。
   可选接收者为空时跳过展开。接收者有效而展开值为 `undefined` 时
   仍抛 `TypeError`。夹具验证 getter 替换的成员不会代替已经取得的函数，
   并逐项核对迭代和调用的异常。
   [新旧夹具](../../../artifacts/decompile/main-r30-release-verify/fixture-base.log) ·
   [发布源码位置](../../../artifacts/decompile/main-r30-release-verify/verification.json)
4. **是否统一。** [谓词归属前提](../../../src/source/phase_predicate_prefix.h)
   供选区发现和操作数复核共用。复用原相位图和归属求解。发现阶段在选区
   集合保持不变时复用已有索引，集合新增选区时更新，原有的数组区间及异常
   独立复核仍然执行。

## 计算属性读取已保存的输入（2026-12-05）

1. **是否共因。** `865301/865810` 中 PC 49 开始的选值已独立完成，
   PC 1930 的计算字段后来读取它的结果。旧规划将它作为整个对象字面量
   的唯一起点，证实区间不成立后又按独立字段选值尝试，触发
   `kOwnership > kLogicalJoin`。O0/O2 的早期计算键和早期数据值都能
   触发同一拒绝。只跳过独立字段的错误尝试，会留下未完成的原生对象定义。
   [真实记录调度](../../../artifacts/decompile/main-x27-object-route/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-x27-release-verify/fixture-base.log)
2. **还会在哪里发生。** 已求出的计算键或字段值可以在对象内另一个表达式
   求值前保持为快照。夹具包含普通和计算字段组合、独立分支的副作用、
   两个局部选值，以及对象键转换。数组和异常控制使用各自的构造路线，
   本次未扩大这些路线的端到端覆盖范围。
   [独立编译与行为夹具](../../../tests/integration/retained_computed_field_inputs.mjs)
3. **什么可以复用。** 原候选失败且字面量尚未发布时，从分配点的单入口
   直线路径找到第一个可拥有对象定义的决策。较早输入沿原值流留在原处，
   构造区间仍需核对原字段定义、操作数和异常次序。把早期键的获取移过
   字段或独立副作用会改变日志或抛错位置。对照另核对计算
   `__proto__` 的属性描述符及对象原型。
   [有序副作用与异常对照](../../../artifacts/decompile/main-x27-release-verify/ctest.log)
4. **是否统一。** [对象构造候选与区间校验](../../../src/source/logical_evaluation.cc)
   复用已有的构造域、选值归属和直线路径查询。分配点至多对应一处新的
   候选入口；每个入口受同一个 `Domain` 的区间证明和独立校验约束。
   没有新增图、索引或求解。分配后先经过其他决策才出现字段选值的情况
   仍由现有候选处理，本轮未验证更多备选入口。
   [发布源码位置与制品对照](../../../artifacts/decompile/main-x27-release-verify/verification.json)

## 已初始化接收者的实参（2026-12-05）

1. **是否共因。** `574857/575023` 的 PC 82 报跨区成员引用未内联。
   PC 23 的捕获读取供应两个空值测试和成员基值。PC 27 的初始化检查
   已由构造器分析证明无可观察动作，但谓词快照的读取顺序仍包括该用途，
   使 PC 23 无法随实参选区归属。成员读取和调用之间因此留下单独的事件。
   API 17 的 O0/O2 在派生构造器返回的闭包中复现同一拒绝。
   [原始调度](../../../artifacts/decompile/main-h17-reference-trace/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-h17-release-verify/fixture-base.log)
2. **还会在哪里发生。** 任何需在首次源码读取处分配快照的表达式都依赖
   同一读取顺序。夹具覆盖返回值、属性赋值、两级和三级可选链，
   以及实参求值中替换已获取的成员。普通方法捕获 `this` 的对照在旧版
   已可恢复。带异常或挂起的同形调用未新增端到端覆盖。
   [编译与行为夹具](../../../tests/integration/initialized_receiver_argument.mjs)
3. **什么可以复用。** 已证明的接收者初始化检查与已有的词法初始化检查
   一样，在快照分析中没有源码读取；其对应的捕获读取仍参与可用性和顺序
   验证。传入 `super()` 的闭包可在接收者初始化前执行，其读取会抛
   `ReferenceError`，继续走原来的严格处理，且定向测试验证原抛错行为。
   [行为与反例](../../../artifacts/decompile/main-h17-release-verify/ctest.log)
4. **是否统一。** [快照分析](../../../src/source/predicate_snapshots.cc)
   在发现快照、维护仍需该值的读取和独立复验三个位置复用同一判定。接收者
   初始化证明、成员引用和实参区间仍使用原所有者的结论与检查。没有添加
   图、索引、求解或重试。
   [候选调度](../../../artifacts/decompile/main-h17-guard-proposal/trace.log) ·
   [位置与制品对照](../../../artifacts/decompile/main-h17-release-verify/verification.json)

## 嵌套调用的已登记实参（2026-12-05）

1. **是否共因。** `452107/453169` 的完整组合以 PC 2701 的 `push` 为根，
   内层 PC 2693 的 `w312` 和选区都指向 PC 2570 的同一个原 `UseId`。
   旧版只在组合根允许重放已登记的实参，因而在通过融合和可用性预检查后
   仍拒绝内层调用。独立编译的普通成员、计算成员和三级调用在 O0/O2 复现
   `kOrder > kPlan`，直接作为根的调用已由原修复支持。
   [原调用与用途](../../../artifacts/decompile/main-p22-replay-context/trace.log) ·
   [编译近邻](../../../artifacts/decompile/main-p22-compiler-variants/summary.json)
2. **还会在哪里发生。** 嵌套调用可以作为返回值路径的实参，也可以出现在
   调用语句中；都有可能在后续空值选择发布时登记原来已组合的早期读取。
   夹具覆盖内外两级属性替换、计算成员、对象字段和不同捕获范围。
   一种相近的逻辑判断加对象字段 O0 降级仍会更早报成员引用无法内联，
   当时尚无可重放的原实参证明。
   [行为夹具](../../../tests/integration/nested_sealed_call_replay.mjs)
3. **什么可以复用。** 只在完整组合树重放时，当前成员调用可借其原成员读取
   和严格相等的原实参用点。区间前缀和较早实参的单独校验仍使用原途径。
   同一读取跨捕获范围时保留原来的位置；将属性读取移到内外 callee 查找
   之前会改变成员替换后的行为，实包节选的反例验证了这一点。
   [实包行为](../../../artifacts/decompile/main-p22-actual-behavior/runtime.log)
4. **是否统一。** [完整组合重放](../../../src/source/phase_composition.cc)
   在已有的逐节点遍历中为当前调用复用根调用的精确用途检查。选区、实参
   顺序、接收者和异常派发仍由原证明独立核对，没有新增图、索引或求解。
   [位置与既有制品](../../../artifacts/decompile/main-p22-release-verify/verification.json)

## 短路谓词中的实参选值（2026-12-05）

1. **是否共因。** `440549/441447` 的 PC 207 报成员引用未内联。首个缺口
   在分相选区发现及重放。PC 123 的 `isNaN` 查找先于它的可选链实参，
   PC 160 的结果再驱动 PC 166 的谓词。旧前缀索引无法提出跨选值的调用
   归属。让外层选区可见后，旧前缀检查又把查找与调用当成两个必须连续
   的独立事件。API 17 的 O0/O2 夹具复现调用拒绝，普通路线可直接恢复。
   [首个候选检查](../../../artifacts/decompile/main-j26-proposal-gates/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-j26-release-verify/fixture-base.log)
2. **还会在哪里发生。** 调用结果参与短路测试、调用实参需要自己的选择，
   以及该测试处于另一个成员的实参内时，都有相同的先查找、再求实参、
   最后调用的顺序。夹具覆盖上述组合、短路跳过、替换查找到的函数、
   属性读取抛错及调用自己的异常。
   [独立编译与行为对照](../../../tests/integration/selected_predicate_call.mjs)
3. **什么可以复用。** 当前谓词的原始调用须在合流后向该谓词提交，且相同
   的被调值和实参区间必须由它自己的调用组证明。前缀保留相同的支配、
   Catch 派发及异常快照约束。独立前缀不得越过调用起始点。在第二个谓词
   内用 `Number.isNaN` 的夹具仍卡在跨区成员引用；其原接收者与前缀的
   联合证明有单独缺口。
   [发布方法行为反例](../../../artifacts/decompile/main-j26-actual-behavior/runtime.log)
4. **是否统一。** [选区发现](../../../src/source/phased_selections.cc) 复用
   原始用点和谓词前缀索引定位续接测试。[选区重放](../../../src/source/phase_selection_operands.cc)
   复用现有调用提交可用性和组依赖验证。同一个被调读取只有在对应调用
   组完成后才由调用接管，外层谓词保留调用结果本身。未增加图、索引或
   求解轮次。
   [实包字节和位置对照](../../../artifacts/decompile/main-j26-release-verify/verification.json)

## 模块顶层的正常与异常结束（2026-12-05）

1. **是否共因。** `325746/326062` 的入口树检查要求最末子语句直接为
   `ReturnStmt`，并逐条拒绝任何其他位置的返回。PC 779 分支到 PC 799
   正常结束，另一臂在 PC 797 抛错；两条路径都由已校验的末尾 `if` 表达。
   旧实现也在独立编译的直接抛错模块上拒绝。
   [字节码](../../../artifacts/decompile/main-next-bc90266-diagnosis/instructions.out) ·
   [基线复现](../../../artifacts/decompile/main-module-abrupt-final/baseline-fixture.log)
2. **还会在哪里发生。** 末尾分支可双臂抛错，也可一臂抛错、另一臂自然
   结束。受保护代码和捕获处理结束后可以经过共同的 `finally`。
   O0/O2 夹具覆盖这些路径、普通完成和函数内部的显式返回。末尾 `switch`
   的最后一臂复用相同规则，本轮还没有旧版实包对照。
   [编译夹具](../../../tests/integration/module_abrupt_completion.mjs)
3. **什么可以复用。** 只有普通完成与返回会到达同一模块出口，并经过
   相同的清理时，才保留返回操作数的求值并用源码自然完成。会跳过后续
   语句、直接离开循环或覆盖待处理异常的返回继续拒绝。单元检查覆盖
   `try` 中的尾返回及能覆盖异常的 `finally` 返回。
   [反例](../../../tests/unit/source/module_family_print_test.cc)
4. **是否统一。** [语法所有权校验](../../../src/source/tree_structure.cc)
   在同一次遍历中通过已有语句栈传递尾位置，供模块打印校验消费。
   没有新建图、另存语句表或重试；模块打印去掉了逐语句扫描返回的旧检查。
   原输入对应与异常校验仍独立运行。
   [实包位置及既有记录对照](../../../artifacts/decompile/main-module-abrupt-confirmed/verification.json)

## 旧版本 Sendable 的模块读取（2026-12-05）

1. **是否共因。** `1264548/1264727` 首先在输入阶段报 `kModuleOwner`。
   旧的归属检查把 Sendable 函数中的所有模块读限定为 Sendable 编码。
   固定前端在 API 12、17 生成普通本地读取。旧实现拒绝独立编译的
   版本，API 18 起的专用编码可以直接进入既有证明。
   [旧版夹具](../../../artifacts/decompile/main-model-tests/baseline-fixture.log) ·
   [输入与回编事实](../../../artifacts/decompile/main-model-real-recompile/verification.json)
2. **还会在哪里发生。** 构造器、该类的普通方法和带 `try/catch` 的方法
   可以读取同模块绑定。夹具用同一读取覆盖三种用途，按四种目标 API
   和 O0/O2 核对读取域、槽目标、守卫及成功和异常行为。宽槽复用同一
   ISA 提升，本轮未独立验证旧 profile 的宽槽实包或跨线程执行。
   [编译夹具](../../../tests/integration/sendable_legacy_locals.mjs)
3. **什么可以复用。** 旧 profile 的 Sendable owner、普通编码与本地槽
   同时成立时可沿用现有模块绑定证明。现代 profile、外部槽及普通
   owner 中的 Sendable 编码有独立反例。普通和专用编码分别按原 profile
   回编，槽目标与守卫也各自检查。
   [归属反例](../../../tests/unit/source/sendable_module_reads_test.cc)
4. **是否统一。** [共用归属检查](../../../src/source/module_reads.h) 读取
   profile 能力，供普通输入、分相输入和输出校验共用。发布校验通过
   既有模块别名目标核对本地性，旧 profile 下至多分配一份符号标记，
   沿用既有别名与表达式遍历，没有新增图与求解。
   [发布校验](../../../src/source/module_enclosure.cc) ·
   [公开源码及既有记录对照](../../../artifacts/decompile/main-model-verified/verification.json)

### Staging after a proved exception exclusion

A lexical frame allocation in the original `SCShopCartConfigManager` can
fail only due to resource exhaustion. Recovery already records this
contract-excluded exceptional route. Normal exception staging still expected
a source throw action for that row, even when forwarded and close staging
had accepted the same route proof. The normal consumer now borrows the
typed exclusion and verifies all live rows separately.

The rule applies to the existing unconditional exception exclusions,
including proved private cursor, receiver, enumeration, and yield checks.
Conditional guard and numeric exclusions still verify input provenance and
the appropriate catch destination. A missing source action with no exclusion
continues to fail. Another operation throwing before the same save must
still prove its own incoming definition. The unit test includes both cases
with the same snapshot as the excluded allocation.

A single index over the original exception exits replaces separate per-
operation target and iterator-exit columns. The topology and definition
solver are unchanged. Runtime validation reaches the published partial
host source for the real method. Its separate conditional frame ancestry
obligation still holds. See
[status](status.md#仓内动态-abc-d16ea822--资源异常边的快照复验2026-12-07)
for the staged tests, syntax verification, and matched artifact scope.

### Ordinary local reads in shared Sendable modules

The first refusal in `EffectiveMtaManager` was the Sendable read-owner
check at original PC 109. It is the same local binding obligation as the
older API case. The proof is different. A record marked shared uses the
actual shared `SourceTextModule`. `GenerateSendableFuncModule` keeps
that object in Sendable functions rather than allocating an isolate-heap
wrapper. For that object both the frame-based and function-argument local
read accessors use the same module and slot. The specialized read only
takes its lazy load/evaluate path for a wrapper.

Use the same owner predicate for synchronous and phased member inputs and
at publication. Input takes the property from the existing same-file,
same-record module context. Publication uses the independently verified
shared enclosure and its record-backed local alias. Encoded read domains,
slot names, guards, and exception dispatch are still checked against the
original input. The source emits the existing shared directive. The local
exception does not admit an external read or a specialized read in an
ordinary owner. Modern records with isolate-heap wrappers still require
matching read domains. The historical target-profile rule remains in
place for earlier emitter versions.

The compiled fixture uses API 18 and 24 at O0/O2. A same-size test-only
rewrite retains the local slots and the load-to-guard interval in a
constructor, a normal method, and a protected method, with an isolated
non-shared record as a counterexample. The real async method verifies the
phased route, with its ordinary local and specialized external reads.
The Ark Previewer test compares the equivalent encodings in a shared
fixture and recompiles the published spelling. Full application and
cross-thread execution remain unverified.

The inputs borrow the decoded record attributes. Publication uses its
existing alias census and shared enclosure. There is no new graph or
dataflow pass.
[Status and verification](status.md#仓内动态-abc-d16ea822--effectivemtamanager-的共享模块槽2026-12-07)

## 同一保护区域内的循环跳转（2026-12-05）

1. **是否共因。** `1248052/1248485` 的旧源码流图把保护区内的
   循环跳转也登记给 `finally`。图上出现从外层清理 PC 968 经
   共享保守分发点回到 PC 850 的路径，跳过了必需的异常快照，
   因此支配检查拒绝。新流级夹具在旧实现上能复现同一多余清理边。
   [首个失败](../../../artifacts/decompile/main-dbcache-stage-located/actual.log) ·
   [多余路径](../../../artifacts/decompile/main-dbcache-stage-path/actual.log)
2. **还会在哪里发生。** `break` 和 `continue` 都可能退出当前循环
   的局部控制，同时仍留在包住它的 `try` 或 `catch`。流级测试
   分别改变两种跳转的目标与保护区域关系。定向集成测试复核嵌套 try、
   局部循环及跨清理的既有完成路线。
3. **什么可以复用。** 跳转和目标语句共享同一个最近的活跃
   `finally` 时，保留直接跳转和目标本身的正常后继。跨出该区域的
   跳转仍保留原清理边。异常端口、返回及挂起的原校验继续执行。
   [四组流级对照](../../../tests/unit/source/recovery_flow_test.cc#L3804)
4. **是否统一。** [源码流构建器](../../../src/source/recovery_flow.cc)
   在访问语句时记录现有的保护上下文，`Abrupt` 用它判断所有同类
   跳转。索引只在遇到活跃 `finally` 时分配，查找为常数时间。
   该修复沿用现有流图和快照校验。跨多个清理区域的保守完成分发仍是
   单独的表示限制。
   [原始动作位置和既有记录对照](../../../artifacts/decompile/main-dbcache-verified/verification.json)

## 可选链中的连续成员调用（2026-12-05）

1. **是否共因。** `984440/984622` 的 `split` 结果随后被用作
   `join` 的属性基值和 VM 接收者。共同选值分析已识别这些操作属于
   同一个成员 Reference，但只为 Phi 值跟踪这条边。原始选值脱离
   `Span.create` 的实参区间，提前读取的 `Span.create` 在 PC 126
   因此缺少完整的调用证明。O0/O2 双调用复现同一拒绝；单调用能保留
   选值归属，去掉左侧选值后也能输出。
   [实包区间追踪](../../../artifacts/decompile/main-textarea-builder-trace/real.log) ·
   [双调用](../../../artifacts/decompile/main-textarea-joint-trace/full.log) ·
   [单调用](../../../artifacts/decompile/main-textarea-joint-trace/single-call.log)
2. **还会在哪里发生。** 链式调用的任意中间值都可能同时供下一次
   属性查询和 receiver 使用。夹具覆盖命名和计算属性、短路和显式保存，
   并在先前读值会替换被调函数时验证原来的求值顺序。旧的独立调用和
   复合实参证明由相同定向套件复核。
3. **什么可以复用。** 基值必须属于真实被调属性的首个输入，receiver
   必须与之同一。已有普遍读取、重复接收者及保留边的条件继续限制候选。
   提前求实参会改用被替换的函数，额外添加可选守卫会吞掉中间结果为空
   引起的 TypeError。行为对照分别验证了这两个反例。
   [夹具及反例](../../../tests/integration/logical_reference_ownership.mjs)
4. **是否统一。** [共同选值证明](../../../src/source/joint_selection_use.cc)
   为 Phi 和操作结果复用同一个成员 Reference 判定和原有用点关系。
   已有的区间校验继续独立证明原始调用、receiver、顺序及效果。这项
   修复没有新建图、索引或重试。
   [实包位置及既有记录对照](../../../artifacts/decompile/main-textarea-builder-verified/verification.json)

## 展开实参中的导入调用（2026-12-05）

1. **是否共因。** `640589/643346` 的 PC 63、133 各读取一次导入
   函数，并通过配对的 TDZ 守卫。数组分析已把这些读取绑定到各自的
   被调者位置，选值分析却把守卫计为第二次观察，导致 PC 40、124
   的合流无法通过数组求值顺序校验。固定编译器的 O0/O2 近邻在相同
   证明处拒绝。
   [实包首因](../../../artifacts/decompile/main-celia-converse-current/refuse-real.log) ·
   [O0 基线](../../../artifacts/decompile/main-celia-converse-fixtures/pre-fix.log) ·
   [O2 同形追踪](../../../artifacts/decompile/main-celia-converse-current/refuse-fixture.log)
2. **还会在哪里发生。** 普通绑定调用可以出现在私有数组的元素或
   展开操作数中，也可以嵌套为另一调用的实参。夹具覆盖独立调用、
   嵌套的导入调用以及连续两次展开，已有定向测试覆盖成员 Reference、
   缓冲数组和不同迭代路径。当前验证集中在显式守卫的导入读取。
3. **什么可以复用。** 字面量必须已证明读取属于当前调用的唯一被调者
   位置，配对守卫之外的其他读取仍参与计数。前缀仍逐项检查顺序和 catch，
   字面量区间独立校验物理事件和选值合流。将导入读取延迟到实参求值后会
   改为调用替换后的函数，测试明确要求这种改写产生不同轨迹。
   [夹具及反例](../../../tests/integration/phased_nested_array_selection.mjs)
4. **是否统一。** [调用选值证明](../../../src/source/phase_selection_operands.cc)
   复用字面量计划的 `NestedLiteralUse` 和 `PhaseCorridors::SoleUse`。
   已归属的被调者保留原有位置，选值与数组区间继续由现有路径独立验证。
   这项修复没有新增图、索引或重试。
   [实包输出、位置与既有记录对照](../../../artifacts/decompile/main-celia-converse-verified/verification.json)

## 短路分支入口的异常快照（2026-12-05）

1. **是否共因。** `574443/575046` 在 PC 331 校验比较值时拒绝。
   异常计划在选值的分支入口操作 103 安排共享快照，覆盖 PC 323 的属性
   读取。生成器在短路右侧输出了快照，旧校验器跳过该分支的 Before，
   随后把快照的赋值误认成 PC 331 的比较结果。
   [原始边、快照入口与消费记录](../../../artifacts/decompile/main-contact-service-current/edge-trace.log)
2. **还会在哪里发生。** 任何前置保存落在短路右侧纯分支入口、而其后
   选值或调用可能进入同一处理器的情况都必须消费该保存。同步及 async
   的 O0/O2 近邻覆盖可选属性读取、高于阈值和读取失败。固定前端的近邻
   已能发布。实包另外覆盖比较转换抛错、跳过右侧及两层关闭处理。
3. **什么可以复用。** 快照的原始异常边、保存槽与输入仍须逐项匹配。
   分支在原本的 Commit 处检查目标和边复制。右侧被跳过时仍不执行
   快照或取值，进入处理器时仍收到原边保存的行集。
4. **是否统一。** [条件路径校验](../../../src/source/tree_flow.cc) 在
   每个 Before 先沿用 `TreeEdgeFlow::Stage`，再处理分支或表达式自己
   的义务。构建器和异常计划无需新索引、重建或额外重试。
   [实包行为、位置及字节对照](../../../artifacts/decompile/main-contact-service-verified/verification.json)

## 捕获参数默认值中的数组元素定义（2026-12-05）

1. **是否共因。** `478933/479461` 的单值默认参数证明先在 PC 24
   拒绝嵌套对象分配。负责复合默认值的通用证明随后在 PC 39 拒绝数组的
   自有索引定义。O0/O2 夹具的同类默认值复现拒绝，空数组近邻走已有的
   单次分配证明。
   [实包通用证明诊断](../../../artifacts/decompile/main-search-state-current/expression-trace.log) ·
   [O0/O2 基线](../../../artifacts/decompile/main-search-state-fixtures/pre-fix.json)
2. **还会在哪里发生。** 空数组、带缓冲前缀的数组和嵌套在对象字段内的
   数组都可以继续追加私有元素。编译夹具覆盖三者交叠、元素调用抛错和
   已提供实参时跳过初始化。阶段反例覆盖接收者逃逸、非自有数组写入和
   索引间隙。动态索引、展开和稀疏元素需要对应的游标、迭代器或空洞证明。
3. **什么可以复用。** 默认值的原有直线区域必须拥有分配和全部元素定义。
   同一个值只向初始化表达式交付一次，数组在写完前不能被其他操作观察。
   常量索引从已验证的数组前缀连续递增。签名复验对照字面量池、位置和
   定义顺序，恢复流仍将每个原始定义的异常对应到该调用的出口。
4. **是否统一。** [参数表达式证明](../../../src/source/parameter_expression.cc)
   复用 [数组索引方程](../../../src/source/array_initialization.cc)。
   数组元素和对象字段共用现有的定义归属、使用计数和求值顺序校验。
   签名构建复用现有的表达式槽保存元素事件，只有实际存在对象字段时才
   分配属性位置表。本次扩展没有新增图、求解或构造重试。
   [行为、映射和字节对照](../../../artifacts/decompile/main-search-state-parity/verification.json)

## 终结分支的分相选值（2026-12-05）

1. **是否共因。** `3337277/3338400` 在 PC 150 构造返回值时拒绝。
   PC 87 的选值拥有原始 SSA 合流，但投影把两个结果保留在终结分支中，
   根节点没有后继语句可放置表达式消费者。旧求值计划仍迁移该选值，
   表达式构建只取到了分支条件。
   [投影及表达式诊断](../../../artifacts/decompile/main-grade-member-verified/next-projected-trace.log)
2. **还会在哪里发生。** 同一个函数内，空值合流、显式分支或多级谓词
   都可能连接到共用的返回。固定前端 O0/O2 的空值和显式判空近邻
   保留了自己的控制位置，基线已能发布。实包和夹具覆盖读取或日志
   抛错后返回原值、以及零值和其他假值保持原值。未观察到固定前端
   生成实包的终结分支布局。
3. **什么可以复用。** 源码控制已有终结分支时，根选值保留原本的
   Phi 写入和转移，除非控制能为表达式及消费者提供同一路径的落位。
   嵌套选值仍按父区域校验，已证明的 forward 值区域仍按原合流核对。
   [实包位置及近邻对照](../../../artifacts/decompile/main-suspended-dialog-verified/verification.json)
4. **是否统一。** [求值计划](../../../src/source/evaluation_plan.cc) 从已有
   控制布局收集少量分支边界，供选值准备与独立复验按原相位编号查询。
   语句路线沿用现有分支、Phi 复制和异常边校验。记录分支边界仅用于限制
   表达式迁移，没有新增控制图、求解或构造重试。

## 迭代器关闭入口的合流值（2026-12-05）

1. **是否共因。** `1442135/1442377` 在 PC 403 的关闭内部边留下无源码
   所有者的赋值。PC 485 的下一组赋值也来自同一遗漏：求值计划把源码控制
   保留的入口边与关闭内部边都标为隐式。入口两臂在 PC 328 和 334 选出的
   值已有普通 Phi 槽，两处关闭内部 Phi 都只传递这个值。
   [基线与逐边诊断](../../../artifacts/decompile/main-grade-member-current/trace-values.log)
2. **还会在哪里发生。** 跳出内层循环时，包含空值分支或多个赋值来源的
   合流都可能落在关闭首块。实包覆盖多次外层迭代、未命中、空值、有效值
   和关闭失败。固定编译器生成的 O0/O2 嵌套循环近邻早已能发布，未复现
   实包的入口合流布局。关闭异常边、占用协议私有状态以及跨轮而缺少同一
   激活证据的输入，仍需要各自的证明。
3. **什么可以复用。** 当原始普通边由已验证的源码控制保留时，入口 Phi
   仍在该边写入。关闭内部 Phi 复用这个槽前，仍须验证值身份、支配和循环
   激活。带任何未落位输入的 Phi 仍不能充当槽。定向单测覆盖这样的混合
   输入、异常重入与绕过写入的反例。
   [阶段与行为测试](../../../artifacts/decompile/main-grade-member-verified/targeted-ctest.log)
4. **是否统一。** [迭代器求值计划](../../../src/source/for_of_evaluation.cc)
   借用已验证的控制边，用已有的节点标记记录普通入口边。求值校验从相同
   控制输入复核分配，Phi 别名沿用已有的身份和可用性分析，源码树继续检查
   赋值与位置。每份计划最多单遍访问现有控制边，没有新增构图和求解。
   [实包位置证据](../../../artifacts/decompile/main-grade-member-verified/verification.json)

## 普通函数的迭代器关闭帧合流（2026-12-05）

1. **是否共因。** `1379323` 在处理器 PC 772 失去唯一词法帧。循环体的
   26 条来边携带 PC 337 创建的帧，另三条经过 PC 581 的出栈。其中
   PC 685 的比较异常不可达，PC 710、712 的异常属于返回前的迭代器关闭。
   固定前端 O0/O2 的同步、异步和带 `await` 的普通函数复现相同的拒绝与
   来边分类，类成员近邻早已能保留条件绑定。
   [实包物理帧及关闭证明](../../../artifacts/decompile/main-logout-manager-current/trial-owned.log)
2. **还会在哪里发生。** 关闭属性 getter 抛错、调用抛错和返回非对象会
   沿这条路进入外层 `catch`。实际读取发生在额外 `POPLEXENV` 之后。对
   编译近邻的 Ark Previewer 核对观察到 `SharedFunction`，与锁定运行时的
   `LexicalEnv::RESERVED_ENV_LENGTH` 和 `GlobalEnv` 字段顺序一致。普通循环
   体异常仍观察到闭包捕获的字符串。尚没有在源码中保真表达该运行时槽的
   证明，也未执行真实样本的原始完整应用。
   [Ark 轨迹](../../../artifacts/decompile/main-logout-manager-verified/ark-frames.json)
3. **什么可以复用。** 普通函数必须从既有关闭关系得到真实来边，绑定视图
   必须保持普通路径的声明并经独立值流、ABI、树和位置验证。源码在代表性
   布局上保留普通路径，整个 record 仍标记为未完成。编译夹具覆盖循环耗尽、
   正常关闭、循环体错误以及体错误与关闭错误同时发生。关闭错误的绑定值
   仍不能用这份普通路径证明代替。
4. **是否统一。** 既有 `CloseArrivals` 和 `BindCloseArrivals` 负责来边证明
   与绑定视图。共享的 `ConditionalFrameBinding` 走同一发布门控，只有完整
   的源码侧证明可以移除缺口。改动只传递已有候选，未增加建图和求解。
   [定向测试](../../../artifacts/decompile/main-logout-manager-current/ctest.log)

## rest 前的默认参数回调（2026-12-05）

1. **是否共因。** `1277102/1277359` 通过词法 TDZ 检查后在 PC 65 的
   属性读取被拒。O0/O2 的具名属性、计算属性和方法调用均在相同
   `RestOwnershipError::kOrder` 拒绝。具名夹具也覆盖了读取已有 Language
   值的外层参数槽，其降低没有编码 TDZ 检查。
   [基线与反汇编](../../../artifacts/decompile/main-retry-utility-current)
2. **还会在哪里发生。** 代理、属性键转换、getter 返回或抛出、带接收者
   的调用和多个按顺序执行的默认项复用同一规则。默认值把读取 `tail`
   的本地闭包交给回调时，原行为可以观察到 TDZ；两个编译等级保持拒绝。
   还没有本地闭包不逃逸时的复用证明。
3. **什么可以复用。** 原输入和源码均以同样顺序执行可观察求值。原生 rest
   只能跨过访问不到当前实参槽及私有帧的求值。严格边界、原实参窗口、未
   提前观察标量槽、异常出口和单次数组创建均独立检查。阶段测试保留对
   非严格调用帧和物理实参被改写的拒绝；端到端对照核对异常对象和 rest
   元素身份。
4. **是否统一。** [`ProveRestOwnership`](../../../src/source/rest_ownership.cc)
   用同一套效果分类和现有前缀遍历为属性、计算键、调用等建立数组隔离，
   没有增加图或求解器。语法和 ABI 借用相同版本的单元计划；词法读取的
   TDZ 配对仍属于 `ProveGuardedReads`。
   [定向验证](../../../artifacts/decompile/main-retry-utility-current/ctest.log)

## rest 前的默认参数 TDZ 检查（2026-12-05）

1. **是否共因。** `1162032/1162313` 在 rest 的前缀检查拒绝 PC 36
   的外层词法读取。固定前端 O0/O2 的 async 闭包与模块级 async 函数均
   复现 `kParameters > kOrder`。同形同步夹具旧版走正常路线并已恢复，
   未出现分相交接丢失。上一条 `AgErrorCatcher` 的私有槽读取仍沿用
   私有槽初始化证明。
2. **还会在哪里发生。** 默认值可以读任意深度的外层 `let`，也可以位于
   类成员内。仓内类方法和编译闭包、模块级函数已验证。单元夹具覆盖复制
   与基本块拆分，也覆盖用户 handler 和失效版本两个反例。尚无可回放的
   Sendable 默认参数样本，跨用户 `catch` 的情况仍未建立等价证明。
3. **什么可以复用。** 同一分相图上的词法读取和 TDZ 检查都有证书、
   两个事件均在 rest 前缀内且失败直接离开当前方法。调用方提供参数时
   仍会跳过整个默认分支。已有私有标量的覆写和运行时实参窗口检查继续
   生效。缺少证书、用户调用和方法内处理器均保持拒绝。
4. **是否统一。** [`ProveGuardedReads`](../../../src/analysis/guarded_reads.cc)
   持有配对及异常证明，[rest 所有权](../../../src/source/rest_ownership.cc)
   在语法和 ABI 两处消费同一证书。配对复用现有图和已验证结果，既有绑定、
   树语义和异常校验分别验证源码侧义务。
   [测试与证明边界](rest-declarations.md#guarded-lexical-defaults-before-rest)

## 迭代器关闭失败后的无观察出栈（2026-12-05）

1. 分相环境分析先在异常合流拒绝。提前返回路径已经弹出迭代项环境，
   关闭失败会进入仍为循环体异常保留的处理器。两种来边因此携带不同的帧。
   仓内实包与 SDK O0/O2 生成的普通类方法复现同一条件绑定缺口。
   [实包分析和编译近邻](../../../artifacts/decompile/main-backup-data-source-current/terminal-close-evidence.md)
2. 在相同循环外再加一个会调用用户代码的 catch，关闭失败会真正抵达该
   调用，四个编译组合均保留缺口。阶段测试还检查丢失出栈、再次出栈、
   异常载荷变化和循环。模块级普通函数也有相同的出栈形态，当前发布路线
   尚需把普通函数创建点的 GlobalEnv 证据交给此证明。
   [运行反例](../../../artifacts/decompile/main-backup-data-source-fixtures/outer-try-18-O0-tail-relation.log) ·
   [测试](../../../tests/unit/analysis/completion_relation_test.cc)
3. 所有被排除的比较异常仍使用原有关闭证明。每条可发生的关闭失败来边，
   都必须经原帧 SSA 和 Phi 输入回溯到调用入口。只有固定运行时的普通模块
   入口直接创建且没有额外词法帧时，才能证明该入口是 GlobalEnv。发布版的
   单次出栈可读取其已有的 BaseEnv 槽。后续必须只用纯标量计算和显式重抛，
   最终把同一个异常交给调用方。再次出栈和可执行用户代码的路径均阻止此证明。
   [运行时入口](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/jspandafile/panda_file_translator.cpp#L195) ·
   [运行时出栈](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/interpreter/interpreter-inl.cpp#L4648)
4. 关闭完成分析复用已有的原始事件索引和寄存器 SSA，沿已分类的关闭异常
   来边查验有限尾部。帧分析沿原有入边和祖先查询检查入口，包括循环回边，
   只在遇到未归一的 Phi 时分配访问标记。构树仍走现有的原生迭代器复验，
   在核对实际类创建点后才解除条件绑定标记。
   [关闭分析](../../../src/source/close_completion.cc) ·
   [帧等价证明](../../../src/analysis/environment_frame_projection.cc)

## rest 前读取私有捕获槽（2026-12-05）

1. 共享原因。rest 所有权证明接受已验证的私有环境初始化，却把随后读取
   同一环境中的已初始化值视作可能观察 rest 分配的效果。样本在参数的
   默认值分支前被拒，固定编译器的异步函数、静态异步方法和引用前序
   参数的默认值在 O0/O2 复现同一检查。
   [旧版夹具](../../../artifacts/decompile/main-ag-rest-final/baseline-fixture.log)
2. 相近情况。无默认值的异步写法与普通函数的同形默认值保持五份制品
   逐字节一致。读取其他私有槽和读取存放 rest 原始实参的槽分别是正例
   与反例，覆盖寄存器搬运和拆块。读取外部环境槽及默认值调用用户
   代码仍被拒。带用户代码的默认值要另证异常和形参初始化顺序。
   [对照](../../../artifacts/decompile/main-ag-rest-final/verification.json) ·
   [阶段与行为测试](../../../artifacts/decompile/main-ag-rest-final/ctest.log)
3. 复用范围。可跨越的读取必须从已有环境证明解析到本次调用在 rest 前
   分配的私有环境，值域必须是语言值，且无独立 guard 或异常分派。
   同一存储上的提前读取会阻止把原始标量存储当作可抹去的搬运。
   默认值的迁移、可调用对象的 `.length` 和数组新鲜度仍经各自证明。
   [反例与复验](../../../tests/unit/source/rest_ownership_test.cc) ·
   [行为测试](../../../tests/integration/captured_defaults_with_rest.mjs)
4. 统一机制。`ProveRestOwnership` 的现有环境解析同时处理私有读写。
   标量覆盖检查用原槽身份和原遍历保留提前读取，独立复验重导完整的
   类型化事件清单。正常和分相路线复用同一规则。该修复未新增图、
   邻接表、索引或求解。
   [实现](../../../src/source/rest_ownership.cc)

## 分相调用实参的求值区间（2026-12-05）

1. 共享原因。分相谓词索引从用途关系发现候选归属。旧版沿成员调用的
   求值区间遍历时，一个更晚的候选测试在发现阶段认领了前面调用的首个
   实参。该候选最终未发布，独立复验遍历同一区间时认领了这个实参，
   与已发布的归属清单不一致。O0 夹具复现同一处清单比较失败。
   [实包追踪](../../../artifacts/decompile/main-mission-chained-index/trace.log) ·
   [夹具追踪](../../../artifacts/decompile/main-mission-final/baseline-fixture-trace.log)
2. 相近情况。分相路线验证了直接等待调用结果以及先保存结果再遇到
   `await` 的写法。O2 对应写法与旧版输出逐字节一致。若把后续测试
   改成带复用读的 `(test || log.ok()) && log.use(test)`，O0 近邻仍在
   求值计划复验拒绝，需另查其归属冲突。
   [近邻追踪](../../../artifacts/decompile/main-mission-final/other-fixture-trace.log) ·
   [输出对照](../../../artifacts/decompile/main-mission-final/verification.json)
3. 复用范围。候选子测试的控制点必须支配当前实参求值区间的终点，才
   能代管区间内的谓词前缀。当前区间仍核对精确的实参用途、顺序和异常
   分派。夹具从首个实参替换成员属性，验证调用仍使用原先读取的成员，
   并核对原接收者、可选链短路、挂起前后效果和原异常对象。已有嵌套
   调用和祖先调用的前缀用例继续通过。
   [行为测试](../../../tests/integration/phased_argument_prefix.mjs) ·
   [定向结果](../../../artifacts/decompile/main-mission-final/ctest.log)
4. 统一机制。发现和独立复验都经 `OperandSelections::Prefix` 使用
   同一条控制可达条件，借用谓词效果顺序已经持有的支配树。每次匹配
   只需常数时间的支配查询。原区间遍历、异常检查和最终归属清单仍由
   原入口复验。
   [实现](../../../src/source/phase_selection_operands.cc)

## 派生构造器的隐式接收者返回（2026-12-05）

1. 共享原因。锁定前端的 `CheckIfSuperCorrectCallBeforeReturn` 为裸返回
   生成接收者检查，并由 `AddCatchBlockForImplicitSuperCallChecks` 把该异常
   交给独立的重抛出口。旧布局试图把这个出口放进仍活跃的用户 try，实际记录
   和 SDK O0/O2 夹具均先以 `kCrossingScopes` 拒绝。
   [实包分派](../../../artifacts/decompile/main-backup-shared-catch/dispatch.txt) ·
   [夹具旧版](../../../artifacts/decompile/main-backup-implicit-return/earlier-baseline.log)
2. 相近情况。转发分析验证了寄存器复制和拆分跳转，并拒绝绕过守卫进入返回、
   返回另一值、路径上存在可观测操作和捕获后实际处理异常。父构造器抛错但被
   用户 catch 捕获时，裸返回仍须在该 catch 外报 `ReferenceError`。直接写
   `return this` 会改变异常去向。带额外源级清理的组合仍需单独证明。
   [行为反例](../../../artifacts/decompile/main-backup-shared-catch/return-observation.json)
3. 复用范围。正常路径必须只返回守卫检查的原 SSA 值，且这段路径只有该守卫
   能进入。异常路径必须把原捕获值交给调用方。派生构造器现有路径证明再确认
   该值是本次调用的接收者。源码保留裸返回的检查，位置表同时保留守卫和返回。
   [定向验证](../../../artifacts/decompile/main-backup-implicit-return-final/verification.json)
4. 统一机制。`AnalyzeExceptionForwarding` 在同一次反向拓扑遍历推导重抛和
   返回，`CallerExits` 复用原异常路由。失败重试复用未发布的异常图，只有
   分派改变才更新依赖可达性的 SSA 和环境事实。树校验验证返回操作数，打印
   只省略经证明的接收者读，也保留其源码边界。
   [阶段与端到端测试](../../../artifacts/decompile/main-backup-implicit-return-tests/final-ctest.log)

## 共用 catch 入口的唯一活跃归属（2026-12-05）

1. 共享原因。区域分析把“这行表项没有异常分派”和“handler 代码不执行”
   同时作为不活跃条件。文件可有两行指向同一 Catch phase，活跃行使
   handler 代码可达，进而错误保留零分派的行。`RegionIndex` 又为两行索取
   同一个 catch 绑定。显式长度和推断长度的测试都检查该归属不受编码方式影响。
   [旧版定向测试](../../../artifacts/decompile/main-backup-shared-catch/baseline.log)
2. 相近情况。一个共享入口有两个活跃分派时，不能把任意一方标成不活跃。
   `BackupReportInfo.ets` 的构造器和 O0/O2 夹具属于后一类，仅靠入口归属
   证明无法恢复。构造器中裸 `return`
   的接收者检查可以在用户 catch 之外发生，而 `return this` 的显式读取会
   在其内抛错。
   [运行对照](../../../artifacts/decompile/main-backup-shared-catch/return-observation.json)
3. 复用范围。原始异常边只能选中同入口的一行，另一行才可以共享该活跃
   handler 的地址而没有词法作用域或绑定。无共享者的正常进入仍由原入口
   校验负责。测试用伪造的绑定和活跃所有者核对下游独立校验会拒绝。
   [测试结果](../../../artifacts/decompile/main-backup-shared-catch/ctest.log)
4. 统一机制。`BuildExceptionRegions` 保留原始分派计数，仅在活代码对应
   零分派行时复用已分配的区域次序缓冲查找唯一所有者。`RegionIndex` 消费
   不活跃证明。原始事件复验用已分配的可达性标记缓冲独立核对分派。无需
   复制或重建控制图，也不重复求解寄存器值流。

## 外置控制转移返回 catch（2026-12-05）

1. 共享原因。`BuildExceptionRegions` 先确认 catch 的私有路径，再按外层保护
   范围截断 handler。若被截掉的路径又返回原 handler，校验就会把同一条私有
   路径误判为外部进入。`AlbumProtocol.ets` 和未写 handler 长度的夹具都在
   `kNormalEntry` 停止。
   [真实路径](../../../artifacts/decompile/main-album-scope-trace/trace.log) ·
   [夹具旧版](../../../artifacts/decompile/main-album-protocol-final/baseline-test.log)
2. 相近情况。`OutlinedHandlerReentry` 比较单独跳转、跳转拆块并携带寄存器拷贝、
   单向退出、带副作用的路径以及另一个 handler 也能进入的路径。已有
   `NestedHandlerExit` 和 `OutlinedHandlerCopies` 同跑。跨过真实效果的转移
   需要单独的派发证明。若物理位置更远的转移跳回桥内，超出已纳入范围的路径
   仍由原入口检查拒绝，这类布局尚待验证。
3. 复用范围。未记录长度的内层 catch 可以纳入私有的返回边及其所在的无效果
   区间。已记录长度仍做独立校验。夹具在三个 ISA 版本对比显式范围，验证
   原始保护与 handler 归属已一致。真实记录完整恢复并通过 TS 语法检查。
   [定向证据](../../../artifacts/decompile/main-album-protocol-final/verification.json)
4. 统一机制。异常区域分析复用已验证的 `ExceptionFlow`、已标记的私有路径和
   同一份惰性效果前缀表。仅在原范围截断已到达的路径时检查返回边。没有
   新图或另一次求解，原正常入口、异常分派与下游值验证继续检查各自义务。

## 参数快照与捕获初始化（2026-12-05）

1. **共因。** 真实方法在捕获槽首次写入前复制自己的帧参数。分相私有前缀
   将该复制计为可能观察捕获槽的事件，导致后续闭包的语言值前提失败。
   含异常处理的独立互递归夹具加一次 `arguments` 读取，旧版也在同一
   捕获初始化检查拒绝。
   [真实记录](../../../artifacts/decompile/main-mathjs-import-current/record/manifest.json) ·
   [SDK 复现](../../../artifacts/decompile/main-mathjs-import-final/baseline-test.log)
2. **近邻。** 当闭包确实在初始化前执行时，O0/O2 夹具仍观察到原
   `ReferenceError`。已有覆盖保留不同调用各自的闭包环境、局部 catch、
   回退抛出和过早将函数交给回调。适用的帧内动作还包括同效果域的 rest
   参数副本，实包验收覆盖 `arguments` 路线。
   [行为对照](../../../tests/integration/phased_capture_prefix.mjs)
3. **适用条件。** 原操作的正常及抛出前效果限于帧参数读取与私有分配。
   初始化 Commit 仍需覆盖原观察点，异常处理器仍在原可达性检查中。
   这份证据只用于闭包将来的语言读取，不让创建位置本身获得初始化值，
   也不授予 Defined 前提。
4. **所有者。** `BuildPhasedCapturePrefixes` 使用已有语义效果和原有
   支配区间，`ExceptionScopeFacts::Rebase` 按原规则消费证据。无新增图、
   索引或求解。[分相初始化证明](../../../src/source/phased_capture_prefix.cc)

## switch 回退中的谓词选值（2026-12-05）

1. **共因。** `SearchContentSmartCard.mjs/4168658` 的两次判空分别汇合
   为后续谓词的输入。switch 回退的合流用途查询原来只向前找成员实参，
   遇到无结果的分支就停，因而遗漏了这两个已确定的条件用途。SDK O0 的
   嵌套对象夹具也报成员引用拒绝。
   [控制和 Phi 跟踪](../../../artifacts/decompile/main-search-content-smart-card-block-facts/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-search-content-smart-card-final/baseline-test.log)
2. **近邻。** 两个字段分别使用独立的判空、早先已保存的对象和另一臂的 getter。
   O0/O2 对照验证 null、undefined、各类假值、对象身份、接收者、方法替换
   与异常顺序。原独立 switch、贯穿和默认臂仍由既有对照覆盖。多个用户读取
   同一合流值的条件以及需要另一个控制所有权冲突的分派仍按原规则处理。
   [编译夹具](../../../tests/integration/switch_suffix_reference.mjs) ·
   [定向测试](../../../artifacts/decompile/main-search-content-smart-card-final/ctest.log)
3. **适用条件。** 原各臂必须已由分派走廊证明到达同一 Phi 合流，分派自身
   不包含触发回退的冲突。合流值的唯一原始操作数用途经已有 eager 链进入
   后续分支的条件。普通控制构建、选区及成员引用仍分别复验作用域和效果。
4. **所有者。** `IndexJoinUses` 在现有的 缓存原始用途的查询中同时记录
   谓词和成员实参。规划器和其复验共享同一发现规则，依然从原控制流和
   Phi 边取证。本次没有新建图、复制原边或增加求解。
   [实现](../../../src/source/switch_region.cc)

## 构造实参中的选择、捕获守卫与较早成员更新（2026-12-05）

1. **共因。** `SelectContentHandler.mjs/4128585` 的最终校验在外层
   调用报效果顺序失败。更早的选择发现已因构造的后续捕获实参被拒，
   构造的区间因此无法和前一个成员更新组成同一调用。O0/O2 的独立闭包、
   选择和构造夹具也在旧版报求值顺序失败。
   [原顺序拒绝](../../../artifacts/decompile/main-select-content-handler-current/record/manifest.json) ·
   [构造选择拒绝](../../../artifacts/decompile/main-select-content-refusal-detail/trace.log) ·
   [夹具基线](../../../artifacts/decompile/main-select-content-focused-baseline)
2. **近邻。** 夹具涵盖命名属性递增、递减和计算键递增，并核对空接收者、
   两个选择臂、先取原方法引用、BigInt、局部捕获的未初始化与已初始化状态、
   setter、构造和调用的抛出路径。删除 TDZ 读取的变异必须产生不同的轨迹。
   实包的可选方法调用已恢复，另一个带局部 catch 的闭包近邻中，可选实参
   仍可能报顺序或归属拒绝。
   [行为对照与反例](../../../tests/integration/selected_constructor_suffix.mjs) ·
   [近邻结果](../../../artifacts/decompile/main-select-content-focused-probe)
3. **适用条件。** 后续实参必须有原来的唯一读取位置，由当前 eager 消费者
   直接读取，顺序在已证明的选择之后。捕获读取已配对的 TDZ 守卫必须在同一
   走廊按原派发经过，守卫是该实参的完成事件。合成重放仍核对唯一所有权、
   精确使用点、其他实参相对次序、异常状态和原成员接收者。
4. **所有者。** `OperandSelections::LaterOperands` 使用已有的后续实参
   检查和捕获守卫配对。已发布的实参位置由现有 `phase_references` 提供给
   构建和独立重放。只在遇到这样一个带守卫的 eager 实参时，将现有成员更新
   规划移到原检查合成之前。后续阶段从成员更新的已有所有者索引扩展已验证的
   原始事件覆盖。无新增图、索引或求解。
   [分相选择](../../../src/source/phase_selection_operands.cc) ·
   [合成重放](../../../src/source/phase_composition.cc)

## 字面量内 await 的异常暂存（2026-12-05）

1. **共因。** `MovingPhotoController.mjs/1996088` 的统一暂存方案已
   恢复外层方法引用，原 `BuildExceptionCopyEmission` 却将字面量
   分配当作内部 await 的值消费点。API 18 的 O0/O2 数组夹具在同一
   可用性检查拒绝，覆盖了同一所有者的另一条路线。
   [实包阶段证据](../../../artifacts/decompile/main-moving-photo-stage-current-trace/record.log) ·
   [数组基线](../../../artifacts/decompile/main-moving-photo-awaited-literal-final-test/baseline.log)
2. **近邻。** 已验证数组元素、连续 await、对象字段与值在后续成员
   调用中的使用。对象作为实参、先保存对象和带三元字段的八个 O0/O2
   近邻保留原产物。提前 await 会改动拒绝时哪些字段已执行，测试
   能区分该变异。仅在条件臂挂起且各臂异常快照不同的编译形态仍待
   定向覆盖。
   [源码夹具](../../../tests/integration/phased_literal_field_root.mjs) ·
   [制品对照](../../../artifacts/decompile/main-moving-photo-controller-release/verification.json)
3. **适用条件。** 字面量已有事件归属与 `NestedLiteralUse` 必须指出
   同一暂存组中的活跃操作数。该操作数解析出的 SSA 值必须等于 await
   的结果，成功 Commit 必须支配该确切消费点。共享暂存仍检查派发、
   快照内容和写入位置。本规则沿用非字面量及其他挂起类型的原准入。
4. **所有者。** `BuildExceptionCopyEmission` 复用现有字面量归属、
   操作数索引和效果顺序的支配结果。独立复验继续重算同一暂存检查，
   后续源码流核对每个抛出点的暂存值。没有新增图、图复制或求解。
   [字面量事件视图](literal-event-view.md#await-operands-and-catch-snapshots)

## 迭代器关闭后的 catch 绑定（2026-12-05）

1. **共因。** `ThemeResourceController.mjs/1957623` 和类尚未准备的 O0/O2
   夹具都在解析关闭后的原异常目的地时发现 Catch 映射缺失。前一阶段有
   原 Catch 与语法绑定的对应，动态单元检查因捕获普查未完成将其撤销。
   去除关闭协议的源码投影单测也核对了同一阶段交接，覆盖普通 throw。
   [旧版跟踪](../../../artifacts/decompile/main-theme-resource-controller-reset-trace/record.log)
2. **近邻。** 类可位于 try 之前或 catch 中，原异常可来自迭代器方法或
   循环体，返回的关闭异常也可进入同一处理器。保留到方法退出后的类成员
   捕获可继续区分多次 catch，各次绑定共享的变异能被检测到。更复杂的
   累计写入加类声明夹具已保留 Catch 映射，仍有待定位的树校验拒绝。
   [编译变体](../../../artifacts/decompile/main-theme-resource-catch-variants) ·
   [后续拒绝证据](../../../artifacts/decompile/main-theme-resource-catch-candidate-trace)
3. **适用条件。** 语法 catch 的参数和块必须与原处理器一一对应。进入
   处理器时先进入块的作用域，再初始化参数。共同生命周期检查在同一
   作用域和分配事件时直接确认重置等价。绑定已移动、分配点改变或异常
   先到 `finally` 时，沿用动态单元与派发检查。验证未覆盖含更复杂
   作用域改写的多级嵌套捕获。
   [投影单测](../../../tests/unit/source/recovery_projection_test.cc) ·
   [行为对照](../../../tests/integration/for_of_mixed_catch_saves.mjs)
4. **所有者。** `ProjectOriginalCatchUnits` 把原捕获块交给
   `AnalyzeFlowUnits`，后者使用已有作用域生命周期与分配事实。
   原完成端口校验借用该 Catch 对应，继续核对异常身份和原派发边。
   没有新增图、复制或求解，未更改寿命的 catch 避免了额外支配和
   强连通分量查询。
   [原始产物对照](../../../artifacts/decompile/main-theme-resource-controller-release/verification.json)

## 外层实参中的可选调用（2026-12-05）

1. **共因。** `ThemeCardGallery.mjs/1900121` 和 O0/O2 夹具均在外层
   调用报 `kNotInline`。组合跟踪显示内层选择已通过，扫描到首个空值
   测试持有的属性读取时却误判为外部效果，无法接回先前的外层成员。
   [原始拒绝](../../../artifacts/decompile/main-theme-card-ref-trace/record/manifest.json) ·
   [区间跟踪](../../../artifacts/decompile/main-theme-card-composition-detail/fixture.log)
2. **近邻。** 可选成员直接作实参、可选接收者经拼接作实参和仅返回拼接
   在原实现均可恢复，候选输出逐字节一致。新增夹具使较早实参、
   可选成员求值和结果转换都能抛错。把可选调用移到外层 getter 之前的
   变异可由事件序列检测。含另一条未证明前驱或不兼容异常状态的特定
   编译形态仍需按各自的原有效果或异常条件核对。
   [夹具与反例](../../../tests/integration/phased_reference_prefix_boundary.mjs) ·
   [对照验证](../../../artifacts/decompile/main-theme-card-composition-release/verification.json)
3. **适用条件。** 首次观察必须带有现有的谓词保存证明，并属于已提交
   选择区域的测试。组合仍核对每个前置事件的原顺序和异常状态。提前求
   值会改变接收者和调用事件的次序，反例保持可观测。
4. **所有者。** `PhasePredicateExecutionRoot` 以首次观察的
   `UseId` 提供归属，分相组合使用已有测试到选择区域的映射。相同映射
   供构建和独立复验使用，CallPlan 另查接收者及调用身份。没有新增图、
   数据结构或求解。
   [分相成员引用](phased-call-references.md#可选调用作为更大表达式的操作数)

## 数组解构写入失败时的迭代器身份（2026-12-05）

1. **共因。** `SCBScreenSessionManager.mjs/1080377` 的 Step 回放认识原
   迭代器的拷贝，写入失败快照没有传出拷贝身份，Close 因此无法证明
   `return` 的接收者。编译夹具改用拷贝关闭迭代器后，关闭阶段禁用
   快照事实可复现拒绝。
   [实包跟踪](../../../artifacts/decompile/main-scb-screen-manager-receiver-trace/record.log) ·
   [定向对照](../../../artifacts/build/main-recovery-release/scb-close-without-iterator-fact/expected-failure.log)
2. **近邻。** 直接拷贝、经另一局部槽的拷贝链和共享两个 setter 的异常入口
   均使用相同的身份回放。任一写入路径把接收者保存成其他对象时仍拒绝折叠。
   普通关闭、耗尽和 rest 收集路径通过既有定向对照。仍待验证的变体包括
   在目标求值前保存别名，以及使用迭代器副本关闭 rest 收集的专门夹具。
   [回放测试](../../../tests/unit/source/array_pattern_acquisition_test.cc) ·
   [定向 CTest](../../../artifacts/decompile/main-scb-manager-release/ctest.log)
3. **适用条件。** 仅将现有回放已经证明携带当前激活的迭代器身份的寄存器
   带入快照。按活跃与耗尽分开，对同一异常入口的写入路径取交集。
   Close 仍核对原异常的优先级、`return` 查找与调用的接收者和耗尽时的
   直接重抛。用已有活跃性验证检查移除的寄存器写入。
4. **所有者。** Step 发布写入失败快照，数组模式归一化合并同一处理器的
   前驱，Close 借用排序后的槽列表。成员 Set 与 rest 收集共用快照
   采集逻辑。继续复用原指令、异常派发和回放，无新增图、图复制或求解。
   [数组模式设计](array-patterns.md#retained-member-assignment-targets) ·
   [实包映射和对照](../../../artifacts/decompile/main-scb-manager-release/verification.json)

## 数组解构推进前的属性目标（2026-12-05）

1. **共因。** `SCBScreenSession.mjs/1078260` 在获取迭代器后先求出赋值
   目标的接收者。原解构识别只认可透明拷贝，O0/O2 的属性 getter 变体复现
   同一拒绝。普通迭代分析后报第二次推进缺少循环证明，属于下游结果。
   [实包首拒](../../../artifacts/decompile/main-scb-screen-session-close-trace/record.log) ·
   [编译基线](../../../artifacts/decompile/main-scb-screen-session-close-trace/getterBase-O2.log)
2. **近邻。** 定向回归覆盖普通函数和方法的接收者、getter、计算键、
   返回成员接收者的调用、提前耗尽、单次和重复目标读取及异常优先级。
   派生构造器在 `super()` 前读取接收者的 O0/O2 反例仍拒绝。
   [对照代码](../../../tests/integration/array_pattern_decision.mjs) ·
   [验证结果](../../../artifacts/decompile/main-scb-screen-session-release/verification.json)
3. **适用条件。** 读取准备在原受保护的顺行区间执行，写入限于原可保留
   的局部结果，抛出边必须通向原解构处理器。已有 Step 和 Close 证明
   分别核对仍可推进与已耗尽时的完成标志。发射只采用匹配属性目标
   基值或键的私有定义及唯一读取，保留两者原顺序与独立的属性写入。
   含控制转移的目标准备、范围调用和 rest 成员目标仍待相应证明。
4. **所有者。** 字节码归一化借用原派发、Step 和 Close 回放来证明
   原异常路径，保留目标指令。源码发射查询现有绑定普查与数组模式成员
   索引，把准备表达式放回同一原生目标。沿用原拓扑和活跃性检查。
   只在有数组步进的方法记录私有定义的使用次数。没有新增图、图复制或求解。
   [数组模式设计](array-patterns.md#retained-member-assignment-targets) ·
   [源码映射](../../../artifacts/decompile/main-scb-screen-session-release/positions.json)

## 数组解构中的已初始化接收者（2026-12-05）

1. **共因。** `SCBSceneContainerSession.mjs/1052091` 的树已包含
   GetIterator、Step、Close 的证明。Step 的结果经统一绑定计划流入两个
   属性赋值，打印阶段的目标检查却无法识别已经证明可安全读取的 `this`。
   SDK O0/O2 的具名属性、计算属性、类方法和普通函数复现同一打印拒绝。
   参数基值的对照在旧版即可输出。
   [绑定失败位置](../../../artifacts/decompile/main-scb-scene-binding-trace/record.log) ·
   [基线夹具](../../../artifacts/decompile/main-scb-scene-sdk-baseline/)
2. **近邻。** 运行时对照覆盖有效接收者和未传接收者、迭代提前耗尽、
   关闭迭代器、属性键转换及读取、setter 抛出。getter 基值、箭头和
   `super()` 前的变体仍在更早的迭代器校验阶段拒绝。它们没有走到本次
   修复的打印检查。
   [行为用例](../../../tests/integration/array_pattern_decision.mjs) ·
   [制品对照](../../../artifacts/decompile/main-scb-scene-release/verification.json)
3. **适用条件。** 已通过原解构协议、严格普通属性写入、原用途与作用域
   校验，并且目标使用同一调用所有者中已证明无效果的接收者读取。
   属性键仍用原检查，属性实际写入与迭代器关闭保持已有语义。派生构造器
   与箭头中的接收者读取仍取决于通用表达式分析的初始化事实。
4. **所有者。** `PlanArrayPatternSurfaces` 查询 `BindingInitializers`
   已有的表达式求值事实，以常数开销判断接收者读取。接收者初始化仍由
   `ProjectedEvaluation` 判断，打印复用原 `ArrayPatternSurface` 及其
   位置映射。没有新增图、索引或求解。
   [真实映射](../../../artifacts/decompile/main-scb-scene-release/positions.json)

## 短路实参中按合流边读取的寄存器拷贝（2026-12-05）

1. **共因。** `Shortmsg.mjs/2522713` 的可选读取先产生合流值。旧版
   把测试前的纯拷贝视为独立读取，虽然后续只有短路臂的合流边读取
   这份快照。保存值因而未通过可用性检查，外层调用区间又在内层判定处
   拒绝。SDK O0 的 `||`、`&&`、显式三元和带前置分支的变体复现，
   O2 直接把同一值交给测试与边输入，旧版即可恢复。
   [基线变体](../../../artifacts/decompile/main-shortmsg-sdk-variants/summary.json) ·
   [实际 SSA 用途](../../../artifacts/decompile/main-shortmsg-forwarding-trace/old.log)
2. **近邻。** 夹具覆盖假值与空值、保留值和备用值、具名方法的原接收者，
   以及在读取对象属性、方法属性和调用时逐点抛出。仅可选读取的对照以及
   原已完整的三元和分支对照复用同一发布前提。O0 的 `?.` 接 `??` 在
   保存后还有两轮值检查，仍缺对应的转发证明。
   [行为用例](../../../tests/integration/phased_predicate_reference.mjs) ·
   [空值变体指令](../../../artifacts/decompile/main-shortmsg-sdk-export-spelling/nullish-instructions.json)
3. **适用条件。** 分相选区路线只把已有可用合流值的纯拷贝交给其唯一
   普通边用途。原拷贝支配这个用途，原合流值支配拷贝，后续激活到达该边
   仍需经过原拷贝位置。目标边不能写入该来源的合流槽。多路并行拷贝
   仍需通过已有的存储和覆盖检查。读取或抛出等可观察操作仍要求经过原
   尾部证明。实际保存完成点必须支配该边的读取。
4. **所有者。** `IndexPhiExpressionInputs` 在既有唯一用途普查中给拷贝
   记录原入边所有者，并由独立求值校验重放。选区发现和前缀校验消费同一个
   `kPhiInput` 位置，异常阶段仍校验与原方法相同的处理器及快照。
   每个候选追加常数次检查，沿用原索引和支配关系。真实记录及最小夹具
   都经过源码树独立校验。
   [定向结果](../../../artifacts/decompile/main-shortmsg-release/verification.json)

## 并发函数注解中的延迟导入（2026-12-05）

1. **共因。** `UserPhotoUtil.ets/2386505` 的方法注解包含请求 7，但它
   在函数体里已没有实际读取。普通和分相打印都依赖 `NamePlan` 在这种
   情况下查找可见的导入别名。此前的索引只纳入 eager 导入。SDK 18/24
   的 O0/O2 中，在 return 后引用具名或默认 lazy 导入复现相同拒绝。
   [真实请求与别名](../../../artifacts/decompile/main-user-photo-request-trace/trace.log) ·
   [旧版编译变体](../../../artifacts/decompile/main-user-photo-lazy-unreachable/summary.json)
2. **近邻。** 同步与异步函数均可恢复。普通导入仍通过原检查。形参遮蔽
   同名导入、只有副作用导入或命名空间导入时仍拒绝。Node 仅对照把
   lazy 拼写替为普通导入的副本的函数执行。实际发布原文由 SDK 回编检查。
   [定向用例](../../../tests/integration/concurrent_functions.mjs)
3. **适用条件。** 缺失请求在现有导入表中有可见且未遮蔽的默认或具名
   绑定。锁定前端在清除死代码前按绑定身份收集并发请求，运行时按注解
   索引访问原请求表。生成的常量假分支保留绑定引用且不会求值，
   原有 `import lazy` 与请求加载阶段照常保留。
   [前端请求收集](../../../references/openharmony/arkcompiler/ets_frontend/es2panda/util/concurrent.cpp#L61) ·
   [运行时请求读取](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/module/js_module_source_text.cpp#L1222)
4. **所有者。** `NamePlan` 扩展原有排序索引的候选范围，原名称绑定与
   `ConcurrentReferenceProof` 的请求校验仍负责身份和归属。沿用同一个
   索引和既有语法生成路径，复杂度保持不变。真实源码的 O0/O2 回编
   都复现原始请求阶段和并发请求集合。Ark Taskpool 执行仍待验证。
   [真实记录回编对照](../../../artifacts/decompile/main-user-photo-request-parity/comparison.json)

## 分相判定中的嵌套调用（2026-12-05）

1. **共因。** `ConversationModel.ets/2281470` 在分相求值的备选计划中，
   外层前缀和内层调用都认领 PC 391 的同一次读取。外层必须先提供所属
   执行位置，内层完成后才能确认使用。旧前缀只能查询已登记的调用，
   因此把内层的读取列作独立前缀。SDK 的异步函数与类方法在 catch
   观察局部值或接收者时，于 O0/O2 复现调用引用拒绝。
   [原始所有者](../../../artifacts/decompile/main-conversation-model-prefix-owners/owners.log) ·
   [基线变体](../../../artifacts/decompile/main-conversation-model-catch-neighbors/summary.json)
2. **近邻。** 独立夹具令参数 getter 更换后续的转换函数和 setter，并在
   构造、成员读取、实参读取、转换、比较和调用逐点抛出。对照核对
   接收者、确切求值顺序、空值路径与 catch 读取到的状态。catch
   不观察局部状态的原有可恢复路径继续通过。
   [行为用例](../../../tests/integration/phased_predicate_reference.mjs) ·
   [验收日志](../../../artifacts/decompile/main-conversation-recovery-final/ctest.log)
3. **适用条件。** 只有唯一 callee 使用落在已有的调用分组且原调用为
   内联时，未完成的分组才能供前缀暂用。原有前缀校验仍证明该调用的
   成功完成点、可用性、同一异常状态和原内联根的到达。闭合时必须由
   指定分组实际发布这次读取和调用，执行位置与原内联根一致，或由
   直接包住该判定的分组承载。缺任一证明时，该依赖不能发布。
   本轮验证了单层判定借用内层调用，跨多层分组借用同一调用仍待验证。
4. **所有者。** `ReferenceCommit` 继续承担调用的顺序和异常检查。
   `OperandSelections` 沿用已有分组索引与依赖闭合，只为尚未完成的
   调用依赖保留其确切读取位置。构造和独立验证重放同一机制。
   没有新增控制图、邻接表、求解或按路径重建。真实记录中从成员读取
   到实参、比较和调用的字节码位置均可核对。
   [字节码位置](../../../artifacts/decompile/main-conversation-recovery-final/positions.json)

## switch 判定与分支落入各自的边赋值（2026-12-05）

1. **共因。** `protobuf.mjs/2222471` 在树构建首次拒绝匹配边 49。
   四个标签直接进入共享分支体时带入原值，`uint64` 从上一个分支落入
   时带入已更新的值。旧构造只给直接退出和末尾未匹配边放置语句级拷贝，
   对其余判定边一律要求无需拷贝。分组标签、两个不同带入值、动态标签三种
   SDK 变体在 O0/O2 上都以 `kDecisionEdgeCopies` 拒绝。
   [真实控制边](../../../artifacts/decompile/main-protobuf-switch-witness/trace.log) ·
   [旧版编译变体](../../../artifacts/decompile/main-protobuf-switch-neighbors/summary.json)
2. **近邻。** 无落入时旧版即可恢复，两级优化的源码及位置等产物字节一致。
   动态标签用 getter 验证求值顺序和抛出，包含重复标签、对象键的严格相等
   和没有任何标签命中的路径。O0/O2 共 3,456 组调用轨迹一致。
   [最小行为用例](../../../tests/integration/switch_dispatch_copies.mjs) ·
   [对照结果](../../../artifacts/decompile/main-protobuf-release/verification.json)
3. **适用条件。** `SwitchRegion` 已确认匹配与未匹配端口、严格相等判定
   和唯一分支体。仍需执行边拷贝时，由对应 `case` 判定完成拷贝并返回
   原匹配结果。分支落入只执行分支体，已有退出和末尾直接未匹配路径保留
   其原端口。无判定的线性过渡块仍要求无需拷贝。当前样本和 SDK 变体
   复现的是匹配端口，带拷贝的中途未匹配端口尚无独立端到端样本。
4. **所有者。** 树构造和独立校验共用既有的条件边拷贝构造及验证，沿用
   各端口的平行拷贝顺序。源码流将有拷贝的端口接到原判定的对应出边，
   落入继续接到已存在的分支体。没有新增控制图、重建或求解。打印阶段
   只在已有绑定投影消除整条边程序时省略其条件后缀，保留边界位置；
   实际判定与共享分支体仍有各自的原字节码位置。
   [位置核对](../../../artifacts/decompile/main-protobuf-release/positions.json)

## 分相对象的初始化与其他路径上的循环（2026-12-05）

1. `CastDeviceManager` 的临时对象分配支配初始化与异常处理路径。另一条
   路径的循环位于分配的支配子树内，同时处于最后一次字段提交的子树之外。
   旧检查据此拒绝整个对象。旧版在 SDK O0/O2 的嵌套字面量加 catch 循环
   中复现同一条 `kLiteralStagedAcyclic` 拒绝链。
   [实包的反馈边](../../../artifacts/decompile/main-contacts-dao-cast-device-literal-backedge/trace.log) ·
   [独立源夹具](../../../artifacts/decompile/main-cast-abandoned-literal-sdk/fixture.js)
2. 覆盖含内层独立循环的异常路径、外层循环重新开始分配、零次和多次迭代，
   以及读取、消费、异常处理器抛错。单元反例分别保留字段重复执行、未完成
   就回到分配头和提前观察。单元同时覆盖 200/201/400/800 个字段。
   [单元图和反例](../../../tests/unit/source/literal_plan_test.cc) ·
   [SDK 行为对照](../../../tests/integration/staged_activation.mjs)
3. 原快速证明失败时，细查只用于每条 DFS 反馈边的目标均支配来源的图。
   不经过分配就重复字段的闭环，必有一个严格位于分配子树下的反馈目标
   支配该字段。所有先前字段的提交支配最后写入，用同一索引查询最后写入
   即可排除这种闭环。回到分配头的边另外检查先前提交；逃逸仍由使用者
   普查拒绝。不可规约流或控制头支配写入但无法证明循环已退出时，仍可能拒绝。
4. `VerifyStagedActivations` 中的同一检查被字面量计划构建和独立复验消费。
   现有 DFS 工作数组在回退检查时复用于支配索引，回到同一分配头的来源范围
   按需扫描一次原边。时间和暂存空间均为线性，逐字面量查询为常数。
   [既有产物对照](../../../artifacts/decompile/main-cast-activation-verification/parity.json)

## 已初始化捕获的异常完成（2026-12-05）

1. `CloneRecoverBase` 的 PC 3252 和 3456 读同一已初始化的上层捕获槽。
   旧源码流只有函数内声明的初始化起点，给这两个 `GetValue` 多留了抛出边，
   使异常帧标记可能沿原字节码不存在的路径泄漏。问题属于初始化证据传递。
   [旧投影见证](../../../artifacts/decompile/main-contacts-dao-clone-marker-origin/trace.log)
2. 定向用例比较保留和撤销初始化依据后的抛出边，同一源码表达式改读另一个
   绑定时也必须撤销依据。沿用原部分恢复用例检查提前读取的 TDZ，并以
   `BatchOperation` 复核旧有的有效帧映射。原记录的深帧越界是独立的缺口。
   [初始化断言](../../../tests/unit/source/recovery_projection_test.cc) ·
   [定向 CTest](../../../artifacts/decompile/main-clone-initialization-final/ctest.log)
3. 只有分相读取与原 `kLanguage` 捕获义务、当前创建关系和调用者本地单元
   对应时，原位置可携带初始化事实。带守卫、允许早读的捕获和转发到更外层
   的槽仍走原证明。源读取改绑、失去物理范围对应或超出词法作用域时不能借用。
4. `TreeOperands` 借现有的文件捕获列表与创建边，沿 `OriginalFlow` 将
   同一事实交给当前投影的初始化求解。调用和其他属性读取的异常边独立判定。
   未新增拓扑、全图遍历或求解。真实诊断投影通过原来报错的两处边，恢复
   普通帧尾部所需的 89 条异常来边标记。深帧需要单独截断，仍待接入正式输出。
   [实际位置和路由](../../../artifacts/decompile/main-contacts-dao-mail-clone-exact-init/trace.log)

## 捕获参数的默认值读取调用函数（2026-12-05）

1. `AudioDeviceManager` 在缺省分支以帧的 function 槽为 `audioDevice`
   的基值。旧单元证明把无法识别的生产者交给外部捕获检查，通用表达式证明
   又没有为函数入口建立作用域。SDK O0/O2 生成的返回箭头、构造器赋值、
   类字段和方法内箭头都复现该拒绝。普通函数使用自己的接收者，通过旧版。
   [最小复现与 SDK 反汇编](../../../artifacts/decompile/main-audio-default-compiled-release/)
2. 端到端覆盖纯箭头和类字段、缺省与显式 `undefined`、显式 `null` 或零、
   自有或继承 getter、getter 抛错、不同调用接收者、独立创建和不可构造。
   真实方法还对照解绑调用、换掉原对象属性及服务成功、同步抛错和 Promise
   拒绝。签名自身读取与无缺省表达式的普通函数体绑定继续走各自的验证边界。
   [编译与行为用例](../../../tests/integration/captured_parameter_expressions.mjs) ·
   [实包行为](../../../artifacts/decompile/main-audio-device-verified/behavior.log)
3. 只接受捕获参数的签名证明已拥有的缺省表达式中的、具有语言值域且唯一的
   `CallableEntry`。参数、接收者和未知输入不得替代它。伪造入口的证书在
   独立复验中拒绝。作用域、条件执行、事件顺序、使用闭合及异常出口仍验证。
   [证书反例](../../../tests/unit/source/parameter_expression_test.cc)
4. 通用 `ParameterExpressionProof` 在已有使用遍历中记录入口，构树复用
   同一个自身符号和已有的保名包装，ABI 校验核对原入口与签名引用。
   无图、索引或求解新增。保留仅寄存器默认值与分相路线的既有准入边界，
   未扩大到由显式 `ldfunction` 产生的签名内部值。
   [定向结果及已有输出比对](../../../artifacts/decompile/main-audio-device-verified/summary.json)

## 类初始化器的原始创建位置（2026-12-05）

1. `DevicePreferences` 的索引记录静态初始化器创建在 PC 525。前面的数组
   解构压缩了工作指令，工作 PC 是 98。读取已用原 PC 查得正确模板，树校验
   与家族写入覆盖各自使用工作 PC。SDK 编译的双类夹具在解构后复现同一树
   常量拒绝，解构前的第一个初始化器位置未移动。
   [原记录位置跟踪](../../../artifacts/decompile/main-contacts-dao-device-preferences-pc/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-device-preferences-verified-test/baseline.log)
2. 还验证了无重定位、前置异常处理、含私有实例字段的类。双类夹具检查
   两次静态初始化与推进、耗尽及关闭的次序，推进或关闭抛错必须阻止后一个
   类初始化。含捕获解构的一种 O0 近邻先在迭代器关闭入口 `kLoop` 拒绝，
   尚未抵达本校验。
   [编译夹具](../../../tests/integration/fixtures/class_initializer_composition/relocated_static.js) ·
   [已有输出对照](../../../artifacts/decompile/main-device-preferences-byte-parity/summary.json)
3. 只有指定创建者、原始位置和全部模板操作数对应的创建点才可消费。普通
   图使用未重定位的 PC。单测保留错把工作位置当原位置、错误创建者、错误
   模板三个反例。调用归属、初始化顺序和字段发布的其他校验继续执行。
   [单测](../../../tests/unit/source/class_initializers_test.cc) ·
   [测试结果](../../../artifacts/decompile/main-device-preferences-unit/ctest.log)
4. `MatchesInitializerCreation` 复用初始化器读取时已有的来源映射与文件索引。
   静态与私有实例树校验、类自身初始化见证及家族写入使用同一项常数时间
   比对，各自继续核对其上下文。无新增图、索引或拓扑求解。

## 数组解构初始化捕获绑定（2026-12-05）

1. `AppInfo` 的两个数组推进结果各由一个真实词法声明消费，绑定计划已将
   声明初值准确对应到推进值。数组模式打印规划只读取表达式语句，未消费
   声明对应的替换，打印器随后拒绝展开协议节点。旧版 SDK O2 的捕获 `let`
   夹具同样拒绝。
   [真实见证](../../../artifacts/decompile/main-contacts-dao-app-info-declarations/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-app-info-targeted-tests/baseline.log)
2. 两个 SDK API 的独立编译用例覆盖捕获 `let` 及 try/catch 中的 `const`。
   迭代推进、属性读取与关闭期间重入闭包，检查每个绑定初始化前后的值与 TDZ。
   抛错、缺失关闭方法及关闭返回非对象都与独立源码比较。现有分支、循环与
   rest 行为测试继续运行。临时 O0 变体和两个 O2 变体先在关闭入口的
   `kLoop` 拒绝，仍待单独处理。
   [行为用例](../../../tests/integration/array_pattern_decision.mjs) ·
   [测试结果](../../../artifacts/decompile/main-app-info-targeted-tests/ctest.log)
3. 声明初值必须直接对应协议推进值，或消费绑定计划已核对的替换。同块
   声明必须使用同一声明种类，且其名字没有独立的模块声明输出义务。混入
   其他声明重写的处理、关闭、顺序以及 rest 的原有检查继续生效。
4. `PlanArrayPatternSurfaces` 让赋值和声明共用同一项已保留值查询。模块
   声明检查使用已有每符号字节表的一位。沿用已有绑定计划、迭代器证明与
   打印范围，无新增图或求解。
   [真实模块行为与位置](../../../artifacts/decompile/main-app-info-verified/summary.json)

## 退出分支上的嵌套迭代器关闭（2026-12-05）

1. `l2.mjs` 的 `isChangeLockTextColor` 在层叠关闭中止：PC 488
   已从内层关闭走到外层守卫，原始自然循环记录为兄弟。内层能继续自身，
   但无边回外层推进点。SDK O0/O2 的直接返回及带透明重抛的内层均复现
   此类拒绝。[真实见证](../../../artifacts/decompile/main-contacts-dao-widget-continuation-detail/trace.log) ·
   [旧版夹具](../../../artifacts/decompile/main-widget-first-refusal-and-native/baseline.log)
2. 近邻覆盖外层跳过首项、内层完全耗尽、返回前的读取抛错、同一次返回的
   双重关闭优先级，以及 `return` 缺失、为 null、返回非对象或抛出。既有
   自然嵌套、外部进入、错误接收者和循环续接用例重复验证。
   [源码行为用例](../../../tests/integration/iterator_close_transport.mjs) ·
   [阶段检查](../../../artifacts/decompile/main-widget-first-refusal-and-native/ctest.log)
3. 内层获取必须由外层成功取值提交支配，获取的原指令还必须在已验证的
   外层保护范围内。只有多协议完成回放接受这个依据。仍检查两次关闭是
   不同协议、原始操作与回放端口对应、传递的完成值和异常优先级。
4. `close_entries.cc` 让既有保护区查询同时覆盖无内层回边和有内层回边的
   情况。自然循环嵌套仍直接用已有区间。按需建一次保护区索引，沿用现有
   图、支配和协议事实，未新增图、固定形状或完成求解。
   [真实方法行为](../../../artifacts/decompile/main-widget-release-verification/behavior.log)

## 原生迭代耗尽跨外层循环（2026-12-05）

1. QuickMenuUtil 和 SpeakerUtil 都先在循环出口归属失败。外层只有一条
   分支获取并运行内层迭代器，内层的耗尽边和外层的普通退出抵达同一续接。
   原获取标记无法表示它已经属于新的内层包装。仅放开该标记可通过当时的
   树校验，但输出在耗尽后回到外层同一轮，漏掉真实出口。
   [归属见证](../../../artifacts/decompile/main-contacts-dao-quick-menu-layout-owners/trace.log) ·
   [真实方法的反例](../../../artifacts/decompile/main-quick-menu-release-verification/real-behavior.log)
2. O0/O2 的普通获取与透明重抛近邻均复现失败。单测另覆盖直接到外层
   循环头的耗尽边、无关的获取关联以及外部独立入口。旧有测试继续检查有
   回边的内层循环、串行迭代器、外层关闭、捕获与悬挂。两个 O0 临时近邻
   返回同一个未调用后处理的局部值时仍报 `kCrossEntry`，尚需独立定位。
   [源码对照](../../../tests/integration/loop_exit_nesting.mjs) ·
   [图级反例](../../../tests/unit/source/loop_exit_test.cc)
3. 只有已证子循环的获取可越过当前走廊的获取边界。所有前驱仍须同意
   归属，独立根与其他循环的获取仍保留原作用域。对于跨外层的耗尽，
   只有协议所指的原始分支用于本地结束。原 `break` 或 `continue` 在原生
   迭代单元后执行。普通突发退出走原边及 IteratorClose 验证。
4. 协议投影保留两项稳定的阶段 ID，循环重排后仍借用所有者索引。耗尽重用
   原退出约束和原邻接，只有跨外层的耗尽才分配按循环索引的表。每次投影
   按获取点排序一次，每个获取查询的成本为 O(log P)，其中 P 为方法中的
   原生迭代协议数。控制验证仍核对原边、包装与续接。未新建拓扑或求解器。
   [实包与位置](../../../artifacts/decompile/main-quick-menu-release-verification/summary.json)

## 异常帧合流后越界读取的恢复边界（2026-12-05）

1. **共因。** `CloneRecoverBase` 的方法 438321 在 PC 3972 合流。
   PC 4105 的 `ldlexvar` 在一类来边读取正常捕获槽，在另一类来边访问
   已知较小帧中越界的槽。原始字节码和标准化后的工作图均确认同一读点。
   这类缺口由读取实际到达的帧决定。
   [原字节码观察](../../../artifacts/decompile/worker-46efcc39-captured-gap-stage/stage-report.json) ·
   [工作图跟踪](../../../artifacts/decompile/main-contacts-dao-clone-read-probe/trace.log)
2. **近邻。** SDK O0/O2 夹具用内层 catch 的退出改变帧到达，保留外层
   catch 的调用、getter 和早先创建的闭包。未抵达缺口的完整路径可返回，
   catch 回调和 getter 仍可抛出原值。循环反复更换帧的变体仍拒绝；
   当前到达证明需要能解析的帧。普通直线捕获槽越界仍由原前缀规则处理。
   [独立夹具](../../../tests/integration/captured_slot_prefix.mjs) ·
   [重装帧对照](../../../artifacts/decompile/main-phased-slot-loop-gap-test/summary.json)
3. **适用条件。** 模块创建的普通或异步闭包，且已有分析能解析普通到达、
   证明另一到达的槽越界。只在原始及工作指令匹配地址的读点试一次投影。
   对有形状的重入、无法证实槽容量或保留成员校验失败的输入，继续报告
   已有拒绝。部分结果需通过独立的控制、效果与家族校验。保留同一
   PC 的有效到达后续还需要原异常边与源码路径的对应证明。
4. **所有者。** 复用现有的 `ExceptionBindingView`、原始帧到达划分与
   `AnalyzeEnvironmentBindingTransitions`。工作投影保持所有其它
   指令偏移和异常表。终止该读点会改变后继与可达性，因此只对带确切
   缺口的失败方法重建一次现有分相与 SSA 分析。家族先校验保留区域并
   消费原有的子体与捕获证书，再把校验用的终点变成 `UNRECOVERED`
   注释。终点字面量仅保留 arena 中的身份，打印时只有零宽位置。
   调试位置表复用现有的打印坐标与缺口的原始 PC，以 `recovery_gap`
   标记实际注释范围。普通和分相缺口共用这个机制，完整源码和未打印的
   缺口不产生该行。位置报告无需保留原方法图或新增求解。
   [位置与既有输出对照](../../../artifacts/decompile/main-clone-gap-positions-verified/summary.json)

## Private selection arms after switch recovery (2026-12-05)

1. **共因。** `GroupInfoViewModel/3483578` 的可选实参在两个匹配边上
   各有私有搬运，随后汇合到原实参 Phi。既有 switch 区分规则要求匹配
   边抵达同一块，因此错误地把这项实参切成 switch 端口。独立 O0/O2
   夹具在实际 switch 的前后都复现相同的成员引用拒绝。
   [原始分类](../../../artifacts/decompile/main-contacts-dao-group-switch/trace.log) ·
   [旧夹具](../../../artifacts/decompile/main-group-info-switch-tests/baseline.log)
2. **近邻。** 验证涵盖单条可选链、更早的实参、getter 替换已读取方法、
   字符串转换、副作用和抛出、两个真实 switch 以及 case 贯穿。带显式
   不同值的匹配对照继续核对各分支输出。API 12/24 独立变体 16 份由拒绝
   转完整，16 份旧完整源码字节相同。双层可选链的 8 份变体仍拒绝，
   其首个失败条件待追踪。
   [编译变体](../../../artifacts/decompile/main-group-switch-fixture-probe/summary.json) ·
   [行为用例](../../../tests/integration/switch_suffix_reference.mjs)
3. **适用条件。** 初始判别与以前一样支配原匹配臂，末尾未匹配边仍沿
   私有路径进入活跃 Phi。不同匹配块的路径必须各自保持单入口并到达同一
   Phi 合流。触发 switch 回退的冲突继续走原验证；较早的成员读取必须
   已绑定该实参。普通控制和求值区间独立重查臂的效果与先后。
4. **所有者。** switch 分类复用已有走廊摘要，按原判别测试顺序访问，
   以现有普通控制、选择和成员引用为最终所有者。新增比较不构图、不求解
   或复制 SSA，只查询每个边已有的私有终点。
   [单条验收](../../../artifacts/decompile/main-group-info-release-verification/summary.json)

## Sole predicate use of a complete nested phi (2026-12-05)

1. **共因。** `ChatDetailViewModel/3452894` 的内层条件 PC 202
   汇合三个输入，结果仅供后续条件使用。旧候选发现要求已有成员实参或
   字段需求，依赖它的外层决定只覆盖最终字段的部分输入，无法反向证明
   这项需求。SDK API 12 和 18 的 O2 夹具也在含内层布尔选择的对象实参
   上复现旧成员引用拒绝。
   [旧候选](../../../artifacts/decompile/main-contacts-dao-chat-phi/trace.log) ·
   [旧夹具拒绝](../../../artifacts/decompile/main-chat-predicate-tests/baseline.log)
2. **近邻。** 已覆盖直接返回的对象、成员替换、条件调用重复读取、
   getter/调用抛出、短路及字段选择。独立编译变体中，48 份已完整的
   前后源码逐字节相同，两个 O2 编译产物新增完整。若干 O0 以及保留中间
   布尔值的近邻仍拒绝，首个失败条件待分别核对。
   [编译变体](../../../artifacts/decompile/main-chat-predicate-fixtures/summary.json) ·
   [行为用例](../../../tests/integration/scoped_predicate_references.mjs)
3. **适用条件。** 新候选仍需覆盖 Phi 所有原始输入，且唯一的原始读
   必须归属另一个谓词。多重观察及未闭合合流仍需既有实参/字段证据。
   外围前缀、移动的效果、异常和最终成员引用仍各自复验。
4. **所有者。** 原分相选择发现查询已有谓词消费分析与使用链。外围条件
   和字段沿用原有区间和发布证明，无新增图、数据流求解或持久索引。
   [定向验收](../../../artifacts/decompile/main-chat-predicate-verification/summary.json)

## Discharged receiver guards in selection scope (2026-12-05)

1. **共因。** `StrangeChatTips/3167628` 的可选数组元素读捕获的
   接收者。发现前缀时原 PC 94 归类为已消除的初始化检查，作用域复验
   时却通过使用表把它当成 PC 90 的额外读。独立编译的直接返回、
   `await` 和局部捕获变体在 SDK API 12/18、O0/O2 下都由旧版拒绝。
   [旧作用域见证](../../../artifacts/decompile/main-contacts-dao-strange-scope/trace.log) ·
   [独立编译对照](../../../artifacts/decompile/main-strange-compiled-witnesses/summary.json)
2. **近邻。** 定向夹具覆盖可选链短路、间隔实参、成员替换、数组中的对象、
   同步抛出及异步拒绝。接收者与上下文回调的实际读取仍须发生一次。提前
   捕获与初始化前调用的负例继续走原有接收者约束。普通局部参数替换
   捕获接收者的对照原版即完整。含 `this` 真值分支的 O0 三元变体仍在
   成员调用处拒绝，首个失败条件待单独核对。
   [行为用例](../../../tests/integration/derived_async_capture.mjs) ·
   [初始化反例](../../../artifacts/decompile/main-strange-receiver-counterexamples/ctest.log)
3. **适用条件。** 只忽略有 `kReceiverGuard` 证明的端点读取。其初始化
   前提由原分析建立，图内原观察仍供独立的求值和树验证使用。其余操作数
   继续证明源位置、作用域、顺序、接收者与异常对应。
4. **所有者。** 前缀发现与选择使用索引消费同一份求值分类；作用域校验
   复用该索引。过滤与既有使用遍历一起完成，无新图、复制或求解。
   [定向验收](../../../artifacts/decompile/main-strange-release-verification/summary.json)

## Forwarded phi snapshots after a Reference repair (2026-12-05)

1. **共因。** `ForwardMsgHandler/2711470` 的第一个成员引用在已有暂存
   别名方案下恢复，后续引用仍缺失。原 PC 1955 和 1989 共享派发，且暂存
   槽的差异来自普通 Phi 与该值的纯复制。原先的候选只复用 catch 绑定，
   两处仍得到不同的暂存签名。现有等价 Phi 方案使用同一根，两个签名相等。
   [旧快照](../../../artifacts/decompile/main-contacts-dao-forward-catch-live/trace.log) ·
   [等价快照](../../../artifacts/decompile/main-contacts-dao-forward-equivalent/trace.log)
2. **近邻。** 现有的复制、Phi 输入和普通转抛测试覆盖分支转发、异值合流、
   真实局部副本仍被读出，以及 async 和迭代器同一处理器中保留不同快照。
   异值或额外观察会让等价或搬运证明失败。前一条多引用实包继续由原先的候选
   恢复，产物逐字节相同。真实应用未做运行时对照，未用 SDK 夹具复现
   这个实包的完整候选选择过程。
   [等价及反例](../../../tests/unit/source/exception_copies_test.cc) ·
   [定向测试](../../../artifacts/decompile/main-forward-release-verify/ctest.log)
3. **适用条件。** 只在已恢复一处且仍缺一处必要成员引用、已有等价 Phi
   候选且选择可用于表达式时试算。替代方案保留两处原调用与属性，且核对
   方法全部必要引用。派发、值可用性、指令次序及异常暂存继续独立验证。
4. **所有者。** 已有 Phi 身份与暂存分析证明等价，求值计划只选择经核对的
   候选。原工作图和支配分析供所有候选共用。恢复仍不完整时，最多增加
   一次等价绑定的求值试算，计入原剩余额度，候选逐一释放。
   [发布验收](../../../artifacts/decompile/main-forward-release-verify/summary.json)

## Catch binding choice after a Reference repair (2026-12-05)

1. **共因。** 原分相计划为第一处待恢复引用选择 catch 绑定策略。
   `LivePhotoFileUtils/2559550` 的保留策略恢复原 PC 1912，却在后续
   PC 2107 的暂存版本处失败。复用策略能够表示两处。独立编译的两个资源
   清理夹具带或不带外层捕获，O2 都复现旧调度的第二处拒绝。
2. **近邻。** O0 对照已经完整，双资源清理的原样源码前后相等。行为覆盖
   正常完成、两条提前返回、写入失败、抛出空值、两次关闭出错、错误属性读取
   抛出及嵌套捕获。SDK O0 把正常清理分支的错误 getter（夹具 PC 209）
   纳入原方法的写入捕获（handler PC 1227），这条路径与输入源码的 finally
   作用域不同，两版产物相同。Node 源码对照注入写入错误的 getter 异常，
   清理错误仍覆盖正常读取和关闭调用抛出。
3. **适用条件。** 先完成原已选计划的保留臂验证。仅候选仍缺少必要成员
   引用，且现有分析给出可复用绑定事实，才重试另一绑定方式。替代计划还要
   匹配已定位的两个调用和属性，并核查其余引用。若替代仍需额外保留臂或
   证据不足，保留原计划。
4. **所有者。** 求值计划选择负责接受候选，原 catch 绑定与别名证明负责
   可用性，同一结构化图及其 SSA 保持借用。第一次选择足够时无需试算另一个
   计划。验证保留一个可退回计划，替代求值在剩余资源内运行。
   [旧拒绝](../../../artifacts/build/main-group-exact/live-photo-baseline-ctest.log) ·
   [定向夹具](../../../tests/integration/nested_phi_copy_arms.mjs) ·
   [验收](../../../artifacts/decompile/main-live-photo-final-verify/summary.json)

## Saved later argument after a selection (2026-12-05)

1. **共因。** `MtsDownLoadHandler.ets/2403125` 的两次成员调用都保留了
   先前条件之后、后续 await 之前读取的属性。原 `LaterOperands` 在首个
   调用的 PC 1007 拒绝该属性。直接保存一个属性和通过另一 getter 获取
   属性的 SDK O0/O2 变体都会触发相同检查。
2. **近邻。** 夹具覆盖两处可选实参、嵌套 getter、到达 await 前的抛出、
   await 拒绝、接收者与完成值。调用之前已经保存的左值仍保留原读取位置。
   测试同时检查对象身份和读取一次，故意替换成员的 getter 仍只会在原成员
   引用准备完成后运行。
3. **适用条件。** 暂存必须拥有同一调用中唯一的原后续实参用处。区间沿正常
   路径访问该根的已有内联子树，并检查实参次序、真实抛出点、catch 和复制。
   走到根以前无法开始其他实参，根负责提交这一次观察。跨不可解释的控制、
   异常暂存或多次观察继续由原约束拒绝。
4. **所有者。** 选择回放借用 `SavedArgument` 的精确用处和同一份内联归属。
   一次遍历期间保留当前根与本来就发布的实参行。无新建图、区域扫描或支配求解。
   [定向夹具](../../../tests/integration/later_argument_composition.mjs) ·
   [验收](../../../artifacts/decompile/main-mts-release-verify/summary.json)

## Later argument composition and member Reference (2026-12-05)

1. **共因。** `AvatarModel.ets/2383182` 的前两个选择有独立区间。第三个实参
   需要将已保存的属性读取与右侧可选链一并交给原调用的求值顺序证明。已有
   合成成功处理左右操作数，但尚未提交的外层引用使合成被丢弃。独立编译的
   参数、捕获和模块读取在 O0/O2 均产生同类 `kLaterEvent`，相邻的无左侧
   读取对照在旧版已完整。
2. **近邻。** 直接 `return await`、计算成员、另一独立调用、空基值、数字和
   字符串转换均有行为对照。左侧 getter 可以替换方法，调用仍保持原成员引用
   和接收者。原读取、转换、调用和 await 抛出时，后续实参的可观察行为与
   捕获值仍和原源码一致。需要不同异常暂存位置的实参须另由对应的异常证据
   证明，下一条同诊断记录尚未归因。
3. **适用条件。** 已检查的合成必须通过准确的实参边到达原成员调用。
   该实参包含已验证的选择，且其语法边已经发布或本次确实发生扩展。合成保留
   原执行根，再用原选择检查匹配所有待定调用及其属性和已封存行。前置效果、
   作用域、异常派发和接收者继续各自核对。拒绝的联合候选恢复此前计划。
4. **所有者。** `Composition` 保存依赖需要的调用，现有分相选择回放决定
   能否接续。仅新增稀疏的待定调用与根，覆盖标记和引用事实沿用原操作表。
   联合发布成功时不会再走独立合成路径。含独立合成的联合候选拒绝后，才重跑
   原合成，按原优先级保留已证明的输出。求值间隔和树继续独立核验。
   [定向夹具](../../../tests/integration/later_argument_composition.mjs) ·
   [验收](../../../artifacts/decompile/main-avatar-release-verify/summary.json)

## Composing retained references across catch bindings (2026-12-05)

1. **共因。** `GroupDao.mjs/2350026` 的普通分相计划先缺少调用 195 的
   原生成员引用。保留臂能恢复它，但仍缺少调用 246。备用 catch 绑定证明
   两次搬运不产生额外观察，并将调用 246 的两个选区、属性读取和调用组合到
   同一有序表达式。调用 195 在备用计划里仍需要保留臂。两种 SDK O2 赋值
   位置均复现最终的跨区引用拒绝，O0 已经拥有可用计划。
2. **近邻。** 新夹具移动游标赋值在 await 后的执行位置，检查循环更新、
   两个先后调用、抛出 null、错误属性访问、getter/调用异常和 finally。
   原套件复验单调用、无复制分支以及选区之后具有独立 getter 的拒绝反例。
   仍待验证在多种可替代 catch 绑定之外需要第三个作用域或别名证明的形态。
3. **适用条件。** 原先的保留臂候选必须在当前调用位置已有证明并仅因共用暂存
   而延后，且同一备用计划已证明原计划中下一处缺失的原调用与属性。原计划完成
   原有尝试后该引用仍缺失才可重试，候选必须恢复第一处并让所有必要的成员
   引用通过原有表示检查。测试比较接收者、错误身份、原事件顺序和可观察状态。
4. **所有者。** `BuildPhasedEvaluationPlan` 持有计划选择，`TryRetainedCopyArms`
   继续持有保留臂的作用域和阶段证明。原 `ValueProgram`、catch 别名和边
   沿用，先释放备用计划，使原计划保有其工作区。新增工作是已延后候选的一次
   后续引用查找，只有上述条件成立才走既有的一次有界备用计划重试。树与异常
   复验仍独立。未引入新的图、邻接表或成员调用输出路径。
   [分相计划](../../../src/source/evaluation_plan.cc) ·
   [定向夹具](../../../tests/integration/nested_phi_copy_arms.mjs)

## 已知捕获槽越界后的部分源码（2026-12-04）

1. **共因。** 普通与分相创建者的槽重定位共享 `EnvironmentIndex`。
   保留的 `kSlotRange` 区别于非法帧链、未知外层、未初始化和写域失败。
   SDK 两种优化下，直线和独立早返回的临时副本都在同一原闭包捕获
   证明被拒绝。真实 `CloneRecoverBase` 则先在分相帧合流处被拒绝，
   晚期同类槽错误仅发生在一组深帧到达。
2. **近邻。** 测得没有改变槽编号的六份模块依旧完整。覆盖读取前 getter
   及其抛值、可正常返回的分支、原闭包的直接调用和两个方向读写捕获的
   兄弟。绕过缺失读取的跳转有独立的后缀，两个负例保持拒绝。保留
   try/catch、挂起、原方法子创建或混合到达还需分别确认其作用域边界。
3. **适用条件。** 仅同一个实际创建证明给出明确越界的原普通
   `LexicalLoad`。所有保留正常边留在前缀或到达准确的缺口。重新绑定
   前缀时仍验证每个实际捕获的身份及原父符号。确认保留的普通效果
   修复后不能制造缺口后的值或执行结果。直接调用经原捕获别名可能
   观察到缺口，因此保留源码可见性和局部原位置，标记该方法未完整。
4. **所有者。** 入口仍由原捕获计划负责槽可达性，工作终点借用原记录
   前缀处理，家族树以同一父树检查剩余捕获，最后同时撤销完整方法证据。
   新工作仅在明确缺失槽出现时运行，失败后释放旧方法产品并只重读一次。
   沿现有家族顺序传播直接调用注记。更一般的存储搬运、间接调用和多层
   调用结果依赖只由整记录未完整状态覆盖，尚无精确逐点传播。
   [正反验证](../../../tests/integration/captured_slot_prefix.mjs) ·
   [46ef 整包](../../../artifacts/decompile/worker-clone-capture-prefix-d11/review.json)。

## Relative branch widths after await layout (2026-12-04)

1. **共因。** `CoreEngine/1334774` 在原 PC 420 后插入已证明的 await
   续接桥。原有 PC 475 回跳到 347 的八位位移为 −128，随后超界。旧
   重定位只会扩宽新桥，使合法 await 仍报 `kUnsupportedShape`。固定
   SDK O2 的 −127 回跳独立复现，原 SDK O0 与两侧尺寸均已存在合法输出。
2. **近邻。** 逐条复验原 JMP、JEQZ、JNEZ 的正负边界、32 位目标与
   带寄存器比较的 16 位上限。SDK 直接组合两次 await 和循环执行验证
   两种分支及三种错误时序。等价的内存布局变体覆盖 +127 前向条件分支，
   以及一个保留用户 Catch 的独立 await 形态。几何扩大至 16 个桥和
   回跳同样完成，没有逐个桥重新布局。
3. **适用条件。** 只在实际编码超界时借同一有证据的指令签名，保持原
   物理目标、非位移操作数、跳转条件、异常边及原 PC。保留编码上限的
   负例。不能用不同谓词互为反向，或将目标落在其它指令中间。
4. **所有者。** 固定 ISA 解码表持有更宽的同签名编码。现有协程
   `Rebuild` 消费已经验证的 await 桥和原目标，直接改同一个工作体。
   `ProveCompletionLayout` 及异常位置重定位继续独立核对续接和保护。
   [SDK 回归](../../../tests/integration/async_branch_relocation.mjs) ·
   [固定 ISA 测试](../../../tests/unit/abc/instruction_test.cc) ·
   [真实和前向布局证据](../../../artifacts/decompile/worker-46efcc39-core-branch-relocation/)。

## Parallel phi bindings for Catch snapshots (2026-12-04)

1. **共因。** `1325260` 的第二个空值选择保留了两次私有寄存器搬运。
   同一原合流点上的两个 Phi 在三条原来边各自都读到同一个值，但名字
   不同。已存在的异常副本复用只识别同一 Phi 读出的支配快照，第二选择
   因而不能为尚未表达的成员调用提供合法实参。两个副本均证实不改变原
   v5，临时同时以 NOP 代替时旧引擎才完整。
2. **近邻。** 逐边等式在 2、200、201、402 个 Phi 上覆盖复本、输入逆序和
   分裂来边。一个 Phi 在两条边交换到达值时拒绝，即使其输入集合相同。
   真实记录只改原 PC 544、619 或 623 的一次异常保存，每条都仍拒绝。
   同一 handler 观察到不同阶段值的固定 SDK O0/O2 近邻也仍拒绝。
   另测 72 份 O2 近邻的 await、分支、循环和快照组合，结果均与原版一致。
   尚无第二份独立编译夹具同时复现原样本的双 Phi 和两条保存。
3. **适用条件。** 两个同块 Phi 比较完整原边签名和安全值域。后续 Phi
   和异常保存仅在已有支配和循环激活分析证实持有同一次绑定时才借用。
   异常独立验证仍核对原 Before、handler、来边复制和实际可抛表达式。
   保留局部变量写入、getter、强制转换、首参 TDZ 和调用接收者。
4. **所有者。** 正常值简化和分相计划共用 `CoalescePhiEquations`。旧
   Reference 路线均未能恢复时才尝试对齐，借现有分相 ValueProgram、
   支配、实际到达边及 `IndexPhasedPhiAliases`。同一不可变图版本、支配
   生命周期和空迭代器覆盖的核验复用同一对齐根，单独验证可重演该证明。
   没有改原指令、异常边、原 SSA 图或打印器。
   [原 Phi 逐边事实](../../../artifacts/decompile/worker-46efcc39-operation-worker-alias-trace/enhanced.log) ·
   [寄存器反例](../../../tests/integration/operation_worker_phi_snapshots.mjs) ·
   [独立原语言变体](../../../artifacts/decompile/worker-46efcc39-operation-worker-neighbors/summary.json) ·
   [分析与反例](../../../tests/unit/analysis/value_phi_test.cc)。

## Ark async iterator ResumeReturn destination (2026-12-04)

1. **共因。** `stream2lines` 及独立通过同一异步协议的 O2 形态都在执行
   `for await` 的 body 内直接挂起 yield。其原 RETURN 结算绕过活动的迭代器
   关闭；打印为 ECMAScript 会新增 getter、调用和可能的异常。去掉守门版本
   的确曾错误发布 `.mjs`，独立运行呈现六种差异。
2. **近邻。** 独立短循环与有活外层值的循环、循环体中的普通 `for` 和
   真实嵌套组合均回编。反向验证迭代 RHS 的 yield、迭代后的 yield 和在
   活动迭代内构造的独立同步／异步 generator，它们仍采用原 `.mjs` 路由。
   足额版的显式可移植迭代需要可信调用及获取能力，作为后续扩展。
3. **适用条件。** 必须已通过 `TreeOperands`，同一原 async yield 的
   `YieldExecution`、两次等待、直接 RETURN 协议及无原内联返回清理均已
   检查。打印到相同 callable 原生异步循环的 body 才使用 Ark 方言。挂起
   的 fulfilled return 跳过关闭；注入 throw 和 rejected return 保留原异常
   关闭。生成的模块仍需通过现有 ArkTS 可表示名与目标语法检查。
4. **所有者。** 原协程协议由 `ReadAsyncGeneratorYield` 检查，`TreeOperands`
   把保留的操作与实际 YieldExpr 对应；现有 `ResumeReturn` 表示原边，
   `TreePrinter` 重用自身按 callable 调度的实际 body，记录对应目的地方言。
   不复制包含关系，按原动作栈进入、退出，并让已有 record 发布器核验扩展名
   与模块名。同步委托已走独立解释路径，异步委托没有本证书。
   [真实 `.ets` 与 Ark 轨迹](../../../artifacts/decompile/worker-46efcc39-ark-dialect-runtime/summary.json) ·
   [正式源码回归](../../../tests/integration/async_generator_initial_resume.mjs) ·
   [编译与发布差异](../../../artifacts/decompile/worker-46efcc39-ark-dialect-compile/summary.json)。

## Shared async yield NEXT (2026-12-04)

1. **共因。** 真实 PC 969 与四个独立 O2 形态的普通边本可以进入
   已保留的 NEXT 续接，但 async yield 旧 owner 把相邻的第一条真实
   源码也标成 interior。原 O0 邻近通常经不同到达位置，三个已有通过的
   O0 在同一回归中保留原行为。
2. **近邻。** 终端与非终端、调用实参的活 Phi、跳板与 Catch 都经同一
   返回／异常／普通来边区分。两个到达的合流可以是不同对象，未恢复也不是
   `undefined`。四份独立 O2 通过各 30 条原 Ark 轨迹；普通 await 的真实
   外部进入反例和 async iterator 的 RETURN 关闭差异仍分别验证。
3. **适用条件。** 边进入真正保留的源续接，不能进入已认证协议的内部，
   不能读被省略的携带值或模式比较结果。等长移除真实覆写后原 SSA 拒绝。
   选择语法的独立阶段仍核对覆盖范围、回边、异常以及完成动作。
4. **所有者。** `ReadAsyncGeneratorYield` 把协议的物理范围停在原 THROW
   结束处，`NormalizeGeneratorLayout` 与现有 SSA 处理外部来边和续接的值。
   `TreeOperands` 只接收经认证的直接 async RETURN；`RecoveryFlow` 对
   它会绕过的真实异步迭代 body 拒绝原生 ECMAScript 表示。实际闭合与
   默认源码目标的后续语言表达单独验证。
   [前后首拒与来边](../../../artifacts/decompile/main-async-yield-ownership-review/shared-next-branches-2b4b80de.json) ·
   [共享 NEXT 回归](../../../tests/integration/async_generator_initial_resume.mjs) ·
   [真实运行差异](../../../artifacts/decompile/main-async-yield-ownership-review/published-stream2lines-4a95617f-runtime.json)。

## Async yield catch paths (2026-12-04)

1. **共因。** 快速检查不能越过 Catch 内第一个分支核对所有路径。实样本
   在 H802 的 v3 和阶段夹具都属于该不确定结果。同步 yield 已有同一槽
   的 Before、Commit 路径证明。此前原图入口只接受无私有范围的同步协议。
2. **近邻。** O0/O2 的闭包捕获、独立 await 与多个 yield、条件或异常进入
   仍各自保留状态。阶段夹具用两条 Catch 分支区分首读前覆盖和另一条直接
   离开，并验证不可以用被擦除的定义代替覆盖。不同 owner 的异步迭代器
   关闭仍由独立恢复阶段验证。
3. **适用条件。** 仅对已认证语义且快速结论未知的查询，沿同一体的原图
   验证普通保留写入或退出。任一路径先读取入口值都必须拒绝。真实方法的
   等长 PC806 变异保留同一异常入口并令旧 v3 可观察，因此继续拒绝。
4. **所有者。** `CatchRegisterPaths` 用相同的稀疏节点与槽查询服务同步与
   原图已经存在的异步 yield。既有相位图及派发只延长到本验证结束，
   不重放原体。后续 PC969 的共享继续端口需要另证投影边及到达值。
   [原路径和反例](../../../artifacts/decompile/worker-46efcc39-common-catch-paths-first/comparison.json) ·
   [阶段夹具](../../../tests/unit/source/async_failure_test.cc) ·
   [共用续接见证](../../../artifacts/decompile/main-async-yield-ownership-review/stream-yield-next-1133.json)。

## Async yield wait ownership (2026-12-04)

1. **共因。** async yield 有原值的等待和收到 RETURN 请求后载荷的等待。
   `stream2lines` 及独立 O2 的两种方法将同一物理槽分配给不同的角色，
   原 O0 布局以连续槽和固定指令位置寻找第二次等待，导致这些等待落到
   普通 await 路由。待察异常输入也因此指向错误的私有角色。
   [基线和 SDK 变体](../../../artifacts/decompile/main-async-yield-ownership-review/baseline.json)。
2. **近邻。** 一个夹具包含两个 yield 与两次用户显式 await，另一个用闭包
   读取 yield 赋值前后的值，包含注入 THROW、返回载荷拒绝和用户 catch。
   两组 O2 及先前完整的 O0 结果通过原 Ark 行为验证。拆开放到分支中的
   await、进入不同的捕获区和 finally 的更晚证明仍有拒绝，已有夹具保留。
   [独立 Ark 和原源码对照](../../../artifacts/decompile/main-async-yield-ownership-review/) ·
   [项目回归](../../../tests/integration/async_generator_initial_resume.mjs)。
3. **适用条件。** 第一次等待的结果必须进入同一状态的 false-done 结算，
   原 RETURN 边必须进入使用该恢复值的第二次已证等待并完成 true-done
   结算，原 THROW 使用原恢复结果。NEXT 保留真实绑定与后续控制。普通
   计算和活的临时版本不得擦除。把实际 false-done 改成 true、或把外部
   分支改跳入已封闭的 await 内部，保留拒绝。允许半开保护范围在已保留的
   普通 await 续接结束，不放宽进入该续接的独立要求。独立 O2 夹具把
   同一外部边分别改跳严格内部和保留续接，两者均在原边拒绝，原 try 表保留。
   [半开位置正反例](../../../artifacts/decompile/main-async-yield-ownership-review/small-half-open-endpoint-counterexamples.json) ·
   [阶段轨迹和等长反例](../../../artifacts/decompile/worker-46efcc39-common-yield-endpoints/ctest.log) ·
   [原保护与变异](../../../artifacts/decompile/main-async-yield-ownership-review/stream-half-open-endpoint-counterexamples.json)。
4. **所有者。** `ReadAsyncGeneratorYield` 消费 `AwaitRegion` 的配对、完成
   和续接，通过共用 `ReadResumeModeTest` 与 `VerifyOriginalMode` 核对
   两条原控制边。`ProveYieldCatchInputs` 用证书内的实际角色单独验证
   消失的写入。真正可达的 H802 捕获区仍需跟踪 v3 的观察，原布局与已编辑
   布局的事实不能跨版本替换。`RebaseAsyncHandlers` 仍拥有区间重映射。
   [新的局部阻塞](../../../artifacts/decompile/worker-46efcc39-yield-catch-detail/target.log) ·
   [整包对照](../../../artifacts/decompile/worker-46efcc39-common-yield-owner-whole/comparison.json)。

## Async await snapshot equivalence (2026-12-04)

1. **共因。** O2 在挂起区间插入普通的寄存器搬运。原目标 34 条候选
   中，至少五条定义有后续 catch 读。它们仍能省略，因为所有原入边上的
   目标槽已保存同一语言值。移除这些搬运后，旧模式求解也暴露了原始
   生成器结算指令清空不相关寄存器知识的问题。
   [直接原图证据](../../../artifacts/decompile/worker-46efcc39-common-await-snapshots-proof/)。
2. **近邻。** 共享等值求解仍核对普通 async 的多路径搬运、分支与 catch，
   覆盖 200、201、400 和 800 条复制。生成器的模式值跨创建、状态更新
   和恢复继续验证。独立编译的 O0/O2 迭代与委托形态可越过部分原检查，
   更晚的源树与关闭义务仍保留。
   [边界回归](../../../tests/unit/source/async_failure_test.cc) ·
   [SDK 对照](../../../artifacts/decompile/worker-46efcc39-common-await-snapshots-second/results.json)。
3. **适用条件。** 只擦除在原 Before 等于来源的真寄存器搬运。到达定义不同
   仍可证明等值，但一个不同的来源就必须保留该次写。保留经正常或恢复边
   实际会写的寄存器，异常边不借成功定义。模式值必须从所有原路径得到
   固定 ABI 的整数；错误模式保持拒绝。
   [等值反例](../../../artifacts/decompile/main-async-origin-reuse-review/relative-copy-counterexamples.json) ·
   [错误模式](../../../artifacts/decompile/main-await-mode-register-review/in-memory-pc107-zero.log)。
4. **所有者。** `RegisterCopies` 同时消费由源体直接建出的普通流与由
   `BuildCaptureFlow` 发布的同体正常流/相位效果。后一条路线不再次
   构图、求派发或复制拓扑，状态与等值编辑共用 `RewriteStateCopies`。
   `FindAwaitRegions` 继续独立验证协议布局，找到的六个区间仍要经过
   原异常输入和 async-yield 归属。这一轮后真实首拒为 PC 380 / handler
   PC 802 / v15。
   [异常输入复现](../../../artifacts/decompile/worker-46efcc39-common-await-catch-first/check.log)。

## Shared async state transport (2026-12-04)

1. **共因。** 生成器布局将实际状态寄存器当成固定槽，真实方法在初次恢复
   遇到第二个别名前缀。五种独立 O2 的生成器完成 catch 读取另一个实际持有
   同一生成器的槽。两者都需要普通 async 已有的状态定义和所有原来边证明。
   [实际诊断推进](../../../artifacts/decompile/worker-46efcc39-common-state-reuse-first/) ·
   [五组近邻](../../../artifacts/decompile/worker-46efcc39-common-state-neighbors/summary.json)。
2. **近邻。** 纯调用、带条件调用、finally、嵌套 finally 及不同 catch 的异常
   路径均核对同一状态和原抛出对象。迭代器、委托、await 等组合可越过状态
   恢复，但仍有各自的异常观察或完成义务。
   [回归](../../../tests/integration/async_generator_initial_resume.mjs) ·
   [独立行为](../../../artifacts/decompile/main-async-origin-reuse-review/behavior/summary.json)。
3. **适用条件。** 只有所有原 SSA 路径都来自同一个成功创建的状态才允许
   传输剥离或重写。真实语言值在同一物理槽的其他版本保留，混合的 catch
   状态拒绝，状态进入普通源码动作仍需拒绝。编辑重用已有分支与 handler
   重映射，原始来源映射与独立布局检查照常执行。
   [状态原边与改写反例](../../../artifacts/decompile/worker-46efcc39-common-state-reuse-proof/)。
4. **所有者。** `ProveAsyncStateCopies` 和 `AsyncOrigins` 在普通 async
   与生成器共用。生成器适配器借原图的 Before、Commit、Catch 及 SSA，先
   释放原图和临时事实，再按已验证编辑重建一次指令布局。输入原图与逻辑
   源布局使用各自的 PC。实样本后续五条快照的观察仍依赖原 catch 来边，
   不能按状态复制处理。
   [普通调用原 PC](../../../artifacts/decompile/main-async-origin-reuse-review/behavior/original-positions.json) ·
   [快照使用](../../../artifacts/decompile/main-async-origin-reuse-review/snapshot-uses.log)。

## Original async generator state (2026-12-04)

1. **共因。** 原异常图无法观察异步生成器创建及结算。实样本和 SDK
   的普通 await、显式 catch、异步迭代及委托形态均先在创建指令拒绝，
   需要同一个原寄存器 SSA 来检查跨 Before、Commit、catch 的状态读取。
   [真实方法](../../../artifacts/decompile/worker-46efcc39-common-state-proof/) ·
   [SDK 两档](../../../artifacts/decompile/worker-46efcc39-common-state-sdk/)。
2. **近邻。** 分别核对正常 resolve 恢复后第一次 acc 读取、可能抛出时的
   原 catch、普通与 deprecated reject 的各自值输入、状态更新前后的 acc
   保留。同步分配和非生成器的原观察仍沿已有处理。
   [阶段回归](../../../tests/unit/analysis/exception_throw_domain_test.cc)。
3. **适用条件。** 指令须具备固定 ISA 的输入窗口和精确相位效果。
   Resolve 结算回传不定义保存的 acc，原图将恢复 acc 视为不透明，并保持
   可能的保存依赖。实际 tail 的已完成 resolve 无可观察后续恢复。
   错误状态来源在原 SSA 可见，语言值的快照仍由原 Before 到达关系决定。
   所测仅证明原始观察，后续源码仍要验证协程身份、擦除和原异常可观察性。
   [独立原边复核](../../../artifacts/decompile/main-stream-generator-review/capture-flow-crosscheck.json)。
4. **所有者。** 复用 `ObserveCoroutine`、原派发和 `ExceptionSsa`，
   无第二套图或边。源码流仍拒绝原始生成器协议。当前 `stream2lines`
   源码首拒是 PC 12；下一步需按原 SSA 区分仅传递状态的复制和真实的
   catch 保存。异步迭代的正常和突然完成仍要单独验证。
   [整包对照](../../../artifacts/decompile/worker-46efcc39-common-state-parity/whole-compare.json)。

## Initial async generator resume (2026-12-04)

1. **共因。** 旧异步入口把滞留的局部纯准备和结果写入按完整模板匹配。
   SDK O2 可以保留准备值并省掉初次恢复的死槽。真实 `stream2lines` 和
   独立 `for await` 探针还在初次状态协议内有非相邻复制。普通末尾 await
   的续接处可以进入隐式返回，旧 yield 探测把该返回的 resolve 也收入。
   [O0/O2 对照](../../../artifacts/decompile/worker-46efcc39-common-await-owner/summary.json)。
2. **近邻。** 空生成器、回调、await 及连续 await 采用同一条证明。独立
   活词法捕获与 O2 两次调用通过；显式 return、默认参数、委托 yield 及
   需要保存异常状态的异步迭代形态仍有各自的完成或表示义务。同步和普通
   async 使用其原协议。
   [活捕获](../../../artifacts/decompile/main-async-generator-candidate-review/comparison.json)。
3. **适用条件。** 首次挂起的准备须有无作用、不可抛的直线控制，只写入
   私有局部或由本段确定的累加器。读取已擦除的 CREATE 或 mode 会在各自
   的原指令处拒绝。await 仍有共用 `AwaitRegion` 及原异常路径证明，向后
   续接可共享隐式返回的首个保留端口。yield 须先拥有隐式返回之前的实际
   settlement，再执行完整的恢复和关闭校验。
   [正反例](../../../tests/integration/async_generator_initial_resume.mjs)。
4. **所有者。** 继续用 `NormalizeGenerator` 的帧准备、界限和初值观察，
   借现有 await 区域与隐式退出的端口，无新增图或求解器。真实 833676 的
   后续复制要交给可复用的原 SSA 状态等价与擦除见证。外层生成器标识和
   内层真实 `done`、迭代器保存具有不同观察义务；异步关闭和 fallback
   实参数也须使用原 VM 证明再选源语法。
   [原状态与反例](../../../artifacts/decompile/main-stream-generator-review/state-flow.json) ·
   [整包](../../../artifacts/decompile/worker-46efcc39-common-async-entry-final/summary.json)。

## Iterator inputs and native entry identity (2026-12-04)

1. **共因。** `VerifyIterationPayload` 对原始接收者和具名 self 仍用仅接纳
   参数的符号检查。真实 getter PC 41、O0/O2 的方法、getter、原值关闭
   返回及函数 self 都在这一处拒绝。`TreeOperands::Input` 已分别认识完整
   的 ABI 身份和由成功操作产生的接收者。
   [首个拒绝](../../../artifacts/decompile/worker-46efcc39-font-table-exact-flow/trace.log) ·
   [旧版等价形态](../../../artifacts/decompile/worker-46efcc39-font-table-witness/summary.json)。
2. **近邻。** 支持直接读取、透明别名、继承类普通方法、早退关闭、接收者
   初始化前后，以及在汇合引入另一来源的局部变量。原本完整的 `new.target`
   和字符串右侧走原路径。探查的两档 `for…in` 在 `ForInError` 先拒绝，
   此处没有对应的迭代输入复核，该独立准入仍未解决。
   [行为与身份反例](../../../tests/integration/for_of_entry_operands.mjs)。
3. **适用条件。** 原始入口必须对应同一参数符号、同一 `ThisExpr` 所有者，
   或语言域内的同一具名 self。ABI `new.target` 仍核对 source contract、
   callable 与所有者。派生构造器使用 `super` 的正常结果时须已有成功接收者
   绑定。不同来源的 Phi 使用各自的已证明绑定。结构和源语义验证仍各自核对原用途。
4. **所有者。** `CheckTreeEntryOperand` 与 `CheckTreeReceiverOperand` 复用
   `TreeOperands` 原 ABI/语法核对。`TreeFlow` 借同次遍历的 `flow_.receivers`
   确认成功接收者，独立检查关闭值及获取点的真正语法。没有构图或新求解。
   [实际八 worker 对照](../../../artifacts/decompile/worker-46efcc39-font-table-whole-final/summary.json)。

## Projected literals in exception result saves (2026-12-04)

1. **共因。** 两个原始操作分别保存其已完成结果，在同一物理抛点需要比较
   两个保存的值。旧验证对这类保存查找实际绑定读取，但源码投影将两次
   读取替换成同一个常量时，已没有可查询的读取事件。O2 终端 Catch
   的两个定义均有独立的原结果和 Commit 证据。
   [实际首失败](../../../artifacts/decompile/worker-package37-effectful-hosted-terminal-observed/trace.log)。
2. **近邻。** 原生守卫、宿主迭代动作和普通可抛操作均能发起同一份暂存
   检查。SDK 两档的终端 Catch、带正常汇合的 Catch 以及此前按绑定版本
   比较的结果保存已对照。不同常量、缺失常量证据及替换了整个 RHS 的
   定义均保留拒绝。
   [阶段正反例](../../../tests/unit/source/exception_result_recovery_test.cc) ·
   [Ark 对照](../../../artifacts/decompile/worker-package37-effectful-hosted-literal-traces/differences.json)。
3. **适用条件。** 两次保存都必须独立匹配原结果、解释的表达式与支配
   其写入的 Commit。写入的整个 RHS 必须就是原输入，两个精确投影
   都要证明同一 `PrimitiveId`。实际异常目标、到达写入和逐次结果保存
   数量仍分别验证。
4. **所有者。** `VerifyExceptionStageRecovery` 复用原有 `normal_writes`
   与 `LegacyFlowProjection::ReadLiteral`，与源码流程和打印使用同一份
   发生点投影。此次比较只读取已验证的数据，未增加拓扑、支配或到达定义
   求解。默认路径仍需证明 `kAfterClose` 的可抛清理和原 Catch 的重新进入。

## Native literal close snapshots (2026-12-04)

1. **共因。** `LiteralPlan` 已把原字段和依赖覆盖到原生字面量内，关闭快照仍
   按每条异常边为物理写入定位。放到后续语句的保存不支配表达式内部的真实
   异常。仓内 `682745` 及 O0/O2 的单字段、有可抛前置字段、嵌套对象均有
   同一个失败义务。
   [原异常与已发表归属](../../../artifacts/decompile/worker-46efcc39-backup-stage-owner/target.stderr) ·
   [原版和候选](../../../artifacts/decompile/worker-46efcc39-backup-literal-witness-final/witness-parity.json)。
2. **近邻。** 带守卫的导入读取及普通 getter 和成员调用均由各自原始
   `Before` 进入相同关闭路径。O0/O2 对照覆盖字段嵌套、单次快照、多次循环、
   关闭失败和异步挂起恢复。两次求值可抛到同一 catch、但分别保存 1 和 2 的
   形态保留独立字段保存，源码和位置保持逐字节一致。动态计算键和分阶段数组
   仍由包含其原事件的计划决定，未单独验证这两个 lowering 的同形问题。
   [源码行为测试](../../../tests/integration/for_of_literal_close_snapshots.mjs)。
3. **适用条件。** 只借同一已验证字面量里的真实分配点保存，分配点和被覆盖点
   都必须有各自发布的原关闭入边、相同原 handler、迭代器和公开快照行。复用
   不改变每条边的原异常目标。需另找语法保存点的合成表达式及不同保存值仍走
   各自的验证。`VerifyExceptionStageRecovery` 对每条原始边独立检查写入支配
   和到达定义，等值的常量与保留 SSA operand 仍需在原边上可用。
4. **所有者。** `LiteralStageOwners` 以前已有 `LiteralEventView`，仅把实际
   匹配原处理器的少量 `(operation, allocation)` 行保留给 for-of。阶段验证按
   原图和计划重导出证据，关闭投影直接借行并比较已有 `PlanCloseStages` 行，
   没有第二份字面量归属图。早期覆盖按原事件和物理 unit 迁移，保留它们的
   原来边；源码树验证各自的 Before 和唯一到达写入。
   [整包性能与产物对照](../../../artifacts/decompile/worker-46efcc39-backup-literal-final/summary.json)。

## 2026-12-04 选区保留值经纯副本进入 Phi

1. **共因。** 分相选区发现需要把前缀的测试用途和保留臂上的实际 Phi
   用途交给同一个随后选区。真实方法和 es2abc O2 变体均因透明副本的
   原用途没有归入保留臂，失去外层选区及成员实参证明。
   [首个事实](../../../artifacts/decompile/worker-package37-1c5d-d2d-path-trace/target.log)。
2. **近邻。** 测试覆盖普通和可选的外层调用、命名和计算成员、单独
   的后续读取及写改后的值。两种 API 的反例额外观察、写改中间值及
   独立 Phi 均保留自己的证据。独立 O0 中完整子选择先产生一个 Phi，
   再把它送给不同的外层 Phi，假臂还保留另一个供多个用途的快照。
   分相缺普通 `SelectionRegion::forwarded` 对应的完整交接。
   [源行为回归](../../../tests/integration/committed_selection_composition.mjs) ·
   [O0 前端语义边界](../../../artifacts/decompile/worker-package37-1c5d-d2d-copy-o0-trace/target.log)。
3. **适用条件。** 每个副本无效果与抛出且既有放置消费精确的唯一
   `UseId`，最后一个用途必须是所选原始正常 Phi 边。只有两个查询
   指向同一原始读取，才能归到同一测试和保留臂。复用之后，组合与
   选区验证仍负责各入口覆盖与作用域、效果、异常。
4. **所有者。** `DiscoverPhasedPhiSelections` 复用 `IndexPhaseInlineRoots`
   定位终端，只给确有副本的原 Phi 用途缓存其来源。缓存范围是一
   次发现及其不可变放置。查询给每条路径至多一次反查，不同终端
   的路径不会共用已占有同一精确用途的副本。
   [实际八 worker 对照](../../../artifacts/decompile/worker-package37-1c5d-d2d-cached-whole/compare.log)。

## 2026-12-04 分相字面量完成后沿用原根放置

1. **共因。** `BeforeLogicalFusion` 把所有拥有原末次定义的字面量重放为
   `kMultipleUses`。`PublishObjects` 完成私有字段时可以保留对象分配的原根放置。
   这种对象的临时值原因已经由实际可见用途决定。`SubWindowUtils` 的 PC 110
   和同类 O0/O2 字面量在 `kTemporaryReason` 拒绝，回放把唯一跨区用途改成多用途。
   [原计划与回放](../../../artifacts/decompile/worker-package37-sub-window-reason-owner/sub-window.log)。
2. **近邻。** 测试覆盖等待后的独立字面量、未使用的局部值、不同字段顺序与
   带副作用的分支，含普通与 `try` 路径。用直接返回、传参或在其他效果后传递该
   对象的旧样例对照原输出。等待失败、字段 getter 抛出及被调用成员的接收者
   由轨迹核对。
   [双档编译矩阵](../../../artifacts/decompile/worker-package37-sub-window-release-neighbors/summary.json) ·
   [行为回归](../../../tests/integration/phased_literal_field_root.mjs)。
3. **适用条件。** 既有的私有字段计划已给出末定义，恢复区间中的分配仍是原
   `kRoot`。继续使用原放置及临时值原因。真正并入操作数或 Phi 的情况继续
   重建原根沿用既有条件。单个跨区用途、多用途及无临时量仍由通用观察索引和
   精确临时值复核判断。
4. **所有者。** `BeforeLogicalFusion` 消费同一个 `BeforeResultComposition`
   放置和 `logical_objects` 定义点。`VerifyPhasedObjectOperands` 保留原字段、
   效果区间与异常证明，`VerifyEvaluationPlan` 继续用 `RootTemporaryReason`
   重验真实用途。此查询无新增构图、索引或求解。
   [整包对照](status.md)。

## 2026-12-04 选臂中的成员调用借用对象定义

1. **共因。** 正常流的 `VerifyLogicalValues` 将同一对象实参在嵌入成员调用和
   包含该调用的条件臂各核验一次。旧布尔标记触发第二次登记失败，即使分配、
   实参发生点和最后的原定义完全相同。`DeleteCallLog` 的 PC 525 与编译的
   条件加法作为外层成员实参的 O0/O2 形态在此义务拒绝。
   [原域和定义](../../../artifacts/decompile/worker-package37-delete-call-log-object-owners/delete.log)。
2. **近邻。** 独立形态覆盖闭包捕获、两个条件臂各有独立调用、外层较早实参、
   普通字段或内联数组的位置变化。没有外层调用的直接返回、提前逃逸的对象
   都验证原行为，后者的实参保持同一对象。故障中断后不能执行剩余字段或重读
   已经取到的成员。相近的 `try` 形态仍有分相 `PrefixEvent` 义务；本修复只验证
   普通流的原成员归属。
   [编译对照](../../../artifacts/decompile/worker-package37-delete-call-log-arm-reuse-neighbors-verified/summary.json) ·
   [运行对照](../../../tests/integration/initialized_literal_arms.mjs)。
3. **适用条件。** 对象及字段在同一最终计划中已经核验，且核验该原操作的
   成员调用确实属于本选臂的原操作域。保留精确 `UseId`、对象放置、最后定义
   和区间回放。另一个选臂或未包含该调用的域无法借用。先经过可观察逃逸的对象
   继续作为其原值传给调用。
4. **所有者。** `ReferenceOperandReplay` 执行每次 `VerifyLogicalValues` 内的
   同一个核验者索引，`Domain::Verify` 同时记录原操作和原字段的来源。
   `ConstructionArmRoute` 已持有排序的原操作，借用时只对该调用二分，至多
   每个需要复用的原操作或字段一次。沿用现有普通流计划、原图和区间事件，
   分相调用另由原异常状态和放置义务控制。
   [整包与实际求解次数](status.md)。

## 2026-12-04 局部选择与成员对象实参的共同合流依据

1. **共因。** 晚期成员引用的对象实参依赖一个已有局部选择的正常
   keep 用途。候选发现据此找到了外层分支，发布阶段却漏掉该前缀的
   joint 观察记录。正常流复核保持实际原边和路线等式。实包 PC548
   和等价固定 SDK 夹具均在该等式首先失败。
2. **近邻。** 包括不同优化档、回调字段在条件前后、额外字段、
   短路或显式条件式。反例包含提前逃逸的对象、getter 或字段写入抛出、
   被改变的 callee 和不能早读的闭包。异常路由上的旧 O0 形态仍有自己的
   恢复义务，未纳入新准入。
3. **适用条件。** 原局部区间已验证，最新候选的实际输入用途、
   保留用途、保存行为和 scoped keep 与原局部消费者一致，并且由实际
   接受的 Reference 路线借用。仅保留同一 joint 观察事实，原局部与
   成员实参区间仍独立验证各自的效果和发生顺序。
4. **所有者。** `CompleteReferenceRoutes` 借初次的 `SelectionConsumer`
   和已有局部域，将同一用途交给 `PublishJointOwners` 和原
   `VerifyJointSelectionUses`。复核仍从原值图推导观察并验证成员区间。
   [实包和编译回归](status.md)。

## 2026-12-04 较早实参与选择共用的原立即数

1. **共因。** 被后一个实参的选区捕获的前缀若还有较早的同成员
   实参读点，原有作用域检查会拒绝移动它。数值立即数可以在原
   读取处直接拼写，但晚期 retry 的普通引用祖先并不连接未发布的选区。
   `ShareScreenManager.cancelShare` 与独立 SDK O2 近形均命中这个义务。
2. **近邻。** 同步、await、较早实参有副作用、两次松散相等比较，
   均应保留原 callee、接收者、求值顺序和 Catch。对照使用不同数值、
   提前保存结果以及由 getter 取得的共享值。Node 的对象在两次转换
   返回不同的值，也验证了只重复写数值而仍进行两次真实转换。
3. **适用条件。** 已有 `ImmediateCopyOperand` 证明可重复拼写。共享
   定义的用途都须属于同一实际成员引用，要么在已检查的选区内，要么
   在同一调用的更早实参发生点。候选仍是提案，独立的完整重放负责原始
   放置与 Catch。其他用途和可观察生产者保留各自的证据。
4. **所有者。** `ClosedScope` 借已有实参、使用链和选区所有权，提供
   稀疏的 `(producer, argument UseId)` 提案。`ProposeRepeatedArgumentImmediates`
   继续是后期重试入口，同一图上无需再发现选区或构建另一张图。只有
   命中作用域失败的纯立即数才读其用途链。不同失败 scope 的相关前缀可能
   重读同一用途链，尚未按 producer 合并负查询。提案随本次求值计划
   持有，最终恢复由原重试独立复核。
   [实包和正式回归](status.md)。

## 2026-12-04 成员实参中多层选择的发生点

1. **共因。** 当子选择的值兼有测试和正常 Phi 转发用途，条件链需要证明后
   一选区拥有该转发，成员引用才能验证整个实参。比较等纯 RHS 还必须
   从它实际所属的父选择取得异常派发。仓内 `CommonUtils` 和独立编译的
   同步、await、for-of 三形态在基线均失去成员实参的引用证明。
2. **近邻。** 固定 SDK 两档的 30 组近形包括替换逻辑连接、再加一个
   选择、普通实参或迭代体。O0 中独立子 Phi 直接送入另一 Phi 的可选链
   仍缺完整的分相 `SelectionRegion::forwarded`。已有不同异常状态、额外读
   以及在成员读取之前已经保留输入的验证义务继续独立。
3. **适用条件。** 保留值的实际原用途必须全属于同一个后继测试和该测试
   所选的 Phi 边。借用父派发前，唯一观察必须属于该父选区准确的正常
   Phi RHS 发生点。区间仍验证抛出、作用域、接收者和效果序。新增条件
   使用原用途和作用域，沿用未封候选的既有有限轮次。
4. **所有者。** `DiscoverPhasedPhiSelections` 复用终端用途缓存和
   `owns_forwarding`，短路链在原图后序消费已证后继。共享 `PhasePredicatePrefixes`
   记录准确的原 Phi 所有者，`OperandSelections` 的提案和复验都用已有
   依赖组来约束派发。其他表达式、输出和调用次数的整包对照见
   [状态记录](status.md) 与
   [源行为回归](../../../tests/integration/phased_reference_selection.mjs)。

## 2026-12-04 分相调用的早期实参

1. **共因。** 分相调用在组合后还会登记选区所需的早期实参。登记的
   `UseId` 与组合原本消费的用途一致。旧 `Composition::Owned` 已经
   允许此时重放同一 callee，却拒绝了较早实参。真实包中两处首失败均
   在普通完整调用重放的所属检查，精确用途、求值生产者和融合语义已经匹配。
   [首失败与用途](../../../artifacts/decompile/worker-package37-0bbd-order-trace/trace.log)。
2. **近邻。** O0/O2 编译的命名、计算成员、调用语句、返回表达式及
   多个早期实参均复现。可选链既可成为独立后续实参，也可进入后续对象字段。
   重复读同名属性的测试使两次 getter 返回不同值并分别可抛出。额外的
   同值观察与不同 catch 下的读取保留原来位置与共享。
   [SDK 与行为测试](../../../tests/integration/short_circuit_reference_prefix.mjs)。
3. **适用条件。** `UseId` 必须与已封存用途严格相等，并且属于当前完整
   成员调用。原成员读取仍须由真实 callee 位置消费。原作用域内的顺序、
   路径和异常状态继续用同一重放方程验证。test 同时比较读后替换成员的
   接收者和异常行为。嵌套引用范围及仅重放部分实参的 cut 保留各自证明。
4. **所有者。** 选区的发布与重放继续负责 callee 和实参所属映射，
   `Composition::Owned` 只借用其现成映射。`Compose` 与独立的
   `VerifyPhaseSelectionOperands` 仍核对原始用途和区间。整包逐字节
   对照未发现原来发布的输出变化，未增加求解或索引。
   [实际八 worker 对照](../../../artifacts/decompile/worker-package37-0bbd-order-whole/compare.log)。

## 2026-12-04 字面量作为成员接收者

1. **共因。** 普通字面量的消费者普查在同一个成员引用中，把原来的属性读取
   基值和匹配的调用接收者视作两个独立观察。普通表达式的用途索引已用
   `IsMemberReceiver` 折叠这个 VM 线索。嵌套字面量同时产生条件值时，错误普查
   会阻断把构造与外层成员读取配对。仓内 `112642` 的外层调用和独立 es2abc
   O0/O2 最先报告同一类成员引用放置失败。
   [原始操作与用途](../../../artifacts/decompile/worker-package36-d003-flow/calls.stderr)。
2. **近邻。** [SDK 行为测试](../../../tests/integration/literal_member_receiver.mjs)
   覆盖数组和对象成员、计算属性名、额外传递同一对象、外层 getter 晚绑定及逐点
   抛出。带 `try/catch` 的等价数组形态使用分相图，仍需给嵌套引用提供私有
   indexed array 原始字段区间。
   [分相对照](../../../artifacts/decompile/worker-package36-d003-flow-caught/calls.stderr)。
3. **适用条件。** 接收者必须与该调用的实际成员读取基值相同，且源码约定允许
   用原生成员引用表示它。仍以未排除的用途检查单次观察。完整构造的身份和执行
   顺序、外层成员 getter 位置、调用关系及异常继续由原来的区间、调用计划和树
   校验检查。真实记录的八并发输出及四类 SDK 变体已验证。
4. **所有者。** `ObjectConsumer` 借用已有接收者等式、规范化用途链和
   `LiteralPlan` 定义记录。原 `ReferenceRouteIndex` 与 `Domain` 仍负责选择
   交汇与执行区间，独立重放使用相同消费者普查。条件适配取决于真实引用，
   等价别名或改变字面量类型可直接复用该机制。

## 2026-12-04 关闭续接与原迭代器的循环锚

1. **共因。** 在普通内层循环中提前返回时，关闭动作的最内循环与正在关闭的
   原迭代器不同。旧投影以最内循环为续接锚，续接属于另一控制组件，导致
   不能形成合法的前向标签。真实 `downloadResource` 还具有独立的保护范围
   重叠，图中的目标仍由同一内层 try 保护。
   [独立 O0/O2 初步对照](../../../artifacts/decompile/worker-package37-149-ringtone-anchor-matrix/) ·
   [真实 try 与循环身份](../../../artifacts/decompile/worker-package37-2d02-ringtone-try-ownership/)。
2. **近邻。** `nested_close_anchor` 覆盖有独立回边的普通 `for` 和 `while`，
   在正常耗尽、内层 break、提前 return、await 拒绝和各类 close 异常时
   对照执行。`finally` 按条件更新局部变量。可抛的内联 cleanup 和循环内
   普通 Catch 作为反例，原始异常发生点及保护范围保持不变。
   [可抛 cleanup 的原始范围](../../../artifacts/decompile/worker-package37-6a73-ringtone-raw-cleanup/raw-effects.log)。
3. **适用条件。** 续接锚来自原始 `CloseIterationBoundary`。动作在该循环内、
   续接在它外部，两个端点仍在同一个保留 try。当锚改变时，保留的续接
   在退出该保护范围前须已证明不可抛且无挂起；此阶段仍无法证明一般的
   `IteratorClose` 与可抛的内联 finally 按原顺序交替执行。已认证的正常
   退出之后继续使用原控制和异常验证。
4. **所有者。** 普通 try 封闭阶段借用已有原始阶段索引解析迭代头，关闭动作
   借用 `VerifiedProtocolRegionOwnership`。由 `ComposeExceptionLoops` 生成同一
   `NestedForwardTransfer`，沿原邻接检查新锚的保护范围，每个纳入节点只处理
   一次。独立验证重放原锚、真实 loop/try 出口及源码目标，未新建图。

## 2026-12-04 关闭守卫的原始边和纯转送

1. **共因。** `CallRingToneDownload.ets` 原 PC 7454 的 Catch 输入取自上游
   Phi；其中一个操作数的全局真值未知，但它经真实关闭守卫的真边进入
   Phi。旧 `ProveClosedThrowEntries` 只缓存全局布尔值，忽略该入边约束，
   导致原始关闭边界和完成端口错误地需要再执行关闭。
   [原始 Catch 与关闭守卫](../../../artifacts/decompile/worker-package37-5e088-ringtone-guard/target.log)。
2. **近邻。** `close_entries_test` 用实际分相流和 SSA 比较同一混合 Phi
   的直接真边、等价拆边、长纯副本和独立入边，并检查途中存回 false、
   可抛调用进入 Catch 以及回到同一静态 Phi 后重新选择 false。编译的
   O0/O2 `retained-cleanup` 保留两种异常入口的原始 `closed_guard` 义务。
   其他编译变体未命中新证明。已确认独立的 `return-and-break-O0` 和
   实际记录共有后续的循环归属阻塞。
   [阶段回归](../../../artifacts/decompile/worker-package37-2d02-ringtone-edge-regression/edge.log) ·
   [独立编译近邻](../../../artifacts/decompile/worker-package37-5e088-ringtone-sources/)。
3. **适用条件。** 原边必须是同一迭代器已验证的关闭守卫真边，并匹配其实际
   SSA 输入。等价前驱可以经过具唯一原始入口的无副作用、不可抛传送，且
   途中不能重新执行该 SSA 定义。额外入边、异常和循环迭代必须继续用其
   自己的证明。`CloseGuardEdges` 保留副本在同一次传送中的次序，避免把
   尚未执行的副本用于更早的边。正常关闭和异常去向照旧独立重放。
4. **所有者。** `Derivation` 在同一次关闭入口证明中借用现有前驱表、
   分相值路径和不可抛传送查询。稀疏证明只保存候选边及其纯副本。
   每条传送最多匹配同一个入口，查询只读现有 SSA/Phi 及稀疏索引，
   无新增图、拓扑解算或 EdgeDominance 查询。`CompletionPorts`、保护
   范围和独立重放继续消费 `DerivedCloseEntry::closed_guard`。

## 2026-12-04 关闭异常续接中的已关闭证明

1. **共因。** 外层 Return-close 抛出后，原始下一条关闭端口属于已经关闭的
   内层迭代器。关闭入口分析在各原始异常边上已证成守卫取真。之前只有单独
   的关闭抛出根使用这项证明，续接只能从当前链记录此前执行的关闭，
   因而误判为需再次执行内层关闭。
   [原始边与源码目标](../../../artifacts/decompile/worker-photo-access-bd7586-native-dispatch-transitions/photo.trace) ·
   [边上的 SSA 守卫](../../../artifacts/decompile/worker-photo-access-bd7586-native-dispatch-guard/photo.trace)。
2. **近邻。** 独立编译的嵌套遍历覆盖 fresh 内层、已关闭内层、异常 getter、
   关闭调用、原始返回结果为原始值及下一轮重新获取迭代器。
   保留的普通处理器在可观察代码前终止完成链。
   [Ark O0/O2 轨迹](../../../artifacts/build/worker-photo-access-d318/native-dispatch-behavior.log)。
3. **适用条件。** 续接必须沿原始边到达其对应的 Catch，且该边所选的 SSA
   输入已证明同一协议的关闭守卫取真。未知或混合值按已有链状态处理。
   求解仍核对守卫跳过保留的异常来源和目标。原始正常返回无后续关闭；
   getter、call 和 primitive 错误均检查退出内层私有处理器后进入普通 Catch。
   [整条记录定向复验](../../../artifacts/decompile/worker-photo-access-bd7586-native-dispatch-final/summary.log)。
4. **所有者。** 关闭入口分析继续拥有 Catch-phi 上的边级证明。完成端口只
   继承布尔事实并复用原有持久闭合集合。转发只经过已验证的内部关闭或
   无副作用的重抛路径。遇到保留 Catch 就停止，后续任意代码独立分析，
   因此闭合位不会跨越新的迭代器获取。源码派发目标等式继续独立核对。
   [完成端口约束](completion-ports.md)。

## 2026-12-04 选择表达式中的关闭快照

1. **共因。** `PhotoAccessUtil.ets` 的 `587059/getPhotoAlbums` 在原始
   PC 31164 校验分支时，遇到本属于条件臂的异常存值语句。守卫所在的原始
   异常边已经有词法初始化证明。选择表达式的原始路径仍保留该边，关闭快照
   原来要求为它发布独立语句。独立编译的双层遍历与条件返回在 O0/O2
   都出现相同的树放置拒绝。
   [原始放置追踪](../../../artifacts/decompile/worker-photo-access-d318/traced-quiet.stderr)。
2. **近邻。** [夹具](../../../tests/fixtures/isa/completion_ports/selected_close_guard.js)
   同时使用捕获绑定、条件返回、两个活动迭代器及外层捕获。行为对照覆盖条件两臂、
   正常耗尽、内外层关闭和原异常身份。普通语句内的存值、实际可抛的守卫、
   被共享关闭路径或迭代步进借用的保存各有对照。
   [打印与行为回归](../../../tests/isa/completion_ports_test.py) ·
   [借用存值测试](../../../tests/unit/source/decision_guard_test.cc)。
3. **适用条件。** 守卫在已绑定的选择表达式路径，原始关闭边和存值都对应同一
   守卫，词法初始化证明成立，并且原始覆盖表及步进设置未借用该存值。
   独立恢复流校验还要求该边的原始异常有相应的排除证明。夹具通过完整导出
   与行为对照。真实记录还需核对关闭失败的外层派发。
4. **所有者。** 选择表达式绑定沿用既有路径遍历记录守卫，关闭计划继续拥有原始
   边和槽值关系。源码构建和树校验共用同一个存值视图。原始覆盖与步进表是识别
   借用的依据，避免按守卫重复扫描。复用既有图、选择路径和异常证明。
   [主线对照](../../../artifacts/decompile/main-selected-close-review/summary.log)。

## 2026-12-04 语句头部的可选链与成员自增/复合赋值分组

1. 动态全量复测 791,696 份已发布源码中唯一的真实 JS 语法错误在夸克
   `MenuVM.mjs`（`d0969/5292294`，方法 5292432）：语句头部出现未加括号的
   对象字面量可选调用 `{[...]: () => {...}}[$local2.type]?.();`，Node
   解析器按块语句报错 `Unexpected token ':'`。根因是语句级空值投影
   （`PrintNullishStatementValue` → `PrintNullishStatementResult` →
   `PrintNullish` → `PostfixSpine` / `OptionalValueCallee` / `NullishValue`）
   未向最左侧基表达式传递 `statement_start`；同机制下 `MemberMutationExpr`
   的后缀自增和复合赋值也未向 `target.base` 传递 `statement_start`。
2. 同因覆盖对象字面量与空对象字面量的可选调用/成员访问、点号前缀链、
   `OptionalContinuationSyntax` 语句级续接、O2 提升到独立语句头的 `for`
   初始化表达式、空值回退左臂以及 `MemberMutationExpr` 后缀自增/复合赋值。
   非语句头位置（变量初始化、赋值右值、`for` 头部、序列续接、`OptionalValueCallee`
   的 `StagedMemberReference` / `(0, ...)` 包装及前缀自增 `++{...}.p`）均不增加多余括号。
3. [CLI 回归](../../../tests/integration/optional_statement_head.mjs)与 O0/O2
   夹具在旧版复现 `SyntaxError`，候选通过 288 组 Node 行为对照，核对对象
   接收者 `this` 身份、空值短路、不可调用 `TypeError`、抛错顺序及值位置
   无多余括号；[打印单测](../../../tests/unit/source/grouping_print_test.cc)与
   [Node 差分](../../../tests/integration/grouping_print.mjs)补充覆盖
   `MemberMutationExpr` 后缀/复合/前缀/返回值四种位置。
4. [树打印器](../../../src/source/tree_printer.cc)仅沿已有栈动作结构与参数
   透传 `statement_start` 布尔标记，由现有 `ReadableGrouping` 负责括号判定，
   不新增图、遍历或分配。8 worker 整包对照见状态页。

## 2026-12-04 已关闭迭代器的异常快照

1. **共因。** `587809/getPhotoIncremental` 的六条原始抛出入口沿已关闭路径
   抵达外层 `catch`。其槽值在抛出前可用，关闭快照规划原来只从执行原生
   关闭动作的入口安排存值。两个独立源码夹具的 O0/O2 均在父版复现相同的
   无主异常槽表达式；O2 还发现私有关闭处理器的槽被预先分给正常结果存值，
   与关闭快照争用。
   [首次缺口](../../../artifacts/decompile/photo-access-orphan-qualified/orphan.trace) ·
   [夹具父版对照](../../../artifacts/decompile/photo-closed-throw-final-tests/fixture-baselines.log)。
2. **近邻。** 单次更新、分支合流后的更新、只保留旧值三种清理路径经 O0/O2
   独立编译。对照包含正常耗尽、提前退出、关闭 getter 与调用抛出、写入
   前后抛出和原异常对象身份。既有 `retained_cleanup` 的新鲜迭代入口反例仍
   拒绝。同一样本的 `587059` 还需要在嵌套分支中对齐存值语句，并核对关闭
   失败先到保留 `catch` 或先进入外层迭代器关闭的条件。
   [Ark 对照](../../../artifacts/decompile/photo-closed-throw-final-tests/ark-compare.log) ·
   [分支位置追踪](../../../artifacts/decompile/photo-closed-snapshot-branch-placement/272ae02431258c013201cd544e47e57b.trace) ·
   [后续派发探针](../../../artifacts/decompile/photo-closed-snapshot-target-owners/272ae02431258c013201cd544e47e57b.trace)。
3. **适用条件。** 完成端口已经证明原始边只转发抛出。沿途的槽值必须满足
   可用性和进入保留处理器时的定义检查。正常结果存值只认领已有区域角色
   证明对应普通 `catch` 的槽。树仍复核源点、目标和到达定义。新夹具经过
   完整导出及行为对照。真实记录已恢复部分方法。
4. **所有者。** `CompletionPorts` 的路径证书供关闭存值规划和异常重放
   共用。只有需要存值的入口保留边和协议的稀疏索引，沿用现有拓扑和
   快照求解。候选试验中全局省略单元守卫的存值使 `AIXFormatter` 回退。
   最终保留原守卫放置，整包恢复 13,965 份源码的逐字节一致。
   [候选回退](../../../artifacts/decompile/photo-closed-stage-parity/compare-modules.log) ·
   [最终对照](../../../artifacts/decompile/photo-closed-throw-final-parity/compare-modules.log)。

## 2026-12-04 模块守卫的等价异常槽值

1. **共因。** `587809/getPhotoIncremental` 的模块读取 857 与守卫 867
   共用异常处理目标。两个实际写入的异常槽分别读 Phi 74、75 与寄存器
   拷贝根 288、511。旧比较只剥离拷贝，无法识别 Phi 的等价证明。已验证的
   别名表分别把两组根归到 288、511。
   [样本追踪](../../../artifacts/decompile/photo-access-module-alias-candidate/order.trace)。
2. **近邻。** [定向用例](../../../tests/unit/source/phased_module_guards_test.cc)
   在三个支持的字节码配置中经过独立分支存值、Phi 与保护区中的再搬运。
   原有反例改写守卫的异常槽值，仍以 `kOrder` 拒绝。另有读与守卫的
   不同异常派发、条件对象访问、宽槽与 200/201 项变体。
3. **适用条件。** 读和守卫须通过现有的同处理器、正常延续、槽对应及异常
   搬运证明。对每组槽比较纯搬运原值及独立核验过的求值别名。同一 Phi
   的可变绑定或不同分支值须通过原别名证明。样本进入树阶段，定向用例
   经完整树构建、结构验证及打印。
4. **所有者。** `VerifyEvaluationAliases` 在比较前验证别名，异常槽比较
   与打印复用 `ResolveEvaluationOperand`。复用为常数成本，无新的图、
   索引或求解。实际记录的下游效果顺序和活跃性次数增加，整包对照的
   构图与求解次数一致。
   [样本对照](../../../artifacts/decompile/photo-access-tdz-parity/compare-272ae02431258c013201cd544e47e57b.log) ·
   [整包对照](../../../artifacts/decompile/photo-access-tdz-parity/compare-modules.log)。

## 2026-12-04 嵌套保护区出口与内层迭代器关闭后的迭代值

1. **共因。** `585769/PhotoAccessUtil.ets` 的 `587059/getPhotoAlbums` 先在完成
   端口入口失败。控制分析为同一保护区的两个正常出口分别给出内层保护区
   `TryId` 和真实控制边 `EdgeId`，完成端口却把两者都当成物理边。入口修复后，
   外层迭代值活跃状态又在内层迭代器的 `break` 关闭处丢失。前置节点已经
   成功读取外层元素，关闭后保留的实际延续仍在外层迭代体，且处于自然循环的
   回边范围之外。两处拒绝均复现于各自的原实现。
   [原始拒绝](../../../artifacts/decompile/photo-access-first/first-refusal.json) ·
   [迭代状态追踪](../../../artifacts/decompile/photo-access-iteration-close-detail/real.trace)。
2. **近邻。** 定向测试覆盖内外层 `try`、保留的普通清理、转发处理器、关闭失败
   的优先级、迭代值活跃出边和未发生取值的反例。另用 es2abc O0/O2 探查
   单个、连续和嵌套的内层关闭，以及后续 `break`、`return` 和 `throw`。
   18 个 O0 编译变体前后均完整，18 个 O2 编译变体先经过另外的拒绝。
   尚无独立编译夹具命中真实样本的两处失败。单次迭代作用域适用既有的专门
   覆盖校验，此处改动位于自然循环的出口检查。
   [CTest](../../../artifacts/decompile/photo-access-close-tests/ctest.log) ·
   [编译矩阵](../../../artifacts/decompile/photo-access-compiled-relays/matrix.log)。
3. **适用条件。** 内层汇总必须和当前输入重新导出的实际见证逐字段相等；
   真实边继续校验起止节点与边类型。迭代状态沿已经验证的实际延续传播，
   现有的成功取值、回边、提前退出和退出后的成员资格检查仍约束传播。
   相同迭代器的关闭终结其迭代状态，终结型内层关闭没有可传播的延续。
   目前真实记录仍在另一个方法的求值阶段拒绝，`getPhotoAlbums` 的验证
   达到方法规划通过及记录继续构建的阶段。
4. **所有者。** 完成端口使用异常控制重新给出的类型化出口，迭代值分析使用
   已验证的迭代器关闭控制投影及其延续边。各自沿用现有重放和状态求解，
   额外判断为常数成本。样本进入此前未执行的关闭和控制验证，下游次数随
   之增加。`modules.abc` 前后构图与求解次数一致、13,965 份源码逐字节一致。
   [样本对照](../../../artifacts/decompile/photo-access-close-parity/compare-272ae02431258c013201cd544e47e57b.log) ·
   [整包对照](../../../artifacts/decompile/photo-access-close-parity/compare-modules.log)。

## 2026-12-04 短路实参中的可选成员调用

1. **共因。** `540297/tasks.ets` 的 `540714/s244` 先取得 `execute`，
   再按可选调用的结果选择第二个实参。`toDataBean` 的读取已是内层守卫的
   谓词快照，原有的所有权索引却只认直接产生实参的守卫。外层前缀遇到这一
   读取时找不到内层所有者，按 `kPrefixEvent` 拒绝。API 12/24 O2 用例的
   `||` 和 `??` 复现同一问题。普通函数、无短路回退、把选择值先保存的 O2
   版本是已有的通过对照。
   [父版矩阵](../../../artifacts/decompile/samba-tasks-repro/matrix.log) ·
   [分支及用途追踪](../../../artifacts/decompile/samba-tasks-selection-detail/repro.trace)。
2. **近邻。** [行为对照](../../../tests/integration/short_circuit_reference_prefix.mjs)
   覆盖具名和计算成员、内部实参、两级回退、先求值后取得外层成员及保护区。
   getter 可以替换两层方法，测试区分 `0`、`false`、空字符串、空值和不可
   调用值，核对内外接收者、抛错位置、回退次数和 Promise 拒绝。O0 的保存与无
   回退用例也通过，原因是已消除的纯搬运不再被当成额外的被调函数用途。
3. **适用条件。** 内层调用须由其原始选择臂拥有，成员读取须已有谓词快照，且
   该守卫须验证原始的空值测试及准确的被调函数用途。先行、后续实参区间和异常
   派发检查继续生效。已消除的纯搬运保留原始位置证据，源码调用证明只统计真实
   观察。部分 O0 变体把所选值搬运到后续测试之前，仍缺这次搬运与保留边的
   绑定证明。[O0 搬运追踪](../../../artifacts/decompile/samba-o0-selection-detail/repro.trace)。
4. **共同机制。** [阶段谓词前缀索引](../../../src/source/phase_predicate_prefix.cc)
   复用已有选择臂、内联所有者和 `PhasedGuardedCallee`。已有条件前缀和已完成
   子选择的证明继续承担原始边、异常状态与执行次序，无需新图或索引。
   [守卫快照](../../../src/source/predicate_snapshots.cc)与其他消费者采用相同的
   `kElidedPure` 源码观察语义。

## 2026-12-04 条件实参前的已完成实参

1. **共因。** `421872/BottomBar.ets` 的 `425922/openFileDetail` 在
   `emit` 之前先读取比较的右操作数，再求值稍后的条件实参。原规划认出了比较
   是较早的实参，仍把右操作数放在后一个实参的条件前缀中。前缀的使用封闭检查
   发现同一读取被早先实参消费，按 `kScope` 拒绝发布。独立 O0/O2 的 async
   和 `try/catch` 用例复现相同事实，普通函数和调换实参顺序的对照原本通过。
   [父版矩阵](../../../artifacts/decompile/bottombar-repro/matrix.log) ·
   [实际记录追踪](../../../artifacts/decompile/bottombar-scope-trace/real.trace) ·
   [独立用例追踪](../../../artifacts/decompile/bottombar-scope-trace/repro.trace)。
2. **近邻。** [行为对照](../../../tests/integration/short_circuit_reference_prefix.mjs)
   覆盖具名和计算成员、前置比较的两个读取、嵌套算术、两个先行实参、后续条件的
   两个有副作用分支及普通调用。实参读取可替换成员或在任一时点抛错，校验原
   接收者、原成员对象、分支执行次数和 handler。把条件提前求值的反例产生了
   不同事件序列。
3. **适用条件。** 读取须通过已验证的唯一用途链接抵达同一调用中更早的实参。
   原始执行区间继续校验所有抛错边和实参间顺序，实参内部必须通过共同组合
   验证器的原始事件区间及确切 `UseId` 检查。多用途、接收者消费或未证明的
   异常状态继续由相应原有证明处理。
4. **共同机制。** [阶段选择规划](../../../src/source/phase_selection_operands.cc)
   复用 `EarlierArgumentRoot` 的用途链接及已验证实参的发布格式。
   [阶段组合复验](../../../src/source/phase_composition.cc)复用相同的表达式级
   事件方程，按普通或已守卫读取模式各自校验。规划沿用原控制边、可用性和用途索引。
   独立阶段写回和未证明的分支臂继续由原有的异常状态和作用域检查负责。

## 2026-12-04 可选成员调用前的异常状态

1. **共因。** `220631/NoContentGuidePage.mjs` 的方法 `223684` 在 PC 203
   查找 `getRectangleById`。保存状态的序列表达式包在成员读取外面。源码树
   原来先检查谓词的快照赋值，再登记序列与读取的对应关系。连续两次可选调用
   的 O2 夹具复现同一 `kSnapshot`。调整这两个校验的顺序后，打印层还需
   保留成员查找前的序列与调用前的另一串保存。
   [树校验追踪](../../../artifacts/decompile/no-content-flow-detail/traced.trace) ·
   [父版与原型对照](../../../artifacts/decompile/no-content-repro/matrix.log)。
2. **近邻。** [API 12/24 行为对照](../../../tests/integration/phased_optional_literal_projection.mjs)
   核对具名与计算成员、调用返回值的后续属性访问、两个连续快照及普通成员调用。
   getter、实参、调用和 handler 可分别抛出。测试同时核对接收者、查询次数和
   handler 看见的先前结果。[语法计划反例](../../../tests/unit/source/optional_statement_test.cc)
   覆盖守卫之后改写所存方法，以及无实际参数时不可移动的效果。
3. **适用条件。** 成员查找前的保存移入接收者的逗号表达式，仍先于接收者、键和
   属性读取。只有非空调用臂前缀可移入首个普通实参，仍晚于查找和空值检查，且早于
   原实参。调用须通过原始 Reference 对应检查，内部保存的被调函数不允许在前缀中
   被改写或被闭包观察。零实参继续使用已有的冗余保存证明。
4. **共同机制。** 树验证沿用 `TreeEdgeFlow::EmbeddedStages` 的原始异常复制与
   `staged_values`，让谓词快照读取已检查的对应关系。打印与表达式、语句投影共享
   [空值投影](../../../src/source/nullish_syntax.cc)和已有私有绑定索引，只将两个原始
   语法序列放入各自执行位置。没有增加图或求解。O2 常量实参的变体已通过快照
   校验，第二次调用仍可能因保存发生在守卫的两个标量测试之间而拒绝。
   [常量实参追踪](../../../artifacts/decompile/no-content-simple-trace/simple.log)。

## 2026-12-04 对象实参条件臂的独立副作用

1. **共因。** `160776/BleImageAnimation.mjs` 的方法 `165309` 在成员查找
   后构造两个条件字段。O2 将内层测试的两个相同结果合并，保留可能抛错的
   属性读取。单个结果表达式无法拥有该独立读取，推迟验证的构造候选却遮住了
   已有的线性条件臂证明。单字段、双字段、显式逗号表达式和捕获参数的 API
   12/24 O2 夹具复现同一调用引用拒绝。
   [父版夹具结果](../../../artifacts/decompile/bleimage-first/sdk-baseline.log) ·
   [候选发现追踪](../../../artifacts/decompile/bleimage-owners-trace/padding-one-24-2.log)。
2. **近邻。** [编译与行为测试](../../../tests/integration/short_circuit_reference_prefix.mjs)
   同时覆盖 O0/O2、计算成员、闭包和先求值对象再查找成员的对照。用 getter
   替换已查找的成员，并逐个注入异常，核对原接收者、两字段的分支顺序及每个
   可能抛错点的次数。纯回退对照不执行这次读取。带异常阶段的既有实参测试
   保留原验证，未在该路由增加新的分支序列准入。
3. **适用条件。** 同一原始入边至出边上的线性臂可提出序列。分支的入口证明须
   覆盖全部入边，每次有序效果须由同一序列恰好覆盖一次，结果须对应原有
   Phi 用途。单结果构造候选仍可继续走原验证。发布前仍须证明完整成员引用
   区间与对象定义的顺序，源码树独立核对原始控制和操作数。
4. **共同机制。** [选择发现](../../../src/source/logical_regions.cc)复用
   `SelectionArmCoverage` 的入口、效果归属和顺序检查，在序列证明成功后
   使用已有 `SelectionRegion::arm_effects`。验证和打印消费同一选择模型。
   未增加图、边索引或求解器。有独立分支、未证明槽写或额外入口的臂仍需
   相应的控制或存储证明。

## 2026-12-04 迭代器控制投影后的模块首写

1. **共因。** `355406/LanguageListsConstants` 的模块入口在 PC 811 写入
   槽 2。源码根序列包含投影节点 544，此节点对应原始阶段块 584。声明规划
   原先以投影编号查原始块，因而漏掉写入。普通迭代、提前退出、保护区内的
   迭代与连续迭代的 O0/O2 夹具均以同一首写检查失败。
   [原始追踪](../../../artifacts/decompile/markdown-next-module-flow/module.trace) ·
   [映射追踪](../../../artifacts/decompile/finally-module-probe/target.trace)。
2. **近邻。** [行为测试](../../../tests/integration/module_iterator_initialization.mjs)
   核对迭代结束、提前关闭、catch、重抛、第二个循环与后续赋值。各事件均可
   注入异常，同时观察导出槽在执行中的 TDZ。既有模块入口测试继续拒绝只在
   分支中首写的反例，也覆盖分支合流和纯分块之后的正常声明。
3. **适用条件。** 首写须位于投影控制的根序列，并由映射明确指向原始阶段
   块。后续写入继续要求首写已经完成。try 包装器、退出端口和迭代器协议端口
   均保留各自的执行归属。
4. **共同机制。** [首写规划](../../../src/source/family_tree.cc)读取
   `ExceptionControl::units` 中由异常控制规划持有的映射，使用与树构建相同
   的原始阶段身份。沿用已有控制计划和验证。普通 `try/finally` 夹具另有
   源码控制问题。其投影和原块编号一致，但重抛后的正常续接仍位于条件臂，
   根序列无法持有模块声明。该续接尚需在控制规划中证明。
   [普通 finally 控制追踪](../../../artifacts/decompile/finally-module-control/finally-exit-O2.trace)。

## 2026-12-04 赋值表达式的结果供词法写入使用

1. **共因。** `302785/markdown-it.cjs` 的方法 `306169` 在 PC 51
   把前一个赋值表达式的结果写入词法槽。求值规划已把赋值绑定到这个
   原始用途。树操作数校验在检查内层表达式后提前返回，最终词法写入校验
   因此找不到这个用途的证据。O0/O2 的具名成员、计算键、内层词法写入和
   条件右值都复现 `FamilyWriteError::kStore`。
   [真实方法追踪](../../../artifacts/decompile/pab-next-store-detail/lexical.trace) ·
   [父版测试](../../../artifacts/decompile/markdown-target-prototype/regression-baseline.log)。
2. **近邻。** [行为测试](../../../tests/integration/assignment_store_input.mjs)
   覆盖单独保存 RHS、三元与短路合流、两级词法槽、计算键转换和闭包在声明前
   逃逸。setter 抛出时外层槽仍处于 TDZ。若字节码另有独立 getter，
   生成源码保留 getter 及其独立结果。现有异常阶段、参数传入和 Phi 回归
   继续覆盖同一操作数入口。
3. **适用条件。** 已验证的赋值计划须拥有准确的消费用途，源码须在这个位置
   使用已检查的赋值表达式。闭合计划继续证明成功提交之后才发生消费、每个
   效果的顺序及异常边。词法写入方独立复核原操作数、词法槽身份及存储点。
4. **共同机制。** [树操作数校验](../../../src/source/tree_operands.cc)将
   已验证的赋值用途交给既有 `OriginalInputBuilder`，下游沿用原始用途索引。
   赋值语义继续由 [求值验证](../../../src/source/assignment_values.cc)
   与成员更新验证拥有。原型矩阵中的普通和带异常区的既有完整夹具保持完整。
   修改无需额外索引或构图。

## 2026-12-04 条件实参臂的异常状态

1. **共因。** `259481/PabServiceImpl` 的方法 `259888` 在成员查找之后
   才执行条件实参。原始 Phi 入边已有纯比较作为操作数，但规划因其输入运算
   带有 catch 保存而拆开表达式，导致条件选值无法覆盖完整实参。
   [父版追踪](../../../artifacts/decompile/pab-service/target.trace)中的
   操作 225 留在比较 226 之外，条件 222 未取得实参所有权。独立编译的
   函数调用与数值转换在 O0/O2 上复现了同一证明缺口。
   [基线失败](../../../artifacts/decompile/pab-service/regression-baseline.log)。
2. **近邻。** [行为测试](../../../tests/integration/phased_phi_argument_catch.mjs)
   覆盖 OR、AND、双臂三元、两次顺序调用、可抛的类型转换和循环回边。它逐个
   注入异常，验证 catch 观察到的值、被替换前查到的方法和原接收者。纯运算与
   catch 不观察保存值的变体原本即可输出。会在两次异常点之间改写 catch
   所见绑定的对照仍被拒绝。
3. **适用条件。** 有序子表达式和纯操作数必须同处原来无复制的执行区间，
   后者须已拥有唯一原始 Phi 用途。统一保存规划仍需为最终所有者证明相同
   异常派发和保存内容，并证明保存值在对应 Before 处可用。
4. **共同机制。** [阶段区间](../../../src/source/phase_corridor.cc)与
   [操作数森林](../../../src/source/phase_evaluation.cc)在规划与复验中使用
   同一关系。所有者选定后继续由
   [异常复制验证](../../../src/source/exception_copy_emission.cc)及源码流复验
   验证其保存位置与覆盖。沿用现有区间和复制数据。若纯操作数本身仍因额外
   catch 观察被保留为独立根，须先证明该值的观察及 Phi 归属。本轮的模块变量
   夹具还有这种情况，仍未发布。
   [变体追踪](../../../artifacts/decompile/pab-service/module-map-O2.trace)。

## 2026-12-04 捕获值参与构造的对象作为条件实参

1. **共因。** `3227210/h39` 的两臂事件已完整覆盖，但是已有构造区间以
   值生产者作为尾点。对象的 SSA 值由分配定义，后续属性定义与内层调用仍
   发生在该臂，最后才沿原 Phi 入边把对象交给调用者。捕获参数的 O0/O2
   编译夹具以相同的未内联成员引用拒绝链复现。
   [真实方法追踪](../../../artifacts/decompile/repo-order-after-ease-function/h39-dependencies.log)。
2. **近邻。** 成员读取与直接函数调用分别对照，两个对象的属性顺序不同，
   另有空值短路、算术和先前已保存的外层方法。无捕获的对应夹具原来可以
   完整输出。带模块读取守卫的独立编译夹具也通过了定向导出。
   [SDK 行为测试](../../../tests/integration/captured_literal_phi_arms.mjs)。
3. **适用条件。** 对象组的唯一外部用途须匹配构造臂原本的 Phi 输入和正常
   入边。字段、调用和分支的事件仍须在私有臂内完整、有序。复用内层已验
   成员实参时，构造臂必须包含其实际调用，且复验同一原始用途。测试比较
   属性次序、接收者、getter 替换外层方法、短路及每个实际事件的异常。
   现有构造装配和异常相关回归也在同批复查。
4. **共同机制。** [区间规划与复验](../../../src/source/logical_evaluation.cc)
   沿已有 `SelectionCorridors` 和对象组，将尾点延伸到原 Phi 边。验证阶段
   使用已有构造域和成员引用域，并保留精确的来源调用供整臂复用检查。
   只有包含构造臂回放及成员引用证明的方法需要该来源表。原始作用域、正常
   边、字段效果和独立的源码流检查继续参与发表。

## 2026-12-04 switch 之后的成员实参选值

1. **共因。** `2311283/y24` 和 `2700482/v96` 先在共享 case 入口
   触发 switch 回退。回退同时为后面的二路选值创建 switch 端口，导致选值分析
   无法把该分支连到仍保存着的成员引用。SDK O0/O2 的贯穿 case 加调用续接
   以同一引用拒绝链复现。
   [原始追踪](../../../artifacts/decompile/repo-order-after-ease-function/y24-trace.log)。
2. **近邻。** 测试包含一次和两次真正的 switch、独立续接中的条件表达式，
   以及通过嵌套调用消费的空值回退。原有 switch 默认路径和 case 贯穿通过
   同批回归。查找后实参 getter 重新定义该方法时，生成源码仍调用原来的
   方法，并保持接收者、异常传播和执行次数。
3. **适用条件。** 判别值的原始比较进入同一个匹配臂，末次未匹配边经私有
   线性续接抵达活跃 Phi。Phi 由一个已开始查找成员的实参求值使用，且此决策
   不拥有触发 switch 回退的冲突。O0 的 Phi 搬运块及 O2 的直接汇合边共享
   判定。多个不同 case 目标及已有的独立先求值路径继续使用原布局。
   [独立行为回归](../../../tests/integration/switch_suffix_reference.mjs)。
4. **共同机制。** [switch 规划](../../../src/source/switch_region.cc)借用现有
   SSA 用途、成员查找和支配关系，在原有线性走廊清点中保留所需属性。同一用途链
   的查询结果只派生一次。普通控制继续拥有选值，成员引用的求值区间和源码流
   独立验证原顺序。该控制提示覆盖唯一的普通求值用途，联合用途仍受现有联合
   选值证明约束。

## 2026-12-04 捕获参数默认值的私有对象构造

1. **共因。** 仓内第 20 个动态 ABC 的 `u52`、`i60` 和 `k60` 都在
   缺参臂分配对象、定义数据属性，再写入各自捕获槽。旧的共用
   [参数表达式验证](../../../src/source/parameter_expression.cc) 拒绝非空对象
   分配。SDK O0/O2 的单字段缓冲对象和嵌套对象夹具触发相同限制。
2. **近邻。** 未捕获的同类参数可以沿已有 arity marker 路径在函数体求值，
   保留已发布的拼写。带子方法的缓冲对象需要创建归属和捕获证明，
   独立夹具验证了原函数体路径。计算键和原型设置仍须各自的转换或描述符证明，
   当前保持原路由。
3. **适用条件。** 缓冲键和初始值由文件解码，属性为数据描述符。后续固定
   字符串自有定义的接收者是当前缺参臂中分配的同一对象。SSA 用途检查证明
   字段定义期间接收者保持私有。嵌套字段、多个捕获默认参数、遗漏参数、
   显式值、属性次序、异常和按调用独立的可变对象均有
   [O0/O2 源码行为](../../../tests/integration/captured_parameter_expressions.mjs)；
   [单测](../../../tests/unit/source/parameter_expression_test.cc) 覆盖对象提前
   逃逸、普通属性写入以及篡改归属证书。
4. **共同机制。** 参数表达式证明使用同一份原始 SSA 的块、值与用途，
   记录少量对象字段归属。家族读取已有的缓冲证据约束迁移，签名树和模块
   验证借用同一份不可变证明。语法复验和源码流通过现有属性动作分别
   检查原始定义顺序和调用者异常边。当前迁移路线覆盖普通函数的可证明
   参数前缀。带异常区域的参数路线与需要子方法/访问器的签名仍须独立验证。

## 2026-12-04 缓冲数组展开实参的资源分配

1. `1154867/l48` 的方法 `1160514` 在 PC 95 的调用被拒。原缓冲数组
   和私有索引定义按已有规则移到合流后，原来的成员、普通实参和展开实参
   仍按原顺序求值。区间复验把移动后的缓冲分配当成可观察事件，导致原求值
   区间出现间隙。独立 SDK 夹具定位到同一 `ArrayEvent` 条件。
   [首拒追踪](../../../artifacts/decompile/repo-order-after-ease-function/l48-probe/simple-trace.log)。
2. [基线编译矩阵](../../../artifacts/decompile/repo-order-after-ease-function/l48-probe/baseline.log)
   覆盖直接 getter、算术参数、参数或调用的空值回退。无常量缓冲的展开及
   不展开的对照原已完整。集成测试还覆盖展开后的参数和后续展开。
3. 原有 `BufferedArrayAllocationOnly` 要求已解析的内置缓冲数组构造只带资源
   分配效果。数组计划独立验明字面量描述符和私有写入。资源异常排除条款下，
   只将这个分配视为不占求值事件，效果顺序仍保留展开迭代、转换、getter
   和实际调用。API 17/24 O0/O2 的 1,800 组 Node 对照覆盖这些事件的异常
   和迭代时更换已读取方法的情况。[定向回归](../../../artifacts/decompile/repo-order-after-ease-function/l48-ctest.log)。
4. 数组移动与求值区间现在共用资源分配分类，引用域的构建和复验共用
   `ArrayEvent`。用同一个字面量计划和原效果区间，构图和求解策略维持原有路径。

## 2026-12-04 成员实参中的字面量逻辑左值

1. 仓内第 20 个动态 ABC 的 `1128366` 在方法 `1128732` 的 PC 79 拒绝。
   原生字节码先读成员，再构造含条件元素的数组，最后测试数组并在合流时保留
   原对象。字面量索引无法将纯测试与保留边归于同一次求值，令引用区间从
   后一个分支才开始，遗漏原成员读取。受同一义务影响的 `2828130` 一并恢复。
   [原始汇编和操作追踪](../../../artifacts/decompile/repo-order-after-ease-function/f59-1128732-uses.log)。
2. [SDK 变体](../../../artifacts/decompile/repo-order-after-ease-function/f59-probe/matrix.log)
   在 API 17/24 O0/O2 上覆盖数组、对象、嵌套字面量、两个独立条件元素以及
   `??`、`&&`、`||`。六种构造形状的 24 个编译结果在基线均触发相同的调用引用
   拒绝，修复后完整。直接实参、可为空的分支、提前构造和额外观察的 16 个
   对照仍走各自已支持的路径。
3. 纯测试集合、唯一原保留边和所有非内部观察须全部匹配。引用区间还须包含
   使用该对象的逻辑选择，并独立证明字面量的全部定义、成员捕获、接收者、
   效果顺序及异常。1,120 组 Node 对照覆盖对象身份、替换成员、字段求值和
   抛错的先后，以及正常跳过或触发回退。[回归日志](../../../artifacts/decompile/repo-order-after-ease-function/f59-ctest.log)。
4. `IndexObjectGroups` 借用现有规范化使用链和已核对的 `SelectionLogical`，
   复用写完分组后的临时游标登记候选。只在证明成立后保存原测试所属的分支，
   供已有 `ReferenceRouteIndex`、`Domain` 和独立验证使用，没有新增图或求解。
   由多个独立逻辑区域共同消费的值仍需完整的另一份观察证明；分相路线保持原有证明。

## 2026-12-04 成员引用区间保留条件值的联合观察

1. 仓内第 20 个动态 ABC 的 `t11` 记录 `902098`，方法 `905630`，
   在 PC 259 的成员调用报 `kOwnership > kLogicalJoin`。首轮引用构建使用
   条件值的两次测试和原保留边通过四段选择的区间证明，发布仅保留了局部
   表达式使用的联合观察。复验无法重建第 71 号操作的精确实参求值点；
   原有的接收者、顺序和支配证明没有丢失。
   [首拒与复验追踪](../../../artifacts/decompile/repo-order-after-ease-function/t11-905630-trace.log)。
2. SDK API 12/18/24 O0/O2 的嵌套成员调用、不同属性接收者和反向条件分支
   复现同一拒绝。提前计算参数、直接成员调用以及用 `||` 替代空值合流的对照
   在基线完整。[编译矩阵](../../../artifacts/decompile/repo-order-after-ease-function/t11-probe.log)。
3. 候选的选择已经由局部域或成员实参域发布，实际使用的保留边须与候选核对，
   才能保留原联合观察。后续仍从原值、边和测试点独立重建事实并验证实际
   接收者、效果区间、异常和唯一归属。独立 SDK 夹具使用 Node 对比非空、零、
   空值和缺对象，以及参数 getter 替换已读取的方法、类型转换和异常身份。
   [行为回归](../../../artifacts/decompile/repo-order-after-ease-function/t11-ctest.log)。
4. 首轮局部域、首轮引用域和后续引用域共用联合观察的发布逻辑。首轮直接使用
   原来已构建的选择索引、按值的候选索引和引用归属数据，不构建额外图、索引
   或数据流求解。分相调用仍走既有别名和异常验证，此次未扩大其准入。

## 2026-12-04 自然循环投影保留延后声明的捕获需求

1. [首拒追踪](../../../artifacts/decompile/repo-order-after-debugutils/EaseFunction-structure.log)
   显示 `EaseFunction.generateBezier` 在 PC 32 创建闭包时，闭包要引用的表被
   声明在后续分支的内层作用域。首次初始化和原有临时死区均已识别。
   普通控制恢复会传入声明与闭包创建的作用域需求，遇到回边转入自然循环
   投影时却丢了需求。按同一分支顺序编译的普通、反向和连锁提前退出夹具，
   在 API 18 O0/O2 基线复现相同的树结构拒绝。
2. [独立 SDK 夹具](../../../tests/integration/cross_block_capture_tdz.mjs)覆盖
   循环在声明前后、嵌套循环、在循环内创建闭包、提前返回或抛出。
   两个分支均继续和捕获前已初始化的版本本来就受支持。两个分支各有自己的
   闭包生命周期，且内层声明只能留在一侧时，普通布局仍可能把声明缩进过深。
   复现为 `cross-root-private`：仅在外层 true 分支的循环内发布闭包，
   在同一分支的提前返回之后初始化其局部变量。该组合仍停在树结构检查。
3. 循环投影保留原始块 ID，闭包创建和首次初始化仍是同一对事实。已有
   控制计划只在可独占的续接区域及另一支必定结束时选择这个作用域。
   Node 比较覆盖已发布闭包仍处于临时死区、初始化抛错、初始化后读写、
   循环推进与循环体抛错。[回归日志](../../../artifacts/decompile/repo-order-after-debugutils/EaseFunction-ctest.log)。
4. `FamilyTree` 继续提供捕获需求，普通和循环投影共用 `ControlBuilder` 的
   续接判定与原有投影，不新增控制图、重试或支配求解。发布的树仍独立核对
   控制归属、捕获可见性和激活次数。异常及前向标签路由的布局由各自原有
   证明维持，未纳入这次的普通自然循环验证。

## 2026-12-04 循环内完全终止的异常区域

1. [首拒追踪](../../../artifacts/decompile/repo-order-after-debugutils/PlayCacheDataReader-control.log)中，
   `PlayCacheDataReader.readDataSync` 的循环在 PC 210 开始推进，耗尽后到达
   PC 707。命中区间后的读文件路径进入 `try`，保护体和处理器均以返回结束。
   关闭协议的完成端口已经证明，控制发现仍将这个没有正常端口的包装当成
   第二个续接，导致 `ControlError::kLoopExits`。
2. [独立 SDK 夹具](../../../tests/integration/for_of_close_reentry.mjs)的保护体和 catch
   均返回。API 18 的 O0/O2 在基线复现同一拒绝。catch 处理后继续循环的近邻
   有正常端口，基线已支持。无迭代器的计数循环也走通。catch 改为抛出时，
   目前在更早的关闭证明处拒绝，独立于本次布局。
3. 现有退出归属允许一个循环接管所有普通来边都属于该循环的终止分支。
   无正常端口的 `try` 满足终止条件。存在正常端口、外部来路或不同所有者
   时，仍由原来的端口和入口检查阻止接管。
   480 组 SDK 原始和回编译字节码回放覆盖 SDK API 12/18、O0/O2、
   正常耗尽、跳过、关闭出错、处理器再抛出、获取和推进异常。
   回放解释 SDK 反汇编，未在 Ark VM 上执行。
4. [异常循环合成](../../../src/source/exception_loops.cc)消费已有的异常区域出口表，
   只给既有临时发现视图标注终止事实。保护体、处理器、发布图和关闭的原始
   完成方式继续独立检查。未增加图、复制或求解阶段。

## 2026-12-04 属性枚举中 catch 后继续循环

1. `MusicPreferenceManager.init`（`152600`）有两层属性枚举。内层循环体异常后
   记录日志并跳回原推进点。[首拒追踪](../../../artifacts/decompile/repo-order-after-debugutils/MusicPreferenceManager-for-in.log)
   显示普通边投影把 catch 注册为独立根，导致自然循环误判为多入口。
2. [SDK O0](../../../artifacts/decompile/repo-order-after-debugutils/MusicPreferenceManager-protected-baseline.log)
   与 [O2](../../../artifacts/decompile/repo-order-after-debugutils/MusicPreferenceManager-protected-o2-baseline.log)
   的独立嵌套 `for…in` 夹具同样在推进证明停下。单层循环外侧的普通 catch、闭包捕获、
   原型继承、枚举推进抛错以及 catch 自身抛错由[源码行为测试](../../../tests/integration/for_in_protected.mjs)核对。
3. 被选回边的每次执行仍须由循环头支配。来自循环体的异常处理路可以纳入。
   [图级反例](../../../tests/unit/source/loop_forest_test.cc)保留相同的普通边，
   让异常从循环外抵达同一 catch，再从 catch 进入循环体，仍会拒绝多入口。
   真实应用通过内部语义验证，未执行 Ark VM 差分。
4. [枚举证明](../../../src/source/for_in_plan.cc)用原 ValueProgram 已有的完整执行支配树
   同时检查获取顺序、推进和自然循环归属。[循环分析](../../../src/source/loop_forest.cc)
   仍只从现有普通边选回边，并验证去掉回边后无环。每次枚举证明少一次独立支配求解，
   去掉普通根的临时入度与列表，未新增图或求解。异常分派和最终源码覆盖仍独立复验。

## 2026-12-04 退出分支中的原生循环入口

1. [首拒追踪](../../../artifacts/decompile/repo-order-after-launcher/DebugUtils-traversal.log)
   显示 `DebugUtils` 方法 `14948239` 的 PC 178 获取仍在前一个普通循环的
   退出分支，后续原生循环的包装已落到外层续接。树构建先访问外层包装并找不到
   获取事件。两处即使调整访问顺序，也会因属于不同的激活而拒绝。
2. [独立 SDK 夹具](../../../tests/integration/loop_exit_nesting.mjs)中，普通循环
   的条件退出先取得可迭代对象，再提前退出或耗尽该对象。O0/O2 的两种变体
   在[旧引擎](../../../artifacts/decompile/repo-order-after-launcher/DebugUtils-baseline-ctest.log)
   命中同一放置拒绝。真正嵌套并回到外层回边的循环覆盖反例。
   已有多层迭代器用例另覆盖外层关闭前必须执行的内层获取。
3. [循环退出归属](../../../src/source/loop_exit_corridors.cc)在尝试吸收候选前缀时
   保留下一原生循环的获取入口。当前循环已有精确的耗尽边时沿用此边和原退出路径，
   内层获取仍可先于外层关闭。Node 对照核对跳过获取、迭代器方法接收者、耗尽、
   提前结束、关闭和各阶段的抛错。真样经内部投影与树语义校验，未执行 Ark VM 差分。
4. [协议投影](../../../src/source/protocol_topology.cc)从已验证的迭代器身份
   标记原始获取阶段。[循环出口布局](../../../src/source/loop_exit_corridors.cc)
   在现有边和归属表上使用该标记，独立树校验仍检查获取与循环共享激活，以及原始
   异常端口。沿用既有出口队列，标记不参与条件表达式规划。未增加图复制或独立求解。

## 2026-12-04 成员查找之前已求值的联合选择

1. [PLDEvent 首拒](../../../artifacts/decompile/repo-order-after-launcher/PLDEvent-logical.log)
   在 `reportPLDAudioVolumeZeroEvent` 的 PC 493 显示成员引用未恢复。前置分析把
   PC 186 已开始、在 PC 220 成员查找之前已汇合的选择也纳入了数组实参。
   [顺序探针](../../../artifacts/decompile/repo-order-after-launcher/PLDEvent-retain-prior.log)
   显示这阻断了确实属于实参的第一个后续联合选择。
2. [独立编译夹具](../../../artifacts/decompile/repo-order-after-launcher/pld-volume-variants-extended-baseline.log)
   在 O0/O2 的 2–4 个数组元素及对象字段上复现同一调用拒绝。预先求值和首次
   在成员查找之后求值的组合走同一个判断。带 try 的近邻还会在分相路径上拒绝
   一个内层调用，需独立追踪其前序事件。
3. [行为回归](../../../tests/integration/logical_reference_ownership.mjs)核对原 getter
   替换已读取的成员、查找时改变原值来源、保留接收者、空值短路、正常分支及各个
   求值位置的异常身份。当同一引用还需要核验 keep 边时，已在成员读取前可用、
   且拟议的保存点在读取后的 Phi 保留普通 SSA 来边赋值。单独的快照沿用原有证明。
4. [联合选择阶段](../../../src/source/logical_evaluation.cc)共用既有的值可用性和
   支配证明，后续普通调用区间仍核对每个实参、原接收者及各事件顺序。候选筛选
   不配置图副本或第二条源调用路径。

## 2026-12-04 异常范围交叠和迭代器关闭续接


1. [首个拒绝](../../../artifacts/decompile/delete-notification/layout.log)来自原表区域 4 与 5 的保护范围。
   交叠处区域 4 先匹配。区域 5 保留异常载荷，恢复寄存器和词法帧后
   [转发给区域 8](../../../artifacts/decompile/delete-notification/forwarding.log)。
   既有出函数清理路径只负责有效目的地为 caller 的情形。
   [裁剪探针](../../../artifacts/decompile/delete-notification/trim-entry.log)显示裁掉
   交叠后会暴露 PC 263 → 152 的正常循环回边。
2. [低层变体](../../../tests/unit/analysis/handler_extent_test.cc)覆盖三个动态
   profile、拆块和寄存器搬运。原始分派到 caller 时保留拒绝。
   [独立 SDK O0/O2 样本](../../../artifacts/decompile/delete-notification/new-fixtures-baseline.log)
   的无捕获嵌套提前返回完整。闭包捕获结合提前返回、标签跳出或用户 catch 时，
   这些精简样本停在更早的异常帧合并，尚未独立复现同一布局和关闭的组合。
3. 显式冲突后可在相同原始阶段上提出扩展范围。所有正常入口仍须合法，
   扩展范围内实际分派只能维持原匹配或直接到词法外层。
   [协议投影](../../../src/source/protocol_topology.cc)发布前要求原处理器已被同载荷、
   同外层目的地的转发证明消除。普通 try 无法使用这份候选。
   PC 409 的作用域退出由 [关闭事件分类](../../../src/source/close_completion.cc)
   使用原 Commit、词法环境和全入口完成关系独立核对，其他语言效果仍受覆盖检查。
4. [布局所有者](../../../src/analysis/exception_regions.cc)保留原 TryId 和原分派，
   关闭求解与协议投影复用同一份异常流、SSA、环境与关闭端口。
   [真样行为对照](../../../artifacts/decompile/delete-notification/forwarding-tail-node-trace.log)
   在 Node 核对正常耗尽、提前返回、闭包跨迭代保留、内外层关闭顺序、
   getter/call 抛错、原始返回值检查及两层同时抛错的优先级。
   这是生成源码和独立参考 JavaScript 的对照，Ark VM 差分仍未运行。

## 2026-12-04 实参选择链复验

1. [规划与复验探针](../../../artifacts/decompile/screenlock-vc/routes.log)显示，选择
   195、211、227 在规划时共享候选父表达式 186。发布后父语句保留在原控制区域，
   复验仍找到三个完整选择和 PC 580 的三个真实操作数，但漏掉后两个续接，
   误用单一线性区间检查第一个结果。
2. [独立编译矩阵](../../../artifacts/decompile/screenlock-vc/small.log)变更空值守卫和
   后续调用，对带两个、三个选择的实参在 O0/O2 复现旧拒绝并完整恢复。
   规模更大的[近邻](../../../artifacts/decompile/screenlock-vc/realistic.log)也通过该
   求值验证，随后暴露独立的成员引用义务，仍需保证后续可选读取和成员快照的时序。
3. 恢复续接需要两段选择均已发布、处于同一控制范围、前段的原始观察仍需跨过后段，
   且可由同一求值根消费。实际范围及顺序由 `Domain::Verify` 检查。
   [正反行为](../../../tests/integration/logical_reference_ownership.mjs)覆盖两到四个
   实参、提前观察的局部值、实参读取期间替换成员，以及失败后未执行的后续观察。
4. [原选择索引](../../../src/source/logical_evaluation.cc)拥有区间续接关系。
   复验借用已有的等执行区间查询和共同求值根索引，独立校验各选择和所有原事件。
   [整包与选区](status.md#启动器-screenlockvc--实参选择链复验2026-12-04)
   记录固定输出和阶段计数。

## 2026-12-04 异常范围外的循环回边

1. [关闭归属探针](../../../artifacts/decompile/screenlock-verify/body-ownership.log)
   在 PC 332 捕获首个 `kBodyRange`。入口、端口和私有状态已经通过。
   [逐指令证据](../../../artifacts/decompile/screenlock-verify/instructions.jsonl)显示，
   这条跳转位于异常表之外，跳回异常表内的 PC 60。普通循环体遍历已经包含两端，
   传输分析只从已经识别的退出边反向传播。
2. [独立 SDK O2 编译](../../../artifacts/decompile/screenlock-verify/linked-ctest-baseline.log)
   在先有多出口用户异常区域、后有 `for…of` 和内层链式 `while` 时复现拒绝。
   [底层夹具](../../../tests/unit/source/close_loop_body_test.cc)在相同义务处覆盖纯跳转、
   经过寄存器搬运的跳转和 200 至 800 指令的保护范围。其他可观察的程序事件、后继数量
   以及生命周期受既有独立义务约束。尚无异步迭代组合触发同一布局的复现。
3. 只有普通循环体已经覆盖、具有单一普通后继且没有可观察效果的事件，才可作为
   传输连接至已验证的受保护指令。将 `debugger` 放到同一范围外，仍拒绝且指出该事件。
   [Node 行为对照](../../../artifacts/decompile/screenlock-verify/linked-ctest.log)
   覆盖 O0/O2 的空循环、遍历后继、提前返回、异常及关闭顺序。
4. [循环体证明](../../../src/source/close_loop_body.cc)在同一次逆向传播中处理普通退出
   和返回已验证循环体的传输。现有关闭边界继续检查归属、异常分派和私有状态，
   后续 for-of 作用域及求值消费同一份普通区间。
   [整包与选区](status.md#启动器-screenlockverifyservice--异常范围外的循环回边2026-12-04)
   见阶段计数和逐字节验证。

## 2026-12-04 实参选择的合流

1. [原控制和边记录](../../../artifacts/decompile/scb-reference/control-trace.log)中，PC 3062
   的决定与外层节点同指工作块 132。两个原始入边 191、193 分别带入可选调用结果与
   回退模块读取。选择分析只接受自己持有续接语句的节点，遗漏完整的 Phi 值证明。
   [调用参考探针](../../../artifacts/decompile/scb-reference/next-proof.log)确认，
   同一证明一旦可用，原跨区域调用引用可消费该实参区间。
2. 可选调用、空值回退、短路条件、先求值的实参和闭包参数均可能参与同一证明。
   [SDK 编译变体](../../../artifacts/decompile/scb-reference/probe-inherited.log)在 O0/O2
   通过整文件恢复。在这些缩减变体中还没有独立复现相同的续接所有权布局，
   实际继承合流的端到端复现来自启动器记录。异常分相路径使用独立的选择证明，本次未验证。
3. [选择分析](../../../src/source/logical_regions.cc)只在控制计划验证的决定合流与
   值合流一致且所有原始 Phi 输入由两臂覆盖时提供完整值。原有不完整的可选调用子臂
   仍缺少一个入边，不能独立提供值。
   [行为对照](../../../tests/integration/logical_reference_ownership.mjs)分别检查成员先读
   和实参提前读，验证替换成员后的选取、接收者及抛错时机。
4. 控制计划拥有语句续接，选择分析消费 `SelectionDecisionJoin` 与原 Phi 入边清单，
   调用引用分析消费完整选择并继续检查原求值区间。不会为合流增设语句所有者。
   [整包与选区](status.md#启动器-scbscenepanelviewmodel--实参选择的合流2026-12-04)
   复核了既有源码、位置映射与阶段计数。

## 2026-12-04 迭代器关闭后的纯计算

1. 方法 4164771 的原始关闭推导到达工作 PC 592 的 Commit 分支，发现两个后继。
   单独将边界移到分支时，[私有状态探针](../../../artifacts/decompile/live-heads/notification-live-out.log)
   仍在该分支的 Before 看到关闭区间写入的值。写入是工作 PC 589 的布尔计算，
   输入来自原批处理标记。普通清理决定需要该计算及其结果。
2. [独立编译](../../../artifacts/decompile/live-heads/notification-fixture-transitions.log)
   用同步 finally、异步 finally 和 `typeof` 清理条件，在 O0/O2 共六个夹具上
   复现原续接拒绝，候选全部恢复。标签跳出变体进入下一项端口覆盖义务，仍拒绝。
   后续须核对标签路径逃出的原状态以及端口到实际词法作用域的对应关系。
3. [行为回归](../../../tests/integration/nested_iterator_break.mjs)覆盖耗尽与提前返回、
   原接收者和关闭顺序、关闭错误优先级、清理抛错、异步拒绝以及第二次清理的结果。
   [O0 指令证据](../../../artifacts/decompile/live-heads/notification-fixture-finally-O0-insns.jsonl)
   中提前返回的清理调用 PC 251 和恢复拒绝 PC 280 都分派至 344，随后经重抛及
   外层处理器抵达第二份调用 PC 466。O2 具有相同的分派关系。
   [对照模型](../../../tests/integration/completion_ports.mjs)按这一字节码行为建立预期。
   输入 JavaScript 的原生 finally 在 Node 上执行一次。该异常差异保留在恢复代码中。
   完整业务 ABC 当前仅通过内部语义复验。
4. [关闭入口分析](../../../src/source/close_entries.cc)沿用已有 BoundaryTransport
   判定，只在原循环外的普通续接切分计算或决定。关闭关系、端口、私有状态和作用域
   继续独立复验。未增加拓扑或求解入口。[整包及定位对照](status.md#启动器-notificationconfigmanager--迭代器关闭后的纯计算2026-12-04)
   显示新增阶段工作集中在原拒绝选区。

## 2026-12-04 回退实参中的访问器

1. 3941443 的方法 3944039 在 PC 121 拒绝恢复成员引用。实参回退分支创建带
   getter 的对象。首个失败是 LiteralArmIndex 把已投影的内部 home object 和安装
   基值视为外部观察。[旧探针](../../../artifacts/decompile/live-heads/media-real-detail.log)。
   3960303 及独立 O0/O2 的逻辑或样例复现相同拒绝。
2. 去掉可选属性读取或把数组换成标量，旧版仍拒绝。去掉访问器、直接传实参或换成
   已支持的空值合并及三元表达式时，旧版可恢复。只含访问器的对象没有数据字段计划，
   仍缺少把原对象成员投影连到 Phi 生产者的表示。含 try 的相邻夹具在安装归属接通后
   仍需要处理经拷贝传入的键和标记。[夹具对照](../../../artifacts/decompile/live-heads/media-card-fixture-results.log)。
3. [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)编译带
   getter、普通字段及嵌套数组的直接和可选逻辑或实参，覆盖真值分支跳过、属性描述符、
   调用前读取原方法、原接收者、运行序列及逐点异常注入。独立字面量夹具保留错误
   Phi 入边、外部观察和不同 catch 的拒绝检查。
4. [字面量事件视图](../../../src/source/literal_event_view.cc)从已经验证的对象成员
   归属接入原安装事件，和普通字段使用同一遍父链解析。
   [实参引用索引](../../../src/source/phased_object_operands.cc)直接读取该视图。
   构建和复验共用事件所有者，原图、异常端口和捕获证明仍按各自条件检查。
   [整包对照](../../../artifacts/decompile/repo-main-next/media-verified-compare.log)
   验证已发布源码和位置映射。扩大拷贝传递的实验引起既有输出变化，待以精确的
   实参需求约束确认适用条件和回归范围。

## 2026-12-03 实参内的共享常量

1. 3884261 的首拒在 `callBack`（3886984）PC 268。分支要保存整数 5 供后续
   两次语言读取，两个读取都属于同一个未安置的成员调用实参。先前归属修复能为
   路径和子选择证明原位执行，但实参重放仍会遇到独立常量赋值。
   [失败链和操作追踪](../../../artifacts/decompile/live-heads/card-investigation/findings.md)。
2. 同因会出现在共享整数供算术和调用共同消费的嵌套分支。使用 es2abc 独立编译
   的 try 变体在 O2 下复现原拒绝，修复后可运行。O0 的 try、async 和 O2 的不同
   常量及无外层条件变体继续通过。O2 的 await 变体仍缺少原成员读取的位置证明，
   [编译对照](../../../artifacts/decompile/live-heads/card-min-async-O2-typed-final/manifest.json)。
3. 恢复要求原定义是纯的语言立即值且实参读取的归属唯一。寄存器别名使用原定义。
   独立复验重新查询原始立即值并检查其源使用。将可抛出的属性读取标记成可重放
   常量仍拒绝。[复验测试](../../../tests/unit/source/phase_reference_test.cc)。
   [行为对照](../../../tests/integration/conditional_argument_arithmetic.mjs)覆盖重复读、
   动态 getter、替换已取出的成员、接收者、强制转换、分支跳过和原异常接手位置。
4. [常量候选](../../../src/source/phase_selection_operands.cc)复用现有实参归属和
   规范化操作数，为确实存在该事实的未解决调用收集原操作号。已有分相调度全部优先，
   [求值备选](../../../src/source/evaluation_plan.cc)在未变更的输入值图上重跑该方法
   的原分相求值。该重放需要同步更新根、Phi 归属、效果区间和异常暂存。现有
   已发布计划缺少覆盖这些依赖的增量更新入口。原值、可用性、迭代器证明仍共用，
   [源码构建和对照复验](../../../src/source/evaluation_liveness.cc)使用同一常量解释。
   全部旧源码和映射字节一致。构图次数差异见状态页的选区归因。

## 2026-12-03 嵌套实参的求值归属

1. 启动器 3884261 的方法 3886984 第一次公开拒绝在 PC 268。外层成员读取早于实参，
   实参内的条件选择需要先闭合一个已有的分支和一个新暴露的分支。原谓词收集把分支
   内的算术左操作数归到测试前。选择复验又拒绝了后来已证明的前序 getter，分支
   结果的前序操作随后仍留在语句序列中。[位置及归属探针](../../../artifacts/decompile/live-heads/card-investigation/findings.md)。
2. 原版在 try、async、不同整数值和连续内层调用四种独立编译夹具上拒绝外层成员
   引用，候选均完整恢复。普通路径和单个可选调用已通过旧版。共享整数值经过多个
   分支读的组合仍会暴露前述调用拒绝。该组合另需一次对已验证常量用途和异常状态
   的原位复验，当前样本继续拒绝。
3. [行为回归](../../../tests/integration/conditional_argument_arithmetic.mjs)使用不同
   优化级别和分支输入，覆盖原接收者、替换已经读取的成员、转换顺序、分支跳过、
   catch 和逐点注入异常。归属变更只在同一选择、原有前序操作均保留且新前序操作
   已证并仍无归属时接受。分支结果必须能追溯到已提交的选择及确切 Phi 入边。
   [整包对照](../../../artifacts/decompile/repo-main-next/card-final-compare.log)核对
   已发布源码及映射。
4. [谓词前序](../../../src/source/phase_predicate_prefix.cc)借用原支配证明。
   [选择复验](../../../src/source/phase_selection_operands.cc)保留原有证明行，仅在
   现有发现重放找到合法增量时一起发布。
   [表达式组合](../../../src/source/phase_composition.cc)在原入边验证 Phi 操作数区间，
   沿用效果顺序、接收者和异常复验。构建及复验共用归属判断，无新增图和求解入口。

## 2026-12-03 字面量字段中的谓词保存

1. `LiveHeadsUpVm` 3815293 的方法 3818080 和 `LiveStarterVm` 3825304 的方法
   3825945 都在私有数组存储证明处被拒。字面量字段分析把已证的谓词保存作为独立
   根处理。两例都在进入第一个字段前遇到这个根，无法闭合从数组分配到字段写入的区间。
   [原引擎探针](../../../artifacts/decompile/live-heads/field-probe.log)。
2. 同因可见于第一个元素或后续元素。条件的两条路径与后续字段须通过同一份原位存储
   检查。简单调用与在 await 后再读取结果的独立 O2 夹具都通过。对应 O0 夹具在旧版
   和候选上都止于内层成员的独立 callee 保存，另有待恢复的调用引用义务。
3. [编译及行为回归](../../../tests/integration/phased_retained_arrays.mjs)覆盖首位与
   中间的可选调用、有方法值、null 和 undefined、可选 getter 替换已读取的外层方法、
   原接收者、逐个效果注入异常，以及继承索引 setter。字段之外的独立异常状态仍由
   原走廊检查。区间和最终发布都通过，原源码及映射已做 8 worker 字节对照。
4. [字段分析](../../../src/source/literal_field_forest.cc)将已有求值计划的
   `kPredicateSnapshot` 接到其确切赋值操作数。构建和检查使用同一条归属规则。
   区间、catch 和后来读取保存值的独立检查保留原有证明。未增加图、索引或求解入口。

## 2026-12-03 字面量中的成员调用读取与实参选择

1. 仓内 3779897 的方法 3781306 在工作 PC 300 的私有数组上拒绝。
   求值复验等到 Phi 汇合却缺少已提交的选择。实际首拒来自分相实参分析，它只接纳
   尚未内联的成员读取。字面量证明已将该读取分配给内层调用的原 callee use。
2. 同因见于展开实参、普通数组元素、作为外层实参的数组和不同条件分支。
   较早的实参 getter 已在同一字面量内的确切实参位置，仍要核对其执行顺序和异常。
   如需分开的 Before 暂存、读取由另外的表达式所有或此前缀包含独立可观察操作，
   既有的独立边界和拒绝检查继续生效。
3. [编译对照](../../../tests/integration/phased_array_spread_selections.mjs)
   在旧版复现拒绝，对候选验证 O0/O2 及两类选择。验证 getter 与调用顺序、
   替换成员后的原接收者和函数身份、迭代、不可调用值及抛错位置。
   [整包对照](../../../artifacts/decompile/repo-main-next/live-published-compare.log)
   检查已发布文件及源码位置映射。
4. [分相实参证明](../../../src/source/phase_selection_operands.cc)共用既有
   `MemberReferenceInline` 与 `NestedLiteralUse`，借用已证明的精确成员和实参位置。
   独立复验仍检查路径、事件顺序及异常状态。已有内联成员不参与第二次发布。
   未新增图、索引或求解入口。

## 2026-12-03 字面量的异常出口与纯 Phi 分支结果

1. `FormModel` 3517120 的方法 3522538 在表达式复验中拒绝。原对象区间用一条
   已验证的抛错事件代表内部异常。它进入不会抛错的 Phi 分支结果时，字面量比较
   仍要求两端都有异常出口。普通表达式已经能用无拷贝走廊证明该转移。
2. try 内的 await 调用可以从数组或对象实参触发这个问题。O0、O2 的四个独立编译样例
   在旧版均以同一求值顺序错误拒绝。会抛错的目的位置及两个字面量之间继续核对各自的
   异常入口和快照；含暂存写入的路径仍走已有拒绝检查。
3. [行为回归](../../../tests/integration/literal_phi_catch.mjs)覆盖不同输入顺序及接收者，
   并在属性读取、调用、await 拒绝、结果读取和 handler 报告处注入异常。已有异常快照
   测试核对快照不同和处理器不同的分支。单独检查新发布的方法仍通过树验证。
4. [表达式异常检查](../../../src/source/phase_evaluation.cc)保留字面量的统一性判断，
   将已选的原始抛错事件交给同一个走廊证明。构建与复验都用这条规则。沿用原位置、
   调度、单入口与 catch 暂存检查，未增加构图或求解入口。整包的计数差异在选区可重放。

## 2026-12-03 带访问器的对象实参

1. 首拒是 `IconCloneBadgeModel` 3442304 的方法 3442683 在 PC 94 无法恢复
   原生调用引用。普通数据属性已记入对象区间，既有成员证明负责的 home object、
   函数创建和访问器安装却没有传给分相实参分析。旧实现把安装对对象的引用计作
   额外外部使用。即使忽略该使用，区间重放也必须覆盖安装事件。
2. 用 O0、O2 编译有 capture、数据字段及嵌套数组的访问器实参，两个版本在旧引擎
   均复现调用引用拒绝。直接返回和 await 调用共用证明。访问器对象额外逃逸的探针
   仍拒绝。只有访问器而没有常规数据定义的相邻夹具仍缺少可重放的字面量区间。
   先写数据属性、再安装访问器的探针在更早的成员投影阶段拒绝，另需核对该阶段。
3. [回归](../../../tests/integration/accessor_arguments.mjs)比较 getter、实参转换、调用、
   替换方法、属性顺序、原接收者和异常。实参可以在原方法查找后替换成员。执行仍调用
   最初取得的方法，且访问器只在受控读属性时运行。样本整包验证另见状态页。
4. [分相实参区间](../../../src/source/phased_object_operands.cc)复用已验证的成员归属及
   原字面量成员列。只把已证明的 base/home 用途识别为内部引用，逐个保留原成员操作。
   现有区间验证仍检查唯一实参、顺序、catch 和完整事件。没有新增图、求解或重试，
   成员归属扫描按该方法操作数线性增长。

## 2026-12-03 分相调用诊断与嵌套实参的按需存储

1. **首个义务。** 3210827 的 `queryRecentDock`（3212413）在操作前缀与异常走廊均已
   构建后，为 318 条操作预留 6,360 字节的调用路线诊断，余 3,423 字节。删去空诊断行
   后，实际首拒移动到为嵌套实参申请 2,544 字节，余 179 字节。换成实际嵌套实参与
   后继值所需的存储后，同一作用域内的共享支配树仍出现在效果证书的保留账务中。
   [原诊断账务](../../../artifacts/decompile/root-corridor-prefix-a50437c14-ledger/trace.log) ·
   [嵌套实参首拒](../../../artifacts/decompile/root-sparse-call-refusals-f38fa7a2b-next/trace.log)
2. **共用所有者。** [实参证明](../../../src/source/phase_selection_operands.cc)记录实际发生的
   首个拒绝，暂用位表去重，发布后用原操作号查找。后继值使用已经按消费者和 UseId 排序的
   实参确定边界，并与嵌套分支一起仅保留实际需要查询的行。派发、复制、执行位置和所有权
   复验沿用各自证明。[谓词前缀](../../../src/source/phase_predicate_prefix.cc)依据同一图、
   修订号和实际共享指针识别已经由外层作用域计费的支配树。外层作用域覆盖实参检查全寿命，
   因此前缀只保留它自己的存储额度。普通返回的效果证书继续按自身寿命计费。
3. **等价与反例。** [相位组合回归](../../../tests/unit/source/phase_composition_test.cc)覆盖嵌套
   表达式、拆块、外部效果、选择逃逸和异常暂存。旧版在稀疏诊断断言失败，候选在真实 `kScope`、
   `kLaterEvent` 反例上保留原诊断。谓词预算夹具核对实际匹配的支配树可借用、外来树不能
   抵扣，两种情况的前缀顺序及归属相同。另有三项 Node 源码行为对照。
   [旧诊断夹具](../../../artifacts/build/sparse-call-refusals-f38fa7a2b/baseline-routes.log) ·
   [固定回归](../../../artifacts/build/borrowed-eager-routes-f38fa7a2b/ctest.log)
4. **适用范围。** 适用于全部分相实参消费者，实参链与后继仍由原使用点、控制边及当前求值
   归属约束。记录诊断不能授权移动表达式。相同支配树的条件不成立时按证书保留容量计费。
   3212413 已通过分组并进入 `Inert`，首次拒绝移动到 `IndexReferences` 的全块坐标申请。
   [后续实样首拒](../../../artifacts/decompile/root-borrowed-eager-routes-f38fa7a2b-next/trace.log)

## 2026-12-03 分相走廊和有序前缀的保留索引

1. **首个义务。** 3210827 的 `queryRecentDock` 在有序谓词求解完成后，以 26,132 字节构建
   分相走廊。旧走廊按机器字长预分配所有异常站点，申请 318×16 字节的抛出索引时余
   2,216 字节。压缩走廊后，停在实参分析分配谓词归属反向表时。该归属已由前缀证明算出。
   [异常索引账务](../../../artifacts/decompile/root-effect-order-compact-d3536c92-corridor-v2/charge.log) ·
   [谓词归属首拒](../../../artifacts/decompile/root-corridor-rows-a50437c14-charge/trace.log)
2. **共用所有者。** [走廊分析](../../../src/source/phase_corridor.cc)按原块、操作和 use
   编号记录走廊及单一观察，直接查阅异常出口与 Phi bundle。只有含可执行暂存的原始抛出
   bundle 才登记，沿用 `StagedCopyCount` 的身份、for-of 所有权和已消费复制规则。普通和
   异常入口条件、边复制及 catch 派发分别复验。[谓词分析](../../../src/source/phase_predicate_prefix.cc)
   筛掉未通过的归属，排序后把原目的列移交实参检查。调用者仍分别核实原 use、可用性、
   派发和执行位置。实参使用链保留同一观察集合及迭代顺序，按原 UseId 存储。
3. **等价与反例。** [走廊和阶段回归](../../../tests/unit/source/exception_result_stages_test.cc)
   覆盖 3/200/201/400/800 块、顺序反转、闭环、正常复制、异常入口及不同 catch 派发。
   身份消费的复制不占执行暂存，两个相同空前缀继续核对真实派发。旧版紧额度拒绝，候选
   保持原走廊和效果坐标。[谓词回归](../../../tests/unit/source/phased_literal_test.cc)覆盖
   1/200/201/400/800 档、相邻效果屏障、不同派发与精确字节/工作额度，逐项对照保留归属、
   范围反查和独立标量结果。普通及异常流程的完整定向清单在构建产物内。
   [定向回归](../../../artifacts/build/corridor-prefix-a50437c14/ctest.log)
4. **适用范围。** 适用于通过原分相导入和复制验证的调用者，不依赖寄存器、PC 或某一
   分支形状。分相复验沿用相同的独立证明路径。走廊依赖当前求值位置和 Phi 复制，发生
   改写后仍需按对应输入复验。原路径分离本地暂存和正常结果暂存，未放宽。实样当前越过
   走廊和谓词归属，首次拒绝移动到建立调用路线诊断表。
   [后续首拒](../../../artifacts/decompile/root-corridor-prefix-a50437c14-next/trace.log)

## 2026-12-03 效果顺序的原边索引与遍历存储

1. **首个义务。** 仓内 3210827 的 `queryRecentDock` 在分相谓词求解中，已经取得原图
   的支配关系和求值归属。旧程序用机器字长保存块编号、散射游标、邻接源和深搜边序。
   实样有 637 块、750 边，收到 43,044 字节，分配第二列深搜工作区前只剩 1,054 字节。
   [实际预算记录](../../../artifacts/decompile/root-effect-order-charge-d3536c92/charge.log)
2. **共用所有者。** [效果顺序求解器](../../../src/source/effect_order.cc) 在同一次求解
   中用原边编号索引普通入边。正向 SCC、效果入口和反向必达共用该索引，直接从原图取
   边，异常出边继续由原控制及可用性处理。遍历以原块编号存栈、用出边序表示栈游标，
   两次深搜的标记列随后存 SCC 编号。SCC 完成后，原完成次序列换存按块序排列的成员，
   保留每个不一致汇合的原代表。每条边、块和操作的访问次数均有常数上界。
3. **等价与反例。** 既有 [分相夹具](../../../tests/unit/source/phased_literal_test.cc)
   用相同作用域、较小存储额度，在 1/200/201/400 档逐项比对两种效果查询的事实。
   旧求解器因紧额度拒绝，候选通过。原 cache key 复验继续区分不同执行归属和锚点。
   [普通流程夹具](../../../tests/unit/source/array_initialization_test.cc) 检查汇合的并行
   观察、无共同下一效果和未解决的循环，以及独立锚点查询的不同结果。调用者仍独立验证
   异常与闭包写入，序列结果不改变任何恢复条件。
   [定向测试](../../../artifacts/build/effect-order-compact-d3536c92/ctest.log)
4. **适用范围。** 普通和分相 ValueProgram 均调用 `BuildOrder`，包括只求显式锚点的
   路径。修复只依赖现有验证的块/边编号、出边度和原边分类。不同所有者或锚点的效果
   仍分别求解。同一不可变图跨不同投影的入边索引寿命和预算尚未合并，本轮继续用单次
   求解的索引，不增加方法级常驻存储。3212413 已完成该求解并继续到实参走廊的预算门。
   [候选预算及栈](../../../artifacts/decompile/root-effect-order-compact-d3536c92-next/trace.log)

## 2026-12-03 控制条件的赋值快照与效果边界

1. **首个义务。** f1102/63803 的选择已找到原入边及完整 Phi。普通求值的
   PC 111 比较被内联到 PC 139 的测试，新增快照把 PC 102 的第二次读取
   纳入该表达式。原始效果区间随后被模块读取、TDZ 检查和 getter 分隔。
   普通 Domain 与成员引用 Domain 都在同一原使用点拒绝这段错序区间。
   [真实首拒](../../../artifacts/decompile/external-f1102-toast-detail/default.log)
2. **共用所有者。** [快照调度](../../../src/source/predicate_snapshots.cc) 在原区间表
   标出造成冲突的拟议快照。沿确切内联使用链查原测试，含已有 normal corridor
   的跨块内联。恢复只传播到局部调度实际计入的边，这些边在同块按原定义先后
   建立，反向操作顺序访问已验证的消费者。已有恢复函数保留原定义及相应输入。
   余下条件、两臂、合流及调用由原独立复验承担。一次按失败触发的线性传播，
   不新增图、索引分配或求解。独立分相路径保留其阶段与异常义务，本轮未扩大。
3. **等价与反例。** [固定 SDK 夹具](../../../tests/integration/predicate_snapshot_order.mjs)
   覆盖直接与闭包参数、try/catch 以及第二次读取原本属于实参的反例。两档共
   960 项行为含接收者、动态 callee、重复读取、异常身份及相等性，不跨过
   原有 getter。无干扰的实参仍保留原赋值位置。SDK 12/24 的 32 份快照、
   导入及保序邻域结果随整包配对归档。较宽试验曾拆开 f1101 的一个本地
   postfix 表达式，收紧到控制条件归属后，该已发布源码和位置重新逐字节一致。
4. **适用范围。** 处理由新快照扩展导致的存量普通测试效果间隔冲突；复用
   原使用者、值域、位置及区间。普通非控制表达式、独立分相抛出与已证明的
   跨走廊候选保持原行为。分相形式若出现相同首义务，仍需以异常时序夹具
   验证其专属组合路径。 [配对及归因](../../../artifacts/decompile/external-f1102-toast-v2-checks/summary.json)

## 2026-12-03 嵌套选择中的布尔短路

1. **首个缺口。** f1091/40306 的 40749 在 PC174（操作 67）报
   `TreeFlowError::kPlacement`。外层选择的工作项进入操作 87 时，
   [表达式构造](../../../src/source/expression_forest.cc)已按没有 consequent
   的布尔选择生成组合来源 141 的逻辑表达式 67。旧工作表却按有 consequent
   的两臂选择解释它，要求条件表达式。相同布尔选择位于根时已有独立复验。
2. **共用所有者。** [TreeFlow](../../../src/source/tree_flow.cc) 的赋值根继续验证
   目标符号和分支来源，值根继续查原表达式。两者及所有嵌套任务都按当前
   SelectionRegion 分派。布尔形式核对测试与结果共用表达式、短路极性、右值
   生产者与暂存值，沿用 LogicalTruths 和 LogicalEdges 的条件、边复制及锚点
   检查。两臂形式继续核对条件、两臂来源及共享归属。两个前缀列表均核对
   prefix_parent、求值种类与表达式后压入同一工作表，避免递归覆盖已有待办。
   工作表仍按选择数分配，每项及其前缀各处理一次，无新增图、索引或求解。
3. **等价与反例。** [SDK 回归](../../../tests/integration/staged_initializer_selections.mjs)
   在真臂检查可选读取与 OR，在假臂检查 AND 和后续字段。O0/O2 覆盖真假、
   空值、假值原样保留、各 getter 异常和跳过路径，并比对属性描述符与访问顺序。
   [实际模块](../../../artifacts/decompile/f1089-ordered/oracle1091.mjs)分别调用
   builder 和更新回调，验证按钮缺省值、异常、重新读取与回调接收者。
4. **适用范围。** 仅覆盖已有选择分析和构造能表达的结果。尚未获得唯一前缀所有者、
   原始边或右值生产者的情况仍需相应上游证明。普通附加观察、错误运算符及
   分支边由原有独立校验约束。[整包与选区](../../../artifacts/decompile/f1089-ordered/compare1091.json)

## 2026-12-03 多出口 try 与原始关闭转移

1. **先失败的义务。** f1088/138971 的异步方法 139910 在普通封装中，
   关闭读取 952 无法把区域 4 的原节点 1240 归入循环体出口（`kBodyExit`）。
   多协议重放已证明节点 1069、后继 0 的原始 return 关闭入口。最先拒绝的
   普通 try 是区域 2，两个见证出口都无法经唯一正常后继直接走到该入口，
   导致端口查询在 `kCoverage` 提前停止。旧嵌套获取分支要求另一个迭代器，
   本例只有一个。独立编译的同步、异步 return 和异步 break 在 O0/O2 均遇同一门。
   [实际查找与复验](../../../artifacts/decompile/f1088-ordered/ports6-walk.log)
2. **共用证明。** [原始关闭分析](../../../src/source/close_completion.cc)按全部协议
   推导入口，调用 [VerifyCloseEntries](../../../src/source/close_entries.cc)核对原边、
   关闭读取、转移及其载荷。入口收集现在沿用该结果中的 return、break 或 continue
   启动组合。原返回保护区和嵌套获取仍可启动。原有路径命中必然已找到同样的
   受验入口，故删除只从两个见证出发的搜索。启动仅允许继续验证，关闭顺序、异常
   优先级、恢复、循环归属和普通 try 的出口放置仍须分别成立。
   [构建与复验](../../../src/source/completion_ports.cc)
3. **旧搜索测试的归属。** 后继序号及完成种类仍按原始入口逐项重放，
   篡改任一项均拒绝。原见证必须是实际非异常边，且区域、边和两个不同续接须与
   原单续接控制的失败完全相同。中间的分支、循环、恢复边、存储次序不再决定能否
   查询，仍由控制、端口转移与放置校验。删除旧搜索后没有沿环遍历的终止问题。
   真实寄存器改排、复制、拆块及 200/201/400/800 的预算验证仍在几何套件中。
   [原入口篡改和仅 throw 反例](../../../tests/unit/source/completion_ports_test.cc) ·
   [规模](../../../artifacts/decompile/f1088-ordered/ports6-suite-2.log)
4. **可复用范围。** [独立编译](../../../tests/integration/nested_iterator_break.mjs)
   把无关的多出口 try 与逐轮捕获的选择组合。仅有 throw 的对照在直接查询端口时
   仍拒绝，普通路径可独立完成；把该入口冒充 return 在原证据复验时即拒绝。
   未证明的环境续期仍单独拒绝，例如无外层绑定的捕获回调变体。未扩展隐式关闭
   或宿主语义。没有增加索引、图或求解入口，新增判断并入原收集循环，额外空间
   为常数。目标由两次路径查找、51 次入口二分降为零，原端口构建之后增加一次
   成功路径要求的独立复验。

## 2026-12-03 外层类自身绑定与嵌套静态初始化

1. **首个缺口。** f1088/98844 在 99210 PC474 报外层类读取未证。
   [登记入口](../../../src/source/class_family_inputs.h)此前遇到含静态调用的嵌套类就退出，
   即使它的初始化体只是常量字段，也无法排除其中写入外层绑定。旧版 SDK 捕获、
   兄弟类及跨层读取见证同样缺少这项登记。补齐后实际有 14 个所有者、11 次读取；
   此时[普通草稿](../../../src/source/class_self_tree.cc)向求值器传空调用表，
   丢失此前已验证的嵌套调用。分相路径和普通家族已经传递各自的调用表。
2. **相邻路径。** 字段函数可直接读取外层类，也可让闭包持有它。父类后续字段
   还可在子类安装完成后立即观察结果。普通成员已有封闭类绑定的交接，
   [字段完成](../../../src/source/class_tree.cc)现在按同一实际放置家族继承该绑定。
   [O0/O2 见证](../../../tests/integration/class_self_consumption.py)对照兄弟类、
   词法暂时性死区、跨层捕获、接收者身份，以及内层或外层抛出时的可见字段。
3. **适用条件。** [原创建计划](../../../src/source/creator_classes.cc)核对调用、接收者、
   方法及修订。[登记核验](../../../src/source/class_self_initialization.cc)把创建操作、
   所属类、静态角色和池解析目标与实际家族逐项匹配，保持原写入和捕获检查。
   具有独立证书且缺少统一家族编号的内层初始化体仍须另证。
   对类内名称赋值的闭包在原源码抛 TypeError，生成侧仍在初始化体家族完成时拒绝。
4. **共用与成本。** 仅外层证明需要登记时，叶初始化体提前走已有家族准备，
   放置和输出消耗同一份准备。新增登记按实际方法进入原有排序、作用域与写入校验，
   每个方法按原索引解析一次目标。普通求值借用现有调用表。
   [整包与单记录计数](../../../artifacts/decompile/f1088-ordered/static5-comparison.json)
   和[模块行为](../../../artifacts/decompile/f1088-ordered/static5-oracle.log)给出验证范围。

## 2026-12-03 普通成员调用中由下一次选择保留的结果

1. **共享义务。** f1088/78766 的方法 79003 先读成员，再展开可选调用
   与空值回退所得的迭代器。普通流把前一选择的谓词用途和保留边都认对了，
   但单独发布要求后一 Phi 已被接管，调用发现又要求前一选择已发布。
   旧的普通路线只收到分支 33，分支 20 缺席。字面量路线能见两者，
   但调用没有该路线所需的对象字段。SDK 的直接读取、复制和捕获都复现。
   [旧路线](../../../artifacts/decompile/f1088-ordered/trace-domain.log)
2. **变体。** 只用可选调用、只用空值回退及 O2 分相的 try 对照此前已经完整。
   计算键、前置参数、字段读取和把数组作为单个参数传递也需要保留原成员。
   换成直接参数回退时，近邻在更早的 `kPhiUse` 缺少已验的谓词和保留边，
   仍需补证。O0 的 try 夹具还遇到独立的求值顺序拒绝。
3. **准入。** 普通调用在局部发布之后，可以沿已证续接提议原保留边确实
   指向下一合并值的输入。独立快照和额外观察仍保留原归属。测试在实参中
   替换成员并逐点抛出，另把选择提前且再次观察，此时必须调用替换后的成员。
   [编译行为对照](../../../tests/integration/phased_array_spread_selections.mjs)
4. **归属与成本。** `ReferenceRouteIndex` 沿原父关系做路径压缩，按实际
   消费者归并。每个候选只多常数次既有表查询，没有按分支编号反向传播。
   `Domain` 仍验证保留、覆盖和事件顺序，发布后重建受验路线。原局部、
   字段、联合用途和线性路线继续使用各自的证明。既有成员筛选仍比较读取与
   分支编号，路线也要求现有选择顺序可用执行走廊连接。乱序的作用域续接
   若不能满足这些条件，仍需扩展原路线排序与执行先后证明。
   [实现](../../../src/source/logical_evaluation.cc)

## 2026-12-03 分相选择在保护体入口汇合

- 选择的原始汇合点可以是保护体入口。控制适配器借用已核对的 `TryControlRegion`
  判断实际入口是否等于图中的 Phi 汇合，仍由对应 wrapper 执行 try/catch。
  不允许把处理器、异常清理、try 退出或任意后续 phase 作为选择的汇合点。
- 只有求值已发布 `kLogicalValue` 且该 Phi 由同一个 branch 供应时，保护体
  入口才用于确认表达式的汇合。已有语句路由仍负责执行原分支及其 Phi 写入。
  `f1083/63680`、`f1075/488025` 和仓内 `1502694` 是语句路由的回归护栏。
- 异常拓扑按原保护体入口建立 wrapper。两处调用借用已有的 `ExceptionTreeInput`，
  用 wrapper 的 `TryId` 直接查询原 `ExceptionPlan::regions[TryId].body`，常数查询
  与嵌套深度无关。无新增拓扑、存储或求解。直接续接继续查询原 `PhaseControlUnit`。
  求值仍按原异常边和快照验证可抛操作位置。树执行区域继续独立核对原 Phi
  入边及 try 分界，局部 decision 前缀不跳过任何 wrapper。
- 同类 f1249 的嵌套选择依赖已有独立验证，本次不重建该依赖。API24 两档覆盖
  普通流、保护区同侧及跨入口、显式比较、不同选择使用、条件后续和嵌套处理器。
  把读取移入 try 会改变逃逸异常，独立测试保留此反例。try 退出和其他控制
  unit 不是本修复处理的等价路径。
  [证据和边界](../../../artifacts/decompile/f1081-ordered/handoff.md) ·
  [固定编译回归](../../../tests/integration/phased_try_entry_selection.mjs)

## 2026-12-03 捕获绑定位于嵌套引用的参数表达式内

1. **共享义务。** f1083/124678 的成员读取 53 必须先于捕获读取 57 和 TDZ
   守卫 59，调用 105 必须晚于剩余参数。原 checked 模式能覆盖前半区间，
   普通嵌套引用重放能覆盖后半。f1080/80838 的守卫曾是直接实参，因此通过
   了旧的模式选择。SDK O0/O2 的捕获值一旦改为在实参运算里使用，就能复现
   同一外层成员拒绝。[原图事件](../../../artifacts/decompile/external-next-edc5cc91/composition-trace.log)
2. **变体。** 相同捕获读取在强制转换、第二个可选链、嵌套方法、作为调用
   结果的接收者、先前额外读取外层成员等组合中可到达同一证明。当读取的是
   已初始化的模块值时，两档各十种近邻在旧版即完整。把最后的可选值送进
   普通值调用时，没有已封存的内部成员引用可复验，O0/O2 均保留原拒绝。
3. **准入。** 已证的守卫对必须有原参数用途。选择阶段从同一规范化值的
   已索引用途和已有引用参数归属筛出待恢复成员。保存的一个布尔值只选择
   现有复验模式，不能授权移动读取、重新取属性或改变 catch。测试在绑定
   初始化前调用逃逸闭包，在转换时替换外层方法，并核对调用接收者和异常。
4. **归属与成本。** 原始 guard 与使用的配对由 GuardedReads 提供，
   OperandSelections 借既有用途邻接，ReferenceArguments 提供参数归属；
   Composition 仍按原事件重放、独立校验。查询仅访问这些读取对应的活用途，
   无新增拓扑、索引分配或独立求解；f1083 所有新增已计费阶段均来自一个
   新发布记录。[固定行为用例](../../../tests/integration/checked_reference_root.mjs) ·
   [两档原始拒绝](../../../artifacts/decompile/external-next-edc5cc91/sdk-capture-composition.json) ·
   [实样与相邻包](../../../artifacts/decompile/external-next-edc5cc91/checked-fold/summary.json)

## 2026-12-04 对象的数据项和访问器

1. **共性。** `4440360/4440552` 和三类 SDK O0/O2 夹具都在同一对象的数据
   字段先于访问器安装时触发 `ClassDefinitionError::kFlow`。失败来自成员的闭合
   效果链。对象没有从数据定义前逃逸，常规属性写入也有独立字面量证据。
2. **等价场景与反例。** 字段可给出先前求出的值、临时空对象、独占的函数或带
   效果的 RHS。getter/setter 可与字段交错，字段可覆盖访问器。含 `try/catch`
   的数据项保留原异常对象、失败后的求值截断和原 handler。发布前观察对象或
   不属于字面量的干预效果仍拒绝。内层对象自身含字段写入时，两档仍因接收者
   不同而拒绝。要覆盖该场景，成员阶段还需复用字面量对内层对象的归属和结束事件。
3. **准入。** 数据定义必须以同一分配的值为接收者。进入该区间的 RHS 效果沿
   原链只有一个私有消费者。普通数据项保留在字面量计划中，描述符事件按已证
   安装位置合并；原先的键插入顺序和同键覆盖都要独立复验。访问器空种子可以
   省掉时优先按原具体事件顺序发布。源码校验继续检查效果、属性位置、子函数
   以及异常作用域。
4. **归属与成本。** 复用 `EffectOrder` 的已存前驱和分配对象的现有 copy-use
   遍历。对象成员证明只记录参与其区间的命名数据定义，字面量持有操作数，
   描述符事件持有键和属性顺序。只从现有成员站点追溯，一条跨越事件至多加入
   一次，无新拓扑或求解。沿用描述符顺序的规模回归，覆盖 200、201、400、800。
   [首拒同因夹具](../../../artifacts/decompile/bez-ordered/sdk-roundtrip.log) ·
   [原始失败指令](../../../artifacts/decompile/class-key-order/bez-4440552-insns.jsonl) ·
   [嵌套与异常](../../../artifacts/decompile/bez-ordered/combined-cases.log) ·
   [固定测试](../../../tests/integration/entry_object_accessors.mjs)。

## 2026-12-04 Ark 计算类键时序

1. **共性。** 启动器 `4385977/4386213` 与独立编译的动态继承加静态访问器夹具
   都因相同的继承和安装顺序被基线拒绝。V10 的普通 JS 表达在父构造器的
   `prototype` getter 可观察、或首个静态键为 `prototype` 且后继键抛出时与 Ark
   有差异。140 个场景中 Node 与 Ark 的轨迹有 24 个不同。
2. **等价场景与反例。** 现有 SDK 夹具以 O0/O2 覆盖静态与实例访问器、普通计算
   方法、单键与多键、动态继承和已验证脚本。双键 Ark 对照包含代理父类、无效
   继承、重复描述的不同 Symbol、读值与转换异常。一次转换同时供给一对 getter
   和 setter 时，仍因源码需要两次转换而拒绝。原有重排、旁路和提前观察键的
   证明反例继续由类初始化单测覆盖。
3. **准入。** 仅普通类的现有正常路径可选择 Ark 类键时序。整个键组已有单次
   使用、成功转换、创建前顺序和安装关系证明，且打印目的地允许 Ark 前端。
   pinned `ClassDefinition::Compile` 先保留继承操作数，再执行 `CompileComputedKeys`，
   随后的类创建检查继承并读取父原型。静态键冲突由成员安装处理。
   双键在 Ark Previewer 从原始 O0/O2 ABC 到两档重编产物共 560 组轨迹相符。
   phased 键的异常位置保留独立证明，当前这条输出路径没有消费它。
4. **归属与成本。** `ProveClassKeyEvaluations` 继续拥有键转换与安装的对应，
   `ClassKeyOperands` 在既有单字节位置列中记录语言目标。求值沿用效果区间，
   表达式和独立校验消费同一规则，打印器使用现有 Ark 制品标记。没有新增图、
   邻接表、路径求解或运行时反射依赖。
   [编译与单测](../../../tests/integration/class_key_placement.mjs) ·
   [Ark 行为对照](../../../artifacts/decompile/class-key-order/sdk-compare.log) ·
   [整包差异](../../../artifacts/decompile/class-key-order/launcher-compare.log)。

## 2026-12-03 计算类键的继承和安装顺序

- 外部 `f1080/101817` 的入口 102048 通过同一类键证明定位 `Symbol.species`
  的原始转换和相应 getter 安装。Ark 在计算键之前读取继承值，在全部键完成
  转换后检查父类并读取其 `prototype`。计算静态键为 `prototype` 时，异常发生
  在静态 getter 安装处。两个独立顺序均可观察，当前 V10 输出保持拒绝。
- `ClassKeyOperands` 仍拥有类键放置。继承和静态安装拒绝都有类型，可在同一个
  类中并存。共享转换的单条 getter/setter 安装在自身稳定键前提处停止，同组的
  其他定义继续检查。只在表达式实际拒绝时查询原有键证书并保留真实位置。复用
  类创建行的定义字节列，成功或保留前缀仍使用原额度和放置，不新建索引或拓扑。
- SDK O0/O2 的实例 getter、静态数值键、动态继承和静态未知键分别覆盖成功、
  独立拒绝及组合拒绝。Ark Previewer 两档各 135 项对照一致。JSC 可在键转换前
  读取父原型。Node 可因 `prototype` 键在父原型读取或后续键转换前抛出。
- 实验中先保存继承值和预转换键，再用纯类语法保留继承检查与禁用静态键的顺序。
  在可相信 `Reflect.ownKeys` 的前提下，私有单属性字面量可保留归一化的字符串
  或原 Symbol，Node 和 JSC 各 135 项与 Ark 对照一致。改用模板字符串、重造
  同描述 Symbol 或替换可变 Reflect 可检出差异。现有契约缺少可用于此处的稳定
  内建身份前提，普通源码未采用该实验。
  [原始指令、回执与行为对照](../../../artifacts/decompile/f1080-ordered/custom-promise-class-key-trace/handoff.md) ·
  [固定编译回归](../../../tests/integration/class_key_placement.mjs)

## 2026-12-03 已提交的嵌套引用与词法读取守卫

- `f1080/80838` 方法 81356 的原 PC 942 无法保留外层成员引用。正常化已
  证明每个嵌套实参的选择与原调用。原先较早的捕获组合可接纳 TAG 的读取及
  守卫，却缺少之后提交的嵌套引用；较晚的引用重放能覆盖第二实参的完整区间，
  却在第一实参的有效守卫前终止。
- 既有晚期重放在未满足引用确有规范守卫实参或接收者时，用同一组合器借
  已提交的嵌套引用并处理已配对捕获读取。普通组合根在该遍历中仍可保留。
  原输入观察、单独发生次序、handler 和异常保存义务均由同一回放验证。
  失败的候选撤销原先的临时归属，再使用原普通路径。无关守卫沿原普通路径。
- 使用既有根列表和重放记录，未被新树覆盖的旧标记保留。独立验证逐个确认
  重放属于提交的组合根，拒绝陈旧或重复标记。原选择仍要独立核验执行作用域。
  没有增加图、邻接表或原始 SSA。成功目标只替换已有的一次晚组合。
- 不带 try/await 的一、二、八段已有完整结果。独立的带捕获守卫和正常/
  异常合流的二、八段在 SDK O0/O2 共四项恢复，1,056 组观察包含外层 getter、
  逐次获取嵌套方法、中途异常和普通加法强制转换。八项已有完整样本的源码、
  双位置映射及构图/求解计数逐项一致，含两项无关 guard。
  [实样与 SDK 对照](../../../artifacts/decompile/f1080-ordered/checked-v3/summary.json) ·
  [原始指令独立对照](../../../artifacts/decompile/f1080-ordered/independent-raw-oracle-v1/oracle.cjs) ·
  [根归属复验](../../../tests/unit/source/guarded_call_test.cc)

## 2026-12-03 缓冲对象方法保留创建名称

- `f1079/112427` 的方法 112551 具有明确的空创建名。外层缓冲对象以另一个
  键安装同一个方法，原指令没有按属性键设置名称。API24 O0/O2 的同类
  夹具也把普通字符串键和空名 METHOD 分开编码，旧版拒绝打印方法简写。
- 现有对象打印从同一个 `PrepareNativeNames` 结果选择简写或方法值。后一种
  在新对象上用明确的创建名定义原种类的方法，取出刚定义的自有数据属性，
  再用原键安装。内部键通过一个无效果的计算表达式触发前端设置名称。
  这保留方法的 `name`、形参长度、接收者和构造语义，无环境调用、额外控制
  或图构造。访问器仍需自己的已有证明。
- 现有对象方法的直接 `super` 检查和家族的词法 home-object 对应治理
  直接和箭头后代的原对象依赖。需要它们的例子仍拒绝。独立 Node/Ark 对照
  显示换 home 会改变直接及后代 `super`，把方法改成普通函数会引入
  `.prototype` 和构造能力。归属验证仍由原家族、操作数及打印检查负责。
  已支持的字节码值调用由现有打印保留间接 `eval`。API24 两档的直接、
  间接样式都编码成现有 global read / 值调用，恢复仍输出 `(0, eval)`。
  pinned 前端的独立 `EcmaDirecteval` 路径没有被该打印规则接纳。
- 已验证空名、标识符、路径、`__proto__` 等七种创建名的同步、异步及
  生成器方法，列入与 Ark O0/O2 的行为对照。独立缓冲实例覆盖跨 receiver、
  同名对照、属性描述符和普通对象原型。需要动态键命名的编译例仍沿原门，
  当前恢复只使用已证的静态对象属性归属。
  [独立 SDK 及运行时对照](../../../artifacts/decompile/f1079-ordered/112551-method-name/runtime.json) ·
  [命名范围验证](../../../artifacts/decompile/f1079-ordered/112551-method-name/name-variants.json) ·
  [eval 证据](../../../artifacts/decompile/f1079-ordered/112551-method-name/eval-boundary.json) ·
  [实际方法行为](../../../artifacts/decompile/f1079-ordered/112551-method-name/real-method-runtime.json) ·
  [真实记录与夹具](../../../artifacts/decompile/f1079-ordered/112551-method-name/probe-2c2693ff/summary.json)

## 2026-12-03 分相调用实参中的词法绑定后置更新

- `f1079/112427` 的方法 117015 在原 PC 191 拒绝从先前属性读取建立
  成员调用引用。转换前词法读取、转换、数值增减及写回原绑定都存在，
  原求值计划却只允许普通流把它们合成一个后置更新。分相调用实参因此
  缺少可跨异常阶段验证的原表达式区间。
- 借现有数值对、别名读者和成功效果顺序找出同一词法绑定的唯一写回位置。
  已证无效果的 TDZ 守卫、死读取和寄存器复制可夹在实际事件之间。写回
  的原操作数位置放在既有 `OpEvaluation::consumer` 中，供后续查询常数
  时间使用，省去追踪原始 use list 或另建索引。
- `Composition` 独立核对转换输入与新值各自只有指定的规范读取，旧值只有
  写回之后的原生实参观察。贡献一个源级后置更新的原事件沿同一条正常、
  单入口、无复制效果的续段，原有效的异常点保持 handler 和保存状态。
  组成事件随原组合回放记录到既有覆盖位图。任意未被相同证明拥有的
  `kCellUpdate`、漏记写回和伪造写回操作数均由验证器拒绝。
- 同一证书涵盖 SDK O0/O2 的普通捕获、`try/catch`、async、可选接收者、
  已初始化守卫及另一条真实 TDZ 路径。两次观察旧值或在写回之前观察旧值、
  介入效果、不同异常派发以及需要独立保存的异常前状态仍须保留原计划。
  未证明可合并的事件不会放宽调用引用门槛。
  [定向实样与 SDK 对照](../../../artifacts/decompile/f1079-ordered/117015-sdk/compare-33bac-v7/summary.json) ·
  [分相引用测试](../../../tests/unit/source/phase_reference_test.cc)

## 2026-12-03 分相派生构造器的显式返回值

1. **共同原因。** 外部 f1079 的记录 112427、构造器 127042 在 PC227
   返回二选一的原 SSA 值。PC214 的已定义分支返回另一次构造的结果，
   另一分支在 PC218 检查接收者。旧分相证明把 return 的全部输入都当成
   接收者身份需求。SDK 的 O0/O2 显式参数返回在同一证明中被拒。
   普通 range 构造器另有 strict-undefined 的边域证明，已能输出普通显式返回。
2. **可触发范围。** 捕获的构造函数、调用结果和参数都可能带来相同返回协议。
   证明使用原 SSA 的纯寄存器传递，在 Phi、堆读取和 Catch 定义处停止。
   返回 Phi 按原入边分别验证。成功 super、同一地址或同一静态 opcode
   都不足以判定随后显式返回值的身份。
3. **可复用条件。** 受验原值域已排除 undefined，或严格比较的非 undefined
   边支配该原值使用，均可交给原生派生构造器的结果处理。超类再次抛出时
   不能取得 Commit 结果。未初始化接收者的分相返回仍由原先的拒绝边界
   保护。Ark 快速构造返回与 JSFunction::ConstructInternal 对原始 undefined
   的处理有差异，无法证明接收者或排除 undefined 的返回值继续拒绝。
4. **证明归属与代价。** 两条路径共用
   [严格比较和区间查询](../../../src/analysis/defined_return.h)。
   分相 [返回证明](../../../src/source/derived_result_domains.h) 借同一成员
   后续求值已用的完整相位 dominance；每个可达块的边序、源、目标和种类
   由 CheckPhases 逐项比对。临界边可约束自己的 Phi 输入。后代使用只有在
   该原边为支配子树的入口时才继承约束。只有遇到未解决的显式返回才建立
   一份线性入口边索引并排序该方法的 guard 区间，无额外图或 dominance
   求解。接收者 guard 的旧身份检查独立保留。
   原接收者传递方程里，去掉 Phi 和词法槽端点后只剩无异常、无副作用的
   寄存器复制。两类查询共用这项复制身份，词法槽和 Phi 仍由原所有者处理。
   [SDK 固定回归](../../../tests/integration/derived_phases.mjs)分别把严格比较
   改读另一个 SSA 值、反转条件、或改成无条件跳转。前两种在返回操作数处
   拒绝，第三种更早在原始控制来源处拒绝。循环即使复用同一寄存器，比较
   本轮值也不能授权返回前轮值。

## 2026-12-03 私有数组协议的原生语句语法

1. **共同原因。** 规范化已经证明数组协议，打印只能通过整条原生解构
   发布。真实回调和 SDK 循环、闭合绑定 nullish 调用用例各自把原协议
   摄入逗号或可选实参表达式，在同一 `ArrayPatternExpr` 打印处拒绝。
   先前的条件前缀修复只约束了更早的条件树消费者。
2. **等价与反例。** 循环入口、测试前、迭代尾，以及捕获调用的独立声明
   或赋值均依赖相同语句语法。多 pattern、标准 rest、作用域、catch 和
   挂起仍服从现有拥有者。零次循环的入口已经解构，迭代尾在零次路径
   不获取迭代器。固定回归检查两种条件、关闭的原异常优先级和可选调用
   的实际进入条件。保护区的 O0 捕获近邻仍先拒绝关闭续段。
3. **适用条件。** 只有类型化、已核实的 `ArrayPatternExpr` 才有这项
   语法边界，根或携带它的直接绑定写用同一分类。独立局部初始化及普通
   可选调用仍能投影。等价的寄存器、块、闭包和构造无需新匹配分支。
   未识别的恢复输入及计算成员的接收者仍需它们自己的证明。
4. **复用边界。** 条件树、LoopSyntax、NullishSyntax 借用同一个已有
   语法分类，在现有遍历查询一次自己的语句或求值根，不新增搜索、
   拓扑、索引和求解。`PlanArrayPatternSurfaces` 保有原协议各行为的
   完整表面证明。五包配对及 8 条归因核对回退减少、现有源码和位置。

[首拒、同构编译与 8 worker 验证](status.md#外部-f1068--循环和可选调用中的数组解构表面2026-12-03)

## 2026-12-03 类自身初始化器的延后捕获

1. **共同原因。** 类自身初始化器与成员同属原 creator，但原捕获绑定到
   父树构建之后才执行，父树的延后声明队列只有普通成员。真实路由表和
   独立工厂、数组夹具在 `VerifyDeferredCaptureTree` 拒绝。
2. **适用条件。** 来源是已封闭的初始化器家族、相同原创建现场及原存储，
   且父树拥有每个延后写入的真实声明。静态直接 RHS、同步或挂起闭包、
   字段里的容器构造或保留回调都复用这项条件。读取仍解析到可变绑定。
3. **语义反例。** 提前调用回调必须观察 TDZ，等待真实声明后读取同一个
   绑定。构造器抛出时保持原异常身份和原初始化停止位置。父树未满足
   声明、跨 ownership、不同版本的 CellId 或未验证 guard 仍走独立拒绝。
4. **归属与成本。** 共同 capture binder 在准备父声明时建立同现场输入
   的既有 `FileFamily.root_capture` 结果。父计划读取已有延后 store 列表，
   类作用域消费同一位置事实并独立重验绑定和父树声明。用现有绑定索引和
   graph revisions，按现有需求规模做常数个遍历，无新增索引、图或重算。

[入口门槛与等价证据](status.md#仓内动态-abc--formeditrouterservice2026-12-03)


## 2026-12-03 解构关闭的异常可见槽

关闭重放在实际异常退出核对改变的槽。保留正常续段的比较还可能发现同一
帐本中只在正常边需要的槽。所有正常差分继续用其实际续段活跃性确认，异常
退出只查询原有可改变的槽。两类共用现有位图和边关系。相同槽只要还可能在
异常退出改变，就仍由异常路径独立约束。错误快照、真实的重抛前写入、读到
不同正常续段值等反例仍拒绝。

[定位及回归证据](status.md#外部-f1068--数组解构的正常差分与异常活跃性2026-12-03)

## 2026-12-03 已发布字面量字段的求值根

1. **共同原因。** 已证明的 RHS 在原自有写入完成。它可以最先以独立
   语句根登记，再随完整对象成为 `kInitializer`。旧组合复验只查能作为
   调用实参的字面量间隔、特殊字段森林与其他既有专门计划，漏掉由 return
   或保存对象消费的普通字段。真实方法与独立 SDK 夹具命中同一首拒。
2. **适用条件。** 原现场是已验证 staged 字段，其 base 用点的准确分配
   有已发布普通对象记录。RHS 依旧以原字段为终点做原事件、实际用点及
   catch 检查。原值别名、重新布局、前后字段数量和外部消费语法不改变
   这些事实。
3. **等价与反例。** O0/O2 的异步 catch、不同的 callee/receiver、
   一至两个嵌套字段复用同一证明。外部观察和 setter 必须看到原先的
   单独写入。已有计算键、正常、同步 catch 和闭包候选在本矩阵的源码和
   阶段计数保持一致。跨不同 catch 的字段和不支持的数组/计算键仍依赖
   各自的发布条件，本次没有扩展它们的接纳范围。
4. **复用边界。** `LiteralPlan` 和对象投影的发布与复验拥有字段身份
   和全构造闭合性。组合和独立复验的共同根算法只借用原 base 与现有
   per-allocation 发布表，既不扩大参数原子的成员掩码，也不另建拓扑、
   索引或求解。构造与 RHS 的异常和求值顺序证明继续独立核验。

[真实与编译夹具、主线对照](status.md#仓内动态-abc--amsexecutors2026-12-03)

## 2026-12-03 保留数组的早期选择

早期索引写入的选择右值由完整构造域求值，或者在原处保存供后续发布
读取。末次真实定义可消费自己的右值，随数组一起发布。归属来自已验证
的消费位置、索引步骤及闭合区间。分支、块布局、索引写入数量和角色的
语法拼写都不构成额外条件。原未完成数组的提前观察或缺失提交仍拒绝，
最后定义前的 getter、强制转换和异常顺序必须按原方法保留。

[真实方法、变体、对照及规模](status.md#外部-f1066--数组完成前的选择值2026-12-03)

## 2026-12-03 已发布的嵌套引用前缀归属

1. **共同原因。** scoped prefix 可以在外层成员实参的控制臂内，同时已由
   内层成员引用的字面量字段消费。外层的普通祖先遗漏字段边，无法确认
   同一已发布所有者，尽管它的执行顺序及原 callee 用点均已证明。
2. **适用条件。** 外层选择区必须包含这条原前缀。已发布的内层调用必须
   与同一原分支在普通或字面量作用域索引中的准确 owner 一致。内层
   调用仍由其独立的引用与字面量验证接收者、事件和实际消费位置。外层
   不吸收这些原属内层的事件。
3. **等价与反例。** 一至三个具名字段的条件，形参、捕获、类方法，
   O0/O2 均复用同一判断。提前或重复读取 receiver、复用两次 getter
   已能由可观察轨迹区分，含独立逗号作用前缀的变体保留原拒绝。含异常
   保护、作用域更新的新版阶段组合仍需按其独立证明验证。
4. **归属与成本。** `ReferencePrefixIndex` 查询本次普通和字面量方案
   已建好的条目，构造与独立复验复用它。每条已有 scoped prefix 查
   询至多两个原分支的索引项。同一控制修订的现有选择所有者和使用关系
   保持不变。

[首个失败、定向和行为证据](status.md#仓内动态-abc--sliderbuttoncomponent2026-12-03)

## 2026-12-03 计算字段的最后定义与后续消费

私有构造的最后字段可早于下游表达式或多次对象读取。现有
`OwnDefinitionRoute` 使用原字段列表限定完成边界。对象根仍由分配事件
拥有，组合和复验在同一索引上检查字段间的全部执行与效果。跨块、字段数、
动态键或嵌套构造均复用同一机制。命名字段仍可沿用既有语句方案。

先读 getter 的原路径必须保留，后读 getter 不能移到字段前。动态键仍
从原计算字段的独立转换证明获得语法与顺序，右值抛错时不能调用转换。
原暂存对象 proof 继续拒绝最后定义前的可观察使用。未放宽跨域提前发布
或需要重新求值键才能表示的构造。

[编译变体、原始边界和 8 worker 对照](status.md#外部-f1062--计算字段的构造完成边界2026-12-03)

## 2026-12-03 迭代器关闭后的普通续段

1. **共同原因。** 原关闭入口沿 guard 绕行臂确定挂起完成，遇到关闭后的首个
   可观察操作即拒绝。真实方法和独立编译的外层 `finally` 都触发这一义务。
   续段必须保留为普通控制；其中的异常仍可能在原 ABC 进入编译器关闭 handler。
2. **适用条件。** 原完成关系核对每条保存完成的入口、出口、值和异常优先级。
   关闭落点的每条可达外部入边必须有同一协议的已验证关闭结果。借用原支配
   子树核对区域没有新进入点或同一协议的重获取和推进。每条异常弧另按原
   Catch-phi 入边验证 guard 为真。原分支的已知布尔事实只移除本分支的不可
   执行弧，未证明值和循环 Phi 保持保守。
3. **反例和未覆盖。** 临时 O0 副本让活跃迭代路径直接进入同一清理续段，仍拒绝。
   同一原 handler 的普通循环体抛出必须执行 close，并保留原异常对象。同步、
   异步方法、带值和无值返回，以及清理覆盖返回值在 Ark O0/O2 完成运行对照。
   含循环的清理、独立内层 catch 与外层 finally 的部分组合，仍有后续区域归属
   缺口。多个互不支配落点汇合、续段入口需要非空跨边 Phi 复制时同样没有验收。
4. **所有者和开销。** `CloseEntries` 借用原 SSA 的 guard、拷贝根和 Phi 输入索引，
   每方法按需在原后继上走一次可行边并缓存访问过的值结果。关闭完成分析借用已有
   先驱索引和支配区间，按落点排序并核对确切原始出边。现有 `CompletionPorts`
   对已关闭 Throw 走同一状态索引，独立复验兑现的异常结束点。前向控制借用原
   循环头和已经拥有的外层区域，投影继续使用现有控制完成字段和标签，不为续段
   另建图或求支配。标记只在原生关闭投影的临时入口索引携带，普通异常控制的
   单元尺寸和内存账本保持既有布局。
   源码恢复再核对原 Break 边、标签目标、实际 native close 后继和抛出目的地。

[真实顺序、行为及定向验证](status.md#仓内动态-abc--aodstarttask2026-12-03)

## 2026-12-03 派生类的私有安装和成功接收者

私有字段窗口的归属由原类创建、捕获的初始化器槽和字段名保留证明限定。
基类的早期原始调用证明和派生类的已提交接收者是不同的语义条件。
已有私有类签名容许向后续构造器传递待检查的槽，普通和分相恢复从同一
构造器投影校验种类、槽、成功接收者以及异常顺序。入口只借用已有原指令
和类创建位置，类与构造器各自核对本阶段的身份及顺序义务。

用 SDK O0/O2 验证独立编译的普通、重抛和 namespace 组合。失败的
`super` 不能观察到私有初始化或参数 getter，`super` 返回的替代接收者
必须获得私有字段，错误的原始调用接收者保留拒绝。旧派生构造器调用窗口
的实现限制仍保留，处理隔开的求值、控制和异常边须有可复用投影证明。

[原始位置、验证和开销](status.md#外部-f1060--派生构造器的私有字段安装2026-12-03)

## 2026-12-02 关闭转发中的 catch 状态与迭代体边界

1. **共同原因。** 在 `w40` 和 SDK 分支写入后重抛的独立夹具中，私有
   清理处理器能透明转发异常，但语言可见 catch 仍观察到每条原始抛出边
   的保存值。flat 的 `CloseCompletionSummary.entries` 已证明 pending
   throw 的优先级和目的地。原转发索引只向 qualified ports 询问该事实。
   私有 catch 自己是否有变化的 phi 不能决定最终 catch 的读值需求。
2. **其他出现位置。** 同步与异步方法、O0 与 O2 的四个 `split_write`
   变体都从同一证明恢复。独立普通 try 的投影出口可落在自然循环外，
   原来的循环工作列表会在到达实际绑定之前截断。用原始目标查当前协议
   的已证体内成员后，仍沿拓扑中的现有边传播，保留此前的 advance 检查。
3. **适用条件与反例。** 两种图修订必须都匹配。flat 入口需要已验证的
   throw 目的地和有变化输入的可见 catch。原始 `CompletionEdge` 的
   `source` 与 `successor` 取自构造分相图的同一 `ExceptionNode`
   邻接。仅原异常弧指向的 catch 输入才与 `ExceptionPlan` 中
   `RaiseTransfer` 的目标所有者对应；正常边不能触发该标记。SDK 反例
   在清理中改写变量，或让 iterator.return 与待处理异常同时失败，分别
   观察状态写与原始异常身份。`cross_write-sync-O0` 在独立 qualified
   路径上遇到重叠的私有区域，仍在原位置拒绝；捕获词法环境的变体仍须
   满足独立的环境续代条件。
4. **分析归属与开销。** 封印和拓扑复验共用 `IndexCloseCatchStorage`，
   后者直接借用原始后继数组，无须重扫分相图边或建立逆索引。flat
   逐入口查询外层 catch 并排序所需私有 catch；按已进区域查询该集合。
   对 B 个块、E 个已验入口、R 个区域与 K 个匹配/候选 catch 节点，
   时间上界为 O(B + (E + R + K) log(K + 1))，额外存储 O(K)。
   qualified 继续独立沿端口关系回传需求，循环绑定继续使用现有工作列表。
   [配对与独立拒绝](../../../artifacts/decompile/f1056-ordered/final-59970077/comparison.json) ·
   [原始路径](../../../artifacts/decompile/f1056-ordered/relations.log)

## 2026-12-02 前缀和调用续段的原生事件归属

短路选择的接收者与方法读取可位于已证明的前缀，调用则在续段执行。
对跨前缀的根，原始选臂边和支配子树限定其全部事件的范围，操作归属树
证明续段每个事件都由同一根执行。其他根的事件仍有自己的求值位置。
两棵树及原生事件均由 `SelectionArmCoverage` 复用，调用选臂闭合和独立
求值复验使用相同查询。对数次成员调用、字面量接收者、不同寄存器与逆序
块布局均沿用该证明。

[真实选臂、编译变体、兄弟写入反例与规模证据](status.md#外部-f1054--短路选臂内的成员调用续段2026-12-02)

## 2026-12-02 成员更新与条件实参的引用区间

成员调用的参数可以同时包含成员更新及条件选择。普通流将已验证的原 Set
与前置或后置更新结果的实际使用先交给选择规划；调用目标只在已证的直线
执行区间中由成员更新移动。跨选择的调用引用使用原有条件区间和独立顺序
复验。适用条件来自属性引用、使用者及真实效果顺序。选择的参数位置、
具体寄存器和真假臂的表达式均不决定录取。先执行更新再读取调用目标时，
仍须保留这个可观察的读取顺序。

[首个失败、编译等价式、反例及构图计数](status.md#外部-f1053--成员更新与条件实参2026-12-02)

## 2026-12-02 已拥有全部操作数的原生字段

键的 getter 和选中右值可能已经归给同一字段，原操作区间和异常调度也已核对，
而其外层对象仍缺少原生定义投影。字段合成现将未发布的分配送交既有整对象
复验，即使本轮的新增内联边数为零。原界限适用于已完成的字段，分支、捕获区、
字段数与寄存器布局不参与选择。所提交的仍是分配至末字段的完整区间。
键转换的实际执行阶段由 Ark 字面量契约保留；RHS 抛错时转换不得发生。
[等价输入、异常反例和相邻文件对照](status.md#外部动态语料--f1052-计算字段的完整实参区间2026-12-02)

## 2026-12-02 捕获的类环境与私有实参

- 原构造器前缀的原始加载与调用坐标保留原投影检查，类环境资格来自同一物理
  词法分析。额外局部帧、拷贝、别名或多个闭包创建点复用同一事实。仍未覆盖
  把隐藏初始化器本身复制过多条路径，以及构造器入口的分相合并。
- 记录级私有字段窗口仍由实际安装及类投影绑定。子模板的私有观察按每个实际
  创建边的原始环境祖先重绑定。范围外的同号槽保留未证明，普通与分相输入都
  复验实际私有字段的所有者。类成员和词法后代共用已绑定字段的打印验证。
- 普通与选值分相实参共享同一私有观察资格，写入和定义仍属其独立路径。
  复用原走廊、效果记录、异常口和借用的支配关系。旧首选求值计划保持原样。
  创建、调用或异常处理改变的独立语义约束继续分开验证。

## 2026-12-02 普通选择构造臂内的操作数区间

有完整入边和效果覆盖的构造臂，可以经多个已验证选值再提供原始 Phi 输入。
按原始入边和输出在已有单入口和单后继走廊内串接已拥有的局部选择，调用同一
求值区间证明。已有私有字面量定义与没有字段的普通参数共享该证明。作用域或
输入归属无法重建时保留原失败。发布的臂标记让结果验证重放一次完整区间，
再逐项检查事件顺序、接收者和原始语义身份。

数组初始化已证明必须直接求值的元素，可包含相邻或分块的多个条件值。中间
求值可以属于两者共同的原始 Phi 输入，沿原唯一观察从暂存值查询现有的求值
根。多用、不同 Phi 输入、以及没有该使用路径的外部效果保持各自义务。数组
所有者照常核对实际输入和原始效果时间线。

[等价变体及未完成项](status.md#仓内动态语料--同一选择臂的有序操作数2026-12-02)

## 2026-12-02 前向循环中的闭合作用域

普通循环采用前向布局时，控制分析使用已有作用域规划保留有活跃 Phi 的局部
值区域。按当前循环投影入口与转移端口求支配和后支配；用原始合流点约束候选，
验证区域边界和每条原始边的归属。局部控制与值的原始边、执行顺序及引用义务
分别核对。闭合选择可以位于当前循环或相邻循环，带绕开的出口、进入其他作用
域的转移及不可证明的边仍由原控制和选值检查处理。未发生普通前向回退的路径
沿用原控制规划。没有固定寄存器、操作序列或选择数量条件。

[等价变体、反例及整文件对照](status.md#仓内动态语料--前向循环内的局部选值2026-12-02)


## 2026-12-02 短路谓词链中的延迟声明作用域

进入条件求值路径时，若控制分析已证明链上有词法初始化，源码树会给谓词链和末端的私有分支建立语句作用域。两个槽即使来自同一原始环境，其延迟声明也可以分别位于外层循环和条件内。控制计划发布已汇总的声明事实，CellLifetimes 用它划分作用域；共享分支仍能从第一个谓词直接进入，不能借用条件内绑定。保留原有分配次数、循环续接、全部访问与捕获的包围关系，以及 TreeFlow 对实际声明位置的独立检查。[失败证据、反例与八 worker 对照](status.md#外部动态语料--短路谓词链中的延迟声明2026-12-02)

## 2026-12-02 分相合流分支内的已验证私有字面量

同一个引用区间可以包含另一个完整调用，完整调用的实参还可以是已验证的
私有字面量。分支发现沿字面量的已证内联使用追踪归属，字段继续使用原定义。
普通合成和受保护读取在验证后的 Phi 输入发生变化时重放原候选发现及复验。
调用引用、单次执行、私有对象定义和异常边仍使用各自的证明。无额外图结构
或专用求解。普通流上同诊断的派生捕获仍有单独缺口。
[等价变体、反例及整文件对照](status.md#仓内动态语料--已投影字面量位于合流分支2026-12-02)

## 2026-12-02 普通流引用中的复制属性字段

已证明的私有对象字段可以参与同一个成员调用实参域，包含复制属性字段。
把该字段按真实 CopyDataProperties 事件交给既有区间求解与独立复验，
保留接收者、每个字段操作、唯一实参使用、输入顺序与异常。沿用现有字面量
定义索引和引用域，无新布局条件。设置原型仍有自己的操作类别。
[等价变体、反例及整文件对照](status.md#仓内动态语料--成员调用实参中的对象展开2026-12-02)

## 2026-12-02 作为实参的选择中，嵌套 Phi 输入的执行归属

完整的选择值可以经过纯运算进入另一个选择的测试，或沿原始 Phi 输入进入
它的某一个分支。谓词前缀索引读取已有实参引用需求和原始输入边。需要前缀
时，纯运算仍须通过现有的唯一归属求解。已有确切输入边时，外层选择必须
需要成员引用证明，且作为 Phi 输入的尾运算没有自己的效果或异常边界。
使用的边、合流值和使用角色均须一致。有独立效果的尾运算仍走原执行归属，
包括已组合的嵌套调用。

复用现有前缀索引的临时存储、引用需求和边归属。分相实参的独立复验仍核对
每次原始读取、效果及异常调度。严格比较、逻辑与或、条件运算和可选访问用
同一条规则。会执行转换的比较仍经过既有效果顺序校验。O0 中某些直接返回
属性值的合流分支仍缺少尾边归属证明。
[等价变体、反例及整文件对照](status.md#仓内动态语料--作为实参的嵌套-phi-输入2026-12-02)

## 2026-12-02 谓词测试与合流转发共用同一个值

完成的选择可以同时提供一个后续测试和原值转发。复用原始 SSA 使用链和该
区域已有的正常边复制索引，对照实际测试及其直接合流输入。准确的输入使用
和完整计数阻止额外出口、异常端口或其他观察跟随候选。后续求值与源码复验
独立检查共享值在各次观察处可用，以及原始接收者、异常和效果。新规则仅用于
缺失成员 Reference 的实参证明，共用已有选择发现遍历。
[等价变体、反例及整文件对照](status.md#仓内动态语料--谓词共享结果的合流输入2026-12-02)

## 2026-12-02 短路决策中的循环绑定声明

异常投影从环境更新证书的原始初始化站点定位真实词法写入。控制计划沿已有
续接树查询线性或区域前缀，在现有终止证明确认该续接只经末谓词进入且两侧均
突然完成时，将私有续接纳入声明所在的语句作用域。树复验仍检查每条原始边、
词法作用域、初始化和异常提交时点。声明、寄存器搬运和条件值选择仍各自保留
原有归属。公用邻接、后支配和终止分析各只有同一所有者，追加查询随已有遍历完成。

有公共正常汇合的用例仍由原控制计划处理。声明位于嵌套路径、并需在其边界
之外可见时，还需要能够表达该续接上的词法寿命。
[真实记录、等价变体及反例](status.md#仓内动态语料--短路决策中的循环绑定声明2026-12-02)

## 2026-12-02 合成字面量字段前缀上的异常保存

分阶段表达式已证明某些活跃根由字面量字段前缀消费。若保存留在外围语句之前，
较早的读取可以抛错并跳过字段，使保存执行次数不同。合成字面量已有的前缀
保存条件现在读取同一个 LiteralFieldPrefix 所有权，且仍要求实际子树属于
已证明的合成表达式。字段自身的抛错提交与前缀使用不共用执行时点。

复用现有字段索引、表达式子树访问及保存计划，按已有现场做常数查询，无新增
图或单独求解。下游继续独立核对确切来源、可达路径、处理器、私有槽、保存值和
前缀/入口执行次数。普通和嵌套对象、数组、条件字段、字段顺序变化、嵌套
catch/finally 通过独立编译及运行；作用域改变后需要重新取得既有的合成证据。
同一表达式中可观察地改变 catch 快照，仍需要独立的跨区域调用引用证明。

## 2026-12-02 可选调用的私有实参与接收者

普通实参和私有实参数组都受同一个原始调用与接收者证明约束。可选调用及其
后续链使用与普通调用相同的实参遍历，保留空值路径的跳过，以及非空路径的
查找、求值、迭代和异常顺序。私有数组的唯一消费和可省略性仍由原数组及调用
证明负责。不在可选投影之外直接打印已经拆出的成员值。若条件作用必须嵌入
私有数组实参而现有投影无法证明其位置，继续拒绝。
[首拒、60 个编译变体、行为和整包差分](status.md#仓内动态语料--可选调用的私有实参数组2026-12-02)

## 2026-12-02 提前捕获的词法接收者

允许在真实捕获边上携带调用接收者身份，仍需分别证明创建时的状态、父槽的
发布时序和子读取的原异常位置。父槽只在初始化标记与实际成功接收者之间变化。
复用已有值源、捕获写入、支配范围和效果序。透明搬运与跨基本块的无观测区间
共用顺序查询，不以指令相邻、寄存器或样本为条件。子检查使用仍然当前的词法槽
读值，读取与检查之间有可观察作用或挂起时不作替换。原异常和普通函数自己的
receiver 约束继续独立验证。
[等价、逆例和整包数据](status.md#仓内动态语料--派生构造器提交前创建的词法-this2026-12-02)

## 2026-12-02 已完成引用的快照首次观察

第二轮成员引用发现发布的新选择和此前独立的选择都进入现有分支索引。以实际
发布的合流值和原分支核对重复行，再跟随现有条件及操作数所有权查看第一观察。
若真实观察先于赋值，仍撤回快照。原校验独立验证效果、接收者及异常。快照检查借用
发现结果，不追加按语法形态、测试数量或指令布局的规则，也不重建图或求解。
[首读追踪、行为反例和整包](status.md#外部动态语料--已完成成员引用的投影首次用值2026-12-02)

## 2026-12-02 数值暂存与数组游标归属

数值暂存仅由仍需独立源码表达式的更新占用。更新证明和私有数组构造保留各自的
操作归属，绑定、表达式生成与树复验借用统一判定。适用条件来自已复验的操作
归属，和展开数量、游标寄存器、调用及循环布局无关。
[等价、反例及整文件对照](status.md#仓内动态语料--数组游标与独立数值更新的归属2026-12-02)

## 2026-12-02 已证明枚举键的迭代期存储

`ForInPlan` 负责区分原生键和枚举协议值。共用的存储寿命查询复用已有键角色，
选择及接收者的具体使用仍须独立证明值可用、在迭代期内且树引用同一个键。
关键条件是源值和确切迭代绑定，指令形状和前后语句位置不参与。
[等价、反例及主线整包对照](status.md#仓内动态语料--选择实参转发原枚举键2026-12-02)

## 2026-12-02 数组实参中的稳定 Phi 读取

同一私有数组表达式的原 SSA 使用关系仍由数组证明重放。对已在分配处可用、
由调用期 Phi 绑定持有的无效果读取，借用原分相区间证明分配、读取、使用之间
没有其他入口和 Phi 写入。纯寄存器复制顺序无需作为语言效果重放，捕获绑定、
纯读取的实际作用域和其他表达式蕴含的独立效果继续由既有验证负责。适用条件来自
值可用性、正常流区间及绑定身份，不使用样本、PC、寄存器或固定指令位置。
对于跨区间的 Phi、handler-local 绑定及尚未证明的重新赋值维持原锚点。
[等价、反例与 8 worker 对照](status.md#外部动态语料--f1026-数组实参中的稳定-phi-读取2026-12-02)

## 2026-12-02 构造器前缀与实例字段初始化

基类字段可在构造器前缀之前发射，前提是每条前缀路径都到达同一调用且没有
可观察效果、抛出或不终止的可能。前向分支、搬运和数值事实由原解码、语义和
值域规则提供。调用的接收者身份保守合并，原槽、调用结果和异常边继续验证。
需要循环终止、分支相关的寄存器精确值或重排效果时，现有证明保持拒绝。
[编译等价、语义反例及整包对照](status.md#仓内动态语料--构造器求值前缀与实例字段2026-12-02)

## 2026-12-02 分相形参证明的指令归属

形参证明只在认领指令后校验相应的原始 PC 和语义。未认领的事件终止外层序言，
由函数体验证继续负责。初始化臂中的未认领事件仍使该臂失败。以既有形参证明
识别归属，复用其原流程、索引及证书，覆盖空体、纯返回、分配和类成员。
[等价、反例及主线整包对照](status.md#外部动态语料--f1026-默认形参的证明边界2026-12-02)

## 2026-12-02 模块守卫的赋值实参用值

源码求值和赋值结果证明以同一个模块索引区别配对守卫与真正的源码观察。
守卫的执行和异常仍纳入效果顺序，共用赋值分析独立核对可用性及原实参。
适用性由模块读取身份和确切守卫对应决定，不依赖赋值目标、寄存器或块排列。
[等价、TDZ 反例和整文件对照](status.md#仓内动态语料--赋值实参复用模块守卫的用值证明2026-12-02)

## 2026-12-02 类成员打印的峰值与保留量

位置和绑定表由现有打印结果持有。成员的临时峰值与仍存活的父级状态一同验证，
扩容完成后释放旧缓冲费用。计算成员键仍单独携带父级回调费用。适用条件取决于
实际所有权和生命周期，与类的层级、成员数量、成员顺序及语法形状无关。
[等价、容量反例和整文件对照](status.md#仓内动态语料--类成员打印区分峰值与保留量2026-12-02)

## 2026-12-02 已守卫的 Sendable 实参读取

相位组合检查已有的读取和守卫证书，由该证书提供源码读取身份。使用点、读取与守卫
的顺序、派发和抛出前状态仍由原事件逐项重放。裸读取继续要求可打印语义。
无需增添按操作码、指令排列或实参形状选路的条件，也没有新增所有者或求解。
[等价、反例和整包对照](status.md#仓内动态语料--复用已守卫的-sendable-实参读取2026-12-02)

## 2026-12-02 分相选值复制保留原内联根

分相选择追踪确切的复制输入和消费者，保留发现时的已证原放置并从现有选择行读取。
已经内联到同一个使用点的复制继续进入原操作数遍历。最终逻辑证书仍独立核对归属、
全部来边、执行次数、效果及异常顺序。该机制不使用运算符、指令距离或块形状作为准入门。
没有增设图、索引或求解器。
[编译变体、语义反例和整包对照](status.md#仓内动态语料--分相选值复制保留原内联根2026-12-02)

## 2026-12-02 外排 catch 的原指令归属

处理器入口、私有可达闭包和正常加入点仍由原相位异常区域分析证明。零长度处理器在
物理包络有活间隙时使用原可达成员，验证成员段间的父子关系，随后填充同一个原指令作用域表。
使用控制转移、实际派发和运算位置证明归属，保留普通边无法进入真实 handler 的约束。
只在物理包络不能表达这些成员时暂存区间。没有新增控制流图、另一个作用域所有者或按
指令布局分派的恢复规则。
[等价、反例和整包对照](status.md#仓内动态语料--外排-catch-成员保留原异常作用域2026-12-02)

## 2026-12-01 带效果的分支转发已有值

普通和分相选择共用保留值判定和原 Phi 来边。分支效果用各自已有的区间、阶段、执行
顺序和异常验证，转发的值无需再由分支内的一条指令产生。独立或仍待归属的操作维持
原来的拒绝边界，未增加图、路径或者对语法和块布局的条件。
[等价、反例和整包对照](status.md#仓内动态语料--带效果的条件分支转发已有值2026-12-01)

## 2026-12-01 数组最终提交和对象选择区间

对象选择规划和复验同时查看原数组最终提交的归属。单独提交的索引写入由数组证明负责，
其中的元素表达式保持各自原有的顺序、值和控制验证。分界由已有的类型化归属决定，
无需新增图、块布局条件、指令匹配或另一条恢复路线。
[等价、反例和整包对照](status.md#仓内动态语料--区分数组最终提交和对象选择区间2026-12-01)

## 2026-12-01 条件实参复用字面量归属

字面量计划持有的嵌套操作和完成定义随其原表达式进入条件证明。只有条件结果的
确切使用通往需要成员引用的实参才采用这份放置，原区间回放继续核对顺序和独立
效果。没有新增代码路径、拓扑、求解器或对字面量类型、操作排列和形态的限制。
[等价、反例和整包对照](status.md#仓内动态语料--条件实参复用字面量归属2026-12-01)

## 2026-12-01 条件前缀复用已证明的后续操作数归属

条件前缀发现和后续操作数证明会同时观察同一个原始效果。只有后者已核对
原区间、确切使用和异常派发，且其求值根属于当前测试时，才去掉重复的前缀
归属。使用现有组依赖保证两份放置同时有效。复验沿用同一核对，独立的原效果
顺序与树语义检查继续生效。规则无需新增图、邻接、求解器或按表达式形状分派。
[等价、反例和整包对照](status.md#仓内动态语料--分相条件中的后续操作数归属2026-12-01)


## Dynamically installed generator methods (2026-12-01)

A checked method creation with an accumulator home object carries the serialized
generator kind into the existing native method context and generator verifier.
The verified installation, receiver, capture and property key remain independent.
Accessor signatures still require an ordinary method. Dynamic async generator
members lack the existing callable representation. No instruction layout or new
recovery path is added.
[Equivalence and adverse cases](status.md#外部动态语料--动态生成器方法的可调用类型2026-12-01)

## Private iterator values and exhaustion (2026-12-01)

A protocol-private copy uses the raw SSA representative. The verifier checks
its final source representative through that anchor's verified binding, and
keeps a raw fixed point bound to itself. Iterator-private uses, ordinary Phi
activation and source correspondence retain their independent checks. Ordinary
try projection preserves the existing exhaustion cut when its original source,
header IDs and arc kind survive. No layout pattern, graph, new proof pass or
recovery retry is introduced.
[Equivalence, adverse fixtures and matched counts](status.md#外部动态语料--迭代器私有值与耗尽续接2026-12-01)

## 2026-12-01 异常暂存保留已初始化词法读取

统一暂存已拥有守卫的异常复制，活跃性按同一原图和初始化证明保留它的
GetValue。复制的消费标记决定是否存在实际暂存写入，位置、寄存器和实参
形态无附加条件。原生迭代器关闭共享同一保留入口。合流执行次数、暂存值、
处理器和语言作用域仍逐项验证。
[等价、反例及阶段计数](status.md#外部动态语料--异常暂存保留已初始化词法读取2026-12-01)

## 2026-12-01 私有槽证明接入完整类成员

构造器、类缓冲成员和实例初始化器用原创建身份、捕获目标及类的槽窗口绑定私有名。
普通和分相家族各自核对原指令；没有按操作排列、固定 PC 或成员名做分派。类打印只
索引一次真实字段声明，类内各个输出位置仍检查名字归属。带外层捕获的成员继续需要
同一个入口的词法绑定。
[正反例与实测](status.md#仓内动态语料--私有槽证明接入完整类成员2026-12-01)

## 2026-12-01 类内打印实例私有字段

字段打印从现有实例初始化器借用类创建身份，检查声明编号唯一并复用它校验同一初始化器中
的私有引用。字段接收者、值的语义、构造顺序和实际调用仍由原来路径核验。规则不依赖物理
寄存器、固定字段数或某种值表达式。
[正反例与实测](status.md#仓内动态语料--实例私有字段的类内打印2026-12-01)


## 2026-12-01 实例初始化器的私有定义前提

普通实例初始化器复用原类的槽窗口和捕获定义，而字段树复用原接收者及原操作数验证。
准入依据为同一类创建、初始化器存储和捕获地址。无前提和来自另一类的证明在读入阶段
拒绝。包含分相或子家族的初始化器仍需传递这份前提。
[等价与反例](status.md#仓内动态语料--实例初始化器继承私有类的槽证明2026-12-01)

## 2026-12-01 求值计划的私有名安装归属

文件层通过原始清理和初始化器存储证明解析实际类创建。求值和独立校验沿用同图绑定，
类投影用通用效果顺序闭合安装，未添加相邻位置或块边界限制。原安装的归属不能替代
类成员和字段语法的独立验证。
[同图、等价与反例](status.md#仓内动态语料--求值保留私有类安装归属2026-12-01)

## 2026-12-01 完整入口保留私有名安装

作用域、捕获和槽窗口归原清理证明，语义提升再检查原始安装位置和编码操作数。
同一入口可有多个已证安装，每个保留原效果。普通词法观察撤回对应私有前提，
原方法在真实安装指令拒绝。类树的生命周期和整个类的发布校验仍独立。
[等价与反例](status.md#仓内动态语料--完整入口保留私有名安装2026-12-01)

## 2026-12-01 枚举发射视图的移交

同次、同版本分相构造移交已核验的原生枚举位置。原图、异常区域、控制及求值
对象须匹配，独立调用仍重新证明发射视图。AST 位置、异常和实际边复制另行验证。
借用结束只留下结果取得所有权的表，创建的峰值留在已有准入点校验。
[样本、计数及反例](status.md#外部动态语料--f0975-枚举发射视图的移交2026-12-01)

## 2026-12-01 模块入口的类投影与树对应

类成员投影统一由求值计划持有，操作数校验复核原型读取的原属性键。
类捕获的目的地借用同一次入口构造留下的已校验树对应。独立的目的地、
成员身份和类正文就位之后的最终校验仍成立。
[类初始化等价用例与对照](status.md#仓内动态语料--模块入口复用类投影与树对应2026-12-01)

## 2026-12-01 数组结构与池事实分别校验

求值验证负责数组输入的结构、顺序、使用和异常约束。相同图、版本和计划进入
树的操作数检查后，只需要独立比较被使用的缓冲长度及属性池事实。此处逐项核对
且不分配元数据副本。原初始化步骤和实际语法元素均继续按原义务校验。
[等价、反例和阶段计数](status.md#外部动态语料--f0975-数组结构和池事实分开校验2026-12-01)

## 2026-12-01 私有字段定义和赋值的边界

私有字段定义与公开字段定义使用同一接收者身份和源码操作数对应校验。原作用域的
字段编号来自私有名窗口和 Before 地址证明。定义在成功提交时生效，原异常路径保留，
跨块搬运沿用现有值别名。普通私有赋值、错误接收者和其他类的编号都不能充当定义。
后续发布由包含字段和成员的类持有，还需校验字段顺序及原安装事件。
[证明与适用边界](private-names.md#方案扩展现有-owner)

## 2026-12-01 脚本中的原生展开构造

脚本目标只从同文件的已检查 owner 引入。构造器身份未知时复用实际展开、
内联私有数组和原构造参数的同时性证明，保留实际操作数和异常次序的独立校验。
脚本根声明从同版本语法树的对应结果取得构造对应，仍检查声明的位置和布局。
逃逸数组、未证明形态及互相冲突的输出语义维持原拒绝边界。
[等价、反例和源码对照](status.md#外部动态语料--f0975-脚本中的-ark-展开构造2026-12-01)

## 2026-12-01 初始协议校验的短时存储

初始协议检查以实际可用额度校验源码流峰值，返回后只保留其工作量。语义和
输入检查在确认各自没有保留相应缓冲后返还短时存储。实际树、存活的语义图、
异常动作与投影拥有各自原有的独立校验。
[费用边界、反例和样本对照](status.md#外部动态语料--f0975-初始协议校验的存活空间2026-12-01)

## 2026-12-01 迭代原始角色与值身份复用

原相位标识决定 close 角色，工作图的节点顺序只决定查询位置。保留原有角色
与动作唯一性校验，由异常转发与初始源码流共同查询。可信 for-of 身份结果
沿用同图同版本的原 copy/phi SCC 模式，独立实参、阶段和异常校验保持。
[前提、反例与真实样本](status.md#外部动态语料--f0975-迭代原始角色与值身份复用2026-12-01)

## 2026-12-01 树组装证据的移交

同一树构建中的 AST 校验借用已发现的选择，接收已检查的迭代发射视图及其实际
存活费用。图、控制、求值、迭代或原异常输入不同则重新走独立验证。原语法、边
对应和操作数义务仍逐项检查，组装用数组在最后使用后释放。
[条件、反例、精确费用与配对](status.md#外部动态语料--f0975-树组装证据的移交2026-12-01)

## 2026-12-01 按实际语法节点增长

语法森林和树的发射仍由原有值、相位与控制证据决定。共用的容量入口按实际
追加保留整数 ID，重分配检查新旧缓冲的共存峰值。正常、已选和异常复制沿用同一
表达式工作区；发布前压实可迁移的语法数组，独立结构与语义检查保留。
[前提、资源反例与原样本对照](status.md#外部动态语料--f0975-按实际语法节点计费2026-12-01)

## 2026-12-01 捕获成员的部分源码

原词法槽和前缀源码符号的证明按同一成员创建传递。成员读入通过既有捕获域
检查原守卫，树沿用普通词法引用，不把捕获值复制到方法局部。写入和真正的
异常区域维持原义务，完整类仍检查原发生位置和实际作用域。
[等价与反例](status.md#仓内动态语料--yocto-queue-捕获成员正文2026-12-01)

## 2026-12-01 被截断类的外层捕获

创建处的原相位、物理分配和唯一成功写入沿用原槽求解。前缀源码对应核对实际
声明及写入。写入后置、多路径形成不同写入或无法唯一选帧时只省略该说明。
成员调用时的 TDZ、写入和作用域可见性仍由共同捕获及类验证决定。
[等价与反例](status.md#仓内动态语料--yocto-queue-的外层捕获与前缀绑定2026-12-01)

## 2026-12-01 准备期迭代计划的移交

原迭代所有权持有准备阶段经发射检查独立核验的计划。消费者核对同一输入、
图版本和控制对象，只收费一次。换控制或独立提案走原验证。最终源码发射
仍证明自己的位置和效果。工作区销毁后只留实际移交的占用。
[双重分析的证据、前提与验证](status.md#外部动态语料--f0975-准备期迭代计划的移交2026-12-01)

## 2026-12-01 家族分相计划验证的迭代前提

同一不可变图、版本、计划及迭代前提的首次完整验证由现有分相计划作用域发布。
复制借用描述符必须引用同一组原事实。续接重试、独立语境及新发射要求各自重新
验证。ABI 的独立语法和观察次数检查保留。
[前提、反例及实际调用变化](status.md#外部动态语料--f0975-树与-abi-共用相位验证2026-12-01)

## 2026-12-01 同次树构建的原始迭代证明

迭代、发射和生命期检查复用同一树构建入口已验证的迭代计划，限于相同图、
版本和子计划的同步借用。原发射、异常和 AST 对应独立核对。其他验证继续
重验其输入。相位拓扑的资源失败仍归于资源类别。来源对应复用前置操作数
验证的缺省值、单次作用域和迭代续接，仍检查独立的原指令与源码位置对应。
局部索引销毁后释放其额度。
[控制变体、匹配与证据](status.md#外部动态语料--f0975-同次树构建的迭代证明2026-12-01)

## 2026-12-01 脚本根树的存活范围

同一树构建器报告峰值及退役费用。脚本和传统类字段体在成功移交后按存活
费用计费，分配前仍检查整峰值。名字副本、替换的旧源流及已消费的读入数组
各在实际所有权结束后退还。没有改变图、求解或方法与记录的额度。
[确切费用、等价路径及回归](status.md#外部动态语料--f0975-脚本根树的存活空间2026-12-01)

## 2026-12-01 字面量初始定义的内部持有

原生字面量定义中的 base 属于初始化器自身，现有字面量证明已区分它与实际
观察。有序暂存计划及独立校验按这一所有权计算首个语言读取。键、右值、
外部读取和原地语句写入保持已有的顺序和可用性检查。将先前真实可读用例
纳入通用机制未扩展已有分相跨块限制。
[实参位置、异常顺序与源码差分](status.md#外部动态语料--f0975-对象实参的首次真实观察2026-12-01)

## 2026-12-01 脚本块内的局部捕获

最终绑定投影用相同的声明和读写范围检查生成暂存与原始局部。对局部的闭包
捕获，通过已有的 `SourceCells` 和表达式所有者把创建位置加入观察范围。
局部声明原位保留。完成捕获清点且所有位置共享同一私有块时，局部可以在
块外通过闭包保有。跨全局词法声明和未知位置继续拒绝。
[等价例、反例与阶段计数](status.md#外部动态语料--f0975-脚本局部与闭包捕获的私有作用域2026-12-01)

## 2026-12-01 脚本暂存的私有块

最终绑定投影给出实际声明、第一和最后观察。顶层声明仍在原脚本作用域；私有
块只覆盖同一声明间的实际语句。在原词法边界之外移动 `let` 只适用于旧声明无
右值、段外没有观察的生成暂存，真实捕获及跨全局声明的表达式仍受独立校验。
[等价例、反例与规模验证](status.md#外部动态语料--f0975-脚本暂存的私有块2026-12-01)

## 2026-12-01 普通入口的延后捕获初始化

脚本及模块入口复用其直接孩子索引和已绑定类成员的捕获义务。原求值声明
证明逐项核对首次写入及作用域，类完成仍独立检查生成的父树。脚本私有作用域
和跨全局词法边界的打印继续由对应检查决定。
[位置、等价路径和验证](status.md#外部动态语料--f0975-脚本入口的延后捕获初始化2026-12-01)

## 2026-12-01 类准备的内联占用

家族成员的普通方法与读入上下文、类准备的布局、正文向量中的家族准备及其
根上下文，在各自内联位置只计一次固定大小。实际动态存储、分相独立存储和
局部阶段的峰值准入各自保留。没有样本特例或新的恢复条件。
[等价路径、边界和验证](status.md#外部动态语料--f0975-类准备的内联占用2026-12-01)

## 2026-12-01 家族输入的固定空间与缺省正文存储

普通方法通过现有成员向量接管内联读入对象时，只抵回向量容量中已经计入的
对象大小。分相方法仍拥有单独分配的读入对象，沿原规则保留其空间。参数缺省
正文采用原有验证和容量公式，在确有正文时分配。两项都不改变恢复准入或图拓扑。
[作用域、计费和实测](status.md#外部动态语料--f0975-家族保留空间2026-12-01)

## 2026-12-01 空模块状态的拓扑跳过

普通与分相读者共享模块初始化的空状态条件。进入时无已初始化模块槽，且
类型化正文没有任何模块槽写入时，创建点查询沿所有边均返回空集合。原创建
身份、读取和异常证明保留。带继承或真实写入的流程继续借用原分析。读取账本
按实际可达模块读和已验证捕获读的数量分配，不引入模块名或寄存器布局规则。
[等价类、反例与实测](status.md#外部动态语料--f0975-空模块状态与读证据容量2026-12-01)

## 2026-12-01 推断 catch 范围时排除共享续接

推断范围消费不可变异常流的可达 Commit→Before 边。候选闭包内部的边数
少于全局边数时，目标有外部正常来路。只在编码入口以后的范围推断私有
路径，保留离开该范围的循环回边。在共享点截断重放，所得范围仍须通过原
正常入区及派发复核。保护范围、编码非零的处理器范围、跳转和
捕获值语义沿用既有证明。共享续接可以位于外层处理器、多个分支交会处或
另一个 try 的入口。结论与处理器表顺序、指令间距、寄存器或具体条件无关。
[等价类、反例和整包证据](status.md#仓内动态语料--嵌套-catch-共享正常续接2026-12-01)

## 2026-12-01 普通流数组的晚到操作数

私有数组只登记确切合流值及其使用位置。普通选择区间按数组步骤顺序连接
已证明的区域，从原分配到最后一个游标或定义站点核对完整事件序列和成员数。
分支只有在数组全区间通过后才拥有源码操作数，调用引用不能替数组独立提交
该分支。调用及异常证明仍校验各自的原始事件。使用位置、支配关系和源求值
顺序给出适用边界，寄存器重分配、跳转块拆分和条件运算符不改变该规则。
[等价类、反例和整包证据](status.md#仓内动态语料--普通流数组展开的晚到操作数2026-12-01)

## 2026-12-01 实参区间共享后置更新归属

前缀和后缀消费求值计划中原有的双向后置证明。转换内联时，转换提供原更新
的实参位置，后缀事件清点和区间重放共享这个位置。所有权查询遵循原值和调用
计划，原始更新事件仍在同一条字节码路径上作异常和局部暂存审查。不同异常
快照仍触发独立拒绝。适用条件与编译器的寄存器分配、站点间距和语法位置无关。
[等价类、反例和整包证据](status.md#仓内动态语料--内联后置更新的实参归属2026-12-01)

## 2026-12-01 计算数据属性的后置键转换

普通值和键表达式沿同一份 `LiteralPlan` 保留求值时机、入参和异常。已证明
在值之后发生的键转换可在严格 JavaScript 目标中通过一次原位数据定义表示。
计算属性仍只能包含普通自有数据，且没有函数命名写入。访问器、动态方法和
原型变更各自验证。源码按实际目标选择现有 Ark 形式或 JavaScript 形式，
两个形式共享树操作数与异常流检查。
[等价类、反例与实测](status.md#外部动态语料--f0975-脚本计算属性的后置键转换2026-12-01)

## 2026-12-01 数组解构的条件续接与剩余索引身份

固定步骤沿原始派发定位共同续接，沿实际控制边证明有值、实际取到
undefined 及已耗尽的结果。删除条件缺省需证明所有正常结果仍是对应的步骤值，
且跳过的操作无语言副作用和异常。出口活跃性沿用原分析选择真实的累加器存储
及其寄存器复制。剩余收集以实际写入的键确定游标，入口零值复用原前驱索引，
回边需证明同一物理输入槽递增。前置块中一次性的等值不足以证明循环别名。
[等价类、反例与实测](status.md#外部动态语料--f0975-固定解构的恒等缺省与剩余游标2026-12-01)

## 2026-12-01 解码容量和协议工作体复用

指令个数来自已验证的同文件扫描，与方法索引顺序一致。它只决定数组起始容量，
不能替代任何解码和边界检查。常规读者与分相读者共享这份元数据。已经封存的
迭代协议拥有与读者相同的工作体，FilePhasedFunction 经它继续借用并释放重复
保留的数组。来自归一化之前的不同工作体仍由各自坐标及生命周期决定。
[等价类、反例与实测](status.md#外部动态语料--f0975-复用方法指令数和工作体2026-12-01)

## 2026-12-01 数组步骤的共同续接和结果搬运

选择的异常分发给出候选后续步骤。已有回放以实际正常分支检查此前的纯搬运，
每个需保留的寄存器只可从已证明的同一元素值产生，耗尽时必须得到 undefined。
出口活跃性只保留需要的原指令及其纯复制依赖。不同的活跃版本、异常路径变化、
跨非纯作用的续接仍无法折叠。没有添加第二份前驱图或另做路径枚举。
[等价类、反例与实测](status.md#外部动态语料--f0975-固定解构的正常续接搬运2026-12-01)

## 2026-12-01 数组剩余元素的普通索引赋值

固定步和剩余循环共用迭代步骤回放。剩余循环额外证明一直使用同一新数组，
从零开始并严格按一递增，步骤自身退出和索引写入失败分开证明。关闭继续
沿原始异常分发和活跃性检查。入口常量复用槽相等的同一个前驱索引与求解器。
完整源码只在严格赋值语义及目标的私有初始化经既有绑定计划证明时发布。
程序读取或捕获的提前初始化、非标准索引起点和步长不能取得这个证明。
当前单一收集槽是表示限制，多个活跃载体仍需扩展原始存储归属。
[等价类、反例与实测](status.md#外部动态语料--f0975-数组剩余元素收集2026-12-01)

## 2026-12-01 脚本环境清理和成员的全局属主

普通脚本入口与普通模块共用环境清理证明。每个清理处理器须保留同一原异常，
只清理实际进入的环境，并通过残余指令来源核对。用户 catch/finally 不能借此
删除。脚本上下文从原文件借给同属主的类成员，原值流证明仍核对每条读取。
发布需另有 `ScriptScopeProof` 的精确 `var` 清单。作用域内的编译器暂存仍须
在原发布校验中证明不泄漏，禁止将脚本当作模块或用绑定名称推断属主。
[等价类、反例与实测](status.md#外部动态语料--f0975-脚本入口清理和类成员全局归属2026-12-01)

## 2026-12-01 已提交调用的精确来边归属

选择谓词走廊已校验内层调用提交时，同一调用组持有其条件实参的实际 Phi
来边。按 `(ValueId, EdgeId)` 核对每个观察，将已证明且唯一的调用前缀所有者
通过现有选择域传播。异常快照、原接收者和续接存在独立验证。原始谓词父子
和重复出现的调用不取得同一权限，后续实参仍检查原来边的到达顺序。作用域
查询与后续实参查询复用同一排序表，保持同一投影和原始图。规则不依赖寄存器、
PC、同块或固定选择数。跨外部观察或需要合并多处调用前缀的情况尚无此证明。
[等价类、反例与实测](status.md#外部动态语料--f0972-notificationmanagerimpl-的嵌套实参来边2026-12-01)

## 2026-12-01 独立赋值与后缀候选的回退顺序

同一求值图上的赋值和数值更新分别经过现有原用点、顺序和完整树验证。赋值最终
定位失败时沿已有预算撤回该类提议，同时保留独立的后缀候选。原选择性撤回保留
失败后缀的源位置。既有资源、异常和接收者校验仍决定准入，固定候选上限不变。
[等价类、反例与实测](status.md#外部动态语料--f0960-xxtea-的独立求值候选回退2026-12-01)

## 2026-12-01 原生字段定义消费直接来边的选择值

原生 receiver 字段的右值消费方沿用 `IsReceiverField` 和普通选择区间。直接来边
保留原 Phi 输入，另一条臂保留自己的表达式和效果。字段仍用原 own definition
语义，静态作用域校验与跨字段存储义务继续有效。没有根据空值测试的个数、编译
优化级别或字段名称分流。
[等价类、反例与实测](status.md#外部动态语料--f0959-devicemanagerrequest-的静态字段空值选择2026-12-01)

## 2026-12-01 复用已完成的嵌套调用前缀

既有选择组已证明嵌套祖先引用和原正常求值区间。前缀回放按原 callee 读取、
实参用途及成功 Commit 消费该证明，与直接选择调用共用依赖失效。有独立选择的
祖先仍须由实际拥有该选择的组封闭。call 计划和树校验继续核对原接收者、求值
顺序、捕获快照及作用域，外来效果不能经由祖先登记取得所有权。
[等价类、反例与实测](status.md#外部动态语料--f0954-preciousmetalcard-的嵌套调用前缀2026-12-01)

## 2026-12-01 分相实参 内层执行位置与成员前缀快照

同一成员调用的实参位置和实参内的操作数位置分别保持原顺序。共同的早先选择与
依赖组重新校验已归属的选择副作用。嵌套谓词的原成员捕获域随已封闭计划交给异常
发射。最终调用继续使用其原执行根与较晚快照；两段独立验证原始异常去向与槽值。
[等价类、反例与实测](status.md#外部动态语料--f0952-pushmessageparser-的实参次序与快照归属2026-12-01)

## 2026-12-01 分相引用在实参成功提交后的尾部

同一捕获快照下的已归属 eager 效果可接续至调用。现有引用区间索引校验效果属于
原执行根、正常路径顺序和独立捕获状态。需要其他状态的尾部依然保留独立证明义务。
[等价类、反例与实测](status.md#外部动态语料--f0952-pushmessageparser-的分相调用尾部2026-12-01)

## 2026-12-01 延迟词法槽与循环内可选调用的实际效果

原单元身份、声明初始化和源码物理引用分别校验。延迟声明从验证过的分配成功和
作用域投影取得单元身份；按声明更新的环境继续验证自己的重置位置。普通迭代的
可选调用复用既有的读写索引、原效果顺序、支配范围及可选参数发射。实参准备只在
原非空分支执行，成员引用、无条件尾部、转移及关闭验证继续有效。
[等价类、反例与实测](status.md#外部动态语料--f0952-startupmanager2026-12-01)

## 2026-12-01 直线字面量实参的成员引用归属

成员读取后构造的字面量由同一消费者树持有。构造证明和线性引用区间校验已支持
原始字段及索引元素，移除了线性路线的索引写入额外要求。保留对每项定义、原
接收者、实参效果序和区间唯一性的检查。已被外部观察的对象仍保留独立身份和
原始写入时序。仅在既有计划含暂存字面量和待补全成员引用时尝试该路线。
[等价类、反例与实测](status.md#外部动态语料--f0944-录音模型的字面量实参2026-12-01)

## 2026-12-01 保存成员引用时的多测试前缀与共享汇合

联合引用以连续选择的实际拥有者和保留边决定前缀归属。多个纯测试可以证明同一个
保留值。完整 phi 校验所有输入，部分选择保持实际边和外层归属。首次纯测试上的
暂存继续使用共同的单进单出可用性、区间和源码流证明。引用补全直接读取既有选择
的汇合候选，独立验证原始效果和异常。
[等价类、反例与实测](status.md#外部动态语料--f0942-记录-49686tkswipercomponent-2026-12-01)

## 2026-12-01 对象属性设置函数的运行时名称

字面量的独占创建和观察检查验证属性写入前的函数从未逃逸。名称设置语义替换其
初始运行时名。家族与打印器沿同一名称条件允许匿名发射，继续校验文件签名、
调用约定和真实词法 self。未编码名称设置的属性保留原有条件。
[等价类、反例与实测](status.md#外部动态语料--f0939-记录-30512m2-2026-12-01)

## 2026-12-01 异步阶段中的空异常保护区间

Ark 异常分发按半开区间选择首个覆盖项。异步归一化继续校验用户区间及其处理器边界；
只允许译入前已空的区间在输出仍为空，索引和顺序维持原样。一个真实保护区间无法
以坐标合并为理由消失。后续异常分发继续用现有的区间索引查询。
[等价类、反例与实测](status.md#外部动态语料--f0936-记录-50542commandutil-2026-12-01)

## 2026-12-01 数组解构的形参搬运与混合目标

数组关闭回放把显式形参和局部寄存器交给同一份实际出口的版本及活跃性证明。
隐藏调用槽保留严格恒等门槛。混合声明和赋值共用原生迭代步骤，先声明的目标
必须是成品绑定计划已证明的私有存储，全部使用可定位，第一次正好是自己的步骤。
重复目标、较早读取、逃逸观察和独立语句仍由现有检查拒绝。
[等价类、反例与实测](status.md#外部动态语料--f0933-记录-27391v1-2026-12-01)

## 2026-12-01 多次读取的入口值与赋值结果

稳定的调用入口值可以有独立观察。对同一个 SSA 值，只有唯一写入和唯一经成功支配
的候选消费可合成赋值表达式。竞争消费、额外写入或没有可用性证明时保留原安排。
源码调度和验证继续核对真实效果、路径和异常，不能用入口值的稳定性预判写入可移动。
[等价类、反例与实测](status.md)

## 2026-12-01 派生接收者传递捕获的异常清理

捕获写入摘要和源码词法绑定复用同一分相拓扑及环境需求。只有在所有实际后续
边均不访问槽、创建闭包或观察当前帧时，捕获写摘要才可在清理中忘记帧身份。
源码绑定仍独立证明弹帧需要的物理帧，以及创建点的实际入口帧下界。任何
词法读写或其他帧观察在摘要内继续保持原绑定和写入传播。
[等价类、反例与实测](status.md)

## 2026-12-01 缓冲数组提交与嵌套选择入口

缓冲数组的分配效果由现行 ISA 和运行时语义裁定。移动和保留提交共用同一效果
判断，提交继续核对已解析描述符、成功支配与原有异常边。嵌套选择以原有入边
计数验证每个臂的入口所有权。只有独占进入的路径才能被嵌套树消费，共用值臂
仍由覆盖实际入口的共享决策拥有。Phi 写入覆盖和该决策实际执行分别受到检查。
[等价类、反例与实测](status.md)

## 2026-12-01 类初始化组合的归属

独立的类成员安装保留原有效果链和词法自绑定证明。扩展初始化链时只选择
真正移动了静态调用或实例初始化器的类创建。跨所有者同时存在的效果无需
重新归属，相关类的效果前驱、支配关系和发布前观察仍经过检查。
[等价类、反例与实测](status.md)

## 2026-12-01 数组元素写回声明形参

步进回放与普通局部存储使用同一个观察顺序和异常派发。只有实际保留的
语言形参写入可以穿过折叠。正常路线保留元素或耗尽值和相同绑定，异常
路线不写入，隐藏 ABI 槽保持拒绝。继续使用原有回放分派与退出活跃性。
[等价类、反例与实测](status.md)

## 2026-11-30 迭代器异常快照的直接拷贝与立即数

循环分量可以保留多个全局身份，同时同一次激活的两个纯直接拷贝仍等值。
快照复用由输入、语言值域和 Commit 支配性决定。隐式关闭在原路径上计算
已证的语言立即数时，原快照计划可引用该值。关闭的所有结果、异常边、
独立的值可用性和源 catch 读取版本保持检查。[等价类、反例与实测](status.md)

## 2026-11-30 普通类方法的私有生成器正文

类创建事实继续决定公共方法的 callable 类型。原始分配、暂停与恢复的证明
决定正文的执行方式。分相输入和树复验使用同一原始分配位置。打印只为经证明
的普通类缓冲方法引入私有生成器，保留接收者和真实参数引用。分配前有可观察
求值或正文需要原始 home object 时，仍需保留经验证的调用顺序或引用。
[等价类、反例与验证](status.md)

## 2026-11-30 生成器返回清理内部的异常边

清理区间是对暂停协议的入口约束。清理内部的 handler 可以通过同一所有者
的原始异常边进入，处理器开始时的累加器是异常值。外部异常边和进入真正
协议内部的边仍拒绝。原始分相图同时服务可达性、寄存器和直接 yield 的
异常输入证明。没有内部处理器的清理沿解码边检查，无需再复制和构造
切片 CFG。[等价类与实测](status.md)

## 2026-11-30 独立字面量树使用的闭合值

原生字面量的独立操作数树由字面量计划持有。普通跨区域内联继续消费由普通
表达式遍历的使用点；字面量树使用的较早闭合值保留其已验证绑定。实际属性、
计算键和调用仍服从原效果验证。对应 getter 和转换的读取顺序保持不变。
[等价类、反例与阶段计数](status.md)

## 2026-11-30 固定关闭帧链的词法缺口

精确的帧链也可能没有指令所需的词法帧。固定和分歧的关闭路径复用同一实际
创建点及帧观察证据，现有部分源码保留首个越界访问的位置。正常读取仍由
绑定和作用域证明校验。关闭后的 catch 只读独立参数时保留完整源码。
[等价类、反例与阶段计数](status.md)

## 2026-11-30 生成器返回分派后复用寄存器

`.return()` 选路之后，恢复模式槽可保存清理自己的普通值。共享原始分相
SSA 沿实际达到定义和 Phi 检查清理的读取，原生清理不依赖 VM 模式写入。
待返回 payload、生成器状态和嵌套恢复协议仍受各自验证，清理内部的异常
处理器仍需要独立的边与归属证明。[等价类及真实文件验证](status.md)

## 2026-11-30 参数字段中读取已构造的对象

字段读取处可能引用已完成的独立字面量。使用共享分相 SSA 证据判断父分配
是否已成功，只有由父分配支配的子分配能提出内层构造。实际次序、独占使用
和完整初始化继续由字段森林验证。统一异常阶段复用 catch 快照和原派发
检查。改变前后可观察的 catch 值会使同一构造区间保留拒绝。
[等价类、反例与阶段计数](status.md)

## 2026-11-30 同步生成器的可用 yield 值

创建迭代结果的值读取由正规化后的现有分相 SSA 解释。正常入口参数、早存
和经合流到达的寄存器可成同一种源值，无需在创建前再存一次。假 `done` 的
初始化、状态独占及不可跳入协议内部仍属于生成器正规化。原来源和异常边继续
由既有对应关系验证。[等价类、反例与阶段计数](status.md)

## 2026-11-30 嵌套字面量中的数组元素快照

原始快照首次使用如果由暂存属性持有，就不会在该处独立发射。私有数组
提交计划统一把这种快照和直接由该元素定义持有的快照恢复到原求值位置。
已有原始值可用性、密集自有定义、执行顺序与异常检查保留。一般对象写入
仍不能代替自有属性定义，分相路由仍需自己的提交证据。
[等价类、反例与阶段计数](status.md)

## 2026-11-30 未正规化的类成员生成器对象

原始生成器对象创建指令只能表明正文构造了迭代器对象。恢复完整的原生
生成器方法还需要 callable 类型、可观察原型和前缀执行的证据。语义提升
报告同一 typed 缺口，普通与分相调用方保留位置和已用预算。类准备与成树
只在原归属已验证且允许部分输出时省略对应非构造成员。默认参数、异常
处理和寄存器分配没有追加形状条件。越界寄存器继续走原输入失败，带有效
生成器类型的成员继续走原正规化。[边界与阶段计数](status.md)

## 2026-11-30 同级循环之间的续接

已建立的循环区间分别回答真实边是否离开原作用域，以及边后的候选前缀
能否改变所有者。后续循环的头部保持其所有权，同时作为原循环的真实
出口目标。记录该目标后，只有全部实际入口已证实归于原循环的前缀才能
吸收。其他根可直接到后续循环头，穿入前缀的额外入口则阻断原循环认领。
普通与分相投影继续分别校验结构和实际边。[边界与阶段计数](status.md)

## 2026-11-30 并发作用域内的普通类

前端沿词法作用域选择最近的并发函数。类表达式、普通构造器、成员、访问器
及初始化子打印器借用同一个并发导入请求证明，计算键和继承继续由创建位置
处理。普通类本身不形成并发请求边界。具有独立指令的子并发函数仍单独证明。
伪造的注解缺项从真实类成员的导入读取报告，类准备与名称绑定的其他检查仍
继续执行。[等价类与整文件回归](status.md)

## 2026-11-30 分相构造器转发原调用帧

是否经分相图导入，与实参来自显式值、spread 还是原调用窗口无关。分相
接收者分析统一消费所有受证明的构造调用。原始 SSA 的入口槽身份、构造器身份、
成功提交、异常边和 ABI 签名保持独立核对。纯复制与身份 Phi 共享现有别名事实，
真实读取仍需要源码绑定。[等价类和实测](status.md)

## 2026-11-30 较早参数内部的多个选择

直接参数和经整个 eager 子表达式到达参数的值共用参数前缀证明。原始
唯一用途、内联根及其正常成功边界建立候选关系。前缀验证参数之间的
顺序，组合复验验证参数内部原有的控制汇合、求值顺序与异常状态。反例中
保存值早于另一操作数，却在源码中是其右侧输入，按用途直接内联会交换
抛出顺序。相同关系适用于多级选择和嵌套空值访问。重复读、需要独立保存
的异序求值以及异常存储边界仍须各自证明。[等价类与成本](status.md)

## 2026-11-30 正常完成的结果供多个异常快照提交

写入右值与生产者表达式是两项不同的证据。树对应关系确认写入消费同一个
正常完成值，恢复图核对实际写入操作数与原处理器，通用需用分析沿原执行
计数边界保留经验证的写入。等价的赋值与声明共用证据，替换右值、跳过或
重复提交仍拒绝。源码清理沿用现有分析及其图版本。[验证与成本](status.md)

## 2026-11-30 缓冲属性的函数绑定数量

一个创建指令可以拥有多个方法属性。用原创建与属性索引检查方法归属和
消费，按实际绑定行及捕获数收费。操作数只描述指令图的规模，不定义对象
中的方法个数。规模覆盖普通函数和模块入口，重复或交换方法归属不能借
总行数相等通过验证。
[等价类与阶段计数](status.md)

## 2026-11-30 模块命名冲突和独立 VM 槽

相同元数据文本并不表示相同 VM 槽。共同计划先按原相邻导出行证明槽关系，
再为每个独立槽给出不冲突的源拼写。局部改名的类型与原匿名标记分开，保留
默认导出语法及原名守卫。import 绑定和本地导出使用同一已解析库存，原请求、
公开别名、初始化及活绑定验证不变。
[独立行为和代价](status.md)

## 2026-11-30 同一调用中的 arguments 对象和 rest 数组

两次分配分别消费同一实际实参窗口。arguments 协议读取原标量槽，不观察
rest 数组或用户前缀。源码 ABI 只接受已证明的原生 arguments 表示，避免
把 rest 源码符号求值为快照的原标量。原物理写入、调用者、声明安全性和
原生入口的核对继续独立生效。
[编译变体、行为和阶段计数](status.md)

## 2026-11-30 所有迭代关闭返回共用源值核对时点

关闭分支的访问顺序并不能决定其 Phi 绑定是否已经见证。普通和扩展关闭
用同一份原复制、快照、作用域和返回值义务，统一在来边验证结束后核对
有效身份。延迟的校验使用已有暂存结构，按实际传送的值保存证据。
独立编译覆盖多条来路、早退与抛出、缺失或失败的关闭方法。
[回归及阶段计数](status.md)

## 2026-11-30 沿选择谓词传递实参需求

选择结果同时依赖原 Phi 输入和决定实际输入的条件。需求向两者回溯，复用
已经覆盖来边的选择和原 UseId，只登记实际输入。分支的常量结果、经真假
转换及嵌套选择进入实参时可以继续传播。需求没有赋予源表达式归属，发射
继续核对实际消费、相同异常状态、执行次数及惰性条件。不增加控制拓扑。
[独立编译、行为和阶段计数](status.md)

## 2026-11-30 配对词法守卫的 Phi 输入与共用回退

读取及确切配对的 TDZ 守卫复用一份源表达式归属。原消费清单仍核对额外
观察，按守卫的完成位置证明单独 Phi 输入可用。多写入复制和异常移位继续按
原义务检查。嵌套候选可复用边覆盖，若同一 Phi 的已证明外层选择拥有此
后续测试，边覆盖不足以取代外层条件的执行。两处使用既有配对、边和分支
索引，支持多条件、共用回退与捕获处理相互组合。
[独立编译、行为和阶段计数](status.md)

## 2026-11-30 关闭失败后重复进入迭代器

异常关闭发生次数本身不决定捕获身份。沿原始相位合流实际帧链，同一
已关闭状态可继续遍历第二个关闭失败来边。真实链分歧仍拒绝。关闭完成
证明排除的不可抛比较来边，在帧深度、源码标记和接收者 Phi 校验中
使用同一边身份。测试分别覆盖帧操作抵消、外层帧持续减少，以及同一
可达来源相位上的不可达后继。
[复现、行为和成本](status.md)

## 2026-11-30 字段谓词与较早调用的实参归属

已核对归属的属性和实参可由同一个较早表达式执行。后续条件只需在已有支配
关系上确认原效果和该表达式均完成，不再要求每个内联操作另有临时变量。
候选用已回放的 UseId 找到内联根，仍校验原 Commit、源值存在性、异常安全
和可达性。在不同编译版本、优化级别和带 getter/异常的样例中采用同一证明。
已有物化结果缺失或可绕过原操作时仍不能利用该事实。
[复现、行为和阶段计数](status.md)

## 2026-11-30 共享模块的 Sendable 私有类槽

同步模块使用同一套原模块头和单写入证书。共享堆复用模块对象，隔离堆的
克隆从原始创建者取得模块头。输入证明域是类或 Hole。发布仍需要守卫绑定
到真实声明，初始化前抛出的 TDZ 不可消除。导出和同名私有槽不会共用绑定。
已证实的静态初始化器接收者独立使用 `this`。实例、静态成员、构造器和
后续回调无需增加拓扑或形状分支；另有槽写入时现有清单继续拒绝。
[运行时与证据](sendable-shared.md) · [真实记录对照](status.md)

## 2026-11-30 静态字段与箭头函数的接收者

静态字段的接收者和闭包捕获都可消费同一个已初始化的 ABI 接收者。
现有静态元素计划核对保存顺序，原始词法单元索引确定唯一写入，现有
函数族关系确定实际捕获和词法接收者继承。独立类作用域、可写捕获和动态
接收者继续遵循原作用域检查。支持先声明再读以及保存嵌在字段接收者中的布局。
[复现、行为和成本](status.md)

## 2026-11-30 Sendable 静态字段的泛型存储掩码

编译器对普通实例和静态字段统一计算 GENERIC 位。两种位置复用模块命名计划
中的类型声明；静态路径继续核对已有自有定义的键、顺序及初始化表达式，
实例构造赋值只为实例字段提供导入拼写。无需借用另一位置的值或增加运行时
声明。独立编译覆盖限定名、模块类型和导入，同名的两个位置保留各自的槽。
混合 GENERIC/TYPE_REF 仍是当前表示的缺口。
[Sendable 类型与验证](sendable-shared.md) · [定向证据](status.md)

## 2026-11-30 合成分支与提前捕获的延迟声明

闭包捕获的可见范围必须包含原始创建点，声明仍在首次存储处执行。终止分支的
布局可选择保持需要的后缀在原作用域。`ControlBuilder` 使用同一方法版本的捕获
约束、现有支配和终止证明选择续接，独立校验仍核对每条原边和真实词法引用。
两个候选侧都要求同一外层作用域、后缀有其它入口或另一侧可正常绕过时，现有证据
不足以采用该布局。条件极性、寄存器搬运、捕获者数和声明数不参与判断。已初始化的
既有等价用例字节一致，提前逃逸闭包在早退后仍观察 TDZ。
[失败点、行为和阶段计数](status.md)

## 2026-11-30 静态初始化器子函数的默认形参

子函数的创建位置不改变参数初始化的执行条件或原生签名长度。普通函数族
的默认参数投影在类作用域证明封存版本前运行，捕获边只在工作版本变化时
重绑定。签名独占的类名读取使用已核对的外来存储，函数体无须额外含同类
读取。原默认表达式的守卫、观察顺序、调用 ABI 和类绑定身份分别验证。
[复现、行为和成本](status.md)

## 2026-11-30 数组解构的元素取值与绑定

步骤正常汇合后可经纯寄存器或累加器搬运到达保留的绑定写入。步骤重放
核对每种取值、耗尽与抛出路线，并把消除的写入交给已有出口活跃性检查。
后续步骤仍使用已核对的缓存方法。打印复用已提交的绑定替换，要求下一条
有效绑定使用同一 Step 的结果，且中间没有其他有效语句。任意覆盖累加器
的复制和可观察搬运仍须通过各自的值与活跃性证明。
[复现、行为和成本](status.md)

## 2026-11-30 外层循环的词法退出与迭代器关闭

已证明的 `break` 跳出外层循环时，关闭后的物理目标仍可包含该循环的词法
离开事件。源码流中的 `FlowLoop::exit` 持有这份精确归属；循环退出验证还核对
事件属于同一个循环，并且单一正常后继是语句的实际续接。其它事件、同名的另一
循环及绕过词法环境的跳转不能充当退出。普通直接续接和关闭动作保持原核对。
等价用例覆盖 O0/O2、多个声明和两层关闭；未跳出外层的 `break` 需给出不同轨迹。
[复现、行为和成本](status.md)

## 2026-11-30 await 归一化的续接位移

条件分支和合成的无条件续接跳转具有不同起点。布局按真实相对位移
核对合成跳转宽度，越界时复用同一偏移表，以 pinned ISA 的宽编码
统一布置该方法的桥接。后续验证继续核对原边、拒绝重抛与处理器范围。
近、远、向后、共享及拒绝路径沿用同一续接证明，累加器可观察仍拒绝。
[位移边界、变体与样本对照](status.md)

## 2026-11-30 分相字段中的已证明数组区间

含条件值的对象参数仍须在原成员查询之后完整求值。字段的唯一存储用点可
消费同一份私有数组证明，包含原始迭代展开和长度游标。根覆盖沿已封口的
字段链访问其 RHS，发布和重验复用同一数组的原始步进归属。游标经过独立
的方程、逃逸和异常检查，父字段只将真正的展开及元素操作数当作源码叶子。
外部观察者仍阻止合并，重复成员读取与不同异常状态仍需原有证明。API 17/24
O0/O2 的异常、循环、多字段和成员替换等价变体与独立观察反例均已核对。
其他尚未纳入 `ArrayInitializationPlan` 的构造继续由其各自的证明约束。
[失败点、行为对照与阶段计数](status.md)

## 2026-11-30 普通边的空复制计划

`PhiCopies` 保留每个原始输入，验证身份根和并行复制后的值。真实控制
边可在树中由复合表达式覆盖，因此复制清点只要求有可执行动作的边
交出实际语句。`TreeEdgeFlow::Finish` 复用原计划核对普通空复制，表达式
生产者、迭代快照、关闭和异常动作仍分别验证。删除实际赋值或伪造身份
根仍拒绝。等价的多输入身份复制和控制流变体无需额外建图或匹配形状。
[复现、语义对照与成本](status.md)

## 2026-11-30 普通保护退出与迭代器完成入口

多正常出口的普通保护范围有时先执行词法退出或其他原始动作，再进入
迭代器关闭。`VerifiedCompletionPorts` 使用原始正常边和已有关闭入口表
核对两份证据是否相连。可跨越任意长度的明确正常续接，分岔、恢复和
异常边仍需其他证明。激活只选择原有完成求解；环境动作、多个迭代器
的关闭次序、有效载荷和异常优先级仍由独立原图与源码验证约束。
查找使用现有出边和绑定入口，最多查看两个原始退出的线性续接。
[定向样本、反例和规模测试](status.md)

## 2026-11-30 迭代关闭路线的快照与字段完成

关闭内部 catch 的槽仍需证明所在的同一关闭区域和用途。只在无原始
入口、出口端口且两端拥有同一已验证关闭归属时吸收其内部复制。关闭
路线的终点槽与原始中转槽分别核对，共用 `PlaceLoopStepStages` 的
入口和回边值证明。树流用真实关闭动作和到达定义验证每次保存。只把
具有唯一支配定义的局部拷贝追到原读取，再由相同绑定版本证明等值，
保留重写、复活或不同派发的拒绝。字面量字段的关闭保存复用字段操作数
后的既有暂存和校验。独立编译的嵌套、循环携带和关闭抛错轨迹通过，
显式内层 catch 重抛还有未覆盖路径。[复现、成本和对照](status.md)

## 2026-11-30 数值更新结果的异常暂存包装

数值发布与异常快照的正常完成包装可消费同一个原始更新结果。
`RootExpression` 已依据原始值、实际赋值和验证过的快照包装登记
精确结果定义。`NumericUpdates` 消费其赋值索引，继续核对发布槽、
原值、次数和暂存逃逸。使用未登记的包装或把不同来源赋给同一暂存
均不会成为发布。循环形状、增减方向及是否挂起不参与判断。
[复现、语义对照与成本](status.md)

## 2026-11-30 循环推进的异常快照

推进、结束标记和元素读取可以与普通循环体共用 catch。`for…of` 与
`for…in` 由 `PlaceLoopStepStages` 共用放置证明。对于入口保存过的同一
可用值，证明携带原保存；循环头 phi 仍须证明入边初值，并在回边刷新。
树校验按实际到达的快照槽与运行时值版本核对。该规则不要求每个槽都是
循环携带值。不同来源、异常派发及不可用值仍缺少放置证明。独立编译的
混合快照通过两种循环的行为对照。嵌套关闭重抛复用上述关闭路线证明。
[变体与同文件对照](status.md)

## 2026-11-30 嵌套循环的独占终止路径

一个边可以退出多层循环，且边上的终止路径仍应由直接发起的循环
词法拥有。现有退出收敛已经证明候选节点可被吸收时，对普通控制图的
直接终止复用原有单入口、返回或抛出索引，完整路径沿原边归到实际来源。
中间条件、第二入口、正常完成端口及保留的异常清理仍由原证明约束。
不依赖循环层数、转移目标或字节码布局。投影中的终止还需完成作用域
和清理次数的独立证明，`finally` 抛出的对照保留这一拒绝。
[真实记录、反例和规模对照](status.md)

## 2026-11-30 方法入口的等执行次数区间

普通值图沿原始工作块来边计算区间。方法入口还有未编码成图边的
`MethodEntry` 路径。块 0 即使只有一条显式回边，也可能在该回边从未
执行的情况下求值。`SelectionCorridors` 计入这个既有入口事实，供
普通选择放置和源码森林调度共享。它仍允许同一次迭代内的线性段，
并对复制、额外入边和异常使用现有验证。适用范围由真实方法入口和
原始边决定，与循环层数、谓词数量或块布局无关。
[前后对照与编译变体](status.md)

## 2026-11-30 短路决策共用同一个选择分支

复用同一控制计划中的谓词来边，与原始入边计数核对共享分支的完整
入口集合。集合相等时，复用支配区域事件覆盖证明。分支中的嵌套
字面量、调用、守卫按原所有者计入；未覆盖的事件仍须独立证明。
原始 phi 来边、调用接收者及最初的方法读取次序保持独立核对。
入口的数目无需固定，决策外部的入边仍缺少所有权证明。
[独立编译和真实文件对照](status.md)

## 2026-11-30 构造器实参之间的内层选择

实参之间的路径可能含前一实参或中间实参的求值，也可能穿过下一个谓词
中已有证明的选择。原条件只处理线性快区间。由现有 `OperandSelections`
区间证明读取原图、作用域、选择续接和效果顺序，遇到早期实参则核对真实
消费方及原有 `UseId` 顺序。只有已独立证明的当前谓词前缀可以内移，已跨
入谓词后无机会再内移前置实参。不同异常派发、活跃本地暂存或其他外部效果
仍须通过已有独立检查。无需由寄存器、选择数量或属性读取模式决定是否准入。
此证明覆盖相同派发下的可选链、空值回退及嵌套形式，尚不能解决老编译器
组合形状中的单实参拒绝。[变体、反例和前后对照](status.md)

## 2026-11-30 迭代取得与已保存的操作数

树结构遍历可能先访问续接，再访问写入可迭代值的分支或受保护体。
这只影响校验见证的登记次序。取得原始迭代器时仍核对语句位置和异常
派发；所有赋值证据及原始边复制收齐后，使用已有循环索引把原始
可迭代值与实际源码叶绑定对照一次。伪造绑定、跨域读取和完成协议
继续受独立核对。该变更不放宽编译器布局以外的其他限制，例如尚拒绝
的带标签关闭续接。
[成对验证与开销](status.md)

## 2026-11-30 迭代器关闭恢复的入边值

关闭回放从不同外部槽读出待恢复值时，只有两槽都保留模式入口版本，
才能沿原始前驱转送相等义务。异常入边使用提交前的寄存器，用到
累加器时须核对其来源。任一路径改写了版本或无法证明相等，就继续
保留活跃性义务。查询和出口活跃性共用原有原始边索引，既有单入口
复制事实和正常、异常出口验证也保留。寄存器号及合流路径数不参与
准入。逐关闭阶段的非统一版本和逐异常出口写入集仍是精度缺口。
[真实记录、反例和成本](status.md)

## 2026-11-30 类字段中的后置属性键转换

初始化器构建与最终语义复核共用现有的模块发布目标。原始操作数和
效果次序仍由字面量计划验证，只有确需保留后置转换的树才标记 ArkTS。
键名、导入来源、类是否引用自身以及编译所得布局都不参与准入。
[编译变体、输出和成本](status.md)

## 2026-11-30 迭代器关闭的多个正常出口

保留入口和各原始出口可以不同。复用关闭回放的标量值、执行推进与异常
派发，在原生解构留下的状态上验证完整的保留尾部。复用原有活跃性证明，
只允许原始出口中已死的值与保留尾部后的值不同。入口、保护区、异常快照
和累加器的检查仍独立进行。无需按固定寄存器、出口数量或块布局匹配。
[变异、行为对照及成本](status.md)

## 2026-11-30 静态初始化后的类值写入

原始 `StoredValue` 用途的归属沿用类的 SSA 值与初始化顺序证明。
只有已通过操作数校验的绑定写入记录才进入绑定发布验证。属性、
元素和其他动作沿已有初始化后的用值验证，核对 RHS 的对应关系、
动作的位置和异常边。两处消费使用同一份不可变的原始事实。
无需按操作码、属性名、分支数量或编译布局补充准入条件。
[变体、反例及性能对照](status.md)

## 2026-11-30 await 实参的异常暂存

同一 catch 快照允许已有暂存在 await 与其消费表达式之间延续。组合使用
原有派发与快照比较。发布用原有支配查询确认外层根只能在 await 的
成功恢复后取值，再由源码流独立检查恢复与抛出边上的暂存定义及执行
次数。实参数量、寄存器和分块不参与判断。需要本地暂存的状态改变
以及 yield 的显式 RETURN 路径继续沿原证明处理。
[编译变体、输出对照与反例](status.md)

## 2026-11-30 字面量表达式中需要独立放置的操作数

字面量表达式依赖分配后产生的语言值时，沿已有 SSA 用边查找其产生者。
产生者无法作为字面量内部表达式放置时，沿已有暂存路径保留原求值位置。
暂存仍须通过私有性、写入顺序和提前观察检查，独立表达式继续提交自己的
语义证明。效果顺序和支配事实由同一 `LiteralPath` 供重试前后使用。
运行时绑定种类、操作码、下标和块布局均不作为新增准入条件。
[夹具、反例及暂存发布缺口](status.md)

## 2026-11-30 分相回退臂的内层选择

用已索引的唯一观察和最终表达式根判断内层选择是否继续同一份求值。
先遇到任一先行操作数不会中止该证明。原有入边、有效复制、接收者、
操作数次序及异常派发分别核对。规则与拼接运算符、调用参数位置、
寄存器及编译分块无关。[编译夹具、反例及实测成本](status.md)

## 2026-11-30 调用区间内的选择前缀归属

前缀归属沿已有选择包含关系传播，由调用区间已经纳入的选择启动。早已完成的
选择可提供实参值，继续由自己的控制与绑定证明负责。调用区间内的选择仍独立
核对效果次序、前缀成员、原始路径及唯一归属。字段数量、条件类型、寄存器和
块布局不增加额外准入条件。[编译变体和定向对照](status.md)

## 2026-11-30 分相组合完成早期实参后的选择复核

已合成的早期实参可以通过原始 `UseId` 供外层调用的前缀验证使用。选择复核
在这一前提成立时发现新可验证的实参。调用与表达式组合各自验证选择间的原始
效果、异常派发和执行范围。运算符、选择数量和寄存器布局不参与判断。
[实参变体、前后对照及剩余缺口](status.md)

## 2026-11-30 字面量实参中的内层调用选择

普通流的字面量引用候选可包含尚未独立发布的选择。已有 SSA 消费者和字段
归属决定其外层实参，整段区间仍检查效果顺序、实际消费点、原始控制流和装配
字段。固定字段数量、成员键、运算符或分支布局不参与准入。已经独立保存且
另有观察的值照原证明保留。[等价变体、反例和成本](status.md)

## 2026-11-30 已组合实参的内层字面量暂存

字面量分配和使用其结果的字段各自保留原始暂存。已组合表达式的子项及
字面量的内联归属提供实际位置，原有字段前缀和 RHS 尾部继续承载各自的
暂存。组合层数、实参位置和字段数量不参与准入。独立验证折叠的只是已验证
的包装查询，仍检查每次写入、原有执行次数及抛出状态。[范围与证据](status.md)
记录真实失败以及控制、状态、结构变体。

## 2026-11-30 嵌套实参中多次保存同一异常快照

一致暂存阶段以原有派发和快照等式验证整个字面量区间。局部保存和共享
保存使用同一份已验证的操作数别名。发布以实际到达定义、输入值版本和
执行次数判断同槽覆盖是否等价。数组、构造器、普通包装共用这些验证；
具体指令、数组下标和实参数量不参与选择。[运行证据和剩余义务](status.md)
记录同因与状态改变的反例。

## 2026-11-30 原生字面量中的一致异常暂存

原生字面量的放置失败可在已有异常暂存事实时尝试一致暂存。重用同一张图
和可用性证明。字面量的分配、字段归属、外部叶可用性、事件与异常顺序仍
各自验证。数组缓冲区、字段数量、操作编码和基本块布局不参与选择。
[代表变体、反例和成本](status.md) 记录验证范围。

## 2026-11-30 嵌套选择读取谓词快照

分相选择以快照实际首个消费点确定赋值及其依赖项的执行归属。已有
快照证明提供该消费点。嵌套分支发现、前缀归属和闭合检查共用这条
查询，仍验证每个真实用途、接收者、原始异常派发和边复制。
适用条件没有加入固定前缀长度。现有深层选择发现仍有实现缺口，详见
[AiConfig 的等价探针与反例](status.md)。

## 2026-11-30 同一谓词的并列选择

前一个选择的值可以跨过后一个选择，再由两者共用的 eager 表达式
读取。同一语法根和实参归属仅用来提出候选，连续执行的区间、可用
性、接收者、每条 Phi 输入和异常顺序继续由已有证明核对。多次观察
的值仍使用已证明的保留存储。这一机制没有固定的兄弟选择数；
较早完成的有副作用转换、额外中间事件及保留边仍各自需要证据。
[样本、变体及回归证据](status.md)。

## 2026-11-30 嵌套字段的异常暂存

异常复制组提供原 Before 入口和写入槽，属性放置提供实际求值位置。
右值内的读取和字段定义可有不同的异常状态。若嵌入右值的暂存可以在右值
求值期间写入状态，字段定义的暂存尾部必须位于右值完成之后。结构只用于
定位合适的语法承载点，独立发布校验继续验证写入私有性、原边到达定义、
异常派发和执行次数。当前右值入口承载只覆盖普通数据字段，计算键与原生
命名仍待各自的求值位置证明。[样本、验证和剩余范围](status.md)。

## 2026-11-30 经过其他表达式读取字面量

字面量的实际使用点和求值形状共同决定是否可借用已有事件区间。字面量
已经归属给 eager 操作数且无快照要求时，读取属性等包装表达式可进入同一
区间检查。直接实参和赋值保持原证明。任何额外观察、未归属事件或异常
状态差异仍拒绝组合。[顺序修复记录](status.md) 给出等价变体与行为对照。

## 2026-11-30 耗尽边进入另一自然循环

循环内部的节点归属和退出边的正常续接分别检查。协议已有的耗尽边指定
进入后续控制区域的路径，通用退出扩展据此保留实际边。该边进入另一
自然循环时，不能借此把目的区域并入当前循环。关闭、边复制和后续循环
入口验证继续运行。[顺序修复记录](status.md) 记录对照、边界与构图次数。

## 2026-11-30 分配前的合流值与分配后的数组字段选择

已证明的选择快照和实际字段使用点提供共同归属。分配后才合流的字段
复用分配前已可用的合流值时，若一个字段无法取得原生归属，同一数组中的
其他字段也需给现有保留提交证明留出原位置。分配前已完成的字段选择
没有这项依赖。作用域、私有性、原有索引提交与异常顺序继续独立验证。
[顺序修复记录](status.md) 给出编译变体、反例、前后源码和构图次数。

## 2026-11-25 选择表达式之后的字面量实参

1. 第 9,213 条和独立的 O0/O2 样例均可在 `kLaterEvent` 复现。普通内联
   归属只沿实际使用边，后续实参的内层数组和定义已由字面量证明接管，
   两份证明在调用边界缺少连接。早于选择的同类实参已有完整的字面量区间
   路径，前置对照在旧构建能够导出。
2. API 12 和 API 18 的编译样例覆盖条件选择、可选调用、空值合并后接
   数组、对象、展开、构造器和多个实参。等待和 `catch` 保留正常及异常
   出口，替换成员的副作用仍由原获取的引用承接。对照和旧版拒绝见
   `tests/integration/later_literal_arguments.mjs` 与
   `build/review/ordered-9213/regression-red.log`。
3. 后续实参中的事件须属于完整的原生字面量，并且分配的实际使用边已内联
   到后续实参。阶段走廊仍检查原执行顺序、边复制、作用域和异常派发。
   O2 的可选调用再取空值回退通过；同构 O0 在更早的选择前缀保留两条复制，
   一条同时供第二个空值测试和原合流边读取。首次保存的分配与这些边的对应
   尚待证明，见 `build/review/ordered-9213/trace-keep.log`。
4. 前缀和后续实参查询共享 `IndexLiteralReferences` 的成员及实际使用边。
   事件重放仍由同一阶段走廊逐一检查。索引每次验证按需构造一次，后续
   实参每事件执行常数次索引查询，复用原内联路径检查。

## 2026-11-25 成员实参内短路右侧的测试与保留值

1. 第 8,816 条和独立编译的 O0/O2 样例在旧构建都留下成员引用临时值。
   在普通流中，选择区域已覆盖短路的所有标量谓词，但联合读取索引只把
   首个谓词接到最终合流值。右侧 `?.` 的值同时被测试和沿原边保留到 `??`
   的合流，索引停在右侧谓词，无法核对这两个已发现的前缀域。
2. API 12 和 API 18 的 O0/O2 变体验证短路左侧对照、右侧、四个谓词、
   `&&`、计算属性、迟调用闭包和后续实参。单独的可选链或空值回退已有
   独立正例；旧版可完成左侧和单独选择样例。
3. 已发现完整选择区域且标量谓词已归属于该区域的情况可直接复用。
   `short_circuit_reference_prefix_test` 对照原始源码的 getter、转值、
   抛错、非可调用属性、成员被替换、接收者及事件顺序。混合极性的区域如
   `(a || b) && (c || d)` 在实参中仍可能停在更早的条件作用域发现，带
   `try` 或 `await` 的代表样例则进入单独的异常阶段投影，仍待验证。
4. `FindSelectionExpressions` 负责标量谓词与合流值的归属。联合使用分析
   现在接收完整的谓词集合，构建器和验证器共享索引。求值区间、保留边、
   属性读取和接收者仍分别经过原有验证。额外遍历按已归属谓词数线性增长。
   实验见 `build/review/ordered-8816/trace-routes.log`、`regression-red.log`
   及 `range-comparison.json`。

## 2026-11-25 迭代器与普通 try 的多个词法出口

1. 原因可复现。第 8,376 条和四种独立样例的 O0/O2 在旧构建都先遇到
   `kMultipleExits`。迭代器已经有关闭证明，剩余普通异常区却沿用了原始
   IteratorClose 激活查询的单续接要求。单独改用词法出口后，真实记录在
   迭代次数校验报告 `kAdvance`，其支配图漏掉了词法投影的显式转移。
   两阶段清单见 `build/review/ordered-8376/` 的 `baseline/manifest.json`
   和 `lexical-enclosure/manifest.json`。
2. 普通 try 位于迭代前、迭代后、迭代体内或另一个 catch 的保护区时，
   都能触发这个交接问题。三个标签分支及正常退出保留各自的赋值和尾部调用。
   `tests/integration/for_of_lexical_exits.mjs` 覆盖四种相对位置、空迭代和
   多轮迭代，以及获取、推进、受保护调用、关闭抛错和原异常优先级。扩展用例
   核对保护区内等待返回及拒绝时的多出口，也覆盖原生异步迭代与同步迭代包装。
3. 已经取得协议归属的投影中，保留的普通异常区都可用同一词法出口机制。
   原始关闭多出口仍由完成端口检查协议归属、关闭顺序及每条恢复边。
   `completion_ports_ordinary_try_test` 和转发关闭用例继续核验真实关闭的
   多出口证明。尚未取得协议归属的原始控制诊断仍依赖独立的关闭激活查询。
4. `ComposeExceptionLoops` 负责原始边和词法出口的对应。支配、循环发现及
   迭代计数共同读取同一份分析邻接，按源节点顺序合并已证明的转移。真实边的
   标识继续用于耗尽边对应与诊断。控制发射仍使用原词法所有权。新增投影的
   时间与空间都随节点、原始边和出口数线性增长，移除了校验前重映回边的数组。

## 2026-11-25 多个迭代器协议共享外层处理器

外层处理器范围的存在性用于完成路径的边界分类。同一个 catch 可执行多个
先后或嵌套的迭代器，各次关闭仍保存实际协议、原始进入边、待完成值、关闭
状态及续接边。完成端口的校验重新推导处理器存在性索引，错误标记继续拒绝。
实编译用例覆盖进入共享 catch 后正常耗尽、首轮或后续轮次提前结束、关闭
抛错和接收者身份。

## 2026-11-25 合流值作为内层成员调用的接收者

成员读取的基值和显式 VM 接收者可经不同的 SSA 复制到达同一个调用。
对已有原生 Reference 归属的属性，候选统计直接比较 SSA 身份，必要时
使用同一份按方法计算的身份索引。统计只保留实际基值求值，校验仍核对
原始接收者身份、属性查找、可用性及异常顺序。合流输入统计也跳过已经
证明可省略的纯操作，保留实读和异常快照。两处都不改变原始复制的来边。

实编译覆盖命名及计算属性、选择值的额外真实读取、API 12 beta3 和 API 18
的 O0/O2。把内层调用的接收者替换为另一活寄存器后仍拒绝。
有额外条件臂的 `(list ?? (flag ? fallback : [])).map(callback)`
在 API 12 beta3 O0 仍需要合流族的完整区间证明，复现见
`build/review/ordered-8173/more-arrivals.log`。

## 2026-11-25 处理器范围与分散的续接传送块

推断 catch 连续范围时，所有从该处理器可达的实际操作仍参与范围计算。
连续末尾的复制和跳转也留在范围内。物理间隙之后只有无异常、无语言效果
的寄存器及累加器复制、无条件跳转或空操作时，保留原 CFG 传送边，由控制
投影核对 SSA 输入、续接点与所有权。这样可避免把间隙中的其他分支包含在
catch 内，也不会移动属性读取或调用。异常派发和普通入口继续独立验证。

覆盖两个 catch 的四条交错复制路径、额外拆分的控制块、三种动态版本和显式
范围对照。将分散块的复制换为可抛错全局读取后仍拒绝跨范围输入。只有连续
范围能够容纳实际操作时，现有树表示才可承接边上的传送。

## 2026-11-25 调用实参内的条件值直接进入外层合流

对象字段在条件臂中使用可选链及空值回退时，链的结果可沿原边直接进入
外层条件的 phi。此时空值回退的分支可能只有外层 phi 的部分覆盖，不能
单独成为完整的选择域。外层成员引用已证明读取、接收者、各字段和调用的
效果顺序，但此前校验局部前缀要求先提交这条合流，导致两份证明互相等待。

引用恢复沿已索引的条件包含关系提供外层选择。前缀仍用同一套求值区间
证明，且只在已验证的保留边指向直接外层选择的原始 phi 时，使用这一归属。
所有局部区间检查完成后一起提交，独立校验重新核对包含关系、保留边和原
操作序列。无需针对字段数、块布局或模块读取模式分支。

两字段惰性导入、三字段普通导入以及 API 12 beta3 和 API 18 的 O0/O2
均有实编译回归。未经修复的 O2 惰性导入在同一个跨区域成员读取条件下拒绝。
运行对比涵盖 getter 抛错、实参重新安装方法、空值和有效的假值。原记录
还涵盖远程资源跳过模块调用、首次创建以及延迟生成参数。不同外层合流或
未经验证的保留边仍需完整的独立证明。

## 2026-11-25 同一保护范围中的多个异常入口

锁定 Ark 运行时的 `Method::FindCatchBlock` 从文件中的第一个匹配
保护范围取首个处理器。异常流保留原 TryId、HandlerId 和派发地址。
区域构建一次解析首个处理器的边界，推导长度和嵌套时共用该结果，并用
原始图重放派发和正常入口。后续表项不另建 catch，普通分支仍能到达
这些地址。解码和派发继续验证所有异常表项的边界和容量。

用明确或推断长度、两个后续入口及文件顺序变化核对所有权。后续表项地址
分别落在首个处理器内部和共享续接点。相同保护范围若被编码为独立的 try
记录，仍需各自证明有效的派发、处理器长度和正常所有权。实编译探针
`build/review/ordered-8061/shapes2.abc` 的方法 390 在这类独立记录的
范围合并处仍拒绝，原始范围和入口由同目录的 `regions` 工具可复查。

## 2026-11-25 组合表达式与迭代耗尽的续接位置

循环控制校验需要把未写出的表达式关联到原操作，才能验证普通耗尽
续接点。词法守卫等组合会追加来源，第一项始终保存上一层表达式锚点。
失败诊断沿这条有界链定位原操作，同时保留完整来源。原始耗尽边、异常
保护范围和续接点的归属仍由已有控制证明负责。正常树校验不增加扫描。

独立样例覆盖耗尽后直接使用已检查的模块值、将结果嵌入谓词、循环内提前
返回和关闭失败。实际记录核对尾部成员查找、接收者与异常顺序。续接位置
仍须能从原 CFG 核实，组合锚点只提供诊断入口。

## 2026-11-24 用户 try、成员引用与关闭快照

外层用户 try 和原有循环保护共用关闭事件覆盖证明。全体成员落在保护区内
可直接通过。若有尾部跨出，复用已证明无语言效果、无异常且最终离开原关闭
切口的传送路径。获取、推进、实际关闭事件和原 handler 的对应仍须核对。

条件表达式内的异常暂存若属于成员调用的 callee，把序列接入成员基值。
该位置在原属性读取之前，同时保留原 Reference。树校验从真实调用、成员
基值和原异常边独立恢复暂存，复核每个写入。嵌套暂存一次压缩到实际值，
每个操作数只查询一次。多份原始暂存聚合到同一源动作时，仅在 SSA 值一致、
其中一份支配另一份、且同一私有绑定的动态读取版本保留时承认等价。最终
到达写入须继续由预期写入支配。

真实记录测试覆盖耗尽、成员读取或调用抛错、关闭查找或调用抛错、成员
接收者、关闭与原异常竞争，以及关闭失败后仍使用已选中的行。另核对旧回调
中 nullish 短路和 catch 捕获的实际对象实例。跨越保护边界的可观察操作、
不同动态迭代的绑定版本及存在中间写入的路径仍须通过原有证明。

## 2026-11-24 前向标签中的局部值区域与迭代器关闭后的共享写入

切开循环回边后，同一份前向布局可以包含结构化的局部值区域。构建器用
多入口支配和后支配挑选候选，以原图边核对入口与唯一续接点，再用现有
结构化构建器处理区域内部。嵌套退出的锚点和目的地参与边界分析，源端、
锚点和目的地都保留在外围。独立校验重放原始边对应、局部树和外围标签，
选值仍须核对自己的 SSA 输入、求值归属、事件顺序和异常去向。多入口、
三个嵌套退出、块拆分、编号反转、外部边进入分支、200/201 和几何规模均有
回归。当前候选选择优先收缩互不重叠的最内层区域，更外层的组合区域仍可扩展。

迭代器关闭的多个原始转移可共享一份关闭后写入。用带路径压缩的并查集
累积有共同出口的转移。合并须核对迭代器身份、恢复动作及目标和原始平行
复制的等价性。入口边上的写入由独立的树序列校验核对，保持在关闭之前。
`FloatViewManager` 的实编译回归核对了耗尽、命中、短路跳过调用、关闭
查找抛错和原异常优先级。外层标记式 `continue` 跨出多层 try 的四种 API 18
O0/O2 探针仍在更早的完成端口入口或覆盖证明处拒绝。

## 2026-11-23 展开实参里的成员引用和选中接收者

数组构造计划提供每个步骤的值使用点。引用计划沿唯一的实际使用边把
已保留的求值根接回该使用点，并在整个成员调用区间核对求值顺序。
私有数组的固定索引定义使用与位置移动相同的资源失败证明。它的值求值仍
参与区间检查，展开迭代与计算键转换保持有序事件。

条件值作为内层成员的基值时，只有已找到外层引用实参归属，且 SSA
证明该值正是成员调用的接收者，才从选值计数排除重复传送。独立的树操作数
校验核对条件表达式由该成员的实际基值使用点拥有，再核对接收者身份。
普通独立选值保持已有布局。条件、存储元素、嵌套调用和展开通过相同的
使用边索引连接，无需按分支数或调用名字加规则。多级可选链再接空值回退
的成员展开仍待组合其内部条件区间。

## 2026-11-23 普通流中晚合流展开之前的私有数组前缀

分配位置证明复用原来的值身份、支配和活跃使用索引。候选必须确实依赖在原分配
位置不可用的合流值。选择新位置时，所有合流定义必须已经可用，所有移动的前缀
写入必须先于该位置，且任何真实读取、传输或逃逸都约束该位置。只移动新分配与已
验证的普通数组自有索引定义。写入已有值，值的求值位置与其他可观察事件保留。

固定 ISA 中的缓冲数组复制以及新数组的自有索引写入依赖资源失败排除合同。
索引写入使用 `RuntimeStOwnByIndex` 的数据属性语义与 `IndexedArrayElement`
的操作数核对。可重复位置、较早观察、一般属性设置、计算键及迭代步骤沿用原有
约束。按支配位置排序前缀写入，重映射后复核 SSA 可用性，再由数组计划独立核对
游标、逃逸和效果顺序。无需按元素数量、寄存器或块布局选择路径。依赖和用法索引
为原有共享扫描，额外前缀排序为 O(W log W)，W 是候选写入数量。

成员调用中的展开还有独立的引用求值义务。`ResultData` 已通过数组初始化证明，
在原始 PC 151 的调用处仍需核对成员读取与原始接收者。分相控制实验也保留拒绝，
原因是条件选择、谓词读取和数组事件尚未形成同一已验证的求值区间。

## 2026-11-23 延后复制的条件实参

同一个参数寄存器复制可能出现在后续条件实参已经求值之后。分相选择的
`phase_transports` 已经绑定复制、唯一实参使用、原始 phi 和条件分支。
传递组合在使用点回放该分支的原始合流，仍检查原事件区间、执行次数和
异常状态。构建和独立验证使用同一查询。它适用于所有经过该传递组合的
操作数，包含构造器和嵌套调用内外的操作，检查为常数成本，没有新增候选扫描。
被其他参数区间拥有的原始前缀仍由此前的证明负责。

API 12/18 O0/O2 覆盖二到四个条件实参、具副作用的前后实参、计算成员、闭包、
算术、挂起、异常和 finally。固定 Ark 前端的抛错 finally 在本例依次触发三个
原始清理位置，桌面 VM 对原始 ABC 及复编译 ABC 均验证了次数和异常身份。
带额外作用域的谓词前缀，以及一些多分支嵌套普通调用，仍需各自的选择归属证明。

## 2026-11-23 条件展开与成员引用的求值区间

普通选择恢复用数组计划中的原始语法操作数绑定条件结果。只把同一个数组步骤
的真实使用点接入成员调用，保留合流入口、原始边和唯一消费关系。私有数组的原
事件成员由现有字面量视图提供，候选构建和独立验证在原使用点合并前缀、选中
操作数和当前步骤，并检查整个区间是否相邻。仅资源失败被源合同排除、且无其他
可观察效果的私有分配可跨越条件操作数。迭代、成员读取和异常事件仍按原顺序
计入。游标并非语法操作数，由数组计划原有的私有性和对应校验约束。

此次恢复不依赖选择深度或出口数量。数组成员按索引访问，每个原始事件在区间
中访问一次。O0/O2 用例覆盖多级可选链、三元选择、计算键、普通数组实参、尾随
元素和尾随展开，也覆盖 getter 抛错、迭代抛错、选中实参中替换成员及原始接收者。
已有带异常区和闭包的数组测试保持独立验证。前置迭代后接条件展开、选中元素
先于后续展开以及可选链接空值回退仍存在独立的数组初始化或组合缺口。

## 2026-11-23 私有数组与成员调用的实参归属

对象字段和已验证的数组初始化步骤都能沿唯一的外部使用找到成员调用。
实参索引复用现有构造计划的拥有关系，排除该构造步骤的隐式目的数组引用，
保留外部观察和别名后的唯一性检查。嵌套操作数使用已有唯一消费者。
索引只供候选发现，每个构造步骤访问一次，实际移动仍须证明效果、异常和执行次数。
测试覆盖数组元素、展开源、嵌套操作数、缺少构造证据和数组逃逸。

`HCFeedbackActionSheet` 的展开源由多个控制出口完成。普通选择发现已覆盖这些
出口。当前选择消费者只接受普通操作形状，数组构造的展开源来自另一份已验证的
初始化计划。把该源临时作为候选后，成员调用的区间仍无法穿过数组构造。
两处应消费同一份构造计划中的语法操作数和完整事件区间，统一支撑数组元素、
展开、嵌套构造及外层各类实参。数组游标、共享存储和可能改变异常或副作用
先后顺序的路径仍需要独立检查。O0/O2 复现和真记录均尚未通过。

## 2026-11-23 检查型读取与条件实参的证明交接

检查型读取复用原来的读取和 guard 对应关系。该组合完成一个原始 phi 输入时，
条件实参回放使用更新后的归属重新核对可选分支、接收者、实参顺序及异常去向。
可以在已有选择仍有完整证明的条件下同时接纳新选择。候选若改变已有归属，释放
候选暂存，复用已发现的区域，只回放原来的选择，保留独立成立的内层调用修复。
普通检查型组合无需触发这次发现，回放次数不随分支或实参数增加。

独立例覆盖两路和连续检查、可选调用、条件表达式、短路、闭包和挂起。验证
未初始化闭包跨过可选调用时跳过检查，执行该分支时保留 TDZ。另测已有选择
围绕内层条件调用的情形，确认候选冲突不会撤销独立成立的调用证明。

## 2026-11-23 Ark 计算属性的延后键转换

计算键的表达式仍先于右值。`DEFINEFIELDBYVALUE` 在右值成功后才转换保存的
键，并把转换异常交给原定义操作的处理器。键转换和右值都可能被观察时，
字面量证明把该定义标为延后转换。它复用原有拥有关系、求值区间、异常和逃逸
校验。树校验逐属性核对该标记，输出通过既有模块制品路径自动选择 `.ets`。
固定 Ark 动态前端的 `ObjectExpression::CompilePropertyWithInit` 与
`RuntimeDefineField` 保留同一顺序，无需宿主绑定。

标记只为实际需要的函数分配，每操作一字节。构建和独立校验各复用一次既有
字面量遍历，打印从属性直接读取。API 12/18 O0/O2 的桌面验证覆盖 getter、
用户转换、计算值或转换抛错、多个属性、重复键、符号键、`__proto__` 和成员调用。
生成样例进一步往返验证了闭包、类、循环、嵌套字面量、`await` 和 spread。
条件实参的字面量内合流及 O2 生成器有独立的源码树缺口。

## 2026-11-23 计算属性的键转换及调用实参

键表达式的原有求值位置由字面量嵌套及效果顺序证明保留。`DEFINEFIELDBYVALUE`
在取得值之后转换键。生成的普通对象字面量在右值前转换键，因此须证明其中
一端没有可观察行为。已经取得的右值用原有可用性证明，一次读取保存值。
已知原始类型的键复用属性访问的无用户回调转换证明。其余情况下沿已归属的
右值子树自底向上检查所有节点，要求无效果和语言异常；内联子节点参与传播，
已保存输入保持原有求值位置。仍可能执行用户转换的键和有可观察行为的右值
组合要求保留 Ark 定义操作里的转换时机。

同一套字面量定义分类服务规划、校验和可观察用点统计。原生初始化里的隐式
接收者由字面量拥有，计算键、右值和外部观测仍独立统计。条件路径、getter、
抛错、重复使用对象及 spread 调用实参通过 O0/O2 对照。转换顺序只在需要时
为每个操作保留一字节，在原有嵌套遍历中串接子树事实。

## 2026-11-23 惰性请求的间接导出

普通和惰性再导出都依据模块请求及导入名解析活动绑定。惰性请求通过同一
请求、同一导入名的既有本地槽写成 `export { local as name }`。锁定的 Ark
前端将它还原成间接导出，并保留 `import lazy` 的请求阶段。导出别名、默认
导入、相同绑定的多个导出名及多个惰性请求共用此规则。名字相同而请求不同
不能证明绑定一致。缺少对应槽的间接导出以及惰性命名空间或星号导出仍待
验证可表达语法。

仅在存在惰性间接导出时索引已有惰性导入。按请求、解码名和槽排序，逐导出
二分查找。空间与保留名称字节数及导入槽数成正比。O0/O2 对照检查请求阶段、
导入槽、间接导出及星号导出表，包含与普通再导出混合的情况。反例交换默认
导入的请求而保留原导出请求，验证名称匹配不足以发布源码。

## 2026-11-23 展开构造中的迟到选择

普通可用性和直线效果边仍验证不含选择的操作。晚到选择只在原始消费用点
登记，分阶段求值用同一份选择证明拥有分支、保留值、真实复制与合流。
字面量检查在相应合流处验证两个阶段之间的间隔，逐个消费原事件及原异常
状态。独立数组和调用实参共用这份验证。纯拆块、寄存器分配和选择数量
不决定准入，语法组装的拓扑顺序不决定实际执行位置。

O0/O2 验证展开前后的选择、选择迭代源、同级和嵌套数组，以及 getter、
迭代、默认调用和接收者的原顺序。数组自己的存储与 cursor 仍须通过私有
构造验证。异步挂起位于选择内部和部分嵌套选择仍有表示缺口，保留拒绝。

## 2026-11-23 异步状态身份和原生迭代器读取归属

异步状态的身份来自进入指令的成功定义，经寄存器、累加器复制和 phi
传播。分阶段流记录异常发生时的寄存器和新捕获的累加器，恢复边延续
挂起前保存的帧。分析只改写所有可达输入都具备同一身份的读取，保留复用
槽里的普通值。复制链大小由存储和事件图决定。发布前仍验证异步包装器、
私有状态作用域、参数编码及异常表重投影。

求值规划及重放从同一个迭代器关闭证明判定原始复制的可观察性。具有完成
端口证明时，保持在真实用点、phi 输入和完成载荷登记上的需求。无完成端
口时，仍要求被吸收复制的结果属于已证明的私有状态。带效果的运算和源
码中的真实读取继续参加求值计数。

## 2026-11-23 await 拒绝路径的跳转与共享

异步函数的恢复分派可以通过任意方向的无条件跳转到达重新抛出。
相同的恢复结果寄存器和原始异常派发才允许将该路径归一到现有局部协议。
普通续接仍跳到原始普通目标。跳转终点跨等待点缓存，只有失去所有原始
入口的已证明路径才删除。普通边、恢复边和异常处理器入口都可以保留
共享的原始尾部。源码位置分别保留等待、重新抛出和普通分派的原始位置。

同步及异步生成器的续接仍由生成器归一化负责。异步生成器的显式 await
仍只接受其现有的局部协议，需要为非相邻拒绝路径接入统一的原始边和位置
映射。纯跳转之后的抛出识别依然依赖现有的结果加载和重新抛出语义。等价
复制或其它恢复分派极性需要先证明相同的值流和异常流。归一后的分支编码
目前继续使用原宽度，无法重新编码的布局仍会产生类型化拒绝。

## 2026-11-22 变量数据流及模块导出表的存储寿命

变量流图在缓冲区扩容时保留旧、新容量的重叠峰值。旧容量由本次构建
计费时，在迁移完成后返还。已由调用者计费的转交缓冲区保留原有的
保守准入。活跃性、可观察需求和稀疏值状态共享按程序点与绑定分组的
按需位图。传播、异常完成、生命周期和可观察需求根仍使用原方程，
发布顺序仍为程序点及绑定编号。状态索引构建结束即释放临时集合；
转发只需保存同一绑定的规范程序点。需求及活跃性调用方保留实际结果
容量，同时记录各自的构建峰值和工作。

位图按占用的字分配，无预分配的程序点乘绑定矩阵。每次查找或插入
占用字需要 O(log W) 工作，其中 W 是已占用字数。展开的存储和工作
仍与实际发布事实数成正比。模块导出表由解码器报告实际保留容量，
解码 scratch 受记录余量约束。测试覆盖多字活跃事实、200/201 和
400/800 段、精确内存不足反例，以及导出上限等于记录上限时的源码一致性。

## 2026-11-22 跨循环共享的退出续接

不同词法作用域的原始出边可跨出同一个外围循环，并汇入同一个续接。
退出归属已知时，将这类唯一可区分的共享续接保留在外层，外围循环仍
可吸收只由自己进入的出口前缀和提前返回。已有显式退出约束和保留
完成值的要求优先。多个候选相争时使用原有续接求解。

前向标记块的构建与独立校验使用和结构化循环相同的退出分析，
由原始边、循环作用域及前向续接验证每条跳转。候选发现随既有出口
索引线性扫描。验证覆盖多子循环到同一尾部、旁路提前返回、
被篡改的出口，以及 200/201 和 400/800 子循环规模。

## 2026-11-21 以支配关系恢复只在退出路径执行的循环

自然循环的回边成员不会包含仅在退出路径上执行的循环。原始循环发现
保留循环头的支配区间。出口归属仍不一致时，使用这些区间一次推导
支配兼容的词法父循环，再由既有完整前驱计数分配路径上的基本块。
已有天然嵌套约束参与候选校验。最终控制验证仍逐边核对循环入口、
公共续接和跳转目标。整个推导与寄存器、PC、分支数无关。

按支配顺序遍历循环头需 O(L) 工作和空间，之后复用已有退出计数及
验证。原判定能确定出口时使用原布局。覆盖多层分岔、共享后续循环、
分岔链和外部入口反例，以及 O0/O2 实编译的早期返回、外层跳转与
异常顺序。200/201 及 400/800 分岔链验证工作量增长。
共享尾部存在独立入口时，不能用同一支配规则把它归给任一内层循环。
已投影的 try/catch 需要自己的原始入口及异常边对应证据。

## 2026-11-21 原生枚举耗尽进入外层循环

`for…in` 和 `for…of` 在树流校验中共用耗尽边归属。读取已证明的原始
耗尽边及该边在分支上的投影，只将该分支上的同边合成跳转交给原生循环。
自然耗尽既可离开内层循环，也可直接回到外层循环。显式跳转、正常尾部、
边复制和异常派发仍由各自的校验消费。每个耗尽点需要常数工作，移除两次
合成节点扫描和 `for…of` 的按边临时索引。

O0/O2 执行对照涵盖内外 `for…in`、外层 `while`、带公共尾部的 `for`、
内层 `for…of`、显式 `break`、空输入、采集和循环体抛错。显式外层
`continue` 的 O0 源码放置，以及 `for…of` 同时包含内层 `break` 与
外层续接时的 O0 源码放置，仍有可复现的独立缺口。

## 2026-12-03 枚举异常进入外层迭代器关闭

`for…in` 的获取和推进保留各自的原始异常边。若原目标是外层
`for…of` 的原生关闭，枚举复验读取已核对的关闭入口。透明重抛由
协议转发复验解析并记录，枚举按同一原退出、物理 handler、源事件
和终点核对已有记录。物理 catch、原生关闭、透明重抛的原始效果、
完成值、异常顺序和接收者各用自己的证明。编译器分配不同寄存器、
增加第二个枚举或在同载荷路径增加重抛层时，仍查询同一结果。
有可观察效果的用户 catch 需要独立处理。将错误替换后继续抛出的
catch 保留其作用，吞下错误并继续执行的嵌套 catch 仍有输入证明缺口。

## 2026-12-03 交叉异常范围中的词法清理和继续派发

异常表的文件顺序决定实际选择。交叉范围的诊断可以触发现有
caller-cleanup 重放。清理的所有退出须由原 SSA 证明重抛同一对象到
函数外。保留编码范围的并集覆盖原抛出指令时拒绝，包含原先没有可达
输入、在去掉遮挡后才会变为可调用的 handler。工作体保留原编号，
原范围和 handler 仍由唯一解码记录提供。同步与已证明的异步运行
使用同一条件。清理有可观察结果、共同结果走另一个本地 handler、
或环境帧在重抛后仍可见的路径保留原有独立证明。

## 2026-12-03 决策中的原生数组解构

条件可承载逐个求值根，但数组解构的获取、推进和关闭由同一语句表面
拥有。只要已验证数组协议的根需要留在条件路径，借该决策已有的语句
控制表示。短路未进入时仍跳过其获取，已经进入时保持原 setter、
关闭次序。目标引用稳定性由语句表面验证。此处只依据已有求值根选择
控制表示。条件返回原 iterable、从嵌套条件再读取它，以及 await 前后的
执行路径均有独立运行轨迹。object-rest 邻接缺口仍由其求值和所有权
证明负责。

## 2026-11-21 嵌套字面量的跨块操作数

对象和数组的原始操作归属均由嵌套字面量证明提供。对已归属的操作，
普通分阶段表达式组合保留字面量证明使用的依赖关系和外部值存储。
字面量之外的融合仍按唯一消费、可用性、效果顺序与异常对应检查。
将另一个生产者接到已归属的表达式，由独立求值校验拒绝。

新增判断是一次既有归属索引查询。O0/O2 对照包括循环中的对象、混合
数组和对象、捕获闭包、外部别名、键强制转换和异常。此规则覆盖已有
字面量证明的所有操作数角色，构造内新增内联需要由字面量证明提供。

## 2026-11-21 case 直接进入 switch 后续接

比较成功可以进入普通 case 正文，也可以直接进入已证明的 switch 后续接。
后者的 case 只拥有原始匹配边的并行复制和 switch 退出，公共尾部由外围
控制拥有。实际贯穿仍依据原边和下一有效 case 的顺序校验。多条直接退出
与普通 case 的退出可以同时汇合，且每条匹配边仍精确关联原始 PC 和复制。

普通控制投影增加每个 case 和原始边的常数工作，复用既有出边端口和作用域
校验。O0/O2 验证多路空退出、值汇合、早期返回、外层分支、循环和闭包。
异常控制投影中的同类 case 贯穿仍需补齐拥有证明。测试未匹配分支已有的
空复制要求属于当前源码放置范围。

## 2026-11-21 迭代完成路径的活跃值

自然耗尽、多条 `break` 和关闭失败可以抵达同一个原始汇合点。按已验证的
入口、完成结果和原始边确定并行复制的归属。保留原 `break` 的多种关闭结果
只有在目标与 SSA 传输一致时才共用源码续接。标签块承担源码放置，原生
`for…of` 承担关闭。完整关闭关系允许排除不可达边，失败调用的异常派发
继续由原证明负责。

同一机制支持任意数量的退出、复制和透明 try 退出端口。在复制准入后，
图与关闭端口以索引扫描，等价检查按各不同边的有效复制数量排序，空间与
原图及复制规模线性相关。相关验证覆盖耗尽、多个 `break`、同轮
`continue`、内层跳出、关闭返回原值或原始异常。有活跃复制的多阶段关闭链
以及关闭结果需要不同复制的情况仍须各自证明确切的源码续接。

## 2026-11-21 循环正常继续与零关闭入口

一次独立的迭代边界证明为每个 protocol 保留 advance、耗尽、value 及
原自然循环头。关闭推导、区域投影和求值身份共用这些事实。忽略不可达
相位的 SSA 读取；无可达关闭入口时，从 value 的成功 Commit 重访原始
相位并区分仍在本轮的捕获、正常回边和离开激活的完成。允许本地异常被
任意已证明的处理程序吸收，保留该处理程序。可达关闭仍需原有入口覆盖、
引用求值和异常优先级证明。无自然循环继续入口的作用域仍需独立证明。

工作清单和访问标记按方法复用，空间 O(V)。所有边遍历消耗现有按方法
O((V+E) log(V+E+1)) 工作限额。无样例名、寄存器布局、固定处理程序数或
相邻指令条件。验证覆盖 O0/O2 的关闭和无关闭混合、空捕获和继续迭代，
以及步进、取值、回调与关闭抛错的可观测顺序。

## 2026-11-21 派生接收者与 TDZ

派生构造器的范围调用和 spread 在同一分阶段流上证明接收者状态。
前驱传递只在成功 Commit 改变状态，异常边保留原状态。任意数量的
汇合分支通过同一工作队列处理。复制、phi、已证明无捕获写入的词法单元
通过共同的稀疏值来源求解。树校验消费同一方法的证明并核对操作数。
源语言可观察的二次初始化、调用帧转发、替代对象返回、`finally` 以及
逃逸闭包的接收者读，仍需各自完整的语义证明或源码对应能力。

TDZ 现有证据分布在原始值域与 GuardedReads、词法初始化与 CellLifetimes、
模块守卫，以及最终求值与异常区域校验。已初始化单元可消除冗余守卫；
仍可抛错的读取必须保留原异常种类、名称、派发和求值次数。前置、后置
参数恢复已共用部分事件与选择证明，多个消费者仍分别处理守卫的放置。
读取准备、求值校验和守卫写入检查对同一工作图仍有重算。

可统一的边界是每方法按原始操作、工作图版本和实际绑定实例发布证据。
局部单元、闭包、逐轮环境和模块分别提供初始化与身份事实；共同的树流
校验读取位置、作用域、执行次数、效果顺序、异常目标和 catch 可见值。
等价测试覆盖寄存器复制、拆块和不同表达式位置。反例覆盖失败的初始化
写入、跨迭代或闭包读错绑定、初始化前读取、循环模块依赖以及 catch/finally
观测。性能验证应统计同一方法的证明次数，按图规模验证工作增长。

2026-11-21 默认参数的闭包捕获：签名证明中的实际 Hole 守卫决定该读的域
要求，旧的直接捕获默认值和一般参数表达式共用捕获汇总。无守卫读取仍依赖
创建点的初始化证明。同一槽的写入、未守卫读取和后代需求各自参与合并；绑定
层仍核对实际实例及初始化写入。每笔签名输入做已有的槽索引查询，无新增图遍历。
实编译验证覆盖模块、工厂、嵌套转发、对象和类方法、async 以及多个默认值。

2026-11-21 多入边共享后继：普通控制图中，原 switch 与外层选择共用的
前向汇合由支配关系和实际循环激活确定。控制投影将正常完成交给共同
的作用域规划，逐边重验原始记录，树构建、词法存储和独立树流使用
同一个延续。入边数量与 PC 布局无关，复用原始 case、贯穿、异常和
phi 语义。投影只覆盖普通控制中的前向汇合，异常相位和跨循环激活
的继续仍各自需要对应证明。

2026-11-21 循环保留出口的共享汇合：用原边索引任意长度私有续接到第一个
多入口节点。独立入口、保持完成、现有循环作用域和所有剩余出口共同决定能否
归属整个前缀，原退出边上的写入和复制由下游现有校验核对。该步骤适用于私有
直线续接，多路走廊仍由已有前驱就绪传播处理。没有节点数、PC、寄存器或样例
条件。反向索引的路径互不相交，按现有从内到外顺序消耗已证明私有的前缀，
每个节点最多消耗一次。总体增加最坏 O(V+E) 时间和 O(V) 空间。

2026-11-21 循环退出分支内的循环：自然循环发现保留原回边和成员。单续接
规划拒绝时，对下游循环所有非回边入口及区域入口计算共同词法 owner，保留原
自然祖先。复用 Euler 区间和倍增祖先索引，把同时跨出内外循环的原边交给
实际退出作用域，再用既有前驱就绪传播归属私有续接。独立区域验证逐边核对
目标、唯一归属和完成类型。额外工作为 O(V+(E+L)log(L+1))，额外空间为
O(V+E+Llog(L+1))。无样本、PC、寄存器、分支数量或同块限制。目前仍依赖
词法布局中每个循环的单续接表示，需跨独立入口或无法汇合的出口保留失败。

2026-11-21 短路决策中的语句前缀。控制证书已区分线性前缀与有单一入口、
明确结束谓词的区域前缀。现有选择表达式仍由独立的 phi/事件证明消费。区域内需要
语句分支时，在原惰性分支内发射普通语句区间，区间结束于外层谓词。构造和验证
各自通过既有工作栈处理该区间，复用原属性读取、调用、分支与边复制校验。前缀和
结束谓词各保留一次执行。普通与异常分阶段路由共用该语句表示。分阶段路由按原
Before 检查异常状态暂存，按 Commit 消费谓词和正常边复制。增加的分类扫描及工作栈
随控制节点线性增长，无新增依赖。当前范围由单入口区域及其结束谓词的既有控制
证明界定，多入口及跨作用域的续接仍需要控制规划给出归属。

2026-11-21 数组解构的迭代器获取：读取 `next` 的接收者由获取结果在
累加器和真实寄存器复制中的同一身份决定。移除必须重新加载原寄存器的条件。
共用语义提升器核对透明操作，原退出活跃性证明继续核对被去掉的别名。
保持原获取与读取的位置，步进结果和关闭优先级仍须完整证明后才可折叠。

2026-11-21 数组解构的步进和关闭：优化布局沿原语义操作和异常派发检查
耗尽、元素和异常结果。对象检查、布尔转换、接收者、异常身份和原 getter
顺序均在轨迹中重验。正常继续和异常退出对寄存器的观察分别计算。原
步进与关闭起点用作保留指令时须能正常落入下一条工作指令。使用分支
作为起点的布局若需新载体，当前保留原样。步进候选和纯绑定仍有明确
覆盖范围，详见 [数组解构](array-patterns.md#optimized-iteratorstep-and-iteratorclose)。

2026-11-30 数组解构的退出快照和丢弃结果。回放区分能到达下一步的写入与
仅能到达异常出口的写入。异常入口复用各步进已经证明的共同身份。异值快照仍须
通过退出活跃性。普通目标及编译器省略目标共用步进副作用证明。后者在打印时补
经家族名字清单保留的私有目标，保留原 getter 的求值和异常。详见
[数组解构](array-patterns.md#increment-1b-source)。

2026-11-30 数组解构的异常退出。优化回放直接查询原活跃性解中真正选中且
离开折叠范围的异常边。经过的保留 catch 可以在重新抛出前恢复寄存器。真实
外部边一旦仍有相关活槽，就继续拒绝。无需重建图或再次回放。未区分直接异常
发生前后的槽写入。详见 [数组解构](array-patterns.md#optimized-iteratorstep-and-iteratorclose)。

2026-11-30 分阶段动态导入。导入的原生表达式类型与调用、构造等有序
表达式共用组合证明。创建 Promise 与入队的原始 Commit 既不代替 await，
也不授权其后续异常或恢复。已有 `PhaseCorridors` 校验是否可保留作用域、
求值次数、getter 和参数顺序及 catch 快照。独立效果隔断仍保留 Promise
的原始语句，见 [动态导入](isa-v10-recovery.md#dynamic-import)。

2026-11-30 保存成员引用的循环续接。语句程序复用标签出口已有的公共
效果比较。不同的私有复制名称可以匹配同一顺序、同一值和同一存储，
每个不同名称仍须在被比较范围内有唯一定义和完整的读点证据。保留实际
可选接收者和相同的循环续接。不同值、逃逸读点和不相同的转移仍维持
原路径，见 [可选续接回归](../../../tests/unit/source/optional_continuation_test.cc)。

2026-11-30 分阶段对象归属：后续表达式归并可能使此前按语句保存的
对象具备折叠条件。复验只重放已发布的归属证明，未发布的定义保留原效果
和异常顺序。原生语法要求和已发布的字段、消费者仍独立校验。由 O0/O2
独立样本、成员调用变体和伪造已折叠字段反例验证。

2026-11-30 数组解构的异常快照：获取过程可经历保持寄存器值和累加器值的
纯搬运。步进与关闭借用同一份入口寄存器身份表，保留已被改写的值，并在
每个步进的每条异常边上求共同的快照身份。只有在外层路径观察到同一值时
才省略恢复写入。相同寄存器数量、位置和异常区布局无需额外条件。
在 O0/O2 的异步循环和显式捕获样本中验证，改变外层活跃值的反例仍拒绝。

外层异常快照补充：解构进入前的 getter、实参求值或调用允许穿越已知的
寄存器效果。只有实际定义的槽改变版本。入口别名在方法内顺序推进一次，
复用原分支和处理器入口索引，未新增图或重新推导异常派发。版本被覆盖、
保存来源不一致及进入条件汇合后缺少共同证明的变体保留拒绝。

2026-11-21 异步词法前奏：移除要求环境创建位于第一个非 NOP 位置的限制。
同一条有序前奏核对效果与顺序，词法写入仍要求已有私有环境，promise 寄存器
仍禁止提前使用，创建语义和资源异常边界仍由原 ABI 配置约束。前奏每条检查一次，
无需额外索引、样例名、PC 或寄存器条件。

2026-11-21 条件选择前的 TDZ 参数：独立参数子树复用有序事件和异常确认，
按实际 canonical use 归属到原调用。沿原引用与相邻选择间的正常路径核对
参数顺序、谓词前缀及 catch 状态；所选 phi 的透明传递仍以原汇合为值完成点。
合并后独立验证子树和切分边界。无需样例名、寄存器布局、PC、固定选择数或
固定参数数。拒绝未闭合的引用、顺序、作用域及异常 staging，不将真实 TDZ
检查当成惰性操作或已初始化读取。

2026-11-21 后置参数的 TDZ 读取：共同逆序求值证明可以暂存尚待合并的参数后缀，
条件选择证明用实际操作数和汇合点关闭前缀、成员引用和作用域后才发布。最终验证
沿原始事件重建边界，捕获读取与 guard 仍保持原顺序、同一异常处理与 staging。
额外扫描只在暂存候选存在时进行；无样例、PC、寄存器或固定参数数量条件。
多个尚未闭合的候选共用一次发布检查。前置参数的真实 TDZ 读取仍缺组合证明。

2026-11-14 可选链比较：普通短路表达式发布以共同求值计划的子 selection
所有者为准。已有 CFG 分区和边证明用于保留尚未内联的惰性分支；形状相同
且已证明为表达式值的子选择仍走原融合路径。无 PC、寄存器和样例专用分支，
不重试失败校验。每条现有候选前缀加一次常数查询，无新增分配或扫描。

2026-11-14 静态初始化器闭包：类初始化的既有证书绑定实际 creator、
内层类名、原始捕获与异常出口。语法 owner 范围按真实创建次数保留，
子函数沿用共同的捕获、ABI、写入和作用域核对。打印时用同一个存储身份
检查直接引用和闭包捕获的静态块边界。丢弃的类名读取只接受共同求值计划
已证明无观察者且初始化检查不会抛出的情况，同时保留并核对两个原始锚点。
无样例名、PC、寄存器或固定 CFG 形状分支。初始化器内的嵌套类及需要重写
残余图的参数默认值仍欠接入，因为证书绑定原图修订。

2026-11-14 lexical super：home 来自实际函数创建和 arrow 词法父链，
receiver 来自完整 family 的存储别名/所有写入身份约束，不使用方法名、PC、
寄存器、固定块形状或 selection 数量。捕获时初始化与无效初始 undefined
分别由共同 reset-aware must 和 all-read liveness 证明，捕获创建统一作为
查询根；两臂初始化均可通过，没有追加单写入/同块准入条件。原操作数、
Reference、computed key、store RHS、异常和整组写入对应继续负责各自义务。
尚不证明延迟调用与初始化之间的跨函数时序，也不消除带效果的 receiver
表达式；这些覆盖限制明确记录在 algorithms.md，不把其描述为 VM 不变量。

2026-11-24 同帧 `super`：局部绑定和跨函数捕获共用接收者身份约束。
对局部读同时查询当前作用域的初始化事实，并保留其实际操作数、接收者
和效果次序。对同一绑定的多次写入、分支与闭包别名使用共同求解，禁止
把有行为的求值移动到不独立打印的接收者位置。读写共用语法准入。
已有单写入专用规范化保持原范围。当前共享的身份求解会合并全部写入，
尚不能区分读前与读后的异质写入。需要逐读的完成和值证明时应扩展该求解，
并复用已有的控制流和生命周期事实。

2026-11-24 分相数组和成员引用：条件展开消费的原始 phi 提供完整选择
范围。应用已有的反向用途和选择范围求解，让同一次读取的判空用途和
保留边用途都有归属。选择内部仍逐项证明原始事件顺序、作用域和异常边；
数组跨度校验继续检查私有写入和每个已提交的选择。后续选择读取已验证
成员调用的值时，正常流的引用索引尊重该调用的独立求值边界。验证器
仍需按原始引用、实际使用、区间与不重叠义务回放每个边界。缺少完整选择
时仍需接入独立的值物化证明，不能把 getter、迭代或挂起当作可忽略事件。


2026-11-14 短路条件前缀：EmitBlock与EmitDecisionBlock共同消费已有
selection/literal/phase prefix所有权索引；TreeFlow从自身重建的证书核对，
不为同一原始事件要求第二个源码根。没有样例/PC/寄存器或图形状分支，
没有新增恢复准入条件；每操作O(1)查询，无新增索引、分配或逐变量扫描。
事件次数、顺序、捕获、catch与原始输入对应由既有独立验证继续负责。

2026-11-14 数组分配位置：使用共同值身份、SSA可用性、实际use与支配树
选择位置，保留原可观察操作及异常出口；没有样例名/PC/寄存器分支。
输入依赖保持在分配之后，原数组/call-reference验证不放宽。非循环位置
保证单次身份；循环、phased与共享依赖森林保留原位置是已记录实现缺口，
不是语言不变量。拆块/复制/条件phi与逆向循环测试明确区分真实读取约束
和布局变化；带前缀的早期cursor读取仍是实际使用，不能忽略以提高覆盖。

2026-11-14 for-in惰性条件：纯协议传递操作复用原生循环语句映射，
构造器和独立flow核对均要求CanErasePureOp，IndexPlacements仍核对
真实loop归属；枚举获取/推进等有观察事件不能进入此表达式位置。
无寄存器、PC、样例名称或同块条件，无新增图扫描或分配，逐操作O(1)。
条件作用域、原始异常、成功键提交和真实消费者验证均保留。

2026-11-14 分阶段静态访问器：类prototype候选复用共同copy-root分析，
去掉只允许normal图的域限制以及将first_use等同真实观察的检查。既有
使用census沿纯复制核对消费者，早期外部观察仍拒绝，后期活值保持读取；
原始效果链、支配顺序与源码prototype键验证独立保留。default/O0和
API12等价编译验证不再需要新形状分支，没有忽略异常或效果来放行。

2026-11-14 静态初始化器缓冲对象：通过共同data-only常量读取器证明
literal没有闭包；不再把所有BufferedObject归入潜在捕获。常量上下文
绑定实际initializer方法，缺失证据/方法项仍拒绝；原私有receiver、效果、
异常及类安装顺序义务保留。逐子创建扫描与共享buffer解析计入预算，
没有按样例名称、同块、固定数量或局部opcode布局放行。

2026-11-14 数组结构步骤发现：从共同控制流锚点索引恢复存储/游标顺序，
不再靠逐个跳过已识别eager RHS事件来发现步骤。结构发现忽略的效果
必须由随后完整效果/catch/逃逸验证处理，类型上不返回EffectOrder证明。
没有新增同块、相邻、固定分支数或opcode白名单；晚phi的条件执行证明
仍未接入，统一拒绝继续保留。本阶段不宣称扩大数组源码恢复。

2026-11-14 安装完成对应：以整组首动作入口和末动作完成映射原安装，
共同效果细化后强制重验当前必达顺序及异常上下文。既有私有身份、
原始效果链和描述符事件重放共同承担语义义务；无新增邻接、同块、
固定数量或生产者名单。原操作数统一拒绝已替换为这些组合证明，
不扩大既有phased caller/forwarded-exit的适用域。以下条目为历史阶段。

2026-11-14 属性动作间必达顺序：复用SourceEffects::Ordering及实际读写、
scope/loop unit重置事实分类锚点。共同逆向依赖消去接受纯分支汇合，
拒绝旁路、不同效果出口和可能无限的透明循环；不要求同块、邻接或固定
生产者列表。每次图细化后重算，属性前缀计数避免每个交错组重新遍历图。
只证明正常完成后的动作间顺序；对象身份及原安装异常/完成对应仍独立。


2026-11-14 当前属性动作端口：根据native initializer语义核对值完成点、
下一属性入口和异常上下文，不依赖FlowPoint编号或CFG块邻接；同组属性
可交错。只记录完整动作组的上下文一致性，缺失即撤销，不将该局部结果
升级为一个原始操作的执行/效果/异常等价，也未解除源码发布关卡。


2026-11-14 对象安装属性动作清单：按方法ExprId建立属性反向索引，从真实
MemberDefinitionSite逐项核对所属allocation、安装/创建origin和属性种类。
保留全部属性ID并按源码顺序排序，不假定getter/setter相邻，不以首属性
代替配对安装。清单只是操作数来源证据，不能授权跨动作异常或完成端口；
原始流暂存它后仍拒绝发布。O(expressions + properties + sites + methods)。


2026-11-14 对象方法操作数：函数绑定消费改为creation/ordinal索引加seen
清单，对象方法按原创建身份核对child/capture，缓冲方法通过child索引
找回原ordinal，避免新属性位置成为绑定语义。验证每个绑定恰好一次；
O(F log F + properties log F + captures)，没有逐属性遍历所有方法。
安装事件完成端口未建模的关卡移至操作数检查末尾，未解除源码发布。
FreshAggregates回归改查单次分配及赋值结果身份，不强制快照存储形状；
本轮修改前重建也复现旧快照断言失败，证据保留。


2026-11-14 对象属性常量：核对当前证明计划与实际表达式属性，重验事件
顺序、键内容、buffer ordinal、常量与方法身份。不是固定编译器排列；
另一种跨键顺序在独立事件重放通过且实际树一致时接受。按allocation
游标和方法绑定二分索引避免逐属性全图扫描。安装效果/异常对应仍未
完成，发布关卡保留，不以该局部证明宣称对象完整恢复。


2026-11-14 赋值结果消费者：移除调用Argument角色白名单，使用共同
操作数语义识别普通语言值消费，保留恰好一次store和consumer的现有
表示限制。fresh schedule仍拥有效果、异常及执行顺序证明。新加法
组合通过，跨外部调用仍拒绝；捕获前置更新四个profile实际已经通过源码
差分（纠正先前对允许成功的边界测试的误读），未追加局部模式。


2026-11-14 对象成员位置对应：TreeFlow按实际child owner索引回真实创建，
再按方法到安装的typed索引核对属性种类、allocation、来源及捕获符号。
不要求安装origin全局唯一或getter/setter相邻；原PC锚点继续核对控制边界。
buffer值/键/ordinal及效果与捕获作用域移动仍由后续对应负责，未解除
operand发布拒绝。方法映射恰好一次是身份义务，不是编译器布局准入。


2026-11-14 对象访问器表达式树：forest不再一概拒绝对象成员，要求实际
同revision描述符计划及求值inventory一致，独立重验事件顺序与键名，
复用原FunctionBinding/capture构造方法节点。按真实安装position索引，
没有同块、邻接或固定opcode序列条件。仅构建可变草稿，operand对应仍
显式拒绝；不能把节点成功构造当成效果/捕获移动或完整源码证明。


2026-11-14 属性事件源码顺序：以property ID索引首个具体事件，将空seed
对应到同键真实定义，保留所有具体事件。独立重放检查每个事件恰好一次、
同键顺序、首次键序、allocation分组及最终描述符，不限定跨键的唯一排列。
此层只证明描述符/事件对应，未以最终值相等替代创建、捕获、作用域、异常
和效果重排证明；forest/operand发布拒绝保持。未增加样例名或块形状条件。


2026-11-14 对象安装上下文：批量重验共同投影、原始creation occurrence、
pool键及元数据/frame。getter零/setter一参数是签名义务；未新增块布局、
邻接、类专属键或setter length条件。安装后的kind/name按锁定运行时推导，
空基础名保持空，不能套用普通JS访问器名称。family按实际creation一次消费，
捕获/super与源码发布关卡仍独立；空名源码等价、非ASCII元数据和true命名
标志仍是表示缺口。


2026-11-14 对象方法family准备：buffer/方法创建按真实OpId归属匹配缓存的
对象描述符计划；普通流方法使用kMethodBody，保留occurrence/home/capture
验证，未按函数名或指令邻接分派。CaptureEvaluation只映射已经VerifyCaptureCells
核对的词法单元，不再以DescribeEvaluation作为第二层单元准入；原生回归证明
错误home拒绝，逃逸method仍不能作为普通表达式求值。accessor的源码/barrier
对应尚未完成，写入审计明确拒绝把其buffer计作primitive。

2026-11-14 缓冲对象访问器：ReadObjectBuffer新增显式Descriptors模式，
保留ISA定义的Accessor类型条目，payload按锁定运行时语义保留但不解释
为函数身份，也不要求等于样例中的零。Data/Methods原契约和源码调用模式
不变；解析成功不是descriptor安装或源码投影许可。1/200/201/400/800、
非零payload、严格模式拒绝与精确/少一预算验证，键重复/非字符串限制未扩展。

2026-11-14 对象成员私有效果区间：ProjectObjectDefinitions复用共同效果
前驱链、支配顺序与观察census，重新发现对象候选。纯分支/循环与分块
不构成额外布局门槛；条件/重复安装、提前逃逸、效果屏障与未证明的
安装结果别名拒绝。类私有存储/原型读取/实例初始化例外不进入对象路径。
该证明不涵盖缓冲描述符、getter/setter合并或源码对应；混合晚数据写入
需与LiteralPlan组合，不能跳过其效果。原生空/缓冲对象对照及
200/201/400/800、精确/少一预算覆盖；源码发布范围尚未扩大。

2026-11-14 对象成员候选：FindMemberDefinitions共享原类方法/home/唯一消费
检查，并用typed receiver选择新对象或类归属。对象路径不继承类实例初始化
的额外home消费例外；class wrapper与投影重新发现仍仅接收类。候选不证明
描述符合并、观察/异常顺序或源码对应，不能发布。保留既有常量字符串键、
false命名标志、copy-root归属及0/1 length表示限制；setter默认参数可有
length0，故这些条件明确是覆盖缺口，不能描述成语言规则。未加入同块或
相邻条件，拆块与200/201/400/800候选测试覆盖。

2026-11-14 普通流条件拥有者：FindConditionalExpressions移除直接branch或
单层ToBoolean/LogicalNot的准入枚举，复用原本已构建的IndexPredicateRoots。
唯一消费值可以经任意纯、唯一内联的表达式链到达原始branch；保留/快照、
副作用、异常及循环边界不获得拥有者。这里只发现候选，后续Reference域及
源码值流仍证明顺序、可用性和执行次数。复用同一O(I)索引，未新增逐值图走访。
normal/phased、混合unary/binary、反向编号、200/201/400/800及exact/少一
预算覆盖公共索引，default/O0配对ABC差分覆盖真实源码组合。

2026-11-14 嵌套调用的对象字段边界：LiteralFieldForest保留真实consumer call
作为顺序投影边界，即使其返回值内联到后续表达式。重验使用已记录的
allocation/callee/call/argument身份及完整字段顺序，不再要求内层call
必须单独出现在顶层phase_compositions。没有放宽效果、异常或执行次数义务。
同一functional forest索引仍按节点一次解析；链式调用、复制、寄存器重命名、
拆块及200/201/400/800规模验证覆盖；错误call/字段/参数/catch及逃逸仍拒绝。

2026-11-14 接收者复制身份：移除CallPlan/TreeOperands的单向内联复制链
表示限制，分别复用有预算的AnalyzeValueIdentities共同SSA方程分析。
这是候选身份，不是源码别名许可；StableReceiver、实际base子树、原始
隐藏receiver occurrence及最终源码值流仍证明保存位置和可变phi读取。
无新增同块/相邻/参数个数/固定序列条件；索引按验证实例缓存，查询O(1)，
不再按每个调用遍历复制链。复制深度1/200/201/400/800、命名/计算属性、
错误接收者、精确预算与配对default/O0运行差分分别覆盖候选和端到端义务。

2026-11-13 正常结果异常保存规划：候选写入使用已验证OpResult的真实Commit，
全部保存槽共享一次原图稀疏活跃性/到达定义求解，逐throw核对来源并检查入口
缺失定义。没有同块、相邻指令、固定操作序列或槽数条件；反向编号、竞争旧值、
重初始化/陈旧状态循环及200/201/400/800测试覆盖语义边界。原始OpResult之外
的保存来源尚无放置方案，明确为表示缺口；这一原图证明尚未接入源码生成，
不能替代源表达式效果顺序、结果可用性和执行次数证明。批量定义不扩张CFG。

2026-11-13 词法赋值结果与证明观察补充：共同赋值 RHS/use 模型覆盖词法写入，
预先输入 deferred 声明身份，避免将可被子闭包观察 TDZ 的声明当作赋值。
初始化且无剩余观察的读取通过共同活跃性闭包省略；迭代器关闭证明仍需的
物理读取由原始 close entry/Before 身份索引保留，不按循环形状猜测。
异常路径的完整事件组合不再要求附带选择或字面量；同一真实调用引用、
效果/执行次数、最终异常状态和独立源树校验仍是必要条件。复制、规模、
观察/无观察、错误证据及精确预算见 assignment_values_test；运行差分见
cell_assignment_values，关闭证明依赖回归见 exception_demand。

2026-11-13 嵌套共享值放置补充：以原 eager UseId 顺序和表达式所有权分量维护
嵌套赋值的外部读取约束。外层表达式移动不得越过尚在分量外的读取；内部重复
读取随表达式一起移动，不构成额外限制。使用有预算的并查集与可合并最小堆，
避免逐值祖先扫描；不根据调用名称、操作白名单、固定寄存器/PC 或局部图形选择。
原事件区间、首次读取和独立值流校验仍负责完整证明；构建索引不充当可信证书。
既有局部/phased 快路径边界没有扩张；更一般的跨控制流赋值放置仍是实现缺口。
1/200/201/400/800 独立及单堆规模、内部/外部读取、外来效果、错误移动和精确
预算见 evaluation_plan_test；default/O0 源码运行差分见 shared_call_arguments。

2026-11-13 嵌套可选投影补充：表达式和语句均保留原有空值域摘要；同域继续
合并重复判断，跨域消费独立证明的 opaque 投影。以共同语法所有权区间和
符号读取/写入索引证明私有结果消除与接收者稳定性，不按层数、寄存器、
邻接块、方法名称或 opcode 片段恢复。非空分支中的前置表达式按原顺序
保留在 computed member key 中，先于 getter/参数；未知 value-call 前置
效果槽仍是表示缺口，不是假定它无副作用。循环头必须消费同一已提交投影，
不能重放旧 guard 后再打印已启用的 prefix。既有同域根/位置断言保持；新增
原生表达式/语句链200/201/400/800、反向arena、拆块、外部读取、捕获、接收者
改写、缺失最终写入及精确预算测试，四种编译配置和受控实际回调执行差分。


2026-11-13 phased 初始化 guard 补充：phi 输入索引和分支臂发现消费共同
CellEvaluation 已验证的初始化事实，仅投影 guard anchor，原词法读取仍为
有序事件。Commit 到 phi 出口的全路径证明、唯一观察、原 catch copies 与
完整表达式效果验证保留。无 opcode 序列、固定寄存器、相邻块或选择数量
条件；普通路径既有 guard 对应证明未扩展。IncomingInitialization 仍须由
真实外层捕获/初始化证明闭合，不能用此投影单独发布子函数。
复制、拆块、200/201/400/800、外来 getter、撤证、Hole 值域和精确预算反例
见 guarded_reference_arms_test；四种编译配置的捕获可变值、getter 修改、
catch 状态和 async 异常身份见 phased_initialized_arguments。
整包回退另暴露“callee 之前已算好的后置参数”与参数区间混淆：现在用已有
共同支配可用性索引查询 callee 原读取点，已可用的选择保留原 join 绑定，
不混入其后的参数求值区间。没有按 OpId/PC 或参数个数排序猜测执行次序；
retained 样本覆盖 getter 修改捕获 fallback 和真实两个参数的身份。

2026-11-13 可选语句结果写入补充：以同一 null/undefined/other 抽象域
证明每条正常路径恰好向同一原始 SymbolTarget 写入一次，空值域写入
undefined，再消费既有成员 Reference、形成顺序和 postfix 证明。
不要求固定分支数、寄存器、PC、相邻块或某一种对象参数。两种语句观察
共享按子节点就绪的线性遍历，保留原赋值/调用身份和源码位置；不能用
`.call`、重新读取成员或删掉 guarded-call 拒绝来绕过 receiver 义务。
属性目标、不同/缺失写入、额外效果和 abrupt completion 保留原语句；
多目标写入尚无对应的 native 单表达式表示，属于实现缺口。
重复谓词的 1/200/201/402、反向 arena、computed/chained/value call、
反例和四种官方编译配置见 optional_statement_test、assigned_optional_calls。

2026-11-13 条件构造补充：恢复候选保存原始控制臂和 phi 出口，通过唯一活使用、
支配可用性和构造依赖闭合排序；不要求固定寄存器、PC、同块或固定嵌套深度。
候选入口与发布视图分离，整个扩展字段路径都检查就绪，Domain 的独立效果/
异常/执行次数证明保留。最终验证另从真实 native placements 重建整臂覆盖，
同 phi 子选择的包含关系不受扁平测试列表限制。纯控制循环即便没有额外事件
也不能被条件表达式吞掉：控制森林摘要必须确认没有未表示的控制行为。
单原始出口及未支持的 loop/transfer/synthetic 控制是当前表达式表示边界，
不是语言限制；未来须以共同控制/完成语义替代，不能继续叠加形状特例。
复制、拆块、寄存器变化、外部保留值、纯控制循环、外来效果、撤证和规模测试
见 phi_literal_evaluation_test；四种官方编译配置和扩展路径回归见
construction_arm_calls。optional/nullish 联合使用和多 phi 常量仍是开放缺口。

2026-11-12 normal 嵌套联合使用补充：选择结果同时参与纯测试和原始 keep
边时，按 `JointSelectionUse` 的真实使用清单连接条件臂内的前缀，不再把
“唯一操作消费者”当成该语言表达式的定义。包含关系只限定执行范围；完整
内层 phi 被另一选择包含，并不使它已经闭合的保留值/回退值分区失效。
共享 phi 的嵌套测试按原始包含森林归属，不要求编译器生成单层条件列表。
空的单入口正常控制路径按实际边和无语言效果证明连接，保留最终转发 phi
边；求值域通过共同 corridor 索引核验可用性、执行次数和完整效果顺序。
条件臂内的前缀和外层成员调用分别验证，全部成功后共同发布；独立验证器
重建完整前缀清单，拒绝缺失、重复及伪造 ID。复制/拆块和 200/201/400/800
专项覆盖这些边界。前缀范围以同一成员引用的真实 owner 为界；可选臂内另一个
调用仍保留自己的线性参数路径，不能仅因 `prefix_parent` 存在就排除它。
首轮四条整包回退已缩减为可选语句中嵌套调用的样例，并纳入运行差分。
嵌套对象构造仍是开放缺口，不以此替代 big.abc 验收。

2026-11-12 混合 phased 谓词补充：完整子选择通过原始 phi 的唯一活使用和
共同纯谓词 ancestry 接入外层测试；CFG 后序只决定处理先后，物理存储顺序
不是语义依据。透明复制从原始 SSA 唯一使用重建，保留效果、异常、外部观察
和范围要求；循环前缀不重复执行同一选择。真实投影 ControlId、join、前缀
依赖组和 AST Commit 放置分别验证，不用虚构中间 phi 或重复原始叶子。
未取得内层表达式证书的组合保留原语句绑定；已发布成员调用不能只证明外层、
丢掉内层依赖。首次整包暴露的两条回退已缩减为 optional 前缀语句例并修复。
四种编译配置各 1,440 个运行差分，复制/拆块 1/200/201/400/800、三个 ISA
profile、外部观察/额外效果及证书/AST 变异覆盖这些义务。整包零回退但完整
记录数未增加；不把该组合能力等同于所有混合条件和字面量参数缺口关闭。

2026-11-12 phased 条件前缀补充：短路右侧的 getter/比较不再因为不能内联进
纯分支操作而被一律拒绝。共同反向使用索引给出各标量测试的独占前缀，
共享输入仍由原选择式的范围证明接管；效果顺序、值可用性、catch 和本地
异常暂存继续分别验证。ConditionPrefix 明确携带实际标量 branch，打印器
只把序列表达式放在对应短路子项，TreeFlow 独立检查这一位置。无完整前缀
证明的发现候选退回原语句决策，不把发现等同于可移动性。
索引按需建立，销毁后释放临时预算但保留峰值和累计工作；候选容量按原始
branch Commit 数预留，不按所有 Before/Commit/throw/copy 阶段块膨胀。
没有提高生产预算或新增样本、名称、固定寄存器/PC、opcode 序列判断。
phased_condition_arguments 覆盖 try/async、连续 AND/OR、getter 抛错与方法
替换的四种编译配置；phase_composition_test 覆盖 1/200/201/400/800、复制、
额外效果、外部观察及把右侧前缀伪造到入口的反例，包括独立 AST 撤证。
混合 AND/OR 的完整条件树及其他参数/字面量组合仍有缺口，本次没有声明关闭。

2026-11-12 复合条件参数补充：普通条件恢复不再因为测试位于成员属性读取与
调用之间，就否认它对内部选择值的唯一消费。已有的纯谓词 ancestry、完整子
选择及后继控制归属证明也不再以 joint-use 任务非空为启用条件；真正的联合
使用仍按其独立证据处理。原始 phi、边、条件路径、效果顺序和 callee/receiver
身份检查保留，没有新增名称、指令序列或局部形状分支。compound_condition_arguments
覆盖真假/非布尔保留值、两种短路优先级、属性与调用效果及四种编译配置。
phased 的效果前缀仍需保留每个测试自身的条件执行域，本次没有直接放宽纯度
检查来绕过该表示缺口，也不把普通路径通过当成 phased 支持。

2026-12-01 实参前缀保留边补充：嵌套臂的头部使用既有 `kLogicalLeft` 谓词
消费证明。保留结果可进入已索引的同域后继前缀 Phi，前提是原始 keep 端口、
作用域和后继均已由共同选择索引证明。构建和复验共用同一查询，并各自检查前缀
及其隐含效果。任意同域的 Phi 仍不能替代已证明的后继。API 12 O0/O2 对照覆盖
多级短路、属性读取的重复与异常、捕获和保存成员引用的接收者。

2026-11-12 字面量分支消费者补充：IndexLiteralArmInputs 不再要求“未满足的
成员引用 → 唯一外层对象参数 → 字段的 phi → 分支对象”这条固定消费路径。
候选来自原始活 phi 输入，仍由 LiteralArmIndex 独立证明私有构造的唯一观察、
完整事件覆盖、原始退出边、顺序和异常状态。后续选择、成员引用及源码对应
继续分别验证；没有把构造身份等同于任意消费者的可组合性。共同索引按需建立，
每个构造的证明保持缓存和预算，不逐变量遍历全图。直接参数、返回、写入和
共享消费由 phased_literal_consumers 差分覆盖，直接分支森林的重排/拆块/
200/201/400/800 及逃逸反例见 nested_literal_arm_test。复杂谓词及带嵌套选择的
对象仍有其他组合缺口，本次不以候选范围扩大宣称这些缺口已关闭。

2026-11-12 数组消费者补充：已由 ArrayInitialization 验证的私有数组构造，
不再要求唯一外部消费者是 APPLY 的数组参数。普通规划、独立验证和 phased
融合统一消费既有使用索引、成员引用、完整构造区间、效果及异常顺序证明。
其他字面量对操作数的归属 pin 保留；多用/逃逸不因消费者范围扩大而消失。
删除只为 APPLY/NEWOBJAPPLY 建立的候选索引，没有新增操作序列、名称、同块
或邻接条件。普通/async/try、复制别名、共享数组及迭代期间替换外层方法的
差分用例见 spread_receiver_arguments；规模和拆块反例沿用 array_initialization_test。
这仅关闭已验证数组表达式的消费者限制，不关闭对象/选择表达式组合的其余缺口。

2026-11-30 数组内的对象补充：字段基值只在 `LiteralPlan` 证明归属后才从对象
的独立观察者中排除。数组沿现有工作列表回放原始字段操作和确切 `UseId`，
共享事件清点以同一个原始使用点合并两个证明。展开与命名、计算、对象展开
字段，正常与异常派发、挂起、仅因拷贝变化的 lowering 见
`mixed_literal_construction_source_test`。真实捕获观察和不同 `UseId` 仍保持拒绝。
没有新增 CFG 邻接或指令布局条件。对象字段内的数组需要对象侧消费其既有
构造区间，目前仍属组合证明缺口。

2026-11-30 对象成员与逻辑实参补充：调用的原始效果区间沿用对象成员投影的
确切归属，把成员创建和安装效果接到所属对象已有区间。对象的私有基值与
home object 仍由成员投影证明；条件求值、调用引用、真观察者和成员作用域
各有独立验证。直线、循环、访问器对与条件字段的 O0/O2 反例和等价类见
`logical_reference_ownership_source_test`。未增加指令布局或同块门槛。分相
访问器夹具的更早家族成员准备缺口仍待恢复。

规则311（尚未整包验收）：队列、稳定输入epoch和阶段回边只调度工作，
不选择输入布局。有限进展位图检查原始义务的不可重复消费，DSU检查真实类合并；
失败表示实现违背进展合同，不是把输入归为不支持。存储候选中的历史复制只
提供偏好，代表必须是当前共同binding_presence保留的绑定，再由当前干涉、
初始化、名字与生命期共同验证。已退役定义不由原声明重建，声明再次放置退休
当前FlowBinding.declaration；当前和候选使用同一动作。对应的TDZ、反向arena、
初值退役、重复声明和嵌套写入反例保持独立执行要求。

规则297：`FindFlowOriginalCellReference`中原先直接要求当前ScopeId等于原始
scope的决策退出，改消费共同动态单元证明。原始成功分配与catch进入有独立
来源标记；源码读取/定义/捕获是观察。不同ScopeId允许通过相邻观察的reset
关系证明对应；循环中只重建一侧则拒绝。没有增加同块、邻接、指令序列或样本
条件。声明初始化继续独立，省略初始化不伪造已初始化读取。

本证明以已验证控制投射为输入，不承担剩余原始控制/协议内部对应。源码变量
恢复的逃逸初始化LegacyConfined仍暂留：它还承担外部读取时刻/声明extent义务，
不是这里只有单元身份的替代品；后续由共同capture观察、初始化和extent分析
共同接管。普通local/catch候选消费者已核对共同事实入口；decoded循环/重复
catch及投射到外层单元的撤证反例通过。交付包A冻结后的原65项及新增两项
验收通过，普通绑定身份按本轮范围关闭；原始控制/协议及全过程Pass收敛仍开放。

规则296：原始环境拓扑现在发表操作的成功后状态，分配与恢复只改变成功
状态；Before及异常边仍使用旧环境。已删除槽位即使附着在存活块上，也
不发表成功执行。normal/phased独立验证逐操作/阶段核对转换和后继状态。
CellEvaluation保留不可变共享拓扑；原先在验证器中重新规划环境、以及
异常函数生命期检查中再建一份环境编号的路径退出。源码cell身份消费
共同normal_after中的EnvironmentId/slot，源码共同模型保留同一owner；
恢复器不再用AllocatedCell的指令编号表示环境所属关系。源作用域/初始化
义务保持，原始分配站点仍代表动态单元族，不冒充某次执行的唯一单元。
没有新增样本、同块、邻接或固定图形状条件。当前/候选仍共用同一原始
事实；动态分配与投射后源码单元的对应、剩余控制/协议/暂停尚未闭合，
本次不关闭第1/2/4/5项主干。

规则295：异常原因成为语义IR事实。固定adapter为普通环境分配发表资源
失败原因；不是看见Allocation效果就排除异常，其他尚未证明的操作仍为
Unclassified。normal/phased导入、独立对应和重写校验、派生/模块/family
原始效果边界均保留此事实；签名迁移留下的非执行tombstone清除原因。
共同异常对应区分物理抛出路径、合同排除的资源失败、尚无对应。资源失败
只有在既定SourceContract排除资源失败时才能退出catch覆盖缺口；此处
原先无条件要求每个raw异常出口都有物理source Before的判断退出。
没有提供Scope/let冒充的分配点，没有改变normal/exceptional效果与成功
提交顺序，没有根据样本、同块、邻接、名称或opcode序列选择恢复路径。
当前/候选共享同一生产者；新增source异常或原始抛出路径失效仍撤回catch
值证明。异常原因表按出口数线性保留，仅有已分类原因的owner分配。
本次完成异常原因从IR到catch恢复的贯通；原始分配成功动作和动态单元
对应仍未关闭，不能以资源失败的合同排除替代这些义务。

规则294：已验证的CellId保留原始AllocatedCell/IncomingCell、源码binding、
scope和声明位置；operand验证一次发表读取/写入的发生位置。共同模型先
完成当前绑定生命期、名字与presence，再按发生位置、方向和binding建立
原始单元引用。分配单元须保持已验证scope的当前单元，外层单元须保持
enclosing生命期；这是referent身份义务，不能由值相等、同块或邻接替代。
原先词法写入只消费write occurrence便发表动作的路径，在此范围改为
同时消费共同单元事实；词法读取也进入同一Before/Commit动作索引。
字面量/其他binding替换撤回物理动作及原始效果上界，但不删除值证明。
身份不等于初始化或不可观察性；kRead仍由共同初始化分析决定TDZ完成。
当前/候选共享生产者；索引成本为O(expressions+references+operations)，
原始附加表仅在存在cells时保留，暂存与持有容量均计入现有预算。
此对应不把NEWLEXENV、源码scope进入、let初始化合为一个事件。原始环境
分配动作，以及投射后不同单元的动态对应仍是模型缺口；保留原表示，
不增加循环或声明形状的特判，也不据此关闭完整原始语义/绑定主干。

规则293：原始阶段表区分物理FlowPoint与带OpId的纯控制阶段。后者从当前
输入区间及已验证PureTruthTest解析，保留evaluated/true/false域；共享
input.normal不能冒充无条件执行点。效果为空且不抛出的原始合同证明
Before/Commit可表示为同一纯测试，不能借此删除输入效果、写回或初始化。
phased入边贡献在存在纯测试证明时消费Commit对应；原先只检查输入出现
就接受贡献的路径在此范围退出。缺阶段或当前输入失配撤回该证明。
没有纯测试方程的控制仍使用原有粗输入合同，明确为未迁移缺口；本次不
扩展结构快速路径，不增加同块、邻接、名字、操作序列或尺寸准入。
当前/候选通过同一FlowBuilder重建，阶段表只引用共同控制事实，不另存
旧域。decoded phased路径与条件模型中部分执行域的证据分别记录，不把
单元模型测试宣称为decoded phased折叠能力，也不关闭完整原始语义主干。

规则292：模块声明、模块赋值和词法赋值的真实写入位置由operand验证
发表，数值转换前的暂存仅发表值定义，不发表物理写入。共同FlowBuilder
以OpId建立一次当前动作索引，Before/Commit与exception-route消费同一
动作及上下文。原先两处分别匹配abrupt/intrinsic的判断退出决策路径。
写入位置匹配证明提交身份，不能按RHS、源anchor、同块或邻接猜测。
缺失实际写入保持对应缺口；native初始化、效果和绑定生命期不随之删除。
这关闭普通写入的阶段对应缺口，仍未关闭完整原始语义或普通绑定主干。
Before/异常上下文来自原生动作，Commit在存在已验证结果投射时取其
当前完成点，否则取物理写回目的地。复合表达式中的结果投射完成与
动作完成不是同一义务；既有numeric-update相位断言和生产变异检查
识别误用。索引统一这两类事实，不为数值指令新增局部匹配分支。

规则291：原生声明以StmtId提交位置记录原始定义，assignment-backed声明
仍以原写入ExprId记录。RHS是捕获输入，不能冒充写入身份。模块声明、
模块/词法赋值和更新前暂存共享typed保存入口；优化器只消费对应，不
重新匹配AST/opcode形状。源写回成功、效果、异常和生命期仍由共同图证明。

共同原始定义查询区分对应缺失、控制待算、路径不可达和证明可用；待算
贡献由既有控制依赖重排，不再过早扩大值域。这个就绪义务不引入同块、
邻接、固定复制数量、producer名单或尺寸准入。原先删除控制重排未被
识别的覆盖缺口，现由带真实声明对应的冷启动复制反例识别。普通绑定
完整单元身份、其余原始阶段和整体Pass重跑仍是缺口；本轮不据此关闭主干。

规则228补充：原“已知值必须指向原TreeLiteral表达式”的表示限制退出
读取替换路径。统一PrimitiveId指向准备阶段一次建立的typed值池；
共同表达式事实、定义合流、计划和打印器使用同一身份域。隐式词法
undefined是模型已有定义的值，不需识别空声明附近的操作序列或循环
形状。显式字面量同样经此池，数值kind/bits与UTF-16内容身份保持。

Constants仍只提交读取替换，按值比较提案变化；独立清理决定初始化/
写入/效果。池在pass执行前建立并保持不可变，分析只读；revision-owned
事实提交前整体失效。打印器只按已证明值和优先级输出，不增加AST节点
或运行语义优化，原读取range保持。TDZ、未知写入、捕获cell和源码Local
义务没有放宽。零literal输入、复制循环、条件/空值选择、效果与反例、
arena反排及200/201预算的实际证据见status。全局依赖/原IR/完整生命期
仍是缺口，不能由这个表示限制退休替代其验收。


规则227补充：Constants的单写入计数、唯一覆盖定义及本地复制队列
退出常量决策路径。共同FlowConstants按所有保留的成功定义合流值；
同值分支和有常量来源的复制环不再要求一个定义或特殊循环形状。
别名传播的唯一动态值覆盖证明仍保留，不能把它与常量值一致混同。

只有共同活跃性证明无读取的词法undefined初始定义可以排除；其他
保留写入均参与。++x的正常结果可能在没有额外GetValue时被消费，
更新必须作为未知新值，不能因无普通读取而当成自复制/旧常量。
外部可观察绑定、入口活跃值、未知/冲突/无来源复制保持未知。
这些是值传播义务，不是同块、邻接、opcode序列或图形状准入。

Constants只提交读取替换；原选中写入删除及声明退役退出此pass，
交给独立DeadDefinitions/InitialValues/Bindings在新版本事实上决定。
常量提交先触发清理再运行Aliases；后续别名/身份/效果有提交才重复
清理，已清理且未变化的版本不重复分析。依赖来自RunPass版本变化，
不靠样本大小或资源失败回退；原预算保持。
共同值分析进入revision-owned ProjectionFacts，提交前整体失效，
禁止提交中读取分析；不新增手工reset或重复语义猜测。已知undefined
缺少原literal节点时仍有打印表示缺口，未描述成语言限制。全局依赖
收敛/原IR对应/完整生命期仍开放。独立小图、布局变换、源码执行、
反例与200/201预算证据见status。


规则226补充：Constants不再从原RHS的TreeLiteral/SymbolExpr语法形状
选择值，改读共同表达式正常结果的primitive literal与binding事实。
赋值/sequence转交完成值，条件合流比较值，逻辑选择依据语言ToBoolean/
nullish；这是typed AST语义，不是操作序列或producer白名单。
同一选择同时提供复制的binding结果，后序Aliases消费前序常量提交后的
新版本事实；未增加新pass、固定轮次或逐组合生产分支。

值传播不授权删除RHS、绑定完成或异常前的undefined定义。必要条件求值、
成员setter、TDZ和catch读保持独立义务；作用域/捕获/覆盖证明未删除。
数值kind与原bits保持；同值UTF-16表项按内容一次建立身份，不按TextId
编号匹配。跨数值编码等价、算术folding与可执行边精化仍是独立精度
边界，不以布局条件掩盖。通用声明/异常/循环/复制等价测试及错误变体
验证原行为；退出的原RHS语法分支和最终证据见status。


规则225补充：RootLifetime局部查询已删除。快照目的引用、存储引用
替换、undefined完成重映射和别名传播统一消费RecoveryFlow的
BindingInScope；源声明投影范围与当前引用owner由共同入口发布一次，
不再由各优化器直接读取declaration_sites/plan/intervals拼装判断。
区间只表达词法祖先关系，不是字节码布局、同块或邻接准入。

Original表示没有额外收窄，仍需普通名字解析；Projected必须有当前
引用范围事实；Unmodeled不能授权访问。原生声明缺少范围投影时显式
标记Unmodeled，重建时清空旧事实。作用域事实随整个ProjectionFacts
在BeginCommit前失效，禁止作为跨版本缓存或正向初始化证明运输。
初始化完成/异常顺序、动态捕获cell及原名字解析义务未删除。
LegacyConfined未扩展；完整生命期/unwind、原IR对应及全局pass收敛
仍是能力缺口。独立父链对照、范围外反例、arena反排、200/201及
几何规模、重建清空与独立源码执行的实际证据见status。


规则224补充：InitialValues独立消费当前需求/效果，裁剪死初值时保留
必要RHS和正常完成后的词法初始化。绑定删除、存储合并、声明移动
分别消费显式完成与求值；不把值无需求当作删除生命期的证明。
声明候选/放置的原DeclarationStmt.initializer判断退出生产决策路径，
改读共同FlowBinding的初始化kind及已恢复声明身份。投影原生声明在
初值裁剪后仍优先于旧placeholder，不能由定义arena顺序推断身份。
共享undefined写回的词法解析/生命期证明同样枚举当前定义位置，
替代仅检查原声明slot的路径；通用义务保持，没有增加第二道布局准入。
值/复制及快照提案持有当前初始化身份，移除绑定时保留该位置独立RHS，
并保留此前pass已留下的DeclarationValue求值；删除声明不授权删效果。
恢复旧的无条件省略行为后，初始化裁剪/声明移动/返回快照组合的独立
执行对照能发现第一调用被删除，修复不靠图形状或组合生产分支。

最终循环声明语法移至值/绑定清理之后，消费已提交计划，显式清除
无剩余声明的旧suffix；被移除的声明若有必要RHS仍保留求值。
原生for语法容器仍是打印表示边界，不是语义准入。未加样本/名称、
操作序列、同块、邻接、固定图或次数匹配。初始化支配、真实值需求、
异常顺序、名字解析及RootLifetime义务保持。旧legacy捕获/完整生命期、
原IR对应及全局pass收敛仍为能力缺口，没有新增局部模式掩盖它们。
布局变换、TDZ/调用删除反例、独立执行及既定record证据见status。

规则215补充：显式绑定引用可证明的快照不再以整个环境身份不同作为
第二道准入。共同摘要区分已建模引用与尚需保留的隐式环境依赖；当前
读写按目的scope批量解析，同时保留投影声明生命期。全局/闭包等依赖
未精化时沿用原证明，属于能力缺口；不把AST分类当作ISA操作白名单。
V1资源可观察合同的环境激活资源事件尚未进入流图，继续保留原环境
边界；语言合同的放宽不改写该旧合同。

规则214补充：共享引用图记录当前owner，保留site的原始来源身份。
范围及存储合并的词法检查消费目的owner，替代快照之后的原ExprId位置
查询；所属语句只是发生位置，不是同块准入。初始化/干涉/名字解析/
声明生命期证明保持，完整异常与捕获生命期仍是能力缺口。

规则213补充：非逃逸声明/别名根不再消费原始全部引用的范围统计，
改用共同当前引用集合计算词法范围；无效果读取、死写入删除后自然
退出约束。真实旧值读取、异常观察及未建模签名仍受原证明约束。
捕获 LegacyConfined 保留且不扩展；共同范围查询限现有快照移动前
消费者，未声称原始所有权能够描述任意移动后的位置。

规则212补充：非逃逸声明候选退出原始首次赋值定位，改从当前定义、
归一化语句根和共同支配前序选择，并核验全部保留读写。声明语法容器
沿用现有整语句/原生for支持，不把任意嵌套写入拆成新声明，这是已知
表示缺口，不增加同块/编号/操作序列准入。实际声明位置独立于原始
扫描记录发布，后续生命周期查询和清理使用同一位置状态；捕获仍
保留原legacy候选，完整共同绑定生命期尚未完成。

规则211补充：非逃逸绑定的声明初始化已移除“第一次语法观察必须
是候选赋值”的准入。独立效果清理之后，使用当前 RecoveryFlow 的
共同支配关系证明候选正常写入先于每个保留读取/写入；原 RHS 和异常
路径不移动，词法范围仍独立证明。正常写入不等于可删除私有写入，
该变换保留值写入，分别消费正常完成事实与完成顺序。捕获单元尚未
完整进入共同观察模型，原首次观察检查只为该未迁移范围保留且未扩展。
候选位置扫描和完整生命周期仍是能力缺口，不宣称一般声明选择完成。

规则171补充：移除直接FunctionExpr/ClassExpr快照的一律保留；普通
有序转发证明不变，命名预检改为实际目的ownership的一次遍历。replacement
代表GetValue，不能凭目的变量/属性拼写给移来的函数新增name；原assignment
等内部命名目的仍保留。严格资源合同暂保留直接creation，是尚未证明新增
命名包装分配可忽略的覆盖限制，不是function/class不能跨块的语言不变量。
无额外名字/同块/指令/样本条件，class-self证明沿规则170的实际投影继续。

规则170补充：消除“canonical表达式归属就是最终打印归属”的隐含假设。
class-self作用域证明消费共同快照/store/alias/literal投影：被移走的RHS
在实际读取目的下检查，省略store不再重复遍历，alias检查最终绑定。
这是一般词法遮蔽义务，不限制global、参数、copy数量或heritage形状；
没有新增同块/邻接/固定序列条件，也不关闭快照转发。独立canonical
词法分析仍可用，printer统一选择projected分析。每个owner规划一次、
索引与遍历受共同预算约束；不按class候选逐次重放子树。完整函数/类
NamedEvaluation的转发仍待实际目的建模，本次只修复新增class-self环境。

规则169补充：statement快照转发依据首次完成、唯一实际读取、控制/
异常/迭代activation、读取及效果观察序和词法环境签名。相同环境允许
跨空块，已消失的交错copy声明不构成虚假屏障；新native declaration
的作用域仍纳入签名。源Local/捕获、额外读取、控制转移、TDZ遮蔽和
catch旧值按同一语义分析保留，不以same-block或固定编译布局判定。
直接function/class RHS保留是NamedEvaluation目的尚未投影的覆盖缺口，
不是操作码准入名单；不宣称一般非干扰环境交换已证明。phase branch
的throw义务未删除。正反arena/200/201/复制/空块及真实源码验证见status。


规则168补充：重复写入消除证明的是结果身份与无hook的可写PutValue，
不是`store/update/store`模式。共同表达式后序事实通过sequence和路径
join组合，原RHS的TDZ/异常/转换/暂停仍执行；无同块、相邻、opcode、
固定层数或样本条件。capture/module/self缺少此处可写性证明时保留，
明确属于实现覆盖缺口。20种组合/两种绑定/反向arena/六规模与独立
行为及真实循环表示已验证；一般跨语句值搬移与SSA合并不在本次范围。


规则166补充：normal branch缺少throw dispatch是语义义务，但不能因此
保留已经证明纯的比较后缀。第一遍只提出forest；包含effect的控制root
由共同拒绝分区整体重排一次，throwing producer恢复快照，pure suffix
重入条件。最终独立验证仍检查branch child无effect、效果顺序、唯一
use与catch副本，未将一个compiler序列作为准入。既有PhaseCorridors
路径覆盖保持；不宣称一般effectful condition可跨控制搬移。三profile/
复制/寄存器布局/长纯wrapper及handler/effect/coercion/multiple-use
对照与实际源码行为见status.md。生产不读取任何测试中的AST变异规则。

规则165补充：取消分阶段表达式消费者对SourceEvaluation::kSuspending的
一律拒绝。await/yield的operand在暂停前求值，可消费共同effect suffix；
暂停本身仍不是可搬移的Expression。仍由共同唯一def-use、availability、
效果区间拼接、最终root catch/异常快照证明准入，不加样本/同块/邻接条件。
该变更不扩大既有PhaseCorridors路径覆盖，也不声称一般跨分支/循环暂停
搬移已支持；分支、额外观察、效果间隔和catch差异继续保留实际快照。
48个两种暂停/六规模/四边界forest覆盖200/201及线性work；独立verifier
拒绝伪造跨effect/catch/multiple-use融合和移动暂停节点。真实ABC输出
与暂停/恢复行为证据见status.md规则165。

规则164补充：源Local不再仅因非CompilerTemporary而保留空声明。
共同首次完成/全部观察/词法包含证明恢复let initializer，真实let/名字/
存储保留，capture创建计入观察且不推断子函数只读。逃逸cell额外需要
动态环境身份；原ScopeId相同是当前共同模型的充分证明，保护外层循环
共享cell与本来每轮创建的cell。不同scope的activation等价尚缺证明，
登记为实现覆盖域，不描述为语言不变量或CFG同块约束。nonescaping
Local可跨嵌套scope恢复，不加邻接/PC/register/opcode/样本选择。
module alias保留外部重入观察；私有常量/复制删除仍只处理私有存储。
一个creation可有任意受资源预算约束的capture边，观察容量按实际边计。
早期/RHS capture、child mutation、loop共享/每轮cell、finally旧值、
async/generator、正反arena及200/201规模与实际record证据见status.md。

规则163补充：原完成census的postorder与typed expression/operator
穷尽解释汇总无hook/throw/write/allocation/suspension的完成证明。
已初始化读取用共同声明先后、lexical/execution包含或入口body语义；
mutable并不阻止无hook读取。未知global/member/coercion和TDZ保持，
不增加same-block、opcode/producer名单、寄存器/PC、copy数量或样本
条件。保守first-observation包含仍是精确支配证明的实现缺口，不称
为语言必要条件，不拒绝整函数。comma纯left投影后保留right原发生点、
parent grammar和GetValue类别，typeof/receiver/NamedEvaluation保持。
匿名function/class在命名目的下保留值包裹是语法语义义务，不是字节码
形状准入；原range映射到normalized result，transport原检查不改。
一般默认表达式被既有结构检查拒绝，测试记录为负例，不以删除准入
取得覆盖。十九组规模/arena变体、独立behavior/mutation和原decoder
共同验证。一般dead statement/right pruning及更多初始化精度仍开放。

规则162补充：表达式child ownership以语言求值顺序扫描，RHS完成后
记录identifier store；typed statement/short-circuit/choice程序的执行
区间和first-completion/全部观察证明供共同constant/copy图使用。不以
独立ExpressionStmt、生产者/opcode名单、同块/邻接、PC/register或
copy数量作为恢复准入。原声明/效果/RHS完成/NamedEvaluation保持。
嵌入纯copy替换为原RHS结果，该RHS仍是实际读取，必须参与同一root
名称解析；被完全省略语句的RHS才可消费原conditional-retention豁免。
条件store后的区间外读取、earlier/self读取、未知capture/module写、
handler/loop退出保留原snapshot。执行区间的保守包含不称为语言必要
条件；跨区间更精细reaching definitions和纯comma省略是实现缺口。
普通lexical block不创建执行屏障。RootLifetime使用共同原生声明区间
和读取的lexical/projection owner，证明替换后仍处于实际打印scope。
特别是prospective for let比canonical symbol scope短，loop外复制
必须保留；这是打印后可用性义务，不是同块/声明邻接的额外准入。
旧规则161直接store表示缺口已由共同完成分析替代，没有扩展局部模式。

规则161补充：声明RHS完成（或无initializer let初始化undefined）成为
共同初始化事件；原生声明先于全部观察、无owned或未知外部写且观察
位于声明activation时，可供私有复制共用。共用Confined词法包含证明
和TreeScopeCheck身份解析，目标继续用原first-store/观察分析；没有
同块/邻接、producer名单、固定寄存器/PC或复制数匹配。真实let/const/
scope/RHS不更改，不扩大live module或未知capture域；初始化的效果、
NamedEvaluation、分配与异常/await/yield位置次数保持。声明前/自读
TDZ、后续写、capture、退出观察和循环每次进入均走相同生产模型。
先于全部观察是现有保守可用性证明范围，不称为语言必要条件；更精细
支配/SSA活跃期仍有缺口，不能靠图形匹配扩大，原函数和复制继续输出。
空声明后实际单写的source存储也复用FirstStored及Confined；保留原声明/
store而共享其初始化后的观察生命周期。拒绝把已省略constant store当
作存储根是在保护存储存在性，不追加layout准入。条件store未支配外部
观察时保留复制，是当前共同可用性证明的保守域；不会拒绝整个函数。
直接ExpressionStmt投影尚未贯通嵌在实参中的AssignmentExpr，是表示
缺口；不得用成员写入/调用等producer名单扩展准入。实际成员写入
解码用例消费共同evaluator产生的早期快照，生产没有新增field特例。

规则160补充：入口参数、handler catch、函数self以typed BindingKind
初始化语义进入既有不可变复制图；scope/first-store/完整观察及共同
词法解析继续证明目标可用性、身份、次数和生命周期，不追加同块、
producer名单、PC/register或链长准入。Strictness/CallableKind/参数
默认值和rest共同判定mapped arguments的语言写通道，非严格simple
普通函数保留旧值。这是语言义务，不能以编译器布局或零本地写替代。
Local/Capture/Module不从零写获得隐式初始化。canonical capture目前
只表示Local/Capture cell，原调用槽Parameter不是已支持capture域；
有效family测试使用提升的cell，不放宽绑定规则让无效树通过。native
arguments源码写探针仅属测试层，不声称字节码恢复完成。source重写、
真实遮蔽、catch退出/finally、条件首写和子函数修改cell保持旧值存储。

规则159补充：不可变复制共享一个保留producer的存储，消费共同首次
store/完整观察/词法包含/capture证明，不按producer/opcode、PC/register、
同块/邻接或链长准入。所有分配、效果与暂停保留原执行点和执行次数。
共同TreeScopeCheck批量解析实际引用的ScopeId/根SymbolId，保护真实
绑定身份；内层同名遮蔽和兄弟同名用同一接口处理，没有全函数唯一名
或固定深度条件，也不更名绕过义务。被删除copy的RHS不是实际读取，
只有该目标必须保留时，遮蔽才沿依赖链保留必要源存储。每边/节点一次，
正反symbol/scope/AST、200/201/400/800链及深作用域共用生产路径。
当前保守解析canonical名称；被删除同名绑定造成的额外保留、参数/
catch/self隐式初始化和真实source/capture/module不可变性是表示缺口，
不称为语言不变量，不能以零本地写入或样本布局代替可用性/外部写证明。
可变phi/SSA干涉与每轮capture未完成，外部/退出/finally旧值保持。

规则158补充：原始值常量传播消费共同首次完成store、全部观察词法包含
和capture/escape证明，不在证明后追加同块/邻接/寄存器/PC/producer列表
或复制链长度条件。单写是值不可变义务；TreeLiteral是已检查的类型化
原始值域，SymbolExpr是复制依赖，不按指令名字白名单承认表达式。
有界SymbolId依赖worklist支持任意数量和arena顺序；真实Local、可变/
捕获/未知值、对象分配和调用/getter保持存储与身份，不盲目删除检查。
字面量使用实际读取的parent grammar和ExprId，loop逗号/空前缀由实际
非省略项决定，原boundary/anchor保持。数值/构造契约不改变。长原始
字符串的输出增长、一般alias/SSA干涉和原变量归属仍是表示/质量缺口；
不能用新样本布局匹配填补。有效旧实现先RED，独立JS旧值、handler、
await/yield、member receiver及分配身份反例均用同一生产方案验证。

规则157补充：私有loop进入绑定复用首次完成store和全部观察包含证明，
候选for生命周期由已有LoopStmt/进入程序owner记录，退出后/handler/
finally旧值和capture保持。ForDeclaration的可声明后缀是语言语法投影，
不是固定数量、same-block、producer/opcode或编译器布局准入；多声明、
跨透明block、arena重编号和outer labeled continue均使用共同分析。
前序效果保留原进入顺序/handler，原label仍归loop，不把效果塞进RHS
改变NamedEvaluation。compound root/非声明交错尚未投影到声明列表，
明确保持表达式表示，不称为语言不变量或为此拒绝整个函数。

规则156补充：共同LoopConditionSyntax.body已明确继续执行而保持语句的
原发生点，printer的LoopBody按此打印。规则155错误把它保守包含在条件
表达式程序中，现结束该外层投影context并恢复native词法归属，再应用
体内自己的loop/nullish投影。该LoopStmt/StmtId身份是语法发生点的归属
义务，不是新增block/arm/PC/register布局条件，不重新识别compiler图形。
全部旧值/RHS/外层/for更新观察及capture/module义务保持，不消除SSA。
有效树先在初始化范围断言RED，实际解码循环不要求固定retained/following
body形状；三profile、分配/COPY/split、正反AST及实际record另验。

规则155补充：规则154的“空声明和初始化必须同一native容器”是保守的
表示范围，现由共同作用域证明替代，不再作为额外条件。一次迭代DFS
记录每个词法容器的子树区间，一次ownership census记录SymbolId全部
读取/写入容器的上下界；初始化的直接赋值完成是首次观察，且所有观察
均在该子树内，才缩短不可捕获私有存储的语法生命周期。RHS旧值读取、
外层/兄弟handler或finally观察、module/class/closure escape及未知区域
继续保留，不将它们当成布局条件。没有新恢复拒绝、局部CFG模式、固定
深度/读写数量或sample/name匹配。嵌套初始化/loop重复进入和反例用
同一实现；一般SSA投影、用户原变量和每轮capture仍未完成。
scope census还使用既有loop初始化/条件/更新和statement-nullish的打印
归属。被投影到for更新表达式的读取属于loop owner的scope；不能用
canonical体内包含关系证明其可见性。普通多写绑定的反例在禁用打印
scope映射的有效probe中RED，正常实现保留外层存储；这是词法可见性
义务，经共同投影owner证明，不是新root/same-block/序列准入条件。

规则154补充：私有结果初始化声明由canonical AST词法归属、直接语句的
顺序支配、全ownership读写census和真实capture/module escape决定。
目标的首次观察为赋值完成；RHS/提前读取、嵌套先写和后续update分别
保留原表示或mutable let。只改声明语法，不移动操作/合并SSA存储。
同一native声明容器是可见性义务，不是CFG同块/编译器布局限制；
真实三profile decoded COPY/split和相反AST arena编号均通过。
嵌套调用保存、loop/nullish表达式程序、cell/formal、capture/per-iteration
环境与未知区域是保留的表示缺口，不能通过更多局部模式扩展。本次没有
source/sample/名字、PC/register、数量、邻接或producer/opcode白名单。

规则153补充：规则152记录的retained callee失败已追到条件参数transport
的额外root条件。普通phase evaluator已按storage lifetime内联首次phi
读取，OperandSelections仍拒绝非root ValueCopy，导致PhaseCallReference
不能取得归属。现移除root/inline准入限制；纯语义、原输入/result/
canonical使用及共同Prefix/Scope、receiver和异常义务保持，不增加
sample/name、PC/register、局部序列、same-block或复制数量匹配。

既有三个通用调用测试先RED，实际10构造器record和Push普通callback
再通过，证明不限于最初暴露问题的应用。CallPlan仍要求实际AST拥有
成员Reference，未把暂存裸callee错误打印成成员或新增.call/Reflect
前提。其他不能取得owned表达式的retained Reference限制仍登记为
表示缺口；不因本次修复声称全部SSA transport/引用恢复已完成。

规则152补充：数值更新只能复用同一producer的实际私有结果snapshot。
这是存储身份/不可观察暂存义务，按typed producer/ValueId和新鲜树的
publication重建证明；不按same-block、PC/register、名字、样本、操作
序列或固定selection数量判断。原input/phi/cell/其他producer保持独立。
共同operand可用性证明结果不能提前读取，capture census排除转换中观察，
实际写入census排除额外修改。ToNumeric外层publication仍返回旧数值。

新增构造器配对验收同时暴露call_plan.cc的既有retained Reference缺口：
MemberCall仅接受inline/nested property，而实际callee是跨region的根。
关闭本次storage复用仍同样失败，已定位普通arrow函数而非super。
该表示条件不能声称语言不变量；不能直接删除后打印错误receiver/重复
getter，后续须以共同Reference/value/effect/exception模型替换。详情及
21/22实测结果见status.md；没有将失败测试改成忽略或INCOMPLETE成功。

规则151补充：初始化根由共同normal完成代数、statement/expression
ownership和SymbolId写入索引选择，不增加same-block、opcode序列、
PC/register、生产名字、样本、邻接或固定根数量的条件。loop条件读取
且loop内写入的绑定用于表示选择；它不是语言要求，也不把仅读取的
边界值准备强行放入for。候选定义索引保留重复写入和全部中间效果，
不假称reaching definition，不合并storage或改变执行次数。

进入程序支持跨任意透明block；原表达式、来源、scope和handler不变。
控制相关进入、声明/绑定、handler和label边界的保守限制是当前表示
缺口，不是VM不变量；TDZ反例直接验证不能移到声明初始化之后。
只新增表达式initializer，不推断for let/每轮环境，未恢复更新保持
body原位。144真实三profile COPY/register/split/handler变体与156个
arena/200/201/801深块/800依赖符号、只读gate、scope/handler/TDZ/
await/yield及请求反例定向验证，事实见status。阶段一完整风格仍开放。

规则150补充：共同completion摘要区分owned break/continue；继续程序由
条件实际读取的绑定、符号定义依赖和原操作序形成，不依据++/opcode/
寄存器/PC、生产名字、样本路径、局部序列或固定guard/COPY数量选择。
全部continue目标在所选程序中的覆盖证明执行次数；break/return/throw
保留body。覆盖计数没有固定阈值，是各个原transfer身份的完整覆盖，
不在另一份完成路径证明之后新增布局条件。

只跨无绑定/label的语言block，Expr/Block/If按同一完成代数组合；原
scope/TDZ、handler及每轮环境保护保持。Try/声明、一般分离继续程序和
member alias状态更新仍是实现表示边界，不能叫VM禁止for。原初始化
不移动，canonical AST及source identity不改变；不能按当前PasteBoard
最后一个循环新增branch/update图形匹配。three-profile COPY/register/
split、arena重排、条件update、部分写入throw、await/yield和scope/handler
反例的定向证据见status.md。风格仍有初始化、phi及每轮绑定缺口。

规则149补充：首次ValueCopy只因输入是SSA ValueId就保留snapshot，是
表示限制，不能在共同availability/unique-use/no-write/effect/exception
事实成立之后另作准入。现在用EvaluationLiveness的typed存储lifetime替代
这一律限制，phase planner/verifier共享原PhiCopies epoch与效果/handler
证明；首次读取在exact alias图保留，不以alias搬运回放producer。

raw CatchDefinition只具有handler scope，当前phase层的移读scope证据
未齐，继续materialize并明确为保守表示缺口。旧unique-fallthrough
corridor/one-op phase block限制未扩展，也不能宣称语言禁止跨该布局。
不存在新样本名、PC/register、opcode序列、same-block、相邻、producer
名单或固定COPY数条件。72个真实三profile register/copy/split/handler
变体与独立原throw/参数返回identity反例验证本次边界；native for和
一般跨branch/scope的读取仍沿共同模型推进，不盲删语义校验。


规则148补充：loop一直输出while(true)是共同syntax表示限制。新增
LoopSyntax依据已验证树的正常完成/owned break目标作组合摘要，不按
opcode、register/PC、名字、same-block、相邻、producer或固定guard数量
分派。Block/If是所有源码的语言所有权结构，不是某个编译器CFG形状；
任意表达式前缀/嵌套decision和透明块复用同一完成代数。continuing arm
保留原block/scope，不新增body图匹配或copy深度分支。

绑定/label的检查保护真实scope、TDZ、每轮环境及transfer目标。现guard
表达式不能表示声明或try/return/continue完成，是明确的保守表示边界；
不把它描述成语言/VM不变量，也不直接删除原identity、effect/exception/
value-flow证明。退出前effect同样保留，不能用纯break外观丢弃它。36个
三profile实际解码copy/register/split变体、arena重排、复杂退出、raw throw、
finally、await/yield及TDZ反例有独立定向证据；for/SSA binding仍未完成。

规则147补充：旧member path在中间CallExpr处不传播，是后缀链的表示限制。
共同postfix path现在沿原MemberExpr.base／CallExpr.callee依赖自底向上
保留同一首个reference/access，成员／值调用与调用返回值可继续组合。
不新增操作名单、同块、邻接、序列、producer集合、寄存器／PC、selection
数量或样本分派；原三域guard／形成／TDZ／identity／effect／异常义务保持。

CallReference仍区分member receiver与detached value invocation。把成员
值调用改成native member chain会错误恢复receiver，故该表示继续原条件，
不是盲目删校验；调用返回值的值调用则没有Reference，可原生继续。首个
optional eval必须间接；后续链接不得加?.掩盖异常或加括号结束短路。
任意节点顺序、200/201/402、三profile真实解码／201复制拆块及独立
getter/参数/receiver/异常/eval反例证据见status.md。不同reference及未融合
formation/alias仍是表示缺口，不作为完整函数的新拒绝条件。

规则145补充：nullish投影要求terminal member的直接base是稳定reference，
是复合member spine的表示缺口，不是语言约束。现在共同MemberExpr.base／
CallExpr.callee依赖调度自底向上保存首个access及SymbolId／This owner，
一次摘要即可投影任意长度的原member chain。named／computed keys与参数
保留原ownership，未增加producer名单、操作序列、selection数量、同块、
邻接、寄存器／PC、graph shape或样本分派。原三域guard／形成次序／TDZ／
identity／effects／exception证明不变。printer只在首个access加入?.，后续
member mandatory，并保留真实callee receiver与原节点range；中途加?.或
括号的错误mutation必须被检出。逆序arena暴露的callee依赖缺失由共同
工作队列修正，不能按depth或arena顺序特判。分离形成、一般alias transport
和跨reference整体chain仍是表示缺口，不当作完整函数恢复的拒绝条件；
详细200/201/402、三profile decoded及实际record证据见status.md。

规则143补充：移除TreeGlobals的整函数局部名称union准入，接入原共同
structure遍历的实际active lexical scope。global、realm、Symbol和arguments
工厂读取共用spelling索引；不按兄弟块数量、布局、声明邻接或名字名单
选择恢复。全局不被真实destination/local binding遮蔽仍是语义义务；当前
scope的TDZ声明仍拒绝。损坏scope/ownership不能通过无冲突名字取得许可。
0/1/200/201/402/804个兄弟块与前后读取、有效body遮蔽和损坏AST已有独立
测试，实际decoded global/family回归保留。固定语料未新增complete；旧G2
来源映射切片的括号oracle失败与暂缓状态见status，不伪装为通过。


规则142补充：原可写class初始化一律打印let/class表达式是表示限制。现在
原共同ClassNames通过lexical scope、实际symbol/module/capture target与
heritage遍历证明新增self scope不会改变真实引用后，printer支持原生class
声明。runtime name与目的绑定一致是必要的命名语义边界；kLet/kConst区分
防止扩大外层写入许可，不是按类名或源码匹配恢复。constructor/member/
initializer完整性仍由原分析负责，未知body继续采用表达式和明确partial。
没有新增同块、邻接、producer名单、固定数量、PC/register或图形状条件。
直接initializer是声明语法的适用上下文；未融合的创建时点snapshot/alias
仍是共同值流的表示限制，复制/拆块变体继续恢复并通过独立行为对照。

原ClassExpr/DeclarationStmt和来源ID保持，class body/super/accessor等复用
同一printer；default expression、const binding和真实可写外层类引用保留。
实际解码的base/derived、复制/拆块、TDZ/namespace、mutable outer storage、
动态父类、原异常及错误self scope/hoisting/名称/参数变体的证据见status。
未把消除let carrier等同完整fields/globals/signatures/body结构gate。

规则141补充：精确Boolean曾只由当前producer/literal的局部类型识别，原
Boolean/null refinement不能区分null，COPY与phi后的布尔事实随之丢失。
现在由共同ValueKinds/sparse值流保留Boolean，混合null/内部值继续弱化；
源码只查询事实，不增加copy深度、同块、相邻或分支数量准入。结果事实
不能删除getter/效果/异常/执行次数证明，也不能认证未证明的输入环。

SelectionOrigin曾只允许logical使用CombinedOrigin，透明Boolean转换与
conditional组合时被拒绝。这是表示限制，不是语言义务；现统一交由原
来源correspondence核对成员与unique owner。该校验另区分原scalar predicate
执行表达式和已由新鲜TreeFlow证明的selection contextual branch标注：
context只能属于那个selection，不能计作原predicate覆盖。三profile的
复合条件/Boolean-null/COPY/split/SCC与实际错误origin、arm、getter次数
反例验收；生产不按pasteboard、方法名或错误文本处理这个缺口。

规则140补充：直接FunctionExpr／ClassExpr曾因缺少default NamedEvaluation
表示而整体拒绝，本次由共同typed命名上下文及expression grammar取代该
限制。owned函数body与明确runtime-name证据属于身份／可观察名称义务；
缺失证据不是空name。已有slot／scope／lifetime／partial／捕获检查和class
bodies／名称作用域证明保留。与default名称相等是必要文本语义边界，不是
函数名选择恢复算法；其他名称使用原envelope，严格V1额外分配合同不放宽。
不增加opcode序列、PC/register、同块、图形、producer或固定selection准入。
括号保留原创建时机及class内部scope，错误hoisting／外层binding变体独立
检出。三profile直接解码及原模块split/register/loop回归、200/201/400
family规模和语义反例见status.md；private class alias与一般绑定写入／TDZ
投影仍需共同证明，不能按元数据类名或一次store盲目替换。

规则139补充：RecordTree移除后续arm/loop module assignment要求初次声明
位于物理block 0的限制。共同ControlPlan仍拥有native声明位置；每slot保存
其真实首次声明OpId，需要时只运行一次当前ValueProgram的VerifyValueFlow。
同块operation order／跨块dominator证明原声明已完成，source tree-flow仍核对
具体scope、module target和store来源。没有额外入口块、邻接、opcode序列、
固定register/PC、producer/count或样本条件；也不通过移除scope/TDZ、身份、
effects/exception证明来扩大覆盖。条件首次初始化和此前write仍属于未贯通
的native declaration/lifetime表示，不能误称语言不允许；catch需要自己的
successful-Commit证明。本次三profile实际汇合、loop、register重分配及
1/200/201/400/800 split的54 ESM/57 mutation/6 refusal覆盖边界，完整record
独立验收与阶段一仍需各自证据，详见status.md。

规则138补充：SourceTree 移除“所有 formal 都有 debug 名称才保留任意名称”
的表示限制。ParameterOffsets / RecoveredParameters 逐 ABI ordinal 使用 typed
absence，真实原始 SSA/Before/Commit/Catch、copy/phi/SCC 仍证明名字关联；
不按默认 prologue、寄存器/PC 布局、同块或样本补名字。单 ordinal 的范围
冲突、非法名字及跨 formal duplicate 只撤销对应候选，不能后续复活；读取/
file-change/resource 错误保持。legacy 全集合限制仍隔离在它的 text adapter。
实际 source formal/可写 cell/global/module/capture 身份保持独立，旧共同
NameReservations/enclosure 避免新增名字遮住真实 descendant callee。24 个
新增 decoded family case 加不利 shadow mutation、ordinal 缺失/拆块/混合
phi/200/201/402/804及真实 NavPageMap 方法行为覆盖这些边界；不扩大为
所有 source signature/type 或 UI/platform 语义完成。

2026-10-06 文件名边界补充（结构输出，非新增方法恢复规则）：contextual
source-path planner移除entry==package、entry不得含slash及ASCII-only三项
表示限制。现由既有ABC SourceIdentity/PackageSource adapter、全文件排序
namespace规划和共同路径编码负责；入口、包名和版本分别保持文本身份，
Unicode scalar按UTF-8可逆转义。多入口/版本数量只决定输出目录区分，不
参与方法语义准入、producer/selection匹配或样本分派。实际文件名证据
唯一性、成员范围/owner、read/resource失败、路径长度和碰撞义务保留。
不支持的filename wire format/suffix/relative spelling继续descriptor fallback，
明确属于表示缺口；不把source identity当作字段、类型或函数正文的证据。
record顺序反转、真实字符串读取、Unicode/percent、200/201/400/800及不利
namespace碰撞覆盖这些边界；固定五ABC六模式的所有源码/位置映射内容
按entity逐一不变。细节和复杂度见[record-structure.md](../record-structure.md)。

规则135补充：ValueRestArguments / ValueFrameFunction 的结果复用真实 native
rest/self binding，仍保留原 operation/evaluation/origin。指令 adapter 定义
原生值身份，TreeOperands 独立检查实际 formal/self；没有追加同块、邻接、
固定 producer/selection 数量、图形或样本条件。TreeFlow 的一次 source
assignment/update census 证明复用 binding 未被写入；captures 仍由共同
cell ownership 指向独立可写存储，不把 source spelling 当作存储身份。
ABI 保留原 rest 物理标量不可读、一次分配、source write 为零；移除恰好
一次 source reference 的旧表示限制。printer 与来源传输共用 initialized
parameter/self 纯读取省略：只允许实际 ExpressionStmt 的两个节点处于
同一 owner 内零宽区间，不放宽 TDZ/cell/module/global/getter/phi/exception
存储检查。普通根、nested eager snapshot、跨块、分支/COPY/leading formal
及插入 getter 回归证明布局变化不需新分支；错误 rest/self 和 formal write
仍拒绝。没有扩大既有 predicate snapshot 等 legacy fast path 的布局限制。

规则134补充：captured参数名仅由真实allocated cell元数据提示及共同
ValueIdentities的ParameterEntry身份关联；copy/phi/SCC和block split共用
同一分析，不匹配first-store、immutable、固定寄存器/PC、同块或样本。
名字冲突仅保留合成拼写，不拒绝恢复；cell提示不证明原formal源码名。
NameId intern只代表文本，formal和cell保持不同binding；共同tree使用
已有formal排序索引避免同名，原storage/capture/TDZ、reference identity、
free-name shadow、effect/exception义务保持。incoming cell的另一activation
归属来自共同CellPlan，不把图布局当作归属证据。ordinary/phased、copy、
等源/混合phi、copy cycle、later write及200/201增长覆盖这些边界。

规则133补充：真实debug formal的命名adapter显式区分legacy writer与
共同SourceTree域。已有source identifier规则允许$及旧私有prefix名字，
不把writer namespace当成语言不变量；reserved/非法名字仍拒绝。真实
entry来源、scope/ABI、duplicates与资源义务保持，descendant global/module
冲突使用既有共同引用命名规划。80个新增真实metadata fixture覆盖
straight/split等价变化及不利名字/真实shadow；不增加opcode、PC/register、
body producer、同块或样本匹配。legacy默认限制保留在隔离adapter，
完整签名及Unicode等表示边界仍是工程覆盖缺口。

规则132补充：family在命名前一次准备共同syntax/module aliases，以live
ValueGlobalRead和实际module alias建立name/owner排序索引。真实incoming
父子边与preorder occurrence区间限定查询；metadata局部/formal偏好及
合成名字都避开当前子树的引用，不能用同名提示遮蔽原global/module。
这个callable子树粒度是保守命名选择，不是输出准入；实际block/creation
scope、capture、TDZ、effect/exception与write校验仍由原共同分析证明。
不增加retry次数、同块、producer、寄存器/PC或样本形状条件。tree的
标识符校验不再套用legacy `$`/ClassValue/MethodSelf私有namespace拒绝；
语法与真实shadow继续检查。legacy限制仍隔离在旧writer/旧命名adapter，
不宣称整个工程已移除。外部wrapper/seeded record root保留独立scope义务。


规则131补充：参数debug名不再要求entry MOV prefix或固定五条captured-this
前导。实际range start观察复用original CFG/dispatch、typed语义和RegisterSsa；
entry来源经透明copy/phi一致性建立，Before/Commit/Catch异常时间保留。
未知语义/原始suspension只沿可达控制/handler边传播未知frame事实，不能
给下游值授予身份；不把后段未知当成入口name的全函数布局限制。
命名提示的上游优先级由实际def-use SCC建立，不用PC/register/copy距离；
独立root冲突仍保留合成名，单一copy cycle不会成为自己的冲突ancestor。
没有样本分派、producer名单、同块或局部指令序列；未知后的观察与不完整
formal debug集合仍是表示覆盖缺口，不能作为语言不变量。

规则130补充：普通/分阶段callable的syntax adapter接入既有scope literal
命名器，提示始终按真实allocation/slot绑定；cell ownership、capture lifetime、
初始化、family free-name visibility由原共同分析证明。没有新增opcode序列、
同块、register/PC、producer名单或样本分派。reserved或当前name arena冲突
保留合成名；普通family的跨代free-name shadow仍由原enclosure拒绝，其
generated-name retry尚未接入，是表示缺口，不能描述成语言不变量。
元数据局部存储名不证明formal名，也不证明const或own class field语义。

规则127补充：optional call 复用既有 nullish 域解释、reference formation
及原 CallExpr.reference。成员调用保留实际 receiver，值调用保留存储的
callable 和间接 eval，参数/key 仍属于原 call。准入说明的是语言短路、
结果及 reference 身份义务，没有新增 opcode/PC/register、固定 guard
数量、同块、名字或样本匹配。条件之外的调用继续执行，不被扩大短路
范围；不同 base、缺少 null/undefined 证明或有 fallback 效果时保留
原 conditional，不拒绝完整反编译。既有 effect/exception/flow/origin
验证保留。更长链是表示覆盖缺口，不能作为语言限制。
用户要求当前修复结束后，先解决实际 INCOMPLETE/UNRECOVERED 的语义
支持缺口，后续 optional-chain 表示优化后移；不恢复周期审计/RSS。

规则126补充：未融合的闭合条件族现在在原分支写入phi binding一次，
后续任意观察保留该绑定，不把single eager use当成所有条件表达式的准入
规则。单使用点融合的execution/catch检查保持独立。原位置candidate
共用root-use、EffectOrder、真实phi输入及external observation义务；
根predicate snapshot原位保留，child prefix留在选中的原控制臂。
整个族先绑定真实source control，再授予prefix归属；bottom-up及parent
闭合检查去掉缺失child/root的候选。不会因try边界绑定失败提前吞掉getter。
独立ExpressionScopes使用原try layout核对ordered phi/prefix的实际AST
protected/handler范围。原位置带pre-throw copies的prefix仍缺少staged
表达式表示，不能把这个限制描述成catch语言规则。
Phi输入索引复用已经检查的flat alias，而不是把STA/MOV当成另一次观察；
真实UseId、可用性、全路径必达与异常图保持。字符串和其他生产者共用
同一描述及证明，没有字符串、PC/register、样本或固定深度分派。
多次观察已覆盖闭合条件族；general bundles/reconvergent tails/constructor
及其他未完成表示仍开放。新能力没有恢复暂停的周期审计或RSS测试。

规则125补充：phased nested-arm不再要求原phi只有两个输入。共同正常
CFG后序路径索引保留原EdgeId，使用已有SelectionChild/partial SelectionRegion
表达共享phi的子树；原叶边及child各有唯一表达式父归属，完整root才能
消费原phi。child没有伪造input或中间phi。共同root-use/EffectOrder/catch
检查全部子树成功后才发布group执行归属；失败时保留原始语句和异常范围。
原inline/module roots统一使用functional forest，不再用OpId大小推断父。
TreeBuilder从control adapter取得真实Commit分支，不用空phase的最后操作。
identity predicate的combined origin按已经验证的条件节点核对，来源成员
独立验证保持。没有固定嵌套数量、同块、指令序列或样本分派。
此路径仍使用现有单表达式phi edge bundle；多次观察的phi materialization、
共享reconvergent tail、general staged arrays及旧member/joint corridor仍为
表示缺口，不将这些限制描述成语言不变量或以新局部模板扩大旧fast path。

规则124补充：嵌套phased selection的实际syntax consumer与execution owner
分别保留。inner phi经纯comparison进入outer decision时，不再要求纯
comparison具有throw dispatch；实际catch签名来自共同inline root或已经
检查成功的外层selection。按实际consumer及operand order分组，以source
root依赖从外向内检查，各group/依赖只处理一次。未通过的parent、cycle
不会授予owner；这表示表达式放置证明尚未闭合，不是新的布局不变量。
原phi/transport、arm执行、receiver、effects/exception staging和最终
interval义务继续由各共同分析拥有。fresh verifier独立重算execution，
不从plan字段自行授予成功；对象字面量复用已有forest、对象归属及printer。
无optional-chain字节码模板、opcode序列、PC/register布局、producer名单
或固定selection数量条件。原candidate discovery/member prefix/joint suffix
仍有corridor表示缺口，不因本项移除必要异常检查或宣称全部条件均支持。

规则123补充：direct phased条件的prefix改由真实root-use方程与共同
EffectOrder证明。reverse-use Kahn求解要求所有外部consumer归属同一
terminal owner，允许owner内部多次使用；callee仍由Reference拥有。
pure execution anchor只把执行点交给共同前驱/必达分析，不伪造效果。
完整原CFG Commit支配关系、真实catch签名和独立重算仍保留；条件前缀
成功后不追加single-entry corridor、same-block、相邻、opcode序列或
producer名单。原forest的sequence/snapshot保留getter一次读取及raw
VM predicate，不通过重复getter改善外观。register aliases/copies/拆块、
200/201/402和getter后return/纯循环/debugger反例覆盖执行次数及顺序。
pure-only snapshot保持原绑定位置，不为搬进条件额外生成赋值序列；其
后续绑定消除仍是缺口。suspension/constructor-frame等协议仍由共同
DescribeEvaluation的eager expression能力区分，不靠opcode producer名单。
nested selection predicate、member prefix及joint suffix仍有旧表示缺口，
不把这些能力限制解释成语言不变量，也不以新的局部匹配扩大旧fast path。

规则122补充：已获得共同表达式/条件归属的phased字段RHS，现在通过
functional source forest及投影EffectOrder组合整个对象初始化。原
LiteralPlan仍证明身份、完整own定义和无提前观察；原allocation root/
snapshot保留。共同全路径前驱/必达链成功后，不增加同块、相邻、局部
opcode序列、producer名单或selection数量条件。完整CFG支配关系证明
external leaf在allocation可用，未归属的pure late snapshot仍在原位；
原始catch签名、执行次数及receiver义务保留。fresh verifier重建融合前
的消费者并独立重算对象能力，复用共同ObjectExpr/TreeFlow，无新writer。
三profile、register alias/copy/拆块、200/201/402、barrier/late leaf与
ownership篡改，以及83个独立重复成员调用行为覆盖正反例。
effectful predicate prefix、general staged array及旧nested/corridor仍是
实现缺口，不能描述成语言不变量；固定五ABC输出字节本轮未改变。

规则121补充：phased LiteralPath原未消费共同EffectOrder，已在分配处
可用的RHS仍受直线fallthrough/corridor限制。现共同分析接受normal/phased
SSA，效果方程仅沿正常边，成功Commit可用性由原始完整图支配关系证明；
catch entry独立开始效果历史，真实Return不被合成Commit末端遮蔽。
对象/数组共同复用exact predecessor与must-reach链，证明成立后不追加
同块、邻接或corridor准入。绕过、getter、可能不终止的纯循环及catch读取
部分对象仍不能获得融合能力；原def-use、异常与catch-copy义务保留。
late/conditional RHS、nesting corridor及空纯分支打印仍是实现缺口，
不能将本轮交付称为全部phased对象或源码风格验收完成。

规则120补充：phased selection原限定成员调用argument，普通eager消费方
即使共同控制/唯一使用/效果/异常义务成立也只保留phi snapshot。现共用
PhaseSelectionOperand，typed owner区分直接消费及真实成员Reference；
消费能力来自DescribeEvaluation，保留NeedsSnapshot、receiver及predicate
边界。原join-to-consumer逐选择Inert遍历改用既有normal-interval效果索引，
O(1)查询，不按同块、adjacency、样本或选择数量准入。复制/拆块及中间getter
反例通过实际字节码和独立JS检查；已有candidate/corridor发现限制与producer
能力名单仍是实现缺口，整个staged-to-native object还未完成。

规则119补充：异常表达式调度原要求消费方有result并属于Expression
操作子集，普通字段写入因而不能承接共同区间已证明的RHS。现消费能力
取自DescribeEvaluation的eager输入与source能力；Reference/key边界、
predicate snapshot、唯一canonical使用、效果后缀及catch copies仍检查。
native literal RHS保留其allocation区间归属，staged定义是语句根，
不再一律固定其RHS。builder/fresh verifier共同重建这一区别。
resultless consumer是最终执行owner，缺少匹配catch证据时立即保留快照，
避免一次失败外层融合改变已合法的内部Reference归属。此证据缺口不作为
语言禁止语句内嵌表达式的理由。现存producer能力名单、phase corridor
及整个staged-to-native重建仍开放，不靠更多局部布局扩大它们。

规则118补充：普通selected object的ObjectRoute在共同Domain已证明
分配/字段/消费的效果区间后，仍额外要求allocation.block等于首个条件
header。现删除这项重复布局准入，沿用已有直线前缀及fresh Verify方程。
对象使用统计、依赖producer和forest receiver共同解析已验证的alias
身份；复制不算额外观察，但复制后的实际逃逸/额外消费仍进入统一统计。
三profile真实解码的1/2/200/201/402复制拆块规格恢复完整嵌套对象表达式；
带同样前缀的debugger barrier/共享对象反例仍拒绝融合，Node独立行为
对照共5,600场景通过。没有增加样本、寄存器、PC或指令序列匹配。
phased staged-to-native、非直线前缀，以及ObjectRoute现存物理字段顺序/
join候选限制仍是开放的实现缺口，不把它们描述为语言不变量。

最新替换状态见本页规则125及各项补充。历史候选不是当前实现的证明；
未替换项继续开放，不能将局部交付称为全量审计闭合。

规则114补充：ClassSelfOrder的初始化观察证明原仅扫描String/Copy，
这是封闭表达式分析的实现缺口，不是语言不允许复合字段初始化。现由
共同ClosedValues使用source evaluation capability、真实效果/异常、
语言输入和exact copy/phi SCC身份，稀疏传播上下文无关值；不追加
producer名单、同块、相邻、selection数量或源码/样本匹配。同一身份
phi可以传递，多个不同选择值不能凭臂内纯净获得同一封闭结果；参数
类型不等于闭合，frame/lexical/global/heap/捕获仍有真实观察义务。
ClosedClassFields保留共同EffectOrder的单次字段链和真实receiver/
DefineField/owner/self-cell证明，控制角色复用共同shape。原normal CFG
证书的phased缺口及有真实效果/异常RHS的表达式观察证明仍未闭合。
实际生成的复杂字段使用原FunctionTree/ClassStaticFields；36份三profile
类源码、540独立行为、反向/拆块/复制/身份phi/重复输入及反例已验证。

共同typeof printer原给全部操作数加逗号。现只为GlobalNameExpr保留
强制取值，防止未解析名称异常被typeof吞掉；符号TDZ和其他值表达式
沿用原语义及优先级。此分派依赖语言AST reference类型，不涉及原指令
或CFG形状。固定五输入的既有typeof表达式简化，无完整record降级；
独立配对静态类/Content局部检查不等于全部record或阶段一完成。

规则113补充：普通source evaluation原假定输入已经简化，将原始
ValueCopy按表达式合并来源，破坏首次保存赋值的计算owner。这是模型
缺口，不是语言对复制数量、块布局或指令相邻性的要求。普通与异常
路径现复用既有copy/phi SCC身份事实、canonical observation census、
PhiCopyUse投影及原始anchor；共同Use构建器与保存区间查同一身份。
计算与传输不再争用一个赋值来源，snapshot/operand/origin校验保持。
只有实际身份等价方程允许投影，多个锚点、无锚点、scope与内部值义务
继续保留。原始/简化、三profile、长复制链、寄存器交换、拆块、效果
barrier及真实汇合的完整树/行为验证，另有身份/consumer/target/来源
与phi projection篡改反例。原来的同参数phi测试另保留为空schedule，
真实并行复制测试改用不同参数/receiver身份；不把强制生成临时搬运
作为语义要求。未改默认数值合同，未宣称全量限制审计或阶段一完成。

规则112补充：普通conditional恢复原先重复限定ToBoolean/NOT和严格
相等，而共同BooleanEvaluation已经拥有全部比较结果事实。现用共同
Boolean结果证明VM false/zero分支与语言truthiness相符，不按比较名单
定义源码条件表达式，也不把任意Number视为Boolean。既有def-use、
selection arm归属、效果/异常和来源验证保持。

普通logical Domain原遗漏header之前的直线执行块；纯control transfer
又被保守OrderedEvaluation计为一个事件，导致等价拆块后callee仍是
跨region临时量。现一次索引普通控制边的直线执行关系，将该前缀纳入
同一Build/fresh Verify效果方程；纯control anchor依据共同shape和原
无效果/无异常事实不推进语言事件时钟。原来取得的callee、receiver及
条件参数形成一个原生Reference调用；CallPlan检查保持，未使用.call。
单incoming/单ordinary successor是直线执行次数的充分证明，不是语言
不变量或额外Reference准入条件。一般非线性前缀、跨控制literal和
历史开放项仍是实现覆盖缺口，不能把本次称为全部图形限制消除。

已初始化cell guard原在快照census中抢占首次使用，又在selected
subtree中成为额外producer限制。现两处复用IsInitializedCellGuard，
fresh verification检查实际初始化/read/revision/owner和原anchor；
不为guard添加指令模式，不将cell读取视为纯操作。三个profile、十种
比较、复制、1至4块拆分、取反、cell快照及200/201/402真实完整树和
独立Node行为均验证，consumer/初始化事实篡改拒绝；实际FollowView
先ABC生成再读sidecar，注册回调6,426场景通过。固定五输入无完整
记录降级，四份已有源码的条件/快照表示变化逐份检查；完整record、
构造器/UI及阶段一全体验收仍未完成。

规则111补充：普通LiteralPath原未接收共同CellEvaluation，因而把一个
已证明初始化的lexical read后的guard当作额外消费者和效果，拒绝合法
的对象初始化。普通构建及fresh验证现显式传入同一cell事实，每次独立
核验revision、实际环境/写入/读取和初始化owner；use与效果区间的
两处census复用IsInitializedCellGuard，不增加ValueGuard生产白名单、
opcode序列、相邻操作、样本、寄存器或PC匹配。缺少或伪造证明仍拒绝，
Language值域本身不能授权移除guard。捕获owner的条件义务仍须家庭
分析闭合；这份初始化证明不保证闭包不可写。

解码回归包括三profile、复制、对象分配前纯块拆分、嵌套对象及2/200/
201/402规模，实际树保持原生ObjectExpr。getter的次数、receiver、
顺序、原异常、payload身份和新对象/属性描述符独立对照。旧异常fixture
将kPhiInput误解为纯producer的断言在修改前HEAD也失败；现由既有
fresh树验证及带getter/异常的Node对照检查原执行位置，不删除效果校验。
异常LiteralPath的既有语义保持。普通字面量初始化跨控制流的完整泛化、
剩余FollowView成员调用、raw-copy来源及历史开放项仍待共同模型恢复，
不能把本次贯通称为所有布局限制或阶段一验收完成。

规则110补充：实际共享条件遇到已经证明初始化的cell guard仍受
EmitDecision自己的inline/module-guard名单拦截。predicate及normal
linear prefix现复用同一EmitBlock，不追加cell-guard特例；语句根和
环境声明使用原共同staging。fresh flow先由IndexPlacements证明
实际cell/receiver/class/hole等anchor语义，再验证其原位置，不增加
第二个producer准入。初始化事实、anchor位置/来源篡改均拒绝，copy/
拆块/反向比较/条件内局部作用域无需新匹配。原snapshot来源校验未
放宽；五个实际tree失败、input-only omission及历史开放项仍待恢复。
此项是已定位重复条件的替换，不宣称全量审计或阶段一完成。

规则109补充：语言算术是显式SourceContract前提，经共同typed数值规则
贯通normal/phased SSA和linear分析，不以样本、数值碰巧安全、opcode
序列、PC/寄存器、同块或producer名单选择恢复。默认解释器表示前提
保持，语言输入、receiver、效果/异常、scope和来源义务仍由原分析负责。
普通二元表达式/copy/块拆分及复合优先级使用相同树和printer，无第二套
布局准入。遇到raw copy transport的snapshot来源模型缺口时没有删除
origin校验；两次局部放宽已全部撤回，后续必须共同区分计算来源与传输
wrapper来源。类成员部分输出目前只传播input gap，不能传播tree gap，
新模式的7个typed tree失败因此暂时没有部分源码；这两项是实现缺口，
不能描述为语言禁止，也不能计作阶段一或全量条件审计完成。

规则108补充：普通 ControlDecision 路径中的语句根现进入共同 FunctionTree
语句 staging，以块内私有条件变量及同层 if 保留执行条件和顺序，不再
把“必须是 inline expression”作为这一表示的要求。选择依据是共同
EvaluationKind::kRoot，不按 debugger 或其他 opcode 生产名单、样本、
PC、固定 guard 数量、寄存器或同块。共享/最终 fallback 保持原 owner。
独立 AST 检查承担保存身份、极性、私有访问及语句顺序的真实义务；
copy/拆块/反向比较无需新生产分支。原异常相位的 statement-only 前缀、
catch staging、一般语义输入失败与历史未替换项仍开放。本项不是全量
审计或阶段一验收闭合，规则106所述普通前缀的12个拒绝用例已替换为
完整源码及行为验证，不能将原 typed 拒绝记录继续当作完成证据。

规则107补充：既有nullish抽象解释新增AssignmentExpr/SequenceExpr的
语言转移规则及按路径的有序reference formation。typed SymbolTarget
写入与赋值结果是同一RHS值；用原ExprId保留整个assignment/RHS，不按
局部assignment形状、getter/call名单、两个guard、寄存器或同块选择。
每个可能路径的形成 occurrence及其先前读取必须相容；不能提前到旧值
读取之前、丢失另一个赋值或把条件形成改为必执行。这些检查承担实际
执行/身份义务。不同guard数量、反向arena、copy/块拆分及任意RHS组合
不需要新的生产分支；已证明SSA/效果/来源不再额外受布局条件拦截。
当前native base引用一个保留的原ExprId，分离的多次形成效果暂未合并；
这是表示能力缺口，原条件源码仍完整输出，不作为语言禁止或整函数拒绝。
不同副作用fallback occurrence、一般alias、optional call/整链和历史
未替换项继续开放；此次不宣称全量条件审计或阶段一验收闭合。

规则106补充：已proved retained SSA的fallback改由共同四域方程解释
strict null/undefined比较、NOT、truthiness及shared-arm条件合并，原
saving UseId/assignment/phi/effect/exception与instruction origins保留。
没有根据赋值语法、getter producer种类、两个guard、寄存器或块布局选择。
TreeOperands原unary/copy/branch名单在fresh语义证明之后重复拦截binary
比较，现删除该额外producer条件；保存身份、逻辑运算和边选择检查保持，
三项实际树篡改仍拒绝。decoded copy/拆块/反向比较/Boolean中间结果与
完整HotListItemView配对分别验证，未借配对源码生成。
条件间debugger暴露既有statement-only决策前缀kOwnership缺口，12例
没有完整源码，不计为行为成功；没有删除barrier或为它新增布局匹配。
其他alias、optional链/调用和历史未替换控制条件继续开放。

规则105补充：PlanNullishSyntax共用三个值域及typed结果身份恢复??，
不要求固定guard数量、producer列表、CFG同块或literal池编号。fallback
保留原AST子树，调用/getter/sequence仅在nullish路径执行。重复UTF-16
literal内容以一次排序规范化，false/0及正负零不混同。不同binding的
谓词不能因两个分支同值或最终truth已知就消失：TDZ读取仍可能抛出。
新增两项TDZ反例在实现中先复现错误投影后修正；独立行为测试要求保留
异常。首次effectful读取/赋值前缀的共同快照与alias还未实现，保留展开式；
此缺口不作为语言不变量，不用新增局部assignment/opcode匹配扩大支持。

规则104补充：原生optional member使用null/undefined/other域的共同
抽象解释，按SymbolId或ThisExpr.owner关联原稳定读取。允许严格比较、
NOT、AND/OR及条件组合，不要求固定guard数量、顺序、CFG块或表达式
arena顺序。成员base/key与外部call/member边界保留；纯条件证明永不
执行的opaque arm，来源事件沿完整AST所有权记录，不扩展字节码匹配。
opaque效果分支不能仅凭长得像optional而删除；不同binding、缺少null
路径、非undefined fallback和truthiness均不能替代nullish语义。
1/200/201/402组合、反向arena、计算键/异常/外部value-call与member
分别验证，实际CommentItem配对通过。尚未实现原生optional call叶子、
effectful base快照/alias和整链压缩；完整family仍核对子函数owner发布，
不因为不可达就伪造子函数完成。这些实现缺口不作为语言不变量宣称。

规则103补充：构造器尾部receiver完成复用共同ImplicitTailCompletion，
按typed callable、ThisExpr.owner和真实AST body位置选择原生完成表示。
不增加ABC的同块、PC、寄存器、样本或opcode序列准入。实际body尾部
是安全语法投影的边界；嵌套try中的this读取可能抛出并进入catch，不能
盲删。普通函数receiver返回、提前返回、别名/属性/compound/call均保留；
更广的冗余完成消除仍需控制及异常归属证明，未宣称本次已实现。
24组语法fixture/8,640行为场景与实际HomeModel配对分别验证；语法fixture
不冒充原ABC的完整语义发布。其他历史恢复形状限制仍待共同模型替换。

2026-10-03，基线 87176c10。此为本次明确请求的审计，不恢复定期审视。
目标是查出把编译器局部形状当作恢复准入条件的实现，并规定后续通用替换方式。
本次覆盖 src/include/tools 的样本身份文本搜索，并人工检查调用引用、条件表达式、
谓词快照、rest/派生构造器和异常类集成的条件。不是所有生产分支已逐行审计。

## 结论

本节及下表记录 2026-10-03 的历史基线；最新核对见文末
“2026-10-04：当前引用校验与扩展审计”。已替换项不能继续当作当前缺陷报告。

此次文本搜索没有发现以 pasteboard、WindowUtil、Immersive、PushMessage、
EntryAbility、Widget、hilog、JSON 或 sample 路径进行生产语义分派的实现。
仅有 fixture/sample 的说明性注释。文本搜索只能支持这一有限结论，不能证明
没有隐蔽特例。以下确实存在的是以局部布局或子集形状限制恢复能力的实现。
它们不能被称为语言语义要求，也不能继续靠追加形状匹配扩充。

## 初次审计发现（历史基线）

下表保留首次审计的发现；不是当前仍有这些条件的声明。CallPlan同块、
predicate producer/strict-comparison、单selection及computed phi Commit
邻接门槛已分别替换，当前剩余项和关闭证据见后续规则66至88。

| 优先级 | 位置 | 当前限制 | 应替换的通用机制 |
|---|---|---|---|
| P1 | src/source/call_plan.cc::VerifyCalls | member callee/call 同块或已有 cross-inline 证书；property 必须被原局部 forest 内联 | Reference 保留 base/key/callee 的真实定义与使用；通用依赖和效果顺序安排该引用与所有参数；CFG 块划分只作分析载体 |
| P1 | src/source/phase_selection_calls.cc::Check/Ancestors | 一个调用恰有一个 phi selection，最终 root 恰有一个 selection；前缀只穿单入/单出 corridor | 为整个调用建立有序参数/引用依赖图，一次索引、联合安排多个条件参数，显式处理 phi 和异常快照；不增加 selection 个数的枚举分支 |
| P1 | src/source/predicate_snapshots.cc::Candidates | 只接受两种 property read，最早使用必须是 strict comparison 并直接内联到 branch | 按值定义、使用普查、支配和不可重放效果建立通用 snapshot；条件语法只决定表示方式，不决定哪些 producer 能保留身份 |
| P1 | src/analysis/rest_arguments.cc::ProveRestPrologue | 前 N 条恰为规定顺序的 ABI MOV，再在 copied/copy+1 固定位置取 rest 和 STA；拒绝 try | 按 typed ArgumentFrame、SSA origin、def-use 与 CFG 证明参数搬运和 rest 来源；寄存器重排、插入纯操作、分块不改变语义 |
| P1 | src/analysis/spread_field_constructor.cc / derived_constructor.cc | 直线构造器、终结 return、规定 prologue 起点及有限状态序列 | 在通用 CFG/SSA 上分析 uninitialized-this、super result、绑定和 guard 的状态转换；证明全路径义务，不用某个线性指令模板定义默认构造器 |
| P2 | src/source/logical_regions.cc | 特定 branch/ToBoolean 邻接、两入 phi 和限定 arm 布局作为结构候选 | 通用控制依赖/区域恢复先形成表达式区域；布尔/选择语义从 typed predicate 和 phi 得出，局部模式仅作为可删除的快路径 |
| P2 | src/source/class_tree.cc::CheckClassParentScope | phased class 必须无 parent cells/modules、无 initializer/defined-member projection | 复用完整作用域/捕获/模块/异常对应接口；这些是尚未贯通的接口，不是 class 语义禁止条件 |

这些条件不等于已经查证的样本名称特例。它们的共同问题是把实现能力边界与
语义正确性混在一起，使等价的不同布局需要追加新匹配。修复不能简单删除
if/Require 后放行；应删除其“恢复准入依据”角色，以共同分析证明真正的义务。

## 必须保留的语义义务

- 原 callee、receiver 和 computed key 的身份；getter 与参数的实际求值顺序；
  不重读 getter、不改变 receiver、不引入可变 .call/.apply lookup。
- 单次/条件执行和共享值身份；一个定义多处使用不能通过重复副作用恢复。
- 原作用域、创建 occurrence、文件/profile/revision、捕获和模块初始化的来源。
- 正常/异常路径上的副作用与快照、TDZ/Hole、this/super 生命周期。
- 固定运行时与目标语言的实际差异，例如 Proxy 构造、数值/tag 边界；没有证明
  时保持明确缺口，不借布局巧合或 debug 类型当作运行时保证。
- 有界资源和真实复杂度。避免二次扫描应靠联合索引/调度，不靠“仅一个参数”的
  硬门槛冒充完整算法；所需输出本身的成本也必须计费。

## 本次实际动作与下一交付

已撤回尚未提交的 predicate snapshot ValueInvoke 白名单扩展。它虽不是样本
名称分派，也能复用现有顺序验证，但只是扩大局部 producer 列表，未解决上述
通用 snapshot/reference 设计缺口，不作为本次请求下的最终修复。

AGENTS.md 已加入通用恢复规则：禁止以样本身份和局部形状追加恢复分支，明确
区分语义不变量与临时实现边界。后续首项实施是共同调用 Reference/有序求值
模型，覆盖 normal/phased、多参数选择、getter、复制/分块变化和异常快照。
需要以原始定义/使用和 CFG 验证，不能用生成文本、样本名称或局部 opcode 模板
反推答案。结构等价变换的回归应与真实失败 case 并行验证。

当前 pasteboard record4767 仍未恢复，不宣称这个问题已修复。阶段一和 object
creator 全组目标保持原范围，完整语义与源码风格验收仍未达到。

## 规则 66 的首项替换

CallPlan 不再检查 property/call 的同块关系或手工枚举 cross-flow 例外。已有
共同 EvaluationPlan 的新鲜独立验证先证明可用性、定义/使用、单次所有权及效果
顺序；CallPlan 再检查原 property result、callee use、base/receiver 身份及使用
关系。并未通过删除引用身份或顺序义务来放行。

predicate snapshot 的 producer 类型白名单已删除。候选能力来自共同
EvaluationShape：可形成表达式且输入语义为 eager；正向事件区间重新核对
producer 子树和所有干预效果。于是调用结果、其他表达式与 getter 复用同一个
快照机制，而不需为每种 opcode/样本加入匹配分支。尚有 earliest-use/strict
comparison/branch 的局部候选范围，未宣称完整替换所有 snapshot/CFG 边界。

真实 pasteboard record4767 和 MultiCommunity record40957 均从 failure 进入
incomplete；原 callee-before-JSON.stringify 的调用已恢复。测试覆盖返回对象/
primitive/nullish、getter/方法改写、receiver、抛出值及连续1/2/200/201表达式。
七类审计事项仍有开放项，后续不能再靠枚举局部模板扩大接受范围。

## 规则 67：ValueTree rest 来源证明

共同语法解析不再调用固定 MOV/COPYRESTARGS/STA ProveRestPrologue 模板。
新 ProveRestOwnership 从当前已验证 ValueProgram、原 body 和 owner frame 出发：
定位独立 rest allocation；反向 CFG reachability 检查前驱效果和重复执行；原
instruction correspondence 检查隐式 physical argument 输入没有被提前覆盖；
SSA def-use worklist 检查原始最后声明参数只能做透明 transport，不能变成
native rest array 的可观察标量使用。GETUNMAPPEDARGS 仍是独立快照。

重排 ABI copy、NOP、改变 rest 暂存局部位置都不需要新生产匹配分支。文件内
真实 method/family 经过共同签名、AST、ABI 和 printer，48 complete families /
24 rejected protocol cases 的原生对照通过。200/201 NOP 与资源/工作预算测试
验证这个来源机制。

当前接口处理 normal ValueIR。旧 legacy semantic writer、FindRestLocal 和
spread/forwarding constructor 专用分析仍含旧模板；此项未宣称已删完。
完整 CFG 的异常 rest 和派生构造器状态分析继续沿用本审计的通用替换要求。

## 规则 68：已有存储值的共同语义分类

选择表达式的 retained-input 判断不再漏掉更早汇合的 phi。共同
HasRetainedEvaluationValue 按 ValueDefinition 的穷尽类型及 EvaluationPlan 的
实际存储表示，识别参数/receiver、phi、catch binding 和 operation temporary；
调用 receiver 也复用该接口。原始值可用性与 phi-copy 验证仍须先成立，查询
本身不证明 dominance、不移动定义，也不允许重放 producer。

同一 arm 内尚需执行的 producer 仍走原 arm-owned evaluation 检查，不能靠
“已有临时变量”隐藏该 arm 的效果。此为共同表示分类的遗漏修复，未增加新的
opcode、寄存器、PC 或 selection 数量匹配。normal 的先前 phi→后续选择已
贯通，1440 native /1584 paired方法场景通过；异常相位的选择/reference组合
仍有缺口，record5374未恢复。七类审计事项并未全部关闭。

## 规则 69：异常相位的保留值与输入边归属

异常选择发现现在先解析已经验证的复制别名，再使用共同保留值分类，将
无producer且无隐藏效果的分支作为原 binding 的一次读取。首次phi/catch
materialization没有被别名消除。调用前缀的使用普查核对真实phi owner和输入
edge：当前选择输入属于同一参数表达式，外部phi及较早的其他参数不能读取
尚未执行的移动前缀。

纯、不会抛出、结果为Language且只含literal输入的共同 eager表达式，现可
跨CFG分块安排到唯一原消费者。判断来自共享DescribeEvaluation与效果/值域，
不新增producer opcode白名单；有状态输入、getter及first materialization
继续保留控制/顺序义务。单selection、有限arm/copy布局等旧边界仍开放，未
扩大其局部模式列表。record5374已从failure进入incomplete，constructor缺口
与阶段一完整验收仍保留。定向副作用/错误分支值反例及独立行为对照支持本次
接受域，不能据此宣布七类审计事项全部解决。


## 规则 70：输入失败归属于实际成员函数族

部分class草稿原先只允许成员根自身的输入域缺口，defined member没有相同
表示。该边界会因失败位于不同嵌套深度、class buffer或DEFINEMETHOD安装而
丢弃其他独立成员。现在函数族reader记录请求root及实际DFS失败创建边，
共同ClassMemberOmission按真实所属成员记录缺口；没有局部序列/深度匹配。

这不是扩大完整语义接受域。只允许原输入InternalValue证明失败，省略整个
成员族；输入损坏、资源超限和后续证明失败保持拒绝。定义成员依然逐个核对
原始身份/创建/定义位置，所有缺口使class/record保持incomplete，没有假的
callback正文或内部写入/ABI/source收据。1/2/3层、三profile和200/201回归，
完整组合的访问器反例及独立方法行为对照支持这个表示接入。15个record现
可保留其他成员，未宣称数值语义、遗漏函数体或七类既有审计事项已经完成。

## 2026-10-04：当前引用校验与扩展审计

本次按用户要求复核，基线 79324555。工作区另有未完成的 SuperForward 接入；
以下不将其作为已交付能力。人工核对调用引用、normal/phased 选择、谓词快照、
rest、派生构造器、类成员与初始化器、literal 输入和 legacy 模块/数组/super
整理；另搜索 src/include/tools 的样本身份文本和块/邻接条件。未逐行审计所有
生产分支，也未运行全套、扩展语料或 RSS。搜索命中需结合用途判断；真实名称、
ISA 解码、枚举穷尽性和操作数元数校验不是样本分派或布局特例。

### 同块校验的来源和现状

历史提交 c9c8a93b（2026-09-26，调用引用与 receiver 证明）在 VerifyCalls 中
要求 property.block == call.block 且 property.order < call.order，同时要求
property 为 callee 的内联 producer。它用块内次序限制早期表达式恢复范围，
防止 getter 重读、receiver 改变和求值乱序；这不是 VM 或语言对成员调用的
限制。历史代码本身不足以证明其因某个样本而加入，不能据此推断作者动机。

766afe0c 已删除同块条件及 CrossPhaseInline/CrossLogicalInline 的例外枚举。
当前 src/source/call_plan.cc::VerifyCalls 先独立调用 VerifyEvaluationPlan 或
VerifyPhasedEvaluationPlan，再核对原 property result、callee/base/receiver
身份和实际 consumer。callee 在分支前、参数在汇合后的关系本身不再拒绝。
仍要求 property 被当前表达式内联拥有：这是现有 MemberCall 的表示边界，
不是所有合法显式 receiver 调用的定义，不能新增更多 placement 枚举来填洞。

### 当前待替换项

| 优先级 | 当前源码位置 | 观察到的实现边界 | 必须保留的义务及共同替换方向 |
|---|---|---|---|
| P1 | src/source/call_plan.cc::VerifyCalls，约215行 | callee property 只接受当前表达式的 inline/nested-literal consumer | 保留原 callee/base/key 与 receiver；用共同 Reference 和保留值表示承载共享/已存储引用，证明一次读取和调用时序 |
| P1 | src/source/phase_selection_calls.cc::Prefix；src/source/phased_selections.cc；src/source/phi_expression_inputs.cc | 规则87已移除单选择门槛，88替换Commit邻接，89投影冗余phi/copy身份；单入候选和多份真实parallel-copy RHS共同安排仍开放 | 共同Reference联合安排同一调用的全部选择；继续贯通控制依赖/区域及真实edge-copy时序，不能扩大local opcode或tail白名单 |
| P1 | src/source/predicate_snapshots.cc::Candidates，约20/38行 | 最早同块eager occurrence可接收snapshot assignment；规则82已去除strict-comparison/branch限定 | producer与consumer白名单已删；尚需跨块snapshot所有权/支配/控制依赖与效果区间，保留一次求值和所有使用身份 |
| P1 | src/analysis/rest_arguments.cc::ProveRestPrologue；src/source/rest_binding.cc::FindRestLocal | 固定起始 ABI MOV、寄存器布局及紧邻 rest/STA；旧路径仍调用 | normal ValueTree 已用 ProveRestOwnership；剩余 legacy/构造器使用必须迁移共同 frame、SSA、参数写入和动态数量证明，不能扩充 prologue 模板 |
| P1 | src/analysis/derived_constructor.cc；spread_field_constructor.cc；range_derived_constructor.cc，约38/79行 | legacy直线状态序列及copy opcode列表仍在；共同ValueTree的回边/guard存在门槛已由规则84/86移除 | 共同CFG/SSA单次调用、receiver、guard输入与cell事实已贯通；剩余多super site、捕获/异常与导入父协议不以legacy布局定义，不能假定host/import构造器类型 |
| P1 | src/source/class_definitions.cc，约83/96行；class_initializers.cc，约58/70行 | 规则74/75已替换defined-member同块条件；class initializer owner/method/call仍受同块局部次序限制 | 已定义成员复用真实HomeObject、occurrence和normal-CFG效果顺序；初始化器及phased捕获环境仍需共同证明，不能追加局部序列 |
| P2 | src/source/logical_regions.cc::FindSelectionExpressions 等 | branch/ToBoolean 邻接、有限 arm/phi 布局 | 用通用控制依赖与区域表示产生候选，typed predicate/phi 定义语义；二元分支或操作数元数本身不是缺陷 |
| P2 | src/source/class_tree.cc::CheckClassParentScope，约20行 | phased class 不接受 initializer/defined members 或父 captures/modules | 作用域/模块/创建环境接口尚未贯通；禁止把“无捕获/模块”视为 class 语言要求；部分成员缺口不等于完整环境证明 |
| P2 | src/source/literal_plan.cc::EarlyValue，约236行 | 规则81已以共同availability替换phased phi/allocation同块；working-IR导入对应、首次OwnDefinition候选仍开放 | 保留snapshot/edge-copy版本与定义/观察顺序；剩余候选要贯通共同ownership，不追加block/producer类型匹配 |
| P2 | src/source/super_arguments.cc::ProveSuperArguments，约67行 | legacy super 每个参数必须来自调用前紧邻的 load/save 对，且只支持单 super 区域 | 直接通过真实 def-use 和有序参数依赖整理，保留原参数快照、this 初始化和效果；不扩充寄存器排列或 load/save 模式 |
| P2 | src/source/array_literals.cc::FoldArrayExpressions/FoldArrayLiterals；class_assembly.cc | legacy 数组/类整理按同块连续语句与操作列表推进 | 共同 LiteralPlan/ClassTree 是迁移方向；保留新对象身份、定义/逃逸/观测、属性描述符和捕获时机，不追加 legacy 白名单 |
| P2 | src/source/module_binding.cc，约73行 | 未证明初始化的模块 load 要求下一条指令就是 Hole guard | 需用原 module binding、Hole 状态、guard 输入的 SSA 身份及控制/异常效果证明；TDZ 行为必须保留，邻接仅是旧实现边界 |

以上是恢复能力限制，不是已证明的错误放行；同块比较也可能是在实现一个已
声明为局部范围的优化，不能只凭搜索命中全部删除。特别是 literal phi 的
edge-copy、模块 TDZ、getter、super 和 class 捕获会在粗暴放宽后改变语义。
通用证明负责正确性；表示接口负责表达证明后的结果。两者已有完整证据后，
不得再加样本/块形状等第二重准入条件。AGENTS.md 已明确该规则及变形/负例
验证要求。本次没有扩展任何生产模式，也未声称这些开放项已全部修复。

### 本次验证

现有 build 二进制执行 5/5 定向测试通过（15.11秒）：logical_regions_test、
expression_snapshot_source_test、pasteboard_partial_callback_source_test、
retained_selection_source_test、forwarded_selection_source_test。日志：
/tmp/abcd-reference-shape-audit-tests.log。通用表达式快照另直接执行270组场景；
pasteboard 配对脚本覆盖240组原 callback 场景并要求 record 保持 incomplete。
验证的是已有构建的行为，没有重新构建未完成的工作区 SuperForward 修改，
也不证明所有 phased 多选择、共享引用或阶段一完整语义已覆盖。

## 规则 71：原调用帧转发采用整个函数的语义证明

前述审计时未完成的 SuperForward 现已贯通共同 IR、frame fact、evaluation、
SourceTree、ABI 与 class printer。当前 normal 路径调用 ProveImplicitConstructor，
不调用 ProveForwardingDerivedConstructor 的直线 prologue 模板。原 CFG 上的
转发次数与终止传播、共同 SSA/copy/phi 身份和物理 frame 写入分析负责证明；
不限定原始转发站点数量、寄存器布局、同块或邻接。多个分支分别转发、汇合
返回 super phi 的 fixture 经共同 FunctionTree/ABI 通过。

该证明允许将真正等价的整个函数表示为语言原生的隐式派生构造器。源类省略
显式 constructor，保留原始 IR/树来源与 typed implicit fragment。它不是将
forward 指令局部替换成 super(...args)：后者观察 iterator，前者直接转发原
调用参数。绑定/Proxy parent、动态父构造器和 newTarget 行为通过独立对照；
不得以这种转发的 IsConstructor runtime 规则放宽另一个 super spread 协议。

以下仍是未完成的共同证明范围：循环的终止、异常相位和额外可观察效果；
调用前物理参数/newTarget 写入后恢复尚未通过版本化 frame 读证明，当前拒绝；
printer 尚未承载此形式的额外捕获/模块环境。这些不是语言禁止条件，不允许
增加局部恢复写入序列、producer白名单或新的布局例外去补。range/spread 与
legacy 构造器的既有模板仍开放，前表其余项目也未全部关闭。

15/15 定向回归32.10秒通过，含寄存器复制、0/1/200/201间隔、分支转发及
跳过/重复转发、替换constructor、修改frame、效果、错误返回和回边负例。
185组构造行为及70组异步方法 paired对照通过。固定五输入从78 complete /
26 incomplete /2 failure到80/26/0，原78份源码逐字未变；此为组件交付，
不代替阶段一与 object creators 全组验收。细节见 implicit-constructors.md。

## 规则 72：语法分组不承担恢复准入

共同打印上下文已区分 member/call/new 的语言 grammar，替换旧 Member printer
按 Symbol/This/Member 列表决定括号的写法。new 的 MemberExpression 上下文
向 member base 传播，任意深度的工厂调用均在原调用处正确分组；没有新增
graph形状或producer白名单去取得恢复许可。callee、receiver和求值顺序仍
由原共同分析决定，所有被接受的 AST 都由同一个打印器处理。

值调用的 `(0, callee)` 是语言 Reference/GetValue 与 indirect-eval 表示义务，
不能因 callee 恰好是 identifier 而删除；这种语法规则与同块/邻接准入不同。
数字成员base及new目标中的call分组也是语言grammar，不能靠删括号提升外观。
14种组合、2538组行为对照及200/201长链验证支持这次表示变更；前述12项
能力审计中的开放语义/表示缺口没有因此全部关闭。

## 2026-10-04：当前提交复核与 literal 嵌套补充

复核基线 66e48615，工作区干净。再次核对历史 c9c8a93b、删除同块条件的
766afe0c 和当前 VerifyCalls：同块限制没有回归；inline-owned callee 表示
边界仍在。src/include/tools 的 pasteboard、WindowUtil、Immersive、
PushMessage、EntryAbility、Widget、abc_with_code 文本搜索未命中；这仍只
证明所搜身份文本没有被用于生产分派，不证明不存在其他隐蔽特例。

补充一类此前表格未独立列出的实现边界，使当前清单为13类：

| 优先级 | 当前源码位置 | 实现边界 | 通用替换方向与真实义务 |
|---|---|---|---|
| P1 | src/source/literal_plan.cc::LiteralExpression/LiteralUnary，约247/265行 | literal 嵌套单独列举 unary、binary、call、construct、read、closure 等可接受表达式；共同 DescribeEvaluation 已有表达式能力描述，两处能力需分别维护 | 共同接口描述 AST lowering 的输入求值次数、eager/conditional/suspension 行为和 Reference 消费方式；结合 literal 所有权、效果/异常区间、创建环境和逃逸证明决定嵌套，不再通过追加 operation 类型扩大准入 |

不能仅将这份列表替换为 DescribeEvaluation(...).expression：该属性目前不
证明一次求值、暂停语义或安全的原生表示。FalseOrZero/TrueOrNonzeroNumber
打印会重复读取 snapshot，不能把有副作用子树直接代入；await/yield 也不能
靠表达式标签忽略暂停。binary 的 use_count == 2 是两个输入操作数的元数，
不是“只允许两个使用者”的恢复限制；Language domain、closure HomeObject、
模块 Hole guard 和全局 lookup 的语义区别仍须逐项证明。

前表 class 同块项还覆盖 ProjectClassDefinitions 的第二层检查：约64行的
claim 限定 creation/definition 同块，约93/107行限定 class/prototype 的
外部观察者与最后安装同块且在其后。只改 FindClassDefinitions 的候选发现
不能修复跨块投影。共同替换必须同时证明安装的执行条件/次数、所有观察者
看见完整类、HomeObject/捕获身份与 intervening effects；不能以 block ID 或
operation ID 的数值顺序推断 dominance/lifetime。

本次仅更新审计及状态，没有扩大生产接受域或删除真实语义义务。当前现有
build 重跑5/5定向测试通过（15.10秒）：logical_regions_test、
pasteboard_partial_callback_source_test、retained_selection_source_test、
expression_snapshot_source_test、forwarded_selection_source_test。日志
/tmp/abcd-reference-shape-current-tests.log。未重新构建、未运行全套/扩展
语料/RSS；pasteboard callback 通过不等于整个 record 已完整恢复。

## 规则 73：literal 复用共同源码求值能力

前节新增的 LiteralExpression/LiteralUnary 独立operation准入列表已替换。
现有 EvaluationShape 同时描述 SourceEvaluation：直接表达式、纯值、重复
snapshot输入、暂停、调用帧协议及无源码降低能力。literal从共同能力和
输入/结果语义发现候选，原 use/effect/catch/escape/environment 证明决定
实际归属，producer种类不再作为第二份可扩充白名单。

共同类型分派是描述指令/降低语义的边界，不是移动原列表后继续逐个给
literal授权。原来遗漏的this、当前函数身份和纯binding copy自动进入该
机制；单次使用与共享使用仍不同。重复输入谓词复用 PredicateSnapshot 和
BooleanEvaluation：原存储输入可重复读，Boolean降低可单次消费子树；不能
把getter子树复制进展开式。独立verifier重查嵌套输入角色/purpose及snapshot
义务。pure copy/string的额外效果、模块TDZ、HomeObject、异常和super协议
仍需各自真实证明。没有把“表达式”标签当作暂停或运行时等价证明。

真实DEFINEFUNC owner的编码用例经共同输入/树/ABI恢复此前拒绝的嵌套对象，
有复制/NOP、1/2/200/201/402变化及效果/共享/所有权负例。272组独立行为
对照通过；24项相关定向检查通过，细节及失败修复证据见status.md。五输入
及106份源码无回退/内容变化，阶段一依然80 complete/26 incomplete。
这关闭的是第13类独立列表事项；前表12类中尚存的布局/表示限制未因此关闭，
literal的phased phi存储版本和跨块区间也没有完整贯通。

## 规则 74：已完成类成员安装的后续观察

ProjectClassDefinitions 的 class/prototype 外部观察者同块门槛已替换。
共同 VerifyValueFlow 在当前原始图上证明SSA定义支配直接使用及phi实际
输入边。现有安装全部位于创建块，正常离开该块前必已完成全部安装；
故支配的其他块使用无需再匹配布局。创建块内仍按真实operation order
证明晚于最后安装，不能把未来定义或更早逃逸当作合法观察。phi按incoming
edge的source位置读取，不按merge块或PC大小推断时序。保留外部使用的
prototype读取与身份，不隐藏已安装方法或duplicated getter。

这不是删除所有class同块条件：FindClassDefinitions的候选范围与projection
claim仍限制creation/method/installation同块，原效果区间、HomeObject、
捕获和安装次数义务未变。跨块安装需要共同全路径效果/控制证明，此项仍
开放；也未扩大class initializer和phased接口的局部模板。禁止以新增
特殊分块、寄存器或方法名称匹配代替后续共同实现。

编码fixture覆盖后续分块、phi及循环观察和1/200/201/402安装；旧代码的
分块用例拒绝，当前通过共同evaluation独立复验。144组独立原生对照核对
类/方法身份、命名、描述符、receiver、Proxy效果/任意抛出值，配对源码
不进入引擎。共享SSA证明的实际资源费用也纳入投影预算。10项不同相关
检查通过；另两项legacy失败在优先链接原实现后仍复现，完整证据见status.md。
五输入仍80 complete/26 incomplete，106份源码内容未变，未达阶段一验收。

## 规则 75：跨块类成员安装不再以同块布局准入

FindClassDefinitions 中 creation/installation、method/installation 的同块
条件及 ProjectClassDefinitions 的同块 claim 已删除。共同 EffectOrder 从
真实 normal CFG/SSA 和 typed effect/exception/environment 语义构造效果
前驱；无效果依赖 SCC 透明传播同一前驱身份。不同路径上不同的效果即使
数量一致仍形成 opaque join。没有枚举允许的分块、opcode序列、寄存器、PC
或graph形状；pure diamond/loop 自动使用同一机制。

投影要求私有 class 的所有被移入成员效果组成从原创建出发的单一前驱链，
每个前驱支配后继，唯一尾部为最后安装。外部 class/prototype 观察仍须
晚于最后安装；phi使用按真实输入边检查。HomeObject/函数身份、捕获环境、
原方法单次消费和descriptor义务未放宽。条件跳过安装、循环重复安装、
环境/debugger干预继续拒绝；不声称证明全路径终止或完整异常图。

原 bytecode/OpId 的升序只保留为索引边界，不再决定 native 成员覆盖顺序。
DefinitionOrder 取共同 CFG reverse postorder，并在上述链/支配证明成立后
用于语法排序。物理布局反转的端到端 getter/data-method 覆盖用例检查真实
执行顺序；伪造顺序由 fresh candidate 对应检查拒绝。

这关闭了第6类中的 defined-member 同块门槛，未关闭其 class initializer、
phased scope/capture 接口和活跃 accessor-result alias 缺口。前表其他开放
项也未因这次替换消失。13项相关检查、432组observer及96组capture原生
对照通过；固定五输入与106份源码无回退，完整证据与剩余gate见status.md。

## 规则 76：名称推断是语法上下文，不是恢复准入

直接 identifier declaration/assignment 的 ClassExpr 现在复用该语言位置
自带的 NamedEvaluation。实际 binding spelling 等于原 runtime class name
时可去掉计算属性包装；不一致时保留包装，不拒绝已恢复 AST，不扩大效果
移动许可。这是生成文本/名称边界上的正确性规则，不能用类似字符串比较
反过来按函数/应用名称选择生产语义。成员属性赋值、非直接 RHS和其他目的地
不会继承这个 identifier 上下文；也不凭原 class name 引入 immutable self。

实际编码首次声明、后续赋值、名称不匹配和模块绑定重赋值的63组独立对照
通过；6个 named-class-self 合法语法 mutant 改变行为，证明名字相同不足以
证明 lexical binding 对应。它改善固定输入的源码表示，未关闭其他开放准入
限制或26份不完整模块的正文缺口。


## 规则 78：父函数初始化不再限定入口块

审计后续发现 FunctionInput 的 creation-time 初始化只收集入口块 store；
这也是旧实现范围，不是语言要求。现以已有 sparse SSA 的完整 IDF、Boolean
must meet 和支配遍历证明正常 CFG 的初始化状态，并在真实 function/class
创建处保存共享持久化集合。不同分支、汇合或循环不再需要新的形状匹配。
Language store、真实 owner/创建身份、TDZ、异常和效果义务保留；早于初始化
的创建仍缺 escape/invocation 证明。正常 parent 的结果供 normal/phased
child 共同使用，phased parent 的成功 Commit 分析仍未贯通。源码首次声明
和父函数 raw read 的独立边界没有被这项替换隐藏。详见 module-reads.md。


## 规则 79：同函数读取与当前图复用共同初始化分析

SemanticValidation 的 raw local read 已不再只认 entry-block store。共用
analysis::BuildModuleInitialization 的 all-path 候选，完整输入验证再逐项
核对所有store的Language操作数，单侧写入、零次循环和Hole/read-store循环
不能自证。ModuleReadFact::kStored 的入口store backlink变为可选来源，不是
准入条件。source ModuleGuards 用同一个算法重算 CURRENT ValueProgram 的
初始化状态，并检查实际write/use/domain和原始身份/effects；删除其stored-read
current_store.block==0 / 同块order条件。工作图移除/移动store不能靠旧输入证明
放行。phased parent、guard成功Commit与首次source声明归属仍是开放项；
没有增加branch形状、producer列表或sample身份匹配。详见module-reads.md。

## 规则 81：literal 的早期输入改用实际分配点可用性

删除 `literal_plan.cc::EarlyValue` 的 phased `phi.block == allocation.block`
和 producer 块身份分派。普通及 phased 路径保留 fresh ValueFlow 产生的支配树，
在真实 allocation 的 block/order 上复用共同可用性查询，包括成功 Commit 与
phi/catch entry；查询不提供值域、效果搬移或源存储版本权限。原来的 native
interval/unique phase corridor、no-escape 和 catch-copy 证明仍独立成立。
不再因为一个已可用的 phi 来自另一块而拒绝，也不把晚于分配的 phi 当早期叶。

原始编码的 phi materialization 之前就可输出；本次 RED 来自同一编码消除
纯复制后的等价候选 IR。候选证明和原始编码到独立源码树的验证分别记录，
不能把修改过的候选直接当原始 import 证据：当前 `VerifyImportedPhases`
对这种 working-IR 编辑的对应关系尚未贯通。该边界未添加新的本地匹配例外。
首次 own-definition 跨选择的原生表示仍开放；不得用普通 Set 替换
DefineOwnProperty。细节与验证层见 literal-initialization.md。

## 规则 82：共同 eager 使用点保存与引用复核

再次核对发现 `tree_operands.cc::Receiver` 仍有第二重
`property.block==call.block` 或 CrossPhaseInline/CrossLogicalInline 枚举门槛。
`VerifyTreeFlow` 在操作数复核前已新鲜独立验证共同 normal/phased EvaluationPlan。
该额外布局门槛现已删除；实际 property result、consumer、base/receiver、私有
存储和原始使用点对应继续校验，没有 callee 重读或 `.call/.apply` 替代。

`predicate_snapshots.cc::Candidates` 的“strict comparison 内联进 branch”候选
条件已删除。共同 DescribeEvaluation 的 eager 语义、reference/repeated-input
边界和已有完整效果区间证明决定保存位置。普通函数无需有 phi 才运行该机制。
源码森林与操作数校验携带真实 UseId，覆盖 scalar/call/module store；native
logical/conditional 使用原始谓词 occurrence，原 logical-LHS 证明查询原森林。
逻辑 keep edge 必须绑定真实已验证的左值；其他已保存值仍走普通 private-slot
校验。不能因 producer 是 snapshot 就推断任意 phi 输入属于那个逻辑左值。

这不是关闭所有表达式限制。当前 use-site interval 仍为 normal 局部证明，
跨块可继续保留原始独立保存；phased 保存需要共同 Commit/throw/catch 版本
模型。单 selection 的 phased call、inline-owned callee 表示、literal 首次
own-definition、初始化器/捕获投影与剩余 legacy 构造模板仍开放。不能继续
增加 producer 白名单、selection 数量枚举、邻接或块布局例外。具体契约见
expression-snapshots.md；验证与固定五输入证据见 status.md。

## 规则 84：构造初始化不以向后 PC 或 guard 布局准入

后续核对 `range_derived_constructor.cc::ProveInitialization` 发现三项额外
布局条件：任何 branch_target<=PC 一律拒绝、至少出现一个 super guard、
super 必须支配所有 guard。这些不是初始化不变量。range/spread 现在共享
真实 normal CFG 的 successor 可达性，只有通过 call block 的循环才拒绝
该单次调用表示；其他循环和向后物理布局不要求新的恢复分支。guard 按
其实际 SSA 输入逐项证明，未初始化输入可以在 super 前检查，no-op 不
要求 super 在前；没有 guard 时也不伪造 guard 或输入事实。

正常 return 的原始支配、super 来源、current constructor、每个初始化/
未初始化 guard 的真实值、文件/owner/current-IR 对应及完整 guard coverage
均保留。重复调用负例在新的 CFG 证明处拒绝；错误 working guard 输入和
原始错误来源继续拒绝。新增遍历 O(B+E) 时间/O(B) scratch，并计费真实
初始化和边访问；不按每项 guard 重新遍历。算法及预算见 algorithms.md。

这是构造初始化证明的替换，不能当作原生构造/整类输出许可。单 super
site 接口、多路径 invocation frame、异常控制、捕获/receiver 初始化、
parent brand、spread-array 展开及 legacy 直线模板仍有独立边界。多个
互斥 super site 尚未表示；不能按数量、opcode 序列或固定图形补充模板。
旧审计表的 rest/构造模板类事项及 phased call/reference 事项未全部关闭。

720个三profile真实解码用例、1/200/201/402/804块的CFG链、预算边界与
40个原始input/current-IR投影用例通过；实际source路径的构造/捕获/Proxy/
异常与配对回调另有独立Node对照。首轮行为mutation暴露了旧文本替换未
实际改变嵌套保存赋值的问题，已让负例保留super效果而仅破坏receiver身份。
旧writer assignments失败单独记录，没有计入通过。最新验证与五输入
状态见 status.md；未进行逐行全量生产审计、full-suite、扩展语料或RSS。

## 规则 85：语法恒等变换与恢复准入分开，补充发布层门槛

当前再次核对 CallPlan 与 tree_operands::Receiver，同块比较及
CrossPhaseInline/CrossLogicalInline 例外没有回归；共同求值独立验证与实际
callee/base/receiver 对应仍在。phase_selection_calls 的 phi_arguments 和
root_selections 各为1门槛仍在，不能视为已由这些修复关闭。

新共同 printer 用 typed Value/Truthiness/Discarded 和 polarity 组合 NOT 与
BooleanLiteral 条件分支。这种源语言布尔恒等式仅改变已恢复树的表示，不
决定哪个指令、布局或样本可以恢复；条件 GetValue、getter/throw 和 nullish
左侧精确值保留。不得将这类 AST 语法变换误用为 producer/CFG 准入模板。
独立行为与来源范围验证见 operator-expressions.md、status.md。

本次补充确认另一项发布边界：prepared_family.cc 约216行的 root callable
检查，在实际 ClassContext 下仍要求显式 DerivedConstructor 的
receiver_guards 非空。规则84的共同初始化分析已不以 guard 存在与否准入，
这里不能再用 guard 数量代替初始化/receiver 生命周期证明。暂未修改这个
独立发布接口；后续需消费原 owner、实际初始化证明、完整树/ABI、捕获和
constructor 上下文，避免直接删除后让未初始化 receiver 获得发布许可。
隐式构造路径有独立协议证明，不能据其成功宣称此显式根接口已经贯通。

当前审计仍有 inline-owned Reference、phased 多selection、initializer/
capture/模块相位、首次 own-definition 和 legacy 构造/rest 等开放项。本轮
27项相关检查通过，并重新导出固定五输入；未逐行审计所有生产条件，也未
恢复暂停的全套、扩展语料、性能或RSS验证。全部审计事项尚未关闭。

## 规则 86：显式派生根不再以 guard 存在准入

前节补充的 PreparedFamily::Prepare 发布门槛已删除。真实 ClassContext
和 root placement 保留；FamilyTrees 对实际同 owner 输入先证明构造初始化
协议，再构建/验证 SourceTree、ABI、来源及全族捕获/写入，发布层不再重复
要求 receiver_guards 非空。RED 在完整构建后命中 kCallable；无 guard 的
正例经同一通路进入完整 family emission，没有另加局部序列或布局分支。

未新增“无 guard 即 initialized”的假设。原 guard 的实际输入及覆盖、cell
初始化与 descendant preservation 仍独立证明。没有可省略的 root guard 时，
可写 cell 不一定使寄存器初始化协议失败，但不能获得 immutable receiver
事实；真实 child initialized guard 无证据时继续拒绝。不得将这两种义务
合成新的“必须只读捕获”或“必须出现某种 guard”模板。

测试真实序列化的三profile owner/constructor/child，包含复制规模、分支
捕获、字面量初始化、getter和原始/current-IR变造。夹具省略 guard 后曾
遗漏必要 accumulator receiver load，现修正输入而未增加生产模式。旧负例
要求“协议全部拒绝”的假设也已分解为实际 receiver 事实/guard 省略义务。
具体构建及失败修复证据见 status.md；当前开放的 phased 多selection、
inline-owned Reference、initializer/捕获/模块相位与legacy模板仍未关闭。


## 规则 87：联合选择参数与索引祖先 Reference

删除phase_selection_calls的phi_arguments == 1和root_selections == 1
准入，不再以选择数量避免共用callee的重复扫描。实际argument UseId决定
源码参数次序，同一call联合检查从callee Commit经各selection header/join
到实际call的分段依赖；整组失败保留原快照，不能部分移走callee。prefix
只由相应decision拥有，原phi输入/transport/branch身份分别验证。普通
branch也登记decision ownership，避免把其真实Boolean输入误判为外部使用。

多条selection记录可以对应一个成员Reference，phase_references只保存
其同一实际callee-use。Build/Verify/ExpressionForest/TreeFlow仍使用原
ValueProgram与共同ConditionalExpr/MemberCall及printer，没有样本名、
固定参数个数、局部opcode串或新增placement例外。callee与branch的物理
OpId先后门槛也由真实CFG分段路径取代，outer callee与child的次序复用
引用区间；receiver/getter、原use、正常复制、catch scope/staging仍保留。

祖先Reference按实际inline consumer关系连接。预索引正常corridor的
效果归属区间和catch一致性，路径终点进入前停止，终点的其他前驱不会
新增single-entry门槛。每个祖先关系只查询一次、存储其联合引用一次，
避免多个selection/兄弟参数重扫长前缀；详见algorithms.md。三profile
129组解码正/负例覆盖1/2/3/50/100/200/201参数、前缀getter、外层成员调用、
复制变化、反向参数、debugger屏障、伪造argument/callee/缺项及配额边界；
另有44496组生成源码行为对照和9项有效mutation。

当前开放项包括MemberCall的inline-owned表示边界、单入prefix/control
candidate、PhiExpressionProducer的computed Commit邻接与literal-only
inert tail、class initializer同块、phased scope/capture/module接口以及
legacy rest/super/array/class/module模板。初次双getter arm夹具因现有
computed arm后跟pure jump限制没有产生候选，已记录为缺口，没有追加
opcode/tail匹配。确认为有实现准入限制，不据此断言其历史作者因样本加入。
禁止继续用样本/布局匹配扩大这些路径；真实语义校验继续保留。具体新鲜
构建/测试/固定五输入证据见status.md，审计仍非全仓生产分支逐行关闭。


## 规则 88：phi 表达式以全路径效果证明替代 Commit 邻接

删除PhiExpressionProducer的computed producer必须紧邻原phi输入边及
仅primitive literal可跨inert tail的限制。IndexPhiExpressionInputs先一次
普查实际UseId观察，再从原normal copy边反向求必须到达的同一EdgeId。
普通与phased共用此索引；正常块查询producer自有literal/guard区间结束
后的尾部，相位图查询实际Commit。checked module guard和native literal
内部定义仍属于同一表达式，不能被当作额外观察或样本模板。

所有正常分支必须到达同一原phi边；返回/外来效果/环境改变/中间copy或
无限循环使证明失败。单次原观察、原throw staging和最终TreeFlow的原
protected/handler scope核对保留。typed EvaluationShape记录normal control
意义，路径分析不按opcode串、producer名单、前驱个数或图形模板准入。
索引是线性工作/空间，不逐参数或逐phi重走尾部，见algorithms.md。

216组三profile实际解码用例及88992组完整生成源码对照通过，覆盖两侧
getter、多参数、prefix/outer Reference、throw/noncallable及18项有效
mutation。另有normal图纯branch/merge和1/200/201/402块尾部，divergence、
早退、debugger、额外观察与中间phi-copy拒绝。固定五输入无complete回退，
真实VoIP方法的一处双分支getter改成ConditionalExpr，独立配对服务300组
行为对照通过；不是HarmonyOS主机运行验收，阶段一仍未完成。

本轮诊断还确认：true arm插入冗余MOV自身会新增一个真实SSA phi输入，
现有IndexPhiExpressionInputs及FindPhasedPhiSelections仍以bundle.count /
schedule.steps为1准入。此例也被初始夹具触发，不能把它的拒绝全归因于
Commit邻接；夹具移除这个独立变化后双getter路径通过。多parallel-copy
RHS需要按实际值身份/存活/复制顺序共同安排，不能删除count门槛就放行。
该缺口、单入candidate/prefix、inline-owned Reference、class initializer
同块、phased scope/capture/module接口及legacy模板仍开放。禁止用更多
样本/opcode/寄存器/PC/数量匹配修补；不得断言已完成全仓逐分支审计。


## 规则 89：冗余 phi/copy 不再充当正常边屏障

arm 中 MOV 自身会产生额外 SSA phi，原 bundle.count == 1 把实际值不变也
当成多份写入；这属于表示/分析缺口，不能解释成成员调用的语言限制。
共同 AnalyzeValueIdentities 复用迭代 Tarjan，按原 PhiDefinition/纯 ValueCopy
方程证明同一外部 ValueId 锚点，不看寄存器、PC、块布局或 producer 名单。
多个不同外部值、无外部锚点、域不相容不会折叠；catch binding 和真正的
mutable phi 首次快照仍独立。原 phased SSA、全部输入 UseId 和 catch staging
保留，PhiCopies 独立复算身份并验证原输入全集，只投影 executable schedule。

正常边屏障及唯一 expression_input 改用实际保留的 schedule；共同 canonical
use census 保留穿过身份 phi/copy 的最终观察，不把搬运计为额外求值，也不
遗漏共享 getter/receiver。BindingPlan、选择恢复、Reference corridor 和树
flow 消费同一已验证投影。删除的是冗余身份造成的 raw-count 限制；多份真正
不同值的 parallel-copy RHS 顺序仍未贯通，不能宣称单份 RHS 边界全部关闭。

旧 phased-selection-refusal 测试假定普通 conditional module-property 参数
必拒绝；现在它经过完整 draft、树语义/flow 和原 guard/staging 验证生成
原生 MemberCall，测试改为正例。独立 Node 检查 getter 替换、receiver、模块
绑定变化、throw/catch、非 callable、TDZ 与未取分支；不经 .call/.apply。
补测直接 module 值作为选择参数仍命中 kReference，保留为 phased module
参数/guard 接口缺口；没有新增生产 direct/property 分支或放宽 TDZ 义务。

435组三profile解码矩阵覆盖 base/callee arm 自复制、getter/prefix/outer
Reference、多参数及1/2/200/201/402复制变化。不同 receiver、debugger、
反向参数及变造 alias/projection 拒绝仍测；完整生成源码另有177984组行为
对照和36项有效 mutation。构建、最终模块测试及固定五输入证据见 status.md。
inline-owned Reference、single-entry candidate/prefix、class initializer
同块、phased scope/capture/module 和 legacy 模板仍未全部替换。本次沿既有
审计发现推进共同实现，不声称已经逐行关闭全仓全部恢复条件。


## 规则 90：模块读取不再按 producer 类型强制保留为 root

补测直接模块值作为conditional参数时，IndexPhiExpressionInputs已经由
共同原UseId、原边和all-path尾部证明可以表达；但builder/verifier又为
所有phased ValueModuleRead设置pinned。此前inline模块读取另有类型例外，
phi输入却被第二重准入拒绝。这是早期实现范围限制，不是TDZ/模块语言要求。

删除全局module pin及对应inline例外，共同观察/效果/原边/Reference证明
消费这一producer。没有增加direct/property或placement名单。模块绑定、
原guard输入、原Before/Commit/catch对应、catch slot来源与最终树中的guard/
read共同表达式仍独立验证。原始SSA与staging不改写，不猜initialized状态。
多观察、额外debugger效果和不同catch状态不因pin删除而获得移动权限。

三profile72组实际模块参数正例及18组额外效果拒绝通过；9252组native
行为对照包含模块绑定变化、getter替换、receiver、noncallable、caught
completion、TDZ与未取分支。phased and/or目前保留高层ConditionalExpr，
原生logical表示仍是风格缺口。固定五输入无complete回退且源码字节不变。
具体新鲜构建和28项相关验证见status.md；这关闭直接模块选择参数的pin
缺口，没有关闭模块guard邻接、scope/capture、多真实copy安排、单入口
candidate、initializer同块或legacy模板，也未做全仓逐生产分支审计。


## 规则 91：原生 logical 是共同真值/保存使用的表示投影

此次改进不增加CFG识别模式。既有SelectionRegion仍拥有原两臂、phi边及
异常/control通路；共同真值方程只证明其保留分支返回的正是被测试SSA值。
inline consumer森林、纯效果、完整predicate极性和canonical身份分别证明
可省略的Boolean计算，没有opcode串、同块、固定深度或条件数量准入。
raw VM zero/nonzero对null/undefined/NaN不同于JS truthiness，不能贸然替换。
有外部观察的Boolean结果仍materialize，不因为&&/||表示而省略其观察。

首次保存也是语义义务。首轮实现从slot取值漏掉saving use，固定五输入
抓到DetailPage complete回退。现在原UseId沿方程保留，源树消费原保存
赋值，原phi边读取其已求值结果；scope、Reference、TDZ及异常staging
没有因表示更简洁而放宽。120组三profile解码、10162组模块行为、1390组
实际输出相关方法的配对对照与固定五输入支持此交付，具体证据见status.md。

当前再次核对的开放限制如下；不能用其数量/布局条件代替语言不变量：

| 位置 | 当前实现边界 | 后续共同替换 |
|---|---|---|
| call_plan.cc:215 | MemberCall的property仍要求inline-owned或已有nested-literal接口 | 真正保存的Reference及有序参数安排，保留callee/base/key/receiver身份，不重读getter |
| phased_selections.cc:25/63/129 | 唯一实际copy RHS、arm/condition单入口corridor | 同一依赖/控制/效果模型安排全部真实RHS并证明区域归属，不枚举数量或前驱形状 |
| class_initializers.cc / class_initializer_projection.cc | 同块/order/OpId门槛与效果数量比较已由规则92替换；当前ClassTree仍只有一个initializer接口 | 多次真实初始化区段须由共同顺序/owner模型表达，不能增加count模板 |
| module_guards.cc:79 | guarded read仍要求block/order/OpId邻接 | 以原guard事实、精确输入及相位/TDZ对应证明所属读取，保留原抛出顺序 |
| class_tree.cc::CheckClassParentScope | phased parent接口仍排除initializer、defined-member、captures和modules | 贯通真实创建scope/捕获/module/异常对应，不能直接删掉父作用域义务 |
| class_self.cc::FindClassSelfStores | 同块/order和效果数量已由规则93的共同EffectOrder身份/支配/必达替换；实际唯一首次store及初始化器正文接口范围仍有限 | 多次写入与一般初始化器须由共同cell/观察/执行顺序模型表达，不能增加数量模板 |
| semantic_locals.cc / scope_facts.cc | 规则93以真实拓扑排序替换物理forward-edge准入；既有一般cell初始化仍依赖原指令排序，循环保留局部路径 | activation-sensitive初始化数据流证明每次分配到读取的全路径store；不能以PC大小或同块替代 |
| literal_class_fields.cc::Build | 规则95替换单块/无边和物理return次序；规则96以SSA定义memo替换String/copy物理扫描；literal RHS与无参数接口仍有限 | 一般RHS依赖、phi/条件字段、phased执行/this与cell观察证明，不能继续扩大局部列表 |
| literal_plan.h::IsReceiverField；tree_structure.cc | 规则94共用实际ReceiverEntry与已证明初始化FrameThis的来源接口；删除直接ThisExpr结构门槛，保留原读与跨块绑定身份 | 多次/保留frame读取的native字段投影仍需共同观察/顺序证明；不将frame read等同ABI快照，不推断derived/arrow初始化 |
| legacy rest/super/array/class/module整理 | 既有直线/局部序列模板未全部迁移 | typed CFG/SSA/协议状态和共同FunctionTree通路；不继续扩大模板集合 |

CallPlan同块及CrossPhaseInline/CrossLogicalInline例外没有回归，模块producer
pin、selection数量及computed Commit邻接门槛已经替换。上表的边界仍开放，
这不是全仓每个生产分支逐行审计闭合，也不能推断原作者因某个样本加入。
禁止追加样本/名字/布局匹配的规则继续有效。真实身份、effect、scope、TDZ、
异常和资源校验继续有效，不能把“避免特例匹配”理解为删除语义证明。

### 2026-10-04：规则92，class initializer删掉同块及数量式效果走廊

FindClassInitializerCalls以fresh共同SSA可用性验证实际home/callee/receiver。
ProjectClassMembers消费共同EffectOrder，原前驱身份加新增after的全路径
下一效果必达事实，取代同块、物理OpId先后及prefix效果数量比较。
纯分块/菱形和逆物理布局无需新增生产匹配；绕过call、重复call、可能
不终止及任意夹杂效果不能挪进class syntax。phi观察按其原incoming edge
检查是否由call支配，真实self cell写入保留，未替代self初始化证明。

零length、零实参、method不逃逸、未使用call结果及单initializer接口仍
是现有静态字段表示的前提/接口范围，不宣称所有ordinary method call都
是static initializer。实际body、DefineOwnProperty、receiver及scope还须
由独立共同树通路证明；多参数/多initializer应通过相应接口与分析扩展。
本次额外核查并登记class_self及literal_class_fields的局部限制，未扩大旧
fast path，也不宣称全仓每个条件已逐行迁移完成。验证及剩余gate见status。

2026-12-01 补充：重新发现成员时生成的原始 `EffectOrder` 直接移交安装走廊，
有初始化器或原生存储需要合并校验时，再移交同一结果。成员发现、效果排序和
安装归属仍分别验证。带计算键的执行点排序以及不同投影或图版本的校验独立进行。
没有新增类、对象或初始化器的源码准入条件。

### 2026-10-04：规则93，class self 私有初始化与捕获的跨块证明

FindClassSelfStores复用共同EffectOrder：allocation支配creation，creation
支配store，store支配initializer call；allocation→creation→store使用实际
效果前驱身份及全路径下一效果必达，不比较数量、同块或物理OpId。
所有原cell读取须由call支配。提前读/发布、夹杂效果或不终止路径仍拒绝，
不是靠删除语义检查扩大覆盖。原self store继续留在父FunctionTree。

ClassSelfOrder以真实同文件初始化器正文验证闭合私有区间，再把实际class
capture occurrence绑定进arena/revision受约束的证书。ScopeFacts消费这个
Language-only事实；Defined、未知child writes和一般cell初始化仍有各自
证明义务，不能把该证书用于别的capture或TDZ豁免。FamilyWrites从实际
已准备ClassExpr的initializer context/body登记原method barrier，与普通
定义成员共用owner索引；缺正文、错call或错body owner仍拒绝。

逆物理布局的完整用例发现ProveLocalAccesses把target block编号较小当作
真实环。现以已有OrderAcyclicBlocks的Kahn顺序区分布局与实际cycle，再
使用原支配证明。该局部迁移尚未替换一般cell的PC顺序和循环activation
限制，已列入开放项。没有生产opcode串、样本身份或新图形枚举分支。
验证与阶段一边界见status.md；不把此项交付称为全仓审计闭合。

### 2026-10-04：规则94，字段receiver来源与保留读取分离

IsReceiverOperand按实际entry/operation origin与已证明Language域识别
receiver来源，IsReceiverField与LiteralClassFields共用查询。FrameThis与
ReceiverEntry保持各自SSA身份和原事件，不因为都是Language就互相替换。
真实owner/context建立frame初始化事实；相同原字节脱离owner仍拒绝，
derived/arrow/未知this没有获得新的初始化许可。没有新增LDTHIS局部序列。

完整字段源树的分块用例进一步发现结构检查要求receiver直接是ThisExpr。
这是internal AST的表示限制，不是字段语义要求；现允许共同BindingPlan
保留原读取，TreeOperands独立核对原base use、存储身份及descriptor语义。
native static printer仍需单独关闭implicit receiver与原存储/event省略义务；
尚未证明的snapshot树保持不可发布，而不是把symbol重新打印成this。

新真实file/frame initializer用例18组、独立native对照270组，组件正反例
及200/201/402 work证据见status.md。一般literal字段正文仍要求单块及
literal RHS；没有扩大这条旧快速路径的布局模板。当前重新核对CallPlan
同块条件未回归；inline-owned Reference、module_guards邻接和phased
单RHS/入口仍是开放接口边界，不宣称全仓逐行审计闭合。

### 2026-10-04：规则95，字段正文的共同执行链与正常返回

LiteralClassFields不再要求正文只有一个块或没有边，也不以物理扫描中
return先出现来拒绝后续字段。共同EffectOrder新增必达首效果与正常返回
endpoint，字段证书沿原exact-next效果链恢复顺序，检查前驱身份/支配及
全部原字段归属一次。纯菱形/逆布局/空入口不需要生产分支；绕过字段、
重复执行、可能无限循环或夹杂效果仍没有class self私有区间许可。

不同return站点可以同意正常完成；返回值不由endpoint合并推断，消费方
仍检查实际undefined输入。normal return与未证明终止不再都用空after
表示。共享分析保留原操作及图，没有据sample/PC/寄存器猜测顺序。

72组完整真实文件与1080组native对照、1/200/201/402组件矩阵见status。
正文条件字段的native表示、一般RHS表达式与局部String/copy事实、phased
字段及保留receiver的存储省略仍未闭合；没有把这次通用效果替换称为
全部static initializer或阶段一完成，也不继续扩充旧literal-only模板。

## 规则96：SSA字面量来源与共同无依赖纯值表示

本次从最新固定五输入的26个incomplete核对实际拒绝指令。普通函数中的
参数/属性/宿主调用算术没有可安全补齐的数值域事实；未知父类super spread
协议也未被布局放行。这些不是同块门槛，不借配对源码猜类型或父类品牌。

实际替换了LiteralClassFields按物理遍历确认String/copy的局部事实。现在
每个值从当前SSA定义追溯、缓存，不因块被分割、逆向排列或复制链变长
新增恢复分支。首/后效果、receiver来源、可用性、descriptor及normal
return合同保持。一般表达式、phi字面量及phased字段仍开放。

完整文件回归又暴露两个表示缺口：普通流无依赖纯值跨块时强制局部存储，
以及森林依赖物理构造顺序。现以共同typed SourceEvaluation纯值合同、
无输入/效果/异常/隐式上下文和原Language值作为证明前提，记录确切唯一
消费UseId，独立重查census及所有权，再从原constant/origin预构造一次。
这是无依赖语言值的语义证明，不是字符串opcode、特定寄存器、PC、块形状
或样本选择。logical selection、phased reference和纯值所有权分别校验。

额外登记expression_forest.cc::CanRetainPrefix的实现边界：仍只保留单块
normal正文前缀，拒绝异常/phi/复杂作用域等前缀。不能称作语言语义条件，
后续应以共同控制/效果/完成与缺口归属替换，不追加局部布局模板。
CallPlan的非inline callee引用存储、其他旧rest/派生协议快路径、一般
字段/表达式和作用域接口仍未全部闭合；本轮不宣称完成逐分支全库审计。

验证与固定五输入结果见status.md当前规则96；原生产样本身份文本搜索的
有限结论不升级为全库不存在特例的证明。AGENTS.md第1a节的禁止规则继续有效。

## 规则97：固定自身属性读取依据语义投影，不再依赖私有类 corridor

实际完整ViewModel模块的丢弃prototype读取此前只能随方法安装或初始化
corridor投影，否则强制类carrier和computed命名包装。它不是一般成员
读取的getter/receiver义务：固定runtime的原生class已安装不可写、不可
配置的自身prototype，读取取得已存在对象。新增共同copy/phi SCC身份
证明原ClassCreation，常量边界核对真实prototype键，最终ClassTree检查
对应原创建。因此未使用读取不要求同块、无分支、未逃逸或效果邻接。

具名键与计算键共用typed ClassPrototypeRead事实；计算键记录实际String
producer及原TextId，不把String域或任意调用结果当作值为prototype。
混合身份、未知键、普通对象或活跃结果保持原读取，优化精度不足不拒绝
整个函数。现阶段不同String producer经phi汇合但文本相同的键尚未取得
共同常量值事实，仍保留原读；不得为此追加phi形状或数量模板。

这项固定自身属性证明不取消实际方法安装、初始化移动、callee Reference、
scope/TDZ或异常/效果所有权义务。原ClassTree保留字段名/方法名的
profile/native合法性检查，不能把任何缓冲区对象无条件称作原生class。
新增源键与ClassTree身份变造反例验证最终条件证明边界。23个完整记录
及12个仍标记incomplete的输出表示简化；覆盖与局限见status.md规则97。

再次核对CallPlan没有同块及手工cross-inline例外回归，但inline-owned
Reference接口、module_guards邻接、phased selections corridor和单块
CanRetainPrefix等开放项仍在。此前审计表的共同替换方向保持；这次不是
全仓每个生产分支逐行审计闭合，不能宣称不存在其他布局边界。
### 2026-10-04：规则99，构造器捕获按控制流证明存储先后

`LocalSsa` 原先以 branch_target <= PC 拒绝所有向低地址跳转，并以
first_capture 的指令编号切断读取。`DerivedProjection` 又以原指令编号
选择最后非receiver写入及首个receiver初始化；`FamilyTrees::ReceiverGuards`
在已证明支配后仍要求 store < creation。以上地址条件不能定义执行先后。

共同 `OrderAcyclicBlocks` 现在证明可达正常图无环；局部SSA保留每个真实
site的类型化DAG rank，并沿同一图传播未证明只读的capture暴露状态。
消费者查询实际读取的PreservesRead，未保留capture见证不再是时间边界。
初始化候选与DefinedCaptures的最后写入使用这个共同顺序；跨块receiver
初始化由原支配区间证明，仅同块仍比较真实指令顺序。正常/异常效果、
原工作图操作和地址身份、环境逃逸及传递捕获写入证明继续成立。

DAG rank仅是充分的不可后执行证明，不是支配证明、执行历史等同或操作
重排许可。当前receiver suffix接口仍不能表示所有互不支配写入的精确
创建点cell快照；真实循环/异常环境也需activation-sensitive转移。保持
显式实现缺口，不能把rank或无环范围描述成语言准入条件。

回归使用两种相同执行、不同地址的完整decoded构造器：closure块放在
super store之前，以及初始undefined store放在super/closure/return之后。
普通/转发arrow、有无guard、1/200/201/402规模贯通同一FunctionTree和
printer。可写/逃逸捕获、同块早创建、分支绕过初始化、错误guard及实际
store/origin反馈继续有负例；Node独立对照即时setter、Proxy替换receiver、
getter/callee替换、noncallable和任意抛出值。

本次调用方审查另定位两个未闭合范围：`semantic_locals.cc` 的初始store
选择及跨块load仍混用原instruction顺序；`scope_facts.cc::Rebase` 在已
取得初始化/guard支配区间后仍有跨块PC比较。这些可能拒绝合法布局，
需要共同初始化快照/实际block身份替代，未在本次宣称清理完成。

## 2026-10-04：尾部语法投影与真实完成义务（规则 100）

共同 PureTailCompletion 将 module 的纯尾部完成规则复用于原生 callable。
只检查实际 function body 的末尾 direct return 及 typed undefined operand；
不查看 opcode 序列、PC、寄存器、CFG 布局、样本或源码字符串。更早/嵌套
return 和 finally 完成覆盖必须保留。这个 AST 所有权边界是语法等价的
前提，不是拒绝反编译的结构匹配；不满足时继续打印原 return。

async generator 有操作数 return 的隐式 Await 不能省略。原独立值/队列
检查没有区分该微任务边界；新增对照复现 completion 提前，再按共同
CallableKind 保留原返回。bare return 没有该 implicit Await。source
occurrence 仍落在真实结束边界，其他范围验证义务不放宽。

实际旧 unknown-parent 构造器仍走 pinned RuntimeSuperCallSpread：先
IsJSFunction，再私有 array 参数读取和 JSFunction::Construct。原生默认
构造器仅要求 IsConstructor，允许 Proxy/bound constructor，语义范围不同；
打印 super(...args) 又引入用户可观察 iterator。这些是尚未承载的真实 VM
义务，不能因源码常见写法或未知 SDK 父类名称删除。已有 invocation-frame
forward-all-args 隐式构造器证明保持。尚无样本运行证明该边界实际触发。


## 2026-10-04：以共同退出语义替换 preserving RETURN 的尾部匹配（规则 101）

RecoverFinalizers/CompletionTreeView 原 TailParents/TailWithin 仅承认尾部
Block/If 路径，拒绝已证明 preserving completion 的循环/暂停清理；另把
native If.alternate 固定当 RETURN，无法接受共同谓词反转后的源码。

改为实际 AST 的 Euler 祖先区间和原位、显式的 labelled block break。循环、
try/finally 不视作透明结构；break 终止原执行位置后的清理，途经的 finally
照常执行。RETURN arm 由原适配器的 fallthrough 与新鲜 TreeFlow polarity
确定，逆投影也重验该事实。原 completion 节点、operand、origin 和既有
控制/副作用/异常校验保留；不是删除校验或加入 loop/try 的局部白名单。

Block labels 只能供实际祖先 break 使用；continue-to-block、错目标、缺标签、
function body label 和 try/catch/finally 必需块上的非法标签拒绝。实际暂停
和 loop/nested-loop/post-loop override fixture 贯通共同引擎与 Node 行为对照，
覆盖三 profile、多种分支宽度和 200/201/402 规模，不用拒绝作为正例。

仍开放：既有 yield 与 guard 的同一源码序列包装、following placement、
completion_plan 按原 PC 查找 cloned occurrence 的精确身份，以及此前
semantic_locals/scope_facts 初始化顺序的跨块 PC 比较。它们是尚待公共模型
替换的实现限制。本轮定位的 402 select-many 失败在 FamilyEnclosure 的
TreeStructure 资源准入；累计 tree/scratch admission 不等同真实 RSS。
未抬高阈值、删除检查、修改正例预期或开展暂缓的 DFX。

## 2026-10-04：普通 cell 初始化不依赖跨块地址顺序（规则 102）

semantic_locals 原按物理顺序选每个 cell 的首个 store，且在支配证明后
仍比较 allocation/store/load 的 instruction 编号。scope_facts 对已支配
creation 的初始化 store 和 Defined guard 也比较跨块编号。这些是布局
限制，不是初始化或 Defined 的语义定义。

现由共同 LocalAccessPlan 保留每个 cell 的 disjoint dominator regions，
读取与捕获调用同一 InitializationBefore。store 支配、allocation 身份及
全部写入值域义务保留。同块编号仍表示真实指令顺序；跨块不以 PC 选择
执行先后。未保留捕获的暴露沿实际 DAG 前驱传播，不能按更早的物理
creation 误判兄弟分支，也不能漏掉地址更晚但执行更早的 creation。

解码回归覆盖两种反向布局、三个历史 profile、1/200/201/402 读取和独立
初始化区域，以及分支绕过 store、未知捕获暴露和晚 guard 负例。区域不是
reaching-value 快照；所有路径初始化的合流、循环/异常 activation transfer、
旧 deferred/module prefix 及既有 coroutine 包装限制仍是明确覆盖缺口。
这是此前定位的初始化条件修复，不是全仓形状条件审计已经闭合。

## 2026-10-05：undefined 静态字段声明是语言表示规则（规则 115）

共同printer对FieldDefinitionExpr中确切的UndefinedLiteral省略初始化
表达式，输出原生字段声明。没有按字节码生产者或样本名称判断值，也不
省略字段本身：无初始化声明仍在原位置定义自身undefined数据属性。
receiver及静态字段投影的既有义务保持；表达式来源是字段名后的零宽
事件。非字面量RHS不因运行结果可能为undefined而被省略或移位。

真实VoIP配对验收检查继承getter/setter不会被触发、字段和方法descriptor/
name/length，以及受控Promise中的共享字段重读、请求交错、参数getter
改写callee和原异常身份。样本名称/源码文本仅用于独立测试定位及有效JS篡改，
不进入生产恢复。1/200/201/402字段和非字面量RHS检查共同打印与来源。

仍开放：已有staged buffered literal跨选择时的机械赋值表示，以及普通/
异常native initializer interval的布局限制。它们不能因字段声明缩短就
被当作已解决，也不能靠增加更多局部形状或删除效果/异常义务来扩展。

## 2026-10-05：普通可用 RHS 的字面量初始化采用共同效果顺序（规则 116）

普通 LiteralPath 原 Same/Before 仅承认同块，字段按物理 OpId 排序；
普通 use census 也只检查 allocation 所在块的直接使用。这些不能定义
所有权、执行次数或未完成对象的观察，且纯复制/同身份 phi 不是真正观察。

现为普通路径一次构建共同 EvaluationAliases 与 EffectOrder。字段 RHS
调用 actual-allocation ValueAvailableAt；forward must-reach successor 与
exact predecessor 构成同一 allocation 的全路径单次写链。字段数量只
约束遍历界限，不能替代身份/执行次数证明。已证明 capability 后不再附加
同块、PC 顺序、邻接、producer 名单或 selection 数量条件。字段依共同
reverse-postorder 排序，normal/phased 共用 canonical-use 索引检查真实
观察和 phi edge use，保留私有值域、own descriptor、数组索引及异常义务。

单元测试原两处把纯 unused ValueCopy 当作观察，现改为真正的 heap read；
纯参数复制作为合法 transport 正例。实际解码的绕过写入、重复写入、纯
循环、提前读取及 DEBUGGER barrier 仍拒绝；三 profile 的四种布局、
1/2/200/201/402 字段和重复复制/分支实际输出完整函数并独立执行。

仍开放：late-owned RHS 的普通 local native interval、phased unique corridor
及条件/分阶段初始化恢复为原生对象表达式。保留这些旧 fast path 的明确
前提，不增加局部模式；不能把当前 available-RHS capability 宣称为所有
复杂初始化均已恢复。本轮固定五 ABC 源码字节未改变，阶段一尚未完成。

## 2026-10-05：条件极性与等值互补属于语言表达规则（规则 117）

共同 printer 原条件表达式保留 NOT 包装及反向分支，BooleanOperand 又
在等值结果外保留逻辑取反/双重转换。现以 typed UnaryExpr NOT 的极性
归一化 conditional，奇数极性交换原 consequent/alternate，偶数极性
保持原分支；条件及被选分支仍在原次序执行。等值运算符的互补由
TreeEqualityComplement 的 exhaustive enum 映射定义，不是值 IR producer
准入名单，更不根据字节码、样本、名称、PC 或源码文本决定恢复。

关系比较因 NaN 没有相同的互补关系，保持 NOT；不以数学直觉把 < 改成
>=。转换异常、getter 次数/顺序、返回值及对象身份照旧，重排分支的
原 ExprId 保留实际 source range。被省略 NOT 的 range 仅覆盖条件，
不会越过问号落到任一分支。优先级查询消费实际输出运算符，保留指数、
一元及嵌套比较的必要括号；原 FunctionTree 与共同语义/来源验证保持。

这不解决跨语句 snapshot 临时变量、staged literal 机械写入、未恢复
构造器、完整签名/字段或所有 record 的独立风格验收。源码投影不能被
当作这些恢复义务已经闭合，也不能授权数值默认合同变化。


### 2026-10-06：显式语言数值语义恢复普通 NEG（规则128）

实际WindowUtil getCalDegree在显式二元模式下因raw parameter NEG结果无法
证明而UNRECOVERED。用户授权新增独立language_numeric_v1；默认V3及旧
二元模式含义不变。共同scalar adapter/normal/phased sparse solver/linear
lexicals按原输入事实授予Number/BigInt正常结果，不以先前乘法、TS注解、
参数拼写或样本作为原参数后续转换的依据。legacy NEG的forest与fresh
operand checker消费同一typed premise，旧模式仍检查minimum-tag witness。
既有Unary/Binary/Update AST及printer负责嵌套/优先级；NaN原AST位模式
保留，只有该显式契约下的文本边界忽略payload，private编码继续拒绝。
没有新增same-block、adjacency、固定选项数量、producer名单或局部字节码
模板；arity=1/2是原typed操作语义。复制/拆块、普通/异常、负例与200/201/
402覆盖属于新功能检查。未知super父品牌及私有数组义务没有被数值模式
放宽；整体record与平台验收仍须独立完成。


定向numeric_update_tree_source_test另暴露普通临时初始化实际语义错误：
后一参数内部更新承载原producer赋值，前一参数先读其尚未初始化的binding。
共同snapshot planner现在按inline forest的真实eager use顺序挑选occurrence，
并在全部provisional parent assignment形成后重建实际读取/初始化顺序。
失败时保留原Root语句，bounded dependency queue同时保留被提前执行的输入
赋值；每operation/use最多访问常数次，不反复全图retry。fresh checker核对
相同availability义务，并拒绝把赋值移到第二次读取的篡改。旧snapshot同块
准入仍是明确实现缺口，未新增或扩大；没有INC/call名单、参数数量模板或
样本分派。三个profile、普通/异常、201copies/拆块及旧值/更新值/callback/
原异常对照覆盖该语义。没有把INCOMPLETE/refusal算为这项正例。


### 2026-10-06：显式语言构造模式恢复普通 SuperSpread（规则129）

用户独立允许native super语义，包括动态Proxy/bound父类、new.target、
iterator及原异常；默认和既有两个数值契约保留。未知父品牌是原pinned
语义义务，新模式是显式验收选择，不能由语言数值授权推导或由样本假定。

新增条件分别证明：当前源契约允许native spread；位置属于derived
constructor语法；输入/结果数和角色符合typed SuperSpread；original
FileFunction/work graph、方法和完整route identity一致；原constructor
输入通过既有稀疏DerivedValueStates的copies/cells/phis确为当前调用身份；
原第二输入对应spread child。没有同块、邻接、固定PC/register、producer
名单、参数数或样本名字准入。class context、receiver初始化/guards、
闭包保留及效果/异常顺序仍由原family/evaluation/projection负责。

开发途中对native super父类读取时机作了错误判断，曾增加提前读取要求。
独立Node probe证明range/spread都在参数求值后读取父类，已完整撤销这项
额外snapshot条件和对应拒绝断言；原已提交的共同初始化顺序修复保留。
getter参数现在是正常组合正例，不要求机械提取临时变量。复制/拆块、
200/201/402增长与foreign constructor、缺失owner、stale契约负例共同检查。

实例字段表示、implicit constructor、继承setter、配对implicit构造器的
iterator污染及全record验收尚开放。不得把完整函数树或局部constructor
对照扩大成这些行为的证明，也不得增补布局匹配来掩盖其表示缺口。


## 规则 136：class 命名 carrier 的通用替换

规则76保留的“非同名 identifier 上下文一律计算属性包装”是表示限制。
ClassNames 现通过一次 typed lexical traversal 判定新增 class-self 环境是否
遮住实际存储。安全 class 使用原生名称；同名可写 module/capture、heritage
TDZ、未知正文及不可表达标识符保留原表示，不使 AST 新增拒绝。没有以类名/
record/sample、固定 producer/selection 数、同块、邻接或字节码序列选择恢复。
名字比较仅是必要的语言词法边界，不按名字分派语义。

普通 source ownership、owner/symbol identity 与范围检查继续存在；它们防止
读取错误存储或非法数组索引，非图形状准入条件。共同 visitor 进入 heritage、
每个 prepared family、accessor/static initializer 与 FunctionExpr 所在位置，
capture alias 跟随真实 target。未知正文只撤回原生命名许可，保留 INCOMPLETE/
UNRECOVERED 输出。算法/复杂度/预算依据见 function-tree-output.md 规则136。

新增测试包括倒置 expression arena、闭包 capture、同名局部与模块别名、
实际 capture 写入、保留字/非ASCII、未知正文、限额和200/201/400/800规模。
既有63组 class binding/module reassignment 对照及 named-self mutation继续
通过；新增无名称冲突的 Box 改用原生名，原外部绑定重赋值行为检查保留。
两个 Logger 与 WidgetCard/其余实际record沿 ABC-only 路径恢复后独立验收，
没有把包装消失当作完整阶段验收。full corpus、RSS/benchmark和周期审计
仍暂停；其他恢复准入/结构gate缺口继续由status记录。

## 规则 137：native receiver 保存与 ABI census 的共同替换

原 source snapshot 机械保存 super/current-this 结果是表示限制，不是值身份
要求。EvaluationShape 的 typed receiver capability、BindingPlan 与实际根
TreeFlow 共同复用 native invocation storage；所有 initializing event、实参、
原 provenance、作用域、控制、效果和异常义务保留。TreeOperands 对每个
消费者独立核对 actual producer、owner 与 saving occurrence，错误参数替换
或删除 super 不能通过 fresh semantic mutation。VM derived entry undefined
始终独立；不存在“函数有 super 即允许所有 this”的 whitelist。

derived ABI 入口读数与源码 receiver 引用数的等式拒绝了合法 super 结果。
该实现 admission 已删除，精确身份由原共同树对应校验承担；不是删除真实
receiver 不变量。普通 ABI census、owner、frame 与 callable 要求继续保留。
同样，静态字段 printer 不再用全 arena field-count==child-count 准入：共用
DiscardedInvocationRead 消除已初始化普通 this 的无副作用语句，原字段语法
及来源仍检查。derived/arrow 的 this 不沿此投影省略。

新增 current/initialized×COPY×拆块×getter 与分支组合；actual ABC Widget
构造器含 current-parent Proxy、bound target、foreign object return、替代
new.target、参数默认值、字段状态、任意 throw identity及有效JS mutations。
原语言构造模式仍独立、显式，默认 VM/profile 语义不变；未用样本路径、
类名、图形状、固定 producer/selection 数或寄存器布局做 production 分派。
完整字段表示/implicit ctor/平台生命周期和阶段一独立验收仍是实际缺口。

## 规则146：丢弃结果的空值语句观察

原三域有限解释和reference formation复用到ExpressionStmt/Block/If，按原
控制语义合成无效果或同一原效果occurrence。typed ExprId/StmtId投影复用
member/call分类、printer及来源计划。null和undefined域不能丢失原效果，
other域必须保持原receiver、key/argument/callee、形成次序和执行次数；
opaque效果后的域相关guard必须有新的值流证据，不能沿用旧reference事实。
这些检查证明身份/效果/异常/完成，不是两个guard、同块、邻接、producer
名单或固定selection数的附加条件；逆序arena与decoded COPY/块拆分共用。

当前投影保留一个原效果表达式，可包含任意已有复合表达式；不能删除第二个
独立效果或把live phi写入当作无效果。声明、abrupt、loop、handler、debugger
和gap尚无丢弃表达式摘要，原完整或显式部分语句继续输出。这些是实现能力
范围，不是语言不变量，也不能扩成新局部pattern。一般多效果sequence、
分离形成和跨reference链需要共同模型扩展；完整phase gate仍开放。

80共同树/32,000行为、六语义反例/typed预算边界和336 actual decoded函数/
75,264行为验证此边界。初始live结果join正例失败后保留作表示反例，并另验
实际void观察，未删除真实写入或来源检查。fixed-five/six-mode导出只改变
MiniGame和ShoppingFullScreen原void guard的共同投影，样本只作独立测试；
具体范围、失败/成功和暂停事项见status.md。


## 规则172：以共同活跃性证明私有存储合并

binding_interference 从已检查 FunctionTree 的求值/控制完成意义建立图，
copy 只提出待证变量对；最终读取经替换链缓存解析，不限于原直接叶。
干涉由真实 read/write、异常及暂停恢复路径决定；
没有 ++ 模板、同块、邻接、PC/寄存器布局、样本名或固定 selection 数。
转换抛出在写入前，故 catch 只读转换前旧值时可安全合并；更新后另有可抛
调用/await，catch 观察旧值时必须保留。yield RETURN 的 finally 读取也保留。

活跃性不能证明词法身份：每个改名后的 occurrence 由共同作用域解析检查，
原声明与原生 for-let 初始化/生命周期分别证明。删 empty declaration 必须
证明初始 undefined 不被读取；source local、capture、outside-body 不参与。
输出 Name 与 class-self 自由引用使用同一 typed storage map，原 IR/证书不改。
最终惯性 store 的省略按既有完成事实，先更新 loop-entry 投影再生成声明。

保守 finally continuation 并集、一次 disjoint pair 合并、跨捕获/参数环境及
严格资源合同的命名包装仍是明确实现缺口，不是语言不变量。测试包含逆序
arena、0/1/200/201/400/800 empty blocks、独立多 copy 对、shadow/capture/
初始 undefined、catch/await/generator return/throw；独立错误合并 mutations
必须是可解析 JS 且行为不同。实际 pasteboard 两个循环直接更新原循环变量。


## 规则173：共同流模型的过渡责任边界

干涉消费者已删除整个FunctionTree/statement/expression构造分支，新的
RecoveryFlow承担typed定义/读取/完成模型适配。小图独立oracle通过，
真实输出保持。不是把Coalesce重命名：该函数仍保留的CompletedStore/
初始化/生命周期准入逐项列于unified-variables.md，尚未宣称退出。
LegacyFlowProjection携带旧事实是明确过渡缺口，不是新semantic premise。
后续只允许扩充共同模型/分析精度并替换旧决策，不扩展初始化/快照/循环
各自的局部条件。复杂finally保守图不授予binding lifetime变化权限。

### 规则177：发布范围不再独立匹配省略语法

FamilyEmission删除PlanNullishSyntax、DiscardedInvocationRead、
ImplicitTailCompletion的第二次恢复判断。省略合法性仍属于原恢复分析；
打印事件显式记录GeneratedExtent，发布只验证同一产物的坐标类别和
函数归属。默认跨度要求非空，显式边界要求相等；这证明来源传输完整性，
不以空范围反推语义省略，也不增加同块/邻接/图形状准入。
循环头跳过尾部省略根的遍历漏洞通过继续消费原节点修复，未新增恢复模式。
测试端仍独立重算恢复计划、检查尾部/可选链范围关系并执行生成源码；
消费者信任恢复事实不代表语义验收已经完成。具体证据见status规则177。

## Rules180: dead-write decisions use shared liveness

The new definition-elision consumer does not use statement adjacency, same-block
availability, first-read syntax, sample identity or producer operation lists.
RecoveryFlow records native declaration initialization and successful write effects;
FlowLiveness supplies whether each definition reaches an observation. The proposal
pass only selects dead inert assignments and preserves their RHS. Compiler-private
nonescaping identity is an observability premise, not a spelling heuristic.
Initialization/escape facts remain the documented legacy adapter gap.

Legacy resource-observable contracts do not run this new source transformation:
existing naming preservation may need an allocation envelope, whose resource
failure equivalence is not established. This is an explicit capability limit,
not a language property; no RHS shape matching was added to narrow that check.
Coalesce::CompletedStore remains unchanged and still requires replacement by
shared initialization/lifetime analysis. No new exception was added to it.

## Rules181: discarded-value demand is semantic, not statement adjacency

A discarded region denotes an ExpressionStmt's ignored result, not a recognized
copy sequence or basic-block shape. Its effect fact is composed by RecoveryFlow
from the existing intrinsic/initialization/write semantics. The elimination pass
consumes typed regions and demand facts from the shared backward solver. It
does not inspect expression syntax or materialize every reaching-definition edge. Control statements and their condition reads stay outside the
removable regions; source declaration initialization forces retention. Both an
entirely unused cycle and a demanded chain use the same worklist rules. Storage
and scope admissions are unchanged; no CompletedStore exception was added.

## Rules182: declaration retention is independent of value demand (superseded by rules222)

PlanBindingElisions uses FlowBinding exposure plus retained semantic occurrences
after a definition-elision proposal. It never uses variable spelling, first use,
adjacency, block identity or a producer pattern. The kUndefined definition denotes
the existing language initialization event, not a pattern of source statements.
Any retained read, assignment, update or other definition requires the binding;
capture/external exposure preserves identity even without a local read. A dead
undefined value is therefore not permission to remove its still-used lifetime.
Both proposals are prepared before the shared projection changes. CompletedStore
is unchanged; general lifetime movement and live-undefined storage sharing remain
explicitly unconverted obligations.

## Rules183: all flow occurrences consume the committed storage map

Storage identity is an explicit projection input, separate from immutable aliases.
The semantic adapter applies it uniformly to reads, assignments and both update
halves; it never dispatches on sample, block or neighboring operation shape.
The dependent cleanup stage is triggered by actual producer changes, not counts,
function names or layout. Old initialization, name and lifetime proofs remain
unchanged. The adverse test is an ordinary write through an eliminated binding
followed by a read through its retained slot; pre-storage analysis loses that
dependency. Both flow facts and independently executed source exercise it.

## Rules184: live undefined no longer bars storage sharing

The Coalesce CompletedStore admission is removed, not renamed or moved to a new
helper. An independent initialization plan consumes shared liveness and the
proposed map: preserve each live undefined at its original site, omit dead ones.
Shared interference checks whether that write clobbers another live value, and
completion dominance proves the destination initialization precedes the reset.
The existing lexical visibility/activation proof is reused for the explicit write.
No same-block, adjacency, first-use/store, operation-sequence or sample test is
introduced. Both repeated-loop initialization and straight execution use the same
semantic plan. Original copy/constant CompletedStore and initialization/scope census
are still explicit migration gaps, not claimed as retired by this change.

## Rules185: reference order comes from the projected flow

Coalesce no longer checks statement traversal controls/region intervals or the
original expression completion order to infer initialization. It also no longer
walks all original expression syntax to rediscover reference kinds. RecoveryFlow
emits actual binding read/write occurrences once, and shared FlowInitializations
answers their completion-order obligation using all completion edges. A reference
removed by an earlier pass cannot block recovery merely because its old arena
position preceded a native declaration. A still-executed reference before that
declaration fails the common proof. Name resolution and binding activation remain
independent requirements, including for unreachable retained syntax. No producer
list, sequence, adjacency, same-block or sample admission replaces the old checks.


## Rules186: expression facts and inert-statement proposals

The separate stored-result/evaluation traversals are replaced by one const
AnalyzeExpressions pass on the current projection. Inert-statement scanning now
returns a proposal before any omitted flag changes. Consumers do not reuse either
result after committing changes. No new recovery admission or opcode/shape/sample
condition is added. The existing InitializedRead scope/census obligation remains
explicitly legacy; this refactor does not claim to replace it with dominance.


## Rules187: Constants retires CompletedStore

Constant propagation no longer requires the stored occurrence to be the first
census observation or all observations to fit its original expression region.
Shared all-read liveness and read-origin coverage prove that the proposed static
definition supplies every reachable read, with no live undefined/other definition
or missing entry value. Primitive literal identity across repeated executions is
separate from this coverage proof. Abrupt exits before a join therefore compose
without a branch-specific production path. The existing conditional-missing-store,
throwing/finally and loop tests continue to preserve competing values.

No new same-block, adjacency, producer-list or sample test is added. Constants
keeps its typed primitive-literal lattice and private single-write representation;
Aliases/ForwardSnapshots still carry the old CompletedStore obligation pending
separate value/lifetime migration. Literal proposals are committed only after the
shared-analysis and sparse-propagation read phase finishes.


## Rules188: Aliases retires CompletedStore and initialized_first

Alias recovery uses the same common definition coverage as constant propagation,
freshly computed after constants commit. Its availability decisions no longer
call CompletedStore/PrivateCopy or declaration initialized_first. Both retained
source and destination copy must cover their own reads; missing entry/undefined
and competing definitions remain semantic failures. Dynamic producer re-execution
cannot bypass a covered copy on a path to its read. Source spelling and activation
are still checked separately, and captured/mapped-argument state stays observable.
An abrupt alternative and common use therefore need no branch-specific recovery
condition. No same-block, adjacency, fixed shape or sample rule is added.

Confined/RootLifetime and original alias reference enumeration remain documented
migration gaps. CompletedStore now remains only in ForwardSnapshots and must not
be expanded as a replacement for common value/effect/lifetime analysis.


## Rules189: final CompletedStore consumer removed

Snapshot value coverage now uses the same shared definition analysis as constants
and aliases, with read counts from current FlowReference events. CompletedStore
and PrivateCopy are deleted rather than renamed or moved. Their dead store-region,
declaration-control and expression-completion-order metadata is removed too.
Dead-read cleanup precedes snapshot planning; proposal computation and application
are separate. No old arena occurrence survives as a second value-availability
admission after it has been removed from the current flow.

The existing motion epoch/control-region and lexical environment checks remain
explicit migration gaps. They still prove/bound effect order, execution count and
name activation and are not broadened with new cases. No sample, same-block,
adjacency or new graph-shape condition replaces CompletedStore.

RunPass now owns invalidation of the local graph/liveness pair after any changing
pass; unchanged passes share immutable facts. This is projection dependency
management, not a new recovery admission. Pre-snapshot dead-read cleanup and
post-storage cleanup have explicit fact dependencies. No extra pass is scheduled
merely because snapshot syntax changed: its RHS occurrences remain single and
its own read/store/declaration are removed together.


## Rules190: alias name checks stop recounting syntax reads

Alias reference queries use FlowReference binding/site identities from the same
current flow as definition coverage. The original SymbolExpr scan and post-query
syntax cast are removed. RootLifetime and indexed lexical lookup remain distinct
activation/name obligations. Compound typeof and inner-name shadow tests do not
introduce operator-specific production branches. Canonical activation and the
remaining legacy initialization/motion conditions are still migration gaps.


## Rules191: initialized-first/region admission removed from effects

InitializedRead no longer decides whether a binding read or write completes
normally. The shared completion graph supplies per-occurrence initialization
proofs, so an earlier TDZ observation does not force all later reads to remain
effectful. The old initialized_first, definition_region and per-binding read
region fields, and unused region interval storage, are deleted. Region identities
remain only for the existing snapshot-motion limitation; no new shape is added.

A conservative graph precedes effect refinement; absent signature-program events
retain evaluation. Function-self body initialization is explicit. Typed pass
contracts preserve only proved positive occurrence facts through supported
transformations; event-indexed analyses always invalidate after plan changes.
Canonical activation, default-parameter program modeling and legacy declaration/
motion lifetime proofs remain distinct gaps. CSR graph input and prepaid buffer
reuse change representation/ownership, not semantic admission.


### Rules192: commit lifecycle, not a recovery admission pattern

Variable pass changes now enter a shared commit phase before the first write.
Dependent facts are invalidated there; the scheduler observes the projection
revision instead of trusting pass-returned changed flags. Analysis access during
commit is an ownership failure, never a same-block/adjacency/opcode/name test.
It prevents consumption of a partially mutated projection. No semantic recovery
predicate was added. Existing value, exception and lifetime obligations remain.


### Rules193: remove printer-owned discarded-operand optimization

Comma-left elision now consumes shared completion facts in a dedicated pass.
Its read occurrences leave the projected flow before dependent dead-definition
and snapshot decisions. The old printer test of ExpressionEvaluation is removed;
printing only consumes replacements and transports omitted source ranges.
Sequence grammar defines a discarded value in the language. No opcode sequence,
block adjacency, register layout or sample identity is used. Required coercion,
TDZ, calls and suspension are excluded by shared effects, not by a whitelist of
recognized left operand syntax. Global pass convergence remains open.


### Rules194: retire original-syntax snapshot observations

The snapshot epoch counter now consumes reads, expression writes and intrinsic
effects from the current RecoveryFlow. Original IntrinsicEvaluation queries,
statement-omission lookups and literal exceptions leave that consumer. The old
expression-statement census and current-statement field are deleted. Discarded
operands have no events and cannot block forwarding merely because their syntax
remains in the canonical arena. No sample, adjacency or opcode rule is added.
Legacy order/control/region/environment motion obligations remain; this bounded
migration does not claim that common activation analysis has replaced them.


### Rules195: remove snapshot epoch and control-prefix admission

Snapshot execution order now uses universal next-observation propagation on all
RecoveryFlow completion edges. The prior equal-epoch and equal-control-prefix
checks and counters actually leave the decision path. A transparent split/join
can be crossed because all paths prove the same next read; exits, intervening
observations and possible nonterminating transparent paths fail that semantic
obligation. There is no path walk per candidate or recognized control shape.
Region identity remains a documented implementation restriction for matching
handlers/activations until shared context facts replace it, not a language rule.


### Rules196: remove snapshot same-region admission

Expression-region equality and its syntax-census state are deleted. Common
bidirectional observation pairing proves successful-write/read correspondence
without replay or bypass; common reference exception contexts preserve handler
and cleanup destinations even for a nonthrowing destination read. A once-only
loop-entry case now succeeds without a loop-pattern branch, while repeated-read
and changed-handler mutants are independently rejected. Lexical identity and
lifetime proofs remain in their documented owners. Full unwind/activation and
canonical-IR precision remain gaps, not new local admission conditions.


### Rules197: separate loop grammar planning from publication

Loop declaration recovery now consumes immutable projection facts and emits a
complete typed delta before any mutation. Its expression-prefix/declarator-suffix
rule comes from ForDeclaration grammar, not a recognized bytecode sequence.
Initialization, binding identity and lifetime remain upstream obligations. No
new loop-count, adjacency, name, same-block or sample restriction was introduced.
The old interleaved decision/publication traversal has been removed.


### Rules198: remove direct-SymbolExpr copy admission

Aliases consumes common normal-result binding facts instead of testing its RHS
for SymbolExpr. Effects are not discarded with the eliminated storage: only a
shared inert proof permits removing the whole statement. Retention dependencies
use semantic discarded ownership and a sparse many-edge graph instead of one
direct RHS occurrence/one blocked source. Existing coverage, escape, mapped
arguments, lexical identity and lifetime checks stay in their documented owners.


### Rules199: ignored result recovery follows shared value use

Discarded sequence results are recovered from FlowValueUse and inert completion
facts. The consumer does not require a top-level expression statement, a fixed
wrapper depth or an adjacent producer. The semantic builder owns value transport
through sequences, choices, logical control and replacements. Observed results,
branch values, coercion/throw effects and unmodeled signature uses remain.


### Rules200: inert statements do not require an upstream replacement

Statement omission now consumes current ExpressionFacts for every expression
statement. The previous requirement that its root already appear in the
replacement plan is removed: that was pass-history admission, not a semantic
obligation. The statement discards its result; initialization and effect facts
prove absence of required evaluation. Declarations remain separate, including
undefined initialization, and TDZ reads/coercion/calls remain required.
The pass runs before demand and snapshot analysis and after later projection
changes, with centralized invalidation at commit. No printer optimization,
sample dispatch, same-block condition, or expression-operation whitelist was
added. Tests include ordinary locals without any compiler-temporary candidate,
reverse arenas, retained exceptions/effects, independent execution and geometric
work scaling. Global pass convergence and original BindingUses migration remain
open; this change removes one concrete dependence on prior rewrite history.


### Rules201: snapshot write cardinality follows the current projection

ForwardSnapshots no longer requires the original BindingUses write count to be
one. It counts current FlowReference writes alongside reads, including typed
statement-site writes, and checks cardinality with current definition coverage,
execution pairing and exception context. Eliminated redundant writes therefore
stop blocking forwarding; retained evaluations still constrain motion. Original
store/declaration identities remain transport and lifetime inputs: this change
does not yet select arbitrary successor definitions or claim all BindingUses
consumers have migrated. No new sequence, adjacency or same-block admission is
introduced. Redundant self-assignments with and without effects, reversed statement
arenas and geometric input sizes exercise this pass interaction. Counting adds
O(B) storage and O(B + R) work for bindings B and current references R.


### Rules202: snapshot producers come from current covered definitions

ForwardSnapshots selects the covered FlowDefinition and its RHS from the current
graph, instead of selecting BindingUses.store and mapping coverage back onto
that original first write. The old BindingUses.root_store index and its Scan
update are deleted. The owning discarded evaluation supplies the commit target.
Current read/write counts, bidirectional motion, exception and environment proofs
remain independent obligations. Original first-store history no longer excludes
a retained successor after dead-definition cleanup.
The existing whole-assignment-statement projection boundary remains explicit: a
nested write needs occurrence-level removal that preserves its enclosing effects.
This is a transport limitation, not a language invariant, and no new local
sequence/layout admission was added. Declaration and environment recovery still
use legacy provenance; this does not complete binding-lifetime migration or
global pass convergence. Tests compose discarded initial reads and overwritten
values, effectful dead writes and observable earlier values with reverse arenas
and geometric sizes. Selection scans B bindings, D definitions and R references
in O(B+D+R) work with O(B) additional storage.


### Rules203: statement ownership consumes normalized expression identity

ExpressionFacts now publishes the terminal identity of each current replacement
chain in the existing postorder analysis. Snapshot transport compares this
identity with its covered definition, rather than comparing the original syntax
root. No comma/operation-sequence special case was added to snapshot recovery;
all consumers see the same current expression normalization. Required enclosing
effects still prevent whole-statement deletion. Arbitrary nested occurrence
removal remains an explicit transport gap, not a semantic invariant.
The transfer plan now records the moved RHS identity instead of a boolean. The
printer maps all other omitted origins to the statement boundary and preserves
the RHS destination span. This is origin transport, not printer-owned semantic
optimization. Tests cover both inert sides, retained effects, reverse statement
arenas, 200/201 and geometric chains, independently executed sources and mutants.
The shared root table costs O(E) work/storage for E original expressions; it
avoids a replacement-chain walk for each candidate.

The new TDZ adversary also exposed a missing write-completion obligation after
Rules202 removed original first-store admission: read coverage and RHS motion
alone do not authorize deleting PutValue. Assignment forwarding now requires
the shared FlowWriteEffect::kInert proof. Native lexical initialization remains
a distinct definition kind. This is an exception/initialization proof, not a
declaration-order, same-block or layout test. The independently executed
`store; return read; let binding;` case must retain its ReferenceError after RHS
effects, and must propagate an earlier RHS failure unchanged.

### 2026-10-08：规则216，初始化引导事实与当前图事实分离

- 当前流图会细化不可能的异常边；引导图的肯定初始化证明可以传递，
  但其否定结论不能代替当前图的精确支配分析。事件编号不变不是分析
  结果完全相同的证明。
- CurrentFlow不再把引导FlowInitializations发布为最终图缓存；
  CurrentInitializations按需分析最终图。未增加任何样本、同块、邻接或
  操作序列条件，未删除效果/词法生命期义务，也未新增迭代精度循环。
- 共同图测试分别保留真实异常和移除不可能异常，并覆盖0/1/200/201/
  400/800个中间节点；旧正证明仍安全，新增精度不等于完整生命周期。


### 2026-10-08：规则217，显式全局名字替代整环境准入

- GlobalNameExpr进入共同FlowNameReference，使用当前owner及NameId批量
  查询目的作用域，替代该表达式无条件要求环境一致的旧限制。词法解析
  共用TreeScopeCheck索引；真正遮蔽（含TDZ）仍阻止移动，无关flag不阻止。
- 组合的双重not携带同一名字观察，原生全局getter必须保持一次读取、
  抛异常和返回关系。名字查询不授权省略效果，原双向motion/异常证明保持。
- 闭包/类/隐式helper/observable资源等尚未表达的依赖仍保留旧边界，
  不能从这次显式名字迁移推出全部跨环境移动已支持。


### 2026-10-08：规则218，this所有权与局部环境分离

- ThisExpr的FunctionOwnerId由共同树验证；同一准备内的快照不能进入
  子函数树。该所有权事实进入共同词法依赖摘要，替代this遇到任意局部
  声明就要求整环境一致的旧限制，组合表达式保留该依赖。
- 这不证明this已初始化：派生构造器/arrow原效果保留，双向motion和
  异常路由继续控制移动；方法getter及receiver身份不能替换为参数读取。
- 目的flag及同名input局部声明均作通用正例，含receiver变化、getter
  异常/次数和真实派生构造器super前执行比较；未添加生产形状匹配。


### 2026-10-08：规则219，存储提交后的复制传播与当前owner

Aliases移除expression_scopes_及按原ExprId推导RootLifetime的决策路径。
词法可见性与收窄声明生命期消费共同FlowReference.owner，覆盖证明仍由
当前flow产生；快照移动不再让旧scope决定后续值替换。owner存在是私有
body读取的内部表示不变量，不是同块、邻接或原布局准入条件。

Storage及独立identity/inert清理后显式调度同一Aliases算法；该依赖让
合并后只有一个值定义的slot重新进入不可变复制分析。没有新的源码/样本
名字、opcode序列、图形或固定选择数量匹配。两阶段别名与直接slot按
约定O(1)组合，之后不再存储合并；每次提交统一失效整个ProjectionFacts，
别名提交也清除旧初始化传输证明。源码/capture写回、效果、活跃undefined
及映射arguments义务保持独立。后续声明语法只消费已证明的计划。

正例包含callback观察的往返复制；反例包含先取得snapshot再进入参数
同名TDZ scope的读取。变体反向statement arena并增加0/1/200/201/400/800
空块，独立行为及错误替换验证见status。未宣称全局pass不动点、完整绑定
生命期或original IR correspondence已经完成，不继续扩展局部模式。


### 2026-10-08：规则220，组间完整干涉替代两两配对限制

Coalesce移除paired bitmap及“一个symbol最多进入一对”的决策路径。
共同live-in/成功定义产生全部temporary干涉边，包含无affinity的端点；
独立PlanStorageCoalescing维护组间冲突邻接并收缩安全affinity。每组
所有成员必须两两无干涉，不能把相邻两对无干涉误当作传递证明。

代表选择复用共同spelling分组的唯一性偏好、native声明和当前初始化
dominator位置。名字用于源码词法身份与打印质量，既不定义值等价，也
不作为准入名单；同名绑定仍可合并。逐读取/写入的实际scope、初始化
及RootLifetime证明和独立活跃undefined写回保持。无样本、opcode序列、
同块、邻接、寄存器号或固定链长准入条件。图收缩只提案，后续pass在
提交统一失效后消费direct slot map，打印器仍不优化语义。

小图稠密oracle验证所有成员的跨组冲突；长链/链首链尾非affinity冲突/
反向symbol与statement arena/1/2/200/201/400/800及错误变换覆盖组合。
已有同名shadow长链验最多一个copy声明，防止代表选择退化。完整绑定
生命期、finally精度、原IR对应及全局pass收敛仍未宣布完成。


### 2026-10-08：规则221，直接初始化消费共同定义与引用

覆盖值/复制/快照不再要求所有定义都具有AssignmentExpr。原生词法初始化
在RecoveryFlow中提供RHS、copy、StmtId写引用、当前owner与异常路由，
消费者使用共同coverage、liveness、completion及motion事实。源码变量/
捕获仍保留身份；CompilerTemporary才允许移除存储。没有新增同块、邻接、
opcode序列、固定链长、样本名称或图形状准入规则。

独立DeclarationValue投影把移除绑定与保留RHS/写回分开；合并后identity
写入由StoredResults消除，效果由InertStatements处理，打印器不重判语义。
原绑定与目的slot均须在实际引用处完成初始化，防止掩盖TDZ读或写。
这是共同语义义务，不是按直接初始化语法扩展的禁止合并补丁。const的
不可写性质复用MutableBinding；原生初始化不重复变为另一个初始化语法。
所有新提交统一失效当前投影分析，后序pass重建；原IR/完整生命期及
全局pass收敛缺口保持。布局、分支/循环、异常和反例证据见status。


### 2026-10-08：规则222，绑定保留独立消费当前投影

原PlanBindingElisions依赖尚未提交的DefinitionElisions并与其联合提交，
现已退出生产路径。DeadDefinitions只删除无需求的赋值/非初始化求值；
独立Bindings在其提交之后读取当前flow及版本缓存的FlowDemand。需求
事实与其他ProjectionFacts统一失效，提交阶段禁止查询，提案只持有ID。

私有词法初始化的成功完成不再冒充必须保留的RHS效果；初始化region
通过typed owner连接绑定。保留的读取/写入和source/capture身份作为根；
若保留绑定还需要打印其无效果初始化，owner到RHS读取绑定的依赖由
共同事件一次发布并经稀疏闭包传播。未使用绑定可删除，必要RHS保持
原位置、GetValue、次数、异常路由；TDZ读取仍保留。仍活跃的初始化
值暂不单独裁剪，公开为精度缺口，而非增加新的语法准入条件。

未新增名字、样本、操作序列、同块、邻接或固定图形状判断。声明原节点
及已提交词法初始化消费同一义务。原始IR对应、完整生命期/finally/
capture及全局pass收敛继续开放。独立小图闭包、200/201几何增长、
复制/arena变换、异常/循环组合及实际record证据见status。


### 2026-10-08：规则223，死写入不依赖表达式节点表示

旧死定义提交从原tree提取AssignmentExpr，提案也只接受ExprId。
存储合并后的原生声明已成为语句级slot赋值，因表示差异而保留死写入。
现在共同FlowDefinition::WriteSite发布ExprId/StmtId位置，提案拥有RHS，
提交只消费typed site/value；原AssignmentExpr提取与ExprId-only路径移除。

共同需求和效果同时决定assignment/UndefinedStore的值删除；词法
初始化、update转换/写回和可观察写入义务保留。必要RHS GetValue保持
原位置、次数及异常路由。未加名字、样本、同块、邻接、固定图或操作
序列判断；semantic definition kind是初始化/赋值的语言语义区分。
当前活跃初始化值裁剪、完整生命期/finally/capture、原IR对应及全局
pass收敛仍有缺口。布局变换、异常旧值及错误写入/调用反例见status。


### 2026-10-08：规则229，正常值依赖闭包与后代准备结果共享

复制专用SCC和“表达式正常结果必须先由一轮后序事实变为已知”的精度
限制退出。共同source adapter一次发布typed正常值方程，当前投影只传递
已提交的替换、primitive与storage身份。稀疏单调求解器同时闭合绑定和
条件/逻辑/sequence结果，不新增整函数固定轮次或组合形状识别。更新、
未知计算与无来源循环保持unknown；终端/绑定读取压缩不丢弃操作数。

已知值只许可读取替换；写入、RHS次数/效果/异常、初始化、TDZ、作用域
和捕获由原共同分析独立证明。版本失效与Constants→独立清理→Aliases
→storage后清理→循环/声明语法的依赖保持；不在提交中查询旧事实。

类命名阶段准备的后代SourceVariables由同一打印owner保留，成员打印
消费exact tree的不可变计划及相同外部context的命名事实。旧重复pass
执行在该owner供应路径退出；相等副本、其他context与后续修订不能借用。
这是事实所有权/名称解析义务，不是块布局准入。目标global/module/
capture和结构验证保持，静态fields的独立准备仍记录为重复开销缺口。

未新增样本、opcode序列、相邻、同块、producer-list、链长或图形状分支；
没有修改预算或用资源失败切换语义。直接/借用方程独立对照、布局变换、
异常/更新反例及完整源码执行见status。原IR对应、完整生命期/capture/
finally、per-read值精化与全局pass收敛仍开放。


### 2026-10-08: rules230, declared pass dependencies and cleanup checkpoints

The former producer-specific cleanup booleans have left the decision path.
RecoverySchedule requires declared current facts, disallows analysis during an
atomic commit and enforces values -> storage -> grammar stage order. Cleanup
completion is published only by the ordered independent definition/initial-value/
binding passes. Dirty projections cannot enter downstream storage/grammar;
no-op passes avoid repeating already completed cleanup. Only the existing
snapshot-motion obligation transports an established checkpoint.

These are compiler ownership/order contracts, not recovery admissions based on
samples, opcodes, register/PC layouts, same blocks, adjacency or graph shape.
They neither infer value identity nor justify deleting a write. Availability,
identity, effects, exception order and scope proofs remain with shared semantic
analyses. Contract negatives cover stale facts, undeclared dependencies, nested
pass/commit reads, missing cleanup owners and wrong stages; generated-source and
actual-record verification remain independent. Per-read precision and global
pass convergence have not been implemented or claimed.

### 2026-10-08: rules231, actual read values from common completion facts

The binding-wide-only value limit has retired for completed private primitive
reads. Shared incoming liveness facts, successful definition values and actual
read references now close with the existing expression equations. Initialization
proof belongs to the flow bootstrap; every completion predecessor contributes.
Unknown/missing/entry/update values and observable cells remain conservative.
Independent stronger binding invariants are frozen before contextual refinement;
conservative unreachable incoming unknowns cannot weaken that separate proof.

These conditions establish value identity and completed GetValue. They are not
same-block, opcode-list, adjacency, selection-count or compiler-shape admissions.
Each repeated ExprId joins its actual references. Constants proposes read values
only; fresh ordered dead-definition/initial-value/binding passes separately decide
storage and writes, followed by unchanged alias/interference/motion obligations.
The printer consumes committed primitive values before aliases and retains source
range/precedence. It does not infer semantics from output or names.

Earlier tests that required initial undefined/known-zero storage now assert its
absence where independent cleanup is proved. Their independent execution checks
remain, and incorrect initial-value substitutions remain adverse cases even when
the old assignment is gone. TDZ, failed writes, unknown branches/updates, escaping
and source-local bindings remain counterexamples. Layout/encoding permutations,
small independent read graphs and composition/source verification are recorded in
status.md. No original SSA, arbitrary nonprimitive identity, complete binding
activation/capture/finally or global pass fixed-point claim is made.

### 2026-10-08: rules232, normalized placement and lexical slot preference

The original early Declarations call has retired. Sole placement follows normal
value substitution and the current independent cleanup checkpoint, before aliases/
storage; its commit requires fresh cleanup before coverage. Successful-definition
dominance over every completion edge and retained lexical extent remain its proof.
Required original RHS effects retain their occurrence. No second placement round
or source-form admission is introduced. Placement still carries completion in the
current model; moving it past all storage lost useful coverage and was retired.

Newly native loop declarations exposed a representative preference bias. Common
RecoveryFlow regions/occurrences now supply binding reference extents; contracted
groups union them once. Prefer a retained representative covering actual group
references over one that cannot; missing positions cannot prove narrowed scope.
If both cover or both fail, preserve existing spelling/native/completion ranks.
No group admission changes. Every mapping still passes completion/name/source
containment/initial-value proofs. An unconditional wider-scope preference regressed
real record loop spelling and was retired. Complete feasible choice among all
group members remains an explicit gap; this bounded choice compares two retained
candidates. No new AST scope inference or per-variable graph walk is added.

Repeated-loop merging assertions stay, rather than accepting added temporaries.
Tests reverse IDs/arenas and grow 200/201/geometrically. Independent execution
preserves early values/effects and TDZ/branch/catch/loop/source-cell counterexamples.
Loop harness explicit undefined no longer falls through its default, and mutants
remove the actual producer. status.md records failures and final evidence. Full
lifetime/capture/finally/original IR and global convergence remain open.

### 2026-10-08: rules233, final-group scope and initialization preference

The union-time two-winner rule is removed. Sparse interference contraction closes
membership/reference extents first; a final linear candidate scan considers every
original group member. Earlier spelling preference cannot discard a candidate
needed by later observations. Conflict membership remains greedy; no new group
admission or fixed shape is introduced.

Existing current all-completion initialization dominance now supplies candidate
availability alongside shared lexical extent. CompletionRegion and SourceRegion
are distinct types; reachable reference extents and initialization subtrees come
from the same immutable FlowInitializations, without another semantic inference.
Scope plus initialization coverage ranks candidates before spelling. Unreachable
references omit only execution demand, not lexical proof. Existing per-mapping
completion/name/lifetime/initial-value/cell obligations still decide legality.
Selection proposes storage only; neither RHS effects nor initialization are
deleted by its preference. The pass contract/version/commit boundaries remain.

An independent all-candidate oracle covers 45,056 small group cases; reversed
IDs/affinities, missing locations and 200/201/geometric cases target candidate
loss. Native original initialization and producer/update/writeback compositions
exercise generated source with independent execution and adverse mutations.
No sample, operation sequence, same-block, adjacency or fixed graph admission is
added. Exhaustive feasibility across name/cell/value obligations, original IR/SSA,
full activation/capture/finally and global convergence remain explicit gaps.

### 2026-10-08: rules234, occurrence transport replaces statement admission

Snapshot forwarding no longer requires the source write to equal the root of a
whole ExpressionStmt or to belong to a discarded expression statement. Common
FlowValueUse supplies discarded assignment-result proof; a typed transport removes
only that source occurrence. Sibling effects and enclosing observed results retain
independent ownership. Common successful-definition/read coverage, motion pairing,
exception identity, initialized inert PutValue and name/lifetime proofs remain.

The old source-statement-to-candidate scope table and whole-statement reference
queries retire. One common trial graph supplies actual destination expression
owners and optional typed transport roots. Nested replacements share their outer
proposal's dependence; unrelated moves can share a statement without sharing a
rejection. Batch name/reference proofs cover only transported RHSs. Rejecting an
outer resource environment cannot leave an inner move validated in its hypothetical
scope. There is no destination-statement grouping admission or per-variable graph
walk. Commit only removes initialization/declaration actions with the elided
binding identity; enclosing native initialization remains.

Tests include independent-positive/same-return rejection precision, dependent
loop/resource/TDZ negatives, return prefixes, observed assignment values and
nested native initialization, with independent execution and adverse mutations.
Arena reversal, sibling composition and 200/201/geometric cases remain. Current
resource/creation and whole-native-declaration printer limits are not language
invariants and are not expanded here. Original IR/SSA/lifetime/capture/finally,
full feasible storage selection and global convergence remain open.

### 2026-10-08: rules235, canonical and projected scope share one fact

Retired precision restriction: only ProjectedBindingScope supplied a storage
candidate region, while OriginalBindingScope always passed containment and relied
on name resolution after the representative had already been selected. Original
lexical regions now come from the same single source-adapter traversal; candidate
selection and final lifetime queries use the common BindingRegion/BindingInScope.
No same-block, adjacency, instruction sequence, sample name or fixed scope shape
admission is added. An inner canonical slot cannot gain visibility from a unique
spelling, and a harmless sibling shadow need not prevent valid outer-slot recovery.

Independent root/member initialization, actual-reference names, initial-value
liveness/effects and cell identity remain separate mandatory proofs. Pass order,
revision invalidation, proposal/commit ownership and grammar barriers retain their
contracts. Source cases and independent ancestry oracles cover inner/outside uses,
sibling shadows, reversed IDs/arenas, missing facts, adverse update/scope mutations
and 200/201/geometric sizes. Unlocated original scopes preserve the existing identity
contract, not a new lifetime theorem. Full activation/capture/finally, original
IR/SSA, exhaustive feasible representative choice and global convergence remain gaps.

### 2026-10-08: rules236, shared actual name visibility before representative choice

Retired decision path: Coalesce independently constructs TreeScopeCheck and uses
global unique-spelling counts before actual names are validated after selecting a
representative. Unique spelling now comes from the shared canonical spelling facts,
and direct shadow regions query actual current references of each finalized group.
Global uniqueness remains only a style tie-break; it cannot approximate visibility.
A candidate with a shadow containing a group use ranks below a name covering all
uses. A shadow hole containing no use does not block it merely because it intersects
the bounding extent. No sample/sequence/same-block/adjacency/fixed-shape admission.

Storage grouping still owns interference only. Final name resolution, completion,
lexical lifetime, cell identity and initial-value/effect proofs remain independent;
missing regions are an explicit preference precision gap. Canonical elided shadows
remain conservative because final name resolution still uses the checked canonical
scope tree. No new whole-function round or incremental partial-acceptance retry.
Tests use two independently shadowed spellings, active versus harmless scopes,
actual-use holes, ancestry/brute-force oracles, wrong-name/update mutants, reverse
arenas/IDs and 200/201/geometric/exact-short inputs. Original IR/SSA, rewritten
binding visibility, full activation/capture/finally and global convergence remain.

### 2026-10-09 rules237: current names after binding retirement

Obligation: a proposed source name resolves to the retained binding at each actual
occurrence. The common current graph now publishes retained-name presence from
binding kind/exposure plus all retained definitions/references. Canonical nearest
same-spelling identities are projected across retired private temporaries with a
sparse forest traversal. Current storage/snapshot/alias name checks share this mask;
old all-original-symbol activation exits those decisions. No samples, operation
sequences, block adjacency or fixed source/CFG shapes decide retention. Canonical
forest ownership validation checks semantic provenance, not compiler-layout admission.

The fact cannot delete a lexical initialization, merge observable cells or prove
TDZ/completion/effect order. Existing independent proofs remain. Source locals and
captures are retained even without a current read; unknown shadow identity remains
conservative. Independent ancestor masks, ID/fact/arena permutations, retained-local
wrong-merge/update mutants and 200/201/geometric/exact-short budgets cover this path.
Rewritten native-for visibility, relocated scopes and simultaneous prospective
storage retirement remain documented precision gaps, not language invariants.

### 2026-10-09 rules238: projected lexical name resolution

Obligation: each retained occurrence resolves its proposed spelling to the intended
current binding. The common name index sweeps current retained original/projected
lexical intervals using canonical typed spelling identity. All alias/storage and
snapshot symbol/free-name decisions consume it; original statement scope queries
and repeated TreeScopeCheck instances exit those optimizer paths. Current shadows
also come from this sweep, so narrower native declarations/native-for lifetimes no
longer cast their entire original shadow. Independent init/cell/value/effect and
completion/lifetime proofs remain; name resolution is not a deletion decision.

Explicit enclosing environments preserve self/module/capture/parameter parent
identity; missing local scope is unmodeled. Co-located conflicts/unknown facts
return typed gaps. Nested/disjoint intervals are a source lexical-scope invariant,
not an ABC or CFG shape admission. No sample, sequence, same-block or adjacency
matcher is introduced. Independent ancestry/mask/projection oracles, native-for
outside/inside-read source cases, actual syntax assertions, wrong-merge/update
mutants and layout/scaling/budget/reuse negatives cover the migration. Prospective
simultaneous storage retirement/renaming remains a precision gap, never a language
invariant. Full activation/capture/finally/original IR/SSA/convergence remain open.

### 2026-10-09 rules239: simultaneous copy-binding retirement

Obligation: every retained rewritten read must resolve to its fixed intended root
under the final retirement proposal. AnalyzeSourceNameRetirement starts with all
eligible copies absent and monotonically activates bindings required by name or
independent lifetime demands. Inert copy RHS reads are conditional on their owning
destination surviving; observable/embedded RHS reads stay required. The common
worklist combines lexical shadow activation with these conditional dependencies.
Aliases' optimizer-local old-namespace rejection and blocked-copy graph retire.
Value/cell/effect/completion/TDZ proofs remain separate and unchanged.

Nearest retained lexical parent and coincident-region peer identities are common
semantic facts. Unknown scopes or ambiguous declarations are typed capability gaps.
No sample/name/opcode sequence, same-block, adjacency or fixed CFG layout admission
is introduced. Fixed retained roots are the normalized proposal contract, not an
instruction pattern. Source and small independent graph oracles test simultaneous
retirement, newly retained shadows, conditional demands, legal preceding storage
recovery, TDZ/incorrect-root counterexamples and layout/budget/scaling stability.
Prospective storage-group renaming/retirement, full activation/capture/finally and
original IR/SSA correspondence remain documented gaps.

### 2026-10-09 rules240: joint storage namespace

Obligation: all remapped semantic reads/writes and live-undefined writes resolve to
their fixed representative in the final accepted storage proposal. Coalesce uses
common retirement closure rather than two original-namespace ResolveNames batches
and optimizer-local blocked-mask filtering. Root/original completion, lexical lifetime,
undefined liveness and interference remain independently required and proved on the
same unchanged flow. Rejecting a mapping leaves other member-local initialization
actions valid; storage sharing never makes its RHS reads disappear.

Representative completion/lifetime feasibility now precedes current-shadow preference,
which may become obsolete when another group retires the shadow. This is proof-order
repair, not a new compiler-layout matcher. Two writable-group positives, source-local
and interference negatives, independent execution/mutants/declaration counts, reversed
arenas/block composition and tiny rank/subset/throw/resume oracles cover the change.
No sample/opcode sequence, adjacency, same-block or fixed-shape condition is introduced.
Arbitrary renaming/relocation/re-ranking after subset rejection, full activation/capture/
finally/original IR/SSA/convergence remain explicit precision gaps.


### 2026-10-09 rules241: snapshot consumer dependency refresh

Obligation: a consumer following storage/alias changes uses the current retained
namespace and observations, with ordered cleanup complete. A revision-owned completed
snapshot attempt requests one fresh application at the stable storage boundary;
no-op producers do not request it and consumer edits do not create a self-loop.
This is a scheduling dependency, never source/bytecode admission. Old fact revisions
remain invalid even when the consumer checkpoint advances. Clean and dirty partial
cleanup groups, active-pass and wrong-stage queries are rejected.

The refresh reuses existing common availability, count, motion, exception, completion,
name and lifetime analyses. Storage can remove an inner lexical shadow and enable
ordinary expression recovery; source-local or genuinely interfering values keep that
shadow and retain snapshots to avoid TDZ. Independent execution/semantic mutants,
reversed statement arenas and block composition cover both. No sample/name/opcode
sequence, same-block, adjacency or fixed CFG shape condition is added. Lazy proof
construction changes cost only. Arbitrary incremental convergence, full activation/
capture/finally and original IR/SSA remain explicit gaps.


### 2026-10-09 rules242: definition-independent stable read values

Obligation: each substituted read has the same normal value under every retained
successful definition and resolves to the intended stable entry binding at its
actual destination. The common flat solver joins typed opaque identities alongside
primitives. Mapped arguments, unknown captures/signature observations and retained
writes defeat grounding; unknown/conflicting/unseeded/live-undefined inputs defeat
agreement. These are identity/value/capability facts, not producer shapes.

BindingValues only rewrites reads. Independent definition/initial-value/binding
cleanup owns deletion and preserves RHS effects, throws and lexical completion.
Common name and lifetime resolution validates all destination reads. Single-write
alias storage retirement remains its own contract; repeated-copy read recovery no
longer depends on that representation. No sample/name/opcode sequence, same-block,
adjacency or fixed CFG shape matcher is added. The explicit ReadValues stage prevents
later alias/storage/snapshot mutation of established destinations; it is scheduling,
not bytecode admission. The original shadowed-snapshot style test remains unchanged.

Source branch/loop/effect positives, initial-undefined observation, different/written
root and source-local/shadow/mapped-argument negatives, independent execution/mutants,
origin/expression oracles and layout/budget/scaling tests cover the path. Opaque roots
for arbitrary local/catch/captured values, per-occurrence symbolic precision, final
namespace allocation and global convergence remain documented implementation gaps.


### rules243: read values consume canonical storage slots

- Removed duplicate Storage interpretation and original-symbol-first read lookup
  from RecoveryFlow/BindingInitializers. One typed BindingProjection composes
  committed stages; the number of stages is a planner contract, not a bytecode or
  graph-shape admission. No new recovery candidate condition is introduced.
- Common current slot references, including every original member destination,
  retain the existing scope/name proof. A read substitution does not change
  assignment or update identity, delete RHS effects, or prove initialization.
- Shared repeated branch values and effectful copies recover direct reads; written
  parameter and inner shadow counterexamples retain necessary storage. Reversed
  arenas may choose a different valid retained representative; tests require
  equivalent behavior and the same necessary variable count. Existing regression
  expectations remain unchanged. Independent execution/mutants and 200/201/
  geometric/exact-short cases exercise production composition.
- The existing ReadValues stage excludes later alias/storage/motion mutation;
  first-commit fact invalidation and owned proposals are unchanged. Arbitrary
  symbolic local/catch/capture values and common global convergence remain gaps.


### rules244: current normal-result facts replace direct-read copy inference

- Current production RecoveryFlow consumes the shared exact-revision normal binding
  results. Assignment/initializer copy facts no longer require direct SymbolExpr
  RHS or a normalized chain ending at that shape. Explicit unknown results stay
  unknown; a second syntax inference does not authorize a copy.
- Interference still requires equal current source value at a successful commit,
  then all live conflicts, initialization/completion/name/lifetime proofs. Prefix
  results can agree with current storage; postfix old values cannot be guessed as
  the current source. Shared storage does not remove effectful RHS evaluation.
- Hypothetical motion and legacy projections without normal facts retain the old
  direct-read fallback only as a documented precision gap. They do not consume a
  current vector belonging to another projection. Extend this with common trial
  value analysis, never more local producer matches.
- Positive source composition, distinct live values/mixed roots/postfix/catch
  negatives, native declarations, independent execution/mutants and 200/201/
  geometric/reversed/exact-short tests verify semantics and output quality.
  Dead inner writes are not artificially retained for a test; observation makes
  the retained-write copy contract concrete. Overall migration stays incomplete.

- One existing scoped-copy assertion required all original upstream aliases to stay
  absent. Composed affinity legitimately retires an inert condition, removing the
  reference that originally demanded one private copy. Updated checks preserve the
  actually retained TDZ-shadowed value binding and add a mixed-arm counterexample
  retaining both upstream copies. Independent truthy/falsy value identity/error
  comparisons and shadow mutants cover both arena orders; no production restriction
  was added to preserve the old representation.


### rules245: contextual read values consume shared invocation paths

- BindingValues consumes common per-occurrence symbolic facts, independently of
  all-definition invariants; no assignment/branch/catch producer match decides it.
  Successful definition, completed read and immutable root proofs precede source
  scope/name queries. Each invariant/occurrence proposal must pass independently.
- Shared liveness publishes invocation reachability once. Contextual joins ignore
  predecessors with no invocation path; conservative liveness/global stability and
  lexical checks still cover retained syntax. Abrupt catch normal exits exposed this
  missing fact, not a catch-specific admission. Snapshot motion's current path exits
  its own reachability traversal and consumes the shared mask.
- Common BindingProjection interprets actual read occurrence before slot invariant;
  flow, expression analysis, class names and printing consume it. Writes/update
  halves retain storage. Independent cleanup remains the deletion owner.
- Tests cover mixed histories/live undefined/effectful failure, written/mapped/shadow/
  local negatives, independent graph reach/value oracles and output execution/mutants.
  Forced merges can become equivalent after source recovery; test the original and
  recovered programs and require an observed counterexample instead of forcing the
  old snapshot spelling to survive. No production shape restriction was added.
- Unmodeled local/capture/catch grounding, original IR/SSA/full activation/finally,
  trial projection precision and common global convergence remain declared gaps.
### Rules246: initialization proof revision ownership

Initialized-read evidence owns the source projection revision. Every consumer
requires the current analysis revision; first commit transfers or revokes it
through the typed pass preservation contract. These checks prove internal fact
ownership and prevent stale analysis reuse; they do not admit/reject recovery
based on opcode, sample, block, adjacency or graph layout. The unversioned cache
and bare preservation-boolean decision path are retired. Existing initialization,
scope, effect and lifetime obligations remain; no source precision is claimed
from the metadata change. Independent phase/stale/future/no-op/batch/pass-category
and geometric protocol counterexamples complement actual generated-source tests.


### Rules247: mutable-entry reads use common available copies

- ReadValues may replace a completed private read when common gen/kill facts prove
  it equals the current entry cell on every invocation path. Global immutability
  remains a separate proof; a later write no longer rejects an earlier safe read.
- Normal-result copy definitions generate relations; every successful source write
  and unknown destination write kills them. Exception edges bypass failed stores.
  No assignment/update/branch/loop opcode sequence or producer layout is matched.
- Entry-cell adapter evidence, initialization and actual scope/name obligations
  remain independent. Arbitrary local/catch activation is explicitly unmodeled;
  scope membership alone is not a substitute for cell identity across reentry.
- Exact-revision copies live in ProjectionFacts and are declared pass inputs.
  Owned occurrence proposals precede first-commit invalidation. Cleanup owns
  writes/effects/declarations; the printer only consumes the committed plan.
- Independent concrete graph exploration, reverse arena/geometric layouts,
  source/unknown-write semantic counterexamples and generated-source execution
  validate the change. The added test's initial direct-callee assumption missed
  the existing `(0, report)` value-call representation; AST target resolution was
  corrected without changing production output or admission.


### Rules248: private copy chains use semantic dependencies

- Normal copy facts query current source state at successful commit through common
  sparse liveness. Queries are not actual source reads or observable demand roots.
- Transitive generation inherits entry equality through private cells; exposed or
  unmodeled roots stay unknown. Root writes kill, intermediate writes change only
  their own state, and failed RHS paths skip commits. No producer sequence, same
  block, adjacency, copy depth, graph shape or selection-count admission appears.
- Query/result/proposal ownership uses the existing exact projection revision;
  no additional pass round or backward stage is introduced. Names, initialization,
  effects, scope and deletion retain independent owners.
- Independent two-cell graph states, split edges/reversed arenas/geometric chains,
  output execution and semantic mutants validate the change. Wrong sharing must
  join two values that really coexist: when a proved read replacement deletes an
  intermediate cell, tests use the original program for that counterexample and
  actual output for wrong entry replacement/read deletion. Production need not
  retain an unused declaration to make a mutant differ.


### 规则249：控制结构清理消费共同语句观测

旧PlanInertStatements仅重判ExpressionStmt/declaration_values，已退出决策。
新的kStatements基于同一当前flow的效果、成功定义、暂停和builder-owned
完成/progress/ownership汇总。每个非body语句使用同一Inert义务；body仅为
必需语法容器。不存在empty-if、同块、邻接、分支数或producer形状准入。
retained定义保护初始化/绑定生命期；不得由private write effect绕过独立
需求删除。loop可能不终止、finally保守完成为显式分析精度缺口。
独立oracle反向布局和源码反例验证，打印器只消费计划/保留来源边界。
两项历史快照形状断言随合法纯读取消失而更新；保留独立错误TDZ移动及
实际输出更新/返回删除反例，禁止在生产为维持旧断言保留无用控制。


### 规则250：有限正常区域复用共同完成图证据

旧无条件repetition/abrupt-jump保守标记在有共同SCC/normal-exit证据时退出。
normal continuation和repeat point由source语言adapter发布，所有完成边参与
SCC，local jump按目标点与ownership出口匹配；不是break布局、循环body为空、
同块/邻接/PC/producer名单准入。nearest exit索引与差分累计一次完成，不新增
pass整轮/回退阶段或每区域图扫描。return/throw/resume/cleanup由边穷尽汇总，
缺元数据和复杂finally仍保守。普通有限循环与反向/拆边/组合反例共同验证；
保留defs/init/lifetime和effects归属独立。Scope可见性不足以证明local activation
root，本轮未以它扩展复制根准入；该能力缺口继续保留。


### 2026-10-09 rules251: mandatory entry evaluation

Effectful conditions with inert owned regions previously retained mechanical control
syntax. StatementValues now consumes common mandatory entry/residual facts, preserving
the original evaluation and removing only proven inert residual control. It does not
match empty-if, fixed body shape, opcode, block adjacency or producer lists. Adapter
entry provenance states execution/scope/handler ownership once; complete child effects,
definitions, abrupt/suspend/cycle and cleanup obligations stay independent. Required
entry evaluation is not deleted by whole-region inertness. Legacy unsupported branch
program synthesis/fullfinally remains a capability gap, not a new admission pattern.
See status.md and unified-variables.md for implementation and selected evidence.


### 2026-10-09 rules252: original normal values and checked occurrences

Normal-domain recovery consumes ValueKinds from the already checked SSA/result
and operand correspondence. It never selects recovery from opcode names, source
spelling, PC, block adjacency, snapshot producer kinds or selection counts. The
exhaustive typed source operator table proves absence of primitive coercion hooks
and language exceptions; initialization/GetValue, child effects, resource contract
and binding identity remain separate. Original raw effects are not blindly treated
as the normalized source event's effects. Original input absence is conservative,
not a new strict publication wrapper. Canonical tree changes replace correspondence.
Tests permute SSA IDs and expression/statement arenas, introduce copies and split
blocks; unknown-value coercion and removed-conversion execution mutants reject
false elimination. Full reference/phase projection and binding activations stay
open; no new local admission or pass round is introduced.

## Rules253: public property reference phases

Semantic obligations: retain base/key values once; acquire Reference before RHS;
receiver check before key conversion/Get/Set; source result commits only after
successful access; preserve exceptional handler/cleanup and current owner.
The common source adapter publishes these phases for every legal MemberExpr/
MemberTarget, including nested/projected positions. No sample, layout, block,
adjacency or sequence admission is added. Shared consumers see the graph rather
than reconstructing phases. Primitive domain refinements are typed language
facts; original input ranges preserve provenance but do not prove cell identity
or a one-to-one raw effect projection. Old generic children/single-effect path
exits member/target handling. ECMA-2622024 early-key assumption was found invalid
for current source by independent execution and corrected to2025; its initial
RED result is not valid evidence. Full original profile/normalized phase mapping
remains open. See source-property-references.md for prerequisites and tests.


规则255主干迁移：原始operand域按原ExprId索引并不证明当前源码slot的
读取域。该独立旧消费退出决策路径，正常值域由共同成功定义、all-read
活跃事实、分支/循环/异常边及源码正常结果方程产生。原始参数域在已校验
参数对应上进入入口定义；不是新的生产者白名单、同块或初始化邻接条件。
成功写入与抛异常路径分离；无法确定的值及外部cell保持未知，域证明不授权
删除生命期/初始化/效果。当前与试算同入口，外部旧域span被拒绝。独立
小图、布局变换、实际源码执行及错误写回/删初始值/删转换反例见status。
完整原始effect/protocol与local/catch activation仍为实现缺口，未新增局部
模式弥补，也未把这些缺口说成语言不变量。五项主干尚未关闭。


## Rules256: checked source commits and conditional original domains

Obligation: the current successful source write still denotes the original checked
result/contribution, and its operand and execution dependencies retain that proof.
TreeFlow snapshot/edge/stage/catch owners publish correspondence once. Shared
normal analysis invalidates it through current values and all completion edges;
source-plan statement deltas include omitted linked boundaries. Missing boundary
correspondence disables raw path precision and preserves source-value solving;
it is not a graph-size admission condition. Actual SSA IDs
remain static provenance, never dynamic value equality or binding-cell identity.

No sample/producer whitelist, same-block, adjacency, copy count or fixed graph
admission is added. Missing correspondence/environment/activation precision uses
current conservative source semantics. Raw occurrence hints remain provenance;
the old direct hint consumer remains outside decisions. The stricter checked
success domain is a precision source, not authority to remove initialization,
effects or binding lifetime. No new pass order/round or manual cache preservation.
Finite-domain fixtures permute raw IDs, add copies and split blocks; producer and
path edits must invalidate the domain. Existing arena/normal/exception/loop and
independent source execution tests remain in the bounded scope. Full original
protocol/effect mapping, local/catch activation, complete trial deltas and global
convergence are still open; the five backbone deliveries are not closed here.


## Rules257 canonical binding activation boundary

CatchClause now emits InitializeBinding after its handler EnterScope; the former
pre-activation definition order is removed for every handler. Scope lifetimes come
from verified syntax ownership and language allocation/departure events, never
sample names, opcode sequences, adjacency, producer lists or block equality.
ScopeId identifies an allocation site whose visits create fresh units; it does not
prove captured-cell or value equality across visits.

Shared gen/kill replaces crossing canonical enter/normal-leave boundaries in
liveness/demand, reaching definitions, coverage, constants, copies and normal
values. Coverage retains the unavailable boundary source instead of inventing an
all-read proof. The common initialization provider checks allocation-before-init;
its completion result cannot independently authorize a lifetime move. Reversed
physical event order, independent execution-state counterexamples and copy/block
source variants exercise the obligations. No optimizer-local sequence condition
or new global pass round is introduced.

Historical rules164 same-ScopeId capture assumptions are not superseded by this
component: complete current projected activation/capture equivalence is still an
open migration obligation. Abrupt unwind and native for per-iteration environments
also remain explicit model gaps. Do not use this canonical allocation index as a
second same-scope admission rule or expand older local checks around new examples.


## Rules258: canonical abrupt departure and unknown transfer

Obligation: a binding value read still belongs to an active canonical allocation,
and a value does not cross a definite departure/reallocation. Shared typed event
contexts and one lexical forest index prove this on every completion edge. Current
projected owners supply expression contexts; omitted blocks allocate no environment.
No sample, opcode sequence, same-block, adjacency, selection count, physical scope
numbering or jump-layout admission is introduced.

Retired decisions: point-only reset propagation in liveness/demand and reaching
definitions, and initialization dominance certifying reads after canonical departure.
Coverage/constants/copies/normal domains consume the same edge-transfer facts rather
than adding optimizer-specific scope predicates. Unknown cleanup preserves may-demand
and definitions while withholding substitution proofs; it is not silently classified
as ended. Completion/value-only inputs without unit metadata remain valid for their
old demand/order contracts and receive no cell identity certificate.

Independent ancestry forests, adverse storage proposals across break/throw, retained
facts after graph destruction, unknown-transfer counterexamples, copy/block/source
execution and production mutants exercise these obligations. Existing capture/name
safeguards stay in force. Historical same-ScopeId capture assumptions have not been
replaced; static containment is no proof of captured-cell identity across visits.
Declaration narrowing/native-for lifetime deltas and precise finally/closure contexts
remain explicit gaps. All five backbone delivery loops remain open; no new pass round
or paused verification expansion occurs.


## Rules259: projected declaration allocation ownership

Obligation: current source declaration allocation denotes its current lexical unit,
rather than the original binding's wider scope. The shared lexical census publishes
explicit region allocation provenance; current/trial flow consumes it once per
binding. A ProjectedBindingScope no longer defaults to original Symbol.scope lifetime.
Name containment, successful initialization, value transfer and capture exposure stay
independent. Canonical original declarations retain their own proven allocations.

Missing block allocation precision is unmodeled, preserving may-demand while
withholding initialization/substitution proof. Native-loop regions retain their
preexisting completion/value contract explicitly as LegacyLoopAllocation, without
canonical/dynamic cell identity. Placement/confinement/capture guards are unchanged;
this is retained legacy capability, not a new loop/update admission expansion. No position or region-ID cast supplies
an allocation, and no same-block/adjacency/sample/opcode/selection rule is added.
Independent legal-original/adverse-projection examples, positive current-block reads,
outside reads, reverse region/scope numbering, exact/short admission and generated
narrowed-source execution/scaling test the obligation. Original-unit-fallback and
missing-correspondence production mutants fail. Complete native-for per-iteration
copy/capture and finally lifetime deltas remain open; historical capture restrictions
are not replaced. All five backbone deliveries remain open.


## Rules260: actual loop entry declaration ownership

Obligation: declaration/effect ownership in the shared model must describe the
actual native for declaration suffix and its outlined expression prefix. A complete
immutable grammar product, distinct from changed commit actions, supplies that
ownership to current/trial preparation and the final grammar consumer. Retained
declarations and current omission are source grammar facts, not opcode, operation
whitelist, adjacency, same-block, fixed selection count or compiler-layout gates.

Retired paths: treating every prospective initializer root as a loop declaration
allocation; publishing InitializeBinding for a demoted prefix assignment; resolving
prefix reads against the prospective loop source region. Actual enclosing positions
are indexed in the shared lexical traversal and used by the common adapter, including
descendants of transparent blocks. A missing position stays unmodeled. Native-loop
value capability remains explicit and grants no dynamic cell identity. No original
outer-unit fallback is restored for an actual projected declaration.

Independent common-flow checks require the prefix binding to resolve after the loop,
a future native loop binding to be unavailable in the outlined prefix, and prefix
assignment/native initialization definition kinds to stay distinct. Reversed source
region IDs, current/trial omission, no-op grammar products and exact/short scaling
checks accompany actual emitted-source gates. Four production mutants exercise
prospective prefix scope, initialization, binding identity and delta-only facts.
Full environment allocation/copy phases and closure/finally precision remain open;
old capture/confinement prerequisites are unchanged. All five backbone loops remain
open and no paused suite/corpus/resource/agent scope resumes.

Additional cross-pass obligation: deleting a copied slot must not silently relocate
an earlier outlined binding into the final native declaration suffix. Placement
uses the complete staged initializer proposal and the same grammar provider before
any commit. Prefix candidates retain their original declaration/assignment; future
omission cannot reintroduce their loop initializer annotation. The owned proposal
mask is grammar output, not a same-block, operation-sequence or numeric admission.
The initial adapter-only implementation violated this obligation; its generated
source and independent ReferenceError/trace RED are preserved. Corrected source
passes the original behavior reference and deliberate late-prefix-promotion fails.
The old unit requirement to retain a copied slot is replaced by scope-correct
source representation and independent execution, never by weakening the reference.


### Rules261 native initial allocation

Obligation: all actual native header BoundNames are allocated before any RHS,
and declaration completion must follow allocation. The complete grammar provider
owns retained group entries/member identities; the common current/trial adapter
and flow initialization/gen-kill analyses consume them. No same-block, adjacency,
opcode/update whitelist, count threshold or graph-shape admission is added.

An allocation entry is the first retained declarator in the language declaration
evaluation order, not a CFG/arena-neighbor match. Omitted roots cannot allocate;
nonmember names in the same lexical region do not acquire its proof. The preliminary
region-wide native allocation publication failed the peer-binding counterexample
and was replaced by actual binding membership before final validation.

Canonical and native allocations use the common completion-order check. Native
entry now resets incoming values in all shared clients; the original outer
allocation cannot certify a newly declared header binding. Legacy loop scalar
capability still provides no copied-unit/captured-cell certificate. Complete
iteration/capture/finally ownership remains a documented implementation gap.


### Rules262 source loop completion graph

Obligation: source condition/increment are outside body activation; the continuing
arm executes once inside it; normal/continue reaches increment and break/return/
throw leaves through the proper completion route. FlowBuilder consumes the same
immutable completion program as printing. Current/trial/bootstrap/refinement use
that input, and common scopes/dominance/definitions/effects consume actual phases.
The raw body-scope graph no longer decides phase placement on modeled loops.

Range bounds and owned transfer-target checks validate the existing typed program,
not an additional recovery admission. No operation whitelist, same-block,
adjacency, selection count, register/PC or sample condition is added. The old
grammar expressibility/bound/labeled-block gaps remain unchanged and documented
as producer capability gaps. Phase events alone grant no copied-cell identity.
Captures, precise finally and iteration copy transport remain mainline work; all
five backbone loops stay open. Model mutations reject scope misplacement, skipped
increment, duplicated continuing arms and update execution in both phases.

The final representation also publishes typed required grammar positions, separate
from effects. Inert elision consumes the shared role for all mandatory statement
slots; its old callable-root exception is removed. This does not impose a new
block-layout admission: the actual source grammar requires the position even
when no computation remains. Required slots carry no fabricated effect that
would retain their ancestors. The initial phase-only graph omitted the empty
body yet printing emitted its moved predicate; existing source range checks
rejected the conflict. No range/reference assertions were weakened.

### Rules263 native copied scalar inputs

Obligation: the first condition observes copied entry values; normal/continue
copies the previous iteration values before increment; abrupt exit skips next
copy. Actual BoundNames and the already shared source completion program supply
membership and routes. All old inputs are retained before scalar definitions;
common liveness/demand/value/type consumers use the explicit captured occurrence.
The old current-binding-at-commit assumption is not used for these implicit copies.

No source name, sample, opcode sequence, same-block, adjacency, fixed shape/count,
region-peer membership or register layout admission is added. Owned member/phase
and input bounds validate semantic adapters. Existing grammar coverage restrictions
remain producer gaps. Current/trial share the producer through the same flow fact
and projection revision. A captured earlier value cannot be turned into a current
mutable-root alias without the common effect/write proof; precision remains
conservative rather than adding a local safe-shape branch.

Value transport is not dynamic cell identity. Native bindings still have the
explicit completion-only iteration capability; actual fresh units, reset-aware
initialization and captured-cell proofs must be delivered together next. All five
backbone loops stay OPEN. Component counterexamples/mutants do not substitute for
original IR correspondence, full lifetime trials, convergence or final acceptance.


### 2026-10-10: rules264, unit resets and completion leave local dominance

Obligation: a reachable read or proposed storage action needs successful
initialization in its CURRENT unit, through every completion path. One static
lexical declaration dominating a read does not prove this after reentry/reset.
The old FlowInitializations::Completed dominance-plus-local-scope decision is
removed. The common reset-aware must solver owns this fact; retained declaration
anchors own source placement only. Storage candidates explicitly request common
facts for their representatives instead of inferring completion independently.

Actual native first/repeat programs consume BoundNames, captured old inputs and
source phase ownership. Typed replacement/normal-exit events and the shared
native forest define resets and ancestry. Unknown contexts retain may demand
and definitions; they do not masquerade as unit exits. Conservative cleanup
only guarantees the function-body ancestry, with nested units unknown. Implicit
scalar epochs are not captured-cell equality or VM heap-allocation proofs.

The dominating-gen/no-unit-kill certificate is a sufficient theorem for the SAME
must equations. Uncertified states use their full solver. Heavy paths, offline
Fenwick queries and straight basic-block contraction control analysis costs;
none admits source based on adjacency, same-block placement, sample identity,
operation lists, fixed selection counts or compiler graph shapes. No resource
budget increase or per-binding whole-graph walk is introduced.

Remaining gaps: source loop programs not represented by legacy LoopSyntax retain
CompletionOnly precision. Native source entry/movement corridors are partially
unknown; complex cleanup, captured units, complete trial deltas and IR/SSA
correspondence are not closed. Nested native model tests supply an outer phase
program explicitly, rather than claiming syntax-planner recovery. Eight production
mutants distinguish missing replacement/init, old dominance, ignored unit cuts,
unknown transport, cleanup descendants, lost native parent and false native exit.
Independent oracle and bounded source/record evidence are recorded in status.md.
All five mainline deliverables remain OPEN; other optimizations remain paused.

### Rules265 declaration trial authority

Retired: independently supplied replacement/transport arrays in expression input;
optional initializer/omission fallbacks in grammar; BuildProjectedFlow borrowing
current initializer annotations or declaration sites implicitly; native old
declaration retirement deferred to final grammar. Apply now takes all semantic
plan facets from the one candidate. No mixed bootstrap/current initialization
proof survives the declaration trial.

Obligations: first successful assignment must dominate retained references and
remain in a valid lexical extent; the actual proposed graph must initialize each
ordinary moved read in its current unit; source lookup must resolve moved bindings
and preserve existing resolved references/free names. The common flow, gen/kill
and source-name analyses own these obligations. Initial placement anchors,
captured-cell legacy admission and grammar suffix representation limitations
remain explicitly transitional, not newly expanded shape patterns. Unknown
ordinary-unit initialization retains the entire original batch. Validating a
subset requires its own common trial, not a selection-count or block-layout rule.

Snapshot commit retirement and component retention still need complete candidate
representation; this component does not certify every motion proposal or all
ordinary/catch/reentry units. All five backbone deliveries remain OPEN.

The 800-pair frozen source failure was typed resource exhaustion, not a new
semantic rejection. A pass-boundary RetainFacts policy consumes RequiredFacts
dependency closure and destroys unconsumed derived owners before admission
release. No size threshold, sample dispatch, budget increase or weakened proof
was introduced. The common bootstrap pair remains available; an evicted derived
fact can be recomputed at the same revision. Dependency-driven fixed-point
convergence remains a separate OPEN delivery.


### Rules266: full snapshot transaction and common restoration closure

ForwardSnapshots no longer checks names against a partial replacement/transport/
omission trial then separately retires declarations during commit. Complete owned
candidate facets now feed the same producer and Publish transfers those exact
facets. The old invalid/blocked selector loop is replaced by PlanSnapshotRetention
and indexed SourceNameRetirement, including restored shadows and nested transport
component dependencies. Actual selected names are verified on the final full
transaction; a failed invariant is typed, never a second shape-based admission.

Read coverage, discarded result, bidirectional observation count, successful
private PutValue and exceptional route identity retain their documented semantic
obligations. Existing captured-environment/resource census remains transitional
and is not expanded. New namespace-graph tests separate restoration from motion
eligibility; source tests cover combined behavior. No sample/layout, opcode list,
same-block, adjacency, or fixed selection-count branch was introduced. Raw IR,
ordinary units, other candidate consumers and convergence remain mainline work.


### Rules267: original inline range proof validity

Inline original ranges now use actual source evaluation entry and normal completion
plus shared operand/completion dependencies. Live-result and correspondence checks
state ownership/availability obligations; they do not require a source temporary,
same block, adjacency, producer list or fixed graph layout. No raw opcode variant
is interpreted again, and raw effect flags do not bypass current language effects.
Changed projections invalidate through the common graph, including deleted intrinsic
events. Source arenas are re-verified after permutation, not merely relabelled on
stale annotations. Missing intervals retain conservative current domains.

Three production mutants disable inline consumption, its path dependency or
missing-expression-boundary fallback and fail
the semantic checks. Independent source execution covers unchanged normal results
and altered comparison behavior. The full phase/exception correspondence, ordinary
units, remaining trials and global pass convergence remain OPEN mainline work.


### Rules268: catch payloads and observable scoped state

Catch correspondence comes from the verified TreeFlow, not a matched opcode
sequence or handler layout. Entry/normal completion owns an explicit thrown value;
implicit failure cannot borrow that operation's normal value. Shared joins,
scoped unit transfers and required evaluation invalidation prove current domains.
Original catch ownership and subset checks preserve validity; there is no extra
same-block, adjacency, sample/name or fixed graph-size admission. Write
observability stays independent. Initialization refinement precedes its liveness/
domain consumers and cannot mutate the recovery plan. Full raw phase/action and
closure/finally precision remain implementation gaps, not language restrictions.


### Rules269: effects and write observability are independent facts

The original exhaustive source semantic table owns typed normal/before-throw
effects; no second visitor or production opcode pattern decides mutation. The
normal-value solver consumes UserCode on the actual completion edge, alongside
existing successful definitions and unit transfers. Required allocation, guards
and declarative writes are not callback evidence. Their retention, completion,
identity and scope obligations remain independent. Unknown/unmodeled paths stay
conservative; no sample/name, same-block, adjacency, fixed graph or size admission
was added. Raw phase/protocol correspondence remains an implementation gap.


### Rules270: copy roots follow common unit transfer

Obligation: a completed private read may use a lexical root only while its saved
value equals that root's *current dynamic unit* and value on every reaching path.
The root and carrier have independent lifetimes. Root writes and completion-
specific external effects invalidate equality; unit departure/reallocation or
unknown cleanup invalidates identity. These facts are consumed once per sparse
dependency edge, including successful generation; names/initialization remain
independent common proofs at the consumer.

Retired: available-copy roots restricted to `stable_entry`, and dependency
records containing only a killed SymbolId. The new record references the typed
flow edge, preserving completion and shared lifetime facts. No local/catch opcode
pattern, same-block, adjacency, fixed selection count or sample dispatch exists.
Private carriers inherit roots; unknown private immutable roots and missing unit
contexts are explicit analysis gaps. They are not patched with new source shapes.

Evidence: 40 targeted adverse cases, 16,000 independent finite graphs, 96 emitted
source functions/5,184 executions, four execution mutants and four production
mutants, plus geometric block variants and exact/short budgets. Source references
are outside engine input. Safe local/catch reads print direct identifiers; exited
and repeatedly allocated units retain their earlier snapshots. Complete raw
identity/captured-unit/trial/pass/acceptance closures are still open.

Rules270 retained conservative obligation: a callback can invalidate a root only
if it may access/mutate that cell. The current common exposure fact overapproximates
ordinary locals because observable-write ownership and external cell access are
not yet separate facts. Shared cell access/capture analysis must replace this
proxy for value/copy/trial clients together. Do not expand callback exceptions in
individual passes or mistake the proxy for a language rule.

### Rules271: retire write-exposure callback proxy through common access

Obligation: actual user code can invalidate a current value/copy only if it can
reach and change the binding. Observable source writes do not prove that access.
SourceCells now owns the typed access and creation-capture census, shared by
current/trial flows. Missing class/control knowledge is an explicit capability
gap; it does not become a shape admission or closed-cell assertion. Storage roots
join canonical member reachability, without granting immutable scalar identity.

Copy/type consumers no longer independently use private/observable exposure or
stable-entry eligibility as external mutation proof. The latter remains a separate
raw-entry domain certificate. Source recovery removes duplicated class/function
capture scans and consumes the common index. The old proxy exists only for legacy
manual graph clients with no explicit access fact; all source adapters publish one.
No callback opcode sequence, same-block/adjacency/count/name/sample rule is added.

Evidence: closed-local callback now prints a direct return; mutating closure,
failed write, exited catch and repeated ordinary/catch units retain snapshots.
Independent executions and production proxy/capture/owner mutants detect errors.
Tree/prepared bodies remain immutable; plan changes do not mutate canonical facts.
Captured-unit reconstruction, full original correspondence/trials/convergence and
milestone acceptance remain open. Frozen final31 build0/fixedABC0/exact63 tests0
passed with12 code/test hashes, selection and input unchanged; ten complete
module sources are byte-identical to270. This replaces the callback proxy in
source decision paths; it does not retire independent write/entry/unit proofs.

### Rules272: retire consumer lifetime lists without weakening identity

Obligation: the common current graph must identify a modeled binding unit before
copy/type clients track it. BindingUnit supplies this capability; TransferBinding
owns allocation/reentry/exit identity and treats missing scope/loop indexes as
Unmodeled. Copy/type Scope/Loop variant lists leave the actual decision path.
No native-for, same-block, adjacency, name, sequence or sample admission is added.

Current cell capability, raw parameter entry domains and all-definition invariants
are separate proofs. Parameter generation checks its own certificate and removes
uncertified raw dependencies. Mapped entry reads may be available before callbacks
or after a final write; later externally mutable reads remain invalidated. Tests
separate occurrence substitution, independent carrier deletion and invariant
publication. Closed loops drop inert numeric operations; captured mutation retains
conversion and exception effects. Graph/source variants, adversarial executions
and three production regressions are caught. Frozen31 build0 (198.13s), fixed fresh ABC0
(3.77s); first full63 run62/63 (1018.77s), then the affected recovery_flow_test rebuilt
and passed1/1 (22.58s) after supplying its known-scope fixture indexes. Production and
the original8 frozen hashes stayed unchanged; the final9 hashes/input/selection are
verified. Consolidated current names63/no duplicates/all pass; first failure records
remain and no single full-run exit0 is claimed.
Full raw/unit/trial/convergence/acceptance closures are still open.

### Rules273: execution edits are adapter facts

Retired the normal-kind solver's independent replacement/transport/binding and
statement-plan field masks. The source adapter now publishes typed completion
provenance at the actual source execution boundary; the existing dependency graph
propagates loss of raw certificates. A removed non-result operation keeps a linked
changed boundary. Replacement destinations, source-only declarations and native
loop phases use the same provenance channel. No operation names, sample names,
same-block, adjacency or graph-shape admission were introduced.

Preserved is conditional provenance, not authorization to remove effects or merge
cells. Changed and Unmodeled withdraw raw range precision but still solve source
language domains. Explicit legacy forwarding/declaration facets remain an adapter
migration gap. Raw operation anchors can denote operands, so source effects must
continue to come from the language model until full phase correspondence is proved.
Regression: with canonical value equations and a candidate's changed execution
graph, old consumer-side masks could resurrect a deleted non-result action's raw
path certificate. Both current and trial now consume the graph's provenance.

### Rules274: numeric actions consume captured values

Retired the normal-kind kUpdate fallback for actions with a modeled captured
input. The existing pre-conversion read now feeds both the normal result and
success-only definition through a typed numeric dependency. This is an abstract
semantic transfer, not recognition of a loop/update instruction sequence. No
recovery pass adds a new conditional admission path.

Captured input is distinct from current-cell value and from value equality.
Copy/constants consumers keep their separate identity obligations; merely adding
an input cannot make an update a copy. A before-throw callback's writes survive
failure; successful update writes depend on the earlier captured input. Unknown
input includes BigInt, and no finite/result range is transferred to the store.
Effects remain conservative and independently owned. Full raw action/phase
correspondence is still a separate implementation gap.

### Rules275: initialization consumes common unit presence

Retire initializer-local capability/presence inference and the certificate
producer's Unmodeled-tag-only test. Both use RecoveryFlow's unit owner.
Straight-line gen/kill compression previously admitted initialization with
missing ordinary scope metadata while a split path used the conservative edge
transfer. The common query makes the semantic obligation layout independent:
a successful definition initializes its current unit, not an unproved later
unit. Unknown presence withdraws completion precision; it is not a source
rejection or evidence of a definite cell exit. No new layout admission is added.

### Rules276: stable analysis publication within a pass

Expression, flow and initialization reads are published only as one completed
RecoveryProjection. Retire the provisional-expression cache and its replacement
by a later flow query at the same revision. Inert-operand candidate enumeration
now takes both const views before traversal; node order cannot determine when
its input facts are refined. This is an analysis ownership contract, not an
expression-shape admission. Shared bootstrap, semantic eligibility and candidate
proofs are unchanged; no new pass retry or fixed round count is introduced.

### Rules277: dependency ownership replaces call-site cleanup

Retire EnsureDemandCleanup and the executor's hand-written three-pass cleanup
sequence. Pass/barrier prerequisites are now resolved by RecoverySchedule from
its phase and revision-owned checkpoints. Stage checks constrain engine state,
not bytecode/source layouts. No sample, operation sequence, same-block or arena
condition is added. No pass consumes a partly committed proposal; each prerequisite
finishes before the consumer begins. The existing transformation phases remain,
and full opportunity convergence is still a separate open delivery.


### Joint projection precision obligations

Completion guards express whether a value, initialization or invalidation can
actually contribute; they do not require producers to share a block or an arena
layout. Original-proof intersection is a lattice operation, not a type whitelist
or opcode sequence match. Owner/count checks prevent cross-projection borrowing
of edge-indexed equations. They are representation ownership checks, not source
recovery admission. Unknown unit/raw/cleanup capability stays conservative.
The preliminary initialization solve, early edge pruning and conservative-graph
raw invalidation decision paths are replaced by shared indexed dependencies.
Reversed arenas, original/source-only inputs, changed/unchanged catch paths,
changed commit provenance with unchanged values, and geometric size cases test
those obligations; production mutations exercise failure to enforce them.


Sparse value-state migration: the single-predecessor/context checks only choose
an analysis representation. Noncompressible edges keep the same general transfer
equations; they are never grounds to refuse decompilation or propagation. Every
query retains its executable completion guard. Binding writes, allocation and
exposure come from the common flow/CellAccess adapter. No self-copy, sample,
source-only, same-block or fixed-count admission was added. Full per-event value
equations remain the independent oracle, including arbitrary graph layouts.


Rules281 original-result correspondence: retire RecoveryFlow's assumption that
an operation's source expression anchor denotes its result. The operand verifier
now publishes a separate result_expression at the value-equivalence proof site.
Combined truth/control sites retain coverage without lending their Boolean domain
to a selected object/value. Recovery consumes this typed identity and adds no
logical-operator, opcode-list, same-block, adjacency or graph-shape admission.
Decoded profile and reversed-arena tests cover the false certificate; independent
source execution retains discarded coercion and its exceptions/callbacks. Full
raw phase/action/effect correspondence is still an explicit mainline gap.


Rules282 retires the stored-result shortcut around rules281's value identity.
Inline results and source commits consume FindOriginalResult; live original
operation/result and checked source input must describe the same value. Missing
identity loses only the raw cap, preserving source Number proofs. These are
value-provenance obligations owned by the original adapter, not block/sequence/
name admissions. Missing, retired and different-value/input certificates are
covered by general successful-result and candidate tests. Raw effects and full
exception/region correspondence remain OPEN.


Rules283 adds an explicit intrinsic-action relation at existing verified operand
sites. This is distinct from source coverage and result identity. Recovery
consumes the typed bounds without dispatching on opcode, layout or producer
count. The evaluation-phase restriction proves that raw effects cannot erase
separately modeled lexical reads, reference preparation or successful commits;
it is a semantic phase obligation, not a same-block admission. Common provenance
withdraws the bound when candidate operands or execution context change.
Combined/composite actions without a certificate retain source effects. Their
full action/exception mapping remains an implementation gap in mainline #1.


Rules284 publishes composite unary save/action identity in the existing semantic
operand verifier. The source sequence checks already prove the native lowering;
recovery does not repeat them. Save definitions have one owned expression slot,
as already established by checked tree ownership. This is a representation
ownership obligation, not a producer-count recovery admission. Candidate
operand edits and missing captured-input identity withdraw the bound through
common provenance. Read initialization and successful stores remain separate.
Decoded register/copy/block variations test the relation, while stale-action
and wrong-phase production mutants exercise the semantic obligations.


Rules285 adds explicit captured action inputs to the common flow/value model.
The read point and binding are semantic operands published once by the source
adapter; no pass looks for an opcode sequence, producer list, same block,
adjacency or a sample name. Ownership/range validation checks that an input ID
belongs to this graph/action, never that the graph has a compiler layout.
Captured inputs wake their effect equations directly and use the shared sparse
query index. Read initialization and successful-definition retention have
separate facts; a no-callback/no-throw computation does not discharge either.
The existing fallback path that returned an inert definition event without
consuming its FlowWriteEffect exits the retention decision path. Missing input
precision retains conservative effects; it does not select a new pattern.
Reverse arenas, register/copy/block variations, loop widening with unchanged
result kinds, source-only/candidate projections, independent generated execution
and production mutations exercise these obligations. Full original phase and
region correspondence remains an explicit implementation gap.

Rules286 projects raw Before/Commit/Catch identities through the verified
operation/result/catch relations. WorkBlockId names an imported semantic phase,
never a source same-block requirement. Native action endpoints are supplied by
the sole grammar/effect adapter after operand evaluation, with reference and
successful write phases separate. Inline and stored result consumers share the
same current correspondence query; a raw ValueId lookup cannot revive a missing
Commit certificate. Pending-exception precision consumes the mapped Catch entry.
Phased action effects need their own Before relation, independently of coverage
and result identity. These obligations concern value/completion identity, not
layout or a sample's instruction sequence. Missing relations preserve current
source facts and conservative effects. Pause/resumption effects remain external
mutation obligations; no ordinary-action cap is applied to them. Register/copy/
block/arena variants, independent execution, source-only action endpoints and
production bypass mutations exercise the new paths. Full raw control/protocol/
exception-region correspondence remains OPEN, as do mainlines #2/#4/#5.

规则288补充：原始决策边的控制操作身份由既有控制验证产生，输入发生
关系由操作数验证产生；共同构图器发布当前入口/normal，不由优化器
从同块、邻接、producer列表或固定操作序列重新推断。Phi贡献与按边
保存的raw域共用此发生关系；缺失当前对应撤销raw证据，不删除源码
定义、初始化或效果。无条件边仍由共同定义放置和完成/证明失效分析
处理，不添加图形状准入。新索引为节点/边/操作/表达式上的有界扫描，
不存在按绑定遍历原图或200阈值分支。

该对应只证明当前输入发生关系存在；路径、发生次数和异常/效果顺序
仍由各自共同分析证明。共享normal后继不代表独立的raw阶段，折叠
内部测试仍无物理动作/Boolean结果身份；原始控制路径及protocol/
suspension内部对应是明确缺口，不能据此关闭原始IR/SSA主干。
布局变换、候选条件修改、缺失/过期对应、独立源码执行、小图对照、
200/201/400/800与三个生产绕过变异的实际证据见status。


规则289补充：truth/nullish边的取舍由共同值域及单调完成求解负责。
源码If、条件/逻辑表达式已有的typed语义事件定义Taken/NotTaken含义；
优化器不从同块、邻接、固定操作数列表或producer形状重新推断。
声明的undefined是定义；复制只运输值；数值转换及成功写回各自建模。
truth域扩大即使类型不变也重排依赖，候选重建而不复用旧可执行边。
联合求解结束后才压缩边，后续共同分析使用这份完成图；原先只在
最终阶段删异常边、丢弃求解控制边的路径退出。raw选择与源码求解
共用同一四域分区，撤销重复的本地枚举/裸bit定义。

这是共同控制事实的实际消费，不是完整raw阶段对应。共享normal
仍不能证明折叠内部阶段次数；raw全部路径及protocol/suspension对应
仍是能力缺口。不得将本次交付等同于第1项或统一变量里程碑关闭。


冻结终验发现共同图排除短路RHS后，操作数消除仍不消费该事实，导致
源码保留机械临时变量。修复从canonical逻辑值方程读取共同truth域，
使用与求解器相同的运算域契约；不匹配literal/comma/sample形状。
源码恢复保留左侧全部求值及值，只撤销证明不会执行的RHS。
打印器原有仅Sequence恢复遗漏操作数origin的分支改为通用owned-child
映射；只运输提交计划的范围，不进行控制、效果或名字语义决策。
既有表示质量和origin断言保持，失败及复验事实单独保留。


规则290补充：原始纯条件函数及条件可达值域在已验证SSA选择适配器发布。
既有两条恢复路径共用typed组件，不新增opcode序列、邻接、同块、名单、
固定图形或选取数量准入。保留原有结构快速路径的前提，不扩展其形状匹配；
它们产生的语义事实进入共同模型后，优化器只消费。

phi/edge-save的义务是当前输入身份、值域和原始入边可达；共同查询使用
当前captured input与已证明路径域。次数、正常完成、效果与异常仍独立
证明，不能把路径非空或共享normal误当作这些义务。Boolean组件不借给
native结果；打印器没有增加语义判断。TreeOperands重复逻辑节点适配及
TreeFlow重复truth/branch标注退出，source origin按捕获发生运输。

decoded CFG独立对照、arena/复制/拆块、候选、缺失/变动事实及四个绕过
变异已验证。删除控制依赖的变异未被既有用例发现，单独记录测试覆盖
缺口；不能用于宣布整体收敛或原始IR/SSA主干完成。冻结23份代码/测试、
原32目标/65项终验通过，输入/selection/文件hash相同；200/201/400/800及
arena反排、精确/少一预算断言通过。固定ABC源码与规则289相同。


规则298：普通语句动作与return/throw共用完成边界；conditional输入通过既有
typed predicate/Boolean事实保留极性。物理动作、控制关系和值结果身份保持分离。
候选省略语句时原始Before/Commit撤回；未知数值输入不能借Boolean专用truth证明。
未增加样本、同块、邻接或固定图形准入。decision_prefix的测试拼写要求?:退出，
合法??由同一独立行为对照验收；没有放宽生产语义条件。R7其余组合动作仍开放。


规则299：module读取+guard复用已验证组合合同，未新增指令序列、同块或邻接条件。
源GetValue入口、整组成功、内部VM阶段分别表达；原始结果的有效性不能借内部
raw load Commit。当前原生绑定引用由共同事件重建，缺证书即撤回对应；没有把
结果、效果、控制混为一种origin锚点。原模块单独result_expression回退退出。
raw member无抛出效果不作为整个源码GetValue的上界，TDZ仍由共同初始化证明。
原有ModuleGuards适配器的布局覆盖边界不在此扩大，也不宣称其它property/lexical
组合已接完。语义端点身份核对是证书完整性，不是源代码图形状准入。

规则300：共同模型按原生aggregate的分配、逐值求值、成功own定义产生事实；
PropertyId来自独立TreeFlow检查过的定义所有权，不能从opcode邻接或RHS锚点猜测。
候选移除aggregate时撤回属性相位；没有增加同块、操作序列或固定形状条件。
ObjectExpr无用户callback的事实只适用于该typed AST已限定的fresh静态数据属性；
子表达式效果仍独立，不能外推至任意成员写入、computed key或proxy。非空/缓冲
原始分配尚未接完，保持R5开放，不能用当前源码动作表宣称完整原始对应。

规则301：完成边界由原始语义适配器发布，不从表达式邻接猜测。分配的fresh
identity与整个投射结果分离；缓冲物化只在已明确排除资源失败的合同下借用这个
出生点，旧合同无证即撤回。已有Literal/TreeFlow的无提前观察义务未删除或扩展。
ArrayArguments的私有参数载体属于typed源码形式：按既有打印语义展开有序实参，
不为被消去的数组伪造物理动作；所有子项效果仍独立。没有添加opcode序列、同块、
固定shape或样本分支。合成测试owner碰撞在测试身份构造处修正，生产身份校验保留。

规则302：函数/类创建动作直接来自已验证typed IR/AST对应，不添加操作序列或
布局准入。class的用户回调效果未删；创建省略时阶段、结果、效果和捕获观察
一起从共同图撤回。快照修复来自V7CurrentSlots打印语义的条件执行：零实参时
槽表达式不执行，不能把必执行计算移入其中。共同图表达条件和绕过边，由已有
移动/需求/候选分析判定；没有给快照、初始化或合并函数添加专用禁止条件。

规则303：模块读写共用SourceCells发布的ModuleSymbol单元身份。旧读取路径以
局部SymbolId相等充当外部身份的判断退出；写入路径不再仅凭原写入位置及相同RHS
借用物理动作。错误重定向到另一外部单元时撤回阶段和物理异常路线，值定义事实
独立保留。没有同块、邻接、指令序列或样本判断；单元相等不等于写权限或变换许可。

规则304：原生this/self/realm/Symbol/snapshot的动作边界由typed操作与AST意义核对
一次产生，消费既有共同投射、相位、效果和provenance。没有新增pass准入条件或
布局限制；复制链和异常回调组合使用同一表示。删除标记触发独立清单反例，替换
候选撤证、图复用恢复。宿主身份与执行稳定性不由动作标记代替。RestArguments
仍需独立入口定义对应，禁止把源码SymbolExpr读取时刻当数组创建时刻；它仍在
本轮R4贯通清单，不能改称后续精度以关闭包B。

规则305：R4 rest调用入口值通过共同定义与虚拟相位连接，原来的Commit→后续读取
回退退出这条路径。源码签名创建、定义成功、GetValue分别建模；raw first-rest-arg
标量不为数组初始化提供值域。没有新增pass的局部准入条件。ProveRestOwnership
保留反向CFG动态次数、前驱效果、原始槽写入和SSA引用义务；删除normal-only限制，
同一算法处理异常Before/Commit图。原规则67所记“异常rest仍受接口限制”已由此
替代；legacy/构造器专用模板的历史边界未据此宣布全部关闭。五种布局的30份异常
方法完整输出并独立执行；normal/phased循环反例、缺入口证书、错误Commit和两个
生产变异分别验证对应义务。R4本表列出的边界证据齐备，B其余合同仍需整包验收。


规则306：R7已初始化词法guard不再要求输入直接由ValueLexicalLoad定义；CellEvaluation
与源码alias共同消费已有SSA copy/phi SCC身份索引，初始化证明仍独立负责排除Hole。
已捕获的canonical值不等于guard位置的当前绑定值。共同投射使用动态单元引用证明；
FlowGuardPhase为虚拟相位，不能将原始Before/Commit借给load或后续表达式。
异常排除依赖输入值与完成provenance；联合求解器沿稀疏依赖撤回catch值域，不新增
局部pass、same-block、邻接或复制次数准入。复制+拆块+寄存器变换的phased输入实际
恢复源码并执行；缺证、错值、错单元、删除读取以及离开throw路径的输入变化均验证
撤证。无值跳转和receiver/protocol保留边界仍属B，未把子证明当成主干交付关闭。


交付包B消费者补证（生产仍为规则306）：ValueJump没有原生动作和结果，不应为了填满
phase表增加跳转匹配器。TreeFlow已验证的结构化路径、OriginalPhi/OriginalSaved的
incoming身份与联合provenance证明共同承担义务。新增反例分别验证：无控制owner的
跳转仍保留有效合流值域；替换上游条件后撤回该值域；缺少边归属表不借用原始证明。
normal/phased真实解码的复制、拆块、arena重排源码验证jump未被映射到物理动作。
将“没有控制owner”强行改成拒绝的生产变异被新测试发现。

async/direct-yield/finally闭包的真实构造树还验证缺动作证书、source-only及输入候选
共享同一效果、移动和死定义消费者，普通动作效果上界不能压掉暂停/恢复的外部观察。
receiver guard保持无独立原生动作，super本身的源码效果仍必需；既有协议所有权不由
共同模型擅自推导。构造源码整体验收、yield*和async-generator等仍在R10明确余项。
这些是现有共同算法的消费者验收，未新增生产准入条件或额外优化pass。


2026-11-12：`ReferenceArguments` 的固定两次传播已由共同使用森林替代。
字段→分配→原始 phi→外层字段/调用的任意祖先关系通过唯一使用、alias 身份
和缓存解析发现；字面量清单顺序不影响结果。独占使用与 cycle 拒绝是候选
归属边界，不是对象构造已完成的证明。`ObjectConsumer` 的 OpId-only 接口、
statements-form 构造到 phi 的事件证明，以及条件子域与外层 literal arm 的
组合仍是明确实现缺口；本次没有删除对应覆盖、执行次数、effect/catch 检查。


2026-11-12：对象消费者已从 OpId-only 扩展为真实操作或原始 phi 边。共同
单入口/单后继路径索引替代选择消费者的同块限制，字段到 phi 出口的纯跳转
拆分不再改变可恢复性。逆向与前向区间证明覆盖构造的分配/字段/条件 RHS
及尾部效果，独占观察与正常完成次数约束保留。构造之后多一个可观察读取、
字段前或出口前多一个外来效果，均不能借新边界被隐藏。normal 外层条件臂
发现与内层构造证明的依赖闭合仍未解决，未据此宣称任意条件对象均完整。

2026-11-13：新增 `SelectionArmCoverage` 内部整臂事件 census，尚未接入恢复
发布路径。已验证 native use/field/selection 归属形成的森林与支配区间计数
比较，区分“分配到原始 phi 的构造区间”和“整个条件臂”。分配前外来效果
不能被前者的成功掩盖；复制、寄存器偏移和纯跳转拆块不改变覆盖结果。
索引采用一次 parent-first 排序、逆序聚合与 O(1) 查询，不以嵌套层数反复
扫全函数。单入口、normal-only 是当前索引接口边界；出口、控制、effect、
catch 与动态候选依赖闭合仍须另证。本次没有扩大生产选择准入或完整记录数。

2026-11-13：联合选择允许在内层构造的真实求值域独立发布，原始 phi/keep/predicate
身份不变。非保存值要求原定义支配 keep phi 定义，并且 keep 所属完整选择已闭合；
这些证明作用域和完整取值，不以块邻接、固定寄存器或某条 opcode 序列为准入。
仅到达部分外层 phi 的第一个 predicate 不能替代完整域证明，partialKeep 缩减例
和 big.abc 的三个回退记录验证该边界。保存值仍保留显式 storage 与 guarded uses。

既有 continuation 采用 DSU 分组，prefix/字面量入口与原字段次序采用 Kahn 排序；
后面字段的 prefix 依赖先于入口尝试，普通字段不合并成不可分组，期间的调用参数
仍可独立证明。不增加按嵌套层数的重跑或固定模式分支。独立 prefix 通过
Euler/Fenwick 记录实际 Domain 的发布，LogicalValue/forwarded 标记不是证据。
调用域对 prefix 的独占证明和独立证明复用分开记录，校验器重建完整有序清单，
并要求被复用者有实际局部覆盖。构造就绪、控制/出口、效果/异常顺序和最终覆盖
义务均保留；当前 normal-flow/单原始出口及 primitive 重物化缺口仍是实现边界。

2026-11-13：循环末尾 optional-call 现在通过原始语句执行图建模共同
continue/break 完成，而非识别两个相邻 if 或删除 continue。原目标、label、
形成引用、receiver、效果/异常顺序和写入身份保留；支配树 Euler 区间对整个
后继集合证明单入口，存在外来入口的共享尾部不能被删除。透明拆块、任意
条件数量和反向 arena 无需新分支。声明、绑定作用域出入口及 handler/finalizer
仍是明确表示边界；无 handler 跨越证明时不恢复。已发布的语句程序拥有其完整
continuation，loop-header/update/readability 不得独立挪动其中片段。
异步 O0 的 callee snapshot 在更早阶段仍可能缺证，不以本次打印成功替代它。

2026-11-13：异常图区分 ambient return/jump cleanup 与到最近 catch 的 throw
cleanup。protected body 的本地 catch 先于本层或外层 finally；catch 自身抛错和
无 catch 的 try 仍保留 cleanup。所有 native exception ports 共享该映射。
异常暂存验证原有 catch 身份、dominance、private snapshot、写入唯一性、执行
次数和“不跨实际 cleanup”义务未删减。此为完成语义建模，不按样本或形状放行。

2026-11-13：静态类元素输出不再因 field-definition 与普通语句并存而整体拒绝。
在既有 class-inner/无局部绑定证明下，按 AST 词法序列输出原生字段和静态块；
透明拆块、反向 arena 和字段数量不改变结果。保留 own-definition/assignment
差异，控制、handler 和 labelled completion 区域不被提升或猜测展开；这些区域
内的字段仍是明确的原生输出表示缺口，不声称 VM 禁止该行为。未添加样本、PC、
寄存器、opcode 模式或调用白名单。缺失 class-inner proof 的旧门禁仍单独存在。

2026-11-13：phased prefix 的归属闭包推迟到子选择证明完成后检查；只有实际
PhaseSelectionOperand 的 prefix/condition-prefix/test/arm 才提供归属。用已验证
选择树区间及排序 occurrence 索引查询后代域，替代每个祖先扫描嵌套子树；保留
earlier outer operand、sibling、外部 phi 和 escaped use 拒绝。没有去掉 catch、
local-stage、effect-order 或执行次数证明，没有依据诊断字符串或样本放行。

### 2026-11-13: predicate selection interval composition

Replaced the saved-selection-only prefix gate with certified predicate ownership.
Memoized intervals alternate real owned events and child dependencies instead of
requiring all predicate events in one header segment. Catch, local-stage, join,
edge-copy and external-use obligations remain. Unsealed O0 transport/multiple-use
and independent sibling predicates remain upstream implementation gaps; no
compiler-layout workaround was added to the composer.

### 2026-11-13: selection member Reference observation

A selected value used by a property's base and its matching explicit receiver no
longer requires a later predicate occurrence. The common actual-callee/receiver
identity proof establishes one native Reference observation. Extra observations
remain visible, and existing selection truth, effect/exception ordering and
ownership checks still apply. This is not a particular optional-call sequence.
Compiler default/O0/API12 cases and native copied/register-shifted/split-arm cases
exercise the change. Synthetic splits around the join observation still expose
existing snapshot/cross-block limitations; they remain explicit gaps, rather
than being described as a required same-block language invariant.

### 2026-11-13: pure inline operands and exception staging

A pure eager operand's old SSA definition no longer pins a uniform catch save
before the actual source expression. Exclusion requires an existing inline proof,
no effects/control, and direct/pure source evaluation semantics. The rule does not
look at opcode sequences, register numbers, adjacency or operation names.
Effectful reads, retained snapshots, control and source protocol boundaries stay
visible. Snapshot equality, handler identity, retained-source availability and
boundary dominance remain independently checked; no catch state is discarded.
Early getter/module-read scheduling remains an explicit unresolved boundary.

### 2026-11-13: suspension-root catch saves and exact incoming definitions

A native suspension at the shared group's root no longer fails an unconditional
suspension ban. The root requirement preserves the actual continuation boundary;
embedding a staged suspension into a later consumer remains an implementation
gap. Group entry, handler, operand availability and snapshot proofs still apply.
The recovery verifier replaces its one-write-per-statement restriction with
common reaching-definition queries at each throwing action. Sequential writes
may share a statement, while competing incoming definitions remain rejected.
Private identity, lifetime availability, handler routing and execution-count
checks remain. Conditional-RHS catch staging and generator callable envelopes
are separate unresolved representation gaps; no fixed opcode/layout pattern was
added to admit them.

### 2026-11-13: shared catch saves in decision RHS

Removed the zero-save restriction from lazy RHS emission only where the common
shared-group certificate proves an expression entry. Save assignments are native
comma prefixes inside the original selected domain. The independent verifier
consumes the same original edge/slot/operand identities and counts each group
once; source recovery still checks exact incoming definitions, handler routing
and execution count. Uncertified local stages remain a documented representation
gap rather than being silently hoisted. Copy/register/split variants and adverse
order/domain mutations are native tests. Mixed nested predicate branch ownership
remains unresolved and is not represented as a language restriction.

### 2026-11-13: Number identity exceptions and mandatory save definitions

A missing physical conversion action is accepted only through the common typed
Number-identity exclusion, rechecked against its input occurrence and target
handler. The ordinary path now matches the existing forwarded-cleanup contract.
Other missing actions remain rejected. Current input provenance still controls
original catch bounds. Shared save writes and their enclosing statements survive
dead-store cleanup while immutable stage coverage refers to them; retiring these
redundant private writes requires updating the proof, not a local opcode pattern.
The native elision oracle varies definition order and unrelated dead writes and
exercises shared statements, 200/201/400/800 sizes and budget boundaries.

## Catch-stage counts and provisional TDZ edges

The conservative builder now returns typed count obligations after checking save
identity, availability, private storage, reaching definitions and handler routing.
The same projection's common coupled initialization/value/completion solver then
refines the graph, and mandatory bidirectional count verification runs before
publication. This removes an accidental dependency on a save's operand already
being nonthrowing during bootstrap; it does not remove genuine exception paths,
accept a missing count proof, or use a per-slot graph walk. Point identity is
preserved across edge compaction. Multiple slots, transparent events, repeated
execution, bypass, real throws and infinite paths have explicit native coverage;
four pinned compiler configurations independently exercise two await snapshots.

Boundary motion retains the invocation reachability it computes for the solved
completion graph. Both prefix and normal-result count verifiers use the same
rule for their respective observations. Physical boundaries still require
original correspondence, and live boundaries still require their universal
partner. A retired lane contributes neither an execution nor a terminal write.
The rule adds no graph, per-slot traversal or bytecode shape restriction.

## Selection-owned catch-save expressions

A shared save in a selection's operand subtree is emitted at that expression's
certified entry using native commas. Selection descendants and actual parent
edges are indexed once; copies, register choices, split blocks and independent
arithmetic composition do not require producer-list branches. Fresh verification
recovers the prefix from syntax and copy provenance, binds the exact private
slot and exposes only its value identity to operand consumers. The original
operation expression is unchanged; origin, effect order, source availability,
handler and count checks remain independently enforced. Uncertified local
staging remains a representation gap. Removing the branch-placement check or
unconditionally hoisting the save is explicitly not the recovery mechanism.

## Catch ownership of composed References

Shared snapshot groups use current certified `phase_references` consumer edges
as well as the pre-fusion inline forest. Restoring an old callee boundary is a
representation artifact, not an independent semantic restriction on native call
arguments. The additional parent links are resolved by the same functional
forest and independently reconstructed by the verifier; snapshot equality,
availability, dominance, handler, reaching definitions and counts are unchanged.
This avoids prematurely competing saves without wrapping the callee (which can
lose receiver identity) or treating matching source text/static value IDs as a
dynamic snapshot proof. Earlier operands, nested calls and arithmetic operands
use the same typed ownership relation, not new recognized source shapes.

## Local catch saves in selected operands

The former local-staging representation gap is addressed without converting
local saves to shared groups. Both categories use the same selected-expression
ownership walk and independent native-prefix reconstruction. A consumed local
bundle carries its original operation/edge/handler into stage coverage; source
flow must prove the saved reaching value and execution count as before. The
original operation expression identity remains unchanged. No adjacency,
selection-count, opcode-list, sample or register layout rule is added. Ordinary
statement staging remains valid. Local singleton tests vary copies, saved
registers and split blocks and reject hoisting, reversed order and wrong values.

The lazy control-decision emitter also consumes the same per-throw and shared
save ranges at their original Before entries. TreeEdgeFlow consumes those
ranges in control-path order and checks edge, slot, and operand identity. The
presence of a shared group is no longer a separate encoding prerequisite.

## Normal deferred declaration scope

The ordinary function path no longer treats equal allocation/store block IDs
as a lexical invariant. It invokes the same CellLifetimes proof as phased
functions and independently binds the actual declaration to the proven scope.
Original cell identity, private enclosure of all accesses/capture demands and
activation count remain mandatory. No extra loops may create fresh cells for
one old allocation. Native mutations cover outside captures and repeated scopes;
compiled function/arrow/nested-arm cases cover retained TDZ closures and failed
initializers. Early outer closure creation is still rejected if the proposed
scope excludes its demand. No source-name, opcode or fixed CFG shape branch is
added, and no original allocation event is erased.

## Numeric conversion/update pair identity

PostfixSource no longer derives a pair from equal blocks and a local operation
scan. It reads a separately verified table backed by common def-use, successful
availability and must-reach effect equations. The conversion and update remain
distinct original events, including their exception ports. This removes only
the pair-identity layout restriction; the existing normal consumer constraints
and the phased-emission gap are not disguised as solved. A valid pair is not
permission to duplicate ToNumeric, change old/new values, move a catch snapshot
or ignore an intervening ordered event. Native tests exercise phase splitting,
copies, register renaming and a real intervening debugger event.

Native scalar UpdateExpr flow now exposes conversion completion before the
inert Number/BigInt arithmetic step and successful lexical writeback. This is
the language's evaluation order, independent of any compiler block layout.
Whole-expression actions retain their prior boundaries; conversion callbacks
still consume the captured pre-conversion value and exceptions bypass the
definition. These source ports alone do not establish either original result
identity or a raw phased exception correspondence. No emission admission rule
is relaxed by their presence.

The reverse postfix lookup and proposal census no longer require a direct
one-hop producer/use chain: a copied converted operand has the same identity
under the common alias proof. The regression now reloads the copied register
before inc/dec; merely inserting copies while retaining the original accumulator
would not exercise this obligation. OriginalNumericUpdate subsequently maps
the conversion and arithmetic to distinct native completion ports, withdrawing
both after removal/replacement. Neither this mapping nor its bidirectional index
relaxes the remaining phased placement, catch staging or old/new value rules.


## Phased scalar postfix placement

Phased candidates use common successful availability rather than same-block
consumer order. Their old-value inline ownership remains singular, while actual
new-value SymbolExpr reads must be dominated by the native successful write on
all solved completion edges. This replaces the normal path's raw-position heuristic for
phased proposals; it does not remove a semantic availability requirement.
The expression interval consumes both independently paired original events.
Copies, register renaming and three profiles are covered by emitted native
fixtures; four compiler configurations exercise direct/indexed/async calls.
Catch-snapshot equality is still the existing uniform-stage representation's
limit. Heterogeneous snapshots remain refused and require internal checkpoints,
not a weaker equality test. No sample, name, PC or fixed sequence branch is added.


## Literal RHS ancestry inside retained References

The member argument forest now follows the literal RHS ownership that the
shared object-domain index already proved. A saved field RHS is no longer lost
solely because its initial placement is a temporary rather than inline syntax.
The sole canonical use and consuming operand checks remain; Domain independently
checks the original effect interval and the verifier rederives ownership.
This does not add an EffectSnapshot opcode pattern or enlarge the existing
literal ownership fast path. Direct/captured functions and SDK/API12 default/O0
fixtures cover the same composition, with receiver/order/failure mutations.


## Predicate and retained-edge observations of phased selections

Saving a selection is determined by its distinct observations, including a
predicate and a retained phi edge, not a minimum predicate count. A later
conditional binding reads the saved symbol rather than sharing an AST node or
repeating an effectful expression. Preserve the transport's original typed
placement; its independent use census remains authoritative. Existing
exception, effect-order and identity obligations remain unchanged.


## Ordinary expression RHS under a retained Reference

The retained-test/keep-edge conditional path no longer requires a literal
allocation for every non-snapshot RHS. A verified phi-input root can use the
common dominated-event census: the entire arm must equal that native expression
forest, while control, original exits, evaluation order and exception proofs
remain required. This is a root ownership proof rather than a scalar opcode
whitelist. The prior literal fast path remains without additional patterns.
Phi edges now query the already-solved ReferenceArguments value ancestry,
removing the loss of ownership solely caused by an extra register/phi join.
The same truth/keep-edge consumer proof now covers the projected conditional
representation in staged arrays. It does not depend on the presence of a final
member call. Additional observations still refuse, and indexed construction
still requires its original initializer/storage proof. Embedded native values
and saved phased snapshots are distinguished by expression and consumer identity.

## Multiple construction groups in one Reference argument

ReferenceObject no longer rejects a second independent aggregate group solely
because an ordinary call/constructor connects it to the first. All allocations
retain unique actual external consumers; all definitions must belong to the
same indexed Reference tree. The common interval proof owns each group and
selection exactly once and preserves ordering across intervening calls.
The group count is no longer an admission condition. Foreign events and missing
initializer/storage proofs still refuse; constructor names have no role.


## Conditional evaluation programs in optional call arguments

Nullish statement summaries now retain an independent normal-completion program
for expression statements, blocks and decisions. Foreign nullish domains can
consume that program without collapsing its conditions into the outer domain.
The native first actual argument is a guarded evaluation slot after callee
formation and before the original arguments; member keys retain their existing
slot. The original receiver, guard formation, exception order and closed-binding
write proof remain required. Zero-argument calls and array-argument carriers
remain representation gaps: no invented argument or iterator supplies a slot.
Declarations and abrupt completion are not expression programs. Selected nested
projections and raw statement roots share a bounded ownership worklist, rather
than replaying projected guards or rescanning each operand's statement subtree.
Tests retain block-split variants, 200/201/geometric sizes, exact resource budgets,
callee writes and abrupt/zero-argument barriers; compiled independent argument
programs cover getters, constructors, receiver identity and throwing branches.

## Exception correspondence through dead evaluation cleanup

Dead-definition demand now includes explicit physical-occurrence obligations
published by the correspondence verifier. Conditional exclusion alone is not
such an obligation: pure number exclusions remain removable. Before ports and
expression evaluations are
resolved through indexed flow actions/events; no opcode sequence, producer
whitelist, register layout or block adjacency is used. The shared demand
worklist retains reaching definitions. Statement observations carry demanded
regions through semantic ownership to ancestors and residuals, so a later inert
statement pass cannot discard an evaluation retained by the proof.

An inert current effect is not itself a proof that its physical TDZ/close
correspondence may disappear. Retaining these evaluations is a conservative
representation limitation until explicit correspondence retirement is available,
not a language invariant. TDZ, receiver, lifetime and exception-target checks
remain unchanged. Native tests cover each correspondence alternative, resource
exclusions, separate before/evaluation points, parent/entry ownership, exact
budgets and 200/201/geometric scaling; compiled fixtures vary capture scope,
discarded reads, assignments, optimization and ISA profile, including TDZ and
iterator-return failures. This change does not claim a general retirement model
for every expression rewrite.


## Static initialization grammar and lexical destinations

FieldDefinition belongs to ClassElement, not Expression. Loop and nullish
expression-program summaries preserve that grammar boundary. Static ordinary
statements share contiguous blocks while native fields retain their position;
field-free nested blocks remain opaque, and surviving lexical declarations
retain activation boundaries. This replaces the blanket symbol-kind rejection.

Final projected flow publishes reference intervals in semantic statement order,
not register numbers or arena order. A private undefined declaration with no RHS
may move only to the one static block containing all references, after its old
activation; missing owners, multiple declarations and escaping bindings prevent
this proof. Indexed statement ownership and linked declaration lists keep the
plan linear and budgeted. Actual emitted storage identities must stay in one
static destination and cannot appear in a native field initializer. The latter
is a representation gap, not a language restriction. No name, opcode sequence,
fixed selection count or sample-specific rule grants recovery.

Tests cover explicit class and this receivers, shared locals, shadowing, loops,
optimization/profile variants, setters, identity and exception order. Cross-field
locals must either refuse without publishing source or pass the runtime oracle.
Native planning retains reordered arena IDs, 200/201/geometric scales and exact
resource bounds. General cross-field value representation remains unfinished.

The selected nullish projection may retire its reference-forming private store
when the completed RHS already executes in a native field. Reuse the final
flow's normal PutValue and closed storage facts, and the nullish projection's
occurrence ownership. An omitted guard read releases its name demand only for
that selected guard. A live read, another write, a capture, a staged snapshot or
a named creation keeps the binding. The original RHS still supplies the same
value at the same occurrence. A detached optional call retains GetValue even
if the RHS is a member, and the native field retains its own DefineField
commit. This rule cannot carry a Phi assigned by earlier statements across a
class-element boundary. Fixtures distinguish that remaining representation gap
from reference formation within the field.

### Sendable module class stores after static initialization

The pinned frontend initializes the inner name in
`ClassDefinition::CompileSendableClass`. It binds a class declaration's outer
name after `def_->Compile(pg)` returns in `ClassDeclaration::Compile`. The
module storage proof accepts both timings. A late store must immediately
follow the normal completion of the independently verified initializer for
that exact class in effect order. Its callee is resolved through the same
copy semantics as other class initializer checks. A branch, unrelated call,
or observable intervening evaluation cannot supply the required completion.

SSA already owns the class value and reaching slot. The existing
initialization corridor still verifies the initializer, and the early-store
witness alone supplies the initializer's own class receiver. The reader
census, record lexical declaration, named TDZ guard, and exception proofs
remain mandatory. Pre-qualification and independent publication reuse their
existing effect orders and initializer inventories. Late stores add a
method lookup and copies in the verified initializer's callee chain. No
additional graph, per-class scan, or solver is needed.

The SDK fixture checks two complete late stores at O0/O2 and compares
runtime class identity and values after type erasure. The native fixture
checks early and late writes in the same environment, an interposed ordered
event, and borrowed versus fresh projection equality. The next gate in the
Umid record concerned property value domains after a successful slot guard.

### Guarded Sendable slot value propagation

The original phased value proof seeded a verified module class slot with
Language or Hole. Later source guard analysis could prove the named TDZ check,
but the earlier value solver still gave a property read through that slot an
unknown result. The shared exception module analysis already pairs raw loads
with named guards through pure register copies. It now also owns this
narrowing for verified depth-zero Sendable class slots.

The raw load must complete without throwing. Every step to the guard has a
single normal entry through the existing pure-copy corridor. The guard tests
the same SSA value, and failure exits to the caller. A bypass or a local catch
can expose the unguarded value. Those shapes retain the original slot domain.
An initializer's independently known receiver still uses its own value fact.
The source layer matches the raw read and guard to its existing independently
verified working-graph pair, including dominance and exception disposition.
The named binding proof still owns source publication.

The common analysis visits the existing sites and borrows its incoming-edge
and SSA tables. It retains only one pair per narrowed slot read, and the
value-flow pass receives the original load vector by move. Later validation
indexes the already sorted working read facts with logarithmic lookup per
pair. There is no additional topology, copy of the graph, or fixed-point solve.
The copy corridor is a conservative implementation boundary for caller exits.
A local catch would require proof at each use or proof that no path observes a
pre-guard copy. An initializer that lacks the module-slot premise needs a
separate provenance proof before it can use this one.

The unit test exercises direct and spilled guards, a bypass, a handler reading
the pre-guard spill, and a missing slot premise. The SDK O0/O2 case uses two
class slots as property receivers. The Umid property read and its source
position map close the real route. The earlier class-only receiver fixture
continues to use the prior path. See
[recovery status](status.md#仓内动态-abc-d16ea822--umid-的守卫后槽值2026-12-07)
for the matched artifacts and Ark evidence.

### Ordered snapshots in field initializers

The first failure in the EvaConsts record and in Sendable field fixtures was a
native field read of private storage owned by a separate static block. Individual
snapshot motion kept the preceding constructor and argument evaluations in
storage because another operand's saved definition lay between each write and
its read. Group motion preserves the originals' evaluation order using the
existing source execution graph. Each RHS occupies its own checked evaluation
interval. The normal edges reach the private commits and eventual initialized
reads in the same order, with no intervening observation, bypass or scope reset.
Any throwing RHS retains its exception destination and cleanup context.

The existing snapshot projection still owns binding removal, occurrence marks
and lexical lookup verification. Each group shares the retention decision
through the existing dependency analysis. A blocked name, changed read order,
different handler, or required event between the RHSs keeps the original
storage. Sorting groups costs O(K log K), and shared visits bound adjacency
proof work by one traversal of the analyzed interval points and their edges.
The accepted edit uses the existing snapshot trial and publication. The
implementation retains the boundary for paths requiring a conditional
expression or carrying a value into a later class element.

The O0 and O2 fixtures vary property getters and operand count, and observe
constructor and getter order, return values and thrown-object identity. The
flow test varies point numbering and sizes through 400 operands and checks
intervening effects, read reorder, activation bypass, exception destination
and missing initialization. The comma-expression fixture remains at its
original printing boundary. The ordinary-class controls preserve their
previously verified publication.

## Common values after optional effects

Nullish statement meanings distinguish the guarded operation from a value read
and declarative store that occur after normal completion in every domain. The
existing value-reference equivalence proof establishes the common continuation;
it does not snapshot the value before the call. Original completion, formation,
receiver identity and effect-order proofs still apply. Persistent effect summaries
retain their final occurrence and preceding program with constant-time append
and concatenation, avoiding repeated walks over growing prefixes.

The printer evaluates the optional operation before the retained value/store.
An exception prevents the continuation. A suffix with an independent execution
domain cannot become part of a postfix spine under an enclosing optional guard;
that outer statement guard remains explicit. This is a representation boundary,
not a restriction on legal source. Effectful common-expression equivalence and
arbitrary shared continuation programs remain governed by existing analyses;
no sample names, opcode sequences, adjacency or fixed effect counts grant access.

Native tests cover 0/1/200/201/400/800 prefix effects, block splitting, exact
budgets and geometric work. Compiled cases preserve zero-argument calls, nested
guards, later calls, captured mutations and observable stores. O0 control-owner
failures occur before this analysis and are retained as explicit unfinished cases.

## Multi-entry forward layout (2026-11-13)

The forest adapter requires disjoint root reachability so each generated lexical
region has one activation owner. This is an explicit representation boundary,
not a language restriction. Root identity is checked on original arcs in one
shared census, with no fixed root count, opcode/PC sequence, sample name, block
number or adjacency admission. Each component's topological order may differ
from arena order. Independent verification rejects cross-root edges and labels;
200/201/geometric and reverse-numbered variants exercise the same implementation.
Loop/source integration is still required before this layout enables recovery.

## Forward regions within natural loops (2026-11-13)

The new normal-graph fallback composes the common natural-loop projection and
multi-entry forward layout. No opcode sequence, register/PC layout, sample name,
fixed number of loops or block adjacency selects it. Original edge identity,
loop parent/exit ownership and declaration activation remain proof obligations.
A nested wrapper continuation is a LoopId, not a fabricated original EdgeId.
Normal phased-exception integration is still an explicit representation gap;
no exception check is removed to admit these plans. Native nested/no-exit and
200/201/geometric cases, decoded copy/split/phi/cell variants, fresh verification
mutations and Node effect/throw oracles exercise these conditions.

### 2026-11-14：共享结果组合的显式保存边

共享值不能直接替换为重复表达式。新的SavedSemantics用同一graph/plan的原始
读取支配索引允许提议一次kPredicateSnapshot边；普通单用值入口未放宽。公共
Composition负责事件次序、执行路径、Reference和残余异常前缀。复制寄存器及
无效果跳转拆块无需新增匹配分支；foreign getter和handler变化仍被语义证明拒绝。
移除FuseSemantics的数值OpId次序检查，因为调用者已有CFG坐标或事件顺序证明。
当前Build的编号遍历仍属已知构造限制；最终投影读取和源码流尚未接通，方案
不能直接发布。相关测试：result_saved_composition_test，三个ISA profile及四类
篡改；实际big和最小fixture方案复核在build/review/codex-big-saved-composition。

### 2026-11-14：共享结果默认发布与源码计数

ResultSavedEvaluation保留原始placement及明确替换，独立组合验证逐项检查实际
计划；森林、TreeFlow与源码语义共同消费相同正常保存索引。新的保存读取由
共同支配/组合分析证明，旧predicate snapshot检查只负责其原有placement。
源码赋值的结果身份只经已验证staged_values映射恢复，不按赋值文本剥离。
正常保存的对应关系在保守流检查，执行次数与旧prefix保存一样在共同初始化/
值域求解后检查；TDZ及转换异常不得由私有绑定身份直接排除。计数边界保留
在线性、有预算的数组中，所有旁路/重复/不终止反例仍由双向边界历史拒绝。
没有新增样本名称、固定寄存器/PC、块邻接或操作片段条件。

### 2026-11-14：嵌套选择的前缀所有者合并

用现有SelectionScopeTree的父子关系建立二进制提升索引，反向使用方程在最近
共同选择上合并，而非仅接受完全相等的直接owner。它只提出候选执行域，不
解除Prefix/SameCatch/ClosedScope/最终源码流义务。不同树或普通外部消费者
继续阻止所有权；不按嵌套深度、访问名称、寄存器或操作片段恢复。
标准二进制提升LCA为本地实现，无外部依赖/许可变更；O(I+S log S)空间和
预处理，单次O(log S)，显式预算。反向arena/编号、分离树、兄弟分支、慢
oracle与200/201/400/800规模覆盖。原16轮候选发现限制仍是实现缺口，未扩张；
O0复制phi进入nullish的消费仍拒绝，不能据default成功宣称所有变体已覆盖。

### 2026-11-14：选择依赖组的源码作用域

候选组先完成局部顺序/异常检查，再共同索引源码拥有者；纯测试消费另一个phi
选择时，实际use/root关系提供跨phi父边，不按编号、深度或块邻接猜测。作用域
失败向依赖父组传播，并撤回其子组；未完成依赖不能提供已发布所有权。
后续外部读取只由完整原始完成图的Commit支配证明接纳，原始control binding
的入口branch不能冒充表达式完成。最终源码树仍重新核对来源/次数/异常状态；
big方法4047196目前仍被最终来源计数拒绝，没有绕过。拥有者只索引一次并排序，
父边和失败传播为线性工作表；无每个前缀的CFG遍历。原O0复制phi缺口保留。

### 2026-11-14：嵌套选择header的独占参数前缀

原先只接受inline/predicate snapshot的child header限制漏掉跨join参数值。
现在复用ReferenceArguments的原始使用森林与已有唯一use索引，提出独占
cross-region参数候选；Domain仍须以原始发生点反向构造并独立正向覆盖效果/
异常区间，最终源码流再次核验。没有算术操作白名单、名称/PC/寄存器分派或
新的逐候选图扫描。新增检查O(1)/header op，沿用现有有预算遍历。
直接删除所有header检查会抢占尚未证明的构造arm并吞入无归属语句，已撤回；
这些仍是明确的独立合同，不把未建模的候选当作已发布表达式。默认/O0不同
复制布局均通过3072场景差分，getter/转换异常和两个顺序负例保留；原有
header debugger、构造arm及200/201等原生规模回归继续通过。

### 2026-11-14：phi边的纯字面量发生点

使用本地实现的标准边分裂与常量重新物化，消除共享纯常量必须拥有唯一
原始consumer的表示限制，不删除原有单consumer证明。每个原始phi发生点
得到独立ValueId，新增块仅包含无效果/无异常的语言字面量与正常jump。
非恒定读取、VM内部值、phased图保持原合同；不按常量值、名字、PC或寄存器
分派。同边多个phi共同转移，原始发生点/目标/精确位模式/domain/origin逐一
重建核验。新增transfer不能继承原位置墓碑的elided状态。

输入维度B/E/I/U与输出新增发生点C/边S，索引和变换O(B+E+I+U+C+S)，
内存同阶，附加公共flow/dominator验证成本。一次拥有候选图，批量reserve
及保守预算，失败回滚；无每个phi的CFG/使用链遍历。无外部依赖或许可证
变更。4/4定向原生与12/12编译源码通过；200/201/400/800工作预算增长小于
3倍、exact/少一工作预算、零内存预算、幂等、负零/NaN位模式和效果反例覆盖。
全量峰值RSS仍按用户暂停约束保留待验，不能用这些单元测试宣称全库1G合规。

### 2026-11-14：模块read/guard事件的共同拥有者

选择arm的原始事件森林使用IndexModuleEvaluations核验的配对，为ModuleGuard
建立到模块read的父边。保护仍计为事件，read若独立保留仍不获得更外层表达式
拥有者；没有把全部guard视为纯操作，也没有枚举调用/字面量形状。公共模块
验证负责原始配对及错误/预算传播，最终Domain和源码流保留异常顺序义务。
额外索引每个coverage实例建立一次，成本O(I+U)，预算记录其分配和工作，随
临时森林一起释放；没有逐arm或逐guard扫描。既有覆盖规模/exact预算测试和
模块配对反例继续通过。新默认/O0配对差分核验导入绑定变化及receiver。

### 2026-11-14：效果谓词的候选归属与移动证明分离

原始唯一inline consumer森林可表达带效果/异常的谓词祖先。候选发现不再
要求该祖先为纯操作，避免把类型转换比较的实现限制冒充语言不变量。
纯谓词桥接和分期索引仍使用默认纯模式；新模式仅用于expression_owned
提案，最终Domain和源码流继续核验所有原始事件。循环、保留值和快照仍
截断归属，不按比较opcode、样例名字或图形分派。复用既有functional-graph
记忆化实现，额外一次O(I)索引和O(I)预算内存，无逐候选扫描或外部依赖。
200/201/400/800与逆序编号、效果/异常、边界和预算测试通过；default/O0
差分检查真实类型转换与故障顺序。全量峰值RSS仍待用户恢复验证。

### 2026-11-14：构造区间不要求紧随callee

移除LiteralFieldForests对callee/allocation的双向相邻检查。构造证书的
职责是完整拥有字段区间，不是证明整个调用；更早参数求值由既有
PhaseComposition的原始操作数顺序/事件游标和catch状态验证独立消费。
保留allocation支配、字段全覆盖、末字段到call事件边界及重建严格比较。
未增加opcode白名单或忽略任何事件，算法成本不增加；原生先行getter、
copy/改名/块分割/链式调用、200/201/400/800、预算及篡改反例通过。
数值nullish fallback暴露的独立重建差异仍严格拒绝，记录于status.md。

### 2026-11-14：同字段选择数量不是语义限制

移除ambiguous_fields及field_regions的计数式拒绝。原始field归属可容纳多个
选择，现有ObjectRoute遍历和ReferenceObject成员核验交由完整Domain证明
执行次数与效果/异常顺序。融合后RHS恢复成EffectSnapshot时，两个候选索引
沿唯一真实consumer保留原始归属；不新增效果豁免或样例/opcode分派。
删除两个O(I)缓冲区，既有functional-graph索引仍O(I+U+V)，无额外逐变量
图遍历。单字段200/201/400/800、copy/块分割/改名、预算和语义反例验证通过。
完整默认/O0源码差分通过；全量峰值RSS按暂停约束仍未复验。

### 2026-11-14：模块读取不必有独立TDZ guard

LiteralExpression不再把独立guard作为所有模块读取的语言不变量。
IndexModuleEvaluations的完整live-read census已经验证初始化local与namespace
无guard结果的语言domain、原始定义和效果；LiteralPlan API要求传入该
未经改动的完整索引。缺索引仍不能折叠模块读取，有guard时保留配对事件。
不增加单样例/opcode分支、不改变读写顺序，不增加索引或算法复杂度。
原生验证1/200/201/400/800与缺证据/非法外部无guard读取、归属/顺序篡改；
默认/O0 live binding差分通过。全量峰值RSS按暂停约束未复验。


## Captured rest initialization overwrite (2026-11-14)

RestOwnership no longer treats every raw rest-argument cell store as observable.
The existing closed private declaration prefix still owns environment allocation,
function creation and stores. A shared CellPlan resolves actual allocated storage;
AnalyzeValueIdentities follows copy/phi equations for the rest array; fresh normal
or phased value-flow dominance proves its nonthrowing store precedes all potential
observations. Prefix stores into that same cell may then retain native rest reads.
The ABI census re-derives the common proof with original body/frame/environment
inputs rather than dropping its operand-read check or disguising the count.

This imposes no adjacency, register, depth/slot, same-block or selection-count
condition. Euler extrema and earliest block-local observation index the frontier
once; there is no per-cell CFG walk or quadratic observer scan. Common topology,
value identity and dominator builders retain their budgets/complexity contracts.
All later effects/throws/publication exits currently count as potential observers,
even disjoint effects: that conservative alias precision gap remains explicit.
Cell initialization alone is not a reaching-value or overwrite certificate.

Native positive cases vary copies, registers, block splitting and 1/200/201/400/800
stores; exact and one-below byte/work budgets are checked. Negative cases read or
escape before overwrite, use another cell/value, omit the store or bypass it.
Default/O0 compiled normal and try/catch fixtures pass 114 Node differential cases
and four semantic mutants. LazyArray advances to a separate array operand refusal;
this component result is not whole-record or whole-big acceptance.

## Overwritten private prototype definitions (2026-11-14)

ProjectClassDefinitions now proves dead data definitions without class names,
TypeScript overload recognition or an opcode-adjacency template. Common value
identity binds candidate bases to discovered prototype occurrences. The earlier write must successfully precede a later real method under the
original dominance/effect proof. The pinned StoreOwn descriptor family must agree; the final method owns
the surviving value and descriptor. The original private corridor/escape census
still proves no intervening observation or unrelated effect.

First-definition order is compared before and after dropping overwritten writes,
across the entire discovered key stream. Different reads of one class's prototype
share this stream; per-SSA-read ordering would be unsound. Equal full order remains
equal after deleting any subset of keys already installed by the class buffer.
Existing-key interleaving is therefore allowed; changed first-definition order is
not. Static constructor objects require a separate nonconfigurable-builtin proof
and remain outside this prototype proof. Pool-key order is conservative for
numeric keys and duplicate spellings; those are explicit precision gaps.

Shared SCC value identities and sorting cost O(values + uses plus the common
identity analysis, (operations + sites) log(operations + sites + 1)); no per-key
CFG scans or pairwise comparisons. All allocations/comparisons consume the same
budget. Native tests cover copies, register and block variants, 200/201/400/800,
exact/one-below budgets, prototype aliases, existing keys, read/escape/wrong-key
and insertion-order counterexamples. Default/O0 ordinary and try-contained TS
classes pass 76 runtime differential cases and three mutants. ThemeManager moves
to ObjectBufferError; this does not establish whole-record acceptance.


## Typed object-buffer constants (2026-11-14)

Accessor placeholders are retained as a distinct variant, never a fake literal.
Rejection by data-property forest construction, operand correspondence and staged
writable-name checks is a representation gap until descriptor-backed source
properties are integrated. It is not a language restriction on accessor objects.
No register, adjacency, block, name or selection-count condition was added.
Existing method constants retain their verified child binding. Native tests cover
200/201/400/800 typed markers, refused source trees and positive primitive/method
staged-name controls; default/O0 actual fixtures now reach evaluation planning.


## Native object accessor syntax (2026-11-14)

Typed getter/setter entries now print native accessor definitions. Grammar
requirements are distinguished from current representation gaps: getters have
zero parameters; setters have one non-rest parameter and may use a default.
Computed accessor keys are not yet represented by this path. No special-key
exclusion from class members is inherited by ordinary object syntax; tests cover
constructor, prototype, name, length, __proto__, empty and nonidentifier keys.
Creation-proven get/set runtime names are required, independently of body syntax.
Data-write and buffer-method correspondence cannot accept accessor kinds. This
change supplies syntax only; object installation evaluation/source correspondence
remains incomplete, and no layout-based recovery gate has been introduced.


## Shared member evaluation ownership (2026-11-14)

Evaluation combines independently rederived class and ordinary-object member
owners. Receiver domains stay separate; overlap refuses even for equal owner
IDs. No opcode sequence, register, adjacency, block or selection-count condition
was added. The existing private effect/availability/escape corridor remains the
proof of member placement. Object function bindings, including captures and
replaced methods, remain explicit and cannot become ordinary FunctionExpr values
merely because their effects were projected. Native mixed-domain and tampering
checks supplement copy/block/branch/loop and 200/201/400/800 cases.

The current forest/operand refusal for object member inventories is explicitly an
implementation gap: descriptor-backed syntax must account for every original
installation and function occurrence. It is not an additional VM invariant or
permission to emit an object while silently dropping its accessors.


## Object installations in a protected literal (2026-12-02)

An ordinary object's descriptor installation can remain in a real catch
region. When the boundaries do not forward to the caller, the original
allocation, function creations and installation must agree on the original
handler. The existing phase corridors compare their catch snapshots, and
source recovery replays each action and checks its handler. The usual
private effect corridor and external-observation proofs still apply.
Conditional or nested fields reuse each verified installation's allocation
owner. Only its receiver and home uses are internal. The field forest checks
the selected value, effect order and dispatch independently, while the member
proof checks the raw installation operands and bound function bodies.

## Descriptor occurrence retention (2026-11-14)

Descriptor reduction retains all typed buffer/update events, including replaced
accessor methods. Allocation plus event position determines order; decoded key
identity determines the property index. Input enumeration order, numeric method
IDs and key spelling do not decide recovery. Sorting/remapping is budgeted and
200/201/400/800-tested without per-key graph walks. This adds no admission gate
and grants no reordering/elision or publication permission. The pending source
mapping must prove original creation/capture/name/effect correspondence in
addition to final descriptor equality.

## Concurrent module request membership (2026-11-21)

The output proof compares distinct request IDs from typed module references
with those from the original annotation. OpenHarmony-v7.0-Release
`MethodLiteral::GetConcurrentRequestedModules` decodes a set and
`SourceTextModule::ModuleEvaluation` visits the original module table in
index order. The reader preserves raw occurrence order and multiplicity.
The publication proof checks owner, import slot, missing and extra request
IDs. Ordinary nested functions share the nearest concurrent owner's proof.
Class bodies still lack a reference inventory across independent printers.

## Class initializer closure ownership (2026-11-21)

An initializer rejected by the Closed observation check may use the existing
whole-family class-self certificate for its actual occurrence. The certificate
checks storage, all relevant child and member owners, original writes and
loads, initialization and completion ports, and cleanup. The creator's order
proof rechecks the other initializer occurrences before publishing. The native
class binding is present in an owner's syntax exactly when the verified scope
has an incoming class-cell requirement for that owner. A root can carry the
verified scope for descendants without fabricating a synthetic binding.

Each creator currently retains at most one deferred class-self certificate.
Additional initializers can use the ordinary proof alongside that certificate.

## Iterator identity reuse within a combined proof (2026-11-21)

The combined `for…of` evaluation derivation builds its iterator identity
index from the original graph, control and protocol ownership once. Its
private, synchronous borrower passes that exact immutable index to both
forward and reverse iteration traversals. The reverse traversal still checks
the completed iteration proof before projecting events. Standalone verifiers
that accept supplied identities, iterations, events or evaluation plans
continue to rederive and compare the evidence. The borrower does not survive
one derivation or grant reuse across a different graph or control projection.

## Phased module capture initialization (2026-11-14)

A module entry containing exception regions now uses original phase allocation
and initialization dominance plus a common observation frontier. The qualifier
checks storage identity, actual module slots and resolved creation metadata;
it does not copy the normal path's same-block or linear opcode-window rule.
A multi-source reachability pass from allocations retains exceptional edges and
loop returns. Euler extrema batch all remaining potential observations; one
lookup per cell proves its initializing Commit precedes every observer.

The typed semantic adapters identify private VM environment/function allocation,
local cell stores and qualified ordinary module storage. All other effects are
conservative observers; this is an escape-precision limitation, not a claim that
unrelated effects are language barriers. Native 200/201/400/800 instruction tests
with and without block splitting, early-call rejection, invalid slot rejection,
wrong owner/concurrent kind and work/byte limits accompany the four compiler
configurations with mutually captured functions. Full corpus/RSS remain paused.

## Normalized suspension inside literal expressions (2026-11-14)

LiteralExpression no longer rejects the entire kSuspending source capability.
Normalized await/yield already have native expression and operand correspondence
implementations. Literal ownership must still prove unique use, ordered inputs,
original effect/catch signatures and complete source scope. Coroutine normalization
and callable-owner admission remain independent prerequisites; no raw protocol is
accepted by this change. The existing generator probe still refuses at kKind.

No opcode sequence, adjacency, new graph-shape branch or allocation movement was
introduced. The change adds no graph pass, buffer or asymptotic cost. Existing
phased-literal mutation/scaling checks remain. The old fixed selection-count test
failed even on the pre-change implementation; complete evaluation and tree event
verification now provide its semantic checks without assuming a representation
count. Four compiler configurations compare 14 async runtime observations each,
including rejection/catch, thenable side effects, microtask order and own fields.


## Static overwritten definitions (2026-11-14)

The conditional private-definition proof now includes constructor objects. Common
value identity and dominance/effect/escape obligations are unchanged; placement
is part of the class/key index, so static and prototype insertion order cannot
be conflated. DefinedMemberContext remains the separate publication authority
for actual names and forbids static prototype/name/length and constructor keys.
Native source-context tests exercise those names plus a valid renamed control.
This removes a prototype-only representation limit, without admitting builtin
descriptor rewrites or introducing compiler patterns. Sorting, accounting and
resource limits are unchanged. Both placements exercise 1/200/201/400/800,
copies, block splits, exact and one-below budgets, premature observable reads,
escape, wrong keys and changed insertion order. An unused constructor-property
read is only a conditional prototype occurrence until spelling resolution; the
negative read test publishes the read result to prove actual observation.
Default/O0 fixtures combine same-named static/prototype members in normal and
try-contained classes: 152 runtime observations and four source mutants.


## Guarded member receiver identity (2026-11-14)

Optional member calls now share the ordinary member SSA identity index. Equal
copy/phi identity replaces raw ValueId equality; actual member-base syntax is
checked with the common Input correspondence proof, without a second producer
kind admission list. Original suppressed receiver uses remain recorded at their
member base. Guard snapshot, call reference ownership and effect/exception order
are independently verified. The index is built at most once and charged to the
same memory/work budget. Default/O0 assignment, retained-result and conditional
receiver fixtures pass; native AST-base corruption remains rejected. This does
not solve statement continuation projection through a stored optional result.


## Module names and namespace aliases (2026-11-14)

Metadata spelling is no longer a source-identifier admission condition for module
storage. The shared bounded resolver retains valid names and generates disjoint,
collision-free import/local names by storage slot, carrying synthesized evidence
through enclosure and tree verification. Raw lexical guards still compare original
metadata. No compiler-name prefix or sample dispatch is used. Existing sorting and
budgeted decoding apply to the combined inventory; callers charge its reported work
and memory. Resolution still scans the module inventory per invocation, so this
change does not claim a full-corpus speed improvement.

A request may have multiple namespace aliases. Pinned OH7 SourceTextModule's
GetModuleNamespace caches one namespace object per module; choosing the first alias
therefore preserves identity and live exports. A single indexed request pass replaces
the previous duplicate rejection. Missing entries and loading/request constraints
remain. Native 200/201/400/800 and exact/one-below budgets exercise scaling; four
compiler configurations test identity, live values, readonly behavior and collisions.


## Completed optional result transport (2026-11-14)

A statement summary can carry a completed private store into a separately proved
optional projection. Identity, full read containment, capture exclusion and indexed
write counts establish availability without adjacency, same-block or opcode-shape
conditions. Summaries preserve this fact through transparent blocks and both value
and discarded observations; joins compare the transported occurrence. Superseding
values preserve the original store as an effect instead of silently dropping its RHS.

Containment is not sufficient to erase the store: a surviving argument or computed
key may still read it. After final projection activation, one symbol-indexed census
requires every read of every erased cell to be omitted. This extends the existing
guarded-callee publication check to both preceding and embedded assignments, including
update reads. It avoids rescanning each candidate subtree: the existing bounded
ownership/write index is shared, with one additional linear census and symbol bitmap.
Native tests cover 200/201/400/800 growth, block splitting, exact/one-below budgets,
discarded results and surviving argument/key counterexamples. The current summary
cannot transfer arbitrary earlier effect programs into a composed continuation;
that remains a representation gap, not a language restriction. O0 call-reference
admission is a separate unsolved gate, explicitly recorded in the fixture manifest.


## Shared normal ports with abrupt fallbacks (2026-11-14)

Decision factoring at a virtual exit now uses the shared arm's normal-port reachability
alone to decide whether its fallback must remain an else arm. A fallback return does
not terminate the shared path. Requiring both arms to reach normal ports was an
incorrect admission restriction; the common reverse-topological summary already
proves the relevant completion fact. No edge, effect or independent ownership check
is removed. The same condition applies to any control view; there is no shape or
application dispatch and no added scan/allocation. Native tests exercise swapped
successors, split edges, mixed terminal kinds, exact/one-below budgets and geometric
growth through 800 guards. Four compiler configurations compare real output against
an imperative runtime oracle, including exception routing and side-effect order.


## Decision follows with abrupt bypasses (2026-11-14)

All-path postdominance was stronger than the continuation obligation: a path
already completed by return/throw need not visit the enclosing lexical follow.
The planner retains the existing reachable-follow witness and independently
proves every normally completing path visits the stop. A lazily built DAG
postdominator tree over paths reaching normal/unknown ports excludes abrupt-only
successors from its LCA meet; all-abrupt suffixes satisfy completion vacuously.
Virtual follows may use this same tree only after both existing ownership-layout
passes conflict; successful old plans and concrete preferences stay unchanged.
The completion proposal is separate from shared-abrupt layout preferences, with
one additional bounded pass and no retry of the independent verifier.
An open decision checks its fallback as well as its shared arm. The original
all-path tree remains intact for proofs that actually require all-path reachability.

This reuses the existing reverse-topological successor-LCA algorithm and binary
lifting, O((V+E) log V) work/storage, under ControlQuota; no dependency is added.
No source names, opcode sequences, register layouts, fixed arm counts beyond the
CFG successor contract, or per-candidate graph walks are used. Independent region
ownership and edge/completion verification remain mandatory and unchanged.
The native suite covers 2/200/201/400/800 guards, reversed edges, split edges,
abrupt/normal follow ports, forged normal bypasses, exact/one-below work and byte
budgets, and geometric growth. Fixed compiler tests exercise the resulting member
call/optional-argument interaction with real emitted-source runtime comparisons.


## Fields through an initialized receiver slot (2026-11-14)

A field base can retain the original ABI receiver through ordinary register
copies and a lexical read. Receiver identity requires a completed local store,
one actual write in that slot, the original nonthrowing cell-read effects,
and absence of environment exposure on every path to the read. The existing
SSA identity and cell plans supply the copy/phi and initialization evidence.
An indexed block worklist propagates exposure through successors and backedges.
A cell with separately owned accesses is excluded from the local write census.
The bounds are linear in blocks, edges, operations and accesses plus indexed
storage demand lookup. The proof does not require adjacency or a specific CFG.
It conservatively treats every possible closure creation or debugger visit as
exposing the current environment. Proving the exact exposed cells or writes
across prepared child families remains a separate coverage extension.

Builder and verifier recompute the snapshot equations. Literal classification,
operand correspondence and source placement resolve the same alias. The field
and its original effects stay in the independent source verification path.
The final field printer still requires a receiver of the actual syntax owner.

## Inline iterator close and handler re-entry (2026-11-23)

The native Ark path requires the current activation's tested closed value,
the step's exact callee and receiver, and the original pending completion
and handler for each close entry. The analyses use physical predecessors
and phi inputs, pinned lowering semantics, and verified projected action
identities. They admit register relocation and key transport inside owned
close regions. Source placement follows administrative try-exit units
independently of the printed origin or number of entrances. Cache entries,
indexed membership, and the reverse close forest keep shared topology from
being scanned per exit. Separate and nested catches, abrupt and continuing
arms, and 200/201 close exits exercise the shared proofs. Multi-iterator
wrapper placement still has control coverage gaps.

Close-exit snapshot equality may refine a hidden phi from the existing
value identities and def-use relations. The same checked equalities reach
both snapshot indexing and placement. Transport through a private close
handler requires the original exception edge to stay within one uniquely
owned close region and every staged copy to remain handler-local. Both
completion routes retain their original handler and activation checks.
Crossing a close boundary or exposing a stage to another owner still
requires separate placement evidence.

## Exception snapshots at native loop steps (2026-11-23)

Both enumeration and iterator recovery place loop-carried catch snapshots
using the original header phi. First entries prove the setup value, and each
dominated repeat edge saves the value after its normal parallel copies. The
source check resolves each native throw port and queries all reaching saves.
Transparent rethrow entries also prove operand availability and identical
outgoing snapshots before transferring the saves to visible source entries.

Enumeration completion predicates reuse the verified property-key or
undefined domain. An inert header copy of the current phi can use the same
binding, including on exhaustion. Raw definition dominance and the next
event index identify these copies across register moves and split blocks.
The source checker protects the saved values and the actual throw handlers.
The planner sorts per-loop slots and indexes incoming edges once, then
walks the materialized copy and demand rows. The same proof covers distinct
continue edges, multiple slots, nested loops, and a shared outer catch.
An invariant value at a native step with a separately saved setup value
still needs a source coverage relation for its implicit throw port.

A step may use a retained copy of the current header phi. The shared
placement proof checks the exact copy, that its input is available at the
header, and that the copy still dominates the step's exceptional read.
The original copy and other observations retain their source placement.
The first entry can supply that phi from a value already sampled before
acquisition. Both that sample's availability at acquisition and dominance of
the physical entry source are required. Changed values and entries bypassing
acquisition or the relevant copy do not satisfy the proof. Both protocols
continue to check reached saves and each exception outcome independently.

## Forward regions around native exception closes (2026-11-23)

The forward layout can introduce a label for a separate exceptional close
component. The original arc kind and the verified pending completion identify
these native closes. The layout builder and independent checker record their
synthetic shells in the existing omission certificate. The original close
unit, all outcome ports and capture lifetimes retain their own checks.
The pass visits component roots and writes the omission list in linear time.
The rule applies at shared switch tails, under nested catches and loops,
and alongside explicit break, continue and return paths.

## Member references after local selection placement (2026-11-24)

A committed local selection can make the enclosing argument's predicate or
arm discoverable. With outstanding member references, the existing final
route pass now reads the updated placements when there is either a committed
local selection or a joint selection proposal. It makes one indexed discovery
pass and reuses independently verified local prefixes when checking the
reference interval. The interval still proves receiver identity, exclusive
use of the method value, argument order, and the absence of displaced effects
or exception paths. Candidate placement alone does not establish any of these.

Compiled conjunctions, disjunctions, neighboring arguments, returned
closures and ordinary loops exercise the same rule. Getter replacement,
coercion and throws distinguish early reference acquisition from a delayed
lookup. The rule supplies normal-flow evidence. Similar selections that cross
exception, suspension or iterator-close phases still need the phased planner
to prove equivalent evidence.

## Structured value regions inside forward labels (2026-11-24)

Normal acyclic control can use forward labels for a shared suffix while a
local value selection still has one entry and one continuing exit. The
forward planner indexes immediate dominators and postdominators on the
original graph and selects disjoint innermost regions with a live join phi.
It gives each region to the existing structured control builder. The outer
forward layout sees a single node for each region, then publication restores
the original block IDs, successor ordinals and phi edges. The selection and
reference validators still own expression effects, snapshots and call order.

The verifier independently checks every incoming and outgoing boundary edge,
each local structured plan, the enclosing forward layout and their mapping
back to original nodes. An outside entry into a region body or continuation
prevents this contraction. A lexical wrapper beginning at the exact original
join can serve as its continuation. The current discovery scope is disjoint
innermost value regions in normal acyclic fallback. Larger nested regions
whose inner fragments require separate ownership and phased control views
still need composition. This scope is an implementation boundary.

The entry/exit definition follows the usual dominance and postdominance
region model. The implementation uses the repository's Lengauer–Tarjan
analysis and existing control builders, with [LLVM RegionInfo](https://llvm.org/doxygen/classllvm_1_1RegionBase.html)
as an independent reference. The dominance indexes and disjoint local builds
take `O((V + E) log V)` work. The partition, contraction and ID mapping use
linear work and storage. Split edges, permuted block IDs, shared tails, and
200/201/400/800 independent regions exercise the boundary and cost checks.

## Predicate snapshots in literal fields (2026-11-24)

A conditional argument can feed a call whose result is assigned at the first
test of a later selection. The common candidate expression index follows that
exact assignment occurrence. A literal route can use it to associate the
preceding selections with the same field, while the independent interval proof
continues to check allocation, all operands and the original store sequence.
Other reads of the snapshot stay attached to its binding. The additional edge
only participates in field ancestry. Generalizing the standalone continuation
index changed a separately sealed member route in `DetailRankViewModel`.

The ancestry is propagated in one reverse pass. The candidate-root index is
created once and only if a later predicate already feeds a field. The same
mechanism covers buffered nested arrays, object properties and their consuming
constructor or exact stored occurrence. Protected staged arrays still require
the phased planner to prove their original allocation and catch assignments.

## Guarded member calls across forward labels (2026-11-24)

The statement program models lexical label completion with one exit reached by
both fallthrough and explicit breaks. The shared dominator analysis proves
that the original snapshot entry owns the candidate statements. Its immediate
postdominator identifies the common continuation, which may have other incoming
paths. The same null, undefined and present-value interpreter as other
statement projections proves the original getter, receiver, arguments and
continuation. The region retains a break to the original enclosing owner.

Loop, protected-body, handler, finalizer and switch-case scopes have separate
roots. Captured snapshots, foreign entries, unrelated lexical children and
transfers outside the region prevent the rewrite. The present adapter admits
disjoint innermost regions with a lexical label exit and a representative
break. Composition of nested receiver and callee guards remains open. A single
ownership index and disjoint region visits bound the added work to
`O((V + E) log V)` and memory to `O(V + E)`.

### Cell evaluation across scheduling attempts (2026-12-07)

The ordinary and selected scheduling routes in `732355` retry assignment
and postfix placement. Those retries use one original graph, entry and
capture demands, the same closure writes premise, and the same deferred
declaration requests. Environment topology, initialization and cell
identity follow from those inputs. Expression ownership changes as each
attempt schedules its producers and consumers.

A single evaluation invocation publishes the cell proof as immutable
after checking deferred declarations. Each candidate retains it and
independently checks its lexical and execution uses. A new invocation
builds its own proof, including when capture demands differ. A failed
declaration builds no reusable result. Each retry accounts for the proof's
live storage before its scratch work begins.

Equivalent source guards, initialization and deferred-cell tests pass.
Forged reads, identities, closure writes or declaration ownership are
checked on independent test copies. The real sample reuses five of its
six requests and preserves the output bytes.
[Preparation and handoff](../../../src/source/evaluation_plan.cc) ·
[Identity checks](../../../tests/unit/source/cell_plan_test.cc) ·
[Deferred declarations](../../../tests/unit/source/class_deferred_test.cc) ·
[Matched comparison](../../../artifacts/decompile/main-e7c9-echarts-cell-proof-comparison/report.json)

### Effect order reuse across evaluation retries (2026-12-07)

Repeated requests on the large ECharts bundle initializer alternate between
the original effect order, the same numeric anchors, and expression-owned
effect projections. A single cached entry evicted the original and anchored
orders whenever a projection was checked. The existing scoped owner holds
one most recent entry for each input class within the available space.

The graph address and both revisions still identify the original program.
Queries compare their full owner and anchor inputs, and receiver-guard
queries still solve separately. Each consumer keeps its occurrence,
availability, and exception checks. This reuses immutable results without
constructing another topology. Smaller grants retain fewer entries.

The array test interleaves all three requests, checks eviction and revision
boundaries, and exercises 200, 201, 400, and 800 items with equivalent block
splitting. The representative record executes 94 queries under both cache
sizes, and the complete artifacts agree byte for byte. Its normal deadline
under concurrent load remains open.
[Cache implementation](../../../src/source/effect_order.cc) ·
[Array checks](../../../tests/unit/source/array_initialization_test.cc) ·
[Matched measurements](../../../artifacts/decompile/main-e7c9-echarts-effect-order-full-results/report.json)

### Guarded member calls with a common abrupt exit (2026-12-07)

In `CardController.selectText`, null, undefined, and present-call paths
perform the same saved write and break from the same loop. The nullish
branches reach the transfer through forward labels. Treating every abrupt
statement as a separate endpoint prevented the existing optional projection
from owning the guarded member call at all. The printer then correctly
refused to print the detached saved callee.

The existing forward statement program now joins terminal transfers by
kind and target. It follows lexical labels in the same program and stops at
loop and switch transfers. The same dominator and postdominator indexes
prove ownership. The nullish interpreter still checks the getter, receiver,
arguments, effects and common tail before retaining one original transfer.
Independent loop, switch-case and protected-body entries remain
separate. Indexed transfer exits use linear storage and require no
additional graph or solve.

The fixture varies continuation, switch break, arena order and the number
of tests. A different completion or an extra effect still prevents the
rewrite. The existing binding-scope test continues to reject crossing a
declaration. This change does not compose nested candidates or recover
guards that transfer to different targets.
[Fixture](../../../tests/unit/source/optional_continuation_test.cc) ·
[Behavior](../../../tests/integration/loop_optional_calls.mjs) ·
[Original-method comparison](../../../artifacts/decompile/main-e7c9-card-controller-ark-oracle/report.json)

## Capture writes from buffered object methods (2026-11-24)

The pinned `CREATEOBJECTWITHBUFFER` runtime path calls
`CreateObjectHavingMethod` with the current environment. Capture preservation
uses the existing object buffer descriptor decoder to enumerate exact method
entities, verifies each against the file method index, and puts those methods
on the same worklist as direct functions and class methods. A buffer's
`ACCESSOR` entry is an empty descriptor. Its getter or setter enters through
its own creation. The existing dependency mapping accounts for private
invocation depths and propagates writes to outer cells through descendants.

Receiver initialization and guard coverage still require the original and
working SSA checks. A write to an unrelated cell does not invalidate the
receiver. Unknown targets, unsafe environments and writes to the receiver
retain the original refusal. The object decoder handles recognized descriptors
and method triples. Unsupported tags, duplicate names and non-primitive array
buffers remain conservative within this proof. Object indexing is bounded by
the decoder's existing work and memory limits. Target lookup is logarithmic
in the method index, and the capture worklist only inspects reachable targets.

## Iterator close before an enclosing loop's break target (2026-11-24)

An iterator's exhaustion edge and a labelled break can reach different
continuations. Replay retains the original close outcome edge. A normal edge
from a strict enclosing loop independently witnesses the shared destination,
and the original closing corridor must reach it through transparent control.
The shared landing stays outside the close. Existing completion replay still
proves exception priority and each register copy on its original edge.

The ordinary control plan independently proves the precise enclosing
`LoopTransfer` and destination. For a direct transfer the recovery verifier
retains the originating break statement and its target, and matches the
actual close chain by protocol. A staged transfer already checks its jump
after the required copies. Both routes must preserve the original target.
Nested close actions share one reverse index and one terminal lookup. The
landing scan caches the enclosing-loop intervals per target. Across all
visited targets, sorting costs `O(E log E)` time with `O(E)` scratch storage,
and repeated queries use logarithmic lookups. No method or PC selects this
rule. A continuation containing a user `finally` effect still requires a
separate proven cleanup region before the transfer can be recovered.

## Proved receiver checks in lazy conditions (2026-11-24)

`EvaluationKind::kReceiverGuard` already requires the verified receiver
certificate for its exact instruction, with no value producer, consumer or
temporary. The common disposition table now retains that occurrence as a
boundary anchor in both statement emission and a lazy condition prefix. The
predicate, getter and exceptional edges preserve their original owners and
execution conditions. An unchecked or possibly throwing guard cannot acquire
this disposition. The regression uses a captured receiver, optional reads,
two short-circuit forms and a value supplied by a preceding try/catch.

## Completed calls within an earlier operand (2026-11-24)

A nested call with a proved reference and argument route has a verified commit
phase. When the enclosing selection corridor crosses that call, the existing
operand proof can give it to the sole actual earlier argument use. The route
retains the original caught dispatch, rejects a required local exception
stage, and uses the same left-to-right order check as other earlier argument
roots. Without that proof, the existing closed-use check governs the call as
a prefix occurrence. Planning and verification read the classification from
before logical fusion so the published argument ownership can be replayed.

Fixtures exercise nested calls with captured and explicit receivers, distinct
argument side effects, changed method properties, and exceptions. Scratch
probes cover multiple earlier calls and a retained result. A further operator
wrapping the inner call before a later selection still needs composition in
this proof. Existing call indexes and corridor traversal bound the added work
to constant checks per visited nested call, with the existing use index
providing the earlier operand lookup.

## Literal construction inside an assignment value (2026-11-24)

The assignment census ignores only the verified construction's destination
occurrence for the exact allocation. A key, RHS, staged write or independent
read of that allocation still counts. The assignment proof then requires the
same canonical value at the store and its consumer, with successful store
execution preceding the consumer. Object definitions are indexed once and
array steps reuse their existing destination ownership index. The added
checks are linear in operations, definitions and uses, with a temporary
operation-indexed table only when there are native object definitions.

An independently verified native literal interval can feed the exact RHS of
the assignment expression. The enclosing phase composition matches its
original events and exception state at that operand and replays the callee,
assignment and call in source order. This also permits a checked lexical
load as the assignment base when its original load and guard fit the same
proof. Additional external observations still require separate materialization
or a stronger evaluation proof. Tests cover effectful field preparation,
named and computed setters, closure capture, iterator spread and abrupt exits.

An initialized lexical guard can share its verified read's original literal
membership. The event view resolves that exact read using the cell
initialization proof and retains the guard's Commit and throw exit. The arm
proof still checks complete coverage, the original phi observation, normal
order, and handler staging. A real TDZ check or an independent arm effect
cannot be discarded by the initialization proof.

## Discarded expression results inside native fields (2026-11-24)

An original getter or call may execute as part of a field value even when
the field stores a different, already available value. The ordinary operand
schedule records runs of discarded expression roots by their effect clock.
A native construction extends its allocation interval through a run only
when that run begins at the current field boundary and has no intervening
unowned event, environment change, phi copy, or control split. The ordinary
operand scheduler then consumes the complete allocation and field interval at
its exact use. Existing field-prefix syntax sequences the original roots before
the stored value, preserving the callee getter, receiver, and field order.

Replay verifies each field's ordered prefix roots, no external value
observations, and each subtree's lower boundary in the original corridor.
The forward event walk consumes every effect exactly once, and tree validation
checks the original operation at each comma expression. The builder tracks
the start and end of a run without rescanning it at each attempted field. Each
accepted root is recorded once, for linear additional time and scratch space.

A discarded expression compiled into a decision whose join lies inside a
staged field needs a control-flow certificate. Effectful computed key coercion
and fields with inferred names also need their own ordering checks before taking
a prefix. Fixtures cover runs of more than one expression, multiple separate
literal arguments, retained input identity, getter replacement, and exceptions.

## Nested staged literal operands (2026-11-24)

The forward operand schedule indexes pending fields by their original
construction owner. Each field advances the construction's cursor only when
its source operand starts at the next execution boundary and the original
field write and exception state agree. At the final field, the verified span
becomes available to its exact argument use. Enclosing fields reuse this span
in the same walk at any nesting depth. Publication independently checks all
requested spans and replays the selection paths before committing the updated
placements and object views. Catch-local staging still needs a representation
of the completed value and its handler boundary.

In the selection-prefix phase, a retained non-undefined alternate may
participate in a nested selection if the merged value flows into an original
staged field. A reverse-use index follows live phi inputs and effect-free
identity copies once per value. This bounds discovery to linear time and
temporary space in the visited values and uses. It proposes candidates for the
existing branch, edge, use and scope proofs. These checks depend on value flow
and execution order across copies and blocks. The fixtures cover multiple
levels, fallback values, method replacement, suspension and abrupt exits.
Some sibling calls in a single field still require an earlier operand grouping
proof. The 100–201 level results confirm span reuse across depths. Preparation
time grows faster than linearly on this input family in both builds.

## Eager expressions consuming staged field selections (2026-11-24)

Selection discovery follows live operand uses from actual staged field values
through the existing eager-expression classification and original phi inputs.
The walk uses one visited entry per value, scanning each reached producer's
operand list once. This also admits direct conversions and reads that have
observable effects. The selection and expression schedules independently prove
availability, exclusive ownership, exact order and exception edges before
consuming a candidate. No specific coercion, field name or result type defines
the supported path.

Use-site snapshots have one execution owner in the ordinary block and lazy
decision emitters. Both register the producer's expression while the exact
operand occurrence emits the save. Independent tree verification still checks
the save and its origin. A native derived-receiver trace retains its existing
root rule. This covers a getter used later in a short-circuit operand without
turning the saved read into a second expression statement.

O0 can close an inner conditional at a separate phi and forward that value
into the enclosing phi. Discovery for same-join branches cannot represent this
layout. The normal-flow forwarding certificate provides the model for owning
the actual outer edge use and verifying all effects between the two joins.

## Completed selection values inside lazy predicates (2026-11-24)

A branch arm can reach another predicate through one or more complete value
selections. Discovery visits the original path, skips each complete selection
only to its verified join, and follows the selected value's unique use to the
predicate that consumes it. A completed selection may participate only once
in a candidate arm family. The control adapter then checks the same headers
and continuations. The effect and exception proof includes the predicates of
nested arms in the enclosing invocation's dependency group, while independently
owned retained roots keep their execution scope. Only an exact selection
transport is omitted from the predicate's separate prefix roots.

Tests cover distinct comparisons, three alternatives, loop iterations, a
capturing closure, a suspended test, and a catch. Both O0 register copies and
O2's direct phi uses are exercised. The same proof applies to longer chains
subject to work and memory limits. A predicate receiving independently selected
operands through a longer arithmetic tree still needs a composed interval
that attributes every operand and effect to its corresponding use.

## Catch snapshots around a selected eager operand (2026-11-30)

A member Reference, preceding arguments and a later predicate can throw with
one live catch state before normal transfers on a selected edge. An eager
consumer of the selected value can have a distinct state at its coercion or
invocation. The existing corridor checks the Reference and the exact input
occurrences in evaluation order. It checks prefix throws against the member's
snapshot and checks the later consumer and invocation for the same dispatch
and slot values. An already inline member base keeps its existing expression
owner. Its exception and slot equality are checked with the rest of the
prefix.

The existing exception copy group records the first late operation and when
its shared write executes. The selected value's normal transfers establish a
retained value. Its final eager input can sequence those transfers, the
snapshot write and the saved result. The source verifier checks the actual
child occurrence and verifies the reaching definition at every original
throw, still using the original operation and edge identities. This proof
uses the existing ownership and effect indexes. The extra tail index has one
entry for each nested staged selection.

The supported placement requires a retained selection result and a source
boundary after eager inputs. The current direct consumer route stages its
call at the selected argument before only already available or effect-free
later inputs. The nested route stages the last evaluated input of an eager
consumer and proves an inert corridor to the invocation. Branch-local throws
after a changed catch value require their own checked stage. A retained late
save without a materialized selection result and a separately evaluated left
operand of the later expression still need source placement proofs. The
compiled comparison covers direct and nested use, with failures before the
decision, during conversion and during invocation.

A shared catch save can also use the earlier input of a storage copy
when the original result is unavailable at the entry. The existing copy
equation checks that the wire operation is pure and preserves the value
domain. The input must be retained and available at the entry, and the entry
must dominate the copy. This forces every reactivation reaching the copy
through the same save. The original raw copy, group signature, handler and
exception edges still drive coverage and independent source validation. The
rule uses the same dominators and retention facts for direct and split
copies. A source created later, a differing snapshot, and a changed physical
assignment in the proof retain the existing refusal.

## Discarded results in an eager call operand (2026-11-24)

An invocation can evaluate an expression after acquiring its member Reference
and before consuming a separately available argument value. The ordinary and
phased operand schedulers extend the argument interval through consecutive
ordered roots with no observable result. The certificate names the exact
argument occurrence and all original operations. Single-path execution and
copy boundaries are checked by the existing corridor, and the phased scheduler
checks the original throw dispatch and catch snapshots. A synthetic sequence
expression executes the roots before yielding the original argument value.

The forward replay checks that the argument intervals still concatenate in
source order, each discarded root is visited once, and each emitted sequence
element corresponds to that exact operation. An effect-clock index avoids
walking earlier roots for every argument. Tests exercise multiple roots and
arguments, retained values, an effectful following argument, getter replacement,
computed references, loops, closures and suspension with a catch. The certificate
currently covers ordinary register arguments. A discarded predicate normalized
to branch edges needs an independent proof of equivalence at its join.

## Async settlement tails and projected statement effects (2026-11-30)

The terminal-copy proof accepts register-only copies that execute between
settlement and the return carrying its accumulator result. No branch or
handler may enter the copies or the return. A candidate can exist with or
without a private Promise-register alias, await or preceding exception
handler. The completion normalizer discovers candidates in its existing
register scan and uses the same relocation for removed instructions.

Nullish projection retains the owner of a complete expression statement.
Copy and lifetime analysis can omit that statement after the optional
reference was selected. The printer uses the owner's existing binding
projection, including its assigned temporary lifetime and statement origin.
A detached expression uses its own expression proof, and a nested statement
program still requires its normal-completion certificate.

## Elisions in fixed-index array literals (2026-11-30)

A fresh array with independently verified own-index definitions admits
elisions between present elements. LiteralPlan still checks ownership,
non-observation, RHS execution order and strictly increasing legal array
indices. The existing property arena stores only present elements and their
gap counts. Its size is proportional to the buffer and successful writes
regardless of the length of the array. The printer charges each emitted comma
against the usual output and work allowances.

Structural verification checks the total gap count, every property's
position and the integrity of the buffer prefix. Operand verification checks
each such position against the actual original numeric store. A duplicate
or descending write still needs separate effect-order proof. A write at
UINT32_MAX is a named property and cannot extend array length. The argument
carrier routes remain dense because expanding a sparse carrier could lose
reads of inherited indexed properties. Staged construction and array spread
still need their own cursor and effect proofs.

## Completion of private indexed arrays (2026-11-24)

The owner of initialization can be the array's final own index definition.
Once `LiteralPlan` proves a dense private construction through that definition,
the logical interval proof can end there even when the finished array is later
observed more than once. Nested construction ancestry still requires the exact
stored-value occurrence and a compatible execution domain. The interval proof
checks each operand, selection and original effect before publishing the native
array expression. A call with a sole argument use can still have an intervening
member read. If the consumer interval cannot absorb the construction, the same
proof ends at the final definition and preserves the later member read.

When the existing delayed array plan owns the final definition, the independent
logical replay checks the exact inline RHS owned by that definition. Earlier
elements still require an available retained value in that plan. This preserves
the ownership of a nested expression's existing effects and catch dispatch.
The construction census and interval indices are reused. The earliest selected
field offers at most two boundaries for one aggregate with a sole consumer.
There are no added branch-count, element-count or source-name prerequisites.

API 12/18 O0/O2 tests cover nested values, loop reentry, separate observations,
single late consumers, closures, catch, suspension and inherited index setters.
An array with an iterator spread after a selected nested object still requires
composition with the array cursor and iterator proof. A staged object spread
before a selected field also has a separate literal admission gap.

## Native literal before a selected call operand (2026-11-24)

A previous argument can be a complete native array or object construction.
The phased selection proof uses the existing literal reference index to find
the sole external argument occurrence and the operand and definition events
that belong to it. While following the original normal continuation after the
member read, it consumes the complete event membership through the last
definition or array step. The common corridor excludes new entries and edge
copies, and original throw sites must keep dispatch and local staging.
Completed arguments and predicate prefixes still satisfy the source operand
order check. This also preserves the identity of an acquired member when
evaluating a literal changes the member on the receiver.

The index lives only in the selection proof and builds lazily once per replay.
It uses allocation identity, exact use and original event membership. The
temporary reason used by the original phased schedule retains the private
definition bases in its use census. `LiteralPlan` verifies the canonical
allocation order used to look up this original classification. The event
walk adds constant work to each visited operation. Nested construction,
ordinary own definitions, iterator steps and object spread use the same event
check. Suspended elements work when the corridor verifies their original throw
state. A suspended arm of a conditional operand still needs its own complete
selection and continuation proof.

## Nested conditional arms with original parallel copies (2026-12-01)

A partial inner selection is eligible only through an enclosing selection
that proves the complete arrival coverage. The original normal leaf edges
retain their parallel-copy bundles. The emitter and tree verifier visit
the same direct leaf bundles and delegate the other arms to their already
checked inner selections. Predicate prefixes account for every retained
read in the bundle.

One destination may contribute only exceptional Phi reads while another
supplies the argument. The existing operand ancestry can defer that
auxiliary destination only after its live uses agree. The sparse per-value
memo avoids rescanning its use chain. Competing ordinary observations still
require separate proof. API 24 O0/O2 tests cover receiver and fault order,
parallel-copy state, and three- and four-path conditional composition.

## Captured entry frames for independently read class members (2026-12-01)

A normal family descendant already lends its proved creator's local frame
prefix to exception-environment demand analysis. An independently read
ordinary class member has the same VM capture obligation. The reader now
uses the checked class occurrence to provide that prefix after matching the
file, record, creation operand and original location. For phased creators
it uses the existing Before/Commit class point. Demand analysis can suppress
an unobserved difference in frame ancestry after iterator close once every
executed pop has a physical frame. Native capture binding still checks each
observed slot.

This is an input correspondence fix. The same demand analysis covers a
regular or nested class, instance or static member, sync and suspended
execution, and different abrupt completions. Insufficient creator ancestry
and paths that observe differing cells retain their original refusal or
partial output. No new frame graph, representative edge, or source
storage is needed for this case.

## Observer-free exceptional suffix during lexical frame renewal (2026-12-03)

The input demand proof can accept a mismatch at an exceptional join and still
need renewal at an earlier live lexical binding. Renewal now consumes the finite
pop-demand certificate from that input analysis. The original exception edges
remain available to scalar and completion analysis. Renewal checks every edge
of a suffix that loses current-frame identity and each later entry into it.
Every arrival supplies the required number of frames. A current-frame
observation, frame installation, or pop that cannot be supplied still fails.
The working projection keeps reachability for scalar operations while keeping
the frame identity absent. Its verifier checks that distinction.

An excess frame cannot be forgotten if any downstream lexical use, closure
creation, or suspension observes the current environment. A finite, observer-free
suffix can keep arbitrary scalar effects, catch staging, and rethrows, subject
to their independent original control and exception proofs. Exact active
lexical reads and loop frame generations still use the existing binding and
renewal rules. Pinned compiler O0/O2 variants add a captured outer frame
independently of the inner register assignments. This changes only the frame
availability obligation for the suffix. Fixed tests also cover independent
catch rejection, insufficient physical depth and equivalent graph splitting.
The existing demand, original adjacency, and typed semantic effect checks
govern all such variations.

## Computed object methods and property installation order (2026-12-04)

`FileBuffer` stops at the computed `stownbyvaluewithnameset` after a real
`definemethod`. `file_stream` stops at the creation-context check for the
same pair. The existing member discovery owns the fresh method's exact
home and unique installation. Generic function-value naming proves its own
computed keys, but a home-bound method cannot use that standalone function
form. O0/O2 ordinary and buffered methods reproduce the common missing
computed-key ownership. Named methods and ordinary computed function values
serve as the baseline controls.

The member site retains the original key use. The literal plan checks key
availability, effect order, capture/handler context and the necessary nested
operands. A key captured before allocation retains its normal SSA use and
source binding. An unknown key can alias an empty or named key, an accessor,
or another computed occurrence. The descriptor-order verifier therefore
requires the real installation order on that whole object. Other objects
keep their established named-property ordering rules. This extends the same
descriptor events and source projection. It requires no extra graph solve.

Native syntax converts the key before creating the method. The pinned
`RuntimeDefineMethod` creates a private method, sets its length, and retains
the proven home, lexical environment and module. It executes no user code.
The existing name-setting store converts the key once before defining the own
property. The finalized source graph gives that conversion its own throwing
event and checks both outcomes and the native definition completion before
replaying the bytecode installation. `computed_object_methods_source_test`
varies property collisions, prototype-spelled keys, and exceptions from
conversion with an identical payload. The saved-key variant changes a live
source between the original read and conversion, so moving the former into
the member syntax would fail. `object_property_order_test` rejects swapped
events that would pass a per-static-key comparison, and
`object_installation_flow_test` rejects an altered conversion target or effect.

V10 retains the existing approved Ark numeric name difference. Arbitrary
method homes and object `super` still require an independent receiver and
home-object proof. Computed accessor pairs have a separate shared-conversion
obligation and gain no permission here. The byte-for-byte [package comparison](../../../artifacts/decompile/worker-46efcc39-file-buffer-release/summary.log)
and [published-source behavior](../../../artifacts/decompile/worker-46efcc39-file-buffer-release/real-behavior.log)
cover the two recovered records and check older outputs on the same input.

## Live frame selection on finalized exception ports (2026-12-04)

`BatchOperation` has two async members with the same refusal after
`EnvironmentFrames`, `ResolveFrameReads`, and `RecordCloseFrames::Prove`
have already checked the two candidate declarations. A removed initialized
guard has a typed exception route and a checked lexical read, with no separate
action for the guard instruction. A module load and its guard can also share
one checked `GetValue`. These facts apply to direct, forwarded and iterator
exception routes. An await rejection then crosses the same concrete catch
boundary via a resume-throw edge. Treating that edge as ordinary leaves the
selector set with the wrong original state at an observed catch read.

The existing `PlaceFrameMarkers` traversal uses the finalized projection's
original route, evaluation occurrence, and active edges. A checked lexical
read outside the affected frame observations can contribute its exact throw,
or its proved initialized completion. If the read is itself an affected
frame observation, neither cell supplies a proof for the other. Composed
actions borrow the retained exception evaluation for that raw exit. A single
ordered sweep rejects aliased native ports with differently selected original
exits. The selector continues to check the same source owner, active path,
and every observed `GetValue`. No new topology, persistent index, or solve
is involved.

`record_close_frames_test` checks synchronous and resume throws, direct and
composed ports, a wrong exit ordinal, a wrong Before, different frame
memberships for one port, and a guard with the wrong target. It preserves the
earlier negative case where a reset leaves stale state at a later read.
`lexical_close_reentry_test` covers prior O0/O2 control and capture cases.
The [published-source oracle](../../../artifacts/decompile/worker-46efcc39-frame-release/oracle.log)
checks actual synchronous and resumed failures through two async methods,
and observes subsequent writes through an escaping closure. A guard whose
operand is itself rewritten, a distinct `resume.return` transition, or a
number conversion with an unproved selected operand still needs its own
equivalence proof. No general claim is made for those cases.

## Observed parent frames after lexical renewal (2026-12-04)

Repository sample 34, record 592014, retains the other verified members of
`SearchPolymerFileUtil`. In method 592970 the cleanup handler at original
PC 2829 receives both the active loop frame and the invocation-entry
environment. The latter arrives on provisional conversion or arithmetic
exception ports after PC 2738 has popped the loop frame. The environment allocator
also has a resource-only arrival that the existing source contract handles
separately. Cleanup pops at PC 2837 and rethrows. The outer handler at PC
3127 still observes a lexical ancestor through the load at PC 3148.

The original frame solver recorded both arrivals and the creator proves two
entry frames. The representative binding builder retained the
shallower arrival at PC 2829, then fails at the later merge with ordinary
outer-handler arrivals at PC 3127. A diagnostic experiment retaining the
deeper arrivals instead finds a different conflict at PC 2829 between the
original and renewed loop-frame allocations at PCs 2505 and 2809. Feeding
that second representative constraint to the existing renewal solver found
one renewal, one reset slot and one carried slot. When replaying all original
arcs with the resulting topology, the alternative state reaches PC 2117
with multiple parents through the outer handler and a backedge. The existing
two-way frame selector needs a fixed parent on each side of the read.

The exact predecessors at the later join distinguish an ordinary catch
from PC 2100 and a rethrow from PC 2840. The latter relies on the PC 2741
conversion failure. The original scalar SSA proves that PC 2741 reads a
non-NaN Number through the initial assignments and every loop phi input.
The PC 2743 update has the same proof. Both inactive exception ports are
therefore a value-domain issue upstream of frame binding. The existing
phase preparation borrows the original value proof, including any already
computed for named TDZ and physical frame preparation on the same graph.
Only a remaining refusal after the established environment, renewal and
representative-binding routes can open a numeric retry. It refines
exception ports for the relevant handler in the owned
working graph. The source, original successor ordinal and catch identity
are retained. The register SSA is rebuilt once after the topology edit and
the final source input verifies the operand and handler evidence. The frame
and renewal owners run their usual checks on the working topology.
If the operands fail the Number check, the refusal retains its original
evidence. Both consumers share a single raw solve for the unchanged SSA and
graph. A successful original environment or frame binding runs no numeric
retry. Checking for candidate ports happens after the original routes refuse.
The five changed complete modules from the earlier retry order retain their
original source and position maps under this gate.

An independently compiled async static method with an escaped capture
from a counted loop, an enclosing `finally` that increments a parameter and
an outer `catch` that reads a captured variable reproduces the frame-join
refusal at O0 and O2. Moving the `finally` inside the loop body recovers
both variants. Nesting a second copied `finally` around the return also
reproduces the refusal. Replacing the incremented argument with a proved
Number restores the O0/O2 variants with both direct and copied counter
captures. Node compares successful completion, early return, synchronous
throw and rejected promise, including escaped callback values. The original
try tables put both an `inc` and an ordinary call on the same catch entry
in each of these four builds. An object
conversion that invokes `valueOf` keeps its original exception paths.
A subsequent BigInt and Number addition remains outside this unary rule.
The shared proof covers different scopes and static layouts when the raw
operation sees a proven Number on every incoming path. A method with real
varying parents or multiple dynamic frame activations still needs its
separate binding and activation proofs.
[Outer handler path witnesses](../../../artifacts/decompile/worker-search-polymer-pc3127/entry-paths.json) ·
[Original numeric operand facts](../../../artifacts/decompile/worker-search-polymer-owner-facts/operand-facts.log) ·
[Checked port probe](../../../artifacts/decompile/worker-search-polymer-proven-numeric/proved-numeric.log) ·
[Original arrivals and representative-binding probe](../../../artifacts/decompile/worker-search-polymer-d318-view/trace.log) ·
[Opposite representative and renewal probe](../../../artifacts/decompile/worker-search-polymer-d318-renewal/trace.log) ·
[Original-edge transition probe](../../../artifacts/decompile/worker-search-polymer-d318-composition-checked/trace.log) ·
[O0/O2 regression](../../../tests/integration/renewed_frame_join.mjs) ·
[Compiled variants](../../../artifacts/decompile/worker-search-polymer-d318-finally-variants).

## Retained prefix elements across a normal control join (2026-12-01)

A counterexample to the original direct-phi opportunity is a prefix array
element whose SSA value is a nested object. Its fields evaluate a selection,
but the operand's definition is the allocation. The array motion analysis
uses an existing predecessor census and dominance order to identify a join
after allocation and before a prefix definition. The join proposes retaining
element evaluation at its original sites. A real merge may have arbitrary
pure block splitting before or after it.

Motion still proves the same private allocation and constant own-index
writes, the first spread/observation frontier, operand availability, execution
count, and the excluded resource-failure assumptions. A later dominator position
alone provides no movement permission. Writes after the spread and phased
exception paths need their existing independent proofs. Evaluation can now
reuse a completed object as an available operand when the private prefix
moves. Direct phi, nested objects, optional fields and multiple prefix writes
share the same motion and ordered publication checks.

Publication swaps only edited operation storage and block ranges and remaps
operation IDs. It borrows unchanged edges, values, use chains, origins and
input correspondence from the unpublished method graph. The independent
availability verifier still checks the candidate. An inverse ID map restores
the original revision and operation order on failure.

## Buffered array parameter defaults (2026-12-01)

A verified signature can allocate a buffered array with a fresh identity on
each invocation. The original allocation and caller exception remain checked
by the parameter expression proof. The existing file constant resolver groups
pool uses across the signature and residual body. Primitive buffered entries
are ordered values; holes, dynamic initialization and unsupported entries
retain their separate proof requirements. Equal buffers share immutable
evidence while each evaluation owns distinct syntax and a distinct original
port. Later validation checks the expected content and the exclusive array
elements. Parameter initializer execution uses its own caller scope so normal
body array conditions retain their existing exception model.

## Native object fields inside array initialization (2026-12-01)

The array planner already owns each private spread, cursor effect and element
definition. Object verification borrows their allocation-to-definition
extent in its existing interval stack. An array enters an enclosing object
through the same exact operand ownership as other field values. Within that
array, an object can keep its own definitions while the array replay proves
the actual element and producer chain. The enclosing interval still verifies
completion order and catch compatibility. The array replay independently
checks exact use, execution order, catch state and escape, including candidates
whose projected ownership survives storage pruning.

The inner final definition must execute before the enclosing interval closes.
This uses the existing effect-order query. The extent keeps its original
event IDs and adds no graph, adjacency, or owner table. The existing native
interval verifier still has limitations when it cannot place an object with
staged definitions. API 18 O0/O2 differential coverage exercises alternating
depths, an inner spread, catch and shared object identity. An accessor and an
optimized phased case with a compact call-based construction still require
array replay to consume staged object definitions. They remain explicitly
refused at the array use check.

Array replay now gives the anchored effect-order query the existing checked
receiver-guard sites, like object and predicate replay. A discharged VM
check adds no language effect between nested array operands. Explicitly
anchored checks retain their original event positions. Availability,
iterator effects, catch state and unproved receiver checks still use their
existing obligations. The same rule covers constructor operands, nested
fields, multiple spreads, branching super calls and local catch handlers.

The array replay also keeps its selected operand occurrences in their
original eager order. A selection ends at the verified join. Another
operand can then evaluate before the enclosing operator commits. Both
logical candidate construction and verification borrow the array's recorded
use order to attach the selected interval before that sibling. Exact
coverage, unique use, and exception checks still apply. Optional and
conditional operands nested inside an ordinary operation, including a
later spread or a throwing conversion, need no new structural route. A
staged private object's field definitions still need one published owner
across the existing object and array routes.

A staged object's definitions can join an enclosing array when the array
owns the exact use of the completed object. The literal plan still proves
the private staging interval and field correspondence. The enclosing
array checks each field's original key and value, unique external use,
full operation order, and catch state. The literal event view supplies the
same definition owners in normal and phased evaluation. Statement lowering
keeps using its own proof for unowned objects, including externally observed
instances and staged indexed arrays. The source verifier still checks the
actual property or array element carrying each original event.

An array operand can include a checked logical left input before the
selection that produces its final value. Reuse the logical continuation
and its exact incoming keep edge. Each intermediate region remains
subject to the ordinary single-use, effect-order and keep-edge checks.
Only the complete operand interval advances the parent array cursor. The
reverse lookup is built on demand over selection ordinals. Tests exercise
nullish, and/or, multiple fields, and 200, 201, 400 and 800 operands. A
value that is only tested without a keep edge needs the independent
snapshot proof for those observations. The same checked array operand
also supplies a local ownership seed for the shared-phi truth projection.
That projection still requires the original complete truth partition and
exact retained incoming use. Unrelated branches, escapes and observable
events retain their own execution owners.

An enclosing member reference can borrow the full evaluation interval of
an array argument after the array planner publishes the exact selection
and its operand occurrence. The existing literal event owner connects staged
fields and nested allocations to their argument. Replay attaches each selected
interval once at the branch and checks that all original array events occur
within the reference. Its original callee, receiver, effect and exception
checks still apply. Separate array arguments can each publish a checked
interval. Early materialization and externally observed arrays still keep
independent evaluation. Tests exercise O0/O2 member getters and receiver
identity, nested fields, argument order, iterator mutation, and fault order.
Explicitly caught O0 calls with the same array expression still require
phased argument composition.

## Exception scope of an incoming phi expression (2026-11-24)

An inert normal continuation can leave a protected body or handler before
the incoming copy. The phased planner reuses the verified instruction scope
at the producer, its terminal guard or literal event, and the source of the
copy edge. If an ordered producer would cross that boundary, its evaluation
stays before the copy and its result is transported normally. The scope index
is borrowed from the original body and each candidate adds constant work.
Existing inert-tail, effect-order and availability checks still apply.

The tree verifier checks the scope at each ordered expression's actual
source placement. A native control construct can place an operand in its
original scope even when the physical incoming copy is outside it. At the
planning stage, the raw instruction scope can conservatively retain a value
as a statement before native iterator or conditional ownership is known.
Improving that presentation requires the same verified scope projection
that the tree uses. Bytecode tests vary copy and block splitting inside and
outside both protected bodies and handlers, and reject the misplaced getter
through both scoped planning replay and actual tree verification.

## Published staged literals in argument composition (2026-11-30)

Argument composition consumes a staged object's full interval only after the
shared object projection publishes its final definition. Discovering another
valid interval during argument indexing cannot authorize moving its allocation
or suppressing the individual writes. New proposals still use the existing
transaction for the interval and its consumer. The replay keeps independent
observation, effect-order and catch-state checks on the published interval.

The phased expression verifier uses that publication when it encounters the
base operand of a staged definition that has become a native initializer.
`VerifyLiteralPlan` matches the definition to its original allocation and
the object replay proves the initialization interval. The implicit base adds
no source evaluation beside the later use of the completed object. Explicit
keys, RHS operands, effect intervals and catches retain their checks. This
lookup adds no graph, ownership index or additional solve. The API 18 O0/O2
constructor cases cover an earlier argument, nested object and array values,
nullish field selection, and abrupt completion during construction.

## Nested handler tails at a protected boundary (2026-11-24)

The encoded dispatch interval may end before the lexical end of a nested
catch. Accept the extra tail in its enclosing protected body only when
every instruction in the crossed interval is effect-free and cannot throw.
The enclosing handler's entry and full extent stay fixed. The original
exception edges and reachable normal entries are still replayed. The later
control proof owns the actual completion of the catch, including a jump to
an enclosing loop header. The first crossing builds one instruction-effect
prefix index, so each subsequent tail query takes constant work. Coverage
includes inferred and recorded handler lengths and effectful tails that
must retain the crossing-scope refusal.

## One member preparation through class-self recovery (2026-11-24)

The deferred class-self proof and the class tree previously read the same
member occurrences into separate families. Reuse the creator's prepared
families when the module input and read policy match. Capture binding uses
the real creator, including the current normal module parent after a move.
Scope and enclosure replay examine the original graphs and relative family
owners before owner placement. The common nested owner walk then attaches the
already prepared descendant classes and the shared name reservations.

The creator continues to own the charge for the retained families and the
class task pays for its new bindings and layout. Tests count actual reads
and compare execution with async methods, nested classes, closures and
accessors. Retained input memory is charged through the creator's lifetime.

At late capture binding, synthesized initializer locals may have the same
spelling as an already resolved outer binding. Reassign the local's `NameId`
using the existing name arena and keep all `SymbolId` references and capture
targets. The independent lexical check still proves visibility for each read.
Native class names and actual module aliases remain fixed. No graph construction
or new admission rule depends on a name prefix or register allocation.

## Effects before a composed consumer (2026-11-24)

The phase predicate index still proposes prefix ownership through canonical
uses and selection enclosures. Its order replay keeps foreign composed
operand events at their original occurrences, even if their final expression
root executes after the test. A retained value before such an event continues
to use its original binding. The same dominator, availability, effect and
catch checks govern the surviving suffix. Marking composed roots and exposing
their occurrences adds linear work and storage to the shared index.

A standalone checked module read can retain its original exception saves when
the raw spill occurrences differ. The module catch verifier checks the
copy-only interval and the corresponding saved values at both ports. If the
pair joins a larger expression, every throw must still match the shared save
at the new entry. An identical original snapshot continues to use the
existing shared representation.

Sequential replay budgets remain bounded by their live storage. Each proof
pays its full work charge. Temporary selection and composition checks release
their storage before the next proof. A result-save retry retains its published
schedule and drops its proposal before replaying the full evaluation plan.

## Evaluation assembly and independent replay (2026-11-24)

The assembly scope owns its temporary indexes, scheduling snapshots and
proof scratch. Independent evaluation verification runs after that scope
ends. It receives the original allowance minus the surviving plan storage.
The census includes guarded reads, Hole transport, concurrent completion and
all template-site vectors. Work is cumulative across assembly and replay.
This applies to the original plan and every retry without weakening the
iterator, Reference, or exception proof.

## Composed exception saves across iterator close (2026-11-24)

A checked exception save can cover several throwing operations inside one
source expression. Iterator-close projection counts all raw ports of that
group in one pass. It can reuse the group's Before point when each port
enters the same close protocol and requires the same ordered writes to
retained slots. Each operand must be available at Before. A partial group
or a differing write leaves the original plan intact. Independent tree
replay still checks the reached definition at each original throw.

An implicit iterator step runs once more on ordinary exhaustion. A pure
copy of the current header phi that commits within the current activation
and dominates the advance can read the source phi binding. The normal
parallel edge copies already update that binding on reentry. The SSA
availability proof accounts for uses downstream of the advance and after
exhaustion. The entry is reachable without the copy, which prevents a
prior activation's copy from supplying a new iteration. Planning and
verification reuse the dominance evidence from their own phased-value
checks. The index is sorted by header and looked up once per eligible copy.

The regression exercises empty and repeated iteration, nested optional
members, a preceding loop, several throwing operations in one expression,
setter and getter failures, and exceptions from close lookup and invocation.
Sibling loops and early returns in a second record validate that the selected
binding follows the current iterator activation.

## Catch scope and iterator exit copies (2026-11-24)

The Catch phase identifies the lexical handler even when its accumulator
has no live uses. The binding plan checks the language domain only when a
verified use actually reads that payload. Handler scope, dispatch and
completion replay still use the original phase and edge identities.

A certified guard bypass preserves the pending transfer. Its normal exit
participates in the same copy comparison as a missing return method or a
successful object result. The exit must cross the verified close boundary.
Its normalized writes and destination must agree with the transfer's other
outcomes, and the independent recovery still checks close activation and
exception priority. Multiple outcomes may name the same original edge.

## Checked lexical reads in call prefixes (2026-11-24)

The verified load and TDZ guard represent one lexical read. A call's
selection prefix can own that read when its original interval visits both
members, the guard has the call's dispatch, and neither member has a local
stage requiring its own source boundary. The producer remains the binding
read. Its guard supplies the abrupt-completion site. The prefix uses the
same corridor and exception checks as other captured operand effects.

Both operations keep their original correspondence. Statement and decision
emission defer to the expression owner, while tree replay checks the
original scopes for both operations against their shared source expression.
The corpus test exercises a captured TDZ failure and a parameter getter
that replaces the saved callee. These paths require the original
member-reference order and receiver even when the optional operand is absent.

## Derived receiver at a property use (2026-11-24)

The phased derived-constructor analysis carries the receiver from the successful
`super` Commit through raw register and lexical-cell SSA. Named and computed
reads and writes use the same typed base-operand proof. The live working use must
retain the original instruction and its effects, and the canonical value must
match the original SSA read. Operand verification then binds the use to the
actual source property and base expressions. Family verification consumes that
one occurrence, including method and revision checks.

A constructor may write an undefined value to a captured cell before `super`,
then store its initialized receiver in the same cell. The reaching receiver at
a later property is independent of earlier writes that cannot reach that use.
Whole-binding and capture checks still apply to uncertified uses. Mixed SSA
inputs, changed occurrences and other homes cannot use this certificate.
The ordinary constructor path uses its existing derived value states to prove
the same exact occurrence. When a method has a retained super property base,
the two routes give operand verification the same kind of sorted UseId span.
It still checks the printed base against original input zero before retaining
the property occurrence for family verification. Combined operations without a
retained base continue through the existing checks.

## Ordinary constructor receiver across capture writes (2026-12-04)

1. **Shared obligation.** Record 742115 / `FileViewComp.mjs` was refused at
   family verification. Original values at PCs 3492, 3511
   and 3541 reached the successful receiver after a captured cell initially
   held an uninitialized receiver. The normal route did not publish the
   individual uses, so family verification consulted a whole-binding join
   that combined the earlier and later values. In the baseline, independently
   compiled normal O0/O2 cases with one capture and with branched property
   reads stopped at the same family check. The phased capture variant already
   published the occurrence.
   [Baseline](../../../artifacts/decompile/worker-fileview-f1dd/report.json).
2. **Nearby uses.** The receipt covers retained typed named and computed
   property reads and writes, including a capture and a later control join.
   Compiled variants exercise named and computed property forms, getter
   observation of an earlier installed closure, parent-constructor failure
   and an explicit replacement receiver. Dynamic-key and pre-`super` checks
   retain their own premises. Uses that have been transformed without a
   preserved original base still require separate evidence.
3. **Prerequisites and counterexample.** The original instruction, effects,
   and live input occurrence must match, and its value must have initialized
   receiver identity at that use. The `derived_cells_test` counterpart with
   a capture-cell overwrite uses another argument as the property receiver.
   The original receiver remains valid for constructor return. The property
   use receives no receipt. The source test compares emitted behavior with
   the original JS in Node for both frontend layouts.
4. **Owner and consumers.** The ordinary derived projection reads the already
   computed register and lexical-cell value states; phased projection retains
   its existing raw phase identity proof. Both carry exact original uses into
   `PropertyReceiver`, which preserves its independent source operand check.
   Family verification consumes those checked occurrences and validates
   lexical home and context there. No new graph or dataflow solve is needed.
   [Selected export and test evidence](../../../artifacts/decompile/worker-fileview-super-final/summary.log).

## Owned argument prefixes in normal Reference intervals (2026-12-04)

1. **Shared obligation.** The local evaluation plan already accounted for a
   discarded getter in the exact later argument of a nested member call.
   The normal contracted interval consumed the argument's value producer
   and missed its ordered prefix when the value was immediate. The outer
   Reference then could not use the nested call's effect interval. The same
   refusal occurred in API 18 O0/O2 comma expressions and O2 lowered
   conditionals with equal branch values. The ordinary-object controls with
   a value-producing argument already passed.
2. **Nearby uses.** A prefix can have multiple side effects, reach different
   arguments in a nested call tree, or combine with an independently proved
   conditional field. The rule follows the exact `UseId` regardless of the
   argument's literal or SSA representation. Phased call prefixes already
   have a separate exception and corridor replay. This change targets the
   existing normal contracted interval and makes no new phased admission.
3. **Prerequisites and counterexamples.** Each prefix inside the proposed
   interval must retain existing operand ownership. The independent forward
   replay must see the prefix before the actual argument at the matching
   original effect positions. Unrelated effects still leave a gap. The
   source oracle detects a dropped getter and a getter moved before its
   inner member lookup. It checks two receiver identities, retained early
   member values, field order, and the identity of the thrown value.
4. **Owner and consumers.** `ArgumentPrefixes` is the existing local
   evaluation result. Normal domain dependency discovery, candidate
   composition and verification consume that result, and the source forest
   and final tree operands keep their existing independent checks. No
   additional graph, ownership index or dataflow solve is needed.
   [Before fixture statuses](../../../artifacts/decompile/worker-46efcc39-email-address-chip-baseline/summary.log) ·
   [After replay and counts](../../../artifacts/decompile/worker-46efcc39-email-address-chip-verification/phase-counts.log).

## Exceptional owner of a nested call argument (2026-12-04)

1. **Shared obligation.** `FilePreview` reaches an optional argument getter
   with the same original Catch and snapshot as its already checked member
   call. `ArmScope` used the encompassing eager root, a non-throwing strict
   comparison, as the catch-state owner. Independent O0/O2 conditional
   statements, return expressions and class methods reproduce the same gate.
   A call that is itself the eager root already satisfies the obligation.
2. **Nearby uses.** The separation applies to a non-throwing eager root
   that contains a checked call interval with a local handler, including a
   comparison within a short-circuit test. Getter throws and method replacement
   remain observable.
   A different expression whose root can throw retains its existing dispatch
   check. A shared handler alone says nothing about the original saved values.
3. **Prerequisites and counterexample.** An explicit prefix dispatch retains
   priority for a nested selection. A staged Reference still uses its callee
   snapshot. With a checked call interval, a local handler, and a non-throwing
   eager root, the arm uses the call's dispatch. Its original catch copies and
   each effect position remain checked. The catch-state counterexample changes a
   local between the callee, the optional getter and the call and remains
   refused. The earlier getter and the argument getter expose different
   states to the same handler. An uncaught nested call supplies no local catch
   state. `STWidgetListItem.aboutToAppear` exercises this boundary by keeping
   its optional resource call in the original `await` expression and position.
4. **Owner and consumers.** The existing CallPrefix proof owns lookup,
   invocation and ordered prefix operands. ArmScope and ConditionPrefixes
   share its dispatch through the same candidate and replay check.
   The original expression root still controls execution and ownership.
   No new graph, lookup table or solve is needed.
   [Selected export and replay](../../../artifacts/decompile/worker-file-preview-reference-final/summary.log).

## Hole comparisons and exception payloads (2026-11-24)

The pinned FastEqual and FastStrictEqual paths compare identical Hole tags as
equal. For each fixed Hole operand, the unequal edge excludes Hole from the
other operand at that comparison. Both operands can supply this fact. A pair
of fixed Hole operands yields an empty payload domain on an impossible
explicit-throw path. The exceptional join still includes every other incoming
payload. Both exception-domain refinements use the same guard derivation and
retain edge dominance, copy identity, and current-activation requirements.

The regression exercises strict and loose equality and inequality, both branch
polarities, and either of two independently loaded Hole operands as the throw
payload. The real `EventReportUtils` loop combines the impossible throw with
genuine outer catch inputs. Compile-time reachability, removal of source-token
comparisons, and lexical TDZ checks remain separate concerns.

## Completed staged literals on exceptional inputs (2026-11-24)

Phi operands read the value on their original incoming edge. The source of an
exception edge is the throwing operation's Before phase. Staged literal
verification therefore asks whether the final write's successful Commit
dominates that read, using the same full CFG as for normal consumers. The
allocation's activation constraints still exclude re-entry before completion.
A throwing initializer can abandon the new object, and its Before phase
cannot use the successful result of the same write.

The real sample has two handlers with three completed-object inputs each.
The compiled regression selects a member value, exercises a throwing final
RHS, catches after the completed object escapes, and observes the replacement
binding on a later throw. API 12 and 18 at O0/O2 use the same proof. The rule
applies to every admitted staged aggregate. Some array layouts still require
additional expression scheduling evidence before source publication.

## Close snapshots at implicit iterator events (2026-11-24)

A native iterator has a source Before port at acquisition. The other implicit
events can share that save when acquisition dominates the event, the original
exception dispatch and close identity agree, and the qualified slot assignments
match. The source verifier reconstructs the reaching definition at each original
throw. An intervening overwrite, a changed loop activation, or a different
dispatch still requires its own proof. A nested iterator event can dispatch
directly to an outer close. Replay checks the actual close entry while keeping
the inner iterator as the owner of the throwing operation. The compiled
regression covers two activations and failures at acquisition, cached `next`,
advance, object validation, `done`, `value`, and close.

## Preserving aggregate operand intervals (2026-11-24)

An aggregate operand includes its full evaluation interval. When folding two
operand intervals into an initializer would change their order, use the existing
staged-literal route and independently verify the original writes, availability,
publication, and exception state. Unordered intervals only request this route.
They do not grant permission to reorder a getter, constructor, or call.

## Snapshot availability after selection projection (2026-11-24)

The first read in the final evaluation order must follow its save on every
executed route. A projected selection can move the original saving read to a
later operand. Reuse the snapshot use order and retention proof after joint
ownership is settled. When a read would precede its save, retain the original
definition and affected inputs. The final verifier rechecks availability.
Compiled bitwise, arithmetic, and loop cases exercise short circuiting,
coercion, throwing getters, and value reuse at O0 and O2.

## Iteration keys through cyclic SSA transport (2026-11-24)

Start at each iterator's successful value read and discover copies and phi
inputs in the same active iteration. Check every original phi edge, including
exceptional ingress. Remove a candidate when any live input lacks that proof,
then propagate removal to its consumers. A cycle can carry the key if it is
reachable from the read and all of its inputs qualify. A different key, a
pre-read ingress, or a value carried across the outer backedge cannot qualify
just because it has the same canonical identity. The two use-list traversals
are linear in values and uses, with the existing memoized phase queries.
Compiled regressions compare plain and iterator loops, catches, completion
order, replacement values, and values retained across outer iterations.

## Nested selections in phased member arguments (2026-11-24)

The existing member-argument ancestry can seed a nested selection with a
retained or evaluated sibling arm. Discovery shares the same ancestry index
with the normal-path census. Publication still requires complete original
phi coverage, compatible catch state, and a reference interval that accounts
for every effect in operand order. Compiled tests exercise optional chains on
both arms of a conditional and the fallback of a nullish selection, including
later arguments and suspension before acquisition of the member reference.
Some O0 layouts deliver the child result through a second phi. That boundary
still needs phased forwarding evidence for the distinct joins and connecting
edge, as well as explicit ownership of any intervening effects.

## Eager operands of phased phi inputs (2026-11-25)

A phi input's placement controls which successful edge receives its result.
Its eager operands retain the same evaluation contract as those of a statement
root or an inline expression. The phased scheduler and verifier therefore use
the existing operand semantics for phi-input owners. For an `await` arm, the
operand must still precede suspension in the original effect corridor, have a
unique source use, and preserve its catch dispatch and snapshot. The resumed
result still needs the original edge and scope proof. Tests split the corridor,
vary the catch target and extra observations, and exercise either or both
conditional arms, nullish fallback, and arguments on both sides of selection.

## Kept phi inputs after selection fallback (2026-11-24)

A native boolean continuation can consume a selected value in its predicate
and supply that same value on a separate original phi edge. The route must own
the continuation for both obligations to hold. If only the predicate fits the
proposed interval, preserve the original selected binding and physical phi
transfer. The route's verification repeats the keep-edge check. Compiled tests
vary short-circuit polarity, control versus eager use, nested optional operands,
evaluation faults, coercion, and O0/O2 register transport.

## Checked lexical reads in selection prefixes (2026-11-24)

The lexical load and its verified TDZ guard share one source read and one
selection owner. The guard's operand is a protocol dependency. Predicate
prefix discovery groups its ordered event with the load, and the phase
interval still visits both original events. Admission queries catch state
and staging at the actual throwing guard. This applies to tested values
inside eager argument expressions even if the read must keep a local
snapshot for several uses. Differential cases exercise escaped callbacks
before initialization, initialized reads, repeated reads, and exceptions
from earlier and later operands.

## Predicate and keep uses during enclosing-arm discovery (2026-11-24)

A selection can transitively supply a later predicate and the original phi
input that keeps that value. Discover this relation from the original use
list before requiring the enclosing Reference's certificate. The same
predicate must own every scalar observation, and the keep must use the exact
original incoming edge. The memoized census only proposes containment;
truth-domain, effect order, and keep-edge ownership remain independent
requirements for publication and verification. A four-term O2 probe still
requires discovery of an intermediate decision before it can use this proof.

## 自然耗尽路径上的求值和边复制（2026-11-24）

当 `for…of` 的自然耗尽和显式退出最终汇合时，按原相位顺序记录自然耗尽路径
上的纯值快照和 φ 边复制。原图上的可达前驱证明该段路径只有耗尽入口。快照在
其原始边复制前求值，`break` 经过原有的关闭和续接逻辑，绕过这段路径。
树流校验逐项重建快照来源、目标绑定和边复制归属。该证明允许任意数量的快照
和退出路径，当前覆盖单后继的耗尽续接。存在内部条件分支或可观察求值的续接
需要独立的控制归属和效果顺序证明。

差分覆盖 API 12/18 O0/O2、循环携带值、交换、空迭代、多次推进、不同的
`break`、循环入口旁路和关闭失败。基线的 O2 探针可复现相同的拒绝。

## 类缓冲区的字符串键与运行时方法名（2026-11-24）

类缓冲区的属性键和模板方法的运行时名称分别取证。Ark 前端
`Helpers::GetName` 为标识符键推断名称，非计算字符串键的方法模板可以保留
空名称。运行时 `ClassHelper::CreateJSFunctionFromTemplate` 按缓冲区键安装，
`JSFunction::NameGetter` 从模板方法读取名称。经过模块封闭检查的默认导出
可以强制保留引号，并由现有 ArkTS 制品标记承载重编译要求。

API 12/18 O0/O2 往返逐项比较键、模板名称、形参数量及原型和静态成员的分界，
覆盖点号、空格和需要保留引号的普通标识符。普通有名方法作为同类对照。计算键
和不同的非空模板名仍需要各自的安装或名称证明。

## 穿过子 try 的循环退出（2026-11-24）

循环退出和外层 try 的正常续接可能抵达同一个原始目标。子 try 记录最终续接
之外，还保留外层单一正常出口的边界。投影按 try、保护体或处理器及原始目标
合并空出口，保留此前每条原始边的操作和 φ 复制。这样优化器沿某条退出路径
插入寄存器传递时，等价边仍能在同一循环出口汇合。独立的控制和树流校验仍
检查循环范围、异常范围和实际转移。多个普通出口继续由各自已有的标签承载。

O0/O2 差分覆盖自然退出、一次和多次嵌套的中途退出、原异常和处理器重抛。
在内层 catch 增加 break 的 O2 试验仍在更早的异常区域重建中拒绝，证据见
`build/review/tiny-navigator-ordered/catch-break-probe.log`。

## 条件计算属性的构造归属（2026-11-24）

独立证明属性键表达式的求值与 Ark 在属性定义相位的键转换。新建普通对象
无提前逃逸时，条件键或值的唯一观察可以成为原始定义的跨块操作数候选。
该候选必须由完整构造域提交。构造校验覆盖原始入边、构造顺序、所有定义
和对象的实际消费。静态已知原始类型的键沿用可移植输出，可能触发用户代码的
键转换用现有 Ark 原生求值顺序标记表示。暂存的计算定义必须由原生构造完整
拥有，确保自有数据属性的创建语义。

跨块候选限于需要原生构造证明的计算数据属性定义。普通暂存字段继续使用
现有可用值和快照证明。直接保留入边和分别选择键和值的 O0/O2 回归覆盖
寄存器传递变化，桌面 Ark VM 检查动态转换与异常顺序。带用户 catch 的
条件计算属性仍需补齐求值归属证据。

## 条件实参的多项 φ 传递与异常状态（2026-11-24）

成员引用分析从原始实参使用定位选中值。同一入边的其他活跃 φ 继续使用
已有并行复制证明，包括复制环的临时保存。每条原始分支执行完整调度后，
表达式读取该入边写入的实参绑定。只允许将无可观察事件、且读取已有稳定
位置的表达式移到多项复制调度中。

同一处理器可收到不同的快照。成员读取前保留该读取的原保存，合并后的
普通定义跟随实参分支，调用前快照随后保存，最后读取已选的实参。恢复
流使用原调用的 Before 事件核验后置保存的执行次数和到达定义。O0 的
透明实参传递沿用实参所有权，O2 的独立局部快照沿用普通定义所有权。
两个阶段均在同一原始异常分派下验证。

API 12/18 O0/O2 差分覆盖多项活跃传递和多个求值及异常路径。当前尾部
表示适用于位置实参和无可观察后续求值的调用。仍会抛出的后续实参和嵌套
多输出条件域需要独立的尾部求值与异常边界证明。

## 对象初始化中的多个异常快照（2026-11-24）

原生字面量合并抛出点时仍要求共同的异常快照。多个快照使求值计划请求
原位暂存，按已建好的值归属标记需暂存的最外层对象。备用计划继续使用相同的
正常及异常路径、存储和生命周期证明。请求在一次线性遍历中合并，最多重建一次。
规则取决于实际抛出点和快照，对字段名、定义条数与编译器寄存器布局没有额外要求。

## 成员引用恢复中的快照副本（2026-11-24）

等值的异常快照可分别使用同一个循环合流的不同寄存器副本。原快照合并
计划拒绝后，仍可从保留计划构建现有的支配快照别名，随后重新运行完整的
求值校验。只有源值和支配关系得到验证，并且未解决的成员调用获得原生
引用时才采用备用计划。普通的移动、实参求值及异常状态检查继续独立成立。
别名索引沿用按来源和支配序排序的算法，每个候选只参与一次有界重建。

## 语句简化与迭代值读取证明（2026-11-24）

原始迭代证明需要验证语句简化后的输入读取仍取得同一次迭代的值。
将已经验证的 `for…in` 和 `for…of` 读取位置加入同一个原始求值需求索引。
语句通过实际事件归属消费这个索引，条件表达式和丢弃值的表达式语句均可
携带需求。该需求描述校验证据的保留，读取的语言副作用仍由正常求值规则确定。
索引和语句归属各线性遍历一次，既有支配校验保持独立。

## 签名迁移后的捕获位置与形参入口（2026-11-24）

原始捕获读取由函数体或已经验证的默认参数表达式持有。两者使用同一原始位置
和槽地址，签名迁移还需验证剩余操作已删除、来源保留，以及生成的类内名称
表达式具有同一操作归属。首个形参的验证沿正常边遍历真实的自身名称定义，
任一额外求值或分支均会拒绝。该规则适用于构造器和普通成员，独立于名称、
实参数量和原始布局。默认表达式可恢复的操作范围仍由其已有证书决定。

## 实参求值树与原生成员引用的边界（2026-11-24）

选择发现与操作数计划复用同一次实参归属求解。操作数可经多个急切求值节点
抵达成员调用；已证明在属性读取前可用的合流值继续由原始控制边持有，引用
区间内的选择只迁移自身的求值。该边界由原始值的支配关系定义，独立于消费
操作的种类、实参数量和来边条数。仍需检查区间内的作用域、异常分派和求值顺序。

## 私有函数创建与模块前缀的捕获初始化（2026-11-24）

锁定版 VM 的非 sendable `definefunc` 在返回对象前设置原始环境，函数体随后
才可能通过调用或调度执行。正常和分阶段的捕获检查按真实创建语义判断是否
会观察已分配的绑定，也适用于并发目标。仍需证明后续初始化在任何可观察路径
之前完成，保留声明时序及提前调用的 TDZ 检查。

## 对象字段的选择归属重放（2026-11-24）

完成独立选择后，同一值的可用语法可能暴露更多字段候选。构建可发现候选，
重放只用已发布的选择建立字段及继续边归属，然后按原始作用域、效果和操作数
校验整体区间。候选数量和字段布局不决定已发布区间的入口，分支与操作数索引
沿用线性遍历。

## 模板类的原生方法键（2026-11-24）

类成员的键使用 MethodDefinition 的 IdentifierName 范围。模板方法以空分隔
触发锁定 Ark 前端的类键词法模式，保留非绑定名称及真实运行时函数名。实际键、
成员描述符、静态放置和原始名称仍由类模板证明核验。字面量键携带空名称的情况
沿用原有字面量语法。

## Member Reference boundaries at successful completion (2026-11-25)

A dependency into a later argument can carry either a live nested evaluation
or a value produced before the later callee was read. Argument discovery,
joint phi ancestry and Reference route planning use the same successful
result availability query to keep completed calls in their own intervals.
Discovery uses intra-block order or dominance of the successful result site,
including the Commit phase where applicable. It leaves the original value
use intact. The independent route then checks every selected edge, the
argument/receiver correspondence and the ordered effects in each interval.
The proof applies to a subsequent argument, conversion or receiver equally.
Regression variants exercise separate calls across a join and actually
nested calls, including mutation, thrown getters and effect order.

## 短路路径内的成员调用与联合读取（2026-11-25）

短路右侧的成员读取可能需要先恢复内层调用的实参，外层才能闭合自己的求值
区间。候选发现沿实际调用的 callee 使用记录依赖，通过待完成调用到外层的
索引安排构建顺序。外层提交前核对依赖的精确内联位置。内层实参的选择区间
保留原归属，外层使用封存后的结果，在原短路边内核对接收者、实参和可观察
事件顺序。发布后的区域重放仍要求实际成员读取已经内联。依赖遍历与调用、
选择和依赖项数量成线性关系，循环依赖保留未证明状态。

联合读取的候选祖先用于发现。发布用实际覆盖选择的引用区间标记所有者，
局部选择使用独立的区间证明。选择放置记录是否采用联合读取，校验按该记录
逐项核对同一值、原测试、保留边和求值位置。普通选择仍由原生消费者证明
校验，同一组原始观察可以具备两种证明途径。这个改动适用于正常求值路径，
异常和挂起分阶段区间仍由对应证明负责。

## 无回边迭代器的嵌套关闭续接（2026-11-25）

首次成功取值后必定跳出的迭代器可能没有自然循环头。关闭分析在实际关闭
旁路抵达另一个关闭入口时，使用外层成功取值的 Commit 支配和原保护区
成员关系核对嵌套。原成功取值必须支配内层取得迭代器的位置。以迭代器身份
索引保护区间，合并同一保护体的重复关闭副本。索引构建为 O(R log R)，
每次查询为 O(log R)，其中 R 为候选区域数。可用的自然循环继续使用已核对
的父子关系。普通续接、异常派发、关闭优先级和源码放置由各自的后续证明负责。

在源码控制投影中，无回边迭代器尚无循环包装器。已验证的取得、推进和
耗尽决策位置沿用控制树的语句边界。外层条件可以进入该激活，不能把隐式
迭代器动作折叠到自身的条件表达式。控制树据此保留自己的成功分支和
继续点。条件前缀的其他语句沿用既有证明，原图、异常边和边上的复制保持
同一归属。这一边界与寄存器编号、条件数量及分支布局无关。

## 分阶段引用的后续实参选择（2026-11-25）

分阶段内联索引在同一趟遍历中记录最终求值根和最近的实际调用实参使用。
后续实参的条件值可以由比较、转换或其他已内联运算消费。引用区间按原实参
使用顺序接入已检查的后续选择，选择仍保有自己的直接消费者和异常证明。每条
依赖进入同一发布工作表，选择的区间或作用域校验失败会阻止依赖它的引用提交。

前后实参之间跨分支的暂存运算沿单一真实使用找到同一实参。只有在覆盖其原始
条件子树、抵达暂存结果且保留原异常处理后，才提交为原实参的内联计算。每个
已开始的暂存实参先完成，再进入后续实参。接入条件合并点也仍核对原有边复制
和局部暂存阶段。索引遍历为线性，实际区间仍沿原控制边核对事件。

## 循环退出到同一普通保护区续接（2026-11-25）

原始循环退出或子保护区转移选定一个空的普通续接后，统一归并同一保护区、
同一保护体或处理器、同一原始目标和同一循环归属的空出口。先收集代表再归并，
这样尚无自然循环归属的复制走廊也能使用同一个续接。原始边、复制和值传递
留在各自路径上。不同的续接目标和需要显式转移的出口沿用原控制证明。
两次按出口遍历都通过同一目标索引查找代表，复杂度为 O(E log P)。

## 迭代器关闭后物化的空返回值（2026-11-25）

沿原关闭旁路回溯返回操作数时，透明复制和沿边选择的 phi 保留所选定义。
如果该定义是语义 IR 中的 `Undefined` 字面量，入口可以携带无寄存器的
空返回。两个完成关系重放均从实际退出操作数检查 `Undefined`，抛错仍
选择实际异常值。其他返回值继续验证其 SSA 值在入口可用。适用条件取决于
值定义和原始入边，无需增加扫描，也无需依赖编译器使用哪条返回指令。

独立回归覆盖 await 后返回、外层 catch、分块寄存器传送，以及把同一返回
替换为 null 和关闭调用抛错。晚于关闭的其他字面量仍需要独立的值证明。

## 已放置成员引用的条件实参发现（2026-11-25）

条件区域的候选发现沿原始成员读取、实际实参使用和 SSA 合流寻找归属。
成员引用恢复为内联后，原来的值流和求值边界仍存在。条件区域发现现在
复用同一份实参索引，并纳入原语义 IR 中的成员引用，无需把属性暂存当作
候选前提。条件区域仍重放完整的入边、值覆盖、作用域、异常快照与求值顺序。
成员调用和条件区域的发布都经过原有校验。索引空间和新增建图工作随操作、
值及使用数线性增长，原有支配和嵌套顺序检查继续复用。

第 9,520 条的第一个调用候选在旧构建中已通过顺序验证。发布时，另一个已
恢复的调用使其条件实参丢失来源，重放因此撤回整批候选。新构建按两条证明
共享的原始实参使用定位这份来源。真实记录回归同时要求两个目标方法的正文
和位置映射。其他消费者的专用实参索引仍按各自请求的域构造。

## 后续实参内的已证明成员调用（2026-11-25）

分相成员引用的后续实参可以包含另一个成员调用及其选择实参。内层成功检查
后携带原成员读取、引用、调用正常完成点和唯一实际实参的对应关系。外层
按原先的位置检查内层接收者的求值和异常派发，再从正常完成点证明后续实参
顺序。已有暂存值只在同一唯一实参处重新归属。作用域检查失败沿证明依赖
传播。保存的值在外层使用点必须可用，原事件仍由内层区间证明负责。

验证直接调用、同级调用、多层嵌套、相同 catch、属主替换、访问和调用异常，
以及 200/201 个实参的 SDK 字节码。证明依赖来自实际值使用与完成事件，
不需要固定实参个数、寄存器布局或特定成员名。

## 保留到下一代的词法快照与受检实参（2026-11-25）

可消去与保留的词法快照共享原始 SSA 值、实际恢复槽及副作用闭包。使用
共同的复制和合流索引传播快照归属，每个值最多获得两种标记。只有恢复前
验证的原始输入可以携带 `Hole`，两类恢复都不作为新初始化。正常语言读取
仍有独立的初始化和 TDZ 义务，延迟闭包保留创建时的实际代。用分支省略写入、
`continue`、异常前缀、真实 `undefined`、混合 phi 外泄和后续回调验证。

已通过顺序与派发检查的受检实参，可以重新触发其唯一使用者的引用发现。
选择重放会保留已提交证明，按原阶段核对申请新增的实参求值和可用性。只有
同一调用的较早实参有新证明时才作此尝试，不需要匹配寄存器或选臂数。
两个分支的闭包都带嵌套受检调用，其中一条同时读取较早的计算索引时，
独立探针 `checked-carried.js` 的 O0/O2 仍在求值计划的 `kOrder` 处拒绝，
证据见 `build/review/ordered-11101/next-11317/remaining-variants.json`。

## 向外转送的合流与比较后缀（2026-11-25）

发现沿原始合流来边和 eager 操作数追踪，只从已知实参合流及原位暂存
的字段写入出发。中途合流同时有测试与转送用途仍可入候选，发布依赖
完整选择的异常、作用域、执行顺序及父子归属证明。已排序的选择组只在
最后一个选择的合流之后接收新后缀，且须核对后缀的精确唯一使用和整个
副作用区间。纯比较提供操作数次序，由已证明的执行点提供派发上下文。

测试覆盖同步、异步、预存操作数、右侧属性访问失败及成员替换。
真实记录右侧模块读取保留原 TDZ 检查。
尚拒绝的异步布局见 `next-11401/fixture-matrix/outcomes.json`。

## 同一合流中的构造臂覆盖（2026-11-25）

外层选择同时拥有针对同一 SSA 合流的内层决策。使用一次归组索引记录各臂的
原始支配域与事件覆盖，整组证明通过后才可发布表达式。固定控制覆盖只计算
一次，求值归属沿现有依赖表更新。分支贯穿使前一个构造及其中的读取有真实
求值义务，即使最终选中的值来自后一个构造。保留原语句得到同一合流结果。
该规则适用于所有同合流的决策，证据仅使用控制归属和事件，分支数和源码
语法均不作为恢复依据。

## 合流臂内的受检读取（2026-11-25）

在每条正常来边上，原始 phi 操作数可携带在该臂内完成的受检表达式。沿
真实操作数和检查配对证明一次求值、异常派发和事件顺序。保留臂的证明
允许外层选择重放，接收者与谓词和另一臂里的捕获读取各自保留原始身份。
验证同类普通与计算属性、同步和异步、调用前 TDZ 及读取期间替换捕获。

## 较早实参中的嵌套字面量（2026-11-25）

真实字面量使用可以先进入已核对的 eager 表达式，再成为外层实参。使用
唯一对应的操作数和原字面量事件索引，将全部原始事件在该实参根前重放。
外层引用的原顺序及异常校验仍适用。回归验证闭包选项、构造器、普通调用、
两组同一实参内的字面量及展开迭代器，跟踪真实副作用与异常。

## 选择臂内的急切操作数（2026-11-25）

一个实参内可有多个独立合流。较早操作数完成后，经原始正常边核对后续
操作数的谓词前缀。可观察事件必须归属后续谓词，且保持原来的异常派发。
嵌套选择的合流可经规范化后的唯一使用和表达式根到达外层臂的原始 phi
来边。前缀和独立证明的成员读取均保留在实际执行的臂中，成员读取先于
实参。最终仍核对入边、局部绑定与异常事件覆盖。对 O0/O2 的取值及复制
布局、getter、成员替换、可选调用、转换和 catch 做了行为对照。

高参数量样例中的最终成员引用仍可能缺少求值证明。API 18 O2 下
8、16、32、200、201 组独立操作数的旧版和新版在相同操作位置拒绝。
200/201 组的新版探针墙钟耗时分别约 0.40/0.42 秒，旧版约 0.24 秒。

## 类成员投影与迭代器异常目标（2026-11-25）

只有已通过类成员投影与源码类表达式核对的操作，可以借同一类动作的
异常上下文。实际异常目标仍按普通 catch、已验证的转发链、或迭代器
关闭入口核对。独立存在的静态初始化动作优先；投影的成员不借用类
动作的正常完成、值或原始阶段。只在转发链确实抵达普通 catch 时要求
该 catch 提供物理入口，其他 catch 走其自身的作用域和值证明。

O0/O2 正例覆盖模块和函数体、条件分支上的类、静态字段和后续普通 catch。
静态初始化失败、迭代失败和关闭失败保留原有次序和异常。把该类放进迭代体、
用户 try 或立即调用闭包时，部分探针仍分别在求值或类自引用阶段拒绝，
见 `build/review/ordered-12901/next-13553/placement-*/manifest.json`。

## 对象解构中未被后续使用的值（2026-11-25）

对象模式会按原顺序读取被排除属性，再计算剩余对象。读取结果未被使用时
仍可有 getter、副作用与异常。求值计划持有经核对的模式成员和复制操作，
仅为这些操作补上源语法所需的赋值目标。语法验证复用这份计划，继续核对
实际写入、作用域、原始输入和 getter 到复制的效果顺序。不额外保存同一
对象上跟该模式无关的读取。覆盖所有字段都丢弃、部分字段使用、剩余对象
也丢弃、空值入口和 200/201/400/800 个字段。

## 跨迭代词法代际的存储身份（2026-11-25）

跨迭代代际证明标识待安装槽及对应的词法单元，并独立核对作用域开始、
安装、读取与异常快照。声明移动、存储共用和复制消除遵循这份身份，
普通值相等不提供跨代际绑定身份。规则适用于相同证明覆盖的任一单元，
包括嵌套回调、迭代重入和异常后继续执行。定向验证覆盖 O0/O2、
待安装槽读写、作用域重入和异常快照；真实记录另核对了同步与异步回调。

## 同一条件臂中独立选择的求值归属（2026-11-25）

沿原始分支来边和正常边绑定同一条语句路径时，组合过的选择可以提供操作数、
已核对的局部前缀和续接。候选时期对某个操作的前缀归属推测不能代替实际
表达式所有者。缺少所有者时，保留原语句路径及其条件性。独立检查继续核对
成员或构造器查找、值可用性、成功提交、及异常目的地。真实回归同时包含
循环、等待、分支内构造和用户处理器，定向源码测试覆盖成员、连续选择、
嵌套条件臂和真实来边复制。

## 普通生成器方法的调用边界（2026-12-01）

普通方法执行到已证明的原始生成器分配点，再交付可暂停、可恢复的生成器。
分配前的可观察效果和抛错属于普通调用，分配后的正文属于首次推进及后续恢复。
求值计划在这两个阶段之间保留选择和快照的绑定。源码准备从既有树和操作所有者
求语句分界，打印器对照实际生成区间复验原始效果。这里的完整语句边界属于当前
源码表示的能力。无法分开已混合的语句、用户异常边跨越该点、需要原始 home object
及原生异步生成器的场景仍有待单独证明。生产路径不按样本名、固定分配 PC 或
控制图形状分派。编译夹具与真实方法分别验证直接消费和重复消费已保存值的两种用途。

## 默认参数投影后的对象访问器常量（2026-12-01）

常量交接验证仍存活的对象分配、原始池槽及来源。同一来源的属性名和缓冲内容
可以在正文版本复用，原图上的安装投影仍受原始版本约束。工作版本上的方法
归属、效果走廊、属性顺序与生成源码继续使用既有独立验证，依旧拒绝失效
的安装证据。修复不按样本、固定 PC、寄存器布局或分支形状分派。编译夹具
覆盖多个访问器和默认参数，原生测试覆盖池槽、分配和原始位置不再对应的反例。

## 私有名的输入布局（2026-12-01）

私有字段、方法模板及品牌位置由锁定运行时的私有缓冲和当前环境 Before 槽域
推出。创建位置随第一个确定 Hole 改变，不能固定在槽 0 或从类成员数量推断。
任何用于选定起点的槽必须具有确定的 Hole 或非 Hole 域。后续区间可能覆盖已有
内容，读取和覆盖的归属要在类证明中单独核对。当前输入层只给出写入区间，
不赋予源码发布资格，使用现有类方法模板解码，不创建分析图。

原始安装移交只匹配同一指令的 PC、字段数和字面量池操作数。PC 是证据地址，
与寄存器选择、分块和相邻指令无关。普通和相位导入保留同一事件及效果，清理路径
沿用既有异常对应。原始槽检查仍独立决定读写是否可见，类投影另证安装的归属和
执行位置。相同操作数的第二次安装仍需要它自己的证明。

同一类的私有安装和已验证的成员、初始化器写入复用一份 `EffectOrder`。成功安装
在共同的效果链末端，前驱和必经后继关系来自图的执行语义。独立成员写入仍拥有其
原操作，不能因为 PC 相邻或位于同一块就加入类。类树还需消费字段及异常对应证据。

## 分相成员原始输入的释放边界（2026-12-01）

成员族准备对普通及分相输入使用同一费用返还边界。分相输入由原始异常流、
寄存器 SSA 和值域事实的 owner 提供已准入且可随输入销毁的容量。原始图或 SSA
若由异常 catch 或环境续接证明保留，则继续收费。按 owner 的存储范围计算，
与异常数量、寄存器数、控制形状及方法身份无关。正常相位模块读取和保留 guarded
catch 的相位成员分别测试所有权两侧。源码验证仍使用现有原始对应并独立核对迭代
语义，预算返还仅在现有消费点生效。

## 原始操作数索引的费用边界（2026-12-01）

普通和分相树校验用同一处稳定散射保存实际 `UseId`、表达式归属、原始值及解析值。
索引与语义无关的分配由现有预算计量，扩容与散射均核对两份缓冲同时存活的费用，
替换完成后只保留输出实际容量。对等校验覆盖打乱的表达式顺序、重复归属和跨规模
边界。容量足够留存新结果但不足以覆盖实际峰值的情况仍保持资源拒绝。

## 脚本接收者与原始全局声明（2026-12-01）

原生脚本入口的接收者由锁定运行时的元数据分派和实际调用约定确定。顶部
`this` 与源码中的词法名字查找无关。全局声明对应以原始 `OpId` 和已验证树
位置为准，实际发射顺序允许随控制结构、分块和寄存器分配变化。同一证明
匹配 bundle 和 merged 的分支变体，仍独立验证每个原始写入对应的表达式、声明
类别、名字及覆盖。本轮未给跨全局声明的私有临时量增加作用域权限。

下一步使用共同私有语句区间处理最后一次读取位于相邻 let/const 初始化器的
临时量。词法箭头保留私有局部变量与原始接收者，报告值仍在原有全局声明处提交。
控制转移、声明原位置、投影是否发射、闭包捕获和命名语义各自保留检查。
多全局边界、跨界跳转及 var/function 的提前激活没有这个前提。原生正反例
直接锁定作用域，编译样本另比较 before/after 事件、异常和类/绑定读取。

脚本入口在求值、范围封存及原始对应校验完成时销毁已经消费的临时输入。
后续发布借用新的树和已独立准入的流，保持范围、名称、捕获及原事件验证。
这个所有权边界不依赖脚本规模、指令布局或是否声明类。已有的接收者、类及
全局变量回归覆盖普通入口、分支和异常路径。

打印变量规划在每个循环和可读语句计划返回时释放已经销毁的工作区。消费者继续
持有完成语义、转换、旧位置及替换表，峰值和工作量仍按原路径校验。返还额度时只看
实际数组所有权，语句数量、是否命中语法优化或源码路线不会改变资格。

`stateMgmt` 的完整脚本恢复复用家族输入、类命名和发射三个既有边界。释放依据是
证明的实际所有权和所选发布形式，不依赖方法大小、类别或字节码布局。原始分相
证据存在共享所有者时保留收费。命名的借用仍校验树和原流，所有词法查找保留原
遍历顺序。脚本嵌套类仍按原位置发射，通过聚合状态和宿主操作交付文本；定位
消费者继续取得相同的结果。定向校验包含已有 mapped class 输出、O0/O2、守卫
异常路线与原始文件，由状态页索引。

## 完整模块中的私有字段和原型成员（2026-12-01）

模块入口采用清理和捕获分析已核对的原始类和原型安装身份。普通成员和 getter、
setter 共用创建点、实际安装点和捕获深度对应。最终类树核对实例初始化器、
原始模块写入及全部字段安装。条件和计算键可通过原有 SSA 与效果顺序证明。
完整入口和部分前缀各自验证自身覆盖边界，不能从另一方推导原始事件对应。
原始普通方法启动的生成器在已核对的私有类作用域内沿用已有打印封装，
并在 Ark 上核对方法 ABI。SDK O0/O2 夹具相同检查覆盖局部与外层捕获、
计算键合流和不同接收者。捕获导致私有名可观察或子初始化器未完成时，仍保留
部分输出。静态字段、私有方法与独立品牌的完整入口证明仍有缺口。

## 迭代耗尽边与词法出口归属（2026-12-01）

`ExtendLoopExitCorridors` 用既有物理循环所有者核对耗尽边的来源，再按已
投影的词法退出范围登记出口。同步和异步循环在选择后执行 `break`、`return`
或继续迭代时共用这一规则。字节码的物理归属和已证明完成路由保留各自语义。
错误的归属或仍留在循环内的边不能成为已证耗尽边。新变体不会创建图或另行求解。
编译后的外部 `catch` 组合仍可能在后续结构化出口处拒绝，证据见
[状态记录](status.md#外部动态语料--内层迭代器耗尽与外层跳出2026-12-01)。

## 并发指令证据的树所有权（2026-12-01）

并发指令的请求与原始异步证据使用原有的容量所有者。准备、普通输入、分相输入
及源码树测量都使用同一费用口径。单函数和家族仅在树接管时转交已有费用，继续
保留各自在用的解析结果。是否存在异步挂起、捕获、异常及局部值拷贝由已有验证
判定。证据比源码语法大时也必须完成全部通知、范围和请求验证。

## 并发模块加载请求与执行读取（2026-12-01）

Ark 的并发请求注解控制模块求值集合。编译优化可以先消除词法引用的执行路径，
保留 binder 记录的请求。输出阶段分开核对执行读取和加载集合。最近并发作用域
复用原注解及原有且未被遮蔽的正规导入槽，在常假分支补足缺项，无新的执行读取。
别名由原模块与家族命名工作区证明；遮蔽、namespace、lazy 及只有副作用的导入
没有自动替代。无关块同名的保守拒绝是作用域索引范围的实现缺口。真实同步、
异步编译变体和仅副作用导入反例见[状态记录](status.md)。

## 并存的普通与 Sendable 捕获环境（2026-12-01）

模块入口安装 Sendable 环境头，不能读取或泄露该入口独立分配的普通词法帧。
原相位图仍保存这次模块写入。普通捕获前缀的同一支配查询排除这个无观察事件，
保留所有真实调用、用户异常和写入期间暴露的可能。函数顺序、寄存器和环结构
均不影响该判断。实际提前回调仍须重现 TDZ。Sendable 槽自身的类值前提在另一
验证边界成立，当前真实样本已在该处留下明确缺口。

## 类初始化读取的模块存储所有权（2026-12-01）

模块入口的 Sendable 环境照常证明首次头安装、每个槽的类值写入、同记录的写入
封闭性。类自身绑定检查在读取 initializer 子家族时借用同一证据。最终类投影接管
原 store 向量，独立核对发射所有者，借用同一原图及修订的效果顺序。子函数可来自
静态或实例初始化器、普通成员或更早创建的闭包。额外的槽写入、未封闭头或独立
图无法使用这份前提，原始定位随拒绝保留。实测见[状态记录](status.md)。

## 在成员读取之前完成的分相选择（2026-12-01）

嵌套谓词和实参共享现有的分组队列与完成校验。若选择的保留值在外层已证调用的
原始成员读取处成立，后续谓词可以读取这个值，同时保留前面的选择和效果。该
判断沿同一引用向嵌套组传递，依据实际 SSA 可用性，与谓词层数、寄存器分配、
实参数量和分块无关。成员读取后才产生的值仍需满足实际参数位置、效果顺序与
异常路由的独立校验。普通条件、可选读取、逻辑短路和捕获接收者都有 O0/O2 对照。

## 普通条件快照里的导入守卫（2026-12-01）

模块读的原有活绑定配对证明仍验证读取、拷贝与守卫。普通条件发现沿用其
守卫归属，允许已配对事件随内联值、phi 输入或谓词快照的赋值发生一次。
归属与寄存器、实参形状和导入名称无关。本次沿用原配对及条件的区域检查。
无配对或单独保留的读不借用该归属，补足条件仍需通过原有区间和树验证。
短路、可选读取以及空值合并的前端产物共用此机制，循环导入对照证明实际
执行的守卫仍在原位抛错。更多证据见[状态记录](status.md)。

## 普通成员调用的后缀更新区间（2026-12-01）

普通实参与条件的区间校验消费原有数值后缀证明。被吸收的局部更新及词法槽
构件没有第二次独立求值，转换承担当次原生后缀表达式。新旧值及更新的实际流
端口仍由原证明验证。独立的 getter、调用、未配对更新等继续推进区间，
不能以相似指令布局略过。递增、递减、计算成员、捕获和多个实参通过相同
所有权检查。现有捕获路线没有放宽其区间条件，分相亦继续原有异常和成功
回写验证。变体、反例与产物对照见[状态记录](status.md)。

## 嵌套调用在实际求值者内的输入位置（2026-12-01）

由分相引用证明已核对的调用，可以出现在后续实参的内联子表达式中。
仍以当前求值者输入列表中的实际 UseId 核查顺序，沿原有内联使用边
查询一次并在该次区间内复用。正常完成、结果支配、异常派发及单一源
所有者靠原有证明独立核查。分组闭包登记所有借用该调用的依赖者。
等价的普通、成员和计算属性调用，以及更深的内联运算共用此处理。
没有完整内联归属或不同派发的子表达式仍保留原有边界。
[首个失败事实和等价变体](status.md)。

## 普通 φ 输入复用词法初始化证明（2026-12-01）

普通和分相路径通过同一个原 φ 尾与观察索引消费初始化守卫。普通图依据
原来的 caller 退出检查守卫，分相图沿用原 Commit 和异常作用域。只有
经固定图修订验证的 CellEvaluation 守卫可以作为无独立效果的原位置。
读取仍有顺序，外层捕获仍是发布前提，真实 setter、getter、未初始化捕获、
原始异常边或并行 copy 不会因字段消费而放宽。原来针对未完成成员引用的
再次索引和事件求解移除，静态字段、普通值调用和成员实参消费相同分析。
等价、反例和保留的文本变化见[状态记录](status.md)。

## 并行复制前的选中分支求值（2026-12-01，候选未合入）

候选由原内联归属确定有序分支根，由已有边复制排程确定实际使用方。
它将通过验证的根保留在复制前并保存结果，再依次执行原排程。分相选择和
树独立核对异常派发及执行次数，适用于该边的各个复制源值。复制前不可见的
状态、错误快照或交错源效果保留原约束。现有快照别名尝试以首个缺失引用
决定是否接受整个计划。候选过早满足该条件，抢占了原本完整的 catch phi
复用路线。后续必须核对所有相关引用，保证既有完整计划优先并补证嵌套调用
跨越内层快照边界的归属。
[首个失败事实和测试](status.md)。

## 延后验证含保留值的并行复制臂（2026-12-01）

在已有快照路线都未解决调用引用时，分相选择沿现有求值根和原边复制排程
检查各保留值。排程身份和异常快照决定求值的归属，多个目的或多个源使用同一
检查。执行的求值发生在任何目的覆盖之前，分相效果检查和树仍独立校验异常
及执行顺序。候选须保留全部已有选择，额外选择须覆盖原缺失的调用，验证
通过后才发布。嵌套调用跨越内层快照边界的归属仍需证明。等价形态、反例和
之前完整的 catch φ 路径的逐字节验证见[状态及证据](status.md)。

## 连续选择的成员实参归属（2026-12-01）

已发现的完整选择在普通引用祖先索引中接上原结果 φ，使比较、外层条件和
字面量可以共享同一个实参区间。先前的选择跨过另一选择后仍沿确切活使用
抵达原调用。原执行顺序、成员读取、接收者和完整区间随后分别验证。
无需按选择数、块布局、对象字段数量或下层操作枚举新的分支；callee 之前的
独立选值、真实额外效果以及无法闭合的选择仍保留原所有权。
等价变体和对照见[状态记录](status.md)。

## 嵌套调用共享前后异常快照（2026-12-01）

已验证的分相调用提供读取和调用两个阶段。实参祖先沿原内联求值路径扩展该
证明。每个外层读取须共用前一个阶段，每个外层调用及中间可抛求值须共用后一
阶段。两个阶段之间继续使用原选择和并行复制排程。区间内的较早实参沿已有
有序前缀证明保留其确切使用位置。异常排程消费同一祖先链，独立核对原边、
快照内容和保存位置。读取或调用端存在额外状态变化时仍须保留各自的异常归属。
等价变体、反例和已发表源码对照见[状态及证据](status.md)。

## 多段条件沿用已证明的短路左值（2026-12-01）

一个已经由原测试及 φ 保留边共同拥有的左值可被外层条件使用。选择发现沿
确切测试用途识别它，允许原保留边及无效果的跳转。求值验证对条件投影重查
原测试位置和唯一保留边。树流验证在原始实参位置核对已经映射的同一个表达式。
额外效果、额外用途以及不同 phi 输入依旧由既有边、用途和顺序约束处理。
[O0/O2 等价变体、14 项回归和整包对照](status.md)。

## 复用内联调用的前缀区间（2026-12-01）

完成的调用区间由原 callee 与 Commit 标识。外层实参前缀可以接续内联调用，
实际调用仍归原求值根。越过内层选择前须有完整的本地引用证明，到达求值根前
的效果必须持续归属于该根，并保持处理器与异常快照。内层组失败沿现有组依赖
传播到外层。独立验证从同一图和原用途重查，不使用调试诊断或布局特例。
[等价形态和对照](status.md)。

## 循环换代槽的源码投影（2026-12-01）

投影沿用原循环换代证明中的绑定身份和访问角色。下一代槽在安装前只
通过已验证的私有绑定解析，已安装的槽继续核对源码词法单元。选中引用
后仍须核对精确读写位置和作用域在场性。初始化求解与效果精化保留同一
已验证的复位、写入和还原，避免值需求清理撤回循环换代证明。异常路径
独立核对守卫输入、转抛目标和关闭行为。适用性由绑定身份与事件证明
决定，适用于计数循环在迭代前后及嵌套的同步和 async 变体。
[首个失败事实、反例与 8 worker 整包对照](status.md)。

## 普通多出口 try 与嵌套迭代器（2026-12-01）

普通 try 的两个正常续接可以先触发传统控制分析的拒绝。是否需要复核
嵌套关闭，也可由已验证的外层保护区与内层原始获取点的身份决定。
沿用关闭分析的既有配对和端口复核，覆盖不同出口顺序、内外层跳转及
挂起变体。只有取得独立的原始关闭证明后，才在现有控制投影中组合
原异常路径、关闭次序与普通 try 的出口。独立的普通多出口 try 仍有
原有负例，简单顺序迭代保持原准入。
[样本、行为对照及构图统计](status.md)。

## 条件对象臂内的成员调用（2026-12-01）

已归属某字段的内联子表达式，通过现有字段和分配身份参与同一个求值
区间。构建和校验都要求当前区间拥有该构造，并核对精确操作数、消费
次数和副作用顺序。接收者身份继续由原调用证明验证。相同模型覆盖
可选链、强制转换、不同字段顺序及构造参数。局部 catch 仍要分相
证明。两条新增记录和一份旧源码字节差异均有独立验证。
[失败位置、等价变体和对照证据](status.md)。

## 条件臂前缀后的字面量表达式（2026-12-01）

已证明的臂前缀拥有原入边。其合流后的表达式继续用原表达式臂索引核对
操作数、私有字面量初始化和所有存活事件的归属，保留既有出口检查。
同一证明覆盖对象字段和调用实参中的条件与可选链。局部 catch 和前缀额外
效果仍需独立的区间证明。[等价变体、反例和整包对照](status.md)。

## 数组解构进入受保护步进前的快照复制（2026-12-01）

数组解构前奏的快照复制以入口版本相同、无需异常派发、无语言效果为条件。
初始化后到原保护入口之间沿用同一份证明，不依赖寄存器号或复制数量。
保护入口内的操作归既有步进回放，正常出口和异常活跃性仍独立核对。
[等价变体、反例和整包对照](status.md)。

## 局部函数创建与捕获形参默认值（2026-12-01）

联合默认值证明沿现有支配、单元访问和异常出口核对闭包创建及私有存储。
读取当前环境句柄的创建不观察形参槽内容，保留其执行位置和异常。仅无副作用
的初始化可跨越原先位于其前的创建，已在之前执行的初始化继续保有顺序。
调用、写入原私有目标之外的存储、任意环境观察和异常处理器仍由既有约束处理。
[编译变体、反例和整包对照](status.md)。

## 保护区内部的循环回边（2026-12-01）

源码 try 仍要求正常入口可表示。词法清理处理器若把同一个异常无副作用地
直接传回调用方，已验证的帧清理和 `CallerExits` 共同证明该派发可以从
工作体移除。所有可达的局部派发都必须符合该义务，清除后从改变的派发
重建一次分相事实。该条件独立于循环的块布局、保护范围的具体边界或
处理器的分支数。挂起、普通返回与有副作用的处理器仍受原检查约束。
[首个失败、反例和整包对照](status.md)。

## 内层普通调用的选择实参（2026-12-01）

分相选择的消费者可以是从现有绑定取得 callee 的普通调用。绑定必须保有同一
语言值并在原选择入口可用。带守卫的模块读取仍由引用前缀证明原来的两次事件，
其可观察使用次数由已有守卫配对与规范 UseId 核对。两条路径交给同一表达式
组合及独立验证，外层成员身份、接收者和实参异常顺序继续分别核对。
[首个失败、编译变体和执行对照](status.md)。

### 在外层成员读取前已保存的普通函数（2026-12-02）

此前将操作结果统一交给前缀所有者，遗漏了已物化的函数。实参索引现在把外层
成员读取的身份传给选择归属。读取同一个已保存的函数只要求其成功定义在外层
getter 前可用，且覆盖选择入口。这里沿用求值计划的暂存寿命和 SSA 正常提交
支配证明，因而适用于闭包和 getter 返回的函数，也允许跨块与寄存器搬运。
在外层 getter 之后才执行的另一 getter 仍须还原实际读取时点、接收者和异常
顺序。晚取成员调用沿用已有证明，晚取普通调用的效果组合仍有覆盖缺口。
[首个失败、运行时反例和前序记录复验](status.md#外部动态语料--f1050-成员实参中提前保存的函数2026-12-02)

## 数组解构关闭后的共享续接（2026-12-01）

数组关闭回放用实际执行的最后一条指令界定物理折叠范围。所有正常结果必须
到达同一续接，并保留一条原始跳转。原异常派发、续接入口的活跃值、保护区和
外部入边分别核对。规则适用于任意被跳过的分支布局。含独立尾部复制或续接不
同的路径仍需原续接及活跃性证明。[编译变体和语义反例](status.md)。

## 数组解构中的成员赋值（2026-12-01）

成员 Set 沿用现有目标与步进值的证明。步进回放保证接收者及键在各出口
仍为原绑定，关闭回放按已耗尽与仍活跃的两种状态核对原异常。发布前用现有
绑定生命周期确认私有暂存只供该 Set 使用；只有无副作用的目标读可提前至
步进前。带调用或属性读取的目标准备仍需各自的事件顺序证明。
[编译变体、反例和整包对照](status.md)。

## 2026-12-02 分相成员实参内独立发现的谓词选择

1. f1016/33743 的选择结果先被急切操作数消费。该操作的结果再参与
   外部谓词和正常 keep 边。谓词索引已经将操作归给外层选择，CheckAll
   仍只按搜索的显式前缀关系连接两个选择，因此 PC 148 在前缀回放中
   留为未知分支。独立 O0/O2 的成员 getter、可选链和空值回退在 try
   与 catch 内均复现，普通路线已可恢复。
2. 依据实际输入关系而非条件种类。回归覆盖普通空值合并、比较条件、
   逻辑短路、显式子条件和兄弟选择，以及捕获、先保存值、已有独立成员区间。
   直接 O0 可选链的多重观察路由仍需单独的保留值证明。
3. 外层选择的原实参读须进入待证明的成员 Reference，前缀根须由
   已有谓词索引归到该外层选择。共同验证仍检查原执行路由和捕获快照，
   可观察赋值前后不同状态的反例保持拒绝。独立调用保留自己的实参
   区间。更宽的试验让 f1015 发生两条拒绝并使 f1016 一条已有源码改变，
   上述两条边界使最终 486 份旧源码与原始字节一致。
4. 归属由 `IndexPhasePredicatePrefixes` 的现有逆向使用方程提供，
   包围区间由 `ReferenceArguments` 的同一输入树给出。消费方复用
   每个分支一字节的标记，在既有 CheckAll、ClosedScope 和
   VerifyPhaseSelectionOperands 的发现、依赖闭包、重放中独立核对。
   未创建新图、索引、求解或重试。定向配对及编译行为见
   [验证记录](status.md#外部动态语料--f1016-idleupdateprocess-的成员参数谓词2026-12-02)。

## 2026-12-02 私有关闭的值等式与实际暂存槽

1. f1021/96552 经过单迭代器私有关闭认证后，值 2136 是公开
   Catch Phi 116 的内联副本。另一个隐藏槽也由同一个 SSA 根供值。
   等式普查误将整个值等价类解释为隐藏存储，拒绝公开用点 2943；
   减少该混淆之后，已经证明不可执行的异常边也被重复计为活读。
2. 同一关闭值可经寄存器复制、Phi、关停 getter、次轮激活或源代码捕获读取，
   不能把值等式当成不同 Catch 实例的槽合并。扩充 O0/O2 公共 Catch、
   两次分配激活和异常优先级验证，并测三 API 配置的修改、挂起和转移。
   独立编译变体主要校验邻近行为，真实 f1021 提供失败和恢复见证。
3. 私有槽和关闭本地定义须来自原控制范围；UseId 指向的原执行边以现有
   退出拷贝表示为准，仍有效的 Phi 按已有 `PhiCopySource` 来源普查。
   不能证明为同一域或既有求值别名的透明副本仍是拒绝。去掉边替代
   证书的隔离探针在真实 4486/5099 的活用校验拒绝。
4. 复用原定义域、SSA 等式、退出拷贝分类和已经认证的拷贝来源。
   同一字节区分等式候选和关闭存储。现有重放独立核对隐藏槽、
   赋值和处理器效果。无重复 CFG 或求解，509 份既有产物逐字节一致，
   [诊断、定向对照和行为](status.md#外部动态语料--f1021-flushpostback-的关闭槽和公开绑定2026-12-02)。

## Retained selections after verified catch aliases (2026-12-02)

The phased fallback continues its existing retained-arm publication on a
successful catch snapshot alias plan with an unresolved member reference.
Search uses the plan's actual reference obligations. It borrows the phase
program and phi schedule and admits one existing bounded selection trial.
A completed plan bypasses this trial.

A split reference can move a shared exception prefix from its previous
expression owner. The existing emission entry identifies the original
invocation Before and the enclosing execution root. A certified staged
ancestor can still carry that owner's snapshot. Otherwise the selected
invocation can finish separately, and the enclosing operation can read the
retained result in its own schedule. The placement and selection update share
the existing publication transaction and replay. Source-flow validation still
checks the dynamic reaching snapshot at each throw. Sealed selections remain
unchanged and invalid ownership rolls back the trial.

The compiled equivalents cover sibling calls, ordinary property writes,
returns, nested invocations, and handler/finally combinations. A stage-only
candidate is rejected when the enclosing property write overwrites an earlier
snapshot. Blindly separating a call with a certified staged ancestor loses a
valid nested reference. Actual getters, setters and calls are independently
observed in the behavioral fixture. A rebind involving a distinct catch
snapshot still requires its own proof.

### Distinct snapshots on retained argument arms (2026-12-03)

1. f1096/117436 needs the snapshot aliases and the retained arm for the same
   missing member Reference. The f1024/82564 route already retained an alias
   plan that proved an earlier Reference. f1096 reached its first unchanged
   lookup because the alias plan needed a proof from the retained arm before
   it could be kept. With both premises available, the arm getter reaches the
   existing scope checker and needs its own Before snapshot.
2. The same obligation appears in the SDK fixtures for a computed optional
   property and two comparisons reaching a shared alternative. Both involve
   a saved value selected before the protected call and read by its handler.
   When the getter and its handler inputs occur outside the checked arm, the
   existing proof still does not establish separate placement. The fixtures
   retain that case and the adjacent optimized layout with an open ownership
   obligation.
3. The available alias plan must keep the same Reference. Its retained getter
   must own an exact source of the original parallel copy and keep the same
   exception dispatch. When the getter and the earlier lookup require distinct
   saves, the existing expression-local Before placement keeps both observable
   states, including on early throws and late invocation throws. The retained
   copy source is represented as an available snapshot and its root executes
   only in the selected arm. Prefix and later-operand ownership are outside
   that arm's interval. The regression observes an intervening read that can
   replace the callable and compares the resulting receiver and exception.
   The alias fallback additionally checks that the selected row for the
   unresolved Reference needs an independently staged arm. A valid alias
   plan that only changes the schedule of existing shared saves cannot take
   precedence. In the initial trial, this broader admission changed eight
   already published records. Those artifacts match the baseline after the
   scope check, while the separate 4808126 composition still lacks admission.
4. The same retained-arm proposal and its replayer consume the checked alias
   plan. Exception emission borrows its existing snapshot signatures and the
   grouping pass keeps the original owner when its signature differs. The
   existing expression and tree-flow verification recheck the local save.
   There is no new graph, adjacency, snapshot solver or complete plan attempt.
   [Attribution, behavior and compatibility checks](status.md).

## 2026-12-03 同一选择的标量测试和转发前缀

1. f1096/151721 的成员引用拒绝来自选择发现。可选读取的完整 Phi
   同时供下一个空值决策的多个标量测试和原始合流边使用。原分类把同一
   决策的多个标量测试视为竞争的消费者，外层条件因而未纳入原实参区间。
   SDK 12-beta3/24 O2 的 try/catch、嵌套 catch、捕获和 async 复现同门。
2. 原分组和使用关系适用于任何共享臂的标量测试和原边转发。普通流同形
   已能恢复。分离语句观察保持各自位置。O0 有额外寄存器保存与控制转发，
   当前相邻 SDK 例仍拒绝，需在原 Phi 使用与传输证明处独立处理。
3. 该路径要求不同标量测试只属于一个现有决策。若二级测试同时是另一
   区域主根或被多个区域认领，保持未证明。单一分支的多个观察仍未证明。
   原 `owns_forwarding` 继续逐条核对真实 Phi 边，范围与求值验证独立
   复验原控制、使用点、异常时序和接收者。故意提前读取实参、冻结 live
   import、丢弃接收者时，行为用例均能检测错误。
4. 同一 `DiscoverPhasedPhiSelections` 用于首次发现和后续复验，二级测试
   索引只在额外的标量测试出现时按需分配，借原条件、提交边和区域索引。
   沿用原相位图和已有数据流结果。索引查询为按当前二级测试数的对数，
   新增区域只登记自己的测试。旧源码、阶段归因和真样行为见
   [状态记录](status.md#外部-f1096151721--嵌套实参选择的共用测试归属2026-12-03)。

## 2026-12-03 组合根重放同一个已封闭的实参和成员读取

1. f1099/102995 的常规组合已经理解字面量实参的完整区间。后续选择发布
   将字面量与原 callee 登记到同一个成员调用，组合重放因已有归属而分别拒绝。
   f0721/8942 曾在已发布字面量区间之前拒绝，其修复只消费已发布区间。
   此次从同一原子区间继续验证实际使用点。
2. SDK 12-beta3/24 的普通 async、显式 catch 和 await 后同步语句在 O2
   复现相同顺序义务。O0、单个前置可选实参、已提前观察的字面量、同一方法
   的第二个字面量和数组近邻保持已发布输出。带 spread 的四个近邻仍拒绝，
   保留对它们的调用协议和消费范围证明。
3. 只接受已经验证的原子字面量与选择引用同用点、完整普通组合根自身已经
   内联的成员读取。前缀归属、其他 UseId、部分或嵌套组合沿现有证明。
   真实及编译夹具观察先取 getter 和原接收者、条件上跳过未命中操作、
   字面量字段时序及异常身份。故意变异能检测过早实参求值和失去接收者。
4. 选择验证继续独立确认引用表的真实 UseId 和完整覆盖，再由普通组合
   核对原事件位置与抛出状态，沿用已验证的相位图、索引、数据流和原求值计划。
   [定向和字节对照](status.md#外部-f1099102995--组合重放借用已封闭的成员引用2026-12-03)。

## Plain literal ownership in a phased selection arm (2026-12-02)

A native literal field's dependency may be part of the original eager
expression that supplies a selection arm. Its current LiteralPlan establishes
the construction parent, and its exact nested use establishes the operand
parent. The phase root solver connects these to the existing inline forest.
An unresolved member reference consuming the arm's exact phi input is the
demand for this additional discovery. The verifier still independently checks
the original arm edges, invocation, skipped evaluations and exceptional state.

The existing specialized literal event and array routes keep their verified
placement. Nested path discovery reuses the caller's immutable root table
against the same plan and enforces the same original-stage boundary.
No new CFG or persistent per-method layout is required. Ordinary object fields
in this path require expression construction ownership. The compiled repeated
allocation case observes two references to one object. An active TDZ route
still reaches the catch observer. The guarded and skipped cases check both
branches through different receiver and fault combinations.

## 2026-12-02 switch 的直接未匹配续接

switch 的普通路径已经证明未匹配边、匹配至续接和 case 正文至续接。树构建在
最后一个测试未匹配后直接进入 switch 续接、且实际存在并行复制时，使用最后的
default 执行同一边调度。匹配至续接仍由 kMatchBreak 退出，已有正文至续接
由 kBreak 退出，贯穿必须另有既有 case 正文消耗。普通函数树及独立树流核对
新增 default 的唯一位置、作用域、准确边标识、写入顺序和每个槽。公共续接
本身保持共享，已有 default 继续拥有自己的正文。

复用现有控制、求值、边和复制范围索引，决策分派扫描中检查每条原始边常数次，
每次新增语法节点都由原树配额计入。没有图重建、图复制、额外索引或重试。
已验证原生 switch、可选与空值组合、多个 switch、实际贯穿、已有 default、
独立前驱共享的续接、抛错中断和不匹配的类型。反例分别删除或外提复制，
以及删除最后一个匹配分支的 break。测试未匹配到下一测试、途中存在未归属复制
的走廊或匹配到有多个入口的 case 需要独立放置证明，保持既有拒绝条件。
异常路由的 switch 归属仍待单独证明。

## 2026-12-02 已擦除的 undefined 默认值与后置形参捕获

有实际求值的形参默认值依赖严格的初始化顺序，前置环境存储只可读已初始化的
形参。已删除的 undefined 严格比较不读取或改写可观察状态。它与 ABI 长度
一起证明原形参接受的值不变，因此真实帧形参的捕获初始化可以出现在这个
比较前。其存储操作留在原始正文，接收者和闭包仍由已有环境和树流校验负责。

同一次入口扫描复用形参环境操作判定，遇第一个其他活跃操作停止；函数体的
比较不能据此改变签名。原有生命周期和树验证迁移确切的比较来源。无新建图、
索引或求解。验证独立编译的先行和后置捕获、多槽、方法 receiver、rest、普通
比较及会抛错的真实默认值。入口基本块之外的已擦除 marker 仍受原限制，生成器
相位默认值由独立证据负责。

### Wide array-pattern exit liveness (2026-12-04)

1. **Shared cause.** The legacy parser and typed replay both rejected writes
   after 32 tracked registers. `getRestUploadFilesLastTime` reached the replay
   limit while recording the registers touched by the pattern. Later `for…of` discovery saw
   the unconsumed iterator calls and rejected the repeated step. The earlier
   mask width is the first obstruction.
2. **Nearby uses.** Register copies, step temporaries, rest collectors and a
   retained catch frame all contribute to the same exit-liveness obligation.
   The checked replay applies to these sources of tracked slots separately
   from its existing proofs for step semantics and close dispatch.
3. **Applicability and counterexamples.** Mutations of a compiled pattern pass
   the same proof with 33, 65, 200 and 201 copied registers. Reading the last
   copy at normal completion or from an enclosing handler prevents the fold.
   Existing compiled rest, async and loop cases exercise the smaller sets.
4. **Owner and reuse.** The array-pattern normalizer continues to own folding.
   Its replay liveness uses the original predecessor and dispatch index and
   one worklist of changed instruction/word pairs. The wider representation
   introduces no graph or retry. The old sequence adapter retains the compact
   one-word path. [Root cause, regressions and integrated parity](status.md#仓内动态-abc-35658de7--宽寄存器集合中的数组解构2026-12-04).

### Strict array rest with live prelude constants (2026-12-02)

`NormalizeArrayPatterns` reuses its checked rest prelude and exit liveness
when a zero or unit initializer survives through local scalar copies. The
original literal and copy dependencies join the fixed Step retention plan.
No runtime layout, slot number, or source spelling establishes liveness.
Abrupt writes and collector bounds have their own checks. The surface
borrows `BindingInitializers::evaluations` to cross already omitted inert
statements. The expanded rest still executes strict indexed Set when its
result has no source binding. An omitted effect and an observable write to
an enclosing handler remain independent obligations. Reproduction and
variants are linked in the f1032/34117 status entry.

### Pending transfer copies after chained iterator closes (2026-12-02)

The source close unit contains its local transitions. Normal edge-copy
placement queries the same qualified completion relation through all implicit
continuations of the pending transfer. It borrows its existing order and
terminal identities. Every accepted successful path has the same last
exited iterator and equivalent original copy program. An implicit relay
with a still-required edge copy, a changed pending transfer, or a distinct
resume scope cannot use that placement. The source jump still witnesses the
exact lexical target. Exception stages retain independent reaching-value and
throw checks. No new graph or per-action path enumeration is needed. See
the f1033/94761 status entry and the 2/3-level differential tests.

### Fixed method receivers read by native field initializers (2026-12-02)

A native field cannot name private storage created in an earlier static
block. The existing snapshot planner can propagate a proved inert `this`
of the same method owner to a field use even when a second local observation
prevents immediate bidirectional pairing. Unique covered use, private
writable storage, absence of closure observations, callable ownership,
normal completion, exception context and source name checks still apply.
Getter values retain normal motion proof and cannot use the fixed receiver
rule. Existing scope and expiring-cell checks are unchanged. See the
f1033/125128 first-failure trace and ordinary/Sendable field behavior tests.

### Guarded module reads entering implicit iterator close (2026-12-02)

A verified module load and its guard share one native GetValue. The raw
exception bundles can contain only private transport while the eventual
handler still requires a snapshot. `PlaceCloseStages` keeps the load's
already validated save when its read and guard have the same original
dispatch, iterator protocol and exact derived public slot values. The
existing coverage represents the guard's separate close entry. A different
handler, protocol, snapshot, or existing execution owner keeps its original
placement. Branches, multiple reads separated by state changes and closure
errors are tested in `loop_member_selection.mjs`; no new graph or re-solve.

### Catch binding reuse without duplicate snapshots (2026-12-02)

A private join can carry the same already materialized catch value on every
incoming edge. The existing Phi identity proof can reuse that catch binding
independently of whether two exceptional Before sites share a materialized
snapshot. The unresolved Reference scheduler now tests each premise for its
own existing candidate. The candidate still has to preserve the exact callee
read and independently replay availability, selected evaluation, effect order
and catch staging. Distinct incoming slot values have no identity witness.

### Shared decision entries into a native construction arm (2026-12-02)

A construction's private effects may start at one block reached by several
original short-circuit ports. Reuse the branch owner's exact normal-edge
census in selection discovery, scheduling and independent publication replay.
Every proved port targets the same entry, the original entry is included, and
the verified decision exhausts its normal predecessors. Event coverage and
dominance remain independent. The existing Reference interval still checks
evaluation order and exact operand ownership. An unrelated normal entry
fails the census and an exceptional edge cannot supply a native arm.
See the SharedDaysFormView evidence and compiled behavior regressions
in short_circuit_reference_prefix.mjs.

### Forwarded handlers on a close path with live catch storage (2026-12-02)

A handler with an exact same-payload rethrow can still own the only
source placement of a live catch snapshot. Forwarding into an entered
qualified close preserves the physical handler when its retained storage
can reach a later visible catch with varying inputs. The existing
completion order supplies the route and the existing varying-phi and
protected-range checks own the retention decision. A close with only
private protocol state and an observer of the exception payload can
still erase the transparent handler. No new graph or completion solve
is needed. The iterator close transport suite covers isolated and nested
forwarders, multiple throwing entries, close ordering and live state.

### Inert close preparation in an ordinary protected range (2026-12-02)

An ordinary try can intersect a verified close's private register preparation
or branch on the already proved close flag. Its original handler stays in
source when its body contains no reachable observable close event and its
handler contains no close member. The close boundary extends its existing
instruction prefix census with an observable count and uses the same typed
effect classification as the transport proof. Original entry, exit, private
state and exception checks still apply. Existing protocol-associated ranges
retain their role-specific checks. O0/O2 relocation varies only the protected
range, and a visible catch of a close error distinguishes the rejected
observable overlap in an Ark Previewer trace.
[Extent, verification and remaining gaps](status.md#外部-f1057--用户-try-中的迭代器关闭准备2026-12-02).

### Member arguments within a staged array element (2026-12-02)

The existing `ReferenceArguments` forest distinguishes a staged array's
element ancestry from an actual member argument occurrence. A standalone
array's ancestry is a fallback. A nested invocation's argument owns its
local Reference unless a real enclosing Reference already owns the combined
interval. The forest fold and direct occurrence query use this precedence.
The enclosing array still owns its allocation and indexed element write.
Selection and Reference verification still independently check the exact
argument occurrence, value availability, callee and receiver identity,
effect order and exception boundaries. It reuses the existing topology,
index and completion-order query.

An independent compiled array element and its nested-object equivalent fail
at the same Reference as the repository record. Controls use a single
selection and a direct object field. The index regression
checks the same element with a genuine enclosing Reference, with an unknown
local Reference, and with a receiver occurrence. See the SharedIndicesFormView
status entry for result and verification scope.

### ABI receiver operands in captured formal defaults (2026-12-02)

The joint parameter proof owns initializer operand scope, default ordering
and private cell initialization. A live language value from the ABI receiver
can feed a captured formal's initializer alongside an earlier formal and a
previously supported entry value loaded through a cell. The same entry
translation checks the callable contract and owner in tree construction
and verification, including a pure copy or a cell read of that entry.
Pre-super receiver access and a direct ABI receiver in an arrow still
require a different source binding proof. Register-only defaults retain
their existing arity marker route. This change uses the existing joint cell
default certificate without additional graph construction or proof attempts.

See the f1039 evidence and `captured_parameter_expressions.mjs` for
independently compiled named and computed members, member calls, mutation
of initialized formals, and the derived-constructor timing counterexample.

### Predicate selections in private array operands (2026-12-02)

An eager array element or spread can consume a conditional whose predicate
has its own selection. The original occurrence, its eager continuation and
the effect interval decide placement. A keep edge is required only when the
earlier value has that original keep observation. The candidate uses the
same reverse continuation index for a single predicate occurrence. When
that selection has completed by the array allocation along the original
corridor, its separate evaluation stays outside the array's interval.
Discovery and publication use the same boundary and independently check
the original spread, cursor, argument and exceptional events. This reuses
the checked construction, existing corridor and event indexes.

Compiled element and spread variants exercise branching predicate reads,
composed optional invocation, and iterator faults. In the control with
a predicate completed before the allocation, the emitted getter still
executes before the iterator. A further control has no spread. See the
HourDataCanvas status entry for source parity and scope.

### Closed pure values consumed inside selection arms (2026-12-02)

The existing closed-expression pass owns dependency-free, non-throwing
pure values with one verified eager occurrence. A construction arm may
need such a value before its nested selections and Reference are ready.
Readiness borrows the existing source-use census and the common placement
predicate. The proposed use must belong to the original arm's operand
forest. The ordinary placement pass publishes the result at its existing
stage. The arm census and expression checks still verify the original
operation, origin, occurrence and event boundaries. A property getter
stays a real effect even when it occupies the same operand position.

Compiled nested conditionals exercise the same proof with and without a
closure, through parameter and global receivers. Their tests check member
lookup, guarded imported calls, coercion, and abrupt execution. A getter
prefix continues to fail the unrelated movement obligation. See the
WeatherConditionDaysCard status entry for evidence.

### Base private initializer timing across constructor defaults (2026-12-02)

The stored-initializer proof owns the actual base constructor, its original
call position, lexical slot, and fresh receiver. It can commute the native
field call across an effectful prefix only if no register alias or implicit
frame observation grants those effects access to the new object. Forward
joins retain a may-be-receiver fact as well as exact call identity. The class
then independently verifies that the initializer has no externally observable
effect beyond defining its own certified private fields on that receiver.
Language coercion, mutable field callbacks, reentry and protected prefixes
retain the original refusal. Numeric negation reuses the common operand-domain
proof, including the pinned legacy representability exclusion.

The ordinary and phased constructor readers consume the same sealed call and
check its original PC, slot and instruction encoding after reopening the same
file. They do not derive another prefix or graph. Existing field operand and
source coverage checks still validate the actual owner and native syntax.
The fixture matrix distinguishes ordinary and computed defaults on another
object, a mixed receiver, a receiver observer, a field getter, and an inert
default with an independently effectful initializer.


### Bound private observations in phased argument prefixes (2026-12-02)

`OperandSelections::Prefix` failed to classify a bound private observation
before it could verify the original reads of a nested member Reference.
`DescribeEvaluation` already distinguishes private field reads, brand tests,
writes and definitions. The selected argument prefix now consumes that fact
alongside the corridor's existing classification. The narrower placement
leaves root selection for other corridor users unchanged. The initial shared
corridor change shifted generated local and catch names in an already
complete straight-line private class.

The same prefix accounting checks both reads and brand tests when they have
one enclosed use, match the original catch dispatch and preserve the earlier
operand order. The evaluation and source consumers still check the class and
private ordinal, the receiver, and the exact owned operation. Writes and
definitions retain their own storage obligations.

The `private_record_prefix_source_test` cases check single or nested arguments,
named or computed members, module-global or formal receivers, private brand
tests and a private write requiring storage ownership. The baseline refuses the
five positive forms at both optimization levels. The SDK-compiled cases use paired Node observations of member lookup order,
receiver, short-circuit and exception identity. Separate Ark replays cover
brand checks and member lookup order using byte-identical fixture output.
A straight-line private member and ordinary input shapes provide unchanged
controls. The direct private member callee and a private write requiring
independent cross-phase storage remain outside this evidence.

### Class observations and mixed private field initialization (2026-12-02)

The original class-use census and environment-slot reaching-Commit solver
already model the successful private installation at a direct observer.
A known class passed to construction or read by a member uses the same
original frame, captured initializer slot and reaching write as a module
store. A module store continues to describe publication. Eligibility for
the retained instance initializer follows the checked observation instead.
The original class-use census runs only when EnvironmentFrames has a
reachable class creation in the same physical frame as the private
installation. This also admits a no-store module. The same topology,
register identities, captures and slot solve serve all observers.
Independent tests measure one new original class SSA per no-store positive
and no added solve on the final f1042 package.

The entry's existing time limit covers the original constructor signature
and private window. Keep them only until the installer proof binds to the
working graph. A rejected constructor can use the same verified cleanup
graph for the existing prefix. The working proof is borrowed by class
preparation, projection, final tree verification and printing. The static body's private
slot resolves through the same environment index at its actual creation.
An exact construction effect chain places installation before a possibly
present static call. Field emission checks that the two initializer bodies
own the same class and together define every original ordinal once.

Independent SDK cases vary direct construction, result export, publication
of the class itself, a global observation without module storage, public
and private static definitions and a separately installed getter.
The shared escape proof still refuses early visibility of the class
receiver. Additional unproved captures or receiver observations inside
static initializers and the phased/private definition path remain open.

### Standalone roots in phased statement selections (2026-12-02)

The source-control bind is the owner of statement selection replacement.
A graph candidate can cover every phi input while a separately retained
allocation or invocation still has ordinary statement placement on a
conditional arm. The original body verifier observes the intervening
statement before the candidate branch. Statement-backed selection binds
therefore account for final evaluation roots on their existing arm path.
Each known expression prefix or arm effect borrows its assigned occurrence.
An independent root, including an independently published literal commit,
keeps the arm in ordinary control. A non-executing jump keeps its anchor.
The arm binder consumes its ordered effect and child-prefix ranges in full.
Discovery admits a nested child before the containing arm accumulates any
effects, so the nested child's own list cannot consume the enclosing one.
The original tree verification still checks statement and edge identity,
operand values, snapshots and exception order.

The API 18 O0 and O2 regression covers observable element reads, one or
two dynamic fields, constant elements, the postponed member call and
both synchronous and awaited calls in an async body. False predicates and
throws before the array, in its elements, in the call and after the join
verify that the existing placement owns the correct execution interval.
No secondary graph or solver is needed. See the Home.ets status entry
for the real record and the preceding baseline evidence.

### Dispatch for a nonthrowing eager argument (2026-12-02)

A pure comparison can own a selected value while its conditional getter
must retain an exception dispatch. The comparison has no throw exit. The
existing exact single-use argument and member Reference indexes identify the
actual outer invocation. The selector retains the comparison as its syntax
consumer and uses that invocation's dispatch when checking its own prefix
and arms. Publication records a dependency in the existing group closure.
Without a surviving outer Reference proof, the argument cannot borrow its
dispatch. The original effect order, catch snapshots, stored values and
receiver proof still apply. The previously materialized argument before a
callee and the separate catch before an invocation retain their source
placements. The Home.ets status entry links early and late comparisons,
ordered nested calls, observable getter effects and absence counterexamples.

### Middle observations in a scoped selection domain (2026-12-02)

A retained intermediate result can interrupt reverse traversal from the tail
expression while an earlier selected value still has a verified local use.
The tail walk alone can omit that earlier use, even though the scoped
continuation owns it. For an ordinary local interval, seed its original
`InlineUse` consumer within the existing domain. The continuation remains
the existing candidate and supplies no movement justification on its own.
The reverse interval proof and the independent forward replay still consume
each exact use once, account for intervening events, and reject a different
owner or reordered evaluation. Construction and member reference domains
keep their own effect checks. There is no extra graph or reanalysis pass.

Pinned API 12 and API 18 O2 modules exercise an observable predicate,
multiple later selections, direct and closure consumers, and chained
construction terms. Getter throws, method replacement, receiver identity,
coercion and result traces exercise the order constraints. The corresponding API 18 O0
form still has its earlier evaluation ownership refusal. See the
[MultiDayWeather status](status.md#仓内动态-abc--multidayweather2026-12-02)
for byte parity, count attribution, and extended compiler controls.

### Retained argument snapshots around an inert default (2026-12-02)

The removed strict comparison still identifies the original entry formal at
the recorded function length. An own-frame argument snapshot and a private
store of that exact previously visited snapshot can precede the comparison.
The existing inert-default entry scan reads the checked frame fact and the
same-revision cell storage plan. The source signature adds only an intrinsic
undefined initializer. Raw argument values, snapshot execution, source
capture, cell storage and exception locations stay attached to the original
body. Native arguments still require their independent callable and argument
slot proof. A different value, incoming cell or store with additional effects
does not acquire this premise. Effectful defaults keep their own pre-default
environment and observation checks.

Code compiled for API 12 and 18 varies direct and captured arguments,
receiver and additional formals, escaping snapshots, and a later actual
default. An unoptimized explicit initialization and an ordinary no-default
comparison provide separate controls. The fixed fixture observes length,
arguments identity, receiver capture, mutations and real default exceptions.
The scan reuses the existing original entry region and performs no extra
topology construction. A split before the retained comparison and the
phased argument/default interaction remain separate coverage.

### Saved eager operands spanning a nested arm (2026-12-02)

When a saved non-callee operand precedes a child selection in a lazy arm,
its original eager observation can be in the selected suffix after the child.
The local proof for that suffix leaves the preceding operation in the outer
statement region. In the pending member Reference route, an unowned
cross-region operand with an exact indexed use therefore requires the
existing enclosing construction interval. The original conditional path
remains available when its argument prefix already owns the operand.

The arm trial can consume a complete, as-yet unpublished child selection
with one exact eager use in the same interval. The child can propose an
occurrence but supplies no permission to skip a branch, move an unrelated
operation, or borrow a receiver. The existing Domain checks original events
and order before any placements change. The branch and its Phi publication
then participate in the same rollback as the saved operands. The shared
completion index is refreshed only for affected operations and values.
The independent verifier still consumes published selections and their exact
original interval, using the same edge and Reference requirements. A
retained predicate use cannot be proposed through this route. No graph or
solver is added. The existing domain attempt may now check a previously
refused interval.

API 18 O0/O2 variations cover source allocation, captures, direct and nested
arguments, optional reads and compound predicates. Their Node counterexamples
check lazy execution, receiver identity, a change to the method after its
initial read, getter and coercion order, and the location and identity of
thrown values. See the SortCityList status for precise baseline failures and
the independent real-method observation oracle.

### Saved direct callees spanning a nested arm (2026-12-02)

The original callee occurrence of a no-receiver invocation can be later
than a checked or captured read within the same conditional arm. A separate
local proof for each nested argument cannot own the callee read at the start
of the arm. Direct invocations also lack the pending member Reference that
would otherwise defer the ordinary selection. At discovery, an exact callee
occurrence without independent argument-prefix ownership now requires the
same full construction interval used for saved non-callee operands. This
preserves the normal provisional and published Reference contracts.

The existing construction trial and verifier still consume the original
callee occurrence along with the nested choices, branch edges, event order
and invocation. Here the outer invocation already has a native member
Reference route; this does not create a new proof route, graph, or solver.
A direct or captured callable uses that same path if it meets the same
conditions. An entry argument needing no observable read retains its prior
processing. The existing reference, snapshot and receiver restrictions
continue to apply to multi-use, phased, or separately placed values.

Pinned O0/O2 cases exercise checked globals and captured bindings under
boolean and optional predicates, with independently replaceable callees,
nullable arguments and observable result coercion. A missing checked name
must fail before any inner argument effect and only on the taken arm.
Separate receiver checks distinguish outer and nested member invocations
from the unbound direct invocation. The RealTimeCard status links baseline
attribution, adversarial event traces and byte-level comparisons.

### Joint selection ancestry through a computed literal field (2026-12-02)

A value selected by optional access may have pure tests and an exact
unchanged keep edge before its final use as either the key or value of a
computed field. The former joint-use census recognized the keep and tests,
but stopped its consumer ancestry at the computed definition. This left the
complete object interval without the intermediate selection owner.

Use the existing staged definition membership and exact base operand of a
computed own data definition as a candidate literal owner. The key and RHS
are separate occurrences. Base transport is not an extra observation of the
private object; a different or escaping receiver cannot use the same premise.
The existing joint-use census, native object interval, field event ordering
and independent replay still check every participating observation. This adds
no topology or additional construction path. Previously unvisited validation
can now run after the record is admitted, as measured in the status entry.

Pinned O0/O2 cases cover selected keys and values, an earlier saved fallback,
returns and member arguments. Primitive keys, including symbols, duplicate
keys and `__proto__`, verify own definition behavior independently from Ark's
key coercion order. Mixed groups with a preexisting named-field admission or
separate operand ownership failure remain explicit coverage boundaries.

### Joint selection ancestry through copied and named literal fields (2026-12-03)

A staged spread and the named fields after it must share a native object
interval. A selected field can reach that interval through several private
nested objects. The same exact base and stored-value occurrences used for
computed fields identify the parent chain. The literal planner records when
staged definitions require native syntax, then checks that fact in its
existing verification loop. Source placement and phased composition use that
checked fact without scanning the definitions again.

The O2 lowering can put the default before both tests and send the kept
operand directly to the shared join. The joint keep UseId identifies the
join's result as an expression candidate in discovery and replay, even
after placement replaces its provisional literal owner. The sole-use check,
original incoming values, effect order and private interval proofs remain
independent. The exact keep occurrence supplies no permission for snapshot
reuse, an escaping object, or a second field observation.

The compiled corpus includes direct and nested named fields and closures at
O0/O2. A value exposed before a later property assignment continues to use
Set and calls the inherited setter. Try-protected spread with a selected
field currently needs the separate phased native interval proof; the normal
ownership result does not discharge handler visibility or dispatch.

### Solver state lifetime across completion entries (2026-12-03)

A closing handler can have hundreds of incoming exceptions with distinct
payloads but share the same suffix. The completion solver keys each state
by its original entry. Its transitions preserve that key. A common
worklist used to retain the explored states and persistent SSA
environments of all those disjoint queries at once.

The solver now shares the existing raw-event and SSA indexes across
entries and keeps only one entry's visited states and dynamic environment
interning. The worklist borrows the visited set's stable states. Publication
retains each original entry, exact exit and original or replacing exception
payload. It drops the final scratch before reserving the result rows.
State and work limits remain cumulative across the query. The verifier
runs the opposite entry order and the opposite frontier order against the
original facts.

A raw-bytecode fixture exercises shared close suffixes, both exception
priorities, mutated entry-to-payload correlation and whole-query limits at
200, 201, 400 and 800 incoming edges. The RdbTaskPool example has 307
incoming edges and distinct original exceptions. It reaches a later
control-stage memory refusal after this repair and the independent file
storage lifetime experiments.

### Branch-local keep in a native computed field (2026-12-03)

An inner choice can feed a nullish test and one unchanged incoming edge
inside an enclosing field. Another arm of the enclosing selection can reach
the result join without running that choice. Global dominance remains
required for an independently published local route.

When the exact consumer is inside a staged, private native computed
definition, the existing expression-owner index identifies that field.
A prefix with the same enclosing selection as its consumer can retain the
value at its first observation. The original tested value, roles, keep
edge, target join, and field evaluation interval remain checked by joint
use, selection-domain and tree replay. The field index runs before these
queries and is shared with the checks that already use it. No new topology
or path analysis is needed.

SDK18 and SDK24 O0/O2 cases combine dynamic keys, nested nullish selections,
a side-effecting key, and ordinary named fields or escaping stores. A
previously saved late key still needs its separate literal order proof. A
broad scoped save affected temporary numbering in two preexisting call
arguments. Their byte and position parity guard verifies that the new
placement belongs only to a proved native computed-field domain.

### Late immediate leaves in a native object field (2026-12-03)

A primitive used by a native field and again outside the construction
can be saved after allocation. For example, an optimized build may save
the second optional index near the first field and reuse its number
after an await. The original leaf-placement check requires the
definition before allocation even when the established literal proof
can spell the primitive directly at each use.

Extend the existing field use census with the explicit immediate proof
for the original SSA producer. Publish the result through the common
literal plan after the requested construction and the selection plan
pass their independent effect, execution count, scope and exception
checks. This keeps every original field definition in its native
construction interval. A getter or allocation has observable work or
identity and retains the original availability requirement. The
verification and printing paths use the same repeated-immediate proof.

The compiled cases exercise an async comparison, independent object
keys, optional reads of two changing inputs, and a late getter that
must keep its read point. The original compare admits the O0 lowering;
the O2 failure uses the same optional read and an exposed late save.

### Operand elision and retained exception evidence (2026-12-05)

An established short-circuit domain can exclude a source arm while a
checked exception occurrence in that arm still needs its syntax owner.
Reachability and ownership are independent. The operand-elision pass uses
the current projection's physical evaluation demands and staged writes to
decide whether a proposed drop removes one of those owners. It follows
current replacements and reads the existing expression order, with no CFG
copy or new reachability solve. The index is built only when there is an edit
to check and a retained obligation to query. A disjoint subtree can still
be removed. Changing the exception relation requires its own checked proof.

The stage-retention test checks a physical save, result checkpoints, an
unrelated subtree and a later replacement. A primitive transport is a
terminal occurrence. The targeted record additionally exercises a
definitely untaken async arm that owns a property action and catch saves.

### Forwarding an ordinary phi through a conditional join (2026-12-04)

A conditional join can carry a newly computed expression and a second
value borrowed from a dominating phi on every incoming edge. A second
physical binding for that inherited value can hide the expression's sole
copy owner. The equivalent-phi mode now uses the existing value equations,
dominance and activation proofs for the ordinary forwarding join. A bypass,
a distinct incoming value or a different loop activation cannot establish
this identity.

The exceptional snapshot proof can also read the original binding for a
pure staged copy of that value. Its language domain and availability must
agree. Every use must name an exceptional edge or a normal phi input whose
copy the same binding proof already removed. In particular, replacing a
saved read inside a still executable parallel copy could change which value
that schedule reads. The operand and flow verifiers retain their independent
control, ordering and exception checks. This extends the existing retry and
uses no additional graph or stored reachability index.

The added SSA fixtures compare an inherited join against an additional
retained parallel-copy destination and a branch that bypasses the original
binding. The cycle cases exercise successive activations and increasing
chain length. Independent compiler fixtures cover neighboring single and
nested optional expressions inside a member argument with a catch.

### Normal-result and iterator saves on one exception edge (2026-12-04)

A retained catch can read the result of an earlier call and an independent
loop-carried value along the same original throw edge. Before projection,
normal-result staging already proves the first slot at every demanding edge.
The existing loop entry and repeat-edge proof or the close projection may
own the other slot. A method containing a result save can still need loop
snapshots. A close bundle containing one result save can also need a physical
save for another slot.

Use the checked result-slot status in iterator discovery and placement. The
operand verifier retains the per-edge result demand even when an implicit
iterator operation takes ownership of the edge's remaining saves. Semantic
replay verifies the reaching write of each demand at its projected exception
port. An eliminated handler still cannot retain its private result binding.
No additional graph or retry is needed. The compiled fixtures exercise the
initial and updated value through direct throws, later loop steps, early
exit, and nested rethrows with a close failure that must preserve the first
exception. Fixed and changing values cannot substitute for one another.

### Shared immediates in a phased member argument (2026-12-04)

A saved primitive can supply both a predicate and a value in one of its
arms. The predicate's use may be absent from the data-flow ancestry of the
call until the selection is recovered. Requiring an argument owner for each
read before retrying would make discovery depend on its own result.

The existing member argument retry requires a known use in the affected call
or an already checked argument scope. An unclassified use can read the same
immediate because `ImmediateCopyOperand` proves that the original definition
is an effect-free language value with no object identity to create. A use
owned by a different call still stops a proposal from the ancestry index.
The existing plan checks the original reference, effects, exception edges
and every recreated operand on the same value graph before publication.
Eligibility uses semantic facts instead of register allocation, adjacency or
the number of branches. Repeated evaluation of an observable getter remains
disallowed.

`phase_argument_immediate_source_test` checks an independent conditional with
a shared fallback inside a member call, the same call in an object field,
and reads of an effectful index. The long short-circuit chain still has a
refusal at O0. The shorter selection is covered at both optimization levels.

### Bare keep edge in an eager native field operand (2026-12-03)

A staged native field can consume a selection through an eager expression.
For instance the original keep edge of a nullish fallback can go directly
to the call that supplies the field. The selection already has one phi and
one eager observation. The earlier discovery recognized a direct field
input but lost the same owner across the intervening inline expression.
The object route then had no certified selection for its last definition.

Extend the existing candidate expression root walk to recognize a private
staged computed key, computed value, or copied source as an endpoint. The
particular original operand is required. A receiver or construction base
cannot qualify. Use this endpoint only for the bare-arm ownership query.
The original predicate and phi consumers retain their existing root view.
The original allocation must be available at the branch. A choice evaluated
before the allocation can retain its own statement and storage.

The owning literal and selection interval still verify each original
definition, incoming edge, occurrence, execution count and ordered effect.
A selected argument does not move a getter or turn an explicit receiver into
an ordinary call. The source replay reconstructs the same private field path.
The unique-use root index runs in its existing linear walk. Cross-block
availability uses a single checked dominator result in this discovery
and shares any locally checked result with the existing arm census.

The regression compiles two optimization levels, varying the number and
positions of fields, later observations of the finished object, and a
selection evaluated before allocation. It checks the output descriptors,
receiver, nullish values, replacement of the outer callee during a getter,
and abrupt completion at later observations. Phased construction still
requires its separate effect and exceptional-dispatch proof.

### Retraction inside an eager operand interval (2026-12-03)

One eager expression can own several original snapshot definitions. A
later projection may advance the first observation of a saved value.
Restoring that definition as a standalone root invalidates the preceding
snapshot prefix of its enclosing eager expression. The earlier effects
must still run before the new root.

Use the original ordered operations and exact operand ownership to
propagate the latest restored boundary up that expression and down its
owned inputs. Only the affected blocks need replay of this placement
decision. The transient cutoff does not add a graph or establish
cross-region motion. Later or unrelated snapshots retain their proven
placements. The existing snapshot, selection and tree verifiers still
check the first read, event order, language exceptions and receiver
identity independently.

The compiled tests vary the later selection, preserve a separate
intervening call, and exercise observable key conversions and lookup.
The restoration proof test covers a nested earlier operand, a later
snapshot in the same expression and an unrelated expression in the
same block, including widths 200, 201 and 800. Phased cross-region
snapshots still use their separate corridor certificate.

### A guarded callee inside another Reference's selected argument (2026-12-02)

The first read of a method used by an optional call is observed by its
original nullish tests and by its one original receiver invocation. When
this selection is an argument, the enclosing invocation's Reference starts
before that read. Treating it as a comma-expression root would separate the
read from its Reference or introduce another lookup before the same guard.
The enclosing interval instead consumes the original predicate snapshot.

The existing phased predicate census checks the guarded callee once per
eligible read in that census. The existing argument-demand table limits this
query to a selection used by a member Reference that still needs a proof.
The owner meet must lead to the same first predicate that reads the saved
method. The outer prefix verifies
catch and local staging, then checks the exact ordered effect edge into the
predicate. The snapshot continues to belong to the original guarded
Reference, and does not occupy a second source prefix. The arm and call
verifiers independently keep receiver identity, conditional execution and
original exception edges. Previously unproved explicit callees continue to
require their own available Reference proof.

Pinned O2 cases cover both nullable methods and nullable bases, dynamic or
named lookups, getters, nested arguments and resumed or caught execution.
They observe that a noncallable value still evaluates its call arguments on
the selected path and throws after the lookup, and that replacement during
argument evaluation cannot change either previously read callee. An optional
invocation used by arithmetic reproduced duplicate publication in the first
candidate. The same ownership query marks it as an implicit predicate read
for ordinary and nested predicates as well. O0 callee storage with multiple
ordinary uses remains a separate admission boundary.

### 外部 48978 的异常到达和词法声明

`EnvironmentFrames::NestedExceptionArrivals` 对已有帧 SSA 的原始入口按物理前缀分组；
条件是共享可确认的尾部帧。注册分配、重复调用、块拆分或 pop 后重抛不需要匹配指令串。
不同尾部由另一个选择者控制时，当前二路表示缺少共同基准。
`AnalyzeEnvironmentBindingTransitions` 沿原始异常图重放成功分配和 pop，检查每个
观察点两侧的声明。分组与声明身份均不能证明动态单元仍在 catch 作用域、读具有相同
TDZ 行为或 marker 在下一次浅帧异常前已经复位。真实样例及
`CheckManyBindingArrivals` 覆盖的范围见状态页。


同一帧深度与槽号可能索引不同的活单元。复用条件为两个异常入口集合能在原帧图上
区分、每次原始观察都能证明声明身份，且打印位置仍保留这两个单元的可见性、TDZ
及异常目标。早于第一次局部分配的失败、循环内抛出和 pop 后重抛分别覆盖三类入口。
当两个类别对应多个源语句时，所有语句都消费同一份最终 RecoveryFlow 的有效边。
语法投影可将原始操作纳入一个可选调用。此时原操作仍按自己的 owner、property
和异常出口逐项验证，置位和正常复位移到同一打印器实际使用的投影根。多出一次
可能抛出的 getter、绕过正常复位或不能证明 named cell 的访问都不能授权打印。
当前的有限表示要求局部候选在本次调用内只安装一次；同一分配站点反复激活、
多个相互独立的汇合、捕获创建和写入继续保留原有义务。
[发布模块的 328 组验证](../../../artifacts/decompile/f1056-frame-48978/published-8df098f9-oracle.log) ·
[异常入口和投影边界的 Release 测试](../../../artifacts/decompile/f1056-frame-48978/published-regressions.log)。

### 捕获布局及相位对象选臂

捕获写入使用相对于方法入口的帧布局，只需区分访问本次调用分配的帧和访问
创建者的帧。不同创建位置可通过父布局和槽数合流。使用该布局的查询仍验证
词法深度、槽边界及每个外层写，源码身份仍由物理帧图独立验证。不同布局
即使只观察共同有效的槽，目前也不会合并。定向测试保留不同槽数、越界以及
源码身份必须写回原分配的反例。

含已封存内层选择的对象可以向消费成员调用提供精确的外层 Phi 输入。负责
构造区间的对象分析从已有字段归属和效果序证实各对象，首次相位选择发现的
成员调用归属索引筛除独立观察。相位选择证明仍在原图上认领每条来边，检查
接收者、顺序及异常范围，并在来源判定的旧位置保留前缀执行。原始来边、
分配身份与消费关系均按已有类型辨识。未能一并证实的候选归属会撤回，
同一判定中属于单臂的旧前缀也保留原计划。编译等价、独立多处观察和延迟
查找方法的反例见[仓内 2920983 状态](status.md#仓内-2920983--闭包捕获与字面量选臂2026-12-03)。

### 当前选择与已完成子选择共用同一调用前缀

对另一个表达式登记完成位置，只证明相应依赖可以消费该选择的结果。
遍历当前选择自己的前缀时仍要抵达它的原结束点，属于该选择的谓词或
搬运也必须进入原有事件校验。消费真正已完成子选择时才跳过其区间。
对同一操作的两种解释以现有分支与所有者身份区分。挂起后的调用、
嵌套已完成分支和同一值的后续测试均可复用前缀遍历。顺序对照包含
接收者求值时替换目标方法和两级调用位于同一 try 内的抛错。

### 无常量区的暂存对象字段仍可拥有已测试值

联合使用分析沿字段的确切 base 归于对象分配。常量区不是该分配参与
构造的前提。无缓冲对象的字段由既有 `LiteralPlan` 证实为暂存定义时，
可复用原来的归属。普通属性赋值和额外读取仍按原语义计入，不能用暂存
事实跳过对象逃逸、求值顺序或属性定义的证明。回归覆盖有无可选与空值
回退组合、可改变结果的动态键和继承的 setter。Ark 实样验证键求值在
字段值之前、键转换在字段值之后，源码继续使用 ArkTS 的相应契约。

### 嵌套 eager 参数使用当前消费者的确切用点

已完成的后续选择可以在构造或普通 eager 消费者里提供一个参数，即使
两者最终属于另一个外层调用。后续参数既可能使用原来保存的中间值，
也可能沿内联链到达自己的消费者。后续选择表按原消费者查其用点，
耗时查询的缓存只随当前消费者的验证区间存活。未能到达该分支时其
谓词的前置事件不能提交，进入原汇合点也需要原本的异常派发与组
依赖证明。不同参数的 getter 和对象接收者始终独立求值。


### 2026-12-04 嵌套循环的外层退出前缀

1. 首个失败义务是内层循环只有一个普通续接。`endObject` 的同一内层循环
   有两条原始边，分别经 23 完成外层退出和经 24 继续外层迭代。原入边普查
   将块 23 放进外层，随后 `Exits` 同时看见 23 和 24 两个内层续接。
   独立编译的 SDK API 12/24、O0/O2 案例在原实现报同一拒绝，均由外层条件
   和内层提前退出抵达同一后继。
   [原样本控制图](../../../artifacts/decompile/end-object/graph.trace)。
2. 普通读写、条件分支和汇合都可以出现在外层退出前。图级检查同属的两个
   前驱、额外的独立前驱，以及 200、201、400、800 个前缀块的行为和增长。
   Node 观察退出前的调用、普通内层退出和异常身份。涉及原生迭代器关闭
   和保护区的阶段投影需要自己的完成与清理证明，仍由原有路径处理。
3. 在普通控制流中，前缀的全部原始入边来自同一内层作用域，才有替代归属。
   多个同属前驱可以合流。额外独立入口无法获得这个证明。此候选只有在原
   续接规划及已有嵌套推导未解决冲突时使用。独立的控制校验仍逐边验证
   内外层出口、标签目标与拥有者。
   [定向回归](../../../artifacts/decompile/end-object-verify/ctest.log)。
4. `ExtendLoopExitCorridors` 在原入边普查里携带来源作用域。它移动已有
   候选缓冲区供循环规划消费，未增加邻接表、CFG 或求解器。需应用候选时
   重新检查原弧的退出目标，保留一次独立的区域校验。原整包构图和求解次数
   不变，已有 13,965 份源码逐字节一致。
   [整包对照](../../../artifacts/decompile/end-object-parity/compare-modules.log)。


### 2026-12-04 条件读取前的闭包参数保存

1. `rxjs/audit.mjs` 方法 `781147` 的首个可见拒绝在 PC 84，成员引用
   的属性值仍是 `kEffectSnapshot`。原字节码在条件前把当前参数保存到
   闭包槽，真分支读取同一个入口参数时，旧赋值提案试图把该保存折叠到
   分支内。两处执行次数不同，求值规划遂撤回整个方法的赋值提案。另一个
   写入原可用作调用实参，撤回后却截断了属性读取到调用的效果区间。
   [原指令和反汇编](../../../artifacts/decompile/end-object-verify/audit-disassembly.txt)。
2. SDK API 12/24、O0/O2 的独立用例复现了同一 `kEffectSnapshot`。
   去掉条件前的参数写入，或者分支读取一个独立快照后，原实现恢复成功。
   实编译对照包括调用结果作为接收者、被守卫的导入和计算属性读取。
   [基线复现](../../../artifacts/decompile/end-object-verify/audit-nested-repro.log)。
3. 普通求值中，调用入口的同一个保留快照可在不同次数执行的路径上读取。
   赋值作为 eager 实参前检查写入和读取位于已有的同次数执行序列。
   仍要通过原有用值普查和效果顺序校验。Phi 输入仍按原边验证。
   Node 对照验证跳过调用时仍保存参数、属性 getter 与工厂函数的顺序、
   接收者身份及异常身份。闭包读取直接观察写入后的值。
   [定向回归](../../../artifacts/decompile/next-audit/audit-ctest-final.log)。
4. `BuildAssignmentValues` 借用 `EvaluationSequence` 已经用于同一规划
   的序列。提前过滤无法调度的 eager 写入，保留另一项合法提案。普通求值
   和独立校验仍用既有的效果顺序检查。没有新增 CFG、邻接表、求解器
   或重试。跨阶段和 Phi 保持原证明路径。


### 2026-12-04 条件实参中的后缀更新事件归属

1. `rxjs/switchMap.mjs` 的 `805246` 在 PC 57 调用已保存的 `next`。
   条件实参的一条分支执行捕获计数器的后缀递增。普通求值已经成组识别
   捕获槽、`ToNumeric`、更新和回写，条件臂的覆盖索引却仍把已归入
   后缀表达式的事件看成独立根，无法封闭实参并保留原成员引用。
   [反汇编](../../../artifacts/decompile/next-audit/switchmap-disassembly.txt)。
2. SDK API 12/24、O0/O2 的直接和嵌套闭包在原实现同样拒绝。无条件
   实参中的后缀更新、条件只读输入和先独立求值的实参在基线均可发布。
   新增实编译对照覆盖点号与计算键、++ 与 --、BigInt、负零、失败的
   数值转换、回调抛错以及取到方法后实参替换同名属性。
   [原基线](../../../artifacts/decompile/next-audit/switchmap-repro.log)。
3. 只把现有计划已认证为后缀表达式成员的原始事件接到产生旧值的转换。
   覆盖证明仍要求条件臂内全部原始事件有且只有一个归属。getter、转换、
   更新、回写、调用各保留原有先后关系，条件为假时不执行更新。
   [定向回归](../../../artifacts/decompile/switchmap-candidate/ctest-final.log)。
4. `SelectionArmCoverage` 使用已有的表达式父索引和统一的后缀关系。
   对已标为合并的捕获更新，按其转换查询一次所有成员。标量更新读取
   已有的正向编号。未引入图、边表、额外求解或专用恢复路线。


### 2026-12-04 空参数可选调用与异常槽保存

1. 第 24 个仓内动态 ABC 的 `ImageUtils.getPixelMapFromString` 已通过
   函数树校验，首个拒绝发生在打印器的 `kGuardedMember`。`await` 成功后
   有两次把同一值保存到同一异常槽的动作，分别在属性读取和成员调用之前。
   可选调用没有实参来承载后一次保存。API 12/24 的 O2 独立样例又复现了
   同一证明在各方法空值分支保存共同返回值时的拒绝。
   [原样本反汇编](../../../artifacts/decompile/imageutils-first/method-disassembly.txt)。
2. 普通控制树和异步 catch 都可以包含带有结果运输的可选调用。单独返回、
   共用返回和显式初始化的实编译对照覆盖了这些位置。树级反例分别改变
   保存的源、目的以及前一次保存的执行条件。更早的部分 O0 同类样例仍
   停在调用引用证明，需要独立跟进。
   [基线证据](../../../artifacts/decompile/imageutils-first/sdk-tail-repro.log)。
3. 只在较早的赋值无条件先执行、两个绑定均为未捕获的编译器临时量、处于
   同一执行域且中间无写入时，证明前置保存已完成。分支省略的运输仍保留
   位置归属。在各路径还要写回共同结果的普通条件中，复用已有尾部等价证明，
   在可选调用之后继续原来的写回。Node 对照覆盖 getter、一次方法读取、
   接收者、非函数、原始异常和 catch 读取的值。
   [定向回归](../../../artifacts/decompile/imageutils-first/ctest-final.log)。
4. 词法顺序和覆盖关系由已有的 `PrivateReads` 所有权遍历提供，
   保留父项和执行域身份，按原写入索引查询中间是否有写入。`ChooseStatement`
   统一消费重复保存证明，既有尾部判断继续负责普通树、循环和前向区域的
   续接。三个路径共享每个函数的成员引用索引。新增的索引列和尾部遍历
   不构建 CFG，不重复求解。


### Phased replay of a shared member update (2026-12-04)

1. **Shared obligation.** `BusinessFixer` loads a captured receiver, reads one
   property to obtain the update base, and uses that single base for Get and
   Set. The member-update proof marks the Set base as an internal wire.
   Ordinary phased replay treated it as another eager base while the
   composition record started after an already-owned capture read. The
   independent O0/O2 captured-closure fixture has the same first refusal.
2. **Nearby uses.** Before the change an identical straight-line update with
   an argument receiver is covered by full composition and already passes.
   The ordinary-corridor unit exercises named and computed bases and both
   update result forms with whole-composition coverage removed. An extra
   optional argument still fails order verification.
3. **Prerequisites and counterexamples.** The update certificate supplies
   eager input occurrences and original Get, numeric conversion, operation,
   and Set events. Ordinary replay checks their consecutive effect intervals
   and exact consumers. A changed base producer or write wire still fails.
   The compiled regression observes the old callee after its replacement,
   exactly one base read, the original receiver and the original exception.
4. **Owner and consumers.** `VerifyMemberUpdates` still independently
   checks the member mutation. It carries the first eager event already
   owned by the mutation to composition. Ordinary phase verification uses
   the same original input, port, and ownership records, and continues to
   check catch and interval obligations. No topology or dataflow is added.
   [Target and parity](../../../artifacts/decompile/worker-business-fixer-release/summary.log) ·
   [Regression](../../../artifacts/decompile/worker-business-fixer-release/ctest.stdout).


### Checked references over published staged arguments (2026-12-04)

1. **Shared obligation.** The original member read remains before a guarded
   nested call whose object argument contains a selected field. Ordinary
   composition recovered the nested call after object publication. Its
   enclosing Reference could not consume that call's guarded operand, and
   its field selection was outside the earlier call-selection retry.
   Independent frontend O0/O2 cases exhibit the same order refusal.
2. **Nearby uses.** Equivalent compiled cases change the selected field,
   retain a field evaluated later, invoke a selected member, or add an
   enclosing member call. A guarded expression outside the already
   committed argument owners leaves the original proof route unchanged.
3. **Prerequisites and counterexamples.** A published object must reach its
   actual guarded call and the affected enclosing Reference by the current
   eager input occurrences. The shared predicate only starts a proposal.
   The composer still proves both original Reference receivers, all effects
   and original catch copies. Same-handler writes observable to the catch
   preserve the old refusals. The Node oracle compares the original error,
   TDZ, replacement of an already retrieved method and branch-specific effects.
4. **Owner and consumers.** Existing literal and guarded-read analysis owns
   the facts. A one-pass query over eager ownership uses them to narrow the
   late checked planner and its independent replay. The resumed planner
   borrows the published staged argument view with the existing native view.
   It leaves early staged-field candidates and ordinary prior proof domains
   independent. No additional graph or dataflow representation is required.
   The full verifier has already checked the exact field forest before it
   replays the enclosing Reference. It reuses that check and lets both
   consumers reach the existing effect-order cache with the same owners.
   Direct expression verification still checks malformed forest claims.
   [View counts, including the disjoint control](../../../artifacts/decompile/worker-overlay-evidence-final/summary.log).

### Member updates in staged call arguments

The local mutation proof owns Get, numeric conversion, arithmetic, and Set.
The argument ancestry identifies the enclosing call even when a stored value
passes through another eager expression and nested object definitions.
Ancestry by itself does not grant movement of that call's callee. In the
SecFlrManager method, publication had moved the callee to Call while the two
object allocations and their own-property definitions were still statement
roots. The independent forward order replay observed the allocation before
the pending callee.

The member update planner queries the existing argument ancestry for each
staged construction. A commit inside the ordered GetValue-to-Call interval
leaves reference motion to the existing literal reference proof. That proof
owns the complete argument interval, including the original callee, object
creation, each field evaluation and commit, and the mutation result. A
construction that completes before GetValue does not defer motion. Independent
verification repeats the partition from the original literal plan; a
subsequently fused object does not change that premise.

The rule is linear in the number of literal-plan objects and uses the
existing per-operation motion column and sequence coordinates. No topology or
new ancestry is built. SDK fixtures check nested direct and wrapped updates,
a prebuilt object, early exits, original receiver identity, replacement of
the method during argument evaluation, object contents, and injected errors.
The real record supplies the two allocation positions and the Get/Set and Call
positions. Conditional or phased arguments continue to require their own
interval proofs. A staged object with an open observation boundary needs a
complete construction proof before it can join a reference.

### Member mutation results on selection edges (2026-12-04)

1. **Shared obligation.** The original member write supplies an assignment
   result to a specific Phi incoming use. Its proposal labeled that use as
   an operation-owned inline input. Early selection projection and the final
   inline verifier refused the same ownership mismatch. Direct arguments and
   ordinary assignments already had the correct input ownership.
2. **Nearby uses.** Frontend O0/O2 fixtures exercise prefix and postfix
   updates, compound updates with computed keys, both selection arms,
   nested selections and selections stored in object arguments. An already
   evaluated selection and an unrelated update keep their ordinary ownership.
3. **Prerequisites and counterexample.** The original Reference, mutation
   events and result occurrence must still pass independent checks. A caught
   exception that observes different state between the callee getter and an
   update arm retains its refusal. Node compares evaluation and invocation
   order, the chosen arm, mutation value and exception identity.
4. **Owner and consumers.** The shared assignment producer resolves the
   exact occurrence. The same placement classification serves ordinary
   assignments and member updates. The existing Phi-input and arm-coverage
   proofs still validate the incoming edge and its ordered effects.
   [Equivalent cases and refusal](../../../artifacts/decompile/worker-object-tracking-phi-method/summary.log).

### Checked catch saves in short-circuit predicates (2026-12-04)

1. **Shared obligation.** Control replay must identify the original predicate
   within an expression whose leading save has already been verified at its
   original exceptional boundary. Logical values and selected expressions
   already use that correspondence. Shared statement conditions omitted it.
2. **Nearby uses.** Existing phased decision fixtures exercise one or two
   saved values, copies, block splits, nested conditions and two independently
   evaluated arms. A 144-entry SDK matrix exercises ordinary and async
   conditions, optional reads, short circuits and class methods. The matrix
   did not reproduce the exact embedded predicate wrapper.
3. **Prerequisites and counterexamples.** The original Stage certificate must
   identify the same edge, slot, value and execution position before the
   consumer can use the raw predicate. Swapping or hoisting the save, using
   another exceptional edge, or changing its value retains a typed refusal.
   Independent predicate and outgoing Phi-copy checks remain in effect.
4. **Owner and consumers.** `TreeEdgeFlow::EmbeddedStages` independently
   validates the prefix and publishes the same `StageValue` mapping used by
   operand and selection checks. The short-circuit verifier borrows that
   mapping at Commit. No new graph or duplicate Stage replay is required.
   [Exception-save validation](../../../artifacts/decompile/worker-429262ea-stage-origin-final/ctest.log).

### Terminal return with an already closed iterator (2026-12-04)

1. **Shared obligation.** The closed-state predicate determines whether a
   particular activation executes the return-method getter. The original
   completing action remains independently derived. O0 and O2 encode another
   copy of the close when a conditional finalizer overrides a return, and
   the original entry of that copy proves the same Boolean as an already
   closed Catch edge. Baseline control projection treated the Return as
   another active close and rejected the retained continuation.
2. **Nearby uses.** The compiled `terminal_close_return` fixture uses an
   ordinary `for` or `while` in the native iterator, including exhaustion,
   inner break, early return and asynchronous failure while evaluating the
   payload. Reacquisition and a new unclosed entry to the same guard stay
   outside the proved activation. Continuations in an active native loop and
   normal labels still need their own source routing evidence.
3. **Prerequisites and counterexamples.** The exact original incoming edge
   must prove the guard true. The selected original bypass preserves the
   pending Return's value and caller target. A projected ordinary Return
   must reach that terminal outside the native loop bodies. Replaying a
   changed guard, execute bit or payload is rejected. The mixed-input
   fixture inserts a second path to the same raw guard from a still-open
   iteration. The prior throwing and suspending cleanup restrictions remain
   in force. The Node oracle covers getter and call failures, non-object
   results, and identity and order of the original observations.
4. **Owner and consumers.** `ProveClosedEntries` borrows the existing
   original edge, reachability and SSA facts for both kinds of entry.
   `CompletionPorts` owns the checked transition and retained completion.
   Topology borrows the selected outgoing port. TreeFlow verifies the real
   payload occurrence and RecoveryFlow verifies the emitted Return action
   and terminal. A retained ordinary catch or other arbitrary code still
   stops activation propagation. Construction, close and port solve counts
   are unchanged in the matched package.
   [Regressions](../../../artifacts/decompile/worker-package37-closed-return-ctest/ctest.log) ·
   [Package comparison](../../../artifacts/decompile/worker-package37-closed-return-whole/compare.json).

### Original actions for hosted iterator operations (2026-12-04)

1. **Shared obligation.** An original throwing operation covered by a Catch
   save needs the Before and exceptional destination of its checked source
   expression. The hosted acquire and object check already checked operands
   but omitted action publication. Two O2 cases and the original sample
   stopped on the missing acquire action before comparing dominance.
2. **Nearby uses.** The same action correspondence applies to acquisition
   with a result and result-free object checking. A hosted receiver call
   already publishes its action through ordinary invocation verification.
   Tests vary the primitive, operand, destination scope and presence of
   the embedding's immutable capabilities.
3. **Prerequisites and counterexamples.** The original opcode's normalized
   operation, supported iterator mode, host operation kind and verified
   operand must all match. An unrelated property read, saved expression
   wrapper or capability of the wrong kind cannot supply this action.
   The Catch verifier still checks the original edge, handler and save.
4. **Owner and consumers.** `TreeOperands` publishes the same intrinsic
   action evidence as for other checked expressions. `RecoveryFlow` and
   Catch staging consume it through the existing maps. The explicit-mode
   probe reuses the original graph and uses scoped capability bindings.
   It does not change default iterator selection.
   [Publication probe](../../../artifacts/decompile/worker-package37-effectful-hosted-event-post-fix/) ·
   [First rejected obligations](../../../artifacts/decompile/worker-package37-effectful-hosted-catch-stage-trace/).

### Deferred captures across switch clauses (2026-12-05)

1. **Shared obligation.** A deferred declaration must be visible at every
   creation that captures the cell, with the original initialization event
   and lifetime. In method 4651000, the first store at PC 2026 and the
   closure at PC 2965 are both in the protected body. Layout selects sibling
   arms. The closure still reads the slot and checks for Hole. The protected
   O0/O2 fixture stops on the same enclosure check.
   [Real scope trace](../../../artifacts/decompile/main-contacts-dao-message-event-ability-scope/trace.log) ·
   [Protected fixture](../../../artifacts/decompile/main-concurrent-switch-capture-fixture/protected.mjs)
2. **Nearby cases.** Removing `try` from the fixture reaches the ordinary
   tree semantics verifier and fails its structure check. An earlier
   returning branch with a declaration on the continuing path can require
   `ScopedFollow`. The real branches instead jump to the same continuation
   beyond the protected region. Also verify adjacent labels, actual
   fallthrough, the default clause, and a capture created in a case test
   before extending the placement proof.
   [Ordinary fixture](../../../artifacts/decompile/main-concurrent-switch-capture-fixture/plain.mjs)
3. **Applicability.** The diagnostic is specific to a verified deferred cell
   whose declaration scope and creation scope are both present and fail
   enclosure. A loop re-entry rejection does not identify a pair. The stage
   test checks the pair and clears it on the next successful calculation.
   The source oracle checks an initialized value and an escaped closure that
   still throws `ReferenceError`. The retry applies to acyclic phased control
   without a certified iterator protocol. It may schedule the creation
   before the declaration in the source layout only if no original path
   requires the opposite order. The stage test checks both cases and compares
   execution traces, including original edge identities, under both outcomes.
   The O0 and O2 fixture compares synchronous and escaped captures, all three
   clause choices, and initialization that succeeds or throws.
4. **Owner and consumers.** `BuildPhasedCellLifetimes` reports the two operation
   identities from its existing enclosure check. The tree builder projects
   them through the original operation locations. One fallback in the family
   tree reuses the checked phased graph and exception regions. The existing
   forward planner orders the two enclosing projected nodes and retains
   local expression regions. A raw forward layout reaches the subsequent
   member-reference refusal at PC 72 on the real method. The structured
   forward plan preserves that earlier proof and recovers the full method.
   Evaluation is rebuilt against the selected layout with the initial
   premises, and the independent control, binding, and flow checks still
   consume the original arcs. The current retry uses the first witnessed pair.
   Independent escaping pairs, a pair internal to a contracted value region,
   and loop or iterator-protocol layouts may still need a different placement.
   [Raw forward probe](../../../artifacts/decompile/main-contacts-dao-switch-order-probe/result/manifest.json) ·
   [Release witness and behavior](../../../artifacts/decompile/main-switch-scope-release/summary.json)

### Ordinary Catch bindings through implicit close (2026-12-04)

1. **Shared obligation.** An implicit iterator close has no source binding for
   a value it only transports. A retained read must reuse a public value in
   its original activation. The read at original PC 7412 (working PC 5246)
   used a close-local Phi with the same identity as a retained Catch Phi.
   Failure to reuse that storage
   also prevented the independent snapshot placement for PC 4148.
2. **Nearby uses.** The same obligation applies to an ordinary Catch and to a
   Catch nested under another protected region. The stage test varies a
   direct path, a split path, normal backedges and exceptional re-entry.
   The existing ordinary-join and iterator snapshot tests still run their
   own prerequisites. Effectful cleanup and finally re-entry remain separate
   control obligations.
3. **Prerequisites and counterexamples.** The existing identity equations,
   retained root checks and original dominance must agree. Where the Catch
   can re-execute, the existing activation analysis must establish that the
   close input belongs to the current activation. A bypass, hidden root,
   or an unproved activation keeps the old placement. Replay covers up to
   800 alias sites, including the 200/201 boundary.
4. **Owner and consumers.** `IndexPhasedPhiAliases` supplies the same root to
   phi scheduling, evaluation operand resolution and independent verification.
   The close snapshot pass still owns all original throw copies and physical
   destinations. No additional topology or solver is introduced. The matching
   eight-worker export preserves every existing byte. The full record still
   needs the exact native close action and its retained continuation.
   [Original sites](../../../artifacts/decompile/worker-package37-close-catch-phi-exact-location/real.log) ·
   [Stage and parity](../../../artifacts/decompile/worker-package37-catch-phi-anchor-parity/).

### Qualified retaining cleanup after iterator close (2026-12-04)

1. **Shared obligation.** A successful physical iterator close can carry a
   Break to compiler-expanded cleanup that preserves an already evaluated
   source Return. The effectful `retained_close_return` fixtures, captured
   cleanup inside Catch, and captured cleanup under an ordinary `while` stop
   on the same CrossEntry before this proof. The real failure starts at
   method 1250021, original PC 3433. Its five success targets are 4308,
   7405, 12154, 17374, and 20958. Those paths finish at original Return sites
   4879, 7850, 12725, 17945, and 21403. Explicit rethrow at 4148 still enters
   H4880. The original outer Hole guard and fallback remain independently
   printable.
2. **Nearby cases.** The O0/O2 fixtures vary body/language placement, ordinary
   nested loop, capturing the cleanup callable, getter/call/type-check
   failure, close without a return method and Catch re-entry. Returning or
   throwing a replacement from the finalizer needs a different completion
   proof. Labelled exits through two active iterators are still controlled by
   the original multi-iterator advance/close proof. The readable tail check
   separately tests ordinary Try/Catch, following code, a second ordinary
   loop, an intervening switch/iterator and a finally.
3. **Prerequisites.** Every original nonthrowing close port preserves the same
   pending action and exact retained continuation. The owned normal corridor
   must terminate in the same Return with a value already available at close
   entry. Its effects and internal uses must pair with the canonical handler
   episode. Copies keep their own evaluated arguments and receiver. Original
   throwing destinations, inputs and timing are independently checked. The
   tests retarget an original port, override the result and include a Catch
   whose second failure must not reuse the earlier selector. A corridor with
   another visible branch, a declaration that would change scope or an
   unresolved completion still needs a source representation. The selected
   cleanup composition is also kept separate from the existing shared/yield
   composition until their joint inverse is supported.
4. **Owner and consumers.** `CompletionPlan` borrows the existing projected
   control, phased operands, qualified ports, and path placement. The builder
   lends that immutable proposal to its inverse check for the same graph,
   evaluation and region revisions. `CompletionTreeView` independently binds
   the actual relocated operations and original handler scope.
   `VerifyForOfRecovery` checks original close effects, the source's exact
   selected arm and the pending payload. The projected-flow owner protects
   selector writes from ordinary dead-value elimination. Printer-only tail
   conversion uses the existing nearest breakable and proven lexical tail
   of the same iteration. It changes no graph or scopes. Its proof excludes
   cases where a labelled continue would skip additional work or close a
   different iterator.

## 分相选择臂内联操作的异常作用域（2026-12-05）

1. `DeviceHelper` 的分相选择原值在 `try` 内，结果合流后的消费者在 `try`
   外。选择臂末尾的严格等于没有抛出边，臂内的模块读取和属性读取仍可抛出。
   旧版在求值阶段没有把这些内联事件算进移动证明。真实记录随后被独立的树流
   校验拒绝，固定 SDK 的最小例则发布了会把 getter 异常漏出 `catch` 的源码。
2. 行为测试使用两级 getter 和短路条件，分别从谓词、两个 getter 以及前置调用
   注入异常，并覆盖短路跳过及正常完成。相同表达式在 `try` 内直接返回仍须
   捕获异常，原本位于 `try` 外的 getter 仍须向外抛出。更广的语料和 Ark 运行
   暂无复验。
3. 已证明的内联所有者决定哪些抛出点随选择臂移动。无抛出点的臂仍由通常的值和
   效果证明判定。存在抛出点时，实际消费者必须保留相同的异常调度及快照。
   无法证明时使用原位置上的选择和合流值。纯消费者如果缺少可比较的异常事实，
   也使用原位布局。
4. 分相选择操作数的构建和独立重放共用此检查。首次查询含纯根的臂时按已有的
   内联所有者归并原图抛出点，只保留每根的一个代表和是否存在分歧。每次构造
   至多归并一次，复用 `PhaseCorridors::SameCatch`。无需重建控制流、支配、
   SSA 或异常路径。树流校验仍独立检查原始源位置的保护作用域。

[SDK 行为测试](../../../tests/integration/phase_selection_catch.mjs) ·
[旧版行为反例](../../../artifacts/decompile/main-device-helper-before-test/test.log) ·
[真实记录的旧版拒绝](../../../artifacts/decompile/main-contacts-dao-cast-device-helper-selection-owner/trace.log)

## 成员实参字段中的无结果分支（2026-12-05）

1. `HistoricalListCard` 以前在成员调用的实参覆盖检查中拒绝。PC 240 的分支
   没有可用于字段值的合流定义，原对象操作只覆盖 21 个操作中的 14 个。漏掉
   的 7 个操作执行属性读取、布尔测试和条件比较，比较虽然没有后续读取，仍可
   触发转换和异常。SDK O0/O2 复现，去掉丢弃的表达式后原路线可以完成。
2. 定向夹具覆盖单臂、双臂、同一字段的连续选择、空路径、求值中替换成员，及
   getter 和数值转换在不同次序抛错。阶段用例另覆盖拆块、反向块布局，以及
   交换效果和伪造出口的负例。嵌套的无结果控制仍需要递归的表达式归属证明。
   目前接入的是外层值选择的构造臂，纯无结果分支包围的调用仍需接入相同证明。
3. 接纳使用原始普通控制的入口和出口。每个非空分支是一段已验证的原位置
   表达式序列，公共延续没有未处理的合流写入。实际字段的储值位置须能承载
   这些求值，按原始区间完整复验。计算键转换、函数推断名称以及分相异常
   路线继续由原有证明管理。
4. `SelectionArmCoverage` 复用原控制、入边与已验证的表达式所有权。构造依赖
   验证字段及分支各子树互不重叠、覆盖所有原操作。求值规划和复验检查原成员
   读取、对象、字段、分支与调用的顺序。源码树复验继续分别核对原控制边、两臂
   和字段实际表达式。没有修改 CFG 或 SSA，也没有把无值分支伪装成合流值。

[真实记录](../../../artifacts/decompile/main-contacts-dao-historical-discarded-field-final/result/manifest.json) ·
[行为夹具](../../../tests/integration/discarded_field_selection.mjs) ·
[原始缺失事件](../../../artifacts/decompile/main-contacts-dao-cast-historical-list-arm-owners/trace.log)

## 原生实参字段中的异步选择与嵌套成员引用（2026-12-05）

1. 两条 `CastUtils.ets` 先读 PC 112 的成员属性，再开始构造原生对象。
   字段原先先于内部带守卫的成员调用得到验证，缺少从既有字段到 `await`
   选择再到字段写入的顺序。组合调用后，选择可以完整建立，原字段证明仍按
   最外层内联根查找组合，因而遗漏内部已组合的读取与调用。
2. 两条真实记录的提前读取、共享条件、异步实参和字段提交位置均已核对。
   Node 对照覆盖左右臂、不同设备条件、暂停后替换方法、不可调用的返回值、
   继承 setter 以及各阶段抛错。固定 SDK O0/O2 的捕获字段近邻在两版均可恢复。
   固定 SDK O0 的 `!!` 变体会把条件转为两层布尔合流，发现阶段仍未得到外层
   字段选择。它需要单独验证相邻合流的原始使用关系。
3. 当私有构造曾有未发布的字段候选，而且后段确实提交新的嵌套成员引用后，
   求值计划才再次检查字段。原生字段的独立效果、异常及拥有者检查仍生效。
   原始字段区间不能包含对不属于构造的对象写入或异常调度。真正对外暴露的
   半成品、提前执行的调用和继承 setter 不会被新边界吞入。
4. 字段沿已经构造的所有者列传播组合覆盖，只认可同一原始操作数指向的
   内联路径。候选的外层调用仍须证明其完整顺序。求值发布前，独立的组合
   验证器逐个重放已发布组合，继续验证原接收者、操作数、异常及嵌套布局。
   重新验证沿用原工作图、Phi 和调用事实，仅重建受现有求值计划影响的字段与
   选择索引。第一次候选的临时存储在重试之前释放，峰值记录保留。

[原求值顺序与后段字段拒绝](../../../artifacts/decompile/main-contacts-dao-cast-await-reject-148323/trace.log) ·
[PC 位置及行为验证](../../../tests/integration/cast_utils_awaited_field.mjs) ·
[既有字面量字段夹具](../../../tests/integration/literal_field_forests.mjs)

## 循环捕获遇到无需词法环境的异常尾部（2026-12-05）

1. `upgradeStore` 的循环携带证明曾拒绝 PC 599 至 PC 2234 的异常边。
   目标尾部从不同深度抵达，环境续期证明已从这些路径移除当前环境令牌。
   闭包携带分析过去把该事实当作缺失的输入。原异常控制是完整的。
2. 真实记录同时覆盖普通推进、SQL 迭代内抛出、迭代器关闭和异常重抛。
   SDK O0/O2 的近邻同时含有闭包和 `await`，一个处理器只观察错误，另一个
   还观察当前迭代的 `i`。真实记录复现携带检查的失败，两个编译近邻在旧版已通过。
3. 仅使用上游已经验证的 `EnvironmentRenewal::unobserved`。其中每个后继
   都不能读取、保存或捕获当前环境，且每条入边都有足够的环境出栈深度。
   捕获、词法读写和其他可观察路径仍需要原来精确的帧和携带关系。
4. `ProveCarryLoopPlacement` 复验环境续期，再把已被证明无需环境的尾部按
   携带区间的出口处理。原始异常边、闭包观察点和源码投影继续各自校验。
   延迟回调测试验证两个迭代分别保有自己的版本值。无需新建图或索引。

[原失败与到达点](../../../artifacts/decompile/main-contacts-dao-relational-place/trace.log) ·
[真实记录对照](../../../tests/integration/relational_store_carried_environment.mjs) ·
[SDK O0/O2 近邻](../../../artifacts/decompile/main-relational-carry-neighbor/summary.json)

## 外层成员实参中共同提交的选择使用（2026-12-05）

1. `getLocationContentData` 的外层对象实参包含一个成员调用和一次带 `||`、
   `?.`、`??` 的构造。外层引用已有连续的候选区间，但首轮按调用整体推迟任何
   有待验证合流的候选。内层引用先提交后，它的区间继续归内层所有，外层候选
   无法再遍历这些选择。SDK O0/O2 的最小夹具均复现同一调用拒绝。
2. 实参追踪核对两处成员 getter、构造、数值转换、空值默认值、字段和原接收者。
   观察中会替换外层方法，且每个可抛出的阶段都可单独抛出。去掉 `??` 的近邻
   和带独立分支的近邻均保留原源码与位置制品。
3. 首轮候选只接受原始合流使用清单中的已匹配使用。每个待定值必须在同一
   候选中由相同的保留边覆盖，并由 `joint_closure` 核对相关条件和合流。
   任何缺失、异属或尚未闭合的使用继续交给后段。
4. `BuildLogicalValues` 同时使用现有原始使用清单、选择索引和成员引用区间。
   已验证的局部选择遵循原来的独立归属。`Domain` 与最终校验继续核对接收者、
   求值区间和原始效果顺序。共享同一图、支配关系和去重索引。

[定向验证](../../../artifacts/decompile/main-mms-joint-verification/summary.json) ·
[真实记录位置](../../../artifacts/decompile/main-mms-joint-verification/positions.json) ·
[最小行为夹具](../../../tests/integration/joint_literal_reference.mjs)

## 已初始化的词法检查保留实参连续性（2026-12-05）

1. `RcsDetailsChatbotActivity` 由 PC 719 保存 `substring`，依次求值两个实参。
   PC 729 的 TDZ 检查已有从读取到初始化的证明。前序实参遍历在应用证明前
   仍将原始操作视为可抛出效果，因而拒绝了间隔中的检查。后续实参已有同一
   证明的消费点，但也在若干区间检查之后。
2. 固定 SDK O0/O2 的闭包变体独立重现同一失败，同时验证本地存储与传入捕获。
   替换原方法、空接收者、转换或 getter 抛错都进入行为对照。另有同一闭包在
   真正初始化前执行的反例，仍保留对该检查的证据与拒绝。
3. 仅复用 `IsInitializedCellGuard` 已证实的同一绑定与实际读取。必须独立暂存
   的原始异常状态仍在同一位置检查。尚有 TDZ、接收者未初始化或其他潜在效果
   的操作继续按原区间规则处理。
4. `OperandSelections` 的前序及后续实参使用同一判断。原图、效果与源码位置
   校验继续记录该检查的锚点。没有增加图、索引或新的数据流求解。

[真实首拒](../../../artifacts/decompile/main-contacts-dao-rcs-details-trace/trace.log) ·
[最小行为夹具](../../../tests/integration/initialized_cell_reference.mjs) ·
[定向验证](../../../artifacts/decompile/main-rcs-details-verification/summary.json)

## 选择臂中的已初始化读取与异常作用域（2026-12-05）

1. `bannerStart` 的 PC 64 在 `try` 之前读取已初始化的词法绑定，对应源码空值
   选择的后备值。受保护体入口的选择投影把它放进 `try` 内的可选调用。最先失败
   的是 `FlowCheck::ExpressionScopes` 的异常作用域检查。SDK O0/O2 的局部捕获、
   模块绑定和类方法变体复现同一拒绝。
2. 加入成员 getter、接收者、调用、写入及真正未初始化的捕获作为对照。已初始化的
   读取保持短路和原绑定。原本在 `try` 前的 getter 和 TDZ 仍向调用方抛出，保护体
   内的 getter、调用和 setter 仍进 `catch`。单独核对嵌套类捕获的初始化前路径。
3. 只在词法读取归属于已发布选择的 Phi 输入时，使用已有 `CanElideEvaluation`
   核对该次读取。词法读取必须通过语言值、效果和当前图的初始化证明。实际承担
   TDZ 的读值与守卫仍需按原规则匹配异常作用域。写入、模块加载及其他操作也走
   原规则。保留选择的归属、求值顺序和读取的源码锚点。
4. `VerifyFlow` 消费已验证的选择和词法初始化事实。异常作用域不一致时做常数次
   查询，无新增图、索引或求解。等价的绑定和选择 lowering 沿用该证明。

[旧版拒绝](../../../artifacts/decompile/main-desk-dialog-write-sdk/summary.json) ·
[SDK 行为对照](../../../tests/integration/phased_try_entry_selection.mjs) ·
[位置与制品对照](../../../artifacts/decompile/main-desk-dialog-verification/summary.json)

## 内层短路继承外层汇合点（2026-12-05）

1. `conversation` 方法 `859859` 在 PC 56 保存成员，在 PC 225 调用。实参的
   内层短路分支沿外层控制臂到达汇合点。`FindJointSelectionUses` 没有找到这些
   分支的结果归属，导致 `FindConditionalExpressions` 无法组合子选择，随后
   `VerifyCalls` 拒绝提前保存的成员引用。独立 SDK O2 编译的相同结构复现该链。
2. 正例组合两条 `&&` 链、外层条件和共享常量臂，包含短路、实参内替换方法和
   各可观察事件的抛出。提前完成实参的反例要求重新读取成员，命中替换后的方法。
   SDK O0、单独 `&&`、单独 `||` 也验证现有路径。分相求值保留其各自的控制证明。
3. 局部后继与已发现区域优先。缺少局部汇合点时，从已验证的普通控制布局取得
   所在控制臂的边界，作为联合使用候选。支配关系、原始入边、值观察、短路和
   完整实参区间仍由已有证明核对。循环体和标签体各自开始作用域。
4. `FindJointSelectionUses` 复用已有汇合点索引，在直接查询不足时遍历当前布局
   一次，遍历栈随查询释放。无需新增 CFG、重建控制布局或再次求支配关系。
   求值和树校验继续逐个验证已发布的联合选择。

[旧版夹具复现](../../../artifacts/decompile/main-conversation-frozen-baseline/baseline.log) ·
[定向行为](../../../tests/integration/short_circuit_reference_prefix.mjs) ·
[真实记录位置](../../../artifacts/decompile/main-conversation-final-verification/positions.json)

## 可选臂内的字面量与已暂存的选择输入（2026-12-05）

1. `e12.ets` 方法 `1880145` 在 PC 114 读内层成员，从 PC 120 开始求值对象
   实参。可选臂发现无法从本地后继取到外层汇合值，因而拒绝该臂中的已验证
   字面量成员。用内层选择的真实结果补上归属后，发现又停在前段 `??` 的联合
   使用。其值经过 `getMeasureUtils()` 的求值暂存，但查询只追独占使用或合流传递，
   遗漏暂存在原始求值位置的赋值用途。实包另五个等价方法和 SDK O0/O2 复现。
2. 覆盖单字段、嵌套对象与数组、空值回退、多层可选链、显式接收者和普通调用。
   对照在实参求值时替换 `px2vp` 与 `Number`，并逐个注入异常。先求实参的
   对照仍在之后读取被替换的方法。只保留第一个可选访问、后续连续普通访问的
   两个配置仍缺少把回退结果接入外层实参的证明。
3. 只借用已经属于原生字面量的成员，以及子选择经过实际消费者查到的实参归属。
   只有原查询找不到去向，而且求值计划已为操作指定一个可用的暂存赋值用途时，
   联合值提议才沿该用途继续。字面量效果、短路入边、接收者和调用顺序仍由引用
   区间和独立验证器核对。
4. `FindConditionalExpressions` 和 `FindJointSelectionUses` 沿已有选择、
   字面量成员、求值暂存和使用索引查询。没有新增图、索引或求解步骤。

[旧版路径拒绝](../../../artifacts/decompile/main-e12-path-witness/real.log) ·
[暂存归属追踪](../../../artifacts/decompile/main-e12-joint-witness/real.log) ·
[定向行为](../../../tests/integration/short_circuit_reference_prefix.mjs)

## 共用汇合与入口块的选择重放（2026-12-05）

1. `ResourceTitleCard.ets` 的 `isPraised` 选择结束后，在同一个块先写字段，
   再进入 `praiseCount` 的可选读取。构建阶段把两者列入同一对象的字段依赖。
   后一个字段的回退留在普通语句以后，重放阶段省略未发布的回退选择，因而把
   后一个已发布的选择排在前面。`Available` 据已占用的头块拒绝前一个区间。
   独立编译的两个 O2 字面量复现同一拒绝。
2. 该顺序同样适用于普通字段、可选读取、三元臂和对象展开的组合。测试覆盖空值、
   布尔转换、条件臂、后续字段的副作用和提前抛出。没有在真实 Ark 运行时对照
   本记录，也没有对整包或循环回边组合做回归。
3. 重放只从两个已发布区域的汇合块和头块导出先后关系，让旧的可用性检查先看到
   汇合前缀。不同块的选择仍通过现有控制走廊与区间证明。恢复条件、事件唯一性、
   同块位置顺序和异常语义没有额外准入条件。
4. `EvaluationOrder` 使用原有选择索引和重放调度，在现有边枚举中增加这个
   依赖。每个选择至多贡献一条，按实际边数分配存储，无新增控制流图、图复制或
   求解。`Domain::Verify` 继续验证每个区间的消费与效果顺序。

[旧版重放顺序](../../../artifacts/decompile/main-resource-title-card-order-facts/trace.log) ·
[定向行为](../../../tests/integration/literal_selection_order.mjs) ·
[位置与制品](../../../artifacts/decompile/main-resource-title-card-final/verification.json)

## 已发布外层字面量中的内层求值区间（2026-12-05）

1. `WallpaperToolbarCard.ets` 的内层 `{id, params: []}.id` 已是属性读取
   的操作数，其原始事件随后被纳入外层暂存字面量。`IndexExpressionLiteralReferences`
   把同一组事件的外层归属当成内层区间不可用，`Composition::Verify` 因此拒绝
   重放。独立 O2 编译的嵌套字面量和多字段例复现同一义务。
2. 相关组合包括外层对象为调用参数、内层作为属性基值、后继实参的短路和同一对象
   的后续字段挂起。行为对照覆盖接收者、先保存后替换方法、分支跳过、挂起及抛出。
   普通非嵌套参数保持原样。独立 O0 例停在更早的成员引用义务。尚未验证有选择
   输入的内层数组和真实 Ark 执行。
3. 内层必须有一个已发布的 eager 操作数，且其全体原始事件必须归于同一个
   已验证的外层构造。既有区间证明仍逐个检查原事件、执行顺序及异常状态。
   选择型数组继续沿自己的区间证明。
4. `IndexLiteralReferences` 从同一次 `BuildLiteralEventView` 拿到内层事件
   归属。外层成员索引仍供覆盖核对，组合重放只在确有嵌套时保留原始事件到内层
   区间的成员映射。没有新建或重建控制流图，也没有增加求解。没有冲突的内层
   区间沿原有成员索引核对。

[原始归属追踪](../../../artifacts/decompile/main-wallpaper-toolbar-card-forest-ownership/trace.log) ·
[定向行为](../../../tests/integration/phased_nested_literal_interval.mjs) ·
[位置与制品](../../../artifacts/decompile/main-wallpaper-toolbar-card-final/verification.json)

## 条件实参内的模块读取守卫归属（2026-12-05）

1. `RecordCard.mjs` 的正常控制路径上，`FindConditionalExpressions` 在 PC 140
   拒绝了条件实参的控制臂。守卫的读值已属于私有数组表达式，但发现层只看守卫
   的操作分类，遗漏字面量归属。外层成员引用随后因没有可用的实参区间而拒绝。
2. O0/O2 的普通函数和捕获闭包复现同一拒绝，改成参数读取的近邻原本完整。
   循环依赖检验未初始化读值及保护臂跳过，其他用例核对数组元素读取和成员
   getter 的原始顺序。带 `try` 的分相近邻继续由分相证明处理，当前仍失败。
3. 只有已验证模块守卫的读取属于现有字面量，并且该字面量用于原来的条件
   实参时，候选发现才继承它的归属。`SelectionArmCoverage` 和字面量校验继续
   核对读值与守卫各自的事件和异常语义。
4. 发现阶段查询现有 `ModuleEvaluationIndex::peers`，由原来的字面量归属
   和条件实参证明消费。每个检查只增加常数次查询，无新增图或求解。

[原始拒绝点](../../../artifacts/decompile/main-record-card-discovery-trace/trace.log) ·
[定向行为](../../../tests/integration/conditional_argument_module_guard.mjs) ·
[位置与制品](../../../artifacts/decompile/main-record-card-final/verification.json)

## 条件实参臂内的短路保留边（2026-12-05）

1. `WatchDownloadCard.ets` 的成员调用在 PC 242 使用条件实参。两侧各有
   可选读取的结果兼作短路测试和保留值。`FindConstructionArmRoute` 先于完整
   证明拒绝尚未单独发布的保留边。等价的普通函数和闭包在 O0/O2 复现。
2. 该路径覆盖条件臂内的可选读取、逻辑回退及后续的拼接或转换。行为对照
   覆盖未取的臂、假值、重复读值发生变化和抛出。将结果先赋给局部变量的
   近邻保持原样。循环内重入与分相变体未验证。
3. 继续要求完整臂能找到每个选择的真实 eager 观察。构建和独立重放都由
   `Domain::OwnsKeepEdges` 校验旧的保留边，必须有同一已核对区间或已发布
   的 Phi 归属。若接收保留值的 Phi 仍只在语句中保存，完整区间拒绝移动该选择。
4. `FindConstructionArmRoute` 沿现有走廊与选择索引收集参与者。沿用原来的
   `Domain` 区间校验和 `ConstructionDependencies` 核对，无新图或求解。

[旧版首个拒绝](../../../artifacts/decompile/main-watch-download-card-arm-trace/trace.log) ·
[完整臂试验](../../../artifacts/decompile/main-watch-download-card-keep-trial/trace.log) ·
[定向行为](../../../tests/integration/conditional_argument_keep_edges.mjs)

## 嵌套成员调用内选区前缀的归属（2026-12-05）

1. `TitleBar.mjs` 在 PC 1018 调用内层成员，PC 1120 调用外层成员。完成
   引用时已有内层选区的区间，前缀索引却将嵌套短路归给外层调用。PC 1018
   的候选缺少局部前缀，独立重放无法恢复完整实参。独立 O0/O2
   编译的嵌套字面量复现同一拒绝。
2. 测试组合成员调用嵌套、资源对象、数组选择、短路与可选读取。无结果的
   控制臂不会触发内层调用。测试在读完成员后替换方法，并逐项注入 getter、
   构造、值转换和调用异常。外层 O0 调用仍有自己的引用义务。
3. 已有区间索引能在原始包含关系内找到内层引用时，后代前缀继承最近的引用
   区间。包含关系仍记录该内层前缀是外层调用的一次观察。独立验证重放同一
   区间组合，继续核对消费、顺序、接收者和唯一事件归属。
4. `ReferencePrefixIndex` 复用已有包含顺序和引用区间索引，把原来的继承列
   并入现有 `routed` 查询。没有额外遍历图、构建图或求解。

[原版归属](../../../artifacts/decompile/main-title-bar-prefix-index-facts/trace.log) ·
[定向行为](../../../tests/integration/nested_reference_prefix_ownership.mjs) ·
[位置与制品](../../../artifacts/decompile/main-title-bar-final/verification.json)

## 循环内 switch 的终结分派（2026-12-05）

1. `simplify.mjs` 的普通控制投影把进入抛错 default 的分派端口当成
   循环出口。自然循环只拥有能回到回边的块，遗漏了只进入异常终点的
   分派走廊。树构建在循环之后遇到只能由 switch 消费的端口而拒绝。
   独立编译的 O0/O2 夹具用抛错和直接返回复现同一义务。
2. 同一义务适用于有多个 case 共享末尾、case 落空与直接匹配，以及分派
   表达式中可能抛出的成员调用。定向对照还检查显式外层 break 继续执行
   循环后的代码。嵌套循环的近邻已对照恢复状态，真实 Ark 执行和更复杂的
   分相嵌套组合待验证。
3. 修复只消费已验证的 switch 分派成员。原始循环头仍由循环规划持有，
   case bodies、原始转移边和消耗复制的时点继续由现有验证器检查。定向
   行为对照分别观测抛错、提前返回及显式离开循环时后续调用的执行情况。
4. `BuildSwitchControl` 和 `VerifySwitchControl` 复用 `Derive` 已有的
   switch 块归属及自然循环索引，在填充现有投影时传递作用域。每原始块和
   每端口只增加常数工作，无新增图、索引或求解。`VerifyControlRegions`
   与树验证仍核对结构、边和实际语句位置。

[旧版分派端口](../../../artifacts/decompile/main-mathjs-simplify-layout/trace.log) ·
[夹具](../../../tests/integration/fixtures/switch_loop_exit/dispatch.js) ·
[行为对照](../../../tests/integration/switch_loop_exit.mjs) ·
[位置与制品](../../../artifacts/decompile/main-mathjs-simplify-final/verification.json)

## 生成器委托的返回载荷与捕获续接（2026-12-05）

1. 受保护委托的 RETURN 把 `iterator.value` 复制到私有寄存器再读回。
   旧版在 PC 280 要求直接 RETURN。消费这段复制后，普通续接 PC 291 的
   跳转越过用户 catch，快速证明对寄存器 11 只能报告路径未证。
2. 两条 RETURN 路径共用载荷证明，分别检查没有 `return` 方法时传递
   恢复值，以及迭代器完成时传递 `iterator.value`。行为对照覆盖捕获
   原异常、终止返回、继续委托、缺失和为 null 的方法、IteratorClose
   与原结果对象身份。已有测试中的用户 catch 读私有槽和错误关闭边界仍拒绝。
3. 当前证明接受已封闭的委托 RETURN 走廊内的私有复制，要求实际返回的值
   仍是原载荷。跨出已有私有槽的复制和未经证明的控制转移继续拒绝。优化后
   的委托布局在更早的协议识别处仍未证明。
4. 捕获输入继续由 `ProveCatchInputs` 负责。已有原始异常流时直接借用；
   快速检查仅因路径未知失败时，补做一次原始流分析并验证实际边上没有读取。
   这条重试会重跑快速检查以重建其探针，实际读取不会进入重试。未复制图、
   未增加拓扑表示和求解器。普通直线委托保留原有路径。

[夹具](../../../tests/integration/fixtures/generator_delegate_catch/delegate.js) ·
[行为对照](../../../tests/integration/generator_delegate_catch.mjs) ·
[旧版拒绝](../../../artifacts/decompile/main-mathjs-generator-catch-final/baseline-test.log) ·
[验证证据](../../../artifacts/decompile/main-mathjs-generator-catch-final/verification.json)

## 优化后的同步生成器委托（2026-12-05）

1. `DenseMatrix.mjs` 和独立 O2 夹具的首个拒绝来自连续槽条件。同一寄存器
   在迭代器方法、恢复模式和结果之间复用。O2 先进入分派的私有复制再汇合调用，
   普通循环续接还会再进入下一轮委托。原始 SSA 显示三条调用的不同方法值、
   统一接收者和原请求值。旧的槽范围无法说明这些值的身份。
2. 对照包含普通 `yield*`、有用户 catch 的委托，以及原样本中循环内的嵌套
   委托。定向夹具核对缺失方法、null、关闭查找或调用抛错、关闭结果不是对象、
   已完成和继续挂起的返回等行为。修改真实夹具的接收者、恢复模式和捕获输入
   均拒绝。异步委托、注入 finally 清理和覆盖不连续所有权的委托待验证。
3. 需要完整匹配同步委托的可观测动作、实际控制边和异常处理器，反馈边只保留
   能在下一次请求读取的稳定值。折叠仍要求一个连续的已验证指令区间。闭包外
   进入区间、不同捕获目标和可见的被删定义继续拒绝。复制写入确实达到保留使用
   时，必须证明原始位置始终等价，并沿其读值继续核对。无样本名、固定槽或 PC
   分支。
4. `ProveGeneratorDelegateFlow` 使用已有原始异常图、指令语意和寄存器 SSA，
   只记录候选的访问点和值，模式常量查询按 SSA 值在同一方法内复用。原始异常图
   和 SSA 各至多构建一次，原始普通邻接来自同一次构建。只有保留使用需要判定
   被删复制时才调用已有等价求解器。既有精确证明成功的路径无需此项分析。
   整包性能对照仍暂停。

[原始值流](../../../artifacts/decompile/main-mathjs-dense-delegate-values/trace.log) ·
[行为对照和反例](../../../tests/integration/generator_delegate_catch.mjs) ·
[验证证据](../../../artifacts/decompile/main-mathjs-optimized-delegate-final/verification.json)

## 生成器状态槽再利用（2026-12-05）

1. `SparseMatrix.mjs` 的异常构造器实参使用了与生成器对象相同的物理槽，
   但其定义出现在直接离开方法的路径上。投影曾因物理槽相同拒绝 PC 82，
   早于检查实际定义。SDK O2 编译的生成器异常构造夹具复现同一条件。
2. 这条证明同时检查普通操作触及该槽、首个原始状态定义、后续恢复和异常读取。
   对照覆盖无异常迭代、构造异常、首次 next 前的 return/throw、挂起后的
   return/throw 及迭代结束。测试改变复制前的写入，使原生成器对象被作为
   构造实参传出，仍然拒绝。异步生成器的同类槽再利用待验证。
3. 允许使用该槽的同期普通定义。每个握手仍需观察原生成器对象，任何保留读取
   都不能依赖被擦除的状态定义。已有恢复模式槽复用和普通代码复用共享这些约束。
4. `VerifyResumeRegisters` 继续使用原始 SSA 和同一份保留读取核对。新增
   的触发条件只来自接触同一个原始槽，未增加独立状态表、构图或第二次求解。

[旧版拒绝](../../../artifacts/decompile/main-mathjs-sparse-state-verified/baseline-test.log) ·
[对照和反例](../../../tests/integration/generator_state_reuse.mjs) ·
[验证](../../../artifacts/decompile/main-mathjs-sparse-state-verified/verification.json)

## 初次恢复与源码共享的定义（2026-12-05）

1. `SparseMatrix.mjs` 与独立 O2 夹具的共享整数定义都被标成可擦除握手输入。
   原始 SSA 从保留源码的下标计算追到这份定义，报 `kErasedDefinition`。
   O0 夹具把下标整数留在普通代码中，原先已经完整。
2. 同一问题可以出现在初次 RETURN 或 THROW 判断前，也可出现在之后含循环、
   构造或捕获的函数体。定向夹具覆盖普通及带 catch 的循环、getter 错误以及
   初次和后续的 next、throw、return。测试让保留源码读取 VM 恢复模式，
   验证这份不同来源不能冒充共享整数。异步入口和挂起后的判别准备仍用各自证明。
3. 只有已证实在初次 NEXT 上直线执行的标量准备可以进入投影。每个保留定义的
   输入仍沿原始读取追溯，待删 VM 定义和把 suspended-start THROW 导向用户
   catch 的候选继续拒绝。既有入口控制边重定位到首个保留的准备指令。
4. `VerifyResumeRegisters` 和 `VerifyRetainedRegisterUses` 共用原始异常 SSA；
   同一次用值遍历挑出需要保留的准备，没有额外构图、求支配或 SSA 构造。
   模式准备不承载源码值的已发布方法依旧折叠原握手。

[旧版夹具拒绝](../../../artifacts/decompile/main-mathjs-sparse-constants-final/baseline-test.log) ·
[行为与反例](../../../tests/integration/generator_entry_constants.mjs) ·
[位置与制品](../../../artifacts/decompile/main-mathjs-sparse-constants-final/verification.json)

## 独立赋值的求值重试（2026-12-05）

1. `lruQueue.mjs` 首次求值时，循环调用中的前缀更新已经落入实参。
   函数前面的 PC 25 写入无法进入另一处表达式，旧版放弃全部赋值提案。循环里
   的写入因此变成独立效果，原成员引用最终以 `kNotInline` 拒绝。固定 SDK
   生成的 O0/O2 命名成员夹具复现同一调用拒绝。
2. 同一回退作用于独立语句、分支、循环和同一调用的多个操作数。命名及计算
   成员夹具核对接收者、访问器、setter、守卫分支与异常顺序。颠倒 setter
   顺序的单测保留不能移动的写入和原调用拒绝。含跨异常阶段的选择性重试尚无
   独立实包验证。
3. 只有同时存在已放置和未放置的提案，才尝试仅排除未放置的写入与消费点对。
   旧排程的成功提案仍须在新排程中通过所有权、效果顺序、异常和成员引用的
   独立检查。测试把前缀更新改为后缀，原可观察轨迹确实改变。
4. `BuildEvaluationAttempt` 从失败计划复用现有写入到消费点列，重试共用同一
   `ValueProgram` 和调度器。调整将改变定义的使用者与效果后缀，须重跑排程；
   逐条修改既有放置缺少这两项证明。选择性重试至多一次，成功首轮不增加重试。
   失败时使用现有回退，在本次既有工作额度内完成。未新增 CFG 或 SSA 表。

[旧版轨迹](../../../artifacts/decompile/main-mathjs-lru-predicate-assignment/trace.log) ·
[行为与反例](../../../tests/integration/independent_assignment_retry.mjs) ·
[位置与制品](../../../artifacts/decompile/main-mathjs-lru-selective-final/verification.json)

## 嵌套数组的条件展开（2026-12-05）

1. `OfflineFindDeviceApi.ets` 与独立 O2 夹具都在 `kPhaseConsumption` 拒绝。
   外层数组的构造区间已进入成员调用。条件展开所属的内层数组原本是同一区间的
   操作数，登记其选择区间后，外层原事件归属被内层的归属覆盖。
2. 独立夹具覆盖内外各有选择、单层展开、先计算再调用、无选择的内层展开，
   并检查成员读取后被替换时仍调用原函数。原应先读取的成员如果移到展开后读取，
   对照能检测到新函数和不同事件顺序。O0 条件展开主要停在 `kOrder`，带外层
   选择的 O0 形态停在字面量存储投影。O2 三层数组探针也停在 `kOrder`，
   这些是独立缺口。
3. 只有内层唯一的外部读取已经放置在确切的 eager 操作数上，且事件原归属与
   外层区间一致，才保留外层的成员归属。内层的最后一次 Commit、每个选择汇合、
   每个事件和异常目的地仍由原区间验证。无此放置的独立数组继续用原路径。
4. `IndexExpressionLiteralReferences` 使用同一份事件索引和既有嵌套区间列。
   `Composition::LiteralSpan` 对普通事件及选择执行点采用同一归属判断。
   没有新增构图、求解或重试，额外存储限于有已发布嵌套操作数的现有索引列。

[旧版夹具拒绝](../../../artifacts/decompile/main-offline-find-device-final/baseline-test.log) ·
[行为与反例](../../../tests/integration/phased_nested_array_selection.mjs) ·
[位置与制品](../../../artifacts/decompile/main-offline-find-device-final/verification.json)

## 重复调试文件名（2026-12-05）

1. 两个独立的模块描述符共用逐字相同的嵌入包文件名。路径规划在执行任何
   反编译前以 `kCollision` 拒绝。调试元数据和两个不同的本地导出表证明两条
   记录都需要独立源码路径。
2. 同样的歧义可覆盖任意多个模块；单测验证三条共享身份及超过 200 条的批次。
   仅大小写或扩展名不同、命名空间限定后才碰撞以及重复描述符是独立反例。
3. 逐字相同且已经过路径验证的包文件名发生冲突时，全组使用各自描述符。
   继续核对全局输出路径的大小写折叠唯一性。回退路径竞争时保留先前已经
   唯一的路径，拒绝相互冲突的回退，不依赖记录顺序。
4. `PlanRecordSourcePathSet` 复用现有文件级路径表、描述符编码和排序索引。
   只有成功生成回退路径的文件才做第二次排序，复杂度保持 O(N log N)，
   无额外的逐记录文件读取。

[定向复验](../../../artifacts/decompile/main-a6fe-duplicate-source-identity-final/verification.json) ·
[路径反例](../../../tests/unit/structure/record_path_test.cc)

## 选择前序表达式中的字面量（2026-12-05）

1. 实包 PC 404 和 SDK O0/O2 夹具均在同一个 `kPrefixEvent` 拒绝。
   字面量的嵌套分配已经由 `LiteralPlan` 绑定到原始字段，但 `Prefix`
   只把完整字面量区间用于更早的实参。这里它是当前空值选择前的调用操作数。
2. O0/O2 夹具覆盖普通接收者、链式接收者、调用后字段写入和先保存实参值。
   getter 在求值时替换外层成员，提早计算实参会改变实际调用目标与事件顺序。
   对照验证空值、假值、零、查找异常、调用异常和 setter 异常。需要跨不同
   catch 或分相暂存的字面量继续由现有检查处理。
3. 只有完整字面量区间、它的确切内联读取及已有表达式根均成立时，才继续
   到该根。遍历仍检查每个事件的归属、顺序和异常。经过最后写入后，必须
   沿已验证的内联根抵达同一个表达式，根仍由原前序规则安排并独立复验。
4. `OperandSelections::Prefix` 复用已建立的字面量事件索引和 `roots_`。
   定位和复验同走该入口，未新增图、索引或重试。

[旧版事件轨迹](../../../artifacts/decompile/main-earphone-device-item-order-trace/trace.log) ·
[行为和反例](../../../tests/integration/predicate_literal_prefix.mjs) ·
[验证](../../../artifacts/decompile/main-earphone-device-item-final/verification.json)

## 选择边转发重复标量（2026-12-05）

1. `CeliaCallUtils.mjs` 首次发布的选择包含数组尾部的合流。原始 SSA 的
   整数复制可重复拼写。发布数组后，该复制被标为可擦除的纯操作。旧版的
   选择复验只查保留绑定，于是丢失同一条转发边。同步和异步 O2 夹具都
   复现该所有权拒绝。
2. O0 同样源码、预先保存选择及使用同一 getter 结果的夹具覆盖近邻路径。
   把 getter 重复调用、交换常量所在分支都会改变观察结果。另一个 O2
   动态数组探针仍停在较早的字面量存储投影，单独保留该缺口。
3. 允许转发已验证的可用绑定或已验证的可重复纯立即值。直达合流边和带
   搬运的前驱都保留原始输入。编译器选择何种寄存器和复制布局不决定
   准入。树流检查常量的节点类型，边操作数校验核对精确值与所属边。
4. `HasForwardableSelectionValue` 复用 `RepeatedEvaluationOperand` 和原
   可用绑定证明，供普通分相选择发现和嵌套路径发现共用。表达式生成和
   边校验继续用同一个常量查询。无额外构图、索引、求解或重试。

[旧版拒绝](../../../artifacts/decompile/main-celia-call-final/baseline-test.log) ·
[行为与反例](../../../tests/integration/phased_forwarded_immediate.mjs) ·
[定向验证](../../../artifacts/decompile/main-celia-call-final/verification.json)

## 条件字面量的异常快照（2026-12-05）

1. `LiveViewCapsule.mjs` 两个字面量臂的分配和属性定义带异常快照。旧版
   拒绝任何此类字面量臂，即使统一快照计划能表示所有原始状态，导致接收者
   调用不能内联。放行正确计划后，树逆向校验又把相同原边的多条前缀保存
   误读为字段求值后的保存。O0/O2 `try/finally` 夹具复现两个检查点。
2. 带 `finally` 的调用内求值以及先独立求值再调用均做行为对照。覆盖
   接收者、正常和异常 await、清理、外层错误传播。更新捕获状态后抛出的
   字面量反例仍拒绝合并；把更新放到抛错之后会改变 catch 实际看到的值。
   带第三层字面量或额外调用的探针仍停在树放置检查。
3. 独立 Before 保存仍由原路处理。统一快照路须对每个原始异常事件证明
   处理器和快照相等，继续验证合流前每个 Commit。树校验按原始边标识和
   完整前缀序列判定，字段求值后的保存仍保留独立的时间点义务。
4. `LiteralArmIndex` 消费 `PhaseCorridors::NeedsLocalStage` 和 `SameCatch`，
   `TreeEdgeFlow` 复用原有边保存匹配和语义复验。未增加构图、索引或重试。

[旧版字面量臂轨迹](../../../artifacts/decompile/main-live-view-capsule-arm-trace/trace.log) ·
[保存误判轨迹](../../../artifacts/decompile/main-live-view-capsule-field-verifier-trace/trace.log) ·
[行为与反例](../../../tests/integration/phased_literal_arm_staging.mjs) ·
[定向验证](../../../artifacts/decompile/main-live-view-capsule-final/verification.json)

## Retained exits across nested loops (2026-12-07)

1. `RuleExpandProcessor.expand` 有六层自然循环。出口收敛保留共同尾部，
   把私有路径的前缀安排在最外层。前缀的原始入边来自最内层，穿过中间层
   时被算成另一个正常出口。最小三层图在旧版同样报 `kLoopExits`。
2. 前缀增加零到 800 个拆分块均可恢复，覆盖 200/201 的边界。增加一条循环外
   入边则保持拒绝，因为内层不能拥有可能绕过循环直接进入的前缀。固定
   前端编译的 O0/O2 三层循环与带标签跳转是相邻护栏，旧版也能恢复，前后
   字节一致。其正常执行和逐点抛出共 4,088 组 Node 行为对照通过。
3. 仅对普通流中全部原始入边能证明同一较窄作用域的前缀应用。按该来源
   到当前目的地实际穿出的循环选择修正，继续用原始边复验循环归属、唯一
   正常出口和跳转标签。带清理及分相控制的出口仍用原证明。
4. `ExtendLoopExitCorridors` 复用既有入边统计和候选归属，`LoopControlBuilder`
   复用现有祖先索引定位冲突，额外查询仅在已有出口重试且确有更窄作用域时
   发生。未增加构图、图复制或求解重试。新增单测复验三个正常出口、跳向
   最外层的原始边和拆分规模；真实模块用正常 CLI 定向完整导出。

[首个拒绝和归属轨迹](../../../artifacts/decompile/main-e8ad-rule-expand-loop-trace/export.log) ·
[最小图与外部入口反例](../../../tests/unit/source/loop_exit_test.cc) ·
[旧版运行结果](../../../artifacts/decompile/main-e8ad-loop-tests-final/baseline-test.log) ·
[O0/O2 护栏](../../../artifacts/decompile/main-e8ad-three-loop-compiled/nested.js) ·
[定向导出](../../../artifacts/decompile/main-e8ad-rule-expand-production/report.json)

## Argument prefixes in snapshot evaluation (2026-12-07)

1. `y2.ets` 和固定编译器 O0/O2 的命名调用夹具在相同的快照复验义务拒绝。
   当调用结果在第一次比较时保存，复验要检查整棵操作数树。实参前缀已经
   归属于该调用，复验却把这些事件当成夹在属性读取和调用之间的独立语句。
2. 夹具覆盖计算键、另一个实参及调用之后的独立屏障。替换接收者的 setter
   可观察到方法提前或延后读取；逐点注入异常能区分漏写、重复调用和顺序变化。
   对照还检查快照第二次读取时不会重新调用方法。分相前缀继续由分相证书处理。
3. 普通实参前缀有明确的 `UseId`、根顺序以及原始放置。正向读序在实参值之前
   回放前缀，反向区间以相反顺序回放。区间计数相对于块，跨块前缀的读仍按
   已有实参归属访问。独立的屏障保留原事件，无法被加入实参区间。
4. `ArgumentPrefixes` 仍是实参前缀的唯一所有者。快照候选、恢复原定义和
   复验使用这一份事实，并各自检查读取可用性、实际覆盖和事件顺序。无额外
   构图、邻接复制或求解重试。新增遍历前缀的工作量与所访问的根数成线性关系。

[原始事件和归属](../../../artifacts/decompile/main-f03c-y2-snapshot-prefix-owners/trace.log) ·
[旧版 O0](../../../artifacts/decompile/main-f03c-y2-snapshot-production/baseline-fixture-o0/manifest.json) ·
[旧版 O2](../../../artifacts/decompile/main-f03c-y2-snapshot-production/baseline-fixture-o2/manifest.json) ·
[夹具与反例](../../../tests/integration/argument_prefix_snapshot.mjs) ·
[真实记录与制品对照](../../../artifacts/decompile/main-f03c-y2-snapshot-production/report.json)

## Guarded member calls before return and throw (2026-12-07)

1. `CosDataProvider.mjs` 的原始树在 `null`、`undefined` 和实际调用路径各有
   一个返回，三个返回读取同一绑定。既有语句摘要只承认循环或分支跳转，
   导致本应使用原生可选调用的已保存方法落入普通调用打印。SDK O2 的
   `for…of` 夹具在同一打印点复现；O0 夹具继续走已有投影。
2. 回归覆盖函数体与循环、顺序与嵌套守卫、相等与不同的退出值。端到端夹具
   比较接收者、跳过实参、返回和抛出、迭代器关闭以及 `finally`。内联 cleanup
   抛出时按已核对的 ABC 异常边验证第二次 cleanup。跨前向标签的值退出、
   不同但文本相同的副作用表达式仍缺少合并证明。
3. 所有空值分区必须共享退出种类、返回语义与操作数。可以保留共享的原语句，
   或合并读取同一绑定及相同字面量的副本。实参和 getter 仍在原生可选调用中
   按原序求值，等效退出读取在调用之后。不同返回值或异常载荷保持拒绝合并；
   保留的退出语句有真实范围，其余副本记录为边界。
4. `StatementProgram` 复用原语句图与支配验证，`ChooseStatement` 在既有空值
   摘要中消费共同退出。有尚未投影的成员调用时，才让结构化图包含函数级
   退出和独立的保护区入口。目标方法的图构建和支配求解各一次，原有 71 个
   节点中可达节点由 19 增至 71；无额外图复制或求解重试。

[原始退出树](../../../artifacts/decompile/main-f03c-cosdata-statement-tree/trace.log) ·
[O2 基线拒绝](../../../artifacts/decompile/main-f03c-cosdata-production/fixture-o2-baseline/manifest.json) ·
[行为夹具](../../../tests/integration/optional_abrupt.mjs) ·
[归属及范围回归](../../../tests/unit/source/optional_continuation_test.cc) ·
[图计数](../../../artifacts/decompile/main-f03c-cosdata-program-counts) ·
[真实记录](../../../artifacts/decompile/main-f03c-cosdata-final/report.json)

## Forward labels for multiple loop landings (2026-12-07)

1. 两个 Kotlin 模块及 SDK O0/O2 夹具均在旧版报 `kLoopExits`。自然循环
   的某些出口到达循环外路径也会进入的落点，单一正常续接无法表示先后执行
   的不同后续操作。该形态不满足前缀只能从循环进入的前提。
2. 夹具有三个落点、循环外绕行、循环携带值、两个后续作用点，并逐点注入
   异常。单测覆盖嵌套循环、出口路径拆分 200/201 块及几何规模、同一落点的
   多条来源、伪造原始退出边，以及直接跳入循环内部的反例。
3. 普通可规约循环退出无需跨越独立的协议关闭步骤时，前向布局可以放置
   未能收敛的原始出口边。标签必须包含退出源而且结束在对应落点之前，落点
   仍可由外部原边进入。原边的并行赋值保持在原边。不可规约的独立循环内部
   入口仍拒绝，分相清理、原生迭代关闭的多落点仍需专门的既有证明。
4. `LoopControlBuilder` 在归属收敛拒绝后扩展其原有投影。
   `BuildScopedForwardControl` 复用嵌套前向退出和标签计算，终端投影节点
   发布为原 `EdgeId` 的 `RegionTransfer`。两个真实方法各观察到一次布局
   和一次独立验证。标签化需要既有前向布局和校验，没有再次尝试循环布局、
   复制落点或新增语言值图。此前修好的 `RuleExpandProcessor` 制品一致。

[目标原始图与拒绝](../../../artifacts/decompile/main-f03c-kotlin-stdlib-loop-trace/trace.log) ·
[双方原始出口边](../../../artifacts/decompile/main-f03c-kotlin-loop-final-evidence) ·
[携带值行为夹具](../../../tests/integration/shared_loop_landings.mjs) ·
[投影与反例](../../../tests/unit/source/loop_exit_test.cc) ·
[生产结果](../../../artifacts/decompile/main-f03c-kotlin-loop-production/report.json)

## Eager sibling operands at an inherited selection join (2026-12-07)

1. `ArtistFilmItem.getCornerInfos` 的外部成员读取位于 PC 192，原调用位于
   PC 490。第二次 `getSubscriptContent` 的四个可选实参共用一个消费者。
   内层判断继承外层的汇合点，因此普通选择发现拿不到本地结果行；原生子选区
   没有交给成员引用的区间验证。API 12/24 的 O0/O2 夹具在调用计划上也报
   `kNotInline > kRoot > kCrossRegionValue`。
2. 定向夹具分别改变兄弟实参数量、外层直接调用与内层构造、独立的提前返回、
   以及后续访问是否受空值保护。行为检查覆盖空接收者、转换结果为空、
   实参 getter 的副作用和异常、调用时的接收者。把成员读取移到实参之后的
   反例会调用替换后的成员；必需的后续访问仍会在空转换结果上抛出。
3. 原操作的两个独占读取必须通到同一求值根。没有本地输出时，可借已有对应
   判断的候选结果，前提是该结果的独占使用属于已有成员实参域。提交仍要求
   完整的选择输入、原边归属和求值区间证明。额外括号造成独立选择的
   `split_optional` 变体仍报调用引用拒绝，首个不满足的区间条件待追踪。
4. `FindConditionalExpressions` 通过原控制边索引借已有选择结果，成员引用
   区间规划和独立验证复用同样的输入。查询只在检查同一求值根的兄弟实参时
   增加一次有界读取。无需新图、邻接复制、支配求解或额外重试。

[首次拒绝](../../../artifacts/decompile/main-f03c-artist-nested-arm-trace/trace.log) ·
[编译变体对照](../../../artifacts/decompile/main-f03c-artist-shared-optional-candidate/report.json) ·
[行为夹具](../../../tests/integration/nested_reference_shared_join.mjs)

## Literal receivers in checked phase composition (2026-12-07)

1. `AudioControlOperation.start` 的受守卫实参已通过原事件顺序检查。首个缺失
   的证明在 `IndexExpressionLiteralReferences`，字面量作为属性读取的基值，
   同一原对象又出现在 VM 调用接收者槽，因而被判有第二个外部观察。先前普通
   路线的相同条件已由 `IsMemberReceiver` 处理；普通路径和经暂存保留值的路径
   仍有各自的构造和区间验证。
2. SDK O0/O2 的命名成员、计算成员、数组展开、对象、嵌套调用和同步保护区
   都复现相同的 `kNotInline > GuardedCallError::kOrder`。测试注入字段 getter
   和调用抛错、尚未初始化的捕获、实参中替换被调用成员，以及真实的第二次
   观察并修改接收者。把成员读取推迟到实参之后会改变轨迹。
3. 仅当 `IsMemberReceiver` 证明接收者与属性基值为同一规范操作数，且求值计划
   使用原生成员引用时，才略过重复的 VM 接收者槽。不同接收者、宿主显式调用
   和真实外部观察仍参与计数。构造的原效果、异常派发、存储值和调用身份仍由
   已有的字面量区间与调用验证器分别核对。未在实际设备执行整模块。
4. 普通、分相字面量和表达式复验消费同一接收者同一性查询。新增检查位于
   现有的单次操作数遍历，复用原用点、别名和字面量事件索引。没有新增构图、
   邻接复制、求解或投影重试。

[第一处失效](../../../artifacts/decompile/main-f28-audio-fusable-trace/trace.log) ·
[独立编译对照](../../../artifacts/decompile/main-f28-audio-literal-cases/report.json) ·
[行为用例](../../../tests/integration/literal_member_receiver.mjs) ·
[真实记录](../../../artifacts/decompile/main-f28-audio-array-reference-production/report.json)

## Retained predicates before literal fields (2026-12-07)

1. `CollaborateControlService.requestStream` 的条件展开已经通过选择区发现和
   自身的区间检查。较早的选择试图成为该展开的测试操作数，在
   `LaterOperands` 遇到原始对象分配而拒绝；两个分组仍被视为相互依赖。
   SDK O2 的析取、合取和三元变体同时暴露早期条件与晚期对象字段。
2. 同步、异步、短路两边和保护区内注入异常均有独立编译对照。直接写在
   字段内的条件无需分离，O0/O2 对照保持原产物。显式 `!!enabled` 的
   四个变体仍报 `kLiteralStagedStorage`。旧版 O2 跟踪显示相同的有序
   分配被跨越，但两层额外的选择阻隔了字段的直接用点。O0 还碰到独立的
   测试作用域检查。后续需核对跨多层谓词的归属。
3. 只有原值具有保留绑定、分配前可用，且分配成功先于读取它的测试时，才让
   字段引用该原绑定。字段身份来自已有字面量表，纯搬运沿用选择操作数的单
   用点查询。晚于分配的定义、已发布选择和必需的谓词前缀仍走原检查。反例
   通过捕获分支的 getter 抛错和未选择分支上的 getter 断言，检查异常归属与
   副作用计数。
4. `OperandSelections::CheckAll` 在登记前缀与依赖前使用同一规则。它借用
   已有值可用性和 Commit 关系，普通发现与独立复验共用入口。每个候选仅
   追加有界用点查询和支配查询；没有新增建图、邻接复制、求解或重试。

[实样分组跟踪](../../../artifacts/decompile/main-f28-collaborate-group-trace/trace.log) ·
[双重布尔转换跟踪](../../../artifacts/decompile/main-f28-collaborate-fixture-proof-trace/coercion-sync-O2.log) ·
[独立编译对照](../../../artifacts/decompile/main-f28-collaborate-verified-oracles/fixture-report.json) ·
[行为用例](../../../tests/integration/literal_selection_order.mjs)

## Forward layout for multiple captures of one declaration (2026-12-07)

1. `BuildPhasedCellLifetimes` 首次报告 PC 10 的创建点。仅以该点重排可令它
   进入声明范围，但同一变量的 PC 3 创建仍在外层。函数声明、静态方法及
   SDK O0/O2 复现同一条未满足的声明作用域义务。
2. 夹具覆盖共享绑定的读、写闭包、初始化前逃逸、早退、输入读取异常、
   捕获后的回调异常和不同调用间的变量隔离。控制单测同时覆盖三个捕获点
   分布于共同路径及两个兄弟分支。曾由前向布局恢复的 switch 记录产物
   逐字节一致。普通路线的条件作用域也保留原产物。
3. 分相布局只重试一个已证明的首次初始化声明，合并该声明本轮的全部逃逸
   捕获点。前向调度必须服从原始边和所有布局约束；会反转原路径的约束
   继续拒绝。独立的布局、捕获与初始化检查仍能拒绝不可表达的组合。
   不同声明相互制约及循环重入的多声明布局未在此次扩展。
4. 生命周期验证在原捕获遍历中收集缺失的位置，普通异常投影直接借用已核对
   的真实 phase 前缀。前向调度复用既有入度与位置数组，按捕获点数添加
   线性处理，只有外层值区域投影需要对位置编号做重映射。无新增构图、邻接
   拷贝或第二次重排。

[旧布局的两个见证](../../../artifacts/decompile/main-f28-watermark-cell-scope-trace/trace.log) ·
[前向布局反例](../../../tests/unit/source/forward_layout_test.cc) ·
[行为用例](../../../tests/integration/phased_deferred_scope.mjs) ·
[定向对照](../../../artifacts/decompile/main-f28-watermark-all-capture-production/report.json)

## Discarded field prefixes in linear member references (2026-12-07)

1. `Column.offset` 的实参已通过私有对象和字段归属检查。线性调用区间在
   从字段回到对象基值时仍有 PC 198、215 的两条独立读取，导致成员引用
   无法发布。SDK O0/O2 的多字段、晚期 RHS 和内嵌对象变体复现同一拒绝。
2. 定向行为用例覆盖多个字段连续求值、属性 getter 改写原方法、提前保存的
   属性值和不同求值阶段抛异常。直接、数组及周边实参对照保留原字节。含
   动态键转换或推断名称的字段继续由各自的顺序证明处理；分相路线没有改动。
3. 仅把已验证私有构造中、从前一字段提交到当前 RHS 的完整连续效果纳入
   前缀。候选根必须独立且结果未被观察；由实参或其他字段持有的根不能
   重复归属。getter 抛错仍在调用前传播，实参改写成员属性后仍调用先前
   读取的方法。真实调用还验证了继承的属性 setter 不参与自有字段定义。
4. `Domain` 复用已有线性调用区间和操作效果边界查找未占用的后缀，发布
   使用现有 `LiteralFields`。独立校验重放每个已发布前缀，要求作用域、
   效果顺序与字段归属全部闭合；普通核验照常核对原始求值点。候选索引
   只记录该区间的弃值根，按事件终点查询，各前缀只消费一次。没有新增
   构图、图复制、求解或重试。

[原线性区间](../../../artifacts/decompile/main-f28-shutter-native-reference-trace/trace.log) ·
[行为用例](../../../tests/integration/literal_selection_order.mjs) ·
[编译与实样对照](../../../artifacts/decompile/main-f28-shutter-linear-fields-production/report.json)


### 无帧观察清理尾部的入口帧（2026-12-07）

第一处失败发生在 `EnvironmentRenewal` 重放不同深度的异常到达时。旧实现只计入
具体令牌的本地深度；同一份 `EnvironmentDemand` 在 `AnalyzeEnvironmentGraph`
已用 `EntryFrameCount::Available` 计入创建者证明存在的入口帧。继承词法写入、
真假路径、异常派发和普通帧读的所有者保持不变。

该规则适用于各类到达，在每条可达边上按实际深度检查足够的帧。具体令牌路线
一直禁止弹出入口帧，故进入无观察尾部前未消耗这项前提。无观察尾部逐点重放
剩余的 pop 需求，确认沿途没有读、写、创建、挂起与其他帧观察，也没有可能
无界弹出的环。原始边、效果及异常不被删除。值图和独立复验借用该需求，
不重建图。两种帧不足与有观察的反例，以及入口前提丢失的反例，均在
`environment_renewal_test` 中检验。
[同档 Release 测试](../../../artifacts/decompile/main-f9ba-pull-down-renewal-tests-final/ctest.log)

实样 `insertDataByPullDown` 原始尾部有词法读，因而继续拒绝在读之前投影帧。
诊断副本用临时终点隔开首个未知读取，复现纯清理尾部的同一条件并通过输入验证。
未提交该诊断副本。真正发布还需在同一方法中复验证明可保留的前缀、原始异常分派
和源位置，含多个未知读取的情况仍待覆盖。
[实样跟踪](../../../artifacts/decompile/main-f9ba-pull-down-first-load-demand/real.log) ·
[候选结果](../../../artifacts/decompile/main-f9ba-pull-down-renewal-verify/report.json)


### 模块词法链边界上的类成员缺口（2026-12-07）

前一阶段确定 PC 1019 的一次异常到达已越过已知词法链。用于继续恢复的
共同条件是模块入口创建常规类并已证实其完整捕获链，且复用的两路帧
重放在同一读取点得出确定的深度。深到达仍选择链内的一层，浅到达因
额外 pop 越过该链。普通的短前缀只证明帧存在，无法证明更外层没有词法帧。

类创建证明负责入口身份，异常帧重放负责到达和深度，原词法缺口机制负责
核对原指令和工作指令、复验截断后的流程及标记的源码位置。首个分相绑定
视图及替代视图均已失败后才重放观察；借用原相位图和帧 SSA，只为可达的
词法读收集位置。确定缺口时工作体的可达性发生变化，因此按原缺口路线
重新验证一次分相分析和树。已具备完整绑定的输入沿原路径结束。

O0/O2 的同步与异步近邻保留相同的捕获帧时完整导出。另一组将读取前的
工作终点并入更大的控制尾部，缺少精确的原始语句所有者，复验保留原成员
省略证明。更外层命名绑定的 Ark 反例证明，不能把越过某个局部前缀解释为
固定值。构造器、需要单独构建参数签名的成员、无法证明最终读取对应的
多个交互位置，仍使用原有恢复判定。
[实样定位及近邻验收](../../../artifacts/decompile/main-f9ba-pull-down-partial-final/report.json) ·
[Ark 命名祖先对照](../../../artifacts/decompile/main-f9ba-pull-down-named-ancestor/report.json)

### 关闭失败读取共享函数构造器（2026-12-07）

1. 共同义务是按原始到达边解释词法读取。旧版对模块的普通子函数仅发布
   条件绑定。把同一创建证据接到帧分析后，实样 PC 904 和 O0/O2 的同步、
   异步近邻都到达模块词法链末端。旧版关闭标记还要求迭代调用使用混合的
   `next` 来源。实样使用普通 `next`，仍有完整的关闭及源码返回对应。
   [实样探针](../../../artifacts/decompile/main-logout-frame-provisional-trace/trace.log)
2. 相同义务还覆盖挂起后进入迭代、可变词法标签、回调抛错和正常耗尽。
   反例使用同一条关闭路径读取紧邻的另一个槽位，缺口仍定位到实际读取。
   含两个独立内层处理器的较近反例继续验证已知源码路径和未解决的缺口。
   [定向测试](../../../tests/integration/terminal_close_frame.mjs) ·
   [Ark 轨迹](../../../artifacts/decompile/main-logout-pinned-intrinsic-ark/verification.json)
3. 源码替换要求完整的模块入口链、关闭前后确定的读取深度、恰好抵达
   `GlobalEnv` 的已锁定槽位，以及最终投影仍具备未经收窄的语言读取。
   锁定运行时的 `LexicalEnv::GetProperties` 使用三个保留槽，`GlobalEnv`
   在相同数据起点先放 self 和两个 SharedObject 字段，再放
   `SFunctionFunction`。Sendable 函数原型的自有构造器不可写且不可配置。
   通过 SDK 回编并在 Ark 验证对象身份，覆盖 getter 抛错、调用抛错和
   返回值检查失败。若仍依赖假定接收者为空来裁剪读后的成功边，保留缺口。
   [运行时原型初始化](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/builtins/shared_builtins.cpp) ·
   [字段布局](../../../references/openharmony/arkcompiler/ets_runtime/ecmascript/global_env_fields.h)
4. 由现有关闭帧分析消费创建点和词法帧重放结果，持有原读取到构造器的
   对应。源码恢复的 `BindCloseActions` 在最终图上验证插入标记的
   `return` 和实际关闭链，打印器在原 GetValue 位置读取已证实的构造器。
   没有新增图，初始和试改后的验证沿用原有流程。独立的多来边
   `LiveFrameSelection` 还需消费同一事实并证明每个实际观察点的标记。
   [帧分析](../../../src/source/close_frame_selection.cc) ·
   [源码关闭对应](../../../src/source/for_of_recovery.cc)

### 退出迭代器时的词法帧选择（2026-12-07）

1. 实样与普通函数的关闭合流使用同一个 `GlobalEnv` 读取证明。类成员的
   多来边路线还需要把 `break` 关闭引起的新异常与保留原异常的转抛区分开。
   旧版在两处构造器读取及关闭失败来源处拒绝；复用对应后，还必须独立
   复验切换到另一词法绑定时已有的 TDZ 去除仍然成立。
   [真实方法与关闭来源](../../../artifacts/decompile/main-activity-intrinsic-close-outcomes/trace.log) ·
   [来边覆盖与比较成员](../../../artifacts/decompile/main-activity-intrinsic-nominal-verifier/trace.log)
2. 显式退出的证明按原始关闭端口和最终源码动作对应，分别保留 getter、
   调用和返回值检查失败。原循环体先抛异常时，发布方法的轨迹保留其
   异常和值，错误日志和收尾仍按原帧执行。现有迭代器关闭和普通函数
   回归核对早返回、继续和异常转抛。走普通关闭重放的直接退出近邻仍有
   标记寿命缺口。带挂起的迭代器关闭还需要核对其恢复边。
   [发布方法轨迹](../../../artifacts/decompile/main-activity-intrinsic-method-ark/verification.json) ·
   [近邻状态](../../../artifacts/decompile/main-activity-break-fixtures/summary.json)
3. 只在关闭证书和最终源码动作同时配对且每项失败的帧一致时为退出设置
   标记。词法替代值必须仍在原读取处有效。已省略的 TDZ 检查要求替代
   捕获也有创建者的无延迟初始化证明。关闭中以比较为由排除异常边，
   要求它在所有证书所属区域都已验证为非抛出比较。
   [读位置与正式输出测试](../../../tests/integration/activity_list_close_frame.mjs)
4. 关闭帧复用 `CompletionPorts` 的原始来边、已有的顺序以及源码图原生
   失败端口，沿用同一遍标记和观察点验证。替代捕获读取消费既有
   `CaptureCells`，沿用记录级绑定验证和打印计数。没有新增图。
   SDK 原文回编、实包定向制品对照和提取方法的 Ark 行为对照各自核验了
   对应义务。仍缺原应用的设备执行对照。
   [制品对照](../../../artifacts/decompile/main-activity-intrinsic-parity/verification.json)


### 循环换帧后的清理异常（2026-12-07）

1. 首个失败仍是 `EnvironmentRenewalError::kException`，但在联系人样本
   上，普通声明自身还需循环换帧证明。正常路径安装一代循环帧，后续迭代
   复制三个槽并替换该帧。提前返回在游标清理前弹出该代帧，getter 或
   调用抛错后共用转抛处理器，再读取更深的入口槽。旧版用单个代表物理帧
   推断声明，在继续循环的 PC 467 仍发现冲突。独立 SDK 同步与异步近邻
   在提前返回清理抛错时也观察到入口祖先改变。
2. 定向对照覆盖提前返回清理、正常空游标清理、getter 与调用分别抛错、
   正常数据循环、普通异常、同一游标第二次清理也抛错，以及共享捕获槽
   缺少证据的反例。二级嵌套关闭还会使处理器和捕获槽同时改变。现有证明
   只覆盖每个观察处都可独立解析的情况。
3. 可复用条件是两种来边上观察到的都是固定入口相对深度的读取，并且普通
   深度与换帧后的源码声明匹配。换帧求解器沿用原声明激活、复制闭合及资源
   异常合同。原异常边按实际操作和处理器验证，最终源码标记核对 getter、
   调用入口与每个条件读。正常来边继续读原捕获。超过模块运行时入口范围的
   读、写入和新捕获仍须另一项证明。无有效换帧的控制流以及重复异常来边
   分别在分析层保留独立拒绝。
4. `ProveEnvironmentRenewal` 仍拥有换帧和稀疏 SSA。代表绑定失败后才尝试
   以受检异常来边构建一次声明投影，用当前换帧校验独立复放一次。原相位图、
   寄存器 SSA 与所有异常边继续由原所有者保存。后续输入、值图及绑定消费者
   借用已核验的布局，避免反复求解。工作视图拥有自己的绑定表，重映射到值图
   的环境索引沿用原流程。源码发表继续由 `PlaceFrameMarkers` 核对真实异常
   端口。普通完整路线无额外重试。

[实样位置与 SDK 回编测试](../../../tests/integration/contact_pull_down_frame.mjs) ·
[异常来边反例](../../../tests/unit/analysis/phased_environment_test.cc) ·
[已发布方法的 Ark 对照](../../../artifacts/decompile/main-contacts-conditional-flow-oracle/verification.json) ·
[等价及嵌套近邻](../../../artifacts/decompile/main-sample-nested-ark-close-evidence/verification.json) ·
[制品对照](../../../artifacts/decompile/main-contacts-final-verified-parity/verification.json)


## 分相结果保存的可用性（2026-12-07）

1. 分相保存值的候选及独立复验都查询正常边与异常边上的支配关系。源图、版本
   和入口一致时，这些查询与方法级可用性证明使用的支配关系相同。需求点取决于
   每份求值计划的别名和保留读取，仍各自索引。
2. 同图同入口的借用路线在三个动态 ISA 版本的已有复现上与独立求解对照，
   覆盖寄存器复制、块拆分、异常读取、外部读取及不同处理器。反例保留拒绝。
   独立的可用性测试继续覆盖正常绕行、异常绕行、循环和 Phi 边读取。
3. `PhaseSnapshotReads` 只在已验证的不可变图与入口一致时借用
   `PhasedAvailabilityScope`。显式入口不同或没有活跃证明时，从实际入口
   原样求解，并在索引读取前释放已销毁的求解临时空间。
4. `PhasedAvailabilityScope` 持有原始全边支配树。构建提案及复验各省一次
   重复支配求解，源读取、事件顺序、输出所有权和异常语义仍独立检查。
   真实样本内层调用的结果跨多个读取。联合消费已验证选择区间和已验证保存点的
   发表义务仍待复现和修复，详见当前状态。

[同图结果保存测试](../../../tests/unit/source/result_saved_composition_test.cc) ·
[异常绕行及 Phi 反例](../../../tests/unit/source/phase_snapshot_reads_test.cc) ·
[真实样本对照](../../../artifacts/decompile/main-nested-reference-snapshot-parity/comparison.json)


## 拼接已验证的嵌套调用（2026-12-07）

1. `f0151/1718126` 的 PC `2549` 先执行内层调用，PC `2560` 和
   `2593` 各读取一次它的结果。前一轮定位的首次保存可用性仍成立。原计划
   先用保存值证书开放条件实参，在这之后内层引用才第一次通过；首次组合时
   尚无该条件实参。直接合并边的实验又表明选区执行锚点必须随之更新，
   原锚点会在独立的选区归属校验被拒绝。
2. 同文件 `CommonLinkItem.mjs` 因同一缺口在外层调用拒绝。独立 SDK
   O0/O2 夹具覆盖调用结果作为多次观察的实参，以及短路回退和额外观察。
   Node 在每个可观察步骤注入异常，核对原接收者、抢先获取方法、方法替换后
   仍调用原方法、正常结果只保存一次和异常路线。
3. 仅在已有保存计划新发布选区后，存在未放置的成员调用，且其真实实参来自
   已证明引用的内层调用时尝试。新旧保存都在原始读取发生，原计划已发布的
   保存边保有独立归属。候选重映射执行锚点，完整选区、先前保存、作用域和
   异常顺序仍由共同校验重新核对。另有独立 getter 或不同异常状态需要自己的
   区间证明，现有负例保留。
4. `PlanResultSavedExpressions` 在同一图及同一异常保存计划上组合
   新开放的操作数。候选索引必须反映新的选区归属，但沿用原图、原始边、
   方法级支配关系及已有保存槽；没有生成新图。仅对有具体嵌套候选的
   方法多一次求值区间组合和独立校验。PC `2649` 的后续选择前缀仍未能
   消费该保存调用区间，继续按首个拒绝处理。

[原计划交接](../../../artifacts/decompile/main-f0151-saved-handoff-current/real.log) ·
[独立归属反例](../../../artifacts/decompile/main-f0151-saved-handoff-verify-loc/real.log) ·
[定向行为与产物对照](../../../artifacts/decompile/main-saved-call-extension-final/) ·
[旧引擎拒绝](../../../artifacts/decompile/main-saved-call-extension-validation/baseline.log) ·
[SDK 回归](../../../tests/integration/phased_phi_argument_catch.mjs)


## 条件实参复用已验证的嵌套调用（2026-12-07）

1. `EntryAbility` 方法 `1719351` 在 PC `2356` 先读取外层被调用
   属性。PC `2560` 的调用在已验证保存计划中有自己的条件实参。外层
   `Prefix` 从其 callee 进入后遇到内层属性读取，就因为原来的线性扫描
   看不到它在整个保存区间中的归属而拒绝 PC `2649`。独立 O0/O2 的
   命名与计算属性夹具在旧版复现跨区域引用拒绝。
2. 同一修复恢复 `BroadBandHandleCardView` 的方法 `1037142`。
   夹具从普通点语法换成计算键、把内层调用的接收者换成参数、或在
   条件后添加后续实参时仍走同一证明。getter 可选择不同函数来观察是否
   重读引用，异常注入覆盖原 callee 读取和内部首次保存之间的顺序。
3. `ReferenceCommit` 只消费现有结果保存计划中，确实在该发生点读取
   callee 的调用根。跳到原成功 Commit 前，仍检查外层异常范围和该结果
   在前缀结束处可用。原有选区作用域、归属、先前保存和完整源码验证
   保持各自义务。不同处理器或捕获状态继续由原路径拒绝，或保留独立调度。
4. `Composition` 仍拥有内部事件与一次执行的证书。`Prefix` 借用
   该证书保证正常完成，并保有外围事件和异常验证。调整的候选由现有
   选区发现和发布事务审查，控制流图和支配关系仍由原所有者持有。
   额外选区扫描仅在新保存区间已通过验证且还有未定成员引用时触发。

[首个前缀拒绝跟踪](../../../artifacts/decompile/main-f0151-outer-prefix-trace/real.log) ·
[原版 O0/O2](../../../artifacts/decompile/main-f0151-outer-saved-prefix-original/results.json) ·
[夹具与反例](../../../tests/integration/phased_phi_argument_catch.mjs) ·
[匹配对照](../../../artifacts/decompile/main-f0151-outer-prefix-acceptance/comparison.json)


## 生成器正常续接中的受守卫调用实参（2026-12-07）

1. `UtilOther` 方法 `855269` 的调用保存成员，先执行带 TDZ 守卫的参数，
   再以 `yield` 作为另一参数。线性调度已认识原生关闭的 RETURN 端口，
   但受守卫读取必须进入独立表达式组合。该组合的普通前驱索引仍把
   RETURN 分派视为正常分叉，因而拒绝 `yield` 的已拥有操作数区间。
2. 旧版本在命名访问和计算访问的 O0/O2 捕获夹具上复现。无捕获的原测试
   走已有线性调度，行为保持。新夹具在正常初始化和初始化前离开工厂的
   两种状态下检查 TDZ，并覆盖暂停期间替换 callee、正常续接、显式返回
   与抛出及四种迭代器关闭行为。
3. 适用于现有 `ForOfYieldReturn` 证书绑定的原始分派。普通求值只穿过
   证书的 NEXT 边，RETURN 目标的前驱边界仍保留。普通分支、未认证的
   清理、异常去向和原复制不使用这一通道。调用端仍按确切接收者和各实参
   的实际读取校验。
4. `YieldReturnCommit` 统一两处对已验分派的查询，`PhaseCorridors`
   统一普通事件分类。未新建图、索引、边或求解器。每条原边仍由已有
   组合遍历一次，关闭和完整源码的独立验证仍消费原始图。

[原组合停点](../../../artifacts/decompile/main-f0151-utilother-composition-trace/real.log) ·
[原版与候选 SDK 形态](../../../artifacts/decompile/main-f0151-utilother-generator-fixtures/results.json) ·
[捕获与关闭行为](../../../tests/integration/generator_yield_reference.mjs) ·
[真实样本对照](../../../artifacts/decompile/main-f0151-utilother-yield-acceptance/comparison.json)

## Dominated checks of a captured receiver (2026-12-08)

1. **共因。** `Call/602435` 在读取方法属性和计算空值实参之间
   有同一接收者槽的第二个初始化检查。原求值区间保留该检查为独立
   抛出事件，无法把已读属性与调用放进同一 Reference。O0/O2 的
   直接调用、普通实参和先求值其他实参的独立夹具在旧版复现。
   [普通路线跟踪](../../../artifacts/decompile/main-f0282-guard-normal-trace/before-O2.log) ·
   [新旧编译对照](../../../artifacts/decompile/main-f0282-receiver-variants/results.json)
2. **近邻。** 夹具覆盖提前返回、只支配部分控制路径的检查、支配
   所有路径的检查、检查失败后从 catch 恢复、async 以及 getter 替换
   已取出的属性。较早的外部对象 getter 后才出现第一次接收者检查的
   反例没有成功支配前提，保持原拒绝。跨 cell 推导和多个分支成功但
   没有一个共同支配点的情况仍未覆盖。
   [行为夹具](../../../tests/integration/initialized_receiver_argument.mjs)
3. **适用条件。** 原家族证明已确认捕获槽只会从标记变成同一成功
   构造的接收者，并校验读和检查的原始指令。只有先前检查的成功
   支配后续读时，后续检查才可消除。异常路线从实际 Commit 起算；
   同块从成功检查之后起算。getter、捕获槽的实际读、分支、调用和
   异常暂存仍分别验证。夹具对提前调用断言 ReferenceError，且对
   到达 catch 的情况验证后续检查仍能抛出。
4. **所有者。** [家族接收者证明](../../../src/source/family_tree.cc)
   在原效果顺序的完整支配区间上对检查点排序和扫描，复用已有
   `kReceiverGuard` 结果供普通和分相求值及发布检查使用。新增临时
   存储随已知载体的检查数线性增长，排序为 O(K log K)，无邻接复制、
   重建或新数据流求解。下游验收计数及 64 条定向产物对照见
   [发布验证](../../../artifacts/decompile/main-f0282-call-verified/comparison.json)。

## Language uses of an earlier eager operand (2026-12-08)

1. **共因。** `VarSpeedUtil/816202` 的后一个实参已包含保存值的
   算术表达式。前一个实参读捕获绑定，普通求值已把初始化检查证明
   为 `kCellGuard`。快照调度沿原始 SSA 使用链把该检查算成第二
   次读取，丢失前一个实参的区间，并让更早的成员 getter 留在独立
   根上。O0/O2 的直接赋值、算术包裹和自定义接收者均复现。
   [原事件跟踪](../../../artifacts/decompile/main-f0302-snapshot-trace/exact-O2.log) ·
   [编译基线](../../../artifacts/decompile/main-f0302-varspeed-sdk-baseline/results.json)
2. **近邻。** 回归覆盖利用初始化捕获的普通调用、catch、同一值的
   两次真实使用和捕获绑定在 TDZ 中的调用。getter 改写绑定可区分
   保存于 getter 之前的快照和应在 getter 之后进行的读取；后续数值
   强制转换替换成员属性，调用仍使用已取得的成员。真正的 TDZ 路径
   先执行 getter，再抛 ReferenceError，且不执行后一个实参。
   [行为夹具](../../../tests/integration/linear_member_argument.mjs)
3. **适用条件。** 此操作数必须是原索引登记的唯一语言读取，尚无
   其它已发布所有者，且消费者能嵌入操作数。它仍须紧邻已证明的
   后续快照区间。仍会抛出的检测须由原表示和顺序校验覆盖；实参
   跨块或跨异常域的额外合成继续由原路径证明。存在真实的其它观察
   时单次消费条件保持不满足。
4. **所有者。** `IndexEvaluationUses` 负责识别有效读取。发现和
   独立复验分别借用各自阶段已有的读取列，查询为 O(1)，去掉
   对每个候选原始使用链的复扫。快照和成员引用仍分别复验实际区间
   及发布。无新增构图或求解。
   [后端证明](../../../src/source/predicate_snapshots.cc) ·
   [定向产物对照](../../../artifacts/decompile/main-f0302-varspeed-verified/comparison.json)

## Discarded effects before a selected argument (2026-12-08)

1. **共因。** `TextMessageFullScreen` 两个样本的 PC 520、529
   分别读取同一 getter。第一次结果未消费，第二次参与分支。
   已有成员引用计划能证明条件臂，但只有属性写入与快照有特定关系
   时才会试算实参前缀。O0/O2 的单个、多个和嵌套条件读取复现
   同一个 getter 导致的区间缺口，省去前缀的对照原版即完整。
   [旧区间](../../../artifacts/decompile/main-f0314-reference-route-trace/simple-O2.log) ·
   [编译基线](../../../artifacts/decompile/main-f0314-getter-sdk-baseline/results.json)
2. **近邻。** 覆盖首实参、第二实参、两个独立选值实参、嵌套条件和
   连续丢弃效果。构建调用前就读取 getter 的反例保持在成员查找之前。
   getter 的第一次结果与第二次故意相反，前缀抛出时第二次读取及调用
   被跳过。另核对属性写入、非可调用值、getter 替换和原接收者。
   分相异常路径继续走既有证明，未把普通推导扩展到用户 catch。
   [行为夹具](../../../tests/integration/short_circuit_argument_stores.mjs)
3. **适用条件。** 前缀须是已证明求值走廊内没有其它所有者的可打印
   效果，且位于原成员查找之后，与该实参已拥有的原始事件区间连续。
   原始前缀不会跨越空档、已归属事件或成员读取。发现只记录可发布
   的精确实参使用，独立验证仍核对完整前缀和引用的先后。
4. **所有者。** [普通区间证明](../../../src/source/logical_evaluation.cc)
   共用现有领域索引和后缀搜索，借用同一暂存列表完成两条
   Reference 路由。前缀由现有 `ArgumentPrefixes` 保存和复验。
   区间内收集线性，按已索引的效果终点查询，连续前缀按原事件逐个
   验证。删除了先试存储形态、再跑一次区间的回退。无新增图、邻接
   复制或求解。 [定向对照](../../../artifacts/decompile/main-f0314-getter-verified/comparison.json)

## Member installations inside an already nested literal (2026-12-08)

1. **共因。** `RecordTutorials/935078` 的数组内对象带有访问器。
   原字面量计划已拥有其对象及数组元素的求值，外层成员引用区间仍将
   访问器创建与安装计作两次独立事件。O0/O2 的最小夹具只需要一个
   条件字段和数组内一个 getter，即复现相同的调用拒绝和区间缺口。
   [原计数](../../../artifacts/decompile/main-f0322-array-census-trace/getter_only-O2.log) ·
   [缩减夹具](../../../artifacts/decompile/main-f0322-tutorials-minimized/results.json)
2. **近邻。** 用例覆盖数组内对象、两层嵌套、getter/setter 配对、
   对象方法与条件字段组合，以及在查找成员之前已完成的独立字面量。
   反例让早期属性读取替换成员 getter，必须调用替换后的函数；真正
   的实参内读取则必须调用先前取得的函数。getter、setter 只在实际
   使用时执行。分相和特殊数组协议仍由各自已有的证明处理。
   [SDK 用例](../../../tests/integration/nested_literal_call_reference.mjs)
3. **适用条件。** 原成员计划已证实安装属于对象，并且
   `LiteralPlan::nested` 给出该对象的原有嵌套用途。此时外层区间
   复用完整的原生字面量事件边界。独立对象、未证明的字面量和另外
   的访问器使用仍按原规则检查。发布依然核对成员、实参、调用和异常。
4. **所有者。** [字面量归属](../../../src/source/logical_evaluation.h)
   通过已有索引常数时间查询，供普通选区发现与区间复核共用。
   函数创建、属性描述符和对象内容的独立复核仍保留。无额外邻接
   复制、索引重建或求解。 [真实产物对照](../../../artifacts/decompile/main-f0322-tutorials-verified/comparison.json)


## 分相调用复用完整早期实参的求值区间（2026-12-08）

1. **共因。** `FormInnerReportApiImpl` 两个 ABC 版本的构造实参都有
   带可选字段的对象，再接外层调用的可选实参。字段各自通过，组合
   也已证明整个早期实参。原发布过程不保留自身无需修复成员引用的
   构造式，外层调用的前缀检查因此在第一个对象字段分支拒绝。
   SDK 的 O0/O2、早期 await 和 try/catch 两路线复现。
   [旧版组合及队列证据](../../../artifacts/decompile/main-f0328-form-composition-trace/full-async-parameter-O2.log) ·
   [真实方法 trace](../../../artifacts/decompile/main-f0328-form-composition-trace/app.log)
2. **近邻。** SDK 对比了一或两个可选字段、构造器为形参或导入、无
   分支对象及构造先于成员读取的独立语句。行为反例在字段 getter
   内替换成员。实参内的 getter 必须调用先前取得的成员，独立
   语句必须调用新成员。回归分别在 lookup、字段读取、构造、后续
   实参和调用处注入异常。
   [端到端回归](../../../tests/integration/later_literal_arguments.mjs) ·
   [48 个 SDK 探针](../../../artifacts/decompile/main-form-final-evidence/sdk.json)
3. **适用条件。** 已完成的组合只在它的确切原始实参位置提供
   起点，结束于结果 Commit。复用时核对使用唯一性、结果支配及
   可用性、前缀顺序和同一异常派发。留在成员读取之前的独立值、
   需要独立暂存的事件及未提交的实参仍由原证明处理。既有选择
   保持原有归属和复验。
4. **所有者。** [分相组合](../../../src/source/phase_composition.cc)
   证明完整区间，将起点附在 [原实参记录](../../../src/source/evaluation_plan.h)。
   [选择前缀](../../../src/source/phase_selection_operands.cc) 复用原始
   图和通用可用性查询，按起点与实参位置查询稀疏候选记录。发布
   前重新证明组合内容并对照确切起点。交易失败沿用已有回滚。
   没有新增图、邻接复制或求解。未证明的内部组合仍需各自完成原
   事件和异常验证，未覆盖的方法没有新准入条件。
   [真实产物和位置](../../../artifacts/decompile/main-form-final-evidence/results.json)

## 共享汇合点下的条件字面量（2026-12-08）

1. **共因。** `f0330/2753546` 的颜色实参有两层条件。内层短路谓词
   使用资源对象，控制节点继承外层汇合点。旧发现从节点的独立续接
   获取结果 Phi，因拿不到同一个实参的来源而拒绝内层资源字面量。
   外层控制不能覆盖全部来边，PC `412` 的成员读取被迫跨区保存。
   [旧路线追踪](../../../artifacts/decompile/main-f0330-motion-trace/app.log) ·
   [SDK 原拒绝](../../../artifacts/decompile/main-f0330-motion-exact/results.json)
2. **近邻。** 同一字面量分别用在普通函数、类回调、捕获回调及具有
   前后续语句的区间，O2 均可触发旧拒绝。O0 和无内部字面量的控制
   对照原本可通过。语义反例让资源访问替换外层成员。保留在原调用
   实参中时调用旧成员，提前成为语句时调用新成员。隔离驱动也在
   两次资源读取给出不同结果并核对两次实际调用。
   [定向 SDK 结果](../../../artifacts/decompile/main-f0330-motion-candidate/results.json) ·
   [行为回归](../../../tests/integration/nested_literal_call_reference.mjs)
3. **适用条件。** `SelectionDecisionJoin` 必须在现有控制计划中确认
   原决策的确切汇合块。只有该块的结果 Phi 能进入已有实参归属
   查询。字面量成员、守卫配对、完整输入覆盖和区间效果仍各自复验。
   双方独立拥有的合流或多个候选值继续使用原约束。
4. **所有者。** [控制汇合点和选择区间](../../../src/source/logical_regions.cc)
   已用于连接谓词消费和完整 Phi；条件发现现在复用同一个查询作为
   实参候选的来源。未建立新的拓扑、所有者索引或求解；后续独立的
   控制、求值和位置校验沿用现有路线。
   [真实产物对照](../../../artifacts/decompile/main-f0330-motion-final/comparison.json)

## 字面量复核中的谓词保存点归属（2026-12-08）

1. **共因。** 分相字段构造把可选方法读取保存给它的确切首次测试。
   字段的演算索引识别了该位置，字面量投影的父边却漏掉了它。含
   这个对象的数组因而在私有构造区间中遇到貌似独立的成员读取。
   [四个 SDK 定向复现](../../../artifacts/decompile/main-f0330-nps-sdk/results.json)
2. **近邻。** 用例覆盖 try、await、O0、O2 及单独计算实参的对照。
   Getter 或可选回调替换外层成员时，原实参须调用先前取得的成员，
   独立计算须调用后来读取的成员。逐事件抛错、缺省方法和正常值均
   有行为比较。外层再包一层可选接收者还触发另一项复核义务。
   [行为回归](../../../tests/integration/later_literal_arguments.mjs)
3. **适用条件。** 保存点必须已有经验证的原始使用点。继承该使用的
   执行所有者后，字面量仍检查原始事件区间、唯一使用、值可用性及
   各原始抛出位置的派发。没有执行所有者的保留绑定继续按原路线。
4. **所有者。** [分相字面量投影](../../../src/source/phased_object_operands.cc)
   在现有父边构造中使用同一份保存点 placement，独立复核也走同
   一个查询。目标记录尚需覆盖单个选臂中的条件子构造。现有组合
   成功与发布回验的差异记录在下列证据索引。
   [目标复核索引](../../../artifacts/decompile/main-f0330-nps-staged-progress/evidence.json)

## 条件臂子构造的私有写入顺序（2026-12-08）

1. **共因。** `f0330/7045581` 的数组第一项包含可选调用，调用的
   对象实参只在其中一条臂分配。选区发现只沿直接实参查找 Phi
   生产者，发布时只接受单个共同效果后继。这分别丢掉了已核对的
   字段至调用边和只在选臂执行的子构造。试验确认选区恢复后，
   组合器已证明两次私有写入，随后才在字面量的独立顺序复核拒绝。
   [组合和字段追踪](../../../artifacts/decompile/main-f0330-nps-field-order-trace/sdk.log) ·
   [原有选区发布追踪](../../../artifacts/decompile/main-f0330-nps-arm-committed-trace/full-try-O2.log)
2. **近邻和反例。** 同一实参结构覆盖对象与数组、try 与 await、
   O0 与 O2。可选接收者缺省时不执行子构造的任何读取。通过逐事
   件注入抛错检查 catch 行为。回调替换取得的成员可以区分原有
   求值顺序与把子对象挪到独立语句的顺序。直接字面量 Phi 臂仍使
   用原来的归属顺序，并复验既有原生臂回归。
   [行为回归](../../../tests/integration/later_literal_arguments.mjs) ·
   [定向测试](../../../artifacts/decompile/main-f0330-nps-native-verified-ctest/ctest.log)
3. **适用条件。** 前一事件成功后须支配目标写入，每条正常路径
   须抵达同一写入。可跳过的子构造必须具有精确的字段消费和独立
   核对的完整区间，条件执行来自其经验证的 Phi 入边。未归属效果、
   提前结束、重复路径或不同的下一私有写入拒绝。失败的区间仍由
   原有子构造依赖向上拒绝，异常派发和原始来边另行复验。
4. **所有者及成本。** [分相字面量投影](../../../src/source/phased_object_operands.cc)
   的发现与复验共用 `FieldEffectOrder`。原效果索引在单个后继时
   直接结束查询，仅在已知条件子构造导致歧义时起用临时游标。原图
   的正常出边仍由 ValueProgram 持有。每次字面量复核内，一个块入口
   或操作后的游标至多探索一次，共享成功后缀可复用。选区发现保留
   原直接消费的优先级，只用字面量已有投影补上缺失的候选。
   [定向真实记录状态、字节及位置对照](../../../artifacts/decompile/main-f0330-nps-native-verified/comparison.json) ·
   [各记录阶段计数](../../../artifacts/decompile/main-f0330-nps-count-comparison/counts.json)

## 分阶段引用之前的已完成子操作数（2026-12-08）

1. **共因。** `f0330/9626963/http.mjs` 在 PC `1989` 先读取
   成员，早期字符串子表达式已含两个可选读取。后一个选区的
   Phi 臂携带异常保存。旧祖先引用复核把这个子表达式当作跨区
   保存，随后又无法凭已有调用证明通过其中的 `JSON.stringify`
   区间。独立发布复验原来只把调用实参当作较早操作数，漏掉
   因发布成为同一实参子操作数的组合根。
   [成员、选区和位置](../../../artifacts/decompile/main-f0330-http-composition-trace/app.log) ·
   [发布复验追踪](../../../artifacts/decompile/main-f0330-http-verifier-trace/app.log)
2. **近邻和反例。** O0/O2、try/await、同一实参内的左操作数与
   独立前置实参均用已编译的探针验证。回归包含方法替换、序列化、
   强制转换、各个调用接收者与逐事件抛错。会改变保存状态的既有
   前缀和尾部反例继续拒绝。额外包一层调用或在 catch 本体中再
   开始该区间的探针仍有跨区拒绝，保留诊断供继续定位。
   [定向探针](../../../artifacts/decompile/main-f0330-http-sdk-verified/results.json) ·
   [行为回归](../../../tests/integration/nested_literal_call_reference.mjs)
3. **适用条件。** 外层实参必须有原始的精确 eager 消费，较早
   操作数须在第一阶段完成并具有同一快照。借用的内层调用必须
   具有已核对的成员读取、成功 Commit、值可用性、异常派发和
   组依赖。只在选区依赖一起成立时发布。最后仍按原单一使用点
   和完整效果区间独立核对被接纳的子操作数。
4. **所有者及成本。** [选区操作数证明](../../../src/source/phase_selection_operands.cc)
   延用 `Prefix` 与 `ReferenceCommit`，将外层实际 eager 消费
   传入原先的祖先前缀查询，依赖登记用同一组索引。
   [分相组合复验](../../../src/source/phase_composition.cc) 继续
   独立复验原区间和发布的精确使用点。沿用原图和原验证出口。
   [真实记录及位置对照](../../../artifacts/decompile/main-f0330-http-verified/comparison.json) ·
   [阶段计数](../../../artifacts/decompile/main-f0330-http-count-comparison/counts.json)

## 成员调用的已证明区间进入后续选择（2026-12-08）

1. **共因。** `f0357/2696136` 的 `get` 已可组合两个可选读取，
   但调用结果经独立比较才到达外层选择。旧发现只找直接实参
   或 Phi 臂。本轮跟踪证实早期路线已放置 `get` 的成员读取，
   随后因没有发现外层条件而退回宽路线，宽路线又拒绝了其中
   一个可选读取。
   [阶段和原始操作数追踪](../../../artifacts/decompile/main-f0357-exposure-trace/app.log)
2. **近邻和反例。** O0/O2、try/await、`??` 与 `||`、成员
   基值读取、前置独立调用及多选区均有 SDK 探针。调用返回
   `false`、0 或空串时，`??` 与 `||` 必须走不同路径。
   实参读取可以替换前面取得的成员。内联参考仍调用旧成员，
   提前完成内层读取的独立语句形态则可改变外层随后读取的
   成员。逐事件抛错和强制转换按原行为核对。
   [行为回归](../../../tests/integration/later_literal_arguments.mjs) ·
   [SDK 定向结果](../../../artifacts/decompile/main-f0357-sync-sdk-verified/results.json)
3. **适用条件。** 未发布的完整选择必须沿原测试的已放置
   操作数观察到本轮完成的成员调用。前缀用原 callee 观察和
   独立组合根核对调用的唯一位置，成功 Commit 必须到达后续
   选择。对派发、保存阶段、实参顺序和外围选区的校验仍各自
   成立。已完成的普通独立调用保持原字节。
4. **所有者及成本。** [分相组合](../../../src/source/phase_composition.cc)
   借已有选区、工作栈和访问标记发现后继消费。
   [选区前缀](../../../src/source/phase_selection_operands.cc)
   只借用已有成员调用区间和原 Commit 检查。选择证明和组合
   证明均独立重放。未建立新的图、邻接表或全图求解。
   [真实记录对照](../../../artifacts/decompile/main-f0357-sync-verified/comparison.json) ·
   [阶段计数](../../../artifacts/decompile/main-f0357-sync-verified/measurements.json)

## 调用前缀复用分阶段字面量（2026-12-08）

1. **共因。** `f0381/216473` 的分相选区通过本身的值证明，
   调用前缀在 PC `110` 把此前的私有定义当作独立写入。对象
   证明已经发布了从分配到最后一次定义的区间。前缀既有的
   字面量查询只索引表达式形式，丢掉了分阶段表示的同一义务。
   O0/O2 派生构造器闭包在 try、await、try + await 中复现引用
   拒绝。普通函数和方法闭包提供与原路径对照的等价行为。
   [原始区间追踪](../../../artifacts/decompile/main-f0381-prefix-literal-trace/app.log) ·
   [SDK 基线复现](../../../artifacts/decompile/main-f0381-menu-fixture-baseline/baseline.log) ·
   [SDK 定向结果](../../../artifacts/decompile/main-f0381-menu-sdk-verified/results.json)
2. **近邻和反例。** 两个字段、外部已求值的首参数、嵌套材质选择、
   方法 getter 替换和逐事件抛错均有定向对照。额外观察者先保存
   对象、再把它传给调用时，两个消费必须得到同一个对象，且
   之后的成员读取可以看到 getter 对方法的替换。夹具验证了这
   条共享行为。真实页面的另一份编译结果 `f0382/431208` 尚有
   引用拒绝，待比较两者在对象证明交接处的差异。
   [行为回归](../../../tests/integration/later_literal_arguments.mjs) ·
   [原始回调对照](../../../artifacts/decompile/main-f0381-menu-behavior/behavior.json)
3. **适用条件。** 可消费的是已发布构造顺序、唯一外部 eager
   实参和当前调用在正常边上的原始前缀。每个字段的基值仍指向
   同一分配，字段只按已有顺序消费。走廊继续逐条检查复制、
   原始异常派发和局部保存。字段内部的控制选择仍由既有字段
   森林的完成边处理。直接早期实参之外的包装和尾部消费需要
   各自的出现点和顺序证明。
4. **所有者及成本。** `LiteralPlan` 拥有分配和定义序列，
   `logical_objects` 记录已发布的终点。调用前缀沿现有
   `roots_` 和规范值使用链消费这些事实，额外存储为对字段的
   短期借用量。路径核对使用同一份 `ValueProgram` 边及
   `PhaseCorridors` 检查。最终分相组合继续独立复验其自身
   义务。定向记录的投影和求值计数见同一次对照。
   [实现](../../../src/source/phase_selection_operands.cc) ·
   [阶段计数](../../../artifacts/decompile/main-f0381-menu-verified/measurements.json)

## 分阶段实参的发布与选择重放（2026-12-08）

1. **共因。** `f0382/431208` 与 `f0381/216473` 的调用前缀
   都依赖早期私有字面量。在 `f0382`，前缀走到原始定义时
   `logical_objects` 仍空，后续独立构造证明通过。较短的
   条件实参只调用一个成员，后续没有借其他表达式组合重放同一
   选择。固定 SDK 的派生构造器闭包在 O0/O2 的 try、try 加 await
   中复现同一交接缺口。
   [首次拒绝](../../../artifacts/decompile/main-f0382-prefix-literal-trace/app.log) ·
   [构造证明](../../../artifacts/decompile/main-f0382-object-publication-trace/f0382.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0382-menu-fixture-baseline/baseline.log)
2. **近邻和反例。** 两个相邻的构造实参复用同一次重放；带额外
   外部观察者的对象要保留原身份和使用顺序。普通类方法闭包、
   已发布的长表达式、条件未选中的成员、任一 getter 抛错，以及
   getter 中替换前面取得的方法均有对照。更多模块级异常和
   具有局部保存的字段继续由各自的异常与求值证明判定。
   [集成覆盖](../../../tests/integration/later_literal_arguments.mjs) ·
   [SDK 对照](../../../artifacts/decompile/main-f0382-menu-sdk-verified/results.json)
3. **适用条件。** 原前缀在已知私有字段停下，规范使用链可将
   所属构造唯一地绑定至同一调用的较早实参，且对象证明随后
   发布相同的最终定义。调用在新布局下重新独立检查完整路径，
   包括所有外部读取、复制、字段顺序、分支与异常派发。多个
   待定实参与原有待定 Phi 臂合用现有发布检查。
4. **所有者及成本。** `LiteralPlan` 和原有对象证明拥有
   构造终点。需求只携带分配、终点和原始使用点，生命周期限于
   首次选择规划到对象发布。发布改变了表达式归属，因此旧的
   Reference 实参索引与选区候选不能直接用于复验。激活时借
   原 CFG、SSA 与可用性事实，由原选择入口重新枚举该方法的
   候选，同一次发布批量处理所有需求。构造临时列先释放，仍只有
   一个阶段负责证明字面量。定向跟踪中 `f0382` 激活一次，
   已完整的 `f0381` 没有额外重放。
   [实现](../../../src/source/phased_object_operands.cc) ·
   [触发计数](../../../artifacts/decompile/main-f0382-staged-demand-trace/) ·
   [定向阶段对照](../../../artifacts/decompile/main-f0382-menu-verified/measurements.json)

## 剩余解构与同源属性读取的所有权（2026-12-08）

1. **共因。** `f0388/850652` 中 PC `831` 的可选 Get 拥有
   唯一 Phi 使用点，其原始入边和异常范围均通过。它与此前解构
   共享对象身份，因而被旧的 `PinObjectRests` 锁成独立语句。
   内层可选读取选区随即缺少 Get，最终成员引用拒绝。另一编译
   副本 `f0389/271700` 同机制恢复。SDK 基线以同一引用链拒绝
   合并的场景；单独的可选读取与字符串拼接本来可以恢复。
   [Phi 边证明](../../../artifacts/decompile/main-f0388-audio-phi-trace/app.log) ·
   [错误锁定](../../../artifacts/decompile/main-f0388-audio-placement-trace/app.log) ·
   [SDK 基线](../../../artifacts/decompile/main-f0388-rest-fixture-baseline/baseline.log)
2. **近邻和反例。** 同键、异键、空剩余、含默认值、嵌套调用、
   try、await、循环和 O0/O2 均有独立编译样例。解构中的同名
   getter、剩余复制和后面的 getter 各自按原执行次数运行。
   方法在后置 getter 中被替换时仍调用先前读取的方法，强制
   转换和逐事件抛错保持原顺序。计算排除键的探针仍停在更早的
   对象求值所有权，保留为另一项缺口。
   [集成测试](../../../tests/integration/object_rest_defaults.mjs) ·
   [SDK 结果](../../../artifacts/decompile/main-f0388-object-rest-regression/results.json)
3. **适用条件。** 已知模式直接使用原 Get 与复制身份。含默认值
   的 Get 要通过同源、排除键、非空及成功完成先于复制的检查，
   最后仍由树核对私有绑定、默认臂和对应关系。独立成员读取
   只有在自己的值、Phi、求值顺序和异常证明通过时才移动。
4. **所有者及成本。** 原对象剩余证明直接发布原有位置列的
   类型。构造、快照和独立校验共同消费该列。已知字段无需索引；
   待定字段用已有支配区间为复制建立一次按源、键和位置排序的
   索引，每次候选读取做一次对数查询。索引随证明释放，复用
   原流程的 CFG、SSA、支配树和效果顺序。ISA 对照也使用本次
   CMake 构建目录。
   [实现](../../../src/source/object_rest_plan.cc) ·
   [定向对照](../../../artifacts/decompile/main-f0388-object-rest-recovery/comparison.json) ·
   [行为及规模](../../../artifacts/decompile/main-f0388-object-rest-ctest/ctest.log)

<a id="close-reentry-frames-2026-12-08"></a>

### 关闭失败重入处理器的帧选择（2026-12-07）

1. 循环体内 `try` 的 `return` 先弹出迭代帧再关闭迭代器。关闭的 getter、
   调用或返回值检查抛错后，异常按 PC 区间进入同一个 `try` 的 `catch`，
   处理器在少一帧的链上读取。旧版把重入后处理器自身的关闭分支也当作
   第二状态的来路，外层读取于是落在两种不同深度之间。Ark 编译器让该
   分支受 closed 标志守卫，返回助手在关闭前已把标志置为 true，重入的
   处理器记录后直接返回。
   [重入夹具与位置核对](../../../tests/integration/close_reentry_guard.mjs) ·
   [实包回归](../../../tests/integration/llm_client_reentry_guard.mjs)
2. 换帧中性只看第一状态。转移离开源相位的链（含该相位的压栈、弹栈
   效果）等于目标在第一状态记录的链时，这次跨越不产生第二状态观察：该路由的每个读取都与第一状态同链，标记
   与转移必须在读取处同时成立的核对原样保留。第一状态不依赖第二状态，
   一遍即可确定全部中性边。循环体内带迭代帧的关闭异常转抛，以及进入
   处理器前已少一帧的循环级关闭失败，都因此继续按原链读取。
3. 第二状态的分支判定复用方法寄存器 SSA，只对第二状态到达读取的每条
   路线成立。路线读到定义有两种来路：在第二状态读到，或在第一状态读到
   后经列出的转移带入值。第二状态的支配树以全部跨入弧为根，区分三种
   情形：定义支配读取时取该定义在第二状态到达时的常量；第二状态从未
   执行该定义时取它的全路径常量；其余情形两种来路都可能，二者须相同。
   phi 只合并第二状态路线能走的臂：源已在第二状态的臂按源处求值，列出
   的转移在第一状态的源臂按全路径常量求值；同一条弧可以同时承担两种
   来路。只有字面量、复制、类型化真值运算和全体一致的 phi 携带常量，
   catch 载荷、实参与其他运算一律未知。分支证明排除从第二状态源节点
   出发的弧，保留从第一状态经该弧首次跨入的路线。接收者切点在目标
   进入第二状态时生效，首次跨入也受约束。深度、标记和接收者统一用
   `EnvironmentCaptureArc::Follow`。分析层反例让同一条边承载两个状态，
   验证裁边后仍能观察到两种深度。
   判定只做一遍：全部分支在同一路线上判定，共用一棵支配树和三张按
   SSA 值的备忘表，证实的弧一并发布。一个守卫的结论是下一个守卫的
   前提时，只有第一个得到判定，轨迹保持不精确；多轮推导不在本项
   范围。
   [分析层单测](../../../tests/unit/analysis/phased_environment_test.cc)
4. 两项都只细化原本不精确的轨迹，已经精确的轨迹结果和工作量都不变。
   `ReadSelection` 清掉中性边的换帧位，标记遍历之后再线性压缩原转移列表，
   供接收者校验用作首次跨入的根。支配树节点先计入存活内存，再由守卫
   释放。精确轨迹无需新增支配求解。细化前的树用于判定，接收者证明
   消费裁边后的图，两者的边前提不同。两者都借用原始相位邻接。超过
   `GlobalEnv` 边界的读取、写入和新捕获仍须另一项证明。
5. 嵌套循环中的 `return` 不在本项范围。内层循环的返回先弹出两层帧，
   外层迭代器关闭失败后，两个循环处理器各再弹一帧，外层 `catch` 的读取
   越过 `GlobalEnv`。仅加载标签的夹具在预览器抛出 `ReferenceError`；
   先读取 `this.logger` 的同形夹具在异常路线触发原生崩溃。两条证据
   都保留了到达处理器的路径，本次继续省略该成员。
   [标签读取夹具](../../../artifacts/decompile/llm-reentry-guard-claude/nested-verification.json) ·
   [接收者读取夹具](../../../artifacts/decompile/llm-reentry-guard-claude/handler-verification.json)

### 跨处理器的词法声明代表路径

同一异常来边可以在转抛前已经合并若干不同帧状态，仲裁一个处理器的
直接 SSA 操作数无法发现这类代表路径。对原始相位图复用帧转换规则
和词法需求分析的强连通分量遍历。每个分量中所有环的帧高度净变化
须为零，分量之间沿拓扑序计算可达的最高帧高度。普通边须保持这个
代表解的高度，只有出现高度差的异常边进入声明推导候选。复杂度为
O(V + E)，保存分量和相位信息，借用原始出边。

高度用于选择声明推导的输入。后续环境更新仍验证真实声明与循环代际，
并独立回放异常来边上的词法读取。由同一重抛边传播的较浅状态仍可达。
只在原词法恢复拒绝、模块入口链已证明且原分区未产生候选时使用。
没有按 PC、寄存器、处理器嵌套数或循环形状选择来边。需多种帧状态的
消费者仍要逐一证明源级绑定、异常去向与求值顺序。
[跨处理器来边和普通合流反例](../../../tests/unit/analysis/phased_environment_test.cc)


<a id="nested-composition-joins-2026-12-09"></a>

## 嵌套调用的汇合证明传递（2026-12-09）

1. **共因。** `p22` 的内层调用 op968 已被外层 op971 的组合证明接管，选区
   use1048 要求汇合块 1882。旧复核只在顶层 root 自带 cut 时传入汇合表，因此
   完整外层遍历虽验证了内层调用，最终表项仍为空。首个失败是已证明事实在复核
   交接时遗漏，并非缺少原始控制流边。旧实现的 SDK named/O0 夹具亦在
   `EvaluationError::kOrder` 失败；另一个真实记录 `AppOperationHandler` 在同一
   两处改动后由拒绝转完整。原始生成阶段没有新增候选或改变排程。
2. **其他触发。** 任何完整外层调用、计算属性调用或更深的 eager 操作数都可能
   拥有含选区的内层调用，而自身没有前缀截断。原有六类夹具覆盖 named、computed、
   statement、deeper、root、split，O0/O2 均通过。checked 路线共用同一收集规则，
   原有受守卫实参行为套件也通过；本轮未额外构造 checked 路线的精确旧失败变体。
3. **适用与反例。** 只记录现有 `Composition::Compose` 已证明的实际 use/汇合块，
   最终仍要求它与 `composed_join` 完全一致。既有行为测试验证 getter 替换后不能
   重新读取 callee、接收者必须相同、每个可注入抛错点的效果和 catch 身份不能变化；
   split 夹具保留先前独立 catch。408 与 1,520 组对照通过，不以源码生成单独证明语义。
4. **共同机制。** 普通与 checked 组合均在现有一次 `Verify` 遍历中传入同一按 use
   索引的 joins。`prefix_end` 继续决定部分实参边界，不能兼作是否收集嵌套证明的条件。
   仍使用同一图、节点顺序和汇合表，时间增加仅为已有遍历上的常数次记录，表容量不变；
   未新增构图、复制、求解或候选重试。本轮没有性能验收，三项已有底层测试失败仍待
   独立修复。[定向证据与剩余范围](status.md#嵌套调用的汇合证明传递2026-12-09)。

<a id="completed-reference-prefix-2026-12-09"></a>

## 已完成语句与成员实参的候选归属（2026-12-09）

1. **共因。** `IndexSelections` 的 discarded-prefix 索引提出字段前缀候选，
   `ReferenceRouteIndex` 跟随它时没有区分成员读取之前已完成的语句。独立 SDK
   object/O0 夹具中 op42 被连到字段 op64，其输入对象 op7 的字段 op23、op38
   因而被归入外层调用 op98。区间实际从 op38 开始，却等待早先的 op23，最终
   未能证明调用。原记录方法 3980872 同样在普通求值路线失败，并非分相问题。
   旧实现的 object/array、直接/闭包、O0/O2 变体均拒绝；只保留样式读取或只保留
   前序调用的变体完整。撤回本次修改后，新回归 object/O0 再次重现同一错误。
2. **其他触发。** 候选前缀可来自任意丢弃结果的可观察表达式，其输入可包含对象、
   数组和条件读取。复制和分支变体检查编译布局变化；数组夹具检查嵌套组合。
   真实操作数边不能按此规则切断。分相路线需要显式提交点，不从本次普通完成
   顺序证明推断；循环跨迭代与异常帧恢复不属于本项已验证范围。
3. **适用与反例。** 仅当父边等于现有 discarded-prefix 候选、操作仍为丢弃结果
   的表达式，且已有完成顺序证明它早于成员读取，才截断该候选祖先。实参内部的
   comma 前缀不能满足该顺序，必须留在原位置；getter 修改 callee 时仍调用已经
   读取的函数。新回归比较效果轨迹、异常身份和接收者，400 组通过，真实记录完整
   并通过语法检查；这不等于真实宿主运行验证。
   [行为回归](../../../tests/integration/completed_reference_prefix.mjs)
4. **共同机制。** 在现有父森林压缩中复用同一 `ReferenceCompletionOrder`，由
   同块顺序或已有/惰性构建的支配树证明完成；没有另建图、复制或按节点重复求解，
   仅增加每个已访问节点的常数次查询，不增加持久索引。最终 Domain 继续验证所有
   效果和字面量定义。之前的 retained-construction 只处理聚合自身在读取之前
   完成，无法切断外部独立调用的候选关系，因而漏掉本例。原有字段输入与线性实参
   行为套件分别 288 和 2,194 组通过。宽度/整包性能未重新验收，沿用原森林与
   支配分析复杂度；更广回归仍暂停。
   [构建及前后证据](../../../artifacts/decompile/continue-checkout-repair/verification.json)
